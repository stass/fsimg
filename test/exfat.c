/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"
#include "force-short.h"

#include <sys/types.h>

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "baseline.h"
#include "exfat.h"
#include "format.h"
#include "fsimg-endian.h"
#include "selection.h"
#include "test.h"
#include "write-exfat.h"

#define IMAGE_BYTES 1048576u
#define HEAP_SECTOR 40u
#define HEAP_CLUSTERS (2048u - HEAP_SECTOR)
#define ROOT_CLUSTER 259u
#define FILE_CLUSTER 260u

typedef enum upcase_scenario {
	UPCASE_VALID,
	UPCASE_LEADING_EMPTY_RUN,
	UPCASE_EXCESS_RUN,
	UPCASE_TRUNCATED_RUN_MARKER,
	UPCASE_BROKEN_MANDATORY_A
} upcase_scenario_t;

typedef struct exfat_fixture {
	fsimg_ctx_t	*ctx;
	fsimg_io_t	*io;
	fsimg_reader_t	*reader;
	unsigned char	*image;
	uint64_t	 length;
	uint64_t	 calls;
	bool		 cancelled;
	uint64_t	 fail_from;	/* image offset failing reads start at; 0 disables */
	uint64_t	 forbid_from;	/* image offset no read may reach; 0 disables */
	int		 scratch;
	char		 directory[64];
} exfat_fixture_t;

static void make_truncated_contiguous_files(exfat_fixture_t *, unsigned);
static void test_truncated_contiguous_work_bound(void);
static void test_truncated_single_contiguous_work_bound(void);
static void truncated_contiguous_file(exfat_fixture_t *, bool);
static void check_truncated_contiguous_file(uint64_t, bool);
static void test_truncated_contiguous_file_read(void);
static void test_truncated_contiguous_file_seek(void);
static void test_truncated_contiguous_file_absent(void);
static void check_truncated_directory_length(bool, bool,
    uint64_t, unsigned, unsigned);
static void test_truncated_contiguous_directory_marker(void);
static void test_truncated_contiguous_directory_no_marker(void);
static void test_truncated_directory_exceeds_declared_length(void);
static void test_truncated_directory_declared_length_survives(void);
static void test_truncated_directory_partial_cluster(void);

static void put16(unsigned char *, uint16_t);
static void put32(unsigned char *, uint32_t);
static void put64(unsigned char *, uint64_t);
static uint32_t rotate_sum(const unsigned char *, size_t, unsigned);
static size_t cluster_offset(unsigned);
static unsigned char *file_set(exfat_fixture_t *);
static void fix_boot(exfat_fixture_t *);
static void fix_set(exfat_fixture_t *);
static void fix_set_at(unsigned char *);
static void put_name(unsigned char *, const char *);
static void make_image(exfat_fixture_t *);
static void compressed_upcase(exfat_fixture_t *, upcase_scenario_t);
static bool cancelled(void *);
static fsimg_status_t image_read(void *, uint64_t, void *, size_t, size_t *,
    fsimg_error_t *);
static fsimg_status_t image_size(void *, uint64_t *, fsimg_error_t *);
static fsimg_status_t image_write(void *, uint64_t, const void *, size_t,
    size_t *, fsimg_error_t *);
static fsimg_status_t image_zero(void *, uint64_t, uint64_t, fsimg_error_t *);
static void fixture_new(exfat_fixture_t *);
static void fixture_free(exfat_fixture_t *);
static const fsimg_entry_t *open_file(exfat_fixture_t *);
static void test_independent(void);
static void test_corruptions(void);
static void test_allocation_profiles(void);
static void test_upcase_profiles(void);
static void test_upcase_load_memory(void);
static void test_allocation_failures(void);
static void test_content_guard(const char *);
static void test_metadata_boundary(const char *);
static void test_benign_entries(bool);
static void test_label_validation(void);
static void test_upcase_work_limit(void);
static void test_writer(void);
static void test_writer_names(void);
static void test_timestamp_fidelity(void);
static void test_optional_timestamp_default(void);
static void test_reproducible(void);
static void test_stream_limits(void);
static void test_sequential_fragments(void);
static void test_extract_zero_tail(void);
static void test_case_overlap_selects_subtree_once(void);
static fsimg_status_t payload_resolve(fsimg_reader_t *, uint64_t,
    fsimg_extent_t *, fsimg_error_t *);
static void payload_hooks(exfat_fixture_t *);
static void test_verify_payload(void);
static void test_verify_payload_failures(void);
static void test_trailing_duplicate_claim(void);
static void test_cross_linked_files_name_shared_clusters(void);
static void test_listing_file_sharing_a_directory_chain_fails_at_second_claim(void);
static void test_salvage_listing_keeps_files_sharing_one_chain(void);
static void test_listing_many_files_naming_one_chain_stops_at_second_claim(void);
static void test_listing_many_contiguous_files_naming_one_range_stops_at_second_claim(void);
static void test_listing_benign_allocations_naming_one_chain_stop_at_second_claim(void);
static void make_shared_listing_files(exfat_fixture_t *, uint32_t, unsigned,
    unsigned, bool);
static void check_listing_claim(const char *, fsimg_status_t,
    const fsimg_error_t *, const char *);
static uint32_t fragment_cluster(unsigned, unsigned);
static void make_fragmented_file(exfat_fixture_t *, unsigned);
static void baseline_zero_tail(void);
static void baseline_fragmented(void);
static void emit_external(const char *);
static void read_external(const char *);
static void emit_seed(const char *);

/* Fixture geometry, bitmaps and checksums are encoded directly. Neither the
 * production planner nor its codecs construct the independent reader oracle.
 */
static void
put16(unsigned char *p, uint16_t value)
{
	p[0] = (unsigned char)value;
	p[1] = (unsigned char)(value / 256);
}

static void
put32(unsigned char *p, uint32_t value)
{
	for (unsigned i = 0; i < 4; i++) {
		p[i] = (unsigned char)value;
		value /= 256;
	}
}

static void
put64(unsigned char *p, uint64_t value)
{
	for (unsigned i = 0; i < 8; i++) {
		p[i] = (unsigned char)value;
		value /= 256;
	}
}

static uint32_t
rotate_sum(const unsigned char *bytes, size_t length, unsigned bits)
{
	uint64_t sum = 0;
	uint64_t mask = bits == 16 ? 65535 : UINT32_MAX;

	for (size_t i = 0; i < length; i++)
		sum = (sum / 2 + (sum % 2) * ((mask + 1) / 2) + bytes[i]) & mask;
	return ((uint32_t)sum);
}

static size_t
cluster_offset(unsigned cluster)
{
	return ((HEAP_SECTOR + cluster - 2) * 512);
}

static unsigned char *
file_set(exfat_fixture_t *f)
{
	return (f->image + cluster_offset(ROOT_CLUSTER) + 96);
}

static void
fix_boot(exfat_fixture_t *f)
{
	unsigned char copy[11 * 512];
	uint32_t checksum;

	bcopy(f->image, copy, sizeof(copy));
	copy[106] = copy[107] = copy[112] = 0;
	/* Excluded bytes do not rotate the sum either. */
	checksum = 0;
	for (size_t i = 0; i < sizeof(copy); i++) {
		if (i == 106 || i == 107 || i == 112)
			continue;
		checksum = checksum / 2 + (checksum % 2) * UINT32_C(0x80000000) + copy[i];
	}
	for (unsigned i = 0; i < 512; i += 4)
		put32(f->image + 11 * 512 + i, checksum);
	bcopy(f->image, f->image + 12 * 512, 12 * 512);
}

static void
fix_set(exfat_fixture_t *f)
{
	fix_set_at(file_set(f));
}

static void
fix_set_at(unsigned char *set)
{
	uint16_t checksum = 0;
	size_t length = ((size_t)set[1] + 1) * 32;

	for (size_t i = 0; i < length; i++) {
		if (i != 2 && i != 3)
			checksum = (uint16_t)(checksum / 2 + (checksum % 2) * 32768 + set[i]);
	}
	put16(set + 2, checksum);
}

/* Fixture file names contain eight ASCII characters. */
static void
put_name(unsigned char *set, const char *name)
{
	unsigned char upper_name[16];

	for (unsigned i = 0; i < 8; i++) {
		put16(set + 66 + i * 2, (uint16_t)name[i]);
		upper_name[i * 2] = (unsigned char)(name[i] >= 'a' && name[i] <= 'z' ?
		    name[i] - 32 : name[i]);
		upper_name[i * 2 + 1] = 0;
	}
	put16(set + 36, (uint16_t)rotate_sum(upper_name, sizeof(upper_name), 16));
}

static void
make_image(exfat_fixture_t *f)
{
	unsigned char *boot, *fat, *bitmap, *upcase, *root, *set;
	uint16_t mapped;

	bzero(f->image, IMAGE_BYTES);
	boot = f->image;
	fat = f->image + 24 * 512;
	bitmap = f->image + cluster_offset(2);
	upcase = f->image + cluster_offset(3);
	root = f->image + cluster_offset(ROOT_CLUSTER);
	set = file_set(f);
	bcopy("\xeb\x76\x90" "EXFAT   ", boot, 11);
	put64(boot + 72, 2048);
	put32(boot + 80, 24);
	put32(boot + 84, 16);
	put32(boot + 88, HEAP_SECTOR);
	put32(boot + 92, HEAP_CLUSTERS);
	put32(boot + 96, ROOT_CLUSTER);
	put16(boot + 104, 0x0100);
	boot[108] = 9;
	boot[110] = 1;
	boot[112] = 255;
	boot[510] = 0x55;
	boot[511] = 0xaa;
	for (unsigned i = 1; i <= 8; i++)
		put32(boot + (i + 1) * 512 - 4, UINT32_C(0xaa550000));
	put32(fat, UINT32_C(0xfffffff8));
	put32(fat + 4, UINT32_MAX);
	put32(fat + 2 * 4, UINT32_MAX);
	for (unsigned i = 3; i < 259; i++)
		put32(fat + i * 4, i == 258 ? UINT32_MAX : i + 1);
	put32(fat + ROOT_CLUSTER * 4, UINT32_MAX);
	put32(fat + FILE_CLUSTER * 4, FILE_CLUSTER + 2);
	put32(fat + (FILE_CLUSTER + 2) * 4, UINT32_MAX);
	for (unsigned i = 2; i <= FILE_CLUSTER + 2; i++) {
		if (i != FILE_CLUSTER + 1)
			bitmap[(i - 2) / 8] |= (unsigned char)(1u << ((i - 2) % 8));
	}
	for (unsigned i = 0; i < 65536; i++) {
		mapped = (uint16_t)(i >= 'a' && i <= 'z' ? i - 32 : i);
		put16(upcase + i * 2, mapped);
	}
	root[0] = 0x81;
	put32(root + 20, 2);
	put64(root + 24, (HEAP_CLUSTERS + 7) / 8);
	root[32] = 0x82;
	put32(root + 36, rotate_sum(upcase, 131072, 32));
	put32(root + 52, 3);
	put64(root + 56, 131072);
	root[64] = 0x83;
	root[65] = 4;
	for (unsigned i = 0; i < 4; i++)
		put16(root + 66 + i * 2, (uint16_t)"TEST"[i]);
	set[0] = 0x85;
	set[1] = 2;
	put16(set + 4, 32);
	for (unsigned i = 0; i < 3; i++) {
		put32(set + 8 + i * 4, UINT32_C(0x00210000));
		set[22 + i] = 0x80;
	}
	set[32] = 0xc0;
	set[33] = 1;
	set[35] = 8;
	put64(set + 40, 513);
	put32(set + 52, FILE_CLUSTER);
	put64(set + 56, 1024);
	set[64] = 0xc1;
	put_name(set, "Data.bin");
	fix_set(f);
	fix_boot(f);
	for (unsigned i = 0; i < 512; i++)
		f->image[cluster_offset(FILE_CLUSTER) + i] = (unsigned char)(i * 37);
	memset(f->image + cluster_offset(FILE_CLUSTER + 2), 0xa5, 512);
	f->image[cluster_offset(FILE_CLUSTER + 2)] = 0x7b;
}

static bool
cancelled(void *argument)
{
	return (((exfat_fixture_t *)argument)->cancelled);
}

static fsimg_status_t
image_read(void *argument, uint64_t offset, void *buffer, size_t length,
    size_t *transferred, fsimg_error_t *error)
{
	exfat_fixture_t *f = argument;

	f->calls++;
	CHECK(fsimg_range_fits(offset, length, f->length));
	CHECK(f->forbid_from == 0 || offset + length <= f->forbid_from);
	if (f->fail_from != 0 && offset >= f->fail_from) {
		length = length > 7 ? 7 : length;
		bcopy(f->image + offset, buffer, length);
		*transferred = length;
		return (fsimg_error_set(error, FSIMG_EIO, EIO,
		    FSIMG_OP_IO, "injected partial exFAT payload read"));
	}
	bcopy(f->image + offset, buffer, length);
	*transferred = length;
	return (FSIMG_OK);
}

static fsimg_status_t
image_size(void *argument, uint64_t *size, fsimg_error_t *error FSIMG_UNUSED)
{
	*size = ((exfat_fixture_t *)argument)->length;
	return (FSIMG_OK);
}

static fsimg_status_t
image_write(void *argument, uint64_t offset, const void *buffer, size_t length,
    size_t *transferred, fsimg_error_t *error FSIMG_UNUSED)
{
	exfat_fixture_t *f = argument;

	CHECK(fsimg_range_fits(offset, length, f->length));
	bcopy(buffer, f->image + offset, length);
	*transferred = length;
	return (FSIMG_OK);
}

static fsimg_status_t
image_zero(void *argument, uint64_t offset, uint64_t length,
    fsimg_error_t *error FSIMG_UNUSED)
{
	exfat_fixture_t *f = argument;

	CHECK(fsimg_range_fits(offset, length, f->length));
	bzero(f->image + offset, (size_t)length);
	return (FSIMG_OK);
}

