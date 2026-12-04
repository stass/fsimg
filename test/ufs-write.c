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
#include "freebsd/fs.h"
#include "fsimg-endian.h"
#include "internal.h"
#include "test.h"
#include "write-ufs.h"
#include "writer.h"

/*
 * The byte provider, poisoned callback sink and extraction fixtures follow
 * erofs-write.c. Layout expectations below use on-disk fields and arithmetic
 * independent of the writer's layout iterator. Each scenario runs in a child
 * so one design disagreement does not hide the remaining results.
 *
 * In an out-of-tree build: make -j32 test-ufs-write && ./test-ufs-write.
 * FSIMG_UFS_WRITE_OUTPUT names an existing directory for exported images.
 */
#define BLOCK_DEFAULT	32768u
#define EPOCH	INT64_C(1700000000)
#define MAX_SPECS	66000u
#define MAX_PATH	320u
#define READ_CHUNK	65536u
#define POISON	0xa5u
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static uint32_t block_size = BLOCK_DEFAULT;
static uint32_t frag_size = 4096;
static uint64_t volume_size = 16u << 20;

#define CHECK_CASE(condition, ...) do { \
	if (!(condition)) { \
		fprintf(stderr, __VA_ARGS__); \
		fputc('\n', stderr); \
		fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, \
		    #condition); \
		exit(1); \
	} \
} while (0)

/*
 * A tree under test: entries the test adds to a writer. A spec's mode is
 * the permission bits, 0 leaving them absent; its owner and time are given
 * only when owned or stamped.
 */
typedef struct spec {
	const char	*path;
	fsimg_entry_kind_t kind;
	uint64_t	 size;
	bool		 zero;	/* explicit ZERO source, never provider bytes */
	uint32_t	 mode;
	bool		 owned;
	uint32_t	 uid;
	uint32_t	 gid;
	bool		 stamped;
	int64_t		 mtime;
	uint32_t	 mtime_nsec;
	const char	*target;	/* a link's target; its size */
} spec_t;

typedef struct tree {
	spec_t		 specs[MAX_SPECS];
	char		 paths[MAX_SPECS][MAX_PATH];
	size_t		 count;
} tree_t;

static tree_t tree;

typedef struct fixture {
	fsimg_ctx_t	*ctx;
	fsimg_writer_t	*writer;
	ufs_plan_t	*plan;
	fsimg_error_t	 error;
	uint64_t	 memory_baseline;
} fixture_t;

typedef struct memory_sink {
	unsigned char	*bytes;
	uint64_t	 length;
	uint64_t	 writes;
	uint64_t	 written_bytes;
	bool		 mapped;	/* fresh anonymous mapping, initially zero */
	uint64_t	 fail_write_at;	/* 1-based; 0 for none */
	bool		 fail_flush;
	bool		*cancel;
	uint64_t	 cancel_write_at;
} memory_sink_t;

static void tree_reset(void);
static spec_t *tree_add(fsimg_entry_kind_t, uint64_t, const char *, ...);
static spec_t *add_file(uint64_t, const char *, ...);
static spec_t *add_directory(const char *);
static spec_t *with_owner(spec_t *, uint32_t, uint32_t);
static spec_t *with_time(spec_t *, int64_t, uint32_t);
static void base_options(fsimg_write_options_t *);
static void reproducible_options(fsimg_write_options_t *);
static fsimg_status_t new_writer(fsimg_ctx_t *, const fsimg_write_options_t *,
    fsimg_writer_t **, fsimg_error_t *);
static void fixture_open_with(fixture_t *, const fsimg_options_t *, uint32_t);
static void fixture_open(fixture_t *);
static void fixture_close(fixture_t *);
static unsigned char spec_byte(uint64_t, uint64_t);
static fsimg_status_t provider_validate(void *, uint64_t, fsimg_error_t *);
static fsimg_status_t provider_read(void *, uint64_t, uint64_t, void *, size_t,
    size_t *, fsimg_error_t *);
static fsimg_status_t add_spec(fixture_t *, const spec_t *);
static fsimg_status_t fixture_plan(fixture_t *, const fsimg_write_options_t *,
    bool);
static void plan_tree(fixture_t *, const fsimg_write_options_t *);
static ufs_row_t row_at(fixture_t *, uint64_t);
static void catalog_path(fixture_t *, uint64_t, char *, size_t);
static const char *skip_slash(const char *);
static uint64_t id_of_path(fixture_t *, const char *);
static fsimg_status_t memory_size(void *, uint64_t *, fsimg_error_t *);
static fsimg_status_t memory_read(void *, uint64_t, void *, size_t, size_t *,
    fsimg_error_t *);
static fsimg_status_t memory_write(void *, uint64_t, const void *, size_t,
    size_t *, fsimg_error_t *);
static fsimg_status_t memory_flush(void *, fsimg_error_t *);
static fsimg_status_t mapped_zero(void *, uint64_t, uint64_t, fsimg_error_t *);
static fsimg_status_t memory_io(fixture_t *, memory_sink_t *, bool,
    fsimg_io_t **);
static void sink_open(fixture_t *, memory_sink_t *, unsigned char);
static fsimg_status_t emit_into(fixture_t *, memory_sink_t *);
static void emit_tree(fixture_t *, memory_sink_t *, unsigned char);
static uint32_t expected_mode(const spec_t *);
static uint64_t expected_size(const spec_t *);
static fsimg_timestamp_t expected_time(const spec_t *, bool, int64_t);
static size_t spec_at_path(const char *);
static void check_content(fsimg_reader_t *, const fsimg_entry_t *, size_t);
static void check_entry(fsimg_reader_t *, const fsimg_entry_t *, size_t, bool,
    int64_t);
static fsimg_reader_t *open_reader(fixture_t *, memory_sink_t *, fsimg_io_t **);
static void check_enumeration(fixture_t *, memory_sink_t *, bool);
static void check_verification(fixture_t *, memory_sink_t *);
static void make_temp_directory(char *, size_t);
static void remove_tree(const char *);
static void check_host_file(const char *, size_t);
static void check_extraction(fixture_t *, memory_sink_t *);
static const unsigned char *inode_bytes(const fixture_t *,
    const memory_sink_t *, uint64_t);
static void check_zero(const memory_sink_t *, uint64_t, uint64_t, const char *);
static void check_zero_regions(fixture_t *, memory_sink_t *);
static void export_image(const memory_sink_t *, const char *);
static void build_round_trip_tree(void);
static uint64_t expected_frags(uint64_t);
static uint64_t disk_data_pointer(const memory_sink_t *,
    const unsigned char *, uint64_t);
static void check_directory_padding(const memory_sink_t *,
    const unsigned char *);
static void check_inode_padding(const memory_sink_t *, const unsigned char *);
static void check_inode_allocations(fixture_t *, memory_sink_t *);
static void check_image(fixture_t *, memory_sink_t *, bool);
static void test_round_trip(void);
static uint64_t expected_sequence_fragment(const memory_sink_t *, uint64_t);
static void test_indirect_preorder(void);
static void test_triple_indirect_boundary(void);
static void test_maximum_file_size(void);
static void test_default_empty_label(void);
static void test_unaligned_inode_density(void);
static void test_directory_chunk_boundary(void);
static void test_directory_indirect(void);
static void test_initialized_inode_groups(void);
static void test_initialized_inode_cap(void);
static void test_reproducible_identity(void);
static void test_variant_validation(void);
static void test_changed_host_sources(void);
static bool cancelled(void *);
static void test_emit_faults(void);
static void test_short_link_length_guard(void);
static void test_super_codec(void);
static void test_setting_refusals(void);
static void test_entry_refusals(void);
static void test_directory_link_limit(void);
static void test_recorded_newfs_geometry(void);
static void test_dry_run_geometry_below_group_minimum(void);
static void test_small_volume_sizing(void);
static void test_volume_too_large_for_sizes(void);
static void run_case(const char *, void (*test)(void));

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

static spec_t *
with_owner(spec_t *spec, uint32_t uid, uint32_t gid)
{
	spec->owned = true;
	spec->uid = uid;
	spec->gid = gid;
	return (spec);
}

static spec_t *
with_time(spec_t *spec, int64_t seconds, uint32_t nanoseconds)
{
	spec->stamped = true;
	spec->mtime = seconds;
	spec->mtime_nsec = nanoseconds;
	return (spec);
}

static void
base_options(fsimg_write_options_t *options)
{
	fsimg_write_options_init(options);
	options->label = "test";
	options->allocation_unit_bytes = frag_size;
	options->ufs_block_bytes = block_size;
	options->volume_bytes = volume_size;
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
	return (fsimg_writer_new_variant(ctx, &fsimg_ufs_format,
	    &fsimg_ufs_format.variants[1], options, writer, error));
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

	if (spec->target != NULL)
		return ((unsigned char)spec->target[offset]);
	return ((unsigned char)(index * 131 + offset * 7 + offset / 251));
}

