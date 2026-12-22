# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
ACLOCAL_AMFLAGS = -I m4
AM_CPPFLAGS = -I$(top_srcdir)/include -I$(top_srcdir)/lib/core \
	-I$(top_srcdir)/compat -I$(top_srcdir)/cmd/fsimg \
	-I$(top_srcdir)/lib/meta -I$(top_srcdir)/lib/source \
	-I$(top_srcdir)/lib/write -I$(top_srcdir)/lib/io \
	-I$(top_srcdir)/lib/output \
	-I$(top_srcdir)/lib/extract \
	-I$(top_srcdir)/lib/read -I$(top_srcdir)/lib/formats \
	-I$(top_srcdir)/lib/layers \
	-I$(top_srcdir)/lib/formats/fat -I$(top_srcdir)/lib/formats/exfat \
	-I$(top_srcdir)/lib/formats/qnx6 -I$(top_srcdir)/lib/formats/qnx4 \
	-I$(top_srcdir)/lib/formats/erofs -I$(top_srcdir)/lib/formats/ufs \
	-I$(top_srcdir)/lib/formats/iso9660 -I$(top_srcdir)/lib/formats/hfsplus \
	-I$(top_srcdir)/lib/formats/apfs -I$(top_srcdir)/lib/formats/littlefs \
	$(ZLIB_CFLAGS) $(ZSTD_CFLAGS) $(LZMA_CFLAGS) \
	-I$(top_srcdir)/lib/formats/ifs \
	-I$(top_srcdir)/lib/codec
# WERROR_CFLAGS is -Werror under configure --enable-werror, else empty.
AM_CFLAGS = -std=c11 -Wall -Wextra -Wpedantic $(WERROR_CFLAGS)
AM_CXXFLAGS = -std=c++11 -Wall -Wextra -Wpedantic $(WERROR_CFLAGS)
# The distcheck build keeps the configured Ruby, which a host may install
# only under a versioned name, such as ruby33 on FreeBSD. It always treats
# warnings as errors, with the compiler configure finds by default, so a
# release archive is proven warning-free.
AM_DISTCHECK_CONFIGURE_FLAGS = RUBY="$(RUBY)" --enable-werror
# The sanitizer and fuzz scripts run `make distdir` and `make check` as
# sub-makes. MAKE names this make program (gmake rather than BSD make, say),
# and their rules start with + to pass the jobserver. A + line runs even
# under make -n, so automake's am__make_dryrun keeps a dry run from
# replacing the previous sanitizer build.
SANITIZE_ENV = MAKE="$(MAKE)" MSAN_ZLIB="$(MSAN_ZLIB)"
include_HEADERS = include/fsimg.h
pkgconfigdir = $(libdir)/pkgconfig
pkgconfig_DATA = libfsimg.pc
dist_man_MANS = docs/fsimg.1 docs/libfsimg.3
dist_doc_DATA = LICENSE README.md docs/examples.md docs/references.md third-party/Unicode-LICENSE.txt \
	third-party/FreeBSD-sha256-LICENSE.txt third-party/FreeBSD-ufs-LICENSE.txt \
	third-party/lzfse-LICENSE.txt
examplesdir = $(datadir)/fsimg/examples
dist_examples_DATA = examples/example.h examples/create-tree.c examples/provider.c \
	examples/read-slice.c examples/extract.c
lib_LTLIBRARIES = libfsimg.la
noinst_LTLIBRARIES = libfsimg-core.la libfsimg-lzfse.la
libfsimg_la_SOURCES =
libfsimg_la_LIBADD = libfsimg-core.la
libfsimg_core_la_SOURCES = lib/core/context.c lib/core/internal.h \
	lib/core/fsimg-endian.h \
	lib/core/unicode.c lib/core/unicode.h lib/core/case-tables.h \
	lib/core/calendar.c lib/core/sha256.c lib/core/sha256.h \
	lib/core/crc32c.c lib/core/crc32c.h \
	lib/core/settings.c lib/core/settings.h \
	lib/core/codec-memory.c lib/core/codec-memory.h \
	lib/formats/format.c lib/formats/format.h \
	lib/formats/decmpfs.c lib/formats/decmpfs.h \
	lib/io/io.c lib/output/publish.c lib/output/publish.h \
	lib/output/write.c \
	lib/extract/extract.c lib/extract/extract.h \
	lib/extract/mtree-writer.c lib/extract/mtree-writer.h \
	lib/meta/meta.h lib/meta/store.c lib/meta/records.c lib/meta/sort.c \
	lib/meta/extent.c lib/meta/runs.c \
	lib/write/writer.h lib/write/writer.c lib/write/catalog.c \
	lib/write/emit.h lib/write/emit.c \
	lib/source/source.h lib/source/source.c lib/source/scan.c \
	lib/source/mtree.h lib/source/mtree.c lib/source/manifest.c \
	lib/source/generated.h lib/source/generated.c \
	lib/io/io.h lib/io/input.h lib/io/input.c \
	lib/read/directory.c lib/read/directory.h \
	lib/read/reader.h lib/read/reader.c \
	lib/read/salvage.c \
	lib/read/selection.c lib/read/selection.h \
	lib/layers/layer.h lib/layers/stack.c lib/layers/types.c \
	lib/layers/image.c lib/layers/gpt.c lib/layers/mbr.c lib/layers/apm.c \
	lib/layers/plan.c lib/layers/output.c \
	lib/layers/chunks.c lib/layers/plist.c lib/layers/dmg.c \
	lib/layers/vhd.c lib/layers/simg.c lib/layers/transcode.c \
	lib/layers/spool.c lib/layers/gzip.c lib/layers/ifsboot.c \
	lib/layers/hbcifs.c \
	lib/formats/fat/fat.h lib/formats/fat/descriptor.c lib/formats/fat/codec.c \
	lib/formats/fat/name-tables.h lib/formats/fat/read.c \
	lib/formats/fat/directory.c lib/formats/fat/verify.c \
	lib/formats/fat/write.h lib/formats/fat/write-plan.c \
	lib/formats/fat/write-names.c lib/formats/fat/write-meta.c \
	lib/formats/fat/write-emit.c lib/formats/hfsplus/hfsplus.h \
	lib/formats/hfsplus/codec.c lib/formats/hfsplus/unicode.c \
	lib/formats/hfsplus/unicode-tables.h \
	lib/formats/hfsplus/descriptor.c lib/formats/hfsplus/volume.c \
	lib/formats/hfsplus/fork.c lib/formats/hfsplus/btree.c \
	lib/formats/hfsplus/catalog.c lib/formats/hfsplus/attributes.c \
	lib/formats/hfsplus/compress.c \
	lib/formats/hfsplus/directory.c lib/formats/hfsplus/read.c \
	lib/formats/hfsplus/verify.c \
	lib/formats/hfsplus/write-hfsplus.h lib/formats/hfsplus/write-plan.c \
	lib/formats/hfsplus/write-btree.c lib/formats/hfsplus/write-emit.c \
	lib/formats/apfs/apfs.h lib/formats/apfs/codec.c \
	lib/formats/apfs/object.c lib/formats/apfs/checkpoint.c \
	lib/formats/apfs/btree.c lib/formats/apfs/omap.c \
	lib/formats/apfs/spaceman.c \
	lib/formats/apfs/unicode.c lib/formats/apfs/unicode-tables.h \
	lib/formats/apfs/write-apfs.h lib/formats/apfs/write-btree.c \
	lib/formats/apfs/write-plan.c lib/formats/apfs/write-trees.c \
	lib/formats/apfs/write-emit.c \
	lib/formats/apfs/descriptor.c lib/formats/apfs/volume.c \
	lib/formats/apfs/read.c lib/formats/apfs/inode.c \
	lib/formats/apfs/directory.c lib/formats/apfs/content.c \
	lib/formats/apfs/compress.c \
	lib/formats/apfs/records.c lib/formats/apfs/verify.c \
	lib/formats/exfat/exfat.h lib/formats/exfat/descriptor.c \
	lib/formats/exfat/codec.c \
	lib/formats/exfat/boot.c lib/formats/exfat/allocation.c \
	lib/formats/exfat/read.c lib/formats/exfat/directory.c \
	lib/formats/exfat/names.c lib/formats/exfat/verify.c \
	lib/formats/exfat/write-exfat.h lib/formats/exfat/write-plan.c \
	lib/formats/exfat/write-emit.c \
	lib/formats/qnx6/qnx6.h lib/formats/qnx6/descriptor.c \
	lib/formats/qnx6/codec.c lib/formats/qnx6/header.c \
	lib/formats/qnx6/tree.c lib/formats/qnx6/bitmap.c \
	lib/formats/qnx6/inode.c lib/formats/qnx6/names.c \
	lib/formats/qnx6/directory.c lib/formats/qnx6/read.c \
	lib/formats/qnx6/verify.c lib/formats/qnx6/write-qnx6.h \
	lib/formats/qnx6/write-plan.c lib/formats/qnx6/write-emit.c \
	lib/formats/erofs/erofs.h lib/formats/erofs/codec.c \
	lib/formats/erofs/descriptor.c lib/formats/erofs/read.c \
	lib/formats/erofs/meta.c lib/formats/erofs/map.c \
	lib/formats/erofs/zmap.c lib/formats/erofs/cluster.c \
	lib/formats/erofs/content.c lib/formats/erofs/directory.c \
	lib/formats/erofs/verify.c lib/formats/erofs/xattr.c \
	lib/formats/erofs/write-erofs.h lib/formats/erofs/write-plan.c \
	lib/formats/erofs/write-dir.c lib/formats/erofs/write-emit.c \
	lib/formats/erofs/write-lz4.c \
	lib/formats/littlefs/littlefs.h lib/formats/littlefs/descriptor.c \
	lib/formats/littlefs/codec.c lib/formats/littlefs/log.c \
	lib/formats/littlefs/read.c lib/formats/littlefs/directory.c \
	lib/formats/littlefs/content.c lib/formats/littlefs/verify.c \
	lib/formats/littlefs/write-littlefs.h \
	lib/formats/littlefs/write-plan.c lib/formats/littlefs/write-emit.c \
	lib/formats/ufs/ufs.h lib/formats/ufs/codec.c \
	lib/formats/ufs/super.c lib/formats/ufs/geometry.c \
	lib/formats/ufs/group.c lib/formats/ufs/descriptor.c \
	lib/formats/ufs/read.c lib/formats/ufs/inode.c lib/formats/ufs/map.c \
	lib/formats/ufs/directory.c lib/formats/ufs/content.c \
	lib/formats/ufs/xattr.c lib/formats/ufs/verify.c \
	lib/formats/ufs/write-ufs.h lib/formats/ufs/write-plan.c \
	lib/formats/ufs/write-dir.c lib/formats/ufs/write-emit.c \
	lib/formats/ufs/freebsd/fs.h lib/formats/ufs/freebsd/import.h \
	lib/formats/ufs/freebsd/ffs_subr.c lib/formats/ufs/freebsd/ffs_tables.c \
	lib/formats/ufs/freebsd/mkfs.c lib/formats/ufs/freebsd/fsck_inode.c \
	lib/formats/qnx4/qnx4.h lib/formats/qnx4/descriptor.c \
	lib/formats/qnx4/codec.c lib/formats/qnx4/volume.c \
	lib/formats/qnx4/extent.c lib/formats/qnx4/bitmap.c \
	lib/formats/qnx4/inode.c lib/formats/qnx4/names.c \
	lib/formats/qnx4/directory.c lib/formats/qnx4/read.c \
	lib/formats/qnx4/verify.c lib/formats/qnx4/write-qnx4.h \
	lib/formats/qnx4/write-plan.c lib/formats/qnx4/write-emit.c \
	lib/formats/iso9660/iso9660.h lib/formats/iso9660/descriptor.c \
	lib/formats/iso9660/codec.c lib/formats/iso9660/volume.c \
	lib/formats/iso9660/names.c lib/formats/iso9660/directory.c \
	lib/formats/iso9660/read.c lib/formats/iso9660/eltorito.c \
	lib/formats/iso9660/susp.c lib/formats/iso9660/rockridge.c \
	lib/formats/iso9660/verify.c lib/formats/iso9660/write-iso9660.h \
	lib/formats/iso9660/write-names.c lib/formats/iso9660/write-susp.c \
	lib/formats/iso9660/write-plan.c lib/formats/iso9660/write-emit.c \
	compat/host.c compat/host.h compat/private.c compat/private.h \
	lib/codec/codec.h lib/codec/bzip2.c lib/codec/lz4.c lib/codec/lzfse.c \
	lib/codec/lzo1x.c lib/codec/nrv2b.c \
	lib/formats/ifs/ifs.h lib/formats/ifs/descriptor.c \
	lib/formats/ifs/records.c lib/formats/ifs/volume.c \
	lib/formats/ifs/tree.c lib/formats/ifs/names.c \
	lib/formats/ifs/directory.c lib/formats/ifs/read.c \
	lib/formats/ifs/verify.c lib/formats/ifs/write-ifs.h \
	lib/formats/ifs/write-plan.c \
	lib/formats/ifs/write-emit.c
