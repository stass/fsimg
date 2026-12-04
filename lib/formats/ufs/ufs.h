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
#include "reader.h"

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
#define	UFS_CG_CS_OFFSET		24u	/* the group's struct csum */

/* A group's entry in the summary area: four 32-bit counts, as cg_cs. */
#define	UFS_CS_BYTES			16u

/* The UFS2 recovery record: five 32-bit words before byte 65536. */
#define	UFS_RECOVERY_BYTES		20u

/* The UFS2 inode's check hash. */
#define	UFS2_INODE_BYTES		256u
#define	UFS2_INODE_CKHASH_OFFSET	244u
#define	UFS1_INODE_BYTES		128u

/*
 * An inode's fifteen pointer words: twelve direct pointers, then the
 * single, double and triple indirect pointers. fs.h's UFS_NDADDR and
 * UFS_NIADDR, which geometry.c asserts these equal.
 */
#define	UFS_DIRECT_POINTERS		12u
#define	UFS_INDIRECT_LEVELS		3u
#define	UFS_INODE_POINTERS		15u

/* Mode type bits. */
#define	UFS_IFMT			0170000u
#define	UFS_IFIFO			0010000u
#define	UFS_IFCHR			0020000u
#define	UFS_IFDIR			0040000u
#define	UFS_IFBLK			0060000u
#define	UFS_IFREG			0100000u
#define	UFS_IFLNK			0120000u
#define	UFS_IFSOCK			0140000u

/* The root directory's inode number. */
#define	UFS_ROOT_INODE			2u

/* The file flag that marks a snapshot, SF_SNAPSHOT. */
#define	UFS_FLAG_SNAPSHOT		UINT32_C(0x00200000)

/* The most bytes an inline symbolic link's target can hold: 15 * 8. */
#define	UFS_INLINE_TARGET_MAX		120u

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
	uint32_t	 maxsymlinklen;	/* a link below this size is inline */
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

/*
 * What a group's maps say is in use, as the deriver is given it: the
 * allocated inodes the inode map marks, reserved ones excepted, and the
 * directories among them.
 */
typedef struct ufs_census {
	uint32_t	 inodes;
	uint32_t	 directories;
} ufs_census_t;

/*
 * A group's counts, or their sums over the volume: struct csum's four,
 * widened as fs_cstotal holds them.
 */
typedef struct ufs_counts {
	int64_t		 ndir;
	int64_t		 nbfree;
	int64_t		 nifree;
	int64_t		 nffree;
} ufs_counts_t;

/*
 * A forward cursor over sealed fragment claims, which verification's
 * pass 2 and the writer's group step share: run is the current claim,
 * valid while has_run. ufs_claims_open() seals the claims and reads the
 * first; each advance is one unit of the session's work.
 */
typedef struct ufs_claim_cursor {
	fsimg_session_t		*session;
	fsimg_owner_runs_t	*claims;
	fsimg_owner_run_t	 run;
	bool			 has_run;
} ufs_claim_cursor_t;

/* A proved fragment run: what a block pointer names. */
typedef struct ufs_run {
	ufs_frag_t	 addr;
	uint32_t	 frags;
} ufs_run_t;

/*
 * What an inode's fifteen pointer words hold, chosen once when it is
 * loaded: block addresses (a regular file, a directory, a mapped symbolic
 * link), an inline link's target, a device number, a snapshot's words, or
 * nothing (a FIFO or a socket). Only UFS_FORM_BLOCKS reaches the mapper.
 */
typedef enum ufs_form {
	UFS_FORM_NONE,
	UFS_FORM_BLOCKS,
	UFS_FORM_INLINE,
	UFS_FORM_DEVICE,
	UFS_FORM_SNAPSHOT
} ufs_form_t;

/* A stored time: seconds since 1970 and the stored nanoseconds. */
typedef struct ufs_stamp {
	int64_t		 sec;
	int32_t		 nsec;
} ufs_stamp_t;

