#include "editor/find_bar.h"

#include "core/i18n.h"

struct _BerestaFindBar {
	GtkWidget parent_instance;
	GtkTextView *view;	   // weak: the editor owns both
	GtkTextBuffer *buffer; // a reference: the view may go first
	GtkSourceSearchSettings *settings;
	GtkSourceSearchContext *context;
	GtkSearchBar *bar;
	GtkSearchEntry *entry;
	GtkLabel *count;
	GtkWidget *replace_row;
	GtkEntry *replacement;
	GtkWidget *replace_button, *replace_all_button;
	BerestaReplaceFunc replace;
	gpointer replace_data;
	gboolean editable;
	gboolean closing;
};

G_DEFINE_FINAL_TYPE(BerestaFindBar, beresta_find_bar, GTK_TYPE_WIDGET)

enum { SIGNAL_CLOSED, SIGNAL_REPLACE_BEGIN, SIGNAL_REPLACE_END, N_SIGNALS };
static guint signals[N_SIGNALS];


/* ==== matches ==== */

static void update_count(BerestaFindBar *self) {
	const char *text = gtk_source_search_settings_get_search_text(self->settings);
	const int count	 = gtk_source_search_context_get_occurrences_count(self->context);
	if (!text || !*text || count < 0) {
		gtk_label_set_text(self->count, "");
		gtk_widget_remove_css_class(GTK_WIDGET(self->entry), "error");
		return;
	}
	GtkTextBuffer *buffer = self->buffer;
	GtkTextIter s, e;
	gtk_text_buffer_get_selection_bounds(buffer, &s, &e);
	const int at		   = MAX(gtk_source_search_context_get_occurrence_position(self->context, &s, &e), 0);
	g_autofree char *label = g_strdup_printf(C_("Editor", "%d of %d"), at, count);
	gtk_label_set_text(self->count, label);
	if (count == 0)
		gtk_widget_add_css_class(GTK_WIDGET(self->entry), "error");
	else
		gtk_widget_remove_css_class(GTK_WIDGET(self->entry), "error");
}

static void on_occurrences(GObject *obj, GParamSpec *pspec, BerestaFindBar *self) { update_count(self); }

static void on_mark_set(GtkTextBuffer *buffer, GtkTextIter *iter, GtkTextMark *mark, BerestaFindBar *self) {
	if (mark == gtk_text_buffer_get_insert(buffer) && gtk_search_bar_get_search_mode(self->bar))
		update_count(self);
}

static gboolean find_from(BerestaFindBar *self, gboolean backward, gboolean from_start) {
	const char *text = gtk_source_search_settings_get_search_text(self->settings);
	if (!text || !*text)
		return FALSE;
	GtkTextBuffer *buffer = self->buffer;
	GtkTextIter s, e, ms, me;
	gtk_text_buffer_get_selection_bounds(buffer, &s, &e);
	gboolean wrapped = FALSE, found;
	if (backward)
		found = gtk_source_search_context_backward(self->context, &s, &ms, &me, &wrapped);
	else
		found = gtk_source_search_context_forward(self->context, from_start ? &s : &e, &ms, &me, &wrapped);
	if (!found)
		return FALSE;
	gtk_text_buffer_select_range(buffer, &ms, &me);
	gtk_text_view_scroll_to_mark(self->view, gtk_text_buffer_get_insert(buffer), 0.1, FALSE, 0, 0);
	update_count(self);
	return TRUE;
}

gboolean beresta_find_bar_find(BerestaFindBar *self, gboolean backward) { return find_from(self, backward, FALSE); }


/* ==== the field and the buttons ==== */

static void on_search_changed(GtkSearchEntry *entry, BerestaFindBar *self) {
	const char *text = gtk_editable_get_text(GTK_EDITABLE(entry));
	gtk_source_search_settings_set_search_text(self->settings, *text ? text : NULL);
	// incremental: the first match from where the selection starts
	if (*text && gtk_search_bar_get_search_mode(self->bar))
		find_from(self, FALSE, TRUE);
	update_count(self);
}

