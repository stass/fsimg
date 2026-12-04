/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * Verification, as design-ufs-driver.md "Verification" lays it out: four
 * sequential passes over streams in metadata scratch, so no table of the
 * volume is held in memory.
 *
 * 1. The group scan. For each group in order: its superblock copy is
 *    parsed and its layout compared with the primary's; the ranges the
 *    format owns there are claimed; its header is checked; and every
 *    initialized inode is decoded once. An allocated inode appends its
 *    fragment runs to the claims, coalesced, and one inode record
 *    (number, kind, link count) to the record stream, in inode order.
 * 2. The group comparison. The claims are sealed and sorted; one cursor
 *    over them and one over the records give each group's free fragments
 *    and used inodes, from which ufs_group_derive() builds the block the
 *    group must hold. The derived and stored blocks are compared, then the
 *    group's summary-area entry, then the superblock's totals.
 * 3. The namespace walk. The common walker visits every directory from the
 *    root, validating each entry as reading does; prepare reports every
 *    live record to reference_sink(), which requires its type and its
 *    name's terminator and appends one reference (inode number, role).
 * 4. The reference join. The references, sorted by inode number, are
 *    merged with the inode records: every reference names an allocated
 *    inode, every allocated inode is named, each directory but the root by
 *    exactly one name, and each link count equals the records naming the
 *    inode. Under payload verification each regular file is then read once.
 *
 * Claims are exclusive over fragments [0, fs_size), so an overlap needs no
 * rule of its own, and their sum may not pass fs_size, which bounds the
 * scan by the volume. Memory is the verifier, a second group block, one
 * 64 KiB buffer and one parsed superblock copy; the streams spill to
 * scratch under the session's budget.
 *
 * Findings are FSIMG_ECORRUPT under FSIMG_OP_VERIFY naming the rule and
 * the group or inode. A reason verification is incomplete is reported,
 * as FSIMG_EUNSUPPORTED, only after every pass has found nothing, so a
 * volume that is also corrupt reports its corruption.
 */

#include "config.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "fsimg-endian.h"
#include "internal.h"
#include "meta.h"
#include "ufs.h"

/* An inode record: number (u64), link count (u32), kind (u8), 3 zeros. */
#define	RECORD_BYTES		16u
/* A reference: inode number (u64), role (u8), 7 zeros. */
#define	REFERENCE_BYTES		16u
#define	BUFFER_BYTES		65536u
#define	SECTOR_BYTES		512u

typedef struct inode_record {
	ufs_ino_t	 number;
	uint32_t	 nlink;
	fsimg_entry_kind_t kind;
} inode_record_t;

/*
 * The verifier. claims (freed after pass 2) and records are pass 1's
 * streams, references pass 3's. The pending claim, count fragments at
 * first, is being coalesced and not yet appended; claimed counts every
 * fragment claimed, the pending ones included; place and place_number name
 * what is claiming, for a finding. snapshot is the first snapshot inode
 * the scan met, 0 for none. run is the claim cursor's current item, valid
 * while has_run, in pass 2; record is the record cursor's, valid while
 * has_record, in pass 2 and again, rewound, in pass 4. chunk is the 64 KiB
 * piece of the summary area the buffer holds in pass 2, and totals sums
 * the groups' counts.
 */
typedef struct ufs_verifier {
	fsimg_reader_t		*reader;
	fsimg_owner_runs_t	*claims;
	fsimg_stream_t		*records;
	fsimg_stream_t		*references;
	unsigned char		*derived;	/* the second group block */
	unsigned char		*buffer;	/* sb copy; summary; payload */
	struct fs		*copy;		/* the parsed superblock copy */
	ufs_frag_t		 pending_first;
	uint64_t		 pending_count;
	uint64_t		 claimed;
	const char		*place;
	uint64_t		 place_number;
	ufs_ino_t		 snapshot;
	uint32_t		 listed;	/* snapshot list entries met */
	fsimg_owner_run_t	 run;
	inode_record_t		 record;
	uint64_t		 record_offset;
	uint64_t		 chunk;
	ufs_counts_t		 totals;
	bool			 has_run;
	bool			 has_record;
	bool			 has_chunk;
} ufs_verifier_t;

static fsimg_status_t	as_finding(fsimg_error_t *, fsimg_status_t,
			    const char *, uint64_t);
static fsimg_status_t	claim(ufs_verifier_t *, ufs_frag_t, uint64_t,
			    fsimg_error_t *);
static fsimg_status_t	claim_next(ufs_verifier_t *, fsimg_error_t *);
static fsimg_status_t	claim_visit(fsimg_reader_t *, void *, const ufs_run_t *,
			    bool, fsimg_error_t *);
static fsimg_status_t	claims_drain(ufs_verifier_t *, fsimg_error_t *);
static fsimg_status_t	claims_flush(ufs_verifier_t *, fsimg_error_t *);
static fsimg_status_t	copy_check(ufs_verifier_t *, uint32_t, fsimg_error_t *);
static bool		first_difference(const unsigned char *,
			    const unsigned char *, size_t, size_t, size_t *);
static fsimg_status_t	finding(fsimg_error_t *, fsimg_status_t, const char *,
			    const char *, uint64_t);
static void		bits_set(unsigned char *, uint64_t, uint64_t);
static fsimg_status_t	free_mark(ufs_verifier_t *, uint32_t, unsigned char *,
			    fsimg_error_t *);
static fsimg_status_t	group_compare(ufs_verifier_t *, uint32_t,
			    fsimg_error_t *);
static fsimg_status_t	group_pass(ufs_verifier_t *, fsimg_verify_report_t *,
			    fsimg_error_t *);
static fsimg_status_t	group_scan(ufs_verifier_t *, uint32_t, fsimg_error_t *);
static fsimg_status_t	incomplete(const ufs_verifier_t *, fsimg_error_t *);
static fsimg_status_t	inode_scan(ufs_verifier_t *, ufs_ino_t,
			    const unsigned char *, fsimg_error_t *);
static fsimg_status_t	inode_finding(fsimg_error_t *, const char *,
			    ufs_ino_t);
static fsimg_status_t	join_pass(ufs_verifier_t *, unsigned,
			    fsimg_verify_report_t *, fsimg_error_t *);
