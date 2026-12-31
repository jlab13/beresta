// the system's ways in, on an iPhone and an iPad: the keys of a hardware keyboard (the menu bar's),
// the focus between the columns, a note in a window of its own (iPad), the quick actions of the
// app's icon

#import "BRSUITestCase.h"

@interface BRSSystemUITests : BRSUITestCase
@end

@implementation BRSSystemUITests

- (BOOL)pad {
	return UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad;
}

- (void)setUp {
	[super setUp];
	// the three columns at once on an iPad
	XCUIDevice.sharedDevice.orientation = self.pad ? UIDeviceOrientationLandscapeLeft : UIDeviceOrientationPortrait;
}

- (void)tearDown {
	XCUIDevice.sharedDevice.orientation = UIDeviceOrientationPortrait;
	[super tearDown];
}

- (void)launchEnglish {
	[self launchSeeded:YES arguments:@[ @"-AppleLanguages", @"(en)", @"-AppleLocale", @"en" ]];
	[self waitFor:@"notelist"];
}

- (void)wait:(NSString *)predicate for:(id)object {
	XCTestExpectation *e = [self expectationForPredicate:[NSPredicate predicateWithFormat:predicate]
									 evaluatedWithObject:object
												 handler:nil];
	[self waitForExpectations:@[ e ] timeout:5];
}

- (XCUIElement *)row:(NSString *)title {
	return [self.app.cells matchingPredicate:[NSPredicate predicateWithFormat:@"label BEGINSWITH %@", title]].firstMatch;
}

- (void)key:(NSString *)key modifiers:(XCUIKeyModifierFlags)modifiers {
	[self.app typeKey:key modifierFlags:modifiers];
}


/* ==== keys ==== */

// ⌘N makes a note and puts the caret in it, ⇧⌘N asks for a folder, ⇧⌘F goes to the search
- (void)testNewNoteFolderAndSearchKeys {
	[self launchEnglish];
	[self waitFor:@"5 Notes"];
	[self key:@"n" modifiers:XCUIKeyModifierCommand];
	XCUIElement *editor = [self waitFor:@"editor"];
	[self wait:@"hasKeyboardFocus == YES" for:editor];
	if (self.pad) // the list beside the note
		[self waitFor:@"6 Notes"];
	[self shot:@"new-note"];

	[self key:@"n" modifiers:XCUIKeyModifierCommand | XCUIKeyModifierShift];
	XCUIElement *alert = self.app.alerts.firstMatch;
	XCTAssertTrue([alert waitForExistenceWithTimeout:5]);
	XCTAssertEqualObjects(alert.label, @"New Folder");
	[alert.buttons[@"Cancel"] tap];
	[alert waitForNonExistenceWithTimeout:5];

	// out of the note to the list's search (iPhone: back to the list), whose count has the new note
	[self key:@"f" modifiers:XCUIKeyModifierCommand | XCUIKeyModifierShift];
	[self wait:@"hasKeyboardFocus == YES" for:[self waitFor:@"search"]];
	[self waitFor:@"6 Notes"];
	[self shot:@"search"];
}

// ⌘F: in the text the note's find; out of it (the list) the search, as in Notes
- (void)testFindKeys {
	[self launchEnglish];
	[[self row:@"Ідеї"] tap];
	XCUIElement *editor = [self waitFor:@"editor"];
	[[editor coordinateWithNormalizedOffset:CGVectorMake(0.5, 0.9)] tap];
	[self wait:@"hasKeyboardFocus == YES" for:editor];
	[self key:@"f" modifiers:XCUIKeyModifierCommand];
	// the find navigator's own field (UIFindInteraction), not the list's search
	XCUIElement *search = [self element:@"search"];
	[NSThread sleepForTimeInterval:1];
	XCTAssertTrue(editor.exists);
	XCTAssertFalse(search.exists && [[search valueForKey:@"hasKeyboardFocus"] boolValue]);
	[self shot:@"find-in-note"];
}

// ⌘3 goes into the note, ⌘2 and ⌘Return leave it for the list, ⌘1 for the folders (iPad). The rows
// the focus goes to, and Return on one, are BRSWindowTests': XCUIAutomation takes its keyboard away
// after every key, iPadOS the focus with it, and the arrows and Return find none
// (Return is typed as "\n": XCUIAutomation drops XCUIKeyboardKeyReturn, "\r", without a text field)
- (void)testColumnKeys {
	if (!self.pad)
		return;
	[self launchEnglish];
	XCUIElement *editor = [self waitFor:@"editor"];
	[self wait:@"value BEGINSWITH 'Без назви'" for:editor];
	// the first key only connects the keyboard
	[self key:@"2" modifiers:XCUIKeyModifierCommand];
	for (NSString *leave in @[ @"\n", @"2", @"1" ]) {
		[self key:@"3" modifiers:XCUIKeyModifierCommand];
		[self wait:@"hasKeyboardFocus == YES" for:editor];
		[self key:leave modifiers:XCUIKeyModifierCommand];
		[self wait:@"hasKeyboardFocus == NO" for:editor];
		XCTAssertTrue([[editor valueForKey:@"value"] hasPrefix:@"Без назви"], @"⌘%@ typed into the note", leave);
	}
	[self shot:@"folders"];
}


