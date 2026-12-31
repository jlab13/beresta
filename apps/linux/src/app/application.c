#include "app/application.h"

#include <string.h>

#include "app/shortcuts.h"
#include "attachments/attachment_presenter.h"
#include "core/errors.h"
#include "core/i18n.h"
#include "core/keyring.h"
#include "core/settings.h"
#include "editor/note_window.h"
#include "window/main_window.h"

// the decrypted copies of attachments kept (docs/api.md §14)
#define CACHE_BYTES (1024ull * 1024 * 1024)
#define DAY_MS (24ll * 3600 * 1000)

struct _BerestaApplication {
	AdwApplication parent_instance;
	char *library_path; // --library
	char *key_file;		// --key-file
	BerestaLibrary *library;
	BerestaSync *sync;
	GtkWindow *main_window; // weak
	gboolean onboarding;
	gboolean joined; // the first run joined a library: sync it all at once
	guint maintain_timer;
};

G_DEFINE_FINAL_TYPE(BerestaApplication, beresta_application, ADW_TYPE_APPLICATION)


/* ==== keys (docs/ui.md §6.2) ==== */

static const struct {
	const char *action;
	const char *keys[4];
} accels[] = {
		{"app.preferences",				   {"<Ctrl>comma"}								},
		{"app.quit",					   {"<Ctrl>q"}									},
		{"app.sync-now",				   {"<Ctrl>r"}									},
		{"app.shortcuts",				   {"<Ctrl>question"}							},
		{"app.font-bigger",				   {"<Ctrl>plus", "<Ctrl>equal", "<Ctrl>KP_Add"}},
		{"app.font-smaller",			   {"<Ctrl>minus", "<Ctrl>KP_Subtract"}			},
		{"app.font-reset",				   {"<Ctrl>0", "<Ctrl>KP_0"}					},
		{"app.toggle-markdown",			   {"<Ctrl>slash", "<Ctrl>KP_Divide"}			},
		{"win.close",					   {"<Ctrl>w"}									},
		{"win.focus-search",			   {"<Ctrl><Shift>f"}							},
		{"win.focus-folders",			   {"<Ctrl>1"}									},
		{"win.focus-list",				   {"<Ctrl>2"}									},
		{"win.focus-note",				   {"<Ctrl>3"}									},
		{"win.toggle-sidebar",			   {"F9"}										},
		{"win.fullscreen",				   {"F11"}										},
		{"sidebar.new-folder",			   {"<Ctrl><Shift>n"}							},
		{"list.new-note",				   {"<Ctrl>n"}									},
		{"note.open-in-window",			   {"<Ctrl><Alt>o"}								},
		{"note.pin",					   {"<Ctrl><Alt>p"}								},
		{"editor.undo",					   {"<Ctrl>z"}									},
		{"editor.redo",					   {"<Ctrl><Shift>z", "<Ctrl>y"}				},
		{"editor.select-all",			   {"<Ctrl>a"}									},
		{"editor.paste-plain",			   {"<Ctrl><Shift>v"}							},
		{"editor.find",					   {"<Ctrl>f"}									},
		{"editor.find-replace",			   {"<Ctrl>h"}									},
		{"editor.find-next",			   {"<Ctrl>g"}									},
		{"editor.find-previous",		   {"<Ctrl><Shift>g"}							},
		{"editor.find-selection",		   {"<Ctrl>e"}									},
		{"editor.attach-file",			   {"<Ctrl><Shift>a"}							},
		{"editor.format-title",			   {"<Ctrl><Shift>t"}							},
		{"editor.format-heading",		   {"<Ctrl><Shift>h"}							},
		{"editor.format-subheading",	   {"<Ctrl><Shift>j"}							},
		{"editor.format-body",			   {"<Ctrl><Shift>b"}							},
		{"editor.format-monostyle",		   {"<Ctrl><Shift>m"}							},
		{"editor.bulleted-list",		   {"<Ctrl><Shift>7", "<Ctrl><Shift>ampersand"} },
		{"editor.dashed-list",			   {"<Ctrl><Shift>8", "<Ctrl><Shift>asterisk"}	},
		{"editor.numbered-list",		   {"<Ctrl><Shift>9", "<Ctrl><Shift>parenleft"} },
		{"editor.checklist",			   {"<Ctrl><Shift>l"}							},
		{"editor.mark-checked",			   {"<Ctrl><Alt>u"}								},
		{"editor.quote",				   {"<Ctrl>apostrophe"}							},
		{"editor.bold",					   {"<Ctrl>b"}									},
		{"editor.italic",				   {"<Ctrl>i"}									},
		{"editor.strikethrough",		   {"<Ctrl><Shift>x"}							},
		{"editor.add-link",				   {"<Ctrl>k"}									},
		{"editor.insert-divider",		   {"<Ctrl>l"}									},
		{"editor.insert-table",			   {"<Alt><Shift>t"}							},
		{"editor.table-add-row-above",	   {"<Alt><Shift>Up"}							},
		{"editor.table-add-row-below",	   {"<Alt><Shift>Down"}							},
		{"editor.table-add-column-before", {"<Alt><Shift>Left"}							},
		{"editor.table-add-column-after",  {"<Alt><Shift>Right"}						},
		{"editor.indent",				   {"<Ctrl>bracketright"}						},
		{"editor.outdent",				   {"<Ctrl>bracketleft"}						},
		{"editor.move-item-up",			   {"<Alt>Up"}									},
		{"editor.move-item-down",		   {"<Alt>Down"}								},
		{"editor.focus-list",			   {"<Ctrl>Return", "<Ctrl>KP_Enter"}			},
};


