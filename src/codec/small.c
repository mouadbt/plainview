// SPDX-License-Identifier: GPL-3.0-or-later
/* Formats simple enough to need no library: BMP, ICO, PNM, QOI, farbfeld, TGA, and pictures in a ZIP. */
#include <string.h>
#include <zlib.h>

#include "codec.h"

static void set(uint8_t *p, unsigned r, unsigned g, unsigned b, unsigned a)
{
	p[0] = r;
	p[1] = g;
	p[2] = b;
	p[3] = a;
}

/* --- BMP, and the bitmaps inside of ICO and CUR --- */

struct dib {
	const uint8_t *data;
	size_t size, header, pixels;
	bool icon;	/* half of the height is a mask */
};

/* v's bits under the mask, spread over 0 to 255 */
static unsigned under_mask(uint32_t v, uint32_t mask)
{
	unsigned shift, max;

	if (!mask)
		return 0;
	shift = __builtin_ctz(mask);
	max = mask >> shift;
	return ((uint64_t)((v & mask) >> shift) * 255 + max / 2) / max;
}

/* Fills indexes, a byte for each pixel, from the lowest row up. False: it ends too early. */
static bool unpack_rle(const struct dib *d, unsigned bpp, uint8_t *to, uint32_t w, uint32_t h)
{
	size_t at = d->pixels;
	uint32_t x = 0, y = 0;

	while (at + 2 <= d->size && y < h) {
		unsigned n = d->data[at], v = d->data[at + 1];

		at += 2;
		if (n) {	/* n times the same */
			for (unsigned i = 0; i < n && x < w; i++, x++)
				to[(size_t)y * w + x] = bpp == 8 ? v : i % 2 ? v & 15 : v >> 4;
		} else if (v == 0) {
			x = 0;
			y++;
		} else if (v == 1) {
			return true;
		} else if (v == 2) {
			if (at + 2 > d->size)
				return false;
			x += d->data[at];
			y += d->data[at + 1];
			at += 2;
		} else {	/* v different ones */
			size_t bytes = bpp == 8 ? v : (v + 1) / 2;

			if (bytes > d->size - at)
				return false;
			for (unsigned i = 0; i < v && x < w; i++, x++) {
				unsigned b = d->data[at + (bpp == 8 ? i : i / 2)];

				to[(size_t)y * w + x] = bpp == 8 ? b : i % 2 ? b & 15 : b >> 4;
			}
			at += (bytes + 1) & ~(size_t)1;
		}
	}
	return y >= h || (y == h - 1 && x >= w);	/* some leave out the end mark */
}

