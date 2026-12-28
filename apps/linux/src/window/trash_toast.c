#include "window/trash_toast.h"

#include "core/i18n.h"

typedef struct {
	BerestaTrashUndo *undo;
	AdwToast *toast; // the one shown, NULL when none
	guint step;		 // the deletion it is for
} Toasts;

#define KEY "beresta-trash-toasts"

static Toasts *toasts_of(AdwToastOverlay *overlay) { return g_object_get_data(G_OBJECT(overlay), KEY); }

static void on_dismissed(AdwToast *toast, AdwToastOverlay *overlay) {
	Toasts *t = toasts_of(overlay);
	if (t && t->toast == toast)
		g_clear_object(&t->toast);
}

static void dismiss(Toasts *t) {
	g_autoptr(AdwToast) toast = g_steal_pointer(&t->toast);
	if (toast)
		adw_toast_dismiss(toast);
}

static void on_undo_clicked(AdwToast *toast, AdwToastOverlay *overlay) {
	Toasts *t = toasts_of(overlay);
	if (t->toast == toast && t->step == beresta_trash_undo_get_step(t->undo, NULL))
		beresta_trash_undo_undo(t->undo);
}

static void on_trashed(BerestaTrashUndo *undo, AdwToastOverlay *overlay) {
	Toasts *t = toasts_of(overlay);
	dismiss(t);
	guint n = 0;
	t->step = beresta_trash_undo_get_step(undo, &n);
	if (!t->step)
		return;
	g_autofree char *title = n == 1 ? g_strdup(C_("Window", "Note deleted"))
									: g_strdup_printf(NPC_("Window", "%lu note deleted", "%lu notes deleted", n), (unsigned long)n);
	AdwToast *toast		   = adw_toast_new(title);
	adw_toast_set_button_label(toast, C_("Menu", "Undo"));
	g_signal_connect_object(toast, "button-clicked", G_CALLBACK(on_undo_clicked), overlay, 0);
	g_signal_connect_object(toast, "dismissed", G_CALLBACK(on_dismissed), overlay, 0);
	t->toast = g_object_ref(toast);
	adw_toast_overlay_add_toast(overlay, toast);
}

static void on_changed(BerestaTrashUndo *undo, AdwToastOverlay *overlay) {
	Toasts *t = toasts_of(overlay);
	if (t->toast && t->step != beresta_trash_undo_get_step(undo, NULL))
		dismiss(t);
}

static void on_failed(BerestaTrashUndo *undo, const GError *error, AdwToastOverlay *overlay) {
	AdwDialog *alert = adw_alert_dialog_new(C_("NoteList", "The note could not be changed."), error->message);
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(alert), "close", C_("NoteList", "OK"));
	adw_dialog_present(alert, GTK_WIDGET(overlay));
}

static void toasts_free(gpointer data) {
	Toasts *t = data;
	g_clear_object(&t->toast);
	g_object_unref(t->undo);
	g_free(t);
}

GtkWidget *beresta_trash_toast_new(BerestaTrashUndo *undo, GtkWidget *content) {
	GtkWidget *overlay = adw_toast_overlay_new();
	Toasts *t		   = g_new0(Toasts, 1);
	t->undo			   = g_object_ref(undo);
	g_object_set_data_full(G_OBJECT(overlay), KEY, t, toasts_free);
	g_signal_connect_object(undo, "trashed", G_CALLBACK(on_trashed), overlay, 0);
	g_signal_connect_object(undo, "changed", G_CALLBACK(on_changed), overlay, 0);
	g_signal_connect_object(undo, "failed", G_CALLBACK(on_failed), overlay, 0);
	adw_toast_overlay_set_child(ADW_TOAST_OVERLAY(overlay), content);
	return overlay;
}
