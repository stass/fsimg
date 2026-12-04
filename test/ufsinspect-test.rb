# frozen_string_literal: true

# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "fileutils"
require "minitest/autorun"
require "open3"
require "rbconfig"
require "stringio"
require "tmpdir"
require_relative "../tools/ufs/ufsinspect"

class UfsInspectTest < Minitest::Test
  include UfsInspect

  # The oracle's volume protocol, backed entirely by synthetic bytes.
  MemoryVolume = Data.define(:bytes) do
    def fits?(offset, length) = offset >= 0 && offset + length <= bytes.bytesize
    def read(offset, length) = bytes.byteslice(offset, length)
  end

  # Count actual byte reads, including inode and attribute reads.
  class CountingVolume
    attr_reader :reads

    def initialize(bytes)
      @volume = MemoryVolume.new(bytes:)
      @reads = Hash.new(0)
    end

    def fits?(offset, length) = @volume.fits?(offset, length)

    def read(offset, length)
      @reads[[offset, length]] += 1
      @volume.read(offset, length)
    end
  end

  def test_crc32c_returns_the_uncomplemented_check_register
    assert_equal 0x1CF96D7C, crc32c(0xFFFFFFFF, "123456789".b)
  end

  def test_ckhash_treats_the_stored_hash_word_as_zero_without_changing_input
    raw = "prefix".b + [0xDEADBEEF].pack("L<") + "suffix".b
    original = raw.dup
    expected = crc32c(0xFFFFFFFF, "prefix\0\0\0\0suffix".b)

    assert_equal expected, ckhash(raw, at: 6)
    assert_equal original, raw
  end

  def test_field_tables_tile_the_superblock_group_and_both_dinodes
    [[SB_FIELDS, 1376], [CG_FIELDS, 168], [DI1_FIELDS, 128], [DI2_FIELDS, 256]].each do |fields, size|
      assert_equal (0...size).to_a, fields.flat_map { (_1.offset...(_1.offset + _1.size)).to_a }
    end
  end

  def test_zero_filled_records_decode_to_zero_magic_and_sizes
    assert_equal 0, Superblock.decode("\0".b * SBLOCK_BYTES).fs_magic
    assert_equal 0, GroupHeader.decode("\0".b * CG_HEADER_BYTES).cg_magic
    assert_equal 0, Dinode1.decode("\0".b * 128).di_size
    assert_equal 0, Dinode2.decode("\0".b * 256).di_size
  end

  def test_ufs2_at_65536_stands
    candidate = probe(magic: UFS2_MAGIC, location: 65_536)

    assert candidate.stands
    assert_equal "ufs2", candidate.identity.name
    assert_equal :read, candidate.identity.outcome
  end

  def test_ufs1_at_8192_stands
    candidate = probe(magic: UFS1_MAGIC, location: 8192)

    assert candidate.stands
    assert_equal "ufs1", candidate.identity.name
  end

  def test_byte_swapped_magic_is_named_big_endian
    [[0x19015419, 65_536, "ufs2-big-endian"], [0x54190100, 8192, "ufs1-big-endian"]].each do |magic, location, name|
      candidate = probe(magic:, location:, endian: :big)

      assert candidate.stands, name
      assert_equal name, candidate.identity.name
      assert_equal :unsupported, candidate.identity.outcome
    end
  end

  def test_unfinished_newfs_is_recognized_as_corrupt
    candidate = probe(magic: 0x19960408, location: 65_536)

    assert candidate.stands
    assert_equal "unfinished-newfs", candidate.identity.name
    assert_equal :corrupt, candidate.identity.outcome
  end

  def test_netbsd_extattr_magic_is_recognized_as_unsupported
    candidate = probe(magic: 0x19012038, location: 65_536)

    assert candidate.stands
    assert_equal "netbsd-ufs2-extattr", candidate.identity.name
    assert_equal :unsupported, candidate.identity.outcome
  end

  def test_candidate_claiming_another_location_does_not_stand
    candidate = probe(magic: UFS2_MAGIC, location: 65_536, claim: 8192)

    refute candidate.stands
    assert_equal "claims 8192", candidate.reason
    assert_nil Probe.decide([candidate])
  end

  def test_holes_cover_direct_single_double_and_triple_boundaries
    geo = geometry
    single = 12
    double = single + geo.nindir
    triple = double + geo.nindir**2
    capacity = triple + geo.nindir**3
    # Explicit boundaries are independent of BlockMap's recursive traversal.
    [11, single, double - 1, double, triple - 1, triple, capacity - 1].each do |last|
      events = block_map(size: (last + 1) * geo.bsize).each.to_a
      holes = events.select { _1.first == :hole }
      expected_starts = (0...12).to_a + [single, double, triple]

      assert_equal expected_starts.select { _1 <= last }, holes.map { _1[1] }, "last block #{last}"
      assert_equal last + 1, holes.sum { _1[2] }, "last block #{last}"
      refute events.any? { _1.first == :problem }
    end
  end

  def test_last_direct_block_uses_only_the_fragments_its_tail_needs
    pointers = Array.new(15, 0)
    pointers[11] = 256
    events = block_map(size: 11 * geometry.bsize + 513, pointers:).each.to_a

    assert_includes events, [:data, 11, 256, 2]
  end

  def test_last_indirect_data_block_uses_a_whole_block_for_a_one_byte_tail
    pointers = Array.new(15, 0)
    pointers[12] = 256
    volume = indirect_volume(address: 256, entries: [264])
    events = block_map(size: 12 * geometry.bsize + 1, pointers:, volume:).each.to_a

    assert_includes events, [:indirect, 1, 256, 8]
    assert_includes events, [:data, 12, 264, 8]
    refute events.any? { _1.first == :problem }
  end

  def test_nonzero_direct_and_indirect_roots_beyond_eof_are_problems
    pointers = Array.new(15, 0)
    pointers[1] = 256
    pointers[12] = 264
    events = block_map(size: geometry.bsize, pointers:).each.to_a

    assert_equal [[:hole, 0, 1],
                  [:problem, "direct pointer 1 is 256, beyond the size"],
                  [:problem, "indirect pointer 1 is 264, beyond the size"]], events
  end

  def test_double_and_triple_indirection_reach_their_first_data_block
    geo = geometry
    { 2 => 12 + geo.nindir, 3 => 12 + geo.nindir + geo.nindir**2 }.each do |level, first|
      pointers = Array.new(15, 0)
      pointers[11 + level] = 256
      bytes = "\0".b * (288 * geo.fsize)
      level.times do |index|
        bytes[(256 + index * 8) * geo.fsize, 8] = [264 + index * 8].pack("q<")
      end
      volume = MemoryVolume.new(bytes:)
      events = block_map(size: (first + 1) * geo.bsize, pointers:, volume:).each.to_a

      assert_includes events, [:data, first, 256 + level * 8, 8]
      assert_equal level.downto(1).to_a, events.select { _1.first == :indirect }.map { _1[1] }
      refute events.any? { _1.first == :problem }, "level #{level}"
    end
  end

  def test_nonzero_indirect_entries_beyond_eof_are_problems
    pointers = Array.new(15, 0)
    pointers[12] = 256
    volume = indirect_volume(address: 256, entries: [264, 272])
    events = block_map(size: 13 * geometry.bsize, pointers:, volume:).each.to_a

    assert_includes events, [:problem, "indirect block 256 (level 1) holds 1 pointers beyond the size"]
  end

  def test_zero_pointers_beyond_eof_are_accepted
    assert_empty block_map(size: 0).each.to_a
  end

  def test_good_directory_chunk_is_accepted
    records, broken = parse_chunk(directory_chunk, base: 512)

    assert_nil broken
    assert_equal [[512, 2, "file"]], records.map { [_1.offset, _1.ino, _1.name] }
    assert_empty record_failures(records.fetch(0))
  end

  def test_bad_record_lengths_are_rejected
    [0, 8, 13, 516].each do |reclen|
      records, broken = parse_chunk(directory_chunk(reclen:), base: 0)

      assert_empty records, "reclen #{reclen}"
      assert_match(/length #{reclen}/, broken)
    end
  end

  def test_directory_name_requires_a_nul_terminator
    records, broken = parse_chunk(directory_chunk(terminator: "x"), base: 0)

    assert_nil broken
    assert_includes record_failures(records.fetch(0)), "the name is not followed by a NUL byte"
  end

  def test_directory_name_cannot_contain_a_slash
    records, broken = parse_chunk(directory_chunk(name: "a/b"), base: 0)

    assert_nil broken
    assert_includes record_failures(records.fetch(0)), "the name holds NUL or /"
  end

  def test_empty_directory_chunk_is_accepted
    assert_equal [[], nil], parse_chunk(directory_chunk(ino: 0, name: ""), base: 0)
  end

  def test_findings_keep_the_first_limit_texts_and_count_every_remainder
    texts = Array.new(1000) { "problem #{_1}" }
    findings = texts.each_slice(13).reduce(Findings::NONE) { |all, batch| all + Findings.of(batch) }

    assert_equal texts.first(PROBLEMS_PER_OBJECT), findings.texts
    assert_equal 1000 - PROBLEMS_PER_OBJECT, findings.more
    refute findings.empty?
    assert Findings::NONE.empty?
  end

  def test_many_parents_read_a_directory_with_the_wrong_dotdot_only_once
    parents = (3..10).to_a
    shared = 11
    directories = { 2 => directory_records([[2, "."], [2, ".."], *parents.map { [_1, "p#{_1}"] }]),
                    shared => directory_records([[shared, "."], [2, ".."]]) }
    parents.each do |ino|
      directories[ino] = directory_records([[ino, "."], [2, ".."], [shared, "d"]])
    end
    volume, census = directory_volume(directories)
    out = StringIO.new

    Namespace.new(volume:, geo: geometry, census:, report: reporter(out)).walk

    assert_equal 1, volume.reads.fetch([geometry.bytes(256 + shared * 8), 512])
    assert_equal parents.size - 1, out.string.lines.grep(/is entered a second time/).size
    assert_includes out.string, "the second record is not .. naming"
  end

  def test_directory_problems_precede_incomplete_when_the_record_budget_runs_out
    # The third record is decoded before the bad framing in the same chunk;
    # charging it exhausts the budget without discarding the framing problem.
    chunk = directory_records([[2, "."], [2, ".."], [3, "child"], [4, "broken"]])
    chunk[40 + 4, 2] = [3].pack("S<")
    volume, census = directory_volume({ 2 => chunk })
    out = StringIO.new
    namespace = Namespace.new(volume:, geo: geometry, census:, report: reporter(out))
    namespace.instance_variable_set(:@records_left, 2)

    namespace.walk

    lines = out.string.lines
    problem = lines.index { _1.start_with?("problem:") && _1.include?("length 3") }
    incomplete = lines.index { _1.start_with?("incomplete:") }
    refute_nil problem, out.string
    refute_nil incomplete, out.string
    assert_operator problem, :<, incomplete
  end

  def test_tree_reads_a_hard_linked_inodes_attributes_once
    volume, census, entries = attributed_tree
    tree = Tree.new(volume:, geo: geometry, census:, report: reporter(StringIO.new))

    lines = tree_lines(tree, entries).drop(1)

    assert_equal 1, volume.reads.fetch([geometry.bytes(256), 512])
    expected = "\"user.x\"=#{Digest::SHA256.hexdigest('value')}"
    assert_equal [expected, expected], lines.map { _1.split("\t")[10] }
    assert_equal ["link0", "link0"], lines.map { _1.split("\t")[9] }
  end

  def test_tree_charges_the_attribute_column_for_every_hard_link_name
    volume, census, entries = attributed_tree
    out = StringIO.new
    tree = Tree.new(volume:, geo: geometry, census:, report: reporter(out))
    # Exactly one column fits; the second name must be charged too.
    column_bytes = "\"user.x\"=#{Digest::SHA256.hexdigest('value')}".bytesize
    tree.instance_variable_set(:@left, { hash: 0, columns: column_bytes })

    lines = tree_lines(tree, entries).drop(1)

    refute_includes lines.first, "unlisted"
    assert_includes lines.last.split("\t")[10], "unlisted"
    assert_equal 1, out.string.lines.grep(/incomplete: tree: the column budget/).size
    assert_equal 1, volume.reads.fetch([geometry.bytes(256), 512])
  end

  def test_tree_yields_the_first_line_before_reading_the_next_inode
    volume, census, entries = attributed_tree
    tree = Tree.new(volume:, geo: geometry, census:, report: reporter(StringIO.new))
    assert tree.respond_to?(:each_line), "tree must provide streaming each_line"

    tree.each_line(entries) do |line|
      assert_includes line, '"/"'
      # census_for read inode 3 once during setup.
      assert_equal 1, volume.reads[[geometry.inode_byte(3), geometry.inode_bytes]]
      break
    end
  end

  private

  def reporter(out) = Reporter.new(out:, checks_only: true)

  def inode_bytes(values)
    raw = "\0".b * 256
    values.each do |name, value|
      field = DI2_FIELDS.find { _1.name == name }
      raw[field.offset, field.size] = Array(value).pack(TYPES.fetch(field.type).first + "*")
    end
    raw
  end

  def census_for(volume, inos)
    census = Census.new(geometry)
    readable = Bits.new(geometry.inodes)
    inos.each do |ino|
      census.add(UfsInspect.read_inode(volume, geometry, ino))
      readable.set(ino)
    end
    census.settle(readable)
    census
  end

  # One chunk, with the final record filling its remainder.
  def directory_records(records)
    records.each_with_index.map do |(ino, name), index|
      offset = records.take(index).sum { roundup(9 + _1.last.bytesize, 4) }
      length = index == records.size - 1 ? 512 - offset : roundup(9 + name.bytesize, 4)
      ([ino, length, 4, name.bytesize].pack("L<S<CC") + name.b + "\0".b).ljust(length, "\0")
    end.join.b
  end

  def directory_volume(directories)
    bytes = "\0".b * geometry.bytes(512)
    directories.each do |ino, data|
      address = 256 + ino * 8
      raw = inode_bytes(di_mode: IFDIR | 0o755, di_nlink: 2, di_size: data.bytesize,
                        di_db: [address] + [0] * 11)
      bytes[geometry.inode_byte(ino), 256] = raw
      bytes[geometry.bytes(address), data.bytesize] = data
    end
    volume = CountingVolume.new(bytes)
    [volume, census_for(volume, directories.keys)]
  end

  def attributed_tree
    bytes = "\0".b * geometry.bytes(264)
    bytes[geometry.inode_byte(2), 256] = inode_bytes(di_mode: IFDIR | 0o755, di_nlink: 2)
    bytes[geometry.inode_byte(3), 256] = inode_bytes(di_mode: IFREG | 0o644, di_nlink: 2,
                                                    di_extsize: 16, di_extb: [256, 0])
    bytes[geometry.bytes(256), 16] = [16, 1, 3, 1].pack("L<CCC") + "xvalue\0\0\0".b
    volume = CountingVolume.new(bytes)
    entries = [Namespace::Entry.new(parent: nil, name: "".b, ino: 2)] +
              %w[a b].map { Namespace::Entry.new(parent: 0, name: _1.b, ino: 3) }
    [volume, census_for(volume, [3]), entries]
  end

  # Exercise the same rendering assertions against the pre-streaming API too.
  def tree_lines(tree, entries)
    return tree.lines(entries) unless tree.respond_to?(:each_line)

    lines = []
    tree.each_line(entries) { lines << _1 }
    lines
  end

  def superblock_bytes(values, endian: :little)
    raw = "\0".b * SBLOCK_BYTES
    values.each do |name, value|
      field = SB_FIELD.fetch(name)
      directive = TYPES.fetch(field.type).first
      directive = directive.tr("<", ">") if endian == :big
      raw[field.offset, field.size] = [value].pack(directive)
    end
    raw
  end

  def probe(magic:, location:, claim: location, endian: :little)
    # Magic is supplied as the little-endian probe word, even for swapped identities.
    raw = superblock_bytes({ fs_old_flags: FS_FLAGS_UPDATED, fs_sblockloc: claim }, endian:)
    field = SB_FIELD.fetch(:fs_magic)
    raw[field.offset, field.size] = [magic].pack("L<")
    bytes = "\0".b * (location + SBLOCK_BYTES)
    bytes[location, SBLOCK_BYTES] = raw
    Probe.candidates(MemoryVolume.new(bytes:)).find { _1.location == location }
  end

  def geometry
    raw = superblock_bytes({ fs_magic: UFS2_MAGIC, fs_bsize: 4096, fs_fsize: 512,
                            fs_frag: 8, fs_fpg: 8192, fs_ipg: 32, fs_ncg: 1,
                            fs_size: 8192, fs_dblkno: 128, fs_maxfilesize: (1 << 63) - 1 })
    Geometry.from(Superblock.decode(raw))
  end

  def block_map(size:, pointers: Array.new(15, 0), volume: nil)
    BlockMap.new(volume:, geo: geometry, size:, pointers:)
  end

  def indirect_volume(address:, entries:)
    bytes = "\0".b * ((address * geometry.fsize) + geometry.bsize)
    bytes[address * geometry.fsize, geometry.bsize] = entries.pack("q<*").ljust(geometry.bsize, "\0")
    MemoryVolume.new(bytes:)
  end

  def directory_chunk(ino: 2, reclen: 512, name: "file", terminator: "\0")
    ([ino, reclen, 8, name.bytesize].pack("L<S<CC") + name.b + terminator.b).ljust(512, "\0")
  end
end

class UfsInspectInodePolicyTest < Minitest::Test
  include UfsInspect

  def test_inode_refuses_an_oversized_symlink_as_the_scan_does
    with_mutated_inode(name: "s-1023", field: :di_size, value: 1025) do |image, ino|
      assert_inode_policy(image:, ino:,
                          line: "unsupported: inode #{ino}: symbolic link target of 1025 bytes")
    end
  end

  def test_inode_reports_unread_snapshot_claims_as_the_scan_does
    with_mutated_inode(name: "empty", field: :di_flags, value: SF_SNAPSHOT) do |image, ino|
      assert_inode_policy(image:, ino:,
                          line: "incomplete: inode #{ino} is a snapshot; its claims are not read")
    end
  end

  private

  def assert_inode_policy(image:, ino:, line:)
    tool = File.expand_path("../tools/ufs/ufsinspect.rb", __dir__)
    scan, scan_err, scan_status = Open3.capture3(RbConfig.ruby, tool, "--summary", image)
    dump, dump_err, dump_status = Open3.capture3(RbConfig.ruby, tool, "--inode", ino.to_s, image)

    assert_equal 2, scan_status.exitstatus, "#{scan_err}\n#{scan}"
    assert_includes scan.lines.map(&:chomp), line
    diagnostics = dump.lines.grep(/^(problem|unsupported|incomplete):/).join
    assert_equal 2, dump_status.exitstatus, "#{dump_err}\n#{diagnostics}"
    assert_includes dump.lines.map(&:chomp), line
  end

  def with_mutated_inode(name:, field:, value:)
    root = ENV["FSIMG_UFS_FIXTURES"]
    skip "set FSIMG_UFS_FIXTURES to the captured UFS fixture directory" unless root

    Dir.mktmpdir("ufsinspect-policy-") do |dir|
      image = File.join(dir, "image.ufs")
      FileUtils.cp(File.join(root, "ufs2-kinds", "image.ufs"), image)
      ino = File.open(image, "r+b") do |io|
        volume = Volume.new(io, base: 0)
        location = Probe.decide(Probe.candidates(volume)).location
        sb = Superblock.decode(volume.read(location, SBLOCK_BYTES)).compat(location)
        geo = Geometry.from(sb)
        assert geo.ufs2
        records = []
        each_content(volume, geo, read_inode(volume, geo, ROOT_INO)) do |piece|
          piece.bytes.each_slice(DIRBLKSIZ) do |chunk|
            decoded, broken = parse_chunk(chunk.pack("C*"), base: 0)
            assert_nil broken
            records.concat(decoded)
          end
        end
        record = records.find { _1.name == name }
        refute_nil record, "root directory must name #{name}"
        inode = read_inode(volume, geo, record.ino)
        raw = inode.raw.dup
        layout = DI2_FIELDS.find { _1.name == field }
        raw[layout.offset, layout.size] = [value].pack(TYPES.fetch(layout.type).first)
        # Keep the mutation about policy even on fixtures with inode hashes.
        if sb.keeps_hash?(CK_INODE)
          raw[DI_CKHASH_OFFSET, 4] = [ckhash(raw, at: DI_CKHASH_OFFSET)].pack("L<")
        end
        io.pwrite(raw, geo.inode_byte(record.ino))
        record.ino
      end
      yield image, ino
    end
  end
end

class UfsInspectFixtureTest < Minitest::Test
  root = ENV["FSIMG_UFS_FIXTURES"]
  if root
    root = File.expand_path(root)
    manifests = Dir.glob(File.join(root, "**", "manifest.txt")).sort
    define_method(:test_fixture_directory_contains_manifests) { refute_empty manifests }
    manifests.each_with_index do |manifest, index|
      name = manifest.delete_prefix("#{root}/").gsub(/[^a-zA-Z0-9]+/, "_")
      define_method("test_fixture_#{index}_#{name}_matches_fsck_and_the_kernel_manifest") do
        dir = File.dirname(manifest)
        image = File.join(dir, "image.ufs")
        assert File.file?(image), image
        fsck = File.read(File.join(dir, "fsck.txt"))
        out, err, status = Open3.capture3(RbConfig.ruby, File.expand_path("../tools/ufs/ufsinspect.rb", __dir__),
                                        "--summary", "--tree", image)

        # Assert inspector success only when fsck.txt records exit 0: other
        # fixtures may contain deliberate corruption or unsupported features.
        assert_equal 0, status.exitstatus, "#{dir}: #{err}\n#{out}" if fsck.match?(/^exit status 0$/)
        expected = File.readlines(manifest, chomp: true).map { _1.split("\t") }
        actual = out.lines.grep(/^"/).map { _1.chomp.split("\t").first(12) }
        # FreeBSD may refuse attribute listing even though the inspector can read it.
        # Only the documented unknown-namespace versus absent case is ignored.
        normalised_expected = expected.zip(actual).map do |wanted, found|
          case [wanted, found]
          in [[*fields, "user.?,system.?", content], [*, "-", _]]
            [*fields, "-", content]
          else
            wanted
          end
        end
        assert_equal normalised_expected, actual, dir
      end
    end
  else
    def test_optional_kernel_fixtures
      skip "set FSIMG_UFS_FIXTURES to the captured UFS fixture directory"
    end
  end
end
