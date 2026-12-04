/*-
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 2002 Networks Associates Technology, Inc.
 * All rights reserved.
 *
 * This software was developed for the FreeBSD Project by Marshall
 * Kirk McKusick and Network Associates Laboratories, the Security
 * Research Division of Network Associates, Inc. under DARPA/SPAWAR
 * contract N66001-01-C-8035 ("CBOSS"), as part of the DARPA CHATS
 * research program.
 *
 * Copyright (c) 1980, 1989, 1993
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
 * FreeBSD's sbin/newfs/mkfs.c, from the FreeBSD src repository at commit
 * 975e3605ebb15cbaf5a25c1c9d1f51aed41291d0: the geometry derivation of
 * mkfs(), and the header offsets and the cluster-summary scan of initcg(),
 * adapted to fsimg:
 * - each is a function of its own, fsimg_ufs_mkfs_geometry(),
 *   fsimg_ufs_cg_offsets() and fsimg_ufs_cg_clusters(), on the superblock
 *   and maps it is given in place of the globals sblock and acg; the rest
 *   of mkfs() and initcg(), and the rest of the file, is removed;
 * - fsimg_ufs_mkfs_geometry() derives a UFS2 superblock only, so the
 *   Oflag == 1 branches are removed. newfs's options are fixed at its
 *   defaults: 512-byte sectors (sectorsize and realsectorsize), maxbsize
 *   equal to bsize, maxcontig, maxbpg and metaspace zero, minfree MINFREE,
 *   opt FS_OPTTIME, avgfilesize AVFILESIZ, avgfilesperdir AFPDIR and
 *   maxblkspercg MAXBLKSPERCG, and no flag option. fs_providersize is
 *   fs_size, the provider being the volume. The constants of newfs.h it
 *   uses are taken as values below;
 * - the block and fragment sizes are inputs it never changes: sizes that
 *   newfs would adjust return FSIMG_EINVAL, and where the original doubles
 *   both and restarts for a volume too large for them it returns
 *   FSIMG_ERANGE, as it does when the bytes per inode leave 2^31 - 1, or
 *   when the group count, the inode count or the summary area's size
 *   leaves its field. A volume below the minimum the last group needs,
 *   where the original prints and exits, returns FSIMG_ERANGE with that
 *   minimum in *needp. The bytes per inode it reaches are returned in
 *   *densityp, for the caller to accept or refuse, where the original
 *   prints that it changed them;
 * - the loop lowering the bytes per inode, which the original runs
 *   without end once a fragment per inode still leaves the group header
 *   too large for a block, returns FSIMG_ERANGE there;
 * - the loop growing the groups steps back one block when the step that
 *   leaves fewer than MINCYLGRPS groups also grows the header past its
 *   block, where the original stops with a header FreeBSD's
 *   validate_sblock() refuses;
 * - the loop shrinking the groups so the last one holds its metadata
 *   stops where a group would become smaller than that metadata, which
 *   the original passes on small volumes at small block sizes, writing
 *   groups shorter than their own header offsets or dividing by zero.
 *   It returns FSIMG_ERANGE with *needp the next fragment count, as no
 *   closed form gives the next size whose groups fit;
 * - a summary area that would reach the end of group 0, which the
 *   original writes and FreeBSD's validate_sblock() refuses, returns
 *   FSIMG_ERANGE: with *needp the fragments it needs when the volume ends
 *   inside it, the next fragment count when the groups stopped growing
 *   at the volume's size (MINCYLGRPS), and as a volume too large for its
 *   sizes when they stopped at their header's limit;
 * - the bytes per inode, minfpg, lastminfpg, the group count and the
 *   metaspace product are computed in 64 bits in place of int and long,
 *   with the same values wherever the original does not overflow;
 * - fs_magic is set to FS_UFS2_MAGIC at the end of the derivation, where
 *   the original sets FS_BAD_MAGIC until it has written the volume;
 * - the paths that print, write to the device, read the clock or draw
 *   random numbers are removed, and so are the in-core summary
 *   allocation, the counts of free blocks, fragments and inodes, which the
 *   writer derives from the groups it emits, and fs_flags and
 *   fs_metackhash, which are the writer's policy;
 * - ilog2() is the loop of ffs_subr.c for arguments the derivation has
 *   proved powers of two, in place of the original's errx() fallback,
 *   CGSIZE() is fsimg_ufs_cgsize(), and MIN() and MAX() are defined here,
 *   replacing any host definition;
 * - fsimg_ufs_cg_offsets() first requires a UFS1 fs_old_cpg from 1 to
 *   fs_fpg, a field FreeBSD bounds nowhere, then computes every offset in
 *   64-bit arithmetic from lengths that are never negative, so the regions
 *   follow one another from byte UFS_CG_BYTES (sizeof(acg)) by
 *   construction. A cg_nextfreeoff beyond fs_cgsize returns FSIMG_ECORRUPT
 *   naming the comparison, where the original prints and exits;
 * - the version comes from fs_magic in place of Oflag;
 * - fsimg_ufs_cg_offsets() leaves cg_nclusterblks, which depends on the
 *   group's own fragment count, to its caller;
 * - the cluster scan loads the next byte of the cluster map only when a
 *   block of the group remains, where the original reads one byte past the
 *   map's last whole byte, and it counts nothing without a cluster summary
 *   (fs_contigsumsize of zero or less).
 */

