#ifndef BRS_SEARCH_SEARCH_H
#define BRS_SEARCH_SEARCH_H

#include <sqlite3.h>

#include "util/buf.h"
#include "util/id.h"


/* =========================================================
 * full-text search over the notes (SQLite FTS5, tokenizer unicode61)
 *
 * The store owns the database and the transactions; this module owns the FTS table
 * (search_fts: note_id UNINDEXED, title, body) and the query language. Title and body are
 * normalized with brs_norm_search() here, the caller passes them as they are.
 *
 * Query language (what a user types in the search field): words, each matched as a prefix
 * ("слов" finds "слово", "слова", "словник"), all of them required; "quoted phrase" as a
 * phrase; -word excludes. FTS5 syntax characters in the user's text are never interpreted.
 * ========================================================= */

struct brs_search_hit_t {
	brs_id_t note;
	double rank;		 // bm25, lower is better; the title weighs more than the body
	const char *snippet; // body around the match, matches wrapped in U+0002 ... U+0003
};

typedef int (*brs_search_cb)(void *arg, const struct brs_search_hit_t *hit);

// create the table if it is not there
int brs_search_init(sqlite3 *db);
// insert or replace the entry of a note
int brs_search_index(sqlite3 *db, const brs_id_t *note, const char *title, size_t title_len, const char *body, size_t body_len);
int brs_search_remove(sqlite3 *db, const brs_id_t *note);
// the FTS5 MATCH expression of a user query, appended to out (NUL-terminated); BRS_DONE and
// nothing appended if the query has no searchable word
int brs_search_match(const char *query, size_t len, brs_buf_t *out);
// best hits first, at most limit; cb returning non-zero stops (that value is returned)
int brs_search_query(sqlite3 *db, const char *query, size_t len, size_t limit, brs_search_cb cb, void *arg);

#endif // BRS_SEARCH_SEARCH_H
