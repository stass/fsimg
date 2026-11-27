/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "exfat.h"
#include "fsimg-endian.h"
#include "unicode.h"

/* exFAT's part of directory preparation (specs/design-directories.md):
 * frame one directory's entry sets, validate each file set and admit it.
 * The private payload is the file's primary entry and stream extension.
 */
#define EXFAT_PAYLOAD_BYTES 64u

typedef struct exfat_pass {
	exfat_directory_cursor_t input;
	fsimg_directory_build_t *build;
} exfat_pass_t;

static fsimg_status_t next_slot(exfat_directory_cursor_t *, unsigned char *, fsimg_error_t *);
static fsimg_status_t benign_allocation(fsimg_reader_t *, const unsigned char *,
    bool, fsimg_error_t *);
static fsimg_status_t decode_set(exfat_pass_t *, size_t, fsimg_error_t *);
static fsimg_status_t decode_directory(exfat_pass_t *, fsimg_error_t *);
static fsimg_status_t find_claim(fsimg_reader_t *, uint64_t, uint64_t, bool,
    uint64_t *, fsimg_error_t *);
static fsimg_status_t claim_run(fsimg_reader_t *, uint32_t, uint32_t,
    fsimg_error_t *);
static fsimg_status_t claim_index(fsimg_reader_t *, fsimg_extent_index_t *,
    fsimg_error_t *);
static fsimg_status_t index_and_claim(fsimg_reader_t *,
    const exfat_stream_t *, fsimg_extent_index_t **, fsimg_error_t *);
static fsimg_status_t name_key(const fsimg_reader_t *, const char *,
    unsigned char *, size_t *, fsimg_error_t *);

static fsimg_status_t
next_slot(exfat_directory_cursor_t *pass, unsigned char *out, fsimg_error_t *error)
{
	uint64_t remaining;
	fsimg_status_t status;

	if (pass->window_position == pass->window_length) {
		remaining = fsimg_extent_index_length(pass->index) - pass->offset;
		if (remaining == 0) {
			/* Only a directory that reached its terminator can end
			 * where its index stopped.
			 */
			if (!pass->ended &&
			    fsimg_extent_index_stopped(pass->index))
				return (exfat_corrupt(error, "image is truncated"));
			return (FSIMG_DONE);
		}
		pass->window_length = remaining > sizeof(pass->window) ?
		    sizeof(pass->window) : (size_t)remaining;
		status = exfat_index_read(pass->reader, pass->index, pass->offset,
		    pass->window, pass->window_length, error);
		if (status != FSIMG_OK)
			return (status);
		pass->offset += pass->window_length;
		pass->window_position = 0;
	}
	bcopy(pass->window + pass->window_position, out, 32);
	pass->window_position += 32;
	return (fsimg_session_charge(&pass->reader->session, 0, 0, 1, error));
}

fsimg_status_t
exfat_directory_set_next(exfat_directory_cursor_t *cursor, fsimg_error_t *error)
{
	size_t set_length;
	fsimg_status_t status;

	for (;;) {
		status = next_slot(cursor, cursor->set, error);
		if (status == FSIMG_DONE)
			return (FSIMG_DONE);
		if (status != FSIMG_OK)
			return (status);
		if (cursor->set[0] == 0) {
			cursor->ended = true;
			continue;
		}
		if (cursor->set[0] == 0x80)
			return (exfat_corrupt(error, "invalid exFAT directory entry type 0x80"));
		if (cursor->ended) {
			status = exfat_corrupt(error, "invalid entry after exFAT directory terminator");
			return (status);
		}
		if (cursor->set[0] < 0x80)
			continue;
		if ((cursor->set[0] & 0x40) != 0) {
			status = exfat_corrupt(error, "orphaned exFAT secondary directory entry");
			return (status);
		}
		if (cursor->set[0] >= 0x81 && cursor->set[0] <= 0x83) {
			if (!cursor->root) {
				status = exfat_corrupt(error, "exFAT volume metadata outside root");
				return (status);
			}
			cursor->set_length = 32;
			return (FSIMG_OK);
		}
		if (cursor->set[0] != 0x85 && (cursor->set[0] & 0x20) == 0) {
			status = fsimg_error_set(error, FSIMG_EUNSUPPORTED, 0,
			    FSIMG_OP_READER, "unknown critical exFAT primary entry");
			return (status);
		}
		set_length = ((size_t)cursor->set[1] + 1) * 32;
		for (size_t i = 32; i < set_length; i += 32) {
			status = next_slot(cursor, cursor->set + i, error);
			if (status == FSIMG_DONE)
				status = exfat_corrupt(error, "truncated exFAT directory entry set");
			if (status != FSIMG_OK)
				return (status);
			if ((cursor->set[i] & 0xc0) != 0xc0) {
				status = exfat_corrupt(error, "invalid exFAT secondary entry type");
				return (status);
			}
		}
		if (exfat_set_checksum(cursor->set, set_length) != fsimg_load_le16(cursor->set + 2)) {
			status = exfat_corrupt(error, "invalid exFAT directory entry-set checksum");
			return (status);
		}
		cursor->set_length = set_length;
		return (FSIMG_OK);
	}
}

