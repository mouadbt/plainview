// SPDX-License-Identifier: GPL-3.0-or-later
/* Shapes, text and motion: Material 3 Expressive, drawn by hand. */
#include <math.h>
#include <string.h>

#include "app.h"
#include "icons.h"

#define FONT "Google Sans Flex, Inter Variable, Inter, sans-serif"

const struct motion SPRING = { 350, { .42, 1.67, .21, .90 } };
const struct motion MORPH = { 420, { .3, 0, .15, 1 } };
const struct motion FADE = { 130, { .3, 0, .6, 1 } };
const struct motion LEAVE = { 180, { .3, 0, .8, .15 } };

/* Height of a CSS-like cubic-bezier at x, both 0 to 1. */
static double bezier(const double c[4], double x)
{
	double low = 0, high = 1, t = 0;

	for (int i = 0; i < 20; i++) {
		t = (low + high) / 2;
		if (3 * (1 - t) * (1 - t) * t * c[0] + 3 * (1 - t) * t * t * c[2] + t * t * t < x)
			low = t;
		else
			high = t;
	}
	return 3 * (1 - t) * (1 - t) * t * c[1] + 3 * (1 - t) * t * t * c[3] + t * t * t;
}

double anim_now(struct pen *p, struct anim *a)
{
	double x;

	if (!a->motion || !a->begin)
		return a->to;
	x = (p->now - a->begin) / 1000. / a->motion->ms;
	if (x >= 1) {
		a->begin = 0;
		return a->to;
	}
	p->moving = true;
	return a->from + (a->to - a->from) * bezier(a->motion->curve, MAX(0, x));
}

/* A value that follows its goal. The first time it is just there. */
double anim_toward(struct pen *p, struct anim *a, double goal, const struct motion *motion)
{
	if (!a->motion || !p->animate)
		*a = (struct anim){ goal, goal, 0, motion };
	else if (a->to != goal)
		*a = (struct anim){ anim_now(p, a), goal, p->now, motion };
	return anim_now(p, a);
}

/* From 0 to 1, once. */
void anim_start(struct pen *p, struct anim *a, const struct motion *motion)
{
	*a = (struct anim){ 0, 1, p->animate ? g_get_monotonic_time() : 0, motion };
}

void pen_color(struct pen *p, struct color c, double alpha)
{
	cairo_set_source_rgba(p->cr, c.r, c.g, c.b, alpha);
}

/* A rounded box, with its own radius for the left and for the right corners. */
void pen_shape(struct pen *p, double x, double y, double w, double h, double left, double right)
{
	cairo_new_sub_path(p->cr);
	cairo_arc(p->cr, x + w - right, y + right, right, -G_PI / 2, 0);
	cairo_arc(p->cr, x + w - right, y + h - right, right, 0, G_PI / 2);
	cairo_arc(p->cr, x + left, y + h - left, left, G_PI / 2, G_PI);
	cairo_arc(p->cr, x + left, y + left, left, G_PI, 3 * G_PI / 2);
	cairo_close_path(p->cr);
}

static PangoLayout *layout_new(struct pen *p, const char *text, double size, int weight, bool steady)
{
	PangoLayout *layout = gtk_widget_create_pango_layout(p->widget, text);
	PangoFontDescription *font = pango_font_description_new();

	pango_font_description_set_family_static(font, FONT);
	pango_font_description_set_absolute_size(font, size * PANGO_SCALE);
	pango_font_description_set_weight(font, weight);
	pango_layout_set_font_description(layout, font);
	pango_font_description_free(font);
	pango_layout_set_single_paragraph_mode(layout, TRUE);
	if (steady) {	/* digits of one width: the text doesn't shake while it changes */
		PangoAttrList *list = pango_attr_list_new();

		pango_attr_list_insert(list, pango_attr_font_features_new("tnum=1"));
		pango_layout_set_attributes(layout, list);
		pango_attr_list_unref(list);
	}
	return layout;
}

void pen_measure(struct pen *p)
{
	PangoLayout *layout = layout_new(p, "H", 100, 500, false);
	PangoRectangle ink;

	pango_layout_get_pixel_extents(layout, &ink, NULL);
	p->cap = ink.height / 100.;
	g_object_unref(layout);
}

double pen_width(struct pen *p, const char *text, double size, int weight, bool steady)
{
	PangoLayout *layout = layout_new(p, text, size, weight, steady);
	int w;

	pango_layout_get_pixel_size(layout, &w, NULL);
	g_object_unref(layout);
	return w;
}

/* Text whose capitals are centred on `middle`. Longer than width: cut with an ellipsis. */
void pen_text(struct pen *p, const char *text, double x, double middle, double size, int weight,
	      struct color c, double alpha, double width, bool steady)
{
	PangoLayout *layout = layout_new(p, text, size, weight, steady);

	if (width > 0) {
		pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_MIDDLE);
		pango_layout_set_width(layout, ceil(width) * PANGO_SCALE);
	}
	pen_color(p, c, alpha);
	cairo_move_to(p->cr, x, rint(middle + p->cap * size / 2));
	pango_cairo_show_layout_line(p->cr, pango_layout_get_line_readonly(layout, 0));
	g_object_unref(layout);
}

/* An icon, centred on x, y. */
void pen_icon(struct pen *p, const char *name, double x, double y, double size, struct color c,
	      double alpha)
{
	static const struct {
		const char *name;
		const short *path;
	} icons[] = {
		{ "info", icon_info }, { "check_circle", icon_check_circle }, { "error", icon_error },
		{ "save", icon_save }, { "broken_image", icon_broken_image }, { "close", icon_close },
		{ "crop_rotate", icon_crop_rotate }, { "check", icon_check },
		{ "grid_3x3", icon_grid_3x3 }, { "grid_4x4", icon_grid_4x4 },
		{ "grid_off", icon_grid_off },
	};
	const short *s = NULL;

	for (size_t i = 0; i < G_N_ELEMENTS(icons); i++)
		if (!strcmp(name, icons[i].name))
			s = icons[i].path;
	if (!s)
		return;
	cairo_save(p->cr);
	cairo_translate(p->cr, rint(x - size / 2), rint(y - size / 2));
	cairo_scale(p->cr, size / 960, size / 960);
	cairo_new_path(p->cr);
	while (*s) {
		switch (*s++) {
		case 'M':
			cairo_move_to(p->cr, s[0], s[1]);
			s += 2;
			break;
		case 'L':
			cairo_line_to(p->cr, s[0], s[1]);
			s += 2;
			break;
		case 'C':
			cairo_curve_to(p->cr, s[0], s[1], s[2], s[3], s[4], s[5]);
			s += 6;
			break;
		default:
			cairo_close_path(p->cr);
		}
	}
	pen_color(p, c, alpha);
	cairo_fill(p->cr);
	cairo_restore(p->cr);
}
