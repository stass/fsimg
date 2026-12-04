#!/usr/bin/env ruby
# frozen_string_literal: true

# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

# Qualify one UFS2 image that fsimg wrote from a source tree, on the FreeBSD
# host, against the host's own fsck_ffs and kernel (docs/ufs-plan.md stage 7,
# docs/ufs-research.md "fsimg writer output"):
#
#   qualify.rb [-p INDEX] NAME IMAGE TREE
#
# IMAGE is the image as fsimg wrote it, a bare volume or, with -p, a GPT
# disk whose partition INDEX holds the volume. TREE is the source tree whose
# entries the image must hold. $FSIMG names the fsimg binary. The record is
# written to $FSIMG_UFS_QUALIFY/NAME, never overwriting; it is built in
# NAME.tmp-PID and renamed last, and holds no image:
#
#   result.txt       one line per check, "CHECK pass" or "CHECK FAIL"
#   versions.txt     the host and its UFS tools, and fsimg -V
#   sha256.txt       SHA-256 of IMAGE and of the image after the cycle
#   fsck-before.txt  fsck_ffs -n -f on the volume as written
#   source.txt       the manifest of TREE (format below)
#   ro.txt           the manifest of a read-only kernel mount of the volume
#   ro-compare.txt   the differences between the two, empty when they agree
#   md-ro.txt        the read-only md.sh run's steps and output ($RUN, $MD
#                    stand for the run directory and unit)
#   md-rw.txt        the read-write md.sh run's
#   rw.txt           the manifest of the read-write mount after the changes
#   rw-compare.txt   the differences from the expected contents
#   fsck-after.txt   fsck_ffs -n -f on the volume after the read-write cycle
#   fsimg-W.txt      fsimg W on the image after the cycle
#   fsimg-t.txt      fsimg t on the image after the cycle
#
# The checks, in order. The first that fails ends the run and the rest are
# "skipped": the kernel mounts the volume only after fsck_ffs passed it, as
# a malformed image can crash the shared host, and mounts it read-write
# only after the read-only mount showed exactly the source tree, so the
# root step's paths are plain files beneath plain directories.
#
#   fsck-before  fsck_ffs -n -f exits 0 and prints nothing beyond its
#                headings (the not-a-disk prompt, the volume, the last
#                mount point, phases 1 to 5) and the summary line; for a
#                GPT disk both GPT headers and entry arrays pass their CRCs
#                and agree on the partition, which is copied out for fsck
#   ro-mount     md.sh mounts the volume read-only and records it
#   ro-compare   the read-only mount lists exactly TREE's entries, with the
#                same kind, permissions, owner, group, size, modification
#                time, link count, SHA-256 and link target, the root being
#                fsimg's own (mode 0755, owner and group 0, the volume's
#                creation time, which is not compared); directory sizes
#                and link counts differ by filesystem and are left out, a
#                directory's link count is checked to be 2 plus its
#                subdirectories instead, and every entry's file flags are 0
#                (fsimg carries none)
#   rw-mount     md.sh mounts it read-write with nosymfollow and, as root,
#                removes the largest file, appends to the first other one
#                (of the files with one link and a path that needs no
#                quoting), creates ./qualify with files written, appended
#                to and removed, records the mount and unmounts
#   rw-cycle     the read-write record holds exactly the expected contents
#   fsck-after   as fsck-before, on the volume after the cycle
#   fsimg-W      fsimg W exits 0 on the image after the cycle
#   fsimg-t      fsimg t exits 0 and lists exactly the paths of rw.txt but
#                the root
#
# A manifest line is tab-separated: path ("." or "./NAME..."), kind
# (f d l p c b s, as find -printf %y), permission bits in octal, uid, gid,
# size, modification time as SEC.NSEC, link count, SHA-256 of a regular
# file or "-", and link target or "-". qualify-linux.sh prints the same
# lines from a Linux kernel mount, so ro.txt and its output compare with
# diff. Paths must not hold a tab or a newline; the changes refer to files
# whose paths use only letters, digits and "._-/".
#
# An interrupt stops the run, md.sh releasing its unit first, and leaves no
# record. Example:
#
#   FSIMG=~/fsimg/fsimg FSIMG_UFS_QUALIFY=~/ufs-qualify \
#       ruby qualify.rb small small.img small-tree
require "digest"
require "fileutils"
require "zlib"
require_relative "capture"

