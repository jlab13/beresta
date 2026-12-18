#import "Sync/BRSStorageClient.h"

#import <CommonCrypto/CommonDigest.h>
#import <CommonCrypto/CommonHMAC.h>

#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ==== the limits of src/transport (transport.h, http.h) ==== */

#define PATH_MAX_LEN 512
#define NOTIFY_MAX 1024
#define LIST_ENTRIES_MAX 100000
#define LIST_PAGE_MAX ((uint64_t)8 << 20)
#define DAV_LIST_MAX ((uint64_t)64 << 20)
#define LIST_PAGES_MAX 1000
#define LIST_RESTARTS 3
// the start of an error body is enough for anyone who looks
#define ERR_BODY_MAX (64 * 1024)

// a request (all its calls) ends after this, plus a second per 64 KiB of its body
static const NSTimeInterval deadlineBase = 600;
// no byte moved for this long: the connection is gone
static const NSTimeInterval idleTimeout = 30;
// before the one more try of an idempotent call
static const NSTimeInterval retryPause = 0.3;

static NSString *const emptyPayloadHash = @"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";

static NSString *const propfindBody = @"<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
									  @"<D:propfind xmlns:D=\"DAV:\"><D:prop>"
									  @"<D:resourcetype/><D:getcontentlength/><D:getetag/>"
									  @"</D:prop></D:propfind>\n";


/* ==== paths, ETags, encodings ==== */

// a segment of a path of sync/req.h: [a-z0-9._-], no leading '.', no ".."
static BOOL segValid(const char *s, size_t len) {
	if (len == 0 || s[0] == '.')
		return NO;
	for (size_t i = 0; i + 1 < len; i++)
		if (s[i] == '.' && s[i + 1] == '.')
			return NO;
	for (size_t i = 0; i < len; i++) {
		const char c = s[i];
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
			return NO;
	}
	return YES;
}

// dir: a directory path ("" or ending in '/')
static BOOL pathValid(NSString *path, BOOL dir) {
	const char *p = path.UTF8String;
	if (!p)
		return NO;
	size_t n = strlen(p);
	if (n > PATH_MAX_LEN)
		return NO;
	if (dir) {
		if (n == 0)
			return YES;
		if (p[n - 1] != '/')
			return NO;
		n--;
	} else if (n == 0 || p[n - 1] == '/')
		return NO;
	size_t start = 0;
	for (size_t i = 0; i <= n; i++)
		if (i == n || p[i] == '/') {
			if (!segValid(p + start, i - start))
				return NO;
			start = i + 1;
		}
	return YES;
}

static int checkRequest(BRSStorageRequest *r) {
	switch (r.kind) {
	case BRS_REQ_GET:
	case BRS_REQ_DELETE:
	case BRS_REQ_PUT:
		return pathValid(r.path, NO) ? BRS_OK : BRS_ERR_INVALID;
	case BRS_REQ_LIST:
		return pathValid(r.path, YES) ? BRS_OK : BRS_ERR_INVALID;
	case BRS_REQ_NOTIFY:
		// the relay's limit on the body; checked everywhere, as the core does
		return r.path.length || r.bodyPath || r.body.length == 0 || r.body.length > NOTIFY_MAX ? BRS_ERR_INVALID : BRS_OK;
	}
	return BRS_ERR_INVALID;
}

// the tag of an ETag without spaces, the weak mark and quotes
static NSString *etagCore(NSString *raw, BOOL *weak) {
	NSString *s = [raw stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@" \t\r\n"]];
	*weak		= [s hasPrefix:@"W/"];
	if (*weak)
		s = [s substringFromIndex:2];
	if (s.length >= 2 && [s hasPrefix:@"\""] && [s hasSuffix:@"\""])
		s = [s substringWithRange:NSMakeRange(1, s.length - 2)];
	return s;
}

// what the engine keeps: without quotes, a weak one as W/<tag>
static NSString *_Nullable etagNormalized(NSString *_Nullable raw) {
	if (!raw.length)
		return nil;
	BOOL weak;
	NSString *s = etagCore(raw, &weak);
	return weak ? [@"W/" stringByAppendingString:s] : s;
}

// If-None-Match: back in the quotes of HTTP
static NSString *etagHeader(NSString *etag) {
	BOOL weak;
	NSString *s = etagCore(etag, &weak);
	return [NSString stringWithFormat:@"%@\"%@\"", weak ? @"W/" : @"", s];
}

// percent-encoded but for the unreserved characters of RFC 3986, uppercase hex (SigV4's rule)
static NSString *queryEncode(NSString *s) {
	static NSCharacterSet *unreserved;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  unreserved =
			  [NSCharacterSet characterSetWithCharactersInString:@"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~"];
	});
	return [s stringByAddingPercentEncodingWithAllowedCharacters:unreserved] ?: @"";
}

static NSString *hexOf(const uint8_t *p, size_t n) {
	NSMutableString *s = [NSMutableString stringWithCapacity:2 * n];
	for (size_t i = 0; i < n; i++)
		[s appendFormat:@"%02x", p[i]];
	return s;
}

static NSString *sha256Hex(NSData *d) {
	uint8_t h[CC_SHA256_DIGEST_LENGTH];
	CC_SHA256(d.bytes, (CC_LONG)d.length, h);
	return hexOf(h, sizeof h);
}

static NSData *hmacSHA256(NSData *key, NSString *msg) {
	NSData *m = [msg dataUsingEncoding:NSUTF8StringEncoding];
	uint8_t out[CC_SHA256_DIGEST_LENGTH];
	CCHmac(kCCHmacAlgSHA256, key.bytes, key.length, m.bytes, m.length, out);
	return [NSData dataWithBytes:out length:sizeof out];
}

static BOOL is2xx(NSInteger status) { return status >= 200 && status < 300; }

// the max_len of a list page: page_max, and what is left of the request's max_len (0: none)
// after used bytes of earlier pages; 0 if nothing is left
static uint64_t listCap(uint64_t pageMax, uint64_t maxLen, uint64_t used) {
	if (!maxLen)
		return pageMax;
	return used >= maxLen ? 0 : MIN(pageMax, maxLen - used);
}

// host[:port] as written in a URL, lowercase: the Host header that goes out
static NSString *authorityOf(NSString *url) {
	NSRange r = [url rangeOfString:@"://"];
	if (r.location == NSNotFound)
		return @"";
	NSString *rest = [url substringFromIndex:NSMaxRange(r)];
	NSRange end	   = [rest rangeOfCharacterFromSet:[NSCharacterSet characterSetWithCharactersInString:@"/?#"]];
	NSString *a	   = end.location == NSNotFound ? rest : [rest substringToIndex:end.location];
	NSRange at	   = [a rangeOfString:@"@" options:NSBackwardsSearch];
	if (at.location != NSNotFound)
		a = [a substringFromIndex:NSMaxRange(at)];
	return a.lowercaseString;
}

// a dotted IPv4 address 127.x.y.z, strictly
static BOOL ipv4Loopback(NSString *h) {
	NSArray<NSString *> *parts = [h componentsSeparatedByString:@"."];
	if (parts.count != 4 || ![parts[0] isEqualToString:@"127"])
		return NO;
	for (NSString *p in parts)
		if (p.length == 0 || p.length > 3 ||
				[p rangeOfCharacterFromSet:NSCharacterSet.decimalDigitCharacterSet.invertedSet].location != NSNotFound ||
				p.integerValue > 255)
			return NO;
	return YES;
}

// whether credentials may go to a URL in the clear (brs_http_url_safe): https, a loopback host
// over http (tests, a local proxy), or any if insecure was asked for
static BOOL urlSafe(NSString *url, BOOL insecure) {
	if ([url hasPrefix:@"https://"] || insecure)
		return YES;
	if (![url hasPrefix:@"http://"])
		return NO;
	NSString *a = authorityOf(url);
	if ([a isEqualToString:@"[::1]"] || [a hasPrefix:@"[::1]:"])
		return YES;
	NSRange colon = [a rangeOfString:@":"];
	NSString *h	  = colon.location == NSNotFound ? a : [a substringToIndex:colon.location];
	return [h isEqualToString:@"localhost"] || ipv4Loopback(h);
}

static BOOL urlOK(NSString *url) {
	return ([url hasPrefix:@"http://"] && url.length > 7) || ([url hasPrefix:@"https://"] && url.length > 8);
}

// characters that need no escaping in a URL path (bucket, prefix): sent as they are, the path is
// the canonical one SigV4 signs
static BOOL s3Safe(NSString *s, BOOL slash) {
	NSString *chars = slash ? @"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~/"
							: @"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~";
	return [s rangeOfCharacterFromSet:[NSCharacterSet characterSetWithCharactersInString:chars].invertedSet].location == NSNotFound;
}

// "20130524T000000Z"
static NSString *amzDate(NSDate *date) {
	static NSDateFormatter *f;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  f			   = [[NSDateFormatter alloc] init];
	  f.locale	   = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
	  f.timeZone   = [NSTimeZone timeZoneForSecondsFromGMT:0];
	  f.dateFormat = @"yyyyMMdd'T'HHmmss'Z'";
	});
	@synchronized(f) {
		return [f stringFromDate:date];
	}
}


/* ==== requests, entries, responses ==== */

@implementation BRSStorageRequest

+ (instancetype)requestWithRequest:(const struct brs_req_t *)req {
	BRSStorageRequest *r = [[BRSStorageRequest alloc] init];
	r->_requestID		 = req->id;
	r->_kind			 = req->kind;
	r->_path			 = req->path ? [NSString stringWithUTF8String:req->path] ?: @"" : @"";
	if (req->body_len && req->body)
		r->_body = [NSData dataWithBytes:req->body length:req->body_len];
	else if (req->body)
		r->_body = [NSData data];
	r->_bodyPath	= req->body_path ? [NSString stringWithUTF8String:req->body_path] : nil;
	r->_createOnly	= req->create_only;
	r->_ifNoneMatch = req->if_none_match ? [NSString stringWithUTF8String:req->if_none_match] : nil;
	r->_savePath	= req->save_path ? [NSString stringWithUTF8String:req->save_path] : nil;
	r->_maxLength	= req->max_len;
	return r;
}

