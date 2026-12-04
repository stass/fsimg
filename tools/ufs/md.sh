#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
#
# Run the privileged steps of a UFS experiment on a private md(4) copy of an
# image (docs/ufs-research.md). This is the only fsimg tool that runs sudo,
# and it acts only on the md unit backed by its own copy. FreeBSD only.
#
# Usage: md.sh [-o OUT] (-i IMAGE | -s SIZE) [STEPS]
#
# md.sh makes a fresh run directory with mktemp -d under $TMPDIR (default
# /tmp), puts the image there (a copy of IMAGE, or a new sparse file of SIZE
# bytes, with an optional k, m, g or t suffix), and attaches it with
# "sudo mdconfig -a -t vnode -f COPY". It then runs the steps read from the
# file STEPS, or from standard input, one per line; empty lines and lines
# starting with # are skipped. Arguments are split at blanks with no quoting
# or globbing.
#
#   newfs ARG...      newfs ARG... /dev/UNIT
#   tunefs ARG...     tunefs ARG... /dev/UNIT
#   growfs ARG...     growfs -y ARG... /dev/UNIT
#   resize SIZE       extend the copy and the unit to SIZE bytes; never shrinks
#   mount ro|rw [OPT] mount the unit on the run's mount point, with the
#                     comma-separated mount options OPT
#   umount            unmount it
#   root COMMAND      run the rest of the line with sh -eu as root, in the
#                     mount point, with only PATH and HOME set
#   record FILE       write the tree under the mount point to FILE (below)
#   copy FILE         copy the image to FILE as it is now; while mounted, this
#                     is the device's live state
#
# After the last step md.sh unmounts and detaches the unit, fails unless
# both happened, and with -o copies the image to OUT. Steps that write a
# file (record, copy, -o) refuse an existing one, write it as the invoking
# user, not as root, and remove it again when they fail.
#
# Before every privileged step md.sh lists the md units with "mdconfig -lv"
# and checks that exactly one is backed by its copy and that it is the unit
# its own attach returned. A unit stays open while mounted, so it cannot be
# detached and its number reused under a mounted step; for an unmounted one
# the window between the check and the command is one sudo start-up, and
# only another root process detaching this unit could exploit it. No option
# or step takes a device name, and tool-step arguments may not contain "/",
# so a step cannot name another device. Every privileged command is echoed
# to standard error as "md.sh: + COMMAND", a root step as "md.sh: + root
# COMMAND" and a record step as "md.sh: + record FILE".
#
# Trust: a root step is a root shell, so a recipe is reviewed like a root
# shell script before it runs. A mount step mounts the image in the host's
# kernel; an image from a writer under test can crash the host, which other
# work shares, so the operator checks it with fsck_ffs -n first.
#
# On exit, failure, or SIGINT, SIGTERM, SIGHUP or SIGPIPE, md.sh unmounts
# whatever is mounted on its mount point and detaches every unit backed by
# its copy, both found by md.sh's own paths, so a unit attached just before
# an interrupt is not leaked. It removes the run directory only when nothing
# is mounted beneath it and no unit is backed by it; otherwise it names the
# directory and exits non-zero. A SIGKILL leaves the unit and directory for
# the user to clean up.
#
# A record is six NUL-terminated fields per entry, in find -s order from the
# mount point: the path ("." or "./NAME..."); the stat(1) line
# "dev ino nlink mode uid gid size mtime birthtime flags rdev" (mode in
# octal with the type bits; times as SEC.NSEC with SEC the tv_sec value and
# NSEC added to it; flags and rdev in hex); the SHA-256 of a regular file,
# else empty; the target of a symbolic link, else empty; and the user and
# system extended attributes, each a "HEX-NAME<TAB>HEX-VALUE<NEWLINE>" line
# per attribute, or "?" when the list call failed (UFS1, or a file kind that
# takes none). An attribute name containing a tab is split at it, which
# capture.rb reports when a piece repeats a name and getextattr otherwise.
#
# Example:
#
#   printf '%s\n' 'newfs -O2' 'mount rw' 'root mkdir d; mkfifo d/p' \
#       umount | sh md.sh -s 64m -o new.ufs

PROG=md.sh
PATH=/sbin:/bin:/usr/sbin:/usr/bin:/usr/local/bin
export PATH
set -Cu
ROOT_PATH=/sbin:/bin:/usr/sbin:/usr/bin

