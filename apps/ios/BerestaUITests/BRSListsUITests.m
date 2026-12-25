// the sidebar, the list and the window as a person uses them, on an iPhone (one stack) and on an
// iPad (the columns side by side, in landscape), in English, over the sample notes

#import "BRSUITestCase.h"

@interface BRSListsUITests : BRSUITestCase
@end

@implementation BRSListsUITests

- (BOOL)pad {
	return UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad;
}

- (void)setUp {
	[super setUp];
	// the three columns at once on an iPad; an iPhone stays in portrait
	XCUIDevice.sharedDevice.orientation = self.pad ? UIDeviceOrientationLandscapeLeft : UIDeviceOrientationPortrait;
	[self launchSeeded:YES arguments:@[ @"-AppleLanguages", @"(en)", @"-AppleLocale", @"en" ]];
	[self waitFor:@"notelist"];
}

- (void)tearDown {
	XCUIDevice.sharedDevice.orientation = UIDeviceOrientationPortrait;
	[super tearDown];
}

// a row of the list or of the sidebar by its title
- (XCUIElement *)row:(NSString *)title {
	return [self.app.cells matchingPredicate:[NSPredicate predicateWithFormat:@"label == %@", title]].firstMatch;
}

- (XCUIElement *)button:(NSString *)label {
	XCUIElement *b = [self.app.buttons matchingPredicate:[NSPredicate predicateWithFormat:@"label == %@", label]].firstMatch;
	XCTAssertTrue([b waitForExistenceWithTimeout:5], @"no button %@", label);
	return b;
}

- (XCUIElement *)waitForRow:(NSString *)title {
	XCUIElement *row = [self row:title];
	XCTAssertTrue([row waitForExistenceWithTimeout:5], @"no row %@", title);
	return row;
}

// a swipe action: a long swipe may do the first one by itself (a full swipe), else its button
- (void)swipe:(XCUIElement *)row right:(BOOL)right action:(NSString *)action {
	if (right)
		[row swipeRight];
	else
		[row swipeLeft];
	XCUIElement *button = [self.app.buttons matchingPredicate:[NSPredicate predicateWithFormat:@"label == %@", action]].firstMatch;
	if ([button waitForExistenceWithTimeout:2])
		[button tap];
}

- (void)waitForNoRow:(NSString *)title {
	NSPredicate *gone = [NSPredicate predicateWithFormat:@"exists == NO"];
	[self waitForExpectations:@[ [self expectationForPredicate:gone evaluatedWithObject:[self row:title] handler:nil] ] timeout:5];
}

// the folders: the sidebar on an iPad, the first screen of the stack on an iPhone
- (void)showFolders {
	XCUIElement *all = [self element:@"source.all"];
	for (int i = 0; i < 3 && !(all.exists && all.hittable); i++) {
		XCUIElement *back = self.app.navigationBars.buttons[@"BackButton"];
		if (!back.exists)
			break;
		[back tap];
		(void)[all waitForExistenceWithTimeout:2];
	}
	XCTAssertTrue(all.exists && all.hittable, @"no folders");
}

- (void)openSource:(NSString *)name {
	[self showFolders];
	[[self waitFor:name] tap];
	[self waitFor:@"notelist"];
}

// the editor shows the note: beside the list on an iPad, instead of it on an iPhone
- (void)waitForEditor {
	XCUIElement *editor = [self waitFor:@"editor"];
	XCTAssertTrue(editor.hittable);
}


- (void)testFoldersListAndNote {
	[self openSource:@"Робота"];
	[self waitForRow:@"План на тиждень"];
	XCTAssertFalse([self row:@"Покупки"].exists);
	XCTAssertTrue(self.app.navigationBars[@"Робота"].exists);
	[[self row:@"План на тиждень"] tap];
	[self waitForEditor];
	XCTAssertTrue([[[self element:@"editor"] value] containsString:@"План на тиждень"]);

	// back to the folders and into a tag
	[self openSource:@"source.tag.дім"];
	[self waitForRow:@"Покупки"];
	XCTAssertFalse([self row:@"План на тиждень"].exists);
}

- (void)testNewFolder {
	[self showFolders];
	[[self waitFor:@"newFolder"] tap];
	XCUIElement *name = [self waitFor:@"folderName"];
	XCTAssertEqualObjects(name.value, @"New Folder");
	// the name is selected: typing replaces it
	[name typeText:@"Books"];
	[self.app.alerts.buttons[@"Save"] tap];
	XCUIElement *books = [self waitFor:@"Books"];
	XCTAssertTrue(books.exists);
	if (self.pad) {
		// beside the list it is selected and listed: empty
		XCTAssertTrue([self.app.navigationBars[@"Books"] waitForExistenceWithTimeout:5]);
		XCTAssertTrue([self waitFor:@"No Notes"].exists);
	} else
		// on an iPhone it shows up among the folders, as in Notes
		XCTAssertTrue([self element:@"source.all"].hittable);

	// a taken name: an error, then the name again
	[[self waitFor:@"newFolder"] tap];
	[[self waitFor:@"folderName"] typeText:@"books"];
	[self.app.alerts.buttons[@"Save"] tap];
	XCTAssertTrue([self waitFor:@"A folder with this name already exists."].exists);
	[self.app.alerts.buttons[@"OK"] tap];
	XCTAssertTrue([self waitFor:@"folderName"].exists);
	[self.app.alerts.buttons[@"Cancel"] tap];
}

