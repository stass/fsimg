/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"
#include "littlefs-test.h"
#include "format.h"

static void test_codecs(void);
static void test_skip_arithmetic(void);
static void test_discovery_and_pair_choice(void);
static void test_replay_refusals(void);
static void test_content_boundaries(void);
static void test_assumed_identity_and_truncation(void);
static uint64_t volume_detail(fsimg_reader_t *, const char *);

/* The volume detail called name, which the volume must report. */
static uint64_t
volume_detail(fsimg_reader_t *reader, const char *name)
{
	const fsimg_volume_info_t *info = &reader->info;

	for (unsigned i = 0; i < info->detail_count; i++) {
		if (strcmp(info->details[i].name, name) == 0)
			return (info->details[i].value);
	}
	CHECK(!"volume detail present");
	return (0);
}

static void
test_codecs(void)
{
	littlefs_tag_t t;

	/* CRC-32/ISO-HDLC check value, with its final complement undone. */
	CHECK(littlefs_crc(UINT32_MAX, "123456789", 9) == 0x340bc6d9);
	for (unsigned type = 0; type < 2048; type++) {
		t = littlefs_tag_decode(littlefs_tag_encode(type, 1022, 1023));
		CHECK(t.type == type && t.id == 1022 && t.length == 1023);
		CHECK(littlefs_tag_data(t) == 0);
	}
	CHECK(littlefs_revision_newer(0, UINT32_MAX));
	CHECK(!littlefs_revision_newer(UINT32_MAX, 0));
	CHECK(!littlefs_revision_newer(0, 0));
	CHECK(!littlefs_revision_newer(0x80000000, 0));
	CHECK(!littlefs_revision_newer(0, 0x80000000));
	CHECK(littlefs_name_compare("a", 1, "aa", 2) > 0);
	CHECK(littlefs_name_compare("aaa", 3, "aa", 2) < 0);
	CHECK(littlefs_name_compare("aa", 2, "b", 1) < 0);
}

/* Sum each block's data independently, without the driver's closed form. */
static void
test_skip_arithmetic(void)
{
	const uint32_t sizes[] = { 128, 512, 4096 };

	for (size_t b = 0; b < NITEMS(sizes); b++) {
		uint32_t start = 0;

		CHECK(littlefs_skip_blocks(sizes[b], 0) == 0);
		for (uint32_t k = 0; k < 512; k++) {
			unsigned pointers = 0;
			uint32_t n = k, within, capacity;

			if (k != 0) {
				pointers = 1;
				while ((n & 1) == 0) {
					pointers++;
					n >>= 1;
				}
			}
			capacity = sizes[b] - 4 * pointers;
			CHECK(littlefs_skip_capacity(sizes[b], k) == capacity);
			for (uint32_t j = 0; j < capacity; j++) {
				CHECK(littlefs_skip_locate(sizes[b], start + j, &within) == k);
				CHECK(within == j + 4 * pointers);
				CHECK(littlefs_skip_blocks(sizes[b], start + j + 1) == k + 1);
			}
			for (uint32_t target = 0; target < k; target++) {
				unsigned level = 0;

				while (level + 1 < pointers &&
				    (1u << (level + 1)) <= k - target)
					level++;
				CHECK(littlefs_skip_hop(k, target) == level);
			}
			start += capacity;
		}
	}
}

static void
test_discovery_and_pair_choice(void)
{
	for (uint32_t size = 128; size <= 131072; size *= 2) {
		for (unsigned scenario = 0; scenario < 6; scenario++) {
			littlefs_gen_image_t im;
			littlefs_gen_log_t log;
			test_reader_t r;
			fsimg_volume_info_t info;

			littlefs_gen_init(&im, size, 8);
			for (unsigned block = 0; block < 2; block++) {
				root_start(&log, &im, block);
				littlefs_gen_commit(&log, 0x500, 0);
			}
			if (scenario == 1)
				memset(im.bytes, 0xff, size);
			if (scenario == 2) {
				put32(im.bytes, UINT32_MAX);
				put32(im.bytes + size, 0);
			}
			if (scenario == 3)
				put32(im.bytes + size, 1);
			if (scenario == 4)
				put32(im.bytes + size, 0x80000001);
			if (scenario == 5)
				im.bytes[size + 20] ^= 1;
			if (scenario >= 2 && scenario <= 4) {
				littlefs_gen_reseal(&im, 0);
				littlefs_gen_reseal(&im, 1);
			}
			/* The documented probe cannot find blank block 0 above 64 KiB. */
			CHECK(image_open(&r, &im,
			    scenario == 1 && size > 65536 ? FSIMG_READ_ASSUME_IDENTITY : 0,
			    NULL) == FSIMG_OK);
			CHECK(fsimg_reader_get_info(r.reader, &info, NULL) == FSIMG_OK);
			CHECK(littlefs_reader(r.reader)->config.block_bytes == size);
			CHECK(info.clean == (scenario < 3));
			image_close(&r);
			littlefs_gen_free(&im);
		}
	}
}

static void
test_replay_refusals(void)
{
	static const struct {
		unsigned type, id;
		const char *data;
		size_t length;
		fsimg_status_t status;
		const char *phrase;
	} cases[] = {
		{ 0x401, 2, "", 0, FSIMG_ECORRUPT, "creation past" },
		{ 0x4ff, 1, "", 0, FSIMG_ECORRUPT, "deletion of" },
		{ 0x201, 1, "", 0, FSIMG_ECORRUPT, "structure of" },
		{ 0x300, 1, "x", 1, FSIMG_ECORRUPT, "attribute of" },
		{ 0x203, 0, "", 0, FSIMG_EUNSUPPORTED, "tag type" },
		{ 1, 1, "", 0, FSIMG_ECORRUPT, "without a structure" },
		{ 0x600, 1023, "x", 1, FSIMG_ECORRUPT, "tag length" }
	};

	for (size_t i = 0; i < NITEMS(cases); i++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		fsimg_error_t error;
		fsimg_status_t status;

		littlefs_gen_init(&im, 512, 8);
		root_start(&log, &im, 0);
		littlefs_gen_commit(&log, 0x500, 0);
		CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
		image_close(&r);
		littlefs_gen_tag(&log, cases[i].type, cases[i].id,
		    cases[i].data, cases[i].length);
		littlefs_gen_commit(&log, 0x500, 0);
		status = image_open(&r, &im, 0, &error);
		verdict(status, cases[i].status, &error, cases[i].phrase);
		image_close(&r);
		littlefs_gen_free(&im);
	}
}