static fsimg_status_t	links_check(const ufs_verifier_t *, const uint64_t *,
			    fsimg_error_t *);
static fsimg_status_t	payload_verify(ufs_verifier_t *,
			    fsimg_verify_report_t *, fsimg_error_t *);
static int		reference_compare(const void *, size_t, const void *,
			    size_t, void *);
static fsimg_status_t	reference_next(ufs_verifier_t *, fsimg_stream_t *,
			    uint64_t *, ufs_ino_t *, ufs_role_t *, bool *,
			    fsimg_error_t *);
static fsimg_status_t	reference_sink(void *, const ufs_reference_t *,
			    fsimg_error_t *);
static fsimg_status_t	walk_pass(ufs_verifier_t *, fsimg_verify_report_t *,
			    fsimg_error_t *);
static fsimg_status_t	inodes_mark(ufs_verifier_t *, uint32_t, unsigned char *,
			    ufs_census_t *, fsimg_error_t *);
static fsimg_status_t	record_append(ufs_verifier_t *, const ufs_inode_t *,
			    fsimg_error_t *);
static fsimg_status_t	record_next(ufs_verifier_t *, fsimg_error_t *);
static void		records_rewind(ufs_verifier_t *);
static const char	*region_name(const ufs_cg_layout_t *, size_t);
static fsimg_status_t	scan_pass(ufs_verifier_t *, fsimg_error_t *);
static fsimg_status_t	summary_entry(ufs_verifier_t *, uint32_t,
			    const unsigned char **, fsimg_error_t *);
static fsimg_status_t	super_check(ufs_verifier_t *, fsimg_error_t *);
static fsimg_status_t	unallocated_check(const ufs_geometry_t *,
			    const ufs_inode_t *, const unsigned char *, bool,
			    fsimg_error_t *);
static fsimg_status_t	scratch_corrupt(fsimg_error_t *, const char *);
static fsimg_status_t	verifier_new(fsimg_reader_t *, ufs_verifier_t **,
			    fsimg_error_t *);
static void		verifier_free(ufs_verifier_t *);
static fsimg_status_t	volume_finding(fsimg_error_t *, fsimg_status_t,
			    const char *);
static fsimg_status_t	words_zero(const ufs_geometry_t *, const ufs_inode_t *,
			    const unsigned char *, uint32_t, fsimg_error_t *);

fsimg_status_t
ufs_verify(fsimg_reader_t *reader, unsigned flags,
    fsimg_verify_report_t *report, fsimg_error_t *error)
{
	ufs_verifier_t *v;
	fsimg_status_t status;

	reader->session.progress.phase = "UFS verification";
	status = verifier_new(reader, &v, error);
	if (status != FSIMG_OK)
		return (status);
	status = super_check(v, error);
	if (status == FSIMG_OK)
		status = scan_pass(v, error);
	if (status == FSIMG_OK)
		status = group_pass(v, report, error);
	if (status == FSIMG_OK) {
		/* Pass 2 was the claims' last reader. */
		fsimg_owner_runs_free(v->claims);
		v->claims = NULL;
		status = walk_pass(v, report, error);
	}
	if (status == FSIMG_OK)
		status = join_pass(v, flags, report, error);
	if (status == FSIMG_OK)
		status = fsimg_reader_stable(reader, error);
	if (status == FSIMG_OK)
		status = incomplete(v, error);
	verifier_free(v);
	return (status);
}

/*
 * A finding of verification: what, the rule's static phrase, in place
 * number, as "invalid UFS inode block count in inode 17".
 */
static fsimg_status_t
finding(fsimg_error_t *error, fsimg_status_t status, const char *what,
    const char *place, uint64_t number)
{
	char phrase[160];

	snprintf(phrase, sizeof(phrase), "%s in %s %" PRIu64, what, place,
	    number);
	status = ufs_reject(error, status, phrase);
	if (error != NULL)
		error->operation = FSIMG_OP_VERIFY;
	return (status);
}

/*
 * A rejection by a UFS reading path, the mapper's, the attribute walk's
 * or the read funnel's, met during verification: the place joins its
 * message and it becomes a finding of verification. Only the driver's
 * own rejections, whose messages ufs_reject() begins, are taken; a lower
 * layer's, budget, I/O and every other status pass through unchanged.
 */
static fsimg_status_t
as_finding(fsimg_error_t *error, fsimg_status_t status, const char *place,
    uint64_t number)
{
	size_t used;
	int added;

	if (error == NULL || error->operation != FSIMG_OP_READER ||
	    (strncmp(error->message, "invalid UFS ", 12) != 0 &&
	    strncmp(error->message, "unsupported UFS ", 16) != 0))
		return (status);
	used = strlen(error->message);
	added = snprintf(error->message + used, sizeof(error->message) - used,
	    " in %s %" PRIu64, place, number);
	if (added < 0 || (size_t)added >= sizeof(error->message) - used)
		error->message_truncated = true;
	error->operation = FSIMG_OP_VERIFY;
	return (status);
}

/* A finding that is about an inode, as "unreachable inode 17". */
static fsimg_status_t
inode_finding(fsimg_error_t *error, const char *what, ufs_ino_t number)
{
	char phrase[96];

	snprintf(phrase, sizeof(phrase), "%s %" PRIu64, what, number);
	return (volume_finding(error, FSIMG_ECORRUPT, phrase));
}

/* A finding about the volume as a whole, which names no place. */
static fsimg_status_t
volume_finding(fsimg_error_t *error, fsimg_status_t status, const char *what)
{
	status = ufs_reject(error, status, what);
	if (error != NULL)
		error->operation = FSIMG_OP_VERIFY;
	return (status);
}

/* Damaged scratch, which no image can cause, under the metadata operation. */
static fsimg_status_t
scratch_corrupt(fsimg_error_t *error, const char *what)
{
	return (fsimg_error_set(error, FSIMG_ECORRUPT, 0, FSIMG_OP_METADATA,
	    what));
}

/*
 * The verifier and everything it holds; *out is set only once all exist.
 * The claims domain is the volume's fragments.
 */
