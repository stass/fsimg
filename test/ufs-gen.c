/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "test.h"
#include "ufs-gen.h"

/* Fixed fixture geometry; addresses stored in pointers count fragments. */
enum {
	BLOCK = 4096,
	FRAGMENT = 512,
	FRAGS = BLOCK / FRAGMENT,
	FPG = 8192,
	COMPACT_FPG = 512,	/* one 256 KiB group for fuzz seeds */
	IPG = 128,
	CG_BYTES = 1536,
	SB_BYTES = 1536
};

_Static_assert(FRAGMENT == 512, "di_blocks counts 512-byte sectors");

/* On-disk mode type bits and cylinder summary positions. */
enum {
	MODE_MASK = 0170000, MODE_FIFO = 0010000, MODE_CHAR = 0020000,
	MODE_DIR = 0040000, MODE_BLOCK = 0060000, MODE_FILE = 0100000,
	MODE_LINK = 0120000, MODE_SOCKET = 0140000,
	COUNT_DIRS = 0, COUNT_BLOCKS = 1, COUNT_INODES = 2, COUNT_FRAGS = 3,
	/* UFS1 adds one int32 cylinder total and one int16 position. */
	CG_HEADER_BYTES = 168, CG_CYLINDER_TOTAL = CG_HEADER_BYTES,
	CG_POSITION = CG_CYLINDER_TOTAL + 4, CG_UFS1_MAP = CG_POSITION + 2
};

/* Byte offsets in FreeBSD's on-disk fs and cg layouts. */
enum {
	SB_SBLKNO = 8,
	SB_CBLKNO = 12,
	SB_IBLKNO = 16,
	SB_DBLKNO = 20,
	SB_OLD_CGMASK = 28,
	SB_OLD_SIZE = 36,
	SB_OLD_DSIZE = 40,
	SB_NCG = 44,
	SB_BSIZE = 48,
	SB_FSIZE = 52,
	SB_FRAG = 56,
	SB_MINFREE = 60,
	SB_OLD_RPS = 68,
	SB_BMASK = 72,
	SB_FMASK = 76,
	SB_BSHIFT = 80,
	SB_FSHIFT = 84,
	SB_MAXCONTIG = 88,
	SB_MAXBPG = 92,
	SB_FRAGSHIFT = 96,
	SB_SBSIZE = 104,
	SB_NINDIR = 116,
	SB_INOPB = 120,
	SB_OLD_NSPF = 124,
	SB_OLD_NPSECT = 132,
	SB_OLD_INTERLEAVE = 136,
	SB_ID = 144,
	SB_ID_SECOND = 148,
	SB_OLD_CSADDR = 152,
	SB_CSSIZE = 156,
	SB_CGSIZE = 160,
	SB_OLD_NSECT = 168,
	SB_OLD_SPC = 172,
	SB_OLD_NCYL = 176,
	SB_OLD_CPG = 180,
	SB_IPG = 184,
	SB_FPG = 188,
	SB_OLD_CSTOTAL = 192,
	SB_CLEAN = 209,
	SB_OLD_FLAGS = 211,
	SB_VOLNAME = 680,
	SB_MAXBSIZE = 860,
	SB_PROVIDERSIZE = 872,
	SB_SBLOCKACTUALLOC = 992,
	SB_SBLOCKLOC = 1000,
	SB_CSTOTAL = 1008,
	SB_SIZE = 1080,
	SB_DSIZE = 1088,
	SB_CSADDR = 1096,
	SB_AVGFILESIZE = 1196,
	SB_AVGFPDIR = 1200,
	SB_CKHASH = 1304,
	SB_METACKHASH = 1308,
	SB_FLAGS = 1312,
	SB_MAXSYMLINKLEN = 1320,
	SB_OLD_INODEFMT = 1324,
	SB_MAXFILESIZE = 1328,
	SB_QBMASK = 1336,
	SB_QFMASK = 1344,
	SB_OLD_POSTBLFORMAT = 1356,
	SB_OLD_NRPOS = 1360,
	SB_MAGIC = 1372
};

