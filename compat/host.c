/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <sys/types.h>
#include <sys/stat.h>
#include <sys/ioctl.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#if !defined(__linux__)
#include <dirent.h>
#endif
#if defined(__APPLE__)
#include <sys/attr.h>
#include <sys/disk.h>
#include <sys/random.h>
#include <libproc.h>
#include <stdlib.h>

/* Bulk records contain a u32 length, five returned attribute words, and a
 * name reference. The name offset is relative to that reference, not the record.
 */
#define MACOS_NAME_REFERENCE (sizeof(uint32_t) + sizeof(attribute_set_t))
#define MACOS_DIRECTORY_PREFIX (MACOS_NAME_REFERENCE + sizeof(attrreference_t))
#endif

#if defined(__linux__)
#include <linux/fs.h>
#include <sys/syscall.h>

/* The kernel's renameat2 flag, for C libraries that do not name it. */
#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE (1u << 0)
#endif
#endif

#if defined(__FreeBSD__)
#include <sys/disk.h>
#endif

#include "host.h"

static int host_identity(const struct stat *, fsimg_host_file_t *);

_Static_assert(sizeof(off_t) == sizeof(int64_t), "64-bit off_t required");

void
fsimg_host_getopt_reset(void)
{
	opterr = 0;
#if defined(__linux__)
	optind = 0;
#else
	optind = 1;
	optreset = 1;
#endif
}

int
fsimg_host_random(void *buffer, size_t length)
{
	return (getentropy(buffer, length));
}

static fsimg_timestamp_t host_time(int64_t, long);

bool
fsimg_host_offset(uint64_t offset, off_t *out)
{
	if (offset > INT64_MAX)
		return (false);
	*out = (off_t)offset;
	return (true);
}

bool
fsimg_host_disk_mode(mode_t mode)
{
#if defined(__APPLE__)
	return (S_ISBLK(mode) || S_ISCHR(mode));
#elif defined(__FreeBSD__)
	return (S_ISCHR(mode));
#else
	return (S_ISBLK(mode));
#endif
}

int
fsimg_host_disk_sector(int fd, uint64_t *out)
{
#if defined(__APPLE__) || defined(__FreeBSD__)
	unsigned sector;
	int result;

#if defined(__APPLE__)
	result = ioctl(fd, DKIOCGETBLOCKSIZE, &sector);
#else
	result = ioctl(fd, DIOCGSECTORSIZE, &sector);
#endif
	if (result == -1)
		return (-1);
	*out = sector;
#else
	int sector;

	if (ioctl(fd, BLKSSZGET, &sector) == -1)
		return (-1);
	if (sector < 0) {
		errno = EOVERFLOW;
		return (-1);
	}
	*out = (uint64_t)sector;
#endif
	return (0);
}

int
fsimg_host_disk_size(int fd, uint64_t quantum FSIMG_UNUSED, uint64_t *out)
{
#if defined(__APPLE__)
	uint64_t count;

	if (ioctl(fd, DKIOCGETBLOCKCOUNT, &count) == -1)
		return (-1);
	if (quantum == 0 || count > UINT64_MAX / quantum) {
		errno = EOVERFLOW;
		return (-1);
	}
	*out = count * quantum;
#elif defined(__FreeBSD__)
	off_t length;

	if (ioctl(fd, DIOCGMEDIASIZE, &length) == -1)
		return (-1);
	if (length < 0) {
		errno = EOVERFLOW;
		return (-1);
	}
	*out = (uint64_t)length;
#else
	if (ioctl(fd, BLKGETSIZE64, out) == -1)
		return (-1);
#endif
	return (0);
}

int
fsimg_host_dup(int fd)
{
	return (fcntl(fd, F_DUPFD_CLOEXEC, 0));
}

/*
 * The host's report of the first hole at or after offset: SEEK_HOLE from
 * offset, SEEK_DATA from that hole, then the file's length by fstat, so
 * *observed is the length after both seeks. *hole is where the hole
 * starts and *data where data follows it, each UINT64_MAX when the host
 * answers ENXIO, which it does past the end of the file: the end is a
 * virtual hole, never a range of readable zeros, so the caller bounds both
 * by *observed. between, when not NULL, runs between the two seeks, for
 * tests that change the file there. The descriptor may share its file
 * offset with an application's, so the offset is restored before
 * returning. Returns -1 with errno when the host lacks the interface, a
 * query fails or the offset cannot be restored.
 */
