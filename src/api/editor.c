#include <stdlib.h>
#include <string.h>

#include "api/api.h"
#include "md/md.h"
#include "util/common.h"
#include "util/utf8.h"


/* =========================================================
 * the editor of one note
 *
 * The store works in code points; UIKit and AppKit count UTF-16 code units. The editor keeps a
 * mirror of the text as the UI has it, so it can convert the positions of a change against the
 * text before the change (a deletion's length in UTF-16 needs the deleted characters).
 * ========================================================= */

struct brs_editor_t {
	brs_lib_t *lib;
	brs_doc_t *doc;
	enum brs_unit_t unit;
	brs_buf_t text; // the mirror, UTF-8
	size_t cps;		// its length in code points
	bool stale;		// the mirror missed a change (out of memory): take the document's text again
	brs_remote_edit_cb cb;
	void *cb_arg;
	struct brs_span_t *spans; // in the editor's unit, valid while spans_ok
	size_t n_spans, cap_spans;
	bool spans_ok;
	uint32_t *map; // code point -> UTF-16 offset of the mirror, for the spans
	size_t cap_map;
};


/* =========================================================
 * the mirror and units
 * ========================================================= */

static int mirror_reset(brs_editor_t *ed) {
	size_t len;
	const char *text = brs_doc_text(ed->doc, &len);
	brs_buf_reset(&ed->text);
	BRS_TRY(brs_buf_append(&ed->text, text, len));
	ed->cps		 = brs_doc_length(ed->doc);
	ed->stale	 = false;
	ed->spans_ok = false;
	return BRS_OK;
}

static int mirror_sync(brs_editor_t *ed) { return ed->stale ? mirror_reset(ed) : BRS_OK; }

static const char *mirror(const brs_editor_t *ed) { return ed->text.len ? (const char *)ed->text.data : ""; }

// replace del code points at pos with ins
static int mirror_splice(brs_editor_t *ed, size_t pos, size_t del, const char *ins, size_t len) {
	const size_t b0 = brs_utf8_offset(mirror(ed), ed->text.len, pos);
	const size_t b1 = brs_utf8_offset(mirror(ed), ed->text.len, pos + del);
	const size_t n	= ed->text.len - (b1 - b0) + len;
	if (len > b1 - b0)
		BRS_TRY(brs_buf_reserve(&ed->text, len - (b1 - b0)));
	memmove(ed->text.data + b0 + len, ed->text.data + b1, ed->text.len - b1);
	memcpy(ed->text.data + b0, ins, len);
	ed->text.len = n;
	ed->cps		 = ed->cps - del + brs_utf8_count(ins, len);
	return BRS_OK;
}

static int unit_to_cp(const brs_editor_t *ed, size_t pos, size_t *cp) {
	if (ed->unit == BRS_UNIT_CODEPOINT) {
		if (pos > ed->cps)
			return BRS_ERR_RANGE;
		*cp = pos;
		return BRS_OK;
	}
	if (pos > brs_utf16_len(mirror(ed), ed->text.len))
		return BRS_ERR_RANGE;
	*cp = brs_utf16_to_cp(mirror(ed), ed->text.len, pos);
	return BRS_OK;
}

static size_t cp_to_unit(const brs_editor_t *ed, size_t cp) {
	return ed->unit == BRS_UNIT_CODEPOINT ? cp : brs_cp_to_utf16(mirror(ed), ed->text.len, cp);
}

// a change the UI did not make: convert it against the mirror, apply it there, tell the UI
static void report(brs_editor_t *ed, size_t pos, size_t del, const char *ins, size_t len) {
	size_t upos = pos, udel = del;
	if (ed->unit == BRS_UNIT_UTF16) {
		const size_t b0 = brs_utf8_offset(mirror(ed), ed->text.len, pos);
		const size_t b1 = brs_utf8_offset(mirror(ed), ed->text.len, pos + del);
		upos			= brs_utf16_len(mirror(ed), b0);
		udel			= brs_utf16_len(mirror(ed) + b0, b1 - b0);
	}
	if (mirror_splice(ed, pos, del, ins, len) < 0)
		ed->stale = true;
	ed->spans_ok = false;
	if (ed->cb)
		ed->cb(ed->cb_arg, upos, udel, ins, len);
}

