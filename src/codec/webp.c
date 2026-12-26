// SPDX-License-Identifier: GPL-3.0-or-later
#include "codec.h"

#ifdef HAVE_WEBP

#include <string.h>
#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/encode.h>
#include <webp/mux.h>

struct webp_movie {
	WebPAnimDecoder *decoder;
	struct movie *movie;
	struct blob icc;
	int time;
};

static bool webp_next(void *state, struct image *img)
{
	struct webp_movie *m = state;
	WebPAnimInfo info;
	uint8_t *pixels;
	int time;

	if (!WebPAnimDecoderHasMoreFrames(m->decoder) ||
	    !WebPAnimDecoderGetNext(m->decoder, &pixels, &time) ||
	    !WebPAnimDecoderGetInfo(m->decoder, &info))
		return false;
	image_new(img, info.canvas_width, info.canvas_height, 8);
	memcpy(img->px, pixels, img->size);
	img->icc = m->icc;
	m->movie->delay = time - m->time <= 10 ? 100 : time - m->time;
	m->time = time;
	return true;
}

static void webp_rewind(void *state)
{
	struct webp_movie *m = state;

	WebPAnimDecoderReset(m->decoder);
	m->time = 0;
}

static struct blob get_chunk(WebPDemuxer *demux, const char *name)
{
	WebPChunkIterator chunk;
	struct blob blob = { 0 };

	if (WebPDemuxGetChunk(demux, name, 1, &chunk)) {
		blob = (struct blob){ chunk.chunk.bytes, chunk.chunk.size };
		WebPDemuxReleaseChunkIterator(&chunk);
	}
	return blob;
}

bool webp_read(const struct input *in, struct image *img, struct movie *movie)
{
	const WebPData data = { in->data, in->size };
	WebPBitstreamFeatures features;
	WebPDemuxer *demux;
	uint8_t *done;

	if (in->size < 12 || memcmp(in->data, "RIFF", 4) || memcmp(in->data + 8, "WEBP", 4))
		return false;
	if (WebPGetFeatures(in->data, in->size, &features) != VP8_STATUS_OK)
		fail(FAIL_BROKEN, "broken WebP");
	demux = WebPDemux(&data);
	if (demux) {
		/* they point into the file */
		img->icc = get_chunk(demux, "ICCP");
		img->exif = exif_strip_header(get_chunk(demux, "EXIF"));
	}

	if (features.has_animation) {
		struct webp_movie *m = mem(1, sizeof(*m));
		WebPAnimDecoderOptions options;

		if ((uint64_t)features.width * features.height > memory_limit / 16)
			fail(FAIL_BROKEN, "too big for the memory of this computer");
		WebPAnimDecoderOptionsInit(&options);
		options.color_mode = MODE_RGBA;
		options.use_threads = 1;
		m->decoder = WebPAnimDecoderNew(&data, &options);
		m->movie = movie;
		m->icc = img->icc;
		if (!m->decoder || !webp_next(m, img))
			fail(FAIL_BROKEN, "broken WebP");
		img->more = WebPDemuxGetI(demux, WEBP_FF_FRAME_COUNT) > 1;
		if (img->more && !in->save)
			*movie = (struct movie){ webp_next, webp_rewind, m, movie->delay };
	} else {
		image_new(img, features.width, features.height, 8);
		done = WebPDecodeRGBAInto(in->data, in->size, img->px, img->size, img->w * 4);
		if (!done)
			fail(FAIL_BROKEN, "broken WebP");
		img->opaque = !features.has_alpha;
		img->lossless = features.format == 2;
	}
	if (demux)
		WebPDemuxDelete(demux);
	return true;
}

static int write_some(const uint8_t *data, size_t size, const WebPPicture *picture)
{
	output_add(picture->custom_ptr, data, size);
	return 1;
}

bool webp_write(struct image *img, struct output *out)
{
	struct output bare = { 0 };
	WebPConfig config;
	WebPPicture picture;
	WebPData data, icc = { img->icc.data, img->icc.size }, exif = { img->exif.data, img->exif.size };
	WebPMux *mux;
	int ok;

	if (img->w > WEBP_MAX_DIMENSION || img->h > WEBP_MAX_DIMENSION)
		fail(FAIL_BROKEN, "too big for a WebP");
	image_to_8_bits(img);
	if (!WebPConfigInit(&config) || !WebPPictureInit(&picture))
		return false;
	config.quality = 95;
	config.thread_level = 1;
	if (img->lossless) {	/* it was exact before, it stays exact */
		config.lossless = 1;
		config.exact = 1;
		config.quality = 75;	/* effort, here */
	}
	picture.use_argb = 1;
	picture.width = img->w;
	picture.height = img->h;
	picture.writer = write_some;
	picture.custom_ptr = &bare;
	ok = (img->opaque ? WebPPictureImportRGBX : WebPPictureImportRGBA)(&picture, img->px, img->w * 4) &&
	     WebPEncode(&config, &picture);
	WebPPictureFree(&picture);
	if (!ok)
		fail(FAIL_BROKEN, "can't be saved as WebP (%d)", picture.error_code);

	data = (WebPData){ bare.data, bare.size };
	mux = icc.size || exif.size ? WebPMuxCreate(&data, 0) : NULL;
	if (mux) {
		if (icc.size)
			WebPMuxSetChunk(mux, "ICCP", &icc, 0);
		if (exif.size)
			WebPMuxSetChunk(mux, "EXIF", &exif, 0);
		if (WebPMuxAssemble(mux, &data) != WEBP_MUX_OK)
			fail(FAIL_BROKEN, "can't be saved as WebP");
	}
	output_add(out, data.bytes, data.size);
	return true;
}

#else

bool webp_read(const struct input *in, struct image *img, struct movie *movie)
{
	(void)in, (void)img, (void)movie;
	return false;
}

bool webp_write(struct image *img, struct output *out)
{
	(void)img, (void)out;
	return false;
}

#endif