enum {
	CG_MAGIC = 4,
	CG_CGX = 12,
	CG_OLD_NCYL = 16,
	CG_OLD_NIBLK = 18,
	CG_NDBLK = 20,
	CG_CS = 24,
	CG_FRSUM = 52,
	CG_OLD_BTOTOFF = 84,
	CG_OLD_BOFF = 88,
	CG_IUSEDOFF = 92,
	CG_FREEOFF = 96,
	CG_NEXTFREEOFF = 100,
	CG_NIBLK = 116,
	CG_INITEDIBLK = 120,
	CG_CKHASH = 132
};

enum {
	DI1_DEPTH = 4,
	DI1_SIZE = 8,
	DI1_ATIME = 16,
	DI1_ATIMENSEC = 20,
	DI1_MTIME = 24,
	DI1_MTIMENSEC = 28,
	DI1_CTIME = 32,
	DI1_CTIMENSEC = 36,
	DI1_DB = 40,
	DI1_BLOCKS = 104,
	DI1_GEN = 108,
	DI1_UID = 112,
	DI1_GID = 116
};

enum {
	DI2_UID = 4,
	DI2_GID = 8,
	DI2_BLKSIZE = 12,
	DI2_SIZE = 16,
	DI2_BLOCKS = 24,
	DI2_ATIME = 32,
	DI2_MTIME = 40,
	DI2_CTIME = 48,
	DI2_BIRTHTIME = 56,
	DI2_MTIMENSEC = 64,
	DI2_ATIMENSEC = 68,
	DI2_CTIMENSEC = 72,
	DI2_BIRTHNSEC = 76,
	DI2_GEN = 80,
	DI2_DB = 112,
	DI2_DEPTH = 240,
	DI2_CKHASH = 244
};

typedef struct ufs_gen_node {
	uint32_t	 ino;
	uint32_t	 parent;		/* index in nodes */
	uint32_t	 depth;
	uint32_t	 links;
	unsigned char	*directory;
	size_t		 size;
} ufs_gen_node_t;

typedef struct ufs_gen_builder {
	ufs_gen_image_t	*image;
	const ufs_gen_entry_t *entries;
	ufs_gen_node_t	*nodes;
	unsigned char	*used;		/* one byte per fragment, test-only */
	size_t		 count;
	uint32_t	 cursor;
	uint32_t	 groups;
	uint32_t	 fpg;
	uint32_t	 sblk;
	uint32_t	 cblk;
	uint32_t	 iblk;
	uint32_t	 dblk;
	uint32_t	 summary_frags;
	unsigned	 version;
	unsigned	 inode_bytes;
	unsigned	 pointer_bytes;
	ufs_gen_byte_t	 byte;
	void		*argument;
} ufs_gen_builder_t;

static void build_image(ufs_gen_image_t *, unsigned, unsigned, unsigned,
    const ufs_gen_entry_t *, size_t, ufs_gen_byte_t, void *);
static void put(unsigned char *, uint64_t, unsigned);
static uint32_t crc32c(const unsigned char *, size_t);
static void hash(unsigned char *, size_t, size_t);
static void describe_tree(ufs_gen_builder_t *);
static void build_directory(ufs_gen_builder_t *, size_t);
static void directory_entry(unsigned char *, size_t *, size_t *,
    uint32_t, unsigned, const char *);
static uint32_t allocate(ufs_gen_builder_t *, unsigned);
static unsigned char *content_slot(ufs_gen_builder_t *, unsigned char *,
    uint64_t, uint64_t *, uint32_t *, uint32_t *);
static void inode_time(unsigned char *, unsigned, unsigned, unsigned,
    ufs_gen_time_t);
static void build_inode(ufs_gen_builder_t *, size_t);
static void set_bit(unsigned char *, unsigned);
static void build_groups(ufs_gen_builder_t *, uint64_t[4]);
static void build_super(ufs_gen_builder_t *, const uint64_t[4]);

static void
put(unsigned char *p, uint64_t value, unsigned width)
{
	for (unsigned i = 0; i < width; i++)
		p[i] = (unsigned char)(value >> (8 * i));
}

/* Bitwise reflected Castagnoli division, with no final complement. */
static uint32_t
crc32c(const unsigned char *bytes, size_t length)
{
	uint32_t crc = UINT32_MAX;

	for (size_t i = 0; i < length; i++) {
		crc ^= bytes[i];
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1) ? 0x82f63b78u : 0);
	}
	return (crc);
}

static void
hash(unsigned char *bytes, size_t length, size_t field)
{
	put(bytes + field, 0, 4);
	put(bytes + field, crc32c(bytes, length), 4);
}

