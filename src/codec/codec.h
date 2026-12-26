/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAINVIEW_CODEC_H
#define PLAINVIEW_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../proto.h"
#include "../turn.h"

struct blob {
	const uint8_t *data;
	size_t size;
};

/* The file, and what we want from it. */
struct input {
	const uint8_t *data;
	size_t size;
	char ext[16];		/* lower case; only a hint */
	uint32_t fit_w, fit_h;	/* pixels enough for this box; 0: all of them */
	bool save;		/* keep 16 bits */
};

struct image {
	uint32_t w, h;
	unsigned depth;		/* 8 or 16 bits for each of R, G, B, A */
	unsigned bits;		/* that many of them mean something */
	uint8_t *px;		/* rows without gaps; alpha not multiplied in */
	size_t size;
	int fd;			/* the memfd behind px */
	bool native;		/* px is cairo's ARGB32 by now */

	bool opaque, gray;
	struct blob icc, exif;
	struct turn turn;	/* makes it upright */
	bool upright;		/* the library has done that; don't look in the exif */
	uint32_t full_w, full_h; /* bigger than w, h if read at a smaller size */

	bool lossless;		/* the file kept every pixel exact */
	bool more, damaged, other;	/* see enum reply_flags */
	unsigned primaries, transfer;	/* no profile, but these numbers of ITU-T H.273; 0: none */
	struct {		/* TIFF: its own few details */
		unsigned tag;
		const char *text;
	} notes[8];
};

/* More frames, for animations. Gives false when there is no next one. */
struct movie {
	bool (*next)(void *state, struct image *img);
	void (*rewind)(void *state);
	void *state;
	int delay;		/* of the frame that came last, in ms */
};

/* A growing file in memory. */
struct output {
	uint8_t *data;
	size_t size, room;
};

/* main.c: nothing to clean up after an error, the whole process goes away */
_Noreturn void fail(enum reason reason, const char *format, ...)
	__attribute__((format(printf, 2, 3)));

/* image.c */
extern uint64_t memory_limit;	/* bytes for one image */
void *mem(size_t count, size_t size);	/* zeroed, never NULL */
void mem_reset(void);			/* forget everything; for the fuzzer */
void image_new(struct image *img, uint32_t w, uint32_t h, unsigned depth);
void image_unmap(struct image *img);
void image_free(struct image *img);
void image_to_8_bits(struct image *img);
void image_to_native(struct image *img);
void image_from_native(struct image *img);
void image_shrink(struct image *img, uint32_t fit_w, uint32_t fit_h);
void image_edit(struct image *img, struct edit edit);
bool image_is_gray(const struct image *img);
size_t image_row(const struct image *img, uint32_t y, bool gray, uint8_t *to);
void output_add(struct output *out, const void *data, size_t size);

/* color.c */
void color_to_srgb(struct image *img);
bool color_fits(struct blob icc, bool gray);
struct blob color_profile(const double points[8]);

/* exif.c */
unsigned exif_orientation(struct blob exif);
struct blob exif_for_copy(struct blob exif, uint32_t w, uint32_t h);
struct blob exif_strip_header(struct blob exif);

/* box.c */
enum box {
	BOX_PIXELS,		/* no files at all */
	BOX_FONTS,		/* read fonts */
	BOX_PROGRAM,		/* read and run what is installed, and one image */
};
void box_early(void);
void box_lock(enum box kind);

/* readers: false = not this format; they fail() if it is, but broken */
typedef bool reader(const struct input *in, struct image *img, struct movie *movie);
reader jpeg_read, png_read, gif_read, webp_read, avif_read, heif_read, jxl_read, tiff_read;
reader bmp_read, ico_read, pnm_read, qoi_read, farbfeld_read, tga_read, zip_read;
void png_read_one(const uint8_t *data, size_t size, bool deep, struct image *img);
void heif_prepare(const struct input *in, const char *format);

/* svg.c */
bool svg_open(const struct input *in, double *w, double *h);
void svg_draw(struct image *img, const struct ask *ask);

/* magick.c */
void magick_read(const struct input *in, struct image *img);

/* writers: false = can't write this here */
typedef bool writer(struct image *img, struct output *out);
writer jpeg_write, png_write, webp_write, avif_write, heif_write, jxl_write, tiff_write, bmp_write;
void png_write_fast(struct image *img, struct output *out);
bool jpeg_edit(const struct input *in, struct edit edit, struct output *out);

/* little helpers for the readers */
static inline uint32_t le16(const uint8_t *p)
{
	return p[0] | p[1] << 8;
}

static inline uint32_t le32(const uint8_t *p)
{
	return le16(p) | (uint32_t)le16(p + 2) << 16;
}

static inline uint32_t be16(const uint8_t *p)
{
	return p[0] << 8 | p[1];
}

static inline uint32_t be32(const uint8_t *p)
{
	return (uint32_t)be16(p) << 16 | be16(p + 2);
}

#endif
