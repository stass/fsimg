/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * Run an unmodified littlefs release over a volume held in an image file.
 * build.sh compiles this file against the release's own lfs.c, which is
 * supplied at build time and is no part of fsimg.
 *
 *   lfsref -b BLOCK -c COUNT [-kn] [-C CACHE] [-i INLINE] [-o OUTPUT]
 *          [-p PROGRAM] [-r PREFIX [-t STEP]] [-y CYCLES]
 *          IMAGE COMMAND [OPERAND...] [COMMAND [OPERAND...]]...
 *   lfsref -V
 *
 *   -b BLOCK    block size in bytes
 *   -c COUNT    block count of the device
 *   -C CACHE    cache size, 64 by default
 *   -i INLINE   largest inline file, 0 for none; releases from 2.9 only
 *   -k          mount with the block count the volume records, which need not
 *               be the device's; releases from 2.8 only. A volume that grew
 *               after its superblock was expanded mounts in no other way
 *   -n          read-only device: an erase or a program fails
 *   -o OUTPUT   write the resulting volume to the new file OUTPUT and leave
 *               IMAGE as it is
 *   -p PROGRAM  program and read size, 16 by default
 *   -r PREFIX   record the volume after every program and erase, in the new
 *               files PREFIX.NNNNN.prog and PREFIX.NNNNN.erase
 *   -t STEP     also record every program cut short after each STEP bytes, in
 *               PREFIX.NNNNN.torn, as a power loss inside it would leave it
 *   -V          print the release's version and features
 *   -y CYCLES   erase cycles before a metadata pair moves, 500 by default,
 *               0 for never
 *
 * The commands run in order and the first that fails ends the run:
 *
 *   format, mount, unmount, remount
 *   file PATH               open one file by its path and print its line
 *   ls                      list the tree, one line per entry, a directory
 *                           before its entries
 *   put PATH SIZE SEED      write a new file, or replace one
 *   append PATH SIZE SEED   add to the end of an existing file
 *   mkdir PATH              rm PATH              mv FROM TO
 *   setattr PATH KIND TEXT  removeattr PATH KIND
 *   grow COUNT              enlarge the volume; releases from 2.8 only
 *
 * A listing line is "d - - PATH" or "f SIZE SHA256 PATH". In PATH each byte
 * outside 21 to 7E, and the backslash, is written \xHH, so a line has
 * exactly four fields. The content put and append write is a sequence of
 * little-endian 32-bit words, word i being SEED * 9E3779B1 + i modulo 2^32.
 *
 * IMAGE is mapped, and only the blocks the release changes are held in memory
 * and written back, after every command has succeeded; after a failure IMAGE
 * is unchanged. Bytes past the end of IMAGE read as zeros, and it is extended
 * to the whole volume when written, so sparse volumes far larger than memory
 * work and stay sparse.
 *
 * Exit status: 0 when every command succeeded, 1 when littlefs reported an
 * error, 2 for wrong usage or a failure of the host, 3 when littlefs
 * programmed a byte that was not in the erased state FF.
 */

#include <sys/types.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "lfs.h"

#define	EXIT_REFERENCE	1
#define	EXIT_USAGE	2
#define	EXIT_UNERASED	3

#define	ERASED		0xff
#define	IO_CHUNK	65536
#define	PATH_CAPACITY	32768
#define	DEPTH_MAX	2048
#define	SHA256_BLOCK	64
#define	SHA256_WORDS	8

#if LFS_VERSION >= 0x00020008
#define	HAVE_GROW	1
#else
#define	HAVE_GROW	0
#endif
#if LFS_VERSION >= 0x00020009
#define	HAVE_INLINE_MAX	1
#else
#define	HAVE_INLINE_MAX	0
#endif

typedef struct sha256 sha256_t;
typedef struct store store_t;
typedef struct session session_t;
typedef struct command command_t;

struct sha256 {
	uint32_t	state[SHA256_WORDS];
	uint64_t	total_bytes;
	uint8_t		pending[SHA256_BLOCK];
};

/*
 * The block device. A block is as the mapped image has it until it is first
 * erased or programmed, when it gets a buffer of its own in changed[].
 */