static fsimg_status_t
benign_allocation(fsimg_reader_t *reader, const unsigned char *raw,
    bool primary, fsimg_error_t *error)
{
	exfat_stream_t stream;
	fsimg_extent_index_t *index;
	unsigned flags;
	fsimg_status_t status;

	/* Generic primary flags follow SecondaryCount and SetChecksum; generic
	 * secondary flags occupy byte 1, including Vendor Allocation entries.
	 */
	flags = primary ? fsimg_load_le16(raw + 4) : raw[1];
	if ((flags & 1) == 0) {
		if ((flags & 2) != 0)
			return (exfat_corrupt(error, "exFAT NoFatChain without allocation authority"));
		return (FSIMG_OK);
	}
	stream = (exfat_stream_t){ .first = fsimg_load_le32(raw + 20),
	    .length = fsimg_load_le64(raw + 24), .contiguous = (flags & 2) != 0 };
	stream.valid_length = stream.length;
	/* Indexing validates the allocation up to the end of the slice and,
	 * during full verification, records its owner runs. Under salvage it is
	 * not claimed, as files are not, so a damaged neighbour cannot cost the
	 * whole listing.
	 */
	status = reader->salvage.enabled ? exfat_index_build(reader, &stream,
	    EXFAT_LENGTH_COVER_DATA, &index, error) :
	    index_and_claim(reader, &stream, &index, error);
	fsimg_extent_index_free(index);
	return (status);
}

