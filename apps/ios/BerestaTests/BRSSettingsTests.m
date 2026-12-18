// Settings (docs/ui.md §2.6), the sidebar's sync status (§2.7) and the pages of the key, over a
// sync controller whose state the test sets (no round, no network)

#import <XCTest/XCTest.h>

#import "Core/BRSLibrary.h"
#import "Sync/BRSPairing.h"
#import "Sync/BRSSettingsViewController.h"
#import "Sync/BRSSyncStatusItem.h"
#import "Sync/BRSSyncUI.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)

// a controller in the state the test gives it: the settings applied are kept, a round never runs
@interface BRSFakeSync : BRSSyncController
@property(nonatomic) BRSSyncStatus fakeStatus;
@property(nullable) NSError *fakeError;
@property(nullable) NSDate *fakeLastSync;
@property(copy) BRSSyncSettings *fakeSettings;
@property BOOL refuses; // applySettings: fails
@property NSUInteger syncNowCount;
@end

@implementation BRSFakeSync

- (BRSSyncStatus)status {
	return _fakeStatus;
}
- (NSError *)lastError {
	return _fakeError;
}
- (NSDate *)lastSync {
	return _fakeLastSync;
}
- (BRSSyncSettings *)settings {
	return [_fakeSettings copy] ?: [[BRSSyncSettings alloc] init];
}
- (void)start {
}
- (void)stop {
}
- (void)syncNow {
	_syncNowCount++;
}

- (void)setFakeStatus:(BRSSyncStatus)status {
	_fakeStatus = status;
	[NSNotificationCenter.defaultCenter postNotificationName:BRSSyncStatusDidChangeNotification object:self];
}

- (BOOL)applySettings:(BRSSyncSettings *)settings error:(NSError **)error {
	if (_refuses) {
		if (error)
			*error = [NSError errorWithDomain:@"test" code:1 userInfo:@{NSLocalizedDescriptionKey : @"refused"}];
		return NO;
	}
	self.fakeSettings = settings;
	_fakeError		  = nil;
	self.fakeStatus	  = settings.kind == BRSStorageKindNone ? BRSSyncStatusOff : BRSSyncStatusRunning;
	return YES;
}

@end

// secrets in memory (the Keychain's stand-in)
@interface BRSSettingsSecrets : NSObject <BRSSecretStore>
@end

@implementation BRSSettingsSecrets {
	NSMutableDictionary<NSString *, NSString *> *_items;
}
- (NSString *)secretForAccount:(NSString *)account {
	return _items[account];
}
- (BOOL)setSecret:(NSString *)secret forAccount:(NSString *)account error:(NSError **)error {
	if (!_items)
		_items = [NSMutableDictionary dictionary];
	_items[account] = secret;
	return YES;
}
@end

@interface BRSSettingsTests : XCTestCase
@end

@implementation BRSSettingsTests {
	NSString *_dir;
	BRSLibrary *_lib;
	NSString *_suite;
	NSUserDefaults *_defaults;
	BRSFakeSync *_sync;
	UIWindow *_window;
}

- (void)setUp {
	_dir			   = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	NSMutableData *key = [NSMutableData dataWithLength:BRS_KEY_LEN];
	brs_key_generate(key.mutableBytes);
	NSError *error = nil;
	_lib		   = [BRSLibrary openAtPath:[_dir stringByAppendingPathComponent:@"lib.db"] key:key deviceName:@"test" error:&error];
	XCTAssertNotNil(_lib, @"%@", error);
	_suite	  = [@"BRSSettingsTests." stringByAppendingString:NSUUID.UUID.UUIDString];
	_defaults = [[NSUserDefaults alloc] initWithSuiteName:_suite];
	_sync	  = [[BRSFakeSync alloc] initWithLibrary:_lib defaults:_defaults secrets:[[BRSSettingsSecrets alloc] init]];
}

- (void)tearDown {
	_window.hidden = YES;
	_window		   = nil;
	[_defaults removePersistentDomainForName:_suite];
	[_lib close];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

- (void)spin {
	[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.5]];
}