static void read_dib(struct dib *d, struct image *img)
{
	const uint8_t *p = d->data + d->header, *palette;
	uint32_t length, w, h, bpp, packing = 0, colors = 0, mask[4] = { 0 };
	unsigned entry = 4;
	size_t row, at;
	uint8_t *indexes = NULL;
	bool down = false, see_through = false;

	if (d->size < d->header + 12)
		fail(FAIL_BROKEN, "the file ends too early");
	length = le32(p);
	if (length > d->size - d->header || (length != 12 && length < 40))
		fail(FAIL_BROKEN, "strange BMP");
	if (length == 12) {
		w = le16(p + 4);
		h = le16(p + 6);
		bpp = le16(p + 10);
		entry = 3;
	} else {
		w = le32(p + 4);
		h = le32(p + 8);
		bpp = le16(p + 14);
		packing = le32(p + 16);
		colors = le32(p + 32);
		if (h > INT32_MAX) {	/* negative: from the top down */
			h = -h;
			down = true;
		}
	}
	if (d->icon)
		h /= 2;
	if (!w || !h || w > 1 << 24 || h > 1 << 24 ||
	    (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) ||
	    !(packing == 0 || (packing == 1 && bpp == 8) || (packing == 2 && bpp == 4) ||
	      ((packing == 3 || packing == 6) && (bpp == 16 || bpp == 32))))
		fail(FAIL_UNKNOWN, "a kind of BMP we don't know");

	at = d->header + length;
	if (packing == 3 || packing == 6) {
		unsigned n = packing == 6 || length >= 56 ? 4 : 3;

		if (d->size - d->header < 40 + 4 * n)
			fail(FAIL_BROKEN, "the file ends too early");
		for (unsigned i = 0; i < n; i++)
			mask[i] = le32(p + 40 + 4 * i);
		if (length == 40)
			at += 4 * n;
	} else if (bpp == 16) {
		mask[0] = 0x7c00;
		mask[1] = 0x3e0;
		mask[2] = 0x1f;
	} else if (bpp == 32) {
		mask[0] = 0xff0000;
		mask[1] = 0xff00;
		mask[2] = 0xff;
		mask[3] = d->icon ? 0xff000000 : 0;
	}
	palette = d->data + (at < d->size ? at : d->size);
	if (bpp <= 8) {
		if (!colors || colors > 1u << bpp)
			colors = 1u << bpp;
		if (colors > (d->size - (palette - d->data)) / entry)
			colors = (d->size - (palette - d->data)) / entry;
	}
	if (!d->pixels)
		d->pixels = at + (size_t)colors * entry;
	if (d->pixels >= d->size)
		fail(FAIL_BROKEN, "the file ends too early");

	image_new(img, w, h, 8);
	img->opaque = !d->icon && !mask[3];
	img->lossless = true;
	if (packing == 1 || packing == 2) {
		indexes = mem((size_t)w * h, 1);
		img->damaged = !unpack_rle(d, bpp, indexes, w, h);
	}
	row = ((size_t)w * bpp + 31) / 32 * 4;
	for (uint32_t i = 0; i < h; i++) {
		uint8_t *to = img->px + (size_t)(down ? i : h - 1 - i) * w * 4;
		const uint8_t *from = d->data + d->pixels + i * row;

		if (!indexes && i * row + ((size_t)w * bpp + 7) / 8 > d->size - d->pixels) {
			img->damaged = true;
			break;
		}
		for (uint32_t x = 0; x < w; x++, to += 4) {
			uint32_t v;

			if (bpp > 8 && bpp != 24) {
				v = bpp == 16 ? le16(from + 2 * (size_t)x) : le32(from + 4 * (size_t)x);
				set(to, under_mask(v, mask[0]), under_mask(v, mask[1]),
				    under_mask(v, mask[2]), mask[3] ? under_mask(v, mask[3]) : 255);
				see_through |= to[3];
			} else if (bpp == 24) {
				const uint8_t *c = from + 3 * (size_t)x;

				set(to, c[2], c[1], c[0], 255);
			} else {
				v = indexes ? indexes[(size_t)i * w + x] :
				    from[x * (uint64_t)bpp / 8] >> (8 - bpp - x * (uint64_t)bpp % 8) & ((1 << bpp) - 1);
				if (v < colors)
					set(to, palette[v * entry + 2], palette[v * entry + 1],
					    palette[v * entry], 255);
				else
					set(to, 0, 0, 0, 255);
			}
		}
	}
	/* an alpha of 0 everywhere means: nobody thought of it */
	if (bpp == 32 && mask[3] && !see_through)
		for (size_t i = 3; i < img->size; i += 4)
			img->px[i] = 255;
	if (d->icon && (bpp < 32 || !see_through)) {
		size_t mask_row = ((size_t)w + 31) / 32 * 4, start = d->pixels + row * h;

		for (uint32_t i = 0; i < h && start + (i + 1) * mask_row <= d->size; i++)
			for (uint32_t x = 0; x < w; x++)
				if (d->data[start + i * mask_row + x / 8] >> (7 - x % 8) & 1)
					set(img->px + ((size_t)(down ? i : h - 1 - i) * w + x) * 4, 0, 0, 0, 0);
	}
}

bool bmp_read(const struct input *in, struct image *img, struct movie *movie)
{
	struct dib d = { in->data, in->size, 14, 0, false };

	(void)movie;
	if (in->size < 26 || memcmp(in->data, "BM", 2))
		return false;
	d.pixels = le32(in->data + 10);
	read_dib(&d, img);
	return true;
}

