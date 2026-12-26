// SPDX-License-Identifier: GPL-3.0-or-later
/* Keys and mouse. */
#include <gdk/gdkkeysyms.h>
#include <math.h>

#include "viewer.h"

/*
 * What a key means. With another alphabet: the latin letter on the same key.
 * Caps Lock changes nothing.
 */
static guint meaning(const GdkEventKey *e)
{
	GdkKeymap *keymap = gdk_keymap_get_for_display(gdk_window_get_display(e->window));
	guint key = e->keyval, other;

	for (int group = 0; group < 4 && gdk_keyval_to_unicode(key) > 127; group++)
		if (gdk_keymap_translate_keyboard_state(keymap, e->hardware_keycode, e->state, group,
							&other, NULL, NULL, NULL) &&
		    gdk_keyval_to_unicode(other) && gdk_keyval_to_unicode(other) < 128)
			key = other;
	if (e->state & GDK_LOCK_MASK && key < 128 && g_ascii_isalpha(key))
		key = e->state & GDK_SHIFT_MASK ? g_ascii_toupper(key) : g_ascii_tolower(key);
	return key;
}

/* The number on a key of the top row, for keyboards that need Shift for it. */
static int digit(const GdkEventKey *e, guint key)
{
	if (key >= GDK_KEY_0 && key <= GDK_KEY_9)
		return key - GDK_KEY_0;
	if (key >= GDK_KEY_KP_0 && key <= GDK_KEY_KP_9)
		return key - GDK_KEY_KP_0;
	if (e->hardware_keycode >= 10 && e->hardware_keycode <= 19)
		return (e->hardware_keycode - 9) % 10;
	return -1;
}

static void crop_key(struct viewer *v, const GdkEventKey *e, guint key)
{
	bool shift = e->state & GDK_SHIFT_MASK;
	double step = shift ? 10 : 1;
	int number;

	if (v->ask) {
		switch (key) {
		case GDK_KEY_Return:
		case GDK_KEY_KP_Enter:
			viewer_run(v, KEEP);
			break;
		case GDK_KEY_r:
		case GDK_KEY_R:
			if (viewer_can(v, REPLACE))
				viewer_run(v, REPLACE);
			break;
		case GDK_KEY_Escape:
		case GDK_KEY_q:
			v->ask = false;
		}
		return;
	}
	switch (key) {
	case GDK_KEY_Return:
	case GDK_KEY_KP_Enter:
		viewer_finish_crop(v);
		break;
	case GDK_KEY_Escape:
	case GDK_KEY_q:
	case GDK_KEY_c:
		viewer_end_crop(v, false);
		break;
	case GDK_KEY_Left:
		crop_move(&v->crop, v->crop.box, -step, 0);
		break;
	case GDK_KEY_Right:
		crop_move(&v->crop, v->crop.box, step, 0);
		break;
	case GDK_KEY_Up:
		crop_move(&v->crop, v->crop.box, 0, -step);
		break;
	case GDK_KEY_Down:
		crop_move(&v->crop, v->crop.box, 0, step);
		break;
	case GDK_KEY_Tab:
	case GDK_KEY_ISO_Left_Tab:
		viewer_reshape(v, v->crop.shape + (shift ? -1 : 1), false);
		break;
	case GDK_KEY_x:
		viewer_reshape(v, v->crop.shape, true);
		break;
	case GDK_KEY_g:
		v->crop.grid = (v->crop.grid + 1) % CROP_GRIDS;
		break;
	default:
		number = digit(e, key);
		if (number >= 1 && number <= CROP_SHAPES)
			viewer_reshape(v, number - 1, false);
	}
}

static enum command command_of(guint key)
{
	static const struct {
		guint key;
		enum command command;
	} keys[] = {
		{ GDK_KEY_Right, NEXT }, { GDK_KEY_KP_Right, NEXT }, { GDK_KEY_Left, PREV },
		{ GDK_KEY_KP_Left, PREV }, { GDK_KEY_q, CLOSE }, { GDK_KEY_Escape, CLOSE },
		{ GDK_KEY_r, RIGHT }, { GDK_KEY_R, LEFT }, { GDK_KEY_h, MIRROR }, { GDK_KEY_v, FLIP },
		{ GDK_KEY_c, CROP }, { GDK_KEY_i, INFO }, { GDK_KEY_d, INFO_START },
		{ GDK_KEY_b, HIDE_BUTTON }, { GDK_KEY_question, HELP }, { GDK_KEY_f, FULL },
		{ GDK_KEY_F11, FULL }, { GDK_KEY_plus, ZOOM_IN }, { GDK_KEY_equal, ZOOM_IN },
		{ GDK_KEY_KP_Add, ZOOM_IN }, { GDK_KEY_minus, ZOOM_OUT },
		{ GDK_KEY_KP_Subtract, ZOOM_OUT }, { GDK_KEY_0, FIT }, { GDK_KEY_KP_0, FIT },
	};