# The system zlib is the core's one required third-party library; never
# vendored. The optional compression libraries join it when configure
# found them (specs/design-compression-libs.md): each profile's source is
# compiled only under its conditional, and distributed in every build.
# The library objects hide every symbol include/fsimg.h does not declare,
# which FSIMG_BUILDING marks for export, so the shared library exports only
# the public API; programs that need internal functions link libfsimg-core.la
# itself (check-exports).
libfsimg_core_la_CPPFLAGS = $(AM_CPPFLAGS) -DFSIMG_BUILDING
libfsimg_core_la_CFLAGS = $(AM_CFLAGS) -fvisibility=hidden
libfsimg_core_la_LIBADD = libfsimg-lzfse.la $(ZLIB_LIBS) $(ZSTD_LIBS) $(LZMA_LIBS)
# Apple's imported decoders keep their own style, so they build alone, relaxing
# only the warnings docs/references.md lists. NDEBUG, because the library must
# not abort; the switch in place of computed goto, which is not C11.
libfsimg_lzfse_la_SOURCES = lib/codec/lzfse/lzfse_decode_base.c \
	lib/codec/lzfse/lzfse_fse.c lib/codec/lzfse/lzfse_fse.h \
	lib/codec/lzfse/lzfse_internal.h lib/codec/lzfse/lzfse_tunables.h \
	lib/codec/lzfse/lzvn_decode_base.c lib/codec/lzfse/lzvn_decode_base.h
libfsimg_lzfse_la_CPPFLAGS = -DNDEBUG -DHAVE_LABELS_AS_VALUES=0
libfsimg_lzfse_la_CFLAGS = $(AM_CFLAGS) -fvisibility=hidden -Wno-sign-compare \
	-Wno-unused-label
if FSIMG_ZSTD
libfsimg_core_la_SOURCES += lib/layers/zstd.c
endif
if FSIMG_XZ
libfsimg_core_la_SOURCES += lib/layers/xz.c
endif
libfsimg_la_LDFLAGS = -version-info 0:0:0 -no-undefined
bin_PROGRAMS = fsimg
fsimg_SOURCES = cmd/fsimg/main.c cmd/fsimg/cli.h cmd/fsimg/options.c \
	cmd/fsimg/display.c cmd/fsimg/paths.c cmd/fsimg/job.c cmd/fsimg/worker.h \
	cmd/fsimg/protocol.c cmd/fsimg/protocol.h cmd/fsimg/worker-parent.c \
	cmd/fsimg/worker-child.c cmd/fsimg/worker-output.c \
	cmd/fsimg/sandbox.c cmd/fsimg/sandbox.h compat/clock.c compat/spawn.c
fsimg_LDADD = libfsimg-core.la
noinst_PROGRAMS = example-create-tree example-provider example-read-slice example-extract
noinst_PROGRAMS += fsimg-rss fsimg-rss-guard
fsimg_rss_SOURCES = $(fsimg_SOURCES) test/qualify-rss.c
# Qualification collects each existing child reap without a second supervisor.
fsimg_rss_CPPFLAGS = $(AM_CPPFLAGS) -Dmain=fsimg_measured_main \
	-Dwaitpid=fsimg_rss_waitpid
fsimg_rss_LDADD = libfsimg-core.la
fsimg_rss_guard_SOURCES = test/qualify-rss.c test/qualify-rss-guard.c test/test.h
fsimg_rss_guard_CPPFLAGS = $(AM_CPPFLAGS) -DFSIMG_RSS_GUARD
example_create_tree_SOURCES = examples/create-tree.c examples/example.h
example_create_tree_LDADD = libfsimg.la
example_provider_SOURCES = examples/provider.c examples/example.h
example_provider_LDADD = libfsimg.la
example_read_slice_SOURCES = examples/read-slice.c examples/example.h
example_read_slice_LDADD = libfsimg.la
example_extract_SOURCES = examples/extract.c examples/example.h
example_extract_LDADD = libfsimg.la
test_programs = test-core test-endian test-endian-unsigned-char \
	test-private test-io test-device test-meta test-meta-sort test-meta-runs test-unicode test-format \
	test-catalog test-source test-mtree test-manifest test-publish test-fat test-fat-write test-emit \
	test-common test-salvage test-driver-contracts test-layer-contracts test-codec-memory \
	test-metadata-loss test-wrap-truncated \
	test-sandbox test-sandbox-setup test-extract test-protocol test-worker test-staged-verify \
	test-salvage-terminal test-exfat \
	test-exfat-scale test-qnx6 test-qnx6-seam test-qnx6-write test-qnx4 test-qnx4-write \
	test-ufs test-ufs-verify test-ufs-faults \
	test-littlefs test-littlefs-verify test-littlefs-faults test-erofs test-erofs-verify \
	test-erofs-faults test-erofs-fixtures \
	test-erofs-write test-ufs-write test-littlefs-write \
	test-lzfse test-decmpfs test-hfsplus-codec test-hfsplus \
	test-apfs-codec test-apfs test-apfs-list test-apfs-content \
	test-apfs-write-btree test-apfs-write test-apfs-spaceman \
	test-apfs-verify \
	test-hfsplus-salvage test-apfs-salvage \
	test-hfsplus-verify test-hfsplus-faults test-apfs-faults \
	test-apfs-snapshot test-hfsplus-unicode test-hfsplus-write \
	test-apfs-unicode \
	test-ifs test-iso9660 test-iso9660-faults test-iso9660-write \
	test-ifs-write test-cli \
	test-qualify test-fragment test-posix test-layers test-layers-apm \
	test-layers-write test-scheme-planning \
	test-containers test-compression test-gzip-write test-holes test-settings \
	header-c \
	header-cxx test-codec test-hbcifs test-ifsboot test-ifsboot-write
