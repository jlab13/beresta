#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api/api.h"
#include "blob/blob.h"
#include "md/edit.h"
#include "md/md.h"
#include "util/common.h"
#include "util/utf8.h"


/* =========================================================
 * the editors of the notes
 *
 * The store works in code points; UIKit and AppKit count UTF-16 code units. Each editor keeps a
 * mirror of the text as its UI has it, so it can convert the positions of a change against the
 * text before the change (a deletion's length in UTF-16 needs the deleted characters).
 *
 * The editors of one note (two windows) share one store document: an edit made through one
 * reaches the others like a remote one, each in its own unit. Undo is the document's.
 *
 * Outside a remote-edit callback every mirror equals the document's text, except a stale one
 * (it missed a change: out of memory, or a failed edit the UI had made already): settle() gives
 * its UI the whole text in one delta and takes the document's text again.
 * ========================================================= */

typedef void (*undo_state_cb)(void *arg, bool can_undo, bool can_redo);

struct api_doc_t {
	brs_lib_t *lib;
	struct api_doc_t *next;
	brs_id_t note;
	brs_doc_t *doc;
	brs_editor_t *editors;
	// the store's deltas are not for the mirrors: an edit through an editor is under way, and
	// the editor tells the others itself (or puts its UI's text back if the edit fails)
	bool quiet;
	bool can_undo, can_redo; // as the editors were last told
	// a parse of a mirror that is not the document's text (md_of()), made again when the text
	// differs: its length and hash
	brs_md_t *md;
	size_t md_len;
	uint64_t md_hash;
};

struct brs_editor_t {
	struct api_doc_t *doc; // NULL once the library is closed (detached)
	brs_editor_t *next;	   // the other editors of the note
	enum brs_unit_t unit;
	brs_buf_t text; // the mirror, UTF-8 (never NULL data)
	size_t cps;		// its length in code points
	size_t u16;		// and in UTF-16 code units
	bool stale;		// the mirror missed a change: its UI has ui_len units, settle() fixes it
	size_t ui_len;
	brs_remote_edit_cb cb;
	void *cb_arg;
	undo_state_cb undo_cb;
	void *undo_arg;
	// what an undo or redo of this editor changed, in its unit
	bool tracking, touched;
	size_t r_start, r_end;
	struct brs_span_t *spans; // in the editor's unit, valid while spans_ok
	size_t n_spans, cap_spans;
	bool spans_ok;
	uint32_t *map; // code point -> UTF-16 offset of the mirror, for the spans
	size_t cap_map;
	struct brs_attachment_ref_t *refs; // in the editor's unit, valid while refs_ok
	char (*ref_ids)[BRS_ID_LEN + 1];   // their ids
	size_t n_refs, cap_refs;
	bool refs_ok;
	struct brs_concealed_t *hidden; // the formatted view's, in the editor's unit, valid while hidden_ok
	size_t n_hidden, cap_hidden;
	bool hidden_ok;
};


/* =========================================================
 * the mirror and units
 * ========================================================= */

static const char *mirror(const brs_editor_t *ed) { return (const char *)ed->text.data; }

static size_t units_of(const brs_editor_t *ed, const char *s, size_t len) {
	return ed->unit == BRS_UNIT_UTF16 ? brs_utf16_len(s, len) : brs_utf8_count(s, len);
}

// the length of the UI's text
static size_t ui_length(const brs_editor_t *ed) {
	if (ed->stale)
		return ed->ui_len;
	return ed->unit == BRS_UNIT_UTF16 ? ed->u16 : ed->cps;
}

// the mirror becomes the document's text (on failure it stays stale)
static int mirror_reset(brs_editor_t *ed) {
	size_t len;
	const char *text = brs_doc_text(ed->doc->doc, &len);
	ed->spans_ok	 = false;
	ed->refs_ok		 = false;
	ed->hidden_ok	 = false;
	if (!text)
		return BRS_ERR_NOMEM;
	brs_buf_reset(&ed->text);
	BRS_TRY(brs_buf_append(&ed->text, text, len));
	BRS_TRY(brs_buf_cstr(&ed->text));
	ed->cps	  = brs_utf8_count(text, len);
	ed->u16	  = brs_utf16_len(text, len);
	ed->stale = false;
	return BRS_OK;
}

// replace del code points at pos with ins; pos + del <= cps. Nothing changes on failure
static int mirror_splice(brs_editor_t *ed, size_t pos, size_t del, const char *ins, size_t len) {
	const char *m	   = mirror(ed);
	const size_t b0	   = brs_utf8_offset(m, ed->text.len, pos);
	const size_t b1	   = brs_utf8_offset(m, ed->text.len, pos + del);
	const size_t gone  = brs_utf16_len(m + b0, b1 - b0);
	const size_t added = len > b1 - b0 ? len - (b1 - b0) : 0;
	// one more for the NUL of brs_editor_text()
	BRS_TRY(brs_buf_reserve(&ed->text, added + 1));
	memmove(ed->text.data + b0 + len, ed->text.data + b1, ed->text.len - b1);
	if (len)
		memcpy(ed->text.data + b0, ins, len);
	ed->text.len				= ed->text.len - (b1 - b0) + len;
	ed->text.data[ed->text.len] = 0;
	ed->cps						= ed->cps - del + brs_utf8_count(ins, len);
	ed->u16						= ed->u16 - gone + brs_utf16_len(ins, len);
	ed->spans_ok				= false;
	ed->refs_ok					= false;
	ed->hidden_ok				= false;
	return BRS_OK;
}

