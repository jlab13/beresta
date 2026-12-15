#include <string.h>

#include <utf8proc.h>

#include "search/norm.h"
#include "search/search.h"


/* =========================================================
 * schema
 *
 * FTS5 can only find a row fast by its rowid, and a DELETE ... WHERE note_id = ? on the FTS
 * table reads every row with its body. search_note gives each note a small integer that is
 * the rowid of its FTS row, so replacing or removing an entry costs two index lookups.
 * ========================================================= */

static const struct {
	const char *name;
	const char *sql; // compared with sqlite_schema.sql: any change here rebuilds the index
} SCHEMA[] = {
		// remove_diacritics 2: café = cafe, and the stress mark of за́мок is dropped; the Cyrillic
		// letters й and ї are letters of their own to unicode61 and are not folded (see the tests)
		{"search_fts",	"CREATE VIRTUAL TABLE search_fts USING fts5(note_id UNINDEXED, title, body, "
					   "tokenize = 'unicode61 remove_diacritics 2', prefix = '2 3')"},
		{"search_note", "CREATE TABLE search_note(rid INTEGER PRIMARY KEY, note_id TEXT NOT NULL UNIQUE)" },
};

// bm25 weights of note_id (unindexed), title and body
#define RANK "bm25(0.0, 10.0, 1.0)"
// tokens of body text in a snippet
#define SNIPPET_TOKENS "16"

static int db_err(int rc) { return rc == SQLITE_NOMEM ? BRS_ERR_NOMEM : BRS_ERR_DB; }

static int exec(sqlite3 *db, const char *sql) {
	const int rc = sqlite3_exec(db, sql, NULL, NULL, NULL);
	return rc == SQLITE_OK ? BRS_OK : db_err(rc);
}

// a savepoint works both inside the caller's transaction and outside any
static int begin(sqlite3 *db) { return exec(db, "SAVEPOINT brs_search"); }

static int end(sqlite3 *db, int rc) {
	if (rc < 0) {
		exec(db, "ROLLBACK TO brs_search");
		exec(db, "RELEASE brs_search");
		return rc;
	}
	const int r = exec(db, "RELEASE brs_search");
	return r < 0 ? r : rc;
}

// 1 if the table exists with exactly this definition, 0 if not
static int schema_matches(sqlite3 *db, const char *name, const char *sql) {
	sqlite3_stmt *st = NULL;
	int rc			 = sqlite3_prepare_v2(db, "SELECT sql FROM sqlite_schema WHERE type = 'table' AND name = ?1", -1, &st, NULL);
	if (rc != SQLITE_OK)
		return db_err(rc);
	sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
	rc = sqlite3_step(st);
	int ret;
	if (rc == SQLITE_ROW) {
		const char *have = (const char *)sqlite3_column_text(st, 0);
		ret				 = have && strcmp(have, sql) == 0;
	} else
		ret = rc == SQLITE_DONE ? 0 : db_err(rc);
	sqlite3_finalize(st);
	return ret;
}

static int create(sqlite3 *db) {
	BRS_TRY(exec(db, "DROP TABLE IF EXISTS search_fts; DROP TABLE IF EXISTS search_note"));
	for (size_t i = 0; i < BRS_ARRAY_SIZE(SCHEMA); i++)
		BRS_TRY(exec(db, SCHEMA[i].sql));
	return BRS_DONE;
}

int brs_search_init(sqlite3 *db) {
	if (!db)
		return BRS_ERR_INVALID;
	bool ok = true;
	for (size_t i = 0; i < BRS_ARRAY_SIZE(SCHEMA) && ok; i++) {
		const int m = schema_matches(db, SCHEMA[i].name, SCHEMA[i].sql);
		BRS_TRY(m);
		ok = m == 1;
	}
	if (ok)
		return BRS_OK;
	// missing or of another version: the index is derived data, so it is rebuilt empty and the
	// caller reindexes every note
	BRS_TRY(begin(db));
	return end(db, create(db));
}


/* =========================================================
 * index
 * ========================================================= */

static int bind_text(sqlite3_stmt *st, int i, const brs_buf_t *b) {
	// an empty buffer has no data, and a NULL pointer would bind SQL NULL instead of ''
	const char *s = b->len ? (const char *)b->data : "";
	return sqlite3_bind_text64(st, i, s, b->len, SQLITE_STATIC, SQLITE_UTF8);
}

