/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * Full verification (specs/design-littlefs.md#verification). The list is
 * walked once more, then the tree. Both record the pairs they meet, and the
 * tree also every block it owns: sorted, the claims show whether a block has
 * two owners, and the two sets of pairs whether the list and the tree agree.
 * What each pair's bytes must satisfy is the loader's to check, for every
 * pair either walk loads.
 *
 * A reason verification is incomplete, a power loss the volume still shows,
 * is reported only after every rule has found nothing, so a broken volume is
 * always reported as broken.
 */

#include "config.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "fsimg-endian.h"
#include "internal.h"
#include "littlefs.h"

#define BUFFER_BYTES		65536u
/* A pair, as its lower and its higher block address (u32 each). */
#define PAIR_RECORD_BYTES	8u

struct littlefs_verifier {
	fsimg_owner_runs_t *claims;
	fsimg_stream_t	*list;		/* pairs the list holds */
	fsimg_stream_t	*tree;		/* pairs of the chain and the tree */
	unsigned char	*buffer;	/* for payload, NULL when not asked */
	littlefs_pair_t	 root;		/* as open found it */
	uint64_t	 claimed;	/* blocks, never above the volume's */
	/* A run of file blocks not yet appended to the claims. */
	uint32_t	 run_first;
	uint32_t	 run_end;	/* 0: no run */
	bool		 move_found;	/* the move's source entry exists */
	/* The first torn pair and why, or a NULL reason. */
	littlefs_pair_t	 torn;
	const char	*torn_reason;
	size_t		 name_length;	/* of the directory's last name */
	unsigned char	 name[LITTLEFS_NAME_MAX];
};

static fsimg_status_t	blocks_claim(fsimg_reader_t *, uint32_t, uint32_t,
			    fsimg_error_t *);
static fsimg_status_t	claims_drain(fsimg_reader_t *, fsimg_verify_report_t *,
			    fsimg_error_t *);
static fsimg_status_t	file_check(fsimg_reader_t *, fsimg_error_t *);
static fsimg_status_t	finding(fsimg_error_t *, fsimg_status_t, const char *);
static fsimg_status_t	incomplete(const fsimg_reader_t *, fsimg_error_t *);
static fsimg_status_t	list_visit(fsimg_reader_t *, const littlefs_list_t *,
			    void *, fsimg_error_t *);
static fsimg_status_t	pair_claim(fsimg_reader_t *, littlefs_pair_t,
			    fsimg_error_t *);
static fsimg_status_t	pair_judge(fsimg_reader_t *, fsimg_error_t *);
static fsimg_status_t	pair_record(fsimg_stream_t *, littlefs_pair_t,
			    fsimg_error_t *);
static int		pair_record_compare(const void *, size_t, const void *,
			    size_t, void *);
static fsimg_status_t	pairs_compare(fsimg_reader_t *, fsimg_error_t *);
static fsimg_status_t	run_add(fsimg_reader_t *, uint32_t, fsimg_error_t *);
static fsimg_status_t	run_flush(fsimg_reader_t *, fsimg_error_t *);
static fsimg_status_t	state_check(const fsimg_reader_t *, fsimg_error_t *);
static fsimg_status_t	tree_walk(fsimg_reader_t *, fsimg_verify_report_t *,
			    fsimg_error_t *);
static fsimg_status_t	verifier_new(fsimg_reader_t *, unsigned,
			    fsimg_error_t *);
static void		verifier_free(fsimg_littlefs_reader_t *);

fsimg_status_t
littlefs_verify(fsimg_reader_t *reader, unsigned flags,
    fsimg_verify_report_t *report, fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	littlefs_list_t list;
	fsimg_status_t status;

	reader->session.progress.phase = "littlefs verification";
	status = verifier_new(reader, flags, error);
	if (status == FSIMG_OK)
		status = littlefs_list_walk(reader, list_visit, NULL, &list,
		    error);
	if (status == FSIMG_OK)
		status = state_check(reader, error);
	if (status == FSIMG_OK)
		status = tree_walk(reader, report, error);
	if (status == FSIMG_OK)
		status = claims_drain(reader, report, error);
	if (status == FSIMG_OK && !lfs->state.out_of_step)
		status = pairs_compare(reader, error);
	if (status == FSIMG_OK)
		status = fsimg_reader_stable(reader, error);
	if (status == FSIMG_OK)
		status = incomplete(reader, error);
	if (status == FSIMG_OK) {
		reader->info.free_bytes = report->free_clusters *
		    lfs->config.block_bytes;
		reader->info.valid |= FSIMG_VOLUME_FREE;
	}
	verifier_free(lfs);
	return (status);
}

/* A finding about the volume, which names no driver operation. */
static fsimg_status_t
finding(fsimg_error_t *error, fsimg_status_t status, const char *what)
{
	status = littlefs_reject(error, status, what);
	if (error != NULL)
		error->operation = FSIMG_OP_VERIFY;
	return (status);
}

/* While the reader holds a verifier, every load checks the unwritten tail. */
static fsimg_status_t
verifier_new(fsimg_reader_t *reader, unsigned flags, fsimg_error_t *error)
{
	littlefs_verifier_t *v;
	fsimg_error_t detail;
	fsimg_status_t status;

	v = fsimg_alloc(reader->ctx, sizeof(*v), &detail);
	if (v == NULL) {
		if (error != NULL)
			*error = detail;
		return (detail.status);
	}
	bzero(v, sizeof(*v));
	v->root = littlefs_reader(reader)->root;
	littlefs_reader(reader)->verifier = v;
	if ((flags & FSIMG_VERIFY_PAYLOAD) != 0) {
		v->buffer = fsimg_alloc(reader->ctx, BUFFER_BYTES, &detail);
		if (v->buffer == NULL) {
			if (error != NULL)
				*error = detail;
			return (detail.status);
		}
	}
	status = fsimg_owner_runs_new(&reader->session, "littlefs block", 0,
	    littlefs_reader(reader)->config.blocks, &v->claims, error);
	if (status == FSIMG_OK)
		status = fsimg_stream_new(&reader->session, PAIR_RECORD_BYTES,
		    PAIR_RECORD_BYTES, &v->list, error);
	if (status == FSIMG_OK)
		status = fsimg_stream_new(&reader->session, PAIR_RECORD_BYTES,
		    PAIR_RECORD_BYTES, &v->tree, error);
	return (status);
}

static void
verifier_free(fsimg_littlefs_reader_t *lfs)
{
	littlefs_verifier_t *v = lfs->verifier;

	if (v == NULL)
		return;
	fsimg_stream_free(v->tree);
	fsimg_stream_free(v->list);
	fsimg_owner_runs_free(v->claims);
	fsimg_dealloc(v->buffer);
	fsimg_dealloc(v);
	lfs->verifier = NULL;
}

/*
 * Claim blocks [first, end) for one owner. No sound volume claims more than
 * it has, and the count is held to that as claims are made, so files that
 * share blocks cannot make payload verification read a block over and over.
 */
static fsimg_status_t
blocks_claim(fsimg_reader_t *reader, uint32_t first, uint32_t end,
    fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);

	lfs->verifier->claimed += end - first;
	if (lfs->verifier->claimed > lfs->config.blocks)
		return (finding(error, FSIMG_ECORRUPT,
		    "block count: more blocks in use than the volume has"));
	return (fsimg_owner_runs_append(lfs->verifier->claims, first,
	    end - first, error));
}

