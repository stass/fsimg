/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cli.h"
#include "fsimg-endian.h"
#include "layer.h"
#include "sandbox.h"
#include "unicode.h"

static void append(fsimg_cli_display_t *, const char *, ...);
static void copy_bytes(fsimg_cli_display_t *, const void *, size_t);
/* How text is escaped: as a JSON string, for human output, or for human
 * output of a path the library rendered (fsimg_path_render()), whose
 * backslashes are already escapes and stay as they are. An entry path from
 * a NAME frame is raw, so a backslash in it is escaped like any other text.
 */
typedef enum escape_style {
	ESCAPE_HUMAN,
	ESCAPE_RENDERED,
	ESCAPE_JSON
} escape_style_t;

static void escape_scalar(fsimg_cli_display_t *, uint32_t, const unsigned char *,
    unsigned, escape_style_t);
static fsimg_status_t escape_span(fsimg_cli_display_t *, const void *, size_t,
    escape_style_t, bool, bool, fsimg_error_t *);
static void prose(fsimg_cli_display_t *, const char *);
static void byte_size(fsimg_cli_display_t *, uint64_t);
static void usage(fsimg_cli_display_t *, bool);
static void help(fsimg_cli_display_t *);
static void completion_notices(fsimg_cli_display_t *);
static void salvage_example(fsimg_cli_display_t *, const unsigned char *);
static void salvage_notice(fsimg_cli_display_t *);
static void metadata_fields(fsimg_cli_display_t *, uint64_t);
static void entry_kinds(fsimg_cli_display_t *, uint64_t);
static const char *kind_name(uint64_t);
static void uuid_value(fsimg_cli_display_t *, const unsigned char *);
static void optional_uuid(fsimg_cli_display_t *, bool, const unsigned char *);
static const char *scheme_label(const char *, char *, size_t);
static void posix_fields(fsimg_cli_display_t *, const unsigned char *, uint64_t);
static void format_details(fsimg_cli_display_t *, const fsimg_format_info_t *);
static void layer(fsimg_cli_display_t *, const fsimg_layer_info_t *);
static void string_value(fsimg_cli_display_t *, const char *);
static void rendered_value(fsimg_cli_display_t *, const char *);
static void path_excerpt(fsimg_cli_display_t *, const char *);
static void uint_value(fsimg_cli_display_t *, uint64_t);
static const char *confinement_name(fsimg_confinement_t);
static const char *basis_name(uint64_t);
static const char *verified_scope_name(fsimg_validation_scope_t);
static const char *scope_name(const fsimg_cli_display_t *);
static void timestamp(fsimg_cli_display_t *, const unsigned char *, bool);
static void volume_details(fsimg_cli_display_t *, const unsigned char *);
static void volume(fsimg_cli_display_t *, const unsigned char *);
static void plan(fsimg_cli_display_t *, const unsigned char *);
static void civil_time(int64_t, char *, size_t);
static void long_listing_columns(fsimg_cli_display_t *, const unsigned char *);
static void entry_start(fsimg_cli_display_t *, const unsigned char *);
static uint64_t volume_detail(const fsimg_cli_display_t *, const char *);
static void ifs_counts(fsimg_cli_display_t *);
static size_t unverified_compression(const char *, const char *);
static void verification(fsimg_cli_display_t *, const unsigned char *);
static void format(fsimg_cli_display_t *, const fsimg_format_info_t *);
static void limits(fsimg_cli_display_t *);
static void output_counts(fsimg_cli_display_t *);
static bool progress_milestone(fsimg_cli_display_t *, const unsigned char *);
static void summary(fsimg_cli_display_t *);
static const char *layer_noun(fsimg_layer_kind_t);
static void failure(fsimg_cli_display_t *);
static fsimg_status_t finish_span(fsimg_cli_display_t *, bool,
    fsimg_worker_text_t *, fsimg_error_t *);

static void
append(fsimg_cli_display_t *display, const char *format_string, ...)
{
	va_list arguments;
	int count;

	if (display->overflow)
		return;
	va_start(arguments, format_string);
	count = vsnprintf(display->buffer + display->used,
	    sizeof(display->buffer) - display->used, format_string, arguments);
	va_end(arguments);
	if (count < 0 || (size_t)count >= sizeof(display->buffer) - display->used) {
		display->overflow = true;
		return;
	}
	display->used += (size_t)count;
}

static void
copy_bytes(fsimg_cli_display_t *display, const void *data, size_t length)
{
	if (length >= sizeof(display->buffer) - display->used) {
		display->overflow = true;
		return;
	}
	bcopy(data, display->buffer + display->used, length);
	display->used += length;
	display->buffer[display->used] = '\0';
}

static void
uint_value(fsimg_cli_display_t *display, uint64_t value)
{
	append(display, "\"%llu\"", (unsigned long long)value);
}

/* Escape terminal controls and directional/invisible formatting in either
 * representation. JSON escapes preserve the scalar's value; human escapes
 * are unambiguous inside a quoted pathname, where a rendered path's
 * backslashes already are.
 */
static void
escape_scalar(fsimg_cli_display_t *display, uint32_t scalar,
    const unsigned char *encoded, unsigned length, escape_style_t style)
{
	bool control;

	if (scalar == '\\' && style == ESCAPE_RENDERED) {
		copy_bytes(display, encoded, length);
		return;
	}
	if (scalar == '"' || scalar == '\\') {
		append(display, "\\%c", (int)scalar);
		return;
	}
	control = scalar < 32 || (scalar >= 0x7f && scalar <= 0x9f) ||
	    scalar == 0x061c || (scalar >= 0x200b && scalar <= 0x200f) ||
	    (scalar >= 0x2028 && scalar <= 0x202e) ||
	    (scalar >= 0x2060 && scalar <= 0x206f) || scalar == 0xfeff ||
	    (scalar >= 0xe0000 && scalar <= 0xe007f);
	if (!control) {
		copy_bytes(display, encoded, length);
		return;
	}
	if (scalar <= 0xffff)
		append(display, "\\u%04x", scalar);
	else if (style == ESCAPE_JSON) {
		scalar -= 0x10000;
		append(display, "\\u%04x\\u%04x", 0xd800 + (scalar >> 10),
		    0xdc00 + (scalar & 0x3ff));
	} else
		append(display, "\\U%08x", scalar);
}

static void
escape_invalid(fsimg_cli_display_t *display, escape_style_t style)
{
	for (unsigned i = 0; i < display->utf8_used; i++)
		append(display, style == ESCAPE_JSON ? "\\\\x%02x" : "\\x%02x",
		    display->utf8[i]);
	display->utf8_used = display->utf8_needed = 0;
}

/* NAME frames may divide a UTF-8 scalar. Retain at most three unfinished
 * bytes and validate completed scalars with the common Unicode codec. Invalid
 * worker names fail; arbitrary host diagnostics instead show explicit bytes.
 */
static fsimg_status_t
escape_span(fsimg_cli_display_t *display, const void *data, size_t length,
    escape_style_t style, bool strict, bool final, fsimg_error_t *error)
{
	const unsigned char *bytes = data;
	uint16_t units[2];
	uint32_t scalar;
	size_t offset, count;
	unsigned char byte;
	fsimg_status_t status;

	offset = 0;
	while (offset < length) {
		byte = bytes[offset];
		if (display->utf8_used != 0 && (byte & 0xc0) != 0x80) {
			if (strict)
				goto invalid;
			escape_invalid(display, style);
			continue;
		}
		offset++;
		if (display->utf8_used == 0) {
			if (byte < 0x80) {
				escape_scalar(display, byte, &byte, 1, style);
				continue;
			}
			display->utf8_needed = byte >= 0xc2 && byte <= 0xdf ? 2 :
			    byte >= 0xe0 && byte <= 0xef ? 3 :
			    byte >= 0xf0 && byte <= 0xf4 ? 4 : 1;
		}
		display->utf8[display->utf8_used++] = byte;
		if (display->utf8_used != display->utf8_needed)
			continue;
		status = fsimg_utf8_to_utf16((const char *)display->utf8,
		    display->utf8_used, units, 2, &count, NULL);
		if (status != FSIMG_OK) {
			if (strict)
				goto invalid;
			escape_invalid(display, style);
			continue;
		}
		scalar = count == 1 ? units[0] :
		    0x10000 + ((uint32_t)(units[0] - 0xd800) << 10) + units[1] - 0xdc00;
		escape_scalar(display, scalar, display->utf8, display->utf8_used, style);
		display->utf8_used = display->utf8_needed = 0;
	}
	if (final && display->utf8_used != 0) {
		if (strict)
			goto invalid;
		escape_invalid(display, style);
	}
	return (FSIMG_OK);
invalid:
	return (fsimg_error_set(error, FSIMG_EIO, 0, FSIMG_OP_CONTEXT,
	    "worker pathname contains invalid UTF-8"));
}

static void
string_value(fsimg_cli_display_t *display, const char *value)
{
	append(display, "\"");
	escape_span(display, value, strlen(value), display->options->json ?
	    ESCAPE_JSON : ESCAPE_HUMAN, false, true, NULL);
	append(display, "\"");
}

/* A path the library rendered: JSON carries the rendering as its value. */
static void
rendered_value(fsimg_cli_display_t *display, const char *value)
{
	append(display, "\"");
	escape_span(display, value, strlen(value), display->options->json ?
	    ESCAPE_JSON : ESCAPE_RENDERED, false, true, NULL);
	append(display, "\"");
}

static void
path_excerpt(fsimg_cli_display_t *display, const char *path)
{
	size_t length;
	bool truncated;

	/* Bound the escaped operand here so later outcome and cleanup lines
	 * always fit, independently of upstream host-path validation.
	 */
	length = strnlen(path, 257);
	truncated = length > 256;
	if (truncated)
		length = 256;
	append(display, "\"");
	escape_span(display, path, length, ESCAPE_HUMAN, false, true, NULL);
	append(display, "\"%s", truncated ? " [path truncated]" : "");
}

/* Prose remains terminal-safe without the delimiters used for names/JSON. */
static void
prose(fsimg_cli_display_t *display, const char *value)
{
	escape_span(display, value, strlen(value), ESCAPE_HUMAN, false, true, NULL);
}

