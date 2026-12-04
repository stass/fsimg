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
#   fsimg-t.txt      fsimg t --json on the image after the cycle
#   CHECK-error.txt  why CHECK failed, when it raised an error, such as a
#                    malformed record or listing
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
#                GPT disk both GPT headers pass GEOM's checks in their
#                places, LBA 1 and the disk's last LBA, each naming the
#                other, and agree with each other and in their entry arrays,
#                so GEOM mounts the partition that is copied out for fsck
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
#   fsimg-t      fsimg t --json exits 0, ends in one complete summary with
#                no error record and lists exactly the paths of rw.txt but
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
require "json"
require "open3"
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
  # GEOM's limits on an entry array (g_part_gpt_scheme.gps_maxent, MAXENTSIZE).
  GPT_ENTRIES_MAX = 4096
  GPT_ENTRY_SIZE_MAX = 1024
  GPT_REVISION = 0x00010000
  # The header fields GEOM's gpt_matched_hdrs compares.
  GPT_MATCHED = %i[uuid revision size first_usable last_usable count entry_size table_crc].freeze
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

  # A GPT header that passed GEOM's checks, with its entry array.
  GptHeader = Data.define(:alternate, :uuid, :revision, :size, :first_usable, :last_usable, :count, :entry_size,
                          :table_crc, :table) do
    def matches?(other) = to_h.slice(*GPT_MATCHED) == other.to_h.slice(*GPT_MATCHED)

    # Partition INDEX's entry, nil past the array.
    def find_entry(index) = (1..count).cover?(index) ? table.byteslice((index - 1) * entry_size, entry_size) : nil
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
  def cycle_expected(tree:, ro:, cycle:)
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
  def read_exact(f, length:, offset:, what:)
    bytes = f.pread(length, offset)
    raise Error, "short #{what}" unless bytes.bytesize == length

    bytes
  rescue EOFError, RangeError, SystemCallError
    raise Error, "cannot read #{what}"
  end

  # The GPT header at LBA of a disk whose last LBA is LAST, with its entry
  # array, accepted only as FreeBSD's GEOM accepts a header and its array
  # (sys/geom/part/g_part_gpt.c, gpt_read_hdr and gpt_read_tbl): signature,
  # size and CRC, revision, the header naming LBA as its own and another
  # LBA on the disk as the alternate, a usable range inside the disk, and
  # an entry array on the disk outside the usable range whose CRC matches.
  # The array must also lie wholly before or after the usable range, which
  # GEOM checks only at its ends.
  def gpt_header(f, lba:, last:)
    where = "the GPT header at LBA #{lba}"
    raw = read_exact(f, length: GPT_SECTOR, offset: lba * GPT_SECTOR, what: where)
    raise Error, "no GPT header at LBA #{lba}" unless raw.start_with?("EFI PART")

    revision, size, crc = raw.unpack("@8L<L<L<")
    raise Error, "#{where} has size #{size}" unless (92..GPT_SECTOR).cover?(size)
    raise Error, "#{where} fails its CRC" unless crc == Zlib.crc32(raw[0, size].dup.tap { _1[16, 4] = "\0" * 4 })
    raise Error, "#{where} has revision #{revision}" if revision < GPT_REVISION

    own, alternate, first, last_usable = raw.unpack("@24Q<Q<Q<Q<")
    table_lba, count, entry_size, table_crc = raw.unpack("@72Q<L<L<L<")
    raise Error, "#{where} names LBA #{own} as its own" unless own == lba
    raise Error, "#{where} names LBA #{alternate} as the alternate" if alternate == lba || alternate > last
    unless (2...last).cover?(first) && (first...last).cover?(last_usable)
      raise Error, "#{where} has usable LBAs #{first} to #{last_usable}"
    end
    unless count.positive? && entry_size >= 128 && (entry_size % 8).zero? && count <= GPT_ENTRIES_MAX &&
           entry_size <= GPT_ENTRY_SIZE_MAX
      raise Error, "#{where} has #{count} entries of #{entry_size} bytes"
    end

    table_bytes = count * entry_size
    table_end = table_lba + table_bytes.ceildiv(GPT_SECTOR) - 1
    unless table_lba >= 2 && table_end < last && (table_end < first || table_lba > last_usable)
      raise Error, "#{where} has its entry array at LBAs #{table_lba} to #{table_end}"
    end

    table = read_exact(f, length: table_bytes, offset: table_lba * GPT_SECTOR,
                          what: "the GPT entries at LBA #{table_lba}")
    raise Error, "the GPT entries at LBA #{table_lba} fail their CRC" unless table_crc == Zlib.crc32(table)

    GptHeader.new(alternate:, uuid: raw[56, 16], revision:, size:, first_usable: first, last_usable:, count:, entry_size:,
                  table_crc:, table:)
  end

  # The GPT partition INDEX of IMAGE as [offset, length] in bytes. md(4)
  # units have 512-byte sectors, so only such a GPT can be mounted.
  #
  # GEOM reads the primary header at LBA 1 and the backup at the primary's
  # alternate LBA, falling back to the disk's last LBA, and uses either copy
  # when the other fails (g_part_gpt_read). Only the canonical layout is
  # accepted here: both copies pass GEOM's checks, the backup sits at the
  # disk's last LBA, each names the other as its alternate, the headers
  # match as gpt_matched_hdrs compares them and the entry arrays are equal.
  # GEOM then uses the primary, and fsck checks the one partition it
  # mounts, whichever copy it read.
  def partition_range(image, index)
    File.open(image, "rb") do |f|
      sectors, partial = f.size.divmod(GPT_SECTOR)
      raise Error, "the disk is not a whole number of sectors" unless partial.zero?

      last = sectors - 1
      primary = gpt_header(f, lba: 1, last:)
      unless primary.alternate == last
        raise Error, "the primary GPT names LBA #{primary.alternate}, not the last, as the backup"
      end

      backup = gpt_header(f, lba: last, last:)
      raise Error, "the backup GPT names LBA #{backup.alternate}, not 1, as the primary" unless backup.alternate == 1
      raise Error, "the primary and backup GPT headers differ" unless primary.matches?(backup)
      raise Error, "the primary and backup GPT entries differ" unless primary.table == backup.table

      entry = primary.find_entry(index)
      raise Error, "no partition #{index}" unless entry
      raise Error, "partition #{index} is unused" if entry.start_with?("\0" * 16)

      first, final = entry.unpack("@32Q<Q<")
      unless primary.first_usable <= first && first <= final && final <= primary.last_usable
        raise Error, "partition #{index} spans LBAs #{first} to #{final}, outside the usable range"
      end

      [first * GPT_SECTOR, (final - first + 1) * GPT_SECTOR]
    end
  end

  # Copies LENGTH bytes of IMAGE from OFFSET to a new file OUT, leaving
  # all-zero megabytes as holes.
  def sparse_copy(image, out:, offset:, length:)
    File.open(image, "rb") do |src|
      File.open(out, File::WRONLY | File::CREAT | File::EXCL, 0o600) do |dst|
        (0...length).step(CHUNK) do |at|
          chunk = read_exact(src, length: [CHUNK, length - at].min, offset: offset + at, what: "partition data")
          dst.pwrite(chunk, at) unless chunk.count("\0") == chunk.bytesize
        end
        dst.truncate(length)
      end
    end
  end

  # fsck_ffs -n -f on the volume in IMAGE (partition PART of it, copied out
  # into WORK, when PART is set), its transcript written to the record's
  # FILE; true when clean.
  def fsck(put, image:, part:, work:, file:)
    volume = image
    if part
      volume = File.join(work, "volume.ufs")
      offset, length = partition_range(image, part)
      sparse_copy(image, out: volume, offset:, length:)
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

  # One md.sh run on RUN's image with STEPS in WORK, its commands and output
  # written to the record's FILE; true when it succeeded.
  def md(put, run:, work:, file:, steps:, out: [])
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
        .gsub(run.tmp_dir, "$RECORD").gsub(%r{/[^\s"]*/fsimg-md\.\w+}, "$RUN")

  # fsimg VERB with ARGS on the image after the cycle in WORK, its
  # standard output and error written to the record's fsimg-VERB.txt;
  # returns its standard output when it exits 0, else nil.
  def fsimg(put, run:, work:, verb:, args: [])
    command = [run.fsimg, verb, *args, "-f", "after.ufs"]
    out, err, status = Open3.capture3(*command, chdir: work)
    text = [out, err].reject(&:empty?).map { _1.end_with?("\n") ? _1 : "#{_1}\n" }.join
    put.("fsimg-#{verb}.txt", "$ #{UfsCapture.shell_line(command)}\n#{text}#{UfsCapture.status_text(status)}\n")
    out if status.success?
  rescue SystemCallError => e
    put.("fsimg-#{verb}.txt", "cannot run #{run.fsimg}: #{e.message}\n")
    nil
  end

  # The manifest paths ("./NAME...") of the entries in OUT, fsimg t --json's
  # output, which must end in one complete summary, hold no error record
  # and mark every entry complete. JSON carries each name itself, so no
  # quoting or escape needs undoing.
  def listed_paths(out)
    records = out.each_line.map { JSON.parse(_1) }
    raise Error, "the listing holds a record that is not an object" unless records.all?(Hash)

    summaries = records.select { _1["type"] == "summary" }
    unless records.last&.fetch("type") == "summary" && summaries.size == 1 && summaries.first["complete"] == true
      raise Error, "the listing does not end in one complete summary"
    end
    raise Error, "the listing holds an error record" if records.any? { _1["type"] == "error" }

    entries = records.select { _1["type"] == "entry" }
    raise Error, "the listing holds an incomplete entry" unless entries.all? { _1["complete"] == true }

    entries.map { ".#{_1.fetch('path')}".b }
  rescue JSON::ParserError, KeyError => e
    raise Error, "malformed fsimg listing: #{e.message}"
  end

  # Runs one check; an Error it raises, such as a malformed record or
  # listing, fails it, with the message in the record's NAME-error.txt.
  def passes?(put, name:, check:)
    check.call
  rescue Error => e
    put.("#{name}-error.txt", "#{e.message}\n")
    false
  end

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
    raise Error, "cannot copy #{run.image}" unless system("cp", "--", run.image, image)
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
      "fsck-before" => -> { fsck(put, image: run.image, part: run.part, work:, file: "fsck-before.txt") },
      "ro-mount" => -> { md(put, run:, work:, file: "md-ro.txt", steps: ["mount ro", "record ro.bin"]) },
      "ro-compare" => lambda {
        ro = record_entries(File.join(work, "ro.bin"))
        put.("ro.txt", manifest_text(ro))
        diff = difference(source.map { _1.portable.line }, ro.map { _1.portable.line }) + image_rules(ro)
        put.("ro-compare.txt", diff)
        diff.empty?
      },
      "rw-mount" => lambda {
        steps = ["mount rw nosymfollow", "root #{cycle_script(cycle)}", "record rw.bin", "umount"]
        md(put, run:, work:, file: "md-rw.txt", steps:, out: ["-o", "after.ufs"]).tap do |ok|
          sums << "#{Digest::SHA256.file(after).hexdigest}  after" if ok
        end
      },
      "rw-cycle" => lambda {
        rw = record_entries(File.join(work, "rw.bin"))
        put.("rw.txt", manifest_text(rw))
        want = contents_lines(cycle_expected(tree: run.tree, ro:, cycle:))
        got = contents_lines(rw.to_h { [_1.path, _1.contents] })
        diff = difference(want, got) + image_rules(rw)
        put.("rw-compare.txt", diff)
        diff.empty?
      },
      "fsck-after" => -> { fsck(put, image: after, part: run.part, work:, file: "fsck-after.txt") },
      "fsimg-W" => -> { !fsimg(put, run:, work:, verb: "W").nil? },
      "fsimg-t" => lambda {
        out = fsimg(put, run:, work:, verb: "t", args: ["--json"])
        !out.nil? && listed_paths(out).sort == rw.map(&:path).reject { _1 == "." }
      }
    }
    failed = false
    lines = checks.map do |name, check|
      verdict = if failed then "skipped" elsif passes?(put, name:, check:) then "pass" else "FAIL" end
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

  private_class_method(*(singleton_methods(false) - %i[main partition_range listed_paths]))
end

exit UfsQualify.main(ARGV) if $PROGRAM_NAME == __FILE__
