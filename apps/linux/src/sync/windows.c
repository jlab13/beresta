#include <string.h>

#include "core/errors.h"
#include "core/i18n.h"
#include "sync/pairing.h"
#include "sync/status.h"
#include "sync/sync.h"
#include "sync/widgets.h"

// the status texts grow older while nothing happens ("2 min ago")
#define TICK_S 30

// Preferences: the text's width with the page's margins
#define PREFS_WIDTH 560

// the windows of a kind: each opening replaces the previous one
static AdwDialog *preferences_dialog, *recovery_dialog, *pairing_dialog;

static gint64 now_ms(void) { return g_get_real_time() / 1000; }

// a dialog shown in place of the one before it
static void replace(AdwDialog **slot, AdwDialog *dialog) {
	if (*slot)
		adw_dialog_force_close(*slot);
	*slot = dialog;
	g_object_add_weak_pointer(G_OBJECT(dialog), (gpointer *)slot);
}

static gboolean close_dialog(GtkWidget *widget, GVariant *args, gpointer data) { return adw_dialog_close(ADW_DIALOG(widget)); }

// Ctrl+W closes the dialog, not the window under it (the window's close is an accelerator)
static void close_on_ctrl_w(AdwDialog *dialog) {
	GtkEventController *c = gtk_shortcut_controller_new();
	gtk_event_controller_set_propagation_phase(c, GTK_PHASE_CAPTURE);
	gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(c),
			gtk_shortcut_new(gtk_shortcut_trigger_parse_string("<Control>w"), gtk_callback_action_new(close_dialog, NULL, NULL)));
	gtk_widget_add_controller(GTK_WIDGET(dialog), c);
}

static void set_tone(GtkWidget *w, BerestaSyncTone tone) {
	gtk_widget_remove_css_class(w, "success");
	gtk_widget_remove_css_class(w, "warning");
	gtk_widget_remove_css_class(w, "dim-label");
	gtk_widget_add_css_class(w, tone == BERESTA_SYNC_TONE_SUCCESS	? "success"
								: tone == BERESTA_SYNC_TONE_WARNING ? "warning"
																	: "dim-label");
}


/* ==== the status button (docs/ui.md §2.7) ==== */

typedef struct {
	BerestaSync *sync;
	GtkWidget *icon, *label;
	guint tick;
} Status;

static void status_free(gpointer p) {
	Status *s = p;
	g_clear_handle_id(&s->tick, g_source_remove);
	g_clear_object(&s->sync);
	g_free(s);
}

static void status_update(GtkWidget *button) {
	Status *s					 = g_object_get_data(G_OBJECT(button), "beresta-status");
	const GError *error			 = beresta_sync_get_error(s->sync);
	const BerestaSyncState state = beresta_sync_get_status(s->sync);
	gboolean warning			 = FALSE;
	gtk_image_set_from_icon_name(GTK_IMAGE(s->icon), beresta_sync_status_icon(state, error ? error->code : 0, &warning));
	set_tone(s->icon, warning ? BERESTA_SYNC_TONE_WARNING : BERESTA_SYNC_TONE_DIM);
	g_autofree char *text = beresta_sync_get_message(s->sync);
	gtk_label_set_text(GTK_LABEL(s->label), text);
	// the error, else the storage when sync is on
	g_autofree char *tip = NULL;
	if (error)
		tip = g_strdup(error->message);
	else if (state != BERESTA_SYNC_OFF) {
		g_autoptr(BerestaStorageSettings) settings = beresta_sync_get_settings(s->sync);
		tip										   = beresta_storage_settings_summary(settings);
	}
	gtk_widget_set_tooltip_text(button, tip);
	gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, text, GTK_ACCESSIBLE_PROPERTY_DESCRIPTION,
			C_("Sync", "Opens the sync settings"), -1);
}

static gboolean status_tick(gpointer button) {
	status_update(button);
	return G_SOURCE_CONTINUE;
}

static void status_map(GtkWidget *button) {
	Status *s = g_object_get_data(G_OBJECT(button), "beresta-status");
	g_clear_handle_id(&s->tick, g_source_remove);
	s->tick = g_timeout_add_seconds(TICK_S, status_tick, button);
	status_update(button);
}

static void status_unmap(GtkWidget *button) {
	Status *s = g_object_get_data(G_OBJECT(button), "beresta-status");
	g_clear_handle_id(&s->tick, g_source_remove);
}

static void status_clicked(GtkWidget *button) {
	Status *s = g_object_get_data(G_OBJECT(button), "beresta-status");
	beresta_sync_present_preferences(s->sync, button);
}

