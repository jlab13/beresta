#include <string.h>

#include "core/i18n.h"
#include "core/keyring.h"
#include "sync/pairing.h"
#include "sync/sync.h"
#include "sync/widgets.h"

// the width of the text of the first run (docs/ui.md §2.5)
#define TEXT_WIDTH 460

typedef struct {
	GtkWindow *window;
	AdwNavigationView *nav;
	BerestaOnboardingDone done;
	gpointer data;
	gboolean finished;
	// "Create": made once, so the key the user saved stays the key
	uint8_t new_key[BRS_KEY_LEN];
	gboolean has_new_key;
	// "Join": the key of the code typed or dropped
	uint8_t join_key[BRS_KEY_LEN];
	gboolean has_join_key;
	// the last change of the code put in more than a character (a paste, a drop, a picture): the
	// focus may move on to the credentials, as it may not while the code is typed
	gboolean code_bulk;

	/* create */
	GtkWidget *saved_check, *create_continue;
	BerestaStorageForm *create_form;
	GtkWidget *create_problem;

	/* join */
	GtkTextView *code;
	GtkWidget *code_placeholder;
	GtkWidget *drop_stack, *drop_picture;
	GtkWidget *code_icon, *code_status;
	GtkWidget *storage_section;
	BerestaStorageForm *join_form;
	GtkWidget *join_problem, *join_button;
} Onboarding;

static void onboarding_free(gpointer p) {
	Onboarding *o = p;
	explicit_bzero(o, sizeof *o);
	g_free(o);
}

static Onboarding *of(GtkWidget *w) {
	GtkRoot *root = gtk_widget_get_root(w);
	return root ? g_object_get_data(G_OBJECT(root), "beresta-onboarding") : NULL;
}


/* ==== the window ==== */

// the app opens the library with the key and keeps it; FALSE if it cannot: the window stays
static gboolean finish(Onboarding *o, const uint8_t *key, gboolean joined, GError **error) {
	if (o->finished)
		return TRUE;
	uint8_t k[BRS_KEY_LEN];
	memcpy(k, key, sizeof k);
	GtkWindow *window = o->window;
	const gboolean ok = o->done(k, joined, error, o->data);
	explicit_bzero(k, sizeof k);
	if (!ok)
		return FALSE;
	o->finished = TRUE;
	gtk_window_destroy(window);
	return TRUE;
}

// closing the window gives up: the app quits
static gboolean close_request(GtkWindow *window, Onboarding *o) {
	if (!o->finished) {
		o->finished = TRUE;
		o->done(NULL, FALSE, NULL, o->data);
	}
	return FALSE;
}

static void alert(Onboarding *o, const GError *error) {
	AdwDialog *a = adw_alert_dialog_new(error->message, NULL);
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(a), "ok", C_("Sync", "Done"));
	adw_dialog_present(a, GTK_WIDGET(o->window));
}

// the page's default button: Return
static void page_shown(AdwNavigationPage *page, Onboarding *o) {
	GtkWidget *def = g_object_get_data(G_OBJECT(page), "beresta-default");
	gtk_window_set_default_widget(o->window, def);
	GtkWidget *focus = g_object_get_data(G_OBJECT(page), "beresta-focus");
	if (focus)
		gtk_widget_grab_focus(focus);
}

// a page: a header with its title (and the back button), the content in the margins
static AdwNavigationPage *page(Onboarding *o, const char *tag, const char *title, GtkWidget *content, GtkWidget *def) {
	GtkWidget *view	  = adw_toolbar_view_new();
	GtkWidget *header = adw_header_bar_new();
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
	gtk_widget_set_margin_start(content, 30);
	gtk_widget_set_margin_end(content, 30);
	gtk_widget_set_margin_top(content, title ? 12 : 0);
	gtk_widget_set_margin_bottom(content, 22);
	GtkWidget *clamp = adw_clamp_new();
	adw_clamp_set_maximum_size(ADW_CLAMP(clamp), TEXT_WIDTH + 60);
	adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp), TEXT_WIDTH + 60);
	adw_clamp_set_child(ADW_CLAMP(clamp), content);
	gtk_widget_set_size_request(content, TEXT_WIDTH + 60, -1);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), clamp);
	AdwNavigationPage *p = adw_navigation_page_new_with_tag(view, title ? title : C_("Sync", "Welcome to Beresta"), tag);
	if (!title)
		adw_header_bar_set_show_title(ADW_HEADER_BAR(header), FALSE);
	g_object_set_data(G_OBJECT(p), "beresta-default", def);
	g_signal_connect(p, "shown", G_CALLBACK(page_shown), o);
	return p;
}

