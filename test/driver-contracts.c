/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <sys/types.h>
#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "apfs-gen.h"
#include "contract.h"
#include "erofs-contract.h"
#include "hfsplus-gen.h"
#include "host.h"
#include "internal.h"
#include "meta.h"
#include "reader.h"
#include "ufs-gen.h"
#include "littlefs-gen.h"

/*
 * Common filesystem driver contracts.
 *
 * Each registered filesystem variant has one coverage profile: test facts
 * written here, independently of the production registry. The registry
 * decides which scenarios a profile owes (a write bit schedules the writer
 * scenarios); the profile and the scenario contracts decide every expected
 * answer. Each scenario is a plain function reading as setup, operation,
 * assertion and cleanup; nothing here knows a format beyond its profile.
 *
 * A profile with a materializer reads independently generated volumes of
 * the source tree; the others read the common writer's reproducible image.
 * Writer-produced fixtures are round-trip integration evidence: the
 * format-local tests, the Ruby models and the integration scripts with
 * other implementations keep that role.
 */

/* What a source entry's bytes are, and how the provider delivers them. */
typedef enum payload {
	PAYLOAD_NONE,		/* a directory, FIFO or format-owned entry */
	PAYLOAD_EMPTY,		/* provider source with no bytes */
	PAYLOAD_ZERO_SOURCE,	/* FSIMG_SOURCE_ZERO */
	PAYLOAD_PATTERN,	/* provider source, one DATA range */
	PAYLOAD_MIXED,		/* provider source: DATA, ZERO, DATA */
	PAYLOAD_ZERO_RANGE,	/* provider source that is one ZERO range */
	PAYLOAD_TARGET		/* a symbolic link's target text */
} payload_t;

#define MIXED_ZERO_START	70000u
#define MIXED_ZERO_END		140000u
#define LINK_TARGET		"target"

typedef struct contract_entry {
	const char	*path;
	fsimg_entry_kind_t kind;
	uint64_t	 size;
	payload_t	 payload;
} contract_entry_t;

/*
 * The common source tree every writer collects: an empty file, a zero
 * source, a provider file that is one ZERO range, an empty directory, a
 * mixed DATA/ZERO/DATA file and a nested file spanning several copy
 * batches. Each entry's identity is its provider ID, and a parent is
 * listed before its children.
 */
enum {
	ID_EMPTY = 1,
	ID_ZEROS,
	ID_SPARSE,
	ID_DIR,
	ID_EDIR,
	ID_MIXED,
	ID_SUB,
	ID_LARGE,
	ID_COUNT = ID_LARGE
};

static const contract_entry_t source_tree[] = {
	[ID_EMPTY - 1] = { .path = "/empty", .kind = FSIMG_ENTRY_FILE,
	    .payload = PAYLOAD_EMPTY },
	[ID_ZEROS - 1] = { .path = "/zeros", .kind = FSIMG_ENTRY_FILE,
	    .size = 70001, .payload = PAYLOAD_ZERO_SOURCE },
	[ID_SPARSE - 1] = { .path = "/sparse", .kind = FSIMG_ENTRY_FILE,
	    .size = 50000, .payload = PAYLOAD_ZERO_RANGE },
	[ID_DIR - 1] = { .path = "/dir", .kind = FSIMG_ENTRY_DIRECTORY },
	[ID_EDIR - 1] = { .path = "/dir/edir", .kind = FSIMG_ENTRY_DIRECTORY },
	[ID_MIXED - 1] = { .path = "/dir/mixed", .kind = FSIMG_ENTRY_FILE,
	    .size = 200000, .payload = PAYLOAD_MIXED },
	[ID_SUB - 1] = { .path = "/dir/sub", .kind = FSIMG_ENTRY_DIRECTORY },
	[ID_LARGE - 1] = { .path = "/dir/sub/large", .kind = FSIMG_ENTRY_FILE,
	    .size = 300000, .payload = PAYLOAD_PATTERN },
};

#define SOURCE_COUNT	(sizeof(source_tree) / sizeof(source_tree[0]))
_Static_assert(SOURCE_COUNT == ID_COUNT, "every source identity has an entry");
/* The provider ID of the entry a metadata case adds. */
#define META_ID		(SOURCE_COUNT + 1)
#define META_PATH	"/meta"
#define META_FILE_BYTES	1000u
#define PROVIDER_IDS	(META_ID + 1)

/*
 * A metadata case adds one entry at META_PATH to the common tree and
 * states, from the format and metadata contracts, what planning does with
 * it and what a reader decodes. losses counts fields; loss_mask is the
 * union of the fields the loss callbacks name. checked selects the
 * timestamp, owner and mode fields compared after reading back.
 */
typedef struct contract_metadata_case {
	const char	*id;
	fsimg_entry_kind_t kind;
	fsimg_metadata_t source;
	bool		 forbid_loss;	/* clear FSIMG_WRITE_ALLOW_LOSS */
	fsimg_status_t	 plan_status;
	uint64_t	 losses;
	uint32_t	 loss_mask;
	uint32_t	 checked;
	fsimg_metadata_t stored;
} contract_metadata_case_t;

/* The explicit creation settings a profile tests, applied after
 * fsimg_write_options_init() selects every other default. A writer that
 * refuses the all-zero identifier outside reproducible mode, which the
 * metadata cases use, names one in volume_uuid.
 */
typedef struct contract_write_setup {
	uint32_t	 flags;
	fsimg_byte_order_t byte_order;
	unsigned char	 volume_uuid[16];
} contract_write_setup_t;

typedef struct contract_fs_profile {
	const char	*id;
	const char	*format;
	bool		 coverage_profile;
	unsigned	 expected_capabilities;
	contract_write_setup_t write;
	/* Entries the format itself adds to every image. */
	const contract_entry_t *owned;
	size_t		 owned_count;
	const contract_metadata_case_t *metadata_cases;
	size_t		 metadata_case_count;
	uint64_t	 max_fixture_bytes;
	fsimg_status_t	(*materialize)(contract_volume_t *, fsimg_error_t *);
} contract_fs_profile_t;

#define ALL_CAPABILITIES	(FSIMG_CAP_READ | FSIMG_CAP_WRITE | FSIMG_CAP_VERIFY)
#define COUNT(array)		(sizeof(array) / sizeof((array)[0]))

/* 2000-01-01 00:00:00, an instant every format stores. */
#define Y2K			INT64_C(946684800)
#define TIME(s, ns, b, off)	{ .seconds = (s), .nanoseconds = (ns), \
	.precision_ns = 1, .basis = (b), .offset_minutes = (off) }

/*
 * FAT stores wall-clock calendar fields: modification at two seconds,
 * creation at 10 ms, access by date; owner, mode and the change time are
 * not stored, and links and FIFOs are not entry kinds
 * (design-fat-writer.md, design-fat-reader.md).
 */
static const contract_metadata_case_t fat_metadata[] = {
	{ .id = "wall-time-exact", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_MODIFIED | FSIMG_META_CREATED,
	    .modified = TIME(Y2K + 2, 0, FSIMG_TIME_WALL, 0),
	    .created = TIME(Y2K + 1, 250000000, FSIMG_TIME_WALL, 0) },
	    .plan_status = FSIMG_OK,
	    .checked = FSIMG_META_MODIFIED | FSIMG_META_CREATED,
	    .stored = { .modified = TIME(Y2K + 2, 0, FSIMG_TIME_WALL, 0),
	    .created = TIME(Y2K + 1, 250000000, FSIMG_TIME_WALL, 0) } },
	{ .id = "odd-second-rounds", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_MODIFIED,
	    .modified = TIME(Y2K + 3, 0, FSIMG_TIME_WALL, 0) },
	    .plan_status = FSIMG_OK, .losses = 1,
	    .loss_mask = FSIMG_META_MODIFIED, .checked = FSIMG_META_MODIFIED,
	    .stored = { .modified = TIME(Y2K + 2, 0, FSIMG_TIME_WALL, 0) } },
	{ .id = "utc-basis-lost", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_MODIFIED,
	    .modified = TIME(Y2K, 0, FSIMG_TIME_UTC, 0) },
	    .plan_status = FSIMG_OK, .losses = 1,
	    .loss_mask = FSIMG_META_MODIFIED, .checked = FSIMG_META_MODIFIED,
	    .stored = { .modified = TIME(Y2K, 0, FSIMG_TIME_WALL, 0) } },
	{ .id = "owner-omitted", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_OWNER | FSIMG_META_MODE,
	    .uid = 1000, .gid = 100, .mode = 0640 },
	    .plan_status = FSIMG_OK, .losses = 2,
	    .loss_mask = FSIMG_META_OWNER | FSIMG_META_MODE },
	{ .id = "loss-forbidden", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_OWNER, .uid = 1000 },
	    .forbid_loss = true, .plan_status = FSIMG_EUNSUPPORTED },
	{ .id = "loss-required", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_MODIFIED,
	    .required = FSIMG_META_MODIFIED,
	    .modified = TIME(Y2K + 3, 0, FSIMG_TIME_WALL, 0) },
	    .plan_status = FSIMG_EUNSUPPORTED },
	{ .id = "symlink-kind", .kind = FSIMG_ENTRY_SYMLINK,
	    .plan_status = FSIMG_EUNSUPPORTED },
	{ .id = "fifo-kind", .kind = FSIMG_ENTRY_FIFO,
	    .plan_status = FSIMG_EUNSUPPORTED },
};

/*
 * exFAT stores UTC instants with quarter-hour offsets; a known zero offset
 * reads back as UTC. Creation and modification have 10 ms resolution and
 * access two seconds (design-exfat.md, design-metadata-loss.md).
 */
static const contract_metadata_case_t exfat_metadata[] = {
	{ .id = "offset-time-exact", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_MODIFIED | FSIMG_META_CREATED,
	    .modified = TIME(Y2K, 120000000, FSIMG_TIME_OFFSET, 60),
	    .created = TIME(Y2K + 1, 0, FSIMG_TIME_UTC, 0) },
	    .plan_status = FSIMG_OK,
	    .checked = FSIMG_META_MODIFIED | FSIMG_META_CREATED,
	    .stored = {
	    .modified = TIME(Y2K, 120000000, FSIMG_TIME_OFFSET, 60),
	    .created = TIME(Y2K + 1, 0, FSIMG_TIME_UTC, 0) } },
	{ .id = "access-odd-second-rounds", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_ACCESSED,
	    .accessed = TIME(Y2K + 3, 0, FSIMG_TIME_UTC, 0) },
	    .plan_status = FSIMG_OK, .losses = 1,
	    .loss_mask = FSIMG_META_ACCESSED, .checked = FSIMG_META_ACCESSED,
	    .stored = { .accessed = TIME(Y2K + 2, 0, FSIMG_TIME_UTC, 0) } },
	{ .id = "owner-omitted", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_OWNER | FSIMG_META_CHANGED,
	    .uid = 1000, .gid = 100,
	    .changed = TIME(Y2K, 0, FSIMG_TIME_UTC, 0) },
	    .plan_status = FSIMG_OK, .losses = 2,
	    .loss_mask = FSIMG_META_OWNER | FSIMG_META_CHANGED },
	{ .id = "loss-forbidden", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_MODE, .mode = 0640 },
	    .forbid_loss = true, .plan_status = FSIMG_EUNSUPPORTED },
	{ .id = "loss-required", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_OWNER,
	    .required = FSIMG_META_OWNER, .uid = 1000 },
	    .plan_status = FSIMG_EUNSUPPORTED },
	{ .id = "symlink-kind", .kind = FSIMG_ENTRY_SYMLINK,
	    .plan_status = FSIMG_EUNSUPPORTED },
	{ .id = "fifo-kind", .kind = FSIMG_ENTRY_FIFO,
	    .plan_status = FSIMG_EUNSUPPORTED },
};

/*
 * QNX4 and QNX6 store the POSIX owner, permission bits and whole-second UTC
 * times of every kind; a fraction is dropped, not rounded, and is one loss.
 * QNX4 identifiers above 65534 are one owner loss. Neither stores generic
 * attributes (design-qnx4.md, design-qnx6.md, design-metadata-loss.md).
 */
#define QNX_EXACT_CASE { .id = "posix-exact", .kind = FSIMG_ENTRY_FILE, \
	.source = { .valid = FSIMG_META_OWNER | FSIMG_META_MODE | \
	FSIMG_META_MODIFIED, .uid = 1000, .gid = 100, .mode = 0640, \
	.modified = TIME(Y2K, 0, FSIMG_TIME_UTC, 0) }, \
	.plan_status = FSIMG_OK, .checked = FSIMG_META_OWNER | \
	FSIMG_META_MODE | FSIMG_META_MODIFIED, \
	.stored = { .uid = 1000, .gid = 100, .mode = 0640, \
	.modified = TIME(Y2K, 0, FSIMG_TIME_UTC, 0) } }
#define QNX_FRACTION_CASE { .id = "fraction-dropped", \
	.kind = FSIMG_ENTRY_FILE, .source = { .valid = FSIMG_META_MODIFIED, \
	.modified = TIME(Y2K, 999000000, FSIMG_TIME_UTC, 0) }, \
	.plan_status = FSIMG_OK, .losses = 1, .loss_mask = FSIMG_META_MODIFIED, \
	.checked = FSIMG_META_MODIFIED, \
	.stored = { .modified = TIME(Y2K, 0, FSIMG_TIME_UTC, 0) } }
#define QNX_KIND_CASES \
	{ .id = "symlink-kind", .kind = FSIMG_ENTRY_SYMLINK, \
	    .plan_status = FSIMG_OK }, \
	{ .id = "fifo-kind", .kind = FSIMG_ENTRY_FIFO, \
	    .plan_status = FSIMG_OK }
#define OMITTED_CASES(field) \
	{ .id = "unstored-field-omitted", .kind = FSIMG_ENTRY_FILE, \
	    .source = { .valid = (field), .attributes = FSIMG_ATTR_READONLY, \
	    .created = TIME(Y2K, 0, FSIMG_TIME_UTC, 0) }, \
	    .plan_status = FSIMG_OK, .losses = 1, .loss_mask = (field) }, \
	{ .id = "loss-forbidden", .kind = FSIMG_ENTRY_FILE, \
	    .source = { .valid = (field), .attributes = FSIMG_ATTR_READONLY, \
	    .created = TIME(Y2K, 0, FSIMG_TIME_UTC, 0) }, \
	    .forbid_loss = true, .plan_status = FSIMG_EUNSUPPORTED }, \
	{ .id = "loss-required", .kind = FSIMG_ENTRY_FILE, \
	    .source = { .valid = (field), .required = (field), \
	    .attributes = FSIMG_ATTR_READONLY, \
	    .created = TIME(Y2K, 0, FSIMG_TIME_UTC, 0) }, \
	    .plan_status = FSIMG_EUNSUPPORTED }

static const contract_metadata_case_t littlefs_metadata[] = {
	OMITTED_CASES(FSIMG_META_ATTRIBUTES),
	OMITTED_CASES(FSIMG_META_CREATED),
};

static const contract_metadata_case_t qnx6_metadata[] = {
	QNX_EXACT_CASE,
	QNX_FRACTION_CASE,
	QNX_KIND_CASES,
	OMITTED_CASES(FSIMG_META_ATTRIBUTES),
};

/* HFS Plus stores the same whole-second UTC and POSIX fields tested here,
 * with symbolic links and FIFOs, and omits DOS attributes.
 */
static const contract_metadata_case_t hfsplus_metadata[] = {
	QNX_EXACT_CASE,
	QNX_FRACTION_CASE,
	QNX_KIND_CASES,
	OMITTED_CASES(FSIMG_META_ATTRIBUTES),
};

/*
 * EROFS stores the owner, the permission bits and the modification time to
 * the nanosecond, with symbolic links and FIFOs. It omits the change time,
 * which the reader reports only for volumes without MTIME, and DOS
 * attributes (design-erofs.md, Metadata and defaults).
 */
static const contract_metadata_case_t erofs_metadata[] = {
	QNX_EXACT_CASE,
	{ .id = "fraction-kept", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_MODIFIED,
	    .modified = TIME(Y2K, 999000001, FSIMG_TIME_UTC, 0) },
	    .plan_status = FSIMG_OK, .checked = FSIMG_META_MODIFIED,
	    .stored = { .modified = TIME(Y2K, 999000001, FSIMG_TIME_UTC, 0) } },
	{ .id = "change-time-omitted", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_CHANGED,
	    .changed = TIME(Y2K, 0, FSIMG_TIME_UTC, 0) },
	    .plan_status = FSIMG_OK, .losses = 1,
	    .loss_mask = FSIMG_META_CHANGED },
	QNX_KIND_CASES,
	OMITTED_CASES(FSIMG_META_ATTRIBUTES),
};

/* APFS and UFS2 store all four UTC times to the nanosecond, 32-bit POSIX
 * owners and permission bits, symbolic links and FIFOs, and their writers
 * store no DOS attributes. These expectations are literal format facts.
 */
static const contract_metadata_case_t nanosecond_posix_metadata[] = {
	QNX_EXACT_CASE,
	{ .id = "four-nanosecond-times", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_CREATED | FSIMG_META_MODIFIED |
	    FSIMG_META_ACCESSED | FSIMG_META_CHANGED,
	    .created = TIME(Y2K, 123456789, FSIMG_TIME_UTC, 0),
	    .modified = TIME(Y2K + 1, 234567891, FSIMG_TIME_UTC, 0),
	    .accessed = TIME(Y2K + 2, 345678912, FSIMG_TIME_UTC, 0),
	    .changed = TIME(Y2K + 3, 456789123, FSIMG_TIME_UTC, 0) },
	    .plan_status = FSIMG_OK,
	    .checked = FSIMG_META_CREATED | FSIMG_META_MODIFIED |
	    FSIMG_META_ACCESSED | FSIMG_META_CHANGED,
	    .stored = {
	    .created = TIME(Y2K, 123456789, FSIMG_TIME_UTC, 0),
	    .modified = TIME(Y2K + 1, 234567891, FSIMG_TIME_UTC, 0),
	    .accessed = TIME(Y2K + 2, 345678912, FSIMG_TIME_UTC, 0),
	    .changed = TIME(Y2K + 3, 456789123, FSIMG_TIME_UTC, 0) } },
	{ .id = "wide-owner-and-mode", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_OWNER | FSIMG_META_MODE,
	    .uid = 70000, .gid = 70001, .mode = 0640 },
	    .plan_status = FSIMG_OK,
	    .checked = FSIMG_META_OWNER | FSIMG_META_MODE,
	    .stored = { .uid = 70000, .gid = 70001, .mode = 0640 } },
	QNX_KIND_CASES,
	OMITTED_CASES(FSIMG_META_ATTRIBUTES),
};

