/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "fsimg.h"
#include "format.h"
#include "fsimg-endian.h"
#include "internal.h"
#include "test.h"
#include "write-littlefs.h"
#include "writer.h"

/* Callback fixtures follow ufs-write.c; disk assertions use independent decoding. */
#define EPOCH	INT64_C(1700000000)
#define MAX_SPECS	1024u
#define MAX_PATH	320u
#define READ_CHUNK	65536u
#define POISON	0xa5u
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static uint32_t block_size = 4096;
static uint32_t inline_limit;
static uint32_t disk_minor_version;
static unsigned char fill_byte;

#define CHECK_CASE(condition, ...) do { \
	if (!(condition)) { \
		fprintf(stderr, __VA_ARGS__); \
		fputc('\n', stderr); \
		fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, \
		    #condition); \
		exit(1); \
	} \
} while (0)

/* The source tree supplied to the writer and its independent byte oracle. */
typedef struct spec {
	const char	*path;
	fsimg_entry_kind_t kind;
	uint64_t	 size;
	bool		 zero;	/* explicit ZERO source, never provider bytes */
} spec_t;

typedef struct tree {
	spec_t		 specs[MAX_SPECS];
	char		 paths[MAX_SPECS][MAX_PATH];
	size_t		 count;
} tree_t;

static tree_t tree;
static bool source_changed;

typedef struct fixture {
	fsimg_ctx_t	*ctx;
	fsimg_writer_t	*writer;
	littlefs_plan_t	*plan;
	fsimg_error_t	 error;
	uint64_t	 memory_baseline;
} fixture_t;

typedef struct memory_sink {
	unsigned char	*bytes;
	uint64_t	 length;
	uint64_t	 writes;
	uint64_t	 written_bytes;
	uint64_t	 watch_offset;	/* nonzero offset whose latest write is recorded */
	uint64_t	 watch_write;
	bool		 mapped;	/* fresh anonymous mapping, initially zero */
	uint64_t	 fail_write_at;	/* 1-based; 0 for none */
	bool		 fail_flush;
	bool		*cancel;
	uint64_t	 cancel_write_at;
} memory_sink_t;

static void tree_reset(void);
static spec_t * tree_add(fsimg_entry_kind_t kind, uint64_t size, const char *format, ...);
static spec_t * add_file(uint64_t size, const char *format, ...);
static spec_t * add_directory(const char *path);
static void base_options(fsimg_write_options_t *options);
static void reproducible_options(fsimg_write_options_t *options);
static fsimg_status_t new_writer(fsimg_ctx_t *ctx, const fsimg_write_options_t *options,
    fsimg_writer_t **writer, fsimg_error_t *error);
static void fixture_open_with(fixture_t *fixture, const fsimg_options_t *options,
    uint32_t meta_pages);
static void fixture_open(fixture_t *fixture);
static void fixture_close(fixture_t *fixture);
static unsigned char spec_byte(uint64_t index, uint64_t offset);
static fsimg_status_t provider_validate(void *argument FSIMG_UNUSED, uint64_t id FSIMG_UNUSED,
    fsimg_error_t *error FSIMG_UNUSED);
static fsimg_status_t provider_read(void *argument FSIMG_UNUSED, uint64_t id, uint64_t offset,
    void *buffer, size_t length, size_t *transferred,
    fsimg_error_t *error FSIMG_UNUSED);
static fsimg_status_t add_spec(fixture_t *fixture, const spec_t *spec);
static fsimg_status_t fixture_plan(fixture_t *fixture, const fsimg_write_options_t *options,
    bool reverse);
static void plan_tree(fixture_t *fixture, const fsimg_write_options_t *options);
static fsimg_status_t memory_size(void *argument, uint64_t *length,
    fsimg_error_t *error FSIMG_UNUSED);
static fsimg_status_t memory_read(void *argument, uint64_t offset, void *buffer, size_t length,
    size_t *transferred, fsimg_error_t *error FSIMG_UNUSED);
static fsimg_status_t memory_write(void *argument, uint64_t offset, const void *buffer,
    size_t length, size_t *transferred, fsimg_error_t *error FSIMG_UNUSED);
static fsimg_status_t memory_flush(void *argument, fsimg_error_t *error FSIMG_UNUSED);
static fsimg_status_t mapped_zero(void *argument, uint64_t offset, uint64_t length,
    fsimg_error_t *error FSIMG_UNUSED);
static fsimg_status_t memory_io(fixture_t *fixture, memory_sink_t *sink, bool writable,
    fsimg_io_t **out);
static void sink_open(fixture_t *fixture, memory_sink_t *sink, unsigned char poison);
static fsimg_status_t emit_into(fixture_t *fixture, memory_sink_t *sink);
static void emit_tree(fixture_t *fixture, memory_sink_t *sink, unsigned char poison);
static uint64_t expected_size(const spec_t *spec);
static size_t spec_at_path(const char *path);
static void check_content(fsimg_reader_t *reader, const fsimg_entry_t *entry,
    size_t index);
static fsimg_reader_t * open_reader(fixture_t *fixture, memory_sink_t *sink, fsimg_io_t **input);
static void check_verification(fixture_t *fixture, memory_sink_t *sink);

static void
tree_reset(void)
{
	bzero(&tree, sizeof(tree));
}

static spec_t *
tree_add(fsimg_entry_kind_t kind, uint64_t size, const char *format, ...)
{
	spec_t *spec;
	va_list ap;
	int length;

	CHECK(tree.count < MAX_SPECS);
	spec = &tree.specs[tree.count];
	va_start(ap, format);
	length = vsnprintf(tree.paths[tree.count], MAX_PATH, format, ap);
	va_end(ap);
	CHECK(length > 0 && (size_t)length < MAX_PATH);
	spec->path = tree.paths[tree.count];
	spec->kind = kind;
	spec->size = size;
	tree.count++;
	return (spec);
}

static spec_t *
add_file(uint64_t size, const char *format, ...)
{
	char path[MAX_PATH];
	va_list ap;

	va_start(ap, format);
	vsnprintf(path, sizeof(path), format, ap);
	va_end(ap);
	return (tree_add(FSIMG_ENTRY_FILE, size, "%s", path));
}

