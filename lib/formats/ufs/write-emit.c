/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <stdbool.h>
#include <string.h>
#include <strings.h>

#include "freebsd/fs.h"
#include "fsimg-endian.h"
#include "write-ufs.h"

/*
 * Emission (specs/design-ufs-driver.md, Emission) writes the plan into a
 * volume the common writer has zeroed, so a range nothing writes is already
 * the zero range the format requires. Three steps:
 *
 *   entries      each row in catalog order: the layout iterator walks the
 *                entry's run again with the geometry's addresses, appending
 *                the runs to the claims and filling each indirect block as
 *                its children are placed; then the content (a directory's
 *                chunks or a file's placed copy) and the inode;
 *   groups       the ranges the format owns join the claims, which are
 *                sealed; each group's header block is derived from them and
 *                from the rows whose inodes it holds, as verification's
 *                pass 2 derives it, and its counts go to the summary area
 *                and the totals;
 *   superblocks  the primary with the totals and the recovery record, then
 *                each group's copy.
 *
 * Memory is one buffer of each kind, whatever the volume: an inode block,
 * an indirect block per level, a group block, a summary-area block, a
 * directory chunk and the emission buffer. Every buffer is zeroed when it
 * begins a new block, so no byte of an earlier block is written again, and
 * each check hash is computed once, over the final bytes of its object.
 */

/* UFS2 inode field offsets, struct ufs2_dinode. */
#define	DI_MODE		0
#define	DI_NLINK	2
#define	DI_UID		4
#define	DI_GID		8
#define	DI_SIZE		16
#define	DI_BLOCKS	24
#define	DI_ATIME	32
#define	DI_MTIME	40
#define	DI_CTIME	48
#define	DI_BIRTHTIME	56
#define	DI_MTIMENSEC	64
#define	DI_ATIMENSEC	68
#define	DI_CTIMENSEC	72
#define	DI_BIRTHNSEC	76
#define	DI_GEN		80
#define	DI_DB		112
#define	DI_DIRDEPTH	240

/*
 * The open indirect block of one level: its buffer, its address and the
 * next pointer slot to fill. It is open from the layout's INDIRECT item
 * until the next item of its level or above, or the entry's end.
 */
typedef struct ufs_indirect {
	unsigned char	*block;
	ufs_frag_t	 at;
	uint32_t	 slot;
	bool		 open;
} ufs_indirect_t;

/*
 * The emission state. pending_first and pending_count are the claim being
 * coalesced. inodes holds the inode block at inodes_at while inodes_open.
 * pointers are the fifteen words of the entry being placed. The summary
 * block holds summary_used bytes, to be written summary_written bytes into
 * the summary area. The directory fields place a directory's chunks:
 * placer yields its regions, region is the current one with region_done
 * bytes of it used, and the emission buffer stages staged bytes for volume
 * offset stage_at.
 */
typedef struct ufs_emitter {
	fsimg_writer_t	*writer;
	fsimg_emit_t	*emit;
	ufs_plan_t	*plan;
	const ufs_geometry_t *g;
	fsimg_owner_runs_t *claims;
	ufs_frag_t	 pending_first;
	uint64_t	 pending_count;
	unsigned char	*inodes;
	ufs_frag_t	 inodes_at;
	bool		 inodes_open;
	ufs_indirect_t	 indirect[UFS_NIADDR];	/* level - 1 */
	uint64_t	 pointers[UFS_INODE_POINTERS];
	unsigned char	*group;
	unsigned char	*summary;
	uint64_t	 summary_used;
	uint64_t	 summary_written;
	ufs_counts_t	 totals;
	uint64_t	 child_cursor;
	ufs_dir_writer_t dir;
	ufs_placer_t	 placer;
	fsimg_emit_region_t region;
	uint64_t	 region_index;
	uint64_t	 region_done;
	unsigned char	*stage;
	size_t		 staged;
	uint64_t	 stage_at;
} ufs_emitter_t;

static fsimg_status_t corrupt_plan(const char *, fsimg_error_t *);
static fsimg_status_t emitter_init(fsimg_writer_t *, fsimg_emit_t *,
    ufs_emitter_t *, fsimg_error_t *);
static void	emitter_release(ufs_emitter_t *);
static fsimg_status_t write_frags(ufs_emitter_t *, ufs_frag_t, const void *,
    size_t, fsimg_error_t *);
static fsimg_status_t claim(ufs_emitter_t *, ufs_frag_t, uint64_t,
    fsimg_error_t *);
