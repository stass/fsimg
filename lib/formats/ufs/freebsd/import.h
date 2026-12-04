/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_UFS_IMPORT_H
#define FSIMG_UFS_IMPORT_H

#include <stdbool.h>
#include <stdint.h>

#include "fsimg.h"

/*
 * The entry points of the code imported from FreeBSD in this directory.
 * Each works on decoded structures only: it performs no I/O, allocates
 * nothing and keeps no state. struct fs and struct cg are defined in fs.h,
 * which only codec.c and the pure modules include; every other file sees
 * them as incomplete types.
 */
struct cg;
struct fs;

/*
 * The three superblock parse modes, a closed set. PRIMARY parses the
 * standing candidate at open; ASSUMED parses the superblock an assumed
 * identity selects, after its magic and claimed location have been set to
 * the named version's; COPY parses a group's backup during verification.
 * The validation differs only for COPY, which does not check
 * fs_sblockactualloc, as a copy records its own place there.
 */
typedef enum ufs_super_mode {
	UFS_SUPER_PRIMARY,
	UFS_SUPER_ASSUMED,
	UFS_SUPER_COPY
} ufs_super_mode_t;

/*
 * The non-critical validation findings, one bit per field the validation
 * replaces with the value it expects instead of failing.
 */
#define	UFS_FINDING_OLD_INODEFMT	UINT32_C(0x0001)
#define	UFS_FINDING_OLD_ROTDELAY	UINT32_C(0x0002)
#define	UFS_FINDING_OLD_RPS		UINT32_C(0x0004)
#define	UFS_FINDING_OLD_NSPF		UINT32_C(0x0008)
#define	UFS_FINDING_OLD_INTERLEAVE	UINT32_C(0x0010)
#define	UFS_FINDING_OLD_TRACKSKEW	UINT32_C(0x0020)
#define	UFS_FINDING_OLD_CPC		UINT32_C(0x0040)
#define	UFS_FINDING_OLD_POSTBLFORMAT	UINT32_C(0x0080)
#define	UFS_FINDING_OLD_NSECT		UINT32_C(0x0100)
#define	UFS_FINDING_OLD_NPSECT		UINT32_C(0x0200)
#define	UFS_FINDING_METASPACE		UINT32_C(0x0400)
#define	UFS_FINDING_MINFREE		UINT32_C(0x0800)
#define	UFS_FINDING_MAXFILESIZE		UINT32_C(0x1000)
#define	UFS_FINDING_MAXCONTIG		UINT32_C(0x2000)

/* ffs_subr.c */
void		fsimg_ufs_oldfscompat_read(struct fs *, int64_t);
fsimg_status_t	fsimg_ufs_validate_sblock(struct fs *, ufs_super_mode_t,
		    uint32_t *, const char **);
void		fsimg_ufs_fragacct(const struct fs *, uint8_t, int32_t [],
		    int);
bool		fsimg_ufs_isblock(const struct fs *, const uint8_t *,
		    uint32_t);
bool		fsimg_ufs_isfreeblock(const struct fs *, const uint8_t *,
		    uint32_t);
void		fsimg_ufs_clrblock(const struct fs *, uint8_t *, uint32_t);
void		fsimg_ufs_setblock(const struct fs *, uint8_t *, uint32_t);
uint64_t	fsimg_ufs_cgsize(const struct fs *);

/* ffs_tables.c, used by fsimg_ufs_fragacct() alone. */
extern const int	 fsimg_ufs_around[9];
extern const int	 fsimg_ufs_inside[9];
extern const uint8_t	*const fsimg_ufs_fragtbl[];

/* mkfs.c */
fsimg_status_t	fsimg_ufs_cg_offsets(const struct fs *, struct cg *,
		    const char **);
void		fsimg_ufs_cg_clusters(const struct fs *, const uint8_t *,
		    uint32_t, int32_t *);
fsimg_status_t	fsimg_ufs_mkfs_geometry(struct fs *, int64_t, int32_t,
		    int32_t, int32_t *, int64_t *, const char **);

/* fsck_inode.c */
int		fsimg_ufs_chkrange(const struct fs *, int64_t, int);

#endif /* !FSIMG_UFS_IMPORT_H */
