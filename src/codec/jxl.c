// SPDX-License-Identifier: GPL-3.0-or-later
#include "codec.h"

#ifdef HAVE_JXL

#include <jxl/decode.h>
#include <jxl/encode.h>
#include <jxl/thread_parallel_runner.h>
#include <string.h>

#define SINCE(major, minor) (JPEGXL_NUMERIC_VERSION >= JPEGXL_COMPUTE_NUMERIC_VERSION(major, minor, 0))

struct jxl {
	struct input in;
	JxlDecoder *decoder;
	JxlBasicInfo info;
	struct blob icc;
	uint8_t *exif;		/* the box, growing */
	size_t exif_size;
	struct movie *movie;
	void *threads;
};

static void begin(struct jxl *j)
{
	int events = JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FRAME | JXL_DEC_FULL_IMAGE;

	JxlDecoderReset(j->decoder);
	if (j->threads)
		JxlDecoderSetParallelRunner(j->decoder, JxlThreadParallelRunner, j->threads);
	if (j->in.save)
		events |= JXL_DEC_BOX;
	JxlDecoderSubscribeEvents(j->decoder, events);
	JxlDecoderSetDecompressBoxes(j->decoder, JXL_TRUE);
#if SINCE(0, 8)
	JxlDecoderSetUnpremultiplyAlpha(j->decoder, JXL_TRUE);
#endif
	JxlDecoderSetInput(j->decoder, j->in.data, j->in.size);
	JxlDecoderCloseInput(j->decoder);
}

static void read_color(struct jxl *j, const JxlPixelFormat *format)
{
	const JxlColorProfileTarget target = JXL_COLOR_PROFILE_TARGET_DATA;
	uint8_t *data;
	size_t size;

	if (!j->in.save && !j->info.uses_original_profile) {	/* it can give us sRGB */
		JxlColorEncoding srgb;

		JxlColorEncodingSetToSRGB(&srgb, j->info.num_color_channels == 1);
		JxlDecoderSetPreferredColorProfile(j->decoder, &srgb);
	}
	if (j->icc.size)	/* an animation that starts again */
		return;
#if SINCE(0, 8)
	(void)format;
	if (JxlDecoderGetICCProfileSize(j->decoder, target, &size) || !size)
		return;
	data = mem(size, 1);
	if (JxlDecoderGetColorAsICCProfile(j->decoder, target, data, size))
		return;
#else
	if (JxlDecoderGetICCProfileSize(j->decoder, format, target, &size) || !size)
		return;
	data = mem(size, 1);
	if (JxlDecoderGetColorAsICCProfile(j->decoder, format, target, data, size))
		return;
#endif
	j->icc = (struct blob){ data, size };
}

/* Goes on until the next whole frame. */
static bool jxl_next(void *state, struct image *img)
{
	struct jxl *j = state;
	bool deep = j->in.save && j->info.bits_per_sample > 8;
	JxlPixelFormat format = { 4, deep ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0 };
	bool in_exif = false;
	uint8_t *grown;
	size_t left;

	for (;;) {
		switch (JxlDecoderProcessInput(j->decoder)) {
		case JXL_DEC_BASIC_INFO:
			if (JxlDecoderGetBasicInfo(j->decoder, &j->info))
				return false;
			deep = j->in.save && j->info.bits_per_sample > 8;
			format.data_type = deep ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8;
			break;
		case JXL_DEC_COLOR_ENCODING:
			read_color(j, &format);
			break;
		case JXL_DEC_FRAME: {
			JxlFrameHeader header;
			double ms = 0;

			if (!JxlDecoderGetFrameHeader(j->decoder, &header) && j->info.have_animation &&
			    j->info.animation.tps_numerator)
				ms = 1000. * header.duration * j->info.animation.tps_denominator /
				     j->info.animation.tps_numerator;
			j->movie->delay = ms > 10 && ms < 1e6 ? ms : 100;
			break;
		}
		case JXL_DEC_NEED_IMAGE_OUT_BUFFER:
			img->bits = deep ? 16 : 8;
			image_new(img, j->info.xsize, j->info.ysize, deep ? 16 : 8);
			if (JxlDecoderSetImageOutBuffer(j->decoder, &format, img->px, img->size))
				return false;
			break;
		case JXL_DEC_BOX: {
			JxlBoxType type;

			if (in_exif) {
				left = JxlDecoderReleaseBoxBuffer(j->decoder);
				j->exif_size -= left;
				in_exif = false;
			}
			if (JxlDecoderGetBoxType(j->decoder, type, JXL_TRUE) || memcmp(type, "Exif", 4) ||
			    j->exif_size)
				break;
			j->exif_size = 1 << 16;
			j->exif = mem(j->exif_size, 1);
			in_exif = !JxlDecoderSetBoxBuffer(j->decoder, j->exif, j->exif_size);
			break;
		}
		case JXL_DEC_BOX_NEED_MORE_OUTPUT:
			left = JxlDecoderReleaseBoxBuffer(j->decoder);
			grown = mem(j->exif_size, 2);
			memcpy(grown, j->exif, j->exif_size - left);
			JxlDecoderSetBoxBuffer(j->decoder, grown + j->exif_size - left,
					       j->exif_size + left);
			j->exif = grown;
			j->exif_size *= 2;
			break;
		case JXL_DEC_FULL_IMAGE:
			img->icc = j->icc;
			img->opaque = !j->info.alpha_bits;
			img->gray = j->info.num_color_channels == 1;
			img->lossless = j->info.uses_original_profile;
			img->upright = true;	/* the library turns it */
			if (!j->in.save)
				return true;
			break;	/* the photo details can come after the pixels */
		default:	/* the end, or broken */
			if (in_exif)
				j->exif_size -= JxlDecoderReleaseBoxBuffer(j->decoder);
			return j->in.save && img->px;
		}
	}
}

