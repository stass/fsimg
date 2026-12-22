/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * Planning a littlefs volume. One pass over the catalog fixes every file's
 * place in the file area, one run of the packer counts the pairs, and the two
 * totals are the volume. No source is opened.
 */

#include "config.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "fsimg-endian.h"
#include "internal.h"
#include "write-littlefs.h"

/* A row: whether it is a directory, size, first and blocks, u32 each. */
#define ROW_BYTES		16u
/* A sorted child: parent and ID, u64 each, then the name. */
#define CHILD_HEADER_BYTES	16u

static int		child_compare(const void *, size_t, const void *,
			    size_t, void *);
static fsimg_status_t	child_read(littlefs_packer_t *, fsimg_error_t *);
static fsimg_status_t	children_sort(littlefs_plan_t *, fsimg_error_t *);
static fsimg_status_t	files_place(littlefs_plan_t *, uint64_t *,
			    fsimg_error_t *);
static void		littlefs_free(fsimg_plan_t *);
static fsimg_status_t	littlefs_plan(fsimg_writer_t *, fsimg_error_t *);
static fsimg_status_t	littlefs_validate(fsimg_write_options_t *, unsigned,
			    fsimg_error_t *);
static fsimg_status_t	pairs_count(littlefs_plan_t *, fsimg_error_t *);
static fsimg_status_t	row_set(littlefs_plan_t *, uint64_t,
			    const littlefs_row_t *, fsimg_error_t *);
static fsimg_status_t	volume_size(littlefs_plan_t *, uint64_t,
			    fsimg_error_t *);

const fsimg_writer_ops_t fsimg_littlefs_writer_ops = {
	.validate = littlefs_validate,
	.plan = littlefs_plan,
	.emit = littlefs_write_emit,
	.free = littlefs_free
};

/*
 * The block size is the device's, so it has a default but is never searched.
 * It is also the unit the volume is rounded to, which sector_bytes states to
 * common code. The common checks refuse a label and the settings the format
 * lacks.
 */
static fsimg_status_t
littlefs_validate(fsimg_write_options_t *options, unsigned variant FSIMG_UNUSED,
    fsimg_error_t *error)
{
	uint32_t block = options->allocation_unit_bytes, limit;

	if (block == 0)
		block = LITTLEFS_WRITE_BLOCK_DEFAULT;
	if (block < LITTLEFS_WRITE_BLOCK_MIN ||
	    block > LITTLEFS_WRITE_BLOCK_MAX || (block & (block - 1)) != 0)
		return (fsimg_error_set(error, FSIMG_EINVAL, 0,
		    FSIMG_OP_WRITER, "littlefs block size is not a power of "
		    "two from 512 to 4194304"));
	if (options->sector_bytes != 0 && options->sector_bytes != block)
		return (fsimg_error_set(error, FSIMG_EINVAL, 0,
		    FSIMG_OP_WRITER, "littlefs has no sector size apart from "
		    "its block size"));
	limit = block / 8 < LITTLEFS_INLINE_MAX ? block / 8 :
	    LITTLEFS_INLINE_MAX;
	if (options->littlefs_inline_bytes > limit)
		return (fsimg_error_set(error, FSIMG_EINVAL, 0,
		    FSIMG_OP_WRITER, "littlefs inline limit exceeds 1022 "
		    "bytes or an eighth of a block"));
	if (options->volume_bytes % block != 0)
		return (fsimg_error_set(error, FSIMG_EINVAL, 0,
		    FSIMG_OP_WRITER, "littlefs volume size is not a multiple "
		    "of the block size"));
	options->allocation_unit_bytes = block;
	options->sector_bytes = block;
	return (FSIMG_OK);
}

fsimg_status_t
littlefs_row_get(littlefs_plan_t *plan, uint64_t id, littlefs_row_t *row,
    fsimg_error_t *error)
{
	unsigned char raw[ROW_BYTES];
	fsimg_status_t status;

	status = fsimg_array_get(plan->rows, id, raw, error);
	if (status != FSIMG_OK)
		return (status);
	*row = (littlefs_row_t){
		.directory = fsimg_load_le32(raw) != 0,
		.size = fsimg_load_le32(raw + 4),
		.block = fsimg_load_le32(raw + 8),
		.blocks = fsimg_load_le32(raw + 12)
	};
	return (FSIMG_OK);
}

static fsimg_status_t
row_set(littlefs_plan_t *plan, uint64_t id, const littlefs_row_t *row,
    fsimg_error_t *error)
{
	unsigned char raw[ROW_BYTES];

	fsimg_store_le32(raw, row->directory);
	fsimg_store_le32(raw + 4, row->size);
	fsimg_store_le32(raw + 8, row->directory ? row->pair : row->block);
	fsimg_store_le32(raw + 12, row->blocks);
	return (fsimg_array_set(plan->rows, id, raw, error));
}