struct store {
	const uint8_t	*image;
	uint64_t	 image_bytes;
	uint8_t		**changed;
	uint32_t	 block_size;
	uint32_t	 block_count;
	const char	*record_prefix;
	uint32_t	 record_step;
	unsigned int	 record_index;
	bool		 read_only;
	bool		 unerased_program;
};

struct session {
	lfs_t			 lfs;
	struct lfs_config	 config;
	store_t			 store;
	bool			 count_from_volume;
	bool			 mounted;
	size_t			 path_length;
	char			 path[PATH_CAPACITY];
};

/* A command returns 0 or the littlefs error that stopped it. */
struct command {
	const char	*name;
	int		 operand_count;
	bool		 needs_mount;
	int		(*run)(session_t *, char **);
};

static int	append_file(session_t *, char **);
static int	device_erase(const struct lfs_config *, lfs_block_t);
static int	device_program(const struct lfs_config *, lfs_block_t,
		    lfs_off_t, const void *, lfs_size_t);
static int	device_read(const struct lfs_config *, lfs_block_t, lfs_off_t,
		    void *, lfs_size_t);
static int	device_sync(const struct lfs_config *);
static int	format_volume(session_t *, char **);
static int	list_named_file(session_t *, char **);
static int	grow_volume(session_t *, char **);
static int	list_directory(session_t *, unsigned int);
static int	list_tree(session_t *, char **);
static int	make_directory(session_t *, char **);
static int	mount_volume(session_t *, char **);
static int	put_file(session_t *, char **);
static int	remount_volume(session_t *, char **);
static int	remove_attribute(session_t *, char **);
static int	remove_entry(session_t *, char **);
static int	rename_entry(session_t *, char **);
static int	set_attribute(session_t *, char **);
static int	unmount_volume(session_t *, char **);
static void	usage(void);

static const command_t commands[] = {
	{ "append",	3, true,	append_file },
	{ "file",	1, true,	list_named_file },
	{ "format",	0, false,	format_volume },
	{ "grow",	1, true,	grow_volume },
	{ "ls",		0, true,	list_tree },
	{ "mkdir",	1, true,	make_directory },
	{ "mount",	0, false,	mount_volume },
	{ "mv",		2, true,	rename_entry },
	{ "put",	3, true,	put_file },
	{ "remount",	0, true,	remount_volume },
	{ "removeattr",	2, true,	remove_attribute },
	{ "rm",		1, true,	remove_entry },
	{ "setattr",	3, true,	set_attribute },
	{ "unmount",	0, true,	unmount_volume },
};

/* SHA-256, FIPS 180-4. */

static const uint32_t sha256_initial[SHA256_WORDS] = {
	0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
	0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};

