#import "Sync/BRSSyncSettings.h"

#import "Core/BRSKeychain.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)

// the Keychain accounts of the secrets
static NSString *const s3SecretAccount		 = @"sync-s3-secret-key";
static NSString *const webdavPasswordAccount = @"sync-webdav-password";

static NSString *const kindNames[] = {
		[BRSStorageKindNone]   = @"none",
		[BRSStorageKindFolder] = @"folder",
		[BRSStorageKindS3]	   = @"s3",
		[BRSStorageKindWebDAV] = @"webdav",
		[BRSStorageKindRelay]  = @"relay",
};


/* ==== helpers ==== */

NSString *BRSPercentEncode(NSString *s) {
	static NSCharacterSet *unreserved;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  unreserved =
			  [NSCharacterSet characterSetWithCharactersInString:@"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~"];
	});
	return [s stringByAddingPercentEncodingWithAllowedCharacters:unreserved] ?: @"";
}

// a path keeps its slashes; every segment is encoded like the rest
static NSString *encodePath(NSString *path) {
	NSMutableArray *parts = [NSMutableArray array];
	for (NSString *seg in [path componentsSeparatedByString:@"/"])
		[parts addObject:BRSPercentEncode(seg)];
	return [parts componentsJoinedByString:@"/"];
}

static NSString *trim(NSString *_Nullable s) {
	return [s stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet] ?: @"";
}

// the core sends secrets over plain http only to these (src/transport/http.c)
static BOOL isLoopback(NSString *host) {
	NSString *h = host.lowercaseString;
	if ([h hasPrefix:@"["] && [h hasSuffix:@"]"])
		h = [h substringWithRange:NSMakeRange(1, h.length - 2)];
	if ([h isEqualToString:@"localhost"] || [h isEqualToString:@"::1"])
		return YES;
	NSArray<NSString *> *quad = [h componentsSeparatedByString:@"."];
	if (quad.count != 4 || ![quad[0] isEqualToString:@"127"])
		return NO;
	for (NSString *q in quad)
		if (q.length == 0 || q.length > 3 ||
				[q rangeOfCharacterFromSet:NSCharacterSet.decimalDigitCharacterSet.invertedSet].location != NSNotFound ||
				q.integerValue > 255)
			return NO;
	return YES;
}

// an http(s) URL that the user typed, maybe without its scheme, maybe with spaces or letters
// that need escaping
static NSURLComponents *_Nullable parseURL(NSString *typed) {
	NSString *s = trim(typed);
	if (!s.length)
		return nil;
	if ([s rangeOfString:@"://"].location == NSNotFound)
		s = [@"https://" stringByAppendingString:s];
	NSURLComponents *c = [NSURLComponents componentsWithString:s];
	if (!c)
		c = [NSURLComponents
				componentsWithString:[s stringByAddingPercentEncodingWithAllowedCharacters:NSCharacterSet.URLFragmentAllowedCharacterSet]];
	NSString *scheme = c.scheme.lowercaseString;
	if (!c || !c.host.length || !([scheme isEqualToString:@"https"] || [scheme isEqualToString:@"http"]))
		return nil;
	return c;
}

// host[:port] as it goes into a URI, IPv6 in brackets
static NSString *authority(NSURLComponents *c) {
	NSString *host = c.percentEncodedHost ?: @"";
	if ([host containsString:@":"] && ![host hasPrefix:@"["])
		host = [NSString stringWithFormat:@"[%@]", host];
	return c.port ? [NSString stringWithFormat:@"%@:%@", host, c.port] : host;
}

static BOOL s3Safe(NSString *s) {
	NSCharacterSet *bad =
			[NSCharacterSet characterSetWithCharactersInString:@"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~"]
					.invertedSet;
	return [s rangeOfCharacterFromSet:bad].location == NSNotFound;
}

static BOOL isHTTPS(NSURLComponents *c) { return [c.scheme.lowercaseString isEqualToString:@"https"]; }


/* ==== the settings ==== */