bool bmp_write(struct image *img, struct output *out)
{
	uint8_t head[14 + 108] = { 'B', 'M' };
	unsigned length = img->opaque ? 40 : 108, step = img->opaque ? 3 : 4;
	size_t row = ((size_t)img->w * step + 3) / 4 * 4;
	uint64_t size = 14 + length + (uint64_t)row * img->h;
	uint8_t *line = mem(row, 1);
	const uint32_t numbers[][2] = {
		{ 2, size }, { 10, 14 + length }, { 14, length }, { 18, img->w }, { 22, img->h },
		{ 26, 1 | step * 8 << 16 }, { 30, img->opaque ? 0 : 3 }, { 34, row * img->h },
		{ 38, 2835 }, { 42, 2835 },	/* 72 dots an inch */
		/* only in the long header: which byte is which, and sRGB */
		{ 54, 0xff0000 }, { 58, 0xff00 }, { 62, 0xff }, { 66, 0xff000000 }, { 70, 0x73524742 },
	};

	image_to_8_bits(img);
	if (size > UINT32_MAX)
		fail(FAIL_BROKEN, "too big for a BMP");
	for (size_t i = 0; i < (img->opaque ? 10 : 15); i++)
		for (int b = 0; b < 4; b++)
			head[numbers[i][0] + b] = numbers[i][1] >> 8 * b;
	output_add(out, head, 14 + length);
	for (uint32_t y = img->h; y--;) {
		const uint8_t *p = img->px + (size_t)y * img->w * 4;

		for (uint32_t x = 0; x < img->w; x++, p += 4) {
			uint8_t *q = line + (size_t)x * step;

			q[0] = p[2];
			q[1] = p[1];
			q[2] = p[0];
			if (step == 4)
				q[3] = p[3];
		}
		output_add(out, line, row);
	}
	return true;
}

/* Icons hold the same picture in many sizes: take the best one. */
bool ico_read(const struct input *in, struct image *img, struct movie *movie)
{
	const uint8_t *p = in->data;
	unsigned n, best = 0;
	uint32_t at, size;

	(void)movie;
	if (in->size < 22 || p[0] || p[1] || (p[2] != 1 && p[2] != 2) || p[3] || p[9])
		return false;
	n = le16(p + 4);
	if (!n || in->size < 6 + 16 * (size_t)n)
		return false;
	for (unsigned i = 0, value = 0; i < n; i++) {
		const uint8_t *e = p + 6 + 16 * i;
		unsigned side = e[0] ? e[0] : 256, bits = p[2] == 1 ? le16(e + 6) : 0;

		if (side * 64 + (bits > 32 ? 32 : bits) >= value) {
			value = side * 64 + (bits > 32 ? 32 : bits);
			best = i;
		}
	}
	size = le32(p + 6 + 16 * best + 8);
	at = le32(p + 6 + 16 * best + 12);
	if (at >= in->size || in->size - at < 12)
		return false;
	if (size > in->size - at)
		size = in->size - at;
	if (size > 8 && !memcmp(p + at, "\x89PNG", 4)) {
		png_read_one(p + at, size, false, img);
	} else {
		struct dib d = { p + at, size, 0, 0, true };

		read_dib(&d, img);
	}
	img->more = n > 1;
	return true;
}

/* --- PNM: numbers as text, or bytes --- */

struct text {
	const uint8_t *data;
	size_t size, at;
};

static int next_char(struct text *t)
{
	return t->at < t->size ? t->data[t->at++] : -1;
}

static bool is_space(int c)
{
	return c == ' ' || (c >= '\t' && c <= '\r');
}

static uint32_t next_number(struct text *t)
{
	uint32_t n = 0;
	int c = next_char(t);

	while (is_space(c) || c == '#') {
		while (c == '#' && c >= 0)
			do {
				c = next_char(t);
			} while (c >= 0 && c != '\n');
		c = next_char(t);
	}
	if (c < '0' || c > '9')
		return UINT32_MAX;
	for (; c >= '0' && c <= '9'; c = next_char(t))
		n = n < 100000000 ? n * 10 + c - '0' : n;
	return n;	/* the one space after it is gone, too */
}

