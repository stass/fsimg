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

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "freebsd/fs.h"
#include "fsimg-endian.h"
#include "ufs.h"
#include "unicode.h"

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
 * The candidate at location alone, when it stands: what an assumed
 * identity's chosen home holds, so a refused magic there is refused by
 * name whatever the other homes hold.
 */
bool
ufs_super_candidate_at(const unsigned char *prefix, size_t length,
    uint64_t location, ufs_candidate_t *out)
{
	return (candidate_at(prefix, length, location, out));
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

/* A bit of a stored word and its name in the volume information. */
typedef struct ufs_bit_name {
	uint32_t	 bit;
	const char	*name;
} ufs_bit_name_t;

static const ufs_bit_name_t flag_names[] = {
	{ FS_UNCLEAN, "unclean" },
	{ FS_DOSOFTDEP, "soft-updates" },
	{ FS_NEEDSFSCK, "needs-fsck" },
	{ FS_SUJ, "journal" },
	{ FS_ACLS, "acls" },
	{ FS_MULTILABEL, "multilabel" },
	{ FS_GJOURNAL, "gjournal" },
	{ FS_FLAGS_UPDATED, "flags-updated" },
	{ FS_NFS4ACLS, "nfsv4-acls" },
	{ FS_METACKHASH, "metadata-hashes" },
	{ FS_TRIM, "trim" }
};

static const ufs_bit_name_t ckhash_names[] = {
	{ CK_SUPERBLOCK, "superblock" },
	{ CK_CYLGRP, "cylinder-group" },
	{ CK_INODE, "inode" },
	{ CK_INDIR, "indirect" },
	{ CK_DIR, "directory" }
};

static const ufs_bit_name_t finding_names[] = {
	{ UFS_FINDING_OLD_INODEFMT, "fs_old_inodefmt" },
	{ UFS_FINDING_OLD_ROTDELAY, "fs_old_rotdelay" },
	{ UFS_FINDING_OLD_RPS, "fs_old_rps" },
	{ UFS_FINDING_OLD_NSPF, "fs_old_nspf" },
	{ UFS_FINDING_OLD_INTERLEAVE, "fs_old_interleave" },
	{ UFS_FINDING_OLD_TRACKSKEW, "fs_old_trackskew" },
	{ UFS_FINDING_OLD_CPC, "fs_old_cpc" },
	{ UFS_FINDING_OLD_POSTBLFORMAT, "fs_old_postblformat" },
	{ UFS_FINDING_OLD_NSECT, "fs_old_nsect" },
	{ UFS_FINDING_OLD_NPSECT, "fs_old_npsect" },
	{ UFS_FINDING_METASPACE, "fs_metaspace" },
	{ UFS_FINDING_MINFREE, "fs_minfree" },
	{ UFS_FINDING_MAXFILESIZE, "fs_maxfilesize" },
	{ UFS_FINDING_MAXCONTIG, "fs_maxcontig" }
};

#define	NAMES(table)	(table), sizeof(table) / sizeof((table)[0])

/* The details, in this order. */
enum {
	DETAIL_BLOCK_BYTES,
	DETAIL_GROUPS,
	DETAIL_GROUP_FRAGS,
	DETAIL_GROUP_INODES,
	DETAIL_FREE_BLOCKS,
	DETAIL_FREE_FRAGS,
	DETAIL_FREE_INODES,
	DETAIL_DIRECTORIES,
	DETAIL_FLAGS,
	DETAIL_METACKHASH,
	DETAIL_ID0,
	DETAIL_ID1,
	DETAIL_SNAPSHOTS,
	DETAIL_COUNT
};

_Static_assert(DETAIL_COUNT <= FSIMG_VOLUME_DETAILS_MAX,
    "the UFS details fit the volume information");
_Static_assert(4 * MAXVOLLEN < sizeof(((fsimg_volume_text_t *)NULL)->value),
    "an escaped volume name fits a text value");

static void	bits_text(const ufs_bit_name_t *, size_t, uint32_t, char *,
		    size_t);
static void	bytes_escape(const unsigned char *, size_t, char *, size_t);
static bool	label_printable(const unsigned char *, size_t);
static void	piece_add(char *, size_t, const char *);
static uint64_t	stored_count(int64_t);
static size_t	stored_length(const unsigned char *, size_t);
static void	text_add(fsimg_volume_info_t *, const char *, const char *);

/*
 * A stored total as a detail. The free block and fragment totals are not
 * range-checked at open, and a negative one, which only verification
 * judges, is reported as 0 rather than as a count near 2^64.
 */
static uint64_t
stored_count(int64_t value)
{
	return (value < 0 ? 0 : (uint64_t)value);
}

/* The length of a NUL-padded stored text: up to its first NUL. */
static size_t
stored_length(const unsigned char *bytes, size_t size)
{
	const unsigned char *nul = memchr(bytes, 0, size);

	return (nul == NULL ? size : (size_t)(nul - bytes));
}

/* Valid UTF-8 with no C0 or C1 control character. */
static bool
label_printable(const unsigned char *bytes, size_t length)
{
	size_t units;

	if (length == 0 || fsimg_utf8_to_utf16((const char *)bytes, length,
	    NULL, 0, &units, NULL) != FSIMG_OK)
		return (false);
	for (size_t i = 0; i < length; i++) {
		if (bytes[i] < 0x20 || bytes[i] == 0x7f ||
		    (bytes[i] == 0xc2 && i + 1 < length &&
		    bytes[i + 1] >= 0x80 && bytes[i + 1] < 0xa0))
			return (false);
	}
	return (true);
}

/*
 * Stored bytes in printable ASCII: a printable byte as itself, a
 * backslash doubled and any other byte as \xHH. It stops before a byte
 * whose rendering would not fit, so out always ends in whole units.
 */
static void
bytes_escape(const unsigned char *bytes, size_t length, char *out,
    size_t size)
{
	size_t used = 0;

	out[0] = '\0';
	for (size_t i = 0; i < length && used + 4 < size; i++) {
		if (bytes[i] == '\\')
			used += (size_t)snprintf(out + used, size - used, "\\\\");
		else if (bytes[i] >= 0x20 && bytes[i] < 0x7f)
			used += (size_t)snprintf(out + used, size - used, "%c",
			    bytes[i]);
		else
			used += (size_t)snprintf(out + used, size - used,
			    "\\x%02x", bytes[i]);
	}
}

/* Append piece to the list in out, after a space, only when it fits whole. */
static void
piece_add(char *out, size_t size, const char *piece)
{
	size_t used = strlen(out), length = strlen(piece);
	size_t need = length + (used != 0);

	if (used + need >= size)
		return;
	if (used != 0)
		out[used++] = ' ';
	bcopy(piece, out + used, length + 1);
}

/*
 * The names of word's bits in table, then any other bit in hex; a name
 * that does not fit whole is left out.
 */
static void
bits_text(const ufs_bit_name_t *table, size_t count, uint32_t word,
    char *out, size_t size)
{
	char other[16];
	uint32_t named = 0;

	out[0] = '\0';
	for (size_t i = 0; i < count; i++) {
		named |= table[i].bit;
		if ((word & table[i].bit) != 0)
			piece_add(out, size, table[i].name);
	}
	if ((word & ~named) != 0) {
		snprintf(other, sizeof(other), "0x%08" PRIx32, word & ~named);
		piece_add(out, size, other);
	}
}

/* Append one named text; an empty value is not reported. */
static void
text_add(fsimg_volume_info_t *info, const char *name, const char *value)
{
	fsimg_volume_text_t *text;

	if (value[0] == '\0' || info->text_count >= FSIMG_VOLUME_TEXTS_MAX)
		return;
	text = &info->texts[info->text_count++];
	snprintf(text->name, sizeof(text->name), "%s", name);
	snprintf(text->value, sizeof(text->value), "%s", value);
}

/*
 * The volume information of a validated superblock and its feature
 * decision, beyond the sizes open sets: format and profile, the label
 * when it is printable and otherwise its bytes escaped as a text, the
 * stored state, the last mount point escaped, the geometry, the stored
 * totals and the identifier words as details, and as texts the state with
 * the flags behind it, the flag and check-hash words by name, the fields a
 * non-critical finding replaced, and the two times. snapshots is the
 * length of the snapshot list. The stored free counts are details only:
 * FSIMG_VOLUME_FREE is for a verification that checked them.
 */
void
ufs_super_report(const struct fs *sb, const ufs_features_t *f,
    uint32_t snapshots, fsimg_volume_info_t *info)
{
	static const char *const detail_names[DETAIL_COUNT] = {
		[DETAIL_BLOCK_BYTES] = "block_bytes",
		[DETAIL_GROUPS] = "groups",
		[DETAIL_GROUP_FRAGS] = "group_frags",
		[DETAIL_GROUP_INODES] = "group_inodes",
		[DETAIL_FREE_BLOCKS] = "free_blocks",
		[DETAIL_FREE_FRAGS] = "free_frags",
		[DETAIL_FREE_INODES] = "free_inodes",
		[DETAIL_DIRECTORIES] = "directories",
		[DETAIL_FLAGS] = "flags",
		[DETAIL_METACKHASH] = "metackhash",
		[DETAIL_ID0] = "id0",
		[DETAIL_ID1] = "id1",
		[DETAIL_SNAPSHOTS] = "snapshots"
	};
	const uint64_t detail_values[DETAIL_COUNT] = {
		[DETAIL_BLOCK_BYTES] = (uint64_t)sb->fs_bsize,
		[DETAIL_GROUPS] = sb->fs_ncg,
		[DETAIL_GROUP_FRAGS] = (uint64_t)sb->fs_fpg,
		[DETAIL_GROUP_INODES] = sb->fs_ipg,
		[DETAIL_FREE_BLOCKS] = stored_count(sb->fs_cstotal.cs_nbfree),
		[DETAIL_FREE_FRAGS] = stored_count(sb->fs_cstotal.cs_nffree),
		[DETAIL_FREE_INODES] = stored_count(sb->fs_cstotal.cs_nifree),
		[DETAIL_DIRECTORIES] = stored_count(sb->fs_cstotal.cs_ndir),
		[DETAIL_FLAGS] = (uint32_t)sb->fs_flags,
		[DETAIL_METACKHASH] = sb->fs_metackhash,
		[DETAIL_ID0] = (uint32_t)sb->fs_id[0],
		[DETAIL_ID1] = (uint32_t)sb->fs_id[1],
		[DETAIL_SNAPSHOTS] = snapshots
	};
	char text[sizeof(((fsimg_volume_text_t *)NULL)->value)];
	size_t length;

	strcpy(info->format, f->version == UFS_VERSION_2 ? "ufs2" : "ufs1");
	strcpy(info->profile, f->version == UFS_VERSION_2 ? "UFS2" : "UFS1");
	info->valid |= FSIMG_VOLUME_GEOMETRY | FSIMG_VOLUME_MOUNTPOINT;
	info->clean = f->clean;
	info->io_error = false;
	info->time_basis = FSIMG_TIME_UTC;
	info->scope = FSIMG_VALIDATION_HEADER;

	length = stored_length(sb->fs_volname, sizeof(sb->fs_volname));
	if (label_printable(sb->fs_volname, length)) {
		info->valid |= FSIMG_VOLUME_LABEL;
		bcopy(sb->fs_volname, info->label, length);
	} else if (length != 0) {
		bytes_escape(sb->fs_volname, length, text, sizeof(text));
		text_add(info, "volume_name", text);
	}
	bytes_escape(sb->fs_fsmnt, stored_length(sb->fs_fsmnt,
	    sizeof(sb->fs_fsmnt)), info->mountpoint, sizeof(info->mountpoint));

	for (unsigned i = 0; i < DETAIL_COUNT; i++) {
		strcpy(info->details[i].name, detail_names[i]);
		info->details[i].value = detail_values[i];
	}
	info->detail_count = DETAIL_COUNT;

	snprintf(text, sizeof(text), "%s%s", f->clean ? "clean" : "not clean",
	    f->journal_unreplayed ? ", soft-updates journal not replayed" :
	    "");
	text_add(info, "state", text);
	bits_text(NAMES(flag_names), (uint32_t)sb->fs_flags, text,
	    sizeof(text));
	text_add(info, "flag_names", text);
	bits_text(NAMES(ckhash_names), sb->fs_metackhash, text, sizeof(text));
	text_add(info, "metackhash_names", text);
	bits_text(NAMES(finding_names), f->findings, text, sizeof(text));
	text_add(info, "replaced_fields", text);
	snprintf(text, sizeof(text), "%" PRId64, sb->fs_time);
	text_add(info, "written", text);
	snprintf(text, sizeof(text), "%" PRId64, sb->fs_mtime);
	text_add(info, "mounted", text);
}

/* The name of the first non-critical finding in findings, which is nonzero. */
const char *
ufs_super_finding(uint32_t findings)
{
	for (size_t i = 0; i < sizeof(finding_names) / sizeof(finding_names[0]);
	    i++)
		if ((findings & finding_names[i].bit) != 0)
			return (finding_names[i].name);
	return ("superblock field");
}

/*
 * The fields from which a superblock copy locates every structure of the
 * volume, each of which must equal the primary's. Each is compared as its
 * stored bytes in the decoded structure, so a field of any width is one
 * row.
 */
#define	LAYOUT_FIELD(f)	{ "backup superblock " #f, offsetof(struct fs, f), \
	sizeof(((struct fs *)NULL)->f) }

