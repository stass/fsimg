/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "fsimg.h"
#include "internal.h"
#include "layer.h"
#include "settings.h"
#include "test.h"

/*
 * The settings catalogue against independently written expectations: the
 * public records' members, masks and capability keys spelled out here
 * rather than derived from the rows under test, and the library's typed
 * default, presence and applicability rules exercised through the same
 * checks the entry points run.
 */

/* One public member the catalogue must bind, by offset and size; align
 * is its declared type's alignment where a list uses it, else 1.
 */
typedef struct member {
	const char	*name;
	size_t		 offset;
	size_t		 size;
	size_t		 align;
} member_t;

#define LAYER_MEMBER(m)	{ #m, offsetof(fsimg_layer_options_t, m),	\
	sizeof(((fsimg_layer_options_t *)NULL)->m), 1 }
/* A write options member and its type as fsimg.h declares it. */
#define WRITE_MEMBER(m, type)	{ #m, offsetof(fsimg_write_options_t, m),	\
	sizeof(((fsimg_write_options_t *)NULL)->m), _Alignof(type) }
#define INPUT_MEMBER(m)	{ #m, offsetof(fsimg_layer_inputs_t, m),	\
	sizeof(((fsimg_layer_inputs_t *)NULL)->m), 1 }

/* Every member of fsimg_layer_options_t but its reserved words. */
static const member_t layer_members[] = {
	LAYER_MEMBER(gpt_sector_bytes), LAYER_MEMBER(gpt_disk_bytes),
	LAYER_MEMBER(mbr_disk_bytes), LAYER_MEMBER(gpt_type),
	LAYER_MEMBER(gpt_name), LAYER_MEMBER(mbr_type),
	LAYER_MEMBER(gpt_disk_guid), LAYER_MEMBER(gpt_guid),
	LAYER_MEMBER(mbr_id), LAYER_MEMBER(mbr_id_set),
	LAYER_MEMBER(mbr_active), LAYER_MEMBER(dmg_compress),
	LAYER_MEMBER(dmg_level), LAYER_MEMBER(dmg_chunk_bytes),
	LAYER_MEMBER(dmg_uuid), LAYER_MEMBER(vhd_align_bytes),
	LAYER_MEMBER(vhd_uuid), LAYER_MEMBER(simg_block_bytes),
	LAYER_MEMBER(simg_crc), LAYER_MEMBER(gzip_level),
	LAYER_MEMBER(ifsboot_compress), LAYER_MEMBER(ifsboot_machine),
	LAYER_MEMBER(ifsboot_startup_vaddr), LAYER_MEMBER(ifsboot_paddr_bias),
	LAYER_MEMBER(ifsboot_image_paddr), LAYER_MEMBER(ifsboot_ram_paddr),
	LAYER_MEMBER(ifsboot_imagefs_paddr), LAYER_MEMBER(ifsboot_virtual),
	LAYER_MEMBER(ifsboot_machine_set), LAYER_MEMBER(ifsboot_virtual_set),
	LAYER_MEMBER(ifsboot_startup_vaddr_set),
	LAYER_MEMBER(ifsboot_paddr_bias_set),
	LAYER_MEMBER(ifsboot_image_paddr_set),
	LAYER_MEMBER(ifsboot_ram_paddr_set),
	LAYER_MEMBER(ifsboot_imagefs_paddr_set),
	LAYER_MEMBER(xz_level), LAYER_MEMBER(xz_check), LAYER_MEMBER(zstd_level)
};

/* The filesystem settings of fsimg_write_options_t. */
static const member_t write_members[] = {
	WRITE_MEMBER(sector_bytes, uint32_t),
	WRITE_MEMBER(allocation_unit_bytes, uint32_t),
	WRITE_MEMBER(byte_order, fsimg_byte_order_t),
	WRITE_MEMBER(case_sensitive, bool),
	WRITE_MEMBER(volume_uuid, unsigned char),
	WRITE_MEMBER(inode_capacity, uint32_t),
	WRITE_MEMBER(reserve_percent, uint32_t),
	WRITE_MEMBER(mountpoint, const char *),
	WRITE_MEMBER(fat_root_entries, uint32_t),
	WRITE_MEMBER(iso_level, uint32_t),
	WRITE_MEMBER(boot_load_sectors, uint32_t),
	WRITE_MEMBER(boot_bios, const char *),
	WRITE_MEMBER(boot_efi, const char *),
	WRITE_MEMBER(placements, const fsimg_placement_t *),
	WRITE_MEMBER(placement_count, uint32_t),
	WRITE_MEMBER(iso_volume_set, const char *),
	WRITE_MEMBER(iso_publisher, const char *),
	WRITE_MEMBER(iso_preparer, const char *),
	WRITE_MEMBER(iso_application, const char *),
	WRITE_MEMBER(iso_copyright, const char *),
	WRITE_MEMBER(iso_abstract, const char *),
	WRITE_MEMBER(iso_biblio, const char *),
	WRITE_MEMBER(iso_created, int64_t),
	WRITE_MEMBER(iso_modified, int64_t),
	WRITE_MEMBER(iso_expires, int64_t),
	WRITE_MEMBER(iso_effective, int64_t),
	WRITE_MEMBER(iso_created_set, bool),
	WRITE_MEMBER(iso_modified_set, bool),
	WRITE_MEMBER(iso_expires_set, bool),
	WRITE_MEMBER(iso_effective_set, bool),
	WRITE_MEMBER(erofs_compression, fsimg_erofs_compression_t),
	WRITE_MEMBER(erofs_addressing, uint32_t),
	WRITE_MEMBER(erofs_metabox, fsimg_erofs_metabox_t),
	WRITE_MEMBER(ufs_block_bytes, uint32_t),
	WRITE_MEMBER(ufs_bytes_per_inode, uint32_t),
	WRITE_MEMBER(littlefs_inline_bytes, uint32_t),
	WRITE_MEMBER(littlefs_minor_version, uint32_t),
	WRITE_MEMBER(littlefs_fill_byte, uint64_t)
};

static const member_t read_members[] = {
	{ "iso_view", offsetof(fsimg_read_options_t, iso_view),
	    sizeof(fsimg_iso_view_t), _Alignof(fsimg_iso_view_t) },
	{ "volume_index", offsetof(fsimg_read_options_t, volume_index),
	    sizeof(uint32_t), _Alignof(uint32_t) },
	{ "volume_index_set", offsetof(fsimg_read_options_t, volume_index_set),
	    sizeof(bool), _Alignof(bool) },
	{ "snapshot", offsetof(fsimg_read_options_t, snapshot),
	    sizeof(const char *), _Alignof(const char *) }
};

static const member_t input_members[] = {
	INPUT_MEMBER(ifsboot_startup), INPUT_MEMBER(ifsboot_prefix)
};

/* What each registered layer advertises, in presentation order. */
static const struct {
	const char	*layer;
	const char	*keys;
} advertised[] = {
	{ "gpt", "sector,disk,type,name,disk-guid,guid" },
	{ "mbr", "disk,type,active,id" },
	{ "apm", "" },
	{ "dmg", "compress,level,chunk,uuid" },
	{ "vhd", "align,uuid" },
	{ "simg", "block,crc" },
	{ "ifsboot", "startup,prefix,machine,virtual,startup_vaddr,paddr_bias,"
	    "image_paddr,ram_paddr,imagefs_paddr,compress" },
	{ "hbcifs", "" },
	{ "gzip", "level" },
	{ "zstd", "level" },
	{ "xz", "level,check" }
};

static void test_slices(void);
static void mark_member(unsigned char *, size_t, size_t, size_t);
static void test_member_bindings(void);
static void check_members(const unsigned char *, size_t, const member_t *,
    size_t, const char *);
static void test_masks_and_files(void);
static void test_rows(void);
static void test_capability_keys(void);
static void test_defaults(void);
static void test_default_distinctions(void);
static void test_structure(void);
static void test_presence(void);
static void test_store(void);
static void test_write_applicability(void);
static void format_info(const char *, fsimg_format_info_t *);
static void test_layer_applicability(void);
static fsimg_status_t check_layers(const char *, const char *,
    const fsimg_layer_options_t *, const fsimg_layer_inputs_t *, bool,
    fsimg_error_t *);
static void test_file_settings(void);
static void test_bool_bytes(void);
static void test_write_member_coverage(void);

/* Every slice belongs to the one layer naming it, keys are unique, and a
 * layer's file settings come first.
 */
static void
test_slices(void)
{
	const fsimg_setting_slice_t *slice;
	const fsimg_setting_t *row;
	const fsimg_layer_t *layer;
	bool scalars;

	slice = &fsimg_filesystem_settings;
	for (size_t i = 0; i < slice->count; i++) {
		row = &slice->rows[i];
		CHECK(row->owner == NULL);
		CHECK(row->record != FSIMG_RECORD_INPUTS);
		CHECK(fsimg_setting_find(slice, row->key, strlen(row->key)) ==
		    row);
	}
	for (size_t i = 0; (layer = fsimg_layer_at(i)) != NULL; i++) {
		slice = layer->settings;
		if (slice == NULL)
			continue;
		CHECK(slice->count != 0);
		scalars = false;
		for (size_t j = 0; j < slice->count; j++) {
			row = &slice->rows[j];
			CHECK(row->owner != NULL &&
			    strcmp(row->owner, layer->name) == 0);
			CHECK(fsimg_setting_find(slice, row->key,
			    strlen(row->key)) == row);
			if (row->record != FSIMG_RECORD_INPUTS)
				scalars = true;
			else
				CHECK(!scalars);
		}
		/* No other layer references the same slice. */
		for (size_t k = i + 1; fsimg_layer_at(k) != NULL; k++)
			CHECK(fsimg_layer_at(k)->settings != slice);
	}
	CHECK(fsimg_layer_find("gpt")->settings == &fsimg_gpt_settings);
	CHECK(fsimg_layer_find("mbr")->settings == &fsimg_mbr_settings);
	CHECK(fsimg_layer_find("dmg")->settings == &fsimg_dmg_settings);
	CHECK(fsimg_layer_find("vhd")->settings == &fsimg_vhd_settings);
	CHECK(fsimg_layer_find("simg")->settings == &fsimg_simg_settings);
	CHECK(fsimg_layer_find("ifsboot")->settings == &fsimg_ifsboot_settings);
	CHECK(fsimg_layer_find("gzip")->settings == &fsimg_gzip_settings);
	CHECK(fsimg_layer_find("hbcifs")->settings == NULL);
}