static void on_activate(GtkSearchEntry *entry, BerestaFindBar *self) { beresta_find_bar_find(self, FALSE); }

static void on_next(GtkWidget *widget, BerestaFindBar *self) { beresta_find_bar_find(self, FALSE); }

static void on_previous(GtkWidget *widget, BerestaFindBar *self) { beresta_find_bar_find(self, TRUE); }

static void on_stop(GtkSearchEntry *entry, BerestaFindBar *self) { beresta_find_bar_close(self); }

static void on_replace(GtkWidget *button, BerestaFindBar *self) {
	if (!self->editable)
		return;
	GtkTextBuffer *buffer = self->buffer;
	GtkTextIter s, e;
	gtk_text_buffer_get_selection_bounds(buffer, &s, &e);
	// the selected match goes; else the next one is selected first
	if (gtk_source_search_context_get_occurrence_position(self->context, &s, &e) <= 0) {
		beresta_find_bar_find(self, FALSE);
		return;
	}
	const char *with = gtk_editable_get_text(GTK_EDITABLE(self->replacement));
	g_signal_emit(self, signals[SIGNAL_REPLACE_BEGIN], 0);
	gboolean ok = FALSE;
	if (self->replace)
		self->replace(self->replace_data, gtk_text_iter_get_offset(&s), gtk_text_iter_get_offset(&e), with);
	else
		ok = gtk_source_search_context_replace(self->context, &s, &e, with, -1, NULL);
	g_signal_emit(self, signals[SIGNAL_REPLACE_END], 0);
	if (ok)
		gtk_text_buffer_place_cursor(buffer, &e);
	if (ok || self->replace)
		beresta_find_bar_find(self, FALSE);
}

static void replace_all(BerestaFindBar *self, const char *with) {
	g_autoptr(GArray) found = g_array_new(FALSE, FALSE, sizeof(int[2]));
	GtkTextIter at, s, e;
	gboolean wrapped = FALSE;
	gtk_text_buffer_get_start_iter(self->buffer, &at);
	while (gtk_source_search_context_forward(self->context, &at, &s, &e, &wrapped) && !wrapped) {
		const int match[2] = {gtk_text_iter_get_offset(&s), gtk_text_iter_get_offset(&e)};
		g_array_append_val(found, match);
		at = e;
	}
	// the last first: the places of the others stay
	for (guint i = found->len; i-- > 0;) {
		const int *match = (const int *)found->data + 2 * i;
		if (!self->replace(self->replace_data, match[0], match[1], with))
			break;
	}
}

static void on_replace_all(GtkWidget *button, BerestaFindBar *self) {
	if (!self->editable)
		return;
	const char *with = gtk_editable_get_text(GTK_EDITABLE(self->replacement));
	g_signal_emit(self, signals[SIGNAL_REPLACE_BEGIN], 0);
	if (self->replace)
		replace_all(self, with);
	else
		gtk_source_search_context_replace_all(self->context, with, -1, NULL);
	g_signal_emit(self, signals[SIGNAL_REPLACE_END], 0);
	update_count(self);
}

static void on_search_mode(GObject *bar, GParamSpec *pspec, BerestaFindBar *self) {
	const gboolean open = gtk_search_bar_get_search_mode(self->bar);
	gtk_source_search_context_set_highlight(self->context, open);
	if (!open && !self->closing)
		g_signal_emit(self, signals[SIGNAL_CLOSED], 0); // its close button
}


/* ==== the object ==== */

static void beresta_find_bar_dispose(GObject *obj) {
	BerestaFindBar *self = BERESTA_FIND_BAR(obj);
	if (self->buffer)
		g_signal_handlers_disconnect_by_data(self->buffer, self);
	g_clear_object(&self->buffer);
	g_clear_object(&self->context);
	g_clear_object(&self->settings);
	GtkWidget *child;
	while ((child = gtk_widget_get_first_child(GTK_WIDGET(self))))
		gtk_widget_unparent(child);
	G_OBJECT_CLASS(beresta_find_bar_parent_class)->dispose(obj);
}