int
fsimg_host_next_hole(int fd FSIMG_UNUSED, uint64_t offset FSIMG_UNUSED,
    void (*between)(void *) FSIMG_UNUSED, void *argument FSIMG_UNUSED,
    uint64_t *hole, uint64_t *data, uint64_t *observed)
{
#if defined(SEEK_HOLE) && defined(SEEK_DATA)
	struct stat st;
	off_t found, next, position;
	int failed, saved;

	*hole = *data = UINT64_MAX;
	*observed = 0;
	if (offset > INT64_MAX) {
		errno = EOVERFLOW;
		return (-1);
	}
	position = lseek(fd, 0, SEEK_CUR);
	if (position == -1)
		return (-1);
	failed = 0;
	found = lseek(fd, (off_t)offset, SEEK_HOLE);
	if (found == -1 && errno != ENXIO)
		failed = -1;
	if (failed == 0 && between != NULL)
		between(argument);
	if (failed == 0 && found != -1) {
		*hole = (uint64_t)found;
		next = lseek(fd, found, SEEK_DATA);
		if (next == -1 && errno != ENXIO)
			failed = -1;
		else if (next != -1)
			*data = (uint64_t)next;
	}
	if (failed == 0 && fstat(fd, &st) == -1)
		failed = -1;
	if (failed == 0 && st.st_size < 0) {
		errno = EOVERFLOW;
		failed = -1;
	}
	if (failed == 0)
		*observed = (uint64_t)st.st_size;
	saved = errno;
	if (lseek(fd, position, SEEK_SET) == -1)
		return (-1);
	errno = saved;
	return (failed);
#else
	*hole = *data = UINT64_MAX;
	*observed = 0;
	errno = EOPNOTSUPP;
	return (-1);
#endif
}

int
fsimg_host_source_open(int parent, const char *name, bool directory)
{
	struct stat st;
	int fd, flags, saved;

	flags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC;
	if (directory)
		flags |= O_DIRECTORY;
	fd = openat(parent, name, flags);
#if defined(__FreeBSD__)
	/* FreeBSD names the O_NOFOLLOW symlink failure EMLINK. */
	if (fd == -1 && errno == EMLINK)
		errno = ELOOP;
#endif
	/* An object no open can read, a socket (EOPNOTSUPP on FreeBSD and
	 * macOS, ENXIO on Linux) or a device without a driver (ENXIO or
	 * ENODEV), is named ENXIO on every host.
	 */
	if (fd == -1 && (errno == EOPNOTSUPP || errno == ENODEV))
		errno = ENXIO;
	/* macOS refuses a symlink opened with O_DIRECTORY as ENOTDIR, as it
	 * refuses a regular file; inspecting the name without following it
	 * tells the two apart. The inspection only classifies the failure.
	 */
	if (fd == -1 && errno == ENOTDIR && directory) {
		saved = errno;
		if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
		    S_ISLNK(st.st_mode))
			saved = ELOOP;
		errno = saved;
	}
	return (fd);
}

int
fsimg_host_closefrom(int first FSIMG_UNUSED)
{
#if defined(__linux__) && defined(__NR_close_range)
	return ((int)syscall(__NR_close_range, (unsigned)first, UINT_MAX, 0));
#elif defined(__FreeBSD__)
	closefrom(first);
	return (0);
#elif defined(__APPLE__)
	struct proc_fdinfo *fds;
	int allocated, size, count;

	/* The kernel's own descriptor table, so a lowered resource limit
	 * cannot hide a live descriptor. A single-threaded caller opens
	 * nothing between the listing and the closes. One slot of headroom
	 * shows a table that grew between sizing and listing: a listing that
	 * fills the buffer may be truncated, and fails.
	 */
	size = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, NULL, 0);
	if (size <= 0)
		return (-1);
	allocated = size + (int)sizeof(*fds);
	fds = malloc((size_t)allocated);
	if (fds == NULL)
		return (-1);
	size = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, fds, allocated);
	if (size <= 0 || size >= allocated) {
		free(fds);
		errno = size <= 0 ? errno : EAGAIN;
		return (-1);
	}
	count = size / (int)sizeof(*fds);
	for (int i = 0; i < count; i++) {
		if (fds[i].proc_fd >= first)
			(void)close(fds[i].proc_fd);
	}
	free(fds);
	return (0);
#else
	/* Resource limits can be lowered below live descriptors. A loop bounded
	 * by the soft or hard limit cannot establish complete descriptor closure.
	 */
	errno = ENOTSUP;
	return (-1);
#endif
}

bool
fsimg_host_unsupported_io(int flags FSIMG_UNUSED)
{
#ifdef O_DIRECT
	if ((flags & O_DIRECT) != 0)
		return (true);
#endif
#ifdef O_PATH
	if ((flags & O_PATH) != 0)
		return (true);
#endif
#ifdef O_EVTONLY
	if ((flags & O_EVTONLY) != 0)
		return (true);
#endif
	return (false);
}

