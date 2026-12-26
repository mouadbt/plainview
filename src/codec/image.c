// SPDX-License-Identifier: GPL-3.0-or-later
/* Pixels: memory for them, making them smaller, laying them down. */
#define _GNU_SOURCE
#include <cairo.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "codec.h"

uint64_t memory_limit = 1 << 30;

/*
 * Nothing is freed one by one: the process ends after one image. The list is
 * there for the fuzzer, which reads thousands of them in one process.
 */
struct chunk {
	struct chunk *next;
	size_t size;	/* 0: from calloc, else a map */
	void *map;
	int fd;
	max_align_t data[];
};

static struct chunk *chunks;

static struct chunk *chunk_new(size_t extra)
{
	struct chunk *c = calloc(1, sizeof(*c) + extra);

	if (!c)
		fail(FAIL_BROKEN, "not enough memory");
	c->fd = -1;
	c->next = chunks;
	chunks = c;
	return c;
}

void *mem(size_t count, size_t size)
{
	size_t bytes;

	if (__builtin_mul_overflow(count, size, &bytes) || bytes > memory_limit)
		fail(FAIL_BROKEN, "needs too much memory");
	return chunk_new(bytes)->data;
}

static void chunk_drop(struct chunk *c)
{
	if (c->map)
		munmap(c->map, c->size);
	if (c->fd >= 0)
		close(c->fd);
	free(c);
}

void mem_reset(void)
{
	while (chunks) {
		struct chunk *next = chunks->next;

		chunk_drop(chunks);
		chunks = next;
	}
}

void image_new(struct image *img, uint32_t w, uint32_t h, unsigned depth)
{
	uint64_t size = (uint64_t)w * h;
	struct chunk *c;

	if (!w || !h)
		fail(FAIL_BROKEN, "it has no pixels");
	if (w > 1 << 24 || h > 1 << 24 || size > memory_limit / (depth / 2))
		fail(FAIL_BROKEN, "too big for the memory of this computer");
	size *= depth / 2;

	c = chunk_new(0);
	c->fd = memfd_create("image", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (c->fd < 0 || ftruncate(c->fd, size))
		fail(FAIL_BROKEN, "not enough memory");
	c->map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, c->fd, 0);
	if (c->map == MAP_FAILED) {
		c->map = NULL;
		fail(FAIL_BROKEN, "not enough memory");
	}
	c->size = size;

	img->w = w;
	img->h = h;
	if (!img->full_w) {
		img->full_w = w;
		img->full_h = h;
	}
	img->depth = depth;
	if (!img->bits)
		img->bits = depth;
	img->px = c->map;
	img->size = size;
	img->fd = c->fd;
}

/* The place in the list that points to the memory of this image. */
static struct chunk **chunk_of(const struct image *img)
{
	struct chunk **c = &chunks;

	while (*c && ((*c)->fd < 0 || (*c)->fd != img->fd))
		c = &(*c)->next;
	if (!*c)
		abort();
	return c;
}

/* Our view of the pixels goes away; they stay in img->fd. */
void image_unmap(struct image *img)
{
	struct chunk *c = *chunk_of(img);

	munmap(c->map, c->size);
	c->map = NULL;
	img->px = NULL;
}

void image_free(struct image *img)
{
	struct chunk **c = chunk_of(img), *old = *c;

	*c = old->next;
	chunk_drop(old);
	img->px = NULL;
	img->fd = -1;
}

void image_to_8_bits(struct image *img)
{
	const uint16_t *from = (const uint16_t *)img->px;
	struct image out = *img;
	size_t n = (size_t)img->w * img->h * 4;

	if (img->depth == 8)
		return;
	out.bits = 8;
	image_new(&out, img->w, img->h, 8);
	for (size_t i = 0; i < n; i++)
		out.px[i] = (from[i] * 255u + 32895) >> 16;
	image_free(img);
	*img = out;
}

