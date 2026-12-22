/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"
#include "littlefs-test.h"

static void verify_image(littlefs_gen_image_t *, fsimg_status_t, const char *);
static void test_state_and_tail_witnesses(void);
static void test_pointer_levels(void);
static void test_order_and_attribute_maximum(void);
static void
verify_image(littlefs_gen_image_t *im, fsimg_status_t wanted, const char *phrase)
{
	test_reader_t r;
	fsimg_error_t error;
	fsimg_verify_report_t report;
	fsimg_status_t status;

	CHECK(image_open(&r, im, 0, NULL) == FSIMG_OK);
	status = fsimg_verify(r.reader, FSIMG_VERIFY_PAYLOAD, &report, &error);
	verdict(status, wanted, &error, phrase);
	CHECK(report.complete == (wanted == FSIMG_OK));
	if (wanted == FSIMG_OK)
		CHECK(report.allocated_clusters + report.free_clusters == im->block_count);
	image_close(&r);
}
static void
test_state_and_tail_witnesses(void)
{
	static const struct {
		uint32_t word;
		fsimg_status_t status;
		const char *phrase;
	} cases[] = {
		{ 0, FSIMG_OK, NULL },
		{ 1, FSIMG_ECORRUPT, "reserved bits" },
		{ 0x80000000, FSIMG_EUNSUPPORTED, "list not in step" },
		{ 0x4ff00400, FSIMG_EUNSUPPORTED, "unfinished move" },
		{ 0x4ff00800, FSIMG_ECORRUPT, "missing entry" }
	};

	for (size_t i = 0; i < NITEMS(cases); i++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;

		littlefs_gen_init(&im, 512, 8);
		root_start(&log, &im, 0);
		littlefs_gen_file_name(&log, 1, "a");
		littlefs_gen_inline(&log, 1, "abc", 3);
		littlefs_gen_commit(&log, 0x500, 0);
		verify_image(&im, FSIMG_OK, NULL);
		littlefs_gen_state(&log, cases[i].word, 0, 1);
		littlefs_gen_commit(&log, 0x500, 0);
		verify_image(&im, cases[i].status, cases[i].phrase);
		littlefs_gen_free(&im);
	}
	for (unsigned scenario = 0; scenario < 3; scenario++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;

		littlefs_gen_init(&im, 512, 8);
		for (unsigned block = 0; block < 2; block++) {
			root_start(&log, &im, block);
			littlefs_gen_commit(&log, 0x500, 0);
		}
		verify_image(&im, FSIMG_OK, NULL);
		if (scenario == 0) {
			put32(im.bytes + 512, 1);
			littlefs_gen_reseal(&im, 1);
		} else if (scenario == 1) {
			im.bytes[512 + 20] ^= 1;
		} else {
			im.bytes[1023] = 0;
		}
		verify_image(&im, FSIMG_EUNSUPPORTED, scenario == 0 ?
		    "neither block is newer" : scenario == 1 ?
		    "newer block has no valid commit" : "written bytes");
		littlefs_gen_free(&im);
	}
}
static void
test_pointer_levels(void)
{
	littlefs_gen_entry_t entries[] = {
		{ .path = "/", .directory = true },
		{ .path = "/file", .size = 4096 * 128 - 32768 }
	};
	littlefs_gen_options_t options = { .config = config(128, 8192),
	    .entries_per_pair = 8, .super_pairs = 1, .current = 1 };
	littlefs_gen_image_t im;

	littlefs_gen_build(&im, &options, entries, NITEMS(entries), NULL, NULL);
	verify_image(&im, FSIMG_OK, NULL);
	for (unsigned level = 1; level <= 11; level++) {
		uint32_t block = littlefs_gen_file_block(&im, "/file", 1u << level);
		unsigned char *pointer = im.bytes + block * 128 + level * 4;
		unsigned char saved[4];
		char phrase[64];

		bcopy(pointer, saved, 4);
		put32(pointer, block);
		snprintf(phrase, sizeof(phrase), "pointer %u to file block", level);
		verify_image(&im, FSIMG_ECORRUPT, phrase);
		bcopy(saved, pointer, 4);
	}
	littlefs_gen_free(&im);
}
static void
test_order_and_attribute_maximum(void)
{
	for (unsigned scenario = 0; scenario < 2; scenario++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		littlefs_gen_config_t c = config(512, 8);

		c.attr_max = 1;
		littlefs_gen_init(&im, 512, 8);
		littlefs_gen_start(&log, &im, 0, 1);
		littlefs_gen_super_name(&log);
		littlefs_gen_config(&log, &c);
		littlefs_gen_file_name(&log, 1, "a");
		littlefs_gen_inline(&log, 1, NULL, 0);
		littlefs_gen_file_name(&log, 2, "b");
		littlefs_gen_inline(&log, 2, NULL, 0);
		littlefs_gen_commit(&log, 0x500, 0);
		verify_image(&im, FSIMG_OK, NULL);
		if (scenario == 0)
			littlefs_gen_file_name(&log, 1, "z");
		else
			littlefs_gen_attribute(&log, 1, 0, "ab", 2);
		littlefs_gen_commit(&log, 0x500, 0);
		verify_image(&im, FSIMG_ECORRUPT,
		    scenario == 0 ? "names out of order" : "attribute longer");
		littlefs_gen_free(&im);
	}
}
static void test_ownership_list_and_payload_bound(void);
static void
test_ownership_list_and_payload_bound(void)
{
	for (unsigned scenario = 0; scenario < 3; scenario++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;

		littlefs_gen_init(&im, 512, 32);
		root_start(&log, &im, 0);
		littlefs_gen_dir_name(&log, 1, "dir");
		littlefs_gen_directory(&log, 1, 2, 3);
		littlefs_gen_tail(&log, false, 2, 3);
		littlefs_gen_commit(&log, 0x500, 0);
		littlefs_gen_start(&log, &im, 2, 1);
		littlefs_gen_commit(&log, 0x500, 0);
		verify_image(&im, FSIMG_OK, NULL);
		root_start(&log, &im, 0);
		if (scenario != 1) {
			littlefs_gen_dir_name(&log, 1, "dir");
			littlefs_gen_directory(&log, 1, scenario == 2 ? 0 : 2,
			    scenario == 2 ? 1 : 3);
		}
		if (scenario != 0)
			littlefs_gen_tail(&log, false, 2, 3);
		littlefs_gen_commit(&log, 0x500, 0);
		verify_image(&im, FSIMG_ECORRUPT,
		    scenario == 2 ? "used by two directories" : "not the tree's");
		littlefs_gen_free(&im);
	}
	{
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		fsimg_error_t error;
		fsimg_verify_report_t report;
		fsimg_status_t status;
		char name[16];

		littlefs_gen_init(&im, 65536, 8);
		root_start(&log, &im, 0);
		littlefs_gen_file_name(&log, 1, "f0001");
		littlefs_gen_skip(&log, 1, 2, 65536);
		littlefs_gen_commit(&log, 0x500, 0);
		verify_image(&im, FSIMG_OK, NULL);
		for (unsigned id = 2; id <= 1000; id++) {
			snprintf(name, sizeof(name), "f%04u", id);
			littlefs_gen_file_name(&log, id, name);
			littlefs_gen_skip(&log, id, 2, 65536);
		}
		littlefs_gen_commit(&log, 0x500, 0);
		CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
		status = fsimg_verify(r.reader, FSIMG_VERIFY_PAYLOAD, &report, &error);
		verdict(status, FSIMG_ECORRUPT, &error, "more blocks in use");
		CHECK(report.logical_bytes <= im.length);
		image_close(&r);
		littlefs_gen_free(&im);
	}
}
static void test_forward_crc_and_unfinished_commits(void);
static void
test_forward_crc_and_unfinished_commits(void)
{
	for (unsigned scenario = 0; scenario < 4; scenario++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		size_t end;

		littlefs_gen_init(&im, 512, 8);
		root_start(&log, &im, 0);
		end = log.offset + 12 + 8;
		littlefs_gen_forward_crc(&log, end, 32);
		littlefs_gen_commit(&log, 0x500, 0);
		CHECK(log.offset == end);
		verify_image(&im, FSIMG_OK, NULL);
		if (scenario == 0) {
			im.bytes[end + 10] ^= 1;
			verify_image(&im, FSIMG_EUNSUPPORTED, "forward CRC");
		} else if (scenario == 1) {
			/* The forward CRC payload's span exceeds this block. */
			put32(im.bytes + end - 16, 512);
			littlefs_gen_reseal(&im, 0);
			verify_image(&im, FSIMG_EUNSUPPORTED, "forward CRC past");
		} else {
			littlefs_gen_file_name(&log, 1, "a");
			if (scenario == 3)
				littlefs_gen_inline(&log, 1, "x", 1);
			verify_image(&im, FSIMG_EUNSUPPORTED, "unfinished commit");
		}
		littlefs_gen_free(&im);
	}
}
static void test_move_source_validation_and_hiding(void);
static void test_state_xor_across_pairs(void);
static void test_free_space_requires_completed_verification(void);
static void test_uniform_tail_and_wrapped_padding(void);