/* Mark size bytes at offset, refusing a byte already marked. */
static void
mark_member(unsigned char *coverage, size_t capacity, size_t offset,
    size_t size)
{
	CHECK(offset <= capacity && size <= capacity - offset);
	for (size_t i = offset; i < offset + size; i++) {
		CHECK(coverage[i] == 0);
		coverage[i] = 1;
	}
}

/*
 * Rows bind disjoint members, a presence flag counting as its own member,
 * and together they cover exactly the members listed above: every layer
 * member but the reserved words, the filesystem settings of the write
 * options and both file settings.
 */
static void
test_member_bindings(void)
{
	unsigned char layers[sizeof(fsimg_layer_options_t)];
	unsigned char write[sizeof(fsimg_write_options_t)];
	unsigned char inputs[sizeof(fsimg_layer_inputs_t)];
	unsigned char read[sizeof(fsimg_read_options_t)];
	const fsimg_setting_slice_t *slices[16];
	const fsimg_setting_t *row;
	const fsimg_layer_t *layer;
	unsigned char *coverage;
	size_t count, capacity;

	bzero(layers, sizeof(layers));
	bzero(write, sizeof(write));
	bzero(inputs, sizeof(inputs));
	bzero(read, sizeof(read));
	count = 0;
	slices[count++] = &fsimg_filesystem_settings;
	for (size_t i = 0; (layer = fsimg_layer_at(i)) != NULL; i++) {
		if (layer->settings != NULL)
			slices[count++] = layer->settings;
	}
	for (size_t i = 0; i < count; i++) {
		for (size_t j = 0; j < slices[i]->count; j++) {
			row = &slices[i]->rows[j];
			switch (row->record) {
			case FSIMG_RECORD_LAYERS:
				coverage = layers;
				capacity = sizeof(layers);
				break;
			case FSIMG_RECORD_WRITE:
				coverage = write;
				capacity = sizeof(write);
				break;
			case FSIMG_RECORD_READ:
				coverage = read;
				capacity = sizeof(read);
				break;
			case FSIMG_RECORD_INPUTS:
				coverage = inputs;
				capacity = sizeof(inputs);
				break;
			default:
				CHECK(row->kind == FSIMG_KIND_NONE &&
				    row->presence == FSIMG_NO_PRESENCE);
				continue;
			}
			mark_member(coverage, capacity, row->offset, row->size);
			if (row->kind == FSIMG_KIND_PLACEMENTS)
				mark_member(coverage, capacity, row->count_offset,
				    sizeof(uint32_t));
			if (row->presence != FSIMG_NO_PRESENCE) {
				CHECK(row->record == FSIMG_RECORD_LAYERS ||
				    row->record == FSIMG_RECORD_WRITE ||
				    row->record == FSIMG_RECORD_READ);
				mark_member(coverage, capacity, row->presence,
				    sizeof(bool));
			}
		}
	}
	check_members(layers, sizeof(layers), layer_members,
	    sizeof(layer_members) / sizeof(layer_members[0]), "layer");
	check_members(write, sizeof(write), write_members,
	    sizeof(write_members) / sizeof(write_members[0]), "write");
	check_members(read, sizeof(read), read_members,
	    sizeof(read_members) / sizeof(read_members[0]), "read");
	check_members(inputs, sizeof(inputs), input_members,
	    sizeof(input_members) / sizeof(input_members[0]), "inputs");
}

/* Each listed member wholly covered, and nothing covered outside them. */
static void
check_members(const unsigned char *coverage, size_t capacity,
    const member_t *members, size_t count, const char *record)
{
	unsigned char expected[sizeof(fsimg_write_options_t) +
	    sizeof(fsimg_layer_options_t)];

	CHECK(capacity <= sizeof(expected));
	bzero(expected, sizeof(expected));
	for (size_t i = 0; i < count; i++)
		memset(expected + members[i].offset, 1, members[i].size);
	for (size_t i = 0; i < capacity; i++) {
		if (coverage[i] != expected[i])
			fprintf(stderr, "%s byte %zu: catalogue %u, members %u\n",
			    record, i, coverage[i], expected[i]);
		CHECK(coverage[i] == expected[i]);
	}
}

/* Each single-setting support bit names exactly one filesystem row, and
 * each file setting identity exactly one row of the expected key.
 */
static void
test_masks_and_files(void)
{
	static const uint32_t bits[] = { FSIMG_SETTING_BYTE_ORDER,
	    FSIMG_SETTING_VOLUME_UUID, FSIMG_SETTING_INODE_CAPACITY,
	    FSIMG_SETTING_RESERVE, FSIMG_SETTING_MOUNTPOINT, FSIMG_SETTING_ROOT_ENTRIES,
	    FSIMG_SETTING_ISO_LEVEL, FSIMG_SETTING_ISO_VIEW, FSIMG_SETTING_PLACEMENT,
	    FSIMG_SETTING_VOLUME_INDEX, FSIMG_SETTING_SNAPSHOT,
	    FSIMG_SETTING_CASE_SENSITIVE };
	static const char *const bit_keys[] = { "endian", "uuid", "inodes",
	    "reserve", "mountpoint", "root", "level", "view", "place", "volume",
	    "snapshot", "case" };
	static const char *const file_keys[FSIMG_FILE_SETTINGS] = {
		[FSIMG_FILE_IFSBOOT_STARTUP] = "ifsboot:startup",
		[FSIMG_FILE_IFSBOOT_PREFIX] = "ifsboot:prefix"
	};
	const fsimg_setting_slice_t *slice = &fsimg_filesystem_settings;
	const fsimg_setting_t *row;
	fsimg_format_info_t info;
	size_t cursor;
	uint32_t covered;
	unsigned found;
	char key[32];

	for (size_t b = 0; b < sizeof(bits) / sizeof(bits[0]); b++) {
		found = 0;
		for (size_t i = 0; i < slice->count; i++) {
			if (slice->rows[i].support != bits[b])
				continue;
			found++;
			CHECK(strcmp(slice->rows[i].key, bit_keys[b]) == 0);
		}
		CHECK(found == 1);
	}
	for (size_t i = 0; i < slice->count; i++) {
		row = &slice->rows[i];
		CHECK(row->support == 0 || (row->support & (row->support - 1)) == 0);
	}
	found = 0;
	for (size_t i = 0; i < slice->count; i++) {
		if (slice->rows[i].support != FSIMG_SETTING_ELTORITO)
			continue;
		CHECK(strcmp(slice->rows[i].key, "boot") == 0 ||
		    strcmp(slice->rows[i].key, "efiboot") == 0 ||
		    strcmp(slice->rows[i].key, "bootload") == 0);
		found++;
	}
	CHECK(found == 3);
	found = 0;
	for (size_t i = 0; i < slice->count; i++) {
		if (slice->rows[i].support != FSIMG_SETTING_EROFS)
			continue;
		CHECK(strcmp(slice->rows[i].key, "compression") == 0 ||
		    strcmp(slice->rows[i].key, "addressing") == 0 ||
		    strcmp(slice->rows[i].key, "metabox") == 0);
		found++;
	}
	CHECK(found == 3);
	found = 0;
	for (size_t i = 0; i < slice->count; i++) {
		if (slice->rows[i].support != FSIMG_SETTING_UFS)
			continue;
		CHECK(strcmp(slice->rows[i].key, "block") == 0 ||
		    strcmp(slice->rows[i].key, "density") == 0);
		found++;
	}
	CHECK(found == 2);
	/* Every bit a registered format declares has its row. */
	covered = 0;
	for (size_t i = 0; i < slice->count; i++)
		covered |= slice->rows[i].support;
	cursor = 0;
	while (fsimg_format_next(&cursor, &info, NULL) == FSIMG_OK) {
		CHECK((info.write_settings & ~covered) == 0);
		CHECK((info.read_settings & ~covered) == 0);
	}
	for (unsigned f = 0; f < FSIMG_FILE_SETTINGS; f++) {
		fsimg_file_setting_name(f, key, sizeof(key));
		CHECK(strcmp(key, file_keys[f]) == 0);
	}
	found = 0;
	for (size_t i = 0; i < fsimg_ifsboot_settings.count; i++) {
		if (fsimg_ifsboot_settings.rows[i].record == FSIMG_RECORD_INPUTS)
			found++;
	}
	CHECK(found == FSIMG_FILE_SETTINGS);
}

