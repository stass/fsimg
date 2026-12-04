/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_UFS_WRITE_H
#define FSIMG_UFS_WRITE_H

#include <stdbool.h>
#include <stdint.h>

#include "emit.h"
#include "meta.h"
#include "ufs.h"
#include "writer.h"

/*
 * The UFS2 writer (specs/design-ufs.md, Writer profile, and
 * specs/design-ufs-driver.md, Planning and Emission). Planning places
 * every entry in the data sequence before any geometry exists, then
 * derives the geometry for a volume size; emission walks the same layout
 * again with the geometry's addresses.
 */

#define	UFS_WRITE_FRAG_DEFAULT	4096u
#define	UFS_WRITE_BLOCK_DEFAULT	32768u	/* at most; eight fragments */
#define	UFS_WRITE_BLOCK_MIN	4096u
#define	UFS_WRITE_BLOCK_MAX	65536u
#define	UFS_WRITE_LABEL_MAX	31u
#define	UFS_WRITE_SUBDIRS_MAX	65498u	/* the format's link limit less 2 */
#define	UFS_WRITE_NAME_MAX	255u
#define	UFS_DIR_CHUNK_BYTES	512u
#define	UFS_DIR_HEADER_BYTES	8u
#define	UFS_DIR_DOTS_BYTES	24u	/* "." and "..", 12 bytes each */
#define	UFS_IFTODT(mode)	(((mode) & UFS_IFMT) >> 12)	/* d_type */

/*
 * The sizes pass 1 fixes, on which every position depends: the block and
 * fragment sizes, the pointers per indirect block, the size below which a
 * symbolic link is stored in its inode, and the file-size limit.
 */
typedef struct ufs_write_sizes {
	uint64_t	 max_file_size;
	uint32_t	 bsize;
	uint32_t	 fsize;
	uint32_t	 frag;
	uint32_t	 nindir;
	uint32_t	 maxsymlinklen;
} ufs_write_sizes_t;

/*
 * One plan row per catalog entry, row r being inode r + 2 (row 0 is the
 * root). start and frags are the entry's run in the data sequence, every
 * fragment it holds, indirect blocks included; an entry that holds none
 * has frags 0. mode carries the UFS type bits. Times are signed seconds
 * and nanoseconds.
 */
typedef struct ufs_row {
	uint64_t	 start;
	uint64_t	 frags;
	uint64_t	 size;
	int64_t		 mtime;
	int64_t		 atime;
	int64_t		 ctime;
	int64_t		 birthtime;
	uint32_t	 mtime_ns;
	uint32_t	 atime_ns;
	uint32_t	 ctime_ns;
	uint32_t	 birthtime_ns;
	uint32_t	 uid;
	uint32_t	 gid;
	uint32_t	 mode;
	uint32_t	 links;
	uint32_t	 depth;
} ufs_row_t;

#define	UFS_ROW_BYTES	96u

/*
 * The layout of one entry (specs/design-ufs.md, Layout): its run holds,
 * in logical order, the data blocks with each indirect block immediately
 * before the first block it maps. The iterator yields each indirect block
 * and each run of data blocks between them, with its sequence position.
 */
typedef enum ufs_layout_kind {
	UFS_LAYOUT_INDIRECT,
	UFS_LAYOUT_DATA
} ufs_layout_kind_t;

typedef struct ufs_layout_item {
	ufs_layout_kind_t kind;
	uint32_t	 level;		/* INDIRECT: 1, 2 or 3 */
	ufs_lblk_t	 lbn;		/* first data block mapped or held */
	uint64_t	 position;	/* in the data sequence, fragments */
	uint64_t	 frags;		/* fragments the item holds */
} ufs_layout_item_t;

typedef struct ufs_layout {
	const ufs_write_sizes_t *sizes;
	uint64_t	 start;
	uint64_t	 blocks;	/* data blocks */
	uint32_t	 last_frags;	/* fragments of the last data block */
	ufs_lblk_t	 lbn;		/* the next data block */
	uint32_t	 pending;	/* indirect blocks still due before lbn */
} ufs_layout_t;

/*
 * The placed copy's view of one file (emit.h fsimg_emit_placer_t): its
 * data runs, split where the data sequence leaves a stretch of the volume,
 * as regions in logical order.
 */
