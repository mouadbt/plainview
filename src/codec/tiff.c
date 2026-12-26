// SPDX-License-Identifier: GPL-3.0-or-later
#include "codec.h"

#ifdef HAVE_TIFF

#include <stdio.h>
#include <string.h>
#include <tiffio.h>

static const unsigned note_tags[] = {
	TIFFTAG_IMAGEDESCRIPTION, TIFFTAG_MAKE, TIFFTAG_MODEL, TIFFTAG_SOFTWARE,
	TIFFTAG_DATETIME, TIFFTAG_ARTIST, TIFFTAG_COPYRIGHT,
};

/* the file is in memory, for reading and for writing */
struct file {
	const uint8_t *data;
	size_t size;
	struct output *out;
	uint64_t at;
};

static tmsize_t file_read(thandle_t handle, void *to, tmsize_t n)
{
	struct file *f = handle;
	const uint8_t *data = f->out ? f->out->data : f->data;
	size_t size = f->out ? f->out->size : f->size;

	if (n < 0 || f->at >= size)
		return 0;
	if ((uint64_t)n > size - f->at)
		n = size - f->at;
	memcpy(to, data + f->at, n);
	f->at += n;
	return n;
}

static tmsize_t file_write(thandle_t handle, void *from, tmsize_t n)
{
	static const uint8_t zeros[4096];
	struct file *f = handle;
	size_t over;

	if (!f->out || n < 0)
		return -1;
	while (f->out->size < f->at)
		output_add(f->out, zeros, f->at - f->out->size < sizeof(zeros) ?
			   f->at - f->out->size : sizeof(zeros));
	over = f->out->size - f->at < (size_t)n ? f->out->size - f->at : (size_t)n;
	if (over)
		memcpy(f->out->data + f->at, from, over);
	output_add(f->out, (const uint8_t *)from + over, n - over);
	f->at += n;
	return n;
}

static toff_t file_size(thandle_t handle)
{
	struct file *f = handle;

	return f->out ? f->out->size : f->size;
}

static toff_t file_seek(thandle_t handle, toff_t to, int from)
{
	struct file *f = handle;

	f->at = from == SEEK_SET ? to : from == SEEK_CUR ? f->at + to : file_size(handle) + to;
	return f->at;
}

static int file_close(thandle_t handle)
{
	(void)handle;
	return 0;
}

static bool trouble;	/* it goes on after most errors: remember that there was one */

static void on_error(const char *module, const char *format, va_list args)
{
	(void)module, (void)format, (void)args;
	trouble = true;
}

static TIFF *open_file(struct file *f, const char *mode)
{
	TIFFSetErrorHandler(on_error);
	TIFFSetWarningHandler(NULL);
	return TIFFClientOpen("image", mode, f, file_read, file_write, file_seek, file_close,
			      file_size, NULL, NULL);
}

struct layout {
	uint32_t w, h, step_x, step_y;	/* step: of a tile, or a row */
	unsigned colors, samples, bits;
	bool tiled, planes;		/* planes: first all red, then all green ... */
	bool white_is_0, multiplied;	/* multiplied: the alpha is in the colors */
	bool deep, exact;		/* read_deep() can read it; one of the two loses nothing */
};