// the page in front, the focus in it: the navigation view would give it to the first widget that
// takes it (a selectable label then selects all of itself)
static void push(Onboarding *o, AdwNavigationPage *p) {
	adw_navigation_view_push(o->nav, p);
	// Return during the transition belongs to the new page already
	gtk_window_set_default_widget(o->window, g_object_get_data(G_OBJECT(p), "beresta-default"));
	GtkWidget *focus = g_object_get_data(G_OBJECT(p), "beresta-focus");
	if (focus)
		gtk_widget_grab_focus(focus);
}

// a row of buttons at the bottom: the default one on the right
static GtkWidget *bottom(GtkWidget *button) {
	gtk_widget_add_css_class(button, "pill");
	gtk_widget_add_css_class(button, "suggested-action");
	gtk_widget_set_halign(button, GTK_ALIGN_END);
	gtk_widget_set_margin_top(button, 8);
	return button;
}

static GtkWidget *problem_label(void) {
	GtkWidget *l = beresta_sync_label("", FALSE);
	gtk_widget_add_css_class(l, "beresta-problem");
	gtk_widget_set_visible(l, FALSE);
	return l;
}

// what is wrong with a storage before anything is saved: the fields, then the core's view of
// the URI (a relay's secret does not matter here)
static const char *storage_problem(const BerestaStorageSettings *s) {
	if (s->kind == BERESTA_STORAGE_NONE)
		return NULL;
	const char *problem = beresta_storage_settings_problem(s);
	if (problem)
		return problem;
	g_autofree char *uri = beresta_storage_settings_uri(s, TRUE);
	brs_storage_t *st	 = NULL;
	const int rc = uri ? brs_storage_open(uri, "0000000000000000000000000000000000000000000000000000000000000000", &st) : BRS_ERR_INVALID;
	brs_storage_free(st);
	if (uri)
		explicit_bzero(uri, strlen(uri));
	return rc < 0 ? C_("Sync", "These settings do not make a storage that Beresta can use.") : NULL;
}

// a library new to this computer: what an earlier one synced says nothing, the first round is whole
static gboolean save_settings(BerestaStorageSettings *s, GError **error) {
	g_autoptr(GSettings) gs = beresta_storage_gsettings();
	g_settings_set_int64(gs, "last-sync", 0);
	g_settings_set_int64(gs, "last-compact", 0);
	return beresta_storage_settings_save(s, gs, error);
}


/* ==== a new library ==== */

static void push_sync(Onboarding *o);

static void saved_toggled(GtkCheckButton *check, Onboarding *o) {
	gtk_widget_set_sensitive(o->create_continue, gtk_check_button_get_active(check));
}

// Return on the check box is Continue (the page's default), not another toggle
static gboolean check_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, Onboarding *o) {
	if (keyval != GDK_KEY_Return && keyval != GDK_KEY_KP_Enter && keyval != GDK_KEY_ISO_Enter)
		return FALSE;
	if (gtk_widget_get_sensitive(o->create_continue))
		gtk_widget_activate(o->create_continue);
	return TRUE;
}