static fsimg_status_t
provider_validate(void *argument FSIMG_UNUSED, uint64_t id FSIMG_UNUSED,
    fsimg_error_t *error FSIMG_UNUSED)
{
	return (FSIMG_OK);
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
	if (spec->mode != 0) {
		entry.metadata.valid |= FSIMG_META_MODE;
		entry.metadata.mode = spec->mode;
	}
	if (spec->owned) {
		entry.metadata.valid |= FSIMG_META_OWNER;
		entry.metadata.uid = spec->uid;
		entry.metadata.gid = spec->gid;
	}
	if (spec->stamped) {
		entry.metadata.valid |= FSIMG_META_MODIFIED | FSIMG_META_ACCESSED |
		    FSIMG_META_CHANGED | FSIMG_META_CREATED;
		entry.metadata.modified = (fsimg_timestamp_t){
		    .seconds = spec->mtime,
		    .nanoseconds = spec->mtime_nsec,
		    .precision_ns = 1,
		    .basis = FSIMG_TIME_UTC };
		entry.metadata.accessed = entry.metadata.modified;
		entry.metadata.accessed.seconds++;
		entry.metadata.changed = entry.metadata.modified;
		entry.metadata.changed.seconds += 2;
		entry.metadata.created = entry.metadata.modified;
		entry.metadata.created.seconds--;
	}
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
		fixture->plan = (ufs_plan_t *)plan;
	return (status);
}

static void
plan_tree(fixture_t *fixture, const fsimg_write_options_t *options)
{
	fsimg_status_t status;

	fixture_open(fixture);
	status = fixture_plan(fixture, options, false);
	CHECK_CASE(status == FSIMG_OK,
	    "planning f=%u b=%u volume=%ju failed with %d: %s (%s)",
	    options->allocation_unit_bytes, options->ufs_block_bytes,
	    (uintmax_t)options->volume_bytes, status, fixture->error.message,
	    fixture->error.path);
}

static ufs_row_t
row_at(fixture_t *fixture, uint64_t id)
{
	ufs_row_t row;

	CHECK(ufs_row_get(fixture->plan, id, &row, NULL) == FSIMG_OK);
	return (row);
}

static void
catalog_path(fixture_t *fixture, uint64_t id, char *out, size_t length)
{
	const fsimg_catalog_entry_t *entry;

	CHECK(fsimg_catalog_get(fixture->writer, id, &entry, NULL) ==
	    FSIMG_OK);
	snprintf(out, length, "%s", entry->entry.path);
}

static const char *
skip_slash(const char *path)
{
	return (path[0] == '/' ? path + 1 : path);
}