static fsimg_status_t claims_flush(ufs_emitter_t *, fsimg_error_t *);
static fsimg_status_t address(ufs_emitter_t *, uint64_t, ufs_frag_t *,
    uint64_t *, fsimg_error_t *);
static fsimg_status_t indirect_flush(ufs_emitter_t *, uint32_t,
    fsimg_error_t *);
static fsimg_status_t indirect_open(ufs_emitter_t *, uint32_t, ufs_frag_t,
    fsimg_error_t *);
static fsimg_status_t pointer_set(ufs_emitter_t *, ufs_lblk_t, ufs_frag_t,
    fsimg_error_t *);
static fsimg_status_t data_place(ufs_emitter_t *, const ufs_layout_item_t *,
    fsimg_error_t *);
static fsimg_status_t tree_place(ufs_emitter_t *, const ufs_row_t *,
    fsimg_error_t *);
static fsimg_status_t stage_flush(ufs_emitter_t *, fsimg_error_t *);
static fsimg_status_t dir_sink(void *, const unsigned char *,
    fsimg_error_t *);
static fsimg_status_t dir_emit(ufs_emitter_t *, uint64_t, const ufs_row_t *,
    fsimg_error_t *);
static fsimg_status_t file_emit(ufs_emitter_t *, uint64_t, const ufs_row_t *,
    fsimg_error_t *);
static fsimg_status_t inodes_flush(ufs_emitter_t *, fsimg_error_t *);
static fsimg_status_t inode_slot(ufs_emitter_t *, ufs_ino_t,
    unsigned char **, fsimg_error_t *);
static void	inode_encode(const ufs_emitter_t *, const ufs_row_t *,
    ufs_ino_t, const unsigned char *, unsigned char *);
static fsimg_status_t entry_emit(ufs_emitter_t *, uint64_t, fsimg_error_t *);
static fsimg_status_t format_claims(ufs_emitter_t *, fsimg_error_t *);
static fsimg_status_t census_take(ufs_emitter_t *, uint32_t, uint64_t *,
    ufs_census_t *, uint32_t *, fsimg_error_t *);
static fsimg_status_t summary_add(ufs_emitter_t *, const unsigned char *,
    fsimg_error_t *);
static fsimg_status_t group_emit(ufs_emitter_t *, uint32_t,
    ufs_claim_cursor_t *, uint64_t *, fsimg_error_t *);
static fsimg_status_t groups_emit(ufs_emitter_t *, fsimg_error_t *);
static fsimg_status_t super_write(ufs_emitter_t *, struct fs *, uint64_t,
    fsimg_error_t *);
static fsimg_status_t supers_emit(ufs_emitter_t *, fsimg_error_t *);

/* A layout that leaves the volume or disagrees with itself: a writer bug. */
static fsimg_status_t
corrupt_plan(const char *what, fsimg_error_t *error)
{
	return (fsimg_error_set(error, FSIMG_ESTATE, 0, FSIMG_OP_WRITER, what));
}

/*
 * Set up e and allocate its buffers and claims. On failure what was
 * allocated stays in e for emitter_release(), which the caller always
 * calls.
 */
static fsimg_status_t
emitter_init(fsimg_writer_t *writer, fsimg_emit_t *emit, ufs_emitter_t *e,
    fsimg_error_t *error)
{
	ufs_plan_t *plan = (ufs_plan_t *)writer->plan;
	const ufs_geometry_t *g = &plan->geometry;
	/* One block each, but the group block, which is cgsize bytes. */
	struct {
		unsigned char	**buffer;
		size_t		  bytes;
	} buffers[] = {
		{ &e->inodes, g->bsize },
		{ &e->indirect[0].block, g->bsize },
		{ &e->indirect[1].block, g->bsize },
		{ &e->indirect[2].block, g->bsize },
		{ &e->group, g->cgsize },
		{ &e->summary, g->bsize }
	};
	fsimg_error_t detail;

	bzero(e, sizeof(*e));
	e->writer = writer;
	e->emit = emit;
	e->plan = plan;
	e->g = g;
	e->dir.sink = dir_sink;
	e->dir.sink_argument = e;
	for (size_t i = 0; i < sizeof(buffers) / sizeof(buffers[0]); i++) {
		*buffers[i].buffer = fsimg_alloc(writer->ctx, buffers[i].bytes,
		    &detail);
		if (*buffers[i].buffer == NULL) {
			if (error != NULL)
				*error = detail;
			return (detail.status);
		}
	}
	bzero(e->summary, g->bsize);
	return (fsimg_owner_runs_new(&writer->session, "UFS fragment", 0,
	    g->fs_size, &e->claims, error));
}

