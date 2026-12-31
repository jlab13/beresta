#ifndef BERESTA_ATTACHMENTS_ATTACHMENT_OPEN_H
#define BERESTA_ATTACHMENTS_ATTACHMENT_OPEN_H

/* =========================================================
 * attachments for other apps (docs/ui.md §5.10): the decrypted copies named as the attachment
 * ("Beresta Open/<id>/<name>") and the pasted images waiting to be attached ("Beresta Paste/"),
 * both under $XDG_CACHE_HOME/beresta; the preview (GNOME's Sushi over D-Bus) and opening with
 * the system's app
 * ========================================================= */

#include <gtk/gtk.h>

G_BEGIN_DECLS

// $XDG_CACHE_HOME/beresta/<name>
char *beresta_attachments_temporary_dir(const char *name);
#define BERESTA_OPEN_DIR "Beresta Open"
#define BERESTA_PASTE_DIR "Beresta Paste"

// a fresh copy of path in "Beresta Open/<id>/<name>" (directories 0700); copies made a day ago
// or earlier go first (but the one on the clipboard). Copied off the main loop (a large file
// takes a while where copies cannot share its blocks); the last copy stays, whole, until the new
// one takes its place. callback: on the main loop, never before this returns
void beresta_attachment_named_copy_async(const char *path, const char *id, const char *name, GCancellable *cancellable,
		GAsyncReadyCallback callback, gpointer data);
// the copy, or NULL and the error
GFile *beresta_attachment_named_copy_finish(GAsyncResult *result, GError **error);
// the copy that is on the clipboard now: kept by the cleanup of old copies
void beresta_attachments_keep_copy(GFile *file);
// removes the copies older than max_age seconds
void beresta_attachments_remove_old_copies(gint64 max_age);

// whether GNOME's previewer (Sushi) answers on the session bus; asked once, in the background.
// Until the answer: TRUE (a preview falls back to opening anyway)
gboolean beresta_attachments_can_preview(void);
// Sushi shows the file (toggle: hides it if it shows this one already); without Sushi the
// system's app opens it
void beresta_attachment_preview(GtkWindow *parent, GFile *file, gboolean toggle);
// closes Sushi if this app opened it
void beresta_attachment_preview_close(void);
// the system's app for the file (GtkFileLauncher); done (may be NULL) is called once, with the
// error or NULL (also when the user dismissed the app chooser)
void beresta_attachment_launch(GtkWindow *parent, GFile *file, void (*done)(GError *error, gpointer data), gpointer data);

// tests: instead of Sushi and the system's app the hook gets the file (preview: TRUE for
// Sushi's); can_preview stands for Sushi's answer and no bus is asked. NULL: the real ones
typedef void (*BerestaAttachmentLaunchHook)(GFile *file, gboolean preview, gpointer data);
void beresta_attachments_set_launch_hook(BerestaAttachmentLaunchHook hook, gboolean can_preview, gpointer data);

G_END_DECLS

#endif // BERESTA_ATTACHMENTS_ATTACHMENT_OPEN_H
