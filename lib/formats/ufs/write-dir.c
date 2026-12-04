/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <stdbool.h>
#include <strings.h>

#include "fsimg-endian.h"
#include "write-ufs.h"

/*
 * Directory packing (specs/design-ufs.md, Directories), shared by planning,
 * which needs each directory's size, and emission, which needs its bytes.
 * A directory is 512-byte chunks: "." and "..", then the children in the
 * catalog's order, each record at its minimum length, 8 header bytes and
 * the name with its NUL rounded up to 4 bytes. A record that does not fit
 * the open chunk opens the next one, and the last record of each chunk is
 * extended to the chunk's end, which changes no chunk count. Both halves
 * walk the catalog's child stream the same way, so the bytes emission
 * writes hold the chunks planning counted.
 */

static uint32_t	record_bytes(size_t);
static fsimg_status_t child_next(ufs_plan_t *, uint64_t *, uint64_t,
    fsimg_catalog_child_t *, bool *, fsimg_error_t *);
static void	chunk_open(ufs_dir_writer_t *);
static fsimg_status_t chunk_close(ufs_dir_writer_t *, fsimg_error_t *);
static fsimg_status_t record_add(ufs_dir_writer_t *, uint32_t, uint8_t,
    const char *, size_t, fsimg_error_t *);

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
 * The next child of directory directory_id from the catalog's child stream
 * at *cursor, or *done once the directory has no more: the stream holds
 * each directory's children grouped by increasing parent ID, so walking
 * directories in ID order consumes it once, and the next directory's first
 * child is left at *cursor for that walk. A name longer than
 * UFS_WRITE_NAME_MAX bytes is FSIMG_EUNSUPPORTED. The child stream shares
 * the writer's record buffer, so a catalog snapshot taken before the walk
 * does not survive it, and child->name lasts until the next call.
 */
static fsimg_status_t
child_next(ufs_plan_t *plan, uint64_t *cursor, uint64_t directory_id,
    fsimg_catalog_child_t *child, bool *done, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	uint64_t before = *cursor;
	size_t length;
	fsimg_status_t status;

	*done = true;
	status = fsimg_stream_next(writer->children, cursor, writer->record,
	    writer->record_capacity, &length, error);
	if (status == FSIMG_DONE)
		return (FSIMG_OK);
	if (status != FSIMG_OK)
		return (status);
	status = fsimg_catalog_decode_child(writer, length, child, error);
	if (status != FSIMG_OK)
		return (status);
	if (child->parent_id > directory_id) {
		*cursor = before;
		return (FSIMG_OK);
	}
	if (child->parent_id < directory_id)
		return (fsimg_error_set(error, FSIMG_ESTATE, 0, FSIMG_OP_WRITER,
		    "UFS directory walk lost the catalog's child order"));
	if (child->name_length > UFS_WRITE_NAME_MAX)
		return (fsimg_error_set(error, FSIMG_EUNSUPPORTED, 0,
		    FSIMG_OP_WRITER, "UFS name is longer than 255 bytes"));
	*done = false;
	return (FSIMG_OK);
}

/*
 * Measure directory directory_id, reading its children from the child
 * stream at *cursor (child_next()). A directory larger than 0x7fffffff
 * bytes is FSIMG_EUNSUPPORTED.
 */
fsimg_status_t
ufs_dir_measure(ufs_plan_t *plan, uint64_t *cursor, uint64_t directory_id,
    uint64_t *size, fsimg_error_t *error)
{
	fsimg_catalog_child_t child;
	ufs_dir_pack_t pack;
	bool done;
	fsimg_status_t status;

	ufs_dir_pack_init(&pack);
	for (;;) {
		status = child_next(plan, cursor, directory_id, &child, &done,
		    error);
		if (status != FSIMG_OK)
			return (status);
		if (done)
			break;
		ufs_dir_pack_add(&pack, child.name_length);
	}
	*size = ufs_dir_pack_size(&pack);
	if (*size > UFS_DIR_SIZE_MAX)
		return (fsimg_error_set(error, FSIMG_EUNSUPPORTED, 0,
		    FSIMG_OP_WRITER,
		    "UFS directory is larger than 0x7fffffff bytes"));
	return (FSIMG_OK);
}

