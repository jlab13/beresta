#include "sync/widgets.h"

#include <string.h>

#include "core/i18n.h"
#include "sync/pairing.h"

// how long "Copied" stays on a copy button
#define COPIED_MS 1500

static const char css[] =
		"/* sync/: the recovery key, the QR code, the status button (docs/ui.md §2.6, §2.7) */\n"
		".beresta-key-box { border-radius: 8px; border: 1px solid var(--border-color);"
		" background-color: var(--view-bg-color); padding: 12px 16px; }\n"
		".beresta-key { font-size: 15px; font-weight: 500; }\n"
		".beresta-qr-frame { background-color: white; border-radius: 10px; padding: 14px;"
		" border: 1px solid var(--border-color); }\n"
		".beresta-small-mono { font-size: smaller; }\n"
		".beresta-sync-status { min-height: 22px; padding: 2px 10px; margin: 0 0 2px 0; }\n"
		".beresta-sync-status image { -gtk-icon-size: 12px; }\n"
		".beresta-code-box { border-radius: 8px; border: 1px solid var(--border-color);"
		" background-color: var(--view-bg-color); }\n"
		".beresta-code-box textview, .beresta-code-box textview text { background: none; }\n"
		".beresta-qr-drop { border-radius: 8px; border: 1px dashed var(--border-color); }\n"
		".beresta-qr-drop.dropping { border-color: var(--accent-color); background-color: alpha(var(--accent-bg-color), 0.1); }\n"
		".beresta-problem { color: var(--error-color); }\n";

void beresta_sync_style_init(void) {
	static GdkDisplay *done;
	GdkDisplay *display = gdk_display_get_default();
	if (!display || display == done)
		return;
	done								   = display;
	g_autoptr(GtkCssProvider) css_provider = gtk_css_provider_new();
	gtk_css_provider_load_from_string(css_provider, css);
	gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(css_provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}


/* ==== labels ==== */

GtkWidget *beresta_sync_label(const char *text, gboolean dim) {
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_wrap(GTK_LABEL(l), TRUE);
	gtk_label_set_wrap_mode(GTK_LABEL(l), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	// wraps at the width it gets, not at its whole length
	gtk_label_set_width_chars(GTK_LABEL(l), 20);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 20);
	gtk_widget_set_hexpand(l, TRUE);
	if (dim) {
		gtk_widget_add_css_class(l, "dim-label");
		gtk_widget_add_css_class(l, "caption");
	}
	return l;
}

GtkWidget *beresta_sync_note(const char *icon, gboolean warning, const char *text) {
	GtkWidget *row	 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	GtkWidget *image = gtk_image_new_from_icon_name(icon);
	gtk_widget_set_valign(image, GTK_ALIGN_START);
	gtk_widget_set_margin_top(image, 1);
	gtk_widget_add_css_class(image, warning ? "warning" : "dim-label");
	gtk_accessible_update_property(GTK_ACCESSIBLE(image), GTK_ACCESSIBLE_PROPERTY_LABEL, "", -1);
	gtk_box_append(GTK_BOX(row), image);
	gtk_box_append(GTK_BOX(row), beresta_sync_label(text, FALSE));
	return row;
}

GtkWidget *beresta_sync_pill(const char *label, gboolean suggested, int width) {
	GtkWidget *b = gtk_button_new_with_mnemonic(label);
	gtk_widget_add_css_class(b, "pill");
	if (suggested)
		gtk_widget_add_css_class(b, "suggested-action");
	if (width > 0)
		gtk_widget_set_size_request(b, width, -1);
	gtk_widget_set_halign(b, GTK_ALIGN_CENTER);
	return b;
}

static void wipe_free(gpointer s) {
	if (s)
		explicit_bzero(s, strlen(s));
	g_free(s);
}

static gboolean copied_over(gpointer data) {
	adw_button_content_set_label(ADW_BUTTON_CONTENT(gtk_button_get_child(data)), C_("Sync", "Copy"));
	return G_SOURCE_REMOVE;
}

static void copy_clicked(GtkButton *button) {
	const char *text = g_object_get_data(G_OBJECT(button), "beresta-text");
	gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)), text ? text : "");
	adw_button_content_set_label(ADW_BUTTON_CONTENT(gtk_button_get_child(button)), C_("Sync", "Copied"));
	g_timeout_add_full(G_PRIORITY_DEFAULT, COPIED_MS, copied_over, g_object_ref(button), g_object_unref);
}