@implementation BRSSyncSettings {
	// the secrets as loaded: unchanged ones are not written again (each write of a Keychain item
	// may ask the user)
	NSString *_savedS3Secret, *_savedWebdavPassword;
	__weak id<BRSSecretStore> _savedIn;
}

- (instancetype)init {
	if ((self = [super init])) {
		_folderPath = _s3Bucket = _s3Prefix = _s3Endpoint = _s3Region = _s3AccessKey = _s3SecretKey = @"";
		_webdavURL = _webdavUser = _webdavPassword = _relayHost = @"";
	}
	return self;
}

- (id)copyWithZone:(NSZone *)zone {
	BRSSyncSettings *c		= [[BRSSyncSettings alloc] init];
	c.kind					= _kind;
	c.folderPath			= _folderPath;
	c.s3Bucket				= _s3Bucket;
	c.s3Prefix				= _s3Prefix;
	c.s3Endpoint			= _s3Endpoint;
	c.s3Region				= _s3Region;
	c.s3AccessKey			= _s3AccessKey;
	c.s3SecretKey			= _s3SecretKey;
	c.webdavURL				= _webdavURL;
	c.webdavUser			= _webdavUser;
	c.webdavPassword		= _webdavPassword;
	c.relayHost				= _relayHost;
	c.allowInsecure			= _allowInsecure;
	c->_savedS3Secret		= _savedS3Secret;
	c->_savedWebdavPassword = _savedWebdavPassword;
	c->_savedIn				= _savedIn;
	return c;
}

- (BOOL)isEqual:(id)other {
	if (![other isKindOfClass:BRSSyncSettings.class])
		return NO;
	BRSSyncSettings *o = other;
	return o.kind == _kind && o.allowInsecure == _allowInsecure && [o.folderPath isEqual:_folderPath] && [o.s3Bucket isEqual:_s3Bucket] &&
		   [o.s3Prefix isEqual:_s3Prefix] && [o.s3Endpoint isEqual:_s3Endpoint] && [o.s3Region isEqual:_s3Region] &&
		   [o.s3AccessKey isEqual:_s3AccessKey] && [o.s3SecretKey isEqual:_s3SecretKey] && [o.webdavURL isEqual:_webdavURL] &&
		   [o.webdavUser isEqual:_webdavUser] && [o.webdavPassword isEqual:_webdavPassword] && [o.relayHost isEqual:_relayHost];
}

- (NSUInteger)hash {
	return (NSUInteger)_kind ^ _folderPath.hash ^ _s3Bucket.hash ^ _webdavURL.hash ^ _relayHost.hash;
}


/* ==== persistence ==== */

// development and tests: `-BRSKeyFile <path>` (a test library) keeps sync settings of its own,
// as BRSKeychain does with its secrets
+ (NSString *)defaultsKey:(NSString *)name {
	NSString *file = [NSUserDefaults.standardUserDefaults stringForKey:@"BRSKeyFile"];
	return file.length ? [NSString stringWithFormat:@"%@:%@", name, file] : name;
}

+ (NSUserDefaults *)standardDefaults {
	return NSUserDefaults.standardUserDefaults;
}

+ (id<BRSSecretStore>)standardSecrets {
	return (id<BRSSecretStore>)BRSKeychain.class;
}

