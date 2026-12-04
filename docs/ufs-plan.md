# UFS implementation plan

This plan defines and orders the work that adds the FreeBSD Unix File System
to fsimg: a reader and full verifier for UFS1 and UFS2, then a UFS2 writer
whose output `fsck_ffs` accepts and the FreeBSD kernel mounts. The
authoritative designs are [the format design](../specs/design-ufs.md) and
[the driver design](../specs/design-ufs-driver.md), original documents in the
present tense that cite their evidence. They are written ahead of the native
evidence, which FreeBSD's permissively licensed sources make possible, and
name the observations that close each open value; stage 2 revises them where
the evidence differs.

The concrete targets are volumes that FreeBSD's `newfs` and `makefs` create,
volumes a running FreeBSD system leaves behind (soft updates, journaled soft
updates, snapshots, extended attributes), FreeBSD release VM images, and
fsimg volumes that FreeBSD mounts as ordinary data or root filesystems.
Volumes from NetBSD and OpenBSD share the layout and read when they use no
feature foreign to FreeBSD.

UFS differs from the formats fsimg already supports in ways that shape the
plan. Its geometry is derived: cylinder groups, their metadata positions and
the inode table follow from a handful of superblock fields, so one geometry
function serves the probe, the reader, the verifier and the writer. Its
allocation unit is the fragment while its addressing unit is the block, so
the mapper and the verifier must agree on the fragment-tail rule. It has no
journal fsimg could replay, yet live systems leave unclean volumes whose
soft-updates guarantees differ from a crashed volume without them. And
UFS2 initializes inode blocks lazily, so bytes inside the inode table can be
stale and must never be decoded.

The working agreement applies unchanged. Designs come before code. Every
stage gets the review subagent and the external `aireview` review. A failing
regression test comes before any non-trivial fix. Each stage ends in one
coherent commit, or a few, and skipped checks are reported. No calendar
estimate substitutes for a gate.

## Goals and non-goals

Goals:

1. Read FreeBSD UFS1 and UFS2 volumes, bare or inside a GPT `freebsd-ufs`
   partition or a compressed or disk-image container, through `i`, `t`, `x`,
   `x -O` and `W`: regular files with holes and fragment tails, directories,
   symbolic links of both forms, FIFOs, sockets and device nodes. Resources
   are bounded at any legal geometry, and every failure falls into the
   closed status classification.
2. Verify completely, as `fsck_ffs -n` does: geometry and backup superblocks,
   cylinder groups and their check hashes, inode rules, exclusive fragment
   ownership, the three bitmaps, the summaries and link counts.
3. Read volumes a live system wrote: soft updates, an unclean volume, a
   journal fsimg does not replay, snapshots, extended attributes and ACLs,
   each with the documented policy instead of a silent misreading.
4. Create UFS2 volumes that `fsck_ffs -n -f` reports clean, that the FreeBSD
   kernel and the Linux `ufs` driver mount read-only with every file matching
   its source, and that FreeBSD then mounts read-write, modifies and checks
   clean again.

Non-goals:

* A UFS1 writer. UFS1 stays read-only: its 32-bit times end in 2106, its
  32-bit block addresses limit the volume, and current FreeBSD creates UFS2
  by default.
* Big-endian volumes, NetBSD's write-ahead log and Apple UFS, which are
  recognized and refused by name, and Solaris UFS, which no source
  identifies and which fails validation as corrupt.
* Reading a BSD disklabel. An MBR `0xA5` slice is opened as a volume only
  where the filesystem begins at the slice start; a `bsdlabel` scheme is a
  later, separate [layer design](../specs/design-layers.md).
* Replaying a soft-updates journal, repairing a volume, or reading snapshot
  contents.
* Writing soft updates, a journal, extended attributes, ACLs, file flags,
  hard links or snapshots: the common entry model and catalog have no
  representation for most of these, and the rest are one `tunefs` away on
  FreeBSD.

## Inputs and their standing