/* Each row's own facts agree: choices, ranges, kinds and syntax. */
static void
test_rows(void)
{
	const fsimg_setting_slice_t *slices[16];
	const fsimg_setting_choice_t *choice, *other;
	const fsimg_setting_t *row;
	const fsimg_layer_t *layer;
	size_t count;

	count = 0;
	slices[count++] = &fsimg_filesystem_settings;
	for (size_t i = 0; (layer = fsimg_layer_at(i)) != NULL; i++) {
		if (layer->settings != NULL)
			slices[count++] = layer->settings;
	}
	for (size_t i = 0; i < count; i++) {
		for (size_t j = 0; j < slices[i]->count; j++) {
			row = &slices[i]->rows[j];
			CHECK((row->scope & (FSIMG_SCOPE_READ |
			    FSIMG_SCOPE_WRITE)) != 0);
			/* Error paths render keys into 32-byte buffers. */
			CHECK((row->owner == NULL ? 0 : strlen(row->owner) + 1) +
			    strlen(row->key) < 32);
			/* Texts compare by emptiness, so their default is empty. */
			CHECK(row->kind != FSIMG_KIND_TEXT ||
			    row->initial.text == NULL ||
			    row->initial.text[0] == '\0');
			switch (row->syntax) {
			case FSIMG_SYNTAX_BYTES:
			case FSIMG_SYNTAX_COUNT:
				CHECK(row->kind == FSIMG_KIND_U32 ||
				    row->kind == FSIMG_KIND_U64);
				CHECK(row->max != 0 && (row->kind ==
				    FSIMG_KIND_U64 || row->max <= UINT32_MAX));
				break;
			case FSIMG_SYNTAX_SECONDS:
				CHECK(row->kind == FSIMG_KIND_I64 &&
				    row->presence != FSIMG_NO_PRESENCE);
				break;
			case FSIMG_SYNTAX_HEX32:
				CHECK(row->kind == FSIMG_KIND_U32);
				break;
			case FSIMG_SYNTAX_BOOL:
				CHECK(row->kind == FSIMG_KIND_BOOL);
				break;
			case FSIMG_SYNTAX_CHOICE:
				CHECK(row->choices != NULL &&
				    row->choices[0].spelling != NULL);
				/* An enum's default is one of its values. */
				CHECK(row->kind == FSIMG_KIND_NONE ||
				    fsimg_setting_choice_of(row,
				    &row->initial) != NULL);
				break;
			case FSIMG_SYNTAX_UUID:
				CHECK(row->kind == FSIMG_KIND_ID16);
				break;
			case FSIMG_SYNTAX_TEXT:
				CHECK(row->kind == FSIMG_KIND_TEXT ||
				    (row->kind == FSIMG_KIND_TEXT_POINTER &&
				    row->text_bytes != 0));
				break;
			case FSIMG_SYNTAX_PLACEMENT:
				CHECK(row->kind == FSIMG_KIND_PLACEMENTS);
				CHECK(row->capacity == FSIMG_PLACEMENT_MAX);
				break;
			case FSIMG_SYNTAX_PATH:
				CHECK(row->kind == FSIMG_KIND_IO &&
				    row->record == FSIMG_RECORD_INPUTS);
				break;
			}
			for (choice = row->choices; choice != NULL &&
			    choice->spelling != NULL; choice++) {
				for (other = choice + 1; other->spelling != NULL;
				    other++)
					CHECK(strcmp(choice->spelling,
					    other->spelling) != 0);
			}
		}
	}
}

/* The capability records list the keys written above, untruncated. */
static void
test_capability_keys(void)
{
	fsimg_layer_info_t info;
	size_t cursor, index;

	cursor = 0;
	index = 0;
	while (fsimg_layer_next(&cursor, &info, NULL) == FSIMG_OK) {
		CHECK(index < sizeof(advertised) / sizeof(advertised[0]));
		CHECK(strcmp(info.name, advertised[index].layer) == 0);
		if (strcmp(info.settings, advertised[index].keys) != 0)
			fprintf(stderr, "%s: \"%s\"\n", info.name, info.settings);
		CHECK(strcmp(info.settings, advertised[index].keys) == 0);
		CHECK(strlen(advertised[index].keys) < sizeof(info.settings));
		index++;
	}
	CHECK(index == sizeof(advertised) / sizeof(advertised[0]));
}

/* The initializers store the documented defaults, which the default tests
 * then report as absent.
 */
static void
test_defaults(void)
{
	static const unsigned char nil[16];
	fsimg_write_options_t write;
	fsimg_layer_options_t layers;
	fsimg_layer_inputs_t inputs;
	fsimg_setting_records_t records;
	const fsimg_layer_t *layer;

	fsimg_write_options_init(&write);
	CHECK(write.placement_count == 0 && write.placements == NULL);
	CHECK(write.reserve_percent == 3 &&
	    write.byte_order == FSIMG_BYTE_ORDER_LITTLE &&
	    write.mountpoint == NULL && write.inode_capacity == 0 &&
	    write.sector_bytes == 0 && write.allocation_unit_bytes == 0 &&
	    bcmp(write.volume_uuid, nil, sizeof(nil)) == 0);
	fsimg_layer_options_init(&layers);
	CHECK(layers.dmg_compress == FSIMG_DMG_ZLIB &&
	    layers.ifsboot_compress == FSIMG_IFSBOOT_LZO);
	CHECK(!layers.mbr_id_set && !layers.ifsboot_virtual_set &&
	    !layers.mbr_active && layers.gpt_type[0] == '\0');
	bzero(&inputs, sizeof(inputs));
	inputs.ifsboot_startup = NULL;
	inputs.ifsboot_prefix = NULL;
	records = (fsimg_setting_records_t){ .write = &write,
	    .layers = &layers, .inputs = &inputs };
	for (size_t i = 0; i < fsimg_filesystem_settings.count; i++) {
		CHECK(fsimg_setting_is_default(&fsimg_filesystem_settings.rows[i],
		    &records));
		CHECK(fsimg_setting_check(&fsimg_filesystem_settings.rows[i],
		    &records, NULL) == FSIMG_OK);
	}
	for (size_t i = 0; (layer = fsimg_layer_at(i)) != NULL; i++) {
		for (size_t j = 0; layer->settings != NULL &&
		    j < layer->settings->count; j++) {
			CHECK(fsimg_setting_is_default(&layer->settings->rows[j],
			    &records));
			CHECK(fsimg_setting_check(&layer->settings->rows[j],
			    &records, NULL) == FSIMG_OK);
		}
	}
	/* An absent record holds every default. */
	records = (fsimg_setting_records_t){ 0 };
	CHECK(fsimg_setting_is_default(fsimg_setting_find(
	    &fsimg_filesystem_settings, "reserve", 7), &records));
}

/* Defaults are typed values: 3 for the reserve, NULL (not "") for the
 * mountpoint, sixteen zero bytes for the UUID, an empty text.
 */
static void
test_default_distinctions(void)
{
	const fsimg_setting_slice_t *fs = &fsimg_filesystem_settings;
	const fsimg_setting_t *reserve, *mountpoint, *uuid, *type, *root;
	fsimg_setting_records_t records;
	fsimg_write_options_t write;
	fsimg_layer_options_t layers;

	root = fsimg_setting_find(fs, "root", 4);
	CHECK(root != NULL && root->support == FSIMG_SETTING_ROOT_ENTRIES);
	reserve = fsimg_setting_find(fs, "reserve", 7);
	mountpoint = fsimg_setting_find(fs, "mountpoint", 10);
	uuid = fsimg_setting_find(fs, "uuid", 4);
	type = fsimg_setting_find(&fsimg_gpt_settings, "type", 4);
	CHECK(reserve != NULL && mountpoint != NULL && uuid != NULL &&
	    type != NULL);
	fsimg_write_options_init(&write);
	fsimg_layer_options_init(&layers);
	records = (fsimg_setting_records_t){ .write = &write,
	    .layers = &layers };
	CHECK(write.fat_root_entries == 0);
	CHECK(fsimg_setting_is_default(root, &records));
	write.fat_root_entries = 16;
	CHECK(!fsimg_setting_is_default(root, &records));
	write.fat_root_entries = 0;
	write.reserve_percent = 0;
	CHECK(!fsimg_setting_is_default(reserve, &records));
	write.reserve_percent = 3;
	CHECK(fsimg_setting_is_default(reserve, &records));
	write.mountpoint = "";
	CHECK(!fsimg_setting_is_default(mountpoint, &records));
	write.mountpoint = NULL;
	CHECK(fsimg_setting_is_default(mountpoint, &records));
	write.volume_uuid[7] = 1;
	CHECK(!fsimg_setting_is_default(uuid, &records));
	write.volume_uuid[7] = 0;
	CHECK(fsimg_setting_is_default(uuid, &records));
	layers.gpt_type[0] = 'x';
	CHECK(!fsimg_setting_is_default(type, &records));
}

/* Structural checks: termination within capacity and enum membership,
 * each naming the canonical key.
 */
static void
test_structure(void)
{
	const fsimg_setting_t *type, *compress, *boot;
	fsimg_setting_records_t records;
	fsimg_layer_options_t layers;
	fsimg_write_options_t write;
	fsimg_error_t error;

	type = fsimg_setting_find(&fsimg_gpt_settings, "type", 4);
	compress = fsimg_setting_find(&fsimg_dmg_settings, "compress", 8);
	boot = fsimg_setting_find(&fsimg_ifsboot_settings, "compress", 8);
	fsimg_layer_options_init(&layers);
	records = (fsimg_setting_records_t){ .layers = &layers };
	memset(layers.gpt_type, 'e', sizeof(layers.gpt_type));
	CHECK(fsimg_setting_check(type, &records, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "gpt:type") == 0);
	layers.gpt_type[sizeof(layers.gpt_type) - 1] = '\0';
	CHECK(fsimg_setting_check(type, &records, NULL) == FSIMG_OK);
	layers.dmg_compress = (fsimg_dmg_compression_t)2;
	CHECK(fsimg_setting_check(compress, &records, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "dmg:compress") == 0 &&
	    strstr(error.message, "zlib or none") != NULL);
	layers.dmg_compress = FSIMG_DMG_NONE;
	CHECK(fsimg_setting_check(compress, &records, NULL) == FSIMG_OK);
	layers.ifsboot_compress = (fsimg_ifsboot_compression_t)7;
	CHECK(fsimg_setting_check(boot, &records, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "ifsboot:compress") == 0 &&
	    strstr(error.message, "lzo or none") != NULL);
	fsimg_write_options_init(&write);
	write.byte_order = (fsimg_byte_order_t)2;
	CHECK(fsimg_write_settings_check(&write, NULL, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "endian") == 0);
}

/*
 * A presence flag decides: clear, the value must be its inactive default
 * and the setting is absent; set, the setting is supplied even when its
 * value is zero or false.
 */
