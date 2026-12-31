// sync over URLSession: what BRSStorageClient sends for each kind of storage (through an
// NSURLProtocol stub) and what it hands back, and whole rounds of the controller between two
// libraries through a relay in memory (docs/api.md §9, docs/relay.md)

#import <XCTest/XCTest.h>

#import "BRSSyncTestSupport.h"
#import "Editor/BRSEditorViewController.h"
#import "Sync/BRSStorageClient.h"
#import "Sync/BRSSyncController+iOS.h"
#import "Sync/BRSSyncController.h"

// a device: its library, its controller, settings of its own
@interface BRSTestDevice : NSObject
@property BRSLibrary *library;
@property BRSSyncController *sync;
@property NSUserDefaults *defaults;
@property BRSMemorySecrets *secrets;
@end

@implementation BRSTestDevice
@end

@interface BRSSyncTests : XCTestCase
@end

static NSData *utf8(NSString *s) { return [s dataUsingEncoding:NSUTF8StringEncoding]; }

static NSString *str(NSData *d) { return d ? [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] : nil; }

@implementation BRSSyncTests {
	NSString *_dir;
	NSMutableArray<BRSTestDevice *> *_devices;
	NSMutableArray<UIWindow *> *_windows;
	_Atomic BOOL _down; // the relay of devicesInStep… is away
}

- (void)setUp {
	_dir	 = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	_devices = [NSMutableArray array];
	_windows = [NSMutableArray array];
	[NSFileManager.defaultManager createDirectoryAtPath:_dir withIntermediateDirectories:YES attributes:nil error:NULL];
	[BRSTestHTTP reset];
	BRSStorageClient.protocolClasses = @[ BRSTestHTTP.class ];
}

- (void)tearDown {
	for (UIWindow *w in _windows) {
		((BRSEditorViewController *)w.rootViewController).noteID = nil;
		w.hidden												 = YES;
		w.rootViewController									 = nil;
	}
	for (BRSTestDevice *d in _devices) {
		[d.sync stop];
		[d.library close];
		BRSRemoveDefaults(d.defaults);
	}
	BRSStorageClient.protocolClasses = nil;
	[BRSTestHTTP reset];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}


/* ==== helpers ==== */

- (BRSStorageClient *)client:(NSString *)uri {
	int rc					 = 0;
	BRSStorageClient *client = [BRSStorageClient clientWithURI:uri relaySecret:@"sekret-of-the-relay-0123456789" error:&rc];
	XCTAssertNotNil(client, @"%@: %d", uri, rc);
	return client;
}

- (BRSStorageResponse *)perform:(struct brs_req_t)req with:(BRSStorageClient *)client {
	__block BRSStorageResponse *out = nil;
	[client perform:[BRSStorageRequest requestWithRequest:&req]
			completion:^(BRSStorageResponse *r) {
			  out = r;
			}];
	XCTAssertTrue(BRSSpinUntil(20,
						  ^BOOL {
							return out != nil;
						  }),
			@"no response");
	return out;
}

- (BRSTestHTTPRequest *)lastRequest {
	return BRSTestHTTP.requests.lastObject;
}

- (void)answer:(BRSTestHTTPResponse * (^)(BRSTestHTTPRequest *r))handler {
	BRSTestHTTP.handler = handler;
}

static BRSTestHTTPResponse *status(NSInteger s) { return [BRSTestHTTPResponse status:s headers:nil body:nil]; }

- (NSArray<NSString *> *)names:(BRSStorageResponse *)resp {
	NSMutableArray *names = [NSMutableArray array];
	for (BRSStorageEntry *e in resp.entries)
		[names addObject:e.name];
	return names;
}

- (BRSTestDevice *)device:(NSString *)name key:(NSData *)key settings:(BRSSyncSettings *)settings {
	BRSTestDevice *d = [[BRSTestDevice alloc] init];
	d.library		 = BRSTestLibrary(_dir, name, key);
	d.defaults		 = BRSTestDefaults();
	d.secrets		 = [[BRSMemorySecrets alloc] init];
	XCTAssertNotNil(d.library);
	NSError *error = nil;
	XCTAssertTrue([settings saveToDefaults:d.defaults secrets:d.secrets error:&error], @"%@", error);
	d.sync					  = [[BRSSyncController alloc] initWithLibrary:d.library defaults:d.defaults secrets:d.secrets];
	d.sync.editDelay		  = 0.1;
	d.sync.activeInterval	  = 3600;
	d.sync.backgroundInterval = 3600;
	// the relay's lists come in pages of two
	d.sync.listPageSize = 2;
	[_devices addObject:d];
	return d;
}

- (BRSSyncSettings *)relaySettings {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindRelay;
	s.relayHost		   = @"https://relay.test";
	return s;
}

- (BRSSyncSettings *)folderSettings {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindFolder;
	s.folderPath	   = [_dir stringByAppendingPathComponent:@"storage"];
	return s;
}

// the relay of the library's key behind the stub, with pages of two entries
- (BRSTestRelay *)relayFor:(BRSLibrary *)library {
	BRSTestRelay *relay = [[BRSTestRelay alloc] initWithSecret:BRSTestRelaySecret(library)];
	relay.maxPage		= 2;
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [relay respond:r];
	}];
	return relay;
}

// waits for the next round to end and says whether it went well
- (BOOL)waitForRoundAfter:(NSUInteger)count of:(BRSTestDevice *)d {
	XCTAssertTrue(BRSSpinUntil(30,
						  ^BOOL {
							return d.sync.roundCount > count && d.sync.status != BRSSyncStatusRunning;
						  }),
			@"no round ended");
	return d.sync.status == BRSSyncStatusIdle;
}

- (BOOL)syncNow:(BRSTestDevice *)d {
	const NSUInteger rounds = d.sync.roundCount;
	[d.sync syncNow];
	return [self waitForRoundAfter:rounds of:d];
}

- (NSString *)textOfOnlyNoteIn:(BRSLibrary *)lib {
	NSArray<BRSNote *> *notes = [lib notesForQuery:nil limit:10 offset:0];
	if (notes.count != 1)
		return nil;
	return [lib textOfNote:notes[0].noteID error:NULL];
}

// an editor of the note in a window of the host app's scene
- (BRSEditorViewController *)editorOn:(NSString *)note in:(BRSLibrary *)lib {
	BRSEditorViewController *vc = [[BRSEditorViewController alloc] initWithLibrary:lib];
	UIWindowScene *scene		= (UIWindowScene *)UIApplication.sharedApplication.connectedScenes.anyObject;
	UIWindow *w					= [[UIWindow alloc] initWithWindowScene:scene];
	w.rootViewController		= vc;
	[w makeKeyAndVisible];
	vc.noteID = note;
	[w layoutIfNeeded];
	[_windows addObject:w];
	return vc;
}

