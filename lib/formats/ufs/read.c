/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * The UFS reader's open, close and volume information, and the read
 * funnel every structure read goes through. Open runs the driver design's
 * fixed order, each step failing before the next reads: the superblock
 * candidate, its parse with the named refusals, the volume state and the
 * check hash, the geometry with the group header offsets bounded once,
 * the reader's windows, and the root inode. Every volume-wide refusal is
 * therefore decided before any inode is read.
 */

#include "config.h"

#include <stdio.h>
#include <strings.h>

#include "format.h"
#include "internal.h"
#include "ufs.h"

static fsimg_status_t	buffers_alloc(fsimg_reader_t *, fsimg_error_t *);
static fsimg_status_t	geometry_set(fsimg_reader_t *, fsimg_error_t *);
static fsimg_status_t	identity_record(fsimg_reader_t *,
			    const ufs_features_t *, fsimg_error_t *);
static fsimg_status_t	location_select(fsimg_reader_t *,
			    const fsimg_format_variant_t *, bool, uint64_t *,
			    bool *, fsimg_error_t *);
static fsimg_status_t	super_load(fsimg_reader_t *,
			    const fsimg_format_variant_t *, fsimg_error_t *);
static fsimg_status_t	ufs_open(fsimg_reader_t *,
			    const fsimg_format_variant_t *, fsimg_error_t *);
static void		ufs_close(fsimg_reader_t *);
static fsimg_status_t	window_alloc(fsimg_reader_t *, ufs_window_t *,
			    size_t, fsimg_error_t *);

/*
 * The reader. Open, close and volume information are here, the directory
 * operations in directory.c, resolve in content.c and full verification
 * in verify.c.
 */
const fsimg_reader_ops_t fsimg_ufs_reader_ops = {
	.open = ufs_open,
	.close = ufs_close,
	.prepare = ufs_prepare,
	.replay = ufs_replay,
	.keys = ufs_keys,
	.key = ufs_key,
	.ambiguous = "duplicate UFS directory name or directory record",
	.name_profile = FSIMG_NAME_PROFILE_PORTABLE,
	.resolve = ufs_resolve,
	.verify = ufs_verify
};

fsimg_ufs_reader_t *
ufs_state(const fsimg_reader_t *reader)
{
	return (reader->driver);
}

/*
 * Report a rejection with the static phrase naming the field, feature or
 * failed comparison, as "invalid UFS inode type" or "unsupported UFS
 * big-endian volume", and return status.
 */
fsimg_status_t
ufs_reject(fsimg_error_t *error, fsimg_status_t status, const char *what)
{
	char message[sizeof(((fsimg_error_t *)NULL)->message)];
	const char *verdict;

	switch (status) {
	case FSIMG_ECORRUPT:
		verdict = "invalid ";
		break;
	case FSIMG_EUNSUPPORTED:
		verdict = "unsupported ";
		break;
	default:
		verdict = "";
		break;
	}
	snprintf(message, sizeof(message), "%sUFS %s", verdict, what);
	return (fsimg_error_set(error, status, 0, FSIMG_OP_READER, message));
}

/*
 * The read funnel: length bytes of the structure what names, starting at
 * fragment frag, into out. The range must lie in the volume's declared
 * [0, fs_size * fsize), the address domain, and every byte must arrive:
 * a structure past the end of a truncated input is FSIMG_ECORRUPT.
 */
fsimg_status_t
ufs_read(fsimg_reader_t *reader, ufs_frag_t frag, void *out, size_t length,
    const char *what, fsimg_error_t *error)
{
	const ufs_geometry_t *g = &ufs_state(reader)->geometry;
	ufs_voff_t offset;

	char phrase[64];

	if (!ufs_frag_offset(g, frag, &offset)) {
		snprintf(phrase, sizeof(phrase), "%s outside the volume", what);
		return (ufs_reject(error, FSIMG_ECORRUPT, phrase));
	}
	return (ufs_read_at(reader, offset, out, length, what, error));
}

