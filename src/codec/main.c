// SPDX-License-Identifier: GPL-3.0-or-later
/* plainview-codec: reads one image, locked up, for one window. See proto.h. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../formats.h"
#include "codec.h"

static void send_reply(struct reply *reply, int fd)
{
	union {
		struct cmsghdr align;
		char space[CMSG_SPACE(sizeof(int))];
	} control = { 0 };
	struct iovec part = { reply, sizeof(*reply) };
	struct msghdr message = { .msg_iov = &part, .msg_iovlen = 1 };

	reply->version = PROTO_VERSION;
	if (fd >= 0) {
		struct cmsghdr *c;

		message.msg_control = control.space;
		message.msg_controllen = sizeof(control.space);
		c = CMSG_FIRSTHDR(&message);
		c->cmsg_level = SOL_SOCKET;
		c->cmsg_type = SCM_RIGHTS;
		c->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(c), &fd, sizeof(int));
	}
	while (sendmsg(SOCKET_FD, &message, MSG_NOSIGNAL) < 0)
		if (errno != EINTR)
			_exit(1);	/* the window is gone */
}

void fail(enum reason reason, const char *format, ...)
{
	struct reply reply = { .kind = REPLY_FAILED, .reason = reason };
	va_list args;

	va_start(args, format);
	vsnprintf(reply.text, sizeof(reply.text), format, args);
	va_end(args);
	send_reply(&reply, -1);
	_exit(1);
}

static void send_pixels(struct image *img, unsigned flags, int delay)
{
	struct reply reply = {
		.kind = REPLY_PIXELS, .flags = flags, .delay = delay,
		.width = img->full_w, .height = img->full_h,
		.w = img->w, .h = img->h, .stride = img->w * 4, .size = img->size,
	};

	if (img->turn.quarter % 2) {
		reply.width = img->full_h;
		reply.height = img->full_w;
	}
	/* from here on nobody can change them, the window checks that */
	image_unmap(img);
	if (fcntl(img->fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL))
		fail(FAIL_BROKEN, "can't share the pixels: %s", strerror(errno));
	send_reply(&reply, img->fd);
	image_free(img);
}