static fsimg_status_t
verifier_new(fsimg_reader_t *reader, ufs_verifier_t **out,
    fsimg_error_t *error)
{
	const ufs_geometry_t *g = &ufs_state(reader)->geometry;
	ufs_verifier_t *v;
	fsimg_error_t detail;
	fsimg_status_t status;

	*out = NULL;
	v = fsimg_alloc(reader->ctx, sizeof(*v), &detail);
	if (v == NULL)
		goto failed;
	bzero(v, sizeof(*v));
	v->reader = reader;
	v->derived = fsimg_alloc(reader->ctx, g->cgsize, &detail);
	if (v->derived == NULL)
		goto failed;
	v->buffer = fsimg_alloc(reader->ctx, BUFFER_BYTES, &detail);
	if (v->buffer == NULL)
		goto failed;
	v->copy = fsimg_alloc(reader->ctx, ufs_super_struct_bytes, &detail);
	if (v->copy == NULL)
		goto failed;
	status = fsimg_owner_runs_new(&reader->session, "UFS fragment", 0,
	    g->fs_size, &v->claims, error);
	if (status == FSIMG_OK)
		status = fsimg_stream_new(&reader->session, RECORD_BYTES,
		    RECORD_BYTES, &v->records, error);
	if (status == FSIMG_OK)
		status = fsimg_stream_new(&reader->session, REFERENCE_BYTES,
		    REFERENCE_BYTES, &v->references, error);
	if (status != FSIMG_OK) {
		verifier_free(v);
		return (status);
	}
	*out = v;
	return (FSIMG_OK);
failed:
	verifier_free(v);
	if (error != NULL)
		*error = detail;
	return (detail.status);
}

static void
verifier_free(ufs_verifier_t *v)
{
	if (v == NULL)
		return;
	fsimg_owner_runs_free(v->claims);
	fsimg_stream_free(v->records);
	fsimg_stream_free(v->references);
	fsimg_dealloc(v->derived);
	fsimg_dealloc(v->buffer);
	fsimg_dealloc(v->copy);
	fsimg_dealloc(v);
}

/*
 * Before pass 1: the primary carries no non-critical finding, and a UFS2
 * recovery record, when present, holds the primary's geometry.
 */
static fsimg_status_t
super_check(ufs_verifier_t *v, fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(v->reader);
	unsigned char record[UFS_RECOVERY_BYTES];
	char phrase[64];
	const char *what;
	ufs_voff_t offset;
	fsimg_status_t status;

	if (ufs->features.findings != 0) {
		snprintf(phrase, sizeof(phrase), "superblock field %s",
		    ufs_super_finding(ufs->features.findings));
		return (volume_finding(error, FSIMG_ECORRUPT, phrase));
	}
	if (!ufs_super_recovery_at(ufs->sb, &offset))
		return (FSIMG_OK);
	status = ufs_read_at(v->reader, offset, record, sizeof(record),
	    "recovery record", error);
	if (status != FSIMG_OK)
		return (as_finding(error, status, "cylinder group", 0));
	status = ufs_super_recovery_check(ufs->sb, record, &what);
	if (status != FSIMG_OK)
		return (volume_finding(error, status, what));
	return (FSIMG_OK);
}

/*
 * Pass 1: every group in order, then the last coalesced claim, the
 * snapshot list's every entry met, and the record stream sealed. The
 * summary area is a format claim wherever the superblock places it.
 */
static fsimg_status_t
scan_pass(ufs_verifier_t *v, fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(v->reader);
	const ufs_geometry_t *g = &ufs->geometry;
	ufs_frag_t first;
	uint64_t count;
	fsimg_status_t status;

	ufs_summary_range(g, &first, &count);
	v->place = "summary area at fragment";
	v->place_number = first;
	status = claim(v, first, count, error);
	for (uint32_t c = 0; status == FSIMG_OK && c < g->ncg; c++)
		status = group_scan(v, c, error);
	if (status == FSIMG_OK)
		status = claims_flush(v, error);
	if (status != FSIMG_OK)
		return (status);
	/* Each entry names an inode the scan met; a repeated one cannot. */
	if (v->listed != ufs->snapshots)
		return (volume_finding(error, FSIMG_ECORRUPT,
		    "snapshot list entry naming no snapshot"));
	return (fsimg_stream_seal(v->records, error));
}

/*
 * Scan group c: its superblock copy, its format claim (in group 0
 * everything before the data area, in any other the span from the copy to
 * the data area), its header, then its initialized inodes, each inode
 * block read once into the reader's inode window. Inodes 0 and 1 are
 * reserved and never scanned, as fsck_ffs skips them.
 */
static fsimg_status_t
group_scan(ufs_verifier_t *v, uint32_t c, fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(v->reader);
	const ufs_geometry_t *g = &ufs->geometry;
	ufs_frag_t start = c == 0 ? 0 : ufs_group_sblock(g, c), block;
	ufs_ino_t number;
	uint32_t initialized;
	fsimg_status_t status;

	v->place = "cylinder group";
	v->place_number = c;
	status = fsimg_session_charge(&v->reader->session, 0, 0, 1, error);
	if (status == FSIMG_OK)
		status = copy_check(v, c, error);
	if (status == FSIMG_OK)
		status = claim(v, start, ufs_group_data(g, c) - start, error);
	if (status != FSIMG_OK)
		return (status);
	status = ufs_group_load(v->reader, c, error);
	if (status != FSIMG_OK)
		return (as_finding(error, status, "cylinder group", c));
	initialized = ufs->group.initialized;

	for (uint32_t i = 0; i < initialized; i++) {
		block = ufs_group_inodes(g, c) +
		    (ufs_frag_t)(i / g->inopb) * g->frag;
		status = ufs_inode_block_load(v->reader, block, error);
		if (status != FSIMG_OK)
			return (as_finding(error, status, "cylinder group", c));
		number = (ufs_ino_t)c * g->ipg + i;
		if (number < UFS_ROOT_INODE)
			continue;
		status = inode_scan(v, number, ufs->inode_block.bytes +
		    (size_t)(i % g->inopb) * g->inode_size, error);
		if (status != FSIMG_OK)
			return (status);
	}
	return (FSIMG_OK);
}

/*
 * Group c's superblock copy, the superblock area read at its sblkno, is
 * held to the primary's layout fields by ufs_super_copy_check().
 */