GtkWidget *beresta_sync_copy_button(const char *text) {
	GtkWidget *b	   = gtk_button_new();
	GtkWidget *content = adw_button_content_new();
	adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(content), "edit-copy-symbolic");
	adw_button_content_set_label(ADW_BUTTON_CONTENT(content), C_("Sync", "Copy"));
	gtk_button_set_child(GTK_BUTTON(b), content);
	g_object_set_data_full(G_OBJECT(b), "beresta-text", g_strdup(text), wipe_free);
	g_signal_connect(b, "clicked", G_CALLBACK(copy_clicked), NULL);
	return b;
}


/* ==== the recovery key ==== */

static void alert(GtkWidget *parent, const char *heading, const char *body) {
	AdwDialog *a = adw_alert_dialog_new(heading, body);
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(a), "ok", C_("Sync", "Done"));
	adw_dialog_present(a, parent);
}

static void key_saved(GObject *source, GAsyncResult *result, gpointer data) {
	g_autoptr(GtkWidget) view = data;
	g_autoptr(GError) error	  = NULL;
	g_autoptr(GFile) file	  = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
	if (!file)
		return;
	const char *key = g_object_get_data(G_OBJECT(view), "beresta-text");
	g_autofree char *text =
			g_strdup_printf(C_("Sync", "Beresta recovery key\n\n%s\n\nWith this key your notes open on a new device. Keep it "
									   "private: anyone who has it can read your notes.\n"),
					key);
	// only the user may read it
	g_autofree char *path = g_file_get_path(file);
	gboolean ok			  = FALSE;
	if (path)
		ok = g_file_set_contents_full(path, text, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, &error);
	else if ((ok = g_file_replace_contents(file, text, strlen(text), NULL, FALSE, G_FILE_CREATE_PRIVATE, NULL, NULL, &error)))
		g_file_set_attribute_uint32(file, G_FILE_ATTRIBUTE_UNIX_MODE, 0600, G_FILE_QUERY_INFO_NONE, NULL, NULL);
	explicit_bzero(text, strlen(text));
	if (!ok && gtk_widget_get_root(view))
		alert(view, C_("Sync", "Save to File…"), error->message);
}

static void save_key(GtkButton *button, GtkWidget *view) {
	GtkFileDialog *dialog = gtk_file_dialog_new();
	gtk_file_dialog_set_initial_name(dialog, C_("Sync", "Beresta Recovery Key.txt"));
	gtk_file_dialog_save(dialog, GTK_WINDOW(gtk_widget_get_root(view)), NULL, key_saved, g_object_ref(view));
	g_object_unref(dialog);
}

static GtkWidget *button_with_icon(const char *icon, const char *label) {
	GtkWidget *b	   = gtk_button_new();
	GtkWidget *content = adw_button_content_new();
	adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(content), icon);
	adw_button_content_set_label(ADW_BUTTON_CONTENT(content), label);
	adw_button_content_set_use_underline(ADW_BUTTON_CONTENT(content), TRUE);
	gtk_button_set_child(GTK_BUTTON(b), content);
	return b;
}

GtkWidget *beresta_recovery_key_view_new(const char *recovery_key) {
	beresta_sync_style_init();
	GtkWidget *view = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	g_object_set_data_full(G_OBJECT(view), "beresta-text", g_strdup(recovery_key), wipe_free);

	g_autofree char *lines = beresta_pairing_recovery_key_lines(recovery_key);
	GtkWidget *key		   = gtk_label_new(lines);
	gtk_label_set_selectable(GTK_LABEL(key), TRUE);
	// selectable with the mouse, but out of the focus chain: given the focus (the first widget of a
	// page), a label selects all of itself; Copy is the keyboard's way
	gtk_widget_set_focusable(key, FALSE);
	gtk_label_set_justify(GTK_LABEL(key), GTK_JUSTIFY_CENTER);
	gtk_widget_add_css_class(key, "monospace");
	gtk_widget_add_css_class(key, "beresta-key");
	gtk_accessible_update_property(GTK_ACCESSIBLE(key), GTK_ACCESSIBLE_PROPERTY_LABEL, C_("Sync", "Recovery key"), -1);
	explicit_bzero(lines, strlen(lines));
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_add_css_class(box, "beresta-key-box");
	gtk_box_append(GTK_BOX(box), key);
	gtk_box_append(GTK_BOX(view), box);

	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_halign(buttons, GTK_ALIGN_CENTER);
	gtk_box_append(GTK_BOX(buttons), beresta_sync_copy_button(recovery_key));
	GtkWidget *save = button_with_icon("document-save-symbolic", C_("Sync", "Save to File…"));
	g_signal_connect(save, "clicked", G_CALLBACK(save_key), view);
	gtk_box_append(GTK_BOX(buttons), save);
	gtk_box_append(GTK_BOX(view), buttons);
	return view;
}


