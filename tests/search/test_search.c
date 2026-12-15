#include <sqlite3.h>

#include "search/search.h"
#include "test.h"
#include "util/utf8.h"

// NFD forms: и + breve, і + diaeresis
#define NFD_Y "й"
#define NFD_YI "ї"


/* =========================================================
 * helpers
 * ========================================================= */

static sqlite3 *open_db(void) {
	sqlite3 *db = NULL;
	if (sqlite3_open(":memory:", &db) != SQLITE_OK)
		return NULL;
	if (brs_search_init(db) < 0) {
		sqlite3_close(db);
		return NULL;
	}
	return db;
}

// note n: a recognizable id, n in its last byte
static brs_id_t note_id(int n) {
	brs_id_t id = {{0}};
	for (int i = 0; i < 15; i++)
		id.b[i] = (uint8_t)(0xa0 + i);
	id.b[15] = (uint8_t)n;
	return id;
}

static int put(sqlite3 *db, int n, const char *title, const char *body) {
	const brs_id_t id = note_id(n);
	return brs_search_index(db, &id, title, strlen(title), body, strlen(body));
}

static int del(sqlite3 *db, int n) {
	const brs_id_t id = note_id(n);
	return brs_search_remove(db, &id);
}

struct hits_t {
	size_t n;
	int note[64];
	double rank[64];
	char snippet[64][512];
	int stop_after; // a callback result of 7 after this many hits, 0: never
};

static int collect(void *arg, const struct brs_search_hit_t *hit) {
	struct hits_t *h = arg;
	if (h->n < 64) {
		const brs_id_t want = note_id(hit->note.b[15]);
		h->note[h->n]		= brs_id_eq(&want, &hit->note) ? hit->note.b[15] : -1;
		h->rank[h->n]		= hit->rank;
		snprintf(h->snippet[h->n], sizeof h->snippet[0], "%s", hit->snippet);
	}
	h->n++;
	return h->stop_after && h->n >= (size_t)h->stop_after ? 7 : 0;
}

static int query(sqlite3 *db, const char *q, size_t limit, struct hits_t *h) {
	memset(h, 0, sizeof *h);
	return brs_search_query(db, q, strlen(q), limit, collect, h);
}

// the notes q finds, sorted ("1 3"), "" for none, "DONE" for BRS_DONE, "<err N>" on an error
static const char *found(sqlite3 *db, const char *q) {
	static char res[4][256];
	static int slot;
	char *r = res[slot++ % 4];
	struct hits_t h;
	const int rc = query(db, q, 0, &h);
	if (rc < 0) {
		snprintf(r, 256, "<err %d>", rc);
		return r;
	}
	if (rc == BRS_DONE)
		return "DONE";
	for (size_t i = 1; i < h.n; i++)
		for (size_t j = i; j > 0 && h.note[j - 1] > h.note[j]; j--) {
			const int t	  = h.note[j];
			h.note[j]	  = h.note[j - 1];
			h.note[j - 1] = t;
		}
	size_t len = 0;
	r[0]	   = 0;
	for (size_t i = 0; i < h.n && len < 240; i++)
		len += (size_t)snprintf(r + len, 256 - len, i ? " %d" : "%d", h.note[i]);
	return r;
}

// the MATCH expression of q, "DONE" for BRS_DONE, "<err N>" on an error
static const char *match(const char *q, size_t len) {
	static char res[4][512];
	static int slot;
	char *r		 = res[slot++ % 4];
	brs_buf_t b	 = BRS_BUF_INIT;
	const int rc = brs_search_match(q, len, &b);
	if (rc < 0)
		snprintf(r, 512, "<err %d>", rc);
	else if (rc == BRS_DONE)
		snprintf(r, 512, "DONE");
	else
		snprintf(r, 512, "%s", (const char *)b.data);
	brs_buf_free(&b);
	return r;
}

#define MATCH(q) match(q, strlen(q))

static long long count(sqlite3 *db, const char *sql) {
	sqlite3_stmt *st = NULL;
	long long n		 = -1;
	if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
		n = sqlite3_column_int64(st, 0);
	sqlite3_finalize(st);
	return n;
}


