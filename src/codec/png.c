// SPDX-License-Identifier: GPL-3.0-or-later
#include <png.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "codec.h"

static const uint8_t signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };

struct source {
	const uint8_t *data;
	size_t size, at;
};

static void read_some(png_structp png, png_bytep to, size_t n)
{
	struct source *s = png_get_io_ptr(png);

	if (n > s->size - s->at)
		png_error(png, "the file ends too early");
	memcpy(to, s->data + s->at, n);
	s->at += n;
}

static void on_error(png_structp png, png_const_charp text)
{
	struct image *img = png_get_error_ptr(png);

	if (!img || !img->px)
		fail(FAIL_BROKEN, "%s", text);
	img->damaged = true;	/* some rows are there: show them */
	png_longjmp(png, 1);
}

static void on_warning(png_structp png, png_const_charp text)
{
	(void)png, (void)text;
}

static struct blob keep(const void *data, size_t size)
{
	uint8_t *copy = mem(size, 1);

	memcpy(copy, data, size);
	return (struct blob){ copy, size };
}

static void read_extras(png_structp png, png_infop info, struct image *img)
{
	png_charp name;
	png_bytep data;
	png_uint_32 size;
	int method;

	if (!img->icc.size && png_get_iCCP(png, info, &name, &method, &data, &size))
		img->icc = keep(data, size);
#ifdef PNG_eXIf_SUPPORTED
	if (!img->exif.size && png_get_eXIf_1(png, info, &size, &data) && size)
		img->exif = exif_strip_header(keep(data, size));
#endif
}

void png_read_one(const uint8_t *data, size_t size, bool deep, struct image *img)
{
	struct source source = { data, size, 0 };
	png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, img, on_error, on_warning);
	png_infop info = png ? png_create_info_struct(png) : NULL;
	png_infop end = info ? png_create_info_struct(png) : NULL;
	uint32_t w, h;
	int depth, type, passes;

	if (!end)
		fail(FAIL_BROKEN, "not enough memory");
	img->px = NULL;
	if (setjmp(png_jmpbuf(png)))
		goto out;
	png_set_read_fn(png, &source, read_some);
	png_set_user_limits(png, 1 << 24, 1 << 24);
	png_read_info(png, info);
	png_get_IHDR(png, info, &w, &h, &depth, &type, NULL, NULL, NULL);
	read_extras(png, info, img);

	img->gray = !(type & PNG_COLOR_MASK_COLOR);
	img->opaque = !(type & PNG_COLOR_MASK_ALPHA) && !png_get_valid(png, info, PNG_INFO_tRNS);
	img->lossless = true;
	png_set_expand(png);
	if (type == PNG_COLOR_TYPE_GRAY || type == PNG_COLOR_TYPE_GRAY_ALPHA)
		png_set_gray_to_rgb(png);
	if (depth == 16 && !deep) {
		png_set_scale_16(png);
		depth = 8;
	} else if (depth == 16 && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) {
		png_set_swap(png);
	}
	png_set_add_alpha(png, 0xffff, PNG_FILLER_AFTER);
	passes = png_set_interlace_handling(png);
	png_read_update_info(png, info);

	image_new(img, w, h, depth == 16 ? 16 : 8);
	if (png_get_rowbytes(png, info) != img->size / h)
		fail(FAIL_BROKEN, "strange PNG");
	while (passes--)
		for (uint32_t y = 0; y < h; y++)
			png_read_row(png, img->px + (size_t)y * (img->size / h), NULL);
	png_read_end(png, end);
	read_extras(png, end, img);
out:
	png_destroy_read_struct(&png, &info, &end);
}

/* --- animated PNG: each frame is made into a PNG of its own --- */

struct apng {
	struct input in;
	size_t at, first_data;
	uint32_t w, h, last_delay;
	uint8_t *canvas, *before;	/* what is shown; how it was one frame ago */
	struct rect old;		/* where the last frame was */
	unsigned dispose;		/* and how to take it away */
	struct blob icc;
	bool started;
};

struct chunk {
	const uint8_t *all, *body;
	uint32_t size;
	char type[5];
};

static bool next_chunk(const struct input *in, size_t *at, struct chunk *c)
{
	if (in->size < 12 || *at > in->size - 12)
		return false;
	c->all = in->data + *at;
	c->size = be32(c->all);
	if (c->size > in->size - 12 - *at)
		return false;
	c->body = c->all + 8;
	memcpy(c->type, c->all + 4, 4);
	c->type[4] = 0;
	*at += 12 + (size_t)c->size;
	return true;
}