static bool next_word(struct text *t, char *word, size_t room)
{
	size_t n = 0;
	int c = next_char(t);

	while (is_space(c))
		c = next_char(t);
	for (; c >= 0 && !is_space(c); c = next_char(t))
		if (n + 1 < room)
			word[n++] = c;
	word[n] = 0;
	if (c >= 0)
		t->at--;
	return n;
}

bool pnm_read(const struct input *in, struct image *img, struct movie *movie)
{
	struct text t = { in->data, in->size, 2 };
	uint32_t w = 0, h = 0, max = 1, parts = 0;
	unsigned kind, wide;
	bool deep;

	(void)movie;
	if (in->size < 8 || in->data[0] != 'P' || in->data[1] < '1' || in->data[1] > '7' ||
	    !is_space(in->data[2]))
		return false;
	kind = in->data[1] - '0';
	if (kind == 7) {
		char word[32];

		while (next_word(&t, word, sizeof(word)) && strcmp(word, "ENDHDR")) {
			if (!strcmp(word, "WIDTH"))
				w = next_number(&t);
			else if (!strcmp(word, "HEIGHT"))
				h = next_number(&t);
			else if (!strcmp(word, "DEPTH"))
				parts = next_number(&t);
			else if (!strcmp(word, "MAXVAL"))
				max = next_number(&t);
			else	/* TUPLTYPE or a remark: skip the line */
				while (t.at < t.size && t.data[t.at] != '\n')
					t.at++;
		}
		next_char(&t);
	} else {
		w = next_number(&t);
		h = next_number(&t);
		if (kind != 1 && kind != 4)
			max = next_number(&t);
		parts = kind == 3 || kind == 6 ? 3 : 1;
	}
	if (!w || !h || w > 1 << 24 || h > 1 << 24 || !max || max > 65535 || !parts || parts > 4)
		fail(FAIL_BROKEN, "strange PNM");

	deep = in->save && max > 255;
	wide = max > 255 ? 2 : 1;
	image_new(img, w, h, deep ? 16 : 8);
	img->opaque = parts % 2;
	img->gray = parts < 3;
	img->lossless = true;
	for (uint32_t y = 0; y < h; y++) {
		size_t line = kind == 4 ? (w + 7) / 8 : (size_t)w * parts * wide;
		const uint8_t *p = t.data + t.at;

		if (kind > 3) {
			if (line > t.size - t.at) {
				img->damaged = true;
				break;
			}
			t.at += line;
		}
		for (uint32_t x = 0; x < w; x++) {
			uint32_t v[4] = { 0, 0, 0, max };

			for (unsigned c = 0; c < parts; c++) {
				unsigned to = parts == 2 && c == 1 ? 3 : c;

				if (kind == 1) {	/* 0 and 1 need no space between them */
					int d;

					do {
						d = next_char(&t);
						while (d == '#' || (d == '\n' && t.at < t.size && t.data[t.at] == '#'))
							while (d >= 0 && (d = next_char(&t)) != '\n')
								;
					} while (is_space(d));
					v[to] = d == '0';
					img->damaged |= d < 0;
				} else if (kind < 4) {
					v[to] = next_number(&t);
					img->damaged |= v[to] == UINT32_MAX;
				} else if (kind == 4) {
					v[to] = !(p[x / 8] >> (7 - x % 8) & 1);
				} else {
					const uint8_t *q = p + ((size_t)x * parts + c) * wide;

					v[to] = wide == 2 ? be16(q) : *q;
				}
				if (v[to] > max)
					v[to] = max;
			}
			if (parts < 3)
				v[1] = v[2] = v[0];
			for (unsigned c = 0; c < 4; c++) {
				size_t i = ((size_t)y * w + x) * 4 + c;

				if (deep)
					((uint16_t *)img->px)[i] = ((uint64_t)v[c] * 65535 + max / 2) / max;
				else
					img->px[i] = (v[c] * 255 + max / 2) / max;
			}
		}
	}
	return true;
}