static void
test_presence(void)
{
	const fsimg_setting_t *id, *machine, *virtual_bit;
	fsimg_setting_records_t records;
	fsimg_layer_options_t layers;
	fsimg_error_t error;

	id = fsimg_setting_find(&fsimg_mbr_settings, "id", 2);
	machine = fsimg_setting_find(&fsimg_ifsboot_settings, "machine", 7);
	virtual_bit = fsimg_setting_find(&fsimg_ifsboot_settings, "virtual", 7);
	fsimg_layer_options_init(&layers);
	records = (fsimg_setting_records_t){ .layers = &layers };

	layers.mbr_id = 7;
	CHECK(fsimg_setting_check(id, &records, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "mbr:id") == 0);
	layers.mbr_id = 0;
	CHECK(fsimg_setting_is_default(id, &records));
	layers.mbr_id_set = true;
	CHECK(!fsimg_setting_is_default(id, &records));
	CHECK(fsimg_setting_check(id, &records, NULL) == FSIMG_OK);

	layers.ifsboot_machine_set = true;
	CHECK(!fsimg_setting_is_default(machine, &records));

	layers.ifsboot_virtual = true;
	CHECK(fsimg_setting_check(virtual_bit, &records, &error) ==
	    FSIMG_EINVAL);
	CHECK(strcmp(error.path, "ifsboot:virtual") == 0);
	layers.ifsboot_virtual = false;
	CHECK(fsimg_setting_is_default(virtual_bit, &records));
	layers.ifsboot_virtual_set = true;
	CHECK(!fsimg_setting_is_default(virtual_bit, &records));
	CHECK(fsimg_setting_check(virtual_bit, &records, NULL) == FSIMG_OK);
}

/* A store commits the value with its flag, and defines a text's tail. */
static void
test_store(void)
{
	const fsimg_setting_t *id, *type, *mountpoint;
	fsimg_setting_records_t records;
	fsimg_setting_targets_t targets;
	fsimg_setting_value_t value;
	fsimg_write_options_t write;
	fsimg_layer_options_t layers;

	id = fsimg_setting_find(&fsimg_mbr_settings, "id", 2);
	type = fsimg_setting_find(&fsimg_gpt_settings, "type", 4);
	mountpoint = fsimg_setting_find(&fsimg_filesystem_settings,
	    "mountpoint", 10);
	fsimg_layer_options_init(&layers);
	fsimg_write_options_init(&write);
	targets = (fsimg_setting_targets_t){ .write = &write,
	    .layers = &layers };
	records = (fsimg_setting_records_t){ .layers = &layers };

	value = (fsimg_setting_value_t){ .u32 = 0 };
	fsimg_setting_store(id, &targets, &value);
	CHECK(layers.mbr_id_set && layers.mbr_id == 0);

	memset(layers.gpt_type, 'x', sizeof(layers.gpt_type));
	value = (fsimg_setting_value_t){ .text = "esp" };
	fsimg_setting_store(type, &targets, &value);
	CHECK(strcmp(layers.gpt_type, "esp") == 0);
	for (size_t i = 3; i < sizeof(layers.gpt_type); i++)
		CHECK(layers.gpt_type[i] == '\0');

	/* A loaded text borrows the field: storing it back, including an
	 * overlapping suffix, preserves the text and initializes the tail.
	 */
	fsimg_setting_load(type, &records, &value);
	fsimg_setting_store(type, &targets, &value);
	CHECK(strcmp(layers.gpt_type, "esp") == 0);
	value.text++;
	fsimg_setting_store(type, &targets, &value);
	CHECK(strcmp(layers.gpt_type, "sp") == 0);
	for (size_t i = 2; i < sizeof(layers.gpt_type); i++)
		CHECK(layers.gpt_type[i] == '\0');

	value = (fsimg_setting_value_t){ .text = "" };
	fsimg_setting_store(mountpoint, &targets, &value);
	CHECK(write.mountpoint == value.text);
}

/* The capability record of a writable format. */
static void
format_info(const char *name, fsimg_format_info_t *out)
{
	size_t cursor;

	cursor = 0;
	while (fsimg_format_next(&cursor, out, NULL) == FSIMG_OK) {
		if (strcmp(out->name, name) == 0)
			return;
	}
	CHECK(!"format registered");
}

/*
 * A format that lacks a setting's support bit accepts only its default:
 * FAT takes reserve=3 and refuses reserve=0, while QNX6 takes either.
 * Geometry has no bit and every writer accepts it. Without a writer every
 * setting must hold its default.
 */
static void
test_write_applicability(void)
{
	fsimg_format_info_t fat, qnx6, ifs;
	fsimg_write_options_t write;
	fsimg_error_t error;

	format_info("fat32", &fat);
	format_info("qnx6", &qnx6);
	format_info("ifs", &ifs);
	fsimg_write_options_init(&write);
	CHECK(fsimg_write_settings_check(&write, &fat, NULL) == FSIMG_OK);
	CHECK(fsimg_write_settings_check(&write, NULL, NULL) == FSIMG_OK);
	write.reserve_percent = 0;
	CHECK(fsimg_write_settings_check(&write, &fat, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "reserve") == 0 &&
	    error.operation == FSIMG_OP_WRITER);
	CHECK(fsimg_write_settings_check(&write, &qnx6, NULL) == FSIMG_OK);
	fsimg_write_options_init(&write);
	write.mountpoint = "";
	CHECK(fsimg_write_settings_check(&write, &fat, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "mountpoint") == 0);
	CHECK(fsimg_write_settings_check(&write, &ifs, NULL) == FSIMG_OK);
	fsimg_write_options_init(&write);
	write.sector_bytes = 512;
	CHECK(fsimg_write_settings_check(&write, &fat, NULL) == FSIMG_OK);
	CHECK(fsimg_write_settings_check(&write, NULL, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "sector") == 0 &&
	    error.operation == FSIMG_OP_IMAGE);
	/* The first failing row in catalogue order is reported. */
	fsimg_write_options_init(&write);
	write.inode_capacity = 10;
	write.byte_order = FSIMG_BYTE_ORDER_BIG;
	CHECK(fsimg_write_settings_check(&write, &fat, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "endian") == 0);
}

static void
test_root_setting_applicability(void)
{
	static const char *const formats[] = {
		"fat12", "fat16", "fat32", "exfat", "qnx4", "qnx6", "ifs"
	};
	fsimg_format_info_t info;
	fsimg_write_options_t write;
	fsimg_error_t error;

	CHECK(FSIMG_SETTING_ROOT_ENTRIES == 0x20u);
	for (size_t f = 0; f < sizeof(formats) / sizeof(formats[0]); f++) {
		format_info(formats[f], &info);
		fsimg_write_options_init(&write);
		CHECK(fsimg_write_settings_check(&write, &info, NULL) == FSIMG_OK);
		write.fat_root_entries = 16;
		if (f < 2) {
			CHECK((info.write_settings & FSIMG_SETTING_ROOT_ENTRIES) != 0);
			CHECK(fsimg_write_settings_check(&write, &info, NULL) == FSIMG_OK);
		} else {
			CHECK((info.write_settings & FSIMG_SETTING_ROOT_ENTRIES) == 0);
			CHECK(fsimg_write_settings_check(&write, &info, &error) == FSIMG_EINVAL);
			CHECK(strcmp(error.path, "root") == 0);
			CHECK(strcmp(error.message, "write setting does not apply to the image format") == 0);
		}
	}
	CHECK(fsimg_write_settings_check(&write, NULL, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "root") == 0);
	CHECK(strcmp(error.message, "filesystem settings must hold their defaults without a filesystem writer") == 0);
}

static fsimg_status_t
check_layers(const char *text, const char *compression,
    const fsimg_layer_options_t *layers, const fsimg_layer_inputs_t *inputs,
    bool writing, fsimg_error_t *error)
{
	fsimg_stack_t stack;

	CHECK(fsimg_stack_parse(text, &stack, NULL) == FSIMG_OK);
	return (fsimg_layer_options_check(&stack, compression == NULL ? NULL :
	    fsimg_layer_find(compression), layers, inputs, writing, error));
}

/*
 * A layer setting away from its default needs its layer selected, and on
 * read a read-side row; a file setting follows the same rules. Compose
 * refuses partition settings.
 */
static void
test_layer_applicability(void)
{
	fsimg_layer_options_t layers;
	fsimg_layer_inputs_t inputs;
	fsimg_error_t error;
	int object;

	fsimg_layer_options_init(&layers);
	snprintf(layers.gpt_type, sizeof(layers.gpt_type), "esp");
	CHECK(check_layers("fat32/gpt", NULL, &layers, NULL, true, NULL) ==
	    FSIMG_OK);
	CHECK(check_layers("fat32/mbr", NULL, &layers, NULL, true, &error) ==
	    FSIMG_EINVAL);
	CHECK(strcmp(error.path, "gpt:type") == 0 &&
	    strstr(error.message, "does not contain") != NULL);
	CHECK(check_layers("fat32/gpt", NULL, &layers, NULL, false, &error) ==
	    FSIMG_EINVAL);
	CHECK(strcmp(error.path, "gpt:type") == 0 &&
	    strstr(error.message, "only to creation") != NULL);
	CHECK(fsimg_layer_options_disk_only(&layers, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "gpt:type") == 0);

	fsimg_layer_options_init(&layers);
	layers.gpt_sector_bytes = 4096;
	layers.gpt_disk_bytes = 1 << 20;
	CHECK(fsimg_layer_options_disk_only(&layers, NULL) == FSIMG_OK);
	layers.gpt_disk_bytes = 0;
	CHECK(check_layers("gpt", NULL, &layers, NULL, false, NULL) ==
	    FSIMG_OK);
	CHECK(check_layers("fat32", NULL, &layers, NULL, false, &error) ==
	    FSIMG_EINVAL);
	CHECK(strcmp(error.path, "gpt:sector") == 0);

	/* A compression's setting needs the operation's compression. */
	fsimg_layer_options_init(&layers);
	layers.gzip_level = 9;
	CHECK(check_layers("fat32", NULL, &layers, NULL, true, &error) ==
	    FSIMG_EINVAL);
	CHECK(strcmp(error.path, "gzip:level") == 0);
	CHECK(check_layers("fat32", "gzip", &layers, NULL, true, NULL) ==
	    FSIMG_OK);

	/* A file setting is present when its object is; its pointer is only
	 * compared with NULL here.
	 */
	fsimg_layer_options_init(&layers);
	bzero(&inputs, sizeof(inputs));
	inputs.ifsboot_prefix = NULL;
	inputs.ifsboot_startup = (fsimg_io_t *)(void *)&object;
	CHECK(check_layers("ifs/ifsboot", NULL, &layers, &inputs, true,
	    NULL) == FSIMG_OK);
	CHECK(check_layers("ifs", NULL, &layers, &inputs, true, &error) ==
	    FSIMG_EINVAL);
	CHECK(strcmp(error.path, "ifsboot:startup") == 0);
	CHECK(check_layers("ifs/ifsboot", NULL, &layers, &inputs, false,
	    &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "ifsboot:startup") == 0);
}