static fsimg_status_t
copy_check(ufs_verifier_t *v, uint32_t c, fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(v->reader);
	const ufs_geometry_t *g = &ufs->geometry;
	ufs_frag_t at = ufs_group_sblock(g, c);
	ufs_voff_t location;
	const char *what;
	fsimg_status_t status;

	status = ufs_read(v->reader, at, v->buffer, UFS_SUPER_AREA_BYTES,
	    "backup superblock", error);
	if (status != FSIMG_OK)
		return (as_finding(error, status, "cylinder group", c));
	/* ufs_read() proved the fragment inside the volume. */
	(void)ufs_frag_offset(g, at, &location);
	status = ufs_super_copy_check(ufs->sb, v->buffer, UFS_SUPER_AREA_BYTES,
	    location, v->copy, &what);
	if (status != FSIMG_OK)
		return (finding(error, status, what,
		    "backup superblock of cylinder group", c));
	return (FSIMG_OK);
}

/*
 * One initialized inode, raw its stored bytes. An unallocated one is held
 * to its rule. An allocated one passes the inode rules and appends its
 * record; then its pointer area, by its form, a closed set: a snapshot's
 * words are recorded as a reason and nothing of its allocation is read;
 * addresses are walked, the walk appending the runs; an inline link, a
 * device and a FIFO or socket hold zero in the words their content leaves.
 * For all but a snapshot the attribute area's runs are claimed and its
 * records walked, and the block count must equal the fragments claimed,
 * in 512-byte units. One unit of work per inode.
 */
static fsimg_status_t
inode_scan(ufs_verifier_t *v, ufs_ino_t number, const unsigned char *raw,
    fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(v->reader);
	const ufs_geometry_t *g = &ufs->geometry;
	uint32_t word = g->version == UFS_VERSION_2 ? 8 : 4;
	ufs_xattr_area_t area;
	ufs_inode_t ino;
	uint64_t held = 0;
	const char *what;
	fsimg_status_t status;
	bool listed;

	status = fsimg_session_charge(&v->reader->session, 0, 0, 1, error);
	if (status != FSIMG_OK)
		return (status);
	listed = ufs_snapshot_listed(&ufs->features, number);
	ufs_inode_decode(g->version, raw, &ino);
	ino.number = number;
	if (ino.mode == 0)
		return (unallocated_check(g, &ino, raw, listed, error));
	/*
	 * Before the inode rules, which refuse a snapshot of another kind as
	 * unsupported: a listed one that is not a snapshot is a finding.
	 */
	if (listed && ((ino.mode & UFS_IFMT) != UFS_IFREG ||
	    (ino.flags & UFS_FLAG_SNAPSHOT) == 0))
		return (finding(error, FSIMG_ECORRUPT,
		    "listed snapshot that is not a flagged regular file",
		    "inode", number));
	v->listed += listed ? 1 : 0;

	status = ufs_inode_check(g, &ufs->features, number, raw, &ino, &what);
	if (status != FSIMG_OK)
		return (finding(error, status, what, "inode", number));
	v->place = "inode";
	v->place_number = number;
	status = record_append(v, &ino, error);
	if (status != FSIMG_OK)
		return (status);

	switch (ino.form) {
	case UFS_FORM_SNAPSHOT:
		if (v->snapshot == 0)
			v->snapshot = number;
		return (FSIMG_OK);
	case UFS_FORM_BLOCKS:
		status = ufs_map_walk(v->reader, &ino, claim_visit, v, &held,
		    error);
		status = as_finding(error, status, "inode", number);
		break;
	case UFS_FORM_INLINE:
		status = words_zero(g, &ino, raw,
		    (uint32_t)((ino.size + word - 1) / word), error);
		break;
	case UFS_FORM_DEVICE:
		status = words_zero(g, &ino, raw, 1, error);
		break;
	case UFS_FORM_NONE:
		status = words_zero(g, &ino, raw, 0, error);
		break;
	}
	if (status != FSIMG_OK)
		return (status);

	status = ufs_xattr_frame(g, &ino, &area, &what);
	if (status != FSIMG_OK)
		return (finding(error, status, what, "inode", number));
	for (uint32_t i = 0; i < area.count; i++) {
		status = claim(v, area.run[i].addr, area.run[i].frags, error);
		if (status != FSIMG_OK)
			return (status);
		held += area.run[i].frags;
	}
	status = ufs_xattr_walk(v->reader, &area, error);
	if (status != FSIMG_OK)
		return (as_finding(error, status, "inode", number));
	if (held * (g->fsize / SECTOR_BYTES) != ino.blocks)
		return (finding(error, FSIMG_ECORRUPT, "inode block count",
		    "inode", number));
	return (FSIMG_OK);
}

/*
 * An unallocated inode has zero size and zero in every pointer word, the
 * rule of fsck_ffs's partially allocated inode, and no snapshot list
 * entry names it.
 */
static fsimg_status_t
unallocated_check(const ufs_geometry_t *g, const ufs_inode_t *ino,
    const unsigned char *raw, bool listed, fsimg_error_t *error)
{
	if (listed)
		return (finding(error, FSIMG_ECORRUPT,
		    "listed snapshot that is unallocated", "inode",
		    ino->number));
	if (ino->size != 0)
		return (finding(error, FSIMG_ECORRUPT,
		    "unallocated inode with a size", "inode", ino->number));
	return (words_zero(g, ino, raw, 0, error));
}

/*
 * The pointer words of ino from first on are zero. The words are read as
 * addresses whatever the form, so an inline target's bytes past its last
 * word count as words too.
 */
static fsimg_status_t
words_zero(const ufs_geometry_t *g, const ufs_inode_t *ino,
    const unsigned char *raw, uint32_t first, fsimg_error_t *error)
{
	ufs_inode_t words = *ino;

	words.form = UFS_FORM_BLOCKS;
	ufs_inode_area_decode(g->version, raw, &words);
	for (uint32_t i = first; i < UFS_INODE_POINTERS; i++)
		if (words.area.addr[i] != 0)
			return (finding(error, FSIMG_ECORRUPT,
			    "pointer word past the inode's content", "inode",
			    ino->number));
	return (FSIMG_OK);
}