static fsimg_status_t
pair_claim(fsimg_reader_t *reader, littlefs_pair_t pair, fsimg_error_t *error)
{
	fsimg_status_t status;

	status = blocks_claim(reader, pair.block[0], pair.block[0] + 1,
	    error);
	if (status == FSIMG_OK)
		status = blocks_claim(reader, pair.block[1],
		    pair.block[1] + 1, error);
	return (status);
}

/* Add the loaded pair to a set, whichever order its addresses came in. */
static fsimg_status_t
pair_record(fsimg_stream_t *stream, littlefs_pair_t pair, fsimg_error_t *error)
{
	unsigned char record[PAIR_RECORD_BYTES];
	uint32_t low = pair.block[0], high = pair.block[1];

	if (low > high) {
		low = pair.block[1];
		high = pair.block[0];
	}
	fsimg_store_le32(record, low);
	fsimg_store_le32(record + 4, high);
	return (fsimg_stream_append(stream, record, sizeof(record), NULL,
	    error));
}

/* What both walks check of the loaded pair, and note of it for the end. */
static fsimg_status_t
pair_judge(fsimg_reader_t *reader, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	const littlefs_table_t *table = &lfs->table;
	littlefs_verifier_t *v = lfs->verifier;

	if (table->attribute_longest > lfs->config.attribute_max)
		return (finding(error, FSIMG_ECORRUPT,
		    "attribute longer than the volume's maximum"));
	if (table->torn && v->torn_reason == NULL) {
		v->torn = table->pair;
		v->torn_reason = table->torn_reason;
	}
	if (lfs->state.move && lfs->state.move_id < table->count &&
	    littlefs_table_entry(table, lfs->state.move_id)->type !=
	    LITTLEFS_TYPE_SUPER &&
	    littlefs_pair_overlaps(lfs->state.move_pair, table->pair))
		v->move_found = true;
	return (FSIMG_OK);
}

