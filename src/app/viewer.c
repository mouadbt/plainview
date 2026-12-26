// SPDX-License-Identifier: GPL-3.0-or-later
/* The window: which image, which edits, and every command. */
#include <malloc.h>
#include <string.h>

#include "viewer.h"

static void redraw(struct viewer *v)
{
	gtk_widget_queue_draw(v->area);
}

void viewer_cursor(struct viewer *v, const char *name)
{
	GdkWindow *window = gtk_widget_get_window(v->area);
	GdkCursor *cursor;

	if (!window)
		return;
	cursor = name ? gdk_cursor_new_from_name(gdk_window_get_display(window), name) : NULL;
	gdk_window_set_cursor(window, cursor);
	if (cursor)
		g_object_unref(cursor);
}

/* --- messages --- */

static gboolean clear_note(gpointer data)
{
	struct viewer *v = data;

	g_clear_pointer(&v->note, g_free);
	v->note_timer = 0;
	redraw(v);
	return G_SOURCE_REMOVE;
}

/* A short message that goes away by itself. */
void viewer_say(struct viewer *v, const char *icon, const char *format, ...)
{
	va_list args;
	char *text;

	if (v->note_timer)
		g_source_remove(v->note_timer);
	g_free(v->note);
	g_free(v->last_note);
	va_start(args, format);
	text = g_strdup_vprintf(format, args);
	va_end(args);
	v->note = g_utf8_make_valid(text, -1);
	g_free(text);
	v->last_note = g_strdup(v->note);	/* drawn while it leaves */
	v->note_icon = icon;
	v->note_timer = g_timeout_add(3000, clear_note, v);
	redraw(v);
}

/* --- edits --- */

static void free_edits(gpointer data)
{
	struct edits *e = data;

	g_array_unref(e->steps);
	if (e->saved)
		g_array_unref(e->saved);
	g_free(e);
}

static struct edits *edits_of(struct viewer *v, unsigned index)
{
	return g_hash_table_lookup(v->edits, GUINT_TO_POINTER(index));
}

static bool same_steps(const GArray *a, const GArray *b)
{
	bool same = a->len == b->len;

	for (guint i = 0; same && i < a->len; i++) {
		const struct step *s = &g_array_index(a, struct step, i);
		const struct step *t = &g_array_index(b, struct step, i);

		same = s->crop == t->crop && !memcmp(&s->rect, &t->rect, sizeof(s->rect)) &&
		       s->turn.mirror == t->turn.mirror && s->turn.quarter == t->turn.quarter;
	}
	return same;
}

static bool unsaved(struct viewer *v, unsigned index)
{
	struct edits *e = edits_of(v, index);

	return e && e->steps->len && !(e->saved && same_steps(e->steps, e->saved));
}

static void update_title(struct viewer *v)
{
	char *name = g_file_get_parse_name(v->files->pdata[v->index]);
	char *base = g_path_get_basename(name);
	char *title = g_strconcat(base, unsaved(v, v->index) ? " *" : NULL, NULL);

	gtk_window_set_title(GTK_WINDOW(v->window), title);
	g_free(title);
	g_free(base);
	g_free(name);
}

static void fit(struct viewer *v)
{
	v->zoom = v->x = v->y = 0;
	redraw(v);
}

/* Bring what is shown in line with the list of edits. No pixel is touched. */
static void redo_edits(struct viewer *v)
{
	struct picture *p = v->pic;
	struct edits *e = edits_of(v, p->index);
	uint32_t w = p->w, h = p->h;

	v->edit = (struct edit){ 0 };
	v->w = p->w;
	v->h = p->h;
	if (e && e->steps->len) {
		for (guint i = 0; i < e->steps->len; i++) {
			const struct step *s = &g_array_index(e->steps, struct step, i);

			if (s->crop)
				edit_crop(&v->edit, w, h, s->rect);
			else
				v->edit.turn = turn_add(v->edit.turn, s->turn);
		}
		edit_size(&v->edit, w, h, &w, &h);
		v->w = w;
		v->h = h;
	}
	v->warned = false;
	update_title(v);
	fit(v);
}

