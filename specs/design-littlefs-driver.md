# littlefs driver

## Scope

The [littlefs format design](design-littlefs.md) establishes the on-disk
facts, the closed tables and the evidence gates. This document maps them
onto code: the modules of `lib/formats/littlefs/`, the state behind the
common reader and writer, the algorithms that keep log replay, content
lookup, verification, planning and emission bounded, and the tests that
qualify them. It states no on-disk rule; each one is a link.

The driver implements the common contracts without exceptions: the
[format descriptor and probe](design-formats.md#format-descriptors-and-profiles),
[prepared directories](design-directories.md) under the portable name
profile, [logical content](design-content.md) with mapped extents,
[emission](design-emission.md) with the placed copy, and
[sizing](design-sizing.md). Common code gains no littlefs-specific branch;
the one common addition is the setting row for the inline limit.

## Modules

| File | Owns |
| --- | --- |
| `littlefs.h` | Private types, constants and prototypes shared by the files below |
| `descriptor.c` | `fsimg_littlefs_format`: the one variant and its capability record, the [probe](design-littlefs.md#identity), and the reader and writer operations |
| `codec.c` | Pure codecs: tags, the superblock configuration, the global state, the CRC over zlib's `crc32()`, and the skip-list arithmetic: capacity, block of an offset, next hop |
| `log.c` | Metadata pairs: the [commit scan](design-littlefs.md#the-commit-scan), [block size discovery](design-littlefs.md#block-size-discovery), the choice of block, and the replay that fills the pair table. The one reader of metadata blocks |
| `read.c` | `fsimg_littlefs_reader_ops`: open with the list walk, close, volume information |
| `directory.c` | `prepare`, `replay`, `keys` and `key`; pair claims; the unfinished move's hidden entry |
| `content.c` | `resolve` and the kept search path |
| `verify.c` | The namespace walk, the skip-list walk and the list comparison |
| `write-littlefs.h` | Plan rows and the plan object |
| `write-plan.c` | `validate`, `plan`, `free`: settings, the packer and sizing |
| `write-emit.c` | `emit`: commit encoding, file blocks |

`codec.c` is shared by reader and writer, so the skip-list arithmetic and
the CRC exist once. The [test generator](#tests) has its own copies, so a
shared mistake does not hide in a round trip.

## Reading a pair

**Central construction.** `littlefs_pair_load(reader, pair)` is the
only path from two block addresses to entries. Open, directory preparation
and verification all call it, so every rule of
[metadata pairs](design-littlefs.md#metadata-pairs) holds for each of them.
It runs in two passes over the log, forwards:

1. **Scan.** Read both revision counts. Scan the newer block: follow the
   tags, run the CRC and note where the last valid commit ends and how the
   scan ended. When the block has no valid commit, scan the other. The
   scan stores nothing per tag, so bytes no valid CRC covers never reach
   the table.
2. **Replay.** Walk the same tags again up to the end the scan found and
   apply each to the pair table. When it finishes, check that every entry
   is complete.

The volume's own limits, its maxima and block count, are a separate check,
`littlefs_table_limits()`, which the list walk and `prepare` run on each
loaded pair: the root's first pair is itself loaded to learn them.

While verification runs, every load also checks the
[unwritten tail](design-littlefs.md#the-unwritten-tail) after the scan. The
check belongs to the loader, not to verification's steps, so no pair they
load can miss it.

A backwards search per entry, as the reference does it, needs no table but
costs a pass over the log per lookup, which an image of a large block with
thousands of entries turns into quadratic work.

The pair table is fixed-size:

| Part | Size |
| --- | --- |
| 1023 slots: name position, length and type; structure type and value; a 256-bit set of live attribute kinds | 52 bytes each |
| The order: slot numbers by id, 16 bits each | 2 KiB |
| Tail, tail kind, state delta, current block, how the scan ended, the longest attribute met | Fields |

An insertion or deletion moves entries of the order, at most 2 KiB, not
slots. Work is charged for the ids moved as well as for the tag, so a log
of 4-byte insertions and deletions meets the budget it really costs. The
attribute set is needed because an attribute can be set and later removed:
the [extra-data mark](design-littlefs.md#reader-profile) means that one is
still there.

Tags are read through one 4096-byte window that moves forward. Its size
does not depend on the block size, so a volume that declares 1 GiB blocks
costs no more memory than one with 4 KiB blocks. Padding is skipped, not
read.

## Probe and open

The probe implements the four cases of [identity](design-littlefs.md#identity)
on its prefix and allocates nothing. It checks one commit's CRC, that of a
first pair whose superblock was moved, since only the CRC tells it from other
data. A match says only that the volume's start is there, and open decides the
rest.

Open runs in a fixed order:

1. **Block size.** [Discovery](design-littlefs.md#block-size-discovery):
   the scan of the first commit in `log.c`, at block 0 and then, whatever
   block 0 holds, at each power of two. A candidate of the moved-superblock
   form is judged by loading its two pairs with the loader below, whose
   refusals only rule the candidate out.
2. **Identity.** The name in the block that qualified passes through
   `fsimg_reader_identity()`. Discovery compares names only while no
   identity is assumed, so an assumed one reaches this step with a wrong
   name and is recorded there.
3. **List.** Load pairs from blocks 0 and 1 along the tails. For each:
   check the [superblock
   chain](design-littlefs.md#superblock-chain-and-root) rules, XOR its
   state delta, and count it torn when the loader says so. The loader's
   address bound is the blocks the input holds until the root's copy of the
   configuration gives `N`, which is final only when the chain ends; the walk
   keeps the highest address it met,
   which must then be below `N`. The walk ends at the list's end or, past
   half the blocks present, as corrupt; a loop therefore needs no detection
   of its own.
4. **State.** Decode the XOR into the unfinished move and bit 31.
5. **Information.** Set the declared volume length, so that the reader core
   derives `missing_bytes`; the clean flag; the details and reasons. Set the
   content domain to the whole volume, since inline content lies inside
   metadata blocks.

Open is the one place whose cost grows with the number of directories. It
cannot be put off to a later step without a wrong answer: an unfinished move
is known only from every pair, and without it a listing shows one file
twice. The cost is one load per pair, charged as work and cancellable.
Forcing the format does not skip it.

Opening is not bounded by a constant, the exception the
[directory design](design-directories.md#charging-and-limits) names.

A [truncated volume](architecture.md#byte-and-object-boundaries) opens when
every pair on its list is present, whatever file blocks are missing. When
the list leads past the end of the input, open fails: whether the missing
pairs hold an unfinished move is unknown. A pair with one block past the end
fails the same way, because its missing block could be the newer one, so
truncation never selects an older state. What open allocates or walks is
sized from the blocks the input holds, not from the declared `N`: the
claimed bitset covers those blocks, and the list is held to half of them.

## Driver state

| Held for the reader's life | Size |
| --- | --- |
| Geometry, maxima, the root's address, the state, the reasons | Fields |
| The pair table and the log window | 58 KiB |
| Claimed blocks | A paged bitset, one bit per block present |
| The search path: file block indexes and addresses, with the head it belongs to | 64 entries |

Nothing else is resident. A failed load leaves the pair table marked empty,
so no later step reads half a pair.

## Directories

`prepare` starts from the pair the current entry's record names, or the
root, and loads one pair after another along its hard tails. For each pair:

* Both blocks are claimed in the bitset before the load. A block already
  claimed is `FSIMG_ECORRUPT`, which refuses cycles and shared directories
  before their entries are read.
* The superblock entry is skipped in the root's first pair and refused
  elsewhere.
* The [unfinished move's](design-littlefs.md#volume-state) entry is skipped
  when this pair shares a block with the recorded one and the id matches.
* Every other entry is admitted with `fsimg_directory_admit()`, its name
  read through the log window.

An admitted record holds the kind, the extra-data mark and one of: a pair;
the head and size of a skip list; the position and length of inline
content. These are all a later step needs, so `replay` loads no pair: it
decodes the record, holds the sizes to their limits again and fills the
entry; an address is held to the volume where it is followed. Listing a
directory of any width loads each of its pairs once.

`keys` and `key` use the raw name through the common portable-profile
functions.

## Content

`resolve` returns mapped extents. Inline content is one extent at the
recorded position. For a skip list it computes the file block of the offset
and the byte within it from the
[closed form](design-littlefs.md#content), finds that block's address, and
returns the block's data as one extent. Neighbouring blocks are never
joined: each begins with its own pointers.

**The kept path.** A search from the head follows 9 pointers on average for
a file of 65541 blocks, and grows with the logarithm of the size. A
sequential read would repeat that for each block. `resolve` instead keeps
the file blocks its last search passed, in decreasing order. A new target
starts from the last kept block that is not below it, after dropping those
that are. Every kept block's address was read from the file's own pointers,
so any of them is a correct start, and the path is only a shortcut: it
cannot change which block is found. A sequential read then follows one
pointer per block. A plain search passes at most 49 blocks and the array holds
64; reading backwards adds a block to the path each time, so a full path is
cut back to the head and the search starts over. The path is dropped when the
head differs or an entry ends.

Each address is checked against `N` before it is followed. File block
indexes strictly decrease along a search, so no cycle in the pointers can
extend it.

## Verification

Verification runs on an untouched reader. The common entry point refuses an
assumed identity first. Then:

1. **List.** Walk the list again and append each pair, as its lower and
   higher address, to the *list* stream. Hold the pair's longest attribute
   to the volume's maximum. Append the pairs of the chain before the root
   to the *tree* stream and to the claims.
2. **Walk.** The common walk runs once, unpruned. `prepare` reports to the
   verifier's sink each pair it loads and each entry's name. The sink
   appends the pair to the tree stream and its blocks to the claims, and
   compares each name with the previous one of that directory for the
   [order](design-littlefs.md#verification).
3. **Files.** For each regular file in the walk, the skip-list walk below
   checks its pointers and appends its blocks to the claims as coalesced
   runs. Payload verification then reads the file through
   `fsimg_verify_payload()`.
4. **Reconcile.** Seal the claims and drain them, which refuses any
   overlap. With bit 31 clear, sort the two pair streams and require them
   to be equal and free of repeats. The blocks claimed and the rest of `N`
   are the report's allocated and free counts.
5. **Reasons.** Report the first reason the volume is
   [interrupted](design-littlefs.md#volume-state), when there is one.

**The skip-list walk** goes from the last block back to block 0 through
pointer 0 of each. File block `k` has pointer `x` only when `2^x` divides
`k`, and then `k - 2^x` is also divisible by `2^x`. So at any moment at most
one pointer of each level is waiting to be checked: it was read at block
`k`, and the walk meets its target before it meets another block with a
pointer of that level. The walk keeps one expected address per level, at
most 25, and checks each when it arrives. Every pointer of a file of any
size is verified with constant memory and one read per block.

The number of blocks claimed is checked against `N` as claims are appended,
before the file's content is read. Files that share blocks therefore end
verification as corrupt after at most one volume's worth of payload.

## Writer settings

| Setting | Field | Driver rule |
| --- | --- | --- |
| `cluster=` | `allocation_unit_bytes` | The [block size](design-littlefs.md#settings-and-sizing) |
| `inline=` | `littlefs_inline_bytes` | The largest inline file |
| `version=` | `littlefs_minor_version` | `2.0` or `2.1`, the disk version |
| `fill=` | `littlefs_fill_byte` | `0x00` or `0xff`, the value of unused bytes |
| `-s` | `volume_bytes` | 0 or an exact size |
| `--free-space` | `min_free_bytes` | Free blocks beyond the plan |
| `sector=` | `sector_bytes` | 0 or the block size, which validation resolves it to |
| `-L`, `uuid=`, `inodes=` | | Refused: the format has none |

`inline=`, `version=` and `fill=` are format-specific rows of the
[settings catalogue](design-settings.md), refused by every other format
unless at their defaults.
`cluster=` is the key of `allocation_unit_bytes` in every format; the manual
page says that for littlefs it is the device's block size.

## Planning

**Central construction.** The [layout](design-littlefs.md#layout) makes
every address a function of a pair's number or a file's first data block.
The packer, `littlefs_pack_pair()` and `littlefs_pack_entry()`, is the one
place that decides which entries share a pair; emission refuses a commit whose
length differs from what the packer counted. The catalog's child stream groups children by directory
in ID order but puts a name before those it is a prefix of, the opposite of
[littlefs's order](design-littlefs.md#directories), so planning first sorts
the children by parent and `littlefs_name_compare()`, the comparison
verification uses, into a stream of its own. The packer reads that stream.
Planning runs it to count pairs and emission runs it again to fill them, so
the two cannot disagree.

Rows live in a scratch-backed paged array indexed by catalog ID and hold,
for a directory, its first pair's number and, for a file, its first block
counted from the start of the file area and its block count.

1. **Settings.** Fix the block size and the inline limit.
2. **Directories.** For each directory in ID order, run the packer over its
   children and record its first pair. The pass consumes the sorted children
   once and ends with the pair count `P`. A name above 255 bytes is refused
   here.
3. **Files.** For each file above the inline limit, in ID order, compute its
   block count from the closed form, record its first block and advance. The
   pass ends with `D`.
4. **Size.** `2P + D` and the free reserve give the block count, or are
   checked against an exact size.
5. **Summary.** Fill `fsimg_plan_info_t`. The common loss policy counts the
   metadata the format cannot store.

Planning opens no source.

## Emission

Emission runs after the common writer has zeroed the volume, so every byte
it does not write is already zero, the default fill byte.

1. **Pairs**, in number order, by running the packer again over the
   directories. The entries of one pair are encoded into the commit buffer,
   reading the content of inline files from their sources; the tail and the
   CRC complete it. The buffer is written to the first block with revision
   1. The revision is then set to 2, the CRC computed again and the buffer
   written to the second block. `FF` fills the rest of each block from the
   transfer buffer. Encoding once means that each inline source is read
   once.
2. **Files**, in ID order. Write each block's pointers, then copy the
   content with one [placed copy](design-emission.md#placed-copy) whose
   callback yields one region per block: a pure function of the row and the
   index. With a fill byte of `FF`, write it to the rest of the last block.
3. **Free blocks**, which follow the files, only with a fill byte of `FF`.

The commit buffer holds the largest commit the packer can form, 318 KiB, or
one block when that is smaller. It is charged when emission starts.

The output is a function of the catalog and the settings. It does not depend
on source order, budgets, scratch placement, the clock or the locale: the
format stores no time and no identifier.

## Concurrency and failure

The driver starts no thread and shares no mutable state. The geometry and
the volume state are immutable after open: a later list walk gathers its own. The pair table, the window and
the search path are replaced by the operation that needs them, and a failed
operation leaves each valid or empty. Verification owns its streams and
releases them on every exit. A failed planning pass or emission step fails
the writer, and the output coordinator publishes nothing.

`prepare` reports a damaged pair under `FSIMG_OP_READER`, naming its two
blocks. Under salvage the directory is stepped over as the
[salvage design](design-salvage.md) states; a damaged pair on the list fails
at open, which salvage does not reach. That is a limitation: one destroyed
pair makes the volume unreadable to fsimg, as it does to the reference.
Diagnostics quote at most one bounded, escaped name.

## Resource bounds

| Operation | Memory | Scratch | I/O |
| --- | --- | --- | --- |
| Probe | None | None | The common prefix read |
| Open | The driver state, about 60 KiB | None | One revision and one log, read twice, per pair |
| Listing | Open's | The walker's directory stack; the claimed bitset | Each pair of each directory entered, once |
| Content | Open's | None | One pointer per block read in sequence, at most 48 per random read; data by common delivery |
| Verification | Open's, 25 expected addresses, one previous name, the sort's buffers | Claims, two pair streams | The list twice, each directory pair once, one pointer array per file block, payload once when requested |
| Planning | The array's cache; the sort's buffers | One row and one sorted child record per entry | None |
| Emission | The commit buffer, at most 318 KiB; the transfer buffer | None | Each pair block once, each file block's pointers once, payload once |

No bound depends on the volume's size, the block size, a file's size or a
directory's width.

## Failure classification

The driver reports the format design's
[classes](design-littlefs.md#failure-classification). `codec.c` and `log.c`
return a static phrase naming the field or rule; `log.c` adds the block and
the offset of the tag. Budget and I/O errors pass through unchanged.

| Writer condition | Status |
| --- | --- |
| A setting outside its rule, or one the format has no place for | `FSIMG_EINVAL` |
| A kind the format lacks; a file or name above its limit | `FSIMG_EUNSUPPORTED` |
| An exact size that does not hold the plan, naming the size that does; more blocks than an address can name | `FSIMG_ERANGE` |
| A source that changes between planning and emission | `FSIMG_ESOURCE_CHANGED` |
| The packer yielding another pair count at emission than at planning | `FSIMG_ESTATE` |

## Tests

The format design's
[acceptance matrix](design-littlefs.md#acceptance-and-independent-validation)
lists the witnesses and seeded failures. The pairs this design adds prove
each construction ran:

| Construction | Passes | Seeded failure |
| --- | --- | --- |
| Uncommitted bytes never reach the table | A torn last commit with well-formed tags is ignored | The same commit with its CRC made right: its entries appear |
| Block size does not size memory | A sparse volume of 1 GiB blocks opens under the minimum budget | |
| Moves are charged | A 1 MiB log of alternating creates and deletes at the end of the ids | The same log at id 0 under 1022 entries, with a budget that covers its tags alone: `FSIMG_ELIMIT` |
| Truncation never selects older state | A volume cut inside its last file's blocks opens and lists | A volume cut so that a pair keeps only its older block: `FSIMG_ECORRUPT`, "image is truncated" |
| The list bound replaces loop detection | A list of exactly `N / 2` pairs | A list whose last tail names its first pair: `FSIMG_ECORRUPT` |
| Claims before loads | Two directories, two pairs | A directory naming the root: refused with no read of the root's pair during the walk |
| Any kept block is a correct start | Random, backward and interleaved reads of two files equal a plain search | The path kept across a change of file: the comparison fails |
| One expected address per level | A file of 4096 blocks verifies | One pointer of each level changed in turn: each refused, naming the file block |
| Claims bound payload | | A thousand files naming one skip list: refused after at most one volume of payload |
| One packer | Emission's pair count equals the plan's at every block size | A packer stubbed to move one entry: `FSIMG_ESTATE` |
| Two revisions, one encoding | The two blocks of each pair differ only in revision and CRC, and either alone mounts | |
| Unfinished move | The hidden entry's neighbour stays listed; a pair recorded by an address since replaced still matches | |

| Program | Covers |
| --- | --- |
| `test/littlefs-gen.c`, `test/littlefs-gen.h` | An image generator written from the format design, sharing no code with the driver: arbitrary commit sequences, splices, attributes, tails, states, skip lists, and mutation with CRC repair |
| `test/littlefs.c` | Codecs; the scan's every ending; discovery; the replay rules; open; directories; content; every failure class |
| `test/littlefs-verify.c` | Every verification rule and incomplete reason, each on a volume that otherwise verifies |
| `test/littlefs-write.c` | Round trips; byte identity; the fill of every unwritten byte; every setting and refusal; sizing |
| `test/littlefs-faults.c` | Allocation, short read, scratch, write, flush, source change and cancellation at every step, each followed by a cleanup check |
| `test/littlefs-scale.c` | I/O calls, scratch and memory under the minimum budget: E7's fixtures from synthetic sources |
| `test/littlefs-integration.sh.in` | Producer and power-loss fixtures compared with the reference's listings; skipped explicitly when absent |
| `test/driver-contracts.c` | The `littlefs` reader and writer profiles of the [contract suite](design-driver-contract-tests.md) |
| `fuzz/littlefs.c` | Probe, open, listing, content and verification, with CRC repair, under finite limits |
| `tools/littlefs/` | The reference test program with its power-loss recorder, the structure dumper, and `qualify.rb`, which runs the qualification matrix |
