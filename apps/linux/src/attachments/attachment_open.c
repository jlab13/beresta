#include "attachments/attachment_open.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <string.h>

#ifdef GDK_WINDOWING_X11
#include <gdk/x11/gdkx.h>
#endif
#ifdef GDK_WINDOWING_WAYLAND
#include <gdk/wayland/gdkwayland.h>
#endif

#include "attachments/attachment_presenter.h"

#define DAY_SECONDS (24 * 3600)


/* ==== the temporary directories ==== */

/* Under $XDG_CACHE_HOME/beresta rather than /tmp: per user and private without a name of our
 * own (several users share /tmp), on disk rather than in memory (/tmp and $XDG_RUNTIME_DIR are
 * tmpfs: a decrypted video would take RAM), and normally on the filesystem of the library's own
 * decrypted cache, so a copy may be a reflink. Removed at start and at quit (application.c). */
char *beresta_attachments_temporary_dir(const char *name) { return g_build_filename(g_get_user_cache_dir(), "beresta", name, NULL); }

static void remove_tree(const char *path) {
	GStatBuf st;
	if (g_lstat(path, &st) < 0)
		return;
	if (S_ISDIR(st.st_mode)) {
		GDir *dir = g_dir_open(path, 0, NULL);
		if (dir) {
			const char *name;
			while ((name = g_dir_read_name(dir))) {
				g_autofree char *child = g_build_filename(path, name, NULL);
				remove_tree(child);
			}
			g_dir_close(dir);
		}
		g_rmdir(path);
	} else
		g_remove(path);
}

// the copy on the clipboard (other apps may paste it a while later)
static char *kept_copy;

void beresta_attachments_keep_copy(GFile *file) {
	g_free(kept_copy);
	kept_copy = file ? g_file_get_path(file) : NULL;
}

void beresta_attachments_remove_old_copies(gint64 max_age) {
	g_autofree char *root = beresta_attachments_temporary_dir(BERESTA_OPEN_DIR);
	GDir *dir			  = g_dir_open(root, 0, NULL);
	if (!dir)
		return;
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	const char *name;
	while ((name = g_dir_read_name(dir))) {
		g_autofree char *path = g_build_filename(root, name, NULL);
		GStatBuf st;
		// the directory's date is when its last copy was made: an app has long read what it opened
		if (g_lstat(path, &st) < 0 || now - (gint64)st.st_mtime < max_age)
			continue;
		g_autofree char *prefix = g_strconcat(path, G_DIR_SEPARATOR_S, NULL);
		if (kept_copy && g_str_has_prefix(kept_copy, prefix))
			continue;
		remove_tree(path);
	}
	g_dir_close(dir);
}

void beresta_attachments_remove_temporary_copies(void) {
	g_autofree char *open  = beresta_attachments_temporary_dir(BERESTA_OPEN_DIR);
	g_autofree char *paste = beresta_attachments_temporary_dir(BERESTA_PASTE_DIR);
	remove_tree(open);
	remove_tree(paste);
	g_clear_pointer(&kept_copy, g_free);
}

// a name the file system takes: no '/', not hidden, at most 255 bytes with the extension kept
static char *file_name(const char *name, const char *id, const char *path) {
	char *n = g_strdup(name ? name : "");
	g_strdelimit(n, "/", '-');
	if (!*n || n[0] == '.') {
		g_free(n);
		const char *ext = strrchr(path, '.');
		const char *sep = strrchr(path, G_DIR_SEPARATOR);
		return g_strconcat(id, ext && (!sep || ext > sep) ? ext : "", NULL);
	}
	if (strlen(n) > 255) {
		const char *ext		  = strrchr(n, '.');
		gsize keep			  = ext && strlen(ext) < 32 ? strlen(ext) : 0;
		const char *end		  = g_utf8_find_prev_char(n, n + 255 - keep + 1);
		g_autofree char *head = g_strndup(n, end ? (gsize)(end - n) : 0);
		char *out			  = g_strconcat(head, keep ? ext : "", NULL);
		g_free(n);
		return out;
	}
	return n;
}

static gboolean make_private_dir(const char *dir, GError **error) {
	if (g_mkdir_with_parents(dir, 0700) < 0 || g_chmod(dir, 0700) < 0) {
		int e = errno;
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(e), "%s", g_strerror(e));
		return FALSE;
	}
	return TRUE;
}

typedef struct {
	char *part; // what is written, beside dest
	char *dest;
} NamedCopy;

static void named_copy_free(gpointer data) {
	NamedCopy *c = data;
	g_free(c->part);
	g_free(c->dest);
	g_free(c);
}

static void named_copy_done(GObject *src, GAsyncResult *res, gpointer data) {
	g_autoptr(GTask) task = data;
	NamedCopy *c		  = g_task_get_task_data(task);
	GError *error		  = NULL;
	if (!g_file_copy_finish(G_FILE(src), res, &error)) {
		g_remove(c->part);
		g_task_return_error(task, error);
		return;
	}
	// a fresh copy each time (an app may have changed the last one), whole from its first moment:
	// an app still opening the last one or another copy of the same attachment never sees a part
	if (g_rename(c->part, c->dest) < 0) {
		int e = errno;
		g_remove(c->part);
		g_task_return_new_error(task, G_FILE_ERROR, g_file_error_from_errno(e), "%s", g_strerror(e));
		return;
	}
	g_task_return_pointer(task, g_file_new_for_path(c->dest), g_object_unref);
}

