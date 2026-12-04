/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_EMIT_H
#define FSIMG_EMIT_H

#include "writer.h"

#define FSIMG_EMIT_BUFFER_BYTES 65536u

/* One contiguous part of a file's planned allocation. A file's regions are
 * listed in logical order; their capacities sum to its allocated bytes.
 */
typedef struct fsimg_emit_region {
	uint64_t	 image_offset;
	uint64_t	 capacity;
} fsimg_emit_region_t;

/* A copy observer sees every byte a payload copy writes: once per transfer
 * batch, in the file's logical order, with the volume offset of the
 * batch's first byte. Logical order is volume order only within one
 * region. ZERO ranges and empty sources write nothing and are never
 * observed, and batch sizes are unspecified, so an observer that needs
 * alignment keeps its own phase. It runs inside the copy's work accounting
 * and cannot fail: it records, and the driver judges after the copy
 * returns.
 */
typedef void (*fsimg_emit_observer_t)(void *, const unsigned char *, size_t,
    uint64_t);

/* A placer gives a payload's regions one at a time, for a file whose
 * regions grow with its size (specs/design-emission.md#placed-copy): it
 * stores region index of the file, in logical order, and returns true, or
 * returns false once index is past the last region. A copy asks for
 * indices 0, 1, 2, ... in order, twice: through the end to check the
 * placement before the source opens, then as far as the bytes need to
 * copy. Every run from index 0 yields the same regions, so a placer may
 * keep a sequential iterator in its argument and restart it at index 0.
 * A placer cannot fail, and it ends: both are the driver's to ensure.
 */
typedef bool (*fsimg_emit_placer_t)(void *, uint64_t, fsimg_emit_region_t *);

/* Where one file's payload goes. The regions come from place, called with
 * placer_argument, or, when place is NULL, from the array regions of
 * region_count entries; a payload that gives both is a corrupt plan. length
 * is the file length the plan records and must equal the catalog's.
 * initialized is the prefix the format stores, with initialized <= length
 * <= total region capacity; everything after it stays zero. An empty file
 * has no regions. observe, when not NULL, is called with observer_argument
 * over every byte written.
 */
typedef struct fsimg_emit_payload {
	const fsimg_emit_region_t *regions;
	size_t		 region_count;
	fsimg_emit_placer_t place;
	void		*placer_argument;
	uint64_t	 length;
	uint64_t	 initialized;
	fsimg_emit_observer_t observe;
	void		*observer_argument;
} fsimg_emit_payload_t;

/* Emission is the only way a format driver writes image bytes. The emission
 * object is opaque: drivers cannot reach the sink, and the copy operation,
 * with the link-target read below, is their only path to source content.
 *
 * fsimg_emit_image() runs after the writer's pre-mutation checks and resize.
 * It zeroes every byte of the planned volume, then constructs the emission
 * object and passes it to the driver's emit operation. The object therefore
 * exists only once the destination is known to be zero, which is what lets
 * the copy operation skip zero ranges. It borrows the writer and its session
 * and lives only for the duration of the driver's emit call.
 */
fsimg_status_t fsimg_emit_image(fsimg_writer_t *, fsimg_io_t *,
    fsimg_error_t *);

/* The emission transfer buffer holds FSIMG_EMIT_BUFFER_BYTES. A driver may
 * encode metadata in it between operations. Its contents are unspecified
 * whenever the driver takes it, and fsimg_emit_copy() overwrites it, so a
 * driver initializes every byte it then writes. An encoded copy holds it
 * for its batches, and the call returns NULL while one runs.
 */
unsigned char *fsimg_emit_buffer(fsimg_emit_t *);

/* Write encoded bytes at a volume offset. The range must lie within the
 * planned volume; whether the bytes belong there is the driver's concern.
 */
fsimg_status_t fsimg_emit_write(fsimg_emit_t *, uint64_t, const void *,
    size_t, fsimg_error_t *);

