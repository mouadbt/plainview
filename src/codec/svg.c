// SPDX-License-Identifier: GPL-3.0-or-later
#include "codec.h"

#ifdef HAVE_RSVG

#include <librsvg/rsvg.h>

static RsvgHandle *drawing;
static double width, height;

bool svg_open(const struct input *in, double *w, double *h)
{
	gboolean has_w, has_h, has_box;
	RsvgLength lw, lh;
	RsvgRectangle box;

	drawing = rsvg_handle_new_from_data(in->data, in->size, NULL);
	if (!drawing)
		return false;
	if (!rsvg_handle_get_intrinsic_size_in_pixels(drawing, &width, &height)) {
		rsvg_handle_get_intrinsic_dimensions(drawing, &has_w, &lw, &has_h, &lh, &has_box, &box);
		width = has_box ? box.width : 512;
		height = has_box ? box.height : 512;
	}
	if (!(width > 0 && height > 0 && width < 1e6 && height < 1e6))
		return false;
	*w = width;
	*h = height;
	return true;
}

void svg_draw(struct image *img, const struct ask *ask)
{
	RsvgRectangle place = { -ask->x, -ask->y, width * ask->scale, height * ask->scale };
	cairo_surface_t *surface;
	cairo_t *cr;

	if (!ask->w || !ask->h || ask->w > MAX_SIDE || ask->h > MAX_SIDE)
		fail(FAIL_BROKEN, "too big to draw");
	image_new(img, ask->w, ask->h, 8);
	surface = cairo_image_surface_create_for_data(img->px, CAIRO_FORMAT_ARGB32, img->w, img->h,
						      img->w * 4);
	cr = cairo_create(surface);
	rsvg_handle_render_document(drawing, cr, &place, NULL);
	cairo_destroy(cr);
	cairo_surface_finish(surface);
	cairo_surface_destroy(surface);
	img->native = true;
}

#else

bool svg_open(const struct input *in, double *w, double *h)
{
	(void)in, (void)w, (void)h;
	return false;
}

void svg_draw(struct image *img, const struct ask *ask)
{
	(void)img, (void)ask;
}

#endif