static const contract_metadata_case_t qnx4_metadata[] = {
	QNX_EXACT_CASE,
	QNX_FRACTION_CASE,
	{ .id = "wide-owner-once", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_OWNER, .uid = 70000,
	    .gid = 70001 },
	    .plan_status = FSIMG_OK, .losses = 1,
	    .loss_mask = FSIMG_META_OWNER },
	QNX_KIND_CASES,
	OMITTED_CASES(FSIMG_META_ATTRIBUTES),
};

/*
 * ImageFS stores owner, permission bits and a whole-second UTC
 * modification time; creation is not stored (design-ifs.md).
 */
static const contract_metadata_case_t ifs_metadata[] = {
	QNX_EXACT_CASE,
	QNX_FRACTION_CASE,
	QNX_KIND_CASES,
	OMITTED_CASES(FSIMG_META_CREATED),
};

/* Rock Ridge stores these POSIX values and kinds. Creation time is an
 * explicit writer loss even though the reader accepts it from TF.
 */
static const contract_metadata_case_t iso_metadata[] = {
	{ .id = "posix-exact", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_OWNER | FSIMG_META_MODE |
	    FSIMG_META_MODIFIED, .uid = 1000, .gid = 100, .mode = 0640,
	    .modified = TIME(Y2K, 0, FSIMG_TIME_UTC, 0) },
	    .plan_status = FSIMG_OK, .checked = FSIMG_META_OWNER |
	    FSIMG_META_MODE | FSIMG_META_MODIFIED,
	    .stored = { .uid = 1000, .gid = 100, .mode = 0640,
	    .modified = TIME(Y2K, 0, FSIMG_TIME_OFFSET, 0) } },
	{ .id = "fraction-dropped", .kind = FSIMG_ENTRY_FILE,
	    .source = { .valid = FSIMG_META_MODIFIED,
	    .modified = TIME(Y2K, 999000000, FSIMG_TIME_UTC, 0) },
	    .plan_status = FSIMG_OK, .losses = 1,
	    .loss_mask = FSIMG_META_MODIFIED, .checked = FSIMG_META_MODIFIED,
	    .stored = { .modified = TIME(Y2K, 0, FSIMG_TIME_OFFSET, 0) } },
	{ .id = "symlink-kind", .kind = FSIMG_ENTRY_SYMLINK,
	    .plan_status = FSIMG_OK },
	{ .id = "fifo-kind", .kind = FSIMG_ENTRY_FIFO,
	    .plan_status = FSIMG_OK },
	OMITTED_CASES(FSIMG_META_CREATED),
};

static const contract_entry_t qnx6_owned[] = {
	{ .path = "/.boot", .kind = FSIMG_ENTRY_DIRECTORY },
};

static const contract_entry_t qnx4_owned[] = {
	{ .path = "/.boot", .kind = FSIMG_ENTRY_FILE, .payload = PAYLOAD_EMPTY },
	{ .path = "/.altboot", .kind = FSIMG_ENTRY_FILE,
	    .payload = PAYLOAD_EMPTY },
};

#define WRITE_FLAGS	(FSIMG_WRITE_ALLOW_LOSS | FSIMG_WRITE_REPRODUCIBLE)
#define MIB		(UINT64_C(1) * 1024 * 1024)

/* FAT12, FAT16 and FAT32 are separate coverage keys although one
 * descriptor serves them; QNX6's big-endian byte order is an additional
 * profile beside its little-endian coverage profile, and APFS and UFS2
 * have an additional profile reading the writer's output.
 */
static fsimg_status_t materialize_apfs(contract_volume_t *, fsimg_error_t *);
static fsimg_status_t materialize_hfsplus(contract_volume_t *, fsimg_error_t *);
static fsimg_status_t materialize_hfsx(contract_volume_t *, fsimg_error_t *);
static fsimg_status_t materialize_iso(contract_volume_t *, fsimg_error_t *);
static fsimg_status_t materialize_erofs(contract_volume_t *, fsimg_error_t *);
static fsimg_status_t materialize_ufs1(contract_volume_t *, fsimg_error_t *);
static fsimg_status_t materialize_ufs2(contract_volume_t *, fsimg_error_t *);

static fsimg_status_t materialize_littlefs(contract_volume_t *, fsimg_error_t *);

static const contract_fs_profile_t fs_profiles[] = {
	{ .id = "littlefs", .format = "littlefs", .coverage_profile = true,
	    .metadata_cases = littlefs_metadata,
	    .metadata_case_count = COUNT(littlefs_metadata),
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS },
	    .materialize = materialize_littlefs, .max_fixture_bytes = 4 * MIB },
	{ .id = "littlefs-round-trip", .format = "littlefs",
	    .metadata_cases = littlefs_metadata,
	    .metadata_case_count = COUNT(littlefs_metadata),
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS }, .max_fixture_bytes = 4 * MIB },
	{ .id = "hfsplus", .format = "hfsplus", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS },
	    .metadata_cases = hfsplus_metadata,
	    .metadata_case_count = COUNT(hfsplus_metadata),
	    .materialize = materialize_hfsplus, .max_fixture_bytes = 2 * MIB },
	{ .id = "ufs1", .format = "ufs1", .coverage_profile = true,
	    .expected_capabilities = FSIMG_CAP_READ | FSIMG_CAP_VERIFY,
	    .materialize = materialize_ufs1, .max_fixture_bytes = 4 * MIB },
	{ .id = "ufs2", .format = "ufs2", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS, .volume_uuid = { 1 } },
	    .metadata_cases = nanosecond_posix_metadata,
	    .metadata_case_count = COUNT(nanosecond_posix_metadata),
	    .materialize = materialize_ufs2, .max_fixture_bytes = 4 * MIB },
	/* The reader scenarios on the writer's own output. */
	{ .id = "ufs2-round-trip", .format = "ufs2", .coverage_profile = false,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS, .volume_uuid = { 1 } },
	    .metadata_cases = nanosecond_posix_metadata,
	    .metadata_case_count = COUNT(nanosecond_posix_metadata),
	    .max_fixture_bytes = 4 * MIB },
	{ .id = "apfs", .format = "apfs", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS, .volume_uuid = { 1 } },
	    .metadata_cases = nanosecond_posix_metadata,
	    .metadata_case_count = COUNT(nanosecond_posix_metadata),
	    .materialize = materialize_apfs, .max_fixture_bytes = 8 * MIB },
	/* The reader scenarios on the writer's own output. */
	{ .id = "apfs-round-trip", .format = "apfs", .coverage_profile = false,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS, .volume_uuid = { 1 } },
	    .metadata_cases = nanosecond_posix_metadata,
	    .metadata_case_count = COUNT(nanosecond_posix_metadata),
	    .max_fixture_bytes = 8 * MIB },
	{ .id = "hfsx", .format = "hfsx", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS },
	    .metadata_cases = hfsplus_metadata,
	    .metadata_case_count = COUNT(hfsplus_metadata),
	    .materialize = materialize_hfsx, .max_fixture_bytes = 2 * MIB },
	/* The read volumes come from the independent generator. */
	{ .id = "erofs", .format = "erofs", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS, .volume_uuid = { 1 } },
	    .metadata_cases = erofs_metadata,
	    .metadata_case_count = COUNT(erofs_metadata),
	    .materialize = materialize_erofs, .max_fixture_bytes = 2 * MIB },
	{ .id = "iso9660", .format = "iso9660", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS },
	    .materialize = materialize_iso,
	    .metadata_cases = iso_metadata,
	    .metadata_case_count = COUNT(iso_metadata),
	    .max_fixture_bytes = MIB },
	{ .id = "fat12", .format = "fat12", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS },
	    .metadata_cases = fat_metadata,
	    .metadata_case_count = COUNT(fat_metadata),
	    .max_fixture_bytes = 4 * MIB },
	{ .id = "fat16", .format = "fat16", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS },
	    .metadata_cases = fat_metadata,
	    .metadata_case_count = COUNT(fat_metadata),
	    .max_fixture_bytes = 8 * MIB },
	{ .id = "fat32", .format = "fat32", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS },
	    .metadata_cases = fat_metadata,
	    .metadata_case_count = COUNT(fat_metadata),
	    .max_fixture_bytes = 64 * MIB },
	{ .id = "exfat", .format = "exfat", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS },
	    .metadata_cases = exfat_metadata,
	    .metadata_case_count = COUNT(exfat_metadata),
	    .max_fixture_bytes = 8 * MIB },
	{ .id = "qnx6-le", .format = "qnx6", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS,
	    .byte_order = FSIMG_BYTE_ORDER_LITTLE },
	    .owned = qnx6_owned, .owned_count = COUNT(qnx6_owned),
	    .metadata_cases = qnx6_metadata,
	    .metadata_case_count = COUNT(qnx6_metadata),
	    .max_fixture_bytes = 8 * MIB },
	{ .id = "qnx6-be", .format = "qnx6", .coverage_profile = false,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS,
	    .byte_order = FSIMG_BYTE_ORDER_BIG },
	    .owned = qnx6_owned, .owned_count = COUNT(qnx6_owned),
	    .metadata_cases = qnx6_metadata,
	    .metadata_case_count = COUNT(qnx6_metadata),
	    .max_fixture_bytes = 8 * MIB },
	{ .id = "qnx4", .format = "qnx4", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS },
	    .owned = qnx4_owned, .owned_count = COUNT(qnx4_owned),
	    .metadata_cases = qnx4_metadata,
	    .metadata_case_count = COUNT(qnx4_metadata),
	    .max_fixture_bytes = 8 * MIB },
	{ .id = "ifs", .format = "ifs", .coverage_profile = true,
	    .expected_capabilities = ALL_CAPABILITIES,
	    .write = { .flags = WRITE_FLAGS },
	    .metadata_cases = ifs_metadata,
	    .metadata_case_count = COUNT(ifs_metadata),
	    .max_fixture_bytes = 8 * MIB },
};

/*
 * The context settings a scenario needs; zero keeps the generous fixture
 * default. cache_pages bounds the metadata cache so scratch operations are
 * reached by a small workload.
 */
typedef struct ctx_setup {
	uint64_t	 memory_bytes;
	uint64_t	 scratch_bytes;
	uint64_t	 max_entries;
	uint64_t	 max_work;
	uint64_t	 max_output_bytes;
	uint32_t	 max_depth;
	uint32_t	 cache_pages;
} ctx_setup_t;

#define FIXTURE_MEMORY	(UINT64_C(64) * 1024 * 1024)

/*
 * One case's apparatus: a private directory that is also the scratch
 * directory, a context with the fixture's cancellation and loss hooks, and
 * the provider's observations and faults. Handles are NULL until acquired.
 */
typedef struct fixture {
	const contract_fs_profile_t *profile;
	contract_dir_t	 dir;
	fsimg_ctx_t	*ctx;
	fsimg_stats_t	 baseline;
	fsimg_writer_t	*writer;
	const contract_metadata_case_t *metadata;
	/* Provider observations. */
	uint64_t	 zero_range_reads;
	bool		 read_seen[PROVIDER_IDS];
	/* Provider faults; zero disables each. */
	uint64_t	 changed_id;
	bool		 changed_after_read;
	uint64_t	 eof_id;
	uint64_t	 fail_id;
	bool		 provider_fault_fired;
	/* Cancellation: polls counts calls, and cancel_at_poll stops one. */
	uint64_t	 polls;
	uint64_t	 cancel_at_poll;
	/* Loss callback observations. */
	uint64_t	 loss_calls;
	uint32_t	 loss_mask;
} fixture_t;

static const contract_entry_t *
source_entry(uint64_t id)
{
	CONTRACT_CHECK(id >= 1 && id <= SOURCE_COUNT);
	return (&source_tree[id - 1]);
}

/* Whether a provider entry's byte at offset lies in a ZERO range. */
static bool
zero_at(const contract_entry_t *entry, uint64_t offset)
{
	return (entry->payload == PAYLOAD_ZERO_RANGE ||
	    (entry->payload == PAYLOAD_MIXED && offset >= MIXED_ZERO_START &&
	    offset < MIXED_ZERO_END));
}

/* The independent oracle of a file's bytes: zero for zero sources and ZERO
 * ranges, the recipe pattern otherwise.
 */
static unsigned char
expected_byte(const contract_entry_t *entry, uint64_t identity,
    uint64_t offset)
{
	if (entry->payload == PAYLOAD_TARGET)
		return ((unsigned char)LINK_TARGET[offset]);
	if (entry->payload == PAYLOAD_ZERO_SOURCE || zero_at(entry, offset))
		return (0);
	return (contract_pattern(identity, offset));
}

/* Encode the common tree independently; zero-only sources are hole streams. */
static fsimg_status_t
materialize_apfs(contract_volume_t *volume, fsimg_error_t *error FSIMG_UNUSED)
{
	apfs_gen_volume_t *builder;
	unsigned char *image, *data;
	size_t length;

	builder = apfs_gen_volume_new();
	CONTRACT_CHECK(builder != NULL);
	for (size_t i = 0; i < SOURCE_COUNT; i++) {
		const contract_entry_t *entry = &source_tree[i];
		const char *component = strrchr(entry->path, '/') + 1;
		uint64_t parent = 2;
		size_t prefix = (size_t)(component - entry->path - 1);

		for (size_t j = 0; j < i; j++) {
			if (strlen(source_tree[j].path) == prefix &&
			    strncmp(source_tree[j].path, entry->path,
			    prefix) == 0)
				parent = 16 + j;
		}
		if (entry->kind == FSIMG_ENTRY_DIRECTORY) {
			CONTRACT_CHECK(apfs_gen_volume_directory(builder,
			    16 + i, parent, component));
			continue;
		}
		CONTRACT_CHECK(entry->kind == FSIMG_ENTRY_FILE);
		data = NULL;
		if (entry->size != 0 && entry->payload != PAYLOAD_ZERO_SOURCE &&
		    entry->payload != PAYLOAD_ZERO_RANGE) {
			data = malloc((size_t)entry->size);
			CONTRACT_CHECK(data != NULL);
			for (size_t j = 0; j < entry->size; j++)
				data[j] = expected_byte(entry, i + 1, j);
		}
		CONTRACT_CHECK(apfs_gen_volume_file(builder, 16 + i, parent,
		    component, data, (size_t)entry->size));
		free(data);
	}
	CONTRACT_CHECK(apfs_gen_volume_build(builder, &image, &length));
	contract_volume_init(volume, length, 0);
	bcopy(image, contract_volume_bytes(volume), length);
	free(image);
	apfs_gen_volume_free(builder);
	return (FSIMG_OK);
}

/* The independent generator encodes the common tree, including its exact
 * payload recipe. Catalog IDs are separate from the provider identities
 * used to generate bytes. Stored names are ASCII UTF-16 components.
 */
static fsimg_status_t
materialize_hfs(contract_volume_t *volume, bool hfsx)
{
	gen_object_t objects[SOURCE_COUNT];
	uint16_t names[SOURCE_COUNT][16];
	unsigned char *payloads[SOURCE_COUNT];
	gen_plan_t plan;
	gen_image_t image;

	bzero(objects, sizeof(objects));
	bzero(payloads, sizeof(payloads));
	for (size_t i = 0; i < SOURCE_COUNT; i++) {
		const contract_entry_t *entry = &source_tree[i];
		const char *component = strrchr(entry->path, '/') + 1;
		gen_object_t *object = &objects[i];

		object->name = names[i];
		object->units = strlen(component);
		CONTRACT_CHECK(object->units <= COUNT(names[i]));
		for (size_t j = 0; j < object->units; j++)
			names[i][j] = (unsigned char)component[j];
		object->id = 16 + i;
		object->parent = 2;
		if (i == ID_EDIR - 1 || i == ID_MIXED - 1 || i == ID_SUB - 1)
			object->parent = 16 + ID_DIR - 1;
		if (i == ID_LARGE - 1)
			object->parent = 16 + ID_SUB - 1;
		object->type = entry->kind == FSIMG_ENTRY_DIRECTORY ? 1 : 2;
		object->mode = object->type == 1 ? 0040755 : 0100644;
		object->data_size = entry->size;
		if (entry->size == 0)
			continue;
		payloads[i] = malloc((size_t)entry->size);
		CONTRACT_CHECK(payloads[i] != NULL);
		for (size_t j = 0; j < entry->size; j++)
			payloads[i][j] = expected_byte(entry, i + 1, j);
		object->data = payloads[i];
	}
	gen_plan_init(&plan);
	plan.verification = true;
	plan.hfsx = hfsx;
	plan.compare_type = hfsx ? 0xbc : 0xcf;
	plan.objects = objects;
	plan.object_count = COUNT(objects);
	gen_build(&plan, &image);
	contract_volume_init(volume, image.length, 0);
	bcopy(image.bytes, contract_volume_bytes(volume), image.length);
	gen_free(&image);
	for (size_t i = 0; i < SOURCE_COUNT; i++)
		free(payloads[i]);
	return (FSIMG_OK);
}

static fsimg_status_t
materialize_hfsplus(contract_volume_t *volume,
    fsimg_error_t *error FSIMG_UNUSED)
{
	return (materialize_hfs(volume, false));
}

static fsimg_status_t
materialize_hfsx(contract_volume_t *volume, fsimg_error_t *error FSIMG_UNUSED)
{
	return (materialize_hfs(volume, true));
}

/* Independently encode the common tree for each UFS inode width. */
static unsigned char
ufs_source_byte(void *argument FSIMG_UNUSED, size_t index, uint64_t offset)
{
	return (expected_byte(&source_tree[index - 1], index, offset));
}

static fsimg_status_t
materialize_ufs(contract_volume_t *volume, unsigned version)
{
	ufs_gen_entry_t entries[SOURCE_COUNT + 1] = {
		{ .path = "/", .mode = 0040755 }
	};
	ufs_gen_image_t image;

	for (size_t i = 0; i < SOURCE_COUNT; i++) {
		entries[i + 1] = (ufs_gen_entry_t){
		    .path = source_tree[i].path,
		    .mode = source_tree[i].kind == FSIMG_ENTRY_DIRECTORY ?
		    0040755 : 0100644, .size = source_tree[i].size,
		    .zero_blocks_are_holes = source_tree[i].payload == PAYLOAD_ZERO_RANGE };
	}
	ufs_gen_build(&image, version, 1, entries, COUNT(entries),
	    ufs_source_byte, NULL);
	contract_volume_init(volume, image.length, 0);
	bcopy(image.bytes, contract_volume_bytes(volume), image.length);
	ufs_gen_free(&image);
	return (FSIMG_OK);
}