static const uint32_t sha256_constants[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
	0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
	0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
	0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
	0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
	0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
	0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
	0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
	0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t
rotate_right(uint32_t word, unsigned int count)
{
	return ((word >> count) | (word << (32 - count)));
}

static void
sha256_begin(sha256_t *hash)
{
	bcopy(sha256_initial, hash->state, sizeof(hash->state));
	hash->total_bytes = 0;
}

static void
sha256_compress(uint32_t state[SHA256_WORDS], const uint8_t *block)
{
	uint32_t choice, majority, sum0, sum1, temp1, temp2;
	uint32_t schedule[64], v[SHA256_WORDS];

	for (int i = 0; i < 16; i++)
		schedule[i] = (uint32_t)block[4 * i] << 24 |
		    (uint32_t)block[4 * i + 1] << 16 |
		    (uint32_t)block[4 * i + 2] << 8 | block[4 * i + 3];
	for (int i = 16; i < 64; i++) {
		sum0 = rotate_right(schedule[i - 15], 7) ^
		    rotate_right(schedule[i - 15], 18) ^
		    schedule[i - 15] >> 3;
		sum1 = rotate_right(schedule[i - 2], 17) ^
		    rotate_right(schedule[i - 2], 19) ^ schedule[i - 2] >> 10;
		schedule[i] = schedule[i - 16] + sum0 + schedule[i - 7] + sum1;
	}

	/* v[0] to v[7] are the standard's working variables a to h. */
	bcopy(state, v, sizeof(v));
	for (int i = 0; i < 64; i++) {
		sum1 = rotate_right(v[4], 6) ^ rotate_right(v[4], 11) ^
		    rotate_right(v[4], 25);
		choice = (v[4] & v[5]) ^ (~v[4] & v[6]);
		temp1 = v[7] + sum1 + choice + sha256_constants[i] +
		    schedule[i];
		sum0 = rotate_right(v[0], 2) ^ rotate_right(v[0], 13) ^
		    rotate_right(v[0], 22);
		majority = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
		temp2 = sum0 + majority;
		memmove(&v[1], &v[0], 7 * sizeof(v[0]));
		v[4] += temp1;
		v[0] = temp1 + temp2;
	}

	for (int i = 0; i < SHA256_WORDS; i++)
		state[i] += v[i];
}

static void
sha256_add(sha256_t *hash, const uint8_t *data, size_t length)
{
	size_t pending, taken;

	while (length > 0) {
		pending = hash->total_bytes % SHA256_BLOCK;
		taken = SHA256_BLOCK - pending;
		if (taken > length)
			taken = length;
		bcopy(data, hash->pending + pending, taken);
		hash->total_bytes += taken;
		data += taken;
		length -= taken;
		if (hash->total_bytes % SHA256_BLOCK == 0)
			sha256_compress(hash->state, hash->pending);
	}
}

static void
sha256_print(sha256_t *hash)
{
	static const uint8_t padding[SHA256_BLOCK] = { 0x80 };
	uint8_t bit_length[8];
	uint64_t bits;
	size_t pending;

	bits = hash->total_bytes * 8;
	for (int i = 0; i < 8; i++)
		bit_length[i] = (uint8_t)(bits >> (56 - 8 * i));

	/* One 80 byte and zeros leave room for the length at a block's end. */
	pending = hash->total_bytes % SHA256_BLOCK;
	sha256_add(hash, padding,
	    (pending < 56 ? 56 : 56 + SHA256_BLOCK) - pending);
	sha256_add(hash, bit_length, sizeof(bit_length));

	for (int i = 0; i < SHA256_WORDS; i++)
		printf("%08x", (unsigned int)hash->state[i]);
}

/* The block store. */

/* Copy LENGTH bytes at OFFSET of BLOCK, as the volume now stands. */
static void
store_copy(const store_t *store, uint32_t block, uint32_t offset, uint8_t *out,
    size_t length)
{
	uint64_t position;
	size_t mapped;

	if (store->changed[block] != NULL) {
		bcopy(store->changed[block] + offset, out, length);
		return;
	}

	position = (uint64_t)block * store->block_size + offset;
	mapped = 0;
	if (position < store->image_bytes) {
		mapped = length;
		if (mapped > store->image_bytes - position)
			mapped = (size_t)(store->image_bytes - position);
		bcopy(store->image + position, out, mapped);
	}
	bzero(out + mapped, length - mapped);
}

/* The buffer that holds BLOCK's new content, made on its first change. */
static uint8_t *
store_writable(store_t *store, uint32_t block)
{
	uint8_t *data;

	if (store->changed[block] == NULL) {
		data = malloc(store->block_size);
		if (data == NULL)
			err(EXIT_USAGE, "block buffer");
		store_copy(store, block, 0, data, store->block_size);
		store->changed[block] = data;
	}

	return (store->changed[block]);
}

static void
store_open(store_t *store, const char *path)
{
	struct stat st;
	void *image;
	int fd;

	store->changed = calloc(store->block_count, sizeof(*store->changed));
	if (store->changed == NULL)
		err(EXIT_USAGE, "block table");

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0 && errno == ENOENT)
		return;
	if (fd < 0)
		err(EXIT_USAGE, "%s", path);
	if (fstat(fd, &st) != 0)
		err(EXIT_USAGE, "%s", path);
	if (!S_ISREG(st.st_mode))
		errx(EXIT_USAGE, "%s: not a regular file", path);

	if (st.st_size > 0) {
		image = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE,
		    fd, 0);
		if (image == MAP_FAILED)
			err(EXIT_USAGE, "%s", path);
		store->image = image;
		store->image_bytes = (uint64_t)st.st_size;
	}
	(void)close(fd);
}

