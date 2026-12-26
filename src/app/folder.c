// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * The images of a folder, in the order the file manager shows them.
 *
 * Nemo can send the whole order itself (see README). The others only send the
 * one image that was clicked, so we look up how they sort: for this folder if
 * they remember that, else in general. If nothing is known: by name.
 */
#include <gio/gio.h>
#include <string.h>
#include <sys/xattr.h>

#include "../formats.h"
#include "app.h"

enum by { BY_NAME, BY_SIZE, BY_TYPE, BY_CHANGED, BY_OPENED, BY_CREATED };

struct order {
	enum by by;
	bool reverse, hidden;
};

struct item {
	GFile *file;
	char *name;		/* made for comparing */
	char *type;
	guint64 number;
	bool last;
};

static enum by meaning(const char *word, enum by otherwise)
{
	static const struct {
		const char *word;
		enum by by;
	} words[] = {
		{ "name", BY_NAME }, { "size", BY_SIZE }, { "type", BY_TYPE }, { "mtime", BY_CHANGED },
		{ "date_modified", BY_CHANGED }, { "atime", BY_OPENED }, { "date_accessed", BY_OPENED },
		{ "btime", BY_CREATED }, { "date_created", BY_CREATED },
		/* Thunar */
		{ "THUNAR_COLUMN_NAME", BY_NAME }, { "THUNAR_COLUMN_SIZE", BY_SIZE },
		{ "THUNAR_COLUMN_SIZE_IN_BYTES", BY_SIZE }, { "THUNAR_COLUMN_TYPE", BY_TYPE },
		{ "THUNAR_COLUMN_MIME_TYPE", BY_TYPE }, { "THUNAR_COLUMN_DATE_MODIFIED", BY_CHANGED },
		{ "THUNAR_COLUMN_DATE_ACCESSED", BY_OPENED }, { "THUNAR_COLUMN_DATE_CREATED", BY_CREATED },
		/* Dolphin */
		{ "text", BY_NAME }, { "modificationtime", BY_CHANGED }, { "accesstime", BY_OPENED },
		{ "creationtime", BY_CREATED },
	};

	for (size_t i = 0; word && i < G_N_ELEMENTS(words); i++)
		if (!strcmp(word, words[i].word))
			return words[i].by;
	return otherwise;
}

static char *metadata(GFileInfo *info, const char *program, const char *key)
{
	char *name = g_strdup_printf("metadata::%s-%s", program, key);
	char *value = info ? g_strdup(g_file_info_get_attribute_string(info, name)) : NULL;

	g_free(name);
	return value;
}

/* Reading a key that doesn't exist would end the program: look first. */
static GSettings *settings_with(const char *schema, const char *const *keys)
{
	GSettingsSchemaSource *source = g_settings_schema_source_get_default();
	GSettingsSchema *found = source ? g_settings_schema_source_lookup(source, schema, TRUE) : NULL;
	bool all = found;

	for (; all && *keys; keys++)
		all = g_settings_schema_has_key(found, *keys);
	if (found)
		g_settings_schema_unref(found);
	return all ? g_settings_new(schema) : NULL;
}

/* Nemo, Nautilus and Caja are one family: the same settings under three names. */
static void ask_family(const char *program, const char *schema, GFileInfo *info, struct order *o)
{
	static const char *const keys[] = {
		"default-sort-order", "default-sort-in-reverse-order", "default-folder-viewer", NULL,
	};
	GSettings *settings = settings_with(schema, keys);
	bool list = false;
	char *text;

	if (settings) {
		text = g_settings_get_string(settings, keys[0]);
		o->by = meaning(text, o->by);
		g_free(text);
		o->reverse = g_settings_get_boolean(settings, keys[1]);
		text = g_settings_get_string(settings, keys[2]);
		list = !strcmp(text, "list-view");
		g_free(text);
		g_object_unref(settings);
	}
	settings = settings_with(schema, (const char *const[]){ "show-hidden-files", NULL });
	if (settings) {
		o->hidden = g_settings_get_boolean(settings, "show-hidden-files");
		g_object_unref(settings);
	}
	text = metadata(info, program, list ? "list-view-sort-column" : "icon-view-sort-by");
	o->by = meaning(text, o->by);
	g_free(text);
	text = metadata(info, program, list ? "list-view-sort-reversed" : "icon-view-sort-reversed");
	if (text)
		o->reverse = !strcmp(text, "true");
	g_free(text);
}

/* The value of a setting in Thunar's file. */
static char *thunar_value(const char *text, const char *name)
{
	char *key = g_strdup_printf("name=\"%s\"", name), *value = NULL;
	const char *p = text ? strstr(text, key) : NULL;

	if (p && (p = strstr(p, "value=\"")))
		value = g_strndup(p + 7, strcspn(p + 7, "\""));
	g_free(key);
	return value;
}

static void ask_thunar(GFileInfo *info, struct order *o)
{
	char *path = g_build_filename(g_get_user_config_dir(),
				      "xfce4/xfconf/xfce-perchannel-xml/thunar.xml", NULL);
	char *file = NULL, *text;

	g_file_get_contents(path, &file, NULL, NULL);
	text = thunar_value(file, "last-sort-column");
	o->by = meaning(text, o->by);
	g_free(text);
	text = thunar_value(file, "last-sort-order");
	o->reverse = text && strstr(text, "DESCENDING");
	g_free(text);
	text = thunar_value(file, "last-show-hidden");
	o->hidden = text && !strcmp(text, "true");
	g_free(text);
	g_free(file);
	g_free(path);

	text = metadata(info, "thunar", "sort-column");
	if (text) {
		o->by = meaning(text, o->by);
		g_free(text);
		text = metadata(info, "thunar", "sort-order");
		o->reverse = text && strstr(text, "DESCENDING");
	}
	g_free(text);
}

