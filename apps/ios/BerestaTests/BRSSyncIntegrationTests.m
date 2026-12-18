// sync over URLSession against real servers on the host: rclone's S3 and WebDAV, the relay Worker
// under Node (relay-server.mjs). sync-test.sh starts them and passes where they listen through
// TEST_RUNNER_ variables; without them each test is skipped.
//
//   BRS_TEST_RELAY_URL        http://127.0.0.1:<port>
//   BRS_TEST_S3_ENDPOINT      http://127.0.0.1:<port>, bucket BRS_TEST_S3_BUCKET, keys
//                             BRS_TEST_S3_ACCESS_KEY and BRS_TEST_S3_SECRET_KEY
//   BRS_TEST_WEBDAV_URL       http://127.0.0.1:<port>, BRS_TEST_WEBDAV_USER, BRS_TEST_WEBDAV_PASSWORD

#import <XCTest/XCTest.h>

#import "BRSSyncTestSupport.h"
#import "Sync/BRSStorageClient.h"
#import "Sync/BRSSyncController+iOS.h"
#import "Sync/BRSSyncController.h"

@interface BRSIntegrationDevice : NSObject
@property BRSLibrary *library;
@property BRSSyncController *sync;
@property NSUserDefaults *defaults;
@end

@implementation BRSIntegrationDevice
@end

@interface BRSSyncIntegrationTests : XCTestCase
@end

@implementation BRSSyncIntegrationTests {
	NSString *_dir;
	NSMutableArray<BRSIntegrationDevice *> *_devices;
}

static NSString *env(NSString *name) {
	NSString *v = NSProcessInfo.processInfo.environment[name];
	return v.length ? v : nil;
}

// a fresh place on the server for each test
static NSString *uniqueName(void) { return [@"t-" stringByAppendingString:NSUUID.UUID.UUIDString.lowercaseString]; }

- (void)setUp {
	_dir	 = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	_devices = [NSMutableArray array];
	[NSFileManager.defaultManager createDirectoryAtPath:_dir withIntermediateDirectories:YES attributes:nil error:NULL];
	BRSStorageClient.protocolClasses = nil;
}

- (void)tearDown {
	for (BRSIntegrationDevice *d in _devices) {
		[d.sync stop];
		[d.library close];
		BRSRemoveDefaults(d.defaults);
	}
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}


/* ==== settings ==== */

- (BRSSyncSettings *)relay {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindRelay;
	s.relayHost		   = env(@"BRS_TEST_RELAY_URL");
	return s;
}

- (BRSSyncSettings *)s3 {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindS3;
	s.s3Endpoint	   = env(@"BRS_TEST_S3_ENDPOINT");
	s.s3Bucket		   = env(@"BRS_TEST_S3_BUCKET");
	s.s3Prefix		   = [uniqueName() stringByAppendingString:@"/notes"];
	s.s3Region		   = @"us-east-1";
	s.s3AccessKey	   = env(@"BRS_TEST_S3_ACCESS_KEY");
	s.s3SecretKey	   = env(@"BRS_TEST_S3_SECRET_KEY");
	return s;
}

- (BRSSyncSettings *)webdav {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindWebDAV;
	// a folder that does not exist yet (its parent does): the first PUT makes it
	s.webdavURL		 = [NSString stringWithFormat:@"%@/%@", env(@"BRS_TEST_WEBDAV_URL"), uniqueName()];
	s.webdavUser	 = env(@"BRS_TEST_WEBDAV_USER");
	s.webdavPassword = env(@"BRS_TEST_WEBDAV_PASSWORD");
	return s;
}


/* ==== helpers ==== */

- (BRSIntegrationDevice *)device:(NSString *)name key:(NSData *)key settings:(BRSSyncSettings *)settings {
	BRSIntegrationDevice *d	  = [[BRSIntegrationDevice alloc] init];
	d.library				  = BRSTestLibrary(_dir, name, key);
	d.defaults				  = BRSTestDefaults();
	BRSMemorySecrets *secrets = [[BRSMemorySecrets alloc] init];
	XCTAssertNotNil(d.library);
	NSError *error = nil;
	XCTAssertTrue([settings saveToDefaults:d.defaults secrets:secrets error:&error], @"%@", error);
	d.sync					  = [[BRSSyncController alloc] initWithLibrary:d.library defaults:d.defaults secrets:secrets];
	d.sync.editDelay		  = 0.1;
	d.sync.activeInterval	  = 3600;
	d.sync.backgroundInterval = 3600;
	d.sync.listPageSize		  = 2;
	[_devices addObject:d];
	return d;
}

