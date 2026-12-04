/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include "format.h"
#include "ufs.h"
#include "write-ufs.h"

/* Fragments of 512 to 65536 bytes, every power of two. */
#define	UFS_FRAG_SIZES		(((1u << 17) - 1) & ~((1u << 9) - 1))

/* A name of 255 bytes has at most 255 UTF-16 units. */
#define	UFS_NAME_MAX		255u
#define	UFS_LABEL_MAX		31u

/*
 * The largest volumes and files: fs_size is 64-bit on UFS2 and the old
 * 32-bit fragment count on UFS1, at fragments of 65536 bytes; a UFS1 file
 * is held to 0x40000000 blocks of 65536 bytes less one byte, and a UFS2
 * file to a size below 2^63.
 */
#define	UFS2_SIZE_MAX		UINT64_C(0x7fffffffffffffff)
#define	UFS1_VOLUME_MAX		(UINT64_C(0x7fffffff) << 16)
#define	UFS1_FILE_MAX		((UINT64_C(0x40000000) << 16) - 1)

#define	UFS_KINDS	(FSIMG_ENTRY_FILE | FSIMG_ENTRY_DIRECTORY |	\
	    FSIMG_ENTRY_SYMLINK | FSIMG_ENTRY_FIFO |			\
	    FSIMG_ENTRY_CHAR_DEVICE | FSIMG_ENTRY_BLOCK_DEVICE |	\
	    FSIMG_ENTRY_SOCKET)
#define	UFS_METADATA	(FSIMG_META_MODIFIED | FSIMG_META_ACCESSED |	\
	    FSIMG_META_CHANGED | FSIMG_META_OWNER | FSIMG_META_MODE)

static fsimg_status_t ufs_probe(const unsigned char *, size_t, uint64_t,
    const fsimg_format_variant_t **, fsimg_error_t *);

/*
 * The two public names, read only, which one descriptor serves: the
 * superblock's magic selects the version. Each id is the ufs_version_t it
 * names, which open compares with the candidate's. UFS2 adds the birth
 * time.
 */
static const fsimg_format_variant_t ufs_variants[] = {
	{
		.info = {
			.name = "ufs1",
			.profile = "UFS1",
			.entry_kinds = UFS_KINDS,
			.metadata_fields = UFS_METADATA,
			.sector_size_mask = 1u << 9,
			.allocation_unit_size_mask = UFS_FRAG_SIZES,
			.max_file_bytes = UFS1_FILE_MAX,
			.max_volume_bytes = UFS1_VOLUME_MAX,
			.max_name_utf16_units = UFS_NAME_MAX,
			.max_label_bytes = UFS_LABEL_MAX,
			.max_link_target_bytes = FSIMG_SYMLINK_TARGET_MAX
		},
		.id = UFS_VERSION_1
	},
	{
		.info = {
			.name = "ufs2",
			.profile = "UFS2",
			.entry_kinds = UFS_KINDS,
			.metadata_fields = UFS_METADATA | FSIMG_META_CREATED,
			.sector_size_mask = 1u << 9,
			.allocation_unit_size_mask = UFS_FRAG_SIZES,
			.max_file_bytes = UFS2_SIZE_MAX,
			.max_volume_bytes = UFS2_SIZE_MAX,
			.max_name_utf16_units = UFS_NAME_MAX,
			.max_label_bytes = UFS_LABEL_MAX,
			.max_link_target_bytes = FSIMG_SYMLINK_TARGET_MAX
		},
		.id = UFS_VERSION_2
	}
};

const fsimg_format_t fsimg_ufs_format = {
	.variants = ufs_variants,
	.variant_count = sizeof(ufs_variants) / sizeof(ufs_variants[0]),
	.probe_bytes = UFS_PROBE_BYTES,
	.probe = ufs_probe,
	.reader = &fsimg_ufs_reader_ops
};

