// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Photo details: date, camera, place.
 *
 * A saved copy keeps them, with three changes: the rotation is reset, because
 * the pixels are upright now; the sizes are the new ones; and the small preview
 * inside goes away, because it would still show what was cropped out.
 */
#include <string.h>

#include "codec.h"

struct tiff {
	uint8_t *data;
	size_t size;
	bool big;	/* big end first */
};

static uint32_t get(const struct tiff *t, size_t at, unsigned bytes)
{
	const uint8_t *p = t->data + at;

	if (at > t->size || t->size - at < bytes)
		return 0;
	if (bytes == 2)
		return t->big ? be16(p) : le16(p);
	return t->big ? be32(p) : le32(p);
}

static void put(struct tiff *t, size_t at, unsigned bytes, uint32_t value)
{
	if (at > t->size || t->size - at < bytes)
		return;
	for (unsigned i = 0; i < bytes; i++)
		t->data[at + i] = value >> 8 * (t->big ? bytes - 1 - i : i);
}

static void wipe(struct tiff *t, size_t at, size_t size)
{
	if (at >= t->size)
		return;
	memset(t->data + at, 0, size < t->size - at ? size : t->size - at);
}

static bool open_tiff(struct tiff *t, struct blob exif)
{
	*t = (struct tiff){ (uint8_t *)exif.data, exif.size, false };
	if (exif.size < 14)
		return false;
	t->big = exif.data[0] == 'M';
	return !memcmp(exif.data, "II*\0", 4) || !memcmp(exif.data, "MM\0*", 4);
}

/* Place of the entry for this tag in the table at `table`, or 0. */
static size_t find(const struct tiff *t, size_t table, unsigned tag)
{
	unsigned n = get(t, table, 2);

	for (unsigned i = 0; i < n; i++) {
		size_t at = table + 2 + 12 * (size_t)i;

		if (at + 12 > t->size)
			break;
		if (get(t, at, 2) == tag)
			return at;
	}
	return 0;
}

static size_t entry_size(const struct tiff *t, size_t entry)
{
	static const uint8_t sizes[] = { 1, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4 };
	unsigned type = get(t, entry + 2, 2);

	return (size_t)get(t, entry + 4, 4) * sizes[type < sizeof(sizes) ? type : 0];
}

static uint32_t number(const struct tiff *t, size_t entry)
{
	return get(t, entry + 8, get(t, entry + 2, 2) == 3 ? 2 : 4);
}

static void set_number(struct tiff *t, size_t entry, uint32_t value)
{
	if (entry)
		put(t, entry + 8, get(t, entry + 2, 2) == 3 ? 2 : 4, value);
}

/* Files and libraries put different things in front of it. */
struct blob exif_strip_header(struct blob exif)
{
	for (size_t i = 0; i + 14 < exif.size && i < 32; i++)
		if (!memcmp(exif.data + i, "II*\0", 4) || !memcmp(exif.data + i, "MM\0*", 4))
			return (struct blob){ exif.data + i, exif.size - i };
	return (struct blob){ 0 };
}

unsigned exif_orientation(struct blob exif)
{
	struct tiff t;
	size_t entry;

	if (!open_tiff(&t, exif))
		return 1;
	entry = find(&t, get(&t, 4, 4), 0x0112);
	return entry ? number(&t, entry) : 1;
}

static bool has_jpeg(const uint8_t *p, size_t size)
{
	for (size_t i = 0; i + 3 <= size; i++)
		if (p[i] == 0xff && p[i + 1] == 0xd8 && p[i + 2] == 0xff)
			return true;
	return false;
}

struct blob exif_for_copy(struct blob exif, uint32_t w, uint32_t h)
{
	struct tiff t;
	size_t first, photo, second, entry;
	uint8_t *copy;

	if (!open_tiff(&t, exif))
		return (struct blob){ 0 };
	copy = mem(exif.size, 1);
	memcpy(copy, exif.data, exif.size);
	t.data = copy;

	first = get(&t, 4, 4);
	set_number(&t, find(&t, first, 0x0112), 1);
	entry = find(&t, first, 0x8769);
	if (entry) {
		photo = number(&t, entry);
		set_number(&t, find(&t, photo, 0xa002), w);
		set_number(&t, find(&t, photo, 0xa003), h);
		/* some cameras hide one more preview in their own notes */
		entry = find(&t, photo, 0x927c);
		if (entry && entry_size(&t, entry) > 4) {
			size_t at = get(&t, entry + 8, 4), size = entry_size(&t, entry);

			if (at < t.size && has_jpeg(copy + at, size < t.size - at ? size : t.size - at))
				wipe(&t, at, size);
		}
	}

	/* the second table is about the preview */
	entry = first + 2 + 12 * (size_t)get(&t, first, 2);
	second = get(&t, entry, 4);
	put(&t, entry, 4, 0);
	if (second > first) {
		unsigned n = get(&t, second, 2);
		size_t where = find(&t, second, 0x0201), size = find(&t, second, 0x0202);

		if (where && size)
			wipe(&t, number(&t, where), number(&t, size));
		where = find(&t, second, 0x0111);
		size = find(&t, second, 0x0117);
		if (where && size && get(&t, where + 4, 4) == 1)
			wipe(&t, number(&t, where), number(&t, size));
		for (unsigned i = 0; i < n; i++) {
			entry = second + 2 + 12 * (size_t)i;
			if (entry + 12 > t.size)
				break;
			if (entry_size(&t, entry) > 4)
				wipe(&t, get(&t, entry + 8, 4), entry_size(&t, entry));
		}
		wipe(&t, second, 2 + 12 * (size_t)n + 4);
	}
	return (struct blob){ copy, exif.size };
}
