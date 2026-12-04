/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * The one path from an inode number to a decoded inode. ufs_inode_load()
 * finds the inode, consults its group's initialized count on UFS2, reads
 * its block through the inode window and hands the bytes to
 * ufs_inode_check(), the pure decode and field rules that verification's
 * scan applies to the same bytes. Every caller therefore meets the same
 * checks, and an inode's pointer area leaves here in exactly one form.
 */

#include "config.h"

#include <stdbool.h>
#include <stdint.h>

#include "fsimg-endian.h"
#include "internal.h"
#include "ufs.h"

/* A directory's size is a multiple of its 512-byte blocks. */
#define	UFS_DIRBLKSIZ	512u

#define	UFS_NSEC_MAX	999999999

static bool		kind_of(uint16_t, fsimg_entry_kind_t *);
static fsimg_status_t	sizes_check(const ufs_geometry_t *, const ufs_inode_t *,
			    const char **);
static bool		stamp_valid(const ufs_stamp_t *);

/* The entry kind of a mode's type bits; false for any other type. */
static bool
kind_of(uint16_t mode, fsimg_entry_kind_t *out)
{
	switch (mode & UFS_IFMT) {
	case UFS_IFREG:
		*out = FSIMG_ENTRY_FILE;
		return (true);
	case UFS_IFDIR:
		*out = FSIMG_ENTRY_DIRECTORY;
		return (true);
	case UFS_IFLNK:
		*out = FSIMG_ENTRY_SYMLINK;
		return (true);
	case UFS_IFIFO:
		*out = FSIMG_ENTRY_FIFO;
		return (true);
	case UFS_IFCHR:
		*out = FSIMG_ENTRY_CHAR_DEVICE;
		return (true);
	case UFS_IFBLK:
		*out = FSIMG_ENTRY_BLOCK_DEVICE;
		return (true);
	case UFS_IFSOCK:
		*out = FSIMG_ENTRY_SOCKET;
		return (true);
	default:
		return (false);
	}
}

/* Whether fs_snapinum, the words before its first zero, lists number. */
bool
ufs_snapshot_listed(const ufs_features_t *f, ufs_ino_t number)
{
	for (size_t i = 0; i < UFS_SNAPSHOTS_MAX && f->snapinum[i] != 0; i++)
		if (f->snapinum[i] == number)
			return (true);
	return (false);
}

static bool
stamp_valid(const ufs_stamp_t *t)
{
	return (t->nsec >= 0 && t->nsec <= UFS_NSEC_MAX);
}

/*
 * The size rules of the inode's kind: below the file-size limit for
 * every kind, a nonzero multiple of 512 no greater than UFS_DIR_SIZE_MAX
 * for a directory, and zero for a FIFO, a device or a socket.
 */
static fsimg_status_t
sizes_check(const ufs_geometry_t *g, const ufs_inode_t *ino,
    const char **what)
{
	if (ino->size > g->max_file_size) {
		*what = "inode size";
		return (FSIMG_ECORRUPT);
	}
	switch (ino->kind) {
	case FSIMG_ENTRY_DIRECTORY:
		if (ino->size == 0 || ino->size % UFS_DIRBLKSIZ != 0 ||
		    ino->size > UFS_DIR_SIZE_MAX) {
			*what = "directory size";
			return (FSIMG_ECORRUPT);
		}
		break;
	case FSIMG_ENTRY_FIFO:
	case FSIMG_ENTRY_CHAR_DEVICE:
	case FSIMG_ENTRY_BLOCK_DEVICE:
	case FSIMG_ENTRY_SOCKET:
		if (ino->size != 0) {
			*what = "size of an inode without content";
			return (FSIMG_ECORRUPT);
		}
		break;
	default:
		break;
	}
	return (FSIMG_OK);
}

/*
 * Decode inode number from raw, the version's inode size of bytes, and
 * apply the inode rules, in order: a zero mode is an unallocated inode
 * and fails; the check hash holds when the volume keeps inode hashes; the
 * type is known; the nanoseconds lie in 0
 * to 999999999; the size obeys its kind's rule. The pointer area's form is
 * then chosen once: a snapshot's words for a regular file the superblock
 * lists or that carries the snapshot flag (on any other kind of inode
 * either is damage, FSIMG_ECORRUPT), an inline target for a link
 * below fs_maxsymlinklen, a device number for a device, nothing for a FIFO
 * or socket, and block addresses otherwise. A device number of all ones
 * in its stored width fails. Pure; *out is complete only on success.
 */