// a position in the editor's unit as a code point: BRS_ERR_RANGE past the end or between the
// two halves of a surrogate pair (half a character, which the core cannot hold)
static int unit_to_cp(const brs_editor_t *ed, size_t pos, size_t *cp) {
	if (pos > ui_length(ed))
		return BRS_ERR_RANGE;
	if (ed->unit == BRS_UNIT_CODEPOINT) {
		*cp = pos;
		return BRS_OK;
	}
	const uint8_t *p = (const uint8_t *)mirror(ed), *end = p + ed->text.len;
	size_t u = 0, c = 0;
	while (u < pos && p < end) {
		uint32_t v;
		const size_t n = brs_utf8_decode(p, (size_t)(end - p), &v);
		p += n ? n : 1;
		u += n && v >= 0x10000 ? 2 : 1;
		c++;
	}
	if (u != pos)
		return BRS_ERR_RANGE;
	*cp = c;
	return BRS_OK;
}

static size_t cp_to_unit(const brs_editor_t *ed, size_t cp) {
	cp = MIN(cp, ed->cps);
	return ed->unit == BRS_UNIT_CODEPOINT ? cp : brs_cp_to_utf16(mirror(ed), ed->text.len, cp);
}

// p after the change "del units at pos replaced by ins units"; inside the deleted part it goes
// to the start (or the end) of the insert
static size_t map_through(size_t p, size_t pos, size_t del, size_t ins, bool to_end) {
	if (p <= pos)
		return p;
	if (p >= pos + del)
		return p - del + ins;
	return to_end ? pos + ins : pos;
}

static void deliver(brs_editor_t *ed, size_t pos, size_t del, const char *ins, size_t len) {
	if (!ed->cb)
		return;
	brs_lib_t *lib = ed->doc->lib;
	lib->delivering++;
	ed->cb(ed->cb_arg, pos, del, ins, len);
	lib->delivering--;
}

// a change the UI did not make, in code points of the mirror: convert it against the mirror,
// apply it there, tell the UI
static void report(brs_editor_t *ed, size_t pos, size_t del, const char *ins, size_t len) {
	if (ed->stale)
		return; // settle() gives the UI the whole text
	// a delta that does not fit (the store reloaded after a failure) replaces what is there
	pos			= MIN(pos, ed->cps);
	del			= MIN(del, ed->cps - pos);
	size_t upos = pos, udel = del;
	if (ed->unit == BRS_UNIT_UTF16) {
		const size_t b0 = brs_utf8_offset(mirror(ed), ed->text.len, pos);
		const size_t b1 = brs_utf8_offset(mirror(ed), ed->text.len, pos + del);
		upos			= brs_utf16_len(mirror(ed), b0);
		udel			= brs_utf16_len(mirror(ed) + b0, b1 - b0);
	}
	const size_t uins = units_of(ed, ins, len);
	if (mirror_splice(ed, pos, del, ins, len) < 0) {
		ed->ui_len = ui_length(ed);
		ed->stale  = true;
		return;
	}
	if (ed->tracking) {
		if (ed->touched) {
			ed->r_start = MIN(map_through(ed->r_start, upos, udel, uins, false), upos);
			ed->r_end	= MAX(map_through(ed->r_end, upos, udel, uins, true), upos + uins);
		} else {
			ed->r_start = upos;
			ed->r_end	= upos + uins;
			ed->touched = true;
		}
	}
	deliver(ed, upos, udel, ins, len);
}

// a stale mirror (or one out of step with the document) takes the document's text, and the UI
// gets it as one delta over its whole text
static void settle(brs_editor_t *ed, bool verify) {
	if (!ed->stale) {
		size_t len;
		const char *text = verify ? brs_doc_text(ed->doc->doc, &len) : NULL;
		const bool same	 = verify ? text && len == ed->text.len && !memcmp(text, mirror(ed), len) : ed->cps == brs_doc_length(ed->doc->doc);
		if (same)
			return;
		ed->ui_len = ui_length(ed);
		ed->stale  = true;
	}
	const size_t ui_len = ed->ui_len;
	if (mirror_reset(ed) < 0) {
		// out of memory: hand the document's text over directly and stay stale
		size_t len;
		const char *text = brs_doc_text(ed->doc->doc, &len);
		if (text) {
			ed->ui_len = units_of(ed, text, len);
			deliver(ed, 0, ui_len, text, len);
		}
		return;
	}
	deliver(ed, 0, ui_len, mirror(ed), ed->text.len);
}

// the UI made an edit the core does not have: it gets the core's text back over its ui_len units
static void put_back(brs_editor_t *ed, size_t ui_len) {
	ed->ui_len = ui_len;
	ed->stale  = true;
	settle(ed, false);
}

static void undo_state(struct api_doc_t *doc) {
	const bool u = brs_doc_can_undo(doc->doc), r = brs_doc_can_redo(doc->doc);
	if (u == doc->can_undo && r == doc->can_redo)
		return;
	doc->can_undo = u;
	doc->can_redo = r;
	for (brs_editor_t *ed = doc->editors; ed; ed = ed->next)
		if (ed->undo_cb)
			ed->undo_cb(ed->undo_arg, u, r);
}

// after anything that changed the note
static void doc_settle(struct api_doc_t *doc, bool verify) {
	for (brs_editor_t *ed = doc->editors; ed; ed = ed->next)
		settle(ed, verify);
	undo_state(doc);
}

void api_docs_settle(brs_lib_t *lib) {
	for (struct api_doc_t *doc = lib->docs; doc; doc = doc->next)
		doc_settle(doc, false);
}

