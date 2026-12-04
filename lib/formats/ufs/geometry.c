/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * The geometry of a validated volume and every address computation the
 * driver makes. Pure: no I/O and no allocation.
 *
 * The five quantities the driver keeps apart meet only here: a fragment
 * address becomes a volume byte offset through one checked multiplication
 * by the fragment size, an inode number becomes a byte offset only through
 * the inode address rule, and a logical byte offset becomes a logical block
 * number only through the block shift. The group addresses are the
 * imported macros of fs.h, so they agree with FreeBSD by construction.
 */

#include "config.h"

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

#include "freebsd/fs.h"
#include "internal.h"
#include "ufs.h"

_Static_assert(UFS_DIRECT_POINTERS == UFS_NDADDR &&
    UFS_INDIRECT_LEVELS == UFS_NIADDR &&
    UFS_INODE_POINTERS == UFS_NDADDR + UFS_NIADDR,
    "ufs.h's pointer counts are fs.h's");

static bool	data_starts_inside(const ufs_geometry_t *);
static uint64_t	file_size_limit(const struct fs *);

/*
 * The largest size an inode may record, as fsck_ffs's chkfilesize()
 * applies it: the validated fs_maxfilesize, which the validation has held
 * to the pointer tree's capacity; on UFS1 also 0x40000000 blocks less one
 * byte; and never a size with bit 63 set. A directory is further held to
 * UFS_DIR_SIZE_MAX by its decoder.
 */
static uint64_t
file_size_limit(const struct fs *sb)
{
	uint64_t limit = sb->fs_maxfilesize;
	uint64_t ufs1;

	if (sb->fs_magic == FS_UFS1_MAGIC) {
		ufs1 = (uint64_t)0x40000000 * (uint64_t)sb->fs_bsize - 1;
		if (limit > ufs1)
			limit = ufs1;
	}
	if (limit > (uint64_t)INT64_MAX)
		limit = (uint64_t)INT64_MAX;
	return (limit);
}

/*
 * Whether every group's first data fragment, the UFS1 stagger included,
 * lies within the group: at most fs_fpg fragments from its start, and in
 * the last group at most fs_size. Then every inode table lies inside the
 * volume and the fragment counts the run check derives from cgdmin() are
 * never negative. The stagger of group c is fs_old_cgoffset times
 * (c & ~fs_old_cgmask), at most the smaller of c and ~fs_old_cgmask, so
 * the full groups are bounded together by the largest group index below
 * the last; that bound is exact for the masks of low bits that producers
 * write. The validation has held fs_old_cgoffset * ~fs_old_cgmask to
 * fs_fpg, so nothing here overflows.
 */
static bool
data_starts_inside(const ufs_geometry_t *g)
{
	const struct fs *sb = g->sb;
	uint32_t last = g->ncg - 1;
	uint64_t stagger = 0, index;

	if (last > 0) {
		if (g->version == UFS_VERSION_1 && sb->fs_old_cgoffset > 0) {
			index = (uint64_t)(uint32_t)~sb->fs_old_cgmask;
			if (index > last - 1)
				index = last - 1;
			stagger = (uint64_t)sb->fs_old_cgoffset * index;
		}
		if ((uint64_t)sb->fs_dblkno + stagger > g->fpg)
			return (false);
	}
	return (ufs_group_data(g, last) - ufs_group_base(g, last) <=
	    ufs_group_frags(g, last));
}

/*
 * Derive the geometry of sb, which must have passed ufs_super_parse(). The
 * group header offsets are derived and bounded here, once; a volume whose
 * maps do not fit a group header, whose data area starts past a group's
 * end, or whose declared length does not fit 64 bits, is FSIMG_ECORRUPT.
 * g is written only on success.
 */
