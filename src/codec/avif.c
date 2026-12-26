// SPDX-License-Identifier: GPL-3.0-or-later
#include "codec.h"

#ifdef HAVE_AVIF

#include <avif/avif.h>
#include <unistd.h>

struct avif_movie {
	avifDecoder *decoder;
	struct movie *movie;
	struct blob icc;	/* the same for all frames */
	bool deep, started;
};

static struct blob color_of(const avifImage *image)
{
	float p[8];

	if (image->icc.size)
		return (struct blob){ image->icc.data, image->icc.size };
	/* sRGB and the like need nothing; the wide ones do */
	if (image->colorPrimaries != AVIF_COLOR_PRIMARIES_SMPTE432 &&
	    image->colorPrimaries != AVIF_COLOR_PRIMARIES_BT2020)
		return (struct blob){ 0 };
	avifColorPrimariesGetValues(image->colorPrimaries, p);
	return color_profile((double[]){ p[6], p[7], p[0], p[1], p[2], p[3], p[4], p[5] });
}

static bool avif_step(void *state, struct image *img)
{
	struct avif_movie *m = state;
	avifDecoder *d = m->decoder;
	const avifImage *image = d->image;
	avifRGBImage rgb;
	double ms;

	if (avifDecoderNextImage(d) != AVIF_RESULT_OK)
		return false;
	img->bits = image->depth;
	image_new(img, image->width, image->height, m->deep && image->depth > 8 ? 16 : 8);
	avifRGBImageSetDefaults(&rgb, image);
	rgb.format = AVIF_RGB_FORMAT_RGBA;
	rgb.depth = img->depth;
	rgb.pixels = img->px;
	rgb.rowBytes = img->size / img->h;
	if (avifImageYUVToRGB(image, &rgb) != AVIF_RESULT_OK)
		return false;
	img->opaque = !d->alphaPresent;
	if (!m->started)
		m->icc = color_of(image);
	m->started = true;
	img->icc = m->icc;
	if (!image->icc.size && image->colorPrimaries > AVIF_COLOR_PRIMARIES_UNKNOWN &&
	    image->colorPrimaries != AVIF_COLOR_PRIMARIES_UNSPECIFIED &&
	    image->transferCharacteristics > AVIF_TRANSFER_CHARACTERISTICS_UNKNOWN &&
	    image->transferCharacteristics != AVIF_TRANSFER_CHARACTERISTICS_UNSPECIFIED) {
		img->primaries = image->colorPrimaries;
		img->transfer = image->transferCharacteristics;
	}

	/* first turned (the other way round), then mirrored */
	if (image->transformFlags & AVIF_TRANSFORM_IROT)
		img->turn.quarter = (4 - image->irot.angle) % 4;
#if AVIF_VERSION >= 1000000
	if (image->transformFlags & AVIF_TRANSFORM_IMIR)
		img->turn = turn_add(img->turn, (struct turn){ 1, image->imir.axis ? 0 : 2 });
#endif
	img->upright = true;
	ms = d->imageTiming.duration * 1000;
	m->movie->delay = ms > 10 && ms < 1e6 ? ms : 100;
	return true;
}

static void avif_rewind(void *state)
{
	struct avif_movie *m = state;

	(void)!avifDecoderReset(m->decoder);	/* if it fails, so does the next step */
}

bool avif_read(const struct input *in, struct image *img, struct movie *movie)
{
	struct avif_movie *m;
	const avifROData data = { in->data, in->size };
	avifDecoder *d;
	avifResult result;

	if (!avifPeekCompatibleFileType(&data))
		return false;
	d = avifDecoderCreate();
	if (!d)
		fail(FAIL_BROKEN, "not enough memory");
	d->maxThreads = sysconf(_SC_NPROCESSORS_ONLN);
	d->strictFlags = AVIF_STRICT_DISABLED;
	d->ignoreXMP = AVIF_TRUE;
	result = avifDecoderSetIOMemory(d, in->data, in->size);
	if (result == AVIF_RESULT_OK)
		result = avifDecoderParse(d);
	if (result != AVIF_RESULT_OK)
		fail(FAIL_BROKEN, "%s", avifResultToString(result));

	m = mem(1, sizeof(*m));
	*m = (struct avif_movie){ .decoder = d, .movie = movie, .deep = in->save };
	if (!avif_step(m, img))
		fail(FAIL_BROKEN, "%s", d->diag.error[0] ? d->diag.error : "broken AVIF");
	img->exif = exif_strip_header((struct blob){ d->image->exif.data, d->image->exif.size });
	img->more = d->imageCount > 1;
	if (img->more && !in->save)
		*movie = (struct movie){ avif_step, avif_rewind, m, movie->delay };
	return true;
}

bool avif_write(struct image *img, struct output *out)
{
	unsigned depth = img->depth == 8 ? 8 : img->bits > 10 ? 12 : 10;
	avifImage *image = avifImageCreate(img->w, img->h, depth, AVIF_PIXEL_FORMAT_YUV444);
	avifEncoder *encoder = avifEncoderCreate();
	avifRWData data = AVIF_DATA_EMPTY;
	avifRGBImage rgb;
	avifResult result;

	if (!image || !encoder)
		fail(FAIL_BROKEN, "not enough memory");
	image->yuvRange = AVIF_RANGE_FULL;
	image->matrixCoefficients = AVIF_MATRIX_COEFFICIENTS_BT601;
	if (img->transfer) {	/* as it was; bright screens (HDR) need exactly that */
		image->colorPrimaries = img->primaries;
		image->transferCharacteristics = img->transfer;
	} else if (img->icc.size) {
		(void)!avifImageSetProfileICC(image, img->icc.data, img->icc.size);
	} else {
		image->colorPrimaries = AVIF_COLOR_PRIMARIES_BT709;
		image->transferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_SRGB;
	}
	if (img->exif.size)
		(void)!avifImageSetMetadataExif(image, img->exif.data, img->exif.size);
	image->transformFlags = AVIF_TRANSFORM_NONE;

	avifRGBImageSetDefaults(&rgb, image);
	rgb.format = AVIF_RGB_FORMAT_RGBA;
	rgb.depth = img->depth;
	rgb.pixels = img->px;
	rgb.rowBytes = img->size / img->h;
	rgb.ignoreAlpha = img->opaque;
	result = avifImageRGBToYUV(image, &rgb);
	if (result == AVIF_RESULT_OK) {
#if AVIF_VERSION >= 1000000
		encoder->quality = 95;
		encoder->qualityAlpha = 100;
#else
		encoder->minQuantizer = 0;
		encoder->maxQuantizer = 8;
		encoder->minQuantizerAlpha = encoder->maxQuantizerAlpha = 0;
#endif
		encoder->speed = 6;
		encoder->maxThreads = sysconf(_SC_NPROCESSORS_ONLN);
		result = avifEncoderWrite(encoder, image, &data);
	}
	if (result == AVIF_RESULT_NO_CODEC_AVAILABLE)
		return false;
	if (result != AVIF_RESULT_OK)
		fail(FAIL_BROKEN, "%s", avifResultToString(result));
	output_add(out, data.data, data.size);
	return true;
}

#else

bool avif_read(const struct input *in, struct image *img, struct movie *movie)
{
	(void)in, (void)img, (void)movie;
	return false;
}

bool avif_write(struct image *img, struct output *out)
{
	(void)img, (void)out;
	return false;
}

#endif
