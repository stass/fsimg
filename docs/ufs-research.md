# UFS research and oracles

Facts about the external tools that check fsimg's UFS work, and the evidence
they produce for [the UFS plan](ufs-plan.md) and
[the format design](../specs/design-ufs.md). All of them are development
oracles: none is linked into, copied into or required by fsimg.

## Sources and licenses

* FreeBSD source at commit `975e3605ebb15cbaf5a25c1c9d1f51aed41291d0`, the
  commit the UFS design pins and the FreeBSD host's base system is built
  from (`uname -v` reports `main-n285245-975e3605ebb1`). The per-file
  licenses below were read from the SPDX tags and copyright lines of the
  host's `/usr/src`, whose `git log -1` names that commit:

  | File | License | Copyright holders named |
  | --- | --- | --- |
  | `sys/ufs/ffs/fs.h` | BSD-3-Clause | The Regents of the University of California (1982, 1986, 1993) |
  | `sys/ufs/ffs/ffs_subr.c` | BSD-3-Clause | The Regents (1982, 1986, 1989, 1993) |
  | `sys/ufs/ffs/ffs_tables.c` | BSD-3-Clause | The Regents (1982, 1986, 1993) |
  | `sbin/newfs/mkfs.c` | BSD-3-Clause | Networks Associates Technology, Inc. (2002); The Regents (1980, 1989, 1993) |
  | `sbin/fsck_ffs/dir.c`, `fsutil.c`, `globs.c`, `inode.c`, `main.c`, `pass1.c`, `pass1b.c`, `pass2.c`, `pass3.c`, `pass4.c`, `pass5.c`, `setup.c`, `utilities.c` | BSD-3-Clause | The Regents (1980, 1986, 1993) |
  | `sbin/fsck_ffs/ea.c` | BSD-3-Clause | Poul-Henning Kamp (2002); Networks Associates Technology, Inc. (2002) |
  | `sbin/fsck_ffs/gjournal.c` | BSD-3-Clause AND BSD-2-Clause | Pawel Jakub Dawidek (2006); The Regents (1982, 1986, 1989, 1993) |
  | `sbin/fsck_ffs/suj.c` | BSD-2-Clause | Jeffrey W. Roberson (2009, 2010) |
  | `usr.sbin/makefs/ffs.c` | BSD-4-Clause | Wasabi Systems, Inc. (2001); The Regents (1982, 1986, 1989, 1993) |

  The plan's [imported code](ufs-plan.md#imported-code) rules and the format
  design decide what, if anything, is copied. `usr.sbin/makefs/ffs.c`'s
  BSD-4-Clause license carries the advertising clause.
* The FreeBSD kernel's UFS driver is exercised through `md(4)` mounts on the
  FreeBSD host only.

## Tool identities

### FreeBSD host

* `freebsd-version -ku`: `16.0-CURRENT` for both kernel and userland.
  `uname -v`: `FreeBSD 16.0-CURRENT #0 main-n285245-975e3605ebb1: Mon Apr 20
  16:25:21 PDT 2026`, kernel configuration `GENERIC-NODEBUG`, amd64. A
  fixture's `versions.txt` keeps the whole line, which ends in the kernel
  builder's `user@host:` object directory.
* Base-system tools, by SHA-256 of the installed binary. `capture.rb`
  records the same list in every fixture's `versions.txt`, so a fixture made
  after a host update shows the change:

  | Tool | SHA-256 |
  | --- | --- |
  | `/sbin/newfs` | `e5c6d33c89ea5acc378edf0e164d564ccfcffdd0aba00be0753fbec8ac30676a` |
  | `/usr/sbin/makefs` | `48a81352640f53400f51e16cc8f231cfecd5e09fb0f8aee409a2af6b9f0d5c1b` |
  | `/sbin/fsck_ffs` | `25bcd2f6c4a62a72553e913531156a53d3b6c242d7645aebcdfe0949d1c20de6` |
  | `/sbin/dumpfs` | `be5560ed73f9ad9ded22aa0584797320297d297f6308e034b305fc657f098020` |
  | `/sbin/ffsinfo` | `743fa5406f68aa0639c982e5596cbd04805403f3957183f49e0de9a82459ee19` |
  | `/sbin/tunefs` | `5509479ebec2a7e108adf63077b0bb249378f41521461ce66feb2f7355dd4d63` |
  | `/sbin/growfs` | `aaf6c81c3ae9532a52d868fd2c799b6fbedfc1a3ff0690fc3d63470e2d2b643e` |
  | `/sbin/mksnap_ffs` | `83f463fadf1f680228f63cd6f655be35cde0179ba667f57814e61ed2ff245dc9` |
  | `/sbin/fsdb` | `0a6f88f36a31cfef21c7aac090ed392ecd1bf6d627e21f237c793caaaec49014` |
  | `/sbin/mdconfig` | `e223d41b4c1462b3e62fa2572be872f1e234c6609b244f26b96f8641944e1934` |
  | `/sbin/mount` | `5b842f397642e0276933b64f7f3cc6a4cb3e8f711b8160313141f2a0caa78cf2` |
  | `/sbin/umount` | `21af6b2c8ed5167e6b65768baf78504ef26d8bb3e6c2eb105dbeef19f1affcf9` |

* Ruby 4.0.7 (`/usr/local/bin/ruby40`) runs the capture tools; they keep to
  the project's Ruby 3.2 floor. `sudo` 1.9.17p2 runs `md.sh`'s privileged
  commands non-interactively (`sudo -n`).
* `fsck_ffs -n -f`, `dumpfs` and `dumpfs -m` read an image file directly
  and need no root when the file is readable. `fsck_ffs` prints
  `IS NOT A DISK DEVICE` and `CONTINUE? yes` for a regular file and then
  checks it normally.
* `mdconfig -a -t vnode -f PATH` records the resolved real path of `PATH`,
  and `mdconfig -lv` prints it in the fourth tab-separated column. A
  vnode-backed unit can be grown in place: extend the file with `truncate`,
  then `mdconfig -r -s BYTESb -u UNIT`. Listing units needs root
  (`/dev/mdctl` is not readable by other users).
* `stat -f '%.9Fm'` prints a time as `SEC.NSEC`, with `SEC` the
  `tv_sec` value and `NSEC` added to it: 1.5 seconds before the epoch is
  `-2.500000000`.
* `lsextattr -q` prints nothing for a file without attributes, so its output
  for several files cannot be paired with the files; the record lists each
  entry on its own. Under UFS2 it fails on a character device; under UFS1
  it fails on every entry.
* An image that the kernel has mounted carries the mount point in the
  superblock's `fs_fsmnt`. For images made through `md.sh` that is the
  run's random `$RUN/mnt` path, so such images are not byte-reproducible
  even apart from their timestamps.

### Capture tools

`tools/ufs/md.sh` is the only tool that runs `sudo`. It copies an image (or
creates a sparse file of a given size) into a fresh run directory made with
`mktemp -d` under `$TMPDIR`, attaches that copy with `sudo mdconfig -a -t
vnode -f` at a unit number it picks first, and runs step lines read from a
file or its standard input: `newfs`, `tunefs` and `growfs` on its unit (with
`-p INDEX`, on partition INDEX of the unit, which GEOM finds in the image's
partition table, and the mount steps use that partition too),
`resize`, `mount ro|rw` with a fixed list of UFS mount options (`acls`,
`nfsv4acls`, `userquota`, `groupquota`, `noatime`, `async`, `sync`,
`noexec`, `nosuid`, `nosymfollow`; `mount(8)` would run a program that `mountprog=`
names), `umount`, `root COMMAND` (a root shell in the mount point, for `mknod`,
`chown`, `chflags`, `setfacl`, `setextattr`, `mksnap_ffs` and kernel file
operations), `record FILE` (the mounted tree's `find`, `stat`, SHA-256,
link targets and extended attributes) and `copy FILE` (the image as it is,
the live state while mounted). Every privileged command after the attach
runs in one root shell that opens the unit, checks with `mdconfig -lv` that
it is backed by the copy, and runs the command while still holding the unit
open: an open `md` unit cannot be detached without force, so the unit
checked is the unit acted on. Its own detach checks the backing file the
same way before each attempt but holds nothing, so it is a plain
`mdconfig -d` that the kernel refuses while a mount, swap or GEOM consumer
uses the unit. No step takes
a device name. On exit, failure, `SIGINT`, `SIGTERM`, `SIGHUP` or
`SIGPIPE` it unmounts its unit and detaches it under the same rules, then
removes the run directory; when a unit or mount remains it keeps the
directory, names it and exits non-zero. Its header comment gives the full
interface.

Both trust boundaries are the operator's. A `root` step is a root shell, so
a recipe is reviewed like a root shell script before it runs, and the
`sudoers` rule that lets `md.sh` work grants unrestricted root: "only
`md.sh` runs `sudo`" is a project rule, not something `sudoers` enforces. A
`mount` step mounts the image in the host's kernel, which other work
shares, so the operator checks an image from a writer under test with
`fsck_ffs -n` before a recipe mounts it; `md.sh` does not.

`tools/ufs/capture.rb NAME RECIPE` builds one fixture under
`$FSIMG_UFS_FIXTURES/NAME` (never overwriting; it builds in `NAME.tmp-PID`
and renames last). A recipe starts with `size SIZE` (a fresh sparse image
for `newfs`) or `makefs ARG...` (unprivileged `makefs -t ffs`, from a
source tree that `tree COMMAND` lines build as the user); every other line
is an `md.sh` step, and `copy` takes the fixture's image at that point
instead of after the last step. The fixture holds the image, the recipe,
the commands with `$FIXTURE`, `$RUN` and `$MD` standing for host names,
their output, the tool identities, the image's SHA-256, `dumpfs` and
`dumpfs -m` output, `fsck_ffs -n -f` output on a copy with its exit status,
and a manifest of the tree that a second `md.sh` run records through a
read-only kernel mount of the finished image. Large images stay sparse:
`md.sh` creates them with `truncate` and copies them with `cp`, which keeps
holes on the host's ZFS (a 1 TiB sparse file copies to 512 bytes of
allocation).

Example, on the FreeBSD host:

```sh
cat >e5-kinds.recipe <<'EOF'
size 64m
newfs -O2
mount rw
root mkdir d; echo hello >d/f; ln d/f d/h; ln -s f d/s; mkfifo d/p
root mknod d/c c 200 70000; chown 70000:5 d/f; setextattr user note abc d/f
EOF
FSIMG_UFS_FIXTURES=~/ufs-fixtures ruby tools/ufs/capture.rb e5-kinds e5-kinds.recipe
```

A live-state recipe sets the volume up, writes under a read-write mount and
takes `copy` while still mounted:

```sh
size 64m
newfs -O2 -U
tunefs -j enable
mount rw
root mkdir d; printf 'live\n' >d/f; mksnap_ffs .snap/s1
copy
```

The kernel mounts such a copy (soft updates with journaling and a
snapshot) read-only for the manifest; what `fsck_ffs -n -f` reports on
copies like it is E7's evidence.

`tools/ufs/qualify.rb [-p INDEX] NAME IMAGE TREE` qualifies one image that
fsimg wrote from TREE (a GPT disk with `-p`) and writes its record to
`$FSIMG_UFS_QUALIFY/NAME`, holding no image. Its checks run in order and
the first failure ends the run: `fsck_ffs -n -f` on the volume, which must
print nothing beyond its headings and summary line (for a GPT disk, both
headers must pass the checks GEOM's `g_part_gpt.c` applies, sit at LBA 1
and the disk's last LBA naming each other, and match, with equal entry
arrays, so GEOM uses the primary and fsck checks the range it mounts); a
read-only `md.sh` mount, whose manifest must
equal TREE's (kind, permissions, owner, size, modification time to the
nanosecond, link count, SHA-256, link target) apart from the root
directory, which fsimg makes itself, and directory sizes and link counts,
which are checked against the subdirectories instead, with every file flag
0; then, and only then, a read-write `nosymfollow` mount whose root step
removes the largest file, appends to another, and creates, appends to and
removes files under `./qualify`, and whose manifest must hold exactly the
expected contents; `fsck_ffs -n -f` again on the result; and fsimg `W` and
`t --json` on it, the JSON listing ending in one complete summary and
naming exactly the read-write manifest's paths. Gating the
read-write mount on the read-only comparison means the root step's paths
are plain files beneath plain directories of the image. Its header comment
lists the record's files.

`tools/ufs/qualify-linux.sh [-p INDEX] IMAGE`, run on macOS, prints the same
manifest lines from a read-only mount through the Linux `ufs` driver in the
colima VM below, so a record's `ro.txt` and its output compare with `diff`.
It feeds `tools/ufs/qualify-linux-vm.sh` to the VM's shell, which attaches
the image with `losetup -r` (`-P` for a partition), mounts it with
`-t ufs -o ro,nosuid,nodev,noexec,ufstype=ufs2`, and runs the mount, the listing and the
release under the VM user's passwordless `sudo -n`; a release step that
fails fails the run. The privileged `find` walks the mount itself and
hashes each regular file through `-exec` on the path it reached, so no
name from the image is read back as a path, and an entry whose name or
link target holds a tab or newline fails the run rather than forge a
manifest line. That VM is the disposable Linux check VM; on the FreeBSD
host only `md.sh` runs `sudo`.

## Other oracles

### Linux kernel ufs driver (colima VM)

The Linux check container runs under colima (profile `default`, x86_64,
Docker runtime); the VM is reached with `colima ssh`. The container shares the
VM kernel, so the driver is in the VM.

    $ colima ssh -- uname -r
    7.0.0-38-generic
    $ colima ssh -- grep CONFIG_UFS /boot/config-7.0.0-38-generic
    CONFIG_UFS_FS=m
    # CONFIG_UFS_FS_WRITE is not set
    # CONFIG_UFS_DEBUG is not set

The stock 6.8.0-117-generic kernel in the same VM has the same settings.
`/lib/modules/7.0.0-38-generic/kernel/fs/ufs/ufs.ko.zst` exists. The VM user
(uid 501) has passwordless sudo. `sudo -n modprobe ufs` returns 0 and `ufs`
then appears in `/proc/filesystems`. The driver is read-only by
configuration (no UFS_FS_WRITE).

Read-only loop mount, run inside `colima ssh` (macOS home is visible in the VM
at the same path):

    sudo -n mount -t ufs -o ro,loop,ufstype=ufs2 IMAGE MNT   # UFS2
    sudo -n mount -t ufs -o ro,loop,ufstype=44bsd IMAGE MNT  # UFS1
    sudo -n umount MNT

