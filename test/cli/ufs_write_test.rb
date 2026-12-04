# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "digest"
require "fileutils"
require "json"
require "minitest/autorun"
require "pathname"
require "tmpdir"
require_relative "process"
require_relative "records"

class UfsWriteTest < Minitest::Test
  include CliProcesses
  include CliRecords

  SOURCE_TIME = Time.at(1_700_000_001, 123_456_789, :nanosecond).freeze
  EPOCH = 1_600_000_000
  MODES = {"dir" => 0o750, "dir/file" => 0o640, "empty" => 0o600}.freeze
  DEFAULT_BLOCKS = {
    512 => 4096, 1024 => 8192, 2048 => 16_384, 4096 => 32_768,
    8192 => 32_768, 16_384 => 32_768, 32_768 => 32_768, 65_536 => 65_536
  }.freeze

  def setup
    @executable = Pathname.new(ENV.fetch("FSIMG_CLI_EXECUTABLE", "./fsimg")).realpath
    @root = Pathname.new(Dir.mktmpdir("ufs-write-", Dir.pwd))
    @source = @root / "source"
    @source.mkdir
    (@source / "dir").mkdir
    (@source / "dir/file").binwrite("payload\x00\xff".b * 5000)
    (@source / "empty").binwrite("".b)
    MODES.each do |path, mode|
      File.chmod(mode, @source / path)
      File.utime(SOURCE_TIME, SOURCE_TIME, @source / path)
    end
    @source_stats = MODES.keys.to_h { [_1, (@source / _1).stat] }
  end

  def teardown
    assert_empty(@root.glob(".fsimg-*"), "creation removes staging files")
  ensure
    FileUtils.remove_entry(@root) if @root
  end

  def test_create_list_extract_and_verify_preserve_contents_modes_and_times
    image = create(name: "ordinary", flags: ["-p"])
    assert_round_trip(image: image, seconds: SOURCE_TIME.to_i,
      nanoseconds: SOURCE_TIME.nsec)
    info = record(image: image, command: "i", type: "info")
    assert_equal("FSIMG", info.fetch("label"))
  end

  def test_reproducible_round_trip_uses_the_epoch_and_identical_bytes
    flags = ["-p", "-R", "-e", EPOCH.to_s]
    first = create(name: "first", flags: flags)
    second = create(name: "second", flags: flags)

    assert_round_trip(image: first, seconds: EPOCH, nanoseconds: 0, reproducible: true)
    assert_equal(Digest::SHA256.file(first).hexdigest,
      Digest::SHA256.file(second).hexdigest)
    assert_equal("FSIMG", record(image: first, command: "i", type: "info").fetch("label"))
  end

  # A host scan does not import change time, the host's own bookkeeping;
  # UFS2 stores the modification time in its place.
  def test_change_time_of_a_host_tree_is_its_modification_time
    image = create(name: "change-time", flags: ["-p"])
    entries = completed(invoke(arguments: ["t", "--json", "-S", "off", "-f", image]))
      .select { _1.fetch("type") == "entry" }

    entries.each do |entry|
      path = entry.fetch("path").delete_prefix("/")
      modified = @source_stats.fetch(path).mtime
      assert_timestamp(entry: entry, field: "changed",
        seconds: modified.to_i, nanoseconds: modified.nsec)
    end
  end

  def test_creation_without_reproducibility_generates_a_random_identifier
    identifiers = %w[first second].map do |name|
      image = create(name: name)
      details = record(image: image, command: "i", type: "info").fetch("details")
      %w[id0 id1].map { Integer(details.fetch(_1)) }
    end

    # UFS stores only UUID bytes 0..3 and 8..11; version bits are not stored.
    identifiers.each { refute_equal([0, 0], _1, "stored UUID words are nonzero") }
    refute_equal(*identifiers, "separate creations receive different identifiers")
  end

  def test_explicit_blocks_of_one_two_four_and_eight_fragments_are_stored
    [4096, 8192, 16_384, 32_768].each do |block|
      image = create(name: "block-#{block}",
        flags: ["-o", "cluster=4096", "-o", "block=#{block}"])
      info = record(image: image, command: "i", type: "info")
      assert_equal(4096, info.fetch("cluster_bytes"), "block=#{block}")
      assert_equal(block.to_s, info.fetch("details").fetch("block_bytes"))
      assert_verifies(image)
    end
  end

  def test_fragment_sizes_and_the_largest_explicit_block_are_stored
    DEFAULT_BLOCKS.each do |fragment, block|
      image = create(name: "fragment-#{fragment}", flags: ["-o", "cluster=#{fragment}"])
      info = record(image: image, command: "i", type: "info")
      assert_equal(fragment, info.fetch("cluster_bytes"), "cluster=#{fragment}")
      assert_equal(block.to_s, info.fetch("details").fetch("block_bytes"))
      assert_verifies(image)
    end
    image = create(name: "largest-block", flags: ["-o", "cluster=8192", "-o", "block=65536"])
    assert_equal("65536", record(image: image, command: "i", type: "info")
      .fetch("details").fetch("block_bytes"))
    assert_verifies(image)
  end

  def test_density_changes_inode_capacity_in_an_exact_sized_volume
    capacities = [8192, 32_768].map do |density|
      image = create(name: "density-#{density}", flags: ["-s", "8M", "-o", "density=#{density}"])
      assert_equal(8 << 20, image.size)
      info = record(image: image, command: "i", type: "info")
      details = info.fetch("details")
      assert_verifies(image)
      Integer(details.fetch("groups")) * Integer(details.fetch("group_inodes"))
    end
    assert_operator(capacities.fetch(0), :>, capacities.fetch(1),
      "more bytes per inode leaves fewer inodes in the same volume size")
  end

  def test_minimized_volume_verifies_and_reads_back
    image = create(name: "minimized", flags: ["-M", "-R", "-e", EPOCH.to_s, "-p"])
    assert_round_trip(image: image, seconds: EPOCH, nanoseconds: 0, reproducible: true)
  end

  def test_ufs1_creation_is_unsupported_even_with_a_cluster_setting
    [[], ["-o", "cluster=4096"]].each_with_index do |flags, index|
      result = refused(name: "ufs1-#{index}", variant: "ufs1", flags: flags)
      assert_includes(result.stderr, "writing this filesystem is not supported".b)
    end
  end

  def test_gpt_volume_is_created_and_verifies
    image = create(name: "gpt", variant: "ufs2/gpt", flags: ["-R"])
    info = record(image: image, command: "i", type: "info")
    assert_equal("ufs2/gpt", info.fetch("stack"))
    assert_verifies(image)
  end

  def test_mbr_cannot_hold_a_ufs_volume
    result = refused(name: "mbr", variant: "ufs2/mbr")
    assert_match(/MBR|mbr/, result.stderr)
  end

  def test_invalid_geometry_and_inode_setting_are_refused
    {
      "sixteen-fragments" => ["-o", "cluster=4096", "-o", "block=65536"],
      "block-smaller-than-fragment" => ["-o", "cluster=8192", "-o", "block=4096"],
      "density-below-fragment" => ["-o", "cluster=4096", "-o", "density=4095"],
      "inode-count" => ["-o", "inodes=128"],
      "partial-sector" => ["-s", "8388609"]
    }.each do |name, flags|
      result = refused(name: name, flags: flags)
      refute_empty(result.stderr, name)
    end
  end

  def test_labels_outside_the_newfs_set_are_refused
    ["bad.label", "bad label", "bad/label", "caf\u00e9", "a" * 32].each_with_index do |label, index|
      result = refused(name: "label-#{index}", flags: ["-L", label])
      assert_match(/label/i, result.stderr, label)
    end
  end

  def test_too_small_exact_size_names_a_size_that_really_fits
    result = refused(name: "too-small", flags: ["-s", "65536"])
    match = /it fits at (\d+) bytes/.match(result.stderr)
    refute_nil(match, "too-small size diagnostic names a fitting byte size")
    fitting = Integer(match[1])
    assert_operator(fitting, :>, 65_536)
    assert_equal(0, fitting % 512)

    image = create(name: "fitting", flags: ["-s", fitting.to_s])
    assert_equal(fitting, image.size)
    assert_verifies(image)
  end

  def test_manifest_root_metadata_leaves_the_format_owned_root_unchanged
    manifest = @root / "root.mtree"
    manifest.write(". type=dir mode=0700 uid=123 gid=456 time=#{SOURCE_TIME.to_i}\n" \
      "./empty type=file size=0 fsimg.content=zero\n")
    image = @root / "manifest.img"
    completed(invoke(arguments: ["c", "--json", "-S", "off", "-F", "ufs2",
      "-R", "-e", EPOCH.to_s, "-f", image, "@#{manifest}"]))

    # The root is outside the CLI entry model. Read inode 2 from cylinder
    # group 0 using FreeBSD's fs_iblkno (fragment address) and 256-byte
    # ufs2_dinode layout, independently of the writer's metadata policy.
    superblock = image.binread(8192, 65_536)
    fragment = superblock.unpack1("L<", offset: 52)
    inode_table = superblock.unpack1("l<", offset: 16) * fragment
    inode = image.binread(256, inode_table + 2 * 256)
    assert_equal(0o40755, inode.unpack1("S<"), "root kind and mode")
    assert_equal([0, 0], inode.unpack("@4L<2"), "root owner and group")
    assert_equal([EPOCH] * 4, inode.unpack("@32q<4"), "root timestamps use the epoch")
    assert_verifies(image)
  end

  private

  def create(name:, variant: "ufs2", flags: [])
    image = @root / "#{name}.img"
    completed(invoke(arguments: ["c", "--json", "-S", "off", "-F", variant,
      *flags, "-f", image, "-C", @source, "."]))
    image
  end

  def refused(name:, variant: "ufs2", flags: [])
    image = @root / "#{name}.img"
    result = invoke(arguments: ["c", "-S", "off", "-F", variant,
      *flags, "-f", image, "-C", @source, "."], expected: 1)
    refute_path_exists(image, "failed creation must not publish #{name}")
    result
  end

  def record(image:, command:, type:, flags: [])
    selected = completed(invoke(arguments: [command, "--json", "-S", "off",
      *flags, "-f", image])).select { _1.fetch("type") == type }
    assert_equal(1, selected.size, "one #{type} record")
    selected.fetch(0)
  end

  def assert_verifies(image)
    report = record(image: image, command: "W", type: "verify", flags: ["-d"])
    assert_equal("initialized-payload", report.fetch("validation_scope"))
  end

  def assert_round_trip(image:, seconds:, nanoseconds:, reproducible: false)
    entries = completed(invoke(arguments: ["t", "--json", "-S", "off", "-f", image]))
      .select { _1.fetch("type") == "entry" }.to_h { [_1.fetch("path"), _1] }
    assert_equal(%w[/dir /dir/file /empty], entries.keys.sort)
    MODES.each do |path, mode|
      entry = entries.fetch("/#{path}")
      assert_equal(mode, entry.fetch("mode"), path)
      %w[modified accessed].each do |field|
        assert_timestamp(entry: entry, field: field, seconds: seconds, nanoseconds: nanoseconds)
      end
      if reproducible
        %w[changed created].each do |field|
          assert_timestamp(entry: entry, field: field, seconds: EPOCH, nanoseconds: 0)
        end
      else
        # macOS and FreeBSD import birth time. Without a host birth time,
        # UFS defaults it to modification time (design-ufs.md, Metadata).
        created = if RUBY_PLATFORM.match?(/darwin|freebsd/)
          @source_stats.fetch(path).birthtime
        else
          SOURCE_TIME
        end
        assert_timestamp(entry: entry, field: "created",
          seconds: created.to_i, nanoseconds: created.nsec)
      end
    end
    assert_verifies(image)
    manifest = @root / "#{image.basename}.mtree"
    completed(invoke(arguments: ["x", "--json", "-S", "off", "-f", image,
      "--mtree=#{manifest}"]))
    restored = @root / image.basename(".img")
    assert_predicate(restored / "dir", :directory?)
    %w[dir/file empty].each do |path|
      assert_equal((@source / path).binread, (restored / path).binread, path)
      assert_equal(0o600, (restored / path).stat.mode & 0o777,
        "extracted files use private host modes")
    end
    # Extraction records image modes and times in mtree rather than
    # restoring them on the host (fsimg.1, Extraction).
    lines = manifest.read.lines(chomp: true)
    MODES.each do |path, mode|
      line = lines.find { _1.start_with?("./#{path} ") }
      refute_nil(line, "#{path} extraction manifest entry")
      assert_includes(line, format(" mode=%04o ", mode))
      assert_includes(line, format(" time=%d.%09d", seconds, nanoseconds))
    end
  end

  def assert_timestamp(entry:, field:, seconds:, nanoseconds:)
    label = "#{entry.fetch("path")} #{field}"
    timestamp = entry.fetch(field)
    assert_equal(seconds.to_s, timestamp.fetch("seconds"), label)
    assert_equal(nanoseconds, timestamp.fetch("nanoseconds"), label)
  end
end
