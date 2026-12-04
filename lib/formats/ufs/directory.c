/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * UFS's part of directory preparation. A directory's content, read
 * through the mapper a block at a time, is a run of 512-byte chunks, each
 * decoded on its own: records follow one another by record length and
 * cover their chunk exactly, so none crosses a chunk boundary. A record
 * with inode number 0 is an empty slot; its type and name are not read.
 *
 * The parent rule replaces a visited set. The first two records of a
 * directory D prepared from parent P are "." naming D and ".." naming P,
 * and no other entry names D or P, so each directory reached has exactly
 * one parent, the one the walk came from, and no directory can be its own
 * ancestor. The root is its own parent. Two records in one parent naming
 * the same directory would pass that rule, so a record of type directory
 * or unknown also answers to an inode key, a NUL byte and its inode
 * number, which no name can spell: the common sort that refuses a repeated
 * name refuses the second record, and the walk enters each directory once.
 *
 * Each admitted child's payload is its inode number, the number of the
 * directory listing it, which becomes the child's parent when it is a
 * directory, and its type byte, which replay checks against the inode.
 * While verification walks the namespace, every live record that passed
 * these rules, the dot entries included, is also reported to its sink.
 */

#include "config.h"

#include <string.h>
#include <strings.h>

#include "fsimg-endian.h"
#include "internal.h"
#include "unicode.h"
#include "ufs.h"

#define	PAYLOAD_INODE		0u
#define	PAYLOAD_PARENT		8u
#define	PAYLOAD_TYPE		16u
#define	PAYLOAD_BYTES		17u

/* A directory chunk, DIRBLKSIZ, and a record's fixed header. */
#define	CHUNK_BYTES		512u
#define	RECORD_HEADER_BYTES	8u
#define	NAME_MAX_BYTES		255u

/* Record types: the inode's type bits shifted right by 12. */
#define	DT_UNKNOWN		0u
#define	DT_DIRECTORY		4u
#define	DT_WHITEOUT		14u
#define	DT_COUNT		15u

/* The inode number a whiteout record carries, UFS_WINO. */
#define	WHITEOUT_INODE		1u

/* The inode key: a NUL byte, then the inode number little-endian. */
#define	INODE_KEY_BYTES		9u

_Static_assert(PAYLOAD_BYTES <= FSIMG_DIRECTORY_PAYLOAD_BYTES,
    "a UFS payload fits a directory record");
_Static_assert(NAME_MAX_BYTES <= FSIMG_DIRECTORY_KEY_BYTES &&
    INODE_KEY_BYTES <= FSIMG_DIRECTORY_KEY_BYTES,
    "UFS keys fit a directory key buffer");

/*
 * One directory under preparation: the directory and its parent, and how
 * many of its two dot entries the first chunk has given. name is the
 * NUL-terminated copy of a child's name that admission takes.
 */
typedef struct ufs_scan {
	fsimg_reader_t	*reader;
	fsimg_directory_build_t *build;
	ufs_inode_t	 directory;
	ufs_ino_t	 parent;
	unsigned	 dots;
	char		 name[NAME_MAX_BYTES + 1];
} ufs_scan_t;

/* One record's header fields; name points into its chunk. */
typedef struct ufs_record {
	const unsigned char *name;
	ufs_ino_t	 inode;
	uint32_t	 length;
	uint8_t		 type;
	uint8_t		 name_length;
} ufs_record_t;

/*
 * The kind a record type names. A type without an entry here, and
 * DT_WHITEOUT, which names no inode kind, are not kinds.
 */
static const fsimg_entry_kind_t type_kinds[DT_COUNT] = {
	[1] = FSIMG_ENTRY_FIFO,
	[2] = FSIMG_ENTRY_CHAR_DEVICE,
	[4] = FSIMG_ENTRY_DIRECTORY,
	[6] = FSIMG_ENTRY_BLOCK_DEVICE,
	[8] = FSIMG_ENTRY_FILE,
	[10] = FSIMG_ENTRY_SYMLINK,
	[12] = FSIMG_ENTRY_SOCKET
};

static fsimg_status_t	child_take(ufs_scan_t *, const ufs_record_t *,
			    fsimg_error_t *);
static fsimg_status_t	chunk_decode(ufs_scan_t *, const unsigned char *,
			    bool, fsimg_error_t *);
static void		device_decode(uint64_t, uint32_t *, uint32_t *);
static fsimg_status_t	dot_check(ufs_scan_t *, const ufs_record_t *,
			    unsigned, fsimg_error_t *);
