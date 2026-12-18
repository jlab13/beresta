// the window's three columns over a library of the test's own

#import <XCTest/XCTest.h>

#import "Core/BRSLibrary.h"
#import "Editor/BRSEditorViewController.h"
#import "NoteList/BRSNoteListViewController.h"
#import "Sidebar/BRSSidebarViewController.h"
#import "Window/BRSSplitViewController.h"

@interface BRSWindowTests : XCTestCase
@end

@implementation BRSWindowTests {
	NSString *_dir;
	BRSLibrary *_library;
	NSUserDefaults *_defaults;
	NSString *_suite;
}

- (void)setUp {
	_dir			   = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	NSMutableData *key = [NSMutableData dataWithLength:BRS_KEY_LEN];
	brs_key_generate(key.mutableBytes);
	NSError *error = nil;
	_library	   = [BRSLibrary openAtPath:[_dir stringByAppendingPathComponent:@"library.db"] key:key deviceName:@"test" error:&error];
	XCTAssertNotNil(_library, @"%@", error);
	_suite	  = [@"BRSWindowTests." stringByAppendingString:NSUUID.UUID.UUIDString];
	_defaults = [[NSUserDefaults alloc] initWithSuiteName:_suite];
}

- (void)tearDown {
	[_library close];
	[_defaults removePersistentDomainForName:_suite];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

- (void)testColumnsShowTheLibrary {
	NSString *folder = [_library createFolderNamed:@"Робота" error:NULL];
	NSString *noteID = [_library createNoteInFolder:folder text:@"# План\nтекст #робота" error:NULL];
	XCTAssertNotNil(noteID);

	BRSSplitViewController *split = [[BRSSplitViewController alloc] initWithLibrary:_library defaults:_defaults];
	// a window of the host app's scene (a window without a scene is deprecated)
	UIWindowScene *scene	  = (UIWindowScene *)UIApplication.sharedApplication.connectedScenes.anyObject;
	UIWindow *window		  = [[UIWindow alloc] initWithWindowScene:scene];
	window.rootViewController = split;
	[window makeKeyAndVisible];
	[split.view layoutIfNeeded];

	// All Notes, Notes, Робота; #робота; Recently Deleted
	BRSSidebarViewController *sidebar = split.sidebar;
	[sidebar loadViewIfNeeded];
	XCTAssertEqual(sidebar.sources.count, 5u);
	XCTAssertEqualObjects([sidebar titleOfSource:[BRSSource folder:folder]], @"Робота");
	XCTAssertEqual([sidebar countOfSource:BRSSource.all], 1u);
	XCTAssertEqualObjects([sidebar titleOfSource:[BRSSource tag:@"робота"]], @"#робота");

	BRSNoteListViewController *list = split.noteList;
	[list loadViewIfNeeded];
	XCTAssertEqual(list.numberOfNotes, 1u);
	XCTAssertEqualObjects([list noteAtIndex:0].title, @"План");

	// a note picked in the list opens in the editor
	[list selectNoteID:noteID];
	XCTAssertEqualObjects(split.editor.noteID, noteID);
	[split.editor loadViewIfNeeded];
	XCTAssertTrue([split.editor.textView.text hasPrefix:@"# План"]);

	// a new note goes where the source puts it and is selected
	[sidebar selectSource:[BRSSource folder:folder]];
	list.source		 = [BRSSource folder:folder];
	NSString *second = [list createNote];
	XCTAssertNotNil(second);
	XCTAssertEqualObjects(list.selectedNoteID, second);
	XCTAssertEqualObjects([_library noteWithID:second].folderID, folder);
	XCTAssertEqual(list.numberOfNotes, 2u);
}

@end