static void
byte_size(fsimg_cli_display_t *display, uint64_t value)
{
	static const char *const units[] = { "bytes", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB" };
	uint64_t unit, remainder;
	unsigned index;

	unit = 1;
	index = 0;
	while (index < sizeof(units) / sizeof(units[0]) - 1 && value / unit >= 1024) {
		unit *= 1024;
		index++;
	}
	remainder = value % unit;
	append(display, "%llu", (unsigned long long)(value / unit));
	if (remainder != 0)
		append(display, ".%llu", (unsigned long long)(remainder * 10 / unit));
	append(display, " %s", units[index]);
	if (remainder != 0)
		append(display, " (%llu bytes)", (unsigned long long)value);
}

/* The synopsis lines of each mode, and the overview listing them all. */
static const char synopsis_create[] =
    "usage: fsimg c[W] -f image -F stack [options] [-C dir] operand ...\n";
static const char synopsis_extract[] =
    "usage: fsimg x -f image [options] [-C dir] [member ...]\n"
    "       fsimg x -O -f image [options] member\n";
static const char synopsis_list[] = "usage: fsimg t -f image [options] [member ...]\n";
static const char synopsis_verify[] = "usage: fsimg W -f image [options]\n";
static const char synopsis_info[] = "usage: fsimg i -f image [options]\n";
static const char synopsis_formats[] = "usage: fsimg --formats [--json] [-v]\n";

static void
usage(fsimg_cli_display_t *display, bool overview)
{
	const char *mode = display->options->mode;

	if (overview || mode[0] == '\0') {
		append(display,
		    "usage: fsimg c[W] -f image -F stack [options] [-C dir] operand ...\n"
		    "       fsimg x -f image [options] [-C dir] [member ...]\n"
		    "       fsimg x -O -f image [options] member\n"
		    "       fsimg t -f image [options] [member ...]\n"
		    "       fsimg W -f image [options]\n"
		    "       fsimg i -f image [options]\n"
		    "       fsimg --formats [--json] [-v]\n"
		    "       fsimg -h | -V\n");
		if (!overview && mode[0] == '\0')
			return;
		append(display, "\nmodes:\n"
		    "    c          Create an image from host operands\n"
		    "    x          Extract into a new directory, or one member to stdout with -O\n"
		    "    t          List members\n"
		    "    W          Verify an image; cW verifies a new image before publication\n"
		    "    i, --info  Show the stack and volume information\n"
		    "    --formats  List supported formats\n\n"
		    "The first argument may bundle the mode and option letters: fsimg xvf boot.img.\n"
		    "Use fsimg MODE -h, such as fsimg x -h, for mode help.\n"
		    "Use fsimg -V for the version; see fsimg(1) for full documentation.\n");
		return;
	}
	if (mode[0] == 'c')
		append(display, synopsis_create);
	else if (strcmp(mode, "x") == 0)
		append(display, synopsis_extract);
	else if (strcmp(mode, "t") == 0)
		append(display, synopsis_list);
	else if (strcmp(mode, "W") == 0)
		append(display, synopsis_verify);
	else if (strcmp(mode, "i") == 0)
		append(display, synopsis_info);
	else
		append(display, synopsis_formats);
}

/* Option descriptions shared by the image modes, in option order. */
static const char help_budgets[] =
    "    -l key=value    Limit scratch, spool, entries, depth, path, fds, output,\n"
    "                    work or seconds\n";
static const char help_memory[] =
    "    -m bytes        Memory budget (default 256M, minimum 16M)\n";
static const char help_read_common[] =
    "    -F stack        Force layers, such as fat32, fat32/gpt or fat32/-/-,\n"
    "                    retaining validation\n"
    "    -f image        Read a regular image file or disk device\n"
    "    -h              Show mode help\n"
    "    --json          Write newline-delimited JSON\n";
static const char help_slice[] =
    "    --length=bytes  Volume slice length (default the rest of the image)\n";
static const char help_settings_read[] =
    "    -o key=value    Setting: oem=cp437 for FAT short names; view=auto,\n"
    "                    rockridge, joliet or primary for ISO 9660;\n"
    "                    gpt:sector=512 or 4096 with -F naming gpt\n"
    "    --offset=bytes  Volume slice offset (default 0)\n"
    "    --partition=N|name=TEXT|type=NAME\n"
    "                    The partition holding the volume (default the one\n"
    "                    with a recognized filesystem)\n";
static const char help_policies[] =
    "    -S policy       Sandbox: auto (default), required or off\n"
    "    -T directory    Scratch parent; - disables scratch\n";
static const char help_compress_read[] =
    "    --compress=NAME Decompress the image as gzip, zstd or xz; fail if it\n"
    "                    is not that compression\n";
static const char help_gzip_read[] =
    "    -z              Same as --compress=gzip\n";
static const char help_units[] =
    "\nOptions precede operands. K, M, G, T and P are powers of 1024.\n";

static void
help(fsimg_cli_display_t *display)
{
	const char *mode = display->options->mode;

	usage(display, mode[0] == '\0');
	if (mode[0] == '\0')
		return;
	append(display, "\noptions:\n");
	if (strcmp(mode, "formats") == 0) {
		append(display, "    -h              Show mode help\n"
		    "    --json          Write newline-delimited JSON\n"
		    "    -v              Show profiles, geometry and sandbox capabilities on stderr\n\n"
		    "example:\n    fsimg --formats -v\n");
		return;
	}
	if (mode[0] == 'c') {
		append(display, "    -a              Compress as the image name's suffix says (.gz, .zst\n"
		    "                    or .xz); a container suffix must name the stack's\n"
		    "                    container\n"
		    "    -C dir          Open the operands after it relative to dir\n"
		    "    --compress=NAME Compress the image with gzip, zstd or xz; with -a\n"
		    "                    the name must end in its suffix\n"
		    "    -d              With W, also read initialized file data\n"
		    "    -e epoch        Reproducible Unix timestamp; requires -R\n"
		    "    -F stack        Required: the filesystem (fat12, fat16, fat32, exfat,\n"
		    "                    qnx6, qnx4, ifs, iso9660, hfsplus, hfsx, erofs, apfs,\n"
		    "                    ufs2, littlefs or, read only, ufs1),\n"
		    "                    optionally followed by gpt or mbr and by dmg, vhd or\n"
		    "                    simg, joined by /, such as\n"
		    "                    fat32/gpt/dmg\n"
		    "    -f image        New image pathname; optional with -n\n"
		    "    --free-space=bytes\n"
		    "                    Minimum free space after allocation\n"
		    "    -h              Show mode help\n"
		    "    --json          Write newline-delimited JSON\n"
		    "    -L label        Volume label (default FSIMG where the format has one)\n");
		append(display, "%s%s", help_budgets, help_memory);
		append(display, "    -n              Without W, report a plan without creating an image\n"
		    "    -o key=value    Setting: sector, cluster, endian, case, uuid, inodes,\n"
		    "                    reserve, mountpoint, root, level, boot, efiboot,\n"
		    "                    bootload, volset, publisher, preparer,\n"
		    "                    application, copyright, abstract, biblio,\n"
		    "                    created, modified, expires, effective,\n"
		    "                    compression, addressing, metabox, block,\n"
		    "                    density, inline, version, fill or place, or\n"
		    "                    layer:key for a layer the stack or the\n"
		    "                    compression selects, such as\n"
		    "                    gpt:type=esp, dmg:compress=none or gzip:level=9\n"
		    "    -p              Import owner, group and permission bits\n"
		    "    -R              Create reproducible image bytes\n");
		append(display, "%s", help_policies);
		append(display, "    -s bytes        Exact image size (default automatic)\n"
		    "    -v              Name each entry on stderr; -vv adds the plan,\n"
		    "                    progress, details and sampled metadata losses\n"
		    "    -W              Verify the staged image before publication\n"
		    "    -z              Same as --compress=gzip\n");
		append(display, "%s", help_units);
		append(display, "Only -C dir may appear among the operands, for the operands after it.\n"
		    "Each operand is stored under its own path; -C dir . stores the contents\n"
		    "of dir at the image root. An operand @file is an mtree(5) manifest,\n"
		    "opened relative to the -C directory unless absolute; its files' bytes\n"
		    "are read beneath that -C directory, and without a -C only generated\n"
		    "files are accepted. Name a host object beginning with @ as ./@name.\n"
		    "The output must be new. Keep the sources stable during creation.\n\n"
		    "examples:\n"
		    "    fsimg cf boot.img -F fat32 -L BOOT -s 64M -C esp .\n"
		    "    fsimg cRf data.img -F exfat rootfs extra\n"
		    "    fsimg cWf data.img -F exfat -C esp . -C extra EFI\n"
		    "    fsimg cf disk.img -F qnx6 -C rootfs @METALOG\n"
		    "    fsimg cn -F exfat -R rootfs\n");
		return;
	}
	if (strcmp(mode, "x") == 0) {
		append(display, "    -C dir          Existing parent of the new extraction directory\n"
		    "                    (default the working directory)\n");
		append(display, "%s", help_compress_read);
		append(display, "    -E              Extract into the empty private -C directory itself\n");
		append(display, "%s", help_read_common);
		append(display, "    -k              Skip and count symbolic links and other unsupported\n"
		    "                    kinds, and omit names outside the profile\n");
		append(display, "%s%s%s", help_budgets, help_slice, help_memory);
		append(display, "    --mtree=file    Also write an mtree(5) manifest of the extracted\n"
		    "                    entries, digests and metadata to the new file\n");
		append(display, "    -O              Write one member's bytes to stdout\n");
		append(display, "    --salvage       Attempt the whole volume of a damaged image, with no\n"
		    "                    guarantees; implies -k. Any noticed loss exits 1\n"
		    "                    and retains the incomplete tree. A damaged foo\n"
		    "                    becomes foo.partial; a clean name is no proof\n");
		append(display, "%s%s", help_settings_read, help_policies);
		append(display, "    -v              Name each entry on stderr; -vv adds progress and\n"
		    "                    details\n");
		append(display, "%s%s", help_gzip_read, help_units);
		append(display, "Extracts into a new directory named after the image, such as ./boot for\n"
		    "boot.img, with private modes and without host timestamps. Symbolic links\n"
		    "and other unsupported kinds fail unless -k skips them. A --mtree manifest\n"
		    "records what the tree cannot hold, skipped entries included, for\n"
		    "fsimg c to rebuild the image from both, as the last example shows; an\n"
		    "omitted name has no line, so the rebuilt image lacks it.\n\n"
		    "examples:\n"
		    "    fsimg xf boot.img\n"
		    "    fsimg xf boot.img -C /tmp EFI/BOOT\n"
		    "    fsimg xEf boot.img -C ./empty-dir\n"
		    "    fsimg xkf rootfs.img --mtree=rootfs.mtree\n"
		    "    fsimg cf copy.img -F qnx6 -C rootfs @../rootfs.mtree\n"
		    "    fsimg xOf boot.img /EFI/BOOT/BOOTX64.EFI > BOOTX64.EFI\n");
		return;
	}
	append(display, "%s", help_compress_read);
	if (strcmp(mode, "W") == 0)
		append(display, "    -d              Also read initialized file data\n");
	append(display, "%s%s%s%s", help_read_common, help_budgets, help_slice, help_memory);
	if (strcmp(mode, "t") == 0)
		append(display, "    --no-recursion  List one level\n");
	append(display, "%s%s", help_settings_read, help_policies);
	if (strcmp(mode, "t") == 0)
		append(display, "    -v              Long listing; -vv adds details on stderr\n");
	else
		append(display, "    -v              Show capability, geometry and sandbox details on stderr\n");
	append(display, "%s%s", help_gzip_read, help_units);
	if (strcmp(mode, "t") == 0)
		append(display, "\nexamples:\n    fsimg tvf disk.img\n"
		    "    fsimg tf disk.img --no-recursion /EFI\n");
	else if (strcmp(mode, "W") == 0)
		append(display, "Checks the filesystem without repairing it.\n\n"
		    "example:\n    fsimg Wdf disk.img\n");
	else
		append(display, "\nexample:\n    fsimg if disk.img\n");
}

static void
metadata_fields(fsimg_cli_display_t *display, uint64_t fields)
{
	static const char *const names[] = {
		"creation time", "modification time", "access time", "attributes",
		"change time", "owner", "mode", "device number", "extra data"
	};
	bool first = true;

	for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if ((fields & (UINT64_C(1) << i)) == 0)
			continue;
		append(display, "%s%s", first ? "" : ", ", names[i]);
		first = false;
	}
}

static const char *
kind_name(uint64_t kind)
{
	switch (kind) {
	case FSIMG_ENTRY_FILE: return ("file");
	case FSIMG_ENTRY_DIRECTORY: return ("directory");
	case FSIMG_ENTRY_SYMLINK: return ("symlink");
	case FSIMG_ENTRY_FIFO: return ("fifo");
	case FSIMG_ENTRY_CHAR_DEVICE: return ("char_device");
	case FSIMG_ENTRY_BLOCK_DEVICE: return ("block_device");
	case FSIMG_ENTRY_SOCKET: return ("socket");
	}
	return ("unknown");
}

/* Name each known kind bit in ascending order, the FSIMG_ENTRY_* order. */
static void
entry_kinds(fsimg_cli_display_t *display, uint64_t kinds)
{
	uint64_t rest, kind;
	bool first = true;

	for (rest = kinds & FSIMG_ENTRY_KNOWN; rest != 0; rest &= rest - 1) {
		kind = rest & (~rest + 1);	/* the lowest remaining bit */
		append(display, "%s%s", first ? "" : ", ", kind_name(kind));
		first = false;
	}
}

static void
completion_notices(fsimg_cli_display_t *display)
{
	uint64_t losses = display->result->metadata_losses;
	uint64_t skipped = display->result->skipped_entries;
	uint64_t omitted = display->result->omitted_entries;
	uint64_t unmarked = display->unmarked_extra_data;
	const char *mode = display->options->mode;

	/* Examples are a stderr detail: -vv in c and x, whose -v is the entry
	 * stream.
	 */
	if (losses != 0)
		append(display, "fsimg: warning: %llu metadata field%s could not be preserved exactly%s\n",
		    (unsigned long long)losses, losses == 1 ? "" : "s",
		    (display->options->request.flags & FSIMG_JOB_VERBOSE) != 0 ? "" :
		    mode != NULL && (mode[0] == 'c' || mode[0] == 'x') ?
		    "; use -vv for examples" : "; use -v for examples");
	if (skipped != 0)
		append(display, "fsimg: warning: %llu %s skipped\n",
		    (unsigned long long)skipped, skipped == 1 ?
		    "entry of an unsupported kind was" :
		    "entries of unsupported kinds were");
	if (omitted != 0)
		append(display, "fsimg: warning: %llu %s omitted\n",
		    (unsigned long long)omitted, omitted == 1 ?
		    "entry with a name outside the profile was" :
		    "entries with names outside the profile were");
	if (unmarked != 0)
		append(display, "fsimg: note: %llu %s extra data not listed; "
		    "t -v marks %s\n", (unsigned long long)unmarked,
		    unmarked == 1 ? "entry carries" : "entries carry",
		    unmarked == 1 ? "it" : "them");
}

/* One salvage loss. A shortened file goes by the name it was created with,
 * which the library reports as its original path; the suffix is appended here,
 * after the excerpt, so a truncated path keeps it. A collision's path is the
 * entry's: the name taken can be that one or its .partial, a file or a directory.
 */
static void
salvage_example(fsimg_cli_display_t *display, const unsigned char *raw)
{
	static const struct {
		uint64_t	 kind;
		const char	*name;
		const char	*meaning;
	} kinds[] = {
		{ FSIMG_LOSS_DIRECTORY, "directory", "listing skipped: damaged" },
		{ FSIMG_LOSS_ENTRY, "entry", "entry skipped: damaged" },
		{ FSIMG_LOSS_SHORTENED, "shortened",
		    "shortened at the first noticed damage" },
		{ FSIMG_LOSS_SKIPPED, "skipped",
		    "skipped: no recoverable bytes, or its name is too long" },
		{ FSIMG_LOSS_COLLISION, "collision",
		    "skipped with any children: its output name is taken" }
	};
	const uint64_t fields = fsimg_load_le64(raw + FSIMG_WIRE_LOSS_FIELDS);
	const bool json = display->options->json;
	const bool truncated = fsimg_load_le64(raw + FSIMG_WIRE_LOSS_TRUNCATED) != 0;
	const char *suffix = fields == FSIMG_LOSS_SHORTENED ? ".partial" : "";
	const char *name = "unknown", *meaning = "unknown loss";

	for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
		if (kinds[i].kind == fields) {
			name = kinds[i].name;
			meaning = kinds[i].meaning;
		}
	}
	display->salvage_examples++;
	if (json)
		append(display, "{\"schema\":1,\"type\":\"salvage_loss\",\"kind\":\"%s\","
		    "\"path_truncated\":%s,\"path_excerpt\":\"", name,
		    truncated ? "true" : "false");
	else
		append(display, "fsimg: salvage: \"");
	escape_span(display, raw + FSIMG_WIRE_LOSS_PATH,
	    (size_t)fsimg_load_le64(raw + FSIMG_WIRE_LOSS_LENGTH),
	    json ? ESCAPE_JSON : ESCAPE_RENDERED, false, true, NULL);
	if (json)
		append(display, "%s\"}\n", suffix);
	else
		append(display, "%s\"%s: %s\n", suffix,
		    truncated ? " [path truncated]" : "", meaning);
}

