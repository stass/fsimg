/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "fsimg.h"
#include "host.h"

/* The input is the whole volume. Each input is opened as exFAT through the
 * public reader, once after the probe and once with an assumed identity.
 * Each open reads the volume information, lists the tree and reads every
 * file's content within a budget; a second open of the same configuration
 * runs full verification, payload included.
 *
 * Mutations of the FAT, the allocation bitmap and the root's bitmap and
 * up-case entries reach the reader as they are. Three checksums gate the
 * rest: the boot region checksum covers the first eleven sectors, holding
 * the geometry, which must also agree with the backup boot region; the
 * up-case table checksum covers the table's contents; and each file or
 * benign entry set carries its own checksum. Each input whose checksums a
 * repair changes therefore runs again with all three recomputed and the
 * main boot region copied over the backup, so mutations reach the boot
 * geometry, the up-case table decoder and the file, stream extension and
 * name entries. A name must still match its stored hash, which needs the
 * volume's up-case table to compute and is left as it is. The harness
 * computes the checksums with its own code from the format's definition
 * rather than with the library's codec, so a fault in the library's
 * codec cannot hide behind the repair.
 *
 * The repaired input runs as an exact-length byte array and again as a
 * prefix of zero-filled logical storage. The reader requires the FAT to lie
 * within the input, so only the second form lets a mutated geometry declare
 * a FAT and bitmap far larger than the input, which exercises the resource
 * limits without allocating or transferring the logical volume.
 */
#define BOOT_SECTORS	12	/* sectors in each boot region */
#define BOOT_FLAGS	106	/* VolumeFlags, two bytes outside the checksum */
#define BOOT_IN_USE	112	/* PercentInUse, outside the checksum */
#define BOOT_HEAP	88	/* ClusterHeapOffset, in sectors */
#define BOOT_ROOT	96	/* FirstClusterOfRootDirectory */
#define BOOT_SECTOR_SHIFT 108	/* BytesPerSectorShift */
#define BOOT_CLUSTER_SHIFT 109	/* SectorsPerClusterShift */
#define ENTRY_BYTES	32
#define ENTRY_UPCASE	0x82	/* in-use up-case table directory entry */
#define ENTRY_FILE	0x85	/* in-use file directory entry */
#define ENTRY_STREAM	0xc0	/* in-use stream extension entry */
#define ENTRY_SECONDARY_COUNT 1	/* entries following a primary in its set */
#define ENTRY_SET_CHECKSUM 2	/* two bytes, outside the set checksum */
#define UPCASE_CHECKSUM	4	/* TableChecksum of the up-case entry */
#define ENTRY_FIRST_CLUSTER 20
#define ENTRY_DATA_LENGTH 24
#define CONTENT_BUDGET	(4u * 1024 * 1024)	/* per open */
#define LOGICAL_BYTES	(UINT64_C(128) * 1024 * 1024 * 1024)

typedef struct fuzz_input {
	const uint8_t	*data;
	size_t		 size;
	uint64_t	 logical_size;	/* zero-filled past size */
} fuzz_input_t;

static fsimg_status_t fuzz_size(void *, uint64_t *, fsimg_error_t *);
static fsimg_status_t fuzz_read(void *, uint64_t, void *, size_t, size_t *,
    fsimg_error_t *);
static uint32_t load_le32(const uint8_t *);
static uint64_t load_le64(const uint8_t *);
static void store_le32(uint8_t *, uint32_t);
static uint32_t checksum32(uint32_t, uint8_t);
static uint16_t checksum16(uint16_t, uint8_t);
static bool sector_shifts(const uint8_t *, size_t, unsigned *, unsigned *);
static bool repair_sets(uint8_t *, size_t);
static bool repair_upcase(uint8_t *, size_t);
static bool repair_boot(uint8_t *, size_t);
static void read_content(fsimg_reader_t *, const fsimg_entry_t *, size_t *);
static void open_once(fsimg_ctx_t *, fsimg_io_t *,
    const fsimg_read_options_t *);
static void exercise(const uint8_t *, size_t, uint64_t);
int LLVMFuzzerTestOneInput(const uint8_t *, size_t);

static fsimg_status_t
fuzz_size(void *argument, uint64_t *out, fsimg_error_t *error FSIMG_UNUSED)
{
	*out = ((fuzz_input_t *)argument)->logical_size;
	return (FSIMG_OK);
}

