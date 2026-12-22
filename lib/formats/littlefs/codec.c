/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * The littlefs codecs: tags, pairs, the superblock's configuration, the
 * global state, the log's CRC and the arithmetic of skip lists. Every
 * function is pure; the caller has proved that the bytes it passes exist.
 */

#include "config.h"

#include <string.h>
#include <zlib.h>

#include "fsimg-endian.h"
#include "littlefs.h"

static unsigned	popcount32(uint32_t);
static unsigned	trailing_zeros(uint32_t);

/*
 * Extend a log's running CRC, which starts from LITTLEFS_CRC_SEED. It is
 * zlib's polynomial and bit order without the final inversion zlib applies,
 * so the running value is inverted on the way in and out. length is at most
 * one window, which fits zlib's uInt.
 */
uint32_t
littlefs_crc(uint32_t crc, const void *bytes, size_t length)
{
	return (~(uint32_t)crc32((uLong)(uint32_t)~crc, bytes, (uInt)length));
}

littlefs_tag_t
littlefs_tag_decode(uint32_t tag)
{
	return ((littlefs_tag_t){
		.type = (uint16_t)(tag >> 20 & 0x7ff),
		.id = (uint16_t)(tag >> 10 & 0x3ff),
		.length = (uint16_t)(tag & 0x3ff)
	});
}

uint32_t
littlefs_tag_encode(unsigned type, unsigned id, unsigned length)
{
	return ((uint32_t)type << 20 | (uint32_t)id << 10 | (uint32_t)length);
}

/* The bytes of data that follow a tag. */
size_t
littlefs_tag_data(littlefs_tag_t tag)
{
	return (tag.length == LITTLEFS_LENGTH_NONE ? 0 : tag.length);
}

littlefs_pair_t
littlefs_pair_decode(const unsigned char *raw)
{
	return ((littlefs_pair_t){
		.block = { fsimg_load_le32(raw), fsimg_load_le32(raw + 4) }
	});
}

/* Whether a tail names no pair. */
bool
littlefs_pair_null(littlefs_pair_t pair)
{
	return (pair.block[0] == LITTLEFS_ADDRESS_NULL ||
	    pair.block[1] == LITTLEFS_ADDRESS_NULL);
}

/*
 * Whether two recorded pairs are one pair. Relocating a pair replaces one of
 * its blocks, and a block has one owner, so one shared block identifies it.
 */
bool
littlefs_pair_overlaps(littlefs_pair_t a, littlefs_pair_t b)
{
	return (a.block[0] == b.block[0] || a.block[0] == b.block[1] ||
	    a.block[1] == b.block[0] || a.block[1] == b.block[1]);
}

/* Whether revision a is newer than b; the 32-bit count wraps. */
bool
littlefs_revision_newer(uint32_t a, uint32_t b)
{
	uint32_t ahead = a - b;

	return (ahead != 0 && ahead < UINT32_C(0x80000000));
}

/*
 * Decode and judge a superblock configuration. A refusal names the field in
 * *what: a version fsimg does not know is FSIMG_EUNSUPPORTED, decided first
 * because the other fields' meaning depends on it.
 */
fsimg_status_t
littlefs_config_decode(const unsigned char *raw, littlefs_config_t *config,
    const char **what)
{
	*config = (littlefs_config_t){
		.version = fsimg_load_le32(raw),
		.block_bytes = fsimg_load_le32(raw + 4),
		.blocks = fsimg_load_le32(raw + 8),
		.name_max = fsimg_load_le32(raw + 12),
		.file_max = fsimg_load_le32(raw + 16),
		.attribute_max = fsimg_load_le32(raw + 20)
	};
	if (config->version != LITTLEFS_VERSION_2_0 &&
	    config->version != LITTLEFS_VERSION_2_1) {
		*what = "disk version";
		return (FSIMG_EUNSUPPORTED);
	}
	*what = NULL;
	if (config->block_bytes < LITTLEFS_BLOCK_MIN)
		*what = "superblock block size";
	else if (config->blocks < 2 || config->blocks > LITTLEFS_BLOCKS_MAX)
		*what = "superblock block count";
	else if (config->name_max > LITTLEFS_NAME_MAX)
		*what = "superblock name maximum";
	else if (config->file_max > LITTLEFS_FILE_MAX)
		*what = "superblock file maximum";
	else if (config->attribute_max > LITTLEFS_ATTRIBUTE_MAX)
		*what = "superblock attribute maximum";
	if (*what != NULL)
		return (FSIMG_ECORRUPT);

	if (config->name_max == 0)
		config->name_max = LITTLEFS_NAME_DEFAULT;
	if (config->file_max == 0)
		config->file_max = LITTLEFS_FILE_MAX;
	if (config->attribute_max == 0)
		config->attribute_max = LITTLEFS_ATTRIBUTE_MAX;
	return (FSIMG_OK);
}

void
littlefs_config_encode(const littlefs_config_t *config, unsigned char *raw)
{
	fsimg_store_le32(raw, config->version);
	fsimg_store_le32(raw + 4, config->block_bytes);
	fsimg_store_le32(raw + 8, config->blocks);
	fsimg_store_le32(raw + 12, config->name_max);
	fsimg_store_le32(raw + 16, config->file_max);
	fsimg_store_le32(raw + 20, config->attribute_max);
}

/*
 * Whether the length bytes at raw begin a metadata block whose first commit
 * starts with a hard tail and is sealed by a CRC that holds: a first pair the
 * superblock was moved out of. The tag alone is four bytes and says little;
 * with the CRC it is as good as a name.
 */
