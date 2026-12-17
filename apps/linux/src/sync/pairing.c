#include "sync/pairing.h"

#include <qrencode.h>
#include <string.h>
#ifdef BERESTA_HAVE_ZBAR
#include <zbar.h>
#endif

#include "core/errors.h"
#include "core/i18n.h"


/* ==== texts ==== */

char *beresta_pairing_recovery_key(const uint8_t key[BRS_KEY_LEN]) {
	char text[BRS_RECOVERY_LEN + 1];
	if (brs_key_to_recovery(key, text, sizeof text) < 0)
		return g_strdup("");
	char *s = g_strdup(text);
	explicit_bzero(text, sizeof text);
	return s;
}

// two lines of groups: the key fits a narrow window, and a line break is ignored when it is
// typed or pasted back (brs_key_from_recovery)
char *beresta_pairing_recovery_key_lines(const char *recovery_key) {
	g_auto(GStrv) groups = g_strsplit(recovery_key, "-", -1);
	const guint n		 = g_strv_length(groups);
	if (n < 4)
		return g_strdup(recovery_key);
	const guint half = (n + 1) / 2;
	GString *s		 = g_string_new(NULL);
	for (guint i = 0; i < n; i++) {
		g_string_append(s, groups[i]);
		if (i + 1 < n)
			g_string_append(s, i + 1 == half ? "-\n" : "-");
		explicit_bzero(groups[i], strlen(groups[i]));
	}
	return g_string_free(s, FALSE);
}

char *beresta_pairing_text(const uint8_t key[BRS_KEY_LEN], const char *uri) {
	const char *u	 = uri && *uri ? uri : NULL;
	const size_t cap = 67 + 3 * (u ? strlen(u) : 0) + 1;
	char *text		 = g_malloc(cap);
	if (brs_pairing_encode(key, u, text, cap) < 0) {
		g_free(text);
		return g_strdup("");
	}
	return text;
}

static void pairing_error(GError **error, int rc, gboolean pairing) {
	const char *msg;
	if (rc == BRS_ERR_VERSION)
		msg = C_("Sync", "This code was made by a newer version of Beresta. Update the app on this computer.");
	else if (pairing)
		msg = C_("Sync", "This is not a Beresta code, or it is damaged or cut short.");
	else
		msg = C_("Sync", "The recovery key has a typo. Check it and try again.");
	g_set_error_literal(error, BERESTA_ERROR, rc, msg);
}

gboolean beresta_pairing_parse(const char *text, uint8_t key[BRS_KEY_LEN], char **uri, GError **error) {
	g_autofree char *t = g_strstrip(g_strdup(text ? text : ""));
	if (uri)
		*uri = NULL;
	if (g_ascii_strncasecmp(t, "beresta:", 8) == 0) {
		// the URI is never longer than its encoding
		const size_t cap = strlen(t) + 1;
		char *u			 = g_malloc(cap);
		const int rc	 = brs_pairing_decode(t, key, u, cap);
		if (rc < 0) {
			g_free(u);
			pairing_error(error, rc, TRUE);
			return FALSE;
		}
		if (uri)
			*uri = u;
		else
			g_free(u);
	} else {
		const int rc = *t ? brs_key_from_recovery(t, key) : BRS_ERR_INVALID;
		explicit_bzero(t, strlen(t));
		if (rc < 0) {
			pairing_error(error, rc, FALSE);
			return FALSE;
		}
	}
	return TRUE;
}


/* ==== making QR codes ==== */

GdkTexture *beresta_qr_texture(const char *text) {
	QRcode *code = QRcode_encodeString(text, 0, QR_ECLEVEL_M, QR_MODE_8, 1);
	if (!code)
		return NULL;
	const int w		   = code->width;
	const gsize stride = (gsize)w * 3;
	guchar *pixels	   = g_malloc(stride * (gsize)w);
	for (int y = 0; y < w; y++)
		for (int x = 0; x < w; x++)
			memset(pixels + (gsize)y * stride + (gsize)x * 3, code->data[y * w + x] & 1 ? 0 : 255, 3);
	QRcode_free(code);
	g_autoptr(GBytes) bytes = g_bytes_new_take(pixels, stride * (gsize)w);
	return gdk_memory_texture_new(w, w, GDK_MEMORY_R8G8B8, bytes, stride);
}


/* ==== reading them ==== */

gboolean beresta_qr_can_decode(void) {
#ifdef BERESTA_HAVE_ZBAR
	return TRUE;
#else
	return FALSE;
#endif
}

#ifdef BERESTA_HAVE_ZBAR
static void free_data(zbar_image_t *image) { g_free((void *)zbar_image_get_data(image)); }
#endif

// pictures smaller than this (pixels) are scaled up for zbar
#define QR_DECODE_MIN 400