static void
fixture_new(exfat_fixture_t *f)
{
	fsimg_options_t options;
	fsimg_io_ops_t ops;

	bzero(f, sizeof(*f));
	f->length = IMAGE_BYTES;
	f->image = malloc(IMAGE_BYTES);
	CHECK(f->image != NULL);
	strcpy(f->directory, "/tmp/fsimg-exfat-XXXXXX");
	CHECK(mkdtemp(f->directory) != NULL);
	f->scratch = open(f->directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	CHECK(f->scratch != -1);
	fsimg_options_init(&options);
	options.memory_bytes = 16 * 1024 * 1024;
	options.scratch_directory_fd = f->scratch;
	options.cancelled = cancelled;
	options.cancel_argument = f;
	CHECK(fsimg_ctx_new(&options, &f->ctx, NULL) == FSIMG_OK);
	fsimg_io_ops_init(&ops);
	ops.read_at = image_read;
	ops.write_at = image_write;
	ops.get_size = image_size;
	ops.zero_range = image_zero;
	CHECK(fsimg_io_from_callbacks(f->ctx, &ops, f, &f->io, NULL) == FSIMG_OK);
	make_image(f);
}

static void
fixture_free(exfat_fixture_t *f)
{
	fsimg_stats_t stats;

	f->cancelled = false;
	fsimg_reader_free(f->reader);
	fsimg_io_free(f->io);
	CHECK(fsimg_ctx_get_stats(f->ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.scratch_bytes == 0 && stats.descriptors == 1);
	fsimg_ctx_free(f->ctx);
	CHECK(close(f->scratch) == 0);
	CHECK(rmdir(f->directory) == 0);
	free(f->image);
}

/* Open the reader and return its first entry, which must be Data.bin. */
static const fsimg_entry_t *
open_file(exfat_fixture_t *f)
{
	const fsimg_entry_t *entry;
	fsimg_error_t error;
	fsimg_status_t status;

	status = fsimg_reader_open(f->ctx, f->io, NULL, &f->reader, &error);
	if (status != FSIMG_OK)
		fprintf(stderr, "exFAT open: %d %s\n", status, error.message);
	CHECK(status == FSIMG_OK);
	status = fsimg_reader_next(f->reader, &entry, &error);
	if (status != FSIMG_OK)
		fprintf(stderr, "exFAT next: %d %s\n", status, error.message);
	CHECK(status == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Data.bin") == 0);
	return (entry);
}

/* A directory with no allocation is valid and empty. It must not be
 * mistaken for the root, whose index is the one preparation already holds.
 */
static void
test_empty_directory(void)
{
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_error_t error;
	unsigned char *set;
	fsimg_status_t status;

	fixture_new(&f);
	set = file_set(&f);
	put16(set + 4, 0x10);
	set[33] = 1;
	put64(set + 40, 0);
	put32(set + 52, 0);
	put64(set + 56, 0);
	fix_set(&f);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(entry->kind == FSIMG_ENTRY_DIRECTORY && strcmp(entry->path, "/Data.bin") == 0);
	status = fsimg_reader_next(f.reader, &entry, &error);
	if (status != FSIMG_DONE)
		fprintf(stderr, "empty directory: %d %s\n", status, error.message);
	CHECK(status == FSIMG_DONE);
	fixture_free(&f);
}

static void
test_independent(void)
{
	exfat_fixture_t f;
	fsimg_read_options_t options;
	fsimg_volume_info_t info;
	fsimg_verify_report_t report;
	fsimg_range_t range;
	const fsimg_entry_t *entry;
	unsigned char bytes[1024];
	size_t count;
	uint64_t calls;
	bool matches;

	fixture_new(&f);
	open_file(&f);
	CHECK(fsimg_reader_get_info(f.reader, &info, NULL) == FSIMG_OK);
	CHECK(info.time_basis == FSIMG_TIME_PER_TIMESTAMP);
	CHECK(strcmp(info.label, "TEST") == 0 && info.allocation_units == HEAP_CLUSTERS);
	CHECK(fsimg_reader_match_name(f.reader, "data.BIN", &matches, NULL) == FSIMG_OK && matches);
	CHECK(fsimg_reader_read_at(f.reader, 0, bytes, sizeof(bytes), &count, NULL) == FSIMG_OK);
	CHECK(count == sizeof(bytes));
	for (unsigned i = 0; i < 512; i++)
		CHECK(bytes[i] == (unsigned char)(i * 37));
	CHECK(bytes[512] == 0x7b);
	for (unsigned i = 513; i < 1024; i++)
		CHECK(bytes[i] == 0);
	CHECK(fsimg_reader_next_range(f.reader, 0, &range, NULL) == FSIMG_OK);
	CHECK(range.kind == FSIMG_RANGE_DATA && range.length == 513);
	calls = f.calls;
	CHECK(fsimg_reader_next_range(f.reader, 513, &range, NULL) == FSIMG_OK);
	CHECK(range.kind == FSIMG_RANGE_ZERO && range.length == 511 && f.calls == calls);
	CHECK(fsimg_reader_read_at(f.reader, 900, bytes, 10, &count, NULL) == FSIMG_OK);
	CHECK(count == 10 && f.calls == calls);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_DONE);
	fsimg_reader_free(f.reader);
	f.reader = NULL;
	/* A forced decoder runs only its own probe and never falls back. */
	fsimg_read_options_init(&options);
	options.format = "fat32";
	CHECK(fsimg_reader_open(f.ctx, f.io, &options, &f.reader, NULL) == FSIMG_EFORMAT);
	CHECK(f.reader == NULL);
	options.format = "exfat";
	CHECK(fsimg_reader_open(f.ctx, f.io, &options, &f.reader, NULL) == FSIMG_OK);
	fsimg_reader_free(f.reader);
	f.reader = NULL;
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	CHECK(fsimg_verify(f.reader, FSIMG_VERIFY_PAYLOAD, &report, NULL) == FSIMG_OK);
	CHECK(report.complete && report.files == 1 && report.directories == 1);
	CHECK(report.payload_bytes_read == 513 && report.logical_bytes == 1024);
	CHECK(report.allocated_clusters == 260 && report.free_clusters == HEAP_CLUSTERS - 260);
	fixture_free(&f);
}

static void
test_content_guard(const char *mode)
{
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	unsigned char bytes[1024], byte;
	fsimg_range_t range;
	fsimg_status_t status;
	uint64_t calls;
	size_t count;
	int fd, read_fd;

	fixture_new(&f);
	if (strcmp(mode, "changed") == 0 || strcmp(mode, "changed-range") == 0) {
		fd = openat(f.scratch, "image", O_CREAT | O_EXCL | O_RDWR, 0600);
		CHECK(fd != -1 && write(fd, f.image, IMAGE_BYTES) == IMAGE_BYTES);
		read_fd = openat(f.scratch, "image", O_RDONLY | O_CLOEXEC);
		CHECK(read_fd != -1);
		fsimg_io_free(f.io);
		CHECK(fsimg_io_from_fd(f.ctx, read_fd, FSIMG_IO_READ, &f.io, NULL) == FSIMG_OK);
		CHECK(close(read_fd) == 0);
		open_file(&f);
		/* A size change makes the identity mismatch independent of clock ticks. */
		CHECK(ftruncate(fd, IMAGE_BYTES + 1) == 0);
		if (strcmp(mode, "changed-range") == 0)
			status = fsimg_reader_next_range(f.reader, 900, &range, NULL);
		else
			status = fsimg_reader_read_at(f.reader, 900, &byte, 1, &count, NULL);
		CHECK(status == FSIMG_ESOURCE_CHANGED);
		CHECK(close(fd) == 0 && unlinkat(f.scratch, "image", 0) == 0);
	} else {
		open_file(&f);
		if (strcmp(mode, "partial") == 0) {
			f.fail_from = cluster_offset(FILE_CLUSTER);
			status = fsimg_reader_read_at(f.reader, 0, bytes, sizeof(bytes), &count, NULL);
			CHECK(status == FSIMG_EIO && count == 7);
		} else if (strcmp(mode, "partial-fragment") == 0) {
			/* The first fragment completes; the second fails after its
			 * one initialized byte, so the zero tail is never confirmed.
			 */
			f.fail_from = cluster_offset(FILE_CLUSTER + 2);
			status = fsimg_reader_read_at(f.reader, 0, bytes, sizeof(bytes), &count, NULL);
			CHECK(status == FSIMG_EIO && count == 513);
			for (unsigned i = 0; i < 512; i++)
				CHECK(bytes[i] == (unsigned char)(i * 37));
			CHECK(bytes[512] == 0x7b);
		} else if (strcmp(mode, "zero-tail") == 0) {
			/* One read crosses the fragment and initialized boundaries;
			 * no physical read reaches past the one initialized byte of
			 * the second fragment, whose poisoned tail reads as zeros.
			 */
			f.forbid_from = cluster_offset(FILE_CLUSTER + 2) + 1;
			status = fsimg_reader_read_at(f.reader, 0, bytes, sizeof(bytes), &count, NULL);
			CHECK(status == FSIMG_OK && count == sizeof(bytes));
			CHECK(bytes[511] == (unsigned char)(511 * 37) && bytes[512] == 0x7b);
			for (unsigned i = 513; i < sizeof(bytes); i++)
				CHECK(bytes[i] == 0);
		} else if (strcmp(mode, "eof") == 0) {
			CHECK(fsimg_reader_read_at(f.reader, 0, NULL, 0, &count, NULL) == FSIMG_OK);
			CHECK(count == 0);
			CHECK(fsimg_reader_read_at(f.reader, 1024, bytes, 8, &count, NULL) == FSIMG_OK);
			CHECK(count == 0);
			CHECK(fsimg_reader_next_range(f.reader, 1024, &range, NULL) == FSIMG_DONE);
			CHECK(fsimg_reader_read_at(f.reader, 1025, bytes, 1, &count, NULL) == FSIMG_EINVAL);
			CHECK(fsimg_reader_read_at(f.reader, 1000, bytes, 100, &count, NULL) == FSIMG_OK);
			CHECK(count == 24);
		} else if (strcmp(mode, "domain") == 0) {
			/* Delivery reads nothing outside the content domain, even
			 * when the driver resolves an extent there.
			 */
			f.reader->content_domain.length = cluster_offset(FILE_CLUSTER) -
			    f.reader->content_domain.offset;
			calls = f.calls;
			status = fsimg_reader_read_at(f.reader, 0, bytes, 1, &count, NULL);
			CHECK(status == FSIMG_ESTATE && count == 0 && f.calls == calls);
			CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_ESTATE);
		} else if (strcmp(mode, "work") == 0) {
			f.ctx->options.max_work = f.reader->session.progress.work;
			status = fsimg_reader_read_at(f.reader, 900, &byte, 1, &count, NULL);
			CHECK(status == FSIMG_ELIMIT && count == 0);
		} else {
			f.cancelled = true;
			if (strcmp(mode, "cancel-range") == 0)
				status = fsimg_reader_next_range(f.reader, 900, &range, NULL);
			else
				status = fsimg_reader_read_at(f.reader, 900, &byte, 1, &count, NULL);
			CHECK(status == FSIMG_ECANCELLED);
		}
	}
	fixture_free(&f);
}

static void
test_metadata_boundary(const char *mode)
{
	exfat_fixture_t f;
	unsigned char metadata[64], *root;
	const fsimg_entry_t *entry;
	fsimg_status_t status;

	fixture_new(&f);
	root = f.image + cluster_offset(ROOT_CLUSTER);
	if (strcmp(mode, "after-end") == 0) {
		bcopy(root, metadata, 64);
		bzero(root, 512);
		bcopy(metadata, root + 32, 64);
		status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL);
	} else if (strcmp(mode, "inside-set") == 0) {
		bcopy(root, metadata, 64);
		bzero(root, 512);
		root[0] = 0x85;
		root[1] = 2;
		bcopy(metadata, root + 32, 64);
		status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL);
	} else if (strcmp(mode, "revision-zero") == 0 ||
	    strcmp(mode, "revision-large") == 0) {
		put16(f.image + 104, strcmp(mode, "revision-zero") == 0 ? 0 : 0x6400);
		fix_boot(&f);
		status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL);
	} else {
		file_set(&f)[22] = 1;
		fix_set(&f);
		CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
		status = fsimg_reader_next(f.reader, &entry, NULL);
	}
	CHECK(status == FSIMG_ECORRUPT);
	fixture_free(&f);
}

static void
test_benign_entries(bool critical)
{
	exfat_fixture_t f;
	unsigned char *set, *bitmap;
	uint16_t sum;
	const fsimg_entry_t *entry;
	fsimg_verify_report_t report;
	fsimg_status_t status;

	fixture_new(&f);
	set = file_set(&f) + 96;
	set[0] = 0xa4;
	set[1] = 1;
	put16(set + 4, 1);
	put32(set + 20, FILE_CLUSTER + 1);
	put64(set + 24, 512);
	set[32] = critical ? 0xc2 : 0xe0;
	sum = 0;
	for (unsigned i = 0; i < 64; i++) {
		if (i != 2 && i != 3)
			sum = (uint16_t)(sum / 2 + (sum % 2) * 32768 + set[i]);
	}
	put16(set + 2, sum);
	put32(f.image + 24 * 512 + (FILE_CLUSTER + 1) * 4, UINT32_MAX);
	bitmap = f.image + cluster_offset(2);
	bitmap[(FILE_CLUSTER - 1) / 8] |=
	    (unsigned char)(1u << ((FILE_CLUSTER - 1) % 8));
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	status = fsimg_reader_next(f.reader, &entry, NULL);
	if (critical) {
		CHECK(status == FSIMG_EUNSUPPORTED && entry == NULL);
	} else {
		CHECK(status == FSIMG_OK);
		fsimg_reader_free(f.reader);
		f.reader = NULL;
		CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
		CHECK(fsimg_verify(f.reader, 0, &report, NULL) == FSIMG_OK);
		CHECK(report.complete && report.allocated_clusters == 261);
	}
	fixture_free(&f);
}

static void
test_label_validation(void)
{
	static const uint16_t invalid[] = {
		0, 1, 31, '"', '*', '/', ':', '<', '>', '?', '\\', '|'
	};
	exfat_fixture_t f;
	fsimg_write_options_t options;
	fsimg_writer_t *writer;
	char label[2];
	fsimg_status_t status;

	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		fixture_new(&f);
		put16(f.image + cluster_offset(ROOT_CLUSTER) + 66, invalid[i]);
		status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL);
		if (status != FSIMG_ECORRUPT)
			fprintf(stderr, "invalid label unit=%u status=%d\n", invalid[i], status);
		CHECK(status == FSIMG_ECORRUPT);
		if (invalid[i] != 0) {
			label[0] = (char)invalid[i];
			label[1] = '\0';
			fsimg_write_options_init(&options);
			options.label = label;
			CHECK(fsimg_writer_new(f.ctx, "exfat", &options, &writer, NULL) == FSIMG_EINVAL);
			CHECK(writer == NULL);
		}
		fixture_free(&f);
	}	/* Eleven three-byte BMP characters fit the 33-byte UTF-8 bound. */
	static const struct {
		const char *name;
		const char *label;
		fsimg_status_t expected;
	} rows[] = {
		{ "11 ASCII label units", "abcdefghijk", FSIMG_OK },
		{ "33 UTF-8 label bytes",
		    "\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80"
		    "\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80"
		    "\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80"
		    "\xe4\xb8\x80\xe4\xb8\x80", FSIMG_OK },
		{ "34 UTF-8 label bytes",
		    "\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80"
		    "\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80"
		    "\xe4\xb8\x80\xe4\xb8\x80\xe4\xb8\x80"
		    "\xe4\xb8\x80\xe4\xb8\x80x", FSIMG_EINVAL }
	};
	for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		fixture_new(&f);
		fsimg_write_options_init(&options);
		options.label = rows[i].label;
		status = fsimg_writer_new(f.ctx, "exfat", &options, &writer, NULL);
		if (status != rows[i].expected)
			fprintf(stderr, "%s: expected %d, got %d\n",
			    rows[i].name, rows[i].expected, status);
		CHECK(status == rows[i].expected);
		fsimg_writer_free(writer);
		fixture_free(&f);
	}

}

static void
test_upcase_work_limit(void)
{
	exfat_fixture_t f;
	fsimg_error_t error;
	fsimg_status_t status;

	for (unsigned compact = 0; compact < 2; compact++) {
		fixture_new(&f);
		if (compact != 0)
			compressed_upcase(&f, UPCASE_VALID);
		/* Raw words exceed this budget directly. The compact table's words
		 * fit, but expanding its 65,510 identity mappings must not fit.
		 */
		f.ctx->options.max_work = 5000;
		status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, &error);
		CHECK(status == FSIMG_ELIMIT && error.resource == FSIMG_RESOURCE_WORK);
		fixture_free(&f);
	}
}

static void
test_corruptions(void)
{
	exfat_fixture_t f;
	fsimg_verify_report_t report;
	const fsimg_entry_t *entry;
	fsimg_status_t status;
	unsigned char *set;

	for (unsigned scenario = 0; scenario < 14; scenario++) {
		fixture_new(&f);
		set = file_set(&f);
		switch (scenario) {
		case 0: f.image[120] ^= 1; break;
		case 1: f.image[12 * 512 + 120] ^= 1; break;
		case 2: set[66] ^= 1; break;
		case 3: set[36] ^= 1; fix_set(&f); break;
		case 4: put64(set + 40, 1025); fix_set(&f); break;
		case 5: put32(set + 52, HEAP_CLUSTERS + 2); fix_set(&f); break;
		case 6: set[33] = 3; put64(set + 56, UINT64_MAX); fix_set(&f); break;
		case 7: put32(f.image + 24 * 512 + FILE_CLUSTER * 4, FILE_CLUSTER); break;
		case 8: f.image[cluster_offset(2) + (FILE_CLUSTER - 2) / 8] &=
		    (unsigned char)~(1u << ((FILE_CLUSTER - 2) % 8)); break;
		case 9: f.image[cluster_offset(3) + 'a' * 2] ^= 1; break;
		case 10: f.image[110] = 2; fix_boot(&f); break;
		case 11: set[64] = 0xc2; fix_set(&f); break;
		case 12: set[96] = 0x85; break;
		case 13: f.image[cluster_offset(2) + 70] |= 1; break;
		}
		status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL);
		if (status == FSIMG_OK)
			status = fsimg_reader_next(f.reader, &entry, NULL);
		if (status == FSIMG_OK && scenario == 13) {
			fsimg_reader_free(f.reader);
			f.reader = NULL;
			CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
			status = fsimg_verify(f.reader, 0, &report, NULL);
		}
		if (status != (scenario == 10 ? FSIMG_EUNSUPPORTED : FSIMG_ECORRUPT))
			fprintf(stderr, "corruption scenario=%u status=%d\n", scenario, status);
		CHECK(status == (scenario == 10 ? FSIMG_EUNSUPPORTED : FSIMG_ECORRUPT));
		fixture_free(&f);
	}
}

static void
test_allocation_profiles(void)
{
	exfat_fixture_t f;
	fsimg_verify_report_t report;
	const fsimg_entry_t *entry;
	unsigned char *set, *fat, *bitmap, *root;
	uint64_t expected_allocated;
	bool matches;

	for (unsigned scenario = 0; scenario < 7; scenario++) {
		fixture_new(&f);
		set = file_set(&f);
		fat = f.image + 24 * 512;
		bitmap = f.image + cluster_offset(2);
		root = f.image + cluster_offset(ROOT_CLUSTER);
		expected_allocated = 260;
		switch (scenario) {
		case 0:
			/* Extra chained allocation remains owned beyond a short file. */
			put64(set + 40, 1);
			put64(set + 56, 1);
			fix_set(&f);
			break;
		case 1:
			put64(set + 40, 0);
			put64(set + 56, 0);
			fix_set(&f);
			break;
		case 2:
			/* NoFatChain entries must ignore even bad/reserved FAT values. */
			set[33] = 3;
			put32(fat + FILE_CLUSTER * 4, UINT32_C(0xfffffff7));
			put32(fat + (FILE_CLUSTER + 1) * 4, 1);
			bitmap[(FILE_CLUSTER - 1) / 8] |=
			    (unsigned char)(1u << ((FILE_CLUSTER - 1) % 8));
			bitmap[FILE_CLUSTER / 8] &=
			    (unsigned char)~(1u << (FILE_CLUSTER % 8));
			fix_set(&f);
			break;
		case 3:
			put64(root + 24, 512);
			break;
		case 4:
			/* A fragmented bitmap includes trailing reserved bytes. */
			put64(root + 24, 1024);
			put32(fat + 2 * 4, FILE_CLUSTER + 1);
			put32(fat + (FILE_CLUSTER + 1) * 4, UINT32_MAX);
			bitmap[(FILE_CLUSTER - 1) / 8] |=
			    (unsigned char)(1u << ((FILE_CLUSTER - 1) % 8));
			expected_allocated++;
			break;
		case 5:
			/* Replace one upcase cluster without changing logical table bytes. */
			bcopy(f.image + cluster_offset(100),
			    f.image + cluster_offset(FILE_CLUSTER + 1), 512);
			put32(fat + 99 * 4, FILE_CLUSTER + 1);
			put32(fat + (FILE_CLUSTER + 1) * 4, 101);
			bitmap[(100 - 2) / 8] &= (unsigned char)~(1u << ((100 - 2) % 8));
			bitmap[(FILE_CLUSTER - 1) / 8] |=
			    (unsigned char)(1u << ((FILE_CLUSTER - 1) % 8));
			break;
		case 6:
			/* A legal custom table, rather than host Unicode, controls lookup. */
			put16(f.image + cluster_offset(3) + 0xe9 * 2, 'D');
			put32(root + 36, rotate_sum(f.image + cluster_offset(3), 131072, 32));
			put16(set + 66, 0xe9);
			fix_set(&f);
			break;
		}
		CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
		CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
		if (scenario == 6) {
			CHECK(strcmp(entry->path, "/\xc3\xa9" "ata.bin") == 0);
			CHECK(fsimg_reader_match_name(f.reader, "DATA.BIN", &matches, NULL) == FSIMG_OK);
			CHECK(matches);
		}
		fsimg_reader_free(f.reader);
		f.reader = NULL;
		CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
		CHECK(fsimg_verify(f.reader, 0, &report, NULL) == FSIMG_OK && report.complete);
		CHECK(report.allocated_clusters == expected_allocated);
		fixture_free(&f);
	}
}

static void
compressed_upcase(exfat_fixture_t *f, upcase_scenario_t scenario)
{
	unsigned char *table, *root, *bitmap, *fat;
	size_t offset;

	table = f->image + cluster_offset(3);
	root = f->image + cluster_offset(ROOT_CLUSTER);
	bitmap = f->image + cluster_offset(2);
	fat = f->image + 24 * 512;
	offset = 0;
	if (scenario == UPCASE_LEADING_EMPTY_RUN) {
		put16(table, 0xffff);
		put16(table + 2, 0);
		offset = 4;
	}
	/* Two identity runs and 26 ASCII mappings need only 60 bytes. */
	put16(table + offset, 0xffff);
	put16(table + offset + 2, 'a');
	offset += 4;
	for (unsigned i = 'a'; i <= 'z'; i++) {
		put16(table + offset, (uint16_t)(i - 32));
		offset += 2;
	}
	put16(table + offset, 0xffff);
	put16(table + offset + 2,
	    scenario == UPCASE_EXCESS_RUN ? 65535 : 65536 - 'z' - 1);
	offset += 4;
	if (scenario == UPCASE_TRUNCATED_RUN_MARKER)
		offset -= 2;
	if (scenario == UPCASE_BROKEN_MANDATORY_A)
		put16(table + 4, 'a');
	put32(root + 36, rotate_sum(table, offset, 32));
	put64(root + 56, offset);
	put32(fat + 3 * 4, UINT32_MAX);
	for (unsigned cluster = 4; cluster < ROOT_CLUSTER; cluster++)
		bitmap[(cluster - 2) / 8] &=
		    (unsigned char)~(1u << ((cluster - 2) % 8));
}

static void
test_upcase_profiles(void)
{
	/* NULL identifies a valid profile; corrupt profiles name their error. */
	const char *const messages[] = {
		[UPCASE_VALID] = NULL,
		[UPCASE_LEADING_EMPTY_RUN] = NULL,
		[UPCASE_EXCESS_RUN] = "invalid exFAT upcase identity run",
		[UPCASE_TRUNCATED_RUN_MARKER] =
		    "incomplete exFAT upcase table or checksum mismatch",
		[UPCASE_BROKEN_MANDATORY_A] =
		    "invalid mandatory exFAT upcase mapping"
	};
	exfat_fixture_t f;
	fsimg_error_t error;
	fsimg_verify_report_t report;
	fsimg_status_t status;

	for (unsigned scenario = 0;
	    scenario < sizeof(messages) / sizeof(messages[0]); scenario++) {
		fixture_new(&f);
		compressed_upcase(&f, scenario);
		status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, &error);
		if (messages[scenario] == NULL) {
			CHECK(status == FSIMG_OK);
			CHECK(fsimg_verify(f.reader, 0, &report, NULL) == FSIMG_OK);
			CHECK(report.allocated_clusters == 5);
		} else {
			CHECK(status == FSIMG_ECORRUPT);
			if (strcmp(error.message, messages[scenario]) != 0)
				fprintf(stderr, "upcase scenario %u: %s; want %s\n",
				    scenario, error.message, messages[scenario]);
			CHECK(strcmp(error.message, messages[scenario]) == 0);
		}
		fixture_free(&f);
	}
}

