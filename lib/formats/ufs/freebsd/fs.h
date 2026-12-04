/*-
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 1982, 1986, 1993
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
 * FreeBSD's sys/ufs/ffs/fs.h, from the FreeBSD src repository at commit
 * 975e3605ebb15cbaf5a25c1c9d1f51aed41291d0, adapted to fsimg:
 * - the structures are containers of named fields: codec.c fills each member
 *   from its little-endian byte offset after proving the span, and no
 *   structure is ever laid over image bytes, so the host layout is never
 *   relied on and the CTASSERT on sizeof(struct fs) is removed;
 * - the 128 bytes of in-core pointers (fs_ocsp and fs_si) are the byte array
 *   fs_incore, since a pointer's width varies by host;
 * - the host parameters the original takes from <sys/param.h> are format
 *   constants: UFS_DEV_BSIZE (DEV_BSIZE), UFS_MAXBSIZE (MAXBSIZE) and
 *   UFS_MAXPHYS (the 64-bit FreeBSD maxphys), so a host header's different
 *   value cannot change how a volume is decoded; NBBY, howmany(), roundup()
 *   and powerof2() are defined here with their <sys/param.h> meaning,
 *   replacing any definition a host header made first;
 * - from <ufs/ufs/dinode.h> only the pointer types, ufs_time_t, UFS_NDADDR,
 *   UFS_NIADDR
 *   and the two inode sizes are taken, and the on-disk sizes UFS_SBLOCK_BYTES,
 *   UFS_CG_BYTES and UFS_CSUM_BYTES replace sizeof() of the structures;
 * - CGSIZE() is the function fsimg_ufs_cgsize() in ffs_subr.c, in 64-bit
 *   arithmetic, which ffs_subr.c and mkfs.c both use;
 * - fs_old_flags is uint8_t, not int8_t, so setting FS_FLAGS_UPDATED in it
 *   is not a conversion of an out-of-range value;
 * - ino_t casts in the inode macros are uint64_t, and the off_t and daddr_t
 *   casts int64_t;
 * - kernel-only content is removed: struct fsck_cmd and its control
 *   numbers, struct fsrecovery, struct fs_summary_info and its accessors,
 *   the ACTIVE and BX_ macros, the journal record structures, the
 *   suspension requests, lbn_level(), lbn_offset(), freespace(), blksize(),
 *   SBLOCKSEARCH, the UFS_ superblock-read flags, which a parse mode
 *   replaces, cg_chkmagic() and the cg_ map accessors, which lay a pointer
 *   over the header bytes;
 * - what no imported or project code uses is removed: cgdata(), cgmeta(),
 *   DEFAULTOPT, FS_OPTSPACE, BLK_NOCOPY, BLK_SNAP, SUJ_MIN, SUJ_FILE,
 *   PRINT_UFS_BUF_XFLAGS and the names of the reserved flags from
 *   FS_INDEXDIRS to FS_COOLOPT6, which fsimg refuses as any unknown flag;
 *   the explanatory comments of the removed parts and of the members of
 *   struct fs are shortened or removed.
 */

#ifndef FSIMG_UFS_FREEBSD_FS_H
#define FSIMG_UFS_FREEBSD_FS_H

#include <stdint.h>

/* Format constants in place of host parameters. */
#define	UFS_DEV_BSIZE	512		/* DEV_BSIZE: the 512-byte unit */
#define	UFS_MAXBSIZE	65536		/* MAXBSIZE: largest block size */
#define	UFS_MAXPHYS	(1024 * 1024)	/* maxphys of a 64-bit FreeBSD host */

#undef	NBBY
#undef	howmany
#undef	roundup
#undef	powerof2
#define	NBBY	8			/* bits per byte */
#define	howmany(x, y)	(((x) + ((y) - 1)) / (y))
#define	roundup(x, y)	((((x) + ((y) - 1)) / (y)) * (y))
#define	powerof2(x)	((((x) - 1) & (x)) == 0)

