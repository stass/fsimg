/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "freebsd/fs.h"
#include "freebsd/import.h"
#include "fsimg-endian.h"
#include "write-ufs.h"

/*
 * Planning (specs/design-ufs-driver.md, Planning) runs these passes over
 * the frozen catalog:
 *
 *   settings  the fragment and block sizes, the format time and the
 *             identifier: the sizes never change after this, so no later
 *             pass moves a row;
 *   entries   one row per entry in catalog order, root first: metadata,
 *             size, link count and depth, and the entry's run in the data
 *             sequence, which one forward cursor hands out;
 *   geometry  newfs's derivation for a volume size, repeated while sizing
 *             raises the size, until the volume holds the inodes and the
 *             cursor's final position;
 *   summary   the plan information.
 *
 * A position in the data sequence does not depend on the volume's size, so
 * the entries are placed once, before any geometry exists, and each sizing
 * candidate costs one derivation and no pass over the catalog.
 *
 * Layout. The writer never frees, so an entry's fragments are one run of
 * the sequence. A run is whole blocks from a block boundary, except that an
 * entry holding less than a block starts at the cursor when it fits in the
 * cursor's block. Within the run the blocks are in logical order with each
 * indirect block immediately before the first data block it maps, the
 * preorder of the pointer tree, so the run's length and every block's place
 * in it follow from the entry's size alone.
 */

/* Row field offsets: the u64 fields, the four times, then the u32 fields. */
#define	ROW_START	0
#define	ROW_FRAGS	8
#define	ROW_SIZE	16
#define	ROW_MTIME	24
#define	ROW_ATIME	32
#define	ROW_CTIME	40
#define	ROW_BIRTHTIME	48
#define	ROW_MTIME_NS	56
#define	ROW_ATIME_NS	60
#define	ROW_CTIME_NS	64
#define	ROW_BIRTHTIME_NS 68
#define	ROW_UID		72
#define	ROW_GID		76
#define	ROW_MODE	80
#define	ROW_LINKS	84
#define	ROW_DEPTH	88
_Static_assert(ROW_DEPTH + 4 <= UFS_ROW_BYTES, "a row holds its fields");

/* The fewest blocks fsimg_ufs_validate_sblock() accepts as fs_size. */
#define	VOLUME_MIN_BLOCKS	8u

/* A derivation's outcome for one volume size. */
typedef struct ufs_derived {
	struct fs	 sb;		/* when minimum is zero */
	uint64_t	 minimum;	/* nonzero: too small, the next size to try */
	uint64_t	 inodes;	/* ncg * ipg */
	uint64_t	 sequence;	/* the data sequence's fragments */
	int32_t		 density;	/* the bytes per inode it reached */
} ufs_derived_t;

static fsimg_status_t writer_error(fsimg_status_t, const char *,
    fsimg_error_t *);
static bool	label_valid(const char *);
static uint64_t	block_index(uint64_t, ufs_lblk_t);
static uint32_t	boundary_count(uint64_t, ufs_lblk_t);
static ufs_lblk_t next_boundary(uint64_t, ufs_lblk_t);
static fsimg_status_t encode_time(ufs_plan_t *, const fsimg_entry_t *,
    uint32_t, const fsimg_timestamp_t *, int64_t, uint32_t, int64_t *,
    uint32_t *, fsimg_error_t *);
static fsimg_status_t encode_metadata(ufs_plan_t *, const fsimg_entry_t *,
    ufs_row_t *, fsimg_error_t *);
static fsimg_status_t place_row(ufs_plan_t *, ufs_row_t *, uint64_t *,
    fsimg_error_t *);
static fsimg_status_t plan_entry(ufs_plan_t *, uint64_t, uint64_t *,
    uint64_t *, fsimg_error_t *);
static fsimg_status_t plan_entries(ufs_plan_t *, fsimg_error_t *);
static void	finish_superblock(const ufs_plan_t *, struct fs *);
static fsimg_status_t ufs_plan_geometry(ufs_plan_t *, uint64_t, int32_t,
    ufs_derived_t *, fsimg_error_t *);
static fsimg_status_t accept_geometry(ufs_plan_t *, const ufs_derived_t *,
    fsimg_error_t *);
static fsimg_status_t has_inodes(ufs_plan_t *, uint64_t, int32_t, bool *,
    fsimg_error_t *);
static fsimg_status_t minimized_density(ufs_plan_t *, uint64_t, int32_t *,
    fsimg_error_t *);
static fsimg_status_t size_volume(ufs_plan_t *, uint64_t *,
    fsimg_error_t *);
static fsimg_status_t select_identity(ufs_plan_t *, fsimg_error_t *);
static void	fill_summary(ufs_plan_t *, uint64_t, uint64_t);
static fsimg_status_t run_passes(ufs_plan_t *, fsimg_error_t *);

const fsimg_writer_ops_t fsimg_ufs_writer_ops = {
	.validate = ufs_write_validate,
	.plan = ufs_write_plan,
	.emit = ufs_write_emit,
	.free = ufs_write_free
};

static fsimg_status_t
writer_error(fsimg_status_t status, const char *message, fsimg_error_t *error)
{
	return (fsimg_error_set(error, status, 0, FSIMG_OP_WRITER, message));
}

/* The label set newfs accepts: ASCII letters, digits, '-' and '_'. */
static bool
label_valid(const char *label)
{
	size_t length = strlen(label);

	if (length > UFS_WRITE_LABEL_MAX)
		return (false);
	for (size_t i = 0; i < length; i++) {
		unsigned char c = (unsigned char)label[i];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		    (c >= '0' && c <= '9') || c == '-' || c == '_'))
			return (false);
	}
	return (true);
}