static fsimg_status_t
decode_set(exfat_pass_t *pass, size_t set_length, fsimg_error_t *error)
{
	fsimg_reader_t *reader = pass->input.reader;
	unsigned char *raw = pass->input.set;
	char name[EXFAT_NAME_BYTES];
	uint16_t units[255], validated[255];
	fsimg_entry_t entry;
	exfat_stream_t stream;
	size_t count, names, written, validated_count;
	fsimg_status_t status;

	if (raw[0] != 0x85) {
		status = benign_allocation(reader, raw, true, error);
		if (status != FSIMG_OK)
			return (status);
		for (size_t i = 32; i < set_length; i += 32) {
			if ((raw[i] & 0x20) == 0)
				return (fsimg_error_set(error, FSIMG_EUNSUPPORTED, 0,
				    FSIMG_OP_READER, "critical secondary in unrecognized exFAT set"));
			status = benign_allocation(reader, raw + i, false, error);
			if (status != FSIMG_OK)
				return (status);
		}
		return (FSIMG_OK);
	}
	if (set_length < 96 || raw[32] != 0xc0)
		return (exfat_corrupt(error, "missing exFAT stream extension"));
	count = raw[35];
	names = (count + 14) / 15;
	if (count == 0 || 64 + names * 32 > set_length)
		return (exfat_corrupt(error, "invalid exFAT name entry count"));
	for (size_t i = 0; i < names; i++) {
		if (raw[64 + i * 32] != 0xc1 || (raw[65 + i * 32] & 3) != 0)
			return (exfat_corrupt(error, "invalid exFAT filename entry order or flags"));
		for (size_t j = 0; j < 15 && i * 15 + j < count; j++)
			units[i * 15 + j] = fsimg_load_le16(raw + 66 + i * 32 + j * 2);
	}
	for (size_t i = 64 + names * 32; i < set_length; i += 32) {
		if ((raw[i] & 0x20) == 0)
			return (fsimg_error_set(error, FSIMG_EUNSUPPORTED, 0,
			    FSIMG_OP_READER, "unknown critical exFAT secondary entry"));
		status = benign_allocation(reader, raw + i, false, error);
		if (status != FSIMG_OK)
			return (status);
	}
	if (exfat_name_hash(units, count, exfat_state(reader)->upcase) !=
	    fsimg_load_le16(raw + 36))
		return (exfat_corrupt(error, "invalid exFAT filename hash"));
	status = fsimg_utf16_to_utf8(units, count, name, EXFAT_NAME_BYTES - 1,
	    &written, error);
	if (status != FSIMG_OK)
		return (exfat_corrupt(error, "invalid exFAT filename UTF-16"));
	name[written] = '\0';
	if (memchr(name, 0, written) != NULL)
		return (exfat_corrupt(error, "embedded zero in exFAT filename"));
	status = exfat_name_units(name, validated, &validated_count, error);
	if (status != FSIMG_OK)
		return (exfat_corrupt(error, "invalid exFAT filename component"));
	status = exfat_entry_decode(raw, &entry, &stream, error);
	if (status != FSIMG_OK)
		return (status);
	status = exfat_stream_validate(&exfat_state(reader)->geometry, &stream,
	    entry.kind == FSIMG_ENTRY_DIRECTORY, error);
	if (status != FSIMG_OK)
		return (status);
	return (fsimg_directory_admit(pass->build, name, raw, EXFAT_PAYLOAD_BYTES,
	    error));
}

/* Find the first cluster of [from, end) whose claim bit equals set, or end
 * when there is none. The bits are read in batches and charged as the
 * bitmap check charges them, so a scan costs a run's bitset bytes rather
 * than a store access per cluster.
 */
static fsimg_status_t
find_claim(fsimg_reader_t *reader, uint64_t from, uint64_t end, bool set,
    uint64_t *found, fsimg_error_t *error)
{
	fsimg_bitset_t *claimed = exfat_state(reader)->claimed;
	unsigned char bytes[512];
	uint64_t bit, byte_offset;
	size_t batch;
	unsigned begin_bit, end_bit, hit, low;
	fsimg_status_t status;

	for (bit = from; bit < end; bit = (byte_offset + batch) * 8) {
		byte_offset = bit / 8;
		batch = (size_t)((end + 7) / 8 - byte_offset);
		if (batch > sizeof(bytes))
			batch = sizeof(bytes);
		status = fsimg_bitset_read(claimed, byte_offset, bytes, batch,
		    error);
		if (status == FSIMG_OK)
			status = fsimg_session_charge(&reader->session, 0, 0,
			    batch, error);
		if (status != FSIMG_OK)
			return (status);
		for (size_t i = 0; i < batch; i++) {
			begin_bit = i == 0 ? (unsigned)(bit % 8) : 0;
			end_bit = (byte_offset + i + 1) * 8 > end ?
			    (unsigned)(end % 8) : 8;
			hit = (set ? bytes[i] : ~(unsigned)bytes[i]) &
			    ((1u << end_bit) - 1) & ~((1u << begin_bit) - 1);
			if (hit == 0)
				continue;
			for (low = 0; (hit & (1u << low)) == 0; low++)
				continue;
			*found = (byte_offset + i) * 8 + low;
			return (FSIMG_OK);
		}
	}
	*found = end;
	return (FSIMG_OK);
}

/* Claim one run of a heap allocation exposed during the walk. exFAT has no
 * hard links, so a cluster claimed before is storage two owners share, or a
 * directory re-entered through a cycle. A run is set only once it scans
 * clear; otherwise the error names its first claimed cluster through the
 * claimed clusters after it, in the wording of ownership verification.
 */
