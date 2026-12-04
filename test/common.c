/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <sys/types.h>

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "emit.h"
#include "format.h"
#include "test.h"
#include "selection.h"

/* Test drivers exercise content and traversal contracts independently of
 * any on-disk format. A tiny FAT volume supplies the public reader's input
 * and lifetime; its driver is closed before installing the test driver.
 */
#define VOLUME_BYTES (1024u * 1024u)
#define DECODED_TARGET "dir/target"

typedef struct memory_image {
	unsigned char	*bytes;
	uint64_t	length;
	unsigned	reads;
} memory_image_t;

typedef enum link_corruption {
	LINK_UNCHANGED,
	LINK_SIZE_CHANGED,
	LINK_INITIALIZED_CHANGED,
	LINK_KIND_CHANGED
} link_corruption_t;

typedef struct reader_fixture {
	fsimg_ctx_t		*ctx;
	fsimg_io_t		*io;
	fsimg_reader_t		*reader;
	memory_image_t		image;
	link_corruption_t	corruption;
	const char		*refused_child;
	bool			refused_child_nested;
	bool			trees;
	bool			cancel_delivery;
	bool			cancelled;
	bool			fail_link_allocation;
	int			changed_host;
	bool			duplicate_second;
	bool			deep_second;
	unsigned		tree;
	unsigned		roots[2];
	unsigned		second_descents;
	unsigned		resolves;
	bool			span_mode;
	fsimg_extent_t		spans[2];
	const unsigned char	*span_bytes[2];
	fsimg_status_t		span_failure;
	bool			span_change_host;
	uint64_t		first_work;
	uint64_t		first_entries;
	uint64_t		second_work;
} reader_fixture_t;

static fsimg_status_t
memory_read(void *argument, uint64_t offset, void *buffer, size_t length,
    size_t *count, fsimg_error_t *error FSIMG_UNUSED)
{
	memory_image_t *image = argument;

	CHECK(offset <= image->length && length <= image->length - offset);
	bcopy(image->bytes + offset, buffer, length);
	*count = length;
	image->reads++;
	return (FSIMG_OK);
}

static fsimg_status_t
memory_write(void *argument, uint64_t offset, const void *buffer, size_t length,
    size_t *count, fsimg_error_t *error FSIMG_UNUSED)
{
	memory_image_t *image = argument;

	CHECK(offset <= image->length && length <= image->length - offset);
	bcopy(buffer, image->bytes + offset, length);
	*count = length;
	return (FSIMG_OK);
}

static fsimg_status_t
memory_size(void *argument, uint64_t *length, fsimg_error_t *error FSIMG_UNUSED)
{
	*length = ((memory_image_t *)argument)->length;
	return (FSIMG_OK);
}

static fsimg_status_t
memory_resize(void *argument, uint64_t length,
    fsimg_error_t *error FSIMG_UNUSED)
{
	CHECK(length <= VOLUME_BYTES);
	((memory_image_t *)argument)->length = length;
	return (FSIMG_OK);
}

static void
open_memory(fsimg_ctx_t *ctx, memory_image_t *image, fsimg_io_t **io)
{
	fsimg_io_ops_t ops;

	bzero(image, sizeof(*image));
	image->bytes = calloc(1, VOLUME_BYTES);
	CHECK(image->bytes != NULL);
	image->length = VOLUME_BYTES;
	fsimg_io_ops_init(&ops);
	ops.read_at = memory_read;
	ops.write_at = memory_write;
	ops.get_size = memory_size;
	ops.resize = memory_resize;
	CHECK(fsimg_io_from_callbacks(ctx, &ops, image, io, NULL) == FSIMG_OK);
}

static void
reader_close(fsimg_reader_t *reader FSIMG_UNUSED)
{
}

static fsimg_status_t
reader_key(fsimg_reader_t *reader FSIMG_UNUSED, const char *name,
    unsigned char *key, size_t *length, fsimg_error_t *error FSIMG_UNUSED)
{
	*length = strlen(name);
	bcopy(name, key, *length);
	return (FSIMG_OK);
}

static fsimg_status_t
reader_keys(fsimg_reader_t *reader, const char *name,
    const unsigned char *payload FSIMG_UNUSED, size_t length FSIMG_UNUSED,
    fsimg_directory_keys_t *keys, fsimg_error_t *error)
{
	keys->count = 1;
	return (reader_key(reader, name, keys->key[0], &keys->length[0], error));
}

/* Tree 0's omitted file is counted. Tree 1's omitted directory and its
 * children are checked without contributing to omissions or public counts.
 */
static fsimg_status_t
reader_prepare(fsimg_reader_t *reader, fsimg_directory_build_t *build,
    fsimg_error_t *error)
{
	typedef struct fixture_entry {
		const char *name;
		unsigned char kind;
	} fixture_entry_t;
	static const fixture_entry_t single[] = {
		{ "a", FSIMG_ENTRY_SYMLINK }, { "b", FSIMG_ENTRY_FILE }
	}, first[] = {
		{ "a", FSIMG_ENTRY_FILE }, { "\xff", FSIMG_ENTRY_FILE }
	}, second[] = {
		{ "a", FSIMG_ENTRY_FILE }, { "\xff", FSIMG_ENTRY_DIRECTORY }
	}, duplicate[] = {
		{ "a", FSIMG_ENTRY_FILE }, { "a", FSIMG_ENTRY_FILE }
	}, child[] = {
		{ "inside", FSIMG_ENTRY_FILE }
	}, deep_child[] = {
		{ "inside", FSIMG_ENTRY_DIRECTORY }
	};
	reader_fixture_t *f = reader->driver;
	const fixture_entry_t *entries;
	fsimg_status_t status;
	size_t count;
	uint32_t level = fsimg_directory_level(build);

	if (f->refused_child != NULL) {
		if (f->refused_child_nested && level == 0) {
			const unsigned char kind = FSIMG_ENTRY_DIRECTORY;

			return (fsimg_directory_admit(build, "dir", &kind, 1,
			    error));
		}
		status = fsimg_error_set(error, FSIMG_ECORRUPT, 0,
		    FSIMG_OP_READER, "test child refused");
		fsimg_directory_name_child(build, f->refused_child, error);
		return (status);
	}
	if (level != 0) {
		CHECK(f->trees && f->tree == 1);
		f->second_descents++;
		entries = child;
		if (f->deep_second && level == 1)
			entries = deep_child;
		count = 1;
	} else {
		f->roots[f->tree]++;
		entries = single;
		if (f->trees) {
			if (f->tree == 0)
				entries = first;
			else if (f->duplicate_second)
				entries = duplicate;
			else
				entries = second;
		}
		count = 2;
	}
	for (size_t i = 0; i < count; i++) {
		status = fsimg_directory_admit(build, entries[i].name,
		    &entries[i].kind, 1, error);
		if (status != FSIMG_OK)
			return (status);
	}
	return (FSIMG_OK);
}

static fsimg_status_t
reader_replay(fsimg_reader_t *reader, const char *name FSIMG_UNUSED,
    const unsigned char *payload, size_t length, fsimg_error_t *error)
{
	reader_fixture_t *f = reader->driver;
	fsimg_status_t status;

	CHECK(length == 1);
	reader->entry.kind = payload[0];
	if (reader->entry.kind == FSIMG_ENTRY_DIRECTORY)
		return (FSIMG_OK);
	if (reader->entry.kind == FSIMG_ENTRY_SYMLINK) {
		if (f->fail_link_allocation)
			fsimg_test_fail_alloc_after(f->ctx, 1);
		status = fsimg_reader_set_link_target(reader, DECODED_TARGET,
		    sizeof(DECODED_TARGET) - 1, error);
		if (status != FSIMG_OK)
			return (status);
		if (f->corruption == LINK_SIZE_CHANGED)
			reader->entry.size++;
		if (f->corruption == LINK_INITIALIZED_CHANGED)
			reader->initialized--;
		if (f->corruption == LINK_KIND_CHANGED)
			reader->entry.kind = FSIMG_ENTRY_FILE;
		return (FSIMG_OK);
	}
	reader->entry.size = reader->initialized = 3;
	return (FSIMG_OK);
}

static fsimg_status_t
reader_resolve(fsimg_reader_t *reader, uint64_t offset,
    fsimg_extent_t *extent, fsimg_error_t *error)
{
	reader_fixture_t *f = reader->driver;

	/* Resolving a decoded link is a contract violation, even if its
	 * backing bytes happened to match the declared target.
	 */
	CHECK(reader->link_length == 0);
	CHECK(reader->entry.kind == FSIMG_ENTRY_FILE);
	f->resolves++;
	if (f->span_mode) {
		size_t index = offset >= f->spans[1].logical_offset ? 1 : 0;

		if (index == 1 && f->span_failure != FSIMG_OK)
			return (fsimg_error_set(error, f->span_failure, 0,
			    FSIMG_OP_READER, "test span refused"));
		if (index == 1 && f->span_change_host)
			CHECK(ftruncate(f->changed_host, VOLUME_BYTES + 1) == 0);
		if (index == 1 && f->cancel_delivery)
			f->cancelled = true;
		*extent = f->spans[index];
		if (f->span_bytes[index] != NULL)
			reader->held = f->span_bytes[index];
		return (FSIMG_OK);
	}
	*extent = (fsimg_extent_t){ .image_offset = 0, .length = 3 };
	return (FSIMG_OK);
}