/*
 * ufs_read() from volume byte offset, for a structure that starts inside
 * a fragment, such as a 512-byte window of an attribute area.
 */
fsimg_status_t
ufs_read_at(fsimg_reader_t *reader, ufs_voff_t offset, void *out,
    size_t length, const char *what, fsimg_error_t *error)
{
	const ufs_geometry_t *g = &ufs_state(reader)->geometry;
	char phrase[64];
	size_t transferred;
	fsimg_status_t status;

	if (!fsimg_range_fits(offset, length, g->volume_bytes)) {
		snprintf(phrase, sizeof(phrase), "%s outside the volume", what);
		return (ufs_reject(error, FSIMG_ECORRUPT, phrase));
	}
	status = fsimg_reader_bytes(reader, offset, out, length, &transferred,
	    error);
	if (status != FSIMG_OK)
		return (status);
	if (transferred != length) {
		snprintf(phrase, sizeof(phrase), "%s past the end of the input",
		    what);
		return (ufs_reject(error, FSIMG_ECORRUPT, phrase));
	}
	return (FSIMG_OK);
}

/*
 * Open in the design's order. A refused feature, state or geometry fails
 * before any inode is read, so no partial view of a refused volume exists.
 */
static fsimg_status_t
ufs_open(fsimg_reader_t *reader, const fsimg_format_variant_t *forced,
    fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs;
	ufs_inode_t root;
	fsimg_error_t detail;
	fsimg_status_t status;

	ufs = fsimg_alloc(reader->ctx, sizeof(*ufs), &detail);
	if (ufs == NULL) {
		if (error != NULL)
			*error = detail;
		return (detail.status);
	}
	bzero(ufs, sizeof(*ufs));
	reader->driver = ufs;

	status = super_load(reader, forced, error);
	if (status != FSIMG_OK)
		return (status);
	status = geometry_set(reader, error);
	if (status != FSIMG_OK)
		return (status);
	status = buffers_alloc(reader, error);
	if (status != FSIMG_OK)
		return (status);

	status = ufs_inode_load(reader, UFS_ROOT_INODE, &root, error);
	if (status != FSIMG_OK)
		return (status);
	if (root.kind != FSIMG_ENTRY_DIRECTORY)
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "root inode is not a directory"));

	ufs_super_report(ufs->sb, &ufs->features, ufs->snapshots,
	    &reader->info);
	return (FSIMG_OK);
}

static void
ufs_close(fsimg_reader_t *reader)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);

	if (ufs == NULL)
		return;
	for (size_t i = 0; i < UFS_INDIRECT_LEVELS; i++)
		fsimg_dealloc(ufs->indirect[i].bytes);
	fsimg_dealloc(ufs->directory_block);
	fsimg_dealloc(ufs->inode_block.bytes);
	fsimg_dealloc(ufs->group_block.bytes);
	fsimg_dealloc(ufs->sb);
	fsimg_dealloc(ufs);
	reader->driver = NULL;
}

/*
 * Step 1, the superblock's location, from the probe prefix cut to the
 * input. Without an assumed identity it is the standing candidate the
 * probe found: a refused candidate fails by its name, and a forced variant
 * of the other version contradicts the volume (FSIMG_EFORMAT). Under an
 * assumed identity (assumed, with forced naming the version) the forced
 * version's homes alone are examined, and a refused magic standing at the
 * chosen one still fails by name. *apple is whether the prefix holds Apple
 * UFS's label.
 */
