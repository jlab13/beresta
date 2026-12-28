#include "editor/editor_view.h"

#include <gtksourceview/gtksource.h>
#include <math.h>
#include <string.h>
#ifdef BERESTA_HAVE_SPELLING
#include <libspelling.h>
#endif

#include "app/actions.h"
#include "attachments/attachment_presenter.h"
#include "core/errors.h"
#include "core/i18n.h"
#include "core/settings.h"
#include "editor/find_bar.h"
#include "editor/paste.h"
#include "editor/selection_content.h"
#include "editor/style.h"
#include "editor/text_view.h"

// a note longer than this (characters) is restyled after a pause in typing, not at every key:
// styling is a pass over the whole text
#define LARGE_NOTE 20000
#define LARGE_NOTE_DELAY_MS 300
// derived data of large notes (title, snippet, search) is written lazily: flush after a pause
#define FLUSH_DELAY_MS 1000
// after the text's own changes, before GTK lays out and draws the frame (GDK_PRIORITY_REDRAW)
#define BATCH_PRIORITY (G_PRIORITY_HIGH_IDLE + 10)


/* ==== a remote edit held back ==== */

// a change of the core that came while the buffer could not take it (inside its own signal for
// the user's edit): applied, in order, right after
typedef struct {
	gsize pos, del;
	char *ins;
	gsize len;
} PendingEdit;

static void pending_edit_clear(gpointer data) { g_free(((PendingEdit *)data)->ins); }


/* ==== the editor ==== */

struct _BerestaEditorView {
	AdwBin parent_instance;
	BerestaLibrary *library;
	BerestaTrashUndo *trash_undo;
	gboolean in_window;

	AdwHeaderBar *header;
	GMenu *pin_section, *view_section;
	char *pin_label;
	GtkStack *stack;
	GtkLabel *count_label;
	BerestaFindBar *find;
	GtkScrolledWindow *scroll;
	GtkTextView *view;
	GtkTextBuffer *buffer; // a GtkSourceBuffer: search and spelling work on it
	BerestaEditorStyle *style;
	BerestaAttachmentPresenter *presenter;
	GSimpleActionGroup *editor_actions, *note_actions;
	GSimpleActionGroup *find_actions; // the find keys of the find bar's entry (the rest stay the entry's)
	GdkClipboard *clipboard;
#ifdef BERESTA_HAVE_SPELLING
	SpellingTextBufferAdapter *spelling;
#endif

	char *note;
	char *title;
	BerestaNote *info; // the note's row: trashed, pinned, updated
	brs_editor_t *ed;
	guint generation; // a new one at each open and close: late callbacks find the editor gone
	gboolean entered; // the note opened has had the focus from the list
	gboolean can_undo, can_redo;

	// the mirror (docs/api.md §8)
	int applying_remote; // the buffer changes for the core: not the user's edit
	gboolean in_replace; // inside brs_editor_replace (from the buffer's signal)
	int in_command;		 // inside a command of the core
	gboolean replacing;	 // Find and Replace edits the buffer
	GArray *pending;	 // PendingEdit
	gboolean needs_reload, restore_selection, restyle_due, edited;
	int delete_from; // the character count before a deletion
	brs_cursor_t anchor[2];
	gboolean anchored, anchor_insert_last;
	int last_caret;			// where the caret was (an attachment link is passed in the direction it moved)
	gboolean expect_attach; // the presenter was asked to attach at the caret: the caret goes after the links
	int attach_caret;		// where the caret goes after them, -1 if nowhere
	gboolean composing;		// the text view has preedit (IME)

	// the formatted view (docs/ui.md §5.1)
	gboolean formatted;		 // as the text was last styled
	gboolean in_user_action; // GTK is making an edit of the user
	int doomed[2];			 // what that edit deletes, held back until what it inserts is known; -1 if nothing
	gboolean own_primary;	 // the primary selection is ours, not GTK's
	GdkContentProvider *primary;
	GtkGesture *drag;		   // drags the selection, in place of GTK's
	gboolean drags_selection;  // the press was inside the selection
	int presses;			   // of the click that goes on (2 in a double click)
	GtkTextMark *dragged[2];   // what a drag of ours takes along
	GdkDrag *dnd;			   // that drag
	gboolean moved_here;	   // dropped into this text, to move
	GtkTextMark *scroll_place; // what stays in its place when the view changes

	guint batch_idle, selection_idle, style_timer, flush_timer;
	guint paste_generation, doomed_idle;
	gulong library_handlers[2], presenter_handlers[2], clipboard_handler;
};

G_DEFINE_FINAL_TYPE(BerestaEditorView, beresta_editor_view, ADW_TYPE_BIN)

enum { PROP_0, PROP_TITLE, N_PROPS };
static GParamSpec *props[N_PROPS];
enum { SIGNAL_FOCUS_LIST, SIGNAL_NOTE_GONE, N_SIGNALS };
static guint signals[N_SIGNALS];

static void end_batch(BerestaEditorView *self);
static void schedule_batch_end(BerestaEditorView *self);
static void refresh_styles(BerestaEditorView *self);
static void refresh_note(BerestaEditorView *self);
static void update_actions(BerestaEditorView *self);
static void save_anchors(BerestaEditorView *self);
static void note_went_away_later(BerestaEditorView *self);
static void report_error(BerestaEditorView *self, int rc);
static void settle_selection(BerestaEditorView *self);
static void command_done(BerestaEditorView *self, int rc, size_t start, size_t end);
static int caret_point(BerestaEditorView *self, int pos);
static gboolean type_over(BerestaEditorView *self, int start, int end, const char *text, gsize len);
static gboolean replace_match(gpointer data, int start, int end, const char *with);
static void flush_doomed(BerestaEditorView *self);


/* ==== small things ==== */

static void beep(BerestaEditorView *self) { gtk_widget_error_bell(GTK_WIDGET(self->view)); }

static int char_count(BerestaEditorView *self) { return gtk_text_buffer_get_char_count(self->buffer); }

static void selection(BerestaEditorView *self, int *start, int *end) {
	GtkTextIter s, e;
	gtk_text_buffer_get_selection_bounds(self->buffer, &s, &e);
	*start = gtk_text_iter_get_offset(&s);
	*end   = gtk_text_iter_get_offset(&e);
}

static int caret(BerestaEditorView *self) {
	GtkTextIter i;
	gtk_text_buffer_get_iter_at_mark(self->buffer, &i, gtk_text_buffer_get_insert(self->buffer));
	return gtk_text_iter_get_offset(&i);
}

static void select_offsets(BerestaEditorView *self, int insert, int bound) {
	GtkTextIter a, b;
	gtk_text_buffer_get_iter_at_offset(self->buffer, &a, insert);
	gtk_text_buffer_get_iter_at_offset(self->buffer, &b, bound);
	gtk_text_buffer_select_range(self->buffer, &a, &b);
}

// a selection the core gave (or the anchors): not the user's move, so not anchored as one
static void select_quietly(BerestaEditorView *self, int start, int end) {
	self->applying_remote++;
	if (self->anchor_insert_last)
		select_offsets(self, end, start);
	else
		select_offsets(self, start, end);
	self->applying_remote--;
	self->last_caret = caret(self);
}

static void scroll_to_caret(BerestaEditorView *self) {
	gtk_text_view_scroll_mark_onscreen(self->view, gtk_text_buffer_get_insert(self->buffer));
}

// the view and the core have the same text, and the note may change
static gboolean edits_allowed(BerestaEditorView *self) {
	return self->ed && gtk_text_view_get_editable(self->view) && !self->pending->len && !self->needs_reload;
}

static gboolean commands_allowed(BerestaEditorView *self) { return edits_allowed(self) && !self->composing; }

// the caret is in a pipe table: the character under it or before it has the table's style (the
// core decides the rest)
static gboolean caret_in_table(BerestaEditorView *self) {
	const int len = char_count(self);
	if (!self->ed || !len)
		return FALSE;
	int s, e;
	selection(self, &s, &e);
	const int i = MIN(s, len - 1);
	return beresta_editor_style_has(self->style, i, BERESTA_STYLE_TABLE) ||
		   (i > 0 && beresta_editor_style_has(self->style, i - 1, BERESTA_STYLE_TABLE));
}

// the attachment link with pos strictly inside it
static gboolean attachment_around(BerestaEditorView *self, int pos, int *start, int *end) {
	if (!self->ed || !self->presenter || pos <= 0 || pos >= char_count(self))
		return FALSE;
	return beresta_attachment_presenter_range_at(self->presenter, pos, start, end) && *start < pos && pos < *end;
}


/* ==== the view and the core: the user's edits ==== */

static gboolean flush_cb(gpointer data) {
	BerestaEditorView *self = data;
	self->flush_timer		= 0;
	beresta_library_flush(self->library);
	return G_SOURCE_REMOVE;
}

static void schedule_flush(BerestaEditorView *self) {
	g_clear_handle_id(&self->flush_timer, g_source_remove);
	self->flush_timer = g_timeout_add(FLUSH_DELAY_MS, flush_cb, self);
}

static gboolean style_timer_cb(gpointer data) {
	BerestaEditorView *self = data;
	self->style_timer		= 0;
	self->restyle_due		= TRUE;
	end_batch(self);
	return G_SOURCE_REMOVE;
}

static void user_did_edit(BerestaEditorView *self) {
	self->edited		= TRUE;
	self->expect_attach = FALSE;
	if (char_count(self) < LARGE_NOTE)
		self->restyle_due = TRUE;
	else {
		g_clear_handle_id(&self->style_timer, g_source_remove);
		self->style_timer = g_timeout_add(LARGE_NOTE_DELAY_MS, style_timer_cb, self);
	}
	schedule_batch_end(self);
	schedule_flush(self);
}

// the user's edit, already in the buffer: the core makes the same
static void user_edit(BerestaEditorView *self, int pos, int del, const char *ins, gsize len) {
	if (self->pending->len || self->needs_reload) {
		// the view is already apart from the core and is about to be put back: this edit goes too
		self->needs_reload = TRUE;
		schedule_batch_end(self);
		return;
	}
	self->in_replace = TRUE;
	const int rc	 = brs_editor_replace(self->ed, (size_t)pos, (size_t)del, ins, len);
	self->in_replace = FALSE;
	if (rc >= 0) {
		user_did_edit(self);
		// the caret moved with the text (no mark-set for that): its anchors follow
		if (!self->in_command)
			save_anchors(self);
		return;
	}
	// the core kept its text and (unless the arguments were wrong) sent the view back to it
	// through the remote-edit callback, held in pending until the buffer is done
	if (!self->pending->len)
		self->needs_reload = TRUE; // BRS_ERR_INVALID, BRS_ERR_RANGE past the end: the view went apart before
	if (rc == BRS_ERR_STATE)
		note_went_away_later(self);
	else
		report_error(self, rc);
	schedule_batch_end(self);
}

// an insertion inside an attachment link goes to its nearer edge; in the formatted view one that
// touches hidden text goes to its insertion point, and one over a selection to the core
static void on_insert_text_before(GtkTextBuffer *buffer, GtkTextIter *location, const char *text, int len, BerestaEditorView *self) {
	if (self->applying_remote || !self->ed || self->replacing)
		return;
	int at = gtk_text_iter_get_offset(location);
	int s, e;
	// (with Ctrl the drag offers no move: a copy, as of GTK's own drag)
	self->moved_here = self->dnd && (gdk_drag_get_actions(self->dnd) & GDK_ACTION_MOVE);
	if (self->formatted && self->doomed[0] >= 0) {
		const int from = self->doomed[0], to = self->doomed[1];
		if (at >= from && at <= to) {
			g_signal_stop_emission_by_name(buffer, "insert-text");
			self->doomed[0] = -1;
			type_over(self, from, to, text, (gsize)len);
			gtk_text_buffer_get_iter_at_mark(buffer, location, gtk_text_buffer_get_insert(buffer));
			return;
		}
		// text for another place: the deletion was all of its own
		GtkTextMark *place = gtk_text_buffer_create_mark(buffer, NULL, location, TRUE);
		flush_doomed(self);
		gtk_text_buffer_get_iter_at_mark(buffer, location, place);
		gtk_text_buffer_delete_mark(buffer, place);
		at = gtk_text_iter_get_offset(location);
	}
	if (self->formatted && at == caret(self)) {
		// the caret may not have been put right yet
		settle_selection(self);
		at = caret(self);
		gtk_text_iter_set_offset(location, at);
	}
	if (attachment_around(self, at, &s, &e))
		gtk_text_iter_set_offset(location, at - s <= e - at ? s : e);
	else if (self->formatted)
		gtk_text_iter_set_offset(location, caret_point(self, at));
}

static void on_insert_text(GtkTextBuffer *buffer, GtkTextIter *location, const char *text, int len, BerestaEditorView *self) {
	const int n	  = (int)g_utf8_strlen(text, len);
	const int pos = gtk_text_iter_get_offset(location) - n;
	beresta_editor_style_inserted(self->style, pos, n);
	if (self->applying_remote || !self->ed)
		return;
	user_edit(self, pos, 0, text, (gsize)len);
}

// a deletion that takes a part of an attachment link takes all of it
static void on_delete_range_before(GtkTextBuffer *buffer, GtkTextIter *start, GtkTextIter *end, BerestaEditorView *self) {
	self->delete_from = gtk_text_buffer_get_char_count(buffer);
	if (self->applying_remote || !self->ed || self->replacing)
		return;
	int s, e;
	if (attachment_around(self, gtk_text_iter_get_offset(start), &s, &e))
		gtk_text_iter_set_offset(start, s);
	if (attachment_around(self, gtk_text_iter_get_offset(end), &s, &e))
		gtk_text_iter_set_offset(end, e);
	if (!self->formatted || !edits_allowed(self))
		return;
	// the formatted view: what markup goes with the text is the core's to say, and it does before
	// the buffer changes. An edit of the user may put text in place of what it deletes (typing over
	// a selection, a correction): that is one change to the core, made when the text comes or the
	// edit ends
	g_signal_stop_emission_by_name(buffer, "delete-range");
	GtkTextMark *from = NULL, *to = NULL;
	if (self->doomed[0] >= 0) {
		from = gtk_text_buffer_create_mark(buffer, NULL, start, TRUE);
		to	 = gtk_text_buffer_create_mark(buffer, NULL, end, FALSE);
		flush_doomed(self);
		gtk_text_buffer_get_iter_at_mark(buffer, start, from);
		gtk_text_buffer_get_iter_at_mark(buffer, end, to);
		gtk_text_buffer_delete_mark(buffer, from);
		gtk_text_buffer_delete_mark(buffer, to);
	}
	s = gtk_text_iter_get_offset(start);
	e = gtk_text_iter_get_offset(end);
	if (s >= e)
		return;
	if (self->in_user_action) {
		self->doomed[0] = s;
		self->doomed[1] = e;
		return;
	}
	type_over(self, s, e, "", 0);
	gtk_text_buffer_get_iter_at_mark(buffer, start, gtk_text_buffer_get_insert(buffer));
	*end = *start;
}