// appends text to a note through the core, as another editor would
- (void)append:(NSString *)text to:(NSString *)note in:(BRSLibrary *)lib {
	brs_editor_t *ed = NULL;
	XCTAssertEqual(brs_editor_open(lib.handle, note.UTF8String, BRS_UNIT_UTF16, &ed), BRS_OK);
	const char *now = NULL;
	brs_editor_text(ed, &now, NULL);
	const size_t at = [NSString stringWithUTF8String:now].length;
	const char *ins = text.UTF8String;
	XCTAssertEqual(brs_editor_replace(ed, at, 0, ins, strlen(ins)), BRS_OK);
	brs_editor_close(ed);
	[lib noteDidEdit];
}

// attaches a file at the end of a note; its attachment id
- (NSString *)attach:(NSData *)data to:(NSString *)note in:(BRSLibrary *)lib {
	NSString *file = [_dir stringByAppendingPathComponent:@"attachment.bin"];
	[data writeToFile:file atomically:YES];
	brs_editor_t *ed = NULL;
	XCTAssertEqual(brs_editor_open(lib.handle, note.UTF8String, BRS_UNIT_UTF16, &ed), BRS_OK);
	const char *now = NULL;
	brs_editor_text(ed, &now, NULL);
	const size_t at = [NSString stringWithUTF8String:now].length;
	XCTAssertEqual(brs_editor_attach(ed, at, file.fileSystemRepresentation, "data.bin", "application/octet-stream", NULL, 0, 0, 0), BRS_OK);
	brs_editor_close(ed);
	[lib noteDidEdit];
	NSString *text			= [lib textOfNote:note error:NULL];
	NSRegularExpression *re = [NSRegularExpression regularExpressionWithPattern:@"blob:([0-9a-f]{32})" options:0 error:NULL];
	NSTextCheckingResult *m = [re firstMatchInString:text options:0 range:NSMakeRange(0, text.length)];
	XCTAssertNotNil(m, @"%@", text);
	return m ? [text substringWithRange:[m rangeAtIndex:1]] : @"";
}


/* ==== SigV4 ==== */

// the examples of AWS's "Signature Calculations for the Authorization Header"
- (void)testSigV4AgainstAWSExamples {
	NSString *ak	= @"AKIAIOSFODNN7EXAMPLE";
	NSString *sk	= @"wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY";
	NSString *empty = @"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
	NSString *get	= [BRSStorageClient
			sigV4AuthorizationForMethod:@"GET"
									URL:[NSURL URLWithString:@"https://examplebucket.s3.amazonaws.com/test.txt"]
								headers:@{@"Range" : @"bytes=0-9", @"x-amz-content-sha256" : empty, @"x-amz-date" : @"20130524T000000Z"}
								 region:@"us-east-1"
							  accessKey:ak
							  secretKey:sk];
	XCTAssertEqualObjects(get, @"AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20130524/us-east-1/s3/aws4_request, "
							   @"SignedHeaders=host;range;x-amz-content-sha256;x-amz-date, "
							   @"Signature=f0e8bdb87c964420e857bd35b5d6ed310bd44f0170aba48dd91039c6036bdb41");
	// a query, in its canonical order
	NSString *list = [BRSStorageClient
			sigV4AuthorizationForMethod:@"GET"
									URL:[NSURL URLWithString:@"https://examplebucket.s3.amazonaws.com/?prefix=J&max-keys=2"]
								headers:@{@"x-amz-content-sha256" : empty, @"x-amz-date" : @"20130524T000000Z"}
								 region:@"us-east-1"
							  accessKey:ak
							  secretKey:sk];
	XCTAssertTrue([list hasSuffix:@"Signature=34b48302e7b5fa45bde8084f4b7868a86f0a534bc59db6670ed5711ef69dc6f7"], @"%@", list);
}


/* ==== URIs ==== */

- (void)testURIsAsTheCoreTakesThem {
	NSString *secret = @"sekret-of-the-relay-0123456789";
	for (NSString *ok in @[
			 @"relays://relay.example", @"relay://relay.example?insecure=1", @"relay://127.0.0.1:8787", @"relay://localhost:1",
			 @"relay://[::1]:9", @"relays://other-secret@relay.example", @"webdav://nas.lan/dav?insecure=1", @"webdav://127.0.0.1:8080/dav",
			 @"webdavs://me%40x.org:p%3Ass@cloud.example/remote.php/dav/files/me", @"s3://AK:SK@bucket",
			 @"s3://AK:SK@bucket/a/b?endpoint=http%3A%2F%2F127.0.0.1%3A9000&region=auto&style=path"
		 ]) {
		int rc = 0;
		XCTAssertNotNil([BRSStorageClient clientWithURI:ok relaySecret:secret error:&rc], @"%@", ok);
	}
	for (NSString *bad in @[
			 @"relay://relay.example", @"relay://127.evil.example", @"relays://h?foo=1", @"relays://h?insecure=2", @"webdav://nas.lan/dav",
			 @"webdavs://h/dav?x=1", @"s3://bucket", @"s3://AK:SK@bu%20cket", @"s3://AK:SK@bucket?style=weird", @"s3://AK:SK@bucket/a//b",
			 @"s3://AK:SK@bucket?endpoint=ftp://x", @"ftp://x", @"", @"relays://"
		 ]) {
		int rc = 0;
		XCTAssertNil([BRSStorageClient clientWithURI:bad relaySecret:secret error:&rc], @"%@", bad);
		XCTAssertEqual(rc, BRS_ERR_INVALID, @"%@", bad);
	}
	// a relay without a secret of its own takes the library's, and needs one
	int rc = 0;
	XCTAssertNil([BRSStorageClient clientWithURI:@"relays://relay.example" relaySecret:nil error:&rc]);
	// dir: the core's own, which makes its root
	NSString *root = [_dir stringByAppendingPathComponent:@"root"];
	XCTAssertNotNil([BRSStorageClient clientWithURI:[@"dir:" stringByAppendingString:root] relaySecret:nil error:&rc]);
	BOOL isDir = NO;
	XCTAssertTrue([NSFileManager.defaultManager fileExistsAtPath:root isDirectory:&isDir] && isDir);
}


/* ==== the relay ==== */