fsimg_status_t
ufs_inode_check(const ufs_geometry_t *g, const ufs_features_t *f,
    ufs_ino_t number, const unsigned char *raw, ufs_inode_t *out,
    const char **what)
{
	uint32_t crc;
	fsimg_status_t status;
	bool snapshot;

	ufs_inode_decode(g->version, raw, out);
	out->number = number;
	if (out->mode == 0) {
		*what = "unallocated inode";
		return (FSIMG_ECORRUPT);
	}
	if ((f->ckhash & UFS_CKHASH_INODE) != 0 &&
	    (!ufs_inode_hash(raw, &crc) ||
	    crc != fsimg_load_le32(raw + UFS2_INODE_CKHASH_OFFSET))) {
		*what = "inode check hash";
		return (FSIMG_ECORRUPT);
	}
	if (!kind_of(out->mode, &out->kind)) {
		*what = "inode type";
		return (FSIMG_ECORRUPT);
	}
	if (!stamp_valid(&out->accessed) || !stamp_valid(&out->modified) ||
	    !stamp_valid(&out->changed) ||
	    (out->has_created && !stamp_valid(&out->created))) {
		*what = "inode nanoseconds";
		return (FSIMG_ECORRUPT);
	}
	status = sizes_check(g, out, what);
	if (status != FSIMG_OK)
		return (status);

	snapshot = (out->flags & UFS_FLAG_SNAPSHOT) != 0 ||
	    ufs_snapshot_listed(f, number);
	if (snapshot && out->kind != FSIMG_ENTRY_FILE) {
		*what = "snapshot that is not a regular file";
		return (FSIMG_ECORRUPT);
	}
	switch (out->kind) {
	case FSIMG_ENTRY_FILE:
		out->form = snapshot ? UFS_FORM_SNAPSHOT : UFS_FORM_BLOCKS;
		break;
	case FSIMG_ENTRY_SYMLINK:
		out->form = out->size < g->maxsymlinklen ? UFS_FORM_INLINE :
		    UFS_FORM_BLOCKS;
		break;
	case FSIMG_ENTRY_CHAR_DEVICE:
	case FSIMG_ENTRY_BLOCK_DEVICE:
		out->form = UFS_FORM_DEVICE;
		break;
	case FSIMG_ENTRY_FIFO:
	case FSIMG_ENTRY_SOCKET:
		out->form = UFS_FORM_NONE;
		break;
	default:
		out->form = UFS_FORM_BLOCKS;
		break;
	}
	ufs_inode_area_decode(g->version, raw, out);
	if (out->form == UFS_FORM_DEVICE &&
	    out->area.device == (g->version == UFS_VERSION_2 ? UINT64_MAX :
	    UINT32_MAX)) {
		*what = "device number";
		return (FSIMG_ECORRUPT);
	}
	return (FSIMG_OK);
}

/*
 * Make group c's header the last one consulted: unless group_block holds
 * it, read it, check it against the derived offsets and its hash, and keep
 * its fields. The key is cleared first and set only once the check passes.
 */
fsimg_status_t
ufs_group_load(fsimg_reader_t *reader, uint32_t c, fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	const ufs_geometry_t *g = &ufs->geometry;
	ufs_window_t *w = &ufs->group_block;
	ufs_frag_t header = ufs_group_header(g, c);
	const char *what;
	fsimg_status_t status;

	if (w->keyed && w->key == header)
		return (FSIMG_OK);
	w->keyed = false;
	status = ufs_read(reader, header, w->bytes, g->cgsize,
	    "cylinder group", error);
	if (status != FSIMG_OK)
		return (status);
	status = ufs_group_check(g, c, w->bytes, g->cgsize, ufs->features.ckhash,
	    &ufs->group, &what);
	if (status != FSIMG_OK)
		return (ufs_reject(error, status, what));
	w->key = header;
	w->keyed = true;
	return (FSIMG_OK);
}

/*
 * Make the inode window hold the inode block at fragment block, unless it
 * does: the one place the window is filled, so its key always names the
 * bytes it holds. The key is cleared first and set once the read succeeds.
 */
fsimg_status_t
ufs_inode_block_load(fsimg_reader_t *reader, ufs_frag_t block,
    fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	ufs_window_t *w = &ufs->inode_block;
	fsimg_status_t status;

	if (w->keyed && w->key == block)
		return (FSIMG_OK);
	w->keyed = false;
	status = ufs_read(reader, block, w->bytes, ufs->geometry.bsize,
	    "inode block", error);
	if (status != FSIMG_OK)
		return (status);
	w->key = block;
	w->keyed = true;
	return (FSIMG_OK);
}

/*
 * Load inode number into out: the number in range; on UFS2 its index in
 * the group below the group's initialized count, before any inode byte is
 * read; its block in the inode window; then ufs_inode_check(). Every inode
 * the reader loads is named, by a directory entry or as the root, so a
 * link count of zero fails here too. One unit of work per inode.
 */
fsimg_status_t
ufs_inode_load(fsimg_reader_t *reader, ufs_ino_t number, ufs_inode_t *out,
    fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	const ufs_geometry_t *g = &ufs->geometry;
	ufs_window_t *w = &ufs->inode_block;
	ufs_voff_t offset;
	const char *what;
	fsimg_status_t status;

	status = fsimg_session_charge(&reader->session, 0, 0, 1, error);
	if (status != FSIMG_OK)
		return (status);
	status = ufs_inode_locate(g, number, &offset, &what);
	if (status != FSIMG_OK)
		return (ufs_reject(error, status, what));

	if (g->version == UFS_VERSION_2) {
		status = ufs_group_load(reader, ufs_inode_group(g, number),
		    error);
		if (status != FSIMG_OK)
			return (status);
		if (ufs_inode_index(g, number) >= ufs->group.initialized)
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "uninitialized inode"));
	}

	status = ufs_inode_block_load(reader, ufs_inode_block(g, number),
	    error);
	if (status != FSIMG_OK)
		return (status);

	status = ufs_inode_check(g, &ufs->features, number,
	    w->bytes + (size_t)ufs_inode_slot(g, number) * g->inode_size, out,
	    &what);
	if (status != FSIMG_OK)
		return (ufs_reject(error, status, what));
	if (out->nlink == 0)
		return (ufs_reject(error, FSIMG_ECORRUPT, "inode link count"));
	return (FSIMG_OK);
}
