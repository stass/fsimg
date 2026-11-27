/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#ifndef FSIMG_WORKER_H
#define FSIMG_WORKER_H

#include <signal.h>

#include "layer.h"
#include "input.h"
#include "protocol.h"

typedef enum fsimg_job_kind {
	FSIMG_JOB_INFO = 1,
	FSIMG_JOB_LIST,
	FSIMG_JOB_CAT,
	FSIMG_JOB_EXTRACT,
	FSIMG_JOB_VERIFY,
	FSIMG_JOB_CREATE,
	FSIMG_JOB_PLAN
} fsimg_job_kind_t;

typedef enum fsimg_sandbox_policy {
	FSIMG_SANDBOX_AUTO,
	FSIMG_SANDBOX_REQUIRED,
	FSIMG_SANDBOX_OFF
} fsimg_sandbox_policy_t;

typedef enum fsimg_confinement {
	FSIMG_CONFINEMENT_ACTIVE,
	FSIMG_CONFINEMENT_UNAVAILABLE,
	FSIMG_CONFINEMENT_DISABLED,
	FSIMG_CONFINEMENT_UNKNOWN
} fsimg_confinement_t;

#define FSIMG_JOB_RECURSIVE 0x01u
#define FSIMG_JOB_PAYLOAD 0x02u
#define FSIMG_JOB_VERBOSE 0x04u
/* Extraction omits entries of kinds the safe profile does not create. */
#define FSIMG_JOB_SKIP_UNSUPPORTED 0x08u
/* Creation only: the image goes to standard output through the raw data
 * channel, not to staging.
 */
#define FSIMG_JOB_STDOUT 0x10u
/* Creation, planning and extraction only: report each entry's name
 * through the library's entry callback (c -v, x -v).
 */
#define FSIMG_JOB_NAMES 0x20u
/* Reading only, with a layer forced by name (fsimg_job_forces_layer) and
 * a location for a named filesystem (fsimg_job_force_located): the user
 * vouches for the identity of the layers the stack names and of a forced
 * compression (--force).
 */
#define FSIMG_JOB_FORCE 0x40u
/* Extraction only: best-effort extraction of a damaged image (x --salvage,
 * specs/design-salvage.md). A nonzero salvage_losses in the result makes the
 * job FSIMG_EPARTIAL.
 */
#define FSIMG_JOB_SALVAGE 0x80u

/*
 * The worker's single-descriptor capabilities, the prepared descriptors it
 * may receive. A capability's bit in the job record is FSIMG_JOB_CAP(c),
 * its descriptor arrives at FSIMG_CHILD_SLOT(c), and
 * fsimg_job_capability_field() names its request field; request
 * initialization, the job encoder, the decoder's mask, the spawn layout,
 * the worker's slot handling and the coordinator's cleanup iterate them.
 * Authority stays spelled out per capability, deliberately, so each grant
 * reads on its own: which kinds hold which (prepare_capabilities), the
 * sandbox role each becomes, and what that role may do (sandbox.c). The
 * worker refuses a held capability that no sandbox role names. Scratch is
 * optional for every kind; the others follow the kind. RAW is the raw
 * intermediate fsimg_job_needs_raw names; SPOOL is the spool a read job
 * holds whenever it has scratch; MANIFEST is the staged manifest an
 * EXTRACT job writes under x --mtree. SETTING + n is a create or plan
 * job's file setting n (fsimg_file_setting_t), a read-only regular file.
 * The create roots are a run of descriptors, not one, so they are not a
 * capability here; FSIMG_JOB_CAP_ROOTS marks them.
 */
typedef enum fsimg_capability {
	FSIMG_CAPABILITY_INPUT,
	FSIMG_CAPABILITY_OUTPUT,
	FSIMG_CAPABILITY_SCRATCH,
	FSIMG_CAPABILITY_RAW,
	FSIMG_CAPABILITY_SPOOL,
	FSIMG_CAPABILITY_MANIFEST,
	FSIMG_CAPABILITY_SETTING,	/* The first of FSIMG_FILE_SETTINGS */
	FSIMG_CAPABILITY_COUNT = FSIMG_CAPABILITY_SETTING + FSIMG_FILE_SETTINGS
} fsimg_capability_t;

