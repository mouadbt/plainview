// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * For LD_PRELOAD: a bad disk, only for the files plainview writes in a test.
 *
 *   SLOW_WRITE	ms for every 1000 bytes
 *   SLOW_SYNC	ms at the end of a file
 *   SLOW_NAME	ms before a file gets its name
 *   DISK_FULL	nothing fits
 *   OLD_DISK	it can't refuse to overwrite, and knows no links
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void wait_for(const char *name)
{
	const char *ms = getenv(name);

	if (ms)
		usleep(atoi(ms) * 1000);
}

static int ours(int fd)
{
	char link[64], path[4096];
	ssize_t n;

	snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
	n = readlink(link, path, sizeof(path) - 1);
	path[n < 0 ? 0 : n] = 0;
	return strstr(path, "/.plainview-") != NULL;
}

ssize_t write(int fd, const void *data, size_t n)
{
	ssize_t (*real)(int, const void *, size_t);

	*(void **)&real = dlsym(RTLD_NEXT, "write");
	if (ours(fd)) {
		if (getenv("SLOW_WRITE") && n > 1000)
			n = 1000;
		wait_for("SLOW_WRITE");
		if (getenv("DISK_FULL")) {
			errno = ENOSPC;
			return -1;
		}
	}
	return real(fd, data, n);
}

int fsync(int fd)
{
	int (*real)(int);

	*(void **)&real = dlsym(RTLD_NEXT, "fsync");
	if (ours(fd))
		wait_for("SLOW_SYNC");
	return real(fd);
}

int renameat2(int from_folder, const char *from, int to_folder, const char *to, unsigned flags)
{
	int (*real)(int, const char *, int, const char *, unsigned);

	*(void **)&real = dlsym(RTLD_NEXT, "renameat2");
	wait_for("SLOW_NAME");
	if (getenv("OLD_DISK")) {
		errno = EINVAL;
		return -1;
	}
	return real(from_folder, from, to_folder, to, flags);
}

int link(const char *from, const char *to)
{
	int (*real)(const char *, const char *);

	*(void **)&real = dlsym(RTLD_NEXT, "link");
	if (getenv("OLD_DISK")) {
		errno = EPERM;
		return -1;
	}
	return real(from, to);
}