static void
describe_tree(ufs_gen_builder_t *b)
{
	uint32_t next_ino = 2;

	CHECK(b->count != 0);
	CHECK(strcmp(b->entries[0].path, "/") == 0);
	CHECK((b->entries[0].mode & MODE_MASK) == MODE_DIR);
	for (size_t i = 0; i < b->count; i++) {
		const ufs_gen_entry_t *e = &b->entries[i];
		ufs_gen_node_t *node = &b->nodes[i];
		const char *slash = strrchr(e->path, '/');
		bool found = i == 0;

		CHECK(e->path[0] == '/' && slash != NULL);
		CHECK(e->size <= SIZE_MAX);
		if (i != 0) {
			CHECK(strlen(slash + 1) > 0 && strlen(slash + 1) <= 255);
			CHECK(strcmp(slash + 1, ".") != 0);
			CHECK(strcmp(slash + 1, "..") != 0);
		}
		for (size_t j = 0; j < i; j++) {
			size_t parent_length = slash == e->path ? 1 :
			    (size_t)(slash - e->path);

			CHECK(strcmp(e->path, b->entries[j].path) != 0);
			if (strlen(b->entries[j].path) != parent_length ||
			    strncmp(e->path, b->entries[j].path, parent_length) != 0)
				continue;
			CHECK((b->entries[j].mode & MODE_MASK) == MODE_DIR);
			node->parent = j;
			node->depth = b->nodes[j].depth + 1;
			found = true;
		}
		CHECK(found);
		if (e->link_to != NULL) {
			for (size_t j = 0; j < i; j++) {
				if (strcmp(e->link_to, b->entries[j].path) != 0)
					continue;
				CHECK((e->mode & MODE_MASK) != MODE_DIR);
				CHECK(e->mode == b->entries[j].mode);
				node->ino = b->nodes[j].ino;
			}
			CHECK(node->ino >= 2);
		} else {
			CHECK(next_ino < b->groups * IPG);
			node->ino = next_ino++;
		}
		node->size = e->size;
	}
	for (size_t i = 0; i < b->count; i++) {
		ufs_gen_node_t *node = &b->nodes[i];

		if ((b->entries[i].mode & MODE_MASK) == MODE_DIR) {
			node->links = 2;
			for (size_t j = 1; j < b->count; j++) {
				if (b->nodes[j].parent == i &&
				    (b->entries[j].mode & MODE_MASK) == MODE_DIR)
					node->links++;
			}
		} else {
			for (size_t j = 0; j < b->count; j++) {
				if (b->nodes[j].ino == node->ino)
					node->links++;
			}
		}
		CHECK(node->links > 0 && node->links <= 65498);
	}
}

/* Extend the preceding record to the chunk boundary before starting anew. */
static void
directory_entry(unsigned char *bytes, size_t *used, size_t *last,
    uint32_t ino, unsigned type, const char *name)
{
	size_t length = strlen(name), need = (8 + length + 1 + 3) & ~(size_t)3;
	size_t remaining = 512 - *used % 512;

	if (need > remaining) {
		put(bytes + *last + 4, *used + remaining - *last, 2);
		*used += remaining;
	}
	*last = *used;
	put(bytes + *used, ino, 4);
	put(bytes + *used + 4, need, 2);
	bytes[*used + 6] = type;
	bytes[*used + 7] = length;
	bcopy(name, bytes + *used + 8, length);
	*used += need;
}

static void
build_directory(ufs_gen_builder_t *b, size_t index)
{
	ufs_gen_node_t *node = &b->nodes[index];
	size_t used = 0, last = 0;

	CHECK(b->count <= (SIZE_MAX / 512) - 2);
	node->directory = calloc(b->count + 2, 512);
	CHECK(node->directory != NULL);
	directory_entry(node->directory, &used, &last, node->ino, 4, ".");
	directory_entry(node->directory, &used, &last,
	    b->nodes[node->parent].ino, 4, "..");
	for (size_t i = 1; i < b->count; i++) {
		if (b->nodes[i].parent != index)
			continue;
		directory_entry(node->directory, &used, &last, b->nodes[i].ino,
		    b->entries[i].mode >> 12,
		    strrchr(b->entries[i].path, '/') + 1);
	}
	node->size = (used + 511) / 512 * 512;
	put(node->directory + last + 4, node->size - last, 2);
}