static void doc_change(void *arg, const struct brs_text_change_t *ch) {
	report(arg, ch->pos, ch->del, ch->ins ? ch->ins : "", ch->ins_len);
}


/* =========================================================
 * open, read, edit
 * ========================================================= */

int brs_editor_open(brs_lib_t *lib, const char *note, enum brs_unit_t unit, brs_editor_t **out) {
	if (unit != BRS_UNIT_UTF16 && unit != BRS_UNIT_CODEPOINT)
		return BRS_ERR_INVALID;
	brs_id_t nid;
	BRS_TRY(api_note_id_in(note, &nid));
	brs_editor_t *ed = calloc(1, sizeof *ed);
	if (!ed)
		return BRS_ERR_NOMEM;
	ed->lib	 = lib;
	ed->unit = unit;
	brs_buf_init(&ed->text);
	int rc = brs_doc_open(lib->store, &nid, &ed->doc);
	if (rc >= 0)
		rc = mirror_reset(ed);
	if (rc < 0) {
		brs_editor_close(ed);
		return rc;
	}
	brs_doc_set_listener(ed->doc, doc_change, ed);
	*out = ed;
	return BRS_OK;
}

void brs_editor_close(brs_editor_t *ed) {
	if (!ed)
		return;
	if (ed->doc)
		brs_doc_close(ed->doc);
	brs_buf_free(&ed->text);
	free(ed->spans);
	free(ed->map);
	free(ed);
}

void brs_editor_on_remote_edit(brs_editor_t *ed, brs_remote_edit_cb cb, void *arg) {
	ed->cb	   = cb;
	ed->cb_arg = arg;
}

int brs_editor_text(brs_editor_t *ed, const char **text, size_t *len) {
	BRS_TRY(mirror_sync(ed));
	BRS_TRY(brs_buf_cstr(&ed->text));
	*text = (const char *)ed->text.data;
	if (len)
		*len = ed->text.len;
	return BRS_OK;
}

size_t brs_editor_length(brs_editor_t *ed) {
	if (mirror_sync(ed) < 0)
		return brs_doc_length(ed->doc);
	return ed->unit == BRS_UNIT_CODEPOINT ? ed->cps : brs_utf16_len(mirror(ed), ed->text.len);
}

int brs_editor_replace(brs_editor_t *ed, size_t pos, size_t del, const char *ins, size_t ins_len) {
	if (!ins && ins_len)
		return BRS_ERR_INVALID;
	if (pos + del < pos)
		return BRS_ERR_RANGE;
	BRS_TRY(mirror_sync(ed));
	size_t cp, end;
	BRS_TRY(unit_to_cp(ed, pos, &cp));
	BRS_TRY(unit_to_cp(ed, pos + del, &end));
	const int rc = brs_doc_edit(ed->doc, cp, end - cp, ins ? ins : "", ins_len);
	if (rc != BRS_OK)
		return rc == BRS_DONE ? BRS_OK : rc;
	if (mirror_splice(ed, cp, end - cp, ins ? ins : "", ins_len) < 0)
		ed->stale = true;
	ed->spans_ok = false;
	return BRS_OK;
}


/* =========================================================
 * styles
 * ========================================================= */

static enum brs_style_t style_of(unsigned kind) {
	switch (kind) {
	case BRS_MD_HEADING:
		return BRS_STYLE_HEADING;
	case BRS_MD_MARKER:
		return BRS_STYLE_MARKER;
	case BRS_MD_EMPHASIS:
		return BRS_STYLE_EMPHASIS;
	case BRS_MD_STRONG:
		return BRS_STYLE_STRONG;
	case BRS_MD_STRIKE:
		return BRS_STYLE_STRIKE;
	case BRS_MD_CODE:
		return BRS_STYLE_CODE;
	case BRS_MD_CODE_BLOCK:
		return BRS_STYLE_CODE_BLOCK;
	case BRS_MD_LINK:
		return BRS_STYLE_LINK;
	case BRS_MD_URL:
		return BRS_STYLE_URL;
	case BRS_MD_IMAGE:
		return BRS_STYLE_IMAGE;
	case BRS_MD_QUOTE:
		return BRS_STYLE_QUOTE;
	case BRS_MD_LIST_MARKER:
		return BRS_STYLE_LIST_MARKER;
	case BRS_MD_TASK:
		return BRS_STYLE_TASK;
	case BRS_MD_TASK_DONE:
		return BRS_STYLE_TASK_DONE;
	case BRS_MD_TABLE:
		return BRS_STYLE_TABLE;
	case BRS_MD_TABLE_HEADER:
		return BRS_STYLE_TABLE_HEADER;
	case BRS_MD_TABLE_DELIM:
		return BRS_STYLE_TABLE_DELIM;
	case BRS_MD_TABLE_CELL:
		return BRS_STYLE_TABLE_CELL;
	case BRS_MD_THEMATIC_BREAK:
		return BRS_STYLE_RULE;
	case BRS_MD_TAG:
		return BRS_STYLE_TAG;
	case BRS_MD_HTML:
		return BRS_STYLE_HTML;
	default:
		return 0;
	}
}

