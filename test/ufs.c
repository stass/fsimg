/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <sys/stat.h>

#include <dirent.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "freebsd/fs.h"
#include "ufs.h"
#include "ufs-gen.h"
#include "test.h"

/*
 * Pure UFS modules, with bytes built independently at the codec's offsets.
 * Each table row starts with the same valid geometry and changes only the
 * fields needed to reach its rule. Failures accumulate and name their case.
 * FSIMG_UFS_FIXTURES optionally names a directory of fixture-name/image.ufs
 * files produced by FreeBSD, never written here.
 * Run in a configured build: make -j16 test-ufs && ./test-ufs
 * The same target runs under ASan/UBSan when configure receives
 * CFLAGS='-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer'
 * LDFLAGS='-fsanitize=address,undefined'.
 */
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static unsigned checks, failures, fixtures, reader_cases;

static uint64_t generated_word(const unsigned char *, unsigned);
static unsigned char seed_byte(void *, size_t, uint64_t);
static void emit_seeds(const char *);

static void
expect(bool ok, const char *function, int line, const char *expression,
    const char *format, ...)
{
	va_list ap;

	checks++;
	if (ok)
		return;
	failures++;
	fprintf(stderr, "ufs.c:%d: %s: ", line, function);
	va_start(ap, format);
	vfprintf(stderr, format, ap);
	va_end(ap);
	fprintf(stderr, ": expected %s\n", expression);
}

#define EXPECT(ok, ...) \
	expect((ok), __func__, __LINE__, #ok, __VA_ARGS__)

static void
expect_status(fsimg_status_t got, fsimg_status_t want, const char *what,
    const char *phrase, const char *function, int line, const char *name)
{
	expect(got == want, function, line, "status matches", "%s: got %d, "
	    "wanted %d (%s)", name, got, want, what != NULL ? what : "no phrase");
	if (phrase != NULL)
		expect(what != NULL && strstr(what, phrase) != NULL, function,
		    line, "diagnostic names the rule", "%s: wanted '%s', got '%s'",
		    name, phrase, what != NULL ? what : "no phrase");
}

#define STATUS(got, want, what, phrase, name) \
	expect_status((got), (want), (what), (phrase), __func__, __LINE__, (name))

/* Offsets of fields used to build and perturb the stored superblock. */
enum {
	SB_SBLK = 8, SB_CBLK = 12, SB_IBLK = 16, SB_DBLK = 20,
	SB_CGOFF = 24, SB_CGMASK = 28, SB_NCG = 44,
	SB_BSIZE = 48, SB_FSIZE = 52, SB_FRAG = 56, SB_MINFREE = 60,
	SB_BMASK = 72, SB_FMASK = 76, SB_BSHIFT = 80, SB_FSHIFT = 84,
	SB_MAXCONTIG = 88, SB_FRAGSHIFT = 96, SB_FSBTODB = 100,
	SB_SBSIZE = 104, SB_NINDIR = 116, SB_INOPB = 120,
	SB_CSSIZE = 156, SB_CGSIZE = 160, SB_CPG = 180,
	SB_IPG = 184, SB_FPG = 188, SB_CLEAN = 209, SB_OLD_FLAGS = 211,
	SB_MAXBSIZE = 860, SB_METASPACE = 880, SB_ACTUAL = 992,
	SB_CLAIM = 1000, SB_NDIR = 1008, SB_NIFREE = 1024,
	SB_SIZE = 1080, SB_CSADDR = 1096, SB_CKHASH = 1304,
	SB_METACKHASH = 1308, SB_FLAGS = 1312, SB_CONTIGSUM = 1316,
	SB_SYMLINK = 1320, SB_INODEFMT = 1324, SB_MAXFILE = 1328,
	SB_QBMASK = 1336, SB_QFMASK = 1344, SB_NRPOS = 1360,
	SB_MAGIC = 1372,
	CG_MAGIC_OFFSET = 4, CG_INDEX = 12, CG_NDBLK = 20,
	CG_NDIR = 24, CG_NBFREE = 28, CG_NIFREE = 32, CG_NFFREE = 36,
	CG_BTOTOFF = 84, CG_BOFF = 88, CG_IUSEDOFF = 92,
	CG_FREEOFF = 96, CG_NEXTFREEOFF = 100, CG_CLUSTERSUMOFF = 104,
	CG_CLUSTEROFF = 108, CG_INITEDIBLK = 120
};

#define UFS1_SWAPPED_MAGIC UINT32_C(0x54190100)
#define UFS2_SWAPPED_MAGIC UINT32_C(0x19015419)
#define NETBSD_UFS2_MAGIC UINT32_C(0x19012038)
#define NETBSD_UFS2_SWAPPED_MAGIC UINT32_C(0x38200119)
#define UNFINISHED_NEWFS_MAGIC UINT32_C(0x19960408)

static void
put_le(unsigned char *p, uint64_t value, size_t width)
{
	for (size_t i = 0; i < width; i++)
		p[i] = (unsigned char)(value >> (8 * i));
}

/* A modern, two-group volume: 32 KiB blocks, 4 KiB fragments, 256 inodes. */
static void
super_build(unsigned char raw[UFS_SUPER_AREA_BYTES], unsigned version)
{
	uint32_t sblk = version == 2 ? 24 : 8;

	bzero(raw, UFS_SUPER_AREA_BYTES);
	put_le(raw + SB_SBLK, sblk, 4);
	put_le(raw + SB_CBLK, sblk + 8, 4);
	put_le(raw + SB_IBLK, sblk + 16, 4);
	put_le(raw + SB_DBLK, sblk + (version == 2 ? 32 : 24), 4);
	put_le(raw + SB_NCG, 2, 4);
	put_le(raw + SB_BSIZE, 32768, 4);
	put_le(raw + SB_FSIZE, 4096, 4);
	put_le(raw + SB_FRAG, 8, 4);
	put_le(raw + SB_BMASK, (uint32_t)-32768, 4);
	put_le(raw + SB_FMASK, (uint32_t)-4096, 4);
	put_le(raw + SB_BSHIFT, 15, 4);
	put_le(raw + SB_FSHIFT, 12, 4);
	put_le(raw + SB_MAXCONTIG, 1, 4);
	put_le(raw + SB_FRAGSHIFT, 3, 4);
	put_le(raw + SB_FSBTODB, 3, 4);
	put_le(raw + SB_SBSIZE, 1536, 4);
	put_le(raw + SB_NINDIR, version == 2 ? 4096 : 8192, 4);
	put_le(raw + SB_INOPB, version == 2 ? 128 : 256, 4);
	put_le(raw + SB_CSSIZE, 4096, 4);
	put_le(raw + SB_CGSIZE, 4096, 4);
	put_le(raw + SB_CPG, version == 1 ? 1 : 0, 4);
	put_le(raw + SB_IPG, 256, 4);
	put_le(raw + SB_FPG, 1024, 4);
	raw[SB_CLEAN] = 1;
	raw[SB_OLD_FLAGS] = FS_FLAGS_UPDATED;
	put_le(raw + SB_MAXBSIZE, 32768, 4);
	put_le(raw + SB_CLAIM, version == 2 ? 65536 : 8192, 8);
	put_le(raw + SB_SIZE, 2000, 8);
	put_le(raw + SB_CSADDR, sblk + (version == 2 ? 32 : 24), 8);
	put_le(raw + SB_SYMLINK, version == 2 ? 120 : 60, 4);
	put_le(raw + SB_INODEFMT, 2, 4);
	put_le(raw + SB_MAXFILE, UINT64_C(1) << 50, 8);
	put_le(raw + SB_QBMASK, 32767, 8);
	put_le(raw + SB_QFMASK, 4095, 8);
	put_le(raw + SB_NRPOS, 1, 4);
	/* Non-critical UFS1 geometry fields in their expected forms. */
	put_le(raw + 68, 60, 4);
	put_le(raw + 124, 8, 4);
	put_le(raw + 136, 1, 4);
	put_le(raw + 1356, 1, 4);
	put_le(raw + SB_MAGIC, version == 2 ? FS_UFS2_MAGIC : FS_UFS1_MAGIC, 4);
}

static fsimg_status_t
parse(const unsigned char *raw, size_t length, uint64_t location,
    struct fs *sb, ufs_features_t *features, const char **what)
{
	ufs_super_request_t req = {
		.bytes = raw, .length = length, .mode = UFS_SUPER_PRIMARY,
		.location = location
	};

	*what = NULL;
	return (ufs_super_parse(&req, sb, features, what));
}

static void
test_candidates(void)
{
	enum { NO_MAGIC, FLOPPY_HOME, PREFER_UFS1_HOME,
	    FIRST_CANDIDATE, FIRST_REFUSAL, SHORT_PREFIX, IGNORE_UFS2,
	    SWAPPED_CANDIDATE, NEGATIVE_CLAIM, ASSUMED_UFS2 };
	typedef struct magic_case {
		uint32_t magic;
		unsigned version;
		fsimg_status_t status;
		const char *phrase;
		bool swapped;
	} magic_case_t;
	static const magic_case_t magics[] = {
		{ FS_UFS2_MAGIC, 2, FSIMG_OK, NULL, false },
		{ FS_UFS1_MAGIC, 1, FSIMG_OK, NULL, false },
		{ UFS2_SWAPPED_MAGIC, 2, FSIMG_EUNSUPPORTED, "big-endian", true },
		{ UFS1_SWAPPED_MAGIC, 1, FSIMG_EUNSUPPORTED, "big-endian", true },
		{ NETBSD_UFS2_MAGIC, 2, FSIMG_EUNSUPPORTED, "NetBSD", false },
		{ NETBSD_UFS2_SWAPPED_MAGIC, 2, FSIMG_EUNSUPPORTED, "NetBSD", true },
		{ UNFINISHED_NEWFS_MAGIC, 0, FSIMG_ECORRUPT, "unfinished newfs", false }
	};
	static const size_t places[] = { 65536, 8192, 0 };
	unsigned char prefix[UFS_PROBE_BYTES];
	ufs_candidate_t c;
	char name[100];

	for (size_t m = 0; m < ARRAY_SIZE(magics); m++) {
		for (size_t p = 0; p < ARRAY_SIZE(places); p++) {
			const magic_case_t *row = &magics[m];
			size_t place = places[p];
			unsigned char *raw = prefix + place;
			bool home = row->version == 0 ||
			    (row->version == 2 ? place == 65536 : place != 65536);
			bool found;

			bzero(prefix, sizeof(prefix));
			snprintf(name, sizeof(name), "magic %08x at %zu",
			    row->magic, place);
			put_le(raw + SB_MAGIC, row->magic, 4);
			raw[SB_OLD_FLAGS] = FS_FLAGS_UPDATED;
			for (size_t i = 0; i < 8; i++)
				raw[SB_CLAIM + i] = (unsigned char)((uint64_t)place >>
				    (8 * (row->swapped ? 7 - i : i)));
			found = ufs_super_candidate(prefix, sizeof(prefix), &c);
			EXPECT(found == home, "%s: version's home", name);
			if (found) {
				STATUS(c.status, row->status, c.refusal,
				    row->phrase, name);
				EXPECT(c.location == place && c.claim == (int64_t)place &&
				    c.version == row->version, "%s: identity", name);
			}
			EXPECT(!ufs_super_candidate(prefix,
			    place + UFS_SUPER_BYTES - 1, &c),
			    "%s: short prefix skips location", name);
			/* A copy is skipped; without UPDATED the place supplies the claim. */
			bzero(raw + SB_CLAIM, 8);
			raw[SB_CLAIM] = 1;
			EXPECT(!ufs_super_candidate(prefix, sizeof(prefix), &c),
			    "%s: copy claims another place", name);
			raw[SB_OLD_FLAGS] = 0;
			EXPECT(ufs_super_candidate(prefix, sizeof(prefix), &c) == home,
			    "%s: old flags use place read", name);
		}
	}
	/* Each scenario builds its own prefix, including competing candidates. */
	for (unsigned scenario = 0; scenario <= ASSUMED_UFS2; scenario++) {
		bzero(prefix, sizeof(prefix));
		switch (scenario) {
		case NO_MAGIC:
			EXPECT(!ufs_super_candidate(prefix, sizeof(prefix), &c), "no magic");
			EXPECT(ufs_super_assumed_location(prefix, sizeof(prefix),
			    UFS_VERSION_1) == 8192, "assumed UFS1 defaults to 8192");
			break;
		case FLOPPY_HOME:
			put_le(prefix + SB_MAGIC, FS_UFS1_MAGIC, 4);
			EXPECT(ufs_super_assumed_location(prefix, sizeof(prefix),
			    UFS_VERSION_1) == 0, "assumed UFS1 finds floppy home");
			break;
		case PREFER_UFS1_HOME:
			put_le(prefix + SB_MAGIC, FS_UFS1_MAGIC, 4);
			put_le(prefix + 8192 + SB_MAGIC, FS_UFS1_MAGIC, 4);
			EXPECT(ufs_super_assumed_location(prefix, sizeof(prefix),
			    UFS_VERSION_1) == 8192, "assumed UFS1 prefers 8192");
			break;
		case FIRST_CANDIDATE:
			put_le(prefix + 8192 + SB_MAGIC, FS_UFS1_MAGIC, 4);
			put_le(prefix + 65536 + SB_MAGIC, FS_UFS2_MAGIC, 4);
			CHECK(ufs_super_candidate(prefix, sizeof(prefix), &c));
			EXPECT(c.location == 65536, "first standing candidate wins");
			break;
		case FIRST_REFUSAL:
			put_le(prefix + 8192 + SB_MAGIC, FS_UFS1_MAGIC, 4);
			put_le(prefix + 65536 + SB_MAGIC, UNFINISHED_NEWFS_MAGIC, 4);
			CHECK(ufs_super_candidate(prefix, sizeof(prefix), &c));
			EXPECT(c.location == 65536 && c.status == FSIMG_ECORRUPT,
			    "first standing refusal wins over valid UFS1");
			break;
		case SHORT_PREFIX:
			put_le(prefix + 8192 + SB_MAGIC, FS_UFS1_MAGIC, 4);
			put_le(prefix + 65536 + SB_MAGIC, FS_UFS2_MAGIC, 4);
			CHECK(ufs_super_candidate(prefix, UFS_PROBE_BYTES - 1, &c));
			EXPECT(c.location == 8192,
			    "short prefix skips high home and finds lower one");
			break;
		case IGNORE_UFS2:
			put_le(prefix + 8192 + SB_MAGIC, FS_UFS1_MAGIC, 4);
			put_le(prefix + 65536 + SB_MAGIC, FS_UFS2_MAGIC, 4);
			EXPECT(ufs_super_assumed_location(prefix, sizeof(prefix),
			    UFS_VERSION_1) == 8192, "assumed UFS1 ignores standing UFS2");
			break;
		case SWAPPED_CANDIDATE:
			put_le(prefix + SB_MAGIC, FS_UFS1_MAGIC, 4);
			put_le(prefix + 8192 + SB_MAGIC, UFS1_SWAPPED_MAGIC, 4);
			EXPECT(ufs_super_assumed_location(prefix, sizeof(prefix),
			    UFS_VERSION_1) == 8192,
			    "assumed UFS1 selects a byte-swapped standing candidate");
			break;
		case NEGATIVE_CLAIM:
			put_le(prefix + SB_MAGIC, FS_UFS1_MAGIC, 4);
			put_le(prefix + 8192 + SB_MAGIC, UFS1_SWAPPED_MAGIC, 4);
			prefix[8192 + SB_OLD_FLAGS] = FS_FLAGS_UPDATED;
			put_le(prefix + 8192 + SB_CLAIM, UINT64_MAX, 8);
			EXPECT(ufs_super_assumed_location(prefix, sizeof(prefix),
			    UFS_VERSION_1) == 0,
			    "assumed UFS1 skips a candidate with a negative claim");
			break;
		case ASSUMED_UFS2:
			EXPECT(ufs_super_assumed_location(prefix, 0, UFS_VERSION_2) ==
			    65536, "assumed UFS2 always uses 65536");
			break;
		}
	}
	for (unsigned swapped = 0; swapped < 2; swapped++) {
		put_le(prefix + UFS_APPLE_LABEL_OFFSET,
		    swapped ? 0x4c42414c : UFS_APPLE_LABEL_MAGIC, 4);
		EXPECT(ufs_super_apple_label(prefix, sizeof(prefix)),
		    "Apple label order %u", swapped);
		EXPECT(!ufs_super_apple_label(prefix, UFS_APPLE_LABEL_OFFSET + 3),
		    "short Apple label order %u", swapped);
	}
	bzero(prefix + UFS_APPLE_LABEL_OFFSET, 4);
	EXPECT(!ufs_super_apple_label(prefix, sizeof(prefix)), "absent Apple label");
}

/* A bitwise CRC oracle, independent of the core table-driven CRC code. */
static uint32_t
hash_oracle(const unsigned char *raw, size_t length, size_t field)
{
	uint32_t crc = UINT32_MAX;

	for (size_t i = 0; i < length; i++) {
		crc ^= (i >= field && i < field + 4 ? 0 : raw[i]);
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0x82f63b78) : 0);
	}
	return (crc);
}