# Root shell programs, inline so that no file a root shell runs can be
# swapped. Paths and names reach them as arguments, never as shell text.
ROOT_STEP='cd -- "$1" && exec /bin/sh -euc "$2"'
RECORD_TREE='cd -- "$1" && exec find -s . -exec /bin/sh -c "$2" sh {} +'
RECORD_ENTRY='
set -f
tab=$(printf "\t")
nl="
"
hex() {
	od -An -v -tx1 | tr -d " \n"
}
for f; do
	s=$(stat -f "%d %i %l %p %u %g %z %.9Fm %.9FB %Xf %Xr" "$f") || exit 1
	sum= target=
	if [ -L "$f" ]; then
		target=$(readlink -n "$f"; printf x) || exit 1
		target=${target%x}
	elif [ -f "$f" ]; then
		sum=$(sha256 -q "$f") || exit 1
	fi
	printf "%s\0%s\0%s\0%s\0" "$f" "$s" "$sum" "$target"
	for ns in user system; do
		# The x keeps a newline that ends the last name; only the one
		# lsextattr adds is removed.
		if ! names=$(lsextattr -q -h "$ns" "$f" 2>/dev/null && printf x)
		then
			printf "?\0"
			continue
		fi
		names=${names%x}
		names=${names%"$nl"}
		IFS=$tab
		for n in $names; do
			name=$(printf "%s" "$n" | hex)
			value=$(getextattr -x -q -h "$ns" "$n" "$f") || exit 1
			printf "%s\t%s\n" "$name" "$(printf "%s" "$value" |
			    tr -d " \n")"
		done
		unset IFS
		printf "\0"
	done
done'

run=		# the run directory, set once it exists
copy=		# the image md.sh attached: $run/image
mnt=		# the mount point: $run/mnt
unit=		# what "mdconfig -a" returned, such as md3
attaching=	# non-empty from just before the attach on
partial=	# a file being written for the caller, removed if md.sh dies
mounted=	# non-empty while a mount step has the unit mounted

usage() {
	echo "usage: $PROG [-o OUT] (-i IMAGE | -s SIZE) [STEPS]" >&2
	exit 2
}

warn() {
	echo "$PROG: $*" >&2
}

die() {
	warn "$@"
	exit 1
}

# The text before the first blank, and the text with leading blanks removed.
first_word() {
	printf '%s\n' "${1%%[[:blank:]]*}"
}

trim_leading() {
	printf '%s\n' "${1#"${1%%[![:blank:]]*}"}"
}

# A byte count with an optional k, m, g or t suffix, as truncate(1) takes it,
# small enough that its value in bytes fits shell arithmetic.
check_size() {
	expr "$1" : '[1-9][0-9]\{0,14\}[kmgtKMGT]\{0,1\}$' >/dev/null ||
	    die "bad size: $1"
	[ "$(size_bytes "$1")" -gt 0 ] || die "size too large: $1"
}

# The bytes of a checked size; 0 when they would not fit.
size_bytes() {
	case $1 in
	*[kK]) _shift=10 ;;
	*[mM]) _shift=20 ;;
	*[gG]) _shift=30 ;;
	*[tT]) _shift=40 ;;
	*) _shift=0 ;;
	esac
	_n=${1%[kmgtKMGT]}
	if [ "$_n" -le $((0x7fffffffffffffff >> _shift)) ]; then
		echo $((_n << _shift))
	else
		echo 0
	fi
}

# The units backed by the copy, one per line; fails when mdconfig does, so
# that "no unit" is never inferred from an error.
units_of_copy() {
	_list=$(sudo -n /sbin/mdconfig -lv) || return 1
	printf '%s\n' "$_list" |
	    awk -F '\t' -v f="$copy" '$2 == "vnode" && $4 == f { print $1 }'
}

# Succeeds when something is mounted at or beneath the run directory, fails
# with 1 when nothing is, and with 2 when mount -p fails.
mounted_in_run() {
	_list=$(mount -p) || return 2
	printf '%s\n' "$_list" | awk -v r="$run" '
	    $2 == r || index($2, r "/") == 1 { found = 1 }
	    END { exit !found }'
}

# The check before every privileged step: exactly one unit is backed by the
# copy, and it is the unit md.sh attached.
check_unit() {
	_units=$(units_of_copy) || die "cannot list md units"
	[ "$_units" = "$unit" ] ||
	    die "md unit $unit is no longer the only unit backed by $copy"
}

# Run a command as root after the unit check, echoing it; priv_as echoes
# LABEL instead, for a command whose arguments carry a script.
priv() {
	priv_as "$*" "$@"
}

priv_as() {
	_label=$1
	shift
	check_unit
	warn "+ $_label"
	sudo -n "$@"
}

