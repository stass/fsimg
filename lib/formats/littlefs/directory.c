/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * littlefs's part of directory preparation (specs/design-directories.md). A
 * directory is the entries of its first pair and of every pair its hard tails
 * reach. A prepared record holds everything a later step needs, so replaying
 * a child loads no pair.
 */

#include "config.h"

#include <string.h>
#include <strings.h>

#include "fsimg-endian.h"
#include "internal.h"
#include "littlefs.h"
#include "unicode.h"

/*
 * A prepared record: the structure's type (u16), whether a user attribute is
 * set (u16), and two values: a directory's two block addresses (u32 each), a
 * skip list's last block and size (u32 each), or inline content's volume
 * offset (u64) and length (u32).
 */
#define PAYLOAD_BYTES		16u
#define PAYLOAD_STRUCT		0u
#define PAYLOAD_ATTRIBUTED	2u
#define PAYLOAD_VALUE		4u

_Static_assert(LITTLEFS_NAME_MAX < FSIMG_DIRECTORY_NAME_BYTES &&
    LITTLEFS_NAME_MAX <= FSIMG_DIRECTORY_KEY_BYTES,
    "a littlefs name fits a directory record and a key buffer");

static fsimg_status_t	entry_admit(fsimg_reader_t *, fsimg_directory_build_t *,
			    const littlefs_slot_t *, fsimg_error_t *);
static bool		move_source(const fsimg_littlefs_reader_t *, unsigned);
static fsimg_status_t	pair_admit(fsimg_reader_t *, fsimg_directory_build_t *,
			    bool, bool, fsimg_error_t *);
static fsimg_status_t	pair_enter(fsimg_reader_t *, littlefs_pair_t,
			    fsimg_error_t *);

/* Mark both blocks of a pair as entered by the walk. */
static fsimg_status_t
pair_enter(fsimg_reader_t *reader, littlefs_pair_t pair, fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	bool claimed;
	fsimg_status_t status = FSIMG_OK;

	if (lfs->claimed == NULL)
		status = fsimg_bitset_new(&reader->session,
		    lfs->blocks_present, &lfs->claimed, error);
	for (unsigned i = 0; i < 2 && status == FSIMG_OK; i++) {
		status = fsimg_bitset_test_and_set(lfs->claimed,
		    pair.block[i], &claimed, error);
		if (status == FSIMG_OK && claimed)
			status = littlefs_reject(error, FSIMG_ECORRUPT,
			    "metadata pair used by two directories");
	}
	return (status);
}

/*
 * Whether id of the loaded pair is the source an unfinished move left behind.
 * The recorded pair can hold an address the pair has since been moved from.
 */
static bool
move_source(const fsimg_littlefs_reader_t *lfs, unsigned id)
{
	return (lfs->state.move && lfs->state.move_id == id &&
	    littlefs_pair_overlaps(lfs->state.move_pair, lfs->table.pair));
}

/* Admit one entry of the loaded pair under its stored name. */
static fsimg_status_t
entry_admit(fsimg_reader_t *reader, fsimg_directory_build_t *build,
    const littlefs_slot_t *slot, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	uint64_t base = littlefs_block_offset(lfs, lfs->table.block);
	unsigned char payload[PAYLOAD_BYTES] = { 0 };
	char name[LITTLEFS_NAME_MAX + 1];
	const unsigned char *bytes;
	bool attributed;
	fsimg_status_t status;

	status = littlefs_log_bytes(reader, base + slot->name_at,
	    slot->name_length, &bytes, error);
	if (status != FSIMG_OK)
		return (status);
	bcopy(bytes, name, slot->name_length);
	name[slot->name_length] = '\0';
	/* The table's verdict was on the same bytes; the input may change. */
	if (strlen(name) != slot->name_length)
		return (littlefs_reject(error, FSIMG_ECORRUPT, "entry name"));

	attributed = false;
	for (size_t i = 0; i < sizeof(slot->attributes); i++)
		attributed = attributed || slot->attributes[i] != 0;
	fsimg_store_le16(payload + PAYLOAD_STRUCT, slot->struct_type);
	fsimg_store_le16(payload + PAYLOAD_ATTRIBUTED, attributed);
	if (slot->struct_type == LITTLEFS_TYPE_INLINE) {
		fsimg_store_le64(payload + PAYLOAD_VALUE,
		    base + slot->content.at);
		fsimg_store_le32(payload + PAYLOAD_VALUE + 8,
		    slot->content.size);
	} else if (slot->struct_type == LITTLEFS_TYPE_SKIP_LIST) {
		fsimg_store_le32(payload + PAYLOAD_VALUE, slot->skip.head);
		fsimg_store_le32(payload + PAYLOAD_VALUE + 4,
		    slot->skip.size);
	} else {
		fsimg_store_le32(payload + PAYLOAD_VALUE,
		    slot->pair.block[0]);
		fsimg_store_le32(payload + PAYLOAD_VALUE + 4,
		    slot->pair.block[1]);
	}
	return (fsimg_directory_admit(build, name, payload, sizeof(payload),
	    error));
}

/*
 * Admit the loaded pair's entries. The superblock entry is the root's first
 * pair's alone and names nothing. A move's source is left out, since the
 * destination shows the file.
 */
