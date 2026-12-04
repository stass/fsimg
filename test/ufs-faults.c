/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <sys/types.h>
#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "ufs-gen.h"
#include "internal.h"
#include "meta.h"
#include "test.h"

#define FILES 4u
#define BLOCK_BYTES 4096u
#define ATTEMPT_LIMIT 10000u

typedef ufs_gen_image_t image_t;

typedef enum stage {
	STAGE_OPEN, STAGE_WALK, STAGE_CONTENT, STAGE_VERIFY, STAGE_COUNT
} stage_t;

typedef enum fault {
	FAULT_ALLOC, FAULT_SCRATCH_OPEN, FAULT_SCRATCH_RESIZE,
	FAULT_SCRATCH_READ, FAULT_SCRATCH_WRITE, FAULT_SHORT, FAULT_EOF,
	FAULT_READ, FAULT_CANCEL, FAULT_COUNT
} fault_t;

typedef struct result {
	uint64_t entries;
	uint64_t bytes;
	uint64_t digest;
	uint64_t extra;
	bool valid;
} result_t;

typedef struct fixture {
	image_t *image;
	fsimg_ctx_t *ctx;
	fsimg_io_t *io;
	fsimg_reader_t *reader;
	fsimg_stats_t baseline;
	uint64_t reads;
	uint64_t polls;
	uint64_t point;
	size_t available;	/* readable and advertised source length */
	fault_t fault;
	bool armed;
	bool fired;
	int directory;
	int open_descriptors;
} fixture_t;

static const char *stages[] = { "open", "walk", "content", "verify" };
static const char *faults[] = { "allocation", "scratch-open", "scratch-resize",
    "scratch-read", "scratch-write", "short", "EOF", "read-error",
    "cancellation" };
static const fsimg_meta_fault_t scratch_faults[] = { FSIMG_META_OPEN,
    FSIMG_META_RESIZE, FSIMG_META_READ, FSIMG_META_WRITE };
typedef struct expected_entry {
	const char *path;
	fsimg_entry_kind_t kind;
	uint64_t size;
} expected_entry_t;

static const expected_entry_t expected_entries[FILES] = {
	{ .path = "/f00", .kind = FSIMG_ENTRY_FILE, .size = 3 },
	{ .path = "/f01", .kind = FSIMG_ENTRY_FILE,
	    .size = 13 * BLOCK_BYTES + 1 },
	{ .path = "/z/f02", .kind = FSIMG_ENTRY_SYMLINK, .size = 3 },
	{ .path = "/z/f03", .kind = FSIMG_ENTRY_SYMLINK, .size = 128 }
};

static unsigned failures, version, truncations;
static uint64_t attempts, injections;

typedef struct truncation_case {
	const char *name;
	stage_t stage;
	size_t cutoff;
} truncation_case_t;

static uint64_t word(const unsigned char *, unsigned);
static void test_truncated_structures(image_t *, int);
static double seconds(void);
static void build_image(image_t *);
static fsimg_status_t memory_size(void *, uint64_t *, fsimg_error_t *);
static fsimg_status_t memory_read(void *, uint64_t, void *, size_t,
    size_t *, fsimg_error_t *);
static bool cancelled(void *);
static fsimg_status_t open_image(fixture_t *, fsimg_error_t *);
static void make_io(fixture_t *);
static void digest_bytes(result_t *, const unsigned char *, size_t);
static unsigned char expected_byte(unsigned, uint64_t);
static uint64_t expected_size(unsigned);
static fsimg_status_t walk(fixture_t *, bool, result_t *, fsimg_error_t *);
static fsimg_status_t perform(fixture_t *, stage_t, result_t *,
    fsimg_error_t *);
static void prepare(fixture_t *, image_t *, int, stage_t);
static void directory_empty(int);
static void release_handles(fixture_t *);
static void cleanup(fixture_t *);
static bool same_result(const result_t *, const result_t *);
static bool fault_reached(const fixture_t *, fault_t, unsigned);
static fsimg_status_t expected_status(fault_t, bool);
static fsimg_status_t attempt(fixture_t *, stage_t, fault_t, unsigned,
    const result_t *, fsimg_error_t *, bool *);
static void sweep(image_t *, int, stage_t, fault_t, const result_t *);

static double
seconds(void)
{
	struct timespec stamp;

	CHECK(clock_gettime(CLOCK_MONOTONIC, &stamp) == 0);
	return ((double)stamp.tv_sec + (double)stamp.tv_nsec / 1000000000);
}

