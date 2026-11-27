/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include <sys/types.h>
#if defined(__APPLE__) || defined(__FreeBSD__)
#include <sys/acl.h>
#endif
#include <sys/stat.h>
#ifdef __APPLE__
#include <sys/mount.h>
#include <sys/param.h>
#endif
#if defined(__linux__)
#include <sys/xattr.h>
#endif

#include <errno.h>
#include <fcntl.h>
#ifdef __APPLE__
#include <grp.h>
#include <membership.h>
#endif
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "private.h"
#include "test.h"

int fsimg_test_mkdirat(int, const char *, mode_t);
#if defined(__APPLE__) || defined(__FreeBSD__)
acl_t fsimg_test_acl_get_fd_np(int, acl_type_t);
#endif
#if defined(__FreeBSD__)
long fsimg_test_fpathconf(int, int);
#elif defined(__linux__)
ssize_t fsimg_test_fgetxattr(int, const char *, void *, size_t);
#endif

static void before_acl_query(int);
static void plant(const char *, mode_t, bool);
static void test_fresh(void);
static void test_taken(void);
static void test_shared_replacement(void);
static void test_populated_replacement(void);
static void test_remove_other_object(void);
static void test_link_replacement(void);
static void test_mode_raced_with_acl(void);
static void test_stable_path(void);
#ifdef __APPLE__
static bool stable_fixture_suitable(void);
static void test_stable_final_owner(void);
static void test_stable_parent_modes(bool);
static void test_stable_file(bool);
static void test_stable_parent_acl(bool);
static void test_stable_path_renamed(bool);
static void test_stable_path_inaccessible(void);
#endif

/* The parent every case works in, and the directory the hook renames onto
 * the name fsimg just made, as a writer of a parent without the sticky bit
 * can; NULL plants nothing. A nonzero widened mode is what the ACL hooks
 * give the directory. It stands in for another user whom an inherited ACL
 * entry lets change the directory's security, which that user can do until
 * the entry is gone; widenings counts the hook calls.
 * The mode is widened from the first ACL-interface call on, so the test
 * pins that owner and mode are read after that call, not after the last.
 * A change completed before a query is all it models; a macOS chmod
 * authorized before the ACL is removed and applied after the check is a
 * documented residual no order closes.
 */
static int parent = -1;
static const char *planted;
static bool plant_link;
static mode_t widened;
static unsigned widenings;
#ifdef __APPLE__
static bool rename_stable_target;
static bool stable_target_directory;
static int raced_parent = -1;
static unsigned raced_parent_queries;
#endif

/* The other user's chance before an ACL query, modelled as a mode change
 * that completes before the query runs.
 */
static void
before_acl_query(int fd)
{
#ifdef __APPLE__
	struct stat queried, raced;
	acl_t empty;

	if (raced_parent != -1) {
		CHECK(fstat(fd, &queried) == 0);
		CHECK(fstat(raced_parent, &raced) == 0);
		if (queried.st_dev == raced.st_dev &&
		    queried.st_ino == raced.st_ino &&
		    ++raced_parent_queries == 2) {
			CHECK(fchmod(fd, 0777) == 0);
			empty = acl_init(0);
			CHECK(empty != NULL);
			CHECK(acl_set_fd_np(fd, empty, ACL_TYPE_EXTENDED) == 0);
			CHECK(acl_free(empty) == 0);
			raced_parent = -1;
		}
	}
	if (rename_stable_target) {
		rename_stable_target = false;
		CHECK(renameat(parent, "stable-target", parent, "moved") == 0);
		if (stable_target_directory)
			CHECK(mkdirat(parent, "stable-target", 0700) == 0);
		else {
			int replacement;

			replacement = openat(parent, "stable-target",
			    O_WRONLY | O_CREAT | O_EXCL, 0600);
			CHECK(replacement != -1 && close(replacement) == 0);
		}
	}
#endif
	if (widened != 0) {
		CHECK(fchmod(fd, widened) == 0);
		widenings++;
	}
}