static void push_key(Onboarding *o) {
	if (!o->has_new_key) {
		brs_key_generate(o->new_key);
		o->has_new_key = TRUE;
	}
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
	gtk_box_append(GTK_BOX(box),
			beresta_sync_label(
					C_("Sync", "This key unlocks your notes. Save it now: it adds a device when this computer is not at hand, and it "
							   "brings your notes back if this computer is lost. Beresta has no copy and cannot restore it."),
					FALSE));
	g_autofree char *key = beresta_pairing_recovery_key(o->new_key);
	gtk_box_append(GTK_BOX(box), beresta_recovery_key_view_new(key));
	explicit_bzero(key, strlen(key));
	gtk_box_append(GTK_BOX(box),
			beresta_sync_note("dialog-warning-symbolic", TRUE,
					C_("Sync", "Keep it private: anyone who has it can read your notes. A password manager, or a printout "
							   "in a safe place, is a good home for it.")));
	o->saved_check = gtk_check_button_new_with_label(C_("Sync", "I have saved my recovery key in a safe place"));
	g_signal_connect(o->saved_check, "toggled", G_CALLBACK(saved_toggled), o);
	GtkEventController *keys = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
	g_signal_connect(keys, "key-pressed", G_CALLBACK(check_key), o);
	gtk_widget_add_controller(o->saved_check, keys);
	gtk_box_append(GTK_BOX(box), o->saved_check);
	o->create_continue = bottom(gtk_button_new_with_label(C_("Sync", "Continue")));
	gtk_widget_set_sensitive(o->create_continue, FALSE);
	g_signal_connect_swapped(o->create_continue, "clicked", G_CALLBACK(push_sync), o);
	gtk_box_append(GTK_BOX(box), o->create_continue);
	AdwNavigationPage *p = page(o, "key", C_("Sync", "Your Recovery Key"), box, o->create_continue);
	g_object_set_data(G_OBJECT(p), "beresta-focus", o->saved_check);
	push(o, p);
}

static void create_form_changed(Onboarding *o) { gtk_widget_set_visible(o->create_problem, FALSE); }

static void create_done(Onboarding *o) {
	g_autoptr(BerestaStorageSettings) s = beresta_storage_form_get_settings(o->create_form);
	const char *problem					= storage_problem(s);
	if (problem) {
		gtk_label_set_text(GTK_LABEL(o->create_problem), problem);
		gtk_widget_set_visible(o->create_problem, TRUE);
		beresta_storage_form_focus_first_empty(o->create_form);
		return;
	}
	g_autoptr(GError) error = NULL;
	if (!save_settings(s, &error) || !finish(o, o->new_key, FALSE, &error))
		alert(o, error);
}

// the new library may sync at once; "Not Now" keeps it on this computer
static void push_sync(Onboarding *o) {
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
	gtk_box_append(GTK_BOX(box),
			beresta_sync_label(C_("Sync", "Choose where your devices meet. Every device gets the same storage; it keeps "
										  "only encrypted data. You can do this later in Preferences too."),
					FALSE));
	o->create_form = BERESTA_STORAGE_FORM(beresta_storage_form_new(C_("Sync", "Not Now: This Computer Only")));
	g_signal_connect_swapped(o->create_form, "changed", G_CALLBACK(create_form_changed), o);
	g_signal_connect_swapped(o->create_form, "activate", G_CALLBACK(create_done), o);
	gtk_box_append(GTK_BOX(box), GTK_WIDGET(o->create_form));
	o->create_problem = problem_label();
	gtk_box_append(GTK_BOX(box), o->create_problem);
	GtkWidget *done = bottom(gtk_button_new_with_label(C_("Sync", "Start Using Beresta")));
	g_signal_connect_swapped(done, "clicked", G_CALLBACK(create_done), o);
	gtk_box_append(GTK_BOX(box), done);
	push(o, page(o, "sync", C_("Sync", "Sync Your Notes"), box, done));
}


/* ==== joining a library ==== */

static void set_code_status(Onboarding *o, const char *text, gboolean error) {
	gtk_label_set_text(GTK_LABEL(o->code_status), text ? text : "");
	gtk_widget_set_visible(o->code_icon, text != NULL);
	gtk_widget_set_visible(o->code_status, text != NULL);
	gtk_image_set_from_icon_name(GTK_IMAGE(o->code_icon), error ? "dialog-warning-symbolic" : "object-select-symbolic");
	gtk_widget_remove_css_class(o->code_icon, error ? "success" : "warning");
	gtk_widget_add_css_class(o->code_icon, error ? "warning" : "success");
}

static void update_join(Onboarding *o) {
	gtk_widget_set_sensitive(o->join_button, o->has_join_key);
	gtk_widget_set_visible(o->storage_section, o->has_join_key);
}