/* Direct and indirect data, inline and mapped links, and a UFS2 attribute
 * area spanning both pointers and several 512-byte verification windows.
 * Bytes and record framing come from this test, not from reader codecs. */
static void
build_image(image_t *image)
{
	unsigned char data[13 * BLOCK_BYTES + 1], attrs[BLOCK_BYTES + 512];
	char target[128];
	ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/f00", .mode = 0100644, .data = "abc", .size = 3 },
		{ .path = "/f01", .mode = 0100644, .data = data,
		    .size = sizeof(data) },
		{ .path = "/z", .mode = 0040755 },
		{ .path = "/z/f02", .mode = 0120777, .data = "abc", .size = 3 },
		{ .path = "/z/f03", .mode = 0120777, .data = target,
		    .size = sizeof(target) }
	};

	for (size_t i = 0; i < sizeof(data); i++)
		data[i] = (unsigned char)(i * 7 + 1);
	memset(target, 'a', sizeof(target));
	bzero(attrs, sizeof(attrs));
	/* Each 512-byte record has namespace 1, name "a", 504 value bytes. */
	for (size_t i = 0; i < sizeof(attrs); i += 512) {
		attrs[i + 1] = 2;
		attrs[i + 4] = 1;
		attrs[i + 6] = 1;
		attrs[i + 7] = 'a';
	}
	if (version == 2) {
		entries[1].xattrs = attrs;
		entries[1].xattr_size = sizeof(attrs);
	}
	ufs_gen_build(image, version, 1, entries,
	    sizeof(entries) / sizeof(entries[0]), NULL, NULL);
}

static fsimg_status_t
memory_size(void *argument, uint64_t *size, fsimg_error_t *error)
{
	(void)error;
	*size = ((fixture_t *)argument)->available;
	return (FSIMG_OK);
}

static fsimg_status_t
memory_read(void *argument, uint64_t offset, void *buffer, size_t length,
    size_t *count, fsimg_error_t *error)
{
	fixture_t *f = argument;
	bool inject;

	f->reads++;
	*count = 0;
	inject = f->armed && f->reads == f->point;
	if (inject && (f->fault == FAULT_EOF || f->fault == FAULT_READ)) {
		f->fired = true;
		if (f->fault == FAULT_EOF)
			return (FSIMG_OK);
		return (fsimg_error_set(error, FSIMG_EIO, EIO, FSIMG_OP_IO,
		    "injected source read failure"));
	}
	CHECK(offset <= f->image->length);
	if (offset >= f->available)
		return (FSIMG_OK);
	if (length > f->available - offset)
		length = f->available - offset;
	if (inject && f->fault == FAULT_SHORT && length > 1) {
		length /= 2;
		f->fired = true;
	}
	bcopy(f->image->bytes + offset, buffer, length);
	*count = length;
	return (FSIMG_OK);
}

static bool
cancelled(void *argument)
{
	fixture_t *f = argument;

	f->polls++;
	if (f->armed && f->fault == FAULT_CANCEL && f->polls >= f->point) {
		f->fired = true;
		return (true);
	}
	return (false);
}

static fsimg_status_t
open_image(fixture_t *f, fsimg_error_t *error)
{
	return (fsimg_reader_open(f->ctx, f->io, NULL, &f->reader, error));
}

static void
make_io(fixture_t *f)
{
	fsimg_io_ops_t ops;

	fsimg_io_ops_init(&ops);
	ops.read_at = memory_read;
	ops.get_size = memory_size;
	CHECK(fsimg_io_from_callbacks(f->ctx, &ops, f, &f->io, NULL) ==
	    FSIMG_OK);
}

/* The digest includes names and every decoded content byte. The clean run
 * also checks payloads against their generator formulas, so the comparison
 * cannot bless a consistently truncated short-read result.
 */
static void
digest_bytes(result_t *result, const unsigned char *bytes, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		result->digest ^= bytes[i];
		result->digest *= UINT64_C(1099511628211);
	}
}

static unsigned char
expected_byte(unsigned file, uint64_t offset)
{
	if (file == 1)
		return ((unsigned char)(offset * 7 + 1));
	if (file == 3)
		return ('a');
	return ((unsigned char)"abc"[offset]);
}

static uint64_t
expected_size(unsigned file)
{
	CHECK(file < FILES);
	return (expected_entries[file].size);
}

