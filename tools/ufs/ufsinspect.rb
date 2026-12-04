#!/usr/bin/env ruby
# frozen_string_literal: true

# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

# Print the structure of a FreeBSD UFS1 or UFS2 volume: every superblock
# candidate the probe examines and why it stands or not, every field of the
# standing superblock, its check hash, the volume state, the derived group
# geometry, every initialized inode with its pointer tree, the namespace from
# the root, and for each cylinder group its header, its check hash, its maps
# against the ones the inodes imply, its summary-area entry and its backup
# superblock compared with the primary.
#
#   ufsinspect.rb [--offset BYTES] [--group N] [--summary] [--inodes] [--tree]
#                 [--inode N] IMAGE
#
#   --offset BYTES  the volume starts this many bytes into IMAGE (a partition)
#   --group N       dump only group N; the volume totals are then not compared
#   --summary       leave out the structure dumps: print the probe, state,
#                   geometry, problems and one verdict per group
#   --inodes        list every allocated inode as the scan meets it
#   --tree          print the namespace, one line per name, sorted by path
#                   bytes, in the columns of capture.rb's manifest.txt and
#                   then the inode number (see Namespace::Tree)
#   --inode N       after the geometry, dump inode N, its block map and, for a
#                   directory, its records, instead of the scan and groups
#
# The inspector is written from specs/design-ufs.md and FreeBSD's
# sys/ufs/ffs/fs.h and shares no code with lib/. It is a development oracle
# for the format design. Output is plain text, one `name value` line at a
# time under `[section]` headers, and depends only on the image, so two runs
# can be diffed. Each rule the image breaks is a `problem:` line and the dump
# goes on where the geometry still allows it; a read outside the volume
# inside one group, inode or directory is such a problem, and the walk moves
# on. A feature the design refuses as unsupported is an `unsupported:` line,
# and a rule the inspector could not apply (a snapshot hides its claims, a
# limit of the inspector was reached) an `incomplete:` line. A volume without
# a standing superblock, a read outside the volume before the groups, or a
# geometry too broken to walk the groups is an error: the message goes to
# standard error.
#
# The rules checked are the superblock checks of validate_sblock() (fatal
# and non-critical), the named refusals and volume state of the design, the
# inode rules and pointer trees of the design's Inodes and Content mapping
# (fsck_ffs pass 1), fragment ownership and the block counts, the directory
# records, dot entries, parent rule and link counts (passes 2 to 4), and the
# group header compared whole with the header pass 5 derives from the claims
# and the allocated inodes, the maps, the cluster map and summary, the
# summary area and the totals, and the backup superblocks' layout fields and
# check hashes.
#
# Every loop over image data is bounded: the claims stop the scan once they
# outnumber fs_size, a pointer tree is four levels deep by construction, a
# directory chunk holds at most 64 records, the namespace walk uses an
# explicit stack, enters each directory once and stops past MAX_RECORDS
# records or MAX_NAME_BYTES of names, and an object keeps at most
# PROBLEMS_PER_OBJECT problem texts and counts the rest. The bitmaps are
# sized from a superblock the inspector refuses, before any mode walks an
# inode, past MAX_CLAIM_FRAGS fragments, MAX_INODES inodes or the image's
# length. The scan reads content only once every claim is known, from a
# clean inode on a volume where no fragment has two owners; --inode reads
# a directory only when that same check, made against the format's claims
# alone, finds it clean.
#
# Exit status: 0 clean, 1 an error or a `problem:` line, 2 an unsupported
# feature or incomplete verification and no problem.
#
# Checking it against FreeBSD (dumpfs and fsck_ffs read a plain file
# unprivileged; makefs keeps no check hashes, newfs does):
#
#   makefs -t ffs -s 64m -o version=2 ufs2.img dir
#   makefs -t ffs -s 64m -o version=1 ufs1.img dir
#   makefs -t ffs -s 160m -o version=2,bsize=16384,fsize=2048 ufs2-16k.img dir
#   dumpfs ufs2.img > ufs2.dumpfs; fsck_ffs -n -f ufs2.img
#   ufsinspect.rb ufs2.img   # compare field by field with ufs2.dumpfs
#   ufsinspect.rb --summary --tree image.ufs | grep '^"' | cut -f1-12 | diff - manifest.txt
require "digest"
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

  # ---- inode and directory layouts ------------------------------------------

  NDADDR = 12                 # direct pointers
  NIADDR = 3                  # single, double and triple indirect pointers
  NXADDR = 2                  # extended-attribute area pointers (UFS2)
  ROOT_INO = 2
  WHITEOUT_INO = 1
  DI_CKHASH_OFFSET = 244
  IFMT = 0o170000
  IFDIR = 0o040000
  IFREG = 0o100000
  IFLNK = 0o120000
  DT_WHT = 14
  DIRBLKSIZ = 512
  DIR_SIZE_MAX = 0x7fff_ffff
  SYMLINK_MAX = 1024          # the common model's limit on a target
  SF_SNAPSHOT = 0x0020_0000
  NSEC_RANGE = (0..999_999_999).freeze

  # The inspector's own memory limits: the claim bitmap holds one bit per
  # fragment and each inode bitmap one per inode, so a superblock past
  # either is refused before anything is allocated. A tree deeper than
  # MAX_DEPTH is not entered, the namespace walk stops once it has read
  # MAX_RECORDS directory records or MAX_NAME_BYTES of their names, and a
  # file longer than HASH_LIMIT bytes is not hashed for --tree.
  MAX_CLAIM_FRAGS = 1 << 28   # a 32 MiB bitmap
  MAX_INODES = 1 << 27        # a 16 MiB bitmap
  MAX_DEPTH = 4096
  MAX_RECORDS = 1 << 20
  MAX_NAME_BYTES = 1 << 25
  HASH_LIMIT = 1 << 30
  PROBLEMS_PER_OBJECT = 8     # problem lines printed per inode or directory

  # Type bits to kind, named as capture.rb's manifest names them.
  KINDS = {
    0o010000 => "fifo", 0o020000 => "chardev", 0o040000 => "dir", 0o060000 => "blockdev",
    0o100000 => "file", 0o120000 => "symlink", 0o140000 => "socket"
  }.freeze
  DEVICE_TYPES = [0o020000, 0o060000].freeze
  EMPTY_TYPES = [0o010000, 0o140000].freeze # FIFO and socket: size 0, no pointers

  # The file flags of sys/stat.h, for printing.
  FILE_FLAGS = {
    0x1 => "UF_NODUMP", 0x2 => "UF_IMMUTABLE", 0x4 => "UF_APPEND", 0x8 => "UF_OPAQUE", 0x10 => "UF_NOUNLINK",
    0x80 => "UF_SYSTEM", 0x100 => "UF_SPARSE", 0x200 => "UF_OFFLINE", 0x400 => "UF_REPARSE",
    0x800 => "UF_ARCHIVE", 0x1000 => "UF_READONLY", 0x8000 => "UF_HIDDEN", 0x10000 => "SF_ARCHIVED",
    0x20000 => "SF_IMMUTABLE", 0x40000 => "SF_APPEND", 0x100000 => "SF_NOUNLINK", SF_SNAPSHOT => "SF_SNAPSHOT"
  }.freeze
  EA_NAMESPACES = { 1 => "user", 2 => "system" }.freeze

  # struct ufs2_dinode (design-ufs.md, UFS2 inode).
  DI2_FIELDS = fields([
    [:di_mode, 0, :u16, nil, :oct], [:di_nlink, 2, :u16], [:di_uid, 4, :u32], [:di_gid, 8, :u32],
    [:di_blksize, 12, :u32], [:di_size, 16, :u64], [:di_blocks, 24, :u64],
    [:di_atime, 32, :i64, nil, :time], [:di_mtime, 40, :i64, nil, :time], [:di_ctime, 48, :i64, nil, :time],
    [:di_birthtime, 56, :i64, nil, :time], [:di_mtimensec, 64, :i32], [:di_atimensec, 68, :i32],
    [:di_ctimensec, 72, :i32], [:di_birthnsec, 76, :i32], [:di_gen, 80, :u32],
    [:di_kernflags, 84, :u32, nil, :hex], [:di_flags, 88, :u32, nil, :file_flags], [:di_extsize, 92, :u32],
    [:di_extb, 96, :i64, NXADDR], [:di_db, 112, :i64, NDADDR], [:di_ib, 208, :i64, NIADDR],
    [:di_modrev, 232, :u64], [:di_dirdepth, 240, :u32], [:di_ckhash, 244, :u32, nil, :hex],
    [:di_spare, 248, :u32, 2]
  ])
  check_tiling(DI2_FIELDS, 256)

  # struct ufs1_dinode (design-ufs.md, UFS1 inode).
  DI1_FIELDS = fields([
    [:di_mode, 0, :u16, nil, :oct], [:di_nlink, 2, :u16], [:di_dirdepth, 4, :u32], [:di_size, 8, :u64],
    [:di_atime, 16, :u32, nil, :time], [:di_atimensec, 20, :i32], [:di_mtime, 24, :u32, nil, :time],
    [:di_mtimensec, 28, :i32], [:di_ctime, 32, :u32, nil, :time], [:di_ctimensec, 36, :i32],
    [:di_db, 40, :i32, NDADDR], [:di_ib, 88, :i32, NIADDR], [:di_flags, 100, :u32, nil, :file_flags],
    [:di_blocks, 104, :u32], [:di_gen, 108, :u32], [:di_uid, 112, :u32], [:di_gid, 116, :u32],
    [:di_modrev, 120, :u64]
  ])
  check_tiling(DI1_FIELDS, 128)

  # The decoded dinodes. Members are generated from the field tables. UFS1
  # has no birth time, attribute area or check hash: its record answers nil,
  # 0 and [] for them, so callers need not ask the version.
  Dinode2 = Data.define(*DI2_FIELDS.map(&:name)) do
    def self.decode(raw) = new(**DI2_FIELDS.to_h { [_1.name, _1.decode(raw)] })
    def self.fields = DI2_FIELDS
  end

  Dinode1 = Data.define(*DI1_FIELDS.map(&:name)) do
    def self.decode(raw) = new(**DI1_FIELDS.to_h { [_1.name, _1.decode(raw)] })
    def self.fields = DI1_FIELDS
    def di_birthtime = nil
    def di_birthnsec = nil
    def di_extsize = 0
    def di_extb = []
    def di_ckhash = nil
  end

  # One inode: its number, its decoded record and the bytes it came from.
  Inode = Data.define(:ino, :di, :raw) do
    def self.decode(raw, ino:, ufs2:) = new(ino:, di: (ufs2 ? Dinode2 : Dinode1).decode(raw), raw:)

    def mode = di.di_mode
    def allocated? = !mode.zero?
    def type_bits = mode & IFMT
    def kind = KINDS[type_bits]
    def dir? = type_bits == IFDIR
    def size = di.di_size
    def nlink = di.di_nlink
    def pointers = di.di_db + di.di_ib
    def fields = di.class.fields

    # The fifteen pointer words as bytes, where an inline symbolic link
    # keeps its target.
    def pointer_area
      db = fields.find { _1.name == :di_db }
      raw.byteslice(db.offset, (NDADDR + NIADDR) * db.width)
    end

    # Each time as [seconds, nanoseconds]; UFS1 has no birth time.
    def times
      { atime: [di.di_atime, di.di_atimensec], mtime: [di.di_mtime, di.di_mtimensec],
        ctime: [di.di_ctime, di.di_ctimensec], birthtime: di.di_birthtime && [di.di_birthtime, di.di_birthnsec] }.compact
    end
  end

  # One live directory record (design-ufs.md, Directories, Entries):
  # `offset` is its place in the directory and `nul` the byte after the name.
  DirRecord = Data.define(:offset, :ino, :reclen, :type, :name, :nul) do
    def whiteout? = type == DT_WHT && ino == WHITEOUT_INO
  end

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
  # The inode and pointer sizes come from the version, not from the stored
  # fs_inopb and fs_nindir, which the consistency checks compare with them.
  Geometry = Data.define(:ufs2, :fsize, :bsize, :frag, :fpg, :ipg, :ncg, :size, :sblkno, :cblkno, :iblkno,
                         :dblkno, :cgoffset, :cgmask, :csaddr, :cssize, :cgsize, :contigsumsize, :old_cpg,
                         :cg_layout, :inode_bytes, :inopb, :pointer_bytes, :nindir, :maxsymlinklen,
                         :file_limit) do
    def self.from(sb)
      inode_bytes = sb.ufs2? ? 256 : 128
      pointer_bytes = sb.ufs2? ? 8 : 4
      new(ufs2: sb.ufs2?, fsize: sb.fs_fsize, bsize: sb.fs_bsize, frag: sb.fs_frag, fpg: sb.fs_fpg,
          ipg: sb.fs_ipg, ncg: sb.fs_ncg, size: sb.fs_size, sblkno: sb.fs_sblkno, cblkno: sb.fs_cblkno,
          iblkno: sb.fs_iblkno, dblkno: sb.fs_dblkno, cgoffset: sb.fs_old_cgoffset, cgmask: sb.fs_old_cgmask,
          csaddr: sb.fs_csaddr, cssize: sb.fs_cssize, cgsize: sb.fs_cgsize, contigsumsize: sb.fs_contigsumsize,
          old_cpg: sb.fs_old_cpg, cg_layout: CgLayout.derive(sb), inode_bytes:, inopb: sb.fs_bsize / inode_bytes,
          pointer_bytes:, nindir: sb.fs_bsize / pointer_bytes, maxsymlinklen: 15 * pointer_bytes,
          file_limit: file_limit(sb, nindir: sb.fs_bsize / pointer_bytes))
    end

    # The file-size limit chkfilesize() applies (design-ufs.md, Kinds and
    # fields): fs_maxfilesize held to the pointer tree's capacity, and on
    # UFS1 to 2^30 blocks less one byte.
    def self.file_limit(sb, nindir:)
      capacity = sb.fs_bsize * NDADDR - 1 + (1..NIADDR).sum { sb.fs_bsize * nindir**_1 }
      ufs1 = sb.ufs2? ? capacity : (0x4000_0000 * sb.fs_bsize) - 1
      [sb.fs_maxfilesize, capacity, ufs1].min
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
    def inodes = ncg * ipg

    # The byte offset of inode `ino` in its group's inode table.
    def inode_byte(ino)
      cgx, index = ino.divmod(ipg)
      bytes(cgimin(cgx) + (index / inopb * frag)) + (index % inopb * inode_bytes)
    end

    # chkrange() of fsck_ffs (design-ufs.md, Fragment runs): a positive
    # address, inside the volume, inside one block, and in one group either
    # before its superblock copy or in its data area.
    def valid_run?(address, count)
      return false unless address.positive? && count.between?(1, frag) && address + count <= size
      return false if (address % frag) + count > frag

      cgx = dtog(address)
      address < cgdmin(cgx) ? address + count <= cgsblock(cgx) : address + count <= cgbase(cgx + 1)
    end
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

    failed(shape_rules(sb) + offset_rules(sb) + stagger_rules(sb) + ufs1_table_rules(sb) + cg_layout_rules(sb) +
           summary_rules(sb))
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

  # The UFS1 group stagger, which validate_sblock() checks on both
  # versions although only UFS1 uses it.
  def stagger_rules(sb)
    [
      ["fs_old_cgoffset #{sb.fs_old_cgoffset} is negative", !sb.fs_old_cgoffset.negative?],
      ["fs_old_cgoffset is set with a non-negative fs_old_cgmask",
       !(sb.fs_old_cgoffset.positive? && (~sb.fs_old_cgmask).negative?)],
      ["fs_old_cgoffset * ~fs_old_cgmask exceeds fs_fpg", sb.fs_old_cgoffset * ~sb.fs_old_cgmask <= sb.fs_fpg]
    ]
  end

  # The sizes of the two unused UFS1 tables, which place the group maps.
  def ufs1_table_rules(sb)
    return [] if sb.ufs2?

    [
      ["fs_old_cpg #{sb.fs_old_cpg} is not from 1 to fs_fpg", sb.fs_old_cpg.between?(1, sb.fs_fpg)],
      ["fs_old_nrpos #{sb.fs_old_nrpos} is not 1", sb.fs_old_nrpos == 1]
    ]
  end

  # The derived maps end inside fs_cgsize; derivable only once the UFS1
  # table sizes hold.
  def cg_layout_rules(sb)
    return [] unless failed(ufs1_table_rules(sb)).empty?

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
  # that passed geometry_failures(). A backup (`copy`) leaves its
  # fs_sblockactualloc to the copy rule of verification.
  def consistency_failures(sb, copy: false)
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
       copy || (sb.ufs2? ? [UFS2_HOME, 0].include?(sb.fs_sblockactualloc) : sb.fs_sblockactualloc <= UFS1_HOME_MAX)],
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

  # validate_sblock() on a group's backup in copy mode (design-ufs.md, The
  # superblock, parse modes): every check of the primary's step 4, its
  # non-critical ones included, except the place a copy records; the named
  # refusals of step 3 are skipped, as a copy's flags and state are not
  # compared.
  def copy_failures(copy)
    geometry = geometry_failures(copy)
    return geometry unless geometry.empty?

    consistency_failures(copy, copy: true) + noncritical_failures(copy).map { "(non-critical) #{_1}" }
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

  # Recounts a group from the stored maps of its header block `raw`, found
  # at the derived map offsets.
  def recount(raw:, geo:, ndblk:)
    layout = geo.cg_layout
    recount_maps(free: map_bits(raw, offset: layout.freeoff, length: layout.fragmap_bytes),
                 inodes: map_bits(raw, offset: layout.iusedoff, length: layout.inomap_bytes), geo:, ndblk:)
  end

  # Counts a group's maps, given as "0"/"1" strings, as pass 5 of fsck_ffs
  # does. The fragment map is cut to the group's fragments, so a short last
  # block counts its missing fragments as used; bits past the group's
  # fragments or inodes are counted as stray.
  def recount_maps(free:, inodes:, geo:, ndblk:)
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

  # The positions set in map `a` and clear in map `b`, two "0"/"1" strings
  # of one length, as such a string.
  def set_only_in(a, b) = (a.reverse.to_i(2) & ~b.reverse.to_i(2)).to_s(2).rjust(a.size, "0").reverse

  def read_inode(volume, geo, ino) =
    Inode.decode(volume.read(geo.inode_byte(ino), geo.inode_bytes), ino:, ufs2: geo.ufs2)

  ZEROS = ("\0" * 65_536).b.freeze

  # Yields an inode's content to its size in pieces, each mapped run's bytes
  # and zeros for each hole, in logical order. A broken pointer is an Error:
  # the scan has reported it, and content behind it cannot be read.
  def each_content(volume, geo, inode)
    remaining = inode.size
    BlockMap.new(volume:, geo:, size: inode.size, pointers: inode.pointers).each do |event|
      break if remaining.zero?

      case event
      in [:data, _, frag, count]
        piece = volume.read(geo.bytes(frag), [geo.bytes(count), remaining].min)
        remaining -= piece.bytesize
        yield piece
      in [:hole, _, blocks]
        zeros = [blocks * geo.bsize, remaining].min
        remaining -= zeros
        full, rest = zeros.divmod(ZEROS.bytesize)
        full.times { yield ZEROS }
        yield ZEROS.byteslice(0, rest)
      in [:problem, text] then raise Error, text
      in [:indirect, *] then nil
      end
    end
  end

  # The bytes of a UFS2 inode's attribute area, read from the runs its
  # pointers name and cut to its size.
  def read_attributes(volume, geo, inode)
    pieces = InodeRules.ea_frags(inode, geo).reject { _2.zero? }.map do |ptr, count|
      raise Error, "attribute pointer #{ptr}+#{count} is not a valid fragment run" unless geo.valid_run?(ptr, count)

      volume.read(geo.bytes(ptr), geo.bytes(count))
    end
    pieces.join.b.byteslice(0, inode.di.di_extsize)
  end

  # The live records of one 512-byte directory chunk at directory offset
  # `base`, and the first framing problem or nil (design-ufs.md, Entries):
  # each record length is a multiple of 4, at least the space its name
  # needs, and the records tile the chunk. A record is at least 12 bytes,
  # so the loop ends.
  def parse_chunk(chunk, base:)
    records = []
    offset = 0
    while offset < DIRBLKSIZ
      left = DIRBLKSIZ - offset
      return [records, "record at #{base + offset}: #{left} bytes left in its chunk"] if left < 12

      ino, reclen, type, namlen = chunk.unpack("@#{offset}L<S<CC")
      need = roundup(8 + namlen + 1, 4)
      unless (reclen % 4).zero? && reclen >= need && reclen <= left
        return [records, "record at #{base + offset}: length #{reclen}, needs #{need} of the #{left} left in its chunk"]
      end

      unless ino.zero?
        records << DirRecord.new(offset: base + offset, ino:, reclen:, type:, name: chunk.byteslice(offset + 8, namlen),
                                 nul: chunk.getbyte(offset + 8 + namlen))
      end
      offset += reclen
    end
    [records, nil]
  end

  # The rules a record obeys on its own, a whiteout's included, as fsck_ffs's
  # dircheck() applies them: a name of 1 to 255 bytes without NUL or `/`
  # and followed by NUL, and type 14 exactly when the inode is 1.
  def record_failures(rec)
    [
      rec.name.empty? && "empty name",
      (rec.name.include?("\0") || rec.name.include?("/")) && "the name holds NUL or /",
      rec.nul.nonzero? && "the name is not followed by a NUL byte",
      (rec.type == DT_WHT) != (rec.ino == WHITEOUT_INO) && "type #{rec.type} with inode #{rec.ino}"
    ].grep(String)
  end

  # The first `limit` bytes of an inode's content.
  def read_content(volume, geo, inode, limit:)
    out = +"".b
    each_content(volume, geo, inode) do |piece|
      out << piece.byteslice(0, limit - out.bytesize)
      break if out.bytesize >= limit
    end
    out
  end

  # A mapped symbolic link's target (design-ufs.md, Symbolic links): its
  # content, which is the whole target. An Error says why it cannot be
  # delivered: longer than SYMLINK_MAX bytes, holding a NUL byte, or
  # shorter than the size.
  def mapped_target(volume, geo, inode)
    raise Error, "target of #{inode.size} bytes" if inode.size > SYMLINK_MAX

    target = read_content(volume, geo, inode, limit: SYMLINK_MAX)
    raise Error, "target holds a NUL byte" if target.include?("\0")
    raise Error, "target of #{target.bytesize} bytes, size #{inode.size}" unless target.bytesize == inode.size

    target
  end

  private_class_method :failed, :log2, :size_rules, :shape_rules, :offset_rules, :stagger_rules, :ufs1_table_rules,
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
      when :file_flags then "#{hex(value)} #{names(FILE_FLAGS, value)}"
      when :oct then format("0%o", value)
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

  # ---- inodes, pointer trees and claims ------------------------------------

  # The problems one object (an inode, a directory) breaks: the first
  # PROBLEMS_PER_OBJECT texts, the ones printed, and a count of the rest. A
  # hostile pointer tree can break a rule at every pointer, so the texts
  # past those printed are counted and not kept, and adding to a Findings
  # costs the same however many came before.
  Findings = Data.define(:texts, :more) do
    def self.of(texts) = new(texts: texts.first(PROBLEMS_PER_OBJECT), more: [texts.size - PROBLEMS_PER_OBJECT, 0].max)

    def +(other)
      all = texts + other.texts
      Findings.new(texts: all.first(PROBLEMS_PER_OBJECT),
                   more: more + other.more + [all.size - PROBLEMS_PER_OBJECT, 0].max)
    end

    def empty? = texts.empty?
  end
  Findings::NONE = Findings.of([]).freeze

  # A fixed-length set of bits in a binary string, bit i in byte i / 8 at
  # bit i % 8, the order of the group maps.
  class Bits
    def initialize(length)
      @bytes = ("\0" * UfsInspect.ceil_div(length, 8)).b
    end

    def set?(index) = @bytes.getbyte(index >> 3).anybits?(1 << (index & 7))
    def set(index) = @bytes.setbyte(index >> 3, @bytes.getbyte(index >> 3) | (1 << (index & 7)))

    # Bits from..from + count - 1 as a "0"/"1" string.
    def slice(from, count)
      first = from >> 3
      @bytes.byteslice(first, ((from + count + 7) >> 3) - first).unpack1("b*")[from & 7, count]
    end
  end

  # The claims outnumber the volume's fragments, so some overlap is certain
  # and the scan stops (design-ufs.md, Verification, Ownership). It is not
  # an Error on purpose: the scan rescues Error per group and per inode to
  # report a failed read and go on, and must not go on after this.
  class Overclaimed < StandardError; end

  # The fragments claimed so far: the format's own ranges and every run an
  # inode holds. Claims are counted as they are made, so the scan's work is
  # bounded by fs_size however the pointers repeat. `shared?` tells whether
  # any fragment was claimed twice.
  class ClaimMap
    attr_reader :total

    def initialize(frags)
      @frags = frags
      @bits = Bits.new(frags)
      @shared = false
      @total = 0
    end

    # Claims `count` fragments at `start`, which lie inside the volume, and
    # returns how many an earlier claim holds.
    def claim(start, count)
      @total += count
      raise Overclaimed, "#{@total} fragments claimed on a volume of #{@frags}" if @total > @frags

      (start...start + count).count do |frag|
        held = @bits.set?(frag)
        @shared ||= held
        @bits.set(frag)
        held
      end
    end

    def shared? = @shared

    # The free map the claims imply over `count` fragments at `from`: "1"
    # for each fragment no claim covers.
    def free_bits(from, count) = @bits.slice(from, count).tr("01", "10")
  end

  # Walks one inode's pointer tree in logical order (design-ufs.md, Content
  # mapping) and yields an event for each pointer:
  #
  #   [:data, lbn, frag, count]        a data block, or the fragments of a tail
  #   [:indirect, level, frag, count]  an indirect block, before it is read
  #   [:hole, lbn, blocks]             a zero pointer: blocks never written
  #   [:problem, text]                 a pointer that breaks a rule
  #
  # A pointer the size does not require must be zero and is not followed,
  # in the inode and in each indirect block. The path's depth comes from the
  # logical block number, so `visit` recurses at most four deep whatever the
  # volume holds, and the consumer sees each indirect block before it is
  # read, so a consumer that claims it bounds the reads.
  class BlockMap
    def initialize(volume:, geo:, size:, pointers:)
      @volume = volume
      @geo = geo
      @size = size
      @pointers = pointers
      @nblocks = UfsInspect.ceil_div(size, geo.bsize)
    end

    def each(&emit)
      return enum_for(:each) unless emit

      @pointers.first(NDADDR).each_with_index do |ptr, lbn|
        visit(ptr, level: 0, lbn:, where: "direct pointer #{lbn}", emit:)
      end
      @pointers.drop(NDADDR).each_with_index.reduce(NDADDR) do |lbn, (ptr, index)|
        visit(ptr, level: index + 1, lbn:, where: "indirect pointer #{index + 1}", emit:)
        lbn + span(index + 1)
      end
      nil
    end

    private

    # The pointer at `where` covers span(level) logical blocks from `lbn`.
    def visit(ptr, level:, lbn:, where:, emit:)
      if lbn >= @nblocks
        emit.call([:problem, "#{where} is #{ptr}, beyond the size"]) unless ptr.zero?
        return
      end
      return emit.call([:hole, lbn, [span(level), @nblocks - lbn].min]) if ptr.zero?

      count = level.zero? ? data_frags(lbn) : @geo.frag
      return emit.call([:problem, "#{where} #{ptr}+#{count} is not a valid fragment run"]) unless @geo.valid_run?(ptr, count)
      return emit.call([:data, lbn, ptr, count]) if level.zero?

      emit.call([:indirect, level, ptr, count])
      follow(ptr, level:, lbn:, emit:)
    end

    # Visits the entries of an indirect block that the size requires; the
    # rest must be zero.
    def follow(ptr, level:, lbn:, emit:)
      entries = @volume.read(@geo.bytes(ptr), @geo.bsize).unpack(@geo.ufs2 ? "q<*" : "l<*")
      child = span(level - 1)
      needed = [UfsInspect.ceil_div(@nblocks - lbn, child), entries.size].min
      stray = entries.drop(needed).count(&:nonzero?)
      if stray.positive?
        emit.call([:problem, "indirect block #{ptr} (level #{level}) holds #{stray} pointers beyond the size"])
      end
      entries.first(needed).each_with_index do |entry, index|
        visit(entry, level: level - 1, lbn: lbn + (index * child), where: "entry #{index} of indirect block #{ptr}", emit:)
      end
    end

    def span(level) = @geo.nindir**level

    # The tail rule: the last block of a file below block 12 holds only the
    # fragments its bytes need; every other block is whole.
    def data_frags(lbn)
      tail = @size % @geo.bsize
      return @geo.frag unless lbn == @nblocks - 1 && lbn < NDADDR && tail.positive?

      UfsInspect.ceil_div(tail, @geo.fsize)
    end
  end

  # The rules an allocated inode's own fields obey (design-ufs.md, Kinds and
  # fields, Times, Symbolic links, Devices, Extended-attribute area, and the
  # inode-fields rule of Verification). Each returns problem texts.
  module InodeRules
    module_function

    # fsck_ffs reports an unallocated inode with a size or a pointer as
    # partially allocated; it obeys no other rule.
    def unallocated_failures(inode)
      return [] if inode.size.zero? && inode.pointers.all?(&:zero?)

      ["unallocated, with size #{inode.size} or a nonzero pointer"]
    end

    # The rules of an allocated inode (mode not zero).
    def failures(inode, geo:, hashes:)
      return ["mode #{format('0%o', inode.mode)} has no kind"] unless inode.kind

      size_failures(inode, geo) + time_failures(inode) + kind_failures(inode, geo) + hash_failures(inode, hashes)
    end

    # Whether the pointer words hold block addresses the mapper walks. A
    # FIFO or socket of size zero is walked too, so its words must be zero.
    def mapped?(inode, geo)
      return inode.size >= geo.maxsymlinklen if inode.type_bits == IFLNK

      !DEVICE_TYPES.include?(inode.type_bits)
    end

    def inline_link?(inode, geo) = inode.type_bits == IFLNK && inode.size < geo.maxsymlinklen

    def size_failures(inode, geo)
      size = inode.size
      limit = inode.dir? ? [DIR_SIZE_MAX, geo.file_limit].min : geo.file_limit
      [
        size > limit && "size #{size} exceeds the limit #{limit}",
        inode.dir? && !(size.positive? && (size % DIRBLKSIZ).zero?) &&
          "directory size #{size} is not a nonzero multiple of #{DIRBLKSIZ}",
        (EMPTY_TYPES + DEVICE_TYPES).include?(inode.type_bits) && size.nonzero? && "size #{size} on a #{inode.kind}"
      ].grep(String)
    end

    def time_failures(inode)
      inode.times.reject { |_, (_, nsec)| NSEC_RANGE.cover?(nsec) }.map { |name, (_, nsec)| "#{name} nanoseconds #{nsec}" }
    end

    def kind_failures(inode, geo)
      if DEVICE_TYPES.include?(inode.type_bits)
        device_failures(inode, geo)
      elsif inline_link?(inode, geo)
        inline_link_failures(inode, geo)
      else
        []
      end
    end

    # The number is the first word; the others are zero, and all ones in
    # the stored width is a number fsck_ffs clears.
    def device_failures(inode, geo)
      number = inode.pointers.first & ((1 << (8 * geo.pointer_bytes)) - 1)
      [
        inode.pointers.drop(1).any?(&:nonzero?) && "device words after the first are not zero",
        number == (1 << (8 * geo.pointer_bytes)) - 1 && "device number #{Fmt.hex(number)} is all ones"
      ].grep(String)
    end

    # The target holds no NUL, and the area past its last word is zero.
    def inline_link_failures(inode, geo)
      area = inode.pointer_area
      used = UfsInspect.roundup(inode.size, geo.pointer_bytes)
      [
        area.byteslice(0, inode.size).include?("\0") && "inline link target holds a NUL byte",
        area.byteslice(used..).count("\0") != area.bytesize - used && "inline link area is not zero past its target"
      ].grep(String)
    end

    def hash_failures(inode, hashes)
      return [] unless hashes && inode.di.di_ckhash

      computed = UfsInspect.ckhash(inode.raw, at: DI_CKHASH_OFFSET)
      stored = inode.di.di_ckhash
      computed == stored ? [] : ["check hash stored=#{Fmt.hex(stored)} computed=#{Fmt.hex(computed)}"]
    end

    # The attribute area's pointers, each with the fragments it must hold:
    # those the size requires, the last fragment-rounded as a file's tail
    # is, and 0 for a pointer that must be zero.
    def ea_frags(inode, geo)
      extsize = inode.di.di_extsize
      nblocks = UfsInspect.ceil_div(extsize, geo.bsize)
      tail = extsize % geo.bsize
      inode.di.di_extb.each_with_index.map do |ptr, index|
        count = if index >= nblocks then 0
                elsif index == nblocks - 1 && tail.positive? then UfsInspect.ceil_div(tail, geo.fsize)
                else geo.frag
                end
        [ptr, count]
      end
    end

    # The extended-attribute records of a UFS2 area's bytes (design-ufs.md,
    # Extended-attribute area): [[namespace, name, value]] and the first
    # record that breaks the frame, or nil. Each record is at least 8 bytes
    # long, so the loop ends.
    def ea_records(bytes)
      records = []
      offset = 0
      while offset < bytes.bytesize
        length, namespace, pad, namelen = bytes.unpack("@#{offset}L<CCC")
        base = UfsInspect.roundup(7 + namelen.to_i, 8)
        unless namelen && (length % 8).zero? && length >= base + pad && offset + length <= bytes.bytesize
          return [records, "attribute record at #{offset}: length #{length.inspect}"]
        end

        records << [namespace, bytes.byteslice(offset + 7, namelen), bytes.byteslice(offset + base, length - base - pad)]
        offset += length
      end
      [records, nil]
    end

    private_class_method :time_failures, :kind_failures, :device_failures,
                         :inline_link_failures, :hash_failures
  end

  # What the inode scan learned: the claims, the allocated inodes with their
  # mode and link count, each group's directory count, and the reasons the
  # claims are incomplete. Group maps derived from it replace the stored
  # ones in the group checks once it is complete.
  class Census
    Allocated = Data.define(:mode, :nlink, :flags) do
      def type_bits = mode & IFMT
      def kind = KINDS[type_bits]
    end

    # What a gap removes, a closed set: :inodes, some inode records (an
    # unread group, a stopped scan), and with them claims and references;
    # :claims, some claims (a snapshot), so the maps and counts; :rule, one
    # provisional rule, nothing else.
    GAP_KINDS = %i[inodes claims rule].freeze

    attr_reader :claims, :allocated, :ndir

    def initialize(geo)
      @geo = geo
      @claims = ClaimMap.new(geo.size)
      @used = Bits.new(geo.inodes)
      @readable = nil
      @allocated = {}
      @ndir = Array.new(geo.ncg, 0)
      @gaps = []
    end

    def add(inode)
      @used.set(inode.ino)
      @allocated[inode.ino] = Allocated.new(mode: inode.mode, nlink: inode.nlink, flags: inode.di.di_flags)
      @ndir[inode.ino / @geo.ipg] += 1 if inode.dir?
    end

    def gap(kind) = GAP_KINDS.include?(kind) ? @gaps << kind : raise(ArgumentError, "gap kind #{kind}")
    def inodes_complete? = !@gaps.include?(:inodes)
    def claims_complete? = inodes_complete? && !@gaps.include?(:claims)

    # The inodes whose content may be read: those whose claims were complete
    # and held by no other owner. Only the scan's last step, once every
    # claim is known, settles the set, and it is never changed after; until
    # then no inode is readable, so a scan that stopped early reads nothing.
    def settle(readable)
      raise ArgumentError, "the readable inodes are settled once" if @readable

      @readable = readable
    end

    def readable?(ino) = @readable&.set?(ino) || false

    # The inode map the allocated inodes imply, with inodes 0 and 1 marked
    # used in group 0.
    def inode_bits(cgx)
      bits = @used.slice(cgx * @geo.ipg, @geo.ipg)
      cgx.zero? ? "11#{bits[2..]}" : bits
    end

    def free_bits(cgx) = @claims.free_bits(@geo.cgbase(cgx), @geo.ndblk(cgx))
  end

  # Where the inspector's output goes and how many problems, refusals and
  # incomplete checks it has printed.
  class Reporter
    attr_reader :problems, :unsupported, :incomplete, :checks_only

    def initialize(out:, checks_only:)
      @out = out
      @checks_only = checks_only
      @problems = 0
      @unsupported = 0
      @incomplete = 0
    end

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

    def gap(text)
      @incomplete += 1
      say("incomplete: #{text}")
    end

    # One object's problems: at most PROBLEMS_PER_OBJECT lines of them and
    # one counting the rest.
    def findings_of(context, findings)
      findings.texts.each { problem("#{context}: #{_1}") }
      problem("#{context}: #{findings.more} more problems") if findings.more.positive?
    end

    def problems_of(context, texts) = findings_of(context, Findings.of(texts))
  end

  # The inode scan (design-ufs.md, Verification, Inode scan): claims the
  # format's ranges, then decodes every initialized inode of every group in
  # inode order, checks its fields, walks its pointer tree and attribute
  # area and claims what they hold. `run` returns the Census.
  class Scanner
    # What claiming part of an inode gives: the fragments claimed (nil when
    # a read failed) and the problems met, as Findings, so a tree that
    # breaks a rule at every pointer costs constant work per pointer.
    Claimed = Data.define(:frags, :problems) do
      def self.problem(text) = new(frags: 0, problems: Findings.of([text]))
      def +(other) = with(frags: frags && other.frags && frags + other.frags, problems: problems + other.problems)
    end
    Claimed::NONE = Claimed.new(frags: 0, problems: Findings::NONE).freeze

    def initialize(volume:, sb:, geo:, report:, list: false)
      @volume = volume
      @sb = sb
      @geo = geo
      @report = report
      @list = list
      @census = Census.new(geo)
      @clean = Bits.new(geo.inodes)
      @snapinum = sb.fs_snapinum.take_while(&:nonzero?)
      @initialized = 0
    end

    def run
      claim_format
      @geo.ncg.times { scan_group(_1) }
      check_snapshot_list
      print_summary
      settle_ownership
      @census
    rescue Overclaimed => e
      @report.problem("ownership: #{e.message}; the scan stopped")
      gap(:inodes, "the scan stopped before every inode was read")
      @census
    end

    # One inode checked as the scan checks it, against the format's claims
    # alone (--inode): its problems, and whether its content may be read.
    # `observe` sees each event of the pointer tree as it is claimed.
    def check_alone(inode, &observe)
      claim_format
      problems = check_inode(inode, &observe)
      [problems, @clean.set?(inode.ino)]
    end

    private

    def gap(kind, text)
      @report.gap(text)
      @census.gap(kind)
    end

    # The ranges the format owns: group 0 up to its data area, every other
    # group from its superblock copy to its data area, and the summary area.
    def claim_format
      ranges = (0...@geo.ncg).map { |cgx| [cgx.zero? ? 0 : @geo.cgsblock(cgx), @geo.cgdmin(cgx)] }
      ranges << [@geo.csaddr, @geo.csaddr + @geo.summary_frags]
      ranges.each do |from, to|
        to = [to, @geo.size].min
        next unless to > from

        overlap = @census.claims.claim(from, to - from)
        @report.problem("format: fragments #{from}-#{to - 1} overlap #{overlap} claimed fragments") if overlap.positive?
      end
    end

    # Reads the group's initialized inodes one inode block at a time.
    # Inodes 0 and 1 are never examined, as in fsck_ffs.
    def scan_group(cgx)
      count = initialized_count(cgx)
      return unless count

      @initialized += count
      first = cgx * @geo.ipg
      (0...count).each_slice(@geo.inopb) do |slice|
        block = @volume.read(@geo.inode_byte(first + slice.first), slice.size * @geo.inode_bytes)
        slice.each_with_index do |index, k|
          next if first + index < ROOT_INO

          raw = block.byteslice(k * @geo.inode_bytes, @geo.inode_bytes)
          scan_inode(Inode.decode(raw, ino: first + index, ufs2: @geo.ufs2))
        end
      end
    rescue Error => e
      @report.problem("group #{cgx} inodes: #{e.message}")
      gap(:inodes, "group #{cgx}: its inodes could not all be read")
    end

    # UFS2 initializes inode blocks lazily, so only the first cg_initediblk
    # inodes of a group are decoded; UFS1 initializes them all.
    def initialized_count(cgx)
      return @geo.ipg unless @geo.ufs2

      header = GroupHeader.decode(@volume.read(@geo.bytes(@geo.cgtod(cgx)), CG_HEADER_BYTES))
      return [header.cg_initediblk, @geo.ipg].min if header.cg_magic == CG_MAGIC

      gap(:inodes, "group #{cgx}: no group magic, so its initialized inodes are unknown")
      nil
    end

    def scan_inode(inode)
      return check_unallocated(inode) unless inode.allocated?

      @census.add(inode)
      list(inode) if @list
      @report.findings_of("inode #{inode.ino}", check_inode(inode))
    end

    # Checks one allocated inode, for the scan and for --inode alike: it
    # reports a link target the design refuses and a snapshot whose claims
    # are not read, and returns the problems of its fields and, unless it
    # is a snapshot, of claiming what it holds. An inode whose tree and
    # attribute area raised no problem and whose size is within its kind's
    # limit is clean; settle_ownership decides whether the clean inodes are
    # readable. Only readable content is ever read, so every later read is
    # bounded by the claims, hence by fs_size.
    def check_inode(inode, &observe)
      refuse_link(inode)
      gap(:claims, "inode #{inode.ino} is a snapshot; its claims are not read") if snapshot?(inode)
      problems = Findings.of(InodeRules.failures(inode, geo: @geo, hashes: @sb.keeps_hash?(CK_INODE)))
      return problems if snapshot?(inode) || !inode.kind

      claimed = claim_inode(inode, &observe)
      held = claimed.problems + Findings.of(block_count_problems(inode, claimed.frags))
      @clean.set(inode.ino) if held.empty? && InodeRules.size_failures(inode, @geo).empty?
      problems + held
    end

    # Settles which inodes may be read, once every claim is known
    # (design-ufs.md, Verification: ownership before content). A clean
    # inode met no earlier claim, but a later inode may still share its
    # fragments, and the claim map does not record whose they were. So the
    # clean inodes are readable only when no fragment was claimed twice;
    # otherwise the volume already fails, and no content is read.
    def settle_ownership
      return @census.settle(@clean) unless @census.claims.shared?

      @report.gap("content is not read: some fragments have two owners")
      @census.settle(Bits.new(@geo.inodes))
    end

    # A target of zero bytes or beyond the common limit cannot be read
    # (design-ufs.md, Symbolic links).
    def refuse_link(inode)
      return unless inode.type_bits == IFLNK && !inode.size.between?(1, SYMLINK_MAX)

      @report.refuse("inode #{inode.ino}: symbolic link target of #{inode.size} bytes")
    end

    def check_unallocated(inode)
      InodeRules.unallocated_failures(inode).each { @report.problem("inode #{inode.ino}: #{_1}") }
    end

    def snapshot?(inode) = inode.di.di_flags.anybits?(SF_SNAPSHOT) || @snapinum.include?(inode.ino)

    # di_blocks counts every fragment claimed, in 512-byte units; unknown
    # claims (a read failed) leave it unchecked.
    def block_count_problems(inode, frags)
      return [] unless frags

      expected = frags * (@geo.fsize / 512)
      inode.di.di_blocks == expected ? [] : ["di_blocks #{inode.di.di_blocks}, the claims give #{expected}"]
    end

    # Claims everything the inode holds. A failed read leaves the fragment
    # count unknown (nil).
    def claim_inode(inode, &observe)
      tree = InodeRules.mapped?(inode, @geo) ? claim_tree(inode, &observe) : Claimed::NONE
      tree + claim_attributes(inode)
    rescue Error => e
      Claimed.new(frags: nil, problems: Findings.of([e.message]))
    end

    # A directory has no holes, and the last block of every mapped inode is
    # allocated (design-ufs.md, Content mapping). `observe` sees each event
    # before it is claimed.
    def claim_tree(inode, &observe)
      claimed = Claimed::NONE
      last = nil
      BlockMap.new(volume: @volume, geo: @geo, size: inode.size, pointers: inode.pointers).each do |event|
        observe&.call(event)
        case event
        in [:data, lbn, frag, count]
          claimed += take(frag, count)
          last = lbn
        in [:indirect, _, frag, count]
          claimed += take(frag, count)
        in [:hole, lbn, _]
          claimed += Claimed.problem("directory hole at block #{lbn}") if inode.dir?
        in [:problem, text]
          claimed += Claimed.problem(text)
        end
      end
      nblocks = UfsInspect.ceil_div(inode.size, @geo.bsize)
      return claimed unless nblocks.positive? && last != nblocks - 1

      claimed + Claimed.problem("the last block, #{nblocks - 1}, is not allocated")
    end

    def take(frag, count)
      overlap = @census.claims.claim(frag, count)
      return Claimed.new(frags: count, problems: Findings::NONE) if overlap.zero?

      Claimed.new(frags: count, problems: Findings.of(["fragments #{frag}+#{count} overlap #{overlap} claimed before"]))
    end

    # The UFS2 attribute area: the pointers its size requires are valid
    # runs and the others zero. Its records are checked once the frame
    # holds; a broken record makes verification incomplete, not failed,
    # until E7 confirms the rules.
    def claim_attributes(inode)
      extsize = inode.di.di_extsize
      return Claimed::NONE if extsize.zero? && inode.di.di_extb.all?(&:zero?)
      return Claimed.problem("attribute area size #{extsize} exceeds #{NXADDR} blocks") if extsize > NXADDR * @geo.bsize

      claimed = InodeRules.ea_frags(inode, @geo).each_with_index.map do |(ptr, count), index|
        claim_attribute_run(ptr, count, index)
      end.reduce(Claimed::NONE, :+)
      check_attribute_records(inode) if claimed.problems.empty? && extsize.positive?
      claimed
    end

    def claim_attribute_run(ptr, count, index)
      if count.zero?
        ptr.zero? ? Claimed::NONE : Claimed.problem("attribute pointer #{index} is #{ptr}, beyond the area's size")
      elsif @geo.valid_run?(ptr, count)
        take(ptr, count)
      else
        Claimed.problem("attribute pointer #{index} #{ptr}+#{count} is not a valid fragment run")
      end
    end

    def check_attribute_records(inode)
      _, broken = InodeRules.ea_records(UfsInspect.read_attributes(@volume, @geo, inode))
      gap(:rule, "inode #{inode.ino}: #{broken} (provisional, E7)") if broken
    end

    # A listed snapshot is an allocated regular file carrying the flag.
    def check_snapshot_list
      @snapinum.each do |ino|
        entry = @census.allocated[ino]
        next if entry && entry.type_bits == IFREG && entry.flags.anybits?(SF_SNAPSHOT)

        @report.problem("superblock: fs_snapinum lists inode #{ino}, which is not an allocated snapshot")
      end
    end

    def list(inode)
      di = inode.di
      @report.say("inode #{inode.ino} #{inode.kind || '?'} mode=#{format('0%o', inode.mode)} nlink=#{inode.nlink} " \
                  "size=#{inode.size} blocks=#{di.di_blocks} uid=#{di.di_uid} gid=#{di.di_gid} " \
                  "flags=#{Fmt.hex(di.di_flags)} extsize=#{di.di_extsize}")
    end

    def print_summary
      kinds = @census.allocated.values.map { _1.kind || "none" }.tally.sort.to_h
      @report.say("initialized #{@initialized}")
      @report.say("allocated #{@census.allocated.size} #{Fmt.pairs(kinds)}")
      @report.say("claimed_frags #{@census.claims.total}")
    end
  end

  # The namespace walk (design-ufs.md, Directories; Verification,
  # References). An explicit stack visits every directory from the root. A
  # directory is entered, its records read, at most once: at the first
  # record that leads to it, and only when the scan found its claims
  # exclusive. Its subdirectories are followed only when its `.` names it
  # and its `..` the directory whose record led to it. So a cycle or a
  # second path ends in a problem line rather than a loop, and the bytes
  # read are bounded by the claims. The records the walk keeps are
  # bounded too: it stops, incomplete, once it has read MAX_RECORDS
  # records or MAX_NAME_BYTES of their names. Every record naming an
  # allocated inode is counted, `.` and `..` included. `entries` holds one
  # Entry per name, the root's first; a path is the chain of its parents'
  # names, built only when --tree prints it.
  class Namespace
    Entry = Data.define(:parent, :name, :ino)
    Visit = Data.define(:ino, :parent, :entry, :depth)
    DOTS = [".", ".."].freeze

    attr_reader :entries

    def initialize(volume:, geo:, census:, report:)
      @volume = volume
      @geo = geo
      @census = census
      @report = report
      @refs = Hash.new(0)
      @parent_records = Hash.new(0)
      @entered = {}
      @entries = [Entry.new(parent: nil, name: "".b, ino: ROOT_INO)]
      @complete = true
      @records_left = MAX_RECORDS
      @name_bytes_left = MAX_NAME_BYTES
      @targets = {}
    end

    def walk
      stack = [Visit.new(ino: ROOT_INO, parent: ROOT_INO, entry: 0, depth: 0)]
      stack.concat(enter(stack.pop)) until stack.empty? || spent?
      @report.say("directories #{@entered.size}")
      @report.say("names #{@entries.size}")
      self
    end

    # Joins the records with the allocated inodes: every allocated inode is
    # named, its link count equals its records, and a directory other than
    # the root has exactly one record besides `.` and `..`. A record the walk
    # refused (a repeated name, say) still counts toward the link count.
    # The problems are folded into Findings inode by inode, so a volume of
    # unnamed inodes keeps only the texts printed.
    def check_references
      return @report.gap("references are not checked: the walk did not enter every directory") unless @complete

      findings = @census.allocated.reduce(Findings::NONE) do |found, (ino, entry)|
        found + Findings.of(reference_problems(ino, entry))
      end
      @report.findings_of("references", findings)
    end

    private

    def reference_problems(ino, entry)
      count = @refs[ino]
      return ["inode #{ino} (#{entry.kind || 'none'}) is allocated and no record names it"] if count.zero?

      [
        count != entry.nlink && "inode #{ino}: di_nlink #{entry.nlink}, #{count} records name it",
        entry.type_bits == IFDIR && ino != ROOT_INO && @parent_records[ino] != 1 &&
          "directory #{ino} has #{@parent_records[ino]} accepted records besides . and .."
      ].grep(String)
    end

    # Decodes one directory and returns the visits of its subdirectories;
    # every early return enters nothing below it. A directory counts as
    # entered before it is read, whatever its records turn out to be, so
    # its blocks are read once however many records lead to it; any later
    # record leading there is a second name, which the format forbids.
    # The problems of the records read are reported even when the budgets
    # run out inside the directory.
    def enter(visit)
      name = @entries[visit.entry].name
      context = "directory #{visit.ino} #{(name.empty? ? '/' : name).dump}"
      return refuse_depth(context) if visit.depth > MAX_DEPTH
      return no_children(context, ["is entered a second time"]) if @entered.key?(visit.ino)
      return no_children(context, ["inode #{visit.ino} is not an allocated directory"]) unless directory?(visit.ino)
      return unread(context) unless @census.readable?(visit.ino)

      @entered[visit.ino] = true
      records, problems = read_records(visit.ino)
      dots = dot_problems(visit, records)
      @report.findings_of(context, Findings.of(problems) + record_findings(records, dots))
      return stop(context) if spent?
      return [] unless dots.empty?

      records.each { @refs[_1.ino] += 1 if @census.allocated.key?(_1.ino) }
      children(visit, records.drop(2), context)
    end

    def directory?(ino) = @census.allocated[ino]&.type_bits == IFDIR

    # The dot problems when the dots fail: the walk then neither judges nor
    # counts the records, and follows none of them, so whatever they name
    # appears unnamed to check_references. Otherwise the problems of the
    # records, folded record by record so only the texts printed are kept.
    def record_findings(records, dots)
      return Findings.of(dots) unless dots.empty?

      records.reduce(Findings::NONE) { |found, rec| found + Findings.of(record_problems(rec)) }
    end

    def refuse_depth(context)
      @complete = false
      @report.gap("#{context}: deeper than #{MAX_DEPTH} levels; not entered")
      []
    end

    # A directory the scan did not settle as readable is not read, so the
    # records below it are unknown and the references are not judged.
    def unread(context)
      @complete = false
      no_children(context, ["not read: the scan did not settle it as readable"])
    end

    # The budgets are spent: the walk stops here and the references are
    # not judged.
    def stop(context)
      @complete = false
      @report.gap("#{context}: the walk has read #{MAX_RECORDS} records or #{MAX_NAME_BYTES} bytes of names; it stops")
      []
    end

    def spent? = @records_left.negative? || @name_bytes_left.negative?

    # Takes one chunk's records from the walk's budgets.
    def spend(records)
      @records_left -= records.size
      @name_bytes_left -= records.sum { _1.name.bytesize }
    end

    def no_children(context, problems)
      @report.problems_of(context, problems)
      []
    end

    def refuse_whiteouts(context, whiteouts)
      whiteouts.first(PROBLEMS_PER_OBJECT).each { @report.refuse("#{context}: whiteout #{_1.name.dump}") }
      rest = whiteouts.size - PROBLEMS_PER_OBJECT
      @report.refuse("#{context}: #{rest} more whiteouts") if rest.positive?
    end

    # The directory's records in order, and the problems met reading them.
    # Reading stops once a directory has more problems than are printed,
    # and once the walk's budgets are spent: each chunk is charged as it is
    # parsed, so the records kept exceed the budget by one chunk at most.
    def read_records(ino)
      records = []
      problems = []
      buffer = +"".b
      offset = 0
      UfsInspect.each_content(@volume, @geo, UfsInspect.read_inode(@volume, @geo, ino)) do |piece|
        buffer << piece
        while buffer.bytesize >= DIRBLKSIZ && !spent?
          chunk_records, broken = UfsInspect.parse_chunk(buffer.slice!(0, DIRBLKSIZ), base: offset)
          spend(chunk_records)
          records.concat(chunk_records)
          problems << broken if broken
          offset += DIRBLKSIZ
        end
        break if spent? || problems.size > PROBLEMS_PER_OBJECT
      end
      [records, problems]
    rescue Error => e
      [records, problems + [e.message]]
    end

    # The first record is `.` naming the directory and the second, right
    # after it, `..` naming the parent the walk came from.
    def dot_problems(visit, records)
      dot, dotdot = records
      [
        !(dot && dot.offset.zero? && dot.name == "." && dot.ino == visit.ino) &&
          "the first record is not . naming #{visit.ino}",
        !(dot && dotdot && dotdot.offset == dot.reclen && dotdot.name == ".." && dotdot.ino == visit.parent) &&
          "the second record is not .. naming #{visit.parent}"
      ].grep(String)
    end

    # The rules a record obeys on its own (UfsInspect.record_failures), and
    # for a record other than a whiteout an allocated inode of its type;
    # type 0 is a failure under verification, as in fsck_ffs.
    def record_problems(rec)
      target = @census.allocated[rec.ino]
      texts = UfsInspect.record_failures(rec) + [
        !rec.whiteout? && !target && "inode #{rec.ino} is not an allocated inode",
        target && rec.type.zero? && "type 0",
        target && rec.type.nonzero? && rec.type != target.type_bits >> 12 &&
          "type #{rec.type}, the inode is a #{target.kind || 'none'}"
      ].grep(String)
      texts.map { "record #{rec.name.dump} at #{rec.offset}: #{_1}" }
    end

    # A record of type 4 or 0 takes its inode number as a second comparison
    # key (design-ufs.md, Dot entries and the parent rule).
    def directory_key?(rec) = [0, IFDIR >> 12].include?(rec.type)

    # Records the names below `.` and `..` and returns the visits of the
    # subdirectories. A further `.` or `..`, a record naming the directory or
    # its parent, a repeated name and a repeated directory key are refused
    # and not followed; a whiteout takes part in these rules as any name
    # does, and only one that passes them is classified as unsupported. A
    # symbolic link's target is checked for each name it has.
    def children(visit, records, context)
      names = records.map(&:name).tally
      keys = records.select { directory_key?(_1) }.map(&:ino).tally
      refusals = records.map { refusal(_1, visit:, names:, keys:) }
      accepted = records.zip(refusals).filter_map { |rec, refused| rec unless refused }
      whiteouts, live = accepted.partition(&:whiteout?)
      @report.problems_of(context, refusals.compact.uniq + live.filter_map { target_problem(_1) })
      refuse_whiteouts(context, whiteouts)
      live.filter_map { child(visit, _1) }
    end

    # The walk checks a mapped symbolic link's target for each of its names,
    # as reading does (design-ufs.md, Verification): a problem text, or nil.
    # The target is read once per inode and its verdict kept, so a link
    # named a million times is read once.
    def target_problem(rec)
      return unless @census.allocated[rec.ino]&.type_bits == IFLNK

      failure = @targets.fetch(rec.ino) { @targets[rec.ino] = target_failure(rec.ino) }
      failure && "record #{rec.name.dump} at #{rec.offset}: symbolic link #{rec.ino}: #{failure}"
    end

    # Why a link's mapped target cannot be delivered, or nil. An inline
    # target was checked with its inode; a target the scan refused as too
    # long, or found unreadable, is not read here.
    def target_failure(ino)
      return unless @census.readable?(ino)

      inode = UfsInspect.read_inode(@volume, @geo, ino)
      return if InodeRules.inline_link?(inode, @geo) || inode.size > SYMLINK_MAX

      UfsInspect.mapped_target(@volume, @geo, inode)
      nil
    rescue Error => e
      e.message
    end

    # Why a record is refused, or nil.
    def refusal(rec, visit:, names:, keys:)
      if DOTS.include?(rec.name) then "a further #{rec.name} record"
      elsif [visit.ino, visit.parent].include?(rec.ino) then "#{rec.name.dump} names the directory or its parent"
      elsif names[rec.name] > 1 then "the name #{rec.name.dump} repeats"
      elsif directory_key?(rec) && keys[rec.ino] > 1 then "directory inode #{rec.ino} has two records"
      end
    end

    def child(visit, rec)
      return unless @census.allocated.key?(rec.ino)

      @entries << Entry.new(parent: visit.entry, name: rec.name, ino: rec.ino)
      return unless directory?(rec.ino)

      @parent_records[rec.ino] += 1
      Visit.new(ino: rec.ino, parent: visit.ino, entry: @entries.size - 1, depth: visit.depth + 1)
    end
  end

  # The --tree lines: one per name, in the columns of capture.rb's
  # manifest.txt (path, kind, size, mode, uid, gid, mtime and birthtime in
  # nanoseconds, file flags, hard-link group, extended attributes, content)
  # and then the inode number, sorted by path bytes. A UFS1 inode has no
  # birth time; its column is the value FreeBSD reports for one. Content is
  # read only from inodes the scan marked readable. Only the sort keys,
  # a path and an inode number per name, are held; each line is rendered
  # as it is printed. Three budgets bound the work and output an image can
  # demand, each with one incomplete line once spent. Past TREE_PATH_BYTES
  # of paths the listing stops. Past TREE_HASH_BYTES hashed, holes
  # included, no further file is hashed. Past TREE_COLUMN_BYTES of
  # attribute and link target columns printed, every name of an inode
  # counted, no further such column is listed.
  class Tree
    UFS1_BIRTHTIME = -1_000_000_000 # stat(2) on UFS1: tv_sec -1, tv_nsec 0
    TREE_PATH_BYTES = 1 << 28
    TREE_HASH_BYTES = 1 << 32
    TREE_COLUMN_BYTES = 1 << 28
    BUDGET_GAPS = {
      hash: "tree: the hash budget of #{TREE_HASH_BYTES} bytes is spent; no further file is hashed",
      columns: "tree: the column budget of #{TREE_COLUMN_BYTES} bytes is spent; " \
               "no further attributes or link targets are listed"
    }.freeze
    UNLISTED = "unlisted(column budget spent)"

    def initialize(volume:, geo:, census:, report:)
      @volume = volume
      @geo = geo
      @census = census
      @report = report
      @left = { hash: TREE_HASH_BYTES, columns: TREE_COLUMN_BYTES }
      @spent = {}
      @columns = {}
    end

    # Yields the lines in path order. A hard-link group is numbered by the
    # first of its names in that order.
    def each_line(entries)
      sorted = paths(entries).sort_by(&:first)
      groups = sorted.map(&:last).select { hard_linked?(_1) }.uniq.each_with_index.to_h
      sorted.each { |path, ino| yield line(path, UfsInspect.read_inode(@volume, @geo, ino), groups[ino]) }
    end

    private

    # [path, ino] of each entry, a path being its parents' names joined by
    # "/"; entries come after their parents, so each path extends one
    # already built.
    def paths(entries)
      built = []
      total = 0
      entries.each do |entry|
        path = entry.parent ? "#{built[entry.parent]}/#{entry.name}".b : "".b
        total += path.bytesize
        if total > TREE_PATH_BYTES
          @report.gap("tree: paths exceed #{TREE_PATH_BYTES} bytes; the listing stops")
          break
        end
        built << path
      end
      built.zip(entries).map { |path, entry| [path, entry.ino] }
    end

    def hard_linked?(ino)
      entry = @census.allocated[ino]
      !entry.nil? && entry.nlink > 1 && entry.type_bits != IFDIR
    end

    def line(path, inode, group)
      di = inode.di
      [(path.empty? ? "/" : path).dump, inode.kind || "none", inode.size, format("%04o", inode.mode & 0o7777),
       di.di_uid, di.di_gid, nanoseconds(inode.times[:mtime]),
       inode.times[:birthtime] ? nanoseconds(inode.times[:birthtime]) : UFS1_BIRTHTIME,
       Fmt.hex(di.di_flags), group ? "link#{group}" : "-", attributes(inode), content(inode), inode.ino].join("\t")
    end

    def nanoseconds((sec, nsec)) = (sec * 1_000_000_000) + nsec

    # The attribute column. An inode's column is built once and kept for
    # its other names; the area it reads is readable, so its claims are
    # exclusive and the areas read add up to at most fs_size. Each name
    # printed is charged its column's bytes, and once the budget is spent
    # no column is built, so the columns kept stay within the budget plus
    # one column.
    def attributes(inode)
      return "-" if inode.di.di_extsize.zero?
      return "unread(claims not verified)" unless @census.readable?(inode.ino)
      return UNLISTED if @spent[:columns]

      column = @columns.fetch(inode.ino) { @columns[inode.ino] = attribute_column(inode) }
      spend(:columns, column.bytesize) ? column : UNLISTED
    end

    # NAMESPACE.NAME=SHA-256 of each value, user then system, each sorted
    # by name and value as capture.rb sorts them.
    def attribute_column(inode)
      records, broken = InodeRules.ea_records(UfsInspect.read_attributes(@volume, @geo, inode))
      return "unreadable(#{broken})" if broken

      by_space = records.group_by(&:first)
      items = EA_NAMESPACES.flat_map do |number, space|
        by_space.fetch(number, []).map { [_2, _3] }.sort.map do |name, value|
          "#{"#{space}.#{name}".b.dump}=#{Digest::SHA256.hexdigest(value)}"
        end
      end
      items.empty? ? "-" : items.join(",")
    rescue Error => e
      "unreadable(#{e.message})"
    end

    def content(inode)
      case inode.type_bits
      when IFREG then file_hash(inode)
      when IFLNK then target_column(inode)
      when *DEVICE_TYPES then format("rdev 0x%x", inode.pointers.first & ((1 << (8 * @geo.pointer_bytes)) - 1))
      else "-"
      end
    rescue Error => e
      "unreadable(#{e.message})"
    end

    def file_hash(inode)
      return "unread(claims not verified)" unless @census.readable?(inode.ino)
      return "unhashed(#{inode.size} bytes)" unless inode.size <= HASH_LIMIT && spend(:hash, inode.size)

      digest = Digest::SHA256.new
      UfsInspect.each_content(@volume, @geo, inode) { digest.update(_1) }
      digest.hexdigest
    end

    # Takes `bytes` from the named budget; false, and one incomplete line
    # per budget, once the budget cannot cover them.
    def spend(budget, bytes)
      if bytes > @left[budget]
        @report.gap(BUDGET_GAPS[budget]) unless @spent[budget]
        @left[budget] = 0
        @spent[budget] = true
        return false
      end
      @left[budget] -= bytes
      true
    end

    # A link's target, read for each name and charged to the column budget
    # as an attribute column is: a target is at most SYMLINK_MAX bytes, so
    # the reads are bounded by the budget too.
    def target_column(inode)
      return UNLISTED if @spent[:columns]

      column = "-> #{target(inode).dump}"
      spend(:columns, column.bytesize) ? column : UNLISTED
    end

    def target(inode)
      return inode.pointer_area.byteslice(0, inode.size) if InodeRules.inline_link?(inode, @geo)
      raise Error, "claims not verified" unless @census.readable?(inode.ino)

      UfsInspect.mapped_target(@volume, @geo, inode)
    end
  end

  # Prints a volume. Problems and refusals are counted for the exit status.
  class Inspector
    # `checks_only` leaves out the structure dumps (--summary); `list`
    # lists the allocated inodes (--inodes), `tree` prints the namespace
    # (--tree) and `inode` dumps one inode instead of the walk (--inode).
    def initialize(volume:, out:, only_group: nil, checks_only: false, list: false, tree: false, inode: nil)
      @volume = volume
      @report = Reporter.new(out:, checks_only:)
      @only_group = only_group
      @list = list
      @tree = tree
      @inode = inode
      @census = nil
    end

    def problems = @report.problems
    def unsupported = @report.unsupported + @report.incomplete

    # Probe, superblock, state and geometry; then the inode scan, whose
    # claims and allocated inodes the group checks derive their maps and
    # counts from, the namespace, and the groups and their totals.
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
      bounded = within_limits?(geo)
      return dump_inode(sb, geo, bounded:) if @inode

      @census = scan(sb, geo) if bounded
      walk_namespace(geo) if @census
      totals = walk_groups(sb:, geo:)
      print_totals(sb, totals) if totals
    end

    private

    def say(text) = @report.say(text)
    def section(name) = @report.section(name)
    def detail(name, value) = @report.detail(name, value)
    def problem(text) = @report.problem(text)
    def refuse(text) = @report.refuse(text)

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
      @report.gap("the volume is not clean, so it is never reported valid") unless sb.clean?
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

    # ---- inodes and namespace -----------------------------------------------

    # Whether the volume is within the inspector's limits, checked once
    # before any mode walks an inode: every claim map and allocation bitmap
    # is sized from fs_size and the inode count, which the limits bound, and
    # the claims bound every read by fs_size, which must then be the image's
    # size and no more.
    def within_limits?(geo)
      if geo.size > MAX_CLAIM_FRAGS || geo.inodes > MAX_INODES
        @report.gap("#{geo.size} fragments and #{geo.inodes} inodes exceed the inspector's limits " \
                    "(#{MAX_CLAIM_FRAGS} and #{MAX_INODES}); inodes, directories and maps are not checked")
        return false
      end
      return true if geo.bytes(geo.size) <= @volume.size

      @report.gap("the volume is shorter than it declares; inodes, directories and maps are not checked")
      false
    end

    def scan(sb, geo)
      section("inodes")
      Scanner.new(volume: @volume, sb:, geo:, report: @report, list: @list).run
    end

    def walk_namespace(geo)
      section("namespace")
      return @report.gap("the namespace is not walked: some inodes were not read") unless @census.inodes_complete?

      namespace = Namespace.new(volume: @volume, geo:, census: @census, report: @report).walk
      namespace.check_references
      return unless @tree

      section("tree")
      Tree.new(volume: @volume, geo:, census: @census, report: @report).each_line(namespace.entries) { say(_1) }
    end

    # --inode N: the inode's fields, its pointer tree with data runs
    # coalesced, its attribute area and, for a directory, its records. The
    # inode is checked by the scan's own rules (Scanner#check_alone), so it
    # breaks the same rules there and here, as problem lines. Past the
    # inspector's limits (`bounded` false) only its fields are checked, as
    # the scan, which does not run then, would not check them either.
    def dump_inode(sb, geo, bounded:)
      ino = @inode
      raise Error, "inode #{ino} does not exist (#{geo.inodes} inodes)" unless ino < geo.inodes

      inode = UfsInspect.read_inode(@volume, geo, ino)
      section("inode #{ino}")
      say("place byte=#{geo.inode_byte(ino)} group=#{ino / geo.ipg}")
      return say("initialized no: past cg_initediblk, so not decoded") unless initialized?(geo, ino)

      inode.fields.each { |field| Fmt.field_lines(field, inode.di.public_send(field.name)).each { say("#{_1} #{_2}") } }
      say("kind #{inode.kind || 'none'}")
      return @report.problems_of("inode #{ino}", InodeRules.unallocated_failures(inode)) unless inode.allocated?
      return @report.problems_of("inode #{ino}", InodeRules.failures(inode, geo:, hashes: sb.keeps_hash?(CK_INODE))) unless bounded

      problems, readable = dump_block_map(sb, geo, inode)
      InodeRules.ea_frags(inode, geo).each_with_index { |(ptr, count), i| say("attribute_pointer #{i} #{ptr} frags=#{count}") }
      @report.findings_of("inode #{ino}", problems)
      return unless inode.dir?
      return say("records not read: the scan would not read them") unless readable

      dump_records(geo, inode)
    end

    # Whether the scan decodes the inode: UFS2 initializes inode blocks
    # lazily, up to its group's cg_initediblk.
    def initialized?(geo, ino)
      return true unless geo.ufs2

      cgx, index = ino.divmod(geo.ipg)
      header = GroupHeader.decode(@volume.read(geo.bytes(geo.cgtod(cgx)), CG_HEADER_BYTES))
      index < [header.cg_initediblk, geo.ipg].min
    end

    # One line of the --inode block map: a BlockMap event, with consecutive
    # data blocks at consecutive fragments, and consecutive holes, merged.
    MapRun = Data.define(:kind, :lbn, :blocks, :frag, :frags, :level, :text) do
      def self.from(event)
        none = { lbn: 0, blocks: 0, frag: 0, frags: 0, level: nil, text: nil }
        case event
        in [:data, lbn, frag, count] then new(**none, kind: :data, lbn:, blocks: 1, frag:, frags: count)
        in [:hole, lbn, blocks] then new(**none, kind: :hole, lbn:, blocks:)
        in [:indirect, level, frag, count] then new(**none, kind: :indirect, level:, frag:, frags: count)
        in [:problem, text] then new(**none, kind: :problem, text:)
        end
      end

      def continued_by?(other)
        return false unless kind == other.kind && lbn + blocks == other.lbn

        kind == :hole || (kind == :data && frag + frags == other.frag)
      end

      def merge(other) = with(blocks: blocks + other.blocks, frags: frags + other.frags)

      def to_s
        case kind
        when :data then "data lbn=#{lbn}-#{lbn + blocks - 1} frags=#{frag}-#{frag + frags - 1}"
        when :hole then "hole lbn=#{lbn} blocks=#{blocks}"
        when :indirect then "indirect level=#{level} frag=#{frag}"
        else "pointer problem: #{text}"
        end
      end
    end

    # Checks the inode as the scan does, against the format's claims alone,
    # and prints its pointer tree from that walk: [problems, readable]. A run
    # is printed once the next cannot extend it, so only one run is held. A
    # tree whose claims outnumber fs_size stops the walk.
    def dump_block_map(sb, geo, inode)
      section("block map #{inode.ino}") if inode.kind && InodeRules.mapped?(inode, geo)
      pending = nil
      scanner = Scanner.new(volume: @volume, sb:, geo:, report: @report)
      checked = scanner.check_alone(inode) do |event|
        run = MapRun.from(event)
        if pending&.continued_by?(run)
          pending = pending.merge(run)
        else
          say(pending.to_s) if pending
          pending = run
        end
      end
      say(pending.to_s) if pending
      checked
    rescue Overclaimed => e
      say(pending.to_s) if pending
      fields = InodeRules.failures(inode, geo:, hashes: sb.keeps_hash?(CK_INODE))
      [Findings.of(fields + ["ownership: #{e.message}; the walk stopped"]), false]
    end

    # Prints the directory's records chunk by chunk; a chunk whose records
    # do not tile it, and a record that breaks the rules it obeys on its own,
    # are problems.
    def dump_records(geo, inode)
      section("records #{inode.ino}")
      offset = 0
      buffer = +"".b
      findings = Findings::NONE
      UfsInspect.each_content(@volume, geo, inode) do |piece|
        buffer << piece
        while buffer.bytesize >= DIRBLKSIZ
          records, broken = UfsInspect.parse_chunk(buffer.slice!(0, DIRBLKSIZ), base: offset)
          records.each { say("record #{_1.offset} ino=#{_1.ino} reclen=#{_1.reclen} type=#{_1.type} name=#{_1.name.dump}") }
          texts = records.flat_map { |rec| UfsInspect.record_failures(rec).map { "record #{rec.offset}: #{_1}" } }
          findings += Findings.of(texts + [broken].compact)
          offset += DIRBLKSIZ
        end
      end
      @report.findings_of("inode #{inode.ino} records", findings)
    rescue Error => e
      @report.findings_of("inode #{inode.ino} records", findings + Findings.of([e.message]))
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
      before = problems
      section("group #{cgx}")
      counts = begin
        inspect_group(sb:, geo:, cgx:)
      rescue Error => e
        problem("group #{cgx}: #{e.message}")
        nil
      end
      say("verdict #{problems == before ? 'ok' : "problems=#{problems - before}"}") if @report.checks_only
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
      derived = derived_recount(geo, cgx) || recount
      ndir = @census&.inodes_complete? ? @census.ndir[cgx] : stored.cg_cs[0]
      check_header(stored:, derived: derived_header(sb:, geo:, cgx:, stored:, recount: derived, ndir:), context:)
      check_maps(geo:, cgx:, raw:, recount:, context:)
      compare_maps(stored: recount, derived:, context:) unless derived.equal?(recount)
      check_clusters(geo:, raw:, recount: derived, context:)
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
    # come from the stored header. `recount` counts the maps the census
    # derives and `ndir` is the census's directory count; when a snapshot or
    # an unread group leaves the census incomplete, they come from the
    # stored maps and header instead, and only the rest is checked.
    def derived_header(sb:, geo:, cgx:, stored:, recount:, ndir:)
      ndblk = geo.ndblk(cgx)
      layout = geo.cg_layout
      nifree = geo.ipg - recount.inode_map.count("1")
      common = {
        cg_magic: CG_MAGIC, cg_cgx: cgx, cg_ndblk: ndblk,
        cg_cs: [ndir, recount.nbfree, nifree, recount.nffree], cg_frsum: recount.frsum,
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
      # Both are 16-bit fields; pass 5 compares the truncated values.
      { cg_old_ncyl: [ncyl].pack("s<").unpack1("s<"), cg_old_niblk: [geo.ipg].pack("s<").unpack1("s<") }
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
      return unless cgx.zero? && recount.inode_map[0, 2] != "11"

      problem("#{context}: inodes 0 and 1 are not marked used")
    end

    # The group's counts over the maps the census derives (a fragment is
    # in use only because a claim covers it, an inode only when allocated),
    # or nil when the census is incomplete.
    def derived_recount(geo, cgx)
      return unless @census&.claims_complete?

      layout = geo.cg_layout
      UfsInspect.recount_maps(free: @census.free_bits(cgx).ljust(8 * layout.fragmap_bytes, "0"),
                              inodes: @census.inode_bits(cgx).ljust(8 * layout.inomap_bytes, "0"),
                              geo:, ndblk: geo.ndblk(cgx))
    end

    # The stored maps against the derived ones, cut to the group.
    def compare_maps(stored:, derived:, context:)
      { "fragments marked free but claimed" => [stored.frag_map, derived.frag_map],
        "fragments marked used but unclaimed" => [derived.frag_map, stored.frag_map],
        "inodes marked used but unallocated" => [stored.inode_map, derived.inode_map],
        "inodes marked free but allocated" => [derived.inode_map, stored.inode_map] }.each do |label, (a, b)|
        bits = UfsInspect.set_only_in(a, b)
        problem("#{context}: #{label}: #{Fmt.ranges(bits)}") if bits.include?("1")
      end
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
      UfsInspect.copy_failures(copy).each { problem("#{context}: #{_1}") }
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
    options = { offset: 0, group: nil, checks_only: false, list: false, tree: false, inode: nil }
    banner = "usage: ufsinspect.rb [--offset BYTES] [--group N] [--summary] [--inodes] [--tree] [--inode N] IMAGE"
    parser = OptionParser.new(banner) do |opts|
      opts.on("--offset BYTES", OptionParser::DecimalInteger) { options[:offset] = _1 }
      opts.on("--group N", OptionParser::DecimalInteger) { options[:group] = _1 }
      opts.on("--summary") { options[:checks_only] = true }
      opts.on("--inodes") { options[:list] = true }
      opts.on("--tree") { options[:tree] = true }
      opts.on("--inode N", OptionParser::DecimalInteger) { options[:inode] = _1 }
    end
    paths = parser.parse(argv)
    raise Error, parser.banner unless paths.size == 1
    raise Error, "--group must not be negative" if options[:group]&.negative?
    raise Error, "--inode must not be negative" if options[:inode]&.negative?

    File.open(paths.first, "rb") do |io|
      # The volume's length is the file's size, which a device does not report.
      raise Error, "#{paths.first} is not a regular file" unless io.stat.file?

      inspector = Inspector.new(volume: Volume.new(io, base: options[:offset]), out: $stdout,
                                only_group: options[:group], checks_only: options[:checks_only],
                                list: options[:list], tree: options[:tree], inode: options[:inode])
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
