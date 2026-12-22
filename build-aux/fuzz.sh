#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
#
# usage: MAKE=make sh fuzz.sh
#
# Run from the top of a configured build directory holding test-fat,
# test-exfat, test-qnx6, test-erofs, test-qnx4, test-hfsplus, test-apfs, test-ifs,
# test-iso9660, test-ufs, test-littlefs-seeds,
# test-codec, test-lzfse, test-protocol, test-layers, test-containers, test-compression,
# test-hbcifs, test-mtree, test-ifsboot and test/spec.sh, which write the
# seeds, with MAKE naming
# the make program that drives that build (sanitize.sh inherits it).
# FUZZ_CC and FUZZ_CXX select the compiler. The harnesses build against
# the instrumented sanitizer-fuzz/ tree (see sanitize.sh) and keep their
# corpora here between runs.
set -eu
fuzz_seconds=${FUZZ_SECONDS:-0}
case "$fuzz_seconds" in
''|*[!0-9]*) echo 'FUZZ_SECONDS must be decimal seconds (0..999999)' >&2; exit 2 ;;
esac
if test "${#fuzz_seconds}" -gt 6; then
    echo 'FUZZ_SECONDS exceeds 999999 seconds' >&2
    exit 2
fi
fuzz_runs=1000
if test "$fuzz_seconds" -gt 0; then
    fuzz_runs=-1
fi

# A positive wall-clock allowance selects a sustained campaign. Otherwise the
# finite mutation count provides the smoke budget; neither mode is unlimited.
run_fuzzer() {
    fuzz_program=$1
    fuzz_corpus=$2
    fuzz_max_length=$3
    fuzz_timeout=$4
    "$fuzz_program" -runs="$fuzz_runs" -max_total_time="$fuzz_seconds" \
        -max_len="$fuzz_max_length" -timeout="$fuzz_timeout" "$fuzz_corpus"
}

fuzz_cc=$(command -v "${FUZZ_CC:-clang}")
fuzz_cxx=${FUZZ_CXX:-"$(dirname "$fuzz_cc")/clang++"}
# Instrument every library object as well as the harness. A separate build
# prevents an ordinary ASan archive from silently providing no parser feedback.
CC="$fuzz_cc" CXX="$fuzz_cxx" sh "$(dirname "$0")/sanitize.sh" fuzz
# The harnesses compile from the same source copy as the library and live
# beside it, so make clean removes them with the sanitizer build.
work_dir=sanitizer-fuzz
source_dir=$work_dir/src
build_dir=$work_dir/build
fuzz_library=$build_dir/.libs/libfsimg.a
# The library links the system zlib and the optional compression
# libraries the instrumented build's configure found; its Makefile names
# the link flags, empty for a library it did not find.
codec_libs="$(sed -n 's/^ZLIB_LIBS = //p' "$build_dir/Makefile") $(sed -n 's/^ZSTD_LIBS = //p' "$build_dir/Makefile") $(sed -n 's/^LZMA_LIBS = //p' "$build_dir/Makefile")"

# Use the same configured host API declarations as the instrumented library.
# Every harness enters here, including those using only public fsimg APIs.
compile_fuzzer() {
    "$fuzz_cc" -include "$build_dir/config.h" "$@"
}
if ! nm "$fuzz_library" | grep -q __sanitizer_cov_; then
    echo 'FAIL: fuzz library lacks sanitizer coverage instrumentation' >&2
    exit 1
fi
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    "$source_dir/fuzz/fat.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-fat"
mkdir -p fuzz-corpus
for variant in 12 16 32; do
    if test ! -f "fuzz-corpus/fat$variant.seed"; then
        ./test-fat --seed-variant "fuzz-corpus/fat$variant.seed" "$variant"
    fi