static fsimg_status_t
reader_verify(fsimg_reader_t *reader, unsigned flags,
    fsimg_verify_report_t *report, fsimg_error_t *error)
{
	reader_fixture_t *f = reader->driver;
	fsimg_status_t status;
	unsigned char bytes[64];

	/* Inject only after replay has established the decoded snapshot. This
	 * bypasses the outer read_at guards and exercises delivery's own checks.
	 */
	if (f->changed_host != -1 || f->cancel_delivery) {
		CHECK((flags & FSIMG_VERIFY_PAYLOAD) != 0);
		status = fsimg_walk_next(reader, error);
		if (status != FSIMG_OK)
			return (status);
		CHECK(reader->link_target != NULL && reader->link_length == 10);
		CHECK(reader->entry.path != NULL);
		CHECK(fsimg_reader_stable(reader, NULL) == FSIMG_OK);
		if (f->changed_host != -1)
			CHECK(ftruncate(f->changed_host, VOLUME_BYTES + 1) == 0);
		f->cancelled = f->cancel_delivery;
		memset(bytes, 0xa5, sizeof(bytes));
		status = fsimg_verify_payload(reader, bytes, sizeof(bytes), report,
		    error);
		for (size_t i = 0; i < sizeof(bytes); i++)
			CHECK(bytes[i] == 0xa5);
		return (status);
	}

	/* The walker yields children; account for the root separately. */
	report->directories = 1;
	CHECK(fsimg_walk_restart(reader, NULL) == FSIMG_ESTATE);
	for (f->tree = 0; f->tree < 2; f->tree++) {
		while ((status = fsimg_walk_next(reader, error)) == FSIMG_OK) {
			status = fsimg_verify_account(reader, report, error);
			if (status != FSIMG_OK)
				return (status);
			if ((flags & FSIMG_VERIFY_PAYLOAD) != 0) {
				status = fsimg_verify_payload(reader, bytes, sizeof(bytes),
				    report, error);
				if (status != FSIMG_OK)
					return (status);
			}
		}
		if (status != FSIMG_DONE)
			return (status);
		if (f->tree == 0) {
			f->first_work = reader->session.progress.work;
			f->first_entries = reader->session.progress.entries;
			status = fsimg_walk_restart(reader, error);
			if (status != FSIMG_OK)
				return (status);
			CHECK(reader->session.progress.work == f->first_work);
			CHECK(reader->session.progress.entries == f->first_entries);
		}
	}
	f->second_work = reader->session.progress.work;
	return (FSIMG_OK);
}

static const fsimg_reader_ops_t reader_ops = {
	.close = reader_close, .prepare = reader_prepare, .replay = reader_replay,
	.keys = reader_keys, .key = reader_key, .ambiguous = "duplicate test name",
	.name_profile = FSIMG_NAME_PROFILE_PORTABLE,
	.resolve = reader_resolve, .verify = reader_verify
};

static bool
reader_cancelled(void *argument)
{
	return (((reader_fixture_t *)argument)->cancelled);
}

static void
reader_fixture_open(reader_fixture_t *f)
{
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_options_t limits;

	bzero(f, sizeof(*f));
	f->changed_host = -1;
	fsimg_options_init(&limits);
	limits.cancelled = reader_cancelled;
	limits.cancel_argument = f;
	limits.memory_bytes = 32u * 1024u * 1024u;
	CHECK(fsimg_ctx_new(&limits, &f->ctx, NULL) == FSIMG_OK);
	open_memory(f->ctx, &f->image, &f->io);
	fsimg_write_options_init(&options);
	options.volume_bytes = VOLUME_BYTES;
	CHECK(fsimg_writer_new(f->ctx, "fat12", &options, &writer, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_emit(writer, f->io, NULL) == FSIMG_OK);
	fsimg_writer_free(writer);
	CHECK(fsimg_reader_open(f->ctx, f->io, NULL, &f->reader, NULL) == FSIMG_OK);
	f->reader->ops->close(f->reader);
	f->reader->driver = f;
	f->reader->ops = &reader_ops;
	f->reader->content_domain = (fsimg_extent_domain_t){
		.length = VOLUME_BYTES, .unit_bytes = 1 };
}

static void
reader_fixture_close(reader_fixture_t *f)
{
	fsimg_reader_free(f->reader);
	fsimg_io_free(f->io);
	free(f->image.bytes);
	CHECK(f->ctx->stats.memory_bytes == sizeof(*f->ctx));
	fsimg_ctx_free(f->ctx);
}

/* Replace the callback input with a real file before opening the reader,
 * so the public open captures the identity used by source-stability checks.
 */
static int
reader_fixture_use_host(reader_fixture_t *f, const char *directory)
{
	char path[128];
	int fd;

	CHECK(snprintf(path, sizeof(path), "%s/image", directory) <
	    (int)sizeof(path));
	fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
	CHECK(fd != -1);
	CHECK(write(fd, f->image.bytes, VOLUME_BYTES) == VOLUME_BYTES);
	CHECK(unlink(path) == 0);
	fsimg_reader_free(f->reader);
	fsimg_io_free(f->io);
	CHECK(fsimg_io_from_fd(f->ctx, fd, FSIMG_IO_READ | FSIMG_IO_WRITE,
	    &f->io, NULL) ==
	    FSIMG_OK);
	CHECK(fsimg_reader_open(f->ctx, f->io, NULL, &f->reader, NULL) == FSIMG_OK);
	CHECK(f->reader->host_identity);
	f->reader->ops->close(f->reader);
	f->reader->driver = f;
	f->reader->ops = &reader_ops;
	return (fd);
}

static void
check_reader_failed_without_snapshot(reader_fixture_t *f)
{
	const fsimg_entry_t *entry;
	fsimg_error_t error;
	unsigned char byte;
	size_t count;

	CHECK(f->reader->state == FSIMG_READER_FAILED);
	CHECK(f->reader->entry.path == NULL && f->reader->entry.kind == 0);
	CHECK(f->reader->entry.size == 0);
	CHECK(f->reader->link_target == NULL && f->reader->link_length == 0);
	CHECK(fsimg_reader_next(f->reader, &entry, &error) == FSIMG_ESTATE);
	CHECK(strcmp(error.message, "reader has failed") == 0);
	CHECK(fsimg_reader_read_at(f->reader, 0, &byte, 1, &count, &error) ==
	    FSIMG_ESTATE);
	CHECK(count == 0 && strcmp(error.message, "reader has failed") == 0);
}

static void
test_decoded_link_host_change_during_verification_is_terminal(void)
{
	reader_fixture_t f;
	fsimg_verify_report_t report;
	fsimg_error_t error;
	char directory[] = "common-reader-XXXXXX";
	int fd;

	CHECK(mkdtemp(directory) != NULL);
	reader_fixture_open(&f);
	fd = reader_fixture_use_host(&f, directory);
	f.changed_host = fd;
	CHECK(fsimg_verify(f.reader, FSIMG_VERIFY_PAYLOAD, &report, &error) ==
	    FSIMG_ESOURCE_CHANGED);
	CHECK(error.operation == FSIMG_OP_READER);
	CHECK(!report.complete && report.payload_bytes_read == 0);
	check_reader_failed_without_snapshot(&f);
	reader_fixture_close(&f);
	CHECK(close(fd) == 0);
	CHECK(rmdir(directory) == 0);
}

static void
test_decoded_link_cancellation_during_verification_is_terminal(void)
{
	reader_fixture_t f;
	fsimg_verify_report_t report;

	reader_fixture_open(&f);
	f.cancel_delivery = true;
	CHECK(fsimg_verify(f.reader, FSIMG_VERIFY_PAYLOAD, &report, NULL) ==
	    FSIMG_ECANCELLED);
	CHECK(!report.complete && report.payload_bytes_read == 0);
	f.cancelled = false;
	check_reader_failed_without_snapshot(&f);
	reader_fixture_close(&f);
}

static void
test_decoded_link_allocation_failure_during_advance_is_terminal(void)
{
	reader_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_error_t error;

	reader_fixture_open(&f);
	f.fail_link_allocation = true;
	CHECK(fsimg_reader_next(f.reader, &entry, &error) == FSIMG_ENOMEM);
	CHECK(entry == NULL);
	CHECK(f.ctx->allocation_attempts == 1);
	CHECK(error.status == FSIMG_ENOMEM);
	fsimg_test_fail_alloc_after(f.ctx, 0);
	check_reader_failed_without_snapshot(&f);
	reader_fixture_close(&f);
}

static void
test_decoded_link_reads_ranges_and_verification(void)
{
	reader_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_range_t range;
	fsimg_verify_report_t report = { .payload_bytes_read = 17 };
	unsigned char bytes[64];
	size_t count;
	unsigned reads;

	reader_fixture_open(&f);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(entry->kind == FSIMG_ENTRY_SYMLINK && entry->size == 10);
	reads = f.image.reads;
	CHECK(fsimg_reader_read_at(f.reader, 0, bytes, sizeof(bytes), &count,
	    NULL) == FSIMG_OK);
	CHECK(count == 10 && bcmp(bytes, DECODED_TARGET, 10) == 0);
	CHECK(fsimg_reader_read_at(f.reader, 4, bytes, 3, &count, NULL) == FSIMG_OK);
	CHECK(count == 3 && bcmp(bytes, "tar", 3) == 0);
	CHECK(fsimg_reader_read_at(f.reader, 9, bytes, 4, &count, NULL) == FSIMG_OK);
	CHECK(count == 1 && bytes[0] == 't');
	CHECK(fsimg_reader_read_at(f.reader, 10, bytes, 4, &count, NULL) == FSIMG_OK);
	CHECK(count == 0);
	CHECK(fsimg_reader_next_range(f.reader, 0, &range, NULL) == FSIMG_OK);
	CHECK(range.kind == FSIMG_RANGE_DATA && range.offset == 0 &&
	    range.length == 10);
	CHECK(fsimg_reader_next_range(f.reader, 10, &range, NULL) == FSIMG_DONE);
	memset(bytes, 0xa5, sizeof(bytes));
	CHECK(fsimg_verify_payload(f.reader, bytes, sizeof(bytes), &report,
	    NULL) == FSIMG_OK);
	CHECK(bcmp(bytes, DECODED_TARGET, 10) == 0);
	CHECK(report.payload_bytes_read == 17);
	CHECK(f.resolves == 0 && f.image.reads == reads);

	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(entry->kind == FSIMG_ENTRY_FILE && f.reader->link_length == 0);
	CHECK(fsimg_reader_read_at(f.reader, 0, bytes, sizeof(bytes), &count,
	    NULL) == FSIMG_OK);
	CHECK(count == 3 && bcmp(bytes, f.image.bytes, 3) == 0);
	CHECK(f.resolves == 1);
	reader_fixture_close(&f);
}

/* Stored counts image bytes only, even when one delivery spans both the
 * initialized prefix and the synthesized zero tail.
 */
static void
test_content_reports_stored_bytes_separately(void)
{
	reader_fixture_t f;
	const fsimg_entry_t *entry;
	unsigned char bytes[16];
	size_t count, stored;

	reader_fixture_open(&f);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_content(f.reader, 0, bytes, 10, &count, &stored,
	    NULL) == FSIMG_OK);
	CHECK(count == 10 && stored == 0);
	CHECK(bcmp(bytes, DECODED_TARGET, 10) == 0);

	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	f.reader->entry.size = 7;
	CHECK(f.reader->initialized == 3);
	CHECK(fsimg_reader_content(f.reader, 1, bytes, 2, &count, &stored,
	    NULL) == FSIMG_OK);
	CHECK(count == 2 && stored == count);
	CHECK(bcmp(bytes, f.image.bytes + 1, 2) == 0);
	memset(bytes, 0xa5, sizeof(bytes));
	CHECK(fsimg_reader_content(f.reader, 3, bytes, 4, &count, &stored,
	    NULL) == FSIMG_OK);
	CHECK(count == 4 && stored == 0);
	for (size_t i = 0; i < count; i++)
		CHECK(bytes[i] == 0);
	CHECK(fsimg_reader_content(f.reader, 1, bytes, 6, &count, &stored,
	    NULL) == FSIMG_OK);
	CHECK(count == 6 && stored == 2);
	CHECK(bcmp(bytes, f.image.bytes + 1, 2) == 0);
	for (size_t i = 2; i < count; i++)
		CHECK(bytes[i] == 0);
	reader_fixture_close(&f);
}