module UfsQualify
  Error = UfsCapture::Error

  NAME_PATTERN = /\A[\w.+-]+\z/
  SAFE_PATH = %r{\A\./[A-Za-z0-9._/-]+\z}
  KIND_LETTERS = { "file" => "f", "directory" => "d", "link" => "l", "fifo" => "p",
                   "characterSpecial" => "c", "blockSpecial" => "b", "socket" => "s" }.freeze
  RECORD_KINDS = { 0o010000 => "p", 0o020000 => "c", 0o040000 => "d", 0o060000 => "b",
                   0o100000 => "f", 0o120000 => "l", 0o140000 => "s" }.freeze
  # fsck_ffs's headings: the not-a-disk prompt for a file, the volume, the
  # last mount point and the five phases of a check that finds nothing.
  FSCK_NOISE = [/\A\z/, /\A\S+ IS NOT A DISK DEVICE\z/, /\ACONTINUE\? yes\z/, /\A\*\* \S+ \(NO WRITE\)\z/,
                /\A\*\* Last Mounted on /, /\A\*\* Phase [1-5] - [A-Z][a-z]+( [A-Za-z]+)*\z/].freeze
  FSCK_SUMMARY = /\A\d+ files, \d+ used, \d+ free \(\d+ frags, \d+ blocks, [\d.]+% fragmentation\)\z/
  CHUNK = 1 << 20
  GPT_SECTOR = 512
  GPT_ENTRIES_MAX = 1 << 20
  # fsimg makes the root directory itself rather than importing the source
  # directory's metadata: mode 0755, owner and group 0.
  ROOT = { perm: 0o755, uid: 0, gid: 0 }.freeze

  # The read-write cycle's own files under ./qualify, as the root step
  # leaves them.
  APPENDED = "fsimg qualify append\n"
  NEW_TEXT = "fsimg qualify new\n#{APPENDED}".freeze
  BLOCKS_MAX = 256 * 1024
  CYCLE_DIR = "./qualify"

  # One manifest entry. size and nlink are nil where a comparison leaves
  # them out; flags, the file flags, only an md.sh record has.
  Entry = Data.define(:path, :kind, :perm, :uid, :gid, :size, :mtime, :nlink, :sum, :target, :flags) do
    def line = [path, kind, format("%o", perm), uid, gid, size || "-", mtime, nlink || "-", sum || "-",
                target || "-"].join("\t")

    def dir? = kind == "d"

    # The entry as compared with a source tree: no directory size or count,
    # and no time for the root, which takes the volume's creation time.
    def portable
      entry = dir? ? with(size: nil, nlink: nil) : self
      path == "." ? entry.with(mtime: "-") : entry
    end

    def contents = Contents.new(kind:, size: dir? ? nil : size, sum:, target:)
  end

  # What an entry holds, which the read-write cycle checks.
  Contents = Data.define(:kind, :size, :sum, :target) do
    def line(path) = [path, kind, size || "-", sum || "-", target || "-"].join("\t")
  end

  # The read-write cycle's victim and append target, either possibly nil.
  Cycle = Data.define(:victim, :target)

  # A run's settings and record directory.
  Run = Data.define(:name, :image, :tree, :part, :fsimg, :root) do
    def dir = File.join(root, name)
    def tmp_dir = "#{dir}.tmp-#{Process.pid}"
  end

  module_function

  # The time as SEC.NSEC, the form find -printf %T@ gives to nine places.
  def time_text(time) = format("%d.%09d", time.to_i, time.nsec)

  # TREE's manifest from lstat, in byte order of path.
  def source_entries(tree)
    # Names are bytes, as in an md.sh record, so the manifests compare.
    paths = Dir.glob("**/*", File::FNM_DOTMATCH, base: tree).reject { File.basename(_1) == "." }.map(&:b)
    root = source_entry(tree, ".").with(**ROOT)
    entries = [root].concat(paths.sort.map { source_entry(tree, "./#{_1}") })
    raise Error, "the tree already has #{CYCLE_DIR}" if entries.any? { _1.path == CYCLE_DIR }

    entries
  end

  def source_entry(tree, path)
    raise Error, "#{path.dump} holds a tab or newline" if path.match?(/[\t\n]/)

    full = File.join(tree, path)
    st = File.lstat(full)
    kind = KIND_LETTERS.fetch(st.ftype)
    Entry.new(path:, kind:, perm: st.mode & 0o7777, uid: st.uid, gid: st.gid, size: st.size,
              mtime: time_text(st.mtime), nlink: st.nlink,
              sum: kind == "f" ? Digest::SHA256.file(full).hexdigest : nil,
              target: kind == "l" ? File.readlink(full).b : nil, flags: nil)
  end

  # An md.sh record (UfsCapture::Entry values) as manifest entries, in byte
  # order of path as source.txt and qualify-linux.sh's output are.
  def record_entries(path)
    UfsCapture.parse_record(File.binread(path)).map do |e|
      Entry.new(path: e.path == "/" ? "." : ".#{e.path}", kind: RECORD_KINDS.fetch(e.mode & 0o170000, "?"),
                perm: e.mode & 0o7777, uid: e.uid, gid: e.gid, size: e.size,
                mtime: format("%d.%09d", e.mtime.div(1_000_000_000), e.mtime % 1_000_000_000),
                nlink: e.nlink, sum: e.sum.empty? ? nil : e.sum, target: e.target.empty? ? nil : e.target,
                flags: e.flags)
    end.sort_by(&:path)
  end

  def manifest_text(entries) = entries.map { "#{_1.line}\n" }.join

  # "- LINE" for a line only the expected side has, "+ LINE" for one only
  # the actual side has.
  def difference(expected, actual) =
    (expected - actual).map { "- #{_1}\n" }.join + (actual - expected).map { "+ #{_1}\n" }.join

  # A directory's link count against its subdirectories, and any flags.
  def image_rules(entries)
    dirs = entries.select(&:dir?)
    subdirs = dirs.reject { _1.path == "." }.map { File.dirname(_1.path) }.tally
    counts = dirs.filter_map do |dir|
      want = 2 + subdirs.fetch(dir.path, 0)
      "#{dir.path}: link count #{dir.nlink}, expected #{want}\n" unless dir.nlink == want
    end
    flags = entries.filter_map { "#{_1.path}: file flags 0x#{_1.flags.to_s(16)}\n" unless _1.flags.zero? }
    (counts + flags).join
  end

  # The read-write mount removes the largest file and appends to the first
  # other one, which exercises the writer's allocation maps and fragment
  # tails; both have one link and a path that needs no quoting in the root
  # step. ./qualify/blocks takes as many zero bytes as the removed file
  # freed, up to BLOCKS_MAX, so the cycle fits a volume that fsimg sized to
  # its tree.
  def cycle_plan(entries)
    files = entries.select { _1.kind == "f" && _1.nlink == 1 && SAFE_PATH.match?(_1.path) }
    victim = files.max_by { [_1.size, _1.path] }
    Cycle.new(victim:, target: files.find { _1 != victim })
  end

  def blocks_bytes(cycle) = [cycle.victim&.size || 0, BLOCKS_MAX].min

  # FreeBSD head refuses -c 0.
  def blocks_command(bytes) =
    bytes.zero? ? ": >#{CYCLE_DIR}/blocks" : "head -c #{bytes} /dev/zero >#{CYCLE_DIR}/blocks"

  # The root step's shell text. It runs only once the read-only mount has
  # shown the source tree, so the paths it names are plain files beneath
  # plain directories, and the mount does not follow symbolic links.
  def cycle_script(cycle)
    [cycle.victim && "rm -- #{cycle.victim.path}",
     cycle.target && "printf 'fsimg qualify append\\n' >>#{cycle.target.path}",
     "mkdir #{CYCLE_DIR}",
     "printf 'fsimg qualify new\\n' >#{CYCLE_DIR}/new",
     blocks_command(blocks_bytes(cycle)),
     "printf 'gone\\n' >#{CYCLE_DIR}/gone",
     "printf 'fsimg qualify append\\n' >>#{CYCLE_DIR}/new",
     "rm -- #{CYCLE_DIR}/gone"].compact.join("; ")
  end

  # The contents the read-write mount must show, path => Contents.
  def cycle_expected(tree, ro, cycle)
    file = lambda { |text|
      Contents.new(kind: "f", size: text.bytesize, sum: Digest::SHA256.hexdigest(text), target: nil)
    }
    expected = ro.to_h { [_1.path, _1.contents] }
    expected.delete(cycle.victim.path) if cycle.victim
    if (target = cycle.target)
      digest = Digest::SHA256.file(File.join(tree, target.path)).update(APPENDED)
      expected[target.path] = Contents.new(kind: "f", size: target.size + APPENDED.bytesize, sum: digest.hexdigest,
                                           target: nil)
    end
    expected.merge(CYCLE_DIR => Contents.new(kind: "d", size: nil, sum: nil, target: nil),
                   "#{CYCLE_DIR}/new" => file.(NEW_TEXT),
                   "#{CYCLE_DIR}/blocks" => file.("\0" * blocks_bytes(cycle)))
  end

  def contents_lines(map) = map.sort_by(&:first).map { |path, contents| contents.line(path) }

  # LENGTH bytes of F at OFFSET, or an Error naming WHAT.
  def read_exact(f, length, offset, what)
    bytes = f.pread(length, offset)
    raise Error, "short #{what}" unless bytes.bytesize == length

    bytes
  rescue EOFError, RangeError, SystemCallError
    raise Error, "cannot read #{what}"
  end

  # A GPT header at LBA and its entry array, both checked against their
  # CRCs: [header, entries].
  def gpt_header(f, lba)
    header = read_exact(f, GPT_SECTOR, lba * GPT_SECTOR, "GPT header at LBA #{lba}")
    raise Error, "no GPT header at LBA #{lba}" unless header.start_with?("EFI PART")

    size, crc = header.unpack("@12L<L<")
    raise Error, "bad GPT header size #{size}" unless (92..GPT_SECTOR).cover?(size)
    zeroed = header[0, size].dup.tap { _1[16, 4] = "\0" * 4 }
    raise Error, "GPT header CRC mismatch at LBA #{lba}" unless crc == Zlib.crc32(zeroed)

    entries_lba, count, entry_size, entries_crc = header.unpack("@72Q<L<L<L<")
    unless entry_size >= 128 && (entry_size % 8).zero? && count * entry_size <= GPT_ENTRIES_MAX
      raise Error, "bad GPT entry array at LBA #{lba}"
    end

    entries = read_exact(f, count * entry_size, entries_lba * GPT_SECTOR, "GPT entries at LBA #{entries_lba}")
    raise Error, "GPT entry CRC mismatch at LBA #{entries_lba}" unless entries_crc == Zlib.crc32(entries)

    [header, entries]
  end

  # The GPT partition INDEX of IMAGE as [offset, length] in bytes. md(4)
  # units have 512-byte sectors, so only such a GPT can be mounted. Both
  # headers and arrays must pass their CRCs and agree on the partition, so
  # fsck checks the range GEOM mounts whichever copy it reads.
  def partition_range(image, index)
    File.open(image, "rb") do |f|
      primary, entries = gpt_header(f, 1)
      _, backup_entries = gpt_header(f, primary.unpack1("@32Q<"))
      size = primary.unpack1("@84L<")
      entry = entries.byteslice((index - 1) * size, size)
      raise Error, "no partition #{index}" unless entry&.bytesize == size
      unless backup_entries.byteslice((index - 1) * size, size) == entry
        raise Error, "the backup GPT differs at partition #{index}"
      end

      first, last = entry.unpack("@32Q<Q<")
      raise Error, "partition #{index} is empty" if entry.start_with?("\0" * 16) || first.zero? || last < first

      [first * GPT_SECTOR, (last - first + 1) * GPT_SECTOR]
    end
  end

  # Copies a byte range of IMAGE to a new file, leaving all-zero megabytes
  # as holes.
  def sparse_copy(image, out, offset, length)
    File.open(image, "rb") do |src|
      File.open(out, File::WRONLY | File::CREAT | File::EXCL, 0o600) do |dst|
        (0...length).step(CHUNK) do |at|
          chunk = read_exact(src, [CHUNK, length - at].min, offset + at, "partition data")
          dst.pwrite(chunk, at) unless chunk.count("\0") == chunk.bytesize
        end
        dst.truncate(length)
      end
    end
  end

  # fsck_ffs -n -f on the volume in IMAGE (partition PART of it, copied out,
  # when PART is set), its transcript written to FILE; true when clean.
  def fsck(put, image, part, work, file)
    volume = image
    if part
      volume = File.join(work, "volume.ufs")
      sparse_copy(image, volume, *partition_range(image, part))
    end
    text = UfsCapture.transcript("fsck_ffs", "-n", "-f", volume, chdir: work)
    put.(file, text.gsub(volume, "$VOLUME"))
    fsck_clean?(text)
  rescue Error => e
    put.(file, "#{e.message}\n")
    false
  ensure
    FileUtils.rm_f(volume) if part
  end

  def fsck_clean?(text)
    lines = text.lines(chomp: true)
    lines.first.start_with?("$ ") && lines.last == "exit status 0" &&
      lines[1...-1].all? { |l| FSCK_SUMMARY.match?(l) || FSCK_NOISE.any? { _1.match?(l) } } &&
      lines.one? { FSCK_SUMMARY.match?(_1) }
  end

  # One md.sh run on IMAGE with STEPS, its commands and output written to
  # FILE; true when it succeeded.
  def md(put, run, work, file, steps:, out: [])
    args = ["-i", run.image, *(run.part ? ["-p", run.part.to_s] : []), *out]
    produced = UfsCapture.md(work, steps:, args:)
    put.(file, produced.commands + produced.output)
    true
  rescue Error => e
    put.(file, "#{e.message}\n")
    false
  end

  # Host paths in a record's text replaced by placeholders: the record
  # names no home directory.
  def scrub(run, text) =
    text.gsub(run.fsimg, "$FSIMG").gsub(run.image, "$IMAGE").gsub(run.tree, "$TREE")
        .gsub(run.tmp_dir, "$RECORD").gsub(%r{/\S*/fsimg-md\.\w+}, "$RUN")

  # fsimg VERB on the image after the cycle, written to fsimg-VERB.txt;
  # returns its output lines when it exits 0, else nil.
  def fsimg(put, run, work, verb)
    text = UfsCapture.transcript(run.fsimg, verb, "-f", "after.ufs", chdir: work)
    put.("fsimg-#{verb}.txt", text)
    lines = text.lines(chomp: true)
    lines[1...-1] if lines.last == "exit status 0"
  end

  # fsimg t lists each member but the root as "/PATH" in quotes, a link
  # followed by @ and a FIFO by |.
  def listed_paths(lines) = lines.map { (_1[%r{\A"/(.*)"[@|]?\z}, 1]&.then { |p| "./#{p}" } || _1).b }

  # The checks, in order. Each writes its output to the record and returns
  # true when it passes; the first that fails ends the run and the rest are
  # skipped, so the kernel mounts a volume only after fsck_ffs passed it,
  # and mounts it read-write only after the read-only mount showed exactly
  # the source tree. Returns the result lines.
  #
  # Every check reads one private copy of IMAGE, so the bytes fsck passes
  # are the bytes both mounts act on and the hash names.
  def qualify(run, work)
    image = File.join(work, "image.ufs")
    system("cp", "--", run.image, image) or raise Error, "cannot copy #{run.image}"
    run = run.with(image:)
    put = ->(name, text) { File.write(File.join(work, name), scrub(run, text)) }
    put.("versions.txt", UfsCapture.versions_text + UfsCapture.transcript(run.fsimg, "-V", chdir: work))
    sums = ["#{Digest::SHA256.file(run.image).hexdigest}  image"]
    source = source_entries(run.tree)
    put.("source.txt", manifest_text(source))
    cycle = cycle_plan(source)
    after = File.join(work, "after.ufs")
    ro = rw = nil

    checks = {
      "fsck-before" => -> { fsck(put, run.image, run.part, work, "fsck-before.txt") },
      "ro-mount" => -> { md(put, run, work, "md-ro.txt", steps: ["mount ro", "record ro.bin"]) },
      "ro-compare" => lambda {
        ro = record_entries(File.join(work, "ro.bin"))
        put.("ro.txt", manifest_text(ro))
        diff = difference(source.map { _1.portable.line }, ro.map { _1.portable.line }) + image_rules(ro)
        put.("ro-compare.txt", diff)
        diff.empty?
      },
      "rw-mount" => lambda {
        steps = ["mount rw nosymfollow", "root #{cycle_script(cycle)}", "record rw.bin", "umount"]
        md(put, run, work, "md-rw.txt", steps:, out: ["-o", "after.ufs"]).tap do |ok|
          sums << "#{Digest::SHA256.file(after).hexdigest}  after" if ok
        end
      },
      "rw-cycle" => lambda {
        rw = record_entries(File.join(work, "rw.bin"))
        put.("rw.txt", manifest_text(rw))
        want = contents_lines(cycle_expected(run.tree, ro, cycle))
        got = contents_lines(rw.to_h { [_1.path, _1.contents] })
        diff = difference(want, got) + image_rules(rw)
        put.("rw-compare.txt", diff)
        diff.empty?
      },
      "fsck-after" => -> { fsck(put, after, run.part, work, "fsck-after.txt") },
      "fsimg-W" => -> { !fsimg(put, run, work, "W").nil? },
      "fsimg-t" => lambda {
        listed = fsimg(put, run, work, "t")
        !listed.nil? && listed_paths(listed).sort == rw.map(&:path).reject { _1 == "." }
      }
    }
    failed = false
    lines = checks.map do |name, check|
      verdict = if failed then "skipped" elsif check.call then "pass" else "FAIL" end
      failed ||= verdict == "FAIL"
      "#{name} #{verdict}\n"
    end
    put.("sha256.txt", sums.map { "#{_1}\n" }.join)
    lines
  ensure
    %w[image.ufs ro.bin rw.bin after.ufs].each { FileUtils.rm_f(File.join(work, _1)) }
  end

  # Fails when a record file names the home directory, which scrub should
  # have replaced.
  def check_no_home(dir)
    home = Dir.home
    leaks = Dir.children(dir).select { File.binread(File.join(dir, _1)).include?(home.b) }
    raise Error, "#{leaks.join(', ')} name #{home}" unless leaks.empty?
  end

  # Builds the record in a temporary directory and renames it into place,
  # whatever the checks found; an exception or interrupt leaves none.
  def record(run)
    raise Error, "#{run.dir} exists; records are never overwritten" if File.exist?(run.dir) || File.symlink?(run.dir)

    Dir.mkdir(run.tmp_dir)
    begin
      lines = qualify(run, run.tmp_dir)
      File.write(File.join(run.tmp_dir, "result.txt"), lines.join)
      check_no_home(run.tmp_dir)
      raise Error, "#{run.dir} exists; records are never overwritten" if File.exist?(run.dir) || File.symlink?(run.dir)

      File.rename(run.tmp_dir, run.dir)
      lines
    ensure
      UfsCapture.discard(run.tmp_dir)
    end
  end

  def parse_args(argv)
    part = nil
    if argv.first == "-p"
      raise Error, "-p takes a partition index" unless argv[1]&.match?(/\A[1-9]\d{0,2}\z/)

      part = Integer(argv[1], 10)
      argv = argv.drop(2)
    end
    raise Error, "usage: qualify.rb [-p INDEX] NAME IMAGE TREE" unless argv.size == 3

    [part, *argv]
  end

  def main(argv)
    part, name, image, tree = parse_args(argv)
    raise Error, "NAME must match #{NAME_PATTERN.inspect}" unless NAME_PATTERN.match?(name)
    raise Error, "#{image} is not a regular file" unless File.file?(image)
    raise Error, "#{tree} is not a directory" unless File.directory?(tree)

    root = ENV.fetch("FSIMG_UFS_QUALIFY") { raise Error, "FSIMG_UFS_QUALIFY is not set" }
    fsimg = ENV.fetch("FSIMG") { raise Error, "FSIMG is not set" }
    run = Run.new(name:, image: File.expand_path(image), tree: File.expand_path(tree), part:,
                  fsimg: File.expand_path(fsimg), root: File.expand_path(root))
    lines = record(run)
    $stdout.write(lines.join)
    lines.all? { _1.end_with?(" pass\n") } ? 0 : 1
  rescue Error, SystemCallError => e
    warn "qualify: #{e.message}"
    2
  rescue Interrupt
    warn "qualify: interrupted"
    130
  end

  private_class_method(*(singleton_methods(false) - [:main]))
end

exit UfsQualify.main(ARGV) if $PROGRAM_NAME == __FILE__
