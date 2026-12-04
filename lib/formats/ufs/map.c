/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * The one descent from a logical block of an inode's content to the
 * fragments that hold it. The path to block n depends on n alone: a direct
 * pointer, or an inode indirect pointer followed by one, two or three
 * entries of indirect blocks, so no chain of pointers can lengthen it or
 * form a cycle. Each pointer is proved by ufs_run_check() with the length
 * its position implies before it is followed or returned, and a zero
 * pointer is a hole covering every block beneath it.
 *
 * ufs_map() returns one extent; ufs_map_walk() iterates it over the whole
 * inode for verification, reporting each indirect block once and checking
 * that pointers past the last block the size needs are zero.
 */

#include "config.h"

#include <stdbool.h>
#include <stdint.h>

#include "internal.h"
#include "ufs.h"

/* The most pointers of one array an extent from ufs_map() covers. */
#define	UFS_MAP_REACH	64u

/*
 * The path to a logical block: depth indirect blocks lie between the
 * inode and the data pointer, and slot[k] is the pointer taken at step k,
 * slot[0] among the inode's fifteen words and slot[k] for k >= 1 in the
 * indirect block at depth k. under[k] is the number of logical blocks one
 * pointer at step k covers, 1 at the last step.
 */
typedef struct ufs_path {
	uint32_t	 depth;
	uint32_t	 slot[UFS_INDIRECT_LEVELS + 1];
	uint64_t	 under[UFS_INDIRECT_LEVELS + 1];
} ufs_path_t;

/*
 * What one descent found besides its extent: the indirect blocks it
 * entered, entered of them, block[k] at depth k + 1.
 */
typedef struct ufs_trail {
	uint32_t	 entered;
	ufs_frag_t	 block[UFS_INDIRECT_LEVELS];
} ufs_trail_t;

static fsimg_status_t	descend(fsimg_reader_t *, const ufs_inode_t *,
			    ufs_lblk_t, uint32_t, ufs_path_t *, ufs_trail_t *,
			    ufs_extent_t *, fsimg_error_t *);
static bool		path_of(const ufs_geometry_t *, ufs_lblk_t,
			    ufs_path_t *);
static fsimg_status_t	indirect_load(fsimg_reader_t *, uint32_t, int64_t,
			    const unsigned char **, ufs_frag_t *,
			    fsimg_error_t *);
static fsimg_status_t	form_check(const ufs_inode_t *, fsimg_error_t *);
static fsimg_status_t	tail_zero(const ufs_geometry_t *, const unsigned char *,
			    uint32_t, uint32_t, fsimg_error_t *);
static fsimg_status_t	inode_tail_zero(const ufs_geometry_t *,
			    const ufs_inode_t *, fsimg_error_t *);
static uint64_t		blocks_needed(const ufs_geometry_t *, uint64_t);
static bool		on_path(const ufs_path_t *, const ufs_path_t *,
			    uint32_t);

/*
 * The blocks an inode of size bytes needs; its last block is one less.
 * size is below 2^63 and bsize at least 4096, so the count is exact.
 */
static uint64_t
blocks_needed(const ufs_geometry_t *g, uint64_t size)
{
	return ((size + g->bsize - 1) >> g->bshift);
}

/*
 * The path to logical block n, or false when n lies beyond the triple
 * indirect tree. With p pointers per block that is 12 + p + p^2 + p^3
 * blocks; p is at most 16384, so the products fit 64 bits.
 */
static bool
path_of(const ufs_geometry_t *g, ufs_lblk_t n, ufs_path_t *out)
{
	uint64_t p = g->nindir, span = 1;

	if (n < UFS_DIRECT_POINTERS) {
		out->depth = 0;
		out->slot[0] = (uint32_t)n;
		out->under[0] = 1;
		return (true);
	}
	n -= UFS_DIRECT_POINTERS;
	for (uint32_t depth = 1; depth <= UFS_INDIRECT_LEVELS; depth++) {
		span *= p;
		if (n < span) {
			out->depth = depth;
			out->slot[0] = UFS_DIRECT_POINTERS + depth - 1;
			out->under[0] = span;
			for (uint32_t k = depth; k >= 1; k--) {
				out->slot[k] = (uint32_t)(n % p);
				n /= p;
			}
			for (uint32_t k = 1; k <= depth; k++)
				out->under[k] = out->under[k - 1] / p;
			return (true);
		}
		n -= span;
	}
	return (false);
}