/* The total of a partial extraction, and what its examples left out. */
static void
salvage_notice(fsimg_cli_display_t *display)
{
	uint64_t losses = display->result->salvage_losses;

	if (losses == 0)
		return;
	append(display, "fsimg: salvage: noticed %llu loss%s",
	    (unsigned long long)losses, losses == 1 ? "" : "es");
	if (losses > display->salvage_examples)
		append(display, "; %llu example%s omitted",
		    (unsigned long long)(losses - display->salvage_examples),
		    losses - display->salvage_examples == 1 ? "" : "s");
	append(display, "\n");
}

/* A UUID's sixteen bytes in textual order, as RFC 4122 groups them. */
static void
uuid_value(fsimg_cli_display_t *display, const unsigned char *uuid)
{
	for (unsigned i = 0; i < 16; i++)
		append(display, "%s%02x", i == 4 || i == 6 || i == 8 || i == 10 ?
		    "-" : "", uuid[i]);
}

/* JSON owner, mode, device number and extra-data mark, each null when its
 * field is absent.
 */
static void
posix_fields(fsimg_cli_display_t *display, const unsigned char *raw,
    uint64_t valid)
{
	if ((valid & FSIMG_META_OWNER) != 0)
		append(display, ",\"uid\":%llu,\"gid\":%llu",
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_ENTRY_UID),
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_ENTRY_GID));
	else
		append(display, ",\"uid\":null,\"gid\":null");
	if ((valid & FSIMG_META_MODE) != 0)
		append(display, ",\"mode\":%llu",
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_ENTRY_MODE));
	else
		append(display, ",\"mode\":null");
	if ((valid & FSIMG_META_DEVICE) != 0)
		append(display, ",\"dev_major\":%llu,\"dev_minor\":%llu",
		    (unsigned long long)fsimg_load_le64(raw +
		    FSIMG_WIRE_ENTRY_DEV_MAJOR),
		    (unsigned long long)fsimg_load_le64(raw +
		    FSIMG_WIRE_ENTRY_DEV_MINOR));
	else
		append(display, ",\"dev_major\":null,\"dev_minor\":null");
	append(display, ",\"extra_data\":%s",
	    (valid & FSIMG_META_EXTRA_DATA) != 0 ? "true" : "null");
}

static const char *
confinement_name(fsimg_confinement_t confinement)
{
	switch (confinement) {
	case FSIMG_CONFINEMENT_ACTIVE: return ("active");
	case FSIMG_CONFINEMENT_UNAVAILABLE: return ("unavailable");
	case FSIMG_CONFINEMENT_DISABLED: return ("disabled");
	case FSIMG_CONFINEMENT_UNKNOWN: return ("unknown");
	}
	return ("unknown");
}

static const char *
basis_name(uint64_t basis)
{
	switch (basis) {
	case FSIMG_TIME_UTC: return ("utc");
	case FSIMG_TIME_OFFSET: return ("known-offset");
	case FSIMG_TIME_WALL: return ("wall-clock");
	case FSIMG_TIME_PER_TIMESTAMP: return ("per-timestamp");
	}
	return ("unknown");
}

/* The scope a verification reached, from the VERIFY record itself, so cW's
 * verification of its staged image reports structural or payload reads.
 */
static const char *
verified_scope_name(fsimg_validation_scope_t scope)
{
	if (scope == FSIMG_VALIDATION_PAYLOAD)
		return ("initialized-payload");
	if (scope == FSIMG_VALIDATION_STRUCTURAL)
		return ("structural");
	return ("header");
}

static const char *
scope_name(const fsimg_cli_display_t *display)
{
	if (display->options->command == FSIMG_CLI_FORMATS)
		return ("capabilities");
	switch (display->options->request.kind) {
	case FSIMG_JOB_CREATE: return ("created");
	case FSIMG_JOB_PLAN: return ("planned");
	case FSIMG_JOB_LIST: case FSIMG_JOB_CAT: case FSIMG_JOB_EXTRACT:
		return ("selected-entry");
	default: break;
	}
	return (verified_scope_name(display->scope));
}

static void
timestamp(fsimg_cli_display_t *display, const unsigned char *raw, bool valid)
{
	if (!valid) {
		append(display, "null");
		return;
	}
	append(display, "{\"seconds\":\"%lld\",\"nanoseconds\":%llu,\"precision_ns\":",
	    (long long)fsimg_wire_get_signed64(raw + FSIMG_WIRE_TIME_SECONDS),
	    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_TIME_NANOSECONDS));
	uint_value(display, fsimg_load_le64(raw + FSIMG_WIRE_TIME_PRECISION));
	append(display, ",\"basis\":\"%s\",\"offset_minutes\":%lld}",
	    basis_name(fsimg_load_le64(raw + FSIMG_WIRE_TIME_BASIS)),
	    (long long)fsimg_wire_get_signed64(raw + FSIMG_WIRE_TIME_OFFSET));
}

static const char *
claim_name(uint64_t claim)
{
	switch (claim) {
	case FSIMG_CLAIM_FORMAT: return ("format");
	case FSIMG_CLAIM_UNSUPPORTED: return ("unsupported");
	case FSIMG_CLAIM_CORRUPT: return ("corrupt");
	case FSIMG_CLAIM_AMBIGUOUS: return ("ambiguous");
	default: return ("none");
	}
}

/*
 * A detail table of a record, printed without interpreting a name:
 * "name":"decimal" members of a JSON object, or one "name: value" line
 * each, the value in hexadecimal when hex is set. The protocol checked the
 * count and every name.
 */
static void
details_report(fsimg_cli_display_t *display, const unsigned char *raw,
    size_t count_offset, size_t table_offset, bool hex)
{
	uint64_t count = fsimg_load_le64(raw + count_offset);

	for (uint64_t i = 0; i < count; i++) {
		const unsigned char *detail = raw + table_offset +
		    i * FSIMG_WIRE_INFO_DETAIL_BYTES;
		uint64_t value = fsimg_load_le64(detail +
		    FSIMG_WIRE_INFO_DETAIL_NAME_BYTES);

		if (display->options->json) {
			if (i != 0)
				append(display, ",");
			string_value(display, (const char *)detail);
			append(display, ":");
			uint_value(display, value);
		} else {
			prose(display, (const char *)detail);
			append(display, hex ? ": 0x%08llx\n" : ": %llu\n",
			    (unsigned long long)value);
		}
	}
}

/*
 * The container line of the image report: its name, the disk it yields,
 * its chunk count and encodings, and its identifier when it has one; then
 * its header fields, words printed in hexadecimal.
 */
static void
container_report(fsimg_cli_display_t *display, const unsigned char *raw)
{
	static const unsigned char nil[16];
	const char *container = (const char *)raw + FSIMG_WIRE_IMAGE_CONTAINER;
	uint64_t chunks = fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_CHUNKS);

	if (display->options->json) {
		append(display, ",\"container\":");
		string_value(display, container);
		append(display, ",\"container_chunks\":");
		uint_value(display, chunks);
		append(display, ",\"container_codecs\":");
		string_value(display, (const char *)raw + FSIMG_WIRE_IMAGE_CODECS);
		append(display, ",\"container_guid\":");
		if (bcmp(raw + FSIMG_WIRE_IMAGE_CONTAINER_GUID, nil, sizeof(nil)) != 0) {
			append(display, "\"");
			uuid_value(display, raw + FSIMG_WIRE_IMAGE_CONTAINER_GUID);
			append(display, "\"");
		} else
			append(display, "null");
		append(display, ",\"container_details\":{");
		details_report(display, raw, FSIMG_WIRE_IMAGE_DETAIL_COUNT,
		    FSIMG_WIRE_IMAGE_DETAILS, true);
		append(display, "}");
		return;
	}
	append(display, "Container:    ");
	prose(display, container);
	append(display, ", ");
	byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_DISK));
	append(display, " disk in %llu chunk%s (", (unsigned long long)chunks,
	    chunks == 1 ? "" : "s");
	prose(display, (const char *)raw + FSIMG_WIRE_IMAGE_CODECS);
	append(display, ")");
	if (bcmp(raw + FSIMG_WIRE_IMAGE_CONTAINER_GUID, nil, sizeof(nil)) != 0) {
		append(display, ", ID ");
		uuid_value(display, raw + FSIMG_WIRE_IMAGE_CONTAINER_GUID);
	}
	append(display, "\n");
	details_report(display, raw, FSIMG_WIRE_IMAGE_DETAIL_COUNT,
	    FSIMG_WIRE_IMAGE_DETAILS, true);
}

/* A scheme's name as prose writes it, in capitals. */
static const char *
scheme_label(const char *scheme, char *label, size_t capacity)
{
	size_t i;

	for (i = 0; i + 1 < capacity && scheme[i] != '\0'; i++)
		label[i] = scheme[i] >= 'a' && scheme[i] <= 'z' ?
		    (char)(scheme[i] - 'a' + 'A') : scheme[i];
	label[i] = '\0';
	return (label);
}

/*
 * The layers around the volume, from the IMAGE record: the stack, the
 * compression, the container and, with a scheme, the disk and its table.
 * JSON emits one "stack" record; a disk without a selected volume carries
 * the reason.
 */
static void
image_report(fsimg_cli_display_t *display, const unsigned char *raw)
{
	const char *stack = (const char *)raw + FSIMG_WIRE_IMAGE_STACK;
	const char *scheme = (const char *)raw + FSIMG_WIRE_IMAGE_SCHEME;
	const char *compression = (const char *)raw +
	    FSIMG_WIRE_IMAGE_COMPRESSION;
	uint64_t flags = fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_FLAGS);
	uint64_t selected = fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_SELECTED);
	uint64_t missing = fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_MISSING);
	bool gpt = strcmp(scheme, "gpt") == 0;
	bool mbr = strcmp(scheme, "mbr") == 0;
	bool container = raw[FSIMG_WIRE_IMAGE_CONTAINER] != '\0';
	char label[8];

	if (display->options->json) {
		append(display, "{\"schema\":1,\"type\":\"stack\",\"stack\":");
		string_value(display, stack);
		append(display, ",\"compression\":");
		if (compression[0] != '\0')
			string_value(display, compression);
		else
			append(display, "null");
		if (container)
			container_report(display, raw);
		else
			append(display, ",\"container\":null,\"container_chunks\":null,"
			    "\"container_codecs\":null,\"container_guid\":null,"
			    "\"container_details\":null");
		append(display, ",\"scheme\":");
		if (scheme[0] != '\0')
			string_value(display, scheme);
		else
			append(display, "null");
		append(display, ",\"disk_bytes\":");
		uint_value(display, fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_DISK));
		append(display, ",\"missing_bytes\":");
		uint_value(display, missing);
		append(display, ",\"backup_missing\":%s", !gpt ? "null" :
		    missing != 0 ? "true" : "false");
		append(display, ",\"sector_bytes\":");
		if (scheme[0] != '\0')
			append(display, "%llu", (unsigned long long)
			    fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_SECTOR));
		else
			append(display, "null");
		append(display, ",\"disk_guid\":");
		if (gpt) {
			append(display, "\"");
			uuid_value(display, raw + FSIMG_WIRE_IMAGE_DISK_GUID);
			append(display, "\"");
		} else
			append(display, "null");
		append(display, ",\"mbr_disk_id\":");
		if (mbr)
			append(display, "%llu", (unsigned long long)
			    fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_DISK_ID));
		else
			append(display, "null");
		append(display, ",\"selected_partition\":");
		if (selected != 0)
			append(display, "%llu", (unsigned long long)selected);
		else
			append(display, "null");
		append(display, ",\"volume_selected\":%s,\"reason\":",
		    (flags & FSIMG_WIRE_IMAGE_UNSELECTED) != 0 ? "false" : "true");
		if ((flags & FSIMG_WIRE_IMAGE_UNSELECTED) != 0)
			string_value(display, (const char *)raw + FSIMG_WIRE_IMAGE_REASON);
		else
			append(display, "null");
		append(display, "}\n");
		return;
	}
	append(display, "Stack:        ");
	prose(display, stack[0] != '\0' ? stack : "none");
	append(display, "\nCompression:  %s\n",
	    compression[0] != '\0' ? compression : "none");
	if (container)
		container_report(display, raw);
	if (scheme[0] == '\0')
		return;
	append(display, "Scheme:       %s, %llu-byte sectors\nDisk size:    ",
	    scheme_label(scheme, label, sizeof(label)),
	    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_SECTOR));
	byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_DISK));
	if (missing != 0) {
		append(display, "\nMissing:      ");
		byte_size(display, missing);
		append(display, "%s", gpt ? ", backup table lost" : "");
	}
	if (gpt) {
		append(display, "\nDisk GUID:    ");
		uuid_value(display, raw + FSIMG_WIRE_IMAGE_DISK_GUID);
	} else if (mbr)
		append(display, "\nDisk ID:      0x%08llx", (unsigned long long)
		    fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_DISK_ID));
	append(display, "\n");
}

/* A JSON identifier: quoted text when the scheme has one, otherwise null. */
static void
optional_uuid(fsimg_cli_display_t *display, bool present,
    const unsigned char *raw)
{
	if (!present) {
		append(display, "null");
		return;
	}
	append(display, "\"");
	uuid_value(display, raw);
	append(display, "\"");
}

