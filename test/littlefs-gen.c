/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "littlefs-gen.h"
#include "test.h"

typedef struct littlefs_gen_node {
	const char	*path;
	size_t		 parent;
	size_t		 pair;
	size_t		 entry_pair;
	size_t		 pairs;
	unsigned	 id;
	uint32_t	*blocks;
	size_t		 block_count;
} littlefs_gen_node_t;

typedef struct littlefs_gen_pair_record {
	uint32_t	 blocks[2];
	size_t		 directory;
	bool		 super;
} littlefs_gen_pair_record_t;

struct littlefs_gen_tree {
	littlefs_gen_node_t *nodes;
	size_t		 count;
	littlefs_gen_pair_record_t *pairs;
	size_t		 pair_count;
};

static int name_order(const char *, const char *);
static void put32(unsigned char *, uint32_t);
static uint32_t crc_bytes(uint32_t, const void *, size_t);
static unsigned pointers(size_t);
static size_t find_node(const littlefs_gen_image_t *, const char *);

static void
put32(unsigned char *p, uint32_t value)
{
	for (unsigned i = 0; i < 4; i++)
		p[i] = value >> (8 * i);
}

/* Reflected polynomial, initial all ones, no final complement. */
static uint32_t
crc_bytes(uint32_t crc, const void *data, size_t size)
{
	const unsigned char *p = data;

	for (size_t i = 0; i < size; i++) {
		crc ^= p[i];
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1) != 0 ? 0xedb88320 : 0);
	}
	return (crc);
}

void
littlefs_gen_init_fill(littlefs_gen_image_t *image, uint32_t size,
    uint32_t count, unsigned char fill)
{
	CHECK(size >= 128 && count >= 2 && count < UINT32_MAX);
	CHECK(count <= SIZE_MAX / size);
	bzero(image, sizeof(*image));
	image->block_size = size;
	image->block_count = count;
	image->length = (size_t)size * count;
	image->fill = fill;
	image->bytes = malloc(image->length);
	CHECK(image->bytes != NULL);
	memset(image->bytes, fill, image->length);
}

void
littlefs_gen_init(littlefs_gen_image_t *image, uint32_t size, uint32_t count)
{
	littlefs_gen_init_fill(image, size, count, 0xff);
}

void
littlefs_gen_free(littlefs_gen_image_t *image)
{
	if (image->tree != NULL) {
		for (size_t i = 0; i < image->tree->count; i++) {
			free((char *)image->tree->nodes[i].path);
			free(image->tree->nodes[i].blocks);
		}
		free(image->tree->nodes);
		free(image->tree->pairs);
		free(image->tree);
	}
	free(image->bytes);
	bzero(image, sizeof(*image));
}

void
littlefs_gen_start(littlefs_gen_log_t *log, littlefs_gen_image_t *image,
    uint32_t block, uint32_t revision)
{
	unsigned char *p;

	CHECK(block < image->block_count);
	p = image->bytes + (size_t)block * image->block_size;
	memset(p, image->fill, image->block_size);
	put32(p, revision);
	*log = (littlefs_gen_log_t){ .image = image, .block = block,
	    .offset = 4, .previous = UINT32_MAX,
	    .crc = crc_bytes(UINT32_MAX, p, 4) };
}

size_t
littlefs_gen_offset(const littlefs_gen_log_t *log)
{
	return (log->offset);
}

void
littlefs_gen_raw(littlefs_gen_log_t *log, const void *data, size_t size)
{
	unsigned char *p;

	CHECK(log->offset <= log->image->block_size);
	CHECK(size <= log->image->block_size - log->offset);
	CHECK(size == 0 || data != NULL);
	p = log->image->bytes + (size_t)log->block *
	    log->image->block_size + log->offset;
	if (size != 0)
		bcopy(data, p, size);
	log->crc = crc_bytes(log->crc, p, size);
	log->offset += size;
}