+ (instancetype)loadFromDefaults:(NSUserDefaults *)defaults secrets:(id<BRSSecretStore>)secrets {
	BRSSyncSettings *s = [[self alloc] init];
	NSDictionary *d	   = [defaults dictionaryForKey:[self defaultsKey:@"BRSSyncStorage"]];
	if (!d)
		return s;
	NSString *kind = d[@"kind"];
	for (NSInteger k = BRSStorageKindNone; k <= BRSStorageKindRelay; k++)
		if ([kind isEqual:kindNames[k]])
			s.kind = k;
	NSString * (^str)(NSString *) = ^NSString *(NSString *key) {
	  id v = d[key];
	  return [v isKindOfClass:NSString.class] ? v : @"";
	};
	s.folderPath			= str(@"folder");
	s.s3Bucket				= str(@"s3Bucket");
	s.s3Prefix				= str(@"s3Prefix");
	s.s3Endpoint			= str(@"s3Endpoint");
	s.s3Region				= str(@"s3Region");
	s.s3AccessKey			= str(@"s3AccessKey");
	s.webdavURL				= str(@"webdavURL");
	s.webdavUser			= str(@"webdavUser");
	s.relayHost				= str(@"relayHost");
	s.allowInsecure			= [d[@"insecure"] boolValue];
	s->_savedS3Secret		= [secrets secretForAccount:s3SecretAccount] ?: @"";
	s.s3SecretKey			= s->_savedS3Secret;
	s->_savedWebdavPassword = [secrets secretForAccount:webdavPasswordAccount] ?: @"";
	s.webdavPassword		= s->_savedWebdavPassword;
	s->_savedIn				= secrets;
	return s;
}

- (BOOL)saveToDefaults:(NSUserDefaults *)defaults secrets:(id<BRSSecretStore>)secrets error:(NSError **)error {
	// as loaded from this store: only what changed is written
	const BOOL same = secrets == _savedIn;
	if (!same || ![_s3SecretKey isEqual:_savedS3Secret ?: @""]) {
		if (![secrets setSecret:_s3SecretKey.length ? _s3SecretKey : nil forAccount:s3SecretAccount error:error])
			return NO;
		_savedS3Secret = _s3SecretKey;
	}
	if (!same || ![_webdavPassword isEqual:_savedWebdavPassword ?: @""]) {
		if (![secrets setSecret:_webdavPassword.length ? _webdavPassword : nil forAccount:webdavPasswordAccount error:error])
			return NO;
		_savedWebdavPassword = _webdavPassword;
	}
	_savedIn = secrets;
	[defaults setObject:@{
		@"kind" : kindNames[_kind],
		@"folder" : _folderPath,
		@"s3Bucket" : _s3Bucket,
		@"s3Prefix" : _s3Prefix,
		@"s3Endpoint" : _s3Endpoint,
		@"s3Region" : _s3Region,
		@"s3AccessKey" : _s3AccessKey,
		@"webdavURL" : _webdavURL,
		@"webdavUser" : _webdavUser,
		@"relayHost" : _relayHost,
		@"insecure" : @(_allowInsecure),
	}
				 forKey:[BRSSyncSettings defaultsKey:@"BRSSyncStorage"]];
	return YES;
}


/* ==== checks ==== */

- (NSString *)problem {
	switch (_kind) {
	case BRSStorageKindNone:
		return nil;
	case BRSStorageKindFolder: {
		NSString *path = trim(_folderPath).stringByExpandingTildeInPath;
		if (!path.length)
			return T(@"Choose a folder.");
		if (!path.isAbsolutePath)
			return T(@"The folder must be a full path, starting with /.");
		return nil;
	}
	case BRSStorageKindS3:
		if (!trim(_s3Bucket).length)
			return T(@"Enter the bucket.");
		if ([trim(_s3Bucket) rangeOfString:@"/"].location != NSNotFound)
			return T(@"The bucket is a name without slashes: put the folder inside it into Prefix.");
		// the core signs the path as it is, so it takes no characters that need escaping
		if (!s3Safe(trim(_s3Bucket)) || !s3Safe([trim(_s3Prefix) stringByReplacingOccurrencesOfString:@"/" withString:@""]))
			return T(@"The bucket and the prefix may hold only Latin letters, digits and - _ . ~ (and / in the prefix).");
		if ([trim(_s3Prefix) containsString:@"//"])
			return T(@"The prefix cannot have two slashes in a row.");
		if (trim(_s3Endpoint).length && !parseURL(_s3Endpoint))
			return T(@"The endpoint must be an address such as https://<account>.r2.cloudflarestorage.com.");
		if (!trim(_s3AccessKey).length || !_s3SecretKey.length)
			return T(@"Enter the access key and the secret key.");
		return nil;
	case BRSStorageKindWebDAV: {
		NSURLComponents *c = parseURL(_webdavURL);
		if (!c)
			return T(@"Enter the server's address, such as https://cloud.example.com/remote.php/dav/files/me/Beresta.");
		if (c.query || c.fragment)
			return T(@"The WebDAV address cannot have a ? or # part.");
		if (!isHTTPS(c) && !isLoopback(c.host) && !_allowInsecure)
			return T(@"Use https://, or allow an unencrypted connection on a trusted network.");
		return nil;
	}
	case BRSStorageKindRelay: {
		NSURLComponents *c = parseURL(_relayHost);
		if (!c)
			return T(@"Enter the address of your relay, such as beresta-relay.me.workers.dev.");
		if (!isHTTPS(c) && !isLoopback(c.host) && !_allowInsecure)
			return T(@"Use https://, or allow an unencrypted connection on a trusted network.");
		return nil;
	}
	}
	return nil;
}

