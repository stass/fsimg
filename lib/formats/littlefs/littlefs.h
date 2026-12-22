/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_LITTLEFS_H
#define FSIMG_LITTLEFS_H

#include "reader.h"

/*
 * The littlefs version 2 driver (specs/design-littlefs.md and
 * specs/design-littlefs-driver.md). A volume is N equal blocks. A block
 * address counts blocks from the start of the volume; an offset in a block
 * counts bytes from the block's start; a volume offset counts bytes from the
 * volume's start. littlefs_block_offset() is the one conversion.
 */
/* The largest block 1 the probe looks for, and the commit of a moved
 * superblock at its start, whose content is at most 36 bytes.
 */
#define LITTLEFS_PROBE_BYTES	65600u
#define LITTLEFS_BLOCK_MIN	128u	/* bytes, the reference's lower bound */
#define LITTLEFS_DISCOVERY_MAX	(UINT32_C(1) << 30)
#define LITTLEFS_ADDRESS_NULL	UINT32_C(0xffffffff)
#define LITTLEFS_BLOCKS_MAX	UINT32_C(0xfffffffe)
#define LITTLEFS_VERSION_2_0	UINT32_C(0x00020000)
#define LITTLEFS_VERSION_2_1	UINT32_C(0x00020001)

/* The superblock's defaults, which a zero field also stands for. */
#define LITTLEFS_NAME_MAX	1022u
#define LITTLEFS_NAME_DEFAULT	255u
#define LITTLEFS_FILE_MAX	UINT32_C(0x7fffffff)
#define LITTLEFS_ATTRIBUTE_MAX	1022u

/* The first tag of a superblock block and its data. */
#define LITTLEFS_SUPER_TAG	UINT32_C(0x0ff00008)
#define LITTLEFS_MAGIC		"littlefs"
#define LITTLEFS_MAGIC_BYTES	8u
#define LITTLEFS_CONFIG_BYTES	24u
/* The first tag of a first pair the superblock was moved out of. */
#define LITTLEFS_TAIL_TAG	UINT32_C(0x601ffc08)
/* The start of a version 1 superblock block that names it. */
#define LITTLEFS_VERSION_1_BYTES 48u

/* Bytes of the other fixed-size items of a log. */
#define LITTLEFS_REVISION_BYTES	4u
#define LITTLEFS_TAG_BYTES	4u
#define LITTLEFS_CRC_BYTES	4u
#define LITTLEFS_FORWARD_BYTES	8u
#define LITTLEFS_PAIR_BYTES	8u
#define LITTLEFS_SKIP_BYTES	8u
#define LITTLEFS_STATE_BYTES	12u
#define LITTLEFS_INLINE_MAX	1022u

/* Ids run from 0 to 1022, so a pair holds at most 1023 entries. */
#define LITTLEFS_IDS_MAX	1023u
#define LITTLEFS_ID_NONE	0x3ffu
#define LITTLEFS_LENGTH_NONE	0x3ffu
#define LITTLEFS_ATTRIBUTE_KINDS 256u

/* A tag is read through a window of this many bytes, more than any tag's. */
#define LITTLEFS_WINDOW_BYTES	4096u

/* A skip-list block has at most 25 pointers, and a search 48 hops. */
#define LITTLEFS_LEVELS_MAX	25u
#define LITTLEFS_PATH_MAX	64u

typedef enum littlefs_type {
	LITTLEFS_TYPE_FILE = 0x001,
	LITTLEFS_TYPE_DIRECTORY = 0x002,
	LITTLEFS_TYPE_SUPER = 0x0ff,
	LITTLEFS_TYPE_DIRECTORY_PAIR = 0x200,
	LITTLEFS_TYPE_INLINE = 0x201,
	LITTLEFS_TYPE_SKIP_LIST = 0x202,
	LITTLEFS_TYPE_ATTRIBUTE = 0x300,	/* to 0x3ff: the low byte is
						 * the attribute's kind */
	LITTLEFS_TYPE_CREATE = 0x401,
	LITTLEFS_TYPE_DELETE = 0x4ff,
	LITTLEFS_TYPE_CRC = 0x500,		/* and 0x501, whose low bit is
						 * the next tag's bit 31 */
	LITTLEFS_TYPE_FORWARD_CRC = 0x5ff,
	LITTLEFS_TYPE_SOFT_TAIL = 0x600,
	LITTLEFS_TYPE_HARD_TAIL = 0x601,
	LITTLEFS_TYPE_STATE = 0x7ff
} littlefs_type_t;

/* A tag's fields. length is the stored field; a removal's 3ff has no data. */
typedef struct littlefs_tag {
	uint16_t	 type;
	uint16_t	 id;
	uint16_t	 length;
} littlefs_tag_t;

/* The two block addresses of a metadata pair, in the order recorded. */
typedef struct littlefs_pair {
	uint32_t	 block[2];
} littlefs_pair_t;