// the store's deltas: remote changes, undo, redo, toggle_task
static void doc_change(void *arg, const struct brs_text_change_t *ch) {
	struct api_doc_t *doc = arg;
	if (doc->quiet)
		return;
	for (brs_editor_t *ed = doc->editors; ed; ed = ed->next)
		report(ed, ch->pos, ch->del, ch->ins ? ch->ins : "", ch->ins_len);
}

// an editor that may be used now: attached, not from inside a remote-edit callback, in step
static int ready(brs_editor_t *ed) {
	if (!ed->doc || ed->doc->lib->delivering)
		return BRS_ERR_STATE;
	settle(ed, false);
	return ed->stale ? BRS_ERR_NOMEM : BRS_OK;
}


/* =========================================================
 * open and close
 * ========================================================= */

static struct api_doc_t *doc_find(brs_lib_t *lib, const brs_id_t *note) {
	for (struct api_doc_t *doc = lib->docs; doc; doc = doc->next)
		if (brs_id_eq(&doc->note, note))
			return doc;
	return NULL;
}

static void doc_free(struct api_doc_t *doc) {
	for (struct api_doc_t **p = &doc->lib->docs; *p; p = &(*p)->next)
		if (*p == doc) {
			*p = doc->next;
			break;
		}
	brs_doc_close(doc->doc);
	brs_md_free(doc->md);
	free(doc);
}

static int doc_get(brs_lib_t *lib, const brs_id_t *note, struct api_doc_t **out) {
	struct api_doc_t *doc = doc_find(lib, note);
	if (doc) {
		*out = doc;
		return BRS_OK;
	}
	doc = calloc(1, sizeof *doc);
	if (!doc)
		return BRS_ERR_NOMEM;
	const int rc = brs_doc_open(lib->store, note, &doc->doc);
	if (rc < 0) {
		free(doc);
		return rc;
	}
	doc->lib	  = lib;
	doc->note	  = *note;
	doc->can_undo = brs_doc_can_undo(doc->doc);
	doc->can_redo = brs_doc_can_redo(doc->doc);
	brs_doc_set_listener(doc->doc, doc_change, doc);
	doc->next = lib->docs;
	lib->docs = doc;
	*out	  = doc;
	return BRS_OK;
}

int brs_editor_open(brs_lib_t *lib, const char *note, enum brs_unit_t unit, brs_editor_t **out) {
	if (!out || (unit != BRS_UNIT_UTF16 && unit != BRS_UNIT_CODEPOINT))
		return BRS_ERR_INVALID;
	*out = NULL;
	if (lib->delivering)
		return BRS_ERR_STATE;
	brs_id_t nid;
	BRS_TRY(api_note_id_in(note, &nid));
	brs_editor_t *ed = calloc(1, sizeof *ed);
	if (!ed)
		return BRS_ERR_NOMEM;
	ed->unit = unit;
	brs_buf_init(&ed->text);
	struct api_doc_t *doc;
	int rc = brs_buf_reserve(&ed->text, 1);
	if (rc >= 0)
		rc = doc_get(lib, &nid, &doc);
	if (rc >= 0) {
		ed->doc = doc;
		rc		= mirror_reset(ed);
		if (rc < 0 && !doc->editors)
			doc_free(doc);
	}
	if (rc < 0) {
		ed->doc = NULL;
		brs_editor_close(ed);
		return rc;
	}
	ed->next	 = doc->editors;
	doc->editors = ed;
	*out		 = ed;
	return BRS_OK;
}

void brs_editor_close(brs_editor_t *ed) {
	if (!ed)
		return;
	struct api_doc_t *doc = ed->doc;
	if (doc) {
		for (brs_editor_t **p = &doc->editors; *p; p = &(*p)->next)
			if (*p == ed) {
				*p = ed->next;
				break;
			}
		if (!doc->editors)
			doc_free(doc);
	}
	brs_buf_free(&ed->text);
	free(ed->spans);
	free(ed->map);
	free(ed->refs);
	free(ed->ref_ids);
	free(ed->hidden);
	free(ed);
}

void api_docs_close(brs_lib_t *lib) {
	while (lib->docs) {
		struct api_doc_t *doc = lib->docs;
		for (brs_editor_t *ed = doc->editors, *next; ed; ed = next) {
			next	 = ed->next;
			ed->doc	 = NULL;
			ed->next = NULL;
		}
		doc->editors = NULL;
		doc_free(doc);
	}
}

void brs_editor_on_remote_edit(brs_editor_t *ed, brs_remote_edit_cb cb, void *arg) {
	ed->cb	   = cb;
	ed->cb_arg = arg;
}

void brs_editor_on_undo_state(brs_editor_t *ed, void (*cb)(void *arg, bool can_undo, bool can_redo), void *arg) {
	ed->undo_cb	 = cb;
	ed->undo_arg = arg;
}

int brs_editor_text(brs_editor_t *ed, const char **text, size_t *len) {
	if (!text || !ed->doc)
		return BRS_ERR_STATE;
	// from a remote-edit callback: the mirror is the UI's text after the delta, as it should be
	if (!ed->doc->lib->delivering)
		BRS_TRY(ready(ed));
	*text = mirror(ed);
	if (len)
		*len = ed->text.len;
	return BRS_OK;
}

size_t brs_editor_length(brs_editor_t *ed) { return ed->doc ? ui_length(ed) : 0; }


/* =========================================================
 * edits of the user
 * ========================================================= */

