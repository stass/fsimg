# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "fsimg_spec/ufs"

class UfsLayoutTest < Minitest::Test
  L = FsimgSpec::Ufs::Layout

  # Independent transcription of the design's structure tables, rather
  # than offsets taken from the layout being tested or the C reader.
  OFFSETS = {
    L::Superblock => { sblkno: 8, ncg: 44, bsize: 48, sbsize: 104, nindir: 116,
      ipg: 184, old_flags: 211, volume_name: 680, sblockactualloc: 992, sblockloc: 1000,
      totals: 1008, size_fragments: 1080, ckhash: 1304, metackhash: 1308, flags: 1312,
      maxsymlinklen: 1320, old_inodefmt: 1324, maxfilesize: 1328, magic: 1372 },
    L::CylinderGroup => { magic: 4, cgx: 12, ndblk: 20, counts: 24, frsum: 52, iusedoff: 92,
      freeoff: 96, nextfreeoff: 100, niblk: 116, initediblk: 120, ckhash: 132, time: 136 },
    L::Dinode1 => { mode: 0, nlink: 2, size_bytes: 8, atime: 16, mtimensec: 28, ctimensec: 36,
      pointers: 40, flags: 100, blocks: 104, owner: 112, group: 116, modrev: 120 },
    L::Dinode2 => { mode: 0, nlink: 2, owner: 4, group: 8, size_bytes: 16, blocks: 24,
      atime: 32, birthtime: 56, mtimensec: 64, birthnsec: 76, extsize: 92, extpointers: 96,
      pointers: 112, depth: 240, ckhash: 244 },
    L::DirectoryRecord => { ino: 0, reclen: 4, file_type: 6, namlen: 7 }
  }.freeze

  def test_fields_have_the_offsets_and_sizes_in_the_design
    OFFSETS.each do |record, fields|
      sample = record.new
      fields.each { |name, offset| assert_equal offset, sample.public_send(name).rel_offset, "#{record}.#{name}" }
    end
    assert_equal [1376, 168, 128, 256, 8], L::RECORDS.map { _1.new.num_bytes }
  end

  def test_generated_decoded_members_are_discoverable_and_callable
    decoded = L.decode(L::Superblock, L::Superblock.new(bsize: 4096).to_binary_s)
    assert_respond_to decoded, :bsize
    assert_includes decoded.methods, :bsize
    assert_equal 4096, decoded.bsize
    assert_equal 4096, decoded.deconstruct_keys([:bsize]).fetch(:bsize)
  end

  def test_crc32c_stores_the_register_without_a_final_complement
    assert_equal 0x1CF96D7C, FsimgSpec::Ufs::Crc32c.stored("123456789".b)
  end

  def test_signed_pointer_words_do_not_change_inline_bytes_or_unsigned_device_words
    raw = L::Dinode1.new(pointers: [0x80000000].pack("V")).to_binary_s
    decoded = L.decode(L::Dinode1, raw)
    assert_equal(-0x80000000, decoded.pointers.unpack1("l<"))
    assert_equal 0x80000000, decoded.pointers.unpack1("V")
  end
end