static void
emitter_release(ufs_emitter_t *e)
{
	fsimg_owner_runs_free(e->claims);
	fsimg_dealloc(e->inodes);
	for (uint32_t i = 0; i < UFS_NIADDR; i++)
		fsimg_dealloc(e->indirect[i].block);
	fsimg_dealloc(e->group);
	fsimg_dealloc(e->summary);
}

/* Write length bytes at fragment frag, which the geometry places in 64 bits. */
static fsimg_status_t
write_frags(ufs_emitter_t *e, ufs_frag_t frag, const void *bytes,
    size_t length, fsimg_error_t *error)
{
	return (fsimg_emit_write(e->emit, frag * e->g->fsize, bytes, length,
	    error));
}

/*
 * Claim count fragments at first, coalescing a run that continues the
 * pending one. The claims are the maps' only source: a fragment no claim
 * covers is free, and the sealed claims refuse an overlap.
 */
static fsimg_status_t
claim(ufs_emitter_t *e, ufs_frag_t first, uint64_t count,
    fsimg_error_t *error)
{
	fsimg_status_t status;

	if (e->pending_count != 0 &&
	    first == e->pending_first + e->pending_count) {
		e->pending_count += count;
		return (FSIMG_OK);
	}
	status = claims_flush(e, error);
	e->pending_first = first;
	e->pending_count = count;
	return (status);
}

static fsimg_status_t
claims_flush(ufs_emitter_t *e, fsimg_error_t *error)
{
	fsimg_status_t status;

	if (e->pending_count == 0)
		return (FSIMG_OK);
	status = fsimg_owner_runs_append(e->claims, e->pending_first,
	    e->pending_count, error);
	e->pending_count = 0;
	return (status);
}

/* The fragment address of sequence position pos and the run from it. */
static fsimg_status_t
address(ufs_emitter_t *e, uint64_t pos, ufs_frag_t *frag,
    uint64_t *contiguous, fsimg_error_t *error)
{
	if (!ufs_sequence_address(e->g, pos, frag, contiguous))
		return (corrupt_plan("UFS entry lies past the data sequence",
		    error));
	return (FSIMG_OK);
}

/* Write and close the open indirect block of level, if any. */
static fsimg_status_t
indirect_flush(ufs_emitter_t *e, uint32_t level, fsimg_error_t *error)
{
	ufs_indirect_t *ind = &e->indirect[level - 1];

	if (!ind->open)
		return (FSIMG_OK);
	ind->open = false;
	return (write_frags(e, ind->at, ind->block, e->g->bsize, error));
}

/*
 * Open the indirect block of level at fragment at. The layout yields the
 * blocks of the pointer tree in preorder, so this block's arrival ends
 * every open block of its level or below; its parent is the open block one
 * level up, or, at the top of a tree, the inode's pointer of its level.
 */
static fsimg_status_t
indirect_open(ufs_emitter_t *e, uint32_t level, ufs_frag_t at,
    fsimg_error_t *error)
{
	ufs_indirect_t *ind = &e->indirect[level - 1], *parent;
	fsimg_status_t status;

	for (uint32_t l = 1; l <= level; l++) {
		status = indirect_flush(e, l, error);
		if (status != FSIMG_OK)
			return (status);
	}
	parent = level < UFS_NIADDR ? &e->indirect[level] : NULL;
	if (parent != NULL && parent->open) {
		if (parent->slot >= e->g->nindir)
			return (corrupt_plan("UFS indirect block overflows",
			    error));
		fsimg_store_le64(parent->block + (size_t)parent->slot++ * 8,
		    at);
	} else
		e->pointers[UFS_NDADDR + level - 1] = at;
	bzero(ind->block, e->g->bsize);
	ind->at = at;
	ind->slot = 0;
	ind->open = true;
	return (FSIMG_OK);
}

/* Point data block lbn at fragment at: a direct pointer or a level-1 slot. */
static fsimg_status_t
pointer_set(ufs_emitter_t *e, ufs_lblk_t lbn, ufs_frag_t at,
    fsimg_error_t *error)
{
	ufs_indirect_t *ind = &e->indirect[0];

	if (lbn < UFS_NDADDR) {
		e->pointers[lbn] = at;
		return (FSIMG_OK);
	}
	if (!ind->open || ind->slot >= e->g->nindir)
		return (corrupt_plan("UFS data block has no indirect slot",
		    error));
	fsimg_store_le64(ind->block + (size_t)ind->slot++ * 8, at);
	return (FSIMG_OK);
}

