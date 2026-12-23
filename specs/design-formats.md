# Filesystem format contracts

## Format descriptors and profiles

A format descriptor is the only place that holds a format's identity:

* It names its public format or formats, its probe, independently optional
  reader and writer operations, and one capability record per public name:
  profile, entry kinds, metadata fields, geometry masks, and format and
  supported limits, including the name, label and symbolic-link target
  limits the [metadata design](design-metadata.md#capability-records)
  states.
* Capability reporting copies those records. Common lifecycle and reporting
  code never branches on a format name or variant.
* A reader's driver state is one private pointer that the descriptor's
  operations construct and destroy. Common structures name no concrete driver
  type.
* Registration is a static list. Adding a driver adds a descriptor and nothing
  in common code. This is not a plugin ABI.
* The CLI and the public header reach a capability only through a registered
  descriptor. A writer awaiting native qualification lives in a second
  descriptor that the registry does not list: the format list, detection and
  writer construction by name never see it, and tests and qualification
  tools construct writers from it through the internal
  `fsimg_writer_new_variant()`. Registering the writer
  moves its operations and write masks into the registered descriptor and
  removes the second one.
* A public name writes exactly when its descriptor has a writer and its
  record states write geometry. A variant the writer does not write, such
  as `ufs1`, states none: the registry reports it without the write
  capability, and writer construction refuses it with `FSIMG_EUNSUPPORTED`.

Shared helpers handle bounded I/O, endian conversion, UTF validation,
resources, and [emission](design-emission.md); a driver does not acquire host
descriptors or allocate outside its context.

The public names are `fat12`, `fat16`, `fat32`, `exfat`, `qnx6`, `qnx4`,
`ifs`, `hfsplus`, `hfsx`, `apfs`, `erofs`, `udf`, `iso9660`, `ufs1`,
`ufs2` and `littlefs`. FAT12,
FAT16, and FAT32 share one descriptor and driver; opening selects the variant
from the validated cluster count. HFS Plus and HFSX share one descriptor
likewise, and the volume signature selects the variant; so do UFS1 and
UFS2, selected by the superblock magic. Detection follows one bounded probe contract:

* A probe inspects at most a descriptor-declared prefix, which common code
  reads once through the reader's session and cuts to the volume length. The
  probe is a pure function of those bytes and the volume length: it performs
  no I/O, never opens the volume, and allocates no driver state.
* A probe first tests its identity signature: fixed bytes, at fixed offsets
  or at offsets its own header fields give, that no other registered format
  can legitimately carry there. exFAT's is its
  jump and `EXFAT` name with a zero legacy BPB. FAT's is a legal fixed BPB
  without the exFAT signature, vouched for either by the PC boot signature
  (an x86 jump and `0x55AA`) or by a first FAT that begins, after the
  reserved sectors and inside the probe prefix, with the BPB media byte and
  two bytes of ones, so other boot records that carry a BPB,
  such as NTFS, are not FAT claims
  ([FAT reader](design-fat-reader.md#identification-and-geometry)). Only after that
  signature matches can the probe claim the image, as a match, recognized but
  unsupported, or corrupt. Without the signature it returns no claim
  (`FSIMG_EFORMAT`).
* Automatic detection runs every probe. An I/O error or cancellation propagates
  immediately. Exactly one claim decides: a match opens that driver, while an
  unsupported or corrupt claim is reported as such. Several claims are
  ambiguous and require a forced format. No claim is an unrecognized image,
  `FSIMG_EFORMAT`.
* A forced format runs only that descriptor's probe and open, with full
  validation; an absent signature is `FSIMG_EFORMAT`. Forcing selects a
  decoder; it never falls back to another decoder after a failure. A
  recognized format without a reader is `FSIMG_EUNSUPPORTED`.
* Every format's checks divide into **identity** and **validation**.
  Identity is the evidence that the bytes are this format and not another:
  magic numbers, signatures, OEM names, boot signatures and the reserved
  values a formatter writes only to be recognized. Validation is everything
  that keeps decoding untrusted bytes safe and meaningful: the version and
  layout constants that decide how bytes are decoded, geometry, bounds,
  checksums, allocation chains, directories and names. Each format's
  section below names its identity checks; every other check is validation.
* Probes are pure identity tests, the same whoever asks, so detection never
  sees an assumed identity. With an assumed identity (`--force`,
  `FSIMG_READ_ASSUME_IDENTITY`) the caller vouches that the input is a volume
  of the format it forces, which the flag requires, and no probe runs: open
  skips that format's identity checks, so a damaged magic or a formatter that
  never wrote one does not block reading, and runs every validation check,
  which includes all a probe makes, at any input length. Forcing never
  disables validation. Each identity check that failed is recorded when the
  volume opens, and full verification of such a volume fails with
  `FSIMG_ECORRUPT` before any other work, naming the first check that was
  assumed: an assumed identity is never certified. Listing, reading and
  extraction proceed. A volume whose identity checks all pass reads and
  verifies exactly as without the flag.
* Recognition establishes neither supported reading, nor writing, nor complete
  validation. Those depend on the opened driver's checks and capabilities.

The default writer profile emphasizes interoperability: a 512-byte sector
default, documented legal alternative sector sizes, conservative FAT allocation
units, and explicit limits. All accepted geometry combinations are listed in
the driver's capability table and independently tested. Larger exFAT allocation
units are streamed in pieces; their size never dictates a payload-buffer size.
Format-theoretical limits and fsimg's supported profile are reported separately.

Every generated image has an entry in a fixture manifest recording format,
geometry, feature profile, source provenance, creation command, and independent
validator results. Imported fixtures and generated Unicode/codepage tables have
license/provenance records. External format tools are validation dependencies,
not code-vendoring authorization or runtime dependencies.

## FAT12, FAT16, and FAT32

Use Microsoft's FAT specification as the on-disk reference, including its
cluster-count classification rather than the volume label: fewer than 4,085
data clusters is FAT12; fewer than 65,525 is FAT16; otherwise the supported
FAT32 range applies. A regular file's size field is 32 bits, so sizes above
`UINT32_MAX` are rejected. These rules and the layout details are in the
[Microsoft FAT specification](https://www.scs.stanford.edu/~zyedidia/docs/_other/fat.pdf)
(Microsoft-authored document, hosted by Stanford).

The reader validates boot geometry, table extents, usable/reserved cluster
values, directory records, long-name sequences, and every followed chain.
FAT12 entries crossing a cache-page boundary are decoded without unaligned
loads. FAT32 uses the relevant bits and declared active/mirrored table policy;
it does not silently choose an arbitrary table when copies disagree.
Full verification checks copy consistency and allocation ownership according
to the declared policy; normal reads report their narrower scope.

FAT's identity checks are the voucher for the BPB, the PC boot signature
or the first FAT's echo of the media byte, and the two reserved table
entries, `FAT[0]` holding the media entry and `FAT[1]` the end-of-chain
ones. Traversal never reads either entry. The legal fixed BPB, the exFAT
exclusion, the cluster-count variant and every region and table check are
validation, so an assumed identity reads an Atari ST disk with no jump,
no `0x55AA` and garbage in its reserved entries, and still refuses a BPB
that cannot describe the volume
([FAT reader](design-fat-reader.md#identification-and-geometry)).

The writer owns variant-specific root-directory handling, long-name slot
counts, deterministic short aliases, reserved entries, table copies, and FAT32
backup/FSInfo structures. Table generation is streamed from allocation runs.
Root capacity and directory record limits can fail independently of free data
space. Geometry near type thresholds is tested on both sides, and automatic
sizing respects the requested variant rather than changing it.

Long names preserve validated UTF-8 through UTF-16 encoding; counts are in
encoded units, not C characters. Short-name-only input uses an explicit codepage
profile, with CP437 as the supported default rather than the host locale.
Unsupported codepages fail explicitly. Case-equivalence, forbidden characters,
long-name/alias cross-collisions, and timestamp interpretation belong to the
FAT codec. Its versioned mapping tables and compatibility corpus are part of
the supported profile; no locale-dependent `toupper()` or implicit Unicode
normalization decides image names.

FAT timestamps have limited range/resolution and no universal UTC offset.
The writer uses a documented UTC-based encoding policy independent of the host
timezone; reproducible mode uses the selected epoch rounded to representable
precision. Reading exposes the original wall-clock value with unknown-zone
semantics rather than inventing a local timezone. Required unrepresentable
timestamps fail; optional rounding/loss is reported by policy.

Interoperability gates include mtools extraction and `fsck.fat` inspection,
images created/populated by independent tools, and an OS reader on isolated
test infrastructure. Tests cover all variants, fixed-root exhaustion, threshold
geometry, long-name/alias collisions, Unicode, deleted records, fragmentation,
cycles, empty files, full volumes, and the maximum file-size boundary. Host
mounting of hostile fixtures is not an ordinary developer test.

## exFAT

The normative reference is Microsoft's
[exFAT specification](https://learn.microsoft.com/en-us/windows/win32/fileio/exfat-specification).
The supported profile covers ordinary non-TexFAT volumes with one FAT, normal
file/directory entry sets, allocation bitmap, upcase table, contiguous and
chained content, and 64-bit lengths constrained by the host adapter. TexFAT
and unknown critical features are unsupported, not guessed.

Readers validate both boot-region integrity and geometry, required metadata,
entry-set checksums, name hashes, UTF-16, upcase decoding, bitmap bounds, and
stream extents. `ValidDataLength` must not exceed `DataLength`; the logical
tail after valid data is returned as zero without reading stale cluster bytes.
Contiguous streams validate their complete range, and chained streams obey
bounded traversal. Root traversal does not assume the contiguous-file rule.

Writers stream allocation metadata, emit complete checksummed boot regions and
directory sets, and use a versioned deterministic upcase table. They set
contiguous-file flags only when warranted. Every cluster allocation, directory
length, name length, and checksum follows the selected profile. Timestamp
offsets are interpreted explicitly; an unknown offset remains unknown.

The upcase table is a format-bounded object, but its decoded storage still
counts against the budget. Allocation bitmaps and FATs are never mandatory
whole-volume allocations in RAM. Large zero sources can have a valid logical
length without materializing their content in memory or scratch payload files.
The writer still reserves the format-required allocation and emits its
metadata; a sparse host representation does not change ownership on disk.

Independent exfatprogs validation, externally populated volumes, and OS-reader
checks gate support. Fixtures cover >4 GiB files, initialized/zero boundaries,
fragmentation, corrupt metadata checksums, malformed entry sets, upcase/name
behavior, large allocation units, and wide directories within the format limit.
The [scale acceptance cases](architecture.md#acceptance-contract) test gigantic
logical volumes independently from large entry and fragment counts.

exFAT's identity checks are the jump `EB 76 90`, the `EXFAT` file
system name and the `0x55AA` boot signature of the main and backup boot
sectors. The zero legacy BPB region is a must-be-zero field the
specification requires and stays validation, as do the boot checksum, the
extended boot signatures, the revision, the geometry and the agreement of
the two boot regions. Detection still needs the zero region to tell an
exFAT boot sector from a FAT one carrying the same name; under an assumed
identity a nonzero byte there is `FSIMG_ECORRUPT`, as open reports it.
The boot checksum covers the jump, the name and `0x55AA` as they are, so an
assumed identity reads a volume whose formatter wrote other bytes there and
sealed them, not one whose identity was damaged after formatting.

## QNX6 Power-Safe

The [QNX6 design](design-qnx6.md) defines classic, bootless, MMI, and extended
profiles with independent reader and writer qualification. It supplies concrete
disk layouts, snapshot and block-tree rules, bounded planning/verification,
and explicit evidence gates for unknown encodings; the [driver
design](design-qnx6-driver.md) defines the code that implements the classic
profile. Unknown compatibility
markers are unsupported; a valid magic or Linux mount is insufficient.

The writer constructs a new volume with complete snapshot and allocation
metadata suitable for native QNX use. Native write-after-create testing gates
the claim, independently of read-only interoperability. Source-informed
research imports no GPL code. Porsche HDD compatibility also requires exact
disk composition and any other filesystem present, particularly QNX4; it is
not implied by a `qnx6` format capability.

QNX6's identity check is the superblock magic, at byte 8192 and in the
second superblock, in either byte order. The magic also selects the byte
order and the layout, so under an assumed identity a damaged magic at
byte 8192 is read as the standard layout, the superblock there decoded in
the byte order whose header CRC matches, and a CRC matching in neither
or both orders is corrupt;
the bootless and MMI layouts are recognized only by their magic. The
header CRC, the version, the block size, the bootless and MMI layout
classifications and every geometry check are validation.

## QNX4

The [QNX4 design](design-qnx4.md) defines the 512-byte-block, extent-based
filesystem that `fs-qnx4.so` mounts: geometry derived from the slice length,
the root block, the 64-byte inode and link records, extent-block chains, the
bitmap, `.inodes`, `.longfilenames` and the hidden format-owned files. Its
acceptance tables are closed by native QNX 6.5.0 observation and the PCM 3.1
navigation partition; an unobserved value is unsupported, a contradiction is
corrupt. The [driver design](design-qnx4-driver.md) defines the code. QNX4
has no magic number: the probe's identity signature is the root record of
block 2, and `open` completes recognition.
The identity checks are that record's name `/` and its status byte;
the root record being a directory, its extent's bounds, and the
expected empty table records after it are validation, since traversal
starts from that extent.

The writer reproduces the native formatter's default layout with one
contiguous extent per object. Native check, mount, modify and remount
testing gates the writer capability, as for QNX6. Long names, device nodes
and the head unit's own filesystem module have their own evidence gates in
the [qualification work](../docs/todo-qnx4.md).

## QNX ImageFS

The [ImageFS design](design-ifs.md) defines the QNX image filesystem that
`mkifs` builds and `procnto` mounts from a boot image: a fixed header
identified by `imagefs` at offset 0, a mountpoint, a table of records that
each carry a full relative path, file data, and a four-byte additive
checksum. There is no allocation structure and no directory storage; the
hierarchy is derived from the sorted paths, missing parents are
synthesized, and a path stored twice has one entry, the last record, with
the earlier ones counted as shadowed. Its acceptance tables are closed by
native QNX 6.5.0 observation and by the PCM 3.1 and live-CD boot bodies:
little- and big-endian images, four record kinds, one symbolic-link layout,
four inode-flag values; an unobserved value is unsupported, a contradiction
is corrupt. The [driver design](design-ifs-driver.md) defines the code. The
driver reads a bare ImageFS; the startup header, boot prefix and compressed
chunking of a boot image belong to the `ifsboot` container and the
Harman-Becker header to the `hbcifs` container, both
[layer profiles](design-layers.md#layer-profiles).

The writer builds a standalone ImageFS in one deterministic layout whose
size is exact, so the format has no free space and no geometry to size,
and it is [nonbootable](design-ifs.md#bootable-bodies): a bootable body
comes from `mkifs` or an existing boot image. Native `dumpifs` list,
check and extract testing gates the writer capability, as native mounting
does for QNX6 and QNX4; wrapping a bootable body, built by `mkifs` or
unwrapped from an existing boot image, is the `ifsboot` container's, gated
by a native boot.

ImageFS's identity check is the `imagefs` signature at offset 0. The
header flags that select the byte order, the header bounds, the spare
words, the table alignment and the checksum are validation.

## HFS Plus and HFSX

The [HFS Plus design](design-hfsplus.md) defines Apple's HFS Plus volume
format and its HFSX variant from Apple's technical note TN1150 and native
macOS observation: the volume header at byte 1024 and its alternate, forks
of eight extents continued in the extents overflow tree, the allocation
bitmap, and the catalog and attributes B-trees. HFSX's case sensitivity is
the catalog header's comparison type, never inferred from the signature.
The identity check is the volume header's signature, `H+` or `HX`; under
an assumed identity the forced name selects the variant the signature
would. The version, the block size, the forks, the B-tree headers and
everything after them are validation.
Names are decomposed UTF-16 compared under pinned tables that native
observation accepts row for row. The reader resolves file hard links,
decodes transparent compression of the zlib, LZVN and LZFSE types, reads
volumes inside a classic HFS wrapper, reads through an empty journal and
refuses one that holds transactions; it marks resource forks and stored
extended attributes with `FSIMG_META_EXTRA_DATA` rather than dropping them
silently. Acceptance tables are closed. The
[driver design](design-hfsplus-driver.md) defines the code.

The writer builds clean, unjournaled, unwrapped `hfsplus` and
case-sensitive `hfsx` volumes with bulk-built B-trees and one extent per
fork, following the native formatter's choices. Native `fsck_hfs`, mount,
modify and remount testing on macOS gates the writer capability, as native
mounting does for QNX6 and QNX4; `fsck.hfsplus`, `hfsdump` and the Sleuth
Kit are independent read oracles.

## APFS

The [APFS design](design-apfs.md) defines the Apple File System as an APFS
container holding volumes: the container superblock and its checkpoint
rings, ephemeral, physical and virtual objects with Fletcher-64 checksums,
object maps keyed by object and transaction, one B-tree format, volume
superblocks with closed feature tables, filesystem records, hashed directory
names compared under Unicode normalization and case folding, sparse and
cloned data streams, transparent compression, snapshots and sealed volumes.
The probe's identity signature is the `NXSB` magic at offset 32 of block 0;
`open` selects the newest complete checkpoint and one volume, chosen by the
`volume=` read setting when the container holds several, and a snapshot by
`snapshot=`. The identity check is that magic and nothing else; the
superblock's object kind and identifier, the checksums, the geometry, the
features and every checkpoint and tree check are validation. Encryption and
Fusion are recognized and unsupported. The
[driver design](design-apfs-driver.md) defines the code.

The writer builds a new container with one unencrypted volume, reproducing
the native formatter's empty layout and adding the catalog in one
transaction. Native `fsck_apfs`, mount and write-after-create testing on
macOS gates the writer capability, as native testing does for the QNX
writers; the Linux checkers are a second opinion, never a substitute.

## EROFS

The [EROFS design](design-erofs.md) defines the Enhanced Read-Only File
System: a superblock at byte 1024 with closed compatible and incompatible
feature words and a CRC-32C, compact and extended inodes addressed by
32-byte slot numbers, flat, inline, chunk-based and compressed data
layouts with LZ4, MicroLZMA, DEFLATE and Zstandard clusters, packed
fragments, directories of raw names in byte order, and extended attributes,
which the reader validates and marks as extra data. The probe's identity
signature is the magic at byte 1024; block size, feature words, the
checksum and every inode and directory check are validation. The 48-bit
layout and the metadata box are experimental profiles; external data
devices are recognized and unsupported, as is a compressed cluster whose
codec the build lacks. File hard links are delivered as separate entries,
and the reader declares the portable name profile. The
[driver design](design-erofs-driver.md) defines the code.

The writer builds one deterministic layout, uncompressed or LZ4-compressed,
and on request with the 48-bit layout or a metadata box. A Linux kernel
mount and `fsck.erofs --extract`, each compared with the source, gate the
writer capability and each of its profiles.

## UFS

The [UFS design](design-ufs.md) defines FreeBSD's UFS1 and UFS2 under the
public names `ufs1` and `ufs2`, which share one descriptor; the superblock
magic selects the variant. The probe's identity signature is a superblock
magic at byte 65536 (UFS2) or 8192 or 0 (UFS1) whose recorded home is the
location it was found at, the first such candidate in that order deciding;
a byte-swapped magic, a big-endian volume, is recognized and unsupported,
and the magic `newfs` writes until it finishes is a corrupt claim. Geometry,
the closed flag and check-hash tables, cylinder groups, inodes, block maps
and directories are validation. Volumes that are not clean are read and
never certified, except that a volume under gjournal is refused: one that
is not clean always, and a clean one provisionally, until experiment E7
of the UFS design confirms that it reads. No journal
is replayed; snapshot content and foreign features are refused by name. File
hard links are delivered as separate
entries, extended-attribute areas mark their entries as carrying extra
data, and the reader declares the portable name profile. The
[driver design](design-ufs-driver.md) defines the code.

The writer builds one deterministic, clean UFS2 layout without soft updates
or a journal. `fsck_ffs` reporting no inconsistency and FreeBSD kernel
mounts compared with the source gate the writer capability.

## littlefs

The [littlefs design](design-littlefs.md) defines version 2 of the little
filesystem under the public name `littlefs`, one descriptor with a
65600-byte probe prefix. The probe's identity signature is the superblock
name `littlefs` behind its tag, in block 0, or in block 1 when block 0 is
blank; the [identity rules](design-littlefs.md#identity) also claim a moved
superblock and recognize version 1 to refuse it. The block size is
discovered from the superblock, not stored at a fixed offset. A volume a
power loss interrupted is read and never certified, nothing is repaired,
and the reader declares the portable name profile. The
[driver design](design-littlefs-driver.md) defines the code.

The writer builds one deterministic layout, in disk version 2.0 or, on
request, 2.1. Qualification against the reference implementation gates the
writer capability.

## UDF

The [UDF design](design-udf.md) defines the Universal Disk Format, OSTA's
profile of the ECMA-167 volume and file structures, revisions 1.02 to 2.60:
a volume recognition sequence at 32 KiB, anchors at block 256 and the end,
redundant volume descriptor sequences, partition maps, an integrity
descriptor, a file set, file entries with allocation descriptors and
directories of file identifier descriptors with OSTA compressed Unicode
names. Its probe's identity signature is the recognition sequence's
`BEA01`, `NSR02` or `NSR03` and `TEA01`, and `open` completes recognition
from the anchor. The identity checks are the recognition sequence's
identifiers; the anchor and every descriptor's tag identifier, checksum,
CRC and location are validation, since they locate and frame every
structure the reader decodes. The reader covers physical, metadata, sparable and virtual
partitions, each behind its own acceptance gate, and reads an ISO 9660
bridge through its UDF view only. Its acceptance tables follow the
standards and are corroborated by the mkudffs, genisoimage and pycdlib
images in the [research record](../docs/udf-research.md); a value the
standard permits outside the profile is unsupported, a contradiction is
corrupt. The [driver design](design-udf-driver.md) defines the code.

The writer constructs a closed UDF 2.01 volume of one overwritable physical
partition. Its default block size is 2048 bytes, the optical convention,
rather than the common 512-byte default; 512, 1024 and 4096 are legal
alternatives. NetBSD `fsck_udf`, independent readers and native read-write
mount cycles gate the writer capability, as native qualification does for
the QNX formats.

## ISO 9660

The [ISO 9660 design](design-iso9660.md) defines the cooked
2048-byte-sector volume of ECMA-119: the volume descriptor set from block
16, the primary hierarchy with its directory records and path tables,
SUSP and Rock Ridge over that hierarchy, the Joliet supplementary
hierarchy, multi-extent files and El Torito boot catalogs. A reader
session exposes one view, `rockridge`, `joliet` or `primary`, chosen at
open from header evidence in that order or forced by the `view` read
setting, and never mixes trees. Structure is checked strictly and spelling
leniently, since the interchange level is not recorded; acceptance tables
for descriptor types, geometry, continuation, `ER` identifiers and catalog
platforms are closed. Full verification walks every view the image offers.
The [driver design](design-iso9660-driver.md) defines the code.

The probe's identity signature is `CD001` at block 16 with a known
descriptor type, so its own prefix is 34816 bytes. The identity
check is the `CD001` standard identifier of the first volume descriptor,
at block 16. The same identifier on every later descriptor frames the
descriptor set against the blocks after it, such as a UDF bridge's
recognition sequence, and is validation, as are the descriptor type and
version, the both-endian fields, the block size and every directory and
path check. Common detection sizes
its buffer from the maximum descriptor prefix, including UDF's 131072 bytes. An isohybrid image, whose system area also holds a partition
table, draws a scheme claim as well; since ISO 9660 reserves that area,
detection reads the bare volume and reports the scheme
([detection](design-layers.md#detection-and-forcing)).

The writer has one profile: a Rock Ridge primary hierarchy at interchange
level 1, 2 or 3, default 3, a Joliet hierarchy, relocation of deep
directories, and El Torito entries for boot images that are files of the
tree. Independent consumers, the Linux and FreeBSD kernels, libarchive,
`isoinfo`, `isovfy` and `xorriso`, reading writer output in every view gate
the writer capability, and QEMU boots under SeaBIOS and OVMF gate each
boot platform.

## Verification and compatibility claims

Every registered capability has a corresponding
[driver contract-test profile](design-driver-contract-tests.md). Those tests
exercise common API, lifecycle, resource and fault behavior with independently
specified expectations. They supplement each format's malformed-image cases
and native qualification; a shared round trip does not establish compatibility.
The [verification helpers](design-verification-helpers.md) consolidate payload
and ownership-run mechanics while leaving format-specific verification here
and in each driver design.

Info (`i`) describes recognized geometry and implemented capabilities.
Verification (`W`) performs complete structural checks for the supported
profile and optionally reads payloads. Neither performs filesystem repair or
claims that arbitrary unknown extensions are safe to ignore. Unknown benign
records are skipped only where the format expressly defines that behavior and
their lengths can be validated.

A driver's read-only implementation does not need writer stubs. Adding a
filesystem requires a design that accounts for geometry, feature negotiation,
ownership, names, traversal termination, memory/scratch complexity, hostile
inputs, and independent validation. NTFS requires a separate reader-first
design and qualification gates. QNX6 and QNX4 reading and writing follow their
own designs; no broad compatibility claim is made merely from parsing a boot
record.
