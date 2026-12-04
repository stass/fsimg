/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <strings.h>

#include "freebsd/fs.h"
#include "fsimg-endian.h"
#include "fsimg.h"
#include "host.h"
#include "ufs.h"

/* The layout of the leading bytes derive_geometry() decodes. */
enum {
	DERIVE_VOLUME = 0,	/* little-endian 64-bit volume size in bytes */
	DERIVE_BSIZE = 8,	/* 32-bit block size */
	DERIVE_FSIZE = 12,	/* 32-bit fragment size */
	DERIVE_DENSITY = 16,	/* 32-bit bytes per inode */
	DERIVE_MODE = 20,	/* bit 0 selects writer-legal settings */
	DERIVE_BYTES = 21
};

/* newfs lowers the density one fragment at a time until a group's inodes
 * fit, so a density near 2^31 costs millions of steps (about a second under
 * the sanitizers). Both modes keep it below 2^24 so the corpus stays fast.
 */
#define	DENSITY_MASK	0xffffffu

/* Each input is a complete volume. Forced variants still probe its identity
 * before decoding unless they assume it. Reader enumeration admits symlinks
 * and attribute frames; payload verification also checks attribute records
 * and allocation ownership.
 */
typedef struct fuzz_input {
	const uint8_t	*data;
	size_t		 size;
} fuzz_input_t;

static fsimg_status_t fuzz_size(void *, uint64_t *, fsimg_error_t *);
static fsimg_status_t fuzz_read(void *, uint64_t, void *, size_t, size_t *,
    fsimg_error_t *);
static void read_content(fsimg_reader_t *, const fsimg_entry_t *, size_t *);
static void exercise(const uint8_t *, size_t, const char *, uint32_t);
static uint32_t kept_hashes(const struct fs *);
static bool zeroed(const uint8_t *, size_t);
static bool seal_super(uint8_t *, size_t, uint64_t, struct fs *);
static void seal_group(uint8_t *, size_t, const ufs_geometry_t *, uint32_t,
    uint32_t, size_t *);
static void reseal(uint8_t *, size_t);
static void derive_geometry(const uint8_t *, size_t);
static void exercise_all(const uint8_t *, size_t);
int LLVMFuzzerTestOneInput(const uint8_t *, size_t);

static fsimg_status_t
fuzz_size(void *argument, uint64_t *out, fsimg_error_t *error FSIMG_UNUSED)
{
	*out = ((fuzz_input_t *)argument)->size;
	return (FSIMG_OK);
}

static fsimg_status_t
fuzz_read(void *argument, uint64_t offset, void *buffer, size_t length,
    size_t *transferred, fsimg_error_t *error FSIMG_UNUSED)
{
	fuzz_input_t *input = argument;

	if (offset > input->size || length > input->size - offset)
		abort();
	if (length != 0)
		bcopy(input->data + (size_t)offset, buffer, length);
	*transferred = length;
	return (FSIMG_OK);
}

/* Read sequentially in 4 KiB steps, so each block resolves its own direct
 * or indirect mapping; the reader reports one data range to the end of the
 * file, so stepping by ranges would skip the indirect blocks. The byte
 * allowance bounds delivery independently of the metadata work limit. A
 * failed range or read ends this entry; successful ones must make progress.
 */
