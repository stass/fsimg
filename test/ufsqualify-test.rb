# frozen_string_literal: true

# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "digest"
require "json"
require "minitest/autorun"
require "open3"
require "tmpdir"
require "zlib"
require_relative "../tools/ufs/qualify"

class UfsQualifyTest < Minitest::Test
  def test_valid_gpt_returns_partition_bytes
    with_gpt do |image|
      assert_equal [40 * 512, 60 * 512], UfsQualify.partition_range(image, 1)
    end
  end

  def test_self_referencing_alternate_lba_is_refused
    with_gpt(primary: { alternate: 1 }) do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 1) }
      assert_match(/names LBA 1 as the alternate/, error.message)
    end
  end

  def test_backup_before_the_end_of_the_disk_is_refused
    with_gpt(trailing_bytes: 512) do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 1) }
      assert_match(/not the last, as the backup/, error.message)
    end
  end

  def test_backup_with_different_usable_range_is_refused
    with_gpt(backup: { last: 165 }) do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 1) }
      assert_match(/headers differ/, error.message)
    end
  end

  def test_backup_with_different_disk_guid_is_refused
    with_gpt(backup: { guid: "B" * 16 }) do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 1) }
      assert_match(/headers differ/, error.message)
    end
  end

  def test_backup_difference_in_another_partition_is_refused
    with_gpt(backup: { other_partition: true }) do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 1) }
      assert_match(/headers differ/, error.message)
    end
  end

  def test_partition_outside_the_usable_range_is_refused
    with_gpt(primary: { partition_first: 33 }, backup: { partition_first: 33 }) do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 1) }
      assert_match(/outside the usable range/, error.message)
    end
  end

  def test_entry_array_overlapping_the_usable_range_is_refused
    with_gpt(primary: { table_lba: 3 }) do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 1) }
      assert_match(/entry array at LBAs/, error.message)
    end
  end

  def test_partial_sector_is_refused
    with_gpt(trailing_bytes: 1) do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 1) }
      assert_match(/not a whole number of sectors/, error.message)
    end
  end

  def test_unused_partition_is_refused
    with_gpt do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 2) }
      assert_match(/unused/, error.message)
    end
  end

  def test_entry_array_with_4097_entries_is_refused
    with_gpt(count: 4097) do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 1) }
      assert_match(/4097 entries of 128 bytes/, error.message)
    end
  end

  def test_entry_size_of_1032_bytes_is_refused
    with_gpt(entry_size: 1032) do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 1) }
      assert_match(/entries of 1032 bytes/, error.message)
    end
  end

  def test_partition_zero_is_refused
    with_gpt do |image|
      error = assert_raises(UfsQualify::Error) { UfsQualify.partition_range(image, 0) }
      assert_match(/no partition 0/, error.message)
    end
  end

  def test_listing_preserves_quoted_and_special_names_as_binary_paths
    paths = ["/d/quote\"", "/d/back\\slash", "/d/new\nline", "/d/a space", "/d/@"]
    records = paths.map { { type: "entry", path: _1, complete: true } }
    records << { type: "summary", complete: true }

    actual = UfsQualify.listed_paths(ndjson(records))

    assert_equal paths.map { ".#{_1}".b }, actual
    assert actual.all? { _1.encoding == Encoding::BINARY }
  end

  def test_listing_without_summary_is_refused
    error = assert_raises(UfsQualify::Error) do
      UfsQualify.listed_paths(ndjson([{ type: "entry", path: "/f" }]))
    end
    assert_match(/does not end in one complete summary/, error.message)
  end

  def test_listing_with_incomplete_summary_is_refused
    error = assert_raises(UfsQualify::Error) do
      UfsQualify.listed_paths(ndjson([{ type: "summary", complete: false }]))
    end
    assert_match(/does not end in one complete summary/, error.message)
  end

  def test_listing_with_incomplete_entry_before_complete_summary_is_refused
    records = [{ type: "entry", kind: "file", path: "/d/a", complete: false },
               { type: "summary", complete: true }]

    assert_raises(UfsQualify::Error) { UfsQualify.listed_paths(ndjson(records)) }
  end

  def test_listing_with_error_record_is_refused
    records = [{ type: "error", message: "read failed" }, { type: "summary", complete: true }]

    error = assert_raises(UfsQualify::Error) { UfsQualify.listed_paths(ndjson(records)) }
    assert_match(/holds an error record/, error.message)
  end

  def test_listing_with_duplicate_summaries_is_refused
    records = Array.new(2) { { type: "summary", complete: true } }

    error = assert_raises(UfsQualify::Error) { UfsQualify.listed_paths(ndjson(records)) }
    assert_match(/does not end in one complete summary/, error.message)
  end

  def test_listing_with_entry_after_summary_is_refused
    records = [{ type: "summary", complete: true }, { type: "entry", path: "/f" }]

    error = assert_raises(UfsQualify::Error) { UfsQualify.listed_paths(ndjson(records)) }
    assert_match(/does not end in one complete summary/, error.message)
  end

  def test_listing_with_malformed_json_is_refused
    error = assert_raises(UfsQualify::Error) { UfsQualify.listed_paths("{\n") }
    assert_match(/malformed fsimg listing/, error.message)
  end

  def test_listing_with_number_before_summary_is_refused
    listing = "1\n" + ndjson([{ type: "summary", complete: true }])

    error = assert_raises(UfsQualify::Error) { UfsQualify.listed_paths(listing) }

    assert_match(/not an object/, error.message)
  end

  def test_listing_with_array_before_summary_is_refused
    listing = "[]\n" + ndjson([{ type: "summary", complete: true }])

    error = assert_raises(UfsQualify::Error) { UfsQualify.listed_paths(listing) }

    assert_match(/not an object/, error.message)
  end

  def test_linux_probe_prints_complete_sorted_manifest_and_releases_temporary_files
    with_linux_probe do |fixture:, tmp:, run:, **|
      expected = %w[. ./empty ./file ./link ./sub ./sub/file].map do |path|
        manifest_row(fixture, path)
      end.join

      out, err, status = run.call

      assert status.success?, err
      assert_equal expected, out
      assert_empty Dir.children(tmp)
    end
  end

  def test_linux_probe_refuses_forged_rows_without_reading_outside_the_mount
    with_linux_probe do |fixture:, tmp:, run:, root:|
      outside = File.join(root, "outside")
      File.write(outside, "outside content must never be hashed\n")
      digest = Digest::SHA256.file(outside).hexdigest
      forged = [outside, "f", "644", Process.uid, Process.gid, 0, "0.000000000", 1, "-", "-"].join("\t")
      File.symlink("a\n#{forged}", File.join(fixture, "forged"))

      out, err, status = run.call

      refute status.success?
      assert_match(/tab or newline/, err)
      [out, err].each do |text|
        refute_includes text, digest
        refute_match(/^#{Regexp.escape(outside)}\t/, text)
      end
      assert_empty Dir.children(tmp)
    end
  end

  def test_linux_probe_refuses_invalid_utf8_link_target_in_utf8_locale
    locales, err, status = Open3.capture3("locale", "-a")
    assert status.success?, err
    available = locales.lines(chomp: true)
    locale = available.find { _1 == "en_US.UTF-8" } || available.find { /utf-?8/i.match?(_1) }
    skip "Linux VM dry probe requires a UTF-8 locale" unless locale

    with_linux_probe do |fixture:, tmp:, run:, **|
      target = "\xff\t-\n./injected\tf\t644\t0\t0\t5\t0.0\t1\t\t".b +
               "a" * 64 + "  -\n./z\td\t755\t0\t0\t0\t0\t2\t".b
      File.symlink(target, File.join(fixture, "forged"))

      out, err, status = run.call("LC_ALL" => locale)

      refute status.success?, err
      refute_match(/^\.\/injected\t/, out.b)
      assert_match(/tab or newline/, err)
      assert_empty Dir.children(tmp)
    end
  end

  def test_linux_probe_refuses_directory_names_with_tabs_and_releases_temporary_files
    with_linux_probe do |fixture:, tmp:, run:, **|
      Dir.mkdir(File.join(fixture, "tab\tdir"))

      out, err, status = run.call

      refute status.success?
      assert_empty out
      assert_includes err, "tab or newline"
      assert_empty Dir.children(tmp)
    end
  end

  def test_linux_probe_reports_unmount_failure
    with_linux_probe do |run:, **|
      _, err, status = run.call("UMOUNT_FAIL" => "1")

      refute status.success?
      assert_includes err, "cannot unmount"
    end
  end

  def test_linux_probe_mounts_read_only_with_privilege_and_execution_restrictions
    with_linux_probe do |run:, root:, **|
      _, err, status = run.call

      assert status.success?, err
      arguments = File.read(File.join(root, "mount.log")).split
      options = arguments.fetch(arguments.index("-o") + 1).split(",")
      %w[ro nosuid nodev noexec].each do |option|
        assert_includes options, option
      end
    end
  end

  def test_linux_probe_detaches_loop_and_removes_list_after_unmount_failure_with_stderr_closed
    with_linux_probe(close_stderr: true) do |run:, root:, tmp:, **|
      _, status = run.call("UMOUNT_FAIL" => "1")

      refute status.success?
      assert_includes File.readlines(File.join(root, "losetup.log"), chomp: true), "-d /dev/loop9"
      assert_empty Dir.glob(File.join(tmp, "fsimg-ufs-list.*"))
    end
  end

  def test_linux_probe_refuses_hash_failure_even_with_valid_digest_output
    with_linux_probe do |run:, **|
      _, err, status = run.call("SHA256SUM_FAIL" => "1")

      refute status.success?
      assert_includes err, "cannot hash a regular file"
    end
  end

  def test_linux_probe_refuses_listing_without_final_newline_and_prints_nothing
    find_stub = <<~'SH'
      printf '.\td\t755\t0\t0\t0\t0.0000000000\t2\t\t-'
    SH
    with_linux_probe(find_stub:) do |run:, **|
      out, _, status = run.call

      refute status.success?
      assert_empty out
    end
  end

  private

  def ndjson(records) = records.map { "#{JSON.generate(_1)}\n" }.join

  # Both copies have independently encoded headers and arrays with fresh CRCs,
  # including malformed geometry: a CRC failure must not mask the tested rule.
  def with_gpt(primary: {}, backup: {}, trailing_bytes: 0, count: 128, entry_size: 128)
    table_sectors = (count * entry_size).ceildiv(512)
    first_usable = 2 + table_sectors
    last_usable = first_usable + 132
    backup_table_lba = last_usable + 1
    last_lba = backup_table_lba + table_sectors
    disk = "\0".b * ((last_lba + 1) * 512 + trailing_bytes)
    [{ own: 1, alternate: last_lba, table_lba: 2 }.merge(primary),
     { own: last_lba, alternate: 1, table_lba: backup_table_lba }.merge(backup)].each do |overrides|
      fields = { first: first_usable, last: last_usable, guid: "G" * 16,
                 partition_first: first_usable + 6, partition_last: first_usable + 65,
                 other_partition: false }.merge(overrides)
      table = "\0".b * (count * entry_size)
      table[0, 16] = "T" * 16
      table[32, 16] = [fields.fetch(:partition_first), fields.fetch(:partition_last)].pack("Q<Q<")
      table[entry_size, 16] = "U" * 16 if fields.fetch(:other_partition)
      header = "\0".b * 512
      header[0, 8] = "EFI PART"
      header[8, 12] = [0x00010000, 92, 0].pack("L<L<L<")
      header[24, 32] = fields.values_at(:own, :alternate, :first, :last).pack("Q<Q<Q<Q<")
      header[56, 16] = fields.fetch(:guid)
      header[72, 20] = [fields.fetch(:table_lba), count, entry_size, Zlib.crc32(table)].pack("Q<L<L<L<")
      header[16, 4] = [Zlib.crc32(header.byteslice(0, 92))].pack("L<")
      disk[fields.fetch(:table_lba) * 512, table.bytesize] = table
      disk[fields.fetch(:own) * 512, 512] = header
    end
    Dir.mktmpdir("ufsqualify-gpt-") do |dir|
      image = File.join(dir, "disk.img")
      File.binwrite(image, disk)
      yield image
    end
  end

  def find_gnu_tool(names)
    names.each do |name|
      ENV.fetch("PATH").split(File::PATH_SEPARATOR).each do |dir|
        path = File.join(dir, name)
        next unless File.file?(path) && File.executable?(path)

        out, _, status = Open3.capture3(path, "--version")
        return path if status.success? && out.include?("GNU")
      end
    end
    skip "Linux VM dry probe requires GNU #{names.join(' or ')}"
  end

  # All mounts and privilege operations are stand-ins inside this private tree.
  # umount clears contents but leaves the mount directory for release's rmdir.
  def with_linux_probe(close_stderr: false, find_stub: nil)
    find = find_gnu_tool(%w[gfind find])
    sha256sum = find_gnu_tool(%w[gsha256sum sha256sum])
    Dir.mktmpdir("ufsqualify-linux-") do |root|
      fixture, tmp, bin = %w[fixture tmp bin].map { File.join(root, _1) }
      [fixture, tmp, bin].each { Dir.mkdir(_1) }
      File.write(File.join(fixture, "file"), "file contents\n")
      File.write(File.join(fixture, "empty"), "")
      Dir.mkdir(File.join(fixture, "sub"))
      File.write(File.join(fixture, "sub/file"), "nested contents\n")
      File.symlink("file", File.join(fixture, "link"))
      stubs = {
        "sudo" => '[ "$1" != -n ] || shift; exec "$@"',
        "modprobe" => "exit 0",
        "losetup" => <<~'SH',
          echo "$*" >>"$LOSETUP_LOG"
          for arg do [ "$arg" != --show ] || echo /dev/loop9; done
          exit 0
        SH
        "mount" => <<~'SH',
          echo "$*" >>"$MOUNT_LOG"
          for dest do :; done
          cp -pPR "$FIXTURE/." "$dest"
        SH
        "mountpoint" => "exit 1",
        "sha256sum" => <<~'SH',
          if [ -n "${SHA256SUM_FAIL:-}" ]; then
            printf '%s  -\n' aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
            exit 1
          fi
          exec "$REAL_SHA256SUM" "$@"
        SH
        "umount" => <<~'SH'
          [ -z "${UMOUNT_FAIL:-}" ] || exit 1
          for dest do :; done
          "$REAL_FIND" "$dest" -mindepth 1 -delete
        SH
      }
      stubs["find"] = find_stub if find_stub
      stubs.each do |name, body|
        path = File.join(bin, name)
        File.write(path, "#!/bin/sh\nset -eu\n#{body}\n")
        File.chmod(0o700, path)
      end
      File.symlink(find, File.join(bin, "find")) unless find_stub
      image = File.join(root, "image")
      File.write(image, "")
      env = { "PATH" => "#{bin}:#{ENV.fetch('PATH')}", "TMPDIR" => tmp,
              "FIXTURE" => fixture, "UMOUNT_FAIL" => nil, "SHA256SUM_FAIL" => nil,
              "REAL_FIND" => find, "REAL_SHA256SUM" => sha256sum,
              "MOUNT_LOG" => File.join(root, "mount.log"),
              "LOSETUP_LOG" => File.join(root, "losetup.log") }
      script = File.read(File.expand_path("../tools/ufs/qualify-linux-vm.sh", __dir__))
      run = lambda do |overrides = {}|
        if close_stderr
          Open3.capture2(env.merge(overrides), "sh", "-c", 'exec 2>&-; exec sh -s "$@"',
                         "sh", image, "0", stdin_data: script)
        else
          Open3.capture3(env.merge(overrides), "sh", "-s", image, "0", stdin_data: script)
        end
      end

      yield fixture:, tmp:, run:, root:
    end
  end

  # lstat and Ruby's digest supply the oracle independently of find's formatting
  # and the shell's field parsing. cp -p preserves these fixture attributes.
  def manifest_row(fixture, path)
    full = File.join(fixture, path)
    st = File.lstat(full)
    kind = { "file" => "f", "directory" => "d", "link" => "l" }.fetch(st.ftype)
    sum = kind == "f" ? Digest::SHA256.file(full).hexdigest : "-"
    target = kind == "l" ? File.readlink(full) : "-"
    [path, kind, format("%o", st.mode & 0o7777), st.uid, st.gid, st.size,
     format("%d.%09d", st.mtime.to_i, st.mtime.nsec), st.nlink, sum, target].join("\t") + "\n"
  end
end