/* ==== windows ==== */

// Open in New Window (the row's menu): the note alone in a window of its own, beside the main
// one (iPad); ⌘W closes it
- (void)testNoteWindow {
	if (!self.pad)
		return;
	[self launchEnglish];
	[[self row:@"Ідеї"] pressForDuration:1];
	[[self waitFor:@"Open in New Window"] tap];
	// the system shows the new window in front: the note's text the whole width of the screen
	XCUIElementQuery *editors = [self.app.textViews matchingIdentifier:@"editor"];
	[self wait:@"count == 2" for:editors];
	XCUIElement *window = [editors matchingPredicate:[NSPredicate predicateWithFormat:@"value BEGINSWITH '# Ідеї'"]].firstMatch;
	XCTAssertTrue(window.exists);
	XCTAssertEqualWithAccuracy(window.frame.size.width, self.app.windows.firstMatch.frame.size.width, 1);
	XCTAssertFalse([self element:@"Open in New Window"].exists);
	[self shot:@"note-window"];

	// the system's Close (⌘W): back to the main window. After the other tests the first ⌘W into the
	// window just opened is lost (in the simulator; the cause is not known, the second one closes it)
	[self key:@"w" modifiers:XCUIKeyModifierCommand];
	XCTNSPredicateExpectation *closed = [[XCTNSPredicateExpectation alloc] initWithPredicate:[NSPredicate predicateWithFormat:@"count == 1"]
																					  object:editors];
	if ([XCTWaiter waitForExpectations:@[ closed ] timeout:4] != XCTWaiterResultCompleted)
		[self key:@"w" modifiers:XCUIKeyModifierCommand];
	[self wait:@"count == 1" for:editors];
	XCTAssertTrue([self element:@"notelist"].exists);
}


/* ==== the icon's quick actions ==== */

// the app's icon on the Home Screen, held: its quick actions (titles in the system's language)
- (XCUIApplication *)quickActionsOfTheIcon {
	[XCUIDevice.sharedDevice pressButton:XCUIDeviceButtonHome];
	XCUIApplication *springboard = [[XCUIApplication alloc] initWithBundleIdentifier:@"com.apple.springboard"];
	XCUIElementQuery *icons		 = [springboard.icons matchingIdentifier:@"Beresta"];
	XCTAssertTrue([icons.firstMatch waitForExistenceWithTimeout:5]);
	// the Dock's or a page's, whichever shows
	XCUIElement *icon = nil;
	for (int page = 0; page < 5 && !icon; page++) {
		for (XCUIElement *e in icons.allElementsBoundByIndex)
			if (!icon && e.isHittable)
				icon = e;
		if (!icon)
			[springboard swipeLeft];
	}
	XCTAssertNotNil(icon, @"the icon on none of the pages");
	[icon pressForDuration:1.5];
	return springboard;
}

- (XCUIElement *)quickAction:(NSArray<NSString *> *)titles in:(XCUIApplication *)springboard {
	XCUIElement *action = [springboard.buttons matchingPredicate:[NSPredicate predicateWithFormat:@"label IN %@", titles]].firstMatch;
	XCTAssertTrue([action waitForExistenceWithTimeout:5], @"no quick action %@", titles);
	return action;
}

// Search: the app comes back with the caret in the list's search; the note edited last is one of
// the actions and opens (New Note goes the same way; the Home Screen's menu costs XCUIAutomation
// a minute a step, so two of them)
- (void)testQuickActions {
	[self launchEnglish];
	[self waitFor:@"5 Notes"];
	[[self quickAction:@[ @"Search", @"Пошук" ] in:[self quickActionsOfTheIcon]] tap];
	XCTAssertTrue([self.app waitForState:XCUIApplicationStateRunningForeground timeout:5]);
	[self wait:@"hasKeyboardFocus == YES" for:[self waitFor:@"search"]];
	[self shot:@"quick-search"];

	// "Карпати", edited now, is the last (the rows at the top: the search's keyboard covers the
	// lower half of the list)
	[[self row:@"Карпати"] tap];
	XCUIElement *editor = [self waitFor:@"editor"];
	[[editor coordinateWithNormalizedOffset:CGVectorMake(0.5, 0.9)] tap];
	[editor typeText:@"!"];
	if (self.pad) // the note away from the editor, to see the action bring it back
		[[self row:@"Без назви"] tap];
	[[self quickAction:@[ @"Карпати" ] in:[self quickActionsOfTheIcon]] tap];
	XCTAssertTrue([self.app waitForState:XCUIApplicationStateRunningForeground timeout:5]);
	[self wait:@"value BEGINSWITH '# Карпати'" for:[self waitFor:@"editor"]];
}

@end
