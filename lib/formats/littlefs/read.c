/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * The littlefs reader's open, close and volume information, and the walk of
 * the metadata list that open and verification share. Open visits every pair
 * of the volume, because only their deltas together say whether a move is
 * unfinished, and without that a listing would show one file twice.
 */

#include "config.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "fsimg-endian.h"
#include "internal.h"
#include "littlefs.h"

/* What open gathers over the list besides the reader's own state. */
typedef struct littlefs_open {
	unsigned char	 state[LITTLEFS_STATE_BYTES];	/* XOR of deltas */
	uint32_t	 address_max;	/* on the list */
	littlefs_list_t	 list;
	const char	*torn_reason;		/* of the first torn pair */
} littlefs_open_t;

static fsimg_status_t	block_size_set(fsimg_reader_t *, fsimg_error_t *);
static fsimg_status_t	config_read(fsimg_reader_t *, littlefs_config_t *,
			    fsimg_error_t *);
static void		littlefs_close(fsimg_reader_t *);
static fsimg_status_t	littlefs_open(fsimg_reader_t *,
			    const fsimg_format_variant_t *, fsimg_error_t *);
static fsimg_status_t	open_visit(fsimg_reader_t *, const littlefs_list_t *,
			    void *, fsimg_error_t *);
static void		report(fsimg_reader_t *, const littlefs_open_t *);
static fsimg_status_t	state_set(fsimg_reader_t *, const littlefs_open_t *,
			    fsimg_error_t *);

const fsimg_reader_ops_t fsimg_littlefs_reader_ops = {
	.open = littlefs_open,
	.close = littlefs_close,
	.prepare = littlefs_prepare,
	.replay = littlefs_replay,
	.keys = littlefs_keys,
	.key = littlefs_key,
	.ambiguous = "duplicate littlefs name",
	.name_profile = FSIMG_NAME_PROFILE_PORTABLE,
	.resolve = littlefs_resolve,
	.verify = littlefs_verify
};

fsimg_littlefs_reader_t *
littlefs_reader(const fsimg_reader_t *reader)
{
	return (reader->driver);
}

/*
 * Report a rejection with the phrase naming the field or rule, as "invalid
 * littlefs file size, id 3 in block 9", and return status.
 */
fsimg_status_t
littlefs_reject(fsimg_error_t *error, fsimg_status_t status, const char *what)
{
	char message[sizeof(((fsimg_error_t *)NULL)->message)];

	snprintf(message, sizeof(message), "%s littlefs %s",
	    status == FSIMG_EUNSUPPORTED ? "unsupported" : "invalid", what);
	return (fsimg_error_set(error, status, 0, FSIMG_OP_READER, message));
}

/* A block's volume offset. Both factors are 32 bits, so it cannot wrap. */
uint64_t
littlefs_block_offset(const fsimg_littlefs_reader_t *lfs, uint32_t block)
{
	return ((uint64_t)block * lfs->config.block_bytes);
}

/*
 * Open in the driver design's order: the block size, the identity, the list,
 * the state and the information. Only once the whole list has been walked are
 * its addresses held to the block count, since a grown volume's list can lead
 * past the one its first superblock copy records.
 */