static fsimg_status_t
claim_run(fsimg_reader_t *reader, uint32_t first, uint32_t count,
    fsimg_error_t *error)
{
	char message[96];
	uint64_t end, shared, shared_end;
	bool was_set;
	fsimg_status_t status;

	end = (uint64_t)first + count;
	status = find_claim(reader, first, end, true, &shared, error);
	if (status != FSIMG_OK)
		return (status);
	if (shared == end)
		return (fsimg_bitset_test_and_set_range(
		    exfat_state(reader)->claimed, first, count, &was_set, error));
	status = find_claim(reader, shared + 1, end, false, &shared_end, error);
	if (status != FSIMG_OK)
		return (status);
	if (shared_end - shared == 1)
		snprintf(message, sizeof(message),
		    "exFAT cluster %" PRIu64 " is claimed by more than one owner",
		    shared);
	else
		snprintf(message, sizeof(message), "exFAT clusters %" PRIu64
		    "-%" PRIu64 " are claimed by more than one owner", shared,
		    shared_end - 1);
	return (exfat_corrupt(error, message));
}

/* Claim every cluster an index covers. */
static fsimg_status_t
claim_index(fsimg_reader_t *reader, fsimg_extent_index_t *index,
    fsimg_error_t *error)
{
	return (exfat_index_runs(reader, index, claim_run, error));
}

/* Index a file's or benign entry's allocation, which must cover its data,
 * and claim its clusters, so the second owner of any cluster fails here.
 * The chains a listing walks then add up to the heap plus the one that
 * fails rather than to entries times clusters. On failure no index is
 * returned.
 */
static fsimg_status_t
index_and_claim(fsimg_reader_t *reader, const exfat_stream_t *stream,
    fsimg_extent_index_t **out, fsimg_error_t *error)
{
	fsimg_status_t status;

	status = exfat_index_build(reader, stream, EXFAT_LENGTH_COVER_DATA, out,
	    error);
	if (status == FSIMG_OK)
		status = claim_index(reader, *out, error);
	if (status != FSIMG_OK) {
		fsimg_extent_index_free(*out);
		*out = NULL;
	}
	return (status);
}

/* Decode every entry set of the directory pass->input reads. Volume
 * metadata sets in the root are not children.
 */
static fsimg_status_t
decode_directory(exfat_pass_t *pass, fsimg_error_t *error)
{
	fsimg_status_t status;

	for (;;) {
		status = exfat_directory_set_next(&pass->input, error);
		if (status == FSIMG_DONE)
			return (FSIMG_OK);
		if (status != FSIMG_OK)
			return (status);
		if (pass->input.set[0] >= 0x81 && pass->input.set[0] <= 0x83)
			continue;
		status = decode_set(pass, pass->input.set_length, error);
		if (status != FSIMG_OK)
			return (status);
	}
}

/* Prepare the root at level 0, using the index opened with the volume;
 * otherwise the directory of the current entry, whose allocation is indexed
 * here and released afterwards. A directory without allocation has the
 * empty (NULL) index and no entries. The pass is heap-allocated for its
 * window and entry-set buffers.
 */
fsimg_status_t
exfat_prepare(fsimg_reader_t *reader, fsimg_directory_build_t *build,
    fsimg_error_t *error)
{
	fsimg_exfat_reader_t *exfat = exfat_state(reader);
	exfat_pass_t *pass;
	fsimg_extent_index_t *index;
	fsimg_error_t detail;
	bool root;
	fsimg_status_t status;

	root = fsimg_directory_level(build) == 0;
	index = NULL;
	if (root) {
		status = fsimg_bitset_new(&reader->session,
		    (uint64_t)exfat->geometry.clusters + 2, &exfat->claimed,
		    error);
		if (status != FSIMG_OK)
			return (status);
	} else {
		status = exfat_index_build(reader, &exfat->current,
		    EXFAT_LENGTH_EXACT_ALLOCATION, &index, error);
		if (status != FSIMG_OK)
			return (status);
	}
	pass = fsimg_alloc(reader->ctx, sizeof(*pass), &detail);
	if (pass == NULL) {
		fsimg_extent_index_free(index);
		if (error != NULL)
			*error = detail;
		return (detail.status);
	}
	pass->build = build;
	pass->input.reader = reader;
	pass->input.index = root ? exfat->root : index;
	pass->input.root = root;
	/* Claim the directory before decoding it, so re-entering claimed
	 * storage through a cycle or a shared chain is corruption. The claim is
	 * as good as the chain the index was built from; a damaged scratch
	 * record that names other heap clusters is caught only by ownership
	 * verification.
	 */
	status = claim_index(reader, pass->input.index, error);
	if (status == FSIMG_OK)
		status = decode_directory(pass, error);
	fsimg_dealloc(pass);
	fsimg_extent_index_free(index);
	return (status);
}

