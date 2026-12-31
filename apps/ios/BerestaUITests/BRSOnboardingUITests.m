// the first run (docs/ui.md §2.5), Settings (§2.6) and the sidebar's sync status (§2.7), with the
// test library's key in a file (never the Keychain) and no passcode asked for

#import "BRSUITestCase.h"

@interface BRSOnboardingUITests : BRSUITestCase
@end

@implementation BRSOnboardingUITests

- (BOOL)pad {
	return UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad;
}

- (void)setUp {
	[super setUp];
	XCUIDevice.sharedDevice.orientation = self.pad ? UIDeviceOrientationLandscapeLeft : UIDeviceOrientationPortrait;
}

// the welcome pages in place of the notes, as when there is no key yet
- (void)launchOnboarding {
	[self launchSeeded:NO arguments:@[ @"-AppleLanguages", @"(en)", @"-AppleLocale", @"en", @"-BRSOnboarding", @"YES" ]];
	[self waitFor:@"createLibrary"];
}

- (void)testCreateLibrary {
	[self launchOnboarding];
	XCTAssertTrue([self element:@"joinLibrary"].exists);
	[[self waitFor:@"createLibrary"] tap];

	// the key, and Continue only once it is saved
	XCUIElement *key = [self waitFor:@"recoveryKeyText"];
	XCTAssertGreaterThan([key.value length], 50u);
	XCTAssertTrue([self element:@"copyRecoveryKey"].exists);
	XCTAssertTrue([self element:@"saveRecoveryKey"].exists);
	XCUIElement *next = [self waitFor:@"continue"];
	XCTAssertFalse(next.enabled);
	[self shot:@"recovery key"];
	[[self waitFor:@"savedRecoveryKey"] tap];
	XCTAssertTrue(next.enabled);
	[next tap];

	// Not Now (the storage form as it comes), then the notes
	XCTAssertTrue([[self element:@"storage.kind"] waitForExistenceWithTimeout:5]);
	[self shot:@"storage"];
	[[self waitFor:@"startUsing"] tap];
	XCTAssertTrue([[self element:@"notelist"] waitForExistenceWithTimeout:10]);
	XCTAssertFalse([self element:@"startUsing"].exists);
}

// launches again on the library of the last launch, with the key file given
- (void)relaunchWithKeyFile:(NSString *)file arguments:(NSArray<NSString *> *)arguments {
	[self.app terminate];
	NSMutableArray *a = [self.app.launchArguments mutableCopy];
	NSUInteger at	  = [a indexOfObject:@"-BRSKeyFile"] + 1;
	a[at]			  = file;
	for (NSString *name in @[ @"-BRSSeed", @"-BRSOnboarding" ])
		if ((at = [a indexOfObject:name]) != NSNotFound)
			[a removeObjectsInRange:NSMakeRange(at, 2)];
	[a addObjectsFromArray:arguments];
	self.app.launchArguments = a;
	[self.app launch];
}

// a library is here already and its key is lost: a new key does not open it, is not kept, and the
// first run goes on; the library stays as it was
- (void)testForeignKeyIsNotKept {
	[self launchSeeded:YES arguments:@[ @"-AppleLanguages", @"(en)", @"-AppleLocale", @"en" ]];
	[self waitFor:@"notelist"];
	NSArray *args	  = self.app.launchArguments;
	NSString *own	  = args[[args indexOfObject:@"-BRSKeyFile"] + 1];
	NSString *foreign = [own stringByAppendingString:@"-foreign"];

	[self relaunchWithKeyFile:foreign arguments:@[ @"-BRSOnboarding", @"YES" ]];
	[[self waitFor:@"createLibrary"] tap];
	[[self waitFor:@"savedRecoveryKey"] tap];
	[[self waitFor:@"continue"] tap];
	XCTAssertTrue([[self element:@"storage.kind"] waitForExistenceWithTimeout:5]);
	[[self waitFor:@"startUsing"] tap];
	XCUIElement *alert = self.app.alerts.firstMatch;
	XCTAssertTrue([alert waitForExistenceWithTimeout:5]);
	NSString *text =
			[NSString stringWithFormat:@"This %@ already has a library, and this key does not open it. Join it with its own recovery key.",
					self.pad ? @"iPad" : @"iPhone"];
	XCTAssertTrue(alert.staticTexts[text].exists, @"%@", alert.debugDescription);
	[self shot:@"foreign key"];
	[alert.buttons.firstMatch tap];
	XCTAssertTrue([alert waitForNonExistenceWithTimeout:5]);
	XCTAssertTrue([self element:@"startUsing"].exists);

	// no key was kept in the file: the key that a test library gets at once does not open it either
	[self relaunchWithKeyFile:foreign arguments:@[]];
	XCTAssertTrue([[self element:@"Beresta cannot open the library."] waitForExistenceWithTimeout:5]);

	// its own key still does
	[self relaunchWithKeyFile:own arguments:@[]];
	XCTAssertTrue([[self element:@"notelist"] waitForExistenceWithTimeout:10]);
}