static fsimg_status_t
materialize_ufs1(contract_volume_t *volume, fsimg_error_t *error FSIMG_UNUSED)
{
	return (materialize_ufs(volume, 1));
}

static fsimg_status_t
materialize_ufs2(contract_volume_t *volume, fsimg_error_t *error FSIMG_UNUSED)
{
	return (materialize_ufs(volume, 2));
}

static fsimg_status_t
materialize_littlefs(contract_volume_t *volume, fsimg_error_t *error FSIMG_UNUSED)
{
	littlefs_gen_entry_t entries[SOURCE_COUNT + 1] = {
		{ .path = "/", .directory = true }
	};
	littlefs_gen_options_t options = {
		.config = { .version = 0x00020000, .block_size = 4096,
		    .block_count = 512 }, .entries_per_pair = 20, .super_pairs = 1
	};
	littlefs_gen_image_t image;

	for (size_t i = 0; i < SOURCE_COUNT; i++)
		entries[i + 1] = (littlefs_gen_entry_t){
		    .path = source_tree[i].path,
		    .directory = source_tree[i].kind == FSIMG_ENTRY_DIRECTORY,
		    .size = source_tree[i].size };
	littlefs_gen_build(&image, &options, entries, COUNT(entries),
	    ufs_source_byte, NULL);
	contract_volume_init(volume, image.length, 0);
	bcopy(image.bytes, contract_volume_bytes(volume), image.length);
	littlefs_gen_free(&image);
	return (FSIMG_OK);
}

/* The EROFS generator
 takes the common tree and its byte oracle. Files are
 * flat-inline, so the zero sources are stored as zero bytes: the format has
 * no holes.
 */
static unsigned char
erofs_source_byte(void *argument FSIMG_UNUSED, size_t index, uint64_t offset)
{
	return (expected_byte(&source_tree[index], index + 1, offset));
}

static fsimg_status_t
materialize_erofs(contract_volume_t *volume, fsimg_error_t *error FSIMG_UNUSED)
{
	erofs_source_t sources[SOURCE_COUNT];
	unsigned char *image;
	size_t length;

	for (size_t i = 0; i < SOURCE_COUNT; i++) {
		sources[i] = (erofs_source_t){ source_tree[i].path,
		    source_tree[i].kind == FSIMG_ENTRY_DIRECTORY,
		    source_tree[i].size };
	}
	image = erofs_contract_image(sources, SOURCE_COUNT, erofs_source_byte,
	    NULL, &length);
	contract_volume_init(volume, length, 0);
	bcopy(image, contract_volume_bytes(volume), length);
	free(image);
	return (FSIMG_OK);
}

/* An independent primary hierarchy for the common source tree. The
 * materializer owns no live library objects: the runner owns its bytes.
 * Blocks 16/17 are descriptors, 18/19 path tables, 20 the root; child
 * directories and file data follow. File bytes use the common oracle.
 */
static void
iso_contract_both(unsigned char *p, uint32_t value, unsigned width)
{
	for (unsigned i = 0; i < width; i++) {
		p[i] = value >> (8 * i);
		p[2 * width - 1 - i] = value >> (8 * i);
	}
}

static size_t
iso_contract_record(unsigned char *p, const void *name, size_t name_bytes,
    uint32_t block, uint32_t bytes, unsigned flags)
{
	size_t length = 33 + name_bytes + (name_bytes % 2 == 0);

	CONTRACT_CHECK(length <= 254);
	p[0] = length;
	iso_contract_both(p + 2, block, 4);
	iso_contract_both(p + 10, bytes, 4);
	p[25] = flags;
	iso_contract_both(p + 28, 1, 2);
	p[32] = name_bytes;
	bcopy(name, p + 33, name_bytes);
	return (length);
}

static fsimg_status_t
materialize_iso(contract_volume_t *volume, fsimg_error_t *error FSIMG_UNUSED)
{
	/* These extensionless names sort by bytes within each directory. */
	static const unsigned record_order[] = {
		ID_DIR, ID_EMPTY, ID_SPARSE, ID_ZEROS,
		ID_EDIR, ID_MIXED, ID_SUB, ID_LARGE
	};
	uint32_t blocks[SOURCE_COUNT], parents[SOURCE_COUNT];
	uint32_t next = 24, next_directory = 21;
	unsigned char *bytes, *p;
	size_t used[4] = { 68, 68, 68, 68 };
	unsigned char dot = 0, up = 1;

	/* Directory identity and parents are facts of the common tree. */
	for (size_t i = 0; i < SOURCE_COUNT; i++) {
		const contract_entry_t *entry = &source_tree[i];
		const char *slash = strrchr(entry->path, '/');

		parents[i] = 20;
		if (slash != entry->path) {
			for (size_t j = 0; j < i; j++) {
				if (strlen(source_tree[j].path) ==
				    (size_t)(slash - entry->path) &&
				    strncmp(source_tree[j].path, entry->path,
				    slash - entry->path) == 0)
					parents[i] = blocks[j];
			}
		}
		if (entry->kind == FSIMG_ENTRY_DIRECTORY) {
			blocks[i] = next_directory++;
		} else {
			blocks[i] = next;
			next += (entry->size + 2047) / 2048;
		}
	}
	CONTRACT_CHECK((uint64_t)next * 2048 <= MIB);
	contract_volume_init(volume, (uint64_t)next * 2048, 0);
	bytes = contract_volume_bytes(volume);
	p = bytes + 16 * 2048;
	p[0] = 1;
	bcopy("CD001", p + 1, 5);
	p[6] = 1;
	memset(p + 40, ' ', 32);
	iso_contract_both(p + 80, next, 4);
	iso_contract_both(p + 120, 1, 2);
	iso_contract_both(p + 124, 1, 2);
	iso_contract_both(p + 128, 2048, 2);
	iso_contract_both(p + 132, 46, 4);
	p[140] = 18;
	p[151] = 19;
	iso_contract_record(p + 156, &dot, 1, 20, 2048, 2);
	p[881] = 1;
	p = bytes + 17 * 2048;
	p[0] = 255;
	bcopy("CD001", p + 1, 5);
	p[6] = 1;
	p = bytes + 20 * 2048;
	iso_contract_record(p, &dot, 1, 20, 2048, 2);
	iso_contract_record(p + 34, &up, 1, 20, 2048, 2);
	for (size_t record = 0; record < COUNT(record_order); record++) {
		size_t i = record_order[record] - 1;
		const contract_entry_t *entry = &source_tree[i];
		const char *name = strrchr(entry->path, '/') + 1;
		unsigned dir = parents[i] - 20;
		bool directory = entry->kind == FSIMG_ENTRY_DIRECTORY;

		p = bytes + parents[i] * 2048 + used[dir];
		used[dir] += iso_contract_record(p, name, strlen(name), blocks[i],
		    directory ? 2048 : entry->size, directory ? 2 : 0);
		CONTRACT_CHECK(used[dir] <= 2048);
		if (directory) {
			p = bytes + blocks[i] * 2048;
			iso_contract_record(p, &dot, 1, blocks[i], 2048, 2);
			iso_contract_record(p + 34, &up, 1, parents[i], 2048, 2);
		} else {
			for (uint64_t offset = 0; offset < entry->size; offset++)
				bytes[(uint64_t)blocks[i] * 2048 + offset] =
				    expected_byte(entry, i + 1, offset);
		}
	}
	/* The root and three directory path records in each byte order. */
	for (unsigned order = 0; order < 2; order++) {
		size_t offset = 0;

		for (size_t i = 0; i <= SOURCE_COUNT; i++) {
			const contract_entry_t *entry = i == 0 ? NULL : &source_tree[i - 1];
			const char *name;
			uint32_t block, parent;
			size_t length;

			if (entry != NULL && entry->kind != FSIMG_ENTRY_DIRECTORY)
				continue;
			name = entry == NULL ? "" : strrchr(entry->path, '/') + 1;
			length = entry == NULL ? 1 : strlen(name);
			block = entry == NULL ? 20 : blocks[i - 1];
			parent = entry == NULL ? 1 : parents[i - 1] - 19;
			p = bytes + (18 + order) * 2048 + offset;
			p[0] = length;
			p[order == 0 ? 2 : 5] = block;
			p[order == 0 ? 6 : 7] = parent;
			if (entry != NULL)
				bcopy(name, p + 8, length);
			offset += 8 + length + length % 2;
		}
		CONTRACT_CHECK(offset == 46);
	}
	contract_volume_reset(volume);
	return (FSIMG_OK);
}

static fsimg_status_t
provider_validate(void *argument, uint64_t id, fsimg_error_t *error)
{
	fixture_t *fixture = argument;

	if (id == 0 || id != fixture->changed_id)
		return (FSIMG_OK);
	if (fixture->changed_after_read && !fixture->read_seen[id])
		return (FSIMG_OK);
	fixture->provider_fault_fired = true;
	return (fsimg_error_set(error, FSIMG_ESOURCE_CHANGED, 0,
	    FSIMG_OP_SOURCE, "contract source changed"));
}

static fsimg_status_t
provider_read(void *argument, uint64_t id, uint64_t offset, void *buffer,
    size_t length, size_t *transferred, fsimg_error_t *error FSIMG_UNUSED)
{
	fixture_t *fixture = argument;
	const contract_entry_t *entry;
	contract_entry_t meta;
	unsigned char *bytes = buffer;

	*transferred = 0;
	CONTRACT_CHECK(id >= 1 && id < PROVIDER_IDS);
	fixture->read_seen[id] = true;
	if (id == META_ID) {
		meta = (contract_entry_t){ .path = META_PATH,
		    .payload = fixture->metadata->kind == FSIMG_ENTRY_SYMLINK ?
		    PAYLOAD_TARGET : PAYLOAD_PATTERN };
		entry = &meta;
	} else
		entry = source_entry(id);
	/* Faults strike once the copy is under way. */
	if (offset >= 65536 && id == fixture->eof_id) {
		fixture->provider_fault_fired = true;
		return (FSIMG_OK);
	}
	if (offset >= 65536 && id == fixture->fail_id) {
		fixture->provider_fault_fired = true;
		return (FSIMG_EIO);
	}
	for (size_t i = 0; i < length; i++) {
		if (zero_at(entry, offset + i))
			fixture->zero_range_reads++;
		bytes[i] = expected_byte(entry, id, offset + i);
	}
	*transferred = length;
	return (FSIMG_OK);
}

static fsimg_status_t
provider_range(void *argument, uint64_t id, uint64_t offset,
    fsimg_range_t *range, fsimg_error_t *error FSIMG_UNUSED)
{
	const contract_entry_t *entry;
	uint64_t end;

	if (id == META_ID) {
		end = ((fixture_t *)argument)->metadata->kind ==
		    FSIMG_ENTRY_SYMLINK ? strlen(LINK_TARGET) : META_FILE_BYTES;
		CONTRACT_CHECK(offset < end);
		range->offset = offset;
		range->kind = FSIMG_RANGE_DATA;
		range->length = end - offset;
		return (FSIMG_OK);
	}
	entry = source_entry(id);
	end = entry->size;
	CONTRACT_CHECK(offset < end);
	if (entry->payload == PAYLOAD_MIXED && offset < MIXED_ZERO_START)
		end = MIXED_ZERO_START;
	else if (entry->payload == PAYLOAD_MIXED && offset < MIXED_ZERO_END)
		end = MIXED_ZERO_END;
	range->offset = offset;
	range->length = end - offset;
	range->kind = zero_at(entry, offset) ? FSIMG_RANGE_ZERO :
	    FSIMG_RANGE_DATA;
	return (FSIMG_OK);
}

static bool
cancelled(void *argument)
{
	fixture_t *fixture = argument;

	fixture->polls++;
	return (fixture->cancel_at_poll != 0 &&
	    fixture->polls >= fixture->cancel_at_poll);
}

static void
record_loss(void *argument, const char *path, uint32_t fields)
{
	fixture_t *fixture = argument;

	CONTRACT_CHECK(path != NULL && path[0] == '/');
	CONTRACT_CHECK(fields != 0);
	fixture->loss_calls++;
	fixture->loss_mask |= fields;
}

static void
fixture_open(fixture_t *fixture, const contract_fs_profile_t *profile,
    const ctx_setup_t *setup)
{
	static const ctx_setup_t defaults;
	fsimg_options_t options;
	fsimg_error_t error;

	if (setup == NULL)
		setup = &defaults;
	bzero(fixture, sizeof(*fixture));
	fixture->profile = profile;
	contract_dir_open(&fixture->dir);
	fsimg_options_init(&options);
	options.memory_bytes = setup->memory_bytes != 0 ? setup->memory_bytes :
	    FIXTURE_MEMORY;
	if (setup->scratch_bytes != 0)
		options.scratch_bytes = setup->scratch_bytes;
	if (setup->max_entries != 0)
		options.max_entries = setup->max_entries;
	options.max_work = setup->max_work;
	options.max_output_bytes = setup->max_output_bytes;
	if (setup->max_depth != 0)
		options.max_depth = setup->max_depth;
	options.max_open_files = 16;
	options.scratch_directory_fd = fixture->dir.fd;
	options.cancelled = cancelled;
	options.cancel_argument = fixture;
	options.loss = record_loss;
	options.loss_argument = fixture;
	CONTRACT_STATUS(fsimg_ctx_new(&options, &fixture->ctx, &error), FSIMG_OK,
	    &error);
	if (setup->cache_pages != 0)
		CONTRACT_STATUS(fsimg_test_meta_cache(fixture->ctx,
		    setup->cache_pages, &error), FSIMG_OK, &error);
	contract_baseline(fixture->ctx, &fixture->baseline);
}

/* Free the writer, prove every charge returned to the baseline, then
 * destroy the context and the (necessarily empty) directory.
 */
static void
fixture_close(fixture_t *fixture)
{
	contract_phase("cleanup", 0);
	fsimg_writer_free(fixture->writer);
	fixture->writer = NULL;
	contract_check_released(fixture->ctx, &fixture->baseline);
	fsimg_ctx_free(fixture->ctx);
	contract_dir_close(&fixture->dir);
}

static void
write_options(const fixture_t *fixture, fsimg_write_options_t *options)
{
	fsimg_write_options_init(options);
	options->flags = fixture->profile->write.flags;
	options->byte_order = fixture->profile->write.byte_order;
	bcopy(fixture->profile->write.volume_uuid, options->volume_uuid,
	    sizeof(options->volume_uuid));
}

static fsimg_status_t
add_entry(fixture_t *fixture, const contract_entry_t *entry, uint64_t id,
    const fsimg_metadata_t *metadata, fsimg_error_t *error)
{
	fsimg_entry_t record;
	fsimg_source_t source;

	bzero(&record, sizeof(record));
	record.path = entry->path;
	record.kind = entry->kind;
	record.size = entry->size;
	if (metadata != NULL)
		record.metadata = *metadata;
	if (entry->kind == FSIMG_ENTRY_DIRECTORY ||
	    entry->kind == FSIMG_ENTRY_FIFO)
		return (fsimg_writer_add(fixture->writer, &record, NULL, error));
	source.kind = entry->payload == PAYLOAD_ZERO_SOURCE ?
	    FSIMG_SOURCE_ZERO : FSIMG_SOURCE_PROVIDER;
	source.id = entry->payload == PAYLOAD_ZERO_SOURCE ? 0 : id;
	return (fsimg_writer_add(fixture->writer, &record, &source, error));
}

/* The entry a metadata case adds at META_PATH. */
static contract_entry_t
metadata_entry(const contract_metadata_case_t *test)
{
	contract_entry_t entry = { .path = META_PATH, .kind = test->kind };

	if (test->kind == FSIMG_ENTRY_FILE) {
		entry.size = META_FILE_BYTES;
		entry.payload = PAYLOAD_PATTERN;
	} else if (test->kind == FSIMG_ENTRY_SYMLINK) {
		entry.size = strlen(LINK_TARGET);
		entry.payload = PAYLOAD_TARGET;
	}
	return (entry);
}

/* Create the profile's writer and collect the common tree, plus a metadata
 * case's entry when one is given; the first failure is returned.
 */
static fsimg_status_t
writer_collect(fixture_t *fixture, const contract_metadata_case_t *test,
    fsimg_error_t *error)
{
	fsimg_write_options_t options;
	fsimg_source_ops_t source_ops;
	contract_entry_t meta;
	fsimg_status_t status;

	write_options(fixture, &options);
	/* Reproducible mode substitutes its epoch for present timestamps,
	 * itself a loss on FAT (design-fat-writer.md); metadata cases test
	 * the values they supply.
	 */
	if (test != NULL) {
		options.flags &= ~FSIMG_WRITE_REPRODUCIBLE;
		if (test->forbid_loss)
			options.flags &= ~FSIMG_WRITE_ALLOW_LOSS;
	}
	fixture->metadata = test;
	status = fsimg_writer_new(fixture->ctx, fixture->profile->format,
	    &options, &fixture->writer, error);
	if (status != FSIMG_OK)
		return (status);
	fsimg_source_ops_init(&source_ops);
	source_ops.validate = provider_validate;
	source_ops.read_at = provider_read;
	source_ops.next_range = provider_range;
	status = fsimg_writer_set_sources(fixture->writer, &source_ops, fixture,
	    error);
	for (uint64_t id = 1; id <= SOURCE_COUNT && status == FSIMG_OK; id++)
		status = add_entry(fixture, source_entry(id), id, NULL, error);
	if (status == FSIMG_OK && test != NULL) {
		meta = metadata_entry(test);
		status = add_entry(fixture, &meta, META_ID, &test->source, error);
	}
	return (status);
}

static void
writer_ready(fixture_t *fixture)
{
	fsimg_error_t error;

	CONTRACT_STATUS(writer_collect(fixture, NULL, &error), FSIMG_OK, &error);
}

/* Plan, and allocate a volume of the planned length within the profile's
 * fixture ceiling, filled with fill.
 */
