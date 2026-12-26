// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Saving and copying. The edits are done again on the file itself, by a reader:
 * all its pixels, in its own colors. What we show is only a view of it.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <glib-unix.h>
#include <math.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include "viewer.h"

struct job {
	struct viewer *v;
	struct picture *p;
	GArray *steps;			/* what is being saved */
	struct edit edit;
	uint32_t w, h;			/* of the new image */
	bool replace;
	const char *kind;		/* the format to write */
	struct target target;
	struct reader *reader;
	int data;			/* the finished file, in memory */
	uint64_t size;
};

#define SAVE_LIMIT	600	/* seconds; then something is wrong */

/* Logging out, or the terminal was closed: first finish the file. */
static gboolean on_signal(gpointer data)
{
	struct viewer *v = data;

	if (!v->ended)
		g_timeout_add_seconds(10, on_signal, v);	/* longer than that nobody waits */
	else if (!v->writing)
		gtk_main_quit();
	v->ended = v->closing = true;
	return G_SOURCE_CONTINUE;
}

/* Only while we save: at all other times a signal just ends us. */
static void hold_signals(struct viewer *v, bool on)
{
	static const int numbers[] = { SIGHUP, SIGTERM, SIGINT };

	for (int i = 0; i < 3; i++) {
		if (v->signals[i])
			g_source_remove(v->signals[i]);
		v->signals[i] = on ? g_unix_signal_add(numbers[i], on_signal, v) : 0;
	}
}

static void job_end(struct job *j, const char *path, const char *error)
{
	struct viewer *v = j->v;

	viewer_saved(v, j->p->index, j->steps, j->replace, path, error);
	if (j->data >= 0)
		close(j->data);
	g_array_unref(j->steps);
	g_free(j->target.path);
	g_free(j->target.name);
	picture_unref(j->p);
	g_free(j);
	v->jobs--;
	if (!--v->saving)
		hold_signals(v, false);
	viewer_maybe_quit(v);
}

static void write_thread(GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
	struct job *j = data;
	GError *error = NULL;
	char *path = j->replace ? file_replace(&j->target, j->data, j->size, &error) :
				  file_save_copy(&j->target, j->data, j->size, &error);

	(void)source, (void)cancellable;
	if (path)
		g_task_return_pointer(task, path, g_free);
	else
		g_task_return_error(task, error);
}

static void on_written(GObject *source, GAsyncResult *result, gpointer data)
{
	GError *error = NULL;
	char *path = g_task_propagate_pointer(G_TASK(result), &error);

	(void)source;
	((struct job *)data)->v->writing--;
	job_end(data, path, error ? error->message : NULL);
	g_clear_error(&error);
	g_free(path);
}

static void job_write(struct job *j)
{
	GTask *task = g_task_new(NULL, NULL, on_written, j);

	j->v->writing++;
	g_task_set_task_data(task, j, NULL);
	g_task_run_in_thread(task, write_thread);
	g_object_unref(task);
}

/* Before the original goes: can the new file be opened, and is everything there? */
static void on_checked(const struct reply *r, int fd, gpointer data)
{
	struct job *j = data;
	bool good = r && r->kind == REPLY_PIXELS && !(r->flags & IS_DAMAGED) &&
		    r->width == j->w && r->height == j->h;

	(void)fd;
	if (r)
		reader_stop(j->reader);
	if (good)
		job_write(j);
	else
		job_end(j, NULL, "the new file came out wrong");
}

static void job_encode(struct job *j);

static void on_encoded(const struct reply *r, int fd, gpointer data)
{
	struct job *j = data;
	const char *const check[] = { "view", j->kind, "0", "0", NULL };

	if (r)
		reader_stop(j->reader);
	if (r && r->kind == REPLY_FAILED && r->reason == FAIL_NO_WRITER && !j->replace &&
	    strcmp(j->kind, "png")) {
		j->kind = j->target.suffix = "png";	/* a copy can be something else */
		job_encode(j);
		return;
	}
	if (r && r->kind == REPLY_FILE && r->size && reader_sealed(fd, r->size))
		j->data = fcntl(fd, F_DUPFD_CLOEXEC, 3);
	if (j->data < 0) {
		job_end(j, NULL, r && r->kind == REPLY_FAILED ? r->text : "the reader broke on it");
		return;
	}
	j->size = r->size;
	if (!j->replace) {
		job_write(j);
		return;
	}
	j->reader = reader_start(j->data, check, on_checked, j);
	if (j->reader)
		reader_limit(j->reader, SAVE_LIMIT);
	else
		job_end(j, NULL, "can't start the reader");
}

static struct reader *start_edit(struct picture *p, const char *kind, const struct edit *e,
				 reader_func *func, gpointer data)
{
	const uint32_t numbers[] = { e->crop.x, e->crop.y, e->crop.w, e->crop.h,
				     e->turn.mirror, e->turn.quarter };
	struct reader *reader;
	char text[6][16];

	for (int i = 0; i < 6; i++)
		g_snprintf(text[i], sizeof(text[i]), "%u", numbers[i]);
	reader = reader_start(p->fd, (const char *const[]){
		"save", p->ext, kind, text[0], text[1], text[2], text[3], text[4], text[5],
		p->magick ? "magick" : NULL, NULL }, func, data);
	if (reader)
		reader_limit(reader, SAVE_LIMIT);
	return reader;
}