/*
 * Claim a data run and point its blocks. The sequence is whole blocks, so
 * a piece of the run that the volume keeps contiguous holds whole blocks,
 * or, for an entry of less than a block, the entry's one partial block.
 */
static fsimg_status_t
data_place(ufs_emitter_t *e, const ufs_layout_item_t *item,
    fsimg_error_t *error)
{
	uint32_t frag = e->g->frag;
	uint64_t done = 0, contiguous, take;
	ufs_lblk_t lbn = item->lbn;
	ufs_frag_t at;
	fsimg_status_t status;

	while (done < item->frags) {
		status = address(e, item->position + done, &at, &contiguous,
		    error);
		if (status != FSIMG_OK)
			return (status);
		take = item->frags - done;
		if (take > contiguous)
			take = contiguous;
		status = claim(e, at, take, error);
		for (uint64_t f = 0; status == FSIMG_OK && f < take; f += frag)
			status = pointer_set(e, lbn++, at + f, error);
		if (status != FSIMG_OK)
			return (status);
		done += take;
	}
	return (FSIMG_OK);
}

/*
 * Walk the entry's layout with the geometry's addresses: claim every block,
 * fill the inode's pointers and each indirect block, and write each
 * indirect block when its span ends. The fragments walked must be the
 * row's.
 */
static fsimg_status_t
tree_place(ufs_emitter_t *e, const ufs_row_t *row, fsimg_error_t *error)
{
	ufs_layout_t layout;
	ufs_layout_item_t item;
	uint64_t contiguous, held = 0;
	ufs_frag_t at;
	fsimg_status_t status = FSIMG_OK;

	ufs_layout_init(&layout, &e->plan->sizes, row->start, row->size);
	while (status == FSIMG_OK && ufs_layout_next(&layout, &item)) {
		held += item.frags;
		if (item.kind == UFS_LAYOUT_DATA) {
			status = data_place(e, &item, error);
			continue;
		}
		status = address(e, item.position, &at, &contiguous, error);
		if (status == FSIMG_OK && contiguous < item.frags)
			return (corrupt_plan("UFS indirect block crosses a "
			    "stretch of the data sequence", error));
		if (status == FSIMG_OK)
			status = claim(e, at, item.frags, error);
		if (status == FSIMG_OK)
			status = indirect_open(e, item.level, at, error);
	}
	for (uint32_t l = 1; status == FSIMG_OK && l <= UFS_NIADDR; l++)
		status = indirect_flush(e, l, error);
	if (status == FSIMG_OK && held != row->frags)
		return (corrupt_plan("UFS entry's layout disagrees with its row",
		    error));
	return (status);
}

/* Write the staged directory bytes, if any. */
static fsimg_status_t
stage_flush(ufs_emitter_t *e, fsimg_error_t *error)
{
	fsimg_status_t status;

	if (e->staged == 0)
		return (FSIMG_OK);
	status = fsimg_emit_write(e->emit, e->stage_at, e->stage, e->staged,
	    error);
	e->staged = 0;
	return (status);
}

/*
 * The directory writer's sink: stage the chunk at the next byte of the
 * directory's regions, which the placer yields as for a file's copy. The
 * stage holds one contiguous range, so it is written when it fills and
 * before the next region begins.
 */
static fsimg_status_t
dir_sink(void *argument, const unsigned char *chunk, fsimg_error_t *error)
{
	ufs_emitter_t *e = argument;
	fsimg_status_t status;

	if (e->region_done == e->region.capacity) {
		status = stage_flush(e, error);
		if (status != FSIMG_OK)
			return (status);
		if (!ufs_placer_region(&e->placer, e->region_index++,
		    &e->region) || e->region.capacity % UFS_DIR_CHUNK_BYTES != 0)
			return (corrupt_plan("UFS directory outgrows its "
			    "blocks", error));
		e->region_done = 0;
	}
	if (e->staged == 0)
		e->stage_at = e->region.image_offset + e->region_done;
	bcopy(chunk, e->stage + e->staged, UFS_DIR_CHUNK_BYTES);
	e->staged += UFS_DIR_CHUNK_BYTES;
	e->region_done += UFS_DIR_CHUNK_BYTES;
	if (e->staged == FSIMG_EMIT_BUFFER_BYTES)
		return (stage_flush(e, error));
	return (FSIMG_OK);
}

/*
 * Generate directory id's chunks into its blocks. Its parent ID is read
 * before the child walk, which reuses the catalog snapshot's buffer; the
 * chunks generated must be the ones planning counted.
 */
