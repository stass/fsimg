/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <sys/stat.h>

#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "fsimg.h"
#include "internal.h"
#include "meta.h"
#include "ufs.h"
#include "test.h"
#include "ufs-gen.h"

/* Independent offsets in the generator's little-endian FreeBSD layout.
 * Every semantic edit refreshes its enclosing hash, never the reader's CRC.
 * A fresh image per case keeps earlier damage from masking the named rule.
 *
 * Run: make -j32 check TESTS='test-ufs-verify test-ufs'
 * FSIMG_UFS_FIXTURES names a root containing the fixture directories in
 * test_real_fixtures_and_cluster_mutations(), with image.ufs and dumpfs.txt.
 * FSIMG_UFS_VERIFY_OUTPUT names an existing directory for representative
 * new mutation files and clean controls (existing names are refused), suitable for fsck_ffs -n -f on FreeBSD.
 */
enum {
	FRAGMENT = 512, BLOCK = 4096, FPG = 8192, IPG = 128,
	SB_HASH = 1304, CG_HASH = 132, INODE_HASH = 244,
	MODE_DIR = 0040755, MODE_FILE = 0100644, MODE_LINK = 0120777,
	MODE_CHAR = 0020600, MODE_FIFO = 0010600
};
#define NITEMS(a) (sizeof(a) / sizeof((a)[0]))

static unsigned checks, failures, cases, fixtures;

typedef struct header_case {
	const char *name;
	unsigned field;
	const char *phrase;
} header_case_t;

typedef struct backup_field {
	const char *name;
	unsigned offset;
	unsigned width;
} backup_field_t;

typedef struct fixture_case {
	const char *name;
	unsigned version;
	fsimg_status_t status;
	const char *phrase;
} fixture_case_t;

typedef struct source {
	ufs_gen_image_t *image;
	uint64_t fault_at;
	bool active;
	bool cancel;
} source_t;

typedef struct run_options {
	uint64_t scratch;
	uint64_t work;
	uint64_t fault_at;
	bool cancel;
	bool list_again;
} run_options_t;

typedef struct verdict {
	fsimg_status_t status;
	fsimg_error_t error;
	fsimg_verify_report_t report;
} verdict_t;

static void expect(bool, const char *, ...);
static uint64_t word(const unsigned char *, unsigned);
static void put(unsigned char *, uint64_t, unsigned);
static void rehash(unsigned char *, size_t, size_t);
static unsigned char *super(ufs_gen_image_t *, unsigned);
static unsigned char *group(ufs_gen_image_t *, unsigned, unsigned);
static unsigned char *inode(ufs_gen_image_t *, unsigned, unsigned);
static unsigned char *content(ufs_gen_image_t *, unsigned, unsigned);
static void inode_rehash(ufs_gen_image_t *, unsigned, unsigned);
static void group_rehash(ufs_gen_image_t *, unsigned);
static void super_rehash(ufs_gen_image_t *, unsigned);
static void build_tree(ufs_gen_image_t *, unsigned);
static fsimg_status_t source_read(void *, uint64_t, void *, size_t,
    size_t *, fsimg_error_t *);
static fsimg_status_t source_size(void *, uint64_t *, fsimg_error_t *);
static bool cancelled(void *);
static verdict_t run_image(ufs_gen_image_t *, unsigned, run_options_t);
static void check_verdict(const char *, unsigned, verdict_t,
    fsimg_status_t, const char *);
static void check_image(const char *, ufs_gen_image_t *,
    fsimg_status_t, const char *);
static void export_image(const char *, ufs_gen_image_t *, unsigned);
static void test_clean_images_and_payload_accounting(void);
static void test_group_maps_headers_summaries_and_totals(void);
static void test_inode_storage_and_unused_words(void);
static void test_unused_block_pointers_and_final_holes(void);
static void test_namespace_records_links_and_reachability(void);
static void test_backups_recovery_and_incomplete_reasons(void);
static void test_limits_cancellation_and_io_failures(void);
static void test_snapshots_and_their_list(void);
static void test_attribute_fragments_and_mapped_link_targets(void);
static void test_unreachable_cycle_and_two_directory_parents(void);
static void test_claim_bound_and_large_namespace_budgets(void);
static ufs_gen_image_t load_image(const char *);
static void check_dumpfs_counts(const char *, verdict_t,
    const unsigned char *);
static void test_real_fixtures_and_cluster_mutations(void);

static void
expect(bool ok, const char *format, ...)
{
	va_list ap;

	checks++;
	if (ok)
		return;
	failures++;
	va_start(ap, format);
	vfprintf(stderr, format, ap);
	va_end(ap);
	fputc('\n', stderr);
}

static uint64_t
word(const unsigned char *p, unsigned width)
{
	uint64_t value = 0;

	for (unsigned i = 0; i < width; i++)
		value |= (uint64_t)p[i] << (8 * i);
	return (value);
}

static void
put(unsigned char *p, uint64_t value, unsigned width)
{
	for (unsigned i = 0; i < width; i++)
		p[i] = (unsigned char)(value >> (8 * i));
}

static void
rehash(unsigned char *p, size_t length, size_t field)
{
	uint32_t crc = UINT32_MAX;

	put(p + field, 0, 4);
	for (size_t i = 0; i < length; i++) {
		crc ^= p[i];
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1) ? 0x82f63b78u : 0);
	}
	put(p + field, crc, 4);
}

static unsigned char *
super(ufs_gen_image_t *image, unsigned version)
{
	return (image->bytes + (version == 2 ? 65536 : 8192));
}

static unsigned char *
group(ufs_gen_image_t *image, unsigned version, unsigned number)
{
	return (image->bytes + (number * FPG +
	    (version == 2 ? 160 : 48)) * FRAGMENT);
}

static unsigned char *
inode(ufs_gen_image_t *image, unsigned version, unsigned number)
{
	return (image->bytes + (number / IPG * FPG +
	    (version == 2 ? 168 : 56)) * FRAGMENT +
	    number % IPG * (version == 2 ? 256 : 128));
}

static unsigned char *
content(ufs_gen_image_t *image, unsigned version, unsigned number)
{
	return (image->bytes + word(inode(image, version, number) +
	    (version == 2 ? 112 : 40), version == 2 ? 8 : 4) * FRAGMENT);
}

static void
inode_rehash(ufs_gen_image_t *image, unsigned version, unsigned number)
{
	if (version == 2)
		rehash(inode(image, version, number), 256, INODE_HASH);
}

static void
group_rehash(ufs_gen_image_t *image, unsigned version)
{
	if (version == 2)
		rehash(group(image, version, 0), 1536, CG_HASH);
}

