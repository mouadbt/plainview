// SPDX-License-Identifier: GPL-3.0-or-later
/* Everything that is drawn: the image, and the little that floats over it. */
#include <math.h>
#include <string.h>

#include "viewer.h"

void screen_size(struct viewer *v, double *w, double *h)
{
	*w = gtk_widget_get_allocated_width(v->area);
	*h = gtk_widget_get_allocated_height(v->area);
}

static struct place mix_place(struct place a, struct place b, double t)
{
	return (struct place){ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.k + (b.k - a.k) * t };
}

/* How big one pixel of the image is. Never bigger than one of the screen, unless asked. */
double screen_scale(struct viewer *v)
{
	double w, h, fit;

	if (v->zoom)
		return v->zoom;
	screen_size(v, &w, &h);
	fit = MIN(w / v->w, h / v->h);
	if (v->pic->flags & IS_VECTOR)
		return fit;
	return MIN(1. / gtk_widget_get_scale_factor(v->area), fit);
}

struct place screen_place(struct viewer *v)
{
	double w, h, t;
	struct place goal;

	screen_size(v, &w, &h);
	if (v->cropping) {	/* XL free on every side, above the bar too */
		double bottom = LG + BAR + XL;
		double k = MAX(.001, MIN(MIN((w - 2 * XL) / v->w, (h - XL - bottom) / v->h), 8));

		goal = (struct place){ (w - v->w * k) / 2, (h + XL - bottom - v->h * k) / 2, k };
	} else {
		double k = screen_scale(v), iw = v->w * k, ih = v->h * k;

		/* bigger than the window: it can be moved, but never out of sight */
		v->x = iw > w ? MAX(-(iw - w) / 2, MIN((iw - w) / 2, v->x)) : 0;
		v->y = ih > h ? MAX(-(ih - h) / 2, MIN((ih - h) / 2, v->y)) : 0;
		goal = (struct place){ (w - iw) / 2 + v->x, (h - ih) / 2 + v->y, k };
	}
	t = v->placing ? anim_now(&v->pen, &v->anims[A_PLACE]) : 1;
	return t < 1 ? mix_place(v->place_from, goal, t) : goal;
}

struct box screen_box(struct viewer *v)
{
	double t = v->boxing ? anim_now(&v->pen, &v->anims[A_BOX]) : 1;
	struct box a = v->box_from, b = v->crop.box;

	if (t >= 1)
		return b;
	return (struct box){ a.x0 + (b.x0 - a.x0) * t, a.y0 + (b.y0 - a.y0) * t,
			     a.x1 + (b.x1 - a.x1) * t, a.y1 + (b.y1 - a.y1) * t };
}

/* --- the image --- */

void screen_forget(struct viewer *v)
{
	if (v->layer)
		cairo_surface_destroy(v->layer);
	v->layer = NULL;
	memset(&v->layer_key, 0, sizeof(v->layer_key));
}

/* The pixels of the file, cropped, turned and scaled on the way: they are never changed. */
static void paint_image(struct viewer *v, cairo_t *cr, cairo_surface_t *source, double x, double y,
			double k, int factor)
{
	int sw = cairo_image_surface_get_width(source), sh = cairo_image_surface_get_height(source);
	struct rect crop = v->edit.crop;
	struct turn t = v->edit.turn;
	cairo_matrix_t m;

	cairo_translate(cr, x, y);
	if (!crop.w && turn_none(t)) {	/* nothing to do but scale */
		cairo_scale(cr, v->w * k / sw, v->h * k / sh);
	} else {
		double w = crop.w ? crop.w : v->pic->w, h = crop.w ? crop.h : v->pic->h;

		cairo_scale(cr, k, k);
		cairo_rectangle(cr, 0, 0, v->w, v->h);
		cairo_clip(cr);
		switch (t.quarter) {
		case 1:
			cairo_matrix_init(&m, 0, 1, -1, 0, h, 0);
			break;
		case 2:
			cairo_matrix_init(&m, -1, 0, 0, -1, w, h);
			break;
		case 3:
			cairo_matrix_init(&m, 0, -1, 1, 0, 0, w);
			break;
		default:
			cairo_matrix_init_identity(&m);
		}
		cairo_transform(cr, &m);
		if (t.mirror) {
			cairo_matrix_init(&m, -1, 0, 0, 1, w, 0);
			cairo_transform(cr, &m);
		}
		cairo_translate(cr, -(double)crop.x, -(double)crop.y);
		cairo_scale(cr, v->pic->w / sw, v->pic->h / sh);
	}
	cairo_set_source_surface(cr, source, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr),
				 k * factor < 1 ? CAIRO_FILTER_GOOD : CAIRO_FILTER_BILINEAR);
	cairo_paint(cr);
}

