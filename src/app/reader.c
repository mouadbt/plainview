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
	guint watch, limit;
	unsigned owed;		/* answers it still has to give */
	reader_func *func;
	gpointer data;
};

extern char **environ;

/* File names and what a reader says can contain commands for the terminal: not with us. */
void complain(const char *format, ...)
{
	va_list args;
	char *text, *valid;

	va_start(args, format);
	text = g_strdup_vprintf(format, args);
	va_end(args);
	valid = g_utf8_make_valid(text, -1);
	fputs("plainview: ", stderr);
	for (char *p = valid; *p; p = g_utf8_next_char(p))
		if (g_unichar_iscntrl(g_utf8_get_char(p)))
			fputc('?', stderr);
		else
			fwrite(p, 1, g_utf8_next_char(p) - p, stderr);
	fputc('\n', stderr);
	g_free(valid);
	g_free(text);
}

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
	if (r->limit)
		g_source_remove(r->limit);
	close(r->socket);
	kill(r->process, SIGKILL);	/* it is ours until on_exit_of() */
	g_child_watch_add(r->process, on_exit_of, NULL);
	g_free(r);
}

static void reader_broke(struct reader *r)
{
	reader_func *func = r->func;
	gpointer user = r->data;

	reader_stop(r);
	func(NULL, -1, user);
}

static gboolean on_limit(gpointer data)
{
	struct reader *r = data;

	r->limit = 0;
	reader_broke(r);
	return G_SOURCE_REMOVE;
}

void reader_limit(struct reader *r, unsigned seconds)
{
	r->limit = g_timeout_add_seconds(seconds, on_limit, r);
}

static gboolean on_message(int fd, GIOCondition condition, gpointer data)
{
	struct reader *r = data;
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
	for (struct cmsghdr *c = n >= 0 ? CMSG_FIRSTHDR(&message) : NULL; c; c = CMSG_NXTHDR(&message, c))
		for (size_t at = CMSG_LEN(0); c->cmsg_type == SCM_RIGHTS && at < c->cmsg_len; at += sizeof(int)) {
			if (file >= 0)
				close(file);	/* it should be one; don't collect them */
			memcpy(&file, (char *)c + at, sizeof(int));
		}
	if (n == sizeof(reply) && reply.version == PROTO_VERSION && r->owed) {
		reply.text[sizeof(reply.text) - 1] = 0;
		r->owed--;
		r->func(&reply, file, r->data);	/* may stop the reader: don't touch it after this */
	} else {	/* the end, or nobody asked for this */
		reader_broke(r);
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
		complain("can't start %s: %s", codec_path(), g_strerror(failed));
		close(ends[0]);
		return NULL;
	}
	r = g_new(struct reader, 1);
	*r = (struct reader){ .socket = ends[0], .process = process, .owed = 1, .func = func, .data = data };
	r->watch = g_unix_fd_add(ends[0], G_IO_IN | G_IO_HUP | G_IO_ERR, on_message, r);
	return r;
}

void reader_ask(struct reader *r, const struct ask *ask)
{
	/* if it died, on_message() will hear of that */
	if (send(r->socket, ask, sizeof(*ask), MSG_NOSIGNAL | MSG_DONTWAIT) == sizeof(*ask))
		r->owed++;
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
 * Sealed: the reader can't take the memory away or change it any more, so wrong
 * bytes are the worst it can send. A file on a disk has no seals (-1).
 */
bool reader_sealed(int fd, uint64_t size)
{
	const int wanted = F_SEAL_SHRINK | F_SEAL_WRITE;
	int seals = fcntl(fd, F_GET_SEALS);
	struct stat st;

	return seals >= 0 && (seals & wanted) == wanted && !fstat(fd, &st) && (uint64_t)st.st_size >= size;
}

/* The pixels stay where the reader put them. */
cairo_surface_t *reader_surface(const struct reply *r, int fd)
{
	static const cairo_user_data_key_t key;
	cairo_format_t format = r->flags & IS_OPAQUE ? CAIRO_FORMAT_RGB24 : CAIRO_FORMAT_ARGB32;
	uint64_t size = (uint64_t)r->stride * r->h;
	cairo_surface_t *surface;
	struct map *map;
	void *data;

	if (fd < 0 || !r->w || !r->h || r->w > MAX_SIDE || r->h > MAX_SIDE || r->stride != r->w * 4 ||
	    !(r->width >= 1e-3 && r->width < 1e9 && r->height >= 1e-3 && r->height < 1e9) ||
	    !reader_sealed(fd, size))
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