# Fixture generators support integration tests; they are not tests.
check_PROGRAMS = $(test_programs) layers-compose hfsplus-marks hfsplus-write-gen \
	test-iso9660-scale test-hfsplus-scale test-apfs-scale test-iso9660-write-scale \
	test-erofs-scale test-littlefs-seeds
QUICK_TESTS = $(test_programs) test/ufs-integration.sh test/littlefs-integration.sh test/hfsplus-integration.sh \
	test/erofsdump.sh test/erofs-integration.sh \
	test/ufsinspect.sh \
	test/apfsdump.sh test/apfs-tools.sh test/apfs-integration.sh \
	test/fat-integration.sh test/exfat-integration.sh \
	test/qnx6-integration.sh test/qnx4-integration.sh \
	test/ifs-integration.sh \
	test/layers-integration.sh test/containers-integration.sh \
	test/compression-integration.sh test/cli.sh test/baseline.sh \
	test/iso9660-corpus-check.sh test/iso9660-integration.sh \
	test/iso9660-boot.sh test/iso9660-writer.sh
TESTS = $(QUICK_TESTS) test/spec.sh
nodist_check_SCRIPTS = test/ufs-integration.sh test/littlefs-integration.sh test/erofs-integration.sh test/apfs-integration.sh test/fat-integration.sh test/exfat-integration.sh \
	test/qnx6-integration.sh test/qnx4-integration.sh \
	test/ifs-integration.sh \
	test/layers-integration.sh test/containers-integration.sh \
	test/compression-integration.sh test/cli.sh test/baseline.sh \
	test/spec.sh \
	test/iso9660-corpus-check.sh test/iso9660-integration.sh \
	test/iso9660-boot.sh test/iso9660-writer.sh \
	test/codec-integration.sh
# The scalar codecs, built once with each signedness of plain char.
test_endian_SOURCES = test/endian.c test/test.h lib/core/fsimg-endian.h
test_endian_CFLAGS = $(AM_CFLAGS) -fsigned-char
test_endian_unsigned_char_SOURCES = $(test_endian_SOURCES)
test_endian_unsigned_char_CFLAGS = $(AM_CFLAGS) -funsigned-char
test_codec_memory_SOURCES = test/codec-memory.c test/test.h
test_codec_memory_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_core_SOURCES = test/core.c test/test.h test/digest.c test/digest.h
test_core_LDADD = libfsimg-core.la
test_cli_SOURCES = test/cli.c test/test.h cmd/fsimg/cli.h cmd/fsimg/options.c \
	cmd/fsimg/display.c cmd/fsimg/paths.c cmd/fsimg/job.c cmd/fsimg/worker.h \
	cmd/fsimg/protocol.c cmd/fsimg/protocol.h cmd/fsimg/sandbox.c cmd/fsimg/sandbox.h \
	compat/clock.c
test_cli_LDADD = libfsimg-core.la
# The private-directory routine alone, its mkdirat hooked by the test; its
# own flags keep its compat objects apart from the library's.
test_private_SOURCES = test/private.c test/private-seam.c test/test.h \
	compat/host.c compat/host.h compat/private.h
test_private_CPPFLAGS = $(AM_CPPFLAGS)
test_qualify_SOURCES = test/qualify.c test/test.h
test_qualify_LDADD = libfsimg.la
test_fragment_SOURCES = test/fragment.c test/test.h
test_fragment_LDADD = libfsimg.la
test_io_SOURCES = test/io.c test/test.h
test_io_LDADD = libfsimg-core.la
test_device_SOURCES = test/device.c test/device-seam.c test/test.h \
	cmd/fsimg/sandbox.c cmd/fsimg/sandbox.h
test_device_LDADD = libfsimg-core.la
test_meta_SOURCES = test/meta.c test/test.h test/meta-frame.h
test_meta_LDADD = libfsimg-core.la
test_meta_sort_SOURCES = test/meta-sort.c test/test.h
test_meta_sort_LDADD = libfsimg-core.la
test_meta_runs_SOURCES = test/meta-runs.c test/test.h test/meta-frame.h
test_meta_runs_LDADD = libfsimg-core.la
test_unicode_SOURCES = test/unicode.c test/test.h
test_unicode_LDADD = libfsimg-core.la
test_format_SOURCES = test/format.c test/test.h
test_format_LDADD = libfsimg-core.la
test_layers_SOURCES = test/layers.c test/layers-fixture.h test/test.h
test_layers_LDADD = libfsimg-core.la
test_layers_apm_SOURCES = test/layers-apm.c test/layers-fixture.h test/test.h
test_layers_apm_LDADD = libfsimg-core.la
test_settings_SOURCES = test/settings.c test/test.h
test_settings_LDADD = libfsimg-core.la
test_layers_write_SOURCES = test/layers-write.c test/ufs-gen.c test/ufs-gen.h test/test.h
test_layers_write_LDADD = libfsimg-core.la
test_wrap_truncated_SOURCES = test/wrap-truncated.c test/test.h
test_wrap_truncated_LDADD = libfsimg-core.la
test_scheme_planning_SOURCES = test/scheme-planning.c test/test.h
test_scheme_planning_LDADD = libfsimg-core.la
test_containers_SOURCES = test/containers.c test/test.h test/bzip2-vectors.h
test_containers_LDADD = libfsimg-core.la
test_ifsboot_SOURCES = test/ifsboot.c test/test.h
test_ifsboot_LDADD = libfsimg-core.la
test_ifsboot_write_SOURCES = test/ifsboot-write.c test/test.h
test_ifsboot_write_LDADD = libfsimg-core.la
test_compression_SOURCES = test/compression.c test/test.h
test_compression_LDADD = libfsimg-core.la
test_hbcifs_SOURCES = test/hbcifs.c test/test.h
test_hbcifs_LDADD = libfsimg-core.la
test_gzip_write_SOURCES = test/gzip-write.c test/test.h
test_gzip_write_LDADD = libfsimg-core.la
test_holes_SOURCES = test/holes.c test/test.h
test_holes_LDADD = libfsimg-core.la
layers_compose_SOURCES = test/layers-compose.c
layers_compose_LDADD = libfsimg.la
hfsplus_marks_SOURCES = test/hfsplus-marks.c test/hfsplus-gen.c \
	test/hfsplus-gen.h test/test.h
test_posix_SOURCES = test/posix.c test/test.h
test_posix_LDADD = libfsimg.la
test_codec_SOURCES = test/codec.c test/test.h test/bzip2-vectors.h \
	test/lz4-vectors.h
# test/codec-integration.sh runs test-codec once per stream; linking the
# convenience library makes it a plain binary, not a libtool wrapper.
test_codec_LDADD = libfsimg-core.la
test_exfat_SOURCES = test/exfat.c test/test.h \
	test/baseline.c test/baseline.h test/digest.c test/digest.h
test_exfat_LDADD = libfsimg-core.la
test_ufs_SOURCES = test/ufs.c test/ufs-gen.c test/ufs-gen.h test/test.h
test_ufs_LDADD = libfsimg-core.la
test_ufs_verify_SOURCES = test/ufs-verify.c test/ufs-gen.c test/ufs-gen.h test/test.h
test_ufs_verify_LDADD = libfsimg-core.la
test_ufs_faults_SOURCES = test/ufs-faults.c test/ufs-gen.c test/ufs-gen.h test/test.h
test_ufs_faults_LDADD = libfsimg-core.la
test_erofs_SOURCES = test/erofs.c test/test.h test/erofs-gen.c \
	test/erofs-gen.h
test_erofs_LDADD = libfsimg-core.la $(ZLIB_LIBS) $(ZSTD_LIBS) $(LZMA_LIBS)
test_erofs_verify_SOURCES = test/erofs-verify.c test/test.h \
	test/erofs-gen.c test/erofs-gen.h
test_erofs_verify_LDADD = libfsimg.la
test_erofs_faults_SOURCES = test/erofs-faults.c test/test.h \
	test/erofs-gen.c test/erofs-gen.h