static void on_begin_user_action(GtkTextBuffer *buffer, BerestaEditorView *self) { self->in_user_action = TRUE; }

static gboolean doomed_idle_cb(gpointer data) {
	BerestaEditorView *self = data;
	self->doomed_idle		= 0;
	flush_doomed(self);
	return G_SOURCE_REMOVE;
}

// GTK types over a selection in two user actions, one right after the other: what the first one
// deletes waits for the second, but not for the next event
static void on_end_user_action(GtkTextBuffer *buffer, BerestaEditorView *self) {
	self->in_user_action = FALSE;
	if (self->doomed[0] >= 0 && !self->doomed_idle)
		self->doomed_idle = g_idle_add_full(G_PRIORITY_HIGH, doomed_idle_cb, self, NULL);
}

static void on_delete_range(GtkTextBuffer *buffer, GtkTextIter *start, GtkTextIter *end, BerestaEditorView *self) {
	const int del = self->delete_from - gtk_text_buffer_get_char_count(buffer);
	const int pos = gtk_text_iter_get_offset(start);
	beresta_editor_style_deleted(self->style, pos, del);
	if (self->applying_remote || !self->ed || del <= 0)
		return;
	user_edit(self, pos, del, NULL, 0);
}

// the buffer is the core's text: no pictures or widgets of its own (attachments are the
// presenter's overlays)
static void on_insert_paintable(GtkTextBuffer *buffer, GtkTextIter *location, GdkPaintable *paintable, gpointer data) {
	g_signal_stop_emission_by_name(buffer, "insert-paintable");
}

static void on_insert_child_anchor(GtkTextBuffer *buffer, GtkTextIter *location, GtkTextChildAnchor *anchor, gpointer data) {
	g_signal_stop_emission_by_name(buffer, "insert-child-anchor");
}


/* ==== the view and the core: changes from elsewhere ==== */

static gboolean apply_edit(BerestaEditorView *self, gsize pos, gsize del, const char *ins, gsize len) {
	const gsize count = (gsize)char_count(self);
	if (pos > count || del > count - pos || (len && !g_utf8_validate(ins, (gssize)len, NULL)))
		return FALSE;
	self->applying_remote++;
	// the selection never goes empty on the way: GTK gives up the primary selection then and
	// claims it again for the next one, and the late notice of the first loses it the second
	// (the selection vanishes after a command, on X11 and Wayland). So the new text goes in
	// before the old goes out, and a selection inside what goes out becomes what comes in.
	int a, b;
	selection(self, &a, &b);
	if (del && a < b && (gsize)a >= pos && (gsize)b <= pos + del) {
		int from = (int)pos, to = (int)(pos + del);
		if (!len && (gsize)to < count)
			to++;
		else if (!len && from > 0)
			from--;
		select_offsets(self, from, to);
	}
	GtkTextIter s, e;
	if (len) {
		gtk_text_buffer_get_iter_at_offset(self->buffer, &s, (int)(pos + del));
		gtk_text_buffer_insert(self->buffer, &s, ins, (int)len);
	}
	if (del) {
		gtk_text_buffer_get_iter_at_offset(self->buffer, &s, (int)pos);
		gtk_text_buffer_get_iter_at_offset(self->buffer, &e, (int)(pos + del));
		gtk_text_buffer_delete(self->buffer, &s, &e);
	}
	self->applying_remote--;
	return TRUE;
}

// the view gets the core's text whole (it went apart, or a note was opened)
static void reload_from_core(BerestaEditorView *self) {
	const char *p = NULL;
	size_t n	  = 0;
	if (!self->ed || brs_editor_text(self->ed, &p, &n) < 0 || !p)
		return;
	const gboolean valid = g_utf8_validate(p, (gssize)n, NULL);
	self->applying_remote++;
	gtk_text_buffer_set_text(self->buffer, valid ? p : "", valid ? (int)n : 0);
	self->applying_remote--;
}

static void remote_edit_cb(void *arg, size_t pos, size_t del, const char *ins, size_t len) {
	BerestaEditorView *self = arg;
	if (self->in_replace || self->pending->len || self->needs_reload) {
		// the buffer is in its signal for the user's edit and cannot change now
		PendingEdit e = {pos, del, g_strndup(ins ? ins : "", len), len};
		g_array_append_val(self->pending, e);
		schedule_batch_end(self);
		return;
	}
	// an attachment the presenter was asked for, at the caret: the caret goes after it (as a paste)
	int s, e;
	selection(self, &s, &e);
	const gboolean at_caret = !del && len && s == e && (size_t)s == pos &&
							  (self->expect_attach || (self->presenter && beresta_attachment_presenter_get_inserting(self->presenter)));
	if (!apply_edit(self, pos, del, ins, len))
		self->needs_reload = TRUE;
	else if (at_caret)
		self->attach_caret = (int)pos + (int)g_utf8_strlen(ins, (gssize)len);
	if (self->in_command)
		return; // the command sets the selection and restyles when it returns
	self->restore_selection = TRUE;
	self->restyle_due		= TRUE;
	schedule_batch_end(self);
}

static void undo_state_cb(void *arg, bool can_undo, bool can_redo) {
	BerestaEditorView *self = arg;
	self->can_undo			= can_undo;
	self->can_redo			= can_redo;
	update_actions(self);
}

static gboolean apply_pending(BerestaEditorView *self) {
	if (!self->pending->len && !self->needs_reload)
		return FALSE;
	gboolean reload = self->needs_reload;
	for (guint i = 0; i < self->pending->len && !reload; i++) {
		PendingEdit *e = &g_array_index(self->pending, PendingEdit, i);
		if (!apply_edit(self, e->pos, e->del, e->ins, e->len))
			reload = TRUE;
	}
	g_array_set_size(self->pending, 0);
	self->needs_reload = FALSE;
	if (reload)
		reload_from_core(self);
	self->restore_selection = TRUE;
	self->restyle_due		= TRUE;
	return TRUE;
}

static gboolean batch_cb(gpointer data) {
	BerestaEditorView *self = data;
	self->batch_idle		= 0;
	end_batch(self);
	return G_SOURCE_REMOVE;
}

static void schedule_batch_end(BerestaEditorView *self) {
	if (!self->batch_idle)
		self->batch_idle = g_idle_add_full(BATCH_PRIORITY, batch_cb, self, NULL);
}

static void restore_anchors(BerestaEditorView *self) {
	size_t a = 0, b = 0;
	if (!self->ed || !self->anchored || brs_editor_cursor_pos(self->ed, &self->anchor[0], &a) < 0 ||
			brs_editor_cursor_pos(self->ed, &self->anchor[1], &b) < 0)
		return;
	const size_t len = (size_t)char_count(self);
	a				 = MIN(a, len);
	b				 = MIN(MAX(a, b), len);
	select_quietly(self, (int)a, (int)b);
}

// after a batch of changes: what was held back goes in, the selection comes back to its anchors,
// and the styles and attachment links are asked for (never inside a callback: docs/api.md §8)
static void end_batch(BerestaEditorView *self) {
	g_clear_handle_id(&self->batch_idle, g_source_remove);
	if (!self->ed)
		return;
	apply_pending(self);
	if (self->attach_caret >= 0) {
		const int at			= MIN(self->attach_caret, char_count(self));
		self->attach_caret		= -1;
		self->restore_selection = FALSE;
		select_quietly(self, at, at);
		save_anchors(self);
		scroll_to_caret(self);
	} else if (self->restore_selection) {
		self->restore_selection = FALSE;
		restore_anchors(self);
	}
	if (self->edited) {
		self->edited = FALSE;
		beresta_library_note_edited(self->library);
	}
	if (self->restyle_due)
		refresh_styles(self);
	if (self->formatted)
		settle_selection(self);
	update_actions(self);
}


/* ==== styles and attachments ==== */

static void refresh_styles(BerestaEditorView *self) {
	if (!self->ed)
		return;
	self->restyle_due = FALSE;
	if (brs_editor_length(self->ed) != (size_t)char_count(self)) {
		// never expected: the view went apart from the core; the core's text wins
		reload_from_core(self);
		restore_anchors(self);
	}
	const struct brs_span_t *spans = NULL;
	size_t n					   = 0;
	const int rc				   = brs_editor_spans(self->ed, &spans, &n);
	if (rc == BRS_ERR_STATE) {
		note_went_away_later(self);
		return;
	}
	if (rc < 0)
		return;
	// the spans live until the next call: the hidden ranges are copied before they are asked for again
	g_autofree struct brs_concealed_t *hidden = NULL;
	size_t hidden_n							  = 0;
	self->formatted							  = beresta_editor_style_formatted(self->style);
	if (self->formatted) {
		const struct brs_concealed_t *h = NULL;
		if (brs_editor_concealed(self->ed, &h, &hidden_n) == BRS_OK && hidden_n)
			hidden = g_memdup2(h, hidden_n * sizeof *h);
		else
			hidden_n = 0;
		if (brs_editor_spans(self->ed, &spans, &n) < 0)
			return;
	}
	// applied before asking for the attachments
	beresta_editor_style_apply(self->style, spans, n, hidden, hidden_n);
	const struct brs_attachment_ref_t *refs = NULL;
	size_t m								= 0;
	if (brs_editor_attachments(self->ed, &refs, &m) < 0) {
		refs = NULL;
		m	 = 0;
	}
	if (self->presenter)
		beresta_attachment_presenter_update(self->presenter, refs, m);
	gtk_widget_queue_draw(GTK_WIDGET(self->view));
}

static void set_formatted(BerestaEditorView *self, gboolean formatted);

// the fonts, the colours or the view of the markup changed: everything is applied again
static void style_changed(gpointer data) {
	BerestaEditorView *self = data;
	gtk_text_view_set_pixels_below_lines(self->view, (int)round(0.15 * beresta_editor_style_font_size(self->style)));
	if (beresta_editor_style_formatted(self->style) != self->formatted)
		set_formatted(self, !self->formatted);
	else if (self->ed)
		refresh_styles(self);
	gtk_widget_queue_draw(GTK_WIDGET(self->view));
}


/* ==== the formatted view: where the caret stands (docs/ui.md §5.1) ==== */

// where a caret at pos stands: pos, unless it touches hidden text
static int caret_point(BerestaEditorView *self, int pos) {
	size_t p = (size_t)pos;
	if (!self->formatted || !self->ed || brs_editor_insert_point(self->ed, (size_t)pos, &p) < 0)
		return pos;
	return (int)MIN(p, (size_t)char_count(self));
}

// past the hidden text right after pos, or (back) right before it
static int skip_hidden(BerestaEditorView *self, int pos, gboolean forward) {
	const struct brs_concealed_t *h = NULL;
	size_t n						= 0;
	if (!self->formatted || !self->ed || brs_editor_concealed(self->ed, &h, &n) < 0)
		return pos;
	size_t p = (size_t)pos;
	if (forward) {
		for (size_t i = 0; i < n; i++)
			if (h[i].start <= p && p < h[i].end)
				p = h[i].end;
	} else {
		for (size_t i = n; i-- > 0;)
			if (h[i].start < p && p <= h[i].end)
				p = h[i].start;
	}
	return (int)MIN(p, (size_t)char_count(self));
}

// the end of a selection at pos: out of the hidden text it is inside of
static int hidden_edge(BerestaEditorView *self, int pos, gboolean forward) {
	const int on = skip_hidden(self, pos, TRUE), back = skip_hidden(self, pos, FALSE);
	return on == pos || back == pos ? pos : forward ? on : back;
}


/* ==== the formatted view: the primary selection and dragging ==== */

// GTK's content of the selection leaves out hidden text (editor/selection_content.h), so the
// primary selection is ours meanwhile
static void set_own_primary(BerestaEditorView *self, gboolean own) {
	own = own && gtk_widget_get_realized(GTK_WIDGET(self->view));
	if (own == self->own_primary)
		return;
	self->own_primary		= own;
	GdkClipboard *clipboard = gtk_widget_get_primary_clipboard(GTK_WIDGET(self->view));
	if (own) {
		gtk_text_buffer_remove_selection_clipboard(self->buffer, clipboard);
		self->primary = beresta_selection_content_new(self->buffer);
		return;
	}
	if (gdk_clipboard_get_content(clipboard) == self->primary)
		gdk_clipboard_set_content(clipboard, NULL);
	g_clear_object(&self->primary);
	gtk_text_buffer_add_selection_clipboard(self->buffer, clipboard);
}

static void claim_primary(BerestaEditorView *self) {
	if (!self->own_primary)
		return;
	GdkClipboard *clipboard = gtk_widget_get_primary_clipboard(GTK_WIDGET(self->view));
	const gboolean ours		= gdk_clipboard_get_content(clipboard) == self->primary;
	const gboolean selected = gtk_text_buffer_get_has_selection(self->buffer);
	if (selected != ours)
		gdk_clipboard_set_content(clipboard, selected ? self->primary : NULL);
}

// GTK's view gives the buffer the primary selection when it is realized and takes it when unrealized
static void on_realize(GtkWidget *view, BerestaEditorView *self) { set_own_primary(self, self->formatted); }

static void on_unrealize(GtkWidget *view, BerestaEditorView *self) { set_own_primary(self, FALSE); }

// a drag of the selection. GTK's view starts its own from inside its drag gesture, with the content
// that leaves out hidden text: a gesture in one group with it, asked first, starts ours and ends both
static void on_drag_pressed(GtkGestureDrag *drag, double x, double y, BerestaEditorView *self) {
	GtkTextIter at, s, e;
	int bx, by;
	self->drags_selection		= FALSE;
	const GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(drag));
	if (!self->formatted || !self->ed || (state & GDK_SHIFT_MASK) || !gtk_text_buffer_get_selection_bounds(self->buffer, &s, &e))
		return;
	gtk_text_view_window_to_buffer_coords(self->view, GTK_TEXT_WINDOW_WIDGET, (int)x, (int)y, &bx, &by);
	// (outside the text it gives the nearest place, as GTK's view does)
	gtk_text_view_get_iter_at_location(self->view, &at, bx, by);
	self->drags_selection = gtk_text_iter_in_range(&at, &s, &e);
}

static void forget_drag(BerestaEditorView *self) {
	self->dnd = NULL;
	for (int i = 0; i < 2; i++)
		if (self->dragged[i]) {
			gtk_text_buffer_delete_mark(self->buffer, self->dragged[i]);
			self->dragged[i] = NULL;
		}
}