/* The record of an allocated inode, appended in inode order. */
static fsimg_status_t
record_append(ufs_verifier_t *v, const ufs_inode_t *ino, fsimg_error_t *error)
{
	unsigned char bytes[RECORD_BYTES] = { 0 };

	fsimg_store_le64(bytes, ino->number);
	fsimg_store_le32(bytes + 8, ino->nlink);
	bytes[12] = (unsigned char)ino->kind;
	return (fsimg_stream_append(v->records, bytes, sizeof(bytes), NULL,
	    error));
}

/* ufs_map_walk()'s visitor: every run it reports, indirect or data. */
static fsimg_status_t
claim_visit(fsimg_reader_t *reader FSIMG_UNUSED, void *arg,
    const ufs_run_t *run, bool indirect FSIMG_UNUSED, fsimg_error_t *error)
{
	return (claim(arg, run->addr, run->frags, error));
}

/*
 * Claim count fragments at first. A run that continues the pending one
 * extends it; any other appends the pending run and replaces it. Once the
 * fragments claimed exceed the volume's, two claims must overlap, and the
 * scan ends there, so trees that repeat blocks end it by the volume's size.
 */
static fsimg_status_t
claim(ufs_verifier_t *v, ufs_frag_t first, uint64_t count,
    fsimg_error_t *error)
{
	uint64_t fs_size = ufs_state(v->reader)->geometry.fs_size;
	fsimg_status_t status;

	if (count == 0)
		return (FSIMG_OK);
	if (count > fs_size || v->claimed > fs_size - count)
		return (finding(error, FSIMG_ECORRUPT,
		    "fragments claimed exceed the volume's", v->place,
		    v->place_number));
	v->claimed += count;
	if (v->pending_count != 0 &&
	    first == v->pending_first + v->pending_count) {
		v->pending_count += count;
		return (FSIMG_OK);
	}
	status = claims_flush(v, error);
	v->pending_first = first;
	v->pending_count = count;
	return (status);
}

/* Append the pending claim, if any. */
static fsimg_status_t
claims_flush(ufs_verifier_t *v, fsimg_error_t *error)
{
	fsimg_status_t status;

	if (v->pending_count == 0)
		return (FSIMG_OK);
	status = fsimg_owner_runs_append(v->claims, v->pending_first,
	    v->pending_count, error);
	v->pending_count = 0;
	return (status);
}

/*
 * Pass 2. With a snapshot the claims lack its fragments and no group can
 * be derived, so the claims are only drained, which still refuses an
 * overlap among those present. Otherwise each group in order is derived
 * and compared, the claims are drained to their end, the superblock's
 * totals are compared with the sums of the groups' counts, and the
 * report takes the free and allocated fragments from them.
 */
static fsimg_status_t
group_pass(ufs_verifier_t *v, fsimg_verify_report_t *report,
    fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(v->reader);
	const ufs_geometry_t *g = &ufs->geometry;
	const char *what;
	uint64_t free;
	fsimg_status_t status;

	status = fsimg_owner_runs_seal(v->claims, error);
	if (status == FSIMG_OK)
		status = claim_next(v, error);
	if (status == FSIMG_OK && v->snapshot != 0)
		return (claims_drain(v, error));
	if (status == FSIMG_OK)
		status = record_next(v, error);
	for (uint32_t c = 0; status == FSIMG_OK && c < g->ncg; c++)
		status = group_compare(v, c, error);
	if (status == FSIMG_OK)
		status = claims_drain(v, error);
	if (status != FSIMG_OK)
		return (status);
	if (v->has_record)
		return (scratch_corrupt(error,
		    "UFS inode record past the last group"));

	status = ufs_super_totals_check(ufs->sb, &v->totals, &what);
	if (status != FSIMG_OK)
		return (volume_finding(error, status, what));
	/* The derived counts are never negative and sum within the volume. */
	free = (uint64_t)v->totals.nbfree * g->frag +
	    (uint64_t)v->totals.nffree;
	report->free_clusters = free;
	report->allocated_clusters = g->fs_size - free;
	return (FSIMG_OK);
}

/*
 * Derive group c's block and compare it with the stored one: the 168-byte
 * header whole, then the maps and summaries over their whole stored
 * length, [iusedoff, nextfreeoff), as pass 5 of fsck_ffs compares them;
 * the bytes between, UFS1's rotational tables, pass 5 does not compare.
 * The first differing byte names what differs. Then the group's entry in
 * the summary area must equal its counts, which join the totals.
 */
static fsimg_status_t
group_compare(ufs_verifier_t *v, uint32_t c, fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(v->reader);
	const ufs_geometry_t *g = &ufs->geometry;
	const unsigned char *stored, *entry;
	ufs_census_t census = { 0 };
	ufs_counts_t counts;
	size_t at;
	const char *what;
	fsimg_status_t status;

	status = fsimg_session_charge(&v->reader->session, 0, 0, 1, error);
	if (status == FSIMG_OK)
		status = ufs_group_load(v->reader, c, error);
	if (status != FSIMG_OK)
		return (as_finding(error, status, "cylinder group", c));
	stored = ufs->group_block.bytes;

	bzero(v->derived, g->cgsize);
	status = free_mark(v, c, v->derived + g->cg.freeoff, error);
	if (status == FSIMG_OK)
		status = inodes_mark(v, c, v->derived + g->cg.iusedoff,
		    &census, error);
	if (status != FSIMG_OK)
		return (status);
	status = ufs_group_derive(g, c, stored, v->derived, &census, &counts,
	    &what);
	if (status != FSIMG_OK)
		return (finding(error, status, what, "cylinder group", c));

	if (first_difference(v->derived, stored, 0, UFS_CG_HEADER_BYTES, &at) ||
	    first_difference(v->derived, stored, g->cg.iusedoff,
	    g->cg.nextfreeoff, &at))
		return (finding(error, FSIMG_ECORRUPT, region_name(&g->cg, at),
		    "cylinder group", c));

	status = summary_entry(v, c, &entry, error);
	if (status != FSIMG_OK)
		return (status);
	if (memcmp(entry, v->derived + UFS_CG_CS_OFFSET, UFS_CS_BYTES) != 0)
		return (finding(error, FSIMG_ECORRUPT, "summary area entry",
		    "cylinder group", c));
	v->totals.ndir += counts.ndir;
	v->totals.nbfree += counts.nbfree;
	v->totals.nifree += counts.nifree;
	v->totals.nffree += counts.nffree;
	return (FSIMG_OK);
}