/*
 * One pair of the list. A pair of the superblock chain before the root is in
 * no directory, so its blocks are claimed here; the root's are claimed by the
 * walk of the tree, as every other directory's.
 */
static fsimg_status_t
list_visit(fsimg_reader_t *reader, const littlefs_list_t *list,
    void *argument FSIMG_UNUSED, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	const littlefs_table_t *table = &lfs->table;
	littlefs_verifier_t *v = lfs->verifier;
	bool chain = list->chain_pairs == list->pairs;
	fsimg_status_t status;

	status = pair_judge(reader, error);
	if (status == FSIMG_OK)
		status = pair_record(v->list, table->pair, error);
	if (status != FSIMG_OK || !chain ||
	    littlefs_pair_overlaps(table->pair, v->root))
		return (status);
	status = pair_record(v->tree, table->pair, error);
	if (status == FSIMG_OK)
		status = pair_claim(reader, table->pair, error);
	return (status);
}

/*
 * One pair of the directory being prepared, before its entries are admitted:
 * record it, claim its blocks and hold its names to the directory's order. A
 * device finds a name by that order, so one out of place is a file it cannot
 * open.
 */
fsimg_status_t
littlefs_verify_pair(fsimg_reader_t *reader, bool first, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	const littlefs_table_t *table = &lfs->table;
	littlefs_verifier_t *v = lfs->verifier;
	uint64_t base = littlefs_block_offset(lfs, table->block);
	const littlefs_slot_t *slot;
	const unsigned char *name;
	fsimg_status_t status;

	if (first)
		v->name_length = 0;
	status = pair_judge(reader, error);
	if (status == FSIMG_OK)
		status = pair_record(v->tree, table->pair, error);
	if (status == FSIMG_OK)
		status = pair_claim(reader, table->pair, error);
	for (unsigned id = 0; id < table->count && status == FSIMG_OK; id++) {
		slot = littlefs_table_entry(table, id);
		if (slot->type == LITTLEFS_TYPE_SUPER)
			continue;
		status = littlefs_log_bytes(reader, base + slot->name_at,
		    slot->name_length, &name, error);
		if (status != FSIMG_OK)
			break;
		if (v->name_length != 0 && littlefs_name_compare(v->name,
		    v->name_length, name, slot->name_length) >= 0)
			return (finding(error, FSIMG_ECORRUPT,
			    "directory: names out of order or repeated"));
		bcopy(name, v->name, slot->name_length);
		v->name_length = slot->name_length;
	}
	return (status);
}

/* The rules of the global state that reading does not need. */
static fsimg_status_t
state_check(const fsimg_reader_t *reader, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);

	if (lfs->state.low_bits)
		return (finding(error, FSIMG_ECORRUPT,
		    "global state: reserved bits set"));
	if (lfs->state.move && !lfs->state.out_of_step &&
	    !lfs->verifier->move_found)
		return (finding(error, FSIMG_ECORRUPT,
		    "global state: unfinished move of a missing entry"));
	return (FSIMG_OK);
}