/*
 * Only block addresses are mapped. A snapshot's words are not all
 * addresses, and an inline link, a device, a FIFO or a socket has none,
 * which no caller should pass.
 */
static fsimg_status_t
form_check(const ufs_inode_t *ino, fsimg_error_t *error)
{
	switch (ino->form) {
	case UFS_FORM_BLOCKS:
		return (FSIMG_OK);
	case UFS_FORM_SNAPSHOT:
		return (ufs_reject(error, FSIMG_EUNSUPPORTED,
		    "snapshot content"));
	default:
		return (fsimg_error_set(error, FSIMG_ESTATE, 0, FSIMG_OP_READER,
		    "UFS inode without block addresses mapped"));
	}
}

/*
 * Make the indirect window of depth level + 1 hold the block pointer
 * names, proved as a whole block first, and return its bytes and address.
 * The window keeps its block until a descent needs another at that depth,
 * so a walk forward reads each indirect block once. One unit of work per
 * block read.
 */
static fsimg_status_t
indirect_load(fsimg_reader_t *reader, uint32_t level, int64_t pointer,
    const unsigned char **bytes, ufs_frag_t *addr, fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	const ufs_geometry_t *g = &ufs->geometry;
	ufs_window_t *w = &ufs->indirect[level];
	const char *what;
	ufs_run_t run;
	fsimg_status_t status;

	status = ufs_run_check(g, pointer, g->frag, &run, &what);
	if (status != FSIMG_OK)
		return (ufs_reject(error, status, "indirect block pointer"));
	*addr = run.addr;
	*bytes = w->bytes;
	if (w->keyed && w->key == run.addr)
		return (FSIMG_OK);
	w->keyed = false;
	status = fsimg_session_charge(&reader->session, 0, 0, 1, error);
	if (status != FSIMG_OK)
		return (status);
	status = ufs_read(reader, run.addr, w->bytes, g->bsize,
	    "indirect block", error);
	if (status != FSIMG_OK)
		return (status);
	w->key = run.addr;
	w->keyed = true;
	return (FSIMG_OK);
}

/*
 * The descent for logical block n, at most the inode's last block. It
 * follows the path, proving each pointer, and fills *out with the extent
 * that starts at n. A zero pointer at step k is a hole over the rest of
 * that pointer's span; the zero pointers after it in the same array extend
 * the hole. A data pointer is a run of the tail rule's fragments; the
 * pointers after it in the same array extend the run while each names the
 * next block's fragments and passes the run check. Either extension stops
 * at the first of:
 *
 *   - the inode's last block, so no pointer beyond it is read;
 *   - the array's end: twelve direct pointers in the inode, one pointer
 *     for each of its indirect pointers, nindir in an indirect block;
 *   - the reach-th pointer of the array, counting the first.
 *
 * trail records the indirect blocks entered.
 */
