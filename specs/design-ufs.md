# UFS1 and UFS2 reader and UFS2 writer

## Scope and evidence

`ufs1` and `ufs2` denote the two on-disk versions of the FreeBSD fast
filesystem: a volume divided into cylinder groups, each holding a copy of
the superblock, a header with allocation bitmaps, a fixed table of inodes
and data, with files mapped through block pointers in fragment units. The
reader opens one little-endian UFS1 or UFS2 volume and exposes its
namespace and content. The writer constructs a new UFS2 volume from the
source catalog in one deterministic layout: clean, without soft updates and
without a journal. UFS1 is read-only.

Reader and writer are independently registered capabilities. The writer is
registered only after `fsck_ffs` and a FreeBSD kernel mount qualify its
output (see [acceptance](#acceptance-and-independent-validation)).

The format's definition is FreeBSD's own source, read at one pinned
revision: the FreeBSD `src` repository at commit
`975e3605ebb15cbaf5a25c1c9d1f51aed41291d0` (16.0-CURRENT,
`main-n285245-975e3605ebb1`). Where a piece of that source is a
self-contained computation whose exact behaviour is the rule, fsimg imports
it under its notice, and this document cites the imported function as the
rule's definition instead of restating it ([imported code](#imported-code)).
Everything else here is an original description of disk-format facts and
fsimg requirements. The [implementation plan](../docs/ufs-plan.md) orders
the work and the research record, `docs/ufs-research.md`, which the plan's
evidence stage writes, holds tool identities and observations.

Evidence has three meanings here:

* **Established layout**: a byte position, constant or rule the pinned
  FreeBSD source states, cited by the keys of the [sources](#sources) table.
  It establishes what FreeBSD decodes and accepts, not what every producer
  writes.
* **Observation**: a measured property of a named fixture from the plan's
  experiments, produced by `newfs`, `makefs` or a mounted FreeBSD kernel
  and checked by `fsck_ffs`, `dumpfs` and a kernel mount. An observation is
  not a universal format rule.
* **fsimg policy**: a deliberate validation, capability or construction
  rule. It can be stricter than FreeBSD without redefining the format.

A value no observation has yet confirmed is marked **provisional** and
names the experiment that closes it, with the rule that applies if the
experiment cannot answer. Where a provisional rule names no other answer,
the reader refuses the unconfirmed structure with `FSIMG_EUNSUPPORTED` and
the writer never emits it. The [driver design](design-ufs-driver.md) maps
these rules onto the modules, state and algorithms of `lib/formats/ufs/`.

The experiments are:

| Experiment | Establishes |
| --- | --- |
| E1 | Geometry and superblock: `newfs` and `makefs` at many sizes and block and fragment sizes, UFS1 and UFS2, superblock locations, check-hash defaults and coverage, backup superblocks, a volume `growfs` has extended |
| E2 | Inodes: times before 1970, after 2038 and with nanoseconds, owners, flags, generation numbers, the inode check hash, block-count accounting |
| E3 | Data: sizes 0, 1, one fragment, one block less one byte and above, fragment tails, holes, single, double and triple indirection through sparse files |
| E4 | Directories: names of 1 to 255 bytes, directories of many blocks, the entries a kernel leaves after deletions, entry types |
| E5 | Kinds: devices and their number encoding, FIFOs, sockets, symbolic links at the inline boundary, whiteouts |
| E6 | Lazy inode initialization: the initialized-inode count of each group and the bytes beyond it |
| E7 | Live-system states: unclean volumes, soft updates, a soft-updates journal with records not replayed, snapshots, quotas, ACLs and extended attributes, gjournal |
| E8 | UFS1: `newfs -O1`, `makefs` version 1, images from old FreeBSD releases |
| E9 | Foreign producers: NetBSD `makefs` FFSv1 and FFSv2, kusumi/makefs, big-endian volumes, NetBSD's write-ahead log |
| E10 | Writer probes: `fsck_ffs -n` acceptance, FreeBSD and Linux kernel mounts, a volume in an MBR 0xA5 slice, the fields `fsck_ffs` recomputes |
| E11 | Scale: files beyond 4 GiB, triple indirection, directories of 100000 entries, many cylinder groups |

## How UFS works

This section explains the model the rules below serve.

* **Fragments and blocks.** Every address is a fragment number counted from
  the start of the volume. A block is 1, 2, 4 or 8 consecutive fragments
  starting at a multiple of that count. Large files are stored in whole
  blocks; the last block of a small file occupies only the fragments it
  needs, so several small files share one block.
* **Cylinder groups.** The volume is cut into groups of equal size, the
  last possibly shorter. At a fixed offset inside each group lie a copy of
  the superblock, one block holding the group's header and bitmaps, and a
  fixed number of inode blocks; the rest of the group is data. Nothing is
  allocated dynamically except data fragments and the inodes inside the
  fixed tables.
* **Inodes are found by arithmetic.** An inode number is a group index
  times the inodes per group plus an index in that group's table, so an
  inode is located with a division and never searched for. Inode 2 is the
  root directory; 0 and 1 are never files.
* **Files map logical blocks through pointers.** An inode holds 12 direct
  pointers and one pointer each to a single, a double and a triple indirect
  block. Each pointer names a fragment address; zero means the block was
  never written and reads as zeros.
* **Directories are files** of 512-byte chunks holding variable-length
  records: an inode number, a record length, a type and a name.
* **Allocation state is redundant.** Each group's header records which
  fragments are free, which inodes are used and several counts derived from
  those maps; the superblock repeats the counts as totals. The maps are
  what a kernel allocates from and what `fsck_ffs` rebuilds from the inodes
  after a crash. A reader needs none of it to find a file.
* **UFS2 initializes inodes lazily.** A UFS2 group header records how many
  of its inodes have ever been initialized. Inode blocks beyond that count
  hold whatever the medium held before the filesystem was made.

### Consequences for fsimg

* Reading needs no table of the volume: an inode is found from its number,
  a directory is decoded chunk by chunk, and a read maps one logical range.
  The allocation maps are never consulted for reading, so a volume with
  stale maps reads exactly as one with correct maps.
* The reader never decodes an inode at or beyond its group's initialized
  count, so stale bytes of a UFS2 inode table are never interpreted.
* Verification is the comparison `fsck_ffs` makes: derive the claims from
  the inodes, then require the stored maps and counts to equal the derived
  ones. It is done with sorted streams in scratch storage, never with a
  whole-volume table in memory.
* The writer plans every address before emitting a byte and emits a volume
  whose maps and counts are derived from that plan by the same functions
  verification uses.

## Compatibility profiles

| Profile | Reader contract | Writer contract |
| --- | --- | --- |
| UFS2 | Little-endian volumes with the superblock at byte 65536; every kind; metadata check hashes; lazily initialized inodes; holes and fragment tails; extended-attribute areas validated and marked as extra data | Emitted: one layout, check hashes on, no holes, no soft updates, no journal, clean |
| UFS1 | Little-endian volumes with the superblock at byte 8192 or 0 and the 4.4BSD inode format | Never emitted; writing `ufs1` is `FSIMG_EUNSUPPORTED` |
| Volumes not clean | Read with every validation check; `info` reports the state; verification certifies none ([volume state](#volume-state)) | Never emitted |
| Soft-updates journal, gjournal | Clean volumes read; a volume with journal content not applied is refused or read under the [state rules](#volume-state) | Never emitted |
| Snapshots | Listed; content refused; verification incomplete ([snapshots](#file-flags-and-snapshots)) | Never emitted |
| Foreign producers | NetBSD and OpenBSD FFS volumes of the same layout read when they use no foreign feature; big-endian volumes, NetBSD's write-ahead log and other foreign features are recognized and refused by name ([foreign producers](#foreign-producers)) | Never emitted |
| 4.2BSD inode and directory format | Recognized and refused, as FreeBSD refuses it | Never emitted |

A feature outside these profiles is refused with `FSIMG_EUNSUPPORTED`
naming it, never skipped or guessed. fsimg never replays a journal and
never repairs a volume.

## Imported code

fsimg reuses FreeBSD source where a piece is a self-contained computation
whose exact behaviour is itself the definition and which survives
adaptation largely intact. Every other piece is project code that cites the
FreeBSD function as its rule. The decision is per piece:

| Piece | Decision | Reason |
| --- | --- | --- |
| Superblock, cylinder group and summary structure declarations, flag and check-hash constants and the address macros of `sys/ufs/ffs/fs.h` [FS] | Import, as the decoded in-memory representation | The imported validation and geometry code names about seventy of these members and macros; keeping the declarations keeps that code intact and comparable with upstream |
| `validate_sblock()` of `sys/ufs/ffs/ffs_subr.c` [SUB] | Import | Its list of comparisons is the definition of a superblock FreeBSD accepts; it is pure arithmetic on the decoded structure |
| `ffs_oldfscompat_read()` [SUB] | Import | It defines how a UFS1 superblock and a superblock with its flags in the old place are read; pure, on the decoded structure |
| `ffs_fragacct()` [SUB] and the tables of `sys/ufs/ffs/ffs_tables.c` [TBL] | Import | They define the per-group counts of free fragment runs; a table lookup with no state |
| `ffs_isblock()`, `ffs_isfreeblock()`, `ffs_setblock()`, `ffs_clrblock()` [SUB] | Import | Pure bit tests and updates on a fragment map |
| The geometry derivation of `mkfs()` and, from `initcg()`, the header offsets and the cluster-summary scan, in `sbin/newfs/mkfs.c` [NF] | Import | The writer's geometry is by requirement what `newfs` computes, and the derivation is loops no restatement reproduces safely |
| The fragment and inode maps `initcg()` gives a new group [NF] | Project code | They are the allocator's starting state, not a rule of the format: the fragment map reserves the summary area behind group 0's inode blocks, where `newfs` places it, and `growfs` moves the area and frees that range [GF]. fsimg derives every map from the [claims](#verification), as pass 5 of `fsck_ffs` does [P5] |
| `chkrange()` of `sbin/fsck_ffs/inode.c` [FK] | Import | A pure predicate that defines which fragment runs `fsck_ffs` accepts as addresses |
| `ffs_clusteracct()` [SUB] | Project code | It is incremental bookkeeping that also updates an in-core per-group array, and for block 0 it evaluates a shift by a negative count; fsimg derives a finished map's summary in one scan, which the imported `initcg()` scan already is |
| `ffs_calc_sbhash()`, `ffs_verify_dinode_ckhash()`, `ffs_update_dinode_ckhash()` [SUB], and the cylinder group hash in `pass5.c` [P5] | Project code | Each zeroes a field and runs CRC-32C over the host-order structure in place, which equals the stored bytes only on a little-endian host; over the stored bytes the rule is three lines on `lib/core/crc32c.c` |
| `ffs_sbget()`, `readsuper()`, `ffs_sbsearch()`, `ffs_sbput()` [SUB] and `lib/libufs/sblock.c` [LU] | Project code | I/O through callbacks, allocation outside the context, and a search and recovery policy the probe contract replaces |
| `ffs_oldfscompat_inode_read()` [SUB] | Project code | It rewrites UFS1 times against the wall clock; fsimg delivers the stored value |
| Inode structures and constants of `sys/ufs/ufs/dinode.h` [DI] | Project code | One decoded inode serves both versions and replaces the two structures and the per-version accessor; the imported code needs only the two inode sizes |
| Directory record of `sys/ufs/ufs/dir.h` [DR] and attribute record of `sys/ufs/ufs/extattr.h` [EA] | Project code | An 8-byte and a 7-byte header decoded field by field; nothing imported uses them |
| The passes of `fsck_ffs` (`pass1.c`, `pass5.c`, the block walk and inode scan of `inode.c`) [FK], [P5] | Project code | Each rule is interleaved with repair prompts, global state and a buffer cache, and the passes keep a state record per inode and a bitmap of the whole volume in memory |
| `usr.sbin/makefs/ffs/mkfs.c`, `ffs_alloc.c` [MF] | Not used | A second copy of the `newfs` derivation, and the kernel's allocation policy, which the writer does not follow |
| `usr.sbin/makefs/ffs.c` [MF] | Never imported | BSD-4-Clause; read for facts only |

Imported source follows the rule the
[architecture](architecture.md#dependencies-and-implementation-organization) states for
imported code and the precedent of `lib/core/sha256.c`:

* It lives in `lib/formats/ufs/freebsd/`, apart from project code. Each
  file keeps its original copyright notice and license text, followed by a
  comment that names the FreeBSD file and commit and lists every
  adaptation.
* The notices are also collected in `third-party/FreeBSD-ufs-LICENSE.txt`,
  one section per distinct notice with the files it covers: the Regents'
  BSD-3-Clause notice of `fs.h`, `ffs_subr.c`, `ffs_tables.c` and
  `fsck_ffs/inode.c`, and the Networks Associates and Regents BSD-3-Clause
  notice of `newfs/mkfs.c`. Binary distributions carry that file.
* Imported declarations keep FreeBSD's names (`struct fs`, `struct cg`, the
  field names, `cgbase()`, `fragroundup()`), so a diff against upstream
  stays readable. They are confined to the import directory's private
  headers, which only the UFS driver includes; no public or cross-module
  header names them. The `_t` typedef rule governs project-defined types,
  which these are not, and every type the driver itself defines follows it.
* Imported functions with external linkage take the `fsimg_ufs_` prefix, as
  `sha256.c` renames its functions, because FreeBSD's `libufs` exports the
  original names and an embedding program may link both.
* fsimg compiles the imported code, owns its fixes, fuzzes it under the
  sanitizers and reaches it only through project-owned callers charged to
  the resource context.

The adaptations, each listed in the file it applies to:

* **No structure is laid over image bytes.** A project-owned decoder loads
  each field from its stated byte offset in little-endian order into the
  imported structure, after the span is proved. The structure is a
  container of named fields; its host layout is never relied on. The
  128-byte region of in-core pointers in the superblock becomes a byte
  array, since a pointer's width varies by host and fsimg keeps no in-core
  summary pointers.
* **Format constants replace host parameters.** The 512-byte device block,
  the 65536-byte maximum block size and the transfer-size term the
  originals take from `<sys/param.h>` are constants of the import, so a
  host header's different value cannot change how a volume is decoded.
* **No output and no exit.** `validate_sblock()`'s check macros record the
  text of the failed comparison in the error detail instead of printing it,
  and the `newfs` derivation returns `FSIMG_EINVAL` or `FSIMG_ERANGE` where
  the original prints and exits. For a volume below its minimum it also
  returns the fragments it needs, which
  [automatic sizing](#settings-and-sizing) uses.
* **Validation order.** The original `validate_sblock()` records a failed
  fatal check and goes on to the next; the import returns at the first.
  It checks `fs_bsize`, `fs_fsize` and `fs_frag`, then the four shifts
  and the masks, each against a value computed from the proved sizes by
  division, ahead of every expression that shifts, masks or divides by a
  superblock field. No such expression is therefore evaluated on an
  unproved field; the original evaluates `numfrags()`, a shift by
  `fs_fshift`, before it checks `fs_fshift`.
* **Defined arithmetic.** The FreeBSD kernel is built with wrapping signed
  arithmetic and fsimg is not. Under the order above a later expression
  sees only fields the earlier checks have bounded, and the products and
  sums that can still overflow, in `validate_sblock()`, `CGSIZE()`, the
  group header offsets and the `newfs` derivation, use checked 64-bit
  arithmetic in place of the originals' 32-bit sums.
* **A closed mode replaces the flag word.** `validate_sblock()` takes one
  of the three [parse modes](#the-superblock) instead of FreeBSD's flags.
  A non-critical finding always replaces its field and continues, which
  is the behaviour FreeBSD selects for `fsck_ffs`.
* **Group header offsets are bounded.** The `initcg()` offset computation
  runs once, at open, on a UFS1 `fs_old_cpg` that open has bounded, a
  field FreeBSD validates nowhere, and its result is held to `fs_cgsize`
  ([cylinder groups](#cylinder-groups)).
* **Parameters replace globals.** The `newfs` derivation and `chkrange()`
  take the superblock and their options as arguments. The block and
  fragment sizes are inputs the derivation never changes: where the
  original doubles them and restarts, the import returns `FSIMG_ERANGE`.
  The paths that write to a device, wipe old superblocks, call the clock
  or draw random numbers are removed.
* **Kernel-only content is removed** from `fs.h`: the in-core summary
  structure, the control-interface numbers, the journal record structures
  and the suspension requests. The recovery-only branch of
  `validate_sblock()` is removed, since fsimg does not search for backup
  superblocks.
* **Unreachable defaults return.** The fragment-count switches of the block
  tests end in a kernel panic in the original; the fragment count is
  validated at open, so the default returns false.

Two headers supply constants the imported code uses, and only their values
are taken, as project constants: `sys/sys/param.h` gives the 512-byte
device block and the 65536-byte maximum block size [PA], and
`sbin/newfs/newfs.h` gives the default sizes, the fragments per inode and
the per-group limits [NH]. The maximum transfer size, from which `newfs`
takes its default for `fs_maxcontig`, is defined per architecture in a
header this design does not cite; the writer uses 1048576 bytes, the value
of a 64-bit FreeBSD host. Provisional, E1: `dumpfs` of a `newfs` volume
made on the oracle host confirms the resulting `fs_maxcontig`; if it shows
another value, the writer takes that one.

## Shared owners and representation

The resource context owns memory, scratch, work accounting and
cancellation. Bounded I/O owns all volume-relative byte access. The common
source catalog owns input identities and repeatable reads; the output
coordinator owns publication. The common walker owns traversal, paths and
selection, and common delivery owns content reads. UFS code obtains neither
host paths nor unbounded descriptors, and the extractor keeps its safe
profile.

A UFS reader holds the validated superblock, the derived geometry, the
header fields of the cylinder group it last consulted, and bounded decode
windows, each one block and so at most the 65536-byte maximum block size:
the group header block, one block of inodes, one indirect block per level
and the directory block whose chunks are being decoded. It holds no inode
cache, no copy of the summary area and no table proportional to the volume. Reader state and the writer's plan
rows are separate.

Every stored integer is little-endian and decoded from bytes after its span
is proved. Offsets and products use checked `uint64_t` arithmetic, and the
driver keeps five quantities apart: fragment addresses, logical block
numbers, inode numbers, logical file offsets and physical byte offsets. A
fragment address becomes a byte offset only through one checked
multiplication by the fragment size, and an inode number becomes an address
only through the [inode address rule](#addressing).

One decoded inode type serves UFS1 and UFS2. The two decoders fill the same
fields, 64 bits wide where UFS2 is wider, and mark the fields UFS1 lacks as
absent, so the content mapper, the directory decoder and verification never
branch on the version.

The driver starts no threads and adds no shared mutable state: the geometry
is immutable after open, and the group header fields and decode windows are
replaced whole by the operation that needs another. The writer plans and
emits in one sequence under the output coordinator, and a source that
changes between planning and emission fails as the
[sources design](design-sources.md) states. A partial volume is never
published.

## Volume, identity and geometry

All offsets are relative to the volume the reader is handed. A GPT
partition, a DMG or a compressed container around a UFS volume is peeled by
the [layers](design-layers.md) first. UFS reserves the start of the volume
for a boot program and a disk label, which the format neither reads nor
validates.

### Schemes

fsimg reads and writes UFS as a bare volume and inside a GPT partition of
type `freebsd-ufs` ([partition type](#partition-type)). An MBR slice of type
0xA5 holds a BSD disklabel that divides the slice into partitions; fsimg
does not interpret the label, and a `bsdlabel` scheme is a separate layer
design. A slice whose label's first partition starts at the slice's own
start, the usual layout of a slice with one filesystem, places the UFS
superblock where a bare volume has it, so the probe finds the volume
without reading the label. A filesystem in any other partition of a label
is not found.

### Superblock locations and probe identity

A superblock is 1376 bytes long and its last four bytes are its magic.
FreeBSD looks for one at byte 65536, then 8192, then 0, then 262144 [FS],
[SUB]. Each superblock also records the byte offset it claims as its home,
and the group layout is computed from that claim, not from where the bytes
were found.

fsimg's identity rule is built on the claim:

* The **claimed location** of a candidate at location `L` is its
  `fs_sblockloc` (8 bytes at offset 1000) when bit `0x80` of the old flags
  byte (offset 211) is set, and `L` itself otherwise, which is how
  `ffs_oldfscompat_read()` reads a superblock that predates the field.
* A candidate **stands** when the 32-bit word at offset 1372 is a
  recognized magic, its claimed location equals `L`, and `L` is a home its
  version can have:

  | Location | UFS2 | UFS1 |
  | --- | --- | --- |
  | 65536 | Home | Never: a UFS1 volume with 65536-byte blocks keeps its first backup superblock here |
  | 8192 | Never | Home |
  | 0 | Never | Home, for media too small to spare the first 8192 bytes |

* The probe examines 65536, then 8192, then 0, and the **first standing
  candidate decides**. A candidate that does not stand is a copy or
  residue and is passed over.

The recognized magics and their claims:

| Word at offset 1372, as stored | Meaning | Claim |
| --- | --- | --- |
| `19 01 54 19` | UFS2, `0x19540119` | Match as `ufs2` |
| `54 19 01 00` | UFS1, `0x011954` | Match as `ufs1` |
| `19 54 01 19`, `00 01 19 54` | The same values byte-swapped: a big-endian volume. Its claimed location is read big-endian | Recognized but unsupported: `FSIMG_EUNSUPPORTED`, big-endian volume |
| `38 20 01 19`, `19 01 20 38` | `0x19012038`, NetBSD's magic for a UFS2 volume with extended attributes, and its byte-swapped form [NB]. It stands where a UFS2 magic does | Recognized but unsupported: `FSIMG_EUNSUPPORTED`, NetBSD UFS2 with extended attributes |
| `08 04 96 19` | `0x19960408`, the magic `newfs` writes until it has finished | Corrupt: `FSIMG_ECORRUPT`, an unfinished `newfs` |

A byte-swapped magic takes the homes of the version it names. The
unfinished-`newfs` magic names no version: it stands at whichever of the
three locations it claims, and `newfs` writes it only at the home of the
version it is creating [NF]. FreeBSD stops its search at that magic
wherever it reads it [SUB]; fsimg passes over one that does not claim its
place, as it does any residue.

Without a standing candidate the volume is not UFS (`FSIMG_EFORMAT`). The
probe reads a prefix of 66912 bytes, the end of a superblock at 65536, cut
to the volume length; a location whose 1376 bytes do not fit in the prefix
is not examined. The probe allocates nothing. Everything else about the
superblock is validation, done at open.

The rule follows FreeBSD where FreeBSD accepts a volume and is narrower
where FreeBSD recovers:

* The home table is what `validate_sblock()` enforces: a UFS2 superblock
  must claim 65536 and a UFS1 superblock a location no greater than 8192
  [SUB]. Requiring the claim to equal the place found removes FreeBSD's
  special case for the UFS1 backup at 65536, since that backup claims 8192
  and so never stands.
* FreeBSD reads location 262144 last. No superblock it accepts has its
  home there: a UFS2 superblock must claim 65536 and a UFS1 superblock at
  most 8192, so what it can accept at 262144 is a copy that claims another
  home. Such a copy does not stand, so fsimg does not read that location,
  and the probe prefix ends with the superblock at 65536.
* FreeBSD moves on to the next location when a candidate fails any
  validation check [SUB]. fsimg does not: the first standing candidate is
  the volume's superblock, and its failure is the volume's failure
  (`FSIMG_ECORRUPT`). There are two reasons. A probe is a pure identity
  test that validates nothing, and falling through would make the format's
  identity depend on validation, which the
  [probe contract](design-formats.md#format-descriptors-and-profiles)
  keeps apart. And the superblock FreeBSD falls through to on a damaged
  UFS2 volume is one an earlier UFS1 filesystem left at 8192: opening it
  would present that older filesystem's stale tree as the volume's content
  without saying so. The two behaviours differ only on a volume holding
  superblocks at two homes of which the first is damaged. `newfs` writing
  UFS2 erases a UFS1 superblock at 8192 and its backups [NF], and a
  superblock damaged at its home is a volume for `fsck_ffs`, which fsimg
  does not replace. Two layouts that FreeBSD reads are `FSIMG_ECORRUPT`
  under this rule:
  * `newfs -O1` does not erase a UFS2 superblock at 65536 [NF]. Where the
    new UFS1 layout leaves those bytes in its data area, a residue that
    carries its magic and claim but fails validation stands first and
    fails. An assumed `ufs1` identity reads such a volume, by the
    rule below.
  * A UFS1 volume whose home is 0, whose superblock predates the
    claimed-location field and whose blocks are 8192 bytes keeps group
    0's copy at 8192. The copy claims its own place by default, stands
    before the home and fails the group-offset checks.

  Both are limitations the manual page states. E1 reproduces the first,
  and E8 the second where a specimen exists.
* fsimg never reads a volume through a backup superblock.
* For UFS1, FreeBSD requires only that the claim be at most 8192; fsimg
  requires it to equal the place found, since the group layout is computed
  from the claim. Provisional, E8 and E9: the experiments confirm that
  UFS1 volumes from old FreeBSD releases and from NetBSD and OpenBSD
  satisfy the equality. If a valid volume does not, a UFS1 candidate at
  8192 or 0 stands on FreeBSD's bound alone.

An ISO 9660 image can carry a UFS1 superblock at 8192 inside its system
area; such a hybrid has two claims and needs a forced format, as the
[probe contract](design-formats.md#format-descriptors-and-profiles) states
for every ambiguous image.

**Assumed identity.** With an assumed identity the caller names the
version, and the magic and the claim are not required. The location is
chosen by the candidate rule itself, applied to the named version's homes
alone, in probe order: 65536 for `ufs2`; 8192, then 0, for `ufs1`.

* The first of those locations whose candidate stands as the named version
  holds the superblock, and no identity check has failed.
* When none stands, the superblock is the one at the version's first home,
  65536 or 8192, decoded as that version. Its magic and its claim are each
  judged there, and each that fails is recorded as a failed identity check.

Every validation check then runs, in the
[assumed mode](#the-superblock).

This is the smallest rule that keeps the
[probe contract](design-formats.md#format-descriptors-and-profiles):

* A volume whose identity checks pass is found by the test the probe
  applies, at either UFS1 home, so it reads and verifies exactly as
  without the flag, as the contract requires. The other version's home is
  not examined, which is what lets an assumed `ufs1` read a volume on
  which a UFS2 residue at 65536 stands first.
* When no home stands, no byte of the image can choose between 8192 and 0
  without becoming a second identity rule or a validation. The magic is
  the check that failed. The claim cannot choose: a superblock without the
  claimed-location field claims whatever place it is read at, so zeros at
  8192 claim 8192. Taking the location whose superblock validates would
  make the location depend on validation, which the contract keeps apart
  from identity. The location is therefore fixed, as it is for `ufs2`.

One limitation follows, which the manual page states: a UFS1 volume whose
home is 0 and whose magic or claim is damaged is not read under an assumed
identity. What is decoded at 8192 is then group 0's superblock copy or
bytes no structure owns, and it fails validation, `FSIMG_ECORRUPT`.

### Fragments, blocks and groups

The validated superblock gives:

* the fragment size `fsize`, a power of two of at least 512, and the block
  size `bsize`, a power of two from 4096 to 65536, with
  `frag = bsize / fsize` equal to 1, 2, 4 or 8;
* the volume's size `fs_size` in fragments, the number of groups `ncg`, the
  fragments per group `fpg` and the inodes per group `ipg`, with
  `(ncg - 1) * fpg < fs_size <= ncg * fpg` and `ncg * ipg` at most
  `2^32 - inopb`;
* four fragment offsets inside each group, each a multiple of `frag`:
  `sblkno`, the superblock copy; `cblkno`, the group's header block;
  `iblkno`, the first inode block; and `dblkno`, the first data fragment.

Group `c` begins at fragment `c * fpg`. On UFS1 the four offsets are
counted from a start that an old-geometry volume staggers by
`fs_old_cgoffset * (c & ~fs_old_cgmask)`; `newfs -O1` writes a zero stagger
[NF]. The imported macros (`cgbase`, `cgstart`, `cgsblock`, `cgtod`,
`cgimin`, `cgdmin`) are the definition, and
`validate_sblock()` proves that the four offsets equal the values the sizes
and the claimed location imply: `sblkno` is the first block boundary at or
after the claimed location plus 8192 bytes, `cblkno` follows the
superblock's 8192 bytes rounded up to a block, `iblkno` is one block later
and `dblkno` follows the inode blocks. At 32768-byte blocks and 4096-byte
fragments a UFS2 volume has `sblkno` 24, `cblkno` 32 and `iblkno` 40.

In every group but the first, the fragments before `sblkno` are ordinary
data space. In group 0 they are the boot area and the superblock. The
summary area occupies `howmany(fs_cssize, fsize)` data fragments at
`fs_csaddr`: the first of group 0 on a volume `newfs` made [NF], and
fragments of a later group once `growfs` has moved it [GF].
`validate_sblock()` requires only that the area lie inside the volume,
begin at or after the first data fragment of its group and end inside that
group [SUB]. Nothing in fsimg assumes more: every use of the area takes its
place from `fs_csaddr`.

**Address domain.** The volume's declared length is `fs_size * fsize` bytes
and every structure lies in `[0, fs_size * fsize)`. A declared length
beyond the volume is a truncation under the
[common rules](architecture.md#byte-and-object-boundaries): open, listing
and extraction succeed while everything they touch lies in the volume, a
referenced structure past its end fails `FSIMG_ECORRUPT` through the read
funnel, and full verification fails on the missing bytes.

**Fragment runs.** A run of `n` fragments at address `a`, the unit every
block pointer names, is valid exactly when the imported `chkrange()`
accepts it: `a` is positive, the run ends inside the volume, it has at most
`frag` fragments and does not cross a block boundary, and it lies wholly in
one group either before that group's superblock copy or in its data area.
`chkrange()` accepts a run in group 0's boot area; no file can own one, and
[verification](#verification) refuses it through the ownership rule.

## The superblock

Offsets are relative to the superblock's start. Integers are little-endian;
`s` marks a signed field.

| Offset | Size | Field | Meaning |
| ---: | ---: | --- | --- |
| 8, 12, 16, 20 | 4 each | `fs_sblkno`, `fs_cblkno`, `fs_iblkno`, `fs_dblkno` | The four group offsets, in fragments |
| 24, 28 | 4 each | `fs_old_cgoffset`, `fs_old_cgmask` | UFS1 group stagger |
| 32, 36, 40 | 4 each | `fs_old_time`, `fs_old_size`, `fs_old_dsize` | UFS1 forms of the time and sizes at 1072 to 1088 |
| 44 | 4 | `fs_ncg` | Number of groups |
| 48, 52, 56 | 4 each | `fs_bsize`, `fs_fsize`, `fs_frag` | Block size, fragment size, fragments per block |
| 60 | 4 | `fs_minfree` | Percentage a kernel keeps free; not used by fsimg |
| 72 to 87 | 4 each | `fs_bmask`, `fs_fmask`, `fs_bshift`, `fs_fshift` | Masks and shifts that must agree with the sizes |
| 88, 92 | 4 each | `fs_maxcontig`, `fs_maxbpg` | Allocation policy |
| 96, 100 | 4 each | `fs_fragshift`, `fs_fsbtodb` | Shifts from blocks to fragments and from fragments to 512-byte units |
| 104 | 4 | `fs_sbsize` | Bytes of the superblock that are written and hashed: at least 1376, at most 8192, a multiple of 512 |
| 116, 120 | 4 each | `fs_nindir`, `fs_inopb` | Pointers per indirect block, inodes per block |
| 144 | 8 | `fs_id` | Two 32-bit identifier words |
| 152 | 4 | `fs_old_csaddr` | UFS1 form of `fs_csaddr` |
| 156, 160 | 4 each | `fs_cssize`, `fs_cgsize` | Bytes of the summary area; bytes of a group header with its maps |
| 180 | 4 | `fs_old_cpg` | UFS1 cylinders per group, which sizes the unused tables of a UFS1 group header |
| 184, 188 | 4 each | `fs_ipg`, `fs_fpg` | Inodes and fragments per group |
| 192 | 16 | `fs_old_cstotal` | UFS1 form of the totals at 1008 |
| 208, 209, 210 | 1 each | `fs_fmod`, `fs_clean`, `fs_ronly` | `fs_clean` is the [clean flag](#volume-state); the others are in-core state |
| 211 | 1 | `fs_old_flags` | The flags of a superblock that predates offset 1312; bit `0x80` says the flags and the claimed location are in their current places |
| 212 | 468 | `fs_fsmnt` | Last mount point, a NUL-terminated string |
| 680 | 32 | `fs_volname` | Volume label, NUL-terminated |
| 728 | 128 | In-core pointer region | Not interpreted |
| 860 | 4 | `fs_maxbsize` | Largest cluster a kernel builds |
| 864, 872, 880 | 8 each | `fs_unrefs`, `fs_providersize`, `fs_metaspace` | Unreferenced-inode count, provider size, per-group metadata preference; not used by fsimg |
| 992, 1000 | 8 each (s) | `fs_sblockactualloc`, `fs_sblockloc` | Byte offset of this copy; the claimed home |
| 1008 | 64 | `fs_cstotal` | Totals: directories, free blocks, free inodes, free fragments, free clusters (8 each, s), 24 spare bytes |
| 1072 | 8 (s) | `fs_time` | Last write time |
| 1080, 1088 | 8 each (s) | `fs_size`, `fs_dsize` | Fragments in the volume; data fragments |
| 1096 | 8 (s) | `fs_csaddr` | First fragment of the summary area |
| 1104, 1112 | 8, 4 | `fs_pendingblocks`, `fs_pendinginodes` | In-core counts |
| 1116 | 80 | `fs_snapinum` | Up to 20 [snapshot](#file-flags-and-snapshots) inode numbers, zero when unused |
| 1196, 1200 | 4 each | `fs_avgfilesize`, `fs_avgfpdir` | Allocation policy |
| 1208 | 8 (s) | `fs_mtime` | Last mount or check time |
| 1216 | 4 | `fs_sujfree` | Journal state |
| 1304 | 4 | `fs_ckhash` | [Superblock check hash](#check-hashes) |
| 1308 | 4 | `fs_metackhash` | [Which hashes are kept](#check-hashes) |
| 1312 | 4 | `fs_flags` | [Flags](#flags) |
| 1316 | 4 | `fs_contigsumsize` | Length of each group's cluster summary |
| 1320 | 4 | `fs_maxsymlinklen` | Bytes of the pointer area a [symbolic link](#symbolic-links) may use: 120 on UFS2, 60 on UFS1 |
| 1324 | 4 (s) | `fs_old_inodefmt` | UFS1 inode format: 2 is 4.4BSD, -1 is 4.2BSD |
| 1328 | 8 | `fs_maxfilesize` | Largest file size |
| 1336, 1344 | 8 each | `fs_qbmask`, `fs_qfmask` | 64-bit complements of the masks |
| 1372 | 4 | `fs_magic` | The magic |

Fields the table omits are UFS1 disk-geometry values, spares and in-core
words; the imported structure names all of them, and `validate_sblock()`
reads the UFS1 geometry values. [FS]

Open decodes and validates the superblock in this order:

1. The 1376 bytes are decoded into the imported structure.
2. `ffs_oldfscompat_read()` runs on the decoded copy: it takes the flags
   from offset 211 when bit `0x80` is clear, and fills the 64-bit size,
   time, summary address and totals of a UFS1 superblock from their 32-bit
   forms when `fs_maxbsize` differs from `fs_bsize`.
3. Named refusals: a UFS1 superblock whose `fs_old_inodefmt` is not 2 is
   `FSIMG_EUNSUPPORTED`, the 4.2BSD inode and directory format, which
   `fsck_ffs` also refuses [FK]; then the [flags](#flags) and
   [foreign-producer](#foreign-producers) tables.
4. `validate_sblock()` runs. Its checks are of two classes, which fsimg
   keeps. A failed **fatal** check, the class covering sizes, shifts,
   masks, counts, the four offsets and the summary area's place, is
   `FSIMG_ECORRUPT` naming the comparison. A failed **non-critical** check,
   the class covering the UFS1 disk-geometry values, `fs_metaspace`,
   `fs_minfree`, `fs_maxfilesize` and `fs_maxcontig`, does not stop
   reading: the imported function replaces the field with the value it
   expects, as it does for `fsck_ffs`, `info` reports each such field, and
   [verification](#verification) fails. No decoding depends on these
   fields but the [file-size limit](#kinds-and-fields), which takes
   `fs_maxfilesize` only after the function has held it to the bound it
   computes from the geometry.
5. The [superblock check hash](#check-hashes), when kept.

The order runs in one of three modes, a closed set:

| Mode | Parses | Differs from primary in |
| --- | --- | --- |
| Primary | The standing candidate, at open | Nothing |
| Assumed | The superblock the [assumed-identity rule](#superblock-locations-and-probe-identity) selects | After step 1 the decoded copy takes the named version's magic and the selected location as the claimed location, once the reader has recorded whether the stored values matched, so the validation runs every check for the named version. For a candidate that stands this changes nothing |
| Copy | A group's backup, in [verification](#verification) | Step 3 is skipped, since a copy's flags and state are not compared; the validation leaves `fs_sblockactualloc` to verification's rule, as FreeBSD's does for an alternate superblock [SUB]; and a copy that predates the claimed-location field takes the primary's claim |

No mode alters the stored bytes: step 2, the assumed values and the
validation's replacements change the decoded copy only, and a check hash
is always computed over the bytes as read.

The volume label is delivered when it is valid UTF-8 without control bytes;
otherwise the label is absent and `i` shows the bytes escaped. `fs_fsmnt`
is shown escaped and never used as a path.

### Backup superblocks and the recovery record

Every group holds a copy of the superblock at its `sblkno`, group 0
included. `newfs` writes each copy with `fs_sblockactualloc` set to the
copy's own byte offset, before it creates the root directory, so a copy's
totals, time and hash differ from the primary's [NF]. A UFS2 volume from
`newfs` also carries a 20-byte recovery record in the last bytes before
65536: the UFS2 magic, `fs_fsbtodb`, `fs_sblkno`, `fs_fpg` and `fs_ncg`,
from which `fsck_ffs` finds the copies when the primary is lost [FS], [NF].
`makefs` writes no record [MF].

The reader uses neither. [Verification](#verification) compares them with
the primary.

### Flags

`fs_flags` is a closed table. A set bit outside it is `FSIMG_EUNSUPPORTED`
naming the bit. [FS]

| Bit | Name | Reader |
| ---: | --- | --- |
| `0x001` | Not clean at mount | Accepted; reported under [volume state](#volume-state) |
| `0x002` | Soft updates | Accepted; a kernel write policy |
| `0x004` | Needs `fsck` | Accepted; reported under volume state |
| `0x008` | Soft-updates journal | Under the volume state rules |
| `0x010` | POSIX.1e ACLs | Accepted; ACLs are extended attributes, [marked per entry](#extended-attribute-area) and not interpreted |
| `0x020` | MAC multilabel | Accepted; labels are extended attributes |
| `0x040` | gjournal | Under the volume state rules |
| `0x080` | Flags in their current place | Accepted |
| `0x100` | NFSv4 ACLs on FreeBSD; write-ahead log on NetBSD | Accepted, as bit `0x010`, when the [NetBSD log test](#foreign-producers) finds no log; otherwise `FSIMG_EUNSUPPORTED` |
| `0x200` | Check hashes kept on FreeBSD; in-filesystem quotas on NetBSD | Enables `fs_metackhash`; when clear that word is ignored, as FreeBSD clears it [SUB]. Refused when the [NetBSD quota test](#foreign-producers) finds quotas |
| `0x400` | TRIM | Accepted; a kernel write policy |
| `0x800` to `0x800000` | No FreeBSD meaning; `0x800` is NetBSD's NFSv4 ACL flag [NB] | `FSIMG_EUNSUPPORTED` |
| `0x01000000` to `0x80000000` | Indexed directories, variable block sizes and six reserved names | `FSIMG_EUNSUPPORTED` |

FreeBSD clears the top eight bits at mount and continues [FS], [SUB]. fsimg
refuses them by policy: no released kernel sets one, either named feature
would change how directories or blocks are decoded once implemented, and a
set bit therefore means a producer this design has not seen.

### Check hashes

`fs_metackhash`, when flag `0x200` is set, says which metadata carries a
CRC-32C:

| Bit | Covers | Reader |
| ---: | --- | --- |
| `0x01` | The superblock: its first `fs_sbsize` bytes with the four bytes at 1304 taken as zero | Checked at open, and for every backup by verification |
| `0x02` | Each group header: its first `fs_cgsize` bytes with the four bytes at 132 taken as zero | Checked whenever a group header is read |
| `0x04` | Each allocated UFS2 inode: its 256 bytes with the four bytes at 244 taken as zero. An inode whose mode is zero carries no hash | Checked whenever an inode is decoded |
| `0x08`, `0x10` | Named for indirect blocks and directories; no kernel keeps them and no place is defined for their values | Accepted; `info` reports them and verification is incomplete |
| Others | None | Accepted likewise |

A mismatch is `FSIMG_ECORRUPT` naming the structure. Unknown hash bits are
accepted where unknown flag bits are refused, because a hash never changes
how bytes are decoded; it only adds a check fsimg cannot make. Bit `0x04`
on UFS1, whose inode has no hash field, is `FSIMG_ECORRUPT`.

The rule's definition is `ffs_calc_sbhash()` and
`ffs_verify_dinode_ckhash()` [SUB] and the group check in `pass5.c` [P5].
The stored value is the CRC-32C register seeded with all ones and stored
without a final complement,
`fsimg_crc32c_update(FSIMG_CRC32C_SEED, bytes, length)`: the callers pass
an all-ones seed, and FreeBSD's routine returns the register as it stands
[SUB], [CRC]. E1 recomputes the three hashes of a `newfs` volume as the
observation.

### Foreign producers

NetBSD and OpenBSD write the same superblock, group and inode layout, and
no field of the superblock names the producing system. A volume from one of
them reads when it passes every check above. NetBSD's header [NB] shows
what NetBSD adds, and where its values collide with FreeBSD's:

* **Write-ahead log.** NetBSD's log flag is `0x100`, the value of
  FreeBSD's NFSv4 ACL flag. NetBSD describes the log in superblock bytes
  864 to 903: a version byte at 864, a location-type byte at 865, two
  reserved bytes, a flags word at 868 and four 64-bit location words from
  872 [NB]. On FreeBSD bytes 864 to 871 are the unreferenced-inode count,
  which no FreeBSD source this design cites writes, so they are zero. The
  test follows: with flag `0x100` set, a nonzero byte at 864 or 865 is a
  NetBSD log and the volume is `FSIMG_EUNSUPPORTED`, NetBSD write-ahead
  log, whether or not the log holds transactions, since fsimg does not
  decode it; with both bytes zero the flag is FreeBSD's. The test errs
  toward refusal: a FreeBSD volume with NFSv4 ACLs and a nonzero
  unreferenced-inode count is refused too. Provisional, E9 and E7: E9
  confirms on a logged NetBSD fixture that the version byte is nonzero,
  and E7 that FreeBSD volumes from a running system keep the count zero.
  If a logged NetBSD volume shows both bytes zero, the two cannot be told
  apart and every volume with flag `0x100` is refused.
* **In-filesystem quotas.** NetBSD's quota flag is `0x200`, the value of
  FreeBSD's check-hash flag, with a quota magic at byte 904 and two quota
  inode numbers from 912, bytes FreeBSD reserves as zero [NB], [FS]. With
  flag `0x200` set, a nonzero word at 904 is `FSIMG_EUNSUPPORTED`, NetBSD
  in-filesystem quotas: the superblock names the quota inodes and no
  directory does. E9 confirms the word on a NetBSD fixture with quotas;
  if it is zero there, such a volume reads by FreeBSD's rules and
  verification reports its quota inodes as unreachable.
* **NFSv4 ACLs.** NetBSD's flag is `0x800`, which the
  [flags table](#flags) refuses.
* **Extended attributes.** A NetBSD UFS2 volume with extended attributes
  carries its own magic, which the
  [probe](#superblock-locations-and-probe-identity) refuses by name.
* **Apple UFS.** Apple's variant carries the UFS1 magic and its own
  directory block size, and NetBSD tells it apart by a label whose 32-bit
  magic `0x4c41424c`, the text `LABL`, is at byte 7168 of the volume [NB].
  A UFS1 candidate at 8192 with that word at 7168, in either byte order
  since the header does not give the label's, is `FSIMG_EUNSUPPORTED`,
  Apple UFS, decided with the named refusals at open from the probe
  prefix. Provisional, E9: no producer the experiment lists writes the
  label, so the rule rests on the header; a specimen that shows otherwise
  corrects it, and without one the rule stands.
* **Solaris UFS** carries the UFS1 magic too, and no source this design
  cites gives a field that names it. It is not refused by name: it is held
  to the checks above and fails `FSIMG_ECORRUPT` at the first it breaks.
* A UFS1 volume with rotational-layout tables, which `validate_sblock()`
  refuses through its check on the rotational position count, is
  `FSIMG_ECORRUPT` naming that comparison. E9 records whether current
  NetBSD and OpenBSD formatters write such volumes; if they do, the refusal
  becomes a named `FSIMG_EUNSUPPORTED`.
* Device numbers of a foreign volume are decoded by
  [FreeBSD's split](#devices-fifos-and-sockets).

## Volume state

fsimg never replays a journal and never repairs. A volume's state decides
only whether its base structures are what a FreeBSD kernel would read.

A volume is **clean** when `fs_clean` is 1 and flags `0x001` and `0x004`
are clear; any other value of `fs_clean` is not clean. FreeBSD writes only
0 and 1, and `fsck_ffs` skips a volume only at 1 [VFS], [FK], while NetBSD
keeps two bits in the byte, `0x01` for clean and `0x02` for clean when
mounted [NB]. Provisional, E9: the experiment records the byte NetBSD and
OpenBSD leave at a clean unmount; if it is not 1, such a volume stays not
clean, which reads and is never certified. `info` reports the state and
every flag behind it. The
flag does not certify consistency; verification does. A FreeBSD kernel
writes `fs_clean` as 1 at unmount only when neither flag is set. At mount
it sets flag `0x001` when `fs_clean` is zero, and then allows a read-only
mount always, with a warning and without replaying anything, and a
read-write mount only of a soft-updates volume that has no journal and no
flag `0x004` [VFS].

| State | Reader |
| --- | --- |
| Clean | Read normally |
| Not clean, flags `0x008` and `0x040` clear | Read normally, with every validation check; `info` reports the volume not clean, and verification never certifies it |
| Soft-updates journal (`0x008`), clean | Read normally; the journal is a regular file, `.sujournal` in the root, delivered like any file |
| Soft-updates journal, not clean | Read as any volume that is not clean; `info` reports a journal not replayed, and verification never certifies the volume |
| gjournal (`0x040`), clean | Read normally |
| gjournal, not clean | `FSIMG_EUNSUPPORTED`: a block journal beneath the volume may hold writes not yet copied into it |

The fourth row is provisional, E7, for the reason the second point below
gives: until E7 confirms it, a soft-updates journal on a volume that is not
clean is `FSIMG_EUNSUPPORTED`.

The rule mirrors the [HFS Plus journal policy](design-hfsplus.md#journal):
flags that only record an unclean shutdown are accepted and reported, and a
log whose replay would change the base structures is refused. The two UFS
journals fall on different sides of it:

* gjournal is a write-ahead log of whole blocks kept by the storage layer
  under the filesystem [GJ]. Its unapplied content can be newer than any
  block of the volume, exactly as a pending HFS Plus journal's is, so the
  volume is refused. fsimg does not read gjournal's own metadata; the
  superblock's clean flag is written through the journal, so a clean
  superblock in the base means the writes before it were applied.
  Provisional, E7: the experiment confirms this on a cleanly stopped and on
  an interrupted gjournal provider. If it cannot, a gjournal volume is
  refused in both states.
* The soft-updates journal is not a write-ahead log. Its records are 32
  bytes each and name a link added or removed, a block allocated or freed,
  an entry moved, or a truncation [FS]; none can carry the content of an
  inode, a directory or a file. Replaying it lets `fsck_ffs` find leaked
  blocks and wrong link counts without scanning the volume. The base
  structures are the ones the kernel wrote under the soft-updates ordering,
  the same as on a volume without the journal, and a FreeBSD kernel mounts
  such a volume read-only without a replay [VFS]. The volume is therefore
  read as any volume that is not clean and, like every such volume, is
  never certified: `fsck_ffs` replays the journal before it calls this one
  consistent [FK], so its verification is incomplete at best, whatever the
  rules find. Provisional, E7: on a volume interrupted under load, the
  journal file holds only records of those kinds, and fsimg's listing and
  file bytes equal those of FreeBSD's read-only mount. If E7 cannot
  produce such a volume or the comparison fails, the refusal stands.

Open validates the superblock before the state, so an inconsistent volume
can fail an earlier check with `FSIMG_ECORRUPT` instead of reaching a
refusal.

No volume that is not clean is certified, whichever state makes it so:
`fs_clean` other than 1, flag `0x001`, flag `0x004`, or a soft-updates
journal not replayed. Verification runs every rule on every volume it can
open. On a
volume that is not clean the maps and counts are expected to disagree with
the inodes, and any finding fails with its class, as on a clean volume.
When no rule finds anything the result is [incomplete](#verification) and
names the state: the volume's own flags say that `fsck_ffs` has not yet
passed it, and fsimg's rules do not stand in for that run.

## Cylinder groups

The header block of group `c` is at fragment `cgtod(c)` and its first
`fs_cgsize` bytes are the header and its maps. Offsets are from the block's
start.

| Offset | Size | Field | Rule |
| ---: | ---: | --- | --- |
| 4 | 4 | `cg_magic` | `0x090255` |
| 8 | 4 | `cg_old_time` | UFS1 time |
| 12 | 4 | `cg_cgx` | `c` |
| 16, 18 | 2 each | `cg_old_ncyl`, `cg_old_niblk` | UFS1 cylinder count and inodes per group |
| 20 | 4 | `cg_ndblk` | Fragments in this group: `fpg`, or the remainder in the last group |
| 24 | 16 | `cg_cs` | This group's counts: directories, free blocks, free inodes, free fragments (4 each) |
| 40, 44, 48 | 4 each | `cg_rotor`, `cg_frotor`, `cg_irotor` | Allocation cursors; not used by fsimg |
| 52 | 32 | `cg_frsum` | Eight counts: entry `n` is the number of free runs of exactly `n` fragments inside blocks that are not wholly free |
| 84, 88 | 4 each | `cg_old_btotoff`, `cg_old_boff` | UFS1: offsets of two unused tables |
| 92 | 4 | `cg_iusedoff` | Offset of the inode map: one bit per inode, set when used |
| 96 | 4 | `cg_freeoff` | Offset of the fragment map: one bit per fragment, set when free |
| 100 | 4 | `cg_nextfreeoff` | End of the maps |
| 104 | 4 | `cg_clustersumoff` | Offset of the cluster summary: 32-bit counts indexed by run length, 1 to `fs_contigsumsize`, of runs of free blocks |
| 108 | 4 | `cg_clusteroff` | Offset of the cluster map: one bit per block, set when the whole block is free |
| 112 | 4 | `cg_nclusterblks` | Blocks the cluster map describes |
| 116 | 4 | `cg_niblk` | UFS2: inodes per group |
| 120 | 4 | `cg_initediblk` | UFS2: [initialized inodes](#lazy-inode-initialization) |
| 124 | 4 | `cg_unrefs` | Unreferenced-inode count; not used by fsimg |
| 132 | 4 | `cg_ckhash` | [Check hash](#check-hashes) |
| 136 | 8 (s) | `cg_time` | UFS2 time |

The header is 168 bytes. The map offsets are not free values: open derives
them once with the imported `initcg()` computation from `ipg`, `fpg`,
`fs_contigsumsize` and, on UFS1, `fs_old_cpg`, whose two unused tables of
4 and 2 bytes per cylinder lie between the header and the inode map; on
UFS2 the inode map directly follows the header. FreeBSD checks
`fs_old_cpg` only through `CGSIZE()`, whose unsigned sum a negative value
wraps, and `initcg()` keeps its sums in 32-bit fields, so a crafted value
yields offsets that pass. fsimg requires a UFS1 `fs_old_cpg` from 1 to
`fpg` (provisional, E8 and E9: the UFS1 fixtures confirm the range, and a
valid producer's value outside it widens the range to that value) and
derives in checked 64-bit arithmetic from lengths that are never
negative. The regions therefore follow one another by
construction, none before byte 168: on UFS1 the two tables, then the inode
map, the fragment map and, where the volume keeps cluster summaries, the
summary and the cluster map, the summary's first counted entry lying at or
after the fragment map's end. Open then requires the end of the last,
`cg_nextfreeoff`, to be at most `fs_cgsize`. Either failure
is `FSIMG_ECORRUPT` at open, so every map index computed from a derived
offset lies inside the header block. The reader requires each stored
offset to equal the derived one; a difference is `FSIMG_ECORRUPT`. It
therefore never follows a stored offset it has not predicted. [FS], [NF],
[FK]

The **summary area** at `fs_csaddr` repeats each group's four counts, 16
bytes per group in group order, `fs_cssize` bytes in all, inside the data
area of one group. The reader does not load it.

Reading uses one thing from a group header: `cg_initediblk`. The maps and
counts are verification's subject.

### Lazy inode initialization

On UFS2, `cg_initediblk` is the number of inodes at the front of the
group's table that have been initialized. `newfs` initializes two blocks of
inodes per group and a kernel extends the count a block at a time as it
allocates [NF], [AL]. A value above `ipg` is `FSIMG_ECORRUPT`.

An inode whose index in its group is at or above `cg_initediblk` is
unallocated by definition. The reader never reads its bytes, and a
directory entry naming one is `FSIMG_ECORRUPT`. On UFS1 every inode is
initialized and the field is not consulted. E6 records the counts `newfs`,
`makefs` and a kernel leave and confirms that bytes beyond them are
arbitrary.

## Inodes

### Addressing

Inode `i` is in group `i / ipg`, at index `i % ipg` of that group's table,
which begins at fragment `cgimin(group)` and holds `inopb` inodes per
block: 256-byte inodes on UFS2 and 128-byte inodes on UFS1. An inode number
is valid when it is at least 2 and below `ncg * ipg`. Inode 2 is the root.
Inode 1 appears only in [whiteout entries](#entries). [FS], [DI]

### UFS2 inode

| Offset | Size | Field |
| ---: | ---: | --- |
| 0 | 2 | Mode: type and permission bits |
| 2 | 2 | Link count |
| 4, 8 | 4 each | Owner, group |
| 12 | 4 | Preferred block size; not used |
| 16 | 8 | Size in bytes |
| 24 | 8 | Blocks held, in 512-byte units |
| 32, 40, 48, 56 | 8 each (s) | Access, modification, change and birth times, seconds since 1970 |
| 64, 68, 72, 76 | 4 each (s) | Nanoseconds of the modification, access, change and birth times, in that order |
| 80 | 4 | Generation number |
| 84 | 4 | Kernel flags |
| 88 | 4 | File flags |
| 92 | 4 | Size of the extended-attribute area |
| 96 | 16 | Two pointers to the extended-attribute area |
| 112 | 96 | Twelve direct pointers (8 each, s) |
| 208 | 24 | Single, double and triple indirect pointers |
| 232 | 8 | Modification revision; not used |
| 240 | 4 | A directory's depth below the root; on other files a journal link |
| 244 | 4 | [Check hash](#check-hashes) |
| 248 | 8 | Reserved |

### UFS1 inode

| Offset | Size | Field |
| ---: | ---: | --- |
| 0, 2 | 2 each | Mode, link count |
| 4 | 4 | Directory depth or journal link |
| 8 | 8 | Size in bytes |
| 16, 24, 32 | 4 each | Access, modification and change times, unsigned seconds since 1970 |
| 20, 28, 36 | 4 each (s) | Their nanoseconds |
| 40 | 48 | Twelve direct pointers (4 each, s) |
| 88 | 12 | Single, double and triple indirect pointers |
| 100 | 4 | File flags |
| 104 | 4 | Blocks held, in 512-byte units |
| 108 | 4 | Generation number |
| 112, 116 | 4 each | Owner, group |
| 120 | 8 | Modification revision; not used |

UFS1 has no birth time, extended-attribute area or check hash.

### Kinds and fields

An inode whose mode is zero is unallocated; a directory entry naming one is
`FSIMG_ECORRUPT`. Otherwise the mode's type bits select the kind:

| Type bits | Kind | Size and pointers |
| --- | --- | --- |
| `0100000` | Regular file | Content through the [mapper](#content-mapping) |
| `0040000` | Directory | Content through the mapper; a nonzero multiple of 512 no greater than `0x7fffffff`, without holes; `fsck_ffs` treats any other size as damage to repair [P2] |
| `0120000` | Symbolic link | [Inline or mapped](#symbolic-links) |
| `0010000` | FIFO | Size zero |
| `0020000`, `0060000` | Character and block device | Size zero; the [device number](#devices-fifos-and-sockets) is in the first direct pointer |
| `0140000` | Socket | Size zero |
| Any other | None | `FSIMG_ECORRUPT`; whiteouts are directory entries and have no inode |

A size with bit 63 set, or above the **file-size limit**, is
`FSIMG_ECORRUPT`. The limit is the one `checkinode()` applies through
`chkfilesize()` in `fsck_ffs` [FK]: the validated `fs_maxfilesize`, which
is at most the pointer tree's capacity as `validate_sblock()` computes it;
on UFS1 also `0x40000000 * bsize - 1`, which at 32768-byte blocks is 32 TiB
less one byte and far below that capacity; and for a directory
`0x7fffffff`.

The fifteen pointer words hold block addresses only in a regular file, a
directory and a mapped symbolic link. An inline link's words hold its target, a
device's first word holds its number, and a
[snapshot's](#file-flags-and-snapshots) are not all addresses. The
[mapper](#content-mapping) runs on the first form alone, so no path reads
the others as addresses; `fsck_ffs` leaves inline links and devices out of
its block walk the same way [FK].

The permission bits are the mode's low twelve. Owner and group are 32-bit.
A link count of zero on an inode a directory names is `FSIMG_ECORRUPT`.

### Times

UFS2 seconds are signed 64-bit and UFS1 seconds unsigned 32-bit, so a UFS1
time lies in 1970 to 2106. An old release that wrote UFS1 seconds as signed
values left times before 1970 that now decode after 2038; FreeBSD replaces
a UFS1 time later than the present with the present when it reads the inode
[SUB], and fsimg delivers the stored value, since a result that depends on
the clock is not a reading of the volume. Nanoseconds outside 0 to
999999999 are `FSIMG_ECORRUPT` by policy; E2 records whether any kernel or
formatter writes such a value, and if one does the field is clamped to zero
and the entry's time delivered in whole seconds.

The reader delivers access, modification and change times on both versions
and the birth time as `created` on UFS2.

### Links

Several directory entries may name one inode that is not a directory. Each
is delivered as a separate entry with the same content and metadata; the
common model has no link identity. A directory is named by one entry
besides its own `.` and its children's `..`, which the
[parent rule](#dot-entries-and-the-parent-rule) enforces.

### File flags and snapshots

The file flags (immutable, append-only, no-dump and the rest) are not
delivered and set no mark, as HFS Plus delivers no BSD flags. One flag
changes how the inode is read: the snapshot flag.

A **snapshot** is a file whose block pointers describe the whole volume as
it was at one instant. Its pointers are not all addresses: the value 1
marks a block that was free when the snapshot was taken, 2 a block another
snapshot holds, and a pointer equal to its own logical block's address a
block not yet copied [FS], [FK]. The superblock lists up to 20 snapshot
inode numbers in `fs_snapinum`. The list is the words before its first
zero, as FreeBSD reads it [FK]; a listed number outside the
[inode range](#addressing) is `FSIMG_ECORRUPT` at open.

An inode is a snapshot when `fs_snapinum` lists it or its flags carry the
snapshot bit, `0x00200000` [ST]. A snapshot is listed as a regular file with its stored size and
metadata. The content mapper never runs on it: reading its content is
`FSIMG_EUNSUPPORTED` naming the entry, and extraction treats it as any
unreadable entry. Verification of a volume with a snapshot is
[incomplete](#verification), and fails when a listed inode is not an
allocated regular file carrying the bit, which `fsck_ffs` removes from the
list [FK].

### Extended-attribute area

A UFS2 inode with a nonzero attribute size keeps its extended attributes,
ACLs and MAC labels among them, in up to two blocks named by the pointers
at offset 96. The reader validates the area's frame: the size is at most
two blocks, each pointer the size requires is a valid fragment run, the
last of them fragment-rounded as a file's tail is, and a pointer the size
does not require is zero. A violation is `FSIMG_ECORRUPT`.

Such an entry carries `FSIMG_META_EXTRA_DATA`. The attributes are not
delivered. Verification also walks the area's records, each a 4-byte
length, a namespace byte, a padding count, a name length and the name,
padded to 8 bytes and followed by the content [EA], and requires every
length to be a multiple of 8 that covers its header and name and ends
inside the area. E7 confirms the record rules on volumes with ACLs and user
attributes; until then a record violation makes verification incomplete
rather than failed.

UFS1 keeps extended attributes in ordinary files under `.attribute` in the
root, which are delivered as the files they are. A UFS1 entry never carries
the mark.

## Content mapping

One mapper turns a logical range of any inode's content, a file's, a
directory's or a long symbolic link's, into physical ranges and zero
extents.

**Central construction.** The logical block `n` of an inode is reached
through a path of at most four pointers whose shape depends only on `n` and
the pointers per indirect block `p` (`bsize / 8` on UFS2, `bsize / 4` on
UFS1):

| Logical blocks | Path |
| --- | --- |
| 0 to 11 | The direct pointer `n` |
| The next `p` | The single indirect pointer, then one entry |
| The next `p^2` | The double indirect pointer, then two entries |
| The next `p^3` | The triple indirect pointer, then three entries |

Each step applies the same three rules:

1. **Zero is a hole.** A zero pointer at any level means every logical
   block beneath it was never written. The mapper reports the whole span as
   a zero extent under the [hole rules](design-holes.md) and reads nothing.
2. **Every pointer is proved before it is used.** A nonzero pointer and its
   length must form a valid [fragment run](#fragments-blocks-and-groups). A
   negative pointer or an invalid run is `FSIMG_ECORRUPT`. An indirect
   block is always a whole block.
3. **Depth is fixed.** The path length comes from `n`, never from the
   volume, so no chain of pointers can form a cycle and no visited set
   exists.

**The tail rule.** A data block is a whole block, with one exception: the
last block of a file, when its logical number is below 12 and the size is
not a multiple of the block size, is stored in the fragments its bytes
need, `ceil((size mod bsize) / fsize)`. This is the imported `sblksize()`
[FS]. A file of more than 12 blocks ends in a whole block.

The mapper never reads a pointer beyond the last block the size requires.
Consecutive mapped blocks coalesce into one physical range. Bytes of the
last block or fragment beyond the size are not delivered.

A directory has no holes: a zero pointer inside a directory's size is
`FSIMG_ECORRUPT`, as `fsck_ffs` refuses it [FK]. A regular file may have
holes anywhere when read; a file whose last block is a hole is a
[verification](#verification) failure, since FreeBSD always allocates the
last block.

### Symbolic links

A symbolic link whose size is less than `fs_maxsymlinklen`, 120 bytes on
UFS2 and 60 on UFS1, keeps its target in the inode's pointer area, starting
at the first direct pointer; a longer target is content read through the
mapper. The kernel stores and reads a link by exactly that comparison
[VN], and `fsck_ffs` checks it the same way [FK]. `validate_sblock()`
requires the superblock field to equal those two values. E5 records the
boundary on a kernel-made volume: a 119-byte target inline and a 120-byte
target in a fragment.

The target is delivered as content, without a terminator. A target that
holds a NUL byte is `FSIMG_ECORRUPT`. A target longer than the common
1024-byte limit, or of zero length, is `FSIMG_EUNSUPPORTED` naming the
entry; E5 records whether FreeBSD creates an empty target.

### Devices, FIFOs and sockets

These kinds have size zero and no content; a nonzero size is
`FSIMG_ECORRUPT` [FK]. A device's number is the first direct pointer, into
which the kernel stores the number it is given without splitting it: 64
bits on UFS2 and 32 on UFS1 [DI], [VN]. The value is FreeBSD's device
number [TY]: `dev_major` is bits 8 to 15 with bits 40 to 63 above them, and
`dev_minor` is bits 0 to 7 and 16 to 31 in place with bits 32 to 39 at
bits 8 to 15. A UFS1 inode holds only the low 32 bits, so there
`dev_major` is bits 8 to 15 and `dev_minor` the word with those bits
cleared, and a major above 255 or a minor with bits 8 to 15 set cannot be
stored. The UFS1 word is read as unsigned. That is fsimg's policy and
differs from FreeBSD, whose own read widens the word as a signed value, so
a word with bit 31 set shows there with every higher bit set, a number no
`mknod` call stored. A number of all ones in the
stored width is `FSIMG_ECORRUPT`, as `fsck_ffs` clears such a device [FK],
[PA]. E5 records `mknod` and `ls -l` on a mounted volume as the
observation, including what FreeBSD shows for a UFS1 word with bit 31
set. The writer stores no device:
the catalog refuses the kind
([device node design](design-device-nodes.md)).

## Directories

A directory's content is read through the mapper and cut into 512-byte
chunks. Each chunk is decoded on its own: no record crosses a chunk
boundary, so a kernel can write one chunk atomically. [DR]

### Entries

| Offset | Size | Field |
| ---: | ---: | --- |
| 0 | 4 | Inode number |
| 4 | 2 | Record length |
| 6 | 1 | Type |
| 7 | 1 | Name length |
| 8 | Name length | Name, then NUL padding to a multiple of 4 |

The records of a chunk follow one another by record length and together
cover exactly its 512 bytes. A record length is a multiple of 4, at least
8, and at least the space its name needs, `8 + name length + 1` rounded up
to 4; a record ends inside its chunk. The space a record has beyond its
need is free: a kernel deletes an entry by adding its record's length to
the one before it.

* **Inode number 0** marks an empty slot, which a kernel leaves when it
  deletes the first record of a chunk and `fsck_ffs` when it removes any
  record. Its record length obeys the same rules, with the need computed
  from its stored name length, as `fsck_ffs` checks it [FD]; its type and
  name are stale bytes and are not read.
* **A live entry** has a name of 1 to 255 bytes without NUL or `/`, and an
  inode number that is valid, initialized and allocated. Its type is the
  inode's type bits shifted right by 12: 1 FIFO, 2 character device, 4
  directory, 6 block device, 8 regular file, 10 symbolic link, 12 socket.
  Type 0 defers to the inode; another value that disagrees with the inode
  is `FSIMG_ECORRUPT`.
* **A whiteout** has type 14 and inode number 1. It is an object kind the
  common model does not carry, so it fails its directory's preparation with
  `FSIMG_EUNSUPPORTED` naming the entry, as the
  [metadata design](design-metadata.md#entry-kinds) states for every such
  kind. Type 14 with another inode number, or inode 1 with another type, is
  `FSIMG_ECORRUPT` [P2].

Any other violation is `FSIMG_ECORRUPT`. The reader takes a name by its
length and requires nothing of padding bytes, the NUL after the name included, which only
[verification](#verification) requires. E4 records what a kernel leaves in deleted and empty slots
and whether any producer writes type 0.

### Dot entries and the parent rule

The first record of a directory's first chunk is `.` and the second is
`..`; FreeBSD creates every directory that way, and `fsck_ffs` requires
both at those positions and removes a later record with either name [DR],
[NF], [P2]. Neither is delivered as a child, and neither name may appear
again.

When preparation decodes directory `D` reached from parent `P`, `D`'s `.`
must name `D` and its `..` must name `P`, the root's `..` naming the root,
and no other entry of `D` may name `D` or `P`. A violation is
`FSIMG_ECORRUPT`. Each reachable directory therefore has one parent, and
walking down from the root follows that parent's single edge, so a
reachable directory can never be its own ancestor and no visited set is
needed to stop cycles.

Two entries in one parent naming the same directory satisfy that rule, and
a chain of such pairs would be walked once per path, doubling at each
level. They are refused where repeated names are: a record of type 4 or 0
gives the common directory preparation a second
[comparison key](design-directories.md#namespace), its inode number in a
form no name can take, so a second record for one directory in the same
parent is `FSIMG_ECORRUPT` from the sort that finds repeated names. A
reachable directory therefore has exactly one record and the walk visits
it once. A type-0 record takes the key because its kind is unknown until
its inode is read, which also refuses two type-0 names for one file in one
directory. Provisional, E4: if a producer writes type 0, preparation reads
a type-0 record's inode to learn its kind before it chooses the keys;
while none is known, the key rule stands.

### Names

Names are raw bytes with no defined encoding. UFS declares the
[portable name profile](design-directories.md#omitted-names),
`FSIMG_NAME_PROFILE_PORTABLE`: a name that is strict UTF-8 without control
bytes is delivered, and any other legal name makes its entry omitted rather
than the volume unreadable. The namespace key is the raw name, compared
bytewise, with no normalization or case folding. Entries are in no
particular order, and a repeated name in one directory is
`FSIMG_ECORRUPT` under the common directory preparation.

## Verification

Verification establishes what `fsck_ffs` establishes, without repairing
and without a table of the volume in memory. Its rules are those of
`fsck_ffs` passes 1 to 5 [FK], [P2], [P4], [P5], arranged as three streams and one
comparison:

1. **Inode scan.** Every initialized inode of every group is decoded, in
   inode order. An unallocated inode must have zero size and zero pointers.
   An allocated inode is checked by the [inode rules](#inodes). When its
   pointer words hold [addresses](#kinds-and-fields) its whole pointer
   tree is walked, indirect blocks included; an inline link and a device
   have none. Every fragment run the inode holds, its attribute area's
   too, is appended to the **claim stream**. A
   [snapshot](#file-flags-and-snapshots) is the one allocated inode whose
   allocation is not read: its pointer words are not addresses, so neither
   they nor its attribute area are walked and it appends no claim. The
   scan emits one **inode record** for every allocated inode, a snapshot
   included: number, kind, link count.
2. **Namespace walk.** The common walker visits every directory from the
   root. Every directory record, `.` and `..` included, appends the inode
   number it names to the **reference stream**. The walk reads a mapped
   symbolic link's target, at most 1024 bytes, for each of its names, as
   reading does. File content is not read here: under payload verification
   each regular file's content is read to its size once per inode, after
   ownership and link counts have been reconciled, so a file with many
   names is read once and a cross-linked inode is refused before any of
   its content is read
   ([driver](design-ufs-driver.md#verification)).
3. **Format claims.** The driver appends the ranges the format owns: in
   group 0 everything before its data area; in every other group the span
   from its superblock copy to its data area; and the summary area, the
   `howmany(fs_cssize, fsize)` fragments at `fs_csaddr`, in whichever
   group the superblock places it. These are the ranges pass 1 of
   `fsck_ffs` marks before it reads an inode [FK]. Each is computed from
   the validated geometry and superblock, at the place the structure
   occupies on this volume.

The streams are sorted in scratch storage by the
[common verification helpers](design-verification-helpers.md), and the
rules are read off them:

* **Superblocks.** The primary passes open's checks with no non-critical
  finding. Every group's copy, parsed in
  [copy mode](#the-superblock), carries the same magic and the same value in
  every field that fixes the layout (the sizes, shifts, counts per group,
  group offsets, `fs_size`, `fs_ncg`, `fs_cssize`, `fs_cgsize` and the
  claimed location), its `fs_sblockactualloc` is its own offset or zero,
  and its check hash holds when hashes are kept. Counts, times, flags and
  state of a copy are not compared, since `newfs` writes the copies before
  the volume is populated and nothing updates them. Provisional, E1 and E7:
  the experiments record which fields of the copies agree after `newfs`,
  `makefs`, `growfs` and `tunefs`; a field they show to differ on valid
  volumes leaves the list. A UFS2 recovery record, present when its first
  word is the UFS2 magic, must equal the primary's four values.
* **Group headers.** Every header has its magic and its check hash, and
  its 168 bytes equal those of a derived header, compared whole as
  `fsck_ffs` compares them [P5]. The derived header starts as zeros and
  takes the magic, the index, the derived fragment count, offsets, inode
  count and cluster-map length, on UFS1 the old cylinder and inode counts,
  and the counts derived below. Five things are copied from the stored
  header: the two times, the unreferenced count, the check hash, the
  initialized count when it is at most `ipg`, and each of the three
  rotors when it lies inside the group. No list of fields decides what is
  checked: every other byte, the reserved ones included, is held to the
  derived value.
* **Inode fields.** Size and pointers agree. A pointer the size does not
  require is zero, in the inode and in each indirect block the size
  reaches, whose entries beyond the last one needed are zero; a device's
  words after the first are zero; the bytes of an inline link's pointer
  area beyond its target's last pointer-sized word are zero; and the last
  block of a regular file or mapped link is allocated. The stored block
  count equals the fragments the inode claims, attribute area included,
  times `fsize / 512` [FK]. Every rule of this item is read off the
  inode's allocation, so none of them is applied to a snapshot, the block
  count's among them: a snapshot is held to the [inode rules](#inodes)
  the scan applies to every allocated inode and to the snapshot-list rule
  below.
* **Ownership.** Claims are exclusive: no two claims overlap, whether both
  come from inodes or one is a format claim. This is where a file run in
  group 0's boot area is refused. The scan fails as soon as the fragments
  claimed outnumber `fs_size`, when an overlap is certain, so its work is
  bounded by the volume's size.
* **Maps.** For each group, in order, the derived fragment map (a bit set
  for each fragment no claim covers) equals the stored one; the derived
  inode map (a bit set for each allocated inode, and for inodes 0 and 1)
  equals the stored one; and the cluster map has a bit set exactly for each
  wholly free block. Each stored map is compared over its whole stored
  length with a derived one that starts as zeros and takes the bit of
  every fragment of the group no claim covers and of every allocated
  inode, which is how pass 5 of `fsck_ffs` builds the maps it compares
  [P5]. A fragment is therefore in use only because a claim covers it. The
  format's own ranges enter as the format claims above, at the places the
  geometry and `fs_csaddr` give, and nothing is taken from the map `newfs`
  gives a new group, which reserves the summary area behind group 0's
  inode blocks [NF]: on a volume whose summary area `growfs` has moved
  [GF], the area is in use where it lies and the range it left is free unless a
  file claims it, with no rule for either. The bits of a map beyond the
  group's fragments or inodes, those of a short last group among them, are
  zero, as `newfs` leaves them and pass 5 derives them. Provisional, E1: a
  volume `growfs` has extended, with its summary area outside group 0,
  verifies where `fsck_ffs -fn` reports it consistent. If the fixture
  cannot be made the rule stands, since it is pass 5's own derivation and
  `validate_sblock()` accepts the area in any group [SUB].
* **Counts.** For each group, the derived header's counts of directories,
  free blocks, free inodes and free fragments, its free-run counts
  `cg_frsum` and the derived cluster summary are the values the imported
  `ffs_fragacct()`, block tests and cluster scan give for the derived
  maps. The group's 16-byte entry in the summary area equals its header's
  counts, and the 64 bytes of `fs_cstotal` equal, compared whole, the four
  sums with every other byte zero. The free-cluster total is among those
  zeros: `newfs` leaves it zero, the kernel
  changes it only at `fsck_ffs`'s request, and the total `fsck_ffs`
  compares it with never counts a cluster [NF], [AL], [P5].
* **References.** Joining the reference stream with the inode records:
  every referenced inode is allocated; every allocated inode's link count
  equals the number of records naming it, which for a directory is its
  parent's entry, its own `.` and each child's `..`; a directory other than
  the root is named by exactly one record that is neither `.` nor `..`; and
  an allocated inode no record names is an unreachable inode, a failure.
  A record of type 0 is a failure here although reading accepts it, since
  `fsck_ffs` requires every record's type to equal its inode's, and so is
  a live record whose name is not followed by a NUL byte [P2], [P4], [FD].
  A [snapshot list](#file-flags-and-snapshots) entry names an allocated
  regular file carrying the snapshot bit.

Memory is the reader's block-sized windows, a second group block in which
the derived header is built beside the stored one, one 65536-byte buffer
for the summary area and for payload, and the sort buffers the scratch
budget grants. A block is at most 65536 bytes, so no buffer is larger.

Verification is **incomplete**, not failed, when it cannot derive a rule's
input or may not certify the result: a volume with a
[snapshot](#file-flags-and-snapshots) lacks that inode's claims; an unknown
[check-hash bit](#check-hashes) leaves a declared hash unchecked; and a
volume that is [not clean](#volume-state), in any of the states that
section lists, is never reported valid. Every other rule still runs, and a
finding of any rule fails with its class. With no finding the result is
incomplete and names the reason, which for a volume that is not clean is
its state and for a snapshot is the snapshot's inode.

What a snapshot removes is exactly what needs its allocation:

* The snapshot itself is held to no rule read off an allocation: its
  pointers, its attribute area and its block count are not examined, and
  under payload verification its content, which the mapper refuses, is not
  read.
* The rules that need every claim of the volume are skipped: the maps, the
  counts, the summary area and totals, and the comparison of each group
  header with a derived one, whose counts come from the maps. Each header
  keeps the checks reading applies to it: magic, index, offsets and check
  hash.
* Ownership still runs over the claims that are derived, those of every
  other inode and of the format, since they must be disjoint whatever a
  snapshot holds. Payload is therefore read only after overlapping claims
  have been refused, on a volume with a snapshot as on any other.
* The superblock, inode-field and reference rules run unchanged for every
  other inode, and the reference rules count a snapshot as the regular
  file it is.

Verification reports structure, never authenticity: the check hashes are
unkeyed, and file data carries none.

## Failure classification

| Condition | Status |
| --- | --- |
| No standing superblock candidate, or a prefix too short to hold one | `FSIMG_EFORMAT` |
| A byte-swapped magic; an unknown `fs_flags` bit; the 4.2BSD inode format; gjournal on a volume not clean; a soft-updates journal not replayed, until E7 confirms it reads; a NetBSD write-ahead log, in-filesystem quotas or extended-attribute magic; an Apple UFS label; a whiteout entry; reading a snapshot's content; a symbolic-link target of zero or more than 1024 bytes; writing `ufs1` | `FSIMG_EUNSUPPORTED`, naming the feature or entry |
| The unfinished-`newfs` magic; a failed fatal superblock check; a check-hash mismatch; a UFS1 `fs_old_cpg` outside its range, or group header offsets that end past `fs_cgsize`; a snapshot list entry outside the inode range; a group header whose magic, index or offsets differ from the derived values; an initialized count above `ipg`; an invalid fragment run or negative pointer; a field outside its range; an unknown inode type; a directory record that breaks the entry rules; a hole in a directory; an entry naming an invalid, uninitialized or unallocated inode; a type that disagrees with its inode; a parent-rule violation; a repeated name; a second record for one directory in the same parent; a referenced structure past the end of a truncated volume; and, in verification, any difference between stored and derived group headers, maps, counts, link counts and block counts, a nonzero pointer the size does not require, an overlapping claim or more fragments claimed than the volume has, an unreachable inode, a record of type 0 or without its name's terminator, a snapshot list entry that is not a snapshot, a non-critical superblock finding | `FSIMG_ECORRUPT` |
| Verification that found nothing but is incomplete: a volume not clean, snapshots, or another reason under [verification](#verification) | `FSIMG_EUNSUPPORTED`, naming the first reason, after every rule has run |
| Memory, scratch, work or time exhausted | The budget's error, never `FSIMG_ECORRUPT` |
| An I/O failure | The I/O error |

Salvage extraction steps over an unreadable entry as for every format.

## Reader profile

| Common field | Source |
| --- | --- |
| Kind | The mode's type bits |
| Size | The inode's size; zero for directories, FIFOs, devices and sockets |
| `uid`, `gid` | Owner and group |
| `mode` | The low twelve mode bits |
| `modified`, `accessed`, `changed` | The three times, with nanoseconds |
| `created` | UFS2 birth time; absent on UFS1 |
| `dev_major`, `dev_minor` | Devices only |
| `FSIMG_META_EXTRA_DATA` | UFS2 entries with an extended-attribute area |

File flags, generation numbers, the directory depth and the modification
revision are not delivered. Volume information reports the version, label,
identifier words, block and fragment sizes, the group geometry, the sizes
and free counts, `fs_flags` and `fs_metackhash` with decoded names and
unknown bits, the [state](#volume-state), the times, the last mount point
escaped, and the number of snapshots.

Format limits in the capability records: names of 255 bytes, a label of 31
bytes, a link target of 1024 bytes on read, and the
[file-size limit](#kinds-and-fields).

## Writer profile

The writer builds one UFS2 layout, deterministic for a given catalog,
settings and format time. It writes files, directories, symbolic links and
FIFOs. It writes no hard links, which the catalog turns into independent
files under the [sources design](design-sources.md), and no devices,
sockets, extended attributes, file flags, snapshots or journal.

Where the format leaves a choice the writer follows `newfs`, with five
departures, each accepted only by [qualification](#acceptance-and-independent-validation):

* no soft updates, which `newfs` enables by default for UFS2 [NF];
* no `.snap` directory, which `newfs` creates as inode 3 and `newfs -n` and
  `makefs` omit [NF], [MF];
* its own allocation order, below, instead of the kernel's spreading of
  directories across groups;
* deterministic generation numbers and identifier instead of random ones;
* backup superblocks that copy the final primary instead of the state
  before the root existed.

### Geometry

The geometry is the imported `mkfs()` derivation applied to the volume
size, the block size, the fragment size and the bytes per inode, with
`newfs`'s other inputs fixed: 512-byte sectors, 8 percent minimum free,
time optimization, an average file size of 16384 and 64 files per
directory, `fs_maxbsize` equal to the block size, and `newfs`'s defaults
for `fs_maxcontig`, `fs_maxbpg` and `fs_metaspace`. The
derivation chooses the fragments and inodes per group so that the group
header with its maps fits one block and the last group is large enough to
hold its own metadata.

Defaults are 32768-byte blocks, 4096-byte fragments and one inode per two
fragments, 8192 bytes at the default size [NH]. E1 compares the writer's
superblock for an empty volume, field by field, with `dumpfs` of a `newfs`
volume of the same size; the one input not taken from a cited source is
the [transfer size](#imported-code) behind `fs_maxcontig`.

`newfs` adjusts its inputs when they do not fit: it moves the bytes per
inode until a group header fits a block and the inodes can be numbered,
and doubles both sizes on a volume too large for them. The writer treats
the two kinds of input differently:

* **The block and fragment sizes are fixed.** The settings resolve them,
  defaults included, before any entry is placed, every
  [layout](#layout) position is computed from them, and the derivation
  never changes them. A volume too large for them, where `newfs` would
  double them or a checked product leaves its field's range, is
  `FSIMG_ERANGE` naming the sizes, whether they were set or defaulted; a
  larger block size is the remedy.
* **The bytes per inode may move**, since no entry's position depends on
  it. The writer accepts the adjusted value for a setting left at its
  default and refuses an explicit one the derivation would change with
  `FSIMG_EINVAL` naming the value it reached.

A volume smaller than the derivation's minimum is `FSIMG_ERANGE` for an
exact size; [automatic sizing](#settings-and-sizing) raises its candidate
to the minimum the derivation reports.

### Volume

* The superblock is at 65536 and claims it; `fs_old_flags` is `0x80`.
  `fs_flags` is `0x200` alone and `fs_metackhash` is 7: superblock, group
  and inode hashes, as the pinned `newfs` writes on a current system
  (provisional, E1; if a `newfs` volume shows another set, the writer
  writes that set).
* `fs_clean` is 1 and every in-core and pending field is zero. `fs_time`
  and each group's time are the format time. `fs_fsmnt` is empty.
* `fs_sbsize` is 1376 rounded up to a fragment, at most 8192. Bytes of the
  superblock's 8192 beyond it are zero.
* Bytes 0 to 65535 are zero, except the 20-byte recovery record ending at
  65536, which `newfs` writes and `fsck_ffs` uses [NF].
* Every group holds a copy of the final superblock at its `sblkno` with
  `fs_sblockactualloc` set to the copy's offset and its own check hash.
* The summary area is at the start of group 0's data area, where `newfs`
  places it [NF], and `fs_csaddr` names that fragment.
* `fs_size` is the volume length divided by the fragment size, rounded
  down; a partial fragment after it is zero.
* Hashes are computed last, over final bytes.

### Layout

The writer never frees, so allocation is one forward cursor.

**Central construction.** Skipping the ranges the format owns, the data
fragments of all groups in address order form one sequence of whole blocks.
It starts at the first block boundary after the summary area and ends with
the volume's last whole block. The cursor walks that sequence once, in
catalog order, in fragments:

* a whole block is placed at the cursor rounded up to a block boundary;
* a fragment tail of `n` fragments is placed at the cursor when it fits in
  the cursor's block, and at the next block boundary otherwise.

Fragments the cursor steps over stay free and are recorded as free in the
maps. Tails of consecutive small files therefore share blocks, and nothing
else needs a rule. A first-fit search over every partly filled block would
leave fewer fragments free and would need a table of open blocks on whose
state the layout then depended; E11 measures the fragments the cursor
leaves free on a tree of small files.

For each catalog entry in the catalog's deterministic order, root first:

1. A regular file, a directory or a long symbolic link takes its blocks in
   logical order. An indirect block is placed immediately before the first
   block it maps, so the single indirect block follows the twelfth data
   block, and each lower indirect block precedes its own span.
2. Every block within the entry's size is allocated, with every indirect
   block above it: the writer writes no hole, so no pointer within the
   size is zero and the layout needs nothing from a source but its size.
   A host file reports its content as one DATA range, so a hole could
   arise only from content a source declares to be zero. The common copy
   writes nothing for a ZERO range, so a block under one keeps the zeros
   of the pre-zeroed volume and the output file stays sparse on the host.
   Data is never scanned for zeros.
3. The last block of a file whose logical number is below 12 is a tail
   under the [tail rule](#content-mapping).
4. An empty file, a FIFO and a short symbolic link take no fragments.

Because plan order is address order, each group's maps and counts are built
in one pass over the plan rows that fall in the group, by the derivation
[verification](#verification) applies to a stored volume: the claims are
the runs the cursor placed and the ranges the format owns, the summary
area at the `fs_csaddr` the writer wrote among them; a fragment no claim
covers is free; and the counts come from the same imported functions. The
writer keeps no reservation of its own beside the claims, so its output
passes verification's ownership, map and count rules by construction.

The layout is a function of the catalog and the settings. A kernel needs no
particular placement, and FreeBSD's own policy of spreading directories
would make the layout depend on a simulation of that policy.

### Inodes

The root is inode 2 and catalog entries take the following numbers in
catalog order, so the inodes used in each group are a prefix of its table.
Inodes 0 and 1 are marked used and left zero.

* `cg_initediblk` of a group with `u` inodes in use is `u` rounded up to a
  whole block of inodes, at least two blocks and at most `ipg`, which is
  the `newfs` value for an empty group. Inode blocks below it are emitted,
  with unused inodes zero; inode blocks at or above it are emitted as zero
  ranges. Provisional, E10: `fsck_ffs` and a kernel that then allocates
  inodes accept the count. If they do not, or E10 cannot run, the count
  is `ipg` in every group and every inode block is emitted.
* The generation number of inode `i` is `i`. A kernel requires only that
  it be nonzero, drawing a random one for an inode that has none, and
  changes it when it reallocates the inode [VFS], [AL]. `newfs`
  draws it at random so that NFS file handles cannot be guessed; a
  deterministic image cannot keep such a secret, and the limitation is
  documented for volumes that will be exported.
* The link count is 1, and for a directory 2 plus its subdirectories. A
  directory with more than 65498 subdirectories exceeds the format's link
  limit and is `FSIMG_EUNSUPPORTED` naming it.
* The block count is the fragments the entry holds, indirect blocks
  included, times `fsize / 512`.
* A directory's depth field is its distance from the root. The flags, the
  attribute size and pointers, the kernel flags and the revision are zero.
* A file larger than the [file-size limit](#kinds-and-fields) is
  `FSIMG_EUNSUPPORTED`.

### Directories

A directory's content is 512-byte chunks: `.` and `..`, then the children
in the catalog's order, each record at its minimum length, a chunk filled
until the next record does not fit, and the last record of each chunk
extended to the chunk's end. Types are set from the kinds. Unused bytes are
zero. The size is the chunk count times 512 and the content is stored like
a file's, tail included. A directory whose size would exceed `0x7fffffff`,
the [limit](#kinds-and-fields) the reader holds it to, is
`FSIMG_EUNSUPPORTED` naming it.

### Metadata and defaults

Owner and group are stored exactly; absent, they are 0. The mode is stored
exactly; absent, it is `0755` for directories and symbolic links and `0644`
for files and FIFOs. Times are signed 64-bit seconds with nanoseconds, so
every representable time is stored exactly. An absent modification time
takes the format time, the UTC host clock sampled once during planning; an
absent access or change time takes the entry's modification time. The birth
time is the entry's `created` when present and its stored modification time
otherwise: a FreeBSD kernel never leaves a file born after it was last
modified, and an old file given the format time as its birth would be. In
reproducible mode every time is the epoch.

### Settings and sizing

| Setting | Rule |
| --- | --- |
| `allocation_unit_bytes` | The fragment size: 0, or a power of two from 512 to 65536; 0 selects 4096 |
| `ufs_block_bytes` | The block size: 0, or a power of two from 4096 to 65536 that is 1, 2, 4 or 8 fragments; 0 selects 8 fragments, at most 32768 and at least the fragment size |
| `ufs_bytes_per_inode` | 0, or a count from the fragment size to `2^31 - 1`, the range the derivation's arithmetic is checked for; 0 selects two fragments |
| `sector_bytes` | 0 or 512 |
| `volume_bytes` | 0, or a multiple of 512 holding the plan |
| `min_free_bytes` | Free data fragments beyond the plan, rounded up to a fragment |
| `label` | At most 31 bytes of ASCII letters, digits, `-` and `_`, the set `newfs` accepts [NF]; stored NUL-padded |
| `volume_uuid` | Its bytes 0 to 3 and 8 to 11, each read as a little-endian word, are the two identifier words. Unset in reproducible mode it follows the [identifier rule](#identifier-role); unset otherwise, `FSIMG_EINVAL`, and the CLI supplies a random value |
| `epoch` | The format time in reproducible mode: any signed 64-bit second count |
| Inode capacity | Zero; the format's inode count comes from the bytes per inode, so a nonzero value is `FSIMG_EINVAL` |

The table names settings by their field in the write settings; the driver
design gives each field's CLI key, `cluster`, `block` and `density` for
the first three. `allocation_unit_bytes` is the fragment because the
fragment is the unit every address counts and the smallest a file
occupies. Its key is `cluster` because the settings catalogue has one key
per field, and the manual page documents `cluster=` as the fragment size
for UFS. The common inode capacity is refused because the format's inode
count follows from the bytes per inode and the geometry, so a second
setting could only contradict the first.

A volume holds the plan when both hold:

* `n + 2 <= ncg * ipg`, for `n` catalog entries;
* `F + ceil(min_free_bytes / fsize) <= D * frag`, where `F` is the
  cursor's final position in the block sequence and `D` the number of whole
  data blocks after the summary area.

`F` depends on the catalog, the block size and the fragment size and not on
the volume size, because the cursor's steps are the same in every geometry
of those sizes. Each candidate size therefore costs one run of the
derivation and no pass over the catalog. Automatic sizing raises the size
until both hold: a candidate below the derivation's minimum is raised to
the fragments the derivation reports it needs, and any other by what it
lacks. Under [minimization](design-sizing.md) the bytes per
inode, when unset, is the largest fragment multiple at which the derivation
still yields `n + 2` inodes. An exact size that does not hold the plan
fails with `FSIMG_ERANGE`.

## Entries for the common designs

The common documents carry one row or sentence each for UFS. They are
stated here as this design requires them.

### Format descriptor

One descriptor serves the public names `ufs1` and `ufs2`, and the
superblock's magic selects the version, as the volume signature selects
`hfsplus` or `hfsx`. Its probe prefix is 66912 bytes. Identity is the
[standing candidate](#superblock-locations-and-probe-identity): a
recognized magic in a superblock that claims the location it is found at.
Every other check is validation. The reader capability covers both names;
the writer capability covers `ufs2`, and a writer requested as `ufs1` is
`FSIMG_EUNSUPPORTED`.

### Partition type

| Name | GPT type GUID | MBR byte | APM type | Default GPT name | Meaning |
| --- | --- | --- | --- | --- | --- |
| `freebsd-ufs` | `516E7CB6-6ECF-11D6-8FF8-00022D09712B` | 0xA5 | none | `FreeBSD UFS` | FreeBSD UFS |
| `ufs1`, `ufs2` | as `freebsd-ufs` | 0xA5 | none | as `freebsd-ufs` | UFS by FreeBSD convention |

The GUID is FreeBSD's own [GPT], and the default GPT name is the one
`sgdisk` assigns to its type `a503`. 0xA5 marks a FreeBSD
slice, which normally holds a disklabel ([schemes](#schemes)). Reading a
0xA5 slice probes it as a volume. Writing a UFS volume directly into a 0xA5
slice, with no label, is provisional, E10: the experiment mounts such a
disk on FreeBSD. Until it does, composing a `ufs2` volume into an MBR
partition is `FSIMG_EUNSUPPORTED`.

### Identifier role

The [identifier rule](design-layers.md#identifiers) gains role 7, UFS
volume. In reproducible mode an unset `volume_uuid` is derived with that
role, and the two identifier words are its bytes 0 to 3, the low 32 bits of
the epoch, where `newfs` stores the creation time, and its bytes 8 to 11,
which hold the role. Two reproducible volumes of one epoch share the
identifier, with the consequence that rule states; on FreeBSD the visible
one is a shared `/dev/ufsid` name.

### Sizing row

| Format | Searched under minimization | Kept from the default policy |
| --- | --- | --- |
| UFS2 | Bytes per inode, when unset: the largest fragment multiple that still gives the catalog its inodes | Block and fragment sizes, the `newfs` group geometry, the writer's one layout |

### Metadata-loss row

| Format | Non-reproducible fallback | Reproducible selection |
| --- | --- | --- |
| UFS2 | UTC host clock sampled once during planning, any signed 64-bit second count | Epoch, with zero nanoseconds |

### Device-node row

| Format | Kinds | Device number |
| --- | --- | --- |
| UFS1, UFS2 | Mode types `020000` character, `060000` block, `0140000` socket; directory types 2, 6 and 12 | The first direct pointer of a device inode, 64 bits on UFS2 and 32 on UFS1, holding FreeBSD's device number as the kernel stores it: on UFS2 `dev_major` is bits 8 to 15 with bits 40 to 63 above them and `dev_minor` bits 0 to 7 and 16 to 31 with bits 32 to 39 at bits 8 to 15; on UFS1 `dev_major` is bits 8 to 15 and `dev_minor` the unsigned word with those bits cleared ([UFS design](design-ufs.md#devices-fifos-and-sockets)). A device, FIFO or socket with a nonzero size, or a device number of all ones, is `FSIMG_ECORRUPT` |

### Name profile

UFS joins the formats that declare `FSIMG_NAME_PROFILE_PORTABLE`.

## Resource requirements

* Reading holds the superblock, one group's header fields and six
  block-sized buffers: the group header block, one block of inodes, one
  indirect block per level and one directory block. A block is at most
  65536 bytes, so the six total at most 384 KiB. A lookup costs reads,
  never memory proportional to a file or a directory.
* No operation loads the summary area, a group's maps for reading, a whole
  directory or a whole inode table.
* Verification adds a second group block, which holds the derived header
  beside the stored one, one 65536-byte buffer for the summary area and
  for payload, and the common helpers' sort buffers; its three streams
  live in scratch storage.
* The writer's plan rows live in scratch-backed paged arrays indexed by
  catalog position. Emission holds one group header block, one block of
  inodes, one indirect block per level, one directory chunk and the common
  copy's transfer buffer. A file's regions are produced one at a time, so
  no memory grows with a file's size.
* Work is charged per inode decoded, per indirect block read, per
  directory chunk and per content batch, so a volume of sparse files with
  deep, empty pointer trees is bounded by the work budget.

## Acceptance and independent validation

Each family pairs witnesses that must pass with seeded failures that must
be refused with the stated class. A seeded failure is a valid witness with
one field changed and, where hashes are kept, the hashes recomputed, so the
refusal comes from the rule under test and proves that rule ran.

| Family | Valid witnesses | Seeded failures |
| --- | --- | --- |
| Identity | UFS2 at 65536; UFS1 at 8192 and at 0; each of the three under an assumed identity, reading and verifying as without it; a UFS1 volume with 65536-byte blocks, whose backup at 65536 is passed over; a volume inside GPT and a compressed outer layer | No magic; a magic at a location it does not claim; each byte-swapped magic; the unfinished-`newfs` magic at each home; a UFS2 magic at 8192; a prefix one byte short; a damaged UFS2 residue that claims 65536 before a valid UFS1, which an assumed `ufs1` identity then reads; under an assumed `ufs1` identity, a UFS1 volume at 0 with its magic zeroed, refused as corrupt from the bytes at 8192, and one at 8192 with its magic zeroed, which opens and whose verification refuses naming the magic |
| Superblock | Every block and fragment size pair `newfs` accepts; volumes from the minimum size to many groups; a non-critical finding, which reads and fails verification | Each fatal check of the imported validation, one field per fixture, including values that would overflow the original's arithmetic and an `fs_fshift` of -1 under valid sizes; a hash mismatch; `fs_sbsize` out of range; a snapshot list entry past the inode range |
| Flags and state | Each accepted flag; clean and not clean; a soft-updates journal clean and not replayed; gjournal clean | Each unknown flag bit; gjournal not clean; the 4.2BSD inode format; hash bit `0x04` on UFS1; flag `0x100` with a nonzero byte at 864 and at 865; flag `0x200` with a nonzero word at 904; the NetBSD extended-attribute magic; the Apple label word at 7168 before a UFS1 superblock; `fs_clean` of 2, whose verification is incomplete as not clean |
| Groups | First, middle and short last groups; UFS1 headers with old tables | Wrong magic, index or fragment count; each map offset moved; initialized count above `ipg`; hash mismatch; a UFS1 `fs_old_cpg` of 0, negative, above `fpg`, and one whose tables the original's 32-bit sum wraps back inside the block |
| Inodes | Both versions; every kind; owners above 65535; times before 1970, after 2038 and with nanoseconds; an entry in the last initialized inode | An entry naming inode 0, inode 1 as a file, a number past the table, an uninitialized inode, an unallocated inode; an unknown type; nanoseconds out of range; a size past `fs_maxfilesize`, a UFS1 size past its cap and inside the pointer tree's capacity, and a directory size past `0x7fffffff`; an inode hash mismatch |
| Content | Sizes 0, 1, one fragment, one block less one, one block, 12 blocks and each side of every indirection boundary; tails of 1 to 7 fragments; holes at the start, in the middle, under an empty single and double indirect pointer; files beyond 4 GiB through sparse sources | A pointer to fragment 0's neighbours in the boot area, past the volume, across a block boundary, into a group's metadata; a negative pointer; an indirect pointer naming a partial block; a hole in a directory |
| Links and kinds | Inline targets of 1 and 119 bytes, mapped targets of 120 and 1024 bytes; devices with large major and minor numbers; FIFOs; sockets | A target with NUL; an empty target; a target of 1025 bytes; a device with a size; a device number of all ones; a whiteout entry |
| Directories | 1- and 255-byte names; invalid UTF-8; chunks with deleted first, middle and last records; an emptied chunk; a directory of 100000 entries; deep trees | Record length zero, unaligned, too short for its name, past the chunk; a name with `/` or NUL; a missing, misplaced or repeated dot entry; `..` naming another directory; a child naming its parent; a repeated name; two records of one parent naming one subdirectory, with type 4 and with type 0; a type that disagrees |
| Snapshots and attributes | A volume with two snapshots that hold blocks, listed, with verification incomplete naming the first, payload verification included and no read through a snapshot's pointers; entries with ACLs and user attributes, marked | Reading a snapshot's content; on the snapshot volume, an ordinary file's block count off by one, two ordinary inodes claiming one fragment and a snapshot's link count off by one, each `FSIMG_ECORRUPT`; an attribute size above two blocks; an attribute pointer out of range |
| Verification | Every producer fixture that is clean verifies; the same fixture with only its clean byte cleared is incomplete, naming the state; an inline link whose target bytes form valid addresses; a file with an attribute fragment, whose block count includes it; a volume `growfs` has extended, and a generated volume whose summary area lies in its second group | One bit of each map flipped; on the volume with its summary area in the second group, the fragments behind group 0's inode blocks marked used with no claim on them, counts and hashes recomputed; each count off by one; a reserved header byte, an out-of-range rotor and a spare byte of the totals set; a summary entry and a total changed; a link count off by one; a block count off by one, and one that leaves out the attribute fragment; an empty file with a nonzero direct pointer; a nonzero entry after the last needed one of an indirect block; a device with a second nonzero word; two inodes claiming one fragment; a tree whose claims outnumber the volume's fragments, refused before the scan ends; a claim in the boot area; an allocated inode no entry names; a name without its terminator; a snapshot list entry naming an ordinary file; a backup superblock with a changed size; a file ending in a hole |
| Imported code | `ffs_fragacct()` against a plain count for all 256 map bytes at each fragment count; the block tests at each fragment count; the geometry derivation against `newfs` at every size of E1 | The validation and geometry entry points fuzzed under AddressSanitizer and UndefinedBehaviorSanitizer with finite limits |
| Writer | Empty, small, deep, wide, sparse and large-file volumes; every kind it writes; every size pair; volumes of one group and of many; byte identity across source order, budget, scratch and time zone; a poison scan of every unwritten byte | Settings out of range, bytes per inode below a fragment and above `2^31 - 1` among them; an explicit bytes per inode the derivation changes; a volume too large for its block and fragment sizes, set and defaulted; a label outside the set; a volume too small; a directory past `0x7fffffff` bytes; a source changed between planning and emission |

Independent oracles, in order of authority:

1. `fsck_ffs -fn` on a FreeBSD host, which must report no inconsistency
   and propose no change, and a read-only FreeBSD kernel mount through a
   memory disk, comparing every file's bytes and metadata with the source
   manifest. A read-write mount, file creation and removal, and a second
   `fsck_ffs` then show that a kernel can continue from the writer's maps.
2. The Linux kernel's read-only UFS driver (`ufstype=ufs2`, and `44bsd`
   for UFS1), as a second kernel that shares no code with FreeBSD.
3. `dumpfs` and `ffsinfo`, which record geometry and group contents for
   the evidence stage, and kusumi/makefs and NetBSD `makefs`, which produce
   the foreign fixtures.

`newfs`, `makefs`, `fsck_ffs` and the FreeBSD kernel share the source this
design imports from and count as one opinion on the rules; the Linux driver
is the independent one. The writer capability is registered only after its
output passes `fsck_ffs -fn` and mounts in the FreeBSD kernel with every
file's bytes and metadata matching the source, on every size pair and on
the E11 scale fixtures. Self round trips are necessary and never
sufficient.

Fixtures made under `sudo` on the FreeBSD host are disposable images;
fsimg's own tests stay unprivileged and read the recorded fixtures.

## Sources

All FreeBSD paths are in the `src` repository at commit
`975e3605ebb15cbaf5a25c1c9d1f51aed41291d0`.

| Key | Source | Standing |
| --- | --- | --- |
| FS | `sys/ufs/ffs/fs.h` | BSD-3-Clause. Superblock, group and summary declarations, constants and address macros imported; the rest read for facts |
| SUB | `sys/ufs/ffs/ffs_subr.c` | BSD-3-Clause. `validate_sblock()`, `ffs_oldfscompat_read()`, `ffs_fragacct()` and the four block tests imported; the superblock search, the hash functions and `ffs_clusteracct()` read as rules |
| TBL | `sys/ufs/ffs/ffs_tables.c` | BSD-3-Clause. Imported |
| DI | `sys/ufs/ufs/dinode.h` | BSD-2-Clause and BSD-3-Clause. Read for facts; nothing imported |
| DR | `sys/ufs/ufs/dir.h` | BSD-3-Clause. Read for facts; nothing imported |
| EA | `sys/ufs/ufs/extattr.h` | BSD-2-Clause. Read for facts; nothing imported |
| NF | `sbin/newfs/mkfs.c`, `sbin/newfs/newfs.c` | BSD-3-Clause. The geometry derivation and, of the group construction, the header offsets and the cluster-summary scan of `mkfs.c` imported; the maps of a new group, `newfs.c`'s defaults and its label rule read for facts |
| GF | `sbin/growfs/growfs.c` | Read for the fact that extending a volume can move the summary area into a new group and free the fragments it held; nothing imported |
| FK | `sbin/fsck_ffs/setup.c`, `main.c`, `pass1.c`, `inode.c`, `fsutil.c`, `suj.c` | BSD-3-Clause, `suj.c` BSD-2-Clause. `chkrange()` of `inode.c` imported; the rest read as the verification rule set and for when `fsck_ffs` replays the journal |
| P2 | `sbin/fsck_ffs/pass2.c` | BSD-3-Clause. Read for the directory size, dot-entry, whiteout and type rules; nothing imported |
| P4 | `sbin/fsck_ffs/pass3.c`, `pass4.c` | BSD-3-Clause. Read for the connectivity and link-count rules; nothing imported |
| P5 | `sbin/fsck_ffs/pass5.c` | BSD-3-Clause. Read for the group header, map and count rules; nothing imported |
| FD | `sbin/fsck_ffs/dir.c` | BSD-3-Clause. Read for the directory record checks; nothing imported |
| VFS | `sys/ufs/ffs/ffs_vfsops.c` | Read for the mount-time state rules and the generation-number rule; nothing imported |
| AL | `sys/ufs/ffs/ffs_alloc.c` | Read for lazy inode initialization, generation numbers and the free-cluster total; nothing imported |
| VN | `sys/ufs/ufs/ufs_vnops.c` | Read for how device numbers and symbolic links are stored and the link limit; nothing imported |
| PA | `sys/sys/param.h` | Values of the device block size, the maximum block size and the no-device number, taken as project constants |
| NH | `sbin/newfs/newfs.h` | Values of the default sizes, fragments per inode and per-group limits, taken as project constants |
| TY | `sys/sys/types.h` | Read for the device number's split |
| ST | `sys/sys/stat.h` | Read for the snapshot flag's value |
| CRC | `sys/libkern/gsb_crc32.c` | Read for the fact that the CRC-32C routine applies no final complement; fsimg's own `lib/core/crc32c.c` computes the hashes |
| GPT | `sys/sys/disk/gpt.h` | Read for the partition type GUID |
| NB | NetBSD `sys/ufs/ffs/fs.h`, trunk | Read for NetBSD's flag values, clean-byte bits, journal and quota fields, extended-attribute magic and Apple UFS label; never imported |
| LU | `lib/libufs/sblock.c` | BSD-2-Clause. Read for how backup superblocks are written; nothing imported |
| MF | `usr.sbin/makefs/ffs.c`, `ffs/mkfs.c`, `ffs/ffs_alloc.c`, `makefs.8` | `ffs.c` is BSD-4-Clause and is never imported; the others are BSD-3-Clause and are not used. Read for what `makefs` writes |
| GJ | `sys/geom/journal/g_journal.h` | Read for the fact that gjournal logs whole blocks beneath the filesystem |
| O1 | `newfs`, `makefs`, `fsck_ffs`, `dumpfs`, `ffsinfo` and the kernel of the FreeBSD oracle host | External oracles and fixture producers, run on disposable images |
| O2 | The Linux kernel's UFS driver in the Linux check environment | External oracle by mounting only; its source is GPL and is not read for code |
| O3 | kusumi/makefs and NetBSD `makefs` | Fixture producers for foreign layouts; no code imported |
