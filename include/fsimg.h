/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

#ifndef FSIMG_H
#define FSIMG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The library compiles with hidden symbol visibility and FSIMG_BUILDING,
 * so the functions this header declares are exactly the functions the shared
 * library exports. A public declaration belongs between this push and its
 * pop, and the file defining it includes this header. Consumers keep their
 * own visibility settings.
 */
#if defined(FSIMG_BUILDING) && defined(__GNUC__)
#pragma GCC visibility push(default)
#endif

#define FSIMG_OPTIONS_VERSION 1u
#define FSIMG_IO_READ 0x01u
#define FSIMG_IO_WRITE 0x02u
#define FSIMG_IO_DURABLE 0x04u

typedef struct fsimg_ctx fsimg_ctx_t;
typedef struct fsimg_io fsimg_io_t;
typedef struct fsimg_writer fsimg_writer_t;
typedef struct fsimg_plan fsimg_plan_t;
typedef struct fsimg_reader fsimg_reader_t;
typedef struct fsimg_image fsimg_image_t;
typedef struct fsimg_layer_options fsimg_layer_options_t;
typedef struct fsimg_entry fsimg_entry_t;

typedef enum fsimg_status {
	FSIMG_OK = 0,
	FSIMG_DONE = 1,
	FSIMG_EINVAL = -1,
	FSIMG_ESTATE = -2,
	FSIMG_EIO = -3,
	FSIMG_EFORMAT = -4,
	FSIMG_ECORRUPT = -5,
	FSIMG_EUNSUPPORTED = -6,
	FSIMG_ERANGE = -7,
	FSIMG_ELIMIT = -8,
	FSIMG_ENOMEM = -9,
	FSIMG_ECANCELLED = -10,
	FSIMG_ESOURCE_CHANGED = -11,
	FSIMG_EEXISTS = -12,
	FSIMG_EDURABILITY = -13,
	FSIMG_EPARTIAL = -14
} fsimg_status_t;

typedef enum fsimg_operation {
	FSIMG_OP_NONE,
	FSIMG_OP_CONTEXT,
	FSIMG_OP_ALLOCATE,
	FSIMG_OP_IO,
	FSIMG_OP_PUBLISH,
	FSIMG_OP_METADATA,
	FSIMG_OP_SOURCE,
	FSIMG_OP_CATALOG,
	FSIMG_OP_WRITER,
	FSIMG_OP_READER,
	FSIMG_OP_VERIFY,
	FSIMG_OP_EXTRACT,
	FSIMG_OP_IMAGE
} fsimg_operation_t;

typedef enum fsimg_resource {
	FSIMG_RESOURCE_NONE,
	FSIMG_RESOURCE_MEMORY,
	FSIMG_RESOURCE_SCRATCH,
	FSIMG_RESOURCE_DESCRIPTORS,
	FSIMG_RESOURCE_ENTRIES,
	FSIMG_RESOURCE_OUTPUT,
	FSIMG_RESOURCE_WORK,
	FSIMG_RESOURCE_DEPTH,
	FSIMG_RESOURCE_PATH,
	FSIMG_RESOURCE_SPOOL
} fsimg_resource_t;

typedef enum fsimg_output_state {
	FSIMG_OUTPUT_ABSENT,
	FSIMG_OUTPUT_INCOMPLETE,
	FSIMG_OUTPUT_PUBLISHED,
	FSIMG_OUTPUT_UNCERTAIN
} fsimg_output_state_t;

typedef struct fsimg_error {
	fsimg_status_t	 status;
	int		 os_error;
	/* Nonzero when disposable output could not be removed; path identifies it. */
	int		 cleanup_error;
	fsimg_operation_t operation;
	fsimg_resource_t resource;
	fsimg_output_state_t output_state;
	uint64_t	 offset;
	uint64_t	 limit;
	uint64_t	 observed;
	bool		 offset_valid;
	bool		 path_truncated;
	bool		 message_truncated;
	/*
	 * The registered name of the layer, codec or filesystem the failure
	 * belongs to, such as "dmg" or "zlib", NUL-terminated and empty for
	 * none: an image layer failing on open, verification or a read
	 * through it, a layer a resolved stack or plan refuses, or a codec
	 * that fails decoding, whose name may equal a compression's. Every
	 * registered name fits. path never attributes a failure to a layer:
	 * caller text that spells a layer's name, such as a stack token,
	 * stays in path.
	 */
	char		 layer[16];
	char		 path[256];
	char		 message[256];
} fsimg_error_t;

typedef struct fsimg_progress {
	uint64_t	 entries;
	uint64_t	 bytes;
	uint64_t	 work;
	const char	*phase;
} fsimg_progress_t;

typedef void (*fsimg_progress_fn_t)(void *, const fsimg_progress_t *);
typedef bool (*fsimg_cancel_fn_t)(void *);
/* path is borrowed for this callback; fields is a FSIMG_META_* mask. path
 * is rendered, never truncated: every backslash is written "\\", so it
 * holds "\\" where fsimg_entry_t.path holds "\". Error paths are rendered
 * the same way, and in a name a reader omits, every byte outside 0x20 to
 * 0x7e is written "\xNN" in lowercase hex. Under FSIMG_EXTRACT_SALVAGE the
 * mask can instead be one FSIMG_LOSS_* kind, never combined with a
 * FSIMG_META_* field; the extraction reports its first FSIMG_LOSS_EXAMPLES
 * such losses this way and counts them all in salvage_losses.
 */
typedef void (*fsimg_loss_fn_t)(void *, const char *, uint32_t);
/* entry is borrowed for this callback, its path the entry's own unrendered
 * image path. The writer calls it as planning admits each entry to the
 * catalog, in image order, so the calls equal the plan's entries; the
 * extractor calls it once each entry is created, copied or skipped, so the
 * calls equal the result's entries plus skipped_entries. Neither reports
 * the implicit root or an omitted entry, and the extractor not an entry
 * whose extraction fails; a planning failure after an entry's admission,
 * one naming it included, does not retract its call. It observes only: it
 * cannot fail or cancel the operation.
 */
typedef void (*fsimg_entry_fn_t)(void *, const fsimg_entry_t *);

typedef struct fsimg_options {
	size_t		 size;
	uint32_t	 version;
	uint32_t	 flags;
	uint64_t	 memory_bytes;
	uint64_t	 scratch_bytes;
	/* The logical bytes of every live spool, holding a stream or a
	 * decompressed input; default 64 GiB.
	 */
	uint64_t	 spool_bytes;
	uint64_t	 max_entries;
	uint64_t	 max_output_bytes;
	uint64_t	 max_work;
	uint32_t	 max_depth;
	uint32_t	 max_path_bytes;
	uint32_t	 max_open_files;
	int		 scratch_directory_fd;
	fsimg_progress_fn_t progress;
	void		*progress_argument;
	fsimg_cancel_fn_t cancelled;
	void		*cancel_argument;
	fsimg_loss_fn_t	 loss;
	void		*loss_argument;
	fsimg_entry_fn_t entry;
	void		*entry_argument;
	uint64_t	 reserved[4];
} fsimg_options_t;

typedef struct fsimg_stats {
	uint64_t	 memory_bytes;
	uint64_t	 memory_peak;
	uint64_t	 scratch_bytes;
	uint64_t	 scratch_peak;
	uint64_t	 descriptors;
	uint64_t	 descriptors_peak;
	uint64_t	 read_bytes;
	uint64_t	 written_bytes;
	uint64_t	 io_calls;
	/* Sampled allocated scratch blocks, distinct from logical scratch bytes. */
	uint64_t	 scratch_physical_bytes;
	uint64_t	 scratch_physical_peak;
	uint64_t	 metadata_losses;
	/* Entries of unsupported kinds safe extraction skipped under
	 * FSIMG_EXTRACT_SKIP_UNSUPPORTED.
	 */
	uint64_t	 skipped_entries;
	/* Every loss salvage extraction noticed; damage it did not notice and
	 * entries below a skipped listing are not counted.
	 */
	uint64_t	 salvage_losses;
	/* Logical spool bytes reserved, and the allocated blocks sampled once
	 * a spool is filled, which holes for zero input keep below them.
	 */
	uint64_t	 spool_bytes;
	uint64_t	 spool_peak;
	uint64_t	 spool_physical_bytes;
	/* Subtree roots a reader passed without delivering, their names
	 * outside the format's name profile; a child below one is not counted.
	 */
	uint64_t	 omitted_entries;
} fsimg_stats_t;

/* Options and callback tables must have exactly this size and version.
 * Zero limits select defaults. Contexts are serial; callbacks cannot re-enter.
 * The context duplicates scratch_directory_fd; -1 disables scratch.
 * Supply a scratch directory protected from untrusted writers. Scratch holds
 * private disposable metadata and does not promise secure erasure; a host
 * scan never imports it, nor anything in it, from a tree it lies inside.
 * Child handles must be freed before their context. Destructors accept NULL.
 */
void fsimg_options_init(fsimg_options_t *);
fsimg_status_t fsimg_ctx_new(const fsimg_options_t *, fsimg_ctx_t **,
    fsimg_error_t *);
void fsimg_ctx_free(fsimg_ctx_t *);
fsimg_status_t fsimg_ctx_get_stats(fsimg_ctx_t *, fsimg_stats_t *,
    fsimg_error_t *);
const char *fsimg_status_string(fsimg_status_t);

typedef fsimg_status_t (*fsimg_read_at_fn_t)(void *, uint64_t, void *,
    size_t, size_t *, fsimg_error_t *);
typedef fsimg_status_t (*fsimg_write_at_fn_t)(void *, uint64_t, const void *,
    size_t, size_t *, fsimg_error_t *);
typedef fsimg_status_t (*fsimg_get_size_fn_t)(void *, uint64_t *,
    fsimg_error_t *);