/* Whether a and b differ in [first, end), and where first if so. */
static bool
first_difference(const unsigned char *a, const unsigned char *b, size_t first,
    size_t end, size_t *at)
{
	for (size_t i = first; i < end; i++)
		if (a[i] != b[i]) {
			*at = i;
			return (true);
		}
	return (false);
}

/*
 * What a byte of a group block at offset belongs to. The cluster
 * summary's first slot is never stored and may share the fragment map's
 * last bytes, so it is named the fragment map.
 */
static const char *
region_name(const ufs_cg_layout_t *layout, size_t offset)
{
	if (offset < UFS_CG_HEADER_BYTES)
		return ("cylinder group header");
	if (offset < layout->freeoff)
		return ("inode map");
	if (layout->clustersumoff != 0 && offset >= layout->clusteroff)
		return ("cluster map");
	if (layout->clustersumoff != 0 &&
	    offset >= (size_t)layout->clustersumoff + 4)
		return ("cluster summary");
	return ("fragment map");
}

/*
 * Set in map, group c's fragment map, the bit of every fragment of the
 * group no claim covers. The claim cursor moves forward only and crosses
 * groups, so pass 2 reads each claim once; a claim reaching past the
 * group stays current for the next.
 */
static fsimg_status_t
free_mark(ufs_verifier_t *v, uint32_t c, unsigned char *map,
    fsimg_error_t *error)
{
	const ufs_geometry_t *g = &ufs_state(v->reader)->geometry;
	ufs_frag_t base = ufs_group_base(g, c);
	ufs_frag_t end = base + ufs_group_frags(g, c), pos = base, stop;
	fsimg_status_t status;

	while (pos < end) {
		if (v->has_run && v->run.end <= pos) {
			status = claim_next(v, error);
			if (status != FSIMG_OK)
				return (status);
		} else if (v->has_run && v->run.first <= pos) {
			pos = v->run.end < end ? v->run.end : end;
		} else {
			stop = v->has_run && v->run.first < end ?
			    v->run.first : end;
			bits_set(map, pos - base, stop - base);
			pos = stop;
		}
	}
	return (FSIMG_OK);
}

/* Set bits [first, end) of map. */
static void
bits_set(unsigned char *map, uint64_t first, uint64_t end)
{
	for (; first < end && first % 8 != 0; first++)
		map[first / 8] |= (unsigned char)(1u << (first % 8));
	if (end - first >= 8) {
		memset(map + first / 8, 0xff, (size_t)((end - first) / 8));
		first += (end - first) / 8 * 8;
	}
	for (; first < end; first++)
		map[first / 8] |= (unsigned char)(1u << (first % 8));
}

/*
 * Set in map, group c's inode map, the bit of every inode the records
 * hold for the group, counting them and the directories among them in
 * census. record_next() keeps the numbers rising, so the records of each
 * group are the next ones below its end.
 */
static fsimg_status_t
inodes_mark(ufs_verifier_t *v, uint32_t c, unsigned char *map,
    ufs_census_t *census, fsimg_error_t *error)
{
	const ufs_geometry_t *g = &ufs_state(v->reader)->geometry;
	ufs_ino_t low = (ufs_ino_t)c * g->ipg, high = low + g->ipg, i;
	fsimg_status_t status;

	while (v->has_record && v->record.number < high) {
		i = v->record.number - low;
		map[i / 8] |= (unsigned char)(1u << (i % 8));
		census->inodes++;
		if (v->record.kind == FSIMG_ENTRY_DIRECTORY)
			census->directories++;
		status = record_next(v, error);
		if (status != FSIMG_OK)
			return (status);
	}
	return (FSIMG_OK);
}

/* Advance the claim cursor; at the end has_run is false. One unit of work. */
static fsimg_status_t
claim_next(ufs_verifier_t *v, fsimg_error_t *error)
{
	fsimg_status_t status;

	v->has_run = false;
	status = fsimg_session_charge(&v->reader->session, 0, 0, 1, error);
	if (status == FSIMG_OK)
		status = fsimg_owner_runs_next(v->claims, &v->run, error);
	if (status == FSIMG_DONE)
		return (FSIMG_OK);
	if (status == FSIMG_OK)
		v->has_run = true;
	return (status);
}

/*
 * Read the claims to their end, so an overlap or a malformed record past
 * the last one a group consumed is still found.
 */
static fsimg_status_t
claims_drain(ufs_verifier_t *v, fsimg_error_t *error)
{
	fsimg_status_t status = FSIMG_OK;

	while (status == FSIMG_OK && v->has_run)
		status = claim_next(v, error);
	return (status);
}

/* Start the record cursor over: the next record_next() reads the first. */
static void
records_rewind(ufs_verifier_t *v)
{
	v->has_record = false;
	v->record_offset = 0;
}

/*
 * Advance the record cursor; at the end has_record is false. Numbers rise
 * strictly and the kind is one the scan writes, as the scan wrote them.
 * One unit of work.
 */
static fsimg_status_t
record_next(ufs_verifier_t *v, fsimg_error_t *error)
{
	static const unsigned char zeros[RECORD_BYTES - 13];
	unsigned char bytes[RECORD_BYTES];
	ufs_ino_t previous = v->has_record ? v->record.number : 0;
	bool first = !v->has_record && v->record_offset == 0;
	fsimg_status_t status;

	v->has_record = false;
	status = fsimg_session_charge(&v->reader->session, 0, 0, 1, error);
	if (status == FSIMG_OK)
		status = fsimg_stream_next(v->records, &v->record_offset, bytes,
		    sizeof(bytes), NULL, error);
	if (status == FSIMG_DONE)
		return (FSIMG_OK);
	if (status != FSIMG_OK)
		return (status);
	v->record = (inode_record_t){ .number = fsimg_load_le64(bytes),
	    .nlink = fsimg_load_le32(bytes + 8),
	    .kind = (fsimg_entry_kind_t)bytes[12] };
	/* A kind is one bit, FSIMG_ENTRY_FILE to FSIMG_ENTRY_SOCKET. */
	if (bytes[12] == 0 || bytes[12] > FSIMG_ENTRY_SOCKET ||
	    (bytes[12] & (bytes[12] - 1)) != 0 ||
	    memcmp(bytes + 13, zeros, sizeof(zeros)) != 0)
		return (scratch_corrupt(error, "invalid UFS inode record"));
	if (!first && v->record.number <= previous)
		return (scratch_corrupt(error,
		    "UFS inode records out of order"));
	v->has_record = true;
	return (FSIMG_OK);
}

