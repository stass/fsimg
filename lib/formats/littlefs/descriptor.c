/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <strings.h>

#include "format.h"
#include "fsimg-endian.h"
#include "internal.h"
#include "littlefs.h"
#include "write-littlefs.h"

/* Block sizes of every power of two from 128 bytes to 2 GiB. The format
 * allows sizes between them, which the reader accepts and no mask can state.
 */
#define LITTLEFS_BLOCK_SIZES	(~UINT32_C(0) & ~(LITTLEFS_BLOCK_MIN - 1))

static bool	cut_start(const unsigned char *, size_t);
static fsimg_status_t	littlefs_probe(const unsigned char *, size_t,
			    uint64_t, const fsimg_format_variant_t **,
			    fsimg_error_t *);
static bool	first_pair_at(const unsigned char *, size_t, size_t);
static bool	signature_at(const unsigned char *, size_t, size_t);

static const fsimg_format_variant_t littlefs_variants[] = {
	{
		.info = {
			.name = "littlefs",
			.profile = "littlefs version 2",
			.entry_kinds = FSIMG_ENTRY_FILE | FSIMG_ENTRY_DIRECTORY,
			.sector_size_mask = LITTLEFS_BLOCK_SIZES,
			.allocation_unit_size_mask = LITTLEFS_BLOCK_SIZES,
			.write_allocation_unit_size_mask =
			    2 * LITTLEFS_WRITE_BLOCK_MAX -
			    LITTLEFS_WRITE_BLOCK_MIN,
			.max_file_bytes = LITTLEFS_FILE_MAX,
			.max_volume_bytes = (uint64_t)LITTLEFS_BLOCKS_MAX <<
			    31,
			.max_name_utf16_units = LITTLEFS_NAME_MAX,
			.write_settings = FSIMG_SETTING_LITTLEFS
		},
		.id = 0
	}
};

const fsimg_format_t fsimg_littlefs_format = {
	.variants = littlefs_variants,
	.variant_count = sizeof(littlefs_variants) /
	    sizeof(littlefs_variants[0]),
	.probe_bytes = LITTLEFS_PROBE_BYTES,
	.probe = littlefs_probe,
	.reader = &fsimg_littlefs_reader_ops,
	.writer = &fsimg_littlefs_writer_ops
};

/* Whether a superblock block that starts at offset names the format. */
static bool
signature_at(const unsigned char *prefix, size_t length, size_t offset)
{
	const unsigned char *tag = prefix + offset + LITTLEFS_REVISION_BYTES;

	return (fsimg_range_fits(offset, LITTLEFS_REVISION_BYTES +
	    LITTLEFS_TAG_BYTES + LITTLEFS_MAGIC_BYTES, length) &&
	    fsimg_load_be32(tag) == (LITTLEFS_SUPER_TAG ^ UINT32_MAX) &&
	    bcmp(tag + LITTLEFS_TAG_BYTES, LITTLEFS_MAGIC,
	    LITTLEFS_MAGIC_BYTES) == 0);
}

/*
 * Whether offset begins a block of a volume's first pair: one with the
 * superblock, or the one left when the superblock was moved out of it.
 */
static bool
first_pair_at(const unsigned char *prefix, size_t length, size_t offset)
{
	return (signature_at(prefix, length, offset) || (offset < length &&
	    littlefs_tail_start(prefix + offset, length - offset)));
}

/*
 * Whether block 0 is what a power loss during a rewrite of the first pair
 * leaves: as much of the signature as was programmed, possibly none, and
 * erased bytes in the rest of its place. A boot signature says the bytes
 * are a partitioned disk's boot code instead, whose partition could put a
 * littlefs volume at a power of two.
 */
static bool
cut_start(const unsigned char *prefix, size_t length)
{
	static const unsigned char signature[] = { 0xf0, 0x0f, 0xff, 0xf7,
	    'l', 'i', 't', 't', 'l', 'e', 'f', 's' };
	size_t i = 0;

	if (length < LITTLEFS_REVISION_BYTES + sizeof(signature) ||
	    (length >= 512 && prefix[510] == 0x55 && prefix[511] == 0xaa))
		return (false);
	while (i < sizeof(signature) && prefix[LITTLEFS_REVISION_BYTES + i] ==
	    signature[i])
		i++;
	while (i < sizeof(signature) && prefix[LITTLEFS_REVISION_BYTES + i] ==
	    0xff)
		i++;
	return (i == sizeof(signature));
}

/*
 * The identity rule alone (specs/design-littlefs.md#identity): block 0 is of
 * a first pair, or block 1 at a power of two is and a rewrite of block 0 was
 * cut short. A version 1 superblock is claimed to be refused by name. Open
 * decides whether the superblock is sound.
 */
static fsimg_status_t
littlefs_probe(const unsigned char *prefix, size_t length,
    uint64_t volume_bytes FSIMG_UNUSED,
    const fsimg_format_variant_t **variant, fsimg_error_t *error)
{
	*variant = &littlefs_variants[0];
	if (prefix != NULL && first_pair_at(prefix, length, 0))
		return (FSIMG_OK);
	if (prefix != NULL && cut_start(prefix, length)) {
		for (size_t size = LITTLEFS_BLOCK_MIN; size <= 65536;
		    size <<= 1) {
			if (first_pair_at(prefix, length, size))
				return (FSIMG_OK);
		}
	}
	if (prefix != NULL && length >= LITTLEFS_VERSION_1_BYTES &&
	    littlefs_version_1(prefix))
		return (littlefs_reject(error, FSIMG_EUNSUPPORTED,
		    "version 1"));
	return (fsimg_error_set(error, FSIMG_EFORMAT, 0, FSIMG_OP_READER,
	    "no littlefs superblock"));
}
