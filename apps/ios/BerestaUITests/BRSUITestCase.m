#import "BRSUITestCase.h"

@implementation BRSUITestCase

- (void)setUp {
	self.continueAfterFailure = NO;
	_app					  = [[XCUIApplication alloc] init];
}

- (void)launch {
	[self launchSeeded:NO arguments:@[]];
}

- (void)launchSeeded:(BOOL)seeded arguments:(NSArray<NSString *> *)arguments {
	// "~" is the app's home: its own container, where the test cannot look
	NSString *dir	  = [@"~/tmp/uitest-" stringByAppendingString:NSUUID.UUID.UUIDString];
	NSMutableArray *a = [@[
		@"-BRSLibraryPath", [dir stringByAppendingPathComponent:@"library.db"], @"-BRSKeyFile", [dir stringByAppendingPathComponent:@"key"]
	] mutableCopy];
	if (seeded)
		[a addObjectsFromArray:@[ @"-BRSSeed", @"YES" ]];
	// a new library starts on All Notes sorted by date edited, whatever an earlier run left in the
	// app's defaults (the argument domain hides them)
	[a addObjectsFromArray:@[ @"-BRSSidebarSource", @"{kind = 0; value = \"\";}", @"-BRSNoteListOrder", @"0" ]];
	// no rows dragged (iPad): their lift under a row's menu keeps XCUIAutomation waiting a minute
	[a addObjectsFromArray:@[ @"-BRSNoteDrag", @"NO" ]];
	// the recovery key and the pairing code of a test library: no passcode asked for
	[a addObjectsFromArray:@[ @"-BRSDeviceAuth", @"NO" ]];
	[a addObjectsFromArray:arguments];
	_app.launchArguments = a;
	[_app launch];
}

- (XCUIElement *)element:(NSString *)name {
	NSPredicate *p = [NSPredicate predicateWithFormat:@"identifier == %@ OR label == %@", name, name];
	return [[_app descendantsMatchingType:XCUIElementTypeAny] matchingPredicate:p].firstMatch;
}

- (void)tapIn:(XCUIElement *)e {
	// a text view takes a tap at its middle, not at XCUIAutomation's point for it (it gets no focus)
	[[e coordinateWithNormalizedOffset:CGVectorMake(0.5, 0.5)] tap];
}

- (XCUIElement *)waitFor:(NSString *)name {
	XCUIElement *e = [self element:name];
	XCTAssertTrue([e waitForExistenceWithTimeout:5], @"no element %@", name);
	return e;
}

- (void)shot:(NSString *)name {
	XCTAttachment *a = [XCTAttachment attachmentWithScreenshot:XCUIScreen.mainScreen.screenshot];
	a.name			 = name;
	a.lifetime		 = XCTAttachmentLifetimeKeepAlways;
	[self addAttachment:a];
}

@end