	for (size_t i = 0; i < G_N_ELEMENTS(keys); i++)
		if (keys[i].key == key)
			return keys[i].command;
	return NOTHING;
}

static gboolean on_key(GtkWidget *window, GdkEventKey *e, gpointer data)
{
	struct viewer *v = data;
	guint key = meaning(e);
	enum command command = command_of(key);

	(void)window;
	if (e->is_modifier || key == GDK_KEY_ISO_Level3_Shift)
		return TRUE;
	if (v->help && command != HELP) {	/* any other key closes the list, and does its own thing */
		viewer_help(v, false);
		if (key == GDK_KEY_Escape)
			return TRUE;
	}
	if (e->state & GDK_CONTROL_MASK) {
		switch (g_ascii_tolower(MIN(key, 127))) {
		case 's':
			if (v->cropping)
				viewer_say(v, "info", "Finish the crop first");
			else
				viewer_run(v, SAVE);
			break;
		case 'z':
			if (!v->cropping)
				viewer_run(v, UNDO);
			break;
		case 'c':
			if (!v->cropping)
				viewer_run(v, COPY);
		}
		return TRUE;
	}
	if (v->cropping) {
		crop_key(v, e, key);
		gtk_widget_queue_draw(v->area);
	} else if (command != NOTHING) {
		viewer_run(v, command);
	} else if (digit(e, key) == 0) {
		viewer_run(v, FIT);
	}
	return TRUE;
}

/* --- mouse --- */

static void on_image(struct viewer *v, double *x, double *y, double *near)
{
	struct place p = screen_place(v);

	*x = (*x - p.x) / p.k;
	*y = (*y - p.y) / p.k;
	*near = 12 / p.k;
}

static void crop_press(struct viewer *v, double x, double y)
{
	struct crop *c = &v->crop;
	enum button button = screen_button(v, x, y);
	enum command spot;
	struct side side;
	double near;

	if (v->ask) {	/* a line of the popup; beside it: back to the crop */
		spot = screen_spot(v, x, y);
		if (spot)
			viewer_run(v, spot);
		else if (button != DONE && !screen_on_card(v, x, y))	/* a double click on it: stay */
			v->ask = false;
		return;
	}
	if (button != NOWHERE) {
		v->pressed = button;
		if (button == CANCEL)
			viewer_end_crop(v, false);
		else if (button == DONE)
			viewer_finish_crop(v);
		else if (button == TURN)
			viewer_reshape(v, c->shape, true);
		else if (button == GRID)
			c->grid = (c->grid + 1) % CROP_GRIDS;
		else if (button < CROP_SHAPES)
			viewer_reshape(v, button, false);
		return;
	}
	v->boxing = false;	/* the hand takes over from the animation */
	on_image(v, &x, &y, &near);
	v->drag_box = c->box;
	v->drag_x = x;
	v->drag_y = y;
	if (!crop_grab(c, x, y, near, &side)) {	/* outside: draw a new box from here */
		v->drag = NEW_BOX;
		v->drag_x = x = MAX(0, MIN(c->w, x));
		v->drag_y = y = MAX(0, MIN(c->h, y));
		v->drag_box = (struct box){ x, y, x, y };
	} else if (!side.x && !side.y) {
		v->drag = MOVE_BOX;
	} else {	/* remember how far from the edge it was, so that nothing jumps */
		v->drag = PULL_BOX;
		v->drag_side = side;
		v->drag_x = side.x ? x - (side.x < 0 ? c->box.x0 : c->box.x1) : 0;
		v->drag_y = side.y ? y - (side.y < 0 ? c->box.y0 : c->box.y1) : 0;
	}
}