void beresta_attachment_named_copy_async(const char *path, const char *id, const char *name, GCancellable *cancellable,
		GAsyncReadyCallback callback, gpointer data) {
	static guint serial;
	GTask *task = g_task_new(NULL, cancellable, callback, data);
	g_task_set_source_tag(task, beresta_attachment_named_copy_async);
	beresta_attachments_remove_old_copies(DAY_SECONDS);
	g_autofree char *root = beresta_attachments_temporary_dir(BERESTA_OPEN_DIR);
	g_autofree char *safe = g_strdup(id);
	g_strdelimit(safe, "/.", '-');
	g_autofree char *dir  = g_build_filename(root, safe, NULL);
	g_autofree char *base = file_name(name, safe, path);
	GError *error		  = NULL;
	if (!make_private_dir(root, &error) || !make_private_dir(dir, &error)) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	NamedCopy *c = g_new0(NamedCopy, 1);
	c->dest		 = g_build_filename(dir, base, NULL);
	// hidden: no attachment's copy has such a name (file_name())
	g_autofree char *part_name = g_strdup_printf(".part-%u", ++serial);
	c->part					   = g_build_filename(dir, part_name, NULL);
	g_task_set_task_data(task, c, named_copy_free);
	g_autoptr(GFile) src  = g_file_new_for_path(path);
	g_autoptr(GFile) part = g_file_new_for_path(c->part);
	g_file_copy_async(src, part, G_FILE_COPY_OVERWRITE, G_PRIORITY_DEFAULT, cancellable, NULL, NULL, named_copy_done, task);
}

GFile *beresta_attachment_named_copy_finish(GAsyncResult *result, GError **error) {
	g_return_val_if_fail(g_task_is_valid(result, NULL), NULL);
	return g_task_propagate_pointer(G_TASK(result), error);
}


/* ==== the preview: GNOME's Sushi (org.gnome.NautilusPreviewer) ==== */

#define SUSHI_NAME "org.gnome.NautilusPreviewer"
#define SUSHI_PATH "/org/gnome/NautilusPreviewer"
#define SUSHI_IFACE "org.gnome.NautilusPreviewer2"

static BerestaAttachmentLaunchHook launch_hook;
static gpointer launch_hook_data;
static gboolean hook_can_preview;

void beresta_attachments_set_launch_hook(BerestaAttachmentLaunchHook hook, gboolean can_preview, gpointer data) {
	launch_hook		 = hook;
	launch_hook_data = data;
	hook_can_preview = can_preview;
}

static int sushi_state; // 0: not asked yet, 1: answers, -1: not there
static gboolean sushi_asking;
static gboolean sushi_shown;

static void activatable_cb(GObject *src, GAsyncResult *res, gpointer data) {
	g_autoptr(GVariant) r		  = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
	g_autofree const char **names = NULL;
	if (r)
		g_variant_get(r, "(^a&s)", &names);
	sushi_state	 = names && g_strv_contains(names, SUSHI_NAME) ? 1 : -1;
	sushi_asking = FALSE;
}

static void has_owner_cb(GObject *src, GAsyncResult *res, gpointer data) {
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
	gboolean owned		  = FALSE;
	if (r)
		g_variant_get(r, "(b)", &owned);
	if (owned) {
		sushi_state	 = 1;
		sushi_asking = FALSE;
		return;
	}
	// not running: installed, it starts when called
	g_dbus_connection_call(G_DBUS_CONNECTION(src), "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
			"ListActivatableNames", NULL, G_VARIANT_TYPE("(as)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, activatable_cb, NULL);
}

static void ask_bus_cb(GObject *src, GAsyncResult *res, gpointer data) {
	g_autoptr(GDBusConnection) bus = g_bus_get_finish(res, NULL);
	if (!bus) {
		sushi_state	 = -1;
		sushi_asking = FALSE;
		return;
	}
	g_dbus_connection_call(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
			g_variant_new("(s)", SUSHI_NAME), G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, has_owner_cb, NULL);
}

gboolean beresta_attachments_can_preview(void) {
	if (launch_hook)
		return hook_can_preview;
	if (sushi_state == 0 && !sushi_asking) {
		sushi_asking = TRUE;
		g_bus_get(G_BUS_TYPE_SESSION, NULL, ask_bus_cb, NULL);
	}
	return sushi_state >= 0;
}

typedef struct {
	GtkWindow *parent; // weak
	GFile *file;
	gboolean toggle;
	char *handle;
} PreviewCall;

static void preview_call_free(PreviewCall *c) {
	g_clear_weak_pointer(&c->parent);
	g_object_unref(c->file);
	g_free(c->handle);
	g_free(c);
}

static void show_file_cb(GObject *src, GAsyncResult *res, gpointer data) {
	PreviewCall *c			= data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GVariant) r	= g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &error);
	if (r)
		sushi_shown = TRUE;
	else {
		// no Sushi after all: the system's app shows it
		sushi_state = -1;
		beresta_attachment_launch(c->parent, c->file, NULL, NULL);
	}
	preview_call_free(c);
}

