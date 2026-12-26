// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Colors and settings.
 *
 * The background is the one of the terminal, so an image looks as if it was
 * opened in it. Everything can be set in ~/.config/plainview.conf:
 *
 *   [plainview]
 *   show_info=true
 *   show_commands=true
 *   background=#1a1b26
 *   opacity=0.9
 *   accent=#b2b6fe            or any other color of the table below
 *   colors=~/some/theme.json  a file that names many of them at once
 */
#include <string.h>

#include "app.h"

#define GROUP "plainview"

static const struct {
	const char *name, *value;
	size_t at;
} palette[] = {
	{ "background", "#000000", offsetof(struct look, background) },
	{ "card", "#181922", offsetof(struct look, card) },
	{ "card_hi", "#22232e", offsetof(struct look, card_hi) },
	{ "card_top", "#2f303e", offsetof(struct look, card_top) },
	{ "text", "#eaeaf2", offsetof(struct look, text) },
	{ "sub", "#a8aab9", offsetof(struct look, sub) },
	{ "accent", "#b2b6fe", offsetof(struct look, accent) },
	{ "on_accent", "#111125", offsetof(struct look, on_accent) },
	{ "main", "#3d3e74", offsetof(struct look, main) },
	{ "on_main", "#e3e6fe", offsetof(struct look, on_main) },
	{ "soft", "#35374d", offsetof(struct look, soft) },
	{ "on_soft", "#dee0f3", offsetof(struct look, on_soft) },
	{ "red", "#f2849a", offsetof(struct look, red) },
};

/* section NULL: the key means the same everywhere in the file */
static const struct terminal {
	const char *name, *file;
	const char *color_section, *color, *opacity_section, *opacity, *include;
	const char *usual;	/* the background if nothing is set */
} terminals[] = {
	{ "kitty", "kitty/kitty.conf", NULL, "background", NULL, "background_opacity", "include", "#000000" },
	{ "foot", "foot/foot.ini", NULL, "background", NULL, "alpha", "include", "#242424" },
	{ "alacritty", "alacritty/alacritty.toml", "colors.primary", "background", "window", "opacity", NULL, "#181818" },
	{ "ghostty", "ghostty/config", NULL, "background", NULL, "background-opacity", "config-file", "#282c34" },
};

static GPtrArray *files;	/* all that were read, to watch them */

struct color mix(struct color a, struct color b, double t)
{
	return (struct color){ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t };
}

/* #rgb, #rrggbb, or without the # */
static bool parse_color(const char *text, struct color *color)
{
	guint64 v;
	size_t n;

	text += *text == '#';
	n = strspn(text, "0123456789abcdefABCDEF");
	if ((n != 6 && n != 3) || g_ascii_isalnum(text[n]))
		return false;
	v = g_ascii_strtoull(text, NULL, 16);
	if (n == 3)
		*color = (struct color){ (v >> 8) / 15., (v >> 4 & 15) / 15., (v & 15) / 15. };
	else
		*color = (struct color){ (v >> 16) / 255., (v >> 8 & 255) / 255., (v & 255) / 255. };
	return true;
}

static char *config_path(const char *name)
{
	return g_build_filename(g_get_user_config_dir(), name, NULL);
}

/* ~ is our home; other names start at the folder of `from` */
static char *resolve(const char *name, const char *from)
{
	char *folder, *path;

	if (name[0] == '~' && name[1] == '/')
		return g_build_filename(g_get_home_dir(), name + 2, NULL);
	if (g_path_is_absolute(name) || !from)
		return g_strdup(name);
	folder = g_path_get_dirname(from);
	path = g_build_filename(folder, name, NULL);
	g_free(folder);
	return path;
}

static char *read_file(const char *path)
{
	char *text = NULL;

	for (guint i = 0; i < files->len; i++)
		if (!strcmp(files->pdata[i], path))
			return NULL;	/* it includes itself */
	g_ptr_array_add(files, g_strdup(path));
	g_file_get_contents(path, &text, NULL, NULL);
	return text;
}

static void add_opacity(struct look *look, const char *value)
{
	double v = g_ascii_strtod(value, NULL);

	if (*value >= '0' && *value <= '9' && v >= 0 && v <= 1)
		look->opacity = v;
}

/* "key value" or "key = value", with or without quotes and sections: good for all of them. */
static bool read_terminal(const struct terminal *t, const char *path, struct look *look)
{
	char *text = read_file(path), *section = g_strdup("");
	char **lines;

	if (!text) {
		g_free(section);
		return false;
	}
	lines = g_strsplit(text, "\n", -1);
	for (char **l = lines; *l; l++) {
		char *key = g_strstrip(*l), *value;
		size_t n;

		if (*key == '[') {
			g_free(section);
			section = g_strndup(key + 1, strcspn(key + 1, "]"));
			continue;
		}
		n = strcspn(key, " \t=");
		value = key + n + strspn(key + n, " \t=\"'");
		key[n] = 0;
		value[strcspn(value, "\"'")] = 0;
		if (!strcmp(key, t->color) && (!t->color_section || !strcmp(section, t->color_section))) {
			parse_color(value, &look->background);
		} else if (!strcmp(key, t->opacity) &&
			   (!t->opacity_section || !strcmp(section, t->opacity_section))) {
			add_opacity(look, value);
		} else if (t->include && !strcmp(key, t->include) && *value) {
			char *more = resolve(value + (*value == '?'), path);

			read_terminal(t, more, look);
			g_free(more);
		}
	}
	g_strfreev(lines);
	g_free(section);
	g_free(text);
	return true;
}