static char *code_text(Onboarding *o) {
	GtkTextBuffer *b = gtk_text_view_get_buffer(o->code);
	GtkTextIter start, end;
	gtk_text_buffer_get_bounds(b, &start, &end);
	return g_strstrip(gtk_text_buffer_get_text(b, &start, &end, FALSE));
}

static void code_changed(Onboarding *o) {
	// a dash at a break would read as part of the code
	GtkTextBuffer *b = gtk_text_view_get_buffer(o->code);
	GtkTextIter start, end;
	gtk_text_buffer_get_bounds(b, &start, &end);
	gtk_text_buffer_apply_tag_by_name(b, "no-hyphens", &start, &end);
	g_autofree char *text = code_text(o);
	gtk_widget_set_visible(o->code_placeholder, !*text);
	o->has_join_key = FALSE;
	explicit_bzero(o->join_key, sizeof o->join_key);
	if (!*text) {
		set_code_status(o, NULL, FALSE);
		update_join(o);
		return;
	}
	g_autofree char *uri	= NULL;
	g_autoptr(GError) error = NULL;
	o->has_join_key			= beresta_pairing_parse(text, o->join_key, &uri, &error);
	explicit_bzero(text, strlen(text));
	if (!o->has_join_key) {
		set_code_status(o, error->message, TRUE);
		update_join(o);
		return;
	}
	if (uri && *uri) {
		// a pairing text: the storage comes with it, only credentials are typed here
		g_autoptr(BerestaStorageSettings) s = beresta_storage_settings_from_uri(uri);
		if (s) {
			beresta_storage_form_set_settings(o->join_form, s);
			beresta_storage_form_set_kind_locked(o->join_form, TRUE);
			set_code_status(o,
					beresta_storage_settings_needs_credentials(s)
							? C_("Sync", "The code is right. Type the storage's credentials below: they never travel in the code.")
							: C_("Sync", "The code is right. Its storage is filled in below."),
					FALSE);
		} else {
			beresta_storage_form_set_kind_locked(o->join_form, FALSE);
			set_code_status(o,
					C_("Sync", "The key is right, but this version of Beresta does not know the code's storage. Choose one below."), TRUE);
		}
	} else if (uri) {
		beresta_storage_form_set_kind_locked(o->join_form, FALSE);
		set_code_status(o,
				C_("Sync", "The code is right. The other device does not sync yet: choose the storage below, or set it up later."), FALSE);
	} else {
		beresta_storage_form_set_kind_locked(o->join_form, FALSE);
		set_code_status(o, C_("Sync", "The recovery key is right. Choose the storage where your notes are."), FALSE);
	}
	update_join(o);
	g_autoptr(BerestaStorageSettings) now = beresta_storage_form_get_settings(o->join_form);
	if (o->code_bulk && beresta_storage_settings_needs_credentials(now))
		beresta_storage_form_focus_credentials(o->join_form);
}

static void code_inserted(GtkTextBuffer *b, GtkTextIter *at, const char *text, int len, Onboarding *o) {
	o->code_bulk = g_utf8_strlen(text, len) > 1;
}

static void code_deleted(GtkTextBuffer *b, GtkTextIter *start, GtkTextIter *end, Onboarding *o) { o->code_bulk = FALSE; }

// a picture dropped, pasted or chosen: its QR code goes into the field
static void use_picture(Onboarding *o, GdkTexture *picture) {
	g_autofree char *text = picture ? beresta_qr_decode(picture) : NULL;
	if (picture && o->drop_picture) {
		gtk_picture_set_paintable(GTK_PICTURE(o->drop_picture), GDK_PAINTABLE(picture));
		gtk_stack_set_visible_child(GTK_STACK(o->drop_stack), o->drop_picture);
	}
	if (!text) {
		set_code_status(o, C_("Sync", "No QR code was found in this image. Try a sharper screenshot, or paste the text."), TRUE);
		return;
	}
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(o->code), text, -1);
	explicit_bzero(text, strlen(text));
}

static void use_file(Onboarding *o, GFile *file) {
	g_autoptr(GdkTexture) t = gdk_texture_new_from_file(file, NULL);
	use_picture(o, t);
}