static void on_dnd_done(GdkDrag *drag, BerestaEditorView *self) {
	if (!self->dragged[0])
		return;
	// moved: the dropped text is in, what was dragged goes; the caret stays where the drop put it.
	// (GTK's view asks to move only what it drags itself: a drop here says "copy" of ours)
	if ((gdk_drag_get_selected_action(drag) == GDK_ACTION_MOVE || self->moved_here) && commands_allowed(self)) {
		GtkTextIter s, e, at;
		gtk_text_buffer_get_iter_at_mark(self->buffer, &at, gtk_text_buffer_get_insert(self->buffer));
		GtkTextMark *place = gtk_text_buffer_create_mark(self->buffer, NULL, &at, FALSE);
		gtk_text_buffer_get_iter_at_mark(self->buffer, &s, self->dragged[0]);
		gtk_text_buffer_get_iter_at_mark(self->buffer, &e, self->dragged[1]);
		if (self->formatted)
			type_over(self, gtk_text_iter_get_offset(&s), gtk_text_iter_get_offset(&e), "", 0);
		else
			gtk_text_buffer_delete(self->buffer, &s, &e);
		gtk_text_buffer_get_iter_at_mark(self->buffer, &at, place);
		gtk_text_buffer_delete_mark(self->buffer, place);
		select_quietly(self, gtk_text_iter_get_offset(&at), gtk_text_iter_get_offset(&at));
		save_anchors(self);
	}
	forget_drag(self);
}

static void on_dnd_cancelled(GdkDrag *drag, GdkDragCancelReason reason, BerestaEditorView *self) { forget_drag(self); }

static void on_drag_moved(GtkGestureDrag *gesture, double dx, double dy, BerestaEditorView *self) {
	GtkTextIter s, e;
	double x, y, sx, sy;
	GtkNative *native = gtk_widget_get_native(GTK_WIDGET(self->view));
	GdkEvent *event	  = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(gesture));
	GdkDevice *device = gtk_gesture_get_device(GTK_GESTURE(gesture));
	graphene_point_t at;
	// a touch selects words instead (GTK's), a second press of a double click too
	if (!self->drags_selection || self->presses > 1 || self->dragged[0] || !event || !device ||
			gdk_device_get_source(device) == GDK_SOURCE_TOUCHSCREEN ||
			!gtk_drag_check_threshold(GTK_WIDGET(self->view), 0, 0, (int)dx, (int)dy) ||
			!gtk_text_buffer_get_selection_bounds(self->buffer, &s, &e) || !gtk_gesture_drag_get_start_point(gesture, &x, &y) ||
			!gtk_widget_compute_point(GTK_WIDGET(self->view), GTK_WIDGET(native), &GRAPHENE_POINT_INIT((float)x, (float)y), &at))
		return;
	self->drags_selection = FALSE;
	gtk_native_get_surface_transform(native, &sx, &sy);
	g_autofree char *text				  = beresta_selection_text(self->buffer);
	g_autofree char *seen				  = gtk_text_buffer_get_text(self->buffer, &s, &e, FALSE);
	g_autoptr(GdkContentProvider) content = gdk_content_provider_new_typed(G_TYPE_STRING, text);
	const GdkDragAction actions			  = gtk_text_view_get_editable(self->view) ? GDK_ACTION_COPY | GDK_ACTION_MOVE : GDK_ACTION_COPY;
	g_autoptr(GdkDrag) drag				  = gdk_drag_begin(gdk_event_get_surface(event), device, content, actions, at.x + sx, at.y + sy);
	if (drag) {
		self->moved_here = FALSE;
		self->dnd		 = drag; // (until one of the two signals below)
		self->dragged[0] = gtk_text_buffer_create_mark(self->buffer, NULL, &s, FALSE);
		self->dragged[1] = gtk_text_buffer_create_mark(self->buffer, NULL, &e, TRUE);
		g_signal_connect_object(drag, "dnd-finished", G_CALLBACK(on_dnd_done), self, 0);
		g_signal_connect_object(drag, "cancel", G_CALLBACK(on_dnd_cancelled), self, 0);
		GtkWidget *label = gtk_label_new(seen);
		gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
		gtk_label_set_max_width_chars(GTK_LABEL(label), 40);
		gtk_label_set_lines(GTK_LABEL(label), 4);
		gtk_drag_icon_set_child(GTK_DRAG_ICON(gtk_drag_icon_get_for_drag(drag)), label);
	}
	gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_DENIED);
}

// only in the formatted view: the source view keeps GTK's gestures as they are
static void set_own_drag(BerestaEditorView *self, gboolean own) {
	if (own == (self->drag != NULL))
		return;
	if (!own) {
		gtk_gesture_ungroup(self->drag);
		gtk_widget_remove_controller(GTK_WIDGET(self->view), GTK_EVENT_CONTROLLER(self->drag));
		self->drag = NULL;
		return;
	}
	GtkGesture *gtks		   = NULL;
	g_autoptr(GListModel) list = gtk_widget_observe_controllers(GTK_WIDGET(self->view));
	for (guint i = 0; i < g_list_model_get_n_items(list) && !gtks; i++) {
		g_autoptr(GtkEventController) c = g_list_model_get_item(list, i);
		if (GTK_IS_GESTURE_DRAG(c) && gtk_event_controller_get_propagation_phase(c) != GTK_PHASE_NONE)
			gtks = GTK_GESTURE(c);
	}
	if (!gtks)
		return; // GTK's own drag then, of the visible text
	GtkGesture *drag = self->drag = gtk_gesture_drag_new();
	// (in GTK's phase, where the last added goes first: from an earlier one, it would keep the events
	// from GTK's gesture as soon as that claims them, and a selection by mouse would stop growing)
	gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(drag),
			gtk_event_controller_get_propagation_phase(GTK_EVENT_CONTROLLER(gtks)));
	g_signal_connect(drag, "drag-begin", G_CALLBACK(on_drag_pressed), self);
	g_signal_connect(drag, "drag-update", G_CALLBACK(on_drag_moved), self);
	gtk_widget_add_controller(GTK_WIDGET(self->view), GTK_EVENT_CONTROLLER(drag));
	gtk_gesture_group(drag, gtks);
}


/* ==== the formatted view: the switch ==== */

// the text at the caret, or at the top if the caret is out of sight, stays where it is on screen
static void set_formatted(BerestaEditorView *self, gboolean formatted) {
	GdkRectangle visible, at;
	GtkTextIter it;
	gtk_text_view_get_visible_rect(self->view, &visible);
	gtk_text_buffer_get_iter_at_mark(self->buffer, &it, gtk_text_buffer_get_insert(self->buffer));
	gtk_text_view_get_cursor_locations(self->view, &it, &at, NULL);
	if (at.y < visible.y || at.y + at.height > visible.y + visible.height) {
		gtk_text_view_get_line_at_y(self->view, &it, MAX(visible.y, 0), NULL);
		gtk_text_view_get_cursor_locations(self->view, &it, &at, NULL);
	}
	const double room	  = visible.height - at.height;
	const double share	  = room > 0 ? CLAMP((at.y - visible.y) / room, 0.0, 1.0) : 0;
	const gboolean scroll = visible.y > 0;

	self->formatted = formatted;
	beresta_find_bar_set_replace_func(self->find, formatted ? replace_match : NULL, self);
	set_own_primary(self, formatted);
	set_own_drag(self, formatted);
	if (!self->ed)
		return;
	refresh_styles(self);
	settle_selection(self);
	if (!scroll)
		return;
	if (!self->scroll_place)
		self->scroll_place = gtk_text_buffer_create_mark(self->buffer, NULL, &it, TRUE);
	else
		gtk_text_buffer_move_mark(self->buffer, self->scroll_place, &it);
	gtk_text_view_scroll_to_mark(self->view, self->scroll_place, 0, TRUE, 0, share);
}


/* ==== selection ==== */

static void save_anchors(BerestaEditorView *self) {
	if (!self->ed)
		return;
	int s, e;
	selection(self, &s, &e);
	self->anchor_insert_last = s != e && caret(self) == e;
	self->anchored			 = brs_editor_cursor_save(self->ed, (size_t)s, &self->anchor[0]) == BRS_OK &&
					 brs_editor_cursor_save(self->ed, (size_t)e, &self->anchor[1]) == BRS_OK;
}

// an attachment link is one thing on screen: the caret and the selection's ends never fall
// inside it, nor inside the hidden text of the formatted view
static void put_selection_right(BerestaEditorView *self) {
	if (!self->ed || self->composing)
		return;
	int s, e, as, ae;
	selection(self, &s, &e);
	int a = s, b = e;
	if (s == e) {
		if (attachment_around(self, s, &as, &ae)) {
			// moving right lands after the link, left before; a click goes to the nearer end
			if (s > self->last_caret)
				a = ae;
			else if (s < self->last_caret)
				a = as;
			else
				a = s - as <= ae - s ? as : ae;
		}
		b = a;
	} else {
		// the end that moved goes on the way it went (Shift+Left back over a link gives it up),
		// the other takes the whole link in
		const int ins = caret(self);
		if (attachment_around(self, s, &as, &ae))
			a = ins == s && s > self->last_caret ? ae : as;
		if (attachment_around(self, e, &as, &ae))
			b = ins == e && e < self->last_caret ? as : ae;
	}
	if (self->formatted && a == b)
		a = b = caret_point(self, a);
	else if (self->formatted) {
		a = hidden_edge(self, a, FALSE);
		b = hidden_edge(self, b, TRUE);
	}
	if (a != s || b != e) {
		if (s != e && caret(self) == e)
			select_offsets(self, b, a);
		else
			select_offsets(self, a, b);
	}
	self->last_caret = caret(self);
	if (self->formatted)
		claim_primary(self);
}

// once both marks have moved
static gboolean selection_idle_cb(gpointer data) {
	BerestaEditorView *self = data;
	self->selection_idle	= 0;
	put_selection_right(self);
	return G_SOURCE_REMOVE;
}

static void settle_selection(BerestaEditorView *self) {
	g_clear_handle_id(&self->selection_idle, g_source_remove);
	put_selection_right(self);
}

static void on_mark_set(GtkTextBuffer *buffer, GtkTextIter *iter, GtkTextMark *mark, BerestaEditorView *self) {
	if (mark != gtk_text_buffer_get_insert(buffer) && mark != gtk_text_buffer_get_selection_bound(buffer))
		return;
	if (!self->ed || self->applying_remote)
		return;
	if ((self->presenter || self->formatted) && !self->selection_idle)
		self->selection_idle = g_idle_add_full(BATCH_PRIORITY - 1, selection_idle_cb, self, NULL);
	// only the user's moves: those of remote edits and commands are put right by the anchors
	if (self->in_replace || self->in_command || self->pending->len || self->needs_reload)
		return;
	save_anchors(self);
	update_actions(self);
}


/* ==== opening and closing ==== */

static void update_page(BerestaEditorView *self) {
	if (self->ed)
		gtk_stack_set_visible_child_name(self->stack, "text");
	else
		gtk_stack_set_visible_child_name(self->stack, "empty");
}

static void set_title(BerestaEditorView *self, const char *title) {
	if (!g_strcmp0(self->title, title))
		return;
	g_free(self->title);
	self->title = g_strdup(title);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_TITLE]);
}

static void close_editor(BerestaEditorView *self) {
	g_clear_handle_id(&self->style_timer, g_source_remove);
	g_clear_handle_id(&self->batch_idle, g_source_remove);
	g_clear_handle_id(&self->selection_idle, g_source_remove);
	g_clear_handle_id(&self->doomed_idle, g_source_remove);
	if (self->flush_timer) {
		g_clear_handle_id(&self->flush_timer, g_source_remove);
		beresta_library_flush(self->library);
	}
	self->paste_generation++;
	if (!self->ed)
		return;
	if (self->presenter) {
		beresta_attachment_presenter_set_editor(self->presenter, NULL, FALSE);
		beresta_attachment_presenter_update(self->presenter, NULL, 0);
	}
	brs_editor_on_remote_edit(self->ed, NULL, NULL);
	brs_editor_on_undo_state(self->ed, NULL, NULL);
	brs_editor_close(self->ed);
	self->ed = NULL;
	self->generation++;
	g_clear_object(&self->info);
	self->anchored = self->needs_reload = self->restore_selection = self->restyle_due = self->edited = FALSE;
	self->can_undo = self->can_redo = self->expect_attach = FALSE;
	self->attach_caret = self->doomed[0] = -1;
	g_array_set_size(self->pending, 0);
	self->applying_remote++;
	gtk_text_buffer_set_text(self->buffer, "", 0);
	self->applying_remote--;
	gtk_text_view_set_editable(self->view, FALSE);
	gtk_text_view_set_cursor_visible(self->view, FALSE);
	beresta_text_view_set_date(BERESTA_TEXT_VIEW(self->view), "");
}

static gboolean open_editor(BerestaEditorView *self) {
	brs_lib_t *lib	 = beresta_library_get_handle(self->library);
	brs_editor_t *ed = NULL;
	if (!lib || brs_editor_open(lib, self->note, BRS_UNIT_CODEPOINT, &ed) < 0)
		return FALSE;
	self->ed = ed;
	self->generation++;
	self->entered = FALSE;
	brs_editor_on_remote_edit(ed, remote_edit_cb, self);
	brs_editor_on_undo_state(ed, undo_state_cb, self);
	self->can_undo = brs_editor_can_undo(ed);
	self->can_redo = brs_editor_can_redo(ed);
	reload_from_core(self);
	self->anchor_insert_last = FALSE;
	select_quietly(self, 0, 0);
	save_anchors(self);
	gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(self->view)), 0);
	refresh_note(self);
	if (self->presenter)
		beresta_attachment_presenter_set_editor(self->presenter, ed, gtk_text_view_get_editable(self->view));
	refresh_styles(self);
	if (self->formatted)
		settle_selection(self);
	return TRUE;
}

static void tell_note_gone(BerestaEditorView *self) { g_signal_emit(self, signals[SIGNAL_NOTE_GONE], 0); }

// the note was purged (or the library closed): nothing to show any more
static void note_went_away(BerestaEditorView *self) {
	if (!self->note)
		return;
	close_editor(self);
	g_clear_pointer(&self->note, g_free);
	set_title(self, "");
	update_page(self);
	update_actions(self);
	tell_note_gone(self);
}

typedef struct {
	GWeakRef self;
	guint generation;
	gboolean opening; // the note could not be opened (else: a call said BRS_ERR_STATE)
} Later;

