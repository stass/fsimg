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
vnode -f`, and runs step lines read from a file or its standard input:
`newfs`, `tunefs` and `growfs` on its unit, `resize`, `mount ro|rw`,
`umount`, `root COMMAND` (a root shell in the mount point, for `mknod`,
`chown`, `chflags`, `setfacl`, `setextattr`, `mksnap_ffs` and kernel file
operations), `record FILE` (the mounted tree's `find`, `stat`, SHA-256,
link targets and extended attributes) and `copy FILE` (the image as it is,
the live state while mounted). Before every privileged command it checks
with `mdconfig -lv` that exactly one unit is backed by its copy and that it
is the unit its own attach returned; no step takes a device name. On exit,
failure, `SIGINT`, `SIGTERM`, `SIGHUP` or `SIGPIPE` it unmounts its mount
point and detaches every unit backed by its copy, then removes the run
directory; when a unit or mount remains it keeps the directory, names it
and exits non-zero. Its header comment gives the full interface.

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

## Linux kernel oracle

The Linux check VM's `ufs` module configuration and its read-only loop-mount
procedure for `ufstype=ufs2` and `44bsd`.

## Per-experiment observations

One section per experiment E1 to E11 of the plan, naming its fixtures.

## Evidence answers

Each evidence question of the plan with its answer and fixtures, or its open
status and what it blocks.
