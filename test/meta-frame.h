/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_TEST_META_FRAME_H
#define FSIMG_TEST_META_FRAME_H

#include "fsimg-endian.h"
#include "meta.h"
#include "test.h"

/* Append a complete, well-framed record of any length to a stream,
 * bypassing fsimg_stream_append's shape check. A frame outside the stream's
 * shape models damaged scratch: the stream keeps its production shape and
 * the frame codec, not the test, decides that the record is malformed.
 */
static inline void
append_scratch_frame(fsimg_stream_t *stream, const void *payload,
    size_t length)
{
	unsigned char header[8];
	uint64_t end;

	CHECK((uint64_t)length <= UINT32_MAX);
	end = stream->end + sizeof(header) + length;
	CHECK(fsimg_store_grow(stream->store, end, NULL) == FSIMG_OK);
	fsimg_store_le64(header, ((uint64_t)length << 32) | 1);
	CHECK(fsimg_store_write(stream->store, stream->end, header,
	    sizeof(header), NULL) == FSIMG_OK);
	CHECK(fsimg_store_write(stream->store, stream->end + sizeof(header),
	    payload, length, NULL) == FSIMG_OK);
	stream->end = end;
	stream->count++;
}

#endif