/* ==== the library ==== */

static void fatal(BerestaApplication *self, const char *detail) {
	AdwDialog *alert = adw_alert_dialog_new(C_("App", "Beresta cannot open the library."), detail);
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(alert), "quit", C_("App", "Quit"));
	g_signal_connect_swapped(alert, "response", G_CALLBACK(g_application_quit), self);
	g_application_hold(G_APPLICATION(self));
	adw_dialog_present(alert, NULL);
}

static gboolean onboarding_done(const uint8_t *key, gboolean joined, GError **error, gpointer data);

static void on_wrong_key_response(AdwAlertDialog *alert, const char *response, BerestaApplication *self) {
	if (g_strcmp0(response, "key") == 0) {
		// the first run again: joining with the library's own key opens it and keeps that key
		self->onboarding = TRUE;
		beresta_onboarding_present(GTK_APPLICATION(self), onboarding_done, self);
	} else
		g_application_quit(G_APPLICATION(self));
}

// the key kept here does not open the library (the keyring is another library's, or the file was
// put here from elsewhere): quitting was the only way, at every start; the library's own
// recovery key is another
static void wrong_key(BerestaApplication *self) {
	AdwDialog *alert = adw_alert_dialog_new(C_("App", "Beresta cannot open the library."),
			C_("App", "The key kept on this computer is not the key of this library. Enter the library’s own recovery key to open it."));
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(alert), "quit", C_("App", "Quit"), "key", C_("App", "Enter Recovery Key…"), NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(alert), "key", ADW_RESPONSE_SUGGESTED);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(alert), "key");
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(alert), "quit");
	g_signal_connect(alert, "response", G_CALLBACK(on_wrong_key_response), self);
	// held until the first run ends (onboarding_done) or the app quits
	g_application_hold(G_APPLICATION(self));
	adw_dialog_present(alert, NULL);
}

static gboolean maintain(gpointer data) {
	BerestaApplication *self = data;
	if (!self->library)
		return G_SOURCE_CONTINUE;
	gint64 now = g_get_real_time() / 1000, last = g_settings_get_int64(beresta_settings(), "last-maintenance");
	// one that failed (the database busy) is tried again at the next hour
	if ((now - last >= DAY_MS || now < last) && beresta_library_maintain(self->library))
		g_settings_set_int64(beresta_settings(), "last-maintenance", now);
	return G_SOURCE_CONTINUE;
}

static void show_main_window(BerestaApplication *self) {
	if (!self->main_window) {
		self->main_window = GTK_WINDOW(beresta_main_window_new(GTK_APPLICATION(self), self->library, self->sync));
		g_object_add_weak_pointer(G_OBJECT(self->main_window), (gpointer *)&self->main_window);
	}
	gtk_window_present(self->main_window);
}