static void
test_parse_refusals_and_hashes(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES], before[UFS_SUPER_AREA_BYTES];
	struct fs sb;
	ufs_features_t f, saved;
	fsimg_status_t status;
	const char *what;
	char name[80], flag[16];

	for (unsigned version = 1; version <= 2; version++) {
		super_build(raw, version);
		status = parse(raw, sizeof(raw), version == 2 ? 65536 : 8192, &sb, &f, &what);
		STATUS(status, FSIMG_OK, what, NULL, "valid superblock");
		EXPECT(f.version == (ufs_version_t)version && f.clean && f.findings == 0,
		    "valid version %u", version);
		memset(&f, 0xa5, sizeof(f));
		saved = f;
		status = parse(raw, UFS_SUPER_BYTES - 1, version == 2 ? 65536 : 8192, &sb, &f, &what);
		STATUS(status, FSIMG_ECORRUPT, what, "truncated", "short superblock");
		EXPECT(bcmp(&f, &saved, sizeof(f)) == 0,
		    "short parse leaves features untouched");
	}
	for (unsigned bit = 11; bit < 32; bit++) {
		super_build(raw, 2);
		put_le(raw + SB_FLAGS, UINT32_C(1) << bit, 4);
		snprintf(flag, sizeof(flag), "0x%08x", UINT32_C(1) << bit);
		snprintf(name, sizeof(name), "unknown flag %s", flag);
		status = parse(raw, sizeof(raw), 65536, &sb, &f, &what);
		STATUS(status, FSIMG_EUNSUPPORTED, what, flag, name);
	}
	for (unsigned fmt = 0; fmt < 4; fmt++) {
		if (fmt == 2)
			continue;
		super_build(raw, 1);
		put_le(raw + SB_INODEFMT, fmt, 4);
		status = parse(raw, sizeof(raw), 8192, &sb, &f, &what);
		STATUS(status, FSIMG_EUNSUPPORTED, what, "4.2BSD", "inode format");
	}
	for (unsigned byte = 0; byte < 2; byte++) {
		super_build(raw, 2);
		put_le(raw + SB_FLAGS, 0x100, 4);
		raw[UFS_SUPER_NETBSD_LOG_OFFSET + byte] = 1;
		status = parse(raw, sizeof(raw), 65536, &sb, &f, &what);
		STATUS(status, FSIMG_EUNSUPPORTED, what, "NetBSD write-ahead log",
		    "NetBSD log byte");
	}
	super_build(raw, 2);
	put_le(raw + SB_FLAGS, 0x200, 4);
	put_le(raw + UFS_SUPER_NETBSD_QUOTA_OFFSET, 0x100, 4);
	status = parse(raw, sizeof(raw), 65536, &sb, &f, &what);
	STATUS(status, FSIMG_EUNSUPPORTED, what, "NetBSD in-filesystem quotas",
	    "NetBSD quota word");
	for (unsigned clean = 0; clean <= 1; clean++) {
		super_build(raw, 2);
		raw[SB_CLEAN] = (unsigned char)clean;
		put_le(raw + SB_FLAGS, FS_GJOURNAL, 4);
		status = parse(raw, sizeof(raw), 65536, &sb, &f, &what);
		STATUS(status, FSIMG_EUNSUPPORTED, what, "gjournal", "gjournal state");
	}
	super_build(raw, 1);
	put_le(raw + SB_FLAGS, FS_METACKHASH, 4);
	put_le(raw + SB_METACKHASH, CK_INODE, 4);
	status = parse(raw, sizeof(raw), 8192, &sb, &f, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "inode check hash on UFS1", "UFS1 hash");
	put_le(raw + SB_FLAGS, 0, 4);
	put_le(raw + SB_METACKHASH, UINT32_MAX, 4);
	status = parse(raw, sizeof(raw), 8192, &sb, &f, &what);
	STATUS(status, FSIMG_OK, what, NULL, "disabled metackhash");
	EXPECT(f.ckhash == 0 && !f.ckhash_unknown, "disabled hash bits ignored");

	super_build(raw, 2);
	put_le(raw + SB_FLAGS, FS_METACKHASH, 4);
	put_le(raw + SB_METACKHASH, CK_SUPERBLOCK | CK_CYLGRP | 0x80, 4);
	put_le(raw + SB_CKHASH, hash_oracle(raw, 1536, SB_CKHASH), 4);
	bcopy(raw, before, sizeof(raw));
	status = parse(raw, sizeof(raw), 65536, &sb, &f, &what);
	STATUS(status, FSIMG_OK, what, NULL, "matching super hash");
	EXPECT(f.ckhash == (CK_SUPERBLOCK | CK_CYLGRP) && f.ckhash_unknown,
	    "known and unknown hash bits separated");
	EXPECT(bcmp(raw, before, sizeof(raw)) == 0, "parse never changes bytes");
	status = parse(raw, 1535, 65536, &sb, &f, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "truncated", "short hash span");
	raw[1535] ^= 1;
	status = parse(raw, sizeof(raw), 65536, &sb, &f, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "superblock check hash", "covered byte");
	raw[1535] ^= 1;
	raw[1536] ^= 1;
	raw[8191] ^= 1;
	status = parse(raw, sizeof(raw), 65536, &sb, &f, &what);
	STATUS(status, FSIMG_OK, what, NULL, "uncovered bytes");
}

static void
test_parse_modes_and_state(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	ufs_super_request_t req = { .bytes = raw, .length = sizeof(raw),
	    .location = 65536, .assumed = UFS_VERSION_2 };
	struct fs sb;
	ufs_features_t f;
	fsimg_status_t status;
	const char *what = NULL;

	for (unsigned clean = 0; clean <= 2; clean++) {
		for (unsigned flags = 0; flags < 16; flags++) {
			bool is_clean = clean == 1 && (flags & 5) == 0;

			super_build(raw, 2);
			raw[SB_CLEAN] = (unsigned char)clean;
			put_le(raw + SB_FLAGS, flags, 4);
			status = parse(raw, sizeof(raw), 65536, &sb, &f, &what);
			STATUS(status, FSIMG_OK, what, NULL, "clean/journal combination");
			EXPECT(f.clean == is_clean &&
			    f.journal == ((flags & 8) ? UFS_JOURNAL_SOFT_UPDATES :
			    UFS_JOURNAL_NONE) &&
			    f.journal_unreplayed == ((flags & 8) != 0 && !is_clean),
			    "clean byte %u flags %#x", clean, flags);
		}
	}
	for (unsigned version = 1; version <= 2; version++) {
		req.location = version == 2 ? 65536 : 8192;
		req.assumed = (ufs_version_t)version;
		for (unsigned failed = 0; failed < 4; failed++) {
			super_build(raw, version);
			if ((failed & 1) != 0)
				put_le(raw + SB_MAGIC, 0, 4);
			if ((failed & 2) != 0)
				put_le(raw + SB_CLAIM, 17, 8);
			req.mode = UFS_SUPER_ASSUMED;
			what = NULL;
			status = ufs_super_parse(&req, &sb, &f, &what);
			STATUS(status, FSIMG_OK, what, NULL, "assumed identity");
			EXPECT(f.assumed_magic_failed == ((failed & 1) != 0) &&
			    f.assumed_claim_failed == ((failed & 2) != 0),
			    "assumed UFS%u identity failure bits %u", version, failed);
		}
	}
}

static void
test_assumed_mode_validates_geometry(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	ufs_super_request_t req;
	struct fs sb;
	ufs_features_t f;
	fsimg_status_t status;
	const char *what;

	super_build(raw, 2);
	req = (ufs_super_request_t){ .bytes = raw, .length = sizeof(raw),
	    .location = 65536, .assumed = UFS_VERSION_2,
	    .mode = UFS_SUPER_ASSUMED };
	put_le(raw + SB_FSHIFT, UINT32_MAX, 4);
	what = NULL;
	status = ufs_super_parse(&req, &sb, &f, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "fs_fshift", "assumed still validates");
}

static void
test_apple_primary_refusal(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	ufs_super_request_t req;
	struct fs sb;
	ufs_features_t f;
	fsimg_status_t status;
	const char *what;

	super_build(raw, 1);
	req = (ufs_super_request_t){ .bytes = raw, .length = sizeof(raw),
	    .location = 8192, .mode = UFS_SUPER_PRIMARY, .apple_label = true };
	what = NULL;
	status = ufs_super_parse(&req, &sb, &f, &what);
	STATUS(status, FSIMG_EUNSUPPORTED, what, "Apple UFS", "Apple primary");
}

static void
test_old_ufs1_copy(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	ufs_super_request_t req;
	struct fs sb;
	ufs_features_t f;
	fsimg_status_t status;
	const char *what;

	super_build(raw, 1);
	req = (ufs_super_request_t){ .bytes = raw, .length = sizeof(raw),
	    .location = 1000000, .mode = UFS_SUPER_COPY,
	    .primary_claim = 8192, .apple_label = true };
	put_le(raw + SB_ACTUAL, 1000000, 8);
	put_le(raw + SB_FLAGS, 0x80000040, 4);
	put_le(raw + SB_INODEFMT, 0, 4);
	raw[SB_OLD_FLAGS] = 0;
	put_le(raw + SB_CLAIM, 17, 8);
	what = NULL;
	status = ufs_super_parse(&req, &sb, &f, &what);
	STATUS(status, FSIMG_OK, what, NULL, "old UFS1 copy");
	EXPECT(sb.fs_sblockloc == 8192, "old copy uses primary claim");
}

static void
test_ufs2_copy_skips_refusals(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	ufs_super_request_t req;
	struct fs sb;
	ufs_features_t f;
	fsimg_status_t status;
	const char *what;

	super_build(raw, 2);
	req = (ufs_super_request_t){ .bytes = raw, .length = sizeof(raw),
	    .location = 1000000, .mode = UFS_SUPER_COPY,
	    .primary_claim = 65536, .apple_label = true };
	put_le(raw + SB_ACTUAL, 1000000, 8);
	put_le(raw + SB_FLAGS, 0x80000140, 4);
	raw[UFS_SUPER_NETBSD_LOG_OFFSET] = 1;
	what = NULL;
	status = ufs_super_parse(&req, &sb, &f, &what);
	STATUS(status, FSIMG_OK, what, NULL, "UFS2 copy skips refusals");
}

static void
test_copy_validates_claim(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	ufs_super_request_t req;
	struct fs sb;
	ufs_features_t f;
	fsimg_status_t status;
	const char *what;

	super_build(raw, 2);
	req = (ufs_super_request_t){ .bytes = raw, .length = sizeof(raw),
	    .location = 1000000, .mode = UFS_SUPER_COPY,
	    .primary_claim = 65536 };
	put_le(raw + SB_CLAIM, 8192, 8);
	what = NULL;
	status = ufs_super_parse(&req, &sb, &f, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "fs_sblockloc", "copy validates claim");
}

static void
test_copy_checks_hash(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	ufs_super_request_t req;
	struct fs sb;
	ufs_features_t f;
	fsimg_status_t status;
	const char *what;

	super_build(raw, 2);
	req = (ufs_super_request_t){ .bytes = raw, .length = sizeof(raw),
	    .location = 1000000, .mode = UFS_SUPER_COPY,
	    .primary_claim = 65536 };
	put_le(raw + SB_FLAGS, FS_METACKHASH, 4);
	put_le(raw + SB_METACKHASH, CK_SUPERBLOCK, 4);
	what = NULL;
	status = ufs_super_parse(&req, &sb, &f, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "check hash", "copy checks own hash");
}

/* Each patch writes stored bits, including two's-complement negative values. */
typedef struct patch {
	unsigned offset;
	unsigned width;
	uint64_t value;
} patch_t;

typedef struct validation_case {
	const char *name;
	const char *phrase;
	unsigned version;
	patch_t patches[4];
} validation_case_t;

#define P(field, value) { SB_##field, 4, (uint64_t)(value) }
#define Q(field, value) { SB_##field, 8, (uint64_t)(value) }

static void
test_validation_fatal_checks(void)
{
	static const validation_case_t cases[] = {
		{ "bad magic", "fs_magic", 2, { P(MAGIC, 0) } },
		{ "UFS2 actual place", "fs_sblockactualloc", 2, { Q(ACTUAL, 1) } },
		{ "UFS2 claim", "fs_sblockloc", 2, { Q(CLAIM, 0) } },
		{ "UFS2 symlink", "fs_maxsymlinklen", 2, { P(SYMLINK, 60) } },
		{ "UFS2 indirect count", "fs_nindir", 2, { P(NINDIR, 1) } },
		{ "UFS2 inode count", "fs_inopb", 2, { P(INOPB, 1) } },
		{ "UFS1 actual place", "fs_sblockactualloc", 1, { Q(ACTUAL, 8193) } },
		{ "UFS1 negative claim", "fs_sblockloc <", 1, { Q(CLAIM, -1) } },
		{ "UFS1 high claim", "fs_sblockloc >", 1, { Q(CLAIM, 8193) } },
		{ "UFS1 indirect count", "fs_nindir", 1, { P(NINDIR, 1) } },
		{ "UFS1 inode count", "fs_inopb", 1, { P(INOPB, 1) } },
		{ "UFS1 symlink", "fs_maxsymlinklen", 1, { P(SYMLINK, 120) } },
		{ "UFS1 rotational positions", "fs_old_nrpos", 1, { P(NRPOS, 8) } },
		/* Match version-specific divisors to reach the size checks. */
		{ "block too small", "fs_bsize <", 2,
		    { P(BSIZE, 2048), P(NINDIR, 256), P(INOPB, 8) } },
		{ "block too large", "fs_bsize >", 2,
		    { P(BSIZE, 131072), P(NINDIR, 16384), P(INOPB, 512) } },
		{ "block not power of two", "powerof2(fs->fs_bsize)", 2,
		    { P(BSIZE, 32769) } },
		{ "zero fragments", "fs_frag <", 2, { P(FRAG, 0) } },
		{ "too many fragments", "fs_frag >", 2, { P(FRAG, 9) } },
		{ "fragment too small", "fs_fsize <", 2, { P(FSIZE, 511) } },
		{ "size product", "fs_fsize *", 2, { P(FSIZE, 8192) } },
		{ "hostile size product", "fs_fsize *", 2, { P(FSIZE, INT32_MAX) } },
		{ "block shift", "fs_bshift", 2, { P(BSHIFT, 63) } },
		{ "negative fragment shift with valid sizes", "fs_fshift", 2,
		    { P(FSHIFT, -1) } },
		{ "fragment count shift", "fs_fragshift", 2, { P(FRAGSHIFT, 32) } },
		{ "sector shift", "fs_fsbtodb", 2, { P(FSBTODB, -1) } },
		{ "block mask", "fs_bmask", 2, { P(BMASK, 0) } },
		{ "fragment mask", "fs_fmask", 2, { P(FMASK, 0) } },
		{ "wide block mask", "fs_qbmask", 2, { Q(QBMASK, 0) } },
		{ "wide fragment mask", "fs_qfmask", 2, { Q(QFMASK, 0) } },
		{ "small group", "fs_fpg <", 2, { P(FPG, 23) } },
		{ "no groups", "fs_ncg <", 2, { P(NCG, 0) } },
		{ "few inodes", "fs_ipg <", 2, { P(IPG, 127) } },
		{ "inode domain overflow", "fs_ipg *", 2, { P(NCG, UINT32_MAX) } },
		{ "negative free inodes", "cs_nifree <", 2, { Q(NIFREE, -1) } },
		{ "excess free inodes", "cs_nifree >", 2, { Q(NIFREE, 513) } },
		{ "negative directories", "cs_ndir <", 2, { Q(NDIR, -1) } },
		{ "directories exceed used inodes", "cs_ndir >", 2,
		    { Q(NDIR, 2), Q(NIFREE, 511) } },
		{ "super span too large", "fs_sbsize >", 2, { P(SBSIZE, 8193) } },
		{ "super span too small", "fs_sbsize <", 2, { P(SBSIZE, 1375) } },
		{ "cluster smaller than block", "fs_maxbsize <", 2,
		    { P(MAXBSIZE, 16384) } },
		{ "cluster not power of two", "powerof2(fs->fs_maxbsize)", 2,
		    { P(MAXBSIZE, 32769) } },
		{ "cluster too large", "fs_maxbsize >", 2, { P(MAXBSIZE, 1048576) } },
		{ "negative stagger", "fs_old_cgoffset <", 1, { P(CGOFF, -1) } },
		{ "negative stagger mask complement", "~fs->fs_old_cgmask <", 1,
		    { P(CGOFF, 1), P(CGMASK, 0) } },
		{ "stagger product exceeds group", "fs_old_cgoffset *", 1,
		    { P(CGOFF, INT32_MAX), P(CGMASK, INT32_MIN) } },
		{ "negative cylinders", "fs_old_cpg <", 1, { P(CPG, -1) } },
		{ "huge cylinder tables", "CGSIZE", 1, { P(CPG, INT32_MAX) } },
		{ "maps exceed block", "CGSIZE", 2, { P(FPG, INT32_MAX) } },
		{ "unaligned super span", "fs_sbsize %", 2, { P(SBSIZE, 1537) } },
		{ "partial inode block", "fs_ipg %", 2, { P(IPG, 257) } },
		{ "super group offset", "fs_sblkno", 2, { P(SBLK, 25) } },
		{ "header group offset", "fs_cblkno", 2, { P(CBLK, 33) } },
		{ "inode group offset", "fs_iblkno", 2, { P(IBLK, 41) } },
		{ "data group offset", "fs_dblkno", 2, { P(DBLK, 57) } },
		{ "header too large", "fs_cgsize >", 2, { P(CGSIZE, 32769) } },
		{ "header too small", "fs_cgsize <", 2, { P(CGSIZE, 4095) } },
		{ "header unaligned", "fs_cgsize %", 2, { P(CGSIZE, 4097) } },
		{ "volume too small", "fs_size <", 2, { Q(SIZE, 63) } },
		{ "last group absent", "fs_size <=", 2, { Q(SIZE, 1024) } },
		{ "volume exceeds groups", "fs_size >", 2, { Q(SIZE, 2049) } },
		{ "negative summary", "fs_csaddr < 0", 2, { Q(CSADDR, -1) } },
		{ "summary size", "fs_cssize !=", 2, { P(CSSIZE, 8192) } },
		{ "summary beyond volume", "fs_csaddr >", 2,
		    { Q(CSADDR, INT64_MAX) } },
		{ "summary in metadata", "fs_csaddr < cgdmin", 2, { Q(CSADDR, 32) } },
		{ "summary ends in next group", "dtog", 2, { Q(CSADDR, 1023) } },
		{ "zero maxcontig with summary", "fs_maxcontig == 0", 2,
		    { P(MAXCONTIG, 0), P(CONTIGSUM, 1) } },
		{ "maxcontig and summary disagree", "fs_maxcontig > 1", 2,
		    { P(MAXCONTIG, 2), P(CONTIGSUM, 1) } }
	};
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	struct fs sb;
	fsimg_status_t status;
	uint32_t findings;
	const char *what;

	/*
	 * Three redundant predicates cannot fail independently: bsize < rounded
	 * super bytes follows bsize < MINBSIZE; powerof2(fsize) follows the
	 * proved power-of-two bsize and exact fsize*frag; and frag != numfrags
	 * follows the proved product and fshift. Their earlier guards are above.
	 */
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		const validation_case_t *c = &cases[i];

		super_build(raw, c->version);
		for (size_t p = 0; p < ARRAY_SIZE(c->patches); p++) {
			const patch_t *patch = &c->patches[p];

			if (patch->width != 0)
				put_le(raw + patch->offset, patch->value, patch->width);
		}
		ufs_super_decode(raw, &sb);
		what = NULL;
		status = fsimg_ufs_validate_sblock(&sb, UFS_SUPER_PRIMARY,
		    &findings, &what);
		STATUS(status, FSIMG_ECORRUPT, what, c->phrase, c->name);
	}
}