/*
 * Give every entry its row and every file that is not inline the next run of
 * the file area, whose length ends in *blocks. An empty file is inline, as
 * the reference stores it.
 */
static fsimg_status_t
files_place(littlefs_plan_t *plan, uint64_t *blocks, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	const fsimg_catalog_entry_t *entry;
	littlefs_row_t row = { .directory = true };
	fsimg_status_t status;

	*blocks = 0;
	status = row_set(plan, 0, &row, error);
	for (uint64_t id = 1; id <= writer->count && status == FSIMG_OK;
	    id++) {
		status = fsimg_catalog_get(writer, id, &entry, error);
		if (status != FSIMG_OK)
			return (status);
		row = (littlefs_row_t){
			.directory = entry->entry.kind == FSIMG_ENTRY_DIRECTORY
		};
		if (!row.directory) {
			if (entry->entry.size > LITTLEFS_FILE_MAX) {
				status = fsimg_error_set(error,
				    FSIMG_EUNSUPPORTED, 0, FSIMG_OP_WRITER,
				    "file exceeds the littlefs size limit");
				fsimg_error_path(error, entry->entry.path);
				return (status);
			}
			row.size = (uint32_t)entry->entry.size;
			if (row.size > writer->options.littlefs_inline_bytes)
				row.blocks = littlefs_skip_blocks(
				    plan->block_bytes, row.size);
			if (entry->storage != FSIMG_STORAGE_ZERO)
				plan->common.info.initialized_bytes +=
				    row.size;
		}
		if (row.blocks > LITTLEFS_BLOCKS_MAX - *blocks)
			return (fsimg_error_set(error, FSIMG_ERANGE, 0,
			    FSIMG_OP_WRITER,
			    "littlefs volume exceeds its block addresses"));
		row.block = (uint32_t)*blocks;
		*blocks += row.blocks;
		status = row_set(plan, id, &row, error);
	}
	return (status);
}

/* Order children by parent, then as littlefs orders a directory's names. */
static int
child_compare(const void *a, size_t a_length, const void *b, size_t b_length,
    void *argument FSIMG_UNUSED)
{
	const unsigned char *left = a, *right = b;
	uint64_t left_parent = fsimg_load_le64(left);
	uint64_t right_parent = fsimg_load_le64(right);

	if (left_parent != right_parent)
		return (left_parent < right_parent ? -1 : 1);
	return (littlefs_name_compare(left + CHILD_HEADER_BYTES,
	    a_length - CHILD_HEADER_BYTES, right + CHILD_HEADER_BYTES,
	    b_length - CHILD_HEADER_BYTES));
}

/*
 * Sort the catalog's children into littlefs's name order, which puts a name
 * after every longer one it is a prefix of. The catalog's own order puts it
 * before, and a device would not find the longer ones.
 */
static fsimg_status_t
children_sort(littlefs_plan_t *plan, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	unsigned char record[CHILD_HEADER_BYTES + LITTLEFS_WRITE_NAME_MAX];
	const fsimg_catalog_entry_t *entry;
	fsimg_catalog_child_t child;
	fsimg_stream_t *unsorted = NULL;
	uint64_t cursor = 0;
	size_t length;
	fsimg_status_t status;

	status = fsimg_stream_new(&writer->session, CHILD_HEADER_BYTES + 1,
	    sizeof(record), &unsorted, error);
	while (status == FSIMG_OK) {
		status = fsimg_stream_next(writer->children, &cursor,
		    writer->record, writer->record_capacity, &length, error);
		if (status == FSIMG_OK)
			status = fsimg_catalog_decode_child(writer, length,
			    &child, error);
		if (status != FSIMG_OK)
			break;
		if (child.name_length > LITTLEFS_WRITE_NAME_MAX) {
			status = fsimg_catalog_get(writer, child.id, &entry,
			    error);
			if (status != FSIMG_OK)
				break;
			status = fsimg_error_set(error, FSIMG_EUNSUPPORTED, 0,
			    FSIMG_OP_WRITER,
			    "name exceeds 255 bytes, the littlefs limit");
			fsimg_error_path(error, entry->entry.path);
			break;
		}
		fsimg_store_le64(record, child.parent_id);
		fsimg_store_le64(record + 8, child.id);
		bcopy(child.name, record + CHILD_HEADER_BYTES,
		    child.name_length);
		status = fsimg_stream_append(unsorted, record,
		    CHILD_HEADER_BYTES + child.name_length, NULL, error);
	}
	if (status == FSIMG_DONE)
		status = fsimg_stream_seal(unsorted, error);
	if (status == FSIMG_OK)
		status = fsimg_stream_sort(unsorted, child_compare, NULL, NULL,
		    &plan->children, error);
	fsimg_stream_free(unsorted);
	return (status);
}