/* The one on the screen is the current one, and has pixels to edit. */
static bool editable(struct viewer *v)
{
	return v->pic && v->pic == v->near[0] && v->pic->state == READY &&
	       !(v->pic->flags & (IS_ANIMATED | IS_VECTOR));
}

static bool may_edit(struct viewer *v)
{
	struct edits *e = edits_of(v, v->index);

	if (v->pic && v->pic->state == READY && v->pic->flags & (IS_ANIMATED | IS_VECTOR))
		viewer_say(v, "info", "Animated and SVG images are view only");
	if (e && e->busy) {
		viewer_say(v, "save", "Still saving…");
		return false;
	}
	return editable(v);
}

static void add_step(struct viewer *v, struct step step)
{
	struct edits *e = edits_of(v, v->index);

	if (!may_edit(v))
		return;
	if (!e) {
		e = g_new0(struct edits, 1);
		e->steps = g_array_new(FALSE, TRUE, sizeof(struct step));
		g_hash_table_insert(v->edits, GUINT_TO_POINTER(v->index), e);
	}
	g_array_append_val(e->steps, step);
	redo_edits(v);
}

static void undo(struct viewer *v)
{
	struct edits *e = edits_of(v, v->index);

	if (e && e->steps->len && may_edit(v)) {
		g_array_set_size(e->steps, e->steps->len - 1);
		redo_edits(v);
	}
}

static void save(struct viewer *v, bool replace)
{
	struct edits *e = edits_of(v, v->index);

	if (!may_edit(v))
		return;
	if (!e || !e->steps->len) {
		viewer_say(v, "info", "No edits to save");
		return;
	}
	if (!unsaved(v, v->index) && !replace) {
		viewer_say(v, "check_circle", "Already saved");
		return;
	}
	if (e->saved)
		g_array_unref(e->saved);
	e->saved = g_array_copy(e->steps);
	e->busy = replace;
	update_title(v);
	viewer_say(v, "save", "Saving…");
	save_start(v, v->pic, e->saved, v->edit, replace);
}

/* save.c: it worked, or it didn't. */
void viewer_saved(struct viewer *v, unsigned index, GArray *steps, bool replaced, const char *path,
		  const char *error)
{
	struct edits *e = edits_of(v, index);

	if (e)
		e->busy = false;
	if (error) {
		if (e && e->saved && same_steps(e->saved, steps))
			g_clear_pointer(&e->saved, g_array_unref);
		complain("not saved: %s", error);
		viewer_say(v, "error", "Not saved: %.80s", error);
		v->closing = v->ended;	/* stay: there is something to decide */
	} else if (replaced) {
		viewer_say(v, "check_circle", "Original replaced. The old one is in the trash");
		/* what is on the disk now is the new starting point */
		g_hash_table_remove(v->edits, GUINT_TO_POINTER(index));
		for (int i = 0; i < 3; i++)
			if (v->near[i] && v->near[i]->index == index)
				g_clear_pointer(&v->near[i], picture_unref);
		if (index == v->index)
			viewer_go(v, index);
	} else {
		char *name = g_filename_display_basename(path);

		viewer_say(v, "check_circle", "Saved as %s", name);
		g_free(name);
	}
	update_title(v);
}

/* --- moving between images --- */

static void show(struct viewer *v, struct picture *p)
{
	struct picture *old = v->pic;
	const int count = v->files->len;

	v->pic = picture_ref(p);
	screen_forget(v);
	if (old && old != p)
		picture_rest(old);
	picture_unref(old);
	v->placing = false;
	if (p->state == READY)
		redo_edits(v);
	else
		fit(v);
	picture_play(p);

	/* now there is time for its neighbours */
	for (int i = 1; i < 3 && i < count; i++)
		if (!v->near[i]) {
			v->near[i] = picture_new(v, (v->index + (i == 1 ? 1 : count - 1)) % count);
			picture_open(v->near[i]);
		}
}

/* picture.c: its pixels are there, or never will be. */
void viewer_picture_done(struct viewer *v, struct picture *p)
{
	if (p == v->near[0])
		show(v, p);
}

