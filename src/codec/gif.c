// SPDX-License-Identifier: GPL-3.0-or-later
#include <string.h>

#include "codec.h"

struct gif {
	struct input in;
	size_t start, at;		/* the first block; the next one */
	uint32_t w, h;
	const uint8_t *colors;		/* for all frames, or NULL */
	unsigned color_count;
	uint8_t *canvas, *before;	/* RGBA */
	uint8_t *indexes;
	size_t index_count;
	struct rect old;
	unsigned dispose;		/* how to take the last frame away */
	struct movie *movie;
};

static unsigned byte(const struct gif *g, size_t at)
{
	return at < g->in.size ? g->in.data[at] : 0;
}

/* Data comes in pieces of up to 255 bytes; an empty one ends it. */
static size_t skip_pieces(const struct gif *g, size_t at)
{
	while (byte(g, at))
		at += 1 + byte(g, at);
	return at + 1;
}

struct bits {
	const struct gif *g;
	size_t at;
	unsigned piece, count;	/* bytes left in the piece, bits in `value` */
	uint32_t value;
};

static int next_code(struct bits *b, unsigned size)
{
	int code;

	while (b->count < size) {
		if (!b->piece) {
			b->piece = byte(b->g, b->at++);
			if (!b->piece || b->at >= b->g->in.size)
				return -1;
		}
		b->value |= byte(b->g, b->at++) << b->count;
		b->count += 8;
		b->piece--;
	}
	code = b->value & ((1u << size) - 1);
	b->value >>= size;
	b->count -= size;
	return code;
}

/* LZW: codes stand for strings, each is an older string and one more byte. */
static void unpack(const struct gif *g, size_t at, uint8_t *to, size_t n)
{
	uint16_t prefix[4096];
	uint8_t suffix[4096], stack[4096];
	unsigned root = byte(g, at), clear, size, next, first = 0, depth;
	struct bits b = { .g = g, .at = at + 1 };
	int code, old = -1;
	size_t done = 0;

	if (root < 1 || root > 8)
		return;
	clear = 1u << root;
	size = root + 1;
	next = clear + 2;
	for (unsigned i = 0; i < clear; i++)
		suffix[i] = i;
	while (done < n && (code = next_code(&b, size)) >= 0) {
		unsigned c = code;

		if (c == clear) {
			size = root + 1;
			next = clear + 2;
			old = -1;
			continue;
		}
		if (c == clear + 1 || c > next || (old < 0 && c >= clear))
			return;
		depth = 0;
		if (c == next) {	/* the string we are about to make */
			if (old < 0)
				return;
			stack[depth++] = first;
			c = old;
		}
		while (c >= clear + 2 && depth < sizeof(stack) - 1) {
			stack[depth++] = suffix[c];
			c = prefix[c];
		}
		if (c >= clear)
			return;
		first = suffix[c];
		stack[depth++] = first;
		while (depth && done < n)
			to[done++] = stack[--depth];
		if (old >= 0 && next < 4096) {
			prefix[next] = old;
			suffix[next++] = first;
			if (next == 1u << size && size < 12)
				size++;
		}
		old = code;
	}
}