static void send_file(const struct output *out)
{
	struct reply reply = { .kind = REPLY_FILE, .size = out->size };
	int fd = memfd_create("file", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	size_t done = 0;

	while (fd >= 0 && done < out->size) {
		ssize_t n = write(fd, out->data + done, out->size - done);

		if (n < 0 && errno != EINTR)
			break;
		done += n > 0 ? n : 0;
	}
	if (fd < 0 || done < out->size)
		fail(FAIL_BROKEN, "not enough memory");
	fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
	send_reply(&reply, fd);
}

static void wait_ask(struct ask *ask)
{
	ssize_t n;

	do {
		n = recv(SOCKET_FD, ask, sizeof(*ask), 0);
	} while (n < 0 && errno == EINTR);
	if (n != sizeof(*ask))
		_exit(0);	/* not needed any more */
}

static bool is_svg(const struct input *in)
{
	size_t n = in->size < 1024 ? in->size : 1024;

	if (!strncmp(in->ext, "svg", 3))
		return true;
	return n && (in->data[0] == '<' || in->data[0] == 0xef) && memmem(in->data, n, "<svg", 4);
}

static void read_image(const struct input *in, struct image *img, struct movie *movie)
{
	static const struct {
		reader *read;
		const char *kind;	/* for those that can be saved: the name in formats.h */
	} readers[] = {
		{ jpeg_read, "jpeg" }, { png_read, "png" }, { gif_read, "" }, { webp_read, "webp" },
		{ avif_read, "avif" }, { heif_read, "heic" }, { jxl_read, "jxl" }, { tiff_read, "tiff" },
		{ bmp_read, "bmp" }, { ico_read, "" }, { pnm_read, "" }, { qoi_read, "" },
		{ farbfeld_read, "" }, { zip_read, "" },
		{ tga_read, "" },	/* last: it has no mark to know it by */
	};
	const struct format *named = format_of(in->ext);

	for (size_t i = 0; i < sizeof(readers) / sizeof(*readers); i++) {
		if (!readers[i].read(in, img, movie))
			continue;
		img->other = named && named->save && strcmp(named->save, readers[i].kind);
		if (img->exif.size && !img->upright)
			img->turn = turn_from_exif(exif_orientation(img->exif));
		return;
	}
	fail(FAIL_UNKNOWN, "not an image we know");
}

/* To what the window draws: sRGB, 8 bits, upright, not bigger than needed. */
static void prepare(const struct input *in, struct image *img)
{
	uint32_t fit_w = in->fit_w, fit_h = in->fit_h, full_w = img->full_w, full_h = img->full_h;

	if (img->turn.quarter % 2) {
		fit_w = in->fit_h;
		fit_h = in->fit_w;
	}
	image_to_8_bits(img);
	if (!img->opaque || img->gray)
		color_to_srgb(img);
	image_to_native(img);
	image_shrink(img, fit_w, fit_h);
	color_to_srgb(img);	/* after it was made smaller: less work */
	image_edit(img, (struct edit){ .turn = img->turn });
	img->full_w = full_w;	/* stays the size in the file */
	img->full_h = full_h;
}

static void view(const struct input *in, bool magick)
{
	struct image img = { 0 };
	struct movie movie = { 0 };
	unsigned flags = 0;

	if (magick)
		magick_read(in, &img);
	else
		read_image(in, &img, &movie);
	prepare(in, &img);
	if ((uint64_t)img.w * img.h == (uint64_t)img.full_w * img.full_h)
		flags |= IS_WHOLE;
	flags |= (img.opaque ? IS_OPAQUE : 0) | (img.more ? HAS_MORE : 0) |
		 (img.damaged ? IS_DAMAGED : 0) | (img.other ? IS_OTHER : 0) |
		 (movie.next ? IS_ANIMATED : 0);
	send_pixels(&img, flags, movie.delay);

	while (movie.next) {
		struct ask ask;

		img = (struct image){ 0 };
		if (!movie.next(movie.state, &img)) {
			movie.rewind(movie.state);
			if (!movie.next(movie.state, &img))
				return;
		}
		prepare(&(struct input){ 0 }, &img);
		wait_ask(&ask);
		send_pixels(&img, IS_ANIMATED | IS_WHOLE | (img.opaque ? IS_OPAQUE : 0), movie.delay);
	}
}

static void view_svg(const struct input *in)
{
	struct reply reply = { .kind = REPLY_PIXELS, .flags = IS_VECTOR };

	if (!svg_open(in, &reply.width, &reply.height))
		fail(FAIL_BROKEN, "not a drawing we can read");
	send_reply(&reply, -1);
	for (;;) {
		struct image img = { 0 };
		struct ask ask;

		wait_ask(&ask);
		svg_draw(&img, &ask);
		send_pixels(&img, IS_VECTOR, 0);
	}
}

static void save(const struct input *in, const char *format, struct edit edit, bool magick)
{
	static const struct {
		const char *name;
		writer *write;
		bool gray;	/* can store gray, with a profile for gray */
	} writers[] = {
		{ "jpeg", jpeg_write, true }, { "png", png_write, true }, { "tiff", tiff_write, true },
		{ "jxl", jxl_write, true }, { "webp", webp_write }, { "avif", avif_write },
		{ "heic", heif_write }, { "bmp", bmp_write },
	};
	bool copy = !strcmp(format, "copy");
	struct image img = { 0 };
	struct movie movie = { 0 };
	struct output out = { 0 };
	struct edit all;

	/* a JPEG can often be turned and cropped without losing anything */
	if (!strcmp(format, "jpeg") && !magick && jpeg_edit(in, edit, &out)) {
		send_file(&out);
		return;
	}
	if (magick)
		magick_read(in, &img);
	else
		read_image(in, &img, &movie);

	/* first upright, then the edit; as one step */
	all = (struct edit){ .turn = img.turn };
	if (edit.crop.w) {
		uint32_t w, h;

		edit_size(&all, img.w, img.h, &w, &h);
		if (edit.crop.w > w || edit.crop.h > h ||
		    edit.crop.x > w - edit.crop.w || edit.crop.y > h - edit.crop.h)
			fail(FAIL_BROKEN, "the crop is outside of the image");
		edit_crop(&all, img.w, img.h, edit.crop);
	}
	all.turn = turn_add(all.turn, edit.turn);
	image_edit(&img, all);
	img.turn = (struct turn){ 0 };
	img.exif = exif_for_copy(img.exif, img.w, img.h);

	if (copy) {
		image_to_8_bits(&img);
		color_to_srgb(&img);
		png_write_fast(&img, &out);
		send_file(&out);
		return;
	}
	for (size_t i = 0; i < sizeof(writers) / sizeof(*writers); i++) {
		if (strcmp(format, writers[i].name))
			continue;
		if (!color_fits(img.icc, false) && !(writers[i].gray && image_is_gray(&img)))
			color_to_srgb(&img);
		if (!writers[i].write(&img, &out))
			break;
		send_file(&out);
		return;
	}
	fail(FAIL_NO_WRITER, "this computer can't write %s", format);
}

static void copy_svg(const struct input *in, uint32_t w, uint32_t h)
{
	struct image img = { 0 };
	struct output out = { 0 };
	double full_w, full_h;

	if (!svg_open(in, &full_w, &full_h))
		fail(FAIL_BROKEN, "not a drawing we can read");
	svg_draw(&img, &(struct ask){ .w = w, .h = h, .scale = w / full_w });
	image_from_native(&img);
	png_write_fast(&img, &out);
	send_file(&out);
}

static uint32_t number(const char *text)
{
	char *end;
	unsigned long n = strtoul(text, &end, 10);

	if (*end || end == text || n > INT32_MAX)
		_exit(2);
	return n;
}

int main(int argc, char **argv)
{
	bool saving = argc >= 10 && !strcmp(argv[1], "save"), svg, magick;
	bool viewing = !saving && argc >= 5 && !strcmp(argv[1], "view");
	struct input in = { .save = saving };
	struct edit edit = { 0 };
	struct stat st;
	void *map;

	if ((!saving && !viewing) || fcntl(SOCKET_FD, F_GETFD) < 0) {
		fputs("plainview-codec is started by plainview\n", stderr);
		return 2;
	}
	box_early();
	memory_limit = (uint64_t)sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGESIZE) / 2;

	snprintf(in.ext, sizeof(in.ext), "%s", argv[2]);
	if (viewing) {
		in.fit_w = number(argv[3]);
		in.fit_h = number(argv[4]);
		magick = argc > 5;
	} else {
		edit.crop = (struct rect){ number(argv[4]), number(argv[5]),
					   number(argv[6]), number(argv[7]) };
		edit.turn = (struct turn){ number(argv[8]) % 2, number(argv[9]) % 4 };
		magick = argc > 10;
	}

	if (fstat(IMAGE_FD, &st) || !st.st_size)
		fail(FAIL_BROKEN, "the file is empty");
	map = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, IMAGE_FD, 0);
	if (map == MAP_FAILED)
		fail(FAIL_BROKEN, "%s", strerror(errno));
	in.data = map;
	in.size = st.st_size;

	svg = !magick && is_svg(&in);
	if (!magick) {	/* it locks itself, after it has started the helper */
		if (!svg)
			heif_prepare(&in, saving ? argv[3] : "");
		box_lock(svg ? BOX_FONTS : BOX_PIXELS);
	}
	if (svg && saving)
		copy_svg(&in, edit.crop.w, edit.crop.h);
	else if (svg)
		view_svg(&in);
	else if (saving)
		save(&in, argv[3], edit, magick);
	else
		view(&in, magick);
	return 0;
}
