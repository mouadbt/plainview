// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>
#ifdef HAVE_TURBOJPEG
#include <turbojpeg.h>
#endif

#include "codec.h"

static void on_error(j_common_ptr info)
{
	char text[JMSG_LENGTH_MAX];

	info->err->format_message(info, text);
	fail(FAIL_BROKEN, "%s", text);
}

static void on_message(j_common_ptr info, int level)
{
	if (level < 0)	/* the data is damaged, but there is something to see */
		info->err->num_warnings++;
}

static bool is_jpeg(const struct input *in)
{
	return in->size > 3 && in->data[0] == 0xff && in->data[1] == 0xd8 && in->data[2] == 0xff;
}

/* Inverted, as all programs write it. */
static void cmyk_to_rgb(uint8_t *p, uint32_t n)
{
	for (; n; n--, p += 4) {
		unsigned k = p[3];

		for (int c = 0; c < 3; c++)
			p[c] = (p[c] * k + 127) / 255;
		p[3] = 255;
	}
}

static void open_jpeg(const struct input *in, struct jpeg_decompress_struct *d, struct jpeg_error_mgr *errors)
{
	d->err = jpeg_std_error(errors);
	errors->error_exit = on_error;
	errors->emit_message = on_message;
	jpeg_create_decompress(d);
	d->mem->max_memory_to_use = memory_limit;
	jpeg_mem_src(d, in->data, in->size);
	jpeg_save_markers(d, JPEG_APP0 + 1, 0xffff);
	jpeg_save_markers(d, JPEG_APP0 + 2, 0xffff);
	jpeg_read_header(d, TRUE);
}

static struct blob find_exif(const struct jpeg_decompress_struct *d)
{
	for (jpeg_saved_marker_ptr m = d->marker_list; m; m = m->next)
		if (m->marker == JPEG_APP0 + 1 && m->data_length > 6 && !memcmp(m->data, "Exif\0", 6)) {
			uint8_t *copy = mem(m->data_length, 1);

			memcpy(copy, m->data, m->data_length);
			return (struct blob){ copy + 6, m->data_length - 6 };
		}
	return (struct blob){ 0 };
}

/* Phones put a video, or a second picture for bright screens, behind the end. */
static bool more_behind(const struct jpeg_source_mgr *source)
{
	size_t n = source->bytes_in_buffer;

	while (n && !source->next_input_byte[n - 1])	/* only filled up */
		n--;
	return n > 4096;
}

bool jpeg_read(const struct input *in, struct image *img, struct movie *movie)
{
	struct jpeg_decompress_struct d;
	struct jpeg_error_mgr errors;
	uint8_t *icc = NULL;
	unsigned icc_size = 0;
	bool cmyk;

	(void)movie;
	if (!is_jpeg(in))
		return false;
	open_jpeg(in, &d, &errors);
	img->exif = find_exif(&d);
	if (jpeg_read_icc_profile(&d, &icc, &icc_size)) {
		uint8_t *copy = mem(icc_size, 1);

		memcpy(copy, icc, icc_size);
		img->icc = (struct blob){ copy, icc_size };
		free(icc);
	}

	cmyk = d.jpeg_color_space == JCS_CMYK || d.jpeg_color_space == JCS_YCCK;
	d.out_color_space = cmyk ? JCS_CMYK : JCS_EXT_RGBA;
	img->gray = d.jpeg_color_space == JCS_GRAYSCALE;
	img->opaque = true;
	img->full_w = d.image_width;
	img->full_h = d.image_height;

	/* it can be read at 1/2, 1/4, 1/8 of the size, which is a lot faster */
	if (in->fit_w && in->fit_h) {
		unsigned long side = d.image_width > d.image_height ? d.image_width : d.image_height;
		unsigned long wanted = in->fit_w > in->fit_h ? in->fit_w : in->fit_h;

		d.scale_denom = 8;
		for (d.scale_num = 1; d.scale_num < 8; d.scale_num *= 2)
			if (side * d.scale_num / 8 >= wanted)
				break;
	}
	jpeg_start_decompress(&d);
	image_new(img, d.output_width, d.output_height, 8);
	while (d.output_scanline < d.output_height) {
		JSAMPROW rows[4];
		uint32_t y = d.output_scanline;

		for (int i = 0; i < 4; i++)
			rows[i] = img->px + (size_t)(y + i < img->h ? y + i : img->h - 1) * img->w * 4;
		if (!jpeg_read_scanlines(&d, rows, img->h - y < 4 ? img->h - y : 4))
			break;
	}
	if (cmyk) {
		for (uint32_t y = 0; y < img->h; y++)
			cmyk_to_rgb(img->px + (size_t)y * img->w * 4, img->w);
		img->icc = (struct blob){ 0 };	/* it was about the inks */
	}
	jpeg_finish_decompress(&d);
	img->damaged = errors.num_warnings > 0;
	img->more = cmyk || more_behind(d.src);		/* cmyk: we can't write inks */
	jpeg_destroy_decompress(&d);
	return true;
}