- (void)testRelayObjects {
	BRSStorageClient *c = [self client:@"relays://relay.test"];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse status:200 headers:@{@"ETag" : @"W/\"e1\""} body:utf8(@"hello")];
	}];
	BRSStorageResponse *resp = [self perform:(struct brs_req_t){.id = 7, .kind = BRS_REQ_GET, .path = "v1/keycheck", .if_none_match = "e0"}
										with:c];
	XCTAssertEqual(resp.status, 200);
	XCTAssertEqualObjects(resp.etag, @"W/e1");
	XCTAssertEqualObjects(str(resp.body), @"hello");
	BRSTestHTTPRequest *seen = [self lastRequest];
	XCTAssertEqualObjects(seen.method, @"GET");
	XCTAssertEqualObjects(seen.url, @"https://relay.test/v1/o/v1/keycheck");
	XCTAssertEqualObjects([seen header:@"Authorization"], @"Bearer sekret-of-the-relay-0123456789");
	XCTAssertEqualObjects([seen header:@"If-None-Match"], @"\"e0\"");

	// 304 keeps the ETag, has no body; the C response says the same
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse status:304 headers:@{@"ETag" : @"\"e0\""} body:nil];
	}];
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_GET, .path = "v1/keycheck", .if_none_match = "W/e0"} with:c];
	XCTAssertEqualObjects([[self lastRequest] header:@"If-None-Match"], @"W/\"e0\"");
	XCTAssertEqual(resp.status, 304);
	XCTAssertNil(resp.body);
	[resp withResponse:^int(const struct brs_resp_t *r) {
	  XCTAssertEqual(r->status, 304);
	  XCTAssertEqual(strcmp(r->etag, "e0"), 0);
	  XCTAssertTrue(r->body == NULL);
	  return 0;
	}];

	// create_only: If-None-Match: *, the body as it is
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(412);
	}];
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_PUT,
								 .path			  = "v1/d/0123456789abcdef/m",
								 .body			  = (const uint8_t *)"abc",
								 .body_len		  = 3,
								 .create_only	  = true}
					with:c];
	XCTAssertEqual(resp.status, 412);
	seen = [self lastRequest];
	XCTAssertEqualObjects(seen.method, @"PUT");
	XCTAssertEqualObjects([seen header:@"If-None-Match"], @"*");
	XCTAssertEqualObjects([seen header:@"Content-Type"], @"application/octet-stream");
	XCTAssertEqualObjects(str(seen.body), @"abc");
	// an empty body is a body
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse status:201 headers:@{@"ETag" : @"\"e2\""} body:nil];
	}];
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_PUT, .path = "v1/x", .body = (const uint8_t *)"", .body_len = 0} with:c];
	XCTAssertEqual(resp.status, 200);
	XCTAssertEqualObjects(resp.etag, @"e2");
	XCTAssertNil([[self lastRequest] header:@"If-None-Match"]);
	XCTAssertEqual([self lastRequest].body.length, 0u);

	// DELETE of what is not there is done
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(404);
	}];
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_DELETE, .path = "v1/x"} with:c];
	XCTAssertEqual(resp.status, 204);
	XCTAssertEqualObjects([self lastRequest].method, @"DELETE");

	// NOTIFY
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(204);
	}];
	const char *poke = "{\"from\":\"0123456789abcdef\"}";
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_NOTIFY, .path = "", .body = (const uint8_t *)poke, .body_len = strlen(poke)}
					with:c];
	XCTAssertEqual(resp.status, 204);
	seen = [self lastRequest];
	XCTAssertEqualObjects(seen.method, @"POST");
	XCTAssertEqualObjects(seen.url, @"https://relay.test/v1/notify");
	XCTAssertEqualObjects([seen header:@"Content-Type"], @"application/json");
	XCTAssertEqualObjects(str(seen.body), @(poke));

	// a path the storage would refuse never leaves
	const NSUInteger before = BRSTestHTTP.requests.count;
	resp					= [self perform:(struct brs_req_t){.kind = BRS_REQ_GET, .path = "../x"} with:c];
	XCTAssertEqual(resp.status, 0);
	XCTAssertEqual(resp.error, BRS_ERR_INVALID);
	XCTAssertEqual(BRSTestHTTP.requests.count, before);
}

- (void)testRelayFailures {
	BRSStorageClient *c	 = [self client:@"relays://relay.test"];
	struct brs_req_t get = {.kind = BRS_REQ_GET, .path = "v1/keycheck"};

	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(401);
	}];
	BRSStorageResponse *resp = [self perform:get with:c];
	XCTAssertEqual(resp.status, 0);
	XCTAssertEqual(resp.error, BRS_ERR_AUTH);

	// a 5xx and a lost connection are tried once more, then BRS_ERR_NET
	[BRSTestHTTP reset];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(503);
	}];
	resp = [self perform:get with:c];
	XCTAssertEqual(resp.error, BRS_ERR_NET);
	XCTAssertEqual(BRSTestHTTP.requests.count, 2u);
	[BRSTestHTTP reset];
	__block int calls = 0;
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return calls++ == 0 ? [BRSTestHTTPResponse failure] : [BRSTestHTTPResponse status:200 headers:nil body:utf8(@"ok")];
	}];
	resp = [self perform:get with:c];
	XCTAssertEqual(resp.status, 200);
	XCTAssertEqualObjects(str(resp.body), @"ok");
	// a conditional PUT is not tried again: a lost answer would turn into a false 412
	[BRSTestHTTP reset];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse failure];
	}];
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_PUT,
								 .path			  = "v1/x",
								 .body			  = (const uint8_t *)"a",
								 .body_len		  = 1,
								 .create_only	  = true}
					with:c];
	XCTAssertEqual(resp.error, BRS_ERR_NET);
	XCTAssertEqual(BRSTestHTTP.requests.count, 1u);

	// the relay's 400: a request it refused
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(400);
	}];
	XCTAssertEqual([self perform:get with:c].error, BRS_ERR_INVALID);
	// a body over the request's limit
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(413);
	}];
	XCTAssertEqual([self perform:((struct brs_req_t){.kind = BRS_REQ_PUT, .path = "v1/x", .body = (const uint8_t *)"a", .body_len = 1})
							with:c]
						   .error,
			BRS_ERR_RANGE);
	// a redirect is not followed: an answer from elsewhere is no answer
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse status:302 headers:@{@"Location" : @"https://evil.test/"} body:nil];
	}];
	XCTAssertEqual([self perform:get with:c].error, BRS_ERR_NET);
}

- (void)testMaxLengthStopsTheBody {
	BRSStorageClient *c = [self client:@"relays://relay.test"];
	NSMutableData *big	= [NSMutableData dataWithLength:100000];
	for (NSNumber *chunked in @[ @NO, @YES ]) {
		[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
		  BRSTestHTTPResponse *resp = [BRSTestHTTPResponse status:200 headers:nil body:big];
		  resp.chunked				= chunked.boolValue;
		  return resp;
		}];
		BRSStorageResponse *resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_GET, .path = "v1/big", .max_len = 1000} with:c];
		XCTAssertEqual(resp.status, 0, @"chunked %@", chunked);
		XCTAssertEqual(resp.error, BRS_ERR_RANGE, @"chunked %@", chunked);
		// into a file too: and the file is not there
		NSString *save = [_dir stringByAppendingPathComponent:@"big"];
		resp		   = [self perform:(struct brs_req_t){.kind = BRS_REQ_GET,
											   .path			= "v1/big",
											   .max_len			= 1000,
											   .save_path		= save.fileSystemRepresentation}
								  with:c];
		XCTAssertEqual(resp.error, BRS_ERR_RANGE, @"chunked %@", chunked);
		XCTAssertFalse([NSFileManager.defaultManager fileExistsAtPath:save]);
	}
	// an error page may be longer: it is not the answer
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse status:404 headers:nil body:big];
	}];
	XCTAssertEqual([self perform:((struct brs_req_t){.kind = BRS_REQ_GET, .path = "v1/big", .max_len = 1000}) with:c].status, 404);
	// a list over its limit
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  NSMutableString *s = [NSMutableString string];
	  for (int i = 0; i < 100; i++)
		  [s appendFormat:@"n%03d\t1\t\"e\"\n", i];
	  return [BRSTestHTTPResponse status:200 headers:nil body:utf8(s)];
	}];
	XCTAssertEqual([self perform:((struct brs_req_t){.kind = BRS_REQ_LIST, .path = "v1/", .max_len = 100}) with:c].error, BRS_ERR_RANGE);
}