static gboolean dropped(GtkDropTarget *target, const GValue *value, double x, double y, GtkWidget *square) {
	Onboarding *o = of(square);
	if (!o)
		return FALSE;
	if (G_VALUE_HOLDS(value, GDK_TYPE_TEXTURE))
		use_picture(o, g_value_get_object(value));
	else if (G_VALUE_HOLDS(value, G_TYPE_FILE))
		use_file(o, g_value_get_object(value));
	else
		return FALSE;
	return TRUE;
}

static void image_chosen(GObject *source, GAsyncResult *result, gpointer data) {
	g_autoptr(GtkWidget) window = data;
	g_autoptr(GFile) file		= gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, NULL);
	Onboarding *o				= g_object_get_data(G_OBJECT(window), "beresta-onboarding");
	if (file && o && o->code)
		use_file(o, file);
}

static void choose_image(Onboarding *o) {
	GtkFileDialog *dialog		  = gtk_file_dialog_new();
	g_autoptr(GtkFileFilter) f	  = gtk_file_filter_new();
	g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
	gtk_file_filter_add_pixbuf_formats(f);
	gtk_file_filter_add_mime_type(f, "image/*");
	g_list_store_append(filters, f);
	gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
	gtk_file_dialog_set_title(dialog, C_("Sync", "Choose a screenshot or a photo of the QR code."));
	gtk_file_dialog_open(dialog, o->window, NULL, image_chosen, g_object_ref(o->window));
	g_object_unref(dialog);
}

static void texture_pasted(GObject *source, GAsyncResult *result, gpointer data) {
	g_autoptr(GtkWidget) window = data;
	g_autoptr(GdkTexture) t		= gdk_clipboard_read_texture_finish(GDK_CLIPBOARD(source), result, NULL);
	Onboarding *o				= g_object_get_data(G_OBJECT(window), "beresta-onboarding");
	if (o && o->code)
		use_picture(o, t);
}

// a picture on the clipboard (a screenshot) is read for its QR code; text is pasted as usual
static void code_paste(GtkTextView *view, Onboarding *o) {
	GdkClipboard *cb		   = gtk_widget_get_clipboard(GTK_WIDGET(view));
	GdkContentFormats *formats = gdk_clipboard_get_formats(cb);
	if (!beresta_qr_can_decode() || !gdk_content_formats_contain_gtype(formats, GDK_TYPE_TEXTURE) ||
			gdk_content_formats_contain_gtype(formats, G_TYPE_STRING))
		return;
	g_signal_stop_emission_by_name(view, "paste-clipboard");
	gdk_clipboard_read_texture_async(cb, NULL, texture_pasted, g_object_ref(o->window));
}

static void join(Onboarding *o);

// Return in the code field: the page's default button, not a new line
static gboolean code_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, Onboarding *o) {
	if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) && !(state & GDK_SHIFT_MASK)) {
		if (o->has_join_key)
			join(o);
		return TRUE;
	}
	return FALSE;
}

static void join_form_changed(Onboarding *o) { gtk_widget_set_visible(o->join_problem, FALSE); }

static void join(Onboarding *o) {
	if (!o->has_join_key)
		return;
	g_autoptr(BerestaStorageSettings) s = beresta_storage_form_get_settings(o->join_form);
	const char *problem					= storage_problem(s);
	if (problem) {
		gtk_label_set_text(GTK_LABEL(o->join_problem), problem);
		gtk_widget_set_visible(o->join_problem, TRUE);
		beresta_storage_form_focus_first_empty(o->join_form);
		return;
	}
	g_autoptr(GError) error = NULL;
	// the controller's first round (a whole one) brings the library
	if (!save_settings(s, &error) || !finish(o, o->join_key, TRUE, &error))
		alert(o, error);
}