void
littlefs_gen_tag_raw(littlefs_gen_log_t *log, unsigned type, unsigned id,
    unsigned length, bool invalid, const void *data, size_t size)
{
	unsigned char stored[4];
	uint32_t tag, encoded;

	CHECK(type <= 0x7ff && id <= 0x3ff && length <= 0x3ff);
	tag = (uint32_t)type << 20 | id << 10 | length;
	if (invalid)
		tag |= 0x80000000;
	encoded = tag ^ log->previous;
	for (unsigned i = 0; i < 4; i++)
		stored[i] = encoded >> (24 - 8 * i);
	littlefs_gen_raw(log, stored, 4);
	littlefs_gen_raw(log, data, size);
	log->previous = tag;
}

void
littlefs_gen_tag(littlefs_gen_log_t *log, unsigned type, unsigned id,
    const void *data, size_t size)
{
	CHECK(size <= 1022);
	littlefs_gen_tag_raw(log, type, id, size, false, data, size);
}

void
littlefs_gen_commit(littlefs_gen_log_t *log, unsigned type, size_t padding)
{
	unsigned char bytes[4];
	uint32_t crc;

	CHECK(type == 0x500 || type == 0x501);
	CHECK(padding <= 1018);
	CHECK(log->offset <= log->image->block_size);
	CHECK(8 + padding <= log->image->block_size - log->offset);
	littlefs_gen_tag_raw(log, type, 0x3ff, 4 + padding, false, NULL, 0);
	crc = log->crc;
	put32(bytes, crc);
	littlefs_gen_raw(log, bytes, 4);
	/* Padding is initialized by start and is excluded from both CRCs. */
	log->offset += padding;
	log->previous ^= (type & 1) << 31;
	log->crc = UINT32_MAX;
}

void
littlefs_gen_forward_crc(littlefs_gen_log_t *log, size_t following_offset,
    uint32_t count)
{
	unsigned char bytes[8];

	CHECK(following_offset <= log->image->block_size);
	CHECK(count <= log->image->block_size - following_offset);
	put32(bytes, count);
	put32(bytes + 4, crc_bytes(UINT32_MAX, log->image->bytes +
	    (size_t)log->block * log->image->block_size + following_offset, count));
	littlefs_gen_tag(log, 0x5ff, 0x3ff, bytes, sizeof(bytes));
}

/* Walk lengths as stored, even when the semantic type has a wrong length. */
void
littlefs_gen_reseal(littlefs_gen_image_t *image, uint32_t block)
{
	unsigned char *p;
	size_t offset = 4, length;
	uint32_t previous = UINT32_MAX, crc, tag;

	CHECK(block < image->block_count);
	p = image->bytes + (size_t)block * image->block_size;
	crc = crc_bytes(UINT32_MAX, p, 4);
	while (image->block_size - offset >= 4) {
		tag = (uint32_t)p[offset] << 24 |
		    (uint32_t)p[offset + 1] << 16 |
		    (uint32_t)p[offset + 2] << 8 | p[offset + 3];
		tag ^= previous;
		if ((tag & 0x80000000) != 0)
			break;
		length = tag & 0x3ff;
		if (length == 0x3ff)
			length = 0;
		if (length > image->block_size - offset - 4)
			break;
		crc = crc_bytes(crc, p + offset, 4);
		if ((tag >> 20) == 0x500 || (tag >> 20) == 0x501) {
			if (length < 4)
				break;
			put32(p + offset + 4, crc);
			crc = UINT32_MAX;
			previous = tag ^ ((tag & 0x100000) << 11);
		} else {
			crc = crc_bytes(crc, p + offset + 4, length);
			previous = tag;
		}
		offset += 4 + length;
	}
}

void
littlefs_gen_super_name(littlefs_gen_log_t *log)
{
	littlefs_gen_tag(log, 0xff, 0, "littlefs", 8);
}

void
littlefs_gen_config(littlefs_gen_log_t *log, const littlefs_gen_config_t *c)
{
	unsigned char bytes[24];

	put32(bytes, c->version);
	put32(bytes + 4, c->block_size);
	put32(bytes + 8, c->block_count);
	put32(bytes + 12, c->name_max);
	put32(bytes + 16, c->file_max);
	put32(bytes + 20, c->attr_max);
	/* The superblock configuration occupies its inline structure tag. */
	littlefs_gen_tag(log, 0x201, 0, bytes, sizeof(bytes));
}

void
littlefs_gen_file_name(littlefs_gen_log_t *log, unsigned id, const char *name)
{
	littlefs_gen_tag(log, 1, id, name, strlen(name));
}

