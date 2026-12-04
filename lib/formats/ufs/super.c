/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * The superblock: which candidate is the volume's, and how a superblock is
 * decoded, refused, validated and hashed. Pure: every function takes bytes
 * the caller has read and performs no I/O.
 *
 * A candidate stands when its magic is recognized, the location it claims
 * equals the place it was found at, and that place is a home its version
 * can have. The probe examines 65536, 8192 and 0 in that order and the
 * first standing candidate decides; a copy or residue claims another place
 * and is passed over.
 */

#include "config.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freebsd/fs.h"
#include "fsimg-endian.h"
#include "ufs.h"

/* Every magic the probe recognizes, as the little-endian word it reads. */
#define	MAGIC_UFS2		UINT32_C(0x19540119)
#define	MAGIC_UFS1		UINT32_C(0x00011954)
#define	MAGIC_UFS2_SWAPPED	UINT32_C(0x19015419)
#define	MAGIC_UFS1_SWAPPED	UINT32_C(0x54190100)
#define	MAGIC_NETBSD_EA		UINT32_C(0x19012038)
#define	MAGIC_NETBSD_EA_SWAPPED	UINT32_C(0x38200119)
#define	MAGIC_UNFINISHED	UINT32_C(0x19960408)

/* The flags fsimg knows, FS_UNCLEAN through FS_TRIM. */
#define	FLAGS_KNOWN		UINT32_C(0x000007ff)

/* The hash bits fsimg verifies: superblock, group header, inode. */
#define	CKHASH_CHECKED		(CK_SUPERBLOCK | CK_CYLGRP | CK_INODE)
_Static_assert(UFS_CKHASH_SUPER == CK_SUPERBLOCK &&
    UFS_CKHASH_GROUP == CK_CYLGRP && UFS_CKHASH_INODE == CK_INODE,
    "the UFS_CKHASH_ bits are fs_metackhash bits");

static const uint64_t probe_order[] = {
	UFS_SUPER_AT_UFS2, UFS_SUPER_AT_UFS1, UFS_SUPER_AT_FLOPPY
};

static bool		candidate_at(const unsigned char *, size_t, uint64_t,
			    ufs_candidate_t *);
static bool		candidate_home(const ufs_candidate_t *, uint32_t);
static int64_t		claimed_location(const unsigned char *, uint64_t,
			    bool);
static void		features_decide(const struct fs *, ufs_features_t *);
static const char	*flag_name(uint32_t);
static fsimg_status_t	named_refusals(const ufs_super_request_t *,
			    const struct fs *, const char **);
static fsimg_status_t	state_refusals(const struct fs *, const char **);

/*
 * The location a superblock at location claims as its home: fs_sblockloc
 * when bit 0x80 of the old flags byte says that field is in place, and the
 * place it is read at otherwise, as ffs_oldfscompat_read() decides. A
 * byte-swapped superblock stores the field big-endian.
 */
static int64_t
claimed_location(const unsigned char *sb, uint64_t location, bool swapped)
{
	const unsigned char *field = sb + UFS_SUPER_CLAIM_OFFSET;

	if ((sb[UFS_SUPER_OLD_FLAGS_OFFSET] & FS_FLAGS_UPDATED) == 0)
		return ((int64_t)location);
	return ((int64_t)(swapped ? fsimg_load_be64(field) :
	    fsimg_load_le64(field)));
}

/*
 * Whether the candidate's location is a home of the version its magic
 * names: 65536 for UFS2 and NetBSD's UFS2 with extended attributes, 8192 or
 * 0 for UFS1. The unfinished-newfs magic names no version and stands at
 * whichever examined location it claims.
 */
static bool
candidate_home(const ufs_candidate_t *c, uint32_t magic)
{
	if (magic == MAGIC_UNFINISHED)
		return (true);
	if (c->version == UFS_VERSION_2)
		return (c->location == UFS_SUPER_AT_UFS2);
	return (c->location == UFS_SUPER_AT_UFS1 ||
	    c->location == UFS_SUPER_AT_FLOPPY);
}

/*
 * Whether a candidate at location stands. The superblock's 1376 bytes must
 * lie in the prefix, or the location is not examined. *out is meaningful
 * only when the result is true.
 */