static GtkWidget *code_field(Onboarding *o) {
	GtkWidget *view = gtk_text_view_new();
	o->code			= GTK_TEXT_VIEW(view);
	gtk_text_view_set_wrap_mode(o->code, GTK_WRAP_CHAR);
	gtk_text_view_set_accepts_tab(o->code, FALSE);
	gtk_text_view_set_left_margin(o->code, 8);
	gtk_text_view_set_right_margin(o->code, 8);
	gtk_text_view_set_top_margin(o->code, 6);
	gtk_text_view_set_bottom_margin(o->code, 6);
	gtk_text_view_set_input_hints(o->code, GTK_INPUT_HINT_NO_SPELLCHECK | GTK_INPUT_HINT_NO_EMOJI);
	gtk_widget_add_css_class(view, "monospace");
	gtk_widget_add_css_class(view, "beresta-small-mono");
	gtk_accessible_update_property(GTK_ACCESSIBLE(view), GTK_ACCESSIBLE_PROPERTY_LABEL, C_("Sync", "beresta:1:… or XXXXX-XXXXX-…"), -1);
	gtk_text_buffer_create_tag(gtk_text_view_get_buffer(o->code), "no-hyphens", "insert-hyphens", FALSE, NULL);
	g_signal_connect(gtk_text_view_get_buffer(o->code), "insert-text", G_CALLBACK(code_inserted), o);
	g_signal_connect(gtk_text_view_get_buffer(o->code), "delete-range", G_CALLBACK(code_deleted), o);
	g_signal_connect_swapped(gtk_text_view_get_buffer(o->code), "changed", G_CALLBACK(code_changed), o);
	g_signal_connect(view, "paste-clipboard", G_CALLBACK(code_paste), o);
	GtkEventController *keys = gtk_event_controller_key_new();
	g_signal_connect(keys, "key-pressed", G_CALLBACK(code_key), o);
	gtk_widget_add_controller(view, keys);

	GtkWidget *scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 56);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 56);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);

	o->code_placeholder = gtk_label_new(C_("Sync", "beresta:1:… or XXXXX-XXXXX-…"));
	gtk_widget_add_css_class(o->code_placeholder, "dim-label");
	gtk_widget_add_css_class(o->code_placeholder, "monospace");
	gtk_widget_add_css_class(o->code_placeholder, "beresta-small-mono");
	gtk_widget_set_halign(o->code_placeholder, GTK_ALIGN_START);
	gtk_widget_set_valign(o->code_placeholder, GTK_ALIGN_START);
	gtk_widget_set_margin_start(o->code_placeholder, 8);
	gtk_widget_set_margin_top(o->code_placeholder, 6);
	gtk_widget_set_can_target(o->code_placeholder, FALSE);
	GtkWidget *overlay = gtk_overlay_new();
	gtk_overlay_set_child(GTK_OVERLAY(overlay), scroll);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), o->code_placeholder);
	gtk_widget_add_css_class(overlay, "beresta-code-box");
	gtk_widget_set_overflow(overlay, GTK_OVERFLOW_HIDDEN);
	gtk_widget_set_hexpand(overlay, TRUE);
	return overlay;
}

static void drop_enter_leave(GtkDropTarget *t, double x, double y, GtkWidget *square) { gtk_widget_add_css_class(square, "dropping"); }

static void drop_leave(GtkDropTarget *t, GtkWidget *square) { gtk_widget_remove_css_class(square, "dropping"); }

// the square for a picture of the QR code: dropped there, or clicked to choose one
static GtkWidget *drop_square(Onboarding *o) {
	GtkWidget *square = gtk_button_new();
	gtk_widget_add_css_class(square, "flat");
	gtk_widget_add_css_class(square, "beresta-qr-drop");
	gtk_widget_set_size_request(square, 96, 96);
	gtk_widget_set_valign(square, GTK_ALIGN_START);
	gtk_widget_set_tooltip_text(square, C_("Sync", "Drop an image of the QR code here"));
	o->drop_stack	  = gtk_stack_new();
	GtkWidget *finder = gtk_image_new_from_icon_name("beresta-qr-code-symbolic");
	gtk_image_set_pixel_size(GTK_IMAGE(finder), 40);
	gtk_widget_add_css_class(finder, "dim-label");
	o->drop_picture = gtk_picture_new();
	gtk_picture_set_content_fit(GTK_PICTURE(o->drop_picture), GTK_CONTENT_FIT_CONTAIN);
	gtk_stack_add_child(GTK_STACK(o->drop_stack), finder);
	gtk_stack_add_child(GTK_STACK(o->drop_stack), o->drop_picture);
	gtk_button_set_child(GTK_BUTTON(square), o->drop_stack);
	g_signal_connect_swapped(square, "clicked", G_CALLBACK(choose_image), o);
	GtkDropTarget *target = gtk_drop_target_new(G_TYPE_INVALID, GDK_ACTION_COPY);
	gtk_drop_target_set_gtypes(target, (GType[]){GDK_TYPE_TEXTURE, G_TYPE_FILE}, 2);
	g_signal_connect(target, "drop", G_CALLBACK(dropped), square);
	g_signal_connect(target, "enter", G_CALLBACK(drop_enter_leave), square);
	g_signal_connect(target, "leave", G_CALLBACK(drop_leave), square);
	gtk_widget_add_controller(square, GTK_EVENT_CONTROLLER(target));
	return square;
}