- (BOOL)needsCredentials {
	return _kind == BRSStorageKindS3 || _kind == BRSStorageKindWebDAV;
}

- (NSString *)summary {
	switch (_kind) {
	case BRSStorageKindNone:
		return T(@"Off");
	case BRSStorageKindFolder:
		return [NSString stringWithFormat:T(@"Folder · %@"), [trim(_folderPath) stringByAbbreviatingWithTildeInPath]];
	case BRSStorageKindS3: {
		NSString *where = trim(_s3Prefix).length ? [NSString stringWithFormat:@"%@/%@", trim(_s3Bucket), trim(_s3Prefix)] : trim(_s3Bucket);
		return [NSString stringWithFormat:T(@"S3 · %@"), where];
	}
	case BRSStorageKindWebDAV:
		return [NSString stringWithFormat:T(@"WebDAV · %@"), parseURL(_webdavURL).host ?: trim(_webdavURL)];
	case BRSStorageKindRelay:
		return [NSString stringWithFormat:T(@"Relay · %@"), parseURL(_relayHost).host ?: trim(_relayHost)];
	}
	return @"";
}


/* ==== URIs ==== */

- (NSString *)uriWithCredentials:(BOOL)credentials {
	if (_kind == BRSStorageKindNone || [self problem])
		return nil;
	switch (_kind) {
	case BRSStorageKindNone:
		return nil;
	case BRSStorageKindFolder:
		// dir: takes the path as it is (no escapes)
		return [@"dir:" stringByAppendingString:trim(_folderPath).stringByExpandingTildeInPath.stringByStandardizingPath];
	case BRSStorageKindS3: {
		NSMutableString *u = [NSMutableString stringWithString:@"s3://"];
		if (credentials)
			[u appendFormat:@"%@:%@@", BRSPercentEncode(trim(_s3AccessKey)), BRSPercentEncode(_s3SecretKey)];
		[u appendString:BRSPercentEncode(trim(_s3Bucket))];
		NSString *prefix = [trim(_s3Prefix) stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"/"]];
		if (prefix.length)
			[u appendFormat:@"/%@", encodePath(prefix)];
		NSMutableArray *query = [NSMutableArray array];
		if (trim(_s3Endpoint).length) {
			NSURLComponents *c = parseURL(_s3Endpoint);
			NSString *ep	   = [NSString stringWithFormat:@"%@://%@%@", c.scheme.lowercaseString, authority(c), c.percentEncodedPath];
			while ([ep hasSuffix:@"/"])
				ep = [ep substringToIndex:ep.length - 1];
			[query addObject:[@"endpoint=" stringByAppendingString:BRSPercentEncode(ep)]];
		}
		if (trim(_s3Region).length)
			[query addObject:[@"region=" stringByAppendingString:BRSPercentEncode(trim(_s3Region))]];
		if (query.count)
			[u appendFormat:@"?%@", [query componentsJoinedByString:@"&"]];
		return u;
	}
	case BRSStorageKindWebDAV: {
		NSURLComponents *c = parseURL(_webdavURL);
		NSMutableString *u = [NSMutableString stringWithString:isHTTPS(c) ? @"webdavs://" : @"webdav://"];
		if (credentials && trim(_webdavUser).length)
			[u appendFormat:@"%@:%@@", BRSPercentEncode(trim(_webdavUser)), BRSPercentEncode(_webdavPassword)];
		[u appendFormat:@"%@%@", authority(c), c.percentEncodedPath];
		if (!isHTTPS(c) && !isLoopback(c.host))
			[u appendString:@"?insecure=1"];
		return u;
	}
	case BRSStorageKindRelay: {
		// the secret goes to brs_storage_open() apart (brs_lib_relay_secret)
		NSURLComponents *c = parseURL(_relayHost);
		NSMutableString *u = [NSMutableString stringWithFormat:@"%@%@", isHTTPS(c) ? @"relays://" : @"relay://", authority(c)];
		if (!isHTTPS(c) && !isLoopback(c.host))
			[u appendString:@"?insecure=1"];
		return u;
	}
	}
	return nil;
}