- (void)testBlobsGoThroughFiles {
	BRSStorageClient *c = [self client:@"relays://relay.test"];
	NSString *save		= [_dir stringByAppendingPathComponent:@"blob"];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse status:200 headers:@{@"ETag" : @"\"b1\""} body:utf8(@"blob bytes")];
	}];
	BRSStorageResponse *resp =
			[self perform:(struct brs_req_t){.kind = BRS_REQ_GET, .path = "v1/b/ab/cd", .save_path = save.fileSystemRepresentation} with:c];
	XCTAssertEqual(resp.status, 200);
	XCTAssertNil(resp.body);
	XCTAssertEqualObjects(resp.etag, @"b1");
	XCTAssertEqualObjects(str([NSData dataWithContentsOfFile:save]), @"blob bytes");
	// anything but a 200 leaves no file, not even one from before
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(404);
	}];
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_GET, .path = "v1/b/ab/cd", .save_path = save.fileSystemRepresentation} with:c];
	XCTAssertEqual(resp.status, 404);
	XCTAssertFalse([NSFileManager.defaultManager fileExistsAtPath:save]);

	// PUT from a file
	NSString *file = [_dir stringByAppendingPathComponent:@"upload"];
	[utf8(@"from a file") writeToFile:file atomically:YES];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(200);
	}];
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_PUT, .path = "v1/b/ab/cd", .body_path = file.fileSystemRepresentation} with:c];
	XCTAssertEqual(resp.status, 200);
	XCTAssertEqualObjects(str([self lastRequest].body), @"from a file");
	// a file that is not there
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_PUT, .path = "v1/b/ab/cd", .body_path = "/nonexistent/file"} with:c];
	XCTAssertEqual(resp.error, BRS_ERR_IO);
}

- (void)testRelayListsAllPages {
	BRSStorageClient *c = [self client:@"relays://relay.test"];
	c.listPageSize		= 3;
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  if (![r.url containsString:@"cursor="])
		  return [BRSTestHTTPResponse status:200
									 headers:@{@"Relay-Cursor" : @"eyJhZnRlciI6ImQifQ+/="}
										body:utf8(@"m\t12\t\"e-m\"\nBad\t1\t\"x\"\nd/\t0\t-\n")];
	  return [BRSTestHTTPResponse status:200 headers:nil body:utf8(@"d/\t0\t-\n.tmp\t3\t-\na\t5\t-\r\n")];
	}];
	BRSStorageResponse *resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_LIST, .path = "v1/d/"} with:c];
	XCTAssertEqual(resp.status, 200);
	XCTAssertEqualObjects([self names:resp], (@[ @"a", @"d/", @"m" ]));
	XCTAssertEqual(resp.entries[0].size, 5u);
	XCTAssertNil(resp.entries[0].etag);
	XCTAssertEqual(resp.entries[1].size, 0u);
	XCTAssertEqualObjects(resp.entries[2].etag, @"e-m");
	NSArray<BRSTestHTTPRequest *> *seen = BRSTestHTTP.requests;
	XCTAssertEqual(seen.count, 2u);
	XCTAssertEqualObjects(seen[0].url, @"https://relay.test/v1/l/v1/d/?limit=3");
	XCTAssertEqualObjects(seen[1].url, @"https://relay.test/v1/l/v1/d/?limit=3&cursor=eyJhZnRlciI6ImQifQ%2B%2F%3D");
	[resp withResponse:^int(const struct brs_resp_t *r) {
	  XCTAssertEqual(r->n_entries, 3u);
	  XCTAssertEqual(strcmp(r->entries[1].name, "d/"), 0);
	  XCTAssertTrue(r->entries[1].etag == NULL);
	  XCTAssertEqual(strcmp(r->entries[2].etag, "e-m"), 0);
	  return 0;
	}];
	// a line that is no entry
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse status:200 headers:nil body:utf8(@"m\tbig\t-\n")];
	}];
	XCTAssertEqual([self perform:((struct brs_req_t){.kind = BRS_REQ_LIST, .path = "v1/d/"}) with:c].error, BRS_ERR_CORRUPT);
}


/* ==== S3 ==== */

- (void)assertSigned:(BRSTestHTTPRequest *)seen region:(NSString *)region {
	NSString *date = [seen header:@"x-amz-date"];
	NSString *hash = [seen header:@"x-amz-content-sha256"];
	XCTAssertEqual(date.length, 16u);
	NSString *expected = [BRSStorageClient sigV4AuthorizationForMethod:seen.method
																   URL:seen.request.URL
															   headers:@{@"x-amz-date" : date, @"x-amz-content-sha256" : hash}
																region:region
															 accessKey:@"AKID"
															 secretKey:@"SECRET/KEY"];
	XCTAssertEqualObjects([seen header:@"Authorization"], expected);
	NSString *prefix = [NSString stringWithFormat:@"AWS4-HMAC-SHA256 Credential=AKID/%@/%@/s3/aws4_request, "
												  @"SignedHeaders=host;x-amz-content-sha256;x-amz-date, Signature=",
			[date substringToIndex:8], region];
	XCTAssertTrue([[seen header:@"Authorization"] hasPrefix:prefix], @"%@", [seen header:@"Authorization"]);
}