/* =========================================================
 * schema
 * ========================================================= */

TEST(init_creates_once) {
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(":memory:", &db) == SQLITE_OK);
	CHECK_EQ_INT(brs_search_init(db), BRS_DONE);
	CHECK_OK(put(db, 1, "кіт", ""));
	CHECK_EQ_INT(brs_search_init(db), BRS_OK);
	CHECK_EQ_STR(found(db, "кіт"), "1");
	CHECK_EQ_INT(brs_search_init(NULL), BRS_ERR_INVALID);
	sqlite3_close(db);
}

TEST(init_rebuilds_other_definition) {
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(":memory:", &db) == SQLITE_OK);
	// an older index: another tokenizer, no search_note
	CHECK(sqlite3_exec(db,
				  "CREATE VIRTUAL TABLE search_fts USING fts5(note_id UNINDEXED, title, body);"
				  "INSERT INTO search_fts VALUES('00', 'кіт', '')",
				  NULL, NULL, NULL) == SQLITE_OK);
	CHECK_EQ_INT(brs_search_init(db), BRS_DONE);
	CHECK_EQ_INT(count(db, "SELECT count(*) FROM search_fts"), 0);
	CHECK_EQ_INT(count(db, "SELECT count(*) FROM search_note"), 0);
	CHECK_OK(put(db, 1, "кіт", ""));
	CHECK_EQ_STR(found(db, "кіт"), "1");
	CHECK_EQ_INT(brs_search_init(db), BRS_OK);
	sqlite3_close(db);
}

TEST(init_inside_transaction) {
	sqlite3 *db = NULL;
	CHECK(sqlite3_open(":memory:", &db) == SQLITE_OK);
	CHECK(sqlite3_exec(db, "BEGIN", NULL, NULL, NULL) == SQLITE_OK);
	CHECK_EQ_INT(brs_search_init(db), BRS_DONE);
	CHECK_OK(put(db, 1, "кіт", ""));
	CHECK(sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL) == SQLITE_OK);
	CHECK_EQ_INT(count(db, "SELECT count(*) FROM sqlite_schema WHERE name LIKE 'search%'"), 0);
	sqlite3_close(db);
}


/* =========================================================
 * the query language
 * ========================================================= */

TEST(match_expressions) {
	CHECK_EQ_STR(MATCH("кіт"), "\"кіт\"*");
	CHECK_EQ_STR(MATCH("  кіт   пес "), "\"кіт\"* \"пес\"*");
	CHECK_EQ_STR(MATCH("\"рецепт борщу\""), "\"рецепт борщу\"");
	CHECK_EQ_STR(MATCH("\"рецепт бор"), "\"рецепт бор\"*");
	CHECK_EQ_STR(MATCH("«рецепт борщу» “з пампушками”"), "\"рецепт борщу\" \"з пампушками\"");
	CHECK_EQ_STR(MATCH("кіт -пес"), "\"кіт\"* NOT \"пес\"*");
	CHECK_EQ_STR(MATCH("кіт миша -пес -\"сірий вовк\""), "(\"кіт\"* \"миша\"*) NOT (\"пес\"* OR \"сірий вовк\")");
	CHECK_EQ_STR(MATCH("Івано-Франківськ"), "\"Івано-Франківськ\"*");
	CHECK_EQ_STR(MATCH("м'ята"), "\"мʼята\"*");
	CHECK_EQ_STR(MATCH("a\"b"), "\"a\"* \"b\"*");
	CHECK_EQ_STR(MATCH("NEAR(a b)"), "\"NEAR(a\"* \"b)\"*");
	CHECK_EQ_STR(MATCH("title:x OR y*"), "\"title:x\"* \"OR\"* \"y*\"*");
	CHECK_EQ_STR(match("a\0b", 3), "\"a\"* \"b\"*");
	CHECK_EQ_STR(MATCH("\"a\tb\""), "\"a b\"");
	// nothing to search for
	const char *none[] = {"", " ", "\t\n", "　", " ", "-", "- -", "\"", "\"\"", "***", "-кіт", "-кіт -\"пес\"", "…"};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(none); i++)
		CHECK_EQ_STR(MATCH(none[i]), "DONE");
	CHECK_EQ_STR(match(NULL, 0), "DONE");
	CHECK_EQ_INT(brs_search_match(NULL, 1, &(brs_buf_t)BRS_BUF_INIT), BRS_ERR_INVALID);
	CHECK_EQ_STR(MATCH("a\xff"), "<err -2>");
}