static void
super_rehash(ufs_gen_image_t *image, unsigned version)
{
	if (version == 2)
		rehash(super(image, version), 1536, SB_HASH);
}

/* Stable inode numbers: root 2, files 3/4, directories 5/6, link 7,
 * device 8, FIFO 9. The file names in the root begin at records 24/36.
 */
static void
build_tree(ufs_gen_image_t *image, unsigned version)
{
	const ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = MODE_DIR },
		{ .path = "/a", .mode = MODE_FILE, .data = "abc", .size = 3 },
		{ .path = "/b", .mode = MODE_FILE, .data = "def", .size = 3 },
		{ .path = "/d", .mode = MODE_DIR },
		{ .path = "/e", .mode = MODE_DIR },
		{ .path = "/s", .mode = MODE_LINK, .data = "abc", .size = 3 },
		{ .path = "/c", .mode = MODE_CHAR, .device = 1 },
		{ .path = "/p", .mode = MODE_FIFO }
	};

	ufs_gen_build(image, version, 2, entries, NITEMS(entries), NULL, NULL);
}

static fsimg_status_t
source_read(void *argument, uint64_t offset, void *buffer, size_t length,
    size_t *transferred, fsimg_error_t *error)
{
	source_t *s = argument;

	*transferred = 0;
	if (s->active && s->fault_at != 0 && offset <= s->fault_at &&
	    s->fault_at - offset < length) {
		if (error != NULL) {
			bzero(error, sizeof(*error));
			error->status = FSIMG_EIO;
			error->operation = FSIMG_OP_IO;
			strcpy(error->message, "injected image read failure");
		}
		return (FSIMG_EIO);
	}
	CHECK(offset <= s->image->length && length <= s->image->length - offset);
	bcopy(s->image->bytes + offset, buffer, length);
	*transferred = length;
	return (FSIMG_OK);
}

static fsimg_status_t
source_size(void *argument, uint64_t *size, fsimg_error_t *error)
{
	source_t *s = argument;

	(void)error;
	*size = s->image->length;
	return (FSIMG_OK);
}

static bool
cancelled(void *argument)
{
	source_t *s = argument;

	return (s->active && s->cancel);
}