typedef fsimg_status_t (*fsimg_resize_fn_t)(void *, uint64_t, fsimg_error_t *);
typedef fsimg_status_t (*fsimg_flush_fn_t)(void *, fsimg_error_t *);
typedef fsimg_status_t (*fsimg_zero_fn_t)(void *, uint64_t, uint64_t,
    fsimg_error_t *);
/* The next range at or after offset, below the object's declared length,
 * that reads as zero: offset <= *start <= *end <= length, and an empty
 * answer (*start == *end) says no zero range begins before *start. Each
 * answer makes progress: *start < *end, *start > offset, or
 * *start == *end == length. The library checks the shape and relies on
 * the contents, encoding a reported range as zeros without reading it.
 */
typedef fsimg_status_t (*fsimg_next_zero_fn_t)(void *, uint64_t, uint64_t,
    uint64_t *, uint64_t *, fsimg_error_t *);

typedef struct fsimg_io_ops {
	size_t		 size;
	uint32_t	 version;
	unsigned	 flags;
	size_t		 max_transfer;
	fsimg_read_at_fn_t read_at;
	fsimg_write_at_fn_t write_at;
	fsimg_get_size_fn_t get_size;
	fsimg_resize_fn_t resize;
	fsimg_flush_fn_t	 flush;
	fsimg_zero_fn_t	 zero_range;
	fsimg_next_zero_fn_t next_zero_range;
	uint64_t	 reserved[4];
} fsimg_io_ops_t;

/* Tables are copied; their argument and buffers remain caller-owned.
 * Callback transfers may be short, including progress on failure, but must
 * never exceed the request. EINTR with confirmed progress is retried only
 * after advancing. Other errors are terminal. Zero-length requests do no I/O.
 * At most 1024 consecutive interruptions without progress are retried;
 * cancellation is checked between retries, including flush retries.
 * FD adapters duplicate regular-file FDs and read-only finite disk device
 * FDs, preserving shared flags/position. Devices discover geometry at
 * construction, translate byte reads through a charged sector buffer, and
 * offer no writes, resize, flush or hole knowledge. The caller keeps media
 * stable and output/scratch physically disjoint, including mounted aliases.
 * Read-only authority requires O_RDONLY. Keep shared flags and storage stable.
 * A slice borrows its parent, has fixed length, and cannot resize its parent.
 * Raw writes can leave partial output. No-flush sinks give logical completion;
 * durable completion requires FSIMG_IO_DURABLE plus a flush callback.
 * next_zero_range is optional, requires read_at and spares reads only; a
 * read-only regular-file object instead answers from the host's hole report
 * after syncing the file once, never for the chunk holding its last byte,
 * and reads in full when the sync fails. Its queries seek the file offset
 * the descriptor shares with the caller's and restore it before
 * returning, so nothing else may use that offset while an operation reads
 * the object. A writable descriptor object answers nothing. Zeroing never
 * consults either answer.
 */
void fsimg_io_ops_init(fsimg_io_ops_t *);
fsimg_status_t fsimg_io_from_fd(fsimg_ctx_t *, int, unsigned, fsimg_io_t **,
    fsimg_error_t *);
fsimg_status_t fsimg_io_from_callbacks(fsimg_ctx_t *, const fsimg_io_ops_t *,
    void *, fsimg_io_t **, fsimg_error_t *);
fsimg_status_t fsimg_io_slice(fsimg_io_t *, uint64_t, uint64_t, fsimg_io_t **,
    fsimg_error_t *);
void fsimg_io_free(fsimg_io_t *);
fsimg_status_t fsimg_io_get_size(fsimg_io_t *, uint64_t *, fsimg_error_t *);
fsimg_status_t fsimg_io_read_at(fsimg_io_t *, uint64_t, void *, size_t,
    size_t *, fsimg_error_t *);
fsimg_status_t fsimg_io_write_at(fsimg_io_t *, uint64_t, const void *, size_t,
    size_t *, fsimg_error_t *);
fsimg_status_t fsimg_io_read_exact(fsimg_io_t *, uint64_t, void *, size_t,
    size_t *, fsimg_error_t *);
fsimg_status_t fsimg_io_write_exact(fsimg_io_t *, uint64_t, const void *,
    size_t, size_t *, fsimg_error_t *);
fsimg_status_t fsimg_io_resize(fsimg_io_t *, uint64_t, fsimg_error_t *);
fsimg_status_t fsimg_io_zero_range(fsimg_io_t *, uint64_t, uint64_t,
    fsimg_error_t *);
fsimg_status_t fsimg_io_flush(fsimg_io_t *, bool, fsimg_error_t *);

#define FSIMG_META_CREATED 0x01u
#define FSIMG_META_MODIFIED 0x02u
#define FSIMG_META_ACCESSED 0x04u
#define FSIMG_META_ATTRIBUTES 0x08u
#define FSIMG_META_CHANGED 0x10u
#define FSIMG_META_OWNER 0x20u
#define FSIMG_META_MODE 0x40u
#define FSIMG_META_DEVICE 0x80u
/* The entry has stored data the entry model does not carry, such as an HFS
 * Plus resource fork or extended attributes. The bit governs no value and no
 * format's metadata_fields lists it; since nothing restores or stores that
 * data, extraction and writing report it as a loss of the entry's.
 */
#define FSIMG_META_EXTRA_DATA 0x100u

/* What a salvage extraction lost, in the loss callback's mask: the child
 * listing of the directory at path, the root's being "/"; the entry at path,
 * which is not delivered; the file at path, created shortened as its name with
 * ".partial" appended; the damaged file at path, skipped with no output because
 * no byte of it is recoverable or its suffixed name or path exceeds its limit; or
 * the file or directory at path, skipped with any children because its output
 * name is taken.
 */
#define FSIMG_LOSS_DIRECTORY 0x10000u
#define FSIMG_LOSS_ENTRY 0x20000u
#define FSIMG_LOSS_SHORTENED 0x40000u
#define FSIMG_LOSS_SKIPPED 0x80000u
#define FSIMG_LOSS_COLLISION 0x100000u
#define FSIMG_LOSS_EXAMPLES 32u
#define FSIMG_ATTR_READONLY 0x01u
#define FSIMG_ATTR_HIDDEN 0x02u
#define FSIMG_ATTR_SYSTEM 0x04u
#define FSIMG_ATTR_ARCHIVE 0x08u

/* Kinds are distinct bits so a capability record lists a set as a mask.
 * A symbolic link's size is its target length, 1 through 1024 bytes and
 * within the format's max_link_target_bytes, and its content is the target
 * without a terminator; fsimg never resolves it.
 * Directory, FIFO, device and socket sizes are zero and they have no
 * content. Character devices, block devices and sockets are read-only:
 * readers report them, and a writer never receives one.
 */
typedef enum fsimg_entry_kind {
	FSIMG_ENTRY_FILE = 1,
	FSIMG_ENTRY_DIRECTORY = 2,
	FSIMG_ENTRY_SYMLINK = 4,
	FSIMG_ENTRY_FIFO = 8,
	FSIMG_ENTRY_CHAR_DEVICE = 16,
	FSIMG_ENTRY_BLOCK_DEVICE = 32,
	FSIMG_ENTRY_SOCKET = 64
} fsimg_entry_kind_t;

typedef enum fsimg_time_basis {
	FSIMG_TIME_UTC = 1,
	FSIMG_TIME_OFFSET = 2,
	FSIMG_TIME_WALL = 3,
	/* Volume information only; inspect each individual timestamp. */
	FSIMG_TIME_PER_TIMESTAMP = 4
} fsimg_time_basis_t;

/* UTC and OFFSET seconds denote Unix-epoch UTC instants. OFFSET also retains
 * the original minutes east of UTC, strictly within a day. WALL encodes
 * calendar fields as if UTC without asserting a timezone. UTC/WALL require
 * offset zero.
 * Nanoseconds are below 1e9. Positive precision_ns states representation
 * precision, not clock accuracy. An absent timestamp has no meaning.
 */
typedef struct fsimg_timestamp {
	int64_t		 seconds;
	uint64_t	 precision_ns;
	uint32_t	 nanoseconds;
	fsimg_time_basis_t basis;
	int32_t		 offset_minutes;
} fsimg_timestamp_t;

/* Required is a subset of valid. Unknown bits are rejected. The common
 * catalog preserves every valid field it accepts; format planning checks
 * fidelity. OWNER governs uid and gid; MODE governs the permission bits
 * 07777, never file-type bits; CHANGED is the inode change time. DEVICE
 * governs the stored device number of a character or block device, decoded
 * per format, and is valid on no other kind; the catalog, which holds
 * neither kind, refuses it.
 */
typedef struct fsimg_metadata {
	uint32_t	 valid;
	uint32_t	 required;
	uint32_t	 attributes;
	uint32_t	 uid;
	uint32_t	 gid;
	uint32_t	 mode;
	uint32_t	 dev_major;
	uint32_t	 dev_minor;
	fsimg_timestamp_t created;
	fsimg_timestamp_t modified;
	fsimg_timestamp_t accessed;
	fsimg_timestamp_t changed;
} fsimg_metadata_t;

struct fsimg_entry {
	const char	*path;
	fsimg_entry_kind_t kind;
	uint64_t	 size;
	fsimg_metadata_t metadata;
};

typedef enum fsimg_source_kind {
	FSIMG_SOURCE_ZERO = 1,
	FSIMG_SOURCE_PROVIDER = 2
} fsimg_source_kind_t;

typedef struct fsimg_source {
	fsimg_source_kind_t kind;
	uint64_t	 id;
} fsimg_source_t;

typedef enum fsimg_range_kind {
	FSIMG_RANGE_DATA = 1,
	FSIMG_RANGE_ZERO = 2
} fsimg_range_kind_t;

typedef struct fsimg_range {
	uint64_t	 offset;
	uint64_t	 length;
	fsimg_range_kind_t kind;
} fsimg_range_t;

