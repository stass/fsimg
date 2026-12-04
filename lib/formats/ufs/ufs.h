/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_UFS_H
#define FSIMG_UFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freebsd/import.h"
#include "fsimg.h"

/*
 * UFS1 and UFS2, the Berkeley Fast File System. Every integer is
 * little-endian. The superblock, the cylinder groups and the geometry each
 * have one pure module here (super.c, group.c, geometry.c) that takes bytes
 * or decoded values and performs no I/O. The decoded superblock is the
 * imported struct fs, which only codec.c and those modules define; every
 * other file holds it through ufs_geometry_t.
 */

/* The superblock. Offsets are from the superblock's first byte. */
#define	UFS_SUPER_BYTES			1376u
#define	UFS_SUPER_AREA_BYTES		8192u	/* the most fs_sbsize can be */
#define	UFS_SUPER_OLD_FLAGS_OFFSET	211u
#define	UFS_SUPER_NETBSD_LOG_OFFSET	864u
#define	UFS_SUPER_NETBSD_QUOTA_OFFSET	904u
#define	UFS_SUPER_CLAIM_OFFSET		1000u
#define	UFS_SUPER_CKHASH_OFFSET		1304u
#define	UFS_SUPER_MAGIC_OFFSET		1372u

/* The locations the probe examines, in its order, and its prefix. */
#define	UFS_SUPER_AT_UFS2		UINT64_C(65536)
#define	UFS_SUPER_AT_UFS1		UINT64_C(8192)
#define	UFS_SUPER_AT_FLOPPY		UINT64_C(0)
#define	UFS_PROBE_BYTES			(65536u + UFS_SUPER_BYTES)

/* Apple UFS's disk label, at a volume byte inside the probe prefix. */
#define	UFS_APPLE_LABEL_OFFSET		7168u
#define	UFS_APPLE_LABEL_MAGIC		UINT32_C(0x4c41424c)	/* "LABL" */

/* The cylinder group header. Offsets are from the header block's start. */
#define	UFS_CG_HEADER_BYTES		168u
#define	UFS_CG_CKHASH_OFFSET		132u

/* The UFS2 inode's check hash. */
#define	UFS2_INODE_BYTES		256u
#define	UFS2_INODE_CKHASH_OFFSET	244u

/* The check hashes fsimg verifies, the bits of ufs_features_t.ckhash. */
#define	UFS_CKHASH_SUPER		UINT32_C(0x01)
#define	UFS_CKHASH_GROUP		UINT32_C(0x02)
#define	UFS_CKHASH_INODE		UINT32_C(0x04)

/* The most snapshots a volume records. */
#define	UFS_SNAPSHOTS_MAX		20u

/* The largest directory size fsck_ffs accepts. */
#define	UFS_DIR_SIZE_MAX		UINT64_C(0x7fffffff)

typedef enum ufs_version {
	UFS_VERSION_1 = 1,
	UFS_VERSION_2 = 2
} ufs_version_t;

/*
 * The five quantities the driver keeps apart. Conversions between them
 * exist only in geometry.c.
 */
typedef uint64_t ufs_frag_t;	/* fragment address: fragments from volume byte 0 */
typedef uint64_t ufs_lblk_t;	/* logical block number in an inode's content */
typedef uint64_t ufs_ino_t;	/* inode number */
typedef uint64_t ufs_foff_t;	/* logical byte offset in an inode's content */
typedef uint64_t ufs_voff_t;	/* physical byte offset in the volume */

/*
 * A standing superblock candidate. status is FSIMG_OK for a UFS1 or UFS2
 * magic in this host-independent little-endian form; a recognized magic
 * fsimg refuses carries FSIMG_EUNSUPPORTED or FSIMG_ECORRUPT and the
 * refusal's text. version is the version the magic names, and 0 for the
 * unfinished-newfs magic, which names none.
 */
typedef struct ufs_candidate {
	const char	*refusal;
	uint64_t	 location;	/* volume byte the superblock was found at */
	int64_t		 claim;		/* the location it claims as its home */
	fsimg_status_t	 status;
	unsigned	 version;
} ufs_candidate_t;

/*
 * What ufs_super_parse() is asked to parse: the superblock's bytes as read
 * from location, at least UFS_SUPER_BYTES and normally UFS_SUPER_AREA_BYTES
 * of them, and the mode with the inputs only it uses.
 */
typedef struct ufs_super_request {
	const unsigned char	*bytes;
	size_t			 length;
	uint64_t		 location;
	ufs_super_mode_t	 mode;
	ufs_version_t		 assumed;	/* ASSUMED: the named version */
	int64_t			 primary_claim;	/* COPY: the primary's claim */
	bool			 apple_label;	/* not COPY: the volume has one */
} ufs_super_request_t;

typedef enum ufs_journal {
	UFS_JOURNAL_NONE,
	UFS_JOURNAL_SOFT_UPDATES	/* flag 0x008; gjournal is refused */
} ufs_journal_t;

/*
 * The feature decision of a parsed superblock. ckhash holds the
 * UFS_CKHASH_ bits of the check hashes the volume keeps and fsimg verifies,
 * only when flag 0x200 enables fs_metackhash; ckhash_unknown says another
 * hash bit is set, which fsimg cannot check. findings holds the
 * UFS_FINDING_ bits of the non-critical fields the validation replaced. The
 * assumed-identity bits say which identity check failed in ASSUMED mode.
 */