- (void)testS3Requests {
	BRSStorageClient *c = [self client:@"s3://AKID:SECRET%2FKEY@bucket/notes?endpoint=https%3A%2F%2Fs3.test&region=auto"];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse status:200 headers:@{@"ETag" : @"\"0123\""} body:utf8(@"x")];
	}];
	BRSStorageResponse *resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_GET, .path = "v1/keycheck", .if_none_match = "0122"}
										with:c];
	XCTAssertEqual(resp.status, 200);
	XCTAssertEqualObjects(resp.etag, @"0123");
	BRSTestHTTPRequest *seen = [self lastRequest];
	XCTAssertEqualObjects(seen.url, @"https://s3.test/bucket/notes/v1/keycheck");
	XCTAssertEqualObjects([seen header:@"x-amz-content-sha256"], @"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	XCTAssertEqualObjects([seen header:@"If-None-Match"], @"\"0122\"");
	[self assertSigned:seen region:@"auto"];

	// a body in memory is hashed, a file is not read twice
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_PUT, .path = "v1/x", .body = (const uint8_t *)"abc", .body_len = 3} with:c];
	XCTAssertEqual(resp.status, 200);
	seen = [self lastRequest];
	XCTAssertEqualObjects([seen header:@"x-amz-content-sha256"], @"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	[self assertSigned:seen region:@"auto"];
	NSString *file = [_dir stringByAppendingPathComponent:@"blob"];
	[utf8(@"blob") writeToFile:file atomically:YES];
	[self perform:(struct brs_req_t){.kind = BRS_REQ_PUT, .path = "v1/b/x", .body_path = file.fileSystemRepresentation} with:c];
	XCTAssertEqualObjects([[self lastRequest] header:@"x-amz-content-sha256"], @"UNSIGNED-PAYLOAD");
	[self assertSigned:[self lastRequest] region:@"auto"];

	// create_only: a storage without conditional PUTs (501) gets HEAD and a plain PUT, from then on
	[BRSTestHTTP reset];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  if ([r.method isEqualToString:@"PUT"] && [r header:@"If-None-Match"])
		  return status(501);
	  if ([r.method isEqualToString:@"HEAD"])
		  return status(404);
	  return status(200);
	}];
	struct brs_req_t create = {.kind = BRS_REQ_PUT, .path = "v1/d/m", .body = (const uint8_t *)"m", .body_len = 1, .create_only = true};
	XCTAssertEqual([self perform:create with:c].status, 200);
	NSArray *methods = [BRSTestHTTP.requests valueForKey:@"method"];
	XCTAssertEqualObjects(methods, (@[ @"PUT", @"HEAD", @"PUT" ]));
	XCTAssertNil([BRSTestHTTP.requests.lastObject header:@"If-None-Match"]);
	[BRSTestHTTP reset];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(200);
	}];
	XCTAssertEqual([self perform:create with:c].status, 412);
	XCTAssertEqualObjects([BRSTestHTTP.requests valueForKey:@"method"], (@[ @"HEAD" ]));

	// the list: pages of ListObjectsV2, keys without the prefix, directories from CommonPrefixes
	[BRSTestHTTP reset];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  NSString *xml = [r.url containsString:@"continuation-token"]
							  ? @"<ListBucketResult><IsTruncated>false</IsTruncated>"
								@"<Contents><Key>notes/v1/d/BAD</Key><Size>1</Size></Contents>"
								@"<Contents><Key>notes/v1/d/a</Key><Size>3</Size><ETag>\"x\"</ETag></Contents>"
								@"<Contents><Key>notes/v1/d/</Key><Size>0</Size></Contents></ListBucketResult>"
							  : @"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
								@"<ListBucketResult xmlns=\"http://s3.amazonaws.com/doc/2006-03-01/\"><Name>bucket</Name>"
								@"<IsTruncated>true</IsTruncated><NextContinuationToken>tok/1=</NextContinuationToken>"
								@"<Contents><Key>notes/v1/d/m</Key><Size>12</Size><ETag>&quot;abc&quot;</ETag></Contents>"
								@"<CommonPrefixes><Prefix>notes/v1/d/0123456789abcdef/</Prefix></CommonPrefixes>"
								@"<CommonPrefixes><Prefix><![CDATA[notes/v1/d/zz/]]></Prefix></CommonPrefixes></ListBucketResult>";
	  return [BRSTestHTTPResponse status:200 headers:nil body:utf8(xml)];
	}];
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_LIST, .path = "v1/d/"} with:c];
	XCTAssertEqual(resp.status, 200);
	XCTAssertEqualObjects([self names:resp], (@[ @"0123456789abcdef/", @"a", @"m", @"zz/" ]));
	XCTAssertEqualObjects(resp.entries[2].etag, @"abc");
	XCTAssertEqual(resp.entries[2].size, 12u);
	NSArray<BRSTestHTTPRequest *> *seenAll = BRSTestHTTP.requests;
	XCTAssertEqualObjects(seenAll[0].url, @"https://s3.test/bucket?delimiter=%2F&list-type=2&prefix=notes%2Fv1%2Fd%2F");
	XCTAssertEqualObjects(seenAll[1].url,
			@"https://s3.test/bucket?continuation-token=tok%2F1%3D&delimiter=%2F&list-type=2&prefix=notes%2Fv1%2Fd%2F");
	[self assertSigned:seenAll[1] region:@"auto"];
	// a missing bucket
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(404);
	}];
	XCTAssertEqual([self perform:((struct brs_req_t){.kind = BRS_REQ_LIST, .path = ""}) with:c].error, BRS_ERR_NOTFOUND);
	// not a list
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse status:200 headers:nil body:utf8(@"<Error><Code>x</Code></Error>")];
	}];
	XCTAssertEqual([self perform:((struct brs_req_t){.kind = BRS_REQ_LIST, .path = ""}) with:c].error, BRS_ERR_CORRUPT);

	// AWS itself: virtual hosts on the regional endpoint
	BRSStorageClient *aws = [self client:@"s3://AKID:SECRET%2FKEY@bucket?region=eu-central-1"];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse status:200 headers:nil body:utf8(@"<ListBucketResult></ListBucketResult>")];
	}];
	[self perform:(struct brs_req_t){.kind = BRS_REQ_GET, .path = "v1/keycheck"} with:aws];
	XCTAssertEqualObjects([self lastRequest].url, @"https://bucket.s3.eu-central-1.amazonaws.com/v1/keycheck");
	[self assertSigned:[self lastRequest] region:@"eu-central-1"];
	XCTAssertEqual([self perform:((struct brs_req_t){.kind = BRS_REQ_LIST, .path = ""}) with:aws].status, 200);
	XCTAssertEqualObjects([self lastRequest].url, @"https://bucket.s3.eu-central-1.amazonaws.com/?delimiter=%2F&list-type=2&prefix=");
	[self assertSigned:[self lastRequest] region:@"eu-central-1"];
	// NOTIFY is the relay's: done at once
	const NSUInteger before = BRSTestHTTP.requests.count;
	struct brs_req_t notify = {.kind = BRS_REQ_NOTIFY, .path = "", .body = (const uint8_t *)"{}", .body_len = 2};
	XCTAssertEqual([self perform:notify with:aws].status, 204);
	XCTAssertEqual(BRSTestHTTP.requests.count, before);
}


/* ==== WebDAV ==== */

