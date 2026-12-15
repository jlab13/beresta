#include "search/norm.h"
#include "test.h"

// NFD forms: и + breve, і + diaeresis, И + breve
#define NFD_Y "й"
#define NFD_YI "ї"
#define NFD_CAP_Y "Й"

typedef int (*norm_fn)(const char *, size_t, brs_buf_t *);

// fn(s) as a C string in a static buffer, "<err N>" on an error
static const char *norm(norm_fn fn, const char *s) {
	static char res[4][256];
	static int slot;
	char *r		 = res[slot++ % 4];
	brs_buf_t b	 = BRS_BUF_INIT;
	const int rc = fn(s, strlen(s), &b);
	if (rc < 0)
		snprintf(r, 256, "<err %d>", rc);
	else
		snprintf(r, 256, "%.*s", (int)b.len, b.data ? (const char *)b.data : "");
	brs_buf_free(&b);
	return r;
}

TEST(nfc_composes) {
	CHECK_EQ_STR(norm(brs_norm_nfc, NFD_Y "од"), "йод");
	CHECK_EQ_STR(norm(brs_norm_nfc, "Ки" NFD_YI "в"), "Київ");
	CHECK_EQ_STR(norm(brs_norm_nfc, "йод Київ"), "йод Київ");
	CHECK_EQ_STR(norm(brs_norm_nfc, "plain ASCII, 'quoted'"), "plain ASCII, 'quoted'");
	CHECK_EQ_STR(norm(brs_norm_nfc, "café"), "café");
	CHECK_EQ_STR(norm(brs_norm_nfc, ""), "");
	// a stress mark has no precomposed Cyrillic form and stays combining
	CHECK_EQ_STR(norm(brs_norm_nfc, "за́мок"), "за́мок");
}

TEST(nfc_appends_and_rejects) {
	brs_buf_t b = BRS_BUF_INIT;
	CHECK_OK(brs_buf_append(&b, "x", 1));
	CHECK_OK(brs_norm_nfc(NFD_Y, strlen(NFD_Y), &b));
	CHECK_EQ_MEM(b.data, b.len, "xй");
	// invalid UTF-8 (a lone continuation byte, an overlong form, a surrogate) leaves out as it was
	CHECK_EQ_INT(brs_norm_nfc("a\x80", 2, &b), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_norm_fold("\xc0\xaf", 2, &b), BRS_ERR_INVALID);
	CHECK_EQ_INT(brs_norm_search("\xed\xa0\x80", 3, &b), BRS_ERR_INVALID);
	CHECK_EQ_MEM(b.data, b.len, "xй");
	CHECK_EQ_INT(brs_norm_nfc(NULL, 1, &b), BRS_ERR_INVALID);
	CHECK_OK(brs_norm_nfc(NULL, 0, &b));
	// a NUL is a character, not the end
	CHECK_OK(brs_norm_nfc("a\0" NFD_Y, 1 + 1 + strlen(NFD_Y), &b));
	CHECK(b.len == strlen("xй") + 2 + strlen("й") && memcmp(b.data + strlen("xй"), "a\0й", 4) == 0);
	brs_buf_free(&b);
}

TEST(fold_equalities) {
	const char *work[] = {"Робота", "робота", "РОБОТА", "РоБоТа"};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(work); i++)
		CHECK_EQ_STR(norm(brs_norm_fold, work[i]), "робота");
	// the letters the user checked: Ґ Ї Є І fold to their own lower case, not to Г И Е I
	CHECK_EQ_STR(norm(brs_norm_fold, "ҐАНОК ЇЖАК ЄНОТ ІВАН"), "ґанок їжак єнот іван");
	// NFD and NFC, upper and lower case all give the precomposed lower case
	CHECK_EQ_STR(norm(brs_norm_fold, NFD_CAP_Y "ОД"), "йод");
	CHECK_EQ_STR(norm(brs_norm_fold, "Йод"), "йод");
	CHECK_EQ_STR(norm(brs_norm_fold, NFD_Y "од"), "йод");
	CHECK_EQ_STR(norm(brs_norm_fold, "Ки" NFD_YI "в"), "київ");
	CHECK_EQ_STR(norm(brs_norm_fold, "КИЇВ"), "київ");
	// case folding, not diacritic folding: й is not и, ї is not і
	CHECK(strcmp(norm(brs_norm_fold, "йод"), norm(brs_norm_fold, "иод")) != 0);
	CHECK(strcmp(norm(brs_norm_fold, "Їжак"), norm(brs_norm_fold, "іжак")) != 0);
	// full case folding
	CHECK_EQ_STR(norm(brs_norm_fold, "Straße"), "strasse");
	CHECK_EQ_STR(norm(brs_norm_fold, "STRASSE"), "strasse");
	CHECK_EQ_STR(norm(brs_norm_fold, "#Тег_1"), "#тег_1");
}

TEST(search_apostrophes) {
	// every apostrophe between two letters becomes U+02BC
	const char *forms[] = {"м'ята", "м’ята", "мʼята", "м`ята", "м´ята"};
	for (size_t i = 0; i < BRS_ARRAY_SIZE(forms); i++)
		CHECK_EQ_STR(norm(brs_norm_search, forms[i]), "мʼята");
	CHECK_EQ_STR(norm(brs_norm_search, "п'ять м’ята сім'я"), "пʼять мʼята сімʼя");
	CHECK_EQ_STR(norm(brs_norm_search, "don't"), "donʼt");
	// after NFC: з + апостроф + ї in NFD
	CHECK_EQ_STR(norm(brs_norm_search, "з'" NFD_YI "зд"), "зʼїзд");
	// a stress mark after the letter before it does not matter
	CHECK_EQ_STR(norm(brs_norm_search, "о́'я"), "о́ʼя");
	// not between letters: quotes, digits, doubled apostrophes stay; a ʼ at an edge becomes '
	CHECK_EQ_STR(norm(brs_norm_search, "'слово'"), "'слово'");
	CHECK_EQ_STR(norm(brs_norm_search, "’слово’"), "’слово’");
	CHECK_EQ_STR(norm(brs_norm_search, "ʼсловоʼ"), "'слово'");
	CHECK_EQ_STR(norm(brs_norm_search, "5'6 a'5 5'a"), "5'6 a'5 5'a");
	CHECK_EQ_STR(norm(brs_norm_search, "м''ята"), "м''ята");
	CHECK_EQ_STR(norm(brs_norm_search, "мʼʼята"), "м''ята");
	CHECK_EQ_STR(norm(brs_norm_search, "'"), "'");
	CHECK_EQ_STR(norm(brs_norm_search, "ʼ"), "'");
	CHECK_EQ_STR(norm(brs_norm_search, "м'"), "м'");
	CHECK_EQ_STR(norm(brs_norm_search, ""), "");
	// NFC first
	CHECK_EQ_STR(norm(brs_norm_search, NFD_Y "од"), "йод");
}

int main(void) {
	RUN(nfc_composes);
	RUN(nfc_appends_and_rejects);
	RUN(fold_equalities);
	RUN(search_apostrophes);
	return test_summary();
}