/* From <ufs/ufs/dinode.h>. */
typedef int32_t	ufs1_daddr_t;
typedef int64_t	ufs2_daddr_t;
typedef int64_t	ufs_time_t;
#define	UFS_NDADDR	12		/* Direct addresses in inode. */
#define	UFS_NIADDR	3		/* Indirect addresses in inode. */
#define	UFS1_DINODE_BYTES	128	/* sizeof(struct ufs1_dinode) */
#define	UFS2_DINODE_BYTES	256	/* sizeof(struct ufs2_dinode) */

/* On-disk sizes of the structures below. */
#define	UFS_SBLOCK_BYTES	1376	/* sizeof(struct fs) */
#define	UFS_CG_BYTES		168	/* sizeof(struct cg) */
#define	UFS_CSUM_BYTES		16	/* sizeof(struct csum) */

/*
 * Each disk drive contains some number of filesystems.
 * A filesystem consists of a number of cylinder groups.
 * Each cylinder group has inodes and data.
 *
 * A filesystem is described by its super-block, which in turn
 * describes the cylinder groups.  The super-block is critical
 * data and is replicated in each cylinder group to protect against
 * catastrophic loss.
 *
 * For filesystem fs, the offsets of the various blocks of interest
 * are given in the super block as:
 *	[fs->fs_sblkno]		Super-block
 *	[fs->fs_cblkno]		Cylinder group block
 *	[fs->fs_iblkno]		Inode blocks
 *	[fs->fs_dblkno]		Data blocks
 * The beginning of cylinder group cg in fs, is given by
 * the ``cgbase(fs, cg)'' macro.
 */
#define	SBLOCK_FLOPPY	     0
#define	SBLOCK_UFS1	  8192
#define	SBLOCK_UFS2	 65536
#define	SBLOCK_PIGGY	262144
#define	SBLOCKSIZE	  8192

/*
 * The maximum number of fragments in a block.
 */
#define	MAXFRAG 	8

/*
 * MINBSIZE is the smallest allowable block size.
 */
#define	MINBSIZE	4096

/*
 * The path name on which the filesystem is mounted is maintained
 * in fs_fsmnt. MAXMNTLEN defines the amount of space allocated in
 * the super block for this name.
 */
#define	MAXMNTLEN	468

/*
 * The volume name for this filesystem is maintained in fs_volname.
 * MAXVOLLEN defines the length of the buffer allocated.
 */
#define	MAXVOLLEN	32

/*
 * The bytes of in-core pointers, fs_ocsp and fs_si in the original.
 */
#define	FS_INCORE_BYTES	128

/*
 * The maximum number of blocks in a cluster summary.
 */
#define	FS_MAXCONTIG	16

/*
 * Defaults for fs_avgfilesize and fs_avgfpdir.
 */
#define	AVFILESIZ	16384	/* expected average file size */
#define	AFPDIR		64	/* expected number of files per directory */

/*
 * MINFREE gives the minimum acceptable percentage of file system
 * blocks which may be free. FS_OPTTIME is the optimization preference
 * newfs selects by default, and MINCYLGRPS the fewest cylinder groups its
 * packing aims for.
 */
#define	MINFREE		8
#define	FS_OPTTIME	0	/* minimize allocation time */
#define	MINCYLGRPS	4

/*
 * The maximum number of snapshot nodes that can be associated
 * with each filesystem.
 */
#define	FSMAXSNAP 20

/*
 * Per cylinder group information; summarized in blocks allocated
 * from first cylinder group data blocks.
 */
struct csum {
	int32_t	cs_ndir;		/* number of directories */
	int32_t	cs_nbfree;		/* number of free blocks */
	int32_t	cs_nifree;		/* number of free inodes */
	int32_t	cs_nffree;		/* number of free frags */
};
struct csum_total {
	int64_t	cs_ndir;		/* number of directories */
	int64_t	cs_nbfree;		/* number of free blocks */
	int64_t	cs_nifree;		/* number of free inodes */
	int64_t	cs_nffree;		/* number of free frags */
	int64_t	cs_numclusters;		/* number of free clusters */
	int64_t	cs_spare[3];		/* future expansion */
};

/*
 * Super block for an FFS filesystem.
 */
