#import "BRSSyncTestSupport.h"

#import <CommonCrypto/CommonDigest.h>

@implementation BRSMemorySecrets

- (instancetype)init {
	if ((self = [super init]))
		_items = [NSMutableDictionary dictionary];
	return self;
}

- (NSString *)secretForAccount:(NSString *)account {
	return _items[account];
}

- (BOOL)setSecret:(NSString *)secret forAccount:(NSString *)account error:(NSError **)error {
	_items[account] = secret;
	return YES;
}

@end

static NSMutableDictionary<NSValue *, NSString *> *suites;

NSUserDefaults *BRSTestDefaults(void) {
	NSString *name			 = [@"net.jlab13.beresta.tests." stringByAppendingString:NSUUID.UUID.UUIDString];
	NSUserDefaults *defaults = [[NSUserDefaults alloc] initWithSuiteName:name];
	if (!suites)
		suites = [NSMutableDictionary dictionary];
	suites[[NSValue valueWithNonretainedObject:defaults]] = name;
	return defaults;
}

void BRSRemoveDefaults(NSUserDefaults *defaults) {
	NSValue *k	   = [NSValue valueWithNonretainedObject:defaults];
	NSString *name = suites[k];
	if (!name)
		return;
	[defaults removePersistentDomainForName:name];
	[suites removeObjectForKey:k];
}

NSData *BRSTestKey(void) {
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	return [NSData dataWithBytes:key length:sizeof key];
}

BRSLibrary *BRSTestLibrary(NSString *dir, NSString *name, NSData *key) {
	NSError *error = nil;
	return [BRSLibrary openAtPath:[[dir stringByAppendingPathComponent:name] stringByAppendingPathComponent:@"lib.db"]
							  key:key
					   deviceName:name
							error:&error];
}

NSString *BRSTestRelaySecret(BRSLibrary *library) {
	char secret[BRS_RELAY_SECRET_LEN + 1];
	brs_lib_relay_secret(library.handle, secret);
	return [NSString stringWithUTF8String:secret];
}

BOOL BRSSpinUntil(NSTimeInterval timeout, BOOL (^cond)(void)) {
	NSDate *end = [NSDate dateWithTimeIntervalSinceNow:timeout];
	while (!cond() && end.timeIntervalSinceNow > 0)
		[NSRunLoop.mainRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
	return cond();
}


/* ==== the HTTP stub ==== */

@implementation BRSTestHTTPResponse

+ (instancetype)status:(NSInteger)status headers:(NSDictionary *)headers body:(NSData *)body {
	BRSTestHTTPResponse *r = [[BRSTestHTTPResponse alloc] init];
	r->_status			   = status;
	r->_headers			   = [headers copy];
	r->_body			   = [body copy];
	return r;
}

+ (instancetype)failure {
	return [[BRSTestHTTPResponse alloc] init];
}

@end

@implementation BRSTestHTTPRequest

- (instancetype)initWithRequest:(NSURLRequest *)request body:(NSData *)body {
	if ((self = [super init])) {
		_request = request;
		_body	 = body;
	}
	return self;
}

- (NSString *)method {
	return _request.HTTPMethod ?: @"GET";
}

- (NSString *)url {
	return _request.URL.absoluteString;
}

- (NSString *)header:(NSString *)name {
	return [_request valueForHTTPHeaderField:name];
}

- (NSString *)description {
	return [NSString stringWithFormat:@"%@ %@", self.method, self.url];
}

@end

static BRSTestHTTPHandler stubHandler;
static NSMutableArray<BRSTestHTTPRequest *> *stubRequests;

@implementation BRSTestHTTP

+ (BRSTestHTTPHandler)handler {
	@synchronized(self) {
		return stubHandler;
	}
}

+ (void)setHandler:(BRSTestHTTPHandler)handler {
	@synchronized(self) {
		stubHandler = [handler copy];
	}
}

+ (NSArray<BRSTestHTTPRequest *> *)requests {
	@synchronized(self) {
		return [stubRequests copy] ?: @[];
	}
}

+ (void)reset {
	@synchronized(self) {
		stubHandler	 = nil;
		stubRequests = nil;
	}
}

+ (BOOL)canInitWithRequest:(NSURLRequest *)request {
	NSString *scheme = request.URL.scheme.lowercaseString;
	return self.handler && ([scheme isEqualToString:@"http"] || [scheme isEqualToString:@"https"]);
}

+ (NSURLRequest *)canonicalRequestForRequest:(NSURLRequest *)request {
	return request;
}

- (void)startLoading {
	NSData *body = self.request.HTTPBody;
	if (!body && self.request.HTTPBodyStream) {
		NSMutableData *d  = [NSMutableData data];
		NSInputStream *in = self.request.HTTPBodyStream;
		uint8_t buf[16384];
		[in open];
		for (NSInteger n; (n = [in read:buf maxLength:sizeof buf]) > 0;)
			[d appendBytes:buf length:(NSUInteger)n];
		[in close];
		body = d;
	}
	BRSTestHTTPRequest *rec = [[BRSTestHTTPRequest alloc] initWithRequest:self.request body:body ?: [NSData data]];
	BRSTestHTTPHandler handler;
	@synchronized(BRSTestHTTP.class) {
		if (!stubRequests)
			stubRequests = [NSMutableArray array];
		[stubRequests addObject:rec];
		handler = stubHandler;
	}
	BRSTestHTTPResponse *resp = handler ? handler(rec) : [BRSTestHTTPResponse failure];
	if (resp.status == 0) {
		[self.client URLProtocol:self
				didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorCannotConnectToHost userInfo:nil]];
		return;
	}
	NSMutableDictionary *headers = [resp.headers mutableCopy] ?: [NSMutableDictionary dictionary];
	if (!resp.chunked)
		headers[@"Content-Length"] = [NSString stringWithFormat:@"%lu", (unsigned long)resp.body.length];
	NSHTTPURLResponse *r = [[NSHTTPURLResponse alloc] initWithURL:self.request.URL
													   statusCode:resp.status
													  HTTPVersion:@"HTTP/1.1"
													 headerFields:headers];
	[self.client URLProtocol:self didReceiveResponse:r cacheStoragePolicy:NSURLCacheStorageNotAllowed];
	NSData *data = resp.body;
	for (NSUInteger at = 0; at < data.length;) {
		const NSUInteger n = resp.chunked ? MIN((NSUInteger)4096, data.length - at) : data.length;
		[self.client URLProtocol:self didLoadData:[data subdataWithRange:NSMakeRange(at, n)]];
		at += n;
	}
	[self.client URLProtocolDidFinishLoading:self];
}

