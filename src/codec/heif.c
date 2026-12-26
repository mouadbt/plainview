// SPDX-License-Identifier: GPL-3.0-or-later
#include "codec.h"

#ifdef HAVE_HEIF

#include <libheif/heif.h>
#include <string.h>

static bool is_heif(const struct input *in)
{
	static const char *const brands[] = {
		"heic", "heix", "heim", "heis", "hevc", "hevx", "mif1", "msf1", "mif2",
	};

	if (in->size < 16 || memcmp(in->data + 4, "ftyp", 4))
		return false;
	for (size_t i = 0; i < sizeof(brands) / sizeof(*brands); i++)
		if (!memcmp(in->data + 8, brands[i], 4))
			return true;
	return false;
}

/* The decoders are extra files: load them while we still can. */
void heif_prepare(const struct input *in, const char *format)
{
#if LIBHEIF_NUMERIC_VERSION >= 0x010d0000
	if (is_heif(in) || !strcmp(format, "heic"))
		heif_init(NULL);
#else
	(void)in, (void)format;
#endif
}

static void check(struct heif_error error)
{
	if (error.code)
		fail(FAIL_BROKEN, "%s", error.message);
}

static struct blob get_icc(const struct heif_image_handle *handle, struct image *img)
{
	size_t size = heif_image_handle_get_raw_color_profile_size(handle);
	struct heif_color_profile_nclx *n = NULL;
	struct blob icc = { 0 };

	if (size) {
		uint8_t *data = mem(size, 1);

		if (!heif_image_handle_get_raw_color_profile(handle, data).code)
			icc = (struct blob){ data, size };
	} else if (!heif_image_handle_get_nclx_color_profile(handle, &n).code && n) {
		if (n->color_primaries == heif_color_primaries_SMPTE_EG_432_1 ||
		    n->color_primaries == heif_color_primaries_ITU_R_BT_2020_2_and_2100_0)
			icc = color_profile((double[]){
				n->color_primary_white_x, n->color_primary_white_y,
				n->color_primary_red_x, n->color_primary_red_y,
				n->color_primary_green_x, n->color_primary_green_y,
				n->color_primary_blue_x, n->color_primary_blue_y });
		if (n->color_primaries != heif_color_primaries_unspecified &&
		    n->transfer_characteristics != heif_transfer_characteristic_unspecified) {
			img->primaries = n->color_primaries;
			img->transfer = n->transfer_characteristics;
		}
		heif_nclx_color_profile_free(n);
	}
	return icc;
}

static struct blob get_exif(const struct heif_image_handle *handle)
{
	heif_item_id id;
	uint8_t *data;
	size_t size;

	if (!heif_image_handle_get_list_of_metadata_block_IDs(handle, "Exif", &id, 1))
		return (struct blob){ 0 };
	size = heif_image_handle_get_metadata_size(handle, id);
	data = mem(size + 1, 1);
	if (heif_image_handle_get_metadata(handle, id, data).code)
		return (struct blob){ 0 };
	return exif_strip_header((struct blob){ data, size });
}

bool heif_read(const struct input *in, struct image *img, struct movie *movie)
{
	const bool little = __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__;
	struct heif_context *context;
	struct heif_image_handle *handle;
	struct heif_image *image;
	const uint8_t *plane;
	int stride, w, h;
	bool deep;

	(void)movie;
	if (!is_heif(in))
		return false;
	context = heif_context_alloc();
	check(heif_context_read_from_memory_without_copy(context, in->data, in->size, NULL));
	check(heif_context_get_primary_image_handle(context, &handle));
	img->bits = heif_image_handle_get_luma_bits_per_pixel(handle);
	deep = in->save && img->bits > 8;
	check(heif_decode_image(handle, &image, heif_colorspace_RGB,
				!deep ? heif_chroma_interleaved_RGBA :
				little ? heif_chroma_interleaved_RRGGBBAA_LE :
					 heif_chroma_interleaved_RRGGBBAA_BE, NULL));
	plane = heif_image_get_plane_readonly(image, heif_channel_interleaved, &stride);
	w = heif_image_get_width(image, heif_channel_interleaved);
	h = heif_image_get_height(image, heif_channel_interleaved);
	if (!plane || w < 1 || h < 1)
		fail(FAIL_BROKEN, "broken HEIC");
	if (!deep)
		img->bits = 8;
	image_new(img, w, h, deep ? 16 : 8);
	for (int y = 0; y < h; y++) {
		uint8_t *row = img->px + (size_t)y * (img->size / h);

		memcpy(row, plane + (size_t)y * stride, img->size / h);
		if (deep) {	/* spread 10 or 12 bits over 16 */
			uint16_t *p = (uint16_t *)row;

			for (int x = 0; x < 4 * w; x++)
				p[x] = p[x] << (16 - img->bits) | p[x] >> (2 * img->bits - 16);
		}
	}
	img->opaque = !heif_image_handle_has_alpha_channel(handle);
	img->icc = get_icc(handle, img);
	img->exif = get_exif(handle);
	img->upright = true;	/* the library turns it */
	img->more = heif_context_get_number_of_top_level_images(context) > 1 ||
		    heif_image_handle_has_depth_image(handle);
#if LIBHEIF_NUMERIC_VERSION >= 0x010b0000	/* phones: how much brighter it can get, and more */
	img->more |= heif_image_handle_get_number_of_auxiliary_images(handle,
								      LIBHEIF_AUX_IMAGE_FILTER_OMIT_ALPHA) > 0;
#endif
	heif_image_release(image);
	heif_image_handle_release(handle);
	heif_context_free(context);
	return true;
}