static fsimg_status_t
location_select(fsimg_reader_t *reader, const fsimg_format_variant_t *forced,
    bool assumed, uint64_t *location, bool *apple, fsimg_error_t *error)
{
	unsigned char *prefix;
	size_t length, transferred;
	ufs_candidate_t c = { 0 };
	fsimg_error_t detail;
	fsimg_status_t status;

	length = UFS_PROBE_BYTES;
	if (reader->slice_bytes < length)
		length = (size_t)reader->slice_bytes;
	prefix = fsimg_alloc(reader->ctx, length == 0 ? 1 : length, &detail);
	if (prefix == NULL) {
		if (error != NULL)
			*error = detail;
		return (detail.status);
	}
	status = fsimg_reader_bytes(reader, 0, prefix, length, &transferred,
	    error);
	if (status == FSIMG_OK && transferred != length)
		status = ufs_reject(error, FSIMG_ECORRUPT,
		    "superblock area past the end of the input");
	if (status != FSIMG_OK) {
		fsimg_dealloc(prefix);
		return (status);
	}

	if (assumed) {
		*location = ufs_super_assumed_location(prefix, length,
		    (ufs_version_t)forced->id);
		if (ufs_super_candidate_at(prefix, length, *location, &c) &&
		    c.status != FSIMG_OK)
			status = ufs_reject(error, c.status, c.refusal);
	} else {
		status = fsimg_reader_identity(reader,
		    ufs_super_candidate(prefix, length, &c),
		    "no UFS superblock", "UFS superblock", error);
		if (status == FSIMG_OK && c.status != FSIMG_OK)
			status = ufs_reject(error, c.status, c.refusal);
		if (status == FSIMG_OK && forced != NULL &&
		    forced->id != c.version)
			status = fsimg_error_set(error, FSIMG_EFORMAT, 0,
			    FSIMG_OP_READER,
			    "UFS version differs from the forced format");
		*location = c.location;
	}
	*apple = ufs_super_apple_label(prefix, length);
	fsimg_dealloc(prefix);
	return (status);
}

/*
 * Under an assumed identity, the two identity checks ufs_super_parse()
 * judged at the selected location, each recorded when it failed for
 * verification to refuse.
 */
static fsimg_status_t
identity_record(fsimg_reader_t *reader, const ufs_features_t *f,
    fsimg_error_t *error)
{
	fsimg_status_t status;

	status = fsimg_reader_identity(reader, !f->assumed_magic_failed,
	    "UFS superblock magic", "UFS superblock magic", error);
	if (status != FSIMG_OK)
		return (status);
	return (fsimg_reader_identity(reader, !f->assumed_claim_failed,
	    "UFS superblock location", "UFS superblock location", error));
}

/*
 * Steps 1 to 4: select the superblock, read its area, at most
 * UFS_SUPER_AREA_BYTES cut to the input, and parse it, which applies the
 * named refusals, the imported validation, the check hash over the bytes
 * as read and the volume-state refusal. The area is released here; the
 * validated superblock stays with the reader.
 */
static fsimg_status_t
super_load(fsimg_reader_t *reader, const fsimg_format_variant_t *forced,
    fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	ufs_super_request_t request = { 0 };
	unsigned char *area;
	size_t length, transferred;
	uint64_t location = 0;
	const char *what;
	fsimg_error_t detail;
	fsimg_status_t status;
	bool apple = false, assumed;

	assumed = (reader->options.flags & FSIMG_READ_ASSUME_IDENTITY) != 0 &&
	    forced != NULL;
	status = location_select(reader, forced, assumed, &location, &apple,
	    error);
	if (status != FSIMG_OK)
		return (status);

	length = 0;
	if (reader->slice_bytes > location) {
		length = UFS_SUPER_AREA_BYTES;
		if (reader->slice_bytes - location < length)
			length = (size_t)(reader->slice_bytes - location);
	}
	ufs->sb = fsimg_alloc(reader->ctx, ufs_super_struct_bytes, &detail);
	area = ufs->sb == NULL ? NULL :
	    fsimg_alloc(reader->ctx, UFS_SUPER_AREA_BYTES, &detail);
	if (area == NULL) {
		if (error != NULL)
			*error = detail;
		return (detail.status);
	}
	status = FSIMG_OK;
	transferred = 0;
	if (length != 0)
		status = fsimg_reader_bytes(reader, location, area, length,
		    &transferred, error);
	if (status == FSIMG_OK) {
		request = (ufs_super_request_t){
			.bytes = area,
			.length = transferred,
			.location = location,
			.mode = assumed ? UFS_SUPER_ASSUMED : UFS_SUPER_PRIMARY,
			.assumed = forced != NULL ? (ufs_version_t)forced->id :
			    UFS_VERSION_2,
			.apple_label = apple
		};
		status = ufs_super_parse(&request, ufs->sb, &ufs->features,
		    &what);
		if (status != FSIMG_OK)
			status = ufs_reject(error, status, what);
	}
	fsimg_dealloc(area);
	if (status == FSIMG_OK && assumed)
		status = identity_record(reader, &ufs->features, error);
	return (status);
}