#if HAVE_GROW
/* Give the device COUNT blocks, more than it has. */
static void
store_grow(store_t *store, uint32_t count)
{
	uint8_t **changed;

	changed = realloc(store->changed, count * sizeof(*changed));
	if (changed == NULL)
		err(EXIT_USAGE, "block table");
	bzero(changed + store->block_count,
	    (count - store->block_count) * sizeof(*changed));
	store->changed = changed;
	store->block_count = count;
}
#endif

static void
write_at(int fd, const char *path, const uint8_t *data, size_t length,
    uint64_t position)
{
	ssize_t written;

	while (length > 0) {
		written = pwrite(fd, data, length, (off_t)position);
		if (written < 0)
			err(EXIT_USAGE, "%s", path);
		data += written;
		length -= (size_t)written;
		position += (uint64_t)written;
	}
}

static bool
all_zero(const uint8_t *data, size_t length)
{
	return (length == 0 ||
	    (data[0] == 0 && memcmp(data, data + 1, length - 1) == 0));
}

/* Write the whole volume to the new file PATH, with holes for its zeros. */
static void
store_save(const store_t *store, const char *path)
{
	static uint8_t chunk[IO_CHUNK];
	uint64_t base;
	size_t length;
	int fd;

	fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
	if (fd < 0)
		err(EXIT_USAGE, "%s", path);
	base = (uint64_t)store->block_count * store->block_size;
	if (ftruncate(fd, (off_t)base) != 0)
		err(EXIT_USAGE, "%s", path);

	for (uint32_t block = 0; block < store->block_count; block++) {
		base = (uint64_t)block * store->block_size;
		if (store->changed[block] == NULL && base >= store->image_bytes)
			continue;
		for (uint32_t offset = 0; offset < store->block_size;
		    offset += length) {
			length = store->block_size - offset;
			if (length > sizeof(chunk))
				length = sizeof(chunk);
			store_copy(store, block, offset, chunk, length);
			if (!all_zero(chunk, length))
				write_at(fd, path, chunk, length,
				    base + offset);
		}
	}
	if (close(fd) != 0)
		err(EXIT_USAGE, "%s", path);
}

/* Write the changed blocks back to the image, leaving the others alone. */
static void
store_write_back(const store_t *store, const char *path)
{
	uint64_t volume_bytes;
	uint32_t block;
	int fd;

	for (block = 0; block < store->block_count; block++)
		if (store->changed[block] != NULL)
			break;
	if (block == store->block_count)
		return;

	fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (fd < 0)
		err(EXIT_USAGE, "%s", path);
	volume_bytes = (uint64_t)store->block_count * store->block_size;
	if (store->image_bytes < volume_bytes &&
	    ftruncate(fd, (off_t)volume_bytes) != 0)
		err(EXIT_USAGE, "%s", path);
	for (; block < store->block_count; block++)
		if (store->changed[block] != NULL)
			write_at(fd, path, store->changed[block],
			    store->block_size,
			    (uint64_t)block * store->block_size);
	if (close(fd) != 0)
		err(EXIT_USAGE, "%s", path);
}

/* Save the volume as it stands under the recorder's next name. */
static void
record_state(store_t *store, const char *kind)
{
	char path[4096];
	int length;

	if (store->record_prefix == NULL)
		return;
	length = snprintf(path, sizeof(path), "%s.%05u.%s",
	    store->record_prefix, store->record_index, kind);
	if (length < 0 || (size_t)length >= sizeof(path))
		errx(EXIT_USAGE, "record name too long");
	store_save(store, path);
	store->record_index++;
}

/* The device operations littlefs calls. */

static bool
device_range_valid(const store_t *store, lfs_block_t block, lfs_off_t offset,
    lfs_size_t length)
{
	return (block < store->block_count && offset <= store->block_size &&
	    length <= store->block_size - offset);
}

static int
device_read(const struct lfs_config *config, lfs_block_t block,
    lfs_off_t offset, void *buffer, lfs_size_t length)
{
	const store_t *store = config->context;

	if (!device_range_valid(store, block, offset, length))
		return (LFS_ERR_IO);
	store_copy(store, block, offset, buffer, length);

	return (0);
}