static fsimg_status_t
pair_admit(fsimg_reader_t *reader, fsimg_directory_build_t *build, bool root,
    bool first, fsimg_error_t *error)
{
	const fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	const littlefs_slot_t *slot;
	fsimg_status_t status;

	for (unsigned id = 0; id < lfs->table.count; id++) {
		status = fsimg_session_charge(&reader->session, 0, 0, 1,
		    error);
		if (status != FSIMG_OK)
			return (status);
		slot = littlefs_table_entry(&lfs->table, id);
		if (slot->type == LITTLEFS_TYPE_SUPER) {
			if (!root || !first)
				return (littlefs_reject(error, FSIMG_ECORRUPT,
				    "superblock entry in a directory"));
			continue;
		}
		if (move_source(lfs, id))
			continue;
		status = entry_admit(reader, build, slot, error);
		if (status != FSIMG_OK)
			return (status);
	}
	return (FSIMG_OK);
}

/*
 * Prepare the root at level 0, otherwise the directory replay made current.
 * Every pair is claimed before it is loaded, which refuses a directory
 * reached twice and every cycle before its entries are read.
 */
fsimg_status_t
littlefs_prepare(fsimg_reader_t *reader, fsimg_directory_build_t *build,
    fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	bool root = fsimg_directory_level(build) == 0;
	littlefs_pair_t pair = root ? lfs->root : lfs->current.pair;
	fsimg_status_t status;

	for (bool first = true;; first = false) {
		status = littlefs_pair_check(reader, pair,
		    lfs->config.blocks, error);
		if (status == FSIMG_OK)
			status = pair_enter(reader, pair, error);
		if (status == FSIMG_OK)
			status = littlefs_pair_load(reader, pair, error);
		if (status == FSIMG_OK)
			status = littlefs_table_limits(reader, &lfs->config,
			    error);
		if (status == FSIMG_OK && lfs->verifier != NULL)
			status = littlefs_verify_pair(reader, first, error);
		if (status == FSIMG_OK)
			status = pair_admit(reader, build, root, first, error);
		if (status != FSIMG_OK || !lfs->table.hard_tail)
			return (status);
		pair = lfs->table.tail;
	}
}

/*
 * Make a replayed child current. Its record came from scratch storage, so
 * the sizes are held to their limits again; an address is held to the volume
 * where it is followed. The format stores no time, owner or mode.
 */
fsimg_status_t
littlefs_replay(fsimg_reader_t *reader, const char *name FSIMG_UNUSED,
    const unsigned char *payload, size_t length, fsimg_error_t *error)
{
	fsimg_littlefs_reader_t *lfs = littlefs_reader(reader);
	littlefs_entry_t *entry = &lfs->current;
	bool valid;

	lfs->path_length = 0;
	bzero(entry, sizeof(*entry));
	if (length != PAYLOAD_BYTES)
		return (littlefs_reject(error, FSIMG_ECORRUPT,
		    "prepared entry"));
	entry->struct_type = fsimg_load_le16(payload + PAYLOAD_STRUCT);
	switch (entry->struct_type) {
	case LITTLEFS_TYPE_DIRECTORY_PAIR:
		entry->pair = littlefs_pair_decode(payload + PAYLOAD_VALUE);
		valid = true;
		break;
	case LITTLEFS_TYPE_INLINE:
		entry->inline_at = fsimg_load_le64(payload + PAYLOAD_VALUE);
		entry->size = fsimg_load_le32(payload + PAYLOAD_VALUE + 8);
		valid = entry->size <= LITTLEFS_INLINE_MAX;
		break;
	case LITTLEFS_TYPE_SKIP_LIST:
		entry->head = fsimg_load_le32(payload + PAYLOAD_VALUE);
		entry->size = fsimg_load_le32(payload + PAYLOAD_VALUE + 4);
		valid = entry->size <= lfs->config.file_max;
		break;
	default:
		valid = false;
		break;
	}
	if (!valid)
		return (littlefs_reject(error, FSIMG_ECORRUPT,
		    "prepared entry"));

	if (fsimg_load_le16(payload + PAYLOAD_ATTRIBUTED) != 0)
		reader->entry.metadata.valid |= FSIMG_META_EXTRA_DATA;
	if (entry->struct_type == LITTLEFS_TYPE_DIRECTORY_PAIR) {
		reader->entry.kind = FSIMG_ENTRY_DIRECTORY;
		return (FSIMG_OK);
	}
	reader->entry.kind = FSIMG_ENTRY_FILE;
	reader->entry.size = entry->size;
	reader->initialized = entry->size;
	return (FSIMG_OK);
}

/* The key is the name's exact bytes: comparison is byte for byte. */
fsimg_status_t
littlefs_keys(fsimg_reader_t *reader FSIMG_UNUSED, const char *name,
    const unsigned char *payload FSIMG_UNUSED, size_t length FSIMG_UNUSED,
    fsimg_directory_keys_t *keys, fsimg_error_t *error)
{
	size_t bytes = strlen(name);

	keys->count = 0;
	if (bytes == 0 || bytes > LITTLEFS_NAME_MAX)
		return (littlefs_reject(error, FSIMG_ECORRUPT, "entry name"));
	bcopy(name, keys->key[0], bytes);
	keys->length[0] = bytes;
	keys->count = 1;
	return (FSIMG_OK);
}

/* A query spells a delivered name, so one outside the profile is refused. */
fsimg_status_t
littlefs_key(fsimg_reader_t *reader FSIMG_UNUSED, const char *component,
    unsigned char *key, size_t *length, fsimg_error_t *error)
{
	size_t bytes = strlen(component);

	*length = 0;
	if (bytes > LITTLEFS_NAME_MAX ||
	    !fsimg_name_in_portable_profile(component, bytes))
		return (fsimg_error_set(error, FSIMG_EINVAL, 0,
		    FSIMG_OP_READER,
		    "selection component is not representable in littlefs"));
	bcopy(component, key, bytes);
	*length = bytes;
	return (FSIMG_OK);
}
