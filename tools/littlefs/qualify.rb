#!/usr/bin/env ruby
# frozen_string_literal: true

# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

# Qualify littlefs volumes against releases of the reference implementation:
#
#   qualify.rb [--block-sizes LIST] [--keep DIR] SOURCE LFSREF...
#
# Each LFSREF is a program build.sh made, one per release. SOURCE is one of:
#
#   --fsimg BIN      volumes fsimg creates from the source tree below, without
#                    inline files and with the largest every device allows,
#                    at each disk version and with each fill byte
#   --reference BIN  volumes a release itself creates, which checks the
#                    matrix rather than a writer; take the oldest release,
#                    since later ones write a disk version it cannot read
#   --images DIR     the volumes DIR/NAME.img, each with DIR/NAME.ls, the
#                    listing it must have in the form of lfsref's ls
#
#   --block-sizes    comma-separated; every power of two from 512 to 4194304
#                    by default. Not used with --images
#   --keep DIR       leave the created volumes and listings in the new
#                    directory DIR, in the form --images reads
#
# The source tree holds files on each side of a block's size, awkward names,
# nested directories, a directory of every name of one to eight letters "a"
# and "b" (six with --reference), so that names and their prefixes lie in
# different pairs at any block size, and from a block size of 16384 on a directory of 253 entries,
# the most the writer puts in one pair.
#
# lfsdump.rb must find each volume clean and list what it must hold. Then, for
# each release and each device configuration:
#
#   read    the release mounts the volume on a read-only device, lists exactly
#           that, and opens each file by its path
#   cycle   it appends to a file, creates files, among them one in each of the
#           two widest directories, renames and removes some, unmounts, mounts
#           again and lists the changed tree
#   reread  it does what read does, in a new process, on the changed volume
#   dump    lfsdump.rb finds the changed volume clean with the same listing
#
# A configuration whose cache is smaller than the volume's largest inline file
# is skipped, as is a volume of a later disk version than the release's own.
# One line is printed for each run. The exit status is 0 when no check failed.
require "digest"
require "fileutils"
require "open3"
require "optparse"
require "tmpdir"
require_relative "lfsdump"