static void add_chunk(struct output *out, const char *type, const uint8_t *body, uint32_t size)
{
	const uint8_t head[] = { size >> 24, size >> 16, size >> 8, size,
				 type[0], type[1], type[2], type[3] };
	uint32_t crc = crc32(crc32(0, head + 4, 4), body, size);

	output_add(out, head, 8);
	output_add(out, body, size);
	output_add(out, (uint8_t[]){ crc >> 24, crc >> 16, crc >> 8, crc }, 4);
}

static void blend(struct apng *a, const struct image *frame, struct rect r, bool over)
{
	for (uint32_t y = 0; y < r.h; y++) {
		const uint8_t *from = frame->px + (size_t)y * r.w * 4;
		uint8_t *to = a->canvas + ((size_t)(r.y + y) * a->w + r.x) * 4;

		for (uint32_t x = 0; x < r.w; x++, from += 4, to += 4) {
			unsigned a1 = from[3], a2 = to[3] * (255 - a1) / 255, sum = a1 + a2;

			if (!over || a1 == 255 || !a2) {
				if (!over || a1)
					memcpy(to, from, 4);
				continue;
			}
			for (int c = 0; c < 3 && a1; c++)
				to[c] = (from[c] * a1 + to[c] * a2) / sum;
			to[3] = sum;
		}
	}
}

static bool apng_next(void *state, struct image *img)
{
	static const uint8_t none[1];
	struct apng *a = state;
	struct image frame = { 0 };
	struct output png = { 0 };
	struct chunk c = { 0 }, control;
	struct rect r;
	size_t at = a->at, row = (size_t)a->w * 4;
	uint8_t header[13];
	bool data = false;

	/* find the next frame that is part of the animation */
	while (next_chunk(&a->in, &at, &c) && strcmp(c.type, "fcTL"))
		;
	if (strcmp(c.type, "fcTL") || c.size < 26)
		return false;
	control = c;
	r = (struct rect){ be32(control.body + 12), be32(control.body + 16),
			   be32(control.body + 4), be32(control.body + 8) };
	if (!r.w || !r.h || r.w > a->w || r.h > a->h || r.x > a->w - r.w || r.y > a->h - r.h)
		return false;

	output_add(&png, signature, 8);
	for (size_t i = 8; next_chunk(&a->in, &i, &c) && strcmp(c.type, "IDAT");) {
		if (!strcmp(c.type, "IHDR") && c.size == 13) {
			memcpy(header, c.body, 13);
			memcpy(header, control.body + 4, 8);
			add_chunk(&png, "IHDR", header, 13);
		} else if (!strcmp(c.type, "PLTE") || !strcmp(c.type, "tRNS")) {
			add_chunk(&png, c.type, c.body, c.size);
		}
	}
	for (a->at = at; next_chunk(&a->in, &at, &c) && strcmp(c.type, "fcTL"); a->at = at) {
		if (!strcmp(c.type, "IDAT"))
			add_chunk(&png, "IDAT", c.body, c.size);
		else if (!strcmp(c.type, "fdAT") && c.size > 4)
			add_chunk(&png, "IDAT", c.body + 4, c.size - 4);
		else
			continue;
		data = true;
	}
	add_chunk(&png, "IEND", none, 0);
	if (!data) {
		free(png.data);
		return false;
	}
	png_read_one(png.data, png.size, false, &frame);
	free(png.data);
	if (frame.w != r.w || frame.h != r.h)
		return false;

	/* take the last frame away, then draw this one */
	if (a->started && a->dispose == 1) {
		for (uint32_t y = 0; y < a->old.h; y++)
			memset(a->canvas + (a->old.y + y) * row + (size_t)a->old.x * 4, 0,
			       (size_t)a->old.w * 4);
	} else if (a->started && a->dispose == 2) {
		memcpy(a->canvas, a->before, row * a->h);
	}
	memcpy(a->before, a->canvas, row * a->h);
	blend(a, &frame, r, control.body[25]);
	image_free(&frame);
	a->old = r;
	a->dispose = control.body[24];
	a->started = true;

	image_new(img, a->w, a->h, 8);
	memcpy(img->px, a->canvas, row * a->h);
	img->icc = a->icc;
	return true;
}

static uint32_t frame_delay(const struct apng *a)
{
	size_t at = a->at;
	struct chunk c;
	uint32_t num, den;

	while (next_chunk(&a->in, &at, &c))
		if (!strcmp(c.type, "fcTL") && c.size >= 26) {
			num = be16(c.body + 20);
			den = be16(c.body + 22);
			return num * 1000 / (den ? den : 100);
		}
	return 0;
}