/* One used table slot; the selected one is marked. */
static void
partition(fsimg_cli_display_t *display, const unsigned char *raw)
{
	static const char *const claims[] = { "no filesystem", "",
	    "unsupported filesystem", "damaged filesystem", "ambiguous filesystem" };
	const char *type = (const char *)raw + FSIMG_WIRE_PARTITION_TYPE;
	const char *format_name = (const char *)raw + FSIMG_WIRE_PARTITION_FORMAT;
	const char *name = (const char *)raw + FSIMG_WIRE_PARTITION_NAME;
	const char *apm_type = (const char *)raw + FSIMG_WIRE_PARTITION_APM_TYPE;
	uint64_t index = fsimg_load_le64(raw + FSIMG_WIRE_PARTITION_INDEX);
	uint64_t claim = fsimg_load_le64(raw + FSIMG_WIRE_PARTITION_CLAIM);
	const char *scheme = (const char *)display->image + FSIMG_WIRE_IMAGE_SCHEME;
	bool gpt = strcmp(scheme, "gpt") == 0;
	bool mbr = strcmp(scheme, "mbr") == 0;
	bool apm = strcmp(scheme, "apm") == 0;
	uint64_t missing = fsimg_load_le64(raw + FSIMG_WIRE_PARTITION_MISSING);
	bool active = (fsimg_load_le64(raw + FSIMG_WIRE_PARTITION_FLAGS) &
	    FSIMG_WIRE_PARTITION_ACTIVE) != 0;
	bool selected = index == fsimg_load_le64(display->image + FSIMG_WIRE_IMAGE_SELECTED);
	char label[24];

	if (display->options->json) {
		append(display, "{\"schema\":1,\"type\":\"partition\",\"index\":%llu",
		    (unsigned long long)index);
		append(display, ",\"partition_type\":");
		if (type[0] != '\0')
			string_value(display, type);
		else
			append(display, "null");
		append(display, ",\"apm_type\":");
		if (apm)
			string_value(display, apm_type);
		else
			append(display, "null");
		append(display, ",\"type_guid\":");
		optional_uuid(display, gpt, raw + FSIMG_WIRE_PARTITION_TYPE_GUID);
		append(display, ",\"guid\":");
		optional_uuid(display, gpt, raw + FSIMG_WIRE_PARTITION_GUID);
		append(display, ",\"name\":");
		if (mbr)
			append(display, "null");
		else
			string_value(display, name);
		append(display, ",\"mbr_type\":");
		if (mbr)
			append(display, "%llu", (unsigned long long)fsimg_load_le64(raw +
			    FSIMG_WIRE_PARTITION_MBR_TYPE));
		else
			append(display, "null");
		append(display, ",\"active\":");
		if (mbr)
			append(display, "%s", active ? "true" : "false");
		else
			append(display, "null");
		append(display, ",\"offset_bytes\":");
		uint_value(display, fsimg_load_le64(raw + FSIMG_WIRE_PARTITION_OFFSET));
		append(display, ",\"length_bytes\":");
		uint_value(display, fsimg_load_le64(raw + FSIMG_WIRE_PARTITION_LENGTH));
		append(display, ",\"missing_bytes\":");
		uint_value(display, missing);
		append(display, ",\"filesystem_claim\":\"%s\",\"format\":", claim_name(claim));
		if (format_name[0] != '\0')
			string_value(display, format_name);
		else
			append(display, "null");
		append(display, ",\"selected\":%s}\n", selected ? "true" : "false");
		return;
	}
	snprintf(label, sizeof(label), "Partition %llu:", (unsigned long long)index);
	append(display, "%-13s ", label);
	if (apm)
		prose(display, apm_type);
	else if (type[0] != '\0')
		prose(display, type);
	else if (gpt)
		uuid_value(display, raw + FSIMG_WIRE_PARTITION_TYPE_GUID);
	else
		append(display, "type 0x%02llx", (unsigned long long)
		    fsimg_load_le64(raw + FSIMG_WIRE_PARTITION_MBR_TYPE));
	append(display, ", ");
	byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_PARTITION_LENGTH));
	append(display, " at ");
	byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_PARTITION_OFFSET));
	if (missing != 0) {
		append(display, ", missing ");
		byte_size(display, missing);
	}
	append(display, ", ");
	prose(display, claim == FSIMG_CLAIM_FORMAT ? format_name : claims[claim]);
	if (name[0] != '\0') {
		append(display, ", name ");
		string_value(display, name);
	}
	if (gpt) {
		append(display, ", GUID ");
		uuid_value(display, raw + FSIMG_WIRE_PARTITION_GUID);
	}
	append(display, "%s%s\n", active ? ", active" : "", selected ? ", selected" : "");
}

/* The allocation unit's name in human output: QNX filesystems, HFS Plus,
 * EROFS and APFS allocate in blocks, the other formats in clusters. JSON
 * keeps one field name. The frame decoder checks that a wire format name is
 * terminated. A new block-based format joins this list.
 */
static bool
format_counts_blocks(const char *format)
{
	return (strcmp(format, "qnx4") == 0 || strcmp(format, "qnx6") == 0 ||
	    strcmp(format, "hfsplus") == 0 || strcmp(format, "hfsx") == 0 ||
	    strcmp(format, "erofs") == 0 || strcmp(format, "apfs") == 0);
}

/* The volume's named details in the driver's order, values in decimal. */
static void
volume_details(fsimg_cli_display_t *display, const unsigned char *raw)
{
	details_report(display, raw, FSIMG_WIRE_INFO_DETAIL_COUNT,
	    FSIMG_WIRE_INFO_DETAILS, false);
}

/*
 * The volume's named texts in the driver's order, printed without
 * interpreting a name: "name":"value" members of a JSON object, or one
 * "name: "value"" line each. A value is escaped as any text is, so no
 * control character reaches a terminal. The protocol checked the count and
 * every name.
 */
static void
volume_texts(fsimg_cli_display_t *display, const unsigned char *raw)
{
	uint64_t count = fsimg_load_le64(raw + FSIMG_WIRE_INFO_TEXT_COUNT);

	for (uint64_t i = 0; i < count; i++) {
		const unsigned char *text = raw + FSIMG_WIRE_INFO_TEXTS +
		    i * FSIMG_WIRE_INFO_TEXT_BYTES;
		const char *value = (const char *)text +
		    FSIMG_WIRE_INFO_DETAIL_NAME_BYTES;

		if (display->options->json) {
			if (i != 0)
				append(display, ",");
			string_value(display, (const char *)text);
			append(display, ":");
		} else {
			prose(display, (const char *)text);
			append(display, ": ");
		}
		string_value(display, value);
		if (!display->options->json)
			append(display, "\n");
	}
}

static void
volume(fsimg_cli_display_t *display, const unsigned char *raw)
{
	uint64_t valid = fsimg_load_le64(raw + FSIMG_WIRE_INFO_VALID);
	char format_name[16];
	bool json = display->options->json;

	if (json) {
		/* The stack and compression are the IMAGE record's. */
		append(display, "{\"schema\":1,\"type\":\"info\",\"stack\":");
		string_value(display, (const char *)display->image + FSIMG_WIRE_IMAGE_STACK);
		append(display, ",\"compression\":");
		if (display->image[FSIMG_WIRE_IMAGE_COMPRESSION] != '\0')
			string_value(display, (const char *)display->image +
			    FSIMG_WIRE_IMAGE_COMPRESSION);
		else
			append(display, "null");
		append(display, ",\"format\":");
		string_value(display, (const char *)raw + FSIMG_WIRE_INFO_FORMAT);
		append(display, ",\"profile\":");
		string_value(display, (const char *)raw + FSIMG_WIRE_INFO_PROFILE);
		append(display, ",\"label\":");
		if ((valid & FSIMG_VOLUME_LABEL) != 0)
			string_value(display, (const char *)raw + FSIMG_WIRE_INFO_LABEL);
		else
			append(display, "null");
		append(display, ",\"mountpoint\":");
		if ((valid & FSIMG_VOLUME_MOUNTPOINT) != 0)
			string_value(display,
			    (const char *)raw + FSIMG_WIRE_INFO_MOUNTPOINT);
		else
			append(display, "null");
		append(display, ",\"uuid\":");
		if ((valid & FSIMG_VOLUME_UUID) != 0) {
			append(display, "\"");
			uuid_value(display, raw + FSIMG_WIRE_INFO_UUID);
			append(display, "\"");
		} else
			append(display, "null");
		append(display, ",\"volume_bytes\":");
		uint_value(display, fsimg_load_le64(raw + FSIMG_WIRE_INFO_VOLUME));
		append(display, ",\"missing_bytes\":");
		uint_value(display, fsimg_load_le64(raw + FSIMG_WIRE_INFO_MISSING));
		append(display, ",\"allocation_units\":");
		uint_value(display, fsimg_load_le64(raw + FSIMG_WIRE_INFO_UNITS));
		append(display, ",\"free_bytes\":");
		if ((valid & FSIMG_VOLUME_FREE) != 0)
			uint_value(display, fsimg_load_le64(raw + FSIMG_WIRE_INFO_FREE));
		else
			append(display, "null");
		append(display, ",\"sector_bytes\":%llu,\"cluster_bytes\":%llu,"
		    "\"capabilities\":%llu,\"time_basis\":\"%s\",\"validation_scope\":\"header\","
		    "\"entry_count\":null,\"clean_flag\":%s,\"io_error_flag\":%s,"
		    "\"details\":{",
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_INFO_SECTOR),
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_INFO_CLUSTER),
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_INFO_CAPABILITIES),
		    basis_name(fsimg_load_le64(raw + FSIMG_WIRE_INFO_TIME_BASIS)),
		    fsimg_load_le64(raw + FSIMG_WIRE_INFO_CLEAN) ? "true" : "false",
		    fsimg_load_le64(raw + FSIMG_WIRE_INFO_IO_ERROR) ? "true" : "false");
		volume_details(display, raw);
		append(display, "},\"texts\":{");
		volume_texts(display, raw);
		append(display, "}}\n");
		return;
	}
	append(display, "Format:       ");
	bcopy(raw + FSIMG_WIRE_INFO_FORMAT, format_name, sizeof(format_name));
	format_name[sizeof(format_name) - 1] = '\0';
	for (size_t i = 0; format_name[i] != '\0'; i++) {
		if (format_name[i] >= 'a' && format_name[i] <= 'z')
			format_name[i] = (char)(format_name[i] - 'a' + 'A');
	}
	prose(display, format_name);
	append(display, "\nLabel:        ");
	if ((valid & FSIMG_VOLUME_LABEL) != 0)
		string_value(display, (const char *)raw + FSIMG_WIRE_INFO_LABEL);
	else
		append(display, "unknown");
	if ((valid & FSIMG_VOLUME_MOUNTPOINT) != 0) {
		append(display, "\nMountpoint:   ");
		string_value(display, (const char *)raw + FSIMG_WIRE_INFO_MOUNTPOINT);
	}
	if ((valid & FSIMG_VOLUME_UUID) != 0) {
		append(display, "\nUUID:         ");
		uuid_value(display, raw + FSIMG_WIRE_INFO_UUID);
	}
	append(display, "\nVolume size:  ");
	byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_INFO_VOLUME));
	if (fsimg_load_le64(raw + FSIMG_WIRE_INFO_MISSING) != 0) {
		append(display, "\nMissing:      ");
		byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_INFO_MISSING));
	}
	append(display, "\nSector size:  ");
	byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_INFO_SECTOR));
	append(display, format_counts_blocks((const char *)raw +
	    FSIMG_WIRE_INFO_FORMAT) ? "\nBlock size:   " : "\nCluster size: ");
	byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_INFO_CLUSTER));
	append(display, "\nFree space:   ");
	if ((valid & FSIMG_VOLUME_FREE) != 0)
		byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_INFO_FREE));
	else
		append(display, "unknown (not scanned)");
	append(display, "\nValidation:   header only\nTime basis:   %s\nProfile:      ",
	    basis_name(fsimg_load_le64(raw + FSIMG_WIRE_INFO_TIME_BASIS)));
	prose(display, (const char *)raw + FSIMG_WIRE_INFO_PROFILE);
	append(display, "\nCapabilities: read%s%s\n",
	    (fsimg_load_le64(raw + FSIMG_WIRE_INFO_CAPABILITIES) & FSIMG_CAP_WRITE) != 0 ? ", write" : "",
	    (fsimg_load_le64(raw + FSIMG_WIRE_INFO_CAPABILITIES) & FSIMG_CAP_VERIFY) != 0 ? ", verify" : "");
	volume_details(display, raw);
	volume_texts(display, raw);
}

/*
 * The plan record. output_bytes is the image's length, or with a container
 * or compression the most its encoding can take; padding_bytes the zeros
 * the container's granularity added to the disk; codec the compression
 * library the image depends on, so a reproducible build can name it. The
 * inode line appears only for a format whose inode table bounds its files,
 * and the root line only for one with a fixed root directory (FAT12/16).
 */