module LfsQualify
  class Error < StandardError; end

  BLOCK_SIZES = (9..22).map { 1 << _1 }.freeze
  # The writer fills a pair to at most this many entries, which needs a
  # block of FULL_BLOCK_SIZE bytes or more.
  FULL_ENTRIES = 253
  FULL_BLOCK_SIZE = 16_384
  FREE_BLOCKS = 32
  # Disk version and fill byte of the volumes fsimg creates.
  WRITER_PROFILES = [%w[2.0 0x00], %w[2.1 0x00], %w[2.0 0xff], %w[2.1 0xff]].freeze
  # The smallest cache among the configurations bounds the inline files.
  INLINE_MAX = 64
  # The longest name of the directory of prefixes: 510 names of up to eight
  # letters, which a writer must spread over pairs at any block size, and 126
  # of up to six. A release itself puts more than 253 entries in a pair of a
  # large block, and releases before 2.5 then program bytes that are not
  # erased, on their own volumes as well.
  WRITER_LETTERS = 8
  REFERENCE_LETTERS = 6
  CYCLE_DIR = "/qualify"
  APPENDED_BYTES = 700
  APPENDED_SEED = 77

  # A device: program and cache size, and the cycles before a pair moves. The
  # program size stays below 1024, since release 2.0 records a wrong length
  # for the padding of a larger one and its own pairs then look torn.
  Device = Data.define(:program, :cache, :cycles) do
    def options = ["-p", program, "-C", cache, "-y", cycles].map(&:to_s)
    def to_s = "program #{program} cache #{cache} cycles #{cycles}"
  end
  DEVICES = [Device.new(program: 16, cache: 64, cycles: 500), Device.new(program: 256, cache: 256, cycles: 500),
             Device.new(program: 512, cache: 512, cycles: 500)].freeze

  # A release's program and what its -V line says.
  Release = Data.define(:program, :name, :disk_minor) do
    def self.probe(program)
      out, status = Open3.capture2(program, "-V")
      match = /\Alittlefs (\S+) disk 2\.(\d+) /.match(out)
      raise Error, "#{program} is not lfsref" unless status.success? && match

      new(program:, name: match[1], disk_minor: match[2].to_i)
    end
  end

  # A volume to qualify and the listing lines it must have.
  Volume = Data.define(:name, :image, :lines)

  # What the qualification needs to know of a volume, read by lfsdump.rb.
  # CONTENT is what the append target holds.
  Facts = Data.define(:block_size, :block_count, :disk_minor, :largest_inline, :items, :target, :content)

  # A source file's content is lfsref's pattern for its seed.
  SourceFile = Data.define(:path, :size, :seed) do
    def content = LfsQualify.pattern(size, seed)
    def line = LfsQualify.file_line(path, content)
  end

  # A source tree. Directories precede what they hold.
  Tree = Data.define(:directories, :files) do
    def lines = directories.map { "d - - #{LfsDump.escape(_1)}" } + files.map(&:line)
  end

  # The changes of a cycle: the commands, and the lines the tree then has.
  Cycle = Data.define(:commands, :lines)

  module_function

  # The content lfsref's put writes for SIZE and SEED.
  def pattern(size, seed) =
    Array.new(size.ceildiv(4)) { (seed * 0x9e3779b1 + _1) & 0xffffffff }.pack("V*").byteslice(0, size)

  def file_line(path, content) = "f #{content.bytesize} #{Digest::SHA256.hexdigest(content)} #{LfsDump.escape(path)}"

  def source_tree(block_size, letters:)
    sizes = [0, 1, 60, block_size / 8, block_size - 1, block_size, block_size + 1, 2 * block_size + 9]
    sized = sizes.uniq.map { |size| ["/sizes/file-#{size}", size] }
    named = ["/names/sp ace", "/names/back\\slash", "/names/\xC3\xA9", "/names/#{'n' * 255}"].map { [_1.b, 20] }
    nested = [["/nest/one/two/three/deep", 33], ["/nest/one/file", 100]]
    prefixes = (1..letters).flat_map { %w[a b].repeated_permutation(_1).map(&:join) }.map { ["/prefixes/#{_1}", 0] }
    directories = %w[/empty /names /nest /nest/one /nest/one/two /nest/one/two/three /prefixes /sizes]
    full = []
    if block_size >= FULL_BLOCK_SIZE
      directories += ["/full"]
      full = Array.new(FULL_ENTRIES) { [format("/full/%04d", _1), 0] }
    end
    files = [["/top", 10], *sized, *named, *nested, *prefixes, *full]
    Tree.new(directories:, files: files.each_with_index.map { |(path, size), i| SourceFile.new(path:, size:, seed: i) })
  end

  # Runs a program and returns its output; an Error quotes its messages.
  def run(program, *arguments)
    out, err, status = Open3.capture3(program, *arguments.map(&:to_s), binmode: true)
    return out if status.success?

    how = status.signaled? ? "signal #{status.termsig}" : "status #{status.exitstatus}"
    raise Error, "#{File.basename(program)} ended with #{how}: #{err.strip[0, 300]}"
  end

  # Room for the reference's half-full pairs, the data and later changes.
  def reference_block_count(block_size) = 80 + (1 << 17) / block_size

  # Each volume of SOURCE is made in DIR when its turn comes, and yielded.
  def each_reference_volume(program, block_sizes:, dir:)
    block_sizes.each do |block_size|
      tree = source_tree(block_size, letters: REFERENCE_LETTERS)
      name = "reference-#{block_size}"
      image = File.join(dir, "#{name}.img")
      puts_and_mkdirs = tree.directories.flat_map { ["mkdir", _1] } +
                        tree.files.flat_map { ["put", _1.path, _1.size, _1.seed] }
      run(program, "-b", block_size, "-c", reference_block_count(block_size), image, "format", "mount",
          *puts_and_mkdirs)
      yield Volume.new(name:, image:, lines: tree.lines)
    end
  end

  def each_fsimg_volume(fsimg, block_sizes:, dir:)
    block_sizes.each do |block_size|
      tree = source_tree(block_size, letters: WRITER_LETTERS)
      Dir.mktmpdir("tree-", dir) do |root|
        make_tree(tree, root)
        [0, [INLINE_MAX, block_size / 8].min].product(WRITER_PROFILES).each do |inline, (version, fill)|
          name = "fsimg-#{block_size}-inline-#{inline}-disk-#{version}-fill-#{fill}"
          image = File.join(dir, "#{name}.img")
          run(fsimg, "c", "-F", "littlefs", "-o", "cluster=#{block_size}", "-o", "inline=#{inline}",
              "-o", "version=#{version}", "-o", "fill=#{fill}",
              "--free-space=#{FREE_BLOCKS * block_size}", "-f", image, "-C", root, ".")
          yield Volume.new(name:, image:, lines: tree.lines)
        end
      end
    end
  end

  def make_tree(tree, root)
    tree.directories.each { Dir.mkdir(File.join(root, _1)) }
    tree.files.each { File.binwrite(File.join(root, _1.path), _1.content) }
  end

  def each_stored_volume(dir)
    images = Dir.glob("*.img", base: dir).sort
    raise Error, "#{dir} holds no .img file" if images.empty?

    images.each do |file|
      name = File.basename(file, ".img")
      lines = File.binread(File.join(dir, "#{name}.ls")).lines(chomp: true)
      yield Volume.new(name:, image: File.join(dir, file), lines:)
    end
  end

  # The differences between two listings, nil when they agree. Their order is
  # lfsdump's to check.
  def find_difference(expected, actual)
    missing = expected - actual
    extra = actual - expected
    return if missing.empty? && extra.empty? && expected.size == actual.size

    samples = (missing.map { "-#{_1}" } + extra.map { "+#{_1}" }).first(4).join(", ")
    "#{missing.size} missing, #{extra.size} extra: #{samples}"
  end

  def require_equal(what, expected, actual)
    difference = find_difference(expected, actual)
    raise Error, "#{what}: #{difference}" if difference
  end

  # Checks IMAGE with lfsdump.rb and returns its facts.
  def dump(what, image, lines)
    LfsDump.open(image) do |volume|
      volume.examine
      unless volume.verdict == "clean"
        findings = (volume.problems + volume.reasons).first(3).join("; ")
        raise Error, "#{what}: lfsdump says #{volume.verdict}: #{findings}"
      end

      require_equal("#{what}: lfsdump's listing", lines, volume.items.map(&:line))
      facts(volume)
    end
  rescue LfsDump::Error => e
    raise Error, "#{what}: lfsdump: #{e.message}"
  end

  def facts(volume)
    items = volume.items
    target = items.find { !_1.entry.directory? && _1.entry.structure.size.positive? }
    content = "".b
    volume.each_content(target.entry) { content << _1 } if target
    inline = items.filter_map { _1.entry.structure.size if _1.entry.structure.is_a?(LfsDump::Inline) }
    configuration = volume.configuration
    Facts.new(block_size: configuration.block_size, block_count: configuration.block_count,
              disk_minor: configuration.minor, largest_inline: inline.max || 0, items:, target:, content:)
  end

  # Appends to the first file with content, moves the last one to another
  # directory, removes the largest of the rest, and creates files.
  def cycle(facts, lines)
    files = facts.items.reject { _1.entry.directory? } - [facts.target]
    moved = files.last
    victim = (files - [moved]).max_by { _1.entry.structure.size }
    raise Error, "the volume needs three files, one of them not empty" unless facts.target && victim
    raise Error, "the volume already has #{CYCLE_DIR}" if facts.items.any? { _1.path == CYCLE_DIR }

    grown = facts.content + pattern(APPENDED_BYTES, APPENDED_SEED)
    created = widest_directories(facts.items).map { SourceFile.new(path: "#{_1}/bab-new".b, size: 30, seed: 5) } +
              [SourceFile.new(path: "#{CYCLE_DIR}/new", size: 5000, seed: 6)]
    changed = [facts.target, moved, victim].map(&:line)
    Cycle.new(
      commands: ["mkdir", CYCLE_DIR, "append", facts.target.path, APPENDED_BYTES, APPENDED_SEED,
                 "rm", victim.path, *created.flat_map { ["put", _1.path, _1.size, _1.seed] },
                 "mv", moved.path, "#{CYCLE_DIR}/moved", "put", "#{CYCLE_DIR}/gone", 9, 9, "rm", "#{CYCLE_DIR}/gone"],
      lines: lines - changed + created.map(&:line) +
             ["d - - #{CYCLE_DIR}", file_line(facts.target.path, grown),
              moved.with(path: "#{CYCLE_DIR}/moved").line]
    )
  end

  # The paths of the two directories with the most entries.
  def widest_directories(items) =
    items.map { _1.path.rpartition("/").first }.tally.reject { |path, _| path.empty? }
         .max_by(2) { |path, count| [count, path] }.map(&:first)

  # The command that opens each file of LINES by its path, and the lines it
  # must print. A path is read back from its escaped form.
  def open_each(lines)
    files = lines.select { _1.start_with?("f ") }
    [files.flat_map { ["file", _1.split.last.gsub(/\\x(\h\h)/) { $1.hex.chr }] }, files]
  end

  # Mounts IMAGE on a read-only device, lists it and opens each file.
  def read(what, release, options, image, lines)
    commands, files = open_each(lines)
    out = run(release.program, *options, "-n", image, "mount", "ls", *commands).lines(chomp: true)
    require_equal("#{what}: listing", lines, out.first(lines.size))
    require_equal("#{what}: files by path", files, out.drop(lines.size))
  end

  # Why a release or a device cannot take the volume, nil when it can.
  def find_skip(facts, release, device)
    return "disk version 2.#{facts.disk_minor}" if facts.disk_minor > release.disk_minor

    "inline file of #{facts.largest_inline} bytes" if facts.largest_inline > device.cache
  end

  # Runs the checks for one volume, release and device. An Error names the one
  # that failed.
  def qualify(volume, facts, release:, device:, dir:)
    options = ["-b", facts.block_size, "-c", facts.block_count, *device.options]
    changes = cycle(facts, volume.lines)
    after = File.join(dir, "after.img")
    read("read", release, options, volume.image, volume.lines)
    listed = run(release.program, *options, "-o", after, volume.image, "mount", *changes.commands, "remount", "ls")
    require_equal("cycle", changes.lines, listed.lines(chomp: true))
    read("reread", release, options, after, changes.lines)
    dump("dump", after, changes.lines)
  ensure
    FileUtils.rm_f(after)
  end

  # Qualifies one volume under every release and device; returns the outcomes.
  def qualify_volume(volume, releases, dir)
    facts = dump("volume", volume.image, volume.lines)
    releases.product(DEVICES).map do |release, device|
      skip = find_skip(facts, release, device)
      outcome = skip ? "skip: #{skip}" : attempt { qualify(volume, facts, release:, device:, dir:) }
      puts "#{volume.name}: #{release.name} #{device}: #{outcome}"
      outcome[/\A\w+/]
    end
  rescue Error => e
    puts "#{volume.name}: FAIL #{e.message}"
    ["FAIL"]
  end

  def attempt
    yield
    "pass"
  rescue Error => e
    "FAIL #{e.message}"
  end

  Options = Data.define(:block_sizes, :keep, :fsimg, :reference, :images)

  def parse_options(arguments)
    values = { block_sizes: BLOCK_SIZES, keep: nil, fsimg: nil, reference: nil, images: nil }
    parser = OptionParser.new("usage: qualify.rb [--block-sizes LIST] [--keep DIR] " \
                              "(--fsimg BIN | --reference BIN | --images DIR) LFSREF...") do |options|
      options.on("--block-sizes LIST", Array) { |list| values[:block_sizes] = list.map { Integer(_1) } }
      options.on("--keep DIR") { values[:keep] = _1 }
      options.on("--fsimg BIN") { values[:fsimg] = File.expand_path(_1) }
      options.on("--reference BIN") { values[:reference] = File.expand_path(_1) }
      options.on("--images DIR") { values[:images] = _1 }
    end
    programs = parser.parse(arguments)
    one_source = values.values_at(:fsimg, :reference, :images).compact.one?
    raise OptionParser::ParseError, parser.banner unless one_source && programs.any?

    [Options.new(**values), programs.map { File.expand_path(_1) }]
  end

  # Yields each volume of the chosen source. One that was created is removed
  # after its turn unless it is kept.
  def each_volume(options, dir, &)
    return each_stored_volume(options.images, &) if options.images

    dispose = lambda do |volume|
      yield volume
      if options.keep
        File.binwrite(File.join(dir, "#{volume.name}.ls"), volume.lines.map { "#{_1}\n" }.join)
      else
        File.unlink(volume.image)
      end
    end
    block_sizes = options.block_sizes
    return each_fsimg_volume(options.fsimg, block_sizes:, dir:, &dispose) if options.fsimg

    each_reference_volume(options.reference, block_sizes:, dir:, &dispose)
  end

  def main(arguments)
    options, programs = parse_options(arguments)
    releases = programs.map { Release.probe(_1) }
    Dir.mkdir(options.keep) if options.keep
    outcomes = Dir.mktmpdir("qualify-") do |work|
      results = []
      each_volume(options, options.keep || work) { results.concat(qualify_volume(_1, releases, work)) }
      results.tally
    end
    puts "total: #{outcomes.fetch('pass', 0)} passed, #{outcomes.fetch('FAIL', 0)} failed, " \
         "#{outcomes.fetch('skip', 0)} skipped"
    outcomes.key?("FAIL") || !outcomes.key?("pass") ? 1 : 0
  rescue Error, ArgumentError, OptionParser::ParseError, SystemCallError => e
    warn "qualify: #{e.message}"
    2
  end
end

exit LfsQualify.main(ARGV) if $PROGRAM_NAME == __FILE__