static void
read_content(fsimg_reader_t *reader, const fsimg_entry_t *entry,
    size_t *budget)
{
	unsigned char bytes[4096];
	fsimg_range_t range;
	uint64_t offset = 0;
	size_t count, length;

	if (entry->kind != FSIMG_ENTRY_FILE &&
	    entry->kind != FSIMG_ENTRY_SYMLINK)
		return;
	while (offset < entry->size && *budget != 0) {
		if (fsimg_reader_next_range(reader, offset, &range,
		    NULL) != FSIMG_OK)
			break;
		if (range.offset != offset || range.length == 0 ||
		    range.length > entry->size - offset)
			abort();
		length = *budget < sizeof(bytes) ? *budget : sizeof(bytes);
		if (range.length < length)
			length = (size_t)range.length;
		if (fsimg_reader_read_at(reader, offset, bytes, length, &count,
		    NULL) != FSIMG_OK)
			break;
		if (count == 0 || count > length)
			abort();
		*budget -= count;
		offset += count;
	}
	/* Read the tail independently, including a final partial fragment. */
	if (entry->size != 0 && *budget != 0) {
		(void)fsimg_reader_read_at(reader, entry->size - 1, bytes, 1,
		    &count, NULL);
		(*budget)--;
	}
}

/* List and read the volume, then verify it in a second open, under finite
 * limits; every allocation and descriptor must be released afterwards.
 */
static void
exercise(const uint8_t *data, size_t size, const char *format, uint32_t flags)
{
	fuzz_input_t input = { .data = data, .size = size };
	fsimg_options_t options;
	fsimg_read_options_t read_options;
	fsimg_io_ops_t ops;
	fsimg_ctx_t *ctx;
	fsimg_io_t *io;
	fsimg_reader_t *reader;
	fsimg_verify_report_t report;
	fsimg_stats_t baseline, stats;
	const fsimg_entry_t *entry;
	size_t budget = 16 * 1024 * 1024;

	fsimg_options_init(&options);
	options.memory_bytes = 16 * 1024 * 1024;
	options.scratch_bytes = 16 * 1024 * 1024;
	options.max_entries = 1000;
	options.max_depth = 8;
	options.max_path_bytes = 4096;
	options.max_work = 250000;
	if (fsimg_ctx_new(&options, &ctx, NULL) != FSIMG_OK)
		return;
	fsimg_ctx_get_stats(ctx, &baseline, NULL);
	fsimg_io_ops_init(&ops);
	ops.get_size = fuzz_size;
	ops.read_at = fuzz_read;
	if (fsimg_io_from_callbacks(ctx, &ops, &input, &io, NULL) != FSIMG_OK) {
		fsimg_ctx_free(ctx);
		return;
	}
	fsimg_read_options_init(&read_options);
	read_options.format = format;
	read_options.flags = flags;
	if (fsimg_reader_open(ctx, io, &read_options, &reader,
	    NULL) == FSIMG_OK) {
		while (fsimg_reader_next(reader, &entry, NULL) == FSIMG_OK)
			read_content(reader, entry, &budget);
		fsimg_reader_free(reader);
	}
	if (fsimg_reader_open(ctx, io, &read_options, &reader,
	    NULL) == FSIMG_OK) {
		fsimg_verify(reader, FSIMG_VERIFY_PAYLOAD, &report, NULL);
		fsimg_reader_free(reader);
	}
	fsimg_io_free(io);
	fsimg_ctx_get_stats(ctx, &stats, NULL);
	if (stats.memory_bytes != baseline.memory_bytes ||
	    stats.scratch_bytes != 0 || stats.descriptors != 0)
		abort();
	fsimg_ctx_free(ctx);
}

/* Return the fs_metackhash bits the reader enforces for this superblock:
 * none unless FS_METACKHASH is set.
 */
static uint32_t
kept_hashes(const struct fs *sb)
{
	if (((uint32_t)sb->fs_flags & FS_METACKHASH) == 0)
		return (0);
	return ((uint32_t)sb->fs_metackhash);
}

static bool
zeroed(const uint8_t *bytes, size_t length)
{
	for (size_t i = 0; i < length; i++) {
		if (bytes[i] != 0)
			return (false);
	}
	return (true);
}

/* Decode the superblock at byte offset at into *sb, as the reader decodes
 * it, and store its check hash when its own fields keep one. False when the
 * input is too short to hold a superblock there.
 */
