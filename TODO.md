# Open work

## 0.1 release

The checklist for the first public release, from a triage of every item
below. An entry names an item elsewhere in this file by its title; a
release task with no item of its own is described here. Delete an entry
when its work lands. QNX6 automotive qualification is deferred past 0.1,
and APFS ships labelled experimental.

Blockers:

* [ ] [High] **A supervision error can cut a record** and **A failed final
  report exits silently** (CLI): `--json` output must never end mid-record,
  and every failure must say why.
* [ ] [High] Untrusted images that cost hours: **Payload verification fills
  every zero extent** and **exFAT listing cost with shared allocations**.
  Fix both, or, as a stopgap the owner decides, give `max_work` a finite
  default scaled to the image.
* [ ] [High] **QNX6 verification decodes short scratch records before
  checking length**, and **QNX6 and QNX4 plan rows are trusted when read
  back** (audit which row fields reach a size, offset or copy length).
* [ ] [High] An exFAT fuzz target (`fuzz/`): every other on-disk format has
  one and exFAT has none; the rest of the forced-identity fuzzing item
  stays post-0.1.
* [ ] [High] **Shared-library export list**, with an ABI policy for 0.x:
  what `-version-info` changes mean, the conventions for public structs, and
  an ABI dump of the release to compare later ones against.
* [ ] [High] Build portability: **GCC 11 fails the -Werror build**, and
  `-Werror` moves out of `AM_CFLAGS` into an opt-in configure switch that CI
  enables, so a release tarball builds on compilers newer than the release.
* [ ] [High] **No check runs confinement on glibc 2.33 to 2.38**: one
  `ci-check.sh` run each on Ubuntu 22.04 and Debian 12 before the release.
* [ ] [High] The landing gates of **EROFS reader, verifier and writer**
  (sanitizers, fuzzing, CI, Linux and FreeBSD).
* [ ] [High] The Linux and FreeBSD runs of the split sandbox grants under
  **Tar-like CLI and image layers**.

Release tasks:

* [ ] [High] Licensing audit: SPDX headers on every shipped file, the
  `third-party/` licence texts distributed and documented for binary
  packages, the clean-room records of the LZO1X and NRV2B decoders
  (`specs/design-codecs.md`), and no oracle tool code in the tarball.
* [ ] [Medium] Documentation: label APFS experimental in the README, the
  manual and `--formats`; make the README feature bullet name every
  supported format; state that a build without Landlock headers, such as a
  stock Ubuntu 22.04 one, warns that confinement is unavailable, and that
  `-S required` then refuses.
* [ ] [Medium] NEWS: summarize the whole first release and list known
  issues (UFS publication handoff, holes extracted as zeros, limits).
* [ ] [Medium] A `SECURITY.md` saying how to report a vulnerability.
* [ ] [Medium] Release candidate gates, once on the tagged tree: `distcheck`
  from the tarball on macOS, Ubuntu 22.04 and 24.04, Debian 12 and 13, and
  FreeBSD 14 and 15, with and without zstd and xz; the full sanitizer and
  fuzz matrix; Seatbelt on the current and previous macOS release.
* [ ] [Medium] Tag, signed tarball and checksums; `fsimg --version` reports
  0.1.0. The owner pushes.

Worth doing first if cheap (not blocking):

* **APFS writer large-container paths** (or state the bound in the
  experimental note), **APFS verifier refuses `dissect-apfs-snapshot`**,
  **UFS publication handoff** (or a known issue), **Worker sanitizer exit
  after an error frame is lost**, **Static consumers miss the optional
  libraries' dependencies**, **Directory key scratch lives on the stack** (document
  a minimum thread stack), **Encrypted disk images read as unrecognized**,
  **Automatic selection hides a truncation**, **Reserved FAT entries checked
  at open**, **FAT volume-label escape**, the misleading `--force` hints, and
  the CI flakes (worker latency, `test-staged-verify`, spec oracle `EINTR`,
  spec SIGTERM and load timeouts).

## Major initiatives