static void jxl_rewind(void *state)
{
	begin(state);
}

bool jxl_read(const struct input *in, struct image *img, struct movie *movie)
{
	JxlSignature kind = JxlSignatureCheck(in->data, in->size);
	struct jxl *j;

	if (kind != JXL_SIG_CODESTREAM && kind != JXL_SIG_CONTAINER)
		return false;
	j = mem(1, sizeof(*j));
	j->in = *in;
	j->movie = movie;
	j->threads = JxlThreadParallelRunnerCreate(NULL, JxlThreadParallelRunnerDefaultNumWorkerThreads());
	j->decoder = JxlDecoderCreate(NULL);
	if (!j->decoder)
		fail(FAIL_BROKEN, "not enough memory");
	begin(j);
	if (!jxl_next(j, img))
		fail(FAIL_BROKEN, "broken JPEG XL");
	if (j->exif_size)
		img->exif = exif_strip_header((struct blob){ j->exif, j->exif_size });
	/* numbers beyond white, or more than colors and alpha: we have no place for them */
	img->more = j->info.have_animation || j->info.exponent_bits_per_sample ||
		    j->info.num_extra_channels > (j->info.alpha_bits ? 1 : 0);
	if (j->info.have_animation && !in->save)
		*movie = (struct movie){ jxl_next, jxl_rewind, j, movie->delay };
	return true;
}

static void need(JxlEncoderStatus status)
{
	if (status != JXL_ENC_SUCCESS)
		fail(FAIL_BROKEN, "can't be saved as JPEG XL");
}

bool jxl_write(struct image *img, struct output *out)
{
	JxlEncoder *encoder = JxlEncoderCreate(NULL);
	void *threads = JxlThreadParallelRunnerCreate(NULL, JxlThreadParallelRunnerDefaultNumWorkerThreads());
	JxlEncoderFrameSettings *settings;
	JxlEncoderStatus status;
	JxlBasicInfo info;
	const bool gray = image_is_gray(img);
	unsigned part = img->depth / 8, colors = gray ? 1 : 3, parts = colors + !img->opaque;
	JxlPixelFormat format = { parts, part == 2 ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0 };
	size_t size = 0;

	if (!encoder)
		return false;
	if (threads)
		JxlEncoderSetParallelRunner(encoder, JxlThreadParallelRunner, threads);
	JxlEncoderInitBasicInfo(&info);
	info.xsize = img->w;
	info.ysize = img->h;
	info.bits_per_sample = img->depth;
	info.num_color_channels = colors;
	info.num_extra_channels = img->opaque ? 0 : 1;
	info.alpha_bits = img->opaque ? 0 : img->depth;
	info.uses_original_profile = img->lossless;
	need(JxlEncoderSetBasicInfo(encoder, &info));
	if (img->icc.size) {
		need(JxlEncoderSetICCProfile(encoder, img->icc.data, img->icc.size));
	} else {
		JxlColorEncoding srgb;

		JxlColorEncodingSetToSRGB(&srgb, gray);
		need(JxlEncoderSetColorEncoding(encoder, &srgb));
	}
	settings = JxlEncoderFrameSettingsCreate(encoder, NULL);
	if (img->lossless)
		need(JxlEncoderSetFrameLossless(settings, JXL_TRUE));
	else
		need(JxlEncoderSetFrameDistance(settings, .55));	/* quality 95 */
	if (img->exif.size) {
		uint8_t *box = mem(img->exif.size + 4, 1);	/* begins with an offset of 0 */

		memcpy(box + 4, img->exif.data, img->exif.size);
		need(JxlEncoderUseBoxes(encoder));
		need(JxlEncoderAddBox(encoder, "Exif", box, img->exif.size + 4, JXL_FALSE));
		JxlEncoderCloseBoxes(encoder);
	}
	for (uint32_t y = 0; y < img->h; y++)
		size += image_row(img, y, gray, img->px + size);
	need(JxlEncoderAddImageFrame(settings, &format, img->px, size));
	JxlEncoderCloseInput(encoder);
	do {
		uint8_t piece[1 << 16], *next = piece;
		size_t room = sizeof(piece);

		status = JxlEncoderProcessOutput(encoder, &next, &room);
		output_add(out, piece, next - piece);
	} while (status == JXL_ENC_NEED_MORE_OUTPUT);
	need(status);
	return true;
}

#else

bool jxl_read(const struct input *in, struct image *img, struct movie *movie)
{
	(void)in, (void)img, (void)movie;
	return false;
}

bool jxl_write(struct image *img, struct output *out)
{
	(void)img, (void)out;
	return false;
}

#endif