struct apng_movie {
	struct apng a;
	struct movie *movie;
};

static bool apng_step(void *state, struct image *img)
{
	struct apng_movie *m = state;
	uint32_t delay = frame_delay(&m->a);

	if (!apng_next(&m->a, img))
		return false;
	m->movie->delay = delay <= 10 ? 100 : delay;
	return true;
}

static void apng_rewind(void *state)
{
	struct apng_movie *m = state;

	m->a.at = 8;
	m->a.started = false;
	memset(m->a.canvas, 0, (size_t)m->a.w * m->a.h * 4);
}

bool png_read(const struct input *in, struct image *img, struct movie *movie)
{
	struct apng_movie *m;
	struct chunk c, header = { 0 };
	unsigned frames = 0, controls = 0;
	uint64_t pixels;

	if (in->size < 8 || memcmp(in->data, signature, 8))
		return false;
	for (size_t at = 8; next_chunk(in, &at, &c);) {
		if (!strcmp(c.type, "IHDR") && c.size == 13)
			header = c;
		else if (!strcmp(c.type, "acTL") && c.size >= 8)
			frames = be32(c.body);
		else if (!strcmp(c.type, "fcTL"))
			controls++;
	}
	if (!in->save && frames > 1 && controls > 1 && header.body) {
		m = mem(1, sizeof(*m));
		m->movie = movie;
		m->a = (struct apng){ .in = *in, .at = 8,
				      .w = be32(header.body), .h = be32(header.body + 4) };
		pixels = (uint64_t)m->a.w * m->a.h;
		if (!pixels || pixels > memory_limit / 16)
			fail(FAIL_BROKEN, "too big for the memory of this computer");
		m->a.canvas = mem(pixels, 4);
		m->a.before = mem(pixels, 4);
		if (apng_step(m, img)) {
			*movie = (struct movie){ apng_step, apng_rewind, m, movie->delay };
			return true;
		}
	}
	png_read_one(in->data, in->size, in->save, img);
	img->more = frames > 1;
	return true;
}

/* --- writing --- */

static void write_some(png_structp png, png_bytep data, size_t n)
{
	output_add(png_get_io_ptr(png), data, n);
}

static void no_flush(png_structp png)
{
	(void)png;
}

static void write_png(struct image *img, struct output *out, bool fast)
{
	png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, on_error, on_warning);
	png_infop info = png ? png_create_info_struct(png) : NULL;
	bool gray = image_is_gray(img);
	size_t step = img->depth / 2, part = img->depth / 8;
	uint8_t *line = mem(img->w, 8);
	int type;

	if (!info)
		fail(FAIL_BROKEN, "not enough memory");
	type = gray ? (img->opaque ? PNG_COLOR_TYPE_GRAY : PNG_COLOR_TYPE_GRAY_ALPHA)
		    : (img->opaque ? PNG_COLOR_TYPE_RGB : PNG_COLOR_TYPE_RGB_ALPHA);
	png_set_write_fn(png, out, write_some, no_flush);
	png_set_user_limits(png, 1 << 24, 1 << 24);
	png_set_IHDR(png, info, img->w, img->h, img->depth, type, PNG_INTERLACE_NONE,
		     PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
	if (fast) {
		png_set_compression_level(png, 1);
		png_set_filter(png, 0, PNG_FILTER_SUB);
	}
	if (img->icc.size)
		png_set_iCCP(png, info, "icc", PNG_COMPRESSION_TYPE_BASE, img->icc.data, img->icc.size);
#ifdef PNG_eXIf_SUPPORTED
	if (img->exif.size)
		png_set_eXIf_1(png, info, img->exif.size, (png_bytep)img->exif.data);
#endif
	png_write_info(png, info);
	if (img->depth == 16 && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
		png_set_swap(png);
	for (uint32_t y = 0; y < img->h; y++) {
		const uint8_t *p = img->px + (size_t)y * img->w * step;
		uint8_t *q = line;

		for (uint32_t x = 0; x < img->w; x++, p += step) {
			memcpy(q, p, gray ? part : 3 * part);
			q += gray ? part : 3 * part;
			if (!img->opaque) {
				memcpy(q, p + 3 * part, part);
				q += part;
			}
		}
		png_write_row(png, line);
	}
	png_write_end(png, info);
	png_destroy_write_struct(&png, &info);
}

bool png_write(struct image *img, struct output *out)
{
	write_png(img, out, false);
	return true;
}

void png_write_fast(struct image *img, struct output *out)
{
	write_png(img, out, true);
}