/*
 * The writer's descriptor, outside the registry until the writer is
 * qualified (specs/design-ufs-driver.md, Modules): reachable only by code
 * that names it. Its variants mirror the reader's, so a writer asked for
 * ufs1 reaches validate(), which refuses it. The writer stores files,
 * directories, symbolic links and FIFOs, at any fragment size the settings
 * accept.
 */
#define	UFS_WRITE_KINDS	(FSIMG_ENTRY_FILE | FSIMG_ENTRY_DIRECTORY |	\
	    FSIMG_ENTRY_SYMLINK | FSIMG_ENTRY_FIFO)

static const fsimg_format_variant_t ufs_write_variants[] = {
	{
		.info = {
			.name = "ufs1",
			.profile = "UFS1",
			.entry_kinds = UFS_WRITE_KINDS,
			.metadata_fields = UFS_METADATA,
			.sector_size_mask = 1u << 9,
			.allocation_unit_size_mask = UFS_FRAG_SIZES,
			.write_allocation_unit_size_mask = UFS_FRAG_SIZES,
			.max_file_bytes = UFS1_FILE_MAX,
			.max_volume_bytes = UFS1_VOLUME_MAX,
			.max_name_utf16_units = UFS_NAME_MAX,
			.max_label_bytes = UFS_LABEL_MAX,
			.max_link_target_bytes = FSIMG_SYMLINK_TARGET_MAX,
			.write_settings = FSIMG_SETTING_VOLUME_UUID |
			    FSIMG_SETTING_UFS
		},
		.id = UFS_VERSION_1
	},
	{
		.info = {
			.name = "ufs2",
			.profile = "UFS2",
			.entry_kinds = UFS_WRITE_KINDS,
			.metadata_fields = UFS_METADATA | FSIMG_META_CREATED,
			.sector_size_mask = 1u << 9,
			.allocation_unit_size_mask = UFS_FRAG_SIZES,
			.write_allocation_unit_size_mask = UFS_FRAG_SIZES,
			.max_file_bytes = UFS2_SIZE_MAX,
			.max_volume_bytes = UFS2_SIZE_MAX,
			.max_name_utf16_units = UFS_NAME_MAX,
			.max_label_bytes = UFS_LABEL_MAX,
			.max_link_target_bytes = FSIMG_SYMLINK_TARGET_MAX,
			.write_settings = FSIMG_SETTING_VOLUME_UUID |
			    FSIMG_SETTING_UFS
		},
		.id = UFS_VERSION_2
	}
};
_Static_assert(UFS_WRITE_VARIANT_UFS2 == 1,
    "validate() names ufs2 by its index in ufs_write_variants");

const fsimg_format_t fsimg_ufs_write_format = {
	.variants = ufs_write_variants,
	.variant_count = sizeof(ufs_write_variants) /
	    sizeof(ufs_write_variants[0]),
	.probe_bytes = UFS_PROBE_BYTES,
	.probe = ufs_probe,
	.reader = &fsimg_ufs_reader_ops,
	.writer = &fsimg_ufs_writer_ops
};

/*
 * The identity rule alone: the first standing superblock candidate, at
 * 65536, 8192 or 0, decides. A UFS1 or UFS2 magic is a match naming its
 * variant; a recognized magic fsimg refuses, such as a byte-swapped one,
 * is an unsupported or corrupt claim carrying its refusal; no standing
 * candidate is no claim. Everything else about the superblock is open's
 * validation.
 */
static fsimg_status_t
ufs_probe(const unsigned char *prefix, size_t length,
    uint64_t volume_bytes FSIMG_UNUSED,
    const fsimg_format_variant_t **variant, fsimg_error_t *error)
{
	ufs_candidate_t c;

	*variant = &ufs_variants[1];
	if (prefix == NULL || !ufs_super_candidate(prefix, length, &c))
		return (fsimg_error_set(error, FSIMG_EFORMAT, 0,
		    FSIMG_OP_READER, "no UFS superblock"));
	if (c.status != FSIMG_OK)
		return (ufs_reject(error, c.status, c.refusal));
	if (c.version == UFS_VERSION_1)
		*variant = &ufs_variants[0];
	return (FSIMG_OK);
}
