// SPDX-License-Identifier: GPL-3.0-or-later
/* The crop box. Only arithmetic, so it can be tested without a window. */
#include <math.h>
#include <stdio.h>

#include "app.h"

static const struct {
	const char *name, *turned;
	double a, b;		/* 0 0: free, -1: like the image */
} shapes[CROP_SHAPES] = {
	{ "Free", "Free", 0, 0 }, { "Original", "Original", -1, -1 }, { "1:1", "1:1", 1, 1 },
	{ "5:4", "4:5", 5, 4 }, { "4:3", "3:4", 4, 3 }, { "3:2", "2:3", 3, 2 },
	{ "16:9", "9:16", 16, 9 }, { "21:9", "9:21", 21, 9 },
};

static const int grids[CROP_GRIDS] = { 3, 9, 0 };

void crop_begin(struct crop *c, double w, double h)
{
	*c = (struct crop){ .w = w, .h = h, .box = { 0, 0, w, h }, .tall = h > w };
}

const char *crop_label(const struct crop *c, int shape)
{
	return c->tall ? shapes[shape].turned : shapes[shape].name;
}

int crop_lines(const struct crop *c)
{
	return grids[c->grid];
}

double crop_ratio(const struct crop *c)
{
	double a = shapes[c->shape].a, b = shapes[c->shape].b;

	if (!a)
		return 0;
	if (a < 0) {
		a = MAX(c->w, c->h);
		b = MIN(c->w, c->h);
	}
	return c->tall ? b / a : a / b;
}

static void put(struct crop *c, double x, double y, double w, double h)
{
	x = MAX(0, MIN(c->w - w, x));
	y = MAX(0, MIN(c->h - h, y));
	c->box = (struct box){ x, y, x + w, y + h };
}

/* The biggest box of that shape, around the same centre. */
void crop_choose(struct crop *c, int shape, bool turn)
{
	double r, w;

	c->shape = ((shape % CROP_SHAPES) + CROP_SHAPES) % CROP_SHAPES;
	if (turn)
		c->tall = !c->tall;
	r = crop_ratio(c);
	if (!r)
		return;
	w = MIN(c->w, c->h * r);
	put(c, (c->box.x0 + c->box.x1) / 2 - w / 2, (c->box.y0 + c->box.y1) / 2 - w / r / 2, w, w / r);
}

void crop_move(struct crop *c, struct box from, double dx, double dy)
{
	put(c, from.x0 + dx, from.y0 + dy, from.x1 - from.x0, from.y1 - from.y0);
}

/* What is under the pointer: an edge, a corner, the inside (0, 0); false: nothing. */
bool crop_grab(const struct crop *c, double x, double y, double near, struct side *side)
{
	struct box b = c->box;

	if (x < b.x0 - near || x > b.x1 + near || y < b.y0 - near || y > b.y1 + near)
		return false;
	*side = (struct side){ 0, 0 };
	if (MIN(fabs(x - b.x0), fabs(x - b.x1)) <= near)
		side->x = fabs(x - b.x0) < fabs(x - b.x1) ? -1 : 1;
	if (MIN(fabs(y - b.y0), fabs(y - b.y1)) <= near)
		side->y = fabs(y - b.y0) < fabs(y - b.y1) ? -1 : 1;
	return true;
}

/* Pull an edge or corner of `from` to x, y. The opposite side stays. */
void crop_resize(struct crop *c, struct box from, struct side s, double x, double y)
{
	double r = crop_ratio(c), least = MIN(8, MIN(c->w, c->h));
	double ax = s.x < 0 ? from.x1 : from.x0, ay = s.y < 0 ? from.y1 : from.y0;
	double room_w = s.x < 0 ? ax : c->w - ax, room_h = s.y < 0 ? ay : c->h - ay;
	double w = s.x ? MIN(room_w, MAX(least, (x - ax) * s.x)) : from.x1 - from.x0;
	double h = s.y ? MIN(room_h, MAX(least, (y - ay) * s.y)) : from.y1 - from.y0;

	if (r) {
		double cx = (from.x0 + from.x1) / 2, cy = (from.y0 + from.y1) / 2;

		if (!s.x) {
			room_w = 2 * MIN(cx, c->w - cx);
			w = h * r;
		} else if (!s.y) {
			room_h = 2 * MIN(cy, c->h - cy);
		} else {
			w = MAX(w, h * r);
		}
		w = MIN(MAX(w, least), MIN(room_w, room_h * r));
		h = w / r;
		if (!s.x)
			ax = cx - w / 2;
		if (!s.y)
			ay = cy - h / 2;
	}
	c->box = (struct box){
		s.x < 0 ? ax - w : ax, s.y < 0 ? ay - h : ay,
		s.x < 0 ? ax : ax + w, s.y < 0 ? ay : ay + h,
	};
}

/* Whole pixels, always inside of the image. */
struct rect crop_pixels(const struct crop *c)
{
	double r = crop_ratio(c);
	double w = MAX(1, MIN(c->w, rint(c->box.x1 - c->box.x0)));
	double h = MAX(1, MIN(c->h, r ? rint(w / r) : rint(c->box.y1 - c->box.y0)));

	return (struct rect){
		.x = MAX(0, MIN(c->w - w, rint(c->box.x0))),
		.y = MAX(0, MIN(c->h - h, rint(c->box.y0))),
		.w = w,
		.h = h,
	};
}