/*
 * The settings table of specs/design-ufs.md (Settings and sizing). The
 * fragment and block sizes are resolved in place, so planning reads them as
 * set; the bytes per inode stay zero when unset, since unset is what lets
 * the derivation, and under minimization the search, choose them.
 */
fsimg_status_t
ufs_write_validate(fsimg_write_options_t *options, unsigned variant,
    fsimg_error_t *error)
{
	static const char empty_label[] = "";
	uint32_t bsize, fsize;
	bool reproducible;

	if (variant != UFS_VERSION_2)
		return (writer_error(FSIMG_EUNSUPPORTED,
		    "UFS1 volumes are read only", error));
	reproducible = (options->flags & FSIMG_WRITE_REPRODUCIBLE) != 0;
	fsize = options->allocation_unit_bytes != 0 ?
	    options->allocation_unit_bytes : UFS_WRITE_FRAG_DEFAULT;
	if (fsize < 512 || fsize > UFS_WRITE_BLOCK_MAX || !powerof2(fsize))
		return (writer_error(FSIMG_EINVAL, "UFS fragment size is not "
		    "a power of two from 512 to 65536", error));
	bsize = options->ufs_block_bytes;
	/* Unset: eight fragments, at most 32768 and at least a fragment. */
	if (bsize == 0) {
		bsize = 8 * fsize < UFS_WRITE_BLOCK_DEFAULT ? 8 * fsize :
		    UFS_WRITE_BLOCK_DEFAULT;
		if (bsize < fsize)
			bsize = fsize;
	}
	if (bsize < UFS_WRITE_BLOCK_MIN || bsize > UFS_WRITE_BLOCK_MAX ||
	    !powerof2(bsize) || bsize < fsize || bsize / fsize > MAXFRAG)
		return (writer_error(FSIMG_EINVAL, "UFS block size is not a "
		    "power of two from 4096 to 65536 of 1, 2, 4 or 8 fragments",
		    error));
	if (options->ufs_bytes_per_inode != 0 &&
	    (options->ufs_bytes_per_inode < fsize ||
	    options->ufs_bytes_per_inode > INT32_MAX))
		return (writer_error(FSIMG_EINVAL, "UFS bytes per inode is "
		    "not from the fragment size to 2^31 - 1", error));
	if ((options->sector_bytes != 0 && options->sector_bytes != 512) ||
	    options->volume_bytes % 512 != 0)
		return (writer_error(FSIMG_EINVAL,
		    "UFS sectors and volume sizes are multiples of 512", error));
	if (options->inode_capacity != 0)
		return (writer_error(FSIMG_EINVAL, "UFS inode count follows "
		    "from the bytes per inode", error));
	if (options->label == NULL)
		options->label = empty_label;
	else if (!label_valid(options->label))
		return (writer_error(FSIMG_EINVAL, "UFS label is not at most "
		    "31 ASCII letters, digits, '-' or '_'", error));
	if (!reproducible && fsimg_guid_unset(options->volume_uuid))
		return (writer_error(FSIMG_EINVAL, "UFS identifier must be "
		    "set outside reproducible mode", error));
	options->sector_bytes = 512;
	options->allocation_unit_bytes = fsize;
	options->ufs_block_bytes = bsize;
	return (FSIMG_OK);
}

fsimg_status_t
ufs_row_get(ufs_plan_t *plan, uint64_t id, ufs_row_t *row,
    fsimg_error_t *error)
{
	unsigned char raw[UFS_ROW_BYTES];
	fsimg_status_t status;

	status = fsimg_array_get(plan->rows, id, raw, error);
	if (status != FSIMG_OK)
		return (status);
	row->start = fsimg_load_le64(raw + ROW_START);
	row->frags = fsimg_load_le64(raw + ROW_FRAGS);
	row->size = fsimg_load_le64(raw + ROW_SIZE);
	row->mtime = (int64_t)fsimg_load_le64(raw + ROW_MTIME);
	row->atime = (int64_t)fsimg_load_le64(raw + ROW_ATIME);
	row->ctime = (int64_t)fsimg_load_le64(raw + ROW_CTIME);
	row->birthtime = (int64_t)fsimg_load_le64(raw + ROW_BIRTHTIME);
	row->mtime_ns = fsimg_load_le32(raw + ROW_MTIME_NS);
	row->atime_ns = fsimg_load_le32(raw + ROW_ATIME_NS);
	row->ctime_ns = fsimg_load_le32(raw + ROW_CTIME_NS);
	row->birthtime_ns = fsimg_load_le32(raw + ROW_BIRTHTIME_NS);
	row->uid = fsimg_load_le32(raw + ROW_UID);
	row->gid = fsimg_load_le32(raw + ROW_GID);
	row->mode = fsimg_load_le32(raw + ROW_MODE);
	row->links = fsimg_load_le32(raw + ROW_LINKS);
	row->depth = fsimg_load_le32(raw + ROW_DEPTH);
	return (FSIMG_OK);
}

fsimg_status_t
ufs_row_set(ufs_plan_t *plan, uint64_t id, const ufs_row_t *row,
    fsimg_error_t *error)
{
	unsigned char raw[UFS_ROW_BYTES];

	bzero(raw, sizeof(raw));
	fsimg_store_le64(raw + ROW_START, row->start);
	fsimg_store_le64(raw + ROW_FRAGS, row->frags);
	fsimg_store_le64(raw + ROW_SIZE, row->size);
	fsimg_store_le64(raw + ROW_MTIME, (uint64_t)row->mtime);
	fsimg_store_le64(raw + ROW_ATIME, (uint64_t)row->atime);
	fsimg_store_le64(raw + ROW_CTIME, (uint64_t)row->ctime);
	fsimg_store_le64(raw + ROW_BIRTHTIME, (uint64_t)row->birthtime);
	fsimg_store_le32(raw + ROW_MTIME_NS, row->mtime_ns);
	fsimg_store_le32(raw + ROW_ATIME_NS, row->atime_ns);
	fsimg_store_le32(raw + ROW_CTIME_NS, row->ctime_ns);
	fsimg_store_le32(raw + ROW_BIRTHTIME_NS, row->birthtime_ns);
	fsimg_store_le32(raw + ROW_UID, row->uid);
	fsimg_store_le32(raw + ROW_GID, row->gid);
	fsimg_store_le32(raw + ROW_MODE, row->mode);
	fsimg_store_le32(raw + ROW_LINKS, row->links);
	fsimg_store_le32(raw + ROW_DEPTH, row->depth);
	return (fsimg_array_set(plan->rows, id, raw, error));
}

