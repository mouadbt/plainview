// SPDX-License-Identifier: GPL-3.0-or-later
/* One image of the list: getting its pixels from a reader, and more of them when needed. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "viewer.h"

struct picture *picture_new(struct viewer *v, unsigned index)
{
	struct picture *p = g_new0(struct picture, 1);
	const char *dot;
	char *name;

	p->refs = 1;
	p->v = v;
	p->index = index;
	p->fd = -1;
	p->file = g_object_ref(v->files->pdata[index]);
	p->path = g_file_get_path(p->file);
	name = g_file_get_basename(p->file);
	dot = name ? strrchr(name, '.') : NULL;
	p->format = dot ? format_of(dot + 1) : NULL;
	if (p->format) {
		g_strlcpy(p->ext, p->format->ext, sizeof(p->ext));
		p->magick = p->format->rare;
	}
	g_free(name);
	return p;
}

struct picture *picture_ref(struct picture *p)
{
	p->refs++;
	return p;
}

void picture_unref(struct picture *p)
{
	if (!p || --p->refs)
		return;
	if (p->reader)
		reader_stop(p->reader);
	if (p->full_reader)
		reader_stop(p->full_reader);
	if (p->timer)
		g_source_remove(p->timer);
	if (p->preview)
		cairo_surface_destroy(p->preview);
	if (p->full)
		cairo_surface_destroy(p->full);
	if (p->fd >= 0)
		close(p->fd);
	g_object_unref(p->file);
	g_free(p->path);
	g_free(p->error);
	g_free(p->first_error);
	g_free(p);
}

static void picture_fail(struct picture *p, const char *why)
{
	char *name = g_file_get_parse_name(p->file), *base = g_path_get_basename(name);

	p->state = FAILED;
	p->error = g_strdup_printf(strstr(why, "needs ImageMagick") ?
				   "Can't open %s: it needs ImageMagick" : "Can't open %s", base);
	g_printerr("Can't open %s: %s\n", base, why);
	g_free(base);
	g_free(name);
	viewer_picture_done(p->v, p);
}

static void picture_read(struct picture *p);

/* Not a format of ours, or our libraries choke on it: ImageMagick may do better. */
static void picture_retry(struct picture *p, const struct reply *r)
{
	const char *why = r ? r->text : "the reader broke on it";

	if (p->magick || !p->format) {
		picture_fail(p, p->first_error ? p->first_error : why);
		return;
	}
	if (!r || r->reason == FAIL_BROKEN)
		p->first_error = g_strdup(why);
	p->magick = true;
	picture_read(p);
}

static gboolean next_frame(gpointer data)
{
	struct picture *p = data;

	p->timer = 0;
	if (p->reader)
		reader_ask(p->reader, &(struct ask){ .kind = ASK_NEXT });
	return G_SOURCE_REMOVE;
}

/* The next frame of an animation, when it is time and we are on the screen. */
void picture_play(struct picture *p)
{
	if (p->flags & IS_ANIMATED && p->reader && !p->timer && p == p->v->pic)
		p->timer = g_timeout_add(MAX(10, p->delay), next_frame, p);
}

static void on_view(const struct reply *r, int fd, gpointer data)
{
	struct picture *p = data;
	cairo_surface_t *surface;

	if (!r || r->kind != REPLY_PIXELS) {
		if (r)
			reader_stop(p->reader);
		p->reader = NULL;
		if (p->state == LOADING)
			picture_retry(p, r);
		return;
	}
	if (p->state == LOADING && r->flags & IS_VECTOR) {
		if (!(r->width > 0 && r->width < 1e6 && r->height > 0 && r->height < 1e6)) {
			reader_stop(p->reader);
			p->reader = NULL;
			picture_fail(p, "the reader sent nonsense");
			return;
		}
		p->w = r->width;
		p->h = r->height;
		p->flags = IS_VECTOR;
		p->state = READY;
		viewer_picture_done(p->v, p);
		return;
	}

	surface = reader_surface(r, fd);
	if (!surface) {
		reader_stop(p->reader);
		p->reader = NULL;
		if (p->state == LOADING)
			picture_fail(p, "the reader sent nonsense");
		return;
	}
	if (p->preview)
		cairo_surface_destroy(p->preview);
	p->preview = surface;
	p->delay = r->delay;
	if (p->state == LOADING) {
		p->w = rint(r->width);
		p->h = rint(r->height);
		p->flags = r->flags & ~IS_VECTOR;
		p->state = READY;
		if (!(p->flags & IS_ANIMATED)) {	/* it has done its work */
			reader_stop(p->reader);
			p->reader = NULL;
		}
		viewer_picture_done(p->v, p);
		return;
	}
	p->drawn = p->asked;
	p->drawing = false;
	if (p == p->v->pic) {
		screen_forget(p->v);
		picture_play(p);
		gtk_widget_queue_draw(p->v->area);
	}
}