static void
plan_volume(fixture_t *fixture, contract_volume_t *volume, unsigned char fill)
{
	const fsimg_plan_t *plan;
	fsimg_plan_info_t info;
	fsimg_error_t error;

	contract_phase("plan", 0);
	CONTRACT_STATUS(fsimg_writer_plan(fixture->writer, &plan, &error),
	    FSIMG_OK, &error);
	CONTRACT_STATUS(fsimg_plan_get_info(plan, &info, &error), FSIMG_OK,
	    &error);
	CONTRACT_CHECK(info.volume_bytes != 0);
	CONTRACT_CHECK(info.volume_bytes <= fixture->profile->max_fixture_bytes);
	CONTRACT_CHECK(info.image.disk_bytes == info.volume_bytes);
	contract_volume_init(volume, info.volume_bytes, fill);
}

/* Emit into the volume through its slice. */
static fsimg_status_t
emit_into(fixture_t *fixture, contract_volume_t *volume, fsimg_error_t *error)
{
	fsimg_io_t *backing, *slice;
	fsimg_status_t status;

	slice = contract_volume_open(fixture->ctx, volume, true, &backing);
	contract_phase("emit", contract_run.fault);
	status = fsimg_writer_emit(fixture->writer, slice, error);
	contract_volume_close(slice, backing);
	return (status);
}

/*
 * A failed emission: the exact status, a released source handle and a
 * failed writer that refuses another attempt. An output the emission
 * reached is incomplete; one it reports absent was refused before any
 * byte or zero range reached it.
 */
static void
check_emit_failed(fixture_t *fixture, contract_volume_t *volume,
    fsimg_status_t status, fsimg_status_t expected, const fsimg_error_t *error)
{
	fsimg_error_t again;

	CONTRACT_STATUS(status, expected, error);
	if (error->output_state == FSIMG_OUTPUT_ABSENT)
		CONTRACT_CHECK(volume->writes == 0 && volume->zeroes == 0);
	else
		CONTRACT_CHECK(error->output_state == FSIMG_OUTPUT_INCOMPLETE);
	CONTRACT_CHECK(!contract_writer_source_active(fixture->writer));
	CONTRACT_CHECK(contract_writer_failed(fixture->writer));
	contract_volume_reset(volume);
	CONTRACT_STATUS(emit_into(fixture, volume, &again), FSIMG_ESTATE, &again);
	CONTRACT_CHECK(volume->writes == 0 && volume->zeroes == 0);
}

/*
 * Reading back. The expected tree is the common source tree plus the
 * entries the profile says the format adds; entries are matched by path,
 * so no iteration order is prescribed, duplicates fail and nothing may be
 * missing.
 */
typedef struct expected_tree {
	const contract_entry_t *entries[SOURCE_COUNT + 4];
	uint64_t	 identities[SOURCE_COUNT + 4];
	size_t		 count;
} expected_tree_t;

static void
expected_tree(const contract_fs_profile_t *profile, expected_tree_t *tree)
{
	bzero(tree, sizeof(*tree));
	for (size_t i = 0; i < SOURCE_COUNT; i++) {
		tree->entries[tree->count] = &source_tree[i];
		tree->identities[tree->count++] = i + 1;
	}
	CONTRACT_CHECK(profile->owned_count <= 4);
	for (size_t i = 0; i < profile->owned_count; i++) {
		tree->entries[tree->count] = &profile->owned[i];
		tree->identities[tree->count++] = 0;
	}
}

static size_t
expected_find(const expected_tree_t *tree, const char *path)
{
	for (size_t i = 0; i < tree->count; i++) {
		if (strcmp(tree->entries[i]->path, path) == 0)
			return (i);
	}
	fprintf(stderr, "unexpected entry %s\n", path);
	CONTRACT_CHECK(!"entry is expected");
	return (0);
}

/* Read the whole current file in odd-sized pieces and compare it. */
static void
check_content(fsimg_reader_t *reader, const contract_entry_t *entry,
    uint64_t identity)
{
	unsigned char buffer[7919];
	uint64_t offset;
	size_t length;
	fsimg_error_t error;

	for (offset = 0; offset < entry->size; offset += length) {
		CONTRACT_STATUS(fsimg_reader_read_at(reader, offset, buffer,
		    sizeof(buffer), &length, &error), FSIMG_OK, &error);
		CONTRACT_CHECK(length > 0 && length <= entry->size - offset);
		for (size_t i = 0; i < length; i++)
			CONTRACT_CHECK(buffer[i] ==
			    expected_byte(entry, identity, offset + i));
	}
	CONTRACT_STATUS(fsimg_reader_read_at(reader, entry->size, buffer,
	    sizeof(buffer), &length, &error), FSIMG_OK, &error);
	CONTRACT_CHECK(length == 0);
}

/* Traverse the reader to its end, checking every entry and its bytes. */
static void
check_tree(fsimg_reader_t *reader, const contract_fs_profile_t *profile)
{
	expected_tree_t tree;
	bool seen[SOURCE_COUNT + 4];
	const fsimg_entry_t *entry;
	fsimg_error_t error;
	fsimg_status_t status;
	size_t index;

	expected_tree(profile, &tree);
	bzero(seen, sizeof(seen));
	while ((status = fsimg_reader_next(reader, &entry, &error)) == FSIMG_OK) {
		index = expected_find(&tree, entry->path);
		CONTRACT_CHECK(!seen[index]);
		seen[index] = true;
		CONTRACT_CHECK(entry->kind == tree.entries[index]->kind);
		CONTRACT_CHECK(entry->size == tree.entries[index]->size);
		if (entry->kind == FSIMG_ENTRY_FILE)
			check_content(reader, tree.entries[index],
			    tree.identities[index]);
	}
	CONTRACT_STATUS(status, FSIMG_DONE, &error);
	CONTRACT_CHECK(entry == NULL);
	for (size_t i = 0; i < tree.count; i++)
		CONTRACT_CHECK(seen[i]);
}

/*
 * The materialized reader fixture: the common writer's reproducible image
 * of the source tree, made in its own context and directory. It is
 * round-trip evidence (see the file comment).
 */
static void
materialize(const contract_fs_profile_t *profile, contract_volume_t *volume)
{
	fixture_t fixture;
	fsimg_error_t error;

	contract_phase("materialize", 0);
	if (profile->materialize != NULL) {
		CONTRACT_STATUS(profile->materialize(volume, &error), FSIMG_OK,
		    &error);
		CONTRACT_CHECK(volume->length <= profile->max_fixture_bytes);
		return;
	}
	fixture_open(&fixture, profile, NULL);
	writer_ready(&fixture);
	plan_volume(&fixture, volume, 0);
	CONTRACT_STATUS(emit_into(&fixture, volume, &error), FSIMG_OK, &error);
	fixture_close(&fixture);
	contract_volume_reset(volume);
}

static fsimg_status_t
reader_open(fixture_t *fixture, fsimg_io_t *input, fsimg_reader_t **reader,
    fsimg_error_t *error)
{
	fsimg_read_options_t options;

	fsimg_read_options_init(&options);
	options.format = fixture->profile->format;
	return (fsimg_reader_open(fixture->ctx, input, &options, reader, error));
}

static uint64_t
count_kind(const contract_fs_profile_t *profile, fsimg_entry_kind_t kind,
    uint64_t *bytes)
{
	expected_tree_t tree;
	uint64_t count = 0;

	expected_tree(profile, &tree);
	if (bytes != NULL)
		*bytes = 0;
	for (size_t i = 0; i < tree.count; i++) {
		if (tree.entries[i]->kind != kind)
			continue;
		count++;
		if (bytes != NULL)
			*bytes += tree.entries[i]->size;
	}
	return (count);
}

/*
 * Scenario: empty and small tree, writer side. The common tree is emitted
 * into a clean volume and read back through the public reader: exact
 * names, kinds, lengths and bytes; ZERO ranges are never read.
 */
static void
writer_small_tree(const contract_fs_profile_t *profile)
{
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_io_t *backing, *slice;
	fsimg_reader_t *reader;
	fsimg_error_t error;

	if (!contract_begin(profile->id, "writer-small-tree"))
		return;
	fixture_open(&fixture, profile, NULL);
	writer_ready(&fixture);
	plan_volume(&fixture, &volume, 0);
	CONTRACT_STATUS(emit_into(&fixture, &volume, &error), FSIMG_OK, &error);
	CONTRACT_CHECK(fixture.zero_range_reads == 0);
	CONTRACT_CHECK(!contract_writer_source_active(fixture.writer));
	for (uint64_t id = 1; id <= SOURCE_COUNT; id++) {
		if (source_entry(id)->payload == PAYLOAD_EMPTY)
			CONTRACT_CHECK(!fixture.read_seen[id]);
	}

	contract_phase("read back", 0);
	slice = contract_volume_open(fixture.ctx, &volume, false, &backing);
	CONTRACT_STATUS(reader_open(&fixture, slice, &reader, &error), FSIMG_OK,
	    &error);
	check_tree(reader, profile);
	fsimg_reader_free(reader);
	contract_volume_close(slice, backing);
	fixture_close(&fixture);
	contract_volume_free(&volume);
	contract_end();
}

/*
 * Scenario: writer lifecycle. Planning seals collection, a repeated plan
 * returns the same object and information, emission happens once, and a
 * finished writer refuses further collection and emission.
 */
static void
writer_lifecycle(const contract_fs_profile_t *profile)
{
	static const contract_entry_t late = { .path = "/late",
	    .kind = FSIMG_ENTRY_DIRECTORY };
	fixture_t fixture;
	contract_volume_t volume;
	const fsimg_plan_t *first, *second;
	fsimg_plan_info_t first_info, second_info;
	fsimg_error_t error;

	if (!contract_begin(profile->id, "writer-lifecycle"))
		return;
	fixture_open(&fixture, profile, NULL);
	writer_ready(&fixture);
	plan_volume(&fixture, &volume, 0);
	CONTRACT_STATUS(fsimg_writer_plan(fixture.writer, &first, &error),
	    FSIMG_OK, &error);
	CONTRACT_STATUS(fsimg_writer_plan(fixture.writer, &second, &error),
	    FSIMG_OK, &error);
	CONTRACT_CHECK(first == second);
	CONTRACT_STATUS(fsimg_plan_get_info(first, &first_info, &error),
	    FSIMG_OK, &error);
	CONTRACT_STATUS(fsimg_plan_get_info(second, &second_info, &error),
	    FSIMG_OK, &error);
	CONTRACT_CHECK(bcmp(&first_info, &second_info, sizeof(first_info)) == 0);
	CONTRACT_CHECK(strcmp(first_info.format, profile->format) == 0);
	CONTRACT_CHECK(first_info.metadata_losses == 0);
	CONTRACT_CHECK(fixture.loss_calls == 0);

	contract_phase("collect after plan", 0);
	CONTRACT_STATUS(add_entry(&fixture, &late, 0, NULL, &error),
	    FSIMG_ESTATE, &error);
	CONTRACT_CHECK(!contract_writer_failed(fixture.writer));
	CONTRACT_STATUS(emit_into(&fixture, &volume, &error), FSIMG_OK, &error);

	contract_phase("emit again", 0);
	contract_volume_reset(&volume);
	CONTRACT_STATUS(emit_into(&fixture, &volume, &error), FSIMG_ESTATE,
	    &error);
	CONTRACT_CHECK(volume.writes == 0 && volume.zeroes == 0);
	CONTRACT_STATUS(add_entry(&fixture, &late, 0, NULL, &error),
	    FSIMG_ESTATE, &error);
	CONTRACT_STATUS(fsimg_writer_plan(fixture.writer, &second, &error),
	    FSIMG_OK, &error);
	CONTRACT_CHECK(second == first);
	fixture_close(&fixture);
	contract_volume_free(&volume);
	contract_end();
}

/*
 * Scenario: source consistency. A change is detected where no bytes move
 * (an empty file, a provider file of one ZERO range) and after bytes were
 * read; a provider that ends early or fails is an I/O failure. Each fails
 * the emission once, never yields an image, and leaves no source open.
 */
static void
writer_source_consistency(const contract_fs_profile_t *profile)
{
	static const struct {
		const char	*phase;
		uint64_t	 changed_id;
		bool		 changed_after_read;
		uint64_t	 eof_id;
		uint64_t	 fail_id;
		fsimg_status_t	 expected;
	} cases[] = {
		{ .phase = "changed empty source", .changed_id = ID_EMPTY,
		    .expected = FSIMG_ESOURCE_CHANGED },
		{ .phase = "changed zero-range source", .changed_id = ID_SPARSE,
		    .expected = FSIMG_ESOURCE_CHANGED },
		{ .phase = "changed after read", .changed_id = ID_LARGE,
		    .changed_after_read = true,
		    .expected = FSIMG_ESOURCE_CHANGED },
		{ .phase = "provider premature EOF", .eof_id = ID_LARGE,
		    .expected = FSIMG_EIO },
		{ .phase = "provider I/O failure", .fail_id = ID_MIXED,
		    .expected = FSIMG_EIO },
	};
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_error_t error;
	fsimg_status_t status;

	if (!contract_begin(profile->id, "writer-source-consistency"))
		return;
	for (size_t i = 0; i < COUNT(cases); i++) {
		fixture_open(&fixture, profile, NULL);
		writer_ready(&fixture);
		plan_volume(&fixture, &volume, 0xa5);
		contract_phase(cases[i].phase, 0);
		fixture.changed_id = cases[i].changed_id;
		fixture.changed_after_read = cases[i].changed_after_read;
		fixture.eof_id = cases[i].eof_id;
		fixture.fail_id = cases[i].fail_id;
		status = emit_into(&fixture, &volume, &error);
		if (!fixture.provider_fault_fired)
			fprintf(stderr, "%s: %s: status %d: %s\n",
			    profile->id, cases[i].phase, status, error.message);
		CONTRACT_CHECK(fixture.provider_fault_fired);
		check_emit_failed(&fixture, &volume, status, cases[i].expected,
		    &error);
		CONTRACT_CHECK(fixture.zero_range_reads == 0);
		fixture_close(&fixture);
		contract_volume_free(&volume);
	}
	contract_end();
}

/* Emit a fresh writer of the profile into volume; it must succeed. */
static void
emit_reference(const contract_fs_profile_t *profile, const ctx_setup_t *setup,
    contract_volume_t *volume, unsigned char fill)
{
	fixture_t fixture;
	fsimg_error_t error;

	fixture_open(&fixture, profile, setup);
	writer_ready(&fixture);
	plan_volume(&fixture, volume, fill);
	CONTRACT_STATUS(emit_into(&fixture, volume, &error), FSIMG_OK, &error);
	CONTRACT_CHECK(fixture.zero_range_reads == 0);
	fixture_close(&fixture);
}

static bool
same_image(contract_volume_t *left, contract_volume_t *right)
{
	return (left->length == right->length &&
	    bcmp(contract_volume_bytes(left), contract_volume_bytes(right),
	    (size_t)left->length) == 0);
}

/*
 * Scenario: defined output. Stale sink bytes cannot reach a successful
 * image: a clean sink, poisoned sinks with and without a zero-range
 * callback and a sink accepting only short transfers give identical bytes.
 * (Zero padding itself is the format-local checkers' assertion.)
 */
static void
writer_defined_output(const contract_fs_profile_t *profile)
{
	static const struct {
		const char	*phase;
		unsigned char	 fill;
		bool		 no_zero_range;
		size_t		 max_transfer;
	} sinks[] = {
		{ .phase = "poisoned sink", .fill = 0xa5 },
		{ .phase = "poisoned sink without zero_range", .fill = 0x5a,
		    .no_zero_range = true },
		{ .phase = "short transfers", .fill = 0xa5, .max_transfer = 1000 },
	};
	fixture_t fixture;
	contract_volume_t clean, volume;
	fsimg_error_t error;

	if (!contract_begin(profile->id, "writer-defined-output"))
		return;
	contract_phase("clean sink", 0);
	emit_reference(profile, NULL, &clean, 0);
	for (size_t i = 0; i < COUNT(sinks); i++) {
		fixture_open(&fixture, profile, NULL);
		writer_ready(&fixture);
		plan_volume(&fixture, &volume, sinks[i].fill);
		contract_phase(sinks[i].phase, 0);
		volume.no_zero_range = sinks[i].no_zero_range;
		volume.max_transfer = sinks[i].max_transfer;
		CONTRACT_STATUS(emit_into(&fixture, &volume, &error), FSIMG_OK,
		    &error);
		if (sinks[i].no_zero_range)
			CONTRACT_CHECK(volume.zeroes == 0);
		CONTRACT_CHECK(same_image(&clean, &volume));
		CONTRACT_CHECK(contract_volume_guards_intact(&volume));
		fixture_close(&fixture);
		contract_volume_free(&volume);
	}
	contract_volume_free(&clean);
	contract_end();
}

/* Read a published image file back from the fixture directory into a
 * volume of the same length, then remove it.
 */