GtkWidget *beresta_sync_status_new(BerestaSync *sync) {
	beresta_sync_style_init();
	Status *s		  = g_new0(Status, 1);
	s->sync			  = g_object_ref(sync);
	GtkWidget *button = gtk_button_new();
	gtk_widget_add_css_class(button, "flat");
	gtk_widget_add_css_class(button, "beresta-sync-status");
	gtk_widget_set_cursor_from_name(button, "pointer");
	gtk_widget_set_margin_start(button, 6);
	gtk_widget_set_margin_end(button, 6);
	gtk_widget_set_margin_bottom(button, 4);
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	s->icon		   = gtk_image_new();
	s->label	   = gtk_label_new(NULL);
	gtk_label_set_ellipsize(GTK_LABEL(s->label), PANGO_ELLIPSIZE_END);
	gtk_label_set_xalign(GTK_LABEL(s->label), 0);
	gtk_widget_set_hexpand(s->label, TRUE);
	gtk_widget_add_css_class(s->label, "caption");
	gtk_widget_add_css_class(s->label, "dim-label");
	gtk_box_append(GTK_BOX(row), s->icon);
	gtk_box_append(GTK_BOX(row), s->label);
	gtk_button_set_child(GTK_BUTTON(button), row);
	g_object_set_data_full(G_OBJECT(button), "beresta-status", s, status_free);
	g_signal_connect_object(sync, "changed", G_CALLBACK(status_update), button, G_CONNECT_SWAPPED);
	g_signal_connect(button, "map", G_CALLBACK(status_map), NULL);
	g_signal_connect(button, "unmap", G_CALLBACK(status_unmap), NULL);
	g_signal_connect(button, "clicked", G_CALLBACK(status_clicked), NULL);
	status_update(button);
	return button;
}


/* ==== Preferences: Sync (docs/ui.md §2.6) ==== */

typedef struct {
	AdwDialog *dialog;
	BerestaSync *sync;
	BerestaStorageForm *form;
	GtkWidget *spinner, *icon, *status, *off, *save;
	gboolean checking; // Check and Save: the round that follows tells how it went
	char *problem;
	guint tick;
} Prefs;

static void prefs_free(gpointer p) {
	Prefs *prefs = p;
	g_clear_handle_id(&prefs->tick, g_source_remove);
	g_clear_object(&prefs->sync);
	g_free(prefs->problem);
	g_free(prefs);
}

// the height of what the page holds now: the dialog grows and shrinks with the kind's fields (its
// width stays; follows-content-size would take the narrow natural width too)
static void prefs_fit(Prefs *p) {
	GtkWidget *child = adw_dialog_get_child(p->dialog);
	int natural		 = 0;
	if (child)
		gtk_widget_measure(child, GTK_ORIENTATION_VERTICAL, PREFS_WIDTH, NULL, &natural, NULL, NULL);
	if (natural > 0)
		adw_dialog_set_content_height(p->dialog, natural);
}

static void prefs_update(Prefs *p) {
	const BerestaSyncState state			= beresta_sync_get_status(p->sync);
	g_autoptr(BerestaStorageSettings) inuse = beresta_sync_get_settings(p->sync);
	g_autofree char *summary				= beresta_storage_settings_summary(inuse);
	const char *icon						= NULL;
	BerestaSyncTone tone					= BERESTA_SYNC_TONE_DIM;
	g_autofree char *text = beresta_sync_detail_text(state, beresta_sync_get_error(p->sync), p->problem, p->checking, summary,
			beresta_sync_get_last_sync(p->sync), now_ms(), &icon, &tone);
	gtk_label_set_text(GTK_LABEL(p->status), text);
	gtk_widget_set_visible(p->spinner, !icon);
	gtk_widget_set_visible(p->icon, icon != NULL);
	if (icon)
		gtk_image_set_from_icon_name(GTK_IMAGE(p->icon), icon);
	set_tone(p->icon, tone);
	gtk_widget_set_sensitive(p->off, state != BERESTA_SYNC_OFF);
	prefs_fit(p);
}

static gboolean prefs_tick(gpointer data) {
	prefs_update(data);
	return G_SOURCE_CONTINUE;
}

static void set_problem(Prefs *p, const char *problem) {
	g_free(p->problem);
	p->problem = g_strdup(problem);
}

static void prefs_form_changed(Prefs *p) {
	set_problem(p, NULL);
	prefs_update(p);
}

static void prefs_sync_changed(Prefs *p) {
	if (p->checking && beresta_sync_get_status(p->sync) != BERESTA_SYNC_RUNNING) {
		p->checking			= FALSE;
		const GError *error = beresta_sync_get_error(p->sync);
		if (error && error->code == BRS_ERR_AUTH)
			beresta_storage_form_focus_credentials(p->form);
	}
	prefs_update(p);
}