static bool find_layout(TIFF *t, struct layout *l)
{
	uint16_t bits, samples, planes, kind = 0xffff, sample = SAMPLEFORMAT_UINT, extras = 0, *extra;
	uint64_t block;

	*l = (struct layout){ 0 };
	if (!TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &l->w) || !TIFFGetField(t, TIFFTAG_IMAGELENGTH, &l->h))
		return false;
	TIFFGetFieldDefaulted(t, TIFFTAG_BITSPERSAMPLE, &bits);
	TIFFGetFieldDefaulted(t, TIFFTAG_SAMPLESPERPIXEL, &samples);
	TIFFGetFieldDefaulted(t, TIFFTAG_PLANARCONFIG, &planes);
	TIFFGetFieldDefaulted(t, TIFFTAG_SAMPLEFORMAT, &sample);
	TIFFGetFieldDefaulted(t, TIFFTAG_EXTRASAMPLES, &extras, &extra);
	TIFFGetField(t, TIFFTAG_PHOTOMETRIC, &kind);
	l->bits = bits;
	l->samples = samples;
	l->planes = planes == PLANARCONFIG_SEPARATE;
	l->colors = kind == PHOTOMETRIC_RGB ? 3 : 1;
	l->white_is_0 = kind == PHOTOMETRIC_MINISWHITE;
	l->multiplied = extras && extra[0] == EXTRASAMPLE_ASSOCALPHA;

	/* anything that is neither a color we can keep nor alpha would be lost */
	l->exact = (sample == SAMPLEFORMAT_UINT || sample == SAMPLEFORMAT_VOID) &&
		   (!extras || (extras == 1 && extra[0] != EXTRASAMPLE_UNSPECIFIED)) &&
		   (((kind == PHOTOMETRIC_RGB || kind == PHOTOMETRIC_MINISBLACK ||
		      kind == PHOTOMETRIC_MINISWHITE) && samples == l->colors + extras) ||
		    ((kind == PHOTOMETRIC_PALETTE || kind == PHOTOMETRIC_YCBCR) && !extras));
	if (!l->exact || bits <= 8)
		return true;

	l->tiled = TIFFIsTiled(t);
	l->step_x = l->w;
	l->step_y = 1;
	if (l->tiled) {
		TIFFGetField(t, TIFFTAG_TILEWIDTH, &l->step_x);
		TIFFGetField(t, TIFFTAG_TILELENGTH, &l->step_y);
	}
	block = l->tiled ? TIFFTileSize(t) : TIFFScanlineSize(t);
	l->deep = bits == 16 && kind != PHOTOMETRIC_PALETTE && kind != PHOTOMETRIC_YCBCR &&
		  l->step_x && l->step_y && l->step_x <= 1 << 24 && l->step_y <= 1 << 24 &&
		  block == (uint64_t)l->step_x * l->step_y * (l->planes ? 1 : samples) * 2;
	l->exact = l->deep;
	return true;
}

/* All 16 bits; the library only gives us 8 the easy way. */
static void read_deep(TIFF *t, const struct layout *l, struct image *img)
{
	const unsigned per = l->planes ? 1 : l->samples, planes = l->planes ? l->samples : 1;
	const size_t values = (size_t)l->step_x * l->step_y * per;
	uint16_t *block = mem(values, 2), *px;

	image_new(img, l->w, l->h, 16);
	img->gray = l->colors == 1;
	img->opaque = l->samples == l->colors;
	px = (uint16_t *)img->px;
	for (unsigned plane = 0; plane < planes; plane++)
	for (uint32_t y = 0; y < l->h; y += l->step_y)
	for (uint32_t x = 0; x < l->w; x += l->step_x) {
		const uint32_t w = l->w - x < l->step_x ? l->w - x : l->step_x;
		const uint32_t h = l->h - y < l->step_y ? l->h - y : l->step_y;

		if ((l->tiled ? TIFFReadTile(t, block, x, y, 0, plane) :
				TIFFReadScanline(t, block, y, plane)) < 0) {
			img->damaged = true;
			memset(block, 0, values * 2);
		}
		for (uint32_t j = 0; j < h; j++) {
			const uint16_t *from = block + (size_t)j * l->step_x * per;
			uint16_t *to = px + ((size_t)(y + j) * l->w + x) * 4;

			for (uint32_t i = 0; i < w; i++, from += per, to += 4)
				for (unsigned s = 0; s < per; s++) {
					if (plane + s >= l->colors)
						to[3] = from[s];
					else if (l->colors == 3)
						to[plane + s] = from[s];
					else
						to[0] = to[1] = to[2] = l->white_is_0 ? 65535 - from[s] : from[s];
				}
		}
	}
	for (size_t i = 0; i < (size_t)l->w * l->h; i++, px += 4) {
		if (img->opaque)
			px[3] = 65535;
		for (int c = 0; c < 3 && l->multiplied; c++)
			px[c] = !px[3] ? 0 : px[c] >= px[3] ? 65535 : (px[c] * 65535u + px[3] / 2) / px[3];
	}
}

static void read_easy(TIFF *t, struct image *img, uint32_t w, uint32_t h)
{
	TIFFRGBAImage easy;
	char text[1024];
	uint32_t *px;

	if (!TIFFRGBAImageOK(t, text) || !TIFFRGBAImageBegin(&easy, t, 0, text))
		fail(FAIL_BROKEN, "%s", text);
	easy.req_orientation = easy.orientation;	/* leave the rows where they are */
	image_new(img, w, h, 8);
	px = (uint32_t *)img->px;
	trouble = false;
	img->opaque = !easy.alpha;
	img->gray = easy.photometric == PHOTOMETRIC_MINISBLACK || easy.photometric == PHOTOMETRIC_MINISWHITE;
	img->damaged = !TIFFRGBAImageGet(&easy, px, w, h) || trouble;
	TIFFRGBAImageEnd(&easy);
	for (size_t i = 0; i < (size_t)w * h; i++) {	/* alpha is multiplied in: undo it */
		uint32_t v = px[i], a = TIFFGetA(v);
		uint8_t *p = img->px + 4 * i, c[3] = { TIFFGetR(v), TIFFGetG(v), TIFFGetB(v) };

		for (int j = 0; j < 3; j++)
			p[j] = a == 255 || img->opaque ? c[j] : !a ? 0 : c[j] >= a ? 255 : (c[j] * 255 + a / 2) / a;
		p[3] = img->opaque ? 255 : a;
	}
}