// code point -> UTF-16 offset for every position of the mirror (cps + 1 entries)
static int build_map(brs_editor_t *ed) {
	if (ed->cap_map < ed->cps + 1) {
		uint32_t *m = realloc(ed->map, (ed->cps + 1) * sizeof *m);
		if (!m)
			return BRS_ERR_NOMEM;
		ed->map		= m;
		ed->cap_map = ed->cps + 1;
	}
	const uint8_t *p = (const uint8_t *)mirror(ed), *end = p + ed->text.len;
	size_t cp = 0, u16 = 0;
	while (p < end && cp < ed->cps) {
		ed->map[cp++] = (uint32_t)u16;
		uint32_t c;
		const size_t n = brs_utf8_decode(p, (size_t)(end - p), &c);
		p += n ? n : 1;
		u16 += c >= 0x10000 ? 2 : 1;
	}
	ed->map[cp] = (uint32_t)u16;
	return BRS_OK;
}

int brs_editor_spans(brs_editor_t *ed, const struct brs_span_t **spans, size_t *n) {
	BRS_TRY(mirror_sync(ed));
	if (!ed->spans_ok) {
		const struct brs_md_span_t *ms;
		size_t count;
		BRS_TRY(brs_doc_spans(ed->doc, &ms, &count));
		if (ed->cap_spans < count) {
			struct brs_span_t *s = realloc(ed->spans, count * sizeof *s);
			if (!s)
				return BRS_ERR_NOMEM;
			ed->spans	  = s;
			ed->cap_spans = count;
		}
		if (ed->unit == BRS_UNIT_UTF16)
			BRS_TRY(build_map(ed));
		size_t k = 0;
		for (size_t i = 0; i < count; i++) {
			const enum brs_style_t style = style_of(ms[i].kind);
			if (!style || ms[i].end > ed->cps || ms[i].start > ms[i].end)
				continue; // a kind this version does not know, or out of step: skip it
			struct brs_span_t *s = &ed->spans[k++];
			s->start			 = ed->unit == BRS_UNIT_UTF16 ? ed->map[ms[i].start] : ms[i].start;
			s->end				 = ed->unit == BRS_UNIT_UTF16 ? ed->map[ms[i].end] : ms[i].end;
			s->style			 = style;
			s->level			 = ms[i].level;
		}
		ed->n_spans	 = k;
		ed->spans_ok = true;
	}
	*spans = ed->spans;
	*n	   = ed->n_spans;
	return BRS_OK;
}


/* =========================================================
 * undo, tasks, attachments, cursors
 * ========================================================= */

static int undo_redo(brs_editor_t *ed, size_t *pos, int (*fn)(brs_doc_t *, size_t *)) {
	BRS_TRY(mirror_sync(ed));
	size_t cp	 = 0;
	const int rc = fn(ed->doc, &cp);
	if (rc != BRS_OK)
		return rc;
	// the changes came through doc_change: the mirror is the new text
	if (pos)
		*pos = cp_to_unit(ed, MIN(cp, ed->cps));
	return BRS_OK;
}

int brs_editor_undo(brs_editor_t *ed, size_t *pos) { return undo_redo(ed, pos, brs_doc_undo); }

int brs_editor_redo(brs_editor_t *ed, size_t *pos) { return undo_redo(ed, pos, brs_doc_redo); }

bool brs_editor_can_undo(brs_editor_t *ed) { return brs_doc_can_undo(ed->doc); }

