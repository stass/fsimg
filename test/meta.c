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
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "fsimg-endian.h"
#include "host.h"
#include "meta.h"
#include "meta-frame.h"
#include "test.h"

typedef struct fixture {
	fsimg_ctx_t	*ctx;
	fsimg_session_t	 session;
	fsimg_stats_t	 baseline;
	char		 directory[64];
} fixture_t;

static void fixture_open(fixture_t *, uint32_t, uint64_t, uint32_t);
static void fixture_close(fixture_t *);
static void test_arrays(void);
static void test_resident(void);
static void test_streams(void);
static void test_stream_fixed_shape(void);
static void test_stream_minimum_shape(void);
static void test_stream_append_shape(void);
static void test_stream_null_length(void);
static int compare_fixed_shape(const void *, size_t, const void *, size_t, void *);
static void test_sort_refuses_wrong_shape(void);
static void test_sparse_and_quotas(void);
static void test_failures(void);
static void test_retained_dirty_page(void);
static void test_exclusive_scratch(void);
static void test_aggregate_resident_lengths(void);
static void test_input_survives_spill_failure(void);
static int compare_bytes(const void *, size_t, const void *, size_t, void *);
static void test_scratch_overflow(void);
static void test_sort_work_limit(void);
static void test_transactional_eviction(void);
static void test_extent_index_initial_stop(void);
static void check_extent_index_end(bool);
static void test_extent_index_stopped_end(void);
static void test_extent_index_unstopped_end(void);
static void test_extent_index(void);
static void test_extent_scratch(void);
static fsimg_status_t count_extent(void *, const fsimg_extent_t *,
    fsimg_error_t *);

