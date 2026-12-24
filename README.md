# fsimg

Create, inspect, verify, and extract filesystem images and partitions without mounting them.

fsimg is a familiar tar-style interface to disk images: list a volume, read a file
to stdout, extract a directory, or build a new image from a source tree.
It runs on 64-bit Linux, FreeBSD, and macOS, with no root privileges, kernel
filesystem driver, or external filesystem utilities required for image files.

```sh
fsimg tf disk.img                         # List files
fsimg xOf disk.img /etc/motd               # Read one file to stdout
fsimg xf disk.img                         # Extract into ./disk/
fsimg cf data.img -F exfat -C files .      # Create an image from ./files/
```

## Install

With Homebrew:

```sh
brew install stass/tap/fsimg
```

From a [release archive](https://github.com/stass/fsimg/releases), which
needs C11 and C++ compilers, make and the zlib development files. Install
libzstd and liblzma (5.2.9 or later) first for zstd and xz support:

```sh
curl -LO https://github.com/stass/fsimg/releases/download/v0.2.1/fsimg-0.2.1.tar.xz
tar xf fsimg-0.2.1.tar.xz
cd fsimg-0.2.1
./configure --prefix="$HOME/.local"
make
make install
```

To build from a git checkout, see [Build](#build).

### Supported platforms

fsimg runs on 64-bit hosts only; configure refuses a 32-bit one.

| Platform | Architectures | OS sandbox |
|---|---|---|
| macOS | Apple silicon, x86-64 | Seatbelt |
| Linux | x86-64, AArch64; other 64-bit architectures without a sandbox | Landlock ABI 3 (Linux 6.2) with seccomp |
| FreeBSD | 64-bit architectures | Capsicum |

Without a sandbox backend fsimg warns and runs unconfined, unless `-S
required` asks it to refuse. CI checks macOS 15, Ubuntu 24.04 and FreeBSD.

## Features

- **One interface across formats.** Work with FAT, exFAT, ISO 9660, EROFS,
  APFS (experimental), HFS Plus and HFSX, FreeBSD UFS, littlefs, and QNX4,
  QNX6 and ImageFS filesystems using the same commands.
- **Read through the layers.** Detect supported filesystems inside GPT, MBR or
  Apple Partition Map disks, DMGs, fixed VHDs, Android sparse images, and gzip,
  zstd or xz streams.
- **Build images from files or manifests.** Choose the filesystem, size,
  label, partition scheme, and container. Use mtree manifests to set image
  ownership and permissions without changing host files.
- **Plan and reproduce builds.** Inspect sizing and metadata losses before
  writing, produce reproducible images with `-R`, and verify staged images
  before publishing them with `cW`.
- **Smallest possible images.** With `-M`, fsimg tries every cluster or
  block size the format allows, with a QNX6 inode table that just holds the
  files, and keeps the smallest volume. For 2,000 small configuration files,
  a QNX6 image shrinks from 2.6 MiB to 1.6 MiB. The result is as
  reproducible as any other build, which suits firmware and embedded images.
- **Handles huge images efficiently.** Memory use follows a budget you set
  (256 MiB by default, 16 MiB at least), not the image's size or file
  count. Large metadata spills to scratch files, and empty space is never
  scanned, so a terabyte volume costs about what its files do.
- **Security and sandboxing.** Process untrusted images in an OS sandbox
  where supported, with explicit warnings when confinement is unavailable.
  Use `-S required` to refuse unconfined operation, and set memory, scratch,
  output, and work limits. Report vulnerabilities as [SECURITY.md](SECURITY.md)
  describes.
- **Extract into a fresh tree.** Extraction never merges with existing files
  or overwrites them.
- **Use it from scripts or C.** Send a file's bytes to stdout, consume streaming
  JSON records, or embed the same readers and writers through `libfsimg`.

## Quick start

[Install fsimg](#install), then try a complete round trip with a tiny
image. No download or existing disk image is needed:

```sh
demo=$(mktemp -d)
cd "$demo"
mkdir source
printf 'hello from fsimg\n' > source/hello.txt

# Create an exFAT image, sized automatically to fit.
fsimg cf hello.img -F exfat -C source .

# Browse it and read a file without extracting it.
fsimg tf hello.img
fsimg xOf hello.img /hello.txt

# Check its structure and read all file payloads.
fsimg Wdf hello.img

# Extract into a new ./hello/ directory and compare the result.
fsimg xf hello.img
cmp source/hello.txt hello/hello.txt
```

The read command prints `hello from fsimg`; `cmp` succeeds silently.
The files remain in the temporary directory for you to explore.

The command letters follow tar: `c` creates, `t` lists, `x` extracts,
`i` reports image information, and `W` verifies. `-f` names the image.
Use `fsimg -h` for an overview or `fsimg c -h` for help with a command.

## Everyday use

### Inspect a disk or compressed image

```sh
fsimg if disk.img                         # Layers, partitions, volume details and texts
fsimg tvf disk.img                        # Long listing
fsimg tf disk.img --partition=2           # Select a partition explicitly
fsimg tf disk.img --partition=name=EFI /EFI
fsimg tf disk.img.gz                      # Gzip is detected automatically
fsimg tf disk.dmg                         # Container and volume are detected
```

Without an explicit selection, fsimg uses the one partition containing a
recognized filesystem. `fsimg i` shows the partition table even when you need
to choose a partition. Readable disk devices work too, subject to device
permissions: for example, `fsimg if /dev/disk10` on macOS. Keep the medium
stable while reading it.

### Extract just what you need

```sh
fsimg xf disk.img /documents              # Creates ./disk/documents/
fsimg xOf disk.img /documents/readme.txt > readme.txt
```

By default, extraction creates a private directory named after the image:
`disk.img`, `disk.img.gz`, and `disk.dmg` all extract into `./disk/`.
That directory must not already exist. To use an existing empty private
directory, pass `-E -C directory`.

Extraction creates regular files and directories. For a QNX image containing
symbolic links or FIFOs, use `-k` to skip those entries; add `--mtree` to record
them and their metadata for a later rebuild:

```sh
fsimg xkf rootfs.img --mtree=rootfs.mtree
fsimg cf rebuilt.img -F qnx6 -C rootfs @../rootfs.mtree
```

The manifest carries ownership, modes, link targets, and file digests that the
extracted tree alone cannot preserve. This rebuilds the tree and supported
metadata; it does not reproduce the original disk layout or bootability.

### Create a volume, disk, or container

With a source directory `files/`, choose the image you need:

```sh
# A FAT32 volume with a label and an exact size.
fsimg cf data.img -F fat32 -s 64M -L DATA -C files .

# A reproducible exFAT image, verified before publication.
fsimg cWRf data-exfat.img -F exfat -C files .

# The smallest FAT16 volume the files fit in.
fsimg cMf data-small.img -F fat16 -C files .

# A FAT32 volume inside a GPT disk, then inside a compressed DMG.
fsimg cf data.dmg -F fat32/gpt/dmg -C files .

# A gzip-compressed image.
fsimg czf data.img.gz -F exfat -C files .

# Inspect a plan without creating an image or reading file payloads.
fsimg cn -F exfat --free-space=32M -C files .
```

`-F` names layers from the inside out: `fat32/gpt/dmg` means a FAT32
filesystem in a GPT partition inside a DMG. Creation writes one partition;
the C API can compose several volumes into a disk. Images are sized
automatically unless you request an exact size with `-s`.

By default, fsimg picks the first legal geometry for the size it needs,
leaving the room a native formatter would. `-M` instead tries every open
geometry setting and keeps the one giving the smallest volume: every
cluster size for FAT and exFAT, and every block size for QNX6, with an inode
table that just holds the entries. Settings you give with `-o`, such as
`cluster=` or `inodes=`, and `--free-space` still apply, and the output is as
reproducible as any other build. `-M` conflicts with `-s`. Check the result
first with `fsimg cnM ...`, which prints the chosen cluster or block size.

A minimized image has little spare room for metadata. On FAT12 and FAT16
the root directory holds only the entries it was created with, up to a
whole sector, so a system that later adds files to the root soon finds it
full; `-o root=N` gives the root N entries, rounded up to a whole sector,
so it keeps room for more. QNX6 has almost no free inodes unless you pass
`inodes=`. A small tree may already be at the format's minimum, such as
FAT32's 65,525 clusters or exFAT's 1 MiB, and then `-M` gives the same
image.

A boot medium sometimes needs a file at a known byte offset, so firmware
can read it without a FAT driver. On FAT12, FAT16 and FAT32,
`-o place=/kernel8.img@4M` stores that file as one contiguous run starting
4 MiB into the volume; repeat it for up to 8 files. The data area then
begins at the lowest such offset, behind zero-filled reserved sectors and
the FATs, so the lowest offset must leave room for both and stay within about 32 MiB
with 512-byte sectors, and every offset must be a multiple of the cluster
size. The placement holds for the image as created: a guest that later
rewrites the file through its FAT driver may move it.

On Linux, a confined creation refuses a source tree that holds a symbolic
link, because the sandbox cannot confine reading one. Describe each link
in an mtree manifest with `type=link`, or pass `-S off` for a trusted
source; see the [command manual](docs/fsimg.1).

Creation publishes a new file and refuses to replace an existing name.
Keep source files stable during the operation. `-R` fixes ordering,
timestamps, identifiers, and padding; compressed bytes also depend on the
zlib version.

### Use pipelines and structured output

```sh
# Read a compressed image from a pipe.
cat disk.img.gz | fsimg tf -

# Write a gzip-compressed image to stdout.
fsimg cRzf - -F exfat -C files . > streamed.img.gz

# Stream a machine-readable listing.
fsimg tf disk.img --json
```

JSON output is newline-delimited, with explicit completion records. Diagnostics
and progress go to stderr; file payloads and listing records go to stdout.
Standard input and decompression use a temporary spool, bounded by
`-l spool=` (64 GiB by default). Use `-T` to choose scratch storage and
`-m` to set the library memory budget.

## Supported formats

| Filesystem | Read, create, verify, extract | Scope |
| --- | --- | --- |
| FAT12, FAT16, FAT32 | Yes | Long names and FAT short aliases |
| exFAT | Yes | Ordinary one-FAT volumes |
| QNX6 Power-Safe | Yes | Classic QNX 6.5.0 layout, either byte order |
| QNX4 | Yes | QNX 6.5.0 `dinit` layout, including long names |
| QNX ImageFS (IFS) | Yes | Either byte order; newly created bodies are nonbootable |
| ISO 9660 | Yes | Rock Ridge, Joliet and primary views; levels 1 to 3, relocated deep trees, BIOS/EFI El Torito boot catalogs |
| EROFS | Yes | LZ4, DEFLATE, MicroLZMA and Zstandard; 48-bit addressing and metadata box; creates uncompressed or LZ4 volumes |
| APFS (experimental) | Yes | Unencrypted containers, bare or in GPT, APM or DMG; selects a volume with `-o volume=` and a snapshot with `-o snapshot=`, reads sealed volumes and compressed files; creates one-volume containers that macOS checks and mounts |
| HFS Plus, HFSX | Yes | Reads volumes whose journal holds no transactions; creates clean, unjournaled volumes that macOS checks, mounts and modifies; reads files compressed with zlib, LZVN or LZFSE; a volume in an HFS wrapper reads as its embedded volume, the outer HFS volume unchecked and an initialized journal in it not supported |
| UFS1, UFS2 | Yes; UFS1 is read only | FreeBSD's little-endian volumes; reads volumes with soft updates, journaled or not, without replaying the journal, and certifies only clean ones; creates clean UFS2 volumes without soft updates or a journal that `fsck_ffs` checks and FreeBSD mounts and modifies; not in an MBR partition |
| littlefs | Yes | Version 2, disk versions 2.0 and 2.1; creates disk version 2.0 volumes, or 2.1 with `-o version=2.1`, unused space zero or, with `-o fill=0xff`, erased flash, with the device's block size given by `-o cluster=`; no times, owners, modes or symbolic links; in GPT or MBR only with an explicit partition type |

APFS is experimental: its verifier has known gaps and refuses at least one
image other tools read, some of its rules are provisional, and `fsck_apfs`
has checked the writer's output only for containers up to 8 GiB.

ISO creation writes Rock Ridge and Joliet together. `-o level=1|2|3`
selects the primary hierarchy's interchange level, default 3. `-o
boot=/bios.img` and `-o efiboot=/efi.img` select ordinary image members as
boot images; `-o bootload=N` sets the BIOS load count in 512-byte sectors,
default 4. `-o volset=`, `publisher=`, `preparer=`, `application=` (at most
64 characters of uppercase letters, digits and the ISO a-character
punctuation) and `copyright=`, `abstract=`, `biblio=` (at most 18 file
identifier characters) set the descriptor text, mirrored in Joliet; and
`-o created=`, `modified=`, `expires=`, `effective=` set the volume dates as
signed Unix epochs; nothing is changed or truncated silently. Boot files are copied unchanged: boot-information-table patching
and hybrid system areas are outside the writer profile. Names are at most
255 UTF-8 bytes and link targets at most 1023 bytes, with components at
most 255 bytes. Creation times and attributes are reported metadata losses;
required losses fail planning.
Primary names that collide after removal of an empty extension, and Joliet
names that collide under case-insensitive lookup, receive distinct aliases;
Rock Ridge keeps the exact source names.

Some consumers apply narrower conventions: affected libarchive and libisofs
readers can lose separators in Rock Ridge link targets. Libarchive
can also omit the entries
for root directories named `rr_moved` or `.rr_moved`, even when their
children remain readable. macOS libarchive Joliet listings
can decompose Unicode names. Kernel and other-tool qualification is recorded
in [the build documentation](docs/build.md#iso-9660-writer-checks).
FreeBSD's native `cd9660` kernel does not combine level-3 multi-extent files;
use fsimg or another capable reader for those files.
Reading xorriso 1.5.8 images with self-referencing Joliet parent records
fails in the Joliet view, and full verification rejects that corrupt tree.
The common entry model excludes volume-root metadata: creation uses the
format's root defaults, and extraction does not restore the original root's
owner, mode or times.

| Disk layer | Read | Create |
| --- | --- | --- |
| GPT, MBR | Yes | One partition through the CLI; multiple through the C API |
| Apple Partition Map | Yes, at 512- and 2048-byte blocks | No |
| DMG (UDIF) | Stored, zero, zlib, and bzip2 chunks | UDRO or UDZO |
| VHD | Fixed disks | Fixed disks |
| Android sparse (`simg`) | Yes | Yes |
| gzip | Files and stdin, including concatenated members | Files and stdout |
| zstd (with libzstd) | Files and stdin, including concatenated and skippable frames | Files and stdout |
| xz (with liblzma) | Files and stdin, including concatenated streams | Files and stdout |
| QNX boot image (`ifsboot`) | Raw, LZO1X, or NRV2B body | Qualified machine/compression combinations |
| Harman-Becker `hbcifs` | LZO1X ImageFS container | No |

Run `fsimg --formats` for the capabilities in your build. Container support
does not add support for the filesystem inside it: a DMG holding a filesystem
fsimg does not read, for example, cannot be listed or extracted.

fsimg creates new images and reads existing ones; it does not edit or repair
them in place. QNX support targets the layouts above, rather than every
Power-Safe or firmware variant. ImageFS boot-image creation has additional
restrictions, and `hbcifs` verification reports incomplete coverage.
See the [command manual](docs/fsimg.1) for exact profiles and limits.

## Scale

The cost of an operation grows with the files it touches, not with the
volume's capacity, and memory stays within the library budget however
large the image or the tree. Some measurements, on an Intel Mac with APFS
unless noted:

| Workload | Time | Memory |
| --- | ---: | --- |
| Create a 128 TiB exFAT image holding an 8 TiB file, under a 64 MiB budget | 0.37 s | 21 MB RSS (12 MB on FreeBSD/ZFS) |
| The same three files in a 33.5 GB volume rather than 33.5 MB | 0.31 s vs 0.015 s | 10.8 MB RSS for both |
| Read, verify and extract a 512 MiB file split into a million fragments | 47 s | 12 MB RSS under a 16 MiB budget |
| Run every CLI command on a tree of 100,000 files | - | under 30 MB for all fsimg processes together, 16 MiB budget |
| Plan an exFAT image of 10,000,000 files | 18 min | 9 MB RSS; 6.2 GB of scratch on disk |

The 128 TiB file is sparse, so the time measures planning and metadata,
not writing terabytes. See [validation and qualification](docs/qualification.md)
for how each figure is measured and what it does not claim.

## Build

Building from a checkout requires Autoconf, Automake, Libtool, make, a C11
compiler, a C++ compiler, and the system zlib development headers and library.
The zstd and xz compressions use libzstd and liblzma when configure finds
them (`libzstd-dev` and `liblzma-dev`, `libzstd-devel` and `xz-devel`,
Homebrew's `zstd` and `xz`; on FreeBSD the `archivers/zstd` port and the
base system's liblzma); without one the build is otherwise the same and
refuses to read or write that compression. liblzma must be 5.2.9 or later,
so Ubuntu 22.04's 5.2.5 builds without xz.

```sh
git clone https://github.com/stass/fsimg.git
cd fsimg
autoreconf -fi
mkdir build
cd build
../configure --prefix="$HOME/.local"
make
make install
export PATH="$HOME/.local/bin:$PATH"
```

From a release archive, start with `./configure`; generated build support is
included. Ruby 3.2 or later, Minitest and pkg-config are needed for the CLI
integration and installation checks. See [build and validation](docs/build.md)
for platform setup and test commands, and for keeping the build directory and
test scratch on a RAM disk. Compiler warnings do not stop an ordinary build;
developers and CI configure with `--enable-werror`, which makes them errors.

Installation includes the command, shared and static `libfsimg`, the public C
header, pkg-config metadata, manuals, and checked
[C examples](docs/examples.md). The runtime uses libc, host OS APIs, system
zlib and, when the build found them, the system liblzma and libzstd. The
shared library exports only the functions `fsimg.h` declares; `man libfsimg`
(COMPATIBILITY) states what 0.x releases promise about its binary interface.

## Further reading

After installation, read the manuals with `man fsimg` and `man libfsimg`.

- [Command manual](docs/fsimg.1): options, extraction rules, format profiles,
  resource limits, and failure behavior.
- [Library manual](docs/libfsimg.3) and [C examples](docs/examples.md): reading,
  creating, extracting, and supplying callback-backed file content.
- [Validation and qualification](docs/qualification.md) and
  [platform evidence](docs/platform-evidence.md): interoperability, scale,
  fuzzing, and platform checks.
- [Specifications](specs/README.md) and [open work](TODO.md): design and
  remaining work.

The CLI uses OS confinement where available; `-S required` refuses to run
without it. The backends are Landlock with seccomp on Linux, Capsicum on
FreeBSD and Seatbelt on macOS. A Linux build on x86-64 or AArch64
includes its backend only when the kernel headers declare Landlock ABI 3
(`LANDLOCK_ACCESS_FS_TRUNCATE`, Linux 6.2); with older headers, such as
Ubuntu 22.04's, the default `-S auto` warns that confinement is unavailable
and continues, and `-S required` refuses. A running kernel without Landlock
ABI 3 gets the same result
([build notes](docs/build.md)).
Verification checks supported structures and checksums; it is not a repair
operation. Failed extraction can leave an explicitly incomplete private tree.
See the command manual for recovery and publication outcomes.

## License

[BSD-2-Clause](LICENSE). Three third-party components keep their own
notices, and their license texts in [third-party/](third-party/) are
installed with the documentation: Apple's LZFSE decoder (BSD-3-Clause), the
SHA-256 implementation from FreeBSD (BSD-2-Clause) and tables generated from
Unicode data (Unicode-3.0). The [reference manifest](docs/references.md)
pins their upstream sources.