static gboolean open_library(BerestaApplication *self, const uint8_t key[BRS_KEY_LEN], GError **error) {
	g_autofree char *path = self->library_path ? g_strdup(self->library_path) : beresta_library_default_path();
	self->library		  = beresta_library_open(path, key, error);
	return self->library != NULL;
}

// the library is open: what works on it starts
static void library_opened(BerestaApplication *self) {
	beresta_library_trim_cache(self->library, CACHE_BYTES);
	maintain(self);
	self->maintain_timer = g_timeout_add_seconds(3600, maintain, self);
	self->sync			 = beresta_sync_new(self->library);
	g_object_bind_property(self->sync, "can-sync-now", g_action_map_lookup_action(G_ACTION_MAP(self), "sync-now"), "enabled",
			G_BINDING_SYNC_CREATE);
	for (const char *const *a = (const char *const[]){"preferences", "show-recovery-key", "add-device", NULL}; *a; a++)
		g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(self), *a)), TRUE);
}

// the key is kept only once it has opened the library: one that does not (a library of another
// key is here already) would be loaded at every start, each ending in "cannot open the library"
// with no way back to the first run
static gboolean onboarding_done(const uint8_t *key, gboolean joined, GError **error, gpointer data) {
	BerestaApplication *self = data;
	if (key) {
		g_autofree char *path	 = self->library_path ? g_strdup(self->library_path) : beresta_library_default_path();
		g_autoptr(GError) failed = NULL;
		self->library			 = beresta_library_open_and_keep_key(path, key, &failed);
		if (!self->library) {
			if (beresta_error_code(failed) == BRS_ERR_CRYPTO)
				g_set_error_literal(error, BERESTA_ERROR, BRS_ERR_CRYPTO,
						C_("App", "This computer already has a library, and this key does not open it. Join it with its own "
								  "recovery key."));
			else
				g_propagate_error(error, g_steal_pointer(&failed));
			return FALSE;
		}
		library_opened(self);
		show_main_window(self);
		if (joined)
			beresta_sync_now(self->sync);
	}
	self->onboarding = FALSE;
	g_application_release(G_APPLICATION(self));
	return TRUE;
}

static void beresta_application_activate(GApplication *app) {
	BerestaApplication *self = BERESTA_APPLICATION(app);
	if (self->onboarding)
		return;
	if (self->library) {
		show_main_window(self);
		return;
	}
	uint8_t key[BRS_KEY_LEN];
	g_autoptr(GError) error = NULL;
	if (beresta_keyring_load_key(key, &error)) {
		if (open_library(self, key, &error)) {
			library_opened(self);
			show_main_window(self);
		} else if (beresta_error_code(error) == BRS_ERR_CRYPTO)
			wrong_key(self);
		else
			fatal(self, error->message);
		explicit_bzero(key, sizeof key);
		return;
	}
	if (error) {
		fatal(self, error->message);
		return;
	}
	// no key yet: the first run (the hold keeps the app between its windows)
	self->onboarding = TRUE;
	g_application_hold(app);
	beresta_onboarding_present(GTK_APPLICATION(self), onboarding_done, self);
}


/* ==== app.* ==== */

static GtkWidget *active_window(BerestaApplication *self) { return GTK_WIDGET(gtk_application_get_active_window(GTK_APPLICATION(self))); }

static void app_quit(GSimpleAction *a, GVariant *p, gpointer data) {
	BerestaApplication *self = data;
	if (self->main_window)
		gtk_window_close(self->main_window);
	g_application_quit(G_APPLICATION(self));
}

static void app_preferences(GSimpleAction *a, GVariant *p, gpointer data) {
	BerestaApplication *self = data;
	if (self->sync)
		beresta_sync_present_preferences(self->sync, active_window(self));
}

static void app_sync_now(GSimpleAction *a, GVariant *p, gpointer data) {
	BerestaApplication *self = data;
	if (self->sync)
		beresta_sync_now(self->sync);
}

static void app_recovery_key(GSimpleAction *a, GVariant *p, gpointer data) {
	BerestaApplication *self = data;
	if (self->sync)
		beresta_sync_present_recovery_key(self->sync, active_window(self));
}