static fsimg_status_t	entry_fill(fsimg_reader_t *, const ufs_inode_t *,
			    bool, fsimg_error_t *);
static bool		name_is(const ufs_record_t *, const char *);
static bool		name_native(const unsigned char *, size_t);
static fsimg_status_t	record_report(ufs_scan_t *, const ufs_record_t *,
			    ufs_role_t, fsimg_error_t *);
static fsimg_status_t	symlink_target_declare(fsimg_reader_t *,
			    const ufs_inode_t *, fsimg_error_t *);
static fsimg_timestamp_t time_of(const ufs_stamp_t *);
static bool		type_known(uint8_t);

/* Whether a stored type byte is one the entry rules admit on a live record. */
static bool
type_known(uint8_t type)
{
	return (type == DT_UNKNOWN ||
	    (type < DT_COUNT && type_kinds[type] != 0));
}

/*
 * Prepare the root at level 0, its own parent, and otherwise the directory
 * replay made current, with the parent its payload named: the walker
 * prepares a directory below the root right after replaying its entry.
 * The content is read a block at a time, the last block its fragments,
 * and cut into chunks, each one unit of work, so a wide or repeated tree
 * ends at the work budget.
 */
fsimg_status_t
ufs_prepare(fsimg_reader_t *reader, fsimg_directory_build_t *build,
    fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	ufs_scan_t scan;
	uint64_t offset, remaining;
	size_t valid;
	fsimg_status_t status;

	bzero(&scan, sizeof(scan));
	scan.reader = reader;
	scan.build = build;
	if (fsimg_directory_level(build) == 0) {
		status = ufs_inode_load(reader, UFS_ROOT_INODE,
		    &scan.directory, error);
		if (status != FSIMG_OK)
			return (status);
		scan.parent = UFS_ROOT_INODE;
		if (scan.directory.kind != FSIMG_ENTRY_DIRECTORY)
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "root inode is not a directory"));
	} else {
		/* The walker prepares only a directory replay made current. */
		scan.directory = ufs->current;
		scan.parent = ufs->current_parent;
		if (scan.directory.kind != FSIMG_ENTRY_DIRECTORY)
			return (ufs_reject(error, FSIMG_ESTATE,
			    "prepared entry is not a directory"));
	}

	for (offset = 0; offset < scan.directory.size; offset += valid) {
		remaining = scan.directory.size - offset;
		valid = remaining < ufs->geometry.bsize ? (size_t)remaining :
		    ufs->geometry.bsize;
		status = ufs_content_read(reader, &scan.directory, offset,
		    valid, ufs->directory_block, error);
		if (status != FSIMG_OK)
			return (status);
		/* The size is a multiple of the chunk, so valid is too. */
		for (size_t chunk = 0; chunk < valid; chunk += CHUNK_BYTES) {
			status = fsimg_session_charge(&reader->session, 0, 0, 1,
			    error);
			if (status != FSIMG_OK)
				return (status);
			status = chunk_decode(&scan,
			    ufs->directory_block + chunk,
			    offset == 0 && chunk == 0, error);
			if (status != FSIMG_OK)
				return (status);
		}
	}
	if (scan.dots != 2)
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "directory without its dot entries"));
	return (FSIMG_OK);
}

/*
 * Decode one chunk's records. Each record length is a multiple of 4, at
 * least the space its name needs, 8 + name length + 1 rounded up to 4,
 * and ends inside the chunk; together they cover it. An empty slot,
 * inode 0, obeys the same rule with its stored name length. The first two
 * records of the directory's first chunk are its dot entries.
 */
static fsimg_status_t
chunk_decode(ufs_scan_t *scan, const unsigned char *chunk, bool first,
    fsimg_error_t *error)
{
	ufs_record_t record;
	ufs_role_t role;
	uint32_t need;
	fsimg_status_t status;
	unsigned index = 0;

	for (uint32_t at = 0; at < CHUNK_BYTES; at += record.length, index++) {
		if (CHUNK_BYTES - at < RECORD_HEADER_BYTES)
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "directory record crosses its chunk"));
		record = (ufs_record_t){
			.inode = fsimg_load_le32(chunk + at),
			.length = fsimg_load_le16(chunk + at + 4),
			.type = chunk[at + 6],
			.name_length = chunk[at + 7],
			.name = chunk + at + RECORD_HEADER_BYTES
		};
		need = (RECORD_HEADER_BYTES + record.name_length + 1 + 3) &
		    ~UINT32_C(3);
		if (record.length % 4 != 0 || record.length < need ||
		    record.length > CHUNK_BYTES - at)
			return (ufs_reject(error, FSIMG_ECORRUPT,
			    "directory record length"));

		if (first && index < 2) {
			role = index == 0 ? UFS_ROLE_DOT : UFS_ROLE_DOTDOT;
			status = dot_check(scan, &record, index, error);
		} else if (record.inode == 0) {
			continue;
		} else {
			role = UFS_ROLE_NAME;
			status = child_take(scan, &record, error);
		}
		if (status == FSIMG_OK)
			status = record_report(scan, &record, role, error);
		if (status != FSIMG_OK)
			return (status);
	}
	return (FSIMG_OK);
}

