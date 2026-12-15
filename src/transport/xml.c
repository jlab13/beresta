#include <string.h>

#include "transport/transport_int.h"
#include "util/utf8.h"


/* =========================================================
 * XML tokenizer
 *
 * The list responses of S3 and WebDAV are small and regular, but they come from the network:
 * every step is bounded by the end of the input, nesting is limited and checked, and anything
 * outside the subset (a DOCTYPE, which could declare entities) is rejected, not guessed at.
 * ========================================================= */

static const char *find(const char *p, const char *end, const char *needle) {
	const size_t n = strlen(needle);
	for (; (size_t)(end - p) >= n; p++)
		if (*p == needle[0] && memcmp(p, needle, n) == 0)
			return p;
	return NULL;
}

static bool starts(const char *p, const char *end, const char *s) {
	const size_t n = strlen(s);
	return (size_t)(end - p) >= n && memcmp(p, s, n) == 0;
}

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static bool is_name_char(char c) { return !is_space(c) && c != '/' && c != '>' && c != '<' && c != '=' && c != '"' && c != '\''; }

void brs_xml_init(struct brs_xml_t *x, const char *data, size_t len) {
	memset(x, 0, sizeof *x);
	x->p   = data;
	x->end = data + len;
}

static int xml_fail(struct brs_xml_t *x) {
	x->err = BRS_ERR_CORRUPT;
	return x->err;
}

// the local name (after the namespace prefix) of a qualified name
static void local_name(const char *s, size_t len, const char **ls, size_t *llen) {
	const char *colon = NULL;
	for (size_t i = 0; i < len; i++)
		if (s[i] == ':')
			colon = s + i;
	*ls	  = colon ? colon + 1 : s;
	*llen = colon ? len - (size_t)(colon + 1 - s) : len;
}

static void skip_space(struct brs_xml_t *x) {
	while (x->p < x->end && is_space(*x->p))
		x->p++;
}

static int xml_end_tag(struct brs_xml_t *x) {
	x->p += 2;
	const char *name = x->p;
	while (x->p < x->end && is_name_char(*x->p))
		x->p++;
	const size_t len = (size_t)(x->p - name);
	skip_space(x);
	if (len == 0 || x->p >= x->end || *x->p != '>' || x->depth == 0)
		return xml_fail(x);
	x->p++;
	x->depth--;
	if (x->stack[x->depth].len != len || memcmp(x->stack[x->depth].name, name, len) != 0)
		return xml_fail(x);
	local_name(name, len, &x->s, &x->len);
	return BRS_XML_END;
}

static int xml_start_tag(struct brs_xml_t *x) {
	x->p++;
	const char *name = x->p;
	while (x->p < x->end && is_name_char(*x->p))
		x->p++;
	const size_t len = (size_t)(x->p - name);
	if (len == 0)
		return xml_fail(x);
	bool empty = false;
	for (;;) {
		skip_space(x);
		if (x->p >= x->end)
			return xml_fail(x);
		if (*x->p == '>') {
			x->p++;
			break;
		}
		if (*x->p == '/') {
			if (x->end - x->p < 2 || x->p[1] != '>')
				return xml_fail(x);
			x->p += 2;
			empty = true;
			break;
		}
		// an attribute: name = "value" or 'value', skipped
		const char *an = x->p;
		while (x->p < x->end && is_name_char(*x->p))
			x->p++;
		if (x->p == an)
			return xml_fail(x);
		skip_space(x);
		if (x->p >= x->end || *x->p != '=')
			return xml_fail(x);
		x->p++;
		skip_space(x);
		if (x->p >= x->end || (*x->p != '"' && *x->p != '\''))
			return xml_fail(x);
		const char q   = *x->p++;
		const char *qe = memchr(x->p, q, (size_t)(x->end - x->p));
		if (!qe)
			return xml_fail(x);
		x->p = qe + 1;
	}
	if (x->depth == BRS_XML_DEPTH)
		return xml_fail(x);
	x->stack[x->depth].name = name;
	x->stack[x->depth].len	= len;
	x->depth++;
	local_name(name, len, &x->s, &x->len);
	x->pending_end = empty;
	return BRS_XML_START;
}

