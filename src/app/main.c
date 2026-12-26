// SPDX-License-Identifier: GPL-3.0-or-later
#include <string.h>

#include "viewer.h"

static const char help[] =
"plainview FILE... or FOLDER: just the picture, on the background of your terminal.\n"
"\n"
"Left/Right  previous / next image      Wheel, + -  zoom (drag to move)\n"
"f           full screen                0           fit again\n"
"i           show / hide the info       d           the same, for every start\n"
"?           list of commands           b           show / hide its button in the info\n"
"q, Esc      close\n"
"\n"
"r / R       rotate right / left        h / v       mirror sideways / upside down\n"
"c           crop                       Ctrl+Z      undo\n"
"Ctrl+S      save as a new file, NAME-edited (the original stays)\n"
"Ctrl+C      copy the image\n"
"\n"
"Crop: drag the box, its edges or corners, or draw a new one. 1-8 or Tab: shape,\n"
"x: turn the shape, g: grid, arrows: move the box, Esc: cancel. Enter: done, then\n"
"Enter: save as copy, or r: replace the original (the old one goes to the trash).\n"
"\n"
"One file: the arrows go through its folder, sorted like in the file manager.\n"
"More files: through these, in this order.\n"
"Colors and settings: ~/.config/plainview.conf\n";

int main(int argc, char **argv)
{
	GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref), *folder;
	bool options = true, one;
	struct viewer *v;

	for (int i = 1; i < argc; i++) {
		if (options && (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help"))) {
			fputs(help, stdout);
			return 0;
		} else if (options && !strcmp(argv[i], "--version")) {
			puts("plainview " VERSION);
			return 0;
		} else if (options && !strcmp(argv[i], "--")) {
			options = false;
		} else {
			g_ptr_array_add(files, g_file_new_for_commandline_arg(argv[i]));
		}
	}
	if (!files->len) {
		fputs(help, stderr);
		return 2;
	}

	/* the name of the window for window managers, and of our .desktop file for Wayland */
	g_set_prgname("plainview");
	if (!gtk_init_check(&argc, &argv)) {
		fputs("plainview: there is no screen to show it on\n", stderr);
		return 1;
	}
	gdk_set_program_class("plainview");	/* GTK has just made it "Plainview" */

	one = files->len == 1;
	if (one && g_file_query_file_type(files->pdata[0], G_FILE_QUERY_INFO_NONE, NULL) ==
		   G_FILE_TYPE_DIRECTORY) {
		folder = folder_images(files->pdata[0]);
		if (!folder || !folder->len) {
			fputs("no images in this folder\n", stderr);
			return 1;
		}
		g_ptr_array_unref(files);
		files = folder;
		one = false;
	}
	v = viewer_new(files, 0);
	if (one) {	/* it is loading already; meanwhile look around it */
		GFile *file = files->pdata[0], *parent = g_file_get_parent(file);

		folder = parent ? folder_images(parent) : NULL;
		for (guint i = 0; folder && i < folder->len; i++)
			if (g_file_equal(folder->pdata[i], file)) {
				viewer_more(v, g_ptr_array_ref(folder), i);
				break;
			}
		if (folder)
			g_ptr_array_unref(folder);
		if (parent)
			g_object_unref(parent);
	}
	gtk_widget_show_all(v->window);
	gtk_main();
	return 0;
}
