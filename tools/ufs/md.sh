#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
#
# Run the privileged steps of a UFS experiment on a private md(4) copy of an
# image (docs/ufs-research.md). This is the only fsimg tool that runs sudo,
# and it acts only on the md unit backed by its own copy. FreeBSD only.
#
# Usage: md.sh [-o OUT] [-p INDEX] (-i IMAGE | -s SIZE) [STEPS]
#
# md.sh makes a fresh run directory with mktemp -d under $TMPDIR (default
# /tmp), puts the image there (a copy of IMAGE, or a new sparse file of SIZE
# bytes, with an optional k, m, g or t suffix), and attaches it with
# "sudo mdconfig -a -t vnode -f COPY -u UNIT". It then runs the steps read
# from the file STEPS, or from standard input, one per line; empty lines and
# lines starting with # are skipped. Arguments are split at blanks with no
# quoting or globbing. The steps act on DEV: /dev/UNIT, or with -p the
# partition /dev/UNITpINDEX that GEOM finds in the image's partition table.
#
#   newfs ARG...      newfs ARG... DEV
#   tunefs ARG...     tunefs ARG... DEV
#   growfs ARG...     growfs -y ARG... DEV
#   resize SIZE       extend the copy and the unit to SIZE bytes; never shrinks
#   mount ro|rw [OPT] mount DEV on the run's mount point; OPT is a
#                     comma-separated list of the UFS options that
#                     check_mount_options below accepts, and nothing else:
#                     mount(8) runs a program that another option names,
#                     mountprog=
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
# Ownership. The unit is md.sh's own by two rules, which every privileged
# command after the attach follows, cleanup included. (a) A command that
# acts on the unit runs in a root shell (ON_UNIT below) that first opens
# /dev/UNIT, then checks with "mdconfig -lv" that UNIT is backed by the
# copy, and runs the command while it still holds the unit open. An open md
# unit cannot be detached without force, so the unit checked is the unit
# acted on, and so are its partitions. (b) The detach (DETACH below) makes
# the same check before each attempt but holds nothing, so it is a plain
# detach, which the kernel refuses while a mount, swap or GEOM consumer
# uses the unit.
# md.sh picks UNIT before attaching (the first unused number from 100 + PID
# mod 900 up, clear of the low numbers mdconfig hands out and usually of
# other md.sh runs), so it knows its unit even when an interrupt ends the
# attach; a number taken meanwhile fails the attach and the run. Only
# another root process detaching the unit between two steps and attaching
# another file under its number could make a check open a device that is
# not md.sh's, and the check then refuses it; between one of DETACH's
# checks and the detach that follows it, the same reuse would detach that
# other, idle unit.
#
# Reach. No option or step takes a device name; -p takes a partition
# number of md.sh's own unit. Tool-step arguments may not contain "/", and
# newfs, tunefs and growfs each take exactly one operand,
# so an extra bare name such as md0 is a usage error rather than another
# device. ON_UNIT runs in /; root and record steps run in the mount point.
# Every privileged command is echoed to standard error as "md.sh: +
# COMMAND", a root step as "md.sh: + root COMMAND" and a record step as
# "md.sh: + record FILE".
#
# Trust: a root step is a root shell, so a recipe is reviewed like a root
# shell script before it runs. A mount step mounts the image in the host's
# kernel; an image from a writer under test can crash the host, which other
# work shares, so the operator checks it with fsck_ffs -n first.
#
# On exit, failure, or SIGINT, SIGTERM, SIGHUP or SIGPIPE, md.sh unmounts its
# unit from its mount point, forcibly if need be, and detaches it, under the
# same rules. It removes the run directory only when nothing is mounted
# beneath it and no unit is backed by its copy; otherwise it names the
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

# CHECK_UNIT, the start of both programs below: takes UNIT and COPY from the
# arguments, changes to / and defines check_unit, which succeeds when
# "mdconfig -lv" shows UNIT as a vnode unit backed by COPY.
CHECK_UNIT='
unit=$1 copy=$2
shift 2
cd / || exit 1
check_unit() {
	line=$(mdconfig -lv -u "$unit") || return 1
	IFS=$(printf "\t") read -r name type size file label <<EOF
$line
EOF
	[ "$name" = "$unit" ] && [ "$type" = vnode ] && [ "$file" = "$copy" ] &&
	    return
	echo "md.sh: $unit is not backed by $copy" >&2
	return 1
}'

# A command that acts on the unit: ON_UNIT UNIT COPY COMMAND...
# opens UNIT, checks that it is backed by COPY, and runs COMMAND in / while
# still holding UNIT open (COMMAND itself does not get the descriptor). Its
# status is COMMAND's, or non-zero when the open or the check fails.
ON_UNIT="$CHECK_UNIT"'
exec 3</dev/"$unit" || exit 1
check_unit || exit 1
# The exit keeps COMMAND from being the last command, which sh would exec
# in place of this shell, dropping the descriptor.
"$@" 3<&-
exit'

