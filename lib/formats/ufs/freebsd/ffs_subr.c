/*-
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 1982, 1986, 1989, 1993
 *	The Regents of the University of California.  All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the University nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * FreeBSD's sys/ufs/ffs/ffs_subr.c, from the FreeBSD src repository at
 * commit 975e3605ebb15cbaf5a25c1c9d1f51aed41291d0: ffs_oldfscompat_read(),
 * validate_sblock(), ffs_fragacct() and the four block tests and updates,
 * adapted to fsimg:
 * - every other function is removed; the external functions take the
 *   fsimg_ufs_ prefix and validate_sblock() becomes external;
 * - validate_sblock() takes a parse mode in place of the flag word. Only
 *   UFS_SUPER_COPY differs: it does not check fs_sblockactualloc, as the
 *   original does not for an alternate superblock (UFS_ALTSBLK). The
 *   recovery-only branch (UFS_FSRONLY) and the endian-mismatch test are
 *   removed: fsimg searches for no backup superblock, and the probe refuses
 *   a byte-swapped magic before a superblock is decoded;
 * - the check macros print nothing. A failed fatal check (FCHK, FCHK2)
 *   stores the text of its comparison through the what argument and returns
 *   FSIMG_ECORRUPT at once, where the original records it and goes on; a
 *   failed non-critical check (WCHK) always replaces its field with the
 *   value it expects, as the original does under UFS_NOWARNFAIL for
 *   fsck_ffs, and sets the field's UFS_FINDING_ bit in *findings;
 * - the checks of fs_bsize, fs_frag and fs_fsize, then of the four shifts
 *   and the four masks against values computed from those proved sizes,
 *   come before every check that shifts, masks or divides by a superblock
 *   field. The original evaluates numfrags(), a shift by fs_fshift, before
 *   it checks fs_fshift;
 * - fsimg is not built with wrapping signed arithmetic, so the sums and
 *   products that can overflow use 64-bit operands: fs_fsize * fs_frag,
 *   fs_old_cgoffset * ~fs_old_cgmask, CGSIZE() and the summary area's
 *   extent. CGSIZE() is the function fsimg_ufs_cgsize(), shared with
 *   mkfs.c, which treats a negative fs_old_cpg, a count the original's
 *   unsigned sum wraps, as a size no block holds. The summary area's end
 *   is compared as fs_csaddr against fs_size less the area's length, since
 *   fs_csaddr is not yet bounded;
 * - sizeof() of the on-disk structures is their format size from fs.h,
 *   sectorsize is the int32_t UFS_DEV_BSIZE, MAXBSIZE is UFS_MAXBSIZE and
 *   maxphys is UFS_MAXPHYS. The sizeof() divisors are cast to int32_t and
 *   fs_inopb to int64_t, so the comparisons are signed where the original
 *   compares unsigned; the sizes they involve are proved positive before
 *   any accepted result depends on the sign;
 * - ILOG2() is the loop ilog2() in place of fls() - 1, and MIN() and MAX()
 *   are defined here, replacing any host definition;
 * - a bad magic stores "fs->fs_magic" as the failed comparison;
 * - a negative fs_old_cpg fails as its own comparison before CGSIZE();
 * - the checks under UFS_NOCSUM always run, since fsimg validates the
 *   summary area's place on every volume;
 * - ffs_oldfscompat_read() tests the unsigned fs_avgfilesize and
 *   fs_avgfpdir for zero, which is what the original's "<= 0" tests mean;
 * - ffs_fragacct() takes the fragment map as uint8_t, the range of the
 *   blkmap() value it is given, so no map indexes past its table;
 * - the block tests and updates take the block index as uint32_t and the
 *   superblock as const, the tests return bool, and their default cases,
 *   a kernel panic in the original, return false or change nothing: open
 *   validates fs_frag as 1, 2, 4 or 8.
 */

#include "config.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fs.h"
#include "import.h"

#undef	MAX
#undef	MIN
#define	MAX(a, b)	(((a) > (b)) ? (a) : (b))
#define	MIN(a, b)	(((a) < (b)) ? (a) : (b))

