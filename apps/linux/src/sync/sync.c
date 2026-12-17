#include "sync/sync.h"

#include "core/i18n.h"
#include "core/keyring.h"

/* a stand-in until sync is written: always off */

struct _BerestaSync {
	GObject parent_instance;
	BerestaLibrary *library;
};

G_DEFINE_FINAL_TYPE(BerestaSync, beresta_sync, G_TYPE_OBJECT)

static void beresta_sync_dispose(GObject *obj) {
	g_clear_object(&BERESTA_SYNC(obj)->library);
	G_OBJECT_CLASS(beresta_sync_parent_class)->dispose(obj);
}

static void beresta_sync_get_property(GObject *obj, guint id, GValue *value, GParamSpec *pspec) { g_value_set_boolean(value, FALSE); }

static void beresta_sync_class_init(BerestaSyncClass *klass) {
	G_OBJECT_CLASS(klass)->dispose		= beresta_sync_dispose;
	G_OBJECT_CLASS(klass)->get_property = beresta_sync_get_property;
	g_object_class_install_property(G_OBJECT_CLASS(klass), 1,
			g_param_spec_boolean("can-sync-now", NULL, NULL, FALSE, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
}

static void beresta_sync_init(BerestaSync *self) {}

BerestaSync *beresta_sync_new(BerestaLibrary *library) {
	BerestaSync *self = g_object_new(BERESTA_TYPE_SYNC, NULL);
	self->library	  = g_object_ref(library);
	return self;
}

void beresta_sync_shutdown(BerestaSync *self) {}

void beresta_sync_now(BerestaSync *self) {}

gboolean beresta_sync_get_can_sync_now(BerestaSync *self) { return FALSE; }

GtkWidget *beresta_sync_status_new(BerestaSync *self) {
	GtkWidget *button = gtk_button_new_with_label(C_("Sync", "Sync Off"));
	gtk_widget_add_css_class(button, "flat");
	return button;
}

void beresta_sync_present_preferences(BerestaSync *self, GtkWidget *parent) {}

void beresta_sync_present_recovery_key(BerestaSync *self, GtkWidget *parent) {}

void beresta_sync_present_add_device(BerestaSync *self, GtkWidget *parent) {}

void beresta_onboarding_present(GtkApplication *app, BerestaOnboardingDone done, gpointer data) {
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	g_autoptr(GError) error = NULL;
	if (!beresta_keyring_save_key(key, &error)) {
		g_warning("%s", error->message);
		done(NULL, FALSE, data);
		return;
	}
	done(key, FALSE, data);
}