static verdict_t
run_image(ufs_gen_image_t *image, unsigned flags, run_options_t limits)
{
	source_t source = { .image = image, .fault_at = limits.fault_at,
	    .cancel = limits.cancel };
	char scratch[] = "ufs-verify-scratch-XXXXXX";
	fsimg_reader_t *reader = NULL;
	fsimg_options_t options;
	fsimg_io_ops_t ops;
	fsimg_ctx_t *ctx;
	fsimg_io_t *io;
	verdict_t v = { 0 };
	int directory;

	CHECK(mkdtemp(scratch) != NULL);
	directory = open(scratch, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	CHECK(directory >= 0);
	fsimg_options_init(&options);
	options.scratch_directory_fd = directory;
	options.scratch_bytes = limits.scratch;
	options.memory_bytes = 16 * 1024 * 1024;
	options.max_work = limits.work;
	options.cancelled = cancelled;
	options.cancel_argument = &source;
	CHECK(fsimg_ctx_new(&options, &ctx, NULL) == FSIMG_OK);
	/* A fixed one-page validation cache forces real scratch I/O even
	 * for these small trees; the limit must fail on scratch, not RAM. */
	if (limits.scratch != 0)
		CHECK(fsimg_test_meta_cache(ctx, 1, NULL) == FSIMG_OK);
	fsimg_io_ops_init(&ops);
	ops.read_at = source_read;
	ops.get_size = source_size;
	CHECK(fsimg_io_from_callbacks(ctx, &ops, &source, &io, NULL) == FSIMG_OK);
	v.status = fsimg_reader_open(ctx, io, NULL, &reader, &v.error);
	CHECK(v.status == FSIMG_OK);
	source.active = true;
	v.status = fsimg_verify(reader, flags, &v.report, &v.error);
	if (limits.list_again && v.status == FSIMG_OK) {
		const fsimg_entry_t *entry;
		ufs_inode_t loaded;
		fsimg_status_t status;
		unsigned count = 0;

		/* Verify consumes traversal. Inspect its inode window on the
		 * same reader before reopening for a full public listing. */
		CHECK(ufs_inode_load(reader, 3, &loaded, NULL) == FSIMG_OK);
		expect(loaded.number == 3 && loaded.kind == FSIMG_ENTRY_FILE &&
		    loaded.size == 3, "same reader after verify: file inode window");
		CHECK(ufs_inode_load(reader, 5, &loaded, NULL) == FSIMG_OK);
		expect(loaded.number == 5 && loaded.kind == FSIMG_ENTRY_DIRECTORY,
		    "same reader after verify: directory inode window");
		fsimg_reader_free(reader);
		reader = NULL;
		CHECK(fsimg_reader_open(ctx, io, NULL, &reader, NULL) == FSIMG_OK);
		while ((status = fsimg_reader_next(reader, &entry, NULL)) == FSIMG_OK) {
			count++;
			expect(entry->kind != 0, "listing after verify: valid kind");
		}
		expect(status == FSIMG_DONE && count == 7,
		    "listing after verify: status %d, %u entries", status, count);
	}
	fsimg_reader_free(reader);
	fsimg_io_free(io);
	fsimg_ctx_free(ctx);
	CHECK(close(directory) == 0);
	CHECK(rmdir(scratch) == 0);
	return (v);
}

static void
check_verdict(const char *name, unsigned flags, verdict_t v,
    fsimg_status_t wanted, const char *phrase)
{
	cases++;
	expect(v.status == wanted, "%s scope %u: status %d wanted %d: %s",
	    name, flags, v.status, wanted, v.error.message);
	expect(v.report.complete == (wanted == FSIMG_OK),
	    "%s scope %u: complete %d", name, flags, v.report.complete);
	if (wanted == FSIMG_ECORRUPT || wanted == FSIMG_EUNSUPPORTED)
		expect(v.error.operation == FSIMG_OP_VERIFY,
		    "%s scope %u: operation %d: %s", name, flags,
		    v.error.operation, v.error.message);
	if (wanted == FSIMG_ELIMIT || wanted == FSIMG_ECANCELLED ||
	    wanted == FSIMG_EIO)
		expect(v.error.operation == (wanted == FSIMG_EIO ?
		    FSIMG_OP_IO : FSIMG_OP_CONTEXT),
		    "%s scope %u: infrastructure operation %d", name, flags,
		    v.error.operation);
	if (phrase != NULL)
		expect(strstr(v.error.message, phrase) != NULL,
		    "%s scope %u: '%s' lacks '%s'", name, flags,
		    v.error.message, phrase);
}

static void
check_image(const char *name, ufs_gen_image_t *image,
    fsimg_status_t wanted, const char *phrase)
{
	const unsigned scopes[] = { 0, FSIMG_VERIFY_PAYLOAD };
	char label[256];
	unsigned version;

	CHECK(image->length >= 65536 + 1376);
	version = word(image->bytes + 65536 + 1372, 4) == 0x19540119 ? 2 : 1;

	CHECK(snprintf(label, sizeof(label), "UFS%u %s", version, name) > 0);
	for (size_t i = 0; i < NITEMS(scopes); i++)
		check_verdict(label, scopes[i], run_image(image, scopes[i],
		    (run_options_t){ 0 }), wanted, phrase);
}

static void
export_image(const char *name, ufs_gen_image_t *image, unsigned version)
{
	const char *output = getenv("FSIMG_UFS_VERIFY_OUTPUT");
	char path[4096];
	FILE *file;
	int fd, n;

	if (output == NULL)
		return;
	n = snprintf(path, sizeof(path), "%s/ufs%u-%s.ufs", output, version, name);
	CHECK(n > 0 && (size_t)n < sizeof(path));
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	CHECK(fd >= 0);
	file = fdopen(fd, "wb");
	CHECK(file != NULL);
	CHECK(fwrite(image->bytes, 1, image->length, file) == image->length);
	CHECK(fclose(file) == 0);
}

static void
test_clean_images_and_payload_accounting(void)
{
	for (unsigned version = 1; version <= 2; version++) {
		ufs_gen_image_t image;
		verdict_t v;
		unsigned char *sb;
		uint64_t free;

		build_tree(&image, version);
		check_image("clean generated tree", &image, FSIMG_OK, NULL);
		v = run_image(&image, FSIMG_VERIFY_PAYLOAD,
		    (run_options_t){ .list_again = true });
		check_verdict("payload and listing", FSIMG_VERIFY_PAYLOAD, v,
		    FSIMG_OK, NULL);
		expect(v.report.payload_bytes_read == 6, "clean: payload bytes %" PRIu64,
		    v.report.payload_bytes_read);
		sb = super(&image, version);
		free = word(sb + 1016, 8) * 8 + word(sb + 1032, 8);
		expect(v.report.free_clusters == free &&
		    v.report.allocated_clusters == 2 * FPG - free,
		    "clean: fragment accounting");
		export_image("clean", &image, version);
		ufs_gen_free(&image);
	}
	for (unsigned version = 1; version <= 2; version++) {
		const ufs_gen_entry_t entries[] = {
			{ .path = "/", .mode = MODE_DIR },
			{ .path = "/d", .mode = MODE_DIR },
			{ .path = "/e", .mode = MODE_DIR },
			{ .path = "/d/a", .mode = MODE_FILE, .size = 8193,
			  .zero_blocks_are_holes = true },
			{ .path = "/e/b", .mode = MODE_FILE, .link_to = "/d/a" }
		};
		ufs_gen_image_t image;
		verdict_t v;

		ufs_gen_build(&image, version, 2, entries, NITEMS(entries), NULL, NULL);
		check_image("hard links across parents with holes", &image, FSIMG_OK, NULL);
		v = run_image(&image, FSIMG_VERIFY_PAYLOAD, (run_options_t){ 0 });
		check_verdict("hard links across parents with holes", FSIMG_VERIFY_PAYLOAD,
		    v, FSIMG_OK, NULL);
		expect(v.report.payload_bytes_read == 1,
		    "hard links and holes: payload bytes %" PRIu64,
		    v.report.payload_bytes_read);
		ufs_gen_free(&image);
	}
}

static void
test_group_maps_headers_summaries_and_totals(void)
{
	const header_case_t header[] = {
		{ "directory count", 24, "cylinder group header in cylinder group 0" },
		{ "free block count", 28, "cylinder group header in cylinder group 0" },
		{ "free inode count", 32, "cylinder group header in cylinder group 0" },
		{ "free fragment count", 36, "cylinder group header in cylinder group 0" },
		{ "fragment summary", 56, "cylinder group header in cylinder group 0" },
		{ "reserved header", 164, "cylinder group header in cylinder group 0" }
	};

	for (unsigned version = 1; version <= 2; version++) {
		for (size_t i = 0; i < NITEMS(header); i++) {
			for (int delta = -1; delta <= 1; delta += 2) {
				ufs_gen_image_t image;
				unsigned char *cg;
				char name[96];

				build_tree(&image, version);
				cg = group(&image, version, 0);
				put(cg + header[i].field,
				    word(cg + header[i].field, 4) + delta, 4);
				group_rehash(&image, version);
				snprintf(name, sizeof(name), "%s delta %+d", header[i].name, delta);
				check_image(name, &image, FSIMG_ECORRUPT,
				    header[i].phrase);
				if (i == 1 && delta == 1)
					export_image("header-count", &image, version);
				ufs_gen_free(&image);
			}
		}
		for (unsigned which = 0; which < 2; which++) {
			ufs_gen_image_t image;
			unsigned char *cg;
			unsigned offset;

			build_tree(&image, version);
			cg = group(&image, version, 0);
			offset = (unsigned)word(cg + (which == 0 ? 96 : 92), 4);
			cg[offset] ^= 1;
			group_rehash(&image, version);
			check_image(which == 0 ? "free map bit" : "inode map bit",
			    &image, FSIMG_ECORRUPT, which == 0 ?
			    "fragment map in cylinder group 0" : "inode map in cylinder group 0");
			if (which == 0)
				export_image("map-bit", &image, version);
			ufs_gen_free(&image);
		}
		for (unsigned slot = 0; slot < 8; slot++) {
			ufs_gen_image_t image;
			unsigned char *sb;

			build_tree(&image, version);
			sb = super(&image, version);
			put(sb + 1008 + slot * 8, word(sb + 1008 + slot * 8, 8) + 1, 8);
			super_rehash(&image, version);
			check_image("superblock totals including cluster and spares", &image,
			    FSIMG_ECORRUPT, "superblock summary totals");
			if (slot == 1)
				export_image("totals", &image, version);
			ufs_gen_free(&image);
		}
		{
			ufs_gen_image_t image;
			unsigned char *summary;

			build_tree(&image, version);
			summary = image.bytes + word(super(&image, version) + 1096, 8) * 512;
			put(summary, word(summary, 4) + 1, 4);
			check_image("summary area entry", &image, FSIMG_ECORRUPT,
			    "summary area entry in cylinder group 0");
			export_image("summary", &image, version);
			ufs_gen_free(&image);
		}
		for (unsigned rotor = 40; rotor <= 48; rotor += 4) {
			ufs_gen_image_t image;

			build_tree(&image, version);
			put(group(&image, version, 0) + rotor, UINT32_MAX, 4);
			group_rehash(&image, version);
			check_image("out of range rotor", &image, FSIMG_ECORRUPT,
			    "cylinder group header in cylinder group 0");
			ufs_gen_free(&image);
		}
	}
	for (unsigned field = 16; field <= 120; field += 104) {
		ufs_gen_image_t image;

		build_tree(&image, 1);
		put(group(&image, 1, field == 16 ? 1 : 0) + field, 2,
		    field == 16 ? 2 : 4);
		check_image(field == 16 ? "UFS1 last group cylinders" : "UFS1 initialized inodes",
		    &image, FSIMG_ECORRUPT, field == 16 ? "cylinder group 1" : "cylinder group 0");
		ufs_gen_free(&image);
	}
}

static void
test_inode_storage_and_unused_words(void)
{
	for (unsigned version = 1; version <= 2; version++) {
		unsigned direct = version == 2 ? 112 : 40;
		unsigned width = version == 2 ? 8 : 4;
		unsigned blocks = version == 2 ? 24 : 104;
		unsigned size = version == 2 ? 16 : 8;

		for (int delta = -1; delta <= 1; delta += 2) {
			ufs_gen_image_t image;
			unsigned char *ino;

			build_tree(&image, version);
			ino = inode(&image, version, 3);
			put(ino + blocks, word(ino + blocks, width) + delta, width);
			inode_rehash(&image, version, 3);
			check_image("di_blocks", &image, FSIMG_ECORRUPT,
			    "inode block count in inode 3");
			if (delta == 1)
				export_image("di-blocks", &image, version);
			ufs_gen_free(&image);
		}
		for (unsigned target = 0; target < 3; target++) {
			ufs_gen_image_t image;
			uint64_t address;
			char phrase[96];

			build_tree(&image, version);
			address = target == 0 ? word(inode(&image, version, 4) + direct, width) :
			    target == 1 ? 8 : word(super(&image, version) + 1096, 8);
			put(inode(&image, version, 3) + direct, address, width);
			inode_rehash(&image, version, 3);
			snprintf(phrase, sizeof(phrase),
			    "UFS fragment %" PRIu64 " is claimed by more than one owner", address);
			check_image("overlapping fragment claims", &image, FSIMG_ECORRUPT,
			    phrase);
			if (target == 0)
				export_image("shared-fragment", &image, version);
			ufs_gen_free(&image);
		}
		for (unsigned number = 7; number <= 10; number++) {
			unsigned first = number == 7 || number == 8 ? 1 : 0;

			for (unsigned slot = first; slot < 15; slot++) {
				ufs_gen_image_t image;
				char name[96], phrase[96];

				build_tree(&image, version);
				put(inode(&image, version, number) + direct + slot * width,
				    1, width);
				inode_rehash(&image, version, number);
				snprintf(name, sizeof(name), "unused word %u in inode %u",
				    slot, number);
				snprintf(phrase, sizeof(phrase),
				    "pointer word past the inode's content in inode %u", number);
				check_image(name, &image, FSIMG_ECORRUPT, phrase);
				ufs_gen_free(&image);
			}
		}
		{
			ufs_gen_image_t image;

			build_tree(&image, version);
			put(inode(&image, version, 10) + size, 1, 8);
			inode_rehash(&image, version, 10);
			check_image("unallocated inode with size", &image, FSIMG_ECORRUPT,
			    "unallocated inode with a size in inode 10");
			ufs_gen_free(&image);
		}
		{
			ufs_gen_image_t image;

			build_tree(&image, version);
			put(inode(&image, version, 3) + direct, 2 * FPG, width);
			inode_rehash(&image, version, 3);
			check_image("map walk finding has inode and verify operation", &image,
			    FSIMG_ECORRUPT, "in inode 3");
			ufs_gen_free(&image);
		}
	}
}

static void
test_unused_block_pointers_and_final_holes(void)
{
	for (unsigned version = 1; version <= 2; version++) {
		const ufs_gen_entry_t entries[] = {
			{ .path = "/", .mode = MODE_DIR },
			{ .path = "/a", .mode = MODE_FILE, .size = 13 * BLOCK }
		};
		unsigned direct = version == 2 ? 112 : 40;
		unsigned width = version == 2 ? 8 : 4;
		ufs_gen_image_t image;
		unsigned char *ino, *indirect;

		build_tree(&image, version);
		ino = inode(&image, version, 3);
		put(ino + direct + width, word(ino + direct, width), width);
		inode_rehash(&image, version, 3);
		check_image("regular file pointer after EOF", &image, FSIMG_ECORRUPT,
		    "pointer past the inode's size in inode 3");
		ufs_gen_free(&image);

		build_tree(&image, version);
		put(inode(&image, version, 3) + direct, 0, width);
		inode_rehash(&image, version, 3);
		check_image("regular file final block is a hole", &image, FSIMG_ECORRUPT,
		    "file ending in a hole in inode 3");
		ufs_gen_free(&image);

		ufs_gen_build(&image, version, 2, entries, NITEMS(entries), NULL, NULL);
		check_image("one used single-indirect slot", &image, FSIMG_OK, NULL);
		ino = inode(&image, version, 3);
		indirect = image.bytes + word(ino + direct + 12 * width, width) * 512;
		put(indirect + width, word(indirect, width), width);
		check_image("indirect pointer after EOF", &image, FSIMG_ECORRUPT,
		    "pointer past the inode's size in inode 3");
		ufs_gen_free(&image);
	}
}

static void
test_namespace_records_links_and_reachability(void)
{
	for (unsigned version = 1; version <= 2; version++) {
		const unsigned numbers[] = { 2, 3, 5 };

		for (size_t i = 0; i < NITEMS(numbers); i++) {
			for (int delta = -1; delta <= 1; delta += 2) {
				ufs_gen_image_t image;
				unsigned char *ino;
				char phrase[64];

				build_tree(&image, version);
				ino = inode(&image, version, numbers[i]);
				if (numbers[i] == 3) {
					unsigned char *dir = content(&image, version, 5);

					/* Give the file two names so minus one still
					 * has a positive on-disk link count. */
					put(dir + 16, 12, 2);
					put(dir + 24, 3, 4);
					put(dir + 28, 488, 2);
					dir[30] = 8;
					dir[31] = 1;
					dir[32] = 'h';
					put(ino + 2, 2, 2);
				}
				put(ino + 2, word(ino + 2, 2) + delta, 2);
				inode_rehash(&image, version, numbers[i]);
				snprintf(phrase, sizeof(phrase), "link count in inode %u", numbers[i]);
				check_image("link count +/-1", &image, FSIMG_ECORRUPT, phrase);
				if (numbers[i] == 3 && delta == 1)
					export_image("link-count", &image, version);
				ufs_gen_free(&image);
			}
		}
		for (unsigned record = 0; record <= 24; record += 12) {
			ufs_gen_image_t image;

			build_tree(&image, version);
			content(&image, version, 2)[record + 6] = 0;
			check_image("type zero name/dot/dotdot", &image, FSIMG_ECORRUPT,
			    "directory record of type 0 in directory inode 2");
			if (record == 24)
				export_image("type-zero", &image, version);
			ufs_gen_free(&image);
		}
		{
			ufs_gen_image_t image;

			build_tree(&image, version);
			content(&image, version, 2)[24 + 9] = 'x';
			check_image("name without NUL terminator", &image, FSIMG_ECORRUPT,
			    "directory record name without its terminator in directory inode 2");
			export_image("terminator", &image, version);
			ufs_gen_free(&image);
		}
		{
			ufs_gen_image_t image;

			build_tree(&image, version);
			put(content(&image, version, 2) + 24, 0, 4);
			check_image("cleared record leaves allocated inode unreachable", &image,
			    FSIMG_ECORRUPT, "unreachable inode 3");
			export_image("unreachable", &image, version);
			ufs_gen_free(&image);
		}
		{
			ufs_gen_image_t image;

			build_tree(&image, version);
			put(content(&image, version, 2) + 60, 5, 4);
			check_image("directory named twice in one parent", &image,
			    FSIMG_ECORRUPT, "duplicate UFS directory name or directory record");
			export_image("second-directory-name", &image, version);
			ufs_gen_free(&image);
		}
		for (unsigned number = 0; number < 3; number++) {
			const unsigned targets[] = { 10, 100, 1 };
			const char *phrases[] = { "unallocated inode", "uninitialized inode",
			    "directory entry type" };
			ufs_gen_image_t image;

			build_tree(&image, version);
			put(content(&image, version, 2) + 24, targets[number], 4);
			check_image("record naming unallocated/uninitialized/reserved inode",
			    &image, FSIMG_ECORRUPT, number == 1 && version == 1 ? "unallocated inode" : phrases[number]);
			ufs_gen_free(&image);
		}
		{
			ufs_gen_image_t image;

			build_tree(&image, version);
			content(&image, version, 3)[0] ^= 1;
			check_image("regular data has no content checksum", &image, FSIMG_OK, NULL);
			ufs_gen_free(&image);
		}
		{
			ufs_gen_image_t image;
			unsigned char *record;

			build_tree(&image, version);
			record = content(&image, version, 2) + 24;
			put(record, 1, 4);
			record[6] = 14;
			check_image("whiteout stops verification", &image, FSIMG_EUNSUPPORTED,
			    "whiteout");
			ufs_gen_free(&image);
		}
	}
}

static void
test_backups_recovery_and_incomplete_reasons(void)
{
	/* All layout fields compared in a backup, encoded independently of
	 * the production table. The diagnostic must identify the backup. */
	const backup_field_t fields[] = {
		{ "magic", 1372, 4 },
		{ "sblkno", 8, 4 },
		{ "cblkno", 12, 4 },
		{ "iblkno", 16, 4 },
		{ "dblkno", 20, 4 },
		{ "old_cgoffset", 24, 4 },
		{ "old_cgmask", 28, 4 },
		{ "ncg", 44, 4 },
		{ "size", 1080, 8 },
		{ "ipg", 184, 4 },
		{ "fpg", 188, 4 },
		{ "old_cpg", 180, 4 },
		{ "bsize", 48, 4 },
		{ "fsize", 52, 4 },
		{ "frag", 56, 4 },
		{ "bmask", 72, 4 },
		{ "fmask", 76, 4 },
		{ "qbmask", 1336, 8 },
		{ "qfmask", 1344, 8 },
		{ "bshift", 80, 4 },
		{ "fshift", 84, 4 },
		{ "fragshift", 96, 4 },
		{ "fsbtodb", 100, 4 },
		{ "sbsize", 104, 4 },
		{ "cgsize", 160, 4 },
		{ "cssize", 156, 4 },
		{ "contigsumsize", 1316, 4 },
		{ "nindir", 116, 4 },
		{ "inopb", 120, 4 },
		{ "csaddr", 1096, 8 },
		{ "sblockloc", 1000, 8 }
	};

	for (unsigned version = 1; version <= 2; version++) {
		for (size_t i = 0; i < NITEMS(fields); i++) {
			ufs_gen_image_t image;
			unsigned char *copy;
			char name[96];

			build_tree(&image, version);
			copy = image.bytes + (FPG + (version == 2 ? 144 : 32)) * 512;
			put(copy + fields[i].offset,
			    word(copy + fields[i].offset, fields[i].width) ^ 1,
			    fields[i].width);
			if (version == 2)
				rehash(copy, 1536, SB_HASH);
			snprintf(name, sizeof(name), "backup %s at byte %u", fields[i].name, fields[i].offset);
			check_image(name, &image, FSIMG_ECORRUPT,
			    "backup superblock of cylinder group 1");
			ufs_gen_free(&image);
		}
		{
			ufs_gen_image_t image;
			unsigned char *copy;

			build_tree(&image, version);
			copy = image.bytes + (FPG + (version == 2 ? 144 : 32)) * 512;
			put(copy + 1016, word(copy + 1016, 8) - 1, 8);
			put(copy + 1072, 999, 8);
			if (version == 2)
				rehash(copy, 1536, SB_HASH);
			check_image("backup totals and times may differ", &image, FSIMG_OK, NULL);
			ufs_gen_free(&image);
		}
		for (unsigned reason = 0; reason < (version == 2 ? 2u : 1u); reason++) {
			ufs_gen_image_t image;
			unsigned char *sb;

			build_tree(&image, version);
			sb = super(&image, version);
			if (reason == 0)
				sb[209] = 0;
			else
				put(sb + 1308, 7 | 0x80, 4);
			super_rehash(&image, version);
			check_image("incomplete clean/hash scope", &image, FSIMG_EUNSUPPORTED,
			    reason == 0 ? "volume not clean" : "check hash");
			put(inode(&image, version, 3) + 2, 2, 2);
			inode_rehash(&image, version, 3);
			check_image("corruption precedes incomplete scope", &image, FSIMG_ECORRUPT,
			    "link count in inode 3");
			ufs_gen_free(&image);
		}
	}
	for (unsigned field = 4; field <= 16; field += 4) {
		for (unsigned bad = 0; bad < (field == 16 ? 2u : 1u); bad++) {
			ufs_gen_image_t image;
			unsigned char *record;

			build_tree(&image, 2);
			record = image.bytes + 65536 - 20;
			put(record, 0x19540119, 4);
			put(record + 4, 0, 4);
			put(record + 8, 144, 4);
			put(record + 12, FPG, 4);
			put(record + 16, 2, 4);
			check_image("present recovery record", &image, FSIMG_OK, NULL);
			put(record + 16, 1, 4);
			check_image("recovery record predating group growth", &image, FSIMG_OK, NULL);
			put(record + 16, 2, 4);
			put(record + field, field == 16 ? (bad == 0 ? 0 : 3) : 1, 4);
			check_image("recovery record geometry", &image, FSIMG_ECORRUPT,
			    "recovery record");
			ufs_gen_free(&image);
		}
	}
	{
		ufs_gen_image_t image;
		unsigned char *copy;

		build_tree(&image, 2);
		copy = image.bytes + (FPG + 144) * 512;
		copy[680] ^= 1;
		check_image("backup checks its own enabled hash", &image, FSIMG_ECORRUPT,
		    "superblock check hash in backup superblock of cylinder group 1");
		ufs_gen_free(&image);
	}
	for (unsigned enabled = 0; enabled < 2; enabled++) {
		ufs_gen_image_t image;
		unsigned char *copy;

		build_tree(&image, 2);
		copy = image.bytes + (FPG + 144) * 512;
		if (enabled == 0)
			put(copy + 1312, 0, 4);
		else {
			put(super(&image, 2) + 1312, 0, 4);
			super_rehash(&image, 2);
		}
		copy[680] ^= 1;
		check_image("backup own hash flags differ from primary", &image,
		    enabled == 0 ? FSIMG_OK : FSIMG_ECORRUPT, enabled == 0 ? NULL :
		    "superblock check hash in backup superblock of cylinder group 1");
		ufs_gen_free(&image);
	}

}

static void
test_limits_cancellation_and_io_failures(void)
{
	ufs_gen_image_t image;
	verdict_t v;

	build_tree(&image, 2);
	v = run_image(&image, 0, (run_options_t){ .scratch = 1 });
	check_verdict("metadata scratch budget", 0, v, FSIMG_ELIMIT,
	    "configured resource limit exceeded");
	expect(v.error.resource == FSIMG_RESOURCE_SCRATCH,
	    "scratch limit identifies scratch resource, got %d", v.error.resource);
	v = run_image(&image, 0, (run_options_t){ .work = 10 });
	check_verdict("verification work budget", 0, v, FSIMG_ELIMIT,
	    "configured resource limit exceeded");
	expect(v.error.resource == FSIMG_RESOURCE_WORK,
	    "work limit identifies work resource, got %d", v.error.resource);
	v = run_image(&image, 0, (run_options_t){ .cancel = true });
	check_verdict("verification cancellation", 0, v, FSIMG_ECANCELLED, NULL);
	/* The root's inode block is cached by open. The next initialized
	 * block is first read in the scan, before the namespace walk. */
	v = run_image(&image, 0, (run_options_t){ .fault_at = 176 * 512 });
	check_verdict("pass 1 inode read fault", 0, v, FSIMG_EIO, "injected");
	v = run_image(&image, 0, (run_options_t){ .fault_at = 232 * 512 });
	check_verdict("pass 2 summary read fault", 0, v, FSIMG_EIO, "injected");
	ufs_gen_free(&image);
}

static void
test_snapshots_and_their_list(void)
{
	{
		ufs_gen_image_t image;

		build_tree(&image, 2);
		put(inode(&image, 2, 5) + 88, 0x200000, 4);
		inode_rehash(&image, 2, 5);
		check_image("unlisted directory with snapshot flag", &image,
		    FSIMG_ECORRUPT, "snapshot that is not a regular file in inode 5");
		ufs_gen_free(&image);
	}
	for (unsigned version = 1; version <= 2; version++) {
		unsigned flags = version == 2 ? 88 : 100;

		for (unsigned mutation = 0; mutation < 7; mutation++) {
			ufs_gen_image_t image;
			unsigned char *sb, *ino;
			const char *phrase;

			build_tree(&image, version);
			sb = super(&image, version);
			ino = inode(&image, version, 3);
			put(sb + 1116, 3, 4);
			put(ino + flags, 0x200000, 4);
			/* Snapshot words deliberately cannot resolve as ordinary
			 * file addresses. Neither scope may read them. */
			put(ino + (version == 2 ? 112 : 40), UINT32_MAX,
			    version == 2 ? 8 : 4);
			phrase = "snapshot in inode 3";
			switch (mutation) {
			case 0:
				break;
			case 1:
				put(sb + 1116, 10, 4);
				phrase = "listed snapshot that is unallocated in inode 10";
				break;
			case 2:
				put(sb + 1116, 5, 4);
				phrase = "listed snapshot that is not a flagged regular file in inode 5";
				break;
			case 3:
				put(ino + flags, 0, 4);
				put(ino + (version == 2 ? 112 : 40),
				    word(inode(&image, version, 4) + (version == 2 ? 112 : 40),
				    version == 2 ? 8 : 4), version == 2 ? 8 : 4);
				phrase = "listed snapshot that is not a flagged regular file in inode 3";
				break;
			case 4:
				put(sb + 1116, 100, 4);
				phrase = version == 2 ? "snapshot list entry naming no snapshot" :
				    "listed snapshot that is unallocated in inode 100";
				break;
			case 5:
				put(sb + 1120, 3, 4);
				phrase = "snapshot list entry naming no snapshot";
				break;
			case 6:
				put(ino + 2, 2, 2);
				phrase = "link count in inode 3";
				break;
			}
			inode_rehash(&image, version, 3);
			super_rehash(&image, version);
			check_image("snapshot scope and list membership", &image,
			    mutation == 0 ? FSIMG_EUNSUPPORTED : FSIMG_ECORRUPT, phrase);
			if (mutation == 0) {
				/* Pass 2 cannot compare the snapshot's unknown claims,
				 * but exclusive claims still reject ordinary overlaps. */
				put(inode(&image, version, 4) + (version == 2 ? 112 : 40),
				    8, version == 2 ? 8 : 4);
				inode_rehash(&image, version, 4);
				check_image("snapshot does not excuse ordinary overlap", &image,
				    FSIMG_ECORRUPT, "UFS fragment 8 is claimed by more than one owner");
			}
			ufs_gen_free(&image);
		}
	}
}

static void
test_attribute_fragments_and_mapped_link_targets(void)
{
	/* Turn a generated second file's allocated fragment into attributes
	 * of the first. No map or total needs changing: the same fragment
	 * remains claimed, exactly once, by a different inode field. */
	for (int delta = -1; delta <= 1; delta++) {
		ufs_gen_image_t image;
		unsigned char *first, *second, *area;
		uint64_t address;

		build_tree(&image, 2);
		first = inode(&image, 2, 3);
		second = inode(&image, 2, 4);
		address = word(second + 112, 8);
		area = image.bytes + address * 512;
		bzero(area, 512);
		put(area, 16, 4);
		area[4] = 1;
		area[6] = 1;
		area[7] = 'a';
		put(second + 16, 0, 8);
		put(second + 24, 0, 8);
		put(second + 112, 0, 8);
		put(first + 92, 16, 4);
		put(first + 96, address, 8);
		put(first + 24, 2 + delta, 8);
		inode_rehash(&image, 2, 3);
		inode_rehash(&image, 2, 4);
		check_image("di_blocks includes attribute fragments", &image,
		    delta == 0 ? FSIMG_OK : FSIMG_ECORRUPT,
		    delta == 0 ? NULL : "inode block count in inode 3");
		if (delta == 0) {
			put(area, 24, 4);
			check_image("attribute walker finding has inode place", &image,
			    FSIMG_ECORRUPT, "attribute record length in inode 3");
		}
		ufs_gen_free(&image);
	}
	for (unsigned version = 1; version <= 2; version++) {
		char target[128];
		ufs_gen_entry_t entries[] = {
			{ .path = "/", .mode = MODE_DIR },
			{ .path = "/s", .mode = MODE_LINK,
			  .data = target, .size = sizeof(target) }
		};
		ufs_gen_image_t image;

		memset(target, 'a', sizeof(target));
		ufs_gen_build(&image, version, 1, entries, NITEMS(entries), NULL, NULL);
		check_image("mapped link target", &image, FSIMG_OK, NULL);
		content(&image, version, 3)[64] = 0;
		check_image("mapped link target with embedded NUL", &image,
		    FSIMG_ECORRUPT, "symbolic link target holds a NUL byte");
		ufs_gen_free(&image);

		build_tree(&image, version);
		put(inode(&image, version, 7) + (version == 2 ? 16 : 8), 0, 8);
		/* Empty the inline words so the target-length rule is reached. */
		bzero(inode(&image, version, 7) + (version == 2 ? 112 : 40),
		    version == 2 ? 120 : 60);
		inode_rehash(&image, version, 7);
		check_image("empty link stops verification", &image,
		    FSIMG_EUNSUPPORTED, "symbolic link target length");
		ufs_gen_free(&image);
	}
}

static void
test_unreachable_cycle_and_two_directory_parents(void)
{
	const ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = MODE_DIR },
		{ .path = "/d", .mode = MODE_DIR },
		{ .path = "/d/e", .mode = MODE_DIR },
		{ .path = "/p", .mode = MODE_DIR },
		{ .path = "/p/q", .mode = MODE_DIR }
	};

	for (unsigned version = 1; version <= 2; version++) {
		ufs_gen_image_t image;

		ufs_gen_build(&image, version, 2, entries, NITEMS(entries), NULL, NULL);
		/* Both names of d are removed from the reachable tree, while
		 * d and e retain a cycle through ordinary names and dotdot. */
		put(content(&image, version, 2) + 24, 0, 4);
		put(inode(&image, version, 2) + 2, 3, 2);
		inode_rehash(&image, version, 2);
		put(content(&image, version, 3) + 12, 4, 4);
		check_image("unreachable directory cycle", &image,
		    FSIMG_ECORRUPT, "unreachable inode 3");
		ufs_gen_free(&image);

		ufs_gen_build(&image, version, 2, entries, NITEMS(entries), NULL, NULL);
		put(content(&image, version, 5) + 24, 4, 4);
		check_image("directory named from two parents", &image,
		    FSIMG_ECORRUPT, "dot entry breaks the parent rule");
		ufs_gen_free(&image);
	}
}