static void
test_decoded_link_declared_inconsistently_during_replay_fails_at_advance(void)
{
	static const struct {
		const char *name;
		link_corruption_t corruption;
	} cases[] = {
		{ "size changed", LINK_SIZE_CHANGED },
		{ "initialized length changed", LINK_INITIALIZED_CHANGED },
		{ "kind changed", LINK_KIND_CHANGED }
	};
	reader_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_error_t error;
	fsimg_status_t status;
	unsigned reads;

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		reader_fixture_open(&f);
		f.corruption = cases[i].corruption;
		reads = f.image.reads;
		status = fsimg_reader_next(f.reader, &entry, &error);
		if (status != FSIMG_ESTATE)
			fprintf(stderr, "%s: expected advance ESTATE, got %d\n",
			    cases[i].name, status);
		CHECK(status == FSIMG_ESTATE);
		CHECK(error.operation == FSIMG_OP_READER);
		CHECK(f.reader->state == FSIMG_READER_FAILED);
		CHECK(f.reader->link_target == NULL && f.reader->link_length == 0);
		CHECK(f.resolves == 0 && f.image.reads == reads);
		CHECK(fsimg_reader_next(f.reader, &entry, &error) == FSIMG_ESTATE);
		CHECK(strcmp(error.message, "reader has failed") == 0);
		reader_fixture_close(&f);
	}
}

static void
test_decoded_link_payload_verification_charges_work(void)
{
	reader_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_verify_report_t report = { 0 };
	fsimg_error_t error;
	unsigned char bytes[64];

	reader_fixture_open(&f);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	f.ctx->options.max_work = f.reader->session.progress.work;
	CHECK(fsimg_verify_payload(f.reader, bytes, sizeof(bytes), &report,
	    &error) == FSIMG_ELIMIT);
	CHECK(error.resource == FSIMG_RESOURCE_WORK);
	CHECK(report.payload_bytes_read == 0);
	reader_fixture_close(&f);
}

static void
test_decoded_link_declaration_bounds_and_single_allocation(void)
{
	reader_fixture_t f;
	unsigned char bytes[1025], *allocation;
	uint64_t attempts, memory;

	reader_fixture_open(&f);
	memset(bytes, 'x', sizeof(bytes));
	f.reader->entry.kind = FSIMG_ENTRY_SYMLINK;
	CHECK(fsimg_reader_set_link_target(f.reader, bytes, 0, NULL) == FSIMG_ESTATE);
	CHECK(fsimg_reader_set_link_target(f.reader, bytes, 1025, NULL) ==
	    FSIMG_ESTATE);
	CHECK(f.reader->link_target == NULL);
	f.reader->entry.kind = FSIMG_ENTRY_FILE;
	CHECK(fsimg_reader_set_link_target(f.reader, bytes, 1, NULL) == FSIMG_ESTATE);
	f.reader->entry.kind = FSIMG_ENTRY_SYMLINK;
	attempts = f.ctx->allocation_attempts;
	memory = f.ctx->stats.memory_bytes;
	CHECK(fsimg_reader_set_link_target(f.reader, bytes, 1024, NULL) == FSIMG_OK);
	allocation = f.reader->link_target;
	CHECK(f.ctx->allocation_attempts == attempts + 1);
	CHECK(f.ctx->stats.memory_bytes >= memory + 1024);
	memory = f.ctx->stats.memory_bytes;
	CHECK(f.reader->entry.size == 1024 && f.reader->initialized == 1024);
	bytes[0] = 'y';
	CHECK(allocation[0] == 'x');
	CHECK(fsimg_reader_set_link_target(f.reader, bytes, 1, NULL) == FSIMG_OK);
	CHECK(f.reader->link_target == allocation && allocation[0] == 'y');
	CHECK(f.ctx->allocation_attempts == attempts + 1);
	CHECK(f.ctx->stats.memory_bytes == memory);
	reader_fixture_close(&f);
}

static void
test_decoded_link_buffer_obeys_memory_budget(void)
{
	reader_fixture_t f;
	fsimg_error_t error;
	unsigned char target[1024];
	uint64_t budget;

	reader_fixture_open(&f);
	memset(target, 'x', sizeof(target));
	f.reader->entry.kind = FSIMG_ENTRY_SYMLINK;
	budget = f.ctx->options.memory_bytes;
	f.ctx->options.memory_bytes = f.ctx->stats.memory_bytes + 1023;
	CHECK(fsimg_reader_set_link_target(f.reader, target, sizeof(target),
	    &error) == FSIMG_ELIMIT);
	CHECK(error.resource == FSIMG_RESOURCE_MEMORY);
	CHECK(f.reader->link_target == NULL && f.reader->link_length == 0);
	f.ctx->options.memory_bytes = budget;
	CHECK(fsimg_reader_set_link_target(f.reader, target, sizeof(target),
	    NULL) == FSIMG_OK);
	reader_fixture_close(&f);
}

static void
test_decoded_link_mutated_after_replay_fails_at_delivery(void)
{
	static const struct {
		const char *name;
		link_corruption_t corruption;
	} cases[] = {
		{ "size changed", LINK_SIZE_CHANGED },
		{ "kind changed", LINK_KIND_CHANGED }
	};
	reader_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_error_t error;
	unsigned char bytes[16];
	size_t count;
	fsimg_status_t status;

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		reader_fixture_open(&f);
		CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
		/* Change the declared snapshot after replay, so this checks the
		 * delivery guard independently of any walker replay guard.
		 */
		switch (cases[i].corruption) {
		case LINK_SIZE_CHANGED:
			f.reader->entry.size++;
			break;
		case LINK_INITIALIZED_CHANGED:
			f.reader->initialized--;
			break;
		case LINK_KIND_CHANGED:
			f.reader->entry.kind = FSIMG_ENTRY_FILE;
			break;
		case LINK_UNCHANGED:
			CHECK(!"a corruption case is required");
		}
		status = fsimg_reader_read_at(f.reader, 0, bytes, sizeof(bytes),
		    &count, &error);
		if (status != FSIMG_ESTATE)
			fprintf(stderr, "%s: expected terminal ESTATE, got %d\n",
			    cases[i].name, status);
		CHECK(status == FSIMG_ESTATE);
		CHECK(f.reader->state == FSIMG_READER_FAILED);
		CHECK(f.reader->link_target == NULL && f.reader->link_length == 0);
		CHECK(fsimg_reader_next(f.reader, &entry, &error) == FSIMG_ESTATE);
		CHECK(strcmp(error.message, "reader has failed") == 0);
		CHECK(fsimg_reader_read_at(f.reader, 0, bytes, 1, &count,
		    &error) == FSIMG_ESTATE);
		CHECK(strcmp(error.message, "reader has failed") == 0);
		reader_fixture_close(&f);
	}
}

/* Model the FILE selection plus read_at path used by the cat job. */
static void
test_decoded_link_cat_selection_delivers_target(void)
{
	reader_fixture_t f;
	fsimg_selection_t *selection;
	const fsimg_entry_t *entry;
	const char *const members[] = { "/a" };
	unsigned char bytes[64];
	size_t length;

	reader_fixture_open(&f);
	CHECK(fsimg_selection_new(f.reader, members, 1, FSIMG_SELECTION_FILE,
	    &selection, NULL) == FSIMG_OK);
	CHECK(fsimg_selection_next(selection, &entry, NULL) == FSIMG_OK);
	CHECK(entry->kind == FSIMG_ENTRY_SYMLINK && entry->size == 10);
	CHECK(fsimg_reader_read_at(f.reader, 0, bytes, sizeof(bytes), &length,
	    NULL) == FSIMG_OK);
	CHECK(length == 10 && bcmp(bytes, DECODED_TARGET, 10) == 0);
	CHECK(f.resolves == 0);
	fsimg_selection_free(selection);
	reader_fixture_close(&f);
}

static void
test_second_walk_checks_omitted_subtrees_without_accounting(void)
{
	reader_fixture_t f;
	fsimg_verify_report_t report;

	reader_fixture_open(&f);
	f.trees = true;
	CHECK(fsimg_verify(f.reader, 0, &report, NULL) == FSIMG_OK);
	CHECK(report.complete && report.files == 1 && report.directories == 1);
	CHECK(report.logical_bytes == 3 && report.omitted_entries == 1);
	CHECK(f.ctx->stats.omitted_entries == 1);
	CHECK(f.roots[0] == 1 && f.roots[1] == 1 && f.second_descents == 1);
	CHECK(f.second_work > f.first_work);
	CHECK(f.reader->session.progress.entries > f.first_entries);
	reader_fixture_close(&f);
}

static void
test_second_walk_payload_reads_count_stored_bytes(void)
{
	reader_fixture_t f;
	fsimg_verify_report_t report;
	unsigned reads;

	reader_fixture_open(&f);
	f.trees = true;
	reads = f.image.reads;
	CHECK(fsimg_verify(f.reader, FSIMG_VERIFY_PAYLOAD, &report, NULL) ==
	    FSIMG_OK);
	/* Each tree reads two stored files, including omitted entries. */
	CHECK(report.complete && report.files == 1 && report.directories == 1);
	CHECK(report.logical_bytes == 3 && report.omitted_entries == 1);
	CHECK(report.payload_bytes_read == 12);
	CHECK(f.resolves == 4 && f.image.reads == reads + 4);
	CHECK(f.roots[0] == 1 && f.roots[1] == 1 && f.second_descents == 1);
	reader_fixture_close(&f);
}

static void
test_second_walk_rejects_duplicate_namespace(void)
{
	reader_fixture_t f;
	fsimg_verify_report_t report;
	fsimg_error_t error;

	reader_fixture_open(&f);
	f.trees = f.duplicate_second = true;
	CHECK(fsimg_verify(f.reader, 0, &report, &error) == FSIMG_ECORRUPT);
	CHECK(!report.complete && f.roots[0] == 1 && f.roots[1] == 1);
	CHECK(strstr(error.message, "duplicate test name") != NULL);
	reader_fixture_close(&f);
}