- (UINavigationController *)show:(UIViewController *)vc {
	UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:vc];
	UIWindowScene *scene		= (UIWindowScene *)UIApplication.sharedApplication.connectedScenes.anyObject;
	_window						= [[UIWindow alloc] initWithWindowScene:scene];
	_window.rootViewController	= nav;
	[_window makeKeyAndVisible];
	[self spin];
	return nav;
}

static BRSSyncSettings *webdav(void) {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindWebDAV;
	s.webdavURL		   = @"https://dav.example.com/beresta";
	s.webdavUser	   = @"me";
	s.webdavPassword   = @"secret";
	return s;
}

// a view of a class among the subviews
static __kindof UIView *findView(UIView *v, Class cls) {
	if ([v isKindOfClass:cls])
		return v;
	for (UIView *s in v.subviews) {
		UIView *found = findView(s, cls);
		if (found)
			return found;
	}
	return nil;
}


/* ==== the words of the state (§2.7) ==== */

- (void)testStatusWords {
	UIColor *tint = nil;
	XCTAssertEqualObjects(BRSSyncStatusText(nil), T(@"Sync Off"));
	XCTAssertEqualObjects(BRSSyncStatusSymbol(nil, &tint), @"icloud.slash");

	_sync.fakeSettings = webdav();
	_sync.fakeStatus   = BRSSyncStatusRunning;
	XCTAssertEqualObjects(BRSSyncStatusText(_sync), T(@"Syncing…"));
	XCTAssertEqualObjects(BRSSyncStatusDetail(_sync, NO), ([NSString stringWithFormat:T(@"Syncing with %@…"), webdav().summary]));
	XCTAssertEqualObjects(BRSSyncStatusDetail(_sync, YES), ([NSString stringWithFormat:T(@"Checking %@…"), webdav().summary]));

	_sync.fakeLastSync = [NSDate date];
	_sync.fakeStatus   = BRSSyncStatusIdle;
	XCTAssertEqualObjects(BRSSyncStatusText(_sync), ([NSString stringWithFormat:T(@"Synced %@"), T(@"just now")]));
	XCTAssertEqualObjects(BRSSyncStatusSymbol(_sync, &tint), @"checkmark.icloud");

	// each error its words; a network that comes and goes is no alarm
	NSDictionary<NSNumber *, NSString *> *words = @{
		@(BRS_ERR_NET) : T(@"Offline"),
		@(BRS_ERR_AUTH) : T(@"Credentials Refused"),
		@(BRS_ERR_CRYPTO) : T(@"Another Library's Storage"),
		@(BRS_ERR_VERSION) : T(@"Update Beresta"),
		@(BRS_ERR_IO) : T(@"Sync Failed"),
	};
	_sync.fakeStatus = BRSSyncStatusFailed;
	for (NSNumber *rc in words) {
		_sync.fakeError = [NSError errorWithDomain:@"BRSErrorDomain" code:rc.integerValue userInfo:@{NSLocalizedDescriptionKey : @"why"}];
		XCTAssertEqualObjects(BRSSyncStatusText(_sync), words[rc]);
		BRSSyncStatusSymbol(_sync, &tint);
		XCTAssertEqualObjects(tint, rc.intValue == BRS_ERR_NET ? UIColor.secondaryLabelColor : UIColor.systemOrangeColor);
	}
	// offline: the last sync too
	_sync.fakeError = [NSError errorWithDomain:@"BRSErrorDomain" code:BRS_ERR_NET userInfo:@{NSLocalizedDescriptionKey : @"No network."}];
	XCTAssertEqualObjects(BRSSyncStatusDetail(_sync, NO),
			([NSString stringWithFormat:@"No network. %@", [NSString stringWithFormat:T(@"Last synced %@."), T(@"just now")]]));
}