/*
 * Group c's 16-byte entry in the summary area, through the buffer, which
 * holds one 64 KiB piece of the area at a time; the groups ask in order,
 * so each piece is read once.
 */
static fsimg_status_t
summary_entry(ufs_verifier_t *v, uint32_t c, const unsigned char **out,
    fsimg_error_t *error)
{
	const ufs_geometry_t *g = &ufs_state(v->reader)->geometry;
	uint64_t at = (uint64_t)c * UFS_CS_BYTES, chunk = at / BUFFER_BYTES;
	uint64_t bytes, length;
	ufs_frag_t first;
	ufs_voff_t base;
	fsimg_status_t status;

	ufs_summary_range(g, &first, &length);
	bytes = length * g->fsize;
	/* The validation sizes the area for every group; this keeps the
	 * buffer's bytes those of the entry asked for regardless. */
	if (at + UFS_CS_BYTES > bytes)
		return (finding(error, FSIMG_ECORRUPT,
		    "summary area too short", "cylinder group", c));
	if (!v->has_chunk || v->chunk != chunk) {
		uint64_t piece = bytes - chunk * BUFFER_BYTES;

		v->has_chunk = false;
		if (piece > BUFFER_BYTES)
			piece = BUFFER_BYTES;
		/* The summary range lies inside the volume. */
		(void)ufs_frag_offset(g, first, &base);
		status = ufs_read_at(v->reader, base + chunk * BUFFER_BYTES,
		    v->buffer, (size_t)piece, "summary area", error);
		if (status != FSIMG_OK)
			return (as_finding(error, status, "cylinder group", c));
		v->chunk = chunk;
		v->has_chunk = true;
	}
	*out = v->buffer + (at - chunk * BUFFER_BYTES);
	return (FSIMG_OK);
}

/*
 * Pass 3: the common walk from the root, unpruned, every entry validated
 * as reading validates it and counted in the report, the root among the
 * directories. prepare reports each live record to reference_sink() while
 * the walk runs. A replayed mapped link's target is read here, by replay,
 * once per name, as reading reads it.
 */
static fsimg_status_t
walk_pass(ufs_verifier_t *v, fsimg_verify_report_t *report,
    fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(v->reader);
	fsimg_status_t status;

	ufs->sink = reference_sink;
	ufs->sink_arg = v;
	report->directories = 1;
	do {
		status = fsimg_walk_next(v->reader, error);
		if (status == FSIMG_OK)
			status = fsimg_verify_account(v->reader, report, error);
	} while (status == FSIMG_OK);
	ufs->sink = NULL;
	ufs->sink_arg = NULL;
	if (status == FSIMG_DONE)
		return (fsimg_stream_seal(v->references, error));
	/*
	 * The walk's own refusals, a repeated name or directory record among
	 * them, are findings too; budget, I/O and scratch failures carry other
	 * operations and pass through.
	 */
	if (error != NULL && error->operation == FSIMG_OP_READER &&
	    (status == FSIMG_ECORRUPT || status == FSIMG_EUNSUPPORTED))
		error->operation = FSIMG_OP_VERIFY;
	return (status);
}

/*
 * The sink: a live record that passed reading's entry rules. Reading
 * accepts a record of type 0 and one whose name has no terminator;
 * fsck_ffs requires every record's type to equal its inode's, and the
 * terminator, so verification refuses both. Otherwise the record becomes
 * one reference.
 */
static fsimg_status_t
reference_sink(void *arg, const ufs_reference_t *reference,
    fsimg_error_t *error)
{
	ufs_verifier_t *v = arg;
	unsigned char bytes[REFERENCE_BYTES] = { 0 };

	if (reference->type == 0)
		return (finding(error, FSIMG_ECORRUPT,
		    "directory record of type 0", "directory inode",
		    reference->directory));
	if (!reference->terminated)
		return (finding(error, FSIMG_ECORRUPT,
		    "directory record name without its terminator",
		    "directory inode", reference->directory));
	fsimg_store_le64(bytes, reference->inode);
	bytes[8] = (unsigned char)reference->role;
	return (fsimg_stream_append(v->references, bytes, sizeof(bytes), NULL,
	    error));
}

/* By inode number. */
static int
reference_compare(const void *a, size_t alen FSIMG_UNUSED, const void *b,
    size_t blen FSIMG_UNUSED, void *argument FSIMG_UNUSED)
{
	uint64_t x = fsimg_load_le64(a), y = fsimg_load_le64(b);

	return ((x > y) - (x < y));
}

/*
 * Pass 4: the references sorted by inode number, merged with the inode
 * records, which pass 1 wrote in that order. Each record takes the
 * references naming its inode, counted by role, and links_check() reads
 * the reference rules off them. A reference below the current record
 * names no allocated inode. Under payload verification each regular file
 * is then read, once whatever its names, and only after its link count
 * matched.
 */