static void
test_second_walk_obeys_depth_and_work_limits(void)
{
	reader_fixture_t f;
	fsimg_verify_report_t report;
	fsimg_error_t error;
	uint64_t first_work;

	reader_fixture_open(&f);
	f.trees = f.deep_second = true;
	f.ctx->options.max_depth = 1;
	CHECK(fsimg_verify(f.reader, 0, &report, &error) == FSIMG_ELIMIT);
	CHECK(error.resource == FSIMG_RESOURCE_DEPTH && f.roots[1] == 1);
	reader_fixture_close(&f);

	reader_fixture_open(&f);
	f.trees = true;
	CHECK(fsimg_verify(f.reader, 0, &report, NULL) == FSIMG_OK);
	first_work = f.first_work;
	reader_fixture_close(&f);
	reader_fixture_open(&f);
	f.trees = true;
	f.ctx->options.max_work = first_work;
	CHECK(fsimg_verify(f.reader, 0, &report, &error) == FSIMG_ELIMIT);
	CHECK(error.resource == FSIMG_RESOURCE_WORK && f.roots[0] == 1);
	CHECK(f.first_work == first_work);
	reader_fixture_close(&f);
}

static void
test_restart_requires_full_verification_and_finished_walk(void)
{
	reader_fixture_t f;
	const fsimg_entry_t *entry;

	reader_fixture_open(&f);
	CHECK(fsimg_walk_restart(f.reader, NULL) == FSIMG_ESTATE);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(fsimg_walk_restart(f.reader, NULL) == FSIMG_ESTATE);
	f.reader->omission.descend = true;
	CHECK(fsimg_walk_restart(f.reader, NULL) == FSIMG_ESTATE);
	f.reader->omission.descend = false;
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_DONE);
	CHECK(fsimg_walk_restart(f.reader, NULL) == FSIMG_ESTATE);
	reader_fixture_close(&f);
}

static void
test_reader_view_rejected_before_driver_open_or_image_reads(void)
{
	reader_fixture_t f;
	fsimg_read_options_t options;
	fsimg_reader_t *reader;
	fsimg_error_t error;
	unsigned reads;

	reader_fixture_open(&f);
	for (unsigned forced = 0; forced < 2; forced++) {
		fsimg_read_options_init(&options);
		options.format = forced ? "fat12" : NULL;
		options.iso_view = FSIMG_ISO_VIEW_JOLIET;
		CHECK(fsimg_reader_open(f.ctx, f.io, &options, &reader, &error) ==
		    FSIMG_EINVAL);
		CHECK(strcmp(error.path, "view") == 0);
		CHECK(strstr(error.message, "read setting does not apply") != NULL);
	}
	fsimg_read_options_init(&options);
	options.format = "fat12";
	CHECK(fsimg_reader_open(f.ctx, f.io, &options, &reader, NULL) == FSIMG_OK);
	options.iso_view = FSIMG_ISO_VIEW_PRIMARY;
	CHECK(reader->options.iso_view == FSIMG_ISO_VIEW_AUTO);
	CHECK(reader->options.format == NULL);
	fsimg_reader_free(reader);
	f.image.length = 0;
	options.format = NULL;
	reads = f.image.reads;
	options.iso_view = (fsimg_iso_view_t)9;
	CHECK(fsimg_reader_open(f.ctx, f.io, &options, &reader, &error) ==
	    FSIMG_EINVAL);
	CHECK(strcmp(error.path, "view") == 0 && f.image.reads == reads);
	reader_fixture_close(&f);
}

/*
 * volume= and snapshot= reach the common mask check on the FAT fixture,
 * forced or detected, and are refused naming their keys; a malformed
 * snapshot name is refused before detection reads the image.
 */
static void
test_reader_refuses_volume_and_snapshot(void)
{
	reader_fixture_t f;
	fsimg_read_options_t options;
	fsimg_reader_t *reader;
	fsimg_error_t error;
	unsigned reads;

	reader_fixture_open(&f);
	for (unsigned forced = 0; forced < 2; forced++) {
		fsimg_read_options_init(&options);
		options.format = forced ? "fat12" : NULL;
		options.volume_index_set = true;
		CHECK(fsimg_reader_open(f.ctx, f.io, &options, &reader, &error) ==
		    FSIMG_EINVAL);
		CHECK(strcmp(error.path, "volume") == 0);
		CHECK(strstr(error.message, "read setting does not apply") != NULL);
		fsimg_read_options_init(&options);
		options.format = forced ? "fat12" : NULL;
		options.snapshot = "before-upgrade";
		CHECK(fsimg_reader_open(f.ctx, f.io, &options, &reader, &error) ==
		    FSIMG_EINVAL);
		CHECK(strcmp(error.path, "snapshot") == 0);
		CHECK(strstr(error.message, "read setting does not apply") != NULL);
	}
	fsimg_read_options_init(&options);
	reads = f.image.reads;
	options.snapshot = "\xff";
	CHECK(fsimg_reader_open(f.ctx, f.io, &options, &reader, &error) ==
	    FSIMG_EINVAL);
	CHECK(strcmp(error.path, "snapshot") == 0 && f.image.reads == reads);
	CHECK(strcmp(error.message,
	    "setting must be UTF-8 of 1 to 255 bytes") == 0);
	reader_fixture_close(&f);
}

/* The BPB still probes as FAT12; corrupt only a FAT reserved entry,
 * which the driver's open checks. AUTO therefore reaches the corrupt
 * table, while JOLIET, volume= and snapshot= must be refused before that
 * read, forced or detected.
 */
static void
test_view_applicability_precedes_driver_open(void)
{
	reader_fixture_t f;
	fsimg_read_options_t options;
	fsimg_reader_t *reader;
	fsimg_error_t error;
	size_t table;

	reader_fixture_open(&f);
	/* FAT BPB: bytes per sector at 11, reserved sector count at 14. */
	table = (f.image.bytes[11] + 256u * f.image.bytes[12]) *
	    (f.image.bytes[14] + 256u * f.image.bytes[15]);
	CHECK(table < f.image.length && f.image.bytes[table] != 0);
	f.image.bytes[table] = 0;
	for (unsigned forced = 0; forced < 2; forced++) {
		fsimg_read_options_init(&options);
		options.format = forced ? "fat12" : NULL;
		CHECK(fsimg_reader_open(f.ctx, f.io, &options, &reader, &error) ==
		    FSIMG_ECORRUPT);
		options.iso_view = FSIMG_ISO_VIEW_JOLIET;
		CHECK(fsimg_reader_open(f.ctx, f.io, &options, &reader, &error) ==
		    FSIMG_EINVAL);
		CHECK(strcmp(error.path, "view") == 0);
		CHECK(strstr(error.message, "read setting does not apply") != NULL);
		/* volume= and snapshot= take the same path. */
		options.iso_view = FSIMG_ISO_VIEW_AUTO;
		options.volume_index_set = true;
		CHECK(fsimg_reader_open(f.ctx, f.io, &options, &reader, &error) ==
		    FSIMG_EINVAL);
		CHECK(strcmp(error.path, "volume") == 0);
		options.volume_index_set = false;
		options.snapshot = "s";
		CHECK(fsimg_reader_open(f.ctx, f.io, &options, &reader, &error) ==
		    FSIMG_EINVAL);
		CHECK(strcmp(error.path, "snapshot") == 0);
	}
	reader_fixture_close(&f);
}

/* An unregistered writer reads links in both callbacks. Its image has no
 * filesystem encoding: only the common source lifecycle is under test.
 */
typedef struct link_run {
	char		target[7];
	bool		fail_validation;
	bool		short_read;
	unsigned	planned;
	unsigned	emitted;
	unsigned	validations;
	unsigned	reads;
	unsigned	fail_validation_at;
	unsigned char	emitted_target[1024];
	size_t		emitted_length;
} link_run_t;

typedef struct link_plan {
	fsimg_plan_t	common;
	uint64_t	ids[2];
	unsigned char	targets[2][1024];
	size_t		lengths[2];
	unsigned	count;
} link_plan_t;

static fsimg_status_t
link_validate(void *argument, uint64_t id, fsimg_error_t *error)
{
	link_run_t *run = argument;

	CHECK(id == 7);
	run->validations++;
	if (run->fail_validation || run->validations == run->fail_validation_at)
		return (fsimg_error_set(error, FSIMG_ESOURCE_CHANGED, 0,
		    FSIMG_OP_SOURCE, "test link changed"));
	return (FSIMG_OK);
}

static fsimg_status_t
link_read(void *argument, uint64_t id, uint64_t offset, void *buffer,
    size_t length, size_t *count, fsimg_error_t *error FSIMG_UNUSED)
{
	link_run_t *run = argument;

	CHECK(id == 7 && offset <= 6 && length <= 6 - offset);
	run->reads++;
	*count = run->short_read ? 0 : length;
	bcopy(run->target + offset, buffer, *count);
	return (FSIMG_OK);
}

static const char *validated_boot_bios;
static const fsimg_placement_t *validated_placements;
static uint32_t validated_placement_count;
static unsigned writer_validations;

static fsimg_status_t
link_writer_validate(fsimg_write_options_t *options,
    unsigned variant FSIMG_UNUSED, fsimg_error_t *error FSIMG_UNUSED)
{
	writer_validations++;
	validated_boot_bios = options->boot_bios;
	validated_placements = options->placements;
	validated_placement_count = options->placement_count;
	options->sector_bytes = 512;
	return (FSIMG_OK);
}

