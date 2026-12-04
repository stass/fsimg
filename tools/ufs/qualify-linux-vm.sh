#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
#
# The VM side of qualify-linux.sh, which feeds it to "sh -s" in the colima
# VM of the Linux check:
#
#   sh -s IMAGE INDEX <qualify-linux-vm.sh
#
# INDEX is the partition holding the volume, 0 for a bare volume. It
# attaches IMAGE read-only to a loop device, mounts the volume with
# "-t ufs -o ro,nosuid,nodev,noexec,ufstype=ufs2" on a fresh directory,
# prints its manifest (qualify-linux.sh gives the format) and, on exit or
# interruption, unmounts, detaches and removes the directory. A step of
# that release that fails is reported and fails the run. The mount takes
# the image root's permissions, normally 0755, so nosuid, nodev and noexec
# keep the image's set-id programs and device nodes from serving any VM
# user while it is mounted. The mount, the listing (which reads every
# file whatever its owner) and the release run under the VM user's
# passwordless "sudo -n".
#
# The image is untrusted, and its names are not read back as paths: the
# privileged find walks the mount itself and hashes each regular file by
# an -exec on the path it reached, starting at the mount point, following
# no symbolic link and staying on the mounted filesystem, so every file
# read lies beneath the mount. A name or link target holding a tab or a
# newline would make the line records ambiguous; find prunes such an entry
# and fails the run. find matches names in the C locale, where every byte is
# a character: in a UTF-8 locale a pattern does not match a name holding an
# invalid sequence, which would let such a name through.

PROG=qualify-linux-vm.sh
set -eu
image=$1 part=$2
[ "$part" != 0 ] || part=
mnt='' loop='' mounted='' list=''
tmp=${TMPDIR:-/tmp}

release() {
	rc=$1
	trap "" INT TERM HUP PIPE
	# Each step runs whatever happened in the one before it: a diagnostic
	# that cannot be written, such as to a closed standard error, must not
	# stop the release, and rc keeps the failure.
	set +e
	# A signal during mount runs this before mounted is set, so the mount
	# point itself is asked too.
	if { [ -n "$mounted" ] || mountpoint -q "$mnt" 2>/dev/null; } &&
	    ! sudo -n umount "$mnt"; then
		echo "$PROG: cannot unmount $mnt" >&2
		rc=1
	fi
	if [ -n "$loop" ] && ! sudo -n losetup -d "$loop"; then
		echo "$PROG: cannot detach $loop" >&2
		rc=1
	fi
	if [ -n "$mnt" ] && ! rmdir "$mnt"; then
		echo "$PROG: cannot remove $mnt" >&2
		rc=1
	fi
	if [ -n "$list" ] && ! rm -f "$list" "$list.out"; then
		echo "$PROG: cannot remove $list" >&2
		rc=1
	fi
	exit "$rc"
}
trap 'release $?' EXIT
trap "exit 130" INT
trap "exit 143" TERM
trap "exit 129" HUP
# The caller going away closes the pipe; the release must still run.
trap "exit 141" PIPE

sudo -n modprobe ufs
list=$(mktemp "$tmp/fsimg-ufs-list.XXXXXXXX")
mnt=$(mktemp -d "$tmp/fsimg-ufs.XXXXXXXX")
if [ -n "$part" ]; then
	loop=$(sudo -n losetup -r -P -f --show "$image")
	dev=${loop}p$part
	for _ in 1 2 3 4 5; do
		[ -b "$dev" ] && break
		sleep 1
	done
else
	loop=$(sudo -n losetup -r -f --show "$image")
	dev=$loop
fi
sudo -n mount -t ufs -o ro,nosuid,nodev,noexec,ufstype=ufs2 "$dev" "$mnt"
mounted=1

# One line per entry: path, kind, permissions, uid, gid, size, time, link
# count and link target as find prints them, then sha256sum's "SUM  -"
# for a regular file and "-" for anything else. The hash reads the file
# find has just reached, on standard input, so no name is parsed.
#
# A command failing in an "-exec ... ;" only makes that test false and
# never sets find's exit status. So when the hash test is false, the
# expression runs a failing "-exec ... +", whose status find does keep; the
# prune branch for an unsupported name fails the same way. The listing goes
# to a file, not a pipe, so that a failing find fails the run. Every path
# find reaches lies beneath the mount: it starts there, follows no link,
# and the kernel refuses a "/" in a directory entry's name
# (verify_dirent_name, fs/readdir.c).
tabnl=$(printf '\t\n_')
tabnl=${tabnl%_}
# The redirection is the caller's own: only the listing is privileged.
# shellcheck disable=SC2016,SC2024 # expanded by the privileged shell
sudo -n sh -c 'cd -- "$1" && exec env LC_ALL=C find . -xdev \
    \( -name "*[$2]*" -o -lname "*[$2]*" \) -prune \
    -exec sh -c "echo \"a name or link target holds a tab or newline\" >&2; exit 1" sh {} + \
    -o -printf "%p\t%y\t%m\t%U\t%G\t%s\t%T@\t%n\t%l\t" \
    \( -type f \( -exec sh -c "exec sha256sum <\"\$1\"" sh {} \; \
    -o -exec sh -c "echo \"cannot hash a regular file\" >&2; exit 1" sh {} + \) \
    -o ! -type f -printf "-\n" \)' \
    sh "$mnt" "$tabnl" >"$list"

# awk takes a last line without its newline as a whole record, so a listing
# cut short inside its last line would pass the shape check below. find
# fails on every such cut it can see; this refuses one it does not report.
# The x keeps the newline from being stripped; a failing tail fails the
# run, and an empty listing leaves no match.
last=$(tail -c 1 "$list" && echo x)
if [ "$last" != "$(printf '\nx')" ]; then
	echo "$PROG: the listing does not end in a newline" >&2
	exit 1
fi

# The manifest lines, failing on any line not of that shape. find prints
# %T@ with ten fractional digits; the manifest keeps nine.
awk -F '\t' -v prog="$PROG" '
function bad(why) {
	printf "%s: listing line %d: %s\n", prog, NR, why >"/dev/stderr"
	failed = 1
	exit 1
}
NF != 10 { bad("not ten fields") }
$2 == "f" {
	if (length($10) != 67 || substr($10, 65) != "  -" || substr($10, 1, 64) ~ /[^0-9a-f]/)
		bad("no SHA-256 for a regular file")
	sum = substr($10, 1, 64)
}
$2 != "f" {
	if ($10 != "-")
		bad("a SHA-256 for an entry that is not a regular file")
	sum = "-"
}
{
	sec = $7
	frac = ""
	if (index($7, ".") > 0) {
		sec = substr($7, 1, index($7, ".") - 1)
		frac = substr($7, index($7, ".") + 1)
	}
	frac = substr(frac "000000000", 1, 9)
	printf "%s\t%s\t%s\t%s\t%s\t%s\t%s.%s\t%s\t%s\t%s\n", $1, $2, $3, $4, \
	    $5, $6, sec, frac, $8, sum, ($9 == "" ? "-" : $9)
}
END { if (failed) exit 1 }
' "$list" >"$list.out"
LC_ALL=C sort -t "	" -k1,1 "$list.out"