static void draw_vector(struct viewer *v, cairo_t *cr, struct place place)
{
	struct picture *p = v->pic;
	int factor = gtk_widget_get_scale_factor(v->area);
	double w, h, k = place.k * factor;
	double left = rint(place.x * factor), top = rint(place.y * factor);
	struct ask ask = { .kind = ASK_DRAW, .scale = k };

	/* only the part we see, in real pixels */
	screen_size(v, &w, &h);
	ask.x = floor(MAX(0, -left));
	ask.y = floor(MAX(0, -top));
	ask.w = MAX(0, MIN(ceil(p->w * k), ceil(w * factor - left)) - ask.x);
	ask.h = MAX(0, MIN(ceil(p->h * k), ceil(h * factor - top)) - ask.y);
	if (!ask.w || !ask.h)
		return;
	if (memcmp(&ask, &p->drawn, sizeof(ask)))
		picture_need_drawing(p, &ask);
	if (!p->preview)
		return;
	/* until the sharp one comes, the last one has to do */
	cairo_save(cr);
	cairo_translate(cr, left / factor, top / factor);
	cairo_scale(cr, place.k / p->drawn.scale, place.k / p->drawn.scale);
	cairo_set_source_surface(cr, p->preview, p->drawn.x, p->drawn.y);
	cairo_paint(cr);
	cairo_restore(cr);
}

static void draw_image(struct viewer *v, cairo_t *cr)
{
	struct picture *p = v->pic;
	struct place place = screen_place(v);
	int factor = gtk_widget_get_scale_factor(v->area);
	cairo_surface_t *source = p->preview;
	double w, h, needed = place.k * factor;
	cairo_t *layer;

	if (p->flags & IS_VECTOR) {
		draw_vector(v, cr, place);
		return;
	}
	if (needed * p->w > cairo_image_surface_get_width(source) + 1) {
		if (p->full)
			source = p->full;
		else if (!(p->flags & (IS_WHOLE | IS_ANIMATED)))
			picture_need_full(p);
	}

	/* the same as last time: only what floats over it has moved */
	screen_size(v, &w, &h);
	place.x = rint(place.x * factor) / factor;
	place.y = rint(place.y * factor) / factor;
	if (!v->layer || v->layer_key.source != source || v->layer_key.x != place.x ||
	    v->layer_key.y != place.y || v->layer_key.k != place.k || v->layer_key.w != w ||
	    v->layer_key.h != h || v->layer_key.factor != factor ||
	    memcmp(&v->layer_key.edit, &v->edit, sizeof(v->edit))) {
		if (!v->layer || v->layer_key.w != w || v->layer_key.h != h || v->layer_key.factor != factor) {
			screen_forget(v);
			v->layer = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w * factor, h * factor);
			cairo_surface_set_device_scale(v->layer, factor, factor);
		}
		layer = cairo_create(v->layer);
		cairo_set_operator(layer, CAIRO_OPERATOR_CLEAR);
		cairo_paint(layer);
		cairo_set_operator(layer, CAIRO_OPERATOR_OVER);
		paint_image(v, layer, source, place.x, place.y, place.k, factor);
		cairo_destroy(layer);
		v->layer_key.source = source;
		v->layer_key.edit = v->edit;
		v->layer_key.x = place.x;
		v->layer_key.y = place.y;
		v->layer_key.k = place.k;
		v->layer_key.w = w;
		v->layer_key.h = h;
		v->layer_key.factor = factor;
	}
	cairo_set_source_surface(cr, v->layer, 0, 0);
	cairo_paint(cr);
}