/* Read the next child ahead, with its row. */
static fsimg_status_t
child_read(littlefs_packer_t *packer, fsimg_error_t *error)
{
	unsigned char record[CHILD_HEADER_BYTES + LITTLEFS_WRITE_NAME_MAX];
	size_t length;
	fsimg_status_t status;

	status = fsimg_stream_next(packer->plan->children, &packer->cursor,
	    record, sizeof(record), &length, error);
	packer->ahead = status == FSIMG_OK;
	if (status == FSIMG_DONE)
		return (FSIMG_OK);
	if (status != FSIMG_OK)
		return (status);
	packer->next.parent = fsimg_load_le64(record);
	packer->next.id = fsimg_load_le64(record + 8);
	packer->next.name_length = (uint16_t)(length - CHILD_HEADER_BYTES);
	bcopy(record + CHILD_HEADER_BYTES, packer->next.name,
	    packer->next.name_length);
	return (littlefs_row_get(packer->plan, packer->next.id,
	    &packer->next_row, error));
}

fsimg_status_t
littlefs_pack_start(littlefs_packer_t *packer, littlefs_plan_t *plan,
    fsimg_error_t *error)
{
	bzero(packer, sizeof(*packer));
	packer->plan = plan;
	return (child_read(packer, error));
}

/* Move to the next directory in ID order; FSIMG_DONE after the last. */
static fsimg_status_t
directory_next(littlefs_packer_t *packer, fsimg_error_t *error)
{
	uint64_t count = packer->plan->common.writer->count;
	littlefs_row_t row;
	fsimg_status_t status;

	do {
		if (packer->directory == count)
			return (FSIMG_DONE);
		packer->directory++;
		status = littlefs_row_get(packer->plan, packer->directory,
		    &row, error);
	} while (status == FSIMG_OK && !row.directory);
	return (status);
}

/*
 * Start the next pair: another of the same directory when it still has
 * children, otherwise the first of the next directory in ID order. An empty
 * directory has one pair. FSIMG_DONE after the last directory.
 */
fsimg_status_t
littlefs_pack_pair(littlefs_packer_t *packer, fsimg_error_t *error)
{
	fsimg_writer_t *writer = packer->plan->common.writer;
	fsimg_status_t status = FSIMG_OK;

	packer->first = !packer->continues;
	/* The first pair of all is the root's, where the packer starts. */
	if (packer->started) {
		packer->pair++;
		if (packer->first)
			status = directory_next(packer, error);
	}
	if (status != FSIMG_OK)
		return (status);
	packer->started = true;
	packer->continues = false;
	packer->used = LITTLEFS_COMMIT_FIXED_BYTES;
	packer->entries = 0;
	if (packer->directory == 0 && packer->first) {
		packer->used += LITTLEFS_SUPER_ENTRY_BYTES;
		packer->entries++;
	}
	return (fsimg_session_charge(&writer->session, 0, 0, 1, error));
}

/*
 * Take the current pair's next entry, or FSIMG_DONE when the directory has no
 * more or the next does not fit. A pair holds at most half a block, the
 * reference's own rule, so a device can add to it without splitting it; only
 * a pair's first entry may be larger.
 */
fsimg_status_t
littlefs_pack_entry(littlefs_packer_t *packer, fsimg_error_t *error)
{
	const littlefs_row_t *row = &packer->next_row;
	uint32_t bytes;

	if (!packer->ahead || packer->next.parent != packer->directory)
		return (FSIMG_DONE);
	bytes = 2 * LITTLEFS_TAG_BYTES + packer->next.name_length +
	    (row->directory || row->blocks != 0 ? 8 : row->size);
	if (packer->entries != 0 &&
	    (packer->entries == LITTLEFS_WRITE_ENTRIES_MAX ||
	    packer->used + bytes > packer->plan->block_bytes / 2)) {
		packer->continues = true;
		return (FSIMG_DONE);
	}
	packer->used += bytes;
	packer->entries++;
	packer->child = packer->next;
	packer->row = packer->next_row;
	return (child_read(packer, error));
}

/* Run the packer once: record each directory's first pair, and the count. */
static fsimg_status_t
pairs_count(littlefs_plan_t *plan, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	littlefs_packer_t *packer;
	littlefs_row_t row = { .directory = true };
	fsimg_error_t detail;
	fsimg_status_t status;

	packer = fsimg_alloc(writer->ctx, sizeof(*packer), &detail);
	if (packer == NULL) {
		if (error != NULL)
			*error = detail;
		return (detail.status);
	}
	status = littlefs_pack_start(packer, plan, error);
	while (status == FSIMG_OK) {
		status = littlefs_pack_pair(packer, error);
		if (status != FSIMG_OK)
			break;
		if (plan->pairs == LITTLEFS_BLOCKS_MAX / 2) {
			status = fsimg_error_set(error, FSIMG_ERANGE, 0,
			    FSIMG_OP_WRITER,
			    "littlefs volume exceeds its block addresses");
			break;
		}
		plan->pairs++;
		if (packer->first) {
			row.pair = packer->pair;
			status = row_set(plan, packer->directory, &row, error);
		}
		while (status == FSIMG_OK)
			status = littlefs_pack_entry(packer, error);
		if (status == FSIMG_DONE)
			status = FSIMG_OK;
	}
	fsimg_dealloc(packer);
	return (status == FSIMG_DONE ? FSIMG_OK : status);
}