- (void)testJoinWithRecoveryKey {
	[self launchOnboarding];
	[[self waitFor:@"joinLibrary"] tap];
	XCUIElement *join = [self waitFor:@"join"];
	XCTAssertFalse(join.enabled);

	// typed by hand: the line under it says the key is right, the storage form comes (none)
	XCUIElement *code = [self waitFor:@"joinCode"];
	[self tapIn:code];
	[code typeText:@"9Q5Z4-H54DQ-AV8ND-1EVS1-R3RRX-W5V2E-C3WCR-962EW-8PA1M-DEK8Q-JABJ8"];
	XCTAssertTrue([[self element:@"joinStatus"] waitForExistenceWithTimeout:5]);
	XCTAssertTrue(join.enabled);
	// below the keyboard: the list scrolled to it
	[self.app.collectionViews.firstMatch swipeUp];
	XCTAssertTrue([[self element:@"storage.kind"] waitForExistenceWithTimeout:5]);
	[self shot:@"join"];
	[join tap];
	XCTAssertTrue([[self element:@"notelist"] waitForExistenceWithTimeout:10]);
}

- (void)testJoinWithWrongCode {
	[self launchOnboarding];
	[[self waitFor:@"joinLibrary"] tap];
	XCUIElement *code = [self waitFor:@"joinCode"];
	[self tapIn:code];
	[code typeText:@"beresta:1:nonsense"];
	XCTAssertTrue([[self element:@"joinStatus"] waitForExistenceWithTimeout:5]);
	XCTAssertFalse([self element:@"storage.kind"].exists);
	XCTAssertFalse([self element:@"join"].enabled);
}

// the folders' list: the sidebar column on an iPad, the first page of the stack on an iPhone
- (void)showFolders {
	XCUIElement *settings = [self element:@"settings"];
	for (int i = 0; i < 3 && !(settings.exists && settings.hittable); i++) {
		XCUIElement *back = self.app.navigationBars.buttons[@"BackButton"];
		if (!back.exists)
			break;
		[back tap];
		(void)[settings waitForExistenceWithTimeout:2];
	}
}

- (void)testSettingsAndStatus {
	[self launchSeeded:YES arguments:@[ @"-AppleLanguages", @"(en)", @"-AppleLocale", @"en" ]];
	[self waitFor:@"notelist"];
	[self showFolders];

	// the state under the folders: off, a button to Settings
	XCUIElement *status = [self waitFor:@"syncStatus"];
	XCTAssertEqualObjects(status.label, @"Sync Off");
	[status tap];
	XCUIElement *detail = [self waitFor:@"syncStatusDetail"];
	XCTAssertTrue([detail.label containsString:@"Sync is off"], @"%@", detail.label);
	XCTAssertFalse([self element:@"syncNow"].enabled);
	XCTAssertTrue([self element:@"storage.kind"].exists);
	[self shot:@"settings"];
	[[self waitFor:@"settingsDone"] tap];
	XCTAssertTrue([detail waitForNonExistenceWithTimeout:5]);

	// the gear: Settings, then the code for another device
	[[self waitFor:@"settings"] tap];
	[[self waitFor:@"showPairing"] tap];
	XCUIElement *qr = [self waitFor:@"pairingCode"];
	XCTAssertTrue(qr.exists);
	XCTAssertTrue([[self waitFor:@"pairingText"].label hasPrefix:@"beresta:1:"]);
	[self shot:@"pairing"];
	[self.app.navigationBars.buttons[@"BackButton"] tap];
	[[self waitFor:@"showRecoveryKey"] tap];
	XCTAssertTrue([[self element:@"recoveryKeyText"] waitForExistenceWithTimeout:5]);
}

@end