static fsimg_status_t
walk(fixture_t *f, bool content, result_t *result, fsimg_error_t *error)
{
	const fsimg_entry_t *entry;
	unsigned char bytes[8192];
	fsimg_status_t status;
	size_t count, length;
	uint64_t offset;
	unsigned file;

	while ((status = fsimg_reader_next(f->reader, &entry, error)) ==
	    FSIMG_OK) {
		result->entries++;
		digest_bytes(result, (const unsigned char *)entry->path,
		    strlen(entry->path));
		if (entry->kind == FSIMG_ENTRY_DIRECTORY) {
			if (strcmp(entry->path, "/z") != 0)
				result->valid = false;
			continue;
		}
		for (file = 0; file < FILES; file++) {
			if (strcmp(entry->path, expected_entries[file].path) == 0)
				break;
		}
		if (file == FILES || entry->kind != expected_entries[file].kind) {

			result->valid = false;
			return (FSIMG_OK);
		}
		if (entry->size != expected_size(file)) {
			result->valid = false;
			return (FSIMG_OK);
		}
		if ((entry->metadata.valid & FSIMG_META_EXTRA_DATA) != 0)
			result->extra++;
		if (!content)
			continue;
		for (offset = 0; offset < entry->size; offset += count) {
			length = entry->size - offset < sizeof(bytes) ?
			    (size_t)(entry->size - offset) : sizeof(bytes);
			status = fsimg_reader_read_at(f->reader, offset, bytes,
			    length, &count, error);
			if (status != FSIMG_OK)
				return (status);
			if (count != length) {
				result->valid = false;
				return (FSIMG_OK);
			}
			for (size_t i = 0; i < count; i++) {
				if (bytes[i] != expected_byte(file, offset + i))
					result->valid = false;
			}
			digest_bytes(result, bytes, count);
			result->bytes += count;
		}
	}
	return (status == FSIMG_DONE ? FSIMG_OK : status);
}

/* Diagnostic records are optional, and failures must report the same status
 * with either form.
 */
static fsimg_status_t
perform(fixture_t *f, stage_t stage, result_t *result, fsimg_error_t *error)
{
	fsimg_verify_report_t report = {0};
	fsimg_status_t status;

	*result = (result_t){ .digest = UINT64_C(14695981039346656037),
	    .valid = true };
	switch (stage) {
	case STAGE_OPEN:
		return (open_image(f, error));
	case STAGE_WALK:
		return (walk(f, false, result, error));
	case STAGE_CONTENT:
		return (walk(f, true, result, error));
	case STAGE_VERIFY:
		status = fsimg_verify(f->reader, FSIMG_VERIFY_PAYLOAD, &report,
		    error);
		result->valid = report.complete == (status == FSIMG_OK);
		if (status == FSIMG_OK) {
			result->valid = result->valid &&
			    report.files == FILES && report.directories == 2 &&
			    report.logical_bytes == 13 * BLOCK_BYTES + 135;
			result->entries = report.files;
			result->bytes = report.logical_bytes;
		}
		return (status);
	case STAGE_COUNT:
		break;
	}
	CHECK(false);
	return (FSIMG_EINVAL);
}

static void
prepare(fixture_t *f, image_t *image, int directory, stage_t stage)
{
	fsimg_options_t options;

	*f = (fixture_t){ .image = image, .directory = directory,
	    .available = image->length };
	fsimg_options_init(&options);
	/* One resident page forces simultaneous streams to spill to scratch. */
	options.memory_bytes = UINT64_C(16) << 20;
	options.scratch_directory_fd = directory;
	options.cancelled = cancelled;
	options.cancel_argument = f;
	CHECK(fsimg_ctx_new(&options, &f->ctx, NULL) == FSIMG_OK);
	CHECK(fsimg_test_meta_cache(f->ctx, 1, NULL) ==
	    FSIMG_OK);
	CHECK(fsimg_ctx_get_stats(f->ctx, &f->baseline, NULL) == FSIMG_OK);
	f->open_descriptors = fsimg_test_open_descriptors();
	make_io(f);
	if (stage != STAGE_OPEN)
		CHECK(open_image(f, NULL) == FSIMG_OK);
	f->reads = f->polls = 0;
}