static int
device_program(const struct lfs_config *config, lfs_block_t block,
    lfs_off_t offset, const void *buffer, lfs_size_t length)
{
	store_t *store = config->context;
	const uint8_t *source = buffer;
	uint8_t *target;
	lfs_size_t applied;

	if (store->read_only ||
	    !device_range_valid(store, block, offset, length))
		return (LFS_ERR_IO);

	target = store_writable(store, block) + offset;
	for (lfs_size_t i = 0; i < length; i++) {
		if (target[i] != ERASED) {
			warnx("program of an unerased byte: block %lu "
			    "offset %lu", (unsigned long)block,
			    (unsigned long)offset + i);
			store->unerased_program = true;
			return (LFS_ERR_IO);
		}
	}

	applied = 0;
	if (store->record_prefix != NULL && store->record_step != 0) {
		while (length - applied > store->record_step) {
			bcopy(source + applied, target + applied,
			    store->record_step);
			applied += store->record_step;
			record_state(store, "torn");
		}
	}
	bcopy(source + applied, target + applied, length - applied);
	record_state(store, "prog");

	return (0);
}

static int
device_erase(const struct lfs_config *config, lfs_block_t block)
{
	store_t *store = config->context;

	if (store->read_only || block >= store->block_count)
		return (LFS_ERR_IO);
	memset(store_writable(store, block), ERASED, store->block_size);
	record_state(store, "erase");

	return (0);
}

static int
device_sync(const struct lfs_config *config)
{
	return (0);
}

/* Operands. */

static uint32_t
parse_number(const char *text, uint32_t maximum, const char *what)
{
	unsigned long long value;
	char *end;

	errno = 0;
	value = strtoull(text, &end, 0);
	if (text[0] < '0' || text[0] > '9' || *end != '\0' || errno != 0 ||
	    value > maximum)
		errx(EXIT_USAGE, "%s: not a valid %s", text, what);

	return ((uint32_t)value);
}

/* The commands. */

static int
format_volume(session_t *session, char **operands)
{
	if (session->mounted)
		errx(EXIT_USAGE, "format: the volume is mounted");
	session->config.block_count = session->store.block_count;

	return (lfs_format(&session->lfs, &session->config));
}

static int
mount_volume(session_t *session, char **operands)
{
	int error;

	if (session->mounted)
		errx(EXIT_USAGE, "mount: the volume is mounted");

	/* The release takes a count of 0 for the one the volume records. */
	session->config.block_count = session->count_from_volume ? 0 :
	    session->store.block_count;
	error = lfs_mount(&session->lfs, &session->config);
	session->mounted = (error == 0);

	return (error);
}

static int
unmount_volume(session_t *session, char **operands)
{
	session->mounted = false;

	return (lfs_unmount(&session->lfs));
}

static int
remount_volume(session_t *session, char **operands)
{
	int error;

	error = unmount_volume(session, operands);
	if (error != 0)
		return (error);

	return (mount_volume(session, operands));
}

static int
grow_volume(session_t *session, char **operands)
{
#if HAVE_GROW
	uint32_t count;

	count = parse_number(operands[0], UINT32_MAX - 1, "block count");
	if (count <= session->store.block_count)
		errx(EXIT_USAGE, "grow: %s blocks is no growth", operands[0]);
	store_grow(&session->store, count);

	return (lfs_fs_grow(&session->lfs, count));
#else
	errx(EXIT_USAGE, "grow: this release cannot grow a volume");
#endif
}

/* Fill BUFFER with the pattern for SEED, from word INDEX on. */
static void
fill_pattern(uint8_t *buffer, size_t length, uint32_t seed, uint32_t index)
{
	uint32_t word;

	word = 0;
	for (size_t i = 0; i < length; i++) {
		if (i % 4 == 0)
			word = seed * 0x9e3779b1U + index + (uint32_t)(i / 4);
		buffer[i] = (uint8_t)(word >> (8 * (i % 4)));
	}
}