static void
plan(fsimg_cli_display_t *display, const unsigned char *raw)
{
	static const unsigned offsets[] = { FSIMG_WIRE_PLAN_VOLUME, FSIMG_WIRE_PLAN_PAYLOAD,
	    FSIMG_WIRE_PLAN_INITIALIZED, FSIMG_WIRE_PLAN_ALLOCATED, FSIMG_WIRE_PLAN_METADATA,
	    FSIMG_WIRE_PLAN_FREE, FSIMG_WIRE_PLAN_ENTRIES, FSIMG_WIRE_PLAN_LOSSES,
	    FSIMG_WIRE_PLAN_SCRATCH, FSIMG_WIRE_PLAN_OUTPUT, FSIMG_WIRE_PLAN_PADDING,
	    FSIMG_WIRE_PLAN_UNITS, FSIMG_WIRE_PLAN_INODES, FSIMG_WIRE_PLAN_FREE_INODES,
	    FSIMG_WIRE_PLAN_ROOT };
	static const char *const keys[] = { "volume_bytes", "payload_bytes", "initialized_bytes",
	    "allocated_bytes", "metadata_bytes", "free_bytes", "entries", "metadata_losses",
	    "scratch_observed_bytes", "output_bytes", "padding_bytes", "allocation_units",
	    "inode_capacity", "free_inodes", "root_entries" };
	const char *codec = (const char *)raw + FSIMG_WIRE_PLAN_CODEC;
	uint64_t padding = fsimg_load_le64(raw + FSIMG_WIRE_PLAN_PADDING);
	uint64_t inodes = fsimg_load_le64(raw + FSIMG_WIRE_PLAN_INODES);
	uint64_t root = fsimg_load_le64(raw + FSIMG_WIRE_PLAN_ROOT);
	bool blocks;

	_Static_assert(sizeof(offsets) / sizeof(offsets[0]) ==
	    sizeof(keys) / sizeof(keys[0]), "each plan field has one JSON key");

	if (display->options->json) {
		append(display, "{\"schema\":1,\"type\":\"plan\",\"format\":");
		string_value(display, (const char *)raw + FSIMG_WIRE_PLAN_FORMAT);
		for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
			append(display, ",\"%s\":", keys[i]);
			uint_value(display, fsimg_load_le64(raw + offsets[i]));
		}
		append(display, ",\"codec\":");
		if (codec[0] != '\0')
			string_value(display, codec);
		else
			append(display, "null");
		append(display, ",\"sector_bytes\":%llu,\"cluster_bytes\":%llu,"
		    "\"future_resource_estimates\":null,\"source_device_open_exclusion\":false}\n",
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_PLAN_SECTOR),
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_PLAN_CLUSTER));
	} else {
		append(display, "Format:       ");
		prose(display, (const char *)raw + FSIMG_WIRE_PLAN_FORMAT);
		append(display, "\nVolume size:  ");
		byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_PLAN_VOLUME));
		append(display, "\nFile data:    ");
		byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_PLAN_PAYLOAD));
		append(display, "\nMetadata:     ");
		byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_PLAN_METADATA));
		append(display, "\nFree space:   ");
		byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_PLAN_FREE));
		append(display, "\nSector size:  ");
		byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_PLAN_SECTOR));
		blocks = format_counts_blocks((const char *)raw +
		    FSIMG_WIRE_PLAN_FORMAT);
		append(display, blocks ? "\nBlock size:   " : "\nCluster size: ");
		byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_PLAN_CLUSTER));
		append(display, blocks ? "\nBlocks:       %llu" : "\nClusters:     %llu",
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_PLAN_UNITS));
		if (inodes != 0)
			append(display, "\nInodes:       %llu (%llu free)",
			    (unsigned long long)inodes, (unsigned long long)
			    fsimg_load_le64(raw + FSIMG_WIRE_PLAN_FREE_INODES));
		if (root != 0)
			append(display, "\nRoot entries: %llu", (unsigned long long)root);
		append(display, "\nEntries:      %llu\nScratch used: ",
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_PLAN_ENTRIES));
		byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_PLAN_SCRATCH));
		append(display, "\nImage size:   %s",
		    display->image[FSIMG_WIRE_IMAGE_CONTAINER] != '\0' ? "at most " : "");
		byte_size(display, fsimg_load_le64(raw + FSIMG_WIRE_PLAN_OUTPUT));
		if (padding != 0) {
			append(display, "\nPadding:      ");
			byte_size(display, padding);
		}
		if (codec[0] != '\0') {
			append(display, "\nCodec:        ");
			prose(display, codec);
		}
		append(display, "\n");
	}
}

/*
 * "YYYY-MM-DD HH:MM:SS" of seconds since 1970-01-01 in the proleptic
 * Gregorian calendar, with no locale or host timezone. Days are counted from
 * 0000-03-01 in 400-year eras of 146097 days, so leap days fall at the end
 * of each counted year and the month lengths follow a fixed pattern.
 */
static void
civil_time(int64_t seconds, char *text, size_t capacity)
{
	int64_t days, era, year;
	int64_t day_of_era, year_of_era, day_of_year, month_index;
	int64_t second_of_day;
	unsigned month, day;

	days = seconds / 86400;
	second_of_day = seconds % 86400;
	if (second_of_day < 0) {
		second_of_day += 86400;
		days--;
	}
	days += 719468;
	era = (days >= 0 ? days : days - 146096) / 146097;
	day_of_era = days - era * 146097;
	year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 -
	    day_of_era / 146096) / 365;
	day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 -
	    year_of_era / 100);
	month_index = (5 * day_of_year + 2) / 153;
	day = (unsigned)(day_of_year - (153 * month_index + 2) / 5 + 1);
	month = (unsigned)(month_index < 10 ? month_index + 3 : month_index - 9);
	year = year_of_era + era * 400 + (month <= 2 ? 1 : 0);
	snprintf(text, capacity, "%04lld-%02u-%02u %02u:%02u:%02u", (long long)year,
	    month, day, (unsigned)(second_of_day / 3600),
	    (unsigned)(second_of_day % 3600 / 60), (unsigned)(second_of_day % 60));
}

/* The -v listing's columns before the name: the kind and nine permission
 * characters, or nine '?' when the format stores no mode, then '@' when the
 * entry has extra data, in place of the space that otherwise separates the
 * mode from the size, so a line's layout is the same either way; the logical
 * length of a file or link, a device's "major, minor" as ls shows it, or
 * '-'; and the modification time, or '-'.
 * Unknown-offset times encode their calendar fields as UTC seconds, so one
 * conversion serves every basis.
 */
static void
long_listing_columns(fsimg_cli_display_t *display, const unsigned char *raw)
{
	static const char permissions[] = "rwxrwxrwx";
	uint64_t valid = fsimg_load_le64(raw + FSIMG_WIRE_ENTRY_VALID);
	uint64_t kind = fsimg_load_le64(raw + FSIMG_WIRE_ENTRY_KIND);
	uint64_t mode = fsimg_load_le64(raw + FSIMG_WIRE_ENTRY_MODE);
	char column[40];	/* each column in turn; the widest is a time */

	switch (kind) {
	case FSIMG_ENTRY_FILE: column[0] = '-'; break;
	case FSIMG_ENTRY_DIRECTORY: column[0] = 'd'; break;
	case FSIMG_ENTRY_SYMLINK: column[0] = 'l'; break;
	case FSIMG_ENTRY_FIFO: column[0] = 'p'; break;
	case FSIMG_ENTRY_CHAR_DEVICE: column[0] = 'c'; break;
	case FSIMG_ENTRY_BLOCK_DEVICE: column[0] = 'b'; break;
	case FSIMG_ENTRY_SOCKET: column[0] = 's'; break;
	default: column[0] = '?'; break;
	}
	for (unsigned i = 0; i < 9; i++) {
		if ((valid & FSIMG_META_MODE) == 0)
			column[1 + i] = '?';
		else
			column[1 + i] = (mode & (0400u >> i)) != 0 ? permissions[i] : '-';
	}
	column[10] = (valid & FSIMG_META_EXTRA_DATA) != 0 ? '@' : ' ';
	column[11] = '\0';
	append(display, "%s", column);
	if (kind == FSIMG_ENTRY_FILE || kind == FSIMG_ENTRY_SYMLINK)
		append(display, "%12llu ",
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_ENTRY_LENGTH));
	else if ((valid & FSIMG_META_DEVICE) != 0) {
		/* Validation bounded both words to 32 bits, so the pair fits. */
		snprintf(column, sizeof(column), "%llu, %llu",
		    (unsigned long long)fsimg_load_le64(raw +
		    FSIMG_WIRE_ENTRY_DEV_MAJOR),
		    (unsigned long long)fsimg_load_le64(raw +
		    FSIMG_WIRE_ENTRY_DEV_MINOR));
		append(display, "%12s ", column);
	} else
		append(display, "%12s ", "-");
	if ((valid & FSIMG_META_MODIFIED) != 0) {
		civil_time(fsimg_wire_get_signed64(raw + FSIMG_WIRE_ENTRY_MODIFIED +
		    FSIMG_WIRE_TIME_SECONDS), column, sizeof(column));
		append(display, "%s ", column);
	} else
		append(display, "%-19s ", "-");
}

static void
entry_start(fsimg_cli_display_t *display, const unsigned char *raw)
{
	uint64_t valid = fsimg_load_le64(raw + FSIMG_WIRE_ENTRY_VALID);
	uint64_t kind = fsimg_load_le64(raw + FSIMG_WIRE_ENTRY_KIND);

	/* Human listings mark a link with @, a FIFO with | and a socket with
	 * =, as ls -F does; like ls -F, they leave a device unmarked.
	 */
	display->entry_marker = kind == FSIMG_ENTRY_SYMLINK ? "@" :
	    kind == FSIMG_ENTRY_FIFO ? "|" :
	    kind == FSIMG_ENTRY_SOCKET ? "=" : "";
	if (display->options->json) {
		append(display, "{\"schema\":1,\"type\":\"entry\",\"kind\":\"%s\",\"size_bytes\":",
		    kind_name(kind));
		uint_value(display, fsimg_load_le64(raw + FSIMG_WIRE_ENTRY_LENGTH));
		append(display, ",\"metadata_valid\":%llu,\"attributes\":%llu,\"created\":",
		    (unsigned long long)valid,
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_ENTRY_ATTRIBUTES));
		timestamp(display, raw + FSIMG_WIRE_ENTRY_CREATED, (valid & FSIMG_META_CREATED) != 0);
		append(display, ",\"modified\":");
		timestamp(display, raw + FSIMG_WIRE_ENTRY_MODIFIED, (valid & FSIMG_META_MODIFIED) != 0);
		append(display, ",\"accessed\":");
		timestamp(display, raw + FSIMG_WIRE_ENTRY_ACCESSED, (valid & FSIMG_META_ACCESSED) != 0);
		append(display, ",\"changed\":");
		timestamp(display, raw + FSIMG_WIRE_ENTRY_CHANGED, (valid & FSIMG_META_CHANGED) != 0);
		posix_fields(display, raw, valid);
		append(display, ",\"path\":\"");
	} else {
		/* Only t -v adds the long columns; c -v and x -v name
		 * entries in the default listing form. Plain t shows no mark,
		 * so it counts what -v would have marked.
		 */
		if (display->options->request.kind == FSIMG_JOB_LIST) {
			if (display->options->verbosity != 0)
				long_listing_columns(display, raw);
			else if ((valid & FSIMG_META_EXTRA_DATA) != 0)
				display->unmarked_extra_data++;
		}
		append(display, "\"");
	}
	display->entry_open = true;
}

/* The value of the volume detail name, or 0 when the volume has none. The
 * protocol checked the count and every name.
 */
static uint64_t
volume_detail(const fsimg_cli_display_t *display, const char *name)
{
	uint64_t count = fsimg_load_le64(display->volume +
	    FSIMG_WIRE_INFO_DETAIL_COUNT);

	for (uint64_t i = 0; i < count; i++) {
		const unsigned char *detail = display->volume +
		    FSIMG_WIRE_INFO_DETAILS + i * FSIMG_WIRE_INFO_DETAIL_BYTES;

		if (strcmp((const char *)detail, name) == 0)
			return (fsimg_load_le64(detail +
			    FSIMG_WIRE_INFO_DETAIL_NAME_BYTES));
	}
	return (0);
}

/* An ImageFS result also counts, when nonzero, the records no entry
 * delivers, the boot or script references naming an omitted entry, and
 * those whose inode word a shadowed record also carries.
 */
static void
ifs_counts(fsimg_cli_display_t *display)
{
	uint64_t shadowed, references, shadowed_references;

	if (strcmp((const char *)display->volume + FSIMG_WIRE_INFO_FORMAT,
	    "ifs") != 0)
		return;
	shadowed = volume_detail(display, "shadowed");
	references = volume_detail(display, "omitted_references");
	shadowed_references = volume_detail(display, "shadowed_references");
	if (shadowed != 0)
		append(display, ", %llu shadowed record%s",
		    (unsigned long long)shadowed, shadowed == 1 ? "" : "s");
	if (references != 0)
		append(display, ", %llu boot or script %s",
		    (unsigned long long)references, references == 1 ?
		    "reference to an omitted entry" :
		    "references to omitted entries");
	if (shadowed_references != 0)
		append(display, ", %llu boot or script %s",
		    (unsigned long long)shadowed_references,
		    shadowed_references == 1 ?
		    "reference matching a shadowed record" :
		    "references matching shadowed records");
}

/*
 * The length of the unverified list's leading entry when it is the
 * compression's, qualified by its name ("xz:check"), else zero.
 */
static size_t
unverified_compression(const char *unverified, const char *compression)
{
	size_t name = strlen(compression);

	if (name == 0 || strncmp(unverified, compression, name) != 0 ||
	    unverified[name] != ':')
		return (0);
	return (strcspn(unverified, ","));
}