static void
directory_empty(int directory)
{
	struct dirent *entry;
	struct stat st;
	DIR *stream;
	int fd;

	/* Open a separate directory description so repeated scans start at
	 * zero.
	 */
	fd = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW |
	    O_CLOEXEC);
	CHECK(fd != -1);
	stream = fdopendir(fd);
	CHECK(stream != NULL);
	errno = 0;
	while ((entry = readdir(stream)) != NULL) {
		CHECK(fstatat(directory, entry->d_name, &st,
		    AT_SYMLINK_NOFOLLOW) == 0);
		CHECK(strcmp(entry->d_name, ".") == 0 ||
		    strcmp(entry->d_name, "..") == 0);
		errno = 0;
	}
	CHECK(errno == 0);
	CHECK(closedir(stream) == 0);
}

static void
release_handles(fixture_t *f)
{
	fsimg_stats_t stats;

	fsimg_reader_free(f->reader);
	f->reader = NULL;
	fsimg_io_free(f->io);
	f->io = NULL;
	CHECK(fsimg_ctx_get_stats(f->ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.memory_bytes == f->baseline.memory_bytes);
	CHECK(stats.scratch_bytes == 0);
	CHECK(stats.descriptors == f->baseline.descriptors);
	directory_empty(f->directory);
	CHECK(fsimg_test_open_descriptors() == f->open_descriptors);
}

/* Every attempt has this single exit: turn off injection, release all handles,
 * check accounting and names, then prove the same context remains reusable.
 * The recovery walk goes through the same teardown checks as the attempt.
 */
static void
cleanup(fixture_t *f)
{
	result_t result = { .valid = true };
	fsimg_status_t status;

	f->armed = false;
	f->available = f->image->length;
	fsimg_test_fail_alloc_after(f->ctx, 0);
	fsimg_test_meta_fail_after(f->ctx, FSIMG_META_OPEN, 0, 0);
	release_handles(f);
	make_io(f);
	status = open_image(f, NULL);
	if (status == FSIMG_OK)
		status = walk(f, false, &result, NULL);
	release_handles(f);
	CHECK(status == FSIMG_OK);
	CHECK(result.valid && result.entries == FILES + 1);
	fsimg_ctx_free(f->ctx);
}

static bool
same_result(const result_t *a, const result_t *b)
{
	return (a->entries == b->entries && a->bytes == b->bytes &&
	    a->digest == b->digest && a->extra == b->extra && a->valid);
}

static bool
fault_reached(const fixture_t *f, fault_t fault, unsigned point)
{
	switch (fault) {
	case FAULT_ALLOC:
		return (f->ctx->allocation_attempts >= point);
	case FAULT_SCRATCH_OPEN:
	case FAULT_SCRATCH_RESIZE:
	case FAULT_SCRATCH_READ:
	case FAULT_SCRATCH_WRITE:
		return (f->ctx->meta_fault_after == 0);
	case FAULT_SHORT:
		return (f->reads >= point);
	default:
		return (f->fired);
	}
}

static fsimg_status_t
expected_status(fault_t fault, bool hit)
{
	/* A positive short read is retried by bounded I/O; its complete result
	 * must still match the independent payload oracle. */
	if (!hit || fault == FAULT_SHORT)
		return (FSIMG_OK);
	switch (fault) {
	case FAULT_ALLOC:
		return (FSIMG_ENOMEM);
	case FAULT_CANCEL:
		return (FSIMG_ECANCELLED);
	default:
		return (FSIMG_EIO);
	}
}

static fsimg_status_t
attempt(fixture_t *f, stage_t stage, fault_t fault, unsigned point,
    const result_t *expected, fsimg_error_t *error, bool *hit)
{
	result_t result;
	fsimg_status_t status, wanted;

	f->armed = true;
	f->fault = fault;
	f->point = point;
	if (fault == FAULT_ALLOC)
		fsimg_test_fail_alloc_after(f->ctx, point);
	else if (fault >= FAULT_SCRATCH_OPEN && fault <= FAULT_SCRATCH_WRITE)
		fsimg_test_meta_fail_after(f->ctx,
		    scratch_faults[fault - FAULT_SCRATCH_OPEN], point, EIO);
	if (error != NULL)
		fsimg_error_clear(error);
	status = perform(f, stage, &result, error);
	*hit = fault_reached(f, fault, point);
	wanted = expected_status(fault, *hit);
	if (error != NULL && status != FSIMG_OK &&
	    (error->status != status || error->message[0] == '\0' ||
	    ((fault == FAULT_READ || fault == FAULT_EOF) && *hit &&
	    error->operation != FSIMG_OP_IO) ||
	    (fault >= FAULT_SCRATCH_OPEN && fault <= FAULT_SCRATCH_WRITE &&
	    *hit && error->operation != FSIMG_OP_METADATA))) {
		fprintf(stderr,
		    "ufs%u stage=%s fault=%s attempt=%u status=%d error.status=%d "
		    "operation=%d message=%s\n",
		    version, stages[stage], faults[fault], point, status,
		    error->status, error->operation, error->message);
		failures++;
	}
	if (status != wanted || !result.valid || (status == FSIMG_OK &&
	    !same_result(&result, expected))) {
		fprintf(stderr, "ufs%u stage=%s fault=%s attempt=%u record=%u "
		    "status=%d expected=%d result_matches=%u operation=%d message=%s\n",
		    version, stages[stage], faults[fault], point,
		    (unsigned)(error != NULL),
		    status, wanted,
		    (unsigned)same_result(&result, expected),
		    error != NULL ? (int)error->operation : -1,
		    error != NULL ? error->message : "");
		failures++;
	}
	return (status);
}

static void
sweep(image_t *image, int directory, stage_t stage, fault_t fault,
    const result_t *expected)
{
	fixture_t f;
	fsimg_error_t error;
	fsimg_status_t status;
	uint64_t hits = 0;
	bool hit, any_hit, complete = false;
	double start = seconds();
	unsigned point, forms = 2;

	/* Flushed so that a crash or hang names the sweep it happened in. */
	printf("UFS%u faults stage=%s fault=%s\n", version, stages[stage], faults[fault]);
	CHECK(fflush(stdout) == 0);
	/* any_hit means at least one error-record form reached this point.
	 * complete requires every form to succeed at an unreached point: that
	 * proves the sweep passed all injectable operations. A reached point
	 * never completes the sweep, even after a successful short-read retry.
	 * Exhausting ATTEMPT_LIMIT therefore leaves complete false.
	 */
	for (point = 1; point < ATTEMPT_LIMIT; point++) {
		any_hit = false;
		complete = true;
		for (unsigned i = 0; i < forms; i++) {
			fsimg_error_t *detail;

			/* Both forms cover every index; EIO must retain its IO
			 * operation even when verification propagates it. */
			detail = (point + i) % 2 == 0 ? &error : NULL;
			prepare(&f, image, directory, stage);
			attempts++;
			status = attempt(&f, stage, fault, point, expected,
			    detail, &hit);
			any_hit |= hit;
			complete = complete && status == FSIMG_OK;
			if (hit && (fault != FAULT_SHORT || f.fired))
				hits++;
			if (hit && (fault != FAULT_SHORT || f.fired))
				injections++;
			/* Clean up unexpected outcomes too. */
			cleanup(&f);
		}
		if (!any_hit)
			break;
		complete = false;
	}
	printf("UFS%u faults stage=%s fault=%s terminal_index=%u hits=%" PRIu64
	    " seconds=%.3f complete=%u\n", version, stages[stage], faults[fault], point,
	    hits, seconds() - start, (unsigned)complete);
	CHECK(fflush(stdout) == 0);
	CHECK(complete);
	CHECK(hits != 0);
}

/* Independent little-endian pointer decoding locates generated structures.
 * Each cutoff leaves a structure incomplete. The shortened size is supplied
 * when the callback I/O is created: it snapshots that size. Opening may
 * succeed with missing bytes; the relevant consumer must reject the range.
 */
static uint64_t
word(const unsigned char *bytes, unsigned width)
{
	uint64_t value = 0;

	for (unsigned i = 0; i < width; i++)
		value |= (uint64_t)bytes[i] << (8 * i);
	return (value);
}

static void
test_truncated_structures(image_t *image, int directory)
{
	unsigned width = version == 2 ? 8 : 4;
	size_t inode_at = (version == 2 ? 168 : 56) * 512;
	unsigned inode_size = version == 2 ? 256 : 128;
	unsigned direct = version == 2 ? 112 : 40;
	const unsigned char *root = image->bytes + inode_at + 2 * inode_size;
	const unsigned char *file = image->bytes + inode_at + 4 * inode_size;
	const truncation_case_t cases[] = {
		{ "superblock", STAGE_OPEN, (version == 2 ? 65536 : 8192) + 1400 },
		{ "group header", STAGE_VERIFY, (version == 2 ? 160 : 48) * 512 + 100 },
		{ "inode block", STAGE_VERIFY, inode_at + 2048 },
		{ "indirect block", STAGE_CONTENT,
		    word(file + direct + 12 * width, width) * 512 + 32 },
		{ "directory block", STAGE_WALK, word(root + direct, width) * 512 + 256 },
		{ "data", STAGE_CONTENT, word(file + direct, width) * 512 + 128 }
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		fixture_t f;
		result_t result;
		fsimg_error_t error;
		fsimg_status_t status;
		size_t saved = image->length;

		truncations++;
		printf("UFS%u truncation=%s cutoff=%zu\n", version,
		    cases[i].name, cases[i].cutoff);
		/* Opening may accept a truncated volume; its consumer must fail. */
		image->length = cases[i].cutoff;
		prepare(&f, image, directory, STAGE_OPEN);
		fsimg_error_clear(&error);
		status = perform(&f, STAGE_OPEN, &result, &error);
		if (status == FSIMG_OK && cases[i].stage != STAGE_OPEN)
			status = perform(&f, cases[i].stage, &result, &error);
		if (status != FSIMG_ECORRUPT || error.status != status) {
			fprintf(stderr, "UFS%u shortened %s: status=%d expected=%d "
			    "message=%s\n", version, cases[i].name, status,
			    FSIMG_ECORRUPT, error.message);
			failures++;
		}
		image->length = saved;
		cleanup(&f);
	}
}

int
main(int argc, char **argv)
{
	image_t image;
	fixture_t f;
	result_t expected[STAGE_COUNT];
	fsimg_stats_t stats, before;
	char path[] = "ufs-faults-XXXXXX";
	int directory, open_descriptors;
	double start = seconds();
	bool selected = false;

	CHECK(argc >= 1 && argc <= 3);
	CHECK(mkdtemp(path) != NULL);
	directory = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	CHECK(directory != -1);
	open_descriptors = fsimg_test_open_descriptors();
	for (version = 1; version <= 2; version++) {
		printf("UFS%u\n", version);
		build_image(&image);
		for (stage_t stage = STAGE_OPEN; stage < STAGE_COUNT; stage++) {
			prepare(&f, &image, directory, stage);
			CHECK(fsimg_ctx_get_stats(f.ctx, &before, NULL) == FSIMG_OK);
			CHECK(perform(&f, stage, &expected[stage], NULL) == FSIMG_OK);
			CHECK(expected[stage].valid);
			CHECK(fsimg_ctx_get_stats(f.ctx, &stats, NULL) == FSIMG_OK);
			CHECK((stats.scratch_peak != 0) == (stage != STAGE_OPEN));
			printf("baseline stage=%s reads=%" PRIu64 " polls=%" PRIu64
			    " scratch_peak=%" PRIu64 "\n", stages[stage], f.reads,
			    f.polls, stats.scratch_peak);
			CHECK(stats.io_calls - before.io_calls >= f.reads);
			if (stage == STAGE_WALK || stage == STAGE_CONTENT) {
				CHECK(expected[stage].entries == FILES + 1);
				CHECK(expected[stage].extra == (version == 2 ? 1 : 0));
			}
			cleanup(&f);
		}
		for (stage_t stage = STAGE_OPEN; stage < STAGE_COUNT; stage++) {
			if (argc > 1 && strcmp(argv[1], stages[stage]) != 0)
				continue;
			for (fault_t fault = FAULT_ALLOC; fault < FAULT_COUNT;
			    fault++) {
				if (argc > 2 && strcmp(argv[2], faults[fault]) != 0)
					continue;
				selected = true;
				if (stage == STAGE_OPEN && fault >= FAULT_SCRATCH_OPEN &&
				    fault <= FAULT_SCRATCH_WRITE)
					continue;
				sweep(&image, directory, stage, fault,
				    &expected[stage]);
			}
		}
		CHECK(selected);
		if (argc == 1)
			test_truncated_structures(&image, directory);
		ufs_gen_free(&image);
	}
	directory_empty(directory);
	CHECK(fsimg_test_open_descriptors() == open_descriptors);
	CHECK(close(directory) == 0);
	CHECK(rmdir(path) == 0);
	printf("UFS faults attempts=%" PRIu64 " injections=%" PRIu64
	    " truncations=%u seconds=%.3f failures=%u\n", attempts, injections,
	    truncations, seconds() - start, failures);

	return (failures == 0 ? 0 : 1);
}