typedef fsimg_status_t (*fsimg_source_validate_fn_t)(void *, uint64_t,
    fsimg_error_t *);
typedef fsimg_status_t (*fsimg_source_read_fn_t)(void *, uint64_t, uint64_t,
    void *, size_t, size_t *, fsimg_error_t *);
typedef fsimg_status_t (*fsimg_source_range_fn_t)(void *, uint64_t, uint64_t,
    fsimg_range_t *, fsimg_error_t *);

typedef struct fsimg_source_ops {
	size_t		 size;
	uint32_t	 version;
	uint32_t	 flags;
	size_t		 max_transfer;
	fsimg_source_validate_fn_t validate;
	fsimg_source_read_fn_t read_at;
	fsimg_source_range_fn_t next_range;
	uint64_t	 reserved[4];
} fsimg_source_ops_t;

/* One provider is registered once, before its entries. Its table is copied;
 * its argument/content remain borrowed until writer destruction. No callback
 * retains buffers or re-enters the active context. Reads follow the byte-I/O
 * partial-progress/EINTR rules. Opaque source/sink storage must be disjoint.
 * add copies path/metadata. Directories and FIFOs require size zero and a
 * NULL source; files require an explicit zero or provider source, and a
 * symbolic link requires a provider source whose bytes are its target. Host
 * trees record symbolic links without following them, reject
 * special files, and check identity/size/change metadata on reopening.
 * These checks detect ordinary mutation; hostile writers require a snapshot.
 * Provider ranges start at the requested offset, have positive in-bounds
 * length, and use DATA or ZERO. EOF is handled without invoking the callback.
 * Common collection is private; public writer construction and planning
 * select an accepted format driver.
 */
void fsimg_source_ops_init(fsimg_source_ops_t *);

typedef enum fsimg_validation_scope {
	FSIMG_VALIDATION_HEADER = 1,
	FSIMG_VALIDATION_STRUCTURAL,
	FSIMG_VALIDATION_PAYLOAD
} fsimg_validation_scope_t;

/* The layers around a volume. A stack has three slots in fixed order,
 * indexed by the layer kind that fills them; compression wraps the whole
 * file and is not a slot.
 */
typedef enum fsimg_layer_kind {
	FSIMG_LAYER_FILESYSTEM = 0,
	FSIMG_LAYER_SCHEME = 1,
	FSIMG_LAYER_CONTAINER = 2,
	FSIMG_LAYER_COMPRESSION = 3
} fsimg_layer_kind_t;

#define FSIMG_STACK_SLOTS 3

/* An unspecified slot is detected on read and empty on create; an empty
 * slot is forced empty; a named slot is forced to its layer.
 */
typedef enum fsimg_slot_state {
	FSIMG_SLOT_UNSPECIFIED = 0,
	FSIMG_SLOT_EMPTY = 1,
	FSIMG_SLOT_NAMED = 2
} fsimg_slot_state_t;

typedef struct fsimg_stack_slot {
	fsimg_slot_state_t state;
	char		 name[16];	/* NUL-terminated; empty unless NAMED */
} fsimg_stack_slot_t;

/* A zeroed stack leaves every slot to detection. */
typedef struct fsimg_stack {
	fsimg_stack_slot_t slots[FSIMG_STACK_SLOTS];
} fsimg_stack_t;

/* One registered scheme, container or compression. capabilities holds the
 * FSIMG_CAP_* operations this build implements; suffix is the file suffix
 * naming a container or compression, empty for a scheme. settings lists
 * the keys the layer stores, comma-separated and unqualified ("type,name"),
 * empty for none. codecs lists the chunk encodings a container reads
 * ("raw,zero,zlib,bzip2"), and codec_version names the library a layer's codecs
 * depend on with its version ("zlib 1.3.1"), both empty for none:
 * compressed bytes are reproducible only for one zlib. carries names the
 * filesystem a container packages for a loader ("ifs"), empty for a
 * disk-image format. The settings include the file settings, which unwrap
 * also takes as section names.
 */
typedef struct fsimg_layer_info {
	char		 name[16];
	char		 suffix[8];
	char		 carries[16];
	char		 settings[160];
	char		 codecs[32];
	char		 codec_version[32];
	fsimg_layer_kind_t kind;
	unsigned	 capabilities;
} fsimg_layer_info_t;

/* Typed layer settings, one field per key of a layer, zero (empty) for its
 * default. A field of a layer the stack does not name must hold its
 * default, and so must every field reading does not use: on read only
 * gpt_sector_bytes, which requires gpt in the forced stack.
 *
 * gpt_sector_bytes is the GPT LBA size, 512 or 4096: zero detects it on
 * read and selects 512 on write. gpt_disk_bytes and mbr_disk_bytes fix the
 * disk length, a multiple of the scheme's sector; zero derives it from the
 * volume. gpt_type is a type-table name or GUID text and mbr_type a name or
 * "0x" and two hex digits; empty selects the type named after the
 * filesystem. gpt_name is UTF-8 of at most 36 UTF-16 units; empty selects
 * the type's conventional name. The GUIDs are in textual (RFC 4122) byte
 * order; all zero leaves the identifier unset, and so does a clear
 * mbr_id_set. An unset identifier is derived from the epoch in reproducible
 * mode and is otherwise FSIMG_EINVAL naming its key. mbr_active marks the
 * partition active (status 0x80).
 *
 * The container settings: dmg_compress stores data chunks as zlib (UDZO)
 * or raw; dmg_level is the zlib level, 1 to 9, zero selecting 6;
 * dmg_chunk_bytes is the chunk size, a multiple of 512 up to 16 MiB, zero
 * selecting 1 MiB. vhd_align_bytes is the disk-length granularity, a power
 * of two from 512 to 1 GiB, zero selecting 512. simg_block_bytes is the
 * block size, a power of two from 1 KiB to 1 MiB, zero selecting 4096, and
 * simg_crc appends a CRC32 chunk. dmg_uuid (the segment ID) and vhd_uuid
 * are identifiers like the GUIDs above.
 *
 * The QNX boot image (ifsboot) settings are the startup header's fields
 * that no derivation gives, each required on write and stored verbatim:
 * ifsboot_machine, a value of the profile's machine table; ifsboot_virtual,
 * the virtual-addressing bit; and the five target addresses. Each takes
 * effect only with its _set flag, and a value without its flag is
 * FSIMG_EINVAL, as for mbr_id. ifsboot_compress stores the body as LZO1X
 * chunks or raw. Its startup code and boot prefix are file settings,
 * supplied in fsimg_layer_inputs_t.
 *
 * The compression settings, each used only by the compression the write
 * options name. gzip_level is the DEFLATE level, 1 to 9, zero selecting 6.
 * zstd_level is the zstd level, 1 to 19, zero selecting 3. xz_level is
 * the xz(1) preset, 0 to 9, which fsimg_layer_options_init() sets to 6,
 * since zero is a preset, so a zero-filled structure is not the defaults:
 * the options check refuses its xz_level of 0 as a setting of a layer the
 * stack does not contain; xz_check the integrity check of each block,
 * CRC64 by default. An encoder's memory is its level's, up to
 * 674 MiB at xz preset 9, charged to the context's memory budget.
 */
typedef enum fsimg_dmg_compression {
	FSIMG_DMG_ZLIB = 0,
	FSIMG_DMG_NONE = 1
} fsimg_dmg_compression_t;

typedef enum fsimg_xz_check {
	FSIMG_XZ_CRC64 = 0,
	FSIMG_XZ_CRC32 = 1,
	FSIMG_XZ_SHA256 = 2
} fsimg_xz_check_t;

typedef enum fsimg_ifsboot_compression {
	FSIMG_IFSBOOT_LZO = 0,
	FSIMG_IFSBOOT_NONE = 1
} fsimg_ifsboot_compression_t;

struct fsimg_layer_options {
	uint32_t	 gpt_sector_bytes;
	uint64_t	 gpt_disk_bytes;
	uint64_t	 mbr_disk_bytes;
	char		 gpt_type[40];
	char		 gpt_name[112];
	char		 mbr_type[16];
	unsigned char	 gpt_disk_guid[16];
	unsigned char	 gpt_guid[16];
	uint32_t	 mbr_id;
	bool		 mbr_id_set;
	bool		 mbr_active;
	fsimg_dmg_compression_t dmg_compress;
	uint32_t	 dmg_level;
	uint32_t	 dmg_chunk_bytes;
	unsigned char	 dmg_uuid[16];
	uint32_t	 vhd_align_bytes;
	unsigned char	 vhd_uuid[16];
	uint32_t	 simg_block_bytes;
	bool		 simg_crc;
	uint32_t	 gzip_level;
	fsimg_ifsboot_compression_t ifsboot_compress;
	uint32_t	 ifsboot_machine;
	uint32_t	 ifsboot_startup_vaddr;
	uint32_t	 ifsboot_paddr_bias;
	uint32_t	 ifsboot_image_paddr;
	uint32_t	 ifsboot_ram_paddr;
	uint32_t	 ifsboot_imagefs_paddr;
	bool		 ifsboot_virtual;
	bool		 ifsboot_machine_set;
	bool		 ifsboot_virtual_set;
	bool		 ifsboot_startup_vaddr_set;
	bool		 ifsboot_paddr_bias_set;
	bool		 ifsboot_image_paddr_set;
	bool		 ifsboot_ram_paddr_set;
	bool		 ifsboot_imagefs_paddr_set;
	uint32_t	 xz_level;
	fsimg_xz_check_t xz_check;
	uint32_t	 zstd_level;
	uint32_t	 reserved[5];
};

/* File settings (specs/design-layers.md#file-settings-and-sections): the
 * byte strings a container stores beside the disk, each a read-only I/O
 * object the caller lends, NULL for the setting's absence. A file setting
 * is creation-only, and one of a layer the stack does not name must be
 * NULL. ifsboot_startup is the linked startup code that follows the
 * startup header, and ifsboot_prefix the raw boot prefix before it. Each
 * object stays valid, read-only and unchanged from writer construction
 * until fsimg_writer_output() returns, or for the call of a wrap; a host
 * file is checked for change as a writer's source is.
 */
