#import <XCTest/XCTest.h>
#import <objc/message.h>

#import "BRSSyncTestSupport.h"
#import "Core/BRSKeychain.h"
#import "Sync/BRSOnboardingWindowController.h"
#import "Sync/BRSPairing.h"
#import "Sync/BRSSyncController.h"
#import "Sync/BRSSyncStatusView.h"
#import "Sync/BRSSyncUI.h"
#import "Sync/BRSSyncWindows.h"

/* the windows can not be seen here: these drive them through their actions and look at what
   they hold and how big they are */

@interface BRSSyncWindowsTests : XCTestCase
@end

// an action of a private class: (void)action:(id)sender
static void call(id obj, NSString *selector) { ((void (*)(id, SEL, id))objc_msgSend)(obj, NSSelectorFromString(selector), nil); }

static void callWith(id obj, NSString *selector, id arg) {
	((void (*)(id, SEL, id))objc_msgSend)(obj, NSSelectorFromString(selector), arg);
}

static NSWindow *windowTitled(NSString *title) {
	for (NSWindow *w in NSApp.windows)
		if (w.isVisible && [w.title isEqualToString:title])
			return w;
	return nil;
}

static void findViews(NSView *v, Class cls, NSMutableArray *out) {
	if ([v isKindOfClass:cls])
		[out addObject:v];
	for (NSView *s in v.subviews)
		findViews(s, cls, out);
}

// a window of a sane size, with no layout left ambiguous
static void checkLayout(NSWindow *w) {
	[w layoutIfNeeded];
	XCTAssertGreaterThan(w.frame.size.width, 300);
	XCTAssertLessThan(w.frame.size.width, 800);
	XCTAssertGreaterThan(w.frame.size.height, 150);
	XCTAssertLessThan(w.frame.size.height, 1000);
	XCTAssertFalse(w.contentView.hasAmbiguousLayout);
}

@implementation BRSSyncWindowsTests {
	NSString *_dir;
	BRSLibrary *_lib;
	BRSSyncController *_sync;
	NSUserDefaults *_defaults;
}

- (void)setUp {
	_dir				 = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	_lib				 = BRSTestLibrary(_dir, @"lib", BRSTestKey());
	_defaults			 = BRSTestDefaults();
	_sync				 = [[BRSSyncController alloc] initWithLibrary:_lib defaults:_defaults secrets:[[BRSMemorySecrets alloc] init]];
	_sync.activeInterval = _sync.backgroundInterval = 3600;
	[_sync start];
}