- (void)testWebDAVRequests {
	BRSStorageClient *c = [self client:@"webdavs://me%40x.org:p%3Ass@dav.test/remote/Beresta"];
	NSString *basic		= [@"Basic " stringByAppendingString:[utf8(@"me@x.org:p:ss") base64EncodedStringWithOptions:0]];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse status:200 headers:nil body:utf8(@"k")];
	}];
	XCTAssertEqual([self perform:((struct brs_req_t){.kind = BRS_REQ_GET, .path = "v1/keycheck"}) with:c].status, 200);
	XCTAssertEqualObjects([self lastRequest].url, @"https://dav.test/remote/Beresta/v1/keycheck");
	XCTAssertEqualObjects([[self lastRequest] header:@"Authorization"], basic);

	// a PUT into a missing collection makes the parents, then goes again
	[BRSTestHTTP reset];
	__block int puts = 0;
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  if ([r.method isEqualToString:@"PUT"])
		  return puts++ == 0 ? status(409) : [BRSTestHTTPResponse status:201 headers:@{@"ETag" : @"\"d1\""} body:nil];
	  if ([r.url hasSuffix:@"/v1/"])
		  return status(405);
	  return status(201);
	}];
	BRSStorageResponse *resp =
			[self perform:(struct brs_req_t){.kind = BRS_REQ_PUT, .path = "v1/d/abc/s/1", .body = (const uint8_t *)"s", .body_len = 1}
					 with:c];
	XCTAssertEqual(resp.status, 200);
	XCTAssertEqualObjects(resp.etag, @"d1");
	NSMutableArray *calls = [NSMutableArray array];
	for (BRSTestHTTPRequest *r in BRSTestHTTP.requests)
		[calls addObject:[NSString stringWithFormat:@"%@ %@", r.method,
								 [r.url substringFromIndex:@"https://dav.test/remote/Beresta/".length]]];
	XCTAssertEqualObjects(calls,
			(@[ @"PUT v1/d/abc/s/1", @"MKCOL v1/", @"MKCOL v1/d/", @"MKCOL v1/d/abc/", @"MKCOL v1/d/abc/s/", @"PUT v1/d/abc/s/1" ]));
	for (BRSTestHTTPRequest *r in BRSTestHTTP.requests)
		XCTAssertEqualObjects([r header:@"Authorization"], basic);

	// create_only checks first
	[BRSTestHTTP reset];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(200);
	}];
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_PUT,
								 .path			  = "v1/m",
								 .body			  = (const uint8_t *)"m",
								 .body_len		  = 1,
								 .create_only	  = true}
					with:c];
	XCTAssertEqual(resp.status, 412);
	XCTAssertEqualObjects([BRSTestHTTP.requests valueForKey:@"method"], (@[ @"HEAD" ]));

	// PROPFIND: the collection itself is the shortest path, its children the rest
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  NSString *xml =
			  @"<?xml version=\"1.0\"?>\n<d:multistatus xmlns:d=\"DAV:\">\n"
			  @" <d:response><d:href>/remote/Beresta/v1/d/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/></d:resourcetype>"
			  @"</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>\n"
			  @" <d:response><d:href>https://dav.test/remote/Beresta/v1/d/0123456789abcdef/</d:href><d:propstat><d:prop><d:resourcetype>"
			  @"<d:collection/></d:resourcetype></d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat><d:propstat><d:prop><d:getetag/>"
			  @"</d:prop><d:status>HTTP/1.1 404 Not Found</d:status></d:propstat></d:response>\n"
			  @" <d:response><d:href>/remote/Beresta/v1/d/m%61n</d:href><d:propstat><d:prop><d:resourcetype/>"
			  @"<d:getcontentlength>42</d:getcontentlength><d:getetag>\"e-1\"</d:getetag></d:prop>"
			  @"<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>\n"
			  @" <d:response><d:href>/remote/Beresta/v1/d/.DS_Store</d:href><d:propstat><d:prop><d:getcontentlength>6</d:getcontentlength>"
			  @"</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>\n"
			  @" <d:response><d:href>/remote/Beresta/v1/d/gone</d:href><d:status>HTTP/1.1 404 Not Found</d:status></d:response>\n"
			  @"</d:multistatus>\n";
	  return [BRSTestHTTPResponse status:207 headers:nil body:utf8(xml)];
	}];
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_LIST, .path = "v1/d/"} with:c];
	XCTAssertEqual(resp.status, 200);
	XCTAssertEqualObjects([self names:resp], (@[ @"0123456789abcdef/", @"man" ]));
	XCTAssertEqual(resp.entries[1].size, 42u);
	XCTAssertEqualObjects(resp.entries[1].etag, @"e-1");
	BRSTestHTTPRequest *seen = [self lastRequest];
	XCTAssertEqualObjects(seen.method, @"PROPFIND");
	XCTAssertEqualObjects([seen header:@"Depth"], @"1");
	XCTAssertTrue([str(seen.body) containsString:@"<D:getetag/>"]);
	// a missing collection is an empty list; a DTD is refused
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return status(404);
	}];
	resp = [self perform:(struct brs_req_t){.kind = BRS_REQ_LIST, .path = "v1/d/"} with:c];
	XCTAssertEqual(resp.status, 200);
	XCTAssertEqual(resp.entries.count, 0u);
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return [BRSTestHTTPResponse
			   status:207
			  headers:nil
				 body:utf8(@"<?xml version=\"1.0\"?><!DOCTYPE d [<!ENTITY a \"aaaa\">]><d:multistatus xmlns:d=\"DAV:\"/>")];
	}];
	XCTAssertEqual([self perform:((struct brs_req_t){.kind = BRS_REQ_LIST, .path = "v1/d/"}) with:c].error, BRS_ERR_CORRUPT);
}


/* ==== whole rounds ==== */