static void
test_upcase_load_memory(void)
{
	exfat_fixture_t f;
	fsimg_stats_t stats;
	unsigned char *table, *root, *bitmap, *fat;
	uint64_t transient;
	const fsimg_entry_t *entry;

	fixture_new(&f);
	table = f.image + cluster_offset(3);
	root = f.image + cluster_offset(ROOT_CLUSTER);
	bitmap = f.image + cluster_offset(2);
	fat = f.image + 24 * 512;
	/* A literal prefix and an identity tail give the standard table's
	 * 5836-byte encoded size while preserving the fixture's ASCII fold.
	 */
	put16(table + 5832, 0xffff);
	put16(table + 5834, 65536 - 2916);
	put32(root + 36, rotate_sum(table, 5836, 32));
	put64(root + 56, 5836);
	put32(fat + 14 * 4, UINT32_MAX);
	for (unsigned cluster = 15; cluster < ROOT_CLUSTER; cluster++)
		bitmap[(cluster - 2) / 8] &=
		    (unsigned char)~(1u << ((cluster - 2) % 8));

	/* Open allocates the path after freeing the load buffer. A 1 KiB path
	 * keeps that retained allocation from hiding a 64 KiB transient.
	 */
	f.ctx->options.max_path_bytes = 1024;
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) ==
	    FSIMG_OK);
	CHECK(fsimg_ctx_get_stats(f.ctx, &stats, NULL) == FSIMG_OK);
	transient = stats.memory_peak - stats.memory_bytes;
	/* Metadata discovery precedes the retained 128 KiB mapping. The
	 * 16 KiB bound allows the small table and accounting overhead, but
	 * excludes a 64 KiB load buffer above the same retained state.
	 */
	if (transient >= 16384)
		fprintf(stderr, "compressed upcase: peak=%" PRIu64
		    " retained=%" PRIu64 " transient=%" PRIu64
		    "; want <16384\n",
		    stats.memory_peak, stats.memory_bytes, transient);
	CHECK(transient < 16384);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Data.bin") == 0);
	fixture_free(&f);
}

static void
test_allocation_failures(void)
{
	exfat_fixture_t f;
	fsimg_verify_report_t report;
	fsimg_status_t status;
	unsigned failures = 0, successes = 0;

	/* Injection spans opening, directory streams, extent indexes and verification
	 * sorting. Every failure must release format state before the next session.
	 */
	for (unsigned attempt = 1; attempt < 100; attempt++) {
		fixture_new(&f);
		fsimg_test_fail_alloc_after(f.ctx, attempt);
		status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL);
		if (status == FSIMG_OK)
			status = fsimg_verify(f.reader, FSIMG_VERIFY_PAYLOAD, &report, NULL);
		CHECK(status == FSIMG_OK || status == FSIMG_ENOMEM);
		if (status == FSIMG_ENOMEM)
			failures++;
		else
			successes++;
		fsimg_test_fail_alloc_after(f.ctx, 0);
		fixture_free(&f);
	}
	CHECK(failures > 10 && successes > 0);
}