- (void)tearDown {
	for (NSWindow *w in NSApp.windows)
		[w close];
	[_sync stop];
	[_lib close];
	BRSRemoveDefaults(_defaults);
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

- (void)testUkrainianTable {
	NSString *path = [NSBundle.mainBundle pathForResource:@"Sync" ofType:@"strings" inDirectory:nil forLocalization:@"uk"];
	XCTAssertNotNil(path);
	NSDictionary *table = [NSDictionary dictionaryWithContentsOfFile:path];
	XCTAssertEqualObjects(table[@"Sync Off"], @"Синхронізацію вимкнено");
	XCTAssertGreaterThan(table.count, 100u);
}

- (void)testStorageForm {
	BRSStorageForm *form = [[BRSStorageForm alloc] initWithNoneTitle:@"Off"];
	BRSSyncSettings *s	 = [[BRSSyncSettings alloc] init];
	s.kind				 = BRSStorageKindS3;
	s.s3Bucket			 = @"b";
	s.s3Endpoint		 = @"https://e.example.com";
	s.s3AccessKey		 = @"AK";
	s.s3SecretKey		 = @"SK";
	s.webdavURL			 = @"https://dav.example.com";
	s.allowInsecure		 = YES;
	form.settings		 = s;
	XCTAssertEqualObjects(form.settings, s);
	XCTAssertGreaterThan(form.fittingSize.width, 300);
	XCTAssertFalse(form.hasAmbiguousLayout);
}

- (void)testSettingsCheckAndSave {
	[BRSSyncWindows showSettingsWithLibrary:_lib sync:_sync];
	NSWindow *w = NSApp.keyWindow ?: windowTitled(@"Sync");
	for (NSWindow *x in NSApp.windows)
		if ([x.contentViewController isKindOfClass:NSTabViewController.class])
			w = x;
	XCTAssertNotNil(w);
	XCTAssertTrue(w.isVisible);
	checkLayout(w);

	NSViewController *pane = ((NSTabViewController *)w.contentViewController).tabViewItems[0].viewController;
	BRSStorageForm *form   = [pane valueForKey:@"form"];
	NSTextField *status	   = [pane valueForKey:@"status"];
	XCTAssertEqual(form.settings.kind, BRSStorageKindNone);

	// a field missing: said, nothing saved
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindFolder;
	form.settings	   = s;
	call(pane, @"checkAndSave:");
	XCTAssertEqual(_sync.settings.kind, BRSStorageKindNone);
	XCTAssertTrue(status.stringValue.length > 0);

	// a folder: saved, a round, its result in the status line
	s.folderPath  = [_dir stringByAppendingPathComponent:@"storage"];
	form.settings = s;
	call(pane, @"checkAndSave:");
	XCTAssertEqual(_sync.settings.kind, BRSStorageKindFolder);
	XCTAssertTrue(BRSSpinUntil(10, ^BOOL {
	  return self->_sync.status == BRSSyncStatusIdle;
	}));
	XCTAssertTrue([status.stringValue containsString:[_dir stringByAppendingPathComponent:@"storage"].stringByAbbreviatingWithTildeInPath],
			@"%@", status.stringValue);

	call(pane, @"turnOff:");
	XCTAssertEqual(_sync.status, BRSSyncStatusOff);
	XCTAssertEqual(_sync.settings.kind, BRSStorageKindNone);
}

- (void)testRecoveryKeyWindow {
	[BRSSyncWindows showRecoveryKeyWithLibrary:_lib];
	NSWindow *w = windowTitled(NSLocalizedStringFromTable(@"Recovery Key", @"Sync", nil));
	XCTAssertNotNil(w);
	checkLayout(w);
	NSMutableArray<BRSRecoveryKeyView *> *views = [NSMutableArray array];
	findViews(w.contentView, BRSRecoveryKeyView.class, views);
	XCTAssertEqual(views.count, 1u);
	XCTAssertEqualObjects([BRSPairing keyFromText:views[0].recoveryKey storageURI:NULL error:NULL], _lib.key);
}

- (void)testPairingWindow {
	BRSSyncSettings *s		= [[BRSSyncSettings alloc] init];
	s.kind					= BRSStorageKindWebDAV;
	s.webdavURL				= @"https://dav.example.com/beresta";
	s.webdavUser			= @"me";
	s.webdavPassword		= @"secret";
	BRSSyncController *sync = [[BRSSyncController alloc] initWithLibrary:_lib defaults:_defaults secrets:[[BRSMemorySecrets alloc] init]];
	XCTAssertTrue([sync applySettings:s error:NULL]);

	[BRSSyncWindows showPairingWithLibrary:_lib sync:sync];
	NSWindow *w = windowTitled(NSLocalizedStringFromTable(@"Add Another Device", @"Sync", nil));
	XCTAssertNotNil(w);
	checkLayout(w);
	// the code on screen is the key and the storage, without the password
	NSMutableArray<NSImageView *> *images = [NSMutableArray array];
	findViews(w.contentView, NSImageView.class, images);
	NSString *decoded = nil;
	for (NSImageView *iv in images)
		if (iv.image.size.width > 100)
			decoded = [BRSPairing textOfQRCodeInImage:iv.image];
	XCTAssertNotNil(decoded);
	XCTAssertFalse([decoded containsString:@"secret"]);
	NSString *uri = nil;
	XCTAssertEqualObjects([BRSPairing keyFromText:decoded storageURI:&uri error:NULL], _lib.key);
	XCTAssertEqualObjects(uri, @"webdavs://dav.example.com/beresta");
}

- (void)testStatusView {
	BRSSyncStatusView *v = [[BRSSyncStatusView alloc] initWithSync:nil];
	XCTAssertEqualObjects(v.accessibilityLabel, NSLocalizedStringFromTable(@"Sync Off", @"Sync", nil));
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindFolder;
	s.folderPath	   = [_dir stringByAppendingPathComponent:@"storage"];
	v.sync			   = _sync;
	XCTAssertTrue([_sync applySettings:s error:NULL]);
	XCTAssertEqualObjects(v.accessibilityLabel, NSLocalizedStringFromTable(@"Syncing…", @"Sync", nil));
	XCTAssertTrue(BRSSpinUntil(10, ^BOOL {
	  return self->_sync.status == BRSSyncStatusIdle;
	}));
	XCTAssertTrue([v.accessibilityLabel
			hasPrefix:[NSLocalizedStringFromTable(@"Synced %@", @"Sync", nil) stringByReplacingOccurrencesOfString:@"%@" withString:@""]]);
	XCTAssertGreaterThan(v.fittingSize.width, 50);
}


/* ==== the first run, with the key in a file (never the Keychain's) ==== */

- (NSString *)useKeyFile {
	NSString *file = [_dir stringByAppendingPathComponent:@"key"];
	[NSUserDefaults.standardUserDefaults registerDefaults:@{@"BRSKeyFile" : file}];
	return file;
}

- (void)forgetKeyFile {
	NSUserDefaults *d = NSUserDefaults.standardUserDefaults;
	for (NSString *name in @[ @"BRSSyncStorage", @"BRSSyncLastSync", @"BRSSyncLastCompact" ])
		[d removeObjectForKey:[BRSSyncSettings defaultsKey:name]];
	NSMutableDictionary *reg = [[d volatileDomainForName:NSRegistrationDomain] mutableCopy];
	[reg removeObjectForKey:@"BRSKeyFile"];
	[d setVolatileDomain:reg forName:NSRegistrationDomain];
	XCTAssertNil([d stringForKey:@"BRSKeyFile"]);
}

- (void)testOnboardingCreate {
	NSString *file		  = [self useKeyFile];
	__block NSData *given = nil;
	__block BOOL called	  = NO;
	[BRSOnboardingWindowController runWithCompletion:^BOOL(NSData *key, NSError **error) {
	  given	 = key;
	  called = YES;
	  return [BRSKeychain saveKey:key error:error];
	}];
	NSWindow *w = windowTitled(NSLocalizedStringFromTable(@"Welcome to Beresta", @"Sync", nil));
	XCTAssertNotNil(w);
	checkLayout(w);
	id wc = w.windowController;

	call(wc, @"showCreate:");
	checkLayout(w);
	NSButton *cont = [wc valueForKey:@"createContinue"];
	XCTAssertFalse(cont.enabled);
	NSButton *check = [wc valueForKey:@"savedCheck"];
	[check performClick:nil];
	XCTAssertTrue(cont.enabled);
	NSData *made								= [wc valueForKey:@"newKey"];
	NSMutableArray<BRSRecoveryKeyView *> *views = [NSMutableArray array];
	findViews(w.contentView, BRSRecoveryKeyView.class, views);
	XCTAssertEqualObjects([BRSPairing keyFromText:views[0].recoveryKey storageURI:NULL error:NULL], made);

	[cont performClick:nil];
	checkLayout(w);
	call(wc, @"createDone:");
	XCTAssertTrue(called);
	XCTAssertEqualObjects(given, made);
	XCTAssertEqualObjects([NSData dataWithContentsOfFile:file], made);
	XCTAssertFalse(w.isVisible);
	[self forgetKeyFile];
}

- (void)testOnboardingJoinWithPairingText {
	NSString *file			  = [self useKeyFile];
	NSData *key				  = BRSTestKey();
	NSString *storage		  = [_dir stringByAppendingPathComponent:@"shared storage"];
	__block NSData *given	  = nil;
	__block NSString *refused = @"another key's library";
	[BRSOnboardingWindowController runWithCompletion:^BOOL(NSData *k, NSError **error) {
	  // the app opens the library with it and keeps it (BRSLibrary's openAtPath:keepingKey:…); at
	  // first it is not this library's
	  if (refused) {
		  *error = [NSError errorWithDomain:BRSErrorDomain code:BRS_ERR_CRYPTO userInfo:@{NSLocalizedDescriptionKey : refused}];
		  return NO;
	  }
	  given = k;
	  return [BRSKeychain saveKey:k error:error];
	}];
	NSWindow *w = windowTitled(NSLocalizedStringFromTable(@"Welcome to Beresta", @"Sync", nil));
	id wc		= w.windowController;
	call(wc, @"showJoin:");
	checkLayout(w);
	NSTextField *code	= [wc valueForKey:@"code"];
	NSButton *join		= [wc valueForKey:@"joinButton"];
	NSTextField *status = [wc valueForKey:@"codeStatus"];

	code.stringValue = @"beresta:1:nonsense";
	call(wc, @"codeChanged");
	XCTAssertFalse(join.enabled);
	XCTAssertTrue(status.stringValue.length > 0);

	// a QR image of the other device's code, as dropped
	NSString *text = [BRSPairing pairingTextForKey:key storageURI:[@"dir:" stringByAppendingString:storage]];
	callWith(wc, @"useImage:", [BRSPairing QRCodeForText:text size:200]);
	XCTAssertEqualObjects(code.stringValue, text);
	XCTAssertTrue(join.enabled);
	BRSStorageForm *form = [wc valueForKey:@"joinForm"];
	XCTAssertEqual(form.settings.kind, BRSStorageKindFolder);
	XCTAssertEqualObjects(form.settings.folderPath, storage);
	XCTAssertTrue(form.kindLocked);
	checkLayout(w);

	// the key does not open the library: said, and the window stays, with no key kept
	call(wc, @"join:");
	XCTAssertTrue(w.isVisible);
	NSMutableArray<NSTextField *> *said = [NSMutableArray array];
	findViews(w.attachedSheet.contentView, NSTextField.class, said);
	XCTAssertTrue([[said valueForKey:@"stringValue"] containsObject:refused], @"%@", said);
	XCTAssertFalse([NSFileManager.defaultManager fileExistsAtPath:file]);
	[w endSheet:w.attachedSheet];

	// another try
	refused = nil;
	call(wc, @"join:");
	XCTAssertFalse(w.isVisible);
	XCTAssertEqualObjects(given, key);
	XCTAssertEqualObjects([NSData dataWithContentsOfFile:file], key);
	BRSSyncSettings *saved = [BRSSyncSettings loadFromDefaults:BRSSyncSettings.standardDefaults secrets:[[BRSMemorySecrets alloc] init]];
	XCTAssertEqual(saved.kind, BRSStorageKindFolder);
	XCTAssertEqualObjects(saved.folderPath, storage);
	[self forgetKeyFile];
}

- (void)testOnboardingClosedGivesUp {
	__block BOOL called	  = NO;
	__block NSData *given = [NSData data];
	[BRSOnboardingWindowController runWithCompletion:^BOOL(NSData *key, NSError **error) {
	  called = YES;
	  given	 = key;
	  return YES;
	}];
	NSWindow *w = windowTitled(NSLocalizedStringFromTable(@"Welcome to Beresta", @"Sync", nil));
	[w performClose:nil];
	XCTAssertTrue(called);
	XCTAssertNil(given);
}

@end