typedef struct fsimg_layer_inputs {
	fsimg_io_t	*ifsboot_startup;
	fsimg_io_t	*ifsboot_prefix;
} fsimg_layer_inputs_t;

/* FSIMG_IMAGE_ASSUME_IDENTITY: the caller vouches for the identity of
 * every layer it names, each slot the stack names and the compression
 * option, which requires at least one of them; detected layers are
 * unaffected. A named layer whose identity checks fail is then read as
 * that layer instead of failing with FSIMG_EFORMAT. Validation (geometry,
 * bounds, structures, checksums) is never skipped, and a format without a
 * separable identity check reads exactly as without the flag. Identity is
 * waived only at the forced layer's own probe and open, and never during
 * detection. A stack that names a filesystem must fix the volume's
 * location: fsimg_image_select() with FSIMG_SELECT_AUTOMATIC returns
 * FSIMG_EINVAL unless the scheme slot is empty, forced so or emptied by a
 * container carrying the filesystem; the filesystem itself is opened by a
 * reader with FSIMG_READ_ASSUME_IDENTITY.
 * fsimg_image_verify() on an image a named layer's failed identity check
 * was waived for fails with FSIMG_ECORRUPT once the scheme is detected,
 * before any verification pass, naming the layer and the check. No other
 * flag is defined; flags must hold no other bit.
 *
 * compression forces the input's compression, as -z does: a registered
 * compression's name, NUL-terminated, whose probe alone runs at the
 * compression step and must claim the input; empty detects it.
 *
 * spool_fd is the spool, an exclusively created, empty, read/write regular
 * file without O_APPEND that the caller has unlinked, or -1 for none, the
 * caller keeping no other descriptor or mapping of it and never writing
 * it, since fsimg reads back as zero what it never wrote there; the
 * value fsimg_image_options_init() sets. Options whose size
 * fsimg_image_options_init() did not set are refused before spool_fd is
 * examined, so zero-filled options never hand over descriptor 0. Once the
 * options' size and version are valid spool_fd is adopted on every
 * outcome; open() keeps it only when the input is compressed or its
 * container decodes into it, as hbcifs does, and otherwise closes it, and
 * open_stream() requires it.
 */
#define FSIMG_IMAGE_ASSUME_IDENTITY 0x01u

typedef struct fsimg_image_options {
	size_t		 size;
	uint32_t	 version;
	uint32_t	 flags;
	fsimg_stack_t	 stack;		/* The forced slots */
	fsimg_layer_options_t layers;
	char		 compression[16];
	int		 spool_fd;
	uint64_t	 reserved[4];
} fsimg_image_options_t;

/* One named value a driver or a container reports, such as a count
 * collected while opening or a header field: an ASCII name of at most 23
 * bytes and its terminator.
 */
typedef struct fsimg_volume_detail {
	char		 name[24];
	uint64_t	 value;
} fsimg_volume_detail_t;

/* One named header text a driver reports: an ASCII name of at most 23
 * bytes and a value of validated UTF-8 of at most 192 bytes, each with its
 * terminator. A value never holds a control character.
 */
typedef struct fsimg_volume_text {
	char		 name[24];
	char		 value[193];
} fsimg_volume_text_t;

#define FSIMG_IMAGE_DETAILS_MAX 24u

/* stack is the canonical text of the layers found: the container and the
 * scheme when detected or forced, and the filesystem when forced or once
 * select() has identified the selected volume. container names the
 * container the disk was peeled from, empty for none; codecs lists the
 * chunk encodings its index holds ("raw,zero,zlib"), chunk_count its
 * chunks (one for a fixed VHD, whose disk is one raw run), and
 * container_guid the VHD unique identifier or DMG segment ID, all zero
 * when it has none. compression names the compression decoded into the
 * spool, empty for none. file_bytes is the length of the file the layers
 * were peeled from: the input, or the spool holding a stream or a
 * decompressed input; a plan reports its planned disk as the file.
 * disk_bytes is the disk the container yields, or file_bytes without one.
 * GUIDs are in textual (RFC 4122) byte order.
 * hybrid_scheme names the scheme whose table detection also found on a
 * disk it read as a bare volume because the volume's format reserves its
 * leading system area for such tables, as an isohybrid ISO 9660 image
 * does; forcing that scheme reads the partitions. It is empty otherwise.
 * selected is the slot of the last partition select() returned, zero for
 * none. The scope is the validation the tables received. details holds the
 * container's header fields in the order its profile documents, such as
 * hbcifs's decoded and payload lengths and its unidentified words, or a
 * QNX boot image's startup-header fields and chunk statistics;
 * detail_count of them are filled and the rest are zero. missing_bytes is
 * how far the table's declared disk reaches past the end of the disk, zero
 * for a whole disk; a GPT disk reports it only when its backup table is lost.
 */
typedef struct fsimg_image_info {
	char		 stack[64];
	char		 compression[16];
	char		 container[16];
	char		 codecs[32];
	char		 scheme[16];
	char		 hybrid_scheme[16];
	unsigned char	 container_guid[16];
	unsigned char	 disk_guid[16];
	uint64_t	 chunk_count;
	uint64_t	 file_bytes;
	uint64_t	 disk_bytes;
	uint32_t	 sector_bytes;	/* Zero without a scheme */
	uint32_t	 partition_count; /* Table slots, used or not */
	uint32_t	 selected;
	uint32_t	 mbr_disk_id;
	fsimg_validation_scope_t scope;
	uint32_t	 detail_count;
	fsimg_volume_detail_t details[FSIMG_IMAGE_DETAILS_MAX];
	uint64_t	 missing_bytes;
} fsimg_image_info_t;

/* What the filesystem probes say about a partition's first bytes. */
typedef enum fsimg_claim {
	FSIMG_CLAIM_NONE = 0,
	FSIMG_CLAIM_FORMAT = 1,		/* format names the filesystem */
	FSIMG_CLAIM_UNSUPPORTED = 2,
	FSIMG_CLAIM_CORRUPT = 3,
	FSIMG_CLAIM_AMBIGUOUS = 4
} fsimg_claim_t;

/* One table slot, numbered from 1 as sgdisk and /dev/sda1 count. type is
 * the type table's name, or empty for a type the table lacks. A GPT entry
 * fills type_guid, guid and name (UTF-8; an unpaired surrogate reads as
 * U+FFFD); an MBR entry fills mbr_type and active; an APM entry fills apm_type
 * and name, as printable ASCII with each other byte replaced by '?'. An unused
 * slot, which includes an APM free or void entry, has only index set; its claim
 * is NONE, as it is for a used slot that cannot be a volume, an MBR extended
 * partition or APM's map, driver or patch entry. length is what the disk holds, and missing_bytes the rest of the declared length; a partition starting at or
 * past the end of a truncated disk has a length of zero, no claim and cannot
 * be selected.
 */
typedef struct fsimg_partition_info {
	char		 type[16];
	char		 format[16];
	char		 name[112];
	char		 apm_type[33];
	unsigned char	 type_guid[16];
	unsigned char	 guid[16];
	uint64_t	 offset;	/* Disk offset in bytes */
	uint64_t	 length;
	uint64_t	 missing_bytes;
	uint32_t	 index;
	uint32_t	 mbr_type;
	fsimg_claim_t	 claim;
	bool		 used;
	bool		 active;
} fsimg_partition_info_t;

typedef enum fsimg_selector_kind {
	FSIMG_SELECT_AUTOMATIC = 0,
	FSIMG_SELECT_INDEX,
	FSIMG_SELECT_NAME,
	FSIMG_SELECT_TYPE,
	FSIMG_SELECT_RANGE,
	FSIMG_SELECT_DISK,
	FSIMG_SELECT_SECTION
} fsimg_selector_kind_t;

/* index for INDEX; text for NAME (UTF-8) and TYPE (a type-table name, GUID
 * text, "0x" and two hex digits, or an APM type beginning Apple_), borrowed
 * for the call; offset and length for RANGE, where a zero length extends to the end of the disk.
 * SECTION names in text one of the container's sections, the byte strings
 * it stores beside the disk under the unqualified name of the file setting
 * that supplies them ("prefix", "startup"); only unwrap accepts it.
 */
typedef struct fsimg_selector {
	fsimg_selector_kind_t kind;
	uint32_t	 index;
	const char	*text;
	uint64_t	 offset;
	uint64_t	 length;
} fsimg_selector_t;

/* container names the verified container and scheme the verified table,
 * each empty without one; partitions counts the used slots whose bounds
 * were checked. The scope is FSIMG_VALIDATION_PAYLOAD when a container's
 * chunks were decoded and checked under FSIMG_VERIFY_PAYLOAD. The
 * filesystem of a selected partition is verified separately, and no other
 * partition's contents. unverified names, comma-separated, what was not
 * checked: the check a compression's members lacked, qualified by its
 * name, such as "xz:check" for an xz stream written without one, and the
 * container's fields that no evidence gives a rule to check, such as
 * "0x14,0x1c" for hbcifs; complete is false exactly when it is not empty,
 * every other check having run and passed. A disk with missing_bytes in its
 * image information has no report: verifying it is FSIMG_ECORRUPT.
 */
typedef struct fsimg_layer_report {
	char		 compression[16];	/* Members checked at spool time */
	char		 container[16];
	char		 scheme[16];
	char		 unverified[32];
	uint32_t	 partitions;
	fsimg_validation_scope_t scope;
	bool		 complete;
} fsimg_layer_report_t;