#if defined(__APPLE__) || defined(__FreeBSD__)
acl_t
fsimg_test_acl_get_fd_np(int fd, acl_type_t type)
{
	before_acl_query(fd);
	return (acl_get_fd_np(fd, type));
}
#endif
#if defined(__FreeBSD__)
long
fsimg_test_fpathconf(int fd, int name)
{
	before_acl_query(fd);
	return (fpathconf(fd, name));
}
#elif defined(__linux__)
ssize_t
fsimg_test_fgetxattr(int fd, const char *name, void *value, size_t size)
{
	before_acl_query(fd);
	return (fgetxattr(fd, name, value, size));
}
#endif

int
fsimg_test_mkdirat(int at, const char *name, mode_t mode)
{
	if (mkdirat(at, name, mode) == -1)
		return (-1);
	if (planted != NULL)
		CHECK(renameat(parent, planted, at, name) == 0);
	if (plant_link) {
		CHECK(unlinkat(at, name, AT_REMOVEDIR) == 0);
		CHECK(symlinkat("elsewhere", at, name) == 0);
	}
	return (0);
}

/* A directory of the user's with mode, holding one file when populated, for
 * the hook to put in place of the next new directory.
 */
static void
plant(const char *name, mode_t mode, bool populated)
{
	int directory, fd;

	CHECK(mkdirat(parent, name, 0700) == 0);
	CHECK(fchmodat(parent, name, mode, 0) == 0);
	if (populated) {
		directory = openat(parent, name, O_RDONLY | O_DIRECTORY);
		CHECK(directory != -1);
		fd = openat(directory, "kept", O_WRONLY | O_CREAT | O_EXCL, 0600);
		CHECK(fd != -1 && close(fd) == 0);
		CHECK(close(directory) == 0);
	}
	planted = name;
}

/* A fresh directory is created with mode 0700, opened and kept. */
static void
test_fresh(void)
{
	fsimg_host_privacy_t verdict;
	struct stat st;
	bool created;
	int fd;

	CHECK(fsimg_host_private_mkdir(parent, "fresh", &fd, &verdict, &created) ==
	    FSIMG_HOST_FRESH_CREATED);
	CHECK(fd != -1 && created);
	CHECK(fstat(fd, &st) == 0 && S_ISDIR(st.st_mode));
	CHECK((st.st_mode & 0777) == 0700);
	CHECK(fsimg_host_remove_directory(parent, "fresh", fd));
	CHECK(close(fd) == 0);
}

/* A taken name is EEXIST with nothing created. */
static void
test_taken(void)
{
	fsimg_host_privacy_t verdict;
	bool created;
	int fd;

	CHECK(mkdirat(parent, "taken", 0700) == 0);
	errno = 0;
	CHECK(fsimg_host_private_mkdir(parent, "taken", &fd, &verdict, &created) ==
	    FSIMG_HOST_FRESH_TAKEN);
	CHECK(errno == EEXIST && fd == -1 && !created);
	CHECK(unlinkat(parent, "taken", AT_REMOVEDIR) == 0);
}

/* The user's own group-writable empty directory put in place of the new
 * one is refused and, being empty and the user's, removed again.
 */
static void
test_shared_replacement(void)
{
	fsimg_host_privacy_t verdict;
	struct stat st;
	bool created;
	int fd;

	plant("shared", 0770, false);
	CHECK(fsimg_host_private_mkdir(parent, "new", &fd, &verdict, &created) ==
	    FSIMG_HOST_FRESH_REFUSED);
	planted = NULL;
	CHECK(verdict == FSIMG_HOST_SHARED_WRITE && fd == -1 && !created);
	CHECK(strcmp(fsimg_host_fresh_refusal(verdict),
	    "lets another user into new directories") == 0);
	CHECK(fstatat(parent, "new", &st, AT_SYMLINK_NOFOLLOW) == -1 &&
	    errno == ENOENT);
}

/* A populated directory under the name cannot be the empty one fsimg made,
 * so whatever the rule refuses it for, it is left alone and not reported
 * as fsimg's own.
 */
