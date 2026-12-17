#include "attachments/attachment_import.h"

#include <errno.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>

#include "attachments/attachment_open.h"


/* ==== files ==== */

BerestaAttachmentFile *beresta_attachment_file_new(const char *path, const char *name, const char *mime, gboolean temporary) {
	BerestaAttachmentFile *f = g_new0(BerestaAttachmentFile, 1);
	f->path					 = g_strdup(path);
	f->name					 = g_strdup(name);
	f->mime					 = g_strdup(mime);
	f->temporary			 = temporary;
	return f;
}

BerestaAttachmentFile *beresta_attachment_file_new_for_path(const char *path) {
	g_autofree char *name = g_path_get_basename(path);
	g_autofree char *mime = beresta_mime_type_for_name(name);
	return beresta_attachment_file_new(path, name, mime, FALSE);
}

void beresta_attachment_file_free(BerestaAttachmentFile *f) {
	if (!f)
		return;
	g_free(f->path);
	g_free(f->name);
	g_free(f->mime);
	g_free(f);
}

void beresta_attachment_file_remove_temporary(BerestaAttachmentFile *f) {
	if (!f || !f->temporary)
		return;
	// the directory was made for this file alone
	g_remove(f->path);
	g_autofree char *dir = g_path_get_dirname(f->path);
	g_rmdir(dir);
	f->temporary = FALSE;
}

char *beresta_mime_type_for_name(const char *name) {
	// by the extension only: the file is not read (it may be large, or slow to reach)
	gboolean uncertain	  = FALSE;
	g_autofree char *type = g_content_type_guess(name, NULL, 0, &uncertain);
	g_autofree char *mime = type ? g_content_type_get_mime_type(type) : NULL;
	const char *dot		  = strrchr(name, '.');
	if (!mime || !*mime || !dot || dot == name || g_content_type_is_unknown(type))
		return g_strdup("application/octet-stream");
	return g_ascii_strdown(mime, -1);
}


/* ==== images ==== */

static gboolean has_transparency(GdkPixbuf *pixbuf) {
	if (!gdk_pixbuf_get_has_alpha(pixbuf) || gdk_pixbuf_get_n_channels(pixbuf) != 4 || gdk_pixbuf_get_bits_per_sample(pixbuf) != 8)
		return FALSE;
	int w = gdk_pixbuf_get_width(pixbuf), h = gdk_pixbuf_get_height(pixbuf), stride = gdk_pixbuf_get_rowstride(pixbuf);
	const guint8 *pixels = gdk_pixbuf_read_pixels(pixbuf);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			if (pixels[y * stride + x * 4 + 3] != 255)
				return TRUE;
	return FALSE;
}

/* PNG keeps transparency, JPEG is smaller for photos. The PNG says who made it: the blobs are
 * stored by their content, and a small PNG written by gdk-pixbuf (a pasted picture) would
 * otherwise be the same bytes as its thumbnail and one blob with it, the thumbnail's name and no
 * size. */
static GBytes *encode(GdkPixbuf *pixbuf) {
	char *data = NULL;
	gsize len  = 0;
	gboolean ok;
	if (has_transparency(pixbuf))
		ok = gdk_pixbuf_save_to_buffer(pixbuf, &data, &len, "png", NULL, "tEXt::Software", "Beresta thumbnail", NULL);
	else {
		g_autoptr(GdkPixbuf) opaque = NULL;
		if (gdk_pixbuf_get_has_alpha(pixbuf)) {
			// JPEG has no alpha channel: the same pixels without it
			opaque = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, gdk_pixbuf_get_width(pixbuf), gdk_pixbuf_get_height(pixbuf));
			if (!opaque)
				return NULL;
			gdk_pixbuf_composite_color(pixbuf, opaque, 0, 0, gdk_pixbuf_get_width(pixbuf), gdk_pixbuf_get_height(pixbuf), 0, 0, 1, 1,
					GDK_INTERP_NEAREST, 255, 0, 0, 1, 0xffffff, 0xffffff);
			pixbuf = opaque;
		}
		ok = gdk_pixbuf_save_to_buffer(pixbuf, &data, &len, "jpeg", NULL, "quality", "80", NULL);
	}
	if (!ok || !len) {
		g_free(data);
		return NULL;
	}
	return g_bytes_new_take(data, len);
}

