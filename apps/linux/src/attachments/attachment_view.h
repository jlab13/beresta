#ifndef BERESTA_ATTACHMENTS_ATTACHMENT_VIEW_H
#define BERESTA_ATTACHMENTS_ATTACHMENT_VIEW_H

/* =========================================================
 * BerestaAttachmentView: what stands over an attachment link in the text (docs/ui.md §5.10):
 * the image (radius 6, a hairline edge), a placeholder for an image not here yet, or a file's
 * chip (radius 8: its icon, name and size). Draws the selection over itself, the focus ring
 * around its shape and, while the text's caret stands at the link's edge, a caret as tall as it
 * (the text's own caret there is a dot: the link's few visible characters are 1 pt).
 *
 * The presenter allocates it to the box it made room for, sets what it shows and handles its
 * clicks and keys (attachment_presenter.c).
 * ========================================================= */

#include <adwaita.h>

G_BEGIN_DECLS

typedef enum {
	BERESTA_ATTACHMENT_READY,	// the file is on this device
	BERESTA_ATTACHMENT_MISSING, // known, the file comes with sync ("Not downloaded yet")
	BERESTA_ATTACHMENT_UNKNOWN, // another device's, not synced yet ("Waiting for sync")
} BerestaAttachmentState;

typedef enum {
	BERESTA_ATTACHMENT_CARET_NONE,
	BERESTA_ATTACHMENT_CARET_BEFORE, // the text's caret is at the link's start
	BERESTA_ATTACHMENT_CARET_AFTER,	 // at its end
} BerestaAttachmentCaret;

#define BERESTA_TYPE_ATTACHMENT_VIEW (beresta_attachment_view_get_type())
G_DECLARE_FINAL_TYPE(BerestaAttachmentView, beresta_attachment_view, BERESTA, ATTACHMENT_VIEW, GtkWidget)

// image: shown as a picture (a placeholder without one), else as a file's chip
GtkWidget *beresta_attachment_view_new(gboolean image);
gboolean beresta_attachment_view_get_image(BerestaAttachmentView *self);

void beresta_attachment_view_set_state(BerestaAttachmentView *self, BerestaAttachmentState state);
BerestaAttachmentState beresta_attachment_view_get_state(BerestaAttachmentView *self);
// also its tooltip and accessible label
void beresta_attachment_view_set_name(BerestaAttachmentView *self, const char *name);
const char *beresta_attachment_view_get_name(BerestaAttachmentView *self);
void beresta_attachment_view_set_detail(BerestaAttachmentView *self, const char *detail);
const char *beresta_attachment_view_get_detail(BerestaAttachmentView *self);
// the picture of an image (NULL: the placeholder)
void beresta_attachment_view_set_picture(BerestaAttachmentView *self, GdkTexture *picture);
GdkTexture *beresta_attachment_view_get_picture(BerestaAttachmentView *self);
// the file kind's icon of a chip
void beresta_attachment_view_set_icon(BerestaAttachmentView *self, GIcon *icon);

// inside the text's selection
void beresta_attachment_view_set_selected(BerestaAttachmentView *self, gboolean selected);
gboolean beresta_attachment_view_get_selected(BerestaAttachmentView *self);
// a spinner while its file is being decrypted
void beresta_attachment_view_set_busy(BerestaAttachmentView *self, gboolean busy);
gboolean beresta_attachment_view_get_busy(BerestaAttachmentView *self);
// the caret beside it (on: the blink's phase), gap pixels away from the box's edge
void beresta_attachment_view_set_caret(BerestaAttachmentView *self, BerestaAttachmentCaret caret, gboolean on, int gap);
BerestaAttachmentCaret beresta_attachment_view_get_caret(BerestaAttachmentView *self);

// the context menu at (x, y) of the view
void beresta_attachment_view_popup(BerestaAttachmentView *self, GMenuModel *menu, double x, double y);

/* Queues a draw of widget and of each of its parents up to the text view, one by one: from an
 * allocation, so that whatever GTK skipped before it is drawn again. A widget flagged for an
 * allocation while the text view draws is skipped ("without a current allocation") with its
 * draw still queued, which stops the next queued draws on their way up, and its parent goes on
 * drawing without it: the box would vanish for good. */
void beresta_attachment_view_redraw_up(GtkWidget *widget);

G_END_DECLS

#endif // BERESTA_ATTACHMENTS_ATTACHMENT_VIEW_H
