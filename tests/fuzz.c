// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Millions of broken files for the readers we wrote ourselves (the libraries do
 * this for their own). Needs clang:   make fuzz SECONDS=60
 */
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#include "../src/codec/codec.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static jmp_buf out;

/* In the program this ends the process. */
void fail(enum reason reason, const char *format, ...)
{
	(void)reason, (void)format;
	longjmp(out, 1);
}

/* The first byte says what to do with the rest. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static const struct {
		reader *read;
		const char *ext;
	} readers[] = {
		{ gif_read, "gif" }, { bmp_read, "bmp" }, { ico_read, "ico" }, { pnm_read, "pnm" },
		{ qoi_read, "qoi" }, { farbfeld_read, "ff" }, { tga_read, "tga" }, { zip_read, "kra" },
		{ png_read, "png" }, { tiff_read, "tif" },
	};
	const size_t count = sizeof(readers) / sizeof(*readers);
	struct input in = { 0 };
	struct image img = { 0 };
	struct movie movie = { 0 };
	uint8_t *copy;

	if (size < 2)
		return 0;
	memory_limit = 64 << 20;
	in.size = size - 1;
	copy = malloc(in.size);		/* so that one byte too far is seen */
	memcpy(copy, data + 1, in.size);
	in.data = copy;
	in.save = data[0] >> 4 & 1;
	if (setjmp(out))
		goto end;

	if ((data[0] & 15) >= count) {
		struct blob exif = exif_strip_header((struct blob){ copy, in.size });

		exif_orientation(exif);
		exif_for_copy(exif, 10, 20);
		goto end;
	}
	strcpy(in.ext, readers[data[0] & 15].ext);
	if (!readers[data[0] & 15].read(&in, &img, &movie) || !img.px)
		goto end;
	for (int i = 0; movie.next && i < 8; i++) {
		struct image next = { 0 };

		if (!movie.next(movie.state, &next))
			movie.rewind(movie.state);
	}
	image_edit(&img, (struct edit){ .turn = { data[0] >> 5 & 1, data[0] >> 6 } });
	image_to_8_bits(&img);
	image_to_native(&img);
	image_shrink(&img, 7, 9);
end:
	mem_reset();
	free(copy);
	return 0;
}