static fsimg_status_t
dir_emit(ufs_emitter_t *e, uint64_t id, const ufs_row_t *row,
    fsimg_error_t *error)
{
	const fsimg_catalog_entry_t *catalog;
	uint64_t parent_id = 0;
	fsimg_status_t status;

	if (id != 0) {
		status = fsimg_catalog_get(e->writer, id, &catalog, error);
		if (status != FSIMG_OK)
			return (status);
		parent_id = catalog->parent_id;
	}
	ufs_placer_init(&e->placer, e->g, &e->plan->sizes, row->start,
	    row->size);
	e->region = (fsimg_emit_region_t){ 0 };
	e->region_index = 0;
	e->region_done = 0;
	e->stage = fsimg_emit_buffer(e->emit);
	e->staged = 0;
	status = ufs_dir_generate(e->plan, &e->dir, &e->child_cursor, id,
	    parent_id, error);
	if (status == FSIMG_OK)
		status = stage_flush(e, error);
	if (status == FSIMG_OK &&
	    e->dir.chunks * UFS_DIR_CHUNK_BYTES != row->size)
		return (corrupt_plan("UFS directory's chunks disagree with its "
		    "planned size", error));
	return (status);
}

/* Copy a file's or a mapped link's content into its data blocks. */
static fsimg_status_t
file_emit(ufs_emitter_t *e, uint64_t id, const ufs_row_t *row,
    fsimg_error_t *error)
{
	fsimg_emit_payload_t payload = {
		.place = ufs_placer_region,
		.placer_argument = &e->placer,
		.length = row->size,
		.initialized = row->size
	};

	ufs_placer_init(&e->placer, e->g, &e->plan->sizes, row->start,
	    row->size);
	return (fsimg_emit_copy(e->emit, id, &payload, error));
}

/* Write the buffered inode block, if any. */
static fsimg_status_t
inodes_flush(ufs_emitter_t *e, fsimg_error_t *error)
{
	if (!e->inodes_open)
		return (FSIMG_OK);
	e->inodes_open = false;
	return (write_frags(e, e->inodes_at, e->inodes, e->g->bsize, error));
}

/*
 * The 256 bytes of inode number in the inode block buffer. An inode of
 * another block closes the buffered one; inodes come in rising order, so
 * each block is written once.
 */
static fsimg_status_t
inode_slot(ufs_emitter_t *e, ufs_ino_t number, unsigned char **raw,
    fsimg_error_t *error)
{
	ufs_frag_t block = ufs_inode_block(e->g, number);
	fsimg_status_t status;

	if (e->inodes_open && e->inodes_at != block) {
		status = inodes_flush(e, error);
		if (status != FSIMG_OK)
			return (status);
	}
	if (!e->inodes_open) {
		bzero(e->inodes, e->g->bsize);
		e->inodes_at = block;
		e->inodes_open = true;
	}
	*raw = e->inodes + (size_t)ufs_inode_slot(e->g, number) *
	    UFS2_INODE_BYTES;
	return (FSIMG_OK);
}

/*
 * Encode row as inode number into raw, zero since its block was opened
 * (specs/design-ufs.md, Inodes): the generation number is the inode
 * number, the block count the fragments held in 512-byte units, a
 * directory's depth its distance from the root, and the pointer area the
 * entry's pointers or, for an inline link, its target. Flags, the
 * attribute area, the kernel flags and the revision stay zero. The check
 * hash is last.
 */
static void
inode_encode(const ufs_emitter_t *e, const ufs_row_t *row, ufs_ino_t number,
    const unsigned char *target, unsigned char *raw)
{
	uint32_t crc;

	fsimg_store_le16(raw + DI_MODE, (uint16_t)row->mode);
	fsimg_store_le16(raw + DI_NLINK, (uint16_t)row->links);
	fsimg_store_le32(raw + DI_UID, row->uid);
	fsimg_store_le32(raw + DI_GID, row->gid);
	fsimg_store_le64(raw + DI_SIZE, row->size);
	fsimg_store_le64(raw + DI_BLOCKS,
	    row->frags * (e->g->fsize / UFS_DEV_BSIZE));
	fsimg_store_le64(raw + DI_ATIME, (uint64_t)row->atime);
	fsimg_store_le64(raw + DI_MTIME, (uint64_t)row->mtime);
	fsimg_store_le64(raw + DI_CTIME, (uint64_t)row->ctime);
	fsimg_store_le64(raw + DI_BIRTHTIME, (uint64_t)row->birthtime);
	fsimg_store_le32(raw + DI_MTIMENSEC, row->mtime_ns);
	fsimg_store_le32(raw + DI_ATIMENSEC, row->atime_ns);
	fsimg_store_le32(raw + DI_CTIMENSEC, row->ctime_ns);
	fsimg_store_le32(raw + DI_BIRTHNSEC, row->birthtime_ns);
	fsimg_store_le32(raw + DI_GEN, (uint32_t)number);
	if (target != NULL)
		bcopy(target, raw + DI_DB, (size_t)row->size);
	else
		for (uint32_t i = 0; i < UFS_INODE_POINTERS; i++)
			fsimg_store_le64(raw + DI_DB + 8 * i, e->pointers[i]);
	if ((row->mode & UFS_IFMT) == UFS_IFDIR)
		fsimg_store_le32(raw + DI_DIRDEPTH, row->depth);
	/* A 256-byte span always covers the hash field. */
	(void)ufs_inode_hash(raw, &crc);
	fsimg_store_le32(raw + UFS2_INODE_CKHASH_OFFSET, crc);
}