static int	ilog2(uint64_t);

/*
 * The size of a cylinder group is calculated by CGSIZE. The maximum size
 * is limited by the fact that cylinder groups are at most one block.
 * Its size is derived from the size of the maps maintained in the
 * cylinder group and the (struct cg) size.
 *
 * It is called only once fs_ipg, fs_fpg and fs_fragshift are proved, so
 * with a nonnegative fs_old_cpg no term or sum can reach 2^63. A negative
 * fs_old_cpg yields UINT64_MAX, a size no block holds.
 */
#define	CGSIZE(fs)	(fsimg_ufs_cgsize(fs))

/*
 * Sanity checks for loading old filesystem superblocks.
 *
 * XXX - Parts get retired eventually.
 * Unfortunately new bits get added.
 */
void
fsimg_ufs_oldfscompat_read(struct fs *fs, int64_t sblockloc)
{
	uint64_t maxfilesize;

	/*
	 * If not yet done, update fs_flags location and value of fs_sblockloc.
	 */
	if ((fs->fs_old_flags & FS_FLAGS_UPDATED) == 0) {
		fs->fs_flags = fs->fs_old_flags;
		fs->fs_old_flags |= FS_FLAGS_UPDATED;
		fs->fs_sblockloc = sblockloc;
	}
	switch (fs->fs_magic) {
	case FS_UFS2_MAGIC:
		/* No changes for now */
		break;

	case FS_UFS1_MAGIC:
		/*
		 * If not yet done, update UFS1 superblock with new wider fields
		 */
		if (fs->fs_maxbsize != fs->fs_bsize) {
			fs->fs_maxbsize = fs->fs_bsize;
			fs->fs_time = fs->fs_old_time;
			fs->fs_size = fs->fs_old_size;
			fs->fs_dsize = fs->fs_old_dsize;
			fs->fs_csaddr = fs->fs_old_csaddr;
			fs->fs_cstotal.cs_ndir = fs->fs_old_cstotal.cs_ndir;
			fs->fs_cstotal.cs_nbfree = fs->fs_old_cstotal.cs_nbfree;
			fs->fs_cstotal.cs_nifree = fs->fs_old_cstotal.cs_nifree;
			fs->fs_cstotal.cs_nffree = fs->fs_old_cstotal.cs_nffree;
		}
		if (fs->fs_old_inodefmt < FS_44INODEFMT) {
			fs->fs_maxfilesize = ((uint64_t)1 << 31) - 1;
			fs->fs_qbmask = ~fs->fs_bmask;
			fs->fs_qfmask = ~fs->fs_fmask;
		}
		fs->fs_save_maxfilesize = fs->fs_maxfilesize;
		maxfilesize = (uint64_t)0x80000000 * (uint64_t)fs->fs_bsize - 1;
		if (fs->fs_maxfilesize > maxfilesize)
			fs->fs_maxfilesize = maxfilesize;
		break;
	}
	/* Compatibility for old filesystems */
	if (fs->fs_avgfilesize == 0)
		fs->fs_avgfilesize = AVFILESIZ;
	if (fs->fs_avgfpdir == 0)
		fs->fs_avgfpdir = AFPDIR;
}

/*
 * Verify the filesystem values. On failure *what names the comparison,
 * and *fs and *findings are left as far as the checks got.
 */
#define	ILOG2(num)	(ilog2(num))
#define	FCHK(lhs, op, rhs)						\
	if ((lhs) op (rhs)) {						\
		*what = #lhs " " #op " " #rhs;				\
		return (FSIMG_ECORRUPT);				\
	}
#define	WCHK(lhs, op, rhs, finding)					\
	if ((lhs) op (rhs)) {						\
		*findings |= (finding);					\
		lhs = rhs;						\
	}
#define	FCHK2(lhs1, op1, rhs1, lhs2, op2, rhs2)				\
	if ((lhs1) op1 (rhs1) && (lhs2) op2 (rhs2)) {			\
		*what = #lhs1 " " #op1 " " #rhs1 " && "			\
		    #lhs2 " " #op2 " " #rhs2;				\
		return (FSIMG_ECORRUPT);				\
	}