static void picture_read(struct picture *p)
{
	char w[16], h[16];
	const char *arguments[] = { "view", p->ext, w, h, p->magick ? "magick" : NULL, NULL };

	g_snprintf(w, sizeof(w), "%d", p->v->screen_w);
	g_snprintf(h, sizeof(h), "%d", p->v->screen_h);
	p->reader = reader_start(p->fd, arguments, on_view, p);
	if (!p->reader)
		picture_fail(p, "can't start the reader");
}

static void on_full(const struct reply *r, int fd, gpointer data)
{
	struct picture *p = data;

	if (r)
		reader_stop(p->full_reader);
	p->full_reader = NULL;
	if (r && r->kind == REPLY_PIXELS)
		p->full = reader_surface(r, fd);
	if (!p->full)
		p->flags |= IS_WHOLE;	/* don't ask again: what we have must do */
	if (p == p->v->pic)
		gtk_widget_queue_draw(p->v->area);
}

/* Zoomed in: now every pixel counts. */
void picture_need_full(struct picture *p)
{
	const char *arguments[] = { "view", p->ext, "0", "0", p->magick ? "magick" : NULL, NULL };

	if (!p->full && !p->full_reader)
		p->full_reader = reader_start(p->fd, arguments, on_full, p);
}

/* Not on the screen any more: all the pixels go, the preview can stay. */
void picture_rest(struct picture *p)
{
	if (p->full_reader)
		reader_stop(p->full_reader);
	p->full_reader = NULL;
	g_clear_pointer(&p->full, cairo_surface_destroy);
}

/* One at a time. When it is there, the next draw asks for what it needs by then. */
void picture_need_drawing(struct picture *p, const struct ask *ask)
{
	if (p->drawing || !p->reader)
		return;
	p->asked = *ask;
	p->drawing = true;
	reader_ask(p->reader, ask);
}

static void on_fetched(GObject *file, GAsyncResult *result, gpointer data)
{
	struct picture *p = data;
	GError *error = NULL;
	char *content = NULL;
	gsize size = 0, done = 0;

	if (g_file_load_contents_finish(G_FILE(file), result, &content, &size, NULL, &error))
		p->fd = memfd_create("file", MFD_CLOEXEC);
	while (p->fd >= 0 && done < size) {
		ssize_t n = write(p->fd, content + done, size - done);

		if (n < 0 && errno != EINTR)
			break;
		done += MAX(n, 0);
	}
	g_free(content);
	p->stamp.st_size = size;
	if (p->refs > 1) {	/* somebody still wants it */
		if (error || p->fd < 0 || done < size)
			picture_fail(p, error ? error->message : "not enough memory");
		else
			picture_read(p);
	}
	g_clear_error(&error);
	picture_unref(p);
}

/* Not part of picture_new(): it can fail at once, and then has to be in its place already. */
void picture_open(struct picture *p)
{
	if (!p->path) {		/* on a phone or a server, without a normal path */
		GFileInfo *info = g_file_query_info(p->file, "time::modified", G_FILE_QUERY_INFO_NONE,
						    NULL, NULL);

		if (info) {
			p->stamp.st_mtime = g_file_info_get_attribute_uint64(info, "time::modified");
			g_object_unref(info);
		}
		g_file_load_contents_async(p->file, NULL, on_fetched, picture_ref(p));
		return;
	}
	p->fd = open(p->path, O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
	if (p->fd < 0 || fstat(p->fd, &p->stamp))
		picture_fail(p, g_strerror(errno));
	else if (!S_ISREG(p->stamp.st_mode))
		picture_fail(p, "not a normal file");
	else
		picture_read(p);
}
