// SPDX-License-Identifier: GPL-3.0-or-later
/* Starts plainview-codec, listens to it, and trusts nothing it says. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <glib-unix.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include "app.h"

struct reader {
	int socket;
	pid_t process;
	guint watch;
	reader_func *func;
	gpointer data;
};

extern char **environ;

/* Next to us when run from the build folder, else where it was installed. */
static const char *codec_path(void)
{
	static char *path;
	char *self, *folder;

	if (path)
		return path;
	self = g_file_read_link("/proc/self/exe", NULL);
	folder = self ? g_path_get_dirname(self) : g_strdup(".");
	path = g_build_filename(folder, "plainview-codec", NULL);
	if (access(path, X_OK)) {
		g_free(path);
		path = g_build_filename(folder, "../lib/plainview/plainview-codec", NULL);
	}
	if (access(path, X_OK)) {
		g_free(path);
		path = g_strdup(LIBEXEC "/plainview-codec");
	}
	g_free(folder);
	g_free(self);
	return path;
}

static void on_exit_of(GPid process, int status, gpointer data)
{
	(void)status, (void)data;
	g_spawn_close_pid(process);
}

void reader_stop(struct reader *r)
{
	g_source_remove(r->watch);
	close(r->socket);
	kill(r->process, SIGKILL);	/* it is ours until on_exit_of() */
	g_child_watch_add(r->process, on_exit_of, NULL);
	g_free(r);
}

static gboolean on_message(int fd, GIOCondition condition, gpointer data)
{
	struct reader *r = data;
	reader_func *func = r->func;
	gpointer user = r->data;
	struct reply reply;
	union {
		struct cmsghdr align;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct iovec part = { &reply, sizeof(reply) };
	struct msghdr message = {
		.msg_iov = &part, .msg_iovlen = 1,
		.msg_control = control.space, .msg_controllen = sizeof(control.space),
	};
	int file = -1;
	ssize_t n;

	(void)condition;
	n = recvmsg(fd, &message, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return G_SOURCE_CONTINUE;
	for (struct cmsghdr *c = n > 0 ? CMSG_FIRSTHDR(&message) : NULL; c; c = CMSG_NXTHDR(&message, c))
		for (size_t at = CMSG_LEN(0); c->cmsg_type == SCM_RIGHTS && at < c->cmsg_len; at += sizeof(int)) {
			if (file >= 0)
				close(file);	/* it should be one; don't collect them */
			memcpy(&file, (char *)c + at, sizeof(int));
		}
	if (n == sizeof(reply) && reply.version == PROTO_VERSION) {
		reply.text[sizeof(reply.text) - 1] = 0;
		func(&reply, file, user);	/* may stop the reader: don't touch it after this */
	} else {
		reader_stop(r);
		func(NULL, -1, user);
	}
	if (file >= 0)
		close(file);
	return G_SOURCE_CONTINUE;	/* reader_stop() takes it away */
}

struct reader *reader_start(int image, const char *const *arguments, reader_func *func, gpointer data)
{
	posix_spawn_file_actions_t actions;
	posix_spawnattr_t attributes;
	struct reader *r;
	sigset_t none, usual;
	const char *argv[16] = { "plainview-codec" };
	int ends[2], failed;
	pid_t process;

	for (int i = 0; arguments[i] && i < 14; i++)
		argv[i + 1] = arguments[i];
	if (image < 0 || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ends))
		return NULL;

	/* image and socket may have any number, 3 among them: move them out of the way */
	image = fcntl(image, F_DUPFD_CLOEXEC, 10);
	failed = fcntl(ends[1], F_DUPFD_CLOEXEC, 10);
	close(ends[1]);
	ends[1] = failed;

	sigemptyset(&none);
	sigemptyset(&usual);
	sigaddset(&usual, SIGPIPE);
	posix_spawnattr_init(&attributes);
	posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
	posix_spawnattr_setsigmask(&attributes, &none);
	posix_spawnattr_setsigdefault(&attributes, &usual);
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, image, IMAGE_FD);
	posix_spawn_file_actions_adddup2(&actions, ends[1], SOCKET_FD);
	if (!g_getenv("PLAINVIEW_DEBUG")) {	/* libraries like to grumble */
		posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
		posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
	}
	failed = image < 0 || ends[1] < 0 ? EMFILE :
		 posix_spawn(&process, codec_path(), &actions, &attributes, (char *const *)argv, environ);
	posix_spawn_file_actions_destroy(&actions);
	posix_spawnattr_destroy(&attributes);
	if (image >= 0)
		close(image);
	if (ends[1] >= 0)
		close(ends[1]);
	if (failed) {
		g_printerr("plainview: can't start %s: %s\n", codec_path(), g_strerror(failed));
		close(ends[0]);
		return NULL;
	}
	r = g_new(struct reader, 1);
	*r = (struct reader){ ends[0], process, 0, func, data };
	r->watch = g_unix_fd_add(ends[0], G_IO_IN | G_IO_HUP | G_IO_ERR, on_message, r);
	return r;
}

void reader_ask(struct reader *r, const struct ask *ask)
{
	if (send(r->socket, ask, sizeof(*ask), MSG_NOSIGNAL | MSG_DONTWAIT) < 0)
		return;	/* it died; on_message() will hear of that */
}

struct map {
	void *data;
	size_t size;
};

static void unmap(void *data)
{
	struct map *m = data;

	munmap(m->data, m->size);
	g_free(m);
}

/*
 * The pixels stay where the reader put them. Sealed: it can't take the memory
 * away or change it any more, so wrong numbers are the worst it can send.
 */
cairo_surface_t *reader_surface(const struct reply *r, int fd)
{
	static const cairo_user_data_key_t key;
	const int seals = F_SEAL_SHRINK | F_SEAL_WRITE;
	cairo_format_t format = r->flags & IS_OPAQUE ? CAIRO_FORMAT_RGB24 : CAIRO_FORMAT_ARGB32;
	uint64_t size = (uint64_t)r->stride * r->h;
	cairo_surface_t *surface;
	struct stat st;
	struct map *map;
	void *data;

	if (fd < 0 || !r->w || !r->h || r->w > MAX_SIDE || r->h > MAX_SIDE || r->stride != r->w * 4 ||
	    !(r->width >= 1e-3 && r->width < 1e9 && r->height >= 1e-3 && r->height < 1e9) ||
	    fstat(fd, &st) || (uint64_t)st.st_size < size || (fcntl(fd, F_GET_SEALS) & seals) != seals)
		return NULL;
	data = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
	if (data == MAP_FAILED)
		return NULL;
	map = g_new(struct map, 1);
	*map = (struct map){ data, size };
	surface = cairo_image_surface_create_for_data(data, format, r->w, r->h, r->stride);
	if (cairo_surface_status(surface) ||
	    cairo_surface_set_user_data(surface, &key, map, unmap)) {
		cairo_surface_destroy(surface);
		unmap(map);
		return NULL;
	}
	return surface;
}