static unsigned char model_byte(void *, size_t, uint64_t);
static unsigned char
model_byte(void *arg FSIMG_UNUSED, size_t file, uint64_t offset)
{
	return ((unsigned char)(offset * 37 + file * 53 + offset / 251));
}

static void
test_content_boundaries(void)
{
	const unsigned blocks[] = { 1, 2, 3, 4, 5, 8, 9, 16, 17 };

	for (size_t b = 0; b < NITEMS(blocks); b++) {
		uint32_t capacity = 0;

		for (unsigned k = 0; k < blocks[b]; k++) {
			unsigned pointers = 0, n = k;

			if (n != 0) {
				pointers = 1;
				while ((n & 1) == 0) { pointers++; n >>= 1; }
			}
			capacity += 512 - 4 * pointers;
		}
		for (int delta = -1; delta <= 1; delta++) {
			littlefs_gen_entry_t entries[] = {
				{ .path = "/", .directory = true },
				{ .path = "/a", .size = capacity + delta },
				{ .path = "/b", .size = capacity + delta }
			};
			littlefs_gen_options_t options = {
				.config = config(512, 128), .entries_per_pair = 8,
				.super_pairs = 1, .current = 1
			};
			littlefs_gen_image_t im;
			test_reader_t r;
			const fsimg_entry_t *entry;
			unsigned char data[79];
			size_t count;
			uint32_t random = 1;

			littlefs_gen_build(&im, &options, entries, NITEMS(entries), model_byte, NULL);
			CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
			for (unsigned file = 1; file <= 2; file++) {
				CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
				CHECK(entry->size == entries[file].size);
				for (unsigned step = 0; step < 300; step++) {
					uint64_t offset;
					size_t length;

					random = random * 1664525u + 1013904223u;
					offset = step < 150 ? random % entry->size :
					    (uint64_t)(299 - step) * entry->size / 150;
					length = entry->size - offset;
					if (length > sizeof(data)) length = sizeof(data);
					CHECK(fsimg_reader_read_at(r.reader, offset, data, length,
					    &count, NULL) == FSIMG_OK);
					CHECK(count == length);
					for (size_t j = 0; j < count; j++)
						CHECK(data[j] == model_byte(NULL, file, offset + j));
				}
			}
			image_close(&r);
			littlefs_gen_free(&im);
		}
	}
}

static void
test_assumed_identity_and_truncation(void)
{
	littlefs_gen_image_t im;
	littlefs_gen_log_t log;
	test_reader_t r;
	fsimg_error_t error;
	fsimg_verify_report_t report;
	fsimg_status_t status;

	littlefs_gen_init(&im, 512, 8);
	root_start(&log, &im, 0);
	littlefs_gen_commit(&log, 0x500, 0);
	CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
	image_close(&r);
	im.bytes[8] = 'L';
	littlefs_gen_reseal(&im, 0);
	status = image_open(&r, &im, 0, &error);
	verdict(status, FSIMG_EFORMAT, &error, "superblock");
	image_close(&r);
	CHECK(image_open(&r, &im, FSIMG_READ_ASSUME_IDENTITY, NULL) == FSIMG_OK);
	status = fsimg_verify(r.reader, 0, &report, &error);
	verdict(status, FSIMG_ECORRUPT, &error, "name");
	image_close(&r);
	im.bytes[8] = 'l';
	littlefs_gen_reseal(&im, 0);
	im.length = 1024;
	CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
	image_close(&r);
	im.length = 1023;
	status = image_open(&r, &im, 0, &error);
	verdict(status, FSIMG_ECORRUPT, &error, "image is truncated");
	image_close(&r);
	littlefs_gen_free(&im);
}
static void test_commit_endings_and_replay(void);
static void
test_commit_endings_and_replay(void)
{
	/* A complete first commit is the control for each cut second commit.
	 * No incomplete name/structure may leak into the selected table. */
	for (unsigned ending = 0; ending < 8; ending++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		const fsimg_entry_t *entry;
		fsimg_volume_info_t info;
		size_t start, crc;

		littlefs_gen_init(&im, 512, 8);
		root_start(&log, &im, 0);
		littlefs_gen_file_name(&log, 1, "a");
		littlefs_gen_inline(&log, 1, "old", 3);
		littlefs_gen_commit(&log, 0x500, 0);
		start = log.offset;
		if (ending == 0) {
			littlefs_gen_tag_raw(&log, 0x201, 1, 3, true, "new", 3);
		} else if (ending == 1) {
			littlefs_gen_tag_raw(&log, 0x201, 1, 1022, false, NULL, 0);
		} else {
			littlefs_gen_inline(&log, 1, "new", 3);
			crc = log.offset;
			if (ending != 2) {
				littlefs_gen_commit(&log, ending == 4 ? 0x501 : 0x500,
				    ending == 5 ? 512 - log.offset - 8 : 0);
				if (ending == 4)
					littlefs_gen_tag_raw(&log, 0, 0, 0, true, NULL, 0);
				if (ending == 3)
					im.bytes[crc + 4] ^= 1;
			}
		}
		CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
		CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
		CHECK(strcmp(entry->path, "/a") == 0);
		{
			char bytes[3];
			size_t count;

			CHECK(fsimg_reader_read_at(r.reader, 0, bytes, 3, &count, NULL) == FSIMG_OK);
			CHECK(count == 3);
			CHECK(bcmp(bytes, ending >= 4 ? "new" : "old", 3) == 0);
		}
		CHECK(fsimg_reader_get_info(r.reader, &info, NULL) == FSIMG_OK);
		if (info.clean != (ending == 0 || ending >= 4))
			fprintf(stderr, "commit ending=%u clean=%u\n", ending, info.clean);
		CHECK(info.clean == (ending == 0 || ending >= 4));
		image_close(&r);
		/* Sealing the formerly uncommitted sequence makes it effective. */
		if (ending == 2) {
			littlefs_gen_commit(&log, 0x500, 0);
			CHECK(log.offset > start);
			CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
			CHECK(littlefs_reader(r.reader)->table.count == 2);
			image_close(&r);
		}
		littlefs_gen_free(&im);
	}
	for (unsigned padding = 0; padding <= 1018; padding++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;

		littlefs_gen_init(&im, 2048, 2);
		root_start(&log, &im, 0);
		littlefs_gen_commit(&log, 0x500, padding);
		CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
		image_close(&r);
		littlefs_gen_free(&im);
	}
}