/* The superblock's configuration, with zero maxima replaced by defaults. */
typedef struct littlefs_config {
	uint32_t	 version;
	uint32_t	 block_bytes;
	uint32_t	 blocks;
	uint32_t	 name_max;
	uint32_t	 file_max;
	uint32_t	 attribute_max;
} littlefs_config_t;

/* The global state: the XOR of every pair's delta. */
typedef struct littlefs_state {
	bool		 move;		/* the entry move_id of move_pair is
					 * the stale source of a move */
	bool		 out_of_step;	/* the list and the tree may disagree */
	bool		 low_bits;	/* bits a volume stores as zero are set */
	uint16_t	 move_id;
	littlefs_pair_t	 move_pair;
} littlefs_state_t;

/* Inline content: size bytes at offset at of the block. */
typedef struct littlefs_inline {
	uint32_t	 at;
	uint32_t	 size;
} littlefs_inline_t;

/* A skip list: its last block and the file's size. */
typedef struct littlefs_skip {
	uint32_t	 head;
	uint32_t	 size;
} littlefs_skip_t;

/*
 * One entry of a pair, all positions inside the current block. struct_type
 * says which structure it has: a directory's first pair, inline content or a
 * skip list.
 */
typedef struct littlefs_slot {
	uint32_t	 name_at;
	union {
		littlefs_pair_t	 pair;
		littlefs_inline_t content;
		littlefs_skip_t	 skip;
	};
	uint16_t	 name_length;
	uint16_t	 struct_type;	/* 0: none */
	uint16_t	 type;		/* 0: no name */
	bool		 name_bad;	/* no component: see name_component() */
	unsigned char	 attributes[LITTLEFS_ATTRIBUTE_KINDS / 8];
} littlefs_slot_t;

/*
 * The current state of one pair, the only form in which the driver sees
 * metadata. order is a permutation of the slot numbers: its first count
 * elements are the entries by id and the rest are free slots, so inserting or
 * deleting an entry moves elements of order and never a slot.
 */
typedef struct littlefs_table {
	littlefs_pair_t	 pair;
	uint32_t	 block;		/* the current one of the two */
	bool		 torn;
	const char	*torn_reason;	/* a static phrase, when torn */
	bool		 has_tail;
	bool		 hard_tail;
	littlefs_pair_t	 tail;
	unsigned char	 state[LITTLEFS_STATE_BYTES];
	uint16_t	 attribute_longest;
	uint16_t	 count;		/* 0 until a load succeeds */
	uint16_t	 order[LITTLEFS_IDS_MAX];
	littlefs_slot_t	 slots[LITTLEFS_IDS_MAX];
} littlefs_table_t;

/* The current entry, decoded from its prepared record by replay. */
typedef struct littlefs_entry {
	uint16_t	 struct_type;
	littlefs_pair_t	 pair;		/* a directory's first pair */
	uint64_t	 inline_at;	/* inline content's volume offset */
	uint32_t	 head;		/* a skip list's last block */
	uint32_t	 size;		/* of a file */
} littlefs_entry_t;

/* A file block's index in its file and its address on the volume. */
typedef struct littlefs_hop {
	uint32_t	 index;
	uint32_t	 address;
} littlefs_hop_t;

typedef struct littlefs_verifier littlefs_verifier_t;

/*
 * What a walk of the metadata list has learned so far. config and root are
 * the last superblock copy's met, and final once the superblock chain ends.
 */
typedef struct littlefs_list {
	littlefs_config_t config;
	littlefs_pair_t	 root;		/* the root's first pair */
	uint32_t	 pairs;
	uint32_t	 chain_pairs;	/* of the superblock chain */
	uint32_t	 torn_pairs;
} littlefs_list_t;

/*
 * The reader's state. The block size is fixed first and the rest of config
 * once open has walked the list; until then config holds the widest limits.
 * blocks_present counts the whole blocks of the volume the input holds.
 */
typedef struct fsimg_littlefs_reader {
	littlefs_config_t config;
	uint32_t	 blocks_present;
	littlefs_pair_t	 root;		/* the root's first pair */
	littlefs_state_t state;
	fsimg_bitset_t	*claimed;	/* blocks of the pairs the walk entered */
	littlefs_entry_t current;
	/* The kept search path of the skip list that starts at path[0]. */
	littlefs_hop_t	 path[LITTLEFS_PATH_MAX];
	unsigned	 path_length;
	littlefs_verifier_t *verifier;	/* while verification runs */
	/* The log window: window_length bytes of the volume at window_at. */
	uint64_t	 window_at;
	size_t		 window_length;
	unsigned char	 window[LITTLEFS_WINDOW_BYTES];
	littlefs_table_t table;
} fsimg_littlefs_reader_t;

extern const fsimg_reader_ops_t fsimg_littlefs_reader_ops;

