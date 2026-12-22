#!/usr/bin/env ruby
# frozen_string_literal: true

# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

# Record what a littlefs volume looks like after a power loss at every point
# of some operations, and compare lfsdump.rb with the reference on the result:
#
#   capture.rb capture [--lister LFSREF] [--step BYTES] LFSREF DIR [SCENARIO...]
#   capture.rb compare DIR...
#
# LFSREF is a program build.sh made. It writes the volumes and lists them,
# unless --lister names one of another release to list them with: release 2.0
# fails an assertion on many of its own unfinished moves. capture runs each scenario, or the named
# ones, and writes the new directory DIR/SCENARIO:
#
#   scenario.txt    the releases, the device's parameters and the commands
#   states.txt      one line per state: INDEX KIND STATE DIRECT AFTER
#   states/*.gz     the volumes, each named by its content's hash
#   listings/*.txt  the listings, likewise
#
# INDEX counts the programs and erases of the operations; KIND is erase, prog,
# or torn for a program cut after a multiple of BYTES, 7 by default. DIRECT is
# the listing of the reference on a read-only device, AFTER its listing once it
# has written to the volume, which makes it finish or undo what was
# interrupted. Either is "error-STATUS" when the reference fails and
# "error-crash" when one of its assertions does. Equal volumes and equal
# listings are stored once. The setup before the operations is not
# recorded.
#
# compare takes scenario directories, or directories of them. For each state
# lfsdump.rb must find no broken rule and list what AFTER lists. It must also
# list what DIRECT lists, except while a move is unfinished: the reference
# then leaves out the one entry that follows the move's source. A volume whose
# block 0 was cut inside its first twelve bytes has no signature where the
# probe looks; it is opened as with --force and counted. The last state must be
# clean. The exit status is 0 when all of that holds.
require "digest"
require "fileutils"
require "open3"
require "optparse"
require "tmpdir"
require "zlib"
require_relative "lfsdump"