typedef struct ufs_features {
	uint32_t	 snapinum[UFS_SNAPSHOTS_MAX];	/* snapshot inode numbers; 0 unused */
	uint32_t	 ckhash;
	uint32_t	 findings;
	ufs_journal_t	 journal;
	ufs_version_t	 version;
	bool		 assumed_claim_failed;
	bool		 assumed_magic_failed;
	bool		 ckhash_unknown;
	bool		 clean;
	bool		 journal_unreplayed;
} ufs_features_t;

/* A cylinder group's map offsets, the same in every group of a volume. */
typedef struct ufs_cg_layout {
	uint32_t	 btotoff;	/* UFS1 only; 0 on UFS2 */
	uint32_t	 boff;		/* UFS1 only; 0 on UFS2 */
	uint32_t	 iusedoff;
	uint32_t	 freeoff;
	uint32_t	 nextfreeoff;
	uint32_t	 clustersumoff;	/* 0 without a cluster summary */
	uint32_t	 clusteroff;	/* 0 without a cluster summary */
} ufs_cg_layout_t;

/*
 * The geometry of an opened volume, immutable after ufs_geometry_init().
 * sb is the validated superblock, owned by whoever owns the geometry, and
 * must outlive it. The sizes are the superblock's, proved by the
 * validation, in the widths the driver computes with.
 */
typedef struct ufs_geometry {
	const struct fs	*sb;
	ufs_cg_layout_t	 cg;
	uint64_t	 fs_size;	/* fragments in the volume */
	uint64_t	 volume_bytes;	/* fs_size * fsize */
	uint64_t	 inodes;	/* ncg * ipg: every inode number is below */
	uint64_t	 max_file_size;	/* the file-size limit */
	uint32_t	 bsize;
	uint32_t	 fsize;
	uint32_t	 frag;
	uint32_t	 bshift;
	uint32_t	 fshift;
	uint32_t	 ncg;
	uint32_t	 fpg;
	uint32_t	 ipg;
	uint32_t	 inopb;
	uint32_t	 inode_size;
	uint32_t	 nindir;
	uint32_t	 cgsize;
	ufs_version_t	 version;
} ufs_geometry_t;

/* A checked cylinder group header's fields. */
typedef struct ufs_group {
	uint32_t	 index;
	uint32_t	 frags;		/* cg_ndblk */
	uint32_t	 initialized;	/* inodes reading may load: ipg on UFS1 */
	uint32_t	 initediblk;	/* the stored cg_initediblk */
	int32_t		 ndir;
	int32_t		 nbfree;
	int32_t		 nifree;
	int32_t		 nffree;
} ufs_group_t;

/* A proved fragment run: what a block pointer names. */
typedef struct ufs_run {
	ufs_frag_t	 addr;
	uint32_t	 frags;
} ufs_run_t;

/* codec.c */
extern const size_t ufs_super_struct_bytes;
void		ufs_super_decode(const unsigned char *, struct fs *);
void		ufs_cg_decode(const unsigned char *, struct cg *);
bool		ufs_super_hash(const unsigned char *, size_t, uint32_t *);
bool		ufs_cg_hash(const unsigned char *, size_t, uint32_t *);
bool		ufs_inode_hash(const unsigned char *, uint32_t *);

/* super.c */
bool		ufs_super_candidate(const unsigned char *, size_t,
		    ufs_candidate_t *);
uint64_t	ufs_super_assumed_location(const unsigned char *, size_t,
		    ufs_version_t);
bool		ufs_super_apple_label(const unsigned char *, size_t);
fsimg_status_t	ufs_super_parse(const ufs_super_request_t *, struct fs *,
		    ufs_features_t *, const char **);

/* geometry.c */
fsimg_status_t	ufs_geometry_init(ufs_geometry_t *, const struct fs *,
		    const char **);
ufs_frag_t	ufs_group_base(const ufs_geometry_t *, uint32_t);
ufs_frag_t	ufs_group_sblock(const ufs_geometry_t *, uint32_t);
ufs_frag_t	ufs_group_header(const ufs_geometry_t *, uint32_t);
ufs_frag_t	ufs_group_inodes(const ufs_geometry_t *, uint32_t);
ufs_frag_t	ufs_group_data(const ufs_geometry_t *, uint32_t);
uint32_t	ufs_group_frags(const ufs_geometry_t *, uint32_t);
void		ufs_summary_range(const ufs_geometry_t *, ufs_frag_t *,
		    uint64_t *);
bool		ufs_frag_offset(const ufs_geometry_t *, ufs_frag_t,
		    ufs_voff_t *);
fsimg_status_t	ufs_inode_locate(const ufs_geometry_t *, ufs_ino_t,
		    ufs_voff_t *, const char **);
uint32_t	ufs_inode_group(const ufs_geometry_t *, ufs_ino_t);
uint32_t	ufs_inode_index(const ufs_geometry_t *, ufs_ino_t);
fsimg_status_t	ufs_run_check(const ufs_geometry_t *, int64_t, uint32_t,
		    ufs_run_t *, const char **);
ufs_lblk_t	ufs_lblk_of(const ufs_geometry_t *, ufs_foff_t);
bool		ufs_lblk_offset(const ufs_geometry_t *, ufs_lblk_t,
		    ufs_foff_t *);
uint32_t	ufs_block_frags(const ufs_geometry_t *, uint64_t, ufs_lblk_t);

/* group.c */
fsimg_status_t	ufs_group_layout(const struct fs *, ufs_cg_layout_t *,
		    const char **);
fsimg_status_t	ufs_group_check(const ufs_geometry_t *, uint32_t,
		    const unsigned char *, size_t, uint32_t, ufs_group_t *,
		    const char **);

#endif /* !FSIMG_UFS_H */