- (void)testTwoLibrariesThroughTheRelay {
	NSData *key			= BRSTestKey();
	BRSTestDevice *a	= [self device:@"a" key:key settings:[self relaySettings]];
	BRSTestDevice *b	= [self device:@"b" key:key settings:[self relaySettings]];
	BRSTestRelay *relay = [self relayFor:a.library];

	NSError *error	 = nil;
	NSString *noteID = [a.library createNoteInFolder:nil text:@"Привіт\nз iPhone" error:&error];
	XCTAssertNotNil(noteID, @"%@", error);
	XCTAssertEqual(a.sync.status, BRSSyncStatusOff);
	[a.sync start];
	XCTAssertEqual(a.sync.status, BRSSyncStatusRunning);
	XCTAssertTrue([self waitForRoundAfter:0 of:a], @"%@", a.sync.lastError);
	XCTAssertNotNil(a.sync.lastSync);
	XCTAssertGreaterThanOrEqual(relay.objects.count, 3u);
	// the others hear of it
	XCTAssertTrue([relay.notifications.lastObject hasPrefix:@"{\"from\":\""], @"%@", relay.notifications);

	// b pulls it, list pages and all
	__block NSUInteger applied = 0;
	id token				   = [NSNotificationCenter.defaultCenter addObserverForName:BRSLibraryDidApplyRemoteChangesNotification
																				 object:b.library
																				  queue:nil
																			 usingBlock:^(NSNotification *n) {
															 applied++;
																			 }];
	[b.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:b], @"%@", b.sync.lastError);
	XCTAssertEqualObjects([self textOfOnlyNoteIn:b.library], @"Привіт\nз iPhone");
	BRSSpinUntil(0.2, ^BOOL {
	  return applied > 0;
	});
	XCTAssertGreaterThan(applied, 0u);
	[NSNotificationCenter.defaultCenter removeObserver:token];

	// an open note gets the other device's edit in its editor
	BRSEditorViewController *editor = [self editorOn:noteID in:b.library];
	XCTAssertEqualObjects(editor.textView.text, @"Привіт\nз iPhone");
	[self append:@" і з iPad" to:noteID in:a.library];
	XCTAssertTrue([self syncNow:a], @"%@", a.sync.lastError);
	XCTAssertTrue([self syncNow:b], @"%@", b.sync.lastError);
	XCTAssertEqualObjects(editor.textView.text, @"Привіт\nз iPhone і з iPad");

	// an attachment goes up from its file and comes down into one
	NSMutableData *data = [NSMutableData dataWithLength:300000];
	arc4random_buf(data.mutableBytes, data.length);
	NSString *attachment = [self attach:data to:noteID in:a.library];
	XCTAssertTrue([self syncNow:a], @"%@", a.sync.lastError);
	XCTAssertTrue([self syncNow:b], @"%@", b.sync.lastError);
	XCTAssertTrue([b.library attachmentWithID:attachment error:&error].local, @"%@", error);
	NSString *path = [b.library openAttachment:attachment error:&error];
	XCTAssertNotNil(path, @"%@", error);
	XCTAssertEqualObjects([NSData dataWithContentsOfFile:path], data);

	// the relay no longer takes the secret: the user has to look
	relay.secret = @"another-secret-0123456789abcdef";
	XCTAssertFalse([self syncNow:b]);
	XCTAssertEqual(b.sync.status, BRSSyncStatusFailed);
	XCTAssertEqual(b.sync.lastError.code, BRS_ERR_AUTH);
	XCTAssertTrue(b.sync.lastError.localizedDescription.length > 0);
	const NSUInteger rounds = b.sync.roundCount;
	[self append:@"!" to:noteID in:b.library];
	BRSSpinUntil(0.5, ^BOOL {
	  return NO;
	});
	XCTAssertEqual(b.sync.roundCount, rounds);
}

- (void)testCompositionHoldsTheResponses {
	NSData *key		 = BRSTestKey();
	BRSTestDevice *a = [self device:@"a" key:key settings:[self relaySettings]];
	BRSTestDevice *b = [self device:@"b" key:key settings:[self relaySettings]];
	[self relayFor:a.library];
	[a.library createNoteInFolder:nil text:@"held" error:NULL];
	[a.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:a], @"%@", a.sync.lastError);

	// an editor of b composes (IME): the responses wait, nothing reaches the library
	[b.library beginComposition];
	[b.sync start];
	BRSSpinUntil(1.0, ^BOOL {
	  return NO;
	});
	XCTAssertEqual(b.sync.status, BRSSyncStatusRunning);
	XCTAssertEqual(b.sync.roundCount, 0u);
	XCTAssertEqual([b.library notesForQuery:nil limit:10 offset:0].count, 0u);

	// the composition ends: the held responses go in, the round ends
	[b.library endComposition];
	XCTAssertTrue([self waitForRoundAfter:0 of:b], @"%@", b.sync.lastError);
	XCTAssertEqualObjects([self textOfOnlyNoteIn:b.library], @"held");
}

- (void)testRequestsDuringARoundMakeOneMore {
	BRSTestDevice *a = [self device:@"a" key:BRSTestKey() settings:[self relaySettings]];
	[self relayFor:a.library];
	[a.sync start];
	// three asks while the first round runs: one round after it
	[a.sync syncNow];
	[a.sync syncNow];
	[a.sync syncNow];
	XCTAssertTrue(BRSSpinUntil(30, ^BOOL {
	  return a.sync.roundCount >= 2 && a.sync.status != BRSSyncStatusRunning;
	}));
	BRSSpinUntil(0.3, ^BOOL {
	  return NO;
	});
	XCTAssertEqual(a.sync.roundCount, 2u);
	XCTAssertEqual(a.sync.status, BRSSyncStatusIdle);
}

- (void)testNetworkErrorsAreRetried {
	BRSTestDevice *a	   = [self device:@"a" key:BRSTestKey() settings:[self relaySettings]];
	a.sync.firstRetryDelay = 0.2;
	BRSTestRelay *relay	   = [[BRSTestRelay alloc] initWithSecret:BRSTestRelaySecret(a.library)];
	__block BOOL down	   = YES;
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return down ? [BRSTestHTTPResponse failure] : [relay respond:r];
	}];
	[a.sync start];
	XCTAssertFalse([self waitForRoundAfter:0 of:a]);
	XCTAssertEqual(a.sync.lastError.code, BRS_ERR_NET);
	// the network is back: the retry goes well by itself
	down = NO;
	XCTAssertTrue([self waitForRoundAfter:1 of:a], @"%@", a.sync.lastError);
	XCTAssertNil(a.sync.lastError);
}

// two devices of one library, in step through a relay that is away while _down; they wait
// firstRetryDelay after a failure
- (NSArray<BRSTestDevice *> *)devicesInStepWithFirstRetryDelay:(NSTimeInterval)delay {
	NSData *key			= BRSTestKey();
	BRSTestDevice *a	= [self device:@"a" key:key settings:[self relaySettings]];
	BRSTestDevice *b	= [self device:@"b" key:key settings:[self relaySettings]];
	BRSTestRelay *relay = [[BRSTestRelay alloc] initWithSecret:BRSTestRelaySecret(a.library)];
	[self answer:^BRSTestHTTPResponse *(BRSTestHTTPRequest *r) {
	  return self->_down ? [BRSTestHTTPResponse failure] : [relay respond:r];
	}];
	for (BRSTestDevice *d in @[ a, b ]) {
		d.sync.firstRetryDelay = delay;
		[d.sync start];
		XCTAssertTrue([self waitForRoundAfter:0 of:d], @"%@", d.sync.lastError);
	}
	return @[ a, b ];
}

- (void)editNoteIn:(BRSTestDevice *)d {
	XCTAssertNotNil([d.library createNoteInFolder:nil text:@"правка" error:NULL]);
	[d.library noteDidEdit];
}

// waits until d has made rounds rounds and rests
- (BOOL)wait:(BRSTestDevice *)d forRounds:(NSUInteger)rounds {
	return BRSSpinUntil(5, ^BOOL {
	  return d.sync.roundCount >= rounds && d.sync.status != BRSSyncStatusRunning;
	});
}

// a poke of another device's write starts a round that only pulls: the round of an edit made just
// before still comes
- (void)testPokeKeepsThePushOfAnEdit {
	NSArray *devices = [self devicesInStepWithFirstRetryDelay:5];
	BRSTestDevice *a = devices[0], *b = devices[1];
	[self editNoteIn:b];
	[b.sync relayDidPoke];
	XCTAssertEqual(b.sync.status, BRSSyncStatusRunning);
	// the poke's round, then the edit's
	XCTAssertTrue([self wait:b forRounds:3]);
	XCTAssertTrue([self syncNow:a], @"%@", a.sync.lastError);
	XCTAssertEqualObjects([self textOfOnlyNoteIn:a.library], @"правка");
}