void
littlefs_gen_dir_name(littlefs_gen_log_t *log, unsigned id, const char *name)
{
	littlefs_gen_tag(log, 2, id, name, strlen(name));
}

void
littlefs_gen_inline(littlefs_gen_log_t *log, unsigned id, const void *p,
    size_t size)
{
	littlefs_gen_tag(log, 0x201, id, p, size);
}

void
littlefs_gen_skip(littlefs_gen_log_t *log, unsigned id, uint32_t head,
    uint32_t size)
{
	unsigned char bytes[8];

	put32(bytes, head);
	put32(bytes + 4, size);
	littlefs_gen_tag(log, 0x202, id, bytes, sizeof(bytes));
}

void
littlefs_gen_directory(littlefs_gen_log_t *log, unsigned id, uint32_t a,
    uint32_t b)
{
	unsigned char bytes[8];

	put32(bytes, a);
	put32(bytes + 4, b);
	littlefs_gen_tag(log, 0x200, id, bytes, sizeof(bytes));
}

void
littlefs_gen_create(littlefs_gen_log_t *log, unsigned id)
{
	littlefs_gen_tag(log, 0x401, id, NULL, 0);
}

void
littlefs_gen_delete(littlefs_gen_log_t *log, unsigned id)
{
	littlefs_gen_tag(log, 0x4ff, id, NULL, 0);
}

void
littlefs_gen_attribute(littlefs_gen_log_t *log, unsigned id, unsigned kind,
    const void *p, size_t size)
{
	CHECK(kind <= 255);
	littlefs_gen_tag(log, 0x300 + kind, id, p, size);
}

void
littlefs_gen_remove_attribute(littlefs_gen_log_t *log, unsigned id,
    unsigned kind)
{
	CHECK(kind <= 255);
	littlefs_gen_tag_raw(log, 0x300 + kind, id, 1023, false, NULL, 0);
}

void
littlefs_gen_tail(littlefs_gen_log_t *log, bool hard, uint32_t a, uint32_t b)
{
	unsigned char bytes[8];

	put32(bytes, a);
	put32(bytes + 4, b);
	littlefs_gen_tag(log, hard ? 0x601 : 0x600, 0x3ff, bytes, 8);
}

void
littlefs_gen_state(littlefs_gen_log_t *log, uint32_t word, uint32_t a,
    uint32_t b)
{
	unsigned char bytes[12];

	put32(bytes, word);
	put32(bytes + 4, a);
	put32(bytes + 8, b);
	littlefs_gen_tag(log, 0x7ff, 0x3ff, bytes, 12);
}

static unsigned
pointers(size_t block)
{
	unsigned count = 0;

	if (block == 0)
		return (0);
	do {
		count++;
		if ((block & 1) != 0)
			break;
		block >>= 1;
	} while (block != 0);
	return (count);
}

static size_t
find_node(const littlefs_gen_image_t *image, const char *path)
{
	CHECK(image->tree != NULL && path != NULL);
	for (size_t i = 0; i < image->tree->count; i++) {
		if (strcmp(image->tree->nodes[i].path, path) == 0)
			return (i);
	}
	CHECK(false);
	return (0);
}

void
littlefs_gen_pair(const littlefs_gen_image_t *image, const char *path,
    size_t index, uint32_t blocks[2])
{
	size_t entry = find_node(image, path);
	littlefs_gen_node_t *node = &image->tree->nodes[entry];

	CHECK(index < node->pairs);
	bcopy(image->tree->pairs[node->pair + index].blocks, blocks,
	    2 * sizeof(*blocks));
}

uint32_t
littlefs_gen_file_block(const littlefs_gen_image_t *image, const char *path,
    size_t index)
{
	size_t entry = find_node(image, path);
	littlefs_gen_node_t *node = &image->tree->nodes[entry];

	CHECK(index < node->block_count);
	return (node->blocks[index]);
}

unsigned
littlefs_gen_entry_id(const littlefs_gen_image_t *image, const char *path)
{
	size_t entry = find_node(image, path);

	return (image->tree->nodes[entry].id);
}

static size_t add_pair(littlefs_gen_tree_t *, size_t, bool, size_t);
static void describe_entries(littlefs_gen_tree_t *,
    const littlefs_gen_entry_t *, size_t, const littlefs_gen_config_t *);