/* The terminal we were started from, else the usual one, else any that is set up. */
static void read_terminals(struct look *look)
{
	const char *hints[] = { g_getenv("TERM"), g_getenv("TERMINAL") };
	bool done = false;

	for (int round = 0; round < 3 && !done; round++)
		for (size_t i = 0; i < G_N_ELEMENTS(terminals) && !done; i++) {
			const struct terminal *t = &terminals[i];
			struct color old = look->background;
			char *path;

			if (round < 2 && !(hints[round] && strstr(hints[round], t->name)))
				continue;
			parse_color(t->usual, &look->background);
			path = config_path(t->file);
			done = read_terminal(t, path, look);
			g_free(path);
			if (!done)
				look->background = old;
		}
}

/* Finds "name": "#value" in any file that looks a bit like that. */
static void read_colors(const char *path, struct look *look)
{
	char *text = read_file(path);

	for (size_t i = 0; text && i < G_N_ELEMENTS(palette); i++) {
		size_t n = strlen(palette[i].name);

		for (const char *p = text; (p = strstr(p, palette[i].name)); p += n) {
			const char *value = p + n + strspn(p + n, " \t\"':=");

			if (value == p + n || (p > text && (g_ascii_isalnum(p[-1]) || strchr("_-", p[-1]))))
				continue;	/* part of a longer name */
			parse_color(value, (struct color *)((char *)look + palette[i].at));
		}
	}
	g_free(text);
}

/* No file is fine, it is all defaults. A file with a mistake in it is an error. */
static GKeyFile *read_settings(GError **error)
{
	GKeyFile *file = g_key_file_new();
	char *path = config_path("plainview.conf");
	GError *failed = NULL;

	g_key_file_load_from_file(file, path, G_KEY_FILE_KEEP_COMMENTS, &failed);
	if (failed && !g_error_matches(failed, G_FILE_ERROR, G_FILE_ERROR_NOENT))
		g_propagate_error(error, failed);
	else
		g_clear_error(&failed);
	g_free(path);
	return file;
}

void look_read(struct look *look)
{
	GKeyFile *settings = read_settings(NULL);
	char *value;

	if (files)
		g_ptr_array_unref(files);
	files = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(files, config_path("plainview.conf"));

	look->opacity = 1;
	for (size_t i = 0; i < G_N_ELEMENTS(palette); i++)
		parse_color(palette[i].value, (struct color *)((char *)look + palette[i].at));
	read_terminals(look);
	value = g_key_file_get_string(settings, GROUP, "colors", NULL);
	if (value) {
		char *path = resolve(value, files->pdata[0]);

		read_colors(path, look);
		g_free(path);
		g_free(value);
	}
	for (size_t i = 0; i < G_N_ELEMENTS(palette); i++) {
		value = g_key_file_get_string(settings, GROUP, palette[i].name, NULL);
		if (value)
			parse_color(value, (struct color *)((char *)look + palette[i].at));
		g_free(value);
	}
	value = g_key_file_get_string(settings, GROUP, "opacity", NULL);
	if (value)
		add_opacity(look, value);
	g_free(value);
	g_key_file_unref(settings);
}

struct watch {
	void (*changed)(gpointer data);
	gpointer data;
};

static void on_change(GFileMonitor *monitor, GFile *file, GFile *other, GFileMonitorEvent event,
		      gpointer data)
{
	struct watch *w = data;

	(void)monitor, (void)file, (void)other, (void)event;
	w->changed(w->data);
}

/* After look_read(). For as long as we run. */
void look_watch(void (*changed)(gpointer data), gpointer data)
{
	static struct watch watch;

	watch = (struct watch){ changed, data };
	for (guint i = 0; i < files->len; i++) {
		GFile *file = g_file_new_for_path(files->pdata[i]);
		GFileMonitor *monitor = g_file_monitor_file(file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);

		if (monitor)
			g_signal_connect(monitor, "changed", G_CALLBACK(on_change), &watch);
		g_object_unref(file);
	}
}

/* --- settings --- */

bool setting(const char *name)
{
	GKeyFile *file = read_settings(NULL);
	GError *error = NULL;
	bool on = g_key_file_get_boolean(file, GROUP, name, &error);

	if (error) {	/* not there, or not readable */
		on = true;
		g_error_free(error);
	}
	g_key_file_unref(file);
	return on;
}

/* Read again first: another window may have changed it, or a person. */
bool setting_flip(const char *name, bool *now, GError **error)
{
	GError *failed = NULL;
	GKeyFile *file = read_settings(&failed);
	char *path, *real, *text, *folder;
	size_t size;
	bool on = !setting(name), done;

	if (failed) {	/* writing it now would throw away what is in there */
		g_propagate_error(error, failed);
		g_key_file_unref(file);
		return false;
	}
	path = config_path("plainview.conf");
	real = realpath(path, NULL);
	g_key_file_set_boolean(file, GROUP, name, on);
	text = g_key_file_to_data(file, &size, NULL);
	folder = g_path_get_dirname(path);
	g_mkdir_with_parents(folder, 0700);
	/* it may be a link into somebody's dotfiles: write there */
	done = g_file_set_contents(real ? real : path, text, size, error);
	if (done)
		*now = on;
	g_free(folder);
	g_free(text);
	free(real);
	g_free(path);
	g_key_file_unref(file);
	return done;
}
