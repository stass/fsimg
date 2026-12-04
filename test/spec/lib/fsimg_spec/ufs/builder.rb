# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

module FsimgSpec
  module Ufs
    class BuilderError < FixtureError; end

    # One cylinder group, 4096-byte blocks and 512-byte fragments. Allocation
    # owns complete blocks except direct tails. Reserved metadata, the summary
    # fragment and every allocated run feed the maps and counts below.
    module Builder
      NAME = "ufs-independent"
      B = 4096
      F = 512
      FRAG = B / F
      IPG = 64
      FPG = 4096
      LENGTH = FPG * F
      EPOCH = 1_700_000_000
      ROOT = 2
      FILE = 3
      SUB = 4
      LEAF = 5
      INDIRECT = 6
      INLINE = 7
      MAPPED = 8
      FIFO = 9
      DEVICE = 10
      BLOCK_DEVICE = 11
      ROOT_DATA = 256 * F
      SUB_DATA = 264 * F
      FILE_DATA = 272 * F
      INDIRECT_DATA = 280 * F
      INDEX_DATA = 288 * F
      LINK_DATA = 296 * F
      DEFAULTS = { version: 2, home: 65_536, hashes: 1, specials: 0, kinds: 1 }.freeze

      module_function

      def options(parameters)
        raise BuilderError, "unknown UFS parameters" unless (parameters.keys - DEFAULTS.keys).empty?

        version = parameters.fetch(:version, 2)
        defaults = DEFAULTS.merge(home: version == 1 ? 8192 : 65_536, hashes: version == 1 ? 0 : 1)
        defaults.merge(parameters).tap do |o|
          raise BuilderError, "invalid UFS profile" unless [1, 2].include?(o[:version]) &&
            (o[:version] == 1 ? [0, 8192] : [65_536]).include?(o[:home]) &&
            [0, 1].include?(o[:kinds]) && [0, 1].include?(o[:hashes]) && [0, 1].include?(o[:specials]) && !(o[:version] == 1 && o[:hashes] == 1)
        end.freeze
      end

      def inode_size(version) = version == 2 ? 256 : 128
      def pointer_width(version) = version == 2 ? 8 : 4
      def pointer_pack(version) = version == 2 ? "q<*" : "l<*"
      def offsets(options)
        sb = ((options[:home] + 8192 + B - 1) / B) * FRAG
        cg = sb + 16
        ino = cg + FRAG
        { sblkno: sb, cblkno: cg, iblkno: ino, dblkno: ino + IPG * inode_size(options[:version]) / F }
      end
      def inode_offset(version, ino, home: version == 2 ? 65_536 : 8192) =
        offsets(options(version:, home:)).fetch(:iblkno) * F + ino * inode_size(version)

      def tree(parameters)
        o = options(parameters)
        [TreeEntry.file("tail", size: F + 1, content: "positional", seed: 17),
         TreeEntry.file("hard", size: F + 1, content: "positional", seed: 17), TreeEntry.directory("sub"),
         TreeEntry.file("sub/empty", size: 0, content: "zero"),
         TreeEntry.file("indirect", size: 12 * B + 1, content: "positional", seed: 23, holes: [[0, 12 * B]]),
         TreeEntry.symlink("inline", target: "tail"), TreeEntry.symlink("mapped", target: "x" * 120),
         TreeEntry.fifo("fifo")].reject { o[:kinds].zero? && %w[symlink fifo].include?(_1.type) }.freeze
      end

      def slots(o)
        version = o[:version]
        pointers = Array.new(15, 0)
        records = {
          ROOT => { mode: 0o040755, nlink: 3, size_bytes: 512, blocks: 1, pointers: [256] },
          FILE => { mode: 0o100644, nlink: 2, size_bytes: F + 1, blocks: 2, pointers: [272] },
          SUB => { mode: 0o040755, nlink: 2, size_bytes: 512, blocks: 1, pointers: [264] },
          LEAF => { mode: 0o100644, nlink: 1, size_bytes: 0, blocks: 0, pointers: [] },
          INDIRECT => { mode: 0o100644, nlink: 1, size_bytes: 12 * B + 1, blocks: 16,
                        pointers: pointers.dup.tap { _1[12] = 288 } },
          INLINE => { mode: 0o120777, nlink: 1, size_bytes: 4, blocks: 0, pointers: "tail".b },
          MAPPED => { mode: 0o120777, nlink: 1, size_bytes: 120, blocks: 1, pointers: [296] },
          FIFO => { mode: 0o010600, nlink: 1, size_bytes: 0, blocks: 0, pointers: [] }
        }
        records = records.reject { |ino, _| [INLINE, MAPPED, FIFO].include?(ino) } if o[:kinds].zero?
        if o[:specials] == 1
          records[DEVICE] = { mode: 0o020600, nlink: 1, size_bytes: 0, blocks: 0, pointers: [0x1234] }
          records[BLOCK_DEVICE] = { mode: 0o060600, nlink: 1, size_bytes: 0, blocks: 0, pointers: [0x5678] }
        end
        records.transform_values do |fields|
          pointers = fields[:pointers]
          area = pointers.is_a?(String) ? pointers : (pointers + Array.new(15 - pointers.size, 0)).pack(pointer_pack(version))
          record = version == 2 ? Layout::Dinode2 : Layout::Dinode1
          raw = record.new(**fields.merge(pointers: area, atime: EPOCH, mtime: EPOCH, ctime: EPOCH, generation: 1)).to_binary_s
          raw[244, 4] = [Crc32c.zeroed(raw, 244)].pack("V") if version == 2 && o[:hashes] == 1
          raw
        end
      end

      def root_entries(o) = [
        [".", ROOT, 4], ["..", ROOT, 4], ["tail", FILE, 8], ["hard", FILE, 8], ["sub", SUB, 4],
        ["indirect", INDIRECT, 8], ["inline", INLINE, 10], ["mapped", MAPPED, 10], ["fifo", FIFO, 1],
        *(o[:specials] == 1 ? [["char", DEVICE, 2], ["block", BLOCK_DEVICE, 6]] : [])
      ].reject { o[:kinds].zero? && [INLINE, MAPPED, FIFO].include?(_1[1]) }
      def record_size(name) = (8 + name.bytesize + 1 + 3) / 4 * 4
      def entry_offset(name, field, parameters: {})
        entries = root_entries(options(parameters))
        preceding = entries.take_while { _1.first != name }
        raise BuilderError, "unknown root entry #{name}" if preceding.size == entries.size

        preceding.sum { record_size(_1.first) } +
          { ino: 0, reclen: 4, file_type: 6, namlen: 7, name: 8 }.fetch(field)
      end

      def directory(entries)
        used = 0
        entries.each_with_index.map do |(name, ino, type), index|
          need = record_size(name)
          reclen = index == entries.size - 1 ? 512 - used : need
          used += reclen
          (Layout::DirectoryRecord.new(ino:, reclen:, file_type: type, namlen: name.bytesize).to_binary_s + name.b)
            .ljust(reclen, "\0".b)
        end.join.b
      end

      def write(path, parameters:, tree:, max_bytes:)
        raise BuilderError, "UFS image exceeds ceiling" if LENGTH > max_bytes
        raise BuilderError, "UFS tree differs from profile" unless tree == Builder.tree(parameters)

        o = options(parameters)
        geometry = offsets(o)
        inodes = slots(o)
        image = "\0".b * LENGTH
        inodes.each { |ino, bytes| image[geometry[:iblkno] * F + ino * inode_size(o[:version]), bytes.bytesize] = bytes }
        image[ROOT_DATA, 512] = directory(root_entries(o))
        image[SUB_DATA, 512] = directory([[".", SUB, 4], ["..", ROOT, 4], ["empty", LEAF, 8]])
        image[INDEX_DATA, pointer_width(o[:version])] = [280].pack(pointer_pack(o[:version]))
        image[LINK_DATA, 120] = "x".b * 120
        tail = tree.find { _1.path == "tail" }
        indirect = tree.find { _1.path == "indirect" }
        image[FILE_DATA, tail.size] = FileContent.bytes(tail, offset: 0, length: tail.size)
        image[INDIRECT_DATA, 1] = FileContent.bytes(indirect, offset: 12 * B, length: 1)
        cg, counts = cylinder_group(o, geometry:, allocated: inodes.keys)
        image[geometry[:cblkno] * F, cg.bytesize] = cg
        image[geometry[:dblkno] * F, 16] = counts.pack("l<*")
        sb = superblock(o, geometry:, counts:)
        image[o[:home], sb.bytesize] = sb
        image[geometry[:sblkno] * F, sb.bytesize] = sb
        File.binwrite(path, image, mode: "wbx", perm: 0o600)
      end

      def cylinder_group(o, geometry:, allocated:)
        reserved = (0...geometry[:dblkno]).to_a + [geometry[:dblkno], 256, 264, 272, 273, *(280...288), *(288...296), *(o[:kinds] == 1 ? [296] : [])]
        free = (0...FPG).map { !reserved.include?(_1) }
        blocks = free.each_slice(FRAG).to_a
        fragments = blocks.reject { _1.all? }.sum { _1.count(true) }
        counts = [2, blocks.count { _1.all? }, IPG - allocated.size - 2, fragments]
        # A partial block's maximal runs are exactly the free-fragment summary.
        frsum = Array.new(8, 0)
        blocks.reject { _1.all? }.each do |bits|
          bits.chunk(&:itself).each { |value, run| frsum[run.size] += 1 if value }
        end
        iused = 168 + (o[:version] == 1 ? 6 : 0)
        freeoff = iused + IPG / 8
        header = Layout::CylinderGroup.new(magic: 0x090255, cgx: 0, ndblk: FPG,
          old_time: EPOCH, time: EPOCH, counts: counts.pack("l<*"), frsum: frsum.pack("l<*"),
          old_ncyl: o[:version] == 1 ? 1 : 0, old_niblk: o[:version] == 1 ? IPG : 0,
          old_btotoff: o[:version] == 1 ? 168 : 0, old_boff: o[:version] == 1 ? 172 : 0,
          niblk: o[:version] == 2 ? IPG : 0, initediblk: o[:version] == 2 ? IPG : 0,
          iusedoff: iused, freeoff:, nextfreeoff: freeoff + FPG / 8).to_binary_s.ljust(1024, "\0".b)
        ([0, 1] + allocated).each do |ino|
          at = iused + ino / 8
          header.setbyte(at, header.getbyte(at) | 1 << (ino % 8))
        end
        free.each_slice(8).with_index { |bits, index| header.setbyte(freeoff + index, bits.each_with_index.sum { |v, bit| v ? 1 << bit : 0 }) }
        header[132, 4] = [Crc32c.zeroed(header, 132)].pack("V") if o[:hashes] == 1
        [header, counts]
      end

      def superblock(o, geometry:, counts:)
        width = pointer_width(o[:version])
        sb = Layout::Superblock.new(**geometry, ncg: 1, bsize: B, fsize: F, frag: FRAG,
          bmask: -B, fmask: -F, bshift: 12, fshift: 9, fragshift: 3, fsbtodb: 0,
          maxcontig: 1, maxbpg: B / width, sbsize: 1536, nindir: B / width,
          inopb: B / inode_size(o[:version]), ipg: IPG, fpg: FPG, cssize: F, cgsize: 1024,
          old_cpg: 1, old_ncyl: 1, old_spc: FPG, old_nsect: FPG, old_npsect: FPG,
          old_rps: 60, old_nspf: 1, old_interleave: 1, old_postblformat: 1, old_nrpos: 1,
          old_size: FPG, old_dsize: FPG - geometry[:dblkno], old_csaddr: geometry[:dblkno],
          old_totals: counts.pack("l<*"), totals: counts.pack("q<*").ljust(64, "\0".b),
          clean: 1, old_flags: 0x80, maxbsize: B, sblockloc: o[:home], sblockactualloc: 0,
          size_fragments: FPG, dsize: FPG - geometry[:dblkno], csaddr: geometry[:dblkno],
          time: EPOCH, old_time: EPOCH, avgfilesize: 16384, avgfpdir: 64,
          flags: o[:hashes] == 1 ? 0x200 : 0, metackhash: o[:hashes] == 1 ? 7 : 0,
          maxsymlinklen: 15 * width, old_inodefmt: 2, qbmask: B - 1, qfmask: F - 1,
          maxfilesize: B * (12 + B / width + (B / width)**2 + (B / width)**3) - 1,
          volume_name: "fsimg-spec", magic: Layout::MAGIC.fetch(o[:version])).to_binary_s.ljust(1536, "\0".b)
        sb[1304, 4] = [Crc32c.zeroed(sb, 1304)].pack("V") if o[:hashes] == 1
        sb
      end
    end
  end
end