static void
verification(fsimg_cli_display_t *display, const unsigned char *raw)
{
	static const char *const keys[] = { "files", "directories", "logical_bytes",
	    "initialized_bytes_read", "allocated_clusters", "free_clusters", "bad_clusters" };
	const unsigned char *image = display->image;
	const char *scheme = (const char *)image + FSIMG_WIRE_IMAGE_SCHEME;
	const char *container_name = (const char *)image + FSIMG_WIRE_IMAGE_CONTAINER;
	const char *unverified = (const char *)image + FSIMG_WIRE_IMAGE_UNVERIFIED;
	const char *compression = (const char *)image +
	    FSIMG_WIRE_IMAGE_COMPRESSION;
	const char *fields;
	char label[8];
	size_t qualified;
	uint64_t checked = fsimg_load_le64(image + FSIMG_WIRE_IMAGE_CHECKED);
	uint64_t selected = fsimg_load_le64(image + FSIMG_WIRE_IMAGE_SELECTED);
	bool layers, table, container;

	/* A partition table is verified only when the selection read it. */
	layers = (fsimg_load_le64(image + FSIMG_WIRE_IMAGE_FLAGS) &
	    FSIMG_WIRE_IMAGE_VERIFIED) != 0;
	table = layers && scheme[0] != '\0';
	container = layers && container_name[0] != '\0';
	if (display->options->json) {
		append(display, "{\"schema\":1,\"type\":\"verify\",\"complete\":%s,\"validation_scope\":\"%s\"",
		    unverified[0] == '\0' ? "true" : "false",
		    verified_scope_name(display->scope));
		for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
			append(display, ",\"%s\":", keys[i]);
			uint_value(display, fsimg_load_le64(raw + FSIMG_WIRE_VERIFY_FILES + i * 8));
		}
		append(display, ",\"container\":");
		if (container)
			string_value(display, container_name);
		else
			append(display, "null");
		append(display, ",\"unverified\":");
		if (unverified[0] != '\0')
			string_value(display, unverified);
		else
			append(display, "null");
		append(display, ",\"scheme\":");
		if (table)
			string_value(display, scheme);
		else
			append(display, "null");
		append(display, ",\"partitions_checked\":");
		if (table)
			append(display, "%llu", (unsigned long long)checked);
		else
			append(display, "null");
		append(display, ",\"partition\":");
		if (selected != 0)
			append(display, "%llu", (unsigned long long)selected);
		else
			append(display, "null");
		append(display, "}\n");
	} else {
		path_excerpt(display, display->options->image);
		/* "image": [xz compression (incomplete: ...),] [dmg container,]
		 * [GPT partition table (2 partitions) and partition 1]
		 * filesystem structure verified (...). The unverified list
		 * starts with the compression's entry, qualified by its name,
		 * when its members lacked their check; the container's own
		 * fields follow.
		 */
		append(display, ":");
		qualified = unverified_compression(unverified, compression);
		fields = unverified + qualified;
		if (fields[0] == ',')
			fields++;
		if (qualified != 0) {
			append(display, " ");
			prose(display, compression);
			append(display, " compression (incomplete: ");
			escape_span(display, unverified, qualified,
			    ESCAPE_HUMAN, false, true, NULL);
			append(display, " unverified),");
		}
		if (container) {
			append(display, " ");
			prose(display, container_name);
			append(display, " container");
			if (fields[0] != '\0') {
				append(display, " (incomplete: fields ");
				prose(display, fields);
				append(display, " unverified)");
			}
			append(display, ",");
		}
		if (table)
			append(display, " %s partition table (%llu partition%s) and partition %llu",
			    scheme_label(scheme, label, sizeof(label)),
			    (unsigned long long)checked, checked == 1 ? "" : "s",
			    (unsigned long long)selected);
		append(display, " filesystem structure%s verified (%llu files, %llu directories",
		    display->scope == FSIMG_VALIDATION_PAYLOAD ? " and initialized file data" : "",
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_VERIFY_FILES),
		    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_VERIFY_DIRECTORIES));
		ifs_counts(display);
		append(display, ")\n");
	}
}

static void
sizes(fsimg_cli_display_t *display, uint32_t mask)
{
	bool first = true;

	append(display, "[");
	for (unsigned shift = 0; shift < 32; shift++) {
		if ((mask & (UINT32_C(1) << shift)) == 0)
			continue;
		append(display, "%s%u", first ? "" : ",", UINT32_C(1) << shift);
		first = false;
	}
	append(display, "]");
}

static void
format(fsimg_cli_display_t *display, const fsimg_format_info_t *info)
{
	if (display->options->json) {
		append(display, "{\"schema\":1,\"type\":\"format\",\"kind\":\"filesystem\","
		    "\"name\":");
		string_value(display, info->name);
		append(display, ",\"profile\":");
		string_value(display, info->profile);
		append(display, ",\"capabilities\":%u,\"entry_kinds\":%u,\"metadata_fields\":%u,"
		    "\"max_label_bytes\":%u,\"max_link_target_bytes\":%u,"
		    "\"write_settings\":%u,\"read_settings\":%u,"
		    "\"max_file_bytes\":",
		    info->capabilities, info->entry_kinds, info->metadata_fields,
		    info->max_label_bytes, info->max_link_target_bytes,
		    info->write_settings, info->read_settings);
		uint_value(display, info->max_file_bytes);
		append(display, ",\"max_volume_bytes\":");
		uint_value(display, info->max_volume_bytes);
		append(display, ",\"max_name_utf16_units\":%u,\"sector_bytes\":", info->max_name_utf16_units);
		sizes(display, info->sector_size_mask);
		append(display, ",\"read_cluster_bytes\":");
		sizes(display, info->allocation_unit_size_mask);
		append(display, ",\"write_cluster_bytes\":");
		sizes(display, info->write_allocation_unit_size_mask);
		append(display, ",\"codecs\":");
		if (info->codecs[0] != '\0')
			string_value(display, info->codecs);
		else
			append(display, "null");
		append(display, "}\n");
	} else {
		append(display, "%-7s  %-4s  %-5s  %s\n", info->name,
		    (info->capabilities & FSIMG_CAP_READ) != 0 ? "yes" : "no",
		    (info->capabilities & FSIMG_CAP_WRITE) != 0 ? "yes" : "no",
		    (info->capabilities & FSIMG_CAP_VERIFY) != 0 ? "yes" : "no");
	}
}

/* One scheme, container or compression: its kind, support, the codecs its
 * chunks use and the keys of its settings, which -o qualifies with its name.
 * A layer that depends on a codec library names that library's version on a
 * second line, since compressed bytes reproduce only under one version.
 */
static void
layer(fsimg_cli_display_t *display, const fsimg_layer_info_t *info)
{
	static const char *const kinds[] = { [FSIMG_LAYER_SCHEME] = "scheme",
	    [FSIMG_LAYER_CONTAINER] = "container",
	    [FSIMG_LAYER_COMPRESSION] = "compression" };
	const char *kind;
	size_t length;

	kind = (unsigned)info->kind < sizeof(kinds) / sizeof(kinds[0]) &&
	    kinds[info->kind] != NULL ? kinds[info->kind] : "unknown";
	if (display->options->json) {
		append(display, "{\"schema\":1,\"type\":\"format\",\"kind\":\"%s\","
		    "\"name\":", kind);
		string_value(display, info->name);
		append(display, ",\"suffix\":");
		if (info->suffix[0] != '\0')
			string_value(display, info->suffix);
		else
			append(display, "null");
		append(display, ",\"capabilities\":%u,\"settings\":[",
		    info->capabilities);
		for (const char *key = info->settings; *key != '\0'; key += length) {
			if (*key == ',')
				key++;
			length = strcspn(key, ",");
			append(display, "%s\"%.*s\"", key == info->settings ? "" : ",",
			    (int)length, key);
		}
		append(display, "],\"codecs\":");
		if (info->codecs[0] != '\0')
			string_value(display, info->codecs);
		else
			append(display, "null");
		append(display, ",\"codec_version\":");
		if (info->codec_version[0] != '\0')
			string_value(display, info->codec_version);
		else
			append(display, "null");
		append(display, "}\n");
		return;
	}
	append(display, "%-7s  %-11s  %-4s  %-5s  %-6s  %-15s  %s\n", info->name,
	    kind, (info->capabilities & FSIMG_CAP_READ) != 0 ? "yes" : "no",
	    (info->capabilities & FSIMG_CAP_WRITE) != 0 ? "yes" : "no",
	    (info->capabilities & FSIMG_CAP_VERIFY) != 0 ? "yes" : "no",
	    info->codecs[0] != '\0' ? info->codecs : "-",
	    info->settings[0] != '\0' ? info->settings : "-");
	if (info->codec_version[0] != '\0')
		append(display, "%-7s  %-11s  %s\n", "", "", info->codec_version);
}

static void
format_details(fsimg_cli_display_t *display, const fsimg_format_info_t *info)
{
	const char *unit;

	append(display, "%s:\n  Profile: ", info->name);
	prose(display, info->profile);
	append(display, "\n  Maximum file size: ");
	byte_size(display, info->max_file_bytes);
	append(display, "\n  Maximum volume size: ");
	byte_size(display, info->max_volume_bytes);
	append(display, "\n  Maximum name: %u UTF-16 units\n  Sector sizes (bytes): ", info->max_name_utf16_units);
	sizes(display, info->sector_size_mask);
	unit = format_counts_blocks(info->name) ? "block" : "cluster";
	append(display, "\n  Read %s sizes (bytes): ", unit);
	sizes(display, info->allocation_unit_size_mask);
	append(display, "\n  Write %s sizes (bytes): ", unit);
	sizes(display, info->write_allocation_unit_size_mask);
	append(display, "\n  Entry kinds: ");
	entry_kinds(display, info->entry_kinds);
	append(display, "\n  Metadata: ");
	metadata_fields(display, info->metadata_fields);
	if (info->max_label_bytes != 0)
		append(display, "\n  Maximum label: %u bytes", info->max_label_bytes);
	else
		append(display, "\n  Maximum label: none");
	if (info->max_link_target_bytes != 0)
		append(display, "\n  Maximum link target: %u bytes\n",
		    info->max_link_target_bytes);
	else
		append(display, "\n  Maximum link target: none\n");
	if (info->codecs[0] != '\0')
		append(display, "  Compression: %s\n", info->codecs);
}

static void
limits(fsimg_cli_display_t *display)
{
	const fsimg_worker_request_t *r = &display->options->request;

	append(display, "\"limits\":{\"memory_bytes\":\"%llu\",\"scratch_bytes\":\"%llu\","
	    "\"spool_bytes\":\"%llu\","
	    "\"entries\":\"%llu\",\"depth\":\"%u\",\"path_bytes\":\"%u\",\"fds\":\"%u\","
	    "\"output_bytes\":\"%llu\",\"work\":\"%llu\",\"seconds\":\"%llu\",\"scratch_enabled\":%s}",
	    (unsigned long long)r->limits.memory_bytes, (unsigned long long)r->limits.scratch_bytes,
	    (unsigned long long)r->limits.spool_bytes,
	    (unsigned long long)r->limits.max_entries, r->limits.max_depth, r->limits.max_path_bytes,
	    r->limits.max_open_files, (unsigned long long)r->limits.max_output_bytes,
	    (unsigned long long)r->limits.max_work, (unsigned long long)r->seconds,
	    strcmp(display->options->scratch, "-") == 0 ? "false" : "true");
}

static void
output_counts(fsimg_cli_display_t *display)
{
	const fsimg_output_budget_t *budget = display->options->request.output_budget;

	if (budget == NULL) {
		append(display, "\"text_bytes_queued\":null,"
		    "\"stdout_bytes_confirmed\":null,\"stderr_bytes_confirmed\":null");
		return;
	}
	append(display, "\"text_bytes_queued\":\"%llu\","
	    "\"stdout_bytes_confirmed\":\"%llu\",\"stderr_bytes_confirmed\":\"%llu\"",
	    (unsigned long long)budget->text_bytes,
	    (unsigned long long)budget->confirmed[0], (unsigned long long)budget->confirmed[1]);
}

static void
summary(fsimg_cli_display_t *display)
{
	const fsimg_worker_result_t *r = display->result;

	if (display->options->json) {
		append(display, "{\"schema\":1,\"type\":\"summary\",\"complete\":true,\"command\":");
		string_value(display, display->options->mode);
		append(display, ",\"validation_scope\":\"%s\",\"entries_processed\":\"%llu\","
		    "\"logical_bytes\":\"%llu\",\"raw_bytes\":\"%llu\",\"metadata_losses\":\"%llu\","
		    "\"skipped_entries\":\"%llu\",\"omitted_entries\":\"%llu\","
		    "\"sandbox\":\"%s\",\"published\":%s,", scope_name(display),
		    (unsigned long long)r->entries, (unsigned long long)r->logical_bytes,
		    (unsigned long long)r->raw_bytes, (unsigned long long)r->metadata_losses,
		    (unsigned long long)r->skipped_entries,
		    (unsigned long long)r->omitted_entries,
		    confinement_name(r->confinement),
		    fsimg_cli_published(display->paths) ? "true" : "false");
		limits(display);
		append(display, ",\"progress_records\":\"%llu\",", (unsigned long long)display->progress_records);
		output_counts(display);
		append(display, "}\n");
	} else {
		append(display, "fsimg: %s: %llu entries, ", scope_name(display),
		    (unsigned long long)r->entries);
		byte_size(display, r->logical_bytes);
		append(display, "%s%s\n",
		    display->paths->image.published ? "; image published" : "",
		    display->paths->manifest.published ? "; manifest published" : "");
	}
}

/* What a staged layer of each kind is called in a verification verdict. */
static const char *
layer_noun(fsimg_layer_kind_t kind)
{
	switch (kind) {
	case FSIMG_LAYER_FILESYSTEM:
		return ("volume");
	case FSIMG_LAYER_SCHEME:
		return ("partition table");
	case FSIMG_LAYER_CONTAINER:
		return ("container");
	case FSIMG_LAYER_COMPRESSION:
		return ("compressed image");
	}
	return ("layer");
}

/* What a failed command left behind outside its final names: a staged
 * image or its private directory, or an extraction destination. A command
 * stages an image or extracts, never both.
 */
static const char *
retained_output(const fsimg_cli_display_t *display)
{
	const fsimg_cli_paths_t *paths = display->paths;

	return (paths->image.retained[0] != '\0' ? paths->image.retained :
	    paths->retained_destination);
}