static gboolean later_cb(gpointer data) {
	Later *l				= data;
	BerestaEditorView *self = g_weak_ref_get(&l->self);
	if (self && self->generation == l->generation) {
		if (!l->opening)
			note_went_away(self);
		else if (!self->note)
			tell_note_gone(self);
	}
	g_clear_object(&self);
	g_weak_ref_clear(&l->self);
	g_free(l);
	return G_SOURCE_REMOVE;
}

static void later(BerestaEditorView *self, gboolean opening) {
	Later *l = g_new0(Later, 1);
	g_weak_ref_init(&l->self, self);
	l->generation = self->generation;
	l->opening	  = opening;
	g_idle_add(later_cb, l);
}

// a call said BRS_ERR_STATE: never tear the editor down in the middle of the buffer's work
static void note_went_away_later(BerestaEditorView *self) { later(self, FALSE); }

static char *format_date(gint64 ms) {
	g_autoptr(GDateTime) dt = g_date_time_new_from_unix_local(ms / 1000);
	// macOS: a long date and a short time ("December 17, 2026 at 2:05 PM")
	char *s = dt ? g_date_time_format(dt, C_("Editor", "%B %-d, %Y at %-I:%M %p")) : NULL;
	return s ? s : g_strdup("");
}

static void set_pin_label(BerestaEditorView *self, const char *label) {
	if (!g_strcmp0(self->pin_label, label))
		return;
	g_free(self->pin_label);
	self->pin_label = g_strdup(label);
	g_menu_remove(self->pin_section, 0);
	g_menu_insert(self->pin_section, 0, label, "note.pin");
}

static void set_markdown_label(BerestaEditorView *self) {
	if (!self->view_section)
		return;
	const gboolean hidden = g_settings_get_boolean(beresta_settings(), "formatted-view");
	g_menu_remove_all(self->view_section);
	g_menu_append(self->view_section, hidden ? C_("Menu", "Show Markdown") : C_("Menu", "Hide Markdown"), "app.toggle-markdown");
}

static void refresh_note(BerestaEditorView *self) {
	BerestaNote *n = self->ed ? beresta_library_note(self->library, self->note) : NULL;
	g_clear_object(&self->info);
	self->info = n;
	// the trash is read-only: a note is restored before it is edited
	const gboolean editable = n && !n->trashed;
	if (gtk_text_view_get_editable(self->view) != editable) {
		gtk_text_view_set_editable(self->view, editable);
		if (self->presenter && self->ed)
			beresta_attachment_presenter_set_editor(self->presenter, self->ed, editable);
	}
#ifdef BERESTA_HAVE_SPELLING
	// its corrections would edit a note in the trash
	spelling_text_buffer_adapter_set_enabled(self->spelling, editable);
#endif
	gtk_text_view_set_cursor_visible(self->view, editable);
	beresta_find_bar_set_editable(self->find, editable);
	g_autofree char *date = n ? format_date(n->updated) : g_strdup("");
	beresta_text_view_set_date(BERESTA_TEXT_VIEW(self->view), date);
	set_title(self, n ? n->title : "");
	set_pin_label(self, n && n->pinned ? C_("Editor", "Unpin Note") : C_("Editor", "Pin Note"));
	update_actions(self);
}


/* ==== notifications ==== */

static void on_library_changed(BerestaLibrary *library, BerestaChanges *changes, BerestaEditorView *self) {
	if (!self->note)
		return;
	if (changes->gone && g_hash_table_contains(changes->gone, self->note))
		note_went_away(self);
	else if (self->ed && changes->notes && g_hash_table_contains(changes->notes, self->note))
		refresh_note(self);
}

static void on_remote_changes(GObject *source, BerestaEditorView *self) {
	if (!self->ed)
		return;
	self->restyle_due = TRUE;
	end_batch(self);
}

static void on_presenter_inserting(GObject *presenter, GParamSpec *pspec, BerestaEditorView *self) { update_actions(self); }

static void on_clipboard_changed(GdkClipboard *clipboard, BerestaEditorView *self) { update_actions(self); }

static void on_preedit_changed(GtkTextView *view, const char *preedit, BerestaEditorView *self) {
	const gboolean composing = preedit && *preedit;
	if (composing == self->composing)
		return;
	self->composing = composing;
	update_actions(self);
	if (!composing && (self->restyle_due || self->pending->len || self->needs_reload))
		schedule_batch_end(self);
}


/* ==== commands of the core ==== */

static void report_error(BerestaEditorView *self, int rc) {
	switch (rc) {
	case BRS_ERR_BUSY:
		// another copy of the app holds the database: the view is back, typing again works
		beep(self);
		return;
	case BRS_ERR_RANGE:
	case BRS_ERR_INVALID:
	case BRS_ERR_STATE:
	case BRS_ERR_NOTFOUND:
		return;
	default:
		break;
	}
	AdwDialog *alert = adw_alert_dialog_new(C_("NoteList", "The note could not be changed."), beresta_error_message(rc));
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(alert), "close", C_("Menu", "Close"));
	adw_dialog_present(alert, GTK_WIDGET(self));
}

static void own_change_done(BerestaEditorView *self) {
	refresh_styles(self);
	beresta_library_note_edited(self->library);
	schedule_flush(self);
	update_actions(self);
}

// a command made its change in the core (it came through the remote-edit callback): select what
// it gave, restyle, and tell sync
static void command_done(BerestaEditorView *self, int rc, size_t start, size_t end) {
	if (self->needs_reload || self->pending->len)
		apply_pending(self);
	if (rc == BRS_ERR_STATE) {
		note_went_away_later(self);
		return;
	}
	if (rc < 0) {
		report_error(self, rc);
		return;
	}
	if (rc == BRS_DONE)
		return;
	const size_t len		 = (size_t)char_count(self);
	start					 = MIN(start, len);
	end						 = MIN(MAX(start, end), len);
	self->anchor_insert_last = FALSE;
	select_quietly(self, (int)start, (int)end);
	save_anchors(self);
	scroll_to_caret(self);
	own_change_done(self);
	if (self->formatted)
		settle_selection(self);
}

typedef int (*CommandFn)(brs_editor_t *ed, size_t *start, size_t *end, int arg);

static void run_command(BerestaEditorView *self, CommandFn fn, int arg) {
	if (!commands_allowed(self)) {
		beep(self);
		return;
	}
	int s, e;
	selection(self, &s, &e);
	size_t start = (size_t)s, end = (size_t)e;
	self->in_command++;
	const int rc = fn(self->ed, &start, &end, arg);
	self->in_command--;
	if (rc == BRS_DONE)
		beep(self); // not for here: a list command outside a list, a link over lines
	command_done(self, rc, start, end);
}

static int cmd_format(brs_editor_t *ed, size_t *s, size_t *e, int format) {
	return brs_editor_format(ed, *s, *e, (enum brs_format_t)format, s, e);
}

static int cmd_link(brs_editor_t *ed, size_t *s, size_t *e, int arg) { return brs_editor_link(ed, *s, *e, s, e); }

static int cmd_rule(brs_editor_t *ed, size_t *s, size_t *e, int arg) {
	const int rc = brs_editor_insert_rule(ed, *s, s);
	*e			 = *s;
	return rc;
}

// two columns, two rows, as Notes starts one
static int cmd_insert_table(brs_editor_t *ed, size_t *s, size_t *e, int arg) { return brs_editor_insert_table(ed, *s, 2, 2, s, e); }

static int cmd_move_item(brs_editor_t *ed, size_t *s, size_t *e, int down) { return brs_editor_move_item(ed, *s, *e, down != 0, s, e); }

static int cmd_indent(brs_editor_t *ed, size_t *s, size_t *e, int inward) {
	return inward ? brs_editor_indent(ed, *s, *e, s, e) : brs_editor_outdent(ed, *s, *e, s, e);
}

static void format(BerestaEditorView *self, enum brs_format_t f) { run_command(self, cmd_format, (int)f); }

// a key in a table: FALSE (nothing done) outside one, for the key's usual meaning
static gboolean table_key(BerestaEditorView *self, enum brs_table_op_t op) {
	if (!commands_allowed(self) || !caret_in_table(self))
		return FALSE;
	int s, e;
	selection(self, &s, &e);
	size_t start = (size_t)s, end = (size_t)e;
	self->in_command++;
	const int rc = brs_editor_table(self->ed, start, end, op, &start, &end);
	self->in_command--;
	if (rc == BRS_DONE)
		return FALSE;
	command_done(self, rc, start, end);
	return TRUE;
}

// text the user typed (a line break, a tab, a paste): through the buffer, replacing the selection
static void type_text(BerestaEditorView *self, const char *text) {
	gtk_text_buffer_begin_user_action(self->buffer);
	gtk_text_buffer_delete_selection(self->buffer, TRUE, TRUE);
	gtk_text_buffer_insert_interactive_at_cursor(self->buffer, text, -1, TRUE);
	gtk_text_buffer_end_user_action(self->buffer);
	scroll_to_caret(self);
}

static void delete_selection_as_user_edit(BerestaEditorView *self) {
	gtk_text_buffer_delete_selection(self->buffer, TRUE, TRUE);
	flush_doomed(self);
}

// Return: the core continues a list or a quote (soft: stays in the item, no new marker);
// BRS_DONE: a plain line break
static gboolean return_key(BerestaEditorView *self, gboolean soft) {
	if (!commands_allowed(self))
		return FALSE;
	int s, e;
	selection(self, &s, &e);
	if (s != e) {
		// the selection goes first, as the user's edit
		delete_selection_as_user_edit(self);
		if (self->pending->len || self->needs_reload)
			return TRUE; // the core refused it and the view is being put back: no line break either
	}
	size_t at = (size_t)caret(self);
	self->in_command++;
	const int rc = soft ? brs_editor_line_break(self->ed, at, &at) : brs_editor_newline(self->ed, at, &at);
	self->in_command--;
	if (rc == BRS_DONE) {
		type_text(self, "\n");
		return TRUE;
	}
	command_done(self, rc, at, at);
	return TRUE;
}

// the user's edit in the formatted view: the core works it out over [start, end), makes it (it
// comes back through the remote-edit callback) and says where the caret goes
static gboolean type_over(BerestaEditorView *self, int start, int end, const char *text, gsize len) {
	if (!edits_allowed(self))
		return FALSE;
	size_t at = (size_t)start;
	self->in_command++;
	const int rc = brs_editor_type(self->ed, (size_t)start, (size_t)end, text, len, &at);
	self->in_command--;
	if (self->needs_reload || self->pending->len)
		apply_pending(self);
	if (rc == BRS_ERR_STATE)
		note_went_away_later(self);
	else if (rc < 0)
		report_error(self, rc);
	if (rc < 0)
		return FALSE;
	const int to = (int)MIN(at, (size_t)char_count(self));
	select_quietly(self, to, to);
	save_anchors(self);
	// restyled at the end of the turn, as typing is: this may be inside the buffer's own signal
	if (rc != BRS_DONE)
		user_did_edit(self);
	else
		schedule_batch_end(self); // only hidden text there: the caret still goes out of it
	return TRUE;
}

static void flush_doomed(BerestaEditorView *self) {
	g_clear_handle_id(&self->doomed_idle, g_source_remove);
	if (self->doomed[0] < 0)
		return;
	const int from = self->doomed[0], to = self->doomed[1];
	self->doomed[0] = -1;
	type_over(self, from, to, "", 0);
}

static gboolean replace_match(gpointer data, int start, int end, const char *with) {
	return type_over(data, start, end, with, strlen(with));
}

// one character (a grapheme) of [start, end), an attachment link as a whole
static void delete_character(BerestaEditorView *self, int start, int end) {
	int s, e;
	if (attachment_around(self, start, &s, &e))
		start = s;
	if (attachment_around(self, end, &s, &e))
		end = e;
	type_over(self, start, end, "", 0);
	scroll_to_caret(self);
}

// Backspace: the block (a heading, a list item, a quote) at the start of its text, else the
// character before the caret, hidden text passed over
static void on_backspace(GtkTextView *view, BerestaEditorView *self) {
	if (!self->formatted || !self->ed || self->composing || !gtk_text_view_get_editable(view))
		return;
	settle_selection(self);
	if (gtk_text_buffer_get_has_selection(self->buffer))
		return; // GTK deletes it: on_delete_range_before
	g_signal_stop_emission_by_name(view, "backspace");
	if (!commands_allowed(self)) {
		beep(self);
		return;
	}
	size_t out = (size_t)caret(self);
	self->in_command++;
	const int rc = brs_editor_backspace(self->ed, out, &out);
	self->in_command--;
	if (rc != BRS_DONE) {
		command_done(self, rc, out, out);
		return;
	}
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_offset(self->buffer, &it, (int)out);
	if (!out || !gtk_text_iter_backward_cursor_position(&it))
		beep(self);
	else
		delete_character(self, gtk_text_iter_get_offset(&it), (int)out);
}

// the end of the next word. GTK's own passes over an end that hidden text follows ("**bold**")
static void to_word_end(BerestaEditorView *self, GtkTextIter *it) {
	while (gtk_text_iter_forward_word_end(it)) {
		GtkTextIter last = *it;
		gtk_text_iter_backward_char(&last);
		if (!gtk_text_iter_has_tag(&last, beresta_editor_style_tag(self->style, BERESTA_STYLE_HIDDEN)))
			return;
	}
}

// a double click: the word there (GTK's own runs over the words it hides something after)
static gboolean on_extend_selection(GtkTextView *view, GtkTextExtendSelection what, const GtkTextIter *location, GtkTextIter *start,
		GtkTextIter *end, BerestaEditorView *self) {
	if (!self->formatted || !self->ed || what != GTK_TEXT_EXTEND_SELECTION_WORD)
		return FALSE;
	// a click on a letter after hidden text is at the start of that text
	GtkTextIter at;
	gtk_text_buffer_get_iter_at_offset(self->buffer, &at, skip_hidden(self, gtk_text_iter_get_offset(location), TRUE));
	if (!gtk_text_iter_inside_word(&at))
		return FALSE;
	GtkTextTag *hidden = beresta_editor_style_tag(self->style, BERESTA_STYLE_HIDDEN);
	*start = *end = at;
	while (!gtk_text_iter_starts_word(start) || gtk_text_iter_has_tag(start, hidden))
		if (!gtk_text_iter_backward_word_start(start))
			break;
	to_word_end(self, end);
	return TRUE;
}

