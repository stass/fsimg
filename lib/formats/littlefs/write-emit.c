/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * Emitting a planned littlefs volume, which common code has zeroed: every
 * pair, by running the packer again, then every file's blocks, and last, when
 * the fill byte is not zero, the free blocks.
 */

#include "config.h"

#include <inttypes.h>
#include <string.h>
#include <strings.h>

#include "emit.h"
#include "fsimg-endian.h"
#include "internal.h"
#include "write-littlefs.h"

/* The commit being encoded. */
typedef struct littlefs_commit {
	fsimg_writer_t	*writer;
	unsigned char	*bytes;
	size_t		 capacity;
	size_t		 length;
	uint32_t	 previous;	/* what the next tag is XORed with */
} littlefs_commit_t;

/* A file's place, from which its placer computes each block's region. */
typedef struct littlefs_placement {
	uint32_t	 block_bytes;
	uint32_t	 first;		/* the first block's address */
	uint32_t	 blocks;
} littlefs_placement_t;

static fsimg_status_t	commit_append(littlefs_commit_t *, const void *, size_t,
			    fsimg_error_t *);
static fsimg_status_t	commit_content(void *, const unsigned char *, size_t,
			    fsimg_error_t *);
static fsimg_status_t	commit_entry(littlefs_commit_t *,
			    const littlefs_packer_t *, unsigned,
			    fsimg_error_t *);
static fsimg_status_t	commit_super(littlefs_commit_t *,
			    const littlefs_plan_t *, fsimg_error_t *);
static fsimg_status_t	commit_tag(littlefs_commit_t *, unsigned, unsigned,
			    const void *, size_t, fsimg_error_t *);
static fsimg_status_t	commit_write(littlefs_commit_t *, fsimg_emit_t *,
			    const littlefs_plan_t *, uint32_t,
			    fsimg_error_t *);
static fsimg_status_t	file_emit(littlefs_plan_t *, fsimg_emit_t *, uint64_t,
			    const littlefs_row_t *, fsimg_error_t *);
static fsimg_status_t	erased_fill(fsimg_emit_t *, uint64_t, uint64_t,
			    fsimg_error_t *);
static fsimg_status_t	unused_fill(const littlefs_plan_t *, fsimg_emit_t *,
			    uint64_t, uint64_t, fsimg_error_t *);
static fsimg_status_t	pair_emit(littlefs_packer_t *, littlefs_commit_t *,
			    fsimg_emit_t *, fsimg_error_t *);
static void		pair_encode(uint32_t, unsigned char *);
static fsimg_status_t	pairs_emit(littlefs_plan_t *, fsimg_emit_t *,
			    fsimg_error_t *);
static bool		region_place(void *, uint64_t, fsimg_emit_region_t *);

fsimg_status_t
littlefs_write_emit(fsimg_writer_t *writer, fsimg_emit_t *emit,
    fsimg_error_t *error)
{
	littlefs_plan_t *plan = (littlefs_plan_t *)writer->plan;
	const fsimg_plan_info_t *info = &plan->common.info;
	littlefs_row_t row;
	fsimg_status_t status;

	status = pairs_emit(plan, emit, error);
	for (uint64_t id = 1; id <= writer->count && status == FSIMG_OK;
	    id++) {
		status = littlefs_row_get(plan, id, &row, error);
		if (status == FSIMG_OK && row.blocks != 0)
			status = file_emit(plan, emit, id, &row, error);
	}
	/* The free blocks follow everything allocated. */
	if (status == FSIMG_OK)
		status = unused_fill(plan, emit, info->allocated_bytes,
		    info->free_bytes, error);
	return (status);
}

/*
 * Give length unused bytes at offset the fill byte the settings ask for. The
 * settings check admits only 0, which common code has written, and 0xff.
 */
static fsimg_status_t
unused_fill(const littlefs_plan_t *plan, fsimg_emit_t *emit, uint64_t offset,
    uint64_t length, fsimg_error_t *error)
{
	if (plan->common.writer->options.littlefs_fill_byte == 0)
		return (FSIMG_OK);
	return (erased_fill(emit, offset, length, error));
}