bool
littlefs_tail_start(const unsigned char *raw, size_t length)
{
	size_t at = LITTLEFS_REVISION_BYTES, data;
	uint32_t previous = UINT32_MAX, crc;
	littlefs_tag_t tag;
	bool sealed;

	if (length < at + LITTLEFS_TAG_BYTES || (fsimg_load_be32(raw + at) ^
	    previous) != LITTLEFS_TAIL_TAG)
		return (false);
	crc = littlefs_crc(LITTLEFS_CRC_SEED, raw, at);
	while (length - at >= LITTLEFS_TAG_BYTES) {
		previous ^= fsimg_load_be32(raw + at);
		if ((previous & UINT32_C(0x80000000)) != 0)
			return (false);
		tag = littlefs_tag_decode(previous);
		data = littlefs_tag_data(tag);
		sealed = (tag.type | 1) == (LITTLEFS_TYPE_CRC | 1);
		/* What pads a CRC to the program size need not be here. */
		if (sealed && data > LITTLEFS_CRC_BYTES)
			data = LITTLEFS_CRC_BYTES;
		if (data > length - at - LITTLEFS_TAG_BYTES)
			return (false);
		crc = littlefs_crc(crc, raw + at, LITTLEFS_TAG_BYTES);
		at += LITTLEFS_TAG_BYTES;
		if (sealed)
			return (data == LITTLEFS_CRC_BYTES &&
			    fsimg_load_le32(raw + at) == crc);
		crc = littlefs_crc(crc, raw + at, data);
		at += data;
	}
	return (false);
}

/* Whether a block's first LITTLEFS_VERSION_1_BYTES are a version 1
 * superblock's: its entry type and the name behind its configuration.
 */
bool
littlefs_version_1(const unsigned char *raw)
{
	return (raw[16] == 0x2e &&
	    memcmp(raw + 40, LITTLEFS_MAGIC, LITTLEFS_MAGIC_BYTES) == 0);
}

/*
 * Decode the global state: a word laid out like a tag and the pair a move
 * leaves. False when the word's type is neither zero nor a deletion.
 */
bool
littlefs_state_decode(const unsigned char *raw, littlefs_state_t *state)
{
	uint32_t word = fsimg_load_le32(raw);
	littlefs_tag_t tag = littlefs_tag_decode(word);

	*state = (littlefs_state_t){
		.move = tag.type == LITTLEFS_TYPE_DELETE,
		.out_of_step = (word & UINT32_C(0x80000000)) != 0,
		.low_bits = tag.length != 0,
		.move_id = tag.id,
		.move_pair = littlefs_pair_decode(raw + 4)
	};
	return (tag.type == 0 || state->move);
}

/*
 * The order of names in a directory: unsigned bytes, but a name after every
 * longer name it is a prefix of, as if each ended in a byte above all others.
 */
int
littlefs_name_compare(const void *a, size_t a_length, const void *b,
    size_t b_length)
{
	size_t common = a_length < b_length ? a_length : b_length;
	int order = memcmp(a, b, common);

	if (order != 0)
		return (order);
	return ((a_length < b_length) - (a_length > b_length));
}

static unsigned
popcount32(uint32_t value)
{
	unsigned count = 0;

	for (; value != 0; value &= value - 1)
		count++;
	return (count);
}

/* value is not zero. */
static unsigned
trailing_zeros(uint32_t value)
{
	unsigned count = 0;

	for (; (value & 1) == 0; value >>= 1)
		count++;
	return (count);
}

/* The number of 4-byte pointers at the start of file block index. */
unsigned
littlefs_skip_pointers(uint32_t index)
{
	return (index == 0 ? 0 : trailing_zeros(index) + 1);
}

/* The content bytes file block index holds. */
uint32_t
littlefs_skip_capacity(uint32_t block_bytes, uint32_t index)
{
	return (block_bytes - 4 * littlefs_skip_pointers(index));
}

/*
 * The file block that holds content offset offset, and in *within the byte
 * of that block, its own pointers counted. Pointers average just under two a
 * block: the blocks before block k > 0 hold
 * k * (block_bytes - 8) + 8 + 4 * popcount(k - 1) content bytes. The first
 * division leaves out the last two terms and can overshoot by one block; the
 * second takes them out.
 */
uint32_t
littlefs_skip_locate(uint32_t block_bytes, uint32_t offset, uint32_t *within)
{
	uint32_t average = block_bytes - 8;
	uint32_t index = offset / average;

	if (index != 0)
		index = (offset - 4 * (popcount32(index - 1) + 2)) / average;
	*within = offset - average * index - 4 * popcount32(index);
	return (index);
}

/* The blocks a file of size bytes takes. */
uint32_t
littlefs_skip_blocks(uint32_t block_bytes, uint32_t size)
{
	uint32_t within;

	if (size == 0)
		return (0);
	return (littlefs_skip_locate(block_bytes, size - 1, &within) + 1);
}

/*
 * Which pointer of file block from a search for block target < from follows:
 * pointer x names block from - 2^x, so the largest the block has that does
 * not pass the target.
 */
unsigned
littlefs_skip_hop(uint32_t from, uint32_t target)
{
	uint32_t distance = from - target;
	unsigned last = trailing_zeros(from), level;

	for (level = 0; level < last && distance >> (level + 1) != 0; level++)
		;
	return (level);
}