static const struct {
	const char	*what;
	size_t		 offset;
	size_t		 size;
} layout_fields[] = {
	LAYOUT_FIELD(fs_magic),
	LAYOUT_FIELD(fs_sblkno), LAYOUT_FIELD(fs_cblkno),
	LAYOUT_FIELD(fs_iblkno), LAYOUT_FIELD(fs_dblkno),
	LAYOUT_FIELD(fs_old_cgoffset), LAYOUT_FIELD(fs_old_cgmask),
	LAYOUT_FIELD(fs_ncg), LAYOUT_FIELD(fs_size), LAYOUT_FIELD(fs_ipg),
	LAYOUT_FIELD(fs_fpg), LAYOUT_FIELD(fs_old_cpg),
	LAYOUT_FIELD(fs_bsize), LAYOUT_FIELD(fs_fsize), LAYOUT_FIELD(fs_frag),
	LAYOUT_FIELD(fs_bmask), LAYOUT_FIELD(fs_fmask),
	LAYOUT_FIELD(fs_qbmask), LAYOUT_FIELD(fs_qfmask),
	LAYOUT_FIELD(fs_bshift), LAYOUT_FIELD(fs_fshift),
	LAYOUT_FIELD(fs_fragshift), LAYOUT_FIELD(fs_fsbtodb),
	LAYOUT_FIELD(fs_sbsize), LAYOUT_FIELD(fs_cgsize),
	LAYOUT_FIELD(fs_cssize), LAYOUT_FIELD(fs_contigsumsize),
	LAYOUT_FIELD(fs_nindir), LAYOUT_FIELD(fs_inopb),
	LAYOUT_FIELD(fs_csaddr), LAYOUT_FIELD(fs_sblockloc)
};