static spec_t *
add_directory(const char *path)
{
	return (tree_add(FSIMG_ENTRY_DIRECTORY, 0, "%s", path));
}

static void
base_options(fsimg_write_options_t *options)
{
	fsimg_write_options_init(options);
	options->littlefs_inline_bytes = inline_limit;
	options->littlefs_minor_version = disk_minor_version;
	options->littlefs_fill_byte = fill_byte;
	options->allocation_unit_bytes = block_size;
	
	
}

static void
reproducible_options(fsimg_write_options_t *options)
{
	base_options(options);
	options->flags |= FSIMG_WRITE_REPRODUCIBLE;
	options->epoch = EPOCH;
}

static fsimg_status_t
new_writer(fsimg_ctx_t *ctx, const fsimg_write_options_t *options,
    fsimg_writer_t **writer, fsimg_error_t *error)
{
	return (fsimg_writer_new_variant(ctx, &fsimg_littlefs_format,
	    &fsimg_littlefs_format.variants[0], options, writer, error));
}

static void
fixture_open_with(fixture_t *fixture, const fsimg_options_t *options,
    uint32_t meta_pages)
{
	fsimg_stats_t stats;
	fsimg_status_t status;

	bzero(fixture, sizeof(*fixture));
	status = fsimg_ctx_new(options, &fixture->ctx, &fixture->error);
	CHECK_CASE(status == FSIMG_OK, "context creation failed with %d: %s",
	    status, fixture->error.message);
	if (meta_pages != 0)
		CHECK(fsimg_test_meta_cache(fixture->ctx, meta_pages, NULL) ==
		    FSIMG_OK);
	CHECK(fsimg_ctx_get_stats(fixture->ctx, &stats, NULL) == FSIMG_OK);
	fixture->memory_baseline = stats.memory_bytes;
}

static void
fixture_open(fixture_t *fixture)
{
	fixture_open_with(fixture, NULL, 0);
}

