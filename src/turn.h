/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Rotating, mirroring and cropping, as whole numbers.
 *
 * Any chain of these edits comes down to one crop of the original followed by
 * one of eight ways to lay it down. So an edit never touches a pixel until it
 * is saved, and ten rotations cost as much quality as none.
 */
#ifndef PLAINVIEW_TURN_H
#define PLAINVIEW_TURN_H

#include <stdbool.h>
#include <stdint.h>

/* Mirrored first (left becomes right), then turned clockwise. */
struct turn {
	unsigned mirror;	/* 0 or 1 */
	unsigned quarter;	/* 0 to 3 quarter turns */
};

struct rect {
	uint32_t x, y, w, h;
};

struct edit {
	struct rect crop;	/* in the original image; w == 0: all of it */
	struct turn turn;	/* after the crop */
};

/* First a, then b. */
static inline struct turn turn_add(struct turn a, struct turn b)
{
	return (struct turn){
		.mirror = a.mirror ^ b.mirror,
		.quarter = ((b.mirror ? 4 - a.quarter : a.quarter) + b.quarter) % 4,
	};
}

static inline struct turn turn_back(struct turn t)
{
	/* a mirrored one undoes itself */
	return t.mirror ? t : (struct turn){ 0, (4 - t.quarter) % 4 };
}

static inline bool turn_none(struct turn t)
{
	return !t.mirror && !t.quarter;
}

/* EXIF orientation 1 to 8: what to do to see the photo upright. */
static inline struct turn turn_from_exif(unsigned orientation)
{
	static const struct turn table[] = {
		{ 0, 0 }, { 0, 0 }, { 1, 0 }, { 0, 2 }, { 1, 2 },
		{ 1, 3 }, { 0, 1 }, { 1, 1 }, { 0, 3 },
	};

	return table[orientation <= 8 ? orientation : 0];
}

/* Where a rectangle of a w x h image is after the turn. */
static inline struct rect turn_rect(struct turn t, uint32_t w, uint32_t h, struct rect r)
{
	if (t.mirror)
		r.x = w - r.x - r.w;
	for (unsigned i = 0; i < t.quarter; i++) {
		struct rect old = r;
		uint32_t side = w;

		r = (struct rect){ h - old.y - old.h, old.x, old.h, old.w };
		w = h;
		h = side;
	}
	return r;
}

/* Size of the edited w x h image. */
static inline void edit_size(const struct edit *e, uint32_t w, uint32_t h,
			     uint32_t *out_w, uint32_t *out_h)
{
	if (e->crop.w) {
		w = e->crop.w;
		h = e->crop.h;
	}
	*out_w = e->turn.quarter % 2 ? h : w;
	*out_h = e->turn.quarter % 2 ? w : h;
}

/* One more crop, given in what is shown now. */
static inline void edit_crop(struct edit *e, uint32_t w, uint32_t h, struct rect shown)
{
	uint32_t sw, sh;
	struct rect r;

	edit_size(e, w, h, &sw, &sh);
	r = turn_rect(turn_back(e->turn), sw, sh, shown);
	if (e->crop.w) {
		r.x += e->crop.x;
		r.y += e->crop.y;
	}
	e->crop = r;
}

#endif