/*
 * Write length bytes of 0xff, the erased state, at offset. The transfer
 * buffer is overwritten.
 */
static fsimg_status_t
erased_fill(fsimg_emit_t *emit, uint64_t offset, uint64_t length,
    fsimg_error_t *error)
{
	unsigned char *buffer = fsimg_emit_buffer(emit);
	const uint64_t end = offset + length;
	size_t batch = length < FSIMG_EMIT_BUFFER_BYTES ? (size_t)length :
	    FSIMG_EMIT_BUFFER_BYTES;
	fsimg_status_t status = FSIMG_OK;

	memset(buffer, 0xff, batch);
	for (; offset < end && status == FSIMG_OK; offset += batch) {
		if (end - offset < batch)
			batch = (size_t)(end - offset);
		status = fsimg_emit_write(emit, offset, buffer, batch, error);
	}
	return (status);
}

/* The two blocks of pair number pair, as the volume records them. */
static void
pair_encode(uint32_t pair, unsigned char *raw)
{
	fsimg_store_le32(raw, 2 * pair);
	fsimg_store_le32(raw + 4, 2 * pair + 1);
}

/* Append bytes. The buffer holds any commit the packer can form. */
static fsimg_status_t
commit_append(littlefs_commit_t *commit, const void *bytes, size_t length,
    fsimg_error_t *error)
{
	if (length > commit->capacity - commit->length)
		return (fsimg_error_set(error, FSIMG_ESTATE, 0,
		    FSIMG_OP_WRITER, "littlefs commit exceeds its plan"));
	bcopy(bytes, commit->bytes + commit->length, length);
	commit->length += length;
	return (FSIMG_OK);
}

/* Append a tag, XORed with the one before it, and data when not NULL. */
static fsimg_status_t
commit_tag(littlefs_commit_t *commit, unsigned type, unsigned id,
    const void *data, size_t length, fsimg_error_t *error)
{
	uint32_t tag = littlefs_tag_encode(type, id, (unsigned)length);
	unsigned char raw[LITTLEFS_TAG_BYTES];
	fsimg_status_t status;

	fsimg_store_be32(raw, tag ^ commit->previous);
	commit->previous = tag;
	status = commit_append(commit, raw, sizeof(raw), error);
	if (status == FSIMG_OK && data != NULL)
		status = commit_append(commit, data, length, error);
	return (status);
}

/* Receive an inline file's content as its source is read. */
static fsimg_status_t
commit_content(void *argument, const unsigned char *bytes, size_t length,
    fsimg_error_t *error)
{
	if (length == 0)
		return (FSIMG_OK);
	return (commit_append(argument, bytes, length, error));
}

static fsimg_status_t
commit_super(littlefs_commit_t *commit, const littlefs_plan_t *plan,
    fsimg_error_t *error)
{
	const littlefs_config_t config = {
		.version = LITTLEFS_VERSION_2_0 +
		    commit->writer->options.littlefs_minor_version,
		.block_bytes = plan->block_bytes,
		.blocks = plan->blocks,
		.name_max = LITTLEFS_NAME_DEFAULT,
		.file_max = LITTLEFS_FILE_MAX,
		.attribute_max = LITTLEFS_ATTRIBUTE_MAX
	};
	unsigned char raw[LITTLEFS_CONFIG_BYTES];
	fsimg_status_t status;

	status = commit_tag(commit, LITTLEFS_TYPE_SUPER, 0, LITTLEFS_MAGIC,
	    LITTLEFS_MAGIC_BYTES, error);
	if (status != FSIMG_OK)
		return (status);
	littlefs_config_encode(&config, raw);
	return (commit_tag(commit, LITTLEFS_TYPE_INLINE, 0, raw, sizeof(raw),
	    error));
}

/*
 * Append the packer's current entry under id: its name, then its structure.
 * A skip list is named by its last block.
 */