static void
fixture_close(fixture_t *fixture)
{
	fsimg_stats_t stats;

	fsimg_writer_free(fixture->writer);
	CHECK(fsimg_ctx_get_stats(fixture->ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.memory_bytes == fixture->memory_baseline);
	CHECK(stats.scratch_bytes == 0);
	fsimg_ctx_free(fixture->ctx);
}

static unsigned char
spec_byte(uint64_t index, uint64_t offset)
{
	const spec_t *spec = &tree.specs[index];

	if (spec->zero)
		return (0);
	return ((unsigned char)(index * 131 + offset * 7 + offset / 251));
}

static fsimg_status_t
provider_validate(void *argument FSIMG_UNUSED, uint64_t id FSIMG_UNUSED,
    fsimg_error_t *error FSIMG_UNUSED)
{
	return (source_changed ? FSIMG_ESOURCE_CHANGED : FSIMG_OK);
}

static fsimg_status_t
provider_read(void *argument FSIMG_UNUSED, uint64_t id, uint64_t offset,
    void *buffer, size_t length, size_t *transferred,
    fsimg_error_t *error FSIMG_UNUSED)
{
	unsigned char *bytes = buffer;
	uint64_t size;

	CHECK(id < tree.count);
	CHECK(!tree.specs[id].zero);
	size = tree.specs[id].size;
	CHECK(offset <= size);
	if (length > size - offset)
		length = (size_t)(size - offset);
	for (size_t i = 0; i < length; i++)
		bytes[i] = spec_byte(id, offset + i);
	*transferred = length;
	return (FSIMG_OK);
}

static fsimg_status_t
add_spec(fixture_t *fixture, const spec_t *spec)
{
	fsimg_entry_t entry;
	fsimg_source_t source = { .kind = FSIMG_SOURCE_PROVIDER,
	    .id = (uint64_t)(spec - tree.specs) };
	bool has_content;

	if (spec->zero)
		source = (fsimg_source_t){ .kind = FSIMG_SOURCE_ZERO };

	bzero(&entry, sizeof(entry));
	entry.path = spec->path;
	entry.kind = spec->kind;
	entry.size = spec->size;
	has_content = spec->kind == FSIMG_ENTRY_FILE ||
	    spec->kind == FSIMG_ENTRY_SYMLINK;
	return (fsimg_writer_add(fixture->writer, &entry,
	    has_content ? &source : NULL, &fixture->error));
}

static fsimg_status_t
fixture_plan(fixture_t *fixture, const fsimg_write_options_t *options,
    bool reverse)
{
	const fsimg_plan_t *plan;
	fsimg_source_ops_t source_ops;
	fsimg_status_t status;

	status = new_writer(fixture->ctx, options, &fixture->writer,
	    &fixture->error);
	if (status != FSIMG_OK)
		return (status);
	fsimg_source_ops_init(&source_ops);
	source_ops.validate = provider_validate;
	source_ops.read_at = provider_read;
	status = fsimg_writer_set_sources(fixture->writer, &source_ops, NULL,
	    &fixture->error);
	if (status != FSIMG_OK)
		return (status);
	for (size_t i = 0; i < tree.count; i++) {
		status = add_spec(fixture,
		    &tree.specs[reverse ? tree.count - 1 - i : i]);
		if (status != FSIMG_OK)
			return (status);
	}
	status = fsimg_writer_plan(fixture->writer, &plan, &fixture->error);
	if (status == FSIMG_OK)
		fixture->plan = (littlefs_plan_t *)plan;
	return (status);
}

static void
plan_tree(fixture_t *fixture, const fsimg_write_options_t *options)
{
	fsimg_status_t status;

	fixture_open(fixture);
	status = fixture_plan(fixture, options, false);
	CHECK_CASE(status == FSIMG_OK,
	    "planning block=%u inline=%u volume=%ju failed with %d: %s (%s)",
	    options->allocation_unit_bytes, options->littlefs_inline_bytes,
	    (uintmax_t)options->volume_bytes, status, fixture->error.message,
	    fixture->error.path);
}

static fsimg_status_t
memory_size(void *argument, uint64_t *length,
    fsimg_error_t *error FSIMG_UNUSED)
{
	const memory_sink_t *sink = argument;

	*length = sink->length;
	return (FSIMG_OK);
}

static fsimg_status_t
memory_read(void *argument, uint64_t offset, void *buffer, size_t length,
    size_t *transferred, fsimg_error_t *error FSIMG_UNUSED)
{
	const memory_sink_t *sink = argument;

	CHECK(offset <= sink->length && length <= sink->length - offset);
	bcopy(sink->bytes + offset, buffer, length);
	*transferred = length;
	return (FSIMG_OK);
}

static fsimg_status_t
memory_write(void *argument, uint64_t offset, const void *buffer,
    size_t length, size_t *transferred, fsimg_error_t *error FSIMG_UNUSED)
{
	memory_sink_t *sink = argument;

	*transferred = 0;
	sink->writes++;
	sink->written_bytes += length;
	if (sink->watch_offset != 0 && offset <= sink->watch_offset &&
	    sink->watch_offset - offset < length)
		sink->watch_write = sink->writes;
	if (sink->writes == sink->fail_write_at)
		return (FSIMG_EIO);
	CHECK(offset <= sink->length && length <= sink->length - offset);
	bcopy(buffer, sink->bytes + offset, length);
	if (sink->cancel != NULL && sink->writes == sink->cancel_write_at)
		*sink->cancel = true;
	*transferred = length;
	return (FSIMG_OK);
}

static fsimg_status_t
memory_flush(void *argument, fsimg_error_t *error FSIMG_UNUSED)
{
	const memory_sink_t *sink = argument;

	return (sink->fail_flush ? FSIMG_EIO : FSIMG_OK);
}

static fsimg_status_t
mapped_zero(void *argument, uint64_t offset, uint64_t length,
    fsimg_error_t *error FSIMG_UNUSED)
{
	const memory_sink_t *sink = argument;

	CHECK(sink->mapped && sink->writes == 0);
	CHECK(offset <= sink->length && length <= sink->length - offset);
	return (FSIMG_OK);
}

static fsimg_status_t
memory_io(fixture_t *fixture, memory_sink_t *sink, bool writable,
    fsimg_io_t **out)
{
	fsimg_io_ops_t ops;

	fsimg_io_ops_init(&ops);
	ops.get_size = memory_size;
	ops.read_at = memory_read;
	if (writable) {
		ops.write_at = memory_write;
		ops.flush = memory_flush;
		if (sink->mapped)
			ops.zero_range = mapped_zero;
	}
	*out = NULL;
	return (fsimg_io_from_callbacks(fixture->ctx, &ops, sink, out, NULL));
}

static void
sink_open(fixture_t *fixture, memory_sink_t *sink, unsigned char poison)
{
	fsimg_plan_info_t info;

	CHECK(fixture->plan != NULL);
	CHECK(fsimg_plan_get_info(&fixture->plan->common, &info, NULL) ==
	    FSIMG_OK);
	bzero(sink, sizeof(*sink));
	sink->length = info.volume_bytes;
	sink->bytes = malloc((size_t)sink->length);
	CHECK(sink->bytes != NULL);
	memset(sink->bytes, poison, (size_t)sink->length);
}

static fsimg_status_t
emit_into(fixture_t *fixture, memory_sink_t *sink)
{
	fsimg_io_t *output;
	fsimg_status_t status;

	status = memory_io(fixture, sink, true, &output);
	if (status == FSIMG_OK)
		status = fsimg_writer_emit(fixture->writer, output,
		    &fixture->error);
	fsimg_io_free(output);
	return (status);
}

static void
emit_tree(fixture_t *fixture, memory_sink_t *sink, unsigned char poison)
{
	fsimg_status_t status;

	sink_open(fixture, sink, poison);
	status = emit_into(fixture, sink);
	CHECK_CASE(status == FSIMG_OK, "emission failed with %d: %s (%s)",
	    status, fixture->error.message, fixture->error.path);
}

static uint64_t
expected_size(const spec_t *spec)
{
	if (spec->kind == FSIMG_ENTRY_FILE || spec->kind == FSIMG_ENTRY_SYMLINK)
		return (spec->size);
	return (0);
}

static const char *
skip_slash(const char *path)
{
	return (path[0] == '/' ? path + 1 : path);
}

static size_t
spec_at_path(const char *path)
{
	for (size_t i = 0; i < tree.count; i++) {
		if (strcmp(skip_slash(path), skip_slash(tree.specs[i].path)) ==
		    0)
			return (i);
	}
	fprintf(stderr, "the reader returned %s, which is in no spec\n", path);
	CHECK(false);
	return (0);
}

static void
check_content(fsimg_reader_t *reader, const fsimg_entry_t *entry,
    size_t index)
{
	static unsigned char buffer[READ_CHUNK];
	size_t length;
	uint64_t offset;

	for (offset = 0; offset < entry->size; offset += length) {
		CHECK(fsimg_reader_read_at(reader, offset, buffer,
		    sizeof(buffer), &length, NULL) == FSIMG_OK);
		CHECK_CASE(length > 0, "%s: no bytes at %ju", entry->path,
		    (uintmax_t)offset);
		for (size_t i = 0; i < length; i++)
			CHECK_CASE(buffer[i] == spec_byte(index, offset + i),
			    "%s: byte %ju is %u, want %u", entry->path,
			    (uintmax_t)(offset + i), buffer[i],
			    spec_byte(index, offset + i));
	}
}

static fsimg_reader_t *
open_reader(fixture_t *fixture, memory_sink_t *sink, fsimg_io_t **input)
{
	fsimg_reader_t *reader;
	fsimg_error_t error;
	fsimg_status_t status;

	CHECK(memory_io(fixture, sink, false, input) == FSIMG_OK);
	status = fsimg_reader_open(fixture->ctx, *input, NULL, &reader, &error);
	CHECK_CASE(status == FSIMG_OK, "the reader refused the image: %d %s",
	    status, error.message);
	return (reader);
}

static void
check_verification(fixture_t *fixture, memory_sink_t *sink)
{
	fsimg_verify_report_t report;
	fsimg_error_t error;
	fsimg_reader_t *reader;
	fsimg_io_t *input;
	fsimg_status_t status;
	uint64_t directories = 1, files = 0, bytes = 0;

	for (size_t i = 0; i < tree.count; i++) {
		if (tree.specs[i].kind == FSIMG_ENTRY_DIRECTORY)
			directories++;
		else
			files++;
		bytes += expected_size(&tree.specs[i]);
	}
	reader = open_reader(fixture, sink, &input);
	status = fsimg_verify(reader, FSIMG_VERIFY_PAYLOAD, &report, &error);
	CHECK_CASE(status == FSIMG_OK, "verification failed with %d: %s",
	    status, error.message);
	CHECK(report.complete);
	CHECK(report.directories == directories);
	CHECK(report.files == files);
	CHECK(report.logical_bytes == bytes);
	fsimg_reader_free(reader);
	fsimg_io_free(input);
}

/* Bitwise CRC, deliberately independent of the driver's zlib codec. */
static uint32_t
crc_bytes(const unsigned char *bytes, size_t length)
{
	uint32_t crc = UINT32_MAX;

	for (size_t i = 0; i < length; i++) {
		crc ^= bytes[i];
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
	}
	return (crc);
}

static unsigned
pointer_count(uint32_t index)
{
	unsigned count = 1;

	if (index == 0)
		return (0);
	while ((index & 1) == 0) {
		count++;
		index >>= 1;
	}
	return (count);
}

static void
check_fill(const unsigned char *bytes, size_t length, unsigned char value)
{
	for (size_t i = 0; i < length; i++)
		CHECK_CASE(bytes[i] == value, "fill at %zu: %u, expected %u",
		    i, bytes[i], value);
}

/* Derive the run from the on-disk head and size, without consulting plan rows. */
static void
decode_file(const memory_sink_t *sink, uint32_t pairs,
    const unsigned char *structure, unsigned char *padding)
{
	uint32_t head = fsimg_load_le32(structure);
	uint64_t size = fsimg_load_le32(structure + 4), capacity = 0;
	uint32_t blocks = 0, first;

	CHECK(size != 0);
	while (capacity < size) {
		capacity += block_size - 4 * pointer_count(blocks);
		blocks++;
	}
	CHECK(head >= blocks - 1);
	first = head - blocks + 1;
	CHECK(first >= 2 * pairs);
	CHECK(((uint64_t)head + 1) * block_size <= sink->length);
	for (uint32_t index = 0; index < blocks; index++) {
		const unsigned char *raw = sink->bytes +
		    ((uint64_t)first + index) * block_size;
		unsigned pointers = pointer_count(index);
		uint64_t available = block_size - 4 * pointers;
		uint64_t bytes = size < available ? size : available;

		for (unsigned level = 0; level < pointers; level++)
			CHECK(fsimg_load_le32(raw + 4 * level) ==
			    first + index - (UINT32_C(1) << level));
		check_fill(raw + 4 * pointers + bytes, available - bytes, fill_byte);
		if (padding != NULL)
			memset(padding + ((uint64_t)first + index) * block_size +
			    4 * pointers + bytes, 1, available - bytes);
		size -= bytes;
	}
	CHECK(size == 0);
}

/* Decode raw XOR tags, without the driver's tag, log or CRC helpers. */
static void
check_layout(fixture_t *fixture, memory_sink_t *sink)
{
	littlefs_plan_t *plan = fixture->plan;
	uint64_t used = 2 * plan->pairs;
	char last_name[256] = "";

	for (uint32_t pair = 0; pair < plan->pairs; pair++) {
		const unsigned char *first = sink->bytes +
		    (uint64_t)2 * pair * block_size;
		uint32_t crc_offset = 0;
		unsigned entries = 0;
		bool tail = false;

		for (unsigned copy = 0; copy < 2; copy++) {
			const unsigned char *raw = first + copy * block_size;
			uint32_t previous = UINT32_MAX;
			size_t offset = 4;
			bool version_seen = false;

			CHECK(fsimg_load_le32(raw) == copy + 1);
			for (;;) {
				uint32_t tag, type, length;

				CHECK(offset + 4 <= block_size);
				tag = fsimg_load_be32(raw + offset) ^ previous;
				previous = tag;
				type = (tag >> 20) & 0x7ff;
				length = tag & 0x3ff;
				offset += 4;
				CHECK(offset + length <= block_size);
				if (type == 0x500) {
					CHECK(length == 4);
					CHECK(fsimg_load_le32(raw + offset) ==
					    crc_bytes(raw, offset));
					if (copy == 0)
						crc_offset = (uint32_t)offset;
					CHECK(offset == crc_offset);
					offset += 4;
					break;
				}
				if (pair == 0 && type == 0x201 &&
				    ((tag >> 10) & 0x3ff) == 0) {
					CHECK(!version_seen);
					version_seen = true;
					CHECK(length >= 4);
					CHECK(fsimg_load_le32(raw + offset) ==
					    0x00020000u + disk_minor_version);
				}
				if (type == 0x202) {
					CHECK(length == 8);
					decode_file(sink, plan->pairs, raw + offset, NULL);
				}
				if (copy == 0 && type < 0x100) {
					entries++;
					if (type != 0x0ff) {
						char name[256];
						size_t common;

						CHECK(length <= 255);
						bcopy(raw + offset, name, length);
						name[length] = '\0';
						common = strlen(last_name);
						if (common > length)
							common = length;
						CHECK(last_name[0] == '\0' ||
						    (bcmp(last_name, name, common) == 0 ?
						    strlen(last_name) > length :
						    strcmp(last_name, name) < 0));
						bcopy(name, last_name, length + 1);
					}
				}
				if (type == 0x600 || type == 0x601) {
					CHECK(length == 8);
					CHECK(pair + 1 < plan->pairs);
					CHECK(fsimg_load_le32(raw + offset) ==
					    2 * (pair + 1));
					CHECK(fsimg_load_le32(raw + offset + 4) ==
					    2 * (pair + 1) + 1);
					if (copy == 0) {
						bool starts_directory = false;

						for (uint64_t id = 1; id <= fixture->writer->count; id++) {
							littlefs_row_t row;

							CHECK(littlefs_row_get(plan, id, &row, NULL) == FSIMG_OK);
							starts_directory |= row.directory && row.pair == pair + 1;
						}
						CHECK(type == (starts_directory ? 0x600u : 0x601u));
						if (starts_directory)
							last_name[0] = '\0';
					}
					tail = true;
				}
				offset += length;
			}
			CHECK(version_seen == (pair == 0));
			check_fill(raw + offset, block_size - offset, 0xff);
		}
		CHECK(tail == (pair + 1 < plan->pairs));
		CHECK(entries <= 253);
		CHECK(entries <= 1 || crc_offset + 4 <= block_size / 2);
		CHECK(bcmp(first + 4, first + block_size + 4,
		    crc_offset - 4) == 0);
	}
	for (uint64_t id = 1; id <= fixture->writer->count; id++) {
		littlefs_row_t row;
		uint64_t remaining;

		CHECK(littlefs_row_get(plan, id, &row, NULL) == FSIMG_OK);
		if (row.directory || row.blocks == 0)
			continue;
		CHECK(2 * plan->pairs + row.block == used);
		remaining = row.size;
		for (uint32_t j = 0; j < row.blocks; j++) {
			const unsigned char *raw = sink->bytes +
			    (used + j) * block_size;
			unsigned pointers = pointer_count(j);
			uint64_t capacity = block_size - 4 * pointers;
			uint64_t bytes = remaining < capacity ? remaining : capacity;

			for (unsigned x = 0; x < pointers; x++)
				CHECK(fsimg_load_le32(raw + 4 * x) ==
				    used + j - (UINT32_C(1) << x));
			check_fill(raw + 4 * pointers + bytes,
			    capacity - bytes, fill_byte);
			remaining -= bytes;
		}
		CHECK(remaining == 0);
		used += row.blocks;
	}
	check_fill(sink->bytes + used * block_size,
	    sink->length - used * block_size, fill_byte);
}

static void
check_round_trip(fixture_t *fixture, memory_sink_t *sink)
{
	fsimg_io_t *input;
	fsimg_reader_t *reader = open_reader(fixture, sink, &input);
	const fsimg_entry_t *entry;
	fsimg_status_t status;
	bool seen[MAX_SPECS] = { false };
	size_t count = 0;

	while ((status = fsimg_reader_next(reader, &entry, NULL)) == FSIMG_OK) {
		size_t index = spec_at_path(entry->path);

		CHECK(!seen[index]);
		seen[index] = true;
		count++;
		CHECK(entry->kind == tree.specs[index].kind);
		CHECK(entry->size == expected_size(&tree.specs[index]));
		check_content(reader, entry, index);
	}
	CHECK(status == FSIMG_DONE && count == tree.count);
	fsimg_reader_free(reader);
	fsimg_io_free(input);
	check_verification(fixture, sink);
	check_layout(fixture, sink);
}

/* Extract the two ZERO sources through the public extractor at every geometry. */
static void
check_extraction(fixture_t *fixture, memory_sink_t *sink)
{
	static const char *const selection[] = { "/zero-inline", "/zero-block" };
	fsimg_extract_options_t options;
	fsimg_reader_t *reader;
	fsimg_io_t *input;
	char directory[] = "/tmp/fsimg-littlefs-extract-XXXXXX";
	unsigned char buffer[4096];
	int fd, file;

	CHECK(mkdtemp(directory) != NULL);
	fd = open(directory, O_RDONLY | O_DIRECTORY);
	CHECK(fd >= 0);
	fsimg_extract_options_init(&options);
	options.selections = selection;
	options.selection_count = ARRAY_SIZE(selection);
	reader = open_reader(fixture, sink, &input);
	CHECK(fsimg_extract_at(reader, fd, "out", &options, NULL) == FSIMG_OK);
	for (unsigned i = 0; i < ARRAY_SIZE(selection); i++) {
		char path[64];
		uint64_t bytes = 0;
		ssize_t count;

		snprintf(path, sizeof(path), "out%s", selection[i]);
		file = openat(fd, path, O_RDONLY | O_NOFOLLOW);
		CHECK(file >= 0);
		while ((count = read(file, buffer, sizeof(buffer))) > 0) {
			check_fill(buffer, (size_t)count, 0);
			bytes += (uint64_t)count;
		}
		CHECK(count == 0);
		CHECK(bytes == (i == 0 ? 1 : (uint64_t)block_size + 1));
		CHECK(close(file) == 0);
		CHECK(unlinkat(fd, path, 0) == 0);
	}
	fsimg_reader_free(reader);
	fsimg_io_free(input);
	CHECK(unlinkat(fd, "out", AT_REMOVEDIR) == 0);
	CHECK(close(fd) == 0);
	CHECK(rmdir(directory) == 0);
}

static void
round_trip(void)
{
	static const unsigned boundaries[] = { 1, 2, 3, 4, 5, 8, 9, 16, 17 };
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t sink;
	char prefix[200] = "/";
	uint64_t capacity = 0;
	unsigned previous = 0;

	tree_reset();
	add_directory("/empty");
	for (unsigned i = 1; i < 80; i++) {
		prefix[i] = 'a';
		prefix[i + 1] = '\0';
		add_file(i, "%s", prefix);
	}
	for (unsigned i = 0; i < ARRAY_SIZE(boundaries); i++) {
		for (unsigned j = previous; j < boundaries[i]; j++)
			capacity += block_size - 4 * pointer_count(j);
		previous = boundaries[i];
		for (int delta = -1; delta <= 1; delta++)
			add_file(capacity + delta, "/boundary-%u-%d", previous, delta);
	}
	add_file(0, "/empty-file");
	if (inline_limit != 0) {
		add_file(inline_limit - 1, "/inline-below");
		add_file(inline_limit, "/inline-at");
		add_file(inline_limit + 1, "/inline-above");
	}
	add_file(1, "/zero-inline")->zero = true;
	add_file(block_size + 1, "/zero-block")->zero = true;
	reproducible_options(&options);
	options.min_free_bytes = block_size + 1;
	plan_tree(&fixture, &options);
	CHECK(fixture.plan->common.info.free_bytes == 2 * block_size);
	emit_tree(&fixture, &sink, POISON);
	check_round_trip(&fixture, &sink);
	check_extraction(&fixture, &sink);
	free(sink.bytes);
	fixture_close(&fixture);
}

static void
empty_and_wide(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t sink;
	static const unsigned counts[] = { 0, 253, 254, 600 };

	for (unsigned c = 0; c < ARRAY_SIZE(counts); c++) {
		tree_reset();
		for (unsigned i = 0; i < counts[c]; i++)
			add_file(0, "/file-%04u", i);
		reproducible_options(&options);
		plan_tree(&fixture, &options);
		emit_tree(&fixture, &sink, POISON);
		check_round_trip(&fixture, &sink);
		free(sink.bytes);
		fixture_close(&fixture);
	}
}

static void
deep_tree(void)
{
	fixture_t fixture;
	memory_sink_t sink;
	fsimg_write_options_t options;
	char path[MAX_PATH] = "";

	tree_reset();
	for (unsigned i = 0; i < 64; i++) {
		snprintf(path + 2 * i, sizeof(path) - 2 * i, "/d");
		add_directory(path);
		add_file(i, "%s/file", path);
	}
	reproducible_options(&options);
	plan_tree(&fixture, &options);
	emit_tree(&fixture, &sink, POISON);
	check_round_trip(&fixture, &sink);
	free(sink.bytes);
	fixture_close(&fixture);
}

static void
identity(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t first, next;
	fsimg_options_t context;
	char path[] = "/tmp/fsimg-littlefs-order-XXXXXX";
	int directory;

	CHECK(mkdtemp(path) != NULL);
	directory = open(path, O_RDONLY | O_DIRECTORY);
	CHECK(directory >= 0);

	tree_reset();
	for (unsigned i = 0; i < 300; i++)
		add_file(i, "/file-%04u", i);
	reproducible_options(&options);
	plan_tree(&fixture, &options);
	emit_tree(&fixture, &first, POISON);
	fixture_close(&fixture);
	for (unsigned i = 0; i < 3; i++) {
		fsimg_options_init(&context);
		context.scratch_directory_fd = directory;
		context.memory_bytes = (16u << 20) << i;
		fixture_open_with(&fixture, &context, 2);
		CHECK_CASE(fixture_plan(&fixture, &options, i != 0) == FSIMG_OK,
		    "identity budget %u: %d %s", i, fixture.error.status, fixture.error.message);
		emit_tree(&fixture, &next, POISON);
		CHECK(first.length == next.length);
		CHECK(bcmp(first.bytes, next.bytes, first.length) == 0);
		free(next.bytes);
		fixture_close(&fixture);
	}
	free(first.bytes);
	CHECK(close(directory) == 0);
	CHECK(rmdir(path) == 0);
}

/* Locate the only version-dependent bytes by decoding pair 0's XOR tags. */
static void
version_identity(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t images[2];

	tree_reset();
	for (unsigned i = 0; i < 300; i++)
		add_file(i, "/file-%04u", i);
	for (unsigned minor = 0; minor < 2; minor++) {
		reproducible_options(&options);
		options.littlefs_minor_version = minor;
		plan_tree(&fixture, &options);
		CHECK(fixture.plan->pairs > 1);
		emit_tree(&fixture, &images[minor], POISON);
		fixture_close(&fixture);
	}
	CHECK(images[0].length == images[1].length);
	for (unsigned copy = 0; copy < 2; copy++) {
		size_t positions[2][2] = { { 0 } };

		for (unsigned minor = 0; minor < 2; minor++) {
			unsigned char *raw = images[minor].bytes + copy * block_size;
			uint32_t previous = UINT32_MAX;
			size_t offset = 4;

			for (;;) {
				uint32_t tag, type, length;

				CHECK(offset + 4 <= block_size);
				tag = fsimg_load_be32(raw + offset) ^ previous;
				previous = tag;
				type = (tag >> 20) & 0x7ff;
				length = tag & 0x3ff;
				offset += 4;
				CHECK(offset + length <= block_size);
				if (type == 0x201 && ((tag >> 10) & 0x3ff) == 0) {
					CHECK(length >= 4);
					CHECK(positions[minor][0] == 0);
					positions[minor][0] = offset;
					CHECK(fsimg_load_le32(raw + offset) == 0x00020000u + minor);
				}
				if (type == 0x500) {
					CHECK(length == 4);
					CHECK(fsimg_load_le32(raw + offset) == crc_bytes(raw, offset));
					positions[minor][1] = offset;
					break;
				}
				offset += length;
			}
			CHECK(positions[minor][0] != 0);
		}
		for (unsigned field = 0; field < 2; field++) {
			CHECK(positions[0][field] == positions[1][field]);
			CHECK(bcmp(images[0].bytes + copy * block_size + positions[0][field],
			    images[1].bytes + copy * block_size + positions[1][field], 4) != 0);
			/* Normalize only the independently located version and CRC words. */
			bzero(images[0].bytes + copy * block_size + positions[0][field], 4);
			bzero(images[1].bytes + copy * block_size + positions[1][field], 4);
		}
	}
	CHECK(bcmp(images[0].bytes, images[1].bytes, images[0].length) == 0);
	free(images[0].bytes);
	free(images[1].bytes);
}

/* Decode file tags to locate padding; metadata and logical content stay equal. */
static void
fill_identity(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t images[2];
	unsigned char *padding;
	uint64_t used, differences = 0;
	uint32_t pairs = 0;

	tree_reset();
	add_file(17, "/inline");
	add_file(block_size, "/exact-block");
	add_file(2 * block_size, "/partial-block");
	add_file(block_size + 1, "/zero")->zero = true;
	for (unsigned i = 0; i < 2; i++) {
		fill_byte = i == 0 ? 0 : 0xff;
		reproducible_options(&options);
		options.littlefs_inline_bytes = 64;
		options.min_free_bytes = 2 * block_size;
		plan_tree(&fixture, &options);
		emit_tree(&fixture, &images[i], POISON);
		check_round_trip(&fixture, &images[i]);
		pairs = fixture.plan->pairs;
		fixture_close(&fixture);
	}
	fill_byte = 0;
	CHECK(images[0].length == images[1].length);
	padding = calloc((size_t)images[0].length, 1);
	CHECK(padding != NULL);
	used = 2 * pairs;
	for (uint32_t pair = 0; pair < pairs; pair++) {
		const unsigned char *raw = images[0].bytes +
		    (uint64_t)2 * pair * block_size;
		uint32_t previous = UINT32_MAX;
		size_t offset = 4;

		for (;;) {
			uint32_t tag, type, length;

			CHECK(offset + 4 <= block_size);
			tag = fsimg_load_be32(raw + offset) ^ previous;
			previous = tag;
			type = (tag >> 20) & 0x7ff;
			length = tag & 0x3ff;
			offset += 4;
			CHECK(offset + length <= block_size);
			if (type == 0x500)
				break;
			if (type == 0x202) {
				uint64_t end = (uint64_t)fsimg_load_le32(raw + offset) + 1;

				CHECK(length == 8);
				decode_file(&images[0], pairs, raw + offset, padding);
				if (end > used)
					used = end;
			}
			offset += length;
		}
	}
	CHECK(used * block_size < images[0].length);
	memset(padding + used * block_size, 1,
	    images[0].length - used * block_size);
	for (uint64_t i = 0; i < images[0].length; i++) {
		if (images[0].bytes[i] == images[1].bytes[i])
			continue;
		CHECK(padding[i] == 1);
		CHECK(images[0].bytes[i] == 0);
		CHECK(images[1].bytes[i] == 0xff);
		differences++;
	}
	CHECK(differences != 0);
	free(padding);
	free(images[0].bytes);
	free(images[1].bytes);
}

static void
refusals(void)
{
	fixture_t fixture;
	fsimg_write_options_t options;
	uint64_t fitting;
	char message[64], name[258];

	tree_reset();
	add_file(10000, "/file");
	reproducible_options(&options);
	plan_tree(&fixture, &options);
	fitting = (uint64_t)fixture.plan->blocks * block_size;
	fixture_close(&fixture);
	options.volume_bytes = fitting - block_size;
	fixture_open(&fixture);
	CHECK(fixture_plan(&fixture, &options, false) == FSIMG_ERANGE);
	snprintf(message, sizeof(message), "%ju", (uintmax_t)fitting);
	CHECK(strstr(fixture.error.message, message) != NULL);
	fixture_close(&fixture);
	for (unsigned i = 0; i < 11; i++) {
		reproducible_options(&options);
		switch (i) {
		case 0: options.allocation_unit_bytes = 256; break;
		case 1: options.allocation_unit_bytes = 513; break;
		case 2: options.allocation_unit_bytes = 8388608; break;
		case 3: options.littlefs_inline_bytes = block_size / 8 + 1; break;
		case 4: options.sector_bytes = 512; break;
		case 5: options.volume_bytes = 4097; break;
		case 6: options.label = "label"; break;
		case 7: options.volume_uuid[0] = 1; break;
		case 8: options.inode_capacity = 1; break;
		case 9: options.littlefs_minor_version = 2; break;
		case 10: options.littlefs_fill_byte = 1; break;
		}
		fixture_open(&fixture);
		CHECK_CASE(fixture_plan(&fixture, &options, false) ==
		    (i == 6 ? FSIMG_EUNSUPPORTED : FSIMG_EINVAL),
		    "setting refusal %u: %s", i, fixture.error.message);
		fixture_close(&fixture);
	}
	for (unsigned i = 0; i < 2; i++) {
		tree_reset();
		memset(name, 'n', sizeof(name));
		name[0] = '/';
		name[257] = '\0';
		add_file(i == 0 ? 0 : UINT64_C(2147483648),
		    "%s", i == 0 ? name : "/oversize")->zero = true;
		reproducible_options(&options);
		fixture_open(&fixture);
		CHECK(fixture_plan(&fixture, &options, false) == FSIMG_EUNSUPPORTED);
		CHECK(strncmp(skip_slash(fixture.error.path),
		    i == 0 ? name + 1 : "oversize", i == 0 ? 128 : 8) == 0);
		fixture_close(&fixture);
	}
}

static bool
cancelled(void *argument)
{
	return (*(bool *)argument);
}

static void
faults(void)
{
	static const fsimg_meta_fault_t scratch[] = { FSIMG_META_OPEN,
	    FSIMG_META_RESIZE, FSIMG_META_READ, FSIMG_META_WRITE };
	fsimg_write_options_t options;
	fsimg_options_t context;
	fixture_t fixture;
	memory_sink_t sink;
	fsimg_status_t status;
	char path[] = "/tmp/fsimg-littlefs-XXXXXX";
	int directory;
	bool cancel = false;

	CHECK(mkdtemp(path) != NULL);
	directory = open(path, O_RDONLY | O_DIRECTORY);
	CHECK(directory >= 0);
	tree_reset();
	for (unsigned i = 0; i < 20; i++)
		add_file(i + 1, "/file-%04u", i);
	reproducible_options(&options);
	fsimg_options_init(&context);
	context.scratch_directory_fd = directory;
	context.cancelled = cancelled;
	context.cancel_argument = &cancel;
	/* Sweep through success; every failed writer must release its resources. */
	for (unsigned stage = 0; stage < 2; stage++) {
		for (unsigned fault = 0; fault < 5; fault++) {
			unsigned failures = 0;
			bool success = false;

			for (uint64_t point = 1; point <= 16384 && !success; point++) {
				fixture_open_with(&fixture, &context, 2);
				if (stage == 1)
					CHECK(fixture_plan(&fixture, &options, false) == FSIMG_OK);
				if (stage == 1)
					sink_open(&fixture, &sink, POISON);
				if (fault == 0)
					fsimg_test_fail_alloc_after(fixture.ctx, point);
				else
					fsimg_test_meta_fail_after(fixture.ctx,
					    scratch[fault - 1], point, EIO);
				status = stage == 0 ? fixture_plan(&fixture, &options,
				    false) : emit_into(&fixture, &sink);
				fsimg_test_fail_alloc_after(fixture.ctx, 0);
				if (fault != 0)
					fsimg_test_meta_fail_after(fixture.ctx,
					    scratch[fault - 1], 0, EIO);
				CHECK_CASE(status == FSIMG_OK || status ==
				    (fault == 0 ? FSIMG_ENOMEM : FSIMG_EIO),
				    "stage %u fault %u point %ju: %d %s", stage,
				    fault, (uintmax_t)point, status, fixture.error.message);
				success = status == FSIMG_OK;
				failures += !success;
				if (stage == 1)
					free(sink.bytes);
				fixture_close(&fixture);
			}
			CHECK(success);
			printf("stage %u fault %u: %u failures\n", stage, fault, failures);
			CHECK(fault != 0 || failures != 0);
		}
	}
	for (unsigned i = 0; i < 4; i++) {
		plan_tree(&fixture, &options);
		sink_open(&fixture, &sink, POISON);
		if (i < 3)
			sink.fail_write_at = i + 1;
		else
			sink.fail_flush = true;
		CHECK(emit_into(&fixture, &sink) == FSIMG_EIO);
		free(sink.bytes);
		fixture_close(&fixture);
	}
	for (unsigned stage = 0; stage < 2; stage++) {
		fixture_open_with(&fixture, &context, 2);
		if (stage == 1) {
			CHECK(fixture_plan(&fixture, &options, false) == FSIMG_OK);
			sink_open(&fixture, &sink, POISON);
		}
		cancel = true;
		status = stage == 0 ? fixture_plan(&fixture, &options, false) :
		    emit_into(&fixture, &sink);
		CHECK(status == FSIMG_ECANCELLED);
		cancel = false;
		if (stage == 1)
			free(sink.bytes);
		fixture_close(&fixture);
	}
	CHECK(close(directory) == 0);
	CHECK(rmdir(path) == 0);
}

static void
fill_faults(void)
{
	static const fsimg_status_t expected[] = {
		FSIMG_OK, FSIMG_EIO, FSIMG_ECANCELLED, FSIMG_EIO
	};
	fsimg_write_options_t options;
	fsimg_options_t context;
	fixture_t fixture;
	memory_sink_t sink;
	uint64_t last_write = 0, tail_write = 0;
	bool cancel = false;

	tree_reset();
	add_file(block_size + 1, "/partial-block");
	reproducible_options(&options);
	options.min_free_bytes = 128 * 1024 + block_size;
	fsimg_options_init(&context);
	context.cancelled = cancelled;
	context.cancel_argument = &cancel;
	/* Measure success, then fail/cancel free fill and fail tail fill. */
	for (unsigned i = 0; i < ARRAY_SIZE(expected); i++) {
		fsimg_status_t status;

		cancel = false;
		fixture_open_with(&fixture, &context, 0);
		CHECK_CASE(fixture_plan(&fixture, &options, false) == FSIMG_OK,
		    "fill fault %u: %s", i, fixture.error.message);
		sink_open(&fixture, &sink, POISON);
		/* The single file ends in the last allocated block. */
		sink.watch_offset = fixture.plan->common.info.allocated_bytes - 1;
		if (i == 1)
			sink.fail_write_at = last_write;
		else if (i == 2) {
			sink.cancel = &cancel;
			sink.cancel_write_at = last_write;
		} else if (i == 3)
			sink.fail_write_at = tail_write;
		status = emit_into(&fixture, &sink);
		CHECK(status == expected[i]);
		if (i == 0) {
			last_write = sink.writes;
			/* Keep the fill write, which supersedes the initial zeroing. */
			tail_write = sink.watch_write;
			CHECK(tail_write != 0 && tail_write < last_write);
			CHECK(sink.bytes[sink.watch_offset] == 0xff);
		}
		free(sink.bytes);
		fixture_close(&fixture);
	}
}

static void
changed_source(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t sink;

	tree_reset();
	add_file(32, "/changed");
	reproducible_options(&options);
	plan_tree(&fixture, &options);
	sink_open(&fixture, &sink, POISON);
	source_changed = true;
	CHECK(emit_into(&fixture, &sink) == FSIMG_ESOURCE_CHANGED);
	free(sink.bytes);
	fixture_close(&fixture);
}

static unsigned failed;

static void
run_case(const char *name, void (*test)(void))
{
	pid_t pid;
	int status;

	fflush(NULL);
	pid = fork();
	CHECK(pid != -1);
	if (pid == 0) {
		test();
		exit(0);
	}
	CHECK(waitpid(pid, &status, 0) == pid);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		failed++;
		fprintf(stderr, "FAIL %s block=%u inline=%u\n", name,
		    block_size, inline_limit);
	} else
		printf("PASS %s block=%u inline=%u\n", name,
		    block_size, inline_limit);
}

