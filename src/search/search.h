#ifndef BRS_SEARCH_SEARCH_H
#define BRS_SEARCH_SEARCH_H

#include <sqlite3.h>

#include "util/buf.h"
#include "util/id.h"


/* =========================================================
 * full-text search over the notes (SQLite FTS5, tokenizer unicode61)
 *
 * The store owns the database and the transactions; this module owns two tables:
 *   search_fts   FTS5 (note_id UNINDEXED, title, body), tokenize 'unicode61 remove_diacritics 2',
 *                prefix '2 3'; note_id is 32 lowercase hex digits
 *   search_note  (rid INTEGER PRIMARY KEY, note_id TEXT UNIQUE): rid is the rowid of the note's
 *                FTS row, so replacing or removing an entry does not scan the FTS table
 * Title and body are normalized with brs_norm_search() here, the caller passes them as they
 * are (valid UTF-8). Writes run in a savepoint: inside the caller's transaction or alone.
 *
 * Case does not matter, nor Latin diacritics (café = cafe) or stress marks (за́мок = замок);
 * й, ї and Ґ are letters of their own (й ≠ и, ї ≠ і). There is no stemming.
 *
 * Query language (what a user types in the search field): words, each matched as a prefix
 * ("слов" finds "слово", "слова", "словник"), all of them required; "quoted phrase" as a
 * phrase (the quotes " “ ” „ « » all work; a phrase without its closing quote is still being
 * typed, so its last word is a prefix); -word and -"phrase" exclude (a prefix, as a word). A
 * query of exclusions only finds nothing. FTS5 syntax in the user's text (AND, OR, NOT, NEAR,
 * *, ^, :, column names, parentheses, quotes) is never interpreted. Terms beyond the 64th are
 * ignored.
 * ========================================================= */

struct brs_search_hit_t {
	brs_id_t note;
	double rank;		 // bm25, lower is better; the title weighs 10 times the body
	const char *snippet; // body around the match on one line (whitespace runs are one space),
						 // matches wrapped in U+0002 ... U+0003, "…" where text was cut; the
						 // normalized text (м'ята shows as мʼята); valid during the callback only
};

typedef int (*brs_search_cb)(void *arg, const struct brs_search_hit_t *hit);

// create the tables if they are not there: BRS_DONE if it did (the index is empty, the caller
// indexes every note), BRS_OK if they were. Tables of another definition (an older version of
// this module) are dropped and created again, with BRS_DONE.
int brs_search_init(sqlite3 *db);
// insert or replace the entry of a note; BRS_ERR_INVALID if a text is not valid UTF-8
int brs_search_index(sqlite3 *db, const brs_id_t *note, const char *title, size_t title_len, const char *body, size_t body_len);
// remove the entry of a note; a note that is not in the index is not an error
int brs_search_remove(sqlite3 *db, const brs_id_t *note);
// the FTS5 MATCH expression of a user query, appended to out (NUL-terminated); BRS_DONE and
// nothing appended if the query has no searchable word (empty, spaces, punctuation, only
// exclusions); BRS_ERR_INVALID if it is not valid UTF-8
int brs_search_match(const char *query, size_t len, brs_buf_t *out);
// best hits first, at most limit (0: all); cb returning non-zero stops (that value is
// returned); BRS_DONE without a call of cb if the query has no searchable word
int brs_search_query(sqlite3 *db, const char *query, size_t len, size_t limit, brs_search_cb cb, void *arg);

#endif // BRS_SEARCH_SEARCH_H