static void preview_bus_cb(GObject *src, GAsyncResult *res, gpointer data) {
	PreviewCall *c				   = data;
	g_autoptr(GDBusConnection) bus = g_bus_get_finish(res, NULL);
	if (!bus) {
		sushi_state = -1;
		beresta_attachment_launch(c->parent, c->file, NULL, NULL);
		preview_call_free(c);
		return;
	}
	g_autofree char *uri = g_file_get_uri(c->file);
	g_dbus_connection_call(bus, SUSHI_NAME, SUSHI_PATH, SUSHI_IFACE, "ShowFile",
			g_variant_new("(ssb)", uri, c->handle ? c->handle : "", c->toggle), NULL, G_DBUS_CALL_FLAGS_NONE, 10000, NULL, show_file_cb, c);
}

#ifdef GDK_WINDOWING_WAYLAND
// the handle Sushi got last: kept while it may show (Sushi stays above our window)
static GdkToplevel *exported_toplevel;
static char *exported_handle;

static void drop_exported(void) {
	if (exported_toplevel && exported_handle)
		gdk_wayland_toplevel_drop_exported_handle(exported_toplevel, exported_handle);
	g_clear_weak_pointer(&exported_toplevel);
	g_clear_pointer(&exported_handle, g_free);
}

static void exported_cb(GdkToplevel *toplevel, const char *handle, gpointer data) {
	PreviewCall *c = data;
	drop_exported();
	g_set_weak_pointer(&exported_toplevel, toplevel);
	exported_handle = g_strdup(handle);
	c->handle		= g_strdup_printf("wayland:%s", handle);
	g_bus_get(G_BUS_TYPE_SESSION, NULL, preview_bus_cb, c);
}
#endif

void beresta_attachment_preview(GtkWindow *parent, GFile *file, gboolean toggle) {
	if (launch_hook) {
		launch_hook(file, hook_can_preview, launch_hook_data);
		return;
	}
	if (!beresta_attachments_can_preview()) {
		beresta_attachment_launch(parent, file, NULL, NULL);
		return;
	}
	PreviewCall *c = g_new0(PreviewCall, 1);
	g_set_weak_pointer(&c->parent, parent);
	c->file				= g_object_ref(file);
	c->toggle			= toggle;
	GdkSurface *surface = parent ? gtk_native_get_surface(GTK_NATIVE(parent)) : NULL;
#ifdef GDK_WINDOWING_X11
	if (surface && GDK_IS_X11_SURFACE(surface))
		c->handle = g_strdup_printf("x11:%lx", (unsigned long)gdk_x11_surface_get_xid(surface));
#endif
#ifdef GDK_WINDOWING_WAYLAND
	if (surface && GDK_IS_WAYLAND_TOPLEVEL(surface) && gdk_wayland_toplevel_export_handle(GDK_TOPLEVEL(surface), exported_cb, c, NULL))
		return;
#endif
	g_bus_get(G_BUS_TYPE_SESSION, NULL, preview_bus_cb, c);
}

static void close_bus_cb(GObject *src, GAsyncResult *res, gpointer data) {
	g_autoptr(GDBusConnection) bus = g_bus_get_finish(res, NULL);
	if (bus)
		g_dbus_connection_call(bus, SUSHI_NAME, SUSHI_PATH, SUSHI_IFACE, "Close", NULL, NULL, G_DBUS_CALL_FLAGS_NO_AUTO_START, 2000, NULL,
				NULL, NULL);
}

void beresta_attachment_preview_close(void) {
	if (!sushi_shown)
		return;
	sushi_shown = FALSE;
	g_bus_get(G_BUS_TYPE_SESSION, NULL, close_bus_cb, NULL);
#ifdef GDK_WINDOWING_WAYLAND
	drop_exported();
#endif
}


/* ==== the system's app ==== */

typedef struct {
	void (*done)(GError *error, gpointer data);
	gpointer data;
} LaunchCall;

static void launch_cb(GObject *src, GAsyncResult *res, gpointer data) {
	LaunchCall *c			= data;
	g_autoptr(GError) error = NULL;
	if (!gtk_file_launcher_launch_finish(GTK_FILE_LAUNCHER(src), res, &error) &&
			(g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) ||
					g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED)))
		g_clear_error(&error);
	if (c->done)
		c->done(error, c->data);
	g_free(c);
}

void beresta_attachment_launch(GtkWindow *parent, GFile *file, void (*done)(GError *error, gpointer data), gpointer data) {
	if (launch_hook) {
		launch_hook(file, FALSE, launch_hook_data);
		if (done)
			done(NULL, data);
		return;
	}
	g_autoptr(GtkFileLauncher) launcher = gtk_file_launcher_new(file);
	LaunchCall *c						= g_new0(LaunchCall, 1);
	c->done								= done;
	c->data								= data;
	gtk_file_launcher_launch(launcher, parent, NULL, launch_cb, c);
}