fsimg_status_t
fsimg_ufs_validate_sblock(struct fs *fs, ufs_super_mode_t mode,
    uint32_t *findings, const char **what)
{
	uint64_t i, maxfilesize, sizepb;
	const int32_t sectorsize = UFS_DEV_BSIZE;

	*findings = 0;
	if (fs->fs_magic == FS_UFS2_MAGIC) {
		if (mode != UFS_SUPER_COPY)
			FCHK2(fs->fs_sblockactualloc, !=, SBLOCK_UFS2,
			    fs->fs_sblockactualloc, !=, 0);
		FCHK(fs->fs_sblockloc, !=, SBLOCK_UFS2);
		FCHK(fs->fs_maxsymlinklen, !=, ((UFS_NDADDR + UFS_NIADDR) *
			(int32_t)sizeof(ufs2_daddr_t)));
		FCHK(fs->fs_nindir, !=,
		    fs->fs_bsize / (int32_t)sizeof(ufs2_daddr_t));
		FCHK((int64_t)fs->fs_inopb, !=,
		    fs->fs_bsize / UFS2_DINODE_BYTES);
	} else if (fs->fs_magic == FS_UFS1_MAGIC) {
		if (mode != UFS_SUPER_COPY)
			FCHK(fs->fs_sblockactualloc, >, SBLOCK_UFS1);
		FCHK(fs->fs_sblockloc, <, 0);
		FCHK(fs->fs_sblockloc, >, SBLOCK_UFS1);
		FCHK(fs->fs_nindir, !=,
		    fs->fs_bsize / (int32_t)sizeof(ufs1_daddr_t));
		FCHK((int64_t)fs->fs_inopb, !=,
		    fs->fs_bsize / UFS1_DINODE_BYTES);
		FCHK(fs->fs_maxsymlinklen, !=, ((UFS_NDADDR + UFS_NIADDR) *
			(int32_t)sizeof(ufs1_daddr_t)));
		WCHK(fs->fs_old_inodefmt, !=, FS_44INODEFMT,
		    UFS_FINDING_OLD_INODEFMT);
		WCHK(fs->fs_old_rotdelay, !=, 0, UFS_FINDING_OLD_ROTDELAY);
		WCHK(fs->fs_old_rps, !=, 60, UFS_FINDING_OLD_RPS);
		WCHK(fs->fs_old_nspf, !=, fs->fs_fsize / sectorsize,
		    UFS_FINDING_OLD_NSPF);
		WCHK(fs->fs_old_interleave, !=, 1, UFS_FINDING_OLD_INTERLEAVE);
		WCHK(fs->fs_old_trackskew, !=, 0, UFS_FINDING_OLD_TRACKSKEW);
		WCHK(fs->fs_old_cpc, !=, 0, UFS_FINDING_OLD_CPC);
		WCHK(fs->fs_old_postblformat, !=, 1,
		    UFS_FINDING_OLD_POSTBLFORMAT);
		FCHK(fs->fs_old_nrpos, !=, 1);
		WCHK(fs->fs_old_nsect, !=, fs->fs_old_spc,
		    UFS_FINDING_OLD_NSECT);
		WCHK(fs->fs_old_npsect, !=, fs->fs_old_spc,
		    UFS_FINDING_OLD_NPSECT);
	} else {
		/* Bad magic number, so assume not a superblock */
		*what = "fs->fs_magic";
		return (FSIMG_ECORRUPT);
	}
	/*
	 * The three sizes, then the shifts and masks derived from them, are
	 * proved before any check below shifts, masks or divides by a field.
	 */
	FCHK(fs->fs_bsize, <, MINBSIZE);
	FCHK(fs->fs_bsize, >, UFS_MAXBSIZE);
	FCHK(fs->fs_bsize, <, roundup(UFS_SBLOCK_BYTES, UFS_DEV_BSIZE));
	FCHK(powerof2(fs->fs_bsize), ==, 0);
	FCHK(fs->fs_frag, <, 1);
	FCHK(fs->fs_frag, >, MAXFRAG);
	FCHK(fs->fs_fsize, <, sectorsize);
	FCHK((int64_t)fs->fs_fsize * fs->fs_frag, !=, fs->fs_bsize);
	FCHK(powerof2(fs->fs_fsize), ==, 0);
	FCHK(fs->fs_bshift, !=, ILOG2(fs->fs_bsize));
	FCHK(fs->fs_fshift, !=, ILOG2(fs->fs_fsize));
	FCHK(fs->fs_fragshift, !=, ILOG2(fs->fs_frag));
	FCHK(fs->fs_fsbtodb, !=, ILOG2(fs->fs_fsize / sectorsize));
	FCHK(fs->fs_bmask, !=, ~(fs->fs_bsize - 1));
	FCHK(fs->fs_fmask, !=, ~(fs->fs_fsize - 1));
	FCHK(fs->fs_qbmask, !=, ~fs->fs_bmask);
	FCHK(fs->fs_qfmask, !=, ~fs->fs_fmask);
	FCHK(fs->fs_frag, !=, numfrags(fs, fs->fs_bsize));
	FCHK(fs->fs_fpg, <, 3 * fs->fs_frag);
	FCHK(fs->fs_ncg, <, 1);
	FCHK(fs->fs_ipg, <, fs->fs_inopb);
	FCHK((uint64_t)fs->fs_ipg * fs->fs_ncg, >,
	    ((uint64_t)1 << 32) - INOPB(fs));
	FCHK(fs->fs_cstotal.cs_nifree, <, 0);
	FCHK(fs->fs_cstotal.cs_nifree, >,
	    (int64_t)((uint64_t)fs->fs_ipg * fs->fs_ncg));
	FCHK(fs->fs_cstotal.cs_ndir, <, 0);
	FCHK(fs->fs_cstotal.cs_ndir, >,
	    (int64_t)((uint64_t)fs->fs_ipg * fs->fs_ncg) -
	    fs->fs_cstotal.cs_nifree);
	FCHK(fs->fs_sbsize, >, SBLOCKSIZE);
	FCHK(fs->fs_sbsize, <, UFS_SBLOCK_BYTES);
	/* fix for misconfigured filesystems */
	if (fs->fs_maxbsize == 0)
		fs->fs_maxbsize = fs->fs_bsize;
	FCHK(fs->fs_maxbsize, <, fs->fs_bsize);
	FCHK(powerof2(fs->fs_maxbsize), ==, 0);
	FCHK(fs->fs_maxbsize, >, FS_MAXCONTIG * fs->fs_bsize);
	FCHK(fs->fs_old_cgoffset, <, 0);
	FCHK2(fs->fs_old_cgoffset, >, 0, ~fs->fs_old_cgmask, <, 0);
	FCHK((int64_t)fs->fs_old_cgoffset * (~fs->fs_old_cgmask), >,
	    fs->fs_fpg);
	FCHK(fs->fs_old_cpg, <, 0);
	FCHK(CGSIZE(fs), >, (uint64_t)fs->fs_bsize);
	FCHK(fs->fs_sbsize % sectorsize, !=, 0);
	FCHK(fs->fs_ipg % fs->fs_inopb, !=, 0);
	FCHK(fs->fs_sblkno, !=, roundup(
	    howmany(fs->fs_sblockloc + SBLOCKSIZE, fs->fs_fsize),
	    fs->fs_frag));
	FCHK(fs->fs_cblkno, !=, fs->fs_sblkno +
	    roundup(howmany(SBLOCKSIZE, fs->fs_fsize), fs->fs_frag));
	FCHK(fs->fs_iblkno, !=, fs->fs_cblkno + fs->fs_frag);
	FCHK(fs->fs_dblkno, !=,
	    (int64_t)fs->fs_iblkno + fs->fs_ipg / INOPF(fs));
	FCHK(fs->fs_cgsize, >, fs->fs_bsize);
	FCHK(fs->fs_cgsize, <, fs->fs_fsize);
	FCHK(fs->fs_cgsize % fs->fs_fsize, !=, 0);
	WCHK(fs->fs_metaspace, <, 0, UFS_FINDING_METASPACE);
	WCHK(fs->fs_metaspace, >, fs->fs_fpg / 2, UFS_FINDING_METASPACE);
	WCHK(fs->fs_minfree, >, 99, UFS_FINDING_MINFREE);
	maxfilesize = (uint64_t)fs->fs_bsize * UFS_NDADDR - 1;
	for (sizepb = (uint64_t)fs->fs_bsize, i = 0; i < UFS_NIADDR; i++) {
		sizepb *= (uint64_t)NINDIR(fs);
		maxfilesize += sizepb;
	}
	WCHK(fs->fs_maxfilesize, >, maxfilesize, UFS_FINDING_MAXFILESIZE);
	/*
	 * These values have a tight interaction with each other that
	 * makes it hard to tightly bound them. So we can only check
	 * that they are within a broader possible range.
	 *
	 * The size cannot always be accurately determined, but ensure
	 * that it is consistent with the number of cylinder groups (fs_ncg)
	 * and the number of fragments per cylinder group (fs_fpg). Ensure
	 * that the summary information size is correct and that it starts
	 * and ends in the data area of the same cylinder group.
	 */
	FCHK(fs->fs_size, <, 8 * fs->fs_frag);
	FCHK(fs->fs_size, <=, ((int64_t)fs->fs_ncg - 1) * fs->fs_fpg);
	FCHK(fs->fs_size, >, (int64_t)fs->fs_ncg * fs->fs_fpg);
	FCHK(fs->fs_csaddr, <, 0);
	FCHK(fs->fs_cssize, !=,
	    fragroundup(fs, (int64_t)fs->fs_ncg * UFS_CSUM_BYTES));
	FCHK(fs->fs_csaddr, >, fs->fs_size -
	    howmany((int64_t)fs->fs_cssize, fs->fs_fsize));
	FCHK(fs->fs_csaddr, <, cgdmin(fs, dtog(fs, fs->fs_csaddr)));
	FCHK(dtog(fs, fs->fs_csaddr +
	    howmany((int64_t)fs->fs_cssize, fs->fs_fsize)), >,
	    dtog(fs, fs->fs_csaddr));
	/*
	 * With file system clustering it is possible to allocate
	 * many contiguous blocks. The fs_maxcontig parameter controls the
	 * maximum number of blocks that the filesystem will read or write
	 * in a single transfer. It is calculated when the filesystem
	 * is created as maxphys / fs_bsize. We bound the upper
	 * allowable limit for fs_maxconfig to be able to at least
	 * work with a 1M maxphys on the smallest block size filesystem:
	 * 1M / 4096 == 256.
	 */
	WCHK(fs->fs_maxcontig, <, 0, UFS_FINDING_MAXCONTIG);
	WCHK(fs->fs_maxcontig, >, MAX(256, UFS_MAXPHYS / fs->fs_bsize),
	    UFS_FINDING_MAXCONTIG);
	FCHK2(fs->fs_maxcontig, ==, 0, fs->fs_contigsumsize, !=, 0);
	FCHK2(fs->fs_maxcontig, >, 1, fs->fs_contigsumsize, !=,
	    MIN(fs->fs_maxcontig, FS_MAXCONTIG));
	return (FSIMG_OK);
}