static uint64_t
id_of_path(fixture_t *fixture, const char *path)
{
	for (uint64_t id = 1; id <= fixture->writer->count; id++) {
		char found[MAX_PATH];

		catalog_path(fixture, id, found, sizeof(found));
		if (strcmp(skip_slash(found), skip_slash(path)) == 0)
			return (id);
	}
	fprintf(stderr, "no catalog entry %s\n", path);
	CHECK(false);
	return (0);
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
/* Only the initial zeroing is skipped: a fresh anonymous mapping is zero. */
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

static uint32_t
expected_mode(const spec_t *spec)
{
	if (spec->mode != 0)
		return (spec->mode & 07777);
	if (spec->kind == FSIMG_ENTRY_FILE || spec->kind == FSIMG_ENTRY_FIFO)
		return (0644);
	return (0755);
}

static uint64_t
expected_size(const spec_t *spec)
{
	if (spec->kind == FSIMG_ENTRY_FILE || spec->kind == FSIMG_ENTRY_SYMLINK)
		return (spec->size);
	return (0);
}

static fsimg_timestamp_t
expected_time(const spec_t *spec, bool reproducible, int64_t format_time)
{
	fsimg_timestamp_t time = { .seconds = format_time };

	if (!reproducible && spec->stamped) {
		time.seconds = spec->mtime;
		time.nanoseconds = spec->mtime_nsec;
	}
	return (time);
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

static void
check_entry(fsimg_reader_t *reader, const fsimg_entry_t *entry, size_t index,
    bool reproducible, int64_t format_time)
{
	const spec_t *spec = &tree.specs[index];
	const fsimg_metadata_t *metadata = &entry->metadata;
	fsimg_timestamp_t time;

	CHECK_CASE(entry->kind == spec->kind, "%s: kind %d, want %d",
	    entry->path, entry->kind, spec->kind);
	CHECK_CASE(entry->size == expected_size(spec),
	    "%s: size %ju, want %ju", entry->path, (uintmax_t)entry->size,
	    (uintmax_t)expected_size(spec));
	CHECK_CASE((metadata->valid & (FSIMG_META_MODE | FSIMG_META_OWNER |
	    FSIMG_META_MODIFIED)) == (FSIMG_META_MODE | FSIMG_META_OWNER |
	    FSIMG_META_MODIFIED), "%s: valid %#x", entry->path,
	    metadata->valid);
	CHECK_CASE(metadata->mode == expected_mode(spec),
	    "%s: mode %o, want %o", entry->path, metadata->mode,
	    expected_mode(spec));
	CHECK_CASE(metadata->uid == (spec->owned ? spec->uid : 0) &&
	    metadata->gid == (spec->owned ? spec->gid : 0),
	    "%s: owner %u:%u", entry->path, metadata->uid, metadata->gid);
	time = expected_time(spec, reproducible, format_time);
	CHECK_CASE(metadata->modified.seconds == time.seconds &&
	    metadata->modified.nanoseconds == time.nanoseconds,
	    "%s: time %jd.%09u, want %jd.%09u", entry->path,
	    (intmax_t)metadata->modified.seconds,
	    metadata->modified.nanoseconds, (intmax_t)time.seconds,
	    time.nanoseconds);
	CHECK((metadata->valid & (FSIMG_META_ACCESSED | FSIMG_META_CHANGED |
	    FSIMG_META_CREATED)) == (FSIMG_META_ACCESSED | FSIMG_META_CHANGED |
	    FSIMG_META_CREATED));
	CHECK(metadata->accessed.seconds == time.seconds +
	    (!reproducible && spec->stamped ? 1 : 0));
	CHECK(metadata->accessed.nanoseconds == time.nanoseconds);
	CHECK(metadata->changed.seconds == time.seconds +
	    (!reproducible && spec->stamped ? 2 : 0));
	CHECK(metadata->changed.nanoseconds == time.nanoseconds);
	CHECK(metadata->created.seconds == time.seconds -
	    (!reproducible && spec->stamped ? 1 : 0));
	CHECK(metadata->created.nanoseconds == time.nanoseconds);
	check_content(reader, entry, index);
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
check_enumeration(fixture_t *fixture, memory_sink_t *sink, bool reproducible)
{
	const int64_t format_time = fixture->plan->format_time;
	bool seen[MAX_SPECS] = { false };
	const fsimg_entry_t *entry;
	fsimg_reader_t *reader;
	fsimg_io_t *input;
	fsimg_status_t status;
	size_t count = 0, index;

	reader = open_reader(fixture, sink, &input);
	while ((status = fsimg_reader_next(reader, &entry, NULL)) ==
	    FSIMG_OK) {
		count++;
		index = spec_at_path(entry->path);
		CHECK_CASE(!seen[index], "%s is enumerated twice", entry->path);
		seen[index] = true;
		check_entry(reader, entry, index, reproducible, format_time);
	}
	CHECK(status == FSIMG_DONE);
	CHECK_CASE(count == tree.count, "%zu entries, want %zu", count,
	    tree.count);
	for (size_t i = 0; i < tree.count; i++)
		CHECK_CASE(seen[i], "%s is not enumerated", tree.specs[i].path);
	fsimg_reader_free(reader);
	fsimg_io_free(input);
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

static void
make_temp_directory(char *path, size_t length)
{
	const char *base = getenv("TMPDIR");

	snprintf(path, length, "%s/fsimg-ufs-write-XXXXXX",
	    base != NULL && base[0] != '\0' ? base : "/tmp");
	CHECK(mkdtemp(path) != NULL);
}

static void
remove_tree(const char *path)
{
	char child[1024];
	struct dirent *entry;
	struct stat st;
	DIR *dir;

	dir = opendir(path);
	CHECK(dir != NULL);
	while ((entry = readdir(dir)) != NULL) {
		if (strcmp(entry->d_name, ".") == 0 ||
		    strcmp(entry->d_name, "..") == 0)
			continue;
		CHECK((size_t)snprintf(child, sizeof(child), "%s/%s", path,
		    entry->d_name) < sizeof(child));
		CHECK(lstat(child, &st) == 0);
		if (S_ISDIR(st.st_mode))
			remove_tree(child);
		else
			CHECK(unlink(child) == 0);
	}
	CHECK(closedir(dir) == 0);
	CHECK(rmdir(path) == 0);
}

static void
check_host_file(const char *path, size_t index)
{
	static unsigned char buffer[READ_CHUNK];
	const uint64_t size = tree.specs[index].size;
	struct stat st;
	uint64_t offset = 0;
	size_t length;
	FILE *file;

	CHECK_CASE(stat(path, &st) == 0, "%s was not extracted", path);
	CHECK_CASE((uint64_t)st.st_size == size, "%s: size %jd, want %ju",
	    path, (intmax_t)st.st_size, (uintmax_t)size);
	file = fopen(path, "rb");
	CHECK(file != NULL);
	while ((length = fread(buffer, 1, sizeof(buffer), file)) > 0) {
		for (size_t i = 0; i < length; i++)
			CHECK_CASE(buffer[i] == spec_byte(index, offset + i),
			    "%s: byte %ju differs", path,
			    (uintmax_t)(offset + i));
		offset += length;
	}
	CHECK(offset == size);
	CHECK(fclose(file) == 0);
}

static void
check_extraction(fixture_t *fixture, memory_sink_t *sink)
{
	static const char *const selection[] = { "/small" };
	fsimg_extract_options_t options;
	char directory[256], path[512];
	fsimg_reader_t *reader;
	fsimg_error_t error;
	fsimg_io_t *input;
	fsimg_status_t status;
	size_t extracted = 0;
	int fd;

	make_temp_directory(directory, sizeof(directory));
	fd = open(directory, O_RDONLY | O_DIRECTORY);
	CHECK(fd != -1);
	fsimg_extract_options_init(&options);
	options.selections = selection;
	options.selection_count = 1;
	reader = open_reader(fixture, sink, &input);
	status = fsimg_extract_at(reader, fd, "out", &options, &error);
	CHECK_CASE(status == FSIMG_OK, "extraction failed with %d: %s (%s)",
	    status, error.message, error.path);
	for (size_t i = 0; i < tree.count; i++) {
		if (strncmp(tree.specs[i].path, "/small/", 7) != 0 ||
		    tree.specs[i].kind != FSIMG_ENTRY_FILE)
			continue;
		snprintf(path, sizeof(path), "%s/out%s", directory,
		    tree.specs[i].path);
		check_host_file(path, i);
		extracted++;
	}
	CHECK(extracted == 4);
	fsimg_reader_free(reader);
	fsimg_io_free(input);
	CHECK(close(fd) == 0);
	remove_tree(directory);
}

/* Read inode bytes by their disk address, without the writer's rows. */
static const unsigned char *
inode_bytes(const fixture_t *fixture, const memory_sink_t *sink, uint64_t ino)
{
	const ufs_geometry_t *g = &fixture->plan->geometry;
	uint64_t at;

	at = ufs_inode_block(g, ino) * g->fsize +
	    ufs_inode_slot(g, ino) * UFS2_INODE_BYTES;
	CHECK(at <= sink->length - UFS2_INODE_BYTES);
	return (sink->bytes + at);
}

static void
check_zero(const memory_sink_t *sink, uint64_t start, uint64_t length,
    const char *what)
{
	CHECK(start <= sink->length && length <= sink->length - start);
	for (uint64_t i = 0; i < length; i++)
		CHECK_CASE(sink->bytes[start + i] == 0,
		    "%s: nonzero byte at %ju", what, (uintmax_t)(start + i));
}

/*
 * The disk's free bitmap is the zero-scan oracle; the writer's allocation
 * iterator is deliberately not used. Unallocated inode slots are scanned
 * even above cg_initediblk, where a reader would not load them.
 */
static void
check_zero_regions(fixture_t *fixture, memory_sink_t *sink)
{
	const ufs_geometry_t *g = &fixture->plan->geometry;
	const unsigned char *raw, *map;
	uint64_t at;

	check_zero(sink, 0, UFS_SUPER_AT_UFS2 - UFS_RECOVERY_BYTES, "boot");
	at = UFS_SUPER_AT_UFS2 + UFS_SUPER_BYTES;
	check_zero(sink, at, UFS_SUPER_AREA_BYTES - UFS_SUPER_BYTES,
	    "primary superblock tail");
	check_zero(sink, (uint64_t)g->sb->fs_csaddr * g->fsize +
	    g->ncg * UFS_CS_BYTES, g->sb->fs_cssize - g->ncg * UFS_CS_BYTES,
	    "summary padding");
	for (uint32_t c = 0; c < g->ncg; c++) {
		check_zero(sink, ufs_group_header(g, c) * g->fsize + g->cgsize,
		    g->bsize - g->cgsize, "group block tail");
		raw = sink->bytes + ufs_group_header(g, c) * g->fsize;
		map = raw + g->cg.freeoff;
		for (uint32_t f = 0; f < ufs_group_frags(g, c); f++) {
			if ((map[f / 8] & (1u << (f % 8))) != 0)
				check_zero(sink,
				    ((uint64_t)c * g->fpg + f) * g->fsize,
				    g->fsize, "free fragment");
		}
		map = raw + g->cg.iusedoff;
		for (uint32_t i = 0; i < g->ipg; i++) {
			if ((c == 0 && i < 2) ||
			    (map[i / 8] & (1u << (i % 8))) == 0) {
				at = (uint64_t)(inode_bytes(fixture, sink,
				    (uint64_t)c * g->ipg + i) - sink->bytes);
				check_zero(sink, at, UFS2_INODE_BYTES,
				    "unused inode");
			}
		}
		at = ufs_group_sblock(g, c) * g->fsize + UFS_SUPER_BYTES;
		check_zero(sink, at, UFS_SUPER_AREA_BYTES - UFS_SUPER_BYTES,
		    "backup superblock tail");
	}
}

static void
export_image(const memory_sink_t *sink, const char *name)
{
	const char *directory = getenv("FSIMG_UFS_WRITE_OUTPUT");
	char path[1024];
	FILE *file;

	if (directory == NULL || directory[0] == '\0')
		return;
	CHECK((size_t)snprintf(path, sizeof(path), "%s/%s.ufs", directory,
	    name) < sizeof(path));
	file = fopen(path, "wb");
	CHECK(file != NULL);
	CHECK(fwrite(sink->bytes, 1, (size_t)sink->length, file) == sink->length);
	CHECK(fclose(file) == 0);
}

static char targets[3][1001];

static void
build_round_trip_tree(void)
{
	static const size_t lengths[] = { 119, 120, 1000 };
	uint64_t sizes[] = { 0, 1, frag_size - 1, frag_size, frag_size + 1,
	    block_size - 1, block_size, block_size + 1,
	    12 * block_size - 1, 12 * block_size, 12 * block_size + 1 };
	spec_t *spec;

	tree_reset();
	add_directory("/empty");
	add_directory("/nested")->mode = 0700;
	add_directory("/nested/inner");
	with_owner(add_file(37, "/nested/inner/owned"), 70000,
	    4000000000u)->mode = 0640;
	with_time(add_file(17, "/timestamp"), -1234567, 987654321);
	tree_add(FSIMG_ENTRY_FIFO, 0, "/pipe")->mode = 0620;
	for (size_t i = 0; i < ARRAY_SIZE(sizes); i++)
		add_file(sizes[i], "/tail-%02zu", i);
	for (size_t i = 0; i < ARRAY_SIZE(lengths); i++) {
		memset(targets[i], 'a' + (int)i, lengths[i]);
		targets[i][lengths[i]] = '\0';
		spec = tree_add(FSIMG_ENTRY_SYMLINK, lengths[i],
		    "/link-%zu", lengths[i]);
		spec->target = targets[i];
	}
	add_directory("/small");
	add_directory("/small/sub");
	add_file(0, "/small/empty");
	add_file(1, "/small/one");
	add_file(5000, "/small/sub/five-thousand");
	add_file(9000, "/small/sub/nine-thousand");
}

/*
 * Below direct block 12 a partial last block holds ceil(tail/fsize)
 * fragments. At logical block 12 and beyond the last block is full.
 * All three levels of pointer blocks count toward di_blocks too.
 */
static uint64_t
expected_frags(uint64_t size)
{
	uint64_t blocks = (size + block_size - 1) / block_size;
	uint64_t indirect = 0, remaining;
	uint64_t per_block = block_size / 8;
	uint64_t fragments = block_size / frag_size;

	if (blocks == 0)
		return (0);
	if (blocks <= 12)
		return ((blocks - 1) * fragments +
		    ((size - (blocks - 1) * block_size + frag_size - 1) /
		    frag_size));
	remaining = blocks - 12;
	indirect = 1;
	if (remaining > per_block) {
		remaining -= per_block;
		if (remaining <= per_block * per_block)
			indirect += 1 + (remaining + per_block - 1) / per_block;
		else {
			indirect += 1 + per_block;
			remaining -= per_block * per_block;
			indirect += 1 +
			    (remaining + per_block * per_block - 1) /
			    (per_block * per_block) +
			    (remaining + per_block - 1) / per_block;
		}
	}
	return ((blocks + indirect) * fragments);
}

/* Resolve direct through triple-indirect addresses from on-disk words. */
static uint64_t
disk_data_pointer(const memory_sink_t *sink, const unsigned char *inode,
    uint64_t lbn)
{
	uint64_t table, at, span, slot, per_block = block_size / 8;
	unsigned level;

	if (lbn < 12)
		return (fsimg_load_le64(inode + 112 + 8 * lbn));
	lbn -= 12;
	span = per_block;
	for (level = 1; level < 3 && lbn >= span; level++) {
		lbn -= span;
		span *= per_block;
	}
	CHECK(lbn < span);
	table = fsimg_load_le64(inode + 208 + 8 * (level - 1));
	while (level-- != 0) {
		span /= per_block;
		slot = lbn / span;
		lbn %= span;
		CHECK(table > 0 && table < sink->length / frag_size);
		at = table * frag_size + slot * 8;
		CHECK(at <= sink->length - 8);
		table = fsimg_load_le64(sink->bytes + at);
	}
	return (table);
}

/* Every directory record's terminator and unused suffix must be zero. */
static void
check_directory_padding(const memory_sink_t *sink, const unsigned char *inode)
{
	uint64_t size = fsimg_load_le64(inode + 16), address, at;
	uint32_t used, length, name_length;

	for (uint64_t offset = 0; offset < size; offset += 512) {
		address = disk_data_pointer(sink, inode, offset / block_size);
		CHECK(address > 0 && address < sink->length / frag_size);
		at = address * frag_size + offset % block_size;
		CHECK(at <= sink->length - 512);
		for (used = 0; used < 512; used += length) {
			CHECK(used <= 512 - 8);
			length = fsimg_load_le16(sink->bytes + at + used + 4);
			name_length = sink->bytes[at + used + 7];
			CHECK(length >= 8 + name_length + 1 && length <= 512 - used);
			check_zero(sink, at + used + 8 + name_length,
			    length - 8 - name_length, "directory record padding");
		}
	}
}

/* Scan directory records and allocated tail slack, including the root. */
static void
check_inode_padding(const memory_sink_t *sink, const unsigned char *raw)
{
	uint64_t size = fsimg_load_le64(raw + 16);
	uint64_t tail = size % block_size, last, capacity, address;

	if ((fsimg_load_le16(raw) & UFS_IFMT) == UFS_IFDIR)
		check_directory_padding(sink, raw);
	if (fsimg_load_le64(raw + 24) == 0 || tail == 0)
		return;
	last = size / block_size;
	capacity = last < 12 ? (tail + frag_size - 1) / frag_size *
	    frag_size : block_size;
	address = disk_data_pointer(sink, raw, last);
	CHECK(address > 0 && address < sink->length / frag_size);
	check_zero(sink, address * frag_size + tail, capacity - tail,
	    "allocated tail slack");
}

static void
check_inode_allocations(fixture_t *fixture, memory_sink_t *sink)
{
	ufs_inode_t inode;
	uint64_t id, want;
	const unsigned char *raw;
	const spec_t *spec;

	check_inode_padding(sink, inode_bytes(fixture, sink, 2));
	for (size_t i = 0; i < tree.count; i++) {
		spec = &tree.specs[i];
		id = id_of_path(fixture, spec->path);
		raw = inode_bytes(fixture, sink, id + 2);
		ufs_inode_decode(UFS_VERSION_2, raw, &inode);
		check_inode_padding(sink, raw);
		if (spec->kind == FSIMG_ENTRY_FIFO ||
		    (spec->kind == FSIMG_ENTRY_SYMLINK && spec->size < 120))
			want = 0;
		else
			want = expected_frags(inode.size);
		CHECK_CASE(inode.blocks == want * (frag_size / 512),
		    "%s: di_blocks=%ju, expected %ju", spec->path,
		    (uintmax_t)inode.blocks, (uintmax_t)(want * (frag_size / 512)));
	}
}

static void
check_image(fixture_t *fixture, memory_sink_t *sink, bool reproducible)
{
	check_enumeration(fixture, sink, reproducible);
	check_verification(fixture, sink);
	check_inode_allocations(fixture, sink);
	check_zero_regions(fixture, sink);
}

static void
test_round_trip(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t sink;
	char name[80];

	build_round_trip_tree();
	base_options(&options);
	options.volume_uuid[0] = 1;
	plan_tree(&fixture, &options);
	emit_tree(&fixture, &sink, POISON);
	snprintf(name, sizeof(name), "round-trip-%u-%u", frag_size, block_size);
	export_image(&sink, name);
	check_image(&fixture, &sink, false);
	check_extraction(&fixture, &sink);
	free(sink.bytes);
	fixture_close(&fixture);
}

/*
 * Inspect the actual pointer words, then read every byte through the
 * reader. Single: 12 data, pointer, data. Double: 12 data, single and its
 * 512 data, double, its first single, and that single's data. The second
 * double child must follow the first child's full span.
 */
/*
 * Enumerate physical whole blocks and exclude the format's reserved
 * intervals. This deliberately uses a spatial scan, rather than the
 * production sequence translator or plan rows, to locate a sequence byte.
 */
static uint64_t
expected_sequence_fragment(const memory_sink_t *sink, uint64_t position)
{
	struct fs sb;
	uint64_t ordinal = position / (block_size / frag_size);
	uint64_t summary_end, group, relative;

	ufs_super_decode(sink->bytes + UFS_SUPER_AT_UFS2, &sb);
	summary_end = ((uint64_t)sb.fs_csaddr +
	    ((uint32_t)sb.fs_cssize + frag_size - 1) / frag_size +
	    (block_size / frag_size) - 1) / (block_size / frag_size) *
	    (block_size / frag_size);
	CHECK(sb.fs_fpg % (block_size / frag_size) == 0);
	for (uint64_t at = 0; at + block_size / frag_size <=
	    (uint64_t)sb.fs_size; at += block_size / frag_size) {
		group = at / (uint32_t)sb.fs_fpg;
		relative = at % (uint32_t)sb.fs_fpg;
		if ((group == 0 && at < summary_end) ||
		    (group != 0 && relative >= (uint32_t)sb.fs_sblkno &&
		    relative < (uint32_t)sb.fs_dblkno))
			continue;
		if (ordinal == 0)
			return (at + position % (block_size / frag_size));
		ordinal--;
	}
	CHECK(false);
	return (0);
}

static void
test_indirect_preorder(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t sink;
	const unsigned char *raw;
	uint64_t id, first, single, doubly, child, next, start, address;

	tree_reset();
	add_file(13 * block_size - 1, "/single");
	add_file((12 + 512 + 512 + 1) * (uint64_t)block_size - 1, "/double");
	reproducible_options(&options);
	plan_tree(&fixture, &options);
	emit_tree(&fixture, &sink, POISON);
	for (size_t i = 0; i < tree.count; i++) {
		id = id_of_path(&fixture, tree.specs[i].path);
		/* The root holds one fragment; /double sorts before /single. */
		CHECK(id == (i == 0 ? 2 : 1));
		start = block_size / frag_size;
		if (i == 0)
			start += expected_frags(tree.specs[1].size);
		raw = inode_bytes(&fixture, &sink, id + 2);
		first = fsimg_load_le64(raw + 112);
		single = fsimg_load_le64(raw + 112 + 12 * 8);
		address = expected_sequence_fragment(&sink,
		    start + 12 * (block_size / frag_size));
		CHECK(single == address);
		CHECK(single > first);
		CHECK(fsimg_load_le64(sink.bytes + single * frag_size) ==
		    single + block_size / frag_size);
		if (i == 0)
			continue;
		doubly = fsimg_load_le64(raw + 112 + 13 * 8);
		address = expected_sequence_fragment(&sink,
		    start + (12 + 1 + 512) * (block_size / frag_size));
		CHECK(doubly == address);
		child = fsimg_load_le64(sink.bytes + doubly * frag_size);
		next = fsimg_load_le64(sink.bytes + doubly * frag_size + 8);
		CHECK(child == doubly + block_size / frag_size);
		address = expected_sequence_fragment(&sink,
		    start + (12 + 1 + 512 + 1 + 1 + 512) *
		    (block_size / frag_size));
		CHECK(next == address);
		CHECK(fsimg_load_le64(sink.bytes + child * frag_size) ==
		    child + block_size / frag_size);
		CHECK(fsimg_load_le64(sink.bytes + next * frag_size) ==
		    next + block_size / frag_size);
	}
	export_image(&sink, "indirect");
	check_image(&fixture, &sink, true);
	free(sink.bytes);
	fixture_close(&fixture);
}

/*
 * The first triple-indirect block follows 12 + 512 + 512^2 data blocks.
 * ZERO sources still allocate every block in UFS; placed emission skips
 * their bytes. Check the emitted inode and boundary pointer tree directly:
 * the anonymous zero mapping keeps only metadata and checked boundary pages
 * resident. Full-volume verification would also fault in untouched pages.
 */
static void
test_triple_indirect_boundary(void)
{
	fsimg_write_options_t options;
	fsimg_plan_info_t info;
	fixture_t fixture;
	memory_sink_t sink;
	const unsigned char *raw;
	uint64_t last = 12 + 512 + UINT64_C(512) * 512;
	uint64_t triple, doubly, single, data, id;

	tree_reset();
	add_file((last + 1) * block_size, "/triple")->zero = true;
	reproducible_options(&options);
	options.volume_bytes = 0;
	plan_tree(&fixture, &options);
	CHECK(fsimg_plan_get_info(&fixture.plan->common, &info, NULL) ==
	    FSIMG_OK);
	bzero(&sink, sizeof(sink));
	sink.length = info.volume_bytes;
	CHECK(sink.length <= SIZE_MAX);
	sink.bytes = mmap(NULL, (size_t)sink.length, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	CHECK(sink.bytes != MAP_FAILED);
	sink.mapped = true;
	CHECK_CASE(emit_into(&fixture, &sink) == FSIMG_OK,
	    "triple emission: %s", fixture.error.message);
	CHECK(sink.written_bytes < (UINT64_C(32) << 20));

	id = id_of_path(&fixture, "/triple");
	raw = inode_bytes(&fixture, &sink, id + 2);
	CHECK(fsimg_load_le64(raw + 16) == (last + 1) * block_size);
	CHECK(fsimg_load_le64(raw + 24) ==
	    expected_frags(tree.specs[0].size) * (frag_size / 512));
	triple = fsimg_load_le64(raw + 224);
	CHECK(triple > 0 && triple < sink.length / frag_size);
	doubly = fsimg_load_le64(sink.bytes + triple * frag_size);
	CHECK(doubly == triple + block_size / frag_size);
	single = fsimg_load_le64(sink.bytes + doubly * frag_size);
	CHECK(single == doubly + block_size / frag_size);
	data = fsimg_load_le64(sink.bytes + single * frag_size);
	CHECK(data == single + block_size / frag_size);
	CHECK(disk_data_pointer(&sink, raw, last) == data);
	CHECK(disk_data_pointer(&sink, raw, last - 1) ==
	    triple - block_size / frag_size);
	check_zero(&sink, data * frag_size, block_size, "triple data");
	check_zero(&sink, triple * frag_size + 8, block_size - 8,
	    "unused triple pointers");
	check_zero(&sink, doubly * frag_size + 8, block_size - 8,
	    "unused double pointers");
	check_zero(&sink, single * frag_size + 8, block_size - 8,
	    "unused single pointers");
	CHECK(munmap(sink.bytes, (size_t)sink.length) == 0);
	fixture_close(&fixture);
}

/* Planning has no output handle, even for a file at the format limit. */
static void
test_maximum_file_size(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	fsimg_status_t status;
	ufs_row_t row;
	uint64_t max = (12 + UINT64_C(512) + UINT64_C(512) * 512 +
	    UINT64_C(512) * 512 * 512) * block_size - 1;

	for (unsigned extra = 0; extra <= 1; extra++) {
		tree_reset();
		add_file(max + extra, "/limit")->zero = true;
		reproducible_options(&options);
		options.volume_bytes = 0;
		fixture_open(&fixture);
		status = fixture_plan(&fixture, &options, false);
		CHECK_CASE(status == (extra == 0 ? FSIMG_OK : FSIMG_EUNSUPPORTED),
		    "max file + %u: %d %s", extra, status,
		    fixture.error.message);
		if (extra == 0) {
			CHECK(fixture.plan->sb->fs_maxfilesize == max);
			row = row_at(&fixture, id_of_path(&fixture, "/limit"));
			CHECK(row.size == max);
		} else {
			CHECK(fixture.plan == NULL);
			CHECK(strstr(fixture.error.message, "file-size limit") != NULL);
		}
		fixture_close(&fixture);
	}
}

static void
test_default_empty_label(void)
{
	fsimg_write_options_t options;
	fsimg_volume_info_t info;
	fixture_t fixture;
	memory_sink_t sink;
	fsimg_reader_t *reader;
	fsimg_io_t *input;

	tree_reset();
	fsimg_write_options_init(&options);
	CHECK(options.label == NULL);
	options.flags |= FSIMG_WRITE_REPRODUCIBLE;
	options.epoch = EPOCH;
	plan_tree(&fixture, &options);
	emit_tree(&fixture, &sink, POISON);
	reader = open_reader(&fixture, &sink, &input);
	CHECK(fsimg_reader_get_info(reader, &info, NULL) == FSIMG_OK);
	CHECK(info.label[0] == '\0');
	fsimg_reader_free(reader);
	fsimg_io_free(input);
	check_verification(&fixture, &sink);
	free(sink.bytes);
	fixture_close(&fixture);
}

static void
test_unaligned_inode_density(void)
{
	fsimg_write_options_t options;
	fsimg_plan_info_t info;
	fixture_t fixture;
	memory_sink_t sink;

	tree_reset();
	for (unsigned i = 0; i < 250; i++)
		add_file(0, "/f%04u", i);
	fsimg_write_options_init(&options);
	options.label = "density";
	options.flags |= FSIMG_WRITE_REPRODUCIBLE;
	options.epoch = EPOCH;
	options.ufs_bytes_per_inode = 8193;
	plan_tree(&fixture, &options);
	CHECK(fsimg_plan_get_info(&fixture.plan->common, &info, NULL) ==
	    FSIMG_OK);
	CHECK_CASE(info.volume_bytes % fixture.plan->sizes.fsize == 0 &&
	    info.volume_bytes % 512 == 0,
	    "density 8193: volume %ju is not fragment/sector aligned (f=%u)",
	    (uintmax_t)info.volume_bytes, fixture.plan->sizes.fsize);
	emit_tree(&fixture, &sink, POISON);
	check_verification(&fixture, &sink);
	free(sink.bytes);
	fixture_close(&fixture);
}

/* Dots take 24 bytes; names of 235 and 235 take 244 each. */
static void
test_directory_chunk_boundary(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t sink;
	char name[237];
	ufs_row_t root;

	for (unsigned extra = 0; extra < 2; extra++) {
		tree_reset();
		memset(name, 'a', 235);
		name[235] = '\0';
		add_file(0, "/%s", name);
		memset(name, 'b', 235 + extra);
		name[235 + extra] = '\0';
		add_file(0, "/%s", name);
		reproducible_options(&options);
		plan_tree(&fixture, &options);
		root = row_at(&fixture, 0);
		CHECK_CASE(root.size == (extra == 0 ? 512 : 1024),
		    "name +%u: directory size %ju", extra, (uintmax_t)root.size);
		emit_tree(&fixture, &sink, POISON);
		check_image(&fixture, &sink, true);
		free(sink.bytes);
		fixture_close(&fixture);
	}
}

static void
test_directory_indirect(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t sink;
	char suffix[241];
	ufs_row_t root;

	tree_reset();
	memset(suffix, 'x', 240);
	suffix[240] = '\0';
	for (unsigned i = 0; i < 240; i++)
		add_file(0, "/%04u%s", i, suffix);
	reproducible_options(&options);
	plan_tree(&fixture, &options);
	root = row_at(&fixture, 0);
	CHECK(root.size > 12 * block_size);
	emit_tree(&fixture, &sink, POISON);
	export_image(&sink, "wide-directory");
	check_image(&fixture, &sink, true);
	free(sink.bytes);
	fixture_close(&fixture);
}

/*
 * With 1 MiB, 512/4096 newfs records four groups of 272 inodes. Sweep
 * below, at and above inode-block and group boundaries, including empty
 * later groups. Smaller geometries where ipg caps the two-block floor
 * are covered separately below.
 */
static void
test_initialized_inode_groups(void)
{
	static const unsigned counts[] = { 0, 12, 13, 14, 29, 30, 269, 270,
	    271, 286, 550 };
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t sink;
	const ufs_geometry_t *g;
	struct cg group;
	uint64_t low, used, want;

	for (size_t n = 0; n < ARRAY_SIZE(counts); n++) {
		tree_reset();
		for (unsigned i = 0; i < counts[n]; i++)
			add_file(0, "/f%05u", i);
		reproducible_options(&options);
		plan_tree(&fixture, &options);
		g = &fixture.plan->geometry;
		CHECK(g->ncg > 1);
		emit_tree(&fixture, &sink, POISON);
		for (uint32_t c = 0; c < g->ncg; c++) {
			ufs_cg_decode(sink.bytes + ufs_group_header(g, c) *
			    g->fsize, &group);
			low = (uint64_t)c * g->ipg;
			used = tree.count + 3 > low ? tree.count + 3 - low : 0;
			if (used > g->ipg)
				used = g->ipg;
			want = (used + g->inopb - 1) / g->inopb * g->inopb;
			if (want < 2 * g->inopb)
				want = 2 * g->inopb;
			if (want > g->ipg)
				want = g->ipg;
			CHECK_CASE(group.cg_initediblk == want,
			    "%u files group %u: initediblk=%u, expected %ju",
			    counts[n], c, group.cg_initediblk, (uintmax_t)want);
		}
		check_image(&fixture, &sink, true);
		free(sink.bytes);
		fixture_close(&fixture);
	}
}

static void
test_initialized_inode_cap(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t sink;
	struct cg group;

	tree_reset();
	reproducible_options(&options);
	options.volume_bytes = 262144;
	plan_tree(&fixture, &options);
	CHECK(fixture.plan->geometry.ipg == 16);
	emit_tree(&fixture, &sink, POISON);
	for (uint32_t c = 0; c < fixture.plan->geometry.ncg; c++) {
		ufs_cg_decode(sink.bytes + ufs_group_header(
		    &fixture.plan->geometry, c) * frag_size, &group);
		CHECK(group.cg_initediblk == 16);
	}
	check_image(&fixture, &sink, true);
	free(sink.bytes);
	fixture_close(&fixture);
}

static void
test_reproducible_identity(void)
{
	static const struct {
		bool reverse;
		uint64_t memory;
		bool scratch;
		const char *zone;
	} variants[] = {
		{ false, 0, false, "UTC0" },
		{ true, 0, false, "UTC0" },
		{ false, 16u << 20, false, "UTC0" },
		{ true, 16u << 20, true, "UTC0" },
		{ false, 0, false, "EST5EDT" },
		{ true, 0, true, "IST-5:30" }
	};
	fsimg_write_options_t options;
	fsimg_options_t context;
	fsimg_stats_t stats;
	fixture_t fixture;
	memory_sink_t sink, reference = { 0 };
	char directory[256];
	fsimg_status_t status;
	int fd;

	build_round_trip_tree();
	/* Enough metadata to force a one-page cache to spill. */
	for (unsigned i = 0; i < 300; i++)
		add_file(i, "/extra-%04u", i);
	for (size_t i = 0; i < ARRAY_SIZE(variants); i++) {
		fsimg_options_init(&context);
		fd = -1;
		if (variants[i].memory != 0)
			context.memory_bytes = variants[i].memory;
		if (variants[i].scratch) {
			make_temp_directory(directory, sizeof(directory));
			fd = open(directory, O_RDONLY | O_DIRECTORY);
			CHECK(fd != -1);
			context.scratch_directory_fd = fd;
			context.scratch_bytes = 16u << 20;
		}
		CHECK(setenv("TZ", variants[i].zone, 1) == 0);
		tzset();
		reproducible_options(&options);
		fixture_open_with(&fixture, &context,
		    variants[i].scratch ? 1 : 0);
		status = fixture_plan(&fixture, &options, variants[i].reverse);
		CHECK_CASE(status == FSIMG_OK, "variant %zu plan: %d %s", i,
		    status, fixture.error.message);
		emit_tree(&fixture, &sink, i % 2 == 0 ? POISON : 0x5a);
		check_zero_regions(&fixture, &sink);
		CHECK(fsimg_ctx_get_stats(fixture.ctx, &stats, NULL) == FSIMG_OK);
		if (variants[i].scratch)
			CHECK(stats.scratch_peak > 0);
		if (i == 0)
			reference = sink;
		else {
			CHECK(sink.length == reference.length);
			CHECK_CASE(bcmp(sink.bytes, reference.bytes,
			    (size_t)sink.length) == 0, "variant %zu differs", i);
			free(sink.bytes);
		}
		fixture_close(&fixture);
		if (fd != -1) {
			CHECK(close(fd) == 0);
			remove_tree(directory);
		}
	}
	free(reference.bytes);
}

static void
test_variant_validation(void)
{
	static const char *const names[] = { "ufs1", "ufs2" };
	fsimg_write_options_t options;
	fsimg_error_t error;
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;

	/* The registered names: ufs1 reads only, ufs2 also writes. */
	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		reproducible_options(&options);
		writer = NULL;
		CHECK(fsimg_writer_new(ctx, names[i], &options, &writer,
		    &error) == (i == 0 ? FSIMG_EUNSUPPORTED : FSIMG_OK));
		CHECK((writer != NULL) == (i == 1));
		fsimg_writer_free(writer);
	}
	fsimg_ctx_free(ctx);
	reproducible_options(&options);
	CHECK(ufs_write_validate(&options, 2, &error) == FSIMG_OK);
	reproducible_options(&options);
	CHECK(ufs_write_validate(&options, 1, &error) == FSIMG_EUNSUPPORTED);
}

/* Real host sources exercise reopening rather than a simulated error code. */
static void
test_changed_host_sources(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t sink;
	const fsimg_plan_t *plan;
	char directory[256];
	fsimg_status_t status;
	int fd, file;

	for (unsigned link = 0; link < 2; link++) {
		make_temp_directory(directory, sizeof(directory));
		fd = open(directory, O_RDONLY | O_DIRECTORY);
		CHECK(fd != -1);
		if (link != 0)
			CHECK(symlinkat("a", fd, "source") == 0);
		else {
			file = openat(fd, "source", O_WRONLY | O_CREAT | O_EXCL, 0600);
			CHECK(file != -1);
			CHECK(close(file) == 0);
		}
		fixture_open(&fixture);
		reproducible_options(&options);
		CHECK(new_writer(fixture.ctx, &options, &fixture.writer,
		    &fixture.error) == FSIMG_OK);
		CHECK(fsimg_writer_add_tree(fixture.writer, fd, "/",
		    &fixture.error) == FSIMG_OK);
		CHECK(fsimg_writer_plan(fixture.writer, &plan,
		    &fixture.error) == FSIMG_OK);
		fixture.plan = (ufs_plan_t *)plan;
		if (link != 0) {
			CHECK(unlinkat(fd, "source", 0) == 0);
			CHECK(symlinkat("longer", fd, "source") == 0);
		} else {
			file = openat(fd, "source", O_WRONLY);
			CHECK(file != -1);
			CHECK(write(file, "x", 1) == 1);
			CHECK(close(file) == 0);
		}
		sink_open(&fixture, &sink, POISON);
		status = emit_into(&fixture, &sink);
		CHECK_CASE(status == FSIMG_ESOURCE_CHANGED,
		    "%s changed: %d %s", link != 0 ? "link" : "empty file",
		    status, fixture.error.message);
		free(sink.bytes);
		fixture_close(&fixture);
		CHECK(close(fd) == 0);
		remove_tree(directory);
	}
}

static bool
cancelled(void *argument)
{
	return (*(bool *)argument);
}

static void
test_emit_faults(void)
{
	fsimg_write_options_t options;
	fsimg_options_t context;
	fixture_t fixture;
	memory_sink_t sink;
	fsimg_io_t *output;
	fsimg_status_t status;
	uint64_t writes;
	bool cancel = false, succeeded = false;
	unsigned failures = 0;

	build_round_trip_tree();
	reproducible_options(&options);
	plan_tree(&fixture, &options);
	emit_tree(&fixture, &sink, POISON);
	writes = sink.writes;
	free(sink.bytes);
	fixture_close(&fixture);
	for (unsigned i = 0; i < 4; i++) {
		plan_tree(&fixture, &options);
		sink_open(&fixture, &sink, POISON);
		if (i == 0)
			sink.fail_write_at = 1;
		else if (i == 1)
			sink.fail_write_at = writes / 2;
		else
			sink.fail_write_at = writes;
		if (i == 3) {
			sink.fail_write_at = 0;
			sink.fail_flush = true;
		}
		CHECK(emit_into(&fixture, &sink) == FSIMG_EIO);
		free(sink.bytes);
		fixture_close(&fixture);
	}

	/* Create the I/O object before arming failure, so init itself is hit. */
	for (uint64_t attempt = 1; attempt < 256 && !succeeded; attempt++) {
		plan_tree(&fixture, &options);
		sink_open(&fixture, &sink, POISON);
		CHECK(memory_io(&fixture, &sink, true, &output) == FSIMG_OK);
		fsimg_test_fail_alloc_after(fixture.ctx, attempt);
		status = fsimg_writer_emit(fixture.writer, output, &fixture.error);
		fsimg_test_fail_alloc_after(fixture.ctx, 0);
		CHECK_CASE(status == FSIMG_OK || status == FSIMG_ENOMEM,
		    "allocation %ju: %d %s", (uintmax_t)attempt, status,
		    fixture.error.message);
		succeeded = status == FSIMG_OK;
		failures += status == FSIMG_ENOMEM;
		fsimg_io_free(output);
		free(sink.bytes);
		fixture_close(&fixture);
	}
	CHECK(succeeded && failures >= 6);
	printf("emission: %u allocation failures, 3 write failures, "
	    "1 flush failure, 2 cancellations\n", failures);

	fsimg_options_init(&context);
	context.cancelled = cancelled;
	context.cancel_argument = &cancel;
	fixture_open_with(&fixture, &context, 0);
	CHECK(fixture_plan(&fixture, &options, false) == FSIMG_OK);
	sink_open(&fixture, &sink, POISON);
	CHECK(memory_io(&fixture, &sink, true, &output) == FSIMG_OK);
	cancel = true;
	CHECK(fsimg_writer_emit(fixture.writer, output, &fixture.error) ==
	    FSIMG_ECANCELLED);
	fsimg_io_free(output);
	free(sink.bytes);
	fixture_close(&fixture);

	cancel = false;
	fixture_open_with(&fixture, &context, 0);
	CHECK(fixture_plan(&fixture, &options, false) == FSIMG_OK);
	sink_open(&fixture, &sink, POISON);
	sink.cancel = &cancel;
	sink.cancel_write_at = writes - 2;
	CHECK(memory_io(&fixture, &sink, true, &output) == FSIMG_OK);
	CHECK(fsimg_writer_emit(fixture.writer, output, &fixture.error) ==
	    FSIMG_ECANCELLED);
	CHECK(cancel && sink.writes >= sink.cancel_write_at);
	fsimg_io_free(output);
	free(sink.bytes);
	fixture_close(&fixture);
}

/*
 * A host link mutation is normally caught before reaching the emitter.
 * Mismatch only the row's inline length to exercise the emitter's own
 * comparison with the target length returned by the common source path.
 */
static void
test_short_link_length_guard(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	memory_sink_t sink;
	ufs_row_t row;
	uint64_t id;

	tree_reset();
	tree_add(FSIMG_ENTRY_SYMLINK, 1, "/link")->target = "a";
	reproducible_options(&options);
	plan_tree(&fixture, &options);
	id = id_of_path(&fixture, "/link");
	row = row_at(&fixture, id);
	row.size = 2;
	CHECK(ufs_row_set(fixture.plan, id, &row, NULL) == FSIMG_OK);
	sink_open(&fixture, &sink, POISON);
	CHECK(emit_into(&fixture, &sink) == FSIMG_ESOURCE_CHANGED);
	CHECK(strstr(fixture.error.message, "changed length") != NULL);
	free(sink.bytes);
	fixture_close(&fixture);
}

static void
test_super_codec(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	struct fs decoded;
	unsigned char first[UFS_SUPER_BYTES], second[UFS_SUPER_BYTES];

	tree_reset();
	reproducible_options(&options);
	plan_tree(&fixture, &options);
	memset(first, POISON, sizeof(first));
	ufs_super_encode(fixture.plan->sb, first);
	ufs_super_decode(first, &decoded);
	memset(second, 0x5a, sizeof(second));
	ufs_super_encode(&decoded, second);
	CHECK(bcmp(first, second, sizeof(first)) == 0);
	CHECK(decoded.fs_fpg == fixture.plan->sb->fs_fpg);
	CHECK(decoded.fs_ipg == fixture.plan->sb->fs_ipg);
	CHECK(decoded.fs_ncg == fixture.plan->sb->fs_ncg);
	CHECK(decoded.fs_size == fixture.plan->sb->fs_size);
	fixture_close(&fixture);
}

static void
test_setting_refusals(void)
{
	fsimg_write_options_t options;
	fsimg_error_t error;
	fixture_t fixture;
	char long_label[33];
	static const char *const labels[] = { "", "A-Z_09", "bad label",
	    "bad/label", "bad.label", "\xc3\xa9" };

	reproducible_options(&options);
	options.ufs_block_bytes = 512;
	CHECK(ufs_write_validate(&options, 2, &error) == FSIMG_EINVAL);
	reproducible_options(&options);
	options.sector_bytes = 4096;
	CHECK(ufs_write_validate(&options, 2, &error) == FSIMG_EINVAL);
	for (size_t i = 0; i < ARRAY_SIZE(labels); i++) {
		reproducible_options(&options);
		options.label = labels[i];
		CHECK(ufs_write_validate(&options, 2, &error) ==
		    (i < 2 ? FSIMG_OK : FSIMG_EINVAL));
	}
	memset(long_label, 'a', 32);
	long_label[32] = '\0';
	reproducible_options(&options);
	options.label = long_label;
	CHECK(ufs_write_validate(&options, 2, &error) == FSIMG_EINVAL);
	long_label[31] = '\0';
	CHECK(ufs_write_validate(&options, 2, &error) == FSIMG_OK);

	tree_reset();
	reproducible_options(&options);
	options.allocation_unit_bytes = 512;
	options.ufs_block_bytes = 4096;
	/* Recorded newfs case: high density is reduced to 876031. */
	options.volume_bytes = 67108864;
	options.ufs_bytes_per_inode = INT32_MAX;
	fixture_open(&fixture);
	CHECK(fixture_plan(&fixture, &options, false) == FSIMG_EINVAL);
	CHECK_CASE(strstr(fixture.error.message, "2147483647") != NULL &&
	    strstr(fixture.error.message, "876031") != NULL,
	    "density diagnostic: %s", fixture.error.message);
	fixture_close(&fixture);
}

/*
 * Devices and sockets never reach the UFS writer: the common catalog
 * carries no device number and refuses them as malformed entries before
 * any format sees them. A name past 255 bytes is the writer's refusal.
 */
static void
test_entry_refusals(void)
{
	static const fsimg_entry_kind_t kinds[] = { FSIMG_ENTRY_CHAR_DEVICE,
	    FSIMG_ENTRY_BLOCK_DEVICE, FSIMG_ENTRY_SOCKET };
	fsimg_write_options_t options;
	fixture_t fixture;
	fsimg_status_t status;
	bool all_refused = true;
	char name[257];

	for (size_t i = 0; i < ARRAY_SIZE(kinds); i++) {
		tree_reset();
		tree_add(kinds[i], 0, "/special");
		reproducible_options(&options);
		fixture_open(&fixture);
		status = fixture_plan(&fixture, &options, false);
		if (status != FSIMG_EINVAL ||
		    fixture.error.operation != FSIMG_OP_CATALOG) {
			fprintf(stderr, "kind %u: got %d, expected the catalog's "
			    "refusal: %s\n", kinds[i], status,
			    fixture.error.message);
			all_refused = false;
		}
		fixture_close(&fixture);
	}
	tree_reset();
	memset(name, 'n', 256);
	name[256] = '\0';
	add_file(0, "/%s", name);
	reproducible_options(&options);
	fixture_open(&fixture);
	status = fixture_plan(&fixture, &options, false);
	if (status != FSIMG_EUNSUPPORTED) {
		fprintf(stderr, "256-byte name: got %d: %s\n", status,
		    fixture.error.message);
		all_refused = false;
	}
	fixture_close(&fixture);
	CHECK(all_refused);
}

static void
test_directory_link_limit(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	ufs_row_t root;
	fsimg_status_t status;

	for (unsigned count = 65498; count <= 65499; count++) {
		tree_reset();
		for (unsigned i = 0; i < count; i++)
			tree_add(FSIMG_ENTRY_DIRECTORY, 0, "/d%05u", i);
		reproducible_options(&options);
		options.volume_bytes = 512u << 20;
		fixture_open(&fixture);
		status = fixture_plan(&fixture, &options, false);
		CHECK_CASE(status == (count == 65498 ? FSIMG_OK :
		    FSIMG_EUNSUPPORTED), "%u directories: %d %s", count,
		    status, fixture.error.message);
		if (status == FSIMG_OK) {
			root = row_at(&fixture, 0);
			CHECK(root.links == 65500);
		}
		fixture_close(&fixture);
	}
}

/* Values transcribed from newfs -N: volume, fragment, block, ncg, fpg, ipg. */
static void
test_recorded_newfs_geometry(void)
{
	static const struct {
		uint64_t bytes;
		uint32_t fragment;
		uint32_t block;
		uint32_t ncg;
		uint32_t fpg;
		uint32_t ipg;
	} cases[] = {
		{ 262144, 4096, 4096, 2, 32, 16 },
		{ 1048576, 1024, 8192, 4, 264, 160 },
		{ 327680, 2048, 16384, 2, 96, 64 },
		{ 1048576, 4096, 32768, 1, 256, 128 },
		{ 1048576, 512, 4096, 4, 520, 272 },
		{ 1048576, 4096, 4096, 4, 65, 48 },
		{ 1048576, 8192, 65536, 1, 128, 256 },
		{ 1048576, 65536, 65536, 1, 16, 256 },
		{ 67121152, 4096, 32768, 4, 4104, 2176 },
		{ 67108864, 512, 4096, 7, 18952, 9488 },
		{ 67108864, 8192, 65536, 4, 2056, 1280 },
		{ 1073741824, 2048, 16384, 7, 79440, 39744 }
	};
	fsimg_write_options_t options;
	fixture_t fixture;
	const ufs_geometry_t *g;
	fsimg_status_t status;
	bool matches, all_match = true;

	tree_reset();
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		reproducible_options(&options);
		options.volume_bytes = cases[i].bytes;
		options.allocation_unit_bytes = cases[i].fragment;
		options.ufs_block_bytes = cases[i].block;
		fixture_open(&fixture);
		status = fixture_plan(&fixture, &options, false);
		if (status != FSIMG_OK) {
			fprintf(stderr, "newfs size=%ju f=%u b=%u: plan %d %s\n",
			    (uintmax_t)cases[i].bytes, cases[i].fragment,
			    cases[i].block, status, fixture.error.message);
			all_match = false;
			fixture_close(&fixture);
			continue;
		}
		g = &fixture.plan->geometry;
		matches = g->ncg == cases[i].ncg && g->fpg == cases[i].fpg &&
		    g->ipg == cases[i].ipg;
		if (!matches)
			fprintf(stderr, "newfs size=%ju f=%u b=%u: got %u/%u/%u expected %u/%u/%u\n",
			    (uintmax_t)cases[i].bytes, cases[i].fragment,
			    cases[i].block, g->ncg, g->fpg, g->ipg, cases[i].ncg,
			    cases[i].fpg, cases[i].ipg);
		all_match = all_match && matches;
		fixture_close(&fixture);
	}
	CHECK(all_match);
}

/*
 * These newfs -N rows describe 64 KiB groups, smaller than the metadata
 * each group must contain: the superblock at a block boundary after the
 * primary's 8192-byte area, its own 8192-byte copy, a header block and
 * 64 inodes. A dry-run's printed geometry alone is not a valid image.
 * The writer's minimum-volume contract refuses these explicit sizes.
 */
static void
test_dry_run_geometry_below_group_minimum(void)
{
	static const uint32_t fragments[] = { 512, 1024 };
	fsimg_write_options_t options;
	fixture_t fixture;
	uint64_t group_bytes = 65536, metadata_bytes;

	tree_reset();
	for (size_t i = 0; i < ARRAY_SIZE(fragments); i++) {
		reproducible_options(&options);
		options.allocation_unit_bytes = fragments[i];
		options.ufs_block_bytes = fragments[i] * 8;
		options.volume_bytes = 262144;
		metadata_bytes = (73728 + options.ufs_block_bytes - 1) /
		    options.ufs_block_bytes * options.ufs_block_bytes +
		    8192 + options.ufs_block_bytes + 64 * UFS2_INODE_BYTES;
		CHECK(metadata_bytes > group_bytes);
		fixture_open(&fixture);
		CHECK(fixture_plan(&fixture, &options, false) == FSIMG_ERANGE);
		fixture_close(&fixture);
	}
}

/* Sizes in fragments, for an empty tree and a file occupying one fragment. */
static void
test_small_volume_sizing(void)
{
	static const struct {
		uint32_t fragment;
		uint32_t block;
		uint32_t automatic_empty;
		uint32_t automatic_file;
		uint32_t minimized_empty;
		uint32_t minimized_file;
	} cases[] = {
		{ .fragment = 512, .block = 4096,
		  .automatic_empty = 952, .automatic_file = 952,
		  .minimized_empty = 224, .minimized_file = 224 },
		{ .fragment = 1024, .block = 4096,
		  .automatic_empty = 412, .automatic_file = 412,
		  .minimized_empty = 96, .minimized_file = 96 },
		{ .fragment = 2048, .block = 4096,
		  .automatic_empty = 190, .automatic_file = 190,
		  .minimized_empty = 48, .minimized_file = 48 },
		{ .fragment = 4096, .block = 4096,
		  .automatic_empty = 24, .automatic_file = 25,
		  .minimized_empty = 24, .minimized_file = 25 },
		{ .fragment = 1024, .block = 8192,
		  .automatic_empty = 440, .automatic_file = 440,
		  .minimized_empty = 112, .minimized_file = 112 },
		{ .fragment = 2048, .block = 16384,
		  .automatic_empty = 80, .automatic_file = 80,
		  .minimized_empty = 80, .minimized_file = 80 },
		{ .fragment = 4096, .block = 32768,
		  .automatic_empty = 64, .automatic_file = 64,
		  .minimized_empty = 64, .minimized_file = 64 },
		{ .fragment = 8192, .block = 65536,
		  .automatic_empty = 64, .automatic_file = 64,
		  .minimized_empty = 64, .minimized_file = 64 },
		{ .fragment = 65536, .block = 65536,
		  .automatic_empty = 8, .automatic_file = 8,
		  .minimized_empty = 8, .minimized_file = 8 }
	};
	fsimg_write_options_t options;
	fsimg_plan_info_t info;
	fixture_t fixture;
	memory_sink_t sink;
	char name[128], expected_message[80];
	uint64_t automatic, expected, reached;
	fsimg_status_t status;

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		for (unsigned files = 0; files <= 1; files++) {
			tree_reset();
			if (files != 0)
				add_file(1, "/file");
			automatic = files == 0 ? cases[i].automatic_empty :
			    cases[i].automatic_file;
			for (unsigned minimize = 0; minimize <= 1; minimize++) {
				snprintf(name, sizeof(name), "f=%u b=%u files=%u "
				    "minimize=%u", cases[i].fragment, cases[i].block,
				    files, minimize);
				reproducible_options(&options);
				options.allocation_unit_bytes = cases[i].fragment;
				options.ufs_block_bytes = cases[i].block;
				options.volume_bytes = 0;
				if (minimize != 0)
					options.flags |= FSIMG_WRITE_MINIMIZE;
				expected = automatic;
				if (minimize != 0)
					expected = files == 0 ? cases[i].minimized_empty :
					    cases[i].minimized_file;

				fixture_open(&fixture);
				status = fixture_plan(&fixture, &options, false);
				CHECK_CASE(status == FSIMG_OK, "%s: plan %d: %s",
				    name, status, fixture.error.message);
				CHECK(fsimg_plan_get_info(&fixture.plan->common,
				    &info, NULL) == FSIMG_OK);
				CHECK_CASE(info.volume_bytes == expected * cases[i].fragment,
				    "%s: got %ju bytes, expected %ju fragments", name,
				    (uintmax_t)info.volume_bytes, (uintmax_t)expected);
				/* Label verification failures with the full sizing case. */
				printf("small volume: %s\n", name);
				emit_tree(&fixture, &sink, POISON);
				check_verification(&fixture, &sink);
				free(sink.bytes);
				fixture_close(&fixture);
			}

			/* Exact sizing searches from one fragment below the auto fit. */
			reproducible_options(&options);
			options.allocation_unit_bytes = cases[i].fragment;
			options.ufs_block_bytes = cases[i].block;
			options.volume_bytes = (automatic - 1) * cases[i].fragment;
			reached = automatic;
			/* This starting point reaches 81, while automatic reaches 80. */
			if (cases[i].fragment == 2048 && cases[i].block == 16384 &&
			    files != 0)
				reached = 81;
			snprintf(expected_message, sizeof(expected_message),
			    "size search from it fits at %ju bytes",
			    (uintmax_t)(reached * cases[i].fragment));
			fixture_open(&fixture);
			status = fixture_plan(&fixture, &options, false);
			CHECK_CASE(status == FSIMG_ERANGE &&
			    strstr(fixture.error.message, expected_message) != NULL,
			    "f=%u b=%u files=%u exact=%ju: got %d: %s; expected "
			    "ERANGE naming '%s'", cases[i].fragment, cases[i].block,
			    files, (uintmax_t)options.volume_bytes, status,
			    fixture.error.message, expected_message);
			fixture_close(&fixture);
		}
	}
}

static void
test_volume_too_large_for_sizes(void)
{
	fsimg_write_options_t options;
	fixture_t fixture;
	fsimg_status_t status;

	tree_reset();
	reproducible_options(&options);
	options.allocation_unit_bytes = 512;
	options.ufs_block_bytes = 4096;
	options.volume_bytes = UINT64_C(20) << 40;
	fixture_open(&fixture);
	/* Planning has no output handle: the 20 TiB image is never allocated. */
	status = fixture_plan(&fixture, &options, false);
	CHECK_CASE(status == FSIMG_ERANGE &&
	    strstr(fixture.error.message, "21990232555520 bytes cannot be "
	    "laid out with 4096-byte blocks and 512-byte fragments") != NULL &&
	    strstr(fixture.error.message,
	    "summary area not within group 0's data area") != NULL,
	    "20 TiB f=512 b=4096: got %d: %s", status, fixture.error.message);
	CHECK(fixture.plan == NULL);
	fixture_close(&fixture);
}

static unsigned scenarios, failed;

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
	scenarios++;
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		failed++;
		fprintf(stderr, "FAIL %s (fragment %u, block %u)\n", name,
		    frag_size, block_size);
	} else
		printf("PASS %s (fragment %u, block %u)\n", name,
		    frag_size, block_size);
}