bool jpeg_write(struct image *img, struct output *out)
{
	struct jpeg_compress_struct c;
	struct jpeg_error_mgr errors;
	bool gray = image_is_gray(img);
	unsigned long size = 0;
	uint8_t *data = NULL, *line;

	if (img->w > JPEG_MAX_DIMENSION || img->h > JPEG_MAX_DIMENSION)
		fail(FAIL_BROKEN, "too big for a JPEG");
	image_to_8_bits(img);
	line = mem(img->w, 4);
	c.err = jpeg_std_error(&errors);
	errors.error_exit = on_error;
	errors.emit_message = on_message;
	jpeg_create_compress(&c);
	jpeg_mem_dest(&c, &data, &size);
	c.image_width = img->w;
	c.image_height = img->h;
	c.input_components = gray ? 1 : 4;
	c.in_color_space = gray ? JCS_GRAYSCALE : JCS_EXT_RGBX;
	jpeg_set_defaults(&c);
	jpeg_set_quality(&c, 95, TRUE);
	c.optimize_coding = TRUE;
	c.comp_info[0].h_samp_factor = c.comp_info[0].v_samp_factor = 1;	/* all of the color */
	jpeg_start_compress(&c, TRUE);
	if (img->exif.size && img->exif.size + 6 <= 65533) {
		uint8_t *marker = mem(img->exif.size + 6, 1);

		memcpy(marker, "Exif\0", 6);
		memcpy(marker + 6, img->exif.data, img->exif.size);
		jpeg_write_marker(&c, JPEG_APP0 + 1, marker, img->exif.size + 6);
	}
	if (img->icc.size)
		jpeg_write_icc_profile(&c, img->icc.data, img->icc.size);
	while (c.next_scanline < c.image_height) {
		const uint8_t *p = img->px + (size_t)c.next_scanline * img->w * 4;
		JSAMPROW row = line;

		if (gray) {
			for (uint32_t x = 0; x < img->w; x++)
				line[x] = p[4 * x];
		} else if (img->opaque) {
			row = (JSAMPROW)p;
		} else {	/* see-through becomes white */
			for (uint32_t x = 0; x < img->w * 4; x++)
				line[x] = 255 - ((255 - p[x]) * p[x | 3] + 127) / 255;
		}
		jpeg_write_scanlines(&c, &row, 1);
	}
	jpeg_finish_compress(&c);
	jpeg_destroy_compress(&c);
	output_add(out, data, size);
	free(data);
	return true;
}

#ifdef HAVE_TURBOJPEG

/*
 * Go through the segments before the picture itself. Keeps what is about the
 * picture: tables, color profile, photo details. Leaves out texts, and previews
 * and links to further images, which don't fit an edited photo any more.
 */