static void
test_validation_warning_replacements(void)
{
	typedef struct warning_case {
		const char *name;
		unsigned version;
		unsigned offset;
		unsigned width;
		uint64_t value;
		uint64_t replacement;
		uint32_t finding;
	} warning_case_t;
	static const warning_case_t cases[] = {
		{ "inodefmt", 1, SB_INODEFMT, 4, 0, 2,
		    UFS_FINDING_OLD_INODEFMT },
		{ "rotdelay", 1, 64, 4, 1, 0, UFS_FINDING_OLD_ROTDELAY },
		{ "rps", 1, 68, 4, 1, 60, UFS_FINDING_OLD_RPS },
		{ "nspf", 1, 124, 4, 1, 8, UFS_FINDING_OLD_NSPF },
		{ "interleave", 1, 136, 4, 0, 1, UFS_FINDING_OLD_INTERLEAVE },
		{ "trackskew", 1, 140, 4, 1, 0, UFS_FINDING_OLD_TRACKSKEW },
		{ "cpc", 1, 856, 4, 1, 0, UFS_FINDING_OLD_CPC },
		{ "postblformat", 1, 1356, 4, 0, 1, UFS_FINDING_OLD_POSTBLFORMAT },
		{ "nsect", 1, 168, 4, 1, 0, UFS_FINDING_OLD_NSECT },
		{ "npsect", 1, 132, 4, 1, 0, UFS_FINDING_OLD_NPSECT },
		{ "negative metaspace", 1, SB_METASPACE, 8, UINT64_MAX, 0,
		    UFS_FINDING_METASPACE },
		{ "large metaspace", 1, SB_METASPACE, 8, 513, 512,
		    UFS_FINDING_METASPACE },
		{ "minfree", 1, SB_MINFREE, 4, 100, 99,
		    UFS_FINDING_MINFREE },
		{ "maxfilesize", 1, SB_MAXFILE, 8, UINT64_MAX,
		    UINT64_C(32768) * (12 + 8192 + UINT64_C(8192) * 8192 +
		    UINT64_C(8192) * 8192 * 8192) - 1, UFS_FINDING_MAXFILESIZE },
		{ "negative maxcontig", 1, SB_MAXCONTIG, 4, UINT32_MAX, 0,
		    UFS_FINDING_MAXCONTIG },
		{ "large maxcontig", 1, SB_MAXCONTIG, 4, 257, 256,
		    UFS_FINDING_MAXCONTIG },
		{ "UFS2 negative metaspace", 2, SB_METASPACE, 8, UINT64_MAX, 0,
		    UFS_FINDING_METASPACE },
		{ "UFS2 large metaspace", 2, SB_METASPACE, 8, 513, 512,
		    UFS_FINDING_METASPACE },
		{ "UFS2 minfree", 2, SB_MINFREE, 4, 100, 99,
		    UFS_FINDING_MINFREE },
		{ "UFS2 maxfilesize", 2, SB_MAXFILE, 8, UINT64_MAX,
		    UINT64_C(32768) * (12 + 4096 + UINT64_C(4096) * 4096 +
		    UINT64_C(4096) * 4096 * 4096) - 1, UFS_FINDING_MAXFILESIZE },
		{ "UFS2 negative maxcontig", 2, SB_MAXCONTIG, 4, UINT32_MAX, 0,
		    UFS_FINDING_MAXCONTIG },
		{ "UFS2 large maxcontig", 2, SB_MAXCONTIG, 4, 257, 256,
		    UFS_FINDING_MAXCONTIG }
	};
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	struct fs sb, expected;
	fsimg_status_t status;
	uint32_t findings;
	const char *what;

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		const warning_case_t *c = &cases[i];

		super_build(raw, c->version);
		/* A corrected maxcontig of 256 requires a 16-entry summary. */
		if (c->offset == SB_MAXCONTIG && c->value == 257)
			put_le(raw + SB_CONTIGSUM, 16, 4);
		put_le(raw + c->offset, c->replacement, c->width);
		ufs_super_decode(raw, &expected);
		put_le(raw + c->offset, c->value, c->width);
		ufs_super_decode(raw, &sb);
		what = NULL;
		status = fsimg_ufs_validate_sblock(&sb, UFS_SUPER_PRIMARY,
		    &findings, &what);
		STATUS(status, FSIMG_OK, what, NULL, c->name);
		EXPECT(findings == c->finding, "%s: exact finding bit %#x, got %#x",
		    c->name, c->finding, findings);
		EXPECT(bcmp(&sb, &expected, sizeof(sb)) == 0,
		    "%s: only the named field is replaced", c->name);
	}
}

static void
test_oldfscompat(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	struct fs sb;

	super_build(raw, 1);
	ufs_super_decode(raw, &sb);
	sb.fs_old_flags = FS_SUJ;
	sb.fs_flags = FS_GJOURNAL;
	sb.fs_maxbsize = 0;
	sb.fs_old_time = -123;
	sb.fs_old_size = 1000;
	sb.fs_old_dsize = 900;
	sb.fs_old_csaddr = 32;
	sb.fs_old_cstotal.cs_ndir = 3;
	sb.fs_old_cstotal.cs_nbfree = 4;
	sb.fs_old_cstotal.cs_nifree = 5;
	sb.fs_old_cstotal.cs_nffree = 6;
	sb.fs_maxfilesize = UINT64_MAX;
	fsimg_ufs_oldfscompat_read(&sb, 8192);
	EXPECT(sb.fs_flags == FS_SUJ && sb.fs_old_flags == (FS_SUJ | 0x80) &&
	    sb.fs_sblockloc == 8192, "old flags and claim promoted");
	EXPECT(sb.fs_maxbsize == 32768 && sb.fs_time == -123 &&
	    sb.fs_size == 1000 && sb.fs_dsize == 900 && sb.fs_csaddr == 32,
	    "UFS1 narrow sizes, time and summary promoted");
	EXPECT(sb.fs_cstotal.cs_ndir == 3 && sb.fs_cstotal.cs_nbfree == 4 &&
	    sb.fs_cstotal.cs_nifree == 5 && sb.fs_cstotal.cs_nffree == 6,
	    "UFS1 narrow totals promoted");
	EXPECT(sb.fs_save_maxfilesize == UINT64_MAX &&
	    sb.fs_maxfilesize == UINT64_C(0x80000000) * 32768 - 1,
	    "UFS1 compatibility cap preserves stored limit");
	EXPECT(sb.fs_avgfilesize == 16384 && sb.fs_avgfpdir == 64,
	    "zero allocation preferences get defaults");
	sb.fs_old_inodefmt = 0;
	sb.fs_qbmask = sb.fs_qfmask = 0;
	sb.fs_avgfilesize = UINT32_MAX;
	sb.fs_avgfpdir = 7;
	fsimg_ufs_oldfscompat_read(&sb, 0);
	EXPECT(sb.fs_maxfilesize == INT32_MAX && sb.fs_qbmask == 32767 &&
	    sb.fs_qfmask == 4095, "old inode format sets limit and masks");
	EXPECT(sb.fs_avgfilesize == UINT32_MAX && sb.fs_avgfpdir == 7 &&
	    sb.fs_sblockloc == 8192, "updated claim and nonzero preferences kept");
	super_build(raw, 2);
	ufs_super_decode(raw, &sb);
	sb.fs_old_size = 1;
	fsimg_ufs_oldfscompat_read(&sb, 0);
	EXPECT(sb.fs_size == 2000 && sb.fs_sblockloc == 65536,
	    "UFS2 keeps wide fields and updated claim");
}

static void
test_geometry_and_addresses(void)
{
	typedef struct run_case {
		const char *name;
		int64_t addr;
		uint32_t frags;
		fsimg_status_t status;
	} run_case_t;
	static const run_case_t runs[] = {
		{ "boot area is accepted by chkrange", 1, 1, FSIMG_OK },
		{ "ends at superblock", 16, 8, FSIMG_OK },
		{ "data start", 56, 8, FSIMG_OK },
		{ "later group before superblock", 1024, 8, FSIMG_OK },
		{ "last fragment", 1999, 1, FSIMG_OK },
		{ "hole", 0, 1, FSIMG_ECORRUPT },
		{ "negative address", -1, 1, FSIMG_ECORRUPT },
		{ "empty run", 56, 0, FSIMG_ECORRUPT },
		{ "too many fragments", 56, 9, FSIMG_ECORRUPT },
		{ "count exceeds int", 56, UINT32_MAX, FSIMG_ECORRUPT },
		{ "crosses block", 63, 2, FSIMG_ECORRUPT },
		{ "superblock metadata", 24, 1, FSIMG_ECORRUPT },
		{ "inode metadata", 40, 8, FSIMG_ECORRUPT },
		{ "past volume", 2000, 1, FSIMG_ECORRUPT },
		{ "run exceeds volume", 1999, 2, FSIMG_ECORRUPT },
		{ "near signed address limit", INT64_MAX - 7, 1, FSIMG_ECORRUPT },
		{ "address plus fragments overflow", INT64_MAX, 1, FSIMG_ECORRUPT }
	};
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	struct fs sb;
	ufs_geometry_t g;
	ufs_run_t run;
	uint64_t off, first, count;
	fsimg_status_t status;
	const char *what = NULL;

	super_build(raw, 2);
	ufs_super_decode(raw, &sb);
	CHECK(ufs_geometry_init(&g, &sb, &what) == FSIMG_OK);
	EXPECT(g.volume_bytes == UINT64_C(2000) * 4096 && g.inodes == 512 &&
	    g.inode_size == 256 && g.nindir == 4096, "derived UFS2 geometry");
	EXPECT(ufs_group_base(&g, 1) == 1024 &&
	    ufs_group_sblock(&g, 1) == 1048 &&
	    ufs_group_header(&g, 1) == 1056 &&
	    ufs_group_inodes(&g, 1) == 1064 &&
	    ufs_group_data(&g, 1) == 1080, "32 KiB/4 KiB UFS2 group addresses");
	EXPECT(ufs_group_frags(&g, 0) == 1024 && ufs_group_frags(&g, 1) == 976,
	    "full first group and last group remainder");
	ufs_summary_range(&g, &first, &count);
	EXPECT(first == 56 && count == 1, "summary fragment range");
	sb.fs_csaddr = 1080;
	sb.fs_cssize = 4097;
	ufs_summary_range(&g, &first, &count);
	EXPECT(first == 1080 && count == 2, "summary may move and rounds up");
	EXPECT(ufs_frag_offset(&g, UINT64_MAX / 4096, &off) &&
	    off == (UINT64_MAX / 4096) * 4096, "largest fragment byte offset");
	EXPECT(!ufs_frag_offset(&g, UINT64_MAX / 4096 + 1, &off),
	    "fragment offset overflow");
	EXPECT(ufs_lblk_offset(&g, UINT64_MAX >> 15, &off) &&
	    off == (UINT64_MAX >> 15) << 15, "largest logical byte offset");
	EXPECT(!ufs_lblk_offset(&g, (UINT64_MAX >> 15) + 1, &off),
	    "logical block offset overflow");
	EXPECT(ufs_lblk_of(&g, 32767) == 0 && ufs_lblk_of(&g, 32768) == 1,
	    "logical byte to block boundary");
	for (uint64_t ino = 0; ino <= 2; ino++) {
		what = NULL;
		status = ufs_inode_locate(&g, ino, &off, &what);
		STATUS(status, ino == 2 ? FSIMG_OK : FSIMG_ECORRUPT, what,
		    ino == 2 ? NULL : "inode number", "reserved inode boundary");
		if (ino == 2)
			EXPECT(off == UINT64_C(40) * 4096 + 512, "root inode address");
	}
	what = NULL;
	status = ufs_inode_locate(&g, UINT64_MAX, &off, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "inode number", "hostile inode number");
	what = NULL;
	status = ufs_inode_locate(&g, g.inodes, &off, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "inode number", "past inode table");
	what = NULL;
	status = ufs_inode_locate(&g, 511, &off, &what);
	STATUS(status, FSIMG_OK, what, NULL, "last inode");
	EXPECT(off == UINT64_C(1064) * 4096 + 255 * 256,
	    "last inode crosses inode blocks correctly");
	EXPECT(ufs_inode_group(&g, 255) == 0 && ufs_inode_group(&g, 256) == 1 &&
	    ufs_inode_index(&g, 255) == 255 && ufs_inode_index(&g, 256) == 0,
	    "inode group/index boundary");

	for (size_t i = 0; i < ARRAY_SIZE(runs); i++) {
		what = NULL;
		status = ufs_run_check(&g, runs[i].addr, runs[i].frags, &run, &what);
		STATUS(status, runs[i].status, what,
		    runs[i].status == FSIMG_OK ? NULL : "fragment run", runs[i].name);
		if (status == FSIMG_OK)
			EXPECT(run.addr == (uint64_t)runs[i].addr &&
			    run.frags == runs[i].frags, "%s: proved run", runs[i].name);
	}
	EXPECT(ufs_block_frags(&g, 0, 0) == 0, "empty inode needs no fragments");
	EXPECT(ufs_block_frags(&g, 11 * 32768 + 4097, 11) == 2,
	    "direct block 11 has a fragment tail");
	EXPECT(ufs_block_frags(&g, 12 * 32768 + 1, 12) == 8,
	    "indirect block 12 has a whole block tail");
	EXPECT(ufs_block_frags(&g, 12 * 32768, 11) == 8,
	    "exact multiple has a whole final direct block");
	EXPECT(ufs_block_frags(&g, 32769, 0) == 8 &&
	    ufs_block_frags(&g, 32769, 1) == 1, "only last direct block is partial");
	EXPECT(ufs_block_frags(&g, INT64_MAX, 0) == 8, "largest signed size");
	EXPECT(ufs_block_frags(&g, (uint64_t)INT64_MAX + 1, 0) == 8,
	    "size beyond signed limit");
	EXPECT(ufs_block_frags(&g, UINT64_MAX, 0) == 8, "hostile size fallback");

}

static void
test_geometry_volume_overflow(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	struct fs sb;
	ufs_geometry_t g, saved;
	fsimg_status_t status;
	const char *what = NULL;

	super_build(raw, 2);
	ufs_super_decode(raw, &sb);
	memset(&g, 0xa5, sizeof(g));
	saved = g;
	sb.fs_size = INT64_MAX;
	what = NULL;
	status = ufs_geometry_init(&g, &sb, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "fs_size * fs_fsize", "volume overflow");
	EXPECT(bcmp(&g, &saved, sizeof(g)) == 0, "failed geometry leaves output");
}

static void
test_ufs1_limit_and_stagger(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	struct fs sb;
	ufs_geometry_t g;
	const char *what = NULL;

	super_build(raw, 1);
	ufs_super_decode(raw, &sb);
	sb.fs_maxfilesize = UINT64_MAX;
	sb.fs_old_cgoffset = 8;
	sb.fs_old_cgmask = -2;
	CHECK(ufs_geometry_init(&g, &sb, &what) == FSIMG_OK);
	EXPECT(g.max_file_size == UINT64_C(0x40000000) * 32768 - 1,
	    "UFS1 cap is stricter than compatibility cap and pointer tree");
	EXPECT(ufs_group_base(&g, 1) == 1024 &&
	    ufs_group_sblock(&g, 1) == 1040 &&
	    ufs_group_header(&g, 1) == 1048 &&
	    ufs_group_inodes(&g, 1) == 1056 &&
	    ufs_group_data(&g, 1) == 1064, "UFS1 nonzero stagger");
}