@end

@implementation BRSStorageEntry

- (instancetype)initWithName:(NSString *)name size:(uint64_t)size etag:(NSString *)etag {
	if ((self = [super init])) {
		_name = [name copy];
		_size = size;
		_etag = [etag copy];
	}
	return self;
}

@end

@implementation BRSStorageResponse

- (instancetype)initWithStatus:(int)status error:(int)err body:(NSData *)body etag:(NSString *)etag entries:(NSArray *)entries {
	if ((self = [super init])) {
		_status	 = status;
		_error	 = err;
		_body	 = body;
		_etag	 = [etag copy];
		_entries = entries;
	}
	return self;
}

+ (instancetype)failure:(int)err {
	return [[self alloc] initWithStatus:0 error:err < 0 ? err : BRS_ERR_NET body:nil etag:nil entries:nil];
}

- (NSString *)description {
	return [NSString stringWithFormat:@"<%@ %d %d etag %@, %lu bytes, %lu entries>", self.class, _status, _error, _etag,
			(unsigned long)_body.length, (unsigned long)_entries.count];
}

- (int)withResponse:(int (^)(const struct brs_resp_t *))block {
	struct brs_resp_t r = {.status = _status, .err = _error};
	if (_body) {
		// an empty body is still a body: never NULL with status 200
		r.body	   = _body.length ? _body.bytes : (const uint8_t *)"";
		r.body_len = _body.length;
	}
	r.etag					   = _etag.UTF8String;
	const NSUInteger n		   = _entries.count;
	struct brs_list_entry_t *e = n ? calloc(n, sizeof *e) : NULL;
	if (n && !e) {
		const struct brs_resp_t nomem = {.err = BRS_ERR_NOMEM};
		return block(&nomem);
	}
	for (NSUInteger i = 0; i < n; i++) {
		e[i].name = _entries[i].name.UTF8String;
		e[i].size = _entries[i].size;
		e[i].etag = _entries[i].etag.UTF8String;
	}
	r.entries	 = e;
	r.n_entries	 = n;
	const int rc = block(&r);
	free(e);
	return rc;
}

@end


/* ==== storage URIs (brs_transport_open) ==== */

typedef NS_ENUM(NSInteger, BRSBackend) {
	BRSBackendDir,
	BRSBackendS3,
	BRSBackendWebDAV,
	BRSBackendRelay,
};

@interface BRSStorageConfig : NSObject
@property BRSBackend backend;
// relay: http(s)://host without a trailing '/'; WebDAV: the root URL with one; S3:
// scheme://host/bucket (path-style) or scheme://bucket.host
@property(copy) NSString *root;
@property(copy) NSString *prefix; // S3: "" or "prefix/"
@property BOOL virtualHost;
@property(copy) NSString *region, *accessKey, *secretKey;
@property(copy, nullable) NSString *authorization; // relay: Bearer, WebDAV: Basic
@property(copy) NSString *dirURI;
@end

@implementation BRSStorageConfig
@end

// scheme://[user[:pass]@]host[/path][?query], split as the core does (uri_split)
@interface BRSURIParts : NSObject
@property(copy) NSString *user, *pass, *host, *path, *query;
@property BOOL hasUser, hasPass;
@end

@implementation BRSURIParts

+ (instancetype)partsOf:(NSString *)rest {
	BRSURIParts *u = [[BRSURIParts alloc] init];
	NSRange end	   = [rest rangeOfCharacterFromSet:[NSCharacterSet characterSetWithCharactersInString:@"/?#"]];
	NSString *auth = end.location == NSNotFound ? rest : [rest substringToIndex:end.location];
	// the last '@' of the authority ends the user part (a password may hold one unescaped)
	NSRange at = [auth rangeOfString:@"@" options:NSBackwardsSearch];
	if (at.location != NSNotFound) {
		u.hasUser		  = YES;
		NSString *userinf = [auth substringToIndex:at.location];
		NSRange colon	  = [userinf rangeOfString:@":"];
		if (colon.location != NSNotFound) {
			u.user	  = [userinf substringToIndex:colon.location];
			u.hasPass = YES;
			u.pass	  = [userinf substringFromIndex:NSMaxRange(colon)];
		} else
			u.user = userinf;
		u.host = [auth substringFromIndex:NSMaxRange(at)];
	} else
		u.host = auth;
	NSString *tail = [rest substringFromIndex:auth.length];
	NSRange q	   = [tail rangeOfCharacterFromSet:[NSCharacterSet characterSetWithCharactersInString:@"?#"]];
	u.path		   = q.location == NSNotFound ? tail : [tail substringToIndex:q.location];
	if (q.location != NSNotFound && [tail characterAtIndex:q.location] == '?') {
		NSString *query = [tail substringFromIndex:q.location + 1];
		NSRange hash	= [query rangeOfString:@"#"];
		u.query			= hash.location == NSNotFound ? query : [query substringToIndex:hash.location];
	}
	return u;
}

// the decoded value of a query parameter, nil if absent; *bad on a bad escape
- (NSString *)param:(NSString *)key bad:(BOOL *)bad {
	for (NSString *kv in [_query componentsSeparatedByString:@"&"]) {
		NSRange eq	= [kv rangeOfString:@"="];
		NSString *k = eq.location == NSNotFound ? kv : [kv substringToIndex:eq.location];
		if (![k isEqualToString:key])
			continue;
		NSString *v = eq.location == NSNotFound ? @"" : [kv substringFromIndex:NSMaxRange(eq)].stringByRemovingPercentEncoding;
		if (!v)
			*bad = YES;
		return v;
	}
	return nil;
}

@end

// a percent-decoded part of a URI; nil (and *bad) on a bad escape
static NSString *decoded(NSString *s, BOOL *bad) {
	NSString *d = s.stringByRemovingPercentEncoding;
	if (!d)
		*bad = YES;
	return d;
}

static BRSStorageConfig *s3Config(BRSURIParts *u) {
	BOOL bad		 = NO;
	NSString *bucket = decoded(u.host, &bad);
	NSString *pp	 = [u.path stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"/"]];
	NSString *prefix = decoded(pp, &bad);
	NSString *ep	 = [u param:@"endpoint" bad:&bad];
	NSString *region = [u param:@"region" bad:&bad];
	NSString *style	 = [u param:@"style" bad:&bad];
	NSString *access = u.hasUser ? decoded(u.user, &bad) : nil;
	NSString *secret = u.hasPass ? decoded(u.pass, &bad) : nil;
	if (bad || !u.host.length)
		return nil;
	if (!region.length)
		region = @"us-east-1";
	BRSStorageConfig *c = [[BRSStorageConfig alloc] init];
	c.backend			= BRSBackendS3;
	if (ep.length)
		c.virtualHost = NO;
	else {
		// AWS itself: regional endpoints, where path-style is deprecated
		ep			  = [NSString stringWithFormat:@"https://s3.%@.amazonaws.com", region];
		c.virtualHost = YES;
	}
	if (style) {
		if ([style isEqualToString:@"path"])
			c.virtualHost = NO;
		else if ([style isEqualToString:@"virtual"])
			c.virtualHost = YES;
		else
			return nil;
	}
	if (!urlOK(ep) || !bucket.length || !s3Safe(bucket, NO) || [region containsString:@":"] || !access.length || !secret.length)
		return nil;
	if (!s3Safe(prefix, YES) || [prefix hasPrefix:@"/"] || [prefix hasSuffix:@"/"] || [prefix containsString:@"//"])
		return nil;
	while ([ep hasSuffix:@"/"])
		ep = [ep substringToIndex:ep.length - 1];
	NSRange sch		 = [ep rangeOfString:@"://"];
	NSString *scheme = [ep substringToIndex:NSMaxRange(sch)];
	NSString *host	 = [ep substringFromIndex:NSMaxRange(sch)];
	c.root =
			c.virtualHost ? [NSString stringWithFormat:@"%@%@.%@", scheme, bucket, host] : [NSString stringWithFormat:@"%@/%@", ep, bucket];
	c.prefix	= prefix.length ? [prefix stringByAppendingString:@"/"] : @"";
	c.region	= region;
	c.accessKey = access;
	c.secretKey = secret;
	return c;
}

// http(s)://host/path of a webdav(s):// or relay(s):// URI, and its ?insecure=1, its only
// parameter (http_url)
static NSString *httpURL(BRSURIParts *u, BOOL tls, BOOL *insecure) {
	if (!u.host.length)
		return nil;
	BOOL bad	= NO;
	NSString *v = [u param:@"insecure" bad:&bad];
	*insecure	= [v isEqualToString:@"1"];
	if (bad || (v && ![v isEqualToString:@"1"] && ![v isEqualToString:@"0"]))
		return nil;
	NSString *url = [NSString stringWithFormat:@"%@://%@%@", tls ? @"https" : @"http", u.host, u.path];
	// any other parameter stays in the URL, which is refused
	if (u.query.length && !([u.query hasPrefix:@"insecure"] && (u.query.length == 8 || [u.query characterAtIndex:8] == '=') &&
								  ![u.query containsString:@"&"]))
		url = [url stringByAppendingFormat:@"?%@", u.query];
	return url;
}

static BRSStorageConfig *webdavConfig(BRSURIParts *u, BOOL tls) {
	BOOL insecure = NO, bad = NO;
	NSString *url = httpURL(u, tls, &insecure);
	if (!url || !urlOK(url) || [url containsString:@"?"] || [url containsString:@"#"] || !urlSafe(url, insecure))
		return nil;
	NSString *user = u.hasUser ? decoded(u.user, &bad) : nil;
	NSString *pass = u.hasPass ? decoded(u.pass, &bad) : @"";
	if (bad)
		return nil;
	BRSStorageConfig *c = [[BRSStorageConfig alloc] init];
	c.backend			= BRSBackendWebDAV;
	c.root				= [url hasSuffix:@"/"] ? url : [url stringByAppendingString:@"/"];
	if (user) {
		NSData *cred	= [[NSString stringWithFormat:@"%@:%@", user, pass] dataUsingEncoding:NSUTF8StringEncoding];
		c.authorization = [@"Basic " stringByAppendingString:[cred base64EncodedStringWithOptions:0]];
	}
	return c;
}