static void app_add_device(GSimpleAction *a, GVariant *p, gpointer data) {
	BerestaApplication *self = data;
	if (self->sync)
		beresta_sync_present_add_device(self->sync, active_window(self));
}

static void app_shortcuts(GSimpleAction *a, GVariant *p, gpointer data) { beresta_shortcuts_present(active_window(data)); }

static void app_about(GSimpleAction *a, GVariant *p, gpointer data) {
	AdwDialog *about = adw_about_dialog_new();
	adw_about_dialog_set_application_name(ADW_ABOUT_DIALOG(about), "Beresta");
	adw_about_dialog_set_application_icon(ADW_ABOUT_DIALOG(about), BERESTA_APP_ID);
	adw_about_dialog_set_version(ADW_ABOUT_DIALOG(about), BERESTA_VERSION);
	adw_about_dialog_set_comments(ADW_ABOUT_DIALOG(about),
			C_("App", "Notes in Markdown with folders, tags, checklists, tables and attachments, synced end-to-end encrypted "
					  "through a storage of your choice."));
	adw_dialog_present(about, active_window(data));
}

static void app_open_note(GSimpleAction *a, GVariant *p, gpointer data) {
	BerestaApplication *self = data;
	if (self->library)
		beresta_note_window_present(GTK_APPLICATION(self), self->library, g_variant_get_string(p, NULL));
}

// the steps of the text size (docs/ui.md §5.15)
static const int font_steps[] = {10, 11, 12, 13, 14, 15, 16, 17, 18, 20, 22, 24, 28, 32, 36};

static void step_font(int dir) {
	GSettings *s = beresta_settings();
	int size = g_settings_get_int(s, "font-size"), next = size;
	if (dir == 0)
		next = 15;
	for (guint i = 0; dir > 0 && i < G_N_ELEMENTS(font_steps); i++)
		if (font_steps[i] > size) {
			next = font_steps[i];
			break;
		}
	for (int i = G_N_ELEMENTS(font_steps) - 1; dir < 0 && i >= 0; i--)
		if (font_steps[i] < size) {
			next = font_steps[i];
			break;
		}
	if (next != size)
		g_settings_set_int(s, "font-size", next);
}

// every editor follows the setting (editor/style.c)
static void app_toggle_markdown(GSimpleAction *a, GVariant *p, gpointer data) {
	GSettings *s = beresta_settings();
	g_settings_set_boolean(s, "formatted-view", !g_settings_get_boolean(s, "formatted-view"));
}

static void app_font_bigger(GSimpleAction *a, GVariant *p, gpointer data) { step_font(1); }
static void app_font_smaller(GSimpleAction *a, GVariant *p, gpointer data) { step_font(-1); }
static void app_font_reset(GSimpleAction *a, GVariant *p, gpointer data) { step_font(0); }

static const GActionEntry app_entries[] = {
		{.name = "quit", .activate = app_quit},
		{.name = "preferences", .activate = app_preferences},
		{.name = "sync-now", .activate = app_sync_now},
		{.name = "show-recovery-key", .activate = app_recovery_key},
		{.name = "add-device", .activate = app_add_device},
		{.name = "shortcuts", .activate = app_shortcuts},
		{.name = "about", .activate = app_about},
		{.name = "open-note", .activate = app_open_note, .parameter_type = "s"},
		{.name = "toggle-markdown", .activate = app_toggle_markdown},
		{.name = "font-bigger", .activate = app_font_bigger},
		{.name = "font-smaller", .activate = app_font_smaller},
		{.name = "font-reset", .activate = app_font_reset},
};


/* ==== life ==== */

static void beresta_application_startup(GApplication *app) {
	G_APPLICATION_CLASS(beresta_application_parent_class)->startup(app);
	BerestaApplication *self = BERESTA_APPLICATION(app);
	g_action_map_add_action_entries(G_ACTION_MAP(self), app_entries, G_N_ELEMENTS(app_entries), self);
	// until the library is open
	for (const char *const *a = (const char *const[]){"preferences", "sync-now", "show-recovery-key", "add-device", NULL}; *a; a++)
		g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(self), *a)), FALSE);
	for (guint i = 0; i < G_N_ELEMENTS(accels); i++)
		gtk_application_set_accels_for_action(GTK_APPLICATION(self), accels[i].action, accels[i].keys);
	// not installed: the app's icon from the sources (About, the first run, the windows)
	if (beresta_run_from_build_tree())
		gtk_icon_theme_add_search_path(gtk_icon_theme_get_for_display(gdk_display_get_default()), BERESTA_SOURCE_ICONDIR);
	gtk_window_set_default_icon_name(BERESTA_APP_ID);
	beresta_attachments_remove_temporary_copies();
}