/* ==== the form of a storage ==== */

struct _BerestaStorageForm {
	AdwPreferencesGroup parent_instance;
	BerestaStorageSettings *base;
	AdwComboRow *kind;
	GtkWidget *folder, *bucket, *prefix, *endpoint, *region, *access, *secret, *dav_url, *dav_user, *dav_password, *relay_host;
	GtkWidget *insecure;
	GtkWidget *hint;
	gboolean filling; // set_settings: no "changed"
};

G_DEFINE_FINAL_TYPE(BerestaStorageForm, beresta_storage_form, ADW_TYPE_PREFERENCES_GROUP)

enum { FORM_CHANGED, FORM_ACTIVATE, N_FORM_SIGNALS };
static guint form_signals[N_FORM_SIGNALS];

static BerestaStorageKind form_kind(BerestaStorageForm *self) { return (BerestaStorageKind)adw_combo_row_get_selected(self->kind); }

// the fields of a kind, in the order "the first empty one" looks at them
static void kind_fields(BerestaStorageForm *self, BerestaStorageKind kind, GtkWidget *out[5]) {
	memset(out, 0, 5 * sizeof *out);
	switch (kind) {
	case BERESTA_STORAGE_NONE:
		break;
	case BERESTA_STORAGE_FOLDER:
		out[0] = self->folder;
		break;
	case BERESTA_STORAGE_S3:
		out[0] = self->bucket, out[1] = self->endpoint, out[2] = self->access, out[3] = self->secret;
		break;
	case BERESTA_STORAGE_WEBDAV:
		out[0] = self->dav_url, out[1] = self->dav_user, out[2] = self->dav_password;
		break;
	case BERESTA_STORAGE_RELAY:
		out[0] = self->relay_host;
		break;
	}
}

static const char *kind_hint(BerestaStorageKind kind) {
	switch (kind) {
	case BERESTA_STORAGE_NONE:
		break;
	case BERESTA_STORAGE_FOLDER:
		return C_("Sync", "A folder that another service keeps in sync: Syncthing, Dropbox, Nextcloud. Every device picks the same folder. "
						  "Everything Beresta puts there is encrypted.");
	case BERESTA_STORAGE_S3:
		return C_("Sync",
				"Cloudflare R2, Backblaze B2, MinIO or Amazon S3. Leave Endpoint empty for Amazon. The keys stay in this computer's "
				"keyring; the storage sees only encrypted data.");
	case BERESTA_STORAGE_WEBDAV:
		return C_("Sync", "Nextcloud, Synology, Koofr or another WebDAV server. The password stays in this computer's keyring; the server "
						  "sees only encrypted data.");
	case BERESTA_STORAGE_RELAY:
		return C_("Sync", "Your own Beresta relay on Cloudflare: changes reach the other devices at once. Its secret comes from the "
						  "library's key: deploy it with the one `beresta relay-secret` prints.");
	}
	return C_("Sync", "Without a storage, the notes stay on this computer only.");
}

static void update_rows(BerestaStorageForm *self) {
	const BerestaStorageKind kind = form_kind(self);
	gtk_widget_set_visible(self->folder, kind == BERESTA_STORAGE_FOLDER);
	for (GtkWidget **w = (GtkWidget *[]){self->bucket, self->prefix, self->endpoint, self->region, self->access, self->secret, NULL}; *w;
			w++)
		gtk_widget_set_visible(*w, kind == BERESTA_STORAGE_S3);
	for (GtkWidget **w = (GtkWidget *[]){self->dav_url, self->dav_user, self->dav_password, NULL}; *w; w++)
		gtk_widget_set_visible(*w, kind == BERESTA_STORAGE_WEBDAV);
	gtk_widget_set_visible(self->relay_host, kind == BERESTA_STORAGE_RELAY);
	gtk_widget_set_visible(self->insecure, kind == BERESTA_STORAGE_WEBDAV || kind == BERESTA_STORAGE_RELAY);
	gtk_label_set_text(GTK_LABEL(self->hint), kind_hint(kind));
}