bool brs_editor_can_redo(brs_editor_t *ed) { return brs_doc_can_redo(ed->doc); }

void brs_editor_break_undo(brs_editor_t *ed) { brs_doc_undo_boundary(ed->doc); }

int brs_editor_toggle_task(brs_editor_t *ed, size_t pos) {
	BRS_TRY(mirror_sync(ed));
	size_t cp;
	BRS_TRY(unit_to_cp(ed, pos, &cp));
	return brs_doc_toggle_task(ed->doc, cp);
}

// [name](blob:<hex>), the name made safe for a link text
static int link_text(brs_buf_t *out, bool image, const char *name, const brs_id_t *id) {
	if (image)
		BRS_TRY(brs_buf_put_u8(out, '!'));
	BRS_TRY(brs_buf_put_u8(out, '['));
	if (!*name)
		name = "file";
	for (const char *p = name; *p; p++) {
		if (*p == '\\' || *p == '[' || *p == ']')
			BRS_TRY(brs_buf_put_u8(out, '\\'));
		BRS_TRY(brs_buf_put_u8(out, *p == '\n' || *p == '\r' || *p == '\t' ? ' ' : (uint8_t)*p));
	}
	char hex[BRS_ID_HEX_LEN + 1];
	brs_id_hex(id, hex);
	return brs_buf_printf(out, "](blob:%s)", hex);
}

int brs_editor_attach(brs_editor_t *ed, size_t pos, const char *file, const char *name, const char *mime, const void *thumb,
		size_t thumb_len, uint32_t width, uint32_t height) {
	if (!file || !name || !mime || (!thumb && thumb_len))
		return BRS_ERR_INVALID;
	BRS_TRY(mirror_sync(ed));
	size_t cp;
	BRS_TRY(unit_to_cp(ed, pos, &cp));
	brs_store_t *s = ed->lib->store;
	brs_id_t thumb_id, id;
	if (thumb_len) {
		static const uint8_t png[] = {0x89, 'P', 'N', 'G'};
		const bool is_png		   = thumb_len >= sizeof png && !memcmp(thumb, png, sizeof png);
		BRS_TRY(brs_store_blob_add_mem(s, thumb, thumb_len, is_png ? "image/png" : "image/jpeg", name, NULL, 0, 0, &thumb_id));
	}
	BRS_TRY(brs_store_blob_add(s, file, mime, name, thumb_len ? &thumb_id : NULL, width, height, &id));
	brs_buf_t link = BRS_BUF_INIT;
	int rc		   = link_text(&link, !strncmp(mime, "image/", 6), name, &id);
	if (rc >= 0)
		rc = brs_doc_edit(ed->doc, cp, 0, (const char *)link.data, link.len);
	// the UI did not type the link: it learns about it like about a remote change
	if (rc == BRS_OK)
		report(ed, cp, 0, (const char *)link.data, link.len);
	brs_buf_free(&link);
	return rc < 0 ? rc : BRS_OK;
}

int brs_editor_cursor_save(brs_editor_t *ed, size_t pos, brs_cursor_t *cursor) {
	BRS_TRY(mirror_sync(ed));
	size_t cp;
	BRS_TRY(unit_to_cp(ed, pos, &cp));
	struct brs_text_anchor_t a;
	// stays after the character before it: text another device inserts right there goes after
	// the caret, not under it
	BRS_TRY(brs_doc_anchor(ed->doc, cp, -1, &a));
	cursor->opaque[0] = a.id.device;
	cursor->opaque[1] = a.id.seq;
	cursor->opaque[2] = (uint64_t)(int64_t)a.assoc;
	return BRS_OK;
}

int brs_editor_cursor_pos(brs_editor_t *ed, const brs_cursor_t *cursor, size_t *pos) {
	BRS_TRY(mirror_sync(ed));
	const struct brs_text_anchor_t a = {
			.id	   = {.device = cursor->opaque[0], .seq = cursor->opaque[1]},
			.assoc = (int8_t)(int64_t)cursor->opaque[2],
	};
	size_t cp;
	BRS_TRY(brs_doc_anchor_pos(ed->doc, &a, &cp));
	*pos = cp_to_unit(ed, MIN(cp, ed->cps));
	return BRS_OK;
}
