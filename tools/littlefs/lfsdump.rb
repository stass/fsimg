#!/usr/bin/env ruby
# frozen_string_literal: true

# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

# Print the structure of a littlefs volume and check it:
#
#   lfsdump.rb [--offset BYTES] [--force] [--work UNITS]
#              [--ls | [--pairs] [--entries] [--tags] [--pair BLOCK]] IMAGE
#
#   --offset BYTES  the volume starts this many bytes into IMAGE
#   --force         run no probe and accept another 8-byte format name
#   --work UNITS    give up after this much work, 50000000 by default; a tag,
#                   a pointer, a pair and a KiB read each count as one
#   --ls            print the tree instead of the report, one line per entry
#                   in the form of lfsref's ls; findings go to standard error
#   --pairs         print every pair on the list
#   --entries       print the entries of every pair on the list
#   --tags          print the tags of both blocks of every pair on the list
#   --pair BLOCK    print only the pair that holds this block, with whatever
#                   of --pairs, --entries and --tags is given
#
# The dumper is written from specs/design-littlefs.md alone and shares no
# code with lib/ or with littlefs. It is a development oracle for the format
# design. It reads by offset, never the whole image. The report is plain text
# that depends only on the image: "name value" lines, then
#
#   interrupted: REASON  one line for each reason the volume is interrupted
#   problem: TEXT        one line for each rule the volume breaks; the check
#                        goes on where what is left still has a meaning
#   verdict WORD         clean, interrupted or broken
#
# Exit status: 0 clean, 1 broken or not littlefs, 2 wrong usage or a host
# error, 3 interrupted with no broken rule, 4 out of work.
require "digest"
require "optparse"
require "zlib"