/*
 * Layout arithmetic over the pointer tree with n pointers per indirect
 * block. Data blocks 0 to 11 are direct; the single indirect block maps the
 * next n, the double the next n^2 through n single indirect blocks, the
 * triple the next n^3. lbn is below the file-size limit's block count, so
 * below 12 + n + n^2 + n^3 and, with n at most 8192, every value fits.
 */

/* The number of tree blocks, data and indirect, that precede data block lbn
 * in preorder: its index in the entry's run, in blocks.
 */
static uint64_t
block_index(uint64_t n, ufs_lblk_t lbn)
{
	/* A subtree's blocks: an indirect block and everything it maps. */
	uint64_t span1 = 1 + n, span2 = 1 + n * span1, k;

	if (lbn < UFS_NDADDR)
		return (lbn);
	k = lbn - UFS_NDADDR;
	if (k < n)			/* after the 12 direct, the single */
		return (UFS_NDADDR + 1 + k);
	k -= n;
	if (k < n * n)			/* after the single's subtree */
		return (UFS_NDADDR + span1 + 1 + (k / n) * span1 + 1 + k % n);
	k -= n * n;			/* after the double's subtree */
	return (UFS_NDADDR + span1 + span2 + 1 + (k / (n * n)) * span2 + 1 +
	    ((k % (n * n)) / n) * span1 + 1 + k % n);
}

/* How many indirect blocks come immediately before data block lbn. */
static uint32_t
boundary_count(uint64_t n, ufs_lblk_t lbn)
{
	uint64_t k;

	if (lbn < UFS_NDADDR)
		return (0);
	k = lbn - UFS_NDADDR;
	if (k < n)
		return (k == 0 ? 1 : 0);
	k -= n;
	if (k < n * n)
		return (k == 0 ? 2 : (k % n == 0 ? 1 : 0));
	k -= n * n;
	if (k == 0)
		return (3);
	return (k % (n * n) == 0 ? 2 : (k % n == 0 ? 1 : 0));
}

/* The first data block after lbn that some indirect block precedes. */
static ufs_lblk_t
next_boundary(uint64_t n, ufs_lblk_t lbn)
{
	uint64_t first;

	if (lbn < UFS_NDADDR)
		return (UFS_NDADDR);
	if (lbn < UFS_NDADDR + n)
		return (UFS_NDADDR + n);
	first = lbn < UFS_NDADDR + n + n * n ? UFS_NDADDR + n :
	    UFS_NDADDR + n + n * n;
	return (first + ((lbn - first) / n + 1) * n);
}

/*
 * The fragments an entry of size bytes holds: every tree block before its
 * last data block, whole, then the last data block, which holds only the
 * fragments its bytes need when it is a direct block (the tail rule).
 */
uint64_t
ufs_layout_frags(const ufs_write_sizes_t *sizes, uint64_t size)
{
	uint64_t blocks, last;

	if (size == 0)
		return (0);
	blocks = howmany(size, (uint64_t)sizes->bsize);
	last = sizes->frag;
	if (blocks <= UFS_NDADDR)
		last = howmany(size - (blocks - 1) * sizes->bsize,
		    (uint64_t)sizes->fsize);
	return (block_index(sizes->nindir, blocks - 1) * sizes->frag + last);
}

/*
 * Where the cursor places an entry of frags fragments: at the cursor when
 * the entry is less than a block and fits in the cursor's block, otherwise
 * at the next block boundary.
 */
uint64_t
ufs_layout_start(const ufs_write_sizes_t *sizes, uint64_t cursor,
    uint64_t frags)
{
	if (frags < sizes->frag && cursor % sizes->frag + frags <= sizes->frag)
		return (cursor);
	return (howmany(cursor, (uint64_t)sizes->frag) * sizes->frag);
}

/* Start iterating the layout of an entry of size bytes placed at start. */
void
ufs_layout_init(ufs_layout_t *layout, const ufs_write_sizes_t *sizes,
    uint64_t start, uint64_t size)
{
	uint64_t blocks = howmany(size, (uint64_t)sizes->bsize);

	layout->sizes = sizes;
	layout->start = start;
	layout->blocks = blocks;
	layout->last_frags = sizes->frag;
	if (blocks != 0 && blocks <= UFS_NDADDR)
		layout->last_frags = (uint32_t)howmany(size -
		    (blocks - 1) * sizes->bsize, (uint64_t)sizes->fsize);
	layout->lbn = 0;
	layout->pending = 0;
}

/*
 * Yield the next item in logical order: the indirect blocks due before the
 * next data block, highest level first, then the data blocks up to the next
 * indirect block or the end. False after the last data block.
 */