static BRSStorageConfig *relayConfig(BRSURIParts *u, BOOL tls, NSString *relaySecret) {
	BOOL insecure = NO, bad = NO;
	NSString *url = httpURL(u, tls, &insecure);
	if (!url || !urlOK(url) || [url containsString:@"?"] || [url containsString:@"#"] || !urlSafe(url, insecure))
		return nil;
	// the password of the URI, or its whole user part, or the library's
	NSString *secret = u.hasPass ? decoded(u.pass, &bad) : u.hasUser ? decoded(u.user, &bad) : relaySecret;
	if (bad || !secret.length)
		return nil;
	// the secret goes into a header line: printable ASCII only
	for (NSUInteger i = 0; i < secret.length; i++) {
		const unichar ch = [secret characterAtIndex:i];
		if (ch < 0x21 || ch > 0x7e)
			return nil;
	}
	while ([url hasSuffix:@"/"])
		url = [url substringToIndex:url.length - 1];
	BRSStorageConfig *c = [[BRSStorageConfig alloc] init];
	c.backend			= BRSBackendRelay;
	c.root				= url;
	c.authorization		= [@"Bearer " stringByAppendingString:secret];
	return c;
}

static BRSStorageConfig *configForURI(NSString *uri, NSString *relaySecret) {
	if ([uri hasPrefix:@"dir:"]) {
		BRSStorageConfig *c = [[BRSStorageConfig alloc] init];
		c.backend			= BRSBackendDir;
		c.dirURI			= uri;
		return c;
	}
	struct {
		NSString *scheme;
		BRSBackend backend;
		BOOL tls;
	} const schemes[] = {
			{@"s3://",		BRSBackendS3,	  YES},
			{@"webdav://",	BRSBackendWebDAV, NO },
			{@"webdavs://", BRSBackendWebDAV, YES},
			{@"relay://",	BRSBackendRelay,  NO },
			{@"relays://",	BRSBackendRelay,  YES},
	};
	for (size_t i = 0; i < sizeof schemes / sizeof schemes[0]; i++) {
		if (![uri hasPrefix:schemes[i].scheme])
			continue;
		BRSURIParts *u = [BRSURIParts partsOf:[uri substringFromIndex:schemes[i].scheme.length]];
		switch (schemes[i].backend) {
		case BRSBackendS3:
			return s3Config(u);
		case BRSBackendWebDAV:
			return webdavConfig(u, schemes[i].tls);
		case BRSBackendRelay:
			return relayConfig(u, schemes[i].tls, relaySecret);
		case BRSBackendDir:
			break;
		}
	}
	return nil;
}


/* ==== list responses (S3 ListObjectsV2, WebDAV PROPFIND) ==== */

// one entry of a response, raw: the name as found
@interface BRSRawEntry : NSObject
@property(copy) NSString *name;
@property BOOL dir;
@property uint64_t size;
@property(copy, nullable) NSString *etag;
@end

@implementation BRSRawEntry
@end

// the small, namespace-agnostic subset of the list responses, walked by the local names of the
// open elements (as the core's src/transport/xml.c does): a value counts only at its place
@interface BRSListXML : NSObject <NSXMLParserDelegate>
@property(readonly) int rc;
@property(readonly) NSMutableArray<BRSRawEntry *> *items;
// S3
@property(readonly) BOOL truncated;
@property(readonly, copy, nullable) NSString *token;
@end

@implementation BRSListXML {
	BOOL _dav, _root;
	NSMutableArray<NSString *> *_names;
	NSMutableString *_text;
	// S3: the Contents or CommonPrefixes being read; DAV: the response
	NSString *_key, *_etag, *_href;
	BOOL _hasKey, _coll, _respOK;
	uint64_t _size;
	// DAV: the propstat being read, taken into the response only if its status is 2xx
	NSString *_psEtag;
	uint64_t _psSize;
	BOOL _psColl, _psOK;
}

+ (instancetype)parse:(NSData *)xml dav:(BOOL)dav {
	BRSListXML *p = [[BRSListXML alloc] init];
	p->_dav		  = dav;
	p->_names	  = [NSMutableArray array];
	p->_text	  = [NSMutableString string];
	p->_items	  = [NSMutableArray array];
	// no DTD: nothing to expand, nothing to fetch (the core refuses one too)
	static NSData *doctype;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  doctype = [@"<!DOCTYPE" dataUsingEncoding:NSASCIIStringEncoding];
	});
	if ([xml rangeOfData:doctype options:0 range:NSMakeRange(0, xml.length)].location != NSNotFound) {
		p->_rc = BRS_ERR_CORRUPT;
		return p;
	}
	NSXMLParser *parser					 = [[NSXMLParser alloc] initWithData:xml];
	parser.shouldProcessNamespaces		 = YES;
	parser.shouldResolveExternalEntities = NO;
	parser.delegate						 = p;
	if (![parser parse] && p->_rc == BRS_OK)
		p->_rc = BRS_ERR_CORRUPT;
	if (p->_rc == BRS_OK && !p->_root)
		p->_rc = BRS_ERR_CORRUPT;
	return p;
}

- (BOOL)at:(NSUInteger)depth is:(NSString *)name {
	return depth >= 1 && depth <= _names.count && [_names[depth - 1] isEqualToString:name];
}

- (NSString *)trimmed {
	return [_text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
}

// digits only (spaces around them are fine): a size
- (BOOL)u64:(uint64_t *)out {
	NSString *s = [self trimmed];
	if (!s.length)
		return NO;
	uint64_t v = 0;
	for (NSUInteger i = 0; i < s.length; i++) {
		const unichar c = [s characterAtIndex:i];
		if (c < '0' || c > '9' || v > (UINT64_MAX - 9) / 10)
			return NO;
		v = v * 10 + (uint64_t)(c - '0');
	}
	*out = v;
	return YES;
}

- (void)fail:(NSXMLParser *)parser {
	_rc = BRS_ERR_CORRUPT;
	[parser abortParsing];
}

- (void)parser:(NSXMLParser *)parser
		didStartElement:(NSString *)name
		   namespaceURI:(NSString *)ns
		  qualifiedName:(NSString *)qname
			 attributes:(NSDictionary *)attrs {
	[_text setString:@""];
	[_names addObject:name];
	const NSUInteger d = _names.count;
	if (d == 1) {
		if (![name isEqualToString:_dav ? @"multistatus" : @"ListBucketResult"] || _root)
			return [self fail:parser];
		_root = YES;
	} else if (!_dav) {
		if (d == 2 && ([name isEqualToString:@"Contents"] || [name isEqualToString:@"CommonPrefixes"])) {
			_key = _etag = nil;
			_hasKey		 = NO;
			_size		 = 0;
		}
	} else if (d == 2 && [name isEqualToString:@"response"]) {
		_href = _etag = nil;
		_size		  = 0;
		_coll		  = NO;
		_respOK		  = YES;
	} else if (d == 3 && [self at:2 is:@"response"] && [name isEqualToString:@"propstat"]) {
		_psEtag = nil;
		_psSize = 0;
		_psColl = NO;
		_psOK	= YES;
	} else if (d == 6 && [self at:2 is:@"response"] && [self at:5 is:@"resourcetype"] && [name isEqualToString:@"collection"])
		_psColl = YES;
}

- (void)parser:(NSXMLParser *)parser foundCharacters:(NSString *)s {
	[_text appendString:s];
}

- (void)parser:(NSXMLParser *)parser foundCDATA:(NSData *)data {
	NSString *s = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
	if (s)
		[_text appendString:s];
}

// "HTTP/1.1 200 OK": a 2xx
static BOOL statusOK(NSString *s) {
	NSRange sp = [s rangeOfString:@" "];
	return sp.location != NSNotFound && NSMaxRange(sp) < s.length && [s characterAtIndex:NSMaxRange(sp)] == '2';
}

- (void)parser:(NSXMLParser *)parser didEndElement:(NSString *)name namespaceURI:(NSString *)ns qualifiedName:(NSString *)qname {
	if (_rc < 0)
		return;
	const NSUInteger d = _names.count;
	if (_dav)
		[self davEnd:d parser:parser];
	else
		[self s3End:d parser:parser];
	if (_rc < 0)
		return;
	[_names removeLastObject];
	[_text setString:@""];
}

- (void)s3End:(NSUInteger)d parser:(NSXMLParser *)parser {
	if (d == 3 && [self at:2 is:@"Contents"]) {
		if ([self at:3 is:@"Key"]) {
			_key	= [_text copy];
			_hasKey = YES;
		} else if ([self at:3 is:@"Size"]) {
			if (![self u64:&_size])
				[self fail:parser];
		} else if ([self at:3 is:@"ETag"])
			_etag = [_text copy];
	} else if (d == 3 && [self at:2 is:@"CommonPrefixes"] && [self at:3 is:@"Prefix"]) {
		_key	= [_text copy];
		_hasKey = YES;
	} else if (d == 2) {
		if ([self at:2 is:@"IsTruncated"])
			_truncated = [[self trimmed] isEqualToString:@"true"];
		else if ([self at:2 is:@"NextContinuationToken"])
			_token = [_text copy];
		else if ([self at:2 is:@"Contents"] || [self at:2 is:@"CommonPrefixes"]) {
			if (!_hasKey)
				return [self fail:parser];
			BRSRawEntry *e = [[BRSRawEntry alloc] init];
			e.name		   = _key;
			e.dir		   = [self at:2 is:@"CommonPrefixes"];
			e.size		   = _size;
			e.etag		   = _etag;
			[_items addObject:e];
		}
	}
}

- (void)davEnd:(NSUInteger)d parser:(NSXMLParser *)parser {
	if (![self at:2 is:@"response"])
		return;
	if (d == 3) {
		if ([self at:3 is:@"href"])
			_href = [_text copy];
		else if ([self at:3 is:@"status"])
			_respOK = statusOK([self trimmed]);
		else if ([self at:3 is:@"propstat"] && _psOK) {
			if (_psEtag.length)
				_etag = _psEtag;
			if (_psSize)
				_size = _psSize;
			_coll = _coll || _psColl;
		}
	} else if (d == 4 && [self at:3 is:@"propstat"] && [self at:4 is:@"status"])
		_psOK = statusOK([self trimmed]);
	else if (d == 5 && [self at:3 is:@"propstat"] && [self at:4 is:@"prop"]) {
		if ([self at:5 is:@"getcontentlength"] && _text.length) {
			if (![self u64:&_psSize])
				[self fail:parser];
		} else if ([self at:5 is:@"getetag"])
			_psEtag = [_text copy];
	} else if (d == 2) {
		if (!_href)
			return [self fail:parser];
		if (!_respOK)
			return;
		// the path of the href: percent-decoded, without scheme and host
		NSString *p = _href.stringByRemovingPercentEncoding;
		if (!p)
			return [self fail:parser];
		// a %00 would cut the path short: such a name is no object anyway
		if ([p rangeOfString:@"\0"].location != NSNotFound)
			return;
		NSRange sch	  = [p rangeOfString:@"://"];
		NSRange slash = [p rangeOfString:@"/"];
		if (sch.location != NSNotFound && sch.location < slash.location) {
			NSRange next = [p rangeOfString:@"/" options:0 range:NSMakeRange(NSMaxRange(sch), p.length - NSMaxRange(sch))];
			p			 = next.location == NSNotFound ? @"/" : [p substringFromIndex:next.location];
		}
		BRSRawEntry *e = [[BRSRawEntry alloc] init];
		e.name		   = p;
		e.dir		   = _coll || [p hasSuffix:@"/"];
		e.size		   = _size;
		e.etag		   = _etag;
		[_items addObject:e];
	}
}

@end


/* ==== the queue, the sessions and their delegate ==== */

@class BRSTransfer;

// the serial queue of every transfer and of the sessions' delegate: what a request does between
// its calls runs here, off the main thread
static dispatch_queue_t storageDispatchQueue(void) {
	static dispatch_queue_t q;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  q = dispatch_queue_create("net.jlab13.beresta.storage",
			  dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
	});
	return q;
}