/* File settings are their catalogue rows: stored, loaded and found as
 * sections by key.
 */
static void
test_file_settings(void)
{
	fsimg_layer_inputs_t inputs;
	fsimg_file_setting_t setting;
	int object;

	bzero(&inputs, sizeof(inputs));
	inputs.ifsboot_startup = NULL;
	inputs.ifsboot_prefix = NULL;
	fsimg_file_setting_set(&inputs, FSIMG_FILE_IFSBOOT_PREFIX,
	    (fsimg_io_t *)(void *)&object);
	CHECK(inputs.ifsboot_prefix == (fsimg_io_t *)(void *)&object &&
	    inputs.ifsboot_startup == NULL);
	CHECK(fsimg_file_setting_input(&inputs, FSIMG_FILE_IFSBOOT_PREFIX) ==
	    inputs.ifsboot_prefix);
	CHECK(fsimg_file_setting_input(NULL, FSIMG_FILE_IFSBOOT_PREFIX) ==
	    NULL);
	CHECK(fsimg_layer_section(fsimg_layer_find("ifsboot"), "startup",
	    &setting) && setting == FSIMG_FILE_IFSBOOT_STARTUP);
	CHECK(fsimg_layer_section(fsimg_layer_find("ifsboot"), "prefix",
	    &setting) && setting == FSIMG_FILE_IFSBOOT_PREFIX);
	CHECK(!fsimg_layer_section(fsimg_layer_find("ifsboot"), "machine",
	    &setting));
	CHECK(!fsimg_layer_section(fsimg_layer_find("hbcifs"), "prefix",
	    &setting));
	CHECK(!fsimg_layer_section(NULL, "prefix", &setting));
}

/*
 * Every member of fsimg_write_options_t is one of: a catalogue row (above),
 * a mode field an operation without a filesystem writer passes through,
 * or an ordinary volume field that check_mode in lib/layers/output.c
 * requires at its default. Listed members are disjoint, and an unlisted
 * run of bytes is accepted only as the exact padding that aligns the
 * member after it (or the record's end), so a member added to the public
 * record without being placed in one of these lists, and so in wrap's
 * check, fails here.
 */
static void
test_write_member_coverage(void)
{
	static const member_t passed[] = {
		WRITE_MEMBER(size, size_t), WRITE_MEMBER(version, uint32_t),
		WRITE_MEMBER(flags, uint32_t), WRITE_MEMBER(epoch, int64_t),
		WRITE_MEMBER(layers, const fsimg_layer_options_t *),
		WRITE_MEMBER(inputs, const fsimg_layer_inputs_t *),
		WRITE_MEMBER(compression, char)
	};
	static const member_t checked[] = {
		WRITE_MEMBER(volume_bytes, uint64_t),
		WRITE_MEMBER(min_free_bytes, uint64_t),
		WRITE_MEMBER(label, const char *),
		WRITE_MEMBER(volume_serial, uint32_t),
		WRITE_MEMBER(reserved, uint64_t)
	};
	const member_t *lists[] = { write_members, passed, checked };
	const size_t counts[] = {
		sizeof(write_members) / sizeof(write_members[0]),
		sizeof(passed) / sizeof(passed[0]),
		sizeof(checked) / sizeof(checked[0])
	};
	unsigned char coverage[sizeof(fsimg_write_options_t)];
	size_t start, end, align;

	bzero(coverage, sizeof(coverage));
	for (size_t l = 0; l < sizeof(lists) / sizeof(lists[0]); l++) {
		for (size_t i = 0; i < counts[l]; i++)
			mark_member(coverage, sizeof(coverage), lists[l][i].offset,
			    lists[l][i].size);
	}
	for (start = 0; start < sizeof(coverage); start = end) {
		end = start + 1;
		if (coverage[start] != 0)
			continue;
		while (end < sizeof(coverage) && coverage[end] == 0)
			end++;
		/* The alignment of what follows the run. */
		align = _Alignof(fsimg_write_options_t);
		for (size_t l = 0; l < sizeof(lists) / sizeof(lists[0]); l++) {
			for (size_t i = 0; i < counts[l]; i++) {
				if (lists[l][i].offset == end)
					align = lists[l][i].align;
			}
		}
		if ((start + align - 1) / align * align != end)
			fprintf(stderr, "write options bytes %zu-%zu are unlisted\n",
			    start, end - 1);
		CHECK((start + align - 1) / align * align == end);
	}
}

/*
 * A bool member or presence flag holding a byte other than 0 or 1 is not
 * a bool: it is refused naming its key, never read as false, so a stray
 * setting of an absent layer cannot pass as absent.
 */
static void
test_bool_bytes(void)
{
	static const unsigned char garbage[] = { 2, 0x80, 0xff };
	fsimg_layer_options_t layers;
	fsimg_error_t error;

	for (size_t i = 0; i < sizeof(garbage) / sizeof(garbage[0]); i++) {
		fsimg_layer_options_init(&layers);
		bcopy(&garbage[i], &layers.mbr_id_set, 1);
		CHECK(check_layers("fat32", NULL, &layers, NULL, true, &error) ==
		    FSIMG_EINVAL);
		CHECK(strcmp(error.path, "mbr:id") == 0);
		fsimg_layer_options_init(&layers);
		bcopy(&garbage[i], &layers.ifsboot_virtual_set, 1);
		CHECK(check_layers("ifs/ifsboot", NULL, &layers, NULL, true,
		    &error) == FSIMG_EINVAL);
		CHECK(strcmp(error.path, "ifsboot:virtual") == 0);
		fsimg_layer_options_init(&layers);
		bcopy(&garbage[i], &layers.simg_crc, 1);
		CHECK(check_layers("fat32/simg", NULL, &layers, NULL, true,
		    &error) == FSIMG_EINVAL);
		CHECK(strcmp(error.path, "simg:crc") == 0);
	}
}

/* The ISO rows have independent public storage and lexical contracts. */
static void
test_iso_catalogue_and_defaults(void)
{
	static const struct {
		const char *key;
		fsimg_setting_record_t record;
		fsimg_setting_kind_t kind;
		fsimg_setting_syntax_t syntax;
		unsigned scope;
		uint32_t support;
	} expected[] = {
		{ "view", FSIMG_RECORD_READ, FSIMG_KIND_ISO_VIEW,
		    FSIMG_SYNTAX_CHOICE, FSIMG_SCOPE_READ, FSIMG_SETTING_ISO_VIEW },
		{ "level", FSIMG_RECORD_WRITE, FSIMG_KIND_U32,
		    FSIMG_SYNTAX_COUNT, FSIMG_SCOPE_WRITE, FSIMG_SETTING_ISO_LEVEL },
		{ "boot", FSIMG_RECORD_WRITE, FSIMG_KIND_TEXT_POINTER,
		    FSIMG_SYNTAX_TEXT, FSIMG_SCOPE_WRITE, FSIMG_SETTING_ELTORITO },
		{ "efiboot", FSIMG_RECORD_WRITE, FSIMG_KIND_TEXT_POINTER,
		    FSIMG_SYNTAX_TEXT, FSIMG_SCOPE_WRITE, FSIMG_SETTING_ELTORITO },
		{ "bootload", FSIMG_RECORD_WRITE, FSIMG_KIND_U32,
		    FSIMG_SYNTAX_COUNT, FSIMG_SCOPE_WRITE, FSIMG_SETTING_ELTORITO }
	};
	static const char *const views[] = { "auto", "rockridge", "joliet", "primary" };
	static const fsimg_iso_view_t values[] = { FSIMG_ISO_VIEW_AUTO,
	    FSIMG_ISO_VIEW_ROCKRIDGE, FSIMG_ISO_VIEW_JOLIET, FSIMG_ISO_VIEW_PRIMARY };
	fsimg_read_options_t read;
	fsimg_write_options_t write;
	fsimg_setting_records_t records;
	const fsimg_setting_t *row;

	memset(&read, 0xa5, sizeof(read));
	memset(&write, 0xa5, sizeof(write));
	fsimg_read_options_init(&read);
	fsimg_write_options_init(&write);
	CHECK(read.iso_view == FSIMG_ISO_VIEW_AUTO);
	CHECK(write.iso_level == 0 && write.boot_load_sectors == 0);
	CHECK(write.boot_bios == NULL && write.boot_efi == NULL);
	records = (fsimg_setting_records_t){ .read = &read, .write = &write };
	for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
		row = fsimg_setting_find(&fsimg_filesystem_settings,
		    expected[i].key, strlen(expected[i].key));
		CHECK(row != NULL);
		CHECK(row->record == expected[i].record && row->kind == expected[i].kind);
		CHECK(row->syntax == expected[i].syntax && row->scope == expected[i].scope);
		CHECK(row->support == expected[i].support);
		CHECK(fsimg_setting_is_default(row, &records));
		if (row->kind == FSIMG_KIND_TEXT_POINTER) {
			CHECK(row->initial.text == NULL && row->text_bytes == 1025);
		} else if (row->kind == FSIMG_KIND_U32) {
			CHECK(row->initial.u32 == 0 && row->nonzero);
			if (strcmp(row->key, "bootload") == 0)
				CHECK(row->max == 65535);
			else {
				for (unsigned k = 0; k < 3; k++)
					CHECK(row->choices[k].value.u32 == k + 1);
				CHECK(row->choices[3].spelling == NULL);
			}
		}
	}
	row = fsimg_setting_find(&fsimg_filesystem_settings, "view", 4);
	CHECK(row->initial.iso_view == FSIMG_ISO_VIEW_AUTO);
	for (size_t i = 0; i < 4; i++) {
		CHECK(strcmp(row->choices[i].spelling, views[i]) == 0);
		CHECK(row->choices[i].value.iso_view == values[i]);
	}
	CHECK(row->choices[4].spelling == NULL);
}

