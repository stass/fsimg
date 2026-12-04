# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

module FsimgSpec
  module Ufs
    module Witnesses
      class Witness < Data.define(:id, :parameters, :mutations, :intended, :rules, :forced_format)
        include Checked

        def initialize(forced_format: nil, **fields) = super
      end
      Change = Data.define(:name, :mutations, :parameters, :valid)
      module_function

      def integer(offset, value, width: 4)
        return bytes(offset, [value % (1 << 64)].pack("Q<")) if width == 8

        op = width == 1 ? "set_u8" : "set_u#{width * 8}le"
        Mutation::SetInteger.new(op:, offset:, value: value % (1 << (8 * width)))
      end
      def bytes(offset, value) = Mutation::ReplaceBytes.new(offset:, bytes: value.b)
      def change(name, mutations, parameters: {}, valid: false) =
        Change.new(name:, mutations:, parameters:, valid:)
      def sb(version, offset) = (version == 2 ? 65_536 : 8192) + field_offset(Layout::SB, offset)
      def ino(version:, number:, offset: 0) =
        Builder.inode_offset(version, number) +
          field_offset(version == 2 ? Layout::DI2 : Layout::DI1, offset)
      def size_offset(version) = version == 2 ? 16 : 8
      def pointer_offset(version) = version == 2 ? 112 : 40
      def cg(version, offset = 0) =
        Builder.offsets(Builder.options(version:)).fetch(:cblkno) * 512 +
          field_offset(Layout::CG, offset)
      def dir(offset) = Builder::ROOT_DATA + offset
      def entry_offset(name, field) = dir(Builder.entry_offset(name, field))
      def field_offset(table, field) = field.is_a?(Symbol) ? table.fetch(field).first : field
      def set_sb(version:, value:, field: nil, offset: nil, width: 4)
        offset = Layout::SB.fetch(field).first if field
        integer(sb(version, offset), value, width:)
      end
      def set_ino(version:, number:, offset:, value:, width: 4) =
        integer(ino(version:, number:, offset:), value, width:)

      # Every field mutation uses a hash-free base unless the check hash is
      # the subject. Thus a changed geometry field is not also a stale hash.
      def changes(id, version)
        pointer = pointer_offset(version)
        width = version == 2 ? 8 : 4
        case id
        in "identity"
          [change("no_magic", [set_sb(version:, field: :magic, value: 0)]),
           change("wrong_claim", [set_sb(version:, field: :sblockloc, value: 4096, width: 8)]),
           change("prefix", [Mutation::Truncate.new(
             length: (version == 2 ? 65_536 : 8192) + 1375)]),
           change("unclaimed_newfs", [set_sb(version:, field: :magic, value: 0x19960408),
             set_sb(version:, field: :sblockloc, value: 4096, width: 8)])]
        in "identity.endian"
          [change("big_endian", [
             set_sb(version:, field: :magic, value: version == 2 ? 0x19015419 : 0x54190100),
             bytes(sb(version, :sblockloc), [version == 2 ? 65_536 : 8192].pack("q>"))]),
           *(version == 2 ? [
             change("netbsd_little", [set_sb(version:, field: :magic, value: 0x19012038)]),
             change("netbsd_big", [set_sb(version:, field: :magic, value: 0x38200119),
               bytes(sb(version, :sblockloc), [65_536].pack("q>"))])] : [])]
        in "identity.unfinished"
          [change("newfs", [set_sb(version:, field: :magic, value: 0x19960408)])]
        in "identity.forced"
          [change("contradiction", [], parameters: {})]
        in "sb.foreign"
          [change("log_version", [set_sb(version:, field: :flags, value: 0x100),
             integer(sb(version, :log_version), 1, width: 1)]),
           change("log_location", [set_sb(version:, field: :flags, value: 0x100),
             integer(sb(version, :log_location), 1, width: 1)]),
           change("quota", [set_sb(version:, field: :flags, value: 0x200),
             set_sb(version:, field: :quota_magic, value: 1)]),
           *(version == 1 ? [change("apple_label", [bytes(7168, "LABL")]),
             change("apple_label_reversed", [bytes(7168, "LBAL")])] : [])]
        in "sb.snapshots"
          [change("outside_range", [set_sb(version:, field: :snapinum, value: Builder::IPG)])]
        in "inode.snapshot_kind"
          [change("directory", [set_ino(version:, number: Builder::SUB,
             offset: :flags, value: SNAPSHOT_FLAG)]),
           change("listed_directory", [set_sb(version:, field: :snapinum, value: Builder::SUB)])]
        in "data.snapshot"
          [change("flagged_file", [set_ino(version:, number: Builder::FILE,
             offset: :flags, value: SNAPSHOT_FLAG)], parameters: { kinds: 0 }),
           change("listed_file", [set_sb(version:, field: :snapinum, value: Builder::FILE)],
             parameters: { kinds: 0 })]
        in "inode.attributes"
          version == 2 ? [
            change("too_large", [set_ino(version:, number: Builder::FILE,
              offset: :extsize, value: 8193)]),
            change("missing_pointer", [set_ino(version:, number: Builder::FILE,
              offset: :extsize, value: 1)]),
            change("unused_pointer", [set_ino(version:, number: Builder::FILE,
              offset: :extpointers, value: 280, width: 8)]),
            change("outside_volume", [
              set_ino(version:, number: Builder::FILE, offset: :extsize, value: 1),
              set_ino(version:, number: Builder::FILE, offset: :extpointers,
                value: 4096, width: 8)])] : []
        in "extract.omitted_names"
          [change("invalid_utf8", [integer(entry_offset("tail", :name), 255, width: 1)],
             parameters: { kinds: 0 }),
           change("control", [integer(entry_offset("tail", :name), 1, width: 1)],
             parameters: { kinds: 0 })]
        in "sb.sizes"
          [[:bsize, 2048], [:bsize, 4097], [:bsize, 131072], [:fsize, 0], [:fsize, 256],
           [:frag, 0], [:frag, 3], [:frag, 16]].map do |field, value|
            change("#{field}_#{value}", [set_sb(version:, field:, value:)])
          end + (version == 1 ? [standing_failure] : [])
        in "sb.shifts"
          %i[bshift fshift fragshift fsbtodb].map do |field|
            change(field.to_s, [set_sb(version:, field:, value: 64)])
          end
        in "sb.masks"
          %i[bmask fmask qbmask qfmask].map do |field|
            change(field.to_s, [set_sb(version:, field:, value: 0)])
          end
        in "sb.maxbsize"
          version == 2 ? [
            change("not_power_of_two", [set_sb(version:, field: :maxbsize, value: 4097)])] : []
        in "sb.cluster"
          [change("missing_summary", [set_sb(version:, field: :maxcontig, value: 2)])]
        in "sb.stagger"
          [change("negative", [set_sb(version:, field: :old_cgoffset, value: -1)])]
        in "inode.root"
          [change("not_directory", [set_ino(version:, number: Builder::ROOT,
             offset: :mode, value: FILE_KIND | 0o644, width: 2)]),
           *(version == 2 ? [change("uninitialized", [
             integer(cg(version, :initediblk), Builder::ROOT)])] : [])]
        in "sb.counts"
          %i[ncg ipg fpg size_fragments].map do |field|
            change(field.to_s, [set_sb(version:, field:, value: 0)])
          end + [change("total_free_inodes", [set_sb(version:,
            offset: Layout::SB.fetch(:totals).first + 16, value: 65)])]
        in "sb.offsets"
          %i[sblkno cblkno iblkno dblkno].map do |field|
            change(field.to_s, [set_sb(version:, field:, value: 0)])
          end
        in "sb.summary"
          [change("size", [set_sb(version:, field: :cssize, value: 0)]),
           change("address", [set_sb(version:, field: :csaddr, value: 0)])]
        in "sb.record_sizes"
          %i[sbsize nindir inopb cgsize maxsymlinklen].map do |field|
            change(field.to_s, [set_sb(version:, field:, value: 0)])
          end
        in "sb.inode_format"
          version == 1 ? [change("old", [set_sb(version:, field: :old_inodefmt, value: 0)])] : []
        in "sb.flags"
          [0x800, 0x80000000].map do |flag|
            change("bit_#{flag}", [set_sb(version:, field: :flags, value: flag)])
          end
        in "sb.gjournal"
          [change("clean", [set_sb(version:, field: :flags, value: 0x40)]),
           change("dirty", [set_sb(version:, field: :flags, value: 0x40),
             integer(sb(version, :clean), 0, width: 1)])]
        in "sb.checksum"
          version == 2 ? [
            change("covered_byte", [integer(sb(version, 1535), 1, width: 1)],
              parameters: { hashes: 1 }),
            change("past_range", [integer(sb(version, 1536), 1, width: 1)],
              parameters: { hashes: 1 }, valid: true)] : []
        in "sb.ufs1_inode_hash"
          version == 1 ? [change("inode_bit", [set_sb(version:, field: :flags, value: 0x200),
            set_sb(version:, field: :metackhash, value: 4)])] : []
        in "cg.layout"
          [change("maps_exceed_header", [set_sb(version:, field: :cgsize, value: 512)]),
           change("negative_cpg", [set_sb(version:, field: :old_cpg, value: -1)]),
           *(version == 2 ? [change("positive_cpg_too_large", [
             set_sb(version:, field: :old_cpg, value: 1024)])] : []),
           *(version == 1 ? [change("rotational_positions", [
             set_sb(version:, field: :old_nrpos, value: 2)])] : [])]
        # Damaged UFS1 headers concern verification; reading loads none.
        in "cg.header"
          %i[magic cgx iusedoff freeoff nextfreeoff].map do |field|
            change(field.to_s, [integer(cg(version, field), 1)], valid: version == 1)
          end
        in "cg.initialized"
          version == 2 ? [change("above_ipg", [integer(cg(version, :initediblk), 65)])] : []
        in "cg.checksum"
          version == 2 ? [change("covered_byte", [integer(cg(version, 1023), 1, width: 1)],
            parameters: { hashes: 1 })] : []
        in "inode.kind"
          [change("unknown", [set_ino(version:, number: Builder::FILE,
             offset: :mode, value: 0o030644, width: 2)]),
           change("unallocated", [set_ino(version:, number: Builder::FILE,
             offset: :mode, value: 0, width: 2)])]
        in "inode.links"
          [change("zero", [set_ino(version:, number: Builder::FILE,
             offset: :nlink, value: 0, width: 2)])]
        in "inode.size"
          [change("sign_bit", [set_ino(version:, number: Builder::FILE,
             offset: :size_bytes, value: 1 << 63, width: 8)]),
           change("directory_zero", [set_ino(version:, number: Builder::ROOT,
             offset: :size_bytes, value: 0, width: 8)]),
           change("directory_partial_chunk", [set_ino(version:, number: Builder::SUB,
             offset: :size_bytes, value: 511, width: 8)]),
           change("fifo_content", [set_ino(version:, number: Builder::FIFO,
             offset: :size_bytes, value: 1, width: 8)])]
        in "inode.nanoseconds"
          fields = %i[atimensec mtimensec ctimensec] + (version == 2 ? [:birthnsec] : [])
          fields.flat_map do |field|
            [-1, 1_000_000_000].map do |value|
              change("#{field}_#{value.abs}", [set_ino(version:, number: Builder::FILE,
                offset: field, value:)])
            end
          end
        in "inode.checksum"
          version == 2 ? [change("covered_byte", [
            integer(ino(version:, number: Builder::FILE, offset: 255), 1, width: 1)],
            parameters: { hashes: 1 })] : []
        in "inode.device"
          [change("all_ones", [set_ino(version:, number: Builder::DEVICE,
             offset: :pointers, value: -1, width:)], parameters: { specials: 1 })]
        in "inode.symlink_length"
          [0, 1025].map do |size|
            change("size_#{size}", [set_ino(version:, number: Builder::INLINE,
              offset: :size_bytes, value: size, width: 8)])
          end
        in "inode.symlink_nul"
          [change("inline", [
             integer(ino(version:, number: Builder::INLINE, offset: pointer), 0, width: 1)]),
           change("mapped", [integer(Builder::LINK_DATA, 0, width: 1)])]
        in "data.tail"
          [change("negative", [set_ino(version:, number: Builder::FILE,
             offset: :pointers, value: -1, width:)]),
           change("cross_block", [set_ino(version:, number: Builder::FILE,
             offset: :pointers, value: 279, width:)]),
           change("past_volume", [set_ino(version:, number: Builder::FILE,
             offset: :pointers, value: 4096, width:)]),
           change("metadata", [set_ino(version:, number: Builder::FILE,
             offset: :pointers, value: cg(version) / 512, width:)]),
           change("indirect_tail_requires_block", [integer(Builder::INDEX_DATA, 4095, width:)]),
           change("indirect_block_unaligned", [set_ino(version:, number: Builder::INDIRECT,
             offset: pointer + 12 * width, value: 289, width:)])]
        in "data.directory_hole"
          [change("root", [set_ino(version:, number: Builder::ROOT,
             offset: :pointers, value: 0, width:)])]
        in "data.read"
          [change("truncated_data", [Mutation::Truncate.new(length: Builder::FILE_DATA + 1)],
             parameters: { kinds: 0 }),
           change("truncated_metadata", [Mutation::Truncate.new(
             length: Builder.inode_offset(version, Builder::ROOT) + 1)])]
        in "dir.chunk"
          [0, 7, 13, 516].map do |length|
            change("reclen_#{length}", [integer(entry_offset(".", :reclen), length, width: 2)])
          end
        in "dir.record"
          [change("name_exceeds_record", [integer(entry_offset(".", :namlen), 255, width: 1)])]
        in "dir.names"
          [change("slash", [integer(entry_offset("tail", :name), 47, width: 1)]),
           change("nul", [integer(entry_offset("tail", :name), 0, width: 1)]),
           change("empty", [integer(entry_offset("tail", :namlen), 0, width: 1)])]
        in "dir.inode"
          [change("past_ipg", [integer(entry_offset("tail", :ino), Builder::IPG)]),
           *(version == 2 ? [change("uninitialized", [
             integer(cg(version, :initediblk), Builder::FILE)])] : [])]
        in "dir.type"
          [change("mismatch", [integer(entry_offset("tail", :file_type), 4, width: 1)]),
           change("whiteout_wrong_inode", [
             integer(entry_offset("tail", :file_type), WHITEOUT_TYPE, width: 1)])]
        in "dir.whiteout"
          [change("entry", [integer(entry_offset("tail", :ino), 1),
             integer(entry_offset("tail", :file_type), WHITEOUT_TYPE, width: 1)])]
        in "dir.dot"
          [change("first_name", [integer(entry_offset(".", :name), 120, width: 1)])]
        in "dir.parent"
          [change("empty_dot", [integer(entry_offset(".", :ino), 0),
             integer(entry_offset("tail", :ino), Builder::ROOT),
             integer(entry_offset("tail", :file_type), 4, width: 1)]),
           change("dot", [integer(entry_offset(".", :ino), Builder::SUB)]),
           change("sub_dotdot", [
             integer(Builder::SUB_DATA + Builder.entry_offset("..", :ino), Builder::SUB)])]
        in "dir.unique"
          [change("duplicate_name", [bytes(entry_offset("hard", :name), "tail")]),
           change("duplicate_directory", [integer(entry_offset("tail", :ino), Builder::SUB),
             integer(entry_offset("tail", :file_type), 4, width: 1)])]
        else raise HarnessError, "no UFS domain for #{id}"
        end
      end

      # A valid UFS1 home remains behind a standing, damaged UFS2 home.
      # Selection must fail the first candidate rather than expose stale data.
      def standing_failure
        o = Builder.options(version: 2, hashes: 0)
        geometry = Builder.offsets(o)
        candidate = Builder.superblock(o, geometry:, counts: [2, 0, 54, 0])
        change("first_standing_fails", [bytes(65_536, candidate), set_sb(version: 2, field: :bsize,
          value: 2048)])
      end

      def for_rule(id)
        key = id.delete_prefix("ufs.")
        [1, 2].flat_map do |version|
          variants = changes(key, version)
          next [] if variants.empty?

          base = { version:, hashes: 0 }
          valid_base = base.merge(variants.first.parameters)
          [Witness.new(id: "#{id}.ufs#{version}.valid", parameters: valid_base, mutations: [],
            intended: nil, rules: [id]),
           *variants.map do |variant|
             Witness.new(id: "#{id}.ufs#{version}.#{variant.name}",
               parameters: base.merge(variant.parameters),
                         mutations: variant.mutations, intended: variant.valid ? nil : id,
                           rules: [id],
                         forced_format: key == "identity.forced" ? "ufs#{3 - version}" : nil)
           end]
        end
      end

      def deterministic(registry)
        valid, targeted = registry.rules.flat_map { _1.domain.call }.partition { _1.intended.nil? }
        plain, mutated = valid.partition { _1.mutations.empty? }
        combined = plain.group_by(&:parameters).each_with_index.map do |(parameters, group), index|
          Witness.new(id: "ufs.profile.#{index}", parameters:, mutations: [], intended: nil,
            rules: group.flat_map(&:rules).uniq)
        end
        combined + profiles + link_boundaries + mutated + targeted
      end

      def link_boundaries
        [1, 2].flat_map do |version|
          width = version == 2 ? 8 : 4
          inline_max = 15 * width - 1
          [change("inline_#{inline_max}", [set_ino(version:, number: Builder::INLINE,
            offset: :size_bytes, value: inline_max, width: 8),
             bytes(ino(version:, number: Builder::INLINE, offset: pointer_offset(version)),
               "x" * inline_max)]),
           *[inline_max + 1, 1024].map do |size|
             change("mapped_#{size}", [set_ino(version:, number: Builder::MAPPED,
               offset: :size_bytes, value: size, width: 8),
               bytes(Builder::LINK_DATA, "x" * size)])
           end].map do |variant|
            Witness.new(id: "ufs.symlink.ufs#{version}.#{variant.name}", parameters: { version:,
              hashes: 0 },
                        mutations: variant.mutations, intended: nil,
                          rules: ["ufs.inode.symlink_length"])
          end
        end
      end

      # Reader-only variation: clustering adds counts/maps after the free
      # map. The reader checks their offsets, not their allocation contents.
      def clustered_profile
        change("clustered", [set_sb(version: 2, field: :maxcontig, value: 2), set_sb(version: 2,
          field: :contigsumsize, value: 2),
          integer(cg(2, :clustersumoff), 684), integer(cg(2, :clusteroff), 696), integer(cg(2,
            :nextfreeoff), 760)],
          parameters: { version: 2, hashes: 0 })
      end

      def profiles
        [change("ufs1_content", [], parameters: { version: 1, kinds: 0 }),
         change("ufs2_content", [], parameters: { version: 2, kinds: 0 }),
         change("ufs1_device_high_bit", [set_ino(version: 1, number: Builder::DEVICE, offset: 40,
           value: 0x80000000)],
           parameters: { version: 1, specials: 1, hashes: 0 }),
         change("ufs1_home_zero", [], parameters: { version: 1, home: 0, hashes: 0 }),
         change("residue_skipped", [bytes(65_536, Builder.superblock(Builder.options(version: 2,
           hashes: 0),
           geometry: Builder.offsets(Builder.options(version: 2)), counts: [2, 0, 54, 0])),
           set_sb(version: 2, field: :sblockloc, value: 8192, width: 8)], parameters: { version: 1,
             hashes: 0 }),
         change("dirty_suj", [set_sb(version: 2, field: :flags, value: 0xA), integer(sb(2, 209), 0,
           width: 1)], parameters: { hashes: 0 }),
         change("unknown_hash", [set_sb(version: 2, field: :flags, value: 0x200),
           set_sb(version: 2, field: :metackhash, value: 0x80000000)], parameters: { hashes: 0 }),
         change("padding_not_required", [integer(dir(36), 65, width: 1)],
           parameters: { hashes: 0 }),
         clustered_profile,
         change("type_zero", [integer(entry_offset("tail", :file_type), 0, width: 1)],
           parameters: { hashes: 0 })].map do |variant|
          Witness.new(id: "ufs.profile.#{variant.name}", parameters: variant.parameters,
                      mutations: variant.mutations, intended: nil, rules: [])
        end
      end
    end
  end
end
