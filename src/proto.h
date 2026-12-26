/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * What the window (plainview) and the reader (plainview-codec) tell each other.
 *
 * The window never looks inside an image file. For every image it starts one
 * reader, which gets the open file and a socket and then locks itself up: no
 * files, no network, no programs. Pixels come back in sealed shared memory.
 *
 *   plainview-codec view EXT WIDTH HEIGHT [magick]
 *	The image, made smaller to fit WIDTH x HEIGHT if it is bigger. 0 0: never
 *	smaller. Animations and drawings (SVG) stay to answer more asks.
 *   plainview-codec save EXT FORMAT X Y WIDTH HEIGHT MIRROR QUARTER [magick]
 *	The edited image as a file. FORMAT "copy" is a quick PNG for the clipboard.
 *	For SVG, WIDTH and HEIGHT are the size to draw it at.
 *
 * "magick" lets ImageMagick read it, locked up too, for the rare formats.
 */
#ifndef PLAINVIEW_PROTO_H
#define PLAINVIEW_PROTO_H

#include <stdint.h>

#define PROTO_VERSION	1
#define IMAGE_FD	0	/* the file to read */
#define SOCKET_FD	3	/* SOCK_SEQPACKET, one struct per message */
#define MAX_SIDE	30000	/* of pixels to show; cairo stops at 32767 */

enum reply_kind {
	REPLY_PIXELS = 1,	/* cairo's ARGB32, comes with a memfd */
	REPLY_FILE,		/* a finished image file, comes with a memfd */
	REPLY_FAILED,
};

enum reply_flags {
	IS_WHOLE = 1 << 0,	/* the pixels are not made smaller */
	IS_OPAQUE = 1 << 1,
	IS_ANIMATED = 1 << 2,	/* ASK_NEXT gives the next frame */
	IS_VECTOR = 1 << 3,	/* no pixels yet, ASK_DRAW gives some */
	HAS_MORE = 1 << 4,	/* pages, a video ...: it would be lost in a new file */
	IS_DAMAGED = 1 << 5,	/* only a part could be read */
	IS_OTHER = 1 << 6,	/* another format than its name says */
};

enum reason {
	FAIL_BROKEN = 1,
	FAIL_UNKNOWN,		/* not for us; ImageMagick may know it */
	FAIL_NO_MAGICK,		/* ... but it is not installed */
	FAIL_NO_WRITER,		/* this format can't be written here */
};

struct reply {
	uint32_t version, kind, flags, reason;
	double width, height;	/* the whole image, upright */
	uint32_t w, h, stride;	/* the pixels that came along */
	int32_t delay;		/* how long this frame stays, in ms */
	uint64_t size;		/* bytes in the memfd */
	char text[200];		/* what went wrong */
};

enum ask_kind {
	ASK_NEXT = 1,
	ASK_DRAW,
};

/* ASK_DRAW: w x h pixels from x, y of the drawing at this scale. */
struct ask {
	uint32_t kind, w, h, spare;
	double scale, x, y;
};

#endif