uint64_t
fsimg_ufs_cgsize(const struct fs *fs)
{
	uint64_t contig;

	if (fs->fs_old_cpg < 0)
		return (UINT64_MAX);
	contig = 0;
	if (fs->fs_contigsumsize > 0)
		contig = (uint64_t)fs->fs_contigsumsize * sizeof(int32_t) +
		    howmany((uint64_t)fragstoblks(fs, fs->fs_fpg), NBBY);
	return (
	    /* base cg */	UFS_CG_BYTES +
	    /* old btotoff */	(uint64_t)fs->fs_old_cpg * sizeof(int32_t) +
	    /* old boff */	(uint64_t)fs->fs_old_cpg * sizeof(uint16_t) +
	    /* inode map */	howmany((uint64_t)fs->fs_ipg, NBBY) +
	    /* block map */	howmany((uint64_t)fs->fs_fpg, NBBY) +
				    sizeof(int32_t) +
	    /* if present */	contig);
}

/* The base-2 logarithm of a power of two; fls(num) - 1 in the original. */
static int
ilog2(uint64_t num)
{
	int log;

	for (log = -1; num != 0; num >>= 1)
		log++;
	return (log);
}

/*
 * Update the frsum fields to reflect addition or deletion
 * of some frags.
 */
void
fsimg_ufs_fragacct(const struct fs *fs, uint8_t fragmap_byte,
    int32_t fraglist[], int cnt)
{
	int inblk;
	int field, subfield;
	int siz, pos;
	int fragmap;

	fragmap = fragmap_byte;
	inblk = (int)(fsimg_ufs_fragtbl[fs->fs_frag][fragmap]) << 1;
	fragmap <<= 1;
	for (siz = 1; siz < fs->fs_frag; siz++) {
		if ((inblk & (1 << (siz + (fs->fs_frag % NBBY)))) == 0)
			continue;
		field = fsimg_ufs_around[siz];
		subfield = fsimg_ufs_inside[siz];
		for (pos = siz; pos <= fs->fs_frag; pos++) {
			if ((fragmap & field) == subfield) {
				fraglist[siz] += cnt;
				pos += siz;
				field <<= siz;
				subfield <<= siz;
			}
			field <<= 1;
			subfield <<= 1;
		}
	}
}

