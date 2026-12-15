#include "test.h"
#include "transport/transport_int.h"


/* =========================================================
 * the XML reader and the list parsers of S3 and WebDAV, and the ETag and path helpers
 * ========================================================= */

struct got_t {
	brs_buf_t names; // "name|dir|size|etag\n" per entry
	int n;
	int fail_at; // return an error at this entry (1-based), 0: never
};

static int collect(void *arg, const char *name, size_t len, bool dir, uint64_t size, const char *etag, size_t etag_len) {
	struct got_t *g = arg;
	if (++g->n == g->fail_at)
		return BRS_ERR_NOMEM;
	return brs_buf_printf(&g->names, "%.*s|%d|%llu|%.*s\n", (int)len, name, dir, (unsigned long long)size, (int)etag_len, etag ? etag : "");
}

static int s3_parse(const char *xml, struct got_t *g, bool *truncated, brs_buf_t *token) {
	brs_buf_reset(&g->names);
	g->n = 0;
	return brs_s3_list_parse(xml, strlen(xml), collect, g, truncated, token);
}

static int dav_parse(const char *xml, struct got_t *g) {
	brs_buf_reset(&g->names);
	g->n		 = 0;
	const int rc = brs_dav_list_parse(xml, strlen(xml), collect, g);
	brs_buf_cstr(&g->names);
	return rc;
}