static int
write_file(session_t *session, char **operands, int flags)
{
	static uint8_t chunk[IO_CHUNK];
	lfs_file_t file;
	lfs_ssize_t written;
	lfs_size_t length;
	uint32_t offset, seed, size;
	int close_error, error;

	size = parse_number(operands[1], INT32_MAX, "size");
	seed = parse_number(operands[2], UINT32_MAX, "seed");
	error = lfs_file_open(&session->lfs, &file, operands[0], flags);
	if (error != 0)
		return (error);

	for (offset = 0; offset < size && error == 0; offset += length) {
		length = size - offset;
		if (length > sizeof(chunk))
			length = sizeof(chunk);
		fill_pattern(chunk, length, seed, offset / 4);
		written = lfs_file_write(&session->lfs, &file, chunk, length);
		if (written < 0)
			error = (int)written;
	}
	close_error = lfs_file_close(&session->lfs, &file);

	return (error != 0 ? error : close_error);
}

static int
put_file(session_t *session, char **operands)
{
	return (write_file(session, operands,
	    LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC));
}

static int
append_file(session_t *session, char **operands)
{
	return (write_file(session, operands, LFS_O_WRONLY | LFS_O_APPEND));
}

static int
make_directory(session_t *session, char **operands)
{
	return (lfs_mkdir(&session->lfs, operands[0]));
}

static int
remove_entry(session_t *session, char **operands)
{
	return (lfs_remove(&session->lfs, operands[0]));
}

static int
rename_entry(session_t *session, char **operands)
{
	return (lfs_rename(&session->lfs, operands[0], operands[1]));
}

static int
set_attribute(session_t *session, char **operands)
{
	uint8_t kind;

	kind = (uint8_t)parse_number(operands[1], UINT8_MAX, "attribute kind");

	return (lfs_setattr(&session->lfs, operands[0], kind, operands[2],
	    (lfs_size_t)strlen(operands[2])));
}

static int
remove_attribute(session_t *session, char **operands)
{
	uint8_t kind;

	kind = (uint8_t)parse_number(operands[1], UINT8_MAX, "attribute kind");

	return (lfs_removeattr(&session->lfs, operands[0], kind));
}

static void
print_path(FILE *out, const char *path)
{
	unsigned char byte;

	for (; *path != '\0'; path++) {
		byte = (unsigned char)*path;
		if (byte < 0x21 || byte > 0x7e || byte == '\\')
			fprintf(out, "\\x%02X", byte);
		else
			putc(byte, out);
	}
	putc('\n', out);
}

/* List the file at the session's path by reading all of it. */
static int
list_file(session_t *session, lfs_size_t size)
{
	static uint8_t chunk[IO_CHUNK];
	sha256_t hash;
	lfs_file_t file;
	lfs_ssize_t length;
	int close_error;

	length = lfs_file_open(&session->lfs, &file, session->path,
	    LFS_O_RDONLY);
	if (length < 0)
		return ((int)length);
	sha256_begin(&hash);
	do {
		length = lfs_file_read(&session->lfs, &file, chunk,
		    sizeof(chunk));
		if (length > 0)
			sha256_add(&hash, chunk, (size_t)length);
	} while (length > 0);
	close_error = lfs_file_close(&session->lfs, &file);
	if (length < 0)
		return ((int)length);
	if (close_error != 0)
		return (close_error);
	if (hash.total_bytes != size) {
		warnx("ls: %llu bytes read of %lu",
		    (unsigned long long)hash.total_bytes, (unsigned long)size);
		return (LFS_ERR_CORRUPT);
	}

	printf("f %lu ", (unsigned long)size);
	sha256_print(&hash);
	putchar(' ');
	print_path(stdout, session->path);

	return (0);
}

static int
list_named_file(session_t *session, char **operands)
{
	struct lfs_info info;
	size_t length;
	int error;

	length = strlen(operands[0]);
	if (length >= sizeof(session->path))
		errx(EXIT_USAGE, "file: the path is too long");
	bcopy(operands[0], session->path, length + 1);
	error = lfs_stat(&session->lfs, session->path, &info);
	if (error != 0)
		return (error);

	return (list_file(session, info.size));
}