bool
ufs_layout_next(ufs_layout_t *layout, ufs_layout_item_t *item)
{
	const ufs_write_sizes_t *sizes = layout->sizes;
	uint64_t index, end;

	if (layout->lbn >= layout->blocks)
		return (false);
	index = block_index(sizes->nindir, layout->lbn);
	if (layout->pending > 0) {
		*item = (ufs_layout_item_t){
			.kind = UFS_LAYOUT_INDIRECT,
			.level = layout->pending,
			.lbn = layout->lbn,
			.position = layout->start +
			    (index - layout->pending) * sizes->frag,
			.frags = sizes->frag
		};
		layout->pending--;
		return (true);
	}
	end = next_boundary(sizes->nindir, layout->lbn);
	if (end > layout->blocks)
		end = layout->blocks;
	*item = (ufs_layout_item_t){
		.kind = UFS_LAYOUT_DATA,
		.lbn = layout->lbn,
		.position = layout->start + index * sizes->frag,
		.frags = (end - layout->lbn - 1) * sizes->frag +
		    (end == layout->blocks ? layout->last_frags : sizes->frag)
	};
	layout->lbn = end;
	if (end < layout->blocks)
		layout->pending = boundary_count(sizes->nindir, end);
	return (true);
}

/*
 * A placer over the file of size bytes whose run starts at sequence
 * position start, on the geometry emission writes.
 */
void
ufs_placer_init(ufs_placer_t *placer, const ufs_geometry_t *geometry,
    const ufs_write_sizes_t *sizes, uint64_t start, uint64_t size)
{
	bzero(placer, sizeof(*placer));
	placer->geometry = geometry;
	placer->sizes = sizes;
	placer->start = start;
	placer->size = size;
}

/*
 * The fsimg_emit_placer_t of a file: region index of its data, in logical
 * order. Each data run of the layout is split where the data sequence
 * moves to another stretch of the volume, so a region is contiguous on the
 * volume. Index 0 restarts the walk; the copy asks for indices in order.
 * A position past the sequence ends the regions early, which the copy
 * refuses as a corrupt plan.
 */
bool
ufs_placer_region(void *argument, uint64_t index, fsimg_emit_region_t *region)
{
	ufs_placer_t *placer = argument;
	uint64_t contiguous, take;
	ufs_frag_t frag;

	if (index == 0) {
		ufs_layout_init(&placer->layout, placer->sizes, placer->start,
		    placer->size);
		placer->run.frags = 0;
		placer->run_done = 0;
	} else if (index != placer->next)
		return (false);
	while (placer->run_done == placer->run.frags) {
		if (!ufs_layout_next(&placer->layout, &placer->run))
			return (false);
		placer->run_done = 0;
		if (placer->run.kind != UFS_LAYOUT_DATA)
			placer->run.frags = 0;	/* holds no payload: skip */
	}
	if (!ufs_sequence_address(placer->geometry,
	    placer->run.position + placer->run_done, &frag, &contiguous))
		return (false);
	take = placer->run.frags - placer->run_done;
	if (take > contiguous)
		take = contiguous;
	region->image_offset = frag * placer->sizes->fsize;
	region->capacity = take * placer->sizes->fsize;
	placer->run_done += take;
	placer->next = index + 1;
	return (true);
}

/*
 * Store one time under the metadata policy (specs/design-ufs.md, Metadata
 * and defaults): every time is representable, so a present time is stored
 * exactly, and only a basis other than UTC, which the format cannot record,
 * is a loss. An absent time takes fallback, which is no loss. Reproducible
 * mode stores the epoch for every time, a loss for a present time other
 * than the epoch's whole UTC second.
 */
static fsimg_status_t
encode_time(ufs_plan_t *plan, const fsimg_entry_t *entry, uint32_t field,
    const fsimg_timestamp_t *time, int64_t fallback, uint32_t fallback_ns,
    int64_t *seconds, uint32_t *nanoseconds, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	bool utc = time->basis == FSIMG_TIME_UTC;

	*seconds = fallback;
	*nanoseconds = fallback_ns;
	if ((entry->metadata.valid & field) == 0)
		return (FSIMG_OK);
	if ((writer->options.flags & FSIMG_WRITE_REPRODUCIBLE) != 0) {
		*seconds = plan->format_time;
		*nanoseconds = 0;
		if (utc && time->nanoseconds == 0 &&
		    time->seconds == plan->format_time)
			return (FSIMG_OK);
	} else {
		*seconds = time->seconds;
		*nanoseconds = time->nanoseconds;
		if (utc)
			return (FSIMG_OK);
	}
	return (fsimg_writer_loss(writer, entry, field,
	    "UFS cannot preserve the requested timestamp", error));
}

/*
 * Select an entry's type, mode, owner and times into its row. An absent
 * modification time takes the format time; an absent access or change
 * time, and an absent birth time, take the stored modification time.
 */
static fsimg_status_t
encode_metadata(ufs_plan_t *plan, const fsimg_entry_t *entry, ufs_row_t *row,
    fsimg_error_t *error)
{
	const fsimg_metadata_t *m = &entry->metadata;
	uint32_t permissions;
	fsimg_status_t status;

	switch (entry->kind) {
	case FSIMG_ENTRY_FILE:
		row->mode = UFS_IFREG;
		permissions = 0644;
		break;
	case FSIMG_ENTRY_DIRECTORY:
		row->mode = UFS_IFDIR;
		permissions = 0755;
		break;
	case FSIMG_ENTRY_SYMLINK:
		row->mode = UFS_IFLNK;
		permissions = 0755;
		break;
	case FSIMG_ENTRY_FIFO:
		row->mode = UFS_IFIFO;
		permissions = 0644;
		break;
	default:
		return (fsimg_error_set(error, FSIMG_EUNSUPPORTED, 0,
		    FSIMG_OP_WRITER, "UFS writer stores no devices or sockets"));
	}
	if ((m->valid & FSIMG_META_MODE) != 0)
		permissions = m->mode & 07777;
	row->mode |= permissions;
	if ((m->valid & FSIMG_META_OWNER) != 0) {
		row->uid = m->uid;
		row->gid = m->gid;
	}
	status = encode_time(plan, entry, FSIMG_META_MODIFIED, &m->modified,
	    plan->format_time, 0, &row->mtime, &row->mtime_ns, error);
	if (status == FSIMG_OK)
		status = encode_time(plan, entry, FSIMG_META_ACCESSED,
		    &m->accessed, row->mtime, row->mtime_ns, &row->atime,
		    &row->atime_ns, error);
	if (status == FSIMG_OK)
		status = encode_time(plan, entry, FSIMG_META_CHANGED,
		    &m->changed, row->mtime, row->mtime_ns, &row->ctime,
		    &row->ctime_ns, error);
	if (status == FSIMG_OK)
		status = encode_time(plan, entry, FSIMG_META_CREATED,
		    &m->created, row->mtime, row->mtime_ns, &row->birthtime,
		    &row->birthtime_ns, error);
	return (status);
}

