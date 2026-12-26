// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Writing files, without ever losing one.
 *
 * A copy gets a name that didn't exist: the system itself refuses to open it
 * otherwise. An original is only replaced when the new file is complete on the
 * disk, and it goes to the trash; without a trash nothing is replaced.
 *
 * These can take a while on slow disks and run in a thread of their own.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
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
	for (unsigned n = 1; n < 100000; n++) {
		char *path = n == 1 ? g_strdup_printf("%s/%s-edited.%s", folder, stem, suffix) :
				      g_strdup_printf("%s/%s-edited-%u.%s", folder, stem, n, suffix);
		int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
		int failed = 0;

		if (fd < 0 && errno == EEXIST) {
			g_free(path);
			continue;
		}
		if (fd < 0)
			failed = errno;
		else if (!fill(fd, data, size))
			failed = errno;
		if (fd >= 0 && close(fd) && !failed)
			failed = errno;
		if (!failed) {
			sync_folder(folder);
			return path;
		}
		if (fd >= 0)
			unlink(path);	/* our own, half written: the disk is full */
		g_free(path);
		set_error(error, "%s", g_strerror(failed));
		errno = failed;
		return NULL;
	}
	set_error(error, "too many copies");
	return NULL;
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
	bool elsewhere = true;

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

/* In the place of the original, which goes to the trash. */
char *file_replace(const struct target *t, int data, uint64_t size, GError **error)
{
	char *path = realpath(t->path, NULL), *folder, *new;
	GFile *original;
	struct stat now;
	int fd;

	if (!path || stat(path, &now)) {
		set_error(error, "%s", g_strerror(errno));
		free(path);
		return NULL;
	}
	if (!same_file(&now, &t->stamp)) {
		set_error(error, "the file was changed by another program");
		free(path);
		return NULL;
	}
	folder = g_path_get_dirname(path);
	new = g_build_filename(folder, ".plainview-XXXXXX", NULL);
	fd = g_mkstemp_full(new, O_WRONLY | O_CLOEXEC, 0600);
	if (fd < 0) {
		set_error(error, "%s", g_strerror(errno));
		goto out;
	}
	if (!fill(fd, data, size)) {
		set_error(error, "%s", g_strerror(errno));
		close(fd);
		goto drop;
	}
	if (fchmod(fd, now.st_mode & 0777))
		errno = 0;	/* a disk without permissions */
	if (close(fd)) {
		set_error(error, "%s", g_strerror(errno));
		goto drop;
	}

	/* the new one is safe; only now touch the original */
	original = g_file_new_for_path(path);
	if (!g_file_trash(original, NULL, NULL)) {
		g_object_unref(original);
		set_error(error, "no trash on this disk. Save as copy instead");
		goto drop;
	}
	g_object_unref(original);
	if (renameat2(AT_FDCWD, new, AT_FDCWD, path, RENAME_NOREPLACE) &&
	    ((errno != EINVAL && errno != ENOSYS) || rename(new, path))) {
		/* very unlikely; both files still exist, say where */
		set_error(error, "the original is in the trash, the new one is %s", new);
		goto out;
	}
	sync_folder(folder);
	g_free(new);
	g_free(folder);
	new = g_strdup(path);
	free(path);
	return new;
drop:
	unlink(new);
out:
	g_free(new);
	g_free(folder);
	free(path);
	return NULL;
}
