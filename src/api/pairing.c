#include <string.h>
#include <strings.h>

#include "api/api.h"
#include "blob/blob.h"
#include "util/common.h"
#include "util/utf8.h"


/* =========================================================
 * pairing a second device: the key and the storage as one text for a QR code
 *
 *   beresta:1:<the 55 symbols of the recovery key>:<the storage URI, percent-encoded>
 *
 * The recovery key carries its own check, so a damaged text is refused. The URI never holds a
 * secret: the relay's derives from the key, S3 and WebDAV credentials are typed in on the new
 * device, so the user part of the URI is dropped.
 * ========================================================= */

#define PAIRING_PREFIX "beresta:"
#define PAIRING_VERSION 1

// characters kept as they are in the URI part; the rest becomes %XX
static bool plain(unsigned char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~' ||
		   c == '/' || c == ':';
}

// the URI without "user:password@" in its authority
static void strip_userinfo(const char *uri, const char **head_end, const char **tail) {
	*head_end		 = uri + strlen(uri);
	*tail			 = *head_end;
	const char *auth = strstr(uri, "://");
	if (!auth)
		return;
	auth += 3;
	const char *end = auth + strcspn(auth, "/?#");
	const char *at	= NULL;
	for (const char *p = auth; p < end; p++)
		if (*p == '@')
			at = p;
	if (!at)
		return;
	*head_end = auth;
	*tail	  = at + 1;
}

static int put_encoded(brs_buf_t *out, const char *from, const char *to) {
	static const char hex[] = "0123456789ABCDEF";
	for (const unsigned char *p = (const unsigned char *)from; p < (const unsigned char *)to; p++) {
		if (plain(*p))
			BRS_TRY(brs_buf_put_u8(out, *p));
		else {
			const uint8_t esc[3] = {'%', (uint8_t)hex[*p >> 4], (uint8_t)hex[*p & 15]};
			BRS_TRY(brs_buf_append(out, esc, sizeof esc));
		}
	}
	return BRS_OK;
}

int brs_pairing_encode(const uint8_t key[BRS_KEY_LEN], const char *storage_uri, char *out, size_t cap) {
	if (!key || !out)
		return BRS_ERR_INVALID;
	BRS_TRY(brs_crypto_init());
	brs_buf_t text = BRS_BUF_INIT, rec = BRS_BUF_INIT;
	int rc = brs_recovery_encode(key, &rec);
	if (rc >= 0)
		rc = brs_buf_printf(&text, "%s%d:", PAIRING_PREFIX, PAIRING_VERSION);
	for (size_t i = 0; rc >= 0 && i < rec.len; i++)
		if (rec.data[i] != '-')
			rc = brs_buf_put_u8(&text, rec.data[i]);
	if (rc >= 0 && storage_uri && *storage_uri) {
		const char *head_end, *tail;
		strip_userinfo(storage_uri, &head_end, &tail);
		rc = brs_buf_put_u8(&text, ':');
		if (rc >= 0)
			rc = put_encoded(&text, storage_uri, head_end);
		if (rc >= 0)
			rc = put_encoded(&text, tail, storage_uri + strlen(storage_uri));
	}
	if (rc >= 0 && text.len + 1 > cap)
		rc = BRS_ERR_RANGE;
	if (rc >= 0) {
		memcpy(out, text.data, text.len);
		out[text.len] = 0;
	}
	brs_wipe(text.data, text.cap);
	brs_wipe(rec.data, rec.cap);
	brs_buf_free(&text);
	brs_buf_free(&rec);
	return rc < 0 ? rc : BRS_OK;
}

static int hex_value(char c) {
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

int brs_pairing_decode(const char *text, uint8_t key[BRS_KEY_LEN], char *uri, size_t cap) {
	if (!text || !key || (!uri && cap))
		return BRS_ERR_INVALID;
	// what a scanner or a paste adds around it
	while (space(*text))
		text++;
	size_t len = strlen(text);
	while (len && space(text[len - 1]))
		len--;
	const size_t plen = strlen(PAIRING_PREFIX);
	if (len < plen || strncasecmp(text, PAIRING_PREFIX, plen))
		return BRS_ERR_INVALID;
	const char *p = text + plen, *end = text + len;
	unsigned version = 0;
	const char *v	 = p;
	while (p < end && *p >= '0' && *p <= '9' && version < 1000)
		version = version * 10 + (unsigned)(*p++ - '0');
	if (p == v || p == end || *p != ':')
		return BRS_ERR_INVALID;
	if (version != PAIRING_VERSION)
		return BRS_ERR_VERSION;
	const char *k = ++p;
	while (p < end && *p != ':')
		p++;
	// the recovery key, with its own check
	char ktext[2 * BRS_RECOVERY_LEN];
	if ((size_t)(p - k) >= sizeof ktext)
		return BRS_ERR_INVALID;
	memcpy(ktext, k, (size_t)(p - k));
	ktext[p - k] = 0;
	uint8_t got[BRS_KEY_LEN];
	BRS_TRY(brs_crypto_init());
	int rc = brs_recovery_decode(ktext, got);
	brs_wipe(ktext, sizeof ktext);
	// the URI, if there is one
	brs_buf_t u = BRS_BUF_INIT;
	if (rc >= 0 && p < end)
		for (p++; rc >= 0 && p < end; p++) {
			int c = (unsigned char)*p;
			if (c == '%') {
				const int hi = end - p > 2 ? hex_value(p[1]) : -1, lo = hi >= 0 ? hex_value(p[2]) : -1;
				if (lo < 0) {
					rc = BRS_ERR_INVALID;
					break;
				}
				c = hi << 4 | lo;
				p += 2;
			}
			rc = c ? brs_buf_put_u8(&u, (uint8_t)c) : BRS_ERR_INVALID;
		}
	if (rc >= 0 && !brs_utf8_valid(u.len ? (const char *)u.data : "", u.len))
		rc = BRS_ERR_INVALID;
	if (rc >= 0 && uri && u.len + 1 > cap)
		rc = BRS_ERR_RANGE;
	if (rc >= 0) {
		memcpy(key, got, sizeof got);
		if (uri) {
			if (u.len)
				memcpy(uri, u.data, u.len);
			uri[u.len] = 0;
		}
	}
	brs_wipe(got, sizeof got);
	brs_buf_free(&u);
	return rc < 0 ? rc : BRS_OK;
}