static void beresta_find_bar_class_init(BerestaFindBarClass *klass) {
	G_OBJECT_CLASS(klass)->dispose = beresta_find_bar_dispose;
	gtk_widget_class_set_layout_manager_type(GTK_WIDGET_CLASS(klass), GTK_TYPE_BIN_LAYOUT);
	signals[SIGNAL_CLOSED] = g_signal_new("closed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_REPLACE_BEGIN] =
			g_signal_new("replace-begin", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_REPLACE_END] =
			g_signal_new("replace-end", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static GtkWidget *icon_button(const char *icon, const char *tooltip, GCallback cb, BerestaFindBar *self) {
	GtkWidget *b = gtk_button_new_from_icon_name(icon);
	gtk_widget_set_tooltip_text(b, tooltip);
	g_signal_connect(b, "clicked", cb, self);
	return b;
}

static void beresta_find_bar_init(BerestaFindBar *self) {
	self->editable = TRUE;
	self->bar	   = GTK_SEARCH_BAR(gtk_search_bar_new());
	gtk_search_bar_set_show_close_button(self->bar, TRUE);
	gtk_widget_set_parent(GTK_WIDGET(self->bar), GTK_WIDGET(self));

	GtkWidget *rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	GtkWidget *find = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	self->entry		= GTK_SEARCH_ENTRY(gtk_search_entry_new());
	gtk_search_entry_set_placeholder_text(self->entry, C_("Menu", "Find"));
	gtk_widget_set_hexpand(GTK_WIDGET(self->entry), TRUE);
	gtk_editable_set_width_chars(GTK_EDITABLE(self->entry), 20);
	g_signal_connect(self->entry, "search-changed", G_CALLBACK(on_search_changed), self);
	g_signal_connect(self->entry, "activate", G_CALLBACK(on_activate), self);
	g_signal_connect(self->entry, "next-match", G_CALLBACK(on_next), self);
	g_signal_connect(self->entry, "previous-match", G_CALLBACK(on_previous), self);
	g_signal_connect(self->entry, "stop-search", G_CALLBACK(on_stop), self);
	gtk_box_append(GTK_BOX(find), GTK_WIDGET(self->entry));
	self->count = GTK_LABEL(gtk_label_new(""));
	gtk_widget_add_css_class(GTK_WIDGET(self->count), "dim-label");
	gtk_widget_add_css_class(GTK_WIDGET(self->count), "numeric");
	gtk_box_append(GTK_BOX(find), GTK_WIDGET(self->count));
	GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(nav, "linked");
	gtk_box_append(GTK_BOX(nav), icon_button("go-up-symbolic", C_("Menu", "Find Previous"), G_CALLBACK(on_previous), self));
	gtk_box_append(GTK_BOX(nav), icon_button("go-down-symbolic", C_("Menu", "Find Next"), G_CALLBACK(on_next), self));
	gtk_box_append(GTK_BOX(find), nav);
	gtk_box_append(GTK_BOX(rows), find);

	self->replace_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	self->replacement = GTK_ENTRY(gtk_entry_new());
	gtk_entry_set_placeholder_text(self->replacement, C_("Editor", "Replace"));
	gtk_widget_set_hexpand(GTK_WIDGET(self->replacement), TRUE);
	g_signal_connect(self->replacement, "activate", G_CALLBACK(on_replace), self);
	gtk_box_append(GTK_BOX(self->replace_row), GTK_WIDGET(self->replacement));
	self->replace_button = gtk_button_new_with_label(C_("Editor", "Replace"));
	g_signal_connect(self->replace_button, "clicked", G_CALLBACK(on_replace), self);
	gtk_box_append(GTK_BOX(self->replace_row), self->replace_button);
	self->replace_all_button = gtk_button_new_with_label(C_("Editor", "Replace All"));
	g_signal_connect(self->replace_all_button, "clicked", G_CALLBACK(on_replace_all), self);
	gtk_box_append(GTK_BOX(self->replace_row), self->replace_all_button);
	gtk_widget_set_visible(self->replace_row, FALSE);
	gtk_box_append(GTK_BOX(rows), self->replace_row);
	gtk_search_bar_set_child(self->bar, rows);
	g_signal_connect(self->bar, "notify::search-mode-enabled", G_CALLBACK(on_search_mode), self);
}

GtkWidget *beresta_find_bar_new(GtkTextView *view) {
	BerestaFindBar *self  = g_object_new(BERESTA_TYPE_FIND_BAR, NULL);
	self->view			  = view;
	self->buffer		  = g_object_ref(gtk_text_view_get_buffer(view));
	GtkTextBuffer *buffer = self->buffer;
	self->settings		  = gtk_source_search_settings_new();
	gtk_source_search_settings_set_case_sensitive(self->settings, FALSE);
	gtk_source_search_settings_set_wrap_around(self->settings, TRUE);
	self->context = gtk_source_search_context_new(GTK_SOURCE_BUFFER(buffer), self->settings);
	gtk_source_search_context_set_highlight(self->context, FALSE);
	g_signal_connect(self->context, "notify::occurrences-count", G_CALLBACK(on_occurrences), self);
	g_signal_connect(buffer, "mark-set", G_CALLBACK(on_mark_set), self);
	return GTK_WIDGET(self);
}

void beresta_find_bar_open(BerestaFindBar *self, gboolean replace) {
	gtk_widget_set_visible(self->replace_row, replace);
	gtk_search_bar_set_search_mode(self->bar, TRUE);
	gtk_widget_grab_focus(GTK_WIDGET(self->entry));
	gtk_editable_select_region(GTK_EDITABLE(self->entry), 0, -1);
	update_count(self);
}

void beresta_find_bar_close(BerestaFindBar *self) {
	if (!gtk_search_bar_get_search_mode(self->bar))
		return;
	self->closing = TRUE;
	gtk_search_bar_set_search_mode(self->bar, FALSE);
	self->closing = FALSE;
	g_signal_emit(self, signals[SIGNAL_CLOSED], 0);
}

gboolean beresta_find_bar_is_open(BerestaFindBar *self) { return gtk_search_bar_get_search_mode(self->bar); }

gboolean beresta_find_bar_use_selection(BerestaFindBar *self) {
	GtkTextBuffer *buffer = self->buffer;
	GtkTextIter s, e;
	if (!gtk_text_buffer_get_selection_bounds(buffer, &s, &e))
		return FALSE;
	g_autofree char *text = gtk_text_buffer_get_text(buffer, &s, &e, FALSE);
	// the field updates the settings (search-changed) a moment later: these are set now, so a
	// Find Next right after finds it
	gtk_source_search_settings_set_search_text(self->settings, text);
	g_signal_handlers_block_by_func(self->entry, on_search_changed, self);
	gtk_editable_set_text(GTK_EDITABLE(self->entry), text);
	g_signal_handlers_unblock_by_func(self->entry, on_search_changed, self);
	update_count(self);
	return TRUE;
}

void beresta_find_bar_set_editable(BerestaFindBar *self, gboolean editable) {
	self->editable = editable;
	gtk_widget_set_sensitive(self->replace_button, editable);
	gtk_widget_set_sensitive(self->replace_all_button, editable);
	gtk_widget_set_sensitive(GTK_WIDGET(self->replacement), editable);
}

void beresta_find_bar_set_replace_func(BerestaFindBar *self, BerestaReplaceFunc func, gpointer data) {
	self->replace	   = func;
	self->replace_data = data;
}

const char *beresta_find_bar_get_text(BerestaFindBar *self) {
	const char *text = gtk_source_search_settings_get_search_text(self->settings);
	return text ? text : "";
}