done
# The specification harness adds a seed per targeted or promoted FAT case
# when Ruby 3.2 and its locked gems are available; test/spec.sh exits 77
# otherwise.
spec_status=0
sh test/spec.sh --export-seeds="$PWD/fuzz-corpus" || spec_status=$?
if test "$spec_status" -ne 0 && test "$spec_status" -ne 77; then
    echo "FAIL: test/spec.sh --export-seeds exited $spec_status" >&2
    exit 1
fi
ASAN_OPTIONS=detect_stack_use_after_return=1:strict_string_checks=1
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
if test "$(uname -s)" = Linux; then
    ASAN_OPTIONS=$ASAN_OPTIONS:detect_leaks=1:check_initialization_order=1
fi
export ASAN_OPTIONS UBSAN_OPTIONS
run_fuzzer "$work_dir/fuzz-fat" fuzz-corpus 3145728 10

# exFAT checksums its boot region, up-case table and file entry sets, so its
# harness also runs each input resealed. The seeds are an independently
# encoded fragmented fixture and a compact writer fixture.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    "$source_dir/fuzz/exfat.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-exfat"
exfat_corpus=exfat-fuzz-corpus
mkdir -p "$exfat_corpus"
if test ! -f "$exfat_corpus/fragmented.seed"; then
    ./test-exfat --seed "$exfat_corpus/fragmented.seed"
fi
if test ! -f "$exfat_corpus/compact.seed"; then
    ./test-exfat --emit "$exfat_corpus/compact.seed"
fi
run_fuzzer "$work_dir/fuzz-exfat" "$exfat_corpus" 1048576 10

# QNX6 locates its second header from the slice length, so its harness
# reads exactly the input and forces the decoder. It reseals header CRCs
# with the driver's own codec, so it sees the driver's private header.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    -I"$source_dir/lib/core" -I"$source_dir/lib/meta" -I"$source_dir/lib/io" \
    -I"$source_dir/lib/read" -I"$source_dir/lib/formats" \
    -I"$source_dir/lib/formats/qnx6" \
    "$source_dir/fuzz/qnx6.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-qnx6"
qnx6_corpus=qnx6-fuzz-corpus
mkdir -p "$qnx6_corpus"
if test ! -f "$qnx6_corpus/sample.seed"; then
    ./test-qnx6 --seed "$qnx6_corpus/sample.seed"
fi
run_fuzzer "$work_dir/fuzz-qnx6" "$qnx6_corpus" 1048576 10

# EROFS addresses the volume from byte 0, so its harness reads exactly the
# input and forces the decoder. It recomputes the superblock checksum with
# the driver's own codec, so it sees the driver's private header.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    -I"$source_dir/lib/core" -I"$source_dir/lib/meta" -I"$source_dir/lib/io" \
    -I"$source_dir/lib/read" -I"$source_dir/lib/formats" \
    -I"$source_dir/lib/formats/erofs" \
    "$source_dir/fuzz/erofs.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-erofs"
erofs_corpus=erofs-fuzz-corpus
mkdir -p "$erofs_corpus"
if test ! -f "$erofs_corpus/tree-512.seed"; then
    ./test-erofs --seed "$erofs_corpus"
fi
run_fuzzer "$work_dir/fuzz-erofs" "$erofs_corpus" 1048576 10

# UFS seeds contain sparse indirect files, directories, symlinks and UFS2
# attributes in compact, independently encoded volumes of both versions.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    -I"$source_dir/lib/core" -I"$source_dir/lib/meta" -I"$source_dir/lib/io" \
    -I"$source_dir/lib/read" -I"$source_dir/lib/formats" \
    -I"$source_dir/lib/formats/ufs" \
    "$source_dir/fuzz/ufs.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-ufs"
ufs_corpus=ufs-fuzz-corpus
mkdir -p "$ufs_corpus"
if test ! -f "$ufs_corpus/ufs1.seed" || test ! -f "$ufs_corpus/ufs2.seed"; then
    ./test-ufs --seed "$ufs_corpus"
fi
run_fuzzer "$work_dir/fuzz-ufs" "$ufs_corpus" 1048576 10

