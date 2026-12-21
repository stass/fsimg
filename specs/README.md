# fsimg specifications

These documents define the target behavior and architecture of **fsimg**, the
filesystem image tool and C library. They are the authoritative specification.
Implementation status and sequencing belong in the implementation plan and
`TODO.md`, not in these specifications.

| Document | Responsibility |
| --- | --- |
| [Principles](principles.md) | Concise rules for choosing between designs |
| [Architecture](architecture.md) | Product scope, subsystem boundaries, shared contracts, resource budgets, and acceptance criteria |
| [C API](design-api.md) | Types, operations, ownership, state transitions, and errors |
| [Storage and algorithms](design-storage.md) | Bounded I/O, metadata scratch storage, planning, and complexity bounds for reading, verification, and emission |
| [Disk device inputs](design-device-input.md) | Finite read-only device inputs, host geometry, aligned byte reads, worker authority, and stability limits |
| [Sources and catalogs](design-sources.md) | Source identity, scanning/reopening, metadata encoding, deterministic catalog preparation |
| [Prepared directories](design-directories.md) | Directory preparation, namespace keys, common traversal and selection |
| [Logical content](design-content.md) | Logical, initialized and mapped content; common delivery; optional extent index |
| [Emission](design-emission.md) | Emission order, sink initialization, emission object, complete source copies |
| [Settings catalogue](design-settings.md) | Shared typed settings descriptions, applicability, CLI conversion, file settings, and the explicit worker transport boundary |
| [Fixed placement](design-placement.md) | Image files stored as one run at a caller-given byte offset of the volume: the guarantee, the option and catalogue row, transport, common validation, resolution against the catalog, and what each format owes |
| [Writer metadata losses](design-metadata-loss.md) | Common refusal and accounting policy, planning callbacks, and narrow timestamp conversions |
| [Container plans](design-container-plans.md) | Private immutable container state, common planning facts, encoder borrowing, and complete destruction |
| [Driver contract tests](design-driver-contract-tests.md) | Declarative test profiles, registry coverage, shared scenarios, fault injection, and independent expectations |
| [Verification helpers](design-verification-helpers.md) | Initialized-content read-through and bounded exclusive ownership runs with driver-owned reconciliation |
| [Binary primitives](design-binary-primitives.md) | Explicit scalar endian codecs and context-backed allocation for the codec libraries (zlib, optional libzstd and liblzma) with precise failure attribution |
| [Scheme planning](design-scheme-planning.md) | Scheme-owned option and identity resolution, partition metadata, and the common placement boundary |
| [Relic result generation](design-relic-generation.md) | Ordinary query results, closed per-family schemas, small AWK templates, C artifacts, and reproducible regeneration |
| [Verification policy generation](design-generated-verification.md) | Static policy derivation and generated local predicates consumed by native bounded verification algorithms |
| [Hole knowledge](design-holes.md) | The written-range record of a fresh file, the zero-range operation every I/O object answers, and the reads a transcode may spare |
| [Automatic sizing](design-sizing.md) | The default first-fit sizing policy and the minimization option, per format |
| [Security](design-security.md) | Threat model, extraction, sandboxing, publication, and adversarial tests |
| [Extraction and workers](design-extraction-worker.md) | Safe host output, bounded descriptor traversal, and worker protocol/lifecycle |
| [Salvage extraction](design-salvage.md) | Best-effort whole-volume extraction with shortened `.partial` files and skipped bad directories; no completeness or trust guarantees |
| [Filesystem formats](design-formats.md) | Format profiles and interoperability requirements |
| [FAT reader](design-fat-reader.md) | FAT geometry, name profile, traversal, content indexing, and structural verification |
| [FAT writer](design-fat-writer.md) | Deterministic aliases, bounded layout planning, geometry, metadata encoding, and emission |
| [exFAT reader and writer](design-exfat.md) | Boot integrity, bitmap allocation, embedded upcase mapping, initialized data, bounded traversal, and emission |
| [QNX6 reader and writer](design-qnx6.md) | Power-Safe layouts, snapshots, tree addressing, bounded creation/verification, automotive variants, and evidence gates |
| [QNX6 driver](design-qnx6-driver.md) | Module layout, driver state, tree walker, bitmap self-check, reservation domains, planning passes, emission order, and tests |
| [QNX4 reader and writer](design-qnx4.md) | Derived geometry, the root block, inode, link, extent-block and long-name records, closed status tables, format-owned files, the native default layout the writer reproduces, and the PCM navigation partition |
| [QNX4 driver](design-qnx4-driver.md) | Module layout, probe and open order, the one extent walker, bitmap pager, link resolution, verification, planning passes, emission order, and tests |
| [QNX ImageFS reader and writer](design-ifs.md) | The flat header and record table, the table and range rules, kinds and the one symbolic-link layout, inode flags and boot references, the additive checksum, the hierarchy derived from sorted paths with shadowed duplicates and synthesized parents, closed acceptance tables, the writer's one deterministic layout, and the PCM and live-CD bodies |
| [HFS Plus and HFSX reader and writer](design-hfsplus.md) | The volume header and geometry, forks and overflow extents, the bitmap, the three B-trees, the catalog's records, threads and closed flag tables, decomposed names and the comparators proven against macOS, attributes and the extra-data mark, hard links and format-owned folders, transparent compression, the journal policy, the wrapper, and the writer's bulk-built unjournaled volume |
| [HFS Plus driver](design-hfsplus-driver.md) | Module layout, probe and open order, the one fork resolver and node reader, thread-validated directory preparation, decoded compressed content, verification over the catalog leaf inventory, the shared bulk B-tree packer, planning and emission passes, and tests |
| [QNX ImageFS driver](design-ifs-driver.md) | Module layout, probe and open order, the single table pass, the two-sort hierarchy derivation feeding the common walker, content, verification, writer settings, planning passes, emission with the running word sum, and tests |
| [APFS reader and writer](design-apfs.md) | Containers, checkpoint selection, object maps, the shared B-tree format, volume selection, filesystem records, hashed names under Unicode normalization and case folding, holes, clones, compression, snapshots, sealed volumes, refused features, container-wide verification, the native layout the writer reproduces, and evidence gates |
| [APFS driver](design-apfs-driver.md) | Module layout, open order with identity and truncation, the one object reader and B-tree cursor, names and keys, directories and the parent rule, content resolution with zero and held extents, salvage, verification streams and the allocation merge, the bulk B-tree packer, planning passes, emission order, and tests |
| [EROFS reader and writer](design-erofs.md) | The superblock at 1024 and its CRC-32C, closed feature words, compact and extended inodes addressed by 32-byte slots, flat, inline, chunked and compressed layouts, full and compact indexes and physical clusters, packed fragments, byte-ordered directories and the parent rule, extended attributes and the extra-data mark, the 48-bit layout, the metadata box, refused external devices, ownership-by-class verification, and the writer's deterministic uncompressed, LZ4, 48-bit and metadata-box profiles |
| [EROFS driver](design-erofs-driver.md) | Module layout, probe and open order, the one metadata reader and one mapper, compressed lookups, the decode windows, directory preparation, content, verification streams, writer settings, planning passes, LZ4 measurement and encoded copies, emission and tests |
| [UFS reader and writer](design-ufs.md) | FreeBSD UFS1 and UFS2: the superblock search and claimed-location identity, derived cylinder-group geometry, closed flag and check-hash tables, volume state without replay, lazy inode initialization, the one block mapper with fragment tails and holes, directories under the parent rule, fsck-equivalent verification, the imported FreeBSD pieces, and the UFS2 writer's one layout |
| [UFS driver](design-ufs-driver.md) | Module layout, probe and open order, the geometry owner, inode fetch, the mapper and its indirect windows, directory preparation, content, verification streams, writer planning passes, emission order, and tests |
| [littlefs reader and writer](design-littlefs.md) | littlefs version 2: the superblock signature and block size discovery, metadata pairs as CRC-sealed logs, the commit scan and entry replay, skip-list files, volume state after a power loss, the list and tree comparison, and the writer's one layout |
| [littlefs driver](design-littlefs-driver.md) | Module layout, the one pair loader and its fixed table, the list walk at open, the kept search path, constant-memory pointer verification, the shared packer, emission order, and tests |
| [Compression codecs](design-codecs.md) | LZO1X, NRV2B, LZ4 block and bzip2 decoders, the LZO1X encoder, and the imported LZFSE and LZVN decoders |
| [UDF reader and writer](design-udf.md) | Recognition, anchors and redundant descriptor sequences, the three address spaces and four partition profiles, file entries and allocation descriptors with zero extents, compressed-Unicode names and the portable profile, path-component links, metadata mapping, space management, and the closed 2.01 writer profile |
| [UDF driver](design-udf-driver.md) | Module layout, the immutable volume model, probe and open order, translators built in dependency order, the one descriptor-list walker, ownership domains, directories, content, verification, writer settings, planning passes, emission and tests |
| [ISO 9660 reader and writer](design-iso9660.md) | The descriptor set from block 16, both-byte-order fields and dates, the primary descriptor's text fields and volume dates as writer settings and reported texts, the three views and their selection, directory records, dot records, file sections, path tables, primary, Joliet and Rock Ridge names, SUSP continuation, Rock Ridge entries and relocation, El Torito catalogs, ownership with sharing, closed acceptance tables, and the writer's one profile with deterministic projections |
| [ISO 9660 driver](design-iso9660-driver.md) | Module layout, probe and open order, the SUSP cursor, preparation and replay for all three views, section content, multi-walk verification with the claim sweep and path-table checks, writer settings, planning passes, emission, resource bounds and tests |
| [POSIX metadata](design-metadata.md) | Entry kinds beyond files and directories; owner, mode and change time across API, catalog, scanner, extractor and CLI |
| [Device nodes and sockets](design-device-nodes.md) | Character devices, block devices and sockets as read-only kinds; the device-number field and its per-format decoding; listing, protocol, extraction skipping and manifest records |
| [Manifests](design-mtree.md) | Creating from an mtree(5) manifest as a source root: grammar subset, generated content, host bytes beneath a content directory, keyword mapping, bounds; the manifest extraction writes |
| [Layers](design-layers.md) | Partition schemes, disk-image containers, compression, spooling and composition |
| [Optional compression libraries](design-compression-libs.md) | zstd and xz over the system libzstd and liblzma as optional integrations: build and packaging, profiles, EROFS MicroLZMA and Zstandard cluster decoding, memory and input bounds, sandbox, reproducibility, licensing, oracles |
| [Command line](design-cli.md) | Modes, bundled letters, options, stacks and settings, operands, destinations, output, and failure behavior |
| [Specification-driven testing](design-spec-testing.md) | Rule-derived valid and invalid images, per-stage expectations, the CLI runner contract, fixtures and coverage reports |
| [Style](style.md) | C conventions and readability review |
| [Implementation plan](../docs/implementation-plan.md) | Ordered work packages, dependencies, validation, and completion gates |

The principles explain priorities; the architecture owns contracts shared by
multiple subsystems. Detailed specifications own their local contracts. Resolve
contradictions by editing the owning contract and its consumers together, not
by adding exceptions elsewhere. Requirements use present tense. Examples must
obey the specified API and command syntax. Public names use `fsimg_` and C types
use `_t` typedefs.