Tested on four images built by the Linux makefs below (UFS2 LE, UFS1 LE,
UFS2 BE, UFS1 BE, 16 MiB, tree of a.txt, sub/b.txt, 100000-byte random
big.bin, symlink link). All four mounted; `find` listed all five entries, and
`sha256sum` of a.txt (5891b5b5...be03) and big.bin (4b7ea8cc...64c4) matched
across all four. The kernel driver reads big-endian images (ufstype=ufs2 and
44bsd both autodetect byte order).

### kusumi/makefs

Source: https://github.com/kusumi/makefs, commit
`607449619ef5f85b6a2b282e16182e342fdebeaa` (committed 2026-04-30), cloned to
`~/.local/share/fsimg-oracles/makefs/src`. README platforms: Linux, Cygwin,
FreeBSD, NetBSD, OpenBSD, DragonFly BSD. macOS is not supported.

macOS build (fails):

    cd src && make -j8 USE_HAMMER2=0 USE_EXFAT=0

Errors (log: `makefs/build-macos.log`): `st_ctim/st_atim/st_mtim` missing from
`struct stat` (msdosfs), `__uintptr_t` undeclared (cd9660 / mtree), missing
`uid_from_user`, `gid_from_group`, `pwcache_*` declarations. No macOS binary
was produced and none was patched.

Linux build (works), in an ubuntu:24.04 container with a bind mount of
`~/.local/share/fsimg-oracles/makefs` at `/m`, gcc 13.3.0:

    apt-get install -y build-essential git libssl-dev uuid-dev
    git clone /m/src /tmp/b && cd /tmp/b
    make -j8 USE_HAMMER2=0 USE_EXFAT=0
    cp src/usr.sbin/makefs/makefs /m/bin-linux/makefs

The VM itself lacks OpenSSL headers, so the build is done in the container.
The resulting x86_64 ELF is `makefs/bin-linux/makefs` (usable only inside
Linux containers, for example `docker run -v ...:/m ubuntu:24.04
/m/bin-linux/makefs ...`; it needs libssl3 and libuuid1 at runtime). The
`makefs/bin` directory is empty because no macOS binary exists.

Smoke test, inside the container, tree `t` as above:

    makefs -t ffs -s 16m -o version=2 ufs2.img t
    makefs -t ffs -s 16m -o version=1 ufs1.img t
    makefs -t ffs -B be -s 16m -o version=2 ufs2-be.img t
    makefs -t ffs -B le -s 16m -o version=1 ufs1-le.img t
    makefs -t ffs -B be -s 16m -o version=1 ufs1-be.img t

All five exit 0. UFS1 output: 1 cylinder group, 32768-byte blocks, 4096-byte
fragments, 2048 inodes. `-B be` is supported and takes effect: the UFS2
superblock magic at byte 66908 is `19015419` (little-endian 0x19540119) in
ufs2.img and `19540119` in ufs2-be.img; the UFS1 magic at byte 9564 is
`00011954` in ufs1-be.img. Images are in `makefs/out/`:

    sha256 0ecf64eb2d84c543675da2915619f2bc1f03eefbecfc6afa31ff9a19fc340b80  ufs2.img
    sha256 d8e9f8cdc213f564db0b75ab94615b819ed707d4044079228b442e9257ae73b8  ufs1.img
    sha256 cc0be34f7cfac413de3c93c338553eeeebb5a32c2ef36deada3e9680fe2cef3b  ufs2-be.img
    sha256 7afd1e2822172d14b3c539f720edbbfcba8711ebae3d521b7dba8c623efbd567  ufs1-be.img
    sha256 9eebb4a0cf94ef3f9a02fda0aff3735365076c8d0786a442924ed37a2fea3bb4  ufs1-le.img

(The random big.bin differs per run, so the hashes are not reproducible from a
fresh tree.)

### FreeBSD fsck_ffs on the images

Host: FreeBSD 16.0-CURRENT, `/sbin/fsck_ffs`, unprivileged, own temp dir
under /tmp (deleted afterwards); `/usr/sbin/makefs` is also present there.
Command: `fsck_ffs -n -f IMG` (prints "IS NOT A DISK DEVICE / CONTINUE? yes"
for a plain file, then proceeds; exit 0).

- ufs2.img: phases 1-5 clean; "6 files, 29 used, 3898 free (2 frags, 487
  blocks, 0.1% fragmentation)". Only message beyond phases: "UPDATE FILESYSTEM
  TO TRACK DIRECTORY DEPTH? no" (a flag-upgrade prompt, not an error).
- ufs1.img and ufs1-le.img: phases 1-5 complete; "6 files, 29 used, 3978 free
  (2 frags, 497 blocks, 0.0% fragmentation)"; six "SETTING DIRTY FLAG IN
  READ_ONLY MODE" lines in phase 1 (one per file/directory inode; fsck_ffs
  notes dirty-flag state in -n mode). Exit 0.
- ufs2-be.img and ufs1-be.img: "UFS superblock failed due to endian mismatch
  between machine and filesystem / I/O error reading a usable superblock".
  FreeBSD fsck_ffs does not read byte-swapped images, so it cannot serve as an
  oracle for big-endian output. The Linux kernel mount above can.

`sudo -n fsck_ffs` also works on the host and gave the same result for the two
images tried; root is not needed.

### NetBSD guests

No NetBSD guest or VM is available on the development hosts, and none was
installed. E9 therefore uses `kusumi/makefs`, which carries NetBSD `makefs`'s
FFS producer, for the NetBSD-style little- and big-endian images; NetBSD
`fsck_ffs` and a NetBSD WAPBL volume are unavailable, so the WAPBL
discrimination stays on the design's safe default.

## Per-experiment observations

One section per experiment E1 to E11 of [the plan](ufs-plan.md), naming its
fixtures. Every fixture lives in `$FSIMG_UFS_FIXTURES` on the FreeBSD host,
as `image.ufs` with its `recipe.txt`, `versions.txt` and, where captured,
`manifest.txt`, `dumpfs` output and `fsck.txt`. The development host keeps
copies of the small fixtures and the text files of the others; images of 64
MiB and more, and the sparse images, stay on the FreeBSD host. The stage
yields 92 fixtures plus two old-release specimens. In this section "ui" is
`ufsinspect.rb`, "fsck" is `fsck_ffs -n -f`, and `di_blocks` counts 512-byte
sectors. Unless a recipe says otherwise a fixture is `newfs` with default
options on a sparse 64 MiB image, so a plain `newfs -O2` volume has 32768-byte
blocks and 4096-byte fragments. Every fixture below passes fsck with exit 0
and ui with no `problem:` line, except where the text names the finding.

### E1 Geometry

Fixtures, all made with `md.sh` and `newfs` unless noted:

* Sizes: `e1-o2-min` (320 KiB, `-O2`), `e1-o1-min` (256 KiB, `-O1`),
  `e1-o1-224k-invalid` (224 KiB, `-O1`), `e1-o2-64m`, `e1-o1-64m`,
  `e1-o2-1g`, `e1-o1-1g`, `e1-o2-4t` (4 TiB sparse, `-O2`).
* Block and fragment pairs, 64 MiB `-O2 -b B -f F`: `e1-o2-b4096-f512`,
  `-b4096-f4096`, `-b8192-f1024`, `-b8192-f8192`, `-b16384-f2048`,
  `-b16384-f16384`, `-b32768-f4096`, `-b32768-f32768`, `-b65536-f8192`,
  `-b65536-f65536`; UFS1 `e1-o1-b65536-f8192` and `e1-o1-b16384-f2048`.
* Stale superblocks: `e1-o2-stale-o1` (`newfs -O1` then `-O2` on one image)
  and `e1-o1-stale-o2` (the reverse).
* makefs, tree of `d/f` and `d/l`: `e1-mk-v1-64m`, `e1-mk-v2-64m`,
  `e1-mk-v1-1g`, `e1-mk-v2-1g`, `e1-mk-v2-auto` (no `-s`),
  `e1-mk-v2-b4096-f512`, `e1-mk-v1-auto-invalid` (`-o version=1`, no `-s`,
  made by hand because a kernel mount of it fails).
* growfs: `e1-grow-small-pre` (64 MiB, `-b 4096 -f 512`),
  `e1-grow-small-2g` and `e1-grow-small-8g` (grown to 2 and 8 GiB),
  `e1-grow-small-2g-used` (200 empty files before the grow),
  `e1-grow-def-4g` (default geometry grown to 4 GiB), `e1-grow-o1-small-2g`.

#### Geometry of newfs volumes

The default 64 MiB volume (`e1-o2-64m`) has ncg 4, fpg 4104, ipg 2176,
`fs_sbsize` 4096, `fs_cgsize` 4096, csaddr 176, cssize 4096, `fs_sblockloc`
and `fs_sblockactualloc` both 65536, `fs_flags` `0x202`
(DOSOFTDEP,METACKHASH), `fs_metackhash` `0x7` (SUPERBLOCK,CYLGRP,INODE),
`fs_old_flags` `0x80` and `fs_maxcontig` 32. The UFS1 volume (`e1-o1-64m`)
has `fs_sblockloc` and actualloc 8192, `fs_flags` 0, `fs_metackhash` 0,
`fs_old_flags` `0x80`, ipg 2304, csaddr 96 and `fs_old_cpg` 1. The
`fs_sblockloc` of every newfs volume equals its `fs_sblockactualloc` on the
primary; `fs_flags` is `0x202` on every UFS2 newfs volume and 0 on UFS1
unless `-U` is given.

| fixture | ncg | fpg | ipg | csaddr | cssize | sbsize | maxcontig | fsck, ui |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| e1-o2-min (320k) | 1 | 80 | 128 | 48 | 4096 | 4096 | 32 | fsck "BLK(S) MISSING IN BIT MAPS", exit 0; ui 1 problem (cg_clustersum) |
| e1-o1-min (256k) | 1 | 64 | 256 | 32 | 4096 | 4096 | 32 | same finding |
| e1-o2-1g | 4 | 65544 | 32896 | 2096 | 4096 | 4096 | 32 | clean |
| e1-o1-1g | 5 | 65024 | 32512 | 1040 | 4096 | 4096 | 32 | clean |
| e1-o2-b4096-f512 | 7 | 18952 | 9488 | 4912 | 512 | 1536 | 256 | clean |
| e1-o2-b4096-f4096 | 4 | 4097 | 2064 | 150 | 4096 | 4096 | 256 | clean |
| e1-o2-b8192-f1024 | 4 | 16392 | 8224 | 2144 | 1024 | 2048 | 128 | clean |
| e1-o2-b8192-f8192 | 4 | 2049 | 1056 | 44 | 8192 | 8192 | 128 | clean |
| e1-o2-b16384-f2048 | 4 | 8200 | 4160 | 576 | 2048 | 2048 | 64 | clean |
| e1-o2-b16384-f16384 | 4 | 1025 | 576 | 16 | 16384 | 8192 | 64 | clean |
| e1-o2-b32768-f4096 | 4 | 4104 | 2176 | 176 | 4096 | 4096 | 32 | clean |
| e1-o2-b32768-f32768 | 4 | 513 | 384 | 8 | 32768 | 8192 | 32 | clean |
| e1-o2-b65536-f8192 | 4 | 2056 | 1280 | 72 | 8192 | 8192 | 16 | clean |
| e1-o2-b65536-f65536 | 2 | 512 | 256 | 5 | 65536 | 8192 | 16 | clean |

`fs_maxcontig` is MAXPHYS (1 MiB) divided by the block size on every newfs
volume (256, 128, 64, 32 and 16 for 4096 to 65536). makefs writes 2 at 32768,
16 at 4096 and 8 at 8192 (`e1-mk-v2-64m`, `e1-mk-v2-b4096-f512`,
`e8-mk-v1-b8192`).