static void beresta_application_shutdown(GApplication *app) {
	BerestaApplication *self = BERESTA_APPLICATION(app);
	beresta_note_window_close_all(GTK_APPLICATION(self));
	g_clear_handle_id(&self->maintain_timer, g_source_remove);
	if (self->sync)
		beresta_sync_shutdown(self->sync);
	if (self->library) {
		beresta_library_flush(self->library);
		beresta_library_close(self->library);
	}
	beresta_attachments_remove_temporary_copies();
	G_APPLICATION_CLASS(beresta_application_parent_class)->shutdown(app);
}

static int beresta_application_handle_local_options(GApplication *app, GVariantDict *options) {
	BerestaApplication *self = BERESTA_APPLICATION(app);
	const char *s			 = NULL;
	if (g_variant_dict_lookup(options, "library", "^&ay", &s))
		self->library_path = g_canonicalize_filename(s, NULL);
	if (g_variant_dict_lookup(options, "key-file", "^&ay", &s)) {
		self->key_file = g_canonicalize_filename(s, NULL);
		beresta_keyring_set_key_file(self->key_file);
	}
	return -1;
}

static void beresta_application_dispose(GObject *obj) {
	BerestaApplication *self = BERESTA_APPLICATION(obj);
	g_clear_object(&self->sync);
	g_clear_object(&self->library);
	G_OBJECT_CLASS(beresta_application_parent_class)->dispose(obj);
}

static void beresta_application_finalize(GObject *obj) {
	BerestaApplication *self = BERESTA_APPLICATION(obj);
	g_free(self->library_path);
	g_free(self->key_file);
	G_OBJECT_CLASS(beresta_application_parent_class)->finalize(obj);
}

static void beresta_application_class_init(BerestaApplicationClass *klass) {
	G_OBJECT_CLASS(klass)->dispose					 = beresta_application_dispose;
	G_OBJECT_CLASS(klass)->finalize					 = beresta_application_finalize;
	G_APPLICATION_CLASS(klass)->startup				 = beresta_application_startup;
	G_APPLICATION_CLASS(klass)->shutdown			 = beresta_application_shutdown;
	G_APPLICATION_CLASS(klass)->activate			 = beresta_application_activate;
	G_APPLICATION_CLASS(klass)->handle_local_options = beresta_application_handle_local_options;
}

static void beresta_application_init(BerestaApplication *self) {
	static const GOptionEntry options[] = {
			{"library", 0, 0, G_OPTION_ARG_FILENAME, NULL, "Open this library (a database file) instead of the user's", "PATH"},
			{"key-file", 0, 0, G_OPTION_ARG_FILENAME, NULL, "Keep the key in this file and the secrets beside it, not in the keyring",
			 "PATH"},
			{NULL},
	};
	g_application_add_main_option_entries(G_APPLICATION(self), options);
}

BerestaApplication *beresta_application_new(int argc, char **argv) {
	GApplicationFlags flags = G_APPLICATION_DEFAULT_FLAGS;
	for (int i = 1; i < argc; i++)
		if (g_str_has_prefix(argv[i], "--library") || g_str_has_prefix(argv[i], "--key-file"))
			flags |= G_APPLICATION_NON_UNIQUE;
	return g_object_new(BERESTA_TYPE_APPLICATION, "application-id", BERESTA_APP_ID, "flags", flags, "resource-base-path",
			"/net/jlab13/beresta", NULL);
}

BerestaLibrary *beresta_application_get_library(BerestaApplication *self) { return self->library; }

BerestaSync *beresta_application_get_sync(BerestaApplication *self) { return self->sync; }

GtkWindow *beresta_application_get_main_window(BerestaApplication *self) { return self->main_window; }
