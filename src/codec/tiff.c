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

static TIFF *open_file(struct file *f, const char *mode)
{
	TIFFSetErrorHandler(NULL);
	TIFFSetWarningHandler(NULL);
	return TIFFClientOpen("image", mode, f, file_read, file_write, file_seek, file_close,
			      file_size, NULL, NULL);
}

/* 16 bits, in the simple layouts that cameras and scanners write */
static bool read_deep(TIFF *t, struct image *img, uint32_t w, uint32_t h)
{
	uint16_t bits, samples, layout, kind = 0, sample = SAMPLEFORMAT_UINT, count = 0, *extra;
	uint16_t *line;

	TIFFGetFieldDefaulted(t, TIFFTAG_BITSPERSAMPLE, &bits);
	TIFFGetFieldDefaulted(t, TIFFTAG_SAMPLESPERPIXEL, &samples);
	TIFFGetFieldDefaulted(t, TIFFTAG_PLANARCONFIG, &layout);
	TIFFGetFieldDefaulted(t, TIFFTAG_SAMPLEFORMAT, &sample);
	TIFFGetField(t, TIFFTAG_PHOTOMETRIC, &kind);
	TIFFGetFieldDefaulted(t, TIFFTAG_EXTRASAMPLES, &count, &extra);
	if (bits != 16 || layout != PLANARCONFIG_CONTIG || sample != SAMPLEFORMAT_UINT || TIFFIsTiled(t) ||
	    !((kind == PHOTOMETRIC_MINISBLACK && samples == 1) ||
	      (kind == PHOTOMETRIC_RGB && (samples == 3 || (samples == 4 && count == 1 &&
						 extra[0] == EXTRASAMPLE_UNASSALPHA)))) ||
	    (uint64_t)TIFFScanlineSize(t) != (uint64_t)w * samples * 2)
		return false;

	image_new(img, w, h, 16);
	img->gray = samples == 1;
	img->opaque = samples < 4;
	line = mem(w, 2 * samples);
	for (uint32_t y = 0; y < h; y++) {
		uint16_t *to = (uint16_t *)img->px + (size_t)y * w * 4;

		if (TIFFReadScanline(t, line, y, 0) < 0) {
			img->damaged = true;
			break;
		}
		for (uint32_t x = 0; x < w; x++, to += 4) {
			const uint16_t *from = line + (size_t)x * samples;

			to[0] = from[0];
			to[1] = from[samples == 1 ? 0 : 1];
			to[2] = from[samples == 1 ? 0 : 2];
			to[3] = samples == 4 ? from[3] : 0xffff;
		}
	}
	return true;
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
	img->opaque = !easy.alpha;
	img->gray = easy.photometric == PHOTOMETRIC_MINISBLACK || easy.photometric == PHOTOMETRIC_MINISWHITE;
	if (!TIFFRGBAImageGet(&easy, px, w, h))
		img->damaged = true;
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
	uint16_t orientation;
	uint32_t w = 0, h = 0, size;
	void *data;
	char *text;
	TIFF *t;

	(void)movie;
	if (in->size < 8 || (memcmp(in->data, "II*\0", 4) && memcmp(in->data, "MM\0*", 4) &&
			     memcmp(in->data, "II+\0", 4) && memcmp(in->data, "MM\0+", 4)))
		return false;
	t = open_file(&file, "rm");
	if (!t || !TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &w) || !TIFFGetField(t, TIFFTAG_IMAGELENGTH, &h))
		fail(FAIL_UNKNOWN, "not a TIFF we can read");	/* many raw photos look like one */
	if (!in->save || !read_deep(t, img, w, h))
		read_easy(t, img, w, h);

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
	img->more = !TIFFLastDirectory(t);
	TIFFClose(t);
	return true;
}

bool tiff_write(struct image *img, struct output *out)
{
	struct file file = { .out = out };
	bool gray = image_is_gray(img) && !img->icc.size;
	unsigned colors = gray ? 1 : 3, samples = colors + !img->opaque, part = img->depth / 8;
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
		const uint8_t *p = img->px + (size_t)y * (img->size / img->h);
		uint8_t *q = line;

		for (uint32_t x = 0; x < img->w; x++, p += 4 * part) {
			memcpy(q, p, colors * part);
			q += colors * part;
			if (!img->opaque) {
				memcpy(q, p + 3 * part, part);
				q += part;
			}
		}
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
