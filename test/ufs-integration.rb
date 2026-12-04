# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
# frozen_string_literal: true

# Compare capture.rb's kernel manifest with the CLI listing and extracted
# bytes. The manifest is the oracle; host extraction modes and owners are
# deliberately not an oracle for image metadata under the safe profile.
require "digest"
require "find"
require "json"
require "open3"
require "tmpdir"

module UfsIntegration
  class Error < StandardError; end

  Row = Data.define(:path, :kind, :size, :mode, :uid, :gid, :mtime, :birthtime,
                   :flags, :xattrs, :content)
  KINDS = { "dir" => "directory", "file" => "file", "chardev" => "char_device",
            "blockdev" => "block_device", "fifo" => "fifo", "socket" => "socket",
            "symlink" => "symlink" }.freeze
  EXTRACT_LIMIT = 3 << 30
  NS = 1_000_000_000

  module_function

  def command(fsimg, *args)
    out, err, status = Open3.capture3(fsimg, *args, binmode: true)
    raise Error, "command killed by signal #{status.termsig}: #{args.inspect}" if status.signaled?

    [out, err, status.exitstatus]
  end

  def manifest(path)
    File.foreach(path, chomp: true).to_h do |line|
      fields = line.split("\t", -1)
      raise Error, "#{path}: expected 12 columns: #{line.inspect}" unless fields.size == 12

      name, kind, size, mode, uid, gid, mtime, birthtime, flags, _links, xattrs, content = fields
      decoded = name.undump.b
      components = decoded.split("/".b, -1).drop(1)
      canonical = decoded == "/" || (decoded.start_with?("/") &&
        components.none? { _1.empty? || _1 == "." || _1 == ".." || _1.include?("\0") })
      raise Error, "noncanonical manifest path: #{decoded.inspect}" unless canonical

      row = Row.new(path: decoded, kind:, size: Integer(size), mode: Integer(mode, 8),
                    uid: Integer(uid), gid: Integer(gid), mtime: Integer(mtime),
                    birthtime: Integer(birthtime), flags: Integer(flags, 16), xattrs:, content:)
      [row.path, row]
    end.reject { |path_name, _| path_name == "/".b }
  end

  def portable?(path)
    path.split("/".b).all? do |part|
      utf8 = part.dup.force_encoding(Encoding::UTF_8)
      utf8.valid_encoding? && part.bytes.none? { _1 < 32 || _1 == 127 }
    end
  end

  def timestamp(entry, key)
    value = entry[key]
    value && Integer(value.fetch("seconds")) * NS + Integer(value.fetch("nanoseconds"))
  end

  def compare_field(diffs, path:, field:, actual:, expected:)
    return if actual == expected

    diffs << "#{path.inspect}: #{field}: #{actual.inspect} != #{expected.inspect}"
  end

  # FreeBSD clamps future UFS1 inode seconds to the capture's clock, while
  # fsimg delivers the unsigned stored word (design-ufs.md, Inode times).
  # The optional capture-seconds.txt evidence lists the seconds observed
  # during capture, one decimal second per line. No exemption is inferred
  # from fsimg's output: absent that evidence, every mtime is compared.
  def capture_seconds(directory)
    path = File.join(directory, "capture-seconds.txt")
    File.file?(path) ? File.readlines(path, chomp: true).map { Integer(_1) } : []
  end

  def compare_metadata(rows:, entries:, ufs1:, diffs:, notes:, capture_seconds:)
    capture_seconds = [] unless ufs1
    skipped_times = 0
    rows.each_value do |row|
      entry = entries[row.path]
      next unless entry

      fields = { "kind" => [entry["kind"], KINDS.fetch(row.kind)],
                 "mode" => [entry.fetch("mode") & 0o7777, row.mode],
                 "uid" => [entry["uid"], row.uid], "gid" => [entry["gid"], row.gid] }
      # Directory byte counts are storage geometry; the public API reports 0.
      fields["size"] = [Integer(entry.fetch("size_bytes")), row.size] unless row.kind == "dir"
      if capture_seconds.include?(row.mtime / NS)
        skipped_times += 1
      else
        fields["mtime"] = [timestamp(entry, "modified"), row.mtime]
      end
      fields["birthtime"] = [timestamp(entry, "created"), ufs1 ? nil : row.birthtime]
      if ufs1
        fields["extra_data"] = [entry["extra_data"], nil]
      elsif row.xattrs.match?(/=[a-f0-9]{64}/)
        fields["extra_data"] = [entry["extra_data"], true]
      end
      if row.content.start_with?("rdev ")
        raw = Integer(row.content.delete_prefix("rdev "), 16)
        raw &= 0xffffffff if ufs1
        major = ufs1 ? (raw >> 8) & 0xff : ((raw >> 32) & 0xffffff00) | ((raw >> 8) & 0xff)
        minor = ufs1 ? raw & 0xffff00ff : ((raw >> 24) & 0xff00) | (raw & 0xffff00ff)
        fields["device"] = [[entry["dev_major"], entry["dev_minor"]], [major, minor]]
      end
      fields.each do |field, (actual, expected)|
        compare_field(diffs, path: row.path, field:, actual:, expected:)
      end
    end
    notes << "UFS1 kernel-clamped mtime: #{skipped_times} (seconds #{capture_seconds.join(',')})" if skipped_times.positive?
  end

  # Refusals are pinned by fixture family and class, never inferred from a
  # failed command. A new refusal must fail this test until its policy is known.
  def expected_refusal(name, rows)
    return ["corrupt image", /UFS/] if name.end_with?("-invalid")
    return ["unsupported capability", /big-endian/] if name.end_with?("-be")
    return ["unsupported capability", /whiteout/] if name.start_with?("e5-whiteout")
    return ["unsupported capability", /symbolic link/] if name.match?(/\Ae5-kinds[12]\z/) || rows.values.any? { _1.kind == "symlink" && _1.size.zero? }
    return ["unsupported capability", /NetBSD|WAPBL|Apple|4.2BSD/] if name.match?(/netbsd.*(?:ea|wapbl)|apple|4[.]2bsd/i)

    nil
  end

  def check_refusal(expected, rc:, err:, diffs:)
    klass, reason = expected
    diffs << "expected #{klass} (#{reason.inspect}), got rc=#{rc}: #{err.strip}" unless
      rc == 1 && err.include?(klass) && reason.match?(err)
  end

  # Text's quoted rendered path uses JSON escapes except for eight-digit
  # Unicode escapes. Consume escape pairs together so a literal backslash
  # followed by U cannot be mistaken for one of those scalar escapes.
  def snapshot_diagnostic_path(err)
    prefix = "fsimg: unsupported UFS snapshot content "
    line = err.lines.find { _1.start_with?(prefix) }
    return nil unless line

    quoted = line.delete_prefix(prefix).strip.gsub(/\\(?:U[0-9a-f]{8}|.)/) do |escape|
      escape.start_with?("\\U") ? JSON.generate([escape[2..].to_i(16)].pack("U"))[1...-1] : escape
    end
    JSON.parse(quoted).b
  end

  def compare_contents(fsimg:, image:, rows:, diffs:, notes:)
    snapshots = rows.values.select { _1.kind == "file" && (_1.flags & 0x200000).positive? }
    files = rows.values.select { _1.kind == "file" && !snapshots.include?(_1) }
    links = rows.values.select { _1.kind == "symlink" }
    snapshots.each do |row|
      out, err, rc = command(fsimg, "x", "-O", "-f", image, row.path)
      # -O rejects --json. Text diagnostics render the driver's message,
      # rather than its status label; the whole-tree check below proves -6.
      unless rc == 1 && out.empty? && snapshot_diagnostic_path(err) == row.path
        diffs << "#{row.path.inspect}: expected named snapshot refusal with no content; rc=#{rc}: #{err.strip}"
      end
    end
    snapshot_parents = snapshots.flat_map { ancestors(_1.path) }.uniq
    # Selecting ordinary entries avoids unreadable snapshot subtrees. A
    # directory containing a snapshot is created only as an ancestor of
    # another selected entry, never selected recursively on its own.
    selected = rows.values.reject { snapshots.include?(_1) || snapshot_parents.include?(_1.path) }
    expected_paths = selected.flat_map { [_1.path] + ancestors(_1.path) }.to_h { [_1, true] }
    expected_tree = rows.select { |path, row| expected_paths.key?(path) && %w[file dir].include?(row.kind) }
    total = files.sum(&:size)
    if total > EXTRACT_LIMIT
      notes << "listing only: #{total} file bytes exceeds #{EXTRACT_LIMIT}"
      return { hashed: 0, targets: 0, extracted: false }
    end

    hashed = 0
    Dir.mktmpdir("fsimg-ufs-") do |directory|
      if snapshots.any?
        refused_output = File.join(directory, "refused")
        Dir.mkdir(refused_output, 0o700)
        out, err, rc = command(fsimg, "x", "--json", "-k", "-E", "-C", refused_output, "-f", image)
        errors = out.each_line.map { JSON.parse(_1) }.select { _1["type"] == "error" }
        refusal = errors.first
        valid_refusal = rc == 1 && errors.size == 1 && refusal["code"] == -6 &&
          refusal["complete"] == false && refusal.fetch("message").include?("snapshot content") &&
          snapshots.any? { _1.path.gsub("\\") { "\\\\" } == refusal["path"].b }
        diffs << "expected incomplete FSIMG_EUNSUPPORTED naming a snapshot: #{out} #{err}" unless valid_refusal
        notes << "#{snapshots.size} snapshot targets refused; ordinary entries extracted separately"
      end
      output = File.join(directory, "tree")
      Dir.mkdir(output, 0o700)
      # -k permits safe-profile skips of special kinds and omitted names;
      # -E permits the private existing empty destination.
      operands = snapshots.empty? ? [] : selected.map(&:path)
      # An empty selection means no ordinary content, not the whole volume.
      if operands.empty? && snapshots.any?
        err, rc = "", 0
      else
        _out, err, rc = command(fsimg, "x", "-k", "-E", "-C", output, "-f", image, *operands)
      end
      diffs << "extraction failed rc=#{rc}: #{err.strip}" unless rc.zero?
      expected_tree.each_value do |row|
        next unless row.kind == "dir"

        path = File.join(output.b, row.path.delete_prefix("/"))
        diffs << "#{row.path.inspect}: directory not extracted" unless File.directory?(path) && !File.symlink?(path)
      end
      files.each do |row|
        path = File.join(output.b, row.path.delete_prefix("/"))
        parent = output.b
        row.path.split("/".b).drop(1)[...-1].each do |component|
          parent = File.join(parent, component)
          raise Error, "extracted ancestor is a symlink: #{parent.inspect}" if File.symlink?(parent)
        end
        if File.file?(path) && !File.symlink?(path)
          compare_field(diffs, path: row.path, field: "SHA-256",
                        actual: Digest::SHA256.file(path).hexdigest, expected: row.content)
          hashed += 1
        else
          diffs << "#{row.path.inspect}: regular file not extracted"
        end
      end
      Find.find(output.b) do |path|
        next if path == output.b

        relative = "/".b + path.delete_prefix(output.b + "/".b)
        diffs << "unexpected extracted name or special kind: #{relative.inspect}" unless expected_tree.key?(relative)
        kind = File.lstat(path).ftype
        diffs << "forbidden extracted kind #{kind}: #{relative.inspect}" unless %w[file directory].include?(kind)
      end
    end
    links.each do |row|
      out, err, rc = command(fsimg, "x", "-O", "-f", image, row.path)
      diffs << "#{row.path.inspect}: target read failed rc=#{rc}: #{err.strip}" unless rc.zero?
      compare_field(diffs, path: row.path, field: "link target", actual: out.b,
                    expected: row.content.delete_prefix("-> ").undump.b)
    end
    { hashed:, targets: links.size, extracted: true }
  end

  def ancestors(path)
    components = path.split("/".b).drop(1)[...-1]
    components.each_with_object([]) do |component, parents|
      parents << (parents.last || "".b) + "/".b + component
    end
  end

  # This is the per-fixture error boundary: record malformed evidence and
  # continue, so one damaged fixture does not hide the remaining comparisons.
  def compare_fixture(fsimg:, directory:)
    name = File.basename(directory)
    image = File.join(directory, "image.ufs")
    manifest_path = File.join(directory, "manifest.txt")
    rows = File.file?(manifest_path) ? manifest(manifest_path) : {}
    versions_path = File.join(directory, "versions.txt")
    producer = File.file?(versions_path) ? File.read(versions_path).strip : "versions.txt absent"

    diffs = []
    notes = []
    puts JSON.generate(fixture: name, producer_tools: producer)
    out, err, rc = command(fsimg, "t", "--json", "-f", image)
    records = out.each_line.map { JSON.parse(_1) }
    stack = records.find { _1["type"] == "stack" }&.fetch("stack")
    listed = records.select { _1["type"] == "entry" }
    summaries = records.select { _1["type"] == "summary" }
    errors = records.select { _1["type"] == "error" }
    diagnostics = errors.map { "#{_1.fetch('status')}: #{_1.fetch('message')}" }.join("\n")
    err = err + diagnostics
    if rc.zero? && (summaries.size != 1 || summaries.first["complete"] != true || errors.any?)
      diffs << "listing success without one complete summary"
    end

    expected = expected_refusal(name, rows)
    if expected
      check_refusal(expected, rc:, err:, diffs:)
      return { name:, result: diffs.empty? ? "refused" : "FAIL", entries: listed.size, diffs: }
    end
    diffs << "listing failed rc=#{rc}: #{err.strip}" unless rc.zero?
    unless File.file?(manifest_path)
      return { name:, result: diffs.empty? ? "SKIP" : "FAIL", entries: listed.size,
               notes: ["no manifest.txt; listing exercised, comparison and extraction skipped"], diffs: }
    end

    omitted = rows.reject { |path, _| portable?(path) }
    rows = rows.reject { |path, _| omitted.key?(path) }
    if omitted.any?
      notes << "portable profile omits #{omitted.size} names"
      # JSON reports omissions in its summary; the text renderer warns.
      _text, warning, text_rc = command(fsimg, "t", "-f", image)
      diffs << "omitted names without warning: #{warning.inspect}" unless
        text_rc.zero? && warning.match?(/names? outside the profile.*omitted/)
      diffs << "JSON summary does not count omitted names" unless
        summaries.size == 1 && Integer(summaries.first.fetch("omitted_entries")).positive?
    end
    entries = listed.to_h { [_1.fetch("path").b, _1] }
    diffs << "duplicate listing paths" unless entries.size == listed.size
    (rows.keys - entries.keys).each { diffs << "missing listing name: #{_1.inspect}" }
    (entries.keys - rows.keys).each { diffs << "extra listing name: #{_1.inspect}" }
    compare_metadata(rows:, entries:, ufs1: stack == "ufs1", diffs:, notes:, capture_seconds: capture_seconds(directory))
    content = compare_contents(fsimg:, image:, rows:, diffs:, notes:)
    { name:, result: diffs.empty? ? "pass" : "FAIL", stack:, entries: listed.size,
      manifest: rows.size, diffs:, notes:, **content }
  rescue Error, JSON::ParserError, ArgumentError, KeyError, SystemCallError => e
    { name:, result: "FAIL", diffs: ["#{e.class}: #{e.message}"] }
  end

  def run(fsimg:, corpus:)
    version, err, rc = command(fsimg, "-V")
    raise Error, "fsimg -V failed: #{err}" unless rc.zero?

    puts JSON.generate(tools: { fsimg: version.strip, ruby: RUBY_DESCRIPTION,
                                host: RUBY_PLATFORM, sha256: "Ruby Digest::SHA256" }, corpus:)
    directories = Dir.glob(File.join(corpus, "*", "image.ufs")).sort.map { File.dirname(_1) }
    specimens = Dir.glob(File.join(corpus, "e8-specimens", "*.img")).sort
    if directories.empty? && specimens.empty?
      puts "SKIP: no fixture-name/image.ufs inputs"
      return 77
    end
    results = directories.map do |directory|
      compare_fixture(fsimg:, directory:).tap { puts JSON.generate(_1); $stdout.flush }
    end
    specimens.each do |image|
      result = { name: "e8-specimens/#{File.basename(image)}", result: "SKIP",
                 notes: ["release specimen has no kernel-mount manifest; comparison and extraction skipped"] }
      results << result
      puts JSON.generate(result)
    end
    summary = { fixtures: results.size, results: results.map { _1.fetch(:result) }.tally,
                entries: results.sum { _1.fetch(:entries, 0) },
                hashed: results.sum { _1.fetch(:hashed, 0) },
                targets: results.sum { _1.fetch(:targets, 0) },
                differences: results.sum { _1.fetch(:diffs, []).size } }
    puts JSON.generate(summary:)
    return 1 if results.any? { _1[:result] == "FAIL" }

    results.all? { _1[:result] == "SKIP" } ? 77 : 0
  end
end

if $PROGRAM_NAME == __FILE__
  abort "usage: ufs-integration.rb FSIMG CORPUS" unless ARGV.size == 2
  exit UfsIntegration.run(fsimg: File.expand_path(ARGV[0]), corpus: File.expand_path(ARGV[1]))
end