static fsimg_timestamp_t
host_time(int64_t seconds, long nanoseconds)
{
	fsimg_timestamp_t time = {
	    .seconds = seconds,
	    .precision_ns = 1,
	    .nanoseconds = (uint32_t)nanoseconds,
	    .basis = FSIMG_TIME_UTC
	};

	return (time);
}

int
fsimg_host_fstat(int fd, struct stat *st)
{
#if defined(__linux__) && defined(__LP64__) && \
    (defined(__x86_64__) || defined(__aarch64__))
	/* The kernel's struct stat is the C library's on these targets. */
#if defined(__x86_64__)
	_Static_assert(sizeof(struct stat) == 144, "x86_64 kernel struct stat");
#else
	_Static_assert(sizeof(struct stat) == 128, "aarch64 kernel struct stat");
#endif
	/* Raw kernel writes have no sanitizer interceptor. */
	bzero(st, sizeof(*st));
	return ((int)syscall(SYS_fstat, fd, st));
#else
	return (fstat(fd, st));
#endif
}

int
fsimg_host_file(int fd, fsimg_host_file_t *out)
{
	struct stat st;

	bzero(out, sizeof(*out));
	if (fsimg_host_fstat(fd, &st) == -1)
		return (-1);
	return (host_identity(&st, out));
}

int
fsimg_host_link(int parent, const char *name, fsimg_host_file_t *out)
{
	struct stat st;

	bzero(out, sizeof(*out));
	if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) == -1)
		return (-1);
	return (host_identity(&st, out));
}

/* Translate one stat result. Owner and permission bits are recorded without
 * validity bits; the scanner marks them valid only when asked to import them.
 */
static int
host_identity(const struct stat *st, fsimg_host_file_t *out)
{
	if (st->st_size < 0) {
		errno = EOVERFLOW;
		return (-1);
	}
	out->device = (uint64_t)st->st_dev;
	out->inode = (uint64_t)st->st_ino;
	out->length = (uint64_t)st->st_size;
	out->kind = S_ISREG(st->st_mode) ? FSIMG_HOST_FILE :
	    S_ISDIR(st->st_mode) ? FSIMG_HOST_DIRECTORY :
	    S_ISLNK(st->st_mode) ? FSIMG_HOST_LINK : FSIMG_HOST_OTHER;
	out->metadata.uid = (uint32_t)st->st_uid;
	out->metadata.gid = (uint32_t)st->st_gid;
	out->metadata.mode = (uint32_t)st->st_mode & 07777u;
#if defined(__APPLE__)
	out->modified = host_time(st->st_mtimespec.tv_sec, st->st_mtimespec.tv_nsec);
	out->changed = host_time(st->st_ctimespec.tv_sec, st->st_ctimespec.tv_nsec);
	out->metadata.accessed = host_time(st->st_atimespec.tv_sec, st->st_atimespec.tv_nsec);
	out->metadata.created = host_time(st->st_birthtimespec.tv_sec, st->st_birthtimespec.tv_nsec);
#else
	out->modified = host_time(st->st_mtim.tv_sec, st->st_mtim.tv_nsec);
	out->changed = host_time(st->st_ctim.tv_sec, st->st_ctim.tv_nsec);
	out->metadata.accessed = host_time(st->st_atim.tv_sec, st->st_atim.tv_nsec);
#if defined(__FreeBSD__)
	out->metadata.created = host_time(st->st_birthtim.tv_sec, st->st_birthtim.tv_nsec);
#endif
#endif
	out->metadata.modified = out->modified;
	out->metadata.valid = FSIMG_META_MODIFIED | FSIMG_META_ACCESSED;
#if defined(__APPLE__) || defined(__FreeBSD__)
	out->metadata.valid |= FSIMG_META_CREATED;
#endif
	return (0);
}