/*
 * One decoded inode of either version. ufs_inode_decode() fills every
 * field but form and area from the stored bytes; ufs_inode_check() applies
 * the field rules, chooses the form and fills area in it: addr for
 * UFS_FORM_BLOCKS and UFS_FORM_SNAPSHOT (UFS1 words widened with their
 * sign), target for UFS_FORM_INLINE, whose length is size, device for
 * UFS_FORM_DEVICE, and nothing for UFS_FORM_NONE. created is the UFS2
 * birth time; has_created is false on UFS1. mode is the stored mode word,
 * type bits included.
 */
typedef struct ufs_inode {
	ufs_ino_t	 number;
	uint64_t	 size;
	uint64_t	 blocks;	/* in 512-byte units, as stored */
	ufs_stamp_t	 accessed;
	ufs_stamp_t	 modified;
	ufs_stamp_t	 changed;
	ufs_stamp_t	 created;
	int64_t		 ext_addr[2];	/* UFS2 attribute-area pointers */
	union {
		int64_t		 addr[UFS_INODE_POINTERS];
		unsigned char	 target[UFS_INLINE_TARGET_MAX];
		uint64_t	 device;
	} area;
	uint32_t	 uid;
	uint32_t	 gid;
	uint32_t	 flags;
	uint32_t	 ext_size;	/* UFS2 attribute-area bytes */
	uint32_t	 nlink;
	uint16_t	 mode;
	fsimg_entry_kind_t kind;
	ufs_form_t	 form;
	bool		 has_created;
} ufs_inode_t;

/*
 * What ufs_map() returns: blocks logical blocks from first, either a hole
 * or stored in the fragment run run, whose frags count the tail rule's
 * fragments of the last block. Every block of a run is proved by
 * ufs_run_check().
 */
typedef struct ufs_extent {
	ufs_lblk_t	 first;
	uint64_t	 blocks;
	ufs_run_t	 run;	/* zero for a hole */
	bool		 hole;
} ufs_extent_t;

/*
 * A reader window: one block-sized buffer charged to the context, keyed
 * by the fragment address of the bytes it holds. keyed is set only after
 * those bytes were read in full and passed their checks.
 */
typedef struct ufs_window {
	unsigned char	*bytes;
	ufs_frag_t	 key;
	bool		 keyed;
} ufs_window_t;

/*
 * Which of a directory's records names an inode: its own ".", its "..",
 * or any other name.
 */
typedef enum ufs_role {
	UFS_ROLE_DOT,
	UFS_ROLE_DOTDOT,
	UFS_ROLE_NAME
} ufs_role_t;

/*
 * A live directory record as prepare reports it to verification's sink,
 * once the entry rules reading applies have passed: the directory holding
 * it, the inode it names, its role and its stored type byte. terminated
 * says a NUL byte follows the name, which reading does not require.
 */
typedef struct ufs_reference {
	ufs_ino_t	 directory;
	ufs_ino_t	 inode;
	ufs_role_t	 role;
	uint8_t		 type;
	bool		 terminated;
} ufs_reference_t;

typedef fsimg_status_t (*ufs_sink_t)(void *arg,
    const ufs_reference_t *reference, fsimg_error_t *error);

/*
 * The reader's state, fixed at open but for the windows, the last group
 * consulted and the current entry. sb is the validated superblock geometry
 * points at. group holds the fields of the header in group_block, valid
 * while group_block is keyed. indirect[k] holds the indirect block at depth
 * k + 1 of the last descent. directory_block is the block prepare is
 * cutting into chunks; it has no key, since every prepare reads its blocks
 * afresh. current is the entry replay made current, and current_parent the
 * directory that listed it: the parent prepare checks ".." against when
 * current is a directory. sink, with sink_arg, is verification's one hook
 * in a reading path: prepare reports every live record to it; it is NULL
 * whenever verification's namespace walk is not running.
 */
typedef struct fsimg_ufs_reader {
	struct fs	*sb;
	ufs_geometry_t	 geometry;
	ufs_features_t	 features;
	ufs_group_t	 group;
	ufs_window_t	 group_block;
	ufs_window_t	 inode_block;
	ufs_window_t	 indirect[UFS_INDIRECT_LEVELS];
	unsigned char	*directory_block;
	ufs_inode_t	 current;
	ufs_ino_t	 current_parent;
	uint32_t	 snapshots;	/* entries of fs_snapinum before its first 0 */
	ufs_sink_t	 sink;
	void		*sink_arg;
} fsimg_ufs_reader_t;