# littlefs seeds cover both disk versions, inline and skip-list files,
# split directories, a superblock chain, attributes, a log of several
# commits, an unfinished move and a superblock that left the first pair. The
# harness repairs commit CRCs with its own code, so it needs no driver header.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" -I"$source_dir/lib/core" \
    "$source_dir/fuzz/littlefs.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-littlefs"
littlefs_corpus=littlefs-fuzz-corpus
mkdir -p "$littlefs_corpus"
if test ! -f "$littlefs_corpus/v2.0.seed" ||
    test ! -f "$littlefs_corpus/v2.1.seed" ||
    test ! -f "$littlefs_corpus/commits.seed" ||
    test ! -f "$littlefs_corpus/move.seed" ||
    test ! -f "$littlefs_corpus/moved-super.seed"; then
    ./test-littlefs-seeds --seed "$littlefs_corpus"
fi
run_fuzzer "$work_dir/fuzz-littlefs" "$littlefs_corpus" 1048576 10

# HFS Plus uses exact input volumes and both advertised variants. Private
# headers expose the name codecs and component lookup used by selection.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    -I"$source_dir/lib/core" -I"$source_dir/lib/meta" -I"$source_dir/lib/io" \
    -I"$source_dir/lib/read" -I"$source_dir/lib/formats" \
    -I"$source_dir/lib/formats/hfsplus" \
    "$source_dir/fuzz/hfsplus.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-hfsplus"
hfsplus_corpus=hfsplus-fuzz-corpus
mkdir -p "$hfsplus_corpus"
if test ! -f "$hfsplus_corpus/sample.seed"; then
    ./test-hfsplus --seed "$hfsplus_corpus/sample.seed"
fi
if test ! -f "$hfsplus_corpus/hfsx.seed"; then
    ./test-hfsplus --seed-hfsx "$hfsplus_corpus/hfsx.seed"
fi
if test ! -f "$hfsplus_corpus/wrap.seed"; then
    ./test-hfsplus --seed-wrap "$hfsplus_corpus/wrap.seed"
fi
run_fuzzer "$work_dir/fuzz-hfsplus" "$hfsplus_corpus" 3145728 10

# APFS opens the container through the public reader at the default volume
# and each slot index, and once without the probe. The harness
# reseals every block with the generator's independent checksum, so it
# links test/apfs-gen.c. The seed holds the first 132 KiB of a 1 MiB
# container; the length bound leaves room for longer mutations.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$build_dir" -I"$source_dir/include" -I"$source_dir/compat" \
    -I"$source_dir/lib/core" -I"$source_dir/test" \
    "$source_dir/fuzz/apfs.c" "$source_dir/test/apfs-gen.c" \
    "$fuzz_library" $codec_libs -o "$work_dir/fuzz-apfs"
apfs_corpus=apfs-fuzz-corpus
mkdir -p "$apfs_corpus"
if test ! -f "$apfs_corpus/container.seed"; then
    ./test-apfs --seed "$apfs_corpus"
fi
run_fuzzer "$work_dir/fuzz-apfs" "$apfs_corpus" 262144 10

# QNX4 derives its block count from the slice length, so its harness also
# reads exactly the input and forces the decoder. The seeds are generated
# volumes of the reader's acceptance fixtures.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    "$source_dir/fuzz/qnx4.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-qnx4"
qnx4_corpus=qnx4-fuzz-corpus
mkdir -p "$qnx4_corpus"
if test ! -f "$qnx4_corpus/sample.seed"; then
    ./test-qnx4 --seed "$qnx4_corpus/sample.seed"
fi
if test ! -f "$qnx4_corpus/chain.seed"; then
    ./test-qnx4 --seed-chain "$qnx4_corpus/chain.seed"
fi
run_fuzzer "$work_dir/fuzz-qnx4" "$qnx4_corpus" 1048576 10