TEST(match_appends) {
	brs_buf_t b = BRS_BUF_INIT;
	CHECK_OK(brs_buf_append(&b, "x", 1));
	CHECK_EQ_INT(brs_search_match("-a", 2, &b), BRS_DONE);
	CHECK_EQ_INT(b.len, 1);
	CHECK_EQ_INT(brs_search_match("a", 1, &b), BRS_OK);
	CHECK_EQ_MEM(b.data, b.len, "x\"a\"*");
	CHECK(b.data[b.len] == 0);
	brs_buf_free(&b);
}

TEST(match_term_limit) {
	// 200 words: the first 64 are kept, and the expression is still valid
	char q[1024] = "";
	for (int i = 0; i < 200; i++)
		snprintf(q + strlen(q), sizeof q - strlen(q), "w%d ", i);
	const char *m = MATCH(q);
	CHECK(strstr(m, "\"w63\"*") != NULL);
	CHECK(strstr(m, "\"w64\"*") == NULL);
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "w1", ""));
	CHECK_EQ_STR(found(db, q), "");
	sqlite3_close(db);
}


/* =========================================================
 * matching
 * ========================================================= */

TEST(case_folding) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "ҐАНОК ЇЖАК", "ЄНОТ ІВАН"));
	CHECK_OK(put(db, 2, "ґанок їжак", "єнот іван"));
	const char *q[] = {"ґанок", "ҐАНОК", "Ґанок", "їжак", "ЇЖАК", "єнот", "ЄНОТ", "іван", "ІВАН"};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(q); i++)
		CHECK_EQ_STR(found(db, q[i]), "1 2");
	sqlite3_close(db);
}

TEST(distinct_letters) {
	// remove_diacritics 2 must not fold the Ukrainian letters й, ї, ґ into и, і, г
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "", "йод"));
	CHECK_OK(put(db, 2, "", "иод"));
	CHECK_OK(put(db, 3, "", "їжак"));
	CHECK_OK(put(db, 4, "", "іжак"));
	CHECK_OK(put(db, 5, "", "Київ"));
	CHECK_EQ_STR(found(db, "йод"), "1");
	CHECK_EQ_STR(found(db, "иод"), "2");
	CHECK_EQ_STR(found(db, "їжак"), "3");
	CHECK_EQ_STR(found(db, "іжак"), "4");
	CHECK_EQ_STR(found(db, "Київ"), "5");
	CHECK_EQ_STR(found(db, "Киів"), "");
	CHECK_EQ_STR(found(db, "Кіів"), "");
	CHECK_OK(put(db, 6, "", "ґанок"));
	CHECK_OK(put(db, 7, "", "ганок"));
	CHECK_EQ_STR(found(db, "ґанок"), "6");
	CHECK_EQ_STR(found(db, "ганок"), "7");
	sqlite3_close(db);
}

TEST(latin_diacritics) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "Café", "naïve façade"));
	CHECK_OK(put(db, 2, "cafe", "naive facade"));
	CHECK_EQ_STR(found(db, "cafe"), "1 2");
	CHECK_EQ_STR(found(db, "café"), "1 2");
	CHECK_EQ_STR(found(db, "naive"), "1 2");
	CHECK_EQ_STR(found(db, "FAÇADE"), "1 2");
	// a stress mark is dropped too
	CHECK_OK(put(db, 3, "", "за́мок"));
	CHECK_EQ_STR(found(db, "замок"), "3");
	CHECK_EQ_STR(found(db, "замо́к"), "3");
	sqlite3_close(db);
}

