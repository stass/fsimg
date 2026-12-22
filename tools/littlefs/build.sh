#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

# Build the littlefs reference program from an unpacked littlefs release:
#
#   build.sh SRCDIR OUTDIR
#
# SRCDIR holds the release's lfs.c, lfs.h, lfs_util.c and lfs_util.h, which
# are compiled as they are and are never copied into fsimg. The program is
# OUTDIR/lfsref. CC names the compiler, CFLAGS replaces the default
# optimization flags, and SANITIZE lists sanitizers for -fsanitize=:
#
#   SANITIZE=address,undefined build.sh littlefs-2.11.3 /scratch/lfs-2.11.3
set -eu

if [ $# -ne 2 ]; then
	echo "usage: build.sh srcdir outdir" >&2
	exit 2
fi
source_dir=$1
output_dir=$2
tool_dir=$(cd "$(dirname "$0")" && pwd)

for file in lfs.c lfs.h lfs_util.c lfs_util.h; do
	if [ ! -f "$source_dir/$file" ]; then
		echo "build.sh: $source_dir has no $file" >&2
		exit 2
	fi
done
mkdir -p "$output_dir"

cc=${CC:-cc}
flags=${CFLAGS:-"-O2 -g"}
if [ -n "${SANITIZE:-}" ]; then
	flags="$flags -fsanitize=$SANITIZE -fno-omit-frame-pointer"
fi

# The release's debug, warning and error messages would mix with a listing;
# its assertions stay. Its own warnings are not fsimg's to judge.
quiet="-DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR"

# $cc and $flags are lists of words.
# shellcheck disable=SC2086
for file in lfs lfs_util; do
	$cc -std=c99 $flags $quiet -w -c -o "$output_dir/$file.o" \
	    "$source_dir/$file.c"
done
# shellcheck disable=SC2086
$cc -std=c11 $flags -Wall -Wextra -Wno-unused-parameter -D_DEFAULT_SOURCE \
    -D_DARWIN_C_SOURCE -I "$source_dir" -c -o "$output_dir/lfsref.o" \
    "$tool_dir/lfsref.c"
# shellcheck disable=SC2086
$cc $flags -o "$output_dir/lfsref" "$output_dir/lfsref.o" \
    "$output_dir/lfs.o" "$output_dir/lfs_util.o"