# ISO exercises detection and each forced view with bounded traversal/content.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    "$source_dir/fuzz/iso9660.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-iso9660"
iso_corpus=iso9660-fuzz-corpus
mkdir -p "$iso_corpus"
if test ! -f "$iso_corpus/primary.seed"; then
    ./test-iso9660 --seed "$iso_corpus/primary.seed"
fi
if test ! -f "$iso_corpus/boot.seed"; then
    ./test-iso9660 --seed-boot "$iso_corpus/boot.seed"
fi
run_fuzzer "$work_dir/fuzz-iso9660" "$iso_corpus" 1048576 10
# Fixed ISO geometry concentrates mutation on SUSP and Rock Ridge streams.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    "$source_dir/fuzz/iso9660-susp.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-iso9660-susp"
susp_corpus=iso9660-susp-fuzz-corpus
mkdir -p "$susp_corpus"
if test ! -f "$susp_corpus/rockridge.seed"; then
    ./test-iso9660 --susp-seed "$susp_corpus/rockridge.seed"
fi
run_fuzzer "$work_dir/fuzz-iso9660-susp" "$susp_corpus" 8704 10

# ImageFS reads the exact slice with the decoder forced; the seeds are a
# generated image with every record kind, implicit parents and names
# outside the profile, and a truncated image that still opens.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    "$source_dir/fuzz/ifs.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-ifs"
ifs_corpus=ifs-fuzz-corpus
mkdir -p "$ifs_corpus"
if test ! -f "$ifs_corpus/sample.seed"; then
    ./test-ifs --seed "$ifs_corpus/sample.seed"
fi
if test ! -f "$ifs_corpus/truncated.seed"; then
    ./test-ifs --seed-truncated "$ifs_corpus/truncated.seed"
fi
run_fuzzer "$work_dir/fuzz-ifs" "$ifs_corpus" 1048576 10

# The imported decoders use exact input allocations and a guarded output bound.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    -I"$source_dir/lib/core" -I"$source_dir/lib/codec" \
    "$source_dir/fuzz/lzfse.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-lzfse"
lzfse_corpus=lzfse-fuzz-corpus
mkdir -p "$lzfse_corpus"
if test ! -f "$lzfse_corpus/lzfse-v1.seed"; then
    ./test-lzfse --seed "$lzfse_corpus"
fi
# The LZVN and LZFSE streams macOS stored in E7's APFS compressed files,
# an inline payload of 3000 bytes and a fork's first 65536-byte chunk,
# behind the harness's framing byte: bit 0 for LZVN, then the capacity
# code, 6 for 3072 bytes and 127 for 65536.
apfs_chunks=${FSIMG_APFS_NATIVE:+$FSIMG_APFS_NATIVE/e7-chunks}
if test -n "$apfs_chunks" && test -d "$apfs_chunks" &&
    test ! -f "$lzfse_corpus/apfs-t7-inline.seed"; then
    for seed in 't7-inline-c3000 015 t7-inline' 't8-chunk0-c65537 377 t8-chunk0' \
        't11-inline-c3000 014 t11-inline' 't12-chunk0-c65537 376 t12-chunk0'; do
        set -- $seed
        { printf "\\$2"; cat "$apfs_chunks/$1"; } > "$lzfse_corpus/apfs-$3.seed"
    done
fi
run_fuzzer "$work_dir/fuzz-lzfse" "$lzfse_corpus" 70000 10

# The stream decoders parse every compressed byte of an untrusted boot
# image. The harness decodes each LZO1X stream whole and in pieces and
# requires the same result; the seeds are the unit tests' worked streams.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    -I"$source_dir/lib/core" -I"$source_dir/lib/codec" \
    "$source_dir/fuzz/codec.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-codec"
codec_corpus=codec-fuzz-corpus
mkdir -p "$codec_corpus"
# A corpus without the encoders' seeds, lzoenc-*.seed and lz4enc-*.seed,
# is seeded again.
if ! ls "$codec_corpus"/lzoenc-*.seed >/dev/null 2>&1 ||
    ! ls "$codec_corpus"/lz4enc-*.seed >/dev/null 2>&1; then
    ./test-codec --seed "$codec_corpus"
