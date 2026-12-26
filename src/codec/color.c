// SPDX-License-Identifier: GPL-3.0-or-later
/* Color profiles: what is shown is sRGB. */
#include <lcms2.h>
#include <stdlib.h>
#include <string.h>

#include "codec.h"

#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define NATIVE TYPE_BGRA_8
#else
#define NATIVE TYPE_ARGB_8
#endif

static void quiet(cmsContext context, cmsUInt32Number code, const char *text)
{
	(void)context, (void)code, (void)text;
}

/* Most profiles in the wild are sRGB itself; then there is nothing to do. */
static bool changes_nothing(cmsHPROFILE profile, cmsHPROFILE srgb)
{
	cmsHTRANSFORM t = cmsCreateTransform(profile, TYPE_RGB_8, srgb, TYPE_RGB_8,
					     INTENT_PERCEPTUAL, 0);
	uint8_t in[3], out[3];
	bool same = true;

	if (!t)
		return true;
	for (int i = 0; i < 125 && same; i++) {
		in[0] = i % 5 * 63;
		in[1] = i / 5 % 5 * 63;
		in[2] = i / 25 * 63;
		cmsDoTransform(t, in, out, 1);
		for (int c = 0; c < 3; c++)
			same = same && abs(in[c] - out[c]) <= 1;
	}
	cmsDeleteTransform(t);
	return same;
}

/* A profile with one curve for gray: look every value up. */
static cmsHTRANSFORM gray_to_srgb(struct image *img, cmsHPROFILE profile, cmsHPROFILE srgb)
{
	cmsHTRANSFORM t = cmsCreateTransform(profile, TYPE_GRAY_16, srgb, TYPE_RGB_16,
					     INTENT_PERCEPTUAL, cmsFLAGS_NOOPTIMIZE);
	const size_t n = (size_t)1 << img->depth, values = (size_t)img->w * img->h * 4;
	uint16_t *in = mem(n, 2), *rgb = mem(n, 3 * 2), *deep = (uint16_t *)img->px;

	if (!t)
		return NULL;
	for (size_t i = 0; i < n; i++)
		in[i] = i * (65535 / (n - 1));
	cmsDoTransform(t, in, rgb, n);
	for (size_t i = 0; i < values; i++) {
		if (i % 4 == 3)
			continue;
		if (img->depth == 8)
			img->px[i] = (rgb[3 * img->px[i]] * 255u + 32895) >> 16;
		else
			deep[i] = rgb[3 * deep[i]];
	}
	return t;
}

/* Opaque ones may be native already. */
void color_to_srgb(struct image *img)
{
	cmsHPROFILE profile, srgb;
	cmsHTRANSFORM t = NULL;
	unsigned format = img->native ? NATIVE : img->depth == 8 ? TYPE_RGBA_8 : TYPE_RGBA_16;

	if (!img->icc.size)
		return;
	cmsSetLogErrorHandler(quiet);
	profile = cmsOpenProfileFromMem(img->icc.data, img->icc.size);
	srgb = cmsCreate_sRGBProfile();
	img->icc = (struct blob){ 0 };
	if (!profile || !srgb)
		return;

	if (cmsGetColorSpace(profile) == cmsSigRgbData && !changes_nothing(profile, srgb)) {
		t = cmsCreateTransform(profile, format, srgb, format, INTENT_PERCEPTUAL,
				       cmsFLAGS_COPY_ALPHA);
		for (uint32_t y = 0; t && y < img->h; y++) {
			uint8_t *row = img->px + (size_t)y * (img->size / img->h);

			cmsDoTransform(t, row, row, img->w);
		}
	} else if (cmsGetColorSpace(profile) == cmsSigGrayData && !img->native) {
		t = gray_to_srgb(img, profile, srgb);
	}
	if (t)
		cmsDeleteTransform(t);
	cmsCloseProfile(srgb);
	cmsCloseProfile(profile);
}

/* Can the profile be written next to such pixels? */
bool color_fits(struct blob icc, bool gray)
{
	cmsHPROFILE profile;
	bool fits;

	if (!icc.size)
		return true;
	cmsSetLogErrorHandler(quiet);
	profile = cmsOpenProfileFromMem(icc.data, icc.size);
	fits = profile && cmsGetColorSpace(profile) == (gray ? cmsSigGrayData : cmsSigRgbData);
	if (profile)
		cmsCloseProfile(profile);
	return fits;
}

/*
 * A profile for files that only name their colors: white, red, green and blue
 * as x, y pairs. The brightness curve is the one of sRGB.
 */
struct blob color_profile(const double p[8])
{
	const cmsCIExyY white = { p[0], p[1], 1 };
	const cmsCIExyYTRIPLE primaries = {
		{ p[2], p[3], 1 }, { p[4], p[5], 1 }, { p[6], p[7], 1 },
	};
	const double curve[] = { 2.4, 1 / 1.055, .055 / 1.055, 1 / 12.92, .04045 };
	cmsToneCurve *tone = cmsBuildParametricToneCurve(NULL, 4, curve);
	cmsToneCurve *tones[] = { tone, tone, tone };
	cmsHPROFILE profile = tone ? cmsCreateRGBProfile(&white, &primaries, tones) : NULL;
	struct blob icc = { 0 };
	cmsUInt32Number size = 0;

	if (profile && cmsSaveProfileToMem(profile, NULL, &size) && size) {
		uint8_t *data = mem(size, 1);

		if (cmsSaveProfileToMem(profile, data, &size))
			icc = (struct blob){ data, size };
	}
	if (profile)
		cmsCloseProfile(profile);
	if (tone)
		cmsFreeToneCurve(tone);
	return icc;
}