static void
test_populated_replacement(void)
{
	static const struct {
		mode_t			mode;
		fsimg_host_privacy_t	verdict;
		const char		*refusal;
	} cases[] = {
		{ 0700, FSIMG_HOST_NOT_EMPTY,
		  "lets another user replace new directories" },
		{ 0770, FSIMG_HOST_SHARED_WRITE,
		  "lets another user into new directories" },
		{ 0707, FSIMG_HOST_SHARED_WRITE,
		  "lets another user into new directories" }
	};
	fsimg_host_privacy_t verdict;
	struct stat st;
	bool created;
	int fd;

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		plant("populated", cases[i].mode, true);
		CHECK(fsimg_host_private_mkdir(parent, "new", &fd, &verdict,
		    &created) == FSIMG_HOST_FRESH_REFUSED);
		planted = NULL;
		CHECK(verdict == cases[i].verdict && fd == -1);
		CHECK(strcmp(fsimg_host_fresh_refusal(verdict),
		    cases[i].refusal) == 0);
		CHECK(!created);
		fd = openat(parent, "new", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
		CHECK(fd != -1);
		CHECK(fstatat(fd, "kept", &st, AT_SYMLINK_NOFOLLOW) == 0);
		CHECK(unlinkat(fd, "kept", 0) == 0);
		CHECK(close(fd) == 0);
		CHECK(unlinkat(parent, "new", AT_REMOVEDIR) == 0);
	}
}

/* A symbolic link put in place of the new directory fails the no-follow
 * reopen, and the name, no longer holding a directory fsimg made, is not
 * reported as fsimg's.
 */
static void
test_link_replacement(void)
{
	fsimg_host_privacy_t verdict;
	bool created;
	int fd;

	plant_link = true;
	CHECK(fsimg_host_private_mkdir(parent, "new", &fd, &verdict, &created) ==
	    FSIMG_HOST_FRESH_FAILED);
	plant_link = false;
	CHECK(fd == -1 && !created);
	CHECK(unlinkat(parent, "new", 0) == 0);
}

/* A mode widened before the ACL query, as another user granted the right
 * to change the directory's security through an inherited entry can do
 * before removing that entry, is seen, because the mode that passes is
 * sampled after the ACL query. The new directory is refused and, being
 * fsimg's and empty, removed.
 */
static void
test_mode_raced_with_acl(void)
{
	fsimg_host_privacy_t verdict;
	struct stat st;
	bool created;
	int fd;

	widened = 0777;
	widenings = 0;
	CHECK(fsimg_host_private_mkdir(parent, "raced", &fd, &verdict,
	    &created) == FSIMG_HOST_FRESH_REFUSED);
	widened = 0;
	CHECK(widenings > 0);
	CHECK(verdict == FSIMG_HOST_SHARED_WRITE && fd == -1 && !created);
	CHECK(fstatat(parent, "raced", &st, AT_SYMLINK_NOFOLLOW) == -1 &&
	    errno == ENOENT);
}

/* Removal spares a name that no longer holds the opened directory. */
static void
test_remove_other_object(void)
{
	int fd;

	CHECK(mkdirat(parent, "opened", 0700) == 0);
	fd = openat(parent, "opened", O_RDONLY | O_DIRECTORY);
	CHECK(fd != -1);
	CHECK(mkdirat(parent, "other", 0700) == 0);
	CHECK(renameat(parent, "other", parent, "opened") == 0);
	errno = 0;
	CHECK(!fsimg_host_remove_directory(parent, "opened", fd) && errno == EEXIST);
	CHECK(close(fd) == 0);
	CHECK(unlinkat(parent, "opened", AT_REMOVEDIR) == 0);
}

#ifdef __APPLE__
/* Fixture suitability uses only mount flags and plain ancestor metadata,
 * independently of the path-stability function under test.
 */