int brs_editor_replace(brs_editor_t *ed, size_t pos, size_t del, const char *ins, size_t ins_len) {
	BRS_TRY(ready(ed));
	if (!ins && ins_len)
		return BRS_ERR_INVALID;
	if (!ins)
		ins = "";
	if (!brs_utf8_valid(ins, ins_len))
		return BRS_ERR_INVALID;
	const size_t len = ui_length(ed);
	if (pos > len || del > len - pos)
		return BRS_ERR_RANGE;
	// from here on the UI's text is known: it has the edit already
	const size_t ui_len = len - del + units_of(ed, ins, ins_len);
	size_t cp, end;
	if (unit_to_cp(ed, pos, &cp) < 0 || unit_to_cp(ed, pos + del, &end) < 0) {
		put_back(ed, ui_len);
		return BRS_ERR_RANGE;
	}
	if (end == cp && !ins_len)
		return BRS_OK;
	if (mirror_splice(ed, cp, end - cp, ins, ins_len) < 0) {
		put_back(ed, ui_len);
		return BRS_ERR_NOMEM;
	}
	struct api_doc_t *doc = ed->doc;
	doc->quiet			  = true;
	const int rc		  = brs_doc_edit(doc->doc, cp, end - cp, ins, ins_len);
	doc->quiet			  = false;
	if (rc < 0)
		put_back(ed, ui_len);
	else
		for (brs_editor_t *o = doc->editors; o; o = o->next)
			if (o != ed)
				report(o, cp, end - cp, ins, ins_len);
	doc_settle(doc, rc < 0);
	return rc < 0 ? rc : BRS_OK;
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
	if (ed->cps >= SIZE_MAX / sizeof *ed->map)
		return BRS_ERR_NOMEM;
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
		u16 += n && c >= 0x10000 ? 2 : 1;
	}
	while (cp <= ed->cps)
		ed->map[cp++] = (uint32_t)u16;
	return BRS_OK;
}

static uint64_t fnv1a(const char *s, size_t len) {
	uint64_t h = 14695981039346656037ull;
	for (size_t i = 0; i < len; i++)
		h = (h ^ (uint8_t)s[i]) * 1099511628211ull;
	return h;
}

// the parse of the mirror's text: the document's own while the mirror is its text (it is, outside
// a remote-edit callback and a stale mirror), so a note is parsed once for its spans and for the
// rest; else one of the mirror, made again when the text differs
static int md_of(brs_editor_t *ed, const brs_md_t **out) {
	struct api_doc_t *doc = ed->doc;
	size_t len			  = 0;
	const char *text	  = ed->stale ? NULL : brs_doc_text(doc->doc, &len);
	if (text && len == ed->text.len && !memcmp(text, mirror(ed), len))
		return brs_doc_md(doc->doc, out);
	const uint64_t hash = fnv1a(mirror(ed), ed->text.len);
	if (!doc->md || doc->md_len != ed->text.len || doc->md_hash != hash) {
		if (!doc->md && !(doc->md = brs_md_new()))
			return BRS_ERR_NOMEM;
		doc->md_len = SIZE_MAX; // until it parsed
		BRS_TRY(brs_md_parse(doc->md, mirror(ed), ed->text.len));
		doc->md_len	 = ed->text.len;
		doc->md_hash = hash;
	}
	*out = doc->md;
	return BRS_OK;
}

int brs_editor_attachments(brs_editor_t *ed, const struct brs_attachment_ref_t **refs, size_t *n) {
	BRS_TRY(ready(ed));
	if (!ed->refs_ok) {
		const brs_md_t *md;
		BRS_TRY(md_of(ed, &md));
		size_t count;
		const struct brs_md_blob_ref_t *mr = brs_md_blob_refs(md, &count);
		if (ed->cap_refs < count) {
			struct brs_attachment_ref_t *r = realloc(ed->refs, count * sizeof *r);
			if (r)
				ed->refs = r;
			char (*ids)[BRS_ID_LEN + 1] = r ? realloc(ed->ref_ids, count * sizeof *ids) : NULL;
			if (!ids)
				return BRS_ERR_NOMEM;
			ed->ref_ids	 = ids;
			ed->cap_refs = count;
		}
		if (ed->unit == BRS_UNIT_UTF16)
			BRS_TRY(build_map(ed));
		size_t k = 0;
		for (size_t i = 0; i < count; i++) {
			if (mr[i].end > ed->cps || mr[i].start > mr[i].end)
				continue;
			struct brs_attachment_ref_t *r = &ed->refs[k];
			memcpy(ed->ref_ids[k], mr[i].id, BRS_ID_LEN + 1);
			r->id	 = ed->ref_ids[k++];
			r->start = ed->unit == BRS_UNIT_UTF16 ? ed->map[mr[i].start] : mr[i].start;
			r->end	 = ed->unit == BRS_UNIT_UTF16 ? ed->map[mr[i].end] : mr[i].end;
			r->image = mr[i].image;
		}
		ed->n_refs	= k;
		ed->refs_ok = true;
	}
	*refs = ed->refs;
	*n	  = ed->n_refs;
	return BRS_OK;
}