/*
 * Allocation searches forward in fragment order, skipping reserved metadata.
 * A run stays within one block. Small tails can share that block, while
 * indirect blocks and data beyond the direct pointers take whole blocks.
 */
static uint32_t
allocate(ufs_gen_builder_t *b, unsigned fragments)
{
	uint32_t start;
	bool available;

	CHECK(fragments > 0 && fragments <= FRAGS);
	for (;;) {
		start = b->cursor;
		if (start % FRAGS + fragments > FRAGS)
			start = (start + FRAGS - 1) / FRAGS * FRAGS;
		CHECK(start <= b->groups * b->fpg - fragments);
		available = true;
		for (unsigned i = 0; i < fragments; i++) {
			if (b->used[start + i] != 0)
				available = false;
		}
		b->cursor = start + 1;
		if (available)
			break;
	}
	for (unsigned i = 0; i < fragments; i++)
		b->used[start + i] = 1;
	b->cursor = start + fragments;
	return (start);
}

/* Return the pointer slot for a logical block, creating its indirect path. */
static unsigned char *
content_slot(ufs_gen_builder_t *b, unsigned char *inode, uint64_t logical,
    uint64_t *held, uint32_t *single, uint32_t *doubly)
{
	unsigned width = b->pointer_bytes, pointers = BLOCK / width;
	unsigned direct = b->version == 2 ? DI2_DB : DI1_DB;
	uint64_t relative;
	uint32_t leaf = 0;
	unsigned char *branch;

	if (logical < 12)
		return (inode + direct + logical * width);
	relative = logical - 12;
	if (relative < pointers) {
		if (*single == 0) {
			*single = allocate(b, FRAGS);
			*held += FRAGS;
			put(inode + direct + 12 * width, *single, width);
		}
		return (b->image->bytes + (size_t)*single * FRAGMENT +
		    relative * width);
	}
	relative -= pointers;
	CHECK(relative < (uint64_t)pointers * pointers);
	if (*doubly == 0) {
		*doubly = allocate(b, FRAGS);
		*held += FRAGS;
		put(inode + direct + 13 * width, *doubly, width);
	}
	branch = b->image->bytes +
	    (size_t)*doubly * FRAGMENT + relative / pointers * width;
	/* Generator fragment addresses fit in 32 bits in either inode width. */
	for (unsigned i = 0; i < 4; i++)
		leaf |= (uint32_t)branch[i] << (8 * i);
	if (leaf == 0) {
		leaf = allocate(b, FRAGS);
		*held += FRAGS;
		put(b->image->bytes + (size_t)*doubly * FRAGMENT +
		    relative / pointers * width, leaf, width);
	}
	return (b->image->bytes + (size_t)leaf * FRAGMENT +
	    relative % pointers * width);
}

static void
inode_time(unsigned char *inode, unsigned seconds_at, unsigned nanos_at,
    unsigned width, ufs_gen_time_t time)
{
	CHECK(time.nanoseconds < 1000000000);
	CHECK(width == 8 || (time.seconds >= 0 &&
	    (uint64_t)time.seconds <= UINT32_MAX));
	put(inode + seconds_at, (uint64_t)time.seconds, width);
	put(inode + nanos_at, time.nanoseconds, 4);
}