static bool
candidate_at(const unsigned char *prefix, size_t length, uint64_t location,
    ufs_candidate_t *out)
{
	const unsigned char *sb;
	uint32_t magic;
	bool swapped;

	if (location > length || length - location < UFS_SUPER_BYTES)
		return (false);
	sb = prefix + location;
	magic = fsimg_load_le32(sb + UFS_SUPER_MAGIC_OFFSET);

	out->location = location;
	out->status = FSIMG_OK;
	out->refusal = NULL;
	swapped = false;
	switch (magic) {
	case MAGIC_UFS2:
		out->version = UFS_VERSION_2;
		break;
	case MAGIC_UFS1:
		out->version = UFS_VERSION_1;
		break;
	case MAGIC_UFS2_SWAPPED:
	case MAGIC_UFS1_SWAPPED:
		out->version = magic == MAGIC_UFS2_SWAPPED ? UFS_VERSION_2 :
		    UFS_VERSION_1;
		out->status = FSIMG_EUNSUPPORTED;
		out->refusal = "big-endian volume";
		swapped = true;
		break;
	case MAGIC_NETBSD_EA:
	case MAGIC_NETBSD_EA_SWAPPED:
		out->version = UFS_VERSION_2;
		out->status = FSIMG_EUNSUPPORTED;
		out->refusal = "NetBSD UFS2 with extended attributes";
		swapped = magic == MAGIC_NETBSD_EA_SWAPPED;
		break;
	case MAGIC_UNFINISHED:
		out->version = 0;
		out->status = FSIMG_ECORRUPT;
		out->refusal = "unfinished newfs";
		break;
	default:
		return (false);
	}
	out->claim = claimed_location(sb, location, swapped);
	return (out->claim >= 0 && (uint64_t)out->claim == location &&
	    candidate_home(out, magic));
}

/*
 * The probe's identity rule over its prefix, the first UFS_PROBE_BYTES of
 * the volume or all of a shorter one: the first standing candidate in
 * probe order, or false when none stands and the volume is not UFS.
 */
bool
ufs_super_candidate(const unsigned char *prefix, size_t length,
    ufs_candidate_t *out)
{
	for (size_t i = 0; i < sizeof(probe_order) / sizeof(probe_order[0]);
	    i++)
		if (candidate_at(prefix, length, probe_order[i], out))
			return (true);
	return (false);
}

/*
 * The superblock location an assumed identity reads: the first home of the
 * named version, in probe order, whose candidate stands as that version,
 * byte-swapped or not, since the magic is judged when it is decoded;
 * when none does, the version's first home, 65536 or 8192, whose magic and
 * claim ufs_super_parse() then judges.
 */
uint64_t
ufs_super_assumed_location(const unsigned char *prefix, size_t length,
    ufs_version_t version)
{
	ufs_candidate_t c;

	if (version == UFS_VERSION_2)
		return (UFS_SUPER_AT_UFS2);
	if (candidate_at(prefix, length, UFS_SUPER_AT_UFS1, &c) &&
	    c.version == UFS_VERSION_1)
		return (UFS_SUPER_AT_UFS1);
	if (candidate_at(prefix, length, UFS_SUPER_AT_FLOPPY, &c) &&
	    c.version == UFS_VERSION_1)
		return (UFS_SUPER_AT_FLOPPY);
	return (UFS_SUPER_AT_UFS1);
}

/*
 * Whether the probe prefix holds Apple UFS's disk label, in either byte
 * order, since NetBSD's header does not give the label's.
 */
bool
ufs_super_apple_label(const unsigned char *prefix, size_t length)
{
	const unsigned char *label;

	if (length < UFS_APPLE_LABEL_OFFSET + 4)
		return (false);
	label = prefix + UFS_APPLE_LABEL_OFFSET;
	return (fsimg_load_le32(label) == UFS_APPLE_LABEL_MAGIC ||
	    fsimg_load_be32(label) == UFS_APPLE_LABEL_MAGIC);
}