TEST(nfd_and_nfc) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, NFD_Y "од", "Ки" NFD_YI "в"));
	CHECK_OK(put(db, 2, "йод", "Київ"));
	// NFC query finds NFD text and the reverse
	CHECK_EQ_STR(found(db, "йод"), "1 2");
	CHECK_EQ_STR(found(db, NFD_Y "од"), "1 2");
	CHECK_EQ_STR(found(db, "Київ"), "1 2");
	CHECK_EQ_STR(found(db, "Ки" NFD_YI "в"), "1 2");
	CHECK_EQ_STR(found(db, "иод"), "");
	CHECK_EQ_STR(found(db, "Кіїв"), "");
	sqlite3_close(db);
}

TEST(apostrophes) {
	static const char *apos[] = {"'", "’", "ʼ", "`", "´"};
	sqlite3 *db				  = open_db();
	CHECK(db);
	for (size_t i = 0; i < BRS_ARRAY_SIZE(apos); i++) {
		char body[128];
		snprintf(body, sizeof body, "свіжа м%sята і п%sять сім%sї", apos[i], apos[i], apos[i]);
		CHECK_OK(put(db, (int)i + 1, "", body));
	}
	for (size_t i = 0; i < BRS_ARRAY_SIZE(apos); i++) {
		char q[64];
		snprintf(q, sizeof q, "м%sята", apos[i]);
		CHECK_EQ_STR(found(db, q), "1 2 3 4 5");
		snprintf(q, sizeof q, "\"п%sять сім%sї\"", apos[i], apos[i]);
		CHECK_EQ_STR(found(db, q), "1 2 3 4 5");
		snprintf(q, sizeof q, "м%sя", apos[i]);
		CHECK_EQ_STR(found(db, q), "1 2 3 4 5");
		// still being typed: the apostrophe at the end is not yet between letters
		snprintf(q, sizeof q, "сім%s", apos[i]);
		CHECK_EQ_STR(found(db, q), "1 2 3 4 5");
	}
	// one word, not "м" + "ята"
	CHECK_EQ_STR(found(db, "ята"), "");
	CHECK_EQ_STR(found(db, "\"м ята\""), "");
	sqlite3_close(db);
}

TEST(prefixes) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "", "слово"));
	CHECK_OK(put(db, 2, "", "слова"));
	CHECK_OK(put(db, 3, "", "Словник"));
	CHECK_OK(put(db, 4, "", "переслово"));
	CHECK_OK(put(db, 5, "", "слон"));
	CHECK_EQ_STR(found(db, "слов"), "1 2 3");
	CHECK_EQ_STR(found(db, "СЛОВ"), "1 2 3");
	CHECK_EQ_STR(found(db, "слово"), "1");
	CHECK_EQ_STR(found(db, "сло"), "1 2 3 5");
	CHECK_EQ_STR(found(db, "сл"), "1 2 3 5");
	CHECK_EQ_STR(found(db, "с"), "1 2 3 5");
	CHECK_EQ_STR(found(db, "словники"), "");
	sqlite3_close(db);
}

TEST(all_words_required) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "кіт", "пес"));
	CHECK_OK(put(db, 2, "", "кіт і пес"));
	CHECK_OK(put(db, 3, "", "кіт"));
	CHECK_EQ_STR(found(db, "кіт пес"), "1 2");
	CHECK_EQ_STR(found(db, "пес кіт"), "1 2");
	CHECK_EQ_STR(found(db, "кіт пес миша"), "");
	sqlite3_close(db);
}

TEST(phrases) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "", "рецепт борщу з пампушками"));
	CHECK_OK(put(db, 2, "", "борщу рецепт"));
	CHECK_OK(put(db, 3, "", "рецепт смачного борщу"));
	CHECK_EQ_STR(found(db, "\"рецепт борщу\""), "1");
	CHECK_EQ_STR(found(db, "«Рецепт борщу»"), "1");
	CHECK_EQ_STR(found(db, "рецепт борщу"), "1 2 3");
	CHECK_EQ_STR(found(db, "\"рецепт бор"), "1");
	CHECK_EQ_STR(found(db, "\"рецепт бор\""), "");
	CHECK_EQ_STR(found(db, "\"борщу рецепт\" -пампушк"), "2");
	sqlite3_close(db);
}