#include "config.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <strings.h>

#include "fs.h"
#include "import.h"

#undef	MAX
#undef	MIN
#define	MAX(a, b)	(((a) > (b)) ? (a) : (b))
#define	MIN(a, b)	(((a) < (b)) ? (a) : (b))

/* The values newfs.h gives the derivation. */
#define	MAXBLKSPERCG	0x7fffffff	/* desired fs_fpg ("infinity") */
#define	MAXBLKPG(bsize)	((bsize) / sizeof(ufs2_daddr_t))
#define	NFPI		2		/* default fragments per inode */

/*
 * The group header and its maps are held 8 bytes below a block, the size
 * an older struct cg declared, so older binaries accept the volume.
 */
#define	CGSIZEFUDGE	8
#define	CGSIZE(fs)	(fsimg_ufs_cgsize(fs))

static int	ilog2(int64_t);

/*
 * The offsets of a cylinder group's maps, the same in every group of the
 * volume: the two unused UFS1 tables, the inode map, the fragment map and,
 * where the volume keeps cluster summaries, the summary and the cluster map.
 * fs must have passed fsimg_ufs_validate_sblock(). Fills the offset fields
 * of *acg and nothing else.
 */
fsimg_status_t
fsimg_ufs_cg_offsets(const struct fs *fs, struct cg *acg, const char **what)
{
	uint64_t clusteroff, clustersumoff, freeoff, iusedoff, nextfreeoff;
	uint64_t boff, btotoff, start;

	start = UFS_CG_BYTES;
	btotoff = boff = 0;
	if (fs->fs_magic == FS_UFS2_MAGIC) {
		iusedoff = start;
	} else {
		if (fs->fs_old_cpg < 1 || fs->fs_old_cpg > fs->fs_fpg) {
			*what = "fs->fs_old_cpg outside [1, fs->fs_fpg]";
			return (FSIMG_ECORRUPT);
		}
		btotoff = start;
		boff = btotoff + (uint64_t)fs->fs_old_cpg * sizeof(int32_t);
		iusedoff = boff + (uint64_t)fs->fs_old_cpg * sizeof(uint16_t);
	}
	freeoff = iusedoff + howmany((uint64_t)fs->fs_ipg, CHAR_BIT);
	nextfreeoff = freeoff + howmany((uint64_t)fs->fs_fpg, CHAR_BIT);
	clustersumoff = clusteroff = 0;
	if (fs->fs_contigsumsize > 0) {
		clustersumoff = roundup(nextfreeoff, sizeof(uint32_t));
		clustersumoff -= sizeof(uint32_t);
		clusteroff = clustersumoff +
		    ((uint64_t)fs->fs_contigsumsize + 1) * sizeof(uint32_t);
		nextfreeoff = clusteroff +
		    howmany((uint64_t)fragstoblks(fs, fs->fs_fpg), CHAR_BIT);
	}
	if (nextfreeoff > (uint64_t)fs->fs_cgsize) {
		*what = "cg_nextfreeoff > fs->fs_cgsize";
		return (FSIMG_ECORRUPT);
	}

	/* Every offset is at most fs_cgsize, itself at most a block. */
	acg->cg_old_btotoff = (int32_t)btotoff;
	acg->cg_old_boff = (int32_t)boff;
	acg->cg_iusedoff = (uint32_t)iusedoff;
	acg->cg_freeoff = (uint32_t)freeoff;
	acg->cg_nextfreeoff = (uint32_t)nextfreeoff;
	acg->cg_clustersumoff = (uint32_t)clustersumoff;
	acg->cg_clusteroff = (uint32_t)clusteroff;
	return (FSIMG_OK);
}