/*
 * Step 1 for row id, inode id + 2: its blocks and indirect blocks, its
 * content, then its inode. Every file's source is copied, an empty one
 * included, so a source changed since planning fails here. A short link's
 * target is read into the emission buffer and must have the planned
 * length, the size its inode records.
 */
static fsimg_status_t
entry_emit(ufs_emitter_t *e, uint64_t id, fsimg_error_t *error)
{
	unsigned char *target = NULL, *raw;
	ufs_row_t row;
	size_t length;
	fsimg_status_t status;

	status = fsimg_session_charge(&e->writer->session, 0, 0, 1, error);
	if (status == FSIMG_OK)
		status = ufs_row_get(e->plan, id, &row, error);
	if (status != FSIMG_OK)
		return (status);
	bzero(e->pointers, sizeof(e->pointers));
	if (row.frags != 0) {
		status = tree_place(e, &row, error);
		if (status != FSIMG_OK)
			return (status);
	}
	switch (row.mode & UFS_IFMT) {
	case UFS_IFDIR:
		status = dir_emit(e, id, &row, error);
		break;
	case UFS_IFREG:
		/* An empty file is copied too: the copy validates its source. */
		status = file_emit(e, id, &row, error);
		break;
	case UFS_IFLNK:
		if (row.frags != 0) {
			status = file_emit(e, id, &row, error);
			break;
		}
		/* A short link's target is the inode's pointer area. */
		target = fsimg_emit_buffer(e->emit);
		status = fsimg_writer_link_target(e->writer, id, target,
		    &length, error);
		if (status == FSIMG_OK && length != row.size)
			status = fsimg_error_set(error, FSIMG_ESOURCE_CHANGED, 0,
			    FSIMG_OP_WRITER, "symbolic link target changed "
			    "length since planning");
		break;
	default:
		break;		/* a FIFO has no content */
	}
	if (status == FSIMG_OK)
		status = inode_slot(e, (ufs_ino_t)id + UFS_ROOT_INODE, &raw,
		    error);
	if (status == FSIMG_OK)
		inode_encode(e, &row, (ufs_ino_t)id + UFS_ROOT_INODE, target,
		    raw);
	return (status);
}

/*
 * The ranges the format owns, as verification claims them: the summary
 * area, all of group 0 before its data area, and in every other group the
 * span from its superblock copy to its data area. The fragments before a
 * later group's copy are data fragments, which the sequence leaves free.
 */
static fsimg_status_t
format_claims(ufs_emitter_t *e, fsimg_error_t *error)
{
	const ufs_geometry_t *g = e->g;
	ufs_frag_t first, start;
	uint64_t count;
	fsimg_status_t status;

	ufs_summary_range(g, &first, &count);
	status = claim(e, first, count, error);
	for (uint32_t c = 0; status == FSIMG_OK && c < g->ncg; c++) {
		start = c == 0 ? 0 : ufs_group_sblock(g, c);
		status = claim(e, start, ufs_group_data(g, c) - start, error);
	}
	if (status == FSIMG_OK)
		status = claims_flush(e, error);
	return (status);
}

/*
 * Mark in group c's inode map the inodes in use from row *row_id on,
 * counting them and the directories among them in census. Inodes 2 to
 * entries + 1 are the rows', so the group's are a prefix of its table.
 * *initialized is the group's cg_initediblk (specs/design-ufs.md, Inodes):
 * the inodes up to the last in use, inodes 0 and 1 included, rounded up to
 * a block of inodes, at least two blocks and at most ipg.
 */
