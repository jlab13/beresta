#include "notelist/note_files.h"

#include <string.h>

#include "notelist/note_format.h"

gboolean beresta_note_list_export_note(BerestaLibrary *library, const char *id, GFile *file, GError **error) {
	g_autofree char *text = beresta_library_note_text(library, id, error);
	return text && g_file_replace_contents(file, text, strlen(text), NULL, FALSE, G_FILE_CREATE_NONE, NULL, NULL, error);
}

// a new file only: the name was picked so that nothing is there
static gboolean write_new(BerestaLibrary *library, const char *id, GFile *file, GError **error) {
	g_autofree char *text = beresta_library_note_text(library, id, error);
	if (!text)
		return FALSE;
	g_autoptr(GFileOutputStream) out = g_file_create(file, G_FILE_CREATE_NONE, NULL, error);
	return out && g_output_stream_write_all(G_OUTPUT_STREAM(out), text, strlen(text), NULL, NULL, error) &&
		   g_output_stream_close(G_OUTPUT_STREAM(out), NULL, error);
}

gboolean beresta_note_list_export_notes(BerestaLibrary *library, const char *const *ids, GFile *dir, GError **error) {
	g_autoptr(GHashTable) used = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	gboolean ok				   = TRUE;
	for (const char *const *id = ids; id && *id; id++) {
		g_autoptr(BerestaNote) note = beresta_library_note(library, *id);
		if (!note)
			continue;
		g_autofree char *wanted = beresta_note_list_file_name(note->title);
		g_autofree char *name	= beresta_note_list_unique_name(dir, wanted, used);
		g_autoptr(GFile) file	= g_file_get_child(dir, name);
		g_autoptr(GError) e		= NULL;
		if (!write_new(library, *id, file, &e)) {
			if (ok)
				g_propagate_error(error, g_steal_pointer(&e));
			ok = FALSE;
		}
	}
	return ok;
}

GPtrArray *beresta_note_list_import_files(BerestaLibrary *library, GListModel *files, const char *folder, GError **error) {
	GPtrArray *made = g_ptr_array_new_with_free_func(g_free);
	GError *first	= NULL;
	for (guint i = 0; i < g_list_model_get_n_items(files); i++) {
		g_autoptr(GFile) file = g_list_model_get_item(files, i);
		g_autofree char *data = NULL;
		gsize len			  = 0;
		g_autoptr(GError) e	  = NULL;
		if (!g_file_load_contents(file, NULL, &data, &len, NULL, &e)) {
			if (!first)
				first = g_steal_pointer(&e);
			continue;
		}
		g_autofree char *text = beresta_note_list_decode_text(data, len);
		char *id			  = beresta_library_create_note(library, folder, text, &e);
		if (id)
			g_ptr_array_add(made, id);
		else if (!first)
			first = g_steal_pointer(&e);
	}
	if (first)
		g_propagate_error(error, first);
	return made;
}
