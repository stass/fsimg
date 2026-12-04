/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_TEST_UFS_GEN_H
#define FSIMG_TEST_UFS_GEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Independent little-endian UFS fixtures, encoded from design-ufs.md and
 * FreeBSD's sys/ufs/ffs/fs.h and sys/ufs/ufs/dinode.h field layouts. No
 * reader headers, codecs, allocation helpers or checksum routines are used.
 * This is a bounded test builder: invalid descriptions or exhausted space
 * fail a CHECK, rather than returning a partially constructed image.
 */
typedef struct ufs_gen_time {
	int64_t		 seconds;
	uint32_t	 nanoseconds;
} ufs_gen_time_t;

typedef struct ufs_gen_entry {
	const char	*path;		/* absolute; parents precede children */
	const void	*data;		/* size bytes, NULL means zero bytes */
	const void	*xattrs;	/* UFS2 framed attribute bytes */
	const char	*link_to;	/* earlier non-directory path: hard link */
	uint64_t	 size;		/* ignored for directories and hard links */
	bool		 zero_blocks_are_holes;
	uint64_t	 device;		/* raw FreeBSD device number */
	uint32_t	 xattr_size;	/* at most two blocks; zero on UFS1 */
	uint32_t	 uid;
	uint32_t	 gid;
	uint16_t	 mode;		/* on-disk type and permission bits */
	ufs_gen_time_t	 accessed;
	ufs_gen_time_t	 modified;
	ufs_gen_time_t	 changed;
	ufs_gen_time_t	 created;	/* UFS2 only */
} ufs_gen_entry_t;

typedef unsigned char (*ufs_gen_byte_t)(void *, size_t, uint64_t);

typedef struct ufs_gen_image {
	unsigned char	*bytes;
	size_t		 length;
} ufs_gen_image_t;

/*
 * entries[0] is the root ("/", mode 0040755). Other paths are unique,
 * components are 1..255 bytes, and hard links name an earlier entry.
 * Modes accept regular files, directories, symbolic links, FIFOs, devices
 * and sockets. Links supply their target as data and size, without a NUL.
 * A byte callback, if supplied, replaces data for regular files; its index
 * is the entry's index in entries. It can supply DATA/ZERO/DATA ranges.
 * zero_blocks_are_holes leaves wholly zero regular-file blocks unallocated,
 * including their unused indirect paths. The final block stays allocated,
 * as UFS requires; without the flag all zero blocks are allocated.
 *
 * UFS2 xattrs supplies xattr_size framed bytes, at most two blocks; the
 * generator allocates its fragments and includes them in di_blocks.
 *
 * version is 1 or 2. Each group is 4 MiB with 128 inodes, 4096-byte blocks
 * and 512-byte fragments. Increase groups for more content or inodes.
 * Direct, single and double indirect content is supported. All bytes,
 * including unused regions, are initialized. The caller owns image.bytes.
 */
void ufs_gen_build(ufs_gen_image_t *, unsigned, unsigned,
    const ufs_gen_entry_t *, size_t, ufs_gen_byte_t, void *);
/* One 256 KiB group for small fuzz seeds; the same inode and block layout. */
void ufs_gen_build_compact(ufs_gen_image_t *, unsigned,
    const ufs_gen_entry_t *, size_t, ufs_gen_byte_t, void *);
void ufs_gen_free(ufs_gen_image_t *);

#endif