static bool
seal_super(uint8_t *data, size_t size, uint64_t at, struct fs *sb)
{
	uint8_t *bytes;
	uint32_t crc;

	if (at > size || size - at < UFS_SUPER_BYTES)
		return (false);
	bytes = data + at;
	ufs_super_decode(bytes, sb);
	fsimg_ufs_oldfscompat_read(sb, (int64_t)at);
	if ((kept_hashes(sb) & CK_SUPERBLOCK) != 0 &&
	    sb->fs_sbsize >= (int32_t)UFS_SUPER_BYTES &&
	    sb->fs_sbsize <= (int32_t)UFS_SUPER_AREA_BYTES &&
	    (size_t)sb->fs_sbsize <= size - at &&
	    ufs_super_hash(bytes, (size_t)sb->fs_sbsize, &crc))
		fsimg_store_le32(bytes + UFS_SUPER_CKHASH_OFFSET, crc);
	return (true);
}

/* Reseal one cylinder group of a validated geometry whose volume keeps the
 * hashes in keep: its backup superblock, its header and, on UFS2, its
 * nonzero inodes while *inodes allows. Inodes 0 and 1 are never fetched,
 * and all-zero (never allocated) slots keep their zero hash. Every store
 * lies inside the input; storage that a mutated geometry makes overlap gets
 * at worst a stale hash.
 */
static void
seal_group(uint8_t *data, size_t size, const ufs_geometry_t *geometry,
    uint32_t keep, uint32_t group, size_t *inodes)
{
	struct fs backup;
	ufs_voff_t offset;
	const char *what = NULL;
	ufs_ino_t ino;
	uint32_t crc;

	if (ufs_frag_offset(geometry, ufs_group_sblock(geometry, group),
	    &offset))
		(void)seal_super(data, size, offset, &backup);
	if ((keep & CK_CYLGRP) != 0 &&
	    ufs_frag_offset(geometry, ufs_group_header(geometry, group),
	    &offset) && offset <= size && geometry->cgsize <= size - offset &&
	    ufs_cg_hash(data + offset, geometry->cgsize, &crc))
		fsimg_store_le32(data + offset + UFS_CG_CKHASH_OFFSET, crc);
	if ((keep & CK_INODE) == 0 || geometry->version != UFS_VERSION_2)
		return;
	for (uint32_t index = 0; index < geometry->ipg && *inodes != 0;
	    index++) {
		ino = (ufs_ino_t)group * geometry->ipg + index;
		if (ino < UFS_ROOT_INODE)
			continue;
		if (ufs_inode_locate(geometry, ino, &offset, &what) !=
		    FSIMG_OK || offset > size ||
		    UFS2_INODE_BYTES > size - offset)
			return;
		(*inodes)--;
		if (!zeroed(data + offset, UFS2_INODE_BYTES) &&
		    ufs_inode_hash(data + offset, &crc))
			fsimg_store_le32(data + offset +
			    UFS2_INODE_CKHASH_OFFSET, crc);
	}
}

/* Recompute the check hashes in place so that mutations of the fields they
 * cover reach the reader. Each superblock home is resealed as found; one
 * that passes the imported validation then reseals every group under the
 * hashes its volume keeps. The input bounds the work: at most size / cgsize
 * groups per home and size / 256 inodes in all.
 */
static void
reseal(uint8_t *data, size_t size)
{
	static const uint64_t homes[] = {
		UFS_SUPER_AT_UFS2, UFS_SUPER_AT_UFS1, UFS_SUPER_AT_FLOPPY
	};
	struct fs sb;
	ufs_geometry_t geometry;
	const char *what = NULL;
	size_t inodes = size / UFS2_INODE_BYTES;
	uint32_t findings;

	for (size_t h = 0; h < sizeof(homes) / sizeof(homes[0]); h++) {
		findings = 0;
		if (!seal_super(data, size, homes[h], &sb) ||
		    fsimg_ufs_validate_sblock(&sb, UFS_SUPER_PRIMARY,
		    &findings, &what) != FSIMG_OK ||
		    ufs_geometry_init(&geometry, &sb, &what) != FSIMG_OK)
			continue;
		/* Validation guarantees cgsize >= fsize >= 512. */
		for (uint32_t group = 0; group < geometry.ncg &&
		    group < size / geometry.cgsize; group++)
			seal_group(data, size, &geometry, kept_hashes(&sb),
			    group, &inodes);
	}
}