static fsimg_status_t
join_pass(ufs_verifier_t *v, unsigned flags, fsimg_verify_report_t *report,
    fsimg_error_t *error)
{
	fsimg_stream_t *sorted = NULL;
	uint64_t cursor = 0, counts[UFS_ROLE_NAME + 1];
	ufs_ino_t number = 0;
	ufs_role_t role = UFS_ROLE_NAME;
	bool more = false;
	fsimg_status_t status;

	status = fsimg_stream_sort(v->references, reference_compare, NULL,
	    NULL, &sorted, error);
	fsimg_stream_free(v->references);
	v->references = NULL;
	records_rewind(v);
	if (status == FSIMG_OK)
		status = record_next(v, error);
	if (status == FSIMG_OK)
		status = reference_next(v, sorted, &cursor, &number, &role,
		    &more, error);
	while (status == FSIMG_OK && v->has_record) {
		bzero(counts, sizeof(counts));
		while (status == FSIMG_OK && more &&
		    number == v->record.number) {
			counts[role]++;
			status = reference_next(v, sorted, &cursor, &number,
			    &role, &more, error);
		}
		/* A reference below the record names no allocated inode. */
		if (status == FSIMG_OK && more && number < v->record.number)
			break;
		if (status == FSIMG_OK)
			status = links_check(v, counts, error);
		if (status == FSIMG_OK && (flags & FSIMG_VERIFY_PAYLOAD) != 0 &&
		    v->record.kind == FSIMG_ENTRY_FILE)
			status = payload_verify(v, report, error);
		if (status == FSIMG_OK)
			status = record_next(v, error);
	}
	fsimg_stream_free(sorted);
	/* A reference left over, below a record or past the last, is that. */
	if (status == FSIMG_OK && more)
		return (inode_finding(error,
		    "directory entry naming unallocated inode", number));
	return (status);
}

/*
 * The next sorted reference, or *more false at the stream's end. Scratch
 * is untrusted: a record no append wrote fails as damaged scratch. One
 * unit of work.
 */
static fsimg_status_t
reference_next(ufs_verifier_t *v, fsimg_stream_t *sorted, uint64_t *cursor,
    ufs_ino_t *number, ufs_role_t *role, bool *more, fsimg_error_t *error)
{
	static const unsigned char zeros[REFERENCE_BYTES - 9];
	unsigned char bytes[REFERENCE_BYTES];
	fsimg_status_t status;

	*more = false;
	status = fsimg_session_charge(&v->reader->session, 0, 0, 1, error);
	if (status == FSIMG_OK)
		status = fsimg_stream_next(sorted, cursor, bytes, sizeof(bytes),
		    NULL, error);
	if (status == FSIMG_DONE)
		return (FSIMG_OK);
	if (status != FSIMG_OK)
		return (status);
	if (bytes[8] > UFS_ROLE_NAME || memcmp(bytes + 9, zeros,
	    sizeof(zeros)) != 0)
		return (scratch_corrupt(error, "invalid UFS reference record"));
	*number = fsimg_load_le64(bytes);
	*role = (ufs_role_t)bytes[8];
	*more = true;
	return (FSIMG_OK);
}

/*
 * The reference rules for the current inode record, given counts, its
 * references by role, as pass 4 of fsck_ffs applies them: an inode no
 * record names is unreachable; a directory other than the root has exactly
 * one name that is neither "." nor "..", and the root none; and the link
 * count equals the records naming the inode, which for a directory are its
 * name, its own "." and each child's "..". The walk already holds a
 * directory to one parent by its ".." rule, so the name rule restates what
 * the walk guarantees.
 */
static fsimg_status_t
links_check(const ufs_verifier_t *v, const uint64_t *counts,
    fsimg_error_t *error)
{
	const inode_record_t *r = &v->record;
	uint64_t names = counts[UFS_ROLE_NAME];
	uint64_t total = counts[UFS_ROLE_DOT] + counts[UFS_ROLE_DOTDOT] + names;

	if (total == 0)
		return (inode_finding(error, "unreachable inode", r->number));
	if (r->kind == FSIMG_ENTRY_DIRECTORY &&
	    names != (r->number == UFS_ROOT_INODE ? 0 : 1))
		return (finding(error, FSIMG_ECORRUPT,
		    "directory name count", "inode", r->number));
	if (total != r->nlink)
		return (finding(error, FSIMG_ECORRUPT, "link count", "inode",
		    r->number));
	return (FSIMG_OK);
}

/*
 * Payload verification of the current record's regular file. Its inode is
 * loaded again, and when its pointer area holds addresses, a snapshot's
 * not, it is made the reader's current entry, which the common payload
 * step reads through ufs_resolve(): stored bytes once into the buffer, a
 * hole for one unit of work and no read. The walk is over, so nothing else
 * reads the current entry; it is cleared first as the walker clears it
 * before a replay, so no state of the walk's last entry, such as a decoded
 * link target, carries over.
 */
static fsimg_status_t
payload_verify(ufs_verifier_t *v, fsimg_verify_report_t *report,
    fsimg_error_t *error)
{
	fsimg_reader_t *reader = v->reader;
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	ufs_inode_t ino;
	fsimg_status_t status;

	status = ufs_inode_load(reader, v->record.number, &ino, error);
	if (status == FSIMG_OK && ino.form == UFS_FORM_BLOCKS) {
		ufs->current = ino;
		fsimg_reader_entry_clear(reader);
		reader->entry.kind = FSIMG_ENTRY_FILE;
		reader->entry.size = ino.size;
		reader->initialized = ino.size;
		status = fsimg_verify_payload(reader, v->buffer, BUFFER_BYTES,
		    report, error);
	}
	if (status != FSIMG_OK)
		return (as_finding(error, status, "inode", v->record.number));
	return (FSIMG_OK);
}

/*
 * The reasons verification is incomplete, after every pass found
 * nothing, the first named: a volume that is not clean, whose state names
 * the reason; a snapshot, named by its inode; and a check hash fsimg
 * cannot check.
 */
static fsimg_status_t
incomplete(const ufs_verifier_t *v, fsimg_error_t *error)
{
	const ufs_features_t *f = &ufs_state(v->reader)->features;
	char reason[64], phrase[96];

	if (f->journal_unreplayed)
		snprintf(reason, sizeof(reason),
		    "soft-updates journal not replayed");
	else if (!f->clean)
		snprintf(reason, sizeof(reason), "volume not clean");
	else if (v->snapshot != 0)
		snprintf(reason, sizeof(reason), "snapshot in inode %" PRIu64,
		    v->snapshot);
	else if (f->ckhash_unknown)
		snprintf(reason, sizeof(reason), "check hash");
	else
		return (FSIMG_OK);
	snprintf(phrase, sizeof(phrase), "%s; verification is incomplete",
	    reason);
	return (volume_finding(error, FSIMG_EUNSUPPORTED, phrase));
}