static bool gif_next(void *state, struct image *img)
{
	struct gif *g = state;
	unsigned dispose = 0, delay = 0;
	int clear_index = -1;
	size_t row = (size_t)g->w * 4;

	for (;;) {
		unsigned kind = byte(g, g->at++);

		if (kind == '!') {
			if (byte(g, g->at) == 0xf9 && byte(g, g->at + 1) >= 4) {
				unsigned flags = byte(g, g->at + 2);

				dispose = flags >> 2 & 7;
				delay = (byte(g, g->at + 3) | byte(g, g->at + 4) << 8) * 10;
				clear_index = flags & 1 ? (int)byte(g, g->at + 5) : -1;
			}
			g->at = skip_pieces(g, g->at + 1);
		} else if (kind == ',') {
			break;
		} else {
			return false;	/* the end */
		}
	}

	{
		const uint8_t *p = g->in.data + g->at, *colors = g->colors;
		unsigned count = g->color_count, flags;
		struct rect r;

		if (g->at + 10 > g->in.size)
			return false;
		r = (struct rect){ le16(p), le16(p + 2), le16(p + 4), le16(p + 6) };
		flags = p[8];
		g->at += 9;
		if (flags & 0x80) {
			count = 2u << (flags & 7);
			colors = g->in.data + g->at;
			g->at += 3 * count;
		}
		if (g->at >= g->in.size || (uint64_t)r.w * r.h > memory_limit / 4)
			return false;
		if ((size_t)r.w * r.h > g->index_count) {	/* bigger than the image */
			g->index_count = (size_t)r.w * r.h;
			g->indexes = mem(g->index_count, 1);
		}
		memset(g->indexes, clear_index >= 0 ? clear_index : 0, (size_t)r.w * r.h);
		unpack(g, g->at, g->indexes, (size_t)r.w * r.h);
		g->at = skip_pieces(g, g->at + 1);

		if (g->dispose == 2) {
			for (uint32_t y = g->old.y; y < g->old.y + g->old.h; y++)
				memset(g->canvas + y * row + (size_t)g->old.x * 4, 0, (size_t)g->old.w * 4);
		} else if (g->dispose == 3) {
			memcpy(g->canvas, g->before, row * g->h);
		}
		if (dispose == 3)
			memcpy(g->before, g->canvas, row * g->h);

		for (uint32_t i = 0, pass = 0, y = 0; i < r.h; i++) {
			static const uint8_t first[] = { 0, 4, 2, 1 }, step[] = { 8, 8, 4, 2 };
			const uint8_t *from = g->indexes + (size_t)i * r.w;
			uint8_t *to = g->canvas + ((size_t)(r.y + y) * g->w + r.x) * 4;

			for (uint32_t x = 0; x < r.w && r.y + y < g->h && r.x + x < g->w; x++, to += 4) {
				unsigned c = from[x];

				if ((int)c == clear_index)
					continue;
				if (colors && c < count)
					memcpy(to, colors + 3 * c, 3);
				else
					memset(to, 0, 3);
				to[3] = 255;
			}
			if (!(flags & 0x40)) {
				y++;
				continue;
			}
			y += step[pass];	/* every 8th row first, then between them */
			while (y >= r.h && pass < 3)
				y = first[++pass];
		}
		/* only what is inside can be taken away again */
		if (r.x >= g->w || r.y >= g->h)
			r = (struct rect){ 0 };
		r.w = r.w < g->w - r.x ? r.w : g->w - r.x;
		r.h = r.h < g->h - r.y ? r.h : g->h - r.y;
		g->old = r;
		g->dispose = dispose;
	}

	image_new(img, g->w, g->h, 8);
	memcpy(img->px, g->canvas, row * g->h);
	g->movie->delay = delay <= 10 ? 100 : delay;	/* as browsers do */
	return true;
}

static void gif_rewind(void *state)
{
	struct gif *g = state;

	g->at = g->start;
	g->dispose = 0;
	memset(g->canvas, 0, (size_t)g->w * g->h * 4);
}

bool gif_read(const struct input *in, struct image *img, struct movie *movie)
{
	struct gif *g;
	unsigned frames = 0;
	uint64_t pixels;

	if (in->size < 13 || (memcmp(in->data, "GIF87a", 6) && memcmp(in->data, "GIF89a", 6)))
		return false;
	g = mem(1, sizeof(*g));
	g->in = *in;
	g->movie = movie;
	g->w = le16(in->data + 6);
	g->h = le16(in->data + 8);
	g->at = 13;
	if (in->data[10] & 0x80) {
		g->colors = in->data + 13;
		g->color_count = 2u << (in->data[10] & 7);
		g->at += 3 * g->color_count;
	}
	if (g->at >= in->size)
		fail(FAIL_BROKEN, "the file ends too early");
	g->start = g->at;

	/* one frame or more? */
	for (size_t at = g->start; at < in->size;) {
		unsigned kind = byte(g, at++);

		if (kind == '!') {
			at = skip_pieces(g, at + 1);
		} else if (kind == ',') {
			unsigned flags = byte(g, at + 8);

			if (!frames++ && (!g->w || !g->h)) {
				g->w = byte(g, at + 4) | byte(g, at + 5) << 8;
				g->h = byte(g, at + 6) | byte(g, at + 7) << 8;
			}
			at += 9 + (flags & 0x80 ? 3 * (2u << (flags & 7)) : 0);
			at = skip_pieces(g, at + 1);
		} else {
			break;
		}
	}
	pixels = (uint64_t)g->w * g->h;
	if (!frames || !pixels)
		fail(FAIL_BROKEN, "it has no pixels");
	if (pixels > memory_limit / 16)
		fail(FAIL_BROKEN, "too big for the memory of this computer");
	g->canvas = mem(pixels, 4);
	g->before = mem(pixels, 4);
	g->indexes = mem(pixels, 1);
	g->index_count = pixels;

	if (!gif_next(g, img))
		fail(FAIL_BROKEN, "the file ends too early");
	img->lossless = true;
	img->more = frames > 1;
	if (frames > 1 && !in->save)
		*movie = (struct movie){ gif_next, gif_rewind, g, movie->delay };
	return true;
}
