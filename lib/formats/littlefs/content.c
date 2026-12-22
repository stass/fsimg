/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * File content (specs/design-littlefs.md#content). Inline content is one run
 * of its pair's block. A skip list is a chain of blocks from the last to the
 * first, whose extra pointers let a search skip powers of two.
 */

#include "config.h"

#include <inttypes.h>
#include <stdio.h>

#include "fsimg-endian.h"
#include "internal.h"
#include "littlefs.h"

static fsimg_status_t	skip_find(fsimg_reader_t *, uint32_t, uint32_t *,
			    fsimg_error_t *);

/*
 * Read count pointers of a file's block hop, from level first on. The block's
 * address was itself read from the volume, so it is held to the volume here,
 * the one place an address of file data is followed for its pointers. Blocks
 * 0 and 1 are the first metadata pair's.
 */
fsimg_status_t
littlefs_skip_read(fsimg_reader_t *reader, littlefs_hop_t hop, unsigned first,
    unsigned count, uint32_t *pointers, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	unsigned char raw[4 * LITTLEFS_LEVELS_MAX];
	size_t transferred;
	fsimg_status_t status;

	status = fsimg_session_charge(&reader->session, 0, 0, 1, error);
	if (status == FSIMG_OK)
		status = littlefs_data_check(reader, hop, error);
	if (status == FSIMG_OK && count != 0)
		status = fsimg_reader_bytes(reader,
		    littlefs_block_offset(lfs, hop.address) + 4 * first, raw,
		    4 * (size_t)count, &transferred, error);
	if (status != FSIMG_OK)
		return (status);
	for (unsigned i = 0; i < count; i++)
		pointers[i] = fsimg_load_le32(raw + 4 * i);
	return (FSIMG_OK);
}

/* Hold the address of a file's data block to the volume. */
fsimg_status_t
littlefs_data_check(const fsimg_reader_t *reader, littlefs_hop_t hop,
    fsimg_error_t *error)
{
	char phrase[96];

	if (hop.address >= 2 &&
	    hop.address < littlefs_reader(reader)->config.blocks)
		return (FSIMG_OK);
	snprintf(phrase, sizeof(phrase), "address %" PRIu32
	    " of file block %" PRIu32, hop.address, hop.index);
	return (littlefs_reject(error, FSIMG_ECORRUPT, phrase));
}

/*
 * Find the address of file block target of the current file. The search
 * starts from the last kept block that is not below the target, the file's
 * last block at worst. Every kept address was read from this file's own
 * pointers, so where the search starts cannot change what it finds. A plain
 * search fits the array with room to spare; a path that has filled it, as
 * reading backwards does, is cut back to the file's last block.
 */
static fsimg_status_t
skip_find(fsimg_reader_t *reader, uint32_t target, uint32_t *address,
    fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	littlefs_hop_t from;
	unsigned level;
	uint32_t next;
	fsimg_status_t status;

	if (lfs->path_length == 0) {
		lfs->path[0] = (littlefs_hop_t){
			.index = littlefs_skip_blocks(lfs->config.block_bytes,
			    lfs->current.size) - 1,
			.address = lfs->current.head
		};
		lfs->path_length = 1;
	}
	while (lfs->path[lfs->path_length - 1].index < target)
		lfs->path_length--;
	while (lfs->path[lfs->path_length - 1].index != target) {
		if (lfs->path_length == LITTLEFS_PATH_MAX)
			lfs->path_length = 1;
		from = lfs->path[lfs->path_length - 1];
		level = littlefs_skip_hop(from.index, target);
		status = littlefs_skip_read(reader, from, level, 1, &next,
		    error);
		if (status != FSIMG_OK)
			return (status);
		lfs->path[lfs->path_length++] = (littlefs_hop_t){
			.index = from.index - (UINT32_C(1) << level),
			.address = next
		};
	}
	*address = lfs->path[lfs->path_length - 1].address;
	return (littlefs_data_check(reader, lfs->path[lfs->path_length - 1],
	    error));
}

/*
 * The extent holding offset: all of an inline file, or the data of one block
 * of a skip list, whose pointers precede it. Neighbouring blocks are never
 * joined, since pointers lie between their data.
 */
fsimg_status_t
littlefs_resolve(fsimg_reader_t *reader, uint64_t offset,
    fsimg_extent_t *extent, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	const littlefs_entry_t *entry = &lfs->current;
	uint32_t address, header, index, room, within;
	fsimg_status_t status;

	if (offset >= entry->size)
		return (littlefs_reject(error, FSIMG_ECORRUPT,
		    "content offset past the end of the file"));
	if (entry->struct_type == LITTLEFS_TYPE_INLINE) {
		*extent = (fsimg_extent_t){
			.logical_offset = 0,
			.image_offset = entry->inline_at,
			.length = entry->size
		};
		return (FSIMG_OK);
	}

	index = littlefs_skip_locate(lfs->config.block_bytes, (uint32_t)offset,
	    &within);
	status = skip_find(reader, index, &address, error);
	if (status != FSIMG_OK)
		return (status);
	header = 4 * littlefs_skip_pointers(index);
	extent->logical_offset = offset - (within - header);
	extent->image_offset = littlefs_block_offset(lfs, address) + header;
	room = littlefs_skip_capacity(lfs->config.block_bytes, index);
	extent->length = entry->size - extent->logical_offset;
	if (extent->length > room)
		extent->length = room;
	return (FSIMG_OK);
}