static fsimg_status_t
littlefs_open(fsimg_reader_t *reader,
    const fsimg_format_variant_t *forced FSIMG_UNUSED, fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs;
	littlefs_open_t open = { 0 };
	fsimg_error_t detail;
	fsimg_status_t status;

	lfs = fsimg_alloc(reader->ctx, sizeof(*lfs), &detail);
	if (lfs == NULL) {
		if (error != NULL)
			*error = detail;
		return (detail.status);
	}
	bzero(lfs, sizeof(*lfs));
	reader->driver = lfs;

	status = block_size_set(reader, error);
	if (status == FSIMG_OK)
		status = littlefs_list_walk(reader, open_visit, &open,
		    &open.list, error);
	if (status != FSIMG_OK)
		return (status);
	lfs->config = open.list.config;
	lfs->root = open.list.root;
	if (open.address_max >= lfs->config.blocks)
		return (littlefs_reject(error, FSIMG_ECORRUPT,
		    "metadata pair outside the volume"));
	if (lfs->blocks_present > lfs->config.blocks)
		lfs->blocks_present = lfs->config.blocks;
	status = state_set(reader, &open, error);
	if (status != FSIMG_OK)
		return (status);

	reader->content_domain = (fsimg_extent_domain_t){
		.offset = 0,
		.length = (uint64_t)lfs->config.blocks *
		    lfs->config.block_bytes,
		.unit_bytes = lfs->config.block_bytes
	};
	report(reader, &open);
	return (FSIMG_OK);
}

static void
littlefs_close(fsimg_reader_t *reader)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);

	if (lfs == NULL)
		return;
	fsimg_bitset_free(lfs->claimed);
	fsimg_dealloc(lfs);
	reader->driver = NULL;
}

/*
 * Take block_bytes as the block size, with every other value the widest the
 * format allows, until the list has given the root's configuration.
 */
void
littlefs_geometry_set(fsimg_reader_t *reader, uint32_t block_bytes)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	uint64_t blocks = reader->slice_bytes / block_bytes;

	lfs->blocks_present = blocks > LITTLEFS_BLOCKS_MAX ?
	    LITTLEFS_BLOCKS_MAX : (uint32_t)blocks;
	lfs->config = (littlefs_config_t){
		.block_bytes = block_bytes,
		.blocks = LITTLEFS_BLOCKS_MAX,
		.name_max = LITTLEFS_NAME_MAX,
		.file_max = LITTLEFS_FILE_MAX,
		.attribute_max = LITTLEFS_ATTRIBUTE_MAX
	};
}

/*
 * Discover the block size and settle the identity. A version 1 volume is
 * refused by name here too, since an assumed identity runs no probe.
 */
static fsimg_status_t
block_size_set(fsimg_reader_t *reader, fsimg_error_t *error)
{
	uint32_t block_bytes = 0;
	const unsigned char *bytes;
	bool named = false;
	fsimg_status_t status;

	if (reader->slice_bytes >= LITTLEFS_VERSION_1_BYTES) {
		status = littlefs_log_bytes(reader, 0,
		    LITTLEFS_VERSION_1_BYTES, &bytes, error);
		if (status != FSIMG_OK)
			return (status);
		if (littlefs_version_1(bytes))
			return (littlefs_reject(error, FSIMG_EUNSUPPORTED,
			    "version 1"));
	}
	status = littlefs_block_size(reader, &block_bytes, &named, error);
	if (status == FSIMG_OK)
		status = fsimg_reader_identity(reader, named,
		    "no littlefs superblock", "littlefs superblock name",
		    error);
	if (status != FSIMG_OK)
		return (status);
	if (block_bytes < LITTLEFS_BLOCK_MIN ||
	    block_bytes > reader->slice_bytes)
		return (littlefs_reject(error, FSIMG_ECORRUPT,
		    "superblock block size"));
	littlefs_geometry_set(reader, block_bytes);
	return (FSIMG_OK);
}

/*
 * Take the loaded pair as the next of the superblock chain if it is one, and
 * learn from it. The chain is the run of pairs from the start of the list
 * whose first entry is a superblock's; the last of them is the root's first
 * pair. The first pair of all may instead be empty with a hard tail, since
 * releases before 2.11 move the superblock out of it along with the root.
 * *links says whether the pairs so far leave room for another: only the last
 * of the chain may hold files or lack a hard tail.
 */