/* Copy catalog entry id into its planned payload placement. A placement that
 * is inconsistent or leaves the volume fails before the source is opened.
 * The operation opens, copies, validates and closes the entry's source; the
 * source is closed on every outcome. It holds one region at a time, so a
 * placer's regions are copied in constant memory; a placer whose second
 * run gives a region outside the volume, or ends before the bytes do,
 * fails the copy as a corrupt plan.
 */
fsimg_status_t fsimg_emit_copy(fsimg_emit_t *, uint64_t,
    const fsimg_emit_payload_t *, fsimg_error_t *);

/* A content consumer receives an entry's bytes from a measured read or an
 * encoded copy (specs/design-emission.md#measured-reads-and-encoded-copies):
 * every byte once, in logical order, in batches of at most
 * FSIMG_EMIT_BUFFER_BYTES, ZERO ranges as zero bytes, then one call with
 * length 0 and bytes NULL marking the end. A failure it returns ends the
 * read and is returned from it.
 */
typedef fsimg_status_t (*fsimg_content_consumer_t)(void *,
    const unsigned char *, size_t, fsimg_error_t *);

/* Where an encoded copy goes. length is the file length the plan records
 * and must equal the catalog's; stored is the number of bytes the plan
 * says the encoding stores, at most the regions' total capacity. encode
 * consumes the content and hands each finished unit to fsimg_emit_put().
 * observe, when not NULL, sees every stored byte as in a payload copy.
 */
typedef struct fsimg_emit_encoding {
	const fsimg_emit_region_t *regions;
	size_t		 region_count;
	uint64_t	 length;
	uint64_t	 stored;
	fsimg_content_consumer_t encode;
	void		*encoder_argument;
	fsimg_emit_observer_t observe;
	void		*observer_argument;
} fsimg_emit_encoding_t;

/* Copy catalog entry id through the driver's encoder: a measured read whose
 * consumer is encoding->encode, with the batches in the emission buffer.
 * The regions are checked before the source is opened. Output that passes
 * encoding->stored, or ends short of it, is FSIMG_ESOURCE_CHANGED. The
 * source is closed on every outcome.
 */
fsimg_status_t fsimg_emit_encoded_copy(fsimg_emit_t *, uint64_t,
    const fsimg_emit_encoding_t *, fsimg_error_t *);

/* Store the next encoded bytes of the running encoded copy at the next
 * position of its regions. Called only from the copy's encoder; any other
 * call is FSIMG_ESTATE.
 */
fsimg_status_t fsimg_emit_put(fsimg_emit_t *, const void *, size_t,
    fsimg_error_t *);

/* The measured read: stream the content of catalog entry id, whose planned
 * length is length, to consumer through the one source lifecycle the copy
 * uses. It works while the driver plans and while it emits, allocates its
 * own batch buffer, and closes the source on every outcome; a length that
 * differs from the catalog's is a corrupt plan.
 */
fsimg_status_t fsimg_writer_measure(fsimg_writer_t *, uint64_t, uint64_t,
    fsimg_content_consumer_t, void *, fsimg_error_t *);

/* The link-target read (specs/design-emission.md#encoded-link-targets):
 * copy the whole target of symbolic-link entry id into target, which holds
 * FSIMG_SYMLINK_TARGET_MAX bytes, and store its length, for a driver that
 * encodes the target into metadata rather than copying it as payload. It
 * works while the driver plans and while it emits, owning the source
 * lifecycle as the copy does: it opens the source by stable ID, reads
 * exactly the catalog's declared length, validates, and closes it on every
 * outcome; a non-link entry is FSIMG_ESTATE. A target changed since
 * collection fails as a changed source when validation detects it; one
 * whose bytes changed under the same recorded metadata is the driver's to
 * catch, by comparing what it encodes with what it planned.
 */
fsimg_status_t fsimg_writer_link_target(fsimg_writer_t *, uint64_t,
    unsigned char *, size_t *, fsimg_error_t *);

#endif
