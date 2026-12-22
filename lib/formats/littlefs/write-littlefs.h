/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_WRITE_LITTLEFS_H
#define FSIMG_WRITE_LITTLEFS_H

#include "littlefs.h"
#include "writer.h"

/*
 * The littlefs writer (specs/design-littlefs.md#writer-profile). Every
 * metadata pair comes first, pair k in blocks 2k and 2k + 1, and then the
 * files that have blocks, each one contiguous run, in catalog order. An
 * address therefore follows from a pair's number or from a file's place in
 * the file area.
 */
#define LITTLEFS_WRITE_BLOCK_MIN	512u
#define LITTLEFS_WRITE_BLOCK_MAX	4194304u
#define LITTLEFS_WRITE_BLOCK_DEFAULT	4096u
#define LITTLEFS_WRITE_NAME_MAX		255u
/* Devices with releases up to 2.4.0 lose a file added to a fuller pair. */
#define LITTLEFS_WRITE_ENTRIES_MAX	253u

/* What a commit holds besides its entries: the revision, a tail and the CRC;
 * and what the superblock entry adds to the root's first.
 */
#define LITTLEFS_COMMIT_FIXED_BYTES	24u
#define LITTLEFS_SUPER_ENTRY_BYTES	40u
/* The largest commit the packer forms, when the block size allows it. */
#define LITTLEFS_COMMIT_MAX	(LITTLEFS_COMMIT_FIXED_BYTES +		\
	    LITTLEFS_SUPER_ENTRY_BYTES + LITTLEFS_WRITE_ENTRIES_MAX *	\
	    (2 * LITTLEFS_TAG_BYTES + LITTLEFS_WRITE_NAME_MAX +		\
	    LITTLEFS_INLINE_MAX))

/* One plan row per catalog entry, by catalog ID; row 0 is the root. */
typedef struct littlefs_row {
	bool		 directory;
	uint32_t	 size;		/* of a file */
	union {
		uint32_t pair;		/* a directory's first */
		uint32_t block;		/* a file's first, counted from the
					 * start of the file area */
	};
	uint32_t	 blocks;	/* a file's; 0 when it is inline */
} littlefs_row_t;

/* A directory's child, from the plan's stream of children sorted by parent
 * ID and littlefs's name order.
 */
typedef struct littlefs_child {
	uint64_t	 parent;
	uint64_t	 id;
	uint16_t	 name_length;
	char		 name[LITTLEFS_WRITE_NAME_MAX];
} littlefs_child_t;

typedef struct littlefs_plan {
	fsimg_plan_t	 common;	/* first: common code frees through it */
	fsimg_array_t	*rows;
	fsimg_stream_t	*children;
	uint32_t	 block_bytes;
	uint32_t	 blocks;
	uint32_t	 pairs;
} littlefs_plan_t;

/*
 * The packer, the one place that decides which entries share a pair. It
 * yields the volume's pairs in number order: littlefs_pack_pair() starts the
 * next one and littlefs_pack_entry() gives its entries, the current one in
 * child and row. After a pair's last entry, continues says whether the next
 * pair belongs to the same directory, and used is the exact size of the
 * commit, a tail to a next pair included. Planning runs it to count pairs and
 * emission to fill them.
 */
typedef struct littlefs_packer {
	littlefs_plan_t	*plan;
	uint64_t	 directory;	/* the current pair's, by catalog ID */
	bool		 first;		/* the pair is its directory's first */
	bool		 continues;
	bool		 started;
	uint32_t	 pair;		/* the current pair's number */
	uint32_t	 used;
	unsigned	 entries;
	littlefs_child_t child;
	littlefs_row_t	 row;
	/* The child read ahead, which starts the next pair if this one has no
	 * room; ahead is false after the last.
	 */
	bool		 ahead;
	uint64_t	 cursor;
	littlefs_child_t next;
	littlefs_row_t	 next_row;
} littlefs_packer_t;

extern const fsimg_writer_ops_t fsimg_littlefs_writer_ops;

fsimg_status_t	littlefs_row_get(littlefs_plan_t *, uint64_t,
		    littlefs_row_t *, fsimg_error_t *);
fsimg_status_t	littlefs_pack_start(littlefs_packer_t *, littlefs_plan_t *,
		    fsimg_error_t *);
fsimg_status_t	littlefs_pack_pair(littlefs_packer_t *, fsimg_error_t *);
fsimg_status_t	littlefs_pack_entry(littlefs_packer_t *, fsimg_error_t *);
size_t		littlefs_commit_capacity(const littlefs_plan_t *);

fsimg_status_t	littlefs_write_emit(fsimg_writer_t *, fsimg_emit_t *,
		    fsimg_error_t *);

#endif