// run sql with ?1 = hex and ?2, ?3 = the texts if given, to the end
static int run(sqlite3 *db, const char *sql, const char *hex, const brs_buf_t *a, const brs_buf_t *b) {
	sqlite3_stmt *st = NULL;
	int rc			 = sqlite3_prepare_v2(db, sql, -1, &st, NULL);
	if (rc != SQLITE_OK)
		return db_err(rc);
	rc = sqlite3_bind_text(st, 1, hex, BRS_ID_HEX_LEN, SQLITE_STATIC);
	if (rc == SQLITE_OK && a)
		rc = bind_text(st, 2, a);
	if (rc == SQLITE_OK && b)
		rc = bind_text(st, 3, b);
	if (rc == SQLITE_OK)
		while ((rc = sqlite3_step(st)) == SQLITE_ROW)
			;
	sqlite3_finalize(st);
	return rc == SQLITE_DONE ? BRS_OK : db_err(rc);
}

static int index_note(sqlite3 *db, const char *hex, const brs_buf_t *title, const brs_buf_t *body) {
	BRS_TRY(run(db, "INSERT OR IGNORE INTO search_note(note_id) VALUES(?1)", hex, NULL, NULL));
	return run(db,
			"INSERT OR REPLACE INTO search_fts(rowid, note_id, title, body) "
			"VALUES((SELECT rid FROM search_note WHERE note_id = ?1), ?1, ?2, ?3)",
			hex, title, body);
}

// NUL and the snippet markers U+0002, U+0003 become spaces: a marker in the note itself would
// pass for a match, a NUL would cut the snippet short, and to unicode61 all three separate
// words like a space does
static void clear_markers(brs_buf_t *b) {
	for (size_t i = 0; i < b->len; i++)
		if (b->data[i] == 0 || b->data[i] == 2 || b->data[i] == 3)
			b->data[i] = ' ';
}

int brs_search_index(sqlite3 *db, const brs_id_t *note, const char *title, size_t title_len, const char *body, size_t body_len) {
	if (!db || !note || (!title && title_len) || (!body && body_len))
		return BRS_ERR_INVALID;
	char hex[BRS_ID_HEX_LEN + 1];
	brs_id_hex(note, hex);
	brs_buf_t t = BRS_BUF_INIT, b = BRS_BUF_INIT;
	int rc = brs_norm_search(title, title_len, &t);
	if (rc >= 0)
		rc = brs_norm_search(body, body_len, &b);
	clear_markers(&t);
	clear_markers(&b);
	if (rc >= 0 && (rc = begin(db)) >= 0)
		rc = end(db, index_note(db, hex, &t, &b));
	brs_buf_free(&t);
	brs_buf_free(&b);
	return rc < 0 ? rc : BRS_OK;
}

static int remove_note(sqlite3 *db, const char *hex) {
	BRS_TRY(run(db, "DELETE FROM search_fts WHERE rowid = (SELECT rid FROM search_note WHERE note_id = ?1)", hex, NULL, NULL));
	return run(db, "DELETE FROM search_note WHERE note_id = ?1", hex, NULL, NULL);
}

int brs_search_remove(sqlite3 *db, const brs_id_t *note) {
	if (!db || !note)
		return BRS_ERR_INVALID;
	char hex[BRS_ID_HEX_LEN + 1];
	brs_id_hex(note, hex);
	BRS_TRY(begin(db));
	return end(db, remove_note(db, hex));
}


/* =========================================================
 * query language
 *
 * The user's text becomes an FTS5 expression in which every term is a quoted string: inside
 * quotes FTS5 only gives the text to the tokenizer, so AND, NEAR(, *, ^, : or a column name
 * typed by the user are words or separators, never syntax. Two characters still matter inside
 * quotes: '"' ends the string unless doubled, and NUL ends the whole expression.
 * ========================================================= */

// terms beyond this are ignored: a pasted paragraph must not turn into a slow query
#define MAX_TERMS 64

struct term_t {
	size_t off, len; // the text in the normalized query
	bool prefix;	 // a word, or a phrase still being typed (no closing quote)
};

struct query_t {
	struct term_t pos[MAX_TERMS], neg[MAX_TERMS];
	size_t npos, nneg;
};

static bool is_space(utf8proc_int32_t c) {
	// control characters (NUL, tab, newline) separate words like spaces: they are separators
	// for unicode61 too, and a NUL must never reach the FTS5 parser
	const utf8proc_category_t cat = utf8proc_category(c);
	return (cat >= UTF8PROC_CATEGORY_ZS && cat <= UTF8PROC_CATEGORY_CC);
}