- (void)testStatusItem {
	__block int opened		= 0;
	BRSSyncStatusItem *item = [[BRSSyncStatusItem alloc] initWithSync:nil
															   action:^{
																 opened++;
															   }];
	XCTAssertEqualObjects(item.button.accessibilityIdentifier, @"syncStatus");
	XCTAssertEqualObjects(item.button.accessibilityLabel, T(@"Sync Off"));
	XCTAssertEqualObjects(item.button.configuration.title, T(@"Sync Off"));

	// it follows the controller's notifications
	item.sync		   = _sync;
	_sync.fakeSettings = webdav();
	_sync.fakeStatus   = BRSSyncStatusRunning;
	XCTAssertEqualObjects(item.button.accessibilityLabel, T(@"Syncing…"));
	XCTAssertEqualObjects(item.button.accessibilityValue, webdav().summary);
	_sync.fakeError	 = [NSError errorWithDomain:@"BRSErrorDomain" code:BRS_ERR_AUTH userInfo:@{NSLocalizedDescriptionKey : @"Refused."}];
	_sync.fakeStatus = BRSSyncStatusFailed;
	XCTAssertEqualObjects(item.button.accessibilityLabel, T(@"Credentials Refused"));
	XCTAssertEqualObjects(item.button.accessibilityValue, @"Refused.");

	[item.button sendActionsForControlEvents:UIControlEventPrimaryActionTriggered];
	XCTAssertEqual(opened, 1);
}


/* ==== Settings ==== */

- (void)testSettingsCheckAndSave {
	BRSSettingsViewController *vc = [[BRSSettingsViewController alloc] initWithLibrary:_lib sync:_sync];
	[self show:vc];
	XCTAssertEqualObjects(vc.statusText,
			BRSDeviceText(T(@"Sync is off: the notes are on this iPhone only."), T(@"Sync is off: the notes are on this iPad only.")));
	XCTAssertFalse([vc rowWithID:BRSSettingsSyncNowRow].enabled);
	XCTAssertFalse([vc rowWithID:BRSSettingsTurnOffRow].enabled);
	XCTAssertEqual(vc.formSettings.kind, BRSStorageKindNone);

	// a field missing: said in the status row, nothing applied
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindS3;
	s.s3Bucket		   = @"notes";
	vc.formSettings	   = s;
	[vc checkAndSave];
	XCTAssertEqualObjects(vc.problem, T(@"Enter the access key and the secret key."));
	XCTAssertEqualObjects(vc.statusText, vc.problem);
	XCTAssertEqual(_sync.settings.kind, BRSStorageKindNone);

	// a change of the form clears it
	[vc rowWithID:@"storage.s3AccessKey"].text = @"AK";
	[vc rowWithID:@"storage.s3AccessKey"].changed([vc rowWithID:@"storage.s3AccessKey"]);
	XCTAssertNil(vc.problem);

	// whole: applied, checked, then synced
	vc.formSettings = webdav();
	[vc checkAndSave];
	XCTAssertNil(vc.problem);
	XCTAssertEqual(_sync.settings.kind, BRSStorageKindWebDAV);
	XCTAssertEqualObjects(vc.statusText, ([NSString stringWithFormat:T(@"Checking %@…"), webdav().summary]));
	XCTAssertTrue([vc rowWithID:BRSSettingsTurnOffRow].enabled);
	_sync.fakeLastSync = [NSDate date];
	_sync.fakeStatus   = BRSSyncStatusIdle;
	XCTAssertEqualObjects(vc.statusText, ([NSString stringWithFormat:T(@"%@. Synced %@."), webdav().summary, T(@"just now")]));
	XCTAssertTrue([vc rowWithID:BRSSettingsSyncNowRow].enabled);
	[vc rowWithID:BRSSettingsSyncNowRow].action([vc rowWithID:BRSSettingsSyncNowRow]);
	XCTAssertEqual(_sync.syncNowCount, 1u);

	// a round that fails: its message where the state was
	_sync.fakeError	 = [NSError errorWithDomain:@"BRSErrorDomain" code:BRS_ERR_AUTH userInfo:@{NSLocalizedDescriptionKey : @"Refused."}];
	_sync.fakeStatus = BRSSyncStatusFailed;
	XCTAssertEqualObjects(vc.statusText, @"Refused.");

	// settings that cannot be saved: their error
	_sync.refuses	= YES;
	vc.formSettings = webdav();
	[vc checkAndSave];
	XCTAssertEqualObjects(vc.problem, @"refused");
	_sync.refuses = NO;

	[vc turnOff];
	XCTAssertEqual(_sync.settings.kind, BRSStorageKindNone);
	XCTAssertEqual(_sync.status, BRSSyncStatusOff);
	XCTAssertEqual(vc.formSettings.kind, BRSStorageKindNone);
	XCTAssertFalse([vc rowWithID:BRSSettingsTurnOffRow].enabled);
}

