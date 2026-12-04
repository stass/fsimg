#!/usr/bin/env ruby
# frozen_string_literal: true

# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

# Print the structure of a FreeBSD UFS1 or UFS2 volume: every superblock
# candidate the probe examines and why it stands or not, every field of the
# standing superblock, its check hash, the volume state, the derived group
# geometry, and for each cylinder group its header, its check hash, the
# counts recomputed from its maps, its summary-area entry and its backup
# superblock compared with the primary.
#
#   ufsinspect.rb [--offset BYTES] [--group N] [--summary] IMAGE
#
#   --offset BYTES  the volume starts this many bytes into IMAGE (a partition)
#   --group N       dump only group N; the volume totals are then not compared
#   --summary       leave out the structure dumps: print the probe, state,
#                   geometry, problems and one verdict per group
#
# The inspector is written from specs/design-ufs.md and FreeBSD's
# sys/ufs/ffs/fs.h and shares no code with lib/. It is a development oracle
# for the format design. Output is plain text, one `name value` line at a
# time under `[section]` headers, and depends only on the image, so two runs
# can be diffed. Each rule the image breaks is a `problem:` line and the dump
# goes on where the geometry still allows it; a read outside the volume
# inside one group is such a problem, and the walk moves to the next group.
# A feature the design refuses as unsupported is an `unsupported:` line. A
# volume without a standing superblock, a read outside the volume before the
# groups, or a geometry too broken to walk the groups is an error: the
# message goes to standard error.
#
# The rules checked are the superblock checks of validate_sblock() (fatal
# and non-critical), the named refusals and volume state of the design, the
# group header compared whole with the header pass 5 of fsck_ffs derives
# (the directory count is taken from the stored header until inodes are
# read), the maps' stray bits, the cluster map and summary, the summary area
# and the totals, and the backup superblocks' layout fields and check hashes.
#
# Exit status: 0 clean, 1 an error or a `problem:` line, 2 an unsupported
# feature and no problem.
#
# Checking it against FreeBSD (dumpfs and fsck_ffs read a plain file
# unprivileged; makefs keeps no check hashes, newfs does):
#
#   makefs -t ffs -s 64m -o version=2 ufs2.img dir
#   makefs -t ffs -s 64m -o version=1 ufs1.img dir
#   makefs -t ffs -s 160m -o version=2,bsize=16384,fsize=2048 ufs2-16k.img dir
#   dumpfs ufs2.img > ufs2.dumpfs; fsck_ffs -n -f ufs2.img
#   ufsinspect.rb ufs2.img   # compare field by field with ufs2.dumpfs
#
# Part 2 extends this file with inodes, block maps and directories: it adds
# its decoders beside GroupHeader and its sections to Inspector#run after
# the groups, reading through Volume and placing structures with Geometry
# (whose fields are taken from the superblock in Geometry.from).
require "optparse"