// Delete and Ctrl+Delete; the other deletions are GTK's ranges
static void on_delete_from_cursor(GtkTextView *view, GtkDeleteType type, int count, BerestaEditorView *self) {
	if (!self->formatted || !self->ed || self->composing || !gtk_text_view_get_editable(view))
		return;
	settle_selection(self);
	if (count != 1 || (type != GTK_DELETE_CHARS && type != GTK_DELETE_WORD_ENDS) || gtk_text_buffer_get_has_selection(self->buffer))
		return;
	g_signal_stop_emission_by_name(view, "delete-from-cursor");
	if (!commands_allowed(self)) {
		beep(self);
		return;
	}
	GtkTextIter it;
	const int at = caret(self), from = type == GTK_DELETE_CHARS ? skip_hidden(self, at, TRUE) : at;
	gtk_text_buffer_get_iter_at_offset(self->buffer, &it, from);
	if (type == GTK_DELETE_WORD_ENDS)
		to_word_end(self, &it);
	else if (!gtk_text_iter_forward_cursor_position(&it))
		gtk_text_buffer_get_end_iter(self->buffer, &it);
	const int to = gtk_text_iter_get_offset(&it);
	if (to <= from)
		beep(self);
	else
		delete_character(self, from, to);
}

static void move_caret(BerestaEditorView *self, const GtkTextIter *to, gboolean extend) {
	if (extend)
		gtk_text_buffer_move_mark(self->buffer, gtk_text_buffer_get_insert(self->buffer), to);
	else
		gtk_text_buffer_place_cursor(self->buffer, to);
	settle_selection(self);
	scroll_to_caret(self);
}

// GTK deleted a selection or a range: nothing comes in its place
static void on_deleted(BerestaEditorView *self) { flush_doomed(self); }

// one character on, to the right or to the left on screen, past the hidden text on the way; FALSE at
// the end of the text. Not gtk_text_view_move_visually: past the last character of a line it counts
// from the hidden text before that one, and comes back (GTK 4.18)
static gboolean step_over(BerestaEditorView *self, GtkTextIter *it, gboolean right) {
	GtkTextIter s = *it, e = *it;
	gtk_text_iter_set_line_offset(&s, 0);
	if (!gtk_text_iter_ends_line(&e))
		gtk_text_iter_forward_to_line_end(&e);
	g_autofree char *line		  = gtk_text_buffer_get_text(self->buffer, &s, &e, TRUE);
	g_autoptr(PangoLayout) layout = gtk_widget_create_pango_layout(GTK_WIDGET(self->view), line);
	const gboolean rtl = pango_layout_line_get_resolved_direction(pango_layout_get_line_readonly(layout, 0)) == PANGO_DIRECTION_RTL;
	const gboolean on  = right != rtl;
	const int from	   = gtk_text_iter_get_offset(it);
	gtk_text_buffer_get_iter_at_offset(self->buffer, it, skip_hidden(self, from, on));
	// (their results are FALSE at the end of the text too, moved or not)
	if (on)
		gtk_text_iter_forward_cursor_position(it);
	else
		gtk_text_iter_backward_cursor_position(it);
	return gtk_text_iter_get_offset(it) != from;
}

// Left and Right pass the hidden text and one character at a step, extending the selection too (GTK
// stops at its edge, from where the caret would be put back), Ctrl+Right stops at the ends of words
// it hides something after
static void on_move_cursor(GtkTextView *view, GtkMovementStep step, int count, gboolean extend, BerestaEditorView *self) {
	if (!self->formatted || !self->ed || self->composing)
		return;
	settle_selection(self);
	const gboolean selected = gtk_text_buffer_get_has_selection(self->buffer);
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_mark(self->buffer, &it, gtk_text_buffer_get_insert(self->buffer));
	if (step == GTK_MOVEMENT_VISUAL_POSITIONS && !extend && !selected) {
		for (; count; count += count > 0 ? -1 : 1) {
			const int from = gtk_text_iter_get_offset(&it);
			int to		   = from, s, e;
			while (to == from && step_over(self, &it, count > 0))
				to = caret_point(self, gtk_text_iter_get_offset(&it));
			if (attachment_around(self, to, &s, &e))
				to = caret_point(self, to > from ? e : s);
			gtk_text_buffer_get_iter_at_offset(self->buffer, &it, to);
			if (to == from)
				break;
		}
	} else if (step == GTK_MOVEMENT_VISUAL_POSITIONS && extend) {
		for (; count; count += count > 0 ? -1 : 1) {
			const GtkTextIter from = it;
			const int seen		   = skip_hidden(self, gtk_text_iter_get_offset(&it), TRUE);
			int to				   = seen;
			while (to == seen && step_over(self, &it, count > 0))
				to = skip_hidden(self, gtk_text_iter_get_offset(&it), TRUE);
			if (to == seen) { // nothing more to take in that way
				it = from;
				break;
			}
		}
		// back at the anchor, but for hidden text: no selection
		GtkTextIter anchor;
		gtk_text_buffer_get_iter_at_mark(self->buffer, &anchor, gtk_text_buffer_get_selection_bound(self->buffer));
		if (skip_hidden(self, gtk_text_iter_get_offset(&it), TRUE) == skip_hidden(self, gtk_text_iter_get_offset(&anchor), TRUE))
			it = anchor;
	} else if (step == GTK_MOVEMENT_WORDS && count && (count > 0) == (gtk_widget_get_direction(GTK_WIDGET(view)) != GTK_TEXT_DIR_RTL)) {
		for (int n = ABS(count); n > 0; n--)
			to_word_end(self, &it);
	} else
		return;
	g_signal_stop_emission_by_name(view, "move-cursor");
	move_caret(self, &it, extend);
}

// GTK moved the caret: out of hidden text before the next key
static void on_moved_cursor(GtkTextView *view, GtkMovementStep step, int count, gboolean extend, BerestaEditorView *self) {
	if (self->formatted)
		settle_selection(self);
}

// Tab and Shift-Tab: list items move in and out; FALSE (no list) for the key's usual meaning
static gboolean tab_key(BerestaEditorView *self, gboolean inward) {
	if (!commands_allowed(self))
		return FALSE;
	int s, e;
	selection(self, &s, &e);
	size_t start = (size_t)s, end = (size_t)e;
	self->in_command++;
	const int rc = cmd_indent(self->ed, &start, &end, inward);
	self->in_command--;
	if (rc == BRS_DONE)
		return FALSE;
	command_done(self, rc, start, end);
	return TRUE;
}

gboolean beresta_editor_view_key(BerestaEditorView *self, guint keyval, GdkModifierType state) {
	// Return and Tab belong to the input method while it composes
	if (!self->ed || self->composing)
		return FALSE;
	if (self->formatted)
		settle_selection(self);
	GdkModifierType mods = state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_ALT_MASK | GDK_SUPER_MASK | GDK_META_MASK);
	if (keyval == GDK_KEY_Escape && !mods && beresta_find_bar_is_open(self->find)) {
		beresta_find_bar_close(self->find);
		return TRUE;
	}
	if (!gtk_text_view_get_editable(self->view))
		return FALSE;
	switch (keyval) {
	case GDK_KEY_Return:
	case GDK_KEY_KP_Enter:
	case GDK_KEY_ISO_Enter:
		self->expect_attach = FALSE;
		// in a table first (the next cell or row, as in Notes), else the list commands
		if (!mods)
			return table_key(self, BRS_TABLE_ROW_DOWN) || return_key(self, FALSE);
		if (mods == GDK_SHIFT_MASK)
			return table_key(self, BRS_TABLE_ROW_UP) || return_key(self, TRUE);
		if (mods == GDK_ALT_MASK) {
			if (!table_key(self, BRS_TABLE_LINE_BREAK) && commands_allowed(self))
				type_text(self, "\n"); // a line break without the list's continuation
			return TRUE;
		}
		return FALSE;
	case GDK_KEY_Tab:
	case GDK_KEY_KP_Tab:
	case GDK_KEY_ISO_Left_Tab:
		self->expect_attach = FALSE;
		if (keyval == GDK_KEY_ISO_Left_Tab)
			mods |= GDK_SHIFT_MASK;
		if (!mods) {
			if (!table_key(self, BRS_TABLE_NEXT_CELL) && !tab_key(self, TRUE) && commands_allowed(self))
				type_text(self, "\t");
			return TRUE;
		}
		if (mods == GDK_SHIFT_MASK) {
			// outside a table and a list: nothing (the focus stays in the text)
			if (!table_key(self, BRS_TABLE_PREV_CELL))
				tab_key(self, FALSE);
			return TRUE;
		}
		// Option-Tab of macOS (a tab even in a list item); GtkTextView's would move the focus out
		if (mods == GDK_CONTROL_MASK) {
			if (commands_allowed(self))
				type_text(self, "\t");
			return TRUE;
		}
		return FALSE;
	default:
		return FALSE;
	}
}

static gboolean on_key_pressed(GtkEventControllerKey *keys, guint keyval, guint keycode, GdkModifierType state, BerestaEditorView *self) {
	return beresta_editor_view_key(self, keyval, state);
}


/* ==== checklists ==== */

static void toggle_task_at(BerestaEditorView *self, int pos) {
	if (!commands_allowed(self))
		return;
	self->in_command++;
	const int rc = brs_editor_toggle_task(self->ed, (size_t)pos);
	self->in_command--;
	if (self->needs_reload || self->pending->len)
		apply_pending(self);
	if (rc == BRS_ERR_STATE) {
		note_went_away_later(self);
		return;
	}
	if (rc < 0) {
		if (rc == BRS_ERR_NOTFOUND)
			beep(self);
		else
			report_error(self, rc);
		return;
	}
	// the box changed under the selection: it stays where it was
	restore_anchors(self);
	own_change_done(self);
}

// the checkbox of the task on the caret's line, from the core's spans (always up to date); -1 if none
static int checkbox_on_caret_line(BerestaEditorView *self) {
	const struct brs_span_t *spans = NULL;
	size_t n					   = 0;
	if (!self->ed || brs_editor_spans(self->ed, &spans, &n) < 0)
		return -1;
	GtkTextIter start, end;
	gtk_text_buffer_get_iter_at_mark(self->buffer, &start, gtk_text_buffer_get_insert(self->buffer));
	gtk_text_iter_set_line_offset(&start, 0);
	end = start;
	if (!gtk_text_iter_forward_line(&end))
		gtk_text_buffer_get_end_iter(self->buffer, &end);
	const size_t a = (size_t)gtk_text_iter_get_offset(&start), b = (size_t)gtk_text_iter_get_offset(&end);
	for (size_t i = 0; i < n; i++)
		if (spans[i].style == BRS_STYLE_TASK && spans[i].start >= a && spans[i].start < b)
			return (int)spans[i].start + 1;
	return -1;
}


/* ==== mouse ==== */

static void launched(GObject *launcher, GAsyncResult *result, gpointer data) {
	gtk_uri_launcher_launch_finish(GTK_URI_LAUNCHER(launcher), result, NULL);
	g_object_unref(launcher);
}

static void on_click_pressed(GtkGestureClick *click, int n_press, double x, double y, BerestaEditorView *self) {
	self->presses = n_press;
	if (!self->ed)
		return;
	// the caret moved by mouse: what is typed next is another step of undo
	brs_editor_break_undo(self->ed);
	self->expect_attach = FALSE;
	if (n_press != 1)
		return;
	BerestaTextView *view = BERESTA_TEXT_VIEW(self->view);
	const int box		  = beresta_text_view_checkbox_at(view, x, y);
	if (box >= 0 && commands_allowed(self)) {
		gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
		gtk_widget_grab_focus(GTK_WIDGET(self->view));
		toggle_task_at(self, box + 1);
		return;
	}
	const GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(click));
	if (!(state & GDK_CONTROL_MASK))
		return;
	char *url = beresta_text_view_link_at(view, x, y);
	if (!url)
		return;
	gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
	GtkUriLauncher *launcher = gtk_uri_launcher_new(url);
	g_free(url);
	GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(self));
	gtk_uri_launcher_launch(launcher, GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL, NULL, launched, NULL);
}


/* ==== paste ==== */

typedef struct {
	BerestaEditorView *self; // a reference
	guint generation;
	gboolean plain;
	int waiting;
	char *text, *html;
} PasteRequest;

static void finish_paste(PasteRequest *req) {
	BerestaEditorView *self = req->self;
	if (req->generation == self->paste_generation && commands_allowed(self)) {
		char *text = beresta_paste_text(req->text, req->html, req->plain);
		if (!text)
			beep(self);
		else {
			if (!req->plain) {
				int s, e;
				selection(self, &s, &e);
				GtkTextIter a, b;
				gtk_text_buffer_get_bounds(self->buffer, &a, &b);
				g_autofree char *note = gtk_text_buffer_get_text(self->buffer, &a, &b, TRUE);
				char *apart			  = beresta_paste_separated_table(text, note, s, e);
				g_free(text);
				text = apart;
			}
			// as typing does: through the buffer, so a part of an attachment link takes the whole
			brs_editor_break_undo(self->ed);
			type_text(self, text);
			if (self->ed)
				brs_editor_break_undo(self->ed);
			g_free(text);
		}
	}
	g_free(req->text);
	g_free(req->html);
	g_object_unref(req->self);
	g_free(req);
}

static void paste_text_read(GObject *clipboard, GAsyncResult *result, gpointer data) {
	PasteRequest *req = data;
	req->text		  = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(clipboard), result, NULL);
	if (!--req->waiting)
		finish_paste(req);
}

static void paste_html_spliced(GObject *out, GAsyncResult *result, gpointer data) {
	PasteRequest *req = data;
	if (g_output_stream_splice_finish(G_OUTPUT_STREAM(out), result, NULL) >= 0) {
		GMemoryOutputStream *mem = G_MEMORY_OUTPUT_STREAM(out);
		req->html				 = beresta_paste_html_utf8(g_memory_output_stream_get_data(mem), g_memory_output_stream_get_data_size(mem));
	}
	g_object_unref(out);
	if (!--req->waiting)
		finish_paste(req);
}

static void paste_html_read(GObject *clipboard, GAsyncResult *result, gpointer data) {
	PasteRequest *req	= data;
	GInputStream *input = gdk_clipboard_read_finish(GDK_CLIPBOARD(clipboard), result, NULL, NULL);
	if (!input) {
		if (!--req->waiting)
			finish_paste(req);
		return;
	}
	GOutputStream *out = g_memory_output_stream_new_resizable();
	g_output_stream_splice_async(out, input, G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE | G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET, G_PRIORITY_DEFAULT,
			NULL, paste_html_spliced, req);
	g_object_unref(input);
}

static gboolean has_text(GdkContentFormats *formats) {
	return gdk_content_formats_contain_gtype(formats, G_TYPE_STRING) || gdk_content_formats_contain_mime_type(formats, "text/plain") ||
		   gdk_content_formats_contain_mime_type(formats, "text/plain;charset=utf-8");
}

static gboolean has_html(GdkContentFormats *formats) { return gdk_content_formats_contain_mime_type(formats, "text/html"); }