test_erofs_faults_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_erofs_fixtures_SOURCES = test/erofs-fixtures.c test/test.h
test_erofs_fixtures_LDADD = libfsimg-core.la
test_erofs_scale_SOURCES = test/erofs-scale.c test/test.h test/scale.h
test_erofs_scale_LDADD = libfsimg-core.la
test_erofs_write_SOURCES = test/erofs-write.c test/test.h
test_erofs_write_LDADD = libfsimg-core.la
test_ufs_write_SOURCES = test/ufs-write.c test/test.h
test_ufs_write_LDADD = libfsimg-core.la
test_littlefs_write_SOURCES = test/littlefs-write.c test/test.h
test_littlefs_write_LDADD = libfsimg-core.la
test_qnx6_SOURCES = test/qnx6.c test/test.h test/probe.h test/scale.h
test_qnx6_LDADD = libfsimg-core.la
# Include verify.c and bitmap.c to exercise their static scratch decoders.
test_qnx6_seam_SOURCES = test/qnx6-seam.c test/test.h test/meta-frame.h
test_qnx6_seam_LDADD = libfsimg-core.la
test_qnx6_write_SOURCES = test/qnx6-write.c test/test.h \
	test/digest.c test/digest.h
test_qnx6_write_LDADD = libfsimg-core.la
test_qnx4_SOURCES = test/qnx4.c test/test.h test/probe.h test/scale.h
test_qnx4_LDADD = libfsimg-core.la
test_qnx4_write_SOURCES = test/qnx4-write.c test/test.h test/scale.h
test_qnx4_write_LDADD = libfsimg-core.la
test_lzfse_SOURCES = test/lzfse.c test/lzfse-vectors.h test/test.h
test_lzfse_LDADD = libfsimg-core.la
test_decmpfs_SOURCES = test/decmpfs.c test/test.h
test_decmpfs_LDADD = libfsimg-core.la
test_hfsplus_codec_SOURCES = test/hfsplus-codec.c test/test.h
test_hfsplus_codec_LDADD = libfsimg-core.la
test_apfs_codec_SOURCES = test/apfs-codec.c test/apfs-gen.c test/apfs-gen.h \
	test/test.h
test_apfs_codec_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_apfs_SOURCES = test/apfs.c test/apfs-gen.c test/apfs-gen.h test/test.h
test_apfs_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_apfs_list_SOURCES = test/apfs-list.c test/apfs-gen.c test/apfs-gen.h test/test.h
test_apfs_list_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_apfs_list_CPPFLAGS = $(AM_CPPFLAGS) \
	-DAPFS_NAME_HASHES='"$(abs_top_srcdir)/test/fixtures/apfs/name-hashes.txt"'
test_apfs_content_SOURCES = test/apfs-content.c test/apfs-gen.c \
	test/apfs-gen.h test/test.h
test_apfs_content_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_apfs_write_btree_SOURCES = test/apfs-write-btree.c test/test.h
test_apfs_write_btree_LDADD = libfsimg-core.la
test_apfs_write_SOURCES = test/apfs-write.c test/apfs-native.c \
	test/apfs-native.h test/test.h
test_apfs_write_LDADD = libfsimg-core.la
test_apfs_spaceman_SOURCES = test/apfs-spaceman.c test/apfs-gen.c \
	test/apfs-gen.h test/test.h
test_apfs_spaceman_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_apfs_verify_SOURCES = test/apfs-verify.c test/apfs-gen.c \
	test/apfs-gen.h test/test.h
test_apfs_verify_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_hfsplus_SOURCES = test/hfsplus.c test/hfsplus-gen.c test/hfsplus-gen.h \
	test/lzfse-vectors.h test/test.h
test_hfsplus_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_apfs_faults_SOURCES = test/apfs-faults.c test/apfs-gen.c \
	test/apfs-gen.h test/test.h
test_apfs_faults_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_apfs_snapshot_SOURCES = test/apfs-snapshot.c test/apfs-gen.c \
	test/apfs-gen.h test/test.h
test_apfs_snapshot_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_apfs_salvage_SOURCES = test/apfs-salvage.c test/apfs-gen.c \
	test/apfs-gen.h test/test.h
test_apfs_salvage_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_hfsplus_faults_SOURCES = test/hfsplus-faults.c test/hfsplus-gen.c \
	test/hfsplus-gen.h test/test.h
test_hfsplus_faults_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_hfsplus_salvage_SOURCES = test/hfsplus-salvage.c test/hfsplus-gen.c \
	test/hfsplus-gen.h test/test.h
test_hfsplus_salvage_LDADD = libfsimg.la $(ZLIB_LIBS)
test_hfsplus_verify_SOURCES = test/hfsplus-verify.c test/hfsplus-gen.c \
	test/hfsplus-gen.h test/test.h
test_hfsplus_verify_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_hfsplus_unicode_SOURCES = test/hfsplus-unicode.c test/test.h \
	test/digest.c test/digest.h
test_hfsplus_unicode_LDADD = libfsimg-core.la
test_apfs_unicode_SOURCES = test/apfs-unicode.c test/test.h \
	test/digest.c test/digest.h
test_apfs_unicode_LDADD = libfsimg-core.la
test_apfs_unicode_CPPFLAGS = $(AM_CPPFLAGS) \
	-DAPFS_NAME_HASHES='"$(abs_top_srcdir)/test/fixtures/apfs/name-hashes.txt"'
test_hfsplus_write_SOURCES = test/hfsplus-write.c test/test.h \
	test/hfsplus-write-check.c test/hfsplus-write-check.h \
	test/hfsplus-write-fixture.c test/hfsplus-write-fixture.h \
	test/meta-frame.h
hfsplus_write_gen_SOURCES = test/hfsplus-write-gen.c \
	test/hfsplus-write-fixture.c test/hfsplus-write-fixture.h test/test.h
hfsplus_write_gen_LDADD = libfsimg-core.la
test_hfsplus_write_LDADD = libfsimg-core.la
test_iso9660_SOURCES = test/iso9660.c test/test.h \
	test/iso9660-image.c test/iso9660-image.h
test_iso9660_LDADD = libfsimg-core.la
test_iso9660_faults_SOURCES = test/iso9660-faults.c test/test.h \
	test/iso9660-image.c test/iso9660-image.h
test_iso9660_faults_LDADD = libfsimg-core.la
test_iso9660_write_SOURCES = test/iso9660-write.c test/test.h \
	test/meta-frame.h
test_iso9660_write_LDADD = libfsimg-core.la
test_iso9660_scale_SOURCES = test/iso9660-scale.c test/test.h test/scale.h
test_iso9660_scale_LDADD = libfsimg.la
test_hfsplus_scale_SOURCES = test/hfsplus-scale.c test/hfsplus-gen.h \
	test/test.h test/scale.h
test_hfsplus_scale_LDADD = libfsimg.la
test_apfs_scale_SOURCES = test/apfs-scale.c test/apfs-gen.c test/apfs-gen.h \
	test/test.h test/scale.h
test_apfs_scale_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_littlefs_seeds_SOURCES = test/littlefs-seeds.c test/littlefs-gen.c \
	test/littlefs-gen.h test/test.h
test_iso9660_write_scale_SOURCES = test/iso9660-write-scale.c test/test.h test/scale.h
test_iso9660_write_scale_LDADD = libfsimg.la
test_ifs_SOURCES = test/ifs.c test/test.h test/probe.h test/scale.h
test_ifs_LDADD = libfsimg-core.la
test_ifs_write_SOURCES = test/ifs-write.c test/test.h
test_ifs_write_LDADD = libfsimg-core.la
test_exfat_scale_SOURCES = test/exfat-scale.c test/test.h
test_exfat_scale_LDADD = libfsimg.la
test_catalog_SOURCES = test/catalog.c test/test.h test/entry-log.h \
	test/meta-frame.h
test_catalog_LDADD = libfsimg-core.la
test_source_SOURCES = test/source.c test/test.h test/socket.c test/socket.h
test_source_LDADD = libfsimg-core.la
test_mtree_SOURCES = test/mtree.c test/test.h
test_mtree_LDADD = libfsimg-core.la
test_manifest_SOURCES = test/manifest.c test/test.h test/digest.c \
	test/digest.h test/socket.c test/socket.h
test_manifest_LDADD = libfsimg-core.la
test_fat_SOURCES = test/fat.c test/test.h test/probe.h test/force-short.h \
	test/baseline.c test/baseline.h test/digest.c test/digest.h
test_fat_LDADD = libfsimg-core.la
test_fat_write_SOURCES = test/fat-write.c test/test.h \
	test/baseline.c test/baseline.h test/digest.c test/digest.h
test_fat_write_LDADD = libfsimg-core.la
test_driver_contracts_SOURCES = test/driver-contracts.c test/littlefs-gen.c test/littlefs-gen.h test/contract.c \
	test/apfs-gen.c test/apfs-gen.h \
	test/contract.h test/hfsplus-gen.c test/hfsplus-gen.h \
	test/erofs-contract.c test/erofs-contract.h test/erofs-gen.c \
	test/erofs-gen.h test/ufs-gen.c test/ufs-gen.h test/test.h