/* --- what shows up at the bottom: all centred, LG from the edge, SM apart --- */

static double toward(struct viewer *v, int which, double goal, const struct motion *motion)
{
	return anim_toward(&v->pen, &v->anims[which], goal, motion);
}

static void draw_error(struct viewer *v, const char *text)
{
	const double size = 72, line = 20;
	struct pen *p = &v->pen;
	struct color ink = v->look.sub, back = v->look.background;
	double w, h, x, y, width;

	screen_size(v, &w, &h);
	x = w / 2;
	y = (h - size - LG - line) / 2 + size / 2;
	for (int i = 0; i <= 360; i++) {	/* a cookie with nine bumps */
		double r = size / 2 * (.94 + .06 * cos(9 * i * G_PI / 180)), a = i * G_PI / 180;

		cairo_line_to(p->cr, x + r * sin(a), y - r * cos(a));
	}
	cairo_close_path(p->cr);
	pen_color(p, v->look.soft, 1);
	cairo_fill(p->cr);
	pen_icon(p, "broken_image", x, y, 32, v->look.on_soft, 1);
	if (back.r + back.g + back.b > 1.5)	/* a light terminal */
		ink = v->look.soft;
	width = MIN(pen_width(p, text, 14, 500, false), w - 2 * XL);
	pen_text(p, text, x - width / 2, y + size / 2 + LG + line / 2, 14, 500, ink, 1, width, false);
}

static void fill_parts(struct viewer *v)
{
	struct picture *now = v->near[0] ? v->near[0] : v->pic;
	char *name = g_file_get_parse_name(v->files->pdata[v->index]), *text;
	const char *base = strrchr(name, '/');
	GDateTime *date;

	memset(v->last_parts, 0, sizeof(v->last_parts));
	g_strlcpy(v->last_parts[PART_NAME], base ? base + 1 : name, sizeof(v->last_parts[0]));
	g_free(name);
	if (v->pic && v->pic->state == READY)
		g_snprintf(v->last_parts[PART_PIXELS], sizeof(v->last_parts[0]), "%.0f × %.0f",
			   rint(v->w), rint(v->h));
	if (now && now->stamp.st_mtime) {
		text = g_format_size(now->stamp.st_size);
		g_strlcpy(v->last_parts[PART_BYTES], text, sizeof(v->last_parts[0]));
		g_free(text);
		date = g_date_time_new_from_unix_local(now->stamp.st_mtime);
		text = date ? g_date_time_format(date, "%-d %b %Y, %H:%M") : NULL;
		g_strlcpy(v->last_parts[PART_DATE], text ? text : "", sizeof(v->last_parts[0]));
		g_free(text);
		if (date)
			g_date_time_unref(date);
	}
	g_snprintf(v->last_parts[PART_NUMBER], sizeof(v->last_parts[0]), "%u / %u", v->index + 1,
		   v->files->len);
	if (v->button)
		strcpy(v->last_parts[PART_COMMANDS], "Commands");
}

static double total(const double widths[PARTS])
{
	double sum = -SEAM;

	for (int i = 0; i < PARTS; i++)
		if (widths[i])
			sum += widths[i] + SEAM;
	return sum;
}