static void push_join(Onboarding *o) {
	o->has_join_key = FALSE;
	GtkWidget *box	= gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
	const char *intro =
			beresta_qr_can_decode()
					? C_("Sync",
							  "On a device that has your notes, choose “Add Another Device…” in Beresta's menu, then drop a screenshot of "
							  "its QR code here or paste its text. You can also type your recovery key.")
					: C_("Sync", "On a device that has your notes, choose “Add Another Device…” in Beresta's menu, then copy its text and "
								 "paste it here. You can also type your recovery key.");
	gtk_box_append(GTK_BOX(box), beresta_sync_label(intro, FALSE));

	GtkWidget *code_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	o->drop_stack = o->drop_picture = NULL;
	if (beresta_qr_can_decode())
		gtk_box_append(GTK_BOX(code_row), drop_square(o));
	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_box_append(GTK_BOX(right), code_field(o));
	if (beresta_qr_can_decode()) {
		GtkWidget *choose = gtk_button_new_with_label(C_("Sync", "Choose Image…"));
		gtk_widget_set_halign(choose, GTK_ALIGN_START);
		g_signal_connect_swapped(choose, "clicked", G_CALLBACK(choose_image), o);
		gtk_box_append(GTK_BOX(right), choose);
	}
	gtk_widget_set_hexpand(right, TRUE);
	gtk_box_append(GTK_BOX(code_row), right);
	gtk_box_append(GTK_BOX(box), code_row);

	GtkWidget *status_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	o->code_icon		  = gtk_image_new();
	gtk_widget_set_valign(o->code_icon, GTK_ALIGN_START);
	gtk_widget_set_margin_top(o->code_icon, 1);
	o->code_status = beresta_sync_label("", FALSE);
	gtk_box_append(GTK_BOX(status_row), o->code_icon);
	gtk_box_append(GTK_BOX(status_row), o->code_status);
	gtk_box_append(GTK_BOX(box), status_row);

	o->storage_section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	o->join_form	   = BERESTA_STORAGE_FORM(beresta_storage_form_new(C_("Sync", "None: Set Up Later")));
	g_signal_connect_swapped(o->join_form, "changed", G_CALLBACK(join_form_changed), o);
	g_signal_connect_swapped(o->join_form, "activate", G_CALLBACK(join), o);
	gtk_box_append(GTK_BOX(o->storage_section), GTK_WIDGET(o->join_form));
	o->join_problem = problem_label();
	gtk_box_append(GTK_BOX(o->storage_section), o->join_problem);
	gtk_box_append(GTK_BOX(box), o->storage_section);

	o->join_button = bottom(gtk_button_new_with_label(C_("Sync", "Join")));
	g_signal_connect_swapped(o->join_button, "clicked", G_CALLBACK(join), o);
	gtk_box_append(GTK_BOX(box), o->join_button);

	set_code_status(o, NULL, FALSE);
	update_join(o);
	AdwNavigationPage *p = page(o, "join", C_("Sync", "Join an Existing Library"), box, o->join_button);
	g_object_set_data(G_OBJECT(p), "beresta-focus", o->code);
	push(o, p);
}

// going back to the start forgets the code
static void popped(AdwNavigationView *nav, AdwNavigationPage *p, Onboarding *o) {
	if (g_strcmp0(adw_navigation_page_get_tag(p), "join") == 0) {
		o->has_join_key = FALSE;
		explicit_bzero(o->join_key, sizeof o->join_key);
		o->code = NULL;
	}
}


/* ==== welcome ==== */