static void test_splices_attributes_and_names(void);
static void
test_splices_attributes_and_names(void)
{
	littlefs_gen_image_t im;
	littlefs_gen_log_t log;
	test_reader_t r;
	const fsimg_entry_t *entry;

	littlefs_gen_init(&im, 4096, 8);
	root_start(&log, &im, 0);
	/* Rewrites may name ids in descending order. */
	littlefs_gen_file_name(&log, 2, "b");
	littlefs_gen_inline(&log, 2, "b", 1);
	littlefs_gen_file_name(&log, 1, "a");
	littlefs_gen_inline(&log, 1, "a", 1);
	littlefs_gen_commit(&log, 0x500, 0);
	for (unsigned id = 1; id <= 3; id++) {
		littlefs_gen_create(&log, id);
		littlefs_gen_file_name(&log, id, "temporary");
		littlefs_gen_inline(&log, id, NULL, 0);
		littlefs_gen_delete(&log, id);
	}
	littlefs_gen_attribute(&log, 1, 7, "a", 1);
	littlefs_gen_attribute(&log, 1, 7, "b", 1);
	littlefs_gen_remove_attribute(&log, 1, 7);
	littlefs_gen_attribute(&log, 2, 8, "c", 1);
	littlefs_gen_commit(&log, 0x501, 0);
	CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/a") == 0);
	CHECK((entry->metadata.valid & FSIMG_META_EXTRA_DATA) == 0);
	CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/b") == 0);
	CHECK((entry->metadata.valid & FSIMG_META_EXTRA_DATA) != 0);
	CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_DONE);
	image_close(&r);
	littlefs_gen_free(&im);
}
static void test_superblock_fields_and_names(void);
static void
test_superblock_fields_and_names(void)
{
	static const struct {
		unsigned offset;
		uint32_t value;
		fsimg_status_t status;
		const char *phrase;
	} fields[] = {
		{ 0, 0x10007, FSIMG_EUNSUPPORTED, "version" },
		{ 0, 0x20002, FSIMG_EUNSUPPORTED, "version" },
		{ 0, 0x30000, FSIMG_EUNSUPPORTED, "version" },
		{ 8, 1, FSIMG_ECORRUPT, "block count" },
		{ 8, UINT32_MAX, FSIMG_ECORRUPT, "block count" },
		{ 12, 1023, FSIMG_ECORRUPT, "name maximum" },
		{ 16, 0x80000000, FSIMG_ECORRUPT, "file maximum" },
		{ 20, 1023, FSIMG_ECORRUPT, "attribute maximum" }
	};
	for (size_t i = 0; i < NITEMS(fields); i++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		fsimg_error_t error;
		fsimg_status_t status;

		littlefs_gen_init(&im, 512, 8);
		root_start(&log, &im, 0);
		littlefs_gen_commit(&log, 0x500, 0);
		CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
		image_close(&r);
		put32(im.bytes + 20 + fields[i].offset, fields[i].value);
		littlefs_gen_reseal(&im, 0);
		status = image_open(&r, &im, 0, &error);
		verdict(status, fields[i].status, &error, fields[i].phrase);
		image_close(&r);
		littlefs_gen_free(&im);
	}
	{
		static const char *const names[] = { "", ".", "..", "a/b", "a\0b" };
		for (size_t i = 0; i < NITEMS(names); i++) {
			littlefs_gen_image_t im;
			littlefs_gen_log_t log;
			test_reader_t r;
			fsimg_error_t error;
			fsimg_status_t status;

			littlefs_gen_init(&im, 512, 8);
			root_start(&log, &im, 0);
			littlefs_gen_file_name(&log, 1, "valid");
			littlefs_gen_inline(&log, 1, NULL, 0);
			littlefs_gen_commit(&log, 0x500, 0);
			CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
			image_close(&r);
			littlefs_gen_tag(&log, 1, 1, names[i], i == 4 ? 3 : strlen(names[i]));
			littlefs_gen_commit(&log, 0x500, 0);
			status = image_open(&r, &im, 0, &error);
			verdict(status, FSIMG_ECORRUPT, &error, "entry name");
			image_close(&r);
			littlefs_gen_free(&im);
		}
	}
}
static void test_probe_claims(void);
static void
test_probe_claims(void)
{
	littlefs_gen_image_t im;
	littlefs_gen_log_t log;
	const fsimg_format_variant_t *variant;
	fsimg_error_t error;
	fsimg_status_t status;

	littlefs_gen_init(&im, 4096, 32);
	root_start(&log, &im, 0);
	littlefs_gen_commit(&log, 0x500, 0);
	for (unsigned byte = 4; byte < 16; byte++) {
		CHECK(fsimg_littlefs_format.probe(im.bytes, im.length,
		    im.length, &variant, NULL) == FSIMG_OK);
		im.bytes[byte] ^= 1;
		status = fsimg_littlefs_format.probe(im.bytes, im.length,
		    im.length, &variant, &error);
		verdict(status, FSIMG_EFORMAT, &error, "superblock");
		im.bytes[byte] ^= 1;
	}
	for (uint32_t size = 128; size <= 65536; size *= 2) {
		unsigned char signature[12];

		bcopy(im.bytes + 4, signature, sizeof(signature));
		memset(im.bytes, 0xff, im.length);
		bcopy(signature, im.bytes + size + 4, sizeof(signature));
		CHECK(fsimg_littlefs_format.probe(im.bytes, im.length,
		    im.length, &variant, NULL) == FSIMG_OK);
		put32(im.bytes, 42);
		CHECK(fsimg_littlefs_format.probe(im.bytes, im.length,
		    im.length, &variant, NULL) == FSIMG_OK);
		im.bytes[510] = 0x55;
		im.bytes[511] = 0xaa;
		status = fsimg_littlefs_format.probe(im.bytes, im.length,
		    im.length, &variant, &error);
		verdict(status, FSIMG_EFORMAT, &error, "superblock");
		/* Restore block 0's signature for the next independent case. */
		bcopy(signature, im.bytes + 4, sizeof(signature));
	}
	bzero(im.bytes, im.length);
	im.bytes[16] = 0x2e;
	bcopy("littlefs", im.bytes + 40, 8);
	status = fsimg_littlefs_format.probe(im.bytes, im.length,
	    im.length, &variant, &error);
	verdict(status, FSIMG_EUNSUPPORTED, &error, "version 1");
	littlefs_gen_free(&im);
}