* [Low] **Rule-derived tables and local policy templates** (deferred; the
  approach needs more design thought before it is scheduled)
  (`tools/relic/`, profile metadata, `lib/formats/`): evaluate adoption of the
  [ordinary-query generation pipeline](specs/design-relic-generation.md) and
  [verification-policy family](specs/design-generated-verification.md) under
  the [generation sequence](docs/implementation-plan.md#scheme-planning-and-relic-generation).
  Use closed result schemas and small AWK renderers with the existing Relic
  CLI. Demonstrate a maintenance benefit across consumers before replacing
  clear native predicates; traversal, grouping, resource ownership and failure
  order stay in C. A generic Relic extension is eligible only on its own merits,
  not a prerequisite of this workflow; no runtime Relic dependency.

* [Medium] **Common driver contract coverage**
  (`test/driver-contracts.c`, `test/layer-contracts.c`, `lib/core/`,
  format/protocol scalar codecs): complete the remaining witnesses under the
  [shared-primitives sequence](docs/implementation-plan.md#driver-contracts-and-shared-verification-primitives):
  [driver contract suites](specs/design-driver-contract-tests.md). On the layer
  side: `compose`, `unwrap` and `open_stream`; layer cancellation, scratch
  limits and scratch-fault sweeps; poisoned layer sinks; encoded-output
  bounds; the output budget with a live raw intermediate; bounded expansion;
  STREAM sinks; and raw-intermediate and spool adoption on refusal. On the
  reader side: memory and scratch limits; the current entry's content
  lifetime; extraction of link and FIFO kinds outside the safe profile
  (refusal and `FSIMG_EXTRACT_SKIP_UNSUPPORTED`); extracted safe metadata;
  two live readers sharing one budget; and an exact per-profile
  `payload_bytes_read`, which is only bounded by the logical bytes.
  A named case for the documented optional-allocation fallback (a refused
  metadata-cache chunk replaced by page replacement): every sweep
  refuses a success after a fired fault, and none of these fixtures reaches
  that fallback.
  The zlib owners' translation of `Z_STREAM_ERROR`, `Z_VERSION_ERROR` and
  `Z_NEED_DICT` also needs deterministic tests. Then retire the common
  scenarios that `test/emit.c` duplicates, keeping its direct-copy and
  corrupt-plan cases. Add scalar-codec boundary evidence for each converted
  record and probe family: truncation at fixed prefixes and field boundaries,
  and golden whole records including QNX6 and ImageFS in both byte orders.

* [High] **QNX6 read/write and automotive qualification**
  (`lib/formats/qnx6/`, `lib/read/`, `lib/write/`): the classic reader,
  verifier and writer of the [Power-Safe design](specs/design-qnx6.md) are
  implemented through its [driver design](specs/design-qnx6-driver.md);
  close the explicit format-evidence gates, and qualify native read/write
  interoperability across automotive and extended variants. Porsche PCM 3.1 HDD reproduction also requires
  metadata fidelity and exact disk composition, including QNX4 where present.
  The [work breakdown](docs/todo-qnx6.md) owns experiments and implementation;
  [research evidence](docs/qnx6-research.md) owns source provenance.

* [Low] **APFS provisional native rules** (`lib/formats/apfs/`,
  `specs/design-apfs.md`): rules no native capture has decided keep their
  safe defaults. Whether macOS always writes the device-number extended
  field, which would tighten the rule for a device without it; whether an
  object-map value flag `0x10` (crypto generation) is accepted like the map
  flag or refused as corrupt; and the snapshot rules (name folding, nonzero
  flags, dataless snapshots, record shapes of clones made between
  snapshots), which need `e9-snap`: a snapshot of a disk-image volume, which
  only a host with SIP and AMFI off can take (the E9 section of
  `docs/apfs-research.md` lists the ways). `e9-snap` should also delete its
  snapshots once and record whether macOS counts an empty snapshot tree's
  node in the volume's allocated block count.
* [Medium] **APFS verifier gaps** (`lib/formats/apfs/verify.c`,
  `lib/formats/apfs/records.c`):
  * The reference-count sweep counts file extents, so a stream whose
    extents name one block twice counts twice where the format design
    counts distinct streams; no capture holds such a stream.
  * A refusal in a volume object map's own tree leaves the map's snapshot
    tree unwalked, so damage there is not reported.
  * An unnamed inode in the private directory is not held to a link count
    (no capture has one; E16). Symbolic-link targets and
    `com.apple.decmpfs` headers of non-selected volumes are not judged.
    `apfs_inode_get()` judges the inode's flags before its type against the
    directory record, so an inode with both faults reports unsupported.
  * [Low] A directory cycle the root cannot reach passes in a volume
    verification does not walk: no single sorted join finds it; joining
    each directory's parent chain by repeated doubling would, at about the
    logarithm of the deepest path in sorts of the directory records.
* [Medium] **APFS specification-harness model gaps**
  (`test/spec/lib/fsimg_spec/apfs/`):
  * Missing rules: attributes beyond their stream IDs, sibling links and
    maps, symbolic links, compression, directory statistics, the
    extent-reference and snapshot trees, sealed volumes and the namespace
    walk's reachability; distinct volume UUIDs, the volume map's pending
    revert range, the device-number field on a non-device, the sparse-bytes
    field and flag, a plain name over 1022 bytes, attribute streams' size
    limits, hashed and no-header node flags in an unsealed tree. Volume and
    record rules judge every resolved volume with the selected volume's
    scopes, where a non-selected volume's faults are verification's.
  * Misclassifications: open-scope object-map rules judge every record and
    node rather than the lookup paths open visits; encrypted and
    nonpersistent flags outside checkpoint mappings classify as corrupt
    rather than unsupported; the selected checkpoint's feature masks are
    not judged, only block 0's; chunk-structure expansion is capped by
    names, not records; a mapped object past the read bound classifies as
    corrupt rather than unclassified; the object-map, address-block and
    bitmap addresses are not judged against `N`, nor is the data run's
    highest block read; the height and object-flag witnesses also fire
    corrupt rules. The format design does not say whether open or full
    verification checks the space manager's count relations, the keylocker
    ranges and the container map's snapshot fields; the model places them
    as `rules.rb` states.
  * Writer cases: `apfs/cases.rb` copies ISO 9660's creation plumbing
    (`Classified`, the source model whose explicit size leaves input
    unclassified, the promoted-recipe reader) and its `extract.safe_kinds`
    rule; one shared creation source model and safe-kinds rule beside
    `DestinationRules` would serve both. An explicit size stays
    unclassified at create although `WriterLayout.regions` and a bound on
    the run could prove a small tree fits, and `WriterLayout` does not
    judge the run's order (the container object map at the prefix's end)
    or the container UUID's derivation from the volume UUID. Coverage
    reports `apfs.extract.safe_kinds` as not exercised although its
    creation runs and passes, because it counts the classification made
    before create.
  * [Low] `apfs.sm.address_blocks_unmeasured` has no targeted witness: no
    capture or writer output has a block size other than 4096 or 16384.
    `apfsck` is not installed on the development host, so the harness's
    adapter reports unavailable there.
  * [Low] Readability: positional `[type, flags, data]` and `[key, value]`
    tuples, single-letter rule lambda parameters and reflective policy
    dispatch in `volume_rules.rb` and `record_rules.rb`, and object-map
    lookup by scan rather than seek.

* [Medium] **APFS verifier refuses `dissect-apfs-snapshot`**
  (`lib/formats/apfs/verify.c`): `i`, `t` and `x -O` read it, `W` refuses it
  with "APFS extent-reference tree has a record of an invalid kind or
  count". MATRIX.md predicts a clean verify from apfsck; `fsapfsinfo` fails on
  its snapshot metadata tree, so no oracle confirms either side yet. Dump the
  extent-reference tree and judge the record.
* [Low] **APFS corpus results unrecorded** (`test/apfs-integration.rb`): the
  observed columns of `~/fsimg-corpus/apfs/MATRIX.md` are empty, so the
  integration reports every specimen as unrecorded. Fill them from a run
  once the verifier item above is decided. Two observations differ from the
  matrix's predictions in diagnosis only: `go-apfs-secure` (encrypted DMG)
  and `app-kitty` (ULMO DMG) are refused as "unknown format" rather than as
  a recognized layer with an unsupported feature.
* [Low] **APFS volume open decodes the space manager twice**
  (`lib/formats/apfs/volume.c`, `free_count_read`): it reads and decodes the
  selected checkpoint's space manager again only for the main device's free
  count, which `container->spaceman` already holds checked. Use that copy
  and drop the second decode site, checking the read-count tests in
  `test/apfs.c`.
* [Medium] **APFS native comparison gaps** (`test/apfs-native.c`): review
  findings left open in `test-apfs-write --native`. Capture-row
  `expect_row` calls discard their construction argument, so formulas such
  as the pool ring tail `16 * b - 1` read as checks while only writer equals
  native is compared. Writer-versus-native differences in record counts,
  mapping presence and chunk counts go through `REQUIRE`, are reported as a
  malformed capture and skip that capture's later comparisons. Filesystem
  records and checkpoint mappings are matched by search, not in order, so an
  ordering error goes unseen. Object-map destination addresses, node header
  bytes 44 to 55, record alignment, directory-record value lengths and
  extended fields are not compared; the unused bytes of the mapping block,
  chunk-information blocks, node free space and unused ring slots are not
  checked zero. The I/O sink's `REQUIRE` jumps out of `fsimg_writer_emit`
  and leaks the writer.
* [Low] **APFS sealed verification untested cases** (`test/apfs-verify.c`,
  `test/apfs-gen.c`): a sealed volume with snapshots, which verification
  reports incomplete, and a sealed extent whose private ID exceeds 60 bits,
  which it rejects as malformed, have no test; the sealed generator builds
  no snapshots and no out-of-range sealed keys.
* [Low] **APFS writer large-container paths** (`lib/formats/apfs/write-emit.c`,
  `test/apfs-write.c`): the tests' largest container is 256 MiB, one
  chunk-information block, one pool-bitmap block and a one-block space
  manager. A second chunk-information block (above 126 chunks, about
  16 GiB), several pool-bitmap blocks, a multi-block space manager and the
  address blocks (above 507 chunk-information blocks, about 8 TiB) are
  checked by reasoning against the writer values alone, because emission
  zeroes the whole volume. Tests need a sparse or zero-skipping sink, or
  unit tests of the placement and encoding helpers.

* [Low] **APFS test fixtures and fault sweeps are built more than once**
  (`test/apfs-gen.c`, `test/apfs-content.c`, `test/apfs-list.c`,
  `test/apfs-verify.c`, `test/apfs-faults.c`, `test/hfsplus-faults.c`):
  the content, listing and verification tests each assemble the container,
  object maps and space manager themselves beside the shared volume
  builder, and the APFS fault test repeats the HFS Plus sweep protocol
  (`sweep`, `attempt`, `cleanup`, the baseline checks) with other prefixes.
  Give the builder a way to add or edit raw records, move the three
  fixtures onto it, and share one fault-sweep driver taking an image
  builder, a stage table and an oracle. `volume_snapshots_build` in the
  generator plans payloads, builds a bootstrap image, rebuilds the
  historical and live trees over it, injects faults, encodes records and
  finalizes allocation in one function; split it into named phases so
  which bootstrap results survive is visible without tracing
  `volume_image_build`.

* [Low] **APFS fuzz seed reach** (`fuzz/apfs.c`, `test/apfs.c`): the one
  seed uses 4 KiB blocks and single-block objects, so the harness's
  per-block checksum repair never reseals a multi-block spaceman and
  block sizes from 32 KiB up do not fit the 256 KiB input bound. Add a
  16 KiB seed and a multi-block spaceman, repairing whole object extents,
  and build the seed from the same layout code as `build_openable()`
  instead of a compact copy of it.

* [Medium] **EROFS reader, verifier and writer** (`lib/formats/erofs/`,
  `lib/core/`, `lib/codec/`, `lib/layers/`, `lib/write/`, `cmd/fsimg/`,
  `tools/erofs/`): implement the [format design](specs/design-erofs.md)
  and [driver design](specs/design-erofs-driver.md) in the stages of the
  [EROFS plan](docs/erofs-plan.md). Evidence from a pinned `erofs-utils`
  and Linux kernel mounts comes first and settles the provisional rules
  (checksum range, compact index packing, codec framings); then CRC-32C and
  a project-owned LZ4 codec, the reader and verifier with MicroLZMA and
  Zstandard through the optional libraries, an uncompressed writer and its
  LZ4 profile with a measured read and encoded copy in common emission, and
  last the 48-bit layout and metadata box, read and then written. External
  data devices stay refused.
  Every stage is implemented: the reader reads the 48-bit layout, encoded
  extents of every width included, and the metadata box, plain or
  compressed, with the root and the shared pool in either space, and the
  writer (`write-plan.c`, `write-dir.c`, `write-emit.c`, `write-lz4.c`)
  has its LZ4, 48-bit and metadata-box profiles, whose output
  `tools/erofs/qualify.sh` checks with `fsck.erofs`, the kernel and
  fsimg's own reader at every block size, and with rust-fs-erofs where it
  reads the layout: without 48-bit addressing and the box. What remains
  before the initiative closes is the landing gates, run once on the
  integrated branch: the sanitizers, fuzzing, CI and the Linux and FreeBSD
  runs.

* [High] **Tar-like CLI and image layers** (`cmd/fsimg/`, `lib/layers/`,
  `compat/`): implement the [command-line contract](specs/design-cli.md) and
  the [layer design](specs/design-layers.md) in the four stages of the
  [plan](docs/implementation-plan.md#extension-sequence). Containers and
  gzip are read and written, zstd and xz in a build with their libraries,
  and `-f -` reads and writes streams. The
  `hdiutil attach` gate of the container writer settles the layer design's
  DMG-table-split question.
  Stage 1 leaves these open:
  * The split staging, destination, scratch and root grants and the
    destination fixtures have run only on macOS, which has no sandbox
    backend; run `test-sandbox`, `test-sandbox-setup` and the CLI
    destination tests on Linux (Landlock) and FreeBSD (Capsicum). The raw
    intermediate and spool roles with their Capsicum rights and a stream
    creation's data channel, with its `CAP_FSTAT` right, have likewise run
    only unconfined (`cmd/fsimg/sandbox.c`).
  The layer write side leaves these open:
  * [Medium] Hole knowledge tests lack the design's Sandbox and capability
    cases: no test spools and transcodes under the worker's installed
    Capsicum rights, none reads an external input limited without
    `CAP_FSYNC` (a discovery sync failing `ENOTCAPABLE`), and none reads an
    input on a filesystem without holes or exercises extraction against
    the discovery-sync counter (`test/sandbox.c`, `test/holes.c`,
    specs/design-holes.md Tests and evidence).
  * [Low] A layer's failure is attributed by `layer_failed` at each of its
    call sites in `lib/layers/image.c` and by the chunk index in
    `lib/layers/chunks.c`; a new layer entry point must remember to call
    it.

* [Medium] **QNX4 interoperability** (`lib/formats/qnx4/`): the
  [format design](specs/design-qnx4.md) and [driver design](specs/design-qnx4-driver.md)
  describe the reader, verifier and writer for native QNX4 volumes and the
  PCM 3.1 navigation partition, and all three are registered. The
  [work breakdown](docs/todo-qnx4.md) holds the open items: the Linux and
  qnxprobe comparisons and head-unit acceptance.
  [Research evidence](docs/qnx4-research.md) owns the native observations.

* [Medium] **HFS Plus and HFSX** (`lib/formats/hfsplus/`, `tools/hfsplus/`): the
  [format design](specs/design-hfsplus.md) and
  [driver design](specs/design-hfsplus-driver.md) describe the reader, verifier
  and writer, all three registered. The [work breakdown](docs/todo-hfsplus.md)
  holds the open items and decisions, and the
  [research record](docs/hfsplus-research.md) owns the native evidence.

* [Medium] **UDF reader, verifier and writer** (`lib/formats/udf/`,
  `lib/read/`, `lib/meta/extent.c`, `lib/write/`): the
  [format design](specs/design-udf.md) and
  [driver design](specs/design-udf-driver.md) describe reading physical,
  metadata, sparable and virtual partitions and ISO 9660 bridges, full
  verification, and a closed UDF 2.01 writer, with format-neutral zero
  extents, decoded link targets, stored-byte payload counts, link-target
  reads and the common 766-byte label capacity. The
  [plan](docs/udf-plan.md) orders the stages, starting with confirmation
  against the published standards; the
  [research record](docs/udf-research.md) holds the evidence; the
  [qualification work](docs/todo-udf.md) lists the open items.

* [Medium] **Specification-driven testing** (`test/spec/`, `test/spec.sh.in`,
  `Makefile.am`, `.github/workflows/check.yml`): build the Ruby rule, case and
  runner harness. It derives valid and targetedly invalid FAT images from
  cited specification rules, checks fsimg's per-stage status against the
  outcome the rules derive, records independent tools' observations, and
  reports specification coverage. The
  [design](specs/design-spec-testing.md) owns the decisions and the
  [plan](docs/spec-testing-plan.md) the stages.

* [Medium] **Spec harness captures in memory** (`test/spec/lib/fsimg_spec/process.rb`,
  `outcome.rb`, `fat/oracles.rb`): each stage's stdout and stderr are held
  in Ruby strings capped at 64 MiB (`Runner::CAPTURE_BYTES`) and stdout is
  parsed whole, so a case above some 60,000 entries, which the `nightly`
  and `deep` entry limits allow, would fail as `output_exceeded`. The
  oracles' read-back of each file (`mtype` and `fatcat -r`) likewise holds a
  file's bytes whole before hashing them. Stream captures to their
  case-directory files and parse the NDJSON records line by line, give
  `Invocation` a stdout sink that hashes and counts as it reads, and bound
  each case's oracle runs by a total budget.

* [Medium] **Spec harness formatter oracles beyond mkfs.fat**
  (`test/spec/lib/fsimg_spec/fat/bases.rb`): formatter bases are built only
  with mkfs.fat and mtools, so a FreeBSD host without them runs on builder
  bases alone. Add the `newfs_msdos` formatter adapter.

* [Medium] **Spec harness replays no tool-built base**
  (`test/spec/lib/fsimg_spec/fat/cases.rb` `Cases.unreplayable`,
  `test/spec/lib/fsimg_spec/replay.rb`): replay refuses a recipe whose base
  a formatter or mtools builds, so the failure record of an
  mtools-populated case answers 125 under `git bisect run`, although the
  design's replay rebuilds any base and re-classifies one whose tool
  version differs. Rebuild such a base through `Bases.materialize` when the
  host has its tools, and skip it otherwise.

* [Medium] **Spec harness judges a base in two places**
  (`test/spec/lib/fsimg_spec/fat/bases.rb` `Bases.materialize`,
  `fat/cases.rb` `Cases#populated`, `fixtures.rb` `Fixture#problems`):
  `Fixture#problems` and `usable?` are the base verdict the bases tests
  assert, but `Cases#populated`, the one production caller, re-derives its
  own from `geometry_problems` and the observations, with a stricter
  read-back (it must agree, where `Oracles.disagreements` also accepts one
  that does not apply or is unavailable). Make one funnel: `populated`
  acts on the fixture's verdict, keeping its read-back rule there, or the
  tests assert through `Cases#populated` and `problems` goes.

* [Medium] **Spec harness read-back skips drawn creations with supplementary names**
  (`test/spec/lib/fsimg_spec/fat/oracles.rb`, `fat/trees.rb`): mtools
  drops long names beyond the BMP, so the read-back that gives a creation
  case its independent verdict is not applicable to a drawn tree holding
  one, which is most of them (12 of the 15 drawn creations of one quick
  run). Compare the entries mtools can name and report the rest, or draw a
  share of the creation trees from BMP names only.

* [Low] **Spec harness fatcat ignores case bits**
  (`test/spec/lib/fsimg_spec/fat/oracles.rb`): fatcat ignores the case
  bits of a short entry, so a lowercase 8.3 name mtools wrote with them
  reads back in upper case, and fatcat disagrees on an mtools-populated
  case whose tree holds one. Once the model decodes directories (B2),
  report fatcat as not applicable to a name stored with case bits rather
  than as a disagreement.

* [Low] **Spec harness SIGTERM test reads a pid file that may not exist**
  (`test/spec/suite/core/test_invocation.rb` `wait_for_pid`, lines
  182-186): it waits 10 s for the pid file and then reads it anyway, so a
  slow host fails `test_sigterm_to_the_harness_leaves_no_group` with
  ENOENT instead of a timeout message. Seen once on macOS under heavy load.
  Fail with a named timeout, and size the wait to the harness's own bounds.

* [Low] **Spec cases time out in the output directory sync on a loaded ZFS
  host** (`test/spec/lib/fsimg_spec/preflight.rb`, the 20 s `seconds`
  limit): on the FreeBSD 16/ZFS host under load averages of 19-33, three
  unrelated create cases in one CI-equivalent run spent about 25 s wall and
  under 0.5 s CPU and ended as `FSIMG_EDURABILITY` ("destination directory
  sync incomplete") or `FSIMG_ECANCELLED`; each passed on rerun. Decide
  whether the per-case deadline should exclude publication sync or scale
  with the host, so a slow fsync is not reported as a case failure.

* [Low] **CLI RSS qualification fails an allocation once on a loaded
  FreeBSD host** (`test/qualify-cli.rb`, `make check-cli-rss`): at a load
  average of about 59, the exFAT create of 100000 entries under the 16 MiB
  budget ended as `FSIMG_ENOMEM` with resource `none`, a raw allocation
  failure rather than the budget, and passed on rerun. Find which allocation
  fails under the guard's address-space limit, and whether the limit leaves
  the host allocator enough headroom.

* [Medium] **FAT integration script into the spec harness**
  (`test/fat-integration.sh.in`, `test/fat.c` `--external` and
  `--make-payload`, `test/fat-write.c` `--create` and `--create-empty`):
  the script is a second interoperability path beside the harness, worth
  moving only as a whole, so that the C hooks go with it. The harness
  still lacks the `newfs_msdos` formatter adapter, a formatter base of
  4096-byte sectors in two-sector clusters, FAT12 fragmentation through
  `mdel`, and an empty created volume of each variant
  (docs/spec-testing-plan.md, B1g).

* [Medium] **Spec harness field draws never reach fsimg**
  (`test/spec/suite/fat/test_rules.rb`, `test/spec/lib/fsimg_spec/fat/witnesses.rb`):
  PropCheck's BPB and geometry field draws are classified in memory only,
  while drawn trees run through fsimg in the profile's sample. Run the field
  draws through the same seeded sample, so about 30 drawn cases per variant
  reach fsimg under `quick`.

* [Medium] **Spec harness mutated images unclassified beyond `info`**
  (`test/spec/lib/fsimg_spec/fat/model.rb`, `test/spec/lib/fsimg_spec/fat/cases.rb`):
  the model classifies the directory, file and verification scopes only
  through a known tree, which an unmutated base and a created image carry;
  a mutated image leaves them unclassified, so its `ls`, `extract` and
  `verify` assert only safety. Milestone B2's table and directory decoder
  replaces the known tree and must decode those images to the same tree.
  Drawn trees outside the profile's sample are classified in memory from the
  empty base's boot sector and the drawn tree (`Fat::Cases#defective?`);
  once the model decodes directories, that check must read the decoded tree,
  for example from an image rendered in memory, still without writing it.
  The writer `profile` rule that every byte outside allocated metadata and
  file content is zero needs the decoder's allocation map and lands with it.

* [Low] **Spec harness FAT witness gaps**
  (`test/spec/lib/fsimg_spec/fat/witnesses.rb`):
  - No creation rule states the writer's 2 MiB directory limit, 65536
    slots, which create refuses with `FSIMG_ERANGE`
    (specs/design-fat-writer.md#names-and-directory-layout); the source
    model would expect a wider directory to be accepted. No witness or
    draw comes near it, though a promoted recipe of some 3200 names of 255
    units in one directory would.
  - The recipe loader bounds an exact `-s` by the output ceiling, but not
    the volume automatic sizing gives a loaded creation recipe, such as
    65541 FAT32 clusters of 32 KiB; fsimg would refuse it with
    `FSIMG_ELIMIT` where the rules expect it to be accepted. Bound it by
    `Fat::Sizing.plan` as the witness generator does.
  - `fat.geometry.max_cluster` has only a multi-rule witness, which also
    exceeds its image and FAT. Isolating it needs a sparse image of about
    128 GiB, above the `deep` profile's 64 GiB image ceiling.
  - Common-BPB field witnesses and draws vary the FAT12 base only; vary the
    FAT16 and FAT32 bases as well.
  - No witness puts the backup BPB sector past 29, where the builder can no
    longer render the three-sector record, so the accepted `BPB_BkBootSec`
    of 30 or 31 with 32 reserved sectors has no standing witness; add a
    mutation witness that places a backup BPB there.

* [Low] **Spec harness FAT rule wiring** (`test/spec/lib/fsimg_spec/fat/rules.rb`,
  `witnesses.rb`, `cases.rb`):
  - `Rules` names `Witnesses` domain constants and `Witnesses` reads
    `Rules::FIELDS`, keyed by rule id, to tell field rules from relational
    ones. Break the cycle, for example by making a rule's field part of the
    rule.
  - A case's recipe records the base's variant as its format, not the variant
    the mutated image decodes to (documented in `Cases#recipe`). Decide which
    one picks the format suite on replay.

* [Medium] **Promoted recipes on formatter bases** (`test/spec/lib/fsimg_spec/fat/suite.rb`,
  `fat/cases.rb`, `fat/bases.rb`): the design replays every promoted case
  whose builder the host has and skips the others, but only independent-builder
  bases replay: `Suite.promoted` refuses a promoted recipe on a formatter
  base, and `bin/replay` skips one. Replay them where the case phase's tool
  set has the formatter, with its recorded version.

* [Low] **One clock, enforced** (`cmd/fsimg/worker-child.c`, `Makefile.am`):
  the worker's progress sampling still calls `clock_gettime` itself (a
  failure only drops a progress record), and no check target confines
  `clock_gettime` to `compat/clock.c` as `check-fstat` confines `fstat`.
  Route it through `fsimg_host_clock` and add the check. The conversion of
  `-l seconds` to a deadline, with its clock-failure and overflow checks,
  is also written twice (`cmd/fsimg/main.c`, `worker-parent.c`
  `prepare_request`); one helper in `compat/clock.c` would hold it.

* [Medium] **Spec harness stage harness errors** (`test/spec/lib/fsimg_spec/outcome.rb`,
  `case_run.rb`): a stage's `harness_error` outcome covers both host faults
  (fsimg could not be launched, a sandbox status that differs from the
  preflight's) and fsimg's own protocol violations (malformed NDJSON, an exit
  status outside the contract). A case whose expectation such a stage fails is
  `failed`, so a host fault counts as an fsimg failure in coverage and is a
  bad revision to `bin/replay`. Split the host faults out so that they make the
  case a `harness_error`.

* [Low] **Spec harness tests time out under load**
  (`test/spec/suite/core/test_invocation.rb`,
  `test/spec/suite/core/test_runner.rb`):
  `test_sigterm_to_the_harness_leaves_no_group` waits ten seconds for the
  spawned harness to start its stub, then reads the pid file without
  checking it appeared, so under a loaded `make -j32 check` the wait can
  expire and the read raises `ENOENT`. Assert the file's presence with a
  message and give the start a load-independent deadline. The runner tests
  in `test/spec/suite/core/test_runner.rb` share the same exposure: their
  profile's one-second ceiling gives each stub an 11-second wall clock, and
  `test_scratch_file_at_the_ceiling_is_allowed` (a 2 MiB `dd`) has ended
  `timed_out` while other builds loaded the host. Tests that do not test the
  deadline should run under a profile whose wall clock tolerates load.
* [Low] **Spec harness reports and records** (`test/spec/lib/fsimg_spec/coverage.rb`,
  `failure_record.rb`):
  - Coverage reports `targeted_witnesses` as only `available` or
    `not_generated`, and has no field for the boundaries exercised; the
    design also names "impossible within the enumerated space". A promoted
    `valid` recipe counts toward no rule.
  - A promoted case that drifted is a `harness_error`, the verdict a
    generator defect or a base digest mismatch also gets; a distinct verdict
    or detail class would let the report tell a stale regression recipe
    from a harness fault.
  - A rule whose only cases could not be classified reports
    `predicate_only`, though no predicate ran for them; `witnesses` also
    lists promoted ids.
  - Failure records are bounded one by one (64 MiB logical image, capped
    captures) but not per run: a broken fsimg that fails every case writes
    one image per case, and the design's "when it is sparse" condition is
    not checked. Add a per-run budget for recorded images.

* [Medium] **QNX IFS image support** (`lib/formats/ifs/`, `lib/codec/`,
  `lib/layers/`): write QNX boot images through the `ifsboot` container,
  from a caller's startup program, optional boot prefix and header
  settings, with a project-owned LZO1X encoder. The
  [plan](docs/ifs-plan.md) orders the work; the
  [format](specs/design-ifs.md), [driver](specs/design-ifs-driver.md) and
  [codec](specs/design-codecs.md) designs and the layer design's `ifsboot`
  and `hbcifs` profiles are the contract; the
  [research record](docs/ifs-research.md) holds the evidence; the
  [qualification work](docs/todo-ifs.md) lists the open items.

* [Low] **ISO 9660 corpus and extension coverage** (`test/iso9660-corpus.sh`,
  `lib/formats/iso9660/`): the [ISO work list](docs/todo-iso9660.md) tracks
  additional producer/corpus evidence, common root-metadata fidelity and
  format extensions requiring separate designs. The
  [plan](docs/iso9660-plan.md), [format](specs/design-iso9660.md) and
  [driver](specs/design-iso9660-driver.md) define the supported profile.

## Bugs by subsystem

* [Low] **Directory key scratch lives on the stack** (`lib/read/directory.c`):
  `fsimg_directory_admit`, `fsimg_walk_match` and `prepare_level` hold
  `fsimg_directory_keys_t` and key-record buffers sized by the 4096-byte
  `FSIMG_DIRECTORY_KEY_BYTES`, about 12 KiB per frame and 26 KiB on the
  deepest preparation chain. Default thread stacks hold it; an embedder
  calling the library on a 16 KiB thread stack does not. The three never
  overlap on one reader, so one budget-charged buffer set owned by the
  walk, as `walk->record` already is, would serve all three.
* [Low] **EROFS cluster decode errors name no cluster**
  (`lib/formats/erofs/cluster.c`): a corrupt stream of any algorithm
  reports the check it failed ("invalid EROFS Zstandard stream is
  corrupt ...", "lz4: block end") but not the physical cluster's offset,
  which would point a user at the damage. Add it once in
  `erofs_window_fill()` for every algorithm and update the pinned
  messages in `test/erofs-integration.rb`.
* [Low] **The block_decode operation takes eight positional parameters**
  (`lib/layers/layer.h`, `xz.c`, `zstd.c`, `lib/formats/erofs/cluster.c`):
  three `size_t` and a `bool` in a row, so swapping the output length and
  the bound compiles; the zstd row also turns the window back from bytes
  into its log. A small request structure (input, output, partial,
  dictionary bytes or window log) would make the call self-describing.
  The stream decoders in `cluster.c` also take a non-const input to suit
  zlib's `next_in`; building with `ZLIB_CONST` would keep it const.
* [Low] **EROFS sequential reads of a compressed file re-read the index**
  (`lib/formats/erofs/zmap.c`): the common reader maps each 64 KiB read
  step afresh and each lookup reads one compact group, so reading the
  5 GiB LZ4 file of `e13-big5g-lz4` reads 74 MB from a 25 MB image
  ([build](docs/build.md), EROFS scale checks). Keeping the last group a
  lookup read, or mapping a whole step's clusters in one walk, would read
  the index once.
* [Low] **EROFS chunk holes extract as written zeros**
  (`lib/read/reader.c`, `lib/formats/erofs/map.c`): reader ranges are DATA
  up to the initialized length, so a chunked file's hole chunks, which
  cost no image reads, are still written by extraction, which writes 5 GiB
  for `e13-big5g-chunk1m`, a 3 MB image.
  Reporting a driver's holes as ZERO ranges would let extraction leave
  them as holes.
* [Low] **EROFS encoders are inverses by refusal lists**
  (`lib/formats/erofs/codec.c`): `erofs_zheader_encode()`,
  `erofs_xrecord_encode()`, `erofs_xlength_encode()` and
  `erofs_full_record_encode()` stay exact inverses of their decoders only
  as far as each refuses what the decoder would read differently, and
  `erofs_inode_encode()` re-decodes without comparing. Decoding each
  output and comparing it with the input would make the property hold by
  construction; `erofs_full_record_encode()` drops `partial` on a plain
  record today.
* [Low] **EROFS verification reports two advisory findings nowhere**
  (`lib/formats/erofs/verify.c`): the [format design's
  verification](specs/design-erofs.md#verification) reports the
  superblock's inode count against the reachable inodes as a difference,
  and a volume without `SB_CHKSUM` as unprotected, neither a failure; the
  common `fsimg_verify_report_t` has no field for an advisory finding, so
  the verifier checks neither. Decide whether the report gains a notes
  channel (it would serve other formats' advisory counts too) or the
  design drops both.
* [Low] **The EROFS spec model reads METABOX without judging it**
  (`test/spec/lib/fsimg_spec/erofs/rules.rb`, `witnesses.rb`): METABOX
  counts among the readable bits, but the model has no rule for the box's
  extension slot (`FSIMG_ECORRUPT` without one) or the box inode, and no
  witness sets the bit, so a model volume with the bit cannot predict open's
  result. Model the slot rule with a `metabox_without_slot` witness, or a
  minimal flat box naming a regular file.

* [Low] **EROFS verification's reload check has no test**
  (`lib/formats/erofs/verify.c` `nondirectory_verify`, `test/erofs-verify.c`):
  the reference pass reloads each non-directory and fails with "inode
  changed during verification" when its kind, link count or inode form
  differs from what its names recorded, which only an input that changes
  between the two loads can cause. No test reaches the message; a
  callback source returning a different link-count byte on the inode's
  second read would.
* [Low] **A pinned rust-fs-erofs refusal drops a fixture's whole
  comparison** (`test/erofs-integration.rb` `rust_exported_shas`): one
  failed export item raises, so `e6-xattr-pfx-packed` and the two
  `e8-lz4-compact` fixtures compare no listing, mode, time or digest with
  rust-fs-erofs, even for the files it exports; only the manifest check
  covers them. Drop just the failed items whose reason matches the pin and
  compare the rest.
* [Low] **EROFS specification model runs no verification stage**
  (`test/spec/lib/fsimg_spec/erofs/cases.rb`): `Cases::STAGES` is
  `info ls extract`; the model should classify `verify` and `verify-deep`
  as well, from link counts, ownership and the attribute rules, so rule
  witnesses exercise `fsimg W`.
* [Medium] **Interior holes extract as written zeros** (`lib/read/reader.c`
  `fsimg_reader_next_range`, `lib/extract/extract.c` `copy_content`): the
  [CLI design](specs/design-cli.md) uses sparse files where possible, and
  extraction skips the ZERO ranges the reader reports, but the
  [range query](specs/design-content.md#zero-extents) answers from lengths
  alone and reports a body with interior zero extents as one DATA range, so
  an EROFS chunk hole is delivered as zeros and written: `fsimg x` of
  `e7-chunk8k` allocates all 64 KiB of the wholly sparse `allhole`. Either
  the range query reports zero extents as ZERO ranges (it then resolves
  storage, which the design avoids), or extraction leaves all-zero blocks of
  a fresh file unwritten on its own proof, as the spool filler does. An
  owner decision, in `design-content.md` or `design-holes.md`. Holes also
  count against the output limit, so a sparse volume whose files exceed 16
  times its length needs `-l output` to extract (`test/erofs-integration.rb`
  `output_limit`).
* [Medium] **Payload verification fills every zero extent**
  (`lib/read/reader.c` `fsimg_verify_payload`): `W -d` delivers a hole in
  64 KiB zero-filled batches, one resolve each, while the zero tail past
  the initialized length is never synthesized. One 4-byte EROFS hole entry
  makes a 2^43-byte file in a 16 KiB volume, about 2^27 batches per name,
  a larger index of holes reaches 2^64 bytes, and hard links multiply it; the work and time limits are unset by default.
  A zero extent has nothing to check beyond its containment, which resolve
  checks, so verification could step over it in one unit of work. That
  needs verification to see extents rather than bytes without resolving
  twice (a held extent decodes on resolve), and the
  [content design](specs/design-content.md#zero-extents) to say so.
* [Low] **The extent index stores no zero records** (`lib/meta/extent.c`
  `extent_valid`): the [content design](specs/design-content.md#zero-extents)
  keeps zero extents in the index, coalescing them with each other, while
  the index refuses an image offset of `FSIMG_EXTENT_ZERO` as outside its
  domain. Delivery and salvage handle zero extents; no driver that builds
  an index reports holes yet. Add zero records with the first one (UDF).
* [Low] **EROFS specification model holds no compressed inode**
  (`test/spec/lib/fsimg_spec/erofs/`): the model accepts `LZ4_0PADDING` and
  `COMPR_CFGS` at open but builds no compressed file, so the map header,
  index and cluster rules of the [format design](specs/design-erofs.md#compression)
  are exercised only by `test/erofs.c` and the producer fixtures; the model
  should build full and compact indexes and derive their rule witnesses.

* [Low] **EROFS integration test classifies refusals by table alone**
  (`test/erofs-integration.rb` `refusal_of`, `compare_unlisted`): the
  verdict `rejected` or `unsupported` comes from whether a fixture is in
  `EXPECTED_CORRUPT` or `EXPECTED_REFUSALS`, not from the status the reader
  returned, so a refusal whose status changes but whose message still matches
  stays green. Return the status class from `refusal_of` and require it to
  agree with the table.

* [Low] **EROFS fragments travel as clusters** (`lib/formats/erofs/zmap.c`,
  `map.c`, `cluster.c`): `erofs_zmap` returns a fragment as an
  `erofs_cluster_t` of source `EROFS_SOURCE_PACKED`, which has no stored
  bytes, so `erofs_window_fill` must refuse it, and `extent_find` threads a
  `packed` flag whose refusal open's `packed_load` already makes
  unreachable. Return a fragment's base as its own result kind and drop the
  flag, so neither guard is needed. Fragment lookups also alternate the
  file's and the packed inode's index units through the one-NID `zcache`.

* [Low] **EROFS box reads have no guard against nested entry**
  (`lib/formats/erofs/meta.c` `erofs_meta_read`, `zmap.c` `zcache_of`): a
  box read uses the box window and `box_zcache`, which are safe only
  because a box read never needs another box read; that rests on open
  requiring the box inode to live in the primary space without a fragment.
  A reader flag set around the box branch of `erofs_meta_read`, refusing
  nested entry as `FSIMG_EINVAL`, would turn a future change that breaks
  the rule into a driver error instead of silent corruption. The cache
  could also hold by construction on its own: tag the cache's NID where a
  unit or running sum is stored (`unit_load`, `extent_run`) rather than in
  `zcache_select`, and require it to match for a hit; the box window would
  still need the guard.

* [Low] **The CLI chooses the allocation unit's noun by format name**
  (`cmd/fsimg/display.c` `format_counts_blocks`): each block-based format
  must join a name list, and a new format left off it is shown in clusters.
  A block-unit bit or unit noun in `fsimg_format_info_t` would make it hold
  by construction.

* [Low] **Spec harness oracle step can fail on EINTR** (`test/spec/`): a quick run
  under `check-asan` reported `harness_error` for
  `fat.create.cluster_count.fat16_4100`, detail `oracles: EINTR: "Interrupted system
  call"`, failing the run; its replay passes. Find the call that raises it and retry
  the interrupted call.

* [Low] **Worker latency check fails under load** (`test/worker.c`, the
  `fastest_ms < 50` check): a parallel `make check` can fail it with no defect, as
  the fastest of ten operations took 145 ms while the machine ran the suite. It
  passes alone. Compare against a measured baseline, or move it out of `make check`.

* [Low] **Quick specification profile over its ceiling** (`test/spec/`,
  `specs/design-spec-testing.md`): the design caps the quick profile at about 60 s
  added to `make check`, but `test/spec.sh` takes several minutes. Bring it back
  under the ceiling with a smoke subset, or change the ceiling.

* [Medium] **A supervision error can cut a record** (`cmd/fsimg/worker-parent.c`
  `supervise_operation`, `cmd/fsimg/main.c`): cancellation, a deadline, or a
  failure of the output relay or of polling ends supervision while the relay
  may be part-way through writing one record, and the relay is then
  stopped, so standard output can end inside that record and the final
  report follows on the same line, leaving `--json` output malformed. A
  worker's failure cannot do this, since control and raw data are read only
  while the relay is idle. Letting the relay finish its one bounded record
  within the exit grace, or starting the final report on a fresh line when
  forwarded bytes went unconfirmed, would keep every earlier record and the
  error record parseable.

* [Medium] **A failed final report exits silently** (`cmd/fsimg/main.c`
  after `fsimg_output_run`, `worker-parent.c` `observe_process`): when the
  final report's relay fails, its error replaces a successful status, and
  the stderr-only retry's own failure is discarded, so the command can
  exit 1 having written nothing but the data. One of the 5142 `x -O`
  calls, one per nonempty file, in the APFS gpt-wide qualification
  (docs/apfs-research.md, fsimg writer output) did exactly that on a loaded
  host; 15300 repeats did not, so which relay step failed is unknown. The 2-second exit grace after channel EOF is the
  likeliest trigger under load. A last fixed diagnostic written to fd 2 when
  both attempts fail, and a grace that does not fail an operation whose
  output was already confirmed, would close it.

* [Medium] **CLI relays a listing one entry at a time** (`cmd/fsimg/worker-parent.c`,
  `worker-child.c`): a listing's cost is the three-process relay, not the reader.
  `libfsimg` lists a 64 MiB ImageFS of 1.5 million empty files in about 14 CPU
  seconds, where `fsimg t` takes minutes on a loaded host, nearly all of it system
  time. Each entry is one frame: `supervise_operation` does a `poll`, a `wait4` and a
  `read` for the header and again for the payload (`read_control`), then one
  `write` to the output process, about nine context switches an entry. The cost is
  linear in entries. Frames batched in the worker, or a `read_control` that drains
  several frames per wakeup, would remove most of it; either changes the supervisor
  protocol's pacing, which is security-relevant, so it needs a small design first.

* [Medium] **Post-read source-change payload evidence** (`test/exfat.c`):
  the helper's truncation case changes its source before the next read.
  Add a backing-identity resolver that confirms bytes and then changes the
  backing file, proving the post-read stability failure keeps those bytes
  in an incomplete verification report.

* [Medium] **qemu-img VHD size check fails in an Ubuntu 24.04 container**
  (`test/containers-integration.sh.in`): qemu-img 8.2.2 reports a fixed VHD's
  virtual size from its footer's CHS geometry, failing `w-fat16.vhd: qemu-img
  info size`, while conversion to raw preserves the disk bytes. Accept the
  geometry-derived size or check the converted length instead.

* [Medium] **QNX6 verification decodes short scratch records before checking length**
  (`lib/formats/qnx6/verify.c` `owner_next`, `reference_next`): the stream can
  return a payload shorter than the local record buffer, but both cursors load
  scalar fields before rejecting the length. Check length before any decode or
  output assignment. Add malformed short-record regressions before the fix;
  no external information leak is established, but the reads consume
  uninitialized bytes and violate the scalar span contract.

* [Medium] **Container-plan contract coverage gaps** (`test/ifsboot-write.c`,
  `test/layers-write.c`): the [container-plan design](specs/design-container-plans.md)
  validation list is only partly covered. Add create-path evidence that
  ifsboot prefix reads charge the writer's session, encoder-open, emission
  and cancellation failures each followed by exactly one plan destruction,
  a retained writer plan freed after output failure and after the borrowed
  file settings are gone, and callback sinks proving a bound refusal opens
  and resizes nothing for VHD, DMG and simg.

* [Low] **A codec's allocation failure names a layer only for xz and zstd**
  (`lib/layers/xz.c`, `lib/layers/zstd.c` `memory_failed`,
  `lib/layers/gzip.c`, `lib/layers/chunks.c`,
  `lib/formats/hfsplus/compress.c`): the xz and zstd adapters name
  themselves in `error.layer` when a memory limit stops them, while the
  zlib inflaters of gzip, DMG chunks and HFS Plus decmpfs name nothing, so
  the same limit reports a layer for `.xz` and none for `.gz`. Name it in
  one place, such as a name bound to the codec memory adapter at
  `fsimg_codec_memory_init`, instead of in each adapter.

* [Low] **The job record moves ifsboot settings type-blind**
  (`cmd/fsimg/job.c` `ifsboot_fields`): the table copies `uint32_t` and
  `bool` members with `bcopy` at `offsetof` positions, so a widened member
  would truncate silently past the offset asserts. Encode the six fields
  explicitly.

* [Low] **File settings' Capsicum rights assume no zero-range query**
  (`cmd/fsimg/sandbox.c`, `lib/layers/ifsboot.c`): the input and file
  settings get no `CAP_FSYNC` because nothing asks them for zero ranges, and
  `fsimg_io_next_zero_range` on a host descriptor syncs first. A future
  copy that consults holes on a setting fails `ENOTCAPABLE` on confined
  FreeBSD only. Adopt settings as an object that never consults the host's
  hole report.

* [Medium] **Worker sanitizer exit after an error frame is lost**
  (`cmd/fsimg/worker-parent.c`): after the parser worker sends its final
  `FSIMG_FRAME_ERROR`, `finish_operation()` calls `cleanup_operation()`, which
  sends SIGTERM before the sanitizer exit status is examined. A sanitizer
  report or crash at worker exit is then killed or races with the signal, and
  the frame's verdict is reported instead of `FSIMG_ESTATE`. Wait a bounded time
  for the worker's own exit after a final frame before signalling it. Write a
  failing test first: a worker that sends an error frame and then exits with
  the reserved sanitizer status must yield `FSIMG_ESTATE`.

* [Medium] **Spilled metadata stores resize scratch on every growth**
  (`lib/meta/store.c`): once a store spills, each `fsimg_store_grow()`, one
  per appended record, runs `scratch_resize()`, whose `fsimg_io_resize()`
  calls `ftruncate(2)`. Sampling `./test-qnx6 --scale` on macOS while it
  lists a 200,000-file directory puts nearly all of the listing in that
  call, and the FAT scale case's 105-second listing likely shares the cause.
  Track a backing capacity and extend the file in larger sparse steps only
  when a growth exceeds it, while charging the logical length, so the
  scratch limit and physical-peak accounting stay exact.

* [Medium] **QNX6 and QNX4 plan rows are trusted when read back**
  (`lib/formats/qnx6/write-plan.c` `qnx6_row_get`,
  `lib/formats/qnx4/write-plan.c` `qnx4_row_get`): both decode every field
  from paged metadata storage, which may spill to untrusted scratch,
  without validating it. Audit where a row field reaches a buffer size,
  copy length or offset, and validate in the one row reader, as
  `ifs_row_get` does for ImageFS.

* [Low] **One classifier for command-line open failures**
  (`cmd/fsimg/paths.c`): `open_input`, `open_operand`, `open_settings` and
  `change_directory_error` each map `ELOOP`, `ENOTDIR` and `ENXIO` to an
  unsupported kind or an I/O failure by hand, and disagree on a regular file
  named with a trailing `/` (unsupported for `-C`, an I/O failure
  elsewhere). The image open also skips `trim_final`, so `image-link/.`
  follows a link to a directory before the kind check refuses it. Route
  every command-line open through `open_nofollow` and one failure
  classifier whose only per-site variation is the noun.

* [Medium] **UFS publication handoff** (`lib/output/publish.c`,
  `test/publish.c --identity`, `test/extract.c`): investigate deferred ctime
  changes on FreeBSD 15.1/UFS after publication. Immediate readers can reject
  unchanged payloads with `FSIMG_ESOURCE_CHANGED`; inode fsync and an atomic
  no-replace-rename prototype do not establish a stable metadata baseline.
  Retain conservative identity checks and qualify the kernel bookkeeping before
  promising immediate publication-to-reader handoff on this filesystem.

* [Low] **Source-scanner diagnostics** (`lib/source/scan.c`, `compat/host.c`,
  `test/source.c`): a socket that fails during open is reported as host I/O
  failure instead of unsupported source kind. Add a socket regression and
  classify the failure without guessing object type from `ENXIO` alone.

* [Low] **POSIX metadata simplifications** (`lib/write/catalog.c`,
  `cmd/fsimg/protocol.c`, `test/extract.c`, `test/posix.c`): give the
  kind/size rule ("link 1..`FSIMG_SYMLINK_TARGET_MAX`, directory and FIFO
  0, file any") one internal owner shared by the catalog and the wire
  validator, so QNX6
  reuses it; share one all-zero-bytes check between them; make
  `test_unsupported_kinds` in `test/extract.c` a table over selection and
  skip flag; run the format-independent capability tests in `test/posix.c`
  once rather than per format; replace `images_equal` with a whole-file or
  digest comparison. About 70 lines, no behaviour change.

* [Low] **FAT volume-label escape** (`lib/formats/fat/codec.c`,
  `lib/formats/fat/directory.c`, `test/fat.c`): verify the directory-name
  first-byte `0x05` escape for a CP437 label beginning with `0xe5`, separately
  from the BPB label field. Add a failing root/BPB label fixture before
  changing the decoder's interpretation of either field.

* [Low] **Reserved FAT entries checked at open** (`lib/formats/fat/read.c`,
  `lib/formats/fat/verify.c`, `specs/design-fat-reader.md`): header-only
  open rejects a `FAT[0]` whose low byte differs from the BPB media byte and
  a `FAT[1]` without its end-of-chain bits. Neither divergence affects
  content. Move both checks into `verify`'s reserved-entry scope, so `info`,
  `ls` and `extract` accept them while full verification stays strict. This
  follows the
  [spec-testing stage policy](specs/design-spec-testing.md#stage-policy).
  Write the failing open/verify tests first.

* [Medium] **The Linux check image repeats the CI job's environment**
  (`build-aux/linux-check/Dockerfile`, `.github/workflows/check.yml`): the
  checks themselves are one list in `build-aux/ci-check.sh`, but the image
  repeats the job's package list and runner tools, and the FreeBSD job's
  setup (packages, fatcat, spec gems) is followed by hand on a host. Run the
  CI Linux job in the same image, and give the FreeBSD setup one script.

* [Medium] **Scale RSS growth is blind to reused inherited pages on FreeBSD
  and Linux** (`test/scale.h`, `test/qnx4.c`, `test/ifs.c`,
  `test/qnx4-write.c`): each operation runs in a child forked after the
  fixture is built, and the child starts with the parent's resident pages,
  heap its allocator kept included. Allocations that land in those pages
  raise no resident count, so the 200,000-name QNX4 listing shows about
  50 KB of growth on FreeBSD against 5.4 MB charged (6 MB on macOS). An
  uncharged allocation up to the inherited heap's size would pass the
  32 MiB bound there. Run each measured operation in a freshly executed
  child (the test binary with a case argument), so nothing is inherited
  and the peak needs no baseline on any host.

* [Medium] **No check runs confinement on glibc 2.33 to 2.38**
  (`build-aux/linux-check.sh`, `.github/workflows/check.yml`): those
  releases implement `fstat()` as `newfstatat`, which the worker's seccomp
  filter denies; `check-fstat` catches a direct call but not a C library
  routine that stats a descriptor internally (`fdopendir`, stdio), and CI's
  glibc 2.39 cannot fail on either. Ubuntu 22.04 (glibc 2.35) built with a
  Landlock ABI 3 `linux/landlock.h`, as stock 22.04 headers compile
  confinement out, failed test-sandbox, test-worker and cli.sh before
  `fsimg_host_fstat` and passes after. Add that environment as a Linux
  check, which would also let `check-fstat` go.

* [Low] **GCC 11 fails the -Werror build** (`lib/source/source.c`
  `open_host_source`, `configure.ac`): Ubuntu 22.04's gcc 11 reports
  `root` and `path` as maybe-uninitialized after `read_host_record`, a false
  positive, and the build stops there, so later files are unchecked. CI and
  the platform checks build with clang. Build with gcc 11 and either
  initialize what it flags or keep -Wmaybe-uninitialized out of -Werror.

* [Low] **Project-owned build-aux helpers need three per-file lists**
  (`.gitignore`, `Makefile.am` `EXTRA_DIST`, `build-aux/check-ascii.sh`):
  autotools installs its own files into `build-aux/`, so each helper is
  re-included, distributed and ASCII-checked by name, and a new helper missing
  from one list goes unnoticed. Move the helpers to a directory autotools never
  writes, so one rule in each place covers every file there.

* [Low] **Static consumers miss the optional libraries' own dependencies**
  (`configure.ac`, `libfsimg.pc.in`): `LZMA_LIBS` (and `ZSTD_LIBS`) come
  from `pkg-config --libs`, not `--static`, and enter `Libs.private`, so a
  fully static consumer of a static liblzma that needs `-pthread` or
  `-lmd` does not get them. Record `Requires.private: liblzma` (and
  `libzstd`) when pkg-config found the library, keeping `Libs.private` for
  a library found on the default paths.

* [Low] **`check-install` does not replay feature options**
  (`build-aux/check-install.sh`): the qualification reconfigures without
  the outer build's `--with-xz`/`--without-xz` or `LZMA_*` (nor `ZLIB_*`),
  so a `--without-xz` tree qualifies an install that found liblzma. Replay
  `config.status --config` as `sanitize.sh` does.

* [Low] **Automatic selection hides a truncation** (`lib/layers/image.c`,
  `select_automatic`): with no selector, `l` or `x` on a disk whose used slots
  are all past its end reports `FSIMG_EFORMAT` "no recognized filesystem in any
  partition" without naming the cut, though `i` and `W` report it. Add the
  missing bytes to the message and keep the status, which `i` routes on.

* [Low] **HFS Plus reports no codecs** (`lib/formats/hfsplus/descriptor.c`):
  the driver decodes zlib, LZVN and LZFSE compressed files, but
  `fsimg_hfsplus_format` sets no `codecs` operation (only
  `lib/formats/erofs/descriptor.c` sets one), so
  `fsimg_format_info_t.codecs` is empty for `hfsplus` and `hfsx`. Add the
  operation, leaving out LZVN and LZFSE where the imported decoders refuse
  the host's byte order.
* [Low] **Encrypted disk images read as unrecognized** (`lib/layers/`):
  an `hdiutil create -encryption` image starts with the magic `encrcdsa`
  and no layer knows it, so `fsimg i` says "no partition table or
  filesystem recognized" (`docs/apfs-research.md`, E11). Recognize the
  magic and refuse it as `FSIMG_EUNSUPPORTED`, naming an encrypted disk
  image.

## Security residuals

* [Low] **Offer the LZFSE and LZVN defect fixes upstream** (`lib/codec/lzfse/`,
  `docs/references.md`): `fse_in_checked_flush64()`'s read past the payload,
  `fse_in_checked_init`'s unchecked `n`, `fse_in_checked_flush32()`'s misaligned
  load, the block header's pointer wrap on a 32-bit host, and LZVN `sml_m` and
  `lrg_m` accepting a distance of zero.

* [Medium] **exFAT listing cost with shared allocations** (`exfat_replay` and
  `benign_allocation`, `lib/formats/exfat/`): files and benign entries index their
  allocations when listed, without claiming them, so many entries naming one chain
  or contiguous range cost entries times clusters, with a smaller constant for a
  range. An intact 8 MiB image took 46 s and read 5.77 GB, about
  50 minutes extrapolated to 64 MiB, and `max_work` is unlimited by default. Index
  a file on its first read, as FAT and QNX6's later names do, and give benign
  allocations a claim.

* [Low] **`test-staged-verify` flake** (`test/staged-verify.c:249`): the parent's
  `setpgid(child, child)` allows `EACCES` and `ESRCH`, and failed once in a loaded
  `make -j32 check` on macOS with another errno; a rerun passed. Find which errno
  a child that already exited or exec'd gives there.

* [Low] **Shared-library export list** (`Makefile.am`, `lib/`): libfsimg
  exports every external symbol, internal ones included, so a consumer that
  declares an internal function such as `fsimg_writer_new_variant()` itself
  can call it outside the public contract; the compat host layer, such as
  `fsimg_host_private_mkdir()` and the directory-removing
  `fsimg_host_remove_directory()`, is exported too. Export only the public header's symbols
  (a libtool `-export-symbols-regex` or a symbol file, with test programs
  linking the convenience library for internals).

## Planned features

* [Low] **LZBITMAP decmpfs decoder** (`lib/codec/`,
  `lib/formats/apfs/content.c`, `specs/design-apfs.md` compression table):
  types 13 and 14 are refused as unsupported for lack of a public decoder,
  and 1394 of the 2632 regular files of E11's sealed application cryptex
  use type 14, so a macOS system or cryptex volume extracts only in part. A
  decoder needs its own design from published reverse-engineering notes, a
  clean-room implementation, a fuzz target, and those 1394 files with their
  manifest digests as the oracle.

* [Low] **Salvage ranges after interior damage** (`lib/read`, `lib/formats/`):
  deferred extension to the prefix-only [salvage policy](specs/design-salvage.md).
  Design recovery of independently located intact later ranges with explicit
  logical offsets, domain/claim checks and bounded metadata before adding
  continuation to file planning.

* [Medium] **Salvage open-check relaxation** (`lib/formats/{fat,exfat,iso9660,ifs,qnx4,qnx6}/`):
  keep opening strict under the [salvage design](specs/design-salvage.md),
  and design narrower refusal scopes from the per-reader
  [open/prepare survey](docs/todo-salvage-open-checks.md). It separates
  indispensable geometry/domain checks from recoverable system/catalog damage
  and unrelated info/verification gates, with realistic damage and lockout
  scope. ImageFS's complete catalog pass and QNX6's mandatory header pair
  offer the broadest recovery opportunities; evaluate a sole valid committed
  header and independent framed records without weakening bounds, ownership,
  resource accounting or strict full verification.

* [Low] **`--force` hint for a filesystem in a detected table**
  (`cmd/fsimg/display.c` `force_hint`): the parent does not know which step
  failed, so `-F qnx4` on a partitioned disk whose QNX4 identity is damaged
  (`no recognized filesystem in any partition`) suggests `-F qnx4/- --force`,
  which reads the whole disk as QNX4 and fails validation; `--partition N` is
  what works. `-F fat12 --partition 1` on a disk with no recognizable table
  suggests adding `--force`, which fails the same way. An error field saying
  a table was found would let the hint choose.

* [Low] **`--force` hint for layers that waive nothing**
  (`cmd/fsimg/display.c` `force_candidate`): a forced gpt, ifsboot, xz or
  zstd failing with `FSIMG_EFORMAT` still suggests `--force`, which then
  reports the same error. A per-layer fact in the registry saying whether
  the layer has a waivable identity would let the hint skip them.

* [Low] **Fuzz the assumed-identity path** (`fuzz/fat.c`, `fuzz/qnx4.c`,
  `fuzz/qnx6.c`, `fuzz/iso9660.c`, `fuzz/ifs.c`, `fuzz/container.c`,
  `fuzz/compression.c`, `fuzz/image.c`): with `--force`, bytes without a
  format's magic reach its traversal, such as any legal BPB with arbitrary
  FAT reserved entries or a QNX6 header whose byte order the CRC decides,
  and bytes without a magic reach the open of a forced mbr, vhd, simg,
  hbcifs, dmg or gzip. The fuzzers open with default options; add
  iterations forcing each filesystem (`fat12`/`fat16`/`fat32`, `qnx4`,
  `qnx6`, `iso9660`, `ifs`) with `FSIMG_READ_ASSUME_IDENTITY` and each of
  those layers with `FSIMG_IMAGE_ASSUME_IDENTITY`. exFAT has no fuzzer.

* [Low] **Native evidence for 1024-byte link targets on QNX4 and QNX6**
  (`tools/qnx/`, `docs/qnx4-research.md`, `docs/qnx6-research.md`): the
  QNX4 and QNX6 limits of 1023 bytes are the bound fsimg holds evidence
  for, not a format limit. Create a 1024-byte target on each filesystem in
  the QNX 6.5.0 guest and record whether the filesystem stores and reads
  it back; a positive result raises `max_link_target_bytes` to 1024 in the
  format designs and descriptors.

* [Medium] **End-to-end CLI tests of omitted names** (`test/cli/run.rb`,
  `test/spec/`): the omission contract is tested in the library
  (`test_omitted_names` in `test/qnx4.c` and `test/qnx6.c`) and in the CLI
  display and worker parent with fabricated results, but no test runs the
  real worker on a QNX image holding an out-of-profile name. fsimg's
  writers refuse such names, so the image needs a synthetic fixture or a
  spec-harness generator; then check `t`, `W` and `x -k` print the warning
  and the JSON `omitted_entries`, `x` without `-k` fails naming the
  rendered path, and `t -v` shows no omitted entry. The same fixture covers
  the worker's LIST and VERIFY jobs carrying a nonzero omitted count, and
  the parent's refusal of one from a CAT job (`test/worker.c` checks only a
  forged extraction count today), and a namespace collision, whose
  scratch-record path check has no test seam.

* [Medium] **More than two FATs** (`lib/formats/fat/`, `cmd/fsimg/options.c`,
  `specs/design-fat-reader.md`, `specs/design-fat-writer.md`,
  `specs/design-sizing.md`): the Microsoft specification allows any nonzero
  `BPB_NumFATs`. The reader supports one or two and reports a larger count as
  `FSIMG_EUNSUPPORTED` (`FAT_READ_TABLES` also sizes the table window); the
  writer always emits two. Design per-copy mirror checks within the bounded
  window, FAT32's four-bit active-table field, a writer setting, sizing and
  the capability record; then implement both sides and check mtools and
  `fsck.fat` behaviour with more than two tables.

* [Medium] **Manifest import and export** (`lib/source/`, `lib/extract/`,
  `lib/core/`, `cmd/fsimg/`, `fuzz/`): implement the
  [manifest design](specs/design-mtree.md). The parser, the source root
  (`fsimg_writer_add_manifest()`, `lib/source/manifest.c`,
  `lib/source/generated.c`, `test/manifest.c`) and the `c` mode's `@file`
  operand (`cmd/fsimg/paths.c`, `cmd/fsimg/worker-child.c`, `test/cli/run.rb`)
  and `x --mtree=FILE` (`lib/extract/mtree-writer.c`) exist. What remains
  is reading the manifest `x --mtree` writes with `mtree(8)` on FreeBSD and
  Linux (`test/manifest.c` checks it with bsdtar only); the refusal of an
  empty, overlong or NUL-holding link target (`record_skipped`), which
  needs a crafted image since the writers refuse such targets; FILE
  appearing between the early check and publication; the worker's failed
  close of the manifest, which no mechanism here can make fail on a regular
  file; and a staged image or
  manifest retained by a publication that is unsupported or uncertain,
  which needs a filesystem refusing hard links or a failing directory sync
  (`test/cli.c` checks only how a retained path is reported). With `-E`, a
  FILE inside the destination is refused as a non-empty destination, since
  the manifest's staging directory is made first; the targeted overlap
  message is unreachable there. An exFAT round
  trip through `x --mtree` is not byte-equal for a nonempty file of
  generated zero content: planning (`lib/formats/exfat/write-plan.c`) gives
  it an initialized length of zero but gives a host file, which its
  extracted copy is, its full length whatever holes the host reports, so
  the rebuilt image initializes it (`test_export_exfat_zero_file` in
  `test/manifest.c`). Planning a host file that is one hole as zero storage
  would close it.

* [Medium] **Extended attributes in the common entry model** (`include/`,
  `lib/source/`, `lib/read/`, `lib/extract/`, `lib/formats/apfs/`): APFS
  stores Finder information, resource forks, quarantine flags and other
  metadata as extended attributes, which the entry model cannot carry, so
  the APFS reader exposes none, marking each such entry with the
  extra-data bit, and its writer writes none, as the
  [APFS design](specs/design-apfs.md#extended-attributes) states. Design a
  bounded common representation (names, sizes, content delivery, loss
  policy, safe-extraction stance) before any format advertises it; the
  hardlink-topology item in [the QNX6 TODO](docs/todo-qnx6.md) is the
  analogous gap for links.

* [Low] **Opt-in metadata restore** (`lib/extract/`): consider an opt-in that
  applies permission bits without setuid, setgid or sticky through opened
  descriptors, directories last, and an explicit trusted-restore profile
  (owners and full modes, as `tar -p` does as root) outside the safe profile;
  either needs a security review of the worker's metadata syscalls.

* [Medium] **Additional inputs and formats** (`lib/source/`, `lib/formats/`):
  design an independent NTFS reader profile as concrete needs arise; QNX4
  is its own initiative above. Follow the
  [extension sequence](docs/implementation-plan.md#extension-sequence); each
  format needs a bounded-resource design and an independent compatibility corpus.
