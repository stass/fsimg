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
# The VM side is qualify-linux-vm.sh beside this script, which says what
# it runs there and under which privileges; the VM is the disposable Linux
# check VM, not the host. Names and link targets holding a tab or a newline
# are not supported: the run fails on them.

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

vm_script=$(dirname -- "$0")/qualify-linux-vm.sh
[ -f "$vm_script" ] || { echo "$PROG: $vm_script is missing" >&2; exit 2; }
colima ssh -- sh -s "$image" "${part:-0}" <"$vm_script"