static void
test_geometry_stored_file_limit(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	struct fs sb;
	ufs_geometry_t g;
	const char *what = NULL;

	super_build(raw, 1);
	ufs_super_decode(raw, &sb);
	sb.fs_maxfilesize = 12345;
	CHECK(ufs_geometry_init(&g, &sb, &what) == FSIMG_OK);
	EXPECT(g.max_file_size == 12345, "smaller stored limit retained");
}

static void
test_geometry_signed_file_limit(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	struct fs sb;
	ufs_geometry_t g;
	const char *what = NULL;

	super_build(raw, 2);
	ufs_super_decode(raw, &sb);
	sb.fs_maxfilesize = UINT64_MAX;
	CHECK(ufs_geometry_init(&g, &sb, &what) == FSIMG_OK);
	EXPECT(g.max_file_size == INT64_MAX, "UFS2 limit never sets bit 63");
}

static void
group_build(unsigned char *raw, const ufs_geometry_t *g, unsigned index)
{
	const ufs_cg_layout_t *l = &g->cg;

	bzero(raw, g->cgsize);
	put_le(raw + CG_MAGIC_OFFSET, CG_MAGIC, 4);
	put_le(raw + CG_INDEX, index, 4);
	put_le(raw + CG_NDBLK, ufs_group_frags(g, index), 4);
	put_le(raw + CG_NDIR, 3, 4);
	put_le(raw + CG_NBFREE, 4, 4);
	put_le(raw + CG_NIFREE, 5, 4);
	put_le(raw + CG_NFFREE, 6, 4);
	put_le(raw + CG_BTOTOFF, l->btotoff, 4);
	put_le(raw + CG_BOFF, l->boff, 4);
	put_le(raw + CG_IUSEDOFF, l->iusedoff, 4);
	put_le(raw + CG_FREEOFF, l->freeoff, 4);
	put_le(raw + CG_NEXTFREEOFF, l->nextfreeoff, 4);
	put_le(raw + CG_CLUSTERSUMOFF, l->clustersumoff, 4);
	put_le(raw + CG_CLUSTEROFF, l->clusteroff, 4);
	put_le(raw + CG_INITEDIBLK, 128, 4);
}

static void
test_group_layout(void)
{
	static const int32_t cylinders[] = { -1, 0, 1025, 1, 9, 80, INT32_MAX };
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	struct fs sb;
	struct cg cg;
	ufs_cg_layout_t layout;
	fsimg_status_t status;
	const char *what = NULL;

	for (unsigned version = 1; version <= 2; version++) {
		super_build(raw, version);
		ufs_super_decode(raw, &sb);
		for (size_t i = 0; i < ARRAY_SIZE(cylinders); i++) {
			bool valid = version == 2 ||
			    (cylinders[i] >= 1 && cylinders[i] <= 1024);

			sb.fs_old_cpg = cylinders[i];
			what = NULL;
			status = ufs_group_layout(&sb, &layout, &what);
			STATUS(status, valid ? FSIMG_OK : FSIMG_ECORRUPT, what,
			    valid ? NULL : "fs_old_cpg", "cylinder table bounds");
			if (!valid)
				continue;
			what = NULL;
			CHECK(fsimg_ufs_cg_offsets(&sb, &cg, &what) == FSIMG_OK);
			EXPECT(layout.iusedoff == (version == 2 ? 168u :
			    168u + 6u * (uint32_t)cylinders[i]),
			    "version %u cylinders %d inode-map offset", version,
			    cylinders[i]);
			EXPECT(layout.btotoff == (version == 2 ? 0u : 168u) &&
			    layout.boff == (version == 2 ? 0u :
			    168u + 4u * (uint32_t)cylinders[i]) &&
			    layout.freeoff == layout.iusedoff + 32 &&
			    layout.nextfreeoff == layout.freeoff + 128 &&
			    cg.cg_iusedoff == layout.iusedoff &&
			    cg.cg_nextfreeoff == layout.nextfreeoff,
			    "version %u cylinders %d consecutive maps", version,
			    cylinders[i]);
		}
	}
	super_build(raw, 2);
	ufs_super_decode(raw, &sb);
	for (int summary = -1; summary <= 4; summary++) {
		sb.fs_contigsumsize = summary;
		what = NULL;
		CHECK(ufs_group_layout(&sb, &layout, &what) == FSIMG_OK);
		if (summary <= 0) {
			EXPECT(layout.clustersumoff == 0 && layout.clusteroff == 0 &&
			    layout.nextfreeoff == 328, "summary %d absent", summary);
		} else {
			EXPECT(layout.clustersumoff == 324 &&
			    layout.clusteroff == 328u + 4u * (unsigned)summary &&
			    layout.nextfreeoff == layout.clusteroff + 16,
			    "summary %d aligned and counted entries follow maps", summary);
		}
	}
	sb.fs_cgsize = (int32_t)layout.nextfreeoff - 1;
	what = NULL;
	status = ufs_group_layout(&sb, &layout, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "cg_nextfreeoff", "maps exceed header");
}

static void
test_group_check(void)
{
	typedef struct group_case {
		const char *name;
		unsigned offset;
		uint32_t value;
		const char *phrase;
	} group_case_t;
	static const group_case_t cases[] = {
		{ "bad magic", CG_MAGIC_OFFSET, 0, "magic" },
		{ "wrong group", CG_INDEX, 1, "number" },
		{ "fragment count", CG_NDBLK, 1023, "fragment count" },
		{ "btotoff", CG_BTOTOFF, 1, "map offsets" },
		{ "boff", CG_BOFF, 1, "map offsets" },
		{ "iusedoff", CG_IUSEDOFF, 169, "map offsets" },
		{ "freeoff", CG_FREEOFF, 201, "map offsets" },
		{ "nextfreeoff", CG_NEXTFREEOFF, 329, "map offsets" },
		{ "clustersumoff", CG_CLUSTERSUMOFF, 1, "map offsets" },
		{ "clusteroff", CG_CLUSTEROFF, 1, "map offsets" },
		{ "too many initialized inodes", CG_INITEDIBLK, 257, "initialized inodes" }
	};
	unsigned char super[UFS_SUPER_AREA_BYTES], raw[4096];
	struct fs sb;
	ufs_geometry_t g;
	ufs_group_t group, saved;
	fsimg_status_t status;
	const char *what = NULL;

	super_build(super, 2);
	ufs_super_decode(super, &sb);
	CHECK(ufs_geometry_init(&g, &sb, &what) == FSIMG_OK);
	for (unsigned c = 0; c < 2; c++) {
		group_build(raw, &g, c);
		put_le(raw + UFS_CG_CKHASH_OFFSET,
		    hash_oracle(raw, sizeof(raw), UFS_CG_CKHASH_OFFSET), 4);
		what = NULL;
		status = ufs_group_check(&g, c, raw, sizeof(raw), CK_CYLGRP,
		    &group, &what);
		STATUS(status, FSIMG_OK, what, NULL, "valid full/short group");
		EXPECT(group.index == c && group.frags == (c == 0 ? 1024u : 976u) &&
		    group.initialized == 128 && group.initediblk == 128 &&
		    group.ndir == 3 && group.nbfree == 4 && group.nifree == 5 &&
		    group.nffree == 6, "group %u decoded fields", c);
	}
	group_build(raw, &g, 0);
	memset(&group, 0xa5, sizeof(group));
	saved = group;
	what = NULL;
	status = ufs_group_check(&g, 2, raw, sizeof(raw), 0, &group, &what);
	STATUS(status, FSIMG_EINVAL, what, "index", "group index outside geometry");
	EXPECT(bcmp(&group, &saved, sizeof(group)) == 0,
	    "invalid index leaves group untouched");
	memset(&group, 0xa5, sizeof(group));
	what = NULL;
	status = ufs_group_check(&g, 0, raw, sizeof(raw) - 1, 0, &group, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "truncated", "short group");
	EXPECT(bcmp(&group, &saved, sizeof(group)) == 0, "early failure leaves group");
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		group_build(raw, &g, 0);
		memset(&group, 0xa5, sizeof(group));
		put_le(raw + cases[i].offset, cases[i].value, 4);
		what = NULL;
		status = ufs_group_check(&g, 0, raw, sizeof(raw), 0, &group, &what);
		STATUS(status, FSIMG_ECORRUPT, what, cases[i].phrase, cases[i].name);
		EXPECT(bcmp(&group, &saved, sizeof(group)) == 0,
		    "%s: failure leaves output untouched", cases[i].name);
	}
	group_build(raw, &g, 0);
	what = NULL;
	status = ufs_group_check(&g, 0, raw, sizeof(raw), CK_CYLGRP, &group, &what);
	STATUS(status, FSIMG_ECORRUPT, what, "check hash", "wrong group hash");
	super_build(super, 1);
	ufs_super_decode(super, &sb);
	CHECK(ufs_geometry_init(&g, &sb, &what) == FSIMG_OK);
	group_build(raw, &g, 0);
	put_le(raw + CG_INITEDIBLK, UINT32_MAX, 4);
	what = NULL;
	status = ufs_group_check(&g, 0, raw, sizeof(raw), 0, &group, &what);
	STATUS(status, FSIMG_OK, what, NULL, "UFS1 initialized field ignored");
	EXPECT(group.initialized == 256, "all UFS1 inodes initialized");
}