static void test_chains_directories_and_omissions(void);
static void
test_chains_directories_and_omissions(void)
{
	const littlefs_gen_entry_t entries[] = {
		{ .path = "/", .directory = true },
		{ .path = "/a", .directory = true },
		{ .path = "/a/aaa", .inline_data = true, .size = 1, .data = "x" },
		{ .path = "/a/aa", .inline_data = true },
		{ .path = "/a/a", .inline_data = true },
		{ .path = "/a/\xff", .inline_data = true },
		{ .path = "/empty", .directory = true }
	};
	for (unsigned chain = 1; chain <= 3; chain += 2) {
		littlefs_gen_options_t options = { .config = config(512, 64),
		    .entries_per_pair = 2, .super_pairs = chain, .current = 1 };
		littlefs_gen_image_t im;
		test_reader_t r;
		const fsimg_entry_t *entry;
		fsimg_status_t status;
		unsigned count = 0;

		littlefs_gen_build(&im, &options, entries, NITEMS(entries), NULL, NULL);
		CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
		CHECK(volume_detail(r.reader, "superblock_pairs") == chain);
		while ((status = fsimg_reader_next(r.reader, &entry, NULL)) == FSIMG_OK) {
			CHECK(strstr(entry->path, "\xff") == NULL);
			count++;
		}
		CHECK(status == FSIMG_DONE);
		CHECK(count == 5);
		image_close(&r);
		littlefs_gen_free(&im);
	}
}
static void test_list_bound_and_pair_addresses(void);
static void
test_list_bound_and_pair_addresses(void)
{
	static const struct {
		uint32_t first, second;
		const char *phrase;
	} bad[] = {
		{ 0, 1, "metadata list longer" },
		{ 2, 2, "one block twice" },
		{ 10, 11, "outside the volume" }
	};
	for (size_t i = 0; i < NITEMS(bad); i++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		fsimg_error_t error;
		fsimg_status_t status;

		littlefs_gen_init(&im, 512, i == 0 ? 8 : 10);
		for (unsigned pair = 0; pair < 4; pair++) {
			if (pair == 0)
				root_start(&log, &im, 0);
			else
				littlefs_gen_start(&log, &im, pair * 2, 1);
			if (pair != 3)
				littlefs_gen_tail(&log, true, pair * 2 + 2, pair * 2 + 3);
			littlefs_gen_commit(&log, 0x500, 0);
		}
		CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
		CHECK(volume_detail(r.reader, "pairs") == 4);
		image_close(&r);
		littlefs_gen_tail(&log, true, bad[i].first, bad[i].second);
		littlefs_gen_commit(&log, 0x500, 0);
		status = image_open(&r, &im, 0, &error);
		verdict(status, FSIMG_ECORRUPT, &error, bad[i].phrase);
		image_close(&r);
		littlefs_gen_free(&im);
	}
}
static void test_interleaved_kept_paths(void);
static void
test_interleaved_kept_paths(void)
{
	littlefs_gen_entry_t entries[] = {
		{ .path = "/", .directory = true },
		{ .path = "/a", .size = 90000 },
		{ .path = "/b", .size = 90000 }
	};
	littlefs_gen_options_t options = { .config = config(512, 512),
	    .entries_per_pair = 8, .super_pairs = 1, .current = 1 };
	littlefs_gen_image_t im;
	test_reader_t r;
	littlefs_entry_t saved[2];
	const fsimg_entry_t *entry;
	uint32_t random = 42;

	littlefs_gen_build(&im, &options, entries, NITEMS(entries), model_byte, NULL);
	CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
	for (unsigned file = 0; file < 2; file++) {
		CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
		saved[file] = littlefs_reader(r.reader)->current;
	}
	/* Replay a prepared file record on each switch, as directory delivery
	 * does. Resolve directly to alternate records on the same reader. */
	for (unsigned step = 0; step < 2000; step++) {
		fsimg_extent_t extent;
		unsigned file = step / 7 % 2;
		unsigned char payload[16] = { 2, 2 };
		uint64_t offset, at;

		random = random * 1664525u + 1013904223u;
		offset = step < 1000 ? random % 90000 : (1999 - step) * 90;
		if (step == 0 || step % 7 == 0) {
			put32(payload + 4, saved[file].head);
			put32(payload + 8, saved[file].size);
			CHECK(littlefs_replay(r.reader, file == 0 ? "a" : "b",
			    payload, sizeof(payload), NULL) == FSIMG_OK);
		}
		CHECK(littlefs_resolve(r.reader, offset, &extent, NULL) == FSIMG_OK);
		CHECK(offset >= extent.logical_offset);
		CHECK(offset - extent.logical_offset < extent.length);
		at = extent.image_offset + offset - extent.logical_offset;
		CHECK(at < im.length);
		CHECK(im.bytes[at] == model_byte(NULL, file + 1, offset));
	}
	image_close(&r);
	littlefs_gen_free(&im);
}
typedef struct sparse_image {
	littlefs_gen_image_t prefix;
	uint64_t length;
} sparse_image_t;
static fsimg_status_t sparse_read(void *, uint64_t, void *, size_t,
    size_t *, fsimg_error_t *);
