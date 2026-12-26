/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The files we open, by the end of their name. */
#ifndef PLAINVIEW_FORMATS_H
#define PLAINVIEW_FORMATS_H

#include <stdbool.h>
#include <stddef.h>

struct format {
	const char *ext;
	const char *magick;	/* what ImageMagick calls it, if not ext */
	const char *save;	/* how an edited one is saved; NULL: as png, never in its place */
	bool rare;		/* only ImageMagick reads it */
};

static const struct format formats[] = {
	{ "jpg", "jpeg", "jpeg" }, { "jpeg", "jpeg", "jpeg" }, { "jpe", "jpeg", "jpeg" },
	{ "jfif", "jpeg", "jpeg" }, { "png", NULL, "png" }, { "apng", "png" }, { "gif" },
	{ "webp", NULL, "webp" }, { "avif", NULL, "avif" }, { "avifs", "avif" },
	{ "heic", NULL, "heic" }, { "heif", "heic", "heic" }, { "hif", "heic" },
	{ "jxl", NULL, "jxl" }, { "tif", "tiff", "tiff" }, { "tiff", "tiff", "tiff" },
	{ "bmp", NULL, "bmp" }, { "dib" }, { "ico" }, { "cur" }, { "tga" }, { "qoi" },
	{ "pnm" }, { "pbm" }, { "pgm" }, { "ppm" }, { "pam" }, { "ff", "farbfeld" },
	{ "svg" }, { "svgz", "svg" }, { "kra" }, { "ora" },

	{ "dds", .rare = true }, { "exr", .rare = true }, { "hdr", .rare = true },
	{ "psd", .rare = true }, { "psb", .rare = true }, { "xcf", .rare = true },
	{ "jp2", .rare = true }, { "j2k", .rare = true }, { "jpf", "jp2", .rare = true },
	{ "jpx", "jp2", .rare = true }, { "jpc", .rare = true }, { "pcx", .rare = true },
	{ "sgi", .rare = true }, { "rgb", "sgi", .rare = true }, { "bw", "sgi", .rare = true },
	{ "sun", .rare = true }, { "ras", "sun", .rare = true }, { "xpm", .rare = true },
	{ "xbm", .rare = true }, { "wbmp", .rare = true }, { "dpx", .rare = true },
	{ "miff", .rare = true }, { "pict", .rare = true }, { "pct", .rare = true },
	{ "fits", .rare = true }, { "fit", "fits", .rare = true }, { "dcm", .rare = true },

	/* straight from cameras */
	{ "dng", .rare = true }, { "cr2", .rare = true }, { "cr3", .rare = true },
	{ "crw", .rare = true }, { "nef", .rare = true }, { "nrw", .rare = true },
	{ "arw", .rare = true }, { "srf", .rare = true }, { "sr2", .rare = true },
	{ "raf", .rare = true }, { "orf", .rare = true }, { "rw2", .rare = true },
	{ "pef", .rare = true }, { "srw", .rare = true }, { "x3f", .rare = true },
	{ "erf", .rare = true }, { "mrw", .rare = true }, { "dcr", .rare = true },
	{ "kdc", .rare = true }, { "3fr", .rare = true }, { "mef", .rare = true },
	{ "mos", .rare = true },
};

/* NULL: not an image we know. Not strcasecmp(): in Turkish, GIF is not gif. */
static inline const struct format *format_of(const char *ext)
{
	for (size_t i = 0; i < sizeof(formats) / sizeof(*formats); i++) {
		const char *a = ext, *b = formats[i].ext;

		while (*b && (*a >= 'A' && *a <= 'Z' ? *a + 32 : *a) == *b)
			a++, b++;
		if (!*a && !*b)
			return &formats[i];
	}
	return NULL;
}

#endif