/*
 * Step 5: the geometry, with the group header offsets derived and bounded
 * and each group's data area inside it; the snapshot list, whose entries
 * before the first zero must be inode numbers; the declared length, from
 * which the reader core derives the bytes a truncated input lacks; and the
 * content domain, whole fragments of that length.
 */
static fsimg_status_t
geometry_set(fsimg_reader_t *reader, fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	ufs_geometry_t *g = &ufs->geometry;
	const char *what;
	fsimg_status_t status;

	status = ufs_geometry_init(g, ufs->sb, &what);
	if (status != FSIMG_OK)
		return (ufs_reject(error, status, what));

	for (ufs->snapshots = 0; ufs->snapshots < UFS_SNAPSHOTS_MAX &&
	    ufs->features.snapinum[ufs->snapshots] != 0; ufs->snapshots++) {
		uint32_t number = ufs->features.snapinum[ufs->snapshots];

		if (number < UFS_ROOT_INODE || number >= g->inodes)
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "snapshot list entry"));
	}

	reader->info.volume_bytes = g->volume_bytes;
	reader->info.allocation_units = g->fs_size;
	reader->info.allocation_unit_bytes = g->fsize;
	reader->info.sector_bytes = 512;
	reader->content_domain = (fsimg_extent_domain_t){
		.offset = 0,
		.length = g->volume_bytes,
		.unit_bytes = g->fsize
	};
	return (FSIMG_OK);
}

/* One block-sized buffer charged to the context, into *out. */
static fsimg_status_t
block_alloc(fsimg_reader_t *reader, unsigned char **out, size_t bytes,
    fsimg_error_t *error)
{
	fsimg_error_t detail;

	*out = fsimg_alloc(reader->ctx, bytes, &detail);
	if (*out == NULL) {
		if (error != NULL)
			*error = detail;
		return (detail.status);
	}
	return (FSIMG_OK);
}

static fsimg_status_t
window_alloc(fsimg_reader_t *reader, ufs_window_t *w, size_t bytes,
    fsimg_error_t *error)
{
	w->keyed = false;
	return (block_alloc(reader, &w->bytes, bytes, error));
}

/*
 * Step 6: the windows, each one block charged to the context: the group
 * block, the inode block, one indirect block per level and the directory
 * block.
 */
static fsimg_status_t
buffers_alloc(fsimg_reader_t *reader, fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	size_t bsize = ufs->geometry.bsize;
	fsimg_status_t status;

	status = window_alloc(reader, &ufs->group_block, bsize, error);
	if (status == FSIMG_OK)
		status = window_alloc(reader, &ufs->inode_block, bsize, error);
	for (size_t i = 0; status == FSIMG_OK && i < UFS_INDIRECT_LEVELS; i++)
		status = window_alloc(reader, &ufs->indirect[i], bsize, error);
	if (status == FSIMG_OK)
		status = block_alloc(reader, &ufs->directory_block, bsize,
		    error);
	return (status);
}