/* A move hides only its source and cannot name the superblock or an absent pair. */
static void
test_move_source_validation_and_hiding(void)
{
	for (unsigned scenario = 0; scenario < 3; scenario++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		const fsimg_entry_t *entry;

		littlefs_gen_init(&im, 512, 8);
		root_start(&log, &im, 0);
		littlefs_gen_file_name(&log, 1, "a");
		littlefs_gen_inline(&log, 1, "x", 1);
		littlefs_gen_file_name(&log, 2, "b");
		littlefs_gen_inline(&log, 2, "y", 1);
		littlefs_gen_state(&log, scenario == 0 ? 0x4ff00000 :
		    0x4ff00400, scenario == 1 ? 4 : 0, scenario == 1 ? 5 : 1);
		littlefs_gen_commit(&log, 0x500, 0);
		if (scenario == 2) {
			CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
			CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
			CHECK(strcmp(entry->path, "/b") == 0);
			CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_DONE);
			image_close(&r);
		}
		verify_image(&im, scenario == 2 ? FSIMG_EUNSUPPORTED :
		    FSIMG_ECORRUPT, scenario == 2 ? "unfinished move" : "missing entry");
		littlefs_gen_free(&im);
	}
}

/* Pair deltas are XORed, including the state word and both addresses. */
static void
test_state_xor_across_pairs(void)
{
	for (unsigned cancel = 0; cancel < 2; cancel++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		const fsimg_entry_t *entry;

		littlefs_gen_init(&im, 512, 8);
		root_start(&log, &im, 0);
		littlefs_gen_tail(&log, true, 2, 3);
		littlefs_gen_state(&log, 0x80000000, 6, 7);
		littlefs_gen_commit(&log, 0x500, 0);
		littlefs_gen_start(&log, &im, 2, 1);
		littlefs_gen_file_name(&log, 0, "a");
		littlefs_gen_inline(&log, 0, NULL, 0);
		littlefs_gen_file_name(&log, 1, "b");
		littlefs_gen_inline(&log, 1, NULL, 0);
		littlefs_gen_state(&log, cancel != 0 ? 0x80000000 :
		    0xcff00000, cancel != 0 ? 6 : 4, cancel != 0 ? 7 : 4);
		littlefs_gen_commit(&log, 0x500, 0);
		CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
		CHECK(!littlefs_reader(r.reader)->state.out_of_step);
		CHECK(littlefs_reader(r.reader)->state.move == (cancel == 0));
		CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
		CHECK(strcmp(entry->path, cancel != 0 ? "/a" : "/b") == 0);
		image_close(&r);
		verify_image(&im, cancel != 0 ? FSIMG_OK : FSIMG_EUNSUPPORTED,
		    cancel != 0 ? NULL : "unfinished move");
		littlefs_gen_free(&im);
	}
}