static void
test_writer(void)
{
	exfat_fixture_t f;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };
	fsimg_entry_t source = { .path = "/empty", .kind = FSIMG_ENTRY_FILE };
	const fsimg_entry_t *entry;
	const fsimg_plan_t *plan;
	fsimg_plan_info_t info;
	fsimg_verify_report_t report;
	fsimg_error_t error;
	fsimg_status_t status;
	unsigned entries;

	fixture_new(&f);
	fsimg_write_options_init(&options);
	options.volume_bytes = IMAGE_BYTES;
	options.flags |= FSIMG_WRITE_REPRODUCIBLE;
	options.label = "R\xc3\xa9sum\xc3\xa9";
	CHECK(fsimg_writer_new(f.ctx, "exfat", &options, &writer, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_add(writer, &source, &zero, NULL) == FSIMG_OK);
	source = (fsimg_entry_t){ .path = "/Directory", .kind = FSIMG_ENTRY_DIRECTORY };
	CHECK(fsimg_writer_add(writer, &source, NULL, NULL) == FSIMG_OK);
	source = (fsimg_entry_t){ .path = "/Directory/Zero \xf0\x9f\x8c\x8d.bin",
	    .kind = FSIMG_ENTRY_FILE, .size = 100003 };
	CHECK(fsimg_writer_add(writer, &source, &zero, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
	CHECK(fsimg_plan_get_info(plan, &info, NULL) == FSIMG_OK);
	CHECK(info.root_entries == 0);
	CHECK(info.payload_bytes == 100003 && info.initialized_bytes == 0 && info.entries == 3);
	status = fsimg_writer_emit(writer, f.io, &error);
	if (status != FSIMG_OK)
		fprintf(stderr, "writer emit: %d %s\n", status, error.message);
	CHECK(status == FSIMG_OK);
	{
		const exfat_geometry_t *geometry = &((const exfat_plan_t *)plan)->geometry;
		const unsigned char *root = f.image + geometry->heap_offset +
		    (uint64_t)(geometry->root_cluster - 2) * geometry->cluster_bytes;

		/* Compact identity runs keep the complete mapping interoperable with
		 * independent checkers that accept a 16-bit encoded byte count.
		 */
		CHECK(fsimg_load_le64(root + 56) < 65536);
	}
	fsimg_writer_free(writer);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	entries = 0;
	while ((status = fsimg_reader_next(f.reader, &entry, &error)) == FSIMG_OK)
		entries++;
	if (status != FSIMG_DONE)
		fprintf(stderr, "writer reread: %d %s\n", status, error.message);
	CHECK(status == FSIMG_DONE && entries == 3);
	fsimg_reader_free(f.reader);
	f.reader = NULL;
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	CHECK(fsimg_verify(f.reader, FSIMG_VERIFY_PAYLOAD, &report, &error) == FSIMG_OK);
	CHECK(report.complete && report.files == 2 && report.directories == 2);
	fixture_free(&f);
}

static void
test_writer_names(void)
{
	exfat_fixture_t f;
	fsimg_writer_t *writer;
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };
	fsimg_entry_t entry = { .path = "/Case", .kind = FSIMG_ENTRY_FILE };
	const fsimg_plan_t *plan;

	fixture_new(&f);
	CHECK(fsimg_writer_new(f.ctx, "exfat", NULL, &writer, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_add(writer, &entry, &zero, NULL) == FSIMG_OK);
	entry.path = "/cASE";
	CHECK(fsimg_writer_add(writer, &entry, &zero, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_EINVAL);
	fsimg_writer_free(writer);
	fixture_free(&f);
}

static void
test_timestamp_fidelity(void)
{
	exfat_fixture_t f;
	fsimg_writer_t *writer;
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };
	fsimg_entry_t source;
	const fsimg_entry_t *entry;
	const fsimg_plan_t *plan;
	fsimg_plan_info_t info;
	fsimg_error_t error;

	fixture_new(&f);
	source = (fsimg_entry_t){ .path = "/times", .kind = FSIMG_ENTRY_FILE };
	source.metadata.valid = FSIMG_META_CREATED | FSIMG_META_MODIFIED | FSIMG_META_ACCESSED;
	source.metadata.required = source.metadata.valid;
	source.metadata.created = (fsimg_timestamp_t){ .seconds = 315529200,
	    .basis = FSIMG_TIME_OFFSET, .offset_minutes = 60, .precision_ns = 10000000 };
	source.metadata.modified = (fsimg_timestamp_t){ .seconds = 315532801,
	    .basis = FSIMG_TIME_WALL, .nanoseconds = 10000000, .precision_ns = 10000000 };
	source.metadata.accessed = (fsimg_timestamp_t){ .seconds = 315532802,
	    .basis = FSIMG_TIME_UTC, .precision_ns = 2000000000 };
	CHECK(fsimg_writer_new(f.ctx, "exfat", NULL, &writer, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_add(writer, &source, &zero, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_emit(writer, f.io, NULL) == FSIMG_OK);
	fsimg_writer_free(writer);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(entry->metadata.created.seconds == source.metadata.created.seconds);
	CHECK(entry->metadata.created.basis == FSIMG_TIME_OFFSET);
	CHECK(entry->metadata.created.offset_minutes == 60);
	CHECK(entry->metadata.modified.seconds == source.metadata.modified.seconds);
	CHECK(entry->metadata.modified.nanoseconds == 10000000);
	CHECK(entry->metadata.modified.basis == FSIMG_TIME_WALL);
	CHECK(entry->metadata.accessed.seconds == source.metadata.accessed.seconds);
	CHECK(entry->metadata.accessed.basis == FSIMG_TIME_UTC);
	fsimg_reader_free(f.reader);
	f.reader = NULL;

	/* A required sub-quarter-hour offset cannot be silently approximated. */
	source.metadata.created.offset_minutes = 1;
	CHECK(fsimg_writer_new(f.ctx, "exfat", NULL, &writer, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_add(writer, &source, &zero, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_plan(writer, &plan, &error) == FSIMG_EUNSUPPORTED);
	CHECK(strcmp(error.path, "/times") == 0);
	fsimg_writer_free(writer);

	/* Optional loss is reported once by planning, not again during emission. */
	source.metadata.required &= ~FSIMG_META_CREATED;
	CHECK(fsimg_writer_new(f.ctx, "exfat", NULL, &writer, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_add(writer, &source, &zero, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
	CHECK(fsimg_plan_get_info(plan, &info, NULL) == FSIMG_OK);
	CHECK(info.metadata_losses == 1);
	CHECK(fsimg_writer_emit(writer, f.io, NULL) == FSIMG_OK);
	CHECK(fsimg_plan_get_info(plan, &info, NULL) == FSIMG_OK);
	CHECK(info.metadata_losses == 1);
	fsimg_writer_free(writer);
	fixture_free(&f);
}

static void
test_optional_timestamp_default(void)
{
	exfat_fixture_t f;
	fsimg_writer_t *writer;
	fsimg_entry_t source = { .path = "/default-time", .kind = FSIMG_ENTRY_FILE };
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };
	const fsimg_entry_t *entry;

	fixture_new(&f);
	source.metadata.valid = FSIMG_META_CREATED;
	source.metadata.created = (fsimg_timestamp_t){ .seconds = INT64_MAX,
	    .nanoseconds = 990000000, .precision_ns = 10000000, .basis = FSIMG_TIME_UTC };
	CHECK(fsimg_writer_new(f.ctx, "exfat", NULL, &writer, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_add(writer, &source, &zero, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_emit(writer, f.io, NULL) == FSIMG_OK);
	fsimg_writer_free(writer);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(entry->metadata.created.seconds == 315532800);
	CHECK(entry->metadata.created.nanoseconds == 0);
	CHECK(entry->metadata.created.basis == FSIMG_TIME_UTC);
	fixture_free(&f);
}

static void
test_reproducible(void)
{
	static const fsimg_entry_t entries[] = {
		{ .path = "/a", .kind = FSIMG_ENTRY_FILE, .size = 3 },
		{ .path = "/b", .kind = FSIMG_ENTRY_DIRECTORY },
		{ .path = "/b/Caf\xc3\xa9", .kind = FSIMG_ENTRY_FILE, .size = 5 }
	};
	exfat_fixture_t f;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };
	unsigned char *baseline;
	unsigned index;

	fixture_new(&f);
	baseline = malloc(IMAGE_BYTES);
	CHECK(baseline != NULL);
	fsimg_write_options_init(&options);
	options.flags |= FSIMG_WRITE_REPRODUCIBLE;
	options.volume_bytes = IMAGE_BYTES;
	options.volume_serial = 42;
	for (unsigned reverse = 0; reverse < 2; reverse++) {
		CHECK(fsimg_test_meta_cache(f.ctx, reverse == 0 ? 1 : 32, NULL) == FSIMG_OK);
		memset(f.image, reverse == 0 ? 0xa5 : 0x6b, IMAGE_BYTES);
		CHECK(fsimg_writer_new(f.ctx, "exfat", &options, &writer, NULL) == FSIMG_OK);
		for (unsigned i = 0; i < 3; i++) {
			index = reverse == 0 ? i : 2 - i;
			CHECK(fsimg_writer_add(writer, &entries[index],
			    entries[index].kind == FSIMG_ENTRY_FILE ? &zero : NULL, NULL) == FSIMG_OK);
		}
		CHECK(fsimg_writer_emit(writer, f.io, NULL) == FSIMG_OK);
		fsimg_writer_free(writer);
		if (reverse == 0)
			bcopy(f.image, baseline, IMAGE_BYTES);
		else
			CHECK(bcmp(f.image, baseline, IMAGE_BYTES) == 0);
	}
	free(baseline);
	fixture_free(&f);
}

static void
test_stream_limits(void)
{
	exfat_geometry_t geometry = { .cluster_bytes = 512, .clusters = 1000000 };
	exfat_stream_t stream = { .first = 2, .length = UINT64_C(256) << 20,
	    .valid_length = UINT64_C(256) << 20 };

	/* The directory field limit is narrower than a regular file's length
	 * range, independently of the larger heap used for this boundary case.
	 */
	CHECK(exfat_stream_validate(&geometry, &stream, true, NULL) == FSIMG_OK);
	stream.length += 512;
	stream.valid_length = stream.length;
	CHECK(exfat_stream_validate(&geometry, &stream, true, NULL) == FSIMG_ECORRUPT);
	CHECK(exfat_stream_validate(&geometry, &stream, false, NULL) == FSIMG_OK);
	stream.length -= 512;
	stream.valid_length = stream.length - 1;
	CHECK(exfat_stream_validate(&geometry, &stream, true, NULL) == FSIMG_ECORRUPT);
	CHECK(exfat_stream_validate(&geometry, &stream, false, NULL) == FSIMG_OK);
	stream = (exfat_stream_t){ .first = 2, .contiguous = true };
	CHECK(exfat_stream_validate(&geometry, &stream, false, NULL) == FSIMG_ECORRUPT);
	stream = (exfat_stream_t){ 0 };
	CHECK(exfat_stream_validate(&geometry, &stream, true, NULL) == FSIMG_OK);
}

static uint32_t
fragment_cluster(unsigned ordinal, unsigned count)
{
	if (ordinal < count / 2)
		return (FILE_CLUSTER + ordinal * 2);
	return (FILE_CLUSTER + (ordinal - count / 2) * 2 + 1);
}

/* Make Data.bin a fully initialized file of the given number of 512-byte
 * clusters. Visit even clusters, then odd clusters, within one allocated
 * interval. This creates one physical extent per logical cluster without
 * holes or extra payload storage. Data follows logical position, not image
 * order: each cluster starts with its logical ordinal.
 */
static void
make_fragmented_file(exfat_fixture_t *f, unsigned clusters)
{
	unsigned char *fat, *bitmap, *set;
	uint32_t cluster, next;
	const uint64_t length = (uint64_t)clusters * 512;

	fat = f->image + 24 * 512;
	bitmap = f->image + cluster_offset(2);
	set = file_set(f);
	/* Valid data length and data length are equal: no zero tail. The set
	 * checksum covers both fields, so it is recomputed.
	 */
	put64(set + 40, length);
	put64(set + 56, length);
	fix_set(f);
	/* For each logical cluster: link the FAT entry of its physical cluster
	 * to the next logical one (end of chain for the last), mark it in the
	 * allocation bitmap, and fill it with the position pattern.
	 */
	for (unsigned i = 0; i < clusters; i++) {
		cluster = fragment_cluster(i, clusters);
		next = i + 1 == clusters ? UINT32_MAX : fragment_cluster(i + 1, clusters);
		put32(fat + cluster * 4, next);
		bitmap[(cluster - 2) / 8] |= (unsigned char)(1u << ((cluster - 2) % 8));
		for (unsigned j = 0; j < 512; j++)
			f->image[cluster_offset(cluster) + j] = (unsigned char)((i * 512 + j) * 37);
		put32(f->image + cluster_offset(cluster), i);
	}
}

static void
test_sequential_fragments(void)
{
	static const unsigned seeks[] = { 511, 0, 257, 7, 300 };
	exfat_fixture_t f;
	unsigned char *bytes;
	unsigned char marker[4], marker8[8], saved8[8];
	fsimg_store_t *records;
	fsimg_range_t range;
	uint64_t before, work, calls;
	size_t count;
	const unsigned clusters = 512;
	const size_t length = 512u * 512;

	fixture_new(&f);
	CHECK(fsimg_test_meta_cache(f.ctx, 1, NULL) == FSIMG_OK);
	make_fragmented_file(&f, clusters);
	open_file(&f);
	bytes = malloc(length);
	CHECK(bytes != NULL);
	/* One DATA range covers all 512 fragments without reading storage. */
	calls = f.calls;
	CHECK(fsimg_reader_next_range(f.reader, 0, &range, NULL) == FSIMG_OK);
	CHECK(range.kind == FSIMG_RANGE_DATA && range.length == length);
	CHECK(fsimg_reader_next_range(f.reader, length, &range, NULL) == FSIMG_DONE);
	CHECK(f.calls == calls);
	before = f.reader->session.progress.work;
	CHECK(fsimg_reader_read_at(f.reader, 0, bytes, length, &count, NULL) == FSIMG_OK);
	CHECK(count == length);
	work = f.reader->session.progress.work - before;
	if (work > (uint64_t)clusters * 4 + 64)
		fprintf(stderr, "sequential fragmented read work=%" PRIu64 " clusters=%u\n", work, clusters);
	CHECK(work <= (uint64_t)clusters * 4 + 64);
	for (unsigned i = 0; i < clusters; i++) {
		for (unsigned j = 0; j < 4; j++)
			CHECK(bytes[i * 512 + j] == (unsigned char)(i >> (j * 8)));
		for (unsigned j = 4; j < 512; j++)
			CHECK(bytes[i * 512 + j] == (unsigned char)(j * 37));
	}
	for (size_t i = 0; i < sizeof(seeks) / sizeof(seeks[0]); i++) {
		CHECK(fsimg_reader_read_at(f.reader, (uint64_t)seeks[i] * 512,
		    marker, sizeof(marker), &count, NULL) == FSIMG_OK);
		CHECK(count == sizeof(marker));
		for (unsigned j = 0; j < 4; j++)
			CHECK(marker[j] == (unsigned char)(seeks[i] >> (j * 8)));
	}
	/* Records must tile the allocation in order. A record repeating an
	 * earlier logical offset passes per-record checks but not the index walk.
	 */
	records = fsimg_test_extent_records(exfat_state(f.reader)->file);
	CHECK(fsimg_store_read(records, 1 * 24,
	    marker8, sizeof(marker8), NULL) == FSIMG_OK);
	CHECK(fsimg_store_read(records, 2 * 24,
	    saved8, sizeof(saved8), NULL) == FSIMG_OK);
	CHECK(fsimg_store_write(records, 2 * 24,
	    marker8, sizeof(marker8), NULL) == FSIMG_OK);
	CHECK(exfat_index_check(f.reader, exfat_state(f.reader)->file, NULL) ==
	    FSIMG_ECORRUPT);
	CHECK(fsimg_store_write(records, 2 * 24,
	    saved8, sizeof(saved8), NULL) == FSIMG_OK);
	CHECK(exfat_index_check(f.reader, exfat_state(f.reader)->file, NULL) ==
	    FSIMG_OK);
	/* Scratch is not trusted. A record redirected to other in-volume metadata,
	 * here the FAT, must fail rather than disclose that object's bytes.
	 */
	put64(marker8, 24 * 512);
	CHECK(fsimg_store_write(records, 3 * 24 + 8,
	    marker8, sizeof(marker8), NULL) == FSIMG_OK);
	CHECK(fsimg_reader_read_at(f.reader, 3 * 512, marker, sizeof(marker), &count,
	    NULL) == FSIMG_ECORRUPT);
	CHECK(count == 0);
	free(bytes);
	fixture_free(&f);
}

static void
test_extract_zero_tail(void)
{
	exfat_fixture_t f;
	unsigned char bytes[1024];
	char directory[] = "/tmp/fsimg-exfat-extract-XXXXXX";
	int parent, output, fd;

	fixture_new(&f);
	CHECK(mkdtemp(directory) != NULL);
	parent = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	CHECK(parent != -1);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	CHECK(fsimg_extract_at(f.reader, parent, "output", NULL, NULL) == FSIMG_OK);
	output = openat(parent, "output", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	CHECK(output != -1);
	fd = openat(output, "Data.bin", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	CHECK(fd != -1 && read(fd, bytes, sizeof(bytes)) == sizeof(bytes));
	for (unsigned i = 0; i < 512; i++)
		CHECK(bytes[i] == (unsigned char)(i * 37));
	CHECK(bytes[512] == 0x7b);
	for (unsigned i = 513; i < sizeof(bytes); i++)
		CHECK(bytes[i] == 0);
	CHECK(close(fd) == 0 && unlinkat(output, "Data.bin", 0) == 0);
	CHECK(close(output) == 0 && unlinkat(parent, "output", AT_REMOVEDIR) == 0);
	CHECK(close(parent) == 0 && rmdir(directory) == 0);
	fixture_free(&f);
}

/* Payload-verification hooks: the exFAT resolver, counted, with actions a
 * test arms at a given call: cancel the operation, change the image file,
 * or shrink the entry below its initialized length to break the length
 * invariant checked at the start of the next piece.
 */
static exfat_fixture_t *payload_fixture;
static const fsimg_reader_ops_t *payload_driver;
static fsimg_reader_ops_t payload_ops;
static unsigned payload_resolves;
static unsigned payload_cancel_at;
static unsigned payload_shrink_at;
static unsigned payload_change_at;
static int payload_change_fd;

static fsimg_status_t
payload_resolve(fsimg_reader_t *reader, uint64_t offset, fsimg_extent_t *extent,
    fsimg_error_t *error)
{
	payload_resolves++;
	if (payload_resolves == payload_cancel_at)
		payload_fixture->cancelled = true;
	if (payload_resolves == payload_shrink_at)
		reader->entry.size = offset + 512;
	if (payload_resolves == payload_change_at)
		CHECK(ftruncate(payload_change_fd, IMAGE_BYTES + 1) == 0);
	return (payload_driver->resolve(reader, offset, extent, error));
}

static void
payload_hooks(exfat_fixture_t *f)
{
	payload_fixture = f;
	payload_driver = f->reader->ops;
	payload_ops = *payload_driver;
	payload_ops.resolve = payload_resolve;
	f->reader->ops = &payload_ops;
	payload_resolves = payload_cancel_at = payload_shrink_at = 0;
	payload_change_at = 0;
	payload_change_fd = -1;
}

/* The common payload helper reads exactly [0, initialized) one extent piece
 * at a time, at most the buffer capacity, counting what it read.
 * Data.bin has eight one-cluster fragments, so each touched cluster is one
 * resolution and one image read, even with a 1 KiB buffer.
 */
static void
test_verify_payload(void)
{
	static const uint64_t lengths[] = { 0, 1, 1023, 1024, 1025, 4096 };
	const size_t capacity = 1024;
	exfat_fixture_t f;
	fsimg_verify_report_t report;
	unsigned char buffer[1024];
	uint64_t calls, clusters, last;

	for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
		fixture_new(&f);
		make_fragmented_file(&f, 8);
		open_file(&f);
		payload_hooks(&f);
		CHECK(f.reader->entry.size == 4096);
		f.reader->initialized = lengths[i];
		bzero(&report, sizeof(report));
		calls = f.calls;
		CHECK(fsimg_verify_payload(f.reader, buffer, capacity, &report,
		    NULL) == FSIMG_OK);
		clusters = (lengths[i] + 511) / 512;
		CHECK(report.payload_bytes_read == lengths[i]);
		CHECK(f.calls - calls == clusters && payload_resolves == clusters);
		/* The buffer holds the last piece: the last touched cluster. */
		if (lengths[i] >= 4) {
			last = (lengths[i] - 1) / 512;
			for (unsigned j = 0; j < 4; j++)
				CHECK(buffer[j] == (unsigned char)(last >> (j * 8)));
		}
		fixture_free(&f);
	}

	/* The zero tail and slack are never read: Data.bin has 513
	 * initialized bytes of 1024, and its second cluster is poisoned
	 * after the first byte.
	 */
	fixture_new(&f);
	open_file(&f);
	f.forbid_from = cluster_offset(FILE_CLUSTER + 2) + 1;
	bzero(&report, sizeof(report));
	CHECK(fsimg_verify_payload(f.reader, buffer, capacity, &report, NULL) ==
	    FSIMG_OK);
	CHECK(report.payload_bytes_read == 513 && buffer[0] == 0x7b);

	/* The counter saturates; progress does not depend on it. */
	report.payload_bytes_read = UINT64_MAX - 100;
	CHECK(fsimg_verify_payload(f.reader, buffer, capacity, &report, NULL) ==
	    FSIMG_OK);
	CHECK(report.payload_bytes_read == UINT64_MAX);
	fixture_free(&f);
}

/* Failures end the helper at once with what it confirmed counted, and no
 * byte is read twice; argument and contract errors precede any I/O.
 */
static void
test_verify_payload_failures(void)
{
	exfat_fixture_t f;
	fsimg_verify_report_t report;
	const fsimg_entry_t *entry;
	unsigned char buffer[1024];
	fsimg_error_t error;
	uint64_t calls;
	int fd, read_fd;

	/* An image read fails after seven bytes of the fourth cluster. */
	fixture_new(&f);
	make_fragmented_file(&f, 8);
	open_file(&f);
	f.fail_from = cluster_offset(fragment_cluster(3, 8));
	bzero(&report, sizeof(report));
	calls = f.calls;
	CHECK(fsimg_verify_payload(f.reader, buffer, sizeof(buffer), &report,
	    &error) == FSIMG_EIO);
	CHECK(report.payload_bytes_read == 3 * 512 + 7 && f.calls - calls == 4);

	/* Invalid arguments and a broken length invariant read nothing. */
	f.fail_from = 0;
	calls = f.calls;
	CHECK(fsimg_verify_payload(f.reader, NULL, sizeof(buffer), &report,
	    NULL) == FSIMG_EINVAL);
	CHECK(fsimg_verify_payload(f.reader, buffer, 0, &report, NULL) ==
	    FSIMG_EINVAL);
	CHECK(fsimg_verify_payload(f.reader, buffer, sizeof(buffer), NULL,
	    NULL) == FSIMG_EINVAL);
	f.reader->initialized = f.reader->entry.size + 1;
	CHECK(fsimg_verify_payload(f.reader, buffer, sizeof(buffer), &report,
	    NULL) == FSIMG_ESTATE);
	CHECK(f.calls == calls);
	f.reader->initialized = f.reader->entry.size;

	/* A shrunken entry breaks the length invariant before the next piece. */
	payload_hooks(&f);
	payload_shrink_at = 1;
	bzero(&report, sizeof(report));
	CHECK(fsimg_verify_payload(f.reader, buffer, 512, &report, &error) ==
	    FSIMG_ESTATE);
	CHECK(report.payload_bytes_read == 512 && payload_resolves == 1);
	CHECK(strstr(error.message, "initialized length exceeds the entry size") !=
	    NULL);
	fixture_free(&f);

	/* A source change before a later piece keeps the earlier count. */
	fixture_new(&f);
	make_fragmented_file(&f, 8);
	fd = openat(f.scratch, "image", O_CREAT | O_EXCL | O_RDWR, 0600);
	CHECK(fd != -1 && write(fd, f.image, IMAGE_BYTES) == IMAGE_BYTES);
	read_fd = openat(f.scratch, "image", O_RDONLY | O_CLOEXEC);
	CHECK(read_fd != -1);
	fsimg_io_free(f.io);
	CHECK(fsimg_io_from_fd(f.ctx, read_fd, FSIMG_IO_READ, &f.io, NULL) ==
	    FSIMG_OK);
	CHECK(close(read_fd) == 0);
	open_file(&f);
	payload_hooks(&f);
	payload_change_fd = fd;
	payload_change_at = 3;
	bzero(&report, sizeof(report));
	CHECK(fsimg_verify_payload(f.reader, buffer, sizeof(buffer), &report,
	    NULL) == FSIMG_ESOURCE_CHANGED);
	CHECK(report.payload_bytes_read == 1024);
	CHECK(close(fd) == 0 && unlinkat(f.scratch, "image", 0) == 0);
	fixture_free(&f);

	/* Through full verification: cancellation in a later piece leaves
	 * the earlier pieces counted, an incomplete report and a failed reader.
	 */
	fixture_new(&f);
	make_fragmented_file(&f, 8);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	payload_hooks(&f);
	payload_cancel_at = 3;
	CHECK(fsimg_verify(f.reader, FSIMG_VERIFY_PAYLOAD, &report, NULL) ==
	    FSIMG_ECANCELLED);
	CHECK(!report.complete && report.payload_bytes_read == 1024);
	f.cancelled = false;
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_ESTATE);
	fixture_free(&f);
}

/* The upcase table and Data.bin both end in the heap's last cluster. The
 * allocation scan reaches that cluster inside the first of the two sorted
 * claims and never advances past it, so only the final drain reads the
 * second and rejects the overlap.
 */
static void
test_trailing_duplicate_claim(void)
{
	const uint32_t last = HEAP_CLUSTERS + 1;
	exfat_fixture_t f;
	fsimg_verify_report_t report;
	fsimg_error_t error;
	char expected[128];
	const fsimg_entry_t *entry;
	unsigned char *fat, *bitmap;

	fixture_new(&f);
	fat = f.image + 24 * 512;
	bitmap = f.image + cluster_offset(2);
	/* The upcase table's chain ends 257 -> 258; move its last cluster to
	 * the heap's last.
	 */
	bcopy(f.image + cluster_offset(258),
	    f.image + cluster_offset(last), 512);
	put32(fat + 257 * 4, last);
	put32(fat + 258 * 4, 0);
	bitmap[(258 - 2) / 8] &= (unsigned char)~(1u << ((258 - 2) % 8));
	put32(fat + FILE_CLUSTER * 4, last);
	put32(fat + (FILE_CLUSTER + 2) * 4, 0);
	put32(fat + last * 4, UINT32_MAX);
	bitmap[(FILE_CLUSTER + 2 - 2) / 8] &=
	    (unsigned char)~(1u << ((FILE_CLUSTER + 2 - 2) % 8));
	bitmap[(last - 2) / 8] |= (unsigned char)(1u << ((last - 2) % 8));
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	/* Precondition for reaching the drain: the listing passes because the
	 * walk claims no metadata allocation such as the upcase table.
	 */
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Data.bin") == 0);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_DONE);
	fsimg_reader_free(f.reader);
	f.reader = NULL;
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	CHECK(fsimg_verify(f.reader, 0, &report, &error) == FSIMG_ECORRUPT);
	/* Accounting for the whole heap proves the bitmap scan finished. */
	CHECK(report.allocated_clusters + report.free_clusters +
	    report.bad_clusters == HEAP_CLUSTERS);
	snprintf(expected, sizeof(expected),
	    "exFAT cluster %" PRIu32 " is claimed by more than one owner", last);
	if (strcmp(error.message, expected) != 0)
		fprintf(stderr, "trailing duplicate: expected: %s\nactual: %s\n",
		    expected, error.message);
	CHECK(strcmp(error.message, expected) == 0);
	CHECK(!report.complete);
	fixture_free(&f);
}

static void
check_listing_claim(const char *scenario, fsimg_status_t status,
    const fsimg_error_t *error, const char *expected)
{
	if (status != FSIMG_ECORRUPT)
		fprintf(stderr, "%s: expected status %d, actual %d\n",
		    scenario, FSIMG_ECORRUPT, status);
	CHECK(status == FSIMG_ECORRUPT);
	if (strcmp(error->message, expected) != 0)
		fprintf(stderr, "%s: expected: %s\nactual: %s\n",
		    scenario, expected, error->message);
	CHECK(strcmp(error->message, expected) == 0);
}

/* Four root clusters hold 20 three-slot file sets after the three system
 * entries. Stage the logical directory before splitting it across clusters,
 * since a file set may cross a cluster boundary. All names are distinct.
 * System allocations use 2-258; the root uses 259 and 270-272, and the
 * original file uses 260 and 262. Thus 300 onward is free for shared files.
 */
static void
make_shared_listing_files(exfat_fixture_t *f, uint32_t first,
    unsigned clusters, unsigned stride, bool contiguous)
{
	static const uint32_t roots[] = { ROOT_CLUSTER, 270, 271, 272 };
	unsigned char directory[4 * 512], template[96], *fat, *bitmap, *set;
	uint32_t cluster;
	char name[9];

	fat = f->image + 24 * 512;
	bitmap = f->image + cluster_offset(2);
	bcopy(file_set(f), template, sizeof(template));
	bzero(directory, sizeof(directory));
	bcopy(f->image + cluster_offset(ROOT_CLUSTER), directory, 96);
	for (unsigned i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) {
		cluster = roots[i];
		put32(fat + cluster * 4,
		    i + 1 == sizeof(roots) / sizeof(roots[0]) ? UINT32_MAX : roots[i + 1]);
		bitmap[(cluster - 2) / 8] |=
		    (unsigned char)(1u << ((cluster - 2) % 8));
	}
	for (unsigned i = 0; i < clusters; i++) {
		cluster = first + i * stride;
		CHECK(cluster <= HEAP_CLUSTERS + 1);
		if (!contiguous)
			put32(fat + cluster * 4,
			    i + 1 == clusters ? UINT32_MAX : cluster + stride);
		bitmap[(cluster - 2) / 8] |=
		    (unsigned char)(1u << ((cluster - 2) % 8));
	}
	for (unsigned i = 0; i < 20; i++) {
		set = directory + 96 + i * 96;
		bcopy(template, set, sizeof(template));
		set[33] = contiguous ? 3 : 1;
		put64(set + 40, clusters * 512);
		put32(set + 52, first);
		put64(set + 56, clusters * 512);
		snprintf(name, sizeof(name), "F%03u.bin", i);
		put_name(set, name);
		fix_set_at(set);
	}
	for (unsigned i = 0; i < sizeof(roots) / sizeof(roots[0]); i++)
		bcopy(directory + i * 512, f->image + cluster_offset(roots[i]), 512);
}

static void
test_listing_many_files_naming_one_chain_stops_at_second_claim(void)
{
	const unsigned chain_clusters = 64;
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_error_t error = { 0 };
	fsimg_status_t status;
	uint64_t before, work, bound;
	unsigned delivered = 0;

	fixture_new(&f);
	make_shared_listing_files(&f, 300, chain_clusters, 2, false);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	before = f.reader->session.progress.work;
	do {
		status = fsimg_reader_next(f.reader, &entry, &error);
		if (status == FSIMG_OK)
			delivered++;
	} while (status == FSIMG_OK);
	work = f.reader->session.progress.work;
	/* Listing reads the four root clusters and their 64 slots, walks
	 * the 64-cluster chain twice (one successful claim, one failing),
	 * and checks bitmap and claim bytes for those fragments. Sorting
	 * 20 names adds fixed work: about 1400 units. Listing all 20 files
	 * costs about 5800, so the bound sits near the middle.
	 */
	bound = 3000;
	work -= before;
	check_listing_claim("fragmented shared listing", status, &error,
	    "exFAT cluster 300 is claimed by more than one owner");
	if (work >= bound)
		fprintf(stderr, "fragmented shared listing: expected work < %" PRIu64
		    ", actual %" PRIu64 "\n", bound, work);
	CHECK(work < bound);
	if (delivered != 1)
		fprintf(stderr, "fragmented shared listing: expected 1 entry, actual %u\n",
		    delivered);
	CHECK(delivered == 1);
	fixture_free(&f);
}

static void
test_listing_many_contiguous_files_naming_one_range_stops_at_second_claim(void)
{
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_error_t error = { 0 };
	fsimg_status_t status;
	unsigned delivered = 0;

	fixture_new(&f);
	make_shared_listing_files(&f, 300, 256, 1, true);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	do {
		status = fsimg_reader_next(f.reader, &entry, &error);
		if (status == FSIMG_OK)
			delivered++;
	} while (status == FSIMG_OK);
	check_listing_claim("contiguous shared listing", status, &error,
	    "exFAT clusters 300-555 are claimed by more than one owner");
	/* Bitmap checks charge bytes, so entry delivery is the direct oracle
	 * for stopping at the second contiguous claim.
	 */
	if (delivered != 1)
		fprintf(stderr, "contiguous shared listing: expected 1 entry, actual %u\n",
		    delivered);
	CHECK(delivered == 1);
	fixture_free(&f);
}

static void
test_listing_benign_allocations_naming_one_chain_stop_at_second_claim(void)
{
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_error_t error = { 0 };
	fsimg_status_t status;
	unsigned char *set, *vendor, *fat, *bitmap;

	fixture_new(&f);
	fat = f.image + 24 * 512;
	bitmap = f.image + cluster_offset(2);
	put32(fat + 300 * 4, 302);
	put32(fat + 302 * 4, UINT32_MAX);
	for (unsigned cluster = 300; cluster <= 302; cluster += 2)
		bitmap[(cluster - 2) / 8] |=
		    (unsigned char)(1u << ((cluster - 2) % 8));
	set = file_set(&f);
	set[1] = 4; /* Stream, name, and two Vendor Allocation secondaries. */
	for (unsigned i = 0; i < 2; i++) {
		vendor = set + 96 + i * 32;
		vendor[0] = 0xe1;
		vendor[1] = 1; /* AllocationPossible, with NoFatChain clear. */
		put32(vendor + 20, 300);
		put64(vendor + 24, 2 * 512);
	}
	fix_set(&f);

	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	status = fsimg_reader_next(f.reader, &entry, &error);
	check_listing_claim("benign shared listing", status, &error,
	    "exFAT cluster 300 is claimed by more than one owner");
	fixture_free(&f);
}

static void
test_listing_file_sharing_a_directory_chain_fails_at_second_claim(void)
{
	exfat_fixture_t f;
	fsimg_error_t error = {0};
	const fsimg_entry_t *entry;
	fsimg_status_t status;
	unsigned char *set;

	fixture_new(&f);
	/* The root's one-cluster chain is claimed before Data.bin is exposed. */
	set = file_set(&f);
	put32(set + 52, ROOT_CLUSTER);
	put64(set + 40, 512);
	put64(set + 56, 512);
	fix_set(&f);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	status = fsimg_reader_next(f.reader, &entry, &error);
	check_listing_claim("file sharing root chain", status, &error,
	    "exFAT cluster 259 is claimed by more than one owner");
	fixture_free(&f);
}

static void
test_salvage_listing_keeps_files_sharing_one_chain(void)
{
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	unsigned char *second;

	fixture_new(&f);
	second = file_set(&f) + 96;
	bcopy(file_set(&f), second, 96);
	put_name(second, "Twin.bin");
	fix_set_at(second);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	/* Internal salvage tests enable the walk policy after opening. */
	f.reader->salvage.enabled = true;
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Data.bin") == 0);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Twin.bin") == 0);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_DONE);
	fixture_free(&f);
}

/* Two FAT-chained files merge after distinct two-cluster prefixes:
 * Data.bin is 260->261->264->265; Twin.bin is 262->263->264->265.
 * System allocations remain intact and the bitmap marks every file cluster.
 */
static void
test_cross_linked_files_name_shared_clusters(void)
{
	const uint32_t shared = FILE_CLUSTER + 4;
	exfat_fixture_t f;
	fsimg_verify_report_t report;
	fsimg_error_t error;
	const fsimg_entry_t *entry;
	fsimg_status_t status;
	unsigned char *fat, *bitmap, *set, *second;
	char expected[128];

	fixture_new(&f);
	fat = f.image + 24 * 512;
	bitmap = f.image + cluster_offset(2);
	put32(fat + FILE_CLUSTER * 4, FILE_CLUSTER + 1);
	put32(fat + (FILE_CLUSTER + 1) * 4, shared);
	put32(fat + (FILE_CLUSTER + 2) * 4, FILE_CLUSTER + 3);
	put32(fat + (FILE_CLUSTER + 3) * 4, shared);
	put32(fat + shared * 4, shared + 1);
	put32(fat + (shared + 1) * 4, UINT32_MAX);
	for (uint32_t cluster = FILE_CLUSTER; cluster <= shared + 1; cluster++)
		bitmap[(cluster - 2) / 8] |=
		    (unsigned char)(1u << ((cluster - 2) % 8));

	set = file_set(&f);
	set[33] = 1; /* AllocationPossible, with NoFatChain clear. */
	put64(set + 40, 4 * 512);
	put64(set + 56, 4 * 512);
	fix_set(&f);
	second = set + 96;
	bcopy(set, second, 96);
	put32(second + 52, FILE_CLUSTER + 2);
	put_name(second, "Twin.bin");
	fix_set_at(second);

	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	CHECK(fsimg_verify(f.reader, 0, &report, &error) == FSIMG_ECORRUPT);
	snprintf(expected, sizeof(expected),
	    "exFAT clusters %" PRIu32 "-%" PRIu32
	    " are claimed by more than one owner", shared, shared + 1);
	if (strcmp(error.message, expected) != 0)
		fprintf(stderr, "cross-linked files: expected: %s\nactual: %s\n",
		    expected, error.message);
	CHECK(strcmp(error.message, expected) == 0);
	CHECK(!report.complete);
	fsimg_reader_free(f.reader);
	f.reader = NULL;
	bzero(&error, sizeof(error));
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	do {
		status = fsimg_reader_next(f.reader, &entry, &error);
	} while (status == FSIMG_OK);
	check_listing_claim("cross-linked listing", status, &error, expected);
	fixture_free(&f);
}

/* Comparison-baseline record (see baseline.h) for the default image, whose
 * Data.bin has 513 initialized bytes of 1024 and a poisoned tail cluster.
 * The content digest shows that the tail reads as zeros.
 */
static void
baseline_zero_tail(void)
{
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_stats_t stats;
	fsimg_sha256_t digest;
	char hex[FSIMG_SHA256_DIGEST_STRING_LENGTH];

	fixture_new(&f);
	entry = open_file(&f);
	fsimg_sha256_init(&digest);
	baseline_digest_read(f.reader, 0, entry->size, &digest);
	sha256_final_hex(&digest, hex);
	/* Sampled while Data.bin is still current, before teardown, so
	 * memory_bytes is what the reader keeps for the file.
	 */
	CHECK(fsimg_ctx_get_stats(f.ctx, &stats, NULL) == FSIMG_OK);
	printf("fixture=exfat-zero-tail content_sha256=%s read_bytes=%" PRIu64
	    " read_io_calls=%" PRIu64 " read_memory_retained=%" PRIu64
	    " read_descriptors_peak=%" PRIu64 "\n", hex, stats.read_bytes,
	    stats.io_calls, stats.memory_bytes, stats.descriptors_peak);
	fixture_free(&f);
}

/* Comparison-baseline record (see baseline.h): the 512-fragment file under
 * the common access script with a one-page metadata cache.
 */
static void
baseline_fragmented(void)
{
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_stats_t stats;
	fsimg_sha256_t digest;
	char hex[FSIMG_SHA256_DIGEST_STRING_LENGTH];

	fixture_new(&f);
	CHECK(fsimg_test_meta_cache(f.ctx, 1, NULL) == FSIMG_OK);
	make_fragmented_file(&f, 512);
	entry = open_file(&f);
	fsimg_sha256_init(&digest);
	baseline_read_script(f.reader, entry->size, &digest);
	sha256_final_hex(&digest, hex);
	/* Sampled while Data.bin is still current, before teardown, so
	 * memory_bytes is what the reader keeps for the file.
	 */
	CHECK(fsimg_ctx_get_stats(f.ctx, &stats, NULL) == FSIMG_OK);
	printf("fixture=exfat-fragmented content_sha256=%s read_io_calls=%" PRIu64
	    " read_work=%" PRIu64 " read_scratch_peak=%" PRIu64
	    " read_memory_retained=%" PRIu64 " read_descriptors_peak=%" PRIu64
	    "\n", hex, stats.io_calls, f.reader->session.progress.work,
	    stats.scratch_peak, stats.memory_bytes, stats.descriptors_peak);
	fixture_free(&f);
}

static void
read_external(const char *path)
{
	exfat_fixture_t f;
	fsimg_verify_report_t report;
	fsimg_error_t error;
	fsimg_status_t status;
	int fd;

	fixture_new(&f);
	fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	CHECK(fd != -1);
	fsimg_io_free(f.io);
	CHECK(fsimg_io_from_fd(f.ctx, fd, FSIMG_IO_READ, &f.io, NULL) == FSIMG_OK);
	CHECK(close(fd) == 0);
	status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, &error);
	if (status != FSIMG_OK)
		fprintf(stderr, "external exFAT open: %d %s\n", status, error.message);
	CHECK(status == FSIMG_OK);
	status = fsimg_verify(f.reader, FSIMG_VERIFY_PAYLOAD, &report, &error);
	if (status != FSIMG_OK)
		fprintf(stderr, "external exFAT verify: %d %s\n", status, error.message);
	CHECK(status == FSIMG_OK && report.complete);
	printf("external exfat files=%" PRIu64 " directories=%" PRIu64
	    " initialized_read=%" PRIu64 "\n", report.files, report.directories,
	    report.payload_bytes_read);
	fixture_free(&f);
}

static void
emit_seed(const char *path)
{
	exfat_fixture_t f;
	int fd;

	fixture_new(&f);
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd != -1);
	CHECK(write(fd, f.image, IMAGE_BYTES) == IMAGE_BYTES);
	CHECK(close(fd) == 0);
	fixture_free(&f);
}

static void
emit_external(const char *path)
{
	exfat_fixture_t f;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_entry_t entry = { .path = "/ZERO.BIN", .kind = FSIMG_ENTRY_FILE,
	    .size = 70003 };
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };
	int fd;

	fixture_new(&f);
	fsimg_write_options_init(&options);
	options.volume_bytes = IMAGE_BYTES;
	options.flags |= FSIMG_WRITE_REPRODUCIBLE;
	CHECK(fsimg_writer_new(f.ctx, "exfat", &options, &writer, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_add(writer, &entry, &zero, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_emit(writer, f.io, NULL) == FSIMG_OK);
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd != -1);
	CHECK(write(fd, f.image, IMAGE_BYTES) == IMAGE_BYTES);
	CHECK(close(fd) == 0);
	fsimg_writer_free(writer);
	fixture_free(&f);
}

static void
test_case_overlap_selects_subtree_once(void)
{
	const char *const members[] = { "/Dir", "/DIR/file" };
	const fsimg_entry_t entries[] = {
		{ .path = "/Dir", .kind = FSIMG_ENTRY_DIRECTORY },
		{ .path = "/Dir/file", .kind = FSIMG_ENTRY_FILE, .size = 4 },
		{ .path = "/Dir/other", .kind = FSIMG_ENTRY_FILE, .size = 1 },
		{ .path = "/Outside", .kind = FSIMG_ENTRY_FILE, .size = 1 }
	};
	const char *const expected[] = { "/Dir", "/Dir/file", "/Dir/other" };
	exfat_fixture_t f;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };
	fsimg_selection_t *selection;
	const fsimg_entry_t *entry;

	fixture_new(&f);
	fsimg_write_options_init(&options);
	options.volume_bytes = IMAGE_BYTES;
	CHECK(fsimg_writer_new(f.ctx, "exfat", &options, &writer, NULL) == FSIMG_OK);
	for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); i++)
		CHECK(fsimg_writer_add(writer, &entries[i],
		    entries[i].kind == FSIMG_ENTRY_DIRECTORY ? NULL : &zero,
		    NULL) == FSIMG_OK);
	CHECK(fsimg_writer_emit(writer, f.io, NULL) == FSIMG_OK);
	fsimg_writer_free(writer);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	CHECK(fsimg_selection_new(f.reader, members, 2, FSIMG_SELECTION_TREE,
	    &selection, NULL) == FSIMG_OK);
	for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
		CHECK(fsimg_selection_next(selection, &entry, NULL) == FSIMG_OK);
		CHECK(strcmp(entry->path, expected[i]) == 0);
	}
	CHECK(fsimg_selection_next(selection, &entry, NULL) == FSIMG_DONE);
	fsimg_selection_free(selection);
	fixture_free(&f);
}