gboolean beresta_image_info_for_file(const char *path, BerestaImageInfo *info) {
	memset(info, 0, sizeof *info);
	int w = 0, h = 0;
	if (!gdk_pixbuf_get_file_info(path, &w, &h) || w <= 0 || h <= 0)
		return FALSE;
	// decoded at the thumbnail's size (JPEG scales while decoding), never larger than it is
	g_autoptr(GdkPixbuf) pixbuf = NULL;
	if (w <= BERESTA_THUMBNAIL_MAX_PIXELS && h <= BERESTA_THUMBNAIL_MAX_PIXELS)
		pixbuf = gdk_pixbuf_new_from_file(path, NULL);
	else
		pixbuf = gdk_pixbuf_new_from_file_at_scale(path, BERESTA_THUMBNAIL_MAX_PIXELS, BERESTA_THUMBNAIL_MAX_PIXELS, TRUE, NULL);
	// orientations 5..8 turn the picture a quarter: the upright image is h x w
	const char *orientation = pixbuf ? gdk_pixbuf_get_option(pixbuf, "orientation") : NULL;
	int o					= orientation ? atoi(orientation) : 1;
	info->width				= (guint)(o >= 5 && o <= 8 ? h : w);
	info->height			= (guint)(o >= 5 && o <= 8 ? w : h);
	if (pixbuf) {
		g_autoptr(GdkPixbuf) upright = gdk_pixbuf_apply_embedded_orientation(pixbuf);
		if (upright)
			info->thumbnail = encode(upright);
	}
	return TRUE;
}

void beresta_image_info_clear(BerestaImageInfo *info) { g_clear_pointer(&info->thumbnail, g_bytes_unref); }


/* ==== clipboards and drops ==== */

static const char *const text_types[] = {"text/plain", "text/plain;charset=utf-8", "UTF8_STRING", "STRING", "TEXT", "COMPOUND_TEXT"};
// kept as they are: what a viewer anywhere shows
static const char *const kept_image_types[] = {"image/png", "image/jpeg"};
static const char *const image_types[]		= {"image/png", "image/jpeg", "image/tiff", "image/bmp", "image/gif", "image/webp"};

static gboolean contain_any(GdkContentFormats *formats, const char *const *mimes, gsize n) {
	for (gsize i = 0; i < n; i++)
		if (gdk_content_formats_contain_mime_type(formats, mimes[i]))
			return TRUE;
	return FALSE;
}

gboolean beresta_formats_have_text(GdkContentFormats *formats) {
	return gdk_content_formats_contain_gtype(formats, G_TYPE_STRING) || contain_any(formats, text_types, G_N_ELEMENTS(text_types));
}

gboolean beresta_formats_have_files(GdkContentFormats *formats) {
	// a file manager's copy says so; GTK offers a file list also as text (its paths), so a
	// uri-list counts unless a browser's link types come with it (a dragged web address)
	static const char *const file_types[] = {"x-special/gnome-copied-files", "application/vnd.portal.filetransfer",
			"application/vnd.portal.files"};
	static const char *const web_types[]  = {"text/x-moz-url", "_NETSCAPE_URL", "text/html", "text/x-moz-url-priv"};
	if (gdk_content_formats_contain_gtype(formats, GDK_TYPE_FILE_LIST) || contain_any(formats, file_types, G_N_ELEMENTS(file_types)))
		return TRUE;
	return gdk_content_formats_contain_mime_type(formats, "text/uri-list") && !contain_any(formats, web_types, G_N_ELEMENTS(web_types));
}

gboolean beresta_formats_have_image(GdkContentFormats *formats) {
	if (beresta_formats_have_text(formats))
		return FALSE;
	return gdk_content_formats_contain_gtype(formats, GDK_TYPE_TEXTURE) || contain_any(formats, image_types, G_N_ELEMENTS(image_types));
}

const char *beresta_formats_image_mime(GdkContentFormats *formats) {
	for (gsize i = 0; i < G_N_ELEMENTS(kept_image_types); i++)
		if (gdk_content_formats_contain_mime_type(formats, kept_image_types[i]))
			return kept_image_types[i];
	return NULL;
}

GPtrArray *beresta_attachment_files_from_list(GSList *files, guint *folders, guint *remote) {
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)beresta_attachment_file_free);
	*folders	   = 0;
	*remote		   = 0;
	for (GSList *l = files; l; l = l->next) {
		g_autofree char *path = g_file_get_path(l->data);
		if (!path) {
			(*remote)++;
			continue;
		}
		if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
			(*folders)++;
			continue;
		}
		g_ptr_array_add(out, beresta_attachment_file_new_for_path(path));
	}
	return out;
}

BerestaAttachmentFile *beresta_attachment_file_from_bytes(GBytes *data, const char *name, GError **error) {
	// a directory of its own, so the file keeps its plain name
	g_autofree char *root = beresta_attachments_temporary_dir(BERESTA_PASTE_DIR);
	g_autofree char *uuid = g_uuid_string_random();
	g_autofree char *dir  = g_build_filename(root, uuid, NULL);
	if (g_mkdir_with_parents(dir, 0700) < 0) {
		int e = errno;
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(e), "%s", g_strerror(e));
		return NULL;
	}
	g_autofree char *path = g_build_filename(dir, name, NULL);
	gsize len			  = 0;
	const char *bytes	  = g_bytes_get_data(data, &len);
	if (!g_file_set_contents_full(path, bytes, (gssize)len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, error)) {
		g_rmdir(dir);
		return NULL;
	}
	g_autofree char *mime = beresta_mime_type_for_name(name);
	return beresta_attachment_file_new(path, name, mime, TRUE);
}
