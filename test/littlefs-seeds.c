/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 *
 * usage: test-littlefs-seeds --seed DIRECTORY
 *
 * Writes the littlefs fuzz corpus's seed volumes; not a test.
 */
#include "config.h"

#include <string.h>

#include "littlefs-gen.h"
#include "test.h"

#define SKIP_FILE_BYTES		4097
/* Index of the last of the nine 512-byte blocks that SKIP_FILE_BYTES take. */
#define SKIP_FILE_LAST		8

static void build_volume(littlefs_gen_image_t *, littlefs_gen_config_t *,
    uint32_t);
static void grow_log(littlefs_gen_image_t *);
static void start_move(littlefs_gen_image_t *, const littlefs_gen_config_t *);
static void move_superblock(littlefs_gen_image_t *);
static void write_seed(const char *, const char *, littlefs_gen_image_t *);

/* A 32 KiB volume of one version: a superblock pair before the root, a
 * directory over several pairs, an inline file with an attribute, empty files
 * and a file whose skip list has blocks of one to four pointers.
 */
static void
build_volume(littlefs_gen_image_t *image, littlefs_gen_config_t *config,
    uint32_t version)
{
	static const littlefs_gen_entry_t entries[] = {
		{ .path = "/", .directory = true },
		{ .path = "/dir", .directory = true },
		{ .path = "/dir/a", .inline_data = true, .data = "abc", .size = 3,
		  .has_attribute = true, .attribute_kind = 7,
		  .attribute = "attr", .attribute_size = 4 },
		{ .path = "/dir/b", .size = SKIP_FILE_BYTES },
		{ .path = "/dir/c", .inline_data = true },
		{ .path = "/dir/d", .inline_data = true },
		{ .path = "/dir/e", .inline_data = true }
	};
	littlefs_gen_options_t options = {
		.config = { .version = version, .block_size = 512,
		    .block_count = 64, .name_max = 255, .file_max = 65536,
		    .attr_max = 64 },
		.entries_per_pair = 2, .super_pairs = 2
	};

	littlefs_gen_build(image, &options, entries,
	    sizeof(entries) / sizeof(entries[0]), NULL, NULL);
	*config = options.config;
}

/* Rewrite the first pair of /dir as a log that grew by commits, with the
 * same entries in the end: b, then a and 0 inserted before it, then 0 and a
 * second attribute of a removed. The other seeds hold one commit a block, so
 * only this one inserts and removes entries.
 */
static void
grow_log(littlefs_gen_image_t *image)
{
	littlefs_gen_log_t log;
	uint32_t pair[2], next[2];

	littlefs_gen_pair(image, "/dir", 0, pair);
	littlefs_gen_pair(image, "/dir", 1, next);
	littlefs_gen_start(&log, image, pair[0], 10);
	littlefs_gen_file_name(&log, 0, "b");
	littlefs_gen_skip(&log, 0,
	    littlefs_gen_file_block(image, "/dir/b", SKIP_FILE_LAST),
	    SKIP_FILE_BYTES);
	littlefs_gen_tail(&log, true, next[0], next[1]);
	littlefs_gen_commit(&log, 0x500, 8);
	littlefs_gen_create(&log, 0);
	littlefs_gen_file_name(&log, 0, "a");
	littlefs_gen_inline(&log, 0, "abc", 3);
	littlefs_gen_attribute(&log, 0, 7, "attr", 4);
	littlefs_gen_attribute(&log, 0, 8, "gone", 4);
	littlefs_gen_commit(&log, 0x500, 8);
	littlefs_gen_create(&log, 0);
	littlefs_gen_file_name(&log, 0, "0");
	littlefs_gen_inline(&log, 0, "", 0);
	littlefs_gen_commit(&log, 0x500, 8);
	littlefs_gen_delete(&log, 0);
	littlefs_gen_remove_attribute(&log, 0, 8);
	littlefs_gen_commit(&log, 0x500, 8);
}

/* Rewrite the root as a power loss leaves it while /moved becomes /dir/b:
 * both names reach the file, and the global state names the root's as the
 * source still to be deleted.
 */
static void
start_move(littlefs_gen_image_t *image, const littlefs_gen_config_t *config)
{
	littlefs_gen_log_t log;
	uint32_t root[2], child[2];

	littlefs_gen_pair(image, "/", 0, root);
	littlefs_gen_pair(image, "/dir", 0, child);
	littlefs_gen_start(&log, image, root[0], 10);
	littlefs_gen_super_name(&log);
	littlefs_gen_config(&log, config);
	littlefs_gen_dir_name(&log, 1, "dir");
	littlefs_gen_directory(&log, 1, child[0], child[1]);
	littlefs_gen_file_name(&log, 2, "moved");
	littlefs_gen_skip(&log, 2,
	    littlefs_gen_file_block(image, "/dir/b", SKIP_FILE_LAST),
	    SKIP_FILE_BYTES);
	littlefs_gen_tail(&log, false, child[0], child[1]);
	/* A delete tag (type 4FF) for id 2 of the root pair. */
	littlefs_gen_state(&log, 0x4ff00000 | 2 << 10, root[0], root[1]);
	littlefs_gen_commit(&log, 0x500, 8);
}

/* Rewrite the first pair as releases before 2.6 leave it once worn: a hard
 * tail to the pair that took over the superblock entry, and no entry.
 */
static void
move_superblock(littlefs_gen_image_t *image)
{
	littlefs_gen_log_t log;
	uint32_t root[2];

	littlefs_gen_pair(image, "/", 0, root);
	for (uint32_t block = 0; block < 2; block++) {
		littlefs_gen_start(&log, image, block, 10 + block);
		littlefs_gen_tail(&log, true, root[0], root[1]);
		littlefs_gen_commit(&log, 0x500, 8);
	}
}

/* Write the image as DIRECTORY/NAME.seed and release it. */
static void
write_seed(const char *directory, const char *name, littlefs_gen_image_t *image)
{
	char path[4096];
	FILE *file;
	int length;

	length = snprintf(path, sizeof(path), "%s/%s.seed", directory, name);
	CHECK(length > 0 && (size_t)length < sizeof(path));
	file = fopen(path, "wb");
	CHECK(file != NULL);
	CHECK(fwrite(image->bytes, 1, image->length, file) == image->length);
	CHECK(fclose(file) == 0);
	littlefs_gen_free(image);
}

int
main(int argc, char **argv)
{
	littlefs_gen_config_t config;
	littlefs_gen_image_t image;

	if (argc != 3 || strcmp(argv[1], "--seed") != 0) {
		fprintf(stderr, "usage: test-littlefs-seeds --seed DIRECTORY\n");
		return (1);
	}
	build_volume(&image, &config, 0x00020000);
	write_seed(argv[2], "v2.0", &image);
	build_volume(&image, &config, 0x00020001);
	write_seed(argv[2], "v2.1", &image);
	build_volume(&image, &config, 0x00020000);
	grow_log(&image);
	write_seed(argv[2], "commits", &image);
	build_volume(&image, &config, 0x00020000);
	start_move(&image, &config);
	write_seed(argv[2], "move", &image);
	build_volume(&image, &config, 0x00020000);
	move_superblock(&image);
	write_seed(argv[2], "moved-super", &image);
	return (0);
}