static void draw_info(struct viewer *v, bool shown, double info)
{
	static const enum part less[] = { PART_DATE, PART_BYTES, PART_PIXELS, PART_NUMBER };
	const double middle = READOUT / 2.;
	struct pen *p = &v->pen;
	const struct look *l = &v->look;
	double w, h, x, y, room, rest, widths[PARTS] = { 0 }, alpha = MIN(1, info);
	double question = pen_width(p, "?", 13, 600, false) + SM;	/* the mark before "Commands" */
	int last = 0;

	screen_size(v, &w, &h);
	room = w - 2 * LG;
	for (int i = 0; i < PARTS; i++)
		if (v->last_parts[i][0])
			widths[i] = pen_width(p, v->last_parts[i], 13, i == PART_NAME ? 600 : 500, false) +
				    2 * LG + (i == PART_COMMANDS ? question : 0);
	/* a narrow window: these go one by one, then the name is cut */
	for (size_t i = 0; i < G_N_ELEMENTS(less); i++)
		if (total(widths) > room)
			widths[less[i]] = 0;
	rest = total(widths) - widths[PART_NAME];
	widths[PART_NAME] = MAX(64, MIN(widths[PART_NAME], room - rest));
	x = rint((w - widths[PART_NAME] - rest) / 2);
	y = h - (LG + READOUT) * info;
	for (int i = 0; i < PARTS; i++)
		if (widths[i])
			last = i;

	for (int i = 0; i < PARTS; i++) {
		double left = i ? INNER : middle, right = i == last ? middle : INNER, start = x + LG;
		struct color back = l->card_hi, ink = l->text;

		if (!widths[i])
			continue;
		if (i == PART_NAME) {
			back = l->main;
			ink = l->on_main;
		} else if (i == PART_COMMANDS) {	/* open: a full pill in the stronger tone */
			double tone, hover;

			left = toward(v, A_CORNER, v->help ? middle : INNER, &SPRING);
			left = MAX(0, MIN(middle, left));
			tone = toward(v, A_HELP_TONE, v->help, &FADE);
			hover = toward(v, A_HELP_HOVER, v->hover == HELP, &FADE);
			back = mix(mix(back, l->main, tone), l->text, .08 * hover);
			ink = mix(ink, l->on_main, tone);
		}
		pen_shape(p, x, y, widths[i], READOUT, left, right);
		pen_color(p, back, alpha);
		cairo_fill(p->cr);
		if (i == PART_COMMANDS) {
			pen_text(p, "?", start, y + middle, 13, 600, l->accent, alpha, 0, false);
			start += question;
			if (shown)
				v->spots[v->spot_count++] = (struct spot){
					HELP, x, h - LG - READOUT, widths[i], READOUT };
		}
		pen_text(p, v->last_parts[i], start, y + middle, 13, i == PART_NAME ? 600 : 500, ink, alpha,
			 x + widths[i] - LG - start, false);
		x += widths[i] + SEAM;
	}
}

static void draw_readouts(struct viewer *v)
{
	const double middle = READOUT / 2.;
	struct pen *p = &v->pen;
	double w, h, info, lift, note;
	bool shown = v->info && !v->cropping;

	screen_size(v, &w, &h);
	info = toward(v, A_INFO, shown, shown ? &SPRING : &LEAVE);
	/* one stands on the other: the message moves up when the info comes */
	lift = toward(v, A_LIFT, LG + (v->cropping ? BAR + SM : shown ? READOUT + SM : 0), &SPRING);
	if (shown)
		fill_parts(v);
	if (info > .01 && v->last_parts[0][0])
		draw_info(v, shown, info);

	note = toward(v, A_NOTE, v->note != NULL, v->note ? &SPRING : &LEAVE);
	if (note > .01 && v->last_note) {
		/* the icon is 20 wide; a bit less room beside it than beside the text looks equal */
		const double extra = MD + 20 + SM + LG;
		double goal = MIN(pen_width(p, v->last_note, 13, 500, false), w - 2 * LG - extra) + extra;
		double alpha = MIN(1, note), width, x, y;
		struct color color = !strcmp(v->note_icon, "check_circle") ? v->look.accent :
				     !strcmp(v->note_icon, "error") ? v->look.red : v->look.sub;

		if (v->note && note < .2)	/* a new message doesn't grow out of the last one */
			v->anims[A_NOTE_WIDTH].motion = NULL;
		width = toward(v, A_NOTE_WIDTH, goal, &SPRING);
		x = rint((w - width) / 2);
		y = h - lift - READOUT + (1 - note) * LG;
		pen_shape(p, x, y, width, READOUT, middle, middle);
		pen_color(p, v->look.card_top, alpha);
		cairo_fill_preserve(p->cr);
		cairo_save(p->cr);
		cairo_clip(p->cr);
		pen_icon(p, v->note_icon, x + MD + 10, y + middle, 20, color, alpha);
		pen_text(p, v->last_note, x + MD + 20 + SM, y + middle, 13, 500, v->look.text, alpha,
			 goal - extra, false);
		cairo_restore(p->cr);
	}
}