#define FSIMG_WRITE_ALLOW_LOSS 0x01u
#define FSIMG_WRITE_REPRODUCIBLE 0x02u
#define FSIMG_WRITE_DURABLE 0x04u
/* Host trees also record uid, gid and permission bits as optional fields. */
#define FSIMG_WRITE_IMPORT_POSIX 0x08u
/* Automatic sizing chooses the geometry settings left open that give the
 * smallest volume, instead of the first legal candidate; FSIMG_EINVAL with
 * an exact volume_bytes or a fixed disk.
 */
#define FSIMG_WRITE_MINIMIZE 0x10u

/* The on-disk byte order of a format that offers both, such as QNX6. */
typedef enum fsimg_byte_order {
	FSIMG_BYTE_ORDER_LITTLE = 0,
	FSIMG_BYTE_ORDER_BIG = 1
} fsimg_byte_order_t;

/* The EROFS file compression: none, or LZ4 for each file it shrinks. */
typedef enum fsimg_erofs_compression {
	FSIMG_EROFS_COMPRESSION_NONE = 0,
	FSIMG_EROFS_COMPRESSION_LZ4 = 1
} fsimg_erofs_compression_t;

/* The EROFS metadata box: none, or the inodes in a box stored plain or
 * LZ4-compressed.
 */
typedef enum fsimg_erofs_metabox {
	FSIMG_EROFS_METABOX_NONE = 0,
	FSIMG_EROFS_METABOX_PLAIN = 1,
	FSIMG_EROFS_METABOX_LZ4 = 2
} fsimg_erofs_metabox_t;

/* One fixed file placement: the image file path, an absolute path of a
 * file in the image being written, never a host path, whose bytes begin
 * at offset bytes from the volume's start as one unbroken run.
 */
typedef struct fsimg_placement {
	const char	*path;		/* Absolute image path, copied */
	uint64_t	 offset;	/* Bytes from the volume start */
} fsimg_placement_t;

#define FSIMG_PLACEMENT_MAX 8u

typedef struct fsimg_write_options {
	size_t		 size;
	uint32_t	 version;
	uint32_t	 flags;
	uint64_t	 volume_bytes; /* Zero selects automatic sizing. */
	uint64_t	 min_free_bytes;
	int64_t		 epoch; /* Unix seconds; default 1980-01-01 UTC. */
	/* Copied; NULL selects the format default, such as NO NAME. A format
	 * whose capability record has no label capacity requires NULL.
	 */
	const char	*label;
	/* Zero selects the format's sector size: 512, or 1 for a
	 * byte-addressed format such as ImageFS.
	 */
	uint32_t	 sector_bytes;
	uint32_t	 allocation_unit_bytes; /* Zero selects automatically. */
	/* FSIMG_SETTING_ROOT_ENTRIES: the 32-byte entries of the FAT12/16 fixed
	 * root directory, rounded up to whole sectors, at most 65535; zero
	 * selects one holding the root's entries, at least 512 of them without
	 * FSIMG_WRITE_MINIMIZE.
	 */
	uint32_t	 fat_root_entries;
	uint32_t	 volume_serial; /* Default zero; used verbatim in all modes. */
	/* Format-specific settings: a format whose record lacks the matching
	 * FSIMG_SETTING_* bit requires the default.
	 */
	fsimg_byte_order_t byte_order; /* Default little. */
	uint32_t	 inode_capacity; /* Zero selects the format's default. */
	uint32_t	 reserve_percent; /* Default 3; at most 100. */
	/* Default zero; used verbatim in all modes, in textual byte order. */
	unsigned char	 volume_uuid[16];
	/* FSIMG_SETTING_MOUNTPOINT: the stored mount path, copied; NULL selects
	 * the format's default, and "" stores an empty one.
	 */
	const char	*mountpoint;
	/* FSIMG_SETTING_ISO_LEVEL: the ISO 9660 interchange level, 1, 2 or 3;
	 * zero selects 3.
	 */
	uint32_t	 iso_level;
	/* FSIMG_SETTING_ELTORITO: the El Torito boot images, each an absolute
	 * path of a file in the image being written, never a host path,
	 * copied; NULL for none. boot_load_sectors is the BIOS entry's count
	 * of 512-byte load sectors, at most 65535; zero selects 4.
	 */
	uint32_t	 boot_load_sectors;
	const char	*boot_bios;
	const char	*boot_efi;
	/* FSIMG_SETTING_PLACEMENT: placement_count files of the image being
	 * written, each stored as one contiguous run at its byte offset of
	 * the volume, at most FSIMG_PLACEMENT_MAX of them, with distinct paths
	 * and distinct offsets. The array and its paths are copied; a zero
	 * count, the default, leaves placements unread.
	 */
	const fsimg_placement_t *placements;
	uint32_t	 placement_count;
	/* FSIMG_SETTING_ISO_DESCRIPTOR: the primary descriptor's text and
	 * dates, mirrored in the Joliet descriptor. Each text is copied; NULL
	 * selects the default (FSIMG for the application, spaces elsewhere)
	 * and "" stores a field of spaces. The first four hold at most 64
	 * a-characters, the last three at most 18 file identifier
	 * characters. Each date is Unix seconds within year 1 through 9999,
	 * meaningful only behind its _set flag, since zero is an instant;
	 * an unset created or modified date is the volume's planning time,
	 * the epoch in reproducible mode, and an unset expires or effective
	 * date is absent.
	 */
	const char	*iso_volume_set;
	const char	*iso_publisher;
	const char	*iso_preparer;
	const char	*iso_application;
	const char	*iso_copyright;
	const char	*iso_abstract;
	const char	*iso_biblio;
	int64_t		 iso_created;
	int64_t		 iso_modified;
	int64_t		 iso_expires;
	int64_t		 iso_effective;
	bool		 iso_created_set;
	bool		 iso_modified_set;
	bool		 iso_expires_set;
	bool		 iso_effective_set;
	/* FSIMG_SETTING_EROFS: the EROFS layout. erofs_addressing is 32 or 48
	 * bits of block address, zero selecting 32; the defaults are no
	 * compression and no metadata box.
	 */
	fsimg_erofs_compression_t erofs_compression;
	uint32_t	 erofs_addressing;
	fsimg_erofs_metabox_t erofs_metabox;
	/* FSIMG_SETTING_UFS: the UFS geometry, with allocation_unit_bytes the
	 * fragment size. ufs_block_bytes is the block size, a power of two
	 * from 4096 to 65536 that spans 1, 2, 4 or 8 fragments;
	 * ufs_bytes_per_inode is the data bytes per inode, from the fragment
	 * size to 2^31 - 1. Zero selects the defaults: a block of eight
	 * fragments, at most 32768 and at least the fragment, and two
	 * fragments per inode.
	 */
	uint32_t	 ufs_block_bytes;
	uint32_t	 ufs_bytes_per_inode;
	/* FSIMG_SETTING_LITTLEFS: the largest littlefs file stored inside its
	 * directory's metadata instead of blocks of its own, at most 1022 bytes
	 * and an eighth of the block size, which allocation_unit_bytes states.
	 * Zero, the default, stores only empty files there.
	 */
	uint32_t	 littlefs_inline_bytes;
	/* FSIMG_SETTING_LITTLEFS: the minor number of the disk version, 0 for
	 * 2.0, the default, or 1 for 2.1, which littlefs releases before 2.6
	 * cannot mount.
	 */
	uint32_t	 littlefs_minor_version;
	/* FSIMG_SETTING_CASE_SENSITIVE: the volume's name comparison, the APFS
	 * volume personality; false, the default, compares names
	 * case-insensitively.
	 */
	bool		 case_sensitive;
	/* Borrowed for construction and copied; NULL selects every default. */
	const fsimg_layer_options_t *layers;
	/* The file settings: the record is copied at construction and its I/O
	 * objects are borrowed as fsimg_layer_inputs_t states; NULL for none.
	 */
	const fsimg_layer_inputs_t *inputs;
	/* The compression wrapping the whole output, as -z says: a registered
	 * compression's name, NUL-terminated, such as "gzip", whose layer
	 * settings then apply; empty for none, the default. A name the
	 * registry lacks is FSIMG_EINVAL naming it in error.path, and one
	 * this build cannot write FSIMG_EUNSUPPORTED naming it in error.layer.
	 */
	char		 compression[16];
	/* FSIMG_SETTING_LITTLEFS: the value, 0 or 0xff, of every byte a littlefs
	 * volume leaves unused: its free blocks and the end of each file's last
	 * block. Zero, the default, keeps the output sparse; 0xff is the erased
	 * state of flash.
	 */
	uint64_t	 littlefs_fill_byte;
	uint64_t	 reserved[3];
} fsimg_write_options_t;

typedef struct fsimg_plan_info {
	char		 format[16];
	uint64_t	 volume_bytes;
	uint64_t	 payload_bytes;
	uint64_t	 initialized_bytes; /* Format-initialized payload extent; excludes metadata. */
	uint64_t	 allocated_bytes;
	uint64_t	 metadata_bytes;
	uint64_t	 free_bytes;
	uint64_t	 entries;
	uint64_t	 metadata_losses; /* Number of affected fields. */
	uint64_t	 scratch_bytes; /* Observed context use at plan completion. */
	uint32_t	 sector_bytes;
	uint32_t	 allocation_unit_bytes;
	/* The volume's clusters or blocks, as an opened volume reports them. */
	uint64_t	 allocation_units;
	/* The inode capacity and the inodes left free of a format whose inode
	 * table bounds the files a native user can create (QNX6); zero for
	 * every other format.
	 */
	uint64_t	 inode_capacity;
	uint64_t	 free_inodes;
	/* The 32-byte entries of a fixed root directory (FAT12/16); zero for
	 * every other format, whose root grows as a cluster chain.
	 */
	uint64_t	 root_entries;
	unsigned	 required_io_flags;
	/* The image around the volume, reported as an opened image reports
	 * it, with every identifier the plan derived. image.disk_bytes is the
	 * disk, which equals volume_bytes without a scheme or container;
	 * image.scope is zero. With a scheme, partition is the volume's slot
	 * (image.selected): partition.offset is the volume offset and
	 * partition.length the partition's whole sectors, at least
	 * volume_bytes. Without one, partition is zero. With a container,
	 * image.container and image.container_guid name it and its identifier.
	 */
	fsimg_image_info_t image;
	fsimg_partition_info_t partition;
	/* output_bytes is the most bytes the output can take: exactly the disk
	 * without a container or compression, else the largest encoding of
	 * it, the container's and then gzip's, which always exceeds the disk
	 * since each adds its own metadata. A raw intermediate holds the disk
	 * while an encoded output or a stream is written, so the output
	 * budget is then image.disk_bytes + output_bytes. image.compression
	 * names the compression the write options name, empty for none.
	 * padding_bytes is the zero padding the container's disk-length
	 * granularity added to the disk. codec_version names the compression
	 * libraries the output depends on, the container's and then the
	 * compression's, each once ("zlib 1.3.1, liblzma 5.8.4"), empty for
	 * none.
	 */
	uint64_t	 output_bytes;
	uint64_t	 padding_bytes;
	char		 codec_version[64];
} fsimg_plan_info_t;

