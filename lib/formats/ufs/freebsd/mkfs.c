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
 * 975e3605ebb15cbaf5a25c1c9d1f51aed41291d0: the header offsets and the
 * cluster-summary scan of initcg(), adapted to fsimg:
 * - each is a function of its own, fsimg_ufs_cg_offsets() and
 *   fsimg_ufs_cg_clusters(), on the superblock and maps it is given in
 *   place of the globals sblock and acg; everything else initcg() does,
 *   and the rest of the file, is removed;
 * - the version comes from fs_magic in place of Oflag;
 * - fsimg_ufs_cg_offsets() first requires a UFS1 fs_old_cpg from 1 to
 *   fs_fpg, a field FreeBSD bounds nowhere, then computes every offset in
 *   64-bit arithmetic from lengths that are never negative, so the regions
 *   follow one another from byte UFS_CG_BYTES (sizeof(acg)) by
 *   construction. A cg_nextfreeoff beyond fs_cgsize returns FSIMG_ECORRUPT
 *   naming the comparison, where the original prints and exits;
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

#include "fs.h"
#include "import.h"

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