static void
test_codecs_and_hashes(void)
{
	unsigned char raw[UFS_SUPER_AREA_BYTES];
	struct fs sb;
	struct cg cg;
	uint32_t hash = 0x12345678;

	super_build(raw, 2);
	put_le(raw + 32, (uint32_t)-123, 4);
	put_le(raw + 712, UINT64_C(0xfedcba9876543210), 8);
	put_le(raw + 1072, (uint64_t)-456, 8);
	put_le(raw + 1116, 0x12345678, 4);
	put_le(raw + 1192, 0x87654321, 4);
	bcopy("test-volume", raw + 680, 12);
	for (size_t i = 0; i < FS_INCORE_BYTES; i++)
		raw[728 + i] = (unsigned char)i;
	ufs_super_decode(raw, &sb);
	EXPECT(ufs_super_struct_bytes == sizeof(sb), "decoded structure size");
	/* There is no production encoder; put_le -> decode is the round trip. */
#define SUPER_FIELD(field, value) \
	EXPECT(sb.fs_##field == (value), "super codec field " #field)
	SUPER_FIELD(sblkno, 24);
	SUPER_FIELD(cblkno, 32);
	SUPER_FIELD(iblkno, 40);
	SUPER_FIELD(dblkno, 56);
	SUPER_FIELD(ncg, 2);
	SUPER_FIELD(bsize, 32768);
	SUPER_FIELD(fsize, 4096);
	SUPER_FIELD(frag, 8);
	SUPER_FIELD(bmask, -32768);
	SUPER_FIELD(fmask, -4096);
	SUPER_FIELD(bshift, 15);
	SUPER_FIELD(fshift, 12);
	SUPER_FIELD(fragshift, 3);
	SUPER_FIELD(fsbtodb, 3);
	SUPER_FIELD(nindir, 4096);
	SUPER_FIELD(inopb, 128);
	SUPER_FIELD(ipg, 256);
	SUPER_FIELD(fpg, 1024);
	SUPER_FIELD(sbsize, 1536);
	SUPER_FIELD(cgsize, 4096);
	SUPER_FIELD(cssize, 4096);
	SUPER_FIELD(sblockloc, 65536);
	SUPER_FIELD(size, 2000);
	SUPER_FIELD(csaddr, 56);
	SUPER_FIELD(old_time, -123);
	SUPER_FIELD(time, -456);
	SUPER_FIELD(swuid, UINT64_C(0xfedcba9876543210));
	SUPER_FIELD(snapinum[0], 0x12345678);
	SUPER_FIELD(snapinum[19], 0x87654321);
	SUPER_FIELD(maxfilesize, UINT64_C(1) << 50);
	SUPER_FIELD(qbmask, 32767);
	SUPER_FIELD(qfmask, 4095);
	SUPER_FIELD(magic, FS_UFS2_MAGIC);
#undef SUPER_FIELD
	EXPECT(strcmp((const char *)sb.fs_volname, "test-volume") == 0,
	    "volume-name bytes decoded");
	EXPECT(bcmp(sb.fs_incore, raw + 728, FS_INCORE_BYTES) == 0,
	    "in-core region copied as bytes");
	bzero(raw, sizeof(raw));
	put_le(raw + 16, (uint16_t)-2, 2);
	put_le(raw + 18, 1234, 2);
	put_le(raw + 24, (uint32_t)-3, 4);
	put_le(raw + 132, 0xdeadbeef, 4);
	put_le(raw + 136, (uint64_t)-4, 8);
	for (unsigned i = 0; i < 8; i++)
		put_le(raw + 52 + 4 * i, 0x12340000 + i, 4);
	ufs_cg_decode(raw, &cg);
	EXPECT(cg.cg_old_ncyl == -2 && cg.cg_old_niblk == 1234 &&
	    cg.cg_cs.cs_ndir == -3 && cg.cg_time == -4 &&
	    cg.cg_ckhash == 0xdeadbeef, "group codec signed widths and hash");
	for (unsigned i = 0; i < 8; i++)
		EXPECT(cg.cg_frsum[i] == 0x12340000 + i, "group fragment sum %u", i);

	/* Nonzero data and hash fields prove zeroing and the exact covered span. */
	for (size_t i = 0; i < sizeof(raw); i++)
		raw[i] = (unsigned char)(i * 37 + 11);
	for (size_t n = 0; n < UFS_SUPER_CKHASH_OFFSET + 4; n++)
		EXPECT(!ufs_super_hash(raw, n, &hash) && hash == 0x12345678,
		    "short super hash span %zu leaves output", n);
	for (size_t n = 0; n < UFS_CG_CKHASH_OFFSET + 4; n++)
		EXPECT(!ufs_cg_hash(raw, n, &hash) && hash == 0x12345678,
		    "short group hash span %zu leaves output", n);
	CHECK(ufs_super_hash(raw, 1536, &hash));
	EXPECT(hash == hash_oracle(raw, 1536, UFS_SUPER_CKHASH_OFFSET),
	    "super hash matches independent CRC");
	CHECK(ufs_cg_hash(raw, 4096, &hash));
	EXPECT(hash == hash_oracle(raw, 4096, UFS_CG_CKHASH_OFFSET),
	    "group hash matches independent CRC");
	/* Inode hash has a fixed 256-byte input, no short-span interface. */
	CHECK(ufs_inode_hash(raw, &hash));
	EXPECT(hash == hash_oracle(raw, 256, UFS2_INODE_CKHASH_OFFSET),
	    "inode hash matches independent CRC");
}

/*
 * Count maximal strings of set bits in each block of a bitmap byte,
 * excluding wholly free blocks. Unlike fragacct's lookup tables and sliding
 * masks, this oracle walks one fragment at a time and closes a run on an
 * allocated fragment or end.
 */
static void
fragment_runs(unsigned map, unsigned frags, int32_t counts[9])
{
	unsigned run = 0;

	bzero(counts, 9 * sizeof(*counts));
	for (unsigned base = 0; base < 8; base += frags) {
		for (unsigned bit = 0; bit <= frags; bit++) {
			if (bit < frags && (map & (1u << (base + bit))) != 0) {
				run++;
				continue;
			}
			if (run != 0 && run < frags)
				counts[run]++;
			run = 0;
		}
	}
}

static void
test_imported_fragment_and_block_helpers(void)
{
	struct fs sb = { 0 };

	for (unsigned frags = 1; frags <= 8; frags *= 2) {
		sb.fs_frag = (int32_t)frags;
		for (unsigned map = 0; map < 256; map++) {
			int32_t got[9] = { 0 }, want[9];

			fragment_runs(map, frags, want);
			/* fragacct takes blkmap()'s one-block value, not a map byte. */
			for (unsigned base = 0; base < 8; base += frags) {
				uint8_t block = (uint8_t)((map >> base) & ((1u << frags) - 1));

				fsimg_ufs_fragacct(&sb, block, got, 1);
			}
			EXPECT(bcmp(got, want, sizeof(got)) == 0,
			    "fragacct frag %u map %#x independent run count", frags, map);
			for (unsigned base = 0; base < 8; base += frags) {
				uint8_t block = (uint8_t)((map >> base) & ((1u << frags) - 1));

				fsimg_ufs_fragacct(&sb, block, got, -1);
			}
			bzero(want, sizeof(want));
			EXPECT(bcmp(got, want, sizeof(got)) == 0,
			    "fragacct frag %u map %#x subtraction", frags, map);
			for (unsigned block = 0; block < 16 / frags; block++) {
				uint8_t bytes[2] = { (uint8_t)map, (uint8_t)map };
				uint8_t original[2];
				unsigned shift = block * frags;
				unsigned mask = ((1u << frags) - 1) << shift;
				unsigned bits = map | (map << 8);

				bcopy(bytes, original, sizeof(bytes));
				EXPECT(fsimg_ufs_isblock(&sb, bytes, block) ==
				    ((bits & mask) == mask), "isblock frag %u map %#x block %u",
				    frags, map, block);
				EXPECT(fsimg_ufs_isfreeblock(&sb, bytes, block) ==
				    ((bits & mask) == 0), "isfreeblock frag %u map %#x block %u",
				    frags, map, block);
				fsimg_ufs_setblock(&sb, bytes, block);
				EXPECT((unsigned)(bytes[0] | (bytes[1] << 8)) == (bits | mask),
				    "setblock frag %u map %#x block %u preserves neighbours",
				    frags, map, block);
				bcopy(original, bytes, sizeof(bytes));
				fsimg_ufs_clrblock(&sb, bytes, block);
				EXPECT((unsigned)(bytes[0] | (bytes[1] << 8)) == (bits & ~mask),
				    "clrblock frag %u map %#x block %u preserves neighbours",
				    frags, map, block);
			}
		}
	}
}

static void
test_cluster_summaries(void)
{
	struct fs sb = { .fs_contigsumsize = 3 };
	int32_t sums[4], saved[4];
	uint8_t *map;

	/* No map access when count is zero or no summary is kept. */
	memset(sums, 0xa5, sizeof(sums));
	bcopy(sums, saved, sizeof(saved));
	fsimg_ufs_cg_clusters(&sb, NULL, 0, sums);
	EXPECT(bcmp(sums, saved, sizeof(sums)) == 0,
	    "zero cluster count");
	for (int summary = -1; summary <= 0; summary++) {
		sb.fs_contigsumsize = summary;
		memset(sums, 0xa5, sizeof(sums));
		fsimg_ufs_cg_clusters(&sb, NULL, 8, sums);
		EXPECT(bcmp(sums, saved, sizeof(sums)) == 0,
		    "summary size %d reads no map", summary);
	}
	sb.fs_contigsumsize = 3;
	bzero(sums, sizeof(sums));
	/* Exact heap sizes expose a read of the next byte to ASan. */
	map = malloc(2);
	CHECK(map != NULL);
	map[0] = 0xff;
	map[1] = 0x3b;
	fsimg_ufs_cg_clusters(&sb, map, 16, sums);
	EXPECT(sums[0] == 0 && sums[1] == 0 && sums[2] == 0 && sums[3] == 2,
	    "runs of ten and three clip to three at a whole-byte count");
	free(map);
	map = malloc(1);
	CHECK(map != NULL);
	/* Runs of one, two and three, with the last ending on the eighth bit. */
	map[0] = 0xed;
	bzero(sums, sizeof(sums));
	fsimg_ufs_cg_clusters(&sb, map, 8, sums);
	EXPECT(sums[1] == 1 && sums[2] == 1 && sums[3] == 1,
	    "one-byte map closes each maximal run");
	bzero(sums, sizeof(sums));
	map[0] = 0xff;
	fsimg_ufs_cg_clusters(&sb, map, 5, sums);
	EXPECT(sums[3] == 1, "partial-byte map ignores bits beyond count");
	free(map);
}

static void
fixture_read(FILE *file, uint64_t offset, unsigned char *bytes, size_t length)
{
	CHECK(offset <= INT64_MAX);
	CHECK(fseeko(file, (off_t)offset, SEEK_SET) == 0);
	CHECK(fread(bytes, 1, length, file) == length);
}

static void
check_fixture(FILE *file, const char *name, fsimg_status_t expected)
{
	unsigned char prefix[UFS_PROBE_BYTES], raw[UFS_SUPER_AREA_BYTES];
	unsigned char inode[UFS2_INODE_BYTES];
	unsigned char *group_bytes;
	ufs_candidate_t candidate;
	ufs_features_t features;
	ufs_geometry_t g;
	ufs_group_t group;
	struct fs sb;
	const char *what = NULL;
	fsimg_status_t status;
	uint32_t hash;
	uint64_t offset;
	size_t length;

	length = fread(prefix, 1, sizeof(prefix), file);
	CHECK(!ferror(file));
	if (!ufs_super_candidate(prefix, length, &candidate)) {
		EXPECT(false, "%s: primary candidate", name);
		return;
	}
	fixtures++;
	if (candidate.status != FSIMG_OK) {
		STATUS(candidate.status, expected, candidate.refusal, NULL, name);
		return;
	}
	fixture_read(file, candidate.location, raw, sizeof(raw));
	status = parse(raw, sizeof(raw), candidate.location, &sb, &features, &what);
	STATUS(status, expected, what, NULL, name);
	if (status != FSIMG_OK)
		return;
	if ((features.ckhash & CK_SUPERBLOCK) != 0) {
		CHECK(ufs_super_hash(raw, (size_t)sb.fs_sbsize, &hash));
		EXPECT(hash == sb.fs_ckhash &&
		    hash == hash_oracle(raw, (size_t)sb.fs_sbsize, SB_CKHASH),
		    "%s: stored primary hash", name);
	}
	if (strstr(name, "ufs2-kinds/") != NULL)
		EXPECT(features.ckhash == (CK_SUPERBLOCK | CK_CYLGRP | CK_INODE),
		    "%s: all three stored hashes are enabled", name);
	CHECK(ufs_geometry_init(&g, &sb, &what) == FSIMG_OK);
	group_bytes = malloc(g.cgsize);
	CHECK(group_bytes != NULL);
	for (uint32_t c = 0; c < g.ncg; c++) {
		CHECK(ufs_frag_offset(&g, ufs_group_header(&g, c), &offset));
		fixture_read(file, offset, group_bytes, g.cgsize);
		what = NULL;
		status = ufs_group_check(&g, c, group_bytes, g.cgsize,
		    features.ckhash, &group, &what);
		STATUS(status, FSIMG_OK, what, NULL, name);
		if (status != FSIMG_OK)
			continue;
		if ((features.ckhash & CK_CYLGRP) != 0) {
			struct cg cg;

			ufs_cg_decode(group_bytes, &cg);
			EXPECT(hash_oracle(group_bytes, g.cgsize, UFS_CG_CKHASH_OFFSET) ==
			    cg.cg_ckhash, "%s: group %u independent hash", name, c);
		}
		if ((features.ckhash & CK_INODE) == 0)
			continue;
		for (uint32_t i = 0; i < group.initialized; i++) {
			uint64_t ino = (uint64_t)c * g.ipg + i;
			unsigned char *stored = inode + UFS2_INODE_CKHASH_OFFSET;
			uint32_t expected;

			if (ino < 2 || (group_bytes[g.cg.iusedoff + i / 8] &
			    (1u << (i % 8))) == 0)
				continue;
			CHECK(ufs_inode_locate(&g, ino, &offset, &what) == FSIMG_OK);
			fixture_read(file, offset, inode, sizeof(inode));
			if (inode[0] == 0 && inode[1] == 0)
				continue;
			expected = (uint32_t)stored[0] | ((uint32_t)stored[1] << 8) |
			    ((uint32_t)stored[2] << 16) | ((uint32_t)stored[3] << 24);
			CHECK(ufs_inode_hash(inode, &hash));
			EXPECT(hash == expected && hash == hash_oracle(inode,
			    sizeof(inode), UFS2_INODE_CKHASH_OFFSET),
			    "%s: inode %llu stored hash", name, (unsigned long long)ino);
		}
	}
	free(group_bytes);
}

/* The same fixtures can be exported for unprivileged fsck_ffs and CLI checks:
 * FSIMG_UFS_GEN_OUTPUT=/private/tmp/ufs-fixtures ./test-ufs
 * The named directory must already exist. No external tools run in this test.
 */
static unsigned char
generated_byte(void *argument, size_t index, uint64_t offset)
{
	const ufs_gen_entry_t *entries = argument;

	if (strcmp(entries[index].path, "/holes") == 0) {
		/* A direct hole, absent single tree, and absent double leaf. */
		if (offset / 4096 == 1 ||
		    (offset >= 12 * 4096 && offset < (12 + 1024 + 1024) * 4096))
			return (0);
	}
	if (strcmp(entries[index].path, "/dir/zero") == 0 ||
	    (offset >= 70000 && offset < 140000))
		return (0);
	return ((unsigned char)((index + offset) % 251));
}

static fsimg_status_t
generated_read(void *argument, uint64_t offset, void *buffer, size_t length,
    size_t *transferred, fsimg_error_t *error FSIMG_UNUSED)
{
	const ufs_gen_image_t *image = argument;

	if (offset >= image->length) {
		*transferred = 0;
		return (FSIMG_OK);
	}
	if (length > image->length - offset)
		length = image->length - offset;
	bcopy(image->bytes + offset, buffer, length);
	*transferred = length;
	return (FSIMG_OK);
}

static fsimg_status_t
generated_size(void *argument, uint64_t *size,
    fsimg_error_t *error FSIMG_UNUSED)
{
	*size = ((const ufs_gen_image_t *)argument)->length;
	return (FSIMG_OK);
}

/* Read every generated entry through the public API, including all bytes
 * across indirect boundaries and hard-link aliases. Expected values come
 * from the tree description, never from decoding the generated image.
 */
static void
check_generated_tree(ufs_gen_image_t *image, unsigned version,
    const ufs_gen_entry_t *sources, size_t count)
{
	fsimg_options_t options;
	fsimg_io_ops_t ops;
	fsimg_read_options_t read_options;
	fsimg_ctx_t *ctx;
	fsimg_io_t *io;
	fsimg_reader_t *reader;
	const fsimg_entry_t *entry;
	fsimg_status_t status;
	char scratch[] = "ufs-gen-scratch-XXXXXX";
	bool *seen;
	int directory;

	seen = calloc(count, sizeof(*seen));
	CHECK(seen != NULL);
	CHECK(mkdtemp(scratch) != NULL);
	directory = open(scratch, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	CHECK(directory >= 0);
	fsimg_options_init(&options);
	options.scratch_directory_fd = directory;
	CHECK(fsimg_ctx_new(&options, &ctx, NULL) == FSIMG_OK);
	fsimg_io_ops_init(&ops);
	ops.read_at = generated_read;
	ops.get_size = generated_size;
	CHECK(fsimg_io_from_callbacks(ctx, &ops, image, &io, NULL) == FSIMG_OK);
	fsimg_read_options_init(&read_options);
	CHECK(fsimg_reader_open(ctx, io, &read_options, &reader, NULL) == FSIMG_OK);
	while ((status = fsimg_reader_next(reader, &entry, NULL)) == FSIMG_OK) {
		const ufs_gen_entry_t *source;
		size_t index, content_index;
		unsigned type;
		fsimg_entry_kind_t kind;
		fsimg_timestamp_t stamps[4];
		uint32_t expected_metadata;

		for (index = 1; index < count; index++) {
			if (strcmp(sources[index].path, entry->path) == 0)
				break;
		}
		CHECK(index < count && !seen[index]);
		seen[index] = true;
		content_index = index;
		while (sources[content_index].link_to != NULL) {
			for (size_t j = 0; j < content_index; j++) {
				if (strcmp(sources[j].path,
				    sources[content_index].link_to) == 0) {
					content_index = j;
					break;
				}
			}
		}
		source = &sources[content_index];
		type = source->mode & 0170000;
		switch (type) {
		case 0040000:
			kind = FSIMG_ENTRY_DIRECTORY;
			break;
		case 0100000:
			kind = FSIMG_ENTRY_FILE;
			break;
		case 0120000:
			kind = FSIMG_ENTRY_SYMLINK;
			break;
		case 0010000:
			kind = FSIMG_ENTRY_FIFO;
			break;
		case 0020000:
			kind = FSIMG_ENTRY_CHAR_DEVICE;
			break;
		case 0060000:
			kind = FSIMG_ENTRY_BLOCK_DEVICE;
			break;
		case 0140000:
			kind = FSIMG_ENTRY_SOCKET;
			break;
		default:
			CHECK(false);
		}
		expected_metadata = FSIMG_META_OWNER | FSIMG_META_MODE |
		    FSIMG_META_MODIFIED | FSIMG_META_ACCESSED | FSIMG_META_CHANGED;

		if (version == 2)
			expected_metadata |= FSIMG_META_CREATED;
		if (type == 0020000 || type == 0060000)
			expected_metadata |= FSIMG_META_DEVICE;
		EXPECT(entry->metadata.valid == expected_metadata,
		    "%s: metadata validity mask", entry->path);
		stamps[0] = entry->metadata.modified;
		stamps[1] = entry->metadata.accessed;
		stamps[2] = entry->metadata.changed;
		stamps[3] = entry->metadata.created;
		for (size_t t = 0; t < (version == 2 ? 4u : 3u); t++)
			EXPECT(stamps[t].basis == FSIMG_TIME_UTC && stamps[t].precision_ns == 1,
			    "%s: UTC nanosecond timestamp %zu", entry->path, t);
		EXPECT(entry->kind == kind, "%s: kind", entry->path);
		EXPECT(entry->size == source->size, "%s: size", entry->path);
		EXPECT(entry->metadata.uid == source->uid &&
		    entry->metadata.gid == source->gid &&
		    entry->metadata.mode == (source->mode & 07777),
		    "%s: owner and mode", entry->path);
		EXPECT(entry->metadata.modified.seconds == source->modified.seconds &&
		    entry->metadata.modified.nanoseconds == source->modified.nanoseconds &&
		    entry->metadata.accessed.seconds == source->accessed.seconds &&
		    entry->metadata.accessed.nanoseconds == source->accessed.nanoseconds &&
		    entry->metadata.changed.seconds == source->changed.seconds &&
		    entry->metadata.changed.nanoseconds == source->changed.nanoseconds,
		    "%s: stored times", entry->path);
		if (version == 2) {
			EXPECT((entry->metadata.valid & FSIMG_META_CREATED) != 0 &&
			    entry->metadata.created.seconds == source->created.seconds &&
			    entry->metadata.created.nanoseconds == source->created.nanoseconds,
			    "%s: birth time", entry->path);
		} else
			EXPECT((entry->metadata.valid & FSIMG_META_CREATED) == 0,
			    "%s: no UFS1 birth time", entry->path);
		if (type == 0020000 || type == 0060000) {
			static const struct {
				const char *path;
				uint32_t major, minor;
			} devices[] = {
				{ "/char", 0x12, 0x34 },
				{ "/block", 0x56, 0x78 },
				{ "/high", 0, 0x80000000 },
				{ "/high-alias", 0, 0x80000000 },
				{ "/wide", 0x123456ab, 0xcdef7890 }
			};
			size_t d;

			for (d = 0; d < ARRAY_SIZE(devices); d++)
				if (strcmp(devices[d].path, entry->path) == 0)
					break;
			CHECK(d < ARRAY_SIZE(devices));
			EXPECT(entry->metadata.dev_major == devices[d].major &&
			    entry->metadata.dev_minor == devices[d].minor,
			    "%s: device number", entry->path);
		}
		if (type != 0100000 && type != 0120000)
			continue;
		for (uint64_t offset = 0; offset < source->size; offset += 1021) {
			unsigned char actual[1021], expected[1021];
			size_t length = source->size - offset, transferred;

			if (length > sizeof(actual))
				length = sizeof(actual);
			for (size_t j = 0; j < length; j++) {
				expected[j] = type == 0120000 ?
				    ((const unsigned char *)source->data)[offset + j] :
				    generated_byte((void *)sources, content_index, offset + j);
			}
			CHECK(fsimg_reader_read_at(reader, offset, actual, length,
			    &transferred, NULL) == FSIMG_OK);
			EXPECT(transferred == length && bcmp(actual, expected, length) == 0,
			    "%s: content at %llu", entry->path,
			    (unsigned long long)offset);
		}
	}
	CHECK(status == FSIMG_DONE);
	for (size_t i = 1; i < count; i++)
		EXPECT(seen[i], "%s: enumerated", sources[i].path);
	fsimg_reader_free(reader);
	fsimg_io_free(io);
	fsimg_ctx_free(ctx);
	CHECK(close(directory) == 0);
	CHECK(rmdir(scratch) == 0);
	free(seen);
}

static void
test_generated_fixtures(void)
{
	static const char mapped_target[] =
	    "dir/././././././././././././././././././././././././././"
	    "./././././././././././././././././././././././././././././"
	    "./././././././tail";
	ufs_gen_entry_t entries[145] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/dir", .mode = 0040750, .uid = 1000, .gid = 100,
		  .modified = { 946684800, 123456789 } },
		{ .path = "/dir/double", .mode = 0100640,
		  .size = (12 + 1024 + 2) * 4096 + 37,
		  .uid = 1000, .gid = 100,
		  .accessed = { 946684801, 234567890 },
		  .modified = { 946684802, 345678901 },
		  .changed = { 946684803, 456789012 },
		  .created = { 946684804, 567890123 } },
		{ .path = "/dir/tail", .mode = 0100644, .size = 513 },
		{ .path = "/dir/zero", .mode = 0100600, .size = 70001 },
		{ .path = "/short", .mode = 0120777,
		  .data = "dir/tail", .size = 8 },
		{ .path = "/mapped", .mode = 0120777,
		  .data = mapped_target, .size = sizeof(mapped_target) - 1 },
		{ .path = "/hard", .mode = 0100640, .link_to = "/dir/double" },
		{ .path = "/fifo", .mode = 0010600 },
		{ .path = "/char", .mode = 0020600, .device = 0x1234 },
		{ .path = "/block", .mode = 0060600, .device = 0x5678 },
		{ .path = "/socket", .mode = 0140600 },
		{ .path = "/holes", .mode = 0100644,
		  .size = (12 + 1024 + 1024 + 1) * UINT64_C(4096) + 37,
		  .zero_blocks_are_holes = true },
		{ .path = "/high", .mode = 0020600, .device = 0x80000000 },
		{ .path = "/wide", .mode = 0060600 }
	};
	const char *output = getenv("FSIMG_UFS_GEN_OUTPUT");
	char names[ARRAY_SIZE(entries)][32];

	/* More than one inode group and multiple directory chunks. */
	for (size_t i = 15; i < ARRAY_SIZE(entries); i++) {
		CHECK(snprintf(names[i], sizeof(names[i]), "/dir/file-%03zu", i) > 0);
		entries[i] = (ufs_gen_entry_t){ .path = names[i],
		    .mode = 0100644, .size = i };
	}
	for (unsigned version = 1; version <= 2; version++) {
		ufs_gen_image_t image, repeated;
		char name[32], path[PATH_MAX];
		FILE *file;

		entries[14].device = version == 2 ?
		    UINT64_C(0x12345678cdefab90) : 0x80000000;
		entries[14].path = version == 2 ? "/wide" : "/high-alias";
		ufs_gen_build(&image, version, 2, entries, ARRAY_SIZE(entries),
		    generated_byte, entries);
		ufs_gen_build(&repeated, version, 2, entries, ARRAY_SIZE(entries),
		    generated_byte, entries);
		EXPECT(image.length == repeated.length &&
		    bcmp(image.bytes, repeated.bytes, image.length) == 0,
		    "UFS%u generator is reproducible", version);
		ufs_gen_free(&repeated);
		/* Inode 13 belongs to /holes: each earlier entry owns one inode,
		 * except /hard, which reuses /dir/double. Verify omitted paths,
		 * independently of the reader's zero-byte delivery. */
		{
			unsigned table = version == 2 ? 168 : 56;
			unsigned width = version == 2 ? 8 : 4;
			unsigned char *inode = image.bytes + table * 512 +
			    13 * (version == 2 ? 256 : 128);
			unsigned direct = version == 2 ? 112 : 40;
			uint64_t doubly;

			EXPECT(generated_word(inode + direct + width, width) == 0,
			    "UFS%u generator omits direct hole", version);
			EXPECT(generated_word(inode + direct + 12 * width, width) == 0,
			    "UFS%u generator omits single tree", version);
			doubly = generated_word(inode + direct + 13 * width, width);
			CHECK(doubly != 0);
			EXPECT(generated_word(image.bytes + doubly * 512, width) == 0,
			    "UFS%u generator omits double leaf", version);
		}
		check_generated_tree(&image, version, entries, ARRAY_SIZE(entries));
		CHECK(snprintf(name, sizeof(name), "generated-ufs%u", version) > 0);
		file = tmpfile();
		CHECK(file != NULL);
		CHECK(fwrite(image.bytes, 1, image.length, file) ==
		    image.length);
		rewind(file);
		check_fixture(file, name, FSIMG_OK);
		CHECK(fclose(file) == 0);
		if (output != NULL) {
			int n = snprintf(path, sizeof(path), "%s/%s.ufs", output, name);

			CHECK(n > 0 && (size_t)n < sizeof(path));
			file = fopen(path, "wb");
			CHECK(file != NULL);
			CHECK(fwrite(image.bytes, 1, image.length, file) ==
		    image.length);
			CHECK(fclose(file) == 0);
		}
		ufs_gen_free(&image);
	}
}

