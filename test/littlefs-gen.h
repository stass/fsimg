/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_TEST_LITTLEFS_GEN_H
#define FSIMG_TEST_LITTLEFS_GEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct littlefs_gen_tree littlefs_gen_tree_t;
typedef struct littlefs_gen_image {
	unsigned char	*bytes;
	size_t		 length;
	uint32_t	 block_size;
	uint32_t	 block_count;
	unsigned char	 fill;
	littlefs_gen_tree_t *tree;
} littlefs_gen_image_t;

typedef struct littlefs_gen_log {
	littlefs_gen_image_t *image;
	uint32_t	 block;
	size_t		 offset;
	uint32_t	 previous;
	uint32_t	 crc;
} littlefs_gen_log_t;

typedef struct littlefs_gen_config {
	uint32_t	 version;
	uint32_t	 block_size;
	uint32_t	 block_count;
	uint32_t	 name_max;
	uint32_t	 file_max;
	uint32_t	 attr_max;
} littlefs_gen_config_t;

/*
 * init uses 0xff for unwritten bytes; init_fill permits other erased values.
 * bytes is allocated here and owned by the caller. free releases bytes and
 * lookup storage; release the whole image before initializing it again.
 */
void littlefs_gen_init(littlefs_gen_image_t *, uint32_t, uint32_t);
void littlefs_gen_init_fill(littlefs_gen_image_t *, uint32_t, uint32_t,
    unsigned char);
void littlefs_gen_free(littlefs_gen_image_t *);
void littlefs_gen_start(littlefs_gen_log_t *, littlefs_gen_image_t *,
    uint32_t, uint32_t);
size_t littlefs_gen_offset(const littlefs_gen_log_t *);
/* raw_length and supplied size are independent; invalid sets bit 31. */
void littlefs_gen_tag_raw(littlefs_gen_log_t *, unsigned, unsigned, unsigned,
    bool, const void *, size_t);
void littlefs_gen_tag(littlefs_gen_log_t *, unsigned, unsigned,
    const void *, size_t);
void littlefs_gen_raw(littlefs_gen_log_t *, const void *, size_t);
void littlefs_gen_commit(littlefs_gen_log_t *, unsigned, size_t);
/* CRC covers count bytes starting at following_offset in this block. */
void littlefs_gen_forward_crc(littlefs_gen_log_t *, size_t, uint32_t);
/* Repairs commit CRCs, not forward CRC payloads; stops at an invalid tag
 * or a span that crosses the block boundary. */
void littlefs_gen_reseal(littlefs_gen_image_t *, uint32_t);
void littlefs_gen_super_name(littlefs_gen_log_t *);
void littlefs_gen_config(littlefs_gen_log_t *, const littlefs_gen_config_t *);
void littlefs_gen_file_name(littlefs_gen_log_t *, unsigned, const char *);
void littlefs_gen_dir_name(littlefs_gen_log_t *, unsigned, const char *);
void littlefs_gen_directory(littlefs_gen_log_t *, unsigned, uint32_t, uint32_t);
void littlefs_gen_inline(littlefs_gen_log_t *, unsigned, const void *, size_t);
void littlefs_gen_skip(littlefs_gen_log_t *, unsigned, uint32_t, uint32_t);
void littlefs_gen_create(littlefs_gen_log_t *, unsigned);
void littlefs_gen_delete(littlefs_gen_log_t *, unsigned);
void littlefs_gen_attribute(littlefs_gen_log_t *, unsigned, unsigned,
    const void *, size_t);
void littlefs_gen_remove_attribute(littlefs_gen_log_t *, unsigned, unsigned);
void littlefs_gen_tail(littlefs_gen_log_t *, bool, uint32_t, uint32_t);
void littlefs_gen_state(littlefs_gen_log_t *, uint32_t, uint32_t, uint32_t);

typedef unsigned char (*littlefs_gen_byte_t)(void *, size_t, uint64_t);
typedef struct littlefs_gen_entry {
	const char	*path;
	bool		 directory;
	bool		 inline_data;
	const void	*data;		/* NULL supplies zeros */
	uint32_t	 size;
	bool		 has_attribute;
	unsigned	 attribute_kind;
	const void	*attribute;
	size_t		 attribute_size;
} littlefs_gen_entry_t;

typedef struct littlefs_gen_options {
	littlefs_gen_config_t config; /* version is 0x00020000 or 0x00020001 */
	unsigned	 entries_per_pair; /* 1..1023, includes superblock */
	unsigned	 super_pairs;	/* 1 means root at 0,1 */
	unsigned	 current;	/* 0 or 1; overridden by currents */
	const unsigned char *currents; /* one per pair, in list order */
} littlefs_gen_options_t;

/*
 * Root is entries[0], path "/", a directory. Parents precede children.
 * Unique paths are validated and children sorted in the format's name order,
 * a name after every longer name it is a prefix of.
 * Space and entry limits fail CHECK. No driver code or headers are used.
 * Callback, when present, replaces file data (including inline content).
 */
void littlefs_gen_build(littlefs_gen_image_t *, const littlefs_gen_options_t *,
    const littlefs_gen_entry_t *, size_t, littlefs_gen_byte_t, void *);
/* Root pair indexes start at the root, after any superblock-only pairs. */
void littlefs_gen_pair(const littlefs_gen_image_t *, const char *, size_t,
    uint32_t[2]);
uint32_t littlefs_gen_file_block(const littlefs_gen_image_t *, const char *,
    size_t);
unsigned littlefs_gen_entry_id(const littlefs_gen_image_t *, const char *);

#endif
