# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "open3"

class CliTest < Minitest::Test
  def test_group_interrupt_finishes_json_listing_record
    # U+200B expands to six-byte JSON escapes, exposing a cut inside an escape.
    # A manifest supplies the long-path tree without host file writes.
    directories = (1..40).map { "\u200b" * 80 + format("%02d", _1) }
    paths = directories.each_index.map { directories.take(_1 + 1).join("/") }
    entries = paths.map { "./#{_1} type=dir" } +
      (1..32).map { "./#{paths.last}/file#{_1} type=file fsimg.content=zero size=0" }
    manifest = ([". type=dir", *entries].join("\n") + "\n")
      .gsub("\u200b") { '\342\200\213' }
    (@root / "listing.mtree").write(manifest)
    invoke(arguments: ["cf", "listing.img", "-F", "erofs", "@listing.mtree"])

    output, writer = IO.pipe
    child = start_process([@executable, "tf", "listing.img", "--json"],
      cwd: @root, stdout: writer)
    begin
      # An undrained pipe that loses write readiness proves stdout backpressure.
      # Child spawns fsimg with pgroup: true, as a terminal's foreground group.
      Timeout.timeout(10) do
        sleep(0.01) while IO.select(nil, [writer], nil, 0)
      end
      Process.kill(:INT, -child.pid)
    ensure
      writer.close
      reader = Thread.new do
        output.read
      ensure
        output.close
      end
      _unused, errors = child.finish(timeout: 15)
      stdout = reader.value
    end

    assert_equal(1, child.status, errors)
    decoded = stdout.lines.map { JSON.parse(_1) }
    refute_empty(decoded)
    assert_equal("error", decoded.last.fetch("type"), errors)
  end

  def test_failed_final_report_names_failure_on_stderr
    skip("root ignores RLIMIT_NPROC on Linux") if Process.uid.zero?

    # The coordinator can run -V, but neither report relay can spawn.
    _output, errors, status = Open3.capture3(
      leak_detection_disabled_environment,
      [@executable.to_s, @executable.to_s], "-V",
      chdir: @root.to_s, rlimit_nproc: 1
    )

    assert_equal(1, status.exitstatus, "a report relay spawn failure fails the command")
    assert_includes(errors, "report could not be written",
      "failure of every report attempt must still name the failure on stderr")
  end

  def test_failed_final_report_exits_with_full_stderr_pipe
    skip("root ignores RLIMIT_NPROC on Linux") if Process.uid.zero?

    reader, writer = IO.pipe
    begin
      begin
        # Fill every byte so even the short last-resort diagnostic blocks.
        loop { writer.write_nonblock("\0".b) }
      rescue IO::WaitWritable
        # Keep the reader open and undrained until the command exits.
      end
      writer.nonblock = false

      started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      pid = Process.spawn(
        leak_detection_disabled_environment,
        [@executable.to_s, @executable.to_s], "-V",
        chdir: @root.to_s, rlimit_nproc: 1,
        in: File::NULL, out: File::NULL, err: writer
      )
      status = Timeout.timeout(8) { Process.wait2(pid).last }
      elapsed = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started

      assert_equal(1, status.exitstatus,
        "a report relay spawn failure fails the command")
      assert_operator(elapsed, :<, 8,
        "a full stderr pipe must not hold the last-resort report indefinitely")
    ensure
      if pid && !status
        begin
          Process.kill("KILL", pid)
        rescue Errno::ESRCH
          # The command may exit between the timeout and kill.
        end
        Process.wait(pid)
      end
      writer.close
      reader.read
      reader.close
    end
  end

  private

  # LeakSanitizer's exit-time tracer is a thread that RLIMIT_NPROC=1 forbids.
  def leak_detection_disabled_environment
    %w[ASAN_OPTIONS LSAN_OPTIONS].to_h { |name|
      [name, [ENV.fetch(name, ""), "detect_leaks=0"].reject(&:empty?).join(":")]
    }
  end
end