/* Expected outcomes follow the corpus recipes: endian and old inode formats
 * are named refusals; deliberately invalid geometry is corrupt. */
static fsimg_status_t
fixture_status(const char *name)
{
	if ((strstr(name, "e9-") != NULL && strstr(name, "-be") != NULL) ||
	    strstr(name, "freebsd-1.0-") != NULL)
		return (FSIMG_EUNSUPPORTED);
	if (strstr(name, "-invalid") != NULL)
		return (FSIMG_ECORRUPT);
	return (FSIMG_OK);
}

static void
scan_fixtures(const char *root)
{
	struct dirent *entry;
	DIR *directory;

	directory = opendir(root);
	CHECK(directory != NULL);
	while ((entry = readdir(directory)) != NULL) {
		char path[PATH_MAX];
		struct stat st;
		FILE *file;
		int n;

		if (entry->d_name[0] == '.')
			continue;
		n = snprintf(path, sizeof(path), "%s/%s", root, entry->d_name);
		CHECK(n >= 0 && (size_t)n < sizeof(path));
		CHECK(lstat(path, &st) == 0);
		if (S_ISDIR(st.st_mode)) {
			scan_fixtures(path);
			continue;
		}
		if (!S_ISREG(st.st_mode) ||
		    (strcmp(entry->d_name, "image.ufs") != 0 &&
		    strstr(entry->d_name, ".img") == NULL) ||
		    strstr(entry->d_name, ".txt") != NULL)
			continue;
		file = fopen(path, "rb");
		CHECK(file != NULL);
		check_fixture(file, path, fixture_status(path));
		CHECK(fclose(file) == 0);
	}
	CHECK(closedir(directory) == 0);
}

/* A public-reader test owns its scratch directory, callback I/O and image.
 * Mutations use the generator's fixed geometry, never driver decoders. */
typedef struct generated_reader {
	fsimg_ctx_t *ctx;
	fsimg_io_t *io;
	fsimg_reader_t *reader;
	int directory;
	char scratch[64];
} generated_reader_t;

static fsimg_status_t
generated_open(generated_reader_t *r, ufs_gen_image_t *image,
    fsimg_error_t *error)
{
	fsimg_options_t options;
	fsimg_io_ops_t ops;
	fsimg_read_options_t read_options;

	bzero(r, sizeof(*r));
	strcpy(r->scratch, "ufs-reader-scratch-XXXXXX");
	CHECK(mkdtemp(r->scratch) != NULL);
	r->directory = open(r->scratch, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	CHECK(r->directory >= 0);
	fsimg_options_init(&options);
	options.scratch_directory_fd = r->directory;
	CHECK(fsimg_ctx_new(&options, &r->ctx, NULL) == FSIMG_OK);
	fsimg_io_ops_init(&ops);
	ops.read_at = generated_read;
	ops.get_size = generated_size;
	CHECK(fsimg_io_from_callbacks(r->ctx, &ops, image, &r->io, NULL) == FSIMG_OK);
	fsimg_read_options_init(&read_options);
	return (fsimg_reader_open(r->ctx, r->io, &read_options, &r->reader, error));
}

static void
generated_close(generated_reader_t *r)
{
	fsimg_reader_free(r->reader);
	fsimg_io_free(r->io);
	fsimg_ctx_free(r->ctx);
	CHECK(close(r->directory) == 0);
	CHECK(rmdir(r->scratch) == 0);
}

static unsigned char *
generated_inode(ufs_gen_image_t *image, unsigned version, unsigned number)
{
	unsigned table = version == 2 ? 168 : 56;

	return (image->bytes + table * 512 + number * (version == 2 ? 256 : 128));
}

static uint64_t
generated_word(const unsigned char *bytes, unsigned width)
{
	uint64_t value = 0;

	for (unsigned i = 0; i < width; i++)
		value |= (uint64_t)bytes[i] << (8 * i);
	return (value);
}

static unsigned char *
generated_content(ufs_gen_image_t *image, unsigned version, unsigned number)
{
	unsigned char *inode = generated_inode(image, version, number);
	unsigned direct = version == 2 ? 112 : 40;

	return (image->bytes + generated_word(inode + direct, version == 2 ? 8 : 4) * 512);
}

/* Rehash only the edited inode, so semantic mutations reach their own rule. */
static void
generated_inode_rehash(ufs_gen_image_t *image, unsigned number)
{
	unsigned char *inode = generated_inode(image, 2, number);

	put_le(inode + 244, hash_oracle(inode, 256, 244), 4);
}

static void
generated_super_rehash(ufs_gen_image_t *image)
{
	unsigned char *sb = image->bytes + 65536;

	put_le(sb + SB_CKHASH, hash_oracle(sb, 1536, SB_CKHASH), 4);
}

typedef struct expected_generated_entry {
	const char *path;
	fsimg_entry_kind_t kind;
	uint64_t size;
	unsigned char byte;
} expected_generated_entry_t;

/* Exercise open, preparation, replay, and content through the public funnel.
 * FSIMG_OK means all entries and their bytes must be delivered to completion. */
static void
expect_generated_result(ufs_gen_image_t *image, const char *name,
    fsimg_status_t expected, const char *phrase, const char *named_entry,
    bool extra_data, const expected_generated_entry_t *expected_entries,
    size_t expected_count)
{
	generated_reader_t r;
	fsimg_error_t error = { 0 };
	const fsimg_entry_t *entry;
	fsimg_status_t status;
	bool saw_extra = false;
	bool seen[3] = { false };
	size_t delivered = 0;

	CHECK(expected_count <= ARRAY_SIZE(seen));

	reader_cases++;
	status = generated_open(&r, image, &error);
	while (status == FSIMG_OK) {
		const expected_generated_entry_t *wanted = NULL;

		status = fsimg_reader_next(r.reader, &entry, &error);
		if (status == FSIMG_DONE) {
			status = FSIMG_OK;
			break;
		}
		if (status != FSIMG_OK)
			break;

		delivered++;
		if (expected == FSIMG_OK) {
			for (size_t i = 0; i < expected_count; i++) {
				if (strcmp(entry->path, expected_entries[i].path) != 0)
					continue;
				EXPECT(!seen[i], "%s: entry %s delivered once", name, entry->path);
				seen[i] = true;
				wanted = &expected_entries[i];
				break;
			}
			EXPECT(wanted != NULL, "%s: expected path %s", name, entry->path);
			if (wanted != NULL)
				EXPECT(entry->kind == wanted->kind && entry->size == wanted->size,
				    "%s: %s kind and size", name, entry->path);
		}
		saw_extra |= (entry->metadata.valid & FSIMG_META_EXTRA_DATA) != 0;
		if (entry->kind != FSIMG_ENTRY_FILE && entry->kind != FSIMG_ENTRY_SYMLINK)
			continue;
		for (uint64_t offset = 0; offset < entry->size; offset += 257) {
			unsigned char bytes[257];
			size_t transferred, length = entry->size - offset;

			if (length > sizeof(bytes))
				length = sizeof(bytes);
			status = fsimg_reader_read_at(r.reader, offset, bytes, length,
			    &transferred, &error);
			if (status != FSIMG_OK)
				break;
			EXPECT(transferred == length, "%s: complete content", name);
			if (wanted != NULL && transferred == length) {
				unsigned char bytes_expected[sizeof(bytes)];

				memset(bytes_expected, wanted->byte, length);
				EXPECT(bcmp(bytes, bytes_expected, length) == 0,
				    "%s: %s content at %llu", name, entry->path,
				    (unsigned long long)offset);
			}
		}
	}
	STATUS(status, expected, error.message, phrase, name);
	if (expected == FSIMG_OK) {
		EXPECT(delivered == expected_count, "%s: %zu expected entries, %zu delivered",
		    name, expected_count, delivered);
		for (size_t i = 0; i < expected_count; i++)
			EXPECT(seen[i], "%s: delivered %s", name, expected_entries[i].path);
	}
	if (named_entry != NULL)
		EXPECT(strstr(error.path, named_entry) != NULL,
		    "%s: diagnostic names %s: %s (%s)", name, named_entry, error.path, error.message);
	if (extra_data)
		EXPECT(saw_extra, "%s: attribute area marked extra data", name);
	generated_close(&r);
}

/* Fields in an on-disk directory record, relative to its first byte. */
typedef enum generated_record_field {
	RECORD_INODE,
	RECORD_LENGTH,
	RECORD_TYPE,
	RECORD_NAME_LENGTH,
	RECORD_NAME_FIRST
} generated_record_field_t;

static void
mutate_root_record(ufs_gen_image_t *image, unsigned record_offset,
    generated_record_field_t field, uint64_t value)
{
	unsigned char *record = generated_content(image, 2, 2) + record_offset;

	switch (field) {
	case RECORD_INODE:
		put_le(record, value, 4);
		break;
	case RECORD_LENGTH:
		put_le(record + 4, value, 2);
		break;
	case RECORD_TYPE:
		record[6] = value;
		break;
	case RECORD_NAME_LENGTH:
		record[7] = value;
		break;
	case RECORD_NAME_FIRST:
		record[8] = value;
		break;
	}
}

/* Root records are '.', '..', 'child', 'other'. Each mutation starts from
 * fresh bytes; record offsets are fixed by these short names. */
static void
test_reader_directory_mutations(void)
{
	enum {
		WHITEOUT, LATER_DOT, LATER_DOTDOT,
		EMPTY_REMAINDER, EMPTY_NAMED_SLOT,
		SCENARIO_COUNT
	};
	typedef struct directory_mutation {
		const char *name;
		unsigned record_offset;
		generated_record_field_t field;
		uint64_t value;
		fsimg_status_t status;
		const char *phrase;
		const char *entry;
	} directory_mutation_t;
	static const directory_mutation_t cases[] = {
		{ "zero record", 24, RECORD_LENGTH, 0, FSIMG_ECORRUPT, "record length", NULL },
		{ "four-byte record", 24, RECORD_LENGTH, 4, FSIMG_ECORRUPT, "record length", NULL },
		{ "unaligned record", 24, RECORD_LENGTH, 15, FSIMG_ECORRUPT, "record length", NULL },
		{ "name exceeds record", 24, RECORD_LENGTH, 12, FSIMG_ECORRUPT, "record length", NULL },
		{ "record exceeds chunk", 24, RECORD_LENGTH, 512, FSIMG_ECORRUPT, "record length", NULL },
		{ "four-byte tail", 40, RECORD_LENGTH, 468, FSIMG_ECORRUPT, "crosses its chunk", NULL },
		{ "missing dot", 0, RECORD_NAME_FIRST, 'x', FSIMG_ECORRUPT, "dot", NULL },
		{ "dot name length disagrees", 0, RECORD_NAME_LENGTH, 2, FSIMG_ECORRUPT, "dot", NULL },
		{ "dot wrong inode", 0, RECORD_INODE, 3, FSIMG_ECORRUPT, "dot", NULL },
		{ "root dotdot wrong inode", 12, RECORD_INODE, 3, FSIMG_ECORRUPT, "dot", NULL },
		{ "dot type file", 0, RECORD_TYPE, 8, FSIMG_ECORRUPT, "dot", NULL },
		{ "dot fills chunk", 0, RECORD_LENGTH, 512, FSIMG_ECORRUPT, "dot", NULL },
		{ "child names directory", 24, RECORD_INODE, 2, FSIMG_ECORRUPT, "parent", NULL },
		{ "empty file slot", 24, RECORD_INODE, 0, FSIMG_OK, NULL, NULL },
		{ "reserved inode", 24, RECORD_INODE, 1, FSIMG_ECORRUPT, "entry type", NULL },
		{ "inode outside volume", 24, RECORD_INODE, 128, FSIMG_ECORRUPT, "inode number", NULL },
		{ "NUL name", 24, RECORD_NAME_FIRST, 0, FSIMG_ECORRUPT, "entry name", NULL },
		{ "slash name", 24, RECORD_NAME_FIRST, '/', FSIMG_ECORRUPT, "entry name", NULL },
		{ "empty live name", 24, RECORD_NAME_LENGTH, 0, FSIMG_ECORRUPT, "entry name", NULL },
		{ "whiteout wrong inode", 24, RECORD_TYPE, 14, FSIMG_ECORRUPT, "entry type", NULL },
		{ "unknown record type", 24, RECORD_TYPE, 3, FSIMG_ECORRUPT, "entry type", NULL },
		{ "unknown type uses inode", 24, RECORD_TYPE, 0, FSIMG_OK, NULL, NULL },
		{ "uninitialized inode", 24, RECORD_INODE, 32, FSIMG_ECORRUPT, "uninitialized", NULL }
	};
	static const ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/child", .mode = 0100644, .size = 513 },
		{ .path = "/other", .mode = 0100644 }
	};

	static const expected_generated_entry_t all_children[] = {
		{ "/child", FSIMG_ENTRY_FILE, 513, 0 },
		{ "/other", FSIMG_ENTRY_FILE, 0, 0 }
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		ufs_gen_image_t image;

		ufs_gen_build(&image, 2, 1, entries, ARRAY_SIZE(entries), NULL, NULL);
		mutate_root_record(&image, cases[i].record_offset, cases[i].field,
		    cases[i].value);
		expect_generated_result(&image, cases[i].name, cases[i].status,
		    cases[i].phrase, cases[i].entry, false,
		    cases[i].field == RECORD_INODE ? all_children + 1 : all_children,
		    cases[i].field == RECORD_INODE ? 1 : ARRAY_SIZE(all_children));
		ufs_gen_free(&image);
	}
	for (unsigned scenario = WHITEOUT; scenario < SCENARIO_COUNT; scenario++) {
		ufs_gen_image_t image;
		unsigned char *chunk;
		const char *name, *phrase = NULL, *refused_entry = NULL;
		fsimg_status_t expected = FSIMG_OK;

		ufs_gen_build(&image, 2, 1, entries, ARRAY_SIZE(entries), NULL, NULL);
		chunk = generated_content(&image, 2, 2);
		if (scenario == WHITEOUT) {
			put_le(chunk + 24, 1, 4);
			chunk[30] = 14;
		} else if (scenario < EMPTY_REMAINDER) {
			chunk[31] = scenario == LATER_DOT ? 1 : 2;
			bcopy("..", chunk + 32, chunk[31]);
		} else {
			/* One empty slot consumes the remainder, including its name. */
			put_le(chunk + 24, 0, 4);
			put_le(chunk + 28, 488, 2);
			chunk[31] = scenario == EMPTY_REMAINDER ? 0 : 255;
		}
		switch (scenario) {
		case WHITEOUT:
			name = "whiteout";
			phrase = "whiteout";
			refused_entry = "child";
			expected = FSIMG_EUNSUPPORTED;
			break;
		case LATER_DOT:
		case LATER_DOTDOT:
			name = "later dot entry";
			phrase = "repeated dot";
			expected = FSIMG_ECORRUPT;
			break;
		default:
			name = "empty slot";
			break;
		}
		expect_generated_result(&image, name, expected, phrase,
		    refused_entry, false, NULL, 0);
		ufs_gen_free(&image);
	}
}