/*
 * A live record that passed the entry rules, reported to verification's
 * sink when one is set. The record's length covers its name and one byte
 * more, so the terminator's place lies inside the chunk.
 */
static fsimg_status_t
record_report(ufs_scan_t *scan, const ufs_record_t *record, ufs_role_t role,
    fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(scan->reader);

	if (ufs->sink == NULL)
		return (FSIMG_OK);
	return (ufs->sink(ufs->sink_arg, &(ufs_reference_t){
		.directory = scan->directory.number,
		.inode = record->inode,
		.role = role,
		.type = record->type,
		.terminated = record->name[record->name_length] == '\0'
	}, error));
}

static bool
name_is(const ufs_record_t *record, const char *name)
{
	size_t length = strlen(name);

	return (record->name_length == length &&
	    memcmp(record->name, name, length) == 0);
}

/*
 * Record index of the directory's first chunk, 0 or 1: the first is "."
 * naming the directory and the second ".." naming its parent, each of
 * type directory or unknown. dots counts the two for prepare's final
 * check, since a "." whose record fills the chunk leaves no second.
 */
static fsimg_status_t
dot_check(ufs_scan_t *scan, const ufs_record_t *record, unsigned index,
    fsimg_error_t *error)
{
	bool dotdot = index == 1;
	ufs_ino_t expected = dotdot ? scan->parent : scan->directory.number;

	if (record->inode == 0 || !name_is(record, dotdot ? ".." : "."))
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "directory without its dot entries"));
	if (record->inode != expected)
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "dot entry breaks the parent rule"));
	if (record->type != DT_UNKNOWN && record->type != DT_DIRECTORY)
		return (ufs_reject(error, FSIMG_ECORRUPT, "dot entry type"));
	scan->dots++;
	return (FSIMG_OK);
}

/*
 * A live record other than the dot entries: a name of 1 to 255 bytes
 * without NUL or "/" and neither dot name, then a whiteout, refused by
 * name, or a known type and an inode number in range that names neither
 * the directory nor its parent. The child's inode is read at replay.
 */
static fsimg_status_t
child_take(ufs_scan_t *scan, const ufs_record_t *record, fsimg_error_t *error)
{
	const ufs_geometry_t *g = &ufs_state(scan->reader)->geometry;
	unsigned char payload[PAYLOAD_BYTES];
	fsimg_status_t status;

	if (record->name_length == 0 ||
	    memchr(record->name, '\0', record->name_length) != NULL ||
	    memchr(record->name, '/', record->name_length) != NULL)
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "directory entry name"));
	if (name_is(record, ".") || name_is(record, ".."))
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "repeated dot entry"));
	bcopy(record->name, scan->name, record->name_length);
	scan->name[record->name_length] = '\0';

	if (record->type == DT_WHITEOUT && record->inode == WHITEOUT_INODE) {
		status = ufs_reject(error, FSIMG_EUNSUPPORTED,
		    "whiteout entry");
		fsimg_directory_name_child(scan->build, scan->name, error);
		return (status);
	}
	if (!type_known(record->type) || record->inode == WHITEOUT_INODE)
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "directory entry type"));
	if (record->inode < UFS_ROOT_INODE || record->inode >= g->inodes)
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "directory entry inode number"));
	if (record->inode == scan->directory.number ||
	    record->inode == scan->parent)
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "directory entry naming the directory or its parent"));

	fsimg_store_le64(payload + PAYLOAD_INODE, record->inode);
	fsimg_store_le64(payload + PAYLOAD_PARENT, scan->directory.number);
	payload[PAYLOAD_TYPE] = record->type;
	return (fsimg_directory_admit(scan->build, scan->name, payload,
	    sizeof(payload), error));
}

