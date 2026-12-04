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
file or its standard input: `newfs`, `tunefs` and `growfs` on its unit,
`resize`, `mount ro|rw` with a fixed list of UFS mount options (`acls`,
`nfsv4acls`, `userquota`, `groupquota`, `noatime`, `async`, `sync`,
`noexec`, `nosuid`; `mount(8)` would run a program that `mountprog=`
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

One section per experiment E1 to E11 of the plan, naming its fixtures.

## Evidence answers

Each evidence question of the plan with its answer and fixtures, or its open
status and what it blocks.