static void
test_claim_bound_and_large_namespace_budgets(void)
{
	ufs_gen_image_t image;
	unsigned char *ino, *branch;
	verdict_t v;
	uint64_t address;

	build_tree(&image, 2);
	ino = inode(&image, 2, 3);
	/* One double-indirect tree repeats its own block as both branches
	 * and leaves. The claimed-fragment bound must stop the traversal
	 * before walking the enormous logical file to its end. */
	address = 1024;
	branch = image.bytes + address * 512;
	for (unsigned i = 0; i < BLOCK / 8; i++)
		put(branch + i * 8, address, 8);
	bzero(ino + 112, 120);
	put(ino + 112 + 13 * 8, address, 8);
	put(ino + 16, (12 + 512 + 512 * 512) * (uint64_t)BLOCK, 8);
	inode_rehash(&image, 2, 3);
	check_image("repeated pointers exceed volume claims", &image,
	    FSIMG_ECORRUPT, "fragments claimed exceed the volume's in inode 3");
	ufs_gen_free(&image);

	{
		ufs_gen_entry_t entries[81] = { { .path = "/", .mode = MODE_DIR } };
		char paths[81][256];

		for (unsigned i = 1; i < NITEMS(entries); i++) {
			CHECK(snprintf(paths[i], sizeof(paths[i]), "/name%u", i) > 0);
			entries[i] = (ufs_gen_entry_t){ .path = paths[i], .mode = MODE_FILE };
		}
		ufs_gen_build(&image, 2, 2, entries, NITEMS(entries), NULL, NULL);
		check_image("many names without limits", &image, FSIMG_OK, NULL);
		v = run_image(&image, 0, (run_options_t){ .work = 500 });
		check_verdict("many names work budget", 0, v, FSIMG_ELIMIT,
		    "configured resource limit exceeded");
		expect(v.error.resource == FSIMG_RESOURCE_WORK,
		    "work limit identifies work resource, got %d", v.error.resource);
		v = run_image(&image, 0, (run_options_t){ .scratch = 512 });
		check_verdict("many names scratch budget", 0, v, FSIMG_ELIMIT,
		    "configured resource limit exceeded");
		expect(v.error.resource == FSIMG_RESOURCE_SCRATCH,
		    "scratch limit identifies scratch resource, got %d", v.error.resource);
		ufs_gen_free(&image);
		for (unsigned i = 1; i < NITEMS(entries); i++) {
			CHECK(snprintf(paths[i], sizeof(paths[i]), "%s/d",
			    i == 1 ? "" : paths[i - 1]) > 0);
			entries[i].mode = MODE_DIR;
		}
		ufs_gen_build(&image, 2, 2, entries, NITEMS(entries), NULL, NULL);
		check_image("deep empty tree without limits", &image, FSIMG_OK, NULL);
		v = run_image(&image, 0, (run_options_t){ .work = 500 });
		check_verdict("deep empty tree work budget", 0, v, FSIMG_ELIMIT,
		    "configured resource limit exceeded");
		expect(v.error.resource == FSIMG_RESOURCE_WORK,
		    "work limit identifies work resource, got %d", v.error.resource);
		ufs_gen_free(&image);
	}
}