/* The EROFS rows default to no compression, the 32-bit addressing
 * default of zero and no metadata box, and accept exactly their choices.
 */
static void
test_erofs_catalogue_and_defaults(void)
{
	static const struct {
		const char *key;
		fsimg_setting_kind_t kind;
		fsimg_setting_syntax_t syntax;
		size_t choices;
	} expected[] = {
		{ "compression", FSIMG_KIND_EROFS_COMPRESSION,
		    FSIMG_SYNTAX_CHOICE, 2 },
		{ "addressing", FSIMG_KIND_U32, FSIMG_SYNTAX_COUNT, 2 },
		{ "metabox", FSIMG_KIND_EROFS_METABOX,
		    FSIMG_SYNTAX_CHOICE, 3 }
	};
	static const char *const compressions[] = { "none", "lz4" };
	static const fsimg_erofs_compression_t compression_values[] = {
		FSIMG_EROFS_COMPRESSION_NONE, FSIMG_EROFS_COMPRESSION_LZ4 };
	static const char *const addressings[] = { "32", "48" };
	static const char *const metaboxes[] = { "none", "plain", "lz4" };
	static const fsimg_erofs_metabox_t metabox_values[] = {
		FSIMG_EROFS_METABOX_NONE, FSIMG_EROFS_METABOX_PLAIN,
		FSIMG_EROFS_METABOX_LZ4 };
	fsimg_write_options_t write;
	fsimg_setting_records_t records;
	const fsimg_setting_t *row;

	memset(&write, 0xa5, sizeof(write));
	fsimg_write_options_init(&write);
	CHECK(write.erofs_compression == FSIMG_EROFS_COMPRESSION_NONE);
	CHECK(write.erofs_addressing == 0);
	CHECK(write.erofs_metabox == FSIMG_EROFS_METABOX_NONE);
	records = (fsimg_setting_records_t){ .write = &write };
	for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
		row = fsimg_setting_find(&fsimg_filesystem_settings,
		    expected[i].key, strlen(expected[i].key));
		CHECK(row != NULL);
		CHECK(row->record == FSIMG_RECORD_WRITE);
		CHECK(row->kind == expected[i].kind);
		CHECK(row->syntax == expected[i].syntax);
		CHECK(row->scope == FSIMG_SCOPE_WRITE);
		CHECK(row->support == FSIMG_SETTING_EROFS);
		CHECK(row->choices[expected[i].choices].spelling == NULL);
		CHECK(fsimg_setting_is_default(row, &records));
		CHECK(fsimg_setting_check(row, &records, NULL) == FSIMG_OK);
	}
	row = fsimg_setting_find(&fsimg_filesystem_settings, "compression", 11);
	CHECK(row->initial.erofs_compression == FSIMG_EROFS_COMPRESSION_NONE);
	for (size_t i = 0; i < 2; i++) {
		CHECK(strcmp(row->choices[i].spelling, compressions[i]) == 0);
		CHECK(row->choices[i].value.erofs_compression ==
		    compression_values[i]);
	}
	row = fsimg_setting_find(&fsimg_filesystem_settings, "addressing", 10);
	CHECK(row->initial.u32 == 0 && row->nonzero && row->max == UINT32_MAX);
	for (size_t i = 0; i < 2; i++) {
		CHECK(strcmp(row->choices[i].spelling, addressings[i]) == 0);
		CHECK(row->choices[i].value.u32 == 32 + 16 * i);
	}
	row = fsimg_setting_find(&fsimg_filesystem_settings, "metabox", 7);
	CHECK(row->initial.erofs_metabox == FSIMG_EROFS_METABOX_NONE);
	for (size_t i = 0; i < 3; i++) {
		CHECK(strcmp(row->choices[i].spelling, metaboxes[i]) == 0);
		CHECK(row->choices[i].value.erofs_metabox == metabox_values[i]);
	}
}

/* An enum member outside the row's choices fails the structural check
 * with or without a writer, naming its key.
 */
static void
test_erofs_enum_members_are_checked(void)
{
	fsimg_write_options_t write;
	fsimg_error_t error;

	fsimg_write_options_init(&write);
	write.erofs_compression = (fsimg_erofs_compression_t)2;
	CHECK(fsimg_write_settings_check(&write, NULL, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "compression") == 0);
	fsimg_write_options_init(&write);
	write.erofs_metabox = (fsimg_erofs_metabox_t)3;
	CHECK(fsimg_write_settings_check(&write, NULL, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "metabox") == 0);
}

/* Each EROFS setting not at its default needs a writer that declares
 * FSIMG_SETTING_EROFS; the default of each is accepted by every writer.
 */
static void
test_erofs_settings_require_capability(void)
{
	static const struct {
		const char *key;
		fsimg_erofs_compression_t compression;
		uint32_t addressing;
		fsimg_erofs_metabox_t metabox;
	} cases[] = {
		{ "compression", FSIMG_EROFS_COMPRESSION_LZ4, 0,
		    FSIMG_EROFS_METABOX_NONE },
		{ "addressing", FSIMG_EROFS_COMPRESSION_NONE, 48,
		    FSIMG_EROFS_METABOX_NONE },
		{ "metabox", FSIMG_EROFS_COMPRESSION_NONE, 0,
		    FSIMG_EROFS_METABOX_LZ4 }
	};
	fsimg_format_info_t fat, erofs;
	fsimg_write_options_t write;
	fsimg_error_t error;

	format_info("fat32", &fat);
	erofs = fat;
	erofs.write_settings |= FSIMG_SETTING_EROFS;
	fsimg_write_options_init(&write);
	CHECK(fsimg_write_settings_check(&write, &fat, NULL) == FSIMG_OK);
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		fsimg_write_options_init(&write);
		write.erofs_compression = cases[i].compression;
		write.erofs_addressing = cases[i].addressing;
		write.erofs_metabox = cases[i].metabox;
		CHECK(fsimg_write_settings_check(&write, &fat, &error) ==
		    FSIMG_EINVAL);
		CHECK(strcmp(error.path, cases[i].key) == 0);
		CHECK(strcmp(error.message, "write setting does not apply to the image format") == 0);
		CHECK(fsimg_write_settings_check(&write, &erofs, NULL) ==
		    FSIMG_OK);
		CHECK(fsimg_write_settings_check(&write, NULL, &error) ==
		    FSIMG_EINVAL);
		CHECK(strcmp(error.path, cases[i].key) == 0);
	}
}

static void
test_iso_read_settings_require_capability(void)
{
	fsimg_read_options_t options;
	fsimg_format_info_t info = { 0 };
	fsimg_error_t error;

	fsimg_read_options_init(&options);
	options.iso_view = (fsimg_iso_view_t)7;
	CHECK(fsimg_read_settings_check(&options, NULL, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "view") == 0);
	options.iso_view = FSIMG_ISO_VIEW_JOLIET;
	CHECK(fsimg_read_settings_check(&options, NULL, NULL) == FSIMG_OK);
	CHECK(fsimg_read_settings_check(&options, &info, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "view") == 0);
	info.read_settings = FSIMG_SETTING_ISO_VIEW;
	CHECK(fsimg_read_settings_check(&options, &info, NULL) == FSIMG_OK);
	options.iso_view = FSIMG_ISO_VIEW_AUTO;
	info.read_settings = 0;
	CHECK(fsimg_read_settings_check(&options, &info, NULL) == FSIMG_OK);
}

/*
 * The volume and snapshot rows bind the read record's volume_index, its
 * presence flag and the borrowed snapshot pointer; initialization leaves
 * them absent.
 */
static void
test_volume_and_snapshot_catalogue_and_defaults(void)
{
	const fsimg_setting_t *volume, *snapshot;
	fsimg_read_options_t read;
	const fsimg_setting_records_t records = { .read = &read };

	memset(&read, 0xa5, sizeof(read));
	fsimg_read_options_init(&read);
	CHECK(read.volume_index == 0 && !read.volume_index_set);
	CHECK(read.snapshot == NULL);
	volume = fsimg_setting_find(&fsimg_filesystem_settings, "volume", 6);
	snapshot = fsimg_setting_find(&fsimg_filesystem_settings, "snapshot", 8);
	CHECK(volume != NULL && snapshot != NULL);
	CHECK(volume->record == FSIMG_RECORD_READ && volume->kind == FSIMG_KIND_U32);
	CHECK(volume->offset == offsetof(fsimg_read_options_t, volume_index));
	CHECK(volume->presence ==
	    offsetof(fsimg_read_options_t, volume_index_set));
	CHECK(volume->syntax == FSIMG_SYNTAX_COUNT && volume->max == UINT32_MAX);
	CHECK(!volume->nonzero && volume->initial.u32 == 0);
	CHECK(volume->scope == FSIMG_SCOPE_READ);
	CHECK(volume->support == FSIMG_SETTING_VOLUME_INDEX);
	CHECK(snapshot->record == FSIMG_RECORD_READ);
	CHECK(snapshot->kind == FSIMG_KIND_TEXT_POINTER);
	CHECK(snapshot->offset == offsetof(fsimg_read_options_t, snapshot));
	CHECK(snapshot->presence == FSIMG_NO_PRESENCE);
	CHECK(snapshot->syntax == FSIMG_SYNTAX_TEXT && !snapshot->nonzero);
	CHECK(snapshot->text_bytes == 256 && snapshot->initial.text == NULL);
	CHECK(snapshot->scope == FSIMG_SCOPE_READ);
	CHECK(snapshot->support == FSIMG_SETTING_SNAPSHOT);
	/* The writer's text copies and the job's descriptor texts walk only
	 * the write record's texts; the reader copies the snapshot itself.
	 */
	CHECK(!fsimg_setting_is_borrowed_text(snapshot));
	CHECK(fsimg_setting_is_default(volume, &records));
	CHECK(fsimg_setting_is_default(snapshot, &records));
	/* An explicit index 0 is a value, not the default. */
	read.volume_index_set = true;
	CHECK(!fsimg_setting_is_default(volume, &records));
}