// the same as the app goes to the background: the edit does not wait for its pause
- (void)testBackgroundPushesAnEditAfterAPoke {
	NSArray *devices = [self devicesInStepWithFirstRetryDelay:5];
	BRSTestDevice *a = devices[0], *b = devices[1];
	b.sync.editDelay = 3600;
	[self editNoteIn:b];
	[b.sync relayDidPoke];
	XCTAssertEqual(b.sync.status, BRSSyncStatusRunning);
	[NSNotificationCenter.defaultCenter postNotificationName:UIApplicationDidEnterBackgroundNotification
													  object:UIApplication.sharedApplication];
	XCTAssertTrue([self wait:b forRounds:3]);
	XCTAssertTrue([self syncNow:a], @"%@", a.sync.lastError);
	XCTAssertEqualObjects([self textOfOnlyNoteIn:a.library], @"правка");
}

// an edit made while the retry of a poke's round waits: the retry pushes it
- (void)testRetryTakesTheRequestsMadeMeanwhile {
	NSArray *devices = [self devicesInStepWithFirstRetryDelay:1];
	BRSTestDevice *a = devices[0], *b = devices[1];
	_down = YES;
	[b.sync relayDidPoke];
	XCTAssertFalse([self waitForRoundAfter:1 of:b]);
	XCTAssertEqual(b.sync.lastError.code, BRS_ERR_NET);
	_down = NO;
	[self editNoteIn:b];
	XCTAssertTrue([self wait:b forRounds:3]);
	XCTAssertEqual(b.sync.status, BRSSyncStatusIdle, @"%@", b.sync.lastError);
	XCTAssertEqual(b.sync.roundCount, 3u); // the retry's, no other
	XCTAssertTrue([self syncNow:a], @"%@", a.sync.lastError);
	XCTAssertEqualObjects([self textOfOnlyNoteIn:a.library], @"правка");
}

// the relay connects again while the retry of a push waits: that push goes at once
- (void)testReconnectionTakesTheRetry {
	NSArray *devices = [self devicesInStepWithFirstRetryDelay:3600];
	BRSTestDevice *a = devices[0], *b = devices[1];
	_down = YES;
	[self editNoteIn:b];
	XCTAssertFalse([self waitForRoundAfter:1 of:b]);
	XCTAssertEqual(b.sync.lastError.code, BRS_ERR_NET);
	_down = NO;
	[b.sync relayDidConnect];
	XCTAssertTrue([self waitForRoundAfter:2 of:b], @"%@", b.sync.lastError);
	XCTAssertTrue([self syncNow:a], @"%@", a.sync.lastError);
	XCTAssertEqualObjects([self textOfOnlyNoteIn:a.library], @"правка");
}

- (void)testTwoDevicesThroughAFolder {
	NSData *key		 = BRSTestKey();
	BRSTestDevice *a = [self device:@"a" key:key settings:[self folderSettings]];
	BRSTestDevice *b = [self device:@"b" key:key settings:[self folderSettings]];
	[a.library createNoteInFolder:nil text:@"у теці" error:NULL];
	[a.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:a], @"%@", a.sync.lastError);
	// the first round was a whole one: the next compaction is a day away
	XCTAssertNotNil([a.defaults objectForKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastCompact"]]);
	[b.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:b], @"%@", b.sync.lastError);
	XCTAssertEqualObjects([self textOfOnlyNoteIn:b.library], @"у теці");
}

- (void)testAnotherLibrarysStorage {
	BRSTestDevice *a = [self device:@"a" key:BRSTestKey() settings:[self folderSettings]];
	BRSTestDevice *b = [self device:@"b" key:BRSTestKey() settings:[self folderSettings]];
	[a.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:a]);
	[b.sync start];
	XCTAssertFalse([self waitForRoundAfter:0 of:b]);
	XCTAssertEqual(b.sync.lastError.code, BRS_ERR_CRYPTO);
	// it waits for the user: an edit plans no round
	[b.library createNoteInFolder:nil text:@"x" error:NULL];
	[b.library noteDidEdit];
	BRSSpinUntil(0.5, ^BOOL {
	  return NO;
	});
	XCTAssertEqual(b.sync.roundCount, 1u);
	// the user asks: it tries again
	XCTAssertFalse([self syncNow:b]);
	XCTAssertEqual(b.sync.lastError.code, BRS_ERR_CRYPTO);
}

- (void)testApplySettings {
	BRSTestDevice *a = [self device:@"a" key:BRSTestKey() settings:[[BRSSyncSettings alloc] init]];
	[a.sync start];
	XCTAssertEqual(a.sync.status, BRSSyncStatusOff);
	[a.sync syncNow];
	XCTAssertEqual(a.sync.status, BRSSyncStatusOff);

	// fields that make no storage are refused and not saved
	BRSSyncSettings *bad = [[BRSSyncSettings alloc] init];
	bad.kind			 = BRSStorageKindWebDAV;
	bad.webdavURL		 = @"http://nas.lan/dav";
	NSError *error		 = nil;
	XCTAssertFalse([a.sync applySettings:bad error:&error]);
	XCTAssertEqual(error.code, BRS_ERR_INVALID);
	XCTAssertEqual(a.sync.settings.kind, BRSStorageKindNone);

	[self relayFor:a.library];
	XCTAssertTrue([a.sync applySettings:[self relaySettings] error:&error], @"%@", error);
	XCTAssertEqual(a.sync.status, BRSSyncStatusRunning);
	XCTAssertTrue([self waitForRoundAfter:0 of:a], @"%@", a.sync.lastError);
	XCTAssertEqual(a.sync.settings.kind, BRSStorageKindRelay);
	XCTAssertEqualObjects([a.defaults objectForKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastSync"]], a.sync.lastSync);

	XCTAssertTrue([a.sync applySettings:[[BRSSyncSettings alloc] init] error:&error]);
	XCTAssertEqual(a.sync.status, BRSSyncStatusOff);
	XCTAssertNil(a.sync.lastSync);
}

- (void)testStopInTheMiddleOfARound {
	NSData *key		 = BRSTestKey();
	BRSTestDevice *a = [self device:@"a" key:key settings:[self relaySettings]];
	[self relayFor:a.library];
	[a.library createNoteInFolder:nil text:@"one" error:NULL];
	@autoreleasepool {
		BRSSyncController *sync = [[BRSSyncController alloc] initWithLibrary:a.library defaults:a.defaults secrets:a.secrets];
		[sync start];
		XCTAssertEqual(sync.status, BRSSyncStatusRunning);
		sync = nil; // dealloc stops it: what is out goes back to the core
	}
	BRSSpinUntil(0.5, ^BOOL {
	  return NO;
	});
	// the library is free for another round, which goes well
	[a.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:a], @"%@", a.sync.lastError);
	[a.sync stop];
	XCTAssertEqual(a.sync.status, BRSSyncStatusOff);
}

@end