/* The name of the lowest unsupported flag bit set in flags. */
static const char *
flag_name(uint32_t flags)
{
	static const char *const names[32] = {
		[11] = "superblock flag 0x00000800",
		[12] = "superblock flag 0x00001000",
		[13] = "superblock flag 0x00002000",
		[14] = "superblock flag 0x00004000",
		[15] = "superblock flag 0x00008000",
		[16] = "superblock flag 0x00010000",
		[17] = "superblock flag 0x00020000",
		[18] = "superblock flag 0x00040000",
		[19] = "superblock flag 0x00080000",
		[20] = "superblock flag 0x00100000",
		[21] = "superblock flag 0x00200000",
		[22] = "superblock flag 0x00400000",
		[23] = "superblock flag 0x00800000",
		[24] = "indexed directories (superblock flag 0x01000000)",
		[25] = "variable block sizes (superblock flag 0x02000000)",
		[26] = "superblock flag 0x04000000",
		[27] = "superblock flag 0x08000000",
		[28] = "superblock flag 0x10000000",
		[29] = "superblock flag 0x20000000",
		[30] = "superblock flag 0x40000000",
		[31] = "superblock flag 0x80000000",
	};
	unsigned bit;

	for (bit = 11; bit < 31 && (flags & (UINT32_C(1) << bit)) == 0;
	    bit++)
		;
	return (names[bit]);
}

/*
 * Step 3 of the parse: the refusals by name, for a superblock the reader
 * would open. The 4.2BSD inode format, a flag outside the known table, and
 * the foreign producers whose marks collide with FreeBSD's: NetBSD's
 * write-ahead log on flag 0x100, NetBSD's in-filesystem quotas on flag
 * 0x200, and Apple UFS's disk label.
 */
static fsimg_status_t
named_refusals(const ufs_super_request_t *req, const struct fs *sb,
    const char **what)
{
	const unsigned char *raw = req->bytes;
	uint32_t flags = (uint32_t)sb->fs_flags;

	if (sb->fs_magic == FS_UFS1_MAGIC &&
	    sb->fs_old_inodefmt != FS_44INODEFMT) {
		*what = "4.2BSD inode format";
		return (FSIMG_EUNSUPPORTED);
	}
	if ((flags & ~FLAGS_KNOWN) != 0) {
		*what = flag_name(flags & ~FLAGS_KNOWN);
		return (FSIMG_EUNSUPPORTED);
	}
	if ((flags & FS_NFS4ACLS) != 0 &&
	    (raw[UFS_SUPER_NETBSD_LOG_OFFSET] != 0 ||
	    raw[UFS_SUPER_NETBSD_LOG_OFFSET + 1] != 0)) {
		*what = "NetBSD write-ahead log";
		return (FSIMG_EUNSUPPORTED);
	}
	if ((flags & FS_METACKHASH) != 0 &&
	    fsimg_load_le32(raw + UFS_SUPER_NETBSD_QUOTA_OFFSET) != 0) {
		*what = "NetBSD in-filesystem quotas";
		return (FSIMG_EUNSUPPORTED);
	}
	if (sb->fs_magic == FS_UFS1_MAGIC &&
	    req->location == UFS_SUPER_AT_UFS1 && req->apple_label) {
		*what = "Apple UFS";
		return (FSIMG_EUNSUPPORTED);
	}
	return (FSIMG_OK);
}

/*
 * The volume-state refusal, after validation: gjournal keeps a block
 * journal beneath the volume whose writes may not yet be in it, so a
 * volume with flag 0x040 is refused whether or not it is clean.
 */
static fsimg_status_t
state_refusals(const struct fs *sb, const char **what)
{
	if ((sb->fs_flags & FS_GJOURNAL) != 0) {
		*what = "gjournal";
		return (FSIMG_EUNSUPPORTED);
	}
	return (FSIMG_OK);
}

/*
 * The feature decision of a validated superblock. A volume is clean when
 * fs_clean is 1 and neither "not clean at mount" nor "needs fsck" is set;
 * a soft-updates journal is unreplayed exactly when the volume is not
 * clean. fs_metackhash counts only under flag 0x200, as FreeBSD clears it
 * otherwise.
 */
