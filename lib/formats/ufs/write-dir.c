/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include "fsimg-endian.h"
#include "write-ufs.h"

/*
 * Directory packing (specs/design-ufs.md, Directories), shared by planning,
 * which needs each directory's size, and emission, which needs its bytes.
 * A directory is 512-byte chunks: "." and "..", then the children in the
 * catalog's order, each record at its minimum length, 8 header bytes and
 * the name with its NUL rounded up to 4 bytes. A record that does not fit
 * the open chunk opens the next one, and the last record of each chunk is
 * extended to the chunk's end, which changes no chunk count.
 */

static uint32_t	record_bytes(size_t);

/* The minimum length of the record of a name of length bytes, DIRSIZ(). */
static uint32_t
record_bytes(size_t length)
{
	return (UFS_DIR_HEADER_BYTES + (uint32_t)((length + 1 + 3) & ~3u));
}

/* A directory holding "." and ".." alone: one chunk. */
void
ufs_dir_pack_init(ufs_dir_pack_t *pack)
{
	pack->chunks = 1;
	pack->used = UFS_DIR_DOTS_BYTES;
}

/* Place the record of a name of length bytes, at most UFS_WRITE_NAME_MAX. */
void
ufs_dir_pack_add(ufs_dir_pack_t *pack, size_t length)
{
	uint32_t bytes = record_bytes(length);

	if (pack->used + bytes > UFS_DIR_CHUNK_BYTES) {
		pack->chunks++;
		pack->used = 0;
	}
	pack->used += bytes;
}

uint64_t
ufs_dir_pack_size(const ufs_dir_pack_t *pack)
{
	return (pack->chunks * UFS_DIR_CHUNK_BYTES);
}

/*
 * Measure directory directory_id, reading its children from the catalog's
 * child stream at *cursor, which is left at the next directory's first
 * child: the stream holds each directory's children grouped by increasing
 * parent ID, so walking directories in ID order consumes it once. A name
 * longer than UFS_WRITE_NAME_MAX bytes is FSIMG_EUNSUPPORTED. The child
 * stream shares the writer's record buffer, so a catalog snapshot taken
 * before the walk does not survive it.
 */
fsimg_status_t
ufs_dir_measure(ufs_plan_t *plan, uint64_t *cursor, uint64_t directory_id,
    uint64_t *size, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	fsimg_catalog_child_t child;
	ufs_dir_pack_t pack;
	uint64_t before;
	size_t length;
	fsimg_status_t status;

	ufs_dir_pack_init(&pack);
	for (;;) {
		before = *cursor;
		status = fsimg_stream_next(writer->children, cursor,
		    writer->record, writer->record_capacity, &length, error);
		if (status == FSIMG_DONE)
			break;
		if (status != FSIMG_OK)
			return (status);
		status = fsimg_catalog_decode_child(writer, length, &child,
		    error);
		if (status != FSIMG_OK)
			return (status);
		/* The next directory's first child: leave it for that walk. */
		if (child.parent_id > directory_id) {
			*cursor = before;
			break;
		}
		if (child.parent_id < directory_id)
			return (fsimg_error_set(error, FSIMG_ESTATE, 0,
			    FSIMG_OP_WRITER,
			    "UFS directory walk lost the catalog's child order"));
		if (child.name_length > UFS_WRITE_NAME_MAX)
			return (fsimg_error_set(error, FSIMG_EUNSUPPORTED, 0,
			    FSIMG_OP_WRITER,
			    "UFS name is longer than 255 bytes"));
		ufs_dir_pack_add(&pack, child.name_length);
	}
	*size = ufs_dir_pack_size(&pack);
	if (*size > UFS_DIR_SIZE_MAX)
		return (fsimg_error_set(error, FSIMG_EUNSUPPORTED, 0,
		    FSIMG_OP_WRITER,
		    "UFS directory is larger than 0x7fffffff bytes"));
	return (FSIMG_OK);
}