attach() {
	warn "+ /sbin/mdconfig -a -t vnode -f $copy"
	attaching=1
	unit=$(sudo -n /sbin/mdconfig -a -t vnode -f "$copy") ||
	    die "mdconfig -a failed"
	expr "$unit" : 'md[0-9][0-9]*$' >/dev/null ||
	    die "mdconfig -a returned \"$unit\""
	warn "attached $unit"
	check_unit
}

check_args() {
	for _a; do
		case $_a in
		*/*) die "a step argument may not contain /: $_a" ;;
		esac
	done
}

need_mount() {
	[ -n "$mounted" ] || die "$1 needs a mounted unit"
}

# A file md.sh writes for its caller, as the invoking user.
check_new_file() {
	[ -n "$1" ] || die "missing file name"
	if [ -e "$1" ] || [ -L "$1" ]; then
		die "$1 exists"
	fi
}

# Copy the image to a new file; cleanup removes a partial one.
copy_image() {
	check_new_file "$1"
	partial=$1
	cp -- "$copy" "$1" || die "cannot copy to $1"
	partial=
}

step_mount() {
	_mode=$1
	_opts=${2-}
	case $_mode in
	ro|rw) ;;
	*) die "mount takes ro or rw, not $_mode" ;;
	esac
	[ -z "$mounted" ] || die "already mounted"
	priv /sbin/mount -t ufs -o "$_mode${_opts:+,$_opts}" "/dev/$unit" \
	    "$mnt" || die "mount failed"
	mounted=1
}

step_umount() {
	need_mount umount
	mount -p | awk -v d="/dev/$unit" -v m="$mnt" '
	    $1 == d && $2 == m { found = 1 } END { exit !found }' ||
	    die "/dev/$unit is not mounted on $mnt"
	priv /sbin/umount "$mnt" || die "umount failed"
	mounted=
}

step_resize() {
	check_size "$1"
	_new=$(size_bytes "$1")
	_old=$(stat -f %z "$copy") || die "cannot stat $copy"
	[ "$_new" -ge "$_old" ] || die "resize would shrink the image"
	[ -z "$mounted" ] || die "resize needs an unmounted unit"
	truncate -s "$_new" "$copy" || die "truncate failed"
	priv /sbin/mdconfig -r -s "${_new}b" -u "$unit" || die "mdconfig -r failed"
}

step_record() {
	need_mount record
	check_new_file "$1"
	check_unit
	partial=$1
	priv_as "record $1" /usr/bin/env -i PATH="$ROOT_PATH" /bin/sh -c \
	    "$RECORD_TREE" sh "$mnt" "$RECORD_ENTRY" >"$1" || die "record failed"
	partial=
}

step_root() {
	need_mount root
	priv_as "root $1" /usr/bin/env -i PATH="$ROOT_PATH" HOME=/root \
	    /bin/sh -c "$ROOT_STEP" sh "$mnt" "$1" || die "root step failed: $1"
}

# One step line: the verb, then its arguments. A root step takes the rest of
# the line as shell text and record and copy take it as one file name; the
# tool steps split it at blanks and may not name a path.
run_step() {
	_verb=$(first_word "$1")
	_rest=$(trim_leading "${1#"$_verb"}")
	case $_verb in
	root) step_root "$_rest"; return ;;
	record) step_record "$_rest"; return ;;
	copy) copy_image "$_rest"; return ;;
	esac
	set -f
	# shellcheck disable=SC2086 # arguments split at blanks by design
	set -- $_rest
	set +f
	check_args "$@"
	case $_verb in
	newfs) priv /sbin/newfs "$@" "/dev/$unit" || die "newfs failed" ;;
	tunefs) priv /sbin/tunefs "$@" "/dev/$unit" || die "tunefs failed" ;;
	growfs) priv /sbin/growfs -y "$@" "/dev/$unit" || die "growfs failed" ;;
	resize) [ $# -eq 1 ] || die "resize takes one size"; step_resize "$1" ;;
	mount) [ $# -ge 1 ] && [ $# -le 2 ] || die "mount takes ro|rw [OPT]"
	    step_mount "$@" ;;
	umount) [ $# -eq 0 ] || die "umount takes no arguments"; step_umount ;;
	*) die "unknown step: $_verb" ;;
	esac
}

run_steps() {
	while IFS= read -r _line <&3 || [ -n "$_line" ]; do
		_line=$(trim_leading "$_line")
		case $_line in
		''|'#'*) ;;
		*) run_step "$_line" ;;
		esac
	done
}

# The end of a successful run: unmount and detach, and fail unless nothing
# is left mounted or attached, so that OUT is only ever a released image.
release() {
	[ -z "$mounted" ] || step_umount
	priv /sbin/mdconfig -d -u "$unit" || die "cannot detach $unit"
	_left=$(units_of_copy) || die "cannot list md units"
	[ -z "$_left" ] || die "units still backed by $copy: $_left"
	mounted_in_run
	[ $? -eq 1 ] || die "something is still mounted in $run"
	unit=
}

# The EXIT trap's release: unmount whatever is mounted on the mount point,
# forcibly if need be, then detach every unit backed by the copy. Both are
# found from md.sh's own paths, not from its variables, so an interrupt
# between a command and the assignment that records it leaks nothing.
# Failures are reported, never fatal: every step must be tried.
release_best_effort() {
	if mount -p | awk -v m="$mnt" '$2 == m { found = 1 } END { exit !found }'
	then
		warn "+ /sbin/umount $mnt"
		sudo -n /sbin/umount "$mnt" || sudo -n /sbin/umount -f "$mnt" ||
		    warn "cannot unmount $mnt"
	fi
	if _units=$(units_of_copy); then
		for _u in $_units; do
			warn "+ /sbin/mdconfig -d -u $_u"
			sudo -n /sbin/mdconfig -d -u "$_u" ||
			    warn "cannot detach $_u"
		done
	else
		warn "cannot list md units"
	fi
}

# The EXIT trap: release the unit and remove the run directory once nothing
# is mounted beneath it or attached to its copy. Before the attach there is
# nothing to release.
cleanup() {
	_status=$?
	# A caller that died may have closed standard error; a write to it must
	# not end the cleanup.
	trap '' INT TERM HUP PIPE
	[ -z "$partial" ] || rm -f -- "$partial"
	[ -n "$run" ] || exit "$_status"
	if [ -z "$attaching" ]; then
		rm -rf -- "$run"
		exit "$_status"
	fi
	release_best_effort
	mounted_in_run
	_mounted=$?
	if _left=$(units_of_copy) && [ -z "$_left" ] && [ "$_mounted" -eq 1 ]
	then
		rm -rf -- "$run"
	else
		warn "left $run: a unit or mount may remain (mdconfig -lv, mount -p)"
		[ "$_status" -ne 0 ] || _status=1
	fi
	exit "$_status"
}

out=
image=
size=
while getopts i:o:s: opt; do
	case $opt in
	i) image=$OPTARG ;;
	o) out=$OPTARG ;;
	s) size=$OPTARG ;;
	*) usage ;;
	esac
done
shift $((OPTIND - 1))
[ $# -le 1 ] || usage
if [ -n "$image" ] && [ -n "$size" ] || [ -z "$image" ] && [ -z "$size" ]
then
	usage
fi
[ -z "$image" ] || [ -f "$image" ] || die "$image is not a regular file"
[ -z "$size" ] || check_size "$size"
[ -z "$out" ] || check_new_file "$out"
if [ $# -eq 1 ]; then
	exec 3<"$1" || die "cannot read $1"
else
	exec 3<&0
fi
exec </dev/null

# Each signal trap ignores further signals before the EXIT trap runs, so a
# second interrupt cannot cut the cleanup short.
trap cleanup EXIT
trap 'trap "" INT TERM HUP PIPE; exit 129' HUP
trap 'trap "" INT TERM HUP PIPE; exit 130' INT
trap 'trap "" INT TERM HUP PIPE; exit 143' TERM
trap 'trap "" INT TERM HUP PIPE; exit 141' PIPE

_tmp=$(mktemp -d "${TMPDIR:-/tmp}/fsimg-md.XXXXXXXX") ||
    die "cannot make a run directory"
_real=$(cd -- "$_tmp" && pwd -P) || die "cannot resolve $_tmp"
# mdconfig -lv and mount -p print paths in tab- and blank-separated columns,
# so the run directory is limited to characters that need no escaping.
case $_real in
*[!A-Za-z0-9._/-]*) rmdir -- "$_tmp"
    die "run directory $_real needs a plainer TMPDIR" ;;
*/fsimg-md.*) run=$_real ;;
*) rmdir -- "$_tmp"; die "unexpected run directory $_real" ;;
esac
copy=$run/image
mnt=$run/mnt
mkdir -- "$mnt" || die "cannot make $mnt"
if [ -n "$image" ]; then
	cp -- "$image" "$copy" || die "cannot copy $image"
else
	truncate -s "$size" "$copy" || die "cannot create the image"
fi

attach
run_steps
release
[ -z "$out" ] || copy_image "$out"
exit 0