/* Start a chunk: every byte zero, so names' padding needs no write. */
static void
chunk_open(ufs_dir_writer_t *dir)
{
	bzero(dir->chunk, sizeof(dir->chunk));
	dir->last = 0;
}

/* Extend the chunk's last record to the chunk's end and hand it on. */
static fsimg_status_t
chunk_close(ufs_dir_writer_t *dir, fsimg_error_t *error)
{
	fsimg_store_le16(dir->chunk + dir->last + 4,
	    (uint16_t)(UFS_DIR_CHUNK_BYTES - dir->last));
	dir->chunks++;
	return (dir->sink(dir->sink_argument, dir->chunk, error));
}

/*
 * Append the record of inode, type and the name of length bytes at its
 * minimum length. ufs_dir_pack_add(), planning's rule, places it: when it
 * opens a chunk, the current one is closed first. The header is d_ino,
 * d_reclen, d_type and d_namlen; the name's NUL and padding stay zero.
 */
static fsimg_status_t
record_add(ufs_dir_writer_t *dir, uint32_t inode, uint8_t type,
    const char *name, size_t length, fsimg_error_t *error)
{
	uint32_t bytes = record_bytes(length);
	uint64_t chunks = dir->pack.chunks;
	unsigned char *record;
	fsimg_status_t status;

	ufs_dir_pack_add(&dir->pack, length);
	if (dir->pack.chunks != chunks) {
		status = chunk_close(dir, error);
		if (status != FSIMG_OK)
			return (status);
		chunk_open(dir);
	}
	dir->last = dir->pack.used - bytes;
	record = dir->chunk + dir->last;
	fsimg_store_le32(record, inode);
	fsimg_store_le16(record + 4, (uint16_t)bytes);
	record[6] = type;
	record[7] = (unsigned char)length;
	bcopy(name, record + UFS_DIR_HEADER_BYTES, length);
	return (FSIMG_OK);
}

/*
 * Generate the chunks of directory directory_id, whose parent is
 * parent_id (the root is its own), handing each finished chunk to
 * dir->sink in order. A child's inode number is its catalog ID plus 2, and
 * its type the IFTODT() of its row's mode. dir->chunks counts the chunks
 * handed on, for the caller to hold to the planned size.
 */
fsimg_status_t
ufs_dir_generate(ufs_plan_t *plan, ufs_dir_writer_t *dir, uint64_t *cursor,
    uint64_t directory_id, uint64_t parent_id, fsimg_error_t *error)
{
	fsimg_catalog_child_t child;
	ufs_row_t row;
	bool done;
	fsimg_status_t status;

	/* The pack starts empty; the two dot records fill its first 24 bytes. */
	dir->pack = (ufs_dir_pack_t){ .chunks = 1, .used = 0 };
	dir->chunks = 0;
	chunk_open(dir);
	status = record_add(dir, (uint32_t)(directory_id + UFS_ROOT_INODE),
	    (uint8_t)UFS_IFTODT(UFS_IFDIR), ".", 1, error);
	if (status == FSIMG_OK)
		status = record_add(dir, (uint32_t)(parent_id + UFS_ROOT_INODE),
		    (uint8_t)UFS_IFTODT(UFS_IFDIR), "..", 2, error);
	while (status == FSIMG_OK) {
		status = child_next(plan, cursor, directory_id, &child, &done,
		    error);
		if (status != FSIMG_OK || done)
			break;
		status = ufs_row_get(plan, child.id, &row, error);
		if (status == FSIMG_OK)
			status = record_add(dir,
			    (uint32_t)(child.id + UFS_ROOT_INODE),
			    (uint8_t)UFS_IFTODT(row.mode), child.name,
			    child.name_length, error);
	}
	if (status == FSIMG_OK)
		status = chunk_close(dir, error);
	return (status);
}
