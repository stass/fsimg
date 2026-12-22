/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <sys/types.h>
#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "fsimg.h"
#include "internal.h"
#include "test.h"

/* POSIX metadata against the registered writers. FAT and exFAT store none of
 * the additions, so planning treats each present field as one omission under
 * the common loss policy and rejects the additional entry kinds outright.
 * Omitted fields never change the image: an image planned with them is
 * compared byte for byte with the same tree planned without them.
 */

#define POSIX_FIELDS	(FSIMG_META_CHANGED | FSIMG_META_OWNER | FSIMG_META_MODE)
#define FILE_BYTES	1000u

static const char *const writer_formats[] = { "fat12", "fat16", "fat32", "exfat" };

typedef struct posix_fixture {
	fsimg_ctx_t	*ctx;
	uint64_t	 loss_calls;
	uint32_t	 lost_fields;
	int		 directory;
	char		 path[64];
} posix_fixture_t;

typedef enum tree_metadata {
	TREE_ORDINARY,
	TREE_POSIX_OPTIONAL,
	TREE_POSIX_REQUIRED
} tree_metadata_t;

static void fixture_open(posix_fixture_t *);
static void fixture_close(posix_fixture_t *);
static void record_loss(void *, const char *, uint32_t);
static fsimg_status_t target_validate(void *, uint64_t, fsimg_error_t *);
static fsimg_status_t target_read(void *, uint64_t, uint64_t, void *, size_t,
    size_t *, fsimg_error_t *);
static fsimg_writer_t *new_writer(posix_fixture_t *, const char *, bool);
static void add_tree(fsimg_writer_t *, tree_metadata_t);
static void emit_image(posix_fixture_t *, fsimg_writer_t *, const char *);
static bool images_equal(posix_fixture_t *, const char *, const char *);
static void test_capability_records(void);
static void test_writers_refuse_devices_and_sockets(void);
static void test_omitted_fields(const char *);
static void test_forbidden_losses(const char *);
static void test_unsupported_kinds(const char *);
static fsimg_status_t plan_link(posix_fixture_t *, const char *, uint64_t,
    fsimg_error_t *);
static void test_link_target_limits(void);

/* The provider supplies a symbolic link target of repeated 't' bytes. */
static fsimg_status_t
target_validate(void *argument, uint64_t id, fsimg_error_t *error)
{
	(void)argument;
	(void)id;
	(void)error;
	return (FSIMG_OK);
}

static fsimg_status_t
target_read(void *argument, uint64_t id, uint64_t offset, void *buffer,
    size_t length, size_t *transferred, fsimg_error_t *error)
{
	(void)argument;
	(void)id;
	/* Keep components short enough for each writer's link profile. */
	for (size_t i = 0; i < length; i++)
		((unsigned char *)buffer)[i] = (offset + i) % 128 == 127 ? '/' : 't';
	*transferred = length;
	(void)error;
	return (FSIMG_OK);
}

static void
record_loss(void *argument, const char *path, uint32_t fields)
{
	posix_fixture_t *fixture = argument;

	CHECK(path != NULL && path[0] == '/');
	fixture->loss_calls++;
	fixture->lost_fields |= fields;
}

