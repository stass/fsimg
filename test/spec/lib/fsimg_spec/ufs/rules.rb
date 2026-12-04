# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

module FsimgSpec
  module Ufs
    # Stable reader rule IDs. Allocation ownership, maps, summary counts,
    # padding and unused pointers belong to verification, outside this model.
    module Rules
      PRESENT = ->(m, _) { m.identity == :read && m.sb_defined? }
      INODES = ->(m, e) { PRESENT.call(m, e) && m.inodes.any? }
      DIRECTORIES = ->(m, e) { PRESENT.call(m, e) && m.directories.any? }
      module_function

      def registry = Registry.new(all)
      def rule(id, anchor:, predicate:, scope: "open", status: "FSIMG_ECORRUPT", applies_to: PRESENT, category: "normative")
        Rule.new(id: "ufs.#{id}", category:, policy: "must_reject", status:, scopes: Array(scope), applies_to:, predicate:,
                 domain: -> { Witnesses.for_rule("ufs.#{id}") }, source: "specs/design-ufs.md##{anchor}")
      end
      def inode_rule(id, anchor:, status: "FSIMG_ECORRUPT", category: "normative", &holds)
        rule(id, anchor:, status:, category:, scope: %w[open directories], applies_to: INODES,
             predicate: ->(m, _) { m.inodes.values.reject { holds.call(_1, m) }.map(&:scope).uniq })
      end
      def dir_rule(id, anchor: "entries", status: "FSIMG_ECORRUPT", category: "normative", &holds)
        rule(id, anchor:, status:, category:, scope: "directories", applies_to: DIRECTORIES,
             predicate: ->(m, _) { m.directories.all? { holds.call(_1, m) } })
      end
      def power?(n) = n.positive? && (n & (n - 1)).zero?
      def sizes?(s) = power?(s.bsize) && s.bsize.between?(4096, 65_536) && power?(s.fsize) &&
        s.fsize >= 512 && [1, 2, 4, 8].include?(s.frag) && s.fsize * s.frag == s.bsize
      def live(directory) = directory.entries.reject { _1.ino.zero? }
      def framed(directory) = directory.framed && directory.entries.all? { _1.reclen >= (8 + _1.namlen + 1 + 3) / 4 * 4 }

      def all = [
        rule("identity", anchor: "superblock-locations-and-probe-identity", status: "FSIMG_EFORMAT",
             applies_to: ->(_, _) { true }, predicate: ->(m, _) { m.identity != :absent }),
        rule("identity.endian", anchor: "superblock-locations-and-probe-identity", status: "FSIMG_EUNSUPPORTED", category: "profile",
             applies_to: ->(_, _) { true }, predicate: ->(m, _) { m.identity != :unsupported }),
        rule("identity.unfinished", anchor: "superblock-locations-and-probe-identity",
             applies_to: ->(_, _) { true }, predicate: ->(m, _) { m.identity != :unfinished }),
        rule("identity.forced", anchor: "superblock-locations-and-probe-identity", status: "FSIMG_EFORMAT",
             predicate: ->(m, e) { e.forced_format.nil? || e.forced_format == "ufs#{m.version}" }),
        rule("sb.foreign", anchor: "foreign-producers", status: "FSIMG_EUNSUPPORTED", category: "profile",
             predicate: ->(m, _) {
          s = m.sb
          (s.flags.nobits?(0x100) || s.log_version.zero? && s.log_location.zero?) &&
            (s.flags.nobits?(0x200) || s.quota_magic.zero?) &&
            !(m.version == 1 && m.location == 8192 && ["LABL".b, "LBAL".b].include?(m.apple_label)) }),
        rule("sb.snapshots", anchor: "file-flags-and-snapshots", predicate: ->(m, _) {
          m.snapshots.all? { _1.between?(2, m.sb.ncg * m.sb.ipg - 1) }
        }),
        rule("sb.sizes", anchor: "fragments-blocks-and-groups", predicate: ->(m, _) { sizes?(m.sb) }),
        rule("sb.shifts", anchor: "the-superblock", applies_to: ->(m, e) { PRESENT.call(m, e) && sizes?(m.sb) },
             predicate: ->(m, _) {
          s = m.sb
          [s.bshift, s.fshift, s.fragshift, s.fsbtodb] ==
            [s.bsize.bit_length - 1, s.fsize.bit_length - 1, s.frag.bit_length - 1, (s.fsize / 512).bit_length - 1] }),
        rule("sb.masks", anchor: "the-superblock", predicate: ->(m, _) {
          s = m.sb
          [s.bmask, s.fmask, s.qbmask, s.qfmask] == [-s.bsize, -s.fsize, s.bsize - 1, s.fsize - 1]
        }),
        rule("sb.maxbsize", anchor: "the-superblock", predicate: ->(m, _) {
          s = m.sb
          s.maxbsize.zero? || power?(s.maxbsize) && s.maxbsize.between?(s.bsize, 16 * s.bsize)
        }),
        rule("sb.cluster", anchor: "the-superblock", predicate: ->(m, _) {
          s = m.sb
          (s.maxcontig != 0 || s.contigsumsize.zero?) &&
            (s.maxcontig <= 1 || s.contigsumsize == [s.maxcontig, 16].min)
        }),
        # FreeBSD validate_sblock(), ffs_subr.c:686-688 at
        # 975e3605ebb15cbaf5a25c1c9d1f51aed41291d0 checks both UFS versions.
        rule("sb.stagger", anchor: "fragments-blocks-and-groups", predicate: ->(m, _) {
          s = m.sb
          s.old_cgoffset >= 0 && (s.old_cgoffset.zero? || ~s.old_cgmask >= 0) &&
            s.old_cgoffset * ~s.old_cgmask <= s.fpg
        }),
        rule("sb.counts", anchor: "fragments-blocks-and-groups", predicate: ->(m, _) { counts?(m) }),
        rule("sb.offsets", anchor: "fragments-blocks-and-groups", applies_to: ->(m, e) { PRESENT.call(m, e) && sizes?(m.sb) },
             predicate: ->(m, _) { offsets?(m) }),
        rule("sb.summary", anchor: "fragments-blocks-and-groups", applies_to: ->(m, e) { PRESENT.call(m, e) && sizes?(m.sb) && m.sb.fpg.positive? },
             predicate: ->(m, _) { summary?(m.sb, version: m.version) }),
        rule("sb.record_sizes", anchor: "the-superblock", applies_to: ->(m, e) { PRESENT.call(m, e) && sizes?(m.sb) },
             predicate: ->(m, _) {
          s = m.sb
          s.nindir == s.bsize / (m.version == 2 ? 8 : 4) &&
            s.inopb == s.bsize / (m.version == 2 ? 256 : 128) && s.sbsize.between?(1376, 8192) &&
            (s.sbsize % 512).zero? && s.cgsize.between?(s.fsize, s.bsize) && (s.cgsize % s.fsize).zero? &&
            s.maxsymlinklen == (m.version == 2 ? 120 : 60) }),
        rule("sb.inode_format", anchor: "the-superblock", status: "FSIMG_EUNSUPPORTED", category: "profile",
             predicate: ->(m, _) { m.version == 2 || m.sb.old_inodefmt == 2 }),
        rule("sb.flags", anchor: "flags", status: "FSIMG_EUNSUPPORTED", category: "profile",
             predicate: ->(m, _) { m.sb.flags.nobits?(~0x7FF) }),
        rule("sb.gjournal", anchor: "volume-state", status: "FSIMG_EUNSUPPORTED", category: "profile",
             predicate: ->(m, _) { m.sb.flags.nobits?(0x40) }),
        rule("sb.checksum", anchor: "check-hashes", predicate: ->(m, _) {
          m.hashes.nobits?(1) || m.sb_raw.bytesize != m.sb.sbsize || Crc32c.zeroed(m.sb_raw, 1304) == m.sb.ckhash
        }),
        rule("sb.ufs1_inode_hash", anchor: "check-hashes", predicate: ->(m, _) { m.version == 2 || m.hashes.nobits?(4) }),
        rule("cg.layout", anchor: "cylinder-groups", predicate: ->(m, _) { group_layout?(m) }),
        rule("cg.header", anchor: "cylinder-groups", scope: %w[open directories], predicate: ->(m, _) {
          m.groups.values.compact.reject { group_header?(_1, m) }.map { |g| group_scope(g, m) }.uniq
        }),
        rule("cg.initialized", anchor: "lazy-inode-initialization", scope: %w[open directories], predicate: ->(m, _) {
          m.groups.values.compact.reject { m.version == 1 || _1.fields.initediblk <= m.sb.ipg }.map { |g| group_scope(g, m) }.uniq
        }),
        rule("cg.checksum", anchor: "check-hashes", scope: %w[open directories], predicate: ->(m, _) {
          m.groups.values.compact.reject { m.hashes.nobits?(2) || Crc32c.zeroed(_1.raw, 132) == _1.fields.ckhash }
            .map { |g| group_scope(g, m) }.uniq
        }),
        rule("inode.root", anchor: "addressing", predicate: ->(m, _) { m.inodes.key?(2) && m.inodes.fetch(2).directory? }),
        inode_rule("inode.kind", anchor: "kinds-and-fields") { |i, _| Model::KINDS.key?(i.type_bits) },
        inode_rule("inode.links", anchor: "kinds-and-fields") { |i, _| i.fields.nlink.positive? },
        inode_rule("inode.snapshot_kind", anchor: "file-flags-and-snapshots", status: "FSIMG_EUNSUPPORTED", category: "profile") { |i, m|
          !m.snapshot?(i) || i.type_bits == FILE_KIND
        },
        rule("data.snapshot", anchor: "file-flags-and-snapshots", scope: "files", status: "FSIMG_EUNSUPPORTED", category: "profile",
             predicate: ->(m, _) { m.inodes.values.none? { m.snapshot?(_1) } }),
        inode_rule("inode.attributes", anchor: "extended-attribute-area") { |i, m| attributes?(i, m) },
        inode_rule("inode.size", anchor: "kinds-and-fields") { |i, m| size?(i, m) },
        inode_rule("inode.nanoseconds", anchor: "times", category: "profile") do |i, m|
          values = [i.fields.atimensec, i.fields.mtimensec, i.fields.ctimensec]
          values << i.fields.birthnsec if m.version == 2
          values.all? { _1.between?(0, 999_999_999) }
        end,
        inode_rule("inode.checksum", anchor: "check-hashes") { |i, m|
          m.version == 1 || m.hashes.nobits?(4) || i.fields.mode.zero? || Crc32c.zeroed(i.raw, 244) == i.fields.ckhash
        },
        inode_rule("inode.device", anchor: "devices-fifos-and-sockets") { |i, m|
          !i.device? || i.fields.pointers.unpack1(m.version == 2 ? "Q<" : "V") != (1 << (m.version == 2 ? 64 : 32)) - 1
        },
        inode_rule("inode.symlink_length", anchor: "symbolic-links", status: "FSIMG_EUNSUPPORTED", category: "profile") { |i, _|
          !i.symlink? || i.size.between?(1, 1024)
        },
        inode_rule("inode.symlink_nul", anchor: "symbolic-links") { |i, _| !i.target || !i.target.include?("\0".b) },
        rule("data.tail", anchor: "content-mapping", scope: %w[directories files], predicate: ->(m, _) {
          m.runs.reject { _1.hole || run_inside?(_1, m) }.map(&:scope).uniq
        }),
        rule("data.directory_hole", anchor: "content-mapping", scope: "directories",
             predicate: ->(m, _) { m.runs.none? { _1.directory && _1.hole } }),
        rule("data.read", anchor: "fragments-blocks-and-groups", scope: %w[open directories files],
             predicate: ->(m, _) { m.missing.uniq }),
        dir_rule("dir.chunk") { |d, _| d.framed },
        dir_rule("dir.record") { |d, _| !d.framed || framed(d) },
        dir_rule("dir.names", anchor: "names") { |d, _| !framed(d) || live(d).all? { name?(_1) } },
        dir_rule("dir.inode") { |d, m| !framed(d) || live(d).all? { _1.type == WHITEOUT_TYPE || m.inodes.key?(_1.ino) } },
        dir_rule("dir.type") { |d, m| !framed(d) || live(d).all? { type?(_1, m) } },
        dir_rule("dir.whiteout", status: "FSIMG_EUNSUPPORTED", category: "profile") { |d, _|
          !framed(d) || live(d).none? { _1.ino == 1 && _1.type == WHITEOUT_TYPE }
        },
        dir_rule("dir.dot", anchor: "dot-entries-and-the-parent-rule") { |d, _| !framed(d) || dot?(d) },
        dir_rule("dir.parent", anchor: "dot-entries-and-the-parent-rule") { |d, _| !framed(d) || parent?(d) },
        dir_rule("dir.unique", anchor: "dot-entries-and-the-parent-rule") { |d, _| !framed(d) || unique?(d) },
        rule("extract.omitted_names", anchor: "names", scope: "destination", status: "FSIMG_EUNSUPPORTED", category: "profile",
              predicate: ->(m, _) { m.omitted_names.empty? })
      ]

      def counts?(m)
        s = m.sb
        free_inodes, directories = s.totals.unpack("q<*").values_at(2, 0)
        s.ncg.positive? && s.fpg >= 3 * s.frag && s.inopb.positive? && s.ipg >= s.inopb &&
          (s.ipg % s.inopb).zero? && s.ncg * s.ipg <= (1 << 32) - s.inopb &&
          s.size_fragments >= 8 * s.frag && s.size_fragments > (s.ncg - 1) * s.fpg &&
          s.size_fragments <= s.ncg * s.fpg && free_inodes.between?(0, s.ncg * s.ipg) &&
          directories.between?(0, s.ncg * s.ipg - free_inodes)
      end
      def offsets?(m)
        s = m.sb
        sblk = ((s.sblockloc + 8192 + s.bsize - 1) / s.bsize) * s.frag
        cblk = sblk + ((8192 + s.bsize - 1) / s.bsize) * s.frag
        iblk = cblk + s.frag
        dblk = iblk + s.ipg * (m.version == 2 ? 256 : 128) / s.fsize
        [s.sblkno, s.cblkno, s.iblkno, s.dblkno] == [sblk, cblk, iblk, dblk] &&
          dblk + (m.version == 1 ? maximum_stagger(s) : 0) <= s.fpg &&
          m.group_start(s.ncg - 1) + dblk <= s.size_fragments &&
          (m.version == 1 ? s.sblockactualloc <= 8192 : [0, 65_536].include?(s.sblockactualloc))
      end
      # Maximize (group & mask) over the existing group indices without
      # walking a potentially hostile ncg. Each candidate first differs
      # from the last index at one set bit, then uses all lower bits.
      def maximum_stagger(s)
        last = [s.ncg - 1, 0].max
        candidates = (0...last.bit_length).filter_map do |bit|
          next if last[bit].zero?

          (last >> (bit + 1) << (bit + 1)) | ((1 << bit) - 1)
        end
        s.old_cgoffset * (candidates + [last]).map { _1 & ~s.old_cgmask }.max
      end
      def summary?(s, version: 2)
        count = (s.cssize + s.fsize - 1) / s.fsize
        group = s.csaddr / s.fpg
        start = Model.group_start(group, sb: s, version:)
        s.cssize == (s.ncg * 16 + s.fsize - 1) / s.fsize * s.fsize && s.csaddr >= 0 &&
          count.positive? && s.csaddr + count <= s.size_fragments && s.csaddr >= start + s.dblkno &&
          group == (s.csaddr + count - 1) / s.fpg
      end
      def group_layout?(m)
        s = m.sb
        (m.version == 2 ? s.old_cpg >= 0 : s.old_cpg.between?(1, s.fpg) && s.old_nrpos == 1) &&
          group_offsets(m).fetch(:nextfreeoff) <= s.cgsize && group_bytes(s) <= s.bsize
      end
      # CGSIZE includes the old cylinder tables for both versions even
      # though UFS2 stores no such tables in its header map layout.
      def group_bytes(s)
        clusters = s.contigsumsize.positive? ?
          4 * s.contigsumsize + (s.fpg / [s.frag, 1].max + 7) / 8 : 0
        168 + 6 * s.old_cpg + (s.ipg + 7) / 8 + (s.fpg + 7) / 8 + 4 + clusters
      end

      def group_offsets(m)
        s = m.sb
        inode_map = 168 + (m.version == 1 ? 6 * s.old_cpg : 0)
        free_map = inode_map + (s.ipg + 7) / 8
        maps_end = free_map + (s.fpg + 7) / 8
        summary = s.contigsumsize.positive? ? (maps_end + 3) / 4 * 4 - 4 : 0
        clusters = s.contigsumsize.positive? ? summary + 4 * (s.contigsumsize + 1) : 0
        last = s.contigsumsize.positive? ? clusters + (s.fpg / [s.frag, 1].max + 7) / 8 : maps_end
        { iusedoff: inode_map, freeoff: free_map, nextfreeoff: last,
          old_btotoff: m.version == 1 ? 168 : 0, old_boff: m.version == 1 ? 168 + 4 * s.old_cpg : 0,
          clustersumoff: summary, clusteroff: clusters }
      end
      def group_scope(g, m) = g.index.zero? ? "open" : "directories"
      def group_header?(g, m)
        h = g.fields
        h.magic == 0x090255 && h.cgx == g.index &&
          group_offsets(m).all? { |name, expected| h.public_send(name) == expected }
      end
      def size?(i, m)
        s = m.sb
        capacity = s.bsize * (12 + s.nindir + s.nindir**2 + s.nindir**3) - 1
        limit = [s.maxfilesize, capacity].min
        limit = [limit, 0x40000000 * s.bsize - 1].min if m.version == 1
        return false unless i.size < 1 << 63 && i.size <= limit
        return i.size.positive? && (i.size % 512).zero? && i.size <= 0x7FFFFFFF if i.directory?
        return i.size.zero? if [FIFO_KIND, CHAR_DEVICE_KIND, BLOCK_DEVICE_KIND, SOCKET_KIND].include?(i.type_bits)

        true
      end
      def attributes?(i, m)
        return true if m.version == 1 || m.snapshot?(i)
        return false if i.fields.extsize > 2 * m.sb.bsize

        i.fields.extpointers.unpack("q<*").each_with_index.all? do |address, index|
          remaining = i.fields.extsize - index * m.sb.bsize
          next address.zero? if remaining <= 0

          fragments = ([remaining, m.sb.bsize].min + m.sb.fsize - 1) / m.sb.fsize
          run_inside?(Run.new(address:, fragments:, scope: i.scope, hole: false, directory: false), m)
        end
      end
      def run_inside?(run, m) = m.valid_run?(run.address, run.fragments)
      def name?(e) = e.namlen.between?(1, 255) && e.name.bytesize == e.namlen && !e.name.match?(%r{[/\0]}n)
      def type?(e, m)
        return e.ino == 1 if e.type == WHITEOUT_TYPE
        return false if e.ino == 1

        inode = m.inodes[e.ino]
        e.type.zero? || (inode && e.type == inode.type_bits >> 12)
      end
      def dot?(d)
        names = d.entries.map(&:name)
        names.first(2) == %w[. ..] && names.drop(2).none? { %w[. ..].include?(_1) }
      end
      def parent?(d)
        entries = d.entries
        entries.first&.ino == d.inode.ino && entries[1]&.ino == d.parent &&
          entries.drop(2).reject { _1.ino.zero? }.none? { [d.inode.ino, d.parent].include?(_1.ino) }
      end
      def unique?(d)
        entries = live(d)
        names = entries.map(&:name)
        keys = entries.select { [0, 4].include?(_1.type) && !%w[. ..].include?(_1.name) }.map(&:ino)
        names.uniq.size == names.size && keys.uniq.size == keys.size
      end
    end
  end
end