/*
 * An inode's attribute area as its frame proved it: count runs, the
 * fragments of each of its blocks, the last fragment-rounded as a file's
 * tail is, holding bytes bytes in all. count is 0 when the inode has none.
 */
typedef struct ufs_xattr_area {
	ufs_run_t	 run[2];
	uint32_t	 count;
	uint32_t	 bytes;
} ufs_xattr_area_t;

/*
 * A run ufs_map_walk() reports: a data run, or, with indirect set, an
 * indirect block the walk entered.
 */
typedef fsimg_status_t (*ufs_visit_t)(fsimg_reader_t *reader, void *arg,
    const ufs_run_t *run, bool indirect, fsimg_error_t *error);

/* codec.c */
extern const size_t ufs_super_struct_bytes;
void		ufs_super_decode(const unsigned char *, struct fs *);
void		ufs_super_encode(const struct fs *, unsigned char *);
void		ufs_cg_decode(const unsigned char *, struct cg *);
void		ufs_cg_encode(const struct cg *, unsigned char *);
bool		ufs_super_hash(const unsigned char *, size_t, uint32_t *);
bool		ufs_cg_hash(const unsigned char *, size_t, uint32_t *);
bool		ufs_inode_hash(const unsigned char *, uint32_t *);
void		ufs_inode_decode(ufs_version_t, const unsigned char *,
		    ufs_inode_t *);
void		ufs_inode_area_decode(ufs_version_t, const unsigned char *,
		    ufs_inode_t *);
int64_t		ufs_pointer_load(ufs_version_t, const unsigned char *,
		    uint32_t);

/* super.c */
bool		ufs_super_candidate(const unsigned char *, size_t,
		    ufs_candidate_t *);
bool		ufs_super_candidate_at(const unsigned char *, size_t, uint64_t,
		    ufs_candidate_t *);
uint64_t	ufs_super_assumed_location(const unsigned char *, size_t,
		    ufs_version_t);
bool		ufs_super_apple_label(const unsigned char *, size_t);
fsimg_status_t	ufs_super_parse(const ufs_super_request_t *, struct fs *,
		    ufs_features_t *, const char **);
void		ufs_super_report(const struct fs *, const ufs_features_t *,
		    uint32_t, fsimg_volume_info_t *);
const char	*ufs_super_finding(uint32_t);
fsimg_status_t	ufs_super_copy_check(const struct fs *, const unsigned char *,
		    size_t, uint64_t, struct fs *, const char **);
bool		ufs_super_recovery_at(const struct fs *, ufs_voff_t *);
fsimg_status_t	ufs_super_recovery_check(const struct fs *,
		    const unsigned char *, const char **);
fsimg_status_t	ufs_super_totals_check(const struct fs *,
		    const ufs_counts_t *, const char **);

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
ufs_frag_t	ufs_inode_block(const ufs_geometry_t *, ufs_ino_t);
uint32_t	ufs_inode_slot(const ufs_geometry_t *, ufs_ino_t);
fsimg_status_t	ufs_run_check(const ufs_geometry_t *, int64_t, uint32_t,
		    ufs_run_t *, const char **);
ufs_lblk_t	ufs_lblk_of(const ufs_geometry_t *, ufs_foff_t);
bool		ufs_lblk_offset(const ufs_geometry_t *, ufs_lblk_t,
		    ufs_foff_t *);
uint32_t	ufs_block_frags(const ufs_geometry_t *, uint64_t, ufs_lblk_t);
uint64_t	ufs_sequence_length(const ufs_geometry_t *);
bool		ufs_sequence_address(const ufs_geometry_t *, uint64_t,
		    ufs_frag_t *, uint64_t *);

/* group.c */
fsimg_status_t	ufs_group_layout(const struct fs *, ufs_cg_layout_t *,
		    const char **);