/* Append the pending run of file blocks to the claims. */
static fsimg_status_t
run_flush(fsimg_reader_t *reader, fsimg_error_t *error)
{
	littlefs_verifier_t *v = littlefs_reader(reader)->verifier;
	uint32_t end = v->run_end;

	if (end == 0)
		return (FSIMG_OK);
	v->run_end = 0;
	return (blocks_claim(reader, v->run_first, end, error));
}

/* Claim one file block, joined to the pending run when it borders on it. */
static fsimg_status_t
run_add(fsimg_reader_t *reader, uint32_t block, fsimg_error_t *error)
{
	littlefs_verifier_t *v = littlefs_reader(reader)->verifier;
	fsimg_status_t status;

	if (v->run_end != 0 && block == v->run_end) {
		v->run_end++;
		return (FSIMG_OK);
	}
	if (v->run_end != 0 && block + 1 == v->run_first) {
		v->run_first--;
		return (FSIMG_OK);
	}
	status = run_flush(reader, error);
	v->run_first = block;
	v->run_end = block + 1;
	return (status);
}

/*
 * Check every pointer of the current file and claim its blocks, from the last
 * block to the first through pointer 0 of each. Block k has pointer x only
 * when 2^x divides k, so it names the next block down with a pointer of that
 * level or block 0: at most one pointer of each level waits to be met.
 */
static fsimg_status_t
file_check(fsimg_reader_t *reader, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	const littlefs_entry_t *entry = &lfs->current;
	littlefs_hop_t expected[LITTLEFS_LEVELS_MAX] = { { 0, 0 } };
	uint32_t pointers[LITTLEFS_LEVELS_MAX];
	uint32_t waiting = 0;		/* bit x: expected[x] is not met yet */
	littlefs_hop_t hop;
	unsigned count;
	char phrase[96];
	fsimg_status_t status;

	if (entry->struct_type != LITTLEFS_TYPE_SKIP_LIST || entry->size == 0)
		return (FSIMG_OK);
	hop.index = littlefs_skip_blocks(lfs->config.block_bytes,
	    entry->size) - 1;
	hop.address = entry->head;
	for (;;) {
		count = littlefs_skip_pointers(hop.index);
		status = littlefs_skip_read(reader, hop, 0, count, pointers,
		    error);
		if (status == FSIMG_OK)
			status = run_add(reader, hop.address, error);
		if (status != FSIMG_OK)
			return (status);
		for (unsigned x = 0; waiting >> x != 0; x++) {
			if ((waiting >> x & 1) == 0 ||
			    expected[x].index != hop.index)
				continue;
			if (expected[x].address != hop.address) {
				snprintf(phrase, sizeof(phrase),
				    "pointer %u to file block %" PRIu32, x,
				    hop.index);
				return (finding(error, FSIMG_ECORRUPT,
				    phrase));
			}
			waiting &= ~(UINT32_C(1) << x);
		}
		if (hop.index == 0)
			return (run_flush(reader, error));
		for (unsigned x = 0; x < count; x++) {
			expected[x] = (littlefs_hop_t){
				.index = hop.index - (UINT32_C(1) << x),
				.address = pointers[x]
			};
			waiting |= UINT32_C(1) << x;
		}
		hop = expected[0];
	}
}

/* Walk the whole tree, omitted entries included. */
static fsimg_status_t
tree_walk(fsimg_reader_t *reader, fsimg_verify_report_t *report,
    fsimg_error_t *error)
{
	littlefs_verifier_t *v = littlefs_reader(reader)->verifier;
	fsimg_status_t status;

	report->directories = 1;
	for (;;) {
		status = fsimg_walk_next(reader, error);
		if (status == FSIMG_DONE)
			return (FSIMG_OK);
		if (status == FSIMG_OK)
			status = fsimg_verify_account(reader, report, error);
		if (status != FSIMG_OK)
			return (status);
		if (reader->entry.kind == FSIMG_ENTRY_DIRECTORY)
			continue;
		status = file_check(reader, error);
		if (status == FSIMG_OK && v->buffer != NULL)
			status = fsimg_verify_payload(reader, v->buffer,
			    BUFFER_BYTES, report, error);
		if (status != FSIMG_OK)
			return (fsimg_reader_name_entry(reader, status,
			    error));
	}
}