int
main(void)
{
	static const uint32_t blocks[] = { 512, 1024, 4096, 65536, 4194304 };

	for (unsigned b = 0; b < ARRAY_SIZE(blocks); b++) {
		block_size = blocks[b];
		for (unsigned i = 0; i < 4; i++) {
			inline_limit = i == 0 ? 0 : i == 1 ? 1 : i == 2 ? 64 :
			    (block_size / 8 < 1022 ? block_size / 8 : 1022);
			run_case("prefix names and skip-list boundaries", round_trip);
		}
		inline_limit = 64;
		disk_minor_version = 1;
		run_case("disk version 2.1", round_trip);
		disk_minor_version = 0;
		fill_byte = 0xff;
		run_case("erased fill and ZERO sources", round_trip);
		fill_byte = 0;
	}
	block_size = 65536;
	run_case("empty and 253/254/600-entry directories", empty_and_wide);
	block_size = 4096;
	inline_limit = 0;
	run_case("deep directories", deep_tree);
	run_case("source order, budget and repeated planning", identity);
	run_case("only superblock version and CRC change", version_identity);
	run_case("only free blocks and file tails change", fill_identity);
	run_case("settings, size and entry refusals", refusals);
	fill_byte = 0xff;
	run_case("allocation, scratch, write, flush and cancellation", faults);
	run_case("file tail and free fill faults", fill_faults);
	fill_byte = 0;
	run_case("changed source", changed_source);
	return (failed != 0);
}
