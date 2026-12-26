// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Writing files, without ever losing one.
 *
 * A new file is written under a hidden name first. Only when all of it is on
 * the disk does it get its real name, and only if nothing else has that name:
 * there is never half a file, whatever ends us in between. An original that is
 * replaced goes to the trash; without a trash nothing is replaced.
 *
 * These can take a while on slow disks and run in a thread of their own.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "app.h"

static void set_error(GError **error, const char *format, ...) G_GNUC_PRINTF(2, 3);

static void set_error(GError **error, const char *format, ...)
{
	va_list args;

	va_start(args, format);
	*error = g_error_new_valist(G_IO_ERROR, G_IO_ERROR_FAILED, format, args);
	va_end(args);
}

bool same_file(const struct stat *a, const struct stat *b)
{
	return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
	       a->st_mtim.tv_sec == b->st_mtim.tv_sec && a->st_mtim.tv_nsec == b->st_mtim.tv_nsec;
}

/* Everything, down to the disk. */
static bool fill(int fd, int data, uint64_t size)
{
	const char *from = mmap(NULL, size, PROT_READ, MAP_SHARED, data, 0);
	uint64_t done = 0;
	int failed = 0;

	if (from == MAP_FAILED)
		return false;
	while (done < size && !failed) {
		ssize_t n = write(fd, from + done, MIN(size - done, 1 << 24));

		if (n >= 0)
			done += n;
		else if (errno != EINTR)
			failed = errno;
	}
	munmap((void *)from, size);
	if (!failed && fsync(fd) && errno != EINVAL && errno != EROFS)
		failed = errno;
	errno = failed;
	return !failed;
}

/* So that the new name itself is on the disk, too. */
static void sync_folder(const char *folder)
{
	int fd = open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

	if (fd >= 0) {
		fsync(fd);
		close(fd);
	}
}

/* All of the new file, under a hidden name. Its path; NULL: see errno. */
static char *write_hidden(const char *folder, mode_t mode, int data, uint64_t size)
{
	char *path = g_build_filename(folder, ".plainview-XXXXXX", NULL);
	int fd = g_mkstemp_full(path, O_WRONLY | O_CLOEXEC, mode), failed = 0;

	if (fd < 0 || !fill(fd, data, size))
		failed = errno;
	if (fd >= 0 && close(fd) && !failed)
		failed = errno;
	if (!failed)
		return path;
	if (fd >= 0)
		unlink(path);
	g_free(path);
	errno = failed;
	return NULL;
}

/* Its real name, if nothing has that name yet. 0, or what went wrong. */
static int give_name(const char *hidden, const char *path)
{
	int fd, failed;

	if (!renameat2(AT_FDCWD, hidden, AT_FDCWD, path, RENAME_NOREPLACE))
		return 0;
	if (errno != EINVAL && errno != ENOSYS)
		return errno;
	/* some network disks don't know that one */
	if (!link(hidden, path)) {
		unlink(hidden);
		return 0;
	}
	if (errno == EEXIST)
		return errno;
	/* nor that one: take the name with an empty file, and put ours over it */
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;
	close(fd);
	if (!rename(hidden, path))
		return 0;
	failed = errno;
	unlink(path);
	return failed;
}

/* photo.jpg, photo-edited.jpg and photo-edited-2.jpg are all "photo" */
static char *stem_of(const char *name)
{
	const char *dot = strrchr(name, '.');
	char *stem = g_strndup(name, dot && dot != name ? (size_t)(dot - name) : strlen(name));
	GRegex *edited = g_regex_new("-edited(-[0-9]+)?$", 0, 0, NULL);
	char *clean = g_regex_replace_literal(edited, stem, -1, 0, "", 0, NULL);

	g_regex_unref(edited);
	if (!clean || !*clean) {	/* a name that isn't text, or nothing left */
		g_free(clean);
		return stem;
	}
	g_free(stem);
	return clean;
}

