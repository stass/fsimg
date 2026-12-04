# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "bindata"

module FsimgSpec
  module Ufs
    # Offset tables describe bytes, including invalid encodings. Padding
    # preserves the fields outside the reader model without interpreting them.
    module Layout
      MAGIC = { 1 => 0x00011954, 2 => 0x19540119 }.freeze
      SB = {
        sblkno: [8, :int32], cblkno: [12, :int32], iblkno: [16, :int32], dblkno: [20, :int32],
        old_cgoffset: [24, :int32], old_cgmask: [28, :int32], old_time: [32, :int32],
        old_size: [36, :int32], old_dsize: [40, :int32], ncg: [44, :uint32],
        bsize: [48, :int32], fsize: [52, :int32], frag: [56, :int32], minfree: [60, :int32],
        old_rps: [68, :int32], bmask: [72, :int32], fmask: [76, :int32],
        bshift: [80, :int32], fshift: [84, :int32], maxcontig: [88, :int32], maxbpg: [92, :int32],
        fragshift: [96, :int32], fsbtodb: [100, :int32], sbsize: [104, :int32],
        nindir: [116, :int32], inopb: [120, :uint32], old_nspf: [124, :int32],
        old_npsect: [132, :int32], old_interleave: [136, :int32], old_csaddr: [152, :int32],
        cssize: [156, :int32], cgsize: [160, :int32], old_nsect: [168, :int32],
        old_spc: [172, :int32], old_ncyl: [176, :int32], old_cpg: [180, :int32],
        ipg: [184, :uint32], fpg: [188, :int32], old_totals: [192, :string, 16],
        clean: [209, :uint8], old_flags: [211, :uint8], volume_name: [680, :string, 32],
        maxbsize: [860, :int32], log_version: [864, :uint8], log_location: [865, :uint8],
        quota_magic: [904, :uint32], sblockactualloc: [992, :int64], sblockloc: [1000, :int64],
        totals: [1008, :string, 64], time: [1072, :int64], size_fragments: [1080, :int64],
        dsize: [1088, :int64], csaddr: [1096, :int64], snapinum: [1116, :string, 80], avgfilesize: [1196, :uint32],
        avgfpdir: [1200, :uint32], ckhash: [1304, :uint32], metackhash: [1308, :uint32],
        flags: [1312, :uint32], contigsumsize: [1316, :int32], maxsymlinklen: [1320, :int32],
        old_inodefmt: [1324, :int32], maxfilesize: [1328, :uint64], qbmask: [1336, :uint64],
        qfmask: [1344, :uint64], old_postblformat: [1356, :int32], old_nrpos: [1360, :int32],
        magic: [1372, :uint32]
      }.freeze
      CG = {
        magic: [4, :uint32], old_time: [8, :uint32], cgx: [12, :uint32],
        old_ncyl: [16, :uint16], old_niblk: [18, :uint16], ndblk: [20, :uint32],
        counts: [24, :string, 16], frsum: [52, :string, 32], old_btotoff: [84, :uint32],
        old_boff: [88, :uint32], iusedoff: [92, :uint32], freeoff: [96, :uint32],
        nextfreeoff: [100, :uint32], clustersumoff: [104, :uint32], clusteroff: [108, :uint32],
        nclusterblks: [112, :uint32], niblk: [116, :uint32], initediblk: [120, :uint32],
        ckhash: [132, :uint32], time: [136, :int64]
      }.freeze
      DI1 = {
        mode: [0, :uint16], nlink: [2, :uint16], depth: [4, :uint32], size_bytes: [8, :uint64],
        atime: [16, :uint32], atimensec: [20, :int32], mtime: [24, :uint32], mtimensec: [28, :int32],
        ctime: [32, :uint32], ctimensec: [36, :int32], pointers: [40, :string, 60],
        flags: [100, :uint32], blocks: [104, :uint32], generation: [108, :uint32],
        owner: [112, :uint32], group: [116, :uint32], modrev: [120, :uint64]
      }.freeze
      DI2 = {
        mode: [0, :uint16], nlink: [2, :uint16], owner: [4, :uint32], group: [8, :uint32],
        blksize: [12, :uint32], size_bytes: [16, :uint64], blocks: [24, :uint64],
        atime: [32, :int64], mtime: [40, :int64], ctime: [48, :int64], birthtime: [56, :int64],
        mtimensec: [64, :int32], atimensec: [68, :int32], ctimensec: [72, :int32], birthnsec: [76, :int32],
        generation: [80, :uint32], kernflags: [84, :uint32], flags: [88, :uint32],
        extsize: [92, :uint32], extpointers: [96, :string, 16], pointers: [112, :string, 120],
        modrev: [232, :uint64], depth: [240, :uint32], ckhash: [244, :uint32]
      }.freeze

      # Generate BinData members (including named padding) from disk field
      # tables. These are ordinary discoverable BinData accessors.
      def self.record(table, length)
        Class.new(BinData::Record) do
          endian :little
          cursor = 0
          table.each do |name, (offset, type, count)|
            string "padding_#{cursor}", length: offset - cursor if offset > cursor
            if type == :string
              string name, length: count
            else
              public_send(type, name)
            end
            cursor = offset + (count || type.to_s.delete_prefix("uint").delete_prefix("int").to_i / 8)
          end
          string "padding_#{cursor}", length: length - cursor if cursor < length
        end
      end

      Superblock = record(SB, 1376)
      CylinderGroup = record(CG, 168)
      Dinode1 = record(DI1, 128)
      Dinode2 = record(DI2, 256)
      class DirectoryRecord < BinData::Record
        endian :little
        uint32 :ino
        uint16 :reclen
        uint8 :file_type
        uint8 :namlen
      end
      RECORDS = [Superblock, CylinderGroup, Dinode1, Dinode2, DirectoryRecord].freeze
      # Immutable decoded values expose each generated record member.
      VALUES = RECORDS.to_h { [_1, Data.define(*_1.fields.field_names)] }.freeze
      def self.decode(record, bytes) = VALUES.fetch(record).new(**record.read(bytes).snapshot)
    end

    module Crc32c
      TABLE = Array.new(256) do |byte|
        8.times.reduce(byte) { |crc, _| crc.odd? ? (crc >> 1) ^ 0x82F63B78 : crc >> 1 }
      end.freeze
      def self.stored(bytes) = bytes.each_byte.reduce(0xFFFFFFFF) { |crc, byte| (crc >> 8) ^ TABLE[(crc ^ byte) & 255] }
      def self.zeroed(bytes, offset) = stored(bytes.dup.tap { _1[offset, 4] = "\0".b * 4 })
    end
  end
end