/* " as NAME" for each staged output that was published, by its final
 * pathname as given.
 */
static void
published_names(fsimg_cli_display_t *display)
{
	const fsimg_cli_staged_t *outputs[] = { &display->paths->image,
	    &display->paths->manifest };
	const char *separator;

	separator = " as ";
	for (unsigned i = 0; i < sizeof(outputs) / sizeof(outputs[0]); i++) {
		if (!outputs[i]->published || outputs[i]->path == NULL)
			continue;
		append(display, "%s", separator);
		path_excerpt(display, outputs[i]->path);
		separator = " and ";
	}
}

/* Whether the read forces the layer of this name: a scheme or container
 * slot names it, or it is the forced compression.
 */
static bool
forces_layer(const fsimg_worker_request_t *request, const char *name)
{
	return ((request->stack.slots[FSIMG_LAYER_SCHEME].state ==
	    FSIMG_SLOT_NAMED &&
	    strcmp(request->stack.slots[FSIMG_LAYER_SCHEME].name, name) == 0) ||
	    (request->stack.slots[FSIMG_LAYER_CONTAINER].state ==
	    FSIMG_SLOT_NAMED &&
	    strcmp(request->stack.slots[FSIMG_LAYER_CONTAINER].name, name) == 0) ||
	    strcmp(request->compression, name) == 0);
}

/*
 * What to suggest --force for, or NULL: a read other than W without
 * --force failed with FSIMG_EFORMAT, as an absent identity fails. A layer
 * names itself in error.layer, and is suggested when the read forces it by
 * name; a failure from the reader, or from detection, which names no
 * layer, suggests the filesystem -F names. The status cannot tell an absent
 * identity from the few other refusals of a forced name, such as a FAT
 * variant that contradicts the cluster count, which --force then reports
 * unchanged.
 */
static const char *
force_candidate(const fsimg_cli_display_t *display, const fsimg_error_t *error)
{
	const fsimg_worker_request_t *request = &display->options->request;

	if (error->status != FSIMG_EFORMAT ||
	    fsimg_job_has_roots(request->kind) ||
	    request->kind == FSIMG_JOB_VERIFY ||
	    (request->flags & FSIMG_JOB_FORCE) != 0)
		return (NULL);
	if (error->operation == FSIMG_OP_IMAGE && error->layer[0] != '\0')
		return (forces_layer(request, error->layer) ? error->layer : NULL);
	if ((error->operation == FSIMG_OP_READER ||
	    error->operation == FSIMG_OP_IMAGE) &&
	    fsimg_job_format(request)[0] != '\0')
		return (fsimg_job_format(request));
	return (NULL);
}

/*
 * Suggest --force for candidate. A command naming no filesystem, or selecting
 * by name, type or range, only needs the flag. Otherwise the volume must be
 * located, so the command is spelled out: the partition it selects, or the
 * disk as the volume when it leaves the scheme to detection, or a partition
 * to choose when it forces the scheme.
 */
static void
force_hint(fsimg_cli_display_t *display, const char *candidate)
{
	const fsimg_worker_request_t *request = &display->options->request;
	const fsimg_stack_slot_t *scheme, *container;
	bool by_index;

	by_index = request->selector == FSIMG_SELECT_INDEX;
	if (fsimg_job_format(request)[0] == '\0' ||
	    (!by_index && request->selector != FSIMG_SELECT_AUTOMATIC)) {
		append(display, "; use --force to read it as %s anyway", candidate);
		return;
	}
	scheme = &request->stack.slots[FSIMG_LAYER_SCHEME];
	container = &request->stack.slots[FSIMG_LAYER_CONTAINER];
	append(display, "; use -F %s", fsimg_job_format(request));
	if (scheme->state == FSIMG_SLOT_NAMED)
		append(display, "/%s", scheme->name);
	else if (!by_index)
		append(display, "/-");
	if (container->state == FSIMG_SLOT_NAMED)
		append(display, "/%s", container->name);
	else if (container->state == FSIMG_SLOT_EMPTY)
		append(display, "/-");
	if (by_index)
		append(display, " --partition %u",
		    (unsigned)request->partition_index);
	else if (scheme->state == FSIMG_SLOT_NAMED)
		append(display, " --partition N");
	append(display, " --force to read it as %s anyway", candidate);
}

/*
 * A read stopped at its output limit gets this line in place of the generic
 * one: the limit, whether -l output or the default multiple of the volume set
 * it, and the flag that raises it. False for any other failure.
 */
static bool
output_limit_line(fsimg_cli_display_t *display, const fsimg_error_t *error)
{
	const fsimg_worker_request_t *request = &display->options->request;

	/* An unlimited output still fails when declared sizes pass 2^64; no
	 * flag raises that, so the generic line reports it.
	 */
	if (error->status != FSIMG_ELIMIT ||
	    error->resource != FSIMG_RESOURCE_OUTPUT ||
	    request->kind >= FSIMG_JOB_CREATE ||
	    request->limits.max_output_bytes == UINT64_MAX)
		return (false);
	append(display, "fsimg: output limit reached: %llu bytes, ",
	    (unsigned long long)error->limit);
	if (request->limits.max_output_bytes == 0)
		append(display, "%u times the selected volume's length; "
		    "rerun with -l output=BYTES to allow more, "
		    "or -l output=unlimited\n",
		    FSIMG_DEFAULT_OUTPUT_MULTIPLE);
	else
		append(display, "as -l output set; "
		    "rerun with a larger -l output=BYTES to allow more, "
		    "or -l output=unlimited\n");
	return (true);
}

/*
 * The failure's one-line summary: the layer it belongs to, its message, the
 * path it names, the host error, the limit that stopped it and, where one
 * fits, the --force spelling that would read the image anyway.
 */
static void
failure_line(fsimg_cli_display_t *display, const fsimg_error_t *error,
    const char *resource)
{
	const char *candidate;

	append(display, "fsimg: ");
	if (error->layer[0] != '\0') {
		prose(display, error->layer);
		append(display, ": ");
	}
	prose(display, error->message[0] != '\0' ? error->message :
	    fsimg_status_string(error->status));
	if (error->message_truncated)
		append(display, " [message truncated]");
	if (error->path[0] != '\0') {
		append(display, " ");
		rendered_value(display, error->path);
		if (error->path_truncated)
			append(display, " [path truncated]");
	}
	if (error->os_error != 0) {
		append(display, ": ");
		prose(display, strerror(error->os_error));
	}
	if (error->resource != FSIMG_RESOURCE_NONE)
		append(display, " (%s limit %llu, observed %llu)", resource,
		    (unsigned long long)error->limit,
		    (unsigned long long)error->observed);
	if (error->offset_valid)
		append(display, " at byte %llu",
		    (unsigned long long)error->offset);
	candidate = force_candidate(display, error);
	if (candidate != NULL)
		force_hint(display, candidate);
	append(display, "\n");
}

static void
failure(fsimg_cli_display_t *display)
{
	static const char *const resources[] = { "none", "memory", "scratch", "fds",
	    "entries", "output", "work", "depth", "path", "spool" };
	_Static_assert(sizeof(resources) / sizeof(resources[0]) ==
	    FSIMG_RESOURCE_SPOOL + 1, "every resource has a name");
	static const char *const states[] = { "absent", "incomplete", "published", "uncertain" };
	const fsimg_error_t *error = display->failure;
	const fsimg_layer_t *layer;
	const char *resource, *state;

	resource = (unsigned)error->resource < sizeof(resources) / sizeof(resources[0]) ?
	    resources[error->resource] : "unknown";
	state = (unsigned)error->output_state < sizeof(states) / sizeof(states[0]) ?
	    states[error->output_state] : "unknown";
	if (display->options->json) {
		append(display, "{\"schema\":1,\"type\":\"error\",\"complete\":false,\"code\":%d,\"status\":",
		    error->status);
		string_value(display, fsimg_status_string(error->status));
		append(display, ",\"message\":");
		string_value(display, error->message);
		append(display, ",\"layer\":");
		string_value(display, error->layer);
		append(display, ",\"path\":");
		rendered_value(display, error->path);
		append(display, ",\"resource\":\"%s\",\"output_state\":\"%s\",\"os_error\":%d,"
		    "\"cleanup_error\":%d,\"limit\":\"%llu\",\"observed\":\"%llu\","
		    "\"path_truncated\":%s,\"message_truncated\":%s,\"offset_bytes\":",
		    resource, state, error->os_error, error->cleanup_error,
		    (unsigned long long)error->limit, (unsigned long long)error->observed,
		    error->path_truncated ? "true" : "false", error->message_truncated ? "true" : "false");
		if (error->offset_valid) uint_value(display, error->offset);
		else append(display, "null");
		append(display, ",\"retained_output\":");
		string_value(display, retained_output(display));
		if (error->status == FSIMG_EPARTIAL)
			append(display, ",\"salvage_losses\":\"%llu\",\"skipped_entries\":\"%llu\","
			    "\"omitted_entries\":\"%llu\"",
			    (unsigned long long)display->result->salvage_losses,
			    (unsigned long long)display->result->skipped_entries,
			    (unsigned long long)display->result->omitted_entries);
		append(display, ",\"retained_manifest\":");
		string_value(display, display->paths->manifest.retained);
		append(display, ",\"retained_scratch\":");
		string_value(display, display->paths->retained_scratch);
		append(display, ",\"sandbox\":\"%s\",", confinement_name(display->result->confinement));
		limits(display);
		append(display, ",");
		output_counts(display);
		append(display, "}\n");
		return;
	}
	if (display->syntax && display->options->command == FSIMG_CLI_USAGE) {
		usage(display, true);
		return;
	}
	layer = error->operation == FSIMG_OP_IMAGE ?
	    fsimg_layer_find(error->layer) : NULL;
	/* -T - creates no spool, so its limit is zero: say why. */
	if (error->resource == FSIMG_RESOURCE_SPOOL && error->limit == 0 &&
	    strcmp(display->options->scratch, "-") == 0) {
		append(display, "fsimg: a compressed image needs a spool in "
		    "scratch, which -T - disables\n");
		return;
	}
	if (error->status == FSIMG_EPARTIAL) {
		completion_notices(display);
		salvage_notice(display);
	}
	if (!output_limit_line(display, error))
		failure_line(display, error, resource);
	if (error->output_state == FSIMG_OUTPUT_INCOMPLETE)
		append(display, "fsimg: output is incomplete\n");
	else if (error->output_state == FSIMG_OUTPUT_PUBLISHED) {
		append(display, "fsimg: output was published");
		published_names(display);
		append(display, "; finalization failed; do not retry blindly\n");
	} else if (error->output_state == FSIMG_OUTPUT_UNCERTAIN)
		append(display, "fsimg: output publication or durability is uncertain; inspect the destination before retrying\n");
	/* Any verdict but a layer's is the filesystem's. */
	if (display->paths->verification_failed && layer != NULL)
		append(display, "fsimg: the staged %s %s failed verification; "
		    "nothing was published\n", layer->name,
		    layer_noun(layer->kind));
	else if (display->paths->verification_failed)
		append(display, "fsimg: the staged %s volume failed verification; nothing was published\n",
		    fsimg_job_format(&display->options->request));
	if (error->cleanup_error != 0) {
		append(display, "fsimg: cleanup failed: ");
		prose(display, strerror(error->cleanup_error));
		append(display, "\n");
	}
	if (retained_output(display)[0] != '\0') {
		append(display, "fsimg: retained output: ");
		string_value(display, retained_output(display));
		append(display, "\n");
	}
	if (display->paths->manifest.retained[0] != '\0') {
		append(display, "fsimg: retained manifest: ");
		string_value(display, display->paths->manifest.retained);
		append(display, "\n");
	}
	if (display->paths->retained_scratch[0] != '\0') {
		append(display, "fsimg: retained scratch: ");
		string_value(display, display->paths->retained_scratch);
		append(display, "\n");
	}
	if (display->syntax)
		usage(display, display->options->overview);
}

void
fsimg_cli_display_init(fsimg_cli_display_t *display, const fsimg_cli_options_t *options,
    const fsimg_worker_result_t *result, const fsimg_cli_paths_t *paths)
{
	bzero(display, sizeof(*display));
	display->options = options;
	display->result = result;
	display->paths = paths;
	display->scope = FSIMG_VALIDATION_HEADER;
	display->entry_marker = "";
}

static fsimg_status_t
finish_span(fsimg_cli_display_t *display, bool diagnostic,
    fsimg_worker_text_t *text, fsimg_error_t *error)
{
	if (display->overflow)
		return (fsimg_error_set(error, FSIMG_ELIMIT, 0,
		    FSIMG_OP_CONTEXT, "formatted output exceeds its fixed buffer"));
	*text = (fsimg_worker_text_t){ .data = display->buffer,
	    .length = display->used, .diagnostic = diagnostic };
	return (FSIMG_OK);
}