fsimg_status_t
ufs_geometry_init(ufs_geometry_t *g, const struct fs *sb, const char **what)
{
	ufs_geometry_t out = { 0 };
	fsimg_status_t status;

	status = ufs_group_layout(sb, &out.cg, what);
	if (status != FSIMG_OK)
		return (status);

	out.sb = sb;
	out.version = sb->fs_magic == FS_UFS2_MAGIC ? UFS_VERSION_2 :
	    UFS_VERSION_1;
	out.fs_size = (uint64_t)sb->fs_size;
	out.bsize = (uint32_t)sb->fs_bsize;
	out.fsize = (uint32_t)sb->fs_fsize;
	out.frag = (uint32_t)sb->fs_frag;
	out.bshift = (uint32_t)sb->fs_bshift;
	out.fshift = (uint32_t)sb->fs_fshift;
	out.ncg = sb->fs_ncg;
	out.fpg = (uint32_t)sb->fs_fpg;
	out.ipg = sb->fs_ipg;
	out.inopb = sb->fs_inopb;
	out.nindir = (uint32_t)sb->fs_nindir;
	out.cgsize = (uint32_t)sb->fs_cgsize;
	out.maxsymlinklen = (uint32_t)sb->fs_maxsymlinklen;
	out.inode_size = out.version == UFS_VERSION_2 ? UFS2_DINODE_BYTES :
	    UFS1_DINODE_BYTES;
	out.inodes = (uint64_t)out.ipg * out.ncg;
	out.max_file_size = file_size_limit(sb);
	if (!fsimg_mul_u64(out.fs_size, out.fsize, &out.volume_bytes)) {
		*what = "fs_size * fs_fsize";
		return (FSIMG_ECORRUPT);
	}
	if (!data_starts_inside(&out)) {
		*what = "group data area past the group's end";
		return (FSIMG_ECORRUPT);
	}
	*g = out;
	return (FSIMG_OK);
}

/*
 * The fragment addresses of group c, which must be below ncg: where the
 * group begins, its superblock copy, its header block, its first inode
 * block and its first data fragment. On UFS1 the last four are counted
 * from a start the old geometry may stagger, which the validation has
 * bounded by fs_fpg.
 */
ufs_frag_t
ufs_group_base(const ufs_geometry_t *g, uint32_t c)
{
	return ((ufs_frag_t)cgbase(g->sb, (int64_t)c));
}

ufs_frag_t
ufs_group_sblock(const ufs_geometry_t *g, uint32_t c)
{
	return ((ufs_frag_t)cgsblock(g->sb, (int64_t)c));
}

ufs_frag_t
ufs_group_header(const ufs_geometry_t *g, uint32_t c)
{
	return ((ufs_frag_t)cgtod(g->sb, (int64_t)c));
}

ufs_frag_t
ufs_group_inodes(const ufs_geometry_t *g, uint32_t c)
{
	return ((ufs_frag_t)cgimin(g->sb, (int64_t)c));
}

ufs_frag_t
ufs_group_data(const ufs_geometry_t *g, uint32_t c)
{
	return ((ufs_frag_t)cgdmin(g->sb, (int64_t)c));
}

/*
 * The fragments group c spans: fs_fpg, or what remains of the volume in
 * the last group. The validation's (ncg - 1) * fpg < fs_size makes it at
 * least one for every c below ncg.
 */
uint32_t
ufs_group_frags(const ufs_geometry_t *g, uint32_t c)
{
	uint64_t remaining = g->fs_size - ufs_group_base(g, c);

	return (remaining < g->fpg ? (uint32_t)remaining : g->fpg);
}

/*
 * The summary area: its first fragment and its length in fragments, which
 * the validation has placed in one group's data area inside the volume.
 */
void
ufs_summary_range(const ufs_geometry_t *g, ufs_frag_t *first,
    uint64_t *frags)
{
	*first = (ufs_frag_t)g->sb->fs_csaddr;
	*frags = howmany((uint64_t)g->sb->fs_cssize, g->fsize);
}

/* The volume byte offset of fragment frag; false when it exceeds 64 bits. */
bool
ufs_frag_offset(const ufs_geometry_t *g, ufs_frag_t frag, ufs_voff_t *out)
{
	return (fsimg_mul_u64(frag, g->fsize, out));
}