int brs_xml_next(struct brs_xml_t *x) {
	if (x->err)
		return x->err;
	if (x->pending_end) {
		// the END of <a/>: the name is still that of its START
		x->pending_end = false;
		x->depth--;
		return BRS_XML_END;
	}
	for (;;) {
		if (x->p >= x->end)
			return x->depth ? xml_fail(x) : BRS_XML_EOF;
		if (*x->p != '<') {
			const char *lt	 = memchr(x->p, '<', (size_t)(x->end - x->p));
			const char *stop = lt ? lt : x->end;
			x->s			 = x->p;
			x->len			 = (size_t)(stop - x->p);
			x->p			 = stop;
			if (x->depth == 0) {
				// only white space may stand outside the root element
				for (size_t i = 0; i < x->len; i++)
					if (!is_space(x->s[i]))
						return xml_fail(x);
				continue;
			}
			return BRS_XML_TEXT;
		}
		if (starts(x->p, x->end, "<?")) {
			const char *e = find(x->p + 2, x->end, "?>");
			if (!e)
				return xml_fail(x);
			x->p = e + 2;
			continue;
		}
		if (starts(x->p, x->end, "<!--")) {
			const char *e = find(x->p + 4, x->end, "-->");
			if (!e)
				return xml_fail(x);
			x->p = e + 3;
			continue;
		}
		if (starts(x->p, x->end, "<![CDATA[")) {
			const char *s = x->p + 9;
			const char *e = find(s, x->end, "]]>");
			if (!e || x->depth == 0)
				return xml_fail(x);
			x->s   = s;
			x->len = (size_t)(e - s);
			x->p   = e + 3;
			return BRS_XML_CDATA;
		}
		if (starts(x->p, x->end, "<!"))
			return xml_fail(x); // a DOCTYPE or worse
		if (starts(x->p, x->end, "</"))
			return xml_end_tag(x);
		return xml_start_tag(x);
	}
}

bool brs_xml_is(const struct brs_xml_t *x, const char *name) {
	const size_t n = strlen(name);
	return x->len == n && memcmp(x->s, name, n) == 0;
}

