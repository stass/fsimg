#!/usr/bin/env ruby
# frozen_string_literal: true

# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

# Build one named UFS fixture from a recipe on the FreeBSD host and record how
# it was made (docs/ufs-research.md):
#
#   capture.rb NAME RECIPE
#
#   $FSIMG_UFS_FIXTURES/NAME/
#     image.ufs      the image
#     recipe.txt     the recipe, verbatim
#     command.txt    the commands that produced the image, run in $FIXTURE
#     produce.txt    what they printed; $FIXTURE, $RUN (md.sh's run
#                    directory) and $MD (its md unit) stand for host names
#     versions.txt   freebsd-version -ku, uname -v and the SHA-256 of the
#                    base-system UFS tools
#     sha256.txt     SHA-256 of the image
#     dumpfs.txt     dumpfs (superblock and every group) and dumpfs -m, each
#                    with its exit status
#     fsck.txt       fsck_ffs -n -f on a copy of the image, with its exit
#                    status
#     manifest.txt   the tree as a read-only kernel mount shows it, one
#                    tab-separated line per entry: path, kind, size, mode,
#                    uid, gid, mtime and birthtime in nanoseconds, file
#                    flags in hex, hard-link group, extended attributes
#                    (NAMESPACE.NAME=SHA-256 of the value, or NAMESPACE.? when
#                    the namespace cannot be listed), and the SHA-256 of a
#                    regular file, "-> target" of a symbolic link or
#                    "rdev 0xN" of a device; sorted by path bytes, paths,
#                    targets and attribute names escaped with String#dump
#
# A recipe is a text file, one directive per line; blank lines and lines
# starting with # are skipped. Its first line starts the image in one of two
# ways:
#
#   size SIZE        a fresh sparse file of SIZE bytes (k, m, g, t suffixes)
#                    for md.sh steps such as newfs to fill
#   makefs ARG...    makefs -t ffs ARG... image.ufs source, run as the user
#                    on a source tree built by the tree lines
#
# A makefs line is followed by its tree lines, then the steps:
#
#   tree COMMAND     a sh -eu command run as the user in the source tree
#
# Every following line is a step of tools/ufs/md.sh (newfs, tunefs, growfs,
# resize, mount, umount, root), run in order on an md unit attached to the
# image; see md.sh for each. A makefs recipe without steps never runs md.sh.
# The one step capture.rb adds is
#
#   copy             take the fixture's image here, while it may be mounted
#                    (a live state), instead of after the last step
#
# Steps run as root on a private md copy; tree and makefs run as the user.
# A root step is a root shell, so a recipe is reviewed like a root shell
# script before it runs. The fixture is built in NAME.tmp-PID beside its
# final place and renamed into place last, so an interrupted run leaves
# nothing; a run killed by SIGKILL leaves NAME.tmp-PID behind, which later
# runs of NAME refuse until the user removes it. NAME must not exist yet.
# The manifest comes from a second md.sh run that mounts the finished image
# read-only, so it shows exactly the bytes in image.ufs. md.sh runs with
# TMPDIR=/tmp, so the mount point a kernel mount writes into the image's
# superblock names no home directory. Example:
#
#   cat >e5-kinds.recipe <<'EOF'
#   size 64m
#   newfs -O2
#   mount rw
#   root mkdir d; echo hello >d/f; ln d/f d/h; ln -s f d/s; mkfifo d/p
#   EOF
#   FSIMG_UFS_FIXTURES=~/ufs-fixtures ruby capture.rb e5-kinds e5-kinds.recipe
require "digest"
require "fileutils"
require "open3"
require "shellwords"