`newfs -N` on a 64 MiB file accepts block sizes 4096 to 65536. A fragment
size below 512 or below bsize/8 is silently raised ("increasing fragment size
from X to sector size (512)" and "to block size / 8 (N)"); a fragment size
above bsize raises the block size ("increasing block size from B to fragment
size (F)"); a block size below 4096 ("block size too small, min is 4096") or
above 65536 ("block size too large, max is 65536") is an error. The accepted
set is therefore bsize 4096 to 65536 with fsize from bsize/8 to bsize and at
least 512; the ten sampled pairs all give clean volumes, with 32768/4096 the
default.

makefs writes `fs_sblockloc` 8192 (v1) or 65536 (v2), `fs_sblockactualloc` 0
on the primary and on every copy, `fs_flags` 0, `fs_metackhash` 0,
`fs_old_flags` `0x80`, no recovery record, ncg 1 at 64 MiB (fpg 16384, ipg
8192, csaddr 280 v1 and 552 v2), ncg 2 at 1 GiB (csaddr 2528 v1, 5056 v2) and
maxcontig 2. Every makefs fixture but the invalid one passes fsck and ui.

#### A partial last block

`e1-odd-size` (`-O2`) and `e1-odd-size-ufs1` (`-O1`) are 67121152-byte
images, 64 MiB and three 4096-byte fragments, made with `newfs` and given
`d/f` (UFS2 also a hard link and a short symbolic link) through a kernel
mount. newfs keeps the odd size: `fs_size` is 16387, not a multiple of
`fs_frag` 8, and the last of the four groups has 4075 fragments, 509 blocks
and three fragments of a block the volume ends inside. `fsck_ffs -fn`
passes both (exit 0, 22 free fragments), and fsimg verification passes both,
with and without payload: the deriver's rule that a fragment past the
group's end is never free, so the partial block is three free fragments and
not a free block, gives the maps and counts newfs and the kernel wrote.

#### Minimum size

`newfs -N` on a file with default geometry refuses UFS1 below 32 fragments
(128 KiB) and UFS2 below 48 fragments (192 KiB); with `-b 4096 -f 512` UFS1
accepts 32 KiB and UFS2 112 KiB (224 fragments). Under `-N` newfs runs the
geometry derivation, skips `initcg()` and exits before it creates the root
(`mkfs.c` lines 598 and 614), so these are the derivation's minima, its
"minimum size" check at line 421. The "ran out of space" failures below
come later, from `alloc()` (line 1027), which needs a whole free block in
group 0 for the root and another for `.snap`. On an `md` device those
minima do not complete:

* `newfs -O2` at 192k fails with "sbwrite: failed to write superblock:
  Input/output error"; at 224k and 256k with "first cylinder group ran out of
  space"; 320k is the first default-geometry UFS2 size that completes
  (`e1-o2-min`).
* `newfs -O1` at 128k fails (sbwrite) and at 192k fails ("first cylinder group
  ran out of space"). At 224k it exits 0 and writes an image with `fs_size` 56,
  below 8 * frag (64), which FreeBSD refuses (`e1-o1-224k-invalid`; fsck "UFS1
  superblock failed: fs->fs_size (56) < 8 * fs->fs_frag (64)", "SEARCH FOR
  ALTERNATE SUPER-BLOCK FAILED"; ui "problem: superblock: fs_size 56 is below
  8 * fs_frag"). 256k is the first size that completes (`e1-o1-min`).
* With `-b 4096 -f 512` every size from 32k to 320k tried (UFS1 32k to 128k,
  UFS2 112k to 320k) fails with an `md` write error ("initcg: cgwrite: short
  write", "wtfs: 8192 bytes at sector N", "sbwrite") or "ran out of space";
  newfs writes whole 8192-byte units past the end of a volume whose size is
  not a multiple of its group.
* On both minimum volumes fsck prints "BLK(S) MISSING IN BIT MAPS ...
  SALVAGE? no" and exits 0 under `-n`, and ui reports "group 0:
  cg_clustersum disagrees: stored=0,0,1,0,... derived=1,0,0,..." (one free
  run of size 3 counted in the stored summary, size 1 derived). The volume is
  an 80-fragment volume of ten whole blocks. The cause is `alloc()` in
  `mkfs.c` (lines 1037 to 1042): it clears the cluster-map bit for the root
  and `.snap` blocks and never updates `cg_clustersum`, so the mismatch shows
  only where group 0 has fewer free blocks than `fs_contigsumsize` plus those
  two. Open's rules pass and
  verification fails on a volume FreeBSD itself writes.
* `makefs -o version=1` with no `-s` writes a 229376-byte image with
  `fs_size` 56 (`e1-mk-v1-auto-invalid`): fsck gives the same "fs_size (56) <
  8 * fs_frag (64)" failure, the kernel refuses to mount it, and ui agrees.
  UFS2 makefs of the same tree (`e1-mk-v2-auto`, 72 fragments) is valid.

#### Superblock locations and the claim

Every newfs and makefs volume has its UFS2 primary at 65536 claiming 65536,
or its UFS1 primary at 8192 claiming 8192; the other candidate offsets (0,
8192 or 65536, 262144) carry no magic. The `fs_sblockloc` claim equals the
place found on every fixture. The old specimens' raw `fs_sblockloc` is 0 (see
E8).

For UFS1 with 65536-byte blocks (`e1-o1-b65536-f8192`) the first backup
(group 0's copy at `sblkno`) is at 65536. ui lists candidate 65536 as
"magic=0x11954 identity=ufs1 claim=8192 verdict=65536 is not a home of ufs1"
and stands on 8192; FreeBSD's `readsuper()` fails the same lookup with ENOENT
and retries at 8192. FreeBSD otherwise tries 65536, 8192, 0 and 262144 in
order (`SBLOCKSEARCH`); only ENOENT continues the search. A failed
`validate_sblock()` check is ENOENT (the `FCHK` macro), so the search goes
on to the next location after it; a bad hash (EINTEGRITY), an endian
mismatch (EILSEQ) and a read error end the search. `FS_BAD_MAGIC` (an
unfinished newfs) returns EINVAL and ends it too; no
fixture of it exists because it needs an interrupted newfs, so that case is
source reading only.

A newfs -O2 over a UFS1 volume wipes the old magic and nothing else
(`e1-o2-stale-o1`, `e6-o2-renewfs`; `mkfs.c` line 544 wipes only when `Oflag`
is not 1). A newfs -O1 over a UFS2 volume leaves the region at 65536 to the new
UFS1 layout: in `e1-o1-stale-o2` the bytes at 65536 are the new group 0 header
(`cblkno` 16 x 4096; cylinder-group magic `55 02 09 00` at 65540), not an old
UFS2 superblock. No fixture exercises a stale UFS2 residue standing ahead of a
UFS1 volume.
ui on `e1-o2-stale-o1` finds candidate 8192 with "magic=0x0 ... no magic" and
stands on 65536. In `e1-o2-stale-o1` bytes 8192 to 9551
still hold 104 nonzero bytes of the old UFS1 superblock with the magic word at
+1372 zeroed. The volume passes fsck
and ui.

#### Check hashes

newfs -O2 sets `fs_flags |= FS_METACKHASH` and `fs_metackhash =
CK_SUPERBLOCK|CK_CYLGRP|CK_INODE` (`0x7`) per the osreldate tests in `mkfs.c`
lines 505 to 516, and none for UFS1 ("Metadata check hashes are not supported
in the UFS version 1"). The observed value is `0x7` on every UFS2 newfs
fixture and 0 on every UFS1 newfs fixture; makefs writes none for v1 or v2.
`newfs` and `tunefs` of this base have no option that turns hashes off (newfs
`-k` is the metadata hold space). The hash-less form is therefore the makefs
form (flags 0, metackhash 0, stored `fs_ckhash` 0), which fsck and ui accept.

The superblock hash (`ffs_calc_sbhash`, `ffs_subr.c` 1020 to 1050) is CRC-32C
with seed `~0` and no final inversion, over the first `fs_sbsize` bytes of
the superblock with `fs_ckhash` (offset 1304) zeroed; when `CK_SUPERBLOCK` is
not in `fs_metackhash` the stored value is accepted as is. Every primary and
copy on newfs fixtures verifies; ui prints `fs_ckhash stored=X computed=X
kept=yes` (`e1-o2-64m` primary 0xfb1489d8, a copy `0x4451ad16`); UFS1 and
makefs volumes show `stored=0x0 ... kept=no`.

Hash-byte flips on a copy of `e1-o2-64m` (sbsize 4096, superblock at 65536):

* Inverting the byte at +3000 (inside the first 4096 bytes, in the zero
  padding): fsck prints "SUPERBLOCK CHECK HASH FAILEDOPENED READONLY SO CANNOT
  CORRECT CHECK HASH" and continues, exit 0. ui: `fs_ckhash stored=0xfb1489d8
  computed=0xcefe5017 kept=yes` and a problem line.
* Inverting the byte at +4096 (beyond `fs_sbsize`, inside the 8192 bytes):
  fsck prints no hash message and ui sees stored equal to computed. The hashed
  range is `fs_sbsize` bytes, not 8192.

#### Backup superblocks

Primary against copy, per producer (ui `sb_copy.*`; all other fields of
`SB_FIELDS` equal):

* newfs UFS2 (`e1-o2-64m`, `-1g`, every pair fixture, `e1-o2-stale-o1`,
  `e6-o2-renewfs`): `fs_sblockactualloc` is the copy's own byte offset (group
  0: 98304 at 32768/4096; later groups 16908288, 33718272, ...), `fs_ckhash`
  is the copy's own valid hash, and `fs_cstotal` holds the totals from before
  the root directory exists. `fs_time`, `fs_clean`, `fs_flags`, `fs_mtime` and
  `fs_fsmnt` are equal. The byte differences between the primary and group 0's
  copy in `e1-o2-64m` are offsets 993 (actualloc), 1008 to 1039 (`fs_cstotal`)
  and 1304 to 1307 (`fs_ckhash`).
* newfs UFS1 (`e1-o1-64m`, `-1g`, `e1-o1-stale-o2`): `fs_sblockactualloc`
  (own offset: 32768, 16842752, ...), `fs_old_cstotal` and `fs_cstotal`
  differ; `fs_ckhash` is stored 0.
* newfs on a used volume (`e6-o2-600`, `e6-o2-3000`, `e6-o1-3000`): the same
  plus `fs_fsmnt` and `fs_mtime`, which a mount updates on the primary only.
* makefs v1 and v2 (`e1-mk-v1-64m`, `e1-mk-v1-1g`, `e1-mk-v2-64m`, `-1g`,
  `-b4096-f512`, `e8-mk-v1-b8192`): the copies are byte identical to the
  primary over its first 4096 bytes, including `fs_sblockactualloc` 0 and
  `fs_ckhash` 0 (`cmp` of primary and group 0 copy on `e1-mk-v2-64m` and
  `e1-mk-v1-1g`); ui prints `other_differences none`.
* growfs volumes (`e1-grow-small-2g`, `-8g`, `-2g-used`, `e1-grow-def-4g`):
  every copy, new groups included, equals the primary except for the
  copy-specific `fs_sblockactualloc` (its own offset); `fs_cstotal` is equal
  too. The UFS1 grow (`e1-grow-o1-small-2g`) differs in `fs_old_time` only.
* One exception, newfs UFS1 with 65536-byte blocks (`e1-o1-b65536-f8192`):
  group 0's copy at 65536 has `fs_sblockactualloc` 8192 (the primary's place),
  not 65536, and its `fs_ocsp` differs. ui reports "problem: group 0
  superblock copy: fs_sblockactualloc 8192 is neither 65536 nor 0" on a
  volume fsck calls clean. The writer path that leaves this copy as the
  primary's is `mkfs.c` lines 641 to 643: newfs rewrites the final primary at
  `cgsblock(0)`, which is group 0's copy. libufs `sbwrite()` and newfs
  `initcg()` both set the field per copy.
* `fsck_ffs` adds check hashes to the primary only and leaves the copies with
  flags 0 and hash 0 (observed on a makefs UFS2 image after `fsck_ffs -f`
  added hashes).

#### Recovery record

newfs UFS2 writes a 20-byte record (`e1-o2-64m`: bytes 65516 to 65535 hold
magic 0x19540119, `fs_fsbtodb` 3, `fs_sblkno` 24, `fs_fpg` 4104, `fs_ncg` 4);
makefs writes none (`e1-mk-v2-64m`: ui "record absent", bytes 0 to 65535 all
zero); newfs UFS1 writes none. On `e1-o2-64m` and `e6-o2-renewfs` the only
nonzero bytes below 65536 are the nine nonzero bytes of the record (range
65516 to 65532). On `e1-o1-64m` and `e1-mk-v1-64m` the nonzero bytes below
65536 are the primary at 8192 and the copy and structures after it, with none
below 8192.

#### growfs and the summary area

`e1-grow-small-pre` (7 groups, csaddr 4912 = group 0's `dblkno`, cssize 512)
grown to 2 GiB (`e1-grow-small-2g`, 222 groups) has csaddr 137576 and cssize
3584; ui "summary_area csaddr=137576 frags=7 ... group=7" shows the area
moved to group 7, 4912 fragments past that group's start. The 8 GiB grow (885
groups) keeps csaddr 137576 with cssize 14336. UFS1 (`e1-grow-o1-small-2g`)
moves to csaddr 134920. The default-geometry grow (`e1-grow-def-4g`, 4 to 256
groups) does not move it: csaddr stays 176 and cssize is 4096 (256 * 16
bytes). fsck exits 0 with no phase errors on the moved case (`202 files, 7
used, ...` on the used variant) and ui's per-group verdicts are ok. The only
ui problem on every grown UFS2 volume is the recovery record: its stored
`fs_ncg` is 7 (or 4 on `e1-grow-def-4g`) against the superblock's 222, 885
and 256. growfs leaves the record as newfs wrote it and fsck accepts it.

#### 4 TiB sparse image

`e1-o2-4t` (host only; `newfs -O2` on a 4 TiB sparse file, about 100 MB on
disk) has ncg 6709, fpg 160056, ipg 80128, `fs_size` 1073741824 fragments,
bsize 32768, fsize 4096, cssize 110592, csaddr 5048 (27 fragments, in group
0), `fs_cgsize` 32768, `fs_flags` `0x202`, metackhash 7, maxcontig 32,
sblockloc and actualloc 65536, `fs_sbsize` 4096, `initiblk` 256 in all 6709
groups and 130004467 free blocks. ui exits 2 with chosen 65536 ufs2, every
group verdict ok (6709), and "incomplete: 1073741824 fragments and 537578752
inodes exceed the inspector's limits (268435456 and 134217728); inodes,
directories and maps are not checked".

### E2 Inodes

Fixtures: `e2-inodes2` (UFS2) and `e2-inodes1` (UFS1), plus `e2-gen2` and
`e2-gen1`, whose recipes run a ten-line `utimensat(2)` caller from a root
step. Each file or directory of a fixture is one case.

* Owners: `chown` to 0, 1, 65535, 65536, 65537, 2147483647, 2147483648 and
  4294967294 stores `di_uid` and `di_gid` unchanged on UFS1 and UFS2
  (`di_uid=4294967294` in ui). 4294967295 is `(uid_t)-1`, "leave unchanged",
  and the file stays 0:0.
* Times, set with `touch -d`, `utimensat` and read raw with `ufsinspect
  --inode`:

  | Case | UFS2 | UFS1 |
  | --- | --- | --- |
  | 1800-06-01 (-5351616000) | stored as is (`di_mtime -5351616000`) | low 32 bits, raw 3238318592 |
  | 1900 with ns 123456789 | stored, nsec exact | raw 2085978496, nsec exact |
  | -2^31, -2^31-1 | stored as is | raw 2147483648, 2147483647 |
  | sec -2 with ns .5 / .999999999 | stored as is, ns exact | raw 4294967294, ns exact |
  | 2^31 (2038) and 2^32-1 | stored as is | raw as is |
  | 2^32 (2106) | stored as is | raw 0 (low 32 bits) |
  | 2200, year 9999 | stored as is | raw low 32 bits (2968526271, 4294197631) |
  | nanoseconds 1 | stored exactly | stored exactly |

  The kernel refuses no seconds value on either version; UFS1 silently
  truncates to 32 bits. Seconds equal to -1 cannot be set: `utimensat` with
  `tv_sec` -1 succeeds but the kernel treats the value as "no change". A
  `tv_nsec` of 1000000000 or 1999999999 gives EINVAL and -1 is UTIME_NOW, so
  the kernel never writes nanoseconds outside 0 to 999999999 and no fixture
  holds one.
* UFS1 fresh mount: every time later than the present reads back as the
  present (`e2-inodes1`'s manifest shows 1796360890 for the 2038, 2106, 2200
  and sec -2 files; nanoseconds are kept, so `x-2_500000000` reads
  1796360952.5). The live (cached) mount shows the stored value.
* Birth time exists on UFS2 only (`stat` birth -1 on UFS1). The kernel sets
  birth to the creation time and lowers it to a modification time set
  earlier than birth (`t-1900` birth `-2208988800.123456789`; `x0_500000000`
  birth 0.5); setting a later time never raises it. Birth is not settable
  directly (`touch` has no `-B`).
* File flags: each named flag set alone with `chflags` on a UFS2 file gives
  `di_flags` nodump 0x1, uchg 0x2, uappnd 0x4, opaque 0x8, uunlnk 0x10, usystem
  0x80, usparse 0x100, uoffline 0x200, ureparse 0x400, uarch 0x800, ureadonly
  0x1000, uhidden 0x8000, arch (SF_ARCHIVED) 0x10000, schg 0x20000, sappnd
  0x40000, sunlnk 0x100000. A loop over all 32 bits (`fb-N`, octal numbers)
  accepts bits 0 to 4, 7 to 12, 15 to 18 and 20; bits 5, 6, 13, 14, 19 and 21
  to 31 are refused (EOPNOTSUPP, the file keeps 0). SF_SNAPSHOT (0x200000)
  cannot be set and `chflags 037777777777` is refused as a whole. UFS1 accepts
  and refuses the identical set (`fb-*` in `e2-inodes1`).
* Generation numbers look uniformly random on both versions (UFS2 2799065438,
  1425273850, 1296101063, 868131096; UFS1 1278993320, 1532085582, 3016423195;
  values above 2^31 occur). A freed and reallocated inode (`e2-gen2`, inode 4,
  four rounds) gets a new random value each time (1587461618, 256156438,
  2434486847, 3187656099), never an increment of the old one; UFS1 behaves the
  same, and directories, FIFOs and symlinks also get random values.
* Inode check hash: UFS2 inodes carry `di_ckhash` on every allocated inode;
  every fsck and ui run matches it, including mutated inodes. UFS1 has no
  such field.
* `di_blocks` on `e2-inodes2` (fragment 4096, block 32768, so one fragment is
  8 sectors):

  | File | `di_blocks` | Reading |
  | --- | ---: | --- |
  | 1 byte, 4096 bytes | 8 | one fragment |
  | 32768 bytes | 64 | one block |
  | 393216 (12 blocks) | 768 | no indirect block |
  | 393217 | 896 | 768 + data block 64 + indirect block 64 (blocks past the 12th are full blocks) |
  | `truncate -s 20m` then 3 bytes | 192 | data 64, indirect 64, plus the block holding byte 20m-1 (E3) |
  | `truncate -s 5g` then 3 bytes | 256 | data 64, double 64, single 64, plus the block holding the last byte |
  | user attribute 5 bytes, size 0 | 8, `di_extsize` 16, `di_extb[0]` set | the attribute fragment is counted |
  | attribute of 3000 bytes | 8, `di_extsize` 3016 | same |
  | 40000 bytes + two attributes | 88 = 80 data + 8 attribute | same |

  UFS1 (`e2-inodes1`) gives the same numbers without attributes (`b13` 896,
  `bdbl` 256). Symbolic links, FIFOs and inline symlinks have 0; a 512-byte
  directory has 8 (one 4096 fragment).

### E3 Data

Fixtures: `e3-tails-32k` (32768/4096), `e3-tails-4k512` (4096/512),
`e3-holes-4k` (4096/512) and `e3-triple-32k` (32768/4096, a 16 GiB sparse
image built with `md.sh -s 16g -o` directly, because a capture manifest
would hash a 550 GB file; it has no manifest, `dumpfs` or `fsck.txt`, but
fsck on a copy exits 0 and ui is clean). All sparse images stay sparse. The
`ufs2-kinds` fixture of the tool stage (a 300 MB sparse file in double
indirection, sizes 1 to 393217) is also read.

#### Fragment tail rule

32768/4096 (a fragment is 8 sectors), by `di_blocks`:

| Size | `di_blocks` | Map |
| ---: | ---: | --- |
| 4096 | 8 | 1 fragment |
| 4097 | 16 | 2 fragments |
| 32767, 32768 | 64, 64 | whole block |
| 32769 | 72 | block + 1 fragment |
| 389119, 389120 (12 blocks - 4096 - 1, - 4096) | 760, 760 | 11 blocks + 7 fragments (`lbn=11 frags=193-199`) |
| 389121 | 768 | 12 whole blocks (tail rounds up to the block) |
| 393215, 393216 | 768, 768 | 12 whole blocks |
| 393217 | 896 | 12 blocks + indirect + 1 whole data block (lbn 12 is a full block, never a fragment) |

At 4096/512 (a fragment is 1 sector) sizes 1, 511 and 512 give 1; 513 gives
2; 4095 and 4096 give 8; 4097 gives 9; 48639 and 48640 give 95; 48641, 49151
and 49152 give 96; 49153 gives 112 (96 + indirect 8 + data 8); 53248 gives
112. The tail is a fragment run only while the last block is among the first
12; the run is the whole fragments the size needs, up to a whole block.

Kernel producer shapes on `e3-tails-32k`: a file built by 420 appends of 1000
bytes ends with 12 whole blocks, an indirect block and a full block at lbn 12
(896 sectors), as written whole. `truncate -s 100000` of a 393217-byte file
leaves `data lbn=0-3 frags=1160-1184` (3 blocks + 1 fragment, 200 sectors);
`truncate` down to 5 leaves one fragment. `truncate -s 100000` of an empty
file allocates the block holding the last byte (`hole lbn=0 blocks=3`, `data
lbn=3`, 8 sectors), so the file is not a pure hole. `truncate -s 40000` of a
100-byte file followed by one more byte gives lbn 0 as a whole block (8
fragments) and lbn 1 as 2 fragments (80 sectors).

Extension by `truncate` allocates the block or fragments holding byte size-1
(`truncate -s 20480` at 4096/512 gives `blocks=8`, `-s 5000` gives 2, with no
write). A file made by `truncate` alone is therefore not a hole at its end:
the kernel's last block of a file is always mapped, and holes occur only
before it.

#### Holes at each indirect level

One-byte writes at one offset per file (`printf x | dd bs=1 seek=N
conv=notrunc`) leave sparse images. On `e3-holes-4k` (4096/512, nindir 512):

| Offset (lbn) | Map and `di_blocks` |
| --- | --- |
| 5 (`h5`, size 20481) | `data lbn=5` one fragment, 1 |
| 11 | 1 fragment |
| 12 (`s0`) | single indirect + one full block: 16 |
| 300, 523 | 16 |
| 524 (`d0`) | double + single + data: 24 |
| 524+512*100+7 (`d-far`) | 24; the double block has 99 absent single pointers |
| 524+512*512-1 (`d-last`) | 24 |
| 262668 (`t0`, first triple) | triple + double + single + data: 32 |
| 4.3 GB (`t-far`) | 32 |
| all four levels in one file (`all`) | `data lbn=0`, `hole lbn=1 blocks=11`, `indirect level=1`, `data lbn=12`, `hole lbn=13 blocks=511`, `indirect level=2`, `indirect level=1`, `data lbn=524`, `hole lbn=525 blocks=262143`, `indirect level=3` (+2 more levels), `data lbn=262668`; 80 |

On `e3-triple-32k` (nindir 4096) the pattern repeats: single indirection
covers lbn 12 to 4107, double to 16781323, and triple starts at lbn 16781324
(`tri0`, size 549890424833, blocks 256, three nonzero `di_ib`). `tri-far`
(lbn 16781324 + 3 * 4096^2 + ...) has blocks 256 and `maxish` (lbn
4108+4096^3-1, size 2252349704077313) has blocks 256; the kernel, ui and
fsck (exit 0) accept both, and the image's allocation stays a few hundred
kilobytes. A hole within the first 12 blocks (`g2`: `hole lbn=0 blocks=11`
then `data lbn=11`) and between the last direct block and the indirect
levels is a zero pointer; no kernel code writes a hole as zero-filled blocks.
UFS1 triple indirection was not run.

### E4 Directories

Fixtures: `e4-names2` and `e4-names1`, `e4-del-a` (every other entry of a
100-entry directory deleted), `e4-del-b` (UFS2) and `e4-del-b1` (UFS1)
(entries created and renamed on top), `e4-del-c` (everything deleted),
`e4-many` (4000 entries with 126-byte names) and `e4-makefs` and
`e4-makefs1` (makefs `-o version=2` and `-o version=1`). The tool stage's
`ufs2-kinds` (a 2000-entry directory with 100 deleted, 97792 bytes) is also
read.

* Names: `e4-names2` and `e4-names1` hold 1-byte names (`a`, `A`, `b`), names
  with spaces, a trailing space, a leading dash, backslash, newline, tab,
  control bytes 0x01 and 0x1f, and names of 254 and 255 bytes (a file, a
  directory, a symlink and a FIFO of each; `record 220 ino=16 reclen=264`,
  where 264 is 8 + 255 + 1 rounded to 4). A 256-byte name is refused by the
  kernel. Invalid UTF-8 names (a lone 0xff, an overlong C0 80, a surrogate ED
  A0 80, a stray continuation 0x80, a truncated F0 90 80, an out-of-range F4
  90 80 80, the non-characters U+FFFE) and valid UTF-8 (e-acute in NFC and NFD
  forms, a 4-byte emoji) are all accepted; the kernel neither validates nor
  normalizes names. A directory `dir\377bad` with a child, and a symlink with
  an invalid target, also work. fsck and ui accept every name.
* Many blocks: `e4-many/many` has 4000 entries with 126-byte names (size
  683008, `di_blocks` 1408, `di_ib[0]` nonzero, so the directory uses single
  indirection) and 4002 records, none with `ino=0`. The tool stage's `big`
  shows records of `reclen` 72 (32 plus an absorbed neighbour) and no
  `ino=0` slots.
* Records after kernel deletions (`e4-del-a`, directory `co`, entries `e100`
  to `e199`): entries are 16 bytes (`8 + 4 + 1` rounded to 4); 25 fit in a
  512-byte chunk after `.` and `..` (12 + 12 bytes). Deleting every odd entry
  adds each deleted record's length to the previous record (`e100 reclen=32`
  covers `e100` and `e101`). A chunk's last record can be longer than its need
  because the next record did not fit and starts the next chunk (`record 472
  e128 reclen=40`: 16 + 16 deleted + 8 slack to the chunk boundary). The
  bytes of a deleted record's name are zero afterward, not stale (`e101` at
  offset 40 to 55 is all zero). fsck and ui accept the result, and all records
  stay inside their chunks.
* Creating on top (`e4-del-b`): a new entry takes the first record with
  enough free tail space and splits it: `z` (a rename of `e102`) at offset 24
  `reclen=16`, `n0` `reclen=28` after `z`, `n1` `reclen=12` into the slack of
  a deleted neighbour, and `a-much-longer-name...` (48 bytes) after `n11`. A
  rename within a directory adds the new name and then deletes the old one
  (`mv e100 e100-renamed-to-something-longer` leaves the old slot absorbed
  into the record before it). No record crosses a chunk boundary. UFS1
  (`e4-del-b1`) gives the same layout.
* Empty chunks and shrinking (`e4-del-c`): after removing all entries of `co`
  (2048 bytes, 4 chunks) the directory stays 2048 bytes. Chunk 0 holds `.`
  (12) and `..` (`reclen=500`); every other chunk is one record with
  `d_ino=0`, `d_reclen=512`, `d_type=0`, `d_namlen=0` (raw bytes `00 00 00 00
  00 02 00 00`, zero beyond the length). A reader therefore sees a type-0
  record with inode 0 for an empty chunk. The directory `shr` (1500 entries,
  44544 bytes) stays 44544 bytes after 1000 deletions; when its last entry
  goes it shrinks to 512 bytes (the kernel truncates trailing empty blocks
  when the directory empties), and one new entry then gives `new` with
  `reclen=488` after `.` and `..`.
* Root and nesting: the root's `..` is inode 2 (`record 12 ino=2 name=".."`)
  on every producer. `.snap` (inode 3, type 4) exists in the root of every
  newfs volume and not in makefs volumes (`e4-makefs`'s root has `d` and `e`
  only). Nested directories (`/a/b/c/d/e/f` in the tool stage) pass the
  parent rule with fsck clean.
* `d_type`: on newfs volumes with the kernel (UFS1 and UFS2, `e4-names1` and
  `-2`, `e4-del-*`, `e4-many`, the tool stage's fixtures) root records are type
  4 (`.`, `..`, `.snap` and directories), 8 (regular files), 1 (FIFO) and 10
  (symlinks); no type 0 is written on creation. makefs (`e4-makefs`,
  `e4-makefs1`) writes `.`, `..` and directories as 4, files and hard links as
  8, FIFOs as 1 and symlinks as 10, and no type 0. The only type-0 record in
  these fixtures is the kernel's empty chunk above. makefs omits a socket in
  its source tree (`d/sock` is absent from `e4-makefs`); the kernel writes type
  12 for one (E5).

### E5 Kinds

Fixtures: `e5-kinds2`, `e5-kinds1` and `e5-whiteout2` (UFS2 only), plus the
tool stage's `ufs2-kinds` and `ufs1-kinds` (FIFO, `mknod c 13 17`, `mknod b 7
300` and symlinks of 2, 59, 60, 119, 120 and 1023 bytes).

* FIFOs and sockets: `mkfifo` gives a FIFO (type 1, size 0, `di_blocks` 0). A
  socket made with `nc -lU sock` (killed after a second) is stored with mode
  `0140755` and size 0, and its directory entry is type 12.
* Device numbers: `mknod` takes major and minor numerically. UFS2 stores a
  64-bit `di_rdev` in `di_db[0..1]` exactly as FreeBSD's `dev_t`. UFS1 stores
  a 32-bit word in `di_db[0]`. Values on a read-only mount (ui
  `--inode` `di_db` agrees):

  | `mknod` major minor | UFS2 stored | UFS1 stored (`di_db[0]` as int32) | UFS1 rdev (`stat`) |
  | --- | --- | --- | --- |
  | 1 2 | 0x102 | 258 | 0x102 |
  | 255 255 | 0xffff | 65535 | 0xffff |
  | 256 256 | 0x10100000000 | 0 (major 256 does not fit) | 0x0 |
  | 4095 0xfffff | 0xfff000fffff | 1048575 (0xfffff) | 0xfffff |
  | 0x7fffffff 0x7fffffff | 0x7fffffff7fffffff | 2147483647 | 0x7fffffff |
  | 0xffffff 0xffffff | 0xffffff00ffffff | 16777215 | 0xffffff |
  | 0x1000000 0 | 0x100000000000000 | 0 | 0x0 |
  | 0 0x80000000 | 0x80000000 | -2147483648 | 0xffffffff80000000 |
  | 0 0xffffffff | 0xffffff00ff | -65281 | 0xffffffffffff00ff |

  `mknod` refuses with "major or minor number too large" for the pairs
  (0xffffffff, 0), (0xffffffff, 0xffffffff), (0x80000000, 0),
  (0x100000000, 0) and (0, 0x100000000), as `produce.txt` of both fixtures
  records. It accepts (0, 0xffffffff), the table's last row. Numbers above
  32 bits on UFS1 lose their high bits silently (`cd-256-256` stores 0). A
  UFS1 word with bit 31 set reads back sign-extended: the recorded manifest of
  `e5-kinds1` shows rdev `0xffffffff80000000` for `cd-0-80000000` and
  `0xffffffffffff00ff` for `cd-0-ffffffff`, because FreeBSD's `ufs_vnops.c`
  (line 543) assigns the `int32_t` word to `st_rdev`. fsimg's unsigned read
  is its own policy, stated in `specs/design-ufs.md`.
* Symbolic links: `fs_maxsymlinklen` is 120 on UFS2 and 60 on UFS1. In
  `e5-kinds2` targets of 117, 118 and 119 bytes are inline (`di_blocks` 0,
  text in `di_db`); 120, 121, 122, 255 and 1023 occupy one fragment
  (`di_blocks` 8). In `e5-kinds1` 57, 58 and 59 are inline; 60, 61, 62, 255
  and 1023 use a fragment. The tool stage agrees (`s-max-1` size 119 blocks
  0; `s-max` size 120 blocks 8). A 1024-byte target is refused
  (ENAMETOOLONG); 1023 is the longest. `ln -s '' sl-empty` succeeds on both
  versions and creates a symlink of size 0 (inode 27, `di_blocks` 0); fsck
  accepts it and ui reports `unsupported: inode 27: symbolic link target of 0
  bytes`.
* Whiteouts (`e5-whiteout2`): made in a root step by `mount_unionfs -o below
  lower upper`, `rm upper/f` (a file only in `lower`), `rm upper/g; : >upper/g`
  and `umount upper`, all beneath the mount point. The kernel writes a
  whiteout as a directory record with `d_ino=1`, `d_type=14` (`record 36
  ino=1 reclen=12 type=14 name="f"`) and no inode; a later create of `g`
  replaces the whiteout by a normal record. fsck is clean and ui reports
  `unsupported: directory 2176 "upper": whiteout "f"` (exit 2), as the design
  requires. A UFS1 whiteout was not captured (same code path).

### E6 Lazy initialization

Fixtures, all 64 MiB and `mount rw`: `e6-o2-600` (a directory with 600
empty files), `e6-o2-3000` (3000 empty files in the root), `e6-o2-dirs` (60
directories with one file each), `e6-o2-600-rm` (the 600 files, then removed),
`e6-o2-renewfs` (3000 files, `umount`, `newfs -O2` again), `e6-o1-600`,
`e6-o1-3000` and `e6-o1-over-o2-used` (3000 files on UFS2, then `newfs -O1`);
the E1 fixtures supply the fresh volumes.

On fresh newfs UFS2 volumes `cg_initediblk` is `MIN(ipg, 2 * INOPB)` in every
group (`mkfs.c` line 728): 32 at bsize 4096 (INOPB 16), 64 at 8192, 128 at
16384, 256 at 32768 (`e1-o2-64m`: 256 in each of four groups; the 4 TiB
volume: 256 in all 6709 groups) and 512 at 65536 (`e1-o2-b65536-f8192`, ipg
1280). The cap shows where ipg is smaller: `e1-o2-b65536-f65536` (ipg 256),
`e1-o2-min` and `e1-mk-v2-auto` (ipg 128) hold ipg. makefs v2 writes the
same value (256 at 32768, 32 at 4096 in `e1-mk-v2-b4096-f512`).

Growth under a rw mount, `initiblk` per group from `dumpfs`:

| fixture | group 0 | group 1 | group 2 | group 3 |
| --- | ---: | ---: | ---: | ---: |
| fresh `e1-o2-64m` (ipg 2176) | 256 | 256 | 256 | 256 |
| `e6-o2-600` (600 files in a new dir, which lands in group 3) | 256 | 256 | 256 | 768 |
| `e6-o2-3000` (3000 files in the root: 2176 in group 0, the rest in 1) | 2176 | 1024 | 256 | 256 |
| `e6-o2-dirs` (60 dirs with a file) | 256 | 256 | 256 | 256 |
| `e6-o2-600-rm` (the 600 files removed) | 256 | 256 | 256 | 768 |

The kernel raises `cg_initediblk` by `INOPB` at a time (128 at 32768-byte
blocks) when `ipref + INOPB > initediblk` (`ffs_alloc.c` 2174 to 2242),
capped at `ipg` (group 0 reaches 2176 = ipg). It never lowers it: deleting
the files leaves 768. ui and fsck agree on `e6-o2-3000` (3002 files, ui
"initialized 3712 = 2176 + 1024 + 256 + 256", 0 problems) and on the others.

Bytes beyond `initediblk` (group 0's inode table at byte 163840, 256 bytes
per inode):

* Fresh volume (`e1-o2-64m`): inodes 300 and 2000 (beyond 256) are all zero;
  inode 10 (inside 256) is all zero but `di_gen`, since newfs writes a random
  `di_gen` into each of the first `initediblk` inodes (`mkfs.c` 850).
* `e6-o2-renewfs`: inode 10 is all zero, but inodes 300 and 2000, beyond
  `initediblk` 256, still hold the old inodes (`a481 0100 ...`, `di_mode`
  0100644, old times). newfs does not zero the inode table beyond what it
  initializes. fsck exits 0, ui finds 0 problems and "initialized 1024", and
  2492 copies of the 8-byte pattern `a481 0100 0000 0000` remain in the
  image. In `e6-o1-over-o2-used` (UFS1 newfs over the used UFS2) 1232 remain,
  in regions the UFS1 layout does not overwrite; UFS1 newfs writes its whole
  inode table (`ipg * 128` bytes of group 0: two nonzero modes after newfs,
  the same as a fresh UFS1).

UFS1 `cg_initediblk` is 0 in every group of every UFS1 volume: fresh
`e1-o1-64m`, `e1-o1-1g`, `e1-o1-stale-o2`, used `e6-o1-600`, `e6-o1-3000`,
`e6-o1-over-o2-used`, makefs `e1-mk-v1-64m` and the 2.2.8 specimen's group 0
(ui `cg_initediblk 0 cg_niblk 0 cg_old_niblk N`). The inode count lives in
`cg_old_niblk` (2304 at ipg 2304); newfs initializes every inode of every
group.

### E7 Live states

Every fixture is `newfs -O2` of a 64 MiB sparse image unless noted; "copy"
is the capture tool's `copy` step while the volume is mounted rw.

| Fixture | Recipe core | fs_clean | fs_flags | fsck_ffs -n | ufsinspect |
| --- | --- | --- | --- | --- | --- |
| e7-su-unclean | `-U`, 200 files + 3 MB file, `copy` | 0 | 0x202 DOSOFTDEP,METACKHASH | clean run, 2 files (the writes were still in the buffer cache) | exit 2, incomplete: not clean |
| e7-su-load | `-U`, 128m, 100 base files, `sync; sleep 35`, background loop of 4000 mkdir/create/rm/mv, `copy` 1 s in | 0 | 0x202 | clean run, 105 files | exit 2, incomplete only; 0 problems |
| e7-suj-clean | `-U`, `tunefs -j enable`, umount | 1 | 0x20a DOSOFTDEP,SUJ,METACKHASH | clean | exit 0 |
| e7-suj-unclean | as above plus 200 files, `copy` | 0 | 0x20a | INCORRECT BLOCK COUNT I=2 (64 should be 8), FREE BLK COUNT(S) WRONG, SUMMARY INFORMATION BAD | exit 1: `unsupported: soft-updates journal on a volume that is not clean (provisional, E7)`, plus problems below |
| e7-suj-load | as e7-su-load with the journal | 0 | 0x20a | LINK COUNT DIR I=12672 (4 should be 2), FREE BLK COUNT(S) WRONG, BLK(S) MISSING IN BIT MAPS | exit 1, same provisional unsupported line, 12 problems |
| e7-snap | `-U`, 2 MB file, `mksnap_ffs . .snap/s1`, a later file, `copy` | 0 | 0x202 | FREE BLK COUNT(S) WRONG IN SUPERBLK | exit 1: incomplete (not clean, snapshot inode 5), 2 count problems |
| e7-snap-clean | same, umount | 1 | 0x202 | clean | exit 2: `incomplete: inode 5 is a snapshot; its claims are not read` |
| e7-acl-posix | `tunefs -a enable`, mount `acls`, setfacl access and default | 1 | 0x212 DOSOFTDEP,ACLS,METACKHASH | clean | exit 0 |
| e7-acl-nfs4 | `tunefs -N enable`, mount `nfsv4acls`, setfacl -a | 1 | 0x302 DOSOFTDEP,NFS4ACLS,METACKHASH | clean | exit 0 |
| e7-extattr | setextattr user (3 attributes, one 3 KiB) and system | 1 | 0x202 | clean | exit 0 |
| e7-quota, e7-quota-pwd | mount `userquota,groupquota`, empty `quota.user` and `quota.group` | 1 | 0x202 | clean | exit 0 |

The e7 images are 64 or 128 MiB.

* Unclean volumes: a `copy` while mounted yields `fs_clean 0` with flag
  0x001 not set (`fs_flags` has no FS_UNCLEAN). `fs_unrefs` bytes 864 to 871
  (the NetBSD log version and type bytes) are zero on every e7 volume, clean
  or unclean, soft-updates or journaled.
* A kernel copy lags: with soft updates a `copy` shortly after writes holds
  almost none of them (`e7-su-unclean` has only the root and `.snap`;
  `e7-suj-load` has 4 entries after 4100 operations). The loads therefore
  show a stale base, with bitmaps and counts ahead of or behind the inodes.
* ui against a read-only kernel mount (`manifest.txt`): `--tree` equals the
  manifest entry for entry and column for column on `e7-su-load` (105),
  `e7-suj-load` (4), `e7-su-unclean` (2), `e7-suj-clean` (5), `e7-extattr`,
  `e7-acl-posix` and `e7-acl-nfs4`. It differs on `e7-snap` (the snapshot
  file is `unread`, as designed) and on `e7-suj-unclean`, where ui prints 1
  entry and the kernel mount lists 4, because the root inode's `di_blocks` is
  64 where the claims give 8 (`problem: inode 2: di_blocks 64, the claims give
  8`, then `directory 2 "/": not read: the scan found its claims broken`).
  fsck reports the same count (I=2). The kernel reads the directory; the stale
  `di_blocks` is the only fault.
* Soft-updates journal content: `.sujournal` is an ordinary regular file,
  inode 4, 4194304 bytes, flags 0x120001 (UF_NODUMP, SF_IMMUTABLE,
  SF_NOUNLINK), mode 0400, listed by the read-only mount and by ui. Its
  segments are runs of 512-byte blocks that each start with the same 32-byte
  segment header (`jsr_seq` u64, `jsr_oldest` u64, `jsr_cnt` u16,
  `jsr_blocks` u16, `jsr_crc` u32, `jsr_time` u32); `jsr_cnt` counts the
  segment's records, 15 per block. A scan of the three journals (little
  endian, `jr_op` the first u32 of each 32-byte record) finds 6 records on
  `e7-suj-clean` (4 add-ref, 2 new-block), 4 on `e7-suj-unclean` (3 add-ref,
  1 new-block) and 2996 in 5 segments on `e7-suj-load` (1501 add-ref, 100
  rem-ref, 1395 new-block). Every op is in the design's kind list and none
  can carry file content; the load run never produced free-block, move or
  truncate records. A clean unmount leaves records in the journal file
  (`e7-suj-clean`), so a journal with records is not by itself a
  not-replayed signal.
* Snapshot: `fs_snapinum[0]` is 5 and the rest zero. Inode 5 has mode 0100440,
  gid 5 (operator), `di_flags 0x200000` SF_SNAPSHOT, size 67141632 (a little
  over the 64 MiB volume size) and `di_blocks 1280`. `di_db` holds addresses
  for the early blocks, `di_ib[0]` is 200, and the single-indirect block mixes
  real addresses with markers; ui lists holes and `pointer problem: entry N of
  indirect block 200 1+8 is not a valid fragment run` for entries whose value
  is 1 (BLK_NOCOPY), and lists the snapshot as a file with `unread(claims not
  verified)`, as the design says. A snapshot on a live volume adds count
  problems that belong to the unclean state, not the snapshot.
* ACLs: `tunefs -a enable` with mount `acls` sets fs_flags 0x010 (ACLS), and
  `tunefs -N enable` with `nfsv4acls` sets 0x100 (NFS4ACLS); the observed
  values 0x212 and 0x302 include 0x200 METACKHASH from newfs and 0x002 soft
  updates. POSIX.1e ACLs appear in the manifest as `system.posix1e.acl_access`
  and `system.posix1e.acl_default`, NFSv4 as `system.nfs4.acl` and user
  attributes as `user.NAME`.
* Extended-attribute area: on `e7-extattr` and `e7-acl-posix` inode 6529
  (`/d/x`) has `di_extsize` 3136 and 424, `di_extb[0]` 12490 (one fragment)
  and `di_blocks` 16; ui lists `attribute_pointer 0 12490 frags=1` and exits
  0. The records at fragment 12490, read from the image bytes: on
  `e7-extattr` length 24, namespace 1, padding 1, name `mykey`, 7 content
  bytes; length 3088, namespace 1, padding 0, name `k2`, 3072 content
  bytes; length 24, namespace 2, padding 2, name `sk`, 6 content bytes; on
  `e7-acl-posix` length 424, namespace 2, padding 4, the 18-byte name
  `posix1e.acl_access`, 388 content bytes. Each length is a multiple of 8,
  and each padding count is the content's distance to the next multiple
  of 8.
* Quotas: `quotacheck` and `quotaon` refuse a mount point that is not in
  `/etc/fstab` (`quotaon: $RUN/mnt not found in fstab`) and `md.sh` cannot
  edit fstab, so the fixtures hold empty `quota.user` and `quota.group` files
  (mode 0600, size 0) and `fs_flags` shows no quota bit (the mount options
  leave no superblock mark).
* gjournal, `fs_flags` 0x001 on a cleanly copied live volume, a snapshot
  taken under write load and a volume with several snapshots were not
  produced: `md.sh` cannot attach a gjournal provider or run `gjournal label`,
  and the kernel sets FS_UNCLEAN only at the mount of a zero `fs_clean`.
  No fixture holds a directory caught half renamed, under two names or
  with a `..` naming its old parent: the load runs' `mv` steps rename
  files only, and fsck reports neither state on any e7 volume.

### E8 UFS1

Fixtures: `e8-o1-n` (`newfs -O1 -n`), `e8-o1-b8192` (`-b 8192 -f 1024`),
`e8-o1-su` (`-U`), `e8-o1-b4096-f512`, `e8-mk-v1-b8192` (`makefs -o
version=1,bsize=8192,fsize=1024 -s 64m`) and `e8-mk-v1-su` (`-o
version=1,softupdates=1`), with the E1 UFS1 fixtures. Specimens
(`freebsd-1.0-disc1-flp0.img` and `freebsd-2.2.8-mini-flp0.img`) come from
the development host's corpus of old FreeBSD ISOs: a scan for the UFS1 magic
at a superblock-aligned offset finds embedded floppy images (6 in the 1.0
disc, 2 in the 2.2.8 mini ISO, none in the 5.5 boot-only ISO), and one from
each is extracted. They are in `$FSIMG_UFS_FIXTURES/e8-specimens/`.

`newfs -O1` and `makefs -o version=1` write, with the same values unless
noted (`e1-o1-64m`, `e1-mk-v1-64m`, `e8-*`):

| field | newfs -O1 | makefs v1 |
| --- | --- | --- |
| `fs_old_cgoffset`, `fs_old_cgmask` | 0, 0xffffffff | same |
| `fs_old_nspf` | fsize/512 (8 at 4096, 16 at 8192, 2 at 1024) | same |
| `fs_old_nsect`, `fs_old_npsect`, `fs_old_spc` | all `fpg * nspf` (32832 at fpg 4104) | `fpg * nspf` (131072 at fpg 16384) |
| `fs_old_ncyl` | ncg | ncg |
| `fs_old_cpg` | 1 | 1 |
| `fs_old_cpc` | 0 | 0 |
| `fs_old_nrpos` | 1 | 1 |
| `fs_old_rotdelay`, `fs_old_rps` | 0, 60 | 0, 60 |
| `fs_old_interleave`, `fs_old_trackskew` | 1, 0 | 1, 0 |
| `fs_old_postblformat`, `fs_old_inodefmt` | 1, 2 | 1, 2 |
| `fs_old_csaddr`, `fs_old_size`, `fs_old_dsize` | copies of the 64-bit values | same |
| `fs_old_flags` | 0x80 | 0x80 |
| `fs_maxsymlinklen`, `fs_contigsumsize` | 60, 16 | 60, 2 |
| `fs_flags` | 0 (0x2 with `-U`; `-n` changes nothing) | 0 even with `softupdates=1` (`e8-mk-v1-su`) |
| `fs_sblockloc`, actualloc | 8192, 8192 | 8192, 0 |
| `cg_initediblk` | 0 | 0 |

`fs_old_cpg` is 1 on every UFS1 newfs and makefs fixture and on the grown
one: FreeBSD's `newfs` encodes the geometry as one "cylinder" of `fpg`
fragments. Every UFS1 newfs and makefs fixture passes fsck and ui except the
two invalid-size fixtures and the b65536 group 0 actualloc finding (E1).

Specimens:

* `freebsd-1.0-disc1-flp0.img` (1228800 bytes, from ISO offset 8980480): raw
  `fs_sblockloc` 0 and `fs_old_flags` 0 (the compat step sets 8192 and 0x80),
  bsize 4096, fsize 512, ncg 1, `fs_old_inodefmt` 0 (4.2BSD),
  `fs_maxsymlinklen` 0, `fs_old_nrpos` 8, `fs_old_rps` 5, `fs_old_rotdelay` 4,
  `fs_old_cpc` 4, `fs_old_nsect` 15, `fs_old_npsect` 15, `fs_old_spc` 30,
  `fs_old_ncyl` 80, `fs_old_cpg` 80, `fs_old_cgoffset` 16, `fs_old_cgmask`
  0xfffffffe, `fs_minfree` 0, `fs_optim` 1, not clean. FreeBSD 16 fsck lists
  eight fatal failures (maxsymlinklen, inodefmt, rotdelay, rps, cpc, nrpos,
  nsect != spc, npsect != spc) and finds no alternate superblock. ui:
  "unsupported: fs_old_inodefmt 0: the 4.2BSD inode format", "problem:
  superblock: fs_old_nrpos 8 is not 1", "the superblock geometry is
  unusable".
* `freebsd-2.2.8-mini-flp0.img` (1474560 bytes, ISO offset 87572480): raw
  `fs_sblockloc` 0, `fs_old_flags` 0, bsize 4096, fsize 512, ncg 1,
  `fs_old_inodefmt` 2, `fs_maxsymlinklen` 60, `fs_contigsumsize` 15,
  `fs_maxcontig` 15, `fs_old_cpg` 9, `fs_old_ncyl` 1, fpg 25920 (= 9 * spc
  2880), `fs_old_cgoffset` 2880, `fs_old_cgmask` 0xffffffff, `fs_old_nrpos`
  1, `fs_old_rps` 5, `fs_old_rotdelay` 0, clean. fsck reports one
  non-critical failure ("fs_old_rps (5) != 60", ignored; "Success, using
  standard superblock with non-critical errors"). The group 0 copy at 16384
  has actualloc 0 and differs from the primary in `fs_old_time`,
  `fs_old_cstotal`, `fs_fsmnt`, `fs_ocsp`, `fs_cstotal` and `fs_time`;
  `cg_initediblk` is 0; ui reports only the two non-critical rps problems.
* Group 0's copy of a 4.2-era superblock sits at 16384, 8192 bytes after the
  primary (sblkno 16 fragments at fsize 512 plus the primary's own 8192).

NetBSD and OpenBSD UFS1 specimens are E9's.

### E9 Foreign producers

No NetBSD guest or VM is available on the development hosts, so E9 uses
`kusumi/makefs`, the FreeBSD `makefs(8)` ported to Linux, built from source
in a Linux container (see [kusumi/makefs](#kusumimakefs)) and run in the Linux
check VM with `-T 1700000000` over a small tree (a hello file, a 100 KB
random file, a nested directory, a short and a 100-byte symbolic link, an
empty file). Its `-o` list is the FreeBSD one (bsize, fsize, density,
minfree, maxbpg, avgfilesize, avgfpdir, extent, maxbpcg, version,
optimization, label, softupdates); there is no NetBSD extended-attribute,
WAPBL or quota option and no way to write `0x19012038`. Each fixture's
`recipe.txt` has its command line. The images are 8 MiB (4 MiB for the small
one).

| Fixture | Options | Identity | ufsinspect | fsck_ffs -n |
| --- | --- | --- | --- | --- |
| e9-ufs1-le | `version=1` | magic 0x11954 at 8192, UFS1 | exit 0, no problems | "UPDATE FILESYSTEM TO TRACK DIRECTORY DEPTH? no", else clean |
| e9-ufs1-be | `-B be version=1` | magic as stored 0x54190100, `ufs1-big-endian` | exit 2, `unsupported: ufs1-big-endian superblock at 8192` | "UFS superblock failed due to endian mismatch ... I/O error reading a usable superblock" |
| e9-ufs2-le | `version=2` | magic 0x19540119 at 65536 | exit 0 | same directory-depth question, else clean |
| e9-ufs2-be | `-B be version=2` | magic as stored 0x19015419, `ufs2-big-endian` | exit 2, `unsupported: ufs2-big-endian superblock at 65536` | endian-mismatch refusal as above |
| e9-ufs2-su | `version=2,softupdates=1` | UFS2 | exit 0, fs_flags 0x2 DOSOFTDEP | same |
| e9-ufs2-label | `version=2,label=E9LABEL` | UFS2 | exit 0 | same |
| e9-ufs1-small | `version=1,bsize=4096,fsize=512` | UFS1 | exit 0 | same |

* Big-endian volumes are recognized by the swapped magic in both versions
  and refused by name by ui, as the design says. ui's candidate list shows an
  unrelated nonzero word at 262144 on `e9-ufs1-be` (0x84680b1b, file data,
  `no magic`) and no other candidate. The magic bytes of a UFS1 big-endian
  volume are `00 01 19 54` (0x00011954 stored big-endian), which a
  little-endian read gives as 0x54190100.
* makefs UFS2 writes `fs_flags` 0x0 or 0x2, never METACKHASH (0x200). ui
  prints `fs_ckhash stored=0x0 ... kept=no`, a valid hash-less volume.
  `fs_clean` is 1, `fs_unrefs` bytes 864 to 871 are zero and the volume label
  sits in `fs_volname`.
* Every makefs image lacks directory depth tracking (`di_dirdepth` zero), the
  one line fsck reports as a question; the volume is otherwise clean.
* FreeBSD `makefs` is not a NetBSD producer, so none of these shows the byte
  NetBSD or OpenBSD leaves in `fs_clean`, a NetBSD log flag 0x100 with bytes
  864 and 865, quota flag 0x200 with a word at 904, the `LABL` word at 7168,
  or rotational-layout tables.

### E10 Writer probes

[fsimg writer output](#fsimg-writer-output) holds the writer's qualification:
`fsck_ffs -n -f` accepts every output, and the FreeBSD kernel mounts each
read-only and read-write, and the Linux driver read-only where its fragment
limit allows. No probe places a UFS volume in an MBR slice of type
0xA5, or lists the fields `fsck_ffs` recomputes on a writer's output.

### E11 Scale

All on the FreeBSD host. ui timings are with `/usr/bin/time -l`.

| Fixture | Shape | ncg | fsck_ffs -n | ufsinspect | time | peak RSS |
| --- | --- | --- | --- | --- | --- | --- |
| e11-big5g | 8g sparse, `-b 32768 -f 4096`, one file of 6144004096 bytes (a byte at 5 GiB, a data block at 6144000000) | 4 | clean | `--summary` exit 0 | 1.0 s | 40 MB |
| e11-big5g | same, `--tree` | | | exit 0, entry `/big file 6144004096 ... unhashed(6144004096 bytes)` | 1.0 s | 39 MB |
| e11-dir100k | 2g, default newfs, `jot -w f 100000 1 \| xargs touch` in `/d` | 4 | clean, 100003 files | `--summary` exit 0 | 7.0 s | 93 MB |
| e11-dir100k | same, `--tree` (100003 entries, equal to the manifest count) | | | exit 0 | 12.2 s | 239 MB |
| e11-groups | 64g, default newfs | 105 (625 MB each, 80128 inodes) | clean | exit 0 | 7.6 s | 71 MB |
| e11-groups4k | 64g, `newfs -O2 -U -b 4096 -f 512` | 7082 (9.25 MB each, 9488 inodes) | clean | `--summary` exit 0, 7082 group sections | 73 s | 77 MB |

* Files past 4 GiB: the big file's inode has `di_size 6144004096`, `di_db`
  all zero, `di_ib 0 5072 0` (double indirect only) and the block map `hole
  lbn=0 blocks=4108 / indirect level=2 / ... data lbn=163839-163840` and
  `data lbn=187500`. The kernel writes it, FreeBSD's read-only mount reports
  it (manifest SHA-256 088945c4...), fsck is clean and ui maps it with no
  problem. 5 GiB at 32 KiB blocks needs only the double level; triple
  indirection is E3's and, for the writer, the `triple` output's
  ([fsimg writer output](#fsimg-writer-output)).
* A 100000-entry directory is clean in fsck; ui reads every entry and
  `--tree` equals the kernel manifest in count. Memory grows with the tree
  (93 MB summary, 239 MB tree) and time stays under 13 s.
* Many groups: a default newfs of 64 GiB gives only 105 groups. Thousands
  need 4 KiB blocks with 512-byte fragments (7082 groups on 64 GiB, so 2000
  groups are reached at about 18 GiB). Run time is 73 s for 7082 groups,
  linear in groups, with memory near 77 MB.
* Limits: ui's `MAX_CLAIM_FRAGS` (2^28), `MAX_INODES` (2^27) and `MAX_DEPTH`
  (4096) were not reached and no `incomplete` line appears. The 64 GiB
  512-byte-fragment volume has 2^27 fragments and 6.7e7 inodes, so a 128 GiB
  volume of that geometry would exceed `MAX_CLAIM_FRAGS`. The 4 TiB volume of
  E1 does exceed the limits and ui reports it incomplete.
* No FreeBSD release VM image was found on the development host or the
  FreeBSD host, so none was examined.
* The capture tool hashes a whole sparse image in Ruby, about five minutes
  per 64 GiB.

### fsimg on the scale fixtures

fsimg lists and verifies the E11 fixtures on the FreeBSD host at the CLI's
smallest budget (`-m 16M`), every run exiting 0. Times are wall clock with
`/usr/bin/time -l`:

| Fixture | `t` | `W` | `W -d` |
| --- | --- | --- | --- |
| e11-dir100k | 3.8 s, 10.3 MB RSS, 100002 entries | 1.06 s, 11.3 MB | 1.24 s, 11.3 MB |
| e11-big5g | 0.00 s, 5.5 MB | 0.01 s, 6.6 MB | 0.01 s, 6.6 MB; reads the 69632 stored bytes, not the holes |
| e11-groups | 0.00 s | 0.07 s, 6.6 MB | 0.07 s |
| e11-groups4k | 0.00 s | 0.7 s, 6.8 MB | 0.67 s |

At the default budget peak RSS stays under 25 MB. Memory does not grow
with volume size, file size or directory width: the 64 GB volume of 7082
groups verifies in 6.8 MB, and the 100000-entry directory adds about 5 MB.
Time grows with the number of groups. `truss -c` counts 6859 `pread` calls
for `W` on e11-dir100k and 35438 on e11-groups4k. Extracting e11-dir100k
takes 64 s wall for about 4 s of CPU, the rest being host file creation.
The CLI reports no scratch counter, so peak scratch is not measured here,
and no fixture has blocks above 32 KiB.

## fsimg reader comparison

fsimg lists and extracts every E1 to E6 and E8 fixture on the FreeBSD host
and the result is compared with the fixture's kernel-mount manifest: names,
kinds, sizes, modes, owners, modification and birth times, device numbers,
link targets and the SHA-256 of every file. Of 71 images, 61 agree in every
field, 18274 entries listed and 17761 files hashed; e2-inodes2 and
e3-holes-4k agree on listing, their sparse files exceeding the extraction
limit. ufs2-kinds, ufs1-kinds, e3-tails-32k, e3-tails-4k512 and e4-many
give the same result bare, inside GPT, inside GPT in a fixed VHD, and
compressed with gzip, xz and zstd. The rest:

| Fixture | Outcome | Why |
| --- | --- | --- |
| e1-o1-224k-invalid, e1-mk-v1-auto-invalid | `FSIMG_ECORRUPT`, `fs_size < 8 * fs_frag` | FreeBSD refuses them too |
| e5-kinds1, e5-kinds2 | `FSIMG_EUNSUPPORTED` naming `/sl-empty` | An empty symbolic link target is unsupported and ends the walk |
| e5-whiteout2 | `FSIMG_EUNSUPPORTED` naming the whiteout | A whiteout fails its directory's preparation |
| e4-names1, e4-names2 | 13 names omitted with a warning | Names outside the portable profile |
| e2-gen1, e2-inodes1 | UFS1 modification times at or past 2^31 s differ | fsimg reads the unsigned word; the kernel shows a time later than the present as the present |
| e3-triple-32k | Listing only | No manifest; extraction reaches the output limit |

## fsimg writer output

Every output below is written by fsimg's UFS2 writer. The dir100k, groups
and triple outputs come from a build of revision `5f4ab694`, which registers
the writer; the others come from a build of revision `88a684a6` whose only
change put the then unregistered writer descriptor in the registry. The
writer's sources (`lib/formats/ufs/write-*.c`) are the same in both. The writer runs on the FreeBSD
host, from a source tree on the host's ZFS, and the outputs are
qualified with `tools/ufs/qualify.rb` (`-p 1` for a GPT disk). Each record
keeps the checks' outputs and the image's SHA-256 but not the image; the
records are on the FreeBSD host under `~/fsimg-ufs-qualify/NAME`, NAME being
the output's name below (`pair-F-B` for a fragment/block pair), with the
`fsimg c` arguments in each record's `create.txt`. All records show the same
host identity and tool hashes as the [FreeBSD host](#freebsd-host) table,
and `fsimg -V` 0.1.0; the tools run under the host's Ruby 4.0.7. The Linux
column is `tools/ufs/qualify-linux.sh` in the colima VM (kernel
`7.0.0-38-generic`, module `fs/ufs/ufs.ko.zst`, GNU findutils 4.9.0, GNU
coreutils 9.4) on a copy of the same image, whose manifest is compared with
the record's `ro.txt` by `diff`: "same" is no difference. Each record also
holds that run's manifest (`linux.txt`), the difference (`linux-diff.txt`)
and its errors (`linux-err.txt`). Three images are too large for a copy
into the macOS home: dir100k and groups, whose holes the copy would fill,
and triple, 1.05 GiB of allocated data. They are instead streamed into the
VM's own disk (`gzip -c` on the host, `gunzip -c | dd conv=sparse` in the
VM, the SHA-256 checked against the record) and listed by running
`tools/ufs/qualify-linux-vm.sh` there directly, which is what
`qualify-linux.sh` runs.

The trees:

* **empty**: no entries.
* **small**: `a` (6 bytes), `d/b` (70000 random bytes), `d/c` (1.5 MiB
  random, past the direct blocks at every block size used), an empty `f0`, an empty
  directory `e`, and `l`, a symbolic link to `a`.
* **deep**: 60 nested directories, with a file at every tenth level.
* **dir100k**: one directory `d` of 100000 empty files `f1` to `f100000`,
  E11's large directory.
* **wide**: `w1` with 3000 one-line files, a directory of more than one
  block, and `w2` with 100 empty files whose names are 244 bytes.
* **sparse**: a 16 MiB file with data at 0, 1 MiB and its last 4 KiB, a
  1 MiB file that is one hole, a 3 MiB file with data only in its last
  KiB, and a small file, all sparse on the host.
* **large**: a 5 GiB sparse file with data at 0, across 2^32 and at its end,
  and a small file.
* **triple**: `big`, 1084228584 bytes (1034 MiB and 1000 bytes) of random
  data, and a small file. At 4096-byte blocks triple indirection starts at
  byte 1075888128, past 12 direct, 512 single and 512 * 512 double
  indirect blocks, so the last 2037 of `big`'s 264705 blocks lie beneath
  the triple indirect pointer.
* **every**: files of 0, 1, 4096, 32768, 40000 and 1048576 bytes; modes
  0600, 4755 and 2755; directories of modes 0700, 0711 and 1777; a UTF-8
  name and a name with a space; modification times in 1970 and in 2100;
  symbolic links of 3 bytes (stored in the inode), 200 and 1000 bytes
  (stored in blocks) and one to a directory; a FIFO; a subdirectory
  `sub/deeper` holding a file. fsimg does not import
  a host FIFO, so this tree is written from its `mtree -c -k
  type,uid,gid,mode,time,size,link` manifest as an `@` operand; fsimg
  imports host hard links as separate files, so no tree holds one.
* **full**: small plus a random filler whose size a bisection makes the
  largest that fsimg accepts in an exact 4 MiB volume.

Outputs are bare `ufs2` unless named `-gpt` (`ufs2/gpt`). Host trees are
written with `-p`; the pair outputs add `-o block=B -o cluster=F` to the
small tree, and the groups output, E11's many groups, writes the small tree
with `-o block=4096 -o cluster=512 -s 25769803776`, a 24 GiB volume of
512-byte fragments whose group count the notes below give. The triple
output writes its tree with `-o block=4096 -o cluster=4096`. The fsck column
gives `fsck_ffs -n -f`'s summary of used and
free fragments as written, and the fsck after column the used fragments
after the read-write cycle.

Each column is one or two of `qualify.rb`'s checks. RO compare is
`ro-mount` and `ro-compare`: the read-only mount's manifest equals the
source's in every entry's kind, permissions, owner, group, size,
modification time, link count, SHA-256 and link target, except that
directory sizes are not compared, directory link counts are checked as 2
plus the subdirectories, and the root, which fsimg makes itself, is checked
for mode 0755 and owner and group 0 but not for its time; every file flag
is 0. RW cycle is `rw-mount` and `rw-cycle`: a read-write mount removes the
largest file, appends a line to the first other file, creates `./qualify`
with `new` (written, then appended to), `blocks` (zeros, as many bytes as
the removed file had, at most 256 KiB) and `gone` (written, then removed),
and unmounts, and the read-write manifest then holds exactly the expected
kinds, sizes, SHA-256 sums and link targets.

| Output | Volume bytes | Entries | fsck | RO compare | RW cycle | fsck after | fsimg W / t | Linux |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| empty | 262144 | 1 | 1 used, 14 free | pass | pass | pass, 3 used | pass / pass | same |
| small | 2097152 | 8 | 414 used, 25 free | pass | pass | pass, 88 used | pass / pass | same |
| deep | 528384 | 67 | 67 used, 13 free | pass | pass | pass, 69 used | pass / pass | same |
| wide | 25268224 | 3103 | 3023 used, 2833 free | pass | pass | pass, 3025 used | pass / pass | same |
| dir100k | 818806784 | 100002 | 401 used, 193142 free | pass | pass | pass, 404 used | pass / pass | same |
| sparse | 22282240 | 5 | 5146 used, 13 free | pass | pass | pass, 1108 used | pass / pass | same |
| large | 5555453952 | 3 | 1311050 used, 21 free | pass | pass | pass, 68 used | pass / pass | not run |
| triple | 1123000320 | 3 | 265227 used, 0 free | pass | pass | pass, 69 used | pass / pass | same |
| every | 1613824 | 25 | 300 used, 21 free | pass | pass | pass, 102 used | pass / pass | same |
| 512/4096 | 2396160 | 8 | 3236 used, 19 free | pass | pass | pass, 678 used | pass / pass | same |
| 1024/4096 | 2052096 | 8 | 1620 used, 7 free | pass | pass | pass, 342 used | pass / pass | same |
| 2048/4096 | 1925120 | 8 | 812 used, 3 free | pass | pass | pass, 174 used | pass / pass | same |
| 4096/4096 | 1863680 | 8 | 408 used, 0 free | pass | pass | pass, 90 used | pass / pass | same |
| 1024/8192 | 2080768 | 8 | 1617 used, 22 free | pass | pass | pass, 339 used | pass / pass | same |
| 2048/8192 | 1949696 | 8 | 811 used, 8 free | pass | pass | pass, 173 used | pass / pass | same |
| 4096/8192 | 1892352 | 8 | 408 used, 3 free | pass | pass | pass, 90 used | pass / pass | same |
| 8192/8192 | 1867776 | 8 | 206 used, 0 free | pass | pass | pass, 48 used | pass / pass | refused |
| 2048/16384 | 2064384 | 8 | 815 used, 24 free | pass | pass | pass, 177 used | pass / pass | same |
| 4096/16384 | 1998848 | 8 | 410 used, 9 free | pass | pass | pass, 92 used | pass / pass | same |
| 8192/16384 | 1916928 | 8 | 207 used, 4 free | pass | pass | pass, 49 used | pass / pass | refused |
| 16384/16384 | 1884160 | 8 | 106 used, 0 free | pass | pass | pass, 28 used | pass / pass | refused |
| 4096/32768 | 2097152 | 8 | 414 used, 25 free | pass | pass | pass, 88 used | pass / pass | same |
| 8192/32768 | 1998848 | 8 | 209 used, 10 free | pass | pass | pass, 47 used | pass / pass | refused |
| 16384/32768 | 2031616 | 8 | 107 used, 4 free | pass | pass | pass, 27 used | pass / pass | refused |
| 32768/32768 | 2064384 | 8 | 56 used, 0 free | pass | pass | pass, 17 used | pass / pass | refused |
| 8192/65536 | 2293760 | 8 | 213 used, 26 free | pass | pass | pass, 47 used | pass / pass | refused |
| 16384/65536 | 2293760 | 8 | 109 used, 10 free | pass | pass | pass, 27 used | pass / pass | refused |
| 32768/65536 | 2359296 | 8 | 57 used, 4 free | pass | pass | pass, 17 used | pass / pass | refused |
| 65536/65536 | 2424832 | 8 | 31 used, 0 free | pass | pass | pass, 12 used | pass / pass | refused |
| full | 4194304 | 9 | 846 used, 25 free | pass | pass | pass, 480 used | pass / pass | same |
| groups | 25769803776 | 8 | 3236 used, 37664377 free | pass | pass | pass, 678 used | pass / pass | same |
| empty-gpt | 1327616 disk | 1 | 1 used, 14 free | pass | pass | pass, 3 used | pass / pass | same |
| small-gpt | 3162624 disk | 8 | 414 used, 25 free | pass | pass | pass, 88 used | pass / pass | same |
| every-gpt | 2679296 disk | 25 | 300 used, 21 free | pass | pass | pass, 102 used | pass / pass | same |

The pair rows name fragment/block sizes; the writer's default, used by every
other row but groups and triple, is 4096/32768. In every record `fsck_ffs`
prints only its headings and summary and exits 0, before and after the
cycle, and fsimg verifies the image after the cycle and lists exactly its
entries. The kernel mounts every volume read-only and read-write, the GPT
ones through the partition GEOM finds on the `md` unit.

What the record shows beyond pass and fail:

* **Linux refusals.** The Linux driver refuses the ten volumes whose
  fragment exceeds 4096 bytes, logging `ufs_fill_super(): fragment size N
  is too large` for N of 8192, 16384, 32768 and 65536. This is the
  driver's limit, not the image's: FreeBSD mounts all ten and `fsck_ffs`
  passes them.
* **Large output on Linux.** The large output has no Linux comparison: the
  writer stores no holes, so its image is 5.2 GiB of allocated data, and
  its record does not keep the image.
* **Scale.** dir100k's directory of 100000 entries passes every check and
  the Linux comparison; the writer sizes that volume at 818806784 bytes, 4
  groups of 25088 inodes, nearly all of it free fragments, because the
  inodes set the size. The groups volume has 2656 cylinder groups (`dumpfs`:
  `ncg 2656`, `fpg 18952`, `ipg 9488`) and allocates 14 MiB of its 24 GiB on
  the host.
* **Triple indirection.** In the triple image `fsdb -r`'s `blocks` for `big`
  (inode 3) shows the third-level indirect block at block 272126, over
  logical blocks 262668 to 264704, and `dumpfs` gives `nindir 512` and
  `ncg 23`. `fsck_ffs` accepts the pointer tree, and FreeBSD's read-only mount
  and Linux both give `big` its source SHA-256, so both kernels read the
  data beneath the triple indirect pointer as written. fsimg's own checks
  run after the read-write cycle has removed `big`, so this record does not
  show fsimg reading it. The writer sizes the volume to its contents:
  `fsck_ffs` finds no free fragment.
* **No holes.** The writer stores no holes (see the design's emitted
  profile): the sparse tree's 20 MiB of files take 5146 fragments, and the
  large file allocates all of its 5 GiB.
* **Full volume.** At 4 MiB the bisection leaves 25 free fragments, all in
  partly used blocks and none a whole free block. Adding a 1-byte file to
  the tree outside the record, `fsimg c` refuses the 4 MiB volume and names
  a fit at 4227072 bytes, one block more. The writer places each entry from
  a block boundary unless it is smaller than a block and fits in the
  cursor's block (`lib/formats/ufs/write-plan.c`, "Layout"), so fragments a
  tail leaves free before the next block-sized entry stay free; that is the
  likely reason, not confirmed against the plan's numbers. The read-write
  cycle there removes the filler before it writes, so it does not exercise
  writing into those fragments.
* **No MBR outputs.** fsimg refuses UFS inside MBR until
  [E10](#e10-writer-probes) gives evidence for it, so `ufs2/mbr` has no row.
* **The root directory.** fsimg makes the root itself, with mode 0755 and
  owner and group 0 whatever the source directory's metadata; its time is
  the volume's creation time (`write-plan.c`), which the record does not
  compare.

## Evidence answers

Each evidence question of [the plan](ufs-plan.md#evidence-questions) with its
answer and fixtures, or its open status and what it blocks. An open item
leaves the design's stated safe default in force.

### E1 Superblock locations and hashes

Answered. newfs and makefs write the UFS2 primary at 65536 and the UFS1
primary at 8192, with `fs_sblockloc` 65536 and 8192 equal to the place on
every fixture; makefs `fs_sblockactualloc` is 0 on the primary and the
copies, newfs's is the copy's own byte offset. The only stale case FreeBSD
skips is the UFS1 first backup at 65536 on a 65536-byte-block volume (ENOENT,
retry at 8192); a newfs -O2 over UFS1 wipes only the old magic (`mkfs.c` line 544), and
`FS_BAD_MAGIC` aborts with EINVAL (source only). Hashes: UFS2 newfs sets
`fs_flags` bit `0x200` and `fs_metackhash` `0x7`, UFS1 and makefs set none;
the superblock hash is CRC-32C, seed `~0`, no final inversion, over
`fs_sbsize` bytes with `fs_ckhash` zeroed. Backup copies differ from the
primary in the fields listed under E1 and nowhere else. Fixtures: every E1
fixture, `e6-o2-*`, `e8-*`.

### E2 Inodes

Answered. Owners to 4294967294 round-trip, with 4294967295 meaning "no
change"; UFS2 stores any 64-bit time and UFS1 the low 32 bits, and a fresh
UFS1 read shows times later than the present as the present; the kernel never
writes nanoseconds outside 0 to 999999999; `di_gen` is random and re-randomized
on reuse; UFS2 carries `di_ckhash` on every inode; `di_blocks` counts data,
indirect and extended-attribute fragments in sectors. Fixtures: `e2-inodes2`,
`e2-inodes1`, `e2-gen2`, `e2-gen1`.

### E3 Data

Answered. A file's tail is a fragment run only while its last block is among
the first 12; later blocks are always whole. Holes occur only before the last
block of a file and are zero pointers at every level, and sparse images
reach triple indirection and the 2^51-byte range on UFS2. UFS1 triple
indirection was not run. Fixtures: `e3-tails-32k`, `e3-tails-4k512`,
`e3-holes-4k`, `e3-triple-32k`.

### E4 Directories

Answered. Kernel deletions merge a record into its predecessor and zero the
name bytes; an emptied chunk is one record of inode 0, length 512, type 0, and
an emptied directory shrinks to one chunk; `d_type` is never 0 on a record
with a nonzero inode on any producer; names of 1 to 255 bytes are stored
without validation. Makefs-written devices are not covered (no source tree can
hold a device without root, and no spec file was run), so that sub-case
rests on the design's default. Fixtures: `e4-names2`, `e4-names1`,
`e4-del-a`, `e4-del-b`, `e4-del-b1`, `e4-del-c`, `e4-many`, `e4-makefs`,
`e4-makefs1`.

### E5 Kinds

Answered. UFS2 stores `di_rdev` as FreeBSD's `dev_t`; UFS1 stores a 32-bit
word that FreeBSD sign-extends into `st_rdev`. The inline symbolic-link limit is 120
bytes on UFS2 and 60 on UFS1; 1023 bytes is the longest target, and the
kernel creates an empty target that fsimg refuses. Whiteouts are records of
`d_ino=1`, `d_type=14` (UFS2 only; UFS1 not captured). Sockets are mode
`0140755` with type 12. Fixtures: `e5-kinds2`, `e5-kinds1`, `e5-whiteout2`.

### E6 Lazy initialization

Answered. A fresh newfs UFS2 volume has `cg_initediblk` of `MIN(ipg, 2 *
INOPB)` in every group; the kernel raises it by `INOPB` per allocation step
up to `ipg` and never lowers it; bytes beyond it are not zeroed by newfs and
can be stale on a re-newfs'd volume; UFS1 never uses the field. Fixtures:
`e1-o2-64m`, `e6-o2-600`, `e6-o2-3000`, `e6-o2-renewfs`, `e6-o1-*`.

### E7 Live states

Partly answered. Answered: unclean, soft-updates, journaled, snapshot, ACL
and extended-attribute volumes (fixtures `e7-su-*`, `e7-suj-*`, `e7-snap*`,
`e7-acl-*`, `e7-extattr`), including the journal record kinds, the SUJ,
ACLS and NFS4ACLS flags and the snapshot inode. Open: quota volumes with quotas
enabled (`quotacheck` and `quotaon` need an fstab entry the capture tool
cannot supply; only empty quota files exist), gjournal (no provider can be
attached), a snapshot taken under write load, a volume with several
snapshots, and a copy taken during a directory rename, which would show
what a kernel leaves on disk between the rename's updates and what its
read-only mount then lists. They block the quota-file and gjournal
confirmations of stages 3 and 5; the design's defaults (quota files as
plain files, a gjournal volume refused whether or not it is clean, a
directory under two names or with a stale `..` refused by the parent
rule) apply.

### E8 UFS1

Answered. The UFS1 fields newfs and makefs write are in the E8 table;
`cg_initediblk` is 0; the claim equals the place after the compat step for
both old specimens (raw 0); `fs_old_cpg` is 1 for newfs and makefs, 9 for the
2.2.8 specimen and 80 for the 1.0 specimen. NetBSD and OpenBSD UFS1 specimens
belong to E9. Fixtures: `e8-*`, `e1-o1-*`, `e1-mk-v1-*` and the two
specimens.

### E9 Foreign producers

Partly answered. Answered: big-endian identity of UFS1 and UFS2 (the swapped
magic), refused by name by ui and by FreeBSD fsck, and clean reads of
`kusumi/makefs` version 1 and 2 output (`e9-*`). Open: NetBSD's `fs_clean`
byte at clean unmount, the log version byte at 864, the quota magic at 904,
the `LABL` check, `0x19012038` extended-attribute images, WAPBL and whether
current NetBSD formatters write rotational-layout UFS1 tables; no NetBSD guest
exists and `kusumi/makefs` has no option for them. This blocks the
foreign-producers text and the NetBSD volume-state sentence of the design; its
stated defaults (refuse a volume with flag 0x100 when byte 864 or 865 is
nonzero, otherwise stay not clean) apply.

### E10 Writer probes

Partly answered. Answered: `fsck_ffs` and the FreeBSD kernel accept the
writer's output, and the Linux driver reads it read-only for fragments up to
4096 bytes ([fsimg writer output](#fsimg-writer-output)).
Open: a UFS volume in an MBR slice of type 0xA5, and the fields `fsck_ffs`
recomputes.

### E11 Scale

Partly answered. Answered: files past 4 GiB (`e11-big5g`), a 100000-entry
directory (`e11-dir100k`), thousands of groups (`e11-groups4k`, 7082) and
ui's time and memory on each; the writer's output qualifies with a file past
4 GiB, triple indirection, a 100000-entry directory and 2656 groups ([fsimg
writer output](#fsimg-writer-output)). Open: a volume of 2 TiB or more (the
host ran a 64 GiB stand-in and the 4 TiB sparse `e1-o2-4t` of E1, which ui
reports incomplete) and whole-volume memory at 100000 groups or more; they
block stage 5's memory budget, which falls back to the design's bounds.

## Design discrepancies

Contradictions between the evidence above and
[the format design](../specs/design-ufs.md), stated as findings for the
design revision. [The format design](../specs/design-ufs.md) incorporates them.
Line numbers are the design's at the time of the experiments.

1. Lines 603 to 605 (a newfs copy's "totals, time and hash differ from the
   primary's"): the time does not differ. On every newfs fixture the copies
   equal the primary in `fs_time`, `fs_clean` and `fs_flags`; the differing
   fields are `fs_cstotal` (`fs_old_cstotal` on UFS1), `fs_sblockactualloc`
   and `fs_ckhash`, and after a mount and use also `fs_fsmnt` and
   `fs_mtime`. Fixtures `e1-o2-64m`, `e1-o1-64m`, `e6-o2-3000`.
2. Lines 1247 to 1249 (a copy's `fs_sblockactualloc` "is its own offset or
   zero"): group 0's copy of a UFS1 volume with 65536-byte blocks holds 8192
   (`e1-o1-b65536-f8192`, ui "neither 65536 nor 0"). The rule rejects a
   volume newfs writes and fsck accepts. That copy is also the one
   `readsuper()` skips with ENOENT.
3. Lines 1253 to 1255 (a UFS2 recovery record "must equal the primary's four
   values"): after growfs the record keeps the old `fs_ncg` (7 against 222 and
   885, and 4 against 256) while fsck is clean (`e1-grow-small-2g`, `-8g`,
   `e1-grow-def-4g`). The rule rejects valid grown volumes; the check should
   cover the three fields growfs does not change, or be dropped.
4. Lines 1251 to 1253 (the backup comparison list, provisional E1 and E7): the
   sets under E1 answer it. growfs copies equal the primary in all fields
   other than the layout, and makefs copies are byte identical.
5. Line 1471 (bytes 0 to 65535 zero except the 20-byte recovery record):
   holds for fresh newfs UFS2 and makefs v2 output. On a UFS2 newfs over a
   UFS1 volume bytes 8192 to 9551 keep 104 nonzero bytes of the old
   superblock (`e1-o2-stale-o1`). Only the writer's output is bound by the
   line, so the line stands; an oracle on a re-newfs'd volume does not satisfy
   it.
6. Line 1465 (`fs_flags` `0x200` alone): newfs -O2 sets `0x202` by default (soft
   updates on). `fs_metackhash` 7 and `fs_old_flags` 0x80 are confirmed. The
   writer's choice differs from the oracle default; this is a decision, not a
   fault.
7. Lines 248 to 250 (`fs_maxcontig` provisional, E1): confirmed as 1048576 /
   bsize on newfs (256, 128, 64, 32, 16). makefs writes 2, 16 and 8 at the
   sizes shown, and its volumes pass fsck, so a check can flag only a value
   above its bound.
8. Line 1724 (tests "from the minimum size"): newfs writes a volume FreeBSD
   refuses (UFS1 at 224 KiB, `e1-o1-224k-invalid`) and valid minimum volumes
   (`e1-o1-min` 256 KiB, `e1-o2-min` 320 KiB) that fsck reports as having
   missing blocks in the bit maps and ui as a `cg_clustersum` disagreement.
   The tests need an explicit minimum, and verification of a one-group volume
   of that size cannot be required to pass if it must agree with fsck on
   newfs output. `makefs -o version=1` with no `-s` also writes an invalid
   volume (`e1-mk-v1-auto-invalid`).
9. Lines 837 and 838 (`fs_old_cpg` range 1 to fpg, provisional E8 and E9):
   confirmed (newfs 1, makefs 1, 2.2.8 9, 1.0 80). The 2.2.8 specimen shows
   `fs_old_cpg * spc` (25920) exceeding `fs_size`, so `fpg` may exceed the
   volume's fragments in a single-group volume.
10. Lines 404 to 410 (UFS1 claim equals place, provisional E8 and E9):
    confirmed for every newfs and makefs UFS1 fixture and, after the compat
    step, for the old specimens, whose raw `fs_sblockloc` is 0. The equality
    for those specimens depends on step 2 of the open order (lines 561 to
    564): `ffs_oldfscompat_read` fills the claim when the old-flags bit is
    clear.
11. Lines 1300 to 1303 (a grown volume whose summary area lies outside group
    0, provisional E1): confirmed. fsck reports the 2 GiB and 8 GiB grown
    volumes consistent and ui verifies every group; the only ui problem is
    item 3.
12. Lines 715 to 717 (UFS1 rotational-layout tables refused through the
    position count): confirmed by the 1.0 specimen (`fs_old_nrpos` 8, FreeBSD
    fatal "fs_old_nrpos (8) != 1").
13. Lines 1102 to 1105 (the UFS1 device word "is read as unsigned ... differs
    from FreeBSD, whose own read widens the word as a signed value"): the
    statement is confirmed. `e5-kinds1` shows `0xffffffff80000000` and
    `0xffffffffffff00ff` for the words stored as -2147483648 and -65281, so
    FreeBSD sign-extends; fsimg's unsigned read is its own policy.
14. Lines 1089 and 1090 ("E5 records whether FreeBSD creates an empty
    target"): FreeBSD creates one on both versions and fsck accepts it. The
    `FSIMG_EUNSUPPORTED` answer stands and the sentence can name the result
    (`e5-kinds2`, `e5-kinds1`).
15. Lines 968 to 970 (out-of-range nanoseconds, "E2 records whether any
    kernel or formatter writes such a value"): the kernel refuses them with
    EINVAL, so no producer here writes one and the clamping clause has no
    producer (`e2-inodes2`).
16. Lines 1186 to 1188 (provisional E4, type 0): no producer writes type 0 on
    a record with a nonzero inode. The only type-0 record is the kernel's
    empty chunk (`d_ino=0`, `d_reclen=512`, `d_namlen=0`), so the chunk rules
    must allow `d_ino=0` and `d_namlen=0` records of any length
    (`e4-del-c`).
17. Directory shrinking (the design is silent): the kernel keeps a directory's
    size when entries are deleted and shrinks it to one chunk when the last
    entry goes (`e4-del-c`, `shr`). Not a contradiction; the design can state
    it.
18. Lines 746 and 748 (an unclean volume is read "normally ... with every
    validation check"): ui stops at the root directory of `e7-suj-unclean`
    because inode 2's `di_blocks` is 64 where the claims give 8, while the
    kernel lists the directory and fsck calls the count fixable (INCORRECT
    BLOCK COUNT I=2). On a volume that is not clean a `di_blocks`
    disagreement, a count a live kernel updates lazily, must not stop the
    directory read; the Inodes section needs to say which counts are findings
    only on a not-clean volume.
19. Line 748 and the paragraph at lines 776 to 785 (the not-clean journal row,
    provisional and `unsupported` until E7): E7 confirms the record kinds and,
    on `e7-suj-load`, the listing equality. A clean unmount keeps journal
    records (`e7-suj-clean`), so records alone mark nothing. The row can be
    confirmed once item 18 is resolved.
20. Line 748 (`info` "reports a journal not replayed"): no field separates a
    replayed from a not-replayed journal on a clean volume; only `fs_clean` 0
    with flag 0x008 marks it, so the wording needs `fs_clean` 0 as the
    signal.
21. Lines 674 to 685 (NetBSD log bytes 864 and 865): not contradicted. E7
    confirms FreeBSD volumes keep bytes 864 to 871 zero, clean and unclean,
    with soft updates, journal, snapshot, ACL and quota options; the NetBSD
    side has no specimen (E9).