static void form_changed(BerestaStorageForm *self) {
	if (!self->filling)
		g_signal_emit(self, form_signals[FORM_CHANGED], 0);
}

static void kind_changed(BerestaStorageForm *self) {
	update_rows(self);
	if (self->filling)
		return;
	form_changed(self);
	beresta_storage_form_focus_first_empty(self);
}

static void field_activated(BerestaStorageForm *self) { g_signal_emit(self, form_signals[FORM_ACTIVATE], 0); }

// no placeholders (the macOS fields' examples): an AdwEntryRow has none, and its text's own is
// drawn over the row's title
static GtkWidget *field(BerestaStorageForm *self, const char *title, gboolean secret) {
	GtkWidget *row = secret ? adw_password_entry_row_new() : adw_entry_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
	g_signal_connect_swapped(row, "changed", G_CALLBACK(form_changed), self);
	g_signal_connect_swapped(row, "entry-activated", G_CALLBACK(field_activated), self);
	adw_preferences_group_add(ADW_PREFERENCES_GROUP(self), row);
	return row;
}

// the kinds' list in full: the default one cuts the longer names short
static void kind_item_setup(GtkSignalListItemFactory *f, GtkListItem *item) {
	GtkWidget *box	 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *label = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	GtkWidget *check = gtk_image_new_from_icon_name("object-select-symbolic");
	gtk_box_append(GTK_BOX(box), label);
	gtk_box_append(GTK_BOX(box), check);
	gtk_list_item_set_child(item, box);
}

static void kind_item_mark(GtkListItem *item, GParamSpec *pspec, AdwComboRow *row) {
	GtkWidget *check = gtk_widget_get_last_child(gtk_list_item_get_child(item));
	gtk_widget_set_opacity(check, adw_combo_row_get_selected(row) == gtk_list_item_get_position(item) ? 1 : 0);
}

static void kind_item_bind(GtkSignalListItemFactory *f, GtkListItem *item, AdwComboRow *row) {
	GtkWidget *label = gtk_widget_get_first_child(gtk_list_item_get_child(item));
	gtk_label_set_text(GTK_LABEL(label), gtk_string_object_get_string(gtk_list_item_get_item(item)));
	g_signal_connect_object(row, "notify::selected", G_CALLBACK(kind_item_mark), item, G_CONNECT_SWAPPED);
	kind_item_mark(item, NULL, row);
}

static void kind_item_unbind(GtkSignalListItemFactory *f, GtkListItem *item, AdwComboRow *row) {
	g_signal_handlers_disconnect_by_func(row, G_CALLBACK(kind_item_mark), item);
}

static void folder_chosen(GObject *source, GAsyncResult *result, gpointer data) {
	g_autoptr(BerestaStorageForm) self = data;
	g_autoptr(GFile) dir			   = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), result, NULL);
	g_autofree char *path			   = dir ? g_file_get_path(dir) : NULL;
	if (path)
		gtk_editable_set_text(GTK_EDITABLE(self->folder), path);
}

static void choose_folder(BerestaStorageForm *self) {
	GtkFileDialog *dialog = gtk_file_dialog_new();
	gtk_file_dialog_set_title(dialog, C_("Sync", "Choose the folder that your devices share. Beresta keeps its encrypted files in it."));
	gtk_file_dialog_set_accept_label(dialog, C_("Sync", "Choose"));
	const char *typed = gtk_editable_get_text(GTK_EDITABLE(self->folder));
	if (*typed) {
		g_autofree char *expanded = g_str_has_prefix(typed, "~/") ? g_build_filename(g_get_home_dir(), typed + 2, NULL) : g_strdup(typed);
		g_autoptr(GFile) dir	  = g_file_new_for_path(expanded);
		gtk_file_dialog_set_initial_folder(dialog, dir);
	}
	gtk_file_dialog_select_folder(dialog, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(self))), NULL, folder_chosen, g_object_ref(self));
	g_object_unref(dialog);
}

static void beresta_storage_form_dispose(GObject *obj) {
	BerestaStorageForm *self = BERESTA_STORAGE_FORM(obj);
	g_clear_pointer(&self->base, beresta_storage_settings_free);
	G_OBJECT_CLASS(beresta_storage_form_parent_class)->dispose(obj);
}