static void
fixture_open(posix_fixture_t *fixture)
{
	fsimg_options_t options;

	bzero(fixture, sizeof(*fixture));
	snprintf(fixture->path, sizeof(fixture->path), "posix-fixture-XXXXXX");
	CHECK(mkdtemp(fixture->path) != NULL);
	fixture->directory = open(fixture->path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	CHECK(fixture->directory != -1);
	fsimg_options_init(&options);
	options.memory_bytes = UINT64_C(32) * 1024 * 1024;
	options.scratch_directory_fd = -1;
	options.loss = record_loss;
	options.loss_argument = fixture;
	CHECK(fsimg_ctx_new(&options, &fixture->ctx, NULL) == FSIMG_OK);
}

static void
fixture_close(posix_fixture_t *fixture)
{
	fsimg_ctx_free(fixture->ctx);
	CHECK(unlinkat(fixture->directory, "plain.img", 0) == 0 || errno == ENOENT);
	CHECK(unlinkat(fixture->directory, "posix.img", 0) == 0 || errno == ENOENT);
	CHECK(close(fixture->directory) == 0);
	CHECK(rmdir(fixture->path) == 0);
}

static fsimg_writer_t *
new_writer(posix_fixture_t *fixture, const char *format, bool allow_loss)
{
	fsimg_write_options_t options;
	fsimg_writer_t *writer;

	fsimg_write_options_init(&options);
	options.flags |= FSIMG_WRITE_REPRODUCIBLE;
	if (!allow_loss)
		options.flags &= ~FSIMG_WRITE_ALLOW_LOSS;
	CHECK(fsimg_writer_new(fixture->ctx, format, &options, &writer, NULL) == FSIMG_OK);
	return (writer);
}

/* One directory and one file. The ordinary tree carries no metadata, so a
 * reproducible plan of it records no loss. The POSIX variants add owner and
 * mode to the directory and owner, mode and change time to the file: five
 * fields.
 */
static void
add_tree(fsimg_writer_t *writer, tree_metadata_t metadata)
{
	fsimg_entry_t directory = { .path = "/dir", .kind = FSIMG_ENTRY_DIRECTORY };
	fsimg_entry_t file = { .path = "/dir/file", .kind = FSIMG_ENTRY_FILE,
	    .size = FILE_BYTES };
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };
	const fsimg_timestamp_t changed = { .seconds = 1000000000,
	    .precision_ns = 1000000000, .basis = FSIMG_TIME_UTC };

	if (metadata != TREE_ORDINARY) {
		directory.metadata.valid |= FSIMG_META_OWNER | FSIMG_META_MODE;
		directory.metadata.uid = 1000;
		directory.metadata.gid = 1000;
		directory.metadata.mode = 0755;
		file.metadata.valid |= POSIX_FIELDS;
		file.metadata.uid = 1000;
		file.metadata.gid = 100;
		file.metadata.mode = 04644;
		file.metadata.changed = changed;
	}
	if (metadata == TREE_POSIX_REQUIRED)
		file.metadata.required = FSIMG_META_OWNER;
	CHECK(fsimg_writer_add(writer, &directory, NULL, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_add(writer, &file, &zero, NULL) == FSIMG_OK);
}

static void
emit_image(posix_fixture_t *fixture, fsimg_writer_t *writer, const char *name)
{
	fsimg_io_t *io;
	int fd;

	fd = openat(fixture->directory, name, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC,
	    0600);
	CHECK(fd != -1);
	CHECK(fsimg_io_from_fd(fixture->ctx, fd, FSIMG_IO_READ | FSIMG_IO_WRITE,
	    &io, NULL) == FSIMG_OK);
	CHECK(close(fd) == 0);
	CHECK(fsimg_writer_emit(writer, io, NULL) == FSIMG_OK);
	fsimg_io_free(io);
}

static bool
images_equal(posix_fixture_t *fixture, const char *left_name,
    const char *right_name)
{
	unsigned char left_bytes[65536], right_bytes[65536];
	ssize_t left_count, right_count;
	bool equal;
	int left, right;

	left = openat(fixture->directory, left_name, O_RDONLY | O_CLOEXEC);
	right = openat(fixture->directory, right_name, O_RDONLY | O_CLOEXEC);
	CHECK(left != -1 && right != -1);
	equal = true;
	for (;;) {
		left_count = read(left, left_bytes, sizeof(left_bytes));
		right_count = read(right, right_bytes, sizeof(right_bytes));
		CHECK(left_count >= 0 && right_count >= 0);
		if (left_count != right_count ||
		    bcmp(left_bytes, right_bytes, (size_t)left_count) != 0) {
			equal = false;
			break;
		}
		if (left_count == 0)
			break;
	}
	CHECK(close(left) == 0 && close(right) == 0);
	return (equal);
}

/* FAT and exFAT advertise exactly the original kinds and fields, and a label
 * capacity in encoded bytes: eleven OEM bytes, or eleven UTF-16 units. QNX6
 * stores every kind and the POSIX fields, and has no label. Every record
 * states a symbolic-link target limit exactly when it stores links.
 */
static void
test_capability_records(void)
{
	fsimg_format_info_t info;
	size_t cursor;
	unsigned count;

	cursor = 0;
	count = 0;
	while (fsimg_format_next(&cursor, &info, NULL) == FSIMG_OK) {
		count++;
		if ((info.entry_kinds & (FSIMG_ENTRY_CHAR_DEVICE |
		    FSIMG_ENTRY_BLOCK_DEVICE | FSIMG_ENTRY_SOCKET)) != 0)
			CHECK((info.entry_kinds & FSIMG_ENTRY_FILE) != 0);
		CHECK((info.metadata_fields &
		    (FSIMG_META_DEVICE | FSIMG_META_EXTRA_DATA)) == 0);
		CHECK((info.max_link_target_bytes == 0) ==
		    ((info.entry_kinds & FSIMG_ENTRY_SYMLINK) == 0));
		CHECK(info.max_link_target_bytes <= FSIMG_SYMLINK_TARGET_MAX);
		/* A name writes exactly when its record states write geometry. */
		CHECK((info.write_allocation_unit_size_mask == 0) ==
		    ((info.capabilities & FSIMG_CAP_WRITE) == 0));
		if (strcmp(info.name, "hfsplus") == 0 ||
		    strcmp(info.name, "hfsx") == 0) {
			CHECK(info.capabilities == (FSIMG_CAP_READ |
			    FSIMG_CAP_WRITE | FSIMG_CAP_VERIFY));
			CHECK(info.entry_kinds == (FSIMG_ENTRY_FILE |
			    FSIMG_ENTRY_DIRECTORY | FSIMG_ENTRY_SYMLINK |
			    FSIMG_ENTRY_FIFO | FSIMG_ENTRY_CHAR_DEVICE |
			    FSIMG_ENTRY_BLOCK_DEVICE | FSIMG_ENTRY_SOCKET));
			CHECK(info.metadata_fields == (FSIMG_META_CREATED |
			    FSIMG_META_MODIFIED | FSIMG_META_ACCESSED |
			    FSIMG_META_CHANGED | FSIMG_META_OWNER | FSIMG_META_MODE));
			CHECK(info.max_link_target_bytes == 1023);
			CHECK(info.max_name_utf16_units == 255);
			CHECK(info.max_label_bytes == 510);
			continue;
		}
		if (strcmp(info.name, "ifs") == 0) {
			CHECK(info.entry_kinds == (FSIMG_ENTRY_FILE |
			    FSIMG_ENTRY_DIRECTORY | FSIMG_ENTRY_SYMLINK |
			    FSIMG_ENTRY_FIFO));
			CHECK(info.metadata_fields == (FSIMG_META_MODIFIED |
			    FSIMG_META_OWNER | FSIMG_META_MODE));
			CHECK(info.max_label_bytes == 0);
			CHECK(info.max_link_target_bytes == 1024);
			CHECK(info.max_name_utf16_units == 1024);
			CHECK(info.capabilities == (FSIMG_CAP_READ |
			    FSIMG_CAP_WRITE | FSIMG_CAP_VERIFY));
			continue;
		}
		if (strcmp(info.name, "qnx6") == 0 ||
		    strcmp(info.name, "qnx4") == 0) {
			CHECK(info.entry_kinds == (FSIMG_ENTRY_FILE |
			    FSIMG_ENTRY_DIRECTORY | FSIMG_ENTRY_SYMLINK |
			    FSIMG_ENTRY_FIFO));
			CHECK(info.metadata_fields == (FSIMG_META_CREATED |
			    FSIMG_META_MODIFIED | FSIMG_META_ACCESSED |
			    FSIMG_META_CHANGED | FSIMG_META_OWNER |
			    FSIMG_META_MODE));
			CHECK(info.max_label_bytes ==
			    (strcmp(info.name, "qnx4") == 0 ? 48 : 0));
			CHECK(info.max_link_target_bytes == 1023);
			continue;
		}
		if (strcmp(info.name, "erofs") == 0) {
			CHECK(info.capabilities == (FSIMG_CAP_READ |
			    FSIMG_CAP_WRITE | FSIMG_CAP_VERIFY));
			CHECK(info.entry_kinds == (FSIMG_ENTRY_FILE |
			    FSIMG_ENTRY_DIRECTORY | FSIMG_ENTRY_SYMLINK |
			    FSIMG_ENTRY_FIFO | FSIMG_ENTRY_CHAR_DEVICE |
			    FSIMG_ENTRY_BLOCK_DEVICE | FSIMG_ENTRY_SOCKET));
			CHECK(info.metadata_fields == (FSIMG_META_MODIFIED |
			    FSIMG_META_OWNER | FSIMG_META_MODE));
			CHECK(info.max_label_bytes == 15);
			CHECK(info.max_link_target_bytes == 1024);
			CHECK(info.max_name_utf16_units == 255);
			continue;
		}
		if (strcmp(info.name, "apfs") == 0) {
			CHECK(info.capabilities == (FSIMG_CAP_READ | FSIMG_CAP_WRITE |
			    FSIMG_CAP_VERIFY));
			CHECK(info.entry_kinds == (FSIMG_ENTRY_FILE |
			    FSIMG_ENTRY_DIRECTORY | FSIMG_ENTRY_SYMLINK |
			    FSIMG_ENTRY_FIFO | FSIMG_ENTRY_CHAR_DEVICE |
			    FSIMG_ENTRY_BLOCK_DEVICE | FSIMG_ENTRY_SOCKET));
			CHECK(info.metadata_fields == (FSIMG_META_CREATED |
			    FSIMG_META_MODIFIED | FSIMG_META_ACCESSED |
			    FSIMG_META_CHANGED | FSIMG_META_OWNER |
			    FSIMG_META_MODE));
			CHECK(info.max_link_target_bytes == 1023);
			CHECK(info.write_allocation_unit_size_mask == (1u << 12));
			CHECK(info.write_settings == (FSIMG_SETTING_VOLUME_UUID |
			    FSIMG_SETTING_CASE_SENSITIVE));
			continue;
		}
		if (strcmp(info.name, "iso9660") == 0) {
			CHECK(info.capabilities == (FSIMG_CAP_READ | FSIMG_CAP_WRITE |
			    FSIMG_CAP_VERIFY));
			CHECK(info.entry_kinds == (FSIMG_ENTRY_FILE |
			    FSIMG_ENTRY_DIRECTORY | FSIMG_ENTRY_SYMLINK |
			    FSIMG_ENTRY_FIFO | FSIMG_ENTRY_CHAR_DEVICE |
			    FSIMG_ENTRY_BLOCK_DEVICE | FSIMG_ENTRY_SOCKET));
			CHECK(info.metadata_fields == (FSIMG_META_CREATED |
			    FSIMG_META_MODIFIED | FSIMG_META_ACCESSED |
			    FSIMG_META_ATTRIBUTES | FSIMG_META_CHANGED |
			    FSIMG_META_OWNER | FSIMG_META_MODE));
			CHECK(info.max_link_target_bytes == 1024);
			continue;
		}
		if (strcmp(info.name, "ufs1") == 0 ||
		    strcmp(info.name, "ufs2") == 0) {
			bool writes = strcmp(info.name, "ufs2") == 0;

			/* The writer writes UFS2 alone. */
			CHECK(info.capabilities == (FSIMG_CAP_READ |
			    FSIMG_CAP_VERIFY | (writes ? FSIMG_CAP_WRITE : 0)));
			CHECK(info.write_allocation_unit_size_mask ==
			    (writes ? 0x1fe00u : 0));
			CHECK(info.write_settings == (writes ?
			    FSIMG_SETTING_VOLUME_UUID | FSIMG_SETTING_UFS : 0));
			CHECK(info.entry_kinds == (FSIMG_ENTRY_FILE |
			    FSIMG_ENTRY_DIRECTORY | FSIMG_ENTRY_SYMLINK |
			    FSIMG_ENTRY_FIFO | FSIMG_ENTRY_CHAR_DEVICE |
			    FSIMG_ENTRY_BLOCK_DEVICE | FSIMG_ENTRY_SOCKET));
			CHECK(info.max_label_bytes == 31);
			CHECK(info.max_link_target_bytes == 1024);
			CHECK(info.max_name_utf16_units == 255);
			continue;
		}
		if (strcmp(info.name, "littlefs") == 0) {
			/* The format stores names, sizes and content alone. */
			CHECK(info.capabilities == (FSIMG_CAP_READ |
			    FSIMG_CAP_WRITE | FSIMG_CAP_VERIFY));
			CHECK(info.entry_kinds == (FSIMG_ENTRY_FILE |
			    FSIMG_ENTRY_DIRECTORY));
			CHECK(info.metadata_fields == 0);
			CHECK(info.write_allocation_unit_size_mask ==
			    0x7ffe00u);
			CHECK(info.write_settings == FSIMG_SETTING_LITTLEFS);
			CHECK(info.max_file_bytes == INT32_MAX);
			CHECK(info.max_label_bytes == 0);
			CHECK(info.max_link_target_bytes == 0);
			continue;
		}
		CHECK(info.entry_kinds == (FSIMG_ENTRY_FILE | FSIMG_ENTRY_DIRECTORY));
		CHECK(info.metadata_fields == (FSIMG_META_CREATED |
		    FSIMG_META_MODIFIED | FSIMG_META_ACCESSED | FSIMG_META_ATTRIBUTES));
		if (strcmp(info.name, "exfat") == 0)
			CHECK(info.max_label_bytes == 22);
		else
			CHECK(info.max_label_bytes == 11);
	}
	CHECK(count == 15);
}

static void
test_writers_refuse_devices_and_sockets(void)
{
	static const fsimg_entry_kind_t kinds[] = {
		FSIMG_ENTRY_CHAR_DEVICE, FSIMG_ENTRY_BLOCK_DEVICE, FSIMG_ENTRY_SOCKET
	};
	posix_fixture_t fixture;
	fsimg_format_info_t info;
	fsimg_writer_t *writer;
	fsimg_error_t error;
	fsimg_entry_t entry = { .path = "/device" };
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };
	size_t cursor;
	unsigned tested;

	fixture_open(&fixture);
	cursor = 0;
	tested = 0;
	while (fsimg_format_next(&cursor, &info, NULL) == FSIMG_OK) {
		if ((info.capabilities & FSIMG_CAP_WRITE) == 0)
			continue;
		tested++;
		for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
			writer = new_writer(&fixture, info.name, true);
			entry.kind = kinds[i];
			entry.metadata.valid = 0;
			CHECK(fsimg_writer_add(writer, &entry, NULL, &error) == FSIMG_EINVAL);
			CHECK(strcmp(error.message,
			    "entry kind, size and source disagree") == 0);
			fsimg_writer_free(writer);
		}
		writer = new_writer(&fixture, info.name, true);
		entry.kind = FSIMG_ENTRY_FILE;
		entry.metadata.valid = FSIMG_META_DEVICE;
		entry.metadata.dev_major = 4;
		entry.metadata.dev_minor = 2;
		CHECK(fsimg_writer_add(writer, &entry, &zero, &error) == FSIMG_EINVAL);
		CHECK(strcmp(error.message,
		    "a device number is valid only on a device") == 0);
		fsimg_writer_free(writer);
	}
	CHECK(tested != 0);
	fixture_close(&fixture);
}