/* Where an output operation writes. FILE stages a new file beneath the
 * trusted directory parent_fd and publishes it as name without replacing
 * anything, durably, as write_at does. IO writes the positional object io
 * from offset zero, as emit does. STREAM writes stream_fd sequentially,
 * borrowed for the call. raw_fd is the raw intermediate a container,
 * compressed or stream output of a writer needs: an exclusively created,
 * empty, unlinked read/write regular file without O_APPEND, of which the
 * caller keeps no other descriptor or mapping and which nothing else
 * writes, or -1; every other output
 * takes -1. fsimg_sink_init makes an empty sink of a kind, with size set
 * and every descriptor -1, so a caller fills in only what its kind uses. A
 * sink whose size fsimg_sink_init did not set is refused untouched, so a
 * zeroed value never hands over descriptor 0. The value and io are
 * borrowed for the call; once its size is valid, raw_fd is adopted, and
 * closed, on every outcome, a refused sink included. A stream has no publication: a failure after
 * its first byte reports FSIMG_OUTPUT_INCOMPLETE, and the caller must
 * discard what it received. A container or compressed output to an IO
 * sink needs a resizable whole object, since the encoded length is known
 * only at the end; the sink ends at that length.
 */
typedef enum fsimg_sink_kind {
	FSIMG_SINK_FILE = 1,
	FSIMG_SINK_IO,
	FSIMG_SINK_STREAM
} fsimg_sink_kind_t;

typedef struct fsimg_sink {
	size_t		 size;
	fsimg_sink_kind_t kind;
	int		 parent_fd;
	const char	*name;
	fsimg_io_t	*io;
	int		 stream_fd;
	int		 raw_fd;
} fsimg_sink_t;

void fsimg_sink_init(fsimg_sink_t *, fsimg_sink_kind_t);
/* Whether a writer's output to a sink of kind needs the sink's raw_fd: when
 * the stack names a container, compression names a compression (the write
 * options' compression, NUL-terminated, empty for none), or the sink is a
 * STREAM. Both pointers are required. fsimg_writer_output decides by this
 * predicate over the stack and compression the writer was constructed
 * with, so a caller that creates the raw intermediate before the writer
 * asks it the same question.
 */
bool fsimg_sink_needs_raw(fsimg_sink_kind_t, const fsimg_stack_t *,
    const char *);

/* Writers copy options/labels and own their borrowed plan until destruction.
 * plan seals collection; subsequent plan queries return the same object.
 * emit/write_at plan automatically and attempt emission only once. A failed
 * writer retains a plan that plan returned for inspection; a plan a later
 * planning step refused is not kept. Raw sinks may be incomplete on failure;
 * known source aliases are rejected before mutation. Callback source/sink
 * storage must be disjoint. Planning refuses an output whose bound, plus the
 * raw disk an encoded output is written from, exceeds max_output_bytes; output
 * charges a stream's raw intermediate before emitting. Fixed sinks must match
 * the planned size; whole resizable sinks are resized. Every byte is defined.
 * ALLOW_LOSS permits optional timestamp rounding/omission, time-basis loss and
 * omission of a field the format does not store, counted once per field;
 * required losses and entry kinds the format lacks always fail planning.
 * Counts remain available in plan information.
 * add_tree takes a readable directory root, whose tree populates image_path,
 * or a regular-file root, the one file at a non-root image_path. Planning
 * merges a directory that several sources supply into one directory holding
 * all their children, with the metadata of a scanned record over a
 * programmatic one and of the first-added root among scanned records;
 * programmatic directories of one path with no scanned record of that path
 * merge with each other only when their metadata are identical. Any other
 * repeated path, a dropped directory that requires metadata, or such
 * programmatic directories whose metadata differ fail with FSIMG_EINVAL
 * naming the path in error.path.
 * add_manifest imports an mtree(5) manifest as one more root, read from
 * manifest_fd, an O_RDONLY regular file borrowed for the call, from offset
 * zero to its length when the call begins. contents_fd is an O_RDONLY
 * directory, duplicated, beneath which host files supply the bytes of
 * entries that need them, or -1 when none does; the directory is taken as
 * a root only once an entry needs host bytes, and an entry that needs them
 * without one fails. Its records rank as that root's scanned records. A
 * failure while reading the manifest names the line by byte offset in
 * error.offset and by number in error.message, and the entry's image path
 * in error.path. Planning checks the sha256digest of generated content
 * once the image has accepted every size, and a mismatch fails it with
 * FSIMG_EINVAL naming the line and path the same way. A host file that
 * changed, or whose bytes differ from the manifest's sha256digest, fails
 * emission with FSIMG_ESOURCE_CHANGED.
 * write_at requires a single basename beneath a trusted directory descriptor,
 * publishes without replacement, and always performs durable publication.
 * On unsupported publication error.path names the retained image relative to
 * parent_fd; when cleanup_error is nonzero it names the retained directory.
 * The format is a stack naming the filesystem: "fat32" writes a bare
 * volume, "fat32/gpt" a disk holding it in one partition, whose layout
 * the plan reports and whose size every sink must accept, and
 * "fat32/gpt/dmg" that disk in a container, which only output writes.
 */
void fsimg_write_options_init(fsimg_write_options_t *);
fsimg_status_t fsimg_writer_new(fsimg_ctx_t *, const char *,
    const fsimg_write_options_t *, fsimg_writer_t **, fsimg_error_t *);
fsimg_status_t fsimg_writer_set_sources(fsimg_writer_t *,
    const fsimg_source_ops_t *, void *, fsimg_error_t *);
fsimg_status_t fsimg_writer_add(fsimg_writer_t *, const fsimg_entry_t *,
    const fsimg_source_t *, fsimg_error_t *);
fsimg_status_t fsimg_writer_add_tree(fsimg_writer_t *, int, const char *,
    fsimg_error_t *);
fsimg_status_t fsimg_writer_add_manifest(fsimg_writer_t *, int, int,
    fsimg_error_t *);
fsimg_status_t fsimg_writer_plan(fsimg_writer_t *, const fsimg_plan_t **,
    fsimg_error_t *);
fsimg_status_t fsimg_plan_get_info(const fsimg_plan_t *, fsimg_plan_info_t *,
    fsimg_error_t *);
fsimg_status_t fsimg_writer_emit(fsimg_writer_t *, fsimg_io_t *, fsimg_error_t *);
fsimg_status_t fsimg_writer_write_at(fsimg_writer_t *, int, const char *,
    fsimg_error_t *);
/* output generalises emit (an IO sink) and write_at (a FILE sink), which
 * write only stacks without a container and refuse others. A container or
 * a STREAM sink needs the sink's raw intermediate: the writer emits the
 * raw disk into it, then one sequential transcode writes the container,
 * or copies the disk, to the sink.
 */
fsimg_status_t fsimg_writer_output(fsimg_writer_t *, const fsimg_sink_t *,
    fsimg_error_t *);
void fsimg_writer_free(fsimg_writer_t *);

#define FSIMG_CAP_READ 0x01u
#define FSIMG_CAP_WRITE 0x02u
#define FSIMG_CAP_VERIFY 0x04u
#define FSIMG_VOLUME_GEOMETRY 0x01u
#define FSIMG_VOLUME_LABEL 0x02u
#define FSIMG_VOLUME_FREE 0x04u
#define FSIMG_VOLUME_UUID 0x08u
#define FSIMG_VOLUME_MOUNTPOINT 0x10u
#define FSIMG_VOLUME_DETAILS_MAX 16u
#define FSIMG_VOLUME_TEXTS_MAX 16u
#define FSIMG_VERIFY_PAYLOAD 0x01u

/* The ISO 9660 view a reader presents: AUTO selects Rock Ridge, then
 * Joliet, then the primary hierarchy, as the volume offers them.
 */
typedef enum fsimg_iso_view {
	FSIMG_ISO_VIEW_AUTO = 0,
	FSIMG_ISO_VIEW_ROCKRIDGE = 1,
	FSIMG_ISO_VIEW_JOLIET = 2,
	FSIMG_ISO_VIEW_PRIMARY = 3
} fsimg_iso_view_t;

/* FSIMG_READ_ASSUME_IDENTITY: the caller vouches that the volume is the
 * format it names, which the flag requires (FSIMG_EINVAL without one). The
 * input is the volume's location, so no probe runs: opening goes straight
 * to that format's driver, skips its identity checks, the evidence that the
 * bytes are this format, and keeps every validation check. fsimg_verify()
 * on a volume whose identity checks failed fails with FSIMG_ECORRUPT
 * naming the check that was assumed. No other flag is defined.
 */
#define FSIMG_READ_ASSUME_IDENTITY 0x01u