static const char s3_page[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
							  "<ListBucketResult xmlns=\"http://s3.amazonaws.com/doc/2006-03-01/\">\n"
							  "  <Name>bkt</Name><Prefix>pre/v1/</Prefix><Delimiter>/</Delimiter>\n"
							  "  <IsTruncated>true</IsTruncated>\n"
							  "  <CommonPrefixes><Prefix>pre/v1/d/</Prefix></CommonPrefixes>\n"
							  "  <Contents><Key>pre/v1/a&amp;b&#x2F;c&#46;d</Key><LastModified>2026-12-15T23:15:56.655Z</LastModified>"
							  "<ETag>&#34;13e9703b98119eb32d278580cca71c07&#34;</ETag><Size>6</Size>"
							  "<StorageClass>STANDARD</StorageClass></Contents>\n"
							  "  <Contents><Key><![CDATA[pre/v1/keycheck]]></Key><ETag>&quot;ab&quot;</ETag><Size> 42 </Size>"
							  "<Owner><ID>x</ID></Owner></Contents>\n"
							  "  <!-- a comment <Contents> -->\n"
							  "  <KeyCount>3</KeyCount><NextContinuationToken>YS9i+Lw==</NextContinuationToken>\n"
							  "</ListBucketResult>\n";

TEST(s3_list_page) {
	struct got_t g	= {0};
	brs_buf_t token = BRS_BUF_INIT;
	bool truncated	= false;
	CHECK_OK(s3_parse(s3_page, &g, &truncated, &token));
	CHECK(truncated);
	CHECK_EQ_STR((const char *)token.data, "YS9i+Lw==");
	CHECK_OK(brs_buf_cstr(&g.names));
	CHECK_EQ_STR((const char *)g.names.data, "pre/v1/d/|1|0|\n"
											 "pre/v1/a&b/c.d|0|6|\"13e9703b98119eb32d278580cca71c07\"\n"
											 "pre/v1/keycheck|0|42|\"ab\"\n");

	// the last page: no token, not truncated
	const char *last = "<ListBucketResult><IsTruncated>false</IsTruncated></ListBucketResult>";
	CHECK_OK(s3_parse(last, &g, &truncated, &token));
	CHECK(!truncated);
	CHECK_EQ_INT(token.len, 0);
	CHECK_EQ_INT(g.n, 0);

	// a callback error stops the walk
	g.fail_at = 2;
	CHECK_EQ_INT(s3_parse(s3_page, &g, &truncated, &token), BRS_ERR_NOMEM);
	brs_buf_free(&g.names);
	brs_buf_free(&token);
}

TEST(s3_list_malformed) {
	static const char *const bad[] = {
			"",
			"<Error><Code>AccessDenied</Code></Error>",
			"<ListBucketResult><Contents><Size>1</Size></Contents></ListBucketResult>",				 // no key
			"<ListBucketResult><Contents><Key>a</Key><Size>x1</Size></Contents></ListBucketResult>", // bad size
			"<ListBucketResult><Contents><Key>a</Key><Size>99999999999999999999999</Size></Contents></ListBucketResult>",
			"<ListBucketResult><Contents><Key>a&bogus;</Key></Contents></ListBucketResult>",
			"<ListBucketResult><Contents><Key>a&#0;</Key></Contents></ListBucketResult>",
			"<ListBucketResult><Contents><Key>a&#xD800;</Key></Contents></ListBucketResult>",
			"<ListBucketResult><Contents><Key>a&#x110000;</Key></Contents></ListBucketResult>",
			"<ListBucketResult><Contents><Key>a</Contents></Key></ListBucketResult>",
			"<ListBucketResult><Contents><Key>a</Key></Contents>",
			"<ListBucketResult></ListBucketResult><ListBucketResult></ListBucketResult>",
			"<!DOCTYPE x [<!ENTITY e \"boom\">]><ListBucketResult></ListBucketResult>",
			"text<ListBucketResult></ListBucketResult>",
			"<ListBucketResult attr=unquoted></ListBucketResult>",
			"<ListBucketResult><![CDATA[never closed</ListBucketResult>",
			"<ListBucketResult><!-- never closed</ListBucketResult>",
			"<ListBucketResult><?pi never closed</ListBucketResult>",
			"< ListBucketResult></ListBucketResult>",
			"<ListBucketResult/ ></ListBucketResult>",
			NULL,
	};
	struct got_t g	= {0};
	brs_buf_t token = BRS_BUF_INIT;
	bool truncated;
	for (size_t i = 0; bad[i]; i++) {
		const int rc = s3_parse(bad[i], &g, &truncated, &token);
		if (rc != BRS_ERR_CORRUPT)
			fprintf(stderr, "  case %zu: %d\n", i, rc);
		CHECK_EQ_INT(rc, BRS_ERR_CORRUPT);
	}
	// nesting deeper than the reader's stack
	brs_buf_t deep = BRS_BUF_INIT;
	CHECK_OK(brs_buf_printf(&deep, "<ListBucketResult>"));
	for (int i = 0; i < BRS_XML_DEPTH + 2; i++)
		CHECK_OK(brs_buf_printf(&deep, "<a>"));
	CHECK_OK(brs_buf_cstr(&deep));
	CHECK_EQ_INT(s3_parse((const char *)deep.data, &g, &truncated, &token), BRS_ERR_CORRUPT);
	brs_buf_free(&deep);
	brs_buf_free(&g.names);
	brs_buf_free(&token);
}

TEST(xml_tokens) {
	const char *doc = "<?xml version='1.0'?><!-- c --><a:root xmlns:a=\"u\" b='x>y'><a:e/><f>t&lt;1<![CDATA[<&>]]></f></a:root>";
	struct brs_xml_t x;
	brs_xml_init(&x, doc, strlen(doc));
	CHECK_EQ_INT(brs_xml_next(&x), BRS_XML_START);
	CHECK(brs_xml_is(&x, "root"));
	CHECK_EQ_INT(brs_xml_next(&x), BRS_XML_START);
	CHECK(brs_xml_is(&x, "e"));
	CHECK_EQ_INT(brs_xml_next(&x), BRS_XML_END);
	CHECK(brs_xml_is(&x, "e"));
	CHECK_EQ_INT(brs_xml_next(&x), BRS_XML_START);
	CHECK(brs_xml_is(&x, "f"));
	CHECK_EQ_INT(brs_xml_next(&x), BRS_XML_TEXT);
	CHECK_EQ_MEM(x.s, x.len, "t&lt;1");
	brs_buf_t dec = BRS_BUF_INIT;
	CHECK_OK(brs_xml_decode(&dec, x.s, x.len));
	CHECK_EQ_MEM(dec.data, dec.len, "t<1");
	CHECK_EQ_INT(brs_xml_next(&x), BRS_XML_CDATA);
	CHECK_EQ_MEM(x.s, x.len, "<&>");
	CHECK_EQ_INT(brs_xml_next(&x), BRS_XML_END);
	CHECK_EQ_INT(brs_xml_next(&x), BRS_XML_END);
	CHECK(brs_xml_is(&x, "root"));
	CHECK_EQ_INT(brs_xml_next(&x), BRS_XML_EOF);
	CHECK_EQ_INT(brs_xml_next(&x), BRS_XML_EOF);

	// every entity form, and a multi-byte code point
	brs_buf_reset(&dec);
	const char *ent = "&lt;&gt;&amp;&quot;&apos;&#65;&#x42;&#x430;&#128512;";
	CHECK_OK(brs_xml_decode(&dec, ent, strlen(ent)));
	CHECK_EQ_MEM(dec.data, dec.len, "<>&\"'AB\xd0\xb0\xf0\x9f\x98\x80");
	static const char *const bad_ent[] = {"&", "&lt", "&#;", "&#x;", "&#12a;", "&verylongentityname;", "&#99999999999;", NULL};
	for (size_t i = 0; bad_ent[i]; i++) {
		brs_buf_reset(&dec);
		CHECK_EQ_INT(brs_xml_decode(&dec, bad_ent[i], strlen(bad_ent[i])), BRS_ERR_CORRUPT);
	}
	brs_buf_free(&dec);
}

// rclone serve webdav
static const char dav_rclone[] =
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?><D:multistatus xmlns:D=\"DAV:\">"
		"<D:response><D:href>/root/v1/</D:href><D:propstat><D:prop><D:displayname>v1</D:displayname>"
		"<D:resourcetype><D:collection xmlns:D=\"DAV:\"/></D:resourcetype></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat>"
		"</D:response>"
		"<D:response><D:href>/root/v1/keycheck</D:href><D:propstat><D:prop><D:resourcetype></D:resourcetype>"
		"<D:getetag>\"18f190779136c0383\"</D:getetag><D:getcontentlength>3</D:getcontentlength></D:prop>"
		"<D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>"
		"<D:response><D:href>/root/v1/d/</D:href><D:propstat><D:prop>"
		"<D:resourcetype><D:collection/></D:resourcetype></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>"
		"</D:multistatus>";

// Nextcloud-like: other prefix, full URLs, percent-encoding, a 404 propstat, a failed response
static const char dav_nextcloud[] =
		"<?xml version=\"1.0\"?>\n"
		"<d:multistatus xmlns:d=\"DAV:\" xmlns:s=\"http://sabredav.org/ns\" xmlns:oc=\"http://owncloud.org/ns\">\n"
		" <d:response><d:href>https://cloud.example/remote.php/dav/files/u/My%20Notes/v1/</d:href>\n"
		"  <d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype><d:getetag>&quot;6a&quot;</d:getetag>"
		"</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat>\n"
		"  <d:propstat><d:prop><d:getcontentlength/></d:prop><d:status>HTTP/1.1 404 Not Found</d:status></d:propstat>\n"
		" </d:response>\n"
		" <d:response><d:href>/remote.php/dav/files/u/My%20Notes/v1/b%2dx</d:href>\n"
		"  <d:propstat><d:prop><d:resourcetype/><d:getcontentlength>1024</d:getcontentlength>"
		"<d:getetag>\"e1\"</d:getetag></d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat>\n"
		"  <d:propstat><d:prop><d:getetag>\"wrong\"</d:getetag></d:prop>"
		"<d:status>HTTP/1.1 404 Not Found</d:status></d:propstat>\n"
		" </d:response>\n"
		" <d:response><d:href>/remote.php/dav/files/u/My%20Notes/v1/gone</d:href>"
		"<d:status>HTTP/1.1 404 Not Found</d:status></d:response>\n"
		"</d:multistatus>\n";

TEST(dav_list) {
	struct got_t g = {0};
	CHECK_OK(dav_parse(dav_rclone, &g));
	CHECK_EQ_STR((const char *)g.names.data, "/root/v1/|1|0|\n"
											 "/root/v1/keycheck|0|3|\"18f190779136c0383\"\n"
											 "/root/v1/d/|1|0|\n");
	CHECK_OK(dav_parse(dav_nextcloud, &g));
	CHECK_EQ_STR((const char *)g.names.data, "/remote.php/dav/files/u/My Notes/v1/|1|0|\"6a\"\n"
											 "/remote.php/dav/files/u/My Notes/v1/b-x|0|1024|\"e1\"\n");

	static const char *const bad[] = {
			"<multistatus><response><propstat></propstat></response></multistatus>", // no href
			"<multistatus><response><href>/a%zz</href></response></multistatus>",
			"<multistatus><response><href>/a</href><propstat><prop><getcontentlength>-1</getcontentlength></prop></propstat></response>"
			"</multistatus>",
			"<html><body>Login</body></html>",
			"<multistatus><response><href>/a</href></response>",
			NULL,
	};
	for (size_t i = 0; bad[i]; i++)
		CHECK_EQ_INT(dav_parse(bad[i], &g), BRS_ERR_CORRUPT);
	brs_buf_free(&g.names);
}

// random damage to the samples: any result but a crash (ASan watches)
TEST(fuzz_lists) {
	uint64_t seed = test_seed(0x5eed);
	fprintf(stderr, "  seed %llu\n", (unsigned long long)seed);
	const char *const samples[] = {s3_page, dav_rclone, dav_nextcloud};
	struct got_t g				= {0};
	brs_buf_t token = BRS_BUF_INIT, doc = BRS_BUF_INIT;
	bool truncated;
	for (int round = 0; round < 20000; round++) {
		const char *src = samples[round % 3];
		brs_buf_reset(&doc);
		CHECK_OK(brs_buf_append(&doc, src, strlen(src)));
		const int edits = 1 + (int)(test_rand(&seed) % 4);
		for (int e = 0; e < edits && doc.len; e++) {
			const size_t at = test_rand(&seed) % doc.len;
			switch (test_rand(&seed) % 3) {
			case 0: // flip a byte to something XML cares about
				doc.data[at] = (uint8_t)"<>&;/\"'![]#x0"[test_rand(&seed) % 13];
				break;
			case 1: // cut the rest
				doc.len = at;
				break;
			default: // drop a byte
				memmove(doc.data + at, doc.data + at + 1, doc.len - at - 1);
				doc.len--;
				break;
			}
		}
		brs_buf_reset(&g.names);
		brs_s3_list_parse((const char *)doc.data, doc.len, collect, &g, &truncated, &token);
		brs_buf_reset(&g.names);
		brs_dav_list_parse((const char *)doc.data, doc.len, collect, &g);
	}
	brs_buf_free(&g.names);
	brs_buf_free(&token);
	brs_buf_free(&doc);
}

TEST(etags) {
	brs_buf_t b = BRS_BUF_INIT;
	CHECK_OK(brs_etag_norm(&b, " \"abc\"\r\n", 8));
	CHECK_EQ_STR((const char *)b.data, "abc");
	brs_buf_reset(&b);
	CHECK_OK(brs_etag_norm(&b, "W/\"w1\"", 6));
	CHECK_EQ_STR((const char *)b.data, "W/w1");
	brs_buf_reset(&b);
	CHECK_OK(brs_etag_norm(&b, "plain", 5));
	CHECK_EQ_STR((const char *)b.data, "plain");
	brs_buf_reset(&b);
	CHECK_OK(brs_etag_header(&b, "abc"));
	CHECK_EQ_STR((const char *)b.data, "\"abc\"");
	brs_buf_reset(&b);
	CHECK_OK(brs_etag_header(&b, "W/w1"));
	CHECK_EQ_STR((const char *)b.data, "W/\"w1\"");
	brs_buf_reset(&b);
	CHECK_OK(brs_etag_header(&b, "\"q\""));
	CHECK_EQ_STR((const char *)b.data, "\"q\"");
	CHECK(brs_etag_match("abc", "\"abc\""));
	CHECK(brs_etag_match("W/abc", "abc"));
	CHECK(!brs_etag_match("abc", "abd"));
	CHECK(!brs_etag_match("", ""));
	CHECK(!brs_etag_match(NULL, "a"));
	brs_buf_free(&b);
}

TEST(paths) {
	CHECK(brs_path_valid("v1/keycheck", false));
	CHECK(brs_path_valid("v1/d/0123456789abcdef/s/12", false));
	CHECK(brs_path_valid("a.b/c_d-e", false));
	CHECK(brs_path_valid("", true));
	CHECK(brs_path_valid("v1/d/", true));
	CHECK(!brs_path_valid("", false));
	CHECK(!brs_path_valid("v1/", false));
	CHECK(!brs_path_valid("v1", true));
	CHECK(!brs_path_valid("a..b", false));
	CHECK(!brs_path_valid("...", false));
	CHECK(!brs_path_valid("a/../b", false));
	CHECK(!brs_path_valid(".", false));
	CHECK(!brs_path_valid("/", true));
	CHECK(!brs_path_valid(NULL, false));
	size_t len		= 0;
	const char *tag = brs_notify_tag("v1/d/0123abcd/", &len);
	CHECK_EQ_MEM(tag, len, "0123abcd");
	tag = brs_notify_tag("v1/d/0123abcd/manifest", &len);
	CHECK_EQ_MEM(tag, len, "0123abcd");
	tag = brs_notify_tag("deadbeef", &len);
	CHECK_EQ_MEM(tag, len, "deadbeef");
	char long_tag[80];
	memset(long_tag, 'a', 65);
	long_tag[65] = 0;
	CHECK(brs_notify_tag(long_tag, NULL) == NULL);
	long_tag[64] = 0;
	CHECK(brs_notify_tag(long_tag, NULL) != NULL);
}

TEST(percent_decoding) {
	brs_buf_t b = BRS_BUF_INIT;
	CHECK_OK(brs_pct_decode(&b, "a%20b%2Fc+d", 11));
	CHECK_EQ_STR((const char *)b.data, "a b/c+d");
	brs_buf_reset(&b);
	CHECK_EQ_INT(brs_pct_decode(&b, "a%2", 3), BRS_ERR_CORRUPT);
	brs_buf_reset(&b);
	CHECK_EQ_INT(brs_pct_decode(&b, "a%g0", 4), BRS_ERR_CORRUPT);
	brs_buf_free(&b);
}

int main(void) {
	RUN(s3_list_page);
	RUN(s3_list_malformed);
	RUN(xml_tokens);
	RUN(dav_list);
	RUN(fuzz_lists);
	RUN(etags);
	RUN(paths);
	RUN(percent_decoding);
	return test_summary();
}