static bool
stable_fixture_suitable(void)
{
	char path[MAXPATHLEN], *slash;
	struct statfs volume;
	struct stat st;
	bool stable;

	CHECK(fstatfs(parent, &volume) == 0);
	if ((volume.f_flags & MNT_IGNORE_OWNERSHIP) != 0) {
		CHECK(fsimg_host_stable_path(parent, &stable) == 0);
		CHECK(!stable);
		fprintf(stderr, "stable path: skipping positive cases; "
		    "fixture volume ignores ownership\n");
		return (false);
	}
	CHECK(fcntl(parent, F_GETPATH, path) == 0);
	for (;;) {
		CHECK(lstat(path, &st) == 0 && S_ISDIR(st.st_mode));
		if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0 &&
		    (st.st_mode & S_ISVTX) == 0) {
			fprintf(stderr, "stable path: skipping positive cases; "
			    "writable ancestor %s\n", path);
			return (false);
		}
		if (strcmp(path, "/") == 0)
			return (true);
		slash = strrchr(path, '/');
		CHECK(slash != NULL);
		slash[slash == path ? 1 : 0] = '\0';
	}
}

/* Use existing directories so this test needs no privilege to change owners.
 * Check candidate ancestry independently to isolate the final-owner rule.
 */
static void
test_stable_final_owner(void)
{
	static const char *const candidates[] = {
		"/private/var/db/diagnostics",
		"/private/var/db/uuidtext",
		"/private/var/db/analyticsd",
		"/private/var/db/dslocal",
		"/private/var/db/ConfigurationProfiles",
		"/private/var/db/locationd",
		"/private/var/db/lockdown",
		"/private/var/empty"
	};
	char path[MAXPATHLEN], *slash;
	struct statfs volume;
	struct stat st;
	bool stable, suitable;
	int fd;

	fd = open("/", O_RDONLY | O_DIRECTORY);
	CHECK(fd != -1);
	CHECK(fstat(fd, &st) == 0 && st.st_uid == 0);
	CHECK(fsimg_host_stable_path(fd, &stable) == 0);
	CHECK(stable);
	CHECK(close(fd) == 0);

	for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
		fd = open(candidates[i], O_RDONLY | O_DIRECTORY);
		if (fd == -1)
			continue;
		CHECK(fstat(fd, &st) == 0);
		CHECK(fstatfs(fd, &volume) == 0);
		suitable = st.st_uid != 0 && st.st_uid != geteuid() &&
		    (volume.f_flags & MNT_IGNORE_OWNERSHIP) == 0;
		CHECK(fcntl(fd, F_GETPATH, path) == 0);
		while (suitable && strcmp(path, "/") != 0) {
			slash = strrchr(path, '/');
			CHECK(slash != NULL);
			slash[slash == path ? 1 : 0] = '\0';
			CHECK(lstat(path, &st) == 0);
			CHECK(statfs(path, &volume) == 0);
			suitable = S_ISDIR(st.st_mode) && st.st_uid == 0 &&
			    (st.st_mode & (S_IWGRP | S_IWOTH)) == 0 &&
			    (volume.f_flags & MNT_IGNORE_OWNERSHIP) == 0;
		}
		if (suitable) {
			CHECK(fsimg_host_stable_path(fd, &stable) == 0);
			CHECK(!stable);
			fprintf(stderr, "stable path: other-account candidate %s\n",
			    candidates[i]);
		}
		CHECK(close(fd) == 0);
		if (suitable)
			return;
	}
	fprintf(stderr, "stable path: skipping other-account final owner; "
	    "no suitable readable directory\n");
}

/* A writable parent permits rebinding unless its sticky bit protects the
 * user's child. chmod makes these modes independent of the caller's umask.
 */
static void
test_stable_parent_modes(bool ancestors_stable)
{
	static const struct {
		const char	*name;
		mode_t		 mode;
		bool		 stable;
	} cases[] = {
		{ "private-parent", 0700, true },
		{ "writable-parent", 0777, false },
		{ "sticky-parent", 01777, true }
	};
	bool stable;
	int directory, fd;

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		if (cases[i].stable && !ancestors_stable)
			continue;
		CHECK(mkdirat(parent, cases[i].name, 0700) == 0);
		directory = openat(parent, cases[i].name, O_RDONLY | O_DIRECTORY);
		CHECK(directory != -1);
		CHECK(mkdirat(directory, "child", 0700) == 0);
		fd = openat(directory, "child", O_RDONLY | O_DIRECTORY);
		CHECK(fd != -1);
		CHECK(fchmod(directory, cases[i].mode) == 0);

		CHECK(fsimg_host_stable_path(fd, &stable) == 0);
		if (stable != cases[i].stable)
			fprintf(stderr, "%s: unexpected path stability\n", cases[i].name);
		CHECK(stable == cases[i].stable);

		CHECK(close(fd) == 0);
		CHECK(unlinkat(directory, "child", AT_REMOVEDIR) == 0);
		CHECK(close(directory) == 0);
		CHECK(unlinkat(parent, cases[i].name, AT_REMOVEDIR) == 0);
	}
}