/*
 * Before detection each read setting is checked for form alone: an index
 * only with its flag, a flag of 0 or 1, and a snapshot name of 1 to 255
 * bytes of strict UTF-8. Each failure names its key.
 */
static void
test_volume_and_snapshot_structure(void)
{
	static const char *const malformed[] = {
		"", "\xff", "\xc0\xaf", "\xed\xa0\x80", "a\xe2\x82"
	};
	fsimg_read_options_t options;
	fsimg_error_t error;
	char name[257], *unterminated;
	bool flag;

	fsimg_read_options_init(&options);
	options.volume_index = 3;
	CHECK(fsimg_read_settings_check(&options, NULL, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "volume") == 0);
	options.volume_index_set = true;
	CHECK(fsimg_read_settings_check(&options, NULL, NULL) == FSIMG_OK);
	options.volume_index = UINT32_MAX;
	CHECK(fsimg_read_settings_check(&options, NULL, NULL) == FSIMG_OK);
	memset(&flag, 2, sizeof(flag));
	bcopy(&flag, &options.volume_index_set, sizeof(flag));
	CHECK(fsimg_read_settings_check(&options, NULL, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "volume") == 0);

	fsimg_read_options_init(&options);
	for (size_t i = 0; i < sizeof(malformed) / sizeof(malformed[0]); i++) {
		options.snapshot = malformed[i];
		error.path[0] = '\0';
		CHECK(fsimg_read_settings_check(&options, NULL, &error) ==
		    FSIMG_EINVAL);
		CHECK(strcmp(error.path, "snapshot") == 0);
	}
	/* A name filling the capacity with no NUL is refused without a read
	 * past it, which a sanitizer run would report.
	 */
	unterminated = malloc(256);
	CHECK(unterminated != NULL);
	memset(unterminated, 'n', 256);
	options.snapshot = unterminated;
	CHECK(fsimg_read_settings_check(&options, NULL, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "snapshot") == 0);
	CHECK(strcmp(error.message,
	    "setting must be UTF-8 of 1 to 255 bytes") == 0);
	free(unterminated);
	memset(name, 'n', sizeof(name) - 1);
	name[256] = '\0';
	options.snapshot = name;
	name[255] = '\0';
	CHECK(fsimg_read_settings_check(&options, NULL, NULL) == FSIMG_OK);
	options.snapshot = "com.apple.os.update-\xc3\xa9\xf0\x9f\x93\xb8";
	CHECK(fsimg_read_settings_check(&options, NULL, NULL) == FSIMG_OK);
}

/*
 * No registered format's read_settings carries the volume or snapshot
 * bit, so once the format is chosen the generic mask check refuses either
 * at any value but its default: an explicit volume 0 included, since its
 * presence flag makes it a request. The loop walks the format registry,
 * so a format added later is covered without naming it here.
 */
static void
test_registered_readers_refuse_volume_and_snapshot(void)
{
	static const struct {
		const char *key;
		uint32_t bit;
		uint32_t volume_index;
		bool volume_index_set;
		const char *snapshot;
	} cases[] = {
		{ "volume", FSIMG_SETTING_VOLUME_INDEX, 0, true, NULL },
		{ "volume", FSIMG_SETTING_VOLUME_INDEX, 7, true, NULL },
		{ "snapshot", FSIMG_SETTING_SNAPSHOT, 0, false, "s" }
	};
	fsimg_read_options_t read;
	fsimg_format_info_t info;
	fsimg_error_t error;
	fsimg_status_t status;
	size_t cursor = 0;
	unsigned formats = 0;

	while (fsimg_format_next(&cursor, &info, NULL) == FSIMG_OK) {
		formats++;
		fsimg_read_options_init(&read);
		CHECK(fsimg_read_settings_check(&read, &info, NULL) == FSIMG_OK);
		for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
			if ((info.read_settings & cases[i].bit) != 0)
				continue;
			fsimg_read_options_init(&read);
			read.volume_index = cases[i].volume_index;
			read.volume_index_set = cases[i].volume_index_set;
			read.snapshot = cases[i].snapshot;
			error.path[0] = '\0';
			status = fsimg_read_settings_check(&read, &info, &error);
			if (status != FSIMG_EINVAL ||
			    strcmp(error.path, cases[i].key) != 0)
				fprintf(stderr, "%s: %s refusal: status %d, key %s\n",
				    info.name, cases[i].key, status, error.path);
			CHECK(status == FSIMG_EINVAL);
			CHECK(strcmp(error.path, cases[i].key) == 0);
			CHECK(strcmp(error.message,
			    "read setting does not apply to the image format") == 0);
		}
	}
	CHECK(formats != 0);
}

static void
test_case_catalogue_and_defaults(void)
{
	const fsimg_setting_t *row;
	fsimg_write_options_t options;
	const fsimg_setting_records_t records = { .write = &options };

	memset(&options, 0xa5, sizeof(options));
	fsimg_write_options_init(&options);
	CHECK(!options.case_sensitive);
	row = fsimg_setting_find(&fsimg_filesystem_settings, "case", 4);
	CHECK(row != NULL);
	CHECK(row->record == FSIMG_RECORD_WRITE && row->kind == FSIMG_KIND_BOOL);
	CHECK(row->offset == offsetof(fsimg_write_options_t, case_sensitive));
	CHECK(row->syntax == FSIMG_SYNTAX_CHOICE);
	CHECK(strcmp(row->choices[0].spelling, "insensitive") == 0);
	CHECK(!row->choices[0].value.flag);
	CHECK(strcmp(row->choices[1].spelling, "sensitive") == 0);
	CHECK(row->choices[1].value.flag);
	CHECK(row->choices[2].spelling == NULL);
	CHECK(row->scope == FSIMG_SCOPE_WRITE);
	CHECK(row->support == FSIMG_SETTING_CASE_SENSITIVE);
	CHECK(row->presence == FSIMG_NO_PRESENCE);
	CHECK(!row->initial.flag);
	CHECK(fsimg_setting_is_default(row, &records));
	options.case_sensitive = true;
	CHECK(!fsimg_setting_is_default(row, &records));
}

static void
test_case_sensitive_rejects_invalid_bool_without_writer(void)
{
	fsimg_write_options_t options;
	fsimg_error_t error;
	uint8_t invalid = 2;

	fsimg_write_options_init(&options);
	bcopy(&invalid, &options.case_sensitive, sizeof(invalid));
	CHECK(fsimg_write_settings_check(&options, NULL, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "case") == 0);
	/* The byte check refuses it, not the default check that follows. */
	CHECK(strcmp(error.message, "setting flag is neither false nor true") == 0);
}

static void
test_registered_writers_refuse_unsupported_settings(void)
{
	static const fsimg_placement_t placement = { .path = "/k", .offset = 0 };
	static const struct {
		const char *key;
		uint64_t bit;
		fsimg_write_options_t options;
	} cases[] = {
		{ "place", FSIMG_SETTING_PLACEMENT,
		    { .placements = &placement, .placement_count = 1 } },
		{ "level", FSIMG_SETTING_ISO_LEVEL, { .iso_level = 3 } },
		{ "bootload", FSIMG_SETTING_ELTORITO, { .boot_load_sectors = 4 } },
		{ "boot", FSIMG_SETTING_ELTORITO, { .boot_bios = "/x" } },
		{ "efiboot", FSIMG_SETTING_ELTORITO, { .boot_efi = "/x" } },
		{ "compression", FSIMG_SETTING_EROFS,
		    { .erofs_compression = FSIMG_EROFS_COMPRESSION_LZ4 } },
		{ "addressing", FSIMG_SETTING_EROFS,
		    { .erofs_addressing = 48 } },
		{ "metabox", FSIMG_SETTING_EROFS,
		    { .erofs_metabox = FSIMG_EROFS_METABOX_PLAIN } },
		{ "case", FSIMG_SETTING_CASE_SENSITIVE, { .case_sensitive = true } },
		{ "block", FSIMG_SETTING_UFS, { .ufs_block_bytes = 32768 } },
		{ "density", FSIMG_SETTING_UFS,
		    { .ufs_bytes_per_inode = 8192 } },
		{ "inline", FSIMG_SETTING_LITTLEFS, { .littlefs_inline_bytes = 64 } },
		{ "version", FSIMG_SETTING_LITTLEFS, { .littlefs_minor_version = 1 } },
		{ "fill", FSIMG_SETTING_LITTLEFS, { .littlefs_fill_byte = 0xff } }
	};
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_read_options_t read;
	fsimg_write_options_t options;
	fsimg_format_info_t info;
	fsimg_error_t error = { 0 };
	fsimg_status_t status;
	size_t cursor = 0;

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	while (fsimg_format_next(&cursor, &info, NULL) == FSIMG_OK) {
		if ((info.read_settings & FSIMG_SETTING_ISO_VIEW) == 0) {
			fsimg_read_options_init(&read);
			read.iso_view = FSIMG_ISO_VIEW_JOLIET;
			status = fsimg_read_settings_check(&read, &info, &error);
			if (status != FSIMG_EINVAL || strcmp(error.path, "view") != 0)
				fprintf(stderr, "%s: view refusal: status %d, key %s\n",
				    info.name, status, error.path);
			CHECK(status == FSIMG_EINVAL);
			CHECK(strcmp(error.path, "view") == 0);
		}
		/* APFS alone takes case_sensitive; every other writer refuses it. */
		CHECK(((info.write_settings & FSIMG_SETTING_CASE_SENSITIVE) != 0) ==
		    (strcmp(info.name, "apfs") == 0));
		if ((info.capabilities & FSIMG_CAP_WRITE) == 0)
			continue;
		for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
			if ((info.write_settings & cases[i].bit) != 0)
				continue;
			fsimg_write_options_init(&options);
			options.placements = cases[i].options.placements;
			options.placement_count = cases[i].options.placement_count;
			options.iso_level = cases[i].options.iso_level;
			options.boot_load_sectors = cases[i].options.boot_load_sectors;
			options.boot_bios = cases[i].options.boot_bios;
			options.boot_efi = cases[i].options.boot_efi;
			options.erofs_compression =
			    cases[i].options.erofs_compression;
			options.erofs_addressing =
			    cases[i].options.erofs_addressing;
			options.erofs_metabox = cases[i].options.erofs_metabox;
			options.case_sensitive = cases[i].options.case_sensitive;
			options.ufs_block_bytes = cases[i].options.ufs_block_bytes;
			options.ufs_bytes_per_inode =
			    cases[i].options.ufs_bytes_per_inode;
			options.littlefs_inline_bytes = cases[i].options.littlefs_inline_bytes;
			options.littlefs_minor_version = cases[i].options.littlefs_minor_version;
			options.littlefs_fill_byte = cases[i].options.littlefs_fill_byte;
			status = fsimg_writer_new(ctx, info.name, &options,
			    &writer, &error);
			if (status != FSIMG_EINVAL ||
			    strcmp(error.path, cases[i].key) != 0)
				fprintf(stderr, "%s: %s refusal: status %d, key %s\n",
				    info.name, cases[i].key, status, error.path);
			CHECK(status == FSIMG_EINVAL);
			CHECK(strcmp(error.path, cases[i].key) == 0);
		}
	}
	fsimg_ctx_free(ctx);
}

