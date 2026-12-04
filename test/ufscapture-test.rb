# frozen_string_literal: true

# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "minitest/autorun"
require "open3"
require "rbconfig"
require "tmpdir"
require_relative "../tools/ufs/capture"

class UfsCaptureTest < Minitest::Test
  def test_reap_forwards_int_and_returns_the_childs_trap_exit_status
    script = <<~SH
      trap 'exit 7' INT
      echo ready
      n=0
      while [ "$n" -lt 400 ]; do
        sleep 0.05
        n=$((n + 1))
      done
      exit 9
    SH
    with_child(script) do |pid, ready|
      assert IO.select([ready], nil, nil, 5), "child did not install its trap"
      assert_equal "ready\n", ready.gets
      started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      status = UfsCapture.send(:reap, pid) do
        elapsed = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
        "INT" if elapsed >= 0.1
      end

      assert status.exited?
      assert_equal 7, status.exitstatus
    end
  end

  def test_reap_can_forward_to_an_already_exited_unreaped_child
    with_child("exit 3") do |pid, ready|
      assert IO.select([ready], nil, nil, 5), "child did not close its output"
      assert_nil ready.gets
      # EOF precedes the final kernel exit; leave it unreaped until reap owns it.
      sleep 0.1
      status = UfsCapture.send(:reap, pid) { "INT" }

      assert_equal 3, status.exitstatus
    end
  end

  def test_reap_without_a_signal_returns_the_plain_exit_status
    with_child("exit 4") do |pid, _|
      status = UfsCapture.send(:reap, pid) { nil }

      assert status.exited?
      assert_equal 4, status.exitstatus
    end
  end

  def test_run_md_forwards_int_shows_the_child_log_and_raises_interrupt
    Dir.mktmpdir("ufscapture-test-") do |dir|
      # run_md finds this unprivileged stand-in through PATH. Its real child
      # installs a trap before signalling the capture process, without sudo.
      shell = File.join(dir, "sh")
      File.write(shell, <<~SH)
        #!/bin/sh
        trap 'echo forwarded; exit 7' INT
        kill -INT "$PPID"
        n=0
        while [ "$n" -lt 400 ]; do
          sleep 0.05
          n=$((n + 1))
        done
        exit 9
      SH
      File.chmod(0o700, shell)
      steps = File.join(dir, "steps")
      log = File.join(dir, "log")
      File.write(steps, "")
      driver = <<~'RUBY'
        require ARGV.shift
        dir, steps, log = ARGV
        begin
          UfsCapture.send(:run_md, [], chdir: dir, steps_file: steps, log: log)
          abort "run_md returned without raising Interrupt"
        rescue Interrupt
          puts "interrupted"
        end
      RUBY
      tool = File.expand_path("../tools/ufs/capture.rb", __dir__)

      out, err, status = Open3.capture3({ "PATH" => "#{dir}:#{ENV.fetch('PATH')}" },
                                      RbConfig.ruby, "-e", driver, tool, dir, steps, log)

      assert status.success?, err
      assert_equal "interrupted\n", out
      assert_equal "forwarded\n", err
      assert_equal "forwarded\n", File.read(log)
    end
  end

  def test_makefs_tree_lines_precede_steps_and_preserve_order
    recipe = parse("# fixture\nmakefs -s 64m -o version=2\ntree mkdir d\ntree touch d/f\nmount rw\ncopy\numount\n")

    assert_equal [:makefs, %w[-s 64m -o version=2]], recipe.origin
    assert_equal ["mkdir d", "touch d/f"], recipe.tree
    assert_equal ["mount rw", "copy", "umount"], recipe.steps
    assert_equal ["mount rw", "copy image.ufs", "umount"], recipe.md_steps
    assert recipe.live?
    assert_empty recipe.md_output_args
  end

  def test_size_origin_without_copy_publishes_the_final_image
    recipe = parse("size 64m\nnewfs -O2\n")

    assert_equal [:size, "64m"], recipe.origin
    refute recipe.live?
    assert_equal ["-o", "image.ufs"], recipe.md_output_args
  end

  def test_origin_must_be_first_and_cannot_be_repeated
    ["newfs -O2\nsize 64m\n", "size 64m\nmakefs -s 64m\n"].each do |text|
      assert_raises(UfsCapture::Error) { parse(text) }
    end
  end

  def test_tree_lines_require_makefs_and_must_precede_steps
    ["size 64m\ntree touch f\nnewfs -O2\n", "makefs -s 64m\nmount rw\ntree touch f\n"].each do |text|
      assert_raises(UfsCapture::Error) { parse(text) }
    end
  end

  def test_copy_occurs_at_most_once_and_takes_no_arguments
    ["size 64m\ncopy\ncopy\n", "size 64m\ncopy other.ufs\n"].each do |text|
      assert_raises(UfsCapture::Error) { parse(text) }
    end
  end

  def test_makefs_origin_can_stand_alone_but_size_needs_steps
    assert_empty parse("makefs -s 64m\n").steps
    assert_raises(UfsCapture::Error) { parse("size 64m\n") }
  end

  private

  def parse(text) = UfsCapture.send(:parse_recipe, text)

  # A job started in the background with "&" inherits SIGINT ignored, and sh
  # cannot trap a signal ignored on entry. A Ruby handler in the parent
  # makes exec give the child the default disposition instead.
  def spawn_with_default_int(*command, **options)
    previous = trap("INT", "DEFAULT")
    Process.spawn(*command, **options)
  ensure
    trap("INT", previous)
  end

  # A disposable cwd and pipe isolate the child; cleanup also handles a failed assertion.
  def with_child(script)
    Dir.mktmpdir("ufscapture-test-") do |dir|
      reader, writer = IO.pipe
      pid = spawn_with_default_int("sh", "-c", script, chdir: dir, out: writer)
      writer.close
      begin
        yield pid, reader
      ensure
        reader.close
        begin
          # waitpid first avoids signalling a PID already reaped by the test.
          unless Process.waitpid(pid, Process::WNOHANG)
            Process.kill("KILL", pid)
            Process.waitpid(pid)
          end
        rescue Errno::ECHILD
          # reap already collected this child.
        end
      end
    end
  end
end