TEST(exclusion) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "", "кіт і пес"));
	CHECK_OK(put(db, 2, "", "кіт"));
	CHECK_OK(put(db, 3, "пес", ""));
	CHECK_OK(put(db, 4, "", "кіт і миша"));
	CHECK_EQ_STR(found(db, "кіт -пес"), "2 4");
	CHECK_EQ_STR(found(db, "-пес кіт"), "2 4");
	CHECK_EQ_STR(found(db, "кіт -пес -миша"), "2");
	CHECK_EQ_STR(found(db, "кіт -кіт"), "");
	CHECK_EQ_STR(found(db, "пес -\"кіт і\""), "3");
	CHECK_EQ_STR(found(db, "кіт -"), "1 2 4");
	// exclusions alone: no hits, no error
	CHECK_EQ_STR(found(db, "-пес"), "DONE");
	CHECK_EQ_STR(found(db, "-пес -кіт"), "DONE");
	sqlite3_close(db);
}

TEST(no_injection) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "near", "this is not a drill and or"));
	CHECK_OK(put(db, 2, "title", "body: x y"));
	// operators typed by the user are plain words
	CHECK_EQ_STR(found(db, "AND"), "1");
	CHECK_EQ_STR(found(db, "OR"), "1");
	CHECK_EQ_STR(found(db, "NOT"), "1");
	CHECK_EQ_STR(found(db, "NEAR"), "1");
	CHECK_EQ_STR(found(db, "this NOT drill"), "1");
	CHECK_EQ_STR(found(db, "drill OR x"), "");
	CHECK_EQ_STR(found(db, "NEAR(this drill)"), "");
	CHECK_EQ_STR(found(db, "title:x"), "");
	CHECK_EQ_STR(found(db, "body:x"), "2");
	CHECK_EQ_STR(found(db, "{title}: x"), "2");
	CHECK_EQ_STR(found(db, "^this"), "1");
	CHECK_EQ_STR(found(db, "* this"), "1");
	CHECK_EQ_STR(found(db, "x + y"), "2");
	// none of these may be an error
	const char *evil[] = {
			"\"",
			"\"\"\"",
			"\"a\"\"b\"",
			"a\"",
			"(",
			")",
			"(a",
			"a)",
			"a OR",
			"OR a",
			"AND",
			"NOT a",
			"a NOT",
			"-",
			"--a",
			"-\"",
			"a:",
			":a",
			"{a b}: c",
			"-{title}:x",
			"a + + b",
			"NEAR(a b, 2)",
			"a*b*",
			"^",
			"'); DROP TABLE search_fts; --",
			"\\\"",
			"''",
			"%",
			"_",
			"a\x01\x02\x03",
			" a ",
			"﻿a",
	};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(evil); i++) {
		struct hits_t h;
		const int rc = query(db, evil[i], 0, &h);
		if (rc < 0)
			fprintf(stderr, "  query <%s>: %d\n", evil[i], rc);
		CHECK(rc >= 0);
	}
	CHECK_EQ_INT(count(db, "SELECT count(*) FROM search_fts"), 2);
	sqlite3_close(db);
}

TEST(empty_queries) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "кіт", "пес"));
	const char *none[] = {"", "   ", "\t\n\r", "　 ", "-", "\"\"", "*", "-кіт"};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(none); i++) {
		struct hits_t h;
		CHECK_EQ_INT(query(db, none[i], 0, &h), BRS_DONE);
		CHECK_EQ_INT(h.n, 0);
	}
	struct hits_t h;
	CHECK_EQ_INT(brs_search_query(db, NULL, 0, 0, collect, &h), BRS_DONE);
	CHECK_EQ_INT(brs_search_query(db, "a", 1, 0, NULL, NULL), BRS_ERR_INVALID);
	CHECK_EQ_INT(query(db, "a\xc3", 0, &h), BRS_ERR_INVALID);
	sqlite3_close(db);
}


/* =========================================================
 * results
 * ========================================================= */

