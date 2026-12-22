# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
# frozen_string_literal: true

# Compare fsimg with the reference library on the fixtures of
# tools/littlefs/capture.rb. A power-loss scenario's states.txt names, for
# each captured state, the image, the listing the reference gave at once and
# the one it gave after its next write, which finishes an interrupted move;
# fsimg shows the second. NAME.img with NAME.ls is one volume. Every state is
# extracted, so names, kinds, sizes and content are all compared.
require "digest"
require "find"
require "open3"
require "tmpdir"
require "zlib"

module LittlefsIntegration
  Case = Data.define(:name, :image, :listing)
  WORKERS = 8

  module_function

  def cases(directory)
    Find.find(directory).sort.flat_map do |path|
      next scenario(path) if File.basename(path) == "states.txt"
      next [] unless path.end_with?(".ls")

      image = path.delete_suffix(".ls").concat(".img")
      [Case.new(name: image, image: -> { File.binread(image) }, listing: rows(path))]
    end
  end

  def scenario(states)
    base = File.dirname(states)
    listings = Hash.new { |known, id| known[id] = rows("#{base}/listings/#{id}.txt") }
    File.readlines(states, chomp: true).map(&:split).uniq { _1[2] }
        .map do |index, _kind, image, _now, settled|
      path = "#{base}/states/#{image}.gz"
      Case.new(name: "#{base} state #{index}", image: -> { Zlib::GzipReader.open(path, &:read) },
               listing: listings[settled])
    end
  end

  def rows(path) = File.readlines(path, chomp: true).sort

  # A name as lfsref prints it.
  def escape(name) = name.gsub(/[^!-~]|\\/n) { format("\\x%02X", _1.ord) }

  def extracted(root)
    Find.find(root).drop(1).map do |path|
      name = escape(path.delete_prefix(root).b)
      next "d - - #{name}" if File.directory?(path)

      "f #{File.size(path)} #{Digest::SHA256.file(path).hexdigest} #{name}"
    end.sort
  end

  # The problem with one case, or nil. A cut write can leave block 0 so that
  # only a forced open finds the volume; the format design states which.
  def problem(fsimg, item)
    Dir.mktmpdir("fsimg-littlefs-") do |scratch|
      image = "#{scratch}/volume.img"
      File.binwrite(image, item.image.call)
      _, error, status = Open3.capture3(fsimg, "-x", "-f", image, "-C", scratch)
      return "#{item.name}: #{error.strip}" unless status.success?

      actual = extracted("#{scratch}/volume")
      return if actual == item.listing

      "#{item.name}: only fsimg #{(actual - item.listing).first(3)}, " \
        "only the reference #{(item.listing - actual).first(3)}"
    end
  end

  def run(fsimg, directory)
    queue = Queue.new
    all = cases(directory)
    all.each { queue << _1 }
    queue.close
    problems = Array.new(WORKERS) do
      Thread.new { [].tap { |found| while (item = queue.pop) do found << problem(fsimg, item) end } }
    end.flat_map(&:value).compact
    puts problems.sort.first(50)
    puts "littlefs fixtures: #{all.size} compared, #{problems.size} differ"
    all.any? && problems.empty?
  end
end

exit(LittlefsIntegration.run(*ARGV) ? 0 : 1) if $PROGRAM_NAME == __FILE__