static fsimg_status_t
minimize_source_validate(void *argument FSIMG_UNUSED, uint64_t id FSIMG_UNUSED,
    fsimg_error_t *error FSIMG_UNUSED)
{
	return (FSIMG_OK);
}

static fsimg_status_t
minimize_source_read(void *argument FSIMG_UNUSED, uint64_t id FSIMG_UNUSED,
    uint64_t offset, void *buffer, size_t length, size_t *transferred,
    fsimg_error_t *error FSIMG_UNUSED)
{
	unsigned char *bytes = buffer;

	for (size_t i = 0; i < length; i++)
		bytes[i] = (unsigned char)((offset + i) % 251);
	*transferred = length;
	return (FSIMG_OK);
}

static void
add_minimize_files(fsimg_writer_t *writer, unsigned count, uint64_t size,
    bool reverse)
{
	fsimg_source_ops_t ops;
	fsimg_source_t source = { .kind = FSIMG_SOURCE_PROVIDER, .id = 1 };
	fsimg_entry_t entry = { .kind = FSIMG_ENTRY_FILE, .size = size };
	char path[32];

	fsimg_source_ops_init(&ops);
	ops.validate = minimize_source_validate;
	ops.read_at = minimize_source_read;
	CHECK(fsimg_writer_set_sources(writer, &ops, NULL, NULL) == FSIMG_OK);
	for (unsigned i = 0; i < count; i++) {
		snprintf(path, sizeof(path), "/F%07u", reverse ? count - i - 1 : i);
		entry.path = path;
		CHECK(fsimg_writer_add(writer, &entry, &source, NULL) == FSIMG_OK);
	}
}

static void
check_minimize_image(exfat_fixture_t *f, const fsimg_plan_info_t *plan,
    unsigned count, uint64_t size)
{
	fsimg_volume_info_t volume;
	fsimg_verify_report_t report;
	const fsimg_entry_t *entry;
	unsigned char buffer[8192];
	uint64_t offset;
	size_t length;

	CHECK(fsimg_reader_open(f->ctx, f->io, NULL, &f->reader, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_get_info(f->reader, &volume, NULL) == FSIMG_OK);
	CHECK(plan->allocation_units == volume.allocation_units);
	CHECK(plan->inode_capacity == 0 && plan->free_inodes == 0);
	CHECK(fsimg_verify(f->reader, FSIMG_VERIFY_PAYLOAD, &report, NULL) == FSIMG_OK);
	CHECK(report.complete && report.files == count);
	fsimg_reader_free(f->reader);
	CHECK(fsimg_reader_open(f->ctx, f->io, NULL, &f->reader, NULL) == FSIMG_OK);
	for (unsigned file = 0; file < count; file++) {
		CHECK(fsimg_reader_next(f->reader, &entry, NULL) == FSIMG_OK);
		CHECK(entry->kind == FSIMG_ENTRY_FILE && entry->size == size);
		for (offset = 0; offset < size; offset += length) {
			CHECK(fsimg_reader_read_at(f->reader, offset, buffer,
			    sizeof(buffer), &length, NULL) == FSIMG_OK);
			CHECK(length > 0);
			for (size_t i = 0; i < length; i++)
				CHECK(buffer[i] == (unsigned char)((offset + i) % 251));
		}
	}
	CHECK(fsimg_reader_next(f->reader, &entry, NULL) == FSIMG_DONE);
	fsimg_reader_free(f->reader);
	f->reader = NULL;
}

static void
emit_minimize_image(exfat_fixture_t *f, fsimg_writer_t *writer,
    fsimg_plan_info_t *info)
{
	const fsimg_plan_t *plan;
	fsimg_io_ops_t ops;
	unsigned char *image;

	CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
	CHECK(fsimg_plan_get_info(plan, info, NULL) == FSIMG_OK);
	image = realloc(f->image, (size_t)info->volume_bytes);
	CHECK(image != NULL);
	f->image = image;
	f->length = info->volume_bytes;
	memset(f->image, 0xa5, (size_t)f->length);
	fsimg_io_free(f->io);
	fsimg_io_ops_init(&ops);
	ops.get_size = image_size;
	ops.read_at = image_read;
	ops.write_at = image_write;
	ops.zero_range = image_zero;
	CHECK(fsimg_io_from_callbacks(f->ctx, &ops, f, &f->io, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_emit(writer, f->io, NULL) == FSIMG_OK);
}

/* Two 4 MiB files, a one-cluster root and a 3850-byte upcase table:
 * at 512 bytes, 16384+1+8+5 bitmap clusters, 129 FAT sectors and 24 boot
 * sectors give 8474112 bytes. At 4096 bytes, 2048+1+1+1 clusters and a
 * 17-sector FAT aligned after the boot give 8425472 bytes. Larger units
 * add more slack than they save in the table.
 */
static void
test_minimize_large_and_tiny_files(void)
{
	exfat_fixture_t f;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_plan_info_t info[3];
	unsigned char *reference = NULL;
	uint64_t size;
	unsigned count;

	for (unsigned tiny = 0; tiny < 2; tiny++) {
		size = tiny ? 1 : 4194304;
		count = tiny ? 256 : 2;
		for (unsigned pass = 0; pass < 3; pass++) {
			fixture_new(&f);
			CHECK(fsimg_test_meta_cache(f.ctx, pass == 2 ? 32 : 1, NULL) == FSIMG_OK);
			fsimg_write_options_init(&options);
			options.flags |= FSIMG_WRITE_REPRODUCIBLE;
			if (pass != 0)
				options.flags |= FSIMG_WRITE_MINIMIZE;
			CHECK(fsimg_writer_new(f.ctx, "exfat", &options, &writer, NULL) == FSIMG_OK);
			add_minimize_files(writer, count, size, pass == 2);
			emit_minimize_image(&f, writer, &info[pass]);
			CHECK(info[pass].allocation_unit_bytes == (tiny || pass == 0 ? 512 : 4096));
			CHECK(info[pass].volume_bytes == (tiny ? 1048576 :
			    pass == 0 ? 8474112 : 8425472));
			if (!tiny && pass != 0)
				CHECK(info[pass].allocation_units == 2051);
			check_minimize_image(&f, &info[pass], count, size);
			if (pass == (tiny ? 0 : 1)) {
				reference = malloc((size_t)f.length);
				CHECK(reference != NULL);
				bcopy(f.image, reference, (size_t)f.length);
			} else if (pass != 0) {
				CHECK(bcmp(f.image, reference, (size_t)f.length) == 0);
			}
			fsimg_writer_free(writer);
			fixture_free(&f);
		}
		CHECK(info[1].scratch_bytes == info[0].scratch_bytes);
		if (!tiny)
			CHECK(info[1].volume_bytes < info[0].volume_bytes);
		free(reference);
	}
}

static void
test_minimize_constraints_and_limits(void)
{
	/* Measure and repeat default planning at its work limit; minimization
	 * exceeds that limit but fits the same memory and scratch peaks. The
	 * last pass fixes the cluster and adds a free-space requirement.
	 */
	exfat_fixture_t f;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_plan_info_t info;
	fsimg_stats_t stats;
	const fsimg_plan_t *plan;
	fsimg_error_t error;
	uint64_t before, work = 0, scratch = 0, memory = 0, planned_scratch = 0;

	for (unsigned pass = 0; pass < 5; pass++) {
		fixture_new(&f);
		CHECK(fsimg_test_meta_cache(f.ctx, 1, NULL) == FSIMG_OK);
		fsimg_write_options_init(&options);
		if (pass >= 2)
			options.flags |= FSIMG_WRITE_MINIMIZE;
		if (pass == 4) {
			options.allocation_unit_bytes = 8192;
			options.min_free_bytes = 12345;
		}
		CHECK(fsimg_writer_new(f.ctx, "exfat", &options, &writer, NULL) == FSIMG_OK);
		add_minimize_files(writer, 2, 1, false);
		before = writer->session.progress.work;
		if (pass == 1 || pass == 2)
			f.ctx->options.max_work = before + work;
		if (pass == 3) {
			f.ctx->options.memory_bytes = memory;
			f.ctx->options.scratch_bytes = scratch;
		}
		if (pass == 2) {
			CHECK(fsimg_writer_plan(writer, &plan, &error) == FSIMG_ELIMIT);
			CHECK(error.resource == FSIMG_RESOURCE_WORK && plan == NULL);
		} else {
			CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
			CHECK(fsimg_plan_get_info(plan, &info, NULL) == FSIMG_OK);
			if (pass == 0) {
				work = writer->session.progress.work - before;
				CHECK(fsimg_ctx_get_stats(f.ctx, &stats, NULL) == FSIMG_OK);
				memory = stats.memory_peak;
				scratch = stats.scratch_peak;
				planned_scratch = info.scratch_bytes;
			}
			if (pass == 3) {
				CHECK(info.scratch_bytes == planned_scratch);
				CHECK(writer->session.progress.work - before == work + 16);
			}
			if (pass == 4) {
				CHECK(info.allocation_unit_bytes == 8192 && info.free_bytes >= 12345);
				emit_minimize_image(&f, writer, &info);
				check_minimize_image(&f, &info, 2, 1);
			}
		}
		fsimg_writer_free(writer);
		fixture_free(&f);
	}
}

static void
emit_minimized_external(const char *path)
{
	exfat_fixture_t f;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;
	fsimg_plan_info_t info;
	int fd;

	fixture_new(&f);
	fsimg_write_options_init(&options);
	options.flags |= FSIMG_WRITE_MINIMIZE | FSIMG_WRITE_REPRODUCIBLE;
	CHECK(fsimg_writer_new(f.ctx, "exfat", &options, &writer, NULL) == FSIMG_OK);
	add_minimize_files(writer, 2, 4194304, false);
	emit_minimize_image(&f, writer, &info);
	CHECK(info.volume_bytes == 8425472 && info.allocation_unit_bytes == 4096);
	check_minimize_image(&f, &info, 2, 4194304);
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd != -1);
	CHECK(write(fd, f.image, (size_t)f.length) == (ssize_t)f.length);
	CHECK(close(fd) == 0);
	fsimg_writer_free(writer);
	fixture_free(&f);
}

/* Plan only: an 8 GiB zero file needs 16781323 clusters at 512 bytes,
 * above 0x00fffffe. The default advances to 1024 bytes. Minimization ties
 * at 64/128 KiB: at 64 KiB the 131075 heap clusters plus nine units
 * before the heap give 8590721024 bytes. A fixed 512-byte unit
 * is the largest permitted candidate and may exceed the recommendation.
 */
static void
test_minimize_recommended_cluster_count(void)
{
	exfat_fixture_t f;
	fsimg_write_options_t options;
	fsimg_writer_t *writer;
	fsimg_entry_t entry = { .path = "/ZERO", .kind = FSIMG_ENTRY_FILE,
	    .size = UINT64_C(8589934592) };
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };
	fsimg_plan_info_t info;
	const fsimg_plan_t *plan;

	for (unsigned scenario = 0; scenario < 3; scenario++) {
		fixture_new(&f);
		fsimg_write_options_init(&options);
		if (scenario != 0)
			options.flags |= FSIMG_WRITE_MINIMIZE;
		if (scenario == 2)
			options.allocation_unit_bytes = 512;
		CHECK(fsimg_writer_new(f.ctx, "exfat", &options, &writer, NULL) == FSIMG_OK);
		CHECK(fsimg_writer_add(writer, &entry, &zero, NULL) == FSIMG_OK);
		CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
		CHECK(fsimg_plan_get_info(plan, &info, NULL) == FSIMG_OK);
		if (scenario == 0) {
			CHECK(info.allocation_unit_bytes == 1024);
			CHECK(info.allocation_units == 8389638 && info.volume_bytes == 8624561152);
		} else if (scenario == 1) {
			CHECK(info.allocation_unit_bytes == 65536);
			CHECK(info.allocation_units == 131075 && info.volume_bytes == 8590721024);
		} else {
			CHECK(info.allocation_unit_bytes == 512);
			CHECK(info.allocation_units == 16781323 && info.volume_bytes == 8659175424);
		}
		fsimg_writer_free(writer);
		fixture_free(&f);
	}
}

