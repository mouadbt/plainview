// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * A GTK module for the tests: it reads lines from file descriptor 3, sends real
 * key and mouse events to the window, and takes pictures of it. The program
 * itself knows nothing about it (see drive.py).
 */
#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void gtk_module_init(gint *argc, gchar ***argv);

static GtkWidget *window(void)
{
	GList *all = gtk_window_list_toplevels();
	GtkWidget *found = NULL;

	for (GList *l = all; l; l = l->next)
		if (!strcmp(gtk_widget_get_name(l->data), "plainview"))
			found = l->data;
	g_list_free(all);
	return found;
}

static void answer(const char *text)
{
	char *line = g_strconcat(text, "\n", NULL);

	if (write(4, line, strlen(line)) < 0)
		_exit(3);
	g_free(line);
}

static void send_event(GdkEvent *e, bool keyboard)
{
	GdkSeat *seat = gdk_display_get_default_seat(gdk_display_get_default());

	gdk_event_set_device(e, keyboard ? gdk_seat_get_keyboard(seat) : gdk_seat_get_pointer(seat));
	gtk_main_do_event(e);
	gdk_event_free(e);
}

static void send_key(GtkWidget *top, char **word)	/* name, state, keycode */
{
	GdkEvent *e = gdk_event_new(GDK_KEY_PRESS);

	e->key.window = g_object_ref(gtk_widget_get_window(top));
	e->key.keyval = gdk_keyval_from_name(word[1]);
	e->key.state = atoi(word[2]);
	e->key.hardware_keycode = atoi(word[3]);
	send_event(e, true);
}

static void send_mouse(GtkWidget *area, char **word)	/* what, x, y, button, state */
{
	static const struct {
		const char *name;
		GdkEventType type;
	} types[] = {
		{ "press", GDK_BUTTON_PRESS }, { "double", GDK_2BUTTON_PRESS },
		{ "release", GDK_BUTTON_RELEASE }, { "leave", GDK_LEAVE_NOTIFY },
		{ "scroll", GDK_SCROLL }, { "move", GDK_MOTION_NOTIFY },
	};
	double x = g_ascii_strtod(word[2], NULL), y = g_ascii_strtod(word[3], NULL);
	GdkEventType type = GDK_NOTHING;
	GdkEvent *e;

	for (size_t i = 0; i < G_N_ELEMENTS(types); i++)
		if (!strcmp(types[i].name, word[1]))
			type = types[i].type;
	e = gdk_event_new(type);
	e->any.window = g_object_ref(gtk_widget_get_window(area));
	if (type == GDK_MOTION_NOTIFY) {
		e->motion.x = x;
		e->motion.y = y;
		e->motion.state = atoi(word[5]);
	} else if (type == GDK_SCROLL) {
		e->scroll.x = x;
		e->scroll.y = y;
		e->scroll.direction = atoi(word[4]);
	} else if (type != GDK_LEAVE_NOTIFY) {
		e->button.x = x;
		e->button.y = y;
		e->button.button = atoi(word[4]);
		e->button.state = atoi(word[5]);
	}
	send_event(e, false);
}

static void shot(GtkWidget *area, const char *path, double scale)
{
	int w = gtk_widget_get_allocated_width(area), h = gtk_widget_get_allocated_height(area);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w * scale, h * scale);
	cairo_t *cr;

	cairo_surface_set_device_scale(s, scale, scale);
	cr = cairo_create(s);
	gtk_widget_draw(area, cr);
	cairo_destroy(cr);
	cairo_surface_write_to_png(s, path);
	cairo_surface_destroy(s);
}

/* title, visible, width, height, does the pointer look special */
static void tell(GtkWidget *top, GtkWidget *area)
{
	GdkCursor *cursor = gdk_window_get_cursor(gtk_widget_get_window(area));
	char *text = g_strdup_printf("%s\t%d\t%d\t%d\t%d", gtk_window_get_title(GTK_WINDOW(top)),
				     gtk_widget_get_visible(top), gtk_widget_get_allocated_width(area),
				     gtk_widget_get_allocated_height(area), cursor != NULL);

	answer(text);
	g_free(text);
}

/* What another program would get from the clipboard. */
static void paste(const char *path)
{
	GtkSelectionData *got = gtk_clipboard_wait_for_contents(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
								gdk_atom_intern_static_string("image/png"));

	if (!got)
		return;
	g_file_set_contents(path, (const char *)gtk_selection_data_get_data(got),
			    gtk_selection_data_get_length(got), NULL);
	gtk_selection_data_free(got);
}

static gboolean on_line(GIOChannel *in, GIOCondition condition, gpointer data)
{
	GtkWidget *top = window(), *area = top ? gtk_bin_get_child(GTK_BIN(top)) : NULL;
	char *line = NULL, **word;
	guint n;

	(void)data;
	if (!(condition & G_IO_IN) ||
	    g_io_channel_read_line(in, &line, NULL, NULL, NULL) != G_IO_STATUS_NORMAL)
		_exit(0);
	word = g_strsplit(g_strchomp(line), "\t", -1);
	n = g_strv_length(word);
	if (!area) {
		answer("no window");
	} else if (!strcmp(word[0], "state")) {
		tell(top, area);
	} else {
		if (!strcmp(word[0], "key") && n == 4)
			send_key(top, word);
		else if (!strcmp(word[0], "mouse") && n == 6)
			send_mouse(area, word);
		else if (!strcmp(word[0], "size") && n == 3)
			gtk_window_resize(GTK_WINDOW(top), atoi(word[1]), atoi(word[2]));
		else if (!strcmp(word[0], "shot") && n == 3)
			shot(area, word[1], g_ascii_strtod(word[2], NULL));
		else if (!strcmp(word[0], "paste") && n == 2)
			paste(word[1]);
		else if (!strcmp(word[0], "copy") && n == 2)
			gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), word[1], -1);
		answer("ok");
	}
	g_strfreev(word);
	g_free(line);
	return TRUE;
}

void gtk_module_init(gint *argc, gchar ***argv)
{
	GIOChannel *in = g_io_channel_unix_new(3);

	(void)argc, (void)argv;
	g_io_add_watch(in, G_IO_IN | G_IO_HUP, on_line, NULL);
}