static void
test_reader_directory_relationships(void)
{
	enum {
		DUPLICATE_DIRECTORY, DUPLICATE_UNKNOWN, FILE_ON_DIRECTORY,
		UNKNOWN_ON_DIRECTORY, WRONG_PARENT, CHILD_NAMES_PARENT,
		SCENARIO_COUNT
	};
	static const ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/child", .mode = 0040755 },
		{ .path = "/other", .mode = 0100644 },
		{ .path = "/child/file", .mode = 0100644 }
	};
	static const char *const names[] = {
		"duplicate directory type 4", "duplicate directory type 0",
		"file record on directory inode", "unknown record on directory inode",
		"child dotdot wrong parent", "child names parent"
	};

	static const expected_generated_entry_t children[] = {
		{ "/child", FSIMG_ENTRY_DIRECTORY, 0, 0 },
		{ "/child/file", FSIMG_ENTRY_FILE, 0, 0 },
		{ "/other", FSIMG_ENTRY_FILE, 0, 0 }
	};

	for (unsigned scenario = DUPLICATE_DIRECTORY; scenario < ARRAY_SIZE(names); scenario++) {
		ufs_gen_image_t image;
		unsigned char *root, *child;

		ufs_gen_build(&image, 2, 1, entries, ARRAY_SIZE(entries), NULL, NULL);
		root = generated_content(&image, 2, 2);
		child = generated_content(&image, 2, 3);
		switch (scenario) {
		case DUPLICATE_DIRECTORY:
		case DUPLICATE_UNKNOWN:
			put_le(root + 40, 3, 4);
			root[30] = root[46] = scenario == DUPLICATE_DIRECTORY ? 4 : 0;
			break;
		case FILE_ON_DIRECTORY:
		case UNKNOWN_ON_DIRECTORY:
			root[30] = scenario == FILE_ON_DIRECTORY ? 8 : 0;
			break;
		case WRONG_PARENT:
			put_le(child + 12, 4, 4);
			break;
		case CHILD_NAMES_PARENT:
			put_le(child + 24, 2, 4);
			break;
		}
		expect_generated_result(&image, names[scenario],
		    scenario == UNKNOWN_ON_DIRECTORY ? FSIMG_OK : FSIMG_ECORRUPT, NULL,
		    NULL, false, children, ARRAY_SIZE(children));
		ufs_gen_free(&image);
	}
}

static void
test_reader_inode_mutations(void)
{
	enum {
		BAD_HASH, UNALIGNED_DIRECTORY, FIFO_CONTENT,
		INVALID_DEVICE, DIRECTORY_HOLE,
		SCENARIO_COUNT
	};
	typedef struct inode_mutation {
		const char *name;
		unsigned offset, width;
		uint64_t value;
		fsimg_status_t status;
		const char *phrase;
	} inode_mutation_t;
	static const char *const names[] = {
		"inode hash mismatch", "unaligned directory size",
		"FIFO has content", "all-ones device", "directory hole"
	};
	static const inode_mutation_t cases[] = {
		{ "unknown inode type", 0, 2, 0030644, FSIMG_ECORRUPT, "inode type" },
		{ "nanosecond range", 64, 4, 1000000000, FSIMG_ECORRUPT, "nanoseconds" },
		{ "size past file limit", 16, 8, UINT64_MAX, FSIMG_ECORRUPT, "inode size" },
		{ "snapshot directory", 88, 4, 0x200000, FSIMG_ECORRUPT, "snapshot" }
	};
	ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/child", .mode = 0040755 }
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		ufs_gen_image_t image;

		ufs_gen_build(&image, 2, 1, entries, ARRAY_SIZE(entries), NULL, NULL);
		put_le(generated_inode(&image, 2, 3) + cases[i].offset,
		    cases[i].value, cases[i].width);
		generated_inode_rehash(&image, 3);
		expect_generated_result(&image, cases[i].name, cases[i].status,
		    cases[i].phrase, NULL, false, NULL, 0);
		ufs_gen_free(&image);
	}
	for (unsigned scenario = BAD_HASH; scenario < SCENARIO_COUNT; scenario++) {
		ufs_gen_image_t image;
		unsigned char *inode;

		entries[1].mode = 0040755;
		if (scenario == FIFO_CONTENT)
			entries[1].mode = 0010600;
		else if (scenario == INVALID_DEVICE)
			entries[1].mode = 0020600;
		ufs_gen_build(&image, 2, 1, entries, ARRAY_SIZE(entries), NULL, NULL);
		inode = generated_inode(&image, 2, 3);
		if (scenario == BAD_HASH)
			inode[4] ^= 1;
		else if (scenario == UNALIGNED_DIRECTORY || scenario == FIFO_CONTENT)
			put_le(inode + 16, 1, 8);
		else if (scenario == INVALID_DEVICE)
			put_le(inode + 112, UINT64_MAX, 8);
		else
			put_le(inode + 112, 0, 8);
		if (scenario != BAD_HASH)
			generated_inode_rehash(&image, 3);
		expect_generated_result(&image, names[scenario],
		    FSIMG_ECORRUPT, NULL, NULL, false, NULL, 0);
		ufs_gen_free(&image);
	}
}

static void
test_reader_symlinks(void)
{
	enum {
		INLINE_BOUNDARY, MAPPED_BOUNDARY, EMPTY_TARGET, LONG_TARGET,
		MAPPED_NUL, MAPPED_HOLE, INLINE_NUL, SCENARIO_COUNT
	};
	static const char *const names[] = {
		"inline boundary", "mapped boundary", "empty", "too long",
		"mapped NUL target", "mapped hole", "inline NUL target"
	};
	unsigned char target[1025];
	ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/child", .mode = 0120777, .data = target }
	};

	memset(target, 't', sizeof(target));
	for (unsigned version = 1; version <= 2; version++) {
		for (unsigned scenario = 0; scenario < SCENARIO_COUNT; scenario++) {
			ufs_gen_image_t image;
			unsigned char *inode;
			unsigned threshold = version == 2 ? 120 : 60;
			unsigned direct = version == 2 ? 112 : 40;
			unsigned size_field = version == 2 ? 16 : 8;
			fsimg_status_t expected = FSIMG_ECORRUPT;
			const char *refused_entry = NULL;
			char name[80];
			expected_generated_entry_t child;

			entries[1].size = threshold;
			if (scenario == INLINE_BOUNDARY || scenario == INLINE_NUL)
				entries[1].size--;
			ufs_gen_build(&image, version, 1, entries,
			    ARRAY_SIZE(entries), NULL, NULL);
			inode = generated_inode(&image, version, 3);
			switch (scenario) {
			case INLINE_BOUNDARY:
			case MAPPED_BOUNDARY:
				expected = FSIMG_OK;
				break;
			case EMPTY_TARGET:
			case LONG_TARGET:
				put_le(inode + size_field,
				    scenario == EMPTY_TARGET ? 0 : 1025, 8);
				expected = FSIMG_EUNSUPPORTED;
				refused_entry = "child";
				break;
			case MAPPED_NUL:
				generated_content(&image, version, 3)[0] = 0;
				break;
			case MAPPED_HOLE:
				put_le(inode + direct, 0, version == 2 ? 8 : 4);
				break;
			case INLINE_NUL:
				inode[direct] = 0;
				break;
			}
			if (version == 2)
				generated_inode_rehash(&image, 3);
			snprintf(name, sizeof(name), "UFS%u symlink %s", version,
			    names[scenario]);
			child = (expected_generated_entry_t){ .path = "/child",
			    .kind = FSIMG_ENTRY_SYMLINK, .size = entries[1].size, .byte = 't' };
			expect_generated_result(&image, name, expected, NULL,
			    refused_entry, false, &child, 1);
			ufs_gen_free(&image);
		}
	}
}

static void
test_reader_attribute_areas(void)
{
	typedef struct attribute_mutation {
		const char *name;
		uint32_t area_size;
		uint64_t first_pointer;
		uint64_t second_pointer;
		uint32_t record_length;
		unsigned char padding;
		fsimg_status_t expected;
	} attribute_mutation_t;
	static const attribute_mutation_t cases[] = {
		{ .name = "attribute size exceeds two blocks", .area_size = 8193,
		  .first_pointer = 1024, .expected = FSIMG_ECORRUPT },
		{ .name = "unused attribute pointer", .area_size = 16,
		  .first_pointer = 1024, .second_pointer = 1032,
		  .expected = FSIMG_ECORRUPT },
		{ .name = "missing attribute pointer", .area_size = 16,
		  .expected = FSIMG_ECORRUPT },
		{ .name = "valid attribute record", .area_size = 16,
		  .first_pointer = 1024, .record_length = 16, .expected = FSIMG_OK },
		{ .name = "attribute padding 255", .area_size = 16,
		  .first_pointer = 1024, .record_length = 16, .padding = 255,
		  .expected = FSIMG_OK },
		{ .name = "attribute short record", .area_size = 16,
		  .first_pointer = 1024, .record_length = 8, .expected = FSIMG_OK },
		{ .name = "attribute record exceeds area", .area_size = 16,
		  .first_pointer = 1024, .record_length = 24, .expected = FSIMG_OK }
	};
	static const ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/child", .mode = 0100644 }
	};

	static const expected_generated_entry_t child = {
		"/child", FSIMG_ENTRY_FILE, 0, 0
	};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		const attribute_mutation_t *c = &cases[i];
		ufs_gen_image_t image;
		unsigned char *inode, *area;

		ufs_gen_build(&image, 2, 1, entries, ARRAY_SIZE(entries), NULL, NULL);
		inode = generated_inode(&image, 2, 3);
		/* Fragment 1024 is unused by this tree and inside its volume. */
		area = image.bytes + 1024 * 512;
		put_le(inode + 92, c->area_size, 4);
		put_le(inode + 96, c->first_pointer, 8);
		put_le(inode + 104, c->second_pointer, 8);
		put_le(area, c->record_length, 4);
		area[4] = 1;
		area[5] = c->padding;
		area[6] = 2;
		bcopy("ab", area + 7, 2);
		generated_inode_rehash(&image, 3);
		/* Reader admission validates framing only. The verification walk
		 * owns record lengths and padding; malformed records remain opaque. */
		expect_generated_result(&image, c->name, c->expected,
		    c->expected == FSIMG_OK ? NULL : "attribute area",
		    NULL, c->expected == FSIMG_OK, &child, 1);
		ufs_gen_free(&image);
	}
}

static void
test_reader_open_mutations(void)
{
	enum {
		SWAPPED_MAGIC, TRUNCATED_INODE, BAD_SUPER_HASH,
		GJOURNAL, UNCLEAN_SUJ,
		SCENARIO_COUNT
	};
	static const ufs_gen_entry_t entries[] = { { .path = "/", .mode = 0040755 } };
	static const char *const names[] = {
		"big-endian magic", "truncated inode block", "superblock hash mismatch",
		"gjournal", "unclean SUJ"
	};

	for (unsigned scenario = SWAPPED_MAGIC; scenario < ARRAY_SIZE(names); scenario++) {
		ufs_gen_image_t image;
		unsigned char *sb;

		ufs_gen_build(&image, 2, 1, entries, ARRAY_SIZE(entries), NULL, NULL);
		sb = image.bytes + 65536;
		switch (scenario) {
		case SWAPPED_MAGIC:
			put_le(sb + SB_MAGIC, 0x19015419, 4);
			/* Its location claim must use the same byte order as its magic. */
			put_le(sb + 1000, UINT64_C(0x0000010000000000), 8);
			break;
		case TRUNCATED_INODE:
			image.length = 168 * 512 + 3 * 256;
			break;
		case BAD_SUPER_HASH:
			sb[680] ^= 1;
			break;
		case GJOURNAL:
			put_le(sb + SB_FLAGS, 0x200 | 0x40, 4);
			generated_super_rehash(&image);
			break;
		case UNCLEAN_SUJ:
			sb[209] = 0;
			put_le(sb + SB_FLAGS, 0x200 | 0x8, 4);
			generated_super_rehash(&image);
			break;
		}
		expect_generated_result(&image, names[scenario], scenario == SWAPPED_MAGIC || scenario == GJOURNAL ?
		    FSIMG_EUNSUPPORTED : scenario == UNCLEAN_SUJ ? FSIMG_OK : FSIMG_ECORRUPT,
		    scenario == SWAPPED_MAGIC ? "big-endian" : NULL, NULL, false, NULL, 0);
		if (scenario == UNCLEAN_SUJ) {
			generated_reader_t r;
			fsimg_volume_info_t info;

			CHECK(generated_open(&r, &image, NULL) == FSIMG_OK);
			CHECK(fsimg_reader_get_info(r.reader, &info, NULL) == FSIMG_OK);
			EXPECT(!info.clean, "unclean SUJ reports volume state");
			generated_close(&r);
		}
		ufs_gen_free(&image);
	}
}

static void
test_reader_empty_chunks_and_long_names(void)
{
	enum {
		LONG_NAME, EMPTY_CHUNK, SWAPPED_DOTS,
		SCENARIO_COUNT
	};
	static const ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/child", .mode = 0100644 }
	};

	for (unsigned scenario = LONG_NAME; scenario < SCENARIO_COUNT; scenario++) {
		ufs_gen_image_t image;
		unsigned char *root, *inode;
		char long_path[257];
		expected_generated_entry_t child = { "/child", FSIMG_ENTRY_FILE, 0, 0 };

		long_path[0] = '/';
		memset(long_path + 1, 'n', 255);
		long_path[256] = 0;
		if (scenario == LONG_NAME)
			child.path = long_path;

		ufs_gen_build(&image, 2, 1, entries, ARRAY_SIZE(entries), NULL, NULL);
		root = generated_content(&image, 2, 2);
		if (scenario == LONG_NAME) {
			/* A live 255-byte name fits in the final 488-byte record. */
			root[31] = 255;
			memset(root + 32, 'n', 255);
			root[287] = 0;
		} else if (scenario == EMPTY_CHUNK) {
			/* Move the directory to two unused fragments and append a
			 * whole empty chunk, with no stored name. */
			bcopy(root, image.bytes + 1024 * 512, 512);
			root = image.bytes + 1024 * 512;
			put_le(root + 512 + 4, 512, 2);
			inode = generated_inode(&image, 2, 2);
			put_le(inode + 112, 1024, 8);
			put_le(inode + 16, 1024, 8);
			put_le(inode + 24, 2, 8);
			generated_inode_rehash(&image, 2);
		} else {
			unsigned char saved[12];

			bcopy(root, saved, 12);
			bcopy(root + 12, root, 12);
			bcopy(saved, root + 12, 12);
		}
		expect_generated_result(&image, scenario == LONG_NAME ? "live name length 255" :
		    scenario == EMPTY_CHUNK ? "whole empty chunk" : "swapped dot records",
		    scenario == SWAPPED_DOTS ? FSIMG_ECORRUPT : FSIMG_OK,
		    scenario == SWAPPED_DOTS ? "dot" : NULL, NULL, false, &child, 1);
		ufs_gen_free(&image);
	}
}

/* UFS_MAP_REACH is private to map.c; keep its contractual bound independent. */
#define MAP_REACH_BLOCKS 64u