static bool clean_segments(struct blob jpeg, uint32_t w, uint32_t h, struct output *out)
{
	const uint8_t *p = jpeg.data;
	size_t at = 2;

	output_add(out, p, 2);
	while (at + 4 <= jpeg.size && p[at] == 0xff) {
		unsigned marker = p[at + 1];
		size_t size = 2 + be16(p + at + 2);
		const uint8_t *body = p + at + 4;

		if (size < 4 || size > jpeg.size - at)
			return false;
		if (marker == 0xda) {	/* the picture */
			output_add(out, p + at, jpeg.size - at);
			return true;
		}
		if (marker == 0xe1 && size > 10 && !memcmp(body, "Exif\0", 6)) {
			struct blob exif = exif_for_copy((struct blob){ body + 6, size - 10 }, w, h);

			if (exif.size) {
				output_add(out, p + at, 10);
				output_add(out, exif.data, exif.size);
			}
		} else if (marker < 0xe0 || marker == 0xee ||
			   (marker == 0xe0 && size == 18 && !memcmp(body, "JFIF", 5)) ||
			   (marker == 0xe2 && size > 16 && !memcmp(body, "ICC_PROFILE", 12))) {
			output_add(out, p + at, size);
		}
		at += size;
	}
	return false;
}

/*
 * A JPEG is made of small squares. Turning it, and cropping between squares,
 * only moves them around: not one is compressed again. False if the edit
 * doesn't fit the squares; then it has to be done with the pixels.
 */
bool jpeg_edit(const struct input *in, struct edit edit, struct output *out)
{
	static const int ops[2][4] = {
		{ TJXOP_NONE, TJXOP_ROT90, TJXOP_ROT180, TJXOP_ROT270 },
		{ TJXOP_HFLIP, TJXOP_TRANSVERSE, TJXOP_VFLIP, TJXOP_TRANSPOSE },
	};
	tjtransform transform = { 0 };
	struct jpeg_decompress_struct d;
	struct jpeg_error_mgr errors;
	struct edit all = { 0 };
	struct rect crop;
	int w, h, kind, space, new_w, new_h, mcu_w, mcu_h;
	uint32_t want_w, want_h, sw, sh;
	unsigned char *data = NULL;
	unsigned long size = 0;
	bool done = false;
	tjhandle tj;

	if (!is_jpeg(in) || !(tj = tjInitTransform()))
		return false;
	open_jpeg(in, &d, &errors);
	all.turn = turn_from_exif(exif_orientation(find_exif(&d)));
	jpeg_destroy_decompress(&d);
	if (tjDecompressHeader3(tj, in->data, in->size, &w, &h, &kind, &space) ||
	    kind < 0 || kind >= TJ_NUMSAMP || space == TJCS_CMYK || space == TJCS_YCCK)
		goto out;

	if (edit.crop.w) {
		edit_size(&all, w, h, &sw, &sh);
		if (edit.crop.w > sw || edit.crop.h > sh ||
		    edit.crop.x > sw - edit.crop.w || edit.crop.y > sh - edit.crop.h)
			goto out;
		edit_crop(&all, w, h, edit.crop);
	}
	all.turn = turn_add(all.turn, edit.turn);
	edit_size(&all, w, h, &want_w, &want_h);

	transform.op = ops[all.turn.mirror][all.turn.quarter];
	transform.options = TJXOPT_PERFECT;
	if (all.crop.w && (all.crop.w != (uint32_t)w || all.crop.h != (uint32_t)h)) {
		crop = turn_rect(all.turn, w, h, all.crop);
		mcu_w = all.turn.quarter % 2 ? tjMCUHeight[kind] : tjMCUWidth[kind];
		mcu_h = all.turn.quarter % 2 ? tjMCUWidth[kind] : tjMCUHeight[kind];
		if (crop.x % mcu_w || crop.y % mcu_h)
			goto out;
		transform.r = (tjregion){ crop.x, crop.y, crop.w, crop.h };
		transform.options |= TJXOPT_CROP;
	}
	if (tjTransform(tj, in->data, in->size, 1, &data, &size, &transform, 0) ||
	    tjDecompressHeader3(tj, data, size, &new_w, &new_h, &kind, &space) ||
	    (uint32_t)new_w != want_w || (uint32_t)new_h != want_h)
		goto out;
	done = clean_segments((struct blob){ data, size }, want_w, want_h, out);
	if (!done)
		out->size = 0;
out:
	tjFree(data);
	tjDestroy(tj);
	return done;
}

#else

bool jpeg_edit(const struct input *in, struct edit edit, struct output *out)
{
	(void)in, (void)edit, (void)out;
	return false;
}

#endif