/* --- the lists --- */

struct line {
	enum command command;
	const char *name, *key;
};

/* A popup with lines to click, MD around equal columns; right 0: centred. */
static void draw_list(struct viewer *v, int which, bool on, const struct line *lines, int columns,
		      int rows, double foot, double right)
{
	double shown = toward(v, which, on, on ? &SPRING : &LEAVE), alpha = MIN(1, shown);
	double w, h, x, y, k, size, width, height, column, names = 0, keys = 0;
	struct pen *p = &v->pen;

	if (shown <= .01)
		return;
	screen_size(v, &w, &h);
	for (int i = 0; i < columns * rows; i++) {
		names = MAX(names, pen_width(p, lines[i].name, 13, 500, false));
		keys = MAX(keys, pen_width(p, lines[i].key, 12, 600, false));
	}
	column = MD + names + XL + keys + 2 * SM + MD;
	width = columns * (column + MD) + MD;
	height = rows * ROW + 2 * MD;
	k = MAX(.1, MIN(1, MIN((w - 2 * LG) / width, (h - foot - LG) / height)));	/* a small window */
	x = rint(right ? MAX(LG, right - width * k) : (w - width * k) / 2);
	y = rint(h - foot - height * k);
	if (on)
		v->card = (struct spot){ NOTHING, x, y, width * k, height * k };

	cairo_save(p->cr);
	size = .9 + .1 * shown;		/* it grows from its lower edge, on the side of the button */
	cairo_translate(p->cr, x + width * k / 2, h - foot + (1 - shown) * LG);
	cairo_scale(p->cr, k * size, k * size);
	cairo_translate(p->cr, -width / 2, -height);
	pen_shape(p, 0, 0, width, height, XL, XL);
	pen_color(p, v->look.card, alpha);
	cairo_fill(p->cr);
	for (int i = 0; i < columns * rows; i++) {
		const struct line *l = &lines[i];
		double lx = MD + i / rows * (column + MD), ly = MD + i % rows * ROW;
		bool can = viewer_can(v, l->command);
		double ink = alpha * (can ? 1 : .38), key, tag, left, hover;

		if (on && can)
			v->spots[v->spot_count++] = (struct spot){
				l->command, x + lx * k, y + ly * k, column * k, ROW * k };
		hover = toward(v, A_LINE + l->command, can && v->hover == l->command, &FADE);
		if (hover > .01) {
			pen_shape(p, lx, ly, column, ROW, MD, MD);	/* corners: XL outside - MD */
			pen_color(p, v->look.card_top, hover * alpha);
			cairo_fill(p->cr);
		}
		pen_text(p, l->name, lx + MD, ly + ROW / 2., 13, 500, v->look.text, ink, 0, false);
		key = pen_width(p, l->key, 12, 600, false);
		tag = MAX(XL, key + 2 * SM);
		left = lx + column - MD - tag;
		pen_shape(p, left, ly + (ROW - XL) / 2., tag, XL, SM, SM);
		pen_color(p, v->look.soft, ink);
		cairo_fill(p->cr);
		pen_text(p, l->key, left + (tag - key) / 2, ly + ROW / 2., 12, 600, v->look.on_soft, ink, 0,
			 false);
	}
	cairo_restore(p->cr);
}

/* --- the crop bar --- */

struct bar {
	double x, y, width, k;
	struct {
		enum button name;
		double x, w;
	} buttons[BUTTONS];
};

/* Mirrored around the shapes: cancel, turn | shapes | grid, done. SM everywhere. */
static struct bar crop_bar(struct viewer *v)
{
	const double fixed = 4 * BUTTON + 6 * SM + SEAM * (CROP_SHAPES - 1);
	double w, h, room, pad, x = SM, sum = 0, texts[CROP_SHAPES];
	struct bar bar;
	int n = 0;