fi
# Native chunks, never in the tree, join the corpus when
# FSIMG_CODEC_FUZZ_CHUNKS names a directory of lzo-*.in and nrv2b-*.in
# chunk files, each given a 65536-byte bound.
for chunk in "${FSIMG_CODEC_FUZZ_CHUNKS:-/nonexistent}"/*.in; do
    test -f "$chunk" || continue
    case $(basename "$chunk") in
    lzo-*) header='\000\000\020\123' ;;
    nrv2b-*) header='\003\377\377\123' ;;
    *) continue ;;
    esac
    seed="$codec_corpus/chunk-$(basename "$chunk" .in).seed"
    test -f "$seed" && continue
    { printf "$header"; cat "$chunk"; } > "$seed"
done
run_fuzzer "$work_dir/fuzz-codec" "$codec_corpus" 65540 10

# Bzip2 has its own two-byte capacity header and bounded output window.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    -I"$source_dir/lib/core" -I"$source_dir/lib/codec" \
    "$source_dir/fuzz/bzip2.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-bzip2"
bzip2_corpus=bzip2-fuzz-corpus
mkdir -p "$bzip2_corpus"
if test ! -f "$bzip2_corpus/multiblock.seed"; then
    ./test-codec --seed-bzip2 "$bzip2_corpus"
fi
run_fuzzer "$work_dir/fuzz-bzip2" "$bzip2_corpus" 1048576 10

compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$build_dir" -I"$source_dir/include" -I"$source_dir/compat" \
    -I"$source_dir/lib/core" -I"$source_dir/lib/layers" -I"$source_dir/cmd/fsimg" \
    -I"$source_dir/lib/io" \
    "$source_dir/fuzz/protocol.c" "$source_dir/cmd/fsimg/protocol.c" \
    "$source_dir/cmd/fsimg/job.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-protocol"
protocol_corpus=protocol-fuzz-corpus
mkdir -p "$protocol_corpus"
if test ! -f "$protocol_corpus/frames.seed"; then
    ./test-protocol --seed "$protocol_corpus/frames.seed"
fi
run_fuzzer "$work_dir/fuzz-protocol" "$protocol_corpus" 65536 5

# The image harness reads each input as a whole disk and drives the scheme
# step, partition enumeration, selection and layer verification under
# several forced stacks. The seeds are the GPT, MBR and APM disks of the layer
# tests.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    "$source_dir/fuzz/image.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-image"
image_corpus=image-fuzz-corpus
mkdir -p "$image_corpus"
if test ! -f "$image_corpus/gpt.seed"; then
    ./test-layers --seed-gpt "$image_corpus/gpt.seed"
fi
if test ! -f "$image_corpus/mbr.seed"; then
    ./test-layers --seed-mbr "$image_corpus/mbr.seed"
fi
if test ! -f "$image_corpus/apm.seed"; then
    ./test-layers --seed-apm "$image_corpus/apm.seed"
fi
if test ! -f "$image_corpus/apm2048.seed"; then
    ./test-layers --seed-apm2048 "$image_corpus/apm2048.seed"
fi
run_fuzzer "$work_dir/fuzz-image" "$image_corpus" 1048576 10

# The container harness reads each input as an image file under detection
# and under each forced container, reaching the koly trailer, the plist,
# the mish tables, the VHD footer, the sparse header and chunk walk, the
# startup header and framed chunk walk, the chunk index and the chunk
# cache, and the hbcifs header and its LZO1X stream. The seeds are the
# container tests' images, a QNX boot image of each compression value and
# the hbcifs tests' image.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    "$source_dir/fuzz/container.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-container"
container_corpus=container-fuzz-corpus
mkdir -p "$container_corpus"
for kind in dmg vhd simg; do
    if test ! -f "$container_corpus/$kind.seed"; then
        ./test-containers "--seed-$kind" "$container_corpus/$kind.seed"
    fi
done
for kind in raw lzo ucl; do
    if test ! -f "$container_corpus/ifsboot-$kind.seed"; then
        ./test-ifsboot "--seed-$kind" "$container_corpus/ifsboot-$kind.seed"
    fi
done
if test ! -f "$container_corpus/hbcifs.seed"; then
    ./test-hbcifs --seed-hbcifs "$container_corpus/hbcifs.seed"
fi
run_fuzzer "$work_dir/fuzz-container" "$container_corpus" 1048576 10

# The plist harness drives the bounded XML parser directly with a visitor
# that checks element pairing, nesting and text bounds. The seed is the
# plist of the container tests' DMG.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$build_dir" -I"$source_dir/include" -I"$source_dir/compat" \
    -I"$source_dir/lib/core" -I"$source_dir/lib/layers" \
    "$source_dir/fuzz/plist.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-plist"
plist_corpus=plist-fuzz-corpus
mkdir -p "$plist_corpus"
if test ! -f "$plist_corpus/udif.seed"; then
    ./test-containers --seed-plist "$plist_corpus/udif.seed"
fi
run_fuzzer "$work_dir/fuzz-plist" "$plist_corpus" 65536 5

# The compression harness, built once per compression the build
# implements, opens each input forced as that compression, as a file and
# as a stream into a spool under a small limit: for gzip the member header
# parser (FEXTRA, FNAME, FCOMMENT, the header CRC16), inflate and the
# trailer checks; for zstd the frame header checks and libzstd's stream
# decoder, and for xz liblzma's, each through the codec memory adapter;
# for each the trailing-byte rule. The seeds come from the
# compression tests (test-compression --seed-NAME DIRECTORY).
# gzip is always present; an optional compression joins when config.h
# defines its FSIMG_NAME macro.
for compression in gzip zstd xz; do
    macro=FSIMG_$(echo "$compression" | tr '[:lower:]' '[:upper:]')
    if test "$compression" != gzip &&
        ! grep -q "^#define $macro 1" "$build_dir/config.h"; then
        continue
    fi
    compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
        -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
        -DFUZZ_COMPRESSION="\"$compression\"" \
        -I"$source_dir/include" -I"$source_dir/compat" \
        "$source_dir/fuzz/compression.c" "$fuzz_library" $codec_libs \
        -o "$work_dir/fuzz-$compression"
    compression_corpus=$compression-fuzz-corpus
    mkdir -p "$compression_corpus"
    if test -z "$(ls "$compression_corpus")"; then
        ./test-compression --seed-$compression "$compression_corpus"
    fi
    run_fuzzer "$work_dir/fuzz-$compression" "$compression_corpus" 262144 10
done

# The manifest harness parses each input twice, whole and in small reads,
# and checks every accepted entry against the parser's contract, then
# imports it through fsimg_writer_add_manifest() and serves its generated
# sources. The seeds are mtree -c and bsdtar manifests of one tree and a
# generated-content manifest, from the parser's unit test.
compile_fuzzer -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=fuzzer,address,undefined -fsanitize-address-use-after-scope \
    -I"$source_dir/include" -I"$source_dir/compat" \
    -I"$source_dir/lib/core" -I"$source_dir/lib/source" \
    -I"$source_dir/lib/meta" -I"$source_dir/lib/write" \
    -I"$source_dir/lib/io" -I"$source_dir/lib/layers" \
    "$source_dir/fuzz/mtree.c" "$fuzz_library" $codec_libs -o "$work_dir/fuzz-mtree"
mtree_corpus=mtree-fuzz-corpus
mkdir -p "$mtree_corpus"
if test ! -f "$mtree_corpus/mtree-c.seed"; then
    ./test-mtree --seed "$mtree_corpus"
fi
run_fuzzer "$work_dir/fuzz-mtree" "$mtree_corpus" 65536 10