/*
 * The volume byte offset of inode ino: in group ino / ipg, at index
 * ino % ipg of the group's table, which begins at the group's first inode
 * block and holds inopb inodes per block. An inode number below 2 or at
 * least ncg * ipg names no inode and is FSIMG_ECORRUPT. The table of the
 * last group may extend past fs_size, which the read funnel reports.
 */
fsimg_status_t
ufs_inode_locate(const ufs_geometry_t *g, ufs_ino_t ino, ufs_voff_t *out,
    const char **what)
{
	uint64_t block, within;

	if (ino < 2 || ino >= g->inodes) {
		*what = "inode number";
		return (FSIMG_ECORRUPT);
	}
	within = ino_to_fsbo(g->sb, ino) * g->inode_size;
	if (!ufs_frag_offset(g, (ufs_frag_t)ino_to_fsba(g->sb, ino), &block) ||
	    !fsimg_add_u64(block, within, out)) {
		*what = "inode address";
		return (FSIMG_ECORRUPT);
	}
	return (FSIMG_OK);
}

/* The group of inode ino, which must be below ncg * ipg. */
uint32_t
ufs_inode_group(const ufs_geometry_t *g, ufs_ino_t ino)
{
	return ((uint32_t)ino_to_cg(g->sb, ino));
}

/* The index of inode ino in its group's table. */
uint32_t
ufs_inode_index(const ufs_geometry_t *g, ufs_ino_t ino)
{
	return ((uint32_t)(ino % g->ipg));
}

/*
 * The fragment address of the inode-table block holding inode ino, which
 * ufs_inode_locate() has accepted, and the inode's slot in that block.
 */
ufs_frag_t
ufs_inode_block(const ufs_geometry_t *g, ufs_ino_t ino)
{
	return ((ufs_frag_t)ino_to_fsba(g->sb, ino));
}

uint32_t
ufs_inode_slot(const ufs_geometry_t *g, ufs_ino_t ino)
{
	return ((uint32_t)ino_to_fsbo(g->sb, ino));
}

/*
 * Prove that a stored block pointer and the fragments it must hold form a
 * run fsck_ffs accepts as an address: positive, inside the volume, at most
 * a block without crossing a block boundary, and in one group either
 * before its superblock copy or in its data area. A zero pointer is a hole
 * and the caller's to handle; here it is FSIMG_ECORRUPT like any run
 * outside those bounds.
 */
fsimg_status_t
ufs_run_check(const ufs_geometry_t *g, int64_t addr, uint32_t frags,
    ufs_run_t *out, const char **what)
{
	if (frags > (uint32_t)INT_MAX ||
	    fsimg_ufs_chkrange(g->sb, addr, (int)frags) != 0) {
		*what = "fragment run";
		return (FSIMG_ECORRUPT);
	}
	out->addr = (ufs_frag_t)addr;
	out->frags = frags;
	return (FSIMG_OK);
}

/* The logical block holding logical byte offset off. */
ufs_lblk_t
ufs_lblk_of(const ufs_geometry_t *g, ufs_foff_t off)
{
	return (off >> g->bshift);
}

/* The logical byte offset of block lblk; false when it exceeds 64 bits. */
bool
ufs_lblk_offset(const ufs_geometry_t *g, ufs_lblk_t lblk, ufs_foff_t *out)
{
	if (lblk > (UINT64_MAX >> g->bshift))
		return (false);
	*out = lblk << g->bshift;
	return (true);
}

/*
 * The tail rule, FreeBSD's sblksize(): the fragments logical block lbn of
 * an inode of size bytes occupies. A block is whole except the last block
 * of a file whose size needs fewer than UFS_NDADDR blocks, which holds the
 * fragments its bytes need. The result is 0 only for block 0 of an empty
 * inode. size is at most the file-size limit, so below 2^63, which keeps
 * the imported macro in signed arithmetic.
 */