	screen_size(v, &w, &h);
	room = w - 2 * LG;
	for (int i = 0; i < CROP_SHAPES; i++)
		sum += texts[i] = pen_width(&v->pen, crop_label(&v->crop, i), 13, 600, false);
	pad = MAX(SM, MIN(MD, floor((room - fixed - sum) / (2 * CROP_SHAPES))));
	bar.width = fixed + sum + 2 * pad * CROP_SHAPES;
	bar.k = MIN(1, room / bar.width);	/* a very narrow window: everything smaller */
	bar.x = rint((w - bar.width * bar.k) / 2);
	bar.y = h - LG - BAR * bar.k;
	for (enum button b = CANCEL; b <= TURN; b++, x += BUTTON + SM, n++) {
		bar.buttons[n].name = b;
		bar.buttons[n].x = x;
		bar.buttons[n].w = BUTTON;
	}
	for (int i = 0; i < CROP_SHAPES; i++, n++) {
		bar.buttons[n].name = i;
		bar.buttons[n].x = x;
		bar.buttons[n].w = texts[i] + 2 * pad;
		x += texts[i] + 2 * pad + SEAM;
	}
	x += SM - SEAM;
	for (enum button b = GRID; b <= DONE; b++, x += BUTTON + SM, n++) {
		bar.buttons[n].name = b;
		bar.buttons[n].x = x;
		bar.buttons[n].w = BUTTON;
	}
	return bar;
}

enum button screen_button(struct viewer *v, double x, double y)
{
	struct bar bar = crop_bar(v);

	x = (x - bar.x) / bar.k;
	y = (y - bar.y) / bar.k;
	if (x < 0 || x > bar.width || y < 0 || y > BAR)
		return NOWHERE;
	for (int i = 0; i < BUTTONS; i++)
		if (x >= bar.buttons[i].x && x < bar.buttons[i].x + bar.buttons[i].w &&
		    y >= SM && y <= SM + BUTTON)
			return bar.buttons[i].name;
	return BESIDE;
}

static void draw_box(struct viewer *v, struct box box, double alpha)
{
	const struct look *l = &v->look;
	struct place place = screen_place(v);
	struct pen *p = &v->pen;
	cairo_t *cr = p->cr;
	struct rect pixels = crop_pixels(&v->crop);
	double left = rint(place.x), top = rint(place.y), k = place.k;
	double x0 = rint(left + box.x0 * k), x1 = rint(left + box.x1 * k);
	double y0 = rint(top + box.y0 * k), y1 = rint(top + box.y1 * k);
	double bw = x1 - x0, bh = y1 - y0, w, h, x, y, width, arm;
	int n = crop_lines(&v->crop);
	bool inside;
	char text[64];

	/* what will be cut away */
	cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
	cairo_rectangle(cr, left, top, v->crop.w * k, v->crop.h * k);
	cairo_rectangle(cr, x0, y0, bw, bh);
	pen_color(p, l->background, .72 * alpha);
	cairo_fill(cr);
	cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);

	/* grid: a dark line under a light one, visible on any image */
	if (n > 3 && MIN(bw, bh) < n * MD)	/* too dense to see the image */
		n = 3;
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
	for (int light = 0; light < 2; light++) {
		cairo_set_line_width(cr, light ? 1 : 3);
		cairo_set_source_rgba(cr, light, light, light, (light ? .55 : .2) * alpha);
		for (int i = 1; i < n; i++) {
			x = rint(x0 + bw * i / n) + .5;
			y = rint(y0 + bh * i / n) + .5;
			cairo_move_to(cr, x, y0);
			cairo_line_to(cr, x, y1);
			cairo_move_to(cr, x0, y);
			cairo_line_to(cr, x1, y);
		}
		cairo_stroke(cr);
	}

	/* frame, with thick round handles on the corners and, with enough room, the edges */
	pen_color(p, l->accent, alpha);
	cairo_set_line_width(cr, 2);
	cairo_rectangle(cr, x0, y0, bw, bh);
	cairo_stroke(cr);
	cairo_set_line_width(cr, 6);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	arm = MIN(XL, MIN(bw / 4, bh / 4));
	for (int i = 0; i < 4; i++) {
		double cx = i % 2 ? x1 : x0, cy = i / 2 ? y1 : y0;

		cairo_move_to(cr, cx + (i % 2 ? -arm : arm), cy);
		cairo_line_to(cr, cx, cy);
		cairo_line_to(cr, cx, cy + (i / 2 ? -arm : arm));
	}
	if (bw >= 6 * XL)
		for (int i = 0; i < 2; i++) {
			cairo_move_to(cr, (x0 + x1 - XL) / 2, i ? y1 : y0);
			cairo_line_to(cr, (x0 + x1 + XL) / 2, i ? y1 : y0);
		}
	if (bh >= 6 * XL)
		for (int i = 0; i < 2; i++) {
			cairo_move_to(cr, i ? x1 : x0, (y0 + y1 - XL) / 2);
			cairo_line_to(cr, i ? x1 : x0, (y0 + y1 + XL) / 2);
		}
	cairo_stroke(cr);

	/* size, LG above the lower edge; a small box has it on the outside */
	g_snprintf(text, sizeof(text), "%u × %u", pixels.w, pixels.h);
	width = pen_width(p, text, 12, 600, true) + 2 * MD;
	inside = bw >= width + 2 * XL && bh >= TAG + 4 * XL;
	screen_size(v, &w, &h);
	x = MAX(SM, MIN(w - SM - width, rint((x0 + x1 - width) / 2)));
	y = inside ? y1 - LG - TAG : y1 + LG;
	if (!inside && y + TAG > h - LG - BAR - SM)
		y = MAX(SM, y0 - LG - TAG);
	pen_shape(p, x, y, width, TAG, TAG / 2., TAG / 2.);
	pen_color(p, l->card_hi, alpha);
	cairo_fill(cr);
	pen_text(p, text, x + MD, y + TAG / 2., 12, 600, l->text, alpha, 0, true);
}