test_driver_contracts_LDADD = libfsimg-core.la $(ZLIB_LIBS)
test_layer_contracts_SOURCES = test/layer-contracts.c test/contract.c \
	test/contract.h
test_layer_contracts_LDADD = libfsimg-core.la
test_common_SOURCES = test/common.c test/test.h
test_common_LDADD = libfsimg-core.la
test_salvage_SOURCES = test/salvage.c test/test.h
test_salvage_LDADD = libfsimg-core.la

test_emit_SOURCES = test/emit.c test/test.h
test_emit_LDADD = libfsimg-core.la
test_metadata_loss_SOURCES = test/metadata-loss.c test/test.h
test_metadata_loss_LDADD = libfsimg-core.la
test_extract_SOURCES = test/extract.c test/test.h test/probe.h test/entry-log.h
test_extract_LDADD = libfsimg-core.la
test_protocol_SOURCES = test/protocol.c test/test.h \
	cmd/fsimg/protocol.c cmd/fsimg/protocol.h cmd/fsimg/job.c cmd/fsimg/worker.h
test_protocol_LDADD = libfsimg-core.la
test_worker_SOURCES = test/worker.c test/test.h test/socket.c test/socket.h \
	cmd/fsimg/worker.h cmd/fsimg/job.c cmd/fsimg/protocol.c cmd/fsimg/protocol.h \
	cmd/fsimg/worker-parent.c cmd/fsimg/worker-child.c cmd/fsimg/worker-output.c \
	cmd/fsimg/sandbox.c cmd/fsimg/sandbox.h compat/clock.c compat/spawn.c
# Test hooks inject clock failures and observe child memory, cancel reads
# and charged work without changing the production worker.
# glibc fortify's renamed read inline calls __read_alias and bypasses the hook.
# Disable fortify for this target so every redirected read reaches the hook.
test_worker_CPPFLAGS = $(AM_CPPFLAGS) -Dclock_gettime=fsimg_test_clock_gettime \
	-Dfsimg_ctx_get_stats=fsimg_test_worker_get_stats \
	-U_FORTIFY_SOURCE -Dread=fsimg_test_read \
	-Dfsimg_ctx_new=fsimg_test_worker_ctx_new
test_worker_LDADD = libfsimg-core.la
test_staged_verify_SOURCES = $(fsimg_SOURCES) test/staged-verify.c test/test.h
test_staged_verify_CPPFLAGS = $(AM_CPPFLAGS) -Dmain=fsimg_test_command_main
test_staged_verify_LDADD = libfsimg-core.la
test_salvage_terminal_SOURCES = $(fsimg_SOURCES) test/salvage-terminal.c test/test.h
test_salvage_terminal_CPPFLAGS = $(AM_CPPFLAGS) -Dmain=fsimg_test_command_main \
	-Dfsync=fsimg_test_terminal_fsync
test_salvage_terminal_LDADD = libfsimg-core.la
test_publish_SOURCES = test/publish.c test/test.h
test_publish_LDADD = libfsimg-core.la
test_sandbox_SOURCES = test/sandbox.c cmd/fsimg/sandbox.c cmd/fsimg/sandbox.h
test_sandbox_LDADD = libfsimg-core.la
test_sandbox_setup_SOURCES = test/sandbox-setup.c cmd/fsimg/sandbox.c
test_sandbox_setup_CPPFLAGS = $(AM_CPPFLAGS) \
	-Dsyscall=fsimg_test_syscall -Dprctl=fsimg_test_prctl