void viewer_go(struct viewer *v, int index)
{
	const int count = v->files->len;
	struct picture *old[3];

	v->index = (index % count + count) % count;
	v->cropping = v->crop_seen = v->ask = v->placing = v->boxing = false;
	v->drag = NO_DRAG;
	v->hover_button = v->pressed = NOWHERE;
	viewer_cursor(v, NULL);
	update_title(v);

	/* keep the ones that are near the new place, too */
	memcpy(old, v->near, sizeof(old));
	memset(v->near, 0, sizeof(v->near));
	for (int i = 0; i < 3 && i < count; i++) {
		unsigned wanted = (v->index + (i == 2 ? count - 1 : i)) % count;

		for (int j = 0; j < 3; j++)
			if (old[j] && old[j]->index == wanted) {
				v->near[i] = old[j];
				old[j] = NULL;
			}
	}
	for (int j = 0; j < 3; j++)
		picture_unref(old[j]);
	if (!v->near[0]) {
		v->near[0] = picture_new(v, v->index);
		picture_open(v->near[0]);
	} else if (v->near[0]->state != LOADING) {
		show(v, v->near[0]);
	}
	redraw(v);
}

void viewer_zoom(struct viewer *v, double factor, double x, double y)
{
	double old, new;

	if (!v->pic || v->pic->state != READY || v->cropping)
		return;
	old = screen_scale(v);
	new = MAX(.02, MIN(40, old * factor));
	v->x = x - (x - v->x) * new / old;
	v->y = y - (y - v->y) * new / old;
	v->zoom = new;
	redraw(v);
}

/* --- cropping --- */

static void glide(struct viewer *v, struct place from)
{
	v->place_from = from;
	v->placing = true;
	anim_start(&v->pen, &v->anims[A_PLACE], &MORPH);
}

static void start_crop(struct viewer *v)
{
	if (!may_edit(v))
		return;
	glide(v, screen_place(v));
	crop_begin(&v->crop, v->w, v->h);
	v->cropping = v->crop_seen = v->last_frame = true;
	v->help = v->ask = v->boxing = false;
	v->drag = NO_DRAG;
	v->hover = NOTHING;
	v->hover_button = v->pressed = NOWHERE;
	redraw(v);
}

void viewer_end_crop(struct viewer *v, bool apply)
{
	struct rect r = crop_pixels(&v->crop);
	struct place from = screen_place(v);

	v->cropping = v->ask = v->boxing = false;
	v->drag = NO_DRAG;
	v->hover = NOTHING;
	v->hover_button = NOWHERE;
	v->last_frame = !apply;
	viewer_cursor(v, NULL);
	if (apply && (r.w != v->w || r.h != v->h)) {
		add_step(v, (struct step){ .crop = true, .rect = r });
		from.x += r.x * from.k;
		from.y += r.y * from.k;
	}
	/* it glides from where it was in the crop view to its place in the window */
	glide(v, from);
	redraw(v);
}

/* Done: ask how to save, unless nothing was changed. */
void viewer_finish_crop(struct viewer *v)
{
	struct rect r = crop_pixels(&v->crop);
	struct edits *e = edits_of(v, v->index);

	if (r.w == v->w && r.h == v->h && !(e && e->steps->len)) {
		viewer_end_crop(v, false);
		return;
	}
	v->ask = true;
	v->drag = NO_DRAG;
	redraw(v);
}

/* Another shape; the box glides to it. */
void viewer_reshape(struct viewer *v, int shape, bool turned)
{
	v->box_from = screen_box(v);
	v->boxing = true;
	anim_start(&v->pen, &v->anims[A_BOX], &MORPH);
	crop_choose(&v->crop, shape, turned);
	redraw(v);
}

/* --- commands --- */

void viewer_help(struct viewer *v, bool on)
{
	if (on)
		v->info_on_start = setting("show_info");
	v->help = on;
	v->hover = NOTHING;
	viewer_cursor(v, NULL);
	redraw(v);
}

static bool flip_setting(struct viewer *v, const char *name, bool *now)
{
	GError *error = NULL;

	if (setting_flip(name, now, &error))
		return true;
	viewer_say(v, "error", "Setting not saved: %s", error->message);
	g_error_free(error);
	return false;
}