/*
 * Make a replayed child current. Its record came back from scratch
 * storage, so its name and payload are checked again before the inode
 * they name is loaded. The record's type must agree with the inode, and
 * the attribute area's frame must hold, except on a snapshot, whose
 * allocation is never examined: its nonzero attribute size alone gives
 * the extra-data mark.
 */
fsimg_status_t
ufs_replay(fsimg_reader_t *reader, const char *name,
    const unsigned char *payload, size_t length, fsimg_error_t *error)
{
	fsimg_ufs_reader_t *ufs = ufs_state(reader);
	ufs_xattr_area_t area = { 0 };
	ufs_inode_t inode;
	ufs_ino_t number, parent;
	const char *what;
	uint8_t type;
	fsimg_status_t status;
	bool attributes;

	if (length != PAYLOAD_BYTES ||
	    !name_native((const unsigned char *)name, strlen(name)))
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "prepared directory entry"));
	number = fsimg_load_le64(payload + PAYLOAD_INODE);
	parent = fsimg_load_le64(payload + PAYLOAD_PARENT);
	type = payload[PAYLOAD_TYPE];
	if (!type_known(type))
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "prepared directory entry"));

	status = ufs_inode_load(reader, number, &inode, error);
	if (status != FSIMG_OK)
		return (status);
	if (type != DT_UNKNOWN && type_kinds[type] != inode.kind)
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "directory entry type disagrees with its inode"));
	if (inode.form == UFS_FORM_SNAPSHOT) {
		attributes = inode.ext_size != 0;
	} else {
		status = ufs_xattr_frame(&ufs->geometry, &inode, &area, &what);
		if (status != FSIMG_OK)
			return (ufs_reject(error, status, what));
		attributes = area.count != 0;
	}

	status = entry_fill(reader, &inode, attributes, error);
	if (status != FSIMG_OK)
		return (status);
	ufs->current = inode;
	ufs->current_parent = parent;
	return (FSIMG_OK);
}

/* A stored time, to the nanosecond. */
static fsimg_timestamp_t
time_of(const ufs_stamp_t *stamp)
{
	return ((fsimg_timestamp_t){
		.seconds = stamp->sec,
		.nanoseconds = (uint32_t)stamp->nsec,
		.precision_ns = 1,
		.basis = FSIMG_TIME_UTC
	});
}

/*
 * FreeBSD's device number as its major and minor: the major is bits 8 to
 * 15 with bits 40 to 63 above them, the minor bits 0 to 7 and 16 to 31 in
 * place with bits 32 to 39 at bits 8 to 15. A UFS1 word, read unsigned,
 * has no bits above 31, so there the major is bits 8 to 15 and the minor
 * the word with them cleared.
 */
static void
device_decode(uint64_t device, uint32_t *major, uint32_t *minor)
{
	*major = (uint32_t)(((device >> 32) & UINT64_C(0xffffff00)) |
	    ((device >> 8) & UINT64_C(0xff)));
	*minor = (uint32_t)(((device >> 24) & UINT64_C(0xff00)) |
	    (device & UINT64_C(0xffff00ff)));
}

/*
 * Fill the current entry from a loaded inode under the reader profile.
 * Only a regular file and a symbolic link report a size. UFS2 adds the
 * birth time as created, and an attribute area the extra-data mark.
 */
static fsimg_status_t
entry_fill(fsimg_reader_t *reader, const ufs_inode_t *inode, bool attributes,
    fsimg_error_t *error)
{
	fsimg_metadata_t *metadata = &reader->entry.metadata;

	bzero(metadata, sizeof(*metadata));
	reader->entry.kind = inode->kind;
	reader->entry.size = 0;
	metadata->valid = FSIMG_META_OWNER | FSIMG_META_MODE |
	    FSIMG_META_MODIFIED | FSIMG_META_ACCESSED | FSIMG_META_CHANGED;
	metadata->uid = inode->uid;
	metadata->gid = inode->gid;
	metadata->mode = inode->mode & 07777u;
	metadata->modified = time_of(&inode->modified);
	metadata->accessed = time_of(&inode->accessed);
	metadata->changed = time_of(&inode->changed);
	if (inode->has_created) {
		metadata->valid |= FSIMG_META_CREATED;
		metadata->created = time_of(&inode->created);
	}
	if (attributes)
		metadata->valid |= FSIMG_META_EXTRA_DATA;

	switch (inode->kind) {
	case FSIMG_ENTRY_FILE:
		reader->entry.size = inode->size;
		reader->initialized = inode->size;
		break;
	case FSIMG_ENTRY_SYMLINK:
		return (symlink_target_declare(reader, inode, error));
	case FSIMG_ENTRY_CHAR_DEVICE:
	case FSIMG_ENTRY_BLOCK_DEVICE:
		metadata->valid |= FSIMG_META_DEVICE;
		device_decode(inode->area.device, &metadata->dev_major,
		    &metadata->dev_minor);
		break;
	case FSIMG_ENTRY_DIRECTORY:
	case FSIMG_ENTRY_FIFO:
	case FSIMG_ENTRY_SOCKET:
		break;
	}
	return (FSIMG_OK);
}