/* Refuse overlapping claims and count the blocks in use. */
static fsimg_status_t
claims_drain(fsimg_reader_t *reader, fsimg_verify_report_t *report,
    fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	fsimg_owner_run_t run;
	fsimg_status_t status;

	status = fsimg_owner_runs_seal(lfs->verifier->claims, error);
	while (status == FSIMG_OK) {
		status = fsimg_owner_runs_next(lfs->verifier->claims, &run,
		    error);
		if (status == FSIMG_OK)
			report->allocated_clusters += run.end - run.first;
	}
	if (status != FSIMG_DONE)
		return (status);
	report->free_clusters = lfs->config.blocks -
	    report->allocated_clusters;
	return (FSIMG_OK);
}

static int
pair_record_compare(const void *a, size_t a_length FSIMG_UNUSED,
    const void *b, size_t b_length FSIMG_UNUSED, void *argument FSIMG_UNUSED)
{
	uint64_t left = (uint64_t)fsimg_load_le32(a) << 32 |
	    fsimg_load_le32((const unsigned char *)a + 4);
	uint64_t right = (uint64_t)fsimg_load_le32(b) << 32 |
	    fsimg_load_le32((const unsigned char *)b + 4);

	return ((left > right) - (left < right));
}

/*
 * Require the list and the tree to hold the same pairs. The claims already
 * refused a pair the tree holds twice, so equal streams have no repeats.
 */
static fsimg_status_t
pairs_compare(fsimg_reader_t *reader, fsimg_error_t *error)
{
	littlefs_verifier_t *v = littlefs_reader(reader)->verifier;
	fsimg_stream_t *sources[2] = { v->list, v->tree };
	fsimg_stream_t *sorted[2] = { NULL, NULL };
	unsigned char record[2][PAIR_RECORD_BYTES];
	uint64_t cursor[2] = { 0, 0 };
	fsimg_status_t next[2], status = FSIMG_OK;
	bool differ;

	for (unsigned i = 0; i < 2 && status == FSIMG_OK; i++) {
		status = fsimg_stream_seal(sources[i], error);
		if (status == FSIMG_OK)
			status = fsimg_stream_sort(sources[i],
			    pair_record_compare, NULL, NULL, &sorted[i],
			    error);
	}
	while (status == FSIMG_OK) {
		status = fsimg_session_charge(&reader->session, 0, 0, 1,
		    error);
		for (unsigned i = 0; i < 2 && status == FSIMG_OK; i++) {
			next[i] = fsimg_stream_next(sorted[i], &cursor[i],
			    record[i], sizeof(record[i]), NULL, error);
			if (next[i] != FSIMG_OK && next[i] != FSIMG_DONE)
				status = next[i];
		}
		if (status != FSIMG_OK)
			break;
		differ = next[0] != next[1] || (next[0] == FSIMG_OK &&
		    bcmp(record[0], record[1], sizeof(record[0])) != 0);
		if (differ)
			status = finding(error, FSIMG_ECORRUPT,
			    "metadata list: its pairs are not the tree's");
		else if (next[0] == FSIMG_DONE)
			break;
	}
	fsimg_stream_free(sorted[0]);
	fsimg_stream_free(sorted[1]);
	return (status);
}

/* The first reason the volume cannot be certified, once nothing is wrong. */
static fsimg_status_t
incomplete(const fsimg_reader_t *reader, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	const littlefs_verifier_t *v = lfs->verifier;
	char phrase[192];

	if (lfs->state.move)
		snprintf(phrase, sizeof(phrase), "volume state: unfinished "
		    "move; verification is incomplete");
	else if (lfs->state.out_of_step)
		snprintf(phrase, sizeof(phrase), "volume state: list not in "
		    "step with the tree; verification is incomplete");
	else if (v->torn_reason != NULL)
		snprintf(phrase, sizeof(phrase), "volume state: metadata pair "
		    "%" PRIu32 " and %" PRIu32 " torn, %s; verification is "
		    "incomplete", v->torn.block[0], v->torn.block[1],
		    v->torn_reason);
	else
		return (FSIMG_OK);
	return (finding(error, FSIMG_EUNSUPPORTED, phrase));
}
