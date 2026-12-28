#include "editor/selection_content.h"

#define BERESTA_TYPE_SELECTION_CONTENT (beresta_selection_content_get_type())
G_DECLARE_FINAL_TYPE(BerestaSelectionContent, beresta_selection_content, BERESTA, SELECTION_CONTENT, GdkContentProvider)

struct _BerestaSelectionContent {
	GdkContentProvider parent_instance;
	GWeakRef buffer;
};

G_DEFINE_FINAL_TYPE(BerestaSelectionContent, beresta_selection_content, GDK_TYPE_CONTENT_PROVIDER)

char *beresta_selection_text(GtkTextBuffer *buffer) {
	GtkTextIter s, e;
	return gtk_text_buffer_get_selection_bounds(buffer, &s, &e) ? gtk_text_buffer_get_text(buffer, &s, &e, TRUE) : NULL;
}

static GdkContentFormats *beresta_selection_content_ref_formats(GdkContentProvider *provider) {
	return gdk_content_formats_new_for_gtype(G_TYPE_STRING);
}

static gboolean beresta_selection_content_get_value(GdkContentProvider *provider, GValue *value, GError **error) {
	if (!G_VALUE_HOLDS(value, G_TYPE_STRING))
		return GDK_CONTENT_PROVIDER_CLASS(beresta_selection_content_parent_class)->get_value(provider, value, error);
	g_autoptr(GtkTextBuffer) buffer = g_weak_ref_get(&BERESTA_SELECTION_CONTENT(provider)->buffer);
	char *text						= buffer ? beresta_selection_text(buffer) : NULL;
	g_value_take_string(value, text ? text : g_strdup(""));
	return TRUE;
}

static void beresta_selection_content_finalize(GObject *obj) {
	g_weak_ref_clear(&BERESTA_SELECTION_CONTENT(obj)->buffer);
	G_OBJECT_CLASS(beresta_selection_content_parent_class)->finalize(obj);
}

static void beresta_selection_content_class_init(BerestaSelectionContentClass *klass) {
	G_OBJECT_CLASS(klass)->finalize				   = beresta_selection_content_finalize;
	GDK_CONTENT_PROVIDER_CLASS(klass)->ref_formats = beresta_selection_content_ref_formats;
	GDK_CONTENT_PROVIDER_CLASS(klass)->get_value   = beresta_selection_content_get_value;
}

static void beresta_selection_content_init(BerestaSelectionContent *self) { g_weak_ref_init(&self->buffer, NULL); }

GdkContentProvider *beresta_selection_content_new(GtkTextBuffer *buffer) {
	BerestaSelectionContent *self = g_object_new(BERESTA_TYPE_SELECTION_CONTENT, NULL);
	g_weak_ref_set(&self->buffer, buffer);
	return GDK_CONTENT_PROVIDER(self);
}