/* --- QOI --- */

bool qoi_read(const struct input *in, struct image *img, struct movie *movie)
{
	uint8_t seen[64][4] = { 0 }, now[4] = { 0, 0, 0, 255 };
	const uint8_t *p = in->data + 14, *end = in->data + in->size;
	unsigned run = 0;

	(void)movie;
	if (in->size < 15 || memcmp(in->data, "qoif", 4))
		return false;
	image_new(img, be32(in->data + 4), be32(in->data + 8), 8);
	img->opaque = in->data[12] == 3;
	img->lossless = true;
	for (size_t i = 0; i < img->size; i += 4) {
		if (run) {
			run--;
		} else if (p >= end) {
			img->damaged = true;
			break;
		} else {
			unsigned b = *p++;

			if (b >= 0xfe) {
				if (end - p < (b == 0xff ? 4 : 3)) {
					img->damaged = true;
					break;
				}
				memcpy(now, p, b == 0xff ? 4 : 3);
				p += b == 0xff ? 4 : 3;
			} else if (b >> 6 == 0) {
				memcpy(now, seen[b], 4);
			} else if (b >> 6 == 1) {
				now[0] += (b >> 4 & 3) - 2;
				now[1] += (b >> 2 & 3) - 2;
				now[2] += (b & 3) - 2;
			} else if (b >> 6 == 2) {
				unsigned green = (b & 63) - 32, more = p < end ? *p++ : 0;

				now[0] += green - 8 + (more >> 4);
				now[1] += green;
				now[2] += green - 8 + (more & 15);
			} else {
				run = b & 63;
			}
			memcpy(seen[(now[0] * 3 + now[1] * 5 + now[2] * 7 + now[3] * 11) % 64], now, 4);
		}
		memcpy(img->px + i, now, 4);
		if (img->opaque)
			img->px[i + 3] = 255;
	}
	return true;
}

/* --- farbfeld --- */

bool farbfeld_read(const struct input *in, struct image *img, struct movie *movie)
{
	const uint8_t *p = in->data + 16;
	size_t n;

	(void)movie;
	if (in->size < 17 || memcmp(in->data, "farbfeld", 8))
		return false;
	image_new(img, be32(in->data + 8), be32(in->data + 12), in->save ? 16 : 8);
	img->lossless = true;
	n = (size_t)img->w * img->h * 4;
	if (n > (in->size - 16) / 2) {
		n = (in->size - 16) / 2;
		img->damaged = true;
	}
	for (size_t i = 0; i < n; i++, p += 2) {
		if (in->save)
			((uint16_t *)img->px)[i] = be16(p);
		else
			img->px[i] = (be16(p) * 255 + 32895) >> 16;
	}
	return true;
}

/* --- TGA --- */

static void tga_color(const uint8_t *p, unsigned bits, bool alpha, uint8_t *to)
{
	unsigned v;

	switch (bits) {
	case 8:
		set(to, p[0], p[0], p[0], 255);
		break;
	case 15:
	case 16:
		v = le16(p);
		set(to, (v >> 10 & 31) * 255 / 31, (v >> 5 & 31) * 255 / 31, (v & 31) * 255 / 31, 255);
		break;
	default:
		set(to, p[2], p[1], p[0], bits == 32 && alpha ? p[3] : 255);
	}
}