- (BOOL)waitForRoundAfter:(NSUInteger)count of:(BRSIntegrationDevice *)d {
	XCTAssertTrue(BRSSpinUntil(60,
						  ^BOOL {
							return d.sync.roundCount > count && d.sync.status != BRSSyncStatusRunning;
						  }),
			@"no round ended");
	return d.sync.status == BRSSyncStatusIdle;
}

- (BOOL)syncNow:(BRSIntegrationDevice *)d {
	const NSUInteger rounds = d.sync.roundCount;
	[d.sync syncNow];
	return [self waitForRoundAfter:rounds of:d];
}

- (NSString *)textOfOnlyNoteIn:(BRSLibrary *)lib {
	NSArray<BRSNote *> *notes = [lib notesForQuery:nil limit:10 offset:0];
	return notes.count == 1 ? [lib textOfNote:notes[0].noteID error:NULL] : nil;
}

- (void)append:(NSString *)text to:(NSString *)note in:(BRSLibrary *)lib {
	brs_editor_t *ed = NULL;
	XCTAssertEqual(brs_editor_open(lib.handle, note.UTF8String, BRS_UNIT_UTF16, &ed), BRS_OK);
	const char *now = NULL;
	brs_editor_text(ed, &now, NULL);
	const char *ins = text.UTF8String;
	XCTAssertEqual(brs_editor_replace(ed, [NSString stringWithUTF8String:now].length, 0, ins, strlen(ins)), BRS_OK);
	brs_editor_close(ed);
	[lib noteDidEdit];
}

- (NSString *)attach:(NSData *)data to:(NSString *)note in:(BRSLibrary *)lib {
	NSString *file = [_dir stringByAppendingPathComponent:@"attachment.bin"];
	[data writeToFile:file atomically:YES];
	brs_editor_t *ed = NULL;
	XCTAssertEqual(brs_editor_open(lib.handle, note.UTF8String, BRS_UNIT_UTF16, &ed), BRS_OK);
	const char *now = NULL;
	brs_editor_text(ed, &now, NULL);
	XCTAssertEqual(brs_editor_attach(ed, [NSString stringWithUTF8String:now].length, file.fileSystemRepresentation, "data.bin",
						   "application/octet-stream", NULL, 0, 0, 0),
			BRS_OK);
	brs_editor_close(ed);
	[lib noteDidEdit];
	NSString *text			= [lib textOfNote:note error:NULL];
	NSRegularExpression *re = [NSRegularExpression regularExpressionWithPattern:@"blob:([0-9a-f]{32})" options:0 error:NULL];
	NSTextCheckingResult *m = [re firstMatchInString:text options:0 range:NSMakeRange(0, text.length)];
	XCTAssertNotNil(m, @"%@", text);
	return m ? [text substringWithRange:[m rangeAtIndex:1]] : @"";
}

// two libraries of one key through the storage: a note, edits both ways, an attachment
- (void)roundTrip:(BRSSyncSettings *)settings background:(BOOL)background {
	NSData *key				   = BRSTestKey();
	BRSIntegrationDevice *a	   = [self device:@"a" key:key settings:settings];
	BRSIntegrationDevice *b	   = [self device:@"b" key:key settings:settings];
	a.sync.backgroundTransfers = background;
	b.sync.backgroundTransfers = background;

	NSError *error	 = nil;
	NSString *noteID = [a.library createNoteInFolder:nil text:@"Сервер\nперший" error:&error];
	XCTAssertNotNil(noteID, @"%@", error);
	[a.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:a], @"%@", a.sync.lastError);
	[b.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:b], @"%@", b.sync.lastError);
	XCTAssertEqualObjects([self textOfOnlyNoteIn:b.library], @"Сервер\nперший");

	[self append:@" і другий" to:noteID in:b.library];
	XCTAssertTrue([self syncNow:b], @"%@", b.sync.lastError);
	XCTAssertTrue([self syncNow:a], @"%@", a.sync.lastError);
	XCTAssertEqualObjects([self textOfOnlyNoteIn:a.library], @"Сервер\nперший і другий");

	NSMutableData *data = [NSMutableData dataWithLength:700000];
	arc4random_buf(data.mutableBytes, data.length);
	NSString *attachment	  = [self attach:data to:noteID in:a.library];
	const NSUInteger inBefore = BRSStorageClient.backgroundTaskCount;
	XCTAssertTrue([self syncNow:a], @"%@", a.sync.lastError);
	XCTAssertTrue([self syncNow:b], @"%@", b.sync.lastError);
	NSString *path = [b.library openAttachment:attachment error:&error];
	XCTAssertNotNil(path, @"%@", error);
	XCTAssertEqualObjects([NSData dataWithContentsOfFile:path], data);
	// the blob went up and came down through the background session, or never touched it
	if (background)
		XCTAssertGreaterThanOrEqual(BRSStorageClient.backgroundTaskCount, inBefore + 2);
	else
		XCTAssertEqual(BRSStorageClient.backgroundTaskCount, inBefore);

	// nothing new: a round of conditional GETs
	XCTAssertTrue([self syncNow:a], @"%@", a.sync.lastError);
	XCTAssertTrue([self syncNow:b], @"%@", b.sync.lastError);
}