/* Free bytes become valid only when verification completes successfully. */
static void
test_free_space_requires_completed_verification(void)
{
	for (unsigned interrupted = 0; interrupted < 2; interrupted++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		fsimg_volume_info_t info;
		fsimg_verify_report_t report;

		littlefs_gen_init(&im, 512, 8);
		root_start(&log, &im, 0);
		if (interrupted != 0)
			littlefs_gen_state(&log, 0x80000000, 0, 0);
		littlefs_gen_commit(&log, 0x500, 0);
		CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
		CHECK(fsimg_reader_get_info(r.reader, &info, NULL) == FSIMG_OK);
		CHECK((info.valid & FSIMG_VOLUME_FREE) == 0);
		CHECK(fsimg_verify(r.reader, 0, &report, NULL) ==
		    (interrupted != 0 ? FSIMG_EUNSUPPORTED : FSIMG_OK));
		CHECK(report.complete == (interrupted == 0));
		/* Verification consumes the reader; inspect the driver's information. */
		info = r.reader->info;
		CHECK(((info.valid & FSIMG_VOLUME_FREE) != 0) == (interrupted == 0));
		if (interrupted == 0)
			CHECK(info.free_bytes == 6 * 512);
		image_close(&r);
		littlefs_gen_free(&im);
	}
}

