/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAINVIEW_APP_H
#define PLAINVIEW_APP_H

#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/stat.h>

#include "../proto.h"
#include "../turn.h"

/* --- theme.c: colors and settings --- */

struct color {
	double r, g, b;
};

struct look {
	double opacity;
	struct color background, card, card_hi, card_top, text, sub, accent, on_accent,
		     main, on_main, soft, on_soft, red;
};

void look_read(struct look *look);
void look_watch(void (*changed)(gpointer data), gpointer data);
struct color mix(struct color a, struct color b, double t);
bool setting(const char *name);		/* on, unless the file says no */
bool setting_flip(const char *name, bool *now, GError **error);

/* --- folder.c: the images of a folder, in the order of the file manager --- */

GPtrArray *folder_images(GFile *folder);	/* of GFile; NULL: can't be read */

/* --- reader.c: the locked-up process that opens an image --- */

struct reader;

/* Every answer. NULL: it ended, by itself or not; the reader is gone after that. */
typedef void reader_func(const struct reply *reply, int fd, gpointer data);

struct reader *reader_start(int image, const char *const *arguments, reader_func *func, gpointer data);
void reader_ask(struct reader *reader, const struct ask *ask);
void reader_stop(struct reader *reader);	/* no more answers */
void reader_limit(struct reader *reader, unsigned seconds);	/* then it counts as broken */
bool reader_sealed(int fd, uint64_t size);	/* can this memory be used without danger? */
cairo_surface_t *reader_surface(const struct reply *reply, int fd);	/* NULL: not what it should be */
void complain(const char *format, ...) G_GNUC_PRINTF(1, 2);	/* in the terminal */

/* --- file.c: writing, without ever losing a file --- */

struct target {
	char *path;		/* of the original; NULL: not a normal file */
	char *name;		/* what the original is called */
	const char *suffix;	/* for the copy; NULL: as the original */
	struct stat stamp;	/* the original, as we read it */
};

bool same_file(const struct stat *a, const struct stat *b);
char *file_save_copy(const struct target *t, int data, uint64_t size, GError **error);
char *file_replace(const struct target *t, int data, uint64_t size, GError **error);

/* --- crop.c: the crop box, in image pixels --- */

#define CROP_SHAPES	8
#define CROP_GRIDS	3

struct box {
	double x0, y0, x1, y1;
};

struct crop {
	double w, h;		/* the image */
	struct box box;		/* always inside of it */
	int shape, grid;
	bool tall;
};

struct side {			/* -1, 0 or 1: which edge or corner */
	int x, y;
};

void crop_begin(struct crop *c, double w, double h);
const char *crop_label(const struct crop *c, int shape);
double crop_ratio(const struct crop *c);		/* 0: free */
int crop_lines(const struct crop *c);			/* of the grid: 3, 9, 0 */
void crop_choose(struct crop *c, int shape, bool turn);
void crop_move(struct crop *c, struct box from, double dx, double dy);
bool crop_grab(const struct crop *c, double x, double y, double near, struct side *side);
void crop_resize(struct crop *c, struct box from, struct side side, double x, double y);
struct rect crop_pixels(const struct crop *c);

/* --- draw.c: shapes, text, motion --- */

/* Every gap, padding and margin is one of these. */
enum { SEAM = 2, XS = 4, SM = 8, MD = 12, LG = 16, XL = 24 };
enum {
	BUTTON = 40,			/* crop bar: buttons, with SM around them */
	BAR = BUTTON + 2 * SM,
	READOUT = 36,			/* info and messages */
	TAG = 28,			/* size on the crop box */
	ROW = 36,			/* a line of the commands list */
	INNER = 4,			/* corners where two parts of a group touch */
};

struct motion {
	double ms;
	double curve[4];
};

/* Only what moves or changes shape overshoots. */
extern const struct motion SPRING, MORPH, FADE, LEAVE;

struct anim {
	double from, to;
	gint64 begin;
	const struct motion *motion;
};

struct pen {				/* what drawing needs to know */
	cairo_t *cr;
	GtkWidget *widget;
	double cap;			/* height of a capital, for text of size 1 */
	gint64 now;
	bool animate, moving;		/* moving: draw the next frame, too */
};

double anim_now(struct pen *p, struct anim *a);
double anim_toward(struct pen *p, struct anim *a, double goal, const struct motion *motion);
void anim_start(struct pen *p, struct anim *a, const struct motion *motion);

void pen_measure(struct pen *p);
void pen_color(struct pen *p, struct color c, double alpha);
void pen_shape(struct pen *p, double x, double y, double w, double h, double left, double right);
double pen_width(struct pen *p, const char *text, double size, int weight, bool steady);
void pen_text(struct pen *p, const char *text, double x, double middle, double size, int weight,
	      struct color c, double alpha, double width, bool steady);
void pen_icon(struct pen *p, const char *name, double x, double y, double size, struct color c,
	      double alpha);

#endif