test_sandbox_setup_LDADD = libfsimg-core.la
header_c_SOURCES = test/header.c
header_c_LDADD = libfsimg.la
header_cxx_SOURCES = test/header_cpp.cc
header_cxx_LDADD = libfsimg.la
EXTRA_DIST = LICENSE README.md NEWS SECURITY.md TODO.md \
	build-aux/device-check.sh \
	libfsimg.pc.in docs/examples.md \
	build-aux/check-ascii.sh build-aux/check-dist.sh build-aux/ci-check.sh \
	build-aux/check-seek-holes.sh build-aux/check-exports.sh \
	build-aux/sanitize.sh \
	build-aux/check-install.sh build-aux/check-installed.rb \
	build-aux/fuzz.sh \
	build-aux/build-fatcat.sh build-aux/fatcat-freebsd.patch \
	build-aux/build-cdrtools.sh build-aux/build-hfsfuse.sh \
	build-aux/build-erofs-utils.sh docs/erofs-research.md \
	docs/ufs-research.md docs/littlefs-research.md \
	build-aux/build-apfs-oracles.sh docs/apfs-research.md \
	build-aux/build-msan-zlib.sh \
	build-aux/linux-check.sh build-aux/linux-check/Dockerfile \
	docs/implementation-plan.md docs/build.md docs/platform-evidence.md \
	docs/references.md docs/qualification.md .github/workflows/check.yml \
	docs/qnx6-research.md docs/qnx6-infrastructure.md docs/todo-qnx6.md \
	docs/spec-testing-plan.md docs/qnx4-plan.md docs/qnx4-research.md \
	docs/todo-qnx4.md docs/architecture-analysis.md docs/ifs-plan.md \
	docs/ifs-research.md docs/todo-ifs.md docs/todo-salvage-open-checks.md \
	docs/hfsplus-plan.md docs/hfsplus-research.md docs/todo-hfsplus.md \
	docs/apfs-plan.md docs/erofs-plan.md docs/ufs-plan.md \
	docs/udf-plan.md docs/udf-research.md docs/todo-udf.md \
	docs/iso9660-plan.md docs/todo-iso9660.md \
	specs/README.md specs/principles.md specs/architecture.md \
	specs/style.md specs/design-api.md specs/design-storage.md \
	specs/design-device-input.md specs/design-device-nodes.md \
	specs/design-sources.md specs/design-fat-reader.md specs/design-fat-writer.md \
	specs/design-placement.md \
	specs/design-extraction-worker.md specs/design-exfat.md specs/design-qnx6.md \
	specs/design-qnx6-driver.md specs/design-qnx4.md specs/design-qnx4-driver.md \
	specs/design-metadata.md specs/design-mtree.md specs/design-sizing.md \
	specs/design-settings.md specs/design-metadata-loss.md \
	specs/design-container-plans.md \
	specs/design-driver-contract-tests.md specs/design-verification-helpers.md \
	specs/design-binary-primitives.md \
	specs/design-scheme-planning.md specs/design-relic-generation.md \
	specs/design-generated-verification.md \
	specs/design-layers.md specs/design-content.md \
	specs/design-directories.md specs/design-emission.md \
	specs/design-holes.md specs/design-ifs.md specs/design-ifs-driver.md \
	specs/design-hfsplus.md specs/design-hfsplus-driver.md \
	specs/design-apfs.md specs/design-apfs-driver.md \
	specs/design-erofs.md specs/design-erofs-driver.md \
	specs/design-ufs.md specs/design-ufs-driver.md \
	specs/design-littlefs.md specs/design-littlefs-driver.md \
	specs/design-codecs.md specs/design-compression-libs.md \
	specs/design-udf.md specs/design-udf-driver.md \
	specs/design-iso9660.md specs/design-iso9660-driver.md \
	tools/qnx/decode/q6dump.py tools/qnx/decode/q6ls.py \
	tools/qnx/decode/q6walk.py tools/qnx/guest/pop.sh \
	tools/qnx/guest/pop2.sh tools/qnx/guest/pop4.sh tools/qnx/guest/manifest4.sh \
	tools/qnx/guest/qualify.sh tools/qnx/guest/qualify4.sh \
	tools/qnx/guest/popifs.sh tools/qnx/decode/ifsdump.py \
	tools/qnx/decode/ifschunks.py tools/qnx/decode/ifsflip.py \
	tools/qnx/decode/ifsqual.py tools/qnx/guest/qualifyifs.sh \
	tools/qnx/decode/ifscorrupt.py tools/qnx/vm/bootifs.sh \
	tools/qnx/oracle/oracle.c tools/qnx/oracle/build.sh \
	tools/qnx/vm/load.py \
	tools/qnx/decode/q4dump.py tools/qnx/pcm/pcmq4.py tools/qnx/pcm/pcmq6.py tools/qnx/pcm/shdis.py \
	tools/qnx/pcm/shrange.py tools/qnx/vm/boot.sh \
	tools/qnx/vm/capture.sh tools/qnx/vm/click.py tools/qnx/vm/env.sh \
	tools/qnx/vm/guest.sh tools/qnx/vm/mon.py tools/qnx/vm/monitor.sh \
	tools/qnx/vm/ppm2png.py tools/qnx/vm/put.sh \
	tools/qnx/vm/qsh.py tools/qnx/vm/shot.sh tools/qnx/vm/type.py \
	tools/qnx/vm/vmstart.sh \
	tools/gen-apfs-tables.rb \
	tools/gen-fat-tables.rb tools/gen-hfsplus-tables.rb \
	tools/hfsplus-unicode-exceptions.txt tools/hfsplus/capture.rb \
	tools/hfsplus/qualify.rb \
	tools/erofs/capture.rb tools/erofs/erofsdump.rb tools/erofs/head2-bit.rb \
	tools/erofs/manifest.rb tools/erofs/qualify.sh \
	tools/littlefs/build.sh tools/littlefs/capture.rb \
	tools/littlefs/lfsdump.rb tools/littlefs/lfsref.c \
	tools/littlefs/qualify.rb \
	tools/ufs/capture.rb tools/ufs/md.sh tools/ufs/qualify.rb \
	tools/ufs/qualify-linux.sh tools/ufs/qualify-linux-vm.sh tools/ufs/ufsinspect.rb \
	tools/apfs/apfsdump.rb \
	tools/hfsplus/check-unicode-tables.rb \
	tools/hfsplus/e8_interrupt.rb tools/hfsplus/fields.rb \
	tools/hfsplus/index_keys.rb tools/hfsplus/ndif.rb \
	tools/hfsplus/patch_record.rb tools/hfsplus/populate.rb \
	tools/hfsplus/populate_attributes.rb tools/hfsplus/populate_compression.rb \
	tools/hfsplus/populate_fragmentation.rb tools/hfsplus/populate_large.rb \
	tools/hfsplus/populate_links.rb \
	tools/hfsplus/unicode-probe.rb \
	third-party/Unicode-LICENSE.txt \
	test/iso9660-corpus.sh test/iso9660-corpus.rb \
	test/iso9660-corpus-test.rb test/iso9660-corpus-check.sh.in \
	test/iso9660-evidence.rb test/iso9660-integration.sh.in \
	test/iso9660-integration.rb test/iso9660-scale.c test/iso9660-faults.c \
	test/iso9660-boot.rb test/iso9660-boot.sh.in \
	test/fixtures/iso9660/bios.asm test/fixtures/iso9660/efi.c \
	test/iso9660-writer.rb test/iso9660-writer-test.rb \
	test/iso9660-writer.sh.in test/iso9660-kernel.rb \
	test/iso9660-image.c test/iso9660-image.h \
	test/fat-integration.sh.in test/exfat-integration.sh.in test/qnx6-integration.sh.in \
	test/qnx4-integration.sh.in test/layers-integration.sh.in \
	test/containers-integration.sh.in test/compression-integration.sh.in \
	test/codec-integration.sh.in fuzz/fat.c fuzz/exfat.c fuzz/qnx6.c fuzz/erofs.c fuzz/qnx4.c fuzz/hfsplus.c \
	fuzz/apfs.c fuzz/ufs.c fuzz/littlefs.c \
	fuzz/protocol.c fuzz/image.c fuzz/container.c fuzz/plist.c fuzz/compression.c \
	fuzz/mtree.c fuzz/codec.c fuzz/bzip2.c fuzz/lzfse.c fuzz/ifs.c fuzz/iso9660.c \
	fuzz/iso9660-susp.c \
	test/ifs-integration.sh.in \
	test/ifs-native.rb \
	test/cli.sh.in test/qualify-cli.rb \
	test/cli/bundled_modes_test.rb \
	test/cli/change_directory_kinds_test.rb \
	test/cli/compressed_and_streams_test.rb \
	test/cli/compressed_create_test.rb \
	test/cli/container_create_test.rb \
	test/cli/containers_test.rb \
	test/cli/apm_test.rb \
	test/cli/apfs_info_test.rb \
	test/cli/apfs_snapshot_test.rb \
	test/cli/coordinator_worker_test.rb \
	test/cli/create_operands_test.rb \
	test/cli/examples_test.rb \
	test/cli/exfat_truncated_test.rb \
	test/cli/extra_data_mark_test.rb \
	test/cli/extract_here_test.rb \
	test/cli/extraction_acls_test.rb \
	test/cli/extraction_names_test.rb \
	test/cli/failed_creation_output_test.rb \
	test/cli/failures_test.rb \
	test/cli/fixtures.rb \
	test/cli/images.rb \
	test/cli/records.rb \
	test/cli/format_test.rb test/cli/force_location_test.rb \
	test/cli/layer_force_test.rb \
	test/cli/formats_test.rb \
	test/cli/helpers_test.rb \
	test/cli/hfsplus_create_test.rb \
	test/cli/hfsplus_native_test.rb \
	test/cli/hfsplus_truncated_test.rb \
	test/cli/hfsplus_verify_test.rb \
	test/cli/hfsplus_verify_manifest_test.rb \
	test/hfsplus-verify-expected.tsv \
	test/cli/human_commands_test.rb \
	test/cli/human_help_test.rb \
	test/cli/human_loss_bounds_test.rb \
	test/cli/ifs_create_test.rb \
	test/cli/ifs_test.rb test/cli/ifs_truncated_test.rb \
	test/cli/ifsboot_create_test.rb \
	test/cli/manifest_generated_test.rb \
	test/cli/manifest_host_test.rb \
	test/cli/manifest_refusals_test.rb \
	test/cli/members_test.rb \
	test/cli/merged_operands_test.rb \
	test/cli/minimize_test.rb \
	test/cli/iso_devices_test.rb \
	test/cli/erofs_create_test.rb \
	test/cli/erofs_settings_test.rb \
	test/cli/iso_settings_test.rb test/cli/iso_truncated_test.rb \
	test/cli/volume_snapshot_settings_test.rb \
	test/cli/case_setting_test.rb \
	test/cli/isohybrid_test.rb \
	test/cli/fat_root_test.rb test/cli/fat_truncated_test.rb \
	test/cli/salvage_test.rb \
	test/cli/qnx4_truncated_test.rb \
	test/cli/qnx6_truncated_test.rb \
	test/cli/scheme_truncated_test.rb \
	test/cli/mtree_export_test.rb \
	test/cli/mtree_failures_test.rb \
	test/cli/mtree_reporting_test.rb \
	test/cli/option_syntax_test.rb \
	test/cli/output_failures_test.rb \
	test/cli/output_inside_source_test.rb \
	test/cli/placement_test.rb \
	test/cli/partitioned_create_test.rb \
	test/cli/partitioned_test.rb \
	test/cli/posix_metadata_test.rb \
	test/cli/process.rb \
	test/cli/qnx4_test.rb \
	test/cli/qnx6_test.rb \
	test/cli/report_failure_test.rb \
	test/cli/run.rb \
	test/cli/sandbox_policy_test.rb \
	test/cli/tree_at_depth_limit_test.rb \
	test/cli/ufs_write_test.rb \
	test/cli/littlefs_write_test.rb \
	test/cli/verbose_names_test.rb test/cli/xz_test.rb \
	test/cli/zstd_test.rb test/cli/compress_option_test.rb \
	test/baseline.sh.in test/baseline.txt \
	specs/design-salvage.md specs/design-security.md specs/design-formats.md specs/design-cli.md \
	specs/design-spec-testing.md test/spec.sh.in \
	test/spec/Gemfile test/spec/Gemfile.lock test/spec/run.rb \
	test/spec/bundle.rb test/spec/bin test/spec/cases test/spec/lib \
	test/spec/suite
# Every git-tracked file reaches the distribution; see check-dist.sh.
dist-hook:
	$(SHELL) $(top_srcdir)/build-aux/check-dist.sh $(top_srcdir) $(distdir)

check-local: check-ascii check-fstat check-seek-holes check-exports
.PHONY: check-ascii check-fstat check-seek-holes check-exports check-asan check-ubsan
.PHONY: check-lsan check-msan check-security
.PHONY: check-scale check-fuzz check-fuzz-extended check-cli-rss check-extended
.PHONY: check-integration baseline-record
.PHONY: check-spec check-spec-extended check-spec-deep check-quick
.PHONY: check-install
check-install: all
	+$(SHELL) $(top_srcdir)/build-aux/check-install.sh "$(abs_top_builddir)" \
	    "$(MAKE)" "$(CC)" "$(CXX)" "$(CPPFLAGS)" "$(CFLAGS)" "$(CXXFLAGS)" \
	    "$(LDFLAGS)" "$(PKG_CONFIG)" "$(RUBY)"
.PHONY: check-installed-consumers check-installed-exports
CLEANFILES = provider-static provider-shared header-installed-cxx
# The installed shared library exports exactly the installed header's
# functions; check-install runs this with the install's own compiler flags.
check-installed-exports:
	$(SHELL) $(srcdir)/build-aux/check-exports.sh "$(libdir)/libfsimg.la" \
	    "$(includedir)/fsimg.h" $(CC) $(CPPFLAGS) -E
# A static consumer links the installed archive with the private libraries
# the installed metadata names, so the check follows libfsimg.pc rather
# than a list of its own. pkg-config quotes each flag for the shell, so the
# flags become the positional parameters through eval, less -lfsimg, which
# the archive replaces.
installed_private_libs = flags=`PKG_CONFIG_PATH= \
	PKG_CONFIG_LIBDIR="$(pkgconfigdir)" "$(PKG_CONFIG)" --static --libs \
	libfsimg` || exit 1; eval "set -- $$flags"; for flag do shift; \
	test "$$flag" = -lfsimg || set -- "$$@" "$$flag"; done