static NSOperationQueue *storageQueue(void) {
	static NSOperationQueue *q;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  q								= [[NSOperationQueue alloc] init];
	  q.name						= @"net.jlab13.beresta.storage";
	  q.maxConcurrentOperationCount = 1;
	  q.underlyingQueue				= storageDispatchQueue();
	});
	return q;
}

// this process: a background session's task of another one belongs to a round long gone
static NSString *launchID(void) {
	static NSString *s;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  s = NSUUID.UUID.UUIDString;
	});
	return s;
}

static NSString *backgroundIdentifier(void) {
	return [NSBundle.mainBundle.bundleIdentifier ?: @"net.jlab13.beresta" stringByAppendingString:@".sync"];
}

// one HTTP call of a request (a request may take several: list pages, MKCOL, HEAD)
@interface BRSCall : NSObject
@property(copy) NSString *method;
@property(copy) NSString *url;
@property(copy) NSDictionary<NSString *, NSString *> *headers;
@property(copy, nullable) NSData *body;
@property(copy, nullable) NSString *bodyFile;
@property(copy, nullable) NSString *saveFile; // a 2xx body goes into this file
@property uint64_t maxLen;					  // of a 2xx body, 0: none
@property BOOL retry;						  // idempotent: once more after a network error or a 5xx
@property BOOL background;
// right before each try: S3 signs here, as the date changes
@property(copy, nullable) void (^sign)(NSMutableURLRequest *req);
@end

@implementation BRSCall
@end

@interface BRSCallResult : NSObject
@property int rc; // BRS_OK, or BRS_ERR_NET, _AUTH, _RANGE, _IO
@property NSInteger status;
@property(nullable) NSHTTPURLResponse *response;
@property(nullable) NSData *body;
@end

@implementation BRSCallResult

+ (instancetype)rc:(int)rc {
	BRSCallResult *r = [[BRSCallResult alloc] init];
	r.rc			 = rc;
	return r;
}

- (NSString *)header:(NSString *)name {
	return [_response valueForHTTPHeaderField:name];
}

@end

// a task in flight
@interface BRSTaskState : NSObject
@property BRSTransfer *transfer;
@property BRSCall *call;
@property(copy) void (^then)(BRSCallResult *r);
@property int attempt;
@property NSMutableData *data;
@property uint64_t got;
@property int rc;	  // our own stop: BRS_ERR_RANGE, BRS_ERR_IO, BRS_ERR_NET (the deadline)
@property BOOL saved; // the body was moved to saveFile
@end

@implementation BRSTaskState
@end

@interface BRSTransfer : NSObject
- (void)task:(NSURLSessionTask *)task finished:(BRSTaskState *)st error:(NSError *)error;
@end

@interface BRSURLRouter : NSObject <NSURLSessionDataDelegate, NSURLSessionDownloadDelegate>
+ (instancetype)shared;
// on the storage queue only
@property(readonly) NSMapTable<NSURLSessionTask *, BRSTaskState *> *tasks;
- (NSURLSession *)backgroundSession;
@end

@implementation BRSURLRouter {
	NSURLSession *_background;
	void (^_eventsHandler)(void);
}

+ (instancetype)shared {
	static BRSURLRouter *r;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  r			= [[BRSURLRouter alloc] init];
	  r->_tasks = [NSMapTable strongToStrongObjectsMapTable];
	});
	return r;
}

- (NSURLSession *)backgroundSession {
	@synchronized(self) {
		if (_background)
			return _background;
		NSURLSessionConfiguration *c = [NSURLSessionConfiguration backgroundSessionConfigurationWithIdentifier:backgroundIdentifier()];
		c.discretionary				 = NO;
		c.sessionSendsLaunchEvents	 = YES;
		c.URLCache					 = nil;
		c.HTTPCookieStorage			 = nil;
		c.HTTPShouldSetCookies		 = NO;
		c.URLCredentialStorage		 = nil;
		c.requestCachePolicy		 = NSURLRequestReloadIgnoringLocalCacheData;
		c.timeoutIntervalForRequest	 = idleTimeout;
		_background					 = [NSURLSession sessionWithConfiguration:c delegate:self delegateQueue:storageQueue()];
		// the tasks of a process that is gone answer a round that is gone: the new rounds ask again
		// (the requests are idempotent)
		[_background getAllTasksWithCompletionHandler:^(NSArray<NSURLSessionTask *> *tasks) {
		  for (NSURLSessionTask *t in tasks)
			  if (![t.taskDescription hasPrefix:launchID()])
				  [t cancel];
		}];
		return _background;
	}
}

- (BOOL)handleEvents:(NSString *)identifier completionHandler:(void (^)(void))handler {
	if (![identifier isEqualToString:backgroundIdentifier()])
		return NO;
	@synchronized(self) {
		_eventsHandler = [handler copy];
	}
	[self backgroundSession];
	return YES;
}

- (void)URLSessionDidFinishEventsForBackgroundURLSession:(NSURLSession *)session {
	void (^handler)(void);
	@synchronized(self) {
		handler		   = _eventsHandler;
		_eventsHandler = nil;
	}
	if (handler)
		dispatch_async(dispatch_get_main_queue(), handler);
}

static NSInteger statusOf(NSURLSessionTask *task) {
	return [task.response isKindOfClass:NSHTTPURLResponse.class] ? ((NSHTTPURLResponse *)task.response).statusCode : 0;
}

- (void)URLSession:(NSURLSession *)session
				  dataTask:(NSURLSessionDataTask *)task
		didReceiveResponse:(NSURLResponse *)response
		 completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
	BRSTaskState *st	   = [_tasks objectForKey:task];
	const long long length = response.expectedContentLength;
	// the limit is on what the storage answers, not on its error pages: known before any byte
	if (st && st.call.maxLen && is2xx(statusOf(task)) && length > 0 && (uint64_t)length > st.call.maxLen) {
		st.rc = BRS_ERR_RANGE;
		completionHandler(NSURLSessionResponseCancel);
		return;
	}
	completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task didReceiveData:(NSData *)data {
	BRSTaskState *st = [_tasks objectForKey:task];
	if (!st || st.rc < 0)
		return;
	if (is2xx(statusOf(task))) {
		st.got += data.length;
		if (st.call.maxLen && st.got > st.call.maxLen) {
			st.rc = BRS_ERR_RANGE;
			[task cancel];
			return;
		}
	} else if (st.data.length >= ERR_BODY_MAX)
		return;
	if (!st.data)
		st.data = [NSMutableData data];
	[st.data appendData:data];
}

- (void)URLSession:(NSURLSession *)session
					 downloadTask:(NSURLSessionDownloadTask *)task
					 didWriteData:(int64_t)written
				totalBytesWritten:(int64_t)total
		totalBytesExpectedToWrite:(int64_t)expected {
	BRSTaskState *st = [_tasks objectForKey:task];
	if (!st || st.rc < 0 || !st.call.maxLen || !is2xx(statusOf(task)))
		return;
	if ((uint64_t)total > st.call.maxLen || (expected > 0 && (uint64_t)expected > st.call.maxLen)) {
		st.rc = BRS_ERR_RANGE;
		[task cancel];
	}
}

- (void)URLSession:(NSURLSession *)session downloadTask:(NSURLSessionDownloadTask *)task didFinishDownloadingToURL:(NSURL *)location {
	BRSTaskState *st = [_tasks objectForKey:task];
	// a file of another process, or of a request that failed already: the system removes it
	if (!st || st.rc < 0 || !is2xx(statusOf(task)) || !st.call.saveFile)
		return;
	NSFileManager *fm	= NSFileManager.defaultManager;
	NSDictionary *attrs = [fm attributesOfItemAtPath:location.path error:NULL];
	if (st.call.maxLen && attrs.fileSize > st.call.maxLen) {
		st.rc = BRS_ERR_RANGE;
		return;
	}
	NSURL *to = [NSURL fileURLWithPath:st.call.saveFile];
	[fm removeItemAtURL:to error:NULL];
	if (![fm moveItemAtURL:location toURL:to error:NULL]) {
		st.rc = BRS_ERR_IO;
		return;
	}
	st.saved = YES;
}

- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error {
	BRSTaskState *st = [_tasks objectForKey:task];
	if (!st)
		return;
	[_tasks removeObjectForKey:task];
	[st.transfer task:task finished:st error:error];
}

// no redirects: a storage answers where it was asked (the 3xx is the answer, and an error)
- (void)URLSession:(NSURLSession *)session
							  task:(NSURLSessionTask *)task
		willPerformHTTPRedirection:(NSHTTPURLResponse *)response
						newRequest:(NSURLRequest *)request
				 completionHandler:(void (^)(NSURLRequest *))completionHandler {
	completionHandler(nil);
}

// the credentials go in every request's Authorization: a challenge means they were refused, and
// the 401 itself is the answer (no credential storage to ask)
- (void)URLSession:(NSURLSession *)session
					   task:(NSURLSessionTask *)task
		didReceiveChallenge:(NSURLAuthenticationChallenge *)challenge
		  completionHandler:(void (^)(NSURLSessionAuthChallengeDisposition, NSURLCredential *))completionHandler {
	completionHandler(NSURLSessionAuthChallengePerformDefaultHandling, nil);
}

@end


/* ==== a client's state, shared with its transfers ==== */

static NSArray<Class> *testProtocolClasses;
static NSUInteger backgroundTasks; // on the storage queue

@interface BRSClientCore : NSObject
@property(readonly) BRSStorageConfig *config;
@property(nullable) NSURLSession *session; // the foreground one
@property(atomic) BOOL cancelled;
@property BOOL noCondPut; // S3 answered a conditional PUT with 501 or 400: check with HEAD
// the transfers in flight, on the storage queue
@property(readonly) NSMutableSet<BRSTransfer *> *transfers;
// dir: the core's storage and its queue
@property brs_storage_t *dir;
@property(readonly) dispatch_queue_t dirQueue;
@end

@implementation BRSClientCore

- (instancetype)initWithConfig:(BRSStorageConfig *)config {
	if ((self = [super init])) {
		_config	   = config;
		_transfers = [NSMutableSet set];
		if (config.backend == BRSBackendDir)
			_dirQueue = dispatch_queue_create("net.jlab13.beresta.storage.dir", DISPATCH_QUEUE_SERIAL);
		else {
			NSURLSessionConfiguration *c = NSURLSessionConfiguration.ephemeralSessionConfiguration;
			c.URLCache					 = nil;
			c.HTTPCookieStorage			 = nil;
			c.HTTPShouldSetCookies		 = NO;
			c.URLCredentialStorage		 = nil;
			c.requestCachePolicy		 = NSURLRequestReloadIgnoringLocalCacheData;
			c.timeoutIntervalForRequest	 = idleTimeout;
			c.waitsForConnectivity		 = NO;
			if (testProtocolClasses)
				c.protocolClasses = [testProtocolClasses arrayByAddingObjectsFromArray:c.protocolClasses ?: @[]];
			_session = [NSURLSession sessionWithConfiguration:c delegate:BRSURLRouter.shared delegateQueue:storageQueue()];
		}
	}
	return self;
}

- (void)dealloc {
	brs_storage_free(_dir);
}

@end


/* ==== a request in flight ==== */

@implementation BRSTransfer {
	BRSClientCore *_core;
	BRSStorageConfig *_config;
	BRSStorageRequest *_req;
	void (^_completion)(BRSStorageResponse *);
	BOOL _background;
	NSUInteger _pageSize;
	NSDate *_deadline;
	BOOL _finished;
	NSURLSessionTask *_task;
	// LIST
	NSMutableArray<BRSStorageEntry *> *_entries;
}

- (instancetype)initWithCore:(BRSClientCore *)core
					 request:(BRSStorageRequest *)req
				  background:(BOOL)background
					pageSize:(NSUInteger)pageSize
				  completion:(void (^)(BRSStorageResponse *))completion {
	if ((self = [super init])) {
		_core		= core;
		_config		= core.config;
		_req		= req;
		_background = background;
		_pageSize	= pageSize;
		_completion = [completion copy];
		_entries	= [NSMutableArray array];
		// at least 64 KiB/s for the body: slower than any line we serve, and still an end
		uint64_t bytes = 0;
		if (req.kind == BRS_REQ_PUT)
			bytes = req.bodyPath ? [NSFileManager.defaultManager attributesOfItemAtPath:req.bodyPath error:NULL].fileSize : req.body.length;
		else if (req.kind == BRS_REQ_GET)
			bytes = req.maxLength;
		const uint64_t bodySeconds = MIN(bytes >> 16, (uint64_t)30 * 24 * 3600);
		_deadline				   = [NSDate dateWithTimeIntervalSinceNow:deadlineBase + (NSTimeInterval)bodySeconds];
	}
	return self;
}

/* the end */

- (void)finish:(BRSStorageResponse *)resp {
	if (_finished)
		return;
	_finished = YES;
	[_core.transfers removeObject:self];
	// the engine counts on it: no file but after a 200 (none is made otherwise, but one may be
	// left from before)
	if (_req.kind == BRS_REQ_GET && _req.savePath && resp.status != 200)
		unlink(_req.savePath.fileSystemRepresentation);
	BRSClientCore *core						 = _core;
	void (^completion)(BRSStorageResponse *) = _completion;
	_completion								 = nil;
	dispatch_async(dispatch_get_main_queue(), ^{
	  // cancelled on the main thread: whatever was on its way is not wanted
	  if (!core.cancelled)
		  completion(resp);
	});
}

- (void)fail:(int)rc {
	[self finish:[BRSStorageResponse failure:rc]];
}

- (void)answer:(int)status etag:(NSString *)etag body:(NSData *)body entries:(NSArray *)entries {
	[self finish:[[BRSStorageResponse alloc] initWithStatus:status error:0 body:body etag:etag entries:entries]];
}

- (void)cancel {
	_finished	= YES;
	_completion = nil;
	[_task cancel];
	_task = nil;
}

- (BOOL)pastDeadlineIn:(NSTimeInterval)seconds {
	return _deadline.timeIntervalSinceNow < seconds;
}

/* one call */

- (void)run:(BRSCall *)call then:(void (^)(BRSCallResult *r))then {
	[self run:call attempt:0 then:then];
}

- (void)run:(BRSCall *)call attempt:(int)attempt then:(void (^)(BRSCallResult *r))then {
	if (_finished)
		return;
	if ([self pastDeadlineIn:0])
		return then([BRSCallResult rc:BRS_ERR_NET]);
	NSURL *url = [NSURL URLWithString:call.url];
	if (!url)
		return then([BRSCallResult rc:BRS_ERR_INVALID]);
	if (call.bodyFile && access(call.bodyFile.fileSystemRepresentation, R_OK) != 0)
		return then([BRSCallResult rc:BRS_ERR_IO]);
	NSMutableURLRequest *r	  = [NSMutableURLRequest requestWithURL:url];
	r.HTTPMethod			  = call.method;
	r.timeoutInterval		  = idleTimeout;
	r.cachePolicy			  = NSURLRequestReloadIgnoringLocalCacheData;
	r.HTTPShouldHandleCookies = NO;
	[call.headers enumerateKeysAndObjectsUsingBlock:^(NSString *k, NSString *v, BOOL *stop) {
	  [r setValue:v forHTTPHeaderField:k];
	}];
	if (call.sign)
		call.sign(r);
	NSURLSession *session = call.background ? BRSURLRouter.shared.backgroundSession : _core.session;
	NSURLSessionTask *task;
	@try {
		if (call.bodyFile)
			task = [session uploadTaskWithRequest:r fromFile:[NSURL fileURLWithPath:call.bodyFile]];
		else if (call.body)
			task = [session uploadTaskWithRequest:r fromData:call.body];
		else if (call.saveFile)
			task = [session downloadTaskWithRequest:r];
		else
			task = [session dataTaskWithRequest:r];
	} @catch (NSException *e) {
		// a session invalidated by cancel takes no tasks
		task = nil;
	}
	if (!task)
		return then([BRSCallResult rc:BRS_ERR_NET]);
	if (call.background)
		backgroundTasks++;
	BRSTaskState *st	 = [[BRSTaskState alloc] init];
	st.transfer			 = self;
	st.call				 = call;
	st.then				 = then;
	st.attempt			 = attempt;
	task.taskDescription = [NSString stringWithFormat:@"%@ %u", launchID(), _req.requestID];
	[BRSURLRouter.shared.tasks setObject:st forKey:task];
	_task = task;
	[task resume];
	// the deadline of the whole request: a call still running then is stopped
	__weak BRSTransfer *weak		  = self;
	__weak NSURLSessionTask *weakTask = task;
	const NSTimeInterval in			  = MAX(_deadline.timeIntervalSinceNow, 0);
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(in * NSEC_PER_SEC)), storageDispatchQueue(), ^{
	  NSURLSessionTask *t = weakTask;
	  if (t)
		  [weak deadlineOf:t];
	});
}

- (void)deadlineOf:(NSURLSessionTask *)task {
	if (_finished || _task != task)
		return;
	BRSTaskState *st = [BRSURLRouter.shared.tasks objectForKey:task];
	if (st && st.rc == BRS_OK)
		st.rc = BRS_ERR_NET;
	[task cancel];
}