static fsimg_status_t
census_take(ufs_emitter_t *e, uint32_t c, uint64_t *row_id,
    ufs_census_t *census, uint32_t *initialized, fsimg_error_t *error)
{
	const ufs_geometry_t *g = e->g;
	unsigned char *map = e->group + g->cg.iusedoff;
	uint64_t low = (uint64_t)c * g->ipg, high = low + g->ipg;
	uint64_t end = e->plan->entries + UFS_ROOT_INODE, used, i;
	ufs_row_t row;
	fsimg_status_t status;

	if (high > end)
		high = end;
	*census = (ufs_census_t){ 0 };
	for (; *row_id + UFS_ROOT_INODE < high; (*row_id)++) {
		status = ufs_row_get(e->plan, *row_id, &row, error);
		if (status != FSIMG_OK)
			return (status);
		i = *row_id + UFS_ROOT_INODE - low;
		map[i / 8] |= (unsigned char)(1u << (i % 8));
		census->inodes++;
		if ((row.mode & UFS_IFMT) == UFS_IFDIR)
			census->directories++;
	}
	used = high > low ? high - low : 0;
	used = roundup(used, (uint64_t)g->inopb);
	if (used < 2 * (uint64_t)g->inopb)
		used = 2 * (uint64_t)g->inopb;
	*initialized = used < g->ipg ? (uint32_t)used : g->ipg;
	return (FSIMG_OK);
}

/* Append a group's 16-byte summary entry, writing each block as it fills. */
static fsimg_status_t
summary_add(ufs_emitter_t *e, const unsigned char *entry,
    fsimg_error_t *error)
{
	fsimg_status_t status;

	bcopy(entry, e->summary + e->summary_used, UFS_CS_BYTES);
	e->summary_used += UFS_CS_BYTES;
	if (e->summary_used < e->g->bsize)
		return (FSIMG_OK);
	status = fsimg_emit_write(e->emit, (uint64_t)e->g->sb->fs_csaddr *
	    e->g->fsize + e->summary_written, e->summary, e->g->bsize, error);
	e->summary_written += e->g->bsize;
	e->summary_used = 0;
	bzero(e->summary, e->g->bsize);
	return (status);
}

/*
 * Step 2 for group c: its free fragments from the claims at the cursor,
 * its inodes in use from the rows at *row_id, then the deriver builds the
 * header block as verification's pass 2 does. The writer's own values
 * stand where verification passes a stored header's: the initialized
 * count, the format time, and zero rotors, unreferenced count and hash.
 */
static fsimg_status_t
group_emit(ufs_emitter_t *e, uint32_t c, ufs_claim_cursor_t *cursor,
    uint64_t *row_id, fsimg_error_t *error)
{
	const ufs_geometry_t *g = e->g;
	unsigned char stored[UFS_CG_HEADER_BYTES];
	struct cg own = { 0 };
	ufs_census_t census;
	ufs_counts_t counts;
	uint32_t initialized, crc;
	const char *what = NULL;
	fsimg_status_t status;

	status = fsimg_session_charge(&e->writer->session, 0, 0, 1, error);
	if (status != FSIMG_OK)
		return (status);
	bzero(e->group, g->cgsize);
	status = ufs_group_free_mark(g, c, cursor, e->group + g->cg.freeoff,
	    error);
	if (status == FSIMG_OK)
		status = census_take(e, c, row_id, &census, &initialized,
		    error);
	if (status != FSIMG_OK)
		return (status);

	own.cg_initediblk = initialized;
	own.cg_time = e->plan->format_time;
	ufs_cg_encode(&own, stored);
	status = ufs_group_derive(g, c, stored, e->group, &census, &counts,
	    &what);
	if (status != FSIMG_OK)
		return (corrupt_plan(what, error));
	/* fs_cgsize always covers the header's hash field. */
	(void)ufs_cg_hash(e->group, g->cgsize, &crc);
	fsimg_store_le32(e->group + UFS_CG_CKHASH_OFFSET, crc);
	status = write_frags(e, ufs_group_header(g, c), e->group, g->cgsize,
	    error);
	if (status != FSIMG_OK)
		return (status);
	e->totals.ndir += counts.ndir;
	e->totals.nbfree += counts.nbfree;
	e->totals.nifree += counts.nifree;
	e->totals.nffree += counts.nffree;
	return (summary_add(e, e->group + UFS_CG_CS_OFFSET, error));
}

/*
 * Step 2: seal the claims with the format's ranges, derive every group in
 * order, write the summary area's last block, and require that every
 * claim and every row was consumed.
 */