static void prefs_refill(Prefs *p) {
	g_autoptr(BerestaStorageSettings) now = beresta_sync_get_settings(p->sync);
	beresta_storage_form_set_settings(p->form, now);
}

static void turn_off(Prefs *p) {
	g_autoptr(BerestaStorageSettings) s = beresta_sync_get_settings(p->sync);
	s->kind								= BERESTA_STORAGE_NONE;
	g_autoptr(GError) error				= NULL;
	p->checking							= FALSE;
	set_problem(p, beresta_sync_apply_settings(p->sync, s, &error) ? NULL : error->message);
	prefs_refill(p);
	prefs_update(p);
}

static void check_and_save(Prefs *p) {
	g_autoptr(BerestaStorageSettings) s = beresta_storage_form_get_settings(p->form);
	if (s->kind == BERESTA_STORAGE_NONE) {
		turn_off(p);
		return;
	}
	set_problem(p, beresta_storage_settings_problem(s));
	if (p->problem) {
		prefs_update(p);
		beresta_storage_form_focus_first_empty(p->form);
		return;
	}
	g_autoptr(GError) error = NULL;
	p->checking				= TRUE;
	if (!beresta_sync_apply_settings(p->sync, s, &error)) {
		p->checking = FALSE;
		set_problem(p, error->message);
	}
	prefs_refill(p);
	prefs_update(p);
}

static void prefs_sync_changed_cb(AdwDialog *dialog) { prefs_sync_changed(g_object_get_data(G_OBJECT(dialog), "beresta-prefs")); }

static void prefs_closed(AdwDialog *dialog) {
	Prefs *p = g_object_get_data(G_OBJECT(dialog), "beresta-prefs");
	g_clear_handle_id(&p->tick, g_source_remove);
}

void beresta_sync_present_preferences(BerestaSync *sync, GtkWidget *parent) {
	beresta_sync_style_init();
	AdwDialog *dialog = adw_preferences_dialog_new();
	adw_dialog_set_title(dialog, C_("Sync", "Sync"));
	adw_dialog_set_content_width(dialog, PREFS_WIDTH);
	close_on_ctrl_w(dialog);
	Prefs *p  = g_new0(Prefs, 1);
	p->dialog = dialog;
	p->sync	  = g_object_ref(sync);
	g_object_set_data_full(G_OBJECT(dialog), "beresta-prefs", p, prefs_free);

	AdwPreferencesPage *page = ADW_PREFERENCES_PAGE(adw_preferences_page_new());
	adw_preferences_page_set_title(page, C_("Sync", "Sync"));
	adw_preferences_page_set_icon_name(page, "beresta-sync-ok-symbolic");
	adw_preferences_page_set_description(page,
			C_("Sync", "Beresta encrypts the notes on this computer and keeps them in a storage that your "
					   "devices share. You choose the storage; it never sees what your notes say."));

	p->form = BERESTA_STORAGE_FORM(beresta_storage_form_new(C_("Sync", "Off")));
	g_signal_connect_swapped(p->form, "changed", G_CALLBACK(prefs_form_changed), p);
	g_signal_connect_swapped(p->form, "activate", G_CALLBACK(check_and_save), p);
	adw_preferences_page_add(page, ADW_PREFERENCES_GROUP(p->form));

	// the status line and the buttons
	AdwPreferencesGroup *bottom = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
	GtkWidget *status_row		= gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	p->spinner					= adw_spinner_new();
	gtk_widget_set_size_request(p->spinner, 16, 16);
	gtk_widget_set_valign(p->spinner, GTK_ALIGN_START);
	p->icon = gtk_image_new();
	gtk_widget_set_valign(p->icon, GTK_ALIGN_START);
	gtk_widget_set_margin_top(p->icon, 1);
	p->status = beresta_sync_label("", FALSE);
	gtk_label_set_selectable(GTK_LABEL(p->status), TRUE);
	gtk_box_append(GTK_BOX(status_row), p->spinner);
	gtk_box_append(GTK_BOX(status_row), p->icon);
	gtk_box_append(GTK_BOX(status_row), p->status);
	adw_preferences_group_add(bottom, status_row);

	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_widget_set_margin_top(buttons, 18);
	p->off = gtk_button_new_with_label(C_("Sync", "Turn Off Sync"));
	gtk_widget_add_css_class(p->off, "pill");
	p->save = gtk_button_new_with_label(C_("Sync", "Check and Save"));
	gtk_widget_add_css_class(p->save, "pill");
	gtk_widget_add_css_class(p->save, "suggested-action");
	gtk_widget_set_hexpand(p->off, TRUE);
	gtk_widget_set_halign(p->off, GTK_ALIGN_START);
	g_signal_connect_swapped(p->off, "clicked", G_CALLBACK(turn_off), p);
	g_signal_connect_swapped(p->save, "clicked", G_CALLBACK(check_and_save), p);
	gtk_box_append(GTK_BOX(buttons), p->off);
	gtk_box_append(GTK_BOX(buttons), p->save);
	adw_preferences_group_add(bottom, buttons);
	adw_preferences_page_add(page, bottom);

	adw_preferences_dialog_add(ADW_PREFERENCES_DIALOG(dialog), page);
	adw_dialog_set_default_widget(dialog, p->save);
	prefs_refill(p);
	prefs_update(p);
	g_signal_connect_object(sync, "changed", G_CALLBACK(prefs_sync_changed_cb), dialog, G_CONNECT_SWAPPED);
	g_signal_connect(dialog, "closed", G_CALLBACK(prefs_closed), NULL);
	p->tick = g_timeout_add_seconds(TICK_S, prefs_tick, p);

	replace(&preferences_dialog, dialog);
	adw_dialog_present(dialog, parent);
	// credentials refused: straight to the field that needs them
	const GError *error = beresta_sync_get_error(sync);
	if (error && error->code == BRS_ERR_AUTH)
		beresta_storage_form_focus_credentials(p->form);
}