char *beresta_qr_decode(GdkTexture *picture) {
#ifdef BERESTA_HAVE_ZBAR
	const int w = gdk_texture_get_width(picture), h = gdk_texture_get_height(picture);
	if (w <= 0 || h <= 0 || w > 8192 || h > 8192)
		return NULL;
	g_autoptr(GdkTextureDownloader) dl = gdk_texture_downloader_new(picture);
	gdk_texture_downloader_set_format(dl, GDK_MEMORY_R8G8B8A8);
	gsize stride		   = 0;
	g_autoptr(GBytes) rgba = gdk_texture_downloader_download_bytes(dl, &stride);
	const guchar *src	   = g_bytes_get_data(rgba, NULL);
	// a small picture (a code of a pixel a module) grows: zbar misreads modules of one pixel
	const int k = MAX(w, h) < QR_DECODE_MIN ? (QR_DECODE_MIN + MAX(w, h) - 1) / MAX(w, h) : 1;
	// grey on white with a margin: a tightly cropped screenshot has no quiet zone around the code
	const int m = MAX(w, h) * k / 8 + 8, gw = w * k + 2 * m, gh = h * k + 2 * m;
	guchar *grey = g_malloc((gsize)gw * gh);
	memset(grey, 255, (gsize)gw * gh);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			const guchar *p = src + (gsize)y * stride + (gsize)x * 4;
			const int l		= (299 * p[0] + 587 * p[1] + 114 * p[2]) / 1000;
			// transparent pixels count as the white under them
			const guchar g = (guchar)((l * p[3] + 255 * (255 - p[3])) / 255);
			for (int dy = 0; dy < k; dy++)
				memset(grey + (gsize)(y * k + dy + m) * gw + (gsize)x * k + m, g, (size_t)k);
		}
	zbar_image_scanner_t *scanner = zbar_image_scanner_create();
	zbar_image_scanner_set_config(scanner, 0, ZBAR_CFG_ENABLE, 0);
	zbar_image_scanner_set_config(scanner, ZBAR_QRCODE, ZBAR_CFG_ENABLE, 1);
	zbar_image_t *image = zbar_image_create();
	zbar_image_set_format(image, zbar_fourcc('Y', '8', '0', '0'));
	zbar_image_set_size(image, (unsigned)gw, (unsigned)gh);
	zbar_image_set_data(image, grey, (unsigned long)gw * gh, free_data);
	char *out = NULL;
	if (zbar_scan_image(scanner, image) > 0)
		for (const zbar_symbol_t *s = zbar_image_first_symbol(image); s && !out; s = zbar_symbol_next(s))
			if (zbar_symbol_get_type(s) == ZBAR_QRCODE && zbar_symbol_get_data_length(s))
				out = g_strndup(zbar_symbol_get_data(s), zbar_symbol_get_data_length(s));
	zbar_image_destroy(image);
	zbar_image_scanner_destroy(scanner);
	return out;
#else
	return NULL;
#endif
}


/* ==== the view ==== */

struct _BerestaQrView {
	GtkWidget parent_instance;
	GdkTexture *code;
	int size;
};

G_DEFINE_FINAL_TYPE(BerestaQrView, beresta_qr_view, GTK_TYPE_WIDGET)

// whole device pixels a module, as many as fit size
static double module_size(BerestaQrView *self, double scale) {
	const int modules = gdk_texture_get_width(self->code);
	const double px	  = MAX(1, floor(self->size * scale / modules));
	return px / scale;
}

static void beresta_qr_view_measure(GtkWidget *widget, GtkOrientation o, int for_size, int *min, int *nat, int *min_base, int *nat_base) {
	BerestaQrView *self = BERESTA_QR_VIEW(widget);
	const double scale	= gtk_widget_get_scale_factor(widget);
	*min = *nat = self->code ? (int)ceil(module_size(self, scale) * gdk_texture_get_width(self->code)) : self->size;
}

static void beresta_qr_view_snapshot(GtkWidget *widget, GtkSnapshot *snapshot) {
	BerestaQrView *self = BERESTA_QR_VIEW(widget);
	if (!self->code)
		return;
	GtkNative *native	= gtk_widget_get_native(widget);
	GdkSurface *surface = native ? gtk_native_get_surface(native) : NULL;
	const double scale	= surface ? gdk_surface_get_scale(surface) : 1;
	const double side	= module_size(self, scale) * gdk_texture_get_width(self->code);
	// on a whole device pixel, centred
	const double x = round((gtk_widget_get_width(widget) - side) / 2 * scale) / scale;
	const double y = round((gtk_widget_get_height(widget) - side) / 2 * scale) / scale;
	gtk_snapshot_append_scaled_texture(snapshot, self->code, GSK_SCALING_FILTER_NEAREST, &GRAPHENE_RECT_INIT(x, y, side, side));
}

static void beresta_qr_view_dispose(GObject *obj) {
	g_clear_object(&BERESTA_QR_VIEW(obj)->code);
	G_OBJECT_CLASS(beresta_qr_view_parent_class)->dispose(obj);
}

static void beresta_qr_view_class_init(BerestaQrViewClass *klass) {
	G_OBJECT_CLASS(klass)->dispose	  = beresta_qr_view_dispose;
	GTK_WIDGET_CLASS(klass)->measure  = beresta_qr_view_measure;
	GTK_WIDGET_CLASS(klass)->snapshot = beresta_qr_view_snapshot;
	gtk_widget_class_set_accessible_role(GTK_WIDGET_CLASS(klass), GTK_ACCESSIBLE_ROLE_IMG);
}

static void beresta_qr_view_init(BerestaQrView *self) {}

GtkWidget *beresta_qr_view_new(GdkTexture *code, int size) {
	BerestaQrView *self = g_object_new(BERESTA_TYPE_QR_VIEW, NULL);
	self->code			= code ? g_object_ref(code) : NULL;
	self->size			= size;
	gtk_widget_set_halign(GTK_WIDGET(self), GTK_ALIGN_CENTER);
	gtk_widget_set_valign(GTK_WIDGET(self), GTK_ALIGN_CENTER);
	return GTK_WIDGET(self);
}