static fsimg_status_t
groups_emit(ufs_emitter_t *e, fsimg_error_t *error)
{
	ufs_claim_cursor_t cursor;
	uint64_t row_id = 0;
	fsimg_status_t status;

	status = format_claims(e, error);
	if (status == FSIMG_OK)
		status = ufs_claims_open(&cursor, &e->writer->session,
		    e->claims, error);
	for (uint32_t c = 0; status == FSIMG_OK && c < e->g->ncg; c++)
		status = group_emit(e, c, &cursor, &row_id, error);
	if (status == FSIMG_OK)
		status = ufs_claims_drain(&cursor, error);
	/* The claims refuse an overlap as a corrupt volume: here it is ours. */
	if (status == FSIMG_ECORRUPT)
		return (corrupt_plan("UFS layout claims a fragment twice",
		    error));
	if (status == FSIMG_OK && e->summary_used != 0)
		status = fsimg_emit_write(e->emit,
		    (uint64_t)e->g->sb->fs_csaddr * e->g->fsize +
		    e->summary_written, e->summary, e->summary_used, error);
	if (status == FSIMG_OK && row_id != e->plan->entries)
		return (corrupt_plan("UFS rows outnumber the groups' inodes",
		    error));
	return (status);
}

/*
 * Encode sb with fs_sblockactualloc at, hash it over fs_sbsize bytes and
 * write those bytes at at. The bytes past the encoded 1376 are zero.
 */
static fsimg_status_t
super_write(ufs_emitter_t *e, struct fs *sb, uint64_t at, fsimg_error_t *error)
{
	unsigned char *raw = fsimg_emit_buffer(e->emit);
	size_t sbsize = (size_t)sb->fs_sbsize;
	uint32_t crc;

	sb->fs_sblockactualloc = (int64_t)at;
	sb->fs_ckhash = 0;
	bzero(raw, sbsize);
	ufs_super_encode(sb, raw);
	/* The validation held fs_sbsize to [1376, 8192]. */
	(void)ufs_super_hash(raw, sbsize, &crc);
	fsimg_store_le32(raw + UFS_SUPER_CKHASH_OFFSET, crc);
	return (fsimg_emit_write(e->emit, at, raw, sbsize, error));
}

/*
 * Step 3: the primary at 65536 with the totals, the recovery record in the
 * 20 bytes before it (the UFS2 magic, fs_fsbtodb, fs_sblkno, fs_fpg and
 * fs_ncg), then each group's copy of the same superblock at its own
 * location.
 */
static fsimg_status_t
supers_emit(ufs_emitter_t *e, fsimg_error_t *error)
{
	const ufs_geometry_t *g = e->g;
	unsigned char record[UFS_RECOVERY_BYTES];
	struct fs sb = *e->plan->sb;
	fsimg_status_t status;

	sb.fs_cstotal.cs_ndir = e->totals.ndir;
	sb.fs_cstotal.cs_nbfree = e->totals.nbfree;
	sb.fs_cstotal.cs_nifree = e->totals.nifree;
	sb.fs_cstotal.cs_nffree = e->totals.nffree;
	status = super_write(e, &sb, UFS_SUPER_AT_UFS2, error);
	if (status != FSIMG_OK)
		return (status);
	fsimg_store_le32(record, (uint32_t)FS_UFS2_MAGIC);
	fsimg_store_le32(record + 4, (uint32_t)sb.fs_fsbtodb);
	fsimg_store_le32(record + 8, (uint32_t)sb.fs_sblkno);
	fsimg_store_le32(record + 12, (uint32_t)sb.fs_fpg);
	fsimg_store_le32(record + 16, sb.fs_ncg);
	status = fsimg_emit_write(e->emit, UFS_SUPER_AT_UFS2 - sizeof(record),
	    record, sizeof(record), error);
	for (uint32_t c = 0; status == FSIMG_OK && c < g->ncg; c++)
		status = super_write(e, &sb,
		    ufs_group_sblock(g, c) * g->fsize, error);
	return (status);
}

fsimg_status_t
ufs_write_emit(fsimg_writer_t *writer, fsimg_emit_t *emit,
    fsimg_error_t *error)
{
	ufs_emitter_t e;
	fsimg_status_t status;

	status = emitter_init(writer, emit, &e, error);
	for (uint64_t id = 0; status == FSIMG_OK && id < e.plan->entries; id++)
		status = entry_emit(&e, id, error);
	/* The last inode block has no later inode to close it. */
	if (status == FSIMG_OK)
		status = inodes_flush(&e, error);
	if (status == FSIMG_OK)
		status = claims_flush(&e, error);
	if (status == FSIMG_OK)
		status = groups_emit(&e, error);
	if (status == FSIMG_OK)
		status = supers_emit(&e, error);
	emitter_release(&e);
	return (status);
}