/* ==== the recovery key and adding a device (docs/ui.md §2.6) ==== */

// a dialog with a title in its content, the content and Done
static AdwDialog *sheet(const char *title, const char *icon, GtkWidget *content, GtkWidget *done) {
	beresta_sync_style_init();
	AdwDialog *dialog = adw_dialog_new();
	adw_dialog_set_title(dialog, title);
	adw_dialog_set_content_width(dialog, BERESTA_SYNC_TEXT_WIDTH + 2 * 24);
	close_on_ctrl_w(dialog);
	GtkWidget *view	  = adw_toolbar_view_new();
	GtkWidget *header = adw_header_bar_new();
	adw_header_bar_set_show_title(ADW_HEADER_BAR(header), FALSE);
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
	gtk_widget_set_margin_start(box, 24);
	gtk_widget_set_margin_end(box, 24);
	gtk_widget_set_margin_bottom(box, 20);
	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	if (icon) {
		GtkWidget *image = gtk_image_new_from_icon_name(icon);
		gtk_image_set_pixel_size(GTK_IMAGE(image), 22);
		gtk_widget_add_css_class(image, "accent");
		gtk_box_append(GTK_BOX(head), image);
	}
	GtkWidget *label = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_label_set_wrap(GTK_LABEL(label), TRUE);
	gtk_widget_add_css_class(label, "title-3");
	gtk_accessible_update_property(GTK_ACCESSIBLE(label), GTK_ACCESSIBLE_PROPERTY_LEVEL, 1, -1);
	gtk_box_append(GTK_BOX(head), label);
	gtk_box_append(GTK_BOX(box), head);
	gtk_box_append(GTK_BOX(box), content);

	gtk_widget_add_css_class(done, "pill");
	gtk_widget_add_css_class(done, "suggested-action");
	gtk_widget_set_halign(done, GTK_ALIGN_END);
	gtk_widget_set_margin_top(done, 6);
	g_signal_connect_swapped(done, "clicked", G_CALLBACK(adw_dialog_close), dialog);
	gtk_box_append(GTK_BOX(box), done);

	GtkWidget *scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), box);
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), scroll);
	adw_dialog_set_child(dialog, view);
	adw_dialog_set_default_widget(dialog, done);
	adw_dialog_set_focus(dialog, done);
	return dialog;
}

void beresta_sync_present_recovery_key(BerestaSync *sync, GtkWidget *parent) {
	GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
	gtk_box_append(GTK_BOX(content),
			beresta_sync_label(C_("Sync", "With this key your notes open on a new device, or on this computer again if "
										  "it is lost or replaced. Beresta has no copy of it and cannot restore it for you."),
					FALSE));
	g_autofree char *key = beresta_pairing_recovery_key(beresta_library_get_key(beresta_sync_get_library(sync)));
	gtk_box_append(GTK_BOX(content), beresta_recovery_key_view_new(key));
	explicit_bzero(key, strlen(key));
	gtk_box_append(GTK_BOX(content),
			beresta_sync_note("dialog-warning-symbolic", TRUE,
					C_("Sync", "Keep it safe and private: anyone who has it can read your notes. A password manager, or "
							   "a printout in a safe place, is a good home for it.")));
	AdwDialog *dialog =
			sheet(C_("Sync", "Recovery Key"), "dialog-password-symbolic", content, gtk_button_new_with_label(C_("Sync", "Done")));
	replace(&recovery_dialog, dialog);
	adw_dialog_present(dialog, parent);
}