/* Plan only: scan-derived tie for a zero file of 16777212 * 8 MiB.
 * At 8 MiB, file/root/upcase/bitmap need 16777212 + 1 + 1 + 1 clusters;
 * the FAT and boot region align to nine more units before the heap.
 * At 16 MiB, those counts are 8388606 + 1 + 1 + 1, with three units before
 * the heap. Both volumes are 140737555464192 bytes, the global minimum
 * over the legal units. Only the smaller unit exceeds 0x00fffffe clusters,
 * so the recommendation breaks the tie in favor of 16 MiB.
 */
static void
test_minimize_tie_prefers_recommended_cluster_count(void)
{
	typedef struct recommendation_tie_case {
		uint32_t requested_unit;
		uint32_t expected_unit;
		uint64_t expected_clusters;
	} recommendation_tie_case_t;
	static const recommendation_tie_case_t cases[] = {
		{ .requested_unit = 8388608, .expected_unit = 8388608,
		    .expected_clusters = 16777215 },
		{ .requested_unit = 16777216, .expected_unit = 16777216,
		    .expected_clusters = 8388609 },
		{ .expected_unit = 16777216, .expected_clusters = 8388609 }
	};
	exfat_fixture_t f;
	fsimg_write_options_t options;
	fsimg_writer_t *writer;
	fsimg_entry_t entry = { .path = "/ZERO", .kind = FSIMG_ENTRY_FILE,
	    .size = UINT64_C(140737454800896) };
	fsimg_source_t zero = { .kind = FSIMG_SOURCE_ZERO };
	fsimg_plan_info_t info;
	const fsimg_plan_t *plan;

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		fixture_new(&f);
		fsimg_write_options_init(&options);
		options.flags |= FSIMG_WRITE_MINIMIZE;
		options.allocation_unit_bytes = cases[i].requested_unit;
		CHECK(fsimg_writer_new(f.ctx, "exfat", &options, &writer, NULL) == FSIMG_OK);
		CHECK(fsimg_writer_add(writer, &entry, &zero, NULL) == FSIMG_OK);
		CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
		CHECK(fsimg_plan_get_info(plan, &info, NULL) == FSIMG_OK);
		CHECK(info.volume_bytes == UINT64_C(140737555464192));
		CHECK(info.allocation_unit_bytes == cases[i].expected_unit);
		CHECK(info.allocation_units == cases[i].expected_clusters);
		CHECK((info.allocation_units > UINT64_C(0x00fffffe)) == (i == 0));
		fsimg_writer_free(writer);
		fixture_free(&f);
	}
}

static void
seal_identity_boot_region(exfat_fixture_t *f, unsigned sector)
{
	unsigned char *region = f->image + sector * 512;
	uint32_t checksum = 0;

	for (size_t i = 0; i < 11 * 512; i++) {
		if (i == 106 || i == 107 || i == 112)
			continue;
		checksum = (checksum >> 1) | (checksum << 31);
		checksum += region[i];
	}
	for (unsigned i = 0; i < 512; i += 4)
		put32(region + 11 * 512 + i, checksum);
}