check-installed-consumers:
	$(installed_private_libs); \
	$(CC) "-I$(includedir)" $(CPPFLAGS) $(CFLAGS) -std=c11 $(LDFLAGS) \
	    "$(examplesdir)/provider.c" "$(libdir)/libfsimg.a" "$$@" -o provider-static
	$(CC) "-I$(includedir)" "-L$(libdir)" $(CPPFLAGS) $(CFLAGS) -std=c11 $(LDFLAGS) \
	    "$(examplesdir)/provider.c" -lfsimg -o provider-shared
	$(installed_private_libs); \
	$(CXX) "-I$(includedir)" $(CPPFLAGS) $(CXXFLAGS) -std=c++11 $(LDFLAGS) \
	    "$(srcdir)/test/header_cpp.cc" "$(libdir)/libfsimg.a" "$$@" -o header-installed-cxx
	./header-installed-cxx
# The scripts call test programs and helpers, so every check program is a
# prerequisite rather than a list kept in step with the scripts.
check-integration: $(check_PROGRAMS) fsimg \
	    test/fat-integration.sh test/exfat-integration.sh \
	    test/qnx6-integration.sh test/qnx4-integration.sh \
	    test/layers-integration.sh test/containers-integration.sh \
	    test/compression-integration.sh \
	    test/codec-integration.sh test/ifs-integration.sh
	./test/fat-integration.sh
	./test/exfat-integration.sh
	./test/qnx6-integration.sh
	./test/qnx4-integration.sh
	./test/layers-integration.sh
	./test/containers-integration.sh
	./test/compression-integration.sh
	./test/codec-integration.sh; result=$$?; test $$result = 0 -o $$result = 77
	./test/ifs-integration.sh; result=$$?; test $$result = 0 -o $$result = 77
	./test-ifs-write --native; result=$$?; test $$result = 0 -o $$result = 77
# Regenerate the checked-in comparison baseline; test/baseline.sh only reads it.
baseline-record: test-fat test-fat-write test-exfat test/baseline.sh
	./test/baseline.sh --record > $(srcdir)/test/baseline.txt.new || \
	    { rm -f $(srcdir)/test/baseline.txt.new; exit 1; }
	mv $(srcdir)/test/baseline.txt.new $(srcdir)/test/baseline.txt
check-scale: test-meta-sort test-catalog test-fat test-fat-write test-exfat-scale \
	    test-qnx6 test-qnx6-write test-qnx4 test-qnx4-write test-ifs test-iso9660-scale \
	    test-iso9660-write-scale test-hfsplus-scale test-apfs-scale test-erofs-scale
	./test-apfs-scale
	./test-apfs-scale --large
	./test-apfs-scale --wide
	./test-apfs-scale --extents
	./test-apfs-scale --deep
	./test-apfs-scale --names
	./test-apfs-scale --big-file
	./test-hfsplus-scale --catalog 1000000
	./test-hfsplus-scale --wide
	./test-hfsplus-scale --extents
	./test-hfsplus-scale --deep
	./test-hfsplus-scale --depth-limit
	./test-hfsplus-scale --capacity
	./test-iso9660-write-scale --wide
	./test-iso9660-write-scale --capacity
	./test-iso9660-scale --wide
	./test-iso9660-scale --deep
	./test-iso9660-scale --depth-limit
	./test-iso9660-scale --sections
	./test-iso9660-scale --capacity
	./test-meta-sort --scale
	./test-catalog --wide 100000
	./test-catalog --scale 100000
	./test-fat --scale
	./test-fat-write --scale
	./test-qnx6-write --scale
	./test-exfat-scale --huge; result=$$?; test $$result = 0 -o $$result = 77
	./test-qnx6 --scale; result=$$?; test $$result = 0 -o $$result = 77
	./test-qnx4 --scale; result=$$?; test $$result = 0 -o $$result = 77
	./test-qnx4-write --scale; result=$$?; test $$result = 0 -o $$result = 77
	MallocSpaceEfficient=1 ./test-ifs --scale
	fixtures=`./test-erofs-scale --list` || exit 1; \
	for fixture in $$fixtures; do \
	    ./test-erofs-scale $$fixture; result=$$?; \
	    test $$result = 0 -o $$result = 77 || exit 1; \
	done
check-fuzz: test-fat test-exfat test-qnx6 test-erofs test-qnx4 test-hfsplus test-apfs \
	    test-ufs test-littlefs-seeds test-ifs \
	    test-iso9660 test-codec test-lzfse \
	    test-protocol test-layers test-containers test-compression \
	    test-hbcifs test-mtree test-ifsboot test/spec.sh
	+@$(am__make_dryrun) || \
	    $(SANITIZE_ENV) $(SHELL) $(top_srcdir)/build-aux/fuzz.sh
check-fuzz-extended: test-fat test-exfat test-qnx6 test-erofs test-qnx4 test-hfsplus \
	    test-apfs test-ufs test-littlefs-seeds test-ifs \
	    test-iso9660 \
	    test-codec test-lzfse test-protocol test-layers test-containers \
	    test-compression test-hbcifs test-mtree test-ifsboot test/spec.sh
	+@$(am__make_dryrun) || \
	    $(SANITIZE_ENV) FUZZ_SECONDS=600 $(SHELL) $(top_srcdir)/build-aux/fuzz.sh
check-cli-rss: fsimg-rss fsimg-rss-guard
	./fsimg-rss-guard; result=$$?; test $$result = 0 -o $$result = 77
	$(RUBY) $(top_srcdir)/test/qualify-cli.rb ./fsimg-rss 100000
check-extended: test-qualify test-fragment test-exfat-scale check-cli-rss \
	    check-spec-extended test-hfsplus-scale
	./test-hfsplus-scale --catalog 10000000
	./test-qualify --catalog 10000000
	./test-qualify --wide 100000
	./test-fragment --fragments 1048576
	./test-exfat-scale --volume 33554432; result=$$?; test $$result = 0 -o $$result = 77
	./test-exfat-scale --volume 33554432000; result=$$?; test $$result = 0 -o $$result = 77
# The per-commit run: make check without the specification harness, its slowest
# test. ci-check.sh runs make check, so the harness still gates landing.
check-quick:
	$(MAKE) $(AM_MAKEFLAGS) check TESTS="$(QUICK_TESTS)"
# The specification-driven tests by profile; quick also runs in check.
check-spec: fsimg test/spec.sh
	./test/spec.sh quick; result=$$?; test $$result = 0 -o $$result = 77
check-spec-extended: fsimg test/spec.sh
	./test/spec.sh nightly; result=$$?; test $$result = 0 -o $$result = 77
check-spec-deep: fsimg test/spec.sh
	./test/spec.sh deep; result=$$?; test $$result = 0 -o $$result = 77
# The shared library exports exactly the functions include/fsimg.h declares.
# The tree passes, and two seeded headers fail: one declaring
# fsimg_seed_not_built, which the library lacks, and one without
# fsimg_options_init, which the library exports. A static-only build has no
# shared library (status 77) and nothing to seed.
CHECK_EXPORTS = $(SHELL) $(top_srcdir)/build-aux/check-exports.sh libfsimg.la
check-exports: libfsimg.la
	@set -e; status=0; $(CHECK_EXPORTS) $(top_srcdir)/include/fsimg.h \
	    $(CC) $(CPPFLAGS) -E || status=$$?; \
	if test "$$status" = 77; then exit 0; fi; \
	test "$$status" = 0; \
	trap 'rm -rf exports-seed' 0; trap 'exit 1' HUP INT TERM; \
	rm -rf exports-seed; mkdir exports-seed; \
	awk '/^fsimg_status_t fsimg_image_compose\(/ { print "void fsimg_seed_not_built(void);" } \
	    { print }' $(top_srcdir)/include/fsimg.h > exports-seed/fsimg_seed_not_built.h; \
	sed '/^void fsimg_options_init(/d' $(top_srcdir)/include/fsimg.h \
	    > exports-seed/fsimg_options_init.h; \
	for seed in fsimg_seed_not_built fsimg_options_init; do \
	    if $(CHECK_EXPORTS) "exports-seed/$$seed.h" \
	        $(CC) $(CPPFLAGS) -E 2>exports-seed/stderr; then \
	        echo "check-exports missed seed $$seed" >&2; exit 1; \
	    fi; \
	    grep -qFx "    $$seed" exports-seed/stderr || { \
	        echo "check-exports did not name seed $$seed" >&2; exit 1; }; \
	done
check-ascii:
	$(SHELL) $(top_srcdir)/build-aux/check-ascii.sh $(top_srcdir)
# The tree passes, and a seeded SEEK_DATA outside compat/host.c fails.
check-seek-holes:
	$(SHELL) $(top_srcdir)/build-aux/check-seek-holes.sh $(top_srcdir)
	rm -rf seek-holes-seed && mkdir -p seek-holes-seed/lib && \
	    echo 'off_t data = SEEK_DATA;' > seek-holes-seed/lib/seed.c && \
	    if $(SHELL) $(top_srcdir)/build-aux/check-seek-holes.sh \
	    seek-holes-seed 2>/dev/null; then rm -rf seek-holes-seed; \
	    echo "check-seek-holes missed a seeded SEEK_DATA" >&2; exit 1; fi; \
	    rm -rf seek-holes-seed