struct fs {
	int32_t	 fs_firstfield;		/* historic filesystem linked list, */
	int32_t	 fs_unused_1;		/*     used for incore super blocks */
	int32_t	 fs_sblkno;		/* offset of super-block in filesys */
	int32_t	 fs_cblkno;		/* offset of cyl-block in filesys */
	int32_t	 fs_iblkno;		/* offset of inode-blocks in filesys */
	int32_t	 fs_dblkno;		/* offset of first data after cg */
	int32_t	 fs_old_cgoffset;	/* cylinder group offset in cylinder */
	int32_t	 fs_old_cgmask;		/* used to calc mod fs_ntrak */
	int32_t  fs_old_time;		/* last time written */
	int32_t	 fs_old_size;		/* number of blocks in fs */
	int32_t	 fs_old_dsize;		/* number of data blocks in fs */
	uint32_t fs_ncg;		/* number of cylinder groups */
	int32_t	 fs_bsize;		/* size of basic blocks in fs */
	int32_t	 fs_fsize;		/* size of frag blocks in fs */
	int32_t	 fs_frag;		/* number of frags in a block in fs */
	int32_t	 fs_minfree;		/* minimum percentage of free blocks */
	int32_t	 fs_old_rotdelay;	/* num of ms for optimal next block */
	int32_t	 fs_old_rps;		/* disk revolutions per second */
	int32_t	 fs_bmask;		/* ``blkoff'' calc of blk offsets */
	int32_t	 fs_fmask;		/* ``fragoff'' calc of frag offsets */
	int32_t	 fs_bshift;		/* ``lblkno'' calc of logical blkno */
	int32_t	 fs_fshift;		/* ``numfrags'' calc number of frags */
	int32_t	 fs_maxcontig;		/* max number of contiguous blks */
	int32_t	 fs_maxbpg;		/* max number of blks per cyl group */
	int32_t	 fs_fragshift;		/* block to frag shift */
	int32_t	 fs_fsbtodb;		/* fsbtodb and dbtofsb shift constant */
	int32_t	 fs_sbsize;		/* actual size of super block */
	int32_t	 fs_spare1[2];		/* old fs_csmask */
					/* old fs_csshift */
	int32_t	 fs_nindir;		/* value of NINDIR */
	uint32_t fs_inopb;		/* value of INOPB */
	int32_t	 fs_old_nspf;		/* value of NSPF */
	int32_t	 fs_optim;		/* optimization preference, see below */
	int32_t	 fs_old_npsect;		/* # sectors/track including spares */
	int32_t	 fs_old_interleave;	/* hardware sector interleave */
	int32_t	 fs_old_trackskew;	/* sector 0 skew, per track */
	int32_t	 fs_id[2];		/* unique filesystem id */
	int32_t	 fs_old_csaddr;		/* blk addr of cyl grp summary area */
	int32_t	 fs_cssize;		/* size of cyl grp summary area */
	int32_t	 fs_cgsize;		/* cylinder group size */
	int32_t	 fs_spare2;		/* old fs_ntrak */
	int32_t	 fs_old_nsect;		/* sectors per track */
	int32_t  fs_old_spc;		/* sectors per cylinder */
	int32_t	 fs_old_ncyl;		/* cylinders in filesystem */
	int32_t	 fs_old_cpg;		/* cylinders per group */
	uint32_t fs_ipg;		/* inodes per group */
	int32_t	 fs_fpg;		/* blocks per group * fs_frag */
	struct	csum fs_old_cstotal;	/* cylinder summary information */
	int8_t   fs_fmod;		/* super block modified flag */
	int8_t   fs_clean;		/* filesystem is clean flag */
	int8_t 	 fs_ronly;		/* mounted read-only flag */
	uint8_t  fs_old_flags;		/* old FS_ flags */
	uint8_t	 fs_fsmnt[MAXMNTLEN];	/* name mounted on */
	uint8_t	 fs_volname[MAXVOLLEN];	/* volume name */
	uint64_t fs_swuid;		/* system-wide uid */
	int32_t  fs_pad;		/* due to alignment of fs_swuid */
	int32_t	 fs_cgrotor;		/* last cg searched */
	uint8_t	 fs_incore[FS_INCORE_BYTES]; /* in-core pointers; not used */
	int32_t	 fs_old_cpc;		/* cyl per cycle in postbl */
	int32_t	 fs_maxbsize;		/* maximum blocking factor permitted */
	int64_t	 fs_unrefs;		/* number of unreferenced inodes */
	int64_t  fs_providersize;	/* size of underlying GEOM provider */
	int64_t	 fs_metaspace;		/* size of area reserved for metadata */
	uint64_t fs_save_maxfilesize;	/* save old UFS1 maxfilesize */
	int64_t	 fs_sparecon64[12];	/* old rotation block list head */
	int64_t	 fs_sblockactualloc;	/* byte offset of this superblock */
	int64_t	 fs_sblockloc;		/* byte offset of standard superblock */
	struct	csum_total fs_cstotal;	/* (u) cylinder summary information */
	ufs_time_t fs_time;		/* last time written */
	int64_t	 fs_size;		/* number of blocks in fs */
	int64_t	 fs_dsize;		/* number of data blocks in fs */
	ufs2_daddr_t fs_csaddr;		/* blk addr of cyl grp summary area */
	int64_t	 fs_pendingblocks;	/* (u) blocks being freed */
	uint32_t fs_pendinginodes;	/* (u) inodes being freed */
	uint32_t fs_snapinum[FSMAXSNAP];/* list of snapshot inode numbers */
	uint32_t fs_avgfilesize;	/* expected average file size */
	uint32_t fs_avgfpdir;		/* expected # of files per directory */
	uint32_t fs_available_spare;	/* old scratch space */
	ufs_time_t fs_mtime;		/* Last mount or fsck time. */
	int32_t  fs_sujfree;		/* SUJ free list */
	int32_t	 fs_sparecon32[21];	/* reserved for future constants */
	uint32_t fs_ckhash;		/* if CK_SUPERBLOCK, its check-hash */
	uint32_t fs_metackhash;	/* metadata check-hash, see CK_ below */
	int32_t  fs_flags;		/* see FS_ flags below */
	int32_t	 fs_contigsumsize;	/* size of cluster summary array */
	int32_t	 fs_maxsymlinklen;	/* max length of an internal symlink */
	int32_t	 fs_old_inodefmt;	/* format of on-disk inodes */
	uint64_t fs_maxfilesize;	/* maximum representable file size */
	int64_t	 fs_qbmask;		/* ~fs_bmask for use with 64-bit size */
	int64_t	 fs_qfmask;		/* ~fs_fmask for use with 64-bit size */
	int32_t	 fs_state;		/* validate fs_clean field */
	int32_t	 fs_old_postblformat;	/* format of positional layout tables */
	int32_t	 fs_old_nrpos;		/* number of rotational positions */
	int32_t	 fs_spare5[2];		/* old fs_postbloff */
					/* old fs_rotbloff */
	int32_t	 fs_magic;		/* magic number */
};