# DETACH UNIT COPY: detach UNIT if it is backed by COPY. Unlike ON_UNIT it
# holds no descriptor, so the detach is a plain one and the kernel refuses
# it while anything uses the unit: a mount, swap or GEOM consumer under any
# name, such as /dev/ufs/LABEL. GEOM tasting a unit after a writer closes it
# keeps it busy for a moment, so DETACH tries up to five times a second
# apart, checking the unit before each attempt; the last attempt's error is
# shown.
DETACH="$CHECK_UNIT"'
for try in 1 2 3 4 5; do
	check_unit || exit 1
	if [ "$try" = 5 ]; then
		exec mdconfig -d -u "$unit"
	fi
	mdconfig -d -u "$unit" 2>/dev/null && exit
	sleep 1
done'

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
unit=		# the unit md.sh attaches, such as md103, set before the
		# attach and cleared once release has detached it
partial=	# a file being written for the caller, removed if md.sh dies
mounted=	# non-empty while a mount step has the unit mounted
part=		# the -p partition index, or empty for the whole unit
dev=		# the device the steps act on, set by the attach

usage() {
	echo "usage: $PROG [-o OUT] [-p INDEX] (-i IMAGE | -s SIZE) [STEPS]" >&2
	exit 2
}

warn() {
	echo "$PROG: $*" >&2
}

die() {
	warn "$@"
	finish 1
}

# Every exit after the traps are set: signals are ignored before the EXIT
# trap starts, so a signal cannot cut its cleanup short.
finish() {
	trap '' INT TERM HUP PIPE
	exit "$1"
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

# Root mounts on and runs steps in paths under the run directory, so no
# other user may be able to replace it: it and every directory above it is
# owned by root or the user, and writable by group or others only when it is
# sticky, as /tmp is. The path is a resolved one, without symbolic links.
# Only mode bits are read: a TMPDIR whose ACLs grant others more is the
# operator's to avoid.
safe_from_others() {
	_me=$(id -u)
	_d=$1
	while :; do
		_st=$(stat -f '%u %p' -- "$_d") || return 1
		_owner=${_st% *}
		_mode=$((0${_st#* }))
		[ "$_owner" -eq 0 ] || [ "$_owner" -eq "$_me" ] || return 1
		[ $((_mode & 022)) -eq 0 ] || [ $((_mode & 01000)) -ne 0 ] ||
		    return 1
		[ "$_d" != / ] || return 0
		_d=$(dirname -- "$_d")
	done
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

# Run a command as root on the unit, under ON_UNIT, echoing it; priv_as
# echoes LABEL instead, for a command whose arguments carry a script. Both
# return the command's status, so cleanup can go on after a failure.
priv() {
	priv_as "$*" "$@"
}

priv_as() {
	_label=$1
	shift
	warn "+ $_label"
	sudo -n /usr/bin/env -i PATH="$ROOT_PATH" HOME=/root \
	    /bin/sh -c "$ON_UNIT" sh "$unit" "$copy" "$@"
}

# Attach the copy at a unit number md.sh picks and records first, so that
# cleanup knows the unit however the attach ends.
attach() {
	# The first number from 100 + PID mod 900 up that no unit has.
	_used=$(sudo -n /sbin/mdconfig -l) || die "cannot list md units"
	_n=$((100 + $$ % 900))
	while case " $_used " in *" md$_n "*) ;; *) false ;; esac; do
		_n=$((_n + 1))
	done
	unit=md$_n
	warn "+ /sbin/mdconfig -a -t vnode -f $copy -u $unit"
	sudo -n /sbin/mdconfig -a -t vnode -f "$copy" -u "$unit" ||
	    die "mdconfig -a failed"
	warn "attached $unit"
	dev=/dev/$unit${part:+p$part}
}

# GEOM tastes a new unit for a partition table after the attach returns, so
# a partition's device can appear a moment later.
wait_for_dev() {
	for _try in 1 2 3 4 5 6 7 8 9 10; do
		[ ! -c "$dev" ] || return 0
		sleep 1
	done
	die "$dev did not appear"
}

detach() {
	warn "+ /sbin/mdconfig -d -u $unit"
	sudo -n /usr/bin/env -i PATH="$ROOT_PATH" HOME=/root \
	    /bin/sh -c "$DETACH" sh "$unit" "$copy"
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

# The mount options a mount step accepts, each comma-separated one checked
# alone so that an empty one is refused too: ACLs, quotas, the write
# behaviours the live-state recipes vary, noexec, nosuid and nosymfollow
# (for a root step that writes into an image under test).
check_mount_options() {
	_rest=${1:+$1,}
	while [ -n "$_rest" ]; do
		_opt=${_rest%%,*}
		_rest=${_rest#*,}
		case $_opt in
		acls|nfsv4acls|userquota|groupquota) ;;
		noatime|async|sync|noexec|nosuid|nosymfollow) ;;
		*) die "mount option not allowed: \"$_opt\"" ;;
		esac
	done
}

step_mount() {
	_mode=$1
	_opts=${2-}
	case $_mode in
	ro|rw) ;;
	*) die "mount takes ro or rw, not $_mode" ;;
	esac
	check_mount_options "$_opts"
	[ -z "$mounted" ] || die "already mounted"
	wait_for_dev
	priv /sbin/mount -t ufs -o "$_mode${_opts:+,$_opts}" "$dev" "$mnt" ||
	    die "mount failed"
	mounted=1
}