fsimg_status_t	ufs_group_check(const ufs_geometry_t *, uint32_t,
		    const unsigned char *, size_t, uint32_t, ufs_group_t *,
		    const char **);
fsimg_status_t	ufs_group_derive(const ufs_geometry_t *, uint32_t,
		    const unsigned char *, unsigned char *,
		    const ufs_census_t *, ufs_counts_t *, const char **);
fsimg_status_t	ufs_claims_open(ufs_claim_cursor_t *, fsimg_session_t *,
		    fsimg_owner_runs_t *, fsimg_error_t *);
fsimg_status_t	ufs_claims_next(ufs_claim_cursor_t *, fsimg_error_t *);
fsimg_status_t	ufs_claims_drain(ufs_claim_cursor_t *, fsimg_error_t *);
fsimg_status_t	ufs_group_free_mark(const ufs_geometry_t *, uint32_t,
		    ufs_claim_cursor_t *, unsigned char *, fsimg_error_t *);

/* read.c */
extern const fsimg_reader_ops_t fsimg_ufs_reader_ops;
fsimg_ufs_reader_t *ufs_state(const fsimg_reader_t *);
fsimg_status_t	ufs_reject(fsimg_error_t *, fsimg_status_t, const char *);
fsimg_status_t	ufs_read(fsimg_reader_t *, ufs_frag_t, void *, size_t,
		    const char *, fsimg_error_t *);
fsimg_status_t	ufs_read_at(fsimg_reader_t *, ufs_voff_t, void *, size_t,
		    const char *, fsimg_error_t *);

/* inode.c */
fsimg_status_t	ufs_inode_check(const ufs_geometry_t *, const ufs_features_t *,
		    ufs_ino_t, const unsigned char *, ufs_inode_t *,
		    const char **);
fsimg_status_t	ufs_inode_load(fsimg_reader_t *, ufs_ino_t, ufs_inode_t *,
		    fsimg_error_t *);
fsimg_status_t	ufs_group_load(fsimg_reader_t *, uint32_t, fsimg_error_t *);
fsimg_status_t	ufs_inode_block_load(fsimg_reader_t *, ufs_frag_t,
		    fsimg_error_t *);
bool		ufs_snapshot_listed(const ufs_features_t *, ufs_ino_t);

/* map.c */
fsimg_status_t	ufs_map(fsimg_reader_t *, const ufs_inode_t *, ufs_lblk_t,
		    ufs_extent_t *, fsimg_error_t *);
fsimg_status_t	ufs_map_walk(fsimg_reader_t *, const ufs_inode_t *,
		    ufs_visit_t, void *, uint64_t *, fsimg_error_t *);

/* directory.c */
fsimg_status_t	ufs_prepare(fsimg_reader_t *, fsimg_directory_build_t *,
		    fsimg_error_t *);
fsimg_status_t	ufs_replay(fsimg_reader_t *, const char *,
		    const unsigned char *, size_t, fsimg_error_t *);
fsimg_status_t	ufs_keys(fsimg_reader_t *, const char *,
		    const unsigned char *, size_t, fsimg_directory_keys_t *,
		    fsimg_error_t *);
fsimg_status_t	ufs_key(fsimg_reader_t *, const char *, unsigned char *,
		    size_t *, fsimg_error_t *);

/* content.c */
fsimg_status_t	ufs_resolve(fsimg_reader_t *, uint64_t, fsimg_extent_t *,
		    fsimg_error_t *);
fsimg_status_t	ufs_content_read(fsimg_reader_t *, const ufs_inode_t *,
		    ufs_foff_t, size_t, void *, fsimg_error_t *);

/* xattr.c */
fsimg_status_t	ufs_xattr_frame(const ufs_geometry_t *, const ufs_inode_t *,
		    ufs_xattr_area_t *, const char **);
fsimg_status_t	ufs_xattr_walk(fsimg_reader_t *, const ufs_xattr_area_t *,
		    fsimg_error_t *);

/* verify.c */
fsimg_status_t	ufs_verify(fsimg_reader_t *, unsigned, fsimg_verify_report_t *,
		    fsimg_error_t *);

#endif /* !FSIMG_UFS_H */