static void
build_inode(ufs_gen_builder_t *b, size_t index)
{
	const ufs_gen_entry_t *e = &b->entries[index];
	ufs_gen_node_t *node = &b->nodes[index];
	uint64_t held = 0;
	uint32_t single = 0, doubly = 0;
	unsigned type = e->mode & MODE_MASK, direct = b->version == 2 ? DI2_DB : DI1_DB;
	unsigned char *inode = b->image->bytes +
	    (size_t)(node->ino / IPG * b->fpg + b->iblk) * FRAGMENT +
	    node->ino % IPG * b->inode_bytes;
	bool inline_link = type == MODE_LINK && node->size < 15 * b->pointer_bytes;

	CHECK(type == MODE_DIR || type == MODE_FILE || type == MODE_LINK ||
	    type == MODE_FIFO || type == MODE_CHAR || type == MODE_BLOCK ||
	    type == MODE_SOCKET);
	if (type == MODE_LINK) {
		CHECK(node->size > 0 && node->size <= 1023 && e->data != NULL);
		CHECK(memchr(e->data, '\0', node->size) == NULL);
	}
	put(inode, e->mode, 2);
	put(inode + 2, node->links, 2);
	put(inode + (b->version == 2 ? DI2_SIZE : DI1_SIZE), node->size, 8);
	put(inode + (b->version == 2 ? DI2_UID : DI1_UID), e->uid, 4);
	put(inode + (b->version == 2 ? DI2_GID : DI1_GID), e->gid, 4);
	put(inode + (b->version == 2 ? DI2_GEN : DI1_GEN), node->ino, 4);
	if (type == MODE_DIR)
		put(inode + (b->version == 2 ? DI2_DEPTH : DI1_DEPTH), node->depth, 4);
	if (b->version == 2) {
		put(inode + DI2_BLKSIZE, BLOCK, 4);
		inode_time(inode, DI2_ATIME, DI2_ATIMENSEC, 8, e->accessed);
		inode_time(inode, DI2_MTIME, DI2_MTIMENSEC, 8, e->modified);
		inode_time(inode, DI2_CTIME, DI2_CTIMENSEC, 8, e->changed);
		inode_time(inode, DI2_BIRTHTIME, DI2_BIRTHNSEC, 8, e->created);
	} else {
		inode_time(inode, DI1_ATIME, DI1_ATIMENSEC, 4, e->accessed);
		inode_time(inode, DI1_MTIME, DI1_MTIMENSEC, 4, e->modified);
		inode_time(inode, DI1_CTIME, DI1_CTIMENSEC, 4, e->changed);
	}
	if (inline_link) {
		CHECK(node->size > 0 && e->data != NULL);
		bcopy(e->data, inode + direct, node->size);
	} else if (type == MODE_CHAR || type == MODE_BLOCK) {
		CHECK(b->version == 2 || e->device <= UINT32_MAX);
		CHECK(e->device != (b->version == 2 ? UINT64_MAX : UINT32_MAX));
		put(inode + direct, e->device, b->pointer_bytes);
		CHECK(node->size == 0);
	} else if (type == MODE_FIFO || type == MODE_SOCKET) {
		CHECK(node->size == 0);
	} else {
		for (uint64_t offset = 0; offset < node->size; offset += BLOCK) {
			uint64_t logical = offset / BLOCK;
			size_t length = node->size - offset;
			unsigned fragments;
			uint32_t address;
			unsigned char *slot, *data;

			if (length > BLOCK)
				length = BLOCK;
			fragments = logical < 12 ?
			    (length + FRAGMENT - 1) / FRAGMENT : FRAGS;
			/* Decide whether to allocate before creating any indirect path. */
			if (type == MODE_FILE && e->zero_blocks_are_holes) {
				bool zero = true;

				for (size_t j = 0; j < length; j++) {
					unsigned char value = 0;

					if (b->byte != NULL)
						value = b->byte(b->argument, index, offset + j);
					else if (e->data != NULL)
						value = ((const unsigned char *)e->data)[offset + j];

					if (value != 0)
						zero = false;
				}
				if (zero && offset + length < node->size)
					continue;
			}
			slot = content_slot(b, inode, logical, &held, &single,
			    &doubly);
			address = allocate(b, fragments);
			held += fragments;
			put(slot, address, b->pointer_bytes);
			data = b->image->bytes + (size_t)address * FRAGMENT;
			if (type == MODE_DIR)
				bcopy(node->directory + offset, data, length);
			else if (type == MODE_FILE && b->byte != NULL) {
				for (size_t j = 0; j < length; j++)
					data[j] = b->byte(b->argument, index, offset + j);
			} else if (e->data != NULL)
				bcopy((const unsigned char *)e->data + offset, data,
				    length);
		}
	}
	/* Attribute fragments use the same allocator and ownership counts as
	 * content; their records are supplied independently by the test. */
	CHECK(e->xattr_size <= 2 * BLOCK);
	CHECK(e->xattr_size == 0 || (b->version == 2 && e->xattrs != NULL));
	for (unsigned offset = 0; offset < e->xattr_size; offset += BLOCK) {
		unsigned length = e->xattr_size - offset;
		unsigned fragments;
		uint32_t address;

		if (length > BLOCK)
			length = BLOCK;
		fragments = (length + FRAGMENT - 1) / FRAGMENT;
		address = allocate(b, fragments);
		held += fragments;
		put(inode + 96 + offset / BLOCK * 8, address, 8);
		bcopy((const unsigned char *)e->xattrs + offset,
		    b->image->bytes + (size_t)address * FRAGMENT, length);
	}
	if (b->version == 2)
		put(inode + 92, e->xattr_size, 4);
	put(inode + (b->version == 2 ? DI2_BLOCKS : DI1_BLOCKS), held,
	    b->version == 2 ? 8 : 4);
	if (b->version == 2)
		hash(inode, 256, DI2_CKHASH);
}