/*
 * Give the row its run from the cursor and advance the cursor past it. A
 * short symbolic link, stored in its inode, a FIFO and an empty entry
 * hold no fragments.
 */
static fsimg_status_t
place_row(ufs_plan_t *plan, ufs_row_t *row, uint64_t *cursor,
    fsimg_error_t *error)
{
	const ufs_write_sizes_t *sizes = &plan->sizes;

	row->frags = 0;
	row->start = 0;
	if ((row->mode & UFS_IFMT) == UFS_IFIFO ||
	    ((row->mode & UFS_IFMT) == UFS_IFLNK &&
	    row->size < sizes->maxsymlinklen))
		return (FSIMG_OK);
	row->frags = ufs_layout_frags(sizes, row->size);
	if (row->frags == 0)
		return (FSIMG_OK);
	row->start = ufs_layout_start(sizes, *cursor, row->frags);
	if (!fsimg_add_u64(row->start, row->frags, cursor))
		return (writer_error(FSIMG_ERANGE,
		    "UFS entries exceed 2^64 fragments", error));
	return (FSIMG_OK);
}

/*
 * Plan catalog entry id, or the root for id 0, which no catalog entry
 * describes. The row is encoded from the catalog snapshot before a
 * directory's children are measured, since the walk reuses the snapshot's
 * buffer. A directory adds a link to its parent's row, earlier in ID order,
 * and takes its depth from it.
 */
static fsimg_status_t
plan_entry(ufs_plan_t *plan, uint64_t id, uint64_t *child_cursor,
    uint64_t *cursor, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	const fsimg_catalog_entry_t *catalog;
	ufs_row_t row = { 0 }, parent;
	uint64_t parent_id = 0;
	fsimg_status_t status;

	status = fsimg_session_charge(&writer->session, 0, 0, 1, error);
	if (status != FSIMG_OK)
		return (status);
	row.links = 1;
	if (id == 0) {
		row.mode = UFS_IFDIR | 0755;
		row.mtime = row.atime = row.ctime = row.birthtime =
		    plan->format_time;
	} else {
		status = fsimg_catalog_get(writer, id, &catalog, error);
		if (status != FSIMG_OK)
			return (status);
		status = encode_metadata(plan, &catalog->entry, &row, error);
		if (status != FSIMG_OK)
			return (status);
		row.size = catalog->entry.size;
		parent_id = catalog->parent_id;
		if ((row.mode & UFS_IFMT) == UFS_IFIFO)
			row.size = 0;
		if (row.size > plan->sizes.max_file_size)
			return (writer_error(FSIMG_EUNSUPPORTED,
			    "UFS file is larger than the file-size limit",
			    error));
	}
	if ((row.mode & UFS_IFMT) == UFS_IFDIR) {
		row.links = 2;
		if (id != 0) {
			status = ufs_row_get(plan, parent_id, &parent, error);
			if (status != FSIMG_OK)
				return (status);
			if (parent.links - 2 >= UFS_WRITE_SUBDIRS_MAX)
				return (writer_error(FSIMG_EUNSUPPORTED,
				    "UFS directory has more than 65498 "
				    "subdirectories", error));
			parent.links++;
			row.depth = parent.depth + 1;
			status = ufs_row_set(plan, parent_id, &parent, error);
			if (status != FSIMG_OK)
				return (status);
		}
		status = ufs_dir_measure(plan, child_cursor, id, &row.size,
		    error);
		if (status != FSIMG_OK)
			return (status);
	}
	status = place_row(plan, &row, cursor, error);
	if (status != FSIMG_OK)
		return (status);
	return (ufs_row_set(plan, id, &row, error));
}

/*
 * Pass 2: one row per entry in ID order, root first. Directories are
 * measured in increasing ID order, which consumes the child stream in
 * order, so one cursor serves them all.
 */
static fsimg_status_t
plan_entries(ufs_plan_t *plan, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	uint64_t child_cursor = 0, cursor = 0;
	fsimg_status_t status;

	for (uint64_t id = 0; id <= writer->count; id++) {
		status = plan_entry(plan, id, &child_cursor, &cursor, error);
		if (status != FSIMG_OK)
			return (status);
	}
	plan->final_position = cursor;
	return (FSIMG_OK);
}

/*
 * The superblock fields that are the writer's policy, not the derivation's
 * (specs/design-ufs.md, Volume): metadata check hashes of the superblock,
 * the groups and the inodes, no soft updates, the format time, the
 * identifier and the label.
 */
static void
finish_superblock(const ufs_plan_t *plan, struct fs *sb)
{
	sb->fs_flags = FS_METACKHASH;
	sb->fs_metackhash = CK_SUPERBLOCK | CK_CYLGRP | CK_INODE;
	sb->fs_time = plan->format_time;
	sb->fs_id[0] = (int32_t)plan->id[0];
	sb->fs_id[1] = (int32_t)plan->id[1];
	bzero(sb->fs_volname, sizeof(sb->fs_volname));
	bcopy(plan->label, sb->fs_volname, strlen(plan->label));
}

