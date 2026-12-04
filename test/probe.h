/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_TEST_PROBE_H
#define FSIMG_TEST_PROBE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "format.h"

typedef struct test_probe {
	uint64_t	 cursor;
} test_probe_t;

static inline void
test_probe_reset(test_probe_t *probe)
{
	probe->cursor = 0;
}

/* Detection reads a contiguous prefix from offset zero, bounded by the
 * registry's probe size. Once a read breaks that sequence or makes no
 * progress, later reads count as ordinary metadata or content reads.
 * Zero initialization starts a sequence; reset starts a new one. Callers
 * checking a requested range before I/O use a copy, then take only the
 * delivered bytes on the original cursor (zero if the request did not fit).
 */
static inline bool
test_probe_prefix_take(test_probe_t *probe, uint64_t offset, size_t length)
{
	size_t limit = fsimg_format_probe_bytes(NULL);

	if (length != 0 && offset == probe->cursor && offset < limit &&
	    length <= limit - offset) {
		probe->cursor += length;
		return (true);
	}
	probe->cursor = limit;
	return (false);
}

#endif