static fsimg_status_t
link_writer_plan(fsimg_writer_t *writer, fsimg_error_t *error)
{
	link_run_t *run = writer->provider_argument;
	link_plan_t *plan;
	const fsimg_catalog_entry_t *entry;
	unsigned char target[1024];
	size_t length;
	uint64_t work;
	fsimg_status_t status;

	plan = fsimg_alloc(writer->ctx, sizeof(*plan), error);
	CHECK(plan != NULL);
	writer->plan = &plan->common;
	plan->common.writer = writer;
	plan->common.info.volume_bytes = 512;
	plan->common.info.sector_bytes = 512;
	for (uint64_t id = 1; id <= writer->count; id++) {
		CHECK(fsimg_catalog_get(writer, id, &entry, NULL) == FSIMG_OK);
		if (entry->entry.kind == FSIMG_ENTRY_DIRECTORY)
			continue;
		if (entry->entry.kind != FSIMG_ENTRY_SYMLINK) {
			CHECK(fsimg_writer_link_target(writer, id, target, &length,
			    NULL) == FSIMG_ESTATE);
			CHECK(!writer->source.active && length == 0);
			continue;
		}
		CHECK(plan->count < 2);
		work = writer->session.progress.work;
		status = fsimg_writer_link_target(writer, id,
		    plan->targets[plan->count], &plan->lengths[plan->count], error);
		CHECK(!writer->source.active);
		if (status != FSIMG_OK)
			return (status);
		CHECK(writer->session.progress.work > work);
		CHECK(plan->lengths[plan->count] == 6);
		CHECK(bcmp(plan->targets[plan->count], "target", 6) == 0);
		plan->ids[plan->count] = id;
		plan->count++;
		run->planned++;
	}
	return (FSIMG_OK);
}

static fsimg_status_t
link_writer_emit(fsimg_writer_t *writer, fsimg_emit_t *emit FSIMG_UNUSED,
    fsimg_error_t *error)
{
	link_run_t *run = writer->provider_argument;
	link_plan_t *plan = (link_plan_t *)writer->plan;
	uint64_t work;
	fsimg_status_t status;

	for (unsigned i = 0; i < plan->count; i++) {
		work = writer->session.progress.work;
		status = fsimg_writer_link_target(writer, plan->ids[i],
		    run->emitted_target, &run->emitted_length, error);
		CHECK(!writer->source.active);
		if (status != FSIMG_OK)
			return (status);
		CHECK(writer->session.progress.work > work);
		CHECK(run->emitted_length == 6);
		CHECK(bcmp(run->emitted_target, run->target, 6) == 0);
		run->emitted++;
	}
	return (FSIMG_OK);
}

static void
link_writer_free(fsimg_plan_t *plan)
{
	fsimg_dealloc(plan);
}

static const fsimg_writer_ops_t link_writer_ops = {
	.validate = link_writer_validate, .plan = link_writer_plan,
	.emit = link_writer_emit, .free = link_writer_free
};
/* A writable variant states its write geometry, as the registry's do. */
static const fsimg_format_variant_t link_variant = {
	.info = { .name = "test-links", .entry_kinds = FSIMG_ENTRY_FILE |
	    FSIMG_ENTRY_SYMLINK | FSIMG_ENTRY_DIRECTORY,
	    .write_allocation_unit_size_mask = 1u << 9,
	    .max_link_target_bytes = 1024, .max_file_bytes = UINT64_MAX,
	    .max_volume_bytes = UINT64_MAX, .write_settings =
	    FSIMG_SETTING_ELTORITO | FSIMG_SETTING_PLACEMENT }
};
static const fsimg_format_t link_format = {
	.variants = &link_variant, .variant_count = 1, .writer = &link_writer_ops
};

static fsimg_writer_t *
new_link_writer(fsimg_ctx_t *ctx, link_run_t *run)
{
	fsimg_writer_t *writer;
	fsimg_source_ops_t ops;
	fsimg_entry_t entry = { .path = "/provider", .kind = FSIMG_ENTRY_SYMLINK,
	    .size = 6 };
	fsimg_source_t source = { .kind = FSIMG_SOURCE_PROVIDER, .id = 7 };
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };

	bzero(run, sizeof(*run));
	strcpy(run->target, "target");
	CHECK(fsimg_writer_new_variant(ctx, &link_format, &link_variant, NULL,
	    &writer, NULL) == FSIMG_OK);
	fsimg_source_ops_init(&ops);
	ops.validate = link_validate;
	ops.read_at = link_read;
	CHECK(fsimg_writer_set_sources(writer, &ops, run, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_add(writer, &entry, &source, NULL) == FSIMG_OK);
	entry = (fsimg_entry_t){ .path = "/file", .kind = FSIMG_ENTRY_FILE };
	CHECK(fsimg_writer_add(writer, &entry, &zero, NULL) == FSIMG_OK);
	return (writer);
}

static void
test_provider_link_reads_at_plan_and_emit_and_observes_changed_bytes(void)
{
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_io_t *io;
	memory_image_t image;
	link_run_t run;
	const fsimg_plan_t *plan;

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	for (unsigned changed = 0; changed < 2; changed++) {
		writer = new_link_writer(ctx, &run);
		CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
		CHECK(run.planned == 1 && run.emitted == 0 && !writer->source.active);
		if (changed)
			strcpy(run.target, "newest");
		open_memory(ctx, &image, &io);
		CHECK(fsimg_writer_emit(writer, io, NULL) == FSIMG_OK);
		CHECK(run.emitted == 1 && run.emitted_length == 6);
		CHECK(bcmp(run.emitted_target, changed ? "newest" : "target", 6) == 0);
		CHECK(!writer->source.active);
		fsimg_writer_free(writer);
		fsimg_io_free(io);
		free(image.bytes);
	}
	fsimg_ctx_free(ctx);
}

static void
test_link_read_failures_close_source(void)
{
	enum { FAIL_OPEN, SHORT_READ, FAIL_FINISH };
	static const char *const names[] = {
		"open validation", "short read", "finish validation"
	};
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_io_t *io;
	memory_image_t image;
	link_run_t run;
	const fsimg_plan_t *plan;
	fsimg_error_t error;
	fsimg_status_t status;

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	for (unsigned fault = 0; fault < 3; fault++) {
		writer = new_link_writer(ctx, &run);
		CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
		run.fail_validation = fault == FAIL_OPEN;
		run.short_read = fault == SHORT_READ;
		/* A provider is checked at open and finish. Fail only the
		 * latter to exercise cleanup after the target was read.
		 */
		if (fault == FAIL_FINISH)
			run.fail_validation_at = run.validations + 2;
		open_memory(ctx, &image, &io);
		status = fsimg_writer_emit(writer, io, &error);
		if (status != (fault == SHORT_READ ? FSIMG_EIO : FSIMG_ESOURCE_CHANGED))
			fprintf(stderr, "%s: unexpected status %d\n", names[fault], status);
		CHECK(status == (fault == SHORT_READ ? FSIMG_EIO : FSIMG_ESOURCE_CHANGED));
		if (fault != SHORT_READ)
			CHECK(strcmp(error.path, "/provider") == 0);
		CHECK(!writer->source.active && run.emitted == 0);
		fsimg_writer_free(writer);
		fsimg_io_free(io);
		free(image.bytes);
	}
	fsimg_ctx_free(ctx);
}

static void
count_link_losses(void *argument, const char *path FSIMG_UNUSED,
    uint32_t fields FSIMG_UNUSED)
{
	unsigned *count = argument;

	(*count)++;
}

static void
test_link_read_failures_during_planning_publish_nothing(void)
{
	enum { FAIL_OPEN, SHORT_READ, FAIL_FINISH };
	static const char *const names[] = {
		"planning open validation", "planning short read",
		"planning finish validation"
	};
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_options_t options;
	link_run_t run;
	const fsimg_plan_t *plan;
	fsimg_error_t error;
	fsimg_status_t status, expected;
	unsigned losses = 0;
	fsimg_plan_t unpublished = { 0 };

	fsimg_options_init(&options);
	options.loss = count_link_losses;
	options.loss_argument = &losses;
	CHECK(fsimg_ctx_new(&options, &ctx, NULL) == FSIMG_OK);
	for (unsigned fault = 0; fault < 3; fault++) {
		writer = new_link_writer(ctx, &run);
		run.fail_validation = fault == FAIL_OPEN;
		run.short_read = fault == SHORT_READ;
		if (fault == FAIL_FINISH)
			run.fail_validation_at = 2;
		/* Seed with a valid non-NULL pointer: failure must clear the
		 * output rather than expose the driver's incomplete summary.
		 */
		plan = &unpublished;
		expected = fault == SHORT_READ ? FSIMG_EIO : FSIMG_ESOURCE_CHANGED;
		status = fsimg_writer_plan(writer, &plan, &error);
		if (status != expected)
			fprintf(stderr, "%s: expected %d, got %d\n",
			    names[fault], expected, status);
		CHECK(status == expected);
		/* A short read validates the source once to tell a changed
		 * source from an I/O failure; every failure names the source. */
		CHECK(strcmp(error.path, "/provider") == 0);
		CHECK(run.validations == (fault == FAIL_FINISH ? 2u : 1u));
		CHECK(run.reads == 1);
		CHECK(!writer->source.active);
		CHECK(writer->source.io == NULL && writer->source.fd == -1);
		CHECK(writer->state == FSIMG_WRITER_FAILED);
		CHECK(plan == NULL && writer->plan == NULL);
		CHECK(run.planned == 0 && run.emitted == 0);
		CHECK(losses == 0 && ctx->stats.metadata_losses == 0);
		CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_ESTATE);
		CHECK(plan == NULL && losses == 0);
		fsimg_writer_free(writer);
	}
	fsimg_ctx_free(ctx);
}

static void
test_host_link_reads_and_retargeted_link_names_image_path(void)
{
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_io_t *io;
	memory_image_t image;
	link_run_t run;
	const fsimg_plan_t *plan;
	fsimg_error_t error;
	char directory[] = "common-source-XXXXXX";
	int root;

	CHECK(mkdtemp(directory) != NULL);
	root = open(directory, O_RDONLY | O_DIRECTORY);
	CHECK(root != -1);
	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	for (unsigned changed = 0; changed < 2; changed++) {
		CHECK(symlinkat("target", root, "host") == 0);
		writer = new_link_writer(ctx, &run);
		CHECK(fsimg_writer_add_tree(writer, root, "/", NULL) == FSIMG_OK);
		CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
		CHECK(run.planned == 2);
		if (changed) {
			CHECK(unlinkat(root, "host", 0) == 0);
			CHECK(symlinkat("newest", root, "host") == 0);
		}
		open_memory(ctx, &image, &io);
		if (changed) {
			CHECK(fsimg_writer_emit(writer, io, &error) == FSIMG_ESOURCE_CHANGED);
			CHECK(strcmp(error.path, "/host") == 0);
		} else {
			CHECK(fsimg_writer_emit(writer, io, NULL) == FSIMG_OK);
			CHECK(run.emitted == 2 && run.emitted_length == 6);
			CHECK(bcmp(run.emitted_target, "target", 6) == 0);
		}
		CHECK(!writer->source.active);
		fsimg_writer_free(writer);
		fsimg_io_free(io);
		free(image.bytes);
		CHECK(unlinkat(root, "host", 0) == 0);
	}
	fsimg_ctx_free(ctx);
	CHECK(close(root) == 0 && rmdir(directory) == 0);
}