static fsimg_status_t sparse_size(void *, uint64_t *, fsimg_error_t *);
static void test_sparse_block_memory_and_work_bounds(void);
static fsimg_status_t
sparse_read(void *arg, uint64_t offset, void *buffer, size_t length,
    size_t *count, fsimg_error_t *error FSIMG_UNUSED)
{
	sparse_image_t *s = arg;

	*count = 0;
	if (offset >= s->length)
		return (FSIMG_OK);
	if (length > s->length - offset)
		length = s->length - offset;
	memset(buffer, 0xff, length);
	if (offset < s->prefix.length) {
		size_t available = s->prefix.length - offset;

		if (available > length)
			available = length;
		bcopy(s->prefix.bytes + offset, buffer, available);
	}
	*count = length;
	return (FSIMG_OK);
}
static fsimg_status_t
sparse_size(void *arg, uint64_t *size, fsimg_error_t *error FSIMG_UNUSED)
{
	*size = ((sparse_image_t *)arg)->length;
	return (FSIMG_OK);
}
static void
test_sparse_block_memory_and_work_bounds(void)
{
	sparse_image_t s;
	littlefs_gen_log_t log;
	littlefs_gen_config_t c = config(1u << 30, 2);

	littlefs_gen_init(&s.prefix, 512, 2);
	s.length = UINT64_C(2) << 30;
	littlefs_gen_start(&log, &s.prefix, 0, 1);
	littlefs_gen_super_name(&log);
	littlefs_gen_config(&log, &c);
	littlefs_gen_commit(&log, 0x500, 0);
	for (unsigned limited = 0; limited < 2; limited++) {
		test_reader_t r = {0};
		fsimg_options_t options;
		fsimg_read_options_t read_options;
		fsimg_io_ops_t ops;
		fsimg_error_t error;
		fsimg_status_t status;
		fsimg_stats_t stats;

		fsimg_options_init(&options);
		options.memory_bytes = UINT64_C(16) << 20;
		if (limited != 0)
			options.max_work = 1;
		CHECK(fsimg_ctx_new(&options, &r.ctx, NULL) == FSIMG_OK);
		fsimg_io_ops_init(&ops);
		ops.read_at = sparse_read;
		ops.get_size = sparse_size;
		CHECK(fsimg_io_from_callbacks(r.ctx, &ops, &s, &r.io, NULL) == FSIMG_OK);
		fsimg_read_options_init(&read_options);
		read_options.format = "littlefs";
		status = fsimg_reader_open(r.ctx, r.io, &read_options, &r.reader, &error);
		verdict(status, limited == 0 ? FSIMG_OK : FSIMG_ELIMIT, &error,
		    limited == 0 ? NULL : "resource limit");
		CHECK(fsimg_ctx_get_stats(r.ctx, &stats, NULL) == FSIMG_OK);
		CHECK(stats.memory_bytes < options.memory_bytes);
		image_close(&r);
	}
	littlefs_gen_free(&s.prefix);
}
static void test_moved_superblock(void);
static void test_probe_cut_prefix_matrix(void);
static void test_probe_cut_moved_superblock(void);
static void test_root_copy_limits(void);
static void test_truncated_file_and_missing_pair(void);
static void test_unknown_tag_hexadecimal(void);
static void test_configuration_bounds_first_commit(void);
static void test_tag_length_matrix(void);
static void test_directory_many_pairs(void);

/* A hard-tail-only first pair discovers the moved superblock and root. */
static void
test_moved_superblock(void)
{
	for (unsigned missing = 0; missing < 2; missing++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		const fsimg_entry_t *entry;
		const fsimg_format_variant_t *variant;
		fsimg_verify_report_t report;
		fsimg_error_t error;
		fsimg_status_t status;

		littlefs_gen_init(&im, 512, 8);
		littlefs_gen_start(&log, &im, 0, 1);
		littlefs_gen_tail(&log, true, 2, 3);
		littlefs_gen_commit(&log, 0x500, 0);
		CHECK(fsimg_littlefs_format.probe(im.bytes, im.length,
		    im.length, &variant, NULL) == FSIMG_OK);
		if (missing == 0)
			root_start(&log, &im, 2);
		else
			littlefs_gen_start(&log, &im, 2, 1);
		littlefs_gen_file_name(&log, missing == 0 ? 1 : 0, "a");
		littlefs_gen_inline(&log, missing == 0 ? 1 : 0, "x", 1);
		littlefs_gen_commit(&log, 0x500, 0);
		status = image_open(&r, &im, 0, &error);
		verdict(status, missing == 0 ? FSIMG_OK : FSIMG_ECORRUPT,
		    &error, missing == 0 ? NULL : "superblock");
		if (missing == 0) {
			CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
			CHECK(strcmp(entry->path, "/a") == 0);
			CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_DONE);
			image_close(&r);
			CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
			CHECK(fsimg_verify(r.reader, 0, &report, NULL) == FSIMG_OK);
			CHECK(report.complete);
		}
		image_close(&r);
		littlefs_gen_free(&im);
	}
}