- (void)task:(NSURLSessionTask *)task finished:(BRSTaskState *)st error:(NSError *)error {
	if (_task == task)
		_task = nil;
	if (_finished)
		return;
	const NSInteger code = statusOf(task);
	int rc				 = st.rc;
	if (rc == BRS_OK) {
		if (error)
			rc = BRS_ERR_NET;
		else if (code == 401 || code == 403)
			rc = BRS_ERR_AUTH;
		else if (code == 413)
			rc = BRS_ERR_RANGE;
		else if (code < 100 || (code >= 500 && code != 501))
			rc = BRS_ERR_NET;
	}
	BRSCall *call = st.call;
	if (call.saveFile) {
		if (st.saved && (rc < 0 || !is2xx(code)))
			unlink(call.saveFile.fileSystemRepresentation);
		else if (!st.saved && rc == BRS_OK && is2xx(code)) {
			// an empty body may come without a file
			if (![NSFileManager.defaultManager createFileAtPath:call.saveFile contents:[NSData data] attributes:nil])
				rc = BRS_ERR_IO;
		}
	}
	if (rc == BRS_ERR_NET && call.retry && st.attempt == 0 && ![self pastDeadlineIn:retryPause]) {
		__weak BRSTransfer *weak	  = self;
		void (^then)(BRSCallResult *) = st.then;
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(retryPause * NSEC_PER_SEC)), storageDispatchQueue(), ^{
		  [weak run:call attempt:1 then:then];
		});
		return;
	}
	BRSCallResult *res = [[BRSCallResult alloc] init];
	res.rc			   = rc;
	res.status		   = code;
	res.response	   = [task.response isKindOfClass:NSHTTPURLResponse.class] ? (NSHTTPURLResponse *)task.response : nil;
	res.body		   = st.data;
	st.then(res);
}

- (BRSCall *)call:(NSString *)method url:(NSString *)url {
	BRSCall *c = [[BRSCall alloc] init];
	c.method   = method;
	c.url	   = url;
	c.headers  = _config.authorization ? @{@"Authorization" : _config.authorization} : @{};
	return c;
}

static void addHeader(BRSCall *c, NSString *name, NSString *value) {
	NSMutableDictionary *h = [c.headers mutableCopy];
	h[name]				   = value;
	c.headers			   = h;
}

// the ETag of an answer, normalized
- (NSString *)etagOf:(BRSCallResult *)r {
	return etagNormalized([r header:@"ETag"]);
}

/* the request */

- (void)start {
	const int rc = checkRequest(_req);
	if (rc < 0)
		return [self fail:rc];
	switch (_req.kind) {
	case BRS_REQ_GET:
		return [self get];
	case BRS_REQ_PUT:
		return _config.backend == BRSBackendS3 ? [self s3Put] : _config.backend == BRSBackendWebDAV ? [self davPut] : [self relayPut];
	case BRS_REQ_DELETE:
		return [self delete];
	case BRS_REQ_LIST:
		return _config.backend == BRSBackendS3		 ? [self s3ListFrom:nil used:0 pages:0]
			   : _config.backend == BRSBackendWebDAV ? [self davList]
													 : [self relayListFrom:nil used:0 pages:0 restarts:0];
	case BRS_REQ_NOTIFY:
		return _config.backend == BRSBackendRelay ? [self relayNotify] : [self answer:204 etag:nil body:nil entries:nil];
	}
	[self fail:BRS_ERR_INVALID];
}

// an answer a storage does not give: the relay's 400 is a request it refused
- (int)unexpected:(NSInteger)status {
	return status == 400 && _config.backend == BRSBackendRelay ? BRS_ERR_INVALID : BRS_ERR_NET;
}

- (NSString *)objectURL {
	switch (_config.backend) {
	case BRSBackendRelay:
		return [NSString stringWithFormat:@"%@/v1/o/%@", _config.root, _req.path];
	case BRSBackendS3:
		return [NSString stringWithFormat:@"%@/%@%@", _config.root, _config.prefix, _req.path];
	case BRSBackendWebDAV:
		return [_config.root stringByAppendingString:_req.path];
	case BRSBackendDir:
		break;
	}
	return @"";
}

// S3: x-amz-content-sha256 is the body's hash if in memory (the storage checks it), else
// UNSIGNED-PAYLOAD, as a file would be read twice
- (void)signS3:(BRSCall *)c payloadHash:(NSString *)hash {
	BRSStorageConfig *config = _config;
	c.sign					 = ^(NSMutableURLRequest *r) {
	  NSString *date  = amzDate([NSDate date]);
	  NSDictionary *h = @{@"x-amz-content-sha256" : hash, @"x-amz-date" : date};
	  [r setValue:hash forHTTPHeaderField:@"x-amz-content-sha256"];
	  [r setValue:date forHTTPHeaderField:@"x-amz-date"];
	  [r setValue:[BRSStorageClient sigV4AuthorizationForMethod:r.HTTPMethod
															URL:r.URL
														headers:h
														 region:config.region
													  accessKey:config.accessKey
													  secretKey:config.secretKey]
			  forHTTPHeaderField:@"Authorization"];
	};
}

- (BRSCall *)objectCall:(NSString *)method payloadHash:(NSString *)hash {
	BRSCall *c = [self call:method url:[self objectURL]];
	if (_config.backend == BRSBackendS3)
		[self signS3:c payloadHash:hash ?: emptyPayloadHash];
	return c;
}

- (void)get {
	BRSCall *c	 = [self objectCall:@"GET" payloadHash:nil];
	c.saveFile	 = _req.savePath;
	c.maxLen	 = _req.maxLength;
	c.retry		 = YES;
	c.background = _background && _req.savePath;
	if (_req.ifNoneMatch)
		addHeader(c, @"If-None-Match", etagHeader(_req.ifNoneMatch));
	[self run:c
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  if (r.status != 200 && r.status != 304 && r.status != 404)
				  return [self fail:[self unexpected:r.status]];
			  NSData *body = r.status == 200 && !self->_req.savePath ? r.body ?: [NSData data] : nil;
			  [self answer:(int)r.status etag:r.status != 404 ? [self etagOf:r] : nil body:body entries:nil];
			}];
}

- (BRSCall *)putCall:(BOOL)cond {
	NSString *hash = _req.bodyPath ? @"UNSIGNED-PAYLOAD" : sha256Hex(_req.body ?: [NSData data]);
	BRSCall *c	   = [self objectCall:@"PUT" payloadHash:hash];
	if (_req.bodyPath)
		c.bodyFile = _req.bodyPath;
	else
		c.body = _req.body ?: [NSData data];
	c.background = _background && _req.bodyPath;
	// a lost answer to a conditional PUT would turn its retry into a false 412
	c.retry = !cond;
	addHeader(c, @"Content-Type", @"application/octet-stream");
	if (cond)
		addHeader(c, @"If-None-Match", @"*");
	return c;
}

- (void)relayPut {
	[self run:[self putCall:_req.createOnly]
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  if (is2xx(r.status))
				  return [self answer:200 etag:[self etagOf:r] body:nil entries:nil];
			  if (r.status == 412)
				  return [self answer:412 etag:nil body:nil entries:nil];
			  [self fail:[self unexpected:r.status]];
			}];
}

// create_only on S3: If-None-Match: * (AWS, R2, MinIO, rclone); a storage that answers it with
// 501 or 400 is remembered and gets a HEAD and a plain PUT instead, which is not atomic
- (void)s3Put {
	if (!_req.createOnly)
		return [self s3PlainPut];
	if (_core.noCondPut)
		return [self s3HeadThenPut];
	[self run:[self putCall:YES]
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  if (is2xx(r.status))
				  return [self answer:200 etag:[self etagOf:r] body:nil entries:nil];
			  if (r.status == 412)
				  return [self answer:412 etag:nil body:nil entries:nil];
			  if (r.status != 501 && r.status != 400)
				  return [self fail:BRS_ERR_NET];
			  self->_core.noCondPut = YES;
			  [self s3HeadThenPut];
			}];
}

- (void)s3HeadThenPut {
	BRSCall *head = [self objectCall:@"HEAD" payloadHash:nil];
	head.retry	  = YES;
	[self run:head
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  if (r.status == 200)
				  return [self answer:412 etag:nil body:nil entries:nil];
			  if (r.status != 404)
				  return [self fail:BRS_ERR_NET];
			  [self s3PlainPut];
			}];
}

- (void)s3PlainPut {
	[self run:[self putCall:NO]
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  // a 412 without a condition is nonsense
			  if (!is2xx(r.status))
				  return [self fail:BRS_ERR_NET];
			  [self answer:200 etag:[self etagOf:r] body:nil entries:nil];
			}];
}

// WebDAV: create_only checks with HEAD first and then sends If-None-Match: *, atomic on the
// servers that honor it. A PUT into a missing collection (409, or 404 on some servers) makes
// the parents with MKCOL and goes once more
- (void)davPut {
	if (!_req.createOnly)
		return [self davPutAttempt:0];
	BRSCall *head = [self call:@"HEAD" url:[self objectURL]];
	head.retry	  = YES;
	[self run:head
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  if (is2xx(r.status))
				  return [self answer:412 etag:nil body:nil entries:nil];
			  if (r.status != 404)
				  return [self fail:BRS_ERR_NET];
			  [self davPutAttempt:0];
			}];
}

- (void)davPutAttempt:(int)attempt {
	[self run:[self putCall:_req.createOnly]
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  if ((r.status == 409 || r.status == 404) && attempt == 0)
				  return [self makeParentsThen:^{
					[self davPutAttempt:1];
				  }];
			  if (is2xx(r.status))
				  return [self answer:200 etag:[self etagOf:r] body:nil entries:nil];
			  if (r.status == 412)
				  return [self answer:412 etag:nil body:nil entries:nil];
			  [self fail:BRS_ERR_NET];
			}];
}

// one MKCOL: 2xx made, 405 there already, 301 there and wants a slash (we send one), 409 its
// parent missing; the status to then, anything else fails the request
- (void)mkcol:(NSString *)dir then:(void (^)(NSInteger status))then {
	BRSCall *c = [self call:@"MKCOL" url:[_config.root stringByAppendingString:dir]];
	c.retry	   = YES;
	[self run:c
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  if (!(is2xx(r.status) || r.status == 405 || r.status == 301 || r.status == 409))
				  return [self fail:BRS_ERR_NET];
			  then(r.status);
			}];
}