static ufs_gen_image_t
load_image(const char *path)
{
	ufs_gen_image_t image;
	FILE *file;
	off_t length;

	file = fopen(path, "rb");
	CHECK(file != NULL);
	CHECK(fseeko(file, 0, SEEK_END) == 0);
	length = ftello(file);
	CHECK(length > 0 && (uintmax_t)length <= SIZE_MAX);
	image.length = (size_t)length;
	image.bytes = malloc(image.length);
	CHECK(image.bytes != NULL);
	CHECK(fseeko(file, 0, SEEK_SET) == 0);
	CHECK(fread(image.bytes, 1, image.length, file) == image.length);
	CHECK(fclose(file) == 0);
	return (image);
}

/* dumpfs is the independent oracle for the free-fragment totals. Its
 * captured text travels with the fixture; tests never invoke a host tool. */
static void
check_dumpfs_counts(const char *directory, verdict_t v,
    const unsigned char *sb)
{
	char path[4096], line[512];
	uint64_t nbfree, ndir, nifree, nffree;
	bool found = false;
	FILE *file;

	CHECK(snprintf(path, sizeof(path), "%s/dumpfs.txt", directory) > 0);
	file = fopen(path, "r");
	CHECK(file != NULL);
	while (fgets(line, sizeof(line), file) != NULL) {
		if (sscanf(line, "nbfree %" SCNu64 " ndir %" SCNu64
		    " nifree %" SCNu64 " nffree %" SCNu64,
		    &nbfree, &ndir, &nifree, &nffree) != 4)
			continue;
		found = true;
		expect(v.report.free_clusters == nbfree * word(sb + 56, 4) + nffree,
		    "%s: free fragments agree with dumpfs", directory);
		expect(v.report.allocated_clusters + v.report.free_clusters == word(sb + 1080, 8),
		    "%s: allocated fragments agree with dumpfs", directory);
		break;
	}
	expect(found, "%s: dumpfs contains free counts", directory);
	CHECK(fclose(file) == 0);
}