#define FSIMG_JOB_CAP(c) (1u << (c))
#define FSIMG_JOB_CAP_ROOTS FSIMG_JOB_CAP(FSIMG_CAPABILITY_COUNT)
#define FSIMG_JOB_CAP_ALL ((FSIMG_JOB_CAP_ROOTS << 1) - 1u)
#define FSIMG_JOB_CAP_SETTING(n) FSIMG_JOB_CAP(FSIMG_CAPABILITY_SETTING + (n))
#define FSIMG_JOB_CAP_SETTINGS \
	(((1u << FSIMG_FILE_SETTINGS) - 1u) << FSIMG_CAPABILITY_SETTING)
/* Coordinator, at most one parser, at most one output relay and at most
 * one input relay.
 */
#define FSIMG_CLI_PROCESS_BOUND 4u
/* Fixed sanitizer options reserve this status for runtime failures. */
#define FSIMG_WORKER_RUNTIME_EXIT 86
/* The input relay's status when standard input itself failed a read, as
 * distinct from one (any other failure) when the worker stopped reading.
 */
#define FSIMG_INPUT_UNREADABLE_EXIT 2

/* One coordinator-owned ledger spans processing and final reporting; it
 * starts zeroed. Counts describe queued text and confirmed stream bytes, not
 * a sink's durability. stdout_possible also covers the write-to-ack window
 * on failed relays. stdout_cut records a relay stopped while it held an
 * unfinished standard-output span, so standard output may end inside a
 * record; nothing more is written there.
 */
typedef struct fsimg_output_budget {
	uint64_t	 text_bytes;
	uint64_t	 confirmed[2];
	bool		 stdout_possible;
	bool		 stdout_cut;
} fsimg_output_budget_t;

/* Parent descriptors and selection are borrowed for run. No native struct or
 * pointer is transmitted: job.c owns the complete wire representation.
 * The trusted coordinator supplies fresh, disjoint private output and scratch
 * trees; neither is an ancestor of the other. Startup maps pipes/capabilities
 * to fixed child FDs and closes everything else.
 */