/* RGBA bytes to cairo's pixels: one number each, alpha multiplied in. */
void image_to_native(struct image *img)
{
	uint32_t *to = (uint32_t *)img->px;
	const uint8_t *p = img->px;
	size_t n = (size_t)img->w * img->h;

	if (img->native)
		return;
	if (img->opaque) {
		for (size_t i = 0; i < n; i++, p += 4)
			to[i] = 0xff000000u | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
	} else {
		for (size_t i = 0; i < n; i++, p += 4) {
			uint32_t a = p[3], r = p[0] * a + 128, g = p[1] * a + 128, b = p[2] * a + 128;

			r = (r + (r >> 8)) >> 8;
			g = (g + (g >> 8)) >> 8;
			b = (b + (b >> 8)) >> 8;
			to[i] = a << 24 | r << 16 | g << 8 | b;
		}
	}
	img->native = true;
}

void image_from_native(struct image *img)
{
	const uint32_t *from = (const uint32_t *)img->px;
	uint8_t *p = img->px;
	size_t n = (size_t)img->w * img->h;

	for (size_t i = 0; i < n; i++, p += 4) {
		uint32_t v = from[i], a = v >> 24;

		for (int c = 0; c < 3; c++) {
			uint32_t part = v >> (16 - 8 * c) & 255;

			p[c] = a ? (part >= a ? 255 : (part * 255 + a / 2) / a) : 0;
		}
		p[3] = a;
	}
	img->native = false;
}

static cairo_surface_t *surface(struct image *img)
{
	cairo_surface_t *s = cairo_image_surface_create_for_data(img->px,
		img->opaque ? CAIRO_FORMAT_RGB24 : CAIRO_FORMAT_ARGB32,
		img->w, img->h, img->w * 4);

	if (cairo_surface_status(s))
		fail(FAIL_BROKEN, "can't be made smaller");
	return s;
}

/* cairo stops at 32767 pixels a side: skip some of a longer image */
static void image_thin_out(struct image *img, uint32_t w, uint32_t h)
{
	const uint32_t *from = (const uint32_t *)img->px;
	struct image out = *img;
	uint32_t *to;

	image_new(&out, w, h, 8);
	to = (uint32_t *)out.px;
	for (uint32_t y = 0; y < h; y++) {
		const uint32_t *row = from + (size_t)((uint64_t)y * img->h / h) * img->w;

		for (uint32_t x = 0; x < w; x++)
			*to++ = row[(uint64_t)x * img->w / w];
	}
	image_free(img);
	*img = out;
}

