/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_LITTLEFS_TEST_H
#define FSIMG_LITTLEFS_TEST_H
#include <string.h>
#include <strings.h>
#include "internal.h"
#include "littlefs.h"
#include "littlefs-gen.h"
#include "test.h"
#define NITEMS(a) (sizeof(a) / sizeof((a)[0]))
typedef struct test_reader {
	fsimg_ctx_t *ctx;
	fsimg_io_t *io;
	fsimg_reader_t *reader;
} test_reader_t;
static fsimg_status_t image_read(void *, uint64_t, void *, size_t,
    size_t *, fsimg_error_t *);
static fsimg_status_t image_size(void *, uint64_t *, fsimg_error_t *);
static fsimg_status_t image_open(test_reader_t *, littlefs_gen_image_t *,
    unsigned, fsimg_error_t *);
static void image_close(test_reader_t *);
static littlefs_gen_config_t config(uint32_t, uint32_t);
static void root_start(littlefs_gen_log_t *, littlefs_gen_image_t *, unsigned);
static void put32(unsigned char *, uint32_t);
static void verdict(fsimg_status_t, fsimg_status_t, const fsimg_error_t *,
    const char *);
static fsimg_status_t
image_read(void *arg, uint64_t at, void *buf, size_t size, size_t *n,
    fsimg_error_t *error FSIMG_UNUSED)
{
	littlefs_gen_image_t *im = arg;

	*n = 0;
	if (at >= im->length)
		return (FSIMG_OK);
	if (size > im->length - at)
		size = im->length - at;
	bcopy(im->bytes + at, buf, size);
	*n = size;
	return (FSIMG_OK);
}
static fsimg_status_t
image_size(void *arg, uint64_t *size, fsimg_error_t *error FSIMG_UNUSED)
{
	*size = ((littlefs_gen_image_t *)arg)->length;
	return (FSIMG_OK);
}
static fsimg_status_t
image_open(test_reader_t *r, littlefs_gen_image_t *im, unsigned flags,
    fsimg_error_t *error)
{
	fsimg_io_ops_t ops;
	fsimg_read_options_t options;

	bzero(r, sizeof(*r));
	CHECK(fsimg_ctx_new(NULL, &r->ctx, NULL) == FSIMG_OK);
	fsimg_io_ops_init(&ops);
	ops.read_at = image_read;
	ops.get_size = image_size;
	CHECK(fsimg_io_from_callbacks(r->ctx, &ops, im, &r->io, NULL) == FSIMG_OK);
	fsimg_read_options_init(&options);
	options.format = "littlefs";
	options.flags = flags;
	return (fsimg_reader_open(r->ctx, r->io, &options, &r->reader, error));
}
static void
image_close(test_reader_t *r)
{
	fsimg_reader_free(r->reader);
	fsimg_io_free(r->io);
	fsimg_ctx_free(r->ctx);
}
static littlefs_gen_config_t
config(uint32_t size, uint32_t count)
{
	return ((littlefs_gen_config_t){ .version = 0x20000,
	    .block_size = size, .block_count = count });
}
static void
root_start(littlefs_gen_log_t *log, littlefs_gen_image_t *im, unsigned block)
{
	littlefs_gen_config_t c = config(im->block_size, im->block_count);

	littlefs_gen_start(log, im, block, block + 1);
	littlefs_gen_super_name(log);
	littlefs_gen_config(log, &c);
}
static void
put32(unsigned char *p, uint32_t v)
{
	for (unsigned i = 0; i < 4; i++)
		p[i] = v >> (8 * i);
}
static void
verdict(fsimg_status_t got, fsimg_status_t wanted, const fsimg_error_t *error,
    const char *phrase)
{
	if (got != wanted || (phrase != NULL &&
	    strstr(error->message, phrase) == NULL)) {
		fprintf(stderr, "status=%d wanted=%d phrase=%s message=%s\n",
		    got, wanted, phrase == NULL ? "" : phrase, error->message);
		CHECK(false);
	}
}
#endif