- (NSString *)storageURI {
	return [self uriWithCredentials:YES];
}

- (NSString *)publicURI {
	return [self uriWithCredentials:NO];
}

static NSString *_Nullable decoded(NSString *_Nullable s) { return s.stringByRemovingPercentEncoding ?: s; }

+ (instancetype)settingsWithURI:(NSString *)uri {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	uri				   = trim(uri);
	if ([uri hasPrefix:@"dir:"]) {
		NSString *path = [uri substringFromIndex:4];
		if ([path hasPrefix:@"//"])
			path = [path substringFromIndex:2];
		if (!path.length)
			return nil;
		s.kind		 = BRSStorageKindFolder;
		s.folderPath = path;
		return s;
	}
	NSURLComponents *c = [NSURLComponents componentsWithString:uri];
	NSString *scheme   = c.scheme.lowercaseString;
	if (!c || !c.percentEncodedHost.length)
		return nil;
	BOOL insecure = NO;
	for (NSURLQueryItem *q in c.queryItems)
		if ([q.name isEqual:@"insecure"])
			insecure = [q.value isEqual:@"1"];
	if ([scheme isEqual:@"s3"]) {
		s.kind			 = BRSStorageKindS3;
		s.s3Bucket		 = decoded(c.percentEncodedHost);
		NSString *prefix = decoded(c.percentEncodedPath) ?: @"";
		s.s3Prefix		 = [prefix stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"/"]];
		for (NSURLQueryItem *q in c.queryItems) {
			if ([q.name isEqual:@"endpoint"])
				s.s3Endpoint = q.value ?: @"";
			else if ([q.name isEqual:@"region"])
				s.s3Region = q.value ?: @"";
		}
		s.s3AccessKey = decoded(c.percentEncodedUser) ?: @"";
		s.s3SecretKey = decoded(c.percentEncodedPassword) ?: @"";
		return s;
	}
	if ([scheme isEqual:@"webdav"] || [scheme isEqual:@"webdavs"]) {
		s.kind			 = BRSStorageKindWebDAV;
		s.webdavURL		 = [NSString
				stringWithFormat:@"%@://%@%@", [scheme isEqual:@"webdavs"] ? @"https" : @"http", authority(c), c.percentEncodedPath];
		s.webdavUser	 = decoded(c.percentEncodedUser) ?: @"";
		s.webdavPassword = decoded(c.percentEncodedPassword) ?: @"";
		s.allowInsecure	 = insecure;
		return s;
	}
	if ([scheme isEqual:@"relay"] || [scheme isEqual:@"relays"]) {
		s.kind			= BRSStorageKindRelay;
		s.relayHost		= [scheme isEqual:@"relays"] ? authority(c) : [@"http://" stringByAppendingString:authority(c)];
		s.allowInsecure = insecure;
		return s;
	}
	return nil;
}

@end
