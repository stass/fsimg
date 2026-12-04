# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "digest"

module FsimgSpec
  module Ufs
    SNAPSHOT_FLAG = 0x00200000
    WHITEOUT_TYPE = 14
    KIND_MASK = 0o170000
    FILE_KIND = 0o100000
    DIRECTORY_KIND = 0o040000
    SYMLINK_KIND = 0o120000
    FIFO_KIND = 0o010000
    CHAR_DEVICE_KIND = 0o020000
    BLOCK_DEVICE_KIND = 0o060000
    SOCKET_KIND = 0o140000

    Inode = Data.define(:ino, :offset, :scope, :fields, :raw, :pointers, :target) do
      def size = fields.size_bytes
      def type_bits = fields.mode & KIND_MASK
      def directory? = type_bits == DIRECTORY_KIND
      def symlink? = type_bits == SYMLINK_KIND
      def device? = [CHAR_DEVICE_KIND, BLOCK_DEVICE_KIND].include?(type_bits)
    end
    Entry = Data.define(:offset, :ino, :reclen, :type, :namlen, :name)
    Directory = Data.define(:inode, :parent, :entries, :framed)
    Run = Data.define(:address, :fragments, :scope, :hole, :directory)
    Group = Data.define(:index, :fields, :raw)

    class Model < Data.define(:image_length, :location, :version, :identity, :sb, :sb_raw, :inodes,
                             :groups, :directories, :runs, :tree, :paths, :missing, :cut_off, :omitted_names, :apple_label)
      UNKNOWN = Undefined.new(reason: "absent or truncated UFS structure")
      KINDS = { FILE_KIND => "file", DIRECTORY_KIND => "directory", SYMLINK_KIND => "symlink", FIFO_KIND => "fifo",
                CHAR_DEVICE_KIND => "char_device", BLOCK_DEVICE_KIND => "block_device", SOCKET_KIND => "socket" }.freeze
      def self.decode(image, ceilings: nil) = Decoder.new(image, ceilings:).call
      def unclassified_scopes = cut_off
      def sb_defined? = !FsimgSpec.undefined?(sb)
      def hashes = sb_defined? && sb.flags.anybits?(0x200) ? sb.metackhash : 0
      def domain = sb_defined? ? sb.size_fragments * sb.fsize : 0
      def snapshots = sb.snapinum.unpack("V*").take_while(&:positive?)
      def snapshot?(inode) = Model.snapshot?(inode, sb:)
      def group_start(index) = Model.group_start(index, sb:, version:)
      def valid_run?(address, fragments) = Model.valid_run?(address, fragments, sb:, version:)

      def self.snapshot?(inode, sb:) = inode.fields.flags.anybits?(SNAPSHOT_FLAG) ||
        sb.snapinum.unpack("V*").take_while(&:positive?).include?(inode.ino)
      def self.group_start(index, sb:, version:) =
        index * sb.fpg + (version == 1 ? sb.old_cgoffset * (index & ~sb.old_cgmask) : 0)
      def self.valid_run?(address, fragments, sb:, version:)
        return false unless address.positive? && address + fragments <= sb.size_fragments &&
          fragments.between?(1, sb.frag) && address % sb.frag + fragments <= sb.frag &&
          address / sb.fpg == (address + fragments - 1) / sb.fpg

        start = group_start(address / sb.fpg, sb:, version:)
        address + fragments <= start + sb.sblkno || address >= start + sb.dblkno
      end

      # FreeBSD stores device words directly. UFS1 is unsigned here even
      # when bit 31 is set; widening it as a signed address changes the pair.
      def device_problems(records)
        records.select { _1["type"] == "entry" }.filter_map do |row|
          inode = paths[row.fetch("path").delete_prefix("/").b]
          next unless inode&.device?

          word = inode.fields.pointers.unpack1(version == 2 ? "Q<" : "V")
          major = (word >> 8 & 255) | (word >> 32 & 0xFFFFFF00)
          minor = (word & 0xFFFF00FF) | (word >> 24 & 0xFF00)
          "ls device number differs for #{FsimgSpec.shown(row.fetch("path"))}" unless
            row["dev_major"].to_s == major.to_s && row["dev_minor"].to_s == minor.to_s
        end
      end

      def record_problems(result)
        case result.stage
        in "info"
          info = result.outcome.records.select { _1["type"] == "info" }
          return ["info does not contain exactly one volume"] unless info.one?

          row = info.first
          problems = []
          problems << "info variant differs" unless row["format"] == "ufs#{version}"
          problems << "info declared volume length differs" unless row["volume_bytes"].to_s == domain.to_s
          { "allocation_units" => sb.size_fragments, "sector_bytes" => 512, "cluster_bytes" => sb.fsize }.each do |name, expected|
            problems << "info #{name} differs" unless row[name].to_s == expected.to_s
          end
          { "block_bytes" => sb.bsize, "groups" => sb.ncg, "group_frags" => sb.fpg, "group_inodes" => sb.ipg }.each do |name, expected|
            problems << "info #{name} differs" unless row.fetch("details", {})[name].to_s == expected.to_s
          end
          problems
        in _ if FsimgSpec.undefined?(tree) then []
        in "ls"
          actual = result.outcome.records.select { _1["type"] == "entry" }.map do |row|
            kind = row.fetch("kind")
            WalkedEntry.new(path: row.fetch("path").delete_prefix("/").b, type: kind,
                            size: kind == "file" ? Integer(row.fetch("size_bytes"), 10) : nil, sha256: nil)
          end
          expected = tree.map { _1.with(size: _1.type == "file" ? _1.size : nil, sha256: nil) }
          device_problems(result.outcome.records) + KnownTree.differences("ls", actual:, expected:)
        in "extract"
          KnownTree.differences("extract", actual: KnownTree.from_walk(result.tree), expected: tree)
        else []
        end
      end
    end

    # A bounded walk of bytes. Malformed framing is recorded for the rules;
    # a resource bound leaves dependent scopes unclassified.
    # Pointer paths are computed from logical block numbers, never traversed
    # as chains, so even self-referencing indirect blocks terminate.
    class Decoder
      Identity = Data.define(:version, :state, :big_endian)
      Walk = Data.define(:inode, :path, :parent, :ancestors)
      IDENTITIES = {
        0x00011954 => Identity.new(version: 1, state: :read, big_endian: false),
        0x19540119 => Identity.new(version: 2, state: :read, big_endian: false),
        0x54190100 => Identity.new(version: 1, state: :unsupported, big_endian: true),
        0x19015419 => Identity.new(version: 2, state: :unsupported, big_endian: true),
        0x19012038 => Identity.new(version: 2, state: :unsupported, big_endian: false),
        0x38200119 => Identity.new(version: 2, state: :unsupported, big_endian: true),
        0x19960408 => Identity.new(version: nil, state: :unfinished, big_endian: false)
      }.freeze
      DEPENDENTS = {
        "open" => %w[open directories files verification destination],
        "directories" => %w[directories files verification destination],
        "files" => %w[files verification destination]
      }.freeze

      def initialize(image, ceilings:)
        @image = image
        @max_depth = ceilings ? ceilings.depth + 1 : 256
        @max_path = ceilings ? ceilings.path + 1 : 65_536
        @limit = ceilings ? [ceilings.entries, 100_000].min : 100_000
        @bytes_left = ceilings ? [ceilings.output, 16 << 20].min : 16 << 20
        # Charge retained paths, ancestor vectors and decoded structures.
        # Per-entry/depth bounds alone permit quadratic path retention.
        @metadata_left = ceilings ? [ceilings.memory / 4, 8 << 20].min : 8 << 20
        @inodes = {}
        @groups = {}
        @directories = []
        @runs = []
        @tree = []
        @paths = {}
        @missing = []
        @cut_off = []
        @omitted_names = []
        @clean = true
      end

      def call
        @identity = :absent
        @sb = Model::UNKNOWN
        @sb_raw = "".b
        select_superblock
        if @identity == :read && safe_geometry?
          @width = @version == 2 ? 8 : 4
          @inode_bytes = @version == 2 ? 256 : 128
          walk
        end
        Model.new(image_length: @image.length, location: @location, version: @version, identity: @identity,
                  sb: @sb, sb_raw: @sb_raw, inodes: @inodes.freeze, groups: @groups.freeze,
                  directories: @directories.freeze, runs: @runs.freeze, tree: @clean ? @tree.freeze : Model::UNKNOWN,
                  paths: @paths.freeze, missing: @missing.freeze, cut_off: @cut_off.uniq.freeze,
                  omitted_names: @omitted_names.freeze, apple_label: @image.read(7168, 4))
      end

      private

      def select_superblock
        [65_536, 8192, 0].each do |location|
          raw = @image.read(location, 1376)
          next unless raw.bytesize == 1376

          identity = IDENTITIES[raw.unpack1("V", offset: 1372)]
          next unless identity

          version = identity.version
          homes = version.nil? ? [65_536, 8192, 0] : version == 2 ? [65_536] : [8192, 0]
          claim = raw.getbyte(211).anybits?(0x80) ? raw.unpack1(identity.big_endian ? "q>" : "q<", offset: 1000) : location
          next unless homes.include?(location) && claim == location

          @location, @version, @identity = location, version, identity.state
          @sb = Layout.decode(Layout::Superblock, raw)
          @sb_raw = @image.read(location, @sb.sbsize.between?(1376, 8192) ? @sb.sbsize : 1376)
          normalize_old_fields
          break
        end
      end

      def normalize_old_fields
        @sb = @sb.with(flags: @sb.old_flags | 0x80, sblockloc: @location) if @sb.old_flags.nobits?(0x80)
        return unless @version == 1 && @identity == :read

        if @sb.maxbsize != @sb.bsize
          totals = @sb.old_totals.unpack("l<*").pack("q<*").ljust(64, "\0".b)
          @sb = @sb.with(size_fragments: @sb.old_size, dsize: @sb.old_dsize, csaddr: @sb.old_csaddr,
                        time: @sb.old_time, totals:, maxbsize: @sb.bsize)
        end
      end

      def safe_geometry? = @sb.bsize.between?(4096, 65_536) && @sb.fsize.between?(512, 65_536) &&
        @sb.frag.between?(1, 8) && @sb.ipg.positive? && @sb.fpg.positive? && @sb.ncg.positive?

      def incomplete(scope)
        @cut_off.concat(DEPENDENTS.fetch(scope))
        @clean = false unless scope == "files"
        nil
      end

      def retain(bytes, scope:)
        @metadata_left -= bytes
        return true if @metadata_left >= 0

        incomplete(scope)
        false
      end

      def record_run(address:, fragments:, scope:, hole:, directory:)
        return false unless retain(128, scope:)

        @runs << Run.new(address:, fragments:, scope:, hole:, directory:)
        true
      end

      def held(offset, count, scope:)
        if offset.negative? || count.negative? || offset + count > @sb.size_fragments * @sb.fsize
          @missing << scope
          @clean = false unless scope == "files"
          return nil
        end
        bytes = @image.read(offset, count)
        return bytes if bytes.bytesize == count

        @missing << scope
        @clean = false unless scope == "files"
        nil
      end

      def group_start(index) = Model.group_start(index, sb: @sb, version: @version)

      def load_inode(ino, scope)
        return @inodes[ino] if @inodes.key?(ino)
        return nil unless ino.between?(2, @sb.ncg * @sb.ipg - 1)

        group, index = ino.divmod(@sb.ipg)
        if @version == 2 && !@groups.key?(group)
          return nil unless @sb.cgsize.between?(168, 65_536)
          return nil unless retain(@sb.cgsize + 2048, scope:)

          raw = held((group_start(group) + @sb.cblkno) * @sb.fsize, @sb.cgsize, scope:)
          @groups[group] = raw && Group.new(index: group, fields: Layout.decode(Layout::CylinderGroup, raw), raw:)
        end
        cg = @groups[group]
        return nil if @version == 2 && !cg
        return nil if @version == 2 && index >= cg.fields.initediblk

        offset = (group_start(group) + @sb.iblkno) * @sb.fsize + index * @inode_bytes
        return nil unless retain(@inode_bytes + 2048, scope:)

        raw = held(offset, @inode_bytes, scope:)
        return nil unless raw

        fields = Layout.decode(@version == 2 ? Layout::Dinode2 : Layout::Dinode1, raw)
        pointers = fields.pointers.unpack(@version == 2 ? "q<*" : "l<*")
        inode = Inode.new(ino:, offset:, scope:, fields:, raw:, pointers:, target: nil)
        if inode.symlink? && !snapshot?(inode) && inode.size.between?(1, 1024)
          target = inode.size < @sb.maxsymlinklen ? fields.pointers.byteslice(0, inode.size) : content(inode, "directories")
          inode = inode.with(target:)
        end
        @inodes[ino] = inode
      end

      def walk
        root = load_inode(2, "open")
        return @clean = false unless root&.directory? && !snapshot?(root)

        queue = [Walk.new(inode: root, path: "".b, parent: 2, ancestors: [])]
        until queue.empty?
          queue.shift => { inode:, path:, parent:, ancestors: }
          directory = decode_directory(inode, parent)
          @directories << directory
          next if ancestors.include?(inode.ino)

          directory.entries.each do |entry|
            next if entry.ino.zero? || %w[. ..].include?(entry.name)
            return incomplete("directories") if (@limit -= 1).negative?

            path_bytes = path.bytesize + (path.empty? ? 0 : 1) + entry.name.bytesize
            return incomplete("directories") if path_bytes > @max_path || ancestors.size + 1 > @max_depth
            return unless retain(path_bytes + 8 * (ancestors.size + 1) + 256, scope: "directories")

            child = load_inode(entry.ino, "directories")
            next @clean = false unless child

            unless portable?(entry.name)
              @omitted_names << entry.name
              next
            end

            child_path = path.empty? ? entry.name : path + "/".b + entry.name
            @paths[child_path] = child
            kind = Model::KINDS.fetch(child.type_bits, "other")
            size = kind == "file" ? child.size : child.target&.bytesize
            bytes = kind == "file" && !snapshot?(child) ? content(child, "files") : nil
            @tree << WalkedEntry.new(path: child_path, type: kind, size:,
                                     sha256: bytes && Digest::SHA256.hexdigest(bytes))
            if child.directory? && !snapshot?(child)
              queue << Walk.new(inode: child, path: child_path, parent: inode.ino,
                                ancestors: ancestors + [inode.ino])
            end
          end
        end
      end

      def snapshot?(inode) = Model.snapshot?(inode, sb: @sb)

      def portable?(name) = name.dup.force_encoding(Encoding::UTF_8).valid_encoding? &&
        name.bytes.none? { _1 < 0x20 || _1 == 0x7f }

      def decode_directory(inode, parent)
        bytes = content(inode, "directories")
        return Directory.new(inode:, parent:, entries: [], framed: false) unless bytes

        entries = []
        framed = bytes.bytesize.positive? && (bytes.bytesize % 512).zero?
        (0...(bytes.bytesize + 511) / 512).each do |chunk|
          chunk_data = bytes.byteslice(chunk * 512, 512)
          at = 0
          while at + 8 <= chunk_data.bytesize
            return incomplete_directory(inode, parent, entries:) if entries.size >= @limit

            head = Layout.decode(Layout::DirectoryRecord, chunk_data.byteslice(at, 8))
            return incomplete_directory(inode, parent, entries:) unless retain(256 + head.namlen, scope: "directories")

            name = chunk_data.byteslice(at + 8, head.namlen) || "".b
            entries << Entry.new(offset: chunk * 512 + at, ino: head.ino, reclen: head.reclen,
                                 type: head.file_type, namlen: head.namlen, name:)
            unless head.reclen >= 8 && (head.reclen % 4).zero? && at + head.reclen <= 512
              framed = false
              break
            end
            at += head.reclen
          end
          framed = false unless at == 512
        end
        Directory.new(inode:, parent:, entries:, framed:)
      end

      def incomplete_directory(inode, parent, entries:)
        incomplete("directories")
        Directory.new(inode:, parent:, entries:, framed: false)
      end

      def content(inode, scope)
        return "".b if inode.size.zero?
        return incomplete(scope) if inode.size > @bytes_left

        @bytes_left -= inode.size
        count = (inode.size + @sb.bsize - 1) / @sb.bsize
        parts = (0...count).map do |logical|
          length = [@sb.bsize, inode.size - logical * @sb.bsize].min
          address = address_of(inode, logical, scope:)
          next nil if address.nil?

          fragments = logical < 12 && logical == count - 1 ? (length + @sb.fsize - 1) / @sb.fsize : @sb.frag
          next nil unless record_run(address:, fragments:, scope:, hole: address.zero?, directory: inode.directory?)
          next "\0".b * length if address.zero?
          next nil unless valid_run?(address, fragments)

          held(address * @sb.fsize, length, scope:)
        end
        parts.all? ? parts.join.b : nil
      end

      def valid_run?(address, fragments) = Model.valid_run?(address, fragments, sb: @sb, version: @version)

      def address_of(inode, logical, scope:)
        return inode.pointers[logical] if logical < 12

        pointers_per_block = @sb.bsize / @width
        remaining = logical - 12
        depth = (1..3).find do |level|
          fits = remaining < pointers_per_block**level
          remaining -= pointers_per_block**level unless fits
          fits
        end
        return nil unless depth

        address = inode.pointers[11 + depth]
        depth.downto(1) do |level|
          return 0 if address.zero?

          return nil unless record_run(address:, fragments: @sb.frag, scope:, hole: false, directory: inode.directory?)
          return nil unless valid_run?(address, @sb.frag)

          index, remaining = remaining.divmod(pointers_per_block**(level - 1))
          raw = held(address * @sb.fsize + index * @width, @width, scope:)
          return nil unless raw

          address = raw.unpack1(@version == 2 ? "q<" : "l<")
        end
        address
      end
    end
  end
end