typedef struct fsimg_worker_request {
	fsimg_options_t	 limits;
	fsimg_write_options_t write;
	/* The -o read settings of a read job. The worker opens its reader with
	 * them, adding the forced format and codepage. The job carries each
	 * catalogue row of the read record (iso_view, volume_index with its
	 * flag, snapshot) in a field of its own; a new read row needs one, or
	 * the worker would ignore it.
	 */
	fsimg_read_options_t read;
	fsimg_job_kind_t	 kind;
	fsimg_sandbox_policy_t sandbox;
	/* The -F stack: on create its filesystem slot names the format; on
	 * read its named and empty slots are forced and the rest detected.
	 */
	fsimg_stack_t	 stack;
	/* The -o layer settings; reading uses only gpt_sector_bytes. */
	fsimg_layer_options_t layers;
	/* Read jobs: how the volume is selected. INDEX uses partition_index,
	 * NAME and TYPE partition_text, RANGE offset and length.
	 */
	fsimg_selector_kind_t selector;
	uint32_t	 partition_index;
	uint64_t	 offset;
	uint64_t	 length;
	uint64_t	 seconds;
	/* Coordinator-only absolute CLOCK_MONOTONIC deadline; never sent in JOB. */
	uint64_t	 deadline_milliseconds;
	/* Borrowed coordinator-only ledger; NULL uses a single-run local ledger. */
	fsimg_output_budget_t *output_budget;
	/* Read jobs: member_count absolute image paths whose subtrees the job
	 * selects, at least one; init selects "/". Create jobs use the roots.
	 */
	const char *const *members;
	uint32_t	 member_count;
	/* Create jobs: root_count opened root descriptors in command-line
	 * order, a directory or a regular file each, and one path for each:
	 * the image path a host root populates, or FSIMG_JOB_MANIFEST and
	 * FSIMG_JOB_CONTENTS for a manifest root's descriptors.
	 */
	const int	*root_fds;
	const char *const *root_paths;
	uint32_t	 root_count;
	unsigned	 flags;
	uint32_t	 codepage;
	/* The prepared image description; its kind selects positional/relay I/O. */
	fsimg_input_t	 input;
	/* A positional image descriptor, or -1 for a relay/absent input. */
	int		 input_fd;
	/* The staging directory of CREATE, or the destination of EXTRACT. */
	int		 output_fd;
	int		 scratch_fd;
	/* The unlinked raw intermediate of a CREATE that transcodes or
	 * streams (specs/design-layers.md#handed-over-files), or -1.
	 */
	int		 raw_fd;
	/* The unlinked spool of a read job, created in the scratch tree, or
	 * -1 without scratch.
	 */
	int		 spool_fd;
	/* The staged x --mtree manifest, an empty file open for writing, or
	 * -1.
	 */
	int		 manifest_fd;
	/* A create job's file settings, in fsimg_file_setting_t order: each a
	 * read-only regular file the coordinator opened from its -o path, or
	 * -1 when the setting is absent.
	 */
	int		 setting_fds[FSIMG_FILE_SETTINGS];
	/* --partition name= or type= text; a GPT name holds at most 36 UTF-16
	 * units, so 111 bytes cover every name that can match.
	 */
	char		 partition_text[112];
	/* The compression -z or -a selects, a registered compression's name:
	 * written around the image on create, forced on read; empty for none
	 * on create and for detection on read. The worker hands it to the
	 * write or image options.
	 */
	char		 compression[16];
	/* Decoder-owned backing only; write.label is the authoritative value.
	 * It holds the longest label any format stores, the volume
	 * information's, and its NUL.
	 */
	char		 label_storage[sizeof(((fsimg_volume_info_t *)0)->label)];
	/* Decoder-owned backing only; write.mountpoint is the authoritative
	 * value.
	 */
	char		 mountpoint_storage[FSIMG_JOB_MOUNTPOINT_BYTES];
	/* Decoder-owned backing only; write.boot_bios and write.boot_efi are
	 * the authoritative values.
	 */
	char		 boot_bios_storage[FSIMG_JOB_BOOT_PATH_BYTES];
	char		 boot_efi_storage[FSIMG_JOB_BOOT_PATH_BYTES];
	/* Decoder-owned backing only; the write.iso_ texts are the
	 * authoritative values, each pointing into this region at its row's
	 * place in the record.
	 */
	char		 iso_text_storage[FSIMG_JOB_DESCRIPTOR_TEXT_BYTES];
	/* Decoder-owned backing only; read.snapshot is the authoritative
	 * value: a name of at most FSIMG_JOB_SNAPSHOT_BYTES and its NUL.
	 */
	char		 snapshot_storage[FSIMG_JOB_SNAPSHOT_BYTES + 1];
	/* Backing only; write.placements and write.placement_count are the
	 * authoritative values. The command's parse or the decoder fills the
	 * first placement_count elements, each path pointing at its own
	 * entry of placement_paths, since a command word holds the path and
	 * its offset together and the record holds them in fixed fields. A
	 * copy of the request keeps pointing into the backing of the request
	 * that was parsed or decoded, which must outlive it.
	 */
	fsimg_placement_t placement_storage[FSIMG_PLACEMENT_MAX];
	char		 placement_paths[FSIMG_PLACEMENT_MAX][FSIMG_JOB_BOOT_PATH_BYTES];
} fsimg_worker_request_t;