module UfsCapture
  class Error < StandardError; end

  NAME_PATTERN = /\A[\w.+-]+\z/
  MD_SH = File.join(__dir__, "md.sh")
  STOP_SIGNALS = %w[INT TERM HUP].freeze
  IMAGE = "image.ufs"
  MD_STEPS = %w[newfs tunefs growfs resize mount umount root].freeze
  TOOLS = %w[/sbin/newfs /usr/sbin/makefs /sbin/fsck_ffs /sbin/dumpfs /sbin/ffsinfo /sbin/tunefs
             /sbin/growfs /sbin/mksnap_ffs /sbin/fsdb /sbin/mdconfig /sbin/mount /sbin/umount].freeze
  KINDS = {
    0o010000 => "fifo", 0o020000 => "chardev", 0o040000 => "dir", 0o060000 => "blockdev",
    0o100000 => "file", 0o120000 => "symlink", 0o140000 => "socket", 0o160000 => "whiteout"
  }.freeze
  # One extended attribute line of an md.sh record: hex name, tab, hex value.
  ATTRIBUTE_LINE = /\A((?:\h\h)+)\t((?:\h\h)*)\z/

  # A parsed recipe. `origin` is [:size, SIZE] or [:makefs, [ARG...]]; `steps`
  # are md.sh step lines with "copy" left as written.
  Recipe = Data.define(:text, :origin, :tree, :steps) do
    def live? = steps.include?("copy")

    # The md.sh step lines, "copy" writing the fixture's image.
    def md_steps = steps.map { _1 == "copy" ? "copy #{IMAGE}" : _1 }

    # md.sh's -o for the image after the last step; a live recipe has
    # already copied it.
    def md_output_args = live? ? [] : ["-o", IMAGE]
  end

  # The commands a producer ran, as recorded, and what they printed.
  Produced = Data.define(:commands, :output) do
    def +(other) = with(commands: commands + other.commands, output: output + other.output)
  end

  Plan = Data.define(:name, :recipe, :root) do
    def dir = File.join(root, name)
    def tmp_dir = "#{dir}.tmp-#{Process.pid}"
    def stale_tmp_dirs = Dir.children(root).select { _1.start_with?("#{name}.tmp-") }.map { File.join(root, _1) }
  end

  # One entry of an md.sh record (see md.sh for the six fields).
  Entry = Data.define(:path, :ino, :nlink, :mode, :uid, :gid, :size, :mtime, :birthtime, :flags,
                      :rdev, :sum, :target, :xattrs) do
    def kind = KINDS.fetch(mode & 0o170000) { format("0%o", mode & 0o170000) }
    def hard_link? = nlink > 1 && kind != "dir"
  end

  module_function

  def verb(line) = line[/\A\S+/]
  def rest_of(line) = line.sub(/\A\S+\s*/, "")

  # The recipe in its order: the origin line, its tree lines, then steps.
  def parse_recipe(text)
    raise Error, "the recipe is not valid UTF-8" unless text.valid_encoding?

    origin_line, *rest = text.lines.map(&:strip).reject { _1.empty? || _1.start_with?("#") }
    raise Error, "an empty recipe" unless origin_line

    origin = parse_origin(origin_line)
    tree = rest.take_while { verb(_1) == "tree" }
    steps = rest.drop(tree.size)
    check_lines(origin:, tree:, steps:)
    Recipe.new(text:, origin:, tree: tree.map { rest_of(_1) }, steps:)
  end

  def parse_origin(line)
    args = rest_of(line).split
    case [verb(line), args]
    in ["size", [/\A[1-9]\d*[kmgt]?\z/i => size]] then [:size, size]
    in ["makefs", [_, *]] then [:makefs, args]
    else raise Error, "a recipe starts with size SIZE or makefs ARG..., not: #{line}"
    end
  end

  def check_lines(origin:, tree:, steps:)
    raise Error, "tree lines need a makefs origin" if tree.any? && origin.first != :makefs
    raise Error, "a size origin needs md.sh steps" if steps.empty? && origin.first == :size

    misplaced = steps.find { %w[size makefs tree].include?(verb(_1)) }
    raise Error, "#{verb(misplaced)} belongs before the steps: #{misplaced}" if misplaced

    unknown = steps.map { verb(_1) }.uniq - MD_STEPS - ["copy"]
    raise Error, "unknown step #{unknown.first}" unless unknown.empty?

    copies = steps.select { verb(_1) == "copy" }
    raise Error, "copy takes no argument and appears at most once" unless copies.empty? || copies == ["copy"]
  end

  # A command line as recorded: words quoted only where the shell needs it.
  def shell_line(words) = words.map { _1.match?(%r{\A[\w@%+=:,./-]+\z}) ? _1 : _1.shellescape }.join(" ")

  def status_text(status) = status.exitstatus ? "exit status #{status.exitstatus}" : "signal #{status.termsig}"

  def run(*command, **options)
    Open3.capture2e(*command, **options)
  rescue SystemCallError => e
    raise Error, "cannot run #{command.first}: #{e.message}"
  end

  def checked(*command, **options)
    out, status = run(*command, **options)
    raise Error, "#{shell_line(command)} failed (#{status_text(status)}):\n#{out}" unless status.success?

    out
  end

  # The command, its output and how it ended, for an oracle whose verdict is
  # evidence rather than a reason to stop.
  def transcript(*command, chdir:)
    out, status = run(*command, chdir:)
    out += "\n" unless out.empty? || out.end_with?("\n")
    "$ #{shell_line(command)}\n#{out}#{status_text(status)}\n"
  end

  # Removes a tree the user built, clearing the file flags and permissions
  # that a tree line or makefs source may set; fails loudly when it cannot.
  # A file hard-linked into the tree from outside loses its flags too.
  def remove_tree(path)
    return unless File.exist?(path)

    run("chflags", "-R", "0", path)
    run("chmod", "-R", "u+rwX", path)
    FileUtils.rm_r(path)
  end

  # Builds the fixture in a temporary directory beside its final place and
  # renames it there last. The temporary directory is removed however the
  # build ends, so a failure or interrupt leaves no partial fixture. md.sh
  # keeps its own run directory under /tmp and cleans it up itself.
  def build(plan)
    raise Error, "#{plan.dir} exists; fixtures are never overwritten" if File.exist?(plan.dir) || File.symlink?(plan.dir)

    stale = plan.stale_tmp_dirs
    raise Error, "#{stale.join(', ')} left by a killed run; remove it and retry" unless stale.empty?

    Dir.mkdir(plan.tmp_dir)
    begin
      write_fixture(plan.recipe, plan.tmp_dir)
      raise Error, "#{plan.dir} exists; fixtures are never overwritten" if File.exist?(plan.dir)

      File.rename(plan.tmp_dir, plan.dir)
    ensure
      discard(plan.tmp_dir)
    end
  end

  def discard(dir)
    remove_tree(dir)
  rescue Error, SystemCallError => e
    warn "capture: cannot remove #{dir}: #{e.message}"
  end

  def write_fixture(recipe, work)
    put = ->(name, text) { File.write(File.join(work, name), text) }
    put.("recipe.txt", recipe.text)
    produced = produce(recipe, work)
    put.("command.txt", produced.commands)
    put.("produce.txt", abstract(produced.output, work))
    put.("versions.txt", versions_text)
    put.("sha256.txt", "#{Digest::SHA256.file(File.join(work, IMAGE)).hexdigest}  #{IMAGE}\n")
    dumpfs = [transcript("dumpfs", IMAGE, chdir: work), transcript("dumpfs", "-m", IMAGE, chdir: work)]
    put.("dumpfs.txt", abstract(dumpfs.join("\n"), work))
    put.("fsck.txt", abstract(fsck_text(work), work))
    put.("manifest.txt", manifest(work).map { "#{_1}\n" }.join)
  end

  # Makes image.ufs in `work`; returns the Produced record of how.
  def produce(recipe, work)
    case recipe.origin
    in [:size, size]
      md(work, steps: recipe.md_steps, args: ["-s", size, *recipe.md_output_args])
    in [:makefs, args] if recipe.steps.empty?
      makefs(work, recipe:, args:, image: IMAGE)
    in [:makefs, args]
      made = makefs(work, recipe:, args:, image: "made.ufs")
      stepped = md(work, steps: recipe.md_steps, args: ["-i", "made.ufs", *recipe.md_output_args])
      File.delete(File.join(work, "made.ufs"))
      made + stepped
    end
  end

  # Builds the source tree as the user, runs makefs on it and removes it.
  def makefs(work, recipe:, args:, image:)
    source = File.join(work, "source")
    Dir.mkdir(source)
    tree = recipe.tree.map { |line| checked("/bin/sh", "-euc", line, chdir: source) }
    command = ["makefs", "-t", "ffs", *args, image, "source"]
    out = checked(*command, chdir: work)
    remove_tree(source)
    Produced.new(commands: recipe.tree.map { "$ (cd source && #{_1})\n" }.join + "$ #{shell_line(command)}\n",
                 output: tree.join + out)
  end

  # Runs md.sh in `work` with the step lines on its standard input and its
  # output in a file, not a pipe: on a signal md.sh still has to report
  # while it releases its unit, and capture.rb waits for it to finish.
  def md(work, steps:, args:)
    input = steps.map { "#{_1}\n" }.join
    steps_file = File.join(work, "md-steps.txt")
    log = File.join(work, "md-log.txt")
    File.write(steps_file, input)
    status = run_md(args, chdir: work, steps_file:, log:)
    out = File.read(log)
    [steps_file, log].each { File.delete(_1) }
    raise Error, "md.sh #{shell_line(args)} failed (#{status_text(status)}):\n#{out}" unless status.success?

    Produced.new(commands: "$ sh md.sh #{shell_line(args)} <<'EOF'\n#{input}EOF\n", output: abstract_unit(out))
  end

  # Spawns md.sh and reaps it as one lifecycle. From before the spawn until
  # md.sh has exited, SIGINT, SIGTERM and SIGHUP are caught and only noted;
  # the wait loop passes the first one on to md.sh, which then releases its
  # unit. The loop sends it before polling, while md.sh is at worst an
  # unreaped zombie, so its number cannot belong to another process yet.
  # Once md.sh is reaped capture.rb shows what md.sh reported (a unit or
  # mount it could not release, above all) and only then raises the first
  # signal, which removes the fixture directory. A root step that hangs
  # therefore holds capture.rb too; the operator kills the step.
  def run_md(args, chdir:, steps_file:, log:)
    caught = nil
    saved = STOP_SIGNALS.to_h { |name| [name, trap(name) { caught ||= name }] }
    begin
      pid = Process.spawn({ "TMPDIR" => "/tmp" }, "sh", MD_SH, *args, chdir:, in: steps_file,
                          %i[out err] => [log, "w"])
      status = reap(pid) { caught }
    ensure
      saved.each { |name, handler| trap(name, handler) }
    end
    return status unless caught

    show_log(log)
    raise caught == "INT" ? Interrupt : SignalException.new(caught)
  end

  # Waits for PID and sends it the signal the block names once the block
  # names one. It polls rather than blocking in wait2 so that the signal is
  # always sent before the reap: an unreaped PID cannot be reused.
  def reap(pid)
    forwarded = false
    loop do
      if !forwarded && (name = yield)
        Process.kill(name, pid)
        forwarded = true
      end
      done = Process.wait2(pid, Process::WNOHANG)
      return done.last if done

      sleep 0.1
    end
  end

  # Best effort: the terminal that sent a SIGHUP may be gone.
  def show_log(log)
    $stderr.write(File.read(log))
  rescue SystemCallError
    nil
  end

  # md.sh's unit, which it names in its "attached" line, as $MD.
  def abstract_unit(text)
    unit = text[/^md\.sh: attached (md\d+)$/, 1]
    unit ? text.gsub(/\b#{unit}(?!\d)/, "$MD") : text
  end

  # Host paths replaced by placeholders, so two runs of a recipe compare.
  def abstract(text, work) = text.gsub(work, "$FIXTURE").gsub(%r{/\S*/fsimg-md\.\w+}, "$RUN")

  def versions_text
    tools = TOOLS.map { "#{Digest::SHA256.file(_1).hexdigest}  #{_1}\n" }.join
    "$ freebsd-version -ku\n#{checked('freebsd-version', '-ku')}$ uname -v\n#{checked('uname', '-v')}#{tools}"
  end

  # fsck_ffs -n opens the image read-only, but it runs on a copy anyway so
  # that no oracle touches the fixture. A file image needs no root.
  def fsck_text(work)
    checked("cp", IMAGE, "check.ufs", chdir: work)
    transcript("fsck_ffs", "-n", "-f", "check.ufs", chdir: work)
  ensure
    FileUtils.rm_f(File.join(work, "check.ufs"))
  end

  # The manifest of image.ufs as a read-only kernel mount shows it.
  def manifest(work)
    record = File.join(work, "record.bin")
    md(work, steps: ["mount ro", "record record.bin"], args: ["-i", IMAGE])
    entries = parse_record(File.binread(record))
    File.delete(record)
    manifest_lines(entries)
  end

  def parse_record(bytes)
    fields = bytes.split("\0", -1)
    raise Error, "truncated record" unless fields.pop == "" && (fields.size % 6).zero?

    fields.each_slice(6).map { |path, stat, sum, target, user, system| entry(path:, stat:, sum:, target:, user:, system:) }
  end

  def entry(path:, stat:, sum:, target:, user:, system:)
    _dev, ino, nlink, mode, uid, gid, size, mtime, birthtime, flags, rdev = stat.split(" ")
    raise Error, "bad stat line for #{path.dump}: #{stat.dump}" unless rdev

    Entry.new(path: path == "." ? "/" : path.delete_prefix("."), ino: Integer(ino), nlink: Integer(nlink),
              mode: Integer(mode, 8), uid: Integer(uid), gid: Integer(gid), size: Integer(size),
              mtime: nanoseconds(mtime), birthtime: nanoseconds(birthtime), flags: Integer(flags, 16),
              rdev: Integer(rdev, 16), sum:, target:,
              xattrs: { "user" => attributes(user), "system" => attributes(system) })
  rescue ArgumentError
    raise Error, "bad stat line for #{path.dump}: #{stat.dump}"
  end

  # stat(1) prints SEC.NSEC with SEC the tv_sec value and NSEC added to it,
  # so -2.500000000 is -1.5 seconds.
  def nanoseconds(text)
    sec, nsec = text.split(".")
    (Integer(sec, 10) * 1_000_000_000) + Integer(nsec, 10)
  end

  # [[name, value bytes]], or nil when the namespace could not be listed.
  def attributes(text)
    return nil if text == "?"

    list = text.lines(chomp: true).map do |line|
      match = ATTRIBUTE_LINE.match(line)
      raise Error, "bad attribute line #{line.dump}" unless match

      match.captures.map { [_1].pack("H*") }
    end
    names = list.map(&:first)
    raise Error, "an attribute name repeats (a name with a tab?): #{names.inspect}" unless names.uniq == names

    list
  end

  # Hard-link group numbers by inode, in path order.
  def link_groups(entries) =
    entries.select(&:hard_link?).map(&:ino).uniq.each_with_index.to_h

  def manifest_lines(entries)
    sorted = entries.sort_by { _1.path.b }
    groups = link_groups(sorted)
    sorted.map { manifest_line(_1, group: groups[_1.ino]) }
  end

  def manifest_line(entry, group:)
    [entry.path.b.dump, entry.kind, entry.size, format("%04o", entry.mode & 0o7777), entry.uid, entry.gid,
     entry.mtime, entry.birthtime, format("0x%x", entry.flags), group ? "link#{group}" : "-",
     xattr_text(entry.xattrs), content_text(entry)].join("\t")
  end

  def attribute_key(namespace, name) = "#{namespace}.#{name}".b.dump

  def xattr_text(xattrs)
    items = xattrs.flat_map do |namespace, list|
      next ["#{namespace}.?"] if list.nil?

      list.sort.map { |name, value| "#{attribute_key(namespace, name)}=#{Digest::SHA256.hexdigest(value)}" }
    end
    items.empty? ? "-" : items.join(",")
  end

  def content_text(entry)
    case entry.kind
    when "file" then entry.sum
    when "symlink" then "-> #{entry.target.b.dump}"
    when "chardev", "blockdev" then format("rdev 0x%x", entry.rdev)
    else "-"
    end
  end

  def main(argv)
    raise Error, "usage: capture.rb NAME RECIPE" unless argv.size == 2

    name, recipe_path = argv
    raise Error, "NAME must match #{NAME_PATTERN.inspect}" unless NAME_PATTERN.match?(name)

    root = ENV.fetch("FSIMG_UFS_FIXTURES") { raise Error, "FSIMG_UFS_FIXTURES is not set" }
    plan = Plan.new(name:, recipe: parse_recipe(File.read(recipe_path)), root: File.expand_path(root))
    build(plan)
    puts plan.dir
    0
  rescue Error, SystemCallError => e
    warn "capture: #{e.message}"
    1
  rescue Interrupt
    warn "capture: interrupted"
    130
  end

  # main is the tool's interface; qualify.rb shares md, parse_record,
  # transcript, versions_text, abstract, discard, shell_line and
  # status_text. The rest stay private.
  private_class_method(*(singleton_methods(false) - %i[main md parse_record transcript versions_text abstract discard
                                                     shell_line status_text]))
end

exit UfsCapture.main(ARGV) if $PROGRAM_NAME == __FILE__
