/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * A UFS2 inode's extended-attribute area: up to two blocks named by the
 * pointers at inode offset 96 and holding ext_size bytes of records, ACLs
 * and MAC labels among them. The reader delivers no attribute. It proves
 * the area's frame, so an entry with an area carries FSIMG_META_EXTRA_DATA
 * and an inode with a damaged frame fails, and verification walks the
 * records. UFS1 keeps attributes in ordinary files under ".attribute",
 * delivered as the files they are, so a UFS1 inode has no area.
 *
 * A record is a 4-byte length, a namespace byte, a padding count and a
 * name length, then the name, padded to 8 bytes, the content and the
 * counted padding bytes. Its content is the length less the rounded
 * header and name less the padding count.
 */

#include "config.h"

#include <strings.h>

#include "fsimg-endian.h"
#include "internal.h"
#include "ufs.h"

/* The record header: the name starts at byte 7, its contents 8-aligned. */
#define	XATTR_NAME_OFFSET	7u
#define	XATTR_ALIGN		8u
#define	XATTR_PADDING_MAX	7u
#define	XATTR_WINDOW_BYTES	512u

static fsimg_status_t	window_load(fsimg_reader_t *, const ufs_xattr_area_t *,
			    uint32_t, unsigned char *, fsimg_error_t *);

/*
 * The area's frame: a size of at most two blocks, a valid fragment run
 * for each block the size needs, the last fragment-rounded as a file's
 * tail is, and zero in a pointer the size does not need. Pure; *area
 * holds the proved runs, none for an inode without an area.
 */
fsimg_status_t
ufs_xattr_frame(const ufs_geometry_t *g, const ufs_inode_t *ino,
    ufs_xattr_area_t *area, const char **what)
{
	uint32_t need;

	bzero(area, sizeof(*area));
	if (ino->ext_size > 2 * (uint64_t)g->bsize) {
		*what = "attribute area size";
		return (FSIMG_ECORRUPT);
	}
	need = (uint32_t)(((uint64_t)ino->ext_size + g->bsize - 1) / g->bsize);
	for (uint32_t i = 0; i < 2; i++) {
		if (i >= need) {
			if (ino->ext_addr[i] != 0) {
				*what = "attribute area pointer past its size";
				return (FSIMG_ECORRUPT);
			}
			continue;
		}
		if (ufs_run_check(g, ino->ext_addr[i],
		    ufs_block_frags(g, ino->ext_size, i), &area->run[i],
		    what) != FSIMG_OK) {
			*what = "attribute area pointer";
			return (FSIMG_ECORRUPT);
		}
	}
	area->count = need;
	area->bytes = ino->ext_size;
	return (FSIMG_OK);
}

/*
 * The 512-byte window of the area starting at byte start, a multiple of
 * 512, cut to the area's size. A block is a multiple of 512 bytes, so a
 * window lies in one block and its bytes are consecutive in the volume.
 */
static fsimg_status_t
window_load(fsimg_reader_t *reader, const ufs_xattr_area_t *area,
    uint32_t start, unsigned char *window, fsimg_error_t *error)
{
	const ufs_geometry_t *g = &ufs_state(reader)->geometry;
	uint32_t block = start / g->bsize;
	uint32_t length = area->bytes - start;
	ufs_voff_t offset;
	fsimg_status_t status;

	status = fsimg_session_charge(&reader->session, 0, 0, 1, error);
	if (status != FSIMG_OK)
		return (status);
	if (length > XATTR_WINDOW_BYTES)
		length = XATTR_WINDOW_BYTES;
	if (block >= area->count ||
	    !ufs_frag_offset(g, area->run[block].addr, &offset))
		return (ufs_reject(error, FSIMG_ESTATE,
		    "attribute window outside the area"));
	return (ufs_read_at(reader, offset + start % g->bsize, window, length,
	    "attribute area", error));
}

/*
 * Verification's record walk. Each record's length is a multiple of 8,
 * covers the header and the name rounded up to 8 bytes, and ends inside
 * the area; its padding count is at most 7 and at most the bytes the
 * length leaves after the rounded header and name, so the content's
 * length cannot go negative. Records start 8-aligned, so a header's seven
 * bytes never cross a window, and each step advances by at least 8 bytes,
 * so the walk ends within the area, at most two blocks; each window read is
 * a unit of work, which also observes cancellation.
 */
fsimg_status_t
ufs_xattr_walk(fsimg_reader_t *reader, const ufs_xattr_area_t *area,
    fsimg_error_t *error)
{
	unsigned char window[XATTR_WINDOW_BYTES];
	const unsigned char *header;
	uint32_t offset, loaded, length, rounded, padding;
	fsimg_status_t status;
	bool has_window = false;

	loaded = 0;
	for (offset = 0; offset < area->bytes; offset += length) {
		if (area->bytes - offset < XATTR_NAME_OFFSET)
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "attribute record past the area's end"));
		if (!has_window || offset - loaded >= XATTR_WINDOW_BYTES) {
			loaded = offset - offset % XATTR_WINDOW_BYTES;
			status = window_load(reader, area, loaded, window,
			    error);
			if (status != FSIMG_OK)
				return (status);
			has_window = true;
		}
		header = window + (offset - loaded);
		length = fsimg_load_le32(header);
		padding = header[5];
		rounded = (XATTR_NAME_OFFSET + header[6] + XATTR_ALIGN - 1) &
		    ~(XATTR_ALIGN - 1);
		if (length % XATTR_ALIGN != 0 || length < rounded ||
		    length > area->bytes - offset)
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "attribute record length"));
		if (padding > XATTR_PADDING_MAX || padding > length - rounded)
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "attribute record padding"));
	}
	return (FSIMG_OK);
}