static void
test_real_fixtures_and_cluster_mutations(void)
{
	const char *root = getenv("FSIMG_UFS_FIXTURES");
	const fixture_case_t rows[] = {
		{ "ufs1-kinds", 1, FSIMG_OK, NULL },
		{ "ufs2-kinds", 2, FSIMG_OK, NULL },
		{ "ufs2-16k", 2, FSIMG_OK, NULL },
		{ "e1-o1-min", 1, FSIMG_ECORRUPT, "cluster summary in cylinder group 0" },
		{ "e1-o2-min", 2, FSIMG_ECORRUPT, "cluster summary in cylinder group 0" },
		{ "e1-odd-size", 2, FSIMG_OK, NULL },
		{ "e1-odd-size-ufs1", 1, FSIMG_OK, NULL }
	};

	if (root == NULL) {
		printf("SKIP: real verifier fixtures (set FSIMG_UFS_FIXTURES)\n");
		return;
	}
	for (size_t i = 0; i < NITEMS(rows); i++) {
		char directory[4096], path[4096];
		ufs_gen_image_t image;
		unsigned char *sb;
		verdict_t v;
		struct stat st;
		int n;

		n = snprintf(directory, sizeof(directory), "%s/%s", root, rows[i].name);
		CHECK(n > 0 && (size_t)n < sizeof(directory));
		n = snprintf(path, sizeof(path), "%s/image.ufs", directory);
		CHECK(n > 0 && (size_t)n < sizeof(path));
		if (stat(path, &st) != 0) {
			expect(false, "%s: cannot inspect required fixture: %s",
			    path, strerror(errno));
			continue;
		}
		image = load_image(path);
		fixtures++;
		check_image(rows[i].name, &image, rows[i].status, rows[i].phrase);
		sb = super(&image, rows[i].version);
		if (rows[i].status == FSIMG_OK) {
			v = run_image(&image, 0, (run_options_t){ 0 });
			check_dumpfs_counts(directory, v, sb);
		}
		if (strcmp(rows[i].name, "ufs2-kinds") == 0) {
			unsigned char *cg = image.bytes + word(sb + 12, 4) * word(sb + 52, 4);
			unsigned cgsize = (unsigned)word(sb + 160, 4);
			unsigned offsets[] = { (unsigned)word(cg + 108, 4),
			    (unsigned)word(cg + 104, 4) + 4 };

			for (size_t j = 0; j < NITEMS(offsets); j++) {
				uint64_t saved = word(cg + offsets[j], j == 0 ? 1 : 4);

				if (j == 0)
					cg[offsets[j]] ^= 1;
				else
					put(cg + offsets[j], saved + 1, 4);
				rehash(cg, cgsize, CG_HASH);
				check_image("cluster bitmap and run summary mutation", &image,
				    FSIMG_ECORRUPT, j == 0 ? "cluster map in cylinder group 0" :
				    "cluster summary in cylinder group 0");
				put(cg + offsets[j], saved, j == 0 ? 1 : 4);
				rehash(cg, cgsize, CG_HASH);
			}
		}
		ufs_gen_free(&image);
	}
	expect(fixtures == NITEMS(rows), "%s: loaded %u of %zu required fixtures",
	    root, fixtures, NITEMS(rows));
}

int
main(void)
{
	test_clean_images_and_payload_accounting();
	test_group_maps_headers_summaries_and_totals();
	test_inode_storage_and_unused_words();
	test_unused_block_pointers_and_final_holes();
	test_namespace_records_links_and_reachability();
	test_backups_recovery_and_incomplete_reasons();
	test_limits_cancellation_and_io_failures();
	test_snapshots_and_their_list();
	test_attribute_fragments_and_mapped_link_targets();
	test_unreachable_cycle_and_two_directory_parents();
	test_claim_bound_and_large_namespace_budgets();
	test_real_fixtures_and_cluster_mutations();
	printf("test-ufs-verify: %u cases, %u checks, %u fixtures, %u failures\n",
	    cases, checks, fixtures, failures);
	return (failures == 0 ? 0 : 1);
}