static fsimg_status_t
commit_entry(littlefs_commit_t *commit, const littlefs_packer_t *packer,
    unsigned id, fsimg_error_t *error)
{
	const littlefs_plan_t *plan = packer->plan;
	const littlefs_row_t *row = &packer->row;
	unsigned char value[8];
	fsimg_status_t status;

	status = commit_tag(commit, row->directory ? LITTLEFS_TYPE_DIRECTORY :
	    LITTLEFS_TYPE_FILE, id, packer->child.name,
	    packer->child.name_length, error);
	if (status != FSIMG_OK)
		return (status);
	if (row->directory) {
		pair_encode(row->pair, value);
		return (commit_tag(commit, LITTLEFS_TYPE_DIRECTORY_PAIR, id,
		    value, sizeof(value), error));
	}
	if (row->blocks != 0) {
		fsimg_store_le32(value, 2 * plan->pairs + row->block +
		    row->blocks - 1);
		fsimg_store_le32(value + 4, row->size);
		return (commit_tag(commit, LITTLEFS_TYPE_SKIP_LIST, id, value,
		    sizeof(value), error));
	}
	status = commit_tag(commit, LITTLEFS_TYPE_INLINE, id, NULL, row->size,
	    error);
	if (status != FSIMG_OK)
		return (status);
	/* An empty file too, so that its source is checked for a change. */
	return (fsimg_writer_measure(commit->writer, packer->child.id,
	    row->size, commit_content, commit, error));
}

/*
 * Seal the commit and write it to both blocks of pair, as revision 1 and 2.
 * The bytes behind it are 0xff, the erased state releases that know only disk
 * version 2.0 rely on when they append.
 */
static fsimg_status_t
commit_write(littlefs_commit_t *commit, fsimg_emit_t *emit,
    const littlefs_plan_t *plan, uint32_t pair, fsimg_error_t *error)
{
	size_t crc_at = commit->length + LITTLEFS_TAG_BYTES;
	uint64_t offset;
	uint32_t crc;
	fsimg_status_t status;

	/* The CRC's own tag is under it; its value is filled in below. */
	status = commit_tag(commit, LITTLEFS_TYPE_CRC, LITTLEFS_ID_NONE,
	    "\0\0\0", LITTLEFS_CRC_BYTES, error);
	for (uint32_t i = 0; i < 2 && status == FSIMG_OK; i++) {
		fsimg_store_le32(commit->bytes, i + 1);
		crc = LITTLEFS_CRC_SEED;
		crc = littlefs_crc(crc, commit->bytes, crc_at);
		fsimg_store_le32(commit->bytes + crc_at, crc);
		offset = ((uint64_t)2 * pair + i) * plan->block_bytes;
		status = fsimg_emit_write(emit, offset, commit->bytes,
		    commit->length, error);
		if (status == FSIMG_OK)
			status = erased_fill(emit, offset + commit->length,
			    plan->block_bytes - commit->length, error);
	}
	return (status);
}

/* Encode the packer's current pair and write it. */
static fsimg_status_t
pair_emit(littlefs_packer_t *packer, littlefs_commit_t *commit,
    fsimg_emit_t *emit, fsimg_error_t *error)
{
	const littlefs_plan_t *plan = packer->plan;
	unsigned char next[LITTLEFS_PAIR_BYTES];
	unsigned id = 0;
	size_t planned;
	fsimg_status_t status = FSIMG_OK;

	if (packer->pair >= plan->pairs)
		return (fsimg_error_set(error, FSIMG_ESTATE, 0,
		    FSIMG_OP_WRITER, "littlefs pairs exceed their plan"));
	commit->length = LITTLEFS_REVISION_BYTES;
	commit->previous = UINT32_MAX;
	if (packer->directory == 0 && packer->first) {
		status = commit_super(commit, plan, error);
		id++;
	}
	while (status == FSIMG_OK) {
		status = littlefs_pack_entry(packer, error);
		if (status == FSIMG_OK)
			status = commit_entry(commit, packer, id++, error);
	}
	if (status != FSIMG_DONE)
		return (status);
	planned = packer->used - LITTLEFS_TAG_BYTES - LITTLEFS_CRC_BYTES;
	if (packer->pair + 1 < plan->pairs) {
		pair_encode(packer->pair + 1, next);
		status = commit_tag(commit, packer->continues ?
		    LITTLEFS_TYPE_HARD_TAIL : LITTLEFS_TYPE_SOFT_TAIL,
		    LITTLEFS_ID_NONE, next, sizeof(next), error);
	} else {
		planned -= LITTLEFS_TAG_BYTES + sizeof(next);
		status = FSIMG_OK;
	}
	if (status == FSIMG_OK && commit->length != planned)
		status = fsimg_error_set(error, FSIMG_ESTATE, 0,
		    FSIMG_OP_WRITER, "littlefs commit differs from its plan");
	if (status != FSIMG_OK)
		return (status);
	return (commit_write(commit, emit, plan, packer->pair, error));
}