# Only fsimg_host_fstat, in compat/host.c, calls fstat(2); compat/host.h
# says why. A grep failure, such as a glob that matches nothing, fails too.
check-fstat:
	@grep -n -E '(^|[^A-Za-z0-9_])fstat(64)?[[:space:]]*\(' \
	    $(top_srcdir)/lib/*/*.[ch] $(top_srcdir)/lib/formats/*/*.[ch] \
	    $(top_srcdir)/cmd/fsimg/*.[ch] $(top_srcdir)/compat/*.[ch] \
	    >check-fstat.out; test $$? -le 1 || { rm -f check-fstat.out; exit 1; }
	@if grep -v -E '/compat/host\.[ch]:' check-fstat.out; then \
		echo "call fsimg_host_fstat, not fstat (compat/host.h)" >&2; \
		rm -f check-fstat.out; exit 1; \
	fi; rm -f check-fstat.out
check-asan:
	+@$(am__make_dryrun) || \
	    $(SANITIZE_ENV) $(SHELL) $(top_srcdir)/build-aux/sanitize.sh asan
check-ubsan:
	+@$(am__make_dryrun) || \
	    $(SANITIZE_ENV) $(SHELL) $(top_srcdir)/build-aux/sanitize.sh ubsan
check-lsan:
	+@$(am__make_dryrun) || \
	    $(SANITIZE_ENV) $(SHELL) $(top_srcdir)/build-aux/sanitize.sh lsan
check-msan:
	+@$(am__make_dryrun) || \
	    $(SANITIZE_ENV) $(SHELL) $(top_srcdir)/build-aux/sanitize.sh msan
clean-local:
	-rm -rf sanitizer-asan sanitizer-ubsan sanitizer-lsan sanitizer-msan \
	    sanitizer-fuzz test/spec-results test/spec-cache seek-holes-seed exports-seed
# Fuzz corpora persist across clean so later runs reuse their mutations.
distclean-local:
	-rm -rf fuzz-corpus exfat-fuzz-corpus qnx6-fuzz-corpus erofs-fuzz-corpus qnx4-fuzz-corpus \
	    ufs-fuzz-corpus littlefs-fuzz-corpus \
	    hfsplus-fuzz-corpus apfs-fuzz-corpus protocol-fuzz-corpus image-fuzz-corpus container-fuzz-corpus \
	    plist-fuzz-corpus gzip-fuzz-corpus zstd-fuzz-corpus xz-fuzz-corpus mtree-fuzz-corpus \
	    codec-fuzz-corpus bzip2-fuzz-corpus ifs-fuzz-corpus iso9660-fuzz-corpus \
	    iso9660-susp-fuzz-corpus
check-security: test-sandbox test-publish
	./test-publish
	./test-sandbox; result=$$?; test $$result = 0 -o $$result = 77

# Independent ISO, EROFS and APFS specification layouts, models, rules and witnesses.
EXTRA_DIST += \
	docs/iso9660-spec-coverage.md \
	test/spec/lib/fsimg_spec/apfs.rb \
	test/spec/lib/fsimg_spec/apfs/btree.rb \
	test/spec/lib/fsimg_spec/apfs/checkpoint.rb \
	test/spec/lib/fsimg_spec/apfs/layout.rb \
	test/spec/lib/fsimg_spec/apfs/model.rb \
	test/spec/lib/fsimg_spec/apfs/oracles.rb \
	test/spec/lib/fsimg_spec/apfs/record_rules.rb \
	test/spec/lib/fsimg_spec/apfs/records.rb \
	test/spec/lib/fsimg_spec/apfs/rules.rb \
	test/spec/lib/fsimg_spec/apfs/space.rb \
	test/spec/lib/fsimg_spec/apfs/volume.rb \
	test/spec/lib/fsimg_spec/apfs/volume_rules.rb \
	test/spec/lib/fsimg_spec/apfs/volume_witnesses.rb \
	test/spec/lib/fsimg_spec/apfs/witnesses.rb \
	test/spec/lib/fsimg_spec/erofs.rb \
	test/spec/lib/fsimg_spec/erofs/builder.rb \
	test/spec/lib/fsimg_spec/erofs/cases.rb \
	test/spec/lib/fsimg_spec/erofs/layout.rb \
	test/spec/lib/fsimg_spec/erofs/model.rb \
	test/spec/lib/fsimg_spec/erofs/rules.rb \
	test/spec/lib/fsimg_spec/erofs/suite.rb \
	test/spec/lib/fsimg_spec/erofs/witnesses.rb \
	test/spec/lib/fsimg_spec/ufs.rb \
	test/spec/lib/fsimg_spec/ufs/builder.rb \
	test/spec/lib/fsimg_spec/ufs/cases.rb \
	test/spec/lib/fsimg_spec/ufs/layout.rb \
	test/spec/lib/fsimg_spec/ufs/model.rb \
	test/spec/lib/fsimg_spec/ufs/rules.rb \
	test/spec/lib/fsimg_spec/ufs/suite.rb \
	test/spec/lib/fsimg_spec/ufs/witnesses.rb \
	test/spec/lib/fsimg_spec/iso9660.rb \
	test/spec/lib/fsimg_spec/iso9660/builder.rb \
	test/spec/lib/fsimg_spec/iso9660/cases.rb \
	test/spec/lib/fsimg_spec/iso9660/catalog.rb \
	test/spec/lib/fsimg_spec/iso9660/layout.rb \
	test/spec/lib/fsimg_spec/iso9660/model.rb \
	test/spec/lib/fsimg_spec/iso9660/names.rb \
	test/spec/lib/fsimg_spec/iso9660/oracles.rb \
	test/spec/lib/fsimg_spec/iso9660/profiles.rb \
	test/spec/lib/fsimg_spec/iso9660/rock_ridge.rb \
	test/spec/lib/fsimg_spec/iso9660/rules.rb \
	test/spec/lib/fsimg_spec/iso9660/suite.rb \
	test/spec/lib/fsimg_spec/iso9660/witnesses.rb \
	test/spec/suite/core/test_special_sources.rb \
	test/spec/suite/apfs/test_layout.rb \
	test/spec/suite/apfs/test_oracles.rb \
	test/spec/suite/apfs/test_rules.rb \
	test/spec/suite/erofs/test_layout.rb \
	test/spec/suite/erofs/test_model.rb \
	test/spec/suite/erofs/test_rules.rb \
	test/spec/suite/ufs/test_layout.rb \
	test/spec/suite/ufs/test_model.rb \
	test/spec/suite/ufs/test_rules.rb \
	test/spec/suite/iso9660/test_model.rb \
	test/spec/suite/iso9660/test_oracles.rb \
	test/spec/suite/iso9660/test_rules.rb

EXTRA_DIST += test/hfsplus-integration.sh test/hfsplus-integration.rb

EXTRA_DIST += test/hfsplus-capture-test.rb test/hfsplus-qualify-test.rb
EXTRA_DIST += tools/apfs/capture.rb test/apfs-capture-test.rb
EXTRA_DIST += tools/apfs/qualify.rb test/apfs-qualify-test.rb
EXTRA_DIST += test/apfs-integration.sh.in test/apfs-integration.rb test/apfs-integration-test.rb \
	test/apfs-native/listing_test.rb test/apfs-native/content_test.rb
EXTRA_DIST += tools/apfs/outputs.rb test/apfs-outputs-test.rb test/apfs-tools.sh \
	tools/apfs/apfsck-linux.sh
EXTRA_DIST += test/erofsdump-test.rb test/erofsdump.sh test/erofs-integration.sh.in \
	test/erofs-integration.rb
EXTRA_DIST += test/hfsplus-integration-test.rb
EXTRA_DIST += test/apfsdump-test.rb test/apfsdump.sh
EXTRA_DIST += test/ufsinspect-test.rb test/ufscapture-test.rb test/ufsqualify-test.rb test/ufsinspect.sh
EXTRA_DIST += test/fixtures/apfs/name-hashes.txt

EXTRA_DIST += test/ufs-integration.sh.in test/ufs-integration.rb
EXTRA_DIST += test/littlefs-integration.sh.in test/littlefs-integration.rb

test_littlefs_SOURCES = test/littlefs.c test/littlefs-gen.c test/littlefs-gen.h test/littlefs-test.h test/test.h
test_littlefs_LDADD = libfsimg-core.la

test_littlefs_verify_SOURCES = test/littlefs-verify.c test/littlefs-gen.c test/littlefs-gen.h test/littlefs-test.h test/test.h
test_littlefs_verify_LDADD = libfsimg-core.la

test_littlefs_faults_SOURCES = test/littlefs-faults.c test/littlefs-gen.c test/littlefs-gen.h test/littlefs-test.h test/test.h
test_littlefs_faults_LDADD = libfsimg-core.la