/* codec.c: pure functions, shared by the reader and the writer. */
uint32_t	littlefs_crc(uint32_t, const void *, size_t);
#define LITTLEFS_CRC_SEED	UINT32_C(0xffffffff)
littlefs_tag_t	littlefs_tag_decode(uint32_t);
uint32_t	littlefs_tag_encode(unsigned, unsigned, unsigned);
size_t		littlefs_tag_data(littlefs_tag_t);
littlefs_pair_t	littlefs_pair_decode(const unsigned char *);
bool		littlefs_pair_null(littlefs_pair_t);
bool		littlefs_pair_overlaps(littlefs_pair_t, littlefs_pair_t);
bool		littlefs_revision_newer(uint32_t, uint32_t);
fsimg_status_t	littlefs_config_decode(const unsigned char *,
		    littlefs_config_t *, const char **);
void		littlefs_config_encode(const littlefs_config_t *,
		    unsigned char *);
bool		littlefs_state_decode(const unsigned char *,
		    littlefs_state_t *);
int		littlefs_name_compare(const void *, size_t, const void *,
		    size_t);
bool		littlefs_tail_start(const unsigned char *, size_t);
bool		littlefs_version_1(const unsigned char *);
unsigned	littlefs_skip_pointers(uint32_t);
uint32_t	littlefs_skip_capacity(uint32_t, uint32_t);
uint32_t	littlefs_skip_locate(uint32_t, uint32_t, uint32_t *);
uint32_t	littlefs_skip_blocks(uint32_t, uint32_t);
unsigned	littlefs_skip_hop(uint32_t, uint32_t);

/* log.c: metadata blocks. */
fsimg_status_t	littlefs_block_size(fsimg_reader_t *, uint32_t *, bool *,
		    fsimg_error_t *);
fsimg_status_t	littlefs_pair_check(const fsimg_reader_t *, littlefs_pair_t,
		    uint32_t, fsimg_error_t *);
fsimg_status_t	littlefs_pair_load(fsimg_reader_t *, littlefs_pair_t,
		    fsimg_error_t *);
fsimg_status_t	littlefs_table_limits(const fsimg_reader_t *,
		    const littlefs_config_t *, fsimg_error_t *);
const littlefs_slot_t *littlefs_table_entry(const littlefs_table_t *,
		    unsigned);
fsimg_status_t	littlefs_log_bytes(fsimg_reader_t *, uint64_t, size_t,
		    const unsigned char **, fsimg_error_t *);

/* read.c: open, the list walk and the helpers every file uses. */
fsimg_littlefs_reader_t *littlefs_reader(const fsimg_reader_t *);
fsimg_status_t	littlefs_reject(fsimg_error_t *, fsimg_status_t,
		    const char *);
uint64_t	littlefs_block_offset(const fsimg_littlefs_reader_t *,
		    uint32_t);
void		littlefs_geometry_set(fsimg_reader_t *, uint32_t);
/* What a list walk does with each pair, which is loaded in the table. */
typedef fsimg_status_t (*littlefs_list_visit_t)(fsimg_reader_t *,
		    const littlefs_list_t *, void *, fsimg_error_t *);
fsimg_status_t	littlefs_list_walk(fsimg_reader_t *, littlefs_list_visit_t,
		    void *, littlefs_list_t *, fsimg_error_t *);

/* directory.c */
fsimg_status_t	littlefs_prepare(fsimg_reader_t *, fsimg_directory_build_t *,
		    fsimg_error_t *);
fsimg_status_t	littlefs_replay(fsimg_reader_t *, const char *,
		    const unsigned char *, size_t, fsimg_error_t *);
fsimg_status_t	littlefs_keys(fsimg_reader_t *, const char *,
		    const unsigned char *, size_t, fsimg_directory_keys_t *,
		    fsimg_error_t *);
fsimg_status_t	littlefs_key(fsimg_reader_t *, const char *, unsigned char *,
		    size_t *, fsimg_error_t *);

/* content.c */
fsimg_status_t	littlefs_resolve(fsimg_reader_t *, uint64_t, fsimg_extent_t *,
		    fsimg_error_t *);
fsimg_status_t	littlefs_data_check(const fsimg_reader_t *, littlefs_hop_t,
		    fsimg_error_t *);
fsimg_status_t	littlefs_skip_read(fsimg_reader_t *, littlefs_hop_t, unsigned,
		    unsigned, uint32_t *, fsimg_error_t *);

/* verify.c: full verification, and what prepare reports to it: each pair it
 * loads, and whether the pair is its directory's first.
 */
fsimg_status_t	littlefs_verify(fsimg_reader_t *, unsigned,
		    fsimg_verify_report_t *, fsimg_error_t *);
fsimg_status_t	littlefs_verify_pair(fsimg_reader_t *, bool, fsimg_error_t *);

#endif