/* An allow entry can admit another writer even with mode 0700. The same
 * right in a deny entry only narrows access and leaves the path stable.
 * Neither entry is inherited by the child.
 */
static void
test_stable_parent_acl(bool ancestors_stable)
{
	struct group *everyone;
	acl_entry_t entry;
	acl_permset_t permissions;
	uuid_t qualifier;
	acl_t acl;
	bool stable;
	int directory, fd;

	CHECK(mkdirat(parent, "acl-parent", 0700) == 0);
	directory = openat(parent, "acl-parent", O_RDONLY | O_DIRECTORY);
	CHECK(directory != -1);
	CHECK(fchmod(directory, 0700) == 0);
	CHECK(mkdirat(directory, "child", 0700) == 0);
	fd = openat(directory, "child", O_RDONLY | O_DIRECTORY);
	CHECK(fd != -1);

	everyone = getgrnam("everyone");
	CHECK(everyone != NULL);
	CHECK(mbr_gid_to_uuid(everyone->gr_gid, qualifier) == 0);
	acl = acl_init(1);
	CHECK(acl != NULL);
	CHECK(acl_create_entry(&acl, &entry) == 0);
	CHECK(acl_set_tag_type(entry, ACL_EXTENDED_ALLOW) == 0);
	CHECK(acl_set_qualifier(entry, qualifier) == 0);
	CHECK(acl_get_permset(entry, &permissions) == 0);
	CHECK(acl_add_perm(permissions, ACL_ADD_SUBDIRECTORY) == 0);
	CHECK(acl_set_permset(entry, permissions) == 0);
	CHECK(acl_set_fd_np(directory, acl, ACL_TYPE_EXTENDED) == 0);

	CHECK(fsimg_host_stable_path(fd, &stable) == 0);
	CHECK(!stable);

	CHECK(acl_set_tag_type(entry, ACL_EXTENDED_DENY) == 0);
	CHECK(acl_set_fd_np(directory, acl, ACL_TYPE_EXTENDED) == 0);
	if (ancestors_stable) {
		CHECK(fsimg_host_stable_path(fd, &stable) == 0);
		CHECK(stable);
	}
	if (ancestors_stable) {
		/* The parent's first query checks it as an entry; the second
		 * checks its directory rights. An ACL-authorized writer then
		 * widens it and removes the entry. Sampling modes first misses
		 * the write, since that step sees mode 0700 and an empty ACL.
		 */
		CHECK(acl_set_tag_type(entry, ACL_EXTENDED_ALLOW) == 0);
		CHECK(acl_set_fd_np(directory, acl, ACL_TYPE_EXTENDED) == 0);
		raced_parent_queries = 0;
		raced_parent = directory;
		CHECK(fsimg_host_stable_path(fd, &stable) == 0);
		CHECK(raced_parent == -1 && raced_parent_queries == 2 && !stable);
	}

	CHECK(acl_free(acl) == 0);
	CHECK(close(fd) == 0);
	CHECK(unlinkat(directory, "child", AT_REMOVEDIR) == 0);
	CHECK(close(directory) == 0);
	CHECK(unlinkat(parent, "acl-parent", AT_REMOVEDIR) == 0);
}