// MKCOL every directory of the path from the top. A 409 for the first one means the root itself
// is missing: it is made once too, as a folder named in the URI may well not exist yet
- (void)makeParentsThen:(void (^)(void))done {
	NSMutableArray<NSString *> *dirs = [NSMutableArray array];
	NSString *path					 = _req.path;
	for (NSUInteger i = 0; i < path.length; i++)
		if ([path characterAtIndex:i] == '/')
			[dirs addObject:[path substringToIndex:i + 1]];
	if (!dirs.count)
		return [self mkcol:@""
					  then:^(NSInteger status) {
						if (status == 409)
							return [self fail:BRS_ERR_NET];
						done();
					  }];
	[self mkcolDirs:dirs at:0 rootMade:NO then:done];
}

- (void)mkcolDirs:(NSArray<NSString *> *)dirs at:(NSUInteger)i rootMade:(BOOL)rootMade then:(void (^)(void))done {
	if (i == dirs.count)
		return done();
	[self mkcol:dirs[i]
			then:^(NSInteger status) {
			  if (status != 409)
				  return [self mkcolDirs:dirs at:i + 1 rootMade:rootMade then:done];
			  // only the first directory can miss its parent: the root
			  if (rootMade || i != 0)
				  return [self fail:BRS_ERR_NET];
			  [self mkcol:@""
					  then:^(NSInteger rootStatus) {
						if (rootStatus == 409)
							return [self fail:BRS_ERR_NET];
						[self mkcol:dirs[i]
								then:^(NSInteger again) {
								  if (again == 409)
									  return [self fail:BRS_ERR_NET];
								  [self mkcolDirs:dirs at:i + 1 rootMade:YES then:done];
								}];
					  }];
			}];
}

- (void)delete {
	BRSCall *c = [self objectCall:@"DELETE" payloadHash:nil];
	c.retry	   = YES;
	[self run:c
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  if (!is2xx(r.status) && r.status != 404)
				  return [self fail:[self unexpected:r.status]];
			  [self answer:204 etag:nil body:nil entries:nil];
			}];
}

- (void)relayNotify {
	BRSCall *c = [self call:@"POST" url:[_config.root stringByAppendingString:@"/v1/notify"]];
	c.body	   = _req.body;
	addHeader(c, @"Content-Type", @"application/json");
	[self run:c
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  if (!is2xx(r.status))
				  return [self fail:[self unexpected:r.status]];
			  [self answer:204 etag:nil body:nil entries:nil];
			}];
}

/* lists */

// an entry from its raw name (without a trailing '/'): names that are no valid segment are
// left out; a directory has size 0 and no ETag. BRS_ERR_RANGE past LIST_ENTRIES_MAX
- (int)addEntry:(NSString *)name dir:(BOOL)dir size:(uint64_t)size etag:(NSString *)etag {
	const char *s = name.UTF8String;
	if (!s || !segValid(s, strlen(s)))
		return BRS_OK;
	if (_entries.count >= LIST_ENTRIES_MAX)
		return BRS_ERR_RANGE;
	[_entries addObject:[[BRSStorageEntry alloc] initWithName:dir ? [name stringByAppendingString:@"/"] : name
														 size:dir ? 0 : size
														 etag:dir ? nil : etagNormalized(etag)]];
	return BRS_OK;
}

// sorted by name, bytewise; S3 may list a key twice, the relay a directory on two pages
- (void)answerList {
	[_entries sortUsingComparator:^NSComparisonResult(BRSStorageEntry *a, BRSStorageEntry *b) {
	  return strcmp(a.name.UTF8String, b.name.UTF8String) < 0	? NSOrderedAscending
			 : strcmp(a.name.UTF8String, b.name.UTF8String) > 0 ? NSOrderedDescending
																: NSOrderedSame;
	}];
	NSMutableArray<BRSStorageEntry *> *unique = [NSMutableArray arrayWithCapacity:_entries.count];
	for (BRSStorageEntry *e in _entries)
		if (!unique.count || ![unique.lastObject.name isEqualToString:e.name])
			[unique addObject:e];
	[self answer:200 etag:nil body:nil entries:unique];
}

// the relay: lines "<name>\t<size>\t<etag>\n", directories "<name>/\t0\t-"
- (int)parseRelayList:(NSData *)data {
	NSString *text = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
	if (!text)
		return BRS_ERR_CORRUPT;
	for (NSString *line in [text componentsSeparatedByString:@"\n"]) {
		if (!line.length)
			continue;
		NSArray<NSString *> *f = [line componentsSeparatedByString:@"\t"];
		if (f.count < 3 || !f[0].length || !f[1].length)
			return BRS_ERR_CORRUPT;
		uint64_t size = 0;
		for (NSUInteger i = 0; i < f[1].length; i++) {
			const unichar c = [f[1] characterAtIndex:i];
			if (c < '0' || c > '9' || size > (UINT64_MAX - 9) / 10)
				return BRS_ERR_CORRUPT;
			size = size * 10 + (uint64_t)(c - '0');
		}
		NSString *name = f[0];
		const BOOL dir = [name hasSuffix:@"/"];
		if (dir)
			name = [name substringToIndex:name.length - 1];
		// a tab in the ETag stays in it, as the core reads to the end of the line
		NSString *etag = [[f subarrayWithRange:NSMakeRange(2, f.count - 2)] componentsJoinedByString:@"\t"];
		if ([etag hasSuffix:@"\r"])
			etag = [etag substringToIndex:etag.length - 1];
		if ([etag isEqualToString:@"-"])
			etag = nil;
		const int rc = [self addEntry:name dir:dir size:size etag:etag];
		if (rc < 0)
			return rc;
	}
	return BRS_OK;
}

// page after page while the relay answers with a Relay-Cursor. A cursor R2 no longer takes is a
// 400: the listing starts over (a few times, the entries so far dropped)
- (void)relayListFrom:(NSString *)cursor used:(uint64_t)used pages:(unsigned)pages restarts:(unsigned)restarts {
	const uint64_t cap = listCap(LIST_PAGE_MAX, _req.maxLength, used);
	if (!cap)
		return [self fail:BRS_ERR_RANGE];
	NSMutableString *url = [NSMutableString stringWithFormat:@"%@/v1/l/%@", _config.root, _req.path];
	NSString *sep		 = @"?";
	if (_pageSize) {
		[url appendFormat:@"%@limit=%lu", sep, (unsigned long)_pageSize];
		sep = @"&";
	}
	if (cursor.length)
		[url appendFormat:@"%@cursor=%@", sep, queryEncode(cursor)];
	BRSCall *c = [self call:@"GET" url:url];
	c.maxLen   = cap;
	c.retry	   = YES;
	[self run:c
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  NSString *next = [[r header:@"Relay-Cursor"] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
			  if (r.status == 400 && pages > 0 && restarts < LIST_RESTARTS) {
				  [self->_entries removeAllObjects];
				  return [self relayListFrom:nil used:0 pages:0 restarts:restarts + 1];
			  }
			  if (r.status != 200)
				  return [self fail:[self unexpected:r.status]];
			  const int rc = [self parseRelayList:r.body ?: [NSData data]];
			  if (rc < 0)
				  return [self fail:rc];
			  if (!next.length)
				  return [self answerList];
			  if (pages + 1 >= LIST_PAGES_MAX)
				  return [self fail:BRS_ERR_RANGE];
			  [self relayListFrom:next used:used + r.body.length pages:pages + 1 restarts:restarts];
			}];
}

// ListObjectsV2 with the delimiter '/': the query in the canonical order of SigV4 (sorted, fully
// encoded), as it is signed
- (void)s3ListFrom:(NSString *)token used:(uint64_t)used pages:(unsigned)pages {
	if (pages >= LIST_PAGES_MAX)
		return [self fail:BRS_ERR_RANGE];
	const uint64_t cap = listCap(LIST_PAGE_MAX, _req.maxLength, used);
	if (!cap)
		return [self fail:BRS_ERR_RANGE];
	NSString *listPrefix = [_config.prefix stringByAppendingString:_req.path];
	NSMutableString *url = [NSMutableString stringWithFormat:@"%@%@?", _config.root, _config.virtualHost ? @"/" : @""];
	if (token)
		[url appendFormat:@"continuation-token=%@&", queryEncode(token)];
	[url appendString:@"delimiter=%2F&list-type=2"];
	if (_pageSize)
		[url appendFormat:@"&max-keys=%lu", (unsigned long)_pageSize];
	[url appendFormat:@"&prefix=%@", queryEncode(listPrefix)];
	BRSCall *c = [self call:@"GET" url:url];
	c.maxLen   = cap;
	c.retry	   = YES;
	[self signS3:c payloadHash:emptyPayloadHash];
	[self run:c
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  // only a missing bucket answers 404 here: a configuration to fix, not a list
			  if (r.status == 404)
				  return [self fail:BRS_ERR_NOTFOUND];
			  if (r.status != 200)
				  return [self fail:BRS_ERR_NET];
			  BRSListXML *x = [BRSListXML parse:r.body ?: [NSData data] dav:NO];
			  if (x.rc < 0)
				  return [self fail:x.rc];
			  for (BRSRawEntry *e in x.items) {
				  if (![e.name hasPrefix:listPrefix])
					  continue;
				  NSString *name = [e.name substringFromIndex:listPrefix.length];
				  if (e.dir && [name hasSuffix:@"/"])
					  name = [name substringToIndex:name.length - 1];
				  // the directory's own marker object, and anything deeper
				  if (!name.length || [name containsString:@"/"])
					  continue;
				  const int rc = [self addEntry:name dir:e.dir size:e.size etag:e.etag];
				  if (rc < 0)
					  return [self fail:rc];
			  }
			  if (!x.truncated)
				  return [self answerList];
			  // a server that pages without moving on would loop forever
			  if (!x.token.length || [x.token isEqualToString:token])
				  return [self fail:BRS_ERR_CORRUPT];
			  [self s3ListFrom:x.token used:used + r.body.length pages:pages + 1];
			}];
}

static NSString *trimSlash(NSString *s) {
	while ([s hasSuffix:@"/"])
		s = [s substringToIndex:s.length - 1];
	return s;
}