bool tiff_read(const struct input *in, struct image *img, struct movie *movie)
{
	struct file file = { .data = in->data, .size = in->size };
	struct layout layout;
	uint16_t orientation, count;
	uint32_t size;
	uint64_t *further;
	void *data;
	char *text;
	TIFF *t;

	(void)movie;
	if (in->size < 8 || (memcmp(in->data, "II*\0", 4) && memcmp(in->data, "MM\0*", 4) &&
			     memcmp(in->data, "II+\0", 4) && memcmp(in->data, "MM\0+", 4)))
		return false;
	t = open_file(&file, "rm");
	if (!t || !find_layout(t, &layout))
		fail(FAIL_UNKNOWN, "not a TIFF we can read");	/* many raw photos look like one */
	if (in->save && layout.deep)
		read_deep(t, &layout, img);
	else
		read_easy(t, img, layout.w, layout.h);

	TIFFGetFieldDefaulted(t, TIFFTAG_ORIENTATION, &orientation);
	img->turn = turn_from_exif(orientation);
	img->upright = true;
	img->lossless = true;
	if (TIFFGetField(t, TIFFTAG_ICCPROFILE, &size, &data) && size) {
		uint8_t *copy = mem(size, 1);

		memcpy(copy, data, size);
		img->icc = (struct blob){ copy, size };
	}
	for (size_t i = 0; in->save && i < sizeof(note_tags) / sizeof(*note_tags); i++)
		if (TIFFGetField(t, note_tags[i], &text) && text) {
			char *copy = mem(strlen(text) + 1, 1);

			strcpy(copy, text);
			img->notes[i].tag = note_tags[i];
			img->notes[i].text = copy;
		}
	img->more = !layout.exact || !TIFFLastDirectory(t) ||
		    (TIFFGetField(t, TIFFTAG_SUBIFD, &count, &further) && count);
	TIFFClose(t);
	return true;
}

bool tiff_write(struct image *img, struct output *out)
{
	struct file file = { .out = out };
	bool gray = image_is_gray(img);
	unsigned samples = (gray ? 1 : 3) + !img->opaque;
	uint16_t alpha = EXTRASAMPLE_UNASSALPHA;
	uint8_t *line = mem(img->w, 8);
	TIFF *t = open_file(&file, "wm");

	if (!t)
		return false;
	TIFFSetField(t, TIFFTAG_IMAGEWIDTH, img->w);
	TIFFSetField(t, TIFFTAG_IMAGELENGTH, img->h);
	TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, img->depth);
	TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, samples);
	if (!img->opaque)
		TIFFSetField(t, TIFFTAG_EXTRASAMPLES, 1, &alpha);
	TIFFSetField(t, TIFFTAG_PHOTOMETRIC, gray ? PHOTOMETRIC_MINISBLACK : PHOTOMETRIC_RGB);
	TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
	TIFFSetField(t, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
	TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_LZW);
	TIFFSetField(t, TIFFTAG_PREDICTOR, PREDICTOR_HORIZONTAL);
	TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(t, 0));
	if (img->icc.size)
		TIFFSetField(t, TIFFTAG_ICCPROFILE, (uint32_t)img->icc.size, img->icc.data);
	for (size_t i = 0; i < sizeof(img->notes) / sizeof(*img->notes); i++)
		if (img->notes[i].text)
			TIFFSetField(t, img->notes[i].tag, img->notes[i].text);
	for (uint32_t y = 0; y < img->h; y++) {
		image_row(img, y, gray, line);
		if (TIFFWriteScanline(t, line, y, 0) < 0)
			fail(FAIL_BROKEN, "can't be saved as TIFF");
	}
	TIFFClose(t);
	return true;
}

#else

bool tiff_read(const struct input *in, struct image *img, struct movie *movie)
{
	(void)in, (void)img, (void)movie;
	return false;
}

bool tiff_write(struct image *img, struct output *out)
{
	(void)img, (void)out;
	return false;
}

#endif