| Input | Standing | Use |
| --- | --- | --- |
| FreeBSD `sys/ufs` headers (`fs.h`, `dinode.h`, `dir.h`, `extattr.h`), `ffs_subr.c` and `ffs_tables.c` at commit `975e3605ebb1`, the commit fsimg's SHA-256 came from | BSD-3-Clause; `dinode.h` BSD-2-Clause and BSD-3-Clause; `extattr.h` BSD-2-Clause | Imported under their notices where the format design's [imported code](../specs/design-ufs.md#imported-code) table decides so (owner decision 5): structure declarations and address macros, superblock validation, the fragment table and fragment accounting, block-map helpers; otherwise the layout reference |
| FreeBSD `newfs` `mkfs.c`, `fsck_ffs`, `libufs`, `makefs` `ffs/mkfs.c` and `ffs/ffs_alloc.c` | BSD-2-Clause or BSD-3-Clause | `newfs`'s geometry derivation is a candidate for the writer; `fsck_ffs` is the verifier's rule reference, its in-memory pass logic not imported |
| FreeBSD `makefs` `ffs.c` | BSD-4-Clause | Behavioural reference only; its advertising clause rules out import |
| FreeBSD `newfs`, `makefs`, `fsck_ffs`, `dumpfs`, `ffsinfo`, `fsdb`, `tunefs` on the FreeBSD host | External programs, run on disposable images only | Fixture production, field dumps and the structural oracle |
| FreeBSD kernel, read-only `md` mounts under `sudo` on the FreeBSD host | External oracle by mounting only | The authoritative acceptance test |
| Linux kernel `ufs` driver in the Linux check VM (`ufstype=ufs2`, `44bsd`) | External oracle by mounting only; GPL source not read for code | A second, independent kernel reader |
| NetBSD `makefs` and `kusumi/makefs` | BSD-licensed producers | Foreign-layout and big-endian fixtures for refusal and compatibility tests |
| FreeBSD release VM and memstick images | Real-world specimens, untrusted | Reader interoperability at scale |

## Existing owners the driver reuses

The common contracts cover UFS: the
[format descriptor and probe](../specs/design-formats.md#format-descriptors-and-profiles),
[prepared directories](../specs/design-directories.md) with the portable
name profile, [logical content](../specs/design-content.md) with zero
extents for holes, [emission](../specs/design-emission.md),
[sizing](../specs/design-sizing.md),
[POSIX metadata](../specs/design-metadata.md),
[device nodes](../specs/design-device-nodes.md), the
[layers](../specs/design-layers.md), the
[verification helpers](../specs/design-verification-helpers.md) for
exclusive fragment ownership, and the
[metadata scratch primitives](../specs/design-storage.md#metadata-scratch-primitives)
for link counts and reference streams. CRC-32C for the metadata check
hashes is already in `lib/core/crc32c.c`. QNX4 is the structural template
for a bitmap-allocated writer, HFS Plus for an unclean-volume policy, and
EROFS for the parent rule and the reference-stream verifier.

No new codec, optional library or container is needed.

## Imported code

FreeBSD's UFS code is reused where that is the better choice, decided piece
by piece: a self-contained computation whose exact behaviour is itself the
definition, such as the fragment table, fragment accounting, superblock
validation or `newfs`'s geometry derivation, and which survives
adaptation largely intact. Code whose adaptation would rewrite most of it,
or would bring assumptions fsimg must not have, such as decoding by
overlaying a structure on volume bytes, `fsck_ffs`'s in-memory per-inode
tables or the kernel's buffer cache, is written as project code with
FreeBSD as its reference. An imported file keeps its notice, names its
source file and commit, and lists every adaptation in a comment, as
FreeBSD's SHA-256 and Apple's LZFSE decoders do, and its license text goes
under `third-party/`. The [format design](../specs/design-ufs.md) records
the decision for each candidate. Import never relaxes a contract:

* On-disk bytes reach imported code only after bounded I/O has read them and
  an explicit little-endian decoder has filled the in-memory structure; no
  structure is read straight off the volume, so big-endian hosts and
  unaligned fields need no special case.
* Imported code allocates through the context, never exits or prints, and
  keeps no kernel buffer cache. Its public entry points take the driver's
  names, and project types keep their `_t` typedefs.
* `fsck_ffs` holds per-inode state in memory, so its passes are not
  imported: the verifier is project code that checks the same rules over
  external sorts and ownership runs, so memory stays bounded.
* Imported code is fuzzed and run under the sanitizers like project code;
  fsimg owns its fixes.

## Common changes

UFS needs these changes outside its driver. Each is specified in its owning
design before its code lands, in the stage named, without a UFS-specific
branch in common code:

1. **Registration rows**, stage 3 for the reader and stage 7 for the
   writer: `ufs1` and `ufs2` in the format and stack names; the partition
   type `freebsd-ufs` (GPT `516E7CB6-6ECF-11D6-8FF8-00022D09712B`, MBR
   `0xA5`, the default GPT name `sgdisk` assigns) with `ufs1` and `ufs2`
   mapping to it; identifier role 7, the UFS filesystem identifier, in the
   [identifier rule](../specs/design-layers.md#identifiers); the sizing,
   metadata-loss and device-node table rows; `README.md`, `docs/fsimg.1`,
   `docs/libfsimg.3` and `NEWS`.
2. **Placed copy**, stage 6: the common copy takes a file's destination
   regions from a driver callback one region at a time instead of an array
   the driver builds, so a UFS file interrupted by indirect blocks and group
   metadata is copied in constant memory. Specified in the
   [emission design](../specs/design-emission.md); the existing array form
   becomes a callback over the array, so other writers are unchanged. The
   UFS writer also derives its maps from the
   [ownership runs](../specs/design-verification-helpers.md), which that
   design extends from verification to a writer's own claims.
3. **Format write settings** `ufs_block_bytes` and `ufs_bytes_per_inode`,
   the fragment size through the common `allocation_unit_bytes` and its
   `cluster=` key, and the filesystem identifier, in the
   [settings catalogue](../specs/design-settings.md), the worker job and the
   CLI, refused by every other format, stage 6.

## Design decisions

The designs record these with their rationale.

1. **One descriptor, two names.** `ufs1` and `ufs2` share a descriptor and a
   driver; the superblock magic selects the variant, as the signature
   selects HFS Plus or HFSX. Writing `ufs1` is `FSIMG_EUNSUPPORTED`.
2. **FreeBSD's superblock search, as identity.** The probe looks where
   FreeBSD looks, in FreeBSD's order, and takes the first superblock whose
   recorded location is where it was found, so fsimg and the kernel choose
   the same superblock on a reformatted disk. Where FreeBSD falls through to
   the next location after a superblock fails validation, fsimg reports the
   volume corrupt instead of silently reading an older filesystem beneath
   it. A byte-swapped magic is a recognized, unsupported claim.
3. **One geometry function.** Group boundaries, the positions of the backup
   superblock, group header and inode table, and the data area derive from
   validated superblock fields in one place, used by the reader, the verifier
   and the writer's plan, so they cannot disagree about where metadata lies.
4. **Closed flag tables, refusal at open.** Every `fs_flags` and
   `fs_metackhash` bit has a stated meaning; an unknown `fs_flags` bit, a
   foreign feature or the 4.2 inode format fails before the root is read,
   so no partial view exists. An unknown check-hash bit changes no decoding,
   so it is read and makes verification incomplete.
5. **No replay; unclean is stated.** An unclean volume reads under the
   rule the format design gives, and its state is reported; fsimg never
   applies a journal and never certifies an unclean volume.
6. **Lazy initialization bounds the inode table.** An inode at or beyond its
   group's initialized count is unallocated by definition and is never
   decoded, so stale bytes in the table cannot become entries.
7. **One mapper.** Logical block to fragment address through direct and
   three indirect levels, with the fragment-tail rule and holes as zero
   extents, serves content delivery, directories, long symbolic links and
   verification. Indirect trees have fixed depth, so no cycle exists.
8. **The parent rule instead of a visited set.** A directory's `..` must
   name the directory being walked from, so a reachable directory has one
   parent and no cycle is reachable; verification's reference stream refuses
   a directory named twice.
9. **Fsck-equivalent verification, bounded.** Ownership, bitmaps, summaries
   and link counts are derived through external sorts and the common
   ownership runs, never an in-RAM inode or block table.
10. **One writer layout.** Newfs-equivalent geometry; inode numbers in
    catalog order from the root; contiguous allocation by one forward
    cursor in catalog order, indirect blocks before the data they map and
    fragment tails at the cursor; every block allocated, holes never
    written. The layout depends only on the catalog and settings.
11. **A writer awaiting qualification is unregistered**, as for the QNX,
    APFS and EROFS writers.

## Evidence questions

Stage 1 answers these, each tied to the experiment that answers it and the
stage that consumes it. Every provisional value in the designs is listed. An
answered row will point to the research record's evidence answers; the
designs carry the answers themselves.

| Question | Evidence | Consumer | Status |
| --- | --- | --- | --- |
| Superblock locations real producers use; `fs_sblockloc` for UFS1 and UFS2; the stale-superblock cases FreeBSD skips; check-hash defaults and the exact superblock hash range; which backup-superblock fields equal the primary's | E1 | Stages 3, 4, 6 | [Answered](ufs-research.md#evidence-answers) |
| Inode time encodings at the limits; `di_gen` and the inode check hash; `di_blocks` accounting with indirect and extended-attribute blocks | E2 | Stages 3, 4 | [Answered](ufs-research.md#evidence-answers) |
| The fragment-tail rule at every boundary; holes at every indirect level; files using triple indirection | E3 | Stages 3, 4 | [Answered](ufs-research.md#evidence-answers) |
| Directory block layout after kernel deletions; `d_type` on every producer; the record-length rules `fsck_ffs` enforces | E4 | Stages 3, 4 | [Answered](ufs-research.md#evidence-answers) |
| Device-number encoding; the inline symbolic-link boundary; whiteout entries | E5 | Stage 3 | [Answered](ufs-research.md#evidence-answers) |
| `cg_initediblk` on fresh and used volumes; the bytes beyond it | E6 | Stages 3, 4, 6 | [Answered](ufs-research.md#evidence-answers) |
| Unclean, soft-updates, journaled and snapshot volumes from a live kernel; extended attributes and ACLs; quota files; gjournal | E7 | Stages 3, 5 | [Partly answered](ufs-research.md#evidence-answers) |
| UFS1 from `newfs -O1`, `makefs` and old FreeBSD releases; rotational-layout fields | E8 | Stages 3, 4 | [Answered](ufs-research.md#evidence-answers) |
| NetBSD and `kusumi/makefs` FFS volumes; big-endian identity; WAPBL flags | E9 | Stages 3, 5 | [Partly answered](ufs-research.md#evidence-answers) |
| Kernel and `fsck_ffs` acceptance of the writer's choices; an unlabelled `0xA5` slice; which fields `fsck_ffs` recomputes | E10 | Stages 6, 7 | [Open](ufs-research.md#evidence-answers) |
| Files beyond 4 GiB, 100000-entry directories, thousands of groups | E11 | Stage 5 | [Partly answered](ufs-research.md#evidence-answers) |

## Work packages

Every stage leaves `make -j32 check` passing and follows the gates below.

### 0. Oracles and tools

* On the FreeBSD host, record the release, `newfs`, `makefs`, `fsck_ffs`,
  `dumpfs`, `ffsinfo` and `tunefs` from its base system, and write
  `tools/ufs/md.sh`, the one script that runs anything under `sudo`. It
  copies the fixture into a fresh per-run directory, attaches that copy with
  `mdconfig -a -t vnode -f`, and acts only on the unit that call returned,
  re-checking before every `newfs`, `tunefs`, `mount` or `mksnap_ffs` that
  the unit is still backed by its own copy. It mounts read-only to record
  `find`, `stat` and SHA-256 output, or read-write for the live-state
  recipes and the writer's modify cycle, and always unmounts and detaches,
  on failure and interruption too.
* Record the Linux check VM's kernel `ufs` configuration and a read-only
  loop-mount procedure for `ufstype=ufs2` and `44bsd`. If the module is
  absent, record that and continue: the FreeBSD kernel is the gate.
* Build `kusumi/makefs` under `~/.local/share/fsimg-oracles/makefs` on macOS
  and in the Linux check VM, and record whether a NetBSD guest is available
  for NetBSD `makefs` and `fsck_ffs`.
* Add `tools/ufs/`: `capture.rb`, which builds a named fixture from a recipe
  on the FreeBSD host with its command record, tool versions, SHA-256 and
  `dumpfs` output; and `ufsinspect.rb`, a structure dumper written from the
  format design independently of `lib/`, which prints every field the design
  tabulates, recomputes the check hashes and walks every block map. These are
  project tools under the Ruby and style rules. Fixtures live outside the
  repository in the directory named by `FSIMG_UFS_FIXTURES`.
* **Gate:** tool identities and procedures are in `docs/ufs-research.md`. If
  no kernel mount is available, stop and ask the owner: without it no writer
  stage can close.

### 1. Evidence corpus

Each experiment varies one property on disposable images and records the
fixtures, their command records and the oracle output:

| Experiment | Procedure |
| --- | --- |
| E1 Geometry | `newfs` and `makefs` UFS2 and UFS1 at sizes from the smallest accepted to sparse multi-terabyte images, at every block and fragment size pair; check hashes on and off; `dumpfs` of every superblock and backup; a UFS2 laid over a stale UFS1 and the reverse; volumes grown by `growfs` far enough to move the summary area; each superblock check-hash byte flipped and checked by `fsck_ffs -n` |
| E2 Inodes | Files with owners above 65535, times before 1970, past 2038 and with nanoseconds, every settable `chflags` flag; `fsdb` dumps of `di_gen` and the inode check hash; `di_blocks` for files with and without indirect blocks and extended attributes |
| E3 Data | Files of 0, 1, fsize-1, fsize, bsize-1, bsize, bsize+1, 12 blocks minus one fragment, 12 blocks, 12 blocks plus one, and sizes reaching double and triple indirection through sparse files; holes at every level |
| E4 Directories | 1- and 255-byte names, invalid UTF-8, a directory filling many blocks, entries deleted and created by the kernel so records coalesce, nested directories, the root's `..` |
| E5 Kinds | FIFOs, sockets, character and block devices with large numbers created by `mknod` as root, symbolic links of `maxsymlinklen - 1`, `maxsymlinklen` and 1023 bytes; a `mount_unionfs` whiteout |
| E6 Lazy initialization | `dumpfs` `initediblk` of every group on fresh volumes and after creating more inodes than one group's initial share; the bytes of the inode table beyond it |
| E7 Live states | Images copied from an `md` device while mounted with soft updates, with journaled soft updates (`tunefs -j enable`) after writes without unmount, with a snapshot (`mksnap_ffs`), with quotas, with POSIX.1e and NFSv4 ACLs (`setfacl`) and user and system extended attributes (`setextattr`); a gjournal-labelled volume; a copy taken while directories are renamed within one parent and between two, kept when it shows a directory under two names or with a `..` that names its old parent |
| E8 UFS1 | `newfs -O1`, `makefs -o version=1`, and specimens from old FreeBSD releases where available; the rotational and old-format fields each sets |
| E9 Foreign producers | NetBSD `makefs` FFSv1 and FFSv2 little- and big-endian, `kusumi/makefs`, a NetBSD WAPBL volume where a NetBSD guest exists; each read by `fsck_ffs -n` on FreeBSD for comparison |
| E10 Writer probes | Through stage 7's qualification: the writer's own output checked by `fsck_ffs -n -f` with every message recorded, mounted by both kernels, mounted read-write by FreeBSD, modified, unmounted and checked again; an unlabelled `0xA5` slice; minimal and maximal block and fragment sizes |
| E11 Scale | Files beyond 4 GiB and into triple indirection through sparse sources; a directory of 100000 entries; a volume with thousands of groups; the FreeBSD release VM images |

* **Deliverable:** `docs/ufs-research.md`: sources and licenses, tool
  identities, per-experiment observations, and for each evidence question an
  answer with its fixture or an open status naming what it blocks.
* **Gate:** every row consumed by stages 3 to 5 is answered or explicitly
  open with the design's safe default applied.

### 2. Design revision and tables

* Edit the evidence into the format and driver designs: provisional values
  become stated rules or stay provisional with their safe default; every
  closed table (`fs_flags`, `fs_metackhash`, inode kinds, directory types,
  failure classes) is final.
* Copy the common rows into their owners: the partition type into the layer
  design's type table, role 7 into the identifier rule, and the sizing,
  metadata-loss and device-node rows; the UFS sections of
  `specs/design-formats.md` and `specs/architecture.md` agree with the
  designs.
* **Gate:** the review subagent and `aireview` review the revised designs;
  no code lands before they pass.

### 3. Reader: probe, open, mapping and directories

* The FreeBSD pieces the format design chose to import, with their notices
  and adaptation comments, and their `third-party/` license texts.
* The modules of the [driver design](../specs/design-ufs-driver.md#modules):
  `ufs.h`, `descriptor.c`, `codec.c` (pure decoders), `super.c`,
  `geometry.c`, `group.c`, `inode.c`, `read.c`, `map.c`, `directory.c`,
  `content.c`, `xattr.c`, with every refused feature failing at open.
* Registration of the reader and its rows (common change 1); build wiring
  and `EXTRA_DIST`.
* `test/ufs-gen.[ch]`, an independent image generator; `test/ufs.c`; the
  contract-suite profile; `fuzz/ufs.c`; and the specification harness's UFS
  model.
* **Gate:** `i`, `t`, `x -O` and `x` agree with the source manifests (names,
  kinds, sizes, modes, owners, times, SHA-256 of contents) of every E1 to E6
  and E8 fixture, bare and inside `gpt` and a compressed container; every
  mutation in the format design's matrix fails with its class.

### 4. Verifier

* `verify.c`: superblock and backup comparison, group headers and check
  hashes, the reference stream and parent rule, fragment ownership through
  the common runs, bitmap and summary reconciliation, link counts and
  `di_blocks`, incomplete reasons.
* **Gate:** every clean fixture in which `fsck_ffs -fn` reports no
  inconsistency has the outcome its profile gives it in the format design's
  [verification family](../specs/design-ufs.md#acceptance-and-independent-validation):
  one with a snapshot is incomplete, naming the inode; one with an empty
  symbolic link or a whiteout is unsupported, naming the entry; one under
  another refusal of the volume-state table, such as gjournal, has that
  table's outcome; every other one verifies. Any other finding on a
  fixture is either
  a defect fixed with a failing test first or a rule widened in the design
  from evidence; overlap, bitmap, summary, link-count and second-name
  mutations fail with their class, and `fsck_ffs -n` agrees on each mutated
  image that it is damaged.

### 5. Reader interoperability, live states, scale and faults

* The E7 live-state and E9 foreign fixtures under the designs' policies:
  unclean and journaled volumes read and verify as specified, snapshot
  content is refused by name, extended attributes mark their entries, foreign
  features fail at open by name.
* `test/ufs-integration.sh.in`: the manifest comparison for every fixture,
  and the FreeBSD release images listed and extracted against a kernel mount.
* E11 scale fixtures with I/O calls, peak scratch and RSS recorded under the
  minimum budget.
* `test/ufs-faults.c` across open, read and verification.
* **Gate:** comparisons recorded in `docs/build.md` with tool versions, or
  reported as skipped with the reason; the scale figures hold within the
  session budget.

### 6. Writer, unregistered

* The placed copy in `lib/write/emit.c` (common change 2), with every
  existing writer's output byte-identical before and after.
* `write-ufs.h`, `write-plan.c` (geometry, inode numbering, allocation),
  `write-dir.c`, `write-emit.c`; the setting rows (common change 3).
* `test/ufs-write.c`: round trips through the reader and verifier; byte
  identity across source order, budget, scratch and time zone; a poison scan
  of every unused region; faults.
* **Gate:** every check passes; the writer lands in the second descriptor,
  and the gap is listed in [TODO](../TODO.md).

### 7. Writer qualification and registration

* `tools/ufs/qualify.rb`, run on the FreeBSD host: `fsck_ffs -n -f` with no
  message beyond the summary line; a read-only `md` mount with `find`, `stat`
  and SHA-256 compared with the source; a read-write mount that creates,
  appends to and deletes files, then `fsck_ffs -n -f` clean again; fsimg `W`
  and `t`. The same read-only comparison through the Linux `ufs` driver in
  the Linux check VM (`tools/ufs/qualify-linux.sh`).
* Outputs: empty, small, deep, wide (multi-block directories), sparse-source,
  large-file and every-kind trees; each block and fragment size pair the
  writer accepts; a volume filling all but a fragment; wrapped as
  `ufs2/gpt` and `ufs2/mbr`.
* Writer registration rows and documentation, including `tunefs` for soft
  updates in the manual page.
* **Gate:** `fsck_ffs -fn` reports no inconsistency in any output, and
  every output passes the FreeBSD kernel's
  read-only and read-write cycles; the Linux comparison runs where the
  module exists, and any disagreement with it is explained in the record
  before registration. The record is in `docs/ufs-research.md` under fsimg
  writer output.

## Dependency order

```mermaid
flowchart LR
    S0[0. Oracles] --> S1[1. Evidence]
    S1 --> S2[2. Design revision]
    S2 --> S3[3. Core reader]
    S3 --> S4[4. Verifier]
    S4 --> S5[5. Interop, live states, scale, faults]
    S4 --> S6[6. Writer]
    S6 --> S7[7. Writer qualification]
    S5 --> S7
```

Stages 5 and 6 are independent once stage 4 lands. Stage 7 registers the
writer only after stage 5's interoperability record exists, so the reader
that checks the writer's output is itself qualified.

## Gates for every stage

* **Review before tests.** Launch the review subagent first, before the
  pre-commit test run. Ask it explicitly for bugs and design issues, for
  security and information-leak concerns with the security pass framed in
  the prompt, and for the style guide's readability review citing specific
  functions. Address every Critical and High finding; fix each Medium
  finding or record it in `TODO.md` or the commit message.
* **External review.** Run `aireview` as the working agreement specifies.
  Substantive fixes are reviewed again. A failed or unavailable review is
  reported, never replaced.
* **Tests.** Write a failing regression test before any non-trivial fix.
  While developing run the affected tests (`make -j32 check
  TESTS='test-ufs'`); run `make -j32 check-quick` once on the tree about to
  be committed, plus `make check-spec` when the harness's UFS model or a rule
  changes.
* **Sanitizers.** The coordinating session runs `check-asan`, `check-ubsan`,
  the supported LSan and MSan targets, and `check-fuzz` with `-j16` once on
  the integrated tree before landing; these build from a `make distdir`
  copy, so every new source, test and script is in `EXTRA_DIST`.
* **Platforms.** Linux and FreeBSD run the suite before a stage that touches
  common code lands; the FreeBSD host runs the kernel oracle and the Linux VM
  the second kernel.
* **Privileged steps.** Only `tools/ufs/md.sh` uses `sudo`, and only on
  the `md` unit it attached to its own per-run copy: `mdconfig`, `mount`,
  `umount`, `newfs`, `tunefs`, `mksnap_ffs`, `mknod`, `setfacl`,
  `setextattr` and the file operations of a recipe beneath its mount
  point. Capture and qualification call it; neither runs `sudo` itself.
* **Project hygiene.** New C, shell and Ruby files are ASCII with
  BSD-2-Clause headers. `docs/build.md` records commands, evidence and
  explicit skips.

## Owner decisions

The owner has settled these:

1. **Variants.** FreeBSD UFS1 and UFS2, little-endian, are read; NetBSD and
   OpenBSD volumes read when they use no foreign feature, and foreign
   features and big-endian volumes are refused by name.
2. **Writer.** UFS2 only, registered after `fsck_ffs` and a FreeBSD kernel
   mount qualify it.
3. **Schemes.** Bare volumes and GPT `freebsd-ufs` partitions; a BSD
   disklabel is a later, separate layer design.
4. **Kernel oracle.** `md` mounts under `sudo` on the shared FreeBSD host,
   read-only for comparison and read-write for live-state recipes and the
   writer's modify cycle, only through one guarded script on per-run copies;
   the Linux `ufs` driver is a second kernel.
5. **Reuse FreeBSD code where it makes sense.** A FreeBSD piece is
   imported when that is simpler and safer than writing it, with its notice
   and adaptations recorded; otherwise FreeBSD is the reference.
   `makefs`'s BSD-4-Clause `ffs.c` is never imported. NetBSD sources stay
   references.
6. **Unclean volumes.** A volume that is not clean, soft-updates journal
   included, is read and never certified: listing and extraction proceed,
   the state is reported, and verification runs every rule, fails on any
   finding and otherwise reports the volume incomplete, naming its state.
   The journal is included because its records name links, blocks, moves
   and truncations and cannot hold file content, which E7 confirms on
   three journals. A directory caught half renamed is refused by the
   parent rule, which is not loosened for such volumes. A gjournal volume
   is refused: one that is not clean always, a clean one provisionally
   (E7), as the format design's
   [volume state](../specs/design-ufs.md#volume-state) section gives it.
7. **Superblock findings FreeBSD's validator treats as non-fatal** are read
   and reported, and fail verification; the top eight `fs_flags` bits are
   refused although FreeBSD clears them.
8. **Writer details.** Fragment tails are placed by the single forward
   allocation cursor; generation numbers equal inode numbers; the UFS2
   birth time is read and written as the common `created` field, the
   modification time standing in when an entry has none.
9. **Settings.** `allocation_unit_bytes`, with its existing `cluster=`
   key, is the fragment size, with `ufs_block_bytes` and
   `ufs_bytes_per_inode` beside it; the common inode capacity setting is
   refused.
10. **No holes written; a placed copy.** The writer allocates every block,
    zero ranges included, since host sources never report holes; the
    common copy gains a region callback so memory per file stays constant.

## Risks

* **Live-state variety.** Soft updates, journaled soft updates and
  snapshots leave states that only a running kernel produces. E7 captures
  them; a state it cannot reproduce keeps the design's safe default, which
  reads nothing it cannot validate and never certifies.
* **Undocumented producer quirks.** Older FreeBSD releases and other BSDs
  may write fields current FreeBSD never does. A disagreement is resolved
  from a fixture, recorded in the research record, and never by widening the
  rules without one.
* **Shared host.** The FreeBSD host is shared, so privileged steps are
  confined to one script on disposable copies, and load-induced timeouts are
  retried rather than read as failures.
* **Kernel tolerance versus `fsck_ffs`.** The kernel accepts layouts
  `fsck_ffs` reports, and the reverse. The writer is qualified by both, and
  by a read-write mount, so a layout only one accepts does not ship.
* **Imported kernel assumptions.** FreeBSD's code trusts what its callers
  validated and was written for an in-memory, host-order volume. Every
  imported function is reviewed for the arithmetic and bounds it assumes,
  called only on validated structures, and fuzzed; a gap is fixed in the
  import and listed in its adaptation comment.
* **Provenance.** Only BSD-2-Clause and BSD-3-Clause FreeBSD files are
  imported, each with its notice. No NetBSD code and no BSD-4-Clause file
  enters the tree.