/* Make a replayed file set current. Its payload came from scratch storage,
 * so the entry and its stream are decoded and validated again; a file's
 * allocation is indexed for content now, a directory's on descent.
 */
fsimg_status_t
exfat_replay(fsimg_reader_t *reader, const char *name,
    const unsigned char *payload, size_t length, fsimg_error_t *error)
{
	fsimg_exfat_reader_t *exfat = exfat_state(reader);
	uint16_t units[255];
	size_t count;
	bool directory;
	fsimg_status_t status;

	fsimg_extent_index_free(exfat->file);
	exfat->file = NULL;
	if (length != EXFAT_PAYLOAD_BYTES)
		return (exfat_corrupt(error, "invalid prepared exFAT entry payload"));
	if (exfat_name_units(name, units, &count, error) != FSIMG_OK)
		return (exfat_corrupt(error, "invalid prepared exFAT filename"));
	status = exfat_entry_decode(payload, &reader->entry, &exfat->current,
	    error);
	if (status != FSIMG_OK)
		return (status);
	directory = reader->entry.kind == FSIMG_ENTRY_DIRECTORY;
	status = exfat_stream_validate(&exfat->geometry, &exfat->current,
	    directory, error);
	if (status != FSIMG_OK || directory)
		return (status);
	status = reader->salvage.enabled ? exfat_salvage_index(reader, error) :
	    index_and_claim(reader, &exfat->current, &exfat->file, error);
	if (status == FSIMG_OK)
		reader->initialized = exfat->current.valid_length;
	return (status);
}

_Static_assert(255 * 2 <= FSIMG_DIRECTORY_KEY_BYTES,
    "an exFAT name key fits a directory key buffer");

/* The key is the name mapped through the volume's validated upcase table,
 * as fixed-width big-endian UTF-16 units.
 */
static fsimg_status_t
name_key(const fsimg_reader_t *reader, const char *name, unsigned char *key,
    size_t *length, fsimg_error_t *error)
{
	const uint16_t *upcase = exfat_state(reader)->upcase;
	uint16_t units[255];
	size_t count;
	fsimg_status_t status;

	*length = 0;
	status = exfat_name_units(name, units, &count, error);
	if (status != FSIMG_OK)
		return (status);
	for (size_t i = 0; i < count; i++) {
		key[i * 2] = (unsigned char)(upcase[units[i]] >> 8);
		key[i * 2 + 1] = (unsigned char)upcase[units[i]];
	}
	*length = count * 2;
	return (FSIMG_OK);
}

fsimg_status_t
exfat_keys(fsimg_reader_t *reader, const char *name,
    const unsigned char *payload FSIMG_UNUSED, size_t length FSIMG_UNUSED,
    fsimg_directory_keys_t *keys, fsimg_error_t *error)
{
	fsimg_status_t status;

	keys->count = 0;
	status = name_key(reader, name, keys->key[0], &keys->length[0], error);
	if (status != FSIMG_OK)
		return (exfat_corrupt(error, "invalid exFAT filename component"));
	keys->count = 1;
	return (FSIMG_OK);
}

fsimg_status_t
exfat_key(fsimg_reader_t *reader, const char *component, unsigned char *key,
    size_t *length, fsimg_error_t *error)
{
	if (name_key(reader, component, key, length, error) != FSIMG_OK)
		return (fsimg_error_set(error, FSIMG_EINVAL, 0,
		    FSIMG_OP_READER, "selection component is not representable in exFAT"));
	return (FSIMG_OK);
}
