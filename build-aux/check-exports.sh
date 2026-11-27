#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
#
# Compare the symbols a shared libfsimg exports with the functions its public
# header declares. The export list is the library's ABI surface, so the
# library must export every declared function and nothing else.
set -eu

if test "$#" -lt 3; then
    echo 'usage: check-exports.sh libfsimg.la header cpp [cpp-argument ...]' >&2
    exit 2
fi
exports_archive=$1
exports_header=$2
shift 2

# The libtool archive names the shared library, which lies beside it once
# installed and in .libs before; a static-only build names none, which
# exits 77, the automake status for a skipped test.
exports_dlname=$(sed -n "s/^dlname='\(.*\)'$/\1/p" "$exports_archive")
if test -z "$exports_dlname"; then
    echo "check-exports: $exports_archive names no shared library"
    exit 77
fi
case $(sed -n 's/^installed=//p' "$exports_archive") in
    yes) exports_library=$(dirname "$exports_archive")/$exports_dlname ;;
    *) exports_library=$(dirname "$exports_archive")/.libs/$exports_dlname ;;
esac

exports_work=$(mktemp -d "${TMPDIR:-/tmp}/fsimg-exports.XXXXXXXX")
trap 'rm -rf "$exports_work"' 0
trap 'exit 1' HUP INT TERM

# Every public function carries the fsimg_ prefix, so only such names count.
# Preprocessing drops the comments, which name functions in prose. A
# declaration puts the function name directly before its parameter list.
# A function pointer typedef is not taken for one: its return type stands
# before "(*" rather than a parameter list, and its own name before ")".
"$@" "$exports_header" > "$exports_work/header.i"
tr '\t\n' '  ' < "$exports_work/header.i" |
    grep -oE '(^|[^A-Za-z0-9_])fsimg_[A-Za-z0-9_]+ *\( *[^ *]' |
    sed -E 's/^[^f]//; s/ *\(.*$//' | sort -u > "$exports_work/declared"
if test ! -s "$exports_work/declared"; then
    echo "check-exports: $exports_header declares no functions" >&2
    exit 1
fi

# A universal Mach-O library holds one image per architecture and nm reads
# only the host's unless told, so each architecture is listed and checked on
# its own; an ELF library has a single symbol table. Mach-O prefixes every C
# name with an underscore, which the comparison strips.
case $exports_library in
    *.dylib)
        for exports_arch in $(lipo -archs "$exports_library"); do
            nm -gU -arch "$exports_arch" "$exports_library" \
                > "$exports_work/nm.$exports_arch"
        done
        exports_strip='s/^_//'
        ;;
    *)
        nm -D --defined-only "$exports_library" > "$exports_work/nm.elf"
        exports_strip=
        ;;
esac

# A symbol line ends in its type letter and name; a header naming an
# architecture does not. Names that still begin with an underscore are
# reserved for the implementation (C11 7.1.3), such as the _init and _fini
# the C runtime's startup objects give an ELF shared library; libfsimg
# defines none of them.
exports_status=0
for exports_nm in "$exports_work"/nm.*; do
    exports_image="$exports_library (${exports_nm##*/nm.})"
    awk 'NF >= 2 && $(NF - 1) ~ /^[A-Za-z]$/ { print $NF }' "$exports_nm" |
        sed "$exports_strip" | grep -v '^_' | sort -u > "$exports_work/exported"
    comm -13 "$exports_work/declared" "$exports_work/exported" > "$exports_work/extra"
    comm -23 "$exports_work/declared" "$exports_work/exported" > "$exports_work/missing"
    if test -s "$exports_work/extra"; then
        echo "check-exports: $exports_image exports symbols $exports_header does not declare:" >&2
        sed 's/^/    /' "$exports_work/extra" >&2
        exports_status=1
    fi
    if test -s "$exports_work/missing"; then
        echo "check-exports: $exports_image does not export functions $exports_header declares:" >&2
        sed 's/^/    /' "$exports_work/missing" >&2
        exports_status=1
    fi
done
if test "$exports_status" = 0; then
    echo "check-exports: $exports_library exports the $(wc -l < "$exports_work/declared" | tr -d ' ') functions $exports_header declares"
fi
exit "$exports_status"