static fsimg_status_t
descend(fsimg_reader_t *reader, const ufs_inode_t *ino, ufs_lblk_t n,
    uint32_t reach, ufs_path_t *path, ufs_trail_t *trail, ufs_extent_t *out,
    fsimg_error_t *error)
{
	const ufs_geometry_t *g = &ufs_state(reader)->geometry;
	const unsigned char *array = NULL;	/* NULL: the inode's words */
	uint64_t end = blocks_needed(g, ino->size), before, limit;
	uint32_t slots, k, frags;	/* k: the step the descent stopped at */
	int64_t pointer;
	const char *what;
	ufs_run_t run;
	fsimg_status_t status;

	if (n >= end || !path_of(g, n, path))
		return (fsimg_error_set(error, FSIMG_ESTATE, 0, FSIMG_OP_READER,
		    "UFS block mapped past the inode's size"));
	trail->entered = 0;
	for (k = 0;; k++) {
		pointer = array == NULL ? ino->area.addr[path->slot[k]] :
		    ufs_pointer_load(g->version, array, path->slot[k]);
		if (pointer == 0 || k == path->depth)
			break;
		status = indirect_load(reader, k, pointer, &array,
		    &trail->block[k], error);
		if (status != FSIMG_OK)
			return (status);
		trail->entered = k + 1;
	}

	/*
	 * The slots of the array the descent stopped in: the twelve direct
	 * pointers, the one inode word of an indirect tree, or an indirect
	 * block; and the blocks left from n to the file's end.
	 */
	if (array != NULL)
		slots = g->nindir;
	else
		slots = path->depth == 0 ? UFS_DIRECT_POINTERS : path->slot[0] + 1;
	if (slots - path->slot[k] > reach)
		slots = path->slot[k] + reach;
	limit = end - n;

	*out = (ufs_extent_t){ .first = n };
	if (pointer == 0) {
		/* The blocks of this pointer's span at or after n. */
		before = 0;
		for (uint32_t j = k + 1; j <= path->depth; j++)
			before += path->slot[j] * path->under[j];
		out->hole = true;
		out->blocks = path->under[k] - before;
		for (uint32_t s = path->slot[k] + 1;
		    s < slots && out->blocks < limit; s++) {
			pointer = array == NULL ? ino->area.addr[s] :
			    ufs_pointer_load(g->version, array, s);
			if (pointer != 0)
				break;
			out->blocks += path->under[k];
		}
		if (out->blocks > limit)
			out->blocks = limit;
		return (FSIMG_OK);
	}

	frags = ufs_block_frags(g, ino->size, n);
	status = ufs_run_check(g, pointer, frags, &out->run, &what);
	if (status != FSIMG_OK)
		return (ufs_reject(error, status, "block pointer"));
	out->blocks = 1;
	for (uint32_t s = path->slot[k] + 1;
	    s < slots && out->blocks < limit; s++) {
		pointer = array == NULL ? ino->area.addr[s] :
		    ufs_pointer_load(g->version, array, s);
		frags = ufs_block_frags(g, ino->size, n + out->blocks);
		if (pointer <= 0 ||
		    (uint64_t)pointer != out->run.addr + out->run.frags ||
		    ufs_run_check(g, pointer, frags, &run, &what) != FSIMG_OK)
			break;
		out->run.frags += frags;
		out->blocks++;
	}
	return (FSIMG_OK);
}

/*
 * The extent of inode ino's content that starts at logical block n, which
 * must lie below the blocks its size needs: a hole, clipped to the file's
 * last block, or a run of proved fragments.
 *
 * Its callers, resolve and ufs_content_read(), map again at each offset
 * they reach, and common delivery resolves once per batch of whatever size
 * its caller reads. An extent therefore covers at most UFS_MAP_REACH
 * pointers of the array it ends in, so one call inspects at most
 * UFS_MAP_REACH + UFS_INDIRECT_LEVELS pointers and reading a file costs
 * O(UFS_MAP_REACH) inspections per batch, linear in the file, rather than
 * a scan to the array's end from every batch's offset. A hole still covers
 * every block beneath each zero pointer, so an empty triple-indirect tree
 * is one call.
 */
fsimg_status_t
ufs_map(fsimg_reader_t *reader, const ufs_inode_t *ino, ufs_lblk_t n,
    ufs_extent_t *out, fsimg_error_t *error)
{
	ufs_path_t path;
	ufs_trail_t trail;
	fsimg_status_t status;

	status = form_check(ino, error);
	if (status != FSIMG_OK)
		return (status);
	return (descend(reader, ino, n, UFS_MAP_REACH, &path, &trail, out,
	    error));
}

/*
 * Whether the indirect block at depth k + 1 of path is the one on the
 * path to the inode's last block, last: the only block of its depth whose
 * slots can end before its last.
 */
static bool
on_path(const ufs_path_t *path, const ufs_path_t *last, uint32_t k)
{
	if (path->depth != last->depth)
		return (false);
	for (uint32_t j = 0; j <= k; j++)
		if (path->slot[j] != last->slot[j])
			return (false);
	return (true);
}

/* The pointers of array after slot last, up to slots, are all zero. */
static fsimg_status_t
tail_zero(const ufs_geometry_t *g, const unsigned char *array, uint32_t last,
    uint32_t slots, fsimg_error_t *error)
{
	for (uint32_t s = last + 1; s < slots; s++)
		if (ufs_pointer_load(g->version, array, s) != 0)
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "pointer past the inode's size"));
	return (FSIMG_OK);
}

/*
 * The inode's words its size does not need are zero: every word of an
 * empty inode, else the direct pointers past the last block and each
 * indirect pointer whose tree starts past it.
 */