static void plan_pairs(littlefs_gen_tree_t *, const littlefs_gen_entry_t *,
    const littlefs_gen_options_t *);
static void build_files(littlefs_gen_image_t *, const littlefs_gen_entry_t *,
    littlefs_gen_byte_t, void *, unsigned char *);
static void emit_pairs(littlefs_gen_image_t *, const littlefs_gen_entry_t *,
    const littlefs_gen_options_t *, littlefs_gen_byte_t, void *);

static size_t
add_pair(littlefs_gen_tree_t *tree, size_t directory, bool super, size_t limit)
{
	size_t index = tree->pair_count;

	CHECK(index < limit);
	tree->pairs[index].directory = directory;
	tree->pairs[index].super = super;
	tree->pair_count++;
	return (index);
}

static void
describe_entries(littlefs_gen_tree_t *tree, const littlefs_gen_entry_t *entries,
    size_t count, const littlefs_gen_config_t *c)
{
	uint32_t name_max = c->name_max == 0 ? 255 : c->name_max;
	uint32_t file_max = c->file_max == 0 ? INT32_MAX : c->file_max;
	uint32_t attr_max = c->attr_max == 0 ? 1022 : c->attr_max;

	CHECK(entries != NULL && count > 0);
	CHECK(entries[0].path != NULL && strcmp(entries[0].path, "/") == 0);
	CHECK(entries[0].directory && !entries[0].has_attribute);
	for (size_t i = 0; i < count; i++) {
		const littlefs_gen_entry_t *e = &entries[i];
		littlefs_gen_node_t *node = &tree->nodes[i];
		const char *slash;
		size_t length, parent_length;
		bool found = i == 0;

		CHECK(e->path != NULL && e->path[0] == '/');
		length = strlen(e->path);
		node->path = malloc(length + 1);
		CHECK(node->path != NULL);
		bcopy(e->path, (char *)node->path, length + 1);
		CHECK(!e->directory || e->size == 0);
		CHECK(e->size <= file_max);
		CHECK(!e->inline_data || e->size <= 1022);
		if (e->has_attribute) {
			CHECK(e->attribute_kind <= 255);
			CHECK(e->attribute_size <= attr_max);
			CHECK(e->attribute_size == 0 || e->attribute != NULL);
		}
		if (i == 0)
			continue;
		slash = strrchr(e->path, '/');
		CHECK(slash[1] != '\0' && strlen(slash + 1) <= name_max);
		CHECK(strcmp(slash + 1, ".") != 0);
		CHECK(strcmp(slash + 1, "..") != 0);
		parent_length = slash == e->path ? 1 : (size_t)(slash - e->path);
		for (size_t j = 0; j < i; j++) {
			CHECK(strcmp(e->path, entries[j].path) != 0);
			if (strlen(entries[j].path) != parent_length ||
			    strncmp(entries[j].path, e->path, parent_length) != 0)
				continue;
			CHECK(entries[j].directory);
			node->parent = j;
			found = true;
		}
		CHECK(found);
	}
}

/*
 * Choose children in name order without a global comparator or shared state.
 * Each pair reserves room for a tail and a seal, whether or not it needs one.
 * This keeps the fitting rule independent of later directories in the list.
 */