static void
set_bit(unsigned char *map, unsigned bit)
{
	map[bit / 8] |= 1u << (bit % 8);
}

/* Counts and fragment-run summaries are derived from the finished maps. */
static void
build_groups(ufs_gen_builder_t *b, uint64_t totals[4])
{
	for (unsigned group = 0; group < b->groups; group++) {
		unsigned char *cg = b->image->bytes +
		    (size_t)(group * b->fpg + b->cblk) * FRAGMENT;
		unsigned iused = b->version == 2 ? CG_HEADER_BYTES : CG_UFS1_MAP;
		unsigned freeoff = iused + IPG / 8;
		unsigned high_inode = group == 0 ? 2 : 0;
		uint32_t counts[4] = { 0, 0, IPG, 0 }, runs[8] = { 0 };

		put(cg + CG_MAGIC, 0x090255, 4);
		put(cg + CG_CGX, group, 4);
		put(cg + CG_NDBLK, b->fpg, 4);
		put(cg + CG_IUSEDOFF, iused, 4);
		put(cg + CG_FREEOFF, freeoff, 4);
		put(cg + CG_NEXTFREEOFF, freeoff + b->fpg / 8, 4);
		if (b->version == 1) {
			put(cg + CG_OLD_NCYL, 1, 2);
			put(cg + CG_OLD_NIBLK, IPG, 2);
			put(cg + CG_OLD_BTOTOFF, CG_CYLINDER_TOTAL, 4);
			put(cg + CG_OLD_BOFF, CG_POSITION, 4);
		}
		if (group == 0) {
			set_bit(cg + iused, 0);
			set_bit(cg + iused, 1);
			counts[COUNT_INODES] -= 2;
		}
		for (size_t i = 0; i < b->count; i++) {
			ufs_gen_node_t *node = &b->nodes[i];

			if (b->entries[i].link_to != NULL || node->ino / IPG != group)
				continue;
			set_bit(cg + iused, node->ino % IPG);
			counts[COUNT_INODES]--;
			if (node->ino % IPG + 1 > high_inode)
				high_inode = node->ino % IPG + 1;
			if ((b->entries[i].mode & MODE_MASK) == MODE_DIR)
				counts[COUNT_DIRS]++;
		}
		for (unsigned block = 0; block < b->fpg; block += FRAGS) {
			unsigned free_count = 0, run = 0;

			for (unsigned j = 0; j < FRAGS; j++) {
				if (b->used[group * b->fpg + block + j] == 0) {
					set_bit(cg + freeoff, block + j);
					free_count++;
					run++;
				} else if (run != 0) {
					runs[run]++;
					run = 0;
				}
			}
			if (free_count == FRAGS)
				counts[COUNT_BLOCKS]++;
			else {
				counts[COUNT_FRAGS] += free_count;
				if (run != 0)
					runs[run]++;
			}
		}
		for (unsigned i = 0; i < 8; i++)
			put(cg + CG_FRSUM + 4 * i, runs[i], 4);
		for (unsigned i = 0; i < 4; i++) {
			put(cg + CG_CS + 4 * i, counts[i], 4);
			put(b->image->bytes + (size_t)b->dblk * FRAGMENT +
			    group * 16 + i * 4, counts[i], 4);
			totals[i] += counts[i];
		}
		if (b->version == 2) {
			unsigned inopb = BLOCK / b->inode_bytes;
			unsigned initialized = (high_inode + inopb - 1) / inopb * inopb;

			if (initialized < 2 * inopb)
				initialized = 2 * inopb;
			put(cg + CG_NIBLK, IPG, 4);
			put(cg + CG_INITEDIBLK, initialized, 4);
			hash(cg, CG_BYTES, CG_CKHASH);
		}
	}
}