static void
test_writer_placement_refusals_precede_driver_validation(void)
{
	const fsimg_placement_t valid[] = {
		{ .path = "/one", .offset = 0 },
		{ .path = "/two", .offset = UINT64_MAX }
	};
	const fsimg_placement_t absent[] = { { .path = NULL, .offset = 0 } };
	const fsimg_placement_t empty[] = { { .path = "", .offset = 0 } };
	const fsimg_placement_t relative[] = { { .path = "one", .offset = 0 } };
	const fsimg_placement_t parent[] = { { .path = "/a/../one", .offset = 0 } };
	const fsimg_placement_t dot[] = { { .path = "/a/./one", .offset = 0 } };
	const fsimg_placement_t utf8[] = { { .path = "/\xff", .offset = 0 } };
	const fsimg_placement_t limited[] = { { .path = "/123456789abcdef", .offset = 0 } };
	const fsimg_placement_t boundary[] = { { .path = "/123456789abcde", .offset = 0 } };
	const fsimg_placement_t deep[] = { { .path = "/a/b/c", .offset = 0 } };
	const fsimg_placement_t same_path[] = {
		{ .path = "/one", .offset = 0 }, { .path = "/one", .offset = 1 }
	};
	const fsimg_placement_t same_offset[] = {
		{ .path = "/one", .offset = 0 }, { .path = "/two", .offset = 0 }
	};
	const struct {
		const char *name;
		const fsimg_placement_t *items;
		uint32_t count;
	} cases[] = {
		{ "count above capacity", valid, FSIMG_PLACEMENT_MAX + 1 },
		{ "absent array", NULL, 1 },
		{ "absent path", absent, 1 },
		{ "empty path", empty, 1 },
		{ "relative path", relative, 1 },
		{ "parent component", parent, 1 },
		{ "dot component", dot, 1 },
		{ "invalid UTF-8", utf8, 1 },
		{ "path at context limit", limited, 1 },
		{ "duplicate path", same_path, 2 },
		{ "duplicate offset", same_offset, 2 }
	};
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_error_t error;
	fsimg_status_t status;

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	ctx->options.max_path_bytes = 16;
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		fsimg_write_options_init(&options);
		options.placements = cases[i].items;
		options.placement_count = cases[i].count;
		writer_validations = 0;
		status = fsimg_writer_new_variant(ctx, &link_format, &link_variant,
		    &options, &writer, &error);
		if (status != FSIMG_EINVAL)
			fprintf(stderr, "%s: expected EINVAL, got %d\n", cases[i].name, status);
		CHECK(status == FSIMG_EINVAL);
		CHECK(writer == NULL && writer_validations == 0);
		CHECK(strcmp(error.path, "place") == 0);
		if (cases[i].items == limited) {
			CHECK(strlen(boundary[0].path) == ctx->options.max_path_bytes - 1);
			options.placements = boundary;
			CHECK(fsimg_writer_new_variant(ctx, &link_format, &link_variant,
			    &options, &writer, NULL) == FSIMG_OK);
			CHECK(writer_validations == 1);
			fsimg_writer_free(writer);
			writer_validations = 0;
		}
		options.placements = valid;
		options.placement_count = 2;
		CHECK(fsimg_writer_new_variant(ctx, &link_format, &link_variant,
		    &options, &writer, NULL) == FSIMG_OK);
		CHECK(writer_validations == 1);
		fsimg_writer_free(writer);
	}
	ctx->options.max_depth = 2;
	options.placements = deep;
	options.placement_count = 1;
	writer_validations = 0;
	CHECK(fsimg_writer_new_variant(ctx, &link_format, &link_variant,
	    &options, &writer, &error) == FSIMG_ELIMIT);
	CHECK(writer == NULL && writer_validations == 0);
	CHECK(strcmp(error.path, "place") == 0);
	fsimg_ctx_free(ctx);
}

static void
test_writer_owns_placement_array_and_paths_before_validation(void)
{
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_placement_t *items;
	char *first, *second;

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	items = malloc(2 * sizeof(*items));
	first = strdup("/one");
	second = strdup("/two");
	CHECK(items != NULL && first != NULL && second != NULL);
	items[0] = (fsimg_placement_t){ .path = first, .offset = 0 };
	items[1] = (fsimg_placement_t){ .path = second, .offset = UINT64_MAX };
	fsimg_write_options_init(&options);
	options.placements = items;
	options.placement_count = 2;
	writer_validations = 0;
	CHECK(fsimg_writer_new_variant(ctx, &link_format, &link_variant,
	    &options, &writer, NULL) == FSIMG_OK);
	CHECK(writer_validations == 1 && validated_placement_count == 2);
	CHECK(validated_placements == writer->options.placements);
	CHECK(validated_placements != items);
	CHECK(validated_placements[0].path != first);
	CHECK(validated_placements[1].path != second);
	first[1] = second[1] = 'X';
	items[0].offset = 42;
	items[1].path = NULL;
	free(first);
	free(second);
	free(items);
	CHECK(writer->options.placement_count == 2);
	CHECK(strcmp(writer->options.placements[0].path, "/one") == 0);
	CHECK(strcmp(writer->options.placements[1].path, "/two") == 0);
	CHECK(writer->options.placements[0].offset == 0);
	CHECK(writer->options.placements[1].offset == UINT64_MAX);
	fsimg_writer_free(writer);

	options.placements = (const fsimg_placement_t *)(uintptr_t)1;
	options.placement_count = 0;
	CHECK(fsimg_writer_new_variant(ctx, &link_format, &link_variant,
	    &options, &writer, NULL) == FSIMG_OK);
	CHECK(writer->options.placement_count == 0 && writer->options.placements == NULL);
	CHECK(validated_placement_count == 0 && validated_placements == NULL);
	fsimg_writer_free(writer);
	fsimg_ctx_free(ctx);
}

static void
test_writer_owns_validated_boot_paths(void)
{
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_error_t error;
	char bios[] = "/boot/image", efi[] = "/efi/image";
	static const char *const invalid[] = { "relative", "" };

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	fsimg_write_options_init(&options);
	options.boot_bios = bios;
	options.boot_efi = efi;
	writer_validations = 0;
	CHECK(fsimg_writer_new_variant(ctx, &link_format, &link_variant,
	    &options, &writer, NULL) == FSIMG_OK);
	CHECK(writer_validations == 1);
	CHECK(validated_boot_bios != bios);
	CHECK(validated_boot_bios == writer->options.boot_bios);
	CHECK(writer->options.boot_bios != bios && writer->options.boot_efi != efi);
	bios[1] = efi[1] = 'X';
	CHECK(strcmp(writer->options.boot_bios, "/boot/image") == 0);
	CHECK(strcmp(writer->options.boot_efi, "/efi/image") == 0);
	CHECK(writer->options.boot_bios == writer->texts);
	CHECK(writer->options.boot_efi == writer->texts + sizeof("/boot/image"));
	fsimg_writer_free(writer);
	for (unsigned field = 0; field < 2; field++) {
		for (size_t i = 0; i < 2; i++) {
			fsimg_write_options_init(&options);
			if (field == 0)
				options.boot_bios = invalid[i];
			else
				options.boot_efi = invalid[i];
			writer_validations = 0;
			CHECK(fsimg_writer_new_variant(ctx, &link_format, &link_variant,
			    &options, &writer, &error) == FSIMG_EINVAL);
			CHECK(writer_validations == 0);
			CHECK(error.operation == FSIMG_OP_WRITER);
			CHECK(strcmp(error.path, field == 0 ? "boot" : "efiboot") == 0);
		}
	}
	CHECK(fsimg_writer_new_variant(ctx, &link_format, &link_variant, NULL,
	    &writer, NULL) == FSIMG_OK);
	CHECK(writer->options.boot_bios == NULL && writer->options.boot_efi == NULL);
	fsimg_writer_free(writer);
	fsimg_ctx_free(ctx);
}

/* A variant that stores every text the writer copies. */
static const fsimg_format_variant_t text_variant = {
	.info = { .name = "test-texts", .entry_kinds = FSIMG_ENTRY_FILE |
	    FSIMG_ENTRY_DIRECTORY, .write_allocation_unit_size_mask = 1u << 9,
	    .max_file_bytes = UINT64_MAX,
	    .max_volume_bytes = UINT64_MAX, .write_settings =
	    FSIMG_SETTING_ELTORITO | FSIMG_SETTING_MOUNTPOINT |
	    FSIMG_SETTING_ISO_DESCRIPTOR }
};
static const fsimg_format_t text_format = {
	.variants = &text_variant, .variant_count = 1, .writer = &link_writer_ops
};

static fsimg_status_t
text_writer_new(fsimg_ctx_t *ctx, const fsimg_write_options_t *options,
    fsimg_writer_t **writer, fsimg_error_t *error)
{
	return (fsimg_writer_new_variant(ctx, &text_format, &text_variant,
	    options, writer, error));
}

static void
test_writer_copies_every_text_and_ignores_later_changes(void)
{
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	char volset[] = "set", mountpoint[] = "/mnt", bios[] = "/boot/image";

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	fsimg_write_options_init(&options);
	options.iso_volume_set = volset;
	options.mountpoint = mountpoint;
	options.boot_bios = bios;
	CHECK(text_writer_new(ctx, &options, &writer, NULL) == FSIMG_OK);
	volset[0] = mountpoint[1] = bios[1] = 'X';
	CHECK(writer->options.iso_volume_set != volset);
	CHECK(strcmp(writer->options.iso_volume_set, "set") == 0);
	CHECK(writer->options.mountpoint != mountpoint);
	CHECK(strcmp(writer->options.mountpoint, "/mnt") == 0);
	CHECK(strcmp(writer->options.boot_bios, "/boot/image") == 0);
	fsimg_writer_free(writer);
	fsimg_ctx_free(ctx);
}