static void
load_published(fixture_t *fixture, const char *name, contract_volume_t *volume,
    uint64_t length)
{
	struct stat st;
	unsigned char *bytes;
	uint64_t done;
	ssize_t count;
	int fd;

	fd = openat(fixture->dir.fd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	CONTRACT_CHECK(fd != -1);
	CONTRACT_CHECK(fstat(fd, &st) == 0 && S_ISREG(st.st_mode));
	CONTRACT_CHECK((uint64_t)st.st_size == length);
	contract_volume_init(volume, length, 0);
	bytes = contract_volume_bytes(volume);
	for (done = 0; done < length; done += (uint64_t)count) {
		count = read(fd, bytes + done, (size_t)(length - done));
		CONTRACT_CHECK(count > 0);
	}
	CONTRACT_CHECK(close(fd) == 0);
	CONTRACT_CHECK(unlinkat(fixture->dir.fd, name, 0) == 0);
}

/*
 * Scenario: reproducibility. Identical inputs and identifiers yield the
 * same bytes from independent contexts, from a metadata cache small
 * enough to page through scratch, and through the published-file sink.
 */
static void
writer_reproducibility(const contract_fs_profile_t *profile)
{
	static const ctx_setup_t small_cache = { .cache_pages = 2 };
	fixture_t fixture;
	contract_volume_t first, second;
	fsimg_error_t error;

	if (!contract_begin(profile->id, "writer-reproducibility"))
		return;
	contract_phase("first context", 0);
	emit_reference(profile, NULL, &first, 0);
	contract_phase("second context, small cache", 0);
	emit_reference(profile, &small_cache, &second, 0x5a);
	CONTRACT_CHECK(same_image(&first, &second));
	contract_volume_free(&second);

	contract_phase("published file sink", 0);
	fixture_open(&fixture, profile, NULL);
	writer_ready(&fixture);
	CONTRACT_STATUS(fsimg_writer_write_at(fixture.writer, fixture.dir.fd,
	    "image", &error), FSIMG_OK, &error);
	CONTRACT_CHECK(fixture.zero_range_reads == 0);
	load_published(&fixture, "image", &second, first.length);
	CONTRACT_CHECK(same_image(&first, &second));
	fixture_close(&fixture);
	contract_volume_free(&first);
	contract_volume_free(&second);
	contract_end();
}

/*
 * Scenario: sink failure. A write failing first, midway and last confirms
 * half its bytes and the error reports exactly that confirmed end; a write
 * making no progress, a zero-range failure and a flush failure each end the
 * emission with FSIMG_EIO. A sink of the wrong length and a read-only sink
 * are refused before any write.
 */
static void
writer_sink_failure(const contract_fs_profile_t *profile)
{
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_io_t *backing, *slice;
	fsimg_error_t error;
	fsimg_status_t status;
	uint64_t length, writes, points[3];

	if (!contract_begin(profile->id, "writer-sink-failure"))
		return;
	contract_phase("measure", 0);
	emit_reference(profile, NULL, &volume, 0);
	contract_volume_free(&volume);
	fixture_open(&fixture, profile, NULL);
	writer_ready(&fixture);
	plan_volume(&fixture, &volume, 0);
	CONTRACT_STATUS(emit_into(&fixture, &volume, &error), FSIMG_OK, &error);
	writes = volume.writes;
	fixture_close(&fixture);
	contract_volume_free(&volume);
	CONTRACT_CHECK(writes > 2);

	points[0] = 1;
	points[1] = writes / 2;
	points[2] = writes;
	for (size_t i = 0; i < 3; i++) {
		fixture_open(&fixture, profile, NULL);
		writer_ready(&fixture);
		plan_volume(&fixture, &volume, 0xa5);
		contract_phase("write failure", points[i]);
		volume.fail_write = points[i];
		status = emit_into(&fixture, &volume, &error);
		CONTRACT_CHECK(volume.fault_fired);
		CONTRACT_CHECK(error.offset_valid &&
		    error.offset == volume.confirmed_end);
		check_emit_failed(&fixture, &volume, status, FSIMG_EIO, &error);
		fixture_close(&fixture);
		contract_volume_free(&volume);
	}

	for (unsigned c = 0; c < 3; c++) {
		fixture_open(&fixture, profile, NULL);
		writer_ready(&fixture);
		plan_volume(&fixture, &volume, 0xa5);
		if (c == 0) {
			contract_phase("write without progress", writes / 2);
			volume.stall_write = writes / 2;
		} else if (c == 1) {
			contract_phase("zero-range failure", 1);
			volume.fail_zero = 1;
		} else {
			contract_phase("flush failure", 0);
			volume.fail_flush = true;
		}
		status = emit_into(&fixture, &volume, &error);
		CONTRACT_CHECK(volume.fault_fired);
		check_emit_failed(&fixture, &volume, status, FSIMG_EIO, &error);
		fixture_close(&fixture);
		contract_volume_free(&volume);
	}

	/* Preflight refusals, one cause each: a writable sink a sector
	 * longer than planned, and a read-only sink of the planned length.
	 * Nothing is written and the output is absent.
	 */
	for (unsigned c = 0; c < 2; c++) {
		fixture_open(&fixture, profile, NULL);
		writer_ready(&fixture);
		plan_volume(&fixture, &volume, 0xa5);
		length = volume.length;
		contract_volume_free(&volume);
		if (c == 0) {
			contract_phase("sink of the wrong length", 0);
			contract_volume_init(&volume, length + 512, 0xa5);
			slice = contract_volume_open(fixture.ctx, &volume, true,
			    &backing);
		} else {
			contract_phase("read-only sink", 0);
			contract_volume_init(&volume, length, 0xa5);
			slice = contract_volume_open(fixture.ctx, &volume, false,
			    &backing);
		}
		status = fsimg_writer_emit(fixture.writer, slice, &error);
		contract_volume_close(slice, backing);
		CONTRACT_STATUS(status, c == 0 ? FSIMG_EINVAL : FSIMG_EUNSUPPORTED,
		    &error);
		CONTRACT_CHECK(error.output_state == FSIMG_OUTPUT_ABSENT);
		CONTRACT_CHECK(volume.writes == 0 && volume.zeroes == 0);
		CONTRACT_CHECK(!contract_writer_source_active(fixture.writer));
		fixture_close(&fixture);
		contract_volume_free(&volume);
	}
	contract_end();
}

/* The phase of a writer operation a fault is armed for. */
typedef enum writer_phase {
	PHASE_COLLECT,
	PHASE_PLAN,
	PHASE_EMIT
} writer_phase_t;

static const char *const writer_phase_names[] = { "collect", "plan", "emit" };

typedef enum fault_kind {
	FAULT_ALLOCATION,
	FAULT_META_OPEN = FSIMG_META_OPEN,
	FAULT_META_RESIZE = FSIMG_META_RESIZE,
	FAULT_META_READ = FSIMG_META_READ,
	FAULT_META_WRITE = FSIMG_META_WRITE
} fault_kind_t;

static void
arm(fixture_t *fixture, fault_kind_t kind, uint64_t position)
{
	if (kind == FAULT_ALLOCATION)
		contract_arm_alloc(fixture->ctx, position);
	else
		contract_arm_meta(fixture->ctx, (int)kind, position);
}

static bool
fired(fixture_t *fixture, fault_kind_t kind)
{
	if (kind == FAULT_ALLOCATION)
		return (contract_alloc_fired(fixture->ctx));
	return (contract_meta_fired(fixture->ctx));
}

/*
 * One writer phase's library call, with the fault armed at position for
 * that call alone (zero arms nothing), not for the test's own adapters.
 * Emission writes into a poisoned volume of the planned length, which
 * this allocates; *hit says whether the armed fault fired.
 */
static fsimg_status_t
writer_phase_call(fixture_t *fixture, writer_phase_t phase, fault_kind_t kind,
    uint64_t position, contract_volume_t *volume, bool *hit,
    fsimg_error_t *error)
{
	const fsimg_plan_t *plan;
	fsimg_plan_info_t info;
	fsimg_io_t *backing, *slice;
	fsimg_status_t status;

	switch (phase) {
	case PHASE_COLLECT:
		arm(fixture, kind, position);
		status = writer_collect(fixture, NULL, error);
		break;
	case PHASE_PLAN:
		arm(fixture, kind, position);
		status = fsimg_writer_plan(fixture->writer, &plan, error);
		break;
	case PHASE_EMIT:
		CONTRACT_STATUS(fsimg_writer_plan(fixture->writer, &plan, error),
		    FSIMG_OK, error);
		CONTRACT_STATUS(fsimg_plan_get_info(plan, &info, error),
		    FSIMG_OK, error);
		contract_volume_init(volume, info.volume_bytes, 0xa5);
		slice = contract_volume_open(fixture->ctx, volume, true,
		    &backing);
		arm(fixture, kind, position);
		status = fsimg_writer_emit(fixture->writer, slice, error);
		*hit = position != 0 && fired(fixture, kind);
		arm(fixture, kind, 0);
		contract_volume_close(slice, backing);
		return (status);
	default:
		CONTRACT_CHECK(!"writer phase");
		return (FSIMG_EINVAL);
	}
	*hit = position != 0 && fired(fixture, kind);
	arm(fixture, kind, 0);
	return (status);
}

/*
 * One complete writer run: collection, planning, then emission into a
 * poisoned volume, with one fault armed at position in the named phase.
 * A run whose fault fired must fail with expected; one whose fault never
 * fired must succeed with the reference image. A failed plan leaves a
 * failed writer, and a failed emission is checked by check_emit_failed().
 * Resources return to the baseline on every outcome. Returns whether the
 * fault fired.
 */
static bool
writer_faulted_run(const contract_fs_profile_t *profile,
    const ctx_setup_t *setup, fault_kind_t kind, writer_phase_t phase,
    uint64_t position, fsimg_status_t expected, contract_volume_t *reference)
{
	fixture_t fixture;
	contract_volume_t volume;
	const fsimg_plan_t *plan;
	fsimg_error_t error;
	fsimg_status_t status = FSIMG_OK;
	writer_phase_t current;
	bool hit = false, fault_fired = false;

	fixture_open(&fixture, profile, setup);
	volume.bytes = NULL;
	for (current = PHASE_COLLECT; current <= PHASE_EMIT; current++) {
		contract_phase(writer_phase_names[current], position);
		status = writer_phase_call(&fixture, current, kind,
		    current == phase ? position : 0, &volume, &hit, &error);
		fault_fired = fault_fired || hit;
		if (status != FSIMG_OK)
			break;
	}
	contract_phase(writer_phase_names[phase], position);
	if (status == FSIMG_OK) {
		CONTRACT_CHECK(!fault_fired);
		CONTRACT_CHECK(same_image(reference, &volume));
	} else if (current == PHASE_EMIT) {
		check_emit_failed(&fixture, &volume, status,
		    fault_fired ? expected : FSIMG_OK, &error);
	} else {
		CONTRACT_STATUS(status, fault_fired ? expected : FSIMG_OK,
		    &error);
		if (current == PHASE_PLAN) {
			CONTRACT_CHECK(contract_writer_failed(fixture.writer));
			CONTRACT_STATUS(fsimg_writer_plan(fixture.writer, &plan,
			    &error), FSIMG_ESTATE, &error);
		}
	}
	contract_volume_free(&volume);
	fixture_close(&fixture);
	return (fault_fired);
}

/*
 * Sweep one fault kind over every position a phase reaches: each position
 * that fires fails with the fault's own status, and the first position
 * that does not fire is the unfaulted final run, which succeeds exactly.
 * No fired fault is accepted as success: these small fixtures reach no
 * documented bounded fallback (a refused optional metadata-cache chunk),
 * and one that became reachable needs a targeted case identifying it
 * before a sweep may accept its success. Returns the positions that fired.
 */
static uint64_t
writer_sweep(const contract_fs_profile_t *profile, const ctx_setup_t *setup,
    fault_kind_t kind, writer_phase_t phase, fsimg_status_t expected,
    contract_volume_t *reference)
{
	uint64_t position;

	for (position = 1; position <= CONTRACT_SWEEP_MAX; position++) {
		if (writer_faulted_run(profile, setup, kind, phase, position,
		    expected, reference))
			continue;
		if (getenv("CONTRACT_VERBOSE") != NULL)
			printf("%s %s fault %d: %llu positions\n", profile->id,
			    writer_phase_names[phase], kind,
			    (unsigned long long)position - 1);
		return (position - 1);
	}
	fprintf(stderr, "sweep exceeded %u positions\n", CONTRACT_SWEEP_MAX);
	CONTRACT_CHECK(position <= CONTRACT_SWEEP_MAX);
	return (0);
}

/* Scenario: allocation failure in each writer phase. */
static void
writer_allocation(const contract_fs_profile_t *profile)
{
	contract_volume_t reference;

	if (!contract_begin(profile->id, "writer-allocation"))
		return;
	emit_reference(profile, NULL, &reference, 0);
	/* Every phase allocates, so every sweep reaches some position. */
	for (writer_phase_t phase = PHASE_COLLECT; phase <= PHASE_EMIT; phase++)
		CONTRACT_CHECK(writer_sweep(profile, NULL, FAULT_ALLOCATION,
		    phase, FSIMG_ENOMEM, &reference) != 0);
	contract_volume_free(&reference);
	contract_end();
}

/*
 * Scenario: scratch failure. With a two-page metadata cache the small
 * tree pages through scratch, so each scratch operation is reached; every
 * injected failure is FSIMG_EIO with scratch released.
 */
static void
writer_scratch(const contract_fs_profile_t *profile)
{
	static const ctx_setup_t small_cache = { .cache_pages = 2 };
	static const fault_kind_t kinds[] = { FAULT_META_OPEN,
	    FAULT_META_RESIZE, FAULT_META_READ, FAULT_META_WRITE };
	contract_volume_t reference;
	uint64_t reached;

	if (!contract_begin(profile->id, "writer-scratch"))
		return;
	emit_reference(profile, &small_cache, &reference, 0);
	for (size_t k = 0; k < COUNT(kinds); k++) {
		reached = 0;
		for (writer_phase_t phase = PHASE_COLLECT; phase <= PHASE_EMIT;
		    phase++)
			reached += writer_sweep(profile, &small_cache, kinds[k],
			    phase, FSIMG_EIO, &reference);
		/* The small cache makes the workload reach every operation. */
		CONTRACT_CHECK(reached != 0);
	}
	contract_volume_free(&reference);
	contract_end();
}

/*
 * Scenario: writer cancellation, at the first poll of planning, the first
 * poll of emission, and the middle and last polls of emission.
 */
static void
writer_cancellation(const contract_fs_profile_t *profile)
{
	fixture_t fixture;
	contract_volume_t volume;
	const fsimg_plan_t *plan;
	fsimg_error_t error;
	uint64_t polls, points[3];

	if (!contract_begin(profile->id, "writer-cancellation"))
		return;
	contract_phase("measure", 0);
	fixture_open(&fixture, profile, NULL);
	writer_ready(&fixture);
	plan_volume(&fixture, &volume, 0);
	fixture.polls = 0;
	CONTRACT_STATUS(emit_into(&fixture, &volume, &error), FSIMG_OK, &error);
	polls = fixture.polls;
	fixture_close(&fixture);
	contract_volume_free(&volume);
	CONTRACT_CHECK(polls > 2);

	contract_phase("plan, first poll", 1);
	fixture_open(&fixture, profile, NULL);
	writer_ready(&fixture);
	fixture.polls = 0;
	fixture.cancel_at_poll = 1;
	CONTRACT_STATUS(fsimg_writer_plan(fixture.writer, &plan, &error),
	    FSIMG_ECANCELLED, &error);
	CONTRACT_CHECK(contract_writer_failed(fixture.writer));
	fixture_close(&fixture);

	points[0] = 1;
	points[1] = polls / 2;
	points[2] = polls;
	for (size_t i = 0; i < 3; i++) {
		fixture_open(&fixture, profile, NULL);
		writer_ready(&fixture);
		plan_volume(&fixture, &volume, 0xa5);
		contract_phase("emit", points[i]);
		fixture.polls = 0;
		fixture.cancel_at_poll = points[i];
		check_emit_failed(&fixture, &volume,
		    emit_into(&fixture, &volume, &error), FSIMG_ECANCELLED,
		    &error);
		fixture_close(&fixture);
		contract_volume_free(&volume);
	}
	contract_end();
}

/* Collect, plan and emit, returning the first failure. */
static fsimg_status_t
writer_whole_run(fixture_t *fixture, contract_volume_t *volume,
    bool *have_volume, fsimg_error_t *error)
{
	const fsimg_plan_t *plan;
	fsimg_plan_info_t info;
	fsimg_status_t status;

	*have_volume = false;
	status = writer_collect(fixture, NULL, error);
	if (status == FSIMG_OK)
		status = fsimg_writer_plan(fixture->writer, &plan, error);
	if (status != FSIMG_OK)
		return (status);
	CONTRACT_STATUS(fsimg_plan_get_info(plan, &info, error), FSIMG_OK,
	    error);
	contract_volume_init(volume, info.volume_bytes, 0xa5);
	*have_volume = true;
	return (emit_into(fixture, volume, error));
}

/*
 * Scenario: writer limits. Each constrained resource is reached by the
 * small tree, and the refusal names that resource with an observation
 * beyond its limit. Planned writers kept live in one context exhaust a
 * shared memory or descriptor budget, so another handle cannot escape
 * aggregate accounting. Which resource wins depends on the plan's storage.
 */
#define LIVE_WRITERS_MAX	512
static void
writer_limits(const contract_fs_profile_t *profile)
{
	static const struct {
		const char	*phase;
		ctx_setup_t	 setup;
		fsimg_resource_t resource;
	} cases[] = {
		{ .phase = "entries", .setup = { .max_entries = 3 },
		    .resource = FSIMG_RESOURCE_ENTRIES },
		{ .phase = "work", .setup = { .max_work = 4 },
		    .resource = FSIMG_RESOURCE_WORK },
		{ .phase = "output", .setup = { .max_output_bytes = 4096 },
		    .resource = FSIMG_RESOURCE_OUTPUT },
		{ .phase = "scratch", .setup = { .scratch_bytes = 4096,
		    .cache_pages = 1 }, .resource = FSIMG_RESOURCE_SCRATCH },
	};
	static const ctx_setup_t smallest = { .memory_bytes = 16 * MIB };
	fsimg_writer_t *writers[LIVE_WRITERS_MAX];
	fixture_t fixture;
	contract_volume_t volume;
	const fsimg_plan_t *plan;
	fsimg_stats_t stats;
	fsimg_error_t error;
	size_t live;
	fsimg_status_t status;
	bool have_volume;

	if (!contract_begin(profile->id, "writer-limits"))
		return;
	for (size_t i = 0; i < COUNT(cases); i++) {
		contract_phase(cases[i].phase, 0);
		fixture_open(&fixture, profile, &cases[i].setup);
		status = writer_whole_run(&fixture, &volume, &have_volume, &error);
		CONTRACT_STATUS(status, FSIMG_ELIMIT, &error);
		CONTRACT_CHECK(error.resource == cases[i].resource);
		CONTRACT_CHECK(error.observed > error.limit);
		if (fixture.writer != NULL)
			CONTRACT_CHECK(contract_writer_failed(fixture.writer));
		if (have_volume)
			contract_volume_free(&volume);
		fixture_close(&fixture);
	}

	/* Retain plans until aggregate accounting refuses another handle.
	 * Scratch-backed plans can exhaust descriptors before memory.
	 */
	contract_phase("aggregate resources", 0);
	fixture_open(&fixture, profile, &smallest);
	for (live = 0; live < LIVE_WRITERS_MAX; live++) {
		fixture.writer = NULL;
		status = writer_collect(&fixture, NULL, &error);
		if (status == FSIMG_OK)
			status = fsimg_writer_plan(fixture.writer, &plan, &error);
		if (status != FSIMG_OK)
			break;
		writers[live] = fixture.writer;
	}
	CONTRACT_STATUS(status, FSIMG_ELIMIT, &error);
	CONTRACT_CHECK(error.resource == FSIMG_RESOURCE_MEMORY ||
	    error.resource == FSIMG_RESOURCE_DESCRIPTORS);
	CONTRACT_CHECK(error.observed > error.limit && live > 0);
	contract_baseline(fixture.ctx, &stats);
	CONTRACT_CHECK(stats.memory_peak <= smallest.memory_bytes);
	CONTRACT_CHECK(stats.descriptors_peak <= 16);
	for (size_t i = 0; i < live; i++)
		fsimg_writer_free(writers[i]);
	fixture_close(&fixture);
	contract_end();
}

/* The timestamp a FSIMG_META_* time field names. */
static const fsimg_timestamp_t *
timestamp_field(const fsimg_metadata_t *metadata, uint32_t field)
{
	switch (field) {
	case FSIMG_META_CREATED:
		return (&metadata->created);
	case FSIMG_META_MODIFIED:
		return (&metadata->modified);
	case FSIMG_META_ACCESSED:
		return (&metadata->accessed);
	case FSIMG_META_CHANGED:
		return (&metadata->changed);
	default:
		CONTRACT_CHECK(!"timestamp field");
		return (NULL);
	}
}

/* The decoded value of each checked field equals the profile's. */
static void
check_metadata(const contract_metadata_case_t *test, const fsimg_entry_t *entry)
{
	static const uint32_t times[] = { FSIMG_META_CREATED,
	    FSIMG_META_MODIFIED, FSIMG_META_ACCESSED, FSIMG_META_CHANGED };
	const fsimg_timestamp_t *actual, *expected;

	CONTRACT_CHECK((entry->metadata.valid & test->checked) == test->checked);
	for (size_t i = 0; i < COUNT(times); i++) {
		if ((test->checked & times[i]) == 0)
			continue;
		actual = timestamp_field(&entry->metadata, times[i]);
		expected = timestamp_field(&test->stored, times[i]);
		if (actual->seconds != expected->seconds ||
		    actual->nanoseconds != expected->nanoseconds ||
		    actual->basis != expected->basis ||
		    actual->offset_minutes != expected->offset_minutes)
			fprintf(stderr, "field 0x%x: %lld.%09u basis %d offset %d\n",
			    times[i], (long long)actual->seconds,
			    actual->nanoseconds, actual->basis,
			    actual->offset_minutes);
		CONTRACT_CHECK(actual->seconds == expected->seconds);
		CONTRACT_CHECK(actual->nanoseconds == expected->nanoseconds);
		CONTRACT_CHECK(actual->basis == expected->basis);
		CONTRACT_CHECK(actual->offset_minutes == expected->offset_minutes);
	}
	if ((test->checked & FSIMG_META_OWNER) != 0)
		CONTRACT_CHECK(entry->metadata.uid == test->stored.uid &&
		    entry->metadata.gid == test->stored.gid);
	if ((test->checked & FSIMG_META_MODE) != 0)
		CONTRACT_CHECK(entry->metadata.mode == test->stored.mode);
}

/* Find the metadata entry in a fresh reader and check it and its bytes. */
static void
read_back_metadata(fixture_t *fixture, contract_volume_t *volume,
    const contract_metadata_case_t *test)
{
	contract_entry_t meta = metadata_entry(test);
	fsimg_io_t *backing, *slice;
	fsimg_reader_t *reader;
	const fsimg_entry_t *entry;
	fsimg_error_t error;
	fsimg_status_t status;
	bool found = false;

	slice = contract_volume_open(fixture->ctx, volume, false, &backing);
	CONTRACT_STATUS(reader_open(fixture, slice, &reader, &error), FSIMG_OK,
	    &error);
	while ((status = fsimg_reader_next(reader, &entry, &error)) == FSIMG_OK) {
		if (strcmp(entry->path, META_PATH) != 0)
			continue;
		CONTRACT_CHECK(!found);
		found = true;
		CONTRACT_CHECK(entry->kind == test->kind);
		CONTRACT_CHECK(entry->size == meta.size);
		check_metadata(test, entry);
		if (meta.size != 0)
			check_content(reader, &meta, META_ID);
	}
	CONTRACT_STATUS(status, FSIMG_DONE, &error);
	CONTRACT_CHECK(found);
	fsimg_reader_free(reader);
	contract_volume_close(slice, backing);
}

/*
 * Scenario: metadata. Each profile case adds one entry to the common tree.
 * An accepted case has exactly its stated field count in the plan and the
 * context, callbacks naming exactly its fields, and decodes to its stated
 * values; a refused case fails planning naming the entry, with no count
 * and no callback.
 */
static void
writer_metadata(const contract_fs_profile_t *profile)
{
	const contract_metadata_case_t *test;
	fixture_t fixture;
	contract_volume_t volume;
	const fsimg_plan_t *plan;
	fsimg_plan_info_t info;
	fsimg_stats_t stats;
	fsimg_error_t error;
	fsimg_status_t status;

	if (!contract_begin(profile->id, "writer-metadata"))
		return;
	for (size_t i = 0; i < profile->metadata_case_count; i++) {
		test = &profile->metadata_cases[i];
		contract_phase(test->id, 0);
		fixture_open(&fixture, profile, NULL);
		CONTRACT_STATUS(writer_collect(&fixture, test, &error), FSIMG_OK,
		    &error);
		status = fsimg_writer_plan(fixture.writer, &plan, &error);
		CONTRACT_STATUS(status, test->plan_status, &error);
		contract_baseline(fixture.ctx, &stats);
		CONTRACT_CHECK(stats.metadata_losses == test->losses);
		CONTRACT_CHECK(fixture.loss_mask == test->loss_mask);
		CONTRACT_CHECK((fixture.loss_calls == 0) == (test->losses == 0));
		if (status != FSIMG_OK) {
			CONTRACT_CHECK(error.operation == FSIMG_OP_WRITER);
			CONTRACT_CHECK(strcmp(error.path, META_PATH) == 0);
			CONTRACT_CHECK(contract_writer_failed(fixture.writer));
			fixture_close(&fixture);
			continue;
		}
		CONTRACT_STATUS(fsimg_plan_get_info(plan, &info, &error),
		    FSIMG_OK, &error);
		CONTRACT_CHECK(info.metadata_losses == test->losses);
		CONTRACT_CHECK(info.volume_bytes <= profile->max_fixture_bytes);
		contract_volume_init(&volume, info.volume_bytes, 0xa5);
		CONTRACT_STATUS(emit_into(&fixture, &volume, &error), FSIMG_OK,
		    &error);
		contract_phase(test->id, 0);
		/* Emission neither counts nor reports the losses again. */
		contract_baseline(fixture.ctx, &stats);
		CONTRACT_CHECK(stats.metadata_losses == test->losses);
		read_back_metadata(&fixture, &volume, test);
		fixture_close(&fixture);
		contract_volume_free(&volume);
	}
	contract_end();
}

/*
 * Reader scenarios share one materialized volume per scenario; each run
 * opens a fresh context and reader on a read-only slice of it.
 */

/*
 * Scenario: reader lifecycle. Opening reports the profile's format and
 * capabilities with header scope; iteration ends with a stable DONE and
 * NULL; state errors before work (content of a directory, an offset past
 * the end) preserve the current entry and the reader.
 */
static void
reader_lifecycle(const contract_fs_profile_t *profile)
{
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_io_t *backing, *slice;
	fsimg_reader_t *reader;
	fsimg_volume_info_t info;
	fsimg_verify_report_t report;
	const fsimg_entry_t *entry;
	unsigned char byte;
	size_t length;
	fsimg_error_t error;
	fsimg_status_t status;
	bool saw_directory = false, saw_file = false;

	if (!contract_begin(profile->id, "reader-lifecycle"))
		return;
	materialize(profile, &volume);
	fixture_open(&fixture, profile, NULL);
	slice = contract_volume_open(fixture.ctx, &volume, false, &backing);
	contract_phase("open", 0);
	CONTRACT_STATUS(reader_open(&fixture, slice, &reader, &error), FSIMG_OK,
	    &error);
	CONTRACT_STATUS(fsimg_reader_get_info(reader, &info, &error), FSIMG_OK,
	    &error);
	CONTRACT_CHECK(strcmp(info.format, profile->format) == 0);
	/* An opened volume offers the reader's operations alone. */
	CONTRACT_CHECK(info.capabilities == (profile->expected_capabilities &
	    (FSIMG_CAP_READ | FSIMG_CAP_VERIFY)));
	CONTRACT_CHECK(info.scope == FSIMG_VALIDATION_HEADER);
	CONTRACT_CHECK((info.valid & FSIMG_VOLUME_GEOMETRY) != 0);
	CONTRACT_CHECK(info.volume_bytes == volume.length);

	contract_phase("content before iteration", 0);
	CONTRACT_STATUS(fsimg_reader_read_at(reader, 0, &byte, 1, &length,
	    &error), FSIMG_ESTATE, &error);

	contract_phase("iterate", 0);
	while ((status = fsimg_reader_next(reader, &entry, &error)) == FSIMG_OK) {
		if (entry->kind == FSIMG_ENTRY_DIRECTORY && !saw_directory) {
			saw_directory = true;
			CONTRACT_STATUS(fsimg_reader_read_at(reader, 0, &byte, 1,
			    &length, &error), FSIMG_ESTATE, &error);
			CONTRACT_CHECK(entry->kind == FSIMG_ENTRY_DIRECTORY);
		}
		if (entry->kind == FSIMG_ENTRY_FILE && entry->size > 1 &&
		    !saw_file) {
			saw_file = true;
			CONTRACT_STATUS(fsimg_reader_read_at(reader,
			    entry->size + 1, &byte, 1, &length, &error),
			    FSIMG_EINVAL, &error);
			CONTRACT_STATUS(fsimg_reader_read_at(reader, 0, &byte, 1,
			    &length, &error), FSIMG_OK, &error);
			CONTRACT_CHECK(length == 1);
		}
	}
	CONTRACT_STATUS(status, FSIMG_DONE, &error);
	CONTRACT_CHECK(entry == NULL && saw_directory && saw_file);
	contract_phase("after end", 0);
	CONTRACT_STATUS(fsimg_reader_next(reader, &entry, &error), FSIMG_DONE,
	    &error);
	CONTRACT_CHECK(entry == NULL);
	CONTRACT_STATUS(fsimg_reader_read_at(reader, 0, &byte, 1, &length,
	    &error), FSIMG_ESTATE, &error);
	CONTRACT_STATUS(fsimg_verify(reader, 0, &report, &error), FSIMG_ESTATE,
	    &error);
	CONTRACT_CHECK(!report.complete);
	fsimg_reader_free(reader);
	contract_volume_close(slice, backing);
	fixture_close(&fixture);
	contract_volume_free(&volume);
	contract_end();
}

/*
 * Scenario: empty and small tree, reader side, through a slice whose
 * backing callbacks record every access: exact entries and bytes, every
 * access inside the volume (checked as it happens), and canaries intact.
 */
static void
reader_small_tree(const contract_fs_profile_t *profile)
{
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_io_t *backing, *slice;
	fsimg_reader_t *reader;
	fsimg_error_t error;

	if (!contract_begin(profile->id, "reader-small-tree"))
		return;
	materialize(profile, &volume);
	fixture_open(&fixture, profile, NULL);
	slice = contract_volume_open(fixture.ctx, &volume, false, &backing);
	contract_phase("traverse", 0);
	CONTRACT_STATUS(reader_open(&fixture, slice, &reader, &error), FSIMG_OK,
	    &error);
	check_tree(reader, profile);
	fsimg_reader_free(reader);
	contract_volume_close(slice, backing);
	CONTRACT_CHECK(volume.reads > 0);
	CONTRACT_CHECK(contract_volume_guards_intact(&volume));
	fixture_close(&fixture);
	contract_volume_free(&volume);
	contract_end();
}

/*
 * Scenario: bounded volume, writer side. Emission into a slice with
 * canaries before and after touches only the volume: every backing call
 * was checked as it happened, and the guards survive.
 */
static void
writer_bounded_volume(const contract_fs_profile_t *profile)
{
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_error_t error;

	if (!contract_begin(profile->id, "writer-bounded-volume"))
		return;
	fixture_open(&fixture, profile, NULL);
	writer_ready(&fixture);
	plan_volume(&fixture, &volume, 0xa5);
	CONTRACT_STATUS(emit_into(&fixture, &volume, &error), FSIMG_OK, &error);
	CONTRACT_CHECK(volume.writes > 0);
	CONTRACT_CHECK(contract_volume_guards_intact(&volume));
	fixture_close(&fixture);
	contract_volume_free(&volume);
	contract_end();
}

/* Position the reader on path, which must exist. */
static const fsimg_entry_t *
reader_find(fsimg_reader_t *reader, const char *path)
{
	const fsimg_entry_t *entry;
	fsimg_error_t error;
	fsimg_status_t status;

	while ((status = fsimg_reader_next(reader, &entry, &error)) == FSIMG_OK) {
		if (strcmp(entry->path, path) == 0)
			return (entry);
	}
	CONTRACT_STATUS(status, FSIMG_OK, &error);
	return (NULL);
}

/*
 * Scenario: content delivery on the mixed file. Random reads, reads
 * clipped at the end, a read at the end and one past it, and ranges that
 * tile the logical file: DATA ranges carry the expected bytes, a ZERO range
 * reads as zeros.
 */
static void
reader_content(const contract_fs_profile_t *profile)
{
	const contract_entry_t *mixed = source_entry(ID_MIXED);
	static const uint64_t offsets[] = { 199999, 0, 70000 - 3, 139998,
	    65535, 131072, 1 };
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_io_t *backing, *slice;
	fsimg_reader_t *reader;
	const fsimg_entry_t *entry;
	fsimg_range_t range;
	unsigned char buffer[4096];
	uint64_t offset;
	size_t length;
	fsimg_error_t error;

	if (!contract_begin(profile->id, "reader-content"))
		return;
	CONTRACT_CHECK(mixed->payload == PAYLOAD_MIXED);
	materialize(profile, &volume);
	fixture_open(&fixture, profile, NULL);
	slice = contract_volume_open(fixture.ctx, &volume, false, &backing);
	CONTRACT_STATUS(reader_open(&fixture, slice, &reader, &error), FSIMG_OK,
	    &error);
	entry = reader_find(reader, mixed->path);
	CONTRACT_CHECK(entry->size == mixed->size);

	contract_phase("random reads", 0);
	for (size_t i = 0; i < COUNT(offsets); i++) {
		CONTRACT_STATUS(fsimg_reader_read_at(reader, offsets[i], buffer,
		    sizeof(buffer), &length, &error), FSIMG_OK, &error);
		CONTRACT_CHECK(length == (mixed->size - offsets[i] <
		    sizeof(buffer) ? mixed->size - offsets[i] : sizeof(buffer)));
		for (size_t k = 0; k < length; k++)
			CONTRACT_CHECK(buffer[k] ==
			    expected_byte(mixed, ID_MIXED, offsets[i] + k));
	}
	contract_phase("end of file", 0);
	CONTRACT_STATUS(fsimg_reader_read_at(reader, mixed->size, buffer,
	    sizeof(buffer), &length, &error), FSIMG_OK, &error);
	CONTRACT_CHECK(length == 0);
	CONTRACT_STATUS(fsimg_reader_read_at(reader, mixed->size + 1, buffer,
	    sizeof(buffer), &length, &error), FSIMG_EINVAL, &error);

	contract_phase("ranges", 0);
	for (offset = 0; offset < mixed->size; offset += range.length) {
		CONTRACT_STATUS(fsimg_reader_next_range(reader, offset, &range,
		    &error), FSIMG_OK, &error);
		CONTRACT_CHECK(range.offset == offset && range.length > 0);
		CONTRACT_CHECK(range.length <= mixed->size - offset);
		CONTRACT_CHECK(range.kind == FSIMG_RANGE_DATA ||
		    range.kind == FSIMG_RANGE_ZERO);
		if (range.kind == FSIMG_RANGE_ZERO) {
			for (uint64_t k = 0; k < range.length; k++)
				CONTRACT_CHECK(expected_byte(mixed, ID_MIXED,
				    offset + k) == 0);
		}
	}
	CONTRACT_STATUS(fsimg_reader_next_range(reader, mixed->size, &range,
	    &error), FSIMG_DONE, &error);
	fsimg_reader_free(reader);
	contract_volume_close(slice, backing);
	fixture_close(&fixture);
	contract_volume_free(&volume);
	contract_end();
}

/*
 * Open, traverse and read everything, returning the first failure. What
 * is delivered is checked as it arrives: every entry is expected and
 * unique, and every byte read is the expected byte. A traversal that ends
 * must have delivered the whole expected tree, so a failure cannot pass
 * as a short success.
 */
static fsimg_status_t
reader_whole_run(fixture_t *fixture, fsimg_io_t *slice, fsimg_error_t *error)
{
	expected_tree_t tree;
	bool seen[SOURCE_COUNT + 4];
	fsimg_reader_t *reader;
	const fsimg_entry_t *entry;
	unsigned char buffer[65536];
	uint64_t offset;
	size_t index, length;
	fsimg_status_t status;

	expected_tree(fixture->profile, &tree);
	bzero(seen, sizeof(seen));
	status = reader_open(fixture, slice, &reader, error);
	if (status != FSIMG_OK)
		return (status);
	while ((status = fsimg_reader_next(reader, &entry, error)) == FSIMG_OK) {
		index = expected_find(&tree, entry->path);
		CONTRACT_CHECK(!seen[index]);
		seen[index] = true;
		CONTRACT_CHECK(entry->kind == tree.entries[index]->kind &&
		    entry->size == tree.entries[index]->size);
		if (entry->kind != FSIMG_ENTRY_FILE)
			continue;
		for (offset = 0; offset < entry->size; offset += length) {
			status = fsimg_reader_read_at(reader, offset, buffer,
			    sizeof(buffer), &length, error);
			if (status != FSIMG_OK)
				break;
			CONTRACT_CHECK(length > 0);
			for (size_t i = 0; i < length; i++)
				CONTRACT_CHECK(buffer[i] == expected_byte(
				    tree.entries[index], tree.identities[index],
				    offset + i));
		}
		if (status != FSIMG_OK)
			break;
	}
	if (status == FSIMG_DONE) {
		for (size_t i = 0; i < tree.count; i++)
			CONTRACT_CHECK(seen[i]);
	} else {
		/* A fatal failure invalidates the reader. */
		CONTRACT_CHECK(status < 0);
		CONTRACT_STATUS(fsimg_reader_next(reader, &entry, NULL),
		    FSIMG_ESTATE, NULL);
	}
	fsimg_reader_free(reader);
	return (status == FSIMG_DONE ? FSIMG_OK : status);
}

/*
 * Scenario: reader transport faults. A backing read that fails, or ends
 * early although the volume advertised its length, is an I/O failure
 * (FSIMG_EIO), never a malformed-image result, at the first read, a
 * middle read and the last read of a complete traversal.
 */
static void
reader_transport(const contract_fs_profile_t *profile)
{
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_io_t *backing, *slice;
	fsimg_error_t error;
	uint64_t reads, points[3];

	if (!contract_begin(profile->id, "reader-transport"))
		return;
	materialize(profile, &volume);
	fixture_open(&fixture, profile, NULL);
	slice = contract_volume_open(fixture.ctx, &volume, false, &backing);
	CONTRACT_STATUS(reader_whole_run(&fixture, slice, &error), FSIMG_OK,
	    &error);
	reads = volume.reads;
	contract_volume_close(slice, backing);
	fixture_close(&fixture);
	CONTRACT_CHECK(reads > 2);

	points[0] = 1;
	points[1] = reads / 2;
	points[2] = reads;
	for (unsigned kind = 0; kind < 2; kind++) {
		for (size_t i = 0; i < 3; i++) {
			contract_volume_reset(&volume);
			if (kind == 0)
				volume.fail_read = points[i];
			else
				volume.eof_read = points[i];
			contract_run.fault = points[i];
			fixture_open(&fixture, profile, NULL);
			slice = contract_volume_open(fixture.ctx, &volume, false,
			    &backing);
			CONTRACT_STATUS(reader_whole_run(&fixture, slice, &error),
			    FSIMG_EIO, &error);
			CONTRACT_CHECK(volume.fault_fired);
			contract_volume_close(slice, backing);
			fixture_close(&fixture);
		}
	}
	contract_volume_free(&volume);
	contract_end();
}

/* The operation a reader fault sweep targets. */
typedef enum reader_operation {
	READ_TRAVERSE,
	READ_VERIFY,
	READ_EXTRACT
} reader_operation_t;

static const char *const reader_operation_names[] = { "traverse", "verify",
    "extract" };

static void remove_extracted(fixture_t *, const char *, bool);
static fsimg_status_t verify_run(fixture_t *, fsimg_io_t *, unsigned,
    fsimg_verify_report_t *, fsimg_error_t *);

static fsimg_status_t
extract_run(fixture_t *fixture, fsimg_io_t *slice, fsimg_error_t *error)
{
	fsimg_reader_t *reader;
	fsimg_extract_options_t options;
	fsimg_status_t status;

	status = reader_open(fixture, slice, &reader, error);
	if (status != FSIMG_OK)
		return (status);
	fsimg_extract_options_init(&options);
	status = fsimg_extract_at(reader, fixture->dir.fd, "out", &options,
	    error);
	fsimg_reader_free(reader);
	return (status);
}

static fsimg_status_t
reader_operation(fixture_t *fixture, fsimg_io_t *slice,
    reader_operation_t operation, fsimg_error_t *error)
{
	fsimg_verify_report_t report;

	if (operation == READ_TRAVERSE)
		return (reader_whole_run(fixture, slice, error));
	if (operation == READ_VERIFY)
		return (verify_run(fixture, slice, FSIMG_VERIFY_PAYLOAD,
		    &report, error));
	return (extract_run(fixture, slice, error));
}

/*
 * Sweep one fault kind over a reader operation, as writer_sweep() does:
 * every position that fires fails with expected, and the first unreached
 * position is the final run, whose result the operation checks in full.
 * Extraction output is checked and removed on every outcome.
 */
static uint64_t
reader_sweep(const contract_fs_profile_t *profile, contract_volume_t *volume,
    reader_operation_t operation, fault_kind_t kind, fsimg_status_t expected,
    const ctx_setup_t *setup)
{
	fixture_t fixture;
	fsimg_io_t *backing, *slice;
	fsimg_error_t error;
	fsimg_status_t status;
	uint64_t position;
	bool hit;

	for (position = 1; position <= CONTRACT_SWEEP_MAX; position++) {
		contract_phase(reader_operation_names[operation], position);
		fixture_open(&fixture, profile, setup);
		slice = contract_volume_open(fixture.ctx, volume, false, &backing);
		arm(&fixture, kind, position);
		status = reader_operation(&fixture, slice, operation, &error);
		hit = fired(&fixture, kind);
		arm(&fixture, kind, 0);
		contract_volume_close(slice, backing);
		if (operation == READ_EXTRACT)
			remove_extracted(&fixture, "out", status == FSIMG_OK);
		fixture_close(&fixture);
		contract_phase(reader_operation_names[operation], position);
		if (!hit) {
			CONTRACT_STATUS(status, FSIMG_OK, &error);
			if (getenv("CONTRACT_VERBOSE") != NULL)
				printf("%s %s fault %d: %llu positions\n",
				    profile->id,
				    reader_operation_names[operation], kind,
				    (unsigned long long)position - 1);
			return (position - 1);
		}
		CONTRACT_STATUS(status, expected, &error);
		if (operation == READ_EXTRACT && status != FSIMG_OK)
			CONTRACT_CHECK(error.output_state != FSIMG_OUTPUT_PUBLISHED);
	}
	fprintf(stderr, "sweep exceeded %u positions\n", CONTRACT_SWEEP_MAX);
	CONTRACT_CHECK(position <= CONTRACT_SWEEP_MAX);
	return (0);
}

/* Scenario: allocation and scratch failures across reader operations. */
static void
reader_faults(const contract_fs_profile_t *profile)
{
	static const ctx_setup_t small_cache = { .cache_pages = 2 };
	static const fault_kind_t meta_kinds[] = { FAULT_META_OPEN,
	    FAULT_META_RESIZE, FAULT_META_READ, FAULT_META_WRITE };
	contract_volume_t volume;
	uint64_t reached[COUNT(meta_kinds)];

	if (!contract_begin(profile->id, "reader-allocation-scratch"))
		return;
	materialize(profile, &volume);
	bzero(reached, sizeof(reached));
	for (reader_operation_t op = READ_TRAVERSE; op <= READ_EXTRACT; op++) {
		if (op == READ_VERIFY &&
		    (profile->expected_capabilities & FSIMG_CAP_VERIFY) == 0) {
			contract_not_applicable(profile->id, "verify-fault",
			    "format does not advertise verify");
			continue;
		}
		CONTRACT_CHECK(reader_sweep(profile, &volume, op,
		    FAULT_ALLOCATION, FSIMG_ENOMEM, NULL) != 0);
		for (size_t k = 0; k < COUNT(meta_kinds); k++)
			reached[k] += reader_sweep(profile, &volume, op,
			    meta_kinds[k], FSIMG_EIO, &small_cache);
	}
	/* The small cache makes some reader operation reach each one. */
	for (size_t k = 0; k < COUNT(meta_kinds); k++)
		CONTRACT_CHECK(reached[k] != 0);
	contract_volume_free(&volume);
	contract_end();
}

/*
 * Scenario: reader cancellation at the first poll and in the middle of
 * each reader operation.
 */
static void
reader_cancellation(const contract_fs_profile_t *profile)
{
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_io_t *backing, *slice;
	fsimg_error_t error;
	uint64_t polls;

	if (!contract_begin(profile->id, "reader-cancellation"))
		return;
	materialize(profile, &volume);
	for (reader_operation_t op = READ_TRAVERSE; op <= READ_EXTRACT; op++) {
		if (op == READ_VERIFY &&
		    (profile->expected_capabilities & FSIMG_CAP_VERIFY) == 0) {
			contract_not_applicable(profile->id, "verify-fault",
			    "format does not advertise verify");
			continue;
		}
		contract_phase(reader_operation_names[op], 0);
		fixture_open(&fixture, profile, NULL);
		slice = contract_volume_open(fixture.ctx, &volume, false,
		    &backing);
		CONTRACT_STATUS(reader_operation(&fixture, slice, op, &error),
		    FSIMG_OK, &error);
		polls = fixture.polls;
		contract_volume_close(slice, backing);
		if (op == READ_EXTRACT)
			remove_extracted(&fixture, "out", true);
		fixture_close(&fixture);
		CONTRACT_CHECK(polls > 1);
		for (uint64_t point = 1; point <= polls; point += polls / 2) {
			contract_phase(reader_operation_names[op], point);
			fixture_open(&fixture, profile, NULL);
			slice = contract_volume_open(fixture.ctx, &volume, false,
			    &backing);
			fixture.cancel_at_poll = point;
			CONTRACT_STATUS(reader_operation(&fixture, slice, op,
			    &error), FSIMG_ECANCELLED, &error);
			contract_volume_close(slice, backing);
			if (op == READ_EXTRACT)
				remove_extracted(&fixture, "out", false);
			fixture_close(&fixture);
		}
	}
	contract_volume_free(&volume);
	contract_end();
}

/*
 * Scenario: reader limits. The tree has more entries than three and a
 * depth of three, so both limits are reached during traversal.
 */
static void
reader_limits(const contract_fs_profile_t *profile)
{
	static const struct {
		const char	*phase;
		ctx_setup_t	 setup;
		fsimg_resource_t resource;
	} cases[] = {
		{ .phase = "entries", .setup = { .max_entries = 3 },
		    .resource = FSIMG_RESOURCE_ENTRIES },
		{ .phase = "depth", .setup = { .max_depth = 1 },
		    .resource = FSIMG_RESOURCE_DEPTH },
		{ .phase = "work", .setup = { .max_work = 4 },
		    .resource = FSIMG_RESOURCE_WORK },
	};
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_io_t *backing, *slice;
	fsimg_error_t error;

	if (!contract_begin(profile->id, "reader-limits"))
		return;
	materialize(profile, &volume);
	for (size_t i = 0; i < COUNT(cases); i++) {
		contract_phase(cases[i].phase, 0);
		fixture_open(&fixture, profile, &cases[i].setup);
		slice = contract_volume_open(fixture.ctx, &volume, false,
		    &backing);
		CONTRACT_STATUS(reader_whole_run(&fixture, slice, &error),
		    FSIMG_ELIMIT, &error);
		CONTRACT_CHECK(error.resource == cases[i].resource);
		CONTRACT_CHECK(error.observed > error.limit);
		contract_volume_close(slice, backing);
		fixture_close(&fixture);
	}
	contract_volume_free(&volume);
	contract_end();
}

/*
 * A successful report is complete for its scope, with the exact file,
 * directory (the implicit root included) and logical byte counts of the
 * expected tree; only the payload scope reads payload bytes.
 */
static void
check_report(const contract_fs_profile_t *profile, unsigned flags,
    const fsimg_verify_report_t *report)
{
	uint64_t bytes, files, directories;
	bool payload = (flags & FSIMG_VERIFY_PAYLOAD) != 0;

	files = count_kind(profile, FSIMG_ENTRY_FILE, &bytes);
	directories = count_kind(profile, FSIMG_ENTRY_DIRECTORY, NULL) + 1;
	CONTRACT_CHECK(report->complete);
	CONTRACT_CHECK(report->scope == (payload ? FSIMG_VALIDATION_PAYLOAD :
	    FSIMG_VALIDATION_STRUCTURAL));
	CONTRACT_CHECK(report->files == files);
	CONTRACT_CHECK(report->directories == directories);
	CONTRACT_CHECK(report->logical_bytes == bytes);
	CONTRACT_CHECK(report->omitted_entries == 0);
	if (payload)
		CONTRACT_CHECK(report->payload_bytes_read > 0 &&
		    report->payload_bytes_read <= bytes);
	else
		CONTRACT_CHECK(report->payload_bytes_read == 0);
}

static fsimg_status_t
verify_run(fixture_t *fixture, fsimg_io_t *slice, unsigned flags,
    fsimg_verify_report_t *report, fsimg_error_t *error)
{
	fsimg_reader_t *reader;
	fsimg_status_t status;

	status = reader_open(fixture, slice, &reader, error);
	if (status != FSIMG_OK)
		return (status);
	status = fsimg_verify(reader, flags, report, error);
	if (status != FSIMG_OK)
		CONTRACT_CHECK(!report->complete);
	else
		check_report(fixture->profile, flags, report);
	fsimg_reader_free(reader);
	return (status);
}

/*
 * Scenario: verification. A fresh reader per scope reports a complete
 * result with the exact file, directory (including the implicit root) and
 * logical byte counts; only the payload scope reads payload bytes. A
 * touched reader is refused, and a transport failure yields an incomplete
 * report.
 */
static void
reader_verify(const contract_fs_profile_t *profile)
{
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_io_t *backing, *slice;
	fsimg_reader_t *reader;
	const fsimg_entry_t *entry;
	fsimg_verify_report_t report;
	fsimg_error_t error;

	if (!contract_begin(profile->id, "reader-verify"))
		return;
	materialize(profile, &volume);
	for (unsigned payload = 0; payload < 2; payload++) {
		contract_phase(payload ? "payload" : "structural", 0);
		fixture_open(&fixture, profile, NULL);
		slice = contract_volume_open(fixture.ctx, &volume, false,
		    &backing);
		CONTRACT_STATUS(verify_run(&fixture, slice,
		    payload ? FSIMG_VERIFY_PAYLOAD : 0, &report, &error),
		    FSIMG_OK, &error);
		contract_volume_close(slice, backing);
		fixture_close(&fixture);
	}

	contract_phase("touched reader", 0);
	fixture_open(&fixture, profile, NULL);
	slice = contract_volume_open(fixture.ctx, &volume, false, &backing);
	CONTRACT_STATUS(reader_open(&fixture, slice, &reader, &error), FSIMG_OK,
	    &error);
	CONTRACT_STATUS(fsimg_reader_next(reader, &entry, &error), FSIMG_OK,
	    &error);
	CONTRACT_STATUS(fsimg_verify(reader, 0, &report, &error), FSIMG_ESTATE,
	    &error);
	CONTRACT_CHECK(!report.complete);
	fsimg_reader_free(reader);
	contract_volume_close(slice, backing);
	fixture_close(&fixture);

	contract_phase("transport failure", 0);
	fixture_open(&fixture, profile, NULL);
	slice = contract_volume_open(fixture.ctx, &volume, false, &backing);
	CONTRACT_STATUS(reader_open(&fixture, slice, &reader, &error), FSIMG_OK,
	    &error);
	volume.fail_read = volume.reads + 2;
	CONTRACT_STATUS(fsimg_verify(reader, FSIMG_VERIFY_PAYLOAD, &report,
	    &error), FSIMG_EIO, &error);
	CONTRACT_CHECK(volume.fault_fired && !report.complete);
	fsimg_reader_free(reader);
	contract_volume_close(slice, backing);
	fixture_close(&fixture);
	contract_volume_free(&volume);
	contract_end();
}

/* An extracted file holds exactly the entry's expected bytes. */
static void
check_extracted_file(int parent, const char *name, const contract_entry_t *entry,
    uint64_t identity)
{
	unsigned char buffer[8192];
	struct stat st;
	uint64_t offset;
	ssize_t count;
	int fd;

	fd = openat(parent, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	CONTRACT_CHECK(fd != -1);
	CONTRACT_CHECK(fstat(fd, &st) == 0 && S_ISREG(st.st_mode));
	CONTRACT_CHECK((uint64_t)st.st_size == entry->size);
	for (offset = 0; offset < entry->size; offset += (uint64_t)count) {
		count = read(fd, buffer, sizeof(buffer));
		CONTRACT_CHECK(count > 0);
		for (ssize_t i = 0; i < count; i++)
			CONTRACT_CHECK(buffer[i] ==
			    expected_byte(entry, identity, offset + (uint64_t)i));
	}
	CONTRACT_CHECK(close(fd) == 0);
}

/* Remove name beneath parent without following anything it holds, and
 * return how many objects, name included, were removed.
 */
static uint64_t
remove_tree_at(int parent, const char *name)
{
	struct stat st;
	DIR *stream;
	struct dirent *child;
	uint64_t removed = 1;
	int fd;

	CONTRACT_CHECK(fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) == 0);
	if (!S_ISDIR(st.st_mode)) {
		CONTRACT_CHECK(unlinkat(parent, name, 0) == 0);
		return (removed);
	}
	fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC |
	    O_NOFOLLOW);
	CONTRACT_CHECK(fd != -1);
	stream = fdopendir(fd);
	CONTRACT_CHECK(stream != NULL);
	while ((child = readdir(stream)) != NULL) {
		if (strcmp(child->d_name, ".") == 0 ||
		    strcmp(child->d_name, "..") == 0)
			continue;
		removed += remove_tree_at(dirfd(stream), child->d_name);
		rewinddir(stream);
	}
	CONTRACT_CHECK(closedir(stream) == 0);
	CONTRACT_CHECK(unlinkat(parent, name, AT_REMOVEDIR) == 0);
	return (removed);
}