- (void)testRenameAndDeleteFolder {
	[self showFolders];
	[[self waitForRow:@"Подорожі"] swipeLeft];
	[[self waitFor:@"Rename"] tap];
	XCUIElement *name = [self waitFor:@"folderName"];
	[name typeText:@"Мандри"];
	[self.app.alerts.buttons[@"Save"] tap];
	[self waitForRow:@"Мандри"];

	// Delete asks first
	[[self row:@"Мандри"] swipeLeft];
	[[self waitFor:@"Delete"] tap];
	XCUIElement *alert = self.app.alerts.firstMatch;
	XCTAssertTrue([alert waitForExistenceWithTimeout:5]);
	XCTAssertTrue([alert.label containsString:@"Мандри"]);
	[alert.buttons[@"Delete"] tap];
	[self waitForNoRow:@"Мандри"];
}

- (void)testSwipeToPinDeleteAndRecover {
	[self openSource:@"source.all"];
	XCUIElement *ideas = [self waitForRow:@"Ідеї"];
	XCTAssertFalse([ideas.value hasPrefix:@"Pinned"]);
	[self swipe:ideas right:YES action:@"Pin"];
	NSPredicate *pinned = [NSPredicate predicateWithFormat:@"value BEGINSWITH 'Pinned'"];
	[self waitForExpectations:@[ [self expectationForPredicate:pinned evaluatedWithObject:[self row:@"Ідеї"] handler:nil] ] timeout:5];

	// Delete: to Recently Deleted, no question asked
	[self swipe:[self row:@"Покупки"] right:NO action:@"Delete"];
	[self waitForNoRow:@"Покупки"];

	[self openSource:@"source.trash"];
	XCUIElement *groceries = [self waitForRow:@"Покупки"];
	XCTAssertTrue([groceries.value containsString:@"days left"]);
	[self swipe:groceries right:YES action:@"Recover"];
	[self waitForNoRow:@"Покупки"];
	[self openSource:@"source.all"];
	[self waitForRow:@"Покупки"];
}

// ⌘Z in the list brings the note back, ⇧⌘Z deletes it again (a shake and the gestures with three
// fingers go the same way, but XCUIAutomation has neither)
- (void)testUndoOfADeletion {
	[self openSource:@"source.all"];
	[self swipe:[self waitForRow:@"Покупки"] right:NO action:@"Delete"];
	[self waitForNoRow:@"Покупки"];
	// the simulator loses the first key: it only connects the hardware keyboard
	[self.app typeKey:@"j" modifierFlags:0];
	[self.app typeKey:@"z" modifierFlags:XCUIKeyModifierCommand];
	[self waitForRow:@"Покупки"];
	[self.app typeKey:@"z" modifierFlags:XCUIKeyModifierCommand | XCUIKeyModifierShift];
	[self waitForNoRow:@"Покупки"];
}

- (void)testMoveFromTheContextMenu {
	[self openSource:@"source.all"];
	[[self waitForRow:@"Ідеї"] pressForDuration:1.0];
	// the menu's items, not the sidebar's rows of the same names
	[[self button:@"Move To"] tap];
	[[self button:@"Дім"] tap];
	[self openSource:@"Дім"];
	[self waitForRow:@"Ідеї"];
}

- (void)testSearch {
	[self openSource:@"source.all"];
	// the field itself, not the keyboard's Search key
	XCUIElement *search = self.app.searchFields.firstMatch;
	XCTAssertTrue([search waitForExistenceWithTimeout:5]);
	[search tap];
	[search typeText:@"молоко"];
	[self waitForRow:@"Покупки"];
	[self waitForNoRow:@"Ідеї"];
	[search typeText:@"щось таке"];
	XCTAssertTrue([self waitFor:@"No Results"].exists);
	// Cancel (or the field cleared where there is none): the whole list again
	XCUIElement *cancel = self.app.buttons[@"Cancel"];
	if (cancel.exists)
		[cancel tap];
	else
		[search.buttons.firstMatch tap];
	[self waitForRow:@"Ідеї"];
}

- (void)testSelectSeveralAndDelete {
	[self openSource:@"source.all"];
	[[self waitFor:@"listMenu"] tap];
	[[self button:@"Select Notes"] tap];
	XCUIElement *delete = [self waitFor:@"deleteNotes"];
	XCTAssertFalse(delete.enabled);
	[[self row:@"Ідеї"] tap];
	[[self row:@"Покупки"] tap];
	XCTAssertTrue(delete.enabled);
	[delete tap];
	[self waitForNoRow:@"Ідеї"];
	[self waitForNoRow:@"Покупки"];
	XCTAssertTrue([self waitForRow:@"План на тиждень"].exists);
	XCTAssertFalse([self element:@"deleteNotes"].exists); // out of edit mode
}

// rotated, the open note stays open (iPad: the columns; iPhone: the stack)
- (void)testTheNoteStaysOpenAcrossRotation {
	[self openSource:@"Робота"];
	[[self waitForRow:@"План на тиждень"] tap];
	[self waitForEditor];
	XCUIDevice.sharedDevice.orientation = self.pad ? UIDeviceOrientationPortrait : UIDeviceOrientationLandscapeLeft;
	[self waitForEditor];
	XCTAssertTrue([[[self element:@"editor"] value] containsString:@"План на тиждень"]);
}

@end