static void
test_writer_refuses_a_text_past_its_capacity_naming_the_key(void)
{
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_error_t error;
	char volset[66], mountpoint[1026];

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	memset(volset, 'A', 64);
	volset[64] = '\0';
	fsimg_write_options_init(&options);
	options.iso_volume_set = volset;
	CHECK(text_writer_new(ctx, &options, &writer, &error) == FSIMG_OK);
	fsimg_writer_free(writer);
	volset[64] = 'A';
	volset[65] = '\0';
	CHECK(text_writer_new(ctx, &options, &writer, &error) == FSIMG_EINVAL);
	CHECK(writer == NULL && strcmp(error.path, "volset") == 0);
	options.iso_volume_set = NULL;
	memset(mountpoint, 'm', 1024);
	mountpoint[0] = '/';
	mountpoint[1024] = '\0';
	options.mountpoint = mountpoint;
	CHECK(text_writer_new(ctx, &options, &writer, &error) == FSIMG_OK);
	fsimg_writer_free(writer);
	mountpoint[1024] = 'm';
	mountpoint[1025] = '\0';
	CHECK(text_writer_new(ctx, &options, &writer, &error) == FSIMG_EINVAL);
	CHECK(writer == NULL && strcmp(error.path, "mountpoint") == 0);
	fsimg_ctx_free(ctx);
}

/* A boot path is bounded by the context's path limit, not the command's. */
static void
test_writer_accepts_a_boot_path_up_to_the_context_limit(void)
{
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	static char path[3000];

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	memset(path, 'b', sizeof(path) - 1);
	path[0] = '/';
	path[sizeof(path) - 1] = '\0';
	fsimg_write_options_init(&options);
	options.boot_bios = path;
	CHECK(text_writer_new(ctx, &options, &writer, NULL) == FSIMG_OK);
	CHECK(strcmp(writer->options.boot_bios, path) == 0);
	fsimg_writer_free(writer);
	fsimg_ctx_free(ctx);
}

static void
test_writer_text_copy_allocation_failure_is_reported(void)
{
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	uint64_t plain;
	char volset[] = "set";

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	fsimg_write_options_init(&options);
	fsimg_test_fail_alloc_after(ctx, 0);
	CHECK(text_writer_new(ctx, &options, &writer, NULL) == FSIMG_OK);
	plain = ctx->allocation_attempts;
	fsimg_writer_free(writer);
	/* The copy block is the one allocation a text adds. */
	options.iso_volume_set = volset;
	fsimg_test_fail_alloc_after(ctx, plain + 1);
	CHECK(text_writer_new(ctx, &options, &writer, NULL) == FSIMG_ENOMEM);
	CHECK(writer == NULL);
	fsimg_test_fail_alloc_after(ctx, 0);
	CHECK(text_writer_new(ctx, &options, &writer, NULL) == FSIMG_OK);
	fsimg_writer_free(writer);
	fsimg_ctx_free(ctx);
}

static void
test_child_error_paths_apply_the_name_profile(void)
{
	static const struct {
		const char *name;
		fsimg_name_profile_t profile;
		const char *path;
	} cases[] = {
		{ "visible", FSIMG_NAME_PROFILE_PORTABLE, "/visible" },
		{ "\xff\xfe", FSIMG_NAME_PROFILE_PORTABLE, "/\\xff\\xfe" },
		{ "a/b", FSIMG_NAME_PROFILE_PORTABLE, "" },
		{ ".", FSIMG_NAME_PROFILE_PORTABLE, "" },
		{ "..", FSIMG_NAME_PROFILE_PORTABLE, "" },
		{ "", FSIMG_NAME_PROFILE_PORTABLE, "" },
		{ "\xff", FSIMG_NAME_PROFILE_NONE, "" }
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		reader_fixture_t f;
		fsimg_reader_ops_t ops = reader_ops;
		fsimg_error_t error = { 0 };
		const fsimg_entry_t *entry;

		reader_fixture_open(&f);
		ops.name_profile = cases[i].profile;
		f.reader->ops = &ops;
		f.refused_child = cases[i].name;
		CHECK(fsimg_reader_next(f.reader, &entry, &error) == FSIMG_ECORRUPT);
		CHECK(strcmp(error.message, "test child refused") == 0);
		CHECK(strcmp(error.path, cases[i].path) == 0);
		if (i == 1) {
			CHECK(strchr(error.path, 0xfe) == NULL);
			CHECK(strchr(error.path, 0xff) == NULL);
		}
		reader_fixture_close(&f);
	}
}

static void
test_child_error_paths_obey_the_path_limit(void)
{
	static const struct {
		const char *name;
		const char *path;
	} cases[] = {
		{ "abc", "/dir/abc" },
		{ "abcd", "" }
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		reader_fixture_t f;
		fsimg_error_t error = { 0 };
		const fsimg_entry_t *entry;

		reader_fixture_open(&f);
		/* The limit includes /dir/, the child and the terminating NUL. */
		f.ctx->options.max_path_bytes = 9;
		f.refused_child = cases[i].name;
		f.refused_child_nested = true;
		CHECK(fsimg_reader_next(f.reader, &entry, &error) == FSIMG_OK);
		CHECK(entry->kind == FSIMG_ENTRY_DIRECTORY);
		CHECK(strcmp(entry->path, "/dir") == 0);
		CHECK(error.path[0] == '\0');
		CHECK(fsimg_reader_next(f.reader, &entry, &error) == FSIMG_ECORRUPT);
		CHECK(strcmp(error.message, "test child refused") == 0);
		CHECK(strcmp(error.path, cases[i].path) == 0);
		reader_fixture_close(&f);
	}
}

/* Independent assertions report every held-span contract violation. */
static unsigned held_failures;

static void
held_expect(const char *name, bool result)
{
	if (!result) {
		fprintf(stderr, "%s: held-span contract failed\n", name);
		held_failures++;
	}
}

