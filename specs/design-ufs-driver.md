# UFS driver

## Scope

The [UFS format design](design-ufs.md) establishes the on-disk facts, the
closed tables, the imported FreeBSD pieces and the evidence gates. This
document maps them onto code: the modules of `lib/formats/ufs/`, the state
behind the common reader and writer, the algorithms that keep inode fetch,
mapping, verification, planning and emission bounded, and the tests that
qualify them. It states no on-disk rule; each one is a link.

The driver implements the common contracts without exceptions: the
[format descriptor and probe](design-formats.md#format-descriptors-and-profiles),
[prepared directories](design-directories.md) under the portable name
profile, [logical content](design-content.md) with zero extents for holes,
[emission](design-emission.md), [sizing](design-sizing.md), the
[POSIX metadata extension](design-metadata.md) and the
[device-node design](design-device-nodes.md). Common code gains no
UFS-specific branch. It uses two facilities of the common designs,
[listed below](#facilities-shared-beyond-the-driver): the placed copy in
the emission design, and an ownership-run instance held by an emission.

## Modules

Three structures are used by the reader, the verifier and the writer alike:
the superblock, the geometry and the cylinder group. Each has one pure
module that takes bytes or decoded values and performs no I/O, so the three
users cannot disagree about a rule and the writer shares code with the
reader without sharing its state.

| File | Owns |
| --- | --- |
| `ufs.h` | Private types, constants and prototypes shared by the files below |
| `descriptor.c` | `fsimg_ufs_format`: the `ufs1` and `ufs2` variants, their capability records, the probe, and the reader and writer operations; only the `ufs2` record states write geometry and settings |
| `codec.c` | Pure codecs: superblock bytes into the imported structure and back, the group header, both inode forms into one `ufs_inode_t`, the UFS2 inode encoder, directory and attribute record headers, and the three [check hashes](design-ufs.md#check-hashes) over stored bytes |
| `super.c` | The superblock: `ufs_super_candidate()`, the [standing-candidate rule](design-ufs.md#superblock-locations-and-probe-identity); `ufs_super_parse()`, the decode and validation order in its three [modes](design-ufs.md#the-superblock) with the flag, check-hash, foreign-producer and state tables; the feature decision. Pure |
| `geometry.c` | `ufs_geometry_t` and every address computation: group positions, the inode address, the fragment-run check, the tail rule, the ranges the format owns and the data sequence the writer allocates from. Pure |
| `group.c` | Cylinder groups: the header offsets, derived and bounded once at open; `ufs_group_check()` for a stored header; and the group deriver, which builds a group's whole header, maps and counts from claims and inode marks and marks group 0's two reserved inodes itself. Pure |
| `read.c` | `fsimg_ufs_reader_ops`: open, close and volume information; the reader's buffers |
| `inode.c` | `ufs_inode_load()`: the one way an inode number becomes a decoded inode, with the lazy-initialization bound, the inode window, the check hash and the field rules |
| `map.c` | `ufs_map()` and `ufs_map_walk()`: the one descent from a logical block to a fragment run, and its indirect windows |
| `directory.c` | `prepare`, `replay`, `keys` and `key`; chunk decoding, dot entries and the parent rule |
| `content.c` | `resolve`: mapped and zero extents and the snapshot refusal; `ufs_content_read()`, which directory blocks and mapped link targets read through; payload verification reads through `resolve` |
| `xattr.c` | The attribute area's frame, which decides the extra-data mark, and the record walk verification calls, reading the area through its own window |
| `verify.c` | The four verification passes and their three streams |
| `write-ufs.h` | Plan rows and the plan object |
| `write-plan.c` | `validate`, `plan`, `free`: settings, the entry pass, the layout iterator, geometry and sizing |
| `write-dir.c` | Directory chunk packing, shared by planning (sizes) and emission (bytes) |
| `write-emit.c` | `emit`: entries, groups and superblocks |

`super.c`, `group.c` and `inode.c` are modules of their own because each
holds rules more than one user applies: the probe, open and the backup
comparison parse superblocks; reading takes one field from a group header
that verification and the writer derive whole; and replay, content and
verification's scan all fetch inodes.

Imported FreeBSD code lives in `lib/formats/ufs/freebsd/` under the rules of
the format design's [imported code](design-ufs.md#imported-code). Each
entry point has exactly one project caller, which decodes its arguments
from proved bytes, charges the session, and maps the result to a status:

| File | Source | Entry points | Only caller |
| --- | --- | --- | --- |
| `fs.h` | `sys/ufs/ffs/fs.h` | `struct fs`, `struct cg`, `struct csum`, the address and size macros | Filled by `codec.c`; read by `super.c`, `geometry.c`, `group.c` |
| `ffs_subr.c`, `ffs_tables.c` | `sys/ufs/ffs/` | `fsimg_ufs_validate_sblock()`, `fsimg_ufs_oldfscompat_read()` | `ufs_super_parse()` |
| | | `fsimg_ufs_fragacct()`, the four block tests and updates | The group deriver |
| `mkfs.c` | `sbin/newfs/mkfs.c` | `fsimg_ufs_cg_offsets()`, `fsimg_ufs_cg_clusters()`: the header offsets and the cluster-summary scan | `group.c` |
| | | `fsimg_ufs_mkfs_geometry()`: the geometry derivation | `ufs_plan_geometry()` in `write-plan.c` |
| `fsck_inode.c` | `sbin/fsck_ffs/inode.c` | `fsimg_ufs_chkrange()` | `ufs_run_check()` in `geometry.c` |
| `import.h` | Project-owned | Prototypes of the entry points above | |

Imported code performs no I/O and allocates nothing; it sees only decoded
structures. `ufs_geometry_t` holds a pointer to the imported superblock,
whose type `ufs.h` declares without defining; the reader or the plan that
owns the geometry owns that allocation. Only `codec.c`, the three pure
modules and `write-plan.c`, the derivation's one caller, which also sets
the superblock fields that are the writer's policy, include the import's
headers, so only they can name an imported field.

### Facilities shared beyond the driver

* `lib/core/crc32c.c`, for the check hashes.
* The [exclusive ownership-run utility](design-verification-helpers.md#exclusive-ownership-run-utility),
  one instance over fragments `[0, fs_size)` with the unit name
  `UFS fragment`, used by verification and by emission; that design
  scopes an instance to one verification operation or one emission.
* The [placed copy](design-emission.md#placed-copy): a UFS file's blocks
  are interrupted by its indirect blocks and by group metadata, so its
  regions grow with its size, and the copy takes them from a driver
  callback one at a time, in constant memory.

## Codecs and decoded types

Every stored integer is decoded with the shared
[scalar codecs](design-binary-primitives.md) after its span is proved.
Decoded values are validated before another module sees them:

| Type | Holds |
| --- | --- |
| `ufs_candidate_t` | A standing candidate: location, version and claim |
| `ufs_features_t` | The feature decision: version, which check hashes are kept, whether an unknown hash bit is set, clean, journal kind and whether it is unreplayed, the non-critical findings as a bit set over that class's closed list of fields, the snapshot inode numbers |
| `ufs_geometry_t` | The validated imported superblock, the [file-size limit](design-ufs.md#kinds-and-fields), the group header offsets and the sizes derived once: pointers per block, inodes per block, inode size, bytes per fragment and block |
| `ufs_group_t` | A checked group header's fields: index, fragment count, initialized inode count, the four counts |
| `ufs_inode_t` | One inode of either version: number, kind, permission bits, link count, owner, group, size, blocks held, the times with an absent mark for the UFS1 birth time, flags, the attribute size and pointers, and the pointer area in the one form the decoder chose for it: fifteen block addresses 64 bits wide, an inline link's target bytes, a device number, or a snapshot's words |
| `ufs_run_t` | A proved fragment run: address and fragment count |
| `ufs_extent_t` | What `ufs_map()` returns: first logical block, block count, and a run or the hole mark |

The five quantities the format design
[keeps apart](design-ufs.md#shared-owners-and-representation) are distinct
typedefs, and conversions between them exist only in `geometry.c`.

## Probe and open

The probe passes its prefix to `ufs_super_candidate()` and returns the
[claim](design-ufs.md#superblock-locations-and-probe-identity) of the first
standing candidate: a match naming `ufs1` or `ufs2`, a recognized
unsupported or corrupt claim, or no claim. It allocates nothing.

Open runs in a fixed order; each step fails before the next reads:

1. **Candidate.** Read the probe prefix again, cut to the volume, and
   select with the same `ufs_super_candidate()`. A forced `ufs1` on a UFS2
   candidate, or the reverse, contradicts the declared variant and is
   `FSIMG_EFORMAT`. With an
   [assumed identity](design-ufs.md#superblock-locations-and-probe-identity)
   the forced name fixes the version and the same `ufs_super_candidate()`
   is asked for that version's homes alone, 65536 for `ufs2` and 8192,
   then 0, for `ufs1`. A candidate that stands is the superblock. When
   none stands the location is the version's first home, and the magic
   and the claimed location there are judged through
   `fsimg_reader_identity()`, which records a failed one for verification
   to refuse. The selection has no other input, so a volume whose identity
   holds opens at the place the probe finds it.
2. **Parse.** `ufs_super_parse()` applies the format design's
   [superblock order](design-ufs.md#the-superblock): decode, the old-format
   compatibility step, the named refusals, then the imported validation.
   Its mode is primary, or assumed under an assumed identity, where the
   decoded copy takes the forced magic and step 1's location as its claim
   so that the validation does not repeat the two judgements step 1
   recorded. The Apple label refusal
   reads its word from step 1's prefix. A
   fatal finding carries the text of the failed comparison; non-critical
   findings are recorded in the feature decision.
3. **Check hash.** Read the superblock's `fs_sbsize` bytes, which step 2
   bounded, and check the hash when it is kept, over the bytes as read:
   step 2 changes its decoded copy only. The check-hash word is
   decided here, including the bit that is corrupt on UFS1.
4. **State.** Apply the [volume state](design-ufs.md#volume-state) table:
   a refused state fails, and any other is recorded. A soft-updates
   journal is recorded as not replayed when its flag is set on a volume
   that is not clean; the journal file is not read.
5. **Geometry.** Build `ufs_geometry_t`, with the
   [group header offsets](design-ufs.md#cylinder-groups) derived and
   bounded and the snapshot list range-checked; set the volume information's
   `volume_bytes` to the declared length so the reader core derives
   `missing_bytes` for a truncated volume, and set the address domain and
   `reader->content_domain`.
6. **Buffers.** Allocate the reader's windows, charged to the context.
7. **Root.** Load inode 2 through `ufs_inode_load()` and require a
   directory.

Every volume-wide refusal the format design names is decided in steps 1 to
5, before any inode is read. What remains is per entry and fails where it
is met: a whiteout at its directory's preparation, a link target outside
the limits at replay, a snapshot's content at `resolve`.

The feature decision is a set of fields the rest of the driver reads; no
other module tests a raw flag word. `info` is filled from the superblock
and the decision alone, with the fields of the
[reader profile](design-ufs.md#reader-profile): `clean` follows the state
rule, a text names the state behind it and the fields a non-critical
finding replaced, and the last mount point is the common mount-point text,
escaped. The stored free counts are details; `FSIMG_VOLUME_FREE` is set
only by a completed verification, which is what checks them.

## Driver state

| Held for the reader's life | Size |
| --- | --- |
| Geometry with the superblock, feature decision | About 2 KiB |
| The last group consulted: `ufs_group_t` | Fields only |
| Group block: where a header is read and checked | One block |
| Inode window: one block of the inode table, keyed by its address | One block |
| Indirect windows: one block per level, each keyed by its address | Three blocks |
| Directory block: the block `prepare` is cutting into chunks | One block |
| The current entry's `ufs_inode_t` and its parent's inode number | Fields only |

Nothing else is resident: no inode cache, no summary area, no map.
A window is keyed by the fragment address of the block it holds, and a
volume is immutable while open, so a window is valid for whichever inode
next needs that block. A load clears the key, reads, validates and only
then sets the key, so a failed read never leaves bytes behind a valid key.

Sequential extraction of a file reads its inode block, unless the window
holds it; on UFS2 its group's header, when the group differs from the last
one consulted; each indirect block once, because the windows follow the
file forward; and the data, which common delivery reads from the coalesced
extents `resolve` returns. Listing reads each directory's blocks once and
fetches one inode per entry. Entries of one directory usually share inode
blocks and a group; a directory whose children alternate between groups
reads a header per alternation, and the scale test records the count.

## Inode fetch

`ufs_inode_load(reader, number, out)` is the only path from an inode number
to a decoded inode, so every check below holds for every caller:

1. The number is in [range](design-ufs.md#addressing).
2. On UFS2 the group's header is the last one consulted or is loaded now:
   read into the group block, checked by `ufs_group_check()` against the
   derived offsets and its check hash, and reduced to `ufs_group_t`. The
   index in the group is then below the
   [initialized count](design-ufs.md#lazy-inode-initialization), or the
   fetch fails before any inode byte is read. UFS1 skips this step.
3. The inode's block is in the window or is read into it.
4. A zero mode is an unallocated inode and fails. Otherwise the inode hash
   is checked when kept, and the version's decoder fills `ufs_inode_t`.
5. The [kind and field rules](design-ufs.md#kinds-and-fields) are applied,
   and the pointer area's form is chosen, once, from the kind, the size,
   the flags and the superblock's snapshot list: a snapshot's words, a
   device number, an inline link's target, or block addresses.

The pointer tree is not walked here: an inode's allocation is validated
when it is mapped, as the
[content design](design-content.md#validation-timing) states, so a file
with a damaged pointer lists and fails on read. Verification's scan reads
the inode table a block at a time and decodes each inode through the same
steps 4 and 5 (`ufs_inode_check()`). The bound of step 2 is its loop
limit, applied per inode, so the inodes of a partly initialized block
that lie at or beyond the count are never decoded.

No step compares the inode's block count with anything. The decoder
copies it into `ufs_inode_t`, and its one reader is verification's pass 1.
Listing and extraction read no map, free count or summary entry either,
and open holds the superblock's free-inode and directory totals only to
the ranges the imported validation checks, so
[counts a crash leaves stale](design-ufs.md#volume-state) fail no read.

## Mapping

**Central construction.** `map.c` has one descent. Given an inode and a
logical block `n`, it computes the path from `n` alone, then follows it:
each pointer is read from the inode or from the window of its level, and
passes `ufs_run_check()` with the length its position implies before it is
followed or returned. A zero pointer ends the descent with the span of
logical blocks beneath it. The format design's
[three rules](design-ufs.md#content-mapping) are this one loop, of at most
four steps.

Two functions are built on it:

* `ufs_map(reader, inode, n, out)` returns the extent that starts at `n`:
  for a hole, the whole span under the zero pointer, clipped to the file's
  last block, so an empty triple-indirect tree costs one call; for a run,
  the pointers that follow in the same pointer array while their addresses
  continue the run. The last block's length comes from the
  [tail rule](design-ufs.md#content-mapping) in `geometry.c`. It never
  reads a pointer beyond the last block the size requires. An extent
  covers at most 64 pointers of the array it ends in: delivery resolves
  once per batch, at the batch's offset, so an unbounded run would rescan
  the rest of an 8,192-pointer array from every batch and make a
  sequential read quadratic in the array. With the bound a call inspects
  at most 67 pointers and a read costs a constant per batch.
* `ufs_map_walk(reader, inode, visit)` iterates the same descent from
  block 0 to the last, extent by extent with no bound on a run, since its
  extents end at array boundaries and so it inspects each pointer a
  bounded number of times, and reports every run the inode holds: each
  data run, and each indirect block when the path first enters it. Entry is decided by
  comparing the path's indexes with the previous path's, never by whether a
  window already holds the block, so two inodes that share an indirect
  block each report it. It also applies verification's
  [inode-field rules](design-ufs.md#verification), and returns the
  fragments held. For the rule that unused pointers are zero it scans
  each pointer array it holds, the inode's fifteen words and every
  indirect block it enters, past the last slot the size needs. Those
  bytes are in the inode or a window already, so the check reads nothing
  more and an empty inode with a nonzero pointer fails with no descent.

The descent takes one form of [pointer area](#inode-fetch), block
addresses. `ufs_map()` refuses a snapshot with `FSIMG_EUNSUPPORTED`, and
an inline link or a device, which no caller should pass, with
`FSIMG_ESTATE`. Because it is the only descent, no caller can read target
text, a device number or a snapshot's words as addresses: content, a
directory walk and verification's scan all meet the same refusal. A
caller that forbids holes, a directory, treats a hole
extent as `FSIMG_ECORRUPT`. Work is charged per indirect block read.

## Directories

`prepare` reads the current directory's content block by block through
`ufs_content_read()` into the directory block and decodes it in 512-byte
chunks with the [entry rules](design-ufs.md#entries). It checks the
[dot entries and the parent rule](design-ufs.md#dot-entries-and-the-parent-rule)
against the current entry's own number and its parent's number, which the
entry's admitted record supplied, and admits every other live entry with
`fsimg_directory_admit()`. The admitted record holds the child's inode
number, its type byte and the current directory's number, which is the
child's parent if the child is a directory. A whiteout fails the
preparation as the format design states. `prepare` loads no inode: the
child's number is only range-checked.

`replay` decodes the record, fetches the child with `ufs_inode_load()`,
checks the record's type against the inode's kind, validates the attribute
frame through `xattr.c` unless the inode is a snapshot, whose allocation
is never examined, and fills the entry from the
[reader profile](design-ufs.md#reader-profile). A symbolic link's target is
taken from the inode's pointer area or read through `ufs_content_read()`
into a 1024-byte buffer of replay's own, then checked and declared as
decoded content with `fsimg_reader_set_link_target()`. `reader->initialized` is the size. `keys` and `key` use the raw
name through the common portable-profile functions, and for a record of
type 4 or 0 `keys` adds the
[inode key](design-ufs.md#dot-entries-and-the-parent-rule): a NUL byte,
which no name holds, and the inode number. The common sort that rejects a
repeated name thereby rejects a second record for one directory, so the
walk enters each directory once.

`xattr.c` validates the attribute area's
[frame](design-ufs.md#extended-attribute-area) with `ufs_run_check()` and
the tail rule and hands the area's runs to its callers; replay sets the
extra-data mark when the frame holds an area, and on a snapshot, whose
frame is not examined, when its attribute size is nonzero. Its record walk reads the area through a 512-byte window and runs
only under verification.

## Content

`resolve` maps the block holding the requested offset with `ufs_map()` and
returns a mapped extent, converted to bytes by one checked multiplication
and clipped to the size, or a zero extent
([zero extents](design-content.md#zero-extents)) for a hole. A snapshot
fails with `FSIMG_EUNSUPPORTED` naming the entry, from `ufs_map()`. A
symbolic link never reaches `resolve`.

## Verification

**Central construction.** Verification never asks which inodes the
namespace reaches in order to learn what is allocated. One scan of the
inode tables yields every claim and one record per allocated inode; one
walk of the namespace yields every reference; and one group deriver, the
same one the writer emits groups with, turns claims and inode records into
the maps and counts a group must hold. The
[rules](design-ufs.md#verification) are comparisons between those, made in
four passes, each sequential:

1. **Group scan.** For each group in order: parse its superblock copy with
   `ufs_super_parse()` in copy mode, which takes the primary's claimed
   location and checks the copy's hash when the copy's own flags keep
   one, and compare its
   [layout fields](design-ufs.md#verification) with the primary's;
   append the [ranges the format owns](design-ufs.md#verification) in the
   group to the claims; check its header with `ufs_group_check()`; then
   decode every initialized inode once. An unallocated inode is held to
   its rule, and an inode the snapshot list names must be an allocated
   regular file carrying the snapshot bit. An allocated inode passes
   `ufs_inode_check()`, and the scan switches on its pointer area's form,
   a closed set of four. For a snapshot's words the snapshot is recorded
   as a reason and nothing of its allocation is read: no pointer, no
   attribute area, no block-count comparison, no claim. For addresses
   `ufs_map_walk()` appends the inode's runs, coalesced, to the claims;
   an inline link and a device are held to their zero-word rules and map
   nothing. For these three forms `xattr.c` then appends the attribute
   area's runs and walks its records, and the inode's block count must
   equal the fragments of both together. Every allocated inode, a
   snapshot included, appends one inode record (number, kind, link
   count). The scan fails with `FSIMG_ECORRUPT` once the fragments
   claimed exceed `fs_size`, when two claims must overlap. The recovery
   record's three geometry values are compared once, before group 0.
2. **Group comparison.** Seal the claims. When pass 1 recorded a snapshot
   the claims lack its fragments and no group can be derived: the claim
   cursor is drained to its end, which refuses an overlap among the
   claims present, and the pass ends there. Otherwise, for each group in
   order, the deriver works in a second block, which starts as zeros: it
   sets the free bit of every fragment of the group that no claim covers
   and the used bit of every inode the record stream holds for it, and
   finishes the cluster map, the counts and the 168-byte header with the
   imported functions, taking from the stored header only the
   [five things](design-ufs.md#verification) pass 5 of `fsck_ffs`
   copies, the initialized count among them on UFS2 alone. The claims
   are the deriver's only source of a used fragment:
   the format's ranges, the summary area at `fs_csaddr` among them, are
   in use because pass 1 appended them. The stored header is loaded
   beside the derived one, and the two headers, whole, and the maps, over
   their whole stored length, must be equal. The group's summary-area
   entry, read in order through the verification buffer at the place
   `fs_csaddr` gives, must equal its header's counts, which are added
   to four running totals. After the last group the claim cursor is
   drained to its end and the superblock's 64 bytes of totals are compared
   whole with the sums.
3. **Namespace walk.** The common walk runs once, unpruned. `prepare`
   reports each live directory record that passed the entry rules to the
   verifier's sink, its one hook in a reading path. The sink is where a
   live record of type 0 and one whose name lacks its terminator are
   refused, which reading accepts, and it appends one reference (inode
   number, whether the name is `.`, `..` or another). Replay validates each
   entry as reading does, and `fsimg_verify_account()` counts it.
4. **Reference join.** Sort the references by inode number and merge them
   with the inode records, which the scan wrote in that order. The
   [reference rules](design-ufs.md#verification) are read off each
   inode's adjacent records. Under payload verification, each regular file
   whose link count matched is then loaded and, when its pointer area holds
   addresses, made the reader's current entry and read once by the common
   payload step, `fsimg_verify_payload()`, through `resolve` into the
   verification buffer, a hole costing one unit of work and no read. A mapped symbolic
   link's target is read by replay in pass 3, as reading reads it. A snapshot's pointer area does not, so its
   content, which `resolve` refuses, is never requested.

What follows from the construction:

* **No visited set.** The scan meets each inode once, so each claims once
  however many names it has, and an inode nothing names still claims and
  is then found unreachable in pass 4. A directory cycle the root does not
  reach is a set of allocated inodes with no references.
* **Overlap needs no rule of its own.** The claim cursor rejects any
  overlap, which covers two inodes sharing a fragment, a file's run inside
  a range the format owns, and a tree that reaches one block twice.
* **The scan is bounded by the volume.** Claims cannot outnumber the
  volume's fragments, so trees that share or repeat blocks end pass 1 as
  corruption, not at a budget.
* **Headers are compared, not listed.** The derived header is built whole,
  so a stray reserved byte, an out-of-range rotor or a wrong UFS1 cylinder
  count differs from it without a rule that names the field.
* **Maps are compared, not interpreted.** The stored maps are never
  walked for meaning; they are compared with a block built from claims by
  the deriver and the functions the writer uses.
* **Reservations are claims.** A fragment is in use in a derived map only
  because a claim covers it, and the format's ranges are claims computed
  from the geometry, `fs_csaddr` and `fs_cssize`. A summary area `growfs`
  has moved is therefore in use where it lies and the range it left is
  free, with no rule for either, and an allocation no claim explains
  differs from the derived map wherever it is.
* **Content is read once per inode, after ownership.** Pass 2 seals and
  drains the claims before any content read, with a snapshot or without,
  so a volume whose inodes share one large extent is refused before it is
  read once per inode, and pass 4 reads by inode, so a file with many
  names is read once and a file whose link count is wrong is not read.
* **A snapshot is one form of pointer area.** Its three consequences are
  branches on that form or on the recorded reason, not rules of their
  own: pass 1 reads nothing of its allocation, pass 2 derives no group,
  and pass 4 requests no content. Its inode record takes part in the
  reference rules like any other.

Verification is [incomplete](design-ufs.md#verification) for the reasons
the format design gives, among them every volume that is not clean, whose
state names the reason: the
[architecture](architecture.md#writer-and-reader-independence) certifies
no unclean volume. A snapshot, which the reason names by its inode, cuts
pass 2 down to its ownership drain and keeps its own allocation and
content out of passes 1 and 4, so the maps, the counts, the summary area,
the totals and the whole-header comparison are not checked on such a
volume; the other reasons skip nothing.
Reasons are reported, as `FSIMG_EUNSUPPORTED` naming the first, only after
every pass has succeeded, so a volume that is also corrupt reports its
corruption. An entry reading refuses as unsupported, a whiteout or a
symbolic link with an empty target, is not such a reason: the walk stops
there, as reading does, and no later pass runs. A finding is `FSIMG_ECORRUPT` under `FSIMG_OP_VERIFY` and names
the rule and the group, inode or fragment. A non-critical superblock
finding fails before pass 1.

The report counts the walk's files and directories and their logical
bytes, the bytes pass 4 read from mapped extents, and allocated and free
fragments from pass 2's totals, which stay zero when a snapshot keeps
pass 2 from deriving the groups.

## Writer settings

`validate` applies the format design's
[settings table](design-ufs.md#settings-and-sizing):

| Setting | Field | Driver rule |
| --- | --- | --- |
| `cluster=` | `allocation_unit_bytes` | The fragment size |
| `block=` | `ufs_block_bytes` | The block size |
| `density=` | `ufs_bytes_per_inode` | Bytes per inode: 0, or from the fragment size to `2^31 - 1` |
| `sector=` | `sector_bytes` | 0 or 512 |
| `-s` | `volume_bytes` | 0 or an exact size; with `FSIMG_WRITE_MINIMIZE` the common check refuses it |
| `-L` | `label` | The `newfs` set; absent, `fs_volname` is empty |
| `uuid=` | `volume_uuid` | The two identifier words; unset in reproducible mode, role 7 of the [identifier rule](design-layers.md#identifiers) |
| `-e` | `epoch` | The format time in reproducible mode |
| `inodes=` | `inode_capacity` | Refused by the common settings check, since the capability record does not declare it |

`block=` and `density=` are format-specific rows of the
[settings catalogue](design-settings.md), refused by every other format.
The catalogue has one key per field, and `cluster=` is the key of
`allocation_unit_bytes` in every format: a second key for the same field
would need a rule for which formats accept which. For UFS it sets the
fragment size, and the manual page documents it so; a UFS cluster, a run
of blocks, is not what it sets. Writing `ufs1` is `FSIMG_EUNSUPPORTED`:
its record states no write geometry, so the registry reports the name read
only and writer construction refuses it before `validate`, which refuses it
as well.

## Planning

**Central construction.** The writer allocates in the
[data sequence](design-ufs.md#layout): the volume's whole data blocks in
address order with everything the format owns left out. A position in the
sequence does not depend on the volume's size, and `ufs_sequence_address()`
in `geometry.c` turns a position into a fragment address once the geometry
is known. So every entry is placed before any geometry exists, sizing
costs one geometry derivation per candidate and no pass over the catalog,
and no pass changes an earlier pass's result.

The layout iterator, `ufs_layout_next()` in `write-plan.c`, is the one
place that decides where an entry's blocks go. From an entry's start
position and its size it yields, in logical order, each indirect block and
each data run with its position. Every block within the size is allocated,
so the iterator needs nothing from the entry's source. Planning uses it to
advance the cursor, and emission to place bytes.

Plan rows live in a scratch-backed paged array indexed by catalog
position; row `r` is inode `r + 2`. Planning runs these passes:

1. **Settings and time.** Fix the fragment size, the block size and the
   format time. The two sizes are final: the
   [derivation](design-ufs.md#geometry) takes them as inputs and never
   changes them, so no later pass can move a row. The file-size limit and
   the pointers per block follow from the block size alone.
2. **Entries.** For each catalog entry in order, root first: resolve the
   kind and the metadata under the
   [writer policy](design-metadata.md#writer-policy) and the format
   design's [defaults](design-ufs.md#metadata-and-defaults); refuse a size
   above the limit; for a directory, pack its children's names with
   `write-dir.c` for its size, refuse a size above `0x7fffffff`, count
   its subdirectories for its link count and refuse one past the link
   limit, and take its depth from its parent's row. Then run the layout
   iterator from the cursor: the
   row records the start position and the fragments held, and the cursor
   ends where the entry does. The pass ends with the entry count `n` and
   the final position `F`.
3. **Geometry and sizing.** `ufs_plan_geometry()` runs the imported
   derivation for a volume size and the fixed sizes. It returns a
   `ufs_geometry_t`; or [*too small*](design-ufs.md#geometry), with the
   next size to try in fragments, the derivation's need or eight blocks,
   whichever is larger; or an error:
   `FSIMG_EINVAL` for an explicit density the
   derivation changed, `FSIMG_ERANGE` for a volume too large for the
   sizes. The plan [fits](design-ufs.md#settings-and-sizing) when the
   inodes hold `n + 2`
   and the sequence holds `F` and the free reserve. Sizing is one loop:
   it starts from the exact size, or from the bytes of `F` and the
   reserve, and a candidate that is too small is raised to the reported
   next size, one that does not fit by the fragments and inodes it lacks,
   rounded up to whole fragments and at least one; the first fit wins. An exact size that is not
   that fit is `FSIMG_ERANGE` naming it. Every step raises
   the candidate, so the loop ends at a fit or at the `FSIMG_ERANGE` of a
   volume too large for the sizes. Under minimization with an unset
   density, each candidate first bisects the density over the fragment
   multiples from one fragment to the last below `2^31`: at most 31
   probes, each one derivation. The bisection keeps a lower bound whose
   derivation gives `n + 2` inodes and an upper bound whose derivation
   does not, and returns the lower bound when the two are adjacent
   multiples. The two ends are probed first, the last multiple before
   one fragment: a candidate that has the inodes at the last multiple
   takes it, and one that lacks them at both ends has no density and is
   raised as one that does not fit. A small candidate can be too small
   for its metadata at one fragment per inode and not at the last
   multiple, so the first probe decides nothing about the second. Neither
   the loop nor the bisection assumes a
   [monotone fit](design-ufs.md#settings-and-sizing): the loop returns its
   first fit, which is not claimed to be the smallest volume, and the
   bisection a density that fits while its next multiple does not, the
   largest only where the inode count falls as the density rises. A size
   and a density are used only when their own derivation holds the plan,
   so neither search can return a volume that does not. Each
   derivation is one unit of work and observes cancellation, which bounds
   the loop by the work budget. The derived superblock
   must then pass `fsimg_ufs_validate_sblock()` with no finding of either
   class; a failure is a corrupt plan, `FSIMG_ESTATE`.
4. **Summary.** Fill `fsimg_plan_info_t`. The common
   [loss policy](design-metadata-loss.md) installs the loss count after
   every pass has succeeded.

Planning keeps in scratch the rows, one fixed-size record per entry. It
opens no source: it reads no content and asks for no source's ranges.

## Emission

Emission runs after the common writer has zeroed the volume, so every
range it does not write is already the zero range the format design
requires: the boot area, inode blocks beyond each group's initialized
count, free fragments and the tail of each block. The same holds for an
allocated block under a ZERO range of its source, which the copy skips:
the block reads as zeros and the output file stays sparse on the host.
Each emission buffer, a level's indirect block, the inode block, the group
block, the summary-area block and the directory chunk, is zeroed when it
begins a new block, so no byte of an earlier block or entry is written
again.

1. **Entries**, in catalog order. For each row the layout iterator runs
   again from the row's start position, with `ufs_sequence_address()`
   applied:
   * the entry's runs are appended to the claims, an ownership-run
     instance like verification's;
   * each indirect block is filled in its level's buffer as its children
     are placed and written when its span ends;
   * a directory's chunks are generated by `write-dir.c`, with each
     child's inode number from its catalog position, and written at their
     addresses; a file or a mapped link is one placed copy whose regions
     a second run of the iterator supplies, after the entry's indirect
     blocks are written, and it has no hole: no pointer within its size
     is zero;
   * the inode is encoded with its pointers, an inline link's target from
     the [link-target read](design-emission.md#encoded-link-targets), and
     its check hash, into the inode block buffer.

   The inode block buffer is written each time it is closed, and two
   events close it: an inode that belongs to another block, and the end
   of the rows. The second is a write of its own, made after the last row
   and before step 2, since no later inode closes the block that holds
   the last inode; a volume whose only entry is the root has no other
   write of an inode block.
2. **Groups**, in group order. Append the ranges the format owns, the
   summary area at the `fs_csaddr` the plan fixed among them, and seal
   the claims. For each group the deriver builds the header block exactly
   as verification's pass 2 does, from the claim cursor and from the kinds
   of the rows whose inodes the group holds, so the writer has no map of
   an empty group to start from and no reservation the claims do not
   state. Where verification passes it a stored header's values the
   writer passes its own: the
   [initialized count](design-ufs.md#inodes-1), the format time, and zero
   rotors and unreferenced count. The writer then sets the check
   hash, writes the block, appends the group's counts to the summary area
   and adds them to the totals. The summary area is written a block at a
   time: when a block of it fills and, after the last group, once more
   for the fragments that remain.
3. **Superblocks.** Encode the primary with the totals, compute its hash
   and write it with the recovery record; then write each group's copy
   with its own location and hash.

Each check hash is computed once, over the final bytes of its object, in
the step that writes it. The claims make the maps a description of what
step 1 placed, not a second computation of it, and the claim cursor
refuses an overlap, so a layout defect fails emission instead of producing
a volume whose maps disagree with its files.

The output is a function of the catalog (order, names, metadata, sizes and
content), the settings and the format time. It does not depend on source
order, budgets, scratch placement, sort fan-in, locale or time zone, nor
on whether a source reports its zeros as a ZERO range or as DATA.

## Concurrency and failure

The driver starts no thread and shares no mutable state: the geometry and
the feature decision are immutable after open, and a window is replaced
whole by the operation that needs another block, so a failed operation
leaves each window valid or empty. Verification owns its streams and
buffers and releases them on every exit, and its failure invalidates the
walker's snapshot as the common entry point states. A failed planning pass
or emission step fails the writer, and the output coordinator publishes
nothing. A source that changes between planning and emission fails the
copy that meets it.

## Resource bounds

Memory at the largest block size, 65536 bytes:

| Operation | Memory | Scratch | I/O |
| --- | --- | --- | --- |
| Probe | None | None | The common prefix read |
| Open | The prefix, 66912 bytes, and one superblock, at most 8192, both released; then six blocks, 384 KiB | None | Prefix, superblock, group 0's header, the root's inode block |
| Listing | Open's | The walker's directory stack | Per directory its blocks; per entry at most a header and an inode block |
| Content | Open's | None | One read per indirect block entered; data by common delivery |
| Verification | Open's, a second group block, one parsed superblock copy and one 64 KiB verification buffer, for each group's superblock copy, the summary area and then payload; the sort's run buffer | Claims, 24 bytes per coalesced run; inode records and references, 24 bytes each with the stream frame; while one sorts, the records, the sort's input and its two working stores, the claims being freed before the references sort | Each group's superblock copy once, its header twice, its initialized inode blocks once; every indirect block once per inode holding it; directories once; payload once per inode when requested |
| Planning | One directory chunk; the paged array's cache | Rows | None on a volume or a source |
| Emission | One inode block, three indirect blocks, one group block, one summary-area block, one directory chunk, the transfer buffer | The claims | Payload once; metadata writes proportional to inodes, indirect blocks, directory chunks and groups |

No bound depends on the volume's size, a file's size or a directory's
width. Work is charged per inode decoded, per indirect block read, per
directory chunk and per content batch, so a volume of deep, empty pointer
trees ends at the work budget. Pointers that all name one indirect block
end verification's scan as corruption once the fragments claimed exceed
the volume's. Every loop observes cancellation.

## Failure classification

The driver reports the format design's
[classes](design-ufs.md#failure-classification). `codec.c`, `super.c`,
`geometry.c` and `group.c` return `FSIMG_ECORRUPT` or `FSIMG_EUNSUPPORTED`
with a static phrase naming the field, the feature or, from the imported
validation, the failed comparison. Budget and I/O errors pass through
unchanged. `prepare` and `replay` report decoder rejections under
`FSIMG_OP_READER`, so salvage steps over the entry. Diagnostics quote at
most one bounded, escaped name and never stale bytes of a directory slot,
an uninitialized inode or the mount-point field.

Writer:

| Condition | Status |
| --- | --- |
| A setting outside its rule; an explicit density the derivation changes; a label outside the set; an unset identifier outside reproducible mode | `FSIMG_EINVAL` |
| Writing `ufs1`; a kind the profile lacks, from the common capability check; a file above the size limit; a directory above `0x7fffffff` bytes or past the link limit | `FSIMG_EUNSUPPORTED` |
| An exact size that does not hold the plan or is [too small](design-ufs.md#geometry) for its metadata, naming the size the search from it fits at; a volume too large for its block and fragment sizes | `FSIMG_ERANGE` |
| A source that changes between planning and emission | `FSIMG_ESOURCE_CHANGED` |
| A derived superblock the validation refuses; overlapping claims at emission | `FSIMG_ESTATE` |
| A placed copy whose regions fail its preflight, or whose second run leaves the volume or ends before the bytes do, from the [common copy](design-emission.md#placed-copy) | `FSIMG_ECORRUPT` |
| Budget, scratch or work exhausted | `FSIMG_ELIMIT` |

## Tests

The format design's
[acceptance matrix](design-ufs.md#acceptance-and-independent-validation)
lists the witnesses and seeded failures, each family a table in one of the
programs below. The pairs this design adds prove each construction ran:

| Construction | Passes | Seeded failure |
| --- | --- | --- |
| Lazy bound precedes decoding | An entry in the last initialized inode | An entry naming the first uninitialized inode, whose bytes hold a well-formed inode with a correct hash: `FSIMG_ECORRUPT`, with no read of its block |
| Windows keyed by address | A read across every indirect boundary, with one read per indirect block | A short read of an indirect block, then the same request again: the error again, never bytes |
| A walk reports by path | A clean volume verifies | Two inodes sharing one indirect block, the first read before verification: the overlap is reported |
| Snapshot refusal in the descent | A snapshot lists; verification is incomplete | Its content read: `FSIMG_EUNSUPPORTED`; a directory with the snapshot flag: `FSIMG_ECORRUPT` |
| A snapshot's allocation is not derived | A volume with a snapshot that holds blocks, under payload verification: incomplete naming the snapshot, with no read of a block its pointers name | On that volume, an ordinary file's block count off by one in pass 1, two ordinary inodes claiming one fragment at pass 2's drain, and the snapshot's link count off by one in pass 4: each `FSIMG_ECORRUPT` |
| Payload once per inode | A file with three names adds its size once to the bytes read | The same file with a wrong link count: `FSIMG_ECORRUPT` with no content read |
| Ownership before content | A clean volume under payload verification | A hundred inodes claiming one extent: refused before pass 3 with no content read |
| One group deriver, whole headers | Writer output verifies at every size pair | The generator's own maps with one bit flipped, and a header with one reserved byte set, hashes recomputed: pass 2 names the group |
| Reservations are claims | A generated volume whose summary area lies in its second group verifies, as does the `growfs` fixture of E1 | That volume with the fragments behind group 0's inode blocks marked used and unclaimed, counts and hashes recomputed: pass 2 names group 0 |
| Last inode block written | A volume whose only entry is the root opens and lists | The end-of-rows write stubbed out: open fails at the root, whose inode reads as unallocated |
| Claims describe emission | Byte identity of repeated runs | A layout iterator stubbed to repeat a run: emission fails at the seal |
| Shifts proved before use | Every size pair opens | `fs_fshift` of -1 under valid sizes: `FSIMG_ECORRUPT` naming the shift, clean under UndefinedBehaviorSanitizer |
| Offsets bounded at open | A UFS1 volume with sixteen cylinders per group | An `fs_old_cpg` whose tables wrap a 32-bit sum back to the stored offsets: `FSIMG_ECORRUPT` at open, with no group read |
| Assumed identity selects as the probe does | Under an assumed `ufs1`, a volume whose home is 0 opens and verifies as without the flag, and one on which a UFS2 residue stands at 65536 opens | The home-0 volume with its magic zeroed: `FSIMG_ECORRUPT` from the validation of the bytes at 8192; a home-8192 volume with its magic zeroed opens and its verification refuses, naming the magic |
| Three parse modes | An assumed `ufs2` identity on a zeroed magic opens, and its verification refuses; every backup parses, whether its `fs_sblockactualloc` is its own offset, zero or the primary's 8192 | The primary given a backup's offset as its `fs_sblockactualloc`, hash recomputed: `FSIMG_ECORRUPT` naming the field at open, which the copy mode alone leaves unchecked |
| One form of pointer area | An inline link whose target bytes form valid addresses verifies and claims nothing | A device with a second nonzero word: `FSIMG_ECORRUPT`; `ufs_map()` given an inline link: `FSIMG_ESTATE` |
| Unused slots scanned in hand | A file ending inside an indirect block verifies | An empty file with a nonzero direct pointer, and a nonzero entry after the last one needed: `FSIMG_ECORRUPT` with no further read |
| Scan bounded by the volume | A volume with every fragment claimed verifies | A double-indirect block whose entries all name one indirect block: `FSIMG_ECORRUPT` in pass 1, under a work budget the unbounded walk would exhaust |
| One record per directory | A directory of a thousand subdirectories | Forty nested directories, each named twice by its parent: `FSIMG_ECORRUPT` at the root's preparation |
| Sizes fixed, sizing recovers | An empty catalog and a one-file catalog size automatically at every size pair, 512/4096, 1024/4096, 2048/4096, 4096/4096, 1024/8192, 2048/16384, 4096/32768, 8192/65536 and 65536/65536, each to a volume that verifies; over every volume size up to a bound, the derivation's next size for a too-small volume is above it and at most the next size that derives, and the validation accepts every superblock the derivation returns. At the default sizes the derivation needs 50 fragments, 48 of them the size from which `newfs -N` accepts a UFS2 volume, so the eight-block floor binds | An exact size one fragment below each automatic size: `FSIMG_ERANGE` naming the automatic size; a volume too large for 4096-byte blocks, set and defaulted: `FSIMG_ERANGE` |
| Placed copy preflight | A file with indirect blocks copies in constant memory | A callback stubbed to give a last region past the volume: `FSIMG_ECORRUPT` before the source opens |
| Buffers zeroed per block | An indirect block with one pointer, written after a full one, is zero past the pointer | The reset stubbed out: the comparison with the generator names the block |
| Unclean is never certified | A clean volume completes | The same volume with the clean byte cleared, hash recomputed: incomplete naming the state |
| Reading reconciles no count | A volume whose root directory stores eight times its block count, hashes recomputed, lists and extracts every entry | The same volume verified: `FSIMG_ECORRUPT` naming inode 2's block count. A volume whose free-inode total exceeds `ipg * ncg`, hash recomputed: `FSIMG_ECORRUPT` at open, naming the check |
| A copy's own flags decide its hash | A volume whose primary keeps hashes and whose copies keep none verifies | One copy given flag `0x200` and hash bit `0x01` with a zero hash word: `FSIMG_ECORRUPT` naming the copy |
| The record's group count is free | A grown volume whose recovery record holds the earlier group count verifies | The record's `fs_fpg` changed: `FSIMG_ECORRUPT` naming the record |

| Program | Covers |
| --- | --- |
| `tools/ufs/ufsinspect.rb` | The independent structure dumper the fixtures are checked with |
| `test/ufs-gen.c`, `test/ufs-gen.h` | An image generator written from the format design with its own offset tables, sharing no code with `lib/formats/ufs/` or the import: both versions, every kind, pointer trees to triple indirection, tails, holes, deleted records, attributes, snapshots, a summary area in any group, maps and counts, check hashes; per-field mutation with hash repair |
| `test/ufs.c` | Codecs at every field; the candidate rule; each fatal and non-critical validation check; flags, hashes and state; geometry at every size pair against the generator; inode fetch; the mapper at every boundary; directory rules and the parent rule; content through common delivery; every failure class. The imported functions against plain restatements: fragment accounting for all 256 map bytes at each fragment count, the block tests, and the geometry derivation against recorded `newfs` values |
| `test/driver-contracts.c` | The `ufs1` reader profile and the `ufs2` reader and writer profile of the [contract suite](design-driver-contract-tests.md), with a `ufs2-round-trip` profile running the reader scenarios on the writer's own output |
| `fuzz/ufs.c` | Probe, open, inode fetch, mapping, directory parsing and verification with check-hash repair, and the imported validation, group offsets and geometry derivation on arbitrary superblocks, sizes and settings, under finite limits |
| `test/spec/lib/fsimg_spec/ufs.rb`, `test/spec/lib/fsimg_spec/ufs/`, `test/spec/suite/ufs/` | The [specification harness](design-spec-testing.md)'s model of the core UFS2 profile: superblock, group headers, inodes, direct and single-indirect files with tails, directories, the three hashes; rule-derived valid and invalid images |
| `test/ufs-verify.c` | Every verification finding and incomplete reason, each on a volume that otherwise verifies |
| `test/ufs-integration.sh.in` | Producer fixtures compared with their manifests, bare, in `gpt` and compressed; mutated fixtures compared with `fsck_ffs -n`; live-state and foreign fixtures; release images against a kernel mount; each skipped explicitly when absent |
| `test/ufs-scale.c` | I/O calls, peak scratch and RSS under the minimum budget: large files, a wide directory, thousands of groups, on sparse fixtures |
| `test/ufs-faults.c` | Allocation, short-read, scratch, write, flush, source-change and cancellation faults at every step of open, read, verification, planning and emission, each followed by a cleanup check |
| `test/ufs-write.c` | Round trips through the reader and verifier; byte identity across source order, budget, scratch and time zone; a poison scan of every byte emission does not write; every setting and refusal; sizing and minimization |
| `tools/ufs/qualify.sh` | `fsck_ffs`, both kernels and the read-write cycle on the writer's outputs |
