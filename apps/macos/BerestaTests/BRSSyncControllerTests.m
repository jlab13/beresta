#import <XCTest/XCTest.h>

#import "BRSSyncTestSupport.h"
#import "Sync/BRSSyncController.h"

@interface BRSSyncControllerTests : XCTestCase
@end

// a device: its library, its controller, settings of its own
@interface BRSTestDevice : NSObject
@property BRSLibrary *library;
@property BRSSyncController *sync;
@property NSUserDefaults *defaults;
@property BRSMemorySecrets *secrets;
@end

@implementation BRSTestDevice
@end

@implementation BRSSyncControllerTests {
	NSString *_dir;
	NSMutableArray<BRSTestDevice *> *_devices;
	NSTask *_server;
}

- (void)setUp {
	_dir	 = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	_devices = [NSMutableArray array];
}

- (void)tearDown {
	for (BRSTestDevice *d in _devices) {
		[d.sync stop];
		[d.library close];
		BRSRemoveDefaults(d.defaults);
	}
	[_server terminate];
	[_server waitUntilExit];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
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
	[_devices addObject:d];
	return d;
}

- (BRSSyncSettings *)folderSettings {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindFolder;
	s.folderPath	   = [_dir stringByAppendingPathComponent:@"storage"];
	return s;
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

- (NSString *)textOfOnlyNoteIn:(BRSLibrary *)lib {
	NSArray<BRSNote *> *notes = [lib notesForQuery:nil limit:10 offset:0];
	if (notes.count != 1)
		return nil;
	return [lib textOfNote:notes[0].noteID error:NULL];
}

- (void)testTwoDevicesThroughAFolder {
	NSData *key		 = BRSTestKey();
	BRSTestDevice *a = [self device:@"a" key:key settings:[self folderSettings]];
	BRSTestDevice *b = [self device:@"b" key:key settings:[self folderSettings]];

	XCTAssertEqual(a.sync.status, BRSSyncStatusOff);
	[a.sync start];
	XCTAssertEqual(a.sync.status, BRSSyncStatusRunning);
	XCTAssertTrue([self waitForRoundAfter:0 of:a], @"%@", a.sync.lastError);
	XCTAssertNotNil(a.sync.lastSync);
	// the first round was a whole one: the next compaction is a day away
	XCTAssertNotNil([a.defaults objectForKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastCompact"]]);

	// a note made on a goes out ~editDelay after the edit
	NSError *error = nil;
	XCTAssertNotNil([a.library createNoteInFolder:nil text:@"Привіт\nз Мака" error:&error], @"%@", error);
	NSUInteger rounds = a.sync.roundCount;
	[a.library noteDidEdit];
	XCTAssertTrue([self waitForRoundAfter:rounds of:a], @"%@", a.sync.lastError);

	// b pulls it in its first round
	__block NSUInteger applied = 0;
	id token				   = [NSNotificationCenter.defaultCenter addObserverForName:BRSLibraryDidApplyRemoteChangesNotification
																				 object:b.library
																				  queue:nil
																			 usingBlock:^(NSNotification *n) {
															 applied++;
																			 }];
	[b.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:b], @"%@", b.sync.lastError);
	XCTAssertEqualObjects([self textOfOnlyNoteIn:b.library], @"Привіт\nз Мака");
	XCTAssertGreaterThan(applied, 0u);
	[NSNotificationCenter.defaultCenter removeObserver:token];

	// and back
	NSString *noteID = [b.library notesForQuery:nil limit:1 offset:0][0].noteID;
	XCTAssertTrue([b.library trashNote:noteID error:&error]);
	rounds = b.sync.roundCount;
	[b.sync syncNow];
	XCTAssertTrue([self waitForRoundAfter:rounds of:b]);
	rounds = a.sync.roundCount;
	[a.sync syncNow];
	XCTAssertTrue([self waitForRoundAfter:rounds of:a]);
	XCTAssertTrue([a.library noteWithID:noteID].trashed);
}

- (void)testRequestsDuringARoundMakeOneMore {
	NSData *key		 = BRSTestKey();
	BRSTestDevice *a = [self device:@"a" key:key settings:[self folderSettings]];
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

- (void)testCompositionHoldsThePump {
	NSData *key		 = BRSTestKey();
	BRSTestDevice *a = [self device:@"a" key:key settings:[self folderSettings]];
	BRSTestDevice *b = [self device:@"b" key:key settings:[self folderSettings]];
	[a.library createNoteInFolder:nil text:@"held" error:NULL];
	[a.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:a]);

	// an editor of b composes (IME): the round waits, nothing reaches the library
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

- (void)testAnotherLibrarysStorage {
	BRSTestDevice *a = [self device:@"a" key:BRSTestKey() settings:[self folderSettings]];
	BRSTestDevice *b = [self device:@"b" key:BRSTestKey() settings:[self folderSettings]];
	[a.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:a]);
	[b.sync start];
	XCTAssertFalse([self waitForRoundAfter:0 of:b]);
	XCTAssertEqual(b.sync.status, BRSSyncStatusFailed);
	XCTAssertEqual(b.sync.lastError.code, BRS_ERR_CRYPTO);
	XCTAssertTrue([b.sync.lastError.localizedDescription length] > 0);

	// it waits for the user: an edit plans no round
	[b.library createNoteInFolder:nil text:@"x" error:NULL];
	[b.library noteDidEdit];
	BRSSpinUntil(0.5, ^BOOL {
	  return NO;
	});
	XCTAssertEqual(b.sync.roundCount, 1u);
	// the user asks: it tries again
	[b.sync syncNow];
	XCTAssertFalse([self waitForRoundAfter:1 of:b]);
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

	XCTAssertTrue([a.sync applySettings:[self folderSettings] error:&error], @"%@", error);
	XCTAssertEqual(a.sync.status, BRSSyncStatusRunning);
	XCTAssertTrue([self waitForRoundAfter:0 of:a]);
	XCTAssertEqual(a.sync.settings.kind, BRSStorageKindFolder);
	NSDate *last = [a.defaults objectForKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastSync"]];
	XCTAssertEqualObjects(last, a.sync.lastSync);

	XCTAssertTrue([a.sync applySettings:[[BRSSyncSettings alloc] init] error:&error]);
	XCTAssertEqual(a.sync.status, BRSSyncStatusOff);
	XCTAssertNil(a.sync.lastSync);
}

- (void)testControllerGoesAwayDuringARound {
	BRSTestDevice *a = [self device:@"a" key:BRSTestKey() settings:[self folderSettings]];
	@autoreleasepool {
		BRSSyncController *sync = [[BRSSyncController alloc] initWithLibrary:a.library defaults:a.defaults secrets:a.secrets];
		[sync start];
		XCTAssertEqual(sync.status, BRSSyncStatusRunning);
		sync = nil; // dealloc stops it: the worker is cancelled before the wake's context goes
	}
	BRSSpinUntil(0.5, ^BOOL {
	  return NO;
	});
	// the library is free for another round
	[a.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:a], @"%@", a.sync.lastError);
}


/* ==== over WebDAV (rclone), credentials that need escaping ==== */

static NSString *rclonePath(void) {
	for (NSString *p in @[ @"/opt/homebrew/bin/rclone", @"/usr/local/bin/rclone" ])
		if ([NSFileManager.defaultManager isExecutableFileAtPath:p])
			return p;
	return nil;
}

- (void)testWebDAVWithEscapedCredentials {
	NSString *rclone = rclonePath();
	if (!rclone)
		XCTSkip(@"rclone is not installed");
	NSString *root = [_dir stringByAppendingPathComponent:@"webdav"];
	[NSFileManager.defaultManager createDirectoryAtPath:root withIntermediateDirectories:YES attributes:nil error:NULL];
	const int port = 20000 + (int)arc4random_uniform(20000);
	NSString *user = @"me@example.com";
	// ASCII only: NSTask hands rclone its arguments decomposed (NFD), which changes letters like ї
	NSString *password = @"p:a@ss/w%rd &?#";
	_server			   = [[NSTask alloc] init];
	_server.launchPath = rclone;
	_server.arguments  = @[
		@"serve", @"webdav", @"--user", user, @"--pass", password, @"--addr", [NSString stringWithFormat:@"127.0.0.1:%d", port], root
	];
	_server.standardOutput = NSFileHandle.fileHandleWithNullDevice;
	_server.standardError  = NSFileHandle.fileHandleWithNullDevice;
	[_server launch];

	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindWebDAV;
	s.webdavURL		   = [NSString stringWithFormat:@"http://127.0.0.1:%d/beresta", port];
	s.webdavUser	   = user;
	s.webdavPassword   = password;
	NSData *key		   = BRSTestKey();
	BRSTestDevice *a   = [self device:@"a" key:key settings:s];
	BRSTestDevice *b   = [self device:@"b" key:key settings:s];
	[a.library createNoteInFolder:nil text:@"через WebDAV" error:NULL];

	// the server may take a moment to listen
	for (int i = 0; i < 20; i++) {
		const NSUInteger n = a.sync.roundCount;
		if (i == 0)
			[a.sync start];
		else
			[a.sync syncNow];
		if ([self waitForRoundAfter:n of:a] || a.sync.lastError.code != BRS_ERR_NET)
			break;
		BRSSpinUntil(0.25, ^BOOL {
		  return NO;
		});
	}
	XCTAssertEqual(a.sync.status, BRSSyncStatusIdle, @"%@", a.sync.lastError);
	[b.sync start];
	XCTAssertTrue([self waitForRoundAfter:0 of:b], @"%@", b.sync.lastError);
	XCTAssertEqualObjects([self textOfOnlyNoteIn:b.library], @"через WebDAV");

	// a wrong password: AUTH, and no rounds by themselves until the user mends it
	BRSSyncSettings *wrong = [s copy];
	wrong.webdavPassword   = @"nope";
	NSError *error		   = nil;
	XCTAssertTrue([b.sync applySettings:wrong error:&error], @"%@", error);
	XCTAssertFalse([self waitForRoundAfter:1 of:b]);
	XCTAssertEqual(b.sync.lastError.code, BRS_ERR_AUTH);
}

@end
