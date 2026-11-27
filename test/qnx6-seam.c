/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <string.h>
#include <strings.h>

#include "test.h"
#include "../lib/formats/qnx6/verify.c"
#include "../lib/formats/qnx6/bitmap.c"

typedef struct memory_image {
	unsigned char	*bytes;
	uint64_t	 length;
} memory_image_t;

static fsimg_status_t image_size(void *, uint64_t *, fsimg_error_t *);
static fsimg_status_t image_read(void *, uint64_t, void *, size_t, size_t *,
    fsimg_error_t *);
static fsimg_status_t image_write(void *, uint64_t, const void *, size_t,
    size_t *, fsimg_error_t *);
static void open_reader(fsimg_ctx_t *, memory_image_t *, fsimg_io_t **,
    fsimg_reader_t **);
static fsimg_stream_t *record_stream(fsimg_reader_t *, uint32_t, const void *,
    size_t);
static void test_reference_next(fsimg_reader_t *);
static void test_owner_next(fsimg_reader_t *);
static void test_check_recorded(fsimg_reader_t *);

static fsimg_status_t
image_size(void *argument, uint64_t *length,
    fsimg_error_t *error FSIMG_UNUSED)
{
	memory_image_t *image = argument;

	*length = image->length;
	return (FSIMG_OK);
}

static fsimg_status_t
image_read(void *argument, uint64_t offset, void *buffer, size_t length,
    size_t *transferred, fsimg_error_t *error FSIMG_UNUSED)
{
	memory_image_t *image = argument;

	CHECK(offset <= image->length);
	if (length > image->length - offset)
		length = (size_t)(image->length - offset);
	bcopy(image->bytes + offset, buffer, length);
	*transferred = length;
	return (FSIMG_OK);
}

static fsimg_status_t
image_write(void *argument, uint64_t offset, const void *buffer, size_t length,
    size_t *transferred, fsimg_error_t *error FSIMG_UNUSED)
{
	memory_image_t *image = argument;

	CHECK(offset <= image->length && length <= image->length - offset);
	bcopy(buffer, image->bytes + offset, length);
	*transferred = length;
	return (FSIMG_OK);
}

/* Open a real, empty QNX6 volume so geometry and bitmap queries use the
 * reader's normal initialized state. Image bytes and metadata stay in RAM.
 */