/*
 * Run the derivation for a volume of volume_bytes at density bytes per
 * inode, zero for newfs's default, into derived, which nothing else
 * shares: a probe never disturbs the accepted geometry. A volume too small
 * for its own metadata sets derived->minimum, in fragments, to the next
 * size to try, the derivation's need or eight blocks, whichever is larger,
 * and is not an error; no size between the two derives. A volume too large for
 * the sizes is FSIMG_ERANGE. A derived superblock the
 * validation refuses, one with a finding, or one whose sizes are not the
 * layout's is FSIMG_ESTATE. Each derivation is one unit of work.
 */
static fsimg_status_t
ufs_plan_geometry(ufs_plan_t *plan, uint64_t volume_bytes, int32_t density,
    ufs_derived_t *derived, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	const ufs_write_sizes_t *sizes = &plan->sizes;
	struct fs *sb = &derived->sb, copy;
	ufs_geometry_t geometry;
	uint64_t floor = (uint64_t)VOLUME_MIN_BLOCKS * sizes->frag;
	uint32_t findings = 0;
	int64_t need = 0;
	const char *what = NULL;
	char message[160];
	fsimg_status_t status;

	status = fsimg_session_charge(&writer->session, 0, 0, 1, error);
	if (status != FSIMG_OK)
		return (status);
	bzero(derived, sizeof(*derived));
	status = fsimg_ufs_mkfs_geometry(sb,
	    (int64_t)(volume_bytes / UFS_DEV_BSIZE), (int32_t)sizes->bsize,
	    (int32_t)sizes->fsize, &density, &need, &what);
	if (status == FSIMG_ERANGE && need > 0) {
		derived->minimum = (uint64_t)need > floor ? (uint64_t)need :
		    floor;
		return (FSIMG_OK);
	}
	if (status == FSIMG_ERANGE) {
		snprintf(message, sizeof(message), "UFS volume of %" PRIu64
		    " bytes cannot be laid out with %" PRIu32 "-byte blocks "
		    "and %" PRIu32 "-byte fragments: %s", volume_bytes,
		    sizes->bsize, sizes->fsize, what);
		return (writer_error(FSIMG_ERANGE, message, error));
	}
	if (status != FSIMG_OK)
		return (writer_error(FSIMG_ESTATE, what, error));
	if ((uint64_t)sb->fs_size < floor) {
		derived->minimum = floor;
		return (FSIMG_OK);
	}
	/* Pass 1 placed every entry with these sizes; they must not move. */
	if ((uint32_t)sb->fs_frag != sizes->frag ||
	    (uint32_t)sb->fs_nindir != sizes->nindir ||
	    (uint32_t)sb->fs_maxsymlinklen != sizes->maxsymlinklen ||
	    sb->fs_maxfilesize != sizes->max_file_size)
		return (writer_error(FSIMG_ESTATE,
		    "derived superblock disagrees with the layout's sizes",
		    error));
	finish_superblock(plan, sb);
	copy = *sb;
	status = fsimg_ufs_validate_sblock(&copy, UFS_SUPER_PRIMARY,
	    &findings, &what);
	if (status == FSIMG_OK && findings != 0) {
		what = "derived superblock has a validation finding";
		status = FSIMG_ESTATE;
	}
	if (status == FSIMG_OK)
		status = ufs_geometry_init(&geometry, sb, &what);
	if (status != FSIMG_OK)
		return (writer_error(FSIMG_ESTATE, what, error));
	derived->inodes = geometry.inodes;
	derived->sequence = ufs_sequence_length(&geometry);
	derived->density = density;
	return (FSIMG_OK);
}

/* Make derived the plan's superblock and geometry, once sizing accepts it. */
static fsimg_status_t
accept_geometry(ufs_plan_t *plan, const ufs_derived_t *derived,
    fsimg_error_t *error)
{
	const char *what = NULL;

	*plan->sb = derived->sb;
	if (ufs_geometry_init(&plan->geometry, plan->sb, &what) != FSIMG_OK)
		return (writer_error(FSIMG_ESTATE, what, error));
	return (FSIMG_OK);
}

/*
 * Whether volume_bytes at density bytes per inode derives the catalog's
 * inodes. A density the derivation refuses as out of range, such as one
 * whose inode tables leave group 0 no room for the summary area, is not
 * usable and answers no; it does not fail the plan.
 */
static fsimg_status_t
has_inodes(ufs_plan_t *plan, uint64_t volume_bytes, int32_t density,
    bool *enough, fsimg_error_t *error)
{
	ufs_derived_t derived;
	fsimg_status_t status;

	*enough = false;
	status = ufs_plan_geometry(plan, volume_bytes, density, &derived,
	    error);
	if (status == FSIMG_ERANGE)
		return (FSIMG_OK);
	*enough = status == FSIMG_OK && derived.minimum == 0 &&
	    derived.inodes >= plan->entries + 2;
	return (status);
}

/*
 * Under minimization with the bytes per inode unset: a fragment multiple
 * whose derivation gives the catalog its inodes while the next multiple's
 * does not, found by bisection over 1 to the last multiple below 2^31,
 * both ends probed first, the last multiple returned at once when it
 * suffices. A small volume can be too small for its metadata at one
 * fragment per inode and not at the last multiple, so neither end implies
 * the other. When neither end suffices, newfs's default (zero) is
 * returned, so the caller raises the volume by what that default lacks.
 * The result is the largest such multiple only where the inode count
 * falls as the density rises; the caller derives the volume at it again
 * and uses it only if it fits.
 */