static fsimg_status_t
chain_step(fsimg_reader_t *reader, littlefs_list_t *list, bool *links,
    fsimg_error_t *error)
{
	const littlefs_table_t *table = &littlefs_reader(reader)->table;
	bool start = list->pairs == 0;
	bool rooted = list->config.version != 0;
	bool super = table->count != 0 && littlefs_table_entry(table,
	    0)->type == LITTLEFS_TYPE_SUPER;
	fsimg_status_t status;

	if (!super) {
		if (start && table->count == 0 && table->hard_tail) {
			*links = true;
			list->chain_pairs++;
		} else if (!rooted)
			return (littlefs_reject(error, FSIMG_ECORRUPT,
			    "metadata list without a superblock entry"));
		return (FSIMG_OK);
	}
	if (!start && (!*links || list->chain_pairs != list->pairs))
		return (littlefs_reject(error, FSIMG_ECORRUPT,
		    "superblock entry outside the superblock chain"));
	*links = table->count == 1 && table->hard_tail;
	list->chain_pairs++;
	status = config_read(reader, &list->config, error);
	list->root = table->pair;
	return (status);
}

/*
 * Visit every pair of the list in order, with the pair loaded and *list
 * counting it. A list visits no more pairs than the input can hold, so a loop
 * ends as corruption without being detected as one.
 */
fsimg_status_t
littlefs_list_walk(fsimg_reader_t *reader, littlefs_list_visit_t visit,
    void *argument, littlefs_list_t *list, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	const littlefs_table_t *table = &lfs->table;
	littlefs_pair_t pair = { .block = { 0, 1 } };
	bool links = false;
	fsimg_status_t status;

	bzero(list, sizeof(*list));
	do {
		if (list->pairs != 0 && list->pairs == lfs->blocks_present / 2)
			return (littlefs_reject(error, FSIMG_ECORRUPT,
			    "metadata list longer than the volume"));
		status = littlefs_pair_check(reader, pair,
		    list->config.version == 0 ? LITTLEFS_BLOCKS_MAX :
		    list->config.blocks, error);
		if (status == FSIMG_OK)
			status = littlefs_pair_load(reader, pair, error);
		if (status == FSIMG_OK)
			status = chain_step(reader, list, &links, error);
		if (status == FSIMG_OK)
			status = littlefs_table_limits(reader, &list->config,
			    error);
		if (status != FSIMG_OK)
			return (status);
		list->pairs++;
		if (table->torn)
			list->torn_pairs++;
		status = visit(reader, list, argument, error);
		pair = table->tail;
	} while (status == FSIMG_OK && table->has_tail);
	if (status == FSIMG_OK && list->config.version == 0)
		return (littlefs_reject(error, FSIMG_ECORRUPT,
		    "metadata list without a superblock entry"));
	return (status);
}

/*
 * Read the configuration of the loaded pair's superblock entry. Every copy
 * agrees on the major version, which the codec holds to 2, and on the block
 * size; a later copy replaces the other values, as the reference rewrites
 * only the last when it upgrades or grows a volume.
 */
static fsimg_status_t
config_read(fsimg_reader_t *reader, littlefs_config_t *config,
    fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	const littlefs_slot_t *slot = littlefs_table_entry(&lfs->table, 0);
	uint64_t base = littlefs_block_offset(lfs, lfs->table.block);
	const unsigned char *bytes;
	const char *what;
	char phrase[64];
	bool named;
	fsimg_status_t status;

	status = littlefs_log_bytes(reader, base + slot->name_at,
	    LITTLEFS_MAGIC_BYTES, &bytes, error);
	if (status != FSIMG_OK)
		return (status);
	named = bcmp(bytes, LITTLEFS_MAGIC, LITTLEFS_MAGIC_BYTES) == 0;
	status = fsimg_reader_identity(reader, named,
	    "invalid littlefs superblock name", "littlefs superblock name",
	    error);
	if (status == FSIMG_OK)
		status = littlefs_log_bytes(reader, base + slot->content.at,
		    LITTLEFS_CONFIG_BYTES, &bytes, error);
	if (status != FSIMG_OK)
		return (status);

	status = littlefs_config_decode(bytes, config, &what);
	if (status == FSIMG_EUNSUPPORTED) {
		snprintf(phrase, sizeof(phrase), "%s %" PRIu32 ".%" PRIu32,
		    what, config->version >> 16, config->version & 0xffff);
		what = phrase;
	} else if (status == FSIMG_OK &&
	    config->block_bytes != lfs->config.block_bytes) {
		status = FSIMG_ECORRUPT;
		what = "superblock block size that differs between copies";
	}
	return (status == FSIMG_OK ? FSIMG_OK :
	    littlefs_reject(error, status, what));
}