/* List the entry INFO of the directory at the session's path. */
static int
list_entry(session_t *session, const struct lfs_info *info, unsigned int depth)
{
	size_t name_length, parent_length;
	int error;

	/* The root is the empty path here, so each name adds "/NAME". */
	parent_length = session->path_length;
	name_length = strlen(info->name);
	if (name_length + 2 > sizeof(session->path) - parent_length ||
	    depth == DEPTH_MAX)
		errx(EXIT_USAGE, "ls: the tree is too deep");
	session->path[parent_length] = '/';
	bcopy(info->name, session->path + parent_length + 1, name_length + 1);
	session->path_length = parent_length + 1 + name_length;

	if (info->type == LFS_TYPE_DIR) {
		printf("d - - ");
		print_path(stdout, session->path);
		error = list_directory(session, depth + 1);
	} else
		error = list_file(session, info->size);
	if (error != 0)
		return (error);

	session->path_length = parent_length;
	session->path[parent_length] = '\0';

	return (0);
}

/* List what is below the session's path. An error leaves the path there. */
static int
list_directory(session_t *session, unsigned int depth)
{
	struct lfs_info info;
	lfs_dir_t dir;
	int close_error, error;

	error = lfs_dir_open(&session->lfs, &dir,
	    session->path_length == 0 ? "/" : session->path);
	if (error != 0)
		return (error);
	while ((error = lfs_dir_read(&session->lfs, &dir, &info)) > 0) {
		if (strcmp(info.name, ".") == 0 || strcmp(info.name, "..") == 0)
			continue;
		error = list_entry(session, &info, depth);
		if (error != 0)
			break;
	}
	close_error = lfs_dir_close(&session->lfs, &dir);

	return (error != 0 ? error : close_error);
}

static int
list_tree(session_t *session, char **operands)
{
	int error;

	session->path_length = 0;
	session->path[0] = '\0';
	error = list_directory(session, 0);
	if (error != 0 && session->path_length != 0) {
		fprintf(stderr, "lfsref: ls failed at ");
		print_path(stderr, session->path);
	}

	return (error);
}

/* The command line. */

static const command_t *
find_command(const char *name)
{
	for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++)
		if (strcmp(commands[i].name, name) == 0)
			return (&commands[i]);

	return (NULL);
}

/* Refuse a misspelt command or a missing operand before anything runs. */
static void
check_commands(char **arguments, int count)
{
	const command_t *command;

	if (count == 0)
		usage();
	for (int i = 0; i < count; i += 1 + command->operand_count) {
		command = find_command(arguments[i]);
		if (command == NULL)
			errx(EXIT_USAGE, "%s: no such command", arguments[i]);
		if (command->operand_count > count - i - 1)
			errx(EXIT_USAGE, "%s: missing operand", arguments[i]);
	}
}

/* Run the checked commands; false after the first one that failed. */
static bool
run_commands(session_t *session, char **arguments, int count)
{
	const command_t *command;
	int error;

	for (int i = 0; i < count; i += 1 + command->operand_count) {
		command = find_command(arguments[i]);
		if (command->needs_mount && !session->mounted)
			errx(EXIT_USAGE, "%s: nothing is mounted",
			    arguments[i]);
		error = command->run(session, &arguments[i + 1]);
		if (error != 0) {
			warnx("%s%s%s: littlefs error %d", arguments[i],
			    command->operand_count > 0 ? " " : "",
			    command->operand_count > 0 ? arguments[i + 1] : "",
			    error);
			return (false);
		}
	}

	return (true);
}

static void
print_version(void)
{
	printf("littlefs %d.%d disk %d.%d grow %s inline %s\n",
	    LFS_VERSION_MAJOR, LFS_VERSION_MINOR, LFS_DISK_VERSION_MAJOR,
	    LFS_DISK_VERSION_MINOR, HAVE_GROW ? "yes" : "no",
	    HAVE_INLINE_MAX ? "yes" : "no");
}

/*
 * The allocator scans the whole tree each time it has used up its lookahead
 * window, which grows here with the volume so that a large one stays usable.
 * One bit stands for a block; the size is a multiple of eight.
 */
static lfs_size_t
lookahead_bytes(uint32_t block_count)
{
	uint32_t bytes;

	bytes = block_count / 64 / 8 * 8;
	if (bytes < 16)
		bytes = 16;
	if (bytes > 1048576)
		bytes = 1048576;

	return (bytes);
}

