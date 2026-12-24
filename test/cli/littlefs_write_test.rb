# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "fileutils"
require "minitest/autorun"
require "pathname"
require "tmpdir"
require_relative "process"
require_relative "records"

class LittlefsWriteTest < Minitest::Test
  include CliProcesses
  include CliRecords

  def setup
    @executable = Pathname.new(ENV.fetch("FSIMG_CLI_EXECUTABLE", "./fsimg")).realpath
    @root = Pathname.new(Dir.mktmpdir("littlefs-write-", Dir.pwd))
    @source = @root / "source"
    FileUtils.mkdir_p(@source / "dir/empty")
    (@source / "dir/file").binwrite("payload\x00\xff".b * 5000)
    (@source / "empty").binwrite("".b)
  end

  def teardown
    assert_empty(@root.glob(".fsimg-*"))
  ensure
    FileUtils.remove_entry(@root) if @root
  end

  def test_create_list_extract_and_verify
    image = create(name: "ordinary")
    entries = completed(invoke(arguments: ["t", "--json", "-S", "off", "-f", image]))
      .select { _1.fetch("type") == "entry" }
    assert_equal(%w[/dir /dir/empty /dir/file /empty], entries.map { _1.fetch("path") }.sort)
    completed(invoke(arguments: ["x", "--json", "-S", "off", "-f", image]))
    %w[dir/file empty].each do |path|
      assert_equal((@source / path).binread, (@root / "ordinary" / path).binread)
    end
    assert_predicate(@root / "ordinary/dir/empty", :directory?)
    verifies(image)
  end

  def test_block_and_inline_settings_and_repeated_creation
    [512, 1024, 4096, 65_536, 4_194_304].each do |block|
      flags = ["-o", "cluster=#{block}", "-o", "inline=64"]
      first = create(name: "first-#{block}", flags: flags)
      second = create(name: "second-#{block}", flags: flags)
      assert_equal(first.binread, second.binread)
      verifies(first)
    end
  end

  def test_disk_versions
    image = create(name: "version-2.1", flags: ["-o", "version=2.1"])
    verifies(image)
    information = completed(invoke(arguments: ["i", "--json", "-S", "off", "-f", image]))
    volume = information.find { _1.fetch("type") == "info" }
    assert_equal("littlefs disk version 2.1", volume.fetch("profile"))
    completed(invoke(arguments: ["x", "--json", "-S", "off", "-f", image]))
    %w[dir/file empty].each do |path|
      assert_equal((@source / path).binread, (@root / "version-2.1" / path).binread)
    end
    default = create(name: "version-default")
    explicit = create(name: "version-2.0", flags: ["-o", "version=2.0"])
    assert_equal(default.binread, explicit.binread)
    refused(name: "version-invalid", flags: ["-o", "version=2.2"], exit_status: 2)
    refused(name: "version-fat", variant: "fat12", flags: ["-o", "version=2.1"])
  end

  def test_fill_bytes
    image = create(name: "fill-ff", flags: ["-o", "fill=0xff", "--free-space", "8192"])
    verifies(image)
    assert_equal("\xff".b * 8192, image.binread.byteslice(-8192, 8192))
    completed(invoke(arguments: ["x", "--json", "-S", "off", "-f", image]))
    %w[dir/file empty].each do |path|
      assert_equal((@source / path).binread, (@root / "fill-ff" / path).binread)
    end
    default = create(name: "fill-default")
    explicit = create(name: "fill-zero", flags: ["-o", "fill=0x00"])
    assert_equal(default.binread, explicit.binread)
    refused(name: "fill-invalid", flags: ["-o", "fill=0x01"], exit_status: 2)
    refused(name: "fill-fat", variant: "fat12", flags: ["-o", "fill=0xff"])
  end

  def test_gpt_requires_an_explicit_type
    image = create(name: "partitioned", variant: "littlefs/gpt",
      flags: ["-o", "gpt:type=0fc63daf-8483-4772-8e79-3d69d8477de4"])
    verifies(image)
    refused(name: "no-type", variant: "littlefs/gpt")
  end

  def test_invalid_settings_and_unrepresentable_entries_are_refused
    syntax = [["-o", "cluster=256"], ["-o", "cluster=513"], ["-o", "inline=1023"]]
    values = [["-o", "sector=512"], ["-L", "label"], ["-o", "inodes=10"], ["-s", "4097"]]
    { 2 => syntax, 1 => values }.each do |exit_status, settings|
      settings.each_with_index do |flags, index|
        refused(name: "setting-#{exit_status}-#{index}", flags:, exit_status:)
      end
    end
    verifies(create(name: "sector", flags: ["-o", "cluster=512", "-o", "sector=512"]))
    File.symlink("empty", @source / "link")
    refused(name: "symlink")
  end

  private

  def create(name:, variant: "littlefs", flags: [])
    image = @root / "#{name}.img"
    completed(invoke(arguments: ["c", "--json", "-S", "off", "-F", variant,
      *flags, "-f", image, "-C", @source, "."]))
    image
  end

  def refused(name:, variant: "littlefs", flags: [], exit_status: 1)
    image = @root / "#{name}.img"
    result = invoke(arguments: ["c", "-S", "off", "-F", variant,
      *flags, "-f", image, "-C", @source, "."], expected: exit_status)
    refute_path_exists(image)
    refute_empty(result.stderr)
  end

  def verifies(image)
    reports = completed(invoke(arguments: ["W", "--json", "-d", "-S", "off", "-f", image]))
    assert_equal(1, reports.count { _1.fetch("type") == "verify" })
  end
end