typedef struct fsimg_read_options {
	size_t		 size;
	uint32_t	 version;
	uint32_t	 flags;
	const char	*format;
	/* Zero or 437 selects CP437; other codepages are unsupported. */
	uint32_t	 fat_codepage;
	/* FSIMG_SETTING_ISO_VIEW: the ISO 9660 view to read. */
	fsimg_iso_view_t iso_view;
	/* FSIMG_SETTING_VOLUME_INDEX: the slot index of the volume to open in
	 * a container holding several. It is read only while volume_index_set
	 * is true, so index 0 is a request; unset, it must be zero.
	 */
	uint32_t	 volume_index;
	bool		 volume_index_set;
	/* FSIMG_SETTING_SNAPSHOT: the snapshot of the volume to open, by its
	 * exact name, or NULL for the live volume. Borrowed for the duration
	 * of fsimg_reader_open(); a name is valid UTF-8 of 1 to 255 bytes.
	 */
	const char	*snapshot;
	uint64_t	 reserved[4];
} fsimg_read_options_t;

typedef struct fsimg_volume_info {
	uint32_t	 valid;
	unsigned	 capabilities;
	char		 format[16];
	char		 profile[40];
	/* A label of at most 765 bytes of UTF-8 and its terminator: the longest
	 * encoding of an HFS Plus volume name of 255 UTF-16 units.
	 */
	char		 label[766];
	/* A 16-byte volume identity in textual (RFC 4122) byte order. */
	unsigned char	 uuid[16];
	/* The size the volume declares, which a truncated image's input may
	 * not reach. missing_bytes is how far it does not: the declared bytes
	 * past the end of the input, zero when the input holds them all.
	 */
	uint64_t	 volume_bytes;
	uint64_t	 missing_bytes;
	uint64_t	 allocation_units;
	uint64_t	 free_bytes;
	uint32_t	 sector_bytes;
	uint32_t	 allocation_unit_bytes;
	fsimg_time_basis_t time_basis;
	fsimg_validation_scope_t scope;
	/* Recorded clean/error flags; they do not certify structural consistency.
	 * FAT12 has no such flags and reports clean=true, io_error=false.
	 */
	bool		 clean;
	bool		 io_error;
	/* The stored mount path of a format that has one, valid under
	 * FSIMG_VOLUME_MOUNTPOINT: UTF-8 of at most 1024 bytes and its
	 * terminator, which may be empty. It is distinct from the label.
	 */
	char		 mountpoint[1025];
	/* Format-specific named values in the order the driver documents;
	 * detail_count of them are filled and the rest are zero.
	 */
	uint32_t	 detail_count;
	fsimg_volume_detail_t details[FSIMG_VOLUME_DETAILS_MAX];
	/* Format-specific named header texts, in the order the driver
	 * documents; text_count of them are filled and the rest are zero.
	 */
	uint32_t	 text_count;
	fsimg_volume_text_t texts[FSIMG_VOLUME_TEXTS_MAX];
} fsimg_volume_info_t;

/* Format-specific fields of fsimg_write_options_t and fsimg_read_options_t,
 * one namespace: a bit names one field wherever it appears.
 */
#define FSIMG_SETTING_BYTE_ORDER 0x01u
#define FSIMG_SETTING_VOLUME_UUID 0x02u
#define FSIMG_SETTING_INODE_CAPACITY 0x04u
#define FSIMG_SETTING_RESERVE 0x08u
#define FSIMG_SETTING_MOUNTPOINT 0x10u
#define FSIMG_SETTING_ROOT_ENTRIES 0x20u
/* iso_level; boot_bios, boot_efi and boot_load_sectors; the read option
 * iso_view; and the iso_ descriptor texts and dates.
 */
#define FSIMG_SETTING_ISO_LEVEL 0x40u
#define FSIMG_SETTING_ELTORITO 0x80u
#define FSIMG_SETTING_ISO_VIEW 0x100u
#define FSIMG_SETTING_ISO_DESCRIPTOR 0x200u
/* erofs_compression, erofs_addressing and erofs_metabox. */
#define FSIMG_SETTING_EROFS 0x400u
/* placements and placement_count. */
#define FSIMG_SETTING_PLACEMENT 0x800u
/* The read options volume_index with volume_index_set, and snapshot. */
#define FSIMG_SETTING_VOLUME_INDEX 0x1000u
#define FSIMG_SETTING_SNAPSHOT 0x2000u
/* case_sensitive. */
#define FSIMG_SETTING_CASE_SENSITIVE 0x4000u
/* ufs_block_bytes and ufs_bytes_per_inode. */
#define FSIMG_SETTING_UFS 0x8000u
/* littlefs_inline_bytes, littlefs_minor_version and littlefs_fill_byte. */
#define FSIMG_SETTING_LITTLEFS 0x10000u

typedef struct fsimg_format_info {
	char		 name[16];
	char		 profile[40];
	unsigned	 capabilities;
	/*
	 * Masks of the FSIMG_ENTRY_* kinds and FSIMG_META_* fields stored. A
	 * read-only kind (device or socket) in entry_kinds means the reader
	 * reports it; no writer stores one.
	 */
	uint32_t	 entry_kinds;
	uint32_t	 metadata_fields;
	/* Bit n denotes a legal size of 2^n bytes. */
	uint32_t	 sector_size_mask;
	uint32_t	 allocation_unit_size_mask;
	/*
	 * Writer profile can be narrower than the reader's legal geometry;
	 * zero exactly when FSIMG_CAP_WRITE is clear.
	 */
	uint32_t	 write_allocation_unit_size_mask;
	/* Independent upper bounds; not every combination fits a legal volume. */
	uint64_t	 max_file_bytes;
	uint64_t	 max_volume_bytes;
	uint32_t	 max_name_utf16_units;
	/* Encoded on-disk label capacity; zero when the format has no label. */
	uint32_t	 max_label_bytes;
	/* Longest symbolic-link target stored; zero exactly when entry_kinds
	 * lacks FSIMG_ENTRY_SYMLINK. Planning refuses a longer target.
	 */
	uint32_t	 max_link_target_bytes;
	/* FSIMG_SETTING_* write options the format stores, and read options
	 * its reader accepts at a non-default value.
	 */
	uint32_t	 write_settings;
	uint32_t	 read_settings;
	/*
	 * The compression algorithms this build decodes in the format's
	 * compressed files, each with the name and runtime version of the
	 * library it depends on, "; " between them ("lz4; deflate, zlib
	 * 1.3.1; zstd, zstd 1.5.7" without liblzma); empty for a format
	 * without them.
	 */
	char		 codecs[128];
} fsimg_format_info_t;

typedef struct fsimg_verify_report {
	fsimg_validation_scope_t scope;
	bool		 complete;
	uint64_t	 files; /* Delivered non-directory entries, links/FIFOs included. */
	uint64_t	 directories; /* Includes the implicit root. */
	uint64_t	 logical_bytes; /* Non-directory sizes, including link-target bytes. */
	uint64_t	 payload_bytes_read; /* Image bytes read as payload, not metadata. */
	uint64_t	 allocated_clusters;
	uint64_t	 free_clusters;
	uint64_t	 bad_clusters;
	/* Subtree roots omitted for names outside the format's name profile;
	 * verification checks them and their subtrees, but files,
	 * directories and logical_bytes count only delivered entries.
	 */
	uint64_t	 omitted_entries;
} fsimg_verify_report_t;

/* Input and its storage remain borrowed and stable until reader destruction.
 * Opening validates format-required metadata, including ImageFS's full table.
 * next validates each directory's lookup namespace
 * before exposing its children, then visits depth first in on-disk order.
 * The snapshot is borrowed until the next next call begins, fatal failure,
 * or destruction. Content functions address only the current regular file.
 * read_at clips to EOF; offsets past EOF are invalid. Confirmed bytes can
 * accompany an error. EOF iteration is stable and returns DONE with NULL.
 * Fatal errors invalidate the snapshot and fail the reader; argument/state
 * errors detected before work preserve it. No operation enters a sandbox.
 * verify requires an untouched reader, consumes traversal, and reports complete
 * only after the entire named scope succeeds. A failed report is incomplete.
 * Initialize a format cursor to zero; enumeration allocates no catalog.
 */
void fsimg_read_options_init(fsimg_read_options_t *);
fsimg_status_t fsimg_reader_open(fsimg_ctx_t *, fsimg_io_t *,
    const fsimg_read_options_t *, fsimg_reader_t **, fsimg_error_t *);
fsimg_status_t fsimg_reader_next(fsimg_reader_t *, const fsimg_entry_t **,
    fsimg_error_t *);
fsimg_status_t fsimg_reader_get_info(const fsimg_reader_t *,
    fsimg_volume_info_t *, fsimg_error_t *);
fsimg_status_t fsimg_reader_read_at(fsimg_reader_t *, uint64_t, void *,
    size_t, size_t *, fsimg_error_t *);
fsimg_status_t fsimg_reader_next_range(fsimg_reader_t *, uint64_t,
    fsimg_range_t *, fsimg_error_t *);
fsimg_status_t fsimg_verify(fsimg_reader_t *, unsigned,
    fsimg_verify_report_t *, fsimg_error_t *);
void fsimg_reader_free(fsimg_reader_t *);
fsimg_status_t fsimg_format_next(size_t *, fsimg_format_info_t *,
    fsimg_error_t *);

#define FSIMG_EXTRACT_ALLOW_LOSS 0x01u
#define FSIMG_EXTRACT_TIMES 0x02u
#define FSIMG_EXTRACT_WALL_OFFSET 0x04u
#define FSIMG_EXTRACT_SKIP_UNSUPPORTED 0x08u
#define FSIMG_EXTRACT_SALVAGE 0x10u