int
fsimg_host_directory_read(int fd, void *buffer, size_t capacity, size_t *used)
{
	ssize_t count;

	*used = 0;
	/* Native records may contain padding, and raw kernel writes have no
	 * sanitizer interceptor. Give every caller an initialized batch buffer.
	 */
	bzero(buffer, capacity);
#if defined(__linux__)
	count = syscall(__NR_getdents64, fd, buffer, capacity);
#elif defined(__FreeBSD__)
	off_t base;

	count = getdirentries(fd, buffer, capacity, &base);
#elif defined(__APPLE__)
	struct attrlist attributes = {
	    .bitmapcount = ATTR_BIT_MAP_COUNT,
	    .commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME
	};
	unsigned char *bytes = buffer;
	uint32_t length;
	size_t offset;
	int entries;

	entries = getattrlistbulk(fd, &attributes, buffer, capacity,
	    FSOPT_PACK_INVAL_ATTRS);
	if (entries == -1)
		return (-1);
	offset = 0;
	for (int i = 0; i < entries; i++) {
		if (offset > capacity || capacity - offset < sizeof(length)) {
			errno = EIO;
			return (-1);
		}
		bcopy(bytes + offset, &length, sizeof(length));
		if (length < MACOS_DIRECTORY_PREFIX || length > capacity - offset) {
			errno = EIO;
			return (-1);
		}
		offset += length;
	}
	count = (ssize_t)offset;
#else
	errno = ENOTSUP;
	return (-1);
#endif
	if (count < 0)
		return (-1);
	*used = (size_t)count;
	return (0);
}

int
fsimg_host_directory_name(void *buffer, size_t length, size_t *cursor,
    const char **name, size_t *name_length)
{
	unsigned char *bytes = buffer;
	size_t start, record_length, name_offset, available;

#if defined(__linux__) || defined(__FreeBSD__)
next_record:
#endif
	if (*cursor > length) {
		errno = EIO;
		return (-1);
	}
	if (*cursor == length)
		return (0);
	start = *cursor;
#if defined(__linux__)
	uint16_t reclen;
	uint64_t inode;

	/* Linux getdents64 has a fixed 19-byte prefix on the 64-bit baseline. */
	if (length - start < 20)
		goto invalid;
	bcopy(bytes + start + 16, &reclen, sizeof(reclen));
	bcopy(bytes + start, &inode, sizeof(inode));
	record_length = reclen;
	name_offset = 19;
#elif defined(__FreeBSD__)
	struct dirent entry;

	if (length - start < offsetof(struct dirent, d_name) + 1)
		goto invalid;
	bzero(&entry, sizeof(entry));
	bcopy(bytes + start, &entry, offsetof(struct dirent, d_name));
	record_length = entry.d_reclen;
	name_offset = offsetof(struct dirent, d_name);
#elif defined(__APPLE__)
	attribute_set_t returned;
	attrreference_t reference;
	uint32_t reclen;

	if (length - start < MACOS_DIRECTORY_PREFIX)
		goto invalid;
	bcopy(bytes + start, &reclen, sizeof(reclen));
	bcopy(bytes + start + 4, &returned, sizeof(returned));
	bcopy(bytes + start + MACOS_NAME_REFERENCE, &reference, sizeof(reference));
	if ((returned.commonattr & ATTR_CMN_NAME) == 0 ||
	    reference.attr_dataoffset < (int32_t)sizeof(reference) || reference.attr_length == 0)
		goto invalid;
	record_length = reclen;
	name_offset = MACOS_NAME_REFERENCE + (size_t)reference.attr_dataoffset;
#else
	return (-1);
#endif
	if (record_length > length - start || name_offset >= record_length)
		goto invalid;
#if defined(__linux__) || defined(__FreeBSD__)
	/* Unused native records carry no live name. Framing still bounds the
	 * next cursor before their name bytes are ignored.
	 */
	*cursor = start + record_length;
#if defined(__linux__)
	if (inode == 0)
#else
	if (entry.d_fileno == 0)
#endif
		goto next_record;
#endif
	available = record_length - name_offset;
#if defined(__APPLE__)
	if (reference.attr_length > available)
		goto invalid;
	available = reference.attr_length;
#endif
	*name = (const char *)bytes + start + name_offset;
	*name_length = strnlen(*name, available);
	if (*name_length == available || *name_length == 0 ||
	    memchr(*name, '/', *name_length) != NULL)
		goto invalid;
	*cursor = start + record_length;
	return (1);
invalid:
	errno = EIO;
	return (-1);
}

int
fsimg_host_rename_exclusive(int from_dir FSIMG_UNUSED,
    const char *from FSIMG_UNUSED, int to_dir FSIMG_UNUSED,
    const char *to FSIMG_UNUSED)
{
#if defined(__linux__) && defined(SYS_renameat2)
	return ((int)syscall(SYS_renameat2, from_dir, from, to_dir, to,
	    RENAME_NOREPLACE));
#elif defined(__APPLE__)
	return (renameatx_np(from_dir, from, to_dir, to, RENAME_EXCL));
#elif defined(__FreeBSD__) && defined(AT_RENAME_NOREPLACE)
	return (renameat2(from_dir, from, to_dir, to, AT_RENAME_NOREPLACE));
#else
	errno = ENOSYS;
	return (-1);
#endif
}