/*
 * Check one group's superblock copy, length bytes read at volume byte
 * location, against the validated primary: parse it in COPY mode into
 * copy, scratch of ufs_super_struct_bytes, which takes the primary's
 * claimed location and checks the copy's hash when the copy's own flags
 * keep one, then require every layout field to equal the primary's.
 * Nothing else of a copy is compared: its totals, times, flags and state
 * are whatever its producer left.
 */
fsimg_status_t
ufs_super_copy_check(const struct fs *primary, const unsigned char *bytes,
    size_t length, uint64_t location, struct fs *copy, const char **what)
{
	ufs_super_request_t req = { .bytes = bytes, .length = length,
	    .location = location, .mode = UFS_SUPER_COPY,
	    .primary_claim = primary->fs_sblockloc };
	ufs_features_t features;
	fsimg_status_t status;

	status = ufs_super_parse(&req, copy, &features, what);
	if (status != FSIMG_OK)
		return (status);
	for (size_t i = 0; i < sizeof(layout_fields) / sizeof(layout_fields[0]);
	    i++) {
		const unsigned char *p = (const unsigned char *)primary +
		    layout_fields[i].offset;
		const unsigned char *q = (const unsigned char *)copy +
		    layout_fields[i].offset;

		if (memcmp(p, q, layout_fields[i].size) != 0) {
			*what = layout_fields[i].what;
			return (FSIMG_ECORRUPT);
		}
	}
	return (FSIMG_OK);
}