static bool any_unsaved(struct viewer *v)
{
	GHashTableIter iter;
	gpointer index;

	g_hash_table_iter_init(&iter, v->edits);
	while (g_hash_table_iter_next(&iter, &index, NULL))
		if (unsaved(v, GPOINTER_TO_UINT(index)))
			return true;
	return false;
}

/* The first time with edits that are not saved: only a warning. */
void viewer_close(struct viewer *v)
{
	if (!v->warned && any_unsaved(v)) {
		v->warned = true;
		viewer_say(v, "error", "Edits not saved. Ctrl+S to save, q to close");
		return;
	}
	v->closing = true;
	if (v->saving)
		viewer_say(v, "save", "Still saving…");
	viewer_maybe_quit(v);
}

/*
 * The window stays until everything is saved: if that fails, there has to be
 * somebody to tell. What was copied lives in here, that keeps us without a window.
 */
void viewer_maybe_quit(struct viewer *v)
{
	if (!v->closing || v->jobs)
		return;
	if (!v->gone) {
		v->gone = true;
		gtk_widget_hide(v->window);
		for (int i = 0; i < 3; i++)
			g_clear_pointer(&v->near[i], picture_unref);
		g_clear_pointer(&v->pic, picture_unref);
		screen_forget(v);
		malloc_trim(0);
	}
	if (!v->clip || v->ended)
		gtk_main_quit();
}

/* Does it make sense now? The list shows the others faded. */
bool viewer_can(struct viewer *v, enum command command)
{
	struct edits *e = edits_of(v, v->index);

	switch (command) {
	case REPLACE:
		return v->pic && save_can_replace(v->pic);
	case PREV:
	case NEXT:
		return v->files->len > 1;
	case UNDO:
		return e && e->steps->len;
	case SAVE:
		return unsaved(v, v->index);
	case LEFT:
	case RIGHT:
	case MIRROR:
	case FLIP:
	case CROP:
		return editable(v);
	case COPY:
	case ZOOM_IN:
	case ZOOM_OUT:
	case FIT:
		return v->pic && v->pic->state == READY;
	default:
		return true;
	}
}

void viewer_run(struct viewer *v, enum command command)
{
	GdkWindow *window = gtk_widget_get_window(v->window);

	if (v->closing && command != CLOSE)	/* only waiting for the last file */
		return;
	if (command != HELP && v->help)
		viewer_help(v, false);
	switch (command) {
	case PREV:
		viewer_go(v, (int)v->index - 1);
		break;
	case NEXT:
		viewer_go(v, v->index + 1);
		break;
	case ZOOM_IN:
		viewer_zoom(v, 1.25, 0, 0);
		break;
	case ZOOM_OUT:
		viewer_zoom(v, .8, 0, 0);
		break;
	case FIT:
		fit(v);
		break;
	case FULL:
		if (window && gdk_window_get_state(window) & GDK_WINDOW_STATE_FULLSCREEN)
			gtk_window_unfullscreen(GTK_WINDOW(v->window));
		else
			gtk_window_fullscreen(GTK_WINDOW(v->window));
		break;
	case INFO:
		v->info = !v->info;
		redraw(v);
		break;
	case INFO_START:
		if (flip_setting(v, "show_info", &v->info))
			viewer_say(v, "check_circle", v->info ? "Info shown on every start" :
								"Info hidden on every start");
		break;
	case HIDE_BUTTON:
		if (flip_setting(v, "show_commands", &v->button))
			viewer_say(v, "check_circle", v->button ? "Button shown" :
				   "Button hidden. Press ? for the commands");
		break;
	case RIGHT:
		add_step(v, (struct step){ .turn = { 0, 1 } });
		break;
	case LEFT:
		add_step(v, (struct step){ .turn = { 0, 3 } });
		break;
	case MIRROR:
		add_step(v, (struct step){ .turn = { 1, 0 } });
		break;
	case FLIP:
		add_step(v, (struct step){ .turn = { 1, 2 } });
		break;
	case CROP:
		start_crop(v);
		break;
	case UNDO:
		undo(v);
		break;
	case SAVE:
		save(v, false);
		break;
	case COPY:
		save_copy_to_clipboard(v);
		break;
	case CLOSE:
		viewer_close(v);
		break;
	case HELP:
		viewer_help(v, !v->help);
		break;
	case KEEP:
	case REPLACE:
		viewer_end_crop(v, true);
		save(v, command == REPLACE);
		break;
	default:
		break;
	}
}

