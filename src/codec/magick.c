// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * The rare formats: ImageMagick turns them into a PNG for us, if it is there.
 *
 * It runs in a box of its own: it may read what is installed and this one
 * image, and write nothing but its answer. The image reaches it as an open
 * file, never by name, so a name can't be mistaken for an option.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

#include "../formats.h"
#include "codec.h"

static bool installed(const char *program)
{
	const char *path = getenv("PATH");
	char full[4096];

	for (path = path && *path ? path : "/usr/local/bin:/usr/bin:/bin"; *path;) {
		int n = strcspn(path, ":");

		if (n && snprintf(full, sizeof(full), "%.*s/%s", n, path, program) < (int)sizeof(full) &&
		    !access(full, X_OK))
			return true;
		path += n + (path[n] == ':');
	}
	return false;
}

_Noreturn static void run(const char *program, const char *kind, bool deep, int answer)
{
	char image[64], memory[32];
	int null = open("/dev/null", O_WRONLY);
	const char *const arguments[] = {
		program, "-limit", "memory", memory, "-limit", "map", memory, "-limit", "disk", "0",
		image, "-auto-orient", "-define", "png:compression-level=1",
		"-define", "png:compression-filter=1", "-depth", deep ? "16" : "8", "png:-", NULL,
	};

	prctl(PR_SET_PDEATHSIG, SIGKILL);
	setrlimit(RLIMIT_CPU, &(struct rlimit){ 120, 120 });
	snprintf(image, sizeof(image), "%s:/proc/self/fd/0[0]", kind);
	snprintf(memory, sizeof(memory), "%lluMiB", (unsigned long long)memory_limit >> 20);
	dup2(answer, STDOUT_FILENO);
	close(SOCKET_FD);	/* it has nothing to tell the window */
	if (null >= 0)
		dup2(null, STDERR_FILENO);
	box_lock(BOX_PROGRAM);
	execvp(program, (char *const *)arguments);
	_exit(127);
}

void magick_read(const struct input *in, struct image *img)
{
	const struct format *format = format_of(in->ext);
	const char *program = installed("magick") ? "magick" : installed("convert") ? "convert" : NULL;
	struct output png = { 0 };
	int ends[2];
	pid_t child;

	if (!format)
		fail(FAIL_UNKNOWN, "not an image we know");
	if (!program)
		fail(FAIL_NO_MAGICK, "needs ImageMagick, which is not installed");
	if (pipe2(ends, O_CLOEXEC) || (child = fork()) < 0)
		fail(FAIL_BROKEN, "%s", strerror(errno));
	if (!child)
		run(program, format->magick ? format->magick : format->ext, in->save, ends[1]);
	close(ends[1]);
	box_lock(BOX_PIXELS);

	for (;;) {
		static uint8_t piece[1 << 16];
		ssize_t n = read(ends[0], piece, sizeof(piece));

		if (n > 0)
			output_add(&png, piece, n);
		else if (!n || errno != EINTR)
			break;
	}
	if (png.size < 8)
		fail(FAIL_BROKEN, "ImageMagick can't read it");
	png_read_one(png.data, png.size, in->save, img);
	img->upright = true;
}