typedef struct fsimg_worker_result {
	uint64_t	 entries;
	uint64_t	 logical_bytes;
	uint64_t	 raw_bytes;
	uint64_t	 metadata_losses;
	uint64_t	 image_bytes;
	uint64_t	 skipped_entries;
	uint64_t	 omitted_entries;
	uint64_t	 salvage_losses;
	fsimg_confinement_t confinement; /* UNKNOWN until a valid READY arrives. */
} fsimg_worker_result_t;

/* One event can produce bounded text. Storage remains borrowed until the next
 * event; the supervisor sends it through its output relay. Callbacks perform
 * only bounded formatting/inspection, never writes to a potentially blocking
 * sink. Raw CAT bytes bypass this text interface.
 */
#define FSIMG_WORKER_TEXT_BYTES 131072u
typedef struct fsimg_worker_text {
	const void	*data;
	size_t		 length;
	bool		 diagnostic;
} fsimg_worker_text_t;

typedef fsimg_status_t (*fsimg_worker_event_fn_t)(void *, const fsimg_frame_t *,
    fsimg_worker_text_t *, fsimg_error_t *);

/* A producer returns one nonempty bounded span, DONE, or an error. The next
 * call follows acknowledgement, so its storage may be reused on that call.
 */
typedef fsimg_status_t (*fsimg_output_producer_fn_t)(void *,
    fsimg_worker_text_t *, fsimg_error_t *);

/* The command entry point ignores SIGPIPE before starting a worker. A nonzero
 * interrupted flag requests termination. A zero seconds limit has no wall-clock
 * deadline; a live silent child then requires an explicit interrupt. The output descriptor is borrowed
 * stdout for CAT bytes and formatted event text; -1 disables stdout text.
 * Diagnostic spans use borrowed stderr. Neither sink's status flags change.
 * The coordinator uses about 100 KiB of fixed stack storage and runs on the
 * command's main thread. Event callbacks perform bounded formatting only.
 * Events are validated before delivery; their storage is borrowed for the call.
 * run visibly reports unavailable/disabled confinement before acknowledging
 * parsing. Completion is returned in result only after successful child exit;
 * DONE is never delivered as an event callback.
 */
void fsimg_worker_request_init(fsimg_worker_request_t *);
fsimg_status_t fsimg_worker_run(const char *, const fsimg_worker_request_t *,
    fsimg_worker_event_fn_t, void *, int, const volatile sig_atomic_t *,
    fsimg_worker_result_t *, fsimg_error_t *);
int fsimg_worker_main(void);
int fsimg_output_main(void);
int fsimg_input_main(void);
fsimg_status_t fsimg_output_run(const char *, fsimg_output_producer_fn_t, void *,
    int, uint64_t, const volatile sig_atomic_t *, fsimg_output_budget_t *, fsimg_error_t *);
/* A manifest root is the manifest file's root descriptor, whose path is
 * FSIMG_JOB_MANIFEST, followed by its content directory's, whose path is
 * FSIMG_JOB_CONTENTS, only when the manifest has one (-C). Neither is an
 * image path, which always begins with "/".
 */
#define FSIMG_JOB_MANIFEST "@"
#define FSIMG_JOB_CONTENTS "@contents"
/* The longest tag with its terminator, which the path limit never bounds. */
#define FSIMG_JOB_TAG_BYTES sizeof(FSIMG_JOB_CONTENTS)
_Static_assert(sizeof(FSIMG_JOB_MANIFEST) <= FSIMG_JOB_TAG_BYTES,
    "FSIMG_JOB_TAG_BYTES bounds every manifest tag");

/* A create or plan job reads source roots and carries one path per root
 * descriptor; every other kind reads an image and carries its members.
 * These are the job's paths in wire order.
 */
bool fsimg_job_has_roots(fsimg_job_kind_t);
/* Whether a job of this kind may name its entries (FSIMG_JOB_NAMES):
 * creation, planning and extraction.
 */
bool fsimg_job_names_entries(fsimg_job_kind_t);
/* The filesystem the stack names, or "" when its slot is not named. */
const char *fsimg_job_format(const fsimg_worker_request_t *);
/* Whether a read job forces a layer by name, a stack slot or a
 * compression, which FSIMG_JOB_FORCE requires.
 */