/*
 * A symbolic link's target: below fs_maxsymlinklen bytes in the inode's
 * pointer area, otherwise content read through the mapper. The common
 * reader carries a target of 1 to 1024 bytes, so an empty or longer one
 * is unsupported; a NUL byte in it, a hole's zeros included, is corrupt.
 * Delivery then serves exactly the checked bytes.
 */
static fsimg_status_t
symlink_target_declare(fsimg_reader_t *reader, const ufs_inode_t *inode,
    fsimg_error_t *error)
{
	unsigned char target[FSIMG_SYMLINK_TARGET_MAX];
	const unsigned char *bytes = target;
	size_t length;
	fsimg_status_t status;

	if (inode->size == 0 || inode->size > sizeof(target))
		return (ufs_reject(error, FSIMG_EUNSUPPORTED,
		    "symbolic link target length"));
	length = (size_t)inode->size;
	if (inode->form == UFS_FORM_INLINE) {
		bytes = inode->area.target;
	} else {
		status = ufs_content_read(reader, inode, 0, length, target,
		    error);
		if (status != FSIMG_OK)
			return (status);
	}
	if (memchr(bytes, '\0', length) != NULL)
		return (ufs_reject(error, FSIMG_ECORRUPT,
		    "symbolic link target holds a NUL byte"));
	return (fsimg_reader_set_link_target(reader, bytes, length, error));
}

/*
 * The checks chunk decoding applies to a stored name, for a name that
 * came back from scratch storage or a caller: 1 to 255 bytes, no "/", and
 * neither dot entry. A C string holds no NUL.
 */
static bool
name_native(const unsigned char *name, size_t length)
{
	if (length == 0 || length > NAME_MAX_BYTES)
		return (false);
	if (memchr(name, '/', length) != NULL)
		return (false);
	if ((length == 1 && name[0] == '.') ||
	    (length == 2 && name[0] == '.' && name[1] == '.'))
		return (false);
	return (true);
}

/*
 * The namespace key is the raw name, compared bytewise without
 * normalization or case folding, as the kernel looks names up. A record
 * of type directory or unknown also answers to its inode key, so a second
 * record for one directory in the same parent is a repeated key.
 */
fsimg_status_t
ufs_keys(fsimg_reader_t *reader FSIMG_UNUSED, const char *name,
    const unsigned char *payload, size_t length, fsimg_directory_keys_t *keys,
    fsimg_error_t *error)
{
	size_t bytes = strlen(name);
	uint8_t type;

	keys->count = 0;
	if (length != PAYLOAD_BYTES ||
	    !name_native((const unsigned char *)name, bytes))
		return (ufs_reject(error, FSIMG_ECORRUPT, "file name"));
	bcopy(name, keys->key[0], bytes);
	keys->length[0] = bytes;
	keys->count = 1;

	type = payload[PAYLOAD_TYPE];
	if (type == DT_UNKNOWN || type == DT_DIRECTORY) {
		keys->key[1][0] = '\0';
		bcopy(payload + PAYLOAD_INODE, keys->key[1] + 1, 8);
		keys->length[1] = INODE_KEY_BYTES;
		keys->count = 2;
	}
	return (FSIMG_OK);
}

/*
 * A query spells a delivered name, so a component outside the portable
 * profile matches nothing and is refused before any directory is read.
 */
fsimg_status_t
ufs_key(fsimg_reader_t *reader FSIMG_UNUSED, const char *component,
    unsigned char *key, size_t *length, fsimg_error_t *error)
{
	size_t bytes = strlen(component);

	*length = 0;
	if (!name_native((const unsigned char *)component, bytes) ||
	    !fsimg_name_in_portable_profile(component, bytes))
		return (fsimg_error_set(error, FSIMG_EINVAL, 0, FSIMG_OP_READER,
		    "selection component is not representable in UFS"));
	bcopy(component, key, bytes);
	*length = bytes;
	return (FSIMG_OK);
}
