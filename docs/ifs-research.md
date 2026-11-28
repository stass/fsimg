# QNX IFS evidence and provenance

The [IFS plan](ifs-plan.md) orders the work and the IFS format and driver
designs are the implementation contract. This record holds the native
evidence behind them: the tools that produced it, the transport between host
and guest, what each experiment showed, the structure of the PCM 3.1 and
QNX 6.5.0 boot images, and the answer to each
[evidence question](ifs-plan.md#evidence-questions). The material itself
(the VM, captures, oracle decodes and member manifests) lives outside the
repository, as described in
[the QNX6 infrastructure page](qnx6-infrastructure.md).

## Research boundary

The [QNX6 research boundary](qnx6-research.md#research-boundary) applies
unchanged. The research draft
`fsspecs/QNX_IFS_fsimg_spec.md` at commit `bebf5fe`
("the draft") supplied the questions; this record answers them from native
behavior. No `lclevy/dumpifs`, `qnxprobe`, `qnx_dumpers`, LZO or UCL source
code was read for this record. QNX 6.5.0's `mkifs` and `dumpifs` were run as
external tools; their usage text and string tables were read from the
binaries. GPL `liblzo2` and `libucl` were called through their public APIs
only, by the out-of-tree oracle below. No QNX code, startup bytes, member
file or member name enters the repository.

The surveys (`tools/qnx/decode/ifsdump.py` without `--records`) report
counts and histograms only: no names, contents, identities or timestamps.

## Sources

| Key | Source | Use |
| --- | --- | --- |
| X1 | QNX 6.5.0 x86 live CD, build 201007091524 | Native `mkifs` and `dumpifs` in the QEMU VM; `boot/fs/qnxbase.ifs`, `qnxbasedma.ifs`, `qnxbasesmp.ifs` |
| H3 | PCM 3.1 update disc v4.76, `HEADUNIT/ADR*/` | Eight SH-4 boot images (`PCM3_IFS1*`, `PCM3_Emergency*`) and the `hbcifs` image `PCM3_IFS2.ifs`; structure only |
| D | The draft, `fsspecs/QNX_IFS_fsimg_spec.md` at commit `bebf5fe` | Questions and the vendor documentation it cites |

### Vendor documentation

| Page | URL |
| --- | --- |
| `mkifs`, QNX 8.0 | <https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/m/mkifs.html> |
| `mkifs`, QNX 7.1 | <https://qnx.com/developers/docs/7.1/com.qnx.doc.neutrino.utilities/topic/m/mkifs.html> |
| `mkifs`, QNX 6.5 SP1 | <https://get.qnx.com/developers/docs/6.5.0SP1.update/com.qnx.doc.neutrino_utilities/m/mkifs.html> |
| `dumpifs`, QNX 8.0 | <https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/d/dumpifs.html> |
| `dumpifs`, QNX 7.1 | <https://qnx.com/developers/docs/7.1/com.qnx.doc.neutrino.utilities/topic/d/dumpifs.html> |
| `mount_ifs`, QNX 8.0 | <https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/m/mount_ifs.html> |
| Startup header, QNX 8.0 | <https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.building/topic/ipl/ipl_startup_header.html> |
| Startup header, QNX 7.0 | <https://get.qnx.com/developers/docs/7.0.0/com.qnx.doc.neutrino.building/topic/ipl/ipl_startup_header.html> |
| Boot script syntax, QNX 8.0 | <https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.building/topic/buildfiles/nto_script.html> |
| OS images overview, QNX 7.1 | <https://qnx.com/developers/docs/7.1/com.qnx.doc.neutrino.building/topic/os_images/images_about.html> |
| Filesystem architecture, QNX 8.0 | <https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.sys_arch/topic/fsys.html> |
| `mkxfs`, QNX 7.1 | <https://qdn.qnx.com/developers/docs/7.1/com.qnx.doc.neutrino.utilities/topic/m/mkxfs.html> |
| QNX support article "Mounting an IFS - Deep dive" (attachment needs QNX credentials; none of it is used) | <https://www.qnx.co.kr/support/knowledgebase.html?id=5011O000000xOgX> |
| System Builder, QNX 6.3 | <https://qnx.com/developers/docs/6.3.2/ide_en/user_guide/builder.html> |

### Public code, not copied

| Project | License | URL |
| --- | --- | --- |
| `lclevy/dumpifs`, Python LZO reader | BSD-2-Clause | <https://github.com/lclevy/dumpifs> |
| `abrignoni/qnxprobe`, forensic scanner | MIT; reference only | <https://github.com/abrignoni/qnxprobe> |
| `jtang613/qnx_dumpers`, `ifsdump` and `efsdump` | MIT; reference only | <https://github.com/jtang613/qnx_dumpers> |
| `askac/dumpifs`, legacy extractor with QNX-derived headers | none established; not a code source | <https://github.com/askac/dumpifs> |
| `vocho/openqnx` mirror of `sys/image.h` | QNX proprietary notice | <https://github.com/vocho/openqnx/blob/master/trunk/services/system/public/sys/image.h> |
| Harman MHI2 firmware toolkit | GPL-3.0-only; context only | <https://github.com/harman-f/MHI2-MHI2Q-MH2P-Firmware-Toolkit> |
| `ig0ist/SyncRenovation`, wrapper around vendor `mkifs` binaries | redistribution rights not established | <https://github.com/ig0ist/SyncRenovation> |
| Fox-IT `dissect.qnxfs`, QNX4 and QNX6 only | AGPL-3.0 | <https://github.com/fox-it/dissect.qnxfs> |
| NFI `qnxmount`, QNX6 and EFS only | Apache-2.0 | <https://github.com/NetherlandsForensicInstitute/qnxmount> |
| `go-compressions/lzo`, LZO1X blocks only | BSD-3-Clause | <https://github.com/go-compressions/lzo> |
| `naterator/routeros-extract`, NRV2B oracle whose NRV2B code derives from RetDec (MIT) | BSD-3-Clause project, MIT decoder; no code reuse | <https://github.com/naterator/routeros-extract> |
| Linux kernel LZO stream-format prose | GPL; prose only | <https://docs.kernel.org/staging/lzo.html> |
| Debian `ucl` source catalog, NRV2B reference implementations | GPL; no reuse | <https://sources.debian.org/src/ucl/> |

## Tool identities

QNX 6.5.0 (X1), x86, all dated 2010-07-09 and tagged `VERSION=6.5.0`
(`use -i`). `/bin/mkifs` is a symbolic link to `mkxfs`.

| Tool | Bytes | SHA-256 |
| --- | --- | --- |
| `/bin/mkxfs` (`mkifs`) | 262620 | `61ee3186d4bbe20184505cb9e16edd5f6ce4d85c6b101abe7a494a5568919a86` |
| `/bin/dumpifs` | 32745 | `d3795dc96db449b301dd779da1cd120d2a1846398ee5f132e43c98c9dabbc568` |
| `/bin/mkifsf_elf` | 20651 | `fcdaf8736c2f3c937e18f11c305b1b1174c66628f4d1553b623d6ba8628e4fb2` |
| `/boot/sys/startup-bios` | 793685 | `0effe7b1198f39b9e23b72d77eab141496f368a71779058f08298b575b319244` |
| `/boot/sys/procnto` | 872512 | `ff7280f883638f2b1c8ac3d7d81a8e9becda07c5a53f08b7ab4731fd9cb9c7a0` |

Copies are kept in `~/qnx65-vm/bin-ifs/`. `dumpifs` takes `-b`, `-m` (MD5 of
each member), `-u FILE` (an uncompressed copy), `-v`, `-x`, `-f FILE` and
`-z`. `mkifs` takes `-l`, `-n` and `-nn`, `-p`, `-r`, `-s` and `-v`. There
is no `mount_ifs`.

Buildfile attributes found by trial (`ifs-basic`, `ifs-data`, `ifs-extra`):
`mount=`, `prefix=`, `type=file|link|fifo|dir`, `uid=`, `gid=`, `perms=`,
`dperms=`, `+page_align`, `+raw`, `+bigendian`, `compress=1|2|3`,
`+compress` and `image=` are accepted; `mtime=`, `mountpoint=` and
`type=chr` are refused ("Unknown attribute", "Invalid file type").

## Oracle

`tools/qnx/oracle/oracle.c` is a black-box codec oracle: it calls
`lzo1x_decompress_safe`, `ucl_nrv2b_decompress_safe_8` and the matching
compressors through the libraries' public APIs and knows the boot-image
chunk framing. `tools/qnx/oracle/build.sh` builds it against Homebrew's
`lzo` 2.10 and `ucl` 1.03 into `~/.local/share/fsimg-oracles/ifs-codecs/`;
the binary combines GPL libraries, so it never enters the tree or the fsimg
build. Its decodes are in `~/qnx65-vm/captures-ifs/decoded/`.

Two witnesses check the oracle. Every decoded ImageFS's additive checksum is
zero and its length equals the startup header's `imagefs_size`. For X1
`qnxbase.ifs`, the ImageFS part of native `dumpifs -u` output has the same
POSIX `cksum` as the oracle's decode, 2731401004 over 3296204 bytes
(`ifs-s2-qnxbase-u2`). The H3 boot images exceed the serial transport's
budget, so their `dumpifs -u` comparison is open (below).

## Method

Captures are in `~/qnx65-vm/captures-ifs/` (`FSIMG_IFS_NATIVE`), made with
`tools/qnx/vm/capture.sh` on the 64 MiB `hd0` pre-filled with `0xAA`.

* **Building.** `tools/qnx/guest/popifs.sh GROUP` builds one group of
  experiment images in the guest's `/tmp` (a 4 MiB RAM disk) and writes each
  to `hd0` at a 512 KiB slot. Each case prints a
  `CASE slot name rc bytes cksum` line, its buildfile, `mkifs` output and
  `dumpifs -v`. Large intermediates go to `/dev/shmem`, which is RAM-backed
  and not size-limited like `/tmp`.
* **Out of the guest.** The host cuts each case out of the capture's disk
  image by slot offset and length and compares the guest's `cksum`; every
  case of every capture matched. Cut cases are kept in
  `~/qnx65-vm/captures-ifs/cases/CAPTURE/`.
* **Into the guest.** `capture.sh -i IMAGE` loads a sector-padded host image
  onto `hd0` through `load.py` (encoded size at most 3 MiB), and the guest
  command copies each case out with `dd` by offset and length.
  `tools/qnx/decode/ifsflip.py` builds such a disk of mutated copies; the
  E10 disk's twelve uncompressed copies are cut from `inputs/e10.img` by
  the slot offsets and lengths of `inputs/e10.cases` into
  `cases/ifs-e10-sense/`, named `slotNN-CASE.ifs`; `test-ifs --native`
  expects every copy but `slot00-unchanged.ifs` to fail verification. Larger
  images, such as the H3 boot images, need the stopped-VM `big.img` route of
  the QNX6 infrastructure, which this record has not used.
* **Decoding.** `tools/qnx/decode/ifsdump.py` dumps an uncompressed boot
  image or ImageFS (survey by default; `--records` and `--manifest` print
  member names and belong outside the tree), and `ifschunks.py` reports a
  compressed boot image's chunk framing without decoding.

| Capture | Experiments |
| --- | --- |
| `ifs-basic` | E1 minimal and reproducibility, E2 header, E4 kinds, E5 metadata, E9 byte order |
| `ifs-names` | E3 component lengths, depth, odd paths, parents |
| `ifs-extra` | E3 path and link-target limits, non-ASCII names; E7 LZO, UCL and big-endian LZO on a 109304-byte body |
| `ifs-data` | E6 sizes, identical contents, alignment, duplicates, a file below a file; E7 zlib |
| `ifs-e10-sense` | E10 `dumpifs` sensitivity, through `capture.sh -i` |
| `ifs-e3-extract` | `dumpifs -x` of the odd-path and duplicate images |
| `ifs-s2-qnxbase-u`, `-u2` | `dumpifs -u` of X1 `qnxbase.ifs` against the oracle |
| `e12-links` | E12 boot of records below a symbolic link: buildfiles, scripts, captures and serial transcripts; E13 reads `cAr.ifs` from it |
| `e14-gate` | E14 x86 boot gate: buildfiles, scripts, the `e14-native-n` capture, the native and rebuilt images, the negative controls and serial transcripts |
| `e8-boot` | E8 x86 boot bodies: buildfiles, scripts, the `e8-native-n2` to `n6` captures, the images, member comparisons and serial transcripts; `RECORD.txt` lists the commands |
| `ifs-tools`, `ifs-tools-mkxfs` | Tool binaries for the identities above |

## Observations

### Header (E1, E2, E9)

* The ImageFS header flags are `0x04` little-endian and `0x05` big-endian
  (`+bigendian`) in every native image; no other value occurs.
* The mountpoint is the `mount=` value; `mount=` with an empty value stores
  an empty mountpoint, as H3's `PCM3_IFS2` has. Without `mount=`, a
  nonbootable image stores an empty mountpoint (`e1-one-nn` matches
  `e2-mount-x` byte for byte) and a bootable one `/` (E12's `cAr.ifs`), the
  value of every H3 and X1 boot image. `dumpifs -v` names a nonempty
  mountpoint only. `dir_offset` is the mountpoint's NUL rounded up to 4
  (`0x5c` for `/` and for the empty mountpoint, `0x60` for `/foo`).
* The bytes between the mountpoint's NUL and `dir_offset` are zero in every
  6.5.0 image but not in H3: every H3 image has one to three nonzero bytes
  there. Padding is therefore not a closed rule.
* Mount flags, `chain_paddr` and the ten spare words are zero everywhere.
  `boot_ino[]` and `script_ino` are zero in nonbootable images.
* Nonbootable output ends exactly at `image_size`, which is a multiple of 4.
  The additive checksum over the whole ImageFS is zero in every image.
* `-n` zeroes the root record's time; `-nn` zeroes every time. Two builds
  with the same option are byte-identical.

### Record table (E1, E4, E6)

* The records tile `[dir_offset, hdr_dir_size - 4)`, and four zero bytes end
  the table, in every image. Every record length is a multiple of 4, every
  extended-attribute offset is zero, and no inode word is zero.
* The first record is always the root: a directory with the empty path,
  inode 1, mode `040755`. An empty buildfile produces only the root.
* Directories have records only when the buildfile names them with
  `type=dir`; every other parent is implicit. Directory records carry mode
  `040755` and time 0 whatever `perms=` says (`dperms=` sets the mode).
* Inodes are numbered from 2 in buildfile order. The table lists records
  other than regular files first, in reverse inode order, then regular
  files; neither the table nor the data is in path order.
* Record tails (after the payload's NUL) are zero in 6.5.0 images; in H3 the
  root record's three tail bytes are nonzero. Gaps between file data are
  zero everywhere.

### Kinds (E4, E5)

| Kind | Mode | Payload after the 24-byte prefix | Path at |
| --- | --- | --- | --- |
| Directory | `040755` | none | `+0x18` |
| Regular file | as `perms=`, default `0664` | u32 data offset, u32 length | `+0x20` |
| Symbolic link | `0121777` from the buildfile (H3: `0121555`, `0120777`, `0120555`) | u16 `sym_offset`, u16 `sym_size` | `+0x1c` |
| FIFO | `010666` | u32 0, u32 0 | `+0x20` |

Devices, named specials and sockets cannot be produced (`type=chr` is
refused). uid and gid take the full 32 bits; `perms=` takes every value from
`0000` to `7777`. File times come from the host file's time.

### Symbolic links (E4, S1)

In every link of every image, the target starts at
`path + sym_offset` with `sym_offset = path_length + 1`, is `sym_size` bytes,
and is followed by a NUL, then zero padding. Relative, absolute, dangling,
`..` and non-ASCII targets all follow it. Targets up to 1024 bytes are
accepted; 4000 bytes is refused ("File name too long").

### Names (E3)

* A path up to 1024 bytes is accepted and 1025 is refused; one component may
  use the whole length (no 255-byte component limit). Depth 200 is accepted.
* Names are stored as given: UTF-8 and Latin-1 bytes alike. A space in a
  buildfile name is refused by the buildfile parser.
* `mkifs` stores `x/../y` and `emp//ty` verbatim and strips a leading `./`
  and leading slashes. It accepts a path below a regular file (`d` and
  `d/x`) and two records with one path.
* `dumpifs -x` writes `x/../y` to `y` (the guest resolves the `..`), fails
  with status 1 on `emp//ty` ("No such file or directory") and on `d/x`
  ("Not a directory"), never creates symbolic links, and for two files with
  one path leaves the later record's bytes.

### Data (E6)

* Data follows the table at `hdr_dir_size`. Ordinary members are packed
  without alignment (offsets such as `0xc7`); `+page_align` places a member
  on a 4096-byte boundary. A zero-length file's offset is the next data
  offset.
* Identical contents are stored twice: `mkifs` does not share ranges, and
  no range overlaps in any native image.

### Compression (E7, S1, S2)

* `compress=2` (LZO) and `compress=3` or `+compress` (UCL) on a nonbootable
  buildfile produce a startup header with no startup code: version 1,
  `flags1` `0x08` or `0x0c`, machine 0, `startup_size` 260 (the header and
  a 4-byte startup checksum), followed by the chunk framing.
  `+bigendian compress=2` writes a big-endian startup header.
* `compress=1` (zlib) fails ("Error writing compression file") and leaves a
  260-byte header with `stored_size` 0, so 6.5.0 produces no zlib body.
* Chunks are framed by 16-bit big-endian stored lengths and a zero length.
  Zero padding follows the terminator up to `stored_size - 4`, and a 4-byte
  stored checksum ends the image. `stored_size` is a multiple of 4.
* Decoded chunk sizes: every non-final chunk is 65536 bytes, except that the
  H3 `PCM3_IFS1` family has pairs of 4096 and 61440. The smallest non-final
  decoded size observed is 4096; the largest stored chunk is 65059.
* The additive sum over the startup section, and over the whole stored image
  from the startup header to `stored_size`, is zero in every image, so the
  stored body's own sum is zero too.

### `dumpifs` sensitivity (E10)

`dumpifs -v` prints the stored checksum word but checks neither checksum. A
flipped byte in a record name, link target, file data, table terminator or
either trailer, a byte-swapped trailer, and out-of-range header or data
offsets all exit 0 with an ordinary listing; a flipped mode prints
"Unknown type"; a corrupted LZO chunk prints "Early end reading image
trailer". Its "Early end reading directory" line appears on almost every
well-formed nonbootable image. `dumpifs` is therefore a listing and
extraction oracle only; checksum verification has no native oracle.

### Mounting (E11)

6.5.0 has no `mount_ifs`, and `procnto` mounts only the image it boots. A
nonbootable image has no native runtime reader.

### Paths below a link at boot (E12)

**Method.** Everything is in `e12-links/`; the scripts ran from a scratch
copy of it and name that directory, so a rerun first edits their `cd`
lines. The guest's `mkifs` builds each image in `/dev/shmem/e12`
(`build.sh`) from a buildfile that starts with the attribute
`[linker="ntox86-ld -T/lib/nto.link %(h!=0, -Ttext 0x%t%)%(d!=0, -Tdata 0x%d%) -o%o %i %[M -L%^i -uinit_%n -lmod_%n%]"]`,
boots `[virtual=x86,bios +compress]` (or without `+compress`) with
`startup-bios -D8250.3f8.115200 -v` and `procnto -v`, and marks its members
`[data=copy]`. `capn.sh` prints each buildfile and `dumpifs -v`, writes the
images to `hd0` at 2 MiB slots and captures the disk; `cut.py` cuts them
out on the host and the guest's `cksum` matched. `mkfd.py` writes each
`bios.boot`-prefixed image over the boot image inside a copy of the live
CD's El Torito 2.88 MB floppy (the boot catalog's image at ISO LBA 31,
extracted as `eltorito.img`), at byte 22528, which the floppy's own loader
reads; the new image must fit the old one's `0x440 + stored_size` bytes.
`bootfd.sh` boots one floppy in a separate headless
`qemu-system-i386 -accel tcg -m 256 -drive file=fd.img,format=raw,if=floppy -boot a -serial file:ser.txt -display none -no-reboot`;
the startup's `-D8250.3f8.115200` puts the console on COM1, so the boot
script's `display_msg` lines land in the serial file, and the script waits
for its final marker (`E12-DONE`, 120 seconds at most) before stopping
QEMU. Without `[data=copy]`, a program from the image starts once and
every later start fails with
`Unable to start "cat" (2)` (`v5`, `b2`), so a script that runs a tool
twice needs it.

**Cases.** `c0` is the control. `cL` holds a link `L -> /some/dir` (an
existing directory holding the file `x`), a link `L/a` and a file `L/b`;
`cM` the same with the link last in the buildfile; `cN` a link
`N -> /nowhere` with `N/a` and `N/b`; `cD` a directory record `D` with a
link `D/a` and a file `D/b`; `cP` a link with nothing below it; `cA` all of
them in one image. `mkifs` placed `L/a` before `L` and `L/b` after it,
`M` before both `M/a` and `M/b`, and `N/a` before `N`. `cAu` is `cA`'s
buildfile without `+compress` (`flags1` `0x01` against `0x0d`), and `cAr`
is `cAu` with every record after the root reversed in the table by
`rev.py`, which keeps every record's bytes and alignment, so both
checksums are unchanged.

**Results** (`ser-*.txt`, `out-*.txt`).

* `ls -la /L` and `ls -ld /L` show only the link,
  `L -> /some/dir`; the root lists `L`, `M` and `N` as links and `D` as a
  directory.
* `ls -la /L/a`, `ls -la /L/b`, `cat /L/a` and `cat /L/b` report
  `No such file or directory`, as do the same paths below `M` and `N`.
* `cd /L` succeeds and lists `/some/dir`'s own `x`; `cd /N` fails with
  `No such file or directory`. The records stored below a link never
  appear, neither below the link nor in its target.
* Below the directory `D`, `D/a` and `D/b` list, open and read normally.
* `cA`, `cAu` and `cAr` give the same answers line for line: the result
  depends neither on the table order nor on compression, and an
  uncompressed image boots through the same floppy loader (its banner is
  `Loading IFS...done` instead of `Loading IFS...decompressing...done`).
* `dumpifs -v` lists the records below a link as ordinary table rows.

So `procnto` shadows every record whose path lies below a symbolic-link
record. Records below a regular file or a FIFO were not booted.

**Side observations, not investigated.** Implicit parents show different
times: `usr` shows the build time in `c0`; `some` and `usr` show time 0 in
`cA` and `cAu` and the build time in `cAr`; the explicit directory `D`
shows its record's time 0 throughout. The early `b1` and `b2` attempts,
whose scripts ran tools without `[data=copy]` or started a serial driver,
are kept for completeness.

### Startup and boot file sources (E13)

Where the three parts of an x86 boot image come from, read off the guest's
`/boot/sys` files and E12's `cAr.ifs` (`e12-links/`):

* **The startup header is synthesized by `mkifs`.** `startup-bios` and
  `startup-apic` are ELF executables with no startup header inside:
  `od -t x4 | grep 00ff7eeb` finds nothing. `cAr.ifs` holds the header at
  offset 1088: signature `eb 7e ff 00`, version 1, `flags1` `0x01`,
  `flags2` 0, `header_size` 256, machine 3, `startup_vaddr` `0x404d38`,
  `paddr_bias` 0, `image_paddr` `0x400440`, `ram_paddr` `0x400440`,
  `ram_size` `0x140c98`, `startup_size` `0x12530`, `stored_size`
  `0x140c98`, `imagefs_paddr` 0, `imagefs_size` `0x12e768`,
  `preboot_size` 1088, and a tail of 206 zero bytes. So `ram_size =
  startup_size + imagefs_size`, `image_paddr` is 4 MiB plus the prefix
  length (`bios.boot`'s attribute block says `default_image=4m`),
  `startup_vaddr` lies inside the startup code, `imagefs_paddr` is zero,
  and the machine value is the startup ELF's `e_machine` (3, `EM_386`; the
  H3 images' 42 is `EM_SH`).
* **The startup code is the startup ELF's first segment, linked at the
  image address.** At 1088 + 256 `cAr.ifs` carries `startup-bios`'s `.text`
  from ELF file offset 224 (the first segment, `vaddr 0x080480e0`),
  relocated: `c7 04 24 ac 75 05 08` in the ELF is
  `c7 04 24 0c fa 40 00` in the image. `mkifs` runs the buildfile's
  `[linker=...]` command to place it; the code in the image is the linked
  result, not the file.
* **The BIOS prefix is the boot file's loader, zero-padded to 4 bytes.**
  `[virtual=x86,bios]` selects `/boot/sys/bios.boot` (3642 bytes), an
  i386 ELF whose loadable segment (file offset 0, `filesz 0x583`) starts at
  the entry (offset 0x94) with the attribute block
  `[default_image=4m attr="?-bigendian" attr="linker=..." vboot=0xf0000000 +rsvd_vaddr]`
  and then `boot`; the loader code starts at file offset 326, and the
  image's prefix equals `bios.boot[326:326 + 1085]` followed by zero
  padding to 1088, byte for byte (the file's two following `.shstrtab`
  bytes are the only difference). `elf.boot` and `nobios.boot` are
  attribute-only boot files with no loader. `bios.boot`'s strings name
  `FLAGS1`, `STARTUP_VADDR`, `PADDR_BIAS`, `IMAGE_PADDR`, `RAM_PADDR`,
  `RAM_SIZE`, `STARTUP_SIZE`, `STORED_SIZE`, `IMAGEFS_PADDR`,
  `IMAGEFS_SIZE`, `STARTUP_HDR_FLAGS1_COMPRESSED` and `STARTUP_INFO_*`: the
  loader reads the header fields and fills startup info records.
* **Not reproduced:** where H3's six nonzero tail bytes come from, an SH-4
  `mkifs` or startup difference.

### x86 boot gate (E14)

The [IFS plan](ifs-plan.md)'s x86 gate for the `ifsboot` container writer
(stage 11): does a boot image the writer packages boot on x86, and under
which `ifsboot:compress` modes. fsimg's ImageFS writer refuses boot
programs and scripts, so the bootable ImageFS body is `mkifs`'s; the gate
qualifies the container, not the ImageFS writer.

**Method.** Everything is in `e14-gate/`, whose scripts name that
directory and take the fsimg checkout from `FSIMG_TREE`; `RECORD.txt`
lists the commands.

1. `gen.sh` writes three buildfiles that differ only in the boot attribute
   and in a variant letter in the boot script and the file `f`: `gu`
   (`[virtual=x86,bios]`, an uncompressed body), `gc` (`+compress`) and
   `gl` (`compress=2`, LZO). Each has E12's `[linker=...]` attribute,
   `startup-bios -D8250.3f8.115200 -v`, `procnto -v`, `[data=copy]`
   members copied from the guest (a shell, the C library and the two tools
   the script runs) and the 19-byte file `f`, and a boot script whose
   `display_msg` lines bracket a `cat` of `f`, an `ls -la /proc/boot` and
   a `ksh -c "cat /proc/boot/f && echo E14-KSH-OK"`, ending with the
   marker `E14-DONE`.
2. `build.sh` runs the guest's `mkifs -n` on each (`-n`, so that no build
   time enters the images), `capn.sh` captures them
   (`captures/e14-native-n`, with `dumpifs -v` of each) and `cut.py` cuts
   them out on the host, where each POSIX `cksum` matched the guest's.
3. `test-ifsboot-write --rebuild gu.ifs OUT MODE` ([build guide](build.md))
   makes fsimg's images: the library unwraps `gu.ifs`'s `prefix`,
   `startup` and disk sections, takes the header settings from `i`'s
   details, and wraps the disk again under `ifsboot:compress=none`
   (`fu.ifs`) and `lzo` (`fl.ifs`), under the private test control that
   lets a mode the machine table does not list be written for a trial. The
   test's own checker verifies every byte of each result, and the
   out-of-tree oracle decodes `fl.ifs`'s body to `gu.ifs`'s disk byte for
   byte.
4. `bootfd.sh` boots each image by the E12 floppy method and passes only
   when `E14-DONE` is a line of its own in the serial file within 120
   seconds. `corrupt.py` makes the negative controls: the signature's
   first byte flipped, the startup checksum word plus one, or the third
   byte of the stored body flipped. The tree's `tools/qnx/vm/bootifs.sh`
   and `tools/qnx/decode/ifscorrupt.py` do the same, and `bootifs.sh`
   repeated the `fu` and `fl` boots with the same results.

The gate has three runs: run 1 boots the native images as they are, run 2
fsimg's rebuild under `none` and run 3 its rebuild under `lzo`.

**Images.** Every image carries the same 1088-byte prefix, the same
startup code and the same header values apart from `flags1`,
`stored_size` and the startup checksum word: machine 3, `startup_size`
75056, `startup_vaddr` `0x404d38`, `image_paddr` and `ram_paddr`
`0x400440`, `ram_size` `0x13fe34`, `imagefs_size` 1235204, `flags2` and
the tail zero. The oracle decodes `gc`'s body with
UCL NRV2B (the 8-bit variant) and `gl`'s with LZO1X, 19 chunks each, to
`gu`'s ImageFS apart from the two variant letters and the ImageFS checksum
word, so 6.5.0's x86 `+compress` is UCL NRV2B.

| Run | Image | `flags1` | Bytes | SHA-256 | Serial | Result |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | `gu`, native, raw body | `0x01` | 1311348 | `adfe2d6101457ae4fa8f075c509d7def67cbf1532ed58c316653e33478e767d0` | `Loading IFS...done`, `E14-SCRIPT-START-gu`, `E14 member f of gu`, the listing, `E14-KSH-OK`, `E14-DONE` | Boots |
| 1 | `gc`, native, `+compress` | `0x0d` | 682696 | `dbbde3a881ad3cf55bfde9b92e7f29ff43558cec2fd24ea44cba4c831e2105f6` | `Loading IFS...decompressing...done`, then as `gu` with `gc` | Boots |
| 1 | `gl`, native, `compress=2` | `0x09` | 719540 | `455c7bb9d00264858b0c4d2d3736f47d4b7b388313502a84e4d8e0bd4ec21667` | `Loading IFS...decompressing...unsupported compression type`, nothing after | Does not boot |
| 2 | `fu`, fsimg, `none` | `0x01` | 1311348 | `adfe2d6101457ae4fa8f075c509d7def67cbf1532ed58c316653e33478e767d0` | As `gu` | Boots; byte-identical to `gu` |
| 3 | `fl`, fsimg, `lzo` | `0x09` | 835844 | `b2fb699e60e26f856838622c3d149ef5096bc0caa6f22a861059bf7b07f76899` | `Loading IFS...decompressing...unsupported compression type`, nothing after | Does not boot |

| Negative control | Serial | Result |
| --- | --- | --- |
| `gu`, `fu`, `gc` and `fl` with the signature byte flipped | Empty: the loader prints nothing | None reaches the marker |
| `gu` with the startup checksum word plus one | As `gu` | Boots: nothing on the boot path checks the startup checksum |
| `gu` with the third byte of its body flipped, inside the ImageFS header | `Loading IFS...done`, then a `procnto` fault report (`Shutdown[0,0] S/C/F=11/1/11`) | Does not reach the marker |

**Results.**

* An uncompressed boot image the writer packages boots on x86: the
  rebuild of `gu` under `none` is byte-identical to the native image, as
  E12's `cAu` rebuild is, and boots to the marker, its shell reading the
  member back. Machine 3 is therefore writable under `none`.
* The x86 startup does not decode LZO, whoever wrote the body: `mkifs`'s
  own `compress=2` image and fsimg's `lzo` rebuild both stop at
  `unsupported compression type`. The message is `startup-bios`'s, not the
  prefix's: the 1088-byte loader holds no such string, and `startup-bios`
  (the binary in the tool identities above) holds it beside `decompressing...` and links
  `ucl_nrv2b_decompress_8`, `_le16` and `_le32` and no LZO symbol. So E8's
  LZO question is answered for x86: rejected, and machine 3 is not
  writable under `lzo`. A compressed x86 image needs an NRV2B encoder.
* `startup-bios` does not verify the startup checksum; flipping the
  signature byte stops the boot before any output.

**Not run.** The plan's variant with a file added to the tree: the body is
`mkifs`'s, and fsimg writes no bootable bodies (owner decision 6, from
[E8](#x86-boot-bodies-e8)). `qnxbase.ifs`'s own startup and prefix were not
used; `gu`'s come from the same `startup-bios` and `bios.boot`.

### x86 boot bodies (E8)

What makes an x86 ImageFS body bootable, and which of its bytes depend on
the layout: the evidence for owner decision 6.

**Method.** Everything is in `e8-boot/`, whose scripts reuse E14's
(`build.sh`, `capn.sh`, `cut.py`, `mkfd.py`, `bootfd.sh` with the marker
`E8-DONE`); `RECORD.txt` lists the commands. `gen.sh` writes variants of
E14's uncompressed `gu` buildfile, each built with the guest's `mkifs -n`,
captured and cut out with every POSIX `cksum` matching the guest's, and
rebuilt byte-identically in a second capture. `members.py` compares each
member's bytes between two cases from the `dumpifs -v` offsets and reports
whether each differing word differs by the member's offset delta. Every
case boots by the E12 floppy method, and the transcript is read line by
line, since the script goes on after a command fails.

| Case | Change from the control | Boot |
| --- | --- | --- |
| `b0` | None: E14's `gu` with its own markers | Every command runs |
| `bA` | A 66000-byte file `pad` after the executables | Every command runs |
| `bB` | `pad` before the executables; `mkifs` still places it last | Every command runs |
| `bO` | The executables in reverse order | Every command runs |
| `bS` | 80 one-byte files, which grow the directory and move `procnto` from `0x13000` to `0x14000` | Not booted |
| `bR1` | `cat` marked `[+raw]` | Every command runs |
| `bR` | `ksh`, `ls`, `cat` and `libc.so.3` marked `[+raw]` | Every command runs |
| `bP` | `procnto` marked `[+raw]` | `Unable to load boot process '/proc/boot/procnto'` |
| `bC`, `bCB`, `bCO` | `[code=copy data=copy]`; with `pad` first; in reverse order | Every program fails with `Unable to start "cat" (84)` and the like |
| `bD` | The path `/proc/boot/f` stored twice with different contents | Every command runs |

**Results.**

* **A processed executable is its source ELF with a physical address.**
  `mkifs` strips the section headers (29 to 4 for `cat`), sets the text
  segment's `p_paddr` to `0x400000` plus the member's image offset and the
  other segments' `p_paddr` to 0, and leaves the code alone; the shared
  object `libc.so.3` also gets its data segment's image address. Members
  are page-aligned. Between `b0` and `bO`, each moved executable differs in
  one word and `libc.so.3` in two, each by exactly the offset delta.
* **`procnto` is relinked at its image address.** It is linked at
  `0xf0000000` plus its offset (`bios.boot`'s `vboot`) with `p_paddr`
  `0x400000` plus its offset, so moving it one page changes 5892 words
  (`b0` against `bS`). A raw `procnto` keeps the boot flag and does not
  load (`bP`).
* **Raw members run.** A `[+raw]` member is its source file byte for byte
  (`cksum` matches the guest's `/bin/cat`, `/bin/ls`, `/bin/ksh` and
  `/lib/libc.so.3`), stored unaligned with the flag nibble `0x0`, and `ksh`,
  `ls`, `cat` and the shared `libc.so.3` all run from `/proc/boot` (`bR`).
  `mkifs` adds no `libc.so` link for a raw shared object.
* **The flag nibble.** `0x8` marks a processed executable, `0x4` adds a
  shared object (`libc.so.3` and the `libc.so` link `mkifs` adds for it), and
  `0x2` the boot program `boot_ino[0]` names: processed `procnto` is `0xe`,
  raw `procnto` `0x2` with mode `0644`. The script record carries none.
* **The boot script is compiled.** `.script` holds one binary record per
  command, a header with the record's size followed by the command's
  strings (`cat`, `cat`, `/proc/boot/f`); it is not the buildfile's text.
* **The startup section does not depend on the body.** Between `b0`, `bA`
  and `bS` the startup code is identical apart from its checksum word;
  only the header's derived sizes change. A rebuild from the unwrapped
  program and settings reproduces an x86 startup section, as S1 shows for
  SH-4.
* **A duplicated path resolves to the later record.** `mkifs` stores both
  records (`bD`), and at boot `cat` and `ls` see the later one, the one
  `dumpifs -x` leaves.
* `code=copy` executables do not start on this x86 configuration; error 84
  was not decoded, as the live CD has no headers.

So a bootable body needs `procnto` as `mkifs` links it for its place in
that image, and a compiled boot script. The owner decided that fsimg's
ImageFS writer does not produce bootable bodies (owner decision 6).

**Not run.** An image without the BIOS prefix, and the codec variants of
E8's plan row, which E14 covers for x86.

### S1: H3 boot images

All eight have the startup header at offset 0: version 1, `flags1` `0x09`
(virtual, LZO), `header_size` 256, machine 42 (SH), `startup_size` 53512,
`preboot_size` 0, six nonzero bytes in the header tail, and the stored image
ending at the end of the file. `ram_size = startup_size + imagefs_size`.

| Property | `PCM3_IFS1` family (6) | `PCM3_Emergency` (2) |
| --- | --- | --- |
| Chunks | 278 to 294 | 120 |
| Records | 206 to 230 | 174 |
| Kinds (directory, file, link) | 1, 153 to 177, 52 | 1, 131, 42 |
| Implicit directories | 21 | 16 |
| Inode flag nibbles | `0x0`, `0x8`, `0xc`, `0xe` | the same |
| Duplicate paths (link record before file record) | 1 | 3 |
| Records below a non-directory | 2 link records below one top-level link, both before it in the table | 0 |
| Depth (components) | at most 6 | at most 4 |
| Zero-length files | 1 | 0 |

Comparing the startup sections of `PCM3_IFS1`, `PCM3_IFS1_Macan` and
`PCM3_Emergency` byte by byte locates what varies. Between the two
`PCM3_IFS1` variants only `ram_size`, `stored_size`, `imagefs_size` and the
section's last word differ, so the startup checksum is the last 4 bytes of
the startup section. `PCM3_Emergency` also differs in the header word at
`0x44` and in the NUL-separated startup command line embedded near the end
of the section (`-n48M -v -C1200,0` against `-m256M -n48M -v`); both follow
the startup build, not the ImageFS.

In all of them the mountpoint is `/`, `boot_ino[0]` is `0xe0000002` and
names exactly one regular file record by its full inode word, `script_ino`
is 3 and names one file the same way, flagged members are 4-byte aligned and
none page-aligned, and every name is valid UTF-8. `ifsdump.py`'s survey
reports 22 implied directories for the `PCM3_IFS1` family because it
counts the top-level link, a parent of the two records below it; the
derived tree has 21.

`PCM3_IFS2.ifs` begins with a 64-byte `hbcifs` header:

| Offset | Value | Meaning |
| --- | --- | --- |
| `0x00` | `hbcifs\0\0` | Identity |
| `0x08` | u32 LE 68849668 | Decoded length |
| `0x0c` | u32 LE 33575140 | Payload length, the file length minus 64 |
| `0x10` | u32 LE 32 | Unidentified |
| `0x14` | u32 LE `0x33ea4eb6` | Unidentified; neither CRC-32 nor the additive sum of the payload |
| `0x18` | `02 01 01 00` | Unidentified |
| `0x1c` | `49 4f 33 f3` | Unidentified |
| `0x20` | 32 zero bytes | |

The payload is one unframed LZO1X stream that ends exactly at the end of the
file (the oracle's safe decoder consumes all of it) and decodes to a
nonbootable ImageFS of 68849668 bytes: flags `0x04`, empty mountpoint, no boot or script
references, 336 records (2 directories, 214 files, 120 links), inode
nibbles `0x0`, `0x8` and `0xc`, nonzero header padding, data starting on a
page boundary above `hdr_dir_size`, and no duplicate paths.

### S2: X1 boot images

`qnxbase.ifs`, `qnxbasedma.ifs` and `qnxbasesmp.ifs` have a 1088-byte BIOS
prefix with `preboot_size` 1088, version 1, `flags1` `0x0d` (virtual, UCL),
machine 3, `startup_size` 75056, a zero header tail, 51 chunks (50 of 65536
decoded bytes), and the `ram_size` relation. Each ImageFS has 45 records
(1 directory, 40 files, 4 links), 2 implicit directories, zero header
padding, and the same boot and script references as H3. `dumpifs -u`
copies the image with its startup header unchanged (the compression value
stays set) and the body decoded.

## fsimg writer output

`tools/qnx/guest/qualifyifs.sh` ran the native cycle on the images
`test-ifs-write --create` builds; `tools/qnx/decode/ifsqual.py pack` put
them on one `hd0` disk, loaded by `capture.sh -i`, and `ifsqual.py
compare` judged the record. The capture is
`~/qnx65-vm/writer-captures-ifs/ifs-writer-qualify`, with the images and
manifests in `ifs-writer-qualify-cases/`; its record names the disk's
SHA-256, and the guest's `cksum` of every one of the 97 members matched the
host's. The images are not reproducible: every entry without a time of its
own, every directory included, carries the planning clock, so each image
has nonzero directory times. For each image the cycle is:

1. `dumpifs -v` and `dumpifs -m`, compared with the manifest the
   independent checker of `test-ifs-write` decodes: every record in table
   order with its offset, size, name, link target, owner, mode, inode and
   time, the header and table geometry and the mountpoint, and with the
   image itself for every file's MD5 and the trailer word;
2. `dumpifs -x` into an empty directory on a QNX4 scratch volume (a 2 MiB
   file on the RAM `/tmp`, mounted for the run), then `ls -ldn` and `cksum`
   of every path, compared with the manifest's size, cksum, mode and time
   of every file and with the extraction of the native image of step 3;
3. `mkifs -nn` of the same tree from a generated buildfile (`type=dir` for
   every directory, every owner and mode given, the contents copied off the
   disk), then steps 1 and 2 on that native image, whose listing must agree
   with fsimg's in every name, kind, size, owner, mode and MD5, apart from
   the `01000` bit `mkifs` adds (below);
4. no mount: 6.5.0 has none for a nonbootable image (E11).

| Image | Records | Content | Result |
| --- | --- | --- | --- |
| `one` | 2 | One 9-byte file | All three steps pass |
| `names` | 218 | Components of 1, 48, 49, 255, 256 and 505 bytes; two-, three- and four-byte UTF-8; a space; names differing by case; depth 201; a 991-byte path | All three steps pass |
| `limits` | 515 | A 992-byte path, a 1024-byte component and path, depth 512 | Steps 1 and 3 pass with 14 names past `dumpifs`'s record buffer; `dumpifs -x` stops with status 1 on both images at a path past the buffer, which it names with unrelated memory: on fsimg's at the depth-512 file ("Invalid argument"), on the native image at the 1024-byte name ("Filename too long") |
| `kinds` | 23 | Files of 0 to 33, 5000, 65537 and 70001 bytes, a zero source, nested and empty directories, relative, absolute, `..`, dangling, non-ASCII and 1024-byte link targets, a FIFO | All three steps pass; the 1024-byte target lies past the record buffer |
| `metadata` | 19 | Owners 0, 65535 and 2^32 - 1; modes 0000, 0644, 0755, 4755 and 7777 on files, 0000, 0700 and 7777 on directories, 0755 on a link, 0600 and 7777 on FIFOs; times 0, 2^31 - 1 and 2^32 - 1 on files and directories, 2^32 - 1 on the link, 0 and 2^31 - 1 on the FIFOs | All three steps pass |
| `data` | 11 | Files of 0, 1, 3, 4, 65535, 65536 and 65537 bytes, two with the same contents, a zero-filled file | All three steps pass |
| `empty` | 1 | The root only | All three steps pass |
| `mount-empty` | 2 | One file, the empty mountpoint | All three steps pass |
| `mount-long` | 2 | One file, a 1024-byte mountpoint | All three steps pass |
| `big-endian` | 23 | `kinds` in big-endian order | All three steps pass |

`dumpifs` accepts every image: each `-v` and `-m` run exits 0 and prints
nothing beyond its own `Early end reading directory` line, which it prints
for the native images too. Nonzero directory times, which `mkifs` never
writes, list as stored and leave `dumpifs -x` unaffected: it applies no
directory metadata. That meets owner decision 7's registration bar.

What the cycle showed about the native tools, for fsimg's and the native
images alike:

* `dumpifs` reads each record into a 1024-byte buffer and prints its path,
  and a link's target, only as far as the record's first 1024 bytes:
  1000 bytes of a directory's path, 992 of a file's or FIFO's, and 996 of
  a link's path, its NUL and its target together. Past that it prints
  unrelated memory, so `dumpifs -x` fails on such a file with "Invalid
  argument" or "Filename too long". The longest file path it shows whole
  is 991 bytes. It prints at most 512 bytes of the mountpoint.
* `dumpifs` prints the trailer word in little-endian order whatever the
  image's byte order.
* `dumpifs -x` creates no directories (an image path below a missing
  directory fails, "No such file or directory"), no symbolic links and no
  FIFOs, stops at the first failure with status 1, and restores each
  file's mode and time but not its owner.
* `mkifs` sets the `01000` bit on every file and link with an execute bit,
  whatever `perms=` says, and only `dperms=` sets a directory's mode.
* The guest's `rm -r` stops at 50 levels unless given `-l`.

## Owner decisions from this evidence

* **Duplicate paths.** The last record with a path is the entry, as
  `dumpifs -x` leaves it; earlier records with that path are shadowed:
  counted by info, reported by verification, never delivered. `procnto`
  resolves a duplicated path the same way (E8).
* **Odd paths.** A stored path with a `.` or `..` component, an empty
  component or a leading slash makes the image `FSIMG_EUNSUPPORTED`:
  `mkifs` writes such paths but fsimg does not represent them.
* **Paths below a non-directory.** A record whose path lies below the
  entry of a symbolic link, a regular file or a FIFO is shadowed, exactly
  like an earlier record of a duplicate path, whatever the table order;
  the non-directory is delivered. E12 shows `procnto` doing so for
  symbolic links; files and FIFOs were not boot-tested, and the owner
  chose the same rule for them.
* **Bootable bodies.** fsimg's ImageFS writer writes nonbootable bodies
  only. A bootable body needs `procnto` linked by `mkifs` at its image
  address and a compiled boot script (E8), and fsimg does not produce or
  modify member files. A bootable body comes from `mkifs` or an existing
  boot image, and the `ifsboot` writer packages it unchanged (E14).

## Evidence questions

| Question | Answer | Evidence |
| --- | --- | --- |
| Root record; explicit versus implicit directories; metadata of implicit parents | The root is always the first record (empty path, inode 1, `040755`, time 0 with `-n`). Only `type=dir` names get records. No native reader shows implicit parents' metadata (no mount); fsimg gives them the explicit-directory record's values: `040755`, uid 0, gid 0, time 0 | E1, E3, S1 |
| Header flags, mountpoint default, `dir_offset` padding, mount flags | `0x04` and `0x05`; empty when nonbootable, `/` when bootable; NUL rounded up to 4 with unchecked contents; zero | E1, E2, E9, E12, S1 |
| Table terminator; zero-length and zero-inode records | Four zero bytes at `hdr_dir_size - 4`; no zero-length or zero-inode record occurs | E1, S1 |
| Nonbootable output ends at `image_size`; padding contents | Yes; padding is not a closed rule (H3 has nonzero header padding and record tails) | E1, E6, S1 |
| Inode numbering, flag nibble, boot and script matching | Buildfile order from 2; nibbles `0x0`, `0x8`, `0xc`, `0xe`; references match one record's full inode word | E1, S1 |
| Conventions versus free choices | Conventions: root record first, implicit parents, 4-byte record padding, the table terminator, data after the table. Free choices: inode numbering, record order, data order and alignment | E1, E6, S1 |
| Name and path limits; non-ASCII; record length | Path at most 1024 bytes, no component limit below it; bytes stored as given; records stay far below 65535 | E3 |
| Symbolic-link layout | `sym_offset = path_length + 1`, target NUL-terminated, in every case | E4, S1 |
| FIFO, device, named-special, socket encodings | FIFO: two zero words; the others cannot be produced | E4 |
| uid, gid, mode and time limits; `-n`, `-nn` | 32-bit ids, all permission bits; times from host files; `-n` and `-nn` above | E5 |
| Duplicate content, shared ranges, hard links | No sharing by `mkifs` and none in native images; duplicate paths occur (owner decision above) | E6, S1 |
| Extended attributes | Never used | E1 to E9, S1 |
| Compression values, chunk sizing, padding after the terminator | LZO and UCL, not zlib; 65536-byte chunks with a smallest observed non-final 4096; zero padding to a 4-byte `stored_size` | E7, S1, S2 |
| Startup and stored checksum domains | Additive, over the startup section and over the whole stored image | E7, S1, S2 |
| Header tail variant | Opaque: zero in X1 and E12, six nonzero bytes in H3 | S1, S2, E13 |
| Where the startup header, the startup code and the BIOS prefix come from | `mkifs` synthesizes the header (the machine is the startup ELF's `e_machine`, `startup_vaddr` its linked entry, the sizes computed); the code is the startup ELF's first segment linked at the image address; the prefix is the boot file's loader after its attribute block, zero-padded to 4 | E13 |
| Big-endian bodies | Produced natively by `+bigendian`, nonbootable and with LZO | E9, E7 |
| Whether `dumpifs` checks checksums | No | E10 |
| Native mount of a nonbootable image | None | E11 |
| `hbcifs` header fields and checksum | Identity, decoded length and payload length identified; four fields open | S1 |
| Whether the x86 startup accepts uncompressed and LZO bodies | Uncompressed and UCL NRV2B bodies boot; `startup-bios` rejects an LZO body, `mkifs`'s and fsimg's alike, with `unsupported compression type` | E12, E14 |
| Whether a boot image the `ifsboot` writer packages boots on x86, and under which modes | Yes under `none`, byte-identical to the native raw image; not under `lzo` | E14 |
| Startup fields that change on growth; offset-dependent processed members; raw members | Only the header's derived sizes and the startup checksum word change. Processed executables differ by offset in their `p_paddr` words alone; `procnto` is relinked at its image address. Raw members are their source files and run, except `procnto` | E8 |
| Flag nibble meaning | `0x8` processed executable, `0x4` shared object, `0x2` boot program | E8 |
| How `procnto` resolves a duplicated path | The later record | E8 |
| How to boot an x86 image in QEMU | The image replaces the boot image inside a copy of the live CD's El Torito floppy, a headless QEMU boots it, and `display_msg` markers in the COM1 serial file detect the boot; a flipped signature byte is a negative control, a corrupted startup checksum is not | E12, E14 |
| How `procnto` resolves a path below a symbolic-link record | Through the link; the records stored below it are unreachable in every table order tested | E12 |

## Open evidence

* An x86 image without the BIOS prefix, which E8 did not boot.
* `dumpifs -u` copies of the eight H3 boot images, through the `big.img`
  route, before the decoder stage's gate.
* The four unidentified `hbcifs` header fields, before `hbcifs`
  verification can be complete.
* The source of the six nonzero startup-header tail bytes in the H3
  images (E13).
* Images larger than 16 MiB built natively: the guest's RAM disk limits the
  experiments to small bodies; S1 covers bodies up to 68849668 bytes.
