/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <strings.h>

#include "fsimg-endian.h"
#include "fsimg.h"
#include "host.h"

/* The smallest block the format allows; every legal block size recorded by a
 * superblock past block 0 is a power of two, so its block starts at a
 * multiple of this.
 */
#define MIN_BLOCK_BYTES	128
/* How far the discovery walk looks into a block: a first commit's superblock
 * entry leads it, so this bounds the cost and not what is found.
 */
#define DISCOVERY_BYTES	4096

#define TAG_CONFIG	0x201u		/* inline content; id 0 holds the superblock's */
#define TAG_CRC		0x500u		/* 0x500 or 0x501, by the low bit */
#define CONFIG_BYTES	24

/* Each input is a complete volume, with bounded traversal and payload reads. */
typedef struct fuzz_input {
	const uint8_t	*data;
	size_t		 size;
} fuzz_input_t;

/* One tag of a metadata log, its XOR with the preceding tag undone. */
typedef struct log_tag {
	uint32_t	 word;
	uint32_t	 type;
	uint32_t	 id;
	size_t		 length;	/* data bytes after the tag */
} log_tag_t;

static fsimg_status_t fuzz_size(void *, uint64_t *, fsimg_error_t *);
static fsimg_status_t fuzz_read(void *, uint64_t, void *, size_t, size_t *,
    fsimg_error_t *);
static void read_content(fsimg_reader_t *, const fsimg_entry_t *, size_t *);
static void exercise(const uint8_t *, size_t, const char *, uint32_t);
static uint32_t crc_bytes(uint32_t, const uint8_t *, size_t);
static bool next_tag(const uint8_t *, size_t, size_t, uint32_t, log_tag_t *);
static uint32_t recorded_block_size(const uint8_t *, size_t);
static void reseal_block(uint8_t *, size_t);
static void reseal(uint8_t *, size_t);
static void exercise_all(const uint8_t *, size_t);
int LLVMFuzzerTestOneInput(const uint8_t *, size_t);

static fsimg_status_t
fuzz_size(void *argument, uint64_t *out, fsimg_error_t *error FSIMG_UNUSED)
{
	*out = ((fuzz_input_t *)argument)->size;
	return (FSIMG_OK);
}

static fsimg_status_t
fuzz_read(void *argument, uint64_t offset, void *buffer, size_t length,
    size_t *transferred, fsimg_error_t *error FSIMG_UNUSED)
{
	fuzz_input_t *input = argument;

	if (offset > input->size || length > input->size - offset)
		abort();
	if (length != 0)
		bcopy(input->data + (size_t)offset, buffer, length);
	*transferred = length;
	return (FSIMG_OK);
}

/* Read each file sequentially in 4 KiB steps, so the skip list resolves
 * positions all along the file. The byte allowance bounds delivery
 * independently of the metadata work limit. A failed range or read ends this
 * entry; successful ones must make progress.
 */
static void
read_content(fsimg_reader_t *reader, const fsimg_entry_t *entry,
    size_t *budget)
{
	unsigned char bytes[4096];
	fsimg_range_t range;
	uint64_t offset = 0;
	size_t count, length;

	if (entry->kind != FSIMG_ENTRY_FILE)
		return;
	while (offset < entry->size && *budget != 0) {
		if (fsimg_reader_next_range(reader, offset, &range,
		    NULL) != FSIMG_OK)
			break;
		if (range.offset != offset || range.length == 0 ||
		    range.length > entry->size - offset)
			abort();
		length = *budget < sizeof(bytes) ? *budget : sizeof(bytes);
		if (range.length < length)
			length = (size_t)range.length;
		if (fsimg_reader_read_at(reader, offset, bytes, length, &count,
		    NULL) != FSIMG_OK)
			break;
		if (count == 0 || count > length)
			abort();
		*budget -= count;
		offset += count;
	}
	/* Read the last byte on its own: it is found from the list's head. */
	if (entry->size != 0 && *budget != 0) {
		(void)fsimg_reader_read_at(reader, entry->size - 1, bytes, 1,
		    &count, NULL);
		(*budget)--;
	}
}

/* List and read the volume, then verify it in a second open, under finite
 * limits; every allocation and descriptor must be released afterwards.
 */
static void
exercise(const uint8_t *data, size_t size, const char *format, uint32_t flags)
{
	fuzz_input_t input = { .data = data, .size = size };
	fsimg_options_t options;
	fsimg_read_options_t read_options;
	fsimg_io_ops_t ops;
	fsimg_ctx_t *ctx;
	fsimg_io_t *io;
	fsimg_reader_t *reader;
	fsimg_verify_report_t report;
	fsimg_stats_t baseline, stats;
	const fsimg_entry_t *entry;
	size_t budget = 16 * 1024 * 1024;

	fsimg_options_init(&options);
	options.memory_bytes = 16 * 1024 * 1024;
	options.scratch_bytes = 16 * 1024 * 1024;
	options.max_entries = 1000;
	options.max_depth = 8;
	options.max_path_bytes = 4096;
	options.max_work = 250000;
	if (fsimg_ctx_new(&options, &ctx, NULL) != FSIMG_OK)
		return;
	fsimg_ctx_get_stats(ctx, &baseline, NULL);
	fsimg_io_ops_init(&ops);
	ops.get_size = fuzz_size;
	ops.read_at = fuzz_read;
	if (fsimg_io_from_callbacks(ctx, &ops, &input, &io, NULL) != FSIMG_OK) {
		fsimg_ctx_free(ctx);
		return;
	}
	fsimg_read_options_init(&read_options);
	read_options.format = format;
	read_options.flags = flags;
	if (fsimg_reader_open(ctx, io, &read_options, &reader,
	    NULL) == FSIMG_OK) {
		while (fsimg_reader_next(reader, &entry, NULL) == FSIMG_OK)
			read_content(reader, entry, &budget);
		fsimg_reader_free(reader);
	}
	if (fsimg_reader_open(ctx, io, &read_options, &reader,
	    NULL) == FSIMG_OK) {
		fsimg_verify(reader, FSIMG_VERIFY_PAYLOAD, &report, NULL);
		fsimg_reader_free(reader);
	}
	fsimg_io_free(io);
	fsimg_ctx_get_stats(ctx, &stats, NULL);
	if (stats.memory_bytes != baseline.memory_bytes ||
	    stats.scratch_bytes != 0 || stats.descriptors != 0)
		abort();
	fsimg_ctx_free(ctx);
}