module LfsCapture
  class Error < StandardError; end

  BLOCK_SIZE = 512
  PROGRAM_SIZE = 16
  CACHE_SIZE = 64
  STEP_DEFAULT = 7
  # A directory made and removed is a write that leaves the tree as it was.
  PROBE = "/~probe"
  NEXT_WRITE = ["mkdir", PROBE, "rm", PROBE].freeze

  Scenario = Data.define(:name, :blocks, :cycles, :setup, :operations) do
    def device = ["-b", BLOCK_SIZE, "-c", blocks, "-p", PROGRAM_SIZE, "-C", CACHE_SIZE, "-y", cycles].map(&:to_s)
  end

  module_function

  def put(path, size, seed) = ["put", path, size, seed]

  # Files whose names fill a pair's 512 bytes after about a dozen.
  def long_named(directory, range) =
    range.flat_map { put(format("%s/entry-%02d-long-name", directory, _1), 4 * _1, _1) }

  SCENARIOS = [
    Scenario.new(
      name: "create", blocks: 48, cycles: 500,
      setup: ["mkdir", "/d", *put("/m", 40, 1)],
      operations: [*put("/a", 10, 2), *put("/z", 2000, 3), "mkdir", "/k", *put("/d/x", 0, 0), *put("/k/y y", 700, 4),
                   "append", "/m", 900, 5, "setattr", "/a", 0x74, "time", "removeattr", "/a", 0x74]
    ),
    Scenario.new(
      name: "remove", blocks: 48, cycles: 500,
      setup: [*put("/a", 10, 1), *put("/b", 1500, 2), *put("/c", 20, 3), "mkdir", "/d", "mkdir", "/e",
              *put("/d/x", 5, 4), "mkdir", "/f"],
      operations: ["rm", "/b", "rm", "/d/x", "rm", "/d", "rm", "/a", "rm", "/f", "rm", "/e", "rm", "/c"]
    ),
    Scenario.new(
      name: "rename", blocks: 64, cycles: 500,
      setup: ["mkdir", "/d", "mkdir", "/e", *put("/d/a", 10, 1), *put("/d/b", 1500, 2), *put("/d/c", 30, 3),
              *put("/e/b", 40, 4), *put("/top", 50, 5), "mkdir", "/d/sub", *put("/d/sub/in", 60, 6)],
      operations: ["mv", "/d/a", "/e/a", "mv", "/d/b", "/e/b", "mv", "/d/sub", "/e/sub", "mv", "/e/a", "/e/z",
                   "mv", "/top", "/d/top", "mv", "/e/sub/in", "/in", "mv", "/d/c", "/c"]
    ),
    Scenario.new(
      name: "split", blocks: 64, cycles: 500,
      setup: ["mkdir", "/d", *long_named("/d", 0..7), *long_named("", 20..24)],
      operations: [*long_named("/d", 8..14), *long_named("", 25..30), "mv", "/d/entry-02-long-name", "/moved",
                   *(3..12).flat_map { ["rm", format("/d/entry-%02d-long-name", _1)] }]
    ),
    Scenario.new(
      name: "relocate", blocks: 96, cycles: 3,
      setup: ["mkdir", "/d", "mkdir", "/d/e", *put("/d/e/deep", 30, 9), *put("/f", 10, 1)],
      operations: [*(1..12).flat_map { put("/d/log", 40 * _1, _1) }, *(1..12).flat_map { put("/f", 30 + _1, _1) },
                   *(1..8).flat_map { ["append", "/d/e/deep", 20, _1] }, "mv", "/d/e/deep", "/deep",
                   "mv", "/d/log", "/d/e/log", "rm", "/f"]
    )
  ].freeze

  # Runs lfsref and returns its listing, or as a symbol "error-STATUS", or
  # "error-crash" when an assertion of the release stopped it.
  def listing(lfsref, options, image, commands)
    out, err, status = Open3.capture3(lfsref, *options, image, *commands, binmode: true)
    return out if status.success?
    return :"error-crash" if status.termsig == Signal.list.fetch("ABRT")
    raise Error, "#{lfsref} failed on #{image}: #{err.strip}" if status.signaled? || status.exitstatus == 2

    :"error-#{status.exitstatus}"
  end

  def run(lfsref, *arguments)
    _, err, status = Open3.capture3(lfsref, *arguments.map(&:to_s))
    raise Error, "#{lfsref} #{arguments.first(12).join(' ')}: #{err.strip}" unless status.success?
  end

  def version(lfsref)
    out, status = Open3.capture2(lfsref, "-V")
    raise Error, "#{lfsref} -V failed" unless status.success?

    out.strip
  end

  def capture(lfsref, lister:, dir:, names:, step:)
    unknown = names - SCENARIOS.map(&:name)
    raise Error, "no scenario #{unknown.join(', ')}" if unknown.any?

    SCENARIOS.select { names.empty? || names.include?(_1.name) }.each do |scenario|
      count = capture_scenario(scenario, lfsref:, lister:, target: File.join(dir, scenario.name), step:)
      puts "#{scenario.name}: #{count}"
    end
  end

  # Builds the directory under a temporary name beside TARGET and renames it
  # last, so an interrupted capture leaves no fixture that looks whole.
  def capture_scenario(scenario, lfsref:, lister:, target:, step:)
    raise Error, "#{target} exists" if File.exist?(target)

    FileUtils.mkdir_p(File.dirname(target))
    Dir.mktmpdir("capture-", File.dirname(target)) do |work|
      start = File.join(work, "start.img")
      run(lfsref, *scenario.device, start, "format", "mount", *scenario.setup)
      run(lfsref, *scenario.device, "-r", File.join(work, "state"), "-t", step, "-o", File.join(work, "end.img"),
          start, "mount", *scenario.operations)

      result = File.join(work, "result")
      FileUtils.mkdir_p([File.join(result, "states"), File.join(result, "listings")])
      lines = record_states(scenario, lister:, work:, result:)
      File.write(File.join(result, "scenario.txt"), description(scenario, lfsref:, lister:, step:))
      File.write(File.join(result, "states.txt"), lines.map { "#{_1}\n" }.join)
      File.rename(result, target)
      "#{lines.size} states, #{lines.map { |line| line.split[2] }.uniq.size} distinct"
    end
  end

  def description(scenario, lfsref:, lister:, step:)
    ["written-by #{version(lfsref)}", "listed-by #{version(lister)}",
     "device #{scenario.device.join(' ')}", "torn-step #{step}",
     "setup #{scenario.setup.join(' ')}", "operations #{scenario.operations.join(' ')}"].map { "#{_1}\n" }.join
  end

  # Lists each distinct state once and stores it. The recorder's names sort
  # in the order the states occurred.
  def record_states(scenario, lister:, work:, result:)
    listed = {}
    Dir.glob("state.*", base: work).sort.map do |name|
      image = File.join(work, name)
      bytes = File.binread(image)
      hash = content_name(bytes)
      listed[hash] ||= begin
        File.binwrite(File.join(result, "states", "#{hash}.gz"), Zlib.gzip(bytes))
        direct = listing(lister, [*scenario.device, "-n"], image, %w[mount ls])
        after = listing(lister, scenario.device, image, ["mount", *NEXT_WRITE, "ls"])
        [direct, after].map { store_listing(_1, result) }
      end
      File.unlink(image)
      _, index, kind = name.split(".")
      [index, kind, hash, *listed[hash]].join(" ")
    end
  end

  def content_name(bytes) = Digest::SHA256.hexdigest(bytes)[0, 32]

  def store_listing(listing, result)
    return listing if listing.is_a?(Symbol)

    content_name(listing).tap { File.binwrite(File.join(result, "listings", "#{_1}.txt"), listing) }
  end

  # What the comparison of one state found: AGREEMENT is :direct when both
  # listings of the reference match, :move when the direct one lacks the
  # entry an unfinished move hides, and else a text saying what is wrong.
  # PROBED is false when only --force opens the volume.
  Outcome = Data.define(:verdict, :agreement, :probed) do
    def ok? = agreement.is_a?(Symbol)
  end

  def compare(paths)
    dirs = paths.flat_map { File.exist?(File.join(_1, "states.txt")) ? [_1] : scenario_dirs(_1) }
    raise Error, "no captured scenario" if dirs.empty?

    dirs.map { compare_scenario(_1) }.all?
  end

  def scenario_dirs(path) = Dir.glob("**/states.txt", base: path).sort.map { File.join(path, File.dirname(_1)) }

  def compare_scenario(dir)
    lines = File.readlines(File.join(dir, "states.txt"), chomp: true).map(&:split)
    outcomes = lines.uniq { _1[2] }.to_h do |_, _, state, direct, after|
      [state, compare_state(dir, state, direct, after)]
    end
    results = lines.map { |index, kind, state,| [index, kind, outcomes.fetch(state)] }
    wrong = results.reject { |_, _, outcome| outcome.ok? }
    wrong.each { |index, kind, outcome| puts "#{dir}: #{index} #{kind}: #{outcome.agreement}" }
    last_verdict = results.last.last.verdict
    puts "#{dir}: the last state is #{last_verdict}" unless last_verdict == "clean"

    puts "#{dir}: #{results.size} states, #{outcomes.size} distinct: #{summary(outcomes.values)}"
    wrong.empty? && last_verdict == "clean"
  end

  def summary(outcomes)
    agreed = outcomes.map { _1.ok? ? _1.agreement : :wrong }.tally
    verdicts = outcomes.map(&:verdict).tally
    "#{agreed.fetch(:direct, 0)} equal, #{agreed.fetch(:move, 0)} with a move, #{agreed.fetch(:wrong, 0)} wrong; " \
      "#{outcomes.count { !_1.probed }} only with --force; " +
      verdicts.sort.map { |verdict, count| "#{count} #{verdict}" }.join(", ")
  end

  def compare_state(dir, state, direct, after)
    Dir.mktmpdir("compare-") do |work|
      image = File.join(work, "volume.img")
      File.binwrite(image, Zlib.gunzip(File.binread(File.join(dir, "states", "#{state}.gz"))))
      open_captured(image) do |volume, probed|
        agreement = judge(volume.examine, listing_lines(dir, direct), listing_lines(dir, after))
        Outcome.new(verdict: volume.verdict, agreement:, probed:)
      end
    end
  rescue LfsDump::Error => e
    Outcome.new(verdict: "unreadable", agreement: "lfsdump: #{e.message}", probed: true)
  end

  # Yields the volume and whether the probe found it.
  def open_captured(image)
    LfsDump.open(image) { return yield(_1, true) }
  rescue LfsDump::NoSignature
    LfsDump.open(image, force: true) { yield(_1, false) }
  end

  # The lines of a stored listing, nil when the reference failed.
  def listing_lines(dir, name) =
    name.start_with?("error-") ? nil : File.readlines(File.join(dir, "listings", "#{name}.txt"), chomp: true)

  # The agreement of an examined volume with the reference's two listings.
  def judge(volume, direct, after)
    lines = volume.items.map(&:line)
    if volume.problems.any? then volume.problems.first
    elsif direct.nil? || after.nil? then "the reference failed"
    elsif lines != after then "differs from the listing after a write: #{difference(lines, after)}"
    elsif lines == direct then :direct
    elsif volume.state.move? && one_entry_missing?(lines, direct) then :move
    else "differs from the direct listing: #{difference(lines, direct)}"
    end
  end

  def difference(lines, reference) =
    ((lines - reference).map { "+#{_1}" } + (reference - lines).map { "-#{_1}" }).join(", ")

  # Whether DIRECT is LINES without one entry and what is below it.
  def one_entry_missing?(lines, direct)
    missing = lines - direct
    return false if missing.empty? || lines - missing != direct

    top = missing.first.split.last
    missing.drop(1).all? { _1.split.last.start_with?("#{top}/") }
  end

  def main(arguments)
    step = STEP_DEFAULT
    lister = nil
    parser = OptionParser.new("usage: capture.rb capture [--lister LFSREF] [--step BYTES] LFSREF DIR " \
                              "[SCENARIO...]\n       " \
                              "capture.rb compare DIR...")
    parser.on("--lister LFSREF") { lister = File.expand_path(_1) }
    parser.on("--step BYTES", Integer) { step = _1 }
    case parser.parse(arguments)
    in ["capture", lfsref, dir, *names]
      lfsref = File.expand_path(lfsref)
      capture(lfsref, lister: lister || lfsref, dir:, names:, step:)
      0
    in ["compare", _, *] => rest then compare(rest.drop(1)) ? 0 : 1
    else
      warn parser.banner
      2
    end
  rescue Error, OptionParser::ParseError, SystemCallError => e
    warn "capture: #{e.message}"
    2
  end
end

exit LfsCapture.main(ARGV) if $PROGRAM_NAME == __FILE__