/* ==== the tests ==== */

- (void)testRelay {
	XCTSkipUnless(env(@"BRS_TEST_RELAY_URL") != nil, @"no relay (apps/ios/sync-test.sh)");
	[self roundTrip:[self relay] background:NO];
}

// attachments through the background session: what the app uses
- (void)testRelayInTheBackgroundSession {
	XCTSkipUnless(env(@"BRS_TEST_RELAY_URL") != nil, @"no relay (apps/ios/sync-test.sh)");
	[self roundTrip:[self relay] background:YES];
}

// a poke over the relay's WebSocket brings the other device's note without anyone asking
- (void)testRelayPokes {
	XCTSkipUnless(env(@"BRS_TEST_RELAY_URL") != nil, @"no relay (apps/ios/sync-test.sh)");
	NSData *key				= BRSTestKey();
	BRSIntegrationDevice *a = [self device:@"a" key:key settings:[self relay]];
	BRSIntegrationDevice *b = [self device:@"b" key:key settings:[self relay]];
	[a.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:a], @"%@", a.sync.lastError);
	[b.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:b], @"%@", b.sync.lastError);
	// b listens (the controller's listener, looked at from outside)
	XCTAssertTrue(BRSSpinUntil(20, ^BOOL {
	  return [[[b.sync valueForKey:@"relay"] valueForKey:@"connected"] boolValue] && b.sync.status != BRSSyncStatusRunning;
	}));
	const NSUInteger rounds = b.sync.roundCount;
	[a.library createNoteInFolder:nil text:@"через poke" error:NULL];
	[a.library noteDidEdit];
	XCTAssertTrue(BRSSpinUntil(30, ^BOOL {
	  return [[self textOfOnlyNoteIn:b.library] isEqualToString:@"через poke"];
	}));
	XCTAssertGreaterThan(b.sync.roundCount, rounds);
}

- (void)testS3 {
	XCTSkipUnless(env(@"BRS_TEST_S3_ENDPOINT") != nil, @"no S3 (apps/ios/sync-test.sh)");
	[self roundTrip:[self s3] background:NO];
}

- (void)testS3InTheBackgroundSession {
	XCTSkipUnless(env(@"BRS_TEST_S3_ENDPOINT") != nil, @"no S3 (apps/ios/sync-test.sh)");
	[self roundTrip:[self s3] background:YES];
}

- (void)testS3WrongSecret {
	XCTSkipUnless(env(@"BRS_TEST_S3_ENDPOINT") != nil, @"no S3 (apps/ios/sync-test.sh)");
	BRSSyncSettings *s		= [self s3];
	s.s3SecretKey			= @"not-the-secret";
	BRSIntegrationDevice *a = [self device:@"a" key:BRSTestKey() settings:s];
	[a.sync start];
	XCTAssertFalse([self waitForRoundAfter:0 of:a]);
	XCTAssertEqual(a.sync.lastError.code, BRS_ERR_AUTH);
}

- (void)testWebDAV {
	XCTSkipUnless(env(@"BRS_TEST_WEBDAV_URL") != nil, @"no WebDAV (apps/ios/sync-test.sh)");
	[self roundTrip:[self webdav] background:NO];
}

- (void)testWebDAVInTheBackgroundSession {
	XCTSkipUnless(env(@"BRS_TEST_WEBDAV_URL") != nil, @"no WebDAV (apps/ios/sync-test.sh)");
	[self roundTrip:[self webdav] background:YES];
}

- (void)testWebDAVWrongPassword {
	XCTSkipUnless(env(@"BRS_TEST_WEBDAV_URL") != nil, @"no WebDAV (apps/ios/sync-test.sh)");
	BRSSyncSettings *s		= [self webdav];
	s.webdavPassword		= @"not-the-password";
	BRSIntegrationDevice *a = [self device:@"a" key:BRSTestKey() settings:s];
	[a.sync start];
	XCTAssertFalse([self waitForRoundAfter:0 of:a]);
	XCTAssertEqual(a.sync.lastError.code, BRS_ERR_AUTH);
}

@end