/* Only allowed block-one offsets claim a cut first signature. */
static void
test_probe_cut_prefix_matrix(void)
{
	for (uint32_t size = 128; size <= 131072; size *= 2) {
		for (unsigned cut = 0; cut <= 16; cut++) {
			littlefs_gen_image_t im;
			littlefs_gen_log_t log;
			const fsimg_format_variant_t *variant;
			unsigned char prefix[16];
			fsimg_status_t status;

			littlefs_gen_init(&im, size, 8);
			root_start(&log, &im, 0);
			littlefs_gen_commit(&log, 0x500, 0);
			bcopy(im.bytes, prefix, sizeof(prefix));
			root_start(&log, &im, 1);
			littlefs_gen_commit(&log, 0x500, 0);
			memset(im.bytes, 0xff, size);
			bcopy(prefix, im.bytes, cut);
			status = fsimg_littlefs_format.probe(im.bytes, im.length,
			    im.length, &variant, NULL);
			CHECK(status == (size <= 65536 || cut == 16 ?
			    FSIMG_OK : FSIMG_EFORMAT));
			littlefs_gen_free(&im);
		}
	}
	{
		unsigned char blank[65552];
		const fsimg_format_variant_t *variant;

		memset(blank, 0xff, sizeof(blank));
		CHECK(fsimg_littlefs_format.probe(blank, sizeof(blank),
		    sizeof(blank), &variant, NULL) == FSIMG_EFORMAT);
	}
}

/*
 * A moved superblock's first pair is found in block 1, block 0 erased, from
 * no more than the probe's prefix, however far its commit is padded and with
 * a forward CRC in it.
 */
static void
test_probe_cut_moved_superblock(void)
{
	static const size_t padding[] = { 0, 8, 488, 1000 };

	for (uint32_t size = 2048; size <= 131072; size *= 2) {
		for (size_t i = 0; i < 2 * NITEMS(padding); i++) {
			littlefs_gen_image_t im;
			littlefs_gen_log_t log;
			const fsimg_format_variant_t *variant;
			size_t prefix;

			littlefs_gen_init(&im, size, 8);
			memset(im.bytes, 0xff, size);
			littlefs_gen_start(&log, &im, 1, 1);
			littlefs_gen_tail(&log, true, 2, 3);
			if (i >= NITEMS(padding))
				littlefs_gen_forward_crc(&log, 1100, 16);
			littlefs_gen_commit(&log, 0x500,
			    padding[i % NITEMS(padding)]);
			prefix = im.length < fsimg_littlefs_format.probe_bytes ?
			    im.length : fsimg_littlefs_format.probe_bytes;
			CHECK(fsimg_littlefs_format.probe(im.bytes, prefix,
			    im.length, &variant, NULL) ==
			    (size <= 65536 ? FSIMG_OK : FSIMG_EFORMAT));
			littlefs_gen_free(&im);
		}
	}
}

/* The root copy supplies maxima and count even when earlier copies differ. */
static void
test_root_copy_limits(void)
{
	for (unsigned rule = 0; rule < 3; rule++) {
		for (unsigned reverse = 0; reverse < 2; reverse++) {
			littlefs_gen_image_t im;
			littlefs_gen_log_t log;
			test_reader_t r;
			fsimg_error_t error;
			fsimg_status_t status;

			littlefs_gen_init(&im, 512, 16);
			for (unsigned copy = 0; copy < 2; copy++) {
				littlefs_gen_config_t c = config(512, 16);
				bool small = copy == reverse;

				if (rule == 0)
					c.name_max = small ? 1 : 8;
				if (rule == 1)
					c.file_max = small ? 1 : 8;
				if (rule == 2)
					c.block_count = small ? 4 : 16;
				littlefs_gen_start(&log, &im, copy * 2, 1);
				littlefs_gen_super_name(&log);
				littlefs_gen_config(&log, &c);
				if (copy == 0) {
					littlefs_gen_tail(&log, true, 2, 3);
				} else {
					littlefs_gen_file_name(&log, 1, "ab");
					if (rule == 2)
						littlefs_gen_skip(&log, 1, 8, 2500);
					else
						littlefs_gen_inline(&log, 1, "ab", 2);
				}
				littlefs_gen_commit(&log, 0x500, 0);
			}
			status = image_open(&r, &im, 0, &error);
			verdict(status, reverse == 0 ? FSIMG_OK : FSIMG_ECORRUPT,
			    &error, reverse == 0 ? NULL : "id 1");
			image_close(&r);
			littlefs_gen_free(&im);
		}
	}
}

/* Missing payload permits listing, but missing metadata prevents open. */
static void
test_truncated_file_and_missing_pair(void)
{
	littlefs_gen_image_t im;
	littlefs_gen_log_t log;
	test_reader_t r;
	const fsimg_entry_t *entry;
	fsimg_error_t error;
	fsimg_status_t status;
	unsigned char byte;
	size_t count;

	littlefs_gen_init(&im, 512, 8);
	root_start(&log, &im, 0);
	littlefs_gen_file_name(&log, 1, "a");
	littlefs_gen_skip(&log, 1, 7, 1024);
	littlefs_gen_commit(&log, 0x500, 0);
	im.length = 1024;
	CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
	CHECK(entry->size == 1024);
	status = fsimg_reader_read_at(r.reader, 1023, &byte, 1, &count, &error);
	verdict(status, FSIMG_ECORRUPT, &error, "truncated");
	image_close(&r);
	im.length = 1023;
	status = image_open(&r, &im, 0, &error);
	verdict(status, FSIMG_ECORRUPT, &error, "truncated");
	image_close(&r);
	littlefs_gen_free(&im);
}