/*
 * Count the runs of free blocks in a group's cluster map mapp, of
 * nclusterblks bits, into sump, the group's cluster summary of
 * fs_contigsumsize + 1 counts, which the caller has zeroed. A run longer
 * than fs_contigsumsize is counted at fs_contigsumsize.
 */
void
fsimg_ufs_cg_clusters(const struct fs *fs, const uint8_t *mapp,
    uint32_t nclusterblks, int32_t *sump)
{
	uint32_t i;
	int map, bit, run;

	if (fs->fs_contigsumsize <= 0 || nclusterblks == 0)
		return;
	map = *mapp++;
	bit = 1;
	run = 0;
	for (i = 0; i < nclusterblks; i++) {
		if ((map & bit) != 0)
			run++;
		else if (run != 0) {
			if (run > fs->fs_contigsumsize)
				run = fs->fs_contigsumsize;
			sump[run]++;
			run = 0;
		}
		if ((i & (CHAR_BIT - 1)) != CHAR_BIT - 1)
			bit <<= 1;
		else if (i + 1 < nclusterblks) {
			map = *mapp++;
			bit = 1;
		}
	}
	if (run != 0) {
		if (run > fs->fs_contigsumsize)
			run = fs->fs_contigsumsize;
		sump[run]++;
	}
}

/*
 * newfs's geometry derivation: fill *fs, which it zeroes first, with the
 * superblock of a UFS2 volume of fssize 512-byte sectors, block size bsize
 * and fragment size fsize, at *densityp bytes per inode, zero selecting
 * newfs's default. On FSIMG_OK *densityp holds the bytes per inode the
 * derivation reached. On FSIMG_ERANGE *needp is nonzero when the volume
 * is too small for its own metadata: the size in fragments to try next,
 * where no smaller size above this one derives. It is zero when the
 * volume is too large for the sizes; *what names the failed rule either
 * way.
 *
 * The derivation chooses the fragments and inodes per group: first the
 * smallest group meeting the density whose header fits a block, lowering
 * the density until one does; then the group grows a block at a time until
 * its header would no longer fit or fewer than MINCYLGRPS groups remain;
 * then it shrinks until the last group holds its own metadata.
 */