/*
 * block operations
 *
 * check if a block is available
 */
bool
fsimg_ufs_isblock(const struct fs *fs, const uint8_t *cp, uint32_t h)
{
	unsigned char mask;

	switch ((int)fs->fs_frag) {
	case 8:
		return (cp[h] == 0xff);
	case 4:
		mask = 0x0f << ((h & 0x1) << 2);
		return ((cp[h >> 1] & mask) == mask);
	case 2:
		mask = 0x03 << ((h & 0x3) << 1);
		return ((cp[h >> 2] & mask) == mask);
	case 1:
		mask = 0x01 << (h & 0x7);
		return ((cp[h >> 3] & mask) == mask);
	default:
		break;
	}
	return (false);
}

/*
 * check if a block is free
 */
bool
fsimg_ufs_isfreeblock(const struct fs *fs, const uint8_t *cp, uint32_t h)
{

	switch ((int)fs->fs_frag) {
	case 8:
		return (cp[h] == 0);
	case 4:
		return ((cp[h >> 1] & (0x0f << ((h & 0x1) << 2))) == 0);
	case 2:
		return ((cp[h >> 2] & (0x03 << ((h & 0x3) << 1))) == 0);
	case 1:
		return ((cp[h >> 3] & (0x01 << (h & 0x7))) == 0);
	default:
		break;
	}
	return (false);
}

/*
 * take a block out of the map
 */
void
fsimg_ufs_clrblock(const struct fs *fs, uint8_t *cp, uint32_t h)
{

	switch ((int)fs->fs_frag) {
	case 8:
		cp[h] = 0;
		return;
	case 4:
		cp[h >> 1] &= ~(0x0f << ((h & 0x1) << 2));
		return;
	case 2:
		cp[h >> 2] &= ~(0x03 << ((h & 0x3) << 1));
		return;
	case 1:
		cp[h >> 3] &= ~(0x01 << (h & 0x7));
		return;
	default:
		break;
	}
}

/*
 * put a block into the map
 */
void
fsimg_ufs_setblock(const struct fs *fs, uint8_t *cp, uint32_t h)
{

	switch ((int)fs->fs_frag) {
	case 8:
		cp[h] = 0xff;
		return;
	case 4:
		cp[h >> 1] |= (0x0f << ((h & 0x1) << 2));
		return;
	case 2:
		cp[h >> 2] |= (0x03 << ((h & 0x3) << 1));
		return;
	case 1:
		cp[h >> 3] |= (0x01 << (h & 0x7));
		return;
	default:
		break;
	}
}