/* Uniform bytes finish a scan even when old program padding loses high bits. */
static void
test_uniform_tail_and_wrapped_padding(void)
{
	for (unsigned scenario = 0; scenario < 3; scenario++) {
		littlefs_gen_image_t im;
		littlefs_gen_log_t log;
		test_reader_t r;
		fsimg_volume_info_t info;
		const fsimg_entry_t *entry;

		littlefs_gen_init(&im, 8192, 8);
		root_start(&log, &im, 0);
		/* The stored length is the physical padding length modulo 1024. */
		littlefs_gen_commit(&log, 0x501, (2048 - log.offset - 8) % 1024);
		if (scenario == 2) {
			littlefs_gen_file_name(&log, 1, "a");
			littlefs_gen_inline(&log, 1, "x", 1);
			littlefs_gen_commit(&log, 0x501,
			    (4096 - log.offset - 8) % 1024);
		} else if (scenario == 1) {
			im.bytes[log.offset + 32] = 0;
		}
		CHECK(image_open(&r, &im, 0, NULL) == FSIMG_OK);
		CHECK(fsimg_reader_get_info(r.reader, &info, NULL) == FSIMG_OK);
		if (info.clean != (scenario != 1))
			fprintf(stderr, "wrapped padding scenario=%u clean=%u reason=%s\n",
			    scenario, info.clean, littlefs_reader(r.reader)->table.torn_reason);
		CHECK(info.clean == (scenario != 1));
		if (scenario == 2) {
			CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
			CHECK(strcmp(entry->path, "/a") == 0);
		}
		image_close(&r);
		verify_image(&im, scenario == 1 ? FSIMG_EUNSUPPORTED : FSIMG_OK,
		    scenario == 1 ? "unfinished commit" : NULL);
		littlefs_gen_free(&im);
	}
}

int
main(void)
{
	test_move_source_validation_and_hiding();
	test_state_xor_across_pairs();
	test_free_space_requires_completed_verification();
	test_uniform_tail_and_wrapped_padding();
	test_ownership_list_and_payload_bound();
	test_forward_crc_and_unfinished_commits();
	test_state_and_tail_witnesses();
	test_pointer_levels();
	test_order_and_attribute_maximum();
	return (0);
}
