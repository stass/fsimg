# littlefs reader and writer

## Scope and evidence

`littlefs` denotes version 2 of the little filesystem, the power-loss
resilient format microcontrollers use on NOR flash, NAND flash and SD
cards. The reader opens one volume of disk version 2.0 or 2.1, including one a
power loss interrupted, and exposes its namespace and content. The
verifier checks the whole volume. The writer constructs a new volume from
the source catalog in one deterministic layout. fsimg never repairs a
volume or completes an interrupted operation.

Reader and writer are independently registered capabilities. The writer is
registered only after the reference implementation qualifies its output
([acceptance](#acceptance-and-independent-validation)).

The format's definition is the reference implementation, littlefs v2.11.3,
with its specification `SPEC.md` ([sources](#sources)). Both are read for
facts; no code is imported. The driver needs less than the reference does,
since it never modifies a volume, and the reference's lookups, which scan
a log backwards once per tag, would cost more than one bounded forward scan.

Evidence has three meanings here:

* **Established layout**: a position, constant or rule the reference source
  states, cited by the keys of the [sources](#sources) table.
* **Observation**: a measured property of a named image, recorded in the
  [research record](../docs/littlefs-research.md).
* **fsimg policy**: a deliberate validation, capability or construction
  rule. It can be stricter than the reference without redefining the format.

A value no observation has confirmed is marked **provisional** and names
the experiment that closes it and the rule that applies if the experiment
cannot answer. The [driver design](design-littlefs-driver.md) maps these
rules onto the modules, state and algorithms of `lib/formats/littlefs/`.

| Experiment | Establishes |
| --- | --- |
| E1 | Identity and producers: volumes from the reference, `mklittlefs` and `littlefs-python`, volumes with an expanded superblock and grown volumes; a version 1 volume |
| E2 | The metadata log: many commits, insertions and deletions, compaction, padding, attributes set and removed, at several program sizes |
| E3 | Content: inline files, and skip-list files on each side of every block boundary up to a block with many pointers |
| E4 | Interrupted states: the image after every program and erase of creation, removal, renaming, splitting and relocation, programs cut short in the middle, and dumps from devices that lost power |
| E5 | The first release that handles inline files larger than its cache |
| E6 | Writer output mounted, read, modified and remounted across block sizes, program sizes, cache sizes and releases, with a pair filled to the entry limit |
| E7 | Scale: files of `2^31 - 1` bytes, directories of 100000 entries, thousands of directories |

`mklittlefs`, `littlefs-python` and the FUSE driver all compile the
reference source, so they widen the range of configurations tested and are
not second opinions on a rule. The independent opinion is a structure
dumper written from this document.

## How littlefs works

* **Blocks.** The volume is an array of equal blocks, each normally one
  erase block of the medium. A block address is 32 bits.
* **Metadata pairs.** All metadata lives in pairs of blocks. Each block is
  a log: a revision count followed by commits, each sealed by a CRC. The
  block with the newer revision is current and the other is its
  predecessor. When a log is full, its live content is rewritten into the
  other block, whose revision then becomes the newer one. A power loss at
  any moment leaves one block whose last valid commit is the state.
* **Tags.** A commit is a sequence of tags with data. A tag names a type, a
  file id within the pair and a length. Later tags replace earlier ones.
* **Ids shift.** Ids number a pair's entries in name order. Creating an
  entry in the middle moves every later id up by one and deleting one moves
  them down, so an id has meaning only at one point of the log.
* **Directories** are chains of pairs. A directory's entry names its first
  pair; a pair's *hard tail* names the next pair of the same directory.
* **The list.** Tails also thread every pair of the volume into one list
  that starts at blocks 0 and 1: the last pair of one directory has a *soft
  tail* that names the first pair of some other directory. The reference
  uses the list to find state and allocated blocks without walking the tree.
* **Files** are inline, stored in a tag, or a skip list: a chain of blocks
  linked backwards from the last one, with extra pointers that make seeking
  logarithmic.
* **Global state.** Moving a file between pairs takes two commits. A small
  record, stored as the XOR of deltas spread over all pairs, says that a
  move is unfinished and which source entry must be treated as deleted.
* **No allocation map.** A block is free when nothing refers to it.

### Consequences for fsimg

* Reading one pair needs one forward scan and a table of its live entries,
  at most 1023, whatever the block size.
* The tree is enough to find every file, but not to know that one of them
  is the stale source of an unfinished move. Opening a volume therefore
  walks the list once to collect the global state.
* The block size is recorded only inside the log it is needed to bound, so
  finding it is a [step of its own](#block-size-discovery).
* Verification can derive which blocks are in use and prove no block has
  two owners. It cannot check a stored free map, because there is none.
* Nothing on the volume records the program, read or cache sizes of the
  device that uses it.

## Compatibility profiles

| Profile | Reader contract | Writer contract |
| --- | --- | --- |
| Disk version 2.0 | Everything described here | Emitted by default: one layout |
| Disk version 2.1 | As 2.0, with [forward CRCs](#the-commit-scan) | Emitted on request, in the 2.0 layout and without forward CRCs ([version](#version-and-the-unwritten-tail)) |
| Interrupted volumes | Read as the reference reads them, with an unfinished move's source hidden; reported; verification certifies none ([volume state](#volume-state)) | Never emitted |
| User attributes | Validated and marked as extra data; contents not interpreted | Never emitted |
| Later minor versions, other major versions | Recognized and refused, as the reference refuses them [LFS] | Never emitted |
| Version 1 | Recognized and refused by name ([identity](#identity)) | Never emitted |

A feature outside these profiles is refused with `FSIMG_EUNSUPPORTED`
naming it, never skipped or guessed.

## Shared owners and representation

The resource context owns memory, scratch, work and cancellation. Bounded
I/O owns volume-relative access. The common walker owns traversal, paths
and selection; common delivery owns content reads; the source catalog owns
input identities; the output coordinator owns publication. littlefs code
obtains neither host paths nor unbounded descriptors.

Stored integers are little-endian, except tags, which are big-endian. All
are decoded from bytes after their span is proved. Offsets and products use
checked `uint64_t` arithmetic. Block addresses, byte offsets in a block,
file block indexes and file offsets are kept apart; a block address becomes
a byte offset only through one checked multiplication by the block size.

`B` is the block size, `N` the block count and `ctz(n)` the number of
trailing zero bits of `n`, for `n > 0`.

## Identity and geometry

### Identity

The first tag of a superblock block is always the superblock's name tag, so
a block of the pair at blocks 0 and 1 normally holds [SPEC]:

| Offset | Bytes | Meaning |
| --- | --- | --- |
| 0 | any 4 | Revision count |
| 4 | `F0 0F FF F7` | Tag `0x0FF00008` XORed with `FFFFFFFF`: superblock name, id 0, length 8 |
| 8 | `6C 69 74 74 6C 65 66 73` | `littlefs` |

These twelve bytes at offset 4 are the **signature** the probe looks for.
The identity check is the name `littlefs`. The tag before it, and
everything else, is validation.

The probe claims a volume in one of four ways:

1. The signature is in block 0.
2. Bytes 4 to 15 of block 0 are the first bytes of the signature, possibly
   none, and then `FF`, bytes 510 and 511 are not the boot signature `55
   AA`, and for some `2^k` from 128 to 65536 the block there has the
   signature or the sealed hard tail of the third way. Rewriting the first
   pair erases one of its blocks first, and a power loss before the new
   commit is programmed leaves block 0 blank or cut inside its first bytes,
   and the volume whole in block 1 (observed). The boot signature marks a
   partitioned disk, whose boot code may begin with any bytes and whose
   littlefs partition may start at a power of two; such a disk is not a bare
   volume.
3. The first tag of block 0 is a hard tail and the first commit's CRC holds.
   The CRC makes this as strong as the name: it is the first pair of a volume
   whose superblock [was moved out of it](#superblock-chain-and-root).
4. The version 1 superblock: the entry type byte `2E` at offset 16 and
   `littlefs` at offset 40 [LFS]. The claim is `FSIMG_EUNSUPPORTED`,
   "littlefs version 1".

The probe prefix is 65600 bytes. The probe does not find a volume whose
block 0 is cut there and larger than 65536 bytes or of a size that is
not a power of two, whose block 0 was left half erased with other bytes
at 4 to 15, or whose moved-superblock tail was cut while it was
rewritten. The state lasts from a power loss to the device's next write
to the pair. Naming the format does not help, since its probe still
runs.

An [assumed identity](design-formats.md#format-descriptors-and-profiles)
(`--force`) runs no probe, so the discovery below also opens those of these
volumes whose block size is a power of two. It also accepts another 8-byte
name in the superblock entry, as firmware that renamed the format writes;
the commit CRC must still hold over it.

### Block size discovery

The superblock's configuration follows its name tag in the log but not
necessarily directly: after a rewrite, another entry's name tag can lie
between them (observed). No fixed offset holds the block size.

A block holds its first commit from offset 4, and the first commit of a
superblock block always holds the whole superblock entry, because a block's
first commit is always a complete rewrite [LFS]. Discovery therefore scans
that one commit under the [scan rules](#the-commit-scan) and takes the
block size from the configuration tag of id 0. A block **qualifies** when
its first tag is the superblock name tag, its name passes the identity
check, and its first commit's CRC holds.

1. When block 0 qualifies, scanned with the end of the volume as its bound,
   `B` is the size its commit records.
2. Otherwise, whatever block 0 holds, `B` is the smallest power of two, from
   128 to `2^30` and below the volume length, for which either holds:
   * the block at offset `B` qualifies, scanned with `B` as its bound, and
     records `B` itself;
   * with blocks of `B` bytes the first pair holds no entry and has a hard
     tail to a pair whose superblock entry records `B` itself.

   Each candidate reads blocks of its own size, which keeps the cost of all
   of them in proportion to the largest.
3. Otherwise the volume is `FSIMG_ECORRUPT`: "no valid superblock".

A volume of the second form whose block size is not a power of two is not
found. Every later scan is bounded by `B`. The commit used here is only a means to
`B`; every other value comes from the current state of the pair.

### The superblock

The superblock entry has id 0, type `0FF` and a 24-byte configuration,
stored as its inline content, tag `201` [SPEC]:

| Offset | Field | Rule |
| --- | --- | --- |
| 0 | Version | Major version 2 in the high half, minor version 0 or 1 in the low half; anything else is `FSIMG_EUNSUPPORTED` naming it |
| 4 | Block size | At least 128 [LFS], and equal to the discovered `B` |
| 8 | Block count `N` | From 2 to `FFFFFFFE` |
| 12 | Name maximum | At most 1022; 0 means 255 |
| 16 | File maximum | At most `2^31 - 1`; 0 means that value |
| 20 | Attribute maximum | At most 1022; 0 means that value |

A field outside its rule, or a configuration of another length, is
`FSIMG_ECORRUPT`. The volume is `N * B` bytes. A volume shorter than that is
[truncated](architecture.md#byte-and-object-boundaries); a longer one is
accepted, since images are padded to partition sizes, and the bytes beyond
belong to no block.

### Superblock chain and root

A volume starts with one pair at blocks 0 and 1 that is both superblock and
root directory. When that pair wears, the reference moves the root into a
new pair behind it: the old pair keeps only the superblock entry, with a
hard tail to the new pair, which holds a copy of the superblock entry
followed by the root's files. This can repeat [LFS].

Releases 2.0.0 to 2.5.1 move the superblock entry along with the root
instead, once the first pair has been rewritten `block_cycles` times, 500 by
default. The pair at blocks 0 and 1 then holds a hard tail and no entry, and
its older block keeps the signature only until its own next rewrite
(observed). Those releases and v2.11.3 mount such a volume, since they look
for the superblock along the list.

The **chain** is the run of pairs from the start of the list that hold a
superblock entry, preceded or not by a first pair that holds no entry and has
a hard tail. The last of them is the root's first pair. Rules:

* Each pair of the chain has its superblock entry at id 0, except such a
  first pair.
* Each pair of the chain before the last holds no other entry and has a
  hard tail.
* Every configuration of the chain agrees on the major version and the
  block size. The other values are taken from the root's copy, the one the
  reference rewrites when it upgrades or grows a volume [LFS]. The reference
  also refuses a copy whose maximum is above an earlier one's, a check of its
  own compiled limits that fsimg does not repeat.
* `N` is therefore known only at the end of the chain, and an earlier copy
  may hold a smaller one while its tail leads into the space growth added.
  Until the list has been walked, addresses are bounded by the blocks the
  input holds; then every address on the list must be below `N`. The
  reference compares the first copy's `N` with the device instead and refuses
  such a volume (observed); reading it is fsimg policy.
* A superblock entry anywhere else is `FSIMG_ECORRUPT`.

## Metadata pairs

### Choosing a block

A pair is two different block addresses below `N`, and the same two
addresses in either order name the same pair. Addresses out of range, or
equal, are `FSIMG_ECORRUPT`. The
revision `r1` is newer than `r0` when the 32-bit difference `r1 - r0` is
from 1 to `2^31 - 1`; the count wraps [SPEC].

The block with the newer revision is current when it has a valid commit.
Otherwise the other block is current when it has one, and the pair is
[torn](#volume-state). When neither revision is newer, because they are
equal or differ by exactly `2^31`, the first address as recorded counts as
the newer, which is the block the reference takes [LFS], and the pair is
torn. No healthy device leaves that state. A pair without a valid commit in
either block is `FSIMG_ECORRUPT`.

### Tags

A tag is 32 bits, stored big-endian and XORed with the tag before it in the
block. The tag before the first is `FFFFFFFF` [SPEC].

| Bits | Field |
| --- | --- |
| 31 | Valid when 0 |
| 30 to 20 | Type |
| 19 to 10 | Id; `3FF` for a tag that belongs to no entry |
| 9 to 0 | Data length in bytes; `3FF` marks a removal and has no data |

| Type | Name | Data | Rule |
| --- | --- | --- | --- |
| `001` | Regular file name | The name | [Entries](#entries) |
| `002` | Directory name | The name | [Entries](#entries) |
| `0FF` | Superblock name | `littlefs` | [Superblock](#the-superblock) |
| `200` | Directory | Two block addresses | [Entries](#entries) |
| `201` | Inline content | The bytes | [Content](#content) |
| `202` | Skip list | Last block, size | [Content](#content) |
| `300` to `3FF` | User attribute; the low byte is its kind | Up to 1022 bytes | Marks the entry; length `3FF` removes it |
| `401` | Create | None | Inserts an entry at the id |
| `4FF` | Delete | None | Removes the entry at the id |
| `500`, `501` | Commit CRC | CRC, then padding | Ends a commit |
| `5FF` | Forward CRC | Length, CRC | [Scan](#the-commit-scan) |
| `600` | Soft tail | Two block addresses | Next pair of the list |
| `601` | Hard tail | Two block addresses | Next pair of the directory and of the list |
| `7FF` | Global state delta | 12 bytes | [Volume state](#volume-state) |

Any other type inside a valid commit is `FSIMG_EUNSUPPORTED` naming the
type. A data length other than the stated one is `FSIMG_ECORRUPT`; only an
attribute may have length `3FF`. A commit CRC's length is from 4 to 1022; any
other makes the commit invalid. The reference reads every type from `500` to
`57F` as a commit CRC and writes only these two; accepting the two is fsimg
policy.

### The commit scan

CRCs use the polynomial `04C11DB7`, reflected, with an initial value of
`FFFFFFFF` and no final inversion [LFSU]. That is the complement of zlib's
`crc32()` over the same bytes.

The CRC covers bytes as they are stored: a tag enters it as its four stored
bytes, before the XOR is undone.

Scanning a block from offset 4, with a running CRC that starts over the four
stored bytes of the revision count:

1. When fewer than 4 bytes remain, or the next tag, its XOR undone, has bit
   31 set, the commits end here.
2. When the tag's data would pass the end of the block, the commits end
   here.
3. For a commit CRC, extend the running CRC over the tag's stored bytes and
   compare it with the first 4 data bytes. On a difference the commits end
   here. Otherwise the commit is valid. The rest of the data is padding: no
   CRC covers it and it is never interpreted. The next tag is XORed with
   this one after bit 31 is flipped when the type's lowest bit is 1, and the
   running CRC restarts empty.
4. For any other tag, extend the running CRC over the tag's stored bytes and
   its data.

The block's state is the effect of its valid commits. Tags after the last
valid commit have no effect.

The scan is **finished** when it ended by rule 1 directly after a valid
commit, or when that commit has no forward CRC and every byte after it holds
one value, and **torn** in every other case. The second form is release 2.0.0,
whose padding length overflows its field when the program size is above 1022
bytes, so erased bytes in the middle of the padding read as a tag (observed). A cut commit usually leaves some
whole tags followed by erased bytes, which end the scan by rule 1 as well,
so the rule alone proves nothing: what matters is that no tag was read after
the last valid CRC.

A forward CRC in the last valid commit records a length and the CRC, from
the initial value, of that many bytes from the commit's end, its padding
included in the commit, as they were when it was written. When those bytes no
longer match, or would pass the block's end, the scan is torn.

### The unwritten tail

Bit 31 of the next tag is one bit, and on a version 2.0 volume, or after a
commit without a forward CRC, nothing else says that no commit follows. For
such a commit verification requires every byte from its end to the block's
end to have one value, as erased storage has; otherwise the pair is
reported torn. This holds for every pair on the list and in the tree, the
superblock chain included. Reading does not make this check, which would
read every block whole.

Provisional, E4: on media that are never erased, such as SD cards, the tail
holds what the block held before, so healthy 2.0 volumes from them verify
as incomplete. If E4 finds no image from such a device, the rule stands.

### Entries

Applying the valid commits' tags in order to an empty sequence of entries
gives the pair's entries:

* `401` at id `i` inserts an empty entry at position `i`, which must not
  exceed the count. `4FF` at `i` removes the entry at `i`, which must exist.
* A name at id `i` sets the entry's type and name. When `i` is at or past
  the count, the sequence is first extended to `i + 1` with empty entries:
  a rewritten log has no `401` tags and can name a higher id before a lower
  one (observed).
* A structure or an attribute applies to an existing entry. A later
  structure replaces an earlier one of any type.
* The id of a tail, a state delta, a forward CRC or a commit CRC has no
  meaning and is not checked.
* A tail replaces any earlier tail. Global state deltas do not accumulate
  within a pair: the last one stands [LFS].

A violation is `FSIMG_ECORRUPT`. So is an entry count above 1023, and, once
all commits are applied:

* an entry without a name or without a structure;
* a directory whose structure is not `200`, or a file whose structure is;
* a name of length 0, longer than the name maximum, holding NUL or `/`, or
  equal to `.` or `..`, which the reference resolves and never stores, the
  superblock entry's fixed name excepted;
* a file of either structure whose size is above the volume's file maximum,
  or a skip list that needs more blocks than `N`.

An entry type other than the three above is `FSIMG_EUNSUPPORTED`.

An absent tail, or one with `FFFFFFFF` as either address, ends the list
[LFS].

## Directories

A directory is the entries of its first pair followed by those of each pair
its hard tails reach. A soft tail or no tail ends it. The root's superblock
entry is not listed.

Names are ordered by unsigned bytes, strictly increasing through the whole
directory, and a name that is a proper prefix of another comes **after** it:
`ab` precedes `a` [LFS] (observed). This is the order of the names with a
terminator above every byte value, not the usual string order. The reference
stops looking in a pair at the first name past the one it wants, so a volume
in another order has files a device cannot open (observed).
Reading does not depend on the order and reports a repeated name through
the [common namespace rule](design-directories.md#namespace); verification
requires the order.

Names are bytes with no declared encoding. The driver declares the portable
name profile, so a name that is not strict UTF-8, or holds a control byte or
`7F`, is [omitted](design-directories.md#omitted-names) and counted. Comparison is
exact.

A pair belongs to one directory. Every pair the walk enters claims both of
its blocks, and a block claimed twice is `FSIMG_ECORRUPT`, which refuses
every cycle through hard tails or directory entries.

## Content

**Inline** content is the data of the entry's `201` tag, at most 1022
bytes. It is an ordinary run of volume bytes and needs no alignment.

**Skip-list** content of size `S > 0` occupies file blocks `0` to `n`. File
block 0 holds `B` bytes of data. File block `k > 0` starts with
`ctz(k) + 1` pointers of 4 bytes, pointer `x` naming file block `k - 2^x`,
and holds data in its remaining `B - 4 * (ctz(k) + 1)` bytes. The entry
names file block `n`.

The file block holding offset `o` has a closed form [LFS]. With
`b = B - 8`, `i = o / b` and `popcount` the number of one bits:

* when `i = 0`, it is block 0 at byte `o`;
* otherwise it is block `k = (o - 4 * (popcount(i - 1) + 2)) / b` at byte
  `o - b * k - 4 * popcount(k)`, which counts the block's own pointers.

Divisions round down. The last block is the one holding offset `S - 1`.

To reach block `t` from a known block `c > t`, follow pointer
`x = min(ctz(c), floor(log2(c - t)))` and repeat. A file has fewer than
`2^25` blocks, since `B >= 128` and sizes stay below `2^31`, so a block has
at most 25 pointers, which fit in it, and a search follows at most 48:
steps grow while the trailing zeros of `c` allow and then shrink towards
`t`.

Rules:

* A skip list of size 0 has no blocks, and its address is not examined.
* Every address followed is below `N`. Blocks 0 and 1 are never file data.
* Bytes after the last data byte of the last block are never exposed.

Files have no holes: a range of zeros is stored.

## Volume state

The global state is the XOR of the deltas of every pair on the list, 12
bytes: a little-endian word and a pair [LFS].

| Bits of the word | Meaning |
| --- | --- |
| 31 | The list and the tree may disagree |
| 30 to 20 | `000`: no move. `4FF`: a move is unfinished. Any other value is `FSIMG_ECORRUPT` |
| 19 to 10 | The id of the move's source |
| 9 to 0 | Zero on the volume |

Without a move the pair has no meaning.

A volume is **interrupted** when any of these holds:

* **Unfinished move.** The entry at that id of that pair, both taken from
  the pair's current state, exists twice. The reader leaves that entry out,
  subtree included. The destination shows the file. The pair is the one
  that shares either block with the recorded addresses: relocating a pair
  replaces one of its blocks, and blocks have one owner, so one shared
  block identifies it [LFS].
* **List not in step.** Bit 31 is set. The list may hold a directory that
  was removed, or an old address of a pair that was moved. The tree is
  right, and only the tree is read.
* **Torn pair.** Neither revision is newer, the block with the newer one has
  no valid commit, or the current block's scan is torn.

An interrupted volume opens, lists and extracts. `info` reports it as not
clean and names the reasons open found; the [unwritten
tail](#the-unwritten-tail) is checked by verification alone. Verification
runs every rule that still has meaning and then reports itself incomplete,
as for [unclean UFS](design-ufs.md#volume-state).

A torn pair is reported because the volume cannot tell a commit a power loss
cut short from a commit that was complete and has since been damaged. In the
second case the scan stops early and an older state of the directory appears
with nothing else to show it. The reference accepts both silently.
Provisional, E4: how many pairs of a healthy device's image are torn from
old power losses. If they are common, or E4 finds no device images, the rule
stands.

**What verification cannot see.** Damage to the revision count of a pair's
current block can make its predecessor look newer, and the directory then
reverts to that older state without being torn. The volume holds no evidence
of it: a new pair's second block legitimately holds whatever used the block
before. A completed verification therefore says that the state littlefs
would mount is sound, not that it is the last one written. The manual page
says so.

While a move is unfinished, the reference's directory listing also leaves
out the entry after the source, until its next write finishes the move
(observed). fsimg lists that entry.

## Verification

Verification reads every pair on the list and in the tree, and every file
block's pointers. Rules beyond those reading applies:

* **Ownership.** Each block is claimed by at most one owner: a pair of the
  chain, a pair of a directory, or a file. The claims never exceed `N`.
* **List and tree.** With bit 31 clear, the set of pairs on the list equals
  the set of pairs in the chain and the tree, and no pair is listed twice.
* **Order.** Names increase strictly through each directory.
* **Pointers.** Pointer `x` of file block `k` names the block that the walk
  reaches as `k - 2^x`, for every pointer of every block.
* **Sizes.** Every attribute in a valid commit is within the volume's
  attribute maximum. Reading does not check this, since it delivers none.
* **State.** With bit 31 clear, an unfinished move names an entry that
  exists and is not the superblock's. The low ten bits of the state word are zero.

The predecessor block of each pair is not judged: it legitimately holds an
older state, or the remains of whatever used the block before. Padding and
free blocks are not judged either.

Verification that finds nothing wrong is incomplete, naming the first
reason, on an interrupted volume. With bit 31 set the list and tree
comparison is not made; every other rule is.

Because each file's blocks are claimed before its content is read, the
payload read is at most the volume's size, however many files name the same
blocks; the overlap itself is then refused.

## Failure classification

| Condition | Status |
| --- | --- |
| No signature in the places the probe looks | `FSIMG_EFORMAT` |
| Version 1; another major version or a later minor version; an unknown tag or entry type in a valid commit | `FSIMG_EUNSUPPORTED`, naming it |
| No valid superblock; a superblock field outside its rule; copies that disagree; a pair with no valid commit; an address out of range; a tag, entry, name or size that breaks its rule; a block claimed twice; a list longer than half the blocks present; a referenced block past the end of a truncated volume; in verification, any broken [verification rule](#verification) | `FSIMG_ECORRUPT` |
| Verification that found nothing on an interrupted volume | `FSIMG_EUNSUPPORTED`, naming the first reason, after every rule has run |
| Writing: a file above `2^31 - 1` bytes, a name above 255 bytes, a kind the format lacks | `FSIMG_EUNSUPPORTED`, naming the entry |
| Writing: an exact size that does not hold the plan, or more than `FFFFFFFE` blocks | `FSIMG_ERANGE` |
| Writing: a setting outside its rule | `FSIMG_EINVAL` |
| Memory, scratch, work or time exhausted; an I/O failure | That error, never `FSIMG_ECORRUPT` |

## Reader profile

| Common field | Source |
| --- | --- |
| Kind | Regular file or directory |
| Size | The inline length or the skip list's size; zero for directories |
| Times, owner, mode, attributes | Absent: the format stores none |
| `FSIMG_META_EXTRA_DATA` | Entries with at least one user attribute |

User attributes have no standard meaning [SPEC]. Some firmware keeps a
modification time in one, under a kind and an encoding of its own choosing;
fsimg does not guess at it. An attribute set on the root directory is stored
on the superblock entry, which is no listed entry, and is not reported.

Volume information reports the disk version, block size, block count, the
three maxima, the number of pairs, the length of the superblock chain, and
the clean flag with the reasons behind it. Free space is reported only
after a completed verification, which is what derives it.

## Writer profile

The writer emits regular files and directories. Symbolic links, FIFOs,
devices and sockets are refused by the common capability check. Hard links
become independent files under the [sources design](design-sources.md).
Every metadata field is a counted loss under the
[loss policy](design-metadata-loss.md).

### Layout

**Central construction.** With `P` pairs in all, pair `k` occupies blocks
`2k` and `2k + 1`, and the list visits the pairs in that order. File data
follows from block `2P`, each file one contiguous run, in catalog order.
Every address in the volume is then arithmetic on `k` or on a file's first
block, so the plan records two numbers per entry and no address of any
other block.

* Pairs are numbered directory by directory: the root first, then every
  directory in catalog order, each directory's pairs consecutive.
* The tail of pair `k` is pair `k + 1`: hard when both belong to one
  directory, soft otherwise. The last pair has no tail.
* A file of `m` blocks starting at block `a` has file block `j` at `a + j`,
  so pointer `x` of file block `j` is `a + j - 2^x` and the entry names
  block `a + m - 1`.
* Free blocks, and the bytes after a file's last byte in its last block,
  hold the fill byte. littlefs erases a block before it programs it, so their
  content has no meaning. Zeros, the default, keep the output file sparse;
  `FF`, the erased state of flash, lets a programmer skip those pages.

### Directory pairs

A directory's children, in [littlefs's name order](#directories), fill its
pairs in turn. Entry `e`
takes `s(e) = 4 + name length + 4 + data length` bytes, where the data is 8
bytes for a directory or a skip list and the content for an inline file. The
root's superblock entry takes 40 and counts as an entry. A pair takes the
next entry when both hold:

* the pair has fewer than 253 entries;
* `24` plus the sizes of its entries, the new one included, is at most
  `B / 2`. The 24 bytes are the revision, a tail and the CRC.

A pair always takes its first entry, so an entry larger than half a block
gets a pair of its own. Every entry fits a block with the 40 bytes the
reference reserves when it rewrites a pair [LFS]: the smallest block the
writer accepts is 512 bytes, and the largest entry there, a 255-byte name
with 64 bytes of inline content, takes 327.

The half-block limit is the reference's own split rule [LFS]: a pair filled
further would be split by the device's first write to it. The entry limit
protects old devices. Releases 2.0.0 to 2.4.0 append to a pair without
erasing, whatever follows its last commit, once an insertion brings it to
255 entries [LFS]. In a pair written with 254 entries the first new file
does that, and is lost although every call succeeds (observed). From 253
entries the device's own rewrite comes first.

### Commits

Each block of a pair holds one commit:

1. The revision count, 1 in the first block and 2 in the second.
2. In the root's first pair, the superblock name and configuration.
3. For each entry in id order, its name tag, then its structure tag.
4. The tail, unless this is the last pair.
5. A commit CRC of type `500` with exactly 4 bytes of data.

The rest of the block is `FF`. There are no create tags, no global state
and no forward CRC.

Both blocks hold the same content, which is one rule for every pair and
leaves each directory a complete second copy. The reference does the same
for the first pair when it formats a volume [LFS].

### Version and the unwritten tail

The writer emits disk version 2.0 by default. Every release mounts it, and
releases that know 2.1 upgrade it on their first write [LFS] (observed).

`littlefs_minor_version` 1 emits disk version 2.1, for a device or tool that
expects it. Releases that know only 2.0 refuse such a volume. It differs
from the 2.0 volume of the same tree only in the version field and the CRCs
of the pair that holds it: a forward CRC is optional in a commit, and the
reference itself leaves it out when no program fits after the commit [LFS].

The `FF` tail serves releases that know only 2.0. They append a commit
without erasing when the bytes after the last one read as an
unwritten tag and the last commit ends on their program boundary. The tail
must then really be in the erased state, which `FF` is on the media
littlefs targets. A 2.1 volume keeps the same tail, so that there is one
layout.

Later releases require a forward CRC before they append; finding none, they
rewrite the pair into its other block. A forward CRC would save that one
erase per directory, but it is used only when the commit ends on a program
boundary, and proves the next program's bytes erased only when it covers the
device's program size, which the writer does not know. No volume carries
one, at either version.

### Superblock values

Version `00020000`, or `00020001` for 2.1, the block size, the block count,
a name maximum of 255, a file maximum of `2^31 - 1` and an attribute maximum
of 1022: the reference's defaults. A device built with a smaller limit
refuses to mount a volume that declares a larger one [LFS]; the manual page
says so.

### Settings and sizing

| Setting | Rule |
| --- | --- |
| `allocation_unit_bytes` | The block size: 0, or a power of two from 512 to 4194304; 0 selects 4096. It must be the block size the device is configured with |
| `littlefs_inline_bytes` | The largest file stored inline: from 0 to the smaller of 1022 and `B / 8`, the largest a device itself would write [LFS]; 0, the default, stores every nonempty file in blocks |
| `littlefs_minor_version` | 0, the default, for disk version 2.0, or 1 for 2.1 |
| `littlefs_fill_byte` | 0, the default, or `FF`: the value of every unused byte ([layout](#layout)) |
| `volume_bytes` | 0, or a multiple of the block size that holds the plan |
| `min_free_bytes` | Free blocks beyond the plan, rounded up to a block |
| `sector_bytes` | 0 or the block size, the unit a volume that fills a partition is rounded to |
| `label`, `volume_uuid`, inode capacity | The format has none: a value is refused by the common checks |

An empty file is always stored inline, as the reference stores it.

The volume needs `2P + D + ceil(min_free_bytes / B)` blocks, `D` being the
sum of the files' blocks, and automatic sizing takes exactly that. `P` and
`D` depend on the catalog, the block size and the inline limit, so one pass
over the catalog sizes the volume. The block size belongs to the device, so
minimization does not search it and returns the default volume. A device
compares the block count with its configuration, so a volume for a device
is normally given its partition's exact size; the manual page says so, and
that a volume with no free block cannot take new files.

**Inline default.** Storing small files inline saves a block each, 4096
bytes at the default size. The default is off because releases 2.0.0 to
2.0.4 crash on an inline file larger than the device's cache (observed), and
the volume cannot record the cache size. Releases from 2.0.5 on read and
append to such files correctly (observed). The manual page says that
`inline=` must not exceed the cache of a device with an older release.

[Fixed placement](design-placement.md) is not offered: a skip-list file has
pointers inside its blocks and is never one run of its own bytes.

## Entries for the common designs

The common documents carry one row or sentence each for littlefs, added
with the capability they describe.

| Document | Entry |
| --- | --- |
| [Formats](design-formats.md) | Public name `littlefs`, one descriptor, a 65600-byte probe prefix, the [identity](#identity) above |
| [Layers](design-layers.md) | Slot 1 name `littlefs`. No partition type: no registered GPT type or MBR byte denotes littlefs, so a scheme needs an explicit `type=`, as for QNX4 |
| [Directories](design-directories.md#omitted-names) | Declares the portable name profile |
| [Settings](design-settings.md) | `littlefs_inline_bytes`, key `inline`, `littlefs_minor_version`, key `version`, and `littlefs_fill_byte`, key `fill`, littlefs only; `cluster=` is the block size |
| [Sizing](design-sizing.md) | Nothing searched: the volume is exactly its plan and the block size is the device's |
| [Metadata loss](design-metadata-loss.md) | Stores no time; every metadata field is a loss |
| [Placement](design-placement.md) | Not supported |

## Resource requirements

* A pair's state takes a table of 1023 entries of fixed size and one read
  window. Neither grows with the block size, the volume or a directory.
* Opening reads the current block of every pair on the list and the other
  block's revision, at most `N / 2` pairs, and holds one pair at a time.
* Listing holds one pair and the walker's stack. Reading a file holds one
  search path of at most 49 block addresses.
* Verification adds one address per pointer level, at most 25, and sorted
  streams in scratch storage: one claim per pair and one per coalesced run
  of file blocks, and two records per pair.
* The writer keeps one fixed-size row per catalog entry in scratch and
  holds one encoded commit, bounded by 253 entries of a 255-byte name and
  1022 inline bytes each, 318 KiB whatever the block size.
* Work is charged per tag scanned, per id an insertion or deletion moves,
  per pointer followed and per content batch.

## Acceptance and independent validation

Each family pairs witnesses that must pass with seeded failures that must
be refused with the stated class. A seeded failure is a valid witness with
one thing changed and the commit CRCs recomputed, so the refusal comes from
the rule under test.

| Family | Valid witnesses | Seeded failures |
| --- | --- | --- |
| Identity | A volume of each block size from 128 to 131072; block 0 blank, and cut after each byte of its first 16, with the volume in block 1; under an assumed identity, another 8-byte name; a volume inside GPT with an explicit type and inside a compressed layer | No signature; each signature byte changed; a partitioned disk whose littlefs partition starts at 4096 or 65536, with boot code of zeros and of `FF`, which must not be claimed as a bare volume; version 1 |
| Block size | A superblock whose configuration follows another entry's name tag; block 0 torn inside its first commit | Block 1 recording another size than its own offset; a size of 0, 64 and one above the volume |
| Superblock | Disk versions 2.0 and 2.1; a chain of one and of three pairs; a first pair with only a hard tail, with either block current and with one still holding the signature; zero maxima; a name maximum of 1; a grown volume whose root lies past the first copy's count; a volume padded past `N * B` | Versions 1.7, 2.2 and 3.0; each field outside its rule; a chain pair with a file; copies with different block sizes; a superblock entry in a directory; a volume cut short; an inline file above the file maximum |
| Pair choice | Each block current; revisions `FFFFFFFF` and 0; the newer block torn, blank or random; equal revisions and a difference of `2^31` with different content, which read as the first address and verify as incomplete | Both blocks without a valid commit; a pair naming one block twice; an address at `N` |
| Commit scan | Padding of 0 bytes to 1018; a log that ends exactly at the block's end; commits of both CRC types; a forward CRC that holds; a checksum taken from a reference volume | A CRC off by one bit in the only commit; a tag whose data passes the block; an unknown tag type; a data length off by one for each type |
| Entries | Inserting and deleting at the first, middle and last id; names in descending id order; 1023 entries; an attribute set, replaced and removed | A create past the count; a delete at the count; a structure before its name; an entry with no structure; a directory with file content; an empty name; names with NUL and `/`; `.` and `..` |
| Directories | 1- and 255-byte names; names each a prefix of the next, over several pairs; 100000 entries over many pairs; deep trees; an empty directory; names outside UTF-8, omitted and counted | A repeated name; a directory naming its ancestor; two entries naming one directory; a hard tail back into its own directory |
| Content | Inline files of 0, 1 and 1022 bytes; skip lists of 1 byte, and one byte each side of the capacity of 1, 2, 3, 4, 5, 8, 9, 16 and 17 blocks; random reads against sequential ones | An address at `N` and at 0; a size above the maximum; a wrong pointer at each level, which verification refuses |
| Volume state | Every image of E4, each listing what the reference lists after its next write | A move naming a missing entry; an unknown move type; a list that loops |
| Verification | Every clean image completes; every interrupted one is incomplete naming its reason | Two files sharing a block; a file in a pair's block; a directory missing from the list; a list pair missing from the tree; names out of order; a file whose blocks exceed the volume |
| Torn commits | A log of three commits, on versions 2.0 and 2.1 | Each read as the state before the damage, with verification incomplete naming the pair: a data bit of the second commit flipped; bit 31 of the last commit's first tag flipped; the last commit cut after each whole tag, with `FF` after it; whole tags running to the block's end with no CRC. The bit 31 case is repeated in a pair of the superblock chain before the root |
| Writer | Empty, small, deep, wide and large trees at every block size, several inline limits, both disk versions and both fill bytes; names each a prefix of the next, over several pairs, every one of which the reference opens by name; byte identity across source order, budget and scratch; every unwritten byte of a pair `FF` and every unused byte the fill byte | Every setting out of range; a name of 256 bytes; a file one byte too large; a size one block too small, naming the size that fits; a source changed between planning and emission |

Oracles, in order of authority:

1. The reference at v2.11.3, built as a test program over a memory block
   device: it mounts each volume, lists it and hashes every file, and for
   writer output then appends, creates, renames, removes, remounts and
   lists again. The device refuses to program bytes that are not erased,
   which catches an unsafe tail.
2. Releases 2.0.0, 2.4.0 and 2.5.1, which write disk version 2.0 and differ
   from later ones in when they append, with the same cycle on writer
   output. The volumes include a directory that fills a pair to the entry
   limit, at a block size of 16384 or more, and a file is created in it.
3. The project's own structure dumper, written from this document and
   sharing no code with the driver.

The writer is registered only after every release of oracles 1 and 2 passes
on every block size, on each disk version the release knows, on at least two
program and cache configurations each, none with a cache smaller than the
inline limit. Self round trips are necessary and never sufficient.

## Sources

| Key | Source | Standing |
| --- | --- | --- |
| SPEC | `SPEC.md` of littlefs v2.11.3, commit `6cb4e86540eca0d9ba62500a298385c9d863c8be` | BSD-3-Clause; read for facts, nothing copied |
| LFS | `lfs.c`, `lfs.h` of the same commit | BSD-3-Clause; read for facts, nothing imported |
| LFSU | `lfs_util.c` of the same commit | BSD-3-Clause; the CRC definition |