int brs_editor_spans(brs_editor_t *ed, const struct brs_span_t **spans, size_t *n) {
	BRS_TRY(ready(ed));
	if (!ed->spans_ok) {
		const struct brs_md_span_t *ms;
		size_t count;
		BRS_TRY(brs_doc_spans(ed->doc->doc, &ms, &count));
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
 * the formatted view (docs/ui.md §5.1)
 * ========================================================= */

int brs_editor_concealed(brs_editor_t *ed, const struct brs_concealed_t **ranges, size_t *n) {
	BRS_TRY(ready(ed));
	if (!ed->hidden_ok) {
		const brs_md_t *md;
		BRS_TRY(md_of(ed, &md));
		size_t count;
		const struct brs_md_conceal_t *mc = brs_md_conceal(md, &count);
		if (ed->cap_hidden < count) {
			struct brs_concealed_t *h = realloc(ed->hidden, count * sizeof *h);
			if (!h)
				return BRS_ERR_NOMEM;
			ed->hidden	   = h;
			ed->cap_hidden = count;
		}
		if (ed->unit == BRS_UNIT_UTF16)
			BRS_TRY(build_map(ed));
		size_t k = 0;
		for (size_t i = 0; i < count; i++) {
			if (mc[i].end > ed->cps || mc[i].kind < BRS_CONCEAL_HIDE || mc[i].kind > BRS_CONCEAL_LINE)
				continue;
			struct brs_concealed_t *h = &ed->hidden[k++];
			h->start				  = ed->unit == BRS_UNIT_UTF16 ? ed->map[mc[i].start] : mc[i].start;
			h->end					  = ed->unit == BRS_UNIT_UTF16 ? ed->map[mc[i].end] : mc[i].end;
			h->kind					  = (enum brs_conceal_t)mc[i].kind;
		}
		ed->n_hidden  = k;
		ed->hidden_ok = true;
	}
	*ranges = ed->hidden;
	*n		= ed->n_hidden;
	return BRS_OK;
}

_Static_assert((int)BRS_CONCEAL_HIDE == (int)BRS_MD_HIDE && (int)BRS_CONCEAL_BULLET == (int)BRS_MD_BULLET &&
					   (int)BRS_CONCEAL_DASH == (int)BRS_MD_DASH && (int)BRS_CONCEAL_BOX == (int)BRS_MD_BOX &&
					   (int)BRS_CONCEAL_LINE == (int)BRS_MD_LINE,
		"brs_conceal_t and brs_md_conceal_kind_t differ");

int brs_editor_insert_point(brs_editor_t *ed, size_t pos, size_t *out) {
	BRS_TRY(ready(ed));
	size_t cp;
	BRS_TRY(unit_to_cp(ed, pos, &cp));
	const brs_md_t *md;
	BRS_TRY(md_of(ed, &md));
	*out = cp_to_unit(ed, brs_md_insert_point(md, (uint32_t)cp));
	return BRS_OK;
}

// an edit worked out for what the user did (typed, deleted): part of the typing's undo group,
// and every editor of the note hears of it, this one too
static int user_edit(brs_editor_t *ed, const struct brs_md_edit_t *e, const brs_buf_t *ins, size_t *caret) {
	if ((size_t)e->pos + e->del > ed->cps)
		return BRS_ERR_CORRUPT; // not an edit of this text
	struct api_doc_t *doc = ed->doc;
	const char *text	  = ins->len ? (const char *)ins->data : "";
	doc->quiet			  = true;
	const int rc		  = brs_doc_edit(doc->doc, e->pos, e->del, text, ins->len);
	doc->quiet			  = false;
	if (rc >= 0)
		for (brs_editor_t *o = doc->editors; o; o = o->next)
			report(o, e->pos, e->del, text, ins->len);
	doc_settle(doc, rc < 0);
	if (rc < 0)
		return rc;
	if (caret)
		*caret = cp_to_unit(ed, e->sel_start);
	return BRS_OK;
}

int brs_editor_type(brs_editor_t *ed, size_t start, size_t end, const char *ins, size_t ins_len, size_t *caret) {
	BRS_TRY(ready(ed));
	if (!ins && ins_len)
		return BRS_ERR_INVALID;
	if (!ins)
		ins = "";
	if (!brs_utf8_valid(ins, ins_len))
		return BRS_ERR_INVALID;
	size_t s, e;
	if (start > end)
		return BRS_ERR_RANGE;
	BRS_TRY(unit_to_cp(ed, start, &s));
	BRS_TRY(unit_to_cp(ed, end, &e));
	const brs_md_t *md;
	BRS_TRY(md_of(ed, &md));
	struct brs_md_edit_t edit;
	brs_buf_t out = BRS_BUF_INIT;
	int rc		  = brs_md_type(md, (uint32_t)s, (uint32_t)e, ins, ins_len, &edit, &out);
	if (rc == BRS_OK)
		rc = user_edit(ed, &edit, &out, caret);
	else if (rc == BRS_DONE && caret)
		*caret = start;
	brs_buf_free(&out);
	return rc;
}

int brs_editor_backspace(brs_editor_t *ed, size_t caret, size_t *out) {
	BRS_TRY(ready(ed));
	size_t c;
	BRS_TRY(unit_to_cp(ed, caret, &c));
	const brs_md_t *md;
	BRS_TRY(md_of(ed, &md));
	struct brs_md_edit_t edit;
	brs_buf_t ins = BRS_BUF_INIT;
	uint32_t pos  = (uint32_t)c;
	int rc		  = brs_md_backspace(md, (uint32_t)c, &edit, &ins, &pos);
	// removing a block is a step of undo of its own, like the commands
	if (rc == BRS_OK) {
		brs_doc_undo_boundary(ed->doc->doc);
		rc = user_edit(ed, &edit, &ins, out);
		if (rc >= 0)
			brs_doc_undo_boundary(ed->doc->doc);
	} else if (rc == BRS_DONE && out)
		*out = cp_to_unit(ed, pos);
	brs_buf_free(&ins);
	return rc;
}

/* =========================================================
 * undo, tasks, attachments, cursors
 * ========================================================= */

static int undo_redo(brs_editor_t *ed, size_t *start, size_t *end, int (*fn)(brs_doc_t *, size_t *)) {
	BRS_TRY(ready(ed));
	size_t cp	 = 0;
	ed->tracking = true;
	ed->touched	 = false;
	const int rc = fn(ed->doc->doc, &cp);
	ed->tracking = false;
	doc_settle(ed->doc, rc < 0);
	if (rc != BRS_OK)
		return rc;
	// the changes came through doc_change: the mirror is the new text, the range is in it
	size_t s = ed->r_start, e = ed->r_end;
	if (!ed->touched || ed->stale || e > ui_length(ed))
		s = e = cp_to_unit(ed, cp);
	if (start)
		*start = s;
	if (end)
		*end = e;
	return BRS_OK;
}

int brs_editor_undo(brs_editor_t *ed, size_t *start, size_t *end) { return undo_redo(ed, start, end, brs_doc_undo); }

int brs_editor_redo(brs_editor_t *ed, size_t *start, size_t *end) { return undo_redo(ed, start, end, brs_doc_redo); }

bool brs_editor_can_undo(brs_editor_t *ed) { return ed->doc && brs_doc_can_undo(ed->doc->doc); }

bool brs_editor_can_redo(brs_editor_t *ed) { return ed->doc && brs_doc_can_redo(ed->doc->doc); }

void brs_editor_break_undo(brs_editor_t *ed) {
	if (ed->doc)
		brs_doc_undo_boundary(ed->doc->doc);
}

// an edit that no UI made (a command, an attachment): a step of undo of its own, and every
// editor of the note learns about it like about a remote change
static int core_edit(brs_editor_t *ed, size_t cp, size_t del, const char *ins, size_t len) {
	struct api_doc_t *doc = ed->doc;
	brs_doc_undo_boundary(doc->doc);
	doc->quiet	 = true;
	const int rc = brs_doc_edit(doc->doc, cp, del, ins, len);
	doc->quiet	 = false;
	if (rc >= 0) {
		brs_doc_undo_boundary(doc->doc);
		for (brs_editor_t *o = doc->editors; o; o = o->next)
			report(o, cp, del, ins, len);
	}
	doc_settle(doc, rc < 0);
	return rc < 0 ? rc : BRS_OK;
}

int brs_editor_toggle_task(brs_editor_t *ed, size_t pos) {
	BRS_TRY(ready(ed));
	size_t cp;
	BRS_TRY(unit_to_cp(ed, pos, &cp));
	const int rc = brs_doc_toggle_task(ed->doc->doc, cp);
	doc_settle(ed->doc, rc < 0);
	return rc;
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

// the thumbnail is a blob of its own, named after the file: "photo.jpg.thumb.png"
static int add_thumb(brs_store_t *s, const void *thumb, size_t len, const char *name, brs_id_t *id) {
	static const uint8_t png[] = {0x89, 'P', 'N', 'G'};
	const bool is_png		   = len >= sizeof png && !memcmp(thumb, png, sizeof png);
	brs_buf_t tname			   = BRS_BUF_INIT;
	int rc					   = brs_buf_printf(&tname, "%s.thumb.%s", name, is_png ? "png" : "jpg");
	if (rc >= 0)
		rc = brs_buf_cstr(&tname);
	if (rc >= 0)
		rc = brs_store_blob_add_mem(s, thumb, len, is_png ? "image/png" : "image/jpeg", (const char *)tname.data, NULL, 0, 0, id);
	brs_buf_free(&tname);
	return rc;
}

// the file has exactly these bytes (a small image whose thumbnail came out the same)
static bool file_is(const char *file, const void *data, size_t len) {
	FILE *f = fopen(file, "rb");
	if (!f)
		return false;
	bool same = true;
	uint8_t buf[4096];
	size_t off = 0, n;
	while (same && (n = fread(buf, 1, sizeof buf, f)) > 0) {
		same = off + n <= len && !memcmp(buf, (const uint8_t *)data + off, n);
		off += n;
	}
	same = same && !ferror(f) && off == len;
	fclose(f);
	return same;
}

int brs_editor_attach(brs_editor_t *ed, size_t pos, const char *file, const char *name, const char *mime, const void *thumb,
		size_t thumb_len, uint32_t width, uint32_t height) {
	if (!file || !name || !mime || (!thumb && thumb_len))
		return BRS_ERR_INVALID;
	BRS_TRY(ready(ed));
	size_t cp;
	BRS_TRY(unit_to_cp(ed, pos, &cp));
	brs_store_t *s = ed->doc->lib->store;
	brs_id_t thumb_id, id;
	// blobs are named by their content: a thumbnail that is the file byte for byte would be the
	// file's blob, added first under the thumbnail's name and without the size. Such a file is its
	// own thumbnail
	if (thumb_len && file_is(file, thumb, thumb_len))
		BRS_TRY(brs_blob_id(ed->doc->lib->key, thumb, thumb_len, &thumb_id));
	else if (thumb_len)
		BRS_TRY(add_thumb(s, thumb, thumb_len, name, &thumb_id));
	BRS_TRY(brs_store_blob_add(s, file, mime, name, thumb_len ? &thumb_id : NULL, width, height, &id));
	brs_buf_t link		  = BRS_BUF_INIT;
	struct api_doc_t *doc = ed->doc;
	int rc				  = link_text(&link, !strncmp(mime, "image/", 6), name, &id);
	if (rc >= 0)
		rc = core_edit(ed, cp, 0, (const char *)link.data, link.len);
	else
		doc_settle(doc, false);
	brs_buf_free(&link);
	return rc;
}


/* =========================================================
 * Markdown commands: Return, Tab, formats, items, rules, tables, links, table cells
 * ========================================================= */

enum command_t { CMD_NEWLINE, CMD_INDENT, CMD_OUTDENT, CMD_FORMAT, CMD_LINE_BREAK, CMD_MOVE, CMD_RULE, CMD_TABLE, CMD_LINK, CMD_TABLE_OP };

// a command and what it takes besides the selection
struct cmd_t {
	enum command_t cmd;
	enum brs_format_t format;
	bool down;
	unsigned cols, rows;
	enum brs_table_op_t table;
};

// the table commands are the same in both enums
_Static_assert((int)BRS_TABLE_NEXT_CELL == (int)BRS_MD_TABLE_NEXT_CELL && (int)BRS_TABLE_LINE_BREAK == (int)BRS_MD_TABLE_LINE_BREAK &&
					   (int)BRS_TABLE_DELETE_COLUMN == (int)BRS_MD_TABLE_DELETE_COLUMN && (int)BRS_TABLE_ALIGN == (int)BRS_MD_TABLE_ALIGN,
		"brs_table_op_t and brs_md_table_op_t differ");

static int md_format(enum brs_format_t f, enum brs_md_format_t *out) {
	switch (f) {
	case BRS_FORMAT_BOLD:
		*out = BRS_MD_FORMAT_BOLD;
		return BRS_OK;
	case BRS_FORMAT_ITALIC:
		*out = BRS_MD_FORMAT_ITALIC;
		return BRS_OK;
	case BRS_FORMAT_STRIKE:
		*out = BRS_MD_FORMAT_STRIKE;
		return BRS_OK;
	case BRS_FORMAT_CODE:
		*out = BRS_MD_FORMAT_CODE;
		return BRS_OK;
	case BRS_FORMAT_HEADING:
		*out = BRS_MD_FORMAT_HEADING;
		return BRS_OK;
	case BRS_FORMAT_TASK:
		*out = BRS_MD_FORMAT_TASK;
		return BRS_OK;
	case BRS_FORMAT_BULLET:
		*out = BRS_MD_FORMAT_BULLET;
		return BRS_OK;
	case BRS_FORMAT_NUMBERED:
		*out = BRS_MD_FORMAT_NUMBERED;
		return BRS_OK;
	case BRS_FORMAT_QUOTE:
		*out = BRS_MD_FORMAT_QUOTE;
		return BRS_OK;
	case BRS_FORMAT_TITLE:
		*out = BRS_MD_FORMAT_TITLE;
		return BRS_OK;
	case BRS_FORMAT_HEADING2:
		*out = BRS_MD_FORMAT_HEADING2;
		return BRS_OK;
	case BRS_FORMAT_HEADING3:
		*out = BRS_MD_FORMAT_HEADING3;
		return BRS_OK;
	case BRS_FORMAT_BODY:
		*out = BRS_MD_FORMAT_BODY;
		return BRS_OK;
	case BRS_FORMAT_CODE_BLOCK:
		*out = BRS_MD_FORMAT_CODE_BLOCK;
		return BRS_OK;
	case BRS_FORMAT_DASHED:
		*out = BRS_MD_FORMAT_DASHED;
		return BRS_OK;
	}
	return BRS_ERR_INVALID;
}

// the command works out one replacement over the text and the selection after it; the core
// makes it (the UI hears of it through the remote-edit callback) and the UI sets the selection
static int command(brs_editor_t *ed, const struct cmd_t *c, size_t start, size_t end, size_t *new_start, size_t *new_end) {
	BRS_TRY(ready(ed));
	enum brs_md_format_t mf = BRS_MD_FORMAT_BOLD;
	if (c->cmd == CMD_FORMAT)
		BRS_TRY(md_format(c->format, &mf));
	if (c->cmd == CMD_TABLE_OP && (c->table < BRS_TABLE_NEXT_CELL || c->table > BRS_TABLE_ALIGN))
		return BRS_ERR_INVALID;
	size_t s, e;
	if (start > end)
		return BRS_ERR_RANGE;
	BRS_TRY(unit_to_cp(ed, start, &s));
	BRS_TRY(unit_to_cp(ed, end, &e));
	if (e > UINT32_MAX)
		return BRS_ERR_RANGE;
	struct brs_md_edit_t edit;
	brs_buf_t ins = BRS_BUF_INIT;
	int rc;
	switch (c->cmd) {
	case CMD_NEWLINE:
		rc = brs_md_newline(mirror(ed), ed->text.len, (uint32_t)s, &edit, &ins);
		break;
	case CMD_LINE_BREAK:
		rc = brs_md_line_break(mirror(ed), ed->text.len, (uint32_t)s, &edit, &ins);
		break;
	case CMD_MOVE:
		rc = brs_md_move_item(mirror(ed), ed->text.len, (uint32_t)s, (uint32_t)e, c->down, &edit, &ins);
		break;
	case CMD_RULE:
		rc = brs_md_insert_rule(mirror(ed), ed->text.len, (uint32_t)s, &edit, &ins);
		break;
	case CMD_TABLE:
		rc = brs_md_insert_table(mirror(ed), ed->text.len, (uint32_t)s, c->cols, c->rows, &edit, &ins);
		break;
	case CMD_LINK:
		rc = brs_md_link(mirror(ed), ed->text.len, (uint32_t)s, (uint32_t)e, &edit, &ins);
		break;
	case CMD_TABLE_OP:
		rc = brs_md_table(mirror(ed), ed->text.len, (uint32_t)s, (uint32_t)e, (enum brs_md_table_op_t)c->table, &edit, &ins);
		break;
	case CMD_INDENT:
		rc = brs_md_indent(mirror(ed), ed->text.len, (uint32_t)s, (uint32_t)e, &edit, &ins);
		break;
	case CMD_OUTDENT:
		rc = brs_md_outdent(mirror(ed), ed->text.len, (uint32_t)s, (uint32_t)e, &edit, &ins);
		break;
	default:
		rc = brs_md_toggle(mirror(ed), ed->text.len, (uint32_t)s, (uint32_t)e, mf, &edit, &ins);
		break;
	}
	if (rc == BRS_OK && ((size_t)edit.pos + edit.del > ed->cps || edit.sel_start > edit.sel_end))
		rc = BRS_ERR_CORRUPT; // not an edit of this text
	// an empty edit: nothing to change, and nothing for the UI to do either
	if (rc == BRS_OK && (edit.del || ins.len))
		rc = core_edit(ed, edit.pos, edit.del, ins.len ? (const char *)ins.data : "", ins.len);
	if (rc == BRS_OK) {
		start = cp_to_unit(ed, edit.sel_start);
		end	  = cp_to_unit(ed, edit.sel_end);
	}
	brs_buf_free(&ins);
	if (rc >= 0) {
		if (new_start)
			*new_start = start;
		if (new_end)
			*new_end = end;
	}
	return rc;
}

int brs_editor_newline(brs_editor_t *ed, size_t caret, size_t *new_caret) {
	const struct cmd_t c = {.cmd = CMD_NEWLINE};
	return command(ed, &c, caret, caret, new_caret, NULL);
}

int brs_editor_indent(brs_editor_t *ed, size_t sel_start, size_t sel_end, size_t *new_start, size_t *new_end) {
	const struct cmd_t c = {.cmd = CMD_INDENT};
	return command(ed, &c, sel_start, sel_end, new_start, new_end);
}

int brs_editor_outdent(brs_editor_t *ed, size_t sel_start, size_t sel_end, size_t *new_start, size_t *new_end) {
	const struct cmd_t c = {.cmd = CMD_OUTDENT};
	return command(ed, &c, sel_start, sel_end, new_start, new_end);
}

int brs_editor_format(brs_editor_t *ed, size_t sel_start, size_t sel_end, enum brs_format_t format, size_t *new_start, size_t *new_end) {
	const struct cmd_t c = {.cmd = CMD_FORMAT, .format = format};
	return command(ed, &c, sel_start, sel_end, new_start, new_end);
}

int brs_editor_line_break(brs_editor_t *ed, size_t caret, size_t *new_caret) {
	const struct cmd_t c = {.cmd = CMD_LINE_BREAK};
	return command(ed, &c, caret, caret, new_caret, NULL);
}

int brs_editor_move_item(brs_editor_t *ed, size_t sel_start, size_t sel_end, bool down, size_t *new_start, size_t *new_end) {
	const struct cmd_t c = {.cmd = CMD_MOVE, .down = down};
	return command(ed, &c, sel_start, sel_end, new_start, new_end);
}

int brs_editor_insert_rule(brs_editor_t *ed, size_t caret, size_t *new_caret) {
	const struct cmd_t c = {.cmd = CMD_RULE};
	return command(ed, &c, caret, caret, new_caret, NULL);
}

int brs_editor_insert_table(brs_editor_t *ed, size_t caret, unsigned cols, unsigned rows, size_t *new_start, size_t *new_end) {
	const struct cmd_t c = {.cmd = CMD_TABLE, .cols = cols, .rows = rows};
	return command(ed, &c, caret, caret, new_start, new_end);
}

int brs_editor_link(brs_editor_t *ed, size_t sel_start, size_t sel_end, size_t *new_start, size_t *new_end) {
	const struct cmd_t c = {.cmd = CMD_LINK};
	return command(ed, &c, sel_start, sel_end, new_start, new_end);
}

int brs_editor_table(brs_editor_t *ed, size_t sel_start, size_t sel_end, enum brs_table_op_t op, size_t *new_start, size_t *new_end) {
	const struct cmd_t c = {.cmd = CMD_TABLE_OP, .table = op};
	return command(ed, &c, sel_start, sel_end, new_start, new_end);
}

int brs_editor_cursor_save(brs_editor_t *ed, size_t pos, brs_cursor_t *cursor) {
	BRS_TRY(ready(ed));
	size_t cp;
	BRS_TRY(unit_to_cp(ed, pos, &cp));
	struct brs_text_anchor_t a;
	// stays after the character before it: text another device inserts right there goes after
	// the caret, not under it
	BRS_TRY(brs_doc_anchor(ed->doc->doc, cp, -1, &a));
	cursor->opaque[0] = a.id.device;
	cursor->opaque[1] = a.id.seq;
	cursor->opaque[2] = (uint64_t)(int64_t)a.assoc;
	return BRS_OK;
}

int brs_editor_cursor_pos(brs_editor_t *ed, const brs_cursor_t *cursor, size_t *pos) {
	BRS_TRY(ready(ed));
	const struct brs_text_anchor_t a = {
			.id	   = {.device = cursor->opaque[0], .seq = cursor->opaque[1]},
			.assoc = (int8_t)(int64_t)cursor->opaque[2],
	};
	size_t cp;
	BRS_TRY(brs_doc_anchor_pos(ed->doc->doc, &a, &cp));
	*pos = cp_to_unit(ed, cp);
	return BRS_OK;
}