/*
 * Filesystem identification
 */
#define	FS_UFS1_MAGIC	0x011954	/* UFS1 fast filesystem magic number */
#define	FS_UFS2_MAGIC	0x19540119	/* UFS2 fast filesystem magic number */
#define	FS_BAD_MAGIC	0x19960408	/* UFS incomplete newfs magic number */
#define	FS_42INODEFMT	-1		/* 4.2BSD inode format */
#define	FS_44INODEFMT	2		/* 4.4BSD inode format */

/*
 * Filesystem flags.
 */
#define	FS_UNCLEAN	0x00000001 /* filesystem not clean at mount */
#define	FS_DOSOFTDEP	0x00000002 /* filesystem using soft dependencies */
#define	FS_NEEDSFSCK	0x00000004 /* filesystem needs sync fsck before mount */
#define	FS_SUJ       	0x00000008 /* Filesystem using softupdate journal */
#define	FS_ACLS		0x00000010 /* file system has POSIX.1e ACLs enabled */
#define	FS_MULTILABEL	0x00000020 /* file system is MAC multi-label */
#define	FS_GJOURNAL	0x00000040 /* gjournaled file system */
#define	FS_FLAGS_UPDATED 0x0000080 /* flags have been moved to new location */
#define	FS_NFS4ACLS	0x00000100 /* file system has NFSv4 ACLs enabled */
#define	FS_METACKHASH	0x00000200 /* kernel supports metadata check hashes */
#define	FS_TRIM		0x00000400 /* issue BIO_DELETE for deleted blocks */
#define	FS_SUPPORTED	0x00FFFFFF /* supported flags, others cleared at mount*/

