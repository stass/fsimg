#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
#
# Print the manifest of a UFS2 image as the Linux kernel's read-only ufs
# driver shows it, in the colima VM of the Linux check (docs/build.md,
# docs/ufs-research.md "Linux kernel ufs driver"). Run on macOS:
#
#   qualify-linux.sh [-p INDEX] IMAGE >linux.txt
#
# IMAGE must lie under $HOME, which the VM sees at the same path. With -p
# the volume is partition INDEX of a partitioned IMAGE. The output has the
# line format of qualify.rb's manifests, so it compares with a record's
# ro.txt by diff: path, kind, permission bits, uid, gid, size, modification
# time as SEC.NSEC, link count, SHA-256 or "-", link target or "-",
# tab-separated, in byte order of path.
#
# In the VM it attaches IMAGE read-only to a loop device, mounts the volume
# with "-t ufs -o ro,ufstype=ufs2" on a fresh directory, and lists it; on
# exit or interruption it unmounts, detaches and removes the directory. The
# mount, the listing (which reads every file whatever its owner) and the
# cleanup run under the VM user's passwordless "sudo -n"; the VM is the
# disposable Linux check VM, not the host. Names holding a tab or a newline
# are not supported.

PROG=qualify-linux.sh
set -eu

usage() {
	echo "usage: $PROG [-p INDEX] IMAGE" >&2
	exit 2
}

part=
while getopts p: opt; do
	case $opt in
	p) part=$OPTARG ;;
	*) usage ;;
	esac
done
shift $((OPTIND - 1))
[ $# -eq 1 ] || usage
[ -z "$part" ] || expr "$part" : '[1-9][0-9]\{0,2\}$' >/dev/null || usage
image=$(cd -- "$(dirname -- "$1")" && pwd -P)/$(basename -- "$1")
[ -f "$image" ] || { echo "$PROG: $1 is not a regular file" >&2; exit 2; }
# colima ssh hands the words to a remote shell, so the path is limited to
# characters that need no quoting.
case $image in
*[!A-Za-z0-9._/-]*) echo "$PROG: $image needs a plainer path" >&2; exit 2 ;;
"$HOME"/*) ;;
*) echo "$PROG: $image is not under $HOME" >&2; exit 2 ;;
esac

# The VM side, read by sh -s from standard input; its arguments are the
# image and the partition index, 0 for none.
# shellcheck disable=SC2016 # expanded in the VM
VM_SCRIPT='
set -eu
image=$1 part=$2
[ "$part" != 0 ] || part=
mnt= loop= mounted= list=
cleanup() {
	trap "" INT TERM HUP PIPE
	# The listing runs in the mount point, which a busy umount refuses.
	cd /
	[ -z "$mounted" ] || sudo -n umount "$mnt" || echo "cannot unmount $mnt" >&2
	[ -z "$loop" ] || sudo -n losetup -d "$loop" ||
	    echo "cannot detach $loop" >&2
	[ -z "$mnt" ] || rmdir "$mnt" || echo "cannot remove $mnt" >&2
	[ -z "$list" ] || rm -f "$list" "$list.out"
}
trap cleanup EXIT
trap "exit 130" INT
trap "exit 143" TERM
trap "exit 129" HUP
# The caller going away closes the pipe; the cleanup must still run.
trap "exit 141" PIPE
sudo -n modprobe ufs
list=$(mktemp /tmp/fsimg-ufs-list.XXXXXXXX)
mnt=$(mktemp -d /tmp/fsimg-ufs.XXXXXXXX)
if [ -n "$part" ]; then
	loop=$(sudo -n losetup -r -P -f --show "$image")
	dev=${loop}p$part
	for try in 1 2 3 4 5; do
		[ -b "$dev" ] && break
		sleep 1
	done
else
	loop=$(sudo -n losetup -r -f --show "$image")
	dev=$loop
fi
sudo -n mount -t ufs -o ro,ufstype=ufs2 "$dev" "$mnt"
mounted=1
# The listing goes through files, not pipes, so that a failing find or
# sha256sum fails the run instead of shortening the manifest.
sudo -n sh -c '\''cd -- "$1" &&
    find . -printf "%p\t%y\t%m\t%U\t%G\t%s\t%T@\t%n\t%l\n"'\'' sh "$mnt" >"$list"
cd -- "$mnt"
while IFS="	" read -r path kind perm uid gid size mtime nlink target; do
	# find prints %T@ with ten fractional digits; the manifest keeps nine.
	case $mtime in
	*.*) sec=${mtime%.*} frac=${mtime#*.} ;;
	*) sec=$mtime frac= ;;
	esac
	frac=$(printf "%s000000000" "$frac" | cut -c1-9)
	sum=-
	if [ "$kind" = f ]; then
		sum=$(sudo -n sha256sum -- "$path")
		sum=${sum%% *}
	fi
	printf "%s\t%s\t%s\t%s\t%s\t%s\t%s.%s\t%s\t%s\t%s\n" "$path" "$kind" \
	    "$perm" "$uid" "$gid" "$size" "$sec" "$frac" "$nlink" "$sum" \
	    "${target:--}"
done <"$list" >"$list.out"
cd /
LC_ALL=C sort -t "	" -k1,1 "$list.out"
'

printf '%s\n' "$VM_SCRIPT" | colima ssh -- sh -s "$image" "${part:-0}"