static void paste(BerestaEditorView *self, gboolean plain) {
	if (!commands_allowed(self)) {
		beep(self);
		return;
	}
	GdkClipboard *clipboard	   = gtk_widget_get_clipboard(GTK_WIDGET(self->view));
	GdkContentFormats *formats = gdk_clipboard_get_formats(clipboard);
	brs_editor_break_undo(self->ed);
	if (!plain && self->presenter && beresta_attachment_presenter_can_paste(self->presenter, formats)) {
		delete_selection_as_user_edit(self);
		if (!self->pending->len && !self->needs_reload) {
			self->expect_attach = TRUE;
			beresta_attachment_presenter_paste(self->presenter, clipboard, caret(self));
		}
		return;
	}
	const gboolean text = has_text(formats), html = has_html(formats) && (!plain || !text);
	if (!text && !html) {
		beep(self);
		return;
	}
	PasteRequest *req = g_new0(PasteRequest, 1);
	req->self		  = g_object_ref(self);
	req->generation	  = ++self->paste_generation;
	req->plain		  = plain;
	req->waiting	  = text + html;
	if (text)
		gdk_clipboard_read_text_async(clipboard, NULL, paste_text_read, req);
	if (html) {
		static const char *mime[] = {"text/html", NULL};
		gdk_clipboard_read_async(clipboard, mime, G_PRIORITY_DEFAULT, NULL, paste_html_read, req);
	}
}

static void on_paste_clipboard(GtkTextView *view, BerestaEditorView *self) {
	g_signal_stop_emission_by_name(view, "paste-clipboard");
	if (self->ed && gtk_text_view_get_editable(view))
		paste(self, FALSE);
}


/* ==== copy and cut ==== */

// GTK copies only the text it shows; the formatted view gives the Markdown of it
static gboolean copy_markdown(BerestaEditorView *self) {
	g_autofree char *text = self->formatted && self->ed ? beresta_selection_text(self->buffer) : NULL;
	if (!text)
		return FALSE;
	gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(self->view)), text);
	return TRUE;
}

static void on_copy_clipboard(GtkTextView *view, BerestaEditorView *self) {
	if (copy_markdown(self))
		g_signal_stop_emission_by_name(view, "copy-clipboard");
}

static void on_cut_clipboard(GtkTextView *view, BerestaEditorView *self) {
	if (!copy_markdown(self))
		return;
	g_signal_stop_emission_by_name(view, "cut-clipboard");
	if (gtk_text_view_get_editable(view)) {
		delete_selection_as_user_edit(self);
		scroll_to_caret(self);
	}
}


/* ==== the find bar ==== */

static void on_find_closed(BerestaFindBar *find, BerestaEditorView *self) {
	if (self->ed)
		gtk_widget_grab_focus(GTK_WIDGET(self->view));
}

static void on_replace_begin(BerestaFindBar *find, BerestaEditorView *self) {
	if (!self->ed)
		return;
	brs_editor_break_undo(self->ed);
	self->replacing = TRUE;
}

static void on_replace_end(BerestaFindBar *find, BerestaEditorView *self) {
	self->replacing = FALSE;
	if (self->ed)
		brs_editor_break_undo(self->ed);
}


/* ==== the actions of the text ==== */

#define VIEW(data) BERESTA_EDITOR_VIEW(data)
#define ACTION(name) static void name(GSimpleAction *action, GVariant *param, gpointer data)
#define FORMAT_ACTION(name, f)                                                                                                             \
	ACTION(name) { format(VIEW(data), f); }
#define TABLE_ACTION(name, op)                                                                                                             \
	ACTION(name) {                                                                                                                         \
		if (!table_key(VIEW(data), op))                                                                                                    \
			beep(VIEW(data));                                                                                                              \
	}

static void undo_redo(BerestaEditorView *self, gboolean redo) {
	if (!commands_allowed(self)) {
		beep(self);
		return;
	}
	size_t s = 0, e = 0;
	self->in_command++;
	const int rc = redo ? brs_editor_redo(self->ed, &s, &e) : brs_editor_undo(self->ed, &s, &e);
	self->in_command--;
	if (rc == BRS_DONE)
		beep(self);
	command_done(self, rc, s, e);
}

// a note in the trash is read-only: there Ctrl+Z can only mean the deletion
static gboolean undoes_deletion(BerestaEditorView *self) {
	return self->info && self->info->trashed && self->trash_undo && beresta_trash_undo_can_undo(self->trash_undo);
}

ACTION(act_undo) {
	BerestaEditorView *self = VIEW(data);
	if (undoes_deletion(self))
		beresta_trash_undo_undo(self->trash_undo);
	else
		undo_redo(self, FALSE);
}

ACTION(act_redo) { undo_redo(VIEW(data), TRUE); }

// in a table: the cell, then the table, then everything
ACTION(act_select_all) {
	BerestaEditorView *self = VIEW(data);
	if (caret_in_table(self) && table_key(self, BRS_TABLE_SELECT))
		return;
	GtkTextIter s, e;
	gtk_text_buffer_get_bounds(self->buffer, &s, &e);
	gtk_text_buffer_select_range(self->buffer, &e, &s);
}

ACTION(act_paste_plain) { paste(VIEW(data), TRUE); }
ACTION(act_find) { beresta_find_bar_open(VIEW(data)->find, FALSE); }
ACTION(act_find_replace) { beresta_find_bar_open(VIEW(data)->find, TRUE); }

static void find_again(BerestaEditorView *self, gboolean backward) {
	if (beresta_find_bar_find(self->find, backward))
		return;
	if (!*beresta_find_bar_get_text(self->find))
		beresta_find_bar_open(self->find, FALSE);
	else
		beep(self);
}

ACTION(act_find_next) { find_again(VIEW(data), FALSE); }
ACTION(act_find_previous) { find_again(VIEW(data), TRUE); }

ACTION(act_find_selection) {
	if (!beresta_find_bar_use_selection(VIEW(data)->find))
		beep(VIEW(data));
}

ACTION(act_attach_file) {
	BerestaEditorView *self = VIEW(data);
	if (!commands_allowed(self) || !self->presenter || beresta_attachment_presenter_get_inserting(self->presenter)) {
		beep(self);
		return;
	}
	brs_editor_break_undo(self->ed);
	self->expect_attach = TRUE;
	beresta_attachment_presenter_choose_files(self->presenter, caret(self));
}

FORMAT_ACTION(act_format_title, BRS_FORMAT_TITLE)
FORMAT_ACTION(act_format_heading, BRS_FORMAT_HEADING2)
FORMAT_ACTION(act_format_subheading, BRS_FORMAT_HEADING3)
FORMAT_ACTION(act_format_body, BRS_FORMAT_BODY)
FORMAT_ACTION(act_bold, BRS_FORMAT_BOLD)
FORMAT_ACTION(act_italic, BRS_FORMAT_ITALIC)
FORMAT_ACTION(act_strikethrough, BRS_FORMAT_STRIKE)
FORMAT_ACTION(act_checklist, BRS_FORMAT_TASK)
FORMAT_ACTION(act_bulleted_list, BRS_FORMAT_BULLET)
FORMAT_ACTION(act_dashed_list, BRS_FORMAT_DASHED)
FORMAT_ACTION(act_numbered_list, BRS_FORMAT_NUMBERED)
FORMAT_ACTION(act_quote, BRS_FORMAT_QUOTE)

// Notes' Monostyle is a block: lines (or the caret's line) become a code block; a part of a line
// becomes inline code
ACTION(act_format_monostyle) {
	BerestaEditorView *self = VIEW(data);
	int s, e;
	selection(self, &s, &e);
	gboolean inline_code = FALSE;
	if (s != e) {
		GtkTextIter a, b, ls, le;
		gtk_text_buffer_get_iter_at_offset(self->buffer, &a, s);
		gtk_text_buffer_get_iter_at_offset(self->buffer, &b, e);
		ls = a;
		gtk_text_iter_set_line_offset(&ls, 0);
		le = ls;
		if (!gtk_text_iter_ends_line(&le))
			gtk_text_iter_forward_to_line_end(&le);
		g_autofree char *part	= gtk_text_buffer_get_text(self->buffer, &a, &b, TRUE);
		g_autofree char *line	= gtk_text_buffer_get_text(self->buffer, &ls, &le, TRUE);
		const gboolean one_line = !strchr(part, '\n');
		inline_code				= one_line && strcmp(g_strstrip(part), g_strstrip(line)) != 0;
	}
	format(self, inline_code ? BRS_FORMAT_CODE : BRS_FORMAT_CODE_BLOCK);
}

ACTION(act_mark_checked) {
	BerestaEditorView *self = VIEW(data);
	if (!commands_allowed(self)) {
		beep(self);
		return;
	}
	const int pos = checkbox_on_caret_line(self);
	if (pos < 0)
		beep(self);
	else
		toggle_task_at(self, pos);
}

ACTION(act_add_link) { run_command(VIEW(data), cmd_link, 0); }
ACTION(act_insert_divider) { run_command(VIEW(data), cmd_rule, 0); }
ACTION(act_insert_table) { run_command(VIEW(data), cmd_insert_table, 0); }
TABLE_ACTION(act_table_add_row_above, BRS_TABLE_ADD_ROW_ABOVE)
TABLE_ACTION(act_table_add_row_below, BRS_TABLE_ADD_ROW_BELOW)
TABLE_ACTION(act_table_add_column_before, BRS_TABLE_ADD_COLUMN_LEFT)
TABLE_ACTION(act_table_add_column_after, BRS_TABLE_ADD_COLUMN_RIGHT)
TABLE_ACTION(act_table_delete_row, BRS_TABLE_DELETE_ROW)
TABLE_ACTION(act_table_delete_column, BRS_TABLE_DELETE_COLUMN)
TABLE_ACTION(act_table_align, BRS_TABLE_ALIGN)
ACTION(act_indent) { run_command(VIEW(data), cmd_indent, TRUE); }
ACTION(act_outdent) { run_command(VIEW(data), cmd_indent, FALSE); }
ACTION(act_move_item_up) { run_command(VIEW(data), cmd_move_item, FALSE); }
ACTION(act_move_item_down) { run_command(VIEW(data), cmd_move_item, TRUE); }
ACTION(act_focus_list) { g_signal_emit(VIEW(data), signals[SIGNAL_FOCUS_LIST], 0); }

typedef enum {
	WHEN_NOTE,	   // a note is shown
	WHEN_EDITABLE, // commands allowed: editable, not composing
	WHEN_UNDO,
	WHEN_REDO,
	WHEN_PASTE,
	WHEN_ATTACH,
	WHEN_TABLE,
	WHEN_MAIN, // the main window's editor with a note
} When;

static const struct {
	GActionEntry entry;
	When when;
} editor_entries[] = {
		{{"undo", act_undo},									   WHEN_UNDO	  },
		{{"redo", act_redo},									   WHEN_REDO	  },
		{{"select-all", act_select_all},							 WHEN_NOTE	  },
		{{"paste-plain", act_paste_plain},						   WHEN_PASTE	 },
		{{"find", act_find},									   WHEN_NOTE	  },
		{{"find-replace", act_find_replace},						 WHEN_NOTE	  },
		{{"find-next", act_find_next},							   WHEN_NOTE	},
		{{"find-previous", act_find_previous},					   WHEN_NOTE	},
		{{"find-selection", act_find_selection},					 WHEN_NOTE	  },
		{{"attach-file", act_attach_file},						   WHEN_ATTACH  },
		{{"format-title", act_format_title},						 WHEN_EDITABLE},
		{{"format-heading", act_format_heading},					 WHEN_EDITABLE},
		{{"format-subheading", act_format_subheading},			   WHEN_EDITABLE},
		{{"format-body", act_format_body},						   WHEN_EDITABLE},
		{{"format-monostyle", act_format_monostyle},				 WHEN_EDITABLE},
		{{"bold", act_bold},									   WHEN_EDITABLE},
		{{"italic", act_italic},								   WHEN_EDITABLE},
		{{"strikethrough", act_strikethrough},					   WHEN_EDITABLE},
		{{"checklist", act_checklist},							   WHEN_EDITABLE},
		{{"bulleted-list", act_bulleted_list},					   WHEN_EDITABLE},
		{{"dashed-list", act_dashed_list},						   WHEN_EDITABLE},
		{{"numbered-list", act_numbered_list},					   WHEN_EDITABLE},
		{{"quote", act_quote},									 WHEN_EDITABLE},
		{{"mark-checked", act_mark_checked},						 WHEN_EDITABLE},
		{{"add-link", act_add_link},								 WHEN_EDITABLE},
		{{"insert-divider", act_insert_divider},					 WHEN_EDITABLE},
		{{"insert-table", act_insert_table},						 WHEN_EDITABLE},
		{{"table-add-row-above", act_table_add_row_above},		   WHEN_TABLE	 },
		{{"table-add-row-below", act_table_add_row_below},		   WHEN_TABLE	 },
		{{"table-add-column-before", act_table_add_column_before}, WHEN_TABLE	 },
		{{"table-add-column-after", act_table_add_column_after},	 WHEN_TABLE   },
		{{"table-delete-row", act_table_delete_row},				 WHEN_TABLE   },
		{{"table-delete-column", act_table_delete_column},		   WHEN_TABLE	 },
		{{"table-align", act_table_align},						   WHEN_TABLE	 },
		{{"indent", act_indent},								   WHEN_EDITABLE},
		{{"outdent", act_outdent},								   WHEN_EDITABLE},
		{{"move-item-up", act_move_item_up},						 WHEN_EDITABLE},
		{{"move-item-down", act_move_item_down},					 WHEN_EDITABLE},
		{{"focus-list", act_focus_list},							 WHEN_MAIN	  },
};


/* ==== the actions of the note ==== */

static void present_failure(BerestaEditorView *self, const char *heading, const char *body) {
	AdwDialog *alert = adw_alert_dialog_new(heading, body);
	adw_alert_dialog_add_response(ADW_ALERT_DIALOG(alert), "close", C_("Menu", "Close"));
	adw_dialog_present(alert, GTK_WIDGET(self));
}

static void note_failure(BerestaEditorView *self, GError *error) {
	present_failure(self, C_("NoteList", "The note could not be changed."), error ? error->message : NULL);
}

ACTION(act_open_in_window) {
	BerestaEditorView *self = VIEW(data);
	GApplication *app		= g_application_get_default();
	if (self->note && app)
		g_action_group_activate_action(G_ACTION_GROUP(app), "open-note", g_variant_new_string(self->note));
}

ACTION(act_pin) {
	BerestaEditorView *self = VIEW(data);
	g_autoptr(GError) error = NULL;
	if (self->info && !beresta_library_pin_note(self->library, self->note, !self->info->pinned, &error))
		note_failure(self, error);
	refresh_note(self);
}