static void
check_exfat_assumed_identity(exfat_fixture_t *f, const char *message)
{
	fsimg_read_options_t options;
	fsimg_verify_report_t report;
	fsimg_error_t error;
	const fsimg_entry_t *entry;
	unsigned char data[1024], expected[1024];
	size_t count;

	fsimg_read_options_init(&options);
	options.format = "exfat";
	options.flags = FSIMG_READ_ASSUME_IDENTITY;
	CHECK(fsimg_reader_open(f->ctx, f->io, &options, &f->reader,
	    &error) == FSIMG_OK);
	CHECK(fsimg_reader_next(f->reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Data.bin") == 0);
	CHECK(entry->size == sizeof(data));
	CHECK(fsimg_reader_read_at(f->reader, 0, data, sizeof(data), &count,
	    NULL) == FSIMG_OK);
	CHECK(count == sizeof(data));
	bzero(expected, sizeof(expected));
	for (size_t i = 0; i < 512; i++)
		expected[i] = (unsigned char)(i * 37);
	expected[512] = 0x7b;
	CHECK(bcmp(data, expected, sizeof(data)) == 0);
	CHECK(fsimg_reader_next(f->reader, &entry, NULL) == FSIMG_DONE);
	CHECK(entry == NULL);
	fsimg_reader_free(f->reader);
	f->reader = NULL;
	CHECK(fsimg_reader_open(f->ctx, f->io, &options, &f->reader,
	    NULL) == FSIMG_OK);
	CHECK(fsimg_verify(f->reader, 0, &report, &error) == FSIMG_ECORRUPT);
	CHECK(!report.complete);
	CHECK(strcmp(error.message, message) == 0);
}

static void
test_exfat_assumed_identity_reads_volume_without_jump(void)
{
	exfat_fixture_t f;
	fsimg_read_options_t options;
	fsimg_error_t error;

	fixture_new(&f);
	bzero(f.image, 3);
	seal_identity_boot_region(&f, 0);
	fsimg_read_options_init(&options);
	options.format = "exfat";
	CHECK(fsimg_reader_open(f.ctx, f.io, &options, &f.reader,
	    &error) == FSIMG_EFORMAT);
	check_exfat_assumed_identity(&f, "exfat identity was assumed: "
	    "the main boot sector lacks the exFAT jump, name or boot signature");
	fixture_free(&f);
}

static void
test_exfat_assumed_identity_reads_volume_without_backup_signature(void)
{
	exfat_fixture_t f;

	fixture_new(&f);
	bzero(f.image + 12 * 512 + 510, 2);
	seal_identity_boot_region(&f, 12);
	check_exfat_assumed_identity(&f, "exfat identity was assumed: "
	    "the backup boot sector lacks the exFAT jump, name or boot signature");
	fixture_free(&f);
}

static void
test_exfat_assumed_identity_rejects_invalid_boot_checksum(void)
{
	exfat_fixture_t f;
	fsimg_read_options_t options;
	fsimg_error_t error;

	fixture_new(&f);
	bzero(f.image, 3);
	fsimg_read_options_init(&options);
	options.format = "exfat";
	options.flags = FSIMG_READ_ASSUME_IDENTITY;
	CHECK(fsimg_reader_open(f.ctx, f.io, &options, &f.reader,
	    &error) == FSIMG_ECORRUPT);
	CHECK(strcmp(error.message, "invalid exFAT boot checksum") == 0);
	fixture_free(&f);
}

static void
test_exfat_assumed_identity_rejects_nonzero_must_be_zero(void)
{
	exfat_fixture_t f;
	fsimg_read_options_t options;
	fsimg_error_t error;

	fixture_new(&f);
	bzero(f.image, 3);
	f.image[11] = 1;
	seal_identity_boot_region(&f, 0);
	fsimg_read_options_init(&options);
	options.format = "exfat";
	options.flags = FSIMG_READ_ASSUME_IDENTITY;
	CHECK(fsimg_reader_open(f.ctx, f.io, &options, &f.reader,
	    &error) == FSIMG_ECORRUPT);
	CHECK(strcmp(error.message, "nonzero exFAT MustBeZero bytes") == 0);
	fixture_free(&f);
}

static void
test_exfat_intact_volume_with_assume_identity_verifies(void)
{
	exfat_fixture_t f;
	fsimg_read_options_t options;
	fsimg_verify_report_t report;

	fixture_new(&f);
	fsimg_read_options_init(&options);
	options.format = "exfat";
	options.flags = FSIMG_READ_ASSUME_IDENTITY;
	CHECK(fsimg_reader_open(f.ctx, f.io, &options, &f.reader,
	    NULL) == FSIMG_OK);
	CHECK(fsimg_verify(f.reader, 0, &report, NULL) == FSIMG_OK);
	CHECK(report.complete);
	fixture_free(&f);
}

/* Truncation fixtures retain the declared geometry and shorten only the I/O
 * view. The original file uses two fragments and has a zero-filled tail.
 */
static void
truncated_view(exfat_fixture_t *f, uint64_t length)
{
	fsimg_io_ops_t ops;

	fsimg_reader_free(f->reader);
	f->reader = NULL;
	fsimg_io_free(f->io);
	f->io = NULL;
	f->length = length;
	fsimg_io_ops_init(&ops);
	ops.read_at = image_read;
	ops.get_size = image_size;
	CHECK(fsimg_io_from_callbacks(f->ctx, &ops, f, &f->io, NULL) == FSIMG_OK);
}

static void
truncated_reopen(exfat_fixture_t *f)
{
	fsimg_error_t error;
	fsimg_status_t status;

	truncated_view(f, f->length);
	status = fsimg_reader_open(f->ctx, f->io, NULL, &f->reader, &error);
	if (status != FSIMG_OK)
		fprintf(stderr, "slice %" PRIu64 ": %s\n", f->length, error.message);
	CHECK(status == FSIMG_OK);
}

static void
truncated_remove_output(exfat_fixture_t *f)
{
	const char *names[] = { "out/Data.bin", "out/Good.bin" };

	for (unsigned i = 0; i < 2; i++)
		CHECK(unlinkat(f->scratch, names[i], 0) == 0 || errno == ENOENT);
	CHECK(unlinkat(f->scratch, "out", AT_REMOVEDIR) == 0);
}

/* Keep the bitmap and upcase table inside a two-MiB prefix, but let the FAT
 * address almost 200 MiB of heap. The alternating chain cannot coalesce.
 */
static void
truncated_resource_fixture(exfat_fixture_t *f, bool directory)
{
	const unsigned fat_sectors = 3072, heap = 24 + fat_sectors;
	const unsigned clusters = fat_sectors * 128 - 2;
	const unsigned bitmap_clusters = (clusters + 4095) / 4096;
	const unsigned root_cluster = 2 + bitmap_clusters + 256;
	const unsigned first = root_cluster + 1;
	unsigned char boot[24 * 512], set[96];
	unsigned char *fat, *bitmap, *upcase, *root, *stream;
	uint32_t low = first + 8, high = clusters + 1, current = first;
	uint32_t length = clusters - (first - 2);

	fixture_new(f);
	bcopy(f->image, boot, sizeof(boot));
	bcopy(file_set(f), set, sizeof(set));
	free(f->image);
	f->length = 2 * 1048576;
	f->image = calloc(1, (size_t)f->length);
	CHECK(f->image != NULL);
	bcopy(boot, f->image, sizeof(boot));
	put64(f->image + 72, heap + clusters);
	put32(f->image + 84, fat_sectors);
	put32(f->image + 88, heap);
	put32(f->image + 92, clusters);
	put32(f->image + 96, root_cluster);
	fat = f->image + 24 * 512;
	bitmap = f->image + heap * 512;
	upcase = bitmap + bitmap_clusters * 512;
	root = f->image + (heap + root_cluster - 2) * 512;
	put32(fat, 0xfffffff8);
	put32(fat + 4, UINT32_MAX);
	for (unsigned c = 2; c < root_cluster; c++)
		put32(fat + c * 4, c == 1 + bitmap_clusters || c == root_cluster - 1 ?
		    UINT32_MAX : c + 1);
	put32(fat + root_cluster * 4, UINT32_MAX);
	memset(bitmap, 0xff, bitmap_clusters * 512);
	for (unsigned i = 0; i < 65536; i++)
		put16(upcase + i * 2, (uint16_t)(i >= 'a' && i <= 'z' ? i - 32 : i));
	root[0] = 0x81;
	put32(root + 20, 2);
	put64(root + 24, (clusters + 7) / 8);
	root[32] = 0x82;
	put32(root + 36, rotate_sum(upcase, 131072, 32));
	put32(root + 52, 2 + bitmap_clusters);
	put64(root + 56, 131072);
	stream = root + 64;
	bcopy(set, stream, sizeof(set));
	put16(stream + 4, directory ? 16 : 32);
	put32(stream + 52, first);
	put64(stream + 40, (uint64_t)length * 512);
	put64(stream + 56, (uint64_t)length * 512);
	fix_set_at(stream);
	/* Eight contiguous stored clusters satisfy the cursor's first window;
	 * its end marker must then avoid the rest of the fragmented allocation.
	 */
	for (unsigned k = 1; k < length; k++) {
		uint32_t next;

		if (k < 8)
			next = current + 1;
		else
			next = (k & 1) == 0 ? high-- : low++;

		put32(fat + current * 4, next);
		current = next;
	}
	put32(fat + current * 4, UINT32_MAX);
	fix_boot(f);
	truncated_view(f, f->length);
}

static void
check_truncated_chain_resource(bool directory, bool limited)
{
	exfat_fixture_t f;
	fsimg_options_t options;
	fsimg_stats_t before, after;
	fsimg_error_t error = {0};
	const fsimg_entry_t *entry;
	fsimg_status_t status, listing_status;
	uint64_t stored, storage_bound, work_limit;
	unsigned entries = 0;
	unsigned char byte;
	size_t count;

	truncated_resource_fixture(&f, directory);
	fsimg_io_free(f.io);
	fsimg_ctx_free(f.ctx);
	f.io = NULL;
	f.ctx = NULL;
	stored = f.length / 512 - fsimg_load_le32(f.image + 88);
	/* One extent per stored cluster, the heap bitset, and 96 pages cover
	 * fixed reader/upcase state, directory sorting and store page rounding.
	 * The work allowance includes decoding all 65536 upcase entries.
	 */
	storage_bound = stored * 32 +
	    ((uint64_t)fsimg_load_le32(f.image + 92) + 7) / 8 + 96 * 4096;
	work_limit = f.length / 512 * 32;
	fsimg_options_init(&options);
	options.scratch_directory_fd = f.scratch;
	options.max_work = limited ? work_limit : 0;
	CHECK(fsimg_ctx_new(&options, &f.ctx, NULL) == FSIMG_OK);
	/* A small shared cache makes the storage charge include spilled pages. */
	CHECK(fsimg_test_meta_cache(f.ctx, 4, NULL) == FSIMG_OK);
	truncated_view(&f, f.length);
	CHECK(fsimg_ctx_get_stats(f.ctx, &before, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, &error) == FSIMG_OK);
	while ((status = fsimg_reader_next(f.reader, &entry, &error)) == FSIMG_OK)
		entries++;
	if (status != FSIMG_DONE)
		fprintf(stderr, "exFAT resource listing: %s (limit=%" PRIu64 ")\n",
		    error.message, work_limit);
	listing_status = status;
	if (status == FSIMG_DONE && !directory) {
		truncated_reopen(&f);
		CHECK(fsimg_reader_next(f.reader, &entry, &error) == FSIMG_OK);
		status = fsimg_reader_read_at(f.reader, 4096, &byte, 1, &count, &error);
		if (status != FSIMG_ECORRUPT)
			fprintf(stderr, "exFAT resource seek: %s\n", error.message);
		CHECK(status == FSIMG_ECORRUPT);
		CHECK(count == 0 && strstr(error.message, "truncated") != NULL);
	}
	CHECK(fsimg_ctx_get_stats(f.ctx, &after, NULL) == FSIMG_OK);
	if (!limited) {
		uint64_t growth = after.scratch_peak - before.scratch_peak +
		    after.memory_peak - before.memory_peak;

		if (growth >= storage_bound)
			fprintf(stderr, "exFAT storage growth=%" PRIu64 ", bound=%" PRIu64 "\n",
			    growth, storage_bound);
		CHECK(growth < storage_bound);
	}
	CHECK(listing_status == FSIMG_DONE && entries == 1);
	fixture_free(&f);
}

static void
test_truncated_directory_storage_bound(void)
{
	check_truncated_chain_resource(true, false);
}

static void
test_truncated_directory_work_bound(void)
{
	check_truncated_chain_resource(true, true);
}

static void
test_truncated_file_storage_bound(void)
{
	check_truncated_chain_resource(false, false);
}

static void
test_truncated_file_work_bound(void)
{
	check_truncated_chain_resource(false, true);
}

/* Each stream declares almost 200 MiB but only its first cluster is stored.
 * Bitmap work follows stored clusters, not declared length. One stream lists
 * successfully; multiple streams sharing that cluster stop at the second claim.
 */
static void
make_truncated_contiguous_files(exfat_fixture_t *f, unsigned files)
{
	const unsigned root_clusters = 26;
	const uint64_t work_limit = 500000;
	fsimg_options_t options;
	fsimg_error_t error = {0};
	unsigned char set[96], *root, *fat;
	uint32_t heap, clusters, first, root_cluster;

	truncated_resource_fixture(f, false);
	heap = fsimg_load_le32(f->image + 88);
	clusters = fsimg_load_le32(f->image + 92);
	root_cluster = fsimg_load_le32(f->image + 96);
	first = root_cluster + root_clusters;
	root = f->image + (heap + root_cluster - 2) * 512;
	fat = f->image + 24 * 512;
	bcopy(root + 64, set, sizeof(set));
	bzero(root + 64, root_clusters * 512 - 64);
	for (unsigned c = root_cluster; c < first; c++)
		put32(fat + c * 4, c + 1 < first ? c + 1 : UINT32_MAX);
	for (unsigned i = 0; i < files; i++) {
		char name[9];
		unsigned char *raw = root + 64 + i * sizeof(set);

		bcopy(set, raw, sizeof(set));
		CHECK(snprintf(name, sizeof(name), "F%07u", i) == 8);
		put_name(raw, name);
		raw[33] = 3; /* NoFatChain. */
		put32(raw + 52, first);
		put64(raw + 40, (uint64_t)(clusters + 2 - first) * 512);
		put64(raw + 56, (uint64_t)(clusters + 2 - first) * 512);
		fix_set_at(raw);
	}
	fsimg_io_free(f->io);
	f->io = NULL;
	fsimg_ctx_free(f->ctx);
	fsimg_options_init(&options);
	options.scratch_directory_fd = f->scratch;
	options.max_work = work_limit;
	CHECK(fsimg_ctx_new(&options, &f->ctx, NULL) == FSIMG_OK);
	truncated_view(f, (uint64_t)(heap + first - 1) * 512);
	CHECK(fsimg_reader_open(f->ctx, f->io, NULL, &f->reader, &error) == FSIMG_OK);
}

static void
test_truncated_contiguous_work_bound(void)
{
	exfat_fixture_t f;
	fsimg_error_t error = {0};
	const fsimg_entry_t *entry;
	fsimg_status_t status;
	uint64_t before, work;
	char expected[128];
	unsigned entries = 0;

	make_truncated_contiguous_files(&f, 128);
	before = f.reader->session.progress.work;
	while ((status = fsimg_reader_next(f.reader, &entry, &error)) == FSIMG_OK)
		entries++;
	work = f.reader->session.progress.work - before;
	snprintf(expected, sizeof(expected),
	    "exFAT cluster %" PRIu32 " is claimed by more than one owner",
	    fsimg_load_le32(f.image + 96) + 26);
	check_listing_claim("truncated contiguous listing", status, &error,
	    expected);
	CHECK(entries == 1);
	/* Reading the 26 root clusters and the two stored-cluster claims costs
	 * about 4300 units; two declared-heap scans would cost about 98000.
	 */
	if (work >= 10000)
		fprintf(stderr, "truncated contiguous listing: expected work < "
		    "10000, actual %" PRIu64 "\n", work);
	CHECK(work < 10000);
	fixture_free(&f);
}

static void
test_truncated_single_contiguous_work_bound(void)
{
	const uint64_t work_bound = 3000;
	exfat_fixture_t f;
	fsimg_error_t error = {0};
	const fsimg_entry_t *entry;
	fsimg_status_t status;
	uint64_t before, work;
	unsigned entries = 0;

	make_truncated_contiguous_files(&f, 1);
	before = f.reader->session.progress.work;
	while ((status = fsimg_reader_next(f.reader, &entry, &error)) == FSIMG_OK)
		entries++;
	work = f.reader->session.progress.work - before;
	if (status != FSIMG_DONE)
		fprintf(stderr, "single truncated contiguous listing: %s\n",
		    error.message);
	CHECK(status == FSIMG_DONE);
	CHECK(entries == 1);
	/* Only one stored file cluster needs bitmap and claim checks. A scan
	 * of the declared heap instead costs about 393214 / 8 = 49152 units.
	 */
	if (work >= work_bound)
		fprintf(stderr, "single truncated contiguous listing: "
		    "expected work < %" PRIu64 ", actual %" PRIu64 "\n",
		    work_bound, work);
	CHECK(work < work_bound);
	fixture_free(&f);
}

static void
truncated_contiguous_file(exfat_fixture_t *f, bool absent)
{
	unsigned char *set, *bitmap;

	fixture_new(f);
	set = file_set(f);
	set[33] = 3;
	put64(set + 40, 1536);
	put64(set + 56, 1536);
	fix_set(f);
	bitmap = f->image + cluster_offset(2);
	memset(bitmap, 0xff, (HEAP_CLUSTERS + 7) / 8);
	truncated_view(f, cluster_offset(FILE_CLUSTER + (absent ? 0 : 1)));
	open_file(f);
}

static void
check_truncated_contiguous_file(uint64_t offset, bool absent)
{
	exfat_fixture_t f;
	fsimg_error_t error = {0};
	unsigned char bytes[512], byte = 0xa5;
	size_t count;

	truncated_contiguous_file(&f, absent);
	if (!absent) {
		CHECK(fsimg_reader_read_at(f.reader, 0, bytes, sizeof(bytes),
		    &count, &error) == FSIMG_OK);
		CHECK(count == sizeof(bytes));
		CHECK(bcmp(bytes, f.image + cluster_offset(FILE_CLUSTER), count) == 0);
	}
	CHECK(fsimg_reader_read_at(f.reader, offset, &byte, 1, &count,
	    &error) == FSIMG_ECORRUPT);
	CHECK(count == 0 && byte == 0xa5);
	CHECK(strstr(error.message, "truncated") != NULL);
	fixture_free(&f);
}

static void
test_truncated_contiguous_file_read(void)
{
	check_truncated_contiguous_file(512, false);
}

static void
test_truncated_contiguous_file_seek(void)
{
	check_truncated_contiguous_file(1024, false);
}

static void
test_truncated_contiguous_file_absent(void)
{
	check_truncated_contiguous_file(0, true);
}

/* The second cluster can be wholly absent or partially stored. A partial
 * cluster remains part of the read window and cannot hide behind a marker.
 */
static void
check_truncated_directory_length(bool contiguous, bool marker,
    uint64_t declared, unsigned surviving, unsigned partial)
{
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_error_t error = {0};
	fsimg_status_t status;
	unsigned char *set, *fat, *bitmap, *directory;
	unsigned entries = 0;
	bool overallocated;

	fixture_new(&f);
	set = file_set(&f);
	put16(set + 4, 16);
	set[33] = contiguous ? 3 : 1;
	put64(set + 40, declared);
	put64(set + 56, declared);
	fix_set(&f);
	fat = f.image + 24 * 512;
	for (unsigned i = 0; i < surviving; i++)
		put32(fat + (FILE_CLUSTER + i) * 4, FILE_CLUSTER + i + 1);
	bitmap = f.image + cluster_offset(2);
	memset(bitmap, 0xff, (HEAP_CLUSTERS + 7) / 8);
	directory = f.image + cluster_offset(FILE_CLUSTER);
	bzero(directory, surviving * 512 + partial);
	if (!marker) {
		for (unsigned slot = 0; slot < surviving * 16; slot++)
			directory[slot * 32] = 0x01;
	}
	/* Retain declared geometry while shortening the physical view. */
	f.length = cluster_offset(FILE_CLUSTER + surviving) + partial;
	truncated_reopen(&f);
	while ((status = fsimg_reader_next(f.reader, &entry, &error)) == FSIMG_OK)
		entries++;
	overallocated = (uint64_t)surviving * 512 > declared;
	if (marker && partial == 0 && !overallocated) {
		CHECK(status == FSIMG_DONE);
		CHECK(entries == 1);
	} else {
		CHECK(status == FSIMG_ECORRUPT);
		if (overallocated)
			CHECK(strstr(error.message, "truncated") == NULL);
		else if (partial == 0)
			CHECK(strstr(error.message, "truncated") != NULL);
	}
	fixture_free(&f);
}

static void
test_truncated_contiguous_directory_marker(void)
{
	check_truncated_directory_length(true, true, 1536, 1, 0);
}

static void
test_truncated_contiguous_directory_no_marker(void)
{
	check_truncated_directory_length(true, false, 1536, 1, 0);
}

static void
test_truncated_directory_exceeds_declared_length(void)
{
	check_truncated_directory_length(false, true, 512, 2, 0);
}

static void
test_truncated_directory_declared_length_survives(void)
{
	check_truncated_directory_length(false, true, 1536, 1, 0);
}

static void
test_truncated_directory_partial_cluster(void)
{
	check_truncated_directory_length(false, true, 1536, 1, 100);
}

static void
truncated_stopped_file(exfat_fixture_t *f)
{
	unsigned char *set, *good, *fat, *bitmap;
	const unsigned missing = FILE_CLUSTER + 4;

	fixture_new(f);
	set = file_set(f);
	good = set + 96;
	fat = f->image + 24 * 512;
	bitmap = f->image + cluster_offset(2);
	put64(set + 40, 1536);
	put64(set + 56, 1536);
	put32(fat + FILE_CLUSTER * 4, missing);
	put32(fat + missing * 4, FILE_CLUSTER + 2);
	put32(fat + (FILE_CLUSTER + 2) * 4, UINT32_MAX);
	bitmap[(missing - 2) / 8] |= (unsigned char)(1u << ((missing - 2) % 8));
	bitmap[(FILE_CLUSTER - 1) / 8] |= (unsigned char)(1u << ((FILE_CLUSTER - 1) % 8));
	fix_set(f);
	bcopy(set, good, 96);
	put_name(good, "Good.bin");
	put32(good + 52, FILE_CLUSTER + 1);
	put64(good + 40, 4);
	put64(good + 56, 4);
	fix_set_at(good);
	put32(fat + (FILE_CLUSTER + 1) * 4, UINT32_MAX);
	bcopy("good", f->image + cluster_offset(FILE_CLUSTER + 1), 4);
	for (unsigned part = 0; part < 3; part++) {
		const uint32_t chain[] = { FILE_CLUSTER, missing, FILE_CLUSTER + 2 };

		memset(f->image + cluster_offset(chain[part]), (int)('a' + part), 512);
	}
	f->length = cluster_offset(missing);
}

static void
check_truncated_file_stop(uint64_t offset, bool short_chain, uint64_t initialized)
{
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_error_t error = {0};
	unsigned char byte = 0xa5;
	size_t count;

	truncated_stopped_file(&f);
	/* An EOC at the missing cluster cannot establish the declared length. */
	if (short_chain)
		put32(f.image + 24 * 512 + (FILE_CLUSTER + 4) * 4, UINT32_MAX);
	put64(file_set(&f) + 40, initialized);
	fix_set(&f);
	truncated_reopen(&f);
	CHECK(fsimg_reader_next(f.reader, &entry, &error) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Data.bin") == 0);
	if (offset >= initialized) {
		CHECK(fsimg_reader_read_at(f.reader, offset, &byte, 1, &count,
		    &error) == FSIMG_OK);
		CHECK(count == 1 && byte == 0);
	} else {
		CHECK(fsimg_reader_read_at(f.reader, offset, &byte, 1, &count,
		    &error) == FSIMG_ECORRUPT);
		CHECK(count == 0 && byte == 0xa5);
		CHECK(strstr(error.message, "truncated") != NULL);
	}
	fixture_free(&f);
}

static void
test_truncated_file_read_at_stop(void)
{
	check_truncated_file_stop(512, false, 1536);
}

static void
test_truncated_file_seek_after_stop(void)
{
	check_truncated_file_stop(1024, false, 1536);
}

static void
test_truncated_file_length_after_stop(void)
{
	check_truncated_file_stop(1024, true, 1536);
}

/* Bytes at or past ValidDataLength are zeros without consulting allocation,
 * including when the allocation extends beyond the image.
 */
static void
test_truncated_uninitialized_read_at_stop(void)
{
	check_truncated_file_stop(512, false, 512);
}

static void
test_truncated_uninitialized_seek_after_stop(void)
{
	check_truncated_file_stop(1024, false, 0);
}

/* Root discovery and child preparation must both stop after a real end
 * marker. With no marker, slots in the stop cluster must report truncation.
 * The missing FAT entry is free to prove that it is never followed.
 */
static void
check_truncated_directory_stop(bool root, bool marker)
{
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_error_t error = {0};
	fsimg_status_t status;
	unsigned char *directory, *set, *bitmap;
	unsigned first_slot;
	uint32_t start;
	const unsigned missing = FILE_CLUSTER + 4;

	fixture_new(&f);
	set = file_set(&f);
	start = root ? ROOT_CLUSTER : FILE_CLUSTER;
	directory = f.image + cluster_offset(start);
	first_slot = root ? 6 : 0;
	if (!root) {
		put16(set + 4, 16);
		put64(set + 40, 1536);
		put64(set + 56, 1536);
		fix_set(&f);
		bzero(directory, 512);
	}
	put32(f.image + 24 * 512 + start * 4, missing);
	put32(f.image + 24 * 512 + missing * 4, 0);
	bitmap = f.image + cluster_offset(2);
	bitmap[(missing - 2) / 8] |= (unsigned char)(1u << ((missing - 2) % 8));
	if (!marker) {
		for (unsigned slot = first_slot; slot < 16; slot++)
			directory[slot * 32] = 0x01; /* Inactive entries, no end marker. */
	}
	f.length = cluster_offset(missing);
	truncated_view(&f, f.length);
	status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, &error);
	if (status == FSIMG_OK) {
		while ((status = fsimg_reader_next(f.reader, &entry, &error)) == FSIMG_OK)
			continue;
	}
	CHECK(status == (marker ? FSIMG_DONE : FSIMG_ECORRUPT));
	if (!marker)
		CHECK(strstr(error.message, "truncated") != NULL);
	fixture_free(&f);
}

static void
test_truncated_root_end_marker(void)
{
	check_truncated_directory_stop(true, true);
}

static void
test_truncated_root_slots_after_stop(void)
{
	check_truncated_directory_stop(true, false);
}

static void
test_truncated_directory_end_marker(void)
{
	check_truncated_directory_stop(false, true);
}

static void
test_truncated_directory_slots_after_stop(void)
{
	check_truncated_directory_stop(false, false);
}

/* Complete and shortened views use identical chains and bytes. Full
 * verification on the complete view proves the fixture is well formed.
 */
static void
check_truncated_chain_control(bool complete)
{
	exfat_fixture_t f;
	fsimg_verify_report_t report;
	const fsimg_entry_t *entry;
	fsimg_status_t status;
	unsigned char bytes[1536];
	unsigned entries = 0;
	size_t count;

	truncated_stopped_file(&f);
	if (complete)
		f.length = IMAGE_BYTES;
	truncated_reopen(&f);
	while ((status = fsimg_reader_next(f.reader, &entry, NULL)) == FSIMG_OK) {
		size_t length = entry->size == 4 ? 4 : sizeof(bytes);

		if (!complete && length > 512)
			length = 512;
		entries++;
		CHECK(fsimg_reader_read_at(f.reader, 0, bytes,
		    length, &count, NULL) == FSIMG_OK);
		if (entry->size == 4)
			CHECK(count == 4 && bcmp(bytes, "good", 4) == 0);
		else {
			CHECK(count == (complete ? 1536u : 512u));
			for (size_t i = 0; i < count; i++)
				CHECK(bytes[i] == (unsigned char)('a' + i / 512));
		}
	}
	CHECK(status == FSIMG_DONE && entries == 2);
	if (complete) {
		truncated_reopen(&f);
		CHECK(fsimg_verify(f.reader, FSIMG_VERIFY_PAYLOAD, &report, NULL) == FSIMG_OK);
		CHECK(report.complete && report.files == 2);
	}
	fixture_free(&f);
}

static void
test_truncated_chain_surviving_sibling(void)
{
	check_truncated_chain_control(false);
}

static void
test_complete_chain_control(void)
{
	check_truncated_chain_control(true);
}

static void
test_truncated_tail(void)
{
	exfat_fixture_t f;
	fsimg_volume_info_t info;
	const fsimg_entry_t *entry;
	unsigned char bytes[1024];
	size_t count;
	int fd;

	fixture_new(&f);
	f.length = cluster_offset(FILE_CLUSTER + 3);
	CHECK(f.length < 1048576);
	truncated_reopen(&f);
	CHECK(fsimg_reader_get_info(f.reader, &info, NULL) == FSIMG_OK);
	CHECK(info.volume_bytes == IMAGE_BYTES);
	CHECK(info.missing_bytes == IMAGE_BYTES - f.length);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Data.bin") == 0);
	CHECK(fsimg_reader_read_at(f.reader, 0, bytes, sizeof(bytes), &count,
	    NULL) == FSIMG_OK && count == sizeof(bytes));
	for (unsigned i = 0; i < 512; i++)
		CHECK(bytes[i] == (unsigned char)(i * 37));
	CHECK(bytes[512] == 0x7b);
	for (unsigned i = 513; i < sizeof(bytes); i++)
		CHECK(bytes[i] == 0);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_DONE);
	truncated_reopen(&f);
	CHECK(fsimg_extract_at(f.reader, f.scratch, "out", NULL, NULL) == FSIMG_OK);
	fd = openat(f.scratch, "out/Data.bin", O_RDONLY | O_NOFOLLOW);
	CHECK(fd != -1);
	CHECK(read(fd, bytes, sizeof(bytes)) == sizeof(bytes));
	for (unsigned i = 0; i < sizeof(bytes); i++)
		CHECK(bytes[i] == (i < 512 ? (unsigned char)(i * 37) :
		    i == 512 ? 0x7b : 0));
	CHECK(close(fd) == 0);
	truncated_remove_output(&f);
	fixture_free(&f);
}

static void
test_truncated_verify(void)
{
	exfat_fixture_t f;
	fsimg_verify_report_t report;
	fsimg_error_t error;
	char decimal[32];
	uint64_t calls;

	fixture_new(&f);
	f.length = cluster_offset(FILE_CLUSTER + 3);
	CHECK(snprintf(decimal, sizeof(decimal), "%" PRIu64,
	    IMAGE_BYTES - f.length) > 0);
	for (unsigned payload = 0; payload < 2; payload++) {
		truncated_reopen(&f);
		calls = f.calls;
		CHECK(fsimg_verify(f.reader, payload ? FSIMG_VERIFY_PAYLOAD : 0,
		    &report, &error) == FSIMG_ECORRUPT);
		CHECK(strstr(error.message, "truncated") != NULL);
		CHECK(strstr(error.message, decimal) != NULL);
		CHECK(!report.complete && report.files == 0 &&
		    report.directories == 0 && report.payload_bytes_read == 0);
		CHECK(f.calls == calls);
	}
	fixture_free(&f);
}

/* A second, wholly present file proves that loss is local to the selected
 * payload. Contiguous allocation lets logical size exceed the short slice
 * without allocating that many fixture bytes.
 */
static void
truncated_large_file(exfat_fixture_t *f, uint64_t initialized)
{
	unsigned char *set = file_set(f), *good = set + 96;

	set[33] = 3;
	put32(set + 52, FILE_CLUSTER + 2);
	put64(set + 40, initialized);
	put64(set + 56, 400000);
	fix_set(f);
	bcopy(set, good, 96);
	put_name(good, "Good.bin");
	put32(good + 52, FILE_CLUSTER);
	put64(good + 40, 4);
	put64(good + 56, 4);
	fix_set_at(good);
	bcopy("good", f->image + cluster_offset(FILE_CLUSTER), 4);
	for (unsigned cluster = FILE_CLUSTER + 2;
	    cluster < FILE_CLUSTER + 2 + (400000 + 511) / 512; cluster++)
		f->image[cluster_offset(2) + (cluster - 2) / 8] |=
		    (unsigned char)(1u << ((cluster - 2) % 8));
	f->length = cluster_offset(FILE_CLUSTER + 4);
}

/* Check the complete fixture first, so an unrelated malformed file set
 * cannot masquerade as rejection of the shortened view.
 */
static void
check_complete_file_sets(exfat_fixture_t *f)
{
	const fsimg_entry_t *entry;
	uint64_t cut = f->length;
	unsigned files = 0;
	fsimg_status_t status;
	unsigned char byte;
	size_t count;

	f->length = IMAGE_BYTES;
	truncated_reopen(f);
	while ((status = fsimg_reader_next(f->reader, &entry, NULL)) == FSIMG_OK) {
		CHECK(entry->kind == FSIMG_ENTRY_FILE);
		CHECK(fsimg_reader_read_at(f->reader, entry->size - 1, &byte,
		    1, &count, NULL) == FSIMG_OK && count == 1);
		files++;
	}
	CHECK(status == FSIMG_DONE && files == 2);
	f->length = cut;
}

static void
check_truncated_file(bool over_budget)
{
	exfat_fixture_t f;
	const fsimg_entry_t *entry;
	fsimg_error_t error;
	unsigned char bytes[4];
	size_t count;

	fixture_new(&f);
	/* Good.bin precedes Data.bin's allocation; its bytes survive. */
	truncated_large_file(&f, 400000);
	if (!over_budget) {
		file_set(&f)[33] = 1;
		put32(f.image + 24 * 512 + (FILE_CLUSTER + 2) * 4, FILE_CLUSTER + 4);
		put32(f.image + 24 * 512 + (FILE_CLUSTER + 4) * 4, UINT32_MAX);
		put64(file_set(&f) + 40, 513);
		put64(file_set(&f) + 56, 1024);
		fix_set(&f);
	}
	truncated_reopen(&f);

	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Data.bin") == 0 && (!over_budget || entry->size > f.length));
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Good.bin") == 0);
	CHECK(fsimg_reader_read_at(f.reader, 0, bytes, 4, &count, NULL) == FSIMG_OK);
	CHECK(count == 4 && bcmp(bytes, "good", 4) == 0);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_DONE);
	truncated_reopen(&f);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_read_at(f.reader, over_budget ? 399999 : 512, bytes, 1, &count,
	    &error) == FSIMG_ECORRUPT);
	CHECK(strstr(error.message, "truncated") != NULL);
	truncated_reopen(&f);
	CHECK(fsimg_extract_at(f.reader, f.scratch, "out", NULL,
	    &error) == FSIMG_ECORRUPT);
	CHECK(strstr(error.message, "truncated") != NULL);
	truncated_remove_output(&f);
	fixture_free(&f);
}

static void
test_truncated_file(void)
{
	check_truncated_file(false);
}

static void
test_truncated_file_budget(void)
{
	check_truncated_file(true);
}