/* Gather what the whole list says: the state, the highest address, tears. */
static fsimg_status_t
open_visit(fsimg_reader_t *reader, const littlefs_list_t *list FSIMG_UNUSED,
    void *argument, fsimg_error_t *error FSIMG_UNUSED)
{
	const littlefs_table_t *table = &littlefs_reader(reader)->table;
	littlefs_open_t *open = argument;

	for (size_t i = 0; i < sizeof(open->state); i++)
		open->state[i] ^= table->state[i];
	for (size_t i = 0; i < 2; i++) {
		if (table->pair.block[i] > open->address_max)
			open->address_max = table->pair.block[i];
	}
	if (table->torn && open->torn_reason == NULL)
		open->torn_reason = table->torn_reason;
	return (FSIMG_OK);
}

static fsimg_status_t
state_set(fsimg_reader_t *reader, const littlefs_open_t *open,
    fsimg_error_t *error)
{
	if (!littlefs_state_decode(open->state,
	    &littlefs_reader(reader)->state))
		return (littlefs_reject(error, FSIMG_ECORRUPT,
		    "global state"));
	return (FSIMG_OK);
}

static void
detail_add(fsimg_volume_info_t *info, const char *name, uint64_t value)
{
	fsimg_volume_detail_t *detail = &info->details[info->detail_count++];

	snprintf(detail->name, sizeof(detail->name), "%s", name);
	detail->value = value;
}

/*
 * The volume information. The clean flag covers what open saw; damage past a
 * pair's last commit that only its unwritten tail shows is verification's to
 * find.
 */
static void
report(fsimg_reader_t *reader, const littlefs_open_t *open)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	const littlefs_config_t *config = &lfs->config;
	fsimg_volume_info_t *info = &reader->info;
	fsimg_volume_text_t *text;

	strcpy(info->format, "littlefs");
	snprintf(info->profile, sizeof(info->profile),
	    "littlefs disk version %" PRIu32 ".%" PRIu32,
	    config->version >> 16, config->version & 0xffff);
	info->valid |= FSIMG_VOLUME_GEOMETRY;
	info->volume_bytes = reader->content_domain.length;
	info->allocation_units = config->blocks;
	info->allocation_unit_bytes = config->block_bytes;
	info->sector_bytes = config->block_bytes;
	info->time_basis = FSIMG_TIME_UTC;
	info->scope = FSIMG_VALIDATION_HEADER;
	info->clean = !lfs->state.move && !lfs->state.out_of_step &&
	    open->list.torn_pairs == 0;

	detail_add(info, "name_max", config->name_max);
	detail_add(info, "file_max", config->file_max);
	detail_add(info, "attribute_max", config->attribute_max);
	detail_add(info, "pairs", open->list.pairs);
	detail_add(info, "superblock_pairs", open->list.chain_pairs);
	detail_add(info, "torn_pairs", open->list.torn_pairs);

	text = &info->texts[info->text_count++];
	strcpy(text->name, "state");
	snprintf(text->value, sizeof(text->value), "%s%s%s%s%s",
	    info->clean ? "clean" : "not clean",
	    lfs->state.move ? ", unfinished move" : "",
	    lfs->state.out_of_step ? ", list not in step with the tree" : "",
	    open->torn_reason != NULL ? ", torn pair: " : "",
	    open->torn_reason != NULL ? open->torn_reason : "");
}