/* Unsupported committed types are refused with their hexadecimal type. */
static void
test_unknown_tag_hexadecimal(void)
{
	const unsigned types[] = { 0x003, 0x203, 0x402, 0x580, 0x602, 0x7fe };

	for (size_t i = 0; i < NITEMS(types); i++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		fsimg_error_t error;
		fsimg_status_t status;
		char hex[8];

		littlefs_gen_init(&im, 512, 8);
		root_start(&log, &im, 0);
		littlefs_gen_tag(&log, types[i], 0, NULL, 0);
		littlefs_gen_commit(&log, 0x500, 0);
		status = image_open(&r, &im, 0, &error);
		snprintf(hex, sizeof(hex), "%03x", types[i]);
		verdict(status, FSIMG_EUNSUPPORTED, &error, hex);
		image_close(&r);
		littlefs_gen_free(&im);
	}
}

/* Discovery cannot use a configuration smaller than its first commit. */
static void
test_configuration_bounds_first_commit(void)
{
	littlefs_gen_image_t im;
	littlefs_gen_log_t log;
	littlefs_gen_config_t c = config(128, 8);
	test_reader_t r;
	fsimg_error_t error;
	fsimg_status_t status;
	unsigned char data[128] = {0};

	littlefs_gen_init(&im, 512, 8);
	littlefs_gen_start(&log, &im, 0, 1);
	littlefs_gen_super_name(&log);
	littlefs_gen_config(&log, &c);
	littlefs_gen_file_name(&log, 1, "a");
	littlefs_gen_inline(&log, 1, data, sizeof(data));
	littlefs_gen_commit(&log, 0x500, 0);
	status = image_open(&r, &im, 0, &error);
	verdict(status, FSIMG_ECORRUPT, &error, "superblock");
	image_close(&r);
	littlefs_gen_free(&im);
}

/* Fixed-size tags reject both shorter and longer committed payloads. */
static void
test_tag_length_matrix(void)
{
	static const struct { unsigned type, length; } tags[] = {
		{ 0x200, 8 }, { 0x202, 8 }, { 0x401, 0 }, { 0x4ff, 0 },
		{ 0x5ff, 8 }, { 0x600, 8 }, { 0x601, 8 }, { 0x7ff, 12 }
	};
	unsigned char data[16] = {0};

	for (size_t i = 0; i < NITEMS(tags); i++) {
		for (int delta = -1; delta <= 1; delta += 2) {
			littlefs_gen_image_t im;
			littlefs_gen_log_t log;
			test_reader_t r;
			fsimg_error_t error;
			fsimg_status_t status;

			if (tags[i].length == 0 && delta < 0)
				continue;
			littlefs_gen_init(&im, 512, 8);
			root_start(&log, &im, 0);
			littlefs_gen_tag(&log, tags[i].type, 0,
			    data, tags[i].length + delta);
			littlefs_gen_commit(&log, 0x500, 0);
			status = image_open(&r, &im, 0, &error);
			verdict(status, FSIMG_ECORRUPT, &error, "tag length");
			image_close(&r);
			littlefs_gen_free(&im);
		}
	}
}

/* Directory enumeration crosses many hard tails without losing entries. */
static void
test_directory_many_pairs(void)
{
	littlefs_gen_entry_t entries[65] = {{ .path = "/", .directory = true }};
	char paths[64][16];
	littlefs_gen_options_t options = { .config = config(512, 256),
	    .entries_per_pair = 2, .super_pairs = 1, .current = 1 };
	littlefs_gen_image_t im;
	test_reader_t r;
	const fsimg_entry_t *entry;
	fsimg_verify_report_t report;

	for (unsigned i = 0; i < 64; i++) {
		snprintf(paths[i], sizeof(paths[i]), "/f%03u", i);
		entries[i + 1] = (littlefs_gen_entry_t){
		    .path = paths[i], .inline_data = true };
	}
	littlefs_gen_build(&im, &options, entries, NITEMS(entries), NULL, NULL);
	CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
	for (unsigned i = 0; i < 64; i++) {
		CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
		CHECK(strcmp(entry->path, paths[i]) == 0);
	}
	CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_DONE);
	image_close(&r);
	CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
	CHECK(fsimg_verify(r.reader, 0, &report, NULL) == FSIMG_OK);
	image_close(&r);
	littlefs_gen_free(&im);
}

static void test_entry_replay_order_matrix(void);
static void test_attribute_kind_matrix(void);

/* Replay judges final entry completeness and name/structure compatibility. */
static void
test_entry_replay_order_matrix(void)
{
	static const struct {
		unsigned name, structure, id;
		bool structure_first;
		const char *phrase;
	} cases[] = {
		{ 1, 0x200, 1, false, "another type" },
		{ 2, 0x201, 1, false, "another type" },
		{ 2, 0x202, 1, false, "another type" },
		{ 1, 0x201, 1, true, "missing entry" },
		{ 1, 0x202, 1, true, "missing entry" },
		{ 2, 0x200, 1, true, "missing entry" },
		{ 1, 0x201, 2, false, "without a name" },
		{ 1, 0x201, 1023, false, "entry count" }
	};
	unsigned char pair[8] = {0};

	for (size_t i = 0; i < NITEMS(cases); i++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		fsimg_error_t error;
		fsimg_status_t status;

		littlefs_gen_init(&im, 512, 8);
		root_start(&log, &im, 0);
		if (cases[i].structure_first)
			littlefs_gen_tag(&log, cases[i].structure, cases[i].id,
			    pair, cases[i].structure == 0x201 ? 0 : 8);
		littlefs_gen_tag(&log, cases[i].name, cases[i].id, "a", 1);
		if (!cases[i].structure_first)
			littlefs_gen_tag(&log, cases[i].structure, cases[i].id,
			    pair, cases[i].structure == 0x201 ? 0 : 8);
		littlefs_gen_commit(&log, 0x500, 0);
		status = image_open(&r, &im, 0, &error);
		verdict(status, FSIMG_ECORRUPT, &error, cases[i].phrase);
		image_close(&r);
		littlefs_gen_free(&im);
	}
}