fsimg_status_t
fsimg_cli_event(void *argument, const fsimg_frame_t *frame,
    fsimg_worker_text_t *text, fsimg_error_t *error)
{
	fsimg_cli_display_t *display = argument;
	const fsimg_cli_options_t *options = display->options;
	const unsigned char *raw = frame->payload;
	bool diagnostic, listing, named, planning;
	fsimg_status_t status;

	display->used = 0;
	diagnostic = false;
	listing = options->request.kind == FSIMG_JOB_LIST;
	/* c -v and x -v: each entry record is a listing line on stderr. */
	named = !display->verifying_staged &&
	    (options->request.flags & FSIMG_JOB_NAMES) != 0;
	/* A creation reports its plan, and the planned disk's IMAGE and
	 * PARTITION records before it, under --json, -n or -vv; c -vv reports
	 * them as diagnostics. cW's verification worker reports none of them.
	 */
	planning = !display->verifying_staged &&
	    options->request.kind >= FSIMG_JOB_CREATE && (options->json ||
	    options->request.kind == FSIMG_JOB_PLAN ||
	    (options->request.flags & FSIMG_JOB_VERBOSE) != 0);
	switch (frame->type) {
	case FSIMG_FRAME_READY:
		/* cW's verification worker reuses the creation command's result,
		 * so only the creation worker reports its capabilities.
		 */
		if ((options->request.flags & FSIMG_JOB_VERBOSE) != 0 &&
		    !display->verifying_staged) {
			diagnostic = true;
			if (options->json)
				append(display, "{\"schema\":1,\"type\":\"capabilities\",\"sandbox\":\"%s\"}\n",
				    confinement_name(display->result->confinement));
			else {
				append(display, "fsimg: sandbox %s\n", confinement_name(display->result->confinement));
				if (options->request.kind >= FSIMG_JOB_CREATE &&
				    !display->verifying_staged)
					append(display, "fsimg: source profile requires isolated storage to exclude special-node opens\n");
			}
		}
		break;
	case FSIMG_FRAME_IMAGE:
		/* cW reads a compressed image back through its verification's
		 * spool, and a compressed bare disk decodes to exactly that
		 * disk, so a planned disk the spool limit cannot hold is
		 * refused as soon as the creation reports it, rather than by
		 * the verification after the whole creation. Under a container
		 * the spool holds the container's file, which can be shorter
		 * than the disk.
		 */
		if (options->verify_staged && !display->verifying_staged &&
		    raw[FSIMG_WIRE_IMAGE_COMPRESSION] != '\0' &&
		    raw[FSIMG_WIRE_IMAGE_CONTAINER] == '\0' &&
		    fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_DISK) >
		    options->request.limits.spool_bytes)
			return (fsimg_limit_error(error, FSIMG_RESOURCE_SPOOL,
			    options->request.limits.spool_bytes,
			    fsimg_load_le64(raw + FSIMG_WIRE_IMAGE_DISK)));
		bcopy(raw, display->image, sizeof(display->image));
		if (planning || (!display->verifying_staged &&
		    options->request.kind < FSIMG_JOB_CREATE &&
		    (options->json || options->request.kind == FSIMG_JOB_INFO)))
			image_report(display, raw);
		diagnostic = planning && !options->json &&
		    options->request.kind == FSIMG_JOB_CREATE;
		break;
	case FSIMG_FRAME_PARTITION:
		if (planning || options->request.kind < FSIMG_JOB_CREATE)
			partition(display, raw);
		diagnostic = planning && !options->json &&
		    options->request.kind == FSIMG_JOB_CREATE;
		break;
	case FSIMG_FRAME_INFO:
		bcopy(raw, display->volume, sizeof(display->volume));
		/* cW reports the verification of its staged image, not its header. */
		if (!display->verifying_staged &&
		    (options->json || options->request.kind == FSIMG_JOB_INFO))
			volume(display, raw);
		break;
	case FSIMG_FRAME_PLAN:
		if (planning) {
			plan(display, raw);
			diagnostic = !options->json && options->request.kind == FSIMG_JOB_CREATE;
		}
		break;
	case FSIMG_FRAME_ENTRY:
		/* All of an entry's frames share its stream. */
		display->entry_diagnostic = named;
		if (listing || named) entry_start(display, raw);
		diagnostic = display->entry_diagnostic;
		break;
	case FSIMG_FRAME_NAME:
		if (listing || named) {
			status = escape_span(display, raw, frame->length, options->json ?
			    ESCAPE_JSON : ESCAPE_HUMAN, true, false, error);
			if (status != FSIMG_OK) return (status);
		}
		diagnostic = display->entry_diagnostic;
		break;
	case FSIMG_FRAME_ENTRY_END:
		diagnostic = display->entry_diagnostic;
		if (listing || named) {
			status = escape_span(display, NULL, 0, options->json ?
			    ESCAPE_JSON : ESCAPE_HUMAN, true, true, error);
			if (status != FSIMG_OK) return (status);
			if (options->json)
				append(display, "\",\"complete\":true}\n");
			else
				append(display, "\"%s\n", display->entry_marker);
			display->entry_open = false;
		}
		break;
	case FSIMG_FRAME_VERIFY:
		display->scope = (fsimg_validation_scope_t)fsimg_load_le64(raw + FSIMG_WIRE_VERIFY_SCOPE);
		if (options->json)
			verification(display, raw);
		else
			bcopy(raw, display->verification, sizeof(display->verification));
		break;
	case FSIMG_FRAME_PROGRESS:
		if (!progress_milestone(display, raw))
			break;
		diagnostic = true;
		append(display, options->json ?
		    "{\"schema\":1,\"type\":\"progress\",\"entries\":\"%llu\",\"bytes\":\"%llu\",\"work\":\"%llu\"}\n" :
		    "fsimg: processed %llu entries, %llu bytes (%llu work units)\n",
		    (unsigned long long)fsimg_load_le64(raw),
		    (unsigned long long)fsimg_load_le64(raw + 8),
		    (unsigned long long)fsimg_load_le64(raw + 16));
		break;
	case FSIMG_FRAME_LOSS:
		/* What salvage lost is the command's result, not a detail. */
		if ((fsimg_load_le64(raw + FSIMG_WIRE_LOSS_FIELDS) &
		    FSIMG_WIRE_LOSS_SALVAGE) != 0) {
			diagnostic = true;
			salvage_example(display, raw);
			break;
		}
		if (!options->json && (options->request.flags & FSIMG_JOB_VERBOSE) == 0)
			break;
		diagnostic = true;
		if (options->json)
			append(display, "{\"schema\":1,\"type\":\"loss\",\"fields\":%llu,\"path_truncated\":%s,\"path_excerpt\":\"",
			    (unsigned long long)fsimg_load_le64(raw + FSIMG_WIRE_LOSS_FIELDS),
			    fsimg_load_le64(raw + FSIMG_WIRE_LOSS_TRUNCATED) ? "true" : "false");
		else {
			append(display, "fsimg: metadata example: ");
			metadata_fields(display, fsimg_load_le64(raw + FSIMG_WIRE_LOSS_FIELDS));
			append(display, " could not be preserved exactly for \"");
		}
		escape_span(display, raw + FSIMG_WIRE_LOSS_PATH,
		    (size_t)fsimg_load_le64(raw + FSIMG_WIRE_LOSS_LENGTH),
		    options->json ? ESCAPE_JSON : ESCAPE_RENDERED, false, true, NULL);
		if (options->json)
			append(display, "\"}\n");
		else
			append(display, "\"%s\n", fsimg_load_le64(raw + FSIMG_WIRE_LOSS_TRUNCATED) != 0 ?
			    " [path truncated]" : "");
		break;
	default: break;
	}
	return (finish_span(display, diagnostic, text, error));
}

/* Each unsigned counter has only 64 nonzero bit lengths. Remembering the
 * greatest level prevents repeated or decreasing reports from growing text;
 * three counters plus an initial zero report permit at most 193 records.
 */
static bool
progress_milestone(fsimg_cli_display_t *display, const unsigned char *raw)
{
	uint64_t value;
	unsigned level;
	bool changed;

	changed = !display->progress_started;
	display->progress_started = true;
	for (unsigned i = 0; i < 3; i++) {
		value = fsimg_load_le64(raw + i * 8);
		level = 0;
		while (value != 0) {
			level++;
			value >>= 1;
		}
		if (level > display->progress_levels[i]) {
			display->progress_levels[i] = level;
			changed = true;
		}
	}
	if (changed)
		display->progress_records++;
	return (changed);
}

fsimg_status_t
fsimg_cli_final(void *argument, fsimg_worker_text_t *text, fsimg_error_t *error)
{
	fsimg_cli_display_t *display = argument;
	const fsimg_cli_options_t *options = display->options;
	fsimg_format_info_t info;
	fsimg_layer_info_t layer_info;
	fsimg_status_t status;
	const char *hybrid;
	bool diagnostic, first;

	display->used = 0;
	display->overflow = false;
	diagnostic = false;
	if (display->failure != NULL) {
		if (display->entry_open) {
			escape_invalid(display, options->json ? ESCAPE_JSON : ESCAPE_HUMAN);
			append(display, options->json ? "\",\"complete\":false}\n" : "\" [incomplete]\n");
			display->entry_open = false;
			diagnostic = display->entry_diagnostic;
		} else if (display->phase != FSIMG_CLI_OUTPUT_DONE) {
			failure(display);
			diagnostic = !options->json;
			display->phase = FSIMG_CLI_OUTPUT_DONE;
		} else
			return (FSIMG_DONE);
	} else if (options->command == FSIMG_CLI_FORMATS) {
		if (display->phase == FSIMG_CLI_OUTPUT_RECORDS) {
			first = display->format_cursor == 0;
			status = fsimg_format_next(&display->format_cursor, &info, error);
			if (status == FSIMG_OK) {
				if (first && !options->json)
					append(display, "Format   Read  Write  Verify\n");
				format(display, &info);
				return (finish_span(display, false, text, error));
			}
			if (status != FSIMG_DONE)
				return (status);
			display->format_cursor = 0;
			display->phase = FSIMG_CLI_OUTPUT_LAYERS;
		}
		if (display->phase == FSIMG_CLI_OUTPUT_LAYERS) {
			first = display->format_cursor == 0;
			status = fsimg_layer_next(&display->format_cursor, &layer_info,
			    error);
			if (status == FSIMG_OK) {
				if (first && !options->json)
					append(display, "\nLayer    Kind         Read  Write  "
					    "Verify  Codecs           Settings\n");
				layer(display, &layer_info);
				return (finish_span(display, false, text, error));
			}
			if (status != FSIMG_DONE)
				return (status);
			display->format_cursor = 0;
			display->phase = FSIMG_CLI_OUTPUT_CAPABILITIES;
		}
		if (display->phase == FSIMG_CLI_OUTPUT_CAPABILITIES) {
			if (!options->json) {
				if ((options->request.flags & FSIMG_JOB_VERBOSE) == 0)
					return (FSIMG_DONE);
				status = fsimg_format_next(&display->format_cursor, &info, error);
				if (status == FSIMG_OK) {
					format_details(display, &info);
					return (finish_span(display, true, text, error));
				}
				if (status != FSIMG_DONE)
					return (status);
				diagnostic = true;
			}
			if (options->json)
				append(display, "{\"schema\":1,\"type\":\"capabilities\",\"sandbox_backend\":\"%s\","
				    "\"sandbox_runtime\":\"%s\",\"source_device_open_exclusion\":false,"
				    "\"posix_modes\":false,\"ownership\":false,\"links\":false,\"boot_loader\":false}\n",
				    fsimg_sandbox_backend(), strcmp(fsimg_sandbox_backend(), "none") == 0 ?
				    "unavailable" : "not-probed");
			else append(display, "Sandbox backend: %s (runtime %s)\n"
			    "content profile: regular files/directories and representable timestamps; no modes, ownership, links or boot loader\n"
			    "source profile requires isolated storage to exclude special-node opens\n",
			    fsimg_sandbox_backend(), strcmp(fsimg_sandbox_backend(), "none") == 0 ?
			    "unavailable" : "not-probed");
			display->phase = FSIMG_CLI_OUTPUT_SUMMARY;
		} else if (display->phase == FSIMG_CLI_OUTPUT_SUMMARY && options->json) {
			summary(display);
			display->phase = FSIMG_CLI_OUTPUT_DONE;
		} else
			return (FSIMG_DONE);
	} else {
		if (display->phase == FSIMG_CLI_OUTPUT_DONE)
			return (FSIMG_DONE);
		/* Detection read an isohybrid image's volume; the record's
		 * validation made the scheme a registered name.
		 */
		hybrid = (const char *)display->image + FSIMG_WIRE_IMAGE_HYBRID;
		if (!display->hybrid_noted && hybrid[0] != '\0') {
			display->hybrid_noted = true;
			append(display, "fsimg: note: the disk also carries a "
			    "partition table (%s); use -F %s to read its "
			    "partitions\n", hybrid, hybrid);
			return (finish_span(display, true, text, error));
		}
		if (options->command == FSIMG_CLI_PROCESS && !options->json &&
		    display->phase == FSIMG_CLI_OUTPUT_RECORDS) {
			display->phase = FSIMG_CLI_OUTPUT_SUMMARY;
			completion_notices(display);
			if (display->used != 0)
				return (finish_span(display, true, text, error));
		}
		display->phase = FSIMG_CLI_OUTPUT_DONE;
		if (options->command == FSIMG_CLI_HELP)
			help(display);
		else if (options->command == FSIMG_CLI_VERSION)
			append(display, "fsimg %s\n", PACKAGE_VERSION);
		else if (options->json)
			summary(display);
		else if (options->request.kind == FSIMG_JOB_VERIFY)
			verification(display, display->verification);
		else if (options->request.kind == FSIMG_JOB_INFO &&
		    (fsimg_load_le64(display->image + FSIMG_WIRE_IMAGE_FLAGS) &
		    FSIMG_WIRE_IMAGE_UNSELECTED) != 0) {
			/* i's volume section, after the table it could not choose from. */
			append(display, "Volume:       none selected: ");
			prose(display, (const char *)display->image + FSIMG_WIRE_IMAGE_REASON);
			append(display, "; choose one with --partition\n");
		} else if ((options->request.flags & FSIMG_JOB_VERBOSE) != 0) {
			summary(display);
			diagnostic = true;
		} else
			return (FSIMG_DONE);
	}
	return (finish_span(display, diagnostic, text, error));
}