static fsimg_status_t
inode_tail_zero(const ufs_geometry_t *g, const ufs_inode_t *ino,
    fsimg_error_t *error)
{
	uint64_t end = blocks_needed(g, ino->size), start = 0, span = 1;
	uint32_t s;

	for (s = 0; s < UFS_INODE_POINTERS; s++) {
		if (s >= UFS_DIRECT_POINTERS)
			span *= g->nindir;
		if (start >= end && ino->area.addr[s] != 0)
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "pointer past the inode's size"));
		start += span;
	}
	return (FSIMG_OK);
}

/*
 * Walk inode ino's whole allocation for verification, block 0 to the last,
 * through ufs_map()'s descent, and add the fragments it holds to *held.
 * One unit of work is charged per extent. visit receives each indirect
 * block, when the walk first enters it, and each data run. An indirect
 * block is entered when its path from the inode differs from the previous
 * extent's, never when a window merely holds it, so two inodes sharing a
 * block each report it. The walk also applies the inode-field rules read
 * off the allocation: the words of the inode and of each indirect block
 * past the last slot the size needs are zero, the last block is allocated,
 * and a directory has no hole.
 */
fsimg_status_t
ufs_map_walk(fsimg_reader_t *reader, const ufs_inode_t *ino, ufs_visit_t visit,
    void *arg, uint64_t *held, fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	const ufs_geometry_t *g = &ufs->geometry;
	uint64_t end = blocks_needed(g, ino->size);
	ufs_path_t path, previous = { .depth = UINT32_MAX }, last;
	ufs_trail_t trail;
	ufs_extent_t extent;
	ufs_run_t run;
	uint64_t own = 0;
	uint32_t first_new;
	fsimg_status_t status;

	status = form_check(ino, error);
	if (status != FSIMG_OK)
		return (status);
	status = inode_tail_zero(g, ino, error);
	if (status != FSIMG_OK)
		return (status);
	if (end == 0)
		return (FSIMG_OK);
	/* The file-size limit keeps every size inside the pointer tree. */
	if (!path_of(g, end - 1, &last))
		return (ufs_reject(error, FSIMG_ECORRUPT, "inode size"));

	for (ufs_lblk_t n = 0; n < end; n += extent.blocks) {
		/*
		 * One unit of work per extent, and no inode holds more
		 * fragments than the volume: each extent but a hole adds at
		 * least one, so pointers that all name one block end here.
		 */
		status = fsimg_session_charge(&reader->session, 0, 0, 1, error);
		if (status != FSIMG_OK)
			return (status);
		if (own > g->fs_size)
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "inode holds more fragments than the volume"));
		/*
		 * The walk advances by whole extents, which end at array
		 * boundaries, so each pointer is inspected a bounded number
		 * of times and the extent need not be bounded.
		 */
		status = descend(reader, ino, n, UINT32_MAX, &path, &trail,
		    &extent, error);
		if (status != FSIMG_OK)
			return (status);

		/* The first entered block whose path differs from the last. */
		first_new = 0;
		while (first_new < trail.entered &&
		    path.depth == previous.depth &&
		    path.slot[first_new] == previous.slot[first_new])
			first_new++;
		previous = path;
		/* Checked before any visit, while the windows hold the path. */
		for (uint32_t k = first_new; k < trail.entered; k++) {
			if (!on_path(&path, &last, k))
				continue;
			status = tail_zero(g, ufs->indirect[k].bytes,
			    last.slot[k + 1], g->nindir, error);
			if (status != FSIMG_OK)
				return (status);
		}
		for (uint32_t k = first_new; k < trail.entered; k++) {
			run = (ufs_run_t){ .addr = trail.block[k],
			    .frags = g->frag };
			status = visit(reader, arg, &run, true, error);
			if (status != FSIMG_OK)
				return (status);
			own += g->frag;
		}
		if (extent.hole) {
			if (ino->kind == FSIMG_ENTRY_DIRECTORY)
				return (ufs_reject(error, FSIMG_ECORRUPT,
				    "hole in a directory"));
			if (n + extent.blocks == end)
				return (ufs_reject(error, FSIMG_ECORRUPT,
				    "file ending in a hole"));
			continue;
		}
		status = visit(reader, arg, &extent.run, false, error);
		if (status != FSIMG_OK)
			return (status);
		own += extent.run.frags;
	}
	*held += own;
	return (FSIMG_OK);
}