/* Down to the box; native pixels only. */
void image_shrink(struct image *img, uint32_t fit_w, uint32_t fit_h)
{
	double k = 1;
	struct image out;
	cairo_surface_t *from, *to;
	cairo_t *cr;
	uint32_t w, h;

	if (img->w > MAX_SIDE || img->h > MAX_SIDE) {
		uint32_t side = img->w > img->h ? img->w : img->h;

		w = (uint64_t)img->w * MAX_SIDE / side;
		h = (uint64_t)img->h * MAX_SIDE / side;
		image_thin_out(img, w ? w : 1, h ? h : 1);
	}
	if (!fit_w || !fit_h)
		return;
	k = (double)fit_w / img->w;
	if ((double)fit_h / img->h < k)
		k = (double)fit_h / img->h;
	if (k >= 1)
		return;

	w = img->w * k + .5;
	h = img->h * k + .5;
	out = *img;
	image_new(&out, w ? w : 1, h ? h : 1, 8);
	from = surface(img);
	to = surface(&out);
	cr = cairo_create(to);
	cairo_scale(cr, (double)out.w / img->w, (double)out.h / img->h);
	cairo_set_source_surface(cr, from, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_paint(cr);
	if (cairo_status(cr))
		fail(FAIL_BROKEN, "can't be made smaller");
	cairo_destroy(cr);
	cairo_surface_destroy(to);
	cairo_surface_destroy(from);
	image_free(img);
	*img = out;
}

/*
 * Copy pixel by pixel, nothing is mixed. In squares, because a turned image is
 * read against the direction of memory.
 */
#define COPY(type)								\
	do {									\
		const type *from = (const type *)img->px;			\
		type *to = (type *)out.px;					\
		for (uint32_t ty = 0; ty < h; ty += 64)				\
			for (uint32_t tx = 0; tx < w; tx += 64)			\
				for (uint32_t y = ty; y < h && y < ty + 64; y++) {	\
					int64_t at = start + y * down + tx * right;	\
					type *row = to + (size_t)y * w;		\
					for (uint32_t x = tx; x < w && x < tx + 64; x++) {	\
						row[x] = from[at];		\
						at += right;			\
					}					\
				}						\
	} while (0)

void image_edit(struct image *img, struct edit edit)
{
	struct rect crop = edit.crop.w ? edit.crop : (struct rect){ 0, 0, img->w, img->h };
	struct turn back = turn_back(edit.turn);
	struct image out = *img;
	int64_t start, right, down;
	struct rect p, q;
	uint32_t w, h;

	if (crop.w > img->w || crop.h > img->h ||
	    crop.x > img->w - crop.w || crop.y > img->h - crop.h)
		fail(FAIL_BROKEN, "the crop is outside of the image");
	if (turn_none(edit.turn) && crop.w == img->w && crop.h == img->h)
		return;

	edit_size(&(struct edit){ crop, edit.turn }, 0, 0, &w, &h);
	out.full_w = out.full_h = 0;
	image_new(&out, w, h, img->depth);

	/* the first pixel comes from p, its neighbours show the direction */
	p = turn_rect(back, w, h, (struct rect){ 0, 0, 1, 1 });
	start = (int64_t)(crop.y + p.y) * img->w + crop.x + p.x;
	q = turn_rect(back, w, h, (struct rect){ 1, 0, 1, 1 });
	right = (int64_t)(int32_t)(q.y - p.y) * img->w + (int32_t)(q.x - p.x);
	q = turn_rect(back, w, h, (struct rect){ 0, 1, 1, 1 });
	down = (int64_t)(int32_t)(q.y - p.y) * img->w + (int32_t)(q.x - p.x);

	if (img->depth == 8)
		COPY(uint32_t);
	else
		COPY(uint64_t);
	image_free(img);
	*img = out;
}

/* Files of gray images stay gray, unless their profile is about RGB. */
bool image_is_gray(const struct image *img)
{
	size_t n = (size_t)img->w * img->h;

	if (!img->gray || !color_fits(img->icc, true))
		return false;
	if (img->depth == 8) {
		const uint8_t *p = img->px;

		for (size_t i = 0; i < n; i++, p += 4)
			if (p[0] != p[1] || p[1] != p[2])
				return false;
	} else {
		const uint16_t *p = (const uint16_t *)img->px;

		for (size_t i = 0; i < n; i++, p += 4)
			if (p[0] != p[1] || p[1] != p[2])
				return false;
	}
	return true;
}

/*
 * A row as files want it: gray or RGB, then alpha if there is any. Its size.
 * It never gets longer, so row after row can be packed where the image is.
 */
size_t image_row(const struct image *img, uint32_t y, bool gray, uint8_t *to)
{
	const size_t part = img->depth / 8, colors = (gray ? 1 : 3) * part;
	const uint8_t *p = img->px + (size_t)y * img->w * 4 * part;
	uint8_t *q = to;

	for (uint32_t x = 0; x < img->w; x++, p += 4 * part) {
		memmove(q, p, colors);
		q += colors;
		if (!img->opaque) {
			memmove(q, p + 3 * part, part);
			q += part;
		}
	}
	return q - to;
}

void output_add(struct output *out, const void *data, size_t size)
{
	if (size > out->room - out->size) {
		size_t room = out->room ? out->room * 2 : 1 << 20;
		uint8_t *new;

		while (room - out->size < size)
			room *= 2;
		if (room > 4 * memory_limit)
			fail(FAIL_BROKEN, "the new file gets too big");
		new = realloc(out->data, room);
		if (!new)
			fail(FAIL_BROKEN, "not enough memory");
		out->data = new;
		out->room = room;
	}
	if (size)
		memcpy(out->data + out->size, data, size);
	out->size += size;
}