/* A write-only regular file models x --mtree's supplied manifest fd. */
static void
test_stable_file(bool ancestors_stable)
{
	const mode_t modes[] = { 0700, 0777 };
	bool stable;
	int directory, fd;

	CHECK(mkdirat(parent, "file-parent", 0700) == 0);
	directory = openat(parent, "file-parent", O_RDONLY | O_DIRECTORY);
	CHECK(directory != -1);
	fd = openat(directory, "manifest", O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd != -1);
	for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
		if (modes[i] == 0700 && !ancestors_stable)
			continue;
		CHECK(fchmod(directory, modes[i]) == 0);
		CHECK(fsimg_host_stable_path(fd, &stable) == 0);
		CHECK(stable == (modes[i] == 0700));
	}
	CHECK(close(fd) == 0);
	CHECK(unlinkat(directory, "manifest", 0) == 0);
	CHECK(close(directory) == 0);
	CHECK(unlinkat(parent, "file-parent", AT_REMOVEDIR) == 0);
}

/* The ACL hook renames the opened target after F_GETPATH captures its name,
 * before the walk reaches it. A replacement under that name must not pass
 * as the descriptor's object. Renaming before F_GETPATH would merely give
 * it the new name and would not exercise the identity check.
 */
static void
test_stable_path_renamed(bool is_directory)
{
	bool stable;
	int fd;

	stable_target_directory = is_directory;
	if (is_directory)
		CHECK(mkdirat(parent, "stable-target", 0700) == 0);
	fd = openat(parent, "stable-target", is_directory ?
	    O_RDONLY | O_DIRECTORY : O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd != -1);
	rename_stable_target = true;
	CHECK(fsimg_host_stable_path(fd, &stable) == 0);
	CHECK(!rename_stable_target && !stable);
	CHECK(close(fd) == 0);
	CHECK(unlinkat(parent, "stable-target",
	    is_directory ? AT_REMOVEDIR : 0) == 0);
	CHECK(unlinkat(parent, "moved", is_directory ? AT_REMOVEDIR : 0) == 0);
}

/* Restore search permission before checking the result so cleanup remains
 * possible even if the inaccessible-ancestor check fails.
 */
static void
test_stable_path_inaccessible(void)
{
	bool stable;
	int directory, fd, result;

	if (geteuid() == 0) {
		fprintf(stderr, "stable path: skipping inaccessible ancestor as root\n");
		return;
	}
	CHECK(mkdirat(parent, "inaccessible", 0700) == 0);
	directory = openat(parent, "inaccessible", O_RDONLY | O_DIRECTORY);
	CHECK(directory != -1);
	CHECK(mkdirat(directory, "child", 0700) == 0);
	fd = openat(directory, "child", O_RDONLY | O_DIRECTORY);
	CHECK(fd != -1);
	CHECK(fchmod(directory, 0000) == 0);
	result = fsimg_host_stable_path(fd, &stable);
	CHECK(fchmod(directory, 0700) == 0);
	CHECK(result == -1 && !stable);
	CHECK(close(fd) == 0);
	CHECK(unlinkat(directory, "child", AT_REMOVEDIR) == 0);
	CHECK(close(directory) == 0);
	CHECK(unlinkat(parent, "inaccessible", AT_REMOVEDIR) == 0);
}
#endif

static void
test_stable_path(void)
{
	bool stable;

#ifdef __APPLE__
	bool suitable = stable_fixture_suitable();

	test_stable_final_owner();
	if (suitable) {
		CHECK(fsimg_host_stable_path(parent, &stable) == 0);
		CHECK(stable);
	}
	test_stable_parent_modes(suitable);
	test_stable_parent_acl(suitable);
	test_stable_file(suitable);
	if (suitable) {
		test_stable_path_renamed(true);
		test_stable_path_renamed(false);
		test_stable_path_inaccessible();
	}
#else
	errno = 0;
	CHECK(fsimg_host_stable_path(parent, &stable) == -1 && errno == ENOTSUP);
#endif
}

int
main(void)
{
	char path[] = "private-fixture-XXXXXX";

	CHECK(mkdtemp(path) != NULL);
	parent = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	CHECK(parent != -1);
	test_fresh();
	test_taken();
	test_shared_replacement();
	test_populated_replacement();
	test_remove_other_object();
	test_link_replacement();
	test_mode_raced_with_acl();
	test_stable_path();
	CHECK(close(parent) == 0);
	CHECK(rmdir(path) == 0);
	return (0);
}