static struct heif_error write_some(struct heif_context *context, const void *data, size_t size,
				    void *out)
{
	(void)context;
	output_add(out, data, size);
	return (struct heif_error){ heif_error_Ok, heif_suberror_Unspecified, "" };
}

bool heif_write(struct image *img, struct output *out)
{
	const bool little = __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__;
	struct heif_context *context = heif_context_alloc();
	struct heif_encoder *encoder;
	struct heif_image_handle *handle;
	struct heif_image *image;
	struct heif_writer target = { 1, write_some };
	unsigned bits = img->depth == 8 ? 8 : img->bits > 10 ? 12 : 10;
	unsigned parts = img->opaque ? 3 : 4, part = img->depth / 8;
	uint8_t *plane;
	int stride;

	if (heif_context_get_encoder_for_format(context, heif_compression_HEVC, &encoder).code)
		return false;
	check(heif_image_create(img->w, img->h, heif_colorspace_RGB,
		bits == 8 ? (img->opaque ? heif_chroma_interleaved_RGB : heif_chroma_interleaved_RGBA) :
		img->opaque ? (little ? heif_chroma_interleaved_RRGGBB_LE : heif_chroma_interleaved_RRGGBB_BE) :
			      (little ? heif_chroma_interleaved_RRGGBBAA_LE : heif_chroma_interleaved_RRGGBBAA_BE),
		&image));
	check(heif_image_add_plane(image, heif_channel_interleaved, img->w, img->h, bits));
	plane = heif_image_get_plane(image, heif_channel_interleaved, &stride);
	for (uint32_t y = 0; y < img->h; y++) {
		const uint8_t *from = img->px + (size_t)y * (img->size / img->h);
		uint8_t *to = plane + (size_t)y * stride;

		for (uint32_t x = 0; x < img->w; x++, from += 4 * part, to += parts * part) {
			memcpy(to, from, parts * part);
			for (unsigned c = 0; part == 2 && c < parts; c++)
				((uint16_t *)to)[c] >>= 16 - bits;
		}
	}
	if (img->transfer) {	/* as it was */
		struct heif_color_profile_nclx *n = heif_nclx_color_profile_alloc();

		n->color_primaries = img->primaries;
		n->transfer_characteristics = img->transfer;
		n->matrix_coefficients = heif_matrix_coefficients_ITU_R_BT_601_6;
		n->full_range_flag = 1;
		check(heif_image_set_nclx_color_profile(image, n));
		heif_nclx_color_profile_free(n);
	} else if (img->icc.size)
		check(heif_image_set_raw_color_profile(image, "prof", img->icc.data, img->icc.size));
	heif_encoder_set_lossy_quality(encoder, 95);
	heif_encoder_set_parameter_string(encoder, "chroma", "444");
	check(heif_context_encode_image(context, image, encoder, NULL, &handle));
	if (img->exif.size)
		heif_context_add_exif_metadata(context, handle, img->exif.data, img->exif.size);
	check(heif_context_write(context, &target, out));
	heif_image_handle_release(handle);
	heif_image_release(image);
	heif_encoder_release(encoder);
	heif_context_free(context);
	return true;
}

#else

void heif_prepare(const struct input *in, const char *format)
{
	(void)in, (void)format;
}

bool heif_read(const struct input *in, struct image *img, struct movie *movie)
{
	(void)in, (void)img, (void)movie;
	return false;
}

bool heif_write(struct image *img, struct output *out)
{
	(void)img, (void)out;
	return false;
}

#endif