int
main(void)
{
	static const uint32_t pairs[][2] = {
		{ 512, 4096 }, { 1024, 8192 }, { 2048, 16384 },
		{ 2048, 4096 }, { 4096, 4096 }, { 4096, 32768 },
		{ 8192, 65536 }, { 65536, 65536 }
	};

	for (size_t i = 0; i < ARRAY_SIZE(pairs); i++) {
		frag_size = pairs[i][0];
		block_size = pairs[i][1];
		run_case("round trip, tails, symlinks and poison", test_round_trip);
	}
	frag_size = 512;
	block_size = 4096;
	run_case("single and double indirect preorder", test_indirect_preorder);
	run_case("first triple-indirect block", test_triple_indirect_boundary);
	run_case("maximum file size at plan time", test_maximum_file_size);
	run_case("initialized options with no label", test_default_empty_label);
	run_case("automatic sizing with unaligned density",
	    test_unaligned_inode_density);
	run_case("directory exact chunk and byte spill",
	    test_directory_chunk_boundary);
	run_case("directory indirect blocks", test_directory_indirect);
	volume_size = 1048576;
	run_case("initialized inodes across groups", test_initialized_inode_groups);
	frag_size = 4096;
	block_size = 4096;
	run_case("initialized inode cap", test_initialized_inode_cap);
	volume_size = 16u << 20;
	block_size = 32768;
	run_case("reproducible identity", test_reproducible_identity);
	run_case("UFS variant IDs", test_variant_validation);
	run_case("changed empty file and short link", test_changed_host_sources);
	run_case("short link emitter length guard", test_short_link_length_guard);
	run_case("emitter faults", test_emit_faults);
	run_case("superblock codec", test_super_codec);
	run_case("setting refusals", test_setting_refusals);
	run_case("entry refusals", test_entry_refusals);
	run_case("directory link limit", test_directory_link_limit);
	run_case("recorded newfs geometry", test_recorded_newfs_geometry);
	run_case("small volume automatic, minimized and exact sizing",
	    test_small_volume_sizing);
	run_case("volume too large for its sizes", test_volume_too_large_for_sizes);
	run_case("dry-run geometry below group minimum",
	    test_dry_run_geometry_below_group_minimum);
	printf("ufs-write: %u scenarios, %u passed, %u failed\n", scenarios,
	    scenarios - failed, failed);
	return (failed == 0 ? 0 : 1);
}
