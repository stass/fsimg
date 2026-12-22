/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * Metadata blocks (specs/design-littlefs.md#metadata-pairs). A block is a log
 * of commits, each a run of tags sealed by a CRC. This file is the one reader
 * of them, and log_next() the one interpreter of a tag's framing: block size
 * discovery, the scan and the replay all step through it.
 *
 * littlefs_pair_load() turns two block addresses into the pair table in two
 * passes. The scan finds where the last sealed commit ends and stores nothing
 * else, so bytes no CRC vouches for never reach the table; the replay then
 * applies the tags up to that end.
 */

#include "config.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "fsimg-endian.h"
#include "internal.h"
#include "littlefs.h"

/* A position in one block's log. */
typedef struct littlefs_log {
	uint64_t	 base;		/* the block's volume offset */
	uint32_t	 block;
	uint32_t	 end;		/* no tag or data reaches past this */
	uint32_t	 at;		/* the next tag */
	uint32_t	 previous;	/* what the next tag is XORed with */
	uint32_t	 crc;		/* of the open commit so far */
} littlefs_log_t;

typedef enum littlefs_step {
	LITTLEFS_STEP_TAG,	/* a tag of the open commit */
	LITTLEFS_STEP_COMMIT,	/* a CRC tag that holds: the commit is valid */
	LITTLEFS_STEP_ERASED,	/* no tag: too little room, or bit 31 is set */
	LITTLEFS_STEP_CUT	/* a tag past the end, or a CRC that fails */
} littlefs_step_t;

/* One step's tag and its data's offset in the block. */
typedef struct littlefs_item {
	littlefs_tag_t	 tag;
	uint32_t	 tag_at;
	uint32_t	 data_at;
	const unsigned char *data;	/* in the window, until its next use */
} littlefs_item_t;

/* What the scan of one block found. */
typedef struct littlefs_scan {
	uint32_t	 end;		/* of the last valid commit; 0: none */
	bool		 torn;
	const char	*reason;	/* when torn */
	bool		 forward;	/* the last commit carries a forward
					 * CRC, of forward_crc over
					 * forward_bytes from end */
	uint32_t	 forward_bytes;
	uint32_t	 forward_crc;
} littlefs_scan_t;

static fsimg_status_t	bytes_crc(fsimg_reader_t *, uint64_t, uint32_t,
			    uint32_t *, fsimg_error_t *);
static fsimg_status_t	bytes_uniform(fsimg_reader_t *, uint64_t, uint32_t,
			    bool *, fsimg_error_t *);
static fsimg_status_t	block_qualify(fsimg_reader_t *, uint64_t, uint32_t,
			    uint32_t *, bool *, bool *, fsimg_error_t *);
static const char	*entry_check(const littlefs_slot_t *, unsigned);
static const char	*entry_limits(const littlefs_slot_t *,
			    const littlefs_config_t *);
static fsimg_status_t	entry_reject(fsimg_error_t *, const char *, unsigned,
			    uint32_t);
static fsimg_status_t	entry_insert(fsimg_reader_t *, unsigned, const char **,
			    fsimg_error_t *);
static fsimg_status_t	entry_remove(fsimg_reader_t *, unsigned, const char **,
			    fsimg_error_t *);
static fsimg_status_t	log_next(fsimg_reader_t *, littlefs_log_t *,
			    littlefs_item_t *, littlefs_step_t *,
			    fsimg_error_t *);
static littlefs_log_t	log_start(uint64_t, uint32_t, uint32_t,
			    const unsigned char *);
static fsimg_status_t	log_reject(fsimg_error_t *, fsimg_status_t,
			    const char *, uint32_t, uint32_t);
static fsimg_status_t	name_apply(littlefs_table_t *, const littlefs_item_t *,
			    const char **);
static bool		name_component(const unsigned char *, size_t);
static fsimg_status_t	pair_replay(fsimg_reader_t *, const unsigned char *,
			    uint32_t, fsimg_error_t *);
static fsimg_status_t	block_scan(fsimg_reader_t *, uint32_t,
			    const unsigned char *, littlefs_scan_t *,
			    fsimg_error_t *);
static fsimg_status_t	size_behind_tail(fsimg_reader_t *, uint32_t, bool *,
			    bool *, fsimg_error_t *);
static void		slot_reset(littlefs_slot_t *);
static fsimg_status_t	structure_apply(littlefs_table_t *,
			    const littlefs_item_t *, const char **);
static fsimg_status_t	tag_apply(fsimg_reader_t *, const littlefs_item_t *,
			    const char **, fsimg_error_t *);
static fsimg_status_t	table_check(fsimg_reader_t *, fsimg_error_t *);
static fsimg_status_t	tag_reject(fsimg_error_t *, fsimg_status_t,
			    const char *, uint32_t, const littlefs_item_t *);
static const char	*tag_shape(littlefs_tag_t);
static fsimg_status_t	tail_check(fsimg_reader_t *, uint32_t, bool,
			    littlefs_scan_t *, fsimg_error_t *);
static void		torn_set(littlefs_scan_t *, const char *);

/*
 * length bytes of the volume from offset, at most one window, through the
 * window. *bytes stays valid until the next call. A miss refills the window
 * from offset on, so a forward pass reads each byte once.
 */
fsimg_status_t
littlefs_log_bytes(fsimg_reader_t *reader, uint64_t offset, size_t length,
    const unsigned char **bytes, fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	size_t batch, transferred;
	fsimg_status_t status;

	*bytes = lfs->window;
	if (length == 0)
		return (FSIMG_OK);
	if (offset < lfs->window_at ||
	    !fsimg_range_fits(offset - lfs->window_at, length,
	    lfs->window_length)) {
		batch = sizeof(lfs->window);
		if (offset < reader->slice_bytes &&
		    reader->slice_bytes - offset < batch)
			batch = (size_t)(reader->slice_bytes - offset);
		if (batch < length)
			batch = length;
		lfs->window_length = 0;
		status = fsimg_reader_bytes(reader, offset, lfs->window, batch,
		    &transferred, error);
		if (status != FSIMG_OK)
			return (status);
		lfs->window_at = offset;
		lfs->window_length = transferred;
		if (transferred < length)
			return (littlefs_reject(error, FSIMG_ECORRUPT,
			    "log past the end of the input"));
	}
	*bytes = lfs->window + (offset - lfs->window_at);
	return (FSIMG_OK);
}

/* A rejection that names the block and the offset of the tag it is about. */
static fsimg_status_t
log_reject(fsimg_error_t *error, fsimg_status_t status, const char *what,
    uint32_t block, uint32_t at)
{
	char phrase[128];

	snprintf(phrase, sizeof(phrase), "%s in block %" PRIu32
	    " at offset %" PRIu32, what, block, at);
	return (littlefs_reject(error, status, phrase));
}

/*
 * Report tag_apply()'s refusal of a tag, naming the type of an unsupported
 * one. A NULL what is a failure that already filled error.
 */
static fsimg_status_t
tag_reject(fsimg_error_t *error, fsimg_status_t status, const char *what,
    uint32_t block, const littlefs_item_t *item)
{
	char phrase[64];

	if (what == NULL)
		return (status);
	if (status == FSIMG_EUNSUPPORTED) {
		snprintf(phrase, sizeof(phrase), "%s %03x", what,
		    (unsigned)item->tag.type);
		what = phrase;
	}
	return (log_reject(error, status, what, block, item->tag_at));
}

/* The log of the block at base, whose first bytes are its revision. */
static littlefs_log_t
log_start(uint64_t base, uint32_t block, uint32_t end,
    const unsigned char *revision)
{
	return ((littlefs_log_t){
		.base = base,
		.block = block,
		.end = end,
		.at = LITTLEFS_REVISION_BYTES,
		.previous = UINT32_MAX,
		.crc = littlefs_crc(LITTLEFS_CRC_SEED, revision,
		    LITTLEFS_REVISION_BYTES)
	});
}

/*
 * Take one tag: the scan's rules 1 to 4. The CRC covers a tag as stored,
 * before the XOR is undone. A commit's CRC tag flips bit 31 of what the next
 * tag is XORed with by its type's lowest bit, which lets a writer make
 * whatever bytes follow read as an erased tag.
 */
static fsimg_status_t
log_next(fsimg_reader_t *reader, littlefs_log_t *log, littlefs_item_t *item,
    littlefs_step_t *step, fsimg_error_t *error)
{
	const unsigned char *raw;
	uint32_t room, word;
	size_t length;
	bool seals;
	fsimg_status_t status;

	status = fsimg_session_charge(&reader->session, 0, 0, 1, error);
	if (status != FSIMG_OK)
		return (status);
	*step = LITTLEFS_STEP_ERASED;
	item->tag_at = log->at;
	room = log->end - log->at;
	if (room < LITTLEFS_TAG_BYTES)
		return (FSIMG_OK);
	status = littlefs_log_bytes(reader, log->base + log->at,
	    LITTLEFS_TAG_BYTES, &raw, error);
	if (status != FSIMG_OK)
		return (status);
	word = fsimg_load_be32(raw) ^ log->previous;
	if ((word & UINT32_C(0x80000000)) != 0)
		return (FSIMG_OK);

	*step = LITTLEFS_STEP_CUT;
	item->tag = littlefs_tag_decode(word);
	item->data_at = log->at + LITTLEFS_TAG_BYTES;
	length = littlefs_tag_data(item->tag);
	if (length > room - LITTLEFS_TAG_BYTES)
		return (FSIMG_OK);
	log->crc = littlefs_crc(log->crc, raw, LITTLEFS_TAG_BYTES);
	log->previous = word;

	seals = item->tag.type == LITTLEFS_TYPE_CRC ||
	    item->tag.type == (LITTLEFS_TYPE_CRC | 1);
	if (seals && length < LITTLEFS_CRC_BYTES)
		return (FSIMG_OK);
	status = littlefs_log_bytes(reader, log->base + item->data_at,
	    seals ? LITTLEFS_CRC_BYTES : length, &item->data, error);
	if (status != FSIMG_OK)
		return (status);
	if (!seals) {
		log->crc = littlefs_crc(log->crc, item->data, length);
		*step = LITTLEFS_STEP_TAG;
	} else {
		if (fsimg_load_le32(item->data) != log->crc)
			return (FSIMG_OK);
		log->crc = LITTLEFS_CRC_SEED;
		log->previous ^= (uint32_t)(item->tag.type & 1) << 31;
		*step = LITTLEFS_STEP_COMMIT;
	}
	log->at = item->data_at + (uint32_t)length;
	return (FSIMG_OK);
}

/*
 * Whether the block at base starts with a superblock entry whose first commit
 * holds, reading no further than end, and in *block_bytes the block size that
 * commit records. A block's first commit is always a complete rewrite, so it
 * holds the whole entry, though another entry's tags can lie between the name
 * and the configuration. The name is compared only while no identity is
 * assumed; *named is whether it is the format's.
 */
static fsimg_status_t
block_qualify(fsimg_reader_t *reader, uint64_t base, uint32_t end,
    uint32_t *block_bytes, bool *qualifies, bool *named, fsimg_error_t *error)
{
	const unsigned char *raw;
	littlefs_log_t log;
	littlefs_item_t item;
	littlefs_step_t step;
	bool assumed, sized;
	fsimg_status_t status;

	*qualifies = false;
	if (end < LITTLEFS_REVISION_BYTES + LITTLEFS_TAG_BYTES +
	    LITTLEFS_MAGIC_BYTES)
		return (FSIMG_OK);
	status = littlefs_log_bytes(reader, base, LITTLEFS_REVISION_BYTES +
	    LITTLEFS_TAG_BYTES + LITTLEFS_MAGIC_BYTES, &raw, error);
	if (status != FSIMG_OK)
		return (status);
	assumed = (reader->options.flags & FSIMG_READ_ASSUME_IDENTITY) != 0;
	*named = bcmp(raw + LITTLEFS_REVISION_BYTES + LITTLEFS_TAG_BYTES,
	    LITTLEFS_MAGIC, LITTLEFS_MAGIC_BYTES) == 0;
	if (fsimg_load_be32(raw + LITTLEFS_REVISION_BYTES) !=
	    (LITTLEFS_SUPER_TAG ^ UINT32_MAX) || (!*named && !assumed))
		return (FSIMG_OK);

	log = log_start(base, 0, end, raw);
	sized = false;
	do {
		status = log_next(reader, &log, &item, &step, error);
		if (status != FSIMG_OK)
			return (status);
		if (step == LITTLEFS_STEP_TAG &&
		    item.tag.type == LITTLEFS_TYPE_INLINE && item.tag.id == 0 &&
		    item.tag.length == LITTLEFS_CONFIG_BYTES) {
			*block_bytes = fsimg_load_le32(item.data + 4);
			sized = true;
			/* The commit lies in the block, so the rest of the
			 * scan is bounded by what it claims.
			 */
			if (*block_bytes >= item.data_at +
			    LITTLEFS_CONFIG_BYTES && *block_bytes < log.end)
				log.end = *block_bytes;
		}
	} while (step == LITTLEFS_STEP_TAG);
	*qualifies = step == LITTLEFS_STEP_COMMIT && sized;
	return (FSIMG_OK);
}

/*
 * Whether, with blocks of size bytes, the first pair holds nothing but a hard
 * tail to a pair whose superblock records that size: what releases before
 * 2.11 leave when they move a worn root. The reader's geometry is set to the
 * candidate for the two loads, and open sets it again from the outcome. A
 * pair that does not decode only rules the candidate out.
 */
static fsimg_status_t
size_behind_tail(fsimg_reader_t *reader, uint32_t size, bool *qualifies,
    bool *named, fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	const littlefs_table_t *table = &lfs->table;
	const unsigned char *bytes;
	const littlefs_slot_t *slot;
	fsimg_error_t detail;
	fsimg_status_t status;

	*qualifies = false;
	littlefs_geometry_set(reader, size);
	status = littlefs_pair_load(reader, (littlefs_pair_t){ { 0, 1 } },
	    &detail);
	if (status == FSIMG_OK && (table->count != 0 || !table->hard_tail))
		return (FSIMG_OK);
	if (status == FSIMG_OK)
		status = littlefs_pair_load(reader, table->tail, &detail);
	if (status == FSIMG_ECORRUPT || status == FSIMG_EUNSUPPORTED)
		return (FSIMG_OK);
	if (status != FSIMG_OK) {
		if (error != NULL)
			*error = detail;
		return (status);
	}
	if (table->count == 0)
		return (FSIMG_OK);
	slot = littlefs_table_entry(table, 0);
	if (slot->type != LITTLEFS_TYPE_SUPER)
		return (FSIMG_OK);
	status = littlefs_log_bytes(reader, littlefs_block_offset(lfs,
	    table->block) + slot->content.at, LITTLEFS_CONFIG_BYTES, &bytes,
	    error);
	if (status != FSIMG_OK || fsimg_load_le32(bytes + 4) != size)
		return (status);
	status = littlefs_log_bytes(reader, littlefs_block_offset(lfs,
	    table->block) + slot->name_at, LITTLEFS_MAGIC_BYTES, &bytes,
	    error);
	if (status != FSIMG_OK)
		return (status);
	*named = bcmp(bytes, LITTLEFS_MAGIC, LITTLEFS_MAGIC_BYTES) == 0;
	*qualifies = *named ||
	    (reader->options.flags & FSIMG_READ_ASSUME_IDENTITY) != 0;
	return (FSIMG_OK);
}

/*
 * Discover the block size, which only the superblock's own log records. Block
 * 0 gives it when its first commit holds. Otherwise the size is a power of
 * two that proves itself: block 1 lies at the size it records, when a rewrite
 * of the first pair was cut short, or the first pair at that size leads to a
 * superblock that records it. Each candidate reads blocks of its own size, so
 * all of them together cost less than twice the largest. *named is whether
 * the superblock found carries the format's name.
 */
fsimg_status_t
littlefs_block_size(fsimg_reader_t *reader, uint32_t *block_bytes, bool *named,
    fsimg_error_t *error)
{
	uint32_t end;
	bool qualifies;
	fsimg_status_t status;

	end = reader->slice_bytes > UINT32_MAX ? UINT32_MAX :
	    (uint32_t)reader->slice_bytes;
	status = block_qualify(reader, 0, end, block_bytes, &qualifies, named,
	    error);
	if (status != FSIMG_OK || qualifies)
		return (status);
	for (uint32_t size = LITTLEFS_BLOCK_MIN;
	    size <= LITTLEFS_DISCOVERY_MAX && size < reader->slice_bytes;
	    size <<= 1) {
		end = reader->slice_bytes - size < size ?
		    (uint32_t)(reader->slice_bytes - size) : size;
		status = block_qualify(reader, size, end, block_bytes,
		    &qualifies, named, error);
		if (status != FSIMG_OK)
			return (status);
		if (qualifies && *block_bytes == size)
			return (FSIMG_OK);
		*block_bytes = size;
		status = size_behind_tail(reader, size, &qualifies, named,
		    error);
		if (status != FSIMG_OK || qualifies)
			return (status);
	}
	return (littlefs_reject(error, FSIMG_ECORRUPT,
	    "volume: no valid superblock"));
}

/* Extend *crc over length bytes from offset, a window at a time. */
static fsimg_status_t
bytes_crc(fsimg_reader_t *reader, uint64_t offset, uint32_t length,
    uint32_t *crc, fsimg_error_t *error)
{
	const unsigned char *bytes;
	size_t batch;
	fsimg_status_t status;

	for (; length != 0; offset += batch, length -= (uint32_t)batch) {
		batch = length < LITTLEFS_WINDOW_BYTES ? length :
		    LITTLEFS_WINDOW_BYTES;
		status = fsimg_session_charge(&reader->session, 0, 0, 1,
		    error);
		if (status == FSIMG_OK)
			status = littlefs_log_bytes(reader, offset, batch,
			    &bytes, error);
		if (status != FSIMG_OK)
			return (status);
		*crc = littlefs_crc(*crc, bytes, batch);
	}
	return (FSIMG_OK);
}

static void
torn_set(littlefs_scan_t *scan, const char *reason)
{
	scan->torn = true;
	scan->reason = reason;
}

/* Whether length bytes from offset all hold one value, as erased ones do. */
static fsimg_status_t
bytes_uniform(fsimg_reader_t *reader, uint64_t offset, uint32_t length,
    bool *uniform, fsimg_error_t *error)
{
	const unsigned char *bytes;
	unsigned char fill = 0;
	bool first = true;
	size_t batch;
	fsimg_status_t status;

	*uniform = true;
	for (; length != 0; offset += batch, length -= (uint32_t)batch) {
		batch = length < LITTLEFS_WINDOW_BYTES ? length :
		    LITTLEFS_WINDOW_BYTES;
		status = fsimg_session_charge(&reader->session, 0, 0, 1,
		    error);
		if (status == FSIMG_OK)
			status = littlefs_log_bytes(reader, offset, batch,
			    &bytes, error);
		if (status != FSIMG_OK)
			return (status);
		if (first)
			fill = bytes[0];
		first = false;
		for (size_t i = 0; i < batch; i++) {
			if (bytes[i] != fill) {
				*uniform = false;
				return (FSIMG_OK);
			}
		}
	}
	return (FSIMG_OK);
}

/*
 * Hold the bytes after the last valid commit to what an undisturbed block has
 * there. A forward CRC in that commit covers them. Without one nothing on the
 * volume says that no later commit was damaged, so they are held to one
 * value. That reads the whole block, so an ordinary read does it only when
 * the scan gave a reason to, tags read after the commit: release 2.0.0 can
 * leave a commit after which erased bytes read as one.
 */
static fsimg_status_t
tail_check(fsimg_reader_t *reader, uint32_t block, bool tags,
    littlefs_scan_t *scan, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	uint64_t offset = littlefs_block_offset(lfs, block) + scan->end;
	uint32_t left = lfs->config.block_bytes - scan->end;
	uint32_t crc = LITTLEFS_CRC_SEED;
	bool uniform;
	fsimg_status_t status;

	if (scan->forward) {
		if (tags || scan->forward_bytes > left) {
			torn_set(scan, tags ? "unfinished commit" :
			    "forward CRC past the block's end");
			return (FSIMG_OK);
		}
		status = bytes_crc(reader, offset, scan->forward_bytes, &crc,
		    error);
		if (status == FSIMG_OK && crc != scan->forward_crc)
			torn_set(scan, "bytes after the last commit differ from its forward CRC");
		return (status);
	}
	if (lfs->verifier == NULL && !tags)
		return (FSIMG_OK);
	status = bytes_uniform(reader, offset, left, &uniform, error);
	if (status == FSIMG_OK && !uniform)
		torn_set(scan, tags ? "unfinished commit" :
		    "written bytes after the last commit");
	return (status);
}

/*
 * Pass 1: find the end of the last valid commit of a block and whether the
 * log is torn, a tag having been read after it. A block with no valid commit
 * has end 0. A forward CRC counts only from the commit it is part of.
 */
static fsimg_status_t
block_scan(fsimg_reader_t *reader, uint32_t block,
    const unsigned char *revision, littlefs_scan_t *scan, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	littlefs_log_t log;
	littlefs_item_t item;
	littlefs_step_t step;
	uint32_t forward_bytes = 0, forward_crc = 0;
	bool forward, open;
	fsimg_status_t status;

	bzero(scan, sizeof(*scan));
	log = log_start(littlefs_block_offset(lfs, block), block,
	    lfs->config.block_bytes, revision);
	forward = open = false;
	for (;;) {
		status = log_next(reader, &log, &item, &step, error);
		if (status != FSIMG_OK)
			return (status);
		if (step == LITTLEFS_STEP_ERASED || step == LITTLEFS_STEP_CUT)
			break;
		if (step == LITTLEFS_STEP_COMMIT) {
			scan->end = log.at;
			scan->forward = forward;
			scan->forward_bytes = forward_bytes;
			scan->forward_crc = forward_crc;
			forward = open = false;
			continue;
		}
		open = true;
		if (item.tag.type == LITTLEFS_TYPE_FORWARD_CRC &&
		    item.tag.length == LITTLEFS_FORWARD_BYTES) {
			forward = true;
			forward_bytes = fsimg_load_le32(item.data);
			forward_crc = fsimg_load_le32(item.data + 4);
		}
	}
	if (scan->end == 0)
		return (FSIMG_OK);
	return (tail_check(reader, block, open || step == LITTLEFS_STEP_CUT,
	    scan, error));
}

/*
 * Hold a pair's addresses to a volume of blocks blocks and to the input. A
 * block the input holds is good even past blocks, since open walks the list of
 * a grown volume with the count its first superblock copy records and checks
 * the final one at the end.
 */
fsimg_status_t
littlefs_pair_check(const fsimg_reader_t *reader, littlefs_pair_t pair,
    uint32_t blocks, fsimg_error_t *error)
{
	uint32_t present = littlefs_reader(reader)->blocks_present;
	uint32_t highest = pair.block[0] > pair.block[1] ? pair.block[0] :
	    pair.block[1];

	if (pair.block[0] == pair.block[1])
		return (littlefs_reject(error, FSIMG_ECORRUPT,
		    "metadata pair naming one block twice"));
	if (highest < present)
		return (FSIMG_OK);
	if (highest >= blocks)
		return (littlefs_reject(error, FSIMG_ECORRUPT,
		    "metadata pair outside the volume"));
	return (fsimg_error_set(error, FSIMG_ECORRUPT, 0, FSIMG_OP_READER,
	    "image is truncated"));
}

/*
 * Load the current state of a pair into the reader's table. The block with
 * the newer revision is current when it holds a valid commit, otherwise the
 * other. When neither is newer the first recorded counts as newer, as the
 * reference has it, and the pair is torn. A failure leaves the table empty.
 */
fsimg_status_t
littlefs_pair_load(fsimg_reader_t *reader, littlefs_pair_t pair,
    fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	littlefs_table_t *table = &lfs->table;
	unsigned char revision[2][LITTLEFS_REVISION_BYTES];
	uint32_t count[2];
	littlefs_scan_t scan;
	const char *reason;
	size_t transferred;
	unsigned current;
	fsimg_status_t status;

	table->count = 0;
	status = littlefs_pair_check(reader, pair, lfs->config.blocks, error);
	for (unsigned i = 0; i < 2 && status == FSIMG_OK; i++) {
		status = fsimg_reader_bytes(reader,
		    littlefs_block_offset(lfs, pair.block[i]), revision[i],
		    sizeof(revision[i]), &transferred, error);
		count[i] = fsimg_load_le32(revision[i]);
	}
	if (status != FSIMG_OK)
		return (status);

	reason = NULL;
	current = littlefs_revision_newer(count[1], count[0]) ? 1 : 0;
	if (current == 0 && !littlefs_revision_newer(count[0], count[1]))
		reason = "neither block is newer";
	status = block_scan(reader, pair.block[current], revision[current],
	    &scan, error);
	if (status == FSIMG_OK && scan.end == 0) {
		reason = "the newer block has no valid commit";
		current = 1 - current;
		status = block_scan(reader, pair.block[current],
		    revision[current], &scan, error);
	}
	if (status != FSIMG_OK)
		return (status);
	if (scan.end == 0) {
		char phrase[96];

		snprintf(phrase, sizeof(phrase), "metadata pair %" PRIu32
		    " and %" PRIu32 " without a valid commit", pair.block[0],
		    pair.block[1]);
		return (littlefs_reject(error, FSIMG_ECORRUPT, phrase));
	}

	table->pair = pair;
	table->block = pair.block[current];
	table->torn = reason != NULL || scan.torn;
	table->torn_reason = reason != NULL ? reason : scan.reason;
	status = pair_replay(reader, revision[current], scan.end, error);
	if (status == FSIMG_OK)
		status = table_check(reader, error);
	if (status != FSIMG_OK)
		table->count = 0;
	return (status);
}

/* Pass 2: apply the tags of the commits that end at end to an empty table. */
static fsimg_status_t
pair_replay(fsimg_reader_t *reader, const unsigned char *revision,
    uint32_t end, fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	littlefs_table_t *table = &lfs->table;
	littlefs_log_t log;
	littlefs_item_t item;
	littlefs_step_t step;
	const char *what;
	fsimg_status_t status;

	table->has_tail = table->hard_tail = false;
	table->attribute_longest = 0;
	bzero(table->state, sizeof(table->state));
	for (unsigned i = 0; i < LITTLEFS_IDS_MAX; i++)
		table->order[i] = (uint16_t)i;

	log = log_start(littlefs_block_offset(lfs, table->block), table->block,
	    end, revision);
	while (log.at < end) {
		status = log_next(reader, &log, &item, &step, error);
		if (status != FSIMG_OK)
			return (status);
		if (step == LITTLEFS_STEP_COMMIT)
			continue;
		/* The scan accepted these bytes, so they changed since. */
		if (step != LITTLEFS_STEP_TAG)
			return (log_reject(error, FSIMG_ECORRUPT,
			    "commit that changed while it was read",
			    table->block, item.tag_at));
		what = NULL;
		status = tag_apply(reader, &item, &what, error);
		if (status != FSIMG_OK)
			return (tag_reject(error, status, what, table->block,
			    &item));
	}
	return (FSIMG_OK);
}

/*
 * Judge a tag's length by its type: NULL when it fits. A type this does not
 * know passes, for tag_apply() to refuse by name. Only an attribute's length
 * can mean removal.
 */
static const char *
tag_shape(littlefs_tag_t tag)
{
	size_t wanted;

	switch (tag.type) {
	case LITTLEFS_TYPE_CREATE:
	case LITTLEFS_TYPE_DELETE:
		wanted = 0;
		break;
	case LITTLEFS_TYPE_DIRECTORY_PAIR:
	case LITTLEFS_TYPE_SKIP_LIST:
	case LITTLEFS_TYPE_SOFT_TAIL:
	case LITTLEFS_TYPE_HARD_TAIL:
		wanted = 8;
		break;
	case LITTLEFS_TYPE_FORWARD_CRC:
		wanted = LITTLEFS_FORWARD_BYTES;
		break;
	case LITTLEFS_TYPE_STATE:
		wanted = LITTLEFS_STATE_BYTES;
		break;
	case LITTLEFS_TYPE_FILE:
	case LITTLEFS_TYPE_DIRECTORY:
	case LITTLEFS_TYPE_SUPER:
	case LITTLEFS_TYPE_INLINE:
		return (tag.length == LITTLEFS_LENGTH_NONE ?
		    "tag length" : NULL);
	default:
		return (NULL);
	}
	return (tag.length == wanted ? NULL : "tag length");
}

/*
 * Apply one committed tag to the table. A refusal of the tag sets *what; a
 * failure that is not the image's leaves it NULL and fills error.
 */
static fsimg_status_t
tag_apply(fsimg_reader_t *reader, const littlefs_item_t *item,
    const char **what, fsimg_error_t *error)
{
	littlefs_table_t *table = &littlefs_reader(reader)->table;
	littlefs_slot_t *slot;
	unsigned kind;

	*what = tag_shape(item->tag);
	if (*what != NULL)
		return (FSIMG_ECORRUPT);
	switch (item->tag.type) {
	case LITTLEFS_TYPE_FILE:
	case LITTLEFS_TYPE_DIRECTORY:
	case LITTLEFS_TYPE_SUPER:
		return (name_apply(table, item, what));
	case LITTLEFS_TYPE_DIRECTORY_PAIR:
	case LITTLEFS_TYPE_INLINE:
	case LITTLEFS_TYPE_SKIP_LIST:
		return (structure_apply(table, item, what));
	case LITTLEFS_TYPE_CREATE:
		return (entry_insert(reader, item->tag.id, what, error));
	case LITTLEFS_TYPE_DELETE:
		return (entry_remove(reader, item->tag.id, what, error));
	case LITTLEFS_TYPE_FORWARD_CRC:
		return (FSIMG_OK);
	case LITTLEFS_TYPE_SOFT_TAIL:
	case LITTLEFS_TYPE_HARD_TAIL:
		table->tail = littlefs_pair_decode(item->data);
		table->has_tail = !littlefs_pair_null(table->tail);
		table->hard_tail = table->has_tail &&
		    item->tag.type == LITTLEFS_TYPE_HARD_TAIL;
		return (FSIMG_OK);
	case LITTLEFS_TYPE_STATE:
		bcopy(item->data, table->state, sizeof(table->state));
		return (FSIMG_OK);
	default:
		break;
	}
	if ((item->tag.type & 0x700) != LITTLEFS_TYPE_ATTRIBUTE) {
		*what = item->tag.type < 0x100 ? "entry type" : "tag type";
		return (FSIMG_EUNSUPPORTED);
	}
	if (item->tag.id >= table->count) {
		*what = "attribute of a missing entry";
		return (FSIMG_ECORRUPT);
	}
	slot = &table->slots[table->order[item->tag.id]];
	kind = item->tag.type & 0xff;
	if (item->tag.length == LITTLEFS_LENGTH_NONE) {
		slot->attributes[kind / 8] &= (unsigned char)~(1u << kind % 8);
		return (FSIMG_OK);
	}
	slot->attributes[kind / 8] |= (unsigned char)(1u << kind % 8);
	if (item->tag.length > table->attribute_longest)
		table->attribute_longest = item->tag.length;
	return (FSIMG_OK);
}

static void
slot_reset(littlefs_slot_t *slot)
{
	bzero(slot, sizeof(*slot));
}

/*
 * Insert an empty entry at id. The first free element of order names its
 * slot; the entries behind it move up, which is charged, since a log of
 * 4-byte tags can ask for a move of the whole table with each.
 */
static fsimg_status_t
entry_insert(fsimg_reader_t *reader, unsigned id, const char **what,
    fsimg_error_t *error)
{
	littlefs_table_t *table = &littlefs_reader(reader)->table;
	uint16_t slot;
	size_t moved;

	if (id > table->count || table->count == LITTLEFS_IDS_MAX) {
		*what = id > table->count ? "creation past the last entry" :
		    "entry count";
		return (FSIMG_ECORRUPT);
	}
	moved = table->count - id;
	slot = table->order[table->count];
	bcopy(table->order + id, table->order + id + 1,
	    moved * sizeof(table->order[0]));
	table->order[id] = slot;
	table->count++;
	slot_reset(&table->slots[slot]);
	return (fsimg_session_charge(&reader->session, 0, 0, moved, error));
}

/* Remove the entry at id; its slot becomes the first free one. */
static fsimg_status_t
entry_remove(fsimg_reader_t *reader, unsigned id, const char **what,
    fsimg_error_t *error)
{
	littlefs_table_t *table = &littlefs_reader(reader)->table;
	uint16_t slot;
	size_t moved;

	if (id >= table->count) {
		*what = "deletion of a missing entry";
		return (FSIMG_ECORRUPT);
	}
	moved = table->count - id - 1u;
	slot = table->order[id];
	bcopy(table->order + id + 1, table->order + id,
	    moved * sizeof(table->order[0]));
	table->count--;
	table->order[table->count] = slot;
	return (fsimg_session_charge(&reader->session, 0, 0, moved, error));
}

/*
 * Whether a name is one path component: "." and ".." would name something
 * else than their entry, and the reference resolves rather than stores them.
 */
static bool
name_component(const unsigned char *name, size_t length)
{
	return (length != 0 && memchr(name, '\0', length) == NULL &&
	    memchr(name, '/', length) == NULL &&
	    !(name[0] == '.' && (length == 1 ||
	    (length == 2 && name[1] == '.'))));
}

/*
 * Name the entry at the tag's id. A rewritten log has no creation tags and
 * can name a higher id before a lower one, so an id at or past the count
 * first extends the sequence with empty entries. The name's bytes are judged
 * here, while they are in the window, but the verdict counts only for an
 * entry that is still there when the replay ends.
 */
static fsimg_status_t
name_apply(littlefs_table_t *table, const littlefs_item_t *item,
    const char **what)
{
	littlefs_slot_t *slot;

	if (item->tag.id >= LITTLEFS_IDS_MAX) {
		*what = "entry count";
		return (FSIMG_ECORRUPT);
	}
	while (table->count <= item->tag.id)
		slot_reset(&table->slots[table->order[table->count++]]);
	slot = &table->slots[table->order[item->tag.id]];
	slot->type = item->tag.type;
	slot->name_at = item->data_at;
	slot->name_length = item->tag.length;
	slot->name_bad = !name_component(item->data, item->tag.length);
	return (FSIMG_OK);
}

/* Give the entry at the tag's id its structure, replacing any earlier one. */
static fsimg_status_t
structure_apply(littlefs_table_t *table, const littlefs_item_t *item,
    const char **what)
{
	littlefs_slot_t *slot;

	if (item->tag.id >= table->count) {
		*what = "structure of a missing entry";
		return (FSIMG_ECORRUPT);
	}
	slot = &table->slots[table->order[item->tag.id]];
	slot->struct_type = item->tag.type;
	if (item->tag.type == LITTLEFS_TYPE_INLINE)
		slot->content = (littlefs_inline_t){
			.at = item->data_at,
			.size = item->tag.length
		};
	else if (item->tag.type == LITTLEFS_TYPE_SKIP_LIST)
		slot->skip = (littlefs_skip_t){
			.head = fsimg_load_le32(item->data),
			.size = fsimg_load_le32(item->data + 4)
		};
	else
		slot->pair = littlefs_pair_decode(item->data);
	return (FSIMG_OK);
}

const littlefs_slot_t *
littlefs_table_entry(const littlefs_table_t *table, unsigned id)
{
	return (&table->slots[table->order[id]]);
}

/* A rejection that names the entry it is about by id and block. */
static fsimg_status_t
entry_reject(fsimg_error_t *error, const char *what, unsigned id,
    uint32_t block)
{
	char phrase[128];

	snprintf(phrase, sizeof(phrase), "%s, id %u in block %" PRIu32, what,
	    id, block);
	return (littlefs_reject(error, FSIMG_ECORRUPT, phrase));
}

/*
 * The rules a finished entry obeys whatever the volume's limits: NULL, or the
 * phrase naming the broken one.
 */
static const char *
entry_check(const littlefs_slot_t *slot, unsigned id)
{
	bool directory = slot->struct_type == LITTLEFS_TYPE_DIRECTORY_PAIR;

	if (slot->type == 0)
		return ("entry without a name");
	if (slot->struct_type == 0)
		return ("entry without a structure");
	if (slot->type == LITTLEFS_TYPE_SUPER) {
		if (id != 0)
			return ("superblock entry past the first");
		if (slot->name_length != LITTLEFS_MAGIC_BYTES)
			return ("superblock name");
		if (slot->struct_type != LITTLEFS_TYPE_INLINE ||
		    slot->content.size != LITTLEFS_CONFIG_BYTES)
			return ("superblock configuration");
		return (NULL);
	}
	if (directory != (slot->type == LITTLEFS_TYPE_DIRECTORY))
		return ("entry whose structure is another type's");
	return (slot->name_bad ? "entry name" : NULL);
}

static fsimg_status_t
table_check(fsimg_reader_t *reader, fsimg_error_t *error)
{
	const littlefs_table_t *table = &littlefs_reader(reader)->table;
	const char *what;

	for (unsigned id = 0; id < table->count; id++) {
		what = entry_check(littlefs_table_entry(table, id), id);
		if (what != NULL)
			return (entry_reject(error, what, id, table->block));
	}
	return (FSIMG_OK);
}

/* The volume's limits on one entry; the superblock's own name has none. */
static const char *
entry_limits(const littlefs_slot_t *slot, const littlefs_config_t *config)
{
	if (slot->type == LITTLEFS_TYPE_SUPER)
		return (NULL);
	if (slot->name_length > config->name_max)
		return ("entry name longer than the volume's maximum");
	if (slot->struct_type == LITTLEFS_TYPE_INLINE)
		return (slot->content.size > config->file_max ? "file size" :
		    NULL);
	if (slot->struct_type != LITTLEFS_TYPE_SKIP_LIST)
		return (NULL);
	if (slot->skip.size > config->file_max)
		return ("file size");
	return (littlefs_skip_blocks(config->block_bytes, slot->skip.size) >
	    config->blocks ? "file longer than the volume" : NULL);
}

/*
 * Hold the loaded table to a volume's limits. This is apart from the load
 * because the root's first pair is loaded to learn them.
 */
fsimg_status_t
littlefs_table_limits(const fsimg_reader_t *reader,
    const littlefs_config_t *config, fsimg_error_t *error)
{
	const littlefs_table_t *table = &littlefs_reader(reader)->table;
	const char *what;

	for (unsigned id = 0; id < table->count; id++) {
		what = entry_limits(littlefs_table_entry(table, id), config);
		if (what != NULL)
			return (entry_reject(error, what, id, table->block));
	}
	return (FSIMG_OK);
}