static void job_encode(struct job *j)
{
	j->reader = start_edit(j->p, j->kind, &j->edit, on_encoded, j);
	if (!j->reader)
		job_end(j, NULL, "can't start the reader");
}

/* How a file of this name is written; NULL: we don't, or not in its place. */
static const char *save_kind(const char *path)
{
	const char *dot = path ? strrchr(path, '.') : NULL;
	const struct format *f = dot ? format_of(dot + 1) : NULL;

	return f ? f->save : NULL;
}

/* In what format the original could be replaced; NULL: better not. */
const char *save_can_replace(struct picture *p)
{
	char *real;
	const char *kind;

	/* what we don't show, or what ImageMagick didn't tell us about, would be lost */
	if (!p->path || p->state != READY || p->magick || !p->format || !p->format->save ||
	    p->flags & (HAS_MORE | IS_DAMAGED | IS_ANIMATED | IS_VECTOR | IS_OTHER))
		return NULL;
	real = realpath(p->path, NULL);
	kind = save_kind(real);
	free(real);
	return kind && !strcmp(kind, p->format->save) ? kind : NULL;
}

void save_start(struct viewer *v, struct picture *p, GArray *steps, struct edit edit, bool replace)
{
	struct job *j = g_new0(struct job, 1);
	struct stat now;

	j->v = v;
	j->p = picture_ref(p);
	j->steps = g_array_ref(steps);
	j->edit = edit;
	edit_size(&edit, p->w, p->h, &j->w, &j->h);
	j->replace = replace;
	j->data = -1;
	j->target.path = g_strdup(p->path);
	j->target.name = g_file_get_basename(p->file);
	j->target.stamp = p->stamp;
	j->kind = replace ? save_can_replace(p) : save_kind(j->target.name);
	v->jobs++;
	if (!v->saving++)
		hold_signals(v, true);
	if (!j->kind && !replace)
		j->kind = j->target.suffix = "png";
	if (!j->kind)
		job_end(j, NULL, "this kind of file can't be replaced");
	else if (p->path && (fstat(p->fd, &now) || !same_file(&now, &p->stamp)))
		job_end(j, NULL, "the file was changed by another program");
	else
		job_encode(j);
}

/* --- the clipboard --- */

struct copy {
	struct viewer *v;
	struct picture *p;
	struct reader *reader;
	GBytes *png;
};

static void clip_get(GtkClipboard *clipboard, GtkSelectionData *selection, guint info, gpointer data)
{
	struct copy *c = data;
	gsize size;
	gconstpointer png = g_bytes_get_data(c->png, &size);

	(void)clipboard, (void)info;
	gtk_selection_data_set(selection, gdk_atom_intern_static_string("image/png"), 8, png, size);
}

/* Somebody copied something else: ours is not needed any more. */
static void clip_clear(GtkClipboard *clipboard, gpointer data)
{
	struct copy *c = data;
	struct viewer *v = c->v;

	(void)clipboard;
	g_bytes_unref(c->png);
	g_free(c);
	v->clip = false;
	viewer_maybe_quit(v);
}

static void copy_end(struct copy *c, GBytes *png)
{
	static const GtkTargetEntry target = { (char *)"image/png", 0, 0 };
	struct viewer *v = c->v;

	picture_unref(c->p);
	c->png = png;
	v->jobs--;
	if (png && gtk_clipboard_set_with_data(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), &target, 1,
					       clip_get, clip_clear, c)) {
		v->clip = true;
		viewer_say(v, "check_circle", "Copied");
	} else {
		if (png)
			g_bytes_unref(png);
		g_free(c);
		viewer_say(v, "error", "Could not copy");
	}
	viewer_maybe_quit(v);
}

static void on_copied(const struct reply *r, int fd, gpointer data)
{
	struct copy *c = data;
	GMappedFile *map = r && r->kind == REPLY_FILE && r->size && reader_sealed(fd, r->size) ?
			   g_mapped_file_new_from_fd(fd, FALSE, NULL) : NULL;
	GBytes *png = map ? g_mapped_file_get_bytes(map) : NULL;

	if (r)
		reader_stop(c->reader);
	if (map)
		g_mapped_file_unref(map);
	copy_end(c, png);
}

static cairo_status_t add_bytes(void *array, const unsigned char *data, unsigned int size)
{
	g_byte_array_append(array, data, size);
	return CAIRO_STATUS_SUCCESS;
}

void save_copy_to_clipboard(struct viewer *v)
{
	struct picture *p = v->pic;
	struct copy *c;
	struct edit edit = v->edit;

	if (!p || p->state != READY)
		return;
	c = g_new0(struct copy, 1);
	c->v = v;
	c->p = picture_ref(p);
	v->jobs++;
	if (p->flags & IS_ANIMATED) {	/* the frame we see */
		GByteArray *png = g_byte_array_new();

		cairo_surface_write_to_png_stream(p->preview, add_bytes, png);
		copy_end(c, g_byte_array_free_to_bytes(png));
		return;
	}
	if (p->flags & IS_VECTOR) {	/* as big as we see it */
		double k = screen_scale(v) * gtk_widget_get_scale_factor(v->area);

		k = MIN(k, MIN(MAX_SIDE / p->w, MAX_SIDE / p->h));
		edit = (struct edit){ .crop = { 0, 0, MAX(1, rint(p->w * k)), MAX(1, rint(p->h * k)) } };
	}
	c->reader = start_edit(p, "copy", &edit, on_copied, c);
	if (!c->reader)
		copy_end(c, NULL);
}