- (void)stopLoading {
}

@end


/* ==== the relay in memory ==== */

@implementation BRSTestRelay {
	NSMutableDictionary<NSString *, NSData *> *_store;
	NSMutableArray<NSString *> *_notifications;
}

- (instancetype)initWithSecret:(NSString *)secret {
	if ((self = [super init])) {
		_secret		   = [secret copy];
		_maxPage	   = 1000;
		_store		   = [NSMutableDictionary dictionary];
		_notifications = [NSMutableArray array];
	}
	return self;
}

- (NSArray<NSString *> *)notifications {
	@synchronized(self) {
		return [_notifications copy];
	}
}

- (NSDictionary<NSString *, NSData *> *)objects {
	@synchronized(self) {
		return [_store copy];
	}
}

// R2's is the MD5 of the content: any digest shows the same behaviour
static NSString *etagOf(NSData *d) {
	uint8_t h[CC_SHA256_DIGEST_LENGTH];
	CC_SHA256(d.bytes, (CC_LONG)d.length, h);
	NSMutableString *s = [NSMutableString string];
	for (int i = 0; i < 16; i++)
		[s appendFormat:@"%02x", h[i]];
	return s;
}

static BRSTestHTTPResponse *text(NSInteger status, NSString *s, NSDictionary *headers) {
	return [BRSTestHTTPResponse status:status headers:headers body:[s dataUsingEncoding:NSUTF8StringEncoding]];
}

static NSString *query(NSURLComponents *c, NSString *name) {
	for (NSURLQueryItem *q in c.queryItems)
		if ([q.name isEqualToString:name])
			return q.value;
	return nil;
}