/* All 256 attribute kinds support set, replace, and removal independently. */
static void
test_attribute_kind_matrix(void)
{
	littlefs_gen_image_t im;
	littlefs_gen_log_t log;
	test_reader_t r;
	const fsimg_entry_t *entry;

	littlefs_gen_init(&im, 65536, 8);
	root_start(&log, &im, 0);
	littlefs_gen_file_name(&log, 1, "a");
	littlefs_gen_inline(&log, 1, NULL, 0);
	for (unsigned kind = 0; kind < 256; kind++) {
		littlefs_gen_attribute(&log, 1, kind, "x", 1);
		littlefs_gen_attribute(&log, 1, kind, NULL, 0);
		littlefs_gen_remove_attribute(&log, 1, kind);
	}
	littlefs_gen_commit(&log, 0x501, 0);
	CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
	CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
	CHECK((entry->metadata.valid & FSIMG_META_EXTRA_DATA) == 0);
	image_close(&r);
	littlefs_gen_free(&im);
}

static void test_removal_length_requires_attribute(void);
static void test_crc_length_matrix(void);
static void test_replay_replaces_state_and_tail(void);

/* The removal length is legal for attributes alone. */
static void
test_removal_length_requires_attribute(void)
{
	const unsigned types[] = { 1, 2, 0xff, 0x200, 0x201, 0x202,
	    0x401, 0x4ff, 0x5ff, 0x600, 0x601, 0x7ff };

	for (size_t i = 0; i < NITEMS(types); i++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		fsimg_error_t error;
		fsimg_status_t status;

		littlefs_gen_init(&im, 512, 8);
		root_start(&log, &im, 0);
		littlefs_gen_tag_raw(&log, types[i], 0, 1023, false, NULL, 0);
		littlefs_gen_commit(&log, 0x500, 0);
		status = image_open(&r, &im, 0, &error);
		verdict(status, FSIMG_ECORRUPT, &error, "tag length");
		image_close(&r);
		littlefs_gen_free(&im);
	}
}

/* A CRC length below four or equal to the removal marker seals no commit. */
static void
test_crc_length_matrix(void)
{
	const unsigned lengths[] = { 0, 1, 2, 3, 1023 };

	for (unsigned type = 0x500; type <= 0x501; type++) {
		for (size_t i = 0; i < NITEMS(lengths); i++) {
			littlefs_gen_image_t im;
			littlefs_gen_log_t log;
			test_reader_t r;
			const fsimg_entry_t *entry;
			unsigned char bytes[4] = {0};

			littlefs_gen_init(&im, 2048, 8);
			root_start(&log, &im, 0);
			littlefs_gen_commit(&log, 0x500, 0);
			littlefs_gen_file_name(&log, 1, "uncommitted");
			littlefs_gen_inline(&log, 1, NULL, 0);
			littlefs_gen_tag_raw(&log, type, 0, lengths[i], false,
			    bytes, lengths[i] == 1023 ? 0 : lengths[i]);
			CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
			CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_DONE);
			image_close(&r);
			littlefs_gen_free(&im);
		}
	}
}

/* Within a pair the last state and tail replace earlier values. */
static void
test_replay_replaces_state_and_tail(void)
{
	littlefs_gen_image_t im;
	littlefs_gen_log_t log;
	test_reader_t r;
	const fsimg_entry_t *entry;
	fsimg_verify_report_t report;

	littlefs_gen_init(&im, 512, 8);
	root_start(&log, &im, 0);
	littlefs_gen_state(&log, 0x4ff00400, 0, 1);
	littlefs_gen_tail(&log, true, 6, 7);
	littlefs_gen_commit(&log, 0x500, 0);
	littlefs_gen_state(&log, 0, 0, 0);
	littlefs_gen_tail(&log, false, UINT32_MAX, UINT32_MAX);
	littlefs_gen_create(&log, 1);
	littlefs_gen_file_name(&log, 1, "a");
	littlefs_gen_skip(&log, 1, UINT32_MAX, 0);
	littlefs_gen_inline(&log, 1, "x", 1);
	littlefs_gen_commit(&log, 0x501, 0);
	CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
	CHECK(!littlefs_reader(r.reader)->state.move);
	CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
	CHECK(strcmp(entry->path, "/a") == 0);
	CHECK(entry->size == 1);
	image_close(&r);
	CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
	CHECK(fsimg_verify(r.reader, 0, &report, NULL) == FSIMG_OK);
	image_close(&r);
	littlefs_gen_free(&im);
}

int
main(void)
{
	test_removal_length_requires_attribute();
	test_crc_length_matrix();
	test_replay_replaces_state_and_tail();
	test_entry_replay_order_matrix();
	test_attribute_kind_matrix();
	test_moved_superblock();
	test_probe_cut_prefix_matrix();
	test_probe_cut_moved_superblock();
	test_root_copy_limits();
	test_truncated_file_and_missing_pair();
	test_unknown_tag_hexadecimal();
	test_configuration_bounds_first_commit();
	test_tag_length_matrix();
	test_directory_many_pairs();
	test_commit_endings_and_replay();
	test_splices_attributes_and_names();
	test_superblock_fields_and_names();
	test_probe_claims();
	test_chains_directories_and_omissions();
	test_list_bound_and_pair_addresses();
	test_interleaved_kept_paths();
	test_sparse_block_memory_and_work_bounds();
	test_codecs();
	test_skip_arithmetic();
	test_discovery_and_pair_choice();
	test_replay_refusals();
	test_content_boundaries();
	test_assumed_identity_and_truncation();
	return (0);
}