static GtkWidget *welcome(Onboarding *o, GtkWidget **def) {
	GtkWidget *box	= gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	GtkWidget *icon = gtk_image_new_from_icon_name(BERESTA_APP_ID);
	gtk_image_set_pixel_size(GTK_IMAGE(icon), 72);
	// run from the build tree the icon is not installed: better none than a broken one
	gtk_widget_set_visible(icon, gtk_icon_theme_has_icon(gtk_icon_theme_get_for_display(gdk_display_get_default()), BERESTA_APP_ID));
	gtk_box_append(GTK_BOX(box), icon);
	GtkWidget *title = gtk_label_new(C_("Sync", "Welcome to Beresta"));
	gtk_widget_add_css_class(title, "title-1");
	gtk_widget_set_margin_top(title, 6);
	gtk_widget_set_margin_bottom(title, 6);
	gtk_box_append(GTK_BOX(box), title);
	GtkWidget *sub = beresta_sync_label(
			C_("Sync", "Notes that stay yours: encrypted on your devices and synced through a storage that you choose."), FALSE);
	gtk_label_set_justify(GTK_LABEL(sub), GTK_JUSTIFY_CENTER);
	gtk_label_set_xalign(GTK_LABEL(sub), 0.5);
	gtk_widget_add_css_class(sub, "dim-label");
	gtk_widget_set_margin_bottom(sub, 20);
	gtk_box_append(GTK_BOX(box), sub);

	GtkWidget *create = beresta_sync_pill(C_("Sync", "Create a New Library"), TRUE, 260);
	g_signal_connect_swapped(create, "clicked", G_CALLBACK(push_key), o);
	gtk_box_append(GTK_BOX(box), create);
	GtkWidget *create_note = beresta_sync_label(C_("Sync", "Start fresh on this computer. You will get a recovery key to keep."), TRUE);
	gtk_label_set_justify(GTK_LABEL(create_note), GTK_JUSTIFY_CENTER);
	gtk_label_set_xalign(GTK_LABEL(create_note), 0.5);
	gtk_widget_set_margin_start(create_note, 60);
	gtk_widget_set_margin_end(create_note, 60);
	gtk_widget_set_margin_bottom(create_note, 14);
	gtk_box_append(GTK_BOX(box), create_note);

	GtkWidget *joinb = beresta_sync_pill(C_("Sync", "Join an Existing Library"), FALSE, 260);
	g_signal_connect_swapped(joinb, "clicked", G_CALLBACK(push_join), o);
	gtk_box_append(GTK_BOX(box), joinb);
	GtkWidget *join_note = beresta_sync_label(
			C_("Sync", "Your notes are already on another device: bring them here with its code or your recovery key."), TRUE);
	gtk_label_set_justify(GTK_LABEL(join_note), GTK_JUSTIFY_CENTER);
	gtk_label_set_xalign(GTK_LABEL(join_note), 0.5);
	gtk_widget_set_margin_start(join_note, 60);
	gtk_widget_set_margin_end(join_note, 60);
	gtk_box_append(GTK_BOX(box), join_note);
	*def = create;
	return box;
}

void beresta_onboarding_present(GtkApplication *app, BerestaOnboardingDone done, gpointer data) {
	beresta_sync_style_init();
	Onboarding *o = g_new0(Onboarding, 1);
	o->done		  = done;
	o->data		  = data;
	GtkWidget *w  = adw_application_window_new(app);
	o->window	  = GTK_WINDOW(w);
	g_object_set_data_full(G_OBJECT(w), "beresta-onboarding", o, onboarding_free);
	gtk_window_set_title(o->window, C_("Sync", "Welcome to Beresta"));
	gtk_window_set_resizable(o->window, FALSE);
	g_signal_connect(w, "close-request", G_CALLBACK(close_request), o);

	o->nav = ADW_NAVIGATION_VIEW(adw_navigation_view_new());
	g_signal_connect(o->nav, "popped", G_CALLBACK(popped), o);
	GtkWidget *def		 = NULL;
	GtkWidget *content	 = welcome(o, &def);
	AdwNavigationPage *p = page(o, "welcome", NULL, content, def);
	adw_navigation_view_add(o->nav, p);
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(w), GTK_WIDGET(o->nav));
	gtk_window_set_default_widget(o->window, def);
	gtk_window_present(o->window);
}