static char *write_new(const char *folder, const char *stem, const char *suffix, mode_t mode,
		       int data, uint64_t size, GError **error)
{
	char *hidden = write_hidden(folder, mode, data, size), *path = NULL;
	int failed = hidden ? EEXIST : errno;

	for (unsigned n = 1; hidden && failed == EEXIST && n < 100000; n++) {
		g_free(path);
		path = n == 1 ? g_strdup_printf("%s/%s-edited.%s", folder, stem, suffix) :
				g_strdup_printf("%s/%s-edited-%u.%s", folder, stem, n, suffix);
		failed = give_name(hidden, path);
	}
	if (failed) {
		if (hidden)
			unlink(hidden);
		g_clear_pointer(&path, g_free);
		set_error(error, "%s", g_strerror(failed));
	} else {
		sync_folder(folder);
	}
	g_free(hidden);
	errno = failed;
	return path;
}

/* Next to the original, or in Pictures if we may not write there. The new path. */
char *file_save_copy(const struct target *t, int data, uint64_t size, GError **error)
{
	/* a private photo stays private */
	mode_t mode = t->path ? (t->stamp.st_mode & 0666) | 0600 : 0666;
	char *stem = stem_of(t->name), *folder, *path = NULL;
	const char *dot = strrchr(t->name, '.');
	const char *suffix = t->suffix ? t->suffix : dot ? dot + 1 : "png";
	const char *pictures = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
	const size_t rest = strlen("-edited-99999.") + strlen(suffix);
	size_t length = strlen(stem);
	bool elsewhere = true;

	/* the longest names have no room for ours; don't cut a letter in half */
	while (length > 1 && (length + rest > NAME_MAX || ((unsigned char)stem[length] & 0xc0) == 0x80))
		length--;
	stem[length] = 0;

	if (t->path) {
		folder = g_path_get_dirname(t->path);
		path = write_new(folder, stem, suffix, mode, data, size, error);
		elsewhere = !path && (errno == EACCES || errno == EPERM || errno == EROFS);
		g_free(folder);
	}
	if (!path && elsewhere) {
		g_clear_error(error);
		path = write_new(pictures ? pictures : g_get_home_dir(), stem, suffix, mode, data, size,
				 error);
	}
	g_free(stem);
	return path;
}

/* 0 if the original is in the trash now. */
static int trash_original(const char *path, const struct stat *stamp, GError **error)
{
	GFile *file;
	struct stat now;
	bool gone;

	if (stat(path, &now)) {
		set_error(error, "%s", g_strerror(errno));
		return -1;
	}
	if (!same_file(&now, stamp)) {
		set_error(error, "the file was changed by another program");
		return -1;
	}
	file = g_file_new_for_path(path);
	gone = g_file_trash(file, NULL, NULL);
	g_object_unref(file);
	if (!gone)
		set_error(error, "no trash on this disk. Save as copy instead");
	return gone ? 0 : -1;
}

/* In the place of the original, which goes to the trash. */
char *file_replace(const struct target *t, int data, uint64_t size, GError **error)
{
	char *path = realpath(t->path, NULL), *folder, *hidden, *name, *done = NULL;

	if (!path) {
		set_error(error, "%s", g_strerror(errno));
		return NULL;
	}
	folder = g_path_get_dirname(path);
	hidden = write_hidden(folder, 0600, data, size);
	if (!hidden) {
		set_error(error, "%s", g_strerror(errno));
		goto out;
	}
	if (chmod(hidden, t->stamp.st_mode & 0777))
		errno = 0;	/* a disk without permissions */

	/* the new one is safe; only now look at the original again, and touch it */
	if (trash_original(path, &t->stamp, error)) {
		unlink(hidden);
	} else if (give_name(hidden, path)) {	/* very unlikely; both still exist, say where */
		name = g_path_get_basename(hidden);
		set_error(error, "the original is in the trash, the new one is %s next to it", name);
		g_free(name);
	} else {
		sync_folder(folder);
		done = g_strdup(path);
	}
out:
	g_free(hidden);
	g_free(folder);
	free(path);
	return done;
}