static fsimg_status_t
fuzz_read(void *argument, uint64_t offset, void *buffer, size_t length,
    size_t *transferred, fsimg_error_t *error FSIMG_UNUSED)
{
	fuzz_input_t *input = argument;
	size_t present = 0;

	if (offset > input->logical_size || length > input->logical_size - offset)
		abort();
	if (offset < input->size) {
		present = input->size - (size_t)offset;
		if (present > length)
			present = length;
		bcopy(input->data + (size_t)offset, buffer, present);
	}
	memset((unsigned char *)buffer + present, 0, length - present);
	*transferred = length;
	return (FSIMG_OK);
}

static uint32_t
load_le32(const uint8_t *p)
{
	return ((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
	    (uint32_t)p[3] << 24);
}

static uint64_t
load_le64(const uint8_t *p)
{
	return ((uint64_t)load_le32(p) | (uint64_t)load_le32(p + 4) << 32);
}

static void
store_le32(uint8_t *p, uint32_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
	p[2] = (uint8_t)(value >> 16);
	p[3] = (uint8_t)(value >> 24);
}

/* The exFAT 32-bit checksum step: rotate right by one, then add the byte. */
static uint32_t
checksum32(uint32_t sum, uint8_t byte)
{
	return ((sum >> 1 | sum << 31) + byte);
}

/* The exFAT 16-bit checksum step, used for entry sets. */
static uint16_t
checksum16(uint16_t sum, uint8_t byte)
{
	return ((uint16_t)((sum >> 1 | (uint32_t)sum << 15) + byte));
}

/* The sector and cluster shifts of the main boot sector when they are
 * legal ones (512- to 4096-byte sectors, clusters of at most 32 MiB), as
 * the reader requires before it trusts any other field.
 */
static bool
sector_shifts(const uint8_t *data, size_t size, unsigned *sector_shift,
    unsigned *cluster_shift)
{
	if (size < 512)
		return (false);
	*sector_shift = data[BOOT_SECTOR_SHIFT];
	*cluster_shift = data[BOOT_CLUSTER_SHIFT];
	return (*sector_shift >= 9 && *sector_shift <= 12 &&
	    *cluster_shift <= 25 - *sector_shift);
}

/* Recompute the checksum of every file entry set in the cluster heap: a
 * file entry followed by a stream extension and the rest of its secondary
 * count of in-use secondaries; report whether any changed. The scan steps
 * through the heap in entry-sized slots, as directories are
 * cluster-aligned, and takes each set as contiguous in the input, which
 * holds within a cluster and across adjacent clusters of a chain. A set
 * continued in a cluster elsewhere is resealed over the wrong bytes and
 * fails its checksum as it would unrepaired. A benign primary's set keeps
 * its stored checksum: the up-case table's words often look like one, and
 * resealing them would turn every input into a repaired one. Other heap
 * bytes that happen to look like a file set, in file data or the
 * bitmap, are resealed too; the reader interprets them as it would any
 * other bytes there.
 */
static bool
repair_sets(uint8_t *data, size_t size)
{
	unsigned sector_shift, cluster_shift;
	uint64_t heap;
	size_t at, set_bytes, i;
	uint16_t sum;
	bool changed = false;

	if (!sector_shifts(data, size, &sector_shift, &cluster_shift))
		return (false);
	heap = (uint64_t)load_le32(data + BOOT_HEAP) << sector_shift;
	if (heap > size)
		return (false);
	for (at = (size_t)heap; size - at >= ENTRY_BYTES; at += ENTRY_BYTES) {
		uint8_t *set = data + at;

		if (set[0] != ENTRY_FILE || set[ENTRY_SECONDARY_COUNT] < 2)
			continue;
		set_bytes = ((size_t)set[ENTRY_SECONDARY_COUNT] + 1) * ENTRY_BYTES;
		if (set_bytes > size - at || set[ENTRY_BYTES] != ENTRY_STREAM)
			continue;
		for (i = ENTRY_BYTES; i < set_bytes; i += ENTRY_BYTES) {
			if ((set[i] & 0xc0) != 0xc0)
				break;
		}
		if (i < set_bytes)
			continue;
		sum = 0;
		for (i = 0; i < set_bytes; i++) {
			if (i != ENTRY_SET_CHECKSUM && i != ENTRY_SET_CHECKSUM + 1)
				sum = checksum16(sum, set[i]);
		}
		if (set[ENTRY_SET_CHECKSUM] != (uint8_t)sum ||
		    set[ENTRY_SET_CHECKSUM + 1] != (uint8_t)(sum >> 8)) {
			set[ENTRY_SET_CHECKSUM] = (uint8_t)sum;
			set[ENTRY_SET_CHECKSUM + 1] = (uint8_t)(sum >> 8);
			changed = true;
		}
	}
	return (changed);
}

/* Recompute the checksum in the up-case table's directory entry over the
 * table bytes; report whether it changed. The entry is looked for in the
 * root directory's first cluster and the table is taken as contiguous
 * clusters from its first one, which is how the seeds lay both out. A
 * mutation that moves either elsewhere, or past the input, keeps its
 * stored checksum, and the reader rejects or accepts it on its own terms.
 */
static bool
repair_upcase(uint8_t *data, size_t size)
{
	unsigned sector_shift, cluster_shift;
	uint64_t cluster_bytes, heap, root_cluster, root, first, table, length;
	uint32_t sum;

	if (!sector_shifts(data, size, &sector_shift, &cluster_shift))
		return (false);
	/* Each term is below 2^58: a 32-bit sector count shifted by at most
	 * 12, and a 32-bit cluster number times at most 2^25 bytes.
	 */
	cluster_bytes = UINT64_C(1) << (sector_shift + cluster_shift);
	heap = (uint64_t)load_le32(data + BOOT_HEAP) << sector_shift;
	root_cluster = load_le32(data + BOOT_ROOT);
	if (root_cluster < 2)
		return (false);
	root = heap + (root_cluster - 2) * cluster_bytes;
	if (root > size || cluster_bytes > size - root)
		return (false);
	for (uint64_t at = root; at < root + cluster_bytes; at += ENTRY_BYTES) {
		uint8_t *entry = data + (size_t)at;

		if (entry[0] == 0)
			return (false);	/* the end-of-directory marker */
		if (entry[0] != ENTRY_UPCASE)
			continue;
		first = load_le32(entry + ENTRY_FIRST_CLUSTER);
		length = load_le64(entry + ENTRY_DATA_LENGTH);
		if (first < 2)
			return (false);
		table = heap + (first - 2) * cluster_bytes;
		if (table > size || length > size - table)
			return (false);
		sum = 0;
		for (uint64_t i = 0; i < length; i++)
			sum = checksum32(sum, data[(size_t)(table + i)]);
		if (load_le32(entry + UPCASE_CHECKSUM) == sum)
			return (false);
		store_le32(entry + UPCASE_CHECKSUM, sum);
		return (true);
	}
	return (false);
}

/* Reseal the main boot region's checksum sector over its first eleven
 * sectors, skipping VolumeFlags and PercentInUse as the format does, then
 * copy the whole main region over the backup; report whether any byte
 * changed. An input too short to hold both regions is left alone.
 */
static bool
repair_boot(uint8_t *data, size_t size)
{
	unsigned sector_shift, cluster_shift;
	size_t sector_bytes, region_bytes;
	uint8_t *checksum_sector;
	uint32_t sum = 0;
	bool changed = false;

	if (!sector_shifts(data, size, &sector_shift, &cluster_shift))
		return (false);
	sector_bytes = (size_t)1 << sector_shift;
	region_bytes = BOOT_SECTORS * sector_bytes;
	if (size / 2 < region_bytes)
		return (false);
	for (size_t i = 0; i < (BOOT_SECTORS - 1) * sector_bytes; i++) {
		if (i == BOOT_FLAGS || i == BOOT_FLAGS + 1 || i == BOOT_IN_USE)
			continue;
		sum = checksum32(sum, data[i]);
	}
	checksum_sector = data + (BOOT_SECTORS - 1) * sector_bytes;
	for (size_t j = 0; j < sector_bytes; j += 4) {
		changed |= load_le32(checksum_sector + j) != sum;
		store_le32(checksum_sector + j, sum);
	}
	if (bcmp(data, data + region_bytes, region_bytes) != 0) {
		bcopy(data, data + region_bytes, region_bytes);
		changed = true;
	}
	return (changed);
}

/* Read the current file from its middle back to its start, then onward,
 * until EOF or the open's budget runs out. Every range must start at the
 * queried offset and stay within the file, and every successful read must
 * make progress without passing EOF. A read error ends this file's reads;
 * an operational failure also fails the reader, which ends the listing.
 */
static void
read_content(fsimg_reader_t *reader, const fsimg_entry_t *entry, size_t *budget)
{
	unsigned char bytes[4096];
	fsimg_range_t range;
	uint64_t offset = entry->size > 65536 ? 65536 - 32 : 0;
	bool seek_back = offset != 0;
	size_t count, length;

	if (entry->kind != FSIMG_ENTRY_FILE)
		return;
	while (offset < entry->size && *budget != 0) {
		if (fsimg_reader_next_range(reader, offset, &range, NULL) != FSIMG_OK)
			break;
		if (range.offset != offset || range.length == 0 ||
		    range.length > entry->size - offset)
			abort();
		length = *budget < sizeof(bytes) ? *budget : sizeof(bytes);
		if (fsimg_reader_read_at(reader, offset, bytes, length, &count,
		    NULL) != FSIMG_OK)
			break;
		if (count == 0 || count > length || count > entry->size - offset)
			abort();
		offset += count;
		*budget -= count;
		if (seek_back && *budget != 0) {
			offset = 0;
			seek_back = false;
		}
	}
}

/* One open: the volume information, the listing with each file's content,
 * then close. A second open of the same configuration runs verification,
 * which needs an untouched reader. An opened reader always reports its
 * format and a terminated label, so either failing is a library defect.
 */
static void
open_once(fsimg_ctx_t *ctx, fsimg_io_t *io,
    const fsimg_read_options_t *read_options)
{
	fsimg_reader_t *reader;
	fsimg_volume_info_t info;
	fsimg_verify_report_t report;
	const fsimg_entry_t *entry;
	size_t budget = CONTENT_BUDGET;

	if (fsimg_reader_open(ctx, io, read_options, &reader, NULL) != FSIMG_OK)
		return;
	if (fsimg_reader_get_info(reader, &info, NULL) != FSIMG_OK ||
	    strnlen(info.label, sizeof(info.label)) == sizeof(info.label) ||
	    strcmp(info.format, "exfat") != 0)
		abort();
	while (fsimg_reader_next(reader, &entry, NULL) == FSIMG_OK)
		read_content(reader, entry, &budget);
	fsimg_reader_free(reader);
	if (fsimg_reader_open(ctx, io, read_options, &reader, NULL) != FSIMG_OK)
		return;
	fsimg_verify(reader, FSIMG_VERIFY_PAYLOAD, &report, NULL);
	fsimg_reader_free(reader);
}

static void
exercise(const uint8_t *data, size_t size, uint64_t logical_size)
{
	fuzz_input_t input = { .data = data, .size = size,
	    .logical_size = logical_size };
	fsimg_options_t options;
	fsimg_read_options_t read_options;
	fsimg_io_ops_t ops;
	fsimg_ctx_t *ctx;
	fsimg_io_t *io;
	fsimg_stats_t baseline, stats;

	fsimg_options_init(&options);
	options.memory_bytes = 16 * 1024 * 1024;
	options.max_entries = 1000;
	options.max_depth = 8;
	options.max_path_bytes = 4096;
	options.max_work = 250000;
	if (fsimg_ctx_new(&options, &ctx, NULL) != FSIMG_OK)
		return;
	fsimg_ctx_get_stats(ctx, &baseline, NULL);
	fsimg_io_ops_init(&ops);
	ops.get_size = fuzz_size;
	ops.read_at = fuzz_read;
	if (fsimg_io_from_callbacks(ctx, &ops, &input, &io, NULL) != FSIMG_OK) {
		fsimg_ctx_free(ctx);
		return;
	}
	fsimg_read_options_init(&read_options);
	read_options.format = "exfat";
	open_once(ctx, io, &read_options);
	read_options.flags = FSIMG_READ_ASSUME_IDENTITY;
	open_once(ctx, io, &read_options);
	fsimg_io_free(io);
	fsimg_ctx_get_stats(ctx, &stats, NULL);
	if (stats.memory_bytes != baseline.memory_bytes ||
	    stats.scratch_bytes != 0 || stats.descriptors != 0)
		abort();
	fsimg_ctx_free(ctx);
}

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	uint8_t *copy;
	bool changed;

	exercise(data, size, size);
	copy = malloc(size != 0 ? size : 1);
	if (copy == NULL)
		return (0);
	if (size != 0)
		bcopy(data, copy, size);
	/* Every repair runs, entry sets first: resealing can change up-case
	 * table bytes that merely look like a set, which the up-case repair
	 * then covers. The up-case entry is never inside a set, and in any
	 * geometry the reader accepts the boot regions precede the heap, so no
	 * later repair undoes an earlier one.
	 */
	changed = repair_sets(copy, size);
	changed |= repair_upcase(copy, size);
	changed |= repair_boot(copy, size);
	if (changed) {
		exercise(copy, size, size);
		exercise(copy, size, size > LOGICAL_BYTES ? size : LOGICAL_BYTES);
	}
	free(copy);
	return (0);
}