fsimg_status_t
fsimg_ufs_mkfs_geometry(struct fs *fs, int64_t fssize, int32_t bsize,
    int32_t fsize, int32_t *densityp, int64_t *needp, const char **what)
{
	int64_t density, fragsperinode, minfragsperinode, maxinum;
	int64_t minfpg, lastminfpg;
	int64_t ncg, cssize, csfrags;
	uint64_t sizepb;
	bool groupsfew = false;	/* growth stopped at MINCYLGRPS groups */
	int i;

	*needp = 0;
	/* The ranges come first: powerof2() overflows on INT32_MIN. */
	if (fssize <= 0 || fsize < UFS_DEV_BSIZE || bsize < MINBSIZE ||
	    bsize > UFS_MAXBSIZE || !powerof2(bsize) || !powerof2(fsize) ||
	    bsize < fsize || (int64_t)fsize * MAXFRAG < bsize ||
	    *densityp < 0) {
		*what = "block, fragment or volume size newfs would change";
		return (FSIMG_EINVAL);
	}
	bzero(fs, sizeof(*fs));
	fs->fs_old_flags = FS_FLAGS_UPDATED;
	fs->fs_avgfilesize = AVFILESIZ;
	fs->fs_avgfpdir = AFPDIR;

	/*
	 * collect and verify the block and fragment sizes
	 */
	fs->fs_bsize = bsize;
	fs->fs_fsize = fsize;
	fs->fs_maxbsize = fs->fs_bsize;
	/*
	 * Maxcontig sets the default for the maximum number of blocks
	 * that may be allocated sequentially. With file system clustering
	 * it is possible to allocate contiguous blocks up to the maximum
	 * transfer size permitted by the controller or buffering.
	 */
	fs->fs_maxcontig = MAX(1, UFS_MAXPHYS / bsize);
	if (fs->fs_maxcontig > 1)
		fs->fs_contigsumsize = MIN(fs->fs_maxcontig, FS_MAXCONTIG);
	fs->fs_bmask = ~(fs->fs_bsize - 1);
	fs->fs_fmask = ~(fs->fs_fsize - 1);
	fs->fs_qbmask = ~fs->fs_bmask;
	fs->fs_qfmask = ~fs->fs_fmask;
	fs->fs_bshift = ilog2(fs->fs_bsize);
	fs->fs_fshift = ilog2(fs->fs_fsize);
	fs->fs_frag = numfrags(fs, fs->fs_bsize);
	fs->fs_fragshift = ilog2(fs->fs_frag);
	fs->fs_fsbtodb = ilog2(fs->fs_fsize / UFS_DEV_BSIZE);
	fs->fs_size = dbtofsb(fs, fssize);
	fs->fs_providersize = fs->fs_size;

	fs->fs_sblockloc = SBLOCK_UFS2;
	fs->fs_sblockactualloc = SBLOCK_UFS2;
	fs->fs_nindir = fs->fs_bsize / (int32_t)sizeof(ufs2_daddr_t);
	fs->fs_inopb = (uint32_t)(fs->fs_bsize / UFS2_DINODE_BYTES);
	fs->fs_maxsymlinklen = (UFS_NDADDR + UFS_NIADDR) *
	    (int32_t)sizeof(ufs2_daddr_t);
	fs->fs_sblkno =
	    roundup(howmany(fs->fs_sblockloc + SBLOCKSIZE, fs->fs_fsize),
		fs->fs_frag);
	fs->fs_cblkno = fs->fs_sblkno +
	    roundup(howmany(SBLOCKSIZE, fs->fs_fsize), fs->fs_frag);
	fs->fs_iblkno = fs->fs_cblkno + fs->fs_frag;
	fs->fs_maxfilesize = (uint64_t)fs->fs_bsize * UFS_NDADDR - 1;
	for (sizepb = (uint64_t)fs->fs_bsize, i = 0; i < UFS_NIADDR; i++) {
		sizepb *= (uint64_t)NINDIR(fs);
		fs->fs_maxfilesize += sizepb;
	}

	/*
	 * Calculate the number of blocks to put into each cylinder group.
	 *
	 * This algorithm selects the number of blocks per cylinder
	 * group. The first goal is to have at least enough data blocks
	 * in each cylinder group to meet the density requirement. Once
	 * this goal is achieved we try to expand to have at least
	 * MINCYLGRPS cylinder groups. Once this goal is achieved, we
	 * pack as many blocks into each cylinder group map as will fit.
	 *
	 * We start by calculating the smallest number of blocks that we
	 * can put into each cylinder group. If this is too big, we reduce
	 * the density until it fits.
	 */
	maxinum = ((int64_t)1 << 32) - INOPB(fs);
	minfragsperinode = 1 + fs->fs_size / maxinum;
	density = *densityp;
	if (density == 0)
		density = MAX(NFPI, minfragsperinode) * fs->fs_fsize;
	else if (density < minfragsperinode * fs->fs_fsize)
		density = minfragsperinode * fs->fs_fsize;
	if (density > INT32_MAX) {
		*what = "bytes per inode above 2^31 - 1";
		return (FSIMG_ERANGE);
	}
	for (;;) {
		fragsperinode = MAX(numfrags(fs, density), 1);
		if (fragsperinode < minfragsperinode) {
			*what = "volume too large for its block and "
			    "fragment sizes";
			return (FSIMG_ERANGE);
		}
		minfpg = fragsperinode * INOPB(fs);
		if (minfpg > fs->fs_size)
			minfpg = fs->fs_size;
		fs->fs_ipg = INOPB(fs);
		fs->fs_fpg = roundup(fs->fs_iblkno +
		    fs->fs_ipg / INOPF(fs), fs->fs_frag);
		if (fs->fs_fpg < minfpg)
			fs->fs_fpg = (int32_t)minfpg;
		fs->fs_ipg = roundup(howmany(fs->fs_fpg, fragsperinode),
		    INOPB(fs));
		fs->fs_fpg = roundup(fs->fs_iblkno +
		    fs->fs_ipg / INOPF(fs), fs->fs_frag);
		if (fs->fs_fpg < minfpg)
			fs->fs_fpg = (int32_t)minfpg;
		fs->fs_ipg = roundup(howmany(fs->fs_fpg, fragsperinode),
		    INOPB(fs));
		if (CGSIZE(fs) < (uint64_t)fs->fs_bsize - CGSIZEFUDGE)
			break;
		if (fragsperinode == 1) {
			*what = "group header larger than a block";
			return (FSIMG_ERANGE);
		}
		density -= fs->fs_fsize;
	}
	/*
	 * Start packing more blocks into the cylinder group until
	 * it cannot grow any larger, the number of cylinder groups
	 * drops below MINCYLGRPS, or we reach the size requested.
	 * The fragment map, fs_fpg bits of a header within one block,
	 * ends the loop long before fs_fpg nears MAXBLKSPERCG.
	 */
	for ( ; fs->fs_fpg < MAXBLKSPERCG; fs->fs_fpg += fs->fs_frag) {
		fs->fs_ipg = roundup(howmany(fs->fs_fpg, fragsperinode),
		    INOPB(fs));
		/*
		 * Fewer than MINCYLGRPS groups ends the growth, unless this
		 * step also grew the header past its block; then the step-back
		 * branch below returns to the previous size, whose header fits.
		 */
		if (fs->fs_size / fs->fs_fpg < MINCYLGRPS &&
		    CGSIZE(fs) <= (uint64_t)fs->fs_bsize) {
			groupsfew = true;
			break;
		}
		if (CGSIZE(fs) < (uint64_t)fs->fs_bsize - CGSIZEFUDGE)
			continue;
		if (CGSIZE(fs) == (uint64_t)fs->fs_bsize - CGSIZEFUDGE)
			break;
		fs->fs_fpg -= fs->fs_frag;
		fs->fs_ipg = roundup(howmany(fs->fs_fpg, fragsperinode),
		    INOPB(fs));
		break;
	}
	/*
	 * Check to be sure that the last cylinder group has enough blocks
	 * to be viable. If it is too small, reduce the number of blocks
	 * per cylinder group which will have the effect of moving more
	 * blocks into the last cylinder group.
	 */
	for (;;) {
		ncg = howmany(fs->fs_size, fs->fs_fpg);
		lastminfpg = roundup(fs->fs_iblkno +
		    fs->fs_ipg / INOPF(fs), fs->fs_frag);
		if (fs->fs_size < lastminfpg) {
			*needp = lastminfpg;
			*what = "volume below the minimum its last group needs";
			return (FSIMG_ERANGE);
		}
		if (fs->fs_size % fs->fs_fpg >= lastminfpg ||
		    fs->fs_size % fs->fs_fpg == 0)
			break;
		if (fs->fs_fpg - fs->fs_frag < lastminfpg) {
			*needp = fs->fs_size + 1;
			*what = "no group size leaves the last group its "
			    "metadata";
			return (FSIMG_ERANGE);
		}
		fs->fs_fpg -= fs->fs_frag;
		fs->fs_ipg = roundup(howmany(fs->fs_fpg, fragsperinode),
		    INOPB(fs));
	}
	/* Every inode number, below ncg * ipg, is 32 bits. */
	if ((uint64_t)ncg * fs->fs_ipg > UINT32_MAX) {
		*what = "inode count above 2^32 - 1";
		return (FSIMG_ERANGE);
	}
	fs->fs_ncg = (uint32_t)ncg;
	fs->fs_cgsize = (int32_t)fragroundup(fs, CGSIZE(fs));
	fs->fs_dblkno = fs->fs_iblkno + (int32_t)(fs->fs_ipg / INOPF(fs));
	/*
	 * fill in remaining fields of the super block
	 */
	fs->fs_csaddr = cgdmin(fs, 0);
	cssize = fragroundup(fs, ncg * UFS_CSUM_BYTES);
	if (cssize > INT32_MAX) {
		*what = "summary area above 2^31 - 1 bytes";
		return (FSIMG_ERANGE);
	}
	fs->fs_cssize = (int32_t)cssize;
	csfrags = howmany(fs->fs_cssize, fs->fs_fsize);
	if (fs->fs_csaddr + csfrags > fs->fs_size) {
		*needp = fs->fs_csaddr + csfrags;
		*what = "volume below the minimum its summary area needs";
		return (FSIMG_ERANGE);
	}
	/*
	 * validate_sblock() refuses a summary area ending at the group's end
	 * as well as past it. Groups that stopped growing at the volume's size
	 * are larger on a larger volume, so the volume is too small; groups
	 * that stopped at their header's limit are not, so it is too large.
	 */
	if (fs->fs_csaddr + csfrags >= fs->fs_fpg) {
		if (groupsfew)
			*needp = fs->fs_size + 1;
		*what = "summary area not within group 0's data area";
		return (FSIMG_ERANGE);
	}
	fs->fs_sbsize = fragroundup(fs, UFS_SBLOCK_BYTES);
	if (fs->fs_sbsize > SBLOCKSIZE)
		fs->fs_sbsize = SBLOCKSIZE;
	if (fs->fs_sbsize < UFS_DEV_BSIZE)
		fs->fs_sbsize = UFS_DEV_BSIZE;
	fs->fs_minfree = MINFREE;
	/* reserve half of minfree for metadata blocks */
	fs->fs_metaspace = blknum(fs,
	    ((int64_t)fs->fs_fpg * MINFREE) / 200);
	fs->fs_maxbpg = (int32_t)MAXBLKPG(fs->fs_bsize);
	fs->fs_optim = FS_OPTTIME;
	fs->fs_clean = 1;
	fs->fs_dsize = fs->fs_size - fs->fs_sblkno -
	    ncg * (fs->fs_dblkno - fs->fs_sblkno) - csfrags;
	fs->fs_magic = FS_UFS2_MAGIC;
	*densityp = (int32_t)density;
	return (FSIMG_OK);
}

/* The base-2 logarithm of val, which the caller has proved a power of two. */
static int
ilog2(int64_t val)
{
	int n;

	for (n = 0; n < 62; n++)
		if ((int64_t)1 << n == val)
			return (n);
	return (-1);
}