static void
test_placement_catalogue_defaults_storage_and_refusals(void)
{
	const fsimg_setting_t *row;
	const fsimg_placement_t items[] = {
		{ .path = "/k", .offset = UINT64_MAX }
	};
	fsimg_write_options_t options;
	fsimg_setting_value_t value, loaded;
	fsimg_setting_records_t records = { .write = &options };
	fsimg_setting_targets_t targets = { .write = &options };
	fsimg_format_info_t info = { 0 };
	fsimg_error_t error;

	row = fsimg_setting_find(&fsimg_filesystem_settings, "place", 5);
	CHECK(row != NULL);
	CHECK(row->kind == FSIMG_KIND_PLACEMENTS);
	CHECK(row->syntax == FSIMG_SYNTAX_PLACEMENT);
	CHECK(row->capacity == FSIMG_PLACEMENT_MAX);
	CHECK(row->support == FSIMG_SETTING_PLACEMENT);
	CHECK(row->record == FSIMG_RECORD_WRITE);
	CHECK(row->offset == offsetof(fsimg_write_options_t, placements));
	CHECK(row->count_offset == offsetof(fsimg_write_options_t, placement_count));
	CHECK(row->text_bytes == FSIMG_BOOT_PATH_TEXT_BYTES && row->image_path);
	fsimg_write_options_init(&options);
	options.placements = (const fsimg_placement_t *)(uintptr_t)1;
	CHECK(fsimg_setting_is_default(row, &records));
	CHECK(fsimg_setting_check(row, &records, NULL) == FSIMG_OK);
	options.placement_count = 1;
	CHECK(!fsimg_setting_is_default(row, &records));

	value = (fsimg_setting_value_t){ .placements = { .items = items, .count = 1 } };
	fsimg_setting_store(row, &targets, &value);
	fsimg_setting_load(row, &records, &loaded);
	CHECK(options.placements == items && options.placement_count == 1);
	CHECK(loaded.placements.items == items && loaded.placements.count == 1);
	CHECK(fsimg_setting_check(row, &records, NULL) == FSIMG_OK);
	options.placement_count = FSIMG_PLACEMENT_MAX + 1;
	CHECK(fsimg_setting_check(row, &records, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "place") == 0);
	CHECK(strcmp(error.message, "list setting holds more than its capacity") == 0);
	options.placement_count = 1;
	CHECK(fsimg_setting_check(row, &records, NULL) == FSIMG_OK);
	options.placements = NULL;
	CHECK(fsimg_setting_check(row, &records, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "place") == 0);
	CHECK(strcmp(error.message, "list setting has a count but no array") == 0);
	options.placements = items;
	CHECK(fsimg_setting_check(row, &records, NULL) == FSIMG_OK);
	CHECK(fsimg_write_settings_check(&options, &info, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "place") == 0);
	CHECK(strcmp(error.message, "write setting does not apply to the image format") == 0);
	info.write_settings = FSIMG_SETTING_PLACEMENT;
	CHECK(fsimg_write_settings_check(&options, &info, NULL) == FSIMG_OK);
}

static void
test_inline_setting_storage_and_support(void)
{
	const fsimg_setting_t *row = fsimg_setting_find(
	    &fsimg_filesystem_settings, "inline", 6);
	fsimg_write_options_t options;
	fsimg_setting_records_t records = { .write = &options };

	CHECK(row != NULL);
	CHECK(row->support == FSIMG_SETTING_LITTLEFS);
	CHECK(row->record == FSIMG_RECORD_WRITE);
	CHECK(row->kind == FSIMG_KIND_U32);
	CHECK(row->offset == offsetof(fsimg_write_options_t, littlefs_inline_bytes));
	fsimg_write_options_init(&options);
	CHECK(fsimg_setting_is_default(row, &records));
	options.littlefs_inline_bytes = 64;
	CHECK(!fsimg_setting_is_default(row, &records));
	CHECK(fsimg_setting_check(row, &records, NULL) == FSIMG_OK);
	/* Numeric ranges belong to the parser and driver validation. */
	CHECK(row->max == 1022);
}

static void
test_version_setting_storage_and_support(void)
{
	const fsimg_setting_t *row = fsimg_setting_find(
	    &fsimg_filesystem_settings, "version", 7);
	fsimg_write_options_t options;
	fsimg_setting_records_t records = { .write = &options };
	fsimg_error_t error;

	CHECK(row != NULL);
	CHECK(row->support == FSIMG_SETTING_LITTLEFS);
	CHECK(row->record == FSIMG_RECORD_WRITE);
	CHECK(row->kind == FSIMG_KIND_U32);
	CHECK(row->syntax == FSIMG_SYNTAX_CHOICE);
	CHECK(row->offset == offsetof(fsimg_write_options_t, littlefs_minor_version));
	CHECK(row->initial.u32 == 0);
	CHECK(strcmp(row->choices[0].spelling, "2.0") == 0);
	CHECK(row->choices[0].value.u32 == 0);
	CHECK(strcmp(row->choices[1].spelling, "2.1") == 0);
	CHECK(row->choices[1].value.u32 == 1);
	CHECK(row->choices[2].spelling == NULL);
	fsimg_write_options_init(&options);
	CHECK(options.littlefs_minor_version == 0);
	CHECK(fsimg_setting_is_default(row, &records));
	options.littlefs_minor_version = 1;
	CHECK(!fsimg_setting_is_default(row, &records));
	CHECK(fsimg_setting_check(row, &records, NULL) == FSIMG_OK);
	options.littlefs_minor_version = 2;
	CHECK(fsimg_setting_check(row, &records, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "version") == 0);
}

static void
test_fill_setting_storage_and_support(void)
{
	const fsimg_setting_t *row = fsimg_setting_find(
	    &fsimg_filesystem_settings, "fill", 4);
	fsimg_write_options_t options;
	fsimg_setting_records_t records = { .write = &options };
	fsimg_error_t error;

	CHECK(row != NULL);
	CHECK(row->support == FSIMG_SETTING_LITTLEFS);
	CHECK(row->record == FSIMG_RECORD_WRITE);
	CHECK(row->kind == FSIMG_KIND_U64);
	CHECK(row->syntax == FSIMG_SYNTAX_CHOICE);
	CHECK(row->offset == offsetof(fsimg_write_options_t, littlefs_fill_byte));
	CHECK(row->initial.u64 == 0);
	CHECK(strcmp(row->choices[0].spelling, "0x00") == 0);
	CHECK(row->choices[0].value.u64 == 0);
	CHECK(strcmp(row->choices[1].spelling, "0xff") == 0);
	CHECK(row->choices[1].value.u64 == 0xff);
	CHECK(row->choices[2].spelling == NULL);
	fsimg_write_options_init(&options);
	CHECK(options.littlefs_fill_byte == 0);
	CHECK(fsimg_setting_is_default(row, &records));
	options.littlefs_fill_byte = 0xff;
	CHECK(!fsimg_setting_is_default(row, &records));
	CHECK(fsimg_setting_check(row, &records, NULL) == FSIMG_OK);
	options.littlefs_fill_byte = 1;
	CHECK(fsimg_setting_check(row, &records, &error) == FSIMG_EINVAL);
	CHECK(strcmp(error.path, "fill") == 0);
}

static void
test_write_reserved_members_are_refused(void)
{
	fsimg_ctx_t *ctx;
	fsimg_writer_t *writer;
	fsimg_write_options_t options;

	CHECK(fsimg_ctx_new(NULL, &ctx, NULL) == FSIMG_OK);
	for (size_t i = 0; i < sizeof(options.reserved) /
	    sizeof(options.reserved[0]); i++) {
		fsimg_write_options_init(&options);
		options.reserved[i] = 1;
		CHECK(fsimg_writer_new(ctx, "littlefs", &options, &writer,
		    NULL) == FSIMG_EINVAL);
	}
	fsimg_ctx_free(ctx);
}

int
main(void)
{
	test_inline_setting_storage_and_support();
	test_version_setting_storage_and_support();
	test_fill_setting_storage_and_support();
	test_write_reserved_members_are_refused();
	test_placement_catalogue_defaults_storage_and_refusals();
	test_iso_catalogue_and_defaults();
	test_erofs_catalogue_and_defaults();
	test_erofs_enum_members_are_checked();
	test_erofs_settings_require_capability();
	test_iso_read_settings_require_capability();
	test_case_catalogue_and_defaults();
	test_case_sensitive_rejects_invalid_bool_without_writer();
	test_volume_and_snapshot_catalogue_and_defaults();
	test_volume_and_snapshot_structure();
	test_registered_readers_refuse_volume_and_snapshot();
	test_registered_writers_refuse_unsupported_settings();
	test_slices();
	test_member_bindings();
	test_masks_and_files();
	test_rows();
	test_capability_keys();
	test_defaults();
	test_default_distinctions();
	test_structure();
	test_presence();
	test_store();
	test_write_applicability();
	test_root_setting_applicability();
	test_layer_applicability();
	test_file_settings();
	test_bool_bytes();
	test_write_member_coverage();
	printf("settings tests passed\n");
	return (0);
}