/* CRC-32 of the design's "The commit scan": reflected, without the final
 * inversion. This and the walk below are written from that section and share
 * no code with the driver.
 */
static uint32_t
crc_bytes(uint32_t crc, const uint8_t *data, size_t size)
{
	for (size_t i = 0; i < size; i++) {
		crc ^= data[i];
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1) != 0 ? 0xedb88320u : 0);
	}
	return (crc);
}

/* Decode the tag at offset, stored XORed with previous. False where the log
 * ends: no room for a tag, a tag marked invalid, or data past the block.
 */
static bool
next_tag(const uint8_t *block, size_t size, size_t offset, uint32_t previous,
    log_tag_t *tag)
{
	if (size - offset < 4)
		return (false);
	tag->word = fsimg_load_be32(block + offset) ^ previous;
	if ((tag->word & 0x80000000u) != 0)
		return (false);
	tag->type = tag->word >> 20;
	tag->id = (tag->word >> 10) & 0x3ff;
	tag->length = tag->word & 0x3ff;
	if (tag->length == 0x3ff)	/* a removal, which has no data */
		tag->length = 0;
	return (tag->length <= size - offset - 4);
}

/* The block size a superblock configuration in the first commit of this block
 * records, or zero without one. CRCs are ignored: they are what a mutation
 * broke and the caller is about to repair.
 */
static uint32_t
recorded_block_size(const uint8_t *block, size_t size)
{
	log_tag_t tag;
	uint32_t previous = UINT32_MAX;

	for (size_t offset = 4; next_tag(block, size, offset, previous, &tag);
	    offset += 4 + tag.length) {
		if ((tag.type & ~1u) == TAG_CRC)
			break;
		if (tag.type == TAG_CONFIG && tag.id == 0 &&
		    tag.length == CONFIG_BYTES)
			return (fsimg_load_le32(block + offset + 4 + 4));
		previous = tag.word;
	}
	return (0);
}

/* Store the CRC of every commit in one block. A data block normally ends the
 * walk at its first tag; one that happens to hold a commit gets four bytes
 * changed, which is one more mutation.
 */
static void
reseal_block(uint8_t *block, size_t size)
{
	log_tag_t tag;
	uint32_t previous = UINT32_MAX, crc;

	crc = crc_bytes(UINT32_MAX, block, 4);
	for (size_t offset = 4; next_tag(block, size, offset, previous, &tag);
	    offset += 4 + tag.length) {
		crc = crc_bytes(crc, block + offset, 4);
		previous = tag.word;
		if ((tag.type & ~1u) != TAG_CRC) {
			crc = crc_bytes(crc, block + offset + 4, tag.length);
			continue;
		}
		if (tag.length < 4)
			return;
		/* Padding follows the CRC and is covered by none. */
		fsimg_store_le32(block + offset + 4, crc);
		crc = UINT32_MAX;
		previous ^= (tag.type & 1) << 31;
	}
}

/* Reseal every block of the volume, under the block size of the first
 * superblock found that records one its own position is a multiple of. The
 * search passes block 0, whose mutated copy may be unusable or, once the
 * superblock has moved, hold no entry.
 */
static void
reseal(uint8_t *data, size_t size)
{
	size_t left;
	uint32_t block_size;

	for (size_t offset = 0; size - offset >= MIN_BLOCK_BYTES;
	    offset += MIN_BLOCK_BYTES) {
		left = size - offset;
		block_size = recorded_block_size(data + offset,
		    left < DISCOVERY_BYTES ? left : DISCOVERY_BYTES);
		if (block_size < MIN_BLOCK_BYTES || block_size > size ||
		    offset % block_size != 0)
			continue;
		for (size_t at = 0; size - at >= block_size; at += block_size)
			reseal_block(data + at, block_size);
		return;
	}
}

/* Read the volume through the automatic probe, forced, and forced with an
 * assumed identity, which accepts a superblock whose signature is damaged.
 */
static void
exercise_all(const uint8_t *data, size_t size)
{
	exercise(data, size, NULL, 0);
	exercise(data, size, "littlefs", 0);
	exercise(data, size, "littlefs", FSIMG_READ_ASSUME_IDENTITY);
}

/* The input is read first as given, which reaches the CRC checks, then, when
 * resealing changed it, as a copy whose commits are valid, which reaches the
 * tags and data the CRCs cover.
 */
int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	uint8_t *copy;

	exercise_all(data, size);
	copy = malloc(size != 0 ? size : 1);
	if (copy == NULL)
		return (0);
	bcopy(data, copy, size);
	reseal(copy, size);
	if (bcmp(copy, data, size) != 0)
		exercise_all(copy, size);
	free(copy);
	return (0);
}