// PROPFIND, Depth 1: the shortest path of the answer is the collection itself (servers behind a
// rewriting proxy may answer with other paths than were asked for), the rest its children
- (void)davList {
	BRSCall *c = [self call:@"PROPFIND" url:[_config.root stringByAppendingString:_req.path]];
	c.body	   = [propfindBody dataUsingEncoding:NSUTF8StringEncoding];
	c.maxLen   = listCap(DAV_LIST_MAX, _req.maxLength, 0);
	c.retry	   = YES;
	addHeader(c, @"Depth", @"1");
	addHeader(c, @"Content-Type", @"application/xml; charset=utf-8");
	[self run:c
			then:^(BRSCallResult *r) {
			  if (r.rc < 0)
				  return [self fail:r.rc];
			  if (r.status == 404)
				  return [self answerList];
			  if (r.status != 207 && r.status != 200)
				  return [self fail:BRS_ERR_NET];
			  BRSListXML *x = [BRSListXML parse:r.body ?: [NSData data] dav:YES];
			  if (x.rc < 0)
				  return [self fail:x.rc];
			  NSString *me = nil;
			  for (BRSRawEntry *e in x.items) {
				  NSString *p = trimSlash(e.name);
				  if (!me || p.length < me.length)
					  me = p;
			  }
			  for (BRSRawEntry *e in x.items) {
				  NSString *p = trimSlash(e.name);
				  if (p.length <= me.length + 1 || ![p hasPrefix:me] || [p characterAtIndex:me.length] != '/')
					  continue;
				  NSString *name = [p substringFromIndex:me.length + 1];
				  if ([name containsString:@"/"])
					  continue;
				  const int rc = [self addEntry:name dir:e.dir size:e.size etag:e.etag];
				  if (rc < 0)
					  return [self fail:rc];
			  }
			  [self answerList];
			}];
}

@end


/* ==== the client ==== */

@implementation BRSStorageClient {
	BRSClientCore *_core;
}

+ (NSArray<Class> *)protocolClasses {
	return testProtocolClasses;
}

+ (void)setProtocolClasses:(NSArray<Class> *)classes {
	testProtocolClasses = [classes copy];
}

+ (NSUInteger)backgroundTaskCount {
	__block NSUInteger n;
	dispatch_sync(storageDispatchQueue(), ^{
	  n = backgroundTasks;
	});
	return n;
}

+ (instancetype)clientWithURI:(NSString *)uri relaySecret:(NSString *)relaySecret error:(int *)error {
	BRSStorageConfig *config = configForURI(uri, relaySecret);
	if (!config) {
		if (error)
			*error = BRS_ERR_INVALID;
		return nil;
	}
	BRSClientCore *core = [[BRSClientCore alloc] initWithConfig:config];
	if (config.backend == BRSBackendDir) {
		brs_storage_t *st = NULL;
		const int rc	  = brs_storage_open(uri.UTF8String, NULL, &st);
		if (rc < 0) {
			if (error)
				*error = rc;
			return nil;
		}
		core.dir = st;
	}
	BRSStorageClient *client = [[BRSStorageClient alloc] init];
	client->_core			 = core;
	return client;
}

- (void)dealloc {
	[self cancel];
}

- (void)perform:(BRSStorageRequest *)request completion:(void (^)(BRSStorageResponse *))completion {
	BRSClientCore *core = _core;
	if (core.cancelled)
		return;
	if (core.config.backend == BRSBackendDir)
		return [self performInDir:request completion:completion];
	const BOOL background	  = _backgroundTransfers;
	const NSUInteger pageSize = _listPageSize;
	dispatch_async(storageDispatchQueue(), ^{
	  if (core.cancelled)
		  return;
	  BRSTransfer *t = [[BRSTransfer alloc] initWithCore:core
												 request:request
											  background:background
												pageSize:pageSize
											  completion:completion];
	  [core.transfers addObject:t];
	  [t start];
	});
}

// the core's directory storage, blocking, on a queue of the client's own
- (void)performInDir:(BRSStorageRequest *)request completion:(void (^)(BRSStorageResponse *))completion {
	BRSClientCore *core = _core;
	dispatch_async(core.dirQueue, ^{
	  if (core.cancelled)
		  return;
	  struct brs_req_t req = {
			  .id			 = request.requestID,
			  .kind			 = request.kind,
			  .path			 = request.path.UTF8String,
			  .body			 = request.body.bytes,
			  .body_len		 = request.body.length,
			  .body_path	 = request.bodyPath.fileSystemRepresentation,
			  .create_only	 = request.createOnly,
			  .if_none_match = request.ifNoneMatch.UTF8String,
			  .save_path	 = request.savePath.fileSystemRepresentation,
			  .max_len		 = request.maxLength,
	  };
	  if (request.body && !req.body)
		  req.body = (const uint8_t *)"";
	  struct brs_resp_t resp;
	  const int rc = brs_storage_exec(core.dir, &req, &resp);
	  BRSStorageResponse *out;
	  if (rc < 0)
		  out = [BRSStorageResponse failure:resp.err ?: rc];
	  else {
		  NSMutableArray *entries = nil;
		  if (resp.entries) {
			  entries = [NSMutableArray arrayWithCapacity:resp.n_entries];
			  for (size_t i = 0; i < resp.n_entries; i++)
				  [entries addObject:[[BRSStorageEntry alloc]
											 initWithName:[NSString stringWithUTF8String:resp.entries[i].name]
													 size:resp.entries[i].size
													 etag:resp.entries[i].etag ? [NSString stringWithUTF8String:resp.entries[i].etag]
																			   : nil]];
		  } else if (request.kind == BRS_REQ_LIST && resp.status == 200)
			  entries = [NSMutableArray array];
		  out = [[BRSStorageResponse alloc] initWithStatus:resp.status
													 error:resp.err
													  body:resp.body ? [NSData dataWithBytes:resp.body length:resp.body_len] : nil
													  etag:resp.etag ? [NSString stringWithUTF8String:resp.etag] : nil
												   entries:entries];
	  }
	  dispatch_async(dispatch_get_main_queue(), ^{
		if (!core.cancelled)
			completion(out);
	  });
	});
}

- (void)cancel {
	BRSClientCore *core = _core;
	if (core.cancelled)
		return;
	core.cancelled = YES;
	[core.session invalidateAndCancel];
	dispatch_async(storageDispatchQueue(), ^{
	  for (BRSTransfer *t in core.transfers.allObjects)
		  [t cancel];
	  [core.transfers removeAllObjects];
	});
}

+ (BOOL)handleEventsForBackgroundURLSession:(NSString *)identifier completionHandler:(void (^)(void))handler {
	return [BRSURLRouter.shared handleEvents:identifier completionHandler:handler];
}


/* ==== SigV4 ==== */

+ (NSString *)sigV4AuthorizationForMethod:(NSString *)method
									  URL:(NSURL *)url
								  headers:(NSDictionary<NSString *, NSString *> *)headers
								   region:(NSString *)region
								accessKey:(NSString *)accessKey
								secretKey:(NSString *)secretKey {
	NSMutableDictionary<NSString *, NSString *> *h = [NSMutableDictionary dictionary];
	[headers enumerateKeysAndObjectsUsingBlock:^(NSString *k, NSString *v, BOOL *stop) {
	  h[k.lowercaseString] = [v stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
	}];
	h[@"host"]						  = authorityOf(url.absoluteString);
	NSString *date					  = h[@"x-amz-date"] ?: @"";
	NSString *day					  = date.length >= 8 ? [date substringToIndex:8] : date;
	NSArray<NSString *> *ns			  = [h.allKeys sortedArrayUsingSelector:@selector(compare:)];
	NSMutableString *canonicalHeaders = [NSMutableString string];
	for (NSString *n in ns)
		[canonicalHeaders appendFormat:@"%@:%@\n", n, h[n]];
	NSString *signedHeaders = [ns componentsJoinedByString:@";"];

	NSURLComponents *c				   = [NSURLComponents componentsWithURL:url resolvingAgainstBaseURL:NO];
	NSString *path					   = c.percentEncodedPath.length ? c.percentEncodedPath : @"/";
	NSMutableArray<NSString *> *params = [NSMutableArray array];
	for (NSString *kv in [c.percentEncodedQuery componentsSeparatedByString:@"&"])
		if (kv.length)
			[params addObject:[kv containsString:@"="] ? kv : [kv stringByAppendingString:@"="]];
	[params sortUsingComparator:^NSComparisonResult(NSString *a, NSString *b) {
	  NSString *ka = [a substringToIndex:[a rangeOfString:@"="].location], *kb = [b substringToIndex:[b rangeOfString:@"="].location];
	  const int byKey = strcmp(ka.UTF8String, kb.UTF8String);
	  const int all	  = byKey ? byKey : strcmp(a.UTF8String, b.UTF8String);
	  return all < 0 ? NSOrderedAscending : all > 0 ? NSOrderedDescending : NSOrderedSame;
	}];

	NSString *canonical = [NSString stringWithFormat:@"%@\n%@\n%@\n%@\n%@\n%@", method, path, [params componentsJoinedByString:@"&"],
			canonicalHeaders, signedHeaders, h[@"x-amz-content-sha256"] ?: emptyPayloadHash];
	NSString *scope		= [NSString stringWithFormat:@"%@/%@/s3/aws4_request", day, region];
	NSString *toSign	= [NSString
			stringWithFormat:@"AWS4-HMAC-SHA256\n%@\n%@\n%@", date, scope, sha256Hex([canonical dataUsingEncoding:NSUTF8StringEncoding])];
	NSData *key			= [[@"AWS4" stringByAppendingString:secretKey] dataUsingEncoding:NSUTF8StringEncoding];
	for (NSString *part in @[ day, region, @"s3", @"aws4_request" ])
		key = hmacSHA256(key, part);
	NSData *sig = hmacSHA256(key, toSign);
	return [NSString stringWithFormat:@"AWS4-HMAC-SHA256 Credential=%@/%@, SignedHeaders=%@, Signature=%@", accessKey, scope, signedHeaders,
			hexOf(sig.bytes, sig.length)];
}

@end