static fsimg_status_t
pairs_emit(littlefs_plan_t *plan, fsimg_emit_t *emit, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	littlefs_commit_t commit = {
		.writer = writer,
		.capacity = littlefs_commit_capacity(plan)
	};
	littlefs_packer_t *packer;
	fsimg_error_t detail;
	fsimg_status_t status;

	packer = fsimg_alloc(writer->ctx, sizeof(*packer), &detail);
	commit.bytes = packer == NULL ? NULL :
	    fsimg_alloc(writer->ctx, commit.capacity, &detail);
	if (commit.bytes == NULL) {
		fsimg_dealloc(packer);
		if (error != NULL)
			*error = detail;
		return (detail.status);
	}
	status = littlefs_pack_start(packer, plan, error);
	while (status == FSIMG_OK) {
		status = littlefs_pack_pair(packer, error);
		if (status == FSIMG_OK)
			status = pair_emit(packer, &commit, emit, error);
	}
	if (status == FSIMG_DONE)
		status = packer->pair == plan->pairs ? FSIMG_OK :
		    fsimg_error_set(error, FSIMG_ESTATE, 0, FSIMG_OP_WRITER,
		    "littlefs pairs fall short of their plan");
	fsimg_dealloc(commit.bytes);
	fsimg_dealloc(packer);
	return (status);
}

/* Each block's data, behind its own pointers. */
static bool
region_place(void *argument, uint64_t index, fsimg_emit_region_t *region)
{
	const littlefs_placement_t *placement = argument;
	uint32_t header;

	if (index >= placement->blocks)
		return (false);
	header = 4 * littlefs_skip_pointers((uint32_t)index);
	region->image_offset = (placement->first + index) *
	    placement->block_bytes + header;
	region->capacity = placement->block_bytes - header;
	return (true);
}

/*
 * Write a file: the pointers of each block after the first, which name blocks
 * of the same run, its content between them, and the fill byte in what the
 * last block has left.
 */
static fsimg_status_t
file_emit(littlefs_plan_t *plan, fsimg_emit_t *emit, uint64_t id,
    const littlefs_row_t *row, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	littlefs_placement_t placement = {
		.block_bytes = plan->block_bytes,
		.first = 2 * plan->pairs + row->block,
		.blocks = row->blocks
	};
	fsimg_emit_payload_t payload = {
		.place = region_place,
		.placer_argument = &placement,
		.length = row->size,
		.initialized = row->size
	};
	unsigned char pointers[4 * LITTLEFS_LEVELS_MAX];
	unsigned count;
	uint32_t address, last_byte;
	fsimg_status_t status;

	for (uint32_t index = 1; index < row->blocks; index++) {
		address = placement.first + index;
		count = littlefs_skip_pointers(index);
		for (unsigned x = 0; x < count; x++)
			fsimg_store_le32(pointers + 4 * x,
			    address - (UINT32_C(1) << x));
		status = fsimg_session_charge(&writer->session, 0, 0, 1,
		    error);
		if (status == FSIMG_OK)
			status = fsimg_emit_write(emit, (uint64_t)address *
			    plan->block_bytes, pointers, 4 * (size_t)count,
			    error);
		if (status != FSIMG_OK)
			return (status);
	}
	status = fsimg_emit_copy(emit, id, &payload, error);
	if (status != FSIMG_OK)
		return (status);
	address = placement.first + littlefs_skip_locate(plan->block_bytes,
	    row->size - 1, &last_byte);
	return (unused_fill(plan, emit, (uint64_t)address * plan->block_bytes +
	    last_byte + 1, plan->block_bytes - last_byte - 1, error));
}