static void
plan_pairs(littlefs_gen_tree_t *tree, const littlefs_gen_entry_t *entries,
    const littlefs_gen_options_t *options)
{
	size_t limit = options->config.block_count / 2;
	size_t reserve = options->config.version == 0x20001 ? 32 : 20;

	for (unsigned i = 1; i < options->super_pairs; i++)
		add_pair(tree, 0, true, limit);
	for (size_t dir = 0; dir < tree->count; dir++) {
		littlefs_gen_node_t *directory = &tree->nodes[dir];
		size_t used, pair;
		unsigned id;
		const char *previous = NULL;

		if (!entries[dir].directory)
			continue;
		pair = add_pair(tree, dir, dir == 0, limit);
		directory->pair = pair;
		directory->pairs = 1;
		used = reserve + (dir == 0 ? 40 : 0) + 4;
		id = dir == 0 ? 1 : 0;
		for (;;) {
			size_t child = SIZE_MAX, need;
			const littlefs_gen_entry_t *e;
			const char *name;

			for (size_t i = 1; i < tree->count; i++) {
				const char *candidate;

				if (tree->nodes[i].parent != dir)
					continue;
				candidate = strrchr(entries[i].path, '/') + 1;
				if (previous != NULL && name_order(candidate, previous) <= 0)
					continue;
				if (child == SIZE_MAX || name_order(candidate,
				    strrchr(entries[child].path, '/') + 1) < 0)
					child = i;
			}
			if (child == SIZE_MAX)
				break;
			e = &entries[child];
			name = strrchr(e->path, '/') + 1;
			need = 8 + strlen(name) +
			    (!e->directory && e->inline_data ? e->size : 8);
			if (e->has_attribute)
				need += 4 + e->attribute_size;
			CHECK(need <= options->config.block_size - reserve - 4);
			if (id == options->entries_per_pair ||
			    need > options->config.block_size - used) {
				pair = add_pair(tree, dir, false, limit);
				directory->pairs++;
				used = reserve + 4;
				id = 0;
			}
			tree->nodes[child].entry_pair = pair;
			tree->nodes[child].id = id++;
			used += need;
			previous = name;
		}
	}
}

/* Sum actual capacities; no closed-form file offset arithmetic is shared. */
static void
build_files(littlefs_gen_image_t *image, const littlefs_gen_entry_t *entries,
    littlefs_gen_byte_t byte, void *argument, unsigned char *used)
{
	littlefs_gen_tree_t *tree = image->tree;
	uint32_t cursor = image->block_count;

	for (size_t i = 1; i < tree->count; i++) {
		const littlefs_gen_entry_t *e = &entries[i];
		littlefs_gen_node_t *node = &tree->nodes[i];
		uint64_t capacity = 0, offset = 0;

		if (e->directory || e->inline_data)
			continue;
		while (capacity < e->size) {
			unsigned prefix = 4 * pointers(node->block_count);

			CHECK(prefix < image->block_size);
			capacity += image->block_size - prefix;
			node->block_count++;
			CHECK(node->block_count <= image->block_count);
		}
		if (node->block_count == 0)
			continue;
		node->blocks = calloc(node->block_count, sizeof(*node->blocks));
		CHECK(node->blocks != NULL);
		for (size_t k = 0; k < node->block_count; k++) {
			unsigned prefix = 4 * pointers(k);
			size_t length = e->size - offset;
			unsigned char *p;

			do {
				CHECK(cursor > 2);
				cursor--;
			} while (used[cursor] != 0);
			used[cursor] = 1;
			node->blocks[k] = cursor;
			p = image->bytes + (size_t)cursor * image->block_size;
			bzero(p, image->block_size);
			for (unsigned x = 0; x < pointers(k); x++)
				put32(p + 4 * x, node->blocks[k - ((size_t)1 << x)]);
			if (length > image->block_size - prefix)
				length = image->block_size - prefix;
			for (size_t j = 0; j < length; j++) {
				if (byte != NULL)
					p[prefix + j] = byte(argument, i, offset + j);
				else if (e->data != NULL)
					p[prefix + j] = ((const unsigned char *)e->data)[offset + j];
			}
			offset += length;
		}
	}
}