static bool is_quote(utf8proc_int32_t c) {
	// what keyboards and smart punctuation make of a typed quote: " “ ” „ « » ＂
	return c == '"' || c == 0x201c || c == 0x201d || c == 0x201e || c == 0x00ab || c == 0x00bb || c == 0xff02;
}

// the characters unicode61 starts a token with (categories L* N* Co); if SQLite's tables are
// older than utf8proc's and disagree, the term is an empty phrase to FTS5, which an implicit
// AND drops and a NOT never matches: never an error
static bool is_token_char(utf8proc_int32_t c) {
	const utf8proc_category_t cat = utf8proc_category(c);
	return (cat >= UTF8PROC_CATEGORY_LU && cat <= UTF8PROC_CATEGORY_LO) || (cat >= UTF8PROC_CATEGORY_ND && cat <= UTF8PROC_CATEGORY_NO) ||
		   cat == UTF8PROC_CATEGORY_CO;
}

static utf8proc_int32_t peek(const uint8_t *s, size_t len, size_t i, size_t *n) {
	utf8proc_int32_t c;
	const utf8proc_ssize_t r = utf8proc_iterate(s + i, (utf8proc_ssize_t)(len - i), &c);
	// the text is normalized, so valid; a bad byte is skipped as a space to be safe
	*n = r > 0 ? (size_t)r : 1;
	return r > 0 ? c : ' ';
}

static void add(struct query_t *q, const uint8_t *s, size_t off, size_t end, bool neg, bool prefix) {
	bool has_token = false;
	for (size_t i = off, n = 0; i < end && !has_token; i += n)
		has_token = is_token_char(peek(s, end, i, &n));
	if (!has_token || q->npos + q->nneg >= MAX_TERMS)
		return;
	struct term_t *t = neg ? &q->neg[q->nneg++] : &q->pos[q->npos++];
	*t				 = (struct term_t){off, end - off, prefix};
}

static void parse(const uint8_t *s, size_t len, struct query_t *q) {
	size_t i = 0, n = 0;
	while (i < len) {
		utf8proc_int32_t c = peek(s, len, i, &n);
		if (is_space(c)) {
			i += n;
			continue;
		}
		bool neg = false;
		if (c == '-') {
			neg = true;
			i += n;
			if (i == len)
				break;
			c = peek(s, len, i, &n);
			if (is_space(c))
				continue;
		}
		if (is_quote(c)) {
			const size_t off = i + n;
			for (i = off; i < len && !is_quote(peek(s, len, i, &n)); i += n)
				;
			const bool closed = i < len;
			add(q, s, off, i, neg, !closed);
			if (closed)
				i += n;
		} else {
			const size_t off = i;
			for (; i < len && !is_space(c = peek(s, len, i, &n)) && !is_quote(c); i += n)
				;
			add(q, s, off, i, neg, true);
		}
	}
}

static int put_term(brs_buf_t *out, const uint8_t *s, const struct term_t *t) {
	BRS_TRY(brs_buf_put_u8(out, '"'));
	size_t copied = t->off;
	for (size_t i = t->off, n = 0, end = t->off + t->len; i < end; i += n) {
		const utf8proc_int32_t c = peek(s, end, i, &n);
		if (c != '"' && !is_space(c))
			continue;
		BRS_TRY(brs_buf_append(out, s + copied, i - copied));
		// a doubled quote is a quote; any space or control character is just a separator
		BRS_TRY(brs_buf_append(out, c == '"' ? "\"\"" : " ", c == '"' ? 2 : 1));
		copied = i + n;
	}
	BRS_TRY(brs_buf_append(out, s + copied, t->off + t->len - copied));
	return brs_buf_append(out, t->prefix ? "\"*" : "\"", t->prefix ? 2 : 1);
}

static int put_query(brs_buf_t *out, const uint8_t *s, const struct query_t *q) {
	// implicit AND for the words; the exclusions as one NOT (a OR b ...), which keeps the tree
	// shallow (FTS5 refuses trees deeper than 256)
	const bool group = q->nneg && q->npos > 1;
	if (group)
		BRS_TRY(brs_buf_put_u8(out, '('));
	for (size_t i = 0; i < q->npos; i++) {
		if (i)
			BRS_TRY(brs_buf_put_u8(out, ' '));
		BRS_TRY(put_term(out, s, &q->pos[i]));
	}
	if (group)
		BRS_TRY(brs_buf_put_u8(out, ')'));
	if (!q->nneg)
		return BRS_OK;
	BRS_TRY(brs_buf_append(out, q->nneg > 1 ? " NOT (" : " NOT ", q->nneg > 1 ? 6 : 5));
	for (size_t i = 0; i < q->nneg; i++) {
		if (i)
			BRS_TRY(brs_buf_append(out, " OR ", 4));
		BRS_TRY(put_term(out, s, &q->neg[i]));
	}
	return q->nneg > 1 ? brs_buf_put_u8(out, ')') : BRS_OK;
}