TEST(title_ranks_higher) {
	sqlite3 *db = open_db();
	CHECK(db);
	// the same word, once each: in the body of 1 and 3, in the title of 2
	CHECK_OK(put(db, 1, "Обід", "Сьогодні борщ на обід, і завтра теж."));
	CHECK_OK(put(db, 2, "Борщ", "Сьогодні суп на обід, і завтра теж."));
	CHECK_OK(put(db, 3, "Вечеря", "Борщ, борщ і ще раз борщ на вечерю."));
	struct hits_t h;
	CHECK_EQ_INT(query(db, "борщ", 0, &h), BRS_OK);
	CHECK_EQ_INT(h.n, 3);
	CHECK_EQ_INT(h.note[0], 2);
	CHECK(h.rank[0] < h.rank[1] && h.rank[1] <= h.rank[2]);
	sqlite3_close(db);
}

TEST(snippets) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "Нотатка",
			"Перший рядок нотатки.\n\nДругий рядок,   де  є щось про кота та собаку, а далі ще багато слів, "
			"які не вміщаються в уривок, бо їх забагато для одного рядка списку нотаток у застосунку."));
	CHECK_OK(put(db, 2, "Кіт", "Короткий текст."));
	struct hits_t h;
	CHECK_EQ_INT(query(db, "кот", 0, &h), BRS_OK);
	CHECK_EQ_INT(h.n, 1);
	CHECK(strstr(h.snippet[0], "\x02кота\x03") != NULL);
	CHECK(strstr(h.snippet[0], "…") != NULL);
	CHECK(strchr(h.snippet[0], '\n') == NULL);
	CHECK(strstr(h.snippet[0], "  ") == NULL);
	CHECK(strstr(h.snippet[0], "рядок, де є") != NULL);
	// several matches are all marked
	CHECK_EQ_INT(query(db, "кота собак", 0, &h), BRS_OK);
	CHECK(strstr(h.snippet[0], "\x02кота\x03 та \x02собаку\x03") != NULL);
	// a match in the title only: the start of the body, nothing marked
	CHECK_EQ_INT(query(db, "кіт", 0, &h), BRS_OK);
	CHECK_EQ_INT(h.n, 1);
	CHECK_EQ_STR(h.snippet[0], "Короткий текст.");
	// the snippet shows the normalized text
	CHECK_OK(put(db, 3, "", "м'ята"));
	CHECK_EQ_INT(query(db, "мята", 0, &h), BRS_OK);
	CHECK_EQ_INT(h.n, 0);
	CHECK_EQ_INT(query(db, "м'ята", 0, &h), BRS_OK);
	CHECK_EQ_STR(h.snippet[0], "\x02мʼята\x03");
	// markers and NULs in the note itself are spaces
	const brs_id_t id = note_id(4);
	CHECK_OK(brs_search_index(db, &id, "", 0,
			"a\x02липа\x03"
			"b\0c",
			14));
	CHECK_EQ_INT(query(db, "липа", 0, &h), BRS_OK);
	CHECK_EQ_INT(h.n, 1);
	CHECK_EQ_STR(h.snippet[0], "a \x02липа\x03 b c");
	sqlite3_close(db);
}

TEST(limit_and_stop) {
	sqlite3 *db = open_db();
	CHECK(db);
	for (int i = 1; i <= 10; i++)
		CHECK_OK(put(db, i, "", "спільне слово"));
	struct hits_t h;
	CHECK_EQ_INT(query(db, "спільне", 3, &h), BRS_OK);
	CHECK_EQ_INT(h.n, 3);
	CHECK_EQ_INT(query(db, "спільне", 0, &h), BRS_OK);
	CHECK_EQ_INT(h.n, 10);
	memset(&h, 0, sizeof h);
	h.stop_after = 2;
	CHECK_EQ_INT(brs_search_query(db, "слово", strlen("слово"), 0, collect, &h), 7);
	CHECK_EQ_INT(h.n, 2);
	sqlite3_close(db);
}