- (void)testPagesOfTheKey {
	BRSSettingsViewController *vc = [[BRSSettingsViewController alloc] initWithLibrary:_lib sync:_sync];
	vc.asksForOwner				  = NO;
	UINavigationController *nav	  = [self show:vc];

	[vc openPage:BRSSettingsPageRecoveryKey];
	[self spin];
	XCTAssertEqual(nav.viewControllers.count, 2u);
	BRSRecoveryKeyView *key = findView(nav.topViewController.view, BRSRecoveryKeyView.class);
	XCTAssertNotNil(key);
	XCTAssertEqualObjects([BRSPairing keyFromText:key.recoveryKey storageURI:NULL error:NULL], _lib.key);
	[nav popViewControllerAnimated:NO];

	// the pairing code: the key and the storage, never its password; its QR code says the same
	_sync.fakeSettings = webdav();
	[vc openPage:BRSSettingsPagePairing];
	[self spin];
	BRSPairingCodeView *code = findView(nav.topViewController.view, BRSPairingCodeView.class);
	XCTAssertNotNil(code);
	XCTAssertFalse([code.pairingText containsString:@"secret"]);
	XCTAssertEqualObjects([BRSPairing textOfQRCodeInImage:code.codeView.image], code.pairingText);
	NSString *uri = nil;
	XCTAssertEqualObjects([BRSPairing keyFromText:code.pairingText storageURI:&uri error:NULL], _lib.key);
	XCTAssertEqualObjects(uri, @"webdavs://dav.example.com/beresta");
	XCTAssertEqualObjects(code.codeView.accessibilityIdentifier, @"pairingCode");
}

- (void)testPairingPageOfEachKind {
	// the note under the code: what the new device still needs
	NSDictionary<NSNumber *, NSString *> *notes = @{
		@(BRSStorageKindNone) : T(@"Sync is off, so the code carries only the key. Set up the same storage on both devices to sync them."),
		@(BRSStorageKindS3) : T(@"The S3 access keys are not in the code: type them on the new device."),
		@(BRSStorageKindWebDAV) : T(@"The WebDAV user and password are not in the code: type them on the new device."),
	};
	for (NSNumber *kind in notes) {
		BRSSyncSettings *s = kind.integerValue == BRSStorageKindWebDAV ? webdav() : [[BRSSyncSettings alloc] init];
		if (kind.integerValue == BRSStorageKindS3) {
			s.kind	   = BRSStorageKindS3;
			s.s3Bucket = @"notes";
		}
		BRSFormViewController *page = BRSPairingPage(_lib.key, s);
		[page loadViewIfNeeded];
		BOOL found = NO;
		for (BRSFormSection *section in page.sections)
			for (BRSFormRow *row in section.rows)
				found = found || [row.text isEqualToString:notes[kind]];
		XCTAssertTrue(found, @"%@", kind);
	}
}

- (void)testRecoveryKeyFile {
	NSString *recovery = [BRSPairing recoveryKeyForKey:_lib.key];
	NSString *text	   = BRSRecoveryKeyFileText(recovery);
	XCTAssertTrue([text containsString:recovery]);
	// the file's text gives the key back, as pasted on another device
	XCTAssertEqualObjects([BRSPairing keyFromText:recovery storageURI:NULL error:NULL], _lib.key);
}

@end