static void
build_super(ufs_gen_builder_t *b, const uint64_t totals[4])
{
	unsigned char sb[8192] = { 0 };
	uint64_t size = (uint64_t)b->groups * b->fpg;
	uint64_t dsize = size - b->sblk -
	    (uint64_t)b->groups * (b->dblk - b->sblk) - b->summary_frags;
	uint64_t maxfile = 12 * (uint64_t)BLOCK - 1, span = BLOCK;
	uint64_t home = b->version == 2 ? 65536 : 8192;

	put(sb + SB_SBLKNO, b->sblk, 4);
	put(sb + SB_CBLKNO, b->cblk, 4);
	put(sb + SB_IBLKNO, b->iblk, 4);
	put(sb + SB_DBLKNO, b->dblk, 4);
	put(sb + SB_OLD_CGMASK, UINT32_MAX, 4);
	put(sb + SB_OLD_SIZE, size, 4);
	put(sb + SB_OLD_DSIZE, dsize, 4);
	put(sb + SB_NCG, b->groups, 4);
	put(sb + SB_BSIZE, BLOCK, 4);
	put(sb + SB_FSIZE, FRAGMENT, 4);
	put(sb + SB_FRAG, FRAGS, 4);
	put(sb + SB_MINFREE, 8, 4);
	put(sb + SB_OLD_RPS, 60, 4);
	put(sb + SB_BMASK, (uint32_t)-BLOCK, 4);
	put(sb + SB_FMASK, (uint32_t)-FRAGMENT, 4);
	put(sb + SB_BSHIFT, 12, 4);
	put(sb + SB_FSHIFT, 9, 4);
	put(sb + SB_MAXCONTIG, 1, 4);
	put(sb + SB_MAXBPG, BLOCK / b->pointer_bytes, 4);
	put(sb + SB_FRAGSHIFT, 3, 4);
	put(sb + SB_SBSIZE, SB_BYTES, 4);
	put(sb + SB_NINDIR, BLOCK / b->pointer_bytes, 4);
	put(sb + SB_INOPB, BLOCK / b->inode_bytes, 4);
	put(sb + SB_OLD_NSPF, 1, 4);
	put(sb + SB_OLD_INTERLEAVE, 1, 4);
	put(sb + SB_ID, 0x554653, 4);
	put(sb + SB_ID_SECOND, b->version, 4);
	put(sb + SB_OLD_CSADDR, b->dblk, 4);
	put(sb + SB_CSSIZE, b->summary_frags * FRAGMENT, 4);
	put(sb + SB_CGSIZE, CG_BYTES, 4);
	if (b->version == 1) {
		put(sb + SB_OLD_NPSECT, b->fpg, 4);
		put(sb + SB_OLD_NSECT, b->fpg, 4);
		put(sb + SB_OLD_SPC, b->fpg, 4);
		put(sb + SB_OLD_NCYL, b->groups, 4);
		put(sb + SB_OLD_CPG, 1, 4);
	}
	put(sb + SB_IPG, IPG, 4);
	put(sb + SB_FPG, b->fpg, 4);
	for (unsigned i = 0; i < 4; i++) {
		put(sb + SB_OLD_CSTOTAL + 4 * i, totals[i], 4);
		put(sb + SB_CSTOTAL + 8 * i, totals[i], 8);
	}
	sb[SB_CLEAN] = 1;
	sb[SB_OLD_FLAGS] = 0x80;
	bcopy("ufs-test", sb + SB_VOLNAME, 8);
	put(sb + SB_MAXBSIZE, BLOCK, 4);
	put(sb + SB_PROVIDERSIZE, size, 8);
	put(sb + SB_SBLOCKLOC, home, 8);
	put(sb + SB_SIZE, size, 8);
	put(sb + SB_DSIZE, dsize, 8);
	put(sb + SB_CSADDR, b->dblk, 8);
	put(sb + SB_AVGFILESIZE, 16384, 4);
	put(sb + SB_AVGFPDIR, 64, 4);
	if (b->version == 2) {
		put(sb + SB_METACKHASH, 7, 4);
		put(sb + SB_FLAGS, 0x200, 4);
	}
	put(sb + SB_MAXSYMLINKLEN, 15 * b->pointer_bytes, 4);
	put(sb + SB_OLD_INODEFMT, 2, 4);
	for (unsigned level = 0; level < 3; level++) {
		span *= BLOCK / b->pointer_bytes;
		maxfile += span;
	}
	put(sb + SB_MAXFILESIZE, maxfile, 8);
	put(sb + SB_QBMASK, BLOCK - 1, 8);
	put(sb + SB_QFMASK, FRAGMENT - 1, 8);
	put(sb + SB_OLD_POSTBLFORMAT, 1, 4);
	put(sb + SB_OLD_NRPOS, 1, 4);
	put(sb + SB_MAGIC, b->version == 2 ? 0x19540119 : 0x011954, 4);
	for (unsigned group = 0; group < b->groups; group++) {
		uint64_t location =
		    (uint64_t)(group * b->fpg + b->sblk) * FRAGMENT;

		put(sb + SB_SBLOCKACTUALLOC, location, 8);
		if (b->version == 2)
			hash(sb, SB_BYTES, SB_CKHASH);
		bcopy(sb, b->image->bytes + location, sizeof(sb));
	}
	put(sb + SB_SBLOCKACTUALLOC, home, 8);
	if (b->version == 2)
		hash(sb, SB_BYTES, SB_CKHASH);
	bcopy(sb, b->image->bytes + home, sizeof(sb));
}