/* Dolphin keeps it with the folder: as an attribute, or in a hidden file. */
static bool ask_dolphin_folder(const char *folder, struct order *o)
{
	char text[4096], *path;
	GKeyFile *file = g_key_file_new();
	ssize_t n = getxattr(folder, "user.kde.fm.viewproperties#1", text, sizeof(text));
	bool found;

	if (n > 0) {
		found = g_key_file_load_from_data(file, text, n, G_KEY_FILE_NONE, NULL);
	} else {
		path = g_build_filename(folder, ".directory", NULL);
		found = g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL);
		g_free(path);
	}
	found = found && g_key_file_has_group(file, "Dolphin");
	if (found) {
		char *role = g_key_file_get_string(file, "Dolphin", "SortRole", NULL);

		o->by = meaning(role, BY_NAME);
		o->reverse = g_key_file_get_integer(file, "Dolphin", "SortOrder", NULL) == 1;
		g_free(role);
	}
	g_key_file_unref(file);
	return found;
}

static void ask_dolphin(GFile *folder, struct order *o)
{
	char *path = g_file_get_path(folder), *all;

	if (!path || !ask_dolphin_folder(path, o)) {
		all = g_build_filename(g_get_user_data_dir(), "dolphin/view_properties/global", NULL);
		ask_dolphin_folder(all, o);
		g_free(all);
	}
	g_free(path);
}

static struct order find_order(GFile *folder)
{
	struct order o = { BY_NAME, false, false };
	GAppInfo *app = g_app_info_get_default_for_type("inode/directory", FALSE);
	char *id = g_ascii_strdown(app && g_app_info_get_id(app) ? g_app_info_get_id(app) : "", -1);
	GFileInfo *info = g_file_query_info(folder, "metadata::*", G_FILE_QUERY_INFO_NONE, NULL, NULL);

	if (strstr(id, "nautilus"))
		ask_family("nautilus", "org.gnome.nautilus.preferences", info, &o);
	else if (strstr(id, "caja"))
		ask_family("caja", "org.mate.caja.preferences", info, &o);
	else if (strstr(id, "thunar"))
		ask_thunar(info, &o);
	else if (strstr(id, "dolphin"))
		ask_dolphin(folder, &o);
	else
		ask_family("nemo", "org.nemo.preferences", info, &o);
	if (info)
		g_object_unref(info);
	if (app)
		g_object_unref(app);
	g_free(id);
	return o;
}

static int compare(gconstpointer first, gconstpointer second, gpointer data)
{
	const struct item *a = first, *b = second;
	const struct order *o = data;
	int d = 0;

	if (o->by == BY_TYPE)
		d = g_utf8_collate(a->type, b->type);
	else if (o->by != BY_NAME)
		d = (a->number > b->number) - (a->number < b->number);
	if (!d)
		d = a->last - b->last;
	if (!d)
		d = strcmp(a->name, b->name);
	return o->reverse ? -d : d;
}

GPtrArray *folder_images(GFile *folder)
{
	static const char *const numbers[] = {
		[BY_NAME] = "standard::name", [BY_SIZE] = "standard::size",
		[BY_TYPE] = "standard::content-type", [BY_CHANGED] = "time::modified",
		[BY_OPENED] = "time::access", [BY_CREATED] = "time::created",
	};
	struct order order = find_order(folder);
	char *wanted = g_strconcat("standard::name,standard::display-name,standard::type,",
				   numbers[order.by], NULL);
	GFileEnumerator *list = g_file_enumerate_children(folder, wanted, G_FILE_QUERY_INFO_NONE, NULL, NULL);
	GArray *items = g_array_new(FALSE, FALSE, sizeof(struct item));
	GPtrArray *files;
	GFileInfo *info;

	g_free(wanted);
	if (!list) {
		g_array_unref(items);
		return NULL;
	}
	while ((info = g_file_enumerator_next_file(list, NULL, NULL))) {
		const char *name = g_file_info_get_name(info), *dot = strrchr(name, '.');
		const char *shown = g_file_info_get_display_name(info);
		struct item item = { 0 };

		if (g_file_info_get_file_type(info) != G_FILE_TYPE_DIRECTORY && dot && format_of(dot + 1) &&
		    (*name != '.' || order.hidden)) {
			item.file = g_file_get_child(folder, name);
			item.name = g_utf8_collate_key_for_filename(shown ? shown : name, -1);
			item.last = *name == '.' || *name == '#';	/* they put them last */
			if (order.by == BY_TYPE) {
				const char *type = g_file_info_get_content_type(info);

				item.type = type ? g_content_type_get_description(type) : g_strdup("");
			} else if (order.by == BY_SIZE) {
				item.number = g_file_info_get_size(info);
			} else if (order.by != BY_NAME) {
				item.number = g_file_info_get_attribute_uint64(info, numbers[order.by]);
			}
			g_array_append_val(items, item);
		}
		g_object_unref(info);
	}
	g_object_unref(list);

	g_array_sort_with_data(items, compare, &order);
	files = g_ptr_array_new_full(items->len, g_object_unref);
	for (guint i = 0; i < items->len; i++) {
		struct item *item = &g_array_index(items, struct item, i);

		g_ptr_array_add(files, item->file);
		g_free(item->name);
		g_free(item->type);
	}
	g_array_unref(items);
	return files;
}