static int hex_digit(char c) {
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

int brs_xml_decode(brs_buf_t *out, const char *s, size_t len) {
	const char *p = s, *end = s + len;
	while (p < end) {
		const char *amp = memchr(p, '&', (size_t)(end - p));
		if (!amp)
			return brs_buf_append(out, p, (size_t)(end - p));
		BRS_TRY(brs_buf_append(out, p, (size_t)(amp - p)));
		// the longest reference is &#x10FFFF; or &#1114111;
		const char *semi = memchr(amp, ';', (size_t)MIN(end - amp, 12));
		if (!semi)
			return BRS_ERR_CORRUPT;
		const char *r	= amp + 1;
		const size_t rl = (size_t)(semi - r);
		static const struct {
			const char *name;
			char c;
		} named[] = {
				{"lt",	 '<' },
				{"gt",	 '>' },
				{"amp",	 '&' },
				{"quot", '"' },
				{"apos", '\''},
		};
		bool done = false;
		for (size_t i = 0; i < BRS_ARRAY_SIZE(named) && !done; i++)
			if (strlen(named[i].name) == rl && memcmp(named[i].name, r, rl) == 0) {
				BRS_TRY(brs_buf_put_u8(out, (uint8_t)named[i].c));
				done = true;
			}
		if (!done) {
			if (rl < 2 || r[0] != '#')
				return BRS_ERR_CORRUPT;
			const bool hex = r[1] == 'x';
			const char *d  = r + (hex ? 2 : 1);
			if (d == semi)
				return BRS_ERR_CORRUPT;
			uint32_t cp = 0;
			for (; d < semi; d++) {
				const int v = hex ? hex_digit(*d) : (*d >= '0' && *d <= '9' ? *d - '0' : -1);
				if (v < 0)
					return BRS_ERR_CORRUPT;
				cp = cp * (hex ? 16 : 10) + (uint32_t)v;
				if (cp > 0x10ffff)
					return BRS_ERR_CORRUPT;
			}
			uint8_t u[BRS_UTF8_MAX];
			const size_t n = cp ? brs_utf8_encode(cp, u) : 0;
			if (n == 0)
				return BRS_ERR_CORRUPT;
			BRS_TRY(brs_buf_append(out, u, n));
		}
		p = semi + 1;
	}
	return BRS_OK;
}

int brs_pct_decode(brs_buf_t *out, const char *s, size_t len) {
	for (size_t i = 0; i < len; i++) {
		if (s[i] != '%') {
			BRS_TRY(brs_buf_put_u8(out, (uint8_t)s[i]));
			continue;
		}
		if (len - i < 3)
			return BRS_ERR_CORRUPT;
		const int hi = hex_digit(s[i + 1]), lo = hex_digit(s[i + 2]);
		if (hi < 0 || lo < 0)
			return BRS_ERR_CORRUPT;
		BRS_TRY(brs_buf_put_u8(out, (uint8_t)(hi << 4 | lo)));
		i += 2;
	}
	return brs_buf_cstr(out);
}

// a decimal size, white space around it allowed
static int parse_u64(const uint8_t *s, size_t len, uint64_t *out) {
	size_t i = 0;
	while (i < len && is_space((char)s[i]))
		i++;
	while (len > i && is_space((char)s[len - 1]))
		len--;
	if (i == len)
		return BRS_ERR_CORRUPT;
	uint64_t v = 0;
	for (; i < len; i++) {
		if (s[i] < '0' || s[i] > '9' || v > (UINT64_MAX - 9) / 10)
			return BRS_ERR_CORRUPT;
		v = v * 10 + (uint64_t)(s[i] - '0');
	}
	*out = v;
	return BRS_OK;
}


/* =========================================================
 * the list responses
 *
 * Both are walked with the local names of the open elements, so a value counts only at its
 * place (a <Prefix> of the result is not one of CommonPrefixes, a <status> of a propstat is
 * not the one of a response).
 * ========================================================= */

#define WALK_DEPTH 8

struct walk_t {
	struct brs_xml_t x;
	unsigned depth;
	struct {
		const char *s;
		size_t len;
	} names[WALK_DEPTH];
	brs_buf_t text; // the decoded text of the innermost element
};

static bool at(const struct walk_t *w, unsigned depth, const char *name) {
	if (depth == 0 || depth > w->depth || depth > WALK_DEPTH)
		return false;
	const size_t n = strlen(name);
	return w->names[depth - 1].len == n && memcmp(w->names[depth - 1].s, name, n) == 0;
}

// the next START or END, with text collected on the way: BRS_XML_START, BRS_XML_END (the
// element is still in names[] then, at depth), BRS_XML_EOF or an error
static int walk_next(struct walk_t *w) {
	for (;;) {
		const int tok = brs_xml_next(&w->x);
		switch (tok) {
		case BRS_XML_START:
			brs_buf_reset(&w->text);
			w->depth++;
			if (w->depth <= WALK_DEPTH) {
				w->names[w->depth - 1].s   = w->x.s;
				w->names[w->depth - 1].len = w->x.len;
			}
			return tok;
		case BRS_XML_END:
			return tok;
		case BRS_XML_TEXT:
			BRS_TRY(brs_xml_decode(&w->text, w->x.s, w->x.len));
			break;
		case BRS_XML_CDATA:
			BRS_TRY(brs_buf_append(&w->text, w->x.s, w->x.len));
			break;
		default:
			return tok;
		}
	}
}

// after handling an END
static void walk_pop(struct walk_t *w) {
	w->depth--;
	brs_buf_reset(&w->text);
}

static bool text_is(const struct walk_t *w, const char *s) {
	size_t a = 0, b = w->text.len;
	while (a < b && is_space((char)w->text.data[a]))
		a++;
	while (b > a && is_space((char)w->text.data[b - 1]))
		b--;
	return b - a == strlen(s) && memcmp(w->text.data + a, s, b - a) == 0;
}

static int set_buf(brs_buf_t *b, const brs_buf_t *from) {
	brs_buf_reset(b);
	return brs_buf_append(b, from->data, from->len);
}

int brs_s3_list_parse(const char *xml, size_t len, brs_list_cb fn, void *arg, bool *truncated, brs_buf_t *token) {
	struct walk_t w = {0};
	brs_xml_init(&w.x, xml, len);
	brs_buf_t key = BRS_BUF_INIT, etag = BRS_BUF_INIT;
	bool has_key = false, root = false;
	uint64_t size = 0;
	int rc		  = BRS_OK;
	*truncated	  = false;
	brs_buf_reset(token);
	for (;;) {
		const int tok = walk_next(&w);
		if (tok < 0) {
			rc = tok;
			break;
		}
		if (tok == BRS_XML_EOF)
			break;
		if (tok == BRS_XML_START) {
			if (w.depth == 1) {
				if (!at(&w, 1, "ListBucketResult") || root) {
					rc = BRS_ERR_CORRUPT;
					break;
				}
				root = true;
			} else if (w.depth == 2 && (at(&w, 2, "Contents") || at(&w, 2, "CommonPrefixes"))) {
				brs_buf_reset(&key);
				brs_buf_reset(&etag);
				has_key = false;
				size	= 0;
			}
			continue;
		}
		// an END
		if (w.depth == 3 && at(&w, 2, "Contents")) {
			if (at(&w, 3, "Key")) {
				rc		= set_buf(&key, &w.text);
				has_key = true;
			} else if (at(&w, 3, "Size"))
				rc = parse_u64(w.text.data, w.text.len, &size);
			else if (at(&w, 3, "ETag"))
				rc = set_buf(&etag, &w.text);
		} else if (w.depth == 3 && at(&w, 2, "CommonPrefixes") && at(&w, 3, "Prefix")) {
			rc		= set_buf(&key, &w.text);
			has_key = true;
		} else if (w.depth == 2) {
			if (at(&w, 2, "IsTruncated"))
				*truncated = text_is(&w, "true");
			else if (at(&w, 2, "NextContinuationToken"))
				rc = set_buf(token, &w.text);
			else if (at(&w, 2, "Contents") || at(&w, 2, "CommonPrefixes")) {
				const bool dir = at(&w, 2, "CommonPrefixes");
				if (!has_key)
					rc = BRS_ERR_CORRUPT;
				else
					rc = fn(arg, (const char *)key.data, key.len, dir, size, (const char *)etag.data, etag.len);
			}
		}
		if (rc < 0)
			break;
		walk_pop(&w);
	}
	if (rc == BRS_OK && !root)
		rc = BRS_ERR_CORRUPT;
	if (rc == BRS_OK)
		rc = brs_buf_cstr(token);
	brs_buf_free(&key);
	brs_buf_free(&etag);
	brs_buf_free(&w.text);
	return rc;
}

// a 2xx in "HTTP/1.1 200 OK"
static bool status_ok(const brs_buf_t *text) {
	const char *s  = (const char *)text->data;
	size_t len	   = text->len;
	const char *sp = s ? memchr(s, ' ', len) : NULL;
	return sp && (size_t)(sp - s) + 1 < len && sp[1] == '2';
}

int brs_dav_list_parse(const char *xml, size_t len, brs_list_cb fn, void *arg) {
	struct walk_t w = {0};
	brs_xml_init(&w.x, xml, len);
	brs_buf_t href = BRS_BUF_INIT, etag = BRS_BUF_INIT, path = BRS_BUF_INIT;
	// values of the current propstat, taken into the response only if its status is 2xx
	brs_buf_t ps_etag = BRS_BUF_INIT;
	uint64_t size = 0, ps_size = 0;
	bool has_href = false, coll = false, resp_ok = true, ps_coll = false, ps_ok = true, root = false;
	int rc = BRS_OK;
	for (;;) {
		const int tok = walk_next(&w);
		if (tok < 0) {
			rc = tok;
			break;
		}
		if (tok == BRS_XML_EOF)
			break;
		if (tok == BRS_XML_START) {
			if (w.depth == 1) {
				if (!at(&w, 1, "multistatus") || root) {
					rc = BRS_ERR_CORRUPT;
					break;
				}
				root = true;
			} else if (w.depth == 2 && at(&w, 2, "response")) {
				brs_buf_reset(&href);
				brs_buf_reset(&etag);
				size	 = 0;
				has_href = false;
				coll	 = false;
				resp_ok	 = true;
			} else if (w.depth == 3 && at(&w, 2, "response") && at(&w, 3, "propstat")) {
				brs_buf_reset(&ps_etag);
				ps_size = 0;
				ps_coll = false;
				ps_ok	= true;
			} else if (w.depth == 6 && at(&w, 2, "response") && at(&w, 5, "resourcetype") && at(&w, 6, "collection"))
				ps_coll = true;
			continue;
		}
		// an END
		if (!at(&w, 2, "response")) {
			walk_pop(&w);
			continue;
		}
		if (w.depth == 3) {
			if (at(&w, 3, "href")) {
				rc		 = set_buf(&href, &w.text);
				has_href = true;
			} else if (at(&w, 3, "status"))
				resp_ok = status_ok(&w.text);
			else if (at(&w, 3, "propstat") && ps_ok) {
				if (ps_etag.len)
					rc = set_buf(&etag, &ps_etag);
				if (ps_size)
					size = ps_size;
				coll = coll || ps_coll;
			}
		} else if (w.depth == 4 && at(&w, 3, "propstat") && at(&w, 4, "status"))
			ps_ok = status_ok(&w.text);
		else if (w.depth == 5 && at(&w, 3, "propstat") && at(&w, 4, "prop")) {
			if (at(&w, 5, "getcontentlength") && w.text.len)
				rc = parse_u64(w.text.data, w.text.len, &ps_size);
			else if (at(&w, 5, "getetag"))
				rc = set_buf(&ps_etag, &w.text);
		} else if (w.depth == 2) {
			if (!has_href)
				rc = BRS_ERR_CORRUPT;
			else if (resp_ok) {
				// the path of the href: percent-decoded, without scheme and host
				brs_buf_reset(&path);
				rc = brs_pct_decode(&path, (const char *)href.data, href.len);
				// a %00 would cut the path short: such a name is no object anyway
				if (rc == BRS_OK && !memchr(path.data, 0, path.len)) {
					const char *p	= (const char *)path.data;
					const char *sch = strstr(p, "://");
					if (sch && sch < p + strcspn(p, "/")) {
						const char *slash = strchr(sch + 3, '/');
						p				  = slash ? slash : "/";
					}
					const size_t pl = strlen(p);
					rc				= fn(arg, p, pl, coll || (pl && p[pl - 1] == '/'), size, (const char *)etag.data, etag.len);
				}
			}
		}
		if (rc < 0)
			break;
		walk_pop(&w);
	}
	if (rc == BRS_OK && !root)
		rc = BRS_ERR_CORRUPT;
	brs_buf_free(&href);
	brs_buf_free(&etag);
	brs_buf_free(&path);
	brs_buf_free(&ps_etag);
	brs_buf_free(&w.text);
	return rc;
}
