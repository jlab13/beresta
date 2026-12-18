// the app starts on a library of its own and makes a note

#import "BRSUITestCase.h"

@interface BRSLaunchUITests : BRSUITestCase
@end

@implementation BRSLaunchUITests

- (void)testNewNote {
	[self launch];
	XCUIElement *list = [self waitFor:@"notelist"];
	XCTAssertEqual([list.cells count], 0u);
	[[self waitFor:@"newNote"] tap];
	// the new note opens in the editor: beside the list on iPad, instead of it on iPhone
	[self waitFor:@"editor"];
	XCUIElement *back = self.app.navigationBars.buttons[@"BackButton"];
	if (back.exists)
		[back tap];
	XCTAssertTrue([list.cells.firstMatch waitForExistenceWithTimeout:5]);
	XCTAssertEqual([list.cells count], 1u);
}

- (void)testSampleNotes {
	[self launchSeeded:YES arguments:@[]];
	XCUIElement *list = [self waitFor:@"notelist"];
	XCTAssertTrue([list.cells.firstMatch waitForExistenceWithTimeout:5]);
	XCTAssertGreaterThan([list.cells count], 3u);
}

@end