/* Check what littlefs would otherwise assert, and fill its configuration. */
static void
configure(session_t *session, uint32_t program_size, uint32_t cache_size,
    uint32_t block_cycles)
{
	struct lfs_config *config = &session->config;
	const store_t *store = &session->store;

	if (store->block_size < 128 || store->block_count < 2)
		usage();
	if (program_size == 0 || cache_size == 0 ||
	    cache_size % program_size != 0 ||
	    store->block_size % cache_size != 0)
		errx(EXIT_USAGE, "the program size must divide the cache size "
		    "and the cache size the block size");

	config->context = &session->store;
	config->read = device_read;
	config->prog = device_program;
	config->erase = device_erase;
	config->sync = device_sync;
	config->read_size = program_size;
	config->prog_size = program_size;
	config->block_size = store->block_size;
	config->cache_size = cache_size;
	config->lookahead_size = lookahead_bytes(store->block_count);

	/* Release 2.0 takes 0 for never, later ones -1. */
#if LFS_VERSION >= 0x00020001
	config->block_cycles = block_cycles == 0 ? -1 : (int32_t)block_cycles;
#else
	config->block_cycles = block_cycles;
#endif
}

static void
set_inline_limit(struct lfs_config *config, const char *text)
{
#if HAVE_INLINE_MAX
	uint32_t limit;

	/* The release takes 0 for its own default and -1 for none. */
	limit = parse_number(text, 1022, "inline limit");
	config->inline_max = limit == 0 ? (lfs_size_t)-1 : limit;
#else
	errx(EXIT_USAGE, "-i: this release has no inline limit setting");
#endif
}

static void
usage(void)
{
	fprintf(stderr,
	    "usage: lfsref -b block -c count [-kn] [-C cache] [-i inline] "
	    "[-o output]\n"
	    "              [-p program] [-r prefix [-t step]] [-y cycles]\n"
	    "              image command [operand ...] ...\n"
	    "       lfsref -V\n");
	exit(EXIT_USAGE);
}

int
main(int argc, char **argv)
{
	static session_t session;
	const char *image_path, *output_path;
	store_t *store = &session.store;
	uint32_t block_cycles, cache_size, program_size;
	int option;
	bool succeeded;

	block_cycles = 500;
	cache_size = 64;
	program_size = 16;
	output_path = NULL;
	while ((option = getopt(argc, argv, "+C:b:c:i:kno:p:r:t:Vy:")) != -1) {
		switch (option) {
		case 'C':
			cache_size = parse_number(optarg, INT32_MAX,
			    "cache size");
			break;
		case 'b':
			store->block_size = parse_number(optarg, INT32_MAX,
			    "block size");
			break;
		case 'c':
			store->block_count = parse_number(optarg,
			    UINT32_MAX - 1, "block count");
			break;
		case 'i':
			set_inline_limit(&session.config, optarg);
			break;
		case 'k':
			if (!HAVE_GROW)
				errx(EXIT_USAGE, "-k: this release needs the "
				    "device's block count");
			session.count_from_volume = true;
			break;
		case 'n':
			store->read_only = true;
			break;
		case 'o':
			output_path = optarg;
			break;
		case 'p':
			program_size = parse_number(optarg, INT32_MAX,
			    "program size");
			break;
		case 'r':
			store->record_prefix = optarg;
			break;
		case 't':
			store->record_step = parse_number(optarg, INT32_MAX,
			    "step");
			break;
		case 'V':
			print_version();
			return (0);
		case 'y':
			block_cycles = parse_number(optarg, INT32_MAX - 1,
			    "cycle count");
			break;
		default:
			usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (argc == 0)
		usage();
	image_path = argv[0];
	check_commands(argv + 1, argc - 1);
	configure(&session, program_size, cache_size, block_cycles);

	store_open(store, image_path);
	succeeded = run_commands(&session, argv + 1, argc - 1);
	if (succeeded && session.mounted &&
	    unmount_volume(&session, NULL) != 0) {
		warnx("unmount failed");
		succeeded = false;
	}

	if (fflush(stdout) != 0 || ferror(stdout) != 0)
		err(EXIT_USAGE, "stdout");
	if (store->unerased_program)
		return (EXIT_UNERASED);
	if (!succeeded)
		return (EXIT_REFERENCE);
	if (output_path != NULL)
		store_save(store, output_path);
	else
		store_write_back(store, image_path);

	return (0);
}