static void
open_reader(fsimg_ctx_t *ctx, memory_image_t *image, fsimg_io_t **io,
    fsimg_reader_t **reader)
{
	fsimg_writer_t *writer;
	const fsimg_plan_t *plan;
	fsimg_plan_info_t info;
	fsimg_write_options_t options;
	fsimg_io_ops_t ops;

	fsimg_write_options_init(&options);
	options.flags |= FSIMG_WRITE_REPRODUCIBLE;
	CHECK(fsimg_writer_new(ctx, "qnx6", &options, &writer, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_plan(writer, &plan, NULL) == FSIMG_OK);
	CHECK(fsimg_plan_get_info(plan, &info, NULL) == FSIMG_OK);
	image->length = info.volume_bytes;
	image->bytes = malloc((size_t)image->length);
	CHECK(image->bytes != NULL);
	memset(image->bytes, 0xa5, (size_t)image->length);
	fsimg_io_ops_init(&ops);
	ops.get_size = image_size;
	ops.read_at = image_read;
	ops.write_at = image_write;
	CHECK(fsimg_io_from_callbacks(ctx, &ops, image, io, NULL) == FSIMG_OK);
	CHECK(fsimg_writer_emit(writer, *io, NULL) == FSIMG_OK);
	fsimg_writer_free(writer);
	CHECK(fsimg_reader_open(ctx, *io, NULL, reader, NULL) == FSIMG_OK);
}

/* One sealed scratch record, with capacity for the supplied record. */
static fsimg_stream_t *
record_stream(fsimg_reader_t *reader, uint32_t capacity, const void *record,
    size_t length)
{
	fsimg_stream_t *stream;

	CHECK(fsimg_stream_new(&reader->session, capacity, &stream, NULL) ==
	    FSIMG_OK);
	CHECK(fsimg_stream_append(stream, record, length, NULL, NULL) == FSIMG_OK);
	CHECK(fsimg_stream_seal(stream, NULL) == FSIMG_OK);
	return (stream);
}

/* A complete reference is decoded; a short or long reference is corrupt and must
 * leave the caller's zero sentinel untouched.
 */
static void
test_reference_next(fsimg_reader_t *reader)
{
	const unsigned char short_record[] = { 0xff, 0xff };
	const unsigned char long_record[5] = { 0xff, 0xff, 0xff, 0xff, 0xff };
	unsigned char record[4];
	fsimg_stream_t *stream;
	uint64_t cursor;
	uint32_t next;

	fsimg_store_le32(record, 7);
	stream = record_stream(reader, sizeof(record), record, sizeof(record));
	cursor = 0;
	next = 0;
	CHECK(reference_next(stream, &cursor, &next, NULL) == FSIMG_OK);
	CHECK(next == 7);
	fsimg_stream_free(stream);

	stream = record_stream(reader, sizeof(record), short_record,
	    sizeof(short_record));
	cursor = 0;
	next = 0;
	CHECK(reference_next(stream, &cursor, &next, NULL) == FSIMG_ECORRUPT);
	fsimg_stream_free(stream);
	CHECK(next == 0);

	stream = record_stream(reader, sizeof(long_record), long_record,
	    sizeof(long_record));
	cursor = 0;
	next = 0;
	CHECK(reference_next(stream, &cursor, &next, NULL) == FSIMG_ECORRUPT);
	CHECK(next == 0);
	fsimg_stream_free(stream);
}

/* A complete ownership run updates the cursor's decoded fields. A short or long
 * run is corrupt and leaves those fields untouched, as required by
 * specs/design-binary-primitives.md, "Bounds belong to the record boundary".
 */
static void
test_owner_next(fsimg_reader_t *reader)
{
	unsigned char record[OWNER_RECORD_BYTES];
	unsigned char long_record[OWNER_RECORD_BYTES + 1] = { 0 };
	qnx6_owner_cursor_t owners;

	fsimg_store_le32(record, 4);
	fsimg_store_le32(record + 4, 2);
	fsimg_store_le64(record + 8, 9);
	bzero(&owners, sizeof(owners));
	owners.stream = record_stream(reader, sizeof(record), record,
	    sizeof(record));
	CHECK(owner_next(reader, &owners, NULL) == FSIMG_OK);
	CHECK(owners.first == 4 && owners.end == 6 && owners.owner == 9);
	fsimg_stream_free(owners.stream);

	owners = (qnx6_owner_cursor_t){ .first = 1, .end = 3, .owner = 11 };
	owners.stream = record_stream(reader, sizeof(record), record, 4);
	CHECK(owner_next(reader, &owners, NULL) == FSIMG_ECORRUPT);
	CHECK(owners.first == 1 && owners.end == 3 && owners.owner == 11);
	fsimg_stream_free(owners.stream);

	owners = (qnx6_owner_cursor_t){ .first = 1, .end = 3, .owner = 11 };
	owners.stream = record_stream(reader, sizeof(long_record), long_record,
	    sizeof(long_record));
	CHECK(owner_next(reader, &owners, NULL) == FSIMG_ECORRUPT);
	CHECK(owners.first == 1 && owners.end == 3 && owners.owner == 11);
	fsimg_stream_free(owners.stream);
}

/* A full record naming allocated system block zero passes the bitmap
 * check; a short or long record is corrupt. test_owner_next also checks
 * that either wrong length leaves the decoded cursor untouched.
 */
static void
test_check_recorded(fsimg_reader_t *reader)
{
	const unsigned char short_record[] = { 0xff, 0xff };
	const unsigned char long_record[5] = { 0xff, 0xff, 0xff, 0xff, 0xff };
	fsimg_qnx6_reader_t *qnx6 = qnx6_state(reader);
	unsigned char record[4];

	CHECK(qnx6->record == NULL);
	fsimg_store_le32(record, 0);
	qnx6->record = record_stream(reader, sizeof(record), record, sizeof(record));
	CHECK(check_recorded(reader, NULL) == FSIMG_OK);
	fsimg_stream_free(qnx6->record);
	qnx6->record = record_stream(reader, sizeof(record), short_record,
	    sizeof(short_record));
	CHECK(check_recorded(reader, NULL) == FSIMG_ECORRUPT);
	fsimg_stream_free(qnx6->record);
	qnx6->record = record_stream(reader, sizeof(long_record), long_record,
	    sizeof(long_record));
	CHECK(check_recorded(reader, NULL) == FSIMG_ECORRUPT);
	fsimg_stream_free(qnx6->record);
	qnx6->record = NULL;
}

int
main(void)
{
	fsimg_ctx_t *ctx;
	fsimg_io_t *io;
	fsimg_reader_t *reader;
	memory_image_t image;

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	open_reader(ctx, &image, &io, &reader);
	test_owner_next(reader);
	test_check_recorded(reader);
	test_reference_next(reader);
	fsimg_reader_free(reader);
	fsimg_io_free(io);
	free(image.bytes);
	fsimg_ctx_free(ctx);
	return (0);
}