/*
 * Size the volume for its pairs and file_blocks blocks of files: exactly
 * that and the free reserve, or the size asked for when that is no smaller.
 */
static fsimg_status_t
volume_size(littlefs_plan_t *plan, uint64_t file_blocks, fsimg_error_t *error)
{
	const fsimg_write_options_t *options = &plan->common.writer->options;
	fsimg_plan_info_t *info = &plan->common.info;
	uint64_t block = plan->block_bytes;
	uint64_t used = 2 * (uint64_t)plan->pairs + file_blocks;
	uint64_t needed, blocks;
	char message[sizeof(((fsimg_error_t *)NULL)->message)];

	if (!fsimg_add_u64(used, options->min_free_bytes / block +
	    (options->min_free_bytes % block != 0), &needed))
		needed = UINT64_MAX;
	blocks = options->volume_bytes == 0 ? needed :
	    options->volume_bytes / block;
	if (needed > LITTLEFS_BLOCKS_MAX || blocks > LITTLEFS_BLOCKS_MAX)
		return (fsimg_error_set(error, FSIMG_ERANGE, 0,
		    FSIMG_OP_WRITER,
		    "littlefs volume exceeds its block addresses"));
	if (blocks < needed) {
		snprintf(message, sizeof(message), "littlefs volume is too "
		    "small: the content and free space need %" PRIu64
		    " bytes", needed * block);
		return (fsimg_error_set(error, FSIMG_ERANGE, 0,
		    FSIMG_OP_WRITER, message));
	}
	plan->blocks = (uint32_t)blocks;

	info->volume_bytes = blocks * block;
	info->allocated_bytes = used * block;
	info->free_bytes = (blocks - used) * block;
	info->metadata_bytes = 2 * (uint64_t)plan->pairs * block;
	info->sector_bytes = plan->block_bytes;
	info->allocation_unit_bytes = plan->block_bytes;
	info->allocation_units = blocks;
	return (FSIMG_OK);
}

/* The buffer that holds any commit of the volume. */
size_t
littlefs_commit_capacity(const littlefs_plan_t *plan)
{
	return (plan->block_bytes < LITTLEFS_COMMIT_MAX ? plan->block_bytes :
	    LITTLEFS_COMMIT_MAX);
}

static fsimg_status_t
littlefs_plan(fsimg_writer_t *writer, fsimg_error_t *error)
{
	littlefs_plan_t *plan;
	uint64_t file_blocks = 0;
	fsimg_error_t detail;
	fsimg_status_t status;

	plan = fsimg_alloc(writer->ctx, sizeof(*plan), &detail);
	if (plan == NULL) {
		if (error != NULL)
			*error = detail;
		return (detail.status);
	}
	bzero(plan, sizeof(*plan));
	plan->common.writer = writer;
	plan->block_bytes = writer->options.allocation_unit_bytes;
	strcpy(plan->common.info.format, "littlefs");
	plan->common.info.entries = writer->count;
	plan->common.info.payload_bytes = writer->payload_bytes;
	plan->common.info.required_io_flags = FSIMG_IO_WRITE;
	if ((writer->options.flags & FSIMG_WRITE_DURABLE) != 0)
		plan->common.info.required_io_flags |= FSIMG_IO_DURABLE;

	status = fsimg_array_new(&writer->session, ROW_BYTES,
	    writer->count + 1, &plan->rows, error);
	if (status == FSIMG_OK)
		status = files_place(plan, &file_blocks, error);
	if (status == FSIMG_OK)
		status = children_sort(plan, error);
	if (status == FSIMG_OK)
		status = pairs_count(plan, error);
	if (status == FSIMG_OK)
		status = volume_size(plan, file_blocks, error);
	if (status != FSIMG_OK) {
		littlefs_free(&plan->common);
		return (status);
	}
	plan->common.info.scratch_bytes = writer->ctx->stats.scratch_bytes;
	writer->plan = &plan->common;
	return (FSIMG_OK);
}

static void
littlefs_free(fsimg_plan_t *base)
{
	littlefs_plan_t *plan = (littlefs_plan_t *)base;

	if (plan == NULL)
		return;
	fsimg_stream_free(plan->children);
	fsimg_array_free(plan->rows);
	fsimg_dealloc(plan);
}