typedef struct fsimg_extract_options {
	size_t		 size;
	uint32_t	 version;
	uint32_t	 flags;
	/* selection_count absolute UTF-8 lookup paths, borrowed for the call;
	 * format case/alias rules apply. The union of their subtrees is
	 * extracted, each entry once; none (the initialized default) means /.
	 */
	const char *const *selections;
	size_t		 selection_count;
	/* Zero uses the reader's ceiling: the context's max_output_bytes, or
	 * by default 16 times the selected slice length, saturating. Decoded
	 * content, such as HFS Plus compression, can exceed the slice; a
	 * caller extracting a volume that expands further sets a limit.
	 */
	uint64_t	 max_output_bytes;
	/* Explicit minutes east of UTC for unknown-zone calendar timestamps. */
	int32_t		 wall_offset_minutes;
	/* An empty regular file open for writing, borrowed, or -1 (initialized
	 * default): receives the mtree(5) manifest of the extracted entries.
	 */
	int		 manifest_fd;
	uint64_t	 reserved[4];
} fsimg_extract_options_t;

/* Requires an untouched reader. Creates one exclusive private directory and
 * consumes traversal, preserving hierarchy and selected ancestors. It never
 * merges, overwrites, restores privileged metadata, or sandboxes its host.
 * Failures after directory creation leave private incomplete output at name.
 * TIMES restores access/modification through opened descriptors; wall times
 * require WALL_OFFSET. Optional losses require ALLOW_LOSS (initialized default)
 * and are reported through the context callback/statistics. Required losses fail.
 * Owners, modes and change times are never restored. A symbolic link, FIFO
 * or other kind fails with EUNSUPPORTED unless SKIP_UNSUPPORTED omits it and
 * counts it in the statistics' skipped_entries. An entry the reader omits
 * for a name outside the format's profile fails the same way unless
 * SKIP_UNSUPPORTED omits it and its subtree; the statistics'
 * omitted_entries counts it. A failure creating a directory, or creating
 * or filling a file, names that entry in path, and a layer or codec
 * failing under the read names itself in layer as well; cancellation names
 * the destination. An error naming an image entry keeps that rendered
 * path; any other failure after creation names the destination.
 * With manifest_fd, every visited entry, a skipped one included, gets one
 * mtree(5) line carrying its kind, mode, owner and modification time (a
 * wall time read at wall_offset_minutes), a file's size and the SHA-256 of
 * the bytes written, and a link's target. The file is flushed before
 * success; on failure it holds a partial manifest, which is not to be
 * published. The descriptor is borrowed, never duplicated or closed.
 *
 * SALVAGE extracts what it can of a damaged image, with no guarantee of
 * completeness or trustworthiness (specs/design-salvage.md). It takes the
 * whole volume, so a selection or a manifest_fd is FSIMG_EINVAL. A directory
 * or entry the format's decoder rejects is reported as a loss and the walk
 * continues; any other failure ends the extraction with its ordinary error.
 * A damaged file is created shortened, as its name with ".partial" appended
 * and holding the bytes before the first noticed damage, or reported and
 * skipped when it has none or that name is too long. Any entry whose output
 * name is taken is reported and skipped, a directory with its children. What
 * SKIP_UNSUPPORTED leaves out is counted as under that flag and is not a loss.
 * A completed walk that noticed a loss returns FSIMG_EPARTIAL, the private
 * output retained and marked incomplete; one that noticed none is FSIMG_OK.
 */
void fsimg_extract_options_init(fsimg_extract_options_t *);
fsimg_status_t fsimg_extract_at(fsimg_reader_t *, int, const char *,
    const fsimg_extract_options_t *, fsimg_error_t *);

/* parse applies the one stack grammar and fails with FSIMG_EINVAL naming
 * the offending token in error.path. format writes the canonical text,
 * omitting empty and unspecified slots, NUL-terminated within capacity, and
 * returns the length it needs without the terminator.
 *
 * An image borrows its input until destruction; the input must be
 * seekable. Opening validates the options and the forced stack (a
 * container that carries a filesystem, ifsboot or hbcifs, holds that
 * filesystem and no scheme; any other stack around it is FSIMG_EINVAL
 * naming the container), then decides compression: the compression probes
 * run on the input's prefix with the container, scheme and filesystem
 * probes. A compression claiming alone means compressed; a compression and
 * another probe claiming is an ambiguity that a stack with any slot named
 * or empty resolves as not compressed. A forced compression runs its probe
 * alone, and an input it does not claim is FSIMG_EFORMAT naming it. A
 * compressed input is decoded into the spool, member by member, each
 * member's CRC32 and length checked and bytes after the last member
 * refused, with the spool's logical length reserved against spool_bytes
 * before each step; the spool is then the file. open_stream reads
 * stream_fd, a blocking descriptor borrowed for the
 * call, to its end into the spool, decoding it when compressed and copying
 * it unchanged otherwise; its probes run on the first block without the
 * container probes, which need the end of the file. Without a spool,
 * compressed and stream input fail as a FSIMG_RESOURCE_SPOOL limit of
 * zero. Then opening peels the container: the DMG, fixed VHD, sparse-image,
 * QNX boot image and hbcifs probes run on the input's prefix and last 512
 * bytes, or only the forced one, and a claim's tables are validated
 * completely, so the disk has a fixed length before any other byte is
 * read; a damaged or unsupported container fails the open and is never
 * read as a raw disk. A detected container that carries a filesystem is
 * checked against the forced stack as a named one is, and its disk is then
 * read with that filesystem's probe alone and no scheme. The scheme is
 * detected, and its tables validated completely, at most once, on the
 * first get_info, next_partition, verify or partition-based select. A range
 * or disk selection never consults the scheme, so a damaged table cannot
 * block it. next_partition yields each slot from 1, then DONE. select
 * returns a read-only slice for fsimg_reader_open; the slice borrows the
 * image and is released with fsimg_io_free before it. verify checks every table and
 * the container's checksums, decoding every chunk under
 * FSIMG_VERIFY_PAYLOAD, and consumes nothing.
 */
fsimg_status_t fsimg_stack_parse(const char *, fsimg_stack_t *,
    fsimg_error_t *);
size_t fsimg_stack_format(const fsimg_stack_t *, char *, size_t);
fsimg_status_t fsimg_layer_next(size_t *, fsimg_layer_info_t *,
    fsimg_error_t *);
void fsimg_layer_options_init(fsimg_layer_options_t *);
void fsimg_image_options_init(fsimg_image_options_t *);
fsimg_status_t fsimg_image_open(fsimg_ctx_t *, fsimg_io_t *,
    const fsimg_image_options_t *, fsimg_image_t **, fsimg_error_t *);
fsimg_status_t fsimg_image_open_stream(fsimg_ctx_t *, int,
    const fsimg_image_options_t *, fsimg_image_t **, fsimg_error_t *);
fsimg_status_t fsimg_image_get_info(fsimg_image_t *, fsimg_image_info_t *,
    fsimg_error_t *);
fsimg_status_t fsimg_image_next_partition(fsimg_image_t *,
    fsimg_partition_info_t *, fsimg_error_t *);
fsimg_status_t fsimg_image_select(fsimg_image_t *, const fsimg_selector_t *,
    fsimg_io_t **, fsimg_error_t *);
fsimg_status_t fsimg_image_verify(fsimg_image_t *, unsigned,
    fsimg_layer_report_t *, fsimg_error_t *);
void fsimg_image_free(fsimg_image_t *);

/* One partition of a composed disk: a borrowed volume, its GPT name (UTF-8,
 * NULL for the type's conventional name), its type as gpt_type or mbr_type
 * spell it (NULL for the type of the filesystem the volume's prefix
 * identifies), and its unique GPT GUID in textual byte order (all zero is
 * unset, as for gpt_guid).
 */
typedef struct fsimg_part {
	fsimg_io_t	*volume;
	const char	*name;
	const char	*type;
	unsigned char	 guid[16];
} fsimg_part_t;

/* Image operations without a filesystem writer. Each reads its inputs once,
 * in disk order, and writes the sink sequentially; inputs are borrowed for
 * the call and refused when they share storage with the sink. Write options
 * supply only the mode flags, epoch, layers and compression; every
 * filesystem setting must hold its default.
 *
 * wrap puts a raw volume into the stack's scheme as its one partition,
 * typed by gpt_type or mbr_type, else by the filesystem the stack names or
 * the volume's prefix identifies; without a scheme the volume is the
 * disk. A filesystem the stack names must open on the volume before any
 * output, as must one detection recognises and supports under an empty
 * filesystem slot, and a truncation it proves is FSIMG_ECORRUPT, with no
 * override. unwrap writes the
 * bytes a selector names. compose places count
 * volumes in order, each 1 MiB aligned, under a stack naming a scheme and
 * no filesystem, each held to the empty slot's rule; the layer options'
 * partition fields must hold their defaults, since each part carries its own.
 * All three refuse a clipped partition fsimg_image_select() returned, and
 * wrap and compose parse their input in the caller's process, under the
 * context's limits. A container in the stack of
 * wrap or compose encodes the disk on its way to the sink, in the one
 * transcode a writer uses, and the options' compression compresses the
 * output of any of the three. None of the three stages a raw disk, so each
 * refuses a sink's raw intermediate, and a STREAM sink receives the bytes
 * as they are produced.
 */
fsimg_status_t fsimg_image_wrap(fsimg_ctx_t *, fsimg_io_t *, const char *,
    const fsimg_write_options_t *, const fsimg_sink_t *, fsimg_error_t *);
fsimg_status_t fsimg_image_unwrap(fsimg_image_t *, const fsimg_selector_t *,
    const fsimg_write_options_t *, const fsimg_sink_t *, fsimg_error_t *);
fsimg_status_t fsimg_image_compose(fsimg_ctx_t *, const char *,
    const fsimg_part_t *, size_t, const fsimg_write_options_t *,
    const fsimg_sink_t *, fsimg_error_t *);

#if defined(FSIMG_BUILDING) && defined(__GNUC__)
#pragma GCC visibility pop
#endif

#ifdef __cplusplus
}
#endif
#endif