static void draw_crop(struct viewer *v)
{
	const struct look *l = &v->look;
	struct pen *p = &v->pen;
	bool on = v->cropping;
	double shown = toward(v, A_BAR, on, on ? &SPRING : &LEAVE);
	int lines = crop_lines(&v->crop);
	struct bar bar;

	if (!v->crop_seen || !v->pic || shown <= .01)
		return;
	if (on || v->last_frame)
		draw_box(v, on ? screen_box(v) : v->crop.box, MIN(1, shown));
	bar = crop_bar(v);
	cairo_save(p->cr);
	cairo_translate(p->cr, bar.x, bar.y + (1 - shown) * (LG + BAR));
	cairo_scale(p->cr, bar.k, bar.k);
	pen_shape(p, 0, 0, bar.width, BAR, BAR / 2., BAR / 2.);
	pen_color(p, l->card, 1);
	cairo_fill(p->cr);
	for (int i = 0; i < BUTTONS; i++) {
		enum button b = bar.buttons[i].name;
		double bx = bar.buttons[i].x, bw = bar.buttons[i].w;
		bool shape = b < CROP_SHAPES, chosen = shape && (int)b == v->crop.shape;
		bool squeeze = v->pressed == b;		/* pressing squeezes the corners */
		double full = squeeze ? MD : BUTTON / 2., small = squeeze ? SM : INNER;
		double hover = toward(v, A_HOVER + b, on && v->hover_button == b, &FADE);
		double tone = toward(v, A_TONE + b, chosen, &FADE);
		/* round: chosen, or an outer end */
		double left = toward(v, A_LEFT + b, !shape || chosen || b == 0 ? full : small, &SPRING);
		double right = toward(v, A_RIGHT + b, !shape || chosen || b == CROP_SHAPES - 1 ? full : small,
				      &SPRING);
		double limit = MIN(BUTTON, bw) / 2;
		struct color back = shape ? mix(l->card_hi, l->main, tone) : b == DONE ? l->accent : l->card_hi;
		struct color ink = shape ? mix(l->sub, l->on_main, tone) : b == DONE ? l->on_accent : l->text;

		pen_shape(p, bx, SM, bw, BUTTON, MAX(0, MIN(limit, left)), MAX(0, MIN(limit, right)));
		pen_color(p, mix(back, l->text, .08 * hover), 1);
		cairo_fill(p->cr);
		if (shape) {
			const char *text = crop_label(&v->crop, b);
			int weight = chosen ? 600 : 500;

			pen_text(p, text, bx + (bw - pen_width(p, text, 13, weight, false)) / 2, BAR / 2., 13,
				 weight, ink, 1, 0, false);
		} else {
			pen_icon(p, b == CANCEL ? "close" : b == TURN ? "crop_rotate" : b == DONE ? "check" :
				 lines == 3 ? "grid_3x3" : lines ? "grid_4x4" : "grid_off",
				 bx + bw / 2, BAR / 2., 20, ink, 1);
		}
	}
	cairo_restore(p->cr);
}

