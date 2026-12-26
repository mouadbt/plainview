/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What viewer.c (what happens) and screen.c (what it looks like) share. */
#ifndef PLAINVIEW_VIEWER_H
#define PLAINVIEW_VIEWER_H

#include "../formats.h"
#include "app.h"

enum command {
	NOTHING, PREV, NEXT, ZOOM_IN, ZOOM_OUT, FIT, FULL, INFO, INFO_START, HIDE_BUTTON,
	RIGHT, LEFT, MIRROR, FLIP, CROP, UNDO, SAVE, COPY, CLOSE,
	HELP, KEEP, REPLACE, COMMANDS,
};

/* the crop bar; the first ones are the shapes */
enum button {
	CANCEL = CROP_SHAPES, TURN, GRID, DONE, BUTTONS,
	BESIDE,			/* on the bar, but not on a button */
	NOWHERE,
};

enum part { PART_NAME, PART_PIXELS, PART_BYTES, PART_DATE, PART_NUMBER, PART_COMMANDS, PARTS };

enum anims {
	A_PLACE, A_BOX, A_INFO, A_LIFT, A_HELP, A_CORNER, A_HELP_TONE, A_HELP_HOVER, A_NOTE,
	A_NOTE_WIDTH, A_ASK, A_BAR,
	A_LINE, A_HOVER = A_LINE + COMMANDS, A_TONE = A_HOVER + BUTTONS, A_LEFT = A_TONE + BUTTONS,
	A_RIGHT = A_LEFT + BUTTONS, ANIMS = A_RIGHT + BUTTONS,
};

/* One image of the list, while it or a neighbour is on the screen. */
struct picture {
	int refs;
	struct viewer *v;
	unsigned index;
	GFile *file;
	const struct format *format;	/* NULL: a name that says nothing */
	char *path;			/* NULL: on a phone or a server */
	char ext[16];
	int fd;				/* stays open: what we show is what we save */
	struct stat stamp;

	enum { LOADING, READY, FAILED } state;
	char *error;
	char *first_error;		/* before ImageMagick was asked */
	bool magick;

	double w, h;			/* upright, without edits */
	unsigned flags;			/* enum reply_flags */
	cairo_surface_t *preview;	/* as many pixels as the screen has */
	cairo_surface_t *full;		/* all of them; only when we zoom in */
	struct reader *reader, *full_reader;

	int delay;			/* animation: how long this frame stays */
	guint timer;
	struct ask drawn, asked;	/* drawing: what `preview` shows, what comes next */
	bool drawing;
};

struct step {				/* one edit */
	bool crop;
	struct rect rect;
	struct turn turn;
};

struct edits {
	GArray *steps, *saved;		/* saved NULL: never */
	bool busy;			/* the original is being replaced */
};

struct spot {				/* something to click */
	enum command command;
	double x, y, w, h;
};

struct place {				/* of the image in the window */
	double x, y, k;
};

struct viewer {
	GtkWidget *window, *area;
	GPtrArray *files;
	unsigned index;
	struct picture *near[3];	/* this one, the next, the one before */
	struct picture *pic;		/* on the screen; not yet the current one while that loads */
	int screen_w, screen_h;		/* in real pixels */
	GHashTable *edits;		/* index: struct edits */
	struct edit edit;		/* all steps of pic in one */
	double w, h;			/* of pic, with the edits */

	double zoom, x, y;		/* zoom 0: fit */
	bool info, button;		/* the strip; its "? Commands" */
	bool info_on_start;
	bool help, ask;			/* the lists: commands; how to save a crop */
	bool warned, clip;		/* clip: another program can still ask for what we copied */
	bool closing, gone;		/* the window goes when nothing is left to do; it went */
	bool ended;			/* by a signal: don't stay for anything but files */
	int jobs, saving, writing;	/* all; those that make a file; those that are on the disk now */
	guint signals[3];

	char *note, *last_note;		/* a message, and the one that leaves */
	const char *note_icon;
	guint note_timer;

	bool cropping, crop_seen, last_frame;	/* seen: the bar can still be on its way out */
	struct crop crop;
	struct place place_from;
	struct box box_from;
	bool placing, boxing;		/* the two above mean something */

	enum { NO_DRAG, PAN, MOVE_BOX, NEW_BOX, PULL_BOX } drag;
	struct box drag_box;
	struct side drag_side;
	double drag_x, drag_y;
	enum command hover;
	enum button hover_button, pressed;

	struct look look;
	struct pen pen;
	struct anim anims[ANIMS];
	guint tick;
	struct spot spots[COMMANDS];
	int spot_count;
	struct spot card;		/* the open list; w 0: none */
	char last_parts[PARTS][300];

	cairo_surface_t *layer;		/* the image as it was drawn last */
	struct {
		cairo_surface_t *source;
		struct edit edit;
		double x, y, k;
		int w, h, factor;
	} layer_key;
};

/* screen.c */
void screen_draw(struct viewer *v, cairo_t *cr);
void screen_size(struct viewer *v, double *w, double *h);
double screen_scale(struct viewer *v);
struct place screen_place(struct viewer *v);
struct box screen_box(struct viewer *v);
enum command screen_spot(struct viewer *v, double x, double y);
enum button screen_button(struct viewer *v, double x, double y);
bool screen_on_card(struct viewer *v, double x, double y);
void screen_forget(struct viewer *v);

/* picture.c */
struct picture *picture_new(struct viewer *v, unsigned index);
void picture_open(struct picture *p);
struct picture *picture_ref(struct picture *p);
void picture_unref(struct picture *p);
void picture_play(struct picture *p);
void picture_need_full(struct picture *p);
void picture_rest(struct picture *p);
void picture_need_drawing(struct picture *p, const struct ask *ask);

/* save.c */
void save_start(struct viewer *v, struct picture *p, GArray *steps, struct edit edit, bool replace);
const char *save_can_replace(struct picture *p);
void save_copy_to_clipboard(struct viewer *v);
void viewer_maybe_quit(struct viewer *v);

/* input.c */
void input_connect(struct viewer *v);

/* viewer.c */
struct viewer *viewer_new(GPtrArray *files, unsigned index);	/* takes the list */
void viewer_more(struct viewer *v, GPtrArray *files, unsigned index);
void viewer_say(struct viewer *v, const char *icon, const char *format, ...) G_GNUC_PRINTF(3, 4);
void viewer_cursor(struct viewer *v, const char *name);
void viewer_go(struct viewer *v, int index);
void viewer_picture_done(struct viewer *v, struct picture *p);
void viewer_saved(struct viewer *v, unsigned index, GArray *steps, bool replaced, const char *path,
		  const char *error);
void viewer_zoom(struct viewer *v, double factor, double x, double y);	/* x, y: from the middle */
void viewer_reshape(struct viewer *v, int shape, bool turned);
void viewer_finish_crop(struct viewer *v);
void viewer_end_crop(struct viewer *v, bool apply);
void viewer_help(struct viewer *v, bool on);
bool viewer_can(struct viewer *v, enum command command);
void viewer_run(struct viewer *v, enum command command);
void viewer_close(struct viewer *v);

#endif