static void
build_image(ufs_gen_image_t *image, unsigned version, unsigned groups,
    unsigned fpg, const ufs_gen_entry_t *entries, size_t count,
    ufs_gen_byte_t byte, void *argument)
{
	ufs_gen_builder_t b = { .image = image, .entries = entries,
	    .count = count, .groups = groups, .fpg = fpg, .version = version,
	    .byte = byte, .argument = argument };
	uint64_t totals[4] = { 0 };

	CHECK(version == 1 || version == 2);
	CHECK(groups > 0 && groups <= UINT32_MAX / b.fpg);
	CHECK((uint64_t)groups * b.fpg * FRAGMENT <= SIZE_MAX);
	CHECK(entries != NULL && count < (uint64_t)groups * IPG);
	b.inode_bytes = version == 2 ? 256 : 128;
	b.pointer_bytes = version == 2 ? 8 : 4;
	b.sblk = version == 2 ? 144 : 32;
	b.cblk = b.sblk + 16;
	b.iblk = b.cblk + FRAGS;
	b.dblk = b.iblk + IPG * b.inode_bytes / FRAGMENT;
	b.summary_frags = (groups * 16 + FRAGMENT - 1) / FRAGMENT;
	CHECK(b.dblk + b.summary_frags < b.fpg);
	image->length = (size_t)groups * b.fpg * FRAGMENT;
	image->bytes = calloc(1, image->length);
	b.used = calloc((size_t)groups * b.fpg, 1);
	b.nodes = calloc(count, sizeof(*b.nodes));
	CHECK(image->bytes != NULL && b.used != NULL && b.nodes != NULL);
	for (unsigned group = 0; group < groups; group++) {
		unsigned start = group == 0 ? 0 : b.sblk;

		for (unsigned j = start; j < b.dblk; j++)
			b.used[group * b.fpg + j] = 1;
	}
	for (unsigned i = 0; i < b.summary_frags; i++)
		b.used[b.dblk + i] = 1;
	b.cursor = b.dblk + b.summary_frags;
	describe_tree(&b);
	for (size_t i = 0; i < count; i++) {
		if ((entries[i].mode & MODE_MASK) == MODE_DIR)
			build_directory(&b, i);
		if (entries[i].link_to == NULL)
			build_inode(&b, i);
	}
	build_groups(&b, totals);
	build_super(&b, totals);
	for (size_t i = 0; i < count; i++)
		free(b.nodes[i].directory);
	free(b.nodes);
	free(b.used);
}

void
ufs_gen_build(ufs_gen_image_t *image, unsigned version, unsigned groups,
    const ufs_gen_entry_t *entries, size_t count, ufs_gen_byte_t byte,
    void *argument)
{
	build_image(image, version, groups, FPG, entries, count, byte, argument);
}

void
ufs_gen_build_compact(ufs_gen_image_t *image, unsigned version,
    const ufs_gen_entry_t *entries, size_t count, ufs_gen_byte_t byte,
    void *argument)
{
	build_image(image, version, 1, COMPACT_FPG, entries, count, byte,
	    argument);
}

void
ufs_gen_free(ufs_gen_image_t *image)
{
	free(image->bytes);
	bzero(image, sizeof(*image));
}
