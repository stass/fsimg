/*-
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 1980, 1986, 1993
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
 * FreeBSD's sbin/fsck_ffs/inode.c, from the FreeBSD src repository at
 * commit 975e3605ebb15cbaf5a25c1c9d1f51aed41291d0: chkrange(), adapted to
 * fsimg:
 * - every other function is removed, and chkrange() is
 *   fsimg_ufs_chkrange();
 * - it takes the superblock as an argument in place of the global sblock,
 *   and the volume's end is fs_size, the value fsck_ffs gives the global
 *   maxfsblock;
 * - the group number is int64_t, where the original's int cannot hold
 *   every group of a volume with 2^31 groups or more;
 * - the debug output is removed.
 */

#include "config.h"

#include <stdint.h>

#include "fs.h"
#include "import.h"

/*
 * Check that a block in a legal block number.
 * Return 0 if in range, 1 if out of range.
 */
int
fsimg_ufs_chkrange(const struct fs *fs, int64_t blk, int cnt)
{
	int64_t c, maxfsblock;

	maxfsblock = fs->fs_size;
	if (cnt <= 0 || blk <= 0 || blk >= maxfsblock ||
	    cnt > maxfsblock - blk)
		return (1);
	if (cnt > fs->fs_frag ||
	    fragnum(fs, blk) + cnt > fs->fs_frag)
		return (1);
	c = dtog(fs, blk);
	if (blk < cgdmin(fs, c)) {
		if ((blk + cnt) > cgsblock(fs, c))
			return (1);
	} else {
		if ((blk + cnt) > cgbase(fs, c+1))
			return (1);
	}
	return (0);
}