step_umount() {
	need_mount umount
	mount -p | awk -v d="$dev" -v m="$mnt" '
	    $1 == d && $2 == m { found = 1 } END { exit !found }' ||
	    die "$dev is not mounted on $mnt"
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
	priv /sbin/mdconfig -r -s "${_new}b" -u "$unit" ||
	    die "mdconfig -r failed"
}

step_record() {
	need_mount record
	check_new_file "$1"
	partial=$1
	priv_as "record $1" /bin/sh -c "$RECORD_TREE" sh "$mnt" \
	    "$RECORD_ENTRY" >"$1" || die "record failed"
	partial=
}

step_root() {
	need_mount root
	priv_as "root $1" /bin/sh -c "$ROOT_STEP" sh "$mnt" "$1" ||
	    die "root step failed: $1"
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
	newfs) wait_for_dev; priv /sbin/newfs "$@" "$dev" || die "newfs failed" ;;
	tunefs) wait_for_dev; priv /sbin/tunefs "$@" "$dev" ||
	    die "tunefs failed" ;;
	growfs) wait_for_dev; priv /sbin/growfs -y "$@" "$dev" ||
	    die "growfs failed" ;;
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
	detach || die "cannot detach $unit"
	_left=$(units_of_copy) || die "cannot list md units"
	[ -z "$_left" ] || die "units still backed by $copy: $_left"
	mounted_in_run
	[ $? -eq 1 ] || die "something is still mounted in $run"
	unit=
}

# The EXIT trap's release of the unit, under the same rule as every step:
# unmount it from the mount point, forcibly if need be, then detach it. A
# unit not backed by the copy is never attached or already released, and
# is not md.sh's to touch. Failures are reported, never fatal: every step
# must be tried.
release_best_effort() {
	if ! _units=$(units_of_copy); then
		warn "cannot list md units"
		return
	fi
	printf '%s\n' "$_units" | grep -qx "$unit" || return
	if mount -p | awk -v d="$dev" -v m="$mnt" '
	    $1 == d && $2 == m { found = 1 } END { exit !found }'
	then
		priv /sbin/umount "$mnt" || priv /sbin/umount -f "$mnt" ||
		    warn "cannot unmount $mnt"
	fi
	detach || warn "cannot detach $unit"
}

# The EXIT trap: release the unit and remove the run directory once nothing
# is mounted beneath it or attached to its copy. Before the attach, and
# after release, there is no unit to release.
cleanup() {
	_status=$?
	# A caller that died may have closed standard error; a write to it must
	# not end the cleanup.
	trap '' INT TERM HUP PIPE
	[ -z "$partial" ] || rm -f -- "$partial"
	[ -n "$run" ] || exit "$_status"
	if [ -n "$unit" ]; then
		release_best_effort
		mounted_in_run
		_mounted=$?
		if ! _left=$(units_of_copy) || [ -n "$_left" ] ||
		    [ "$_mounted" -ne 1 ]
		then
			warn "left $run: a unit or mount may remain" \
			    "(mdconfig -lv, mount -p)"
			[ "$_status" -ne 0 ] || _status=1
			exit "$_status"
		fi
	fi
	rm -rf -- "$run"
	exit "$_status"
}

out=
image=
size=
while getopts i:o:p:s: opt; do
	case $opt in
	i) image=$OPTARG ;;
	o) out=$OPTARG ;;
	p) part=$OPTARG ;;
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
[ -z "$part" ] || expr "$part" : '[1-9][0-9]\{0,2\}$' >/dev/null ||
    die "bad partition index: $part"
[ -z "$out" ] || check_new_file "$out"
if [ $# -eq 1 ]; then
	exec 3<"$1" || die "cannot read $1"
else
	exec 3<&0
fi
exec </dev/null

trap cleanup EXIT
trap 'finish 129' HUP
trap 'finish 130' INT
trap 'finish 143' TERM
trap 'finish 141' PIPE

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
safe_from_others "$run" ||
    die "another user could replace $run; use a private or sticky TMPDIR"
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
finish 0