TEST(replace_and_remove) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "alpha", "one"));
	CHECK_OK(put(db, 2, "gamma", "three"));
	CHECK_OK(put(db, 1, "beta", "two"));
	CHECK_EQ_STR(found(db, "alpha"), "");
	CHECK_EQ_STR(found(db, "one"), "");
	CHECK_EQ_STR(found(db, "beta"), "1");
	CHECK_EQ_STR(found(db, "two"), "1");
	CHECK_EQ_INT(count(db, "SELECT count(*) FROM search_fts"), 2);
	CHECK_EQ_INT(count(db, "SELECT count(*) FROM search_note"), 2);
	// the id is stored as 32 hex digits
	CHECK_EQ_INT(count(db, "SELECT count(*) FROM search_fts WHERE note_id = 'a0a1a2a3a4a5a6a7a8a9aaabacadae01'"), 1);
	CHECK_OK(del(db, 1));
	CHECK_EQ_STR(found(db, "beta"), "");
	CHECK_EQ_STR(found(db, "gamma"), "2");
	CHECK_EQ_INT(count(db, "SELECT count(*) FROM search_fts"), 1);
	CHECK_EQ_INT(count(db, "SELECT count(*) FROM search_note"), 1);
	// removing what is not there is fine
	CHECK_EQ_INT(del(db, 1), BRS_OK);
	CHECK_EQ_INT(del(db, 9), BRS_OK);
	// and the note can come back
	CHECK_OK(put(db, 1, "delta", ""));
	CHECK_EQ_STR(found(db, "delta gamma"), "");
	CHECK_EQ_STR(found(db, "delta"), "1");
	// empty texts and NULL with length 0
	const brs_id_t id = note_id(3);
	CHECK_OK(brs_search_index(db, &id, NULL, 0, NULL, 0));
	CHECK_EQ_INT(count(db, "SELECT count(*) FROM search_fts WHERE title = '' AND body = ''"), 1);
	CHECK_EQ_INT(brs_search_index(db, &id, NULL, 1, NULL, 0), BRS_ERR_INVALID);
	// invalid UTF-8 is refused and changes nothing
	CHECK_EQ_INT(brs_search_index(db, &id, "x", 1, "\xff", 1), BRS_ERR_INVALID);
	CHECK_EQ_INT(count(db, "SELECT count(*) FROM search_fts"), 3);
	sqlite3_close(db);
}

TEST(inside_caller_transaction) {
	sqlite3 *db = open_db();
	CHECK(db);
	CHECK_OK(put(db, 1, "kept", ""));
	CHECK(sqlite3_exec(db, "BEGIN", NULL, NULL, NULL) == SQLITE_OK);
	CHECK_OK(put(db, 2, "dropped", ""));
	CHECK_OK(del(db, 1));
	CHECK(sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL) == SQLITE_OK);
	CHECK_EQ_STR(found(db, "kept"), "1");
	CHECK_EQ_STR(found(db, "dropped"), "");
	sqlite3_close(db);
}


/* =========================================================
 * random queries
 * ========================================================= */

// code points that stress the parser, the normalization and the tokenizer
static uint32_t random_cp(uint64_t *s) {
	static const uint32_t special[] = {'"', '*', '^', ':', '(', ')', '-', '+', '{', '}', ',', '\'', '`', ' ', '\t', '\n', 0, 1, 0x7f,
			0x00a0, 0x00ab, 0x00b4, 0x00bb, 0x02bc, 0x0301, 0x0306, 0x0308, 0x200b, 0x2019, 0x201c, 0x201d, 0x201e, 0x2028, 0x3000, 0xfeff,
			0xff02, 0xfffd, 0xe000, 0x1e030, 0x1f600, 0x10ffff};
	switch (test_rand(s) % 8) {
	case 0:
		return special[test_rand(s) % BRS_ARRAY_SIZE(special)];
	case 1:
	case 2:
		return 0x0400 + (uint32_t)(test_rand(s) % 0x100); // Cyrillic
	case 3:
		return 0x20 + (uint32_t)(test_rand(s) % 0x5f); // printable ASCII
	case 4:
		return 0x0300 + (uint32_t)(test_rand(s) % 0x70); // combining marks
	case 5:
		return (uint32_t)(test_rand(s) % 0x10000); // anything in the BMP
	default: {
		const uint32_t cp = (uint32_t)(test_rand(s) % 0x110000);
		return cp >= 0xd800 && cp < 0xe000 ? 'x' : cp;
	}
	}
}