ACTION(act_trash) {
	BerestaEditorView *self = VIEW(data);
	g_autoptr(GError) error = NULL;
	if (self->info && !beresta_trash_undo_trash(self->trash_undo, (const char *const[]){self->note, NULL}, &error))
		note_failure(self, error);
	refresh_note(self);
}

ACTION(act_restore) {
	BerestaEditorView *self = VIEW(data);
	g_autoptr(GError) error = NULL;
	if (self->info && !beresta_library_restore_note(self->library, self->note, &error))
		note_failure(self, error);
	refresh_note(self);
}

static void on_purge_response(AdwAlertDialog *alert, const char *response, BerestaEditorView *self) {
	const char *id = g_object_get_data(G_OBJECT(alert), "note");
	if (g_strcmp0(response, "delete") || !id)
		return;
	g_autoptr(GError) error = NULL;
	if (!beresta_library_purge_note(self->library, id, &error))
		note_failure(self, error);
}

ACTION(act_purge) {
	BerestaEditorView *self = VIEW(data);
	if (!self->info || !self->info->trashed)
		return;
	const char *title		 = *self->info->title ? self->info->title : C_("Editor", "New Note");
	g_autofree char *heading = g_strdup_printf(C_("NoteList", "Delete “%s” permanently?"), title);
	AdwDialog *alert		 = adw_alert_dialog_new(heading, C_("NoteList", "You can’t undo this action."));
	adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(alert), "cancel", C_("NoteList", "Cancel"), "delete", C_("NoteList", "Delete"), NULL);
	adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(alert), "delete", ADW_RESPONSE_DESTRUCTIVE);
	adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(alert), "cancel");
	adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(alert), "cancel");
	g_object_set_data_full(G_OBJECT(alert), "note", g_strdup(self->note), g_free);
	g_signal_connect_object(alert, "response", G_CALLBACK(on_purge_response), self, 0);
	adw_dialog_present(alert, GTK_WIDGET(self));
}

typedef struct {
	BerestaEditorView *self; // a reference
	char *text;
} Export;

static void export_saved(GObject *dialog, GAsyncResult *result, gpointer data) {
	Export *x				= data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GFile) file	= gtk_file_dialog_save_finish(GTK_FILE_DIALOG(dialog), result, NULL);
	if (file &&
			!g_file_replace_contents(file, x->text, strlen(x->text), NULL, FALSE, G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, &error))
		present_failure(x->self, error->message, NULL);
	g_object_unref(x->self);
	g_free(x->text);
	g_free(x);
}

// the same name as the note list's export gives: no slashes or colons, at most 100 characters
static char *export_name(const char *title) {
	GString *name = g_string_new(NULL);
	glong n		  = 0;
	for (const char *p = title; *p && n < 100; p = g_utf8_next_char(p), n++) {
		const gunichar c = g_utf8_get_char(p);
		if (c == '/' || c == ':')
			g_string_append_c(name, '-');
		else
			g_string_append_unichar(name, c);
	}
	g_string_append(name, ".md");
	return g_string_free(name, FALSE);
}

ACTION(act_export) {
	BerestaEditorView *self = VIEW(data);
	if (!self->note)
		return;
	g_autoptr(GError) error = NULL;
	char *text				= beresta_library_note_text(self->library, self->note, &error);
	if (!text) {
		note_failure(self, error);
		return;
	}
	const char *title	  = self->info && *self->info->title ? self->info->title : C_("Editor", "New Note");
	g_autofree char *name = export_name(title);
	GtkFileDialog *dialog = gtk_file_dialog_new();
	gtk_file_dialog_set_initial_name(dialog, name);
	gtk_file_dialog_set_accept_label(dialog, C_("NoteList", "Export"));
	Export *x	  = g_new0(Export, 1);
	x->self		  = g_object_ref(self);
	x->text		  = text;
	GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(self));
	gtk_file_dialog_save(dialog, GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL, NULL, export_saved, x);
	g_object_unref(dialog);
}

static const GActionEntry note_entries[] = {
		{"open-in-window", act_open_in_window},
		{"export",		   act_export		 },
		{"pin",			act_pin		   },
		{"trash",		  act_trash		   },
		{"restore",		act_restore	   },
		{"purge",		  act_purge		   },
};


/* ==== enabling ==== */

static void enable(GSimpleActionGroup *group, const char *name, gboolean enabled) {
	GAction *a = group ? g_action_map_lookup_action(G_ACTION_MAP(group), name) : NULL;
	if (a)
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), enabled);
}

static void update_actions(BerestaEditorView *self) {
	if (!self->editor_actions)
		return;
	const gboolean note = self->ed != NULL, editable = commands_allowed(self);
	gboolean paste = FALSE, table = FALSE;
	if (editable) {
		GdkContentFormats *formats = gdk_clipboard_get_formats(self->clipboard);
		paste					   = has_text(formats) || has_html(formats);
		table					   = caret_in_table(self);
	}
	const gboolean inserting = self->presenter && beresta_attachment_presenter_get_inserting(self->presenter);
	for (guint i = 0; i < G_N_ELEMENTS(editor_entries); i++) {
		gboolean on = FALSE;
		switch (editor_entries[i].when) {
		case WHEN_NOTE:
			on = note;
			break;
		case WHEN_EDITABLE:
			on = editable;
			break;
		case WHEN_UNDO:
			on = (editable && self->can_undo) || undoes_deletion(self);
			break;
		case WHEN_REDO:
			on = editable && self->can_redo;
			break;
		case WHEN_PASTE:
			on = paste;
			break;
		case WHEN_ATTACH:
			on = editable && self->presenter && !inserting;
			break;
		case WHEN_TABLE:
			on = table;
			break;
		case WHEN_MAIN:
			on = note && !self->in_window;
			break;
		}
		enable(self->editor_actions, editor_entries[i].entry.name, on);
		enable(self->find_actions, editor_entries[i].entry.name, on);
	}
	const BerestaNote *n = self->info;
	enable(self->note_actions, "open-in-window", note && !self->in_window);
	enable(self->note_actions, "export", note);
	enable(self->note_actions, "pin", n && !n->trashed);
	enable(self->note_actions, "trash", n && !n->trashed);
	enable(self->note_actions, "restore", n && n->trashed);
	enable(self->note_actions, "purge", n && n->trashed);
}


/* ==== the header ==== */

static void append(GMenu *menu, const char *label, const char *action) { g_menu_append(menu, label, action); }

static void append_hidden(GMenu *menu, const char *label, const char *action) {
	GMenuItem *item = g_menu_item_new(label, action);
	g_menu_item_set_attribute(item, "hidden-when", "s", "action-disabled");
	g_menu_append_item(menu, item);
	g_object_unref(item);
}

static GMenu *section(GMenu *menu) {
	GMenu *s = g_menu_new();
	g_menu_append_section(menu, NULL, G_MENU_MODEL(s));
	g_object_unref(s);
	return s;
}

// the whole Format menu of macOS (docs/ui.md §7.1), with Table and Font
static GMenuModel *format_menu(void) {
	GMenu *menu = g_menu_new();
	GMenu *s	= section(menu);
	append(s, C_("Menu", "Title"), "editor.format-title");
	append(s, C_("Menu", "Heading"), "editor.format-heading");
	append(s, C_("Menu", "Subheading"), "editor.format-subheading");
	append(s, C_("Menu", "Body"), "editor.format-body");
	append(s, C_("Menu", "Monostyle"), "editor.format-monostyle");
	s = section(menu);
	// Notes' two lists: bulleted is "* ", dashed "- "
	append(s, C_("Menu", "Bulleted List"), "editor.bulleted-list");
	append(s, C_("Menu", "Dashed List"), "editor.dashed-list");
	append(s, C_("Menu", "Numbered List"), "editor.numbered-list");
	append(s, C_("Menu", "Checklist"), "editor.checklist");
	append(s, C_("Menu", "Mark as Checked"), "editor.mark-checked");
	append(s, C_("Menu", "Quote"), "editor.quote");
	s = section(menu);
	append(s, C_("Menu", "Bold"), "editor.bold");
	append(s, C_("Menu", "Italic"), "editor.italic");
	append(s, C_("Menu", "Strikethrough"), "editor.strikethrough");
	s = section(menu);
	append(s, C_("Menu", "Add Link"), "editor.add-link");
	append(s, C_("Menu", "Insert Divider"), "editor.insert-divider");
	GMenu *table = g_menu_new();
	GMenu *t	 = section(table);
	append(t, C_("Menu", "Insert Table"), "editor.insert-table");
	t = section(table);
	append(t, C_("Menu", "Add Row Above"), "editor.table-add-row-above");
	append(t, C_("Menu", "Add Row Below"), "editor.table-add-row-below");
	append(t, C_("Menu", "Add Column Before"), "editor.table-add-column-before");
	append(t, C_("Menu", "Add Column After"), "editor.table-add-column-after");
	t = section(table);
	append(t, C_("Menu", "Delete Row"), "editor.table-delete-row");
	append(t, C_("Menu", "Delete Column"), "editor.table-delete-column");
	t = section(table);
	append(t, C_("Menu", "Align Columns"), "editor.table-align");
	g_menu_append_submenu(s, C_("Menu", "Table"), G_MENU_MODEL(table));
	g_object_unref(table);
	s = section(menu);
	append(s, C_("Menu", "Increase Indent"), "editor.indent");
	append(s, C_("Menu", "Decrease Indent"), "editor.outdent");
	append(s, C_("Menu", "Move Item Up"), "editor.move-item-up");
	append(s, C_("Menu", "Move Item Down"), "editor.move-item-down");
	s			= section(menu);
	GMenu *font = g_menu_new();
	append(font, C_("Menu", "Bigger"), "app.font-bigger");
	append(font, C_("Menu", "Smaller"), "app.font-smaller");
	append(font, C_("Menu", "Default Size"), "app.font-reset");
	g_menu_append_submenu(s, C_("Menu", "Font"), G_MENU_MODEL(font));
	g_object_unref(font);
	return G_MENU_MODEL(menu);
}

static GMenuModel *note_menu(BerestaEditorView *self, gboolean in_window) {
	GMenu *menu		  = g_menu_new();
	self->pin_section = section(menu);
	g_free(self->pin_label);
	self->pin_label = g_strdup(C_("Editor", "Pin Note"));
	append(self->pin_section, self->pin_label, "note.pin");
	if (!in_window)
		append(self->pin_section, C_("NoteList", "Open in New Window"), "note.open-in-window");
	append(self->pin_section, C_("Menu", "Export as Markdown…"), "note.export");
	GMenu *s = section(menu);
	append(s, C_("Menu", "Find…"), "editor.find");
	append(s, C_("Menu", "Find and Replace…"), "editor.find-replace");
	self->view_section = section(menu);
	set_markdown_label(self);
	s = section(menu);
	append_hidden(s, C_("Menu", "Delete Note"), "note.trash");
	append_hidden(s, C_("Menu", "Recover Note"), "note.restore");
	append_hidden(s, C_("Menu", "Delete Permanently"), "note.purge");
	return G_MENU_MODEL(menu);
}

static GtkWidget *header_button(const char *icon, const char *tooltip, const char *action) {
	GtkWidget *b = gtk_button_new_from_icon_name(icon);
	gtk_widget_set_tooltip_text(b, tooltip);
	gtk_actionable_set_action_name(GTK_ACTIONABLE(b), action);
	return b;
}

static void build_header(BerestaEditorView *self, gboolean in_window) {
	GtkWidget *fmt = gtk_menu_button_new();
	gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(fmt), "format-text-rich-symbolic");
	gtk_widget_set_tooltip_text(fmt, C_("Window", "Format"));
	g_autoptr(GMenuModel) fm = format_menu();
	gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(fmt), fm);
	adw_header_bar_pack_start(self->header, fmt);
	adw_header_bar_pack_start(self->header, header_button("checkbox-checked-symbolic", C_("Window", "Checklist"), "editor.checklist"));
	adw_header_bar_pack_start(self->header, header_button("mail-attachment-symbolic", C_("Window", "Attach File"), "editor.attach-file"));
	GtkWidget *more = gtk_menu_button_new();
	gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(more), "view-more-symbolic");
	gtk_widget_set_tooltip_text(more, C_("Menu", "Note"));
	g_autoptr(GMenuModel) nm = note_menu(self, in_window);
	gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(more), nm);
	adw_header_bar_pack_end(self->header, more);
}


/* ==== the object ==== */

static void beresta_editor_view_get_property(GObject *obj, guint id, GValue *value, GParamSpec *pspec) {
	BerestaEditorView *self = BERESTA_EDITOR_VIEW(obj);
	switch (id) {
	case PROP_TITLE:
		g_value_set_string(value, self->title ? self->title : "");
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
	}
}

static void beresta_editor_view_dispose(GObject *obj) {
	BerestaEditorView *self = BERESTA_EDITOR_VIEW(obj);
	if (self->buffer)
		close_editor(self);
	g_clear_pointer(&self->note, g_free);
	if (self->library) {
		for (guint i = 0; i < G_N_ELEMENTS(self->library_handlers); i++)
			g_clear_signal_handler(&self->library_handlers[i], self->library);
	}
	if (self->presenter) {
		for (guint i = 0; i < G_N_ELEMENTS(self->presenter_handlers); i++)
			g_clear_signal_handler(&self->presenter_handlers[i], self->presenter);
	}
	if (self->clipboard)
		g_clear_signal_handler(&self->clipboard_handler, self->clipboard);
	g_clear_object(&self->presenter);
#ifdef BERESTA_HAVE_SPELLING
	g_clear_object(&self->spelling);
#endif
	if (self->style) {
		beresta_text_view_set_style(BERESTA_TEXT_VIEW(self->view), NULL);
		g_clear_pointer(&self->style, beresta_editor_style_free);
	}
	if (self->trash_undo)
		g_signal_handlers_disconnect_by_data(self->trash_undo, self);
	g_clear_object(&self->trash_undo);
	g_clear_object(&self->library);
	G_OBJECT_CLASS(beresta_editor_view_parent_class)->dispose(obj);
}

static void beresta_editor_view_finalize(GObject *obj) {
	BerestaEditorView *self = BERESTA_EDITOR_VIEW(obj);
	g_clear_object(&self->editor_actions);
	g_clear_object(&self->find_actions);
	g_clear_object(&self->note_actions);
	g_array_unref(self->pending);
	g_free(self->title);
	g_free(self->pin_label);
	G_OBJECT_CLASS(beresta_editor_view_parent_class)->finalize(obj);
}