static void
emit_pairs(littlefs_gen_image_t *image, const littlefs_gen_entry_t *entries,
    const littlefs_gen_options_t *options, littlefs_gen_byte_t byte,
    void *argument)
{
	littlefs_gen_tree_t *tree = image->tree;

	for (size_t p = 0; p < tree->pair_count; p++) {
		littlefs_gen_pair_record_t *pair = &tree->pairs[p];
		unsigned current = options->currents == NULL ? options->current :
		    options->currents[p];

		CHECK(current <= 1);
		for (unsigned side = 0; side < 2; side++) {
			littlefs_gen_log_t log;

			littlefs_gen_start(&log, image, pair->blocks[side],
			    side == current ? 2 : 1);
			if (pair->super) {
				littlefs_gen_super_name(&log);
				littlefs_gen_config(&log, &options->config);
			}
			/* Id order is distinct from the caller's tree order. */
			for (unsigned id = 0; id < 1023; id++) {
				for (size_t i = 1; i < tree->count; i++) {
					const littlefs_gen_entry_t *e = &entries[i];
					littlefs_gen_node_t *node = &tree->nodes[i];
					const char *name = strrchr(e->path, '/') + 1;
					unsigned char data[1022];

					if (node->id != id)
						continue;
					if (node->entry_pair != p)
						continue;
					if (e->directory) {
						littlefs_gen_pair_record_t *target;

						target = &tree->pairs[node->pair];
						littlefs_gen_dir_name(&log, id, name);
						littlefs_gen_directory(&log, id, target->blocks[0],
						    target->blocks[1]);
					} else {
						littlefs_gen_file_name(&log, id, name);
						if (e->inline_data) {
							bzero(data, sizeof(data));
							for (size_t j = 0; j < e->size; j++) {
								if (byte != NULL)
									data[j] = byte(argument, i, j);
								else if (e->data != NULL)
									data[j] = ((const unsigned char *)e->data)[j];
							}
							littlefs_gen_inline(&log, id, data, e->size);
						} else {
							littlefs_gen_skip(&log, id, node->block_count == 0 ?
							    UINT32_MAX : node->blocks[node->block_count - 1], e->size);
						}
					}
					if (e->has_attribute)
						littlefs_gen_attribute(&log, id, e->attribute_kind,
						    e->attribute, e->attribute_size);
				}
			}
			if (p + 1 < tree->pair_count) {
				littlefs_gen_pair_record_t *next = &tree->pairs[p + 1];

				littlefs_gen_tail(&log, pair->directory == next->directory,
				    next->blocks[0], next->blocks[1]);
			}
			if (options->config.version == 0x20001)
				littlefs_gen_forward_crc(&log, log.offset + 20,
				    image->block_size - log.offset - 20);
			littlefs_gen_commit(&log, 0x500, 0);
		}
	}
}

/* Unsigned bytes, a name after every longer name it is a prefix of. */
static int
name_order(const char *a, const char *b)
{
	while (*a != '\0' && *a == *b) {
		a++;
		b++;
	}
	if (*a == '\0' || *b == '\0')
		return ((*a == '\0') - (*b == '\0'));
	return ((unsigned char)*a - (unsigned char)*b);
}

void
littlefs_gen_build(littlefs_gen_image_t *image,
    const littlefs_gen_options_t *options, const littlefs_gen_entry_t *entries,
    size_t count, littlefs_gen_byte_t byte, void *argument)
{
	littlefs_gen_tree_t *tree;
	unsigned char *used;
	const littlefs_gen_config_t *c = &options->config;

	CHECK(c->version == 0x20000 || c->version == 0x20001);
	CHECK(c->name_max <= 1022 && c->file_max <= INT32_MAX);
	CHECK(c->attr_max <= 1022);
	CHECK(options->super_pairs > 0);
	CHECK(options->entries_per_pair > 0 && options->entries_per_pair <= 1023);
	littlefs_gen_init(image, c->block_size, c->block_count);
	tree = calloc(1, sizeof(*tree));
	CHECK(tree != NULL);
	image->tree = tree;
	tree->count = count;
	tree->nodes = calloc(count, sizeof(*tree->nodes));
	tree->pairs = calloc(c->block_count / 2, sizeof(*tree->pairs));
	used = calloc(c->block_count, 1);
	CHECK(tree->nodes != NULL && tree->pairs != NULL && used != NULL);
	describe_entries(tree, entries, count, c);
	plan_pairs(tree, entries, options);
	/* Pair zero is fixed; later pairs span the low even and high odd blocks. */
	for (size_t p = 0; p < tree->pair_count; p++) {
		uint32_t a = p == 0 ? 0 : 2 * p;
		uint32_t b = p == 0 ? 1 :
		    ((c->block_count - 2) | 1u) - 2 * (p - 1);
		CHECK(a < c->block_count && b < c->block_count && a != b);
		CHECK(used[a] == 0 && used[b] == 0);
		tree->pairs[p].blocks[0] = a;
		tree->pairs[p].blocks[1] = b;
		used[a] = used[b] = 1;
	}
	build_files(image, entries, byte, argument, used);
	emit_pairs(image, entries, options, byte, argument);
	free(used);
}
