/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * Content: the logical bytes of an inode, located by ufs_map(). Two
 * readers use them. Common delivery asks resolve for the extent holding
 * one offset of the current file and reads the volume bytes itself, or
 * zeros for a hole. The driver's own readers, directory preparation and
 * symbolic-link replay, copy a logical range of an inode into a buffer of
 * theirs with ufs_content_read(). Both take every address from the one
 * descent, so a snapshot's words, an inline target or a device number are
 * never read as addresses: ufs_map() refuses those forms.
 */

#include "config.h"

#include <strings.h>

#include "internal.h"
#include "ufs.h"

static fsimg_status_t	extent_bytes(fsimg_reader_t *, const ufs_inode_t *,
			    const ufs_extent_t *, ufs_foff_t *, uint64_t *,
			    fsimg_error_t *);

/*
 * The logical byte range an extent of ino covers: from its first block's
 * offset, blocks whole blocks for a hole and the run's fragments for
 * stored bytes, clipped to the size. ufs_map() returns extents below the
 * last block the size needs, so the range starts inside the size.
 */
static fsimg_status_t
extent_bytes(fsimg_reader_t *reader, const ufs_inode_t *ino,
    const ufs_extent_t *extent, ufs_foff_t *start, uint64_t *length,
    fsimg_error_t *error)
{
	const ufs_geometry_t *g = &ufs_state(reader)->geometry;
	uint64_t bytes;
	bool fits;

	if (extent->hole)
		fits = fsimg_mul_u64(extent->blocks, g->bsize, &bytes);
	else
		fits = fsimg_mul_u64(extent->run.frags, g->fsize, &bytes);
	if (!fits || !ufs_lblk_offset(g, extent->first, start) ||
	    *start >= ino->size)
		return (ufs_reject(error, FSIMG_ESTATE, "extent outside the size"));
	if (bytes > ino->size - *start)
		bytes = ino->size - *start;
	*length = bytes;
	return (FSIMG_OK);
}

/*
 * The extent of the current file holding offset, below its initialized
 * length, which replay set to its size: a mapped extent of volume bytes,
 * which delivery reads inside the content domain, or a zero extent for a
 * hole. A snapshot fails here with FSIMG_EUNSUPPORTED from ufs_map(),
 * which delivery reports naming the entry.
 */
fsimg_status_t
ufs_resolve(fsimg_reader_t *reader, uint64_t offset, fsimg_extent_t *out,
    fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	const ufs_geometry_t *g = &ufs->geometry;
	ufs_extent_t extent;
	ufs_foff_t start;
	ufs_voff_t image;
	uint64_t length;
	fsimg_status_t status;

	status = ufs_map(reader, &ufs->current, ufs_lblk_of(g, offset),
	    &extent, error);
	if (status != FSIMG_OK)
		return (status);
	status = extent_bytes(reader, &ufs->current, &extent, &start, &length,
	    error);
	if (status != FSIMG_OK)
		return (status);
	image = FSIMG_EXTENT_ZERO;
	if (!extent.hole) {
		/* ufs_run_check() proved the run inside the volume. */
		if (!ufs_frag_offset(g, extent.run.addr, &image))
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "block pointer"));
	}
	*out = (fsimg_extent_t){
		.logical_offset = start,
		.length = length,
		.image_offset = image
	};
	return (FSIMG_OK);
}

/*
 * length bytes of ino's content from logical offset into out, extent by
 * extent through the read funnel. The range lies inside the size: callers
 * derive it from the size, so a range past it is a driver defect,
 * FSIMG_ESTATE. A hole reads as zeros, except in a directory, which has
 * none: there it is FSIMG_ECORRUPT, as fsck_ffs refuses it.
 */
fsimg_status_t
ufs_content_read(fsimg_reader_t *reader, const ufs_inode_t *ino,
    ufs_foff_t offset, size_t length, void *out, fsimg_error_t *error)
{
	const ufs_geometry_t *g = &ufs_state(reader)->geometry;
	unsigned char *bytes = out;
	ufs_extent_t extent;
	ufs_foff_t start;
	ufs_voff_t image;
	uint64_t covered, skip;
	size_t take;
	fsimg_status_t status;

	if (offset > ino->size || length > ino->size - offset)
		return (ufs_reject(error, FSIMG_ESTATE,
		    "content range outside the size"));
	while (length != 0) {
		status = ufs_map(reader, ino, ufs_lblk_of(g, offset), &extent,
		    error);
		if (status != FSIMG_OK)
			return (status);
		status = extent_bytes(reader, ino, &extent, &start, &covered,
		    error);
		if (status != FSIMG_OK)
			return (status);
		skip = offset - start;
		if (skip >= covered)
			return (ufs_reject(error, FSIMG_ESTATE,
			    "extent does not hold its offset"));
		take = covered - skip < length ? (size_t)(covered - skip) :
		    length;

		if (extent.hole) {
			if (ino->kind == FSIMG_ENTRY_DIRECTORY)
				return (ufs_reject(error, FSIMG_ECORRUPT,
				    "hole in a directory"));
			bzero(bytes, take);
		} else {
			if (!ufs_frag_offset(g, extent.run.addr, &image))
				return (ufs_reject(error, FSIMG_ECORRUPT,
				    "block pointer"));
			if (!fsimg_add_u64(image, skip, &image))
				return (ufs_reject(error, FSIMG_ECORRUPT,
				    "block pointer"));
			status = ufs_read_at(reader, image, bytes, take,
			    "content block", error);
			if (status != FSIMG_OK)
				return (status);
		}
		bytes += take;
		offset += take;
		length -= take;
	}
	return (FSIMG_OK);
}