/* Optional owner, mode and change time are counted once per field and
 * reported, and the image is the one planned without them.
 */
static void
test_omitted_fields(const char *format)
{
	posix_fixture_t fixture;
	fsimg_writer_t *writer;
	const fsimg_plan_t *plan;
	fsimg_plan_info_t info;
	fsimg_stats_t stats;

	fixture_open(&fixture);
	writer = new_writer(&fixture, format, true);
	add_tree(writer, TREE_ORDINARY);
	CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
	CHECK(fsimg_plan_get_info(plan, &info, NULL) == FSIMG_OK);
	CHECK(info.metadata_losses == 0 && fixture.loss_calls == 0);
	emit_image(&fixture, writer, "plain.img");
	fsimg_writer_free(writer);

	writer = new_writer(&fixture, format, true);
	add_tree(writer, TREE_POSIX_OPTIONAL);
	CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
	CHECK(fsimg_plan_get_info(plan, &info, NULL) == FSIMG_OK);
	CHECK(info.metadata_losses == 5);
	CHECK(fixture.loss_calls == 2 && fixture.lost_fields == POSIX_FIELDS);
	CHECK(fsimg_ctx_get_stats(fixture.ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.metadata_losses == 5);
	emit_image(&fixture, writer, "posix.img");
	fsimg_writer_free(writer);

	CHECK(images_equal(&fixture, "plain.img", "posix.img"));
	fixture_close(&fixture);
}

/* A caller that clears ALLOW_LOSS, or requires a field, gets a failed plan. */
static void
test_forbidden_losses(const char *format)
{
	posix_fixture_t fixture;
	fsimg_writer_t *writer;
	const fsimg_plan_t *plan;
	fsimg_error_t error;

	fixture_open(&fixture);
	writer = new_writer(&fixture, format, false);
	add_tree(writer, TREE_POSIX_OPTIONAL);
	CHECK(fsimg_writer_plan(writer, &plan, &error) == FSIMG_EUNSUPPORTED);
	CHECK(error.operation == FSIMG_OP_WRITER && plan == NULL);
	fsimg_writer_free(writer);

	writer = new_writer(&fixture, format, true);
	add_tree(writer, TREE_POSIX_REQUIRED);
	CHECK(fsimg_writer_plan(writer, &plan, &error) == FSIMG_EUNSUPPORTED);
	fsimg_writer_free(writer);

	/* Without the new fields the stricter policy changes nothing. */
	writer = new_writer(&fixture, format, false);
	add_tree(writer, TREE_ORDINARY);
	CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
	fsimg_writer_free(writer);
	fixture_close(&fixture);
}

/* A kind is never optional: a format without links or FIFOs fails planning
 * whatever the loss policy.
 */
static void
test_unsupported_kinds(const char *format)
{
	posix_fixture_t fixture;
	fsimg_writer_t *writer;
	const fsimg_plan_t *plan;
	fsimg_error_t error;
	fsimg_entry_t link = { .path = "/link", .kind = FSIMG_ENTRY_SYMLINK,
	    .size = 4 };
	fsimg_entry_t fifo = { .path = "/fifo", .kind = FSIMG_ENTRY_FIFO };
	fsimg_source_t target = { .kind = FSIMG_SOURCE_PROVIDER };
	fsimg_source_ops_t provider;

	fsimg_source_ops_init(&provider);
	provider.validate = target_validate;
	provider.read_at = target_read;
	fixture_open(&fixture);
	writer = new_writer(&fixture, format, true);
	CHECK(fsimg_writer_set_sources(writer, &provider, NULL, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_add(writer, &link, &target, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_plan(writer, &plan, &error) == FSIMG_EUNSUPPORTED);
	CHECK(strstr(error.path, "/link") != NULL);
	fsimg_writer_free(writer);

	/* A plan that fails reports none of the losses its other entries
	 * would have counted.
	 */
	writer = new_writer(&fixture, format, true);
	CHECK(fsimg_writer_set_sources(writer, &provider, NULL, NULL) == FSIMG_OK);
	add_tree(writer, TREE_POSIX_OPTIONAL);
	CHECK(fsimg_writer_add(writer, &link, &target, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_plan(writer, &plan, &error) == FSIMG_EUNSUPPORTED);
	CHECK(strcmp(error.path, "/link") == 0);
	CHECK(fixture.loss_calls == 0);
	fsimg_writer_free(writer);

	writer = new_writer(&fixture, format, true);
	add_tree(writer, TREE_ORDINARY);
	CHECK(fsimg_writer_add(writer, &fifo, NULL, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_plan(writer, &plan, &error) == FSIMG_EUNSUPPORTED);
	CHECK(strcmp(error.path, "/fifo") == 0);
	CHECK(fixture.loss_calls == 0);
	fsimg_writer_free(writer);
	fixture_close(&fixture);
}

/* Collect a symbolic link of size target bytes for format and return what
 * collection and planning make of it: collection refuses a target beyond
 * the entry model's ceiling, planning one beyond the format's own limit,
 * naming the entry.
 */
static fsimg_status_t
plan_link(posix_fixture_t *fixture, const char *format, uint64_t size,
    fsimg_error_t *error)
{
	fsimg_entry_t link = { .path = "/link", .kind = FSIMG_ENTRY_SYMLINK,
	    .size = size };
	fsimg_source_t target = { .kind = FSIMG_SOURCE_PROVIDER };
	fsimg_source_ops_t provider;
	fsimg_writer_t *writer;
	const fsimg_plan_t *plan;
	fsimg_status_t status;

	fsimg_source_ops_init(&provider);
	provider.validate = target_validate;
	provider.read_at = target_read;
	writer = new_writer(fixture, format, true);
	CHECK(fsimg_writer_set_sources(writer, &provider, NULL, NULL) ==
	    FSIMG_OK);
	bzero(error, sizeof(*error));
	status = fsimg_writer_add(writer, &link, &target, error);
	if (status == FSIMG_OK)
		status = fsimg_writer_plan(writer, &plan, error);
	fsimg_writer_free(writer);
	return (status);
}

/* Every writer that stores links plans a target of exactly its limit and
 * refuses one byte more: in planning, before any driver sees it, when that
 * still fits the entry model's ceiling, and in collection otherwise.
 */
static void
test_link_target_limits(void)
{
	posix_fixture_t fixture;
	fsimg_format_info_t info;
	fsimg_error_t error;
	size_t cursor;
	uint64_t limit;
	unsigned tested;

	fixture_open(&fixture);
	cursor = 0;
	tested = 0;
	while (fsimg_format_next(&cursor, &info, NULL) == FSIMG_OK) {
		if ((info.capabilities & FSIMG_CAP_WRITE) == 0 ||
		    (info.entry_kinds & FSIMG_ENTRY_SYMLINK) == 0)
			continue;
		tested++;
		/* The ISO capability record includes the reader's 1024-byte
		 * limit; its interoperable writer profile permits 1023.
		 */
		limit = strcmp(info.name, "iso9660") == 0 ? 1023 :
		    info.max_link_target_bytes;
		CHECK(plan_link(&fixture, info.name, limit,
		    &error) == FSIMG_OK);
		if (limit < FSIMG_SYMLINK_TARGET_MAX) {
			CHECK(plan_link(&fixture, info.name,
			    limit + 1, &error) ==
			    FSIMG_EUNSUPPORTED);
			CHECK(strcmp(error.path, "/link") == 0);
		} else {
			CHECK(plan_link(&fixture, info.name,
			    limit + 1, &error) ==
			    FSIMG_EINVAL);
		}
	}
	/* At least one registered writer stores links, or nothing ran. */
	CHECK(tested != 0);
	fixture_close(&fixture);
}

int
main(void)
{
	test_capability_records();
	test_writers_refuse_devices_and_sockets();
	test_link_target_limits();
	for (size_t i = 0; i < sizeof(writer_formats) / sizeof(writer_formats[0]); i++) {
		test_omitted_fields(writer_formats[i]);
		test_forbidden_losses(writer_formats[i]);
		test_unsupported_kinds(writer_formats[i]);
	}
	return (0);
}