/* --- the window --- */

static gboolean on_draw(GtkWidget *area, cairo_t *cr, gpointer data)
{
	(void)area;
	screen_draw(data, cr);
	return TRUE;
}

static gboolean on_delete(GtkWidget *window, GdkEvent *event, gpointer data)
{
	(void)window, (void)event;
	viewer_close(data);
	return TRUE;
}

static void on_look(gpointer data)
{
	struct viewer *v = data;

	look_read(&v->look);
	/* nobody mixes our colors with what is behind us: then don't be see-through */
	if (!gdk_screen_is_composited(gtk_widget_get_screen(v->window)))
		v->look.opacity = 1;
	redraw(v);
}

static void on_composited(GdkScreen *screen, gpointer data)
{
	(void)screen;
	on_look(data);
}

/* The biggest screen, in real pixels: previews never need more. */
static void measure_screens(struct viewer *v)
{
	GdkDisplay *display = gtk_widget_get_display(v->window);

	v->screen_w = v->screen_h = 0;
	for (int i = 0; i < gdk_display_get_n_monitors(display); i++) {
		GdkMonitor *monitor = gdk_display_get_monitor(display, i);
		int factor = gdk_monitor_get_scale_factor(monitor);
		GdkRectangle r;

		gdk_monitor_get_geometry(monitor, &r);
		v->screen_w = MAX(v->screen_w, r.width * factor);
		v->screen_h = MAX(v->screen_h, r.height * factor);
	}
	if (v->screen_w < 640 || v->screen_h < 480) {	/* it doesn't know */
		v->screen_w = 1920;
		v->screen_h = 1080;
	}
}

struct viewer *viewer_new(GPtrArray *files, unsigned index)
{
	struct viewer *v = g_new0(struct viewer, 1);
	GtkCssProvider *css = gtk_css_provider_new();
	GdkScreen *screen;
	GdkVisual *visual;
	gboolean animate;

	v->files = files;
	v->edits = g_hash_table_new_full(NULL, NULL, NULL, free_edits);
	v->info = v->info_on_start = setting("show_info");
	v->button = setting("show_commands");
	v->note_icon = "info";
	v->hover_button = v->pressed = NOWHERE;

	v->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	v->area = gtk_drawing_area_new();
	gtk_container_add(GTK_CONTAINER(v->window), v->area);
	screen = gtk_widget_get_screen(v->window);
	visual = gdk_screen_get_rgba_visual(screen);
	if (visual)
		gtk_widget_set_visual(v->window, visual);
	gtk_widget_set_name(v->window, "plainview");
	gtk_css_provider_load_from_data(css, "#plainview { background: none; }", -1, NULL);
	gtk_style_context_add_provider(gtk_widget_get_style_context(v->window), GTK_STYLE_PROVIDER(css),
				       GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
	gtk_window_set_default_size(GTK_WINDOW(v->window), 1000, 700);

	g_object_get(gtk_widget_get_settings(v->window), "gtk-enable-animations", &animate, NULL);
	v->pen.widget = v->area;
	v->pen.animate = animate;
	pen_measure(&v->pen);
	on_look(v);
	look_watch(on_look, v);
	measure_screens(v);

	g_signal_connect(v->area, "draw", G_CALLBACK(on_draw), v);
	g_signal_connect(v->window, "delete-event", G_CALLBACK(on_delete), v);
	g_signal_connect(screen, "composited-changed", G_CALLBACK(on_composited), v);
	input_connect(v);
	viewer_go(v, index);
	return v;
}

/* The rest of the folder, found while the first image was already loading. */
void viewer_more(struct viewer *v, GPtrArray *files, unsigned index)
{
	g_ptr_array_unref(v->files);
	v->files = files;
	v->index = index;
	if (v->near[0])
		v->near[0]->index = index;
	if (v->pic && v->pic == v->near[0])	/* it failed at once, and was shown before this */
		show(v, v->pic);
	redraw(v);
}