/*
 * The fs_metackhash field indicates the types of metadata check-hash
 * that are maintained for a filesystem.
 */
#define	CK_SUPERBLOCK	0x0001	/* the superblock */
#define	CK_CYLGRP	0x0002	/* the cylinder groups */
#define	CK_INODE	0x0004	/* inodes */
#define	CK_INDIR	0x0008	/* indirect blocks */
#define	CK_DIR		0x0010	/* directory contents */
#define	CK_SUPPORTED	0x0007	/* supported flags, others cleared at mount */

/*
 * Cylinder group block for a filesystem.
 */
#define	CG_MAGIC	0x090255
struct cg {
	int32_t	 cg_firstfield;		/* historic cyl groups linked list */
	int32_t	 cg_magic;		/* magic number */
	int32_t  cg_old_time;		/* time last written */
	uint32_t cg_cgx;		/* we are the cgx'th cylinder group */
	int16_t	 cg_old_ncyl;		/* number of cyl's this cg */
	int16_t  cg_old_niblk;		/* number of inode blocks this cg */
	uint32_t cg_ndblk;		/* number of data blocks this cg */
	struct	 csum cg_cs;		/* cylinder summary information */
	uint32_t cg_rotor;		/* position of last used block */
	uint32_t cg_frotor;		/* position of last used frag */
	uint32_t cg_irotor;		/* position of last used inode */
	uint32_t cg_frsum[MAXFRAG];	/* counts of available frags */
	int32_t	 cg_old_btotoff;	/* (int32) block totals per cylinder */
	int32_t	 cg_old_boff;		/* (uint16) free block positions */
	uint32_t cg_iusedoff;		/* (uint8) used inode map */
	uint32_t cg_freeoff;		/* (uint8) free block map */
	uint32_t cg_nextfreeoff;	/* (uint8) next available space */
	uint32_t cg_clustersumoff;	/* (uint32) counts of avail clusters */
	uint32_t cg_clusteroff;		/* (uint8) free cluster map */
	uint32_t cg_nclusterblks;	/* number of clusters this cg */
	uint32_t cg_niblk;		/* number of inode blocks this cg */
	uint32_t cg_initediblk;		/* last initialized inode */
	uint32_t cg_unrefs;		/* number of unreferenced inodes */
	int32_t	 cg_sparecon32[1];	/* reserved for future use */
	uint32_t cg_ckhash;		/* check-hash of this cg */
	ufs_time_t cg_time;		/* time last written */
	int64_t	 cg_sparecon64[3];	/* reserved for future use */
	/* actually longer - space used for cylinder group maps */
};

/*
 * Turn filesystem block numbers into disk block addresses.
 */
#define	fsbtodb(fs, b)	((int64_t)(b) << (fs)->fs_fsbtodb)
#define	dbtofsb(fs, b)	((b) >> (fs)->fs_fsbtodb)

/*
 * Cylinder group macros to locate things in cylinder groups.
 * They calc filesystem addresses of cylinder group data structures.
 */
#define	cgbase(fs, c)	(((ufs2_daddr_t)(fs)->fs_fpg) * (c))
#define	cgdmin(fs, c)	(cgstart(fs, c) + (fs)->fs_dblkno)	/* 1st data */
#define	cgimin(fs, c)	(cgstart(fs, c) + (fs)->fs_iblkno)	/* inode blk */
#define	cgsblock(fs, c)	(cgstart(fs, c) + (fs)->fs_sblkno)	/* super blk */
#define	cgtod(fs, c)	(cgstart(fs, c) + (fs)->fs_cblkno)	/* cg block */
#define	cgstart(fs, c)							\
       ((fs)->fs_magic == FS_UFS2_MAGIC ? cgbase(fs, c) :		\
       (cgbase(fs, c) + (fs)->fs_old_cgoffset * ((c) & ~((fs)->fs_old_cgmask))))

/*
 * Macros for handling inode numbers:
 *     inode number to filesystem block offset.
 *     inode number to cylinder group number.
 *     inode number to filesystem block address.
 */