/*
 * Where the volume's recovery record lies, when it can have one: the 20
 * bytes before byte 65536 of a UFS2 volume whose primary is there.
 */
bool
ufs_super_recovery_at(const struct fs *sb, ufs_voff_t *offset)
{
	if (sb->fs_magic != FS_UFS2_MAGIC ||
	    sb->fs_sblockloc != (int64_t)UFS_SUPER_AT_UFS2)
		return (false);
	*offset = UFS_SUPER_AT_UFS2 - UFS_RECOVERY_BYTES;
	return (true);
}

/*
 * Check the recovery record, UFS_RECOVERY_BYTES of raw: absent unless its
 * first word is the UFS2 magic; present, it holds the primary's
 * fs_fsbtodb, fs_sblkno and fs_fpg, and a group count from 1 to fs_ncg,
 * since a volume only gains groups after newfs writes the record.
 */
fsimg_status_t
ufs_super_recovery_check(const struct fs *sb, const unsigned char *raw,
    const char **what)
{
	uint32_t ncg;

	if ((int32_t)fsimg_load_le32(raw) != FS_UFS2_MAGIC)
		return (FSIMG_OK);
	ncg = fsimg_load_le32(raw + 16);
	if ((int32_t)fsimg_load_le32(raw + 4) != sb->fs_fsbtodb ||
	    (int32_t)fsimg_load_le32(raw + 8) != sb->fs_sblkno ||
	    (int32_t)fsimg_load_le32(raw + 12) != sb->fs_fpg ||
	    ncg == 0 || ncg > sb->fs_ncg) {
		*what = "recovery record";
		return (FSIMG_ECORRUPT);
	}
	return (FSIMG_OK);
}

/*
 * Compare the 64 bytes of fs_cstotal, whole, with the sums of the groups'
 * derived counts: the four sums, and zero in the cluster total and the
 * spare words, which no count fsck_ffs compares ever sets.
 */
fsimg_status_t
ufs_super_totals_check(const struct fs *sb, const ufs_counts_t *sums,
    const char **what)
{
	const struct csum_total *t = &sb->fs_cstotal;

	if (t->cs_ndir != sums->ndir || t->cs_nbfree != sums->nbfree ||
	    t->cs_nifree != sums->nifree || t->cs_nffree != sums->nffree ||
	    t->cs_numclusters != 0 || t->cs_spare[0] != 0 ||
	    t->cs_spare[1] != 0 || t->cs_spare[2] != 0) {
		*what = "superblock summary totals";
		return (FSIMG_ECORRUPT);
	}
	return (FSIMG_OK);
}