static void draw_lists(struct viewer *v)
{
	const struct line commands[] = {
		{ PREV, "Previous", "←" }, { NEXT, "Next", "→" }, { ZOOM_IN, "Zoom in", "+" },
		{ ZOOM_OUT, "Zoom out", "−" }, { FIT, "Fit", "0" }, { FULL, "Full screen", "F" },
		{ INFO, v->info ? "Hide info" : "Show info", "I" },
		{ INFO_START, v->info_on_start ? "Hide info on start" : "Show info on start", "D" },
		{ HIDE_BUTTON, v->button ? "Hide ? button" : "Show ? button", "B" },

		{ RIGHT, "Rotate right", "R" }, { LEFT, "Rotate left", "Shift+R" },
		{ MIRROR, "Mirror", "H" }, { FLIP, "Upside down", "V" }, { CROP, "Crop", "C" },
		{ UNDO, "Undo", "Ctrl+Z" }, { SAVE, "Save as new file", "Ctrl+S" },
		{ COPY, "Copy", "Ctrl+C" }, { CLOSE, "Close", "Q" },
	};
	static const struct line save_as[] = {
		{ KEEP, "Save as copy", "Enter" }, { REPLACE, "Replace original", "R" },
	};
	double right = 0;

	v->card.w = 0;
	draw_list(v, A_HELP, v->help, commands, 2, 9, LG + (v->info ? READOUT + SM : 0), 0);
	if (v->crop_seen) {	/* above the crop bar, in line with its right end */
		struct bar bar = crop_bar(v);

		right = bar.x + bar.width * bar.k;
	}
	draw_list(v, A_ASK, v->ask, save_as, 1, 2, LG + BAR + SM, right);
}

/* What is there to click; the list lies on top. */
enum command screen_spot(struct viewer *v, double x, double y)
{
	for (int i = v->spot_count - 1; i >= 0; i--) {
		struct spot *s = &v->spots[i];

		if (x >= s->x && x < s->x + s->w && y >= s->y && y < s->y + s->h)
			return s->command;
	}
	return NOTHING;
}

bool screen_on_card(struct viewer *v, double x, double y)
{
	return x >= v->card.x && x < v->card.x + v->card.w && y >= v->card.y && y < v->card.y + v->card.h;
}

static gboolean on_tick(GtkWidget *area, GdkFrameClock *clock, gpointer data)
{
	struct viewer *v = data;

	(void)clock;
	if (!v->pen.moving) {
		v->tick = 0;
		return G_SOURCE_REMOVE;
	}
	gtk_widget_queue_draw(area);
	return G_SOURCE_CONTINUE;
}

void screen_draw(struct viewer *v, cairo_t *cr)
{
	v->pen.cr = cr;
	v->pen.now = g_get_monotonic_time();
	v->pen.moving = false;
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	pen_color(&v->pen, v->look.background, v->look.opacity);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

	if (v->pic && v->pic->state == FAILED)
		draw_error(v, v->pic->error);
	if (v->pic && v->pic->state == READY)
		draw_image(v, cr);
	draw_crop(v);
	v->spot_count = 0;
	draw_readouts(v);
	draw_lists(v);
	v->pen.cr = NULL;
	if (v->pen.moving && !v->tick)
		v->tick = gtk_widget_add_tick_callback(v->area, on_tick, v, NULL);
}