static void
fixture_open(fixture_t *fixture, uint32_t pages, uint64_t scratch,
    uint32_t descriptors)
{
	fsimg_options_t options;
	int fd;

	bzero(fixture, sizeof(*fixture));
	snprintf(fixture->directory, sizeof(fixture->directory),
	    "meta-fixture-XXXXXX");
	CHECK(mkdtemp(fixture->directory) != NULL);
	fd = open(fixture->directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	CHECK(fd != -1);
	fsimg_options_init(&options);
	options.memory_bytes = 16 * 1024 * 1024;
	options.scratch_bytes = scratch;
	options.max_open_files = descriptors;
	options.scratch_directory_fd = fd;
	CHECK(fsimg_ctx_new(&options, &fixture->ctx, NULL) == FSIMG_OK);
	CHECK(close(fd) == 0);
	fsimg_session_init(&fixture->session, fixture->ctx, "metadata test", 0);
	/* Zero pages keeps the cache the budget selects. */
	if (pages != 0)
		CHECK(fsimg_test_meta_cache(fixture->ctx, pages, NULL) == FSIMG_OK);
	CHECK(fsimg_ctx_get_stats(fixture->ctx, &fixture->baseline, NULL) == FSIMG_OK);
}

static void
fixture_close(fixture_t *fixture)
{
	fsimg_stats_t stats;

	CHECK(fsimg_ctx_get_stats(fixture->ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.memory_bytes == fixture->baseline.memory_bytes);
	CHECK(stats.descriptors == fixture->baseline.descriptors);
	CHECK(stats.scratch_bytes == 0 && stats.scratch_physical_bytes == 0);
	CHECK(stats.memory_peak <= fixture->ctx->options.memory_bytes);
	fsimg_ctx_free(fixture->ctx);
	/* A surviving scratch name makes rmdir fail even if all FDs were closed. */
	CHECK(rmdir(fixture->directory) == 0);
}

static void
test_arrays(void)
{
	fixture_t fixture;
	fsimg_array_t *array, *wide, *bad;
	fsimg_bitset_t *bitset;
	unsigned char value[31], expected[31], large[7001], readback[7001];
	unsigned char bytes[3];
	uint64_t index;
	bool was_set;

	fixture_open(&fixture, 2, 1024 * 1024, 4);
	CHECK(fsimg_array_new(&fixture.session, sizeof(value), 5000, &array, NULL) == FSIMG_OK);
	for (uint64_t i = 0; i < 5000; i++) {
		index = i * 37 % 5000;
		for (size_t j = 0; j < sizeof(value); j++)
			value[j] = (unsigned char)(index * 13 + j);
		CHECK(fsimg_array_set(array, index, value, NULL) == FSIMG_OK);
	}
	for (uint64_t i = 0; i < 5000; i++) {
		for (size_t j = 0; j < sizeof(expected); j++)
			expected[j] = (unsigned char)(i * 13 + j);
		CHECK(fsimg_array_get(array, i, value, NULL) == FSIMG_OK);
		CHECK(bcmp(value, expected, sizeof(value)) == 0);
	}
	CHECK(fsimg_array_get(array, 5000, value, NULL) == FSIMG_ERANGE);
	CHECK(fsimg_array_set(array, UINT64_MAX, value, NULL) == FSIMG_ERANGE);
	fsimg_array_free(array);

	CHECK(fsimg_array_new(&fixture.session, sizeof(large), 3, &wide, NULL) == FSIMG_OK);
	memset(large, 0x97, sizeof(large));
	CHECK(fsimg_array_set(wide, 1, large, NULL) == FSIMG_OK);
	CHECK(fsimg_array_get(wide, 1, readback, NULL) == FSIMG_OK);
	CHECK(bcmp(large, readback, sizeof(large)) == 0);
	CHECK(fsimg_array_get(wide, 0, readback, NULL) == FSIMG_OK);
	for (size_t i = 0; i < sizeof(readback); i++)
		CHECK(readback[i] == 0);
	fsimg_array_free(wide);

	CHECK(fsimg_bitset_new(&fixture.session, 200003, &bitset, NULL) == FSIMG_OK);
	for (uint64_t i = 0; i < 200003; i += 47) {
		CHECK(fsimg_bitset_test_and_set(bitset, i, &was_set, NULL) == FSIMG_OK);
		CHECK(!was_set);
	}
	/* Testing reads without setting: neighbours stay clear. */
	for (uint64_t i = 0; i < 200003; i += 47) {
		CHECK(fsimg_bitset_test(bitset, i, &was_set, NULL) == FSIMG_OK);
		CHECK(was_set);
		if (i + 1 < 200003) {
			CHECK(fsimg_bitset_test(bitset, i + 1, &was_set, NULL) ==
			    FSIMG_OK);
			CHECK(!was_set);
		}
	}
	CHECK(fsimg_bitset_test(bitset, 200003, &was_set, NULL) == FSIMG_ERANGE);
	CHECK(!was_set);
	for (uint64_t i = 0; i < 200003; i += 47) {
		CHECK(fsimg_bitset_test_and_set(bitset, i, &was_set, NULL) == FSIMG_OK);
		CHECK(was_set);
	}
	CHECK(fsimg_bitset_test_and_set(bitset, 200003, &was_set, NULL) == FSIMG_ERANGE);
	CHECK(!was_set);
	fsimg_bitset_free(bitset);

	/* Ranges: a run inside one byte, runs across byte and chunk ends,
	 * and the last bit. A range reports whether any of its bits was set
	 * and leaves all of them set; bits outside it never change.
	 */
	CHECK(fsimg_bitset_new(&fixture.session, 200003, &bitset, NULL) == FSIMG_OK);
	CHECK(fsimg_bitset_test_and_set_range(bitset, 3, 4, &was_set, NULL) ==
	    FSIMG_OK);
	CHECK(!was_set);
	CHECK(fsimg_bitset_test_and_set_range(bitset, 13, 100000, &was_set,
	    NULL) == FSIMG_OK);
	CHECK(!was_set);
	CHECK(fsimg_bitset_test_and_set_range(bitset, 200002, 1, &was_set,
	    NULL) == FSIMG_OK);
	CHECK(!was_set);
	for (uint64_t i = 0; i < 200003; i++) {
		CHECK(fsimg_bitset_test(bitset, i, &was_set, NULL) == FSIMG_OK);
		CHECK(was_set == ((i >= 3 && i < 7) || (i >= 13 && i < 100013) ||
		    i == 200002));
	}
	CHECK(fsimg_bitset_test_and_set_range(bitset, 7, 6, &was_set, NULL) ==
	    FSIMG_OK);
	CHECK(!was_set);
	CHECK(fsimg_bitset_test_and_set_range(bitset, 100012, 2, &was_set,
	    NULL) == FSIMG_OK);
	CHECK(was_set);
	CHECK(fsimg_bitset_test(bitset, 100013, &was_set, NULL) == FSIMG_OK &&
	    was_set);
	CHECK(fsimg_bitset_test_and_set_range(bitset, 0, 0, &was_set, NULL) ==
	    FSIMG_OK);
	CHECK(!was_set);
	CHECK(fsimg_bitset_test_and_set_range(bitset, 200000, 4, &was_set,
	    NULL) == FSIMG_ERANGE);
	CHECK(fsimg_bitset_test_and_set_range(bitset, UINT64_MAX, 2, &was_set,
	    NULL) == FSIMG_ERANGE);
	CHECK(fsimg_bitset_test(bitset, 200001, &was_set, NULL) == FSIMG_OK &&
	    !was_set);

	/* Reading bytes: bit i is bit i % 8 of byte i / 8, least significant
	 * first, through the last byte; a range past it fails.
	 */
	CHECK(fsimg_bitset_read(bitset, 0, bytes, 3, NULL) == FSIMG_OK);
	CHECK(bytes[0] == 0xf8 && bytes[1] == 0xff && bytes[2] == 0xff);
	CHECK(fsimg_bitset_read(bitset, 12501, bytes, 2, NULL) == FSIMG_OK);
	CHECK(bytes[0] == 0x3f && bytes[1] == 0x00);
	CHECK(fsimg_bitset_read(bitset, 25000, bytes, 1, NULL) == FSIMG_OK);
	CHECK(bytes[0] == 0x04);
	CHECK(fsimg_bitset_read(bitset, 25000, bytes, 2, NULL) == FSIMG_ERANGE);
	CHECK(fsimg_bitset_read(bitset, UINT64_MAX, bytes, 2, NULL) ==
	    FSIMG_ERANGE);
	fsimg_bitset_free(bitset);
	CHECK(fsimg_array_new(&fixture.session, 2, UINT64_MAX, &bad, NULL) == FSIMG_ERANGE);
	CHECK(bad == NULL);
	CHECK(fsimg_array_new(&fixture.session, 1, UINT64_MAX, &bad, NULL) == FSIMG_ERANGE);
	CHECK(bad == NULL);
	CHECK(fsimg_array_new(&fixture.session, 1, 0, &bad, NULL) == FSIMG_OK);
	CHECK(fsimg_array_get(bad, 0, value, NULL) == FSIMG_ERANGE);
	fsimg_array_free(bad);
	fixture_close(&fixture);
}

static void
test_resident(void)
{
	fsimg_ctx_t *ctx;
	fsimg_session_t session;
	fsimg_store_t *a, *b;
	fsimg_stats_t baseline, stats;
	fsimg_error_t error;
	unsigned char value;

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	fsimg_session_init(&session, ctx, "resident test", 0);
	CHECK(fsimg_test_meta_cache(ctx, 2, NULL) == FSIMG_OK);
	CHECK(fsimg_ctx_get_stats(ctx, &baseline, NULL) == FSIMG_OK);
	CHECK(fsimg_store_new(&session, &a, NULL) == FSIMG_OK);
	CHECK(fsimg_test_meta_cache(ctx, 1, NULL) == FSIMG_EINVAL);
	CHECK(fsimg_store_new(&session, &b, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(a, 4096, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(b, 4096, NULL) == FSIMG_OK);
	value = 0x9a;
	CHECK(fsimg_store_write(a, 4095, &value, 1, NULL) == FSIMG_OK);
	value = 0x2e;
	CHECK(fsimg_store_write(b, 0, &value, 1, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(b, 4097, &error) == FSIMG_ELIMIT);
	CHECK(error.resource == FSIMG_RESOURCE_MEMORY);
	CHECK(fsimg_store_size(b) == 4096);
	CHECK(fsimg_store_read(a, 4095, &value, 1, NULL) == FSIMG_OK);
	CHECK(value == 0x9a);
	CHECK(fsimg_store_flush(a, NULL) == FSIMG_OK);
	CHECK(fsimg_ctx_get_stats(ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.io_calls == 0 && stats.scratch_bytes == 0);
	fsimg_store_free(b);
	CHECK(fsimg_store_grow(a, 8192, NULL) == FSIMG_OK);
	CHECK(fsimg_store_read(a, 8191, &value, 1, NULL) == FSIMG_OK);
	CHECK(value == 0);
	fsimg_store_free(a);
	CHECK(fsimg_ctx_get_stats(ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.memory_bytes == baseline.memory_bytes);
	fsimg_ctx_free(ctx);
}

static void
test_streams(void)
{
	fixture_t fixture;
	fsimg_stream_t *stream;
	unsigned char data[7001], buffer[7001], header[8];
	uint64_t cursor, reference;
	size_t length;

	fixture_open(&fixture, 1, 1024 * 1024, 4);
	CHECK(fsimg_stream_new(&fixture.session, 0, sizeof(data), &stream, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_append(stream, NULL, 0, &reference, NULL) == FSIMG_OK);
	CHECK(reference == 0);
	for (size_t i = 0; i < sizeof(data); i++)
		data[i] = (unsigned char)(i * 7);
	CHECK(fsimg_stream_append(stream, data, sizeof(data), &reference, NULL) == FSIMG_OK);
	CHECK(reference == 8 && stream->count == 2);
	CHECK(fsimg_stream_append(stream, data, sizeof(data) + 1, NULL, NULL) == FSIMG_ESTATE);
	CHECK(fsimg_stream_seal(stream, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_append(stream, NULL, 0, NULL, NULL) == FSIMG_ESTATE);
	cursor = 0;
	CHECK(fsimg_stream_next(stream, &cursor, NULL, 0, &length, NULL) == FSIMG_OK);
	CHECK(cursor == 8 && length == 0);
	CHECK(fsimg_stream_next(stream, &cursor, buffer, 7, &length, NULL) == FSIMG_ERANGE);
	CHECK(cursor == 8 && length == 0);
	CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_OK);
	CHECK(length == sizeof(data) && bcmp(buffer, data, length) == 0);
	CHECK(fsimg_stream_next(stream, &cursor, NULL, 0, &length, NULL) == FSIMG_DONE);

	/* A valid frame cannot direct a copy beyond the declared record bound. */
	fsimg_store_le64(header, ((uint64_t)UINT32_MAX << 32) | 1);
	CHECK(fsimg_store_write(stream->store, 8, header, sizeof(header), NULL) == FSIMG_OK);
	cursor = 8;
	CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_ECORRUPT);
	CHECK(cursor == 8 && length == 0);
	fsimg_store_le64(header, ((uint64_t)sizeof(data) << 32) | 2);
	CHECK(fsimg_store_write(stream->store, 8, header, sizeof(header), NULL) == FSIMG_OK);
	CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_ECORRUPT);
	cursor = fsimg_store_size(stream->store) - 3;
	CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_ECORRUPT);
	cursor = UINT64_MAX;
	CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_ECORRUPT);
	fsimg_stream_free(stream);
	fixture_close(&fixture);
}

static void
test_stream_fixed_shape(void)
{
	const unsigned char sentinel[4] = { 0xa5, 0xa5, 0xa5, 0xa5 };
	fixture_t fixture;
	fsimg_stream_t *stream;
	fsimg_error_t error;
	unsigned char buffer[4];
	uint64_t cursor, short_offset, long_offset, last_offset, end;
	size_t length;

	fixture_open(&fixture, 1, 1024 * 1024, 4);
	CHECK(fsimg_stream_new(&fixture.session, 4, 4, &stream, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_append(stream, "abcd", 4, NULL, NULL) == FSIMG_OK);
	short_offset = stream->end;
	append_scratch_frame(stream, "abc", 3);
	long_offset = stream->end;
	append_scratch_frame(stream, "abcde", 5);
	CHECK(fsimg_stream_append(stream, "wxyz", 4, &last_offset, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_seal(stream, NULL) == FSIMG_OK);
	end = stream->end;

	cursor = 0;
	CHECK(fsimg_stream_next(stream, &cursor, NULL, 4, NULL, NULL) == FSIMG_ERANGE);
	CHECK(cursor == 0);
	CHECK(fsimg_stream_next(stream, &cursor, buffer, 4, NULL, NULL) == FSIMG_OK);
	CHECK(bcmp(buffer, "abcd", sizeof(buffer)) == 0);
	CHECK(cursor == short_offset);

	bcopy(sentinel, buffer, sizeof(buffer));
	CHECK(fsimg_stream_next(stream, &cursor, buffer, 4, &length,
	    &error) == FSIMG_ECORRUPT);
	CHECK(error.operation == FSIMG_OP_METADATA);
	CHECK(strcmp(error.message, "metadata scratch record has the wrong length") == 0);
	CHECK(cursor == short_offset && length == 0);
	CHECK(bcmp(buffer, sentinel, sizeof(buffer)) == 0);

	/* Corrupt frames cannot be skipped by another stream read. */
	cursor = long_offset;
	CHECK(fsimg_stream_next(stream, &cursor, buffer, 4, NULL,
	    &error) == FSIMG_ECORRUPT);
	CHECK(error.operation == FSIMG_OP_METADATA);
	CHECK(strcmp(error.message, "metadata scratch record has the wrong length") == 0);
	CHECK(cursor == long_offset);
	CHECK(bcmp(buffer, sentinel, sizeof(buffer)) == 0);

	cursor = last_offset;
	CHECK(fsimg_stream_next(stream, &cursor, buffer, 4, &length, NULL) == FSIMG_OK);
	CHECK(length == 4 && bcmp(buffer, "wxyz", sizeof(buffer)) == 0);
	CHECK(cursor == end);
	CHECK(fsimg_stream_next(stream, &cursor, buffer, 4, NULL, NULL) == FSIMG_DONE);
	CHECK(cursor == end);
	fsimg_stream_free(stream);
	fixture_close(&fixture);
}

static void
test_stream_minimum_shape(void)
{
	fixture_t fixture;
	fsimg_stream_t *stream, *sorted;
	fsimg_error_t error;
	unsigned char buffer[16], sentinel[16];
	uint64_t cursor, valid_offset;
	size_t length;

	fixture_open(&fixture, 1, 1024 * 1024, 4);
	CHECK(fsimg_stream_new(&fixture.session, 4, 16, &stream, NULL) == FSIMG_OK);
	append_scratch_frame(stream, "abc", 3);
	valid_offset = stream->end;
	CHECK(fsimg_stream_append(stream, "abcd", 4, NULL, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_append(stream, "abcdefghi", 9, NULL, NULL) == FSIMG_OK);
	memset(sentinel, 0xa5, sizeof(sentinel));
	bcopy(sentinel, buffer, sizeof(buffer));
	cursor = 0;
	CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer),
	    &length, &error) == FSIMG_ECORRUPT);
	CHECK(error.operation == FSIMG_OP_METADATA);
	CHECK(strcmp(error.message, "metadata scratch record has the wrong length") == 0);
	CHECK(cursor == 0 && length == 0);
	CHECK(bcmp(buffer, sentinel, sizeof(buffer)) == 0);
	cursor = valid_offset;
	CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer),
	    &length, NULL) == FSIMG_OK);
	CHECK(length == 4 && bcmp(buffer, "abcd", 4) == 0);
	CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer),
	    &length, NULL) == FSIMG_OK);
	CHECK(length == 9 && bcmp(buffer, "abcdefghi", 9) == 0);
	fsimg_stream_free(stream);

	CHECK(fsimg_stream_new(&fixture.session, 4, 16, &stream, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_append(stream, "abcdefghi", 9, NULL, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_append(stream, "abcd", 4, NULL, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_seal(stream, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_sort(stream, compare_bytes, NULL, NULL,
	    &sorted, NULL) == FSIMG_OK);
	CHECK(sorted->min_record == 4 && sorted->max_record == 16);
	fsimg_stream_free(sorted);
	fsimg_stream_free(stream);
	fixture_close(&fixture);
}

static void
test_stream_append_shape(void)
{
	fixture_t fixture;
	fsimg_stream_t *stream;
	fsimg_error_t error;
	uint64_t count, end;
	const size_t invalid_lengths[] = { 3, 5 };

	fixture_open(&fixture, 1, 1024 * 1024, 4);
	CHECK(fsimg_stream_new(&fixture.session, 5, 4, &stream,
	    &error) == FSIMG_EINVAL);
	CHECK(stream == NULL);
	CHECK(fsimg_stream_new(&fixture.session, 4, 4, &stream, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_append(stream, "abcd", 4, NULL, NULL) == FSIMG_OK);
	count = stream->count;
	end = stream->end;
	for (size_t i = 0; i < sizeof(invalid_lengths) /
	    sizeof(invalid_lengths[0]); i++) {
		CHECK(fsimg_stream_append(stream, "abcde", invalid_lengths[i],
		    NULL, &error) == FSIMG_ESTATE);
		CHECK(error.operation == FSIMG_OP_METADATA);
		CHECK(strcmp(error.message,
		    "metadata record does not fit its stream's shape") == 0);
		CHECK(stream->count == count && stream->end == end);
	}
	CHECK(fsimg_stream_append(stream, NULL, 4, NULL, NULL) == FSIMG_EINVAL);
	CHECK(stream->count == count && stream->end == end);
	fsimg_stream_free(stream);

	CHECK(fsimg_stream_new(&fixture.session, 4, 16, &stream, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_append(stream, "abcd", 4, NULL, NULL) == FSIMG_OK);
	count = stream->count;
	end = stream->end;
	CHECK(fsimg_stream_append(stream, "abc", 3, NULL, &error) == FSIMG_ESTATE);
	CHECK(error.operation == FSIMG_OP_METADATA);
	CHECK(strcmp(error.message,
	    "metadata record does not fit its stream's shape") == 0);
	CHECK(stream->count == count && stream->end == end);
	fsimg_stream_free(stream);
	fixture_close(&fixture);
}

/* A reader that passes no length decodes its whole buffer, which only a
 * fixed-size stream of exactly the buffer's size guarantees: any other
 * stream, even one whose next record happens to fill the buffer, is a
 * caller bug that leaves the buffer and cursor unchanged.
 */
static void
test_stream_null_length(void)
{
	static const struct {
		uint32_t minimum, maximum;
		size_t capacity;
	} misuse[] = {
		{ .minimum = 4, .maximum = 8, .capacity = 4 },
		{ .minimum = 4, .maximum = 8, .capacity = 8 },
		{ .minimum = 4, .maximum = 4, .capacity = 8 }
	};
	fixture_t fixture;
	fsimg_stream_t *stream;
	fsimg_error_t error;
	unsigned char buffer[8], sentinel[8];
	uint64_t cursor;

	fixture_open(&fixture, 1, 1024 * 1024, 4);
	memset(sentinel, 0xa5, sizeof(sentinel));
	for (size_t i = 0; i < sizeof(misuse) / sizeof(misuse[0]); i++) {
		CHECK(fsimg_stream_new(&fixture.session, misuse[i].minimum,
		    misuse[i].maximum, &stream, NULL) == FSIMG_OK);
		CHECK(fsimg_stream_append(stream, "abcd", 4, NULL, NULL) == FSIMG_OK);
		CHECK(fsimg_stream_seal(stream, NULL) == FSIMG_OK);
		bcopy(sentinel, buffer, sizeof(buffer));
		cursor = 0;
		CHECK(fsimg_stream_next(stream, &cursor, buffer, misuse[i].capacity,
		    NULL, &error) == FSIMG_ESTATE);
		CHECK(error.operation == FSIMG_OP_METADATA);
		CHECK(strcmp(error.message,
		    "stream record size does not match the reader's buffer") == 0);
		CHECK(cursor == 0 && bcmp(buffer, sentinel, sizeof(buffer)) == 0);
		fsimg_stream_free(stream);
	}

	CHECK(fsimg_stream_new(&fixture.session, 4, 4, &stream, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_append(stream, "abcd", 4, NULL, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_seal(stream, NULL) == FSIMG_OK);
	cursor = 0;
	CHECK(fsimg_stream_next(stream, &cursor, buffer, 4, NULL, NULL) == FSIMG_OK);
	CHECK(bcmp(buffer, "abcd", 4) == 0 && cursor == stream->end);
	fsimg_stream_free(stream);
	fixture_close(&fixture);
}

/* Record the lengths before comparing, so malformed input is observable. */
static int
compare_fixed_shape(const void *a, size_t a_length, const void *b,
    size_t b_length, void *argument)
{
	size_t *lengths = argument;

	lengths[0] = a_length;
	lengths[1] = b_length;
	CHECK(lengths[0] == 4 && lengths[1] == 4);
	return (memcmp(a, b, 4));
}

static void
test_sort_refuses_wrong_shape(void)
{
	fixture_t fixture;
	fsimg_stream_t *stream, *sorted;
	fsimg_error_t error;
	const size_t invalid_lengths[] = { 3, 5 };
	size_t lengths[2];

	fixture_open(&fixture, 1, 1024 * 1024, 4);
	for (size_t i = 0; i < sizeof(invalid_lengths) /
	    sizeof(invalid_lengths[0]); i++) {
		CHECK(fsimg_stream_new(&fixture.session, 4, 4, &stream, NULL) == FSIMG_OK);
		CHECK(fsimg_stream_append(stream, "wxyz", 4, NULL, NULL) == FSIMG_OK);
		CHECK(fsimg_stream_append(stream, "abcd", 4, NULL, NULL) == FSIMG_OK);
		CHECK(fsimg_stream_seal(stream, NULL) == FSIMG_OK);
		lengths[0] = lengths[1] = 0;
		CHECK(fsimg_stream_sort(stream, compare_fixed_shape, lengths,
		    NULL, &sorted, NULL) == FSIMG_OK);
		CHECK(lengths[0] == 4 && lengths[1] == 4);
		CHECK(sorted->min_record == 4 && sorted->max_record == 4);
		fsimg_stream_free(sorted);

		append_scratch_frame(stream, "abcde", invalid_lengths[i]);
		lengths[0] = lengths[1] = 0;
		CHECK(fsimg_stream_sort(stream, compare_fixed_shape, lengths,
		    NULL, &sorted, &error) == FSIMG_ECORRUPT);
		CHECK(sorted == NULL);
		CHECK(error.operation == FSIMG_OP_METADATA);
		CHECK(strcmp(error.message,
		    "metadata scratch record has the wrong length") == 0);
		CHECK(lengths[0] == 0 && lengths[1] == 0);
		fsimg_stream_free(stream);
	}
	fixture_close(&fixture);
}

/* A stream used as a stack: rewinding to a mark hides later records, later
 * appends reuse their storage, and iteration and sorting stop at the
 * stream's end rather than the store's.
 */
static void
test_stream_stack(void)
{
	fixture_t fixture;
	fsimg_stream_t *stream, *sorted;
	fsimg_stream_mark_t base, empty;
	unsigned char buffer[16];
	uint64_t cursor, reference, size;
	size_t length;

	fixture_open(&fixture, 1, 1024 * 1024, 4);
	CHECK(fsimg_stream_new(&fixture.session, 0, sizeof(buffer), &stream, NULL) == FSIMG_OK);
	empty = fsimg_stream_mark(stream);
	CHECK(empty.offset == 0 && empty.count == 0);
	CHECK(fsimg_stream_append(stream, "parent", 6, NULL, NULL) == FSIMG_OK);
	base = fsimg_stream_mark(stream);
	CHECK(base.offset == 14 && base.count == 1);
	CHECK(fsimg_stream_append(stream, "child-one", 9, NULL, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_append(stream, "child-two", 9, NULL, NULL) == FSIMG_OK);
	size = fsimg_store_size(stream->store);
	CHECK(fsimg_stream_rewind(stream, base, NULL) == FSIMG_OK);
	CHECK(stream->count == 1 && stream->end == base.offset);
	cursor = base.offset;
	CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_DONE);
	/* The next run overwrites the released records in place. */
	CHECK(fsimg_stream_append(stream, "new", 3, &reference, NULL) == FSIMG_OK);
	CHECK(reference == base.offset && fsimg_store_size(stream->store) == size);
	cursor = base.offset;
	CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_OK);
	CHECK(length == 3 && bcmp(buffer, "new", 3) == 0);
	CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_DONE);
	/* A mark past the end is rejected and changes nothing. */
	CHECK(fsimg_stream_rewind(stream, (fsimg_stream_mark_t){ .offset = size,
	    .count = 1 }, NULL) == FSIMG_EINVAL);
	CHECK(fsimg_stream_rewind(stream, (fsimg_stream_mark_t){ .offset = 0,
	    .count = 3 }, NULL) == FSIMG_EINVAL);
	CHECK(stream->count == 2);
	CHECK(fsimg_stream_seal(stream, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_rewind(stream, empty, NULL) == FSIMG_ESTATE);
	CHECK(fsimg_stream_sort(stream, compare_bytes, NULL, NULL, &sorted, NULL) == FSIMG_OK);
	cursor = 0;
	CHECK(fsimg_stream_next(sorted, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_OK);
	CHECK(length == 3 && bcmp(buffer, "new", 3) == 0);
	CHECK(fsimg_stream_next(sorted, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_OK);
	CHECK(length == 6 && bcmp(buffer, "parent", 6) == 0);
	CHECK(fsimg_stream_next(sorted, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_DONE);
	fsimg_stream_free(sorted);
	fsimg_stream_free(stream);
	fixture_close(&fixture);
}

static void
test_sparse_and_quotas(void)
{
	fixture_t fixture;
	fsimg_store_t *store, *other;
	fsimg_error_t error;
	fsimg_stats_t stats;
	unsigned char value;
	uint64_t capacity;

	/* The large logical file must be charged even when it is almost all holes. */
	capacity = UINT64_C(1) << 30;
	fixture_open(&fixture, 1, capacity + 16, 3);
	CHECK(fsimg_store_new(&fixture.session, &store, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(store, capacity, NULL) == FSIMG_OK);
	CHECK(fsimg_ctx_get_stats(fixture.ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.scratch_bytes == capacity + 16);
	CHECK(stats.memory_bytes < 100000);
	CHECK(fsimg_store_read(store, capacity - 1, &value, 1, NULL) == FSIMG_OK);
	CHECK(value == 0);
	value = 0xb7;
	CHECK(fsimg_store_write(store, capacity - 1, &value, 1, NULL) == FSIMG_OK);
	CHECK(fsimg_store_flush(store, NULL) == FSIMG_OK);
	CHECK(fsimg_store_new(&fixture.session, &other, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(other, 8192, &error) == FSIMG_ELIMIT);
	CHECK(error.resource == FSIMG_RESOURCE_SCRATCH);
	fsimg_store_free(other);
	CHECK(fsimg_ctx_get_stats(fixture.ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.scratch_physical_bytes != 0);
	CHECK(stats.scratch_physical_bytes <= stats.scratch_physical_peak);
	CHECK(fsimg_store_read(store, 0, &value, 1, NULL) == FSIMG_OK);
	CHECK(value == 0);
	CHECK(fsimg_store_read(store, capacity - 1, &value, 1, NULL) == FSIMG_OK);
	CHECK(value == 0xb7);
	fsimg_store_free(store);
	fixture_close(&fixture);

	fixture_open(&fixture, 1, 1024 * 1024, 1);
	CHECK(fsimg_store_new(&fixture.session, &store, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(store, 8192, &error) == FSIMG_ELIMIT);
	CHECK(error.resource == FSIMG_RESOURCE_DESCRIPTORS);
	fsimg_store_free(store);
	fixture_close(&fixture);
}

/* Growing a spilled store only books its reservation: the host file grows
 * as pages are written, so appending many small records costs host calls
 * per page flushed, not per record, and unwritten pages still read as zero.
 */
static void
test_spilled_growth_host_calls(void)
{
	fixture_t fixture;
	fsimg_stream_t *stream;
	fsimg_stats_t before, after;
	unsigned char record[8], buffer[8];
	uint64_t cursor, reference;
	size_t length;

	fixture_open(&fixture, 1, 1024 * 1024, 3);
	CHECK(fsimg_stream_new(&fixture.session, sizeof(record), sizeof(record), &stream, NULL) == FSIMG_OK);
	for (uint32_t i = 0; i < 1024; i++) {
		fsimg_store_le64(record, i);
		CHECK(fsimg_stream_append(stream, record, sizeof(record), NULL, NULL) == FSIMG_OK);
	}
	CHECK(fsimg_ctx_get_stats(fixture.ctx, &before, NULL) == FSIMG_OK);
	CHECK(before.scratch_bytes != 0);
	for (uint32_t i = 1024; i < 10240; i++) {
		fsimg_store_le64(record, i);
		CHECK(fsimg_stream_append(stream, record, sizeof(record), &reference, NULL) == FSIMG_OK);
	}
	CHECK(fsimg_ctx_get_stats(fixture.ctx, &after, NULL) == FSIMG_OK);
	/* 9216 records of 16 bytes fill 36 pages; each flush is one write. */
	CHECK(after.io_calls - before.io_calls <= 64);
	CHECK(after.scratch_bytes == fsimg_store_size(stream->store) + 16);
	CHECK(fsimg_stream_seal(stream, NULL) == FSIMG_OK);
	cursor = 0;
	for (uint32_t i = 0; i < 10240; i++) {
		CHECK(fsimg_stream_next(stream, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_OK);
		CHECK(length == sizeof(buffer) && fsimg_load_le64(buffer) == i);
	}
	CHECK(fsimg_stream_next(stream, &cursor, NULL, 0, &length, NULL) == FSIMG_DONE);
	fsimg_stream_free(stream);
	fixture_close(&fixture);
}

/* The cache takes a quarter of the memory budget: 3 MiB of metadata under a
 * 16 MiB budget stays resident and creates no scratch file.
 */
static void
test_budget_sized_cache(void)
{
	fixture_t fixture;
	fsimg_store_t *store;
	fsimg_stats_t stats;
	unsigned char page[FSIMG_META_PAGE_SIZE];
	uint64_t length;

	length = UINT64_C(3) << 20;
	fixture_open(&fixture, 0, 1024 * 1024, 3);
	CHECK(fsimg_store_new(&fixture.session, &store, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(store, length, NULL) == FSIMG_OK);
	for (uint64_t offset = 0; offset < length; offset += sizeof(page)) {
		memset(page, (int)(offset / sizeof(page)), sizeof(page));
		CHECK(fsimg_store_write(store, offset, page, sizeof(page), NULL) == FSIMG_OK);
	}
	for (uint64_t offset = 0; offset < length; offset += sizeof(page)) {
		CHECK(fsimg_store_read(store, offset, page, sizeof(page), NULL) == FSIMG_OK);
		CHECK(page[0] == (unsigned char)(offset / sizeof(page)) &&
		    page[sizeof(page) - 1] == page[0]);
	}
	CHECK(fsimg_ctx_get_stats(fixture.ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.scratch_peak == 0 && stats.io_calls == 0);
	CHECK(stats.memory_peak <= fixture.ctx->options.memory_bytes / 4 + 65536);
	fsimg_store_free(store);
	fixture_close(&fixture);
}

static void
test_cache_growth_stays_within_its_maximum(void)
{
	static const uint64_t budgets[] = {
		UINT64_C(16) << 20, UINT64_C(64) << 20, UINT64_C(256) << 20
	};
	fsimg_options_t options;
	fsimg_ctx_t *ctx;
	fsimg_session_t session;
	fsimg_store_t *store, *empty;
	fsimg_stats_t baseline, before, after;
	fsimg_error_t error;
	uint64_t header_bytes, store_bytes, capacity, chunks, attempts;
	uint64_t cache_peak, maximum, allowance;
	void *allocation;

	for (size_t i = 0; i < sizeof(budgets) / sizeof(budgets[0]); i++) {
		fsimg_options_init(&options);
		options.memory_bytes = budgets[i];
		CHECK(fsimg_ctx_new(&options, &ctx, NULL) == FSIMG_OK);
		fsimg_session_init(&session, ctx, "cache maximum test", 0);
		CHECK(fsimg_ctx_get_stats(ctx, &baseline, NULL) == FSIMG_OK);

		/* Measure the allocator header and a store independently of the
		 * cache. A second empty store reuses the first store's cache.
		 */
		allocation = fsimg_alloc(ctx, 0, NULL);
		CHECK(allocation != NULL);
		CHECK(fsimg_ctx_get_stats(ctx, &after, NULL) == FSIMG_OK);
		header_bytes = after.memory_bytes - baseline.memory_bytes;
		fsimg_dealloc(allocation);
		CHECK(fsimg_store_new(&session, &store, NULL) == FSIMG_OK);
		CHECK(fsimg_ctx_get_stats(ctx, &before, NULL) == FSIMG_OK);
		CHECK(fsimg_store_new(&session, &empty, NULL) == FSIMG_OK);
		CHECK(fsimg_ctx_get_stats(ctx, &after, NULL) == FSIMG_OK);
		store_bytes = after.memory_bytes - before.memory_bytes;
		fsimg_store_free(empty);

		/* With no scratch directory, an oversized resident reservation
		 * allocates every possible chunk before reporting its capacity.
		 * No page writes or scratch I/O are needed, even at 256 MiB.
		 */
		CHECK(fsimg_store_grow(store, budgets[i], &error) == FSIMG_ELIMIT);
		CHECK(error.resource == FSIMG_RESOURCE_MEMORY);
		CHECK(error.observed == budgets[i]);
		capacity = error.limit;
		CHECK(capacity >= budgets[i] / 8);
		CHECK(capacity % (256 * FSIMG_META_PAGE_SIZE) == 0);
		CHECK(fsimg_store_size(store) == 0);
		CHECK(fsimg_ctx_get_stats(ctx, &before, NULL) == FSIMG_OK);
		/* Far below the three-quarter growth gate, with room for another
		 * 256-page chunk and its index: refusal is the slot limit.
		 */
		CHECK(before.memory_bytes < budgets[i] / 2);
		attempts = ctx->allocation_attempts;
		CHECK(fsimg_store_grow(store, budgets[i], &error) == FSIMG_ELIMIT);
		CHECK(error.resource == FSIMG_RESOURCE_MEMORY);
		CHECK(error.limit == capacity);
		CHECK(ctx->allocation_attempts == attempts);
		CHECK(fsimg_ctx_get_stats(ctx, &after, NULL) == FSIMG_OK);
		CHECK(after.memory_bytes == before.memory_bytes);
		CHECK(after.memory_peak == before.memory_peak);
		CHECK(after.scratch_peak == 0 && after.io_calls == 0);

		/* At a rebuild: one allocation header per 256-page chunk, four
		 * for the old/new bucket arrays and chunk tables, and one for
		 * the cache header. The store's entire charge is subtracted.
		 */
		chunks = capacity / FSIMG_META_PAGE_SIZE / 256;
		allowance = (chunks + 5) * header_bytes;
		maximum = fsimg_meta_cache_max_bytes(budgets[i]);
		cache_peak = after.memory_peak - baseline.memory_bytes - store_bytes;
		printf("cache budget=%" PRIu64 " peak=%" PRIu64
		    " maximum=%" PRIu64 " headers=%" PRIu64 "\n",
		    budgets[i], cache_peak, maximum, allowance);
		CHECK(cache_peak <= maximum + allowance);
		fsimg_store_free(store);
		CHECK(fsimg_ctx_get_stats(ctx, &after, NULL) == FSIMG_OK);
		CHECK(after.memory_bytes == baseline.memory_bytes);
		fsimg_ctx_free(ctx);
	}
}

/* Fill a store's pages with a pattern derived from a seed and its page
 * number, or check that pattern.
 */
static void
pattern_pages(fsimg_store_t *store, uint64_t pages, unsigned seed, bool check)
{
	unsigned char page[FSIMG_META_PAGE_SIZE];

	for (uint64_t i = 0; i < pages; i++) {
		if (check) {
			CHECK(fsimg_store_read(store, i * sizeof(page), page,
			    sizeof(page), NULL) == FSIMG_OK);
			CHECK(page[0] == (unsigned char)(seed + i) &&
			    page[sizeof(page) - 1] == page[0]);
		} else {
			memset(page, (int)(unsigned char)(seed + i), sizeof(page));
			CHECK(fsimg_store_write(store, i * sizeof(page), page,
			    sizeof(page), NULL) == FSIMG_OK);
		}
	}
}

/* Stores interleave as the cache grows past chunk boundaries and then
 * spills; freeing and flushing walk a small store page by page and a large
 * one slot by slot, and the survivors keep their contents. A refused chunk
 * makes the cache replace pages instead of failing.
 */
static void
test_cache_growth(void)
{
	fixture_t fixture;
	fsimg_store_t *small, *middle, *large;
	fsimg_stats_t stats;

	fixture_open(&fixture, 0, 64 * 1024 * 1024, 4);
	CHECK(fsimg_store_new(&fixture.session, &small, NULL) == FSIMG_OK);
	CHECK(fsimg_store_new(&fixture.session, &middle, NULL) == FSIMG_OK);
	CHECK(fsimg_store_new(&fixture.session, &large, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(small, 10 * FSIMG_META_PAGE_SIZE, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(middle, 600 * FSIMG_META_PAGE_SIZE, NULL) == FSIMG_OK);
	pattern_pages(small, 10, 1, false);
	pattern_pages(middle, 600, 2, false);
	/* Larger than the cache's 768-slot limit under a 16 MiB budget: this
	 * store spills.
	 */
	CHECK(fsimg_store_grow(large, 6000 * FSIMG_META_PAGE_SIZE, NULL) == FSIMG_OK);
	pattern_pages(large, 6000, 3, false);
	CHECK(fsimg_ctx_get_stats(fixture.ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.scratch_bytes >= 6000 * FSIMG_META_PAGE_SIZE + 16);
	CHECK(stats.memory_peak <= fixture.ctx->options.memory_bytes / 4 * 3);
	CHECK(fsimg_store_flush(large, NULL) == FSIMG_OK);
	fsimg_store_free(small);
	pattern_pages(middle, 600, 2, true);
	pattern_pages(large, 6000, 3, true);
	fsimg_store_free(large);
	pattern_pages(middle, 600, 2, true);
	fsimg_store_free(middle);
	fixture_close(&fixture);

	/* The second chunk's allocation fails: the store spills instead. */
	fixture_open(&fixture, 0, 64 * 1024 * 1024, 4);
	CHECK(fsimg_store_new(&fixture.session, &middle, NULL) == FSIMG_OK);
	fsimg_test_fail_alloc_after(fixture.ctx, 1);
	CHECK(fsimg_store_grow(middle, 600 * FSIMG_META_PAGE_SIZE, NULL) == FSIMG_OK);
	fsimg_test_fail_alloc_after(fixture.ctx, 0);
	pattern_pages(middle, 600, 4, false);
	pattern_pages(middle, 600, 4, true);
	CHECK(fsimg_ctx_get_stats(fixture.ctx, &stats, NULL) == FSIMG_OK);
	CHECK(stats.scratch_bytes != 0);
	fsimg_store_free(middle);
	fixture_close(&fixture);
}

static void
test_failures(void)
{
	fixture_t fixture;
	fsimg_array_t *array;
	fsimg_status_t status;
	fsimg_error_t error;

	for (unsigned point = FSIMG_META_OPEN; point <= FSIMG_META_WRITE; point++) {
		if (point == FSIMG_META_READ)
			continue;
		fixture_open(&fixture, 1, 1024 * 1024, 4);
		fsimg_test_meta_fail_after(fixture.ctx, (fsimg_meta_fault_t)point, 1, ENOSPC);
		CHECK(fsimg_array_new(&fixture.session, 8, 8192, &array, &error) == FSIMG_EIO);
		CHECK(array == NULL && error.os_error == ENOSPC);
		fixture_close(&fixture);
	}
	for (uint64_t attempt = 1; attempt < 10; attempt++) {
		fixture_open(&fixture, 1, 1024 * 1024, 4);
		fsimg_test_fail_alloc_after(fixture.ctx, attempt);
		status = fsimg_array_new(&fixture.session, 8, 8192, &array, &error);
		if (status == FSIMG_OK)
			fsimg_array_free(array);
		else {
			CHECK(status == FSIMG_ENOMEM && array == NULL);
			CHECK(error.status == FSIMG_ENOMEM);
		}
		fixture_close(&fixture);
		if (status == FSIMG_OK)
			break;
	}
}

static void
test_retained_dirty_page(void)
{
	fixture_t fixture;
	fsimg_store_t *a, *b, *c;
	fsimg_error_t error;
	unsigned char value;

	fixture_open(&fixture, 1, 1024 * 1024, 4);
	CHECK(fsimg_store_new(&fixture.session, &a, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(a, 8192, NULL) == FSIMG_OK);
	value = 0x6e;
	CHECK(fsimg_store_write(a, 0, &value, 1, NULL) == FSIMG_OK);
	CHECK(fsimg_store_new(&fixture.session, &b, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(b, 1, NULL) == FSIMG_OK);
	/* An uncached resident page reads as zero without evicting anything. */
	CHECK(fsimg_store_read(b, 0, &value, 1, NULL) == FSIMG_OK);
	CHECK(value == 0);
	fsimg_test_meta_fail_after(fixture.ctx, FSIMG_META_WRITE, 1, ENOSPC);
	value = 0x11;
	CHECK(fsimg_store_write(b, 0, &value, 1, &error) == FSIMG_EIO);
	CHECK(error.os_error == ENOSPC);
	CHECK(fsimg_store_read(a, 0, &value, 1, NULL) == FSIMG_OK);
	CHECK(value == 0x6e);
	/* Evicting the page writes it, so reading it back reaches the host. */
	CHECK(fsimg_store_new(&fixture.session, &c, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(c, 1, NULL) == FSIMG_OK);
	value = 0x22;
	CHECK(fsimg_store_write(c, 0, &value, 1, NULL) == FSIMG_OK);
	fsimg_test_meta_fail_after(fixture.ctx, FSIMG_META_READ, 1, EIO);
	CHECK(fsimg_store_read(a, 0, &value, 1, &error) == FSIMG_EIO);
	CHECK(fsimg_store_read(c, 0, &value, 1, NULL) == FSIMG_OK);
	CHECK(value == 0x22);
	CHECK(fsimg_store_read(a, 0, &value, 1, NULL) == FSIMG_OK);
	CHECK(value == 0x6e);
	fsimg_store_free(a);
	fsimg_store_free(b);
	fsimg_store_free(c);
	fixture_close(&fixture);
}

static void
test_exclusive_scratch(void)
{
	fixture_t fixture;
	fsimg_store_t *store;
	struct stat st;
	int directory;
	char name[64];

	fixture_open(&fixture, 1, 1024 * 1024, 4);
	directory = fixture.ctx->options.scratch_directory_fd;
	/* Preexisting symlinks and regular files must never be followed/replaced. */
	CHECK(symlinkat("outside", directory, "fsimg-meta-v1-0000000000000001") == 0);
	CHECK(fsimg_store_new(&fixture.session, &store, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(store, 8192, NULL) == FSIMG_OK);
	CHECK(fstatat(directory, "fsimg-meta-v1-0000000000000001", &st,
	    AT_SYMLINK_NOFOLLOW) == 0);
	CHECK(S_ISLNK(st.st_mode));
	CHECK(fstatat(directory, "fsimg-meta-v1-0000000000000002", &st, 0) == -1);
	CHECK(errno == ENOENT);
	fsimg_store_free(store);
	CHECK(unlinkat(directory, "fsimg-meta-v1-0000000000000001", 0) == 0);
	for (uint64_t i = 3; i < 131; i++) {
		snprintf(name, sizeof(name), "fsimg-meta-v1-%016" PRIx64, i);
		CHECK(mkdirat(directory, name, 0700) == 0);
	}
	CHECK(fsimg_store_new(&fixture.session, &store, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(store, 8192, NULL) == FSIMG_EIO);
	fsimg_store_free(store);
	for (uint64_t i = 3; i < 131; i++) {
		snprintf(name, sizeof(name), "fsimg-meta-v1-%016" PRIx64, i);
		CHECK(unlinkat(directory, name, AT_REMOVEDIR) == 0);
	}
	fixture_close(&fixture);
}

static int
compare_bytes(const void *a, size_t a_size, const void *b, size_t b_size,
    void *argument FSIMG_UNUSED)
{
	int result;
	size_t common;

	common = a_size < b_size ? a_size : b_size;
	result = memcmp(a, b, common);
	if (result != 0)
		return (result);
	return ((a_size > b_size) - (a_size < b_size));
}

static void
test_input_survives_spill_failure(void)
{
	fixture_t fixture;
	fsimg_stream_t *input, *output;
	unsigned char buffer[100];
	uint64_t cursor;
	size_t length;

	for (unsigned point = FSIMG_META_RESIZE; point <= FSIMG_META_WRITE; point++) {
		if (point == FSIMG_META_READ)
			continue;
		fixture_open(&fixture, 1, 1024 * 1024, 4);
		CHECK(fsimg_stream_new(&fixture.session, sizeof(buffer), sizeof(buffer), &input, NULL) == FSIMG_OK);
		memset(buffer, 0x42, sizeof(buffer));
		CHECK(fsimg_stream_append(input, buffer, sizeof(buffer), NULL, NULL) == FSIMG_OK);
		CHECK(fsimg_stream_seal(input, NULL) == FSIMG_OK);
		fsimg_test_meta_fail_after(fixture.ctx, (fsimg_meta_fault_t)point, 1, ENOSPC);
		CHECK(fsimg_stream_sort(input, compare_bytes, NULL, NULL, &output, NULL) == FSIMG_EIO);
		CHECK(output == NULL);
		cursor = 0;
		CHECK(fsimg_stream_next(input, &cursor, buffer, sizeof(buffer), &length, NULL) == FSIMG_OK);
		CHECK(length == sizeof(buffer) && buffer[0] == 0x42);
		fsimg_stream_free(input);
		fixture_close(&fixture);
	}
}

static void
test_aggregate_resident_lengths(void)
{
	fixture_t fixture;
	fsimg_store_t *stores[4];
	fsimg_error_t error;

	fixture_open(&fixture, 1, 4096 + 16, 5);
	for (size_t i = 0; i < 4; i++)
		CHECK(fsimg_store_new(&fixture.session, &stores[i], NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(stores[0], 4096, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(stores[1], 4096, NULL) == FSIMG_OK);
	CHECK(fsimg_store_grow(stores[2], 4096, &error) == FSIMG_ELIMIT);
	CHECK(error.resource == FSIMG_RESOURCE_SCRATCH);
	for (size_t i = 0; i < 4; i++)
		fsimg_store_free(stores[i]);
	fixture_close(&fixture);
}

static void
test_transactional_eviction(void)
{
	fixture_t fixture;
	fsimg_store_t *resident, *backed;
	fsimg_stats_t before, after;
	unsigned char value;

	for (unsigned point = FSIMG_META_RESIZE; point <= FSIMG_META_WRITE; point++) {
		if (point == FSIMG_META_READ)
			continue;
		fixture_open(&fixture, 1, 1024 * 1024, 4);
		CHECK(fsimg_store_new(&fixture.session, &backed, NULL) == FSIMG_OK);
		CHECK(fsimg_store_grow(backed, 8192, NULL) == FSIMG_OK);
		CHECK(fsimg_store_new(&fixture.session, &resident, NULL) == FSIMG_OK);
		CHECK(fsimg_store_grow(resident, 1, NULL) == FSIMG_OK);
		value = 0x71;
		CHECK(fsimg_store_write(resident, 0, &value, 1, NULL) == FSIMG_OK);
		CHECK(fsimg_ctx_get_stats(fixture.ctx, &before, NULL) == FSIMG_OK);
		fsimg_test_meta_fail_after(fixture.ctx, (fsimg_meta_fault_t)point, 1, ENOSPC);
		CHECK(fsimg_store_read(backed, 0, &value, 1, NULL) == FSIMG_EIO);
		CHECK(fsimg_store_read(resident, 0, &value, 1, NULL) == FSIMG_OK);
		CHECK(value == 0x71);
		CHECK(fsimg_ctx_get_stats(fixture.ctx, &after, NULL) == FSIMG_OK);
		CHECK(after.descriptors == before.descriptors);
		CHECK(after.scratch_bytes == before.scratch_bytes);
		CHECK(after.scratch_physical_bytes == before.scratch_physical_bytes);
		CHECK(fsimg_store_read(backed, 0, &value, 1, NULL) == FSIMG_OK);
		CHECK(value == 0);
		CHECK(fsimg_store_read(resident, 0, &value, 1, NULL) == FSIMG_OK);
		CHECK(value == 0x71);
		fsimg_store_free(backed);
		fsimg_store_free(resident);
		fixture_close(&fixture);
	}
}

static void
test_scratch_overflow(void)
{
	fixture_t fixture;
	fsimg_store_t *store;
	fsimg_error_t error;

	fixture_open(&fixture, 1, UINT64_MAX, 4);
	CHECK(fsimg_store_new(&fixture.session, &store, NULL) == FSIMG_OK);
	/* Model a reservation total near the integer limit without huge files. */
	fixture.ctx->stats.scratch_bytes = UINT64_MAX - 8191;
	CHECK(fsimg_store_grow(store, 8192, &error) == FSIMG_ELIMIT);
	CHECK(error.resource == FSIMG_RESOURCE_SCRATCH);
	fixture.ctx->stats.scratch_bytes = 0;
	fsimg_store_free(store);
	fixture_close(&fixture);
}

static void
test_sort_work_limit(void)
{
	fixture_t fixture;
	fsimg_stream_t *input, *output;
	fsimg_error_t error;
	unsigned char value;

	fixture_open(&fixture, 8, 1024 * 1024, 4);
	CHECK(fsimg_stream_new(&fixture.session, 1, 1, &input, NULL) == FSIMG_OK);
	for (unsigned i = 0; i < 100; i++) {
		value = (unsigned char)(100 - i);
		CHECK(fsimg_stream_append(input, &value, 1, NULL, NULL) == FSIMG_OK);
	}
	CHECK(fsimg_stream_seal(input, NULL) == FSIMG_OK);
	fixture.ctx->options.max_work = fixture.session.progress.work + 1;
	CHECK(fsimg_stream_sort(input, compare_bytes, NULL, NULL, &output, &error) == FSIMG_ELIMIT);
	CHECK(output == NULL && error.resource == FSIMG_RESOURCE_WORK);
	fsimg_stream_free(input);
	fixture_close(&fixture);
}

/* The domain is 2 MiB of 512-byte units starting at 4 KiB. */
static const fsimg_extent_domain_t extent_domain = {
	.offset = 4096,
	.length = 4096 * 512,
	.unit_bytes = 512
};

static fsimg_status_t
count_extent(void *arg, const fsimg_extent_t *extent, fsimg_error_t *error)
{
	uint64_t *bytes = arg;

	(void)error;
	*bytes += extent->length;
	return (FSIMG_OK);
}

static void
test_extent_index_initial_stop(void)
{
	fixture_t fixture;
	fsimg_extent_index_t *index;

	fixture_open(&fixture, 4, 1024 * 1024, 4);
	CHECK(!fsimg_extent_index_stopped(NULL));
	CHECK(fsimg_extent_index_new(&fixture.session, &extent_domain, &index,
	    NULL) == FSIMG_OK);
	CHECK(!fsimg_extent_index_stopped(index));
	fsimg_extent_index_free(index);
	fixture_close(&fixture);
}

static void
check_extent_index_end(bool stopped)
{
	fixture_t fixture;
	fsimg_extent_index_t *index;
	fsimg_extent_t extent = { 0, 4096, 512 }, found;
	fsimg_error_t error = {0};

	fixture_open(&fixture, 4, 1024 * 1024, 4);
	CHECK(fsimg_extent_index_new(&fixture.session, &extent_domain, &index,
	    NULL) == FSIMG_OK);
	CHECK(fsimg_extent_index_append(index, &extent, NULL) == FSIMG_OK);
	if (stopped)
		fsimg_extent_index_stop(index);
	CHECK(fsimg_extent_index_stopped(index) == stopped);
	CHECK(fsimg_extent_index_lookup(index, 511, &found, &error) == FSIMG_OK);
	CHECK(found.logical_offset == extent.logical_offset);
	CHECK(found.image_offset == extent.image_offset);
	CHECK(found.length == extent.length);
	CHECK(fsimg_extent_index_lookup(index, 512, &found, &error) ==
	    FSIMG_ECORRUPT);
	CHECK(error.status == FSIMG_ECORRUPT);
	if (error.operation != (stopped ? FSIMG_OP_READER : FSIMG_OP_METADATA))
		fprintf(stderr, "%s extent index: expected %s, got operation %d: %s\n",
		    stopped ? "stopped" : "unstopped",
		    stopped ? "FSIMG_OP_READER" : "FSIMG_OP_METADATA",
		    (int)error.operation, error.message);
	CHECK(error.operation == (stopped ? FSIMG_OP_READER : FSIMG_OP_METADATA));
	CHECK(strcmp(error.message, stopped ? "image is truncated" :
	    "offset exceeds its indexed allocation") == 0);
	fsimg_extent_index_free(index);
	fixture_close(&fixture);
}

static void
test_extent_index_stopped_end(void)
{
	check_extent_index_end(true);
}

static void
test_extent_index_unstopped_end(void)
{
	check_extent_index_end(false);
}

static void
test_extent_index(void)
{
	static const fsimg_extent_t invalid[] = {
		{ .logical_offset = 512, .image_offset = 4096, .length = 512 },
		{ .logical_offset = 0, .image_offset = 4096, .length = 0 },
		{ .logical_offset = 0, .image_offset = 4096, .length = 100 },
		{ .logical_offset = 0, .image_offset = 4096 + 7, .length = 512 },
		{ .logical_offset = 0, .image_offset = 0, .length = 512 },
		{ .logical_offset = 0, .image_offset = 4096 + 4095 * 512,
		    .length = 1024 },
		{ .logical_offset = 0, .image_offset = 4096,
		    .length = UINT64_MAX - 511 }
	};
	static const fsimg_extent_domain_t bad_domains[] = {
		{ .offset = 0, .length = 4096, .unit_bytes = 0 },
		{ .offset = 0, .length = 4000, .unit_bytes = 512 },
		{ .offset = UINT64_MAX - 511, .length = 1024, .unit_bytes = 512 }
	};
	fixture_t fixture;
	fsimg_extent_index_t *index;
	fsimg_extent_t extent;
	uint64_t bytes;

	fixture_open(&fixture, 4, 1024 * 1024, 4);
	for (size_t i = 0; i < sizeof(bad_domains) / sizeof(bad_domains[0]); i++) {
		CHECK(fsimg_extent_index_new(&fixture.session, &bad_domains[i],
		    &index, NULL) == FSIMG_EINVAL);
		CHECK(index == NULL);
	}
	/* Each invalid extent is rejected before it changes the index. */
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		CHECK(fsimg_extent_index_new(&fixture.session, &extent_domain,
		    &index, NULL) == FSIMG_OK);
		CHECK(fsimg_extent_index_append(index, &invalid[i], NULL) ==
		    FSIMG_ECORRUPT);
		CHECK(fsimg_extent_index_length(index) == 0);
		fsimg_extent_index_free(index);
	}

	/* Physically adjacent extents coalesce; a gap starts a new record. A
	 * logical gap, overlap or out-of-order extent is rejected.
	 */
	CHECK(fsimg_extent_index_new(&fixture.session, &extent_domain, &index,
	    NULL) == FSIMG_OK);
	extent = (fsimg_extent_t){ 0, 4096, 1024 };
	CHECK(fsimg_extent_index_append(index, &extent, NULL) == FSIMG_OK);
	extent = (fsimg_extent_t){ 1024, 4096 + 1024, 512 };
	CHECK(fsimg_extent_index_append(index, &extent, NULL) == FSIMG_OK);
	CHECK(fsimg_test_extent_count(index) == 1);
	extent = (fsimg_extent_t){ 1536, 4096 + 8192, 512 };
	CHECK(fsimg_extent_index_append(index, &extent, NULL) == FSIMG_OK);
	CHECK(fsimg_test_extent_count(index) == 2);
	CHECK(fsimg_extent_index_length(index) == 2048);
	extent = (fsimg_extent_t){ 1536, 4096 + 16384, 512 };
	CHECK(fsimg_extent_index_append(index, &extent, NULL) == FSIMG_ECORRUPT);
	extent = (fsimg_extent_t){ 2560, 4096 + 16384, 512 };
	CHECK(fsimg_extent_index_append(index, &extent, NULL) == FSIMG_ECORRUPT);
	CHECK(fsimg_extent_index_length(index) == 2048);

	/* A lookup returns the whole containing extent, wherever it starts. */
	CHECK(fsimg_extent_index_lookup(index, 1535, &extent, NULL) == FSIMG_OK);
	CHECK(extent.logical_offset == 0 && extent.image_offset == 4096 &&
	    extent.length == 1536);
	CHECK(fsimg_extent_index_lookup(index, 1536, &extent, NULL) == FSIMG_OK);
	CHECK(extent.logical_offset == 1536 && extent.image_offset == 4096 + 8192);
	CHECK(fsimg_extent_index_lookup(index, 0, &extent, NULL) == FSIMG_OK);
	CHECK(extent.logical_offset == 0);
	CHECK(fsimg_extent_index_lookup(index, 2048, &extent, NULL) ==
	    FSIMG_ECORRUPT);
	bytes = 0;
	CHECK(fsimg_extent_index_walk(index, count_extent, &bytes, NULL) == FSIMG_OK);
	CHECK(bytes == 2048);
	fsimg_extent_index_free(index);

	/* NULL is the empty index. */
	bytes = 0;
	CHECK(fsimg_extent_index_length(NULL) == 0);
	CHECK(fsimg_extent_index_lookup(NULL, 0, &extent, NULL) == FSIMG_ECORRUPT);
	CHECK(fsimg_extent_index_walk(NULL, count_extent, &bytes, NULL) == FSIMG_OK);
	CHECK(bytes == 0);
	fsimg_extent_index_free(NULL);
	fixture_close(&fixture);
}

/* Fragments spill beyond one cache page. Records read back from scratch are
 * untrusted, and scratch failures surface without leaking the index.
 */
static void
test_extent_scratch(void)
{
	static const fsimg_meta_fault_t append_faults[] = {
		FSIMG_META_RESIZE, FSIMG_META_WRITE
	};
	const uint64_t fragments = 1000;
	fixture_t fixture;
	fsimg_extent_index_t *index;
	fsimg_extent_t extent;
	unsigned char saved[24], damaged[24];
	uint64_t before, offset, bytes;
	fsimg_status_t status;

	fixture_open(&fixture, 1, 1024 * 1024, 4);
	CHECK(fsimg_extent_index_new(&fixture.session, &extent_domain, &index,
	    NULL) == FSIMG_OK);
	/* Fragment i holds logical unit i in physical unit 2i. */
	for (uint64_t i = 0; i < fragments; i++) {
		extent = (fsimg_extent_t){ i * 512, 4096 + i * 1024, 512 };
		CHECK(fsimg_extent_index_append(index, &extent, NULL) == FSIMG_OK);
	}
	CHECK(fsimg_test_extent_count(index) == fragments);

	/* A sequential pass reads each record once: at most two page accesses. */
	before = fixture.session.progress.work;
	for (offset = 0; offset < fragments * 512; offset += 128) {
		CHECK(fsimg_extent_index_lookup(index, offset, &extent, NULL) ==
		    FSIMG_OK);
		CHECK(extent.image_offset == 4096 + offset / 512 * 1024);
	}
	CHECK(fixture.session.progress.work - before <= 2 * fragments + 4);
	for (uint64_t i = 0; i < fragments; i++) {
		offset = (i * 7919) % fragments * 512 + 3;
		CHECK(fsimg_extent_index_lookup(index, offset, &extent, NULL) ==
		    FSIMG_OK);
		CHECK(extent.logical_offset == offset - 3 &&
		    extent.image_offset == 4096 + (offset - 3) * 2);
	}

	/* A record redirected below the domain fails every reader of it. */
	CHECK(fsimg_store_read(fsimg_test_extent_records(index), 500 * 24, saved,
	    sizeof(saved), NULL) == FSIMG_OK);
	bcopy(saved, damaged, sizeof(damaged));
	fsimg_store_le64(damaged + 8, 0);
	CHECK(fsimg_store_write(fsimg_test_extent_records(index), 500 * 24,
	    damaged, sizeof(damaged), NULL) == FSIMG_OK);
	CHECK(fsimg_extent_index_lookup(index, 500 * 512, &extent, NULL) ==
	    FSIMG_ECORRUPT);
	bytes = 0;
	CHECK(fsimg_extent_index_walk(index, count_extent, &bytes, NULL) ==
	    FSIMG_ECORRUPT);
	/* A valid-looking record at the wrong logical offset breaks tiling. */
	bcopy(saved, damaged, sizeof(damaged));
	fsimg_store_le64(damaged, 499 * 512);
	CHECK(fsimg_store_write(fsimg_test_extent_records(index), 500 * 24,
	    damaged, sizeof(damaged), NULL) == FSIMG_OK);
	CHECK(fsimg_extent_index_walk(index, count_extent, &bytes, NULL) ==
	    FSIMG_ECORRUPT);
	CHECK(fsimg_store_write(fsimg_test_extent_records(index), 500 * 24,
	    saved, sizeof(saved), NULL) == FSIMG_OK);
	bytes = 0;
	CHECK(fsimg_extent_index_walk(index, count_extent, &bytes, NULL) == FSIMG_OK);
	CHECK(bytes == fragments * 512);

	/* In-domain damage that per-record checks accept still fails a lookup:
	 * the successor of the cached record must start where it ends, and the
	 * record binary search selects must contain the offset.
	 */
	CHECK(fsimg_extent_index_lookup(index, 10 * 512, &extent, NULL) == FSIMG_OK);
	CHECK(fsimg_store_read(fsimg_test_extent_records(index), 11 * 24, saved,
	    sizeof(saved), NULL) == FSIMG_OK);
	bcopy(saved, damaged, sizeof(damaged));
	fsimg_store_le64(damaged, 20 * 512);
	CHECK(fsimg_store_write(fsimg_test_extent_records(index), 11 * 24,
	    damaged, sizeof(damaged), NULL) == FSIMG_OK);
	CHECK(fsimg_extent_index_lookup(index, 11 * 512, &extent, NULL) ==
	    FSIMG_ECORRUPT);
	CHECK(fsimg_store_write(fsimg_test_extent_records(index), 11 * 24,
	    saved, sizeof(saved), NULL) == FSIMG_OK);
	CHECK(fsimg_store_read(fsimg_test_extent_records(index), 700 * 24, saved,
	    sizeof(saved), NULL) == FSIMG_OK);
	bcopy(saved, damaged, sizeof(damaged));
	fsimg_store_le64(damaged, 699 * 512);
	CHECK(fsimg_store_write(fsimg_test_extent_records(index), 700 * 24,
	    damaged, sizeof(damaged), NULL) == FSIMG_OK);
	CHECK(fsimg_extent_index_lookup(index, 700 * 512 + 3, &extent, NULL) ==
	    FSIMG_ECORRUPT);
	CHECK(fsimg_store_write(fsimg_test_extent_records(index), 700 * 24,
	    saved, sizeof(saved), NULL) == FSIMG_OK);
	CHECK(fsimg_extent_index_lookup(index, 700 * 512 + 3, &extent, NULL) ==
	    FSIMG_OK);

	/* Spilled reads fail through lookup. */
	fsimg_test_meta_fail_after(fixture.ctx, FSIMG_META_READ, 1, EIO);
	CHECK(fsimg_extent_index_lookup(index, 3, &extent, NULL) == FSIMG_EIO);
	fsimg_extent_index_free(index);
	fixture_close(&fixture);

	/* Growth and record writes fail through append. */
	for (size_t i = 0; i < sizeof(append_faults) / sizeof(append_faults[0]); i++) {
		fixture_open(&fixture, 1, 1024 * 1024, 4);
		CHECK(fsimg_extent_index_new(&fixture.session, &extent_domain,
		    &index, NULL) == FSIMG_OK);
		fsimg_test_meta_fail_after(fixture.ctx, append_faults[i], 1, ENOSPC);
		status = FSIMG_OK;
		for (uint64_t j = 0; j < fragments && status == FSIMG_OK; j++) {
			extent = (fsimg_extent_t){ j * 512, 4096 + j * 1024, 512 };
			status = fsimg_extent_index_append(index, &extent, NULL);
		}
		CHECK(status == FSIMG_EIO);
		fsimg_extent_index_free(index);
		fixture_close(&fixture);
	}
	/* Two record pages spill past the one cache page. Looking up record 0
	 * evicts the last record's page, so merging into that record must read
	 * it back, and the injected read failure fails the append itself.
	 */
	fixture_open(&fixture, 1, 1024 * 1024, 4);
	CHECK(fsimg_extent_index_new(&fixture.session, &extent_domain, &index,
	    NULL) == FSIMG_OK);
	for (uint64_t j = 0; j < 200; j++) {
		extent = (fsimg_extent_t){ j * 512, 4096 + j * 1024, 512 };
		CHECK(fsimg_extent_index_append(index, &extent, NULL) == FSIMG_OK);
	}
	CHECK(fsimg_extent_index_lookup(index, 0, &extent, NULL) == FSIMG_OK);
	fsimg_test_meta_fail_after(fixture.ctx, FSIMG_META_READ, 1, EIO);
	extent = (fsimg_extent_t){ 200 * 512, 4096 + 199 * 1024 + 512, 512 };
	CHECK(fsimg_extent_index_append(index, &extent, NULL) == FSIMG_EIO);
	CHECK(fsimg_test_extent_count(index) == 200);
	CHECK(fsimg_extent_index_length(index) == 200 * 512);
	fsimg_extent_index_free(index);
	fixture_close(&fixture);
	for (uint64_t attempt = 1; attempt < 10; attempt++) {
		fixture_open(&fixture, 1, 1024 * 1024, 4);
		fsimg_test_fail_alloc_after(fixture.ctx, attempt);
		status = fsimg_extent_index_new(&fixture.session, &extent_domain,
		    &index, NULL);
		CHECK(status == FSIMG_OK || (status == FSIMG_ENOMEM && index == NULL));
		fsimg_extent_index_free(index);
		fixture_close(&fixture);
		if (status == FSIMG_OK)
			break;
	}
}

int
main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "--aggregate-resident") == 0) {
		test_aggregate_resident_lengths();
		return (0);
	}
	if (argc == 2 && strcmp(argv[1], "--scratch-overflow") == 0) {
		test_scratch_overflow();
		return (0);
	}
	if (argc == 2 && strcmp(argv[1], "--sort-work-limit") == 0) {
		test_sort_work_limit();
		return (0);
	}
	CHECK(argc == 1);
	test_arrays();
	test_resident();
	test_streams();
	test_stream_fixed_shape();
	test_stream_minimum_shape();
	test_stream_append_shape();
	test_stream_null_length();
	test_sort_refuses_wrong_shape();
	test_stream_stack();
	test_sparse_and_quotas();
	test_spilled_growth_host_calls();
	test_budget_sized_cache();
	test_cache_growth_stays_within_its_maximum();
	test_cache_growth();
	test_failures();
	test_retained_dirty_page();
	test_exclusive_scratch();
	test_input_survives_spill_failure();
	test_aggregate_resident_lengths();
	test_transactional_eviction();
	test_scratch_overflow();
	test_sort_work_limit();
	test_extent_index_initial_stop();
	test_extent_index_unstopped_end();
	test_extent_index_stopped_end();
	test_extent_index();
	test_extent_scratch();
	return (0);
}