static fsimg_status_t
minimized_density(ufs_plan_t *plan, uint64_t volume_bytes, int32_t *density,
    fsimg_error_t *error)
{
	uint64_t fsize = plan->sizes.fsize, low = 1, high = INT32_MAX / fsize;
	uint64_t middle;
	bool enough;
	fsimg_status_t status;

	*density = 0;
	status = has_inodes(plan, volume_bytes, (int32_t)(high * fsize),
	    &enough, error);
	if (status != FSIMG_OK)
		return (status);
	if (enough) {
		*density = (int32_t)(high * fsize);
		return (FSIMG_OK);
	}
	status = has_inodes(plan, volume_bytes, (int32_t)fsize, &enough, error);
	if (status != FSIMG_OK || !enough)
		return (status);
	while (high - low > 1) {
		middle = low + (high - low) / 2;
		status = has_inodes(plan, volume_bytes,
		    (int32_t)(middle * fsize), &enough, error);
		if (status != FSIMG_OK)
			return (status);
		if (enough)
			low = middle;
		else
			high = middle;
	}
	*density = (int32_t)(low * fsize);
	return (FSIMG_OK);
}

/*
 * Pass 3: the volume size and its geometry (specs/design-ufs.md, Settings
 * and sizing). The search starts from the exact size, or from the bytes of
 * the final position and the reserve, and raises the candidate until it
 * fits: to the derivation's next size when too small for its metadata,
 * else by the fragments and inodes it lacks, rounded up to whole
 * fragments and at least one. Every
 * step raises the candidate, so the loop ends at a fit, at the
 * FSIMG_ERANGE of a volume too large for the sizes, or at the work budget.
 * A too-small step never passes a size that derives, but fitting is not
 * monotone in the size, and raising a candidate that derives by what it
 * lacks can pass a fit, so
 * the fit is not claimed to be the smallest volume. An exact size that
 * does not fit is FSIMG_ERANGE naming the fit the search reaches.
 */
static fsimg_status_t
size_volume(ufs_plan_t *plan, uint64_t *volume_bytes, fsimg_error_t *error)
{
	const fsimg_write_options_t *options = &plan->common.writer->options;
	uint64_t fsize = plan->sizes.fsize, need_frags;
	uint64_t candidate, lack, raise;	/* bytes */
	uint64_t frags;
	int32_t explicit = (int32_t)options->ufs_bytes_per_inode, density;
	bool exact = options->volume_bytes != 0;
	bool minimize = (options->flags & FSIMG_WRITE_MINIMIZE) != 0;
	ufs_derived_t derived;
	char message[160];
	fsimg_status_t status;

	if (!fsimg_add_u64(plan->final_position, plan->reserve_frags,
	    &need_frags) ||
	    !fsimg_mul_u64(need_frags > 0 ? need_frags : 1, fsize, &candidate))
		return (writer_error(FSIMG_ERANGE,
		    "UFS plan exceeds 2^64 bytes", error));
	if (exact)
		candidate = options->volume_bytes;
	for (;;) {
		density = explicit;
		if (explicit == 0 && minimize) {
			status = minimized_density(plan, candidate, &density,
			    error);
			if (status != FSIMG_OK)
				return (status);
		}
		status = ufs_plan_geometry(plan, candidate, density, &derived,
		    error);
		if (status != FSIMG_OK)
			return (status);
		if (derived.minimum != 0) {
			if (!fsimg_mul_u64(derived.minimum, fsize, &candidate))
				return (writer_error(FSIMG_ERANGE,
				    "UFS volume exceeds 2^64 bytes", error));
			continue;
		}
		if (explicit != 0 && derived.density != explicit) {
			snprintf(message, sizeof(message), "UFS bytes per "
			    "inode %" PRId32 " is one the derivation changes, "
			    "to %" PRId32, explicit, derived.density);
			return (writer_error(FSIMG_EINVAL, message, error));
		}
		/* Both lacks are below 2^63 bytes: no product wraps. */
		raise = 0;
		if (derived.inodes < plan->entries + 2)
			raise = (plan->entries + 2 - derived.inodes) *
			    (uint64_t)derived.density;
		if (derived.sequence < need_frags) {
			lack = (need_frags - derived.sequence) * fsize;
			if (lack > raise)
				raise = lack;
		}
		if (raise == 0) {
			if (exact && candidate != options->volume_bytes) {
				snprintf(message, sizeof(message), "UFS volume "
				    "of %" PRIu64 " bytes is too small for its "
				    "metadata or contents; the size search from "
				    "it fits at %" PRIu64 " bytes",
				    options->volume_bytes, candidate);
				return (writer_error(FSIMG_ERANGE, message,
				    error));
			}
			*volume_bytes = candidate;
			return (accept_geometry(plan, &derived, error));
		}
		/*
		 * A density need not be a multiple of the fragment: raise by
		 * whole fragments so every candidate stays fragment-aligned,
		 * and so a whole number of sectors.
		 */
		candidate = candidate / fsize * fsize;
		frags = raise / fsize + (raise % fsize != 0);
		if (!fsimg_mul_u64(frags, fsize, &raise) ||
		    !fsimg_add_u64(candidate, raise, &candidate))
			return (writer_error(FSIMG_ERANGE,
			    "UFS volume exceeds 2^64 bytes", error));
	}
}

/*
 * The format time, the one host clock read, and the identifier words: the
 * epoch in reproducible mode, otherwise the clock at planning; the
 * identifier's bytes 0 to 3 and 8 to 11 as little-endian words, derived
 * with role 7 when unset in reproducible mode.
 */