int brs_search_match(const char *query, size_t len, brs_buf_t *out) {
	if ((!query && len) || !out)
		return BRS_ERR_INVALID;
	const size_t start = out->len;
	brs_buf_t norm	   = BRS_BUF_INIT;
	struct query_t q   = {0};
	int rc			   = brs_norm_search(query, len, &norm);
	if (rc >= 0) {
		parse(norm.data, norm.len, &q);
		// FTS5 needs a term to match: exclusions alone find nothing
		rc = q.npos ? put_query(out, norm.data, &q) : BRS_DONE;
	}
	if (rc == BRS_OK)
		rc = brs_buf_cstr(out);
	brs_buf_free(&norm);
	if (rc != BRS_OK)
		out->len = start;
	return rc;
}


/* =========================================================
 * query
 * ========================================================= */

static bool is_ascii_space(uint8_t c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

// the snippet on one line for a list: every run of whitespace becomes one space, none at the ends
static int put_line(brs_buf_t *out, const uint8_t *s, size_t len) {
	brs_buf_reset(out);
	BRS_TRY(brs_buf_reserve(out, len));
	bool space = false;
	for (size_t i = 0; i < len; i++) {
		if (is_ascii_space(s[i])) {
			space = out->len > 0;
			continue;
		}
		if (space)
			out->data[out->len++] = ' ';
		out->data[out->len++] = s[i];
		space				  = false;
	}
	return brs_buf_cstr(out);
}

static int query_rows(sqlite3_stmt *st, brs_search_cb cb, void *arg, brs_buf_t *snippet) {
	int rc;
	while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
		struct brs_search_hit_t hit = {0};
		const char *hex				= (const char *)sqlite3_column_text(st, 0);
		if (!hex || sqlite3_column_bytes(st, 0) != BRS_ID_HEX_LEN || brs_id_from_hex(&hit.note, hex) < 0)
			return BRS_ERR_CORRUPT;
		hit.rank = sqlite3_column_double(st, 1);
		BRS_TRY(put_line(snippet, sqlite3_column_text(st, 2), (size_t)sqlite3_column_bytes(st, 2)));
		hit.snippet = (const char *)snippet->data;
		const int r = cb(arg, &hit);
		if (r)
			return r;
	}
	return rc == SQLITE_DONE ? BRS_OK : db_err(rc);
}

int brs_search_query(sqlite3 *db, const char *query, size_t len, size_t limit, brs_search_cb cb, void *arg) {
	if (!db || !cb || (!query && len))
		return BRS_ERR_INVALID;
	brs_buf_t match = BRS_BUF_INIT;
	int rc			= brs_search_match(query, len, &match);
	if (rc != BRS_OK) {
		brs_buf_free(&match);
		return rc;
	}
	// ORDER BY rank lets FTS5 hand the rows over best first, so snippet() is only computed for
	// the rows returned, not for every match before a sort
	static const char sql[] = "SELECT note_id, rank, snippet(search_fts, 2, char(2), char(3), '…', " SNIPPET_TOKENS ") "
							  "FROM search_fts WHERE search_fts MATCH ?1 AND rank MATCH '" RANK "' ORDER BY rank LIMIT ?2";
	sqlite3_stmt *st		= NULL;
	brs_buf_t snippet		= BRS_BUF_INIT;
	rc						= sqlite3_prepare_v2(db, sql, -1, &st, NULL);
	if (rc == SQLITE_OK) {
		sqlite3_bind_text64(st, 1, (const char *)match.data, match.len, SQLITE_STATIC, SQLITE_UTF8);
		sqlite3_bind_int64(st, 2, limit && limit <= INT64_MAX ? (sqlite3_int64)limit : -1);
		rc = query_rows(st, cb, arg, &snippet);
	} else
		rc = db_err(rc);
	sqlite3_finalize(st);
	brs_buf_free(&snippet);
	brs_buf_free(&match);
	return rc;
}