- (BRSTestHTTPResponse *)respond:(BRSTestHTTPRequest *)r {
	@synchronized(self) {
		if (![[r header:@"Authorization"] isEqualToString:[@"Bearer " stringByAppendingString:_secret]])
			return text(401, @"unauthorized\n", @{@"WWW-Authenticate" : @"Bearer"});
		NSURLComponents *c = [NSURLComponents componentsWithURL:r.request.URL resolvingAgainstBaseURL:NO];
		NSString *route	   = c.percentEncodedPath;
		if ([route hasPrefix:@"/v1/o/"]) {
			NSString *path = [route substringFromIndex:6];
			if (!path.length || [path hasSuffix:@"/"] || [path containsString:@".."])
				return text(400, @"bad path\n", nil);
			NSString *inm = [r header:@"If-None-Match"];
			NSData *obj	  = _store[path];
			if ([r.method isEqualToString:@"GET"]) {
				if (!obj)
					return text(404, @"not found\n", nil);
				NSString *etag = etagOf(obj);
				NSString *tag  = [[inm stringByReplacingOccurrencesOfString:@"W/" withString:@""] stringByReplacingOccurrencesOfString:@"\""
																															withString:@""];
				if ([tag isEqualToString:etag])
					return [BRSTestHTTPResponse status:304 headers:@{@"ETag" : [NSString stringWithFormat:@"\"%@\"", etag]} body:nil];
				return [BRSTestHTTPResponse
						 status:200
						headers:@{@"ETag" : [NSString stringWithFormat:@"\"%@\"", etag], @"Content-Type" : @"application/octet-stream"}
						   body:obj];
			}
			if ([r.method isEqualToString:@"PUT"]) {
				if (inm && ![inm isEqualToString:@"*"])
					return text(400, @"unsupported condition\n", nil);
				if (inm && obj)
					return text(412, @"exists\n", nil);
				_store[path] = r.body;
				return [BRSTestHTTPResponse status:200 headers:@{@"ETag" : [NSString stringWithFormat:@"\"%@\"", etagOf(r.body)]} body:nil];
			}
			if ([r.method isEqualToString:@"DELETE"]) {
				[_store removeObjectForKey:path];
				return [BRSTestHTTPResponse status:204 headers:nil body:nil];
			}
			return text(405, @"method not allowed\n", nil);
		}
		if ([route hasPrefix:@"/v1/l/"] && [r.method isEqualToString:@"GET"]) {
			NSString *dir = [route substringFromIndex:6];
			if (dir.length && ![dir hasSuffix:@"/"])
				return text(400, @"bad path\n", nil);
			NSMutableSet<NSString *> *names = [NSMutableSet set];
			for (NSString *key in _store) {
				if (![key hasPrefix:dir])
					continue;
				NSString *rest = [key substringFromIndex:dir.length];
				NSRange slash  = [rest rangeOfString:@"/"];
				[names addObject:slash.location == NSNotFound ? rest : [rest substringToIndex:slash.location + 1]];
			}
			NSArray<NSString *> *sorted = [names.allObjects sortedArrayUsingSelector:@selector(compare:)];
			NSString *after				= nil;
			NSString *cursor			= query(c, @"cursor");
			if (cursor) {
				NSData *d = [[NSData alloc] initWithBase64EncodedString:cursor options:0];
				after	  = d ? [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] : nil;
				if (!after)
					return text(400, @"bad cursor\n", nil);
			}
			NSUInteger limit	  = query(c, @"limit") ? (NSUInteger)query(c, @"limit").integerValue : 1000;
			limit				  = MIN(limit, _maxPage);
			NSMutableString *body = [NSMutableString string];
			NSString *last		  = nil;
			NSUInteger n		  = 0;
			BOOL more			  = NO;
			for (NSString *name in sorted) {
				if (after && [name compare:after] != NSOrderedDescending)
					continue;
				if (n == limit) {
					more = YES;
					break;
				}
				if ([name hasSuffix:@"/"])
					[body appendFormat:@"%@\t0\t-\n", name];
				else {
					NSData *obj = _store[[dir stringByAppendingString:name]];
					[body appendFormat:@"%@\t%lu\t\"%@\"\n", name, (unsigned long)obj.length, etagOf(obj)];
				}
				last = name;
				n++;
			}
			NSMutableDictionary *headers = [NSMutableDictionary dictionaryWithObject:@"text/plain; charset=utf-8" forKey:@"Content-Type"];
			if (more)
				headers[@"Relay-Cursor"] = [[last dataUsingEncoding:NSUTF8StringEncoding] base64EncodedStringWithOptions:0];
			return text(200, body, headers);
		}
		if ([route isEqualToString:@"/v1/notify"] && [r.method isEqualToString:@"POST"]) {
			[_notifications addObject:[[NSString alloc] initWithData:r.body encoding:NSUTF8StringEncoding] ?: @""];
			return [BRSTestHTTPResponse status:204 headers:nil body:nil];
		}
		return text(404, @"not found\n", nil);
	}
}

@end