bool fsimg_job_forces_layer(const fsimg_worker_request_t *);
/* Whether --force may read a job: a filesystem it names, whose assumed
 * identity is opened where the job points and never claims in detection,
 * has its location fixed by a selector or by the scheme slot forced empty.
 * FSIMG_JOB_FORCE requires it; a job naming no filesystem has nothing to fix.
 */
bool fsimg_job_force_located(const fsimg_worker_request_t *);
/*
 * What a create or plan job writes around its disk: its compression,
 * "" for none and for every other job; whether its output is an
 * encoding of the disk, under a container or a compression, rather than
 * the disk; whether a create job needs a staging directory, as an image
 * written to a file and published does; and whether it needs a raw
 * intermediate, which the library's fsimg_sink_needs_raw answers for the
 * job's stack, compression and sink. The coordinator and the worker decide
 * each from these alone.
 */
const char *fsimg_job_compression(const fsimg_worker_request_t *);
bool fsimg_job_encoded(const fsimg_worker_request_t *);
bool fsimg_job_needs_staging(const fsimg_worker_request_t *);
bool fsimg_job_needs_raw(const fsimg_worker_request_t *);
/* Capability c's descriptor in a request, -1 when not held, and its field. */
int fsimg_job_capability_fd(const fsimg_worker_request_t *, fsimg_capability_t);
int *fsimg_job_capability_field(fsimg_worker_request_t *, fsimg_capability_t);
uint32_t fsimg_job_path_count(const fsimg_worker_request_t *);
/* Select the whole volume: one member, "/", as init does. */
void fsimg_job_select_volume(fsimg_worker_request_t *);
const char *fsimg_job_path(const fsimg_worker_request_t *, uint32_t);
fsimg_status_t fsimg_job_paths_length(const fsimg_worker_request_t *,
    uint64_t *, fsimg_error_t *);
fsimg_status_t fsimg_job_encode(const fsimg_worker_request_t *, unsigned char *,
    fsimg_error_t *);
fsimg_status_t fsimg_job_decode(const unsigned char *, uint32_t,
    fsimg_worker_request_t *, uint64_t *, unsigned *, fsimg_error_t *);

/* Child FD numbers are a closed startup layout, not descriptor-opening
 * requests. A create job's root descriptors follow the fixed descriptors
 * in order: root descriptor i is FSIMG_CHILD_ROOTS + i, and the job record
 * states their count.
 */
#define FSIMG_CHILD_JOB 3
#define FSIMG_CHILD_CONTROL 4
#define FSIMG_CHILD_DATA 5
#define FSIMG_CHILD_CANCEL 6
/* Capability c arrives at FSIMG_CHILD_SLOT(c), the roots after them all. */
#define FSIMG_CHILD_SLOT(c) (FSIMG_CHILD_CANCEL + 1 + (int)(c))
#define FSIMG_CHILD_INPUT FSIMG_CHILD_SLOT(FSIMG_CAPABILITY_INPUT)
#define FSIMG_CHILD_OUTPUT FSIMG_CHILD_SLOT(FSIMG_CAPABILITY_OUTPUT)
#define FSIMG_CHILD_SCRATCH FSIMG_CHILD_SLOT(FSIMG_CAPABILITY_SCRATCH)
#define FSIMG_CHILD_RAW FSIMG_CHILD_SLOT(FSIMG_CAPABILITY_RAW)
#define FSIMG_CHILD_SPOOL FSIMG_CHILD_SLOT(FSIMG_CAPABILITY_SPOOL)
#define FSIMG_CHILD_MANIFEST FSIMG_CHILD_SLOT(FSIMG_CAPABILITY_MANIFEST)
#define FSIMG_CHILD_ROOTS FSIMG_CHILD_SLOT(FSIMG_CAPABILITY_COUNT)

#endif