static void
held_fixture(reader_fixture_t *f)
{
	const fsimg_entry_t *entry;

	reader_fixture_open(f);
	CHECK(fsimg_reader_next(f->reader, &entry, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_next(f->reader, &entry, NULL) == FSIMG_OK);
	f->span_mode = true;
	f->reader->entry.size = f->reader->initialized = 6;
	f->spans[0] = (fsimg_extent_t){ .length = 3,
	    .image_offset = UINT64_MAX };
	f->spans[1] = (fsimg_extent_t){ .logical_offset = 3, .length = 3,
	    .image_offset = UINT64_MAX };
	f->span_bytes[0] = (const unsigned char *)"abc";
	f->span_bytes[1] = (const unsigned char *)"def";
}

static void
test_held_span_delivery(void)
{
	reader_fixture_t f;
	unsigned char bytes[16];
	size_t count, stored;
	unsigned reads;
	fsimg_status_t status;
	fsimg_range_t range;
	fsimg_verify_report_t report = { 0 };

	held_fixture(&f);
	reads = f.image.reads;
	status = fsimg_reader_content(f.reader, 1, bytes, 4, &count, &stored, NULL);
	held_expect("test_held_span_clips_and_crosses_spans", status == FSIMG_OK &&
	    count == 4 && stored == 0 && bcmp(bytes, "bcde", 4) == 0 &&
	    f.image.reads == reads && f.resolves == 2);
	reader_fixture_close(&f);

	held_fixture(&f);
	f.reader->initialized = 4;
	memset(bytes, 0xa5, sizeof(bytes));
	status = fsimg_reader_content(f.reader, 2, bytes, sizeof(bytes), &count,
	    &stored, NULL);
	held_expect("test_held_span_initialized_tail", status == FSIMG_OK &&
	    count == 4 && stored == 0 && bcmp(bytes, "cd\0\0", 4) == 0 &&
	    bytes[4] == 0xa5);
	reader_fixture_close(&f);

	for (unsigned invalid = 0; invalid < 2; invalid++) {
		held_fixture(&f);
		f.spans[0].logical_offset = invalid == 0 ? 1 : 0;
		f.spans[0].length = invalid == 0 ? 3 : 0;
		status = fsimg_reader_content(f.reader, 0, bytes, 1, &count,
		    &stored, NULL);
		held_expect("test_held_span_requires_containment",
		    status == FSIMG_ESTATE && count == 0 && stored == 0);
		reader_fixture_close(&f);
	}
	for (unsigned mapped = 0; mapped < 2; mapped++) {
		held_fixture(&f);
		f.span_bytes[mapped] = NULL;
		f.spans[mapped].image_offset = 100;
		bcopy(mapped == 0 ? "abc" : "def", f.image.bytes + 100, 3);
		reads = f.image.reads;
		status = fsimg_reader_content(f.reader, 0, bytes, 6, &count,
		    &stored, NULL);
		held_expect(mapped == 0 ? "test_mapped_then_held" :
		    "test_held_then_mapped_clears_stale_pointer",
		    status == FSIMG_OK && count == 6 && stored == 3 &&
		    bcmp(bytes, "abcdef", 6) == 0 && f.image.reads == reads + 1);
		reader_fixture_close(&f);
	}
	held_fixture(&f);
	f.span_failure = FSIMG_ECORRUPT;
	memset(bytes, 0xa5, sizeof(bytes));
	status = fsimg_reader_content(f.reader, 0, bytes, 6, &count, &stored, NULL);
	held_expect("test_held_span_failure_preserves_confirmed_bytes",
	    status == FSIMG_ECORRUPT && count == 3 && stored == 0 &&
	    bcmp(bytes, "abc", 3) == 0 && bytes[3] == 0xa5);
	reader_fixture_close(&f);

	for (unsigned cancel = 0; cancel < 2; cancel++) {
		held_fixture(&f);
		if (cancel != 0)
			f.cancelled = true;
		else
			f.ctx->options.max_work = f.reader->session.progress.work;
		status = fsimg_reader_content(f.reader, 0, bytes, 6, &count,
		    &stored, NULL);
		held_expect(cancel ? "test_held_span_observes_cancellation" :
		    "test_held_span_charges_work", count == 0 && stored == 0 &&
		    status == (cancel ? FSIMG_ECANCELLED : FSIMG_ELIMIT));
		reader_fixture_close(&f);
	}
	held_fixture(&f);
	reads = f.image.reads;
	status = fsimg_reader_next_range(f.reader, 1, &range, NULL);
	held_expect("test_held_span_ranges_do_not_resolve", status == FSIMG_OK &&
	    range.offset == 1 && range.length == 5 && range.kind == FSIMG_RANGE_DATA &&
	    f.resolves == 0 && f.image.reads == reads);
	status = fsimg_verify_account(f.reader, &report, NULL);
	if (status == FSIMG_OK)
		status = fsimg_verify_payload(f.reader, bytes, sizeof(bytes), &report, NULL);
	held_expect("test_held_span_verification_counts_logical_bytes",
	    status == FSIMG_OK && report.logical_bytes == 6 &&
	    report.payload_bytes_read == 0 && f.image.reads == reads);
	reader_fixture_close(&f);
}

/*
 * A driver refusing a content read knows the inode, not the path, so the
 * reader names the current entry, as it does for a range or a charge of the
 * file that fails; cancellation is the caller's act and names none. The
 * read aborts the reader, so the name outlives the entry.
 */
static void
test_content_failure_names_the_current_entry(void)
{
	reader_fixture_t f;
	fsimg_error_t error;
	fsimg_range_t range;
	unsigned char bytes[16];
	size_t count;

	held_fixture(&f);
	f.span_failure = FSIMG_EUNSUPPORTED;
	CHECK(fsimg_reader_read_at(f.reader, 0, bytes, 6, &count, &error) ==
	    FSIMG_EUNSUPPORTED);
	CHECK(count == 3 && strcmp(error.message, "test span refused") == 0);
	CHECK(strcmp(error.path, "/b") == 0 && !error.path_truncated);
	reader_fixture_close(&f);

	held_fixture(&f);
	f.ctx->options.max_work = f.reader->session.progress.work;
	CHECK(fsimg_reader_next_range(f.reader, 0, &range, &error) ==
	    FSIMG_ELIMIT);
	CHECK(strcmp(error.path, "/b") == 0);
	reader_fixture_close(&f);

	held_fixture(&f);
	f.reader->session.output_limit = 0;
	CHECK(fsimg_reader_charge_file(f.reader, &error) == FSIMG_ELIMIT);
	CHECK(error.resource == FSIMG_RESOURCE_OUTPUT);
	CHECK(strcmp(error.path, "/b") == 0);
	reader_fixture_close(&f);

	held_fixture(&f);
	f.cancelled = true;
	CHECK(fsimg_reader_read_at(f.reader, 0, bytes, 6, &count, &error) ==
	    FSIMG_ECANCELLED);
	CHECK(error.path[0] == '\0');
	reader_fixture_close(&f);
}

/* A zero extent reads as zeros from no storage, and delivery charges it. */
static void
zero_fixture(reader_fixture_t *f)
{
	held_fixture(f);
	f->span_bytes[0] = f->span_bytes[1] = NULL;
	f->spans[0].image_offset = f->spans[1].image_offset = FSIMG_EXTENT_ZERO;
}

static void
test_zero_extent_delivery(void)
{
	reader_fixture_t f;
	unsigned char bytes[16];
	size_t count, stored;
	unsigned reads;
	fsimg_status_t status;
	fsimg_verify_report_t report = { 0 };

	zero_fixture(&f);
	reads = f.image.reads;
	memset(bytes, 0xa5, sizeof(bytes));
	status = fsimg_reader_content(f.reader, 1, bytes, 5, &count, &stored, NULL);
	held_expect("test_zero_extent_fills_zeros_without_reading", status ==
	    FSIMG_OK && count == 5 && stored == 0 && f.image.reads == reads &&
	    f.resolves == 2 && bcmp(bytes, "\0\0\0\0\0", 5) == 0 &&
	    bytes[5] == 0xa5);
	reader_fixture_close(&f);

	/* The zero extent lies outside the image and the domain: only a
	 * stored extent is checked against them. */
	zero_fixture(&f);
	f.reader->content_domain.length = 0;
	status = fsimg_reader_content(f.reader, 0, bytes, 6, &count, &stored, NULL);
	held_expect("test_zero_extent_has_no_domain_to_fit", status == FSIMG_OK &&
	    count == 6 && stored == 0);
	reader_fixture_close(&f);

	zero_fixture(&f);
	f.spans[1].image_offset = 100;
	bcopy("def", f.image.bytes + 100, 3);
	reads = f.image.reads;
	status = fsimg_reader_content(f.reader, 0, bytes, 6, &count, &stored, NULL);
	held_expect("test_zero_then_mapped", status == FSIMG_OK && count == 6 &&
	    stored == 3 && bcmp(bytes, "\0\0\0def", 6) == 0 &&
	    f.image.reads == reads + 1);
	reader_fixture_close(&f);

	for (unsigned cancel = 0; cancel < 2; cancel++) {
		zero_fixture(&f);
		if (cancel != 0)
			f.cancelled = true;
		else
			f.ctx->options.max_work = f.reader->session.progress.work;
		status = fsimg_reader_content(f.reader, 0, bytes, 6, &count,
		    &stored, NULL);
		held_expect(cancel ? "test_zero_extent_observes_cancellation" :
		    "test_zero_extent_charges_work", count == 0 && stored == 0 &&
		    status == (cancel ? FSIMG_ECANCELLED : FSIMG_ELIMIT));
		reader_fixture_close(&f);
	}

	zero_fixture(&f);
	reads = f.image.reads;
	status = fsimg_verify_account(f.reader, &report, NULL);
	if (status == FSIMG_OK)
		status = fsimg_verify_payload(f.reader, bytes, sizeof(bytes), &report, NULL);
	held_expect("test_zero_extent_verification_counts_logical_bytes",
	    status == FSIMG_OK && report.logical_bytes == 6 &&
	    report.payload_bytes_read == 0 && f.image.reads == reads);
	reader_fixture_close(&f);
}

/* Huge zero spans cost one resolve each; a stored tail is still read. */
static void
test_terabyte_zero_spans_verify_within_a_small_work_budget(void)
{
	const uint64_t size = UINT64_C(1) << 40;
	reader_fixture_t f;
	unsigned char bytes[16];
	unsigned reads;
	fsimg_status_t status;
	fsimg_error_t error;
	fsimg_verify_report_t report;

	for (unsigned mapped_tail = 0; mapped_tail < 2; mapped_tail++) {
		zero_fixture(&f);
		f.reader->entry.size = f.reader->initialized = size;
		f.spans[0].length = size - 3;
		f.spans[1].logical_offset = size - 3;
		if (mapped_tail != 0) {
			f.spans[1].image_offset = 100;
			bcopy("def", f.image.bytes + 100, 3);
		}
		bzero(&report, sizeof(report));
		CHECK(fsimg_verify_account(f.reader, &report, NULL) == FSIMG_OK);
		reads = f.image.reads;
		f.ctx->options.max_work = f.reader->session.progress.work + 8;

		status = fsimg_verify_payload(f.reader, bytes, sizeof(bytes),
		    &report, &error);
		if (status != FSIMG_OK)
			fprintf(stderr, "%s: status %d, resource %d (%s)\n",
			    __func__, status, error.resource, error.message);
		CHECK(status == FSIMG_OK);
		CHECK(f.resolves == 2);
		CHECK(report.logical_bytes == size);
		CHECK(report.payload_bytes_read == (mapped_tail ? 3 : 0));
		CHECK(f.image.reads == reads + mapped_tail);
		if (mapped_tail != 0)
			CHECK(bcmp(bytes, "def", 3) == 0);
		reader_fixture_close(&f);
	}
}

static void
test_held_span_checks_each_span(void)
{
	for (unsigned scenario = 0; scenario < 3; scenario++) {
		reader_fixture_t f;
		unsigned char bytes[6];
		size_t count, stored;
		char directory[] = "common-held-XXXXXX";
		int fd = -1;
		fsimg_status_t expected;

		held_fixture(&f);
		if (scenario == 0) {
			/* Only this stability check needs a host file, because the
			 * callback source has no host identity to change. */
			const fsimg_entry_t *entry;

			CHECK(mkdtemp(directory) != NULL);
			fd = reader_fixture_use_host(&f, directory);
			CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
			CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
			f.reader->entry.size = f.reader->initialized = 6;
			f.changed_host = fd;
			f.span_change_host = true;
			expected = FSIMG_ESOURCE_CHANGED;
		} else if (scenario == 1) {
			f.cancel_delivery = true;
			expected = FSIMG_ECANCELLED;
		} else {
			f.ctx->options.max_work = f.reader->session.progress.work + 1;
			expected = FSIMG_ELIMIT;
		}
		memset(bytes, 0xa5, sizeof(bytes));
		fsimg_status_t status = fsimg_reader_content(f.reader, 0, bytes,
		    sizeof(bytes), &count, &stored, NULL);
		held_expect(scenario == 0 ? "test_held_span_stability_after_resolve" :
		    scenario == 1 ? "test_held_span_cancellation_between_spans" :
		    "test_held_span_work_limit_between_spans", status == expected &&
		    count == 3 && stored == 0 && bcmp(bytes, "abc", 3) == 0 && bytes[3] == 0xa5);
		reader_fixture_close(&f);
		if (fd != -1) {
			CHECK(close(fd) == 0);
			CHECK(rmdir(directory) == 0);
		}
	}
}

int
main(void)
{
	test_held_span_delivery();
	test_content_failure_names_the_current_entry();
	test_zero_extent_delivery();
	test_held_span_checks_each_span();
	test_child_error_paths_apply_the_name_profile();
	test_child_error_paths_obey_the_path_limit();
	test_provider_link_reads_at_plan_and_emit_and_observes_changed_bytes();
	test_link_read_failures_close_source();
	test_link_read_failures_during_planning_publish_nothing();
	test_host_link_reads_and_retargeted_link_names_image_path();
	test_writer_placement_refusals_precede_driver_validation();
	test_writer_owns_placement_array_and_paths_before_validation();
	test_writer_owns_validated_boot_paths();
	test_writer_copies_every_text_and_ignores_later_changes();
	test_writer_refuses_a_text_past_its_capacity_naming_the_key();
	test_writer_accepts_a_boot_path_up_to_the_context_limit();
	test_writer_text_copy_allocation_failure_is_reported();
	test_decoded_link_host_change_during_verification_is_terminal();
	test_decoded_link_cancellation_during_verification_is_terminal();
	test_decoded_link_allocation_failure_during_advance_is_terminal();
	test_content_reports_stored_bytes_separately();
	test_decoded_link_declared_inconsistently_during_replay_fails_at_advance();
	test_decoded_link_reads_ranges_and_verification();
	test_decoded_link_declaration_bounds_and_single_allocation();
	test_decoded_link_buffer_obeys_memory_budget();
	test_decoded_link_mutated_after_replay_fails_at_delivery();
	test_decoded_link_cat_selection_delivers_target();
	test_second_walk_checks_omitted_subtrees_without_accounting();
	test_second_walk_payload_reads_count_stored_bytes();
	test_second_walk_rejects_duplicate_namespace();
	test_second_walk_obeys_depth_and_work_limits();
	test_restart_requires_full_verification_and_finished_walk();
	test_reader_view_rejected_before_driver_open_or_image_reads();
	test_view_applicability_precedes_driver_open();
	test_reader_refuses_volume_and_snapshot();
	test_decoded_link_payload_verification_charges_work();
	test_terabyte_zero_spans_verify_within_a_small_work_budget();
	return (held_failures == 0 ? 0 : 1);
}