uint32_t
ufs_block_frags(const ufs_geometry_t *g, uint64_t size, ufs_lblk_t lbn)
{
	int64_t bytes;

	if (lbn >= UFS_NDADDR || size > (uint64_t)INT64_MAX)
		return (g->frag);
	bytes = sblksize(g->sb, (int64_t)size, (int64_t)lbn);
	return ((uint32_t)(bytes >> g->fshift));
}

/*
 * The data sequence the writer allocates from (specs/design-ufs.md,
 * Layout): the volume's whole data blocks in address order, the ranges the
 * format owns left out. Group 0 contributes the blocks from the first block
 * boundary after the summary area; every later group the blocks before its
 * superblock copy, then its data area; the last group ends at the volume's
 * last whole block. A position counts fragments from the sequence's start,
 * and every piece begins on a block boundary, so a block of the sequence
 * is a block of the volume. These are used on a geometry the writer
 * derived, whose groups each hold their metadata and whose summary area
 * lies in group 0; on any other geometry a piece that would be negative is
 * empty.
 */
static void
sequence_piece(const ufs_geometry_t *g, uint32_t c, ufs_frag_t *lead_at,
    uint64_t *lead, ufs_frag_t *data_at, uint64_t *data)
{
	ufs_frag_t base = ufs_group_base(g, c);
	ufs_frag_t end = base + ufs_group_frags(g, c) / g->frag * g->frag;
	ufs_frag_t first, cs;
	uint64_t cs_frags;

	*lead_at = base;
	*lead = 0;
	if (c == 0) {
		ufs_summary_range(g, &cs, &cs_frags);
		first = howmany(cs + cs_frags, g->frag) * g->frag;
	} else {
		*lead = ufs_group_sblock(g, c) - base;
		if (base + *lead > end)
			*lead = end - base;
		first = ufs_group_data(g, c);
	}
	*data_at = first;
	*data = end > first ? end - first : 0;
}

/* The fragments group c contributes to the data sequence. */
static uint64_t
sequence_group_frags(const ufs_geometry_t *g, uint32_t c)
{
	ufs_frag_t lead_at, data_at;
	uint64_t lead, data;

	sequence_piece(g, c, &lead_at, &lead, &data_at, &data);
	return (lead + data);
}

/*
 * The sequence's length in fragments: group 0, the full groups between,
 * which contribute alike, and the last group.
 */
uint64_t
ufs_sequence_length(const ufs_geometry_t *g)
{
	uint64_t length = sequence_group_frags(g, 0);

	if (g->ncg > 1)
		length += (uint64_t)(g->ncg - 2) * sequence_group_frags(g, 1) +
		    sequence_group_frags(g, g->ncg - 1);
	return (length);
}

/*
 * Turn sequence position pos into the fragment address *frag and the
 * number of fragments from it that are contiguous on the volume,
 * *contiguous, at least one. False when pos is at or past the sequence's
 * end. Groups 1 to ncg - 2 contribute equally, so the group is found by one
 * division.
 */
bool
ufs_sequence_address(const ufs_geometry_t *g, uint64_t pos, ufs_frag_t *frag,
    uint64_t *contiguous)
{
	ufs_frag_t lead_at, data_at;
	uint64_t lead, data, full, r;
	uint32_t c;

	sequence_piece(g, 0, &lead_at, &lead, &data_at, &data);
	if (pos < data) {
		*frag = data_at + pos;
		*contiguous = data - pos;
		return (true);
	}
	if (g->ncg < 2)
		return (false);
	pos -= data;
	full = sequence_group_frags(g, 1);
	c = g->ncg - 1;
	if (full != 0 && pos / full < (uint64_t)(g->ncg - 2)) {
		c = (uint32_t)(1 + pos / full);
		r = pos % full;
	} else
		r = pos - (uint64_t)(g->ncg - 2) * full;
	sequence_piece(g, c, &lead_at, &lead, &data_at, &data);
	if (r < lead) {
		*frag = lead_at + r;
		*contiguous = lead - r;
		return (true);
	}
	r -= lead;
	if (r >= data)
		return (false);
	*frag = data_at + r;
	*contiguous = data - r;
	return (true);
}