static void
features_decide(const struct fs *sb, ufs_features_t *f)
{
	uint32_t flags = (uint32_t)sb->fs_flags;
	uint32_t metackhash = 0;

	if ((flags & FS_METACKHASH) != 0)
		metackhash = sb->fs_metackhash;
	f->version = sb->fs_magic == FS_UFS2_MAGIC ? UFS_VERSION_2 :
	    UFS_VERSION_1;
	f->ckhash = metackhash & CKHASH_CHECKED;
	f->ckhash_unknown = (metackhash & ~CKHASH_CHECKED) != 0;
	f->clean = sb->fs_clean == 1 &&
	    (flags & (FS_UNCLEAN | FS_NEEDSFSCK)) == 0;
	f->journal = (flags & FS_SUJ) != 0 ? UFS_JOURNAL_SOFT_UPDATES :
	    UFS_JOURNAL_NONE;
	f->journal_unreplayed = f->journal == UFS_JOURNAL_SOFT_UPDATES &&
	    !f->clean;
	for (size_t i = 0; i < FSMAXSNAP; i++)
		f->snapinum[i] = sb->fs_snapinum[i];
}

/*
 * Decode and validate a superblock in one of the three modes. On success
 * sb holds the validated superblock and features the decision; on failure
 * *sb is partly decoded and must not be used, and *features is untouched.
 * The stored bytes are never changed. The order is the format's:
 *
 * 1. decode the 1376 bytes; in ASSUMED mode record whether the stored
 *    magic and claim are the named version's and this location, then
 *    take those values, so the validation runs every check for the
 *    version;
 * 2. ffs_oldfscompat_read(), given the place read, or in COPY mode the
 *    primary's claim, so a copy that predates the claimed-location field
 *    claims what the primary claims;
 * 3. the refusals by name, except in COPY mode, whose flags and state are
 *    not compared;
 * 4. validate_sblock(): a fatal check fails FSIMG_ECORRUPT, a non-critical
 *    one replaces its field and is recorded in features->findings;
 * 5. the superblock check hash, when the superblock's own flag 0x200 and
 *    fs_metackhash bit 0x01 say it is kept;
 * 6. the volume state, except in COPY mode.
 */
fsimg_status_t
ufs_super_parse(const ufs_super_request_t *req, struct fs *sb,
    ufs_features_t *features, const char **what)
{
	ufs_features_t f = { 0 };
	fsimg_status_t status;
	int64_t place;
	uint32_t crc;
	bool own_volume;

	if (req->length < UFS_SUPER_BYTES) {
		*what = "superblock truncated";
		return (FSIMG_ECORRUPT);
	}
	ufs_super_decode(req->bytes, sb);
	if (req->mode == UFS_SUPER_ASSUMED) {
		int32_t magic = req->assumed == UFS_VERSION_2 ?
		    FS_UFS2_MAGIC : FS_UFS1_MAGIC;
		int64_t claim = claimed_location(req->bytes, req->location,
		    false);

		f.assumed_magic_failed = sb->fs_magic != magic;
		f.assumed_claim_failed = claim < 0 ||
		    (uint64_t)claim != req->location;
		sb->fs_magic = magic;
		sb->fs_sblockloc = (int64_t)req->location;
	}

	place = req->mode == UFS_SUPER_COPY ? req->primary_claim :
	    (int64_t)req->location;
	fsimg_ufs_oldfscompat_read(sb, place);

	/* A copy's flags and state are not the volume's; only the primary's are. */
	own_volume = req->mode != UFS_SUPER_COPY;
	if (own_volume && (status = named_refusals(req, sb, what)) != FSIMG_OK)
		return (status);

	status = fsimg_ufs_validate_sblock(sb, req->mode, &f.findings, what);
	if (status != FSIMG_OK)
		return (status);

	features_decide(sb, &f);
	if ((f.ckhash & CK_INODE) != 0 && f.version == UFS_VERSION_1) {
		*what = "inode check hash on UFS1";
		return (FSIMG_ECORRUPT);
	}
	if ((f.ckhash & CK_SUPERBLOCK) != 0) {
		if (req->length < (size_t)sb->fs_sbsize) {
			*what = "superblock truncated";
			return (FSIMG_ECORRUPT);
		}
		if (!ufs_super_hash(req->bytes, (size_t)sb->fs_sbsize, &crc) ||
		    crc != sb->fs_ckhash) {
			*what = "superblock check hash";
			return (FSIMG_ECORRUPT);
		}
	}

	if (own_volume && (status = state_refusals(sb, what)) != FSIMG_OK)
		return (status);
	*features = f;
	return (FSIMG_OK);
}