static void beresta_editor_view_class_init(BerestaEditorViewClass *klass) {
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	object_class->dispose	   = beresta_editor_view_dispose;
	object_class->finalize	   = beresta_editor_view_finalize;
	object_class->get_property = beresta_editor_view_get_property;
	props[PROP_TITLE]		   = g_param_spec_string("title", NULL, NULL, "", G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	g_object_class_install_properties(object_class, N_PROPS, props);
	signals[SIGNAL_FOCUS_LIST] =
			g_signal_new("focus-list", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	signals[SIGNAL_NOTE_GONE] = g_signal_new("note-gone", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
	gtk_source_init();
#ifdef BERESTA_HAVE_SPELLING
	spelling_init();
#endif
}

// the search's highlight: GtkSourceView's own scheme, light or dark (the text's look is ours)
static void update_scheme(AdwStyleManager *sm, GParamSpec *pspec, GtkSourceBuffer *buffer) {
	GtkSourceStyleSchemeManager *m = gtk_source_style_scheme_manager_get_default();
	GtkSourceStyleScheme *scheme =
			gtk_source_style_scheme_manager_get_scheme(m, adw_style_manager_get_dark(sm) ? "Adwaita-dark" : "Adwaita");
	gtk_source_buffer_set_style_scheme(buffer, scheme);
}

static void beresta_editor_view_init(BerestaEditorView *self) {
	self->pending = g_array_new(FALSE, TRUE, sizeof(PendingEdit));
	g_array_set_clear_func(self->pending, pending_edit_clear);
	self->attach_caret = -1;
	self->doomed[0]	   = -1;

	// the groups before the children (app/actions.h)
	self->editor_actions = g_simple_action_group_new();
	for (guint i = 0; i < G_N_ELEMENTS(editor_entries); i++)
		g_action_map_add_action_entries(G_ACTION_MAP(self->editor_actions), &editor_entries[i].entry, 1, self);
	gtk_widget_insert_action_group(GTK_WIDGET(self), "editor", G_ACTION_GROUP(self->editor_actions));
	self->note_actions = g_simple_action_group_new();
	g_action_map_add_action_entries(G_ACTION_MAP(self->note_actions), note_entries, G_N_ELEMENTS(note_entries), self);
	beresta_actions_register(GTK_WIDGET(self), "note", G_ACTION_GROUP(self->note_actions));

	// the buffer: GtkSourceView's for its search and spelling, but none of its editing (undo is
	// the core's, brackets and syntax are Markdown's spans)
	GtkSourceBuffer *buffer = gtk_source_buffer_new(NULL);
	gtk_text_buffer_set_enable_undo(GTK_TEXT_BUFFER(buffer), FALSE);
	gtk_source_buffer_set_highlight_matching_brackets(buffer, FALSE);
	gtk_source_buffer_set_highlight_syntax(buffer, FALSE);
	AdwStyleManager *sm = adw_style_manager_get_default();
	update_scheme(sm, NULL, buffer);
	g_signal_connect_object(sm, "notify::dark", G_CALLBACK(update_scheme), buffer, 0);
	self->buffer = GTK_TEXT_BUFFER(buffer);
	self->view	 = GTK_TEXT_VIEW(beresta_text_view_new(self->buffer));
	g_object_unref(buffer);
	beresta_actions_register_lookup(GTK_WIDGET(self->view), "editor", G_ACTION_GROUP(self->editor_actions));
	gtk_text_view_set_wrap_mode(self->view, GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_editable(self->view, FALSE);
	gtk_text_view_set_cursor_visible(self->view, FALSE);
	gtk_text_view_set_left_margin(self->view, BERESTA_EDITOR_MARGIN);
	gtk_text_view_set_right_margin(self->view, BERESTA_EDITOR_MARGIN);
	gtk_text_view_set_top_margin(self->view, BERESTA_EDITOR_MARGIN_TOP);
	gtk_text_view_set_bottom_margin(self->view, BERESTA_EDITOR_MARGIN_TOP);
	gtk_text_view_set_input_hints(self->view, GTK_INPUT_HINT_SPELLCHECK);
	// the spell checker before the styles: it learns the no-spell-check tag only from the tag
	// table's tag-added, so a tag made before it would leave code, tags and addresses checked
#ifdef BERESTA_HAVE_SPELLING
	self->spelling = spelling_text_buffer_adapter_new(buffer, spelling_checker_get_default());
	gtk_text_view_set_extra_menu(self->view, spelling_text_buffer_adapter_get_menu_model(self->spelling));
	gtk_widget_insert_action_group(GTK_WIDGET(self->view), "spelling", G_ACTION_GROUP(self->spelling));
	spelling_text_buffer_adapter_set_enabled(self->spelling, FALSE);
#endif
	self->style = beresta_editor_style_new(self->view, G_CALLBACK(style_changed), self);
	beresta_text_view_set_style(BERESTA_TEXT_VIEW(self->view), self->style);
	gtk_text_view_set_pixels_below_lines(self->view, (int)round(0.15 * beresta_editor_style_font_size(self->style)));

	g_signal_connect(self->buffer, "insert-text", G_CALLBACK(on_insert_text_before), self);
	g_signal_connect_after(self->buffer, "insert-text", G_CALLBACK(on_insert_text), self);
	g_signal_connect(self->buffer, "delete-range", G_CALLBACK(on_delete_range_before), self);
	g_signal_connect_after(self->buffer, "delete-range", G_CALLBACK(on_delete_range), self);
	g_signal_connect(self->buffer, "insert-paintable", G_CALLBACK(on_insert_paintable), self);
	g_signal_connect(self->buffer, "insert-child-anchor", G_CALLBACK(on_insert_child_anchor), self);
	g_signal_connect(self->buffer, "mark-set", G_CALLBACK(on_mark_set), self);
	g_signal_connect(self->buffer, "begin-user-action", G_CALLBACK(on_begin_user_action), self);
	g_signal_connect(self->buffer, "end-user-action", G_CALLBACK(on_end_user_action), self);
	g_signal_connect(self->view, "backspace", G_CALLBACK(on_backspace), self);
	g_signal_connect(self->view, "delete-from-cursor", G_CALLBACK(on_delete_from_cursor), self);
	g_signal_connect_data(self->view, "backspace", G_CALLBACK(on_deleted), self, NULL, G_CONNECT_AFTER | G_CONNECT_SWAPPED);
	g_signal_connect_data(self->view, "delete-from-cursor", G_CALLBACK(on_deleted), self, NULL, G_CONNECT_AFTER | G_CONNECT_SWAPPED);
	g_signal_connect(self->view, "move-cursor", G_CALLBACK(on_move_cursor), self);
	g_signal_connect_after(self->view, "move-cursor", G_CALLBACK(on_moved_cursor), self);
	g_signal_connect(self->view, "extend-selection", G_CALLBACK(on_extend_selection), self);
	g_signal_connect(self->view, "copy-clipboard", G_CALLBACK(on_copy_clipboard), self);
	g_signal_connect(self->view, "cut-clipboard", G_CALLBACK(on_cut_clipboard), self);
	g_signal_connect_after(self->view, "realize", G_CALLBACK(on_realize), self);
	g_signal_connect(self->view, "unrealize", G_CALLBACK(on_unrealize), self);
	g_signal_connect(self->view, "paste-clipboard", G_CALLBACK(on_paste_clipboard), self);
	g_signal_connect(self->view, "preedit-changed", G_CALLBACK(on_preedit_changed), self);

	GtkEventController *keys = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
	g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), self);
	gtk_widget_add_controller(GTK_WIDGET(self->view), keys);
	GtkGesture *click = gtk_gesture_click_new();
	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
	gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
	g_signal_connect(click, "pressed", G_CALLBACK(on_click_pressed), self);
	gtk_widget_add_controller(GTK_WIDGET(self->view), GTK_EVENT_CONTROLLER(click));

	self->clipboard			= gtk_widget_get_clipboard(GTK_WIDGET(self->view));
	self->clipboard_handler = g_signal_connect(self->clipboard, "changed", G_CALLBACK(on_clipboard_changed), self);

	// the column: the header, the find bar, the text (or "N notes selected", or nothing)
	GtkWidget *toolbar = adw_toolbar_view_new();
	self->header	   = ADW_HEADER_BAR(adw_header_bar_new());
	adw_header_bar_set_show_title(self->header, FALSE);
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), GTK_WIDGET(self->header));
	self->find = BERESTA_FIND_BAR(beresta_find_bar_new(self->view));
	// the find keys work in its entry too (Find and Replace from Find); its Ctrl+Z, Ctrl+A stay
	// the entry's
	self->find_actions = g_simple_action_group_new();
	for (guint i = 0; i < G_N_ELEMENTS(editor_entries); i++)
		if (g_str_has_prefix(editor_entries[i].entry.name, "find"))
			g_action_map_add_action_entries(G_ACTION_MAP(self->find_actions), &editor_entries[i].entry, 1, self);
	beresta_actions_register_lookup(GTK_WIDGET(self->find), "editor", G_ACTION_GROUP(self->find_actions));
	g_signal_connect(self->find, "closed", G_CALLBACK(on_find_closed), self);
	g_signal_connect(self->find, "replace-begin", G_CALLBACK(on_replace_begin), self);
	g_signal_connect(self->find, "replace-end", G_CALLBACK(on_replace_end), self);
	adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), GTK_WIDGET(self->find));

	self->stack = GTK_STACK(gtk_stack_new());
	gtk_stack_add_named(self->stack, gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), "empty");
	self->scroll = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new());
	gtk_scrolled_window_set_policy(self->scroll, GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(self->scroll, GTK_WIDGET(self->view));
	gtk_stack_add_named(self->stack, GTK_WIDGET(self->scroll), "text");
	self->count_label = GTK_LABEL(gtk_label_new(""));
	gtk_widget_add_css_class(GTK_WIDGET(self->count_label), "dim-label");
	PangoAttrList *attrs = pango_attr_list_new();
	pango_attr_list_insert(attrs, pango_attr_size_new_absolute(17 * PANGO_SCALE));
	gtk_label_set_attributes(self->count_label, attrs);
	pango_attr_list_unref(attrs);
	gtk_stack_add_named(self->stack, GTK_WIDGET(self->count_label), "count");
	gtk_stack_set_visible_child_name(self->stack, "empty");
	adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), GTK_WIDGET(self->stack));
	adw_bin_set_child(ADW_BIN(self), toolbar);

	if (beresta_editor_style_formatted(self->style))
		set_formatted(self, TRUE);
	g_signal_connect_object(beresta_settings(), "changed::formatted-view", G_CALLBACK(set_markdown_label), self, G_CONNECT_SWAPPED);
}

GtkWidget *beresta_editor_view_new(BerestaLibrary *library, gboolean in_window) {
	BerestaEditorView *self = g_object_new(BERESTA_TYPE_EDITOR_VIEW, NULL);
	self->library			= g_object_ref(library);
	self->in_window			= in_window;
	build_header(self, in_window);
	adw_header_bar_set_show_title(self->header, in_window);
	self->library_handlers[0] = g_signal_connect(library, "changed", G_CALLBACK(on_library_changed), self);
	self->library_handlers[1] = g_signal_connect(library, "remote-changes", G_CALLBACK(on_remote_changes), self);
	self->presenter			  = beresta_attachment_presenter_new(library, self->view);
	// the presenter attached files (one per turn): restyle and show them, like other remote changes
	self->presenter_handlers[0]		 = g_signal_connect(self->presenter, "note-changed", G_CALLBACK(on_remote_changes), self);
	self->presenter_handlers[1]		 = g_signal_connect(self->presenter, "notify::inserting", G_CALLBACK(on_presenter_inserting), self);
	g_autoptr(BerestaTrashUndo) undo = beresta_trash_undo_new(library);
	beresta_editor_view_set_trash_undo(self, undo);
	return GTK_WIDGET(self);
}


/* ==== the public calls ==== */

AdwHeaderBar *beresta_editor_view_get_header(BerestaEditorView *self) { return self->header; }

void beresta_editor_view_set_trash_undo(BerestaEditorView *self, BerestaTrashUndo *undo) {
	if (self->trash_undo)
		g_signal_handlers_disconnect_by_data(self->trash_undo, self);
	g_set_object(&self->trash_undo, undo);
	g_signal_connect_swapped(undo, "changed", G_CALLBACK(update_actions), self);
	update_actions(self);
}

void beresta_editor_view_set_note(BerestaEditorView *self, const char *id) {
	if (self->ed && id && !g_strcmp0(id, self->note)) {
		update_page(self);
		return;
	}
	close_editor(self);
	g_free(self->note);
	self->note = g_strdup(id);
	if (self->note && !open_editor(self)) {
		// purged meanwhile (or the library closed): whoever selected it hears so, on the next
		// turn rather than inside its own selection change
		g_clear_pointer(&self->note, g_free);
		later(self, TRUE);
	}
	if (!self->note)
		set_title(self, "");
	update_page(self);
	update_actions(self);
}

const char *beresta_editor_view_get_note(BerestaEditorView *self) { return self->note; }

void beresta_editor_view_show_selection_count(BerestaEditorView *self, guint n) {
	beresta_editor_view_set_note(self, NULL);
	g_autofree char *text = g_strdup_printf(NPC_("Window", "%lu notes selected", "%lu notes selected", n), (unsigned long)n);
	gtk_label_set_text(self->count_label, text);
	gtk_stack_set_visible_child_name(self->stack, "count");
}

void beresta_editor_view_focus_text(BerestaEditorView *self, BerestaFocus where) {
	if (!self->ed)
		return;
	gtk_widget_grab_focus(GTK_WIDGET(self->view));
	const int len = char_count(self);
	GtkTextIter first;
	gtk_text_buffer_get_start_iter(self->buffer, &first);
	if (where == BERESTA_FOCUS_START) {
		// a new note: empty, or "\n#tag " made in a tag's list, waits for its title on the first line
		if (!len || gtk_text_iter_get_char(&first) == '\n') {
			select_quietly(self, 0, 0);
			save_anchors(self);
			scroll_to_caret(self);
		}
		return;
	}
	// from the list: the end the first time (unless the note waits for its title), then where
	// the user left it
	const gboolean was_entered = self->entered;
	self->entered			   = TRUE;
	int s, e;
	selection(self, &s, &e);
	if (!was_entered && s == e && s == caret_point(self, 0) && len && gtk_text_iter_get_char(&first) != '\n') {
		select_quietly(self, len, len);
		save_anchors(self);
		if (self->formatted)
			settle_selection(self);
	}
	scroll_to_caret(self);
}

const char *beresta_editor_view_get_title(BerestaEditorView *self) { return self->title ? self->title : ""; }

GtkTextView *beresta_editor_view_get_text_view(BerestaEditorView *self) { return self->view; }