static const char *pairing_note(BerestaStorageKind kind) {
	switch (kind) {
	case BERESTA_STORAGE_NONE:
		return C_("Sync", "Sync is off, so the code carries only the key. Set up the same storage on both devices to sync them.");
	case BERESTA_STORAGE_FOLDER:
		return C_("Sync", "The new device needs the same folder, kept in sync by Syncthing, Dropbox or another service. If its path there "
						  "differs, choose it when joining.");
	case BERESTA_STORAGE_S3:
		return C_("Sync", "The S3 access keys are not in the code: type them on the new device.");
	case BERESTA_STORAGE_WEBDAV:
		return C_("Sync", "The WebDAV user and password are not in the code: type them on the new device.");
	case BERESTA_STORAGE_RELAY:
		break;
	}
	return NULL;
}

void beresta_sync_present_add_device(BerestaSync *sync, GtkWidget *parent) {
	g_autoptr(BerestaStorageSettings) settings = beresta_sync_get_settings(sync);
	g_autofree char *uri					   = beresta_storage_settings_uri(settings, FALSE);
	g_autofree char *text					   = beresta_pairing_text(beresta_library_get_key(beresta_sync_get_library(sync)), uri);

	GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
	gtk_box_append(GTK_BOX(content),
			beresta_sync_label(C_("Sync", "On the new device, open Beresta and choose “Join an Existing Library”. "
										  "Drop a screenshot of this code there, or copy the text below and paste it."),
					FALSE));
	g_autoptr(GdkTexture) code = beresta_qr_texture(text);
	GtkWidget *qr			   = beresta_qr_view_new(code, 220);
	gtk_accessible_update_property(GTK_ACCESSIBLE(qr), GTK_ACCESSIBLE_PROPERTY_LABEL, C_("Sync", "QR code for adding a device"), -1);
	// a QR code wants a light quiet zone in the dark style too
	GtkWidget *frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_add_css_class(frame, "beresta-qr-frame");
	gtk_widget_set_halign(frame, GTK_ALIGN_CENTER);
	gtk_box_append(GTK_BOX(frame), qr);
	gtk_box_append(GTK_BOX(content), frame);

	GtkWidget *row	 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	GtkWidget *label = gtk_label_new(text);
	gtk_label_set_selectable(GTK_LABEL(label), TRUE);
	gtk_label_set_wrap(GTK_LABEL(label), TRUE);
	gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_CHAR);
	// a dash at the break would read as part of the code
	PangoAttrList *attrs = pango_attr_list_new();
	pango_attr_list_insert(attrs, pango_attr_insert_hyphens_new(FALSE));
	gtk_label_set_attributes(GTK_LABEL(label), attrs);
	pango_attr_list_unref(attrs);
	gtk_label_set_xalign(GTK_LABEL(label), 0);
	gtk_label_set_width_chars(GTK_LABEL(label), 20);
	gtk_label_set_max_width_chars(GTK_LABEL(label), 20);
	gtk_widget_set_hexpand(label, TRUE);
	gtk_widget_set_valign(label, GTK_ALIGN_START);
	gtk_widget_add_css_class(label, "monospace");
	gtk_widget_add_css_class(label, "beresta-small-mono");
	GtkWidget *copy = beresta_sync_copy_button(text);
	gtk_widget_set_valign(copy, GTK_ALIGN_START);
	gtk_box_append(GTK_BOX(row), label);
	gtk_box_append(GTK_BOX(row), copy);
	gtk_box_append(GTK_BOX(content), row);

	const char *note = pairing_note(settings->kind);
	if (note)
		gtk_box_append(GTK_BOX(content), beresta_sync_note("help-about-symbolic", FALSE, note));
	gtk_box_append(GTK_BOX(content),
			beresta_sync_note("dialog-warning-symbolic", TRUE,
					C_("Sync", "The code holds the key to your notes: show it only to your own devices, and don't send it "
							   "through apps you don't trust.")));
	explicit_bzero(text, strlen(text));

	AdwDialog *dialog = sheet(C_("Sync", "Add Another Device"), NULL, content, gtk_button_new_with_label(C_("Sync", "Done")));
	replace(&pairing_dialog, dialog);
	adw_dialog_present(dialog, parent);
}