/*
 * Remove what an extraction left at name in the fixture directory. A
 * successful extraction must hold exactly the expected tree, checked
 * entry by entry with its bytes as it is removed; an incomplete one is
 * removed without following anything it contains.
 */
static void
remove_extracted(fixture_t *fixture, const char *name, bool complete)
{
	expected_tree_t tree;
	struct stat st;
	char path[256];
	uint64_t removed;
	int count;

	if (fstatat(fixture->dir.fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
		CONTRACT_CHECK(errno == ENOENT && !complete);
		return;
	}
	if (complete) {
		expected_tree(fixture->profile, &tree);
		for (size_t i = 0; i < tree.count; i++) {
			count = snprintf(path, sizeof(path), "%s%s", name,
			    tree.entries[i]->path);
			CONTRACT_CHECK(count > 0 && (size_t)count < sizeof(path));
			/* Parents precede children in the tree, so each
			 * directory on this path was already seen to be a
			 * real directory, not a link to follow.
			 */
			CONTRACT_CHECK(fstatat(fixture->dir.fd, path, &st,
			    AT_SYMLINK_NOFOLLOW) == 0);
			if (tree.entries[i]->kind == FSIMG_ENTRY_DIRECTORY) {
				CONTRACT_CHECK(S_ISDIR(st.st_mode));
				continue;
			}
			check_extracted_file(fixture->dir.fd, path,
			    tree.entries[i], tree.identities[i]);
		}
	}
	removed = remove_tree_at(fixture->dir.fd, name);
	/* Exactly the expected tree and its root directory, nothing more. */
	if (complete)
		CONTRACT_CHECK(removed == tree.count + 1);
}

/*
 * Scenario: extraction through the driver-to-extractor seam. A complete
 * extraction creates the private destination holding exactly the expected
 * tree and bytes; the destination is never merged into; a transport
 * failure partway reports an unpublished, incomplete result.
 */
static void
reader_extraction(const contract_fs_profile_t *profile)
{
	struct stat st;
	fixture_t fixture;
	contract_volume_t volume;
	fsimg_io_t *backing, *slice;
	fsimg_error_t error;
	uint64_t reads;

	if (!contract_begin(profile->id, "reader-extraction"))
		return;
	materialize(profile, &volume);
	contract_phase("complete", 0);
	fixture_open(&fixture, profile, NULL);
	slice = contract_volume_open(fixture.ctx, &volume, false, &backing);
	CONTRACT_STATUS(extract_run(&fixture, slice, &error), FSIMG_OK, &error);
	reads = volume.reads;
	contract_phase("existing destination", 0);
	CONTRACT_STATUS(extract_run(&fixture, slice, &error), FSIMG_EEXISTS,
	    &error);
	contract_volume_close(slice, backing);
	remove_extracted(&fixture, "out", true);
	fixture_close(&fixture);

	/* The last read of the extraction comes after its destination
	 * exists, so the failure leaves private incomplete output.
	 */
	contract_phase("transport failure", reads);
	contract_volume_reset(&volume);
	volume.fail_read = reads;
	fixture_open(&fixture, profile, NULL);
	slice = contract_volume_open(fixture.ctx, &volume, false, &backing);
	CONTRACT_STATUS(extract_run(&fixture, slice, &error), FSIMG_EIO, &error);
	CONTRACT_CHECK(volume.fault_fired);
	CONTRACT_CHECK(error.output_state == FSIMG_OUTPUT_INCOMPLETE);
	contract_volume_close(slice, backing);
	CONTRACT_CHECK(fstatat(fixture.dir.fd, "out", &st,
	    AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode));
	remove_extracted(&fixture, "out", false);
	fixture_close(&fixture);
	contract_volume_free(&volume);
	contract_end();
}

/*
 * Registry reconciliation before any fixture runs: every advertised variant
 * has exactly one coverage profile; every profile names an advertised variant
 * and has a unique ID, and each declares the advertised capability mask.
 * Profiles also carry the fixture facts their capabilities oblige.
 */
static void
check_registry(void)
{
	fsimg_format_info_t info;
	fsimg_error_t error;
	size_t cursor = 0, coverage, advertised = 0;
	fsimg_status_t status;
	bool found;

	if (!contract_begin("registry", "reconcile"))
		return;
	while ((status = fsimg_format_next(&cursor, &info, &error)) == FSIMG_OK) {
		advertised++;
		coverage = 0;
		for (size_t i = 0; i < COUNT(fs_profiles); i++) {
			if (strcmp(fs_profiles[i].format, info.name) != 0)
				continue;
			CONTRACT_CHECK(fs_profiles[i].expected_capabilities ==
			    info.capabilities);
			coverage += fs_profiles[i].coverage_profile;
		}
		if (coverage != 1)
			fprintf(stderr, "format %s has %zu coverage profiles\n",
			    info.name, coverage);
		CONTRACT_CHECK(coverage == 1);
	}
	CONTRACT_STATUS(status, FSIMG_DONE, &error);
	CONTRACT_CHECK(advertised != 0);

	/* The source tree lists every parent before its children. */
	for (size_t i = 0; i < SOURCE_COUNT; i++) {
		const char *slash = strrchr(source_tree[i].path, '/');
		size_t parent = (size_t)(slash - source_tree[i].path);
		bool listed = parent == 0;

		for (size_t j = 0; j < i && !listed; j++)
			listed = strlen(source_tree[j].path) == parent &&
			    strncmp(source_tree[j].path, source_tree[i].path,
			    parent) == 0 &&
			    source_tree[j].kind == FSIMG_ENTRY_DIRECTORY;
		CONTRACT_CHECK(listed);
	}

	for (size_t i = 0; i < COUNT(fs_profiles); i++) {
		const contract_fs_profile_t *profile = &fs_profiles[i];

		for (size_t j = 0; j < i; j++)
			CONTRACT_CHECK(strcmp(fs_profiles[j].id, profile->id) != 0);
		found = false;
		cursor = 0;
		while (fsimg_format_next(&cursor, &info, NULL) == FSIMG_OK)
			found = found || strcmp(info.name, profile->format) == 0;
		if (!found)
			fprintf(stderr, "profile %s names unadvertised %s\n",
			    profile->id, profile->format);
		CONTRACT_CHECK(found);
		CONTRACT_CHECK(profile->max_fixture_bytes != 0);
		if ((profile->expected_capabilities & FSIMG_CAP_WRITE) != 0)
			CONTRACT_CHECK(profile->metadata_case_count != 0);
		if ((profile->expected_capabilities & FSIMG_CAP_READ) != 0)
			CONTRACT_CHECK((profile->expected_capabilities &
			    FSIMG_CAP_WRITE) != 0 || profile->materialize != NULL);
		for (size_t c = 0; c < profile->metadata_case_count; c++) {
			const contract_metadata_case_t *test =
			    &profile->metadata_cases[c];

			CONTRACT_CHECK((test->source.required &
			    ~test->source.valid) == 0);
			if (test->plan_status != FSIMG_OK)
				CONTRACT_CHECK(test->losses == 0 &&
				    test->loss_mask == 0 && test->checked == 0);
			CONTRACT_CHECK((test->losses == 0) ==
			    (test->loss_mask == 0));
		}
	}
	contract_end();
}

/*
 * The schedule: the registry's capabilities decide which scenario
 * families each profile owes. Conditional families that do not apply are
 * counted with their reason; nothing is silently filtered.
 */
static void
run_profile(const contract_fs_profile_t *profile)
{
	unsigned caps = profile->expected_capabilities;

	if ((caps & FSIMG_CAP_WRITE) != 0) {
		writer_small_tree(profile);
		writer_lifecycle(profile);
		writer_bounded_volume(profile);
		writer_source_consistency(profile);
		writer_defined_output(profile);
		writer_reproducibility(profile);
		writer_sink_failure(profile);
		writer_allocation(profile);
		writer_scratch(profile);
		writer_cancellation(profile);
		writer_limits(profile);
		writer_metadata(profile);
	} else
		contract_not_applicable(profile->id, "writer-*",
		    "format does not advertise write");
	if ((caps & FSIMG_CAP_READ) != 0) {
		reader_lifecycle(profile);
		reader_small_tree(profile);
		reader_content(profile);
		reader_transport(profile);
		reader_faults(profile);
		reader_cancellation(profile);
		reader_limits(profile);
		reader_extraction(profile);
	} else
		contract_not_applicable(profile->id, "reader-*",
		    "format does not advertise read");
	if ((caps & FSIMG_CAP_VERIFY) != 0)
		reader_verify(profile);
	else
		contract_not_applicable(profile->id, "reader-verify",
		    "format does not advertise verify");
}

typedef enum memory_operation {
	MEMORY_OPEN,
	MEMORY_ENUMERATE,
	MEMORY_READ_CONTENT,
	MEMORY_VERIFY_PAYLOAD,
	MEMORY_EXTRACT
} memory_operation_t;

/* Each measurement owns a fresh context: peaks are cumulative within it. */
static uint64_t
small_operation_memory_peak(const contract_fs_profile_t *profile,
    contract_volume_t *volume, memory_operation_t operation, uint64_t budget)
{
	ctx_setup_t setup = { .memory_bytes = budget };
	fixture_t fixture;
	fsimg_stats_t stats;
	fsimg_verify_report_t report;
	fsimg_io_t *backing, *slice;
	fsimg_reader_t *reader;
	const fsimg_entry_t *entry;
	fsimg_error_t error;
	fsimg_status_t status;
	size_t entries = 0;

	contract_volume_reset(volume);
	fixture_open(&fixture, profile, &setup);
	slice = contract_volume_open(fixture.ctx, volume, false, &backing);
	CONTRACT_STATUS(reader_open(&fixture, slice, &reader, &error), FSIMG_OK,
	    &error);
	switch (operation) {
	case MEMORY_OPEN:
		break;
	case MEMORY_ENUMERATE:
		while ((status = fsimg_reader_next(reader, &entry, &error)) ==
		    FSIMG_OK)
			entries++;
		CONTRACT_STATUS(status, FSIMG_DONE, &error);
		CONTRACT_CHECK(entry == NULL);
		CONTRACT_CHECK(entries == SOURCE_COUNT + profile->owned_count);
		break;
	case MEMORY_READ_CONTENT:
		check_tree(reader, profile);
		break;
	case MEMORY_VERIFY_PAYLOAD:
		CONTRACT_STATUS(fsimg_verify(reader, FSIMG_VERIFY_PAYLOAD,
		    &report, &error), FSIMG_OK, &error);
		check_report(profile, FSIMG_VERIFY_PAYLOAD, &report);
		break;
	case MEMORY_EXTRACT: {
		fsimg_extract_options_t options;

		fsimg_extract_options_init(&options);
		CONTRACT_STATUS(fsimg_extract_at(reader, fixture.dir.fd, "out",
		    &options, &error), FSIMG_OK, &error);
		break;
	}
	}
	CONTRACT_STATUS(fsimg_ctx_get_stats(fixture.ctx, &stats, &error),
	    FSIMG_OK, &error);

	fsimg_reader_free(reader);
	contract_volume_close(slice, backing);
	if (operation == MEMORY_EXTRACT)
		remove_extracted(&fixture, "out", true);
	fixture_close(&fixture);
	return (stats.memory_peak);
}

/*
 * Small operations charge the same peak memory under either budget: the
 * budget caps buffers, while the work sizes them. Sizing a buffer from the
 * budget instead inflates every small operation, as the directory sort did.
 * Collect every mismatch before asserting, so all profiles remain visible.
 */
static bool
contract_memory_peak_is_independent_of_budget(
    const contract_fs_profile_t *profile)
{
	static const char *const operations[] = { "open", "enumerate",
	    "read-content", "verify-payload", "extract" };
	contract_volume_t volume;
	uint64_t small_peak, default_peak;
	bool equal = true;

	if (!contract_begin(profile->id, "memory-peak-is-independent-of-budget"))
		return (true);
	materialize(profile, &volume);
	for (memory_operation_t op = MEMORY_OPEN; op <= MEMORY_EXTRACT; op++) {
		if (op == MEMORY_VERIFY_PAYLOAD &&
		    (profile->expected_capabilities & FSIMG_CAP_VERIFY) == 0) {
			contract_not_applicable(profile->id, "verify-memory",
			    "format does not advertise verify");
			continue;
		}
		contract_phase(operations[op], 0);
		small_peak = small_operation_memory_peak(profile, &volume, op,
		    16 * MIB);
		default_peak = small_operation_memory_peak(profile, &volume, op,
		    256 * MIB);
		if (small_peak != default_peak) {
			fprintf(stderr, "%s %s: memory_peak 16 MiB=%llu, "
			    "256 MiB=%llu bytes\n", profile->id, operations[op],
			    (unsigned long long)small_peak,
			    (unsigned long long)default_peak);
			equal = false;
		}
	}
	contract_volume_free(&volume);
	contract_end();
	return (equal);
}

#define NAMESPACE_KEY_ENTRIES 700u

typedef struct namespace_key_fixture {
	bool		 oversized;
	bool		 merged;
} namespace_key_fixture_t;

static void
namespace_key_progress(void *argument, const fsimg_progress_t *progress)
{
	namespace_key_fixture_t *fixture = argument;

	if (progress->phase != NULL &&
	    strcmp(progress->phase, "metadata merge") == 0)
		fixture->merged = true;
}

static void
namespace_key_close(fsimg_reader_t *reader)
{
	/* The fake driver borrows its state from the test's stack. */
	reader->driver = NULL;
}

static fsimg_status_t
namespace_key_prepare(fsimg_reader_t *reader FSIMG_UNUSED,
    fsimg_directory_build_t *build, fsimg_error_t *error)
{
	char name[32];
	fsimg_status_t status;

	CONTRACT_CHECK(fsimg_directory_level(build) == 0);
	/* Reverse admission order makes the namespace key sort reorder keys. */
	for (unsigned i = NAMESPACE_KEY_ENTRIES; i != 0; i--) {
		(void)snprintf(name, sizeof(name), "entry-%04u", i - 1);
		status = fsimg_directory_admit(build, name, NULL, 0, error);
		if (status != FSIMG_OK)
			return (status);
	}
	return (FSIMG_OK);
}

static fsimg_status_t
namespace_key_replay(fsimg_reader_t *reader,
    const char *name FSIMG_UNUSED, const unsigned char *payload FSIMG_UNUSED,
    size_t length, fsimg_error_t *error FSIMG_UNUSED)
{
	CONTRACT_CHECK(length == 0);
	reader->entry.kind = FSIMG_ENTRY_FILE;
	return (FSIMG_OK);
}

static fsimg_status_t
namespace_key_keys(fsimg_reader_t *reader, const char *name,
    const unsigned char *payload FSIMG_UNUSED, size_t length,
    fsimg_directory_keys_t *keys, fsimg_error_t *error FSIMG_UNUSED)
{
	namespace_key_fixture_t *fixture = reader->driver;
	size_t name_length = strlen(name);

	CONTRACT_CHECK(length == 0);
	CONTRACT_CHECK(name_length <= FSIMG_DIRECTORY_KEY_BYTES);
	keys->count = 1;
	keys->length[0] = FSIMG_DIRECTORY_KEY_BYTES;
	/* Distinct keys share a long prefix, differing only at the end. */
	memset(keys->key[0], 'k', FSIMG_DIRECTORY_KEY_BYTES);
	bcopy(name, keys->key[0] + FSIMG_DIRECTORY_KEY_BYTES - name_length,
	    name_length);
	/* Misreport one length without writing outside the supplied buffer. */
	if (fixture->oversized && strcmp(name, "entry-0350") == 0)
		keys->length[0]++;
	return (FSIMG_OK);
}

static const fsimg_reader_ops_t namespace_key_ops = {
	.close = namespace_key_close,
	.prepare = namespace_key_prepare,
	.replay = namespace_key_replay,
	.keys = namespace_key_keys,
	.ambiguous = "duplicate test namespace key"
};

static void
reader_namespace_key_limits(const contract_fs_profile_t *backing_profile)
{
	static const struct {
		const char *scenario;
		bool oversized;
	} cases[] = {
		{ .scenario = "maximum-namespace-keys-merge" },
		{ .scenario = "oversized-namespace-key", .oversized = true }
	};
	/*
	 * sort.c gives a run memory_bytes / 8, roughly half for key bytes:
	 * 16 MiB permits about 255 records of 8 + 4096 bytes per run, so
	 * 700 keys need several runs; the progress hook proves a merge.
	 */
	const ctx_setup_t setup = { .memory_bytes = 16 * MIB };

	for (size_t i = 0; i < COUNT(cases); i++) {
		namespace_key_fixture_t keys = { .oversized = cases[i].oversized };
		fixture_t fixture;
		contract_volume_t volume;
		fsimg_io_t *backing, *slice;
		fsimg_reader_t *reader;
		const fsimg_entry_t *entry;
		fsimg_error_t error;
		fsimg_status_t status;
		char expected_path[32];
		unsigned count = 0;

		if (!contract_begin("fake", cases[i].scenario))
			continue;
		materialize(backing_profile, &volume);
		fixture_open(&fixture, backing_profile, &setup);
		slice = contract_volume_open(fixture.ctx, &volume, false, &backing);
		CONTRACT_STATUS(reader_open(&fixture, slice, &reader, &error),
		    FSIMG_OK, &error);
		/*
		 * Public open establishes common reader state; replace only the
		 * format driver, as in the fake readers in test/common.c.
		 */
		reader->ops->close(reader);
		reader->driver = &keys;
		reader->ops = &namespace_key_ops;
		fixture.ctx->options.progress = namespace_key_progress;
		fixture.ctx->options.progress_argument = &keys;

		contract_phase("list", 0);
		if (keys.oversized) {
			CONTRACT_STATUS(fsimg_reader_next(reader, &entry, &error),
			    FSIMG_ESTATE, &error);
			CONTRACT_CHECK(error.status == FSIMG_ESTATE);
			CONTRACT_CHECK(strcmp(error.message,
			    "driver produced an oversized namespace key") == 0);
			CONTRACT_CHECK(entry == NULL);
		} else {
			while ((status = fsimg_reader_next(reader, &entry,
			    &error)) == FSIMG_OK) {
				contract_phase("entry", count);
				CONTRACT_CHECK(count < NAMESPACE_KEY_ENTRIES);
				(void)snprintf(expected_path, sizeof(expected_path),
				    "/entry-%04u", NAMESPACE_KEY_ENTRIES - count - 1);
				CONTRACT_CHECK(strcmp(entry->path, expected_path) == 0);
				CONTRACT_CHECK(entry->kind == FSIMG_ENTRY_FILE);
				count++;
			}
			CONTRACT_STATUS(status, FSIMG_DONE, &error);
			CONTRACT_CHECK(entry == NULL);
			CONTRACT_CHECK(count == NAMESPACE_KEY_ENTRIES);
			CONTRACT_CHECK(keys.merged);
		}

		fsimg_reader_free(reader);
		contract_volume_close(slice, backing);
		fixture_close(&fixture);
		contract_volume_free(&volume);
		contract_end();
	}
}

int
main(int argc, char **argv)
{
	bool memory_peaks_equal = true;

	contract_init(argc, argv);
	check_registry();
	reader_namespace_key_limits(&fs_profiles[0]);
	for (size_t i = 0; i < COUNT(fs_profiles); i++) {
		if (!contract_memory_peak_is_independent_of_budget(&fs_profiles[i]))
			memory_peaks_equal = false;
	}
	CONTRACT_CHECK(memory_peaks_equal);
	for (size_t i = 0; i < COUNT(fs_profiles); i++)
		run_profile(&fs_profiles[i]);
	return (contract_finish("driver contracts"));
}