static void
test_contiguous_map_bound_and_sequential_work(void)
{
	ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/contiguous", .mode = 0100644 }
	};

	for (unsigned version = 1; version <= 2; version++) {
		/* Fill a single-indirect array; two groups leave room for metadata. */
		unsigned blocks = 12 + (version == 2 ? 512 : 1024);
		ufs_gen_image_t image;
		generated_reader_t r;
		ufs_inode_t inode;
		ufs_extent_t extent;
		const fsimg_entry_t *entry;
		unsigned char bytes[4096], expected[4096];
		uint64_t pointer_work = 0, half_work = 0, max_extent = 0;
		size_t transferred;

		entries[1].size = (uint64_t)blocks * sizeof(bytes);
		ufs_gen_build(&image, version, 2, entries, ARRAY_SIZE(entries),
		    generated_byte, entries);
		CHECK(generated_open(&r, &image, NULL) == FSIMG_OK);
		CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
		CHECK(strcmp(entry->path, "/contiguous") == 0);
		CHECK(ufs_inode_load(r.reader, 3, &inode, NULL) == FSIMG_OK);
		CHECK(ufs_map(r.reader, &inode, 12, &extent, NULL) == FSIMG_OK);
		EXPECT(!extent.hole && extent.blocks == MAP_REACH_BLOCKS,
		    "UFS%u contiguous indirect run is capped at %u blocks, got %llu",
		    version, MAP_REACH_BLOCKS, (unsigned long long)extent.blocks);

		/*
		 * One map per one-block batch, as common delivery resolves it.
		 * Each covered block requires inspecting its data pointer, so
		 * the sum measures successful coalescing inspections, even when
		 * an indirect block is cached. Scanning every remaining suffix
		 * would make this sum quadratic. Count both halves to verify
		 * the bound as the sequential read grows.
		 */
		for (unsigned block = 0; block < blocks; block++) {
			uint64_t offset = (uint64_t)block * sizeof(bytes);

			CHECK(ufs_map(r.reader, &inode, block, &extent, NULL) == FSIMG_OK);
			CHECK(!extent.hole && extent.blocks > 0);
			pointer_work += extent.blocks;
			if (extent.blocks > max_extent)
				max_extent = extent.blocks;
			if (block + 1 == blocks / 2)
				half_work = pointer_work;
			CHECK(fsimg_reader_read_at(r.reader, offset, bytes,
			    sizeof(bytes), &transferred, NULL) == FSIMG_OK);
			for (size_t i = 0; i < sizeof(expected); i++)
				expected[i] = generated_byte(entries, 1, offset + i);
			EXPECT(transferred == sizeof(bytes) &&
			    bcmp(bytes, expected, sizeof(bytes)) == 0,
			    "UFS%u sequential block %u content", version, block);
		}
		EXPECT(max_extent <= MAP_REACH_BLOCKS,
		    "UFS%u every mapped extent is at most %u blocks, largest=%llu",
		    version, MAP_REACH_BLOCKS, (unsigned long long)max_extent);
		EXPECT(half_work <= (uint64_t)MAP_REACH_BLOCKS * (blocks / 2) &&
		    pointer_work <= (uint64_t)MAP_REACH_BLOCKS * blocks,
		    "UFS%u sequential pointer work is linear: half=%llu full=%llu, "
		    "at most %u per batch", version, (unsigned long long)half_work,
		    (unsigned long long)pointer_work, MAP_REACH_BLOCKS);
		generated_close(&r);
		ufs_gen_free(&image);
	}
}

/* An all-hole file reaches an absent double-indirect root as well as its
 * direct and single roots. It is readable but deliberately not an fsck
 * fixture: verification additionally requires an allocated final block. */
static void
test_reader_absent_indirect_roots(void)
{
	static const ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/child", .mode = 0100644,
		  .size = 0 }
	};

	for (unsigned version = 1; version <= 2; version++) {
		ufs_gen_image_t image;
		generated_reader_t r;
		const fsimg_entry_t *entry;
		unsigned pointers = version == 2 ? 512 : 1024;
		unsigned char *inode;
		uint64_t offsets[] = { 0, 12 * 4096, (12 + pointers) * UINT64_C(4096) };

		ufs_gen_build(&image, version, 1, entries, ARRAY_SIZE(entries), NULL, NULL);
		inode = generated_inode(&image, version, 3);
		put_le(inode + (version == 2 ? 16 : 8),
		    (12 + 1024 + 1) * UINT64_C(4096), 8);
		if (version == 2)
			generated_inode_rehash(&image, 3);
		CHECK(generated_open(&r, &image, NULL) == FSIMG_OK);
		CHECK(fsimg_reader_next(r.reader, &entry, NULL) == FSIMG_OK);
		for (size_t i = 0; i < ARRAY_SIZE(offsets); i++) {
			unsigned char bytes[513], zeros[513] = { 0 };
			size_t transferred;

			reader_cases++;
			CHECK(fsimg_reader_read_at(r.reader, offsets[i], bytes, sizeof(bytes),
			    &transferred, NULL) == FSIMG_OK);
			EXPECT(transferred == sizeof(bytes) && bcmp(bytes, zeros, sizeof(bytes)) == 0,
			    "UFS%u absent root level %zu gives zero bytes", version, i);
		}
		generated_close(&r);
		ufs_gen_free(&image);
	}
}

static void
test_generator_sparse_accounting(void)
{
	ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/zero", .mode = 0100644, .size = 3 * 4096 + 37,
		  .zero_blocks_are_holes = true }
	};

	for (unsigned version = 1; version <= 2; version++) {
		ufs_gen_image_t image;
		unsigned width = version == 2 ? 8 : 4;
		unsigned direct = version == 2 ? 112 : 40;
		unsigned blocks = version == 2 ? 24 : 104;
		unsigned group_fragment = version == 2 ? 160 : 48;
		unsigned free_map = version == 2 ? 184 : 190;
		unsigned char *inode, *bitmap;
		uint64_t address;

		ufs_gen_build(&image, version, 1, entries, ARRAY_SIZE(entries), NULL, NULL);
		inode = generated_inode(&image, version, 3);
		bitmap = image.bytes + group_fragment * 512 + free_map;
		for (unsigned slot = 0; slot < 3; slot++)
			EXPECT(generated_word(inode + direct + slot * width, width) == 0,
			    "UFS%u zero block %u is unallocated", version, slot);
		address = generated_word(inode + direct + 3 * width, width);
		CHECK(address != 0);
		EXPECT(generated_word(inode + blocks, width) == 1,
		    "UFS%u sparse tail holds one 512-byte sector", version);
		EXPECT((bitmap[address / 8] & (1u << (address % 8))) == 0,
		    "UFS%u tail is allocated in the fragment bitmap", version);
		EXPECT((bitmap[(address + 1) / 8] & (1u << ((address + 1) % 8))) != 0,
		    "UFS%u fragment after tail is free", version);
		ufs_gen_free(&image);
	}
}

/*
 * Walk every size, rather than following need: the next successful derivation
 * is an independent upper bound on every refusal since the preceding success.
 * The largest outstanding need suffices to check all those upper bounds.
 */
static void
test_small_volume_derivation(void)
{
	static const struct {
		int32_t fragment;
		int32_t block;
	} pairs[] = {
		{ .fragment = 512, .block = 4096 },
		{ .fragment = 1024, .block = 4096 },
		{ .fragment = 2048, .block = 4096 },
		{ .fragment = 4096, .block = 4096 },
		{ .fragment = 1024, .block = 8192 },
		{ .fragment = 2048, .block = 16384 },
		{ .fragment = 4096, .block = 32768 },
		{ .fragment = 8192, .block = 65536 },
		{ .fragment = 65536, .block = 65536 }
	};
	static const int32_t densities[] = { 0, 4096, 65536 };
	struct fs sb;
	char name[128];
	const char *what;
	int64_t need, largest_need, refused_size;
	int32_t density;
	uint32_t findings;
	fsimg_status_t status;

	for (size_t p = 0; p < ARRAY_SIZE(pairs); p++) {
		for (size_t d = 0; d < ARRAY_SIZE(densities); d++) {
			largest_need = 0;
			refused_size = 0;
			/* Finish at a success so no refusal lacks its upper bound. */
			for (int64_t size = 1; size <= 8192; size++) {
				snprintf(name, sizeof(name), "f=%d b=%d density=%d "
				    "fragments=%jd", pairs[p].fragment, pairs[p].block,
				    densities[d], (intmax_t)size);
				density = densities[d];
				what = NULL;
				status = fsimg_ufs_mkfs_geometry(&sb,
				    size * (pairs[p].fragment / 512), pairs[p].block,
				    pairs[p].fragment, &density, &need, &what);
				if (status != FSIMG_OK) {
					STATUS(status, FSIMG_ERANGE, what, NULL, name);
					EXPECT(need > size, "%s: refusal needs %jd (%s)",
					    name, (intmax_t)need,
					    what != NULL ? what : "no reason");
					if (need > largest_need) {
						largest_need = need;
						refused_size = size;
					}
					continue;
				}
				EXPECT(largest_need <= size,
				    "%s: refusal at %jd needed %jd, skipping this fit",
				    name, (intmax_t)refused_size,
				    (intmax_t)largest_need);
				largest_need = 0;
				findings = 0;
				status = fsimg_ufs_validate_sblock(&sb, UFS_SUPER_PRIMARY,
				    &findings, &what);
				/* The writer applies its eight-block floor after derivation. */
				if (sb.fs_size < 8 * sb.fs_frag)
					STATUS(status, FSIMG_ECORRUPT, what,
					    "fs->fs_size < 8 * fs->fs_frag", name);
				else
					STATUS(status, FSIMG_OK, what, NULL, name);
				EXPECT(findings == 0, "%s: validation findings %#x",
				    name, findings);
				if (size >= 4096)
					break;
			}
			EXPECT(largest_need == 0, "f=%d b=%d density=%d: "
			    "no derivation through 8192 bounds need %jd",
			    pairs[p].fragment, pairs[p].block, densities[d],
			    (intmax_t)largest_need);
		}
	}
}

/* Growth stopping at MINCYLGRPS groups on the step where the inode map
 * pushes the group header past its block keeps the previous group size,
 * so the derivation validates as FreeBSD's validate_sblock() requires.
 */
static void
test_derivation_header_fits_at_group_floor(void)
{
	static const struct {
		uint64_t	volume;
		int32_t		bsize;
		int32_t		fsize;
		int32_t		fpg;	/* after the last-group shrink */
	} cases[] = {
		{ 34225750016, 65536, 32768, 260864 },
		{ 54761029632, 65536, 65536, 208793 }
	};
	struct fs sb;
	char name[64];
	const char *what;
	int64_t need;
	int32_t density;
	uint32_t findings;
	fsimg_status_t status;

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		snprintf(name, sizeof(name), "%" PRIu64 " bytes b=%d f=%d",
		    cases[i].volume, cases[i].bsize, cases[i].fsize);
		density = 0;
		what = NULL;
		status = fsimg_ufs_mkfs_geometry(&sb,
		    (int64_t)(cases[i].volume / 512), cases[i].bsize,
		    cases[i].fsize, &density, &need, &what);
		STATUS(status, FSIMG_OK, what, NULL, name);
		if (status != FSIMG_OK)
			continue;
		findings = 0;
		status = fsimg_ufs_validate_sblock(&sb, UFS_SUPER_PRIMARY,
		    &findings, &what);
		STATUS(status, FSIMG_OK, what, NULL, name);
		EXPECT(findings == 0, "%s: validation findings %#x", name,
		    findings);
		EXPECT(sb.fs_fpg == cases[i].fpg, "%s: %d fragments per group",
		    name, sb.fs_fpg);
	}
}

/* newfs's size checks run before its power-of-two test, which would
 * otherwise compute INT32_MIN - 1 for the most negative size.
 */
static void
test_derivation_refuses_negative_sizes(void)
{
	static const struct {
		int32_t	bsize;
		int32_t	fsize;
	} cases[] = {
		{ INT32_MIN, 4096 },
		{ 4096, INT32_MIN },
		{ INT32_MIN, INT32_MIN },
		{ -4096, 4096 }
	};
	struct fs sb;
	const char *what;
	int64_t need;
	fsimg_status_t status;
	int32_t density;

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		density = 0;
		what = NULL;
		/* A statement of its own: what is read only after the call. */
		status = fsimg_ufs_mkfs_geometry(&sb, 1 << 20, cases[i].bsize,
		    cases[i].fsize, &density, &need, &what);
		STATUS(status, FSIMG_EINVAL, what, "newfs would change",
		    "negative size");
	}
}

static void
test_real_fixtures(void)
{
	const char *root = getenv("FSIMG_UFS_FIXTURES");
	unsigned initial_fixtures = fixtures;

	if (root == NULL) {
		printf("SKIP: real images (set FSIMG_UFS_FIXTURES to fixture directory)\n");
		return;
	}
	scan_fixtures(root);
	EXPECT(fixtures > initial_fixtures, "fixture directory contains images");
}

/* The seed file's bytes: nonzero only in the blocks that start each mapping
 * level, so every other block is all zero and becomes a hole. With 4 KiB
 * blocks NINDIR is 1024 for UFS1 and 512 for UFS2. Block 12 starts single
 * indirection in both versions; block 12 + 512 starts UFS2's double
 * indirection and lies in UFS1's single block; block 12 + 1024 starts
 * UFS1's double indirection and lies in UFS2's double tree. Both versions
 * so map data through both indirect levels.
 */
static unsigned char
seed_byte(void *argument FSIMG_UNUSED, size_t index FSIMG_UNUSED,
    uint64_t offset)
{
	uint64_t block = offset / 4096;

	return (block == 0 || block == 12 || block == 12 + 512 ||
	    block == 12 + 1024 ? (unsigned char)(offset % 251 + 1) : 0);
}

/* Write ufs1.seed and ufs2.seed into directory for the fuzz target: compact
 * volumes with a directory, a sparse file through both indirect levels, a
 * hard link, an inline and a block-mapped symbolic link and, on UFS2, an
 * extended attribute. Each must pass complete payload verification first,
 * so the corpus starts from volumes the reader accepts whole.
 */
static void
emit_seeds(const char *directory)
{
	static const unsigned char xattr[16] = {
		16, 0, 0, 0, 1, 0, 1, 'a', 'v', 'a', 'l', 'u', 'e', 0, 0, 0
	};
	static const char long_link[] =
	    "dir/././././././././././././././././././././././././././././././"
	    "././././././././././././././././././././././././././././././file";
	enum { XATTR_ENTRY = 2 };
	ufs_gen_entry_t entries[] = {
		{ .path = "/", .mode = 0040755 },
		{ .path = "/dir", .mode = 0040755 },
		[XATTR_ENTRY] = { .path = "/dir/file", .mode = 0100644,
		  .size = (12 + 1024) * 4096 + 17,
		  .zero_blocks_are_holes = true },
		{ .path = "/short-link", .mode = 0120777,
		  .data = "dir/file", .size = 8 },
		{ .path = "/long-link", .mode = 0120777,
		  .data = long_link, .size = sizeof(long_link) - 1 },
		{ .path = "/alias", .mode = 0100644, .link_to = "/dir/file" }
	};
	ufs_gen_entry_t ufs2_entries[ARRAY_SIZE(entries)];
	const ufs_gen_entry_t *const variants[] = { entries, ufs2_entries };
	ufs_gen_image_t image;
	generated_reader_t reader;
	fsimg_verify_report_t report;
	char path[4096];
	FILE *file;
	int length;

	bcopy(entries, ufs2_entries, sizeof(entries));
	ufs2_entries[XATTR_ENTRY].xattrs = xattr;
	ufs2_entries[XATTR_ENTRY].xattr_size = sizeof(xattr);
	for (unsigned version = 1; version <= 2; version++) {
		ufs_gen_build_compact(&image, version, variants[version - 1],
		    ARRAY_SIZE(entries), seed_byte, NULL);
		CHECK(generated_open(&reader, &image, NULL) == FSIMG_OK);
		CHECK(fsimg_verify(reader.reader, FSIMG_VERIFY_PAYLOAD, &report,
		    NULL) == FSIMG_OK);
		CHECK(report.complete);
		generated_close(&reader);
		length = snprintf(path, sizeof(path), "%s/ufs%u.seed",
		    directory, version);
		CHECK(length > 0 && (size_t)length < sizeof(path));
		file = fopen(path, "wb");
		CHECK(file != NULL);
		CHECK(fwrite(image.bytes, 1, image.length, file) ==
		    image.length);
		CHECK(fclose(file) == 0);
		ufs_gen_free(&image);
	}
}

int
main(int argc, char **argv)
{
	static void (*const groups[])(void) = {
		test_candidates,
		test_parse_refusals_and_hashes,
		test_parse_modes_and_state,
		test_assumed_mode_validates_geometry,
		test_apple_primary_refusal,
		test_old_ufs1_copy,
		test_ufs2_copy_skips_refusals,
		test_copy_validates_claim,
		test_copy_checks_hash,
		test_validation_fatal_checks,
		test_validation_warning_replacements,
		test_oldfscompat,
		test_geometry_and_addresses,
		test_geometry_volume_overflow,
		test_ufs1_limit_and_stagger,
		test_geometry_stored_file_limit,
		test_geometry_signed_file_limit,
		test_group_layout,
		test_group_check,
		test_codecs_and_hashes,
		test_imported_fragment_and_block_helpers,
		test_cluster_summaries,
		test_small_volume_derivation,
		test_generated_fixtures,
		test_contiguous_map_bound_and_sequential_work,
		test_reader_empty_chunks_and_long_names,
		test_reader_absent_indirect_roots,
		test_generator_sparse_accounting,
		test_reader_directory_mutations,
		test_reader_directory_relationships,
		test_reader_inode_mutations,
		test_reader_symlinks,
		test_reader_attribute_areas,
		test_reader_open_mutations,
		test_derivation_refuses_negative_sizes,
		test_derivation_header_fits_at_group_floor,
		test_real_fixtures
	};

	if (argc == 3 && strcmp(argv[1], "--seed") == 0) {
		emit_seeds(argv[2]);
		return (0);
	}
	if (argc != 1) {
		fprintf(stderr, "usage: test-ufs [--seed DIRECTORY]\n");
		return (2);
	}
	for (size_t i = 0; i < ARRAY_SIZE(groups); i++)
		groups[i]();
	printf("test-ufs: %zu test groups, %u checks, %u fixtures, %u reader cases, %u failures\n",
	    ARRAY_SIZE(groups), checks, fixtures, reader_cases, failures);
	return (failures == 0 ? 0 : 1);
}