bool tga_read(const struct input *in, struct image *img, struct movie *movie)
{
	const uint8_t *p = in->data, *colors, *pixel = NULL;
	unsigned kind, bits, step, first, count, color_bits, color_step, run = 0;
	uint32_t w, h;
	size_t at;
	bool alpha, packed = false;

	(void)movie;
	if (in->size < 19 || strcmp(in->ext, "tga") || p[1] > 1)
		return false;
	kind = p[2] & 7;
	bits = p[16];
	w = le16(p + 12);
	h = le16(p + 14);
	first = le16(p + 3);
	count = p[1] ? le16(p + 5) : 0;
	color_bits = p[7];
	color_step = (color_bits + 7) / 8;
	alpha = p[17] & 15;
	if (p[2] & ~11 || kind < 1 || kind > 3 || !w || !h ||
	    (bits != 8 && bits != 15 && bits != 16 && bits != 24 && bits != 32) ||
	    (kind == 1 && (bits != 8 || !count || color_step < 2 || color_step > 4)) || (kind == 3 && bits != 8))
		return false;
	at = 18 + p[0];
	colors = p + at;
	at += (size_t)count * color_step;
	if (at >= in->size)
		fail(FAIL_BROKEN, "the file ends too early");
	step = (bits + 7) / 8;

	image_new(img, w, h, 8);
	img->opaque = kind == 1 ? color_bits != 32 : bits != 32 || !alpha;
	img->gray = kind == 3;
	img->lossless = true;
	for (size_t i = 0; i < (size_t)w * h; i++) {
		uint32_t x = i % w, y = i / w;
		uint8_t *to;

		if (p[2] & 8 && !run) {		/* a count, then one pixel or as many */
			if (at >= in->size)
				goto early;
			packed = p[at] & 128;
			run = (p[at++] & 127) + 1;
			pixel = NULL;
		}
		if (!pixel || !packed) {
			if (step > in->size - at)
				goto early;
			pixel = p + at;
			at += step;
		}
		if (run)
			run--;
		to = img->px + ((size_t)(p[17] & 32 ? y : h - 1 - y) * w + (p[17] & 16 ? w - 1 - x : x)) * 4;
		if (kind == 1) {
			unsigned c = *pixel - first;

			if (c < count)
				tga_color(colors + (size_t)c * color_step, color_bits, true, to);
		} else {
			tga_color(pixel, bits, alpha, to);
		}
	}
	return true;
early:
	img->damaged = true;
	return true;
}

/* --- Krita and OpenRaster: a ZIP with the finished picture as PNG in it --- */

bool zip_read(const struct input *in, struct image *img, struct movie *movie)
{
	static const char name[] = "mergedimage.png";
	const uint8_t *p = in->data;
	size_t end, at, start;
	unsigned count;

	(void)movie;
	if (in->size < 22 || memcmp(p, "PK\3\4", 4))
		return false;
	/* the list of files is at the end */
	for (end = in->size - 22; memcmp(p + end, "PK\5\6", 4); end--)
		if (!end || in->size - end > 22 + 65535)
			fail(FAIL_BROKEN, "the file ends too early");
	count = le16(p + end + 10);
	at = le32(p + end + 16);
	for (; count--; at += 46 + le16(p + at + 28) + le16(p + at + 30) + le16(p + at + 32)) {
		uint32_t packed, size;
		uint8_t *data;
		z_stream z = { 0 };

		if (at > end || end - at < 46 || memcmp(p + at, "PK\1\2", 4))
			break;
		if (le16(p + at + 28) != sizeof(name) - 1 || end - at < 46 + sizeof(name) - 1 ||
		    memcmp(p + at + 46, name, sizeof(name) - 1))
			continue;
		packed = le32(p + at + 20);
		size = le32(p + at + 24);
		start = le32(p + at + 42);
		if (start > in->size - 30)
			break;
		start += 30 + le16(p + start + 26) + le16(p + start + 28);
		if (start > in->size || packed > in->size - start)
			break;
		if (!le16(p + at + 10)) {	/* not packed */
			png_read_one(p + start, packed, in->save, img);
			return true;
		}
		data = mem(size, 1);
		z.next_in = (uint8_t *)p + start;
		z.avail_in = packed;
		z.next_out = data;
		z.avail_out = size;
		if (inflateInit2(&z, -15) != Z_OK)
			break;
		inflate(&z, Z_FINISH);
		inflateEnd(&z);
		png_read_one(data, z.total_out, in->save, img);
		return true;
	}
	fail(FAIL_UNKNOWN, "no picture inside");
}