static size_t random_text(uint64_t *s, char *out, size_t cap) {
	static const char *words[] = {"AND", "OR", "NOT", "NEAR(", "NEAR", "title:", "body:", "{title body}:", "\"", "-", "*", "^", "м'ята",
			"кіт", "слов", "й", "ї"};
	const size_t n			   = test_rand(s) % 24;
	size_t len				   = 0;
	for (size_t i = 0; i < n; i++) {
		if (test_rand(s) % 4 == 0) {
			const char *w  = words[test_rand(s) % BRS_ARRAY_SIZE(words)];
			const size_t l = strlen(w);
			if (len + l + 1 >= cap)
				break;
			memcpy(out + len, w, l);
			len += l;
			if (test_rand(s) % 2)
				out[len++] = ' ';
			continue;
		}
		uint8_t enc[BRS_UTF8_MAX];
		const size_t l = brs_utf8_encode(random_cp(s), enc);
		if (len + l >= cap)
			break;
		memcpy(out + len, enc, l);
		len += l;
	}
	return len;
}

static void print_hex(const char *what, const char *s, size_t len) {
	fprintf(stderr, "  %s:", what);
	for (size_t i = 0; i < len; i++)
		fprintf(stderr, " %02x", (unsigned char)s[i]);
	fputc('\n', stderr);
}

TEST(random_queries) {
	const uint64_t seed = test_seed(0x5ea4c4);
	uint64_t s			= seed | 1;
	sqlite3 *db			= open_db();
	CHECK(db);
	char text[512], body[512];
	for (int i = 0; i < 64; i++) {
		const size_t tl	  = random_text(&s, text, sizeof text);
		const size_t bl	  = random_text(&s, body, sizeof body);
		const brs_id_t id = note_id(i);
		const int rc	  = brs_search_index(db, &id, text, tl, body, bl);
		if (rc < 0) {
			fprintf(stderr, "  seed %#llx: index: %d\n", (unsigned long long)seed, rc);
			print_hex("title", text, tl);
			print_hex("body", body, bl);
		}
		CHECK_OK(rc);
	}
	CHECK_OK(put(db, 100, "кіт", "м'ята AND слово"));
	size_t hits = 0;
	for (int i = 0; i < 10000; i++) {
		const size_t len = random_text(&s, text, sizeof text);
		struct hits_t h;
		memset(&h, 0, sizeof h);
		const int rc = brs_search_query(db, text, len, 10, collect, &h);
		if (rc < 0) {
			fprintf(stderr, "  seed %#llx, query %d: %d (%s)\n", (unsigned long long)seed, i, rc, sqlite3_errmsg(db));
			print_hex("query", text, len);
		}
		CHECK(rc == BRS_OK || rc == BRS_DONE);
		hits += h.n;
		for (size_t j = 0; j < h.n && j < 64; j++)
			CHECK(h.note[j] >= 0 && brs_utf8_valid(h.snippet[j], strlen(h.snippet[j])));
	}
	fprintf(stderr, "  %zu hits\n", hits);
	sqlite3_close(db);
}

int main(void) {
	RUN(init_creates_once);
	RUN(init_rebuilds_other_definition);
	RUN(init_inside_transaction);
	RUN(match_expressions);
	RUN(match_appends);
	RUN(match_term_limit);
	RUN(case_folding);
	RUN(distinct_letters);
	RUN(latin_diacritics);
	RUN(nfd_and_nfc);
	RUN(apostrophes);
	RUN(prefixes);
	RUN(all_words_required);
	RUN(phrases);
	RUN(exclusion);
	RUN(no_injection);
	RUN(empty_queries);
	RUN(title_ranks_higher);
	RUN(snippets);
	RUN(limit_and_stop);
	RUN(replace_and_remove);
	RUN(inside_caller_transaction);
	RUN(random_queries);
	return test_summary();
}