module LfsDump
  class Error < StandardError; end
  # The probe finds no littlefs volume.
  class NoSignature < Error; end
  # A rule of the format is broken.
  class Corrupt < Error; end
  # The volume uses something outside the design's profiles.
  class Unsupported < Error; end
  # The volume needs more work than allowed.
  class WorkExceeded < Error; end

  SIGNATURE = "\xF0\x0F\xFF\xF7littlefs".b.freeze
  FORMAT_NAME = "littlefs"
  VERSION_1_TYPE = "\x2E".b.freeze
  # The stored tag of a hard tail that begins a block's first commit.
  MOVED_TAIL = "\x9F\xE0\x03\xF7".b.freeze
  BOOT_SIGNATURE = "\x55\xAA".b.freeze
  PROBE_SHIFTS = (7..16)
  DISCOVERY_SHIFTS = (7..30)
  BLOCK_SIZE_MIN = 128
  BLOCK_COUNT_RANGE = (2..0xfffffffe)
  VARIABLE_MAX = 1022
  FILE_MAX = (1 << 31) - 1
  NAME_MAX_DEFAULT = 255
  CONFIGURATION_BYTES = 24
  ENTRIES_MAX = 1023
  NO_ADDRESS = 0xffffffff
  INVALID_BIT = 1 << 31
  READ_CHUNK = 1 << 16
  WORK_DEFAULT = 50_000_000

  # Counts work against a limit, so a hostile image cannot keep the dumper
  # busy: every loop over image data charges it.
  class Work
    def initialize(limit)
      @left = limit
    end

    def charge(units)
      @left -= units
      raise WorkExceeded, "the volume needs more work than allowed" if @left.negative?
    end

    def charge_bytes(bytes) = charge(1 + (bytes >> 10))
  end

  # The bytes of the volume inside the image file, read by offset.
  class Image
    attr_reader :size

    def initialize(file:, offset:, work:)
      @file = file
      @offset = offset
      @work = work
      @size = [file.size - offset, 0].max
    end

    def read(position, length)
      raise Corrupt, "the image is truncated at byte #{size}" if position + length > size
      return "".b if length.zero?

      @file.pread(length, @offset + position)
    end

    # The bytes of a range in bounded chunks.
    def each_chunk(position, length)
      while length.positive?
        chunk = read(position, [length, READ_CHUNK].min)
        @work.charge_bytes(chunk.bytesize)
        yield chunk
        position += chunk.bytesize
        length -= chunk.bytesize
      end
    end
  end

  # A type's name and the data lengths it may have.
  TagType = Data.define(:name, :lengths)

  TAG_TYPES = {
    0x001 => TagType.new(name: "file-name", lengths: 0..VARIABLE_MAX),
    0x002 => TagType.new(name: "directory-name", lengths: 0..VARIABLE_MAX),
    0x0ff => TagType.new(name: "superblock-name", lengths: 8..8),
    0x200 => TagType.new(name: "directory", lengths: 8..8),
    0x201 => TagType.new(name: "inline", lengths: 0..VARIABLE_MAX),
    0x202 => TagType.new(name: "skip-list", lengths: 8..8),
    0x401 => TagType.new(name: "create", lengths: 0..0),
    0x4ff => TagType.new(name: "delete", lengths: 0..0),
    0x500 => TagType.new(name: "crc", lengths: 4..VARIABLE_MAX),
    0x501 => TagType.new(name: "crc", lengths: 4..VARIABLE_MAX),
    0x5ff => TagType.new(name: "forward-crc", lengths: 8..8),
    0x600 => TagType.new(name: "soft-tail", lengths: 8..8),
    0x601 => TagType.new(name: "hard-tail", lengths: 8..8),
    0x7ff => TagType.new(name: "state-delta", lengths: 12..12)
  }.freeze
  # Any length: 3FF, which removes the attribute, included.
  ATTRIBUTE_TYPE = TagType.new(name: "attribute", lengths: 0..0x3ff)

  # One decoded tag, its XOR undone.
  Tag = Data.define(:type, :id, :length) do
    def self.decode(word) = new(type: (word >> 20) & 0x7ff, id: (word >> 10) & 0x3ff, length: word & 0x3ff)

    def removal? = length == 0x3ff
    def data_bytes = removal? ? 0 : length
    def commit_crc? = [0x500, 0x501].include?(type)
    def attribute? = (0x300..0x3ff).cover?(type)
    def find_rule = attribute? ? ATTRIBUTE_TYPE : TAG_TYPES[type]
    def to_s = "#{find_rule&.name || 'unknown'} type #{format('%03X', type)} id #{id} length #{length}"
  end

  # What the scan of a block found: the commits that hold, the offset after
  # the last of them, the offset of that commit's forward CRC data if it has
  # one, and why the scan is torn, nil when it finished.
  Survey = Data.define(:commits, :valid_end, :forward_at, :torn)

  # The metadata log in one block, scanned up to BOUND bytes.
  class Log
    attr_reader :block

    def initialize(image:, work:, block:, block_size:, bound: block_size)
      @image = image
      @work = work
      @block = block
      @base = block * block_size
      @bound = bound
      @window_at = 0
      @window = "".b
    end

    def revision = bytes(0, 4).unpack1("V")

    # LENGTH bytes at OFFSET of the block, through a window that a forward
    # scan refills. The callers keep the range inside the bound.
    def bytes(offset, length)
      unless offset >= @window_at && offset + length <= @window_at + @window.bytesize
        @window_at = offset
        @window = @image.read(@base + offset, [READ_CHUNK, @bound - offset].min)
        @work.charge_bytes(@window.bytesize)
      end
      @window.byteslice(offset - @window_at, length)
    end

    def volume_offset(offset) = @base + offset

    # Yields each tag and its offset, up to LIMIT. Returns :end when no
    # valid tag follows and :overrun when one's data would pass the limit.
    def each_tag(limit = @bound)
      previous = NO_ADDRESS
      offset = 4
      while offset + 4 <= limit
        @work.charge(1)
        word = bytes(offset, 4).unpack1("N") ^ previous
        return :end if word.anybits?(INVALID_BIT)

        tag = Tag.decode(word)
        return :overrun if offset + 4 + tag.data_bytes > limit

        yield tag, offset
        # A commit's CRC tag says in its lowest type bit which state of the
        # valid bit the erased bytes after it would show.
        previous = tag.commit_crc? && tag.type.odd? ? word ^ INVALID_BIT : word
        offset += 4 + tag.data_bytes
      end
      :end
    end

    # Checks the commits' CRCs, up to the first that fails or, with
    # FIRST_ONLY, up to the first that holds.
    def survey(first_only: false)
      crc = Zlib.crc32(bytes(0, 4))
      commits = 0
      valid_end = 0
      open_tags = 0
      forward_at = nil
      open_forward_at = nil
      bad_crc = false

      ending = each_tag do |tag, offset|
        crc = Zlib.crc32(bytes(offset, 4), crc)
        unless tag.commit_crc?
          open_forward_at = offset + 4 if tag.type == 0x5ff && tag.length == 8
          crc = Zlib.crc32(bytes(offset + 4, tag.data_bytes), crc)
          open_tags += 1
          next
        end

        bad_crc = !commit_holds?(tag, offset, crc)
        break if bad_crc

        commits += 1
        valid_end = offset + 4 + tag.length
        forward_at = open_forward_at
        break if first_only

        crc = 0
        open_tags = 0
        open_forward_at = nil
      end

      torn = if bad_crc then "a commit fails its CRC"
             elsif ending == :overrun then "a tag's data passes the block's end"
             elsif !first_only && open_tags.positive? then "a commit has no CRC"
             end
      Survey.new(commits:, valid_end:, forward_at:, torn: torn || forward_mismatch(valid_end, forward_at))
    end

    # Why the scan's end is not that of a finished commit, nil when it is.
    # Without a forward CRC, a tail of one value is unwritten whatever tag it
    # reads as: release 2.0.0 stores a padding length that has lost its high
    # bits, so the scan can go on inside the padding.
    def torn_reason(survey)
      return survey.torn if survey.forward_at

      written = written_tail(survey)
      written && (survey.torn || written)
    end

    # Why the bytes after the last commit cannot be unwritten, when it has no
    # forward CRC to say so; nil when they can.
    private def written_tail(survey)
      return if survey.forward_at || survey.valid_end == @bound

      erased = bytes(survey.valid_end, 1)
      @image.each_chunk(volume_offset(survey.valid_end), @bound - survey.valid_end) do |chunk|
        return "the bytes after the last commit are not erased" unless chunk == erased * chunk.bytesize
      end
      nil
    end

    # littlefs leaves out the final inversion zlib applies.
    private def commit_holds?(tag, offset, crc) =
      TAG_TYPES.fetch(tag.type).lengths.cover?(tag.length) &&
        bytes(offset + 4, 4).unpack1("V") == crc ^ 0xffffffff

    private def forward_mismatch(valid_end, forward_at)
      return unless forward_at

      length, expected = bytes(forward_at, 8).unpack("VV")
      return "the forward CRC passes the block's end" if valid_end + length > @bound

      crc = 0
      @image.each_chunk(volume_offset(valid_end), length) { crc = Zlib.crc32(_1, crc) }
      "the bytes after the last commit fail its forward CRC" unless crc ^ 0xffffffff == expected
    end
  end

  # What an entry's structure tag names: a directory's first pair, the
  # volume offset of inline content, or a skip list's last block.
  Directory = Data.define(:pair) do
    def to_s = "directory #{pair.join(' ')}"
  end
  Inline = Data.define(:position, :size) do
    def to_s = "inline #{size}"
  end
  SkipList = Data.define(:head, :size) do
    def to_s = "skip-list #{head} size #{size}"
  end

  # An entry of a pair's current state. ATTRIBUTES maps a kind to a length.
  Entry = Data.define(:kind, :name, :structure, :attributes) do
    def superblock? = kind == :superblock
    def directory? = kind == :directory

    def to_s
      attributes_text = attributes.map { |kind, length| format(" attribute %02X length %d", kind, length) }.join
      "#{kind || 'none'} #{name ? LfsDump.escape(name) : '-'} #{structure || 'none'}#{attributes_text}"
    end
  end
  EMPTY_ENTRY = Entry.new(kind: nil, name: nil, structure: nil, attributes: {}.freeze)

  Tail = Data.define(:hard, :pair) do
    def to_s = "#{hard ? 'hard' : 'soft'} #{pair.join(' ')}"
  end

  # The global state, or one pair's delta of it.
  State = Data.define(:word, :pair) do
    def ^(other) = with(word: word ^ other.word, pair: pair.zip(other.pair).map { |a, b| a ^ b })

    def list_out_of_step? = word.anybits?(INVALID_BIT)
    def move_type = (word >> 20) & 0x7ff
    def move? = move_type == 0x4ff
    def move_id = (word >> 10) & 0x3ff
    def reserved = word & 0x3ff
    def to_s = format("%<word>08X %<first>d %<second>d", word:, first: pair[0], second: pair[1])
  end
  NO_STATE = State.new(word: 0, pair: [0, 0].freeze)

  KINDS = { 0x001 => :file, 0x002 => :directory, 0x0ff => :superblock }.freeze

  # Builds a pair's state by applying the tags of its valid commits in order.
  class Replay
    attr_reader :entries, :tail, :delta, :longest_attribute

    def initialize(log)
      @log = log
      @entries = []
      @tail = nil
      @delta = NO_STATE
      @longest_attribute = 0
    end

    def apply(tag, offset)
      rule = tag.find_rule
      raise Unsupported, "tag type #{format('%03X', tag.type)}" unless rule
      raise Corrupt, "#{rule.name} tag of length #{tag.length}" unless rule.lengths.cover?(tag.length)

      data = @log.bytes(offset + 4, tag.data_bytes)
      case tag.type
      when 0x001, 0x002, 0x0ff then name(tag, data)
      when 0x200 then change(tag.id, structure: Directory.new(pair: data.unpack("VV")))
      when 0x201
        change(tag.id, structure: Inline.new(position: @log.volume_offset(offset + 4), size: tag.length))
      when 0x202 then data.unpack("VV").then { |head, size| change(tag.id, structure: SkipList.new(head:, size:)) }
      when 0x300..0x3ff then attribute(tag)
      when 0x401 then create(tag.id)
      when 0x4ff then delete(tag.id)
      when 0x600, 0x601 then @tail = Tail.new(hard: tag.type.odd?, pair: data.unpack("VV"))
      when 0x7ff then data.unpack("VVV").then { |word, *pair| @delta = State.new(word:, pair:) }
      end
    end

    # A rewritten log has no create tags, so a name past the end makes room.
    private def name(tag, data)
      grow(tag.id + 1)
      change(tag.id, kind: KINDS.fetch(tag.type), name: data)
    end

    private def grow(count)
      raise Corrupt, "more than #{ENTRIES_MAX} entries" if count > ENTRIES_MAX

      @entries.fill(EMPTY_ENTRY, @entries.size...count) if count > @entries.size
    end

    private def change(id, **fields)
      raise Corrupt, "a tag for missing entry #{id}" unless id < @entries.size

      @entries[id] = @entries[id].with(**fields)
    end

    private def attribute(tag)
      raise Corrupt, "a tag for missing entry #{tag.id}" unless tag.id < @entries.size

      kind = tag.type & 0xff
      @longest_attribute = [@longest_attribute, tag.data_bytes].max
      rest = @entries[tag.id].attributes.reject { |other, _| other == kind }
      change(tag.id, attributes: tag.removal? ? rest : rest.merge(kind => tag.length))
    end

    private def create(id)
      raise Corrupt, "a create at #{id} of #{@entries.size} entries" if id > @entries.size
      raise Corrupt, "more than #{ENTRIES_MAX} entries" if @entries.size == ENTRIES_MAX

      @entries.insert(id, EMPTY_ENTRY)
    end

    private def delete(id)
      raise Corrupt, "a delete at #{id} of #{@entries.size} entries" unless id < @entries.size

      @entries.delete_at(id)
    end
  end

  # A pair's current state. BLOCKS is the pair as recorded, CURRENT the block
  # that holds the state, TORN the reason it is torn or nil.
  Pair = Data.define(:blocks, :current, :revisions, :survey, :entries, :tail, :delta, :longest_attribute, :torn) do
    def key = blocks.minmax
    def superblock? = entries.any?(&:superblock?)
    def shares_block?(other) = blocks.intersect?(other)

    def to_s
      "pair #{blocks.join(' ')} current #{current} revisions #{revisions.join(' ')} commits #{survey.commits} " \
        "end #{survey.valid_end} entries #{entries.size} tail #{tail || 'none'} delta #{delta}" \
        "#{" torn: #{torn}" if torn}"
    end
  end

  # What the superblock's configuration records, defaults filled in.
  Configuration = Data.define(:minor, :block_size, :block_count, :name_max, :file_max, :attribute_max) do
    def self.decode(data)
      version, block_size, block_count, name_max, file_max, attribute_max = data.unpack("V6")
      major = version >> 16
      minor = version & 0xffff
      raise Unsupported, "disk version #{major}.#{minor}" unless major == 2 && minor <= 1
      raise Corrupt, "a block size of #{block_size}" if block_size < BLOCK_SIZE_MIN
      raise Corrupt, "a block count of #{block_count}" unless BLOCK_COUNT_RANGE.cover?(block_count)
      raise Corrupt, "a name maximum of #{name_max}" if name_max > VARIABLE_MAX
      raise Corrupt, "a file maximum of #{file_max}" if file_max > FILE_MAX
      raise Corrupt, "an attribute maximum of #{attribute_max}" if attribute_max > VARIABLE_MAX

      new(minor:, block_size:, block_count:, name_max: name_max.zero? ? NAME_MAX_DEFAULT : name_max,
          file_max: file_max.zero? ? FILE_MAX : file_max,
          attribute_max: attribute_max.zero? ? VARIABLE_MAX : attribute_max)
    end
  end

  # Where a skip list keeps its bytes, for one block size.
  Geometry = Data.define(:block_size) do
    # The file block that holds byte OFFSET.
    def file_block(offset)
      data = block_size - 8
      index = offset / data
      index.zero? ? 0 : (offset - 4 * (ones(index - 1) + 2)) / data
    end

    def block_count(size) = size.zero? ? 0 : file_block(size - 1) + 1
    def pointer_count(block) = block.zero? ? 0 : trailing_zeros(block) + 1
    def capacity(block) = block_size - 4 * pointer_count(block)

    private def ones(number) = number.digits(2).sum
    private def trailing_zeros(number) = (number & -number).bit_length - 1
  end

  # Which blocks have an owner. Runs of blocks are kept as packed integers,
  # the first block above RUN_BITS of length, so a large file costs little.
  class Claims
    RUN_BITS = 26

    attr_reader :total

    def initialize(block_count)
      @block_count = block_count
      @total = 0
      @runs = []
      @owners = []
    end

    # The total is held to the volume as claims arrive, so no more than one
    # volume of content is ever read, however many files name the same blocks.
    def add(first, length, owner)
      @total += length
      raise Corrupt, "#{owner}: more blocks are in use than the volume has" if @total > @block_count

      @runs << (first << RUN_BITS | length)
      @owners << owner
    end

    def add_blocks(blocks, owner) =
      blocks.slice_when { |before, after| after != before + 1 }.each { add(_1.first, _1.size, owner) }

    # A text for each run that starts inside the furthest-reaching run
    # before it.
    def overlaps
      furthest = nil
      furthest_end = 0
      (0...@runs.size).sort_by { @runs[_1] }.filter_map do |index|
        first = @runs[index] >> RUN_BITS
        last = first + (@runs[index] & ((1 << RUN_BITS) - 1))
        text = "block #{first} belongs to #{@owners[furthest]} and #{@owners[index]}" if first < furthest_end
        if last > furthest_end
          furthest = index
          furthest_end = last
        end
        text
      end
    end
  end

  # An entry the walk of the tree met. SUM is a file's SHA-256.
  Item = Data.define(:path, :entry, :sum) do
    def line
      return "d - - #{LfsDump.escape(path)}" if entry.directory?

      "f #{entry.structure.size} #{sum} #{LfsDump.escape(path)}"
    end
  end

  # A directory being walked: the entries of its pair that are still to
  # come, the pair's tail, and the last name met.
  Frame = Struct.new(:path, :entries, :tail, :last_name)

  # An open volume. Opening finds the block size, walks the list and collects
  # the global state; examine then walks the tree and checks everything.
  class Volume
    attr_reader :configuration, :pairs, :chain_length, :state, :items, :problems, :allocated_blocks

    def initialize(image:, work:, force: false)
      @image = image
      @work = work
      @force = force
      @problems = []
      @items = []
      @torn_pairs = {}
      Probe.check(image, work) unless force
      assume_block_size(discover_block_size)
      open_list
    end

    # Checks the tree and every rule of verification. The problems and items
    # hold the result.
    def examine
      @claims = Claims.new(configuration.block_count)
      @claimed_pairs = {}
      @move_found = false
      check_state
      check_list
      walk_tree
      @problems.concat(@claims.overlaps)
      reconcile unless state.list_out_of_step?
      @allocated_blocks = @claims.total
      self
    end

    # Why the volume is interrupted, empty when it is not. Torn pairs of the
    # tree that are not on the list are known only after examine.
    def reasons
      [("a move of entry #{state.move_id} of pair #{state.pair.join(' ')} is unfinished" if state.move?),
       ("the list and the tree may disagree" if state.list_out_of_step?)].compact +
        @torn_pairs.map { |key, reason| "pair #{key.join(' ')} is torn: #{reason}" }
    end

    def verdict
      return "broken" if problems.any?

      reasons.any? ? "interrupted" : "clean"
    end

    # Yields the content of a file's entry in chunks.
    def each_content(entry, &)
      case entry.structure
      in Inline(position:, size:) then @image.each_chunk(position, size, &)
      in SkipList then each_block_content(entry.structure, skip_list_blocks(entry.structure), &)
      end
    end

    def log(block) = Log.new(image: @image, work: @work, block:, block_size: @block_size)

    # Until the list gives the block count, only the image bounds an address.
    private def assume_block_size(size)
      @block_size = size
      @geometry = Geometry.new(block_size: size)
      @blocks_present = @image.size / size
      @address_limit = @blocks_present
      @torn_pairs = {}
    end

    # The block size the first commit of a superblock block records, taken
    # from block 0 or else from the smallest power of two that names itself,
    # in block 1 or in the pair the superblock was moved to.
    private def discover_block_size
      size = find_recorded_size(offset: 0, bound: @image.size)
      return size if size

      DISCOVERY_SHIFTS.map { 1 << _1 }.take_while { _1 < @image.size }.each do |candidate|
        bound = [candidate, @image.size - candidate].min
        return candidate if find_recorded_size(offset: candidate, bound:) == candidate
        return candidate if moved_superblock?(candidate)
      end
      raise Corrupt, "no valid superblock"
    end

    # Whether, with blocks of SIZE bytes, the first pair is only a hard tail
    # to a pair whose superblock records SIZE. Another size reads other data
    # there, which is corrupt or unsupported rather than an answer.
    private def moved_superblock?(size)
      return false if @image.size < 2 * size

      assume_block_size(size)
      first = load_pair([0, 1])
      return false unless first.entries.empty? && first.tail&.hard

      moved = load_pair(first.tail.pair)
      moved.superblock? && read_configuration(moved).block_size == size
    rescue Corrupt, Unsupported
      false
    end

    # The block size recorded by the first commit at OFFSET, nil when that is
    # no superblock's.
    private def find_recorded_size(offset:, bound:)
      return if bound < 8

      # A block number and size that put the log at OFFSET.
      place = offset.zero? ? { block: 0, block_size: 1 } : { block: 1, block_size: offset }
      log = Log.new(image: @image, work: @work, bound:, **place)
      log.each_tag do |tag, tag_offset|
        return unless tag.type == 0x0ff && tag.id.zero? && tag.length == 8
        return unless format_name?(log.bytes(tag_offset + 4, 8))

        break
      end
      survey = log.survey(first_only: true)
      return if survey.commits.zero?

      size = nil
      log.each_tag(survey.valid_end) do |tag, tag_offset|
        next unless tag.type == 0x201 && tag.id.zero? && tag.length == CONFIGURATION_BYTES

        size = log.bytes(tag_offset + 8, 4).unpack1("V")
      end
      return if size.nil?
      raise Corrupt, "a block size of #{size}" if offset.zero? && size < BLOCK_SIZE_MIN

      size
    end

    private def format_name?(name) = @force || name == FORMAT_NAME

    # Follows the tails from blocks 0 and 1. The chain is the leading pairs
    # that hold a superblock entry, after a first pair that may have lost its
    # own to the next and kept only the hard tail; the block count comes from its last pair,
    # so until then only the image's own size bounds an address.
    private def open_list
      @pairs = []
      @chain_length = 0
      blocks = [0, 1]
      while blocks
        raise Corrupt, "the list is longer than half the volume" if pairs.size >= @blocks_present / 2

        pair = load_pair(blocks)
        if pair.superblock?
          extend_chain(pair)
        elsif pairs.empty? && pair.entries.empty? && pair.tail&.hard
          @chain_length += 1
        end
        pairs << pair
        blocks = pair.tail&.pair
      end
      raise Corrupt, "the list has no superblock entry" unless configuration

      @address_limit = [@blocks_present, configuration.block_count].min
      pairs.each { check_addresses(_1.blocks) }
      @state = pairs.map(&:delta).reduce(NO_STATE, :^)
    end

    private def extend_chain(pair)
      unless chain_length == pairs.size
        raise Corrupt, "pair #{pair.blocks.join(' ')} holds a superblock entry outside the chain"
      end

      before = pairs.last
      if before && !(before.entries.all?(&:superblock?) && before.tail.hard)
        raise Corrupt, "superblock pair #{before.blocks.join(' ')} holds more than its superblock entry"
      end

      @configuration = read_configuration(pair)
      @chain_length += 1
    end

    private def read_configuration(pair)
      entry = pair.entries.first
      raise Corrupt, "the superblock entry is not entry 0" unless entry.superblock?
      raise Corrupt, "more than one superblock entry" unless pair.entries.one?(&:superblock?)
      raise Corrupt, "the superblock's name is #{LfsDump.escape(entry.name)}" unless format_name?(entry.name)
      unless entry.structure in Inline(size: CONFIGURATION_BYTES)
        raise Corrupt, "the superblock's configuration is #{entry.structure || 'missing'}"
      end

      configuration = Configuration.decode(@image.read(entry.structure.position, CONFIGURATION_BYTES))
      unless configuration.block_size == @block_size
        raise Corrupt, "a superblock records block size #{configuration.block_size}, not #{@block_size}"
      end

      configuration
    end

    private def check_addresses(blocks)
      raise Corrupt, "pair #{blocks.join(' ')} names one block twice" if blocks.uniq.one?

      blocks.each { check_address(_1) }
    end

    private def check_address(block)
      return if block < @address_limit

      limit = configuration&.block_count
      raise Corrupt, "block #{block} is past the end of the truncated image" if limit && block < limit

      raise Corrupt, "block address #{block} is out of range"
    end

    # Loads a pair's current state: the block with the newer revision when it
    # has a valid commit, else the other one.
    private def load_pair(blocks)
      @work.charge(1)
      check_addresses(blocks)
      logs = blocks.map { log(_1) }
      revisions = logs.map(&:revision)
      ahead = (revisions[1] - revisions[0]) % (1 << 32)
      undecided = ahead.zero? || ahead == 1 << 31
      logs.reverse! if !undecided && ahead < 1 << 31

      newer, older = logs
      survey = newer.survey
      current = newer
      if survey.commits.zero?
        current = older
        survey = older.survey
        raise Corrupt, "pair #{blocks.join(' ')} has no valid commit" if survey.commits.zero?

        torn = "the newer block #{newer.block} has no valid commit"
      end
      torn ||= "neither block is newer" if undecided
      torn ||= current.torn_reason(survey)
      @torn_pairs[blocks.minmax] = torn if torn
      replay(current, survey:, blocks:, revisions:, torn:)
    end

    private def replay(log, survey:, blocks:, revisions:, torn:)
      replay = Replay.new(log)
      log.each_tag(survey.valid_end) { |tag, offset| replay.apply(tag, offset) }
      replay.entries.each_with_index { |entry, id| check_entry(entry, id) }
      tail = replay.tail unless replay.tail&.pair&.include?(NO_ADDRESS)
      Pair.new(blocks:, current: log.block, revisions:, survey:, entries: replay.entries.freeze, tail:,
               delta: replay.delta, longest_attribute: replay.longest_attribute, torn:)
    rescue Corrupt, Unsupported => e
      raise e.class, "pair #{blocks.join(' ')}: #{e.message}"
    end

    # The rules for an entry that need no superblock.
    private def check_entry(entry, id)
      raise Corrupt, "entry #{id} has no name" unless entry.kind
      raise Corrupt, "entry #{id} has no structure" unless entry.structure
      raise Corrupt, "entry #{id} has the wrong structure" unless entry.directory? == entry.structure.is_a?(Directory)
      return if entry.superblock?
      raise Corrupt, "entry #{id} has an empty name" if entry.name.empty?
      raise Corrupt, "entry #{id} has a name with NUL or /" if entry.name.match?(%r{[\0/]}n)
    end

    # The rules that need the superblock's limits.
    private def check_limits(entry, path)
      if entry.name.bytesize > configuration.name_max
        raise Corrupt, "#{LfsDump.escape(path)}: a name of #{entry.name.bytesize} bytes"
      end
      return if entry.directory?

      size = entry.structure.size
      raise Corrupt, "#{LfsDump.escape(path)}: a size of #{size}" if size > configuration.file_max
      return unless entry.structure.is_a?(SkipList) && @geometry.block_count(size) > configuration.block_count

      raise Corrupt, "#{LfsDump.escape(path)}: more blocks than the volume has"
    end

    private def check_state
      problems << "global state #{state} has an unknown move type" unless [0, 0x4ff].include?(state.move_type)
      problems << "global state #{state} has bits set below the move's id" unless state.reserved.zero?
    end

    private def check_list
      volume_bytes = configuration.block_count * @block_size
      problems << "the image holds #{@image.size} of #{volume_bytes} bytes" if @image.size < volume_bytes
      pairs.each do |pair|
        next unless pair.longest_attribute > configuration.attribute_max

        problems << "pair #{pair.blocks.join(' ')} has an attribute of #{pair.longest_attribute} bytes"
      end
    end

    # Walks the tree in directory order with a stack of its own, since a
    # hostile tree can be deeper than Ruby's.
    private def walk_tree
      pairs.first(chain_length - 1).each { claim_pair(_1.blocks) }
      frames = [enter_directory("".b, pairs[chain_length - 1].blocks)].compact
      while (frame = frames.last)
        if (entry = frame.entries.shift)
          child = visit(frame, entry)
          frames << child if child
        elsif frame.tail&.hard
          frame.tail = nil unless guard { next_pair(frame) }
        else
          frames.pop
        end
      end
      return if @move_found || !state.move? || state.list_out_of_step?

      problems << "the unfinished move names a missing entry"
    end

    # Runs the block and returns its value. A broken rule in it is recorded
    # and gives nil, so the walk can step over its cause.
    private def guard
      yield
    rescue Corrupt, Unsupported => e
      problems << e.message
      nil
    end

    private def enter_directory(path, blocks)
      frame = Frame.new(path, [], Tail.new(hard: true, pair: blocks), nil)
      guard { next_pair(frame) } && frame
    end

    # Moves FRAME on to the pair its tail names. The blocks are claimed
    # before they are read, which ends every loop.
    private def next_pair(frame)
      blocks = frame.tail.pair
      check_addresses(blocks)
      claim_pair(blocks)
      pair = load_pair(blocks)
      if pair.superblock? && !pairs[chain_length - 1].shares_block?(blocks)
        raise Corrupt, "pair #{blocks.join(' ')} holds a superblock entry outside the chain"
      end

      frame.entries = visible_entries(pair)
      frame.tail = pair.tail
      true
    end

    private def claim_pair(blocks)
      owner = "pair #{blocks.join(' ')}"
      blocks.each do |block|
        other = @claimed_pairs[block]
        raise Corrupt, "block #{block} belongs to pair #{other.join(' ')} and #{owner}" if other
      end
      blocks.each do |block|
        @claimed_pairs[block] = blocks
        @claims.add(block, 1, owner)
      end
    end

    # The entries of a pair without the superblock's and without the source
    # of an unfinished move, whose destination shows the file.
    private def visible_entries(pair)
      entries = pair.entries.dup
      if state.move? && pair.shares_block?(state.pair) && state.move_id < entries.size
        @move_found = true
        entries.delete_at(state.move_id)
      end
      entries.reject(&:superblock?)
    end

    # Lists and checks one entry. Returns the frame of a directory to enter.
    private def visit(frame, entry)
      path = frame.path + "/".b + entry.name
      @work.charge_bytes(path.bytesize)
      if frame.last_name && !LfsDump.precedes?(frame.last_name, entry.name)
        problems << "#{LfsDump.escape(path)} is out of order after #{LfsDump.escape(frame.last_name)}"
      end
      frame.last_name = entry.name
      within_limits = guard do
        check_limits(entry, path)
        true
      end
      return unless within_limits

      if entry.directory?
        items << Item.new(path:, entry:, sum: nil)
        return enter_directory(path, entry.structure.pair)
      end
      guard { items << Item.new(path:, entry:, sum: hash_file(entry, path)) }
      nil
    end

    # A file's blocks are claimed before its content is read.
    private def hash_file(entry, path)
      digest = Digest::SHA256.new
      owner = LfsDump.escape(path)
      if entry.structure.is_a?(SkipList)
        blocks = skip_list_blocks(entry.structure) { problems << "#{owner}: #{_1}" }
        @claims.add_blocks(blocks, owner)
        each_block_content(entry.structure, blocks) { digest.update(_1) }
      else
        each_content(entry) { digest.update(_1) }
      end
      digest.hexdigest
    rescue Corrupt => e
      raise Corrupt, "#{owner}: #{e.message}"
    end

    # A skip list's blocks in file order, found by following pointer 0 of
    # each from the last. Pointer x of file block k names block k - 2**x,
    # which the walk meets before any other block with a pointer x, so one
    # expected address for each x is enough to check them all. A pointer that
    # disagrees is yielded as a text.
    private def skip_list_blocks(skip_list)
      count = @geometry.block_count(skip_list.size)
      addresses = Array.new(count)
      expected = {}
      address = skip_list.head
      (count - 1).downto(0) do |index|
        check_address(address)
        raise Corrupt, "file block #{index} is block #{address}, the superblock's" if address < 2

        addresses[index] = address
        expected.each do |level, (target, recorded)|
          next unless target == index && recorded != address

          yield "a pointer #{level} names block #{recorded}, not #{address}, for file block #{index}" if block_given?
        end
        pointer_count = @geometry.pointer_count(index)
        @work.charge(1 + pointer_count)
        pointers = @image.read(address * @block_size, 4 * pointer_count).unpack("V*")
        pointers.each_with_index { |recorded, level| expected[level] = [index - (1 << level), recorded] }
        address = pointers.first
      end
      addresses
    end

    private def each_block_content(skip_list, blocks, &)
      left = skip_list.size
      blocks.each_with_index do |address, index|
        capacity = @geometry.capacity(index)
        length = [left, capacity].min
        @image.each_chunk(address * @block_size + @block_size - capacity, length, &)
        left -= length
      end
    end

    # The pairs of the list against those of the chain and the tree.
    private def reconcile
      listed = pairs.map(&:key).tally
      claimed = @claimed_pairs.values.map(&:minmax).uniq
      problems.concat(listed.filter_map { |key, times| "pair #{key.join(' ')} is listed #{times} times" if times > 1 })
      problems.concat((listed.keys - claimed).map { "pair #{_1.join(' ')} is on the list and not in the tree" })
      problems.concat((claimed - listed.keys).map { "pair #{_1.join(' ')} is in the tree and not on the list" })
    end
  end

  # The signature test on the first bytes of the volume.
  module Probe
    module_function

    def check(image, work)
      return if first_pair_at?(image, work, 0) || in_second_block?(image, work)
      raise Unsupported, "littlefs version 1" if version_1?(image)

      raise NoSignature, "no littlefs signature"
    end

    def signature_at?(image, offset) = find_bytes(image, offset + 4, SIGNATURE.bytesize) == SIGNATURE

    def first_pair_at?(image, work, offset) =
      signature_at?(image, offset) || moved_tail_at?(image, work, offset)

    # The first pair after its superblock was moved: a sealed commit that
    # begins with a hard tail.
    def moved_tail_at?(image, work, offset)
      return false unless find_bytes(image, offset + 4, 4) == MOVED_TAIL

      bound = [image.size - offset, 1 << PROBE_SHIFTS.max].min
      # A block number and size that put the log at OFFSET.
      place = offset.zero? ? { block: 0, block_size: 1 } : { block: 1, block_size: offset }
      Log.new(image:, work:, bound:, **place).survey(first_only: true).commits.positive?
    end

    # A power loss while block 0 was rewritten leaves it blank or cut inside
    # the signature, and the volume whole in block 1. A boot signature marks a
    # partitioned disk.
    def in_second_block?(image, work) =
      cut_signature?(find_bytes(image, 4, SIGNATURE.bytesize)) && find_bytes(image, 510, 2) != BOOT_SIGNATURE &&
        PROBE_SHIFTS.any? { first_pair_at?(image, work, 1 << _1) }

    def cut_signature?(bytes)
      return false unless bytes

      written = bytes.sub(/\xff+\z/n, "")
      SIGNATURE.start_with?(written) || SIGNATURE.start_with?("#{written}\xff".b)
    end

    def version_1?(image) =
      find_bytes(image, 16, 1) == VERSION_1_TYPE && find_bytes(image, 40, 8) == FORMAT_NAME

    # The bytes, nil when the image is too short to have them.
    def find_bytes(image, offset, length) = offset + length <= image.size ? image.read(offset, length) : nil
  end

  module_function

  # Bytes outside 21 to 7E, and the backslash, as \xHH.
  def escape(bytes) = bytes.b.gsub(/[^\x21-\x5b\x5d-\x7e]/n) { format("\\x%02X", _1.ord) }

  # The order littlefs keeps names in: by unsigned bytes, but a name that is
  # a proper prefix of another comes after it, so "ab" precedes "a".
  def precedes?(name, other)
    return name.bytesize > other.bytesize if name.start_with?(other) || other.start_with?(name)

    name < other
  end

  # Opens the volume in the file PATH and yields it while the file is open.
  def open(path, offset: 0, force: false, work: WORK_DEFAULT)
    File.open(path, "rb") do |file|
      budget = Work.new(work)
      yield Volume.new(image: Image.new(file:, offset:, work: budget), work: budget, force:)
    end
  end

  Options = Data.define(:offset, :force, :work, :list, :pairs, :entries, :tags, :pair)
  EXIT_STATUS = { "clean" => 0, "broken" => 1, "interrupted" => 3 }.freeze

  # The command line's output.
  module Report
    module_function

    def print(volume, options)
      print_volume(volume)
      print_pairs(volume, options) if options.pairs || options.entries || options.tags
      print_findings(volume, $stdout)
      puts "verdict #{volume.verdict}"
    end

    def print_volume(volume)
      configuration = volume.configuration
      files, directories = volume.items.partition { !_1.entry.directory? }
      { "disk-version" => "2.#{configuration.minor}", "block-size" => configuration.block_size,
        "block-count" => configuration.block_count, "name-max" => configuration.name_max,
        "file-max" => configuration.file_max, "attribute-max" => configuration.attribute_max,
        "superblock-pairs" => volume.chain_length, "listed-pairs" => volume.pairs.size,
        "directories" => directories.size, "files" => files.size, "global-state" => volume.state }
        .each { |name, value| puts "#{name} #{value}" }
      return unless volume.verdict == "clean"

      puts "allocated-blocks #{volume.allocated_blocks}"
      puts "free-blocks #{configuration.block_count - volume.allocated_blocks}"
    end

    def print_pairs(volume, options)
      volume.pairs.each do |pair|
        next if options.pair && !pair.blocks.include?(options.pair)

        puts pair
        pair.entries.each_with_index { |entry, id| puts "  entry #{id} #{entry}" } if options.entries
        pair.blocks.each { print_tags(volume.log(_1), pair) } if options.tags
      end
    end

    def print_tags(log, pair)
      survey = log.survey
      puts "  block #{log.block} revision #{log.revision} #{log.block == pair.current ? 'current' : 'other'}"
      ending = log.each_tag do |tag, offset|
        puts "    #{offset} #{tag}#{' uncommitted' if offset >= survey.valid_end}"
      end
      torn = " torn: #{survey.torn}" if survey.torn
      puts "    #{ending} commits #{survey.commits} valid to #{survey.valid_end}#{torn}"
    end

    def print_findings(volume, out)
      volume.reasons.each { out.puts "interrupted: #{_1}" }
      volume.problems.each { out.puts "problem: #{_1}" }
    end
  end

  def parse_options(arguments)
    values = { offset: 0, force: false, work: WORK_DEFAULT, list: false, pairs: false, entries: false, tags: false,
               pair: nil }
    parser = OptionParser.new("usage: lfsdump.rb [options] IMAGE") do |options|
      options.on("--offset BYTES", Integer)
      options.on("--force")
      options.on("--work UNITS", Integer)
      options.on("--ls")
      options.on("--pairs")
      options.on("--entries")
      options.on("--tags")
      options.on("--pair BLOCK", Integer)
    end
    given = {}
    rest = parser.parse(arguments, into: given)
    raise OptionParser::ParseError, "one image is needed" unless rest.one?
    raise OptionParser::InvalidArgument, "--offset is negative" if given.fetch(:offset, 0).negative?

    given[:list] = given.delete(:ls) if given.key?(:ls)
    [rest.first, Options.new(**values, **given)]
  end

  # Runs the command and returns its exit status.
  def main(arguments)
    path, options = parse_options(arguments)
    LfsDump.open(path, offset: options.offset, force: options.force, work: options.work) do |volume|
      volume.examine
      if options.list
        volume.items.each { puts _1.line }
        Report.print_findings(volume, $stderr)
      else
        Report.print(volume, options)
      end
      EXIT_STATUS.fetch(volume.verdict)
    end
  rescue WorkExceeded => e
    warn "lfsdump: #{e.message}"
    4
  rescue Error => e
    warn "lfsdump: #{e.message}"
    1
  rescue OptionParser::ParseError, EOFError, SystemCallError => e
    warn "lfsdump: #{e.message}"
    2
  end
end

exit LfsDump.main(ARGV) if $PROGRAM_NAME == __FILE__