module UfsInspect
  class Error < StandardError; end

  # A volume the design refuses as unsupported, where decoding cannot go on.
  class Unsupported < Error; end

  SBLOCK_BYTES = 1376         # sizeof(struct fs)
  SBLOCK_SPAN = 8192          # SBLOCKSIZE: bytes reserved for a superblock
  UFS2_HOME = 65_536            # the one place a UFS2 superblock claims
  UFS1_HOME_MAX = 8192          # a UFS1 superblock claims 8192 or 0
  PROBE_LOCATIONS = [65_536, 8192, 0, 262_144].freeze
  RECOVERY_OFFSET = 65_536 - 20 # struct fsrecovery ends at the UFS2 home
  UFS1_MAGIC = 0x011954
  UFS2_MAGIC = 0x19540119
  CG_MAGIC = 0x090255
  CG_HEADER_BYTES = 168       # sizeof(struct cg)
  CSUM_BYTES = 16             # sizeof(struct csum)
  MAXFRAG = 8
  FS_MAXCONTIG = 16
  SB_CKHASH_OFFSET = 1304
  CG_CKHASH_OFFSET = 132
  CRC32C_SEED = 0xFFFF_FFFF
  APPLE_LABEL_OFFSET = 7168
  APPLE_LABEL_MAGIC = 0x4c41424c # "LABL"
  AVFILESIZ = 16_384          # fs_avgfilesize default
  AFPDIR = 64                 # fs_avgfpdir default

  FS_UNCLEAN = 0x001
  FS_NEEDSFSCK = 0x004
  FS_SUJ = 0x008
  FS_GJOURNAL = 0x040
  FS_FLAGS_UPDATED = 0x080
  FS_NFS4ACLS = 0x100
  FS_METACKHASH = 0x200
  FS_ACCEPTED = 0x7FF         # the bits of the design's flags table it accepts
  CK_SUPERBLOCK = 0x01
  CK_CYLGRP = 0x02
  CK_INODE = 0x04

  FS_FLAGS = {
    0x001 => "UNCLEAN", 0x002 => "DOSOFTDEP", 0x004 => "NEEDSFSCK", 0x008 => "SUJ",
    0x010 => "ACLS", 0x020 => "MULTILABEL", 0x040 => "GJOURNAL", 0x080 => "FLAGS_UPDATED",
    0x100 => "NFS4ACLS", 0x200 => "METACKHASH", 0x400 => "TRIM",
    0x0100_0000 => "INDEXDIRS", 0x0200_0000 => "VARBLKSIZE", 0x0400_0000 => "COOLOPT1",
    0x0800_0000 => "COOLOPT2", 0x1000_0000 => "COOLOPT3", 0x2000_0000 => "COOLOPT4",
    0x4000_0000 => "COOLOPT5", 0x8000_0000 => "COOLOPT6"
  }.freeze
  CK_FLAGS = { 0x01 => "SUPERBLOCK", 0x02 => "CYLGRP", 0x04 => "INODE", 0x08 => "INDIR", 0x10 => "DIR" }.freeze
  CSUM_NAMES = %w[cs_ndir cs_nbfree cs_nifree cs_nffree cs_numclusters cs_spare0 cs_spare1 cs_spare2].freeze

  # What the 32-bit word at superblock offset 1372 says, read little-endian.
  # `homes` are the locations at which a candidate with this magic stands;
  # `outcome` is :read, :unsupported or :corrupt.
  Identity = Data.define(:name, :homes, :big_endian, :outcome)
  IDENTITIES = {
    UFS2_MAGIC => Identity.new(name: "ufs2", homes: [65_536], big_endian: false, outcome: :read),
    UFS1_MAGIC => Identity.new(name: "ufs1", homes: [8192, 0], big_endian: false, outcome: :read),
    0x19015419 => Identity.new(name: "ufs2-big-endian", homes: [65_536], big_endian: true, outcome: :unsupported),
    0x54190100 => Identity.new(name: "ufs1-big-endian", homes: [8192, 0], big_endian: true, outcome: :unsupported),
    0x19012038 => Identity.new(name: "netbsd-ufs2-extattr", homes: [65_536],
                               big_endian: false, outcome: :unsupported),
    0x38200119 => Identity.new(name: "netbsd-ufs2-extattr-big-endian", homes: [65_536],
                               big_endian: true, outcome: :unsupported),
    0x19960408 => Identity.new(name: "unfinished-newfs", homes: [65_536, 8192, 0], big_endian: false,
                               outcome: :corrupt)
  }.freeze

  # ---- structure layouts ------------------------------------------------

  # Pack directive and width of each field type; all fields are little-endian.
  TYPES = {
    i8: ["c", 1], u8: ["C", 1], i16: ["s<", 2], u16: ["S<", 2],
    i32: ["l<", 4], u32: ["L<", 4], i64: ["q<", 8], u64: ["Q<", 8], bytes: ["a", 1]
  }.freeze

  # One field of an on-disk structure. `count` makes it an array (or, for
  # :bytes, a byte string of that length); `show` says how it prints.
  Field = Data.define(:name, :offset, :type, :count, :show) do
    def width = TYPES.fetch(type).last
    def size = width * (count || 1)
    def mask = (1 << (8 * width)) - 1

    def decode(raw)
      return raw.byteslice(offset, count) if type == :bytes

      directive = TYPES.fetch(type).first
      count ? raw.unpack("@#{offset}#{directive}#{count}") : raw.unpack1("@#{offset}#{directive}")
    end
  end

  # Rows are [name, offset, type, count, show]; count and show are optional.
  def self.fields(rows) =
    rows.map { |name, offset, type, count = nil, show = :dec| Field.new(name:, offset:, type:, count:, show:) }.freeze

  # A layout table must tile its structure exactly; a gap or overlap is a
  # defect in this file, caught when it loads.
  def self.check_tiling(fields, total)
    ends = fields.each_cons(2).all? { |a, b| a.offset + a.size == b.offset }
    return if ends && fields.first.offset.zero? && fields.last.offset + fields.last.size == total

    raise Error, "field table does not tile #{total} bytes"
  end

  # struct fs, as sys/ufs/ffs/fs.h declares it and specs/design-ufs.md
  # tabulates it.
  SB_FIELDS = fields([
    [:fs_firstfield, 0, :i32], [:fs_unused_1, 4, :i32],
    [:fs_sblkno, 8, :i32], [:fs_cblkno, 12, :i32], [:fs_iblkno, 16, :i32], [:fs_dblkno, 20, :i32],
    [:fs_old_cgoffset, 24, :i32], [:fs_old_cgmask, 28, :i32, nil, :hex],
    [:fs_old_time, 32, :i32, nil, :time], [:fs_old_size, 36, :i32], [:fs_old_dsize, 40, :i32],
    [:fs_ncg, 44, :u32], [:fs_bsize, 48, :i32], [:fs_fsize, 52, :i32], [:fs_frag, 56, :i32],
    [:fs_minfree, 60, :i32], [:fs_old_rotdelay, 64, :i32], [:fs_old_rps, 68, :i32],
    [:fs_bmask, 72, :i32, nil, :hex], [:fs_fmask, 76, :i32, nil, :hex],
    [:fs_bshift, 80, :i32], [:fs_fshift, 84, :i32],
    [:fs_maxcontig, 88, :i32], [:fs_maxbpg, 92, :i32],
    [:fs_fragshift, 96, :i32], [:fs_fsbtodb, 100, :i32], [:fs_sbsize, 104, :i32],
    [:fs_spare1, 108, :i32, 2], [:fs_nindir, 116, :i32], [:fs_inopb, 120, :u32],
    [:fs_old_nspf, 124, :i32], [:fs_optim, 128, :i32], [:fs_old_npsect, 132, :i32],
    [:fs_old_interleave, 136, :i32], [:fs_old_trackskew, 140, :i32],
    [:fs_id, 144, :u32, 2, :hex], [:fs_old_csaddr, 152, :i32],
    [:fs_cssize, 156, :i32], [:fs_cgsize, 160, :i32], [:fs_spare2, 164, :i32],
    [:fs_old_nsect, 168, :i32], [:fs_old_spc, 172, :i32], [:fs_old_ncyl, 176, :i32],
    [:fs_old_cpg, 180, :i32], [:fs_ipg, 184, :u32], [:fs_fpg, 188, :i32],
    [:fs_old_cstotal, 192, :i32, 4, :csum],
    [:fs_fmod, 208, :i8], [:fs_clean, 209, :i8], [:fs_ronly, 210, :i8],
    [:fs_old_flags, 211, :u8, nil, :fs_flags],
    [:fs_fsmnt, 212, :bytes, 468, :text], [:fs_volname, 680, :bytes, 32, :text],
    [:fs_swuid, 712, :u64], [:fs_pad, 720, :i32], [:fs_cgrotor, 724, :i32],
    # fs_ocsp[] and fs_si: in-core pointers whose split depends on the
    # pointer size of the writer; 128 bytes in all.
    [:fs_ocsp, 728, :bytes, 128, :blob],
    [:fs_old_cpc, 856, :i32], [:fs_maxbsize, 860, :i32],
    [:fs_unrefs, 864, :i64], [:fs_providersize, 872, :i64], [:fs_metaspace, 880, :i64],
    [:fs_save_maxfilesize, 888, :u64], [:fs_sparecon64, 896, :i64, 12],
    [:fs_sblockactualloc, 992, :i64], [:fs_sblockloc, 1000, :i64],
    [:fs_cstotal, 1008, :i64, 8, :csum],
    [:fs_time, 1072, :i64, nil, :time], [:fs_size, 1080, :i64], [:fs_dsize, 1088, :i64],
    [:fs_csaddr, 1096, :i64], [:fs_pendingblocks, 1104, :i64], [:fs_pendinginodes, 1112, :u32],
    [:fs_snapinum, 1116, :u32, 20], [:fs_avgfilesize, 1196, :u32], [:fs_avgfpdir, 1200, :u32],
    [:fs_available_spare, 1204, :u32], [:fs_mtime, 1208, :i64, nil, :time],
    [:fs_sujfree, 1216, :i32], [:fs_sparecon32, 1220, :i32, 21],
    [:fs_ckhash, 1304, :u32, nil, :hex], [:fs_metackhash, 1308, :u32, nil, :ck_flags],
    [:fs_flags, 1312, :u32, nil, :fs_flags], [:fs_contigsumsize, 1316, :i32],
    [:fs_maxsymlinklen, 1320, :i32], [:fs_old_inodefmt, 1324, :i32],
    [:fs_maxfilesize, 1328, :u64], [:fs_qbmask, 1336, :i64, nil, :hex], [:fs_qfmask, 1344, :i64, nil, :hex],
    [:fs_state, 1352, :i32], [:fs_old_postblformat, 1356, :i32], [:fs_old_nrpos, 1360, :i32],
    [:fs_spare5, 1364, :i32, 2], [:fs_magic, 1372, :u32, nil, :hex]
  ])
  check_tiling(SB_FIELDS, SBLOCK_BYTES)
  SB_FIELD = SB_FIELDS.to_h { [_1.name, _1] }.freeze

  # struct cg, the fixed 168 bytes before a group's maps.
  CG_FIELDS = fields([
    [:cg_firstfield, 0, :i32], [:cg_magic, 4, :u32, nil, :hex], [:cg_old_time, 8, :i32, nil, :time],
    [:cg_cgx, 12, :u32], [:cg_old_ncyl, 16, :i16], [:cg_old_niblk, 18, :i16], [:cg_ndblk, 20, :u32],
    [:cg_cs, 24, :i32, 4, :csum], [:cg_rotor, 40, :u32], [:cg_frotor, 44, :u32], [:cg_irotor, 48, :u32],
    [:cg_frsum, 52, :u32, MAXFRAG], [:cg_old_btotoff, 84, :i32], [:cg_old_boff, 88, :i32],
    [:cg_iusedoff, 92, :u32], [:cg_freeoff, 96, :u32], [:cg_nextfreeoff, 100, :u32],
    [:cg_clustersumoff, 104, :u32], [:cg_clusteroff, 108, :u32], [:cg_nclusterblks, 112, :u32],
    [:cg_niblk, 116, :u32], [:cg_initediblk, 120, :u32], [:cg_unrefs, 124, :u32],
    [:cg_sparecon32, 128, :i32, 1], [:cg_ckhash, 132, :u32, nil, :hex], [:cg_time, 136, :i64, nil, :time],
    [:cg_sparecon64, 144, :i64, 3]
  ])
  check_tiling(CG_FIELDS, CG_HEADER_BYTES)

  # The fields a backup superblock must share with the primary: those that
  # fix the layout (design-ufs.md, Verification, Superblocks). Every other
  # field is compared for information only.
  COPY_LAYOUT_FIELDS = %i[
    fs_magic fs_sblkno fs_cblkno fs_iblkno fs_dblkno fs_old_cgoffset fs_old_cgmask
    fs_ncg fs_bsize fs_fsize fs_frag fs_bmask fs_fmask fs_bshift fs_fshift fs_fragshift
    fs_fsbtodb fs_sbsize fs_nindir fs_inopb fs_cssize fs_cgsize fs_old_cpg fs_ipg fs_fpg
    fs_contigsumsize fs_size fs_sblockloc fs_qbmask fs_qfmask
  ].freeze

  # The decoded superblock. Members are generated from SB_FIELDS, one per
  # field, holding the stored value.
  Superblock = Data.define(*SB_FIELDS.map(&:name)) do
    def self.decode(raw) = new(**SB_FIELDS.to_h { [_1.name, _1.decode(raw)] })

    def ufs2? = fs_magic == UFS2_MAGIC
    def version = ufs2? ? "ufs2" : "ufs1"
    def keeps_hash?(bit) = fs_flags.anybits?(FS_METACKHASH) && fs_metackhash.anybits?(bit)
    def clean? = fs_clean == 1 && !fs_flags.anybits?(FS_UNCLEAN | FS_NEEDSFSCK)

    # ffs_oldfscompat_read() applied to a copy: a superblock predating the
    # flags word at 1312 takes its flags from offset 211 and claims
    # `location`; a UFS1 superblock is brought to the current form; and a
    # zero allocation hint takes its default.
    def compat(location)
      updated = fs_old_flags.anybits?(FS_FLAGS_UPDATED)
      sb = updated ? self : with(fs_flags: fs_old_flags, fs_old_flags: fs_old_flags | FS_FLAGS_UPDATED,
                                 fs_sblockloc: location)
      sb = sb.ufs1_compat if fs_magic == UFS1_MAGIC
      sb.with(fs_avgfilesize: sb.fs_avgfilesize.zero? ? AVFILESIZ : sb.fs_avgfilesize,
              fs_avgfpdir: sb.fs_avgfpdir.zero? ? AFPDIR : sb.fs_avgfpdir)
    end

    # A UFS1 superblock whose fs_maxbsize differs from fs_bsize takes its
    # 64-bit time, sizes, summary address and totals from their 32-bit
    # forms; a 4.2BSD inode format fixes the file-size limit and masks; and
    # fs_maxfilesize is held to 2^31 blocks less one byte.
    def ufs1_compat
      sb = self
      unless fs_maxbsize == fs_bsize
        sb = sb.with(fs_maxbsize: fs_bsize, fs_time: fs_old_time, fs_size: fs_old_size, fs_dsize: fs_old_dsize,
                     fs_csaddr: fs_old_csaddr, fs_cstotal: fs_old_cstotal + fs_cstotal.drop(4))
      end
      sb = sb.with(fs_maxfilesize: (1 << 31) - 1, fs_qbmask: ~fs_bmask, fs_qfmask: ~fs_fmask) if fs_old_inodefmt < 2
      sb.with(fs_save_maxfilesize: sb.fs_maxfilesize,
              fs_maxfilesize: [sb.fs_maxfilesize, 0x8000_0000 * fs_bsize - 1].min)
    end
  end

  # A cylinder group header. Members are generated from CG_FIELDS.
  GroupHeader = Data.define(*CG_FIELDS.map(&:name)) do
    def self.decode(raw) = new(**CG_FIELDS.to_h { [_1.name, _1.decode(raw)] })
  end

  # The all-zero header a derived header starts from.
  ZERO_HEADER = GroupHeader.decode(("\0" * CG_HEADER_BYTES).b)

  # A refusal the design names: outcome :unsupported or :corrupt.
  Refusal = Data.define(:outcome, :text)

  # The four counts summed over the groups walked so far, over their headers
  # and over their summary-area entries; `complete` is false once a group
  # could not be read.
  GroupTotals = Data.define(:header, :area, :complete) do
    def self.zero = new(header: [0] * 4, area: [0] * 4, complete: true)

    def add(counts)
      return with(complete: false) if counts.nil?

      with(header: header.zip(counts[:header]).map(&:sum), area: area.zip(counts[:area]).map(&:sum))
    end
  end

  # One superblock candidate the probe examined (design-ufs.md, Superblock
  # locations and probe identity). `identity` and `claim` are nil when the
  # location holds no recognized magic or lies outside the volume.
  Candidate = Data.define(:location, :word, :identity, :claim, :stands, :reason)

  # Where each group's map regions lie, derived from the superblock the way
  # newfs's initcg() and pass 5 of fsck_ffs compute them. Offsets are bytes
  # from the start of the group header block; an absent region is 0.
  CgLayout = Data.define(:btotoff, :boff, :iusedoff, :freeoff, :nextfreeoff, :clustersumoff, :clusteroff,
                         :inomap_bytes, :fragmap_bytes, :clustermap_bytes) do
    def self.derive(sb)
      ufs1_tables = sb.ufs2? ? 0 : sb.fs_old_cpg * (4 + 2 * sb.fs_old_nrpos)
      btotoff = sb.ufs2? ? 0 : CG_HEADER_BYTES
      boff = sb.ufs2? ? 0 : CG_HEADER_BYTES + 4 * sb.fs_old_cpg
      iusedoff = CG_HEADER_BYTES + ufs1_tables
      inomap_bytes = UfsInspect.ceil_div(sb.fs_ipg, 8)
      fragmap_bytes = UfsInspect.ceil_div(sb.fs_fpg, 8)
      freeoff = iusedoff + inomap_bytes
      maps_end = freeoff + fragmap_bytes
      return new(btotoff:, boff:, iusedoff:, freeoff:, nextfreeoff: maps_end, clustersumoff: 0, clusteroff: 0,
                 inomap_bytes:, fragmap_bytes:, clustermap_bytes: 0) unless sb.fs_contigsumsize.positive?

      # The cluster summary's unused entry 0 may overlap the map's last bytes.
      clustersumoff = UfsInspect.roundup(maps_end, 4) - 4
      clusteroff = clustersumoff + 4 * (sb.fs_contigsumsize + 1)
      clustermap_bytes = UfsInspect.ceil_div(sb.fs_fpg / sb.fs_frag, 8)
      new(btotoff:, boff:, iusedoff:, freeoff:, nextfreeoff: clusteroff + clustermap_bytes, clustersumoff:,
          clusteroff:, inomap_bytes:, fragmap_bytes:, clustermap_bytes:)
    end
  end

  # The validated geometry: sizes and the macros of fs.h that place each
  # group's structures. Fragment addresses are volume-relative.
  Geometry = Data.define(:ufs2, :fsize, :bsize, :frag, :fpg, :ipg, :ncg, :size, :sblkno, :cblkno, :iblkno,
                         :dblkno, :cgoffset, :cgmask, :csaddr, :cssize, :cgsize, :contigsumsize, :old_cpg,
                         :cg_layout) do
    def self.from(sb)
      new(ufs2: sb.ufs2?, fsize: sb.fs_fsize, bsize: sb.fs_bsize, frag: sb.fs_frag, fpg: sb.fs_fpg,
          ipg: sb.fs_ipg, ncg: sb.fs_ncg, size: sb.fs_size, sblkno: sb.fs_sblkno, cblkno: sb.fs_cblkno,
          iblkno: sb.fs_iblkno, dblkno: sb.fs_dblkno, cgoffset: sb.fs_old_cgoffset, cgmask: sb.fs_old_cgmask,
          csaddr: sb.fs_csaddr, cssize: sb.fs_cssize, cgsize: sb.fs_cgsize, contigsumsize: sb.fs_contigsumsize,
          old_cpg: sb.fs_old_cpg, cg_layout: CgLayout.derive(sb))
    end

    def cgbase(cgx) = fpg * cgx
    # UFS1 staggers a group's structures by fs_old_cgoffset per masked index.
    def cgstart(cgx) = ufs2 ? cgbase(cgx) : cgbase(cgx) + cgoffset * (cgx & ~cgmask)
    def cgsblock(cgx) = cgstart(cgx) + sblkno
    def cgtod(cgx) = cgstart(cgx) + cblkno
    def cgimin(cgx) = cgstart(cgx) + iblkno
    def cgdmin(cgx) = cgstart(cgx) + dblkno
    def ndblk(cgx) = [fpg, size - cgbase(cgx)].min
    def bytes(frags) = frags * fsize
    def dtog(frag_address) = frag_address / fpg
    def summary_frags = (cssize + fsize - 1) / fsize
  end

  # Counts recomputed from one group's stored maps, as pass 5 of fsck_ffs
  # derives them: whole free blocks, free fragments in partly free blocks
  # and their run lengths, used inodes, and the cluster map and summary.
  # `inode_map` and `frag_map` are the stored maps cut to the group's
  # inodes and fragments, as "0"/"1" strings.
  Recount = Data.define(:nbfree, :nffree, :frsum, :inode_map, :frag_map, :inodes_stray, :frags_stray,
                        :cluster_bits, :cluster_sum)

  # ---- checks ------------------------------------------------------------

  CRC32C_TABLE = Array.new(256) do |n|
    8.times.reduce(n) { |c, _| c.odd? ? (c >> 1) ^ 0x82F63B78 : c >> 1 }
  end.freeze

  module_function

  # CRC-32C as FreeBSD's calculate_crc32c(): the register is returned
  # without a final complement.
  def crc32c(seed, bytes) = bytes.each_byte.reduce(seed) { |c, b| CRC32C_TABLE[(c ^ b) & 0xFF] ^ (c >> 8) }

  # The check hash of a structure whose stored hash is at `at`: CRC-32C with
  # an all-ones seed over the bytes, the hash word taken as zero.
  def ckhash(bytes, at:) =
    crc32c(CRC32C_SEED, bytes.byteslice(0, at) + ("\0" * 4).b + bytes.byteslice(at + 4..))

  def power_of_two?(value) = value.positive? && (value & (value - 1)).zero?
  def ceil_div(value, unit) = (value + unit - 1) / unit
  def roundup(value, unit) = ceil_div(value, unit) * unit

  # The texts of the failed rules among [text, ok] pairs.
  def failed(rules) = rules.reject(&:last).map(&:first)
  def log2(value) = value.bit_length - 1

  # The checks of validate_sblock() that the group walk depends on, with the
  # claimed location in sb.fs_sblockloc. Returns the failures; the sizes are
  # checked first because every later rule divides by them.
  def geometry_failures(sb)
    sizes = failed(size_rules(sb))
    return sizes unless sizes.empty?

    failed(shape_rules(sb) + offset_rules(sb) + ufs1_rules(sb) + cg_layout_rules(sb) + summary_rules(sb))
  end

  def size_rules(sb)
    [
      ["fs_fsize #{sb.fs_fsize} is not a power of two of at least 512", power_of_two?(sb.fs_fsize) && sb.fs_fsize >= 512],
      ["fs_bsize #{sb.fs_bsize} is not a power of two from 4096 to 65536",
       power_of_two?(sb.fs_bsize) && sb.fs_bsize.between?(4096, 65_536)],
      ["fs_frag #{sb.fs_frag} is not 1, 2, 4 or 8", [1, 2, 4, 8].include?(sb.fs_frag)],
      ["fs_fsize * fs_frag #{sb.fs_fsize * sb.fs_frag} differs from fs_bsize", sb.fs_fsize * sb.fs_frag == sb.fs_bsize],
      ["fs_fpg #{sb.fs_fpg} is below 3 * fs_frag", sb.fs_fpg >= 3 * sb.fs_frag],
      ["fs_ncg is 0", sb.fs_ncg >= 1],
      ["fs_ipg is 0", sb.fs_ipg >= 1]
    ]
  end

  def shape_rules(sb)
    inopb = sb.fs_bsize / (sb.ufs2? ? 256 : 128)
    [
      ["fs_sbsize #{sb.fs_sbsize} is not a multiple of 512 from 1376 to 8192",
       sb.fs_sbsize.between?(SBLOCK_BYTES, SBLOCK_SPAN) && (sb.fs_sbsize % 512).zero?],
      ["fs_inopb #{sb.fs_inopb} is not #{inopb}", sb.fs_inopb == inopb],
      ["fs_ipg #{sb.fs_ipg} is not a multiple of fs_inopb", (sb.fs_ipg % inopb).zero?],
      ["fs_ipg * fs_ncg exceeds 2^32 - fs_inopb", sb.fs_ipg * sb.fs_ncg <= (1 << 32) - inopb],
      ["fs_size #{sb.fs_size} is below 8 * fs_frag", sb.fs_size >= 8 * sb.fs_frag],
      ["fs_size #{sb.fs_size} is not in ((fs_ncg - 1) * fs_fpg, fs_ncg * fs_fpg]",
       sb.fs_size > (sb.fs_ncg - 1) * sb.fs_fpg && sb.fs_size <= sb.fs_ncg * sb.fs_fpg],
      ["fs_contigsumsize #{sb.fs_contigsumsize} is not from 0 to #{FS_MAXCONTIG}",
       sb.fs_contigsumsize.between?(0, FS_MAXCONTIG)]
    ]
  end

  # The four group offsets follow from the claim and the sizes, and the
  # group header block fits in a block.
  def offset_rules(sb)
    sblkno = roundup(ceil_div(sb.fs_sblockloc + SBLOCK_SPAN, sb.fs_fsize), sb.fs_frag)
    cblkno = sblkno + roundup(ceil_div(SBLOCK_SPAN, sb.fs_fsize), sb.fs_frag)
    inopf = [sb.fs_inopb / sb.fs_frag, 1].max
    dblkno = cblkno + sb.fs_frag + sb.fs_ipg / inopf
    [
      ["fs_sblkno #{sb.fs_sblkno} is not #{sblkno}", sb.fs_sblkno == sblkno],
      ["fs_cblkno #{sb.fs_cblkno} is not #{cblkno}", sb.fs_cblkno == cblkno],
      ["fs_iblkno #{sb.fs_iblkno} is not #{cblkno + sb.fs_frag}", sb.fs_iblkno == cblkno + sb.fs_frag],
      ["fs_dblkno #{sb.fs_dblkno} is not #{dblkno}", sb.fs_dblkno == dblkno],
      ["fs_dblkno #{sb.fs_dblkno} exceeds fs_fpg", sb.fs_dblkno <= sb.fs_fpg],
      ["fs_cgsize #{sb.fs_cgsize} is not a multiple of fs_fsize up to fs_bsize",
       sb.fs_cgsize.between?(sb.fs_fsize, sb.fs_bsize) && (sb.fs_cgsize % sb.fs_fsize).zero?]
    ]
  end

  def ufs1_rules(sb)
    return [] if sb.ufs2?

    [
      ["fs_old_cgoffset #{sb.fs_old_cgoffset} is negative", !sb.fs_old_cgoffset.negative?],
      ["fs_old_cgoffset is set with a non-negative fs_old_cgmask",
       !(sb.fs_old_cgoffset.positive? && (~sb.fs_old_cgmask).negative?)],
      ["fs_old_cgoffset * ~fs_old_cgmask exceeds fs_fpg", sb.fs_old_cgoffset * ~sb.fs_old_cgmask <= sb.fs_fpg]
    ] + ufs1_table_rules(sb)
  end

  # The sizes of the two unused UFS1 tables, which place the group maps.
  def ufs1_table_rules(sb)
    [
      ["fs_old_cpg #{sb.fs_old_cpg} is not from 1 to fs_fpg", sb.fs_old_cpg.between?(1, sb.fs_fpg)],
      ["fs_old_nrpos #{sb.fs_old_nrpos} is not 1", sb.fs_old_nrpos == 1]
    ]
  end

  # The derived maps end inside fs_cgsize; derivable only once the UFS1
  # table sizes hold.
  def cg_layout_rules(sb)
    return [] unless sb.ufs2? || failed(ufs1_table_rules(sb)).empty?

    layout = CgLayout.derive(sb)
    [["the derived group maps end at #{layout.nextfreeoff}, past fs_cgsize #{sb.fs_cgsize}",
      layout.nextfreeoff <= sb.fs_cgsize]]
  end

  # The summary area lies inside the volume, in one group's data area, and
  # holds one 16-byte entry per group rounded up to a fragment.
  def summary_rules(sb)
    geo = Geometry.from(sb)
    frags = geo.summary_frags
    group = geo.dtog(sb.fs_csaddr)
    [
      ["fs_cssize #{sb.fs_cssize} is not #{roundup(sb.fs_ncg * CSUM_BYTES, sb.fs_fsize)}",
       sb.fs_cssize == roundup(sb.fs_ncg * CSUM_BYTES, sb.fs_fsize)],
      ["fs_csaddr #{sb.fs_csaddr} with #{frags} fragments is not inside the volume",
       !sb.fs_csaddr.negative? && sb.fs_csaddr + frags <= sb.fs_size],
      ["fs_csaddr #{sb.fs_csaddr} is before the data area of group #{group}",
       sb.fs_csaddr.negative? || sb.fs_csaddr >= geo.cgdmin(group)],
      ["the summary area crosses out of group #{group}", geo.dtog(sb.fs_csaddr + frags) <= group]
    ]
  end

  # The other fatal checks of validate_sblock(): shifts, masks and counts
  # per block that must agree with the sizes, the cluster settings, the
  # primary's recorded location and the ranges of the totals. They do not
  # place anything, so the walk goes on when one fails. Run on a superblock
  # that passed geometry_failures().
  def consistency_failures(sb)
    pointer = sb.ufs2? ? 8 : 4
    maxbsize = sb.fs_maxbsize.zero? ? sb.fs_bsize : sb.fs_maxbsize
    inodes = sb.fs_ipg * sb.fs_ncg
    ndir, _, nifree = sb.fs_cstotal
    failed([
      ["fs_bshift #{sb.fs_bshift} is not #{log2(sb.fs_bsize)}", sb.fs_bshift == log2(sb.fs_bsize)],
      ["fs_fshift #{sb.fs_fshift} is not #{log2(sb.fs_fsize)}", sb.fs_fshift == log2(sb.fs_fsize)],
      ["fs_fragshift #{sb.fs_fragshift} is not #{log2(sb.fs_frag)}", sb.fs_fragshift == log2(sb.fs_frag)],
      ["fs_fsbtodb #{sb.fs_fsbtodb} is not #{log2(sb.fs_fsize / 512)}", sb.fs_fsbtodb == log2(sb.fs_fsize / 512)],
      ["fs_bmask #{sb.fs_bmask} is not ~(fs_bsize - 1)", sb.fs_bmask == ~(sb.fs_bsize - 1)],
      ["fs_fmask #{sb.fs_fmask} is not ~(fs_fsize - 1)", sb.fs_fmask == ~(sb.fs_fsize - 1)],
      ["fs_qbmask #{sb.fs_qbmask} is not ~fs_bmask", sb.fs_qbmask == ~sb.fs_bmask],
      ["fs_qfmask #{sb.fs_qfmask} is not ~fs_fmask", sb.fs_qfmask == ~sb.fs_fmask],
      ["fs_nindir #{sb.fs_nindir} is not #{sb.fs_bsize / pointer}", sb.fs_nindir == sb.fs_bsize / pointer],
      ["fs_maxsymlinklen #{sb.fs_maxsymlinklen} is not #{15 * pointer}", sb.fs_maxsymlinklen == 15 * pointer],
      ["fs_maxbsize #{sb.fs_maxbsize} is not a power of two from fs_bsize to #{FS_MAXCONTIG} * fs_bsize",
       power_of_two?(maxbsize) && maxbsize.between?(sb.fs_bsize, FS_MAXCONTIG * sb.fs_bsize)],
      ["fs_contigsumsize #{sb.fs_contigsumsize} is set with fs_maxcontig 0",
       !(sb.fs_maxcontig.zero? && sb.fs_contigsumsize != 0)],
      ["fs_contigsumsize #{sb.fs_contigsumsize} is not min(fs_maxcontig, #{FS_MAXCONTIG})",
       !(sb.fs_maxcontig > 1 && sb.fs_contigsumsize != [sb.fs_maxcontig, FS_MAXCONTIG].min)],
      ["fs_sblockactualloc #{sb.fs_sblockactualloc} is not a place this version records",
       sb.ufs2? ? [UFS2_HOME, 0].include?(sb.fs_sblockactualloc) : sb.fs_sblockactualloc <= UFS1_HOME_MAX],
      ["fs_cstotal.cs_nifree #{nifree} is not from 0 to fs_ipg * fs_ncg", nifree.between?(0, inodes)],
      ["fs_cstotal.cs_ndir #{ndir} is not from 0 to fs_ipg * fs_ncg - cs_nifree", ndir.between?(0, inodes - nifree)]
    ])
  end

  # The non-critical checks of validate_sblock(): values it replaces with
  # the ones it expects. The bound on fs_maxcontig is MAX(256, maxphys /
  # fs_bsize), which is 256 for every block size while maxphys is at most
  # 1 MiB.
  def noncritical_failures(sb)
    nindir = sb.fs_bsize / (sb.ufs2? ? 8 : 4)
    capacity = sb.fs_bsize * 12 - 1 + (1..3).sum { sb.fs_bsize * nindir**_1 }
    failed([
      ["fs_metaspace #{sb.fs_metaspace} is not from 0 to fs_fpg / 2", sb.fs_metaspace.between?(0, sb.fs_fpg / 2)],
      ["fs_minfree #{sb.fs_minfree} exceeds 99", sb.fs_minfree <= 99],
      ["fs_maxfilesize #{sb.fs_maxfilesize} exceeds the pointer tree's capacity #{capacity}",
       sb.fs_maxfilesize <= capacity],
      ["fs_maxcontig #{sb.fs_maxcontig} is not from 0 to 256", sb.fs_maxcontig.between?(0, 256)]
    ] + ufs1_geometry_rules(sb))
  end

  def ufs1_geometry_rules(sb)
    return [] if sb.ufs2?

    [
      ["fs_old_rotdelay #{sb.fs_old_rotdelay} is not 0", sb.fs_old_rotdelay.zero?],
      ["fs_old_rps #{sb.fs_old_rps} is not 60", sb.fs_old_rps == 60],
      ["fs_old_nspf #{sb.fs_old_nspf} is not #{sb.fs_fsize / 512}", sb.fs_old_nspf == sb.fs_fsize / 512],
      ["fs_old_interleave #{sb.fs_old_interleave} is not 1", sb.fs_old_interleave == 1],
      ["fs_old_trackskew #{sb.fs_old_trackskew} is not 0", sb.fs_old_trackskew.zero?],
      ["fs_old_cpc #{sb.fs_old_cpc} is not 0", sb.fs_old_cpc.zero?],
      ["fs_old_postblformat #{sb.fs_old_postblformat} is not 1", sb.fs_old_postblformat == 1],
      ["fs_old_nsect #{sb.fs_old_nsect} is not fs_old_spc", sb.fs_old_nsect == sb.fs_old_spc],
      ["fs_old_npsect #{sb.fs_old_npsect} is not fs_old_spc", sb.fs_old_npsect == sb.fs_old_spc]
    ]
  end

  # The design's named refusals and foreign-producer tests (design-ufs.md,
  # The superblock step 3, Flags, Foreign producers, Volume state).
  def refusals(sb, raw:, apple_label:)
    unknown = sb.fs_flags & ~FS_ACCEPTED
    flags = sb.fs_flags
    [
      !sb.ufs2? && sb.fs_old_inodefmt != 2 &&
        Refusal.new(outcome: :unsupported, text: "fs_old_inodefmt #{sb.fs_old_inodefmt}: the 4.2BSD inode format"),
      unknown.positive? &&
        Refusal.new(outcome: :unsupported, text: "fs_flags bits #{format('0x%x', unknown)} outside the design's table"),
      flags.anybits?(FS_NFS4ACLS) && (raw.getbyte(864).positive? || raw.getbyte(865).positive?) &&
        Refusal.new(outcome: :unsupported, text: "NetBSD write-ahead log (flag 0x100 with log bytes at 864)"),
      flags.anybits?(FS_METACKHASH) && raw.unpack1("@904L<").positive? &&
        Refusal.new(outcome: :unsupported, text: "NetBSD in-filesystem quotas (flag 0x200 with a word at 904)"),
      apple_label && Refusal.new(outcome: :unsupported, text: "Apple UFS (label magic at byte 7168)"),
      !sb.ufs2? && sb.keeps_hash?(CK_INODE) &&
        Refusal.new(outcome: :corrupt, text: "inode check hashes (fs_metackhash 0x4) on UFS1"),
      flags.anybits?(FS_GJOURNAL) && !sb.clean? &&
        Refusal.new(outcome: :unsupported, text: "gjournal on a volume that is not clean"),
      flags.anybits?(FS_SUJ) && !sb.clean? &&
        Refusal.new(outcome: :unsupported, text: "soft-updates journal on a volume that is not clean (provisional, E7)")
    ].grep(Refusal)
  end

  # Recounts a group from its header block `raw` as pass 5 of fsck_ffs
  # does, using the derived map offsets. The fragment map is cut to the
  # group's fragments, so a short last block counts its missing fragments
  # as used; bits past the group's fragments or inodes are counted as stray.
  def recount(raw:, geo:, ndblk:)
    layout = geo.cg_layout
    free = map_bits(raw, offset: layout.freeoff, length: layout.fragmap_bytes)
    inodes = map_bits(raw, offset: layout.iusedoff, length: layout.inomap_bytes)
    in_group = free[0, ndblk]
    blocks = (0...ndblk).step(geo.frag).map { in_group[_1, geo.frag].ljust(geo.frag, "0") }
    cluster_bits = blocks.first(cluster_blocks(geo, ndblk)).map { _1.include?("0") ? "0" : "1" }.join
    Recount.new(
      **fragment_counts(blocks),
      inode_map: inodes[0, geo.ipg], frag_map: in_group,
      inodes_stray: inodes[geo.ipg..].count("1"), frags_stray: free[ndblk..].count("1"),
      cluster_bits:, cluster_sum: cluster_sum(cluster_bits, geo.contigsumsize)
    )
  end

  # Free blocks, free fragments of partly free blocks, and cg_frsum: entry
  # n counts the runs of exactly n free fragments inside a partly free
  # block, as ffs_fragacct() does.
  def fragment_counts(blocks)
    partial = blocks.select { _1.include?("0") }
    runs = partial.flat_map { _1.scan(/1+/).map(&:size) }.tally
    { nbfree: blocks.size - partial.size, nffree: partial.sum { _1.count("1") },
      frsum: Array.new(MAXFRAG) { runs.fetch(_1, 0) } }
  end

  def cluster_blocks(geo, ndblk) = geo.contigsumsize.positive? ? ndblk / geo.frag : 0

  # Entries 1 to contigsumsize: runs of wholly free blocks, the longest
  # counted at contigsumsize.
  def cluster_sum(cluster_bits, contigsumsize)
    runs = cluster_bits.scan(/1+/).map { [_1.size, contigsumsize].min }.tally
    (1..contigsumsize).map { runs.fetch(_1, 0) }
  end

  # A map as a string of "0" and "1", bit i of the map at index i.
  def map_bits(raw, offset:, length:) = raw.byteslice(offset, length).unpack1("b*")

  private_class_method :failed, :log2, :size_rules, :shape_rules, :offset_rules, :ufs1_rules, :ufs1_table_rules,
                       :cg_layout_rules, :summary_rules, :ufs1_geometry_rules, :fragment_counts, :cluster_sum

  # ---- output --------------------------------------------------------------

  module Fmt
    module_function

    def names(table, word)
      known = table.filter_map { |bit, name| name if word.anybits?(bit) }
      unknown = word & ~table.keys.reduce(0, :|)
      words = known + (unknown.zero? ? [] : [format("unknown(0x%x)", unknown)])
      words.empty? ? "none" : words.join(",")
    end

    def hex(value) = format("0x%x", value)

    def time(sec)
      "#{sec} #{Time.at(sec).utc.strftime('%Y-%m-%dT%H:%M:%SZ')}"
    rescue RangeError, ArgumentError
      sec.to_s
    end

    # A NUL-terminated string field, escaped; it is never used as a path.
    def text(bytes) = bytes.b.split("\0", 2).first.to_s.dump
    def blob(bytes) = bytes.count("\0") == bytes.bytesize ? "zero" : bytes.unpack1("H*")
    def pairs(values) = values.map { |key, value| "#{key}=#{Array(value).join(',')}" }.join(" ")

    # The set bits of a map as dumpfs prints them: "0-49,52,60-61", or "none".
    def ranges(bits)
      spans = bits.to_enum(:scan, /1+/).map { Regexp.last_match.offset(0) }
      text = spans.map { |from, to| to - from == 1 ? from.to_s : "#{from}-#{to - 1}" }.join(",")
      text.empty? ? "none" : text
    end

    # The lines a field prints: a csum structure prints one line per member.
    def field_lines(field, value)
      return value.each_with_index.map { |v, i| ["#{field.name}.#{CSUM_NAMES.fetch(i)}", v.to_s] } if field.show == :csum

      [[field.name.to_s, render(field, value)]]
    end

    def render(field, value)
      case field.show
      when :hex then Array(value).map { hex(_1 & field.mask) }.join(" ")
      when :time then time(value)
      when :text then text(value)
      when :blob then blob(value)
      when :fs_flags then "#{hex(value)} #{names(FS_FLAGS, value)}"
      when :ck_flags then "#{hex(value)} #{names(CK_FLAGS, value)}"
      else Array(value).join(" ")
      end
    end
  end

  # A byte range of the image: the volume starts at `base`, and every read
  # is checked against the volume's end before it is issued.
  class Volume
    attr_reader :size

    def initialize(io, base:)
      raise Error, "offset #{base} is outside the image (#{io.size} bytes)" if base.negative? || base > io.size

      @io = io
      @base = base
      @size = io.size - base
    end

    def fits?(offset, length) = !offset.negative? && !length.negative? && offset + length <= @size

    def read(offset, length)
      raise Error, "#{length} bytes at #{offset} lie outside the volume (#{@size} bytes)" unless fits?(offset, length)

      data = @io.pread(length, @base + offset)
      raise Error, "short read of #{length} bytes at #{offset}" unless data.bytesize == length

      data
    end
  end

  # Examines every probe location and decides the volume's superblock.
  module Probe
    module_function

    def candidates(volume) = PROBE_LOCATIONS.map { examine(volume, _1) }

    # The first standing candidate decides; 262144 is no home, so a
    # candidate there never stands.
    def decide(candidates) = candidates.find(&:stands)

    def examine(volume, location)
      unless volume.fits?(location, SBLOCK_BYTES)
        return Candidate.new(location:, word: nil, identity: nil, claim: nil, stands: false,
                             reason: "outside the volume")
      end

      raw = volume.read(location, SBLOCK_BYTES)
      word = raw.unpack1("@1372L<")
      identity = IDENTITIES[word]
      return Candidate.new(location:, word:, identity:, claim: nil, stands: false, reason: "no magic") unless identity

      claim = claimed_location(raw, location:, big_endian: identity.big_endian)
      Candidate.new(location:, word:, identity:, claim:, **verdict(identity, location:, claim:))
    end

    # fs_sblockloc when the flags-updated bit of the byte at 211 is set,
    # else the place the bytes were found.
    def claimed_location(raw, location:, big_endian:)
      return location unless raw.getbyte(211).anybits?(FS_FLAGS_UPDATED)

      raw.unpack1(big_endian ? "@1000q>" : "@1000q<")
    end

    def verdict(identity, location:, claim:)
      if !identity.homes.include?(location)
        { stands: false, reason: "#{location} is not a home of #{identity.name}" }
      elsif claim != location
        { stands: false, reason: "claims #{claim}" }
      else
        { stands: true, reason: "stands" }
      end
    end

    private_class_method :examine, :claimed_location, :verdict
  end

  # Prints a volume. Problems and refusals are counted for the exit status.
  class Inspector
    attr_reader :problems, :unsupported

    # `checks_only` leaves out the structure dumps (--summary).
    def initialize(volume:, out:, only_group: nil, checks_only: false)
      @volume = volume
      @out = out
      @only_group = only_group
      @checks_only = checks_only
      @problems = 0
      @unsupported = 0
    end

    # Probe, superblock, state, geometry, then the groups and their totals.
    def run
      location = probe.location
      raw = @volume.read(location, SBLOCK_BYTES)
      primary = Superblock.decode(raw)
      print_superblock(primary, location)
      sb = primary.compat(location)
      print_compat(primary, sb)
      print_state(sb, raw:, location:)
      print_superblock_hash(sb, location)
      geo = validate_geometry(sb)
      print_recovery_record(sb)
      totals = walk_groups(sb:, geo:)
      print_totals(sb, totals) if totals
    end

    private

    def say(text) = @out.puts(text)
    def section(name) = say("[#{name}]")

    # A line of the structure dump; --summary leaves it out.
    def detail(name, value)
      say("#{name} #{value}") unless @checks_only
    end

    def problem(text)
      @problems += 1
      say("problem: #{text}")
    end

    def refuse(text)
      @unsupported += 1
      say("unsupported: #{text}")
    end

    # Prints `label` with each source's value and records a problem unless
    # they all agree.
    def compare(label, context:, **values)
      agree = values.values.uniq.size == 1
      detail(label, "#{Fmt.pairs(values)} #{agree ? 'ok' : 'MISMATCH'}")
      problem("#{context}: #{label} disagrees: #{Fmt.pairs(values)}") unless agree
    end

    # Prints each count and records a problem for each that is not zero.
    def expect_zero(label, context:, **counts)
      detail(label, Fmt.pairs(counts))
      counts.reject { _2.zero? }.each { problem("#{context}: #{label} #{_1} is #{_2}, not 0") }
    end

    def print_fields(fields, record)
      fields.each do |field|
        Fmt.field_lines(field, record.public_send(field.name)).each { |name, value| detail(name, value) }
      end
    end

    # ---- probe -----------------------------------------------------------

    # Prints every candidate and returns the one that decides; a decided
    # magic other than UFS1 or UFS2 ends the dump.
    def probe
      candidates = Probe.candidates(@volume)
      section("candidates")
      candidates.each { print_candidate(_1) }
      chosen = Probe.decide(candidates)
      raise Error, "no superblock candidate stands: the volume is not UFS" unless chosen

      say("chosen #{chosen.location} #{chosen.identity.name}")
      case chosen.identity.outcome
      when :unsupported then raise Unsupported, "#{chosen.identity.name} superblock at #{chosen.location}"
      when :corrupt then raise Error, "#{chosen.identity.name} magic at #{chosen.location}: the volume is corrupt"
      end
      chosen
    end

    def print_candidate(candidate)
      magic = candidate.word ? Fmt.hex(candidate.word) : "-"
      say("candidate #{candidate.location} magic=#{magic} identity=#{candidate.identity&.name || '-'} " \
          "claim=#{candidate.claim || '-'} verdict=#{candidate.reason}")
    end

    # ---- superblock ------------------------------------------------------

    def print_superblock(primary, location)
      return if @checks_only

      section("superblock #{location}")
      detail("version", primary.version)
      print_fields(SB_FIELDS, primary)
    end

    # The values ffs_oldfscompat_read() changes, which the rest of the dump uses.
    def print_compat(primary, sb)
      changed = SB_FIELDS.reject { primary.public_send(_1.name) == sb.public_send(_1.name) }
      return if changed.empty?

      section("compat")
      changed.each { |field| Fmt.field_lines(field, sb.public_send(field.name)).each { say("#{_1} #{_2}") } }
    end

    def print_state(sb, raw:, location:)
      section("state")
      say("clean #{sb.clean? ? 'yes' : 'no'}")
      say("fs_clean #{sb.fs_clean}")
      say("fs_flags #{Fmt.render(SB_FIELD.fetch(:fs_flags), sb.fs_flags)}")
      say("journal #{journal_name(sb)}")
      UfsInspect.refusals(sb, raw:, apple_label: apple_label?(sb, location)).each do |refusal|
        refusal.outcome == :corrupt ? problem("superblock: #{refusal.text}") : refuse(refusal.text)
      end
    end

    def journal_name(sb)
      return "gjournal" if sb.fs_flags.anybits?(FS_GJOURNAL)
      return "soft-updates" if sb.fs_flags.anybits?(FS_SUJ)

      "none"
    end

    def apple_label?(sb, location)
      return false unless !sb.ufs2? && location == 8192 && @volume.fits?(APPLE_LABEL_OFFSET, 4)

      word = @volume.read(APPLE_LABEL_OFFSET, 4)
      [word.unpack1("L<"), word.unpack1("L>")].include?(APPLE_LABEL_MAGIC)
    end

    def print_superblock_hash(sb, location)
      section("superblock check hash")
      print_hash(label: "fs_ckhash", stored: sb.fs_ckhash, kept: sb.keeps_hash?(CK_SUPERBLOCK),
                 bytes: hashed_superblock(sb, location), at: SB_CKHASH_OFFSET, context: "superblock #{location}",
                 always: true)
    end

    # The fs_sbsize bytes a superblock's hash covers, nil when fs_sbsize is
    # out of range (the geometry check reports it) or past the volume.
    def hashed_superblock(sb, location)
      return unless sb.fs_sbsize.between?(SBLOCK_BYTES, SBLOCK_SPAN) && @volume.fits?(location, sb.fs_sbsize)

      @volume.read(location, sb.fs_sbsize)
    end

    # Prints a stored check hash beside the one computed over `bytes` (nil
    # when they cannot be read); a kept hash that does not hold is a problem.
    def print_hash(label:, stored:, kept:, bytes:, at:, context:, always: false)
      computed = bytes && UfsInspect.ckhash(bytes, at:)
      text = "stored=#{Fmt.hex(stored)} computed=#{computed ? Fmt.hex(computed) : '-'} kept=#{kept ? 'yes' : 'no'}"
      always ? say("#{label} #{text}") : detail(label, text)
      problem("#{context}: #{label} #{text}") if kept && computed != stored
    end

    # ---- geometry ----------------------------------------------------------

    # The geometry checks stop the dump when they fail; the other checks of
    # validate_sblock() are reported and the walk goes on.
    def validate_geometry(sb)
      failures = UfsInspect.geometry_failures(sb)
      failures.each { problem("superblock: #{_1}") }
      raise Error, "the superblock geometry is unusable; the groups are not read" unless failures.empty?

      UfsInspect.consistency_failures(sb).each { problem("superblock: #{_1}") }
      UfsInspect.noncritical_failures(sb).each { problem("superblock (non-critical): #{_1}") }
      geo = Geometry.from(sb)
      print_geometry(geo)
      geo
    end

    def print_geometry(geo)
      section("geometry")
      { fsize: geo.fsize, bsize: geo.bsize, frag: geo.frag, ncg: geo.ncg, fpg: geo.fpg, ipg: geo.ipg,
        size_frags: geo.size, size_bytes: geo.bytes(geo.size), volume_bytes: @volume.size,
        group_bytes: geo.bytes(geo.fpg) }.each { say("#{_1} #{_2}") }
      say("offsets sblkno=#{geo.sblkno} cblkno=#{geo.cblkno} iblkno=#{geo.iblkno} dblkno=#{geo.dblkno}")
      say("summary_area csaddr=#{geo.csaddr} frags=#{geo.summary_frags} byte=#{geo.bytes(geo.csaddr)} " \
          "group=#{geo.dtog(geo.csaddr)}")
      say("cg_layout #{Fmt.pairs(geo.cg_layout.to_h)}")
      return if geo.bytes(geo.size) <= @volume.size

      problem("the volume declares #{geo.bytes(geo.size)} bytes and holds #{@volume.size}")
    end

    # A UFS2 volume from newfs keeps fsck_ffs's recovery record before 65536.
    def print_recovery_record(sb)
      return unless sb.ufs2? && @volume.fits?(RECOVERY_OFFSET, 20)

      section("recovery record")
      magic, fsbtodb, sblkno, fpg, ncg = @volume.read(RECOVERY_OFFSET, 20).unpack("l<4L<")
      return say("record absent") unless magic == UFS2_MAGIC

      say("record present")
      compare("record", context: "recovery record", stored: [fsbtodb, sblkno, fpg, ncg],
                        superblock: [sb.fs_fsbtodb, sb.fs_sblkno, sb.fs_fpg, sb.fs_ncg])
    end

    # ---- groups ------------------------------------------------------------

    # Dumps every group, or the one --group names, and returns their totals
    # (nil for --group or when the walk stopped early). A group whose header
    # lies past the volume's end ends the walk, so the work is bounded by the
    # image size as well as by fs_ncg, and memory does not grow with fs_ncg.
    def walk_groups(sb:, geo:)
      if @only_group
        raise Error, "group #{@only_group} does not exist (fs_ncg #{geo.ncg})" unless @only_group < geo.ncg

        dump_group(sb:, geo:, cgx: @only_group)
        return nil
      end
      totals = GroupTotals.zero
      geo.ncg.times do |cgx|
        unless @volume.fits?(geo.bytes(geo.cgtod(cgx)), geo.cgsize)
          problem("groups #{cgx} to #{geo.ncg - 1} lie past the end of the volume")
          return nil
        end
        totals = totals.add(dump_group(sb:, geo:, cgx:))
      end
      totals
    end

    # Dumps one group and returns its header counts and summary-area entry,
    # nil when they could not be read. A read failure is reported and the
    # walk goes on with the next group.
    def dump_group(sb:, geo:, cgx:)
      before = @problems
      section("group #{cgx}")
      counts = begin
        inspect_group(sb:, geo:, cgx:)
      rescue Error => e
        problem("group #{cgx}: #{e.message}")
        nil
      end
      say("verdict #{@problems == before ? 'ok' : "problems=#{@problems - before}"}") if @checks_only
      counts
    end

    def inspect_group(sb:, geo:, cgx:)
      context = "group #{cgx}"
      print_group_place(geo, cgx)
      raw = @volume.read(geo.bytes(geo.cgtod(cgx)), geo.cgsize)
      stored = GroupHeader.decode(raw)
      print_fields(CG_FIELDS, stored)
      print_hash(label: "cg_ckhash", stored: stored.cg_ckhash, kept: sb.keeps_hash?(CK_CYLGRP), bytes: raw,
                 at: CG_CKHASH_OFFSET, context:)
      recount = UfsInspect.recount(raw:, geo:, ndblk: geo.ndblk(cgx))
      check_header(stored:, derived: derived_header(sb:, geo:, cgx:, stored:, recount:), context:)
      check_maps(geo:, cgx:, raw:, recount:, context:)
      area_entry = summary_area_entry(geo, cgx)
      compare("summary_area_entry", context:, header: stored.cg_cs, summary_area: area_entry)
      check_superblock_copy(sb:, geo:, cgx:)
      { header: stored.cg_cs, area: area_entry }
    end

    def print_group_place(geo, cgx)
      %i[cgbase cgsblock cgtod cgimin cgdmin].each do |place|
        frag = geo.public_send(place, cgx)
        detail("place.#{place}", "#{frag} byte=#{geo.bytes(frag)}")
      end
      detail("place.ndblk", geo.ndblk(cgx))
    end

    # The header a group must carry, as pass 5 of fsck_ffs derives it
    # (design-ufs.md, Verification, Group headers): zeros, then the magic,
    # index, fragment count, map offsets, inode counts and the counts the
    # maps give; the times, unreferenced count and check hash, a bounded
    # UFS2 initialized count held to fs_ipg and each rotor inside the group
    # come from the stored header. The directory count needs the inodes,
    # which part 2 reads; until then it is taken from the stored header, and
    # the free-inode count from the stored inode map rather than from the
    # allocated inodes.
    def derived_header(sb:, geo:, cgx:, stored:, recount:)
      ndblk = geo.ndblk(cgx)
      layout = geo.cg_layout
      nifree = geo.ipg - recount.inode_map.count("1")
      common = {
        cg_magic: CG_MAGIC, cg_cgx: cgx, cg_ndblk: ndblk,
        cg_cs: [stored.cg_cs[0], recount.nbfree, nifree, recount.nffree], cg_frsum: recount.frsum,
        cg_rotor: stored.cg_rotor < ndblk ? stored.cg_rotor : 0,
        cg_frotor: stored.cg_frotor < ndblk ? stored.cg_frotor : 0,
        cg_irotor: stored.cg_irotor < geo.ipg ? stored.cg_irotor : 0,
        cg_old_btotoff: layout.btotoff, cg_old_boff: layout.boff, cg_iusedoff: layout.iusedoff,
        cg_freeoff: layout.freeoff, cg_nextfreeoff: layout.nextfreeoff, cg_clustersumoff: layout.clustersumoff,
        cg_clusteroff: layout.clusteroff, cg_nclusterblks: UfsInspect.cluster_blocks(geo, ndblk),
        cg_old_time: stored.cg_old_time, cg_time: stored.cg_time, cg_unrefs: stored.cg_unrefs,
        cg_ckhash: stored.cg_ckhash
      }
      ZERO_HEADER.with(**common, **version_fields(sb:, geo:, cgx:, stored:))
    end

    # UFS2 keeps the inode count and the initialized count in the current
    # fields; UFS1 keeps the old cylinder and inode counts, and fsck_ffs
    # requires the current ones to be zero.
    def version_fields(sb:, geo:, cgx:, stored:)
      if sb.ufs2?
        return { cg_niblk: geo.ipg, cg_initediblk: [stored.cg_initediblk, geo.ipg].min }
      end

      last = cgx == geo.ncg - 1
      ncyl = last ? UfsInspect.ceil_div(geo.ndblk(cgx), geo.fpg / geo.old_cpg) : geo.old_cpg
      { cg_old_ncyl: ncyl, cg_old_niblk: geo.ipg }
    end

    # Compares the 168 header bytes field by field with the derived header;
    # no list decides what is checked.
    def check_header(stored:, derived:, context:)
      differing = CG_FIELDS.reject { stored.public_send(_1.name) == derived.public_send(_1.name) }
      differing.each do |field|
        problem("#{context}: #{field.name} stored=#{Fmt.render(field, stored.public_send(field.name))} " \
                "derived=#{Fmt.render(field, derived.public_send(field.name))}")
      end
      detail("header", differing.empty? ? "equals the derived header" : "differs in #{differing.map(&:name).join(',')}")
    end

    # The maps' contents: their set bits as dumpfs prints them, no bits past
    # the group's inodes or fragments, inodes 0 and 1 used in group 0, and
    # the cluster map and summary as the fragment map gives them.
    def check_maps(geo:, cgx:, raw:, recount:, context:)
      detail("inodes_used", Fmt.ranges(recount.inode_map))
      detail("frags_free", Fmt.ranges(recount.frag_map))
      expect_zero("stray_bits", context:, inodes: recount.inodes_stray, frags: recount.frags_stray)
      if cgx.zero? && recount.inode_map[0, 2] != "11"
        problem("#{context}: inodes 0 and 1 are not marked used")
      end
      check_clusters(geo:, raw:, recount:, context:)
    end

    def check_clusters(geo:, raw:, recount:, context:)
      return unless geo.contigsumsize.positive?

      layout = geo.cg_layout
      blocks = recount.cluster_bits.size
      stored = UfsInspect.map_bits(raw, offset: layout.clusteroff, length: layout.clustermap_bytes)
      detail("clusters_free", Fmt.ranges(stored[0, blocks]))
      differing = stored[0, blocks].each_char.zip(recount.cluster_bits.each_char).count { _1 != _2 }
      expect_zero("cluster_map", context:, differing_bits: differing, stray_bits: stored[blocks..].count("1"))
      sums = raw.unpack("@#{layout.clustersumoff + 4}l<#{geo.contigsumsize}")
      compare("cg_clustersum", context:, stored: sums, derived: recount.cluster_sum)
    end

    def summary_area_entry(geo, cgx)
      @volume.read(geo.bytes(geo.csaddr) + CSUM_BYTES * cgx, CSUM_BYTES).unpack("l<4")
    end

    # A group's backup superblock against the primary, in copy mode: a copy
    # predating the claimed-location field takes the primary's claim. Its
    # check hash covers the copy's own fs_sbsize bytes and is held when the
    # copy's own flags keep one, as ffs_calc_sbhash() judges a copy: fsck_ffs
    # adds hashes to the primary alone and leaves the copies without them.
    def check_superblock_copy(sb:, geo:, cgx:)
      context = "group #{cgx} superblock copy"
      location = geo.bytes(geo.cgsblock(cgx))
      stored = Superblock.decode(@volume.read(location, SBLOCK_BYTES))
      copy = stored.compat(sb.fs_sblockloc)
      detail("sb_copy.location", location)
      COPY_LAYOUT_FIELDS.each do |name|
        field = SB_FIELD.fetch(name)
        compare("sb_copy.#{name}", context:, copy: Fmt.render(field, copy.public_send(name)),
                                   primary: Fmt.render(field, sb.public_send(name)))
      end
      actual = copy.fs_sblockactualloc
      detail("sb_copy.fs_sblockactualloc", actual)
      problem("#{context}: fs_sblockactualloc #{actual} is neither #{location} nor 0") unless [location, 0].include?(actual)
      print_hash(label: "sb_copy.fs_ckhash", stored: copy.fs_ckhash, kept: copy.keeps_hash?(CK_SUPERBLOCK),
                 bytes: hashed_superblock(stored, location), at: SB_CKHASH_OFFSET, context:)
      detail("sb_copy.other_differences", other_differences(copy, sb))
    end

    # The fields outside the layout list in which a copy differs, for
    # information: newfs writes the copies before it populates the volume.
    def other_differences(copy, sb)
      skip = COPY_LAYOUT_FIELDS + %i[fs_sblockactualloc fs_ckhash]
      names = SB_FIELDS.map(&:name).reject { skip.include?(_1) || copy.public_send(_1) == sb.public_send(_1) }
      names.empty? ? "none" : names.join(",")
    end

    # ---- totals ------------------------------------------------------------

    # The four counts summed over the group headers and over the summary
    # area against the superblock's totals, whose other 32 bytes (the free
    # cluster count and the spares) are zero.
    def print_totals(sb, totals)
      section("totals")
      return problem("totals: not compared, a group could not be read") unless totals.complete

      CSUM_NAMES.first(4).each_with_index do |name, i|
        compare(name, context: "totals", groups: totals.header[i], summary_area: totals.area[i],
                      superblock: sb.fs_cstotal[i])
      end
      expect_zero("fs_cstotal_rest", context: "totals", **CSUM_NAMES.drop(4).zip(sb.fs_cstotal.drop(4)).to_h)
    end
  end

  def self.main(argv)
    options = { offset: 0, group: nil, checks_only: false }
    parser = OptionParser.new("usage: ufsinspect.rb [--offset BYTES] [--group N] [--summary] IMAGE") do |opts|
      opts.on("--offset BYTES", OptionParser::DecimalInteger) { options[:offset] = _1 }
      opts.on("--group N", OptionParser::DecimalInteger) { options[:group] = _1 }
      opts.on("--summary") { options[:checks_only] = true }
    end
    paths = parser.parse(argv)
    raise Error, parser.banner unless paths.size == 1
    raise Error, "--group must not be negative" if options[:group]&.negative?

    File.open(paths.first, "rb") do |io|
      # The volume's length is the file's size, which a device does not report.
      raise Error, "#{paths.first} is not a regular file" unless io.stat.file?

      inspector = Inspector.new(volume: Volume.new(io, base: options[:offset]), out: $stdout,
                                only_group: options[:group], checks_only: options[:checks_only])
      inspector.run
      next 1 if inspector.problems.positive?

      inspector.unsupported.positive? ? 2 : 0
    end
  rescue Unsupported => e
    warn "ufsinspect: unsupported: #{e.message}"
    2
  rescue Error, OptionParser::ParseError, SystemCallError => e
    warn "ufsinspect: #{e.message}"
    1
  end
end

exit UfsInspect.main(ARGV) if $PROGRAM_NAME == __FILE__