static void
check_truncated_initialized(uint64_t initialized, fsimg_status_t expected)
{
	exfat_fixture_t f;
	fsimg_error_t error;
	const fsimg_entry_t *entry;
	unsigned char byte = 0xff;
	size_t count;

	fixture_new(&f);
	truncated_large_file(&f, initialized);
	check_complete_file_sets(&f);
	/* The 400000-byte file fits under the default 16 times the slice, so
	 * pin the limit to the slice: the test tells lost content from a limit
	 * overrun on a truncated volume, which needs the file to exceed it.
	 */
	f.ctx->options.max_output_bytes = f.length;
	truncated_reopen(&f);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	/* The last logical byte is always synthesized, even when the last
	 * initialized byte is absent. Extraction must probe initialized data.
	 */
	CHECK(fsimg_reader_read_at(f.reader, 399999, &byte, 1, &count,
	    NULL) == FSIMG_OK && count == 1 && byte == 0);
	truncated_reopen(&f);
	CHECK(fsimg_extract_at(f.reader, f.scratch, "out", NULL, &error) == expected);
	if (expected == FSIMG_ECORRUPT)
		CHECK(strstr(error.message, "truncated") != NULL);
	truncated_remove_output(&f);
	fixture_free(&f);
}

static void
test_truncated_initialized_lost(void)
{
	check_truncated_initialized(1025, FSIMG_ECORRUPT);
}
static void
test_truncated_initialized_present(void)
{
	check_truncated_initialized(512, FSIMG_ELIMIT);
}
static void
test_truncated_initialized_zero(void)
{
	check_truncated_initialized(0, FSIMG_ELIMIT);
}

static void
test_truncated_metadata(void)
{
	typedef struct metadata_cut {
		const char	*name;
		uint64_t	 length;
		unsigned	 bitmap_cluster;
		unsigned	 upcase_cluster;
		const char	*message;
	} metadata_cut_t;
	const metadata_cut_t cases[] = {
		{ .name = "primary boot", .length = 512, .message = "truncated" },
		{ .name = "backup boot", .length = 12 * 512, .message = "truncated" },
		{ .name = "boot checksum", .length = 24 * 512 - 1, .message = "truncated" },
		{ .name = "FAT", .length = 25 * 512, .message = "truncated" },
		{ .name = "heap", .length = HEAP_SECTOR * 512 - 1,
		    .message = "image is truncated before the exFAT heap" },
		{ .name = "root directory", .length = (HEAP_SECTOR + ROOT_CLUSTER - 2) * 512 + 100,
		    .message = "truncated" },
		{ .name = "bitmap", .length = (HEAP_SECTOR + 263 - 2) * 512 + 20,
		    .bitmap_cluster = 263, .message = "truncated" },
		{ .name = "upcase", .length = (HEAP_SECTOR + 264 - 2) * 512 + 100,
		    .upcase_cluster = 264, .message = "truncated" }
	};
	exfat_fixture_t f;
	fsimg_error_t error;
	fsimg_status_t status;

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		const metadata_cut_t *cut = &cases[i];

		fixture_new(&f);
		/* Place each required table after the surviving root so that
		 * its own missing bytes, rather than a missing root, are tested.
		 */
		if (cut->bitmap_cluster != 0) {
			unsigned cluster = cut->bitmap_cluster;

			bcopy(f.image + cluster_offset(2),
			    f.image + cluster_offset(cluster), 512);
			put32(f.image + cluster_offset(ROOT_CLUSTER) + 20, cluster);
			put32(f.image + 24 * 512 + cluster * 4, UINT32_MAX);
			f.image[cluster_offset(cluster) + (cluster - 2) / 8] |=
			    (unsigned char)(1u << ((cluster - 2) % 8));
		} else if (cut->upcase_cluster != 0) {
			unsigned first = cut->upcase_cluster;

			bcopy(f.image + cluster_offset(3),
			    f.image + cluster_offset(first), 131072);
			put32(f.image + cluster_offset(ROOT_CLUSTER) + 52, first);
			for (unsigned cluster = first; cluster < first + 256; cluster++) {
				put32(f.image + 24 * 512 + cluster * 4,
				    cluster == first + 255 ? UINT32_MAX : cluster + 1);
				f.image[cluster_offset(2) + (cluster - 2) / 8] |=
				    (unsigned char)(1u << ((cluster - 2) % 8));
			}
		}
		status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, &error);
		if (status != FSIMG_OK)
			fprintf(stderr, "%s positive control: %s\n", cut->name, error.message);
		CHECK(status == FSIMG_OK);

		truncated_view(&f, cut->length);
		status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, &error);
		if (status != FSIMG_ECORRUPT || strstr(error.message, cut->message) == NULL)
			fprintf(stderr, "%s cut: %s\n", cut->name, error.message);
		CHECK(status == FSIMG_ECORRUPT);
		CHECK(strstr(error.message, cut->message) != NULL);
		CHECK(f.reader == NULL);
		fixture_free(&f);
	}
}

static void
test_truncated_bitmap_tail(void)
{
	const unsigned heap = 64, clusters = 4100, file = 4098, tail = 4101;
	const uint64_t complete = (uint64_t)(heap + clusters) * 512;
	exfat_fixture_t f;
	fsimg_volume_info_t info;
	fsimg_error_t error;
	const fsimg_entry_t *entry;
	unsigned char *image, *root, *set;

	fixture_new(&f);
	image = calloc(1, complete);
	CHECK(image != NULL);
	bcopy(f.image, image, HEAP_SECTOR * 512);
	bcopy(f.image + HEAP_SECTOR * 512, image + heap * 512,
	    IMAGE_BYTES - HEAP_SECTOR * 512);
	free(f.image);
	f.image = image;
	f.length = complete;
	put64(image + 72, heap + clusters);
	put32(image + 84, 33);
	put32(image + 88, heap);
	put32(image + 92, clusters);
	put32(image + 24 * 512 + 2 * 4, tail);
	put32(image + 24 * 512 + tail * 4, UINT32_MAX);
	/* The fragmented bitmap's second cluster holds the stored file's bit. */
	image[(heap + tail - 2) * 512] = 0x09;
	root = image + (heap + ROOT_CLUSTER - 2) * 512;
	put64(root + 24, (clusters + 7) / 8);
	set = root + 96;
	set[33] = 3;
	put32(set + 52, file);
	put64(set + 40, 512);
	put64(set + 56, 512);
	fix_set_at(set);
	fix_boot(&f);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Data.bin") == 0);
	truncated_view(&f, (uint64_t)(heap + tail - 2) * 512);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_get_info(f.reader, &info, NULL) == FSIMG_OK);
	CHECK(info.volume_bytes == complete);
	CHECK(info.missing_bytes == complete - f.length);
	CHECK(fsimg_reader_next(f.reader, &entry, &error) == FSIMG_ECORRUPT);
	CHECK(strstr(error.message, "truncated") != NULL);
	fixture_free(&f);
}

static void
test_truncated_detection(void)
{
	exfat_fixture_t f;
	const fsimg_format_variant_t *variant;

	fixture_new(&f);
	for (size_t length = 64; length < 512; length++) {
		CHECK(fsimg_exfat_format.probe(f.image, length, length,
		    &variant, NULL) == FSIMG_OK);
		CHECK(variant != NULL);
		truncated_view(&f, length);
		CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_ECORRUPT);
		CHECK(f.reader == NULL);
	}
	fixture_free(&f);
}

static void
test_truncated_declared_minimum(void)
{
	exfat_fixture_t f;

	fixture_new(&f);
	put64(f.image + 72, 2047);
	put32(f.image + 92, HEAP_CLUSTERS - 1);
	fix_boot(&f);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, NULL) == FSIMG_ECORRUPT);
	fixture_free(&f);
}

static void
test_truncated_huge_volume(void)
{
	const uint32_t fat_sectors = 2048, heap_sector = 24 + fat_sectors;
	const uint32_t clusters = fat_sectors * 512 / 4 - 2;
	const uint32_t cluster_sectors = 512, cluster_bytes = 256 * 1024;
	const uint64_t declared_sectors = heap_sector +
	    (uint64_t)clusters * cluster_sectors;
	exfat_fixture_t f;
	fsimg_volume_info_t info;
	fsimg_stats_t stats;
	fsimg_error_t error;
	fsimg_status_t status;
	const fsimg_entry_t *entry;
	unsigned char *image, *root, *set;

	fixture_new(&f);
	/* A full 1 MiB FAT describes about 64 GiB. Only the bitmap, upcase
	 * and root clusters occupy the slice, in that order after the FAT.
	 */
	f.length = heap_sector * 512 + 3 * cluster_bytes;
	CHECK(f.length <= 2 * 1024 * 1024);
	image = calloc(1, f.length);
	CHECK(image != NULL);
	bcopy(f.image, image, 24 * 512);
	bcopy(f.image + cluster_offset(3),
	    image + heap_sector * 512 + cluster_bytes, 131072);
	root = image + heap_sector * 512 + 2 * cluster_bytes;
	bcopy(f.image + cluster_offset(ROOT_CLUSTER), root, 512);
	free(f.image);
	f.image = image;
	put64(image + 72, declared_sectors);
	put32(image + 84, fat_sectors);
	put32(image + 88, heap_sector);
	put32(image + 92, clusters);
	put32(image + 96, 4);
	image[109] = 9;
	put32(image + 24 * 512, UINT32_C(0xfffffff8));
	for (unsigned cluster = 1; cluster <= 4; cluster++)
		put32(image + 24 * 512 + cluster * 4, UINT32_MAX);
	image[heap_sector * 512] = 7;
	put64(root + 24, (clusters + 7) / 8);
	/* An empty regular file makes successful enumeration observable. */
	set = root + 96;
	put32(set + 52, 0);
	put64(set + 40, 0);
	put64(set + 56, 0);
	fix_set_at(set);
	fix_boot(&f);
	f.ctx->options.memory_bytes = 2 * 1024 * 1024;
	truncated_view(&f, f.length);
	status = fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, &error);
	if (status != FSIMG_OK)
		fprintf(stderr, "huge volume open: %s\n", error.message);
	CHECK(status == FSIMG_OK);
	CHECK(fsimg_reader_get_info(f.reader, &info, NULL) == FSIMG_OK);
	CHECK(info.volume_bytes == declared_sectors * 512);
	CHECK(info.missing_bytes == declared_sectors * 512 - f.length);
	/* The first next call also allocates the directory-cluster bitset. */
	CHECK(fsimg_reader_next(f.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/Data.bin") == 0 && entry->size == 0);
	CHECK(fsimg_ctx_get_stats(f.ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.memory_peak < 2 * 1024 * 1024);
	CHECK(stats.scratch_peak < 2 * 1024 * 1024);

	/* Keep the geometry consistent while placing the FAT past the slice. */
	put32(image + 80, (uint32_t)(f.length / 512));
	put32(image + 88, (uint32_t)(f.length / 512) + fat_sectors);
	put64(image + 72, f.length / 512 + fat_sectors +
	    (uint64_t)clusters * cluster_sectors);
	fix_boot(&f);
	truncated_view(&f, f.length);
	CHECK(fsimg_reader_open(f.ctx, f.io, NULL, &f.reader, &error) == FSIMG_ECORRUPT);
	CHECK(strcmp(error.message, "image is truncated before the exFAT heap") == 0);
	CHECK(f.reader == NULL);
	fixture_free(&f);
}

static void
check_truncated_cut(exfat_fixture_t *f, uint64_t cut)
{
	const fsimg_entry_t *entry;
	fsimg_status_t status;

	truncated_view(f, cut);
	for (unsigned operation = 0; operation < 3; operation++) {
		fsimg_reader_free(f->reader);
		f->reader = NULL;
		status = fsimg_reader_open(f->ctx, f->io, NULL, &f->reader, NULL);
		CHECK(status == FSIMG_OK || status == FSIMG_ECORRUPT);
		if (status != FSIMG_OK)
			continue;
		if (operation == 1) {
			do {
				status = fsimg_reader_next(f->reader, &entry, NULL);
			} while (status == FSIMG_OK);
			CHECK(status == FSIMG_DONE || status == FSIMG_ECORRUPT);
		} else if (operation == 2) {
			status = fsimg_extract_at(f->reader, f->scratch, "out", NULL, NULL);
			CHECK(status == FSIMG_OK || status == FSIMG_ECORRUPT);
			truncated_remove_output(f);
		}
	}
}

static void
test_truncated_sweep(void)
{
	exfat_fixture_t f;

	fixture_new(&f);
	for (uint64_t boundary = 512; boundary <= cluster_offset(FILE_CLUSTER + 4); boundary += 512) {
		for (int delta = -1; delta <= 1; delta++)
			check_truncated_cut(&f, boundary + delta);
		check_truncated_cut(&f, boundary - 173);
	}
	check_truncated_cut(&f, IMAGE_BYTES - 1);
	fixture_free(&f);
}

static void test_exfat_assumed_identity_accepts_missing_tail_but_requires_metadata(void);

static void
test_exfat_assumed_identity_accepts_missing_tail_but_requires_metadata(void)
{
	exfat_fixture_t f;
	fsimg_io_t *volume;
	uint64_t lengths[2];

	check_force_short_volumes("exfat", 64);
	fixture_new(&f);
	lengths[0] = f.length / 2;
	lengths[1] = 24 * 512 + 1;
	for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
		fsimg_read_options_t options;

		CHECK(fsimg_io_slice(f.io, 0, lengths[i], &volume, NULL) ==
		    FSIMG_OK);

		fsimg_read_options_init(&options);
		options.format = "exfat";
		options.flags = FSIMG_READ_ASSUME_IDENTITY;
		CHECK(fsimg_reader_open(f.ctx, volume, &options, &f.reader,
		    NULL) == (i == 0 ? FSIMG_OK : FSIMG_ECORRUPT));
		fsimg_reader_free(f.reader);
		f.reader = NULL;
		check_force_truncated_volume(f.ctx, volume, "exfat");
		fsimg_io_free(volume);
	}
	fixture_free(&f);
}

static void
emit_truncated_seed(const char *path)
{
	exfat_fixture_t f;
	int fd;

	fixture_new(&f);
	f.length = cluster_offset(FILE_CLUSTER + 3);
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd != -1);
	CHECK(write(fd, f.image, (size_t)f.length) == (ssize_t)f.length);
	CHECK(close(fd) == 0);
	fixture_free(&f);
}

int
main(int argc, char **argv)
{
	if (argc == 3 && strcmp(argv[1], "--emit-minimized") == 0) {
		emit_minimized_external(argv[2]);
		return (0);
	}
	if (argc == 2 && strcmp(argv[1], "--minimize") == 0) {
		test_minimize_tie_prefers_recommended_cluster_count();
		test_minimize_large_and_tiny_files();
		test_minimize_constraints_and_limits();
		test_minimize_recommended_cluster_count();
		return (0);
	}
	/* Measurement records only on stdout; test/baseline.sh parses them. */
	if (argc == 2 && strcmp(argv[1], "--baseline") == 0) {
		baseline_tree("exfat-tree", "exfat");
		baseline_zero_tail();
		baseline_fragmented();
		return (0);
	}
	if (argc == 3 && strcmp(argv[1], "--guard") == 0) {
		test_content_guard(argv[2]);
		return (0);
	}
	if (argc == 3 && strcmp(argv[1], "--emit") == 0) {
		emit_external(argv[2]);
		return (0);
	}
	if (argc == 3 && strcmp(argv[1], "--read-external") == 0) {
		read_external(argv[2]);
		return (0);
	}
	if (argc == 3 && strcmp(argv[1], "--seed-truncated") == 0) {
		emit_truncated_seed(argv[2]);
		return (0);
	}
	if (argc == 3 && strcmp(argv[1], "--seed") == 0) {
		emit_seed(argv[2]);
		return (0);
	}
	if (argc == 2 && strcmp(argv[1], "--compact-upcase") == 0) {
		test_writer();
		return (0);
	}
	if (argc == 2 && strcmp(argv[1], "--benign-critical") == 0) {
		test_benign_entries(true);
		return (0);
	}
	if (argc == 2 && strcmp(argv[1], "--labels") == 0) {
		test_label_validation();
		return (0);
	}
	if (argc == 2 && strcmp(argv[1], "--upcase-work") == 0) {
		test_upcase_work_limit();
		return (0);
	}
	if (argc == 2 && strcmp(argv[1], "--optional-default") == 0) {
		test_optional_timestamp_default();
		return (0);
	}
	if (argc == 2 && strcmp(argv[1], "--sequential-fragments") == 0) {
		test_sequential_fragments();
		return (0);
	}
	if (argc == 3 && strcmp(argv[1], "--metadata-boundary") == 0) {
		test_metadata_boundary(argv[2]);
		return (0);
	}
	CHECK(argc == 1);
	test_truncated_contiguous_work_bound();
	test_truncated_single_contiguous_work_bound();
	test_truncated_contiguous_file_read();
	test_truncated_contiguous_file_seek();
	test_truncated_contiguous_file_absent();
	test_truncated_contiguous_directory_marker();
	test_truncated_contiguous_directory_no_marker();
	test_truncated_directory_exceeds_declared_length();
	test_truncated_directory_declared_length_survives();
	test_truncated_directory_partial_cluster();
	test_truncated_directory_storage_bound();
	test_truncated_directory_work_bound();
	test_truncated_file_storage_bound();
	test_truncated_file_work_bound();
	test_truncated_file_read_at_stop();
	test_truncated_file_seek_after_stop();
	test_truncated_file_length_after_stop();
	test_truncated_uninitialized_read_at_stop();
	test_truncated_uninitialized_seek_after_stop();
	test_truncated_root_end_marker();
	test_truncated_root_slots_after_stop();
	test_truncated_directory_end_marker();
	test_truncated_directory_slots_after_stop();
	test_truncated_chain_surviving_sibling();
	test_complete_chain_control();
	test_truncated_tail();
	test_truncated_verify();
	test_truncated_file();
	test_truncated_file_budget();
	test_truncated_initialized_lost();
	test_truncated_initialized_present();
	test_truncated_initialized_zero();
	test_truncated_metadata();
	test_truncated_bitmap_tail();
	test_truncated_detection();
	test_truncated_declared_minimum();
	test_truncated_huge_volume();
	test_truncated_sweep();

	test_exfat_assumed_identity_accepts_missing_tail_but_requires_metadata();
	test_minimize_tie_prefers_recommended_cluster_count();
	test_minimize_large_and_tiny_files();
	test_minimize_constraints_and_limits();
	test_minimize_recommended_cluster_count();
	test_empty_directory();
	test_independent();
	test_corruptions();
	test_allocation_profiles();
	test_upcase_profiles();
	test_upcase_load_memory();
	test_allocation_failures();
	test_writer();
	test_writer_names();
	test_timestamp_fidelity();
	test_optional_timestamp_default();
	test_reproducible();
	test_stream_limits();
	test_sequential_fragments();
	test_extract_zero_tail();
	test_case_overlap_selects_subtree_once();
	test_verify_payload();
	test_verify_payload_failures();
	test_trailing_duplicate_claim();
	test_cross_linked_files_name_shared_clusters();
	test_listing_file_sharing_a_directory_chain_fails_at_second_claim();
	test_salvage_listing_keeps_files_sharing_one_chain();
	test_listing_many_files_naming_one_chain_stops_at_second_claim();
	test_listing_many_contiguous_files_naming_one_range_stops_at_second_claim();
	test_listing_benign_allocations_naming_one_chain_stop_at_second_claim();
	test_content_guard("changed");
	test_content_guard("changed-range");
	test_content_guard("cancel");
	test_content_guard("cancel-range");
	test_content_guard("work");
	test_content_guard("partial");
	test_content_guard("partial-fragment");
	test_content_guard("zero-tail");
	test_content_guard("eof");
	test_content_guard("domain");
	test_metadata_boundary("after-end");
	test_metadata_boundary("inside-set");
	test_metadata_boundary("unknown-offset");
	test_metadata_boundary("revision-zero");
	test_metadata_boundary("revision-large");
	test_benign_entries(false);
	test_benign_entries(true);
	test_label_validation();
	test_upcase_work_limit();
	test_exfat_assumed_identity_reads_volume_without_jump();
	test_exfat_assumed_identity_reads_volume_without_backup_signature();
	test_exfat_assumed_identity_rejects_invalid_boot_checksum();
	test_exfat_assumed_identity_rejects_nonzero_must_be_zero();
	test_exfat_intact_volume_with_assume_identity_verifies();
	return (0);
}