static fsimg_status_t
select_identity(ufs_plan_t *plan, fsimg_error_t *error)
{
	const fsimg_write_options_t *options = &plan->common.writer->options;
	unsigned char guid[16];
	fsimg_status_t status;

	if ((options->flags & FSIMG_WRITE_REPRODUCIBLE) != 0)
		plan->format_time = options->epoch;
	else {
		plan->format_time = (int64_t)time(NULL);
		if (plan->format_time == -1)
			return (writer_error(FSIMG_EIO, "host clock is "
			    "unavailable for the format time", error));
	}
	status = fsimg_container_identifier(options->volume_uuid, "uuid",
	    FSIMG_ROLE_UFS, options->flags, options->epoch, guid, error);
	if (status != FSIMG_OK)
		return (status);
	plan->id[0] = fsimg_load_le32(guid);
	plan->id[1] = fsimg_load_le32(guid + 8);
	/* validate() set the label and held it to UFS_WRITE_LABEL_MAX bytes. */
	bcopy(options->label, plan->label, strlen(options->label));
	return (FSIMG_OK);
}

/* Pass 4: the plan information, from the geometry and the entries' runs. */
static void
fill_summary(ufs_plan_t *plan, uint64_t volume_bytes, uint64_t held)
{
	fsimg_plan_info_t *info = &plan->common.info;
	uint64_t fsize = plan->sizes.fsize;
	uint64_t sequence = ufs_sequence_length(&plan->geometry);

	info->volume_bytes = volume_bytes;
	info->sector_bytes = 512;
	info->allocation_unit_bytes = plan->sizes.fsize;
	info->allocation_units = plan->geometry.fs_size;
	info->allocated_bytes = held * fsize;
	info->free_bytes = (sequence - held) * fsize;
	info->metadata_bytes = volume_bytes - sequence * fsize;
	info->scratch_bytes = plan->common.writer->ctx->stats.scratch_bytes;
}

/* The passes, with the plan already allocated. */
static fsimg_status_t
run_passes(ufs_plan_t *plan, fsimg_error_t *error)
{
	fsimg_writer_t *writer = plan->common.writer;
	const fsimg_write_options_t *options = &writer->options;
	ufs_write_sizes_t *sizes = &plan->sizes;
	uint64_t volume_bytes = 0, held = 0;
	ufs_row_t row;
	fsimg_status_t status;

	/* Pass 1: the sizes validate() resolved, fixed from here on. */
	sizes->bsize = options->ufs_block_bytes;
	sizes->fsize = options->allocation_unit_bytes;
	sizes->frag = sizes->bsize / sizes->fsize;
	sizes->nindir = sizes->bsize / (uint32_t)sizeof(ufs2_daddr_t);
	sizes->maxsymlinklen = UFS_INODE_POINTERS *
	    (uint32_t)sizeof(ufs2_daddr_t);
	sizes->max_file_size = (uint64_t)sizes->bsize * UFS_NDADDR - 1;
	for (uint64_t span = sizes->bsize, i = 0; i < UFS_NIADDR; i++) {
		span *= sizes->nindir;
		sizes->max_file_size += span;
	}
	plan->entries = writer->count + 1;
	plan->reserve_frags = options->min_free_bytes / sizes->fsize +
	    (options->min_free_bytes % sizes->fsize != 0);
	status = select_identity(plan, error);
	if (status != FSIMG_OK)
		return (status);

	status = fsimg_array_new(&writer->session, UFS_ROW_BYTES,
	    writer->count + 1, &plan->rows, error);
	if (status != FSIMG_OK)
		return (status);
	/* Every inode number, entries + 1 the highest, is 32 bits. */
	if (plan->entries + 2 > UINT32_MAX)
		return (writer_error(FSIMG_ERANGE,
		    "UFS entries exceed the 32-bit inode numbers", error));
	status = plan_entries(plan, error);
	if (status != FSIMG_OK)
		return (status);

	status = size_volume(plan, &volume_bytes, error);
	if (status != FSIMG_OK)
		return (status);
	for (uint64_t id = 0; id <= writer->count; id++) {
		status = ufs_row_get(plan, id, &row, error);
		if (status != FSIMG_OK)
			return (status);
		held += row.frags;
	}
	fill_summary(plan, volume_bytes, held);
	return (FSIMG_OK);
}

fsimg_status_t
ufs_write_plan(fsimg_writer_t *writer, fsimg_error_t *error)
{
	ufs_plan_t *plan;
	fsimg_plan_info_t *info;
	fsimg_error_t detail;
	fsimg_status_t status;

	plan = fsimg_alloc(writer->ctx, sizeof(*plan), &detail);
	if (plan != NULL) {
		bzero(plan, sizeof(*plan));
		plan->sb = fsimg_alloc(writer->ctx, sizeof(*plan->sb),
		    &detail);
	}
	if (plan == NULL || plan->sb == NULL) {
		if (plan != NULL)
			fsimg_dealloc(plan);
		if (error != NULL)
			*error = detail;
		return (detail.status);
	}
	plan->common.writer = writer;
	info = &plan->common.info;
	strcpy(info->format, "ufs2");
	info->entries = writer->count;
	info->payload_bytes = writer->payload_bytes;
	info->required_io_flags = FSIMG_IO_WRITE;
	if ((writer->options.flags & FSIMG_WRITE_DURABLE) != 0)
		info->required_io_flags |= FSIMG_IO_DURABLE;

	status = run_passes(plan, error);
	if (status != FSIMG_OK) {
		ufs_write_free(&plan->common);
		return (status);
	}
	writer->plan = &plan->common;
	return (FSIMG_OK);
}

void
ufs_write_free(fsimg_plan_t *base)
{
	ufs_plan_t *plan = (ufs_plan_t *)base;

	if (plan == NULL)
		return;
	fsimg_array_free(plan->rows);
	fsimg_dealloc(plan->sb);
	fsimg_dealloc(plan);
}