typedef struct ufs_placer {
	const ufs_geometry_t *geometry;
	const ufs_write_sizes_t *sizes;
	uint64_t	 start;
	uint64_t	 size;
	uint64_t	 next;		/* the index the next region gets */
	ufs_layout_t	 layout;
	ufs_layout_item_t run;		/* the data run being split */
	uint64_t	 run_done;	/* fragments of run already given */
} ufs_placer_t;

/* A directory's size as its records fill 512-byte chunks. */
typedef struct ufs_dir_pack {
	uint64_t	 chunks;
	uint32_t	 used;		/* bytes of the last chunk in use */
} ufs_dir_pack_t;

/*
 * A directory's bytes as write-dir.c generates them: the open chunk, the
 * offset of its last record, pack, the packing rule's state that places
 * each record as planning counted it, and the chunks handed to sink, which
 * receives each finished chunk in order and places it.
 */
typedef fsimg_status_t (*ufs_dir_sink_t)(void *, const unsigned char *,
    fsimg_error_t *);

typedef struct ufs_dir_writer {
	unsigned char	 chunk[UFS_DIR_CHUNK_BYTES];
	ufs_dir_pack_t	 pack;
	uint32_t	 last;
	uint64_t	 chunks;
	ufs_dir_sink_t	 sink;
	void		*sink_argument;
} ufs_dir_writer_t;

typedef struct ufs_plan {
	fsimg_plan_t	 common;
	fsimg_array_t	*rows;
	struct fs	*sb;		/* the derived superblock, owned */
	ufs_geometry_t	 geometry;
	ufs_write_sizes_t sizes;
	int64_t		 format_time;
	uint64_t	 entries;	/* inodes from 2 on: the catalog with the root */
	uint64_t	 final_position;	/* the cursor after the last */
	uint64_t	 reserve_frags;
	uint32_t	 id[2];		/* the identifier words */
	int32_t		 density;
	char		 label[UFS_WRITE_LABEL_MAX + 1];
} ufs_plan_t;

extern const fsimg_writer_ops_t fsimg_ufs_writer_ops;
/* The unregistered descriptor that carries the writer (descriptor.c). */
extern const fsimg_format_t fsimg_ufs_write_format;

/* write-plan.c */
fsimg_status_t	ufs_write_validate(fsimg_write_options_t *, unsigned,
		    fsimg_error_t *);
fsimg_status_t	ufs_write_plan(fsimg_writer_t *, fsimg_error_t *);
void		ufs_write_free(fsimg_plan_t *);
fsimg_status_t	ufs_row_get(ufs_plan_t *, uint64_t, ufs_row_t *,
		    fsimg_error_t *);
fsimg_status_t	ufs_row_set(ufs_plan_t *, uint64_t, const ufs_row_t *,
		    fsimg_error_t *);
uint64_t	ufs_layout_frags(const ufs_write_sizes_t *, uint64_t);
uint64_t	ufs_layout_start(const ufs_write_sizes_t *, uint64_t,
		    uint64_t);
void		ufs_layout_init(ufs_layout_t *, const ufs_write_sizes_t *,
		    uint64_t, uint64_t);
bool		ufs_layout_next(ufs_layout_t *, ufs_layout_item_t *);
void		ufs_placer_init(ufs_placer_t *, const ufs_geometry_t *,
		    const ufs_write_sizes_t *, uint64_t, uint64_t);
bool		ufs_placer_region(void *, uint64_t, fsimg_emit_region_t *);

/* write-dir.c */
void		ufs_dir_pack_init(ufs_dir_pack_t *);
void		ufs_dir_pack_add(ufs_dir_pack_t *, size_t);
uint64_t	ufs_dir_pack_size(const ufs_dir_pack_t *);
fsimg_status_t	ufs_dir_measure(ufs_plan_t *, uint64_t *, uint64_t,
		    uint64_t *, fsimg_error_t *);
fsimg_status_t	ufs_dir_generate(ufs_plan_t *, ufs_dir_writer_t *,
		    uint64_t *, uint64_t, uint64_t, fsimg_error_t *);

/* write-emit.c */
fsimg_status_t	ufs_write_emit(fsimg_writer_t *, fsimg_emit_t *,
		    fsimg_error_t *);

#endif /* !FSIMG_UFS_WRITE_H */