#define	ino_to_cg(fs, x)	(((uint64_t)(x)) / (fs)->fs_ipg)
#define	ino_to_fsba(fs, x)						\
	((ufs2_daddr_t)(cgimin(fs, ino_to_cg(fs, (uint64_t)(x))) +	\
	    (blkstofrags((fs), ((((uint64_t)(x)) % (fs)->fs_ipg) / INOPB(fs))))))
#define	ino_to_fsbo(fs, x)	(((uint64_t)(x)) % INOPB(fs))

/*
 * Give cylinder group number for a filesystem block.
 * Give cylinder group block number for a filesystem block.
 */
#define	dtog(fs, d)	((d) / (fs)->fs_fpg)
#define	dtogd(fs, d)	((d) % (fs)->fs_fpg)

/*
 * Extract the bits for a block from a map.
 * Compute the cylinder and rotational position of a cyl block addr.
 */
#define	blkmap(fs, map, loc) \
    (((map)[(loc) / NBBY] >> ((loc) % NBBY)) & (0xff >> (NBBY - (fs)->fs_frag)))

/*
 * The following macros optimize certain frequently calculated
 * quantities by using shifts and masks in place of divisions
 * modulos and multiplications.
 */
#define	blkoff(fs, loc)		/* calculates (loc % fs->fs_bsize) */ \
	((loc) & (fs)->fs_qbmask)
#define	fragoff(fs, loc)	/* calculates (loc % fs->fs_fsize) */ \
	((loc) & (fs)->fs_qfmask)
#define	lfragtosize(fs, frag)	/* calculates ((off_t)frag * fs->fs_fsize) */ \
	(((int64_t)(frag)) << (fs)->fs_fshift)
#define	lblktosize(fs, blk)	/* calculates ((off_t)blk * fs->fs_bsize) */ \
	(((int64_t)(blk)) << (fs)->fs_bshift)
/* Use this only when `blk' is known to be small, e.g., < UFS_NDADDR. */
#define	smalllblktosize(fs, blk)    /* calculates (blk * fs->fs_bsize) */ \
	((blk) << (fs)->fs_bshift)
#define	lblkno(fs, loc)		/* calculates (loc / fs->fs_bsize) */ \
	((loc) >> (fs)->fs_bshift)
#define	numfrags(fs, loc)	/* calculates (loc / fs->fs_fsize) */ \
	((loc) >> (fs)->fs_fshift)
#define	blkroundup(fs, size)	/* calculates roundup(size, fs->fs_bsize) */ \
	(((size) + (fs)->fs_qbmask) & (fs)->fs_bmask)
#define	fragroundup(fs, size)	/* calculates roundup(size, fs->fs_fsize) */ \
	(((size) + (fs)->fs_qfmask) & (fs)->fs_fmask)
#define	fragstoblks(fs, frags)	/* calculates (frags / fs->fs_frag) */ \
	((frags) >> (fs)->fs_fragshift)
#define	blkstofrags(fs, blks)	/* calculates (blks * fs->fs_frag) */ \
	((blks) << (fs)->fs_fragshift)
#define	fragnum(fs, fsb)	/* calculates (fsb % fs->fs_frag) */ \
	((fsb) & ((fs)->fs_frag - 1))
#define	blknum(fs, fsb)		/* calculates rounddown(fsb, fs->fs_frag) */ \
	((fsb) &~ ((fs)->fs_frag - 1))

/*
 * Determining the size of a file block in the filesystem.
 */
#define	sblksize(fs, size, lbn) \
	(((lbn) >= UFS_NDADDR || (size) >= ((lbn) + 1) << (fs)->fs_bshift) \
	  ? (fs)->fs_bsize \
	  : (fragroundup(fs, blkoff(fs, (size)))))

/*
 * Number of indirects in a filesystem block.
 */
#define	NINDIR(fs)	((fs)->fs_nindir)

/*
 * Number of inodes in a secondary storage block/fragment.
 */
#define	INOPB(fs)	((fs)->fs_inopb)
#define	INOPF(fs)	((fs)->fs_inopb >> (fs)->fs_fragshift)

#endif /* !FSIMG_UFS_FREEBSD_FS_H */