static void beresta_storage_form_class_init(BerestaStorageFormClass *klass) {
	G_OBJECT_CLASS(klass)->dispose = beresta_storage_form_dispose;
	form_signals[FORM_CHANGED] = g_signal_new("changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	form_signals[FORM_ACTIVATE] =
			g_signal_new("activate", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void beresta_storage_form_init(BerestaStorageForm *self) {}

GtkWidget *beresta_storage_form_new(const char *none_title) {
	BerestaStorageForm *self = g_object_new(BERESTA_TYPE_STORAGE_FORM, NULL);
	AdwPreferencesGroup *g	 = ADW_PREFERENCES_GROUP(self);

	const char *kinds[] = {
			none_title,
			C_("Sync", "Folder: Syncthing, Dropbox, Nextcloud"),
			C_("Sync", "S3-Compatible: R2, B2, MinIO, AWS"),
			C_("Sync", "WebDAV: Nextcloud, Synology"),
			C_("Sync", "Beresta Relay (Cloudflare)"),
			NULL,
	};
	g_autoptr(GtkStringList) model = gtk_string_list_new(kinds);
	self->kind					   = ADW_COMBO_ROW(adw_combo_row_new());
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(self->kind), C_("Sync", "Storage"));
	// before the model: set after it, the first item is not shown until the selection changes
	adw_combo_row_set_use_subtitle(self->kind, TRUE);
	adw_combo_row_set_model(self->kind, G_LIST_MODEL(model));
	g_autoptr(GtkListItemFactory) list = gtk_signal_list_item_factory_new();
	g_signal_connect(list, "setup", G_CALLBACK(kind_item_setup), NULL);
	g_signal_connect(list, "bind", G_CALLBACK(kind_item_bind), self->kind);
	g_signal_connect(list, "unbind", G_CALLBACK(kind_item_unbind), self->kind);
	adw_combo_row_set_list_factory(self->kind, list);
	g_signal_connect_swapped(self->kind, "notify::selected", G_CALLBACK(kind_changed), self);
	adw_preferences_group_add(g, GTK_WIDGET(self->kind));

	self->folder	  = field(self, C_("Sync", "Folder"), FALSE);
	GtkWidget *choose = gtk_button_new_from_icon_name("folder-open-symbolic");
	gtk_widget_set_valign(choose, GTK_ALIGN_CENTER);
	gtk_widget_add_css_class(choose, "flat");
	gtk_widget_set_tooltip_text(choose, C_("Sync", "Choose…"));
	g_signal_connect_swapped(choose, "clicked", G_CALLBACK(choose_folder), self);
	adw_entry_row_add_suffix(ADW_ENTRY_ROW(self->folder), choose);

	self->bucket	   = field(self, C_("Sync", "Bucket"), FALSE);
	self->prefix	   = field(self, C_("Sync", "Prefix"), FALSE);
	self->endpoint	   = field(self, C_("Sync", "Endpoint"), FALSE);
	self->region	   = field(self, C_("Sync", "Region"), FALSE);
	self->access	   = field(self, C_("Sync", "Access Key ID"), FALSE);
	self->secret	   = field(self, C_("Sync", "Secret Access Key"), TRUE);
	self->dav_url	   = field(self, C_("Sync", "Server"), FALSE);
	self->dav_user	   = field(self, C_("Sync", "User"), FALSE);
	self->dav_password = field(self, C_("Sync", "Password"), TRUE);
	self->relay_host   = field(self, C_("Sync", "Address"), FALSE);
	for (GtkWidget **w = (GtkWidget *[]){self->endpoint, self->dav_url, self->relay_host, NULL}; *w; w++)
		adw_entry_row_set_input_purpose(ADW_ENTRY_ROW(*w), GTK_INPUT_PURPOSE_URL);
	for (GtkWidget **w = (GtkWidget *[]){self->bucket, self->prefix, self->region, self->access, self->dav_user, NULL}; *w; w++)
		adw_entry_row_set_input_hints(ADW_ENTRY_ROW(*w), GTK_INPUT_HINT_NO_SPELLCHECK | GTK_INPUT_HINT_NO_EMOJI);

	self->insecure = adw_switch_row_new();
	adw_preferences_row_set_title(ADW_PREFERENCES_ROW(self->insecure),
			C_("Sync", "Allow an unencrypted connection (a trusted local network only)"));
	g_signal_connect_swapped(self->insecure, "notify::active", G_CALLBACK(form_changed), self);
	adw_preferences_group_add(g, self->insecure);

	self->hint = beresta_sync_label("", TRUE);
	gtk_widget_set_margin_top(self->hint, 12);
	adw_preferences_group_add(g, self->hint);

	g_autoptr(BerestaStorageSettings) none = beresta_storage_settings_new();
	beresta_storage_form_set_settings(self, none);
	return GTK_WIDGET(self);
}

void beresta_storage_form_set_settings(BerestaStorageForm *self, const BerestaStorageSettings *s) {
	self->filling = TRUE;
	g_clear_pointer(&self->base, beresta_storage_settings_free);
	self->base = beresta_storage_settings_copy(s);
	gtk_editable_set_text(GTK_EDITABLE(self->folder), s->folder_path);
	gtk_editable_set_text(GTK_EDITABLE(self->bucket), s->s3_bucket);
	gtk_editable_set_text(GTK_EDITABLE(self->prefix), s->s3_prefix);
	gtk_editable_set_text(GTK_EDITABLE(self->endpoint), s->s3_endpoint);
	gtk_editable_set_text(GTK_EDITABLE(self->region), s->s3_region);
	gtk_editable_set_text(GTK_EDITABLE(self->access), s->s3_access_key);
	gtk_editable_set_text(GTK_EDITABLE(self->secret), s->s3_secret_key);
	gtk_editable_set_text(GTK_EDITABLE(self->dav_url), s->webdav_url);
	gtk_editable_set_text(GTK_EDITABLE(self->dav_user), s->webdav_user);
	gtk_editable_set_text(GTK_EDITABLE(self->dav_password), s->webdav_password);
	gtk_editable_set_text(GTK_EDITABLE(self->relay_host), s->relay_host);
	adw_switch_row_set_active(ADW_SWITCH_ROW(self->insecure), s->allow_insecure);
	adw_combo_row_set_selected(self->kind, (guint)s->kind);
	update_rows(self);
	self->filling = FALSE;
}

static void set_field(char **f, GtkWidget *row) {
	g_free(*f);
	*f = g_strdup(gtk_editable_get_text(GTK_EDITABLE(row)));
}

BerestaStorageSettings *beresta_storage_form_get_settings(BerestaStorageForm *self) {
	BerestaStorageSettings *s = self->base ? beresta_storage_settings_copy(self->base) : beresta_storage_settings_new();
	s->kind					  = form_kind(self);
	set_field(&s->folder_path, self->folder);
	set_field(&s->s3_bucket, self->bucket);
	set_field(&s->s3_prefix, self->prefix);
	set_field(&s->s3_endpoint, self->endpoint);
	set_field(&s->s3_region, self->region);
	set_field(&s->s3_access_key, self->access);
	set_field(&s->s3_secret_key, self->secret);
	set_field(&s->webdav_url, self->dav_url);
	set_field(&s->webdav_user, self->dav_user);
	set_field(&s->webdav_password, self->dav_password);
	set_field(&s->relay_host, self->relay_host);
	s->allow_insecure = adw_switch_row_get_active(ADW_SWITCH_ROW(self->insecure));
	return s;
}

void beresta_storage_form_set_kind_locked(BerestaStorageForm *self, gboolean locked) {
	gtk_widget_set_sensitive(GTK_WIDGET(self->kind), !locked);
}

void beresta_storage_form_focus_first_empty(BerestaStorageForm *self) {
	GtkWidget *fields[5];
	kind_fields(self, form_kind(self), fields);
	for (int i = 0; i < 5 && fields[i]; i++)
		if (!*gtk_editable_get_text(GTK_EDITABLE(fields[i]))) {
			gtk_widget_grab_focus(fields[i]);
			return;
		}
}

void beresta_storage_form_focus_credentials(BerestaStorageForm *self) {
	GtkWidget *f = NULL;
	if (form_kind(self) == BERESTA_STORAGE_S3)
		f = *gtk_editable_get_text(GTK_EDITABLE(self->access)) ? self->secret : self->access;
	else if (form_kind(self) == BERESTA_STORAGE_WEBDAV)
		f = *gtk_editable_get_text(GTK_EDITABLE(self->dav_user)) ? self->dav_password : self->dav_user;
	if (f)
		gtk_widget_grab_focus(f);
}