static void crop_motion(struct viewer *v, double x, double y)
{
	static const char *const cursors[3][3] = {
		{ "nw-resize", "n-resize", "ne-resize" }, { "w-resize", "move", "e-resize" },
		{ "sw-resize", "s-resize", "se-resize" },
	};
	struct crop *c = &v->crop;
	enum button button = screen_button(v, x, y);
	struct side side;
	double near;

	if (v->ask) {
		enum command spot = screen_spot(v, x, y);

		if (spot != v->hover) {
			v->hover = spot;
			viewer_cursor(v, spot ? "pointer" : NULL);
			gtk_widget_queue_draw(v->area);
		}
		return;
	}
	on_image(v, &x, &y, &near);
	if (!v->drag) {
		if (button != v->hover_button) {
			v->hover_button = button;
			gtk_widget_queue_draw(v->area);
		}
		if (button != NOWHERE)
			viewer_cursor(v, button == BESIDE ? "default" : "pointer");
		else if (crop_grab(c, x, y, near, &side))
			viewer_cursor(v, cursors[side.y + 1][side.x + 1]);
		else
			viewer_cursor(v, "crosshair");
		return;
	}
	if (v->drag == MOVE_BOX) {
		crop_move(c, v->drag_box, x - v->drag_x, y - v->drag_y);
	} else if (v->drag == PULL_BOX) {
		crop_resize(c, v->drag_box, v->drag_side, x - v->drag_x, y - v->drag_y);
	} else {
		double ox = v->drag_x, oy = v->drag_y;

		if (MAX(fabs(x - ox), fabs(y - oy)) * 3 < near)
			return;		/* a click, not a drag */
		/* towards the pointer, unless the point is on that border of the image */
		side.x = (x < ox && ox > 0) || ox >= c->w ? -1 : 1;
		side.y = (y < oy && oy > 0) || oy >= c->h ? -1 : 1;
		crop_resize(c, v->drag_box, side, x, y);
	}
	gtk_widget_queue_draw(v->area);
}

/* All of these say TRUE: else GTK sends the event again, and one click counts twice. */

static gboolean on_press(GtkWidget *area, GdkEventButton *e, gpointer data)
{
	struct viewer *v = data;
	enum command spot = screen_spot(v, e->x, e->y);

	(void)area;
	if (e->button != 1)
		return TRUE;
	if (v->cropping) {
		if (e->type == GDK_BUTTON_PRESS)
			crop_press(v, e->x, e->y);
	} else if (v->help || spot) {
		if (e->type != GDK_BUTTON_PRESS)
			return TRUE;	/* not again for a double click */
		if (spot)
			viewer_run(v, spot);
		else if (!screen_on_card(v, e->x, e->y))
			viewer_help(v, false);
	} else {
		v->drag = PAN;
		v->drag_x = e->x - v->x;
		v->drag_y = e->y - v->y;
	}
	gtk_widget_queue_draw(v->area);
	return TRUE;
}

static gboolean on_release(GtkWidget *area, GdkEventButton *e, gpointer data)
{
	struct viewer *v = data;

	(void)area, (void)e;
	v->drag = NO_DRAG;
	v->pressed = NOWHERE;
	gtk_widget_queue_draw(v->area);
	return TRUE;
}

static gboolean on_motion(GtkWidget *area, GdkEventMotion *e, gpointer data)
{
	struct viewer *v = data;
	enum command spot;

	(void)area;
	if (v->cropping) {
		crop_motion(v, e->x, e->y);
	} else if (v->drag == PAN) {
		v->x = e->x - v->drag_x;
		v->y = e->y - v->drag_y;
		gtk_widget_queue_draw(v->area);
	} else {
		spot = screen_spot(v, e->x, e->y);
		if (spot != v->hover) {
			v->hover = spot;
			viewer_cursor(v, spot ? "pointer" : NULL);
			gtk_widget_queue_draw(v->area);
		}
	}
	return TRUE;
}

static gboolean on_leave(GtkWidget *area, GdkEventCrossing *e, gpointer data)
{
	struct viewer *v = data;

	(void)area, (void)e;
	v->hover = NOTHING;
	v->hover_button = NOWHERE;
	gtk_widget_queue_draw(v->area);
	return TRUE;
}

static gboolean on_scroll(GtkWidget *area, GdkEventScroll *e, gpointer data)
{
	struct viewer *v = data;
	double dx, dy = 0, w, h;

	(void)area;
	if (!gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy))
		dy = e->direction == GDK_SCROLL_UP ? -1 : e->direction == GDK_SCROLL_DOWN ? 1 : 0;
	screen_size(v, &w, &h);
	viewer_zoom(v, pow(1.2, -dy), e->x - w / 2, e->y - h / 2);
	return TRUE;
}

void input_connect(struct viewer *v)
{
	gtk_widget_add_events(v->area, GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK | GDK_BUTTON_PRESS_MASK |
				       GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
				       GDK_LEAVE_NOTIFY_MASK);
	g_signal_connect(v->window, "key-press-event", G_CALLBACK(on_key), v);
	g_signal_connect(v->area, "button-press-event", G_CALLBACK(on_press), v);
	g_signal_connect(v->area, "button-release-event", G_CALLBACK(on_release), v);
	g_signal_connect(v->area, "motion-notify-event", G_CALLBACK(on_motion), v);
	g_signal_connect(v->area, "leave-notify-event", G_CALLBACK(on_leave), v);
	g_signal_connect(v->area, "scroll-event", G_CALLBACK(on_scroll), v);
}