/* Exercise newfs's arithmetic without allocating a volume. The volume size
 * converts to sectors as the writer converts it, and the density is
 * bounded by DENSITY_MASK. With the mode bit clear the block and fragment
 * sizes are arbitrary 32-bit values, which mostly reach the argument
 * checks; with it set they are a legal writer pair (4096 to 65536 bytes,
 * one to eight fragments). A derivation the writer would keep, one of at least
 * eight blocks, must pass the imported validation without findings and
 * yield a geometry, as the writer requires; anything else is a defect.
 */
static void
derive_geometry(const uint8_t *data, size_t size)
{
	struct fs sb;
	ufs_geometry_t geometry;
	ufs_voff_t offset;
	const char *what = NULL;
	int64_t need, sectors;
	int32_t bsize, fsize, density;
	uint32_t findings = 0;

	if (size < DERIVE_BYTES)
		return;
	sectors = (int64_t)(fsimg_load_le64(data + DERIVE_VOLUME) /
	    UFS_DEV_BSIZE);
	bsize = (int32_t)fsimg_load_le32(data + DERIVE_BSIZE);
	fsize = (int32_t)fsimg_load_le32(data + DERIVE_FSIZE);
	density = (int32_t)(fsimg_load_le32(data + DERIVE_DENSITY) &
	    DENSITY_MASK);
	if ((data[DERIVE_MODE] & 1) != 0) {
		bsize = 4096 << (data[DERIVE_BSIZE] % 5);
		fsize = bsize >> (data[DERIVE_FSIZE] % 4);
	}
	if (fsimg_ufs_mkfs_geometry(&sb, sectors, bsize, fsize, &density,
	    &need, &what) != FSIMG_OK || sb.fs_size < 8 * (int64_t)sb.fs_frag)
		return;
	if (fsimg_ufs_validate_sblock(&sb, UFS_SUPER_PRIMARY, &findings,
	    &what) != FSIMG_OK || findings != 0 ||
	    ufs_geometry_init(&geometry, &sb, &what) != FSIMG_OK)
		abort();
	(void)ufs_sequence_length(&geometry);
	(void)ufs_frag_offset(&geometry,
	    ufs_group_header(&geometry, geometry.ncg - 1), &offset);
}

/* Read the volume through the automatic probe, forced as each version and
 * forced with an assumed identity, which validates a superblock whose magic
 * and location the reader supplies.
 */
static void
exercise_all(const uint8_t *data, size_t size)
{
	static const char *const variants[] = { "ufs1", "ufs2" };

	exercise(data, size, NULL, 0);
	for (size_t i = 0; i < sizeof(variants) / sizeof(variants[0]); i++) {
		exercise(data, size, variants[i], 0);
		exercise(data, size, variants[i], FSIMG_READ_ASSUME_IDENTITY);
	}
}

/* The input's leading bytes drive the geometry derivation. The input itself
 * is read first as given, which reaches the hash checks, then, when
 * resealing changed it, as a copy whose check hashes match, which reaches
 * the fields the hashes cover.
 */
int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	uint8_t *copy;

	derive_geometry(data, size);
	exercise_all(data, size);
	copy = malloc(size != 0 ? size : 1);
	if (copy == NULL)
		return (0);
	bcopy(data, copy, size);
	reseal(copy, size);
	if (bcmp(copy, data, size) != 0)
		exercise_all(copy, size);
	free(copy);
	return (0);
}
