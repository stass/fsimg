# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

class CliTest < Minitest::Test
  def test_required_sandbox_warns_once_for_a_writable_destination_parent_on_macos
    skip("path-based Seatbelt grants require macOS") unless RUBY_PLATFORM.include?("darwin")

    require_stable_sandbox_fixture

    invoke(arguments: ["c", "-S", "off", "-F", "fat16",
      "-f", "stable-path.img", "-C", "source", "."])
    private_parent = private_directory(root: @root, name: "private-parent")
    writable_parent = private_directory(root: @root, name: "writable-parent", mode: 0o777)
    warning = "fsimg: warning: OS sandbox isolation could not be verified; " \
      "another user may be able to redirect a sandboxed path\n".b

    private_result = invoke(arguments: ["x", "-S", "required", "-f", "stable-path.img",
      "-C", private_parent])
    refute_includes(private_result.stderr, warning,
      "private ancestors need no incomplete-isolation warning")
    assert_equal("hello\n".b, (private_parent / "stable-path/HELLO.TXT").binread)

    writable_result = invoke(arguments: ["x", "-S", "required", "-f", "stable-path.img",
      "-C", writable_parent])
    assert_equal(warning, writable_result.stderr.lines.first,
      "incomplete isolation is reported before any other diagnostic")
    assert_equal(1, writable_result.stderr.lines.count(warning),
      "incomplete isolation is reported exactly once")
    assert_equal("hello\n".b, (writable_parent / "stable-path/HELLO.TXT").binread)
  end

  def test_host_seatbelt_profile_makes_confinement_unavailable_on_macos
    unless RUBY_PLATFORM.include?("darwin") && File.executable?("/usr/bin/sandbox-exec")
      skip("host Seatbelt profile requires macOS and /usr/bin/sandbox-exec")
    end

    source = @root / "seatbelt-source"
    source.mkdir
    (source / "HELLO.TXT").binwrite("hello\n".b)
    invoke(arguments: ["c", "-S", "off", "-F", "fat16",
      "-f", "seatbelt.img", "-C", source, "."])

    host_profile = ["-p", "(version 1)(allow default)", @executable]
    automatic = invoke(executable: "/usr/bin/sandbox-exec",
      arguments: [*host_profile, "t", "-S", "auto", "-f", "seatbelt.img"])
    assert_equal("\"/HELLO.TXT\"\n".b, automatic.stdout)
    warning = "fsimg: warning: OS sandbox unavailable; continuing without confinement\n".b
    assert_equal(warning, automatic.stderr.lines.first,
      "auto confinement reports unavailability before any other diagnostic")
    assert_equal(1, automatic.stderr.lines.count(warning),
      "auto confinement reports unavailability exactly once")

    required = invoke(executable: "/usr/bin/sandbox-exec",
      arguments: [*host_profile, "t", "-S", "required", "-f", "seatbelt.img"],
      expected: 1)
    assert_includes(required.stderr, "required OS confinement is unavailable".b)
    assert_empty(required.stdout)
  end

  private

  # Check the mount and ancestor modes independently of fsimg's diagnostics.
  # An unrelated mount point may be unreachable or gone; it is not the
  # fixture's volume either way.
  private def mount_device(path)
    File.stat(path).dev
  rescue Errno::EACCES, Errno::ENOENT, Errno::EPERM
    nil
  end

  def require_stable_sandbox_fixture
    device = @root.stat.dev
    mounts = IO.popen(["/sbin/mount"], &:read)
    assert_predicate($?, :success?, "mount must report fixture volume options")
    volumes = mounts.lines.filter_map do |line|
      match = / on (.*) \((.*)\)\s*\z/.match(line)
      match[2].split(", ") if match && mount_device(match[1]) == device
    end
    refute_empty(volumes, "mount must identify the fixture volume")
    if volumes.any? { _1.include?("noowners") }
      skip("fixture volume ignores ownership")
    end

    ancestor = @root.realpath
    loop do
      mode = ancestor.lstat.mode
      if (mode & 0o022).positive? && (mode & 0o1000).zero?
        skip("fixture has a writable ancestor without sticky: #{ancestor}")
      end
      break if ancestor.root?

      ancestor = ancestor.parent
    end
  end
end
