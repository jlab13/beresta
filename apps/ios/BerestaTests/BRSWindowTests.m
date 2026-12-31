// the window's three columns over a library of the test's own

#import <XCTest/XCTest.h>

#import "App/BRSActions.h"
#import "Core/BRSLibrary.h"
#import "Editor/BRSEditorViewController.h"
#import "NoteList/BRSNoteListViewController.h"
#import "Sidebar/BRSSidebarViewController.h"
#import "Window/BRSNoteWindowController.h"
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

	// All Notes, Notes, Робота; #робота (Recently Deleted only with notes in it)
	BRSSidebarViewController *sidebar = split.sidebar;
	[sidebar loadViewIfNeeded];
	XCTAssertEqual(sidebar.sources.count, 4u);
	XCTAssertEqualObjects([sidebar titleOfSource:[BRSSource folder:folder]], @"Робота");
	XCTAssertEqual([sidebar countOfSource:BRSSource.all], 1u);
	XCTAssertEqualObjects([sidebar titleOfSource:[BRSSource tag:@"робота"]], @"#робота");

	BRSNoteListViewController *list = split.noteList;
	[list loadViewIfNeeded];
	XCTAssertEqual(list.numberOfNotes, 1u);
	XCTAssertEqualObjects([list noteAtIndex:0].title, @"План");

	// a note picked in the list opens in the editor
	[list selectNoteID:noteID open:YES];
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
	[window resignKeyWindow];
	window.hidden = YES;
}

- (UIWindow *)windowWith:(UIViewController *)root {
	// a window of the host app's scene (a window without a scene is deprecated)
	UIWindowScene *scene	  = (UIWindowScene *)UIApplication.sharedApplication.connectedScenes.anyObject;
	UIWindow *window		  = [[UIWindow alloc] initWithWindowScene:scene];
	window.rootViewController = root;
	[window makeKeyAndVisible];
	[root.view layoutIfNeeded];
	return window;
}

// New Folder, the sort and the note actions reach their part wherever the focus is (docs/ui.md §7.1)
- (void)testTheWindowForwardsActions {
	NSString *noteID			  = [_library createNoteInFolder:nil text:@"one" error:NULL];
	BRSSplitViewController *split = [[BRSSplitViewController alloc] initWithLibrary:_library defaults:_defaults];
	UIWindow *window			  = [self windowWith:split];
	XCTAssertEqual([split targetForAction:@selector(newFolder:) withSender:nil], split.sidebar);
	for (NSString *action in @[ @"sortByTitle:", @"sortByUpdated:", @"importMarkdown:" ])
		XCTAssertEqual([split targetForAction:NSSelectorFromString(action) withSender:nil], split.noteList, @"%@", action);
	XCTAssertEqual([split targetForAction:@selector(newNote:) withSender:nil], split);
	XCTAssertEqual([split targetForAction:@selector(focusSearch:) withSender:nil], split);
	// the note actions only with a note to act on
	[split.noteList selectNoteID:noteID open:NO];
	for (NSString *action in @[ @"togglePinned:", @"trashNote:", @"exportMarkdown:" ])
		XCTAssertEqual([split targetForAction:NSSelectorFromString(action) withSender:nil], split.noteList, @"%@", action);
	XCTAssertNil([split targetForAction:@selector(restoreNote:) withSender:nil]);
	[split.noteList selectNoteID:nil open:NO];
	XCTAssertNil([split targetForAction:@selector(togglePinned:) withSender:nil]);
	window.hidden = YES;
}

// ⌘1, ⌘2 and ⌘3 (iPad): the keyboard's focus goes to the selected row of the column, from any other
- (void)testFocusMovesBetweenColumns {
	[_library createNoteInFolder:nil text:@"A" error:NULL];
	NSString *b					  = [_library createNoteInFolder:nil text:@"B" error:NULL];
	BRSSplitViewController *split = [[BRSSplitViewController alloc] initWithLibrary:_library defaults:_defaults];
	UIWindow *window			  = [self windowWith:split];
	NSRunLoop *loop				  = NSRunLoop.mainRunLoop;
	// the focus comes with the simulator's keyboard, a while after the launch
	NSDate *until = [NSDate dateWithTimeIntervalSinceNow:split.traitCollection.userInterfaceIdiom == UIUserInterfaceIdiomPad ? 5 : 0];
	while (![UIFocusSystem focusSystemForEnvironment:window] && until.timeIntervalSinceNow > 0)
		[loop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
	if (![UIFocusSystem focusSystemForEnvironment:window]) {
		window.hidden = YES;
		XCTSkip(@"no keyboard focus here: an iPhone, or no hardware keyboard");
	}
	[split.noteList selectNoteID:b open:NO];
	id<BRSActions> actions = (id<BRSActions>)split;
	UIView *list = split.noteList.collectionView, *folders = split.sidebar.collectionView, *text = split.editor.textView;
	for (NSString *step in @[ @"list", @"folders", @"list", @"note", @"list", @"note", @"folders", @"note" ]) {
		UIView *column = [step isEqualToString:@"list"] ? list : [step isEqualToString:@"folders"] ? folders : text;
		if (column == list)
			[actions focusNoteList:nil];
		else if (column == folders)
			[actions focusFolders:nil];
		else
			[actions focusNote:nil];
		[loop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.7]];
		UIView *item = (UIView *)[UIFocusSystem focusSystemForEnvironment:window].focusedItem;
		XCTAssertNotNil(column.window, @"%@", step);
		// the sidebar over the list (an upright iPad): UIKit picks its row, but defers the focus to the
		// next key, and there are no keys here
		if (column == folders && split.displayMode != UISplitViewControllerDisplayModeTwoBesideSecondary &&
				split.displayMode != UISplitViewControllerDisplayModeTwoDisplaceSecondary) {
			XCTAssertTrue(split.sidebar.isFirstResponder);
			continue;
		}
		XCTAssertTrue([item isDescendantOfView:column], @"%@: %@", step, item);
		if (column != text)
			XCTAssertTrue([item isKindOfClass:UICollectionViewCell.class] && ((UICollectionViewCell *)item).selected, @"%@: %@", step,
					item);
		if (column == list) // Return on the row goes into the note
			XCTAssertTrue([split.noteList canPerformAction:NSSelectorFromString(@"enterNote:") withSender:nil]);
	}
	window.hidden = YES;
}

// the source picked again (its row tapped once more) keeps the note in the editor
- (void)testTheSameSourceKeepsTheNote {
	NSString *a = [_library createNoteInFolder:nil text:@"A" error:NULL];
	[_library createNoteInFolder:nil text:@"B" error:NULL];
	BRSSplitViewController *split = [[BRSSplitViewController alloc] initWithLibrary:_library defaults:_defaults];
	UIWindow *window			  = [self windowWith:split];
	[split.noteList selectNoteID:a open:NO];
	[split.sidebar.delegate sidebar:split.sidebar didSelectSource:BRSSource.all];
	XCTAssertEqualObjects(split.noteList.selectedNoteID, a);
	XCTAssertEqualObjects(split.editor.noteID, a);
	// a search ends all the same
	split.noteList.searchQuery = @"B";
	[split.sidebar.delegate sidebar:split.sidebar didSelectSource:BRSSource.all];
	XCTAssertNil(split.noteList.searchQuery);
	window.hidden = YES;
}

// New Note opens the note in the editor; a note deleted from under the editor leaves it
- (void)testNewNoteOpensAndDeletedNoteCloses {
	BRSSplitViewController *split = [[BRSSplitViewController alloc] initWithLibrary:_library defaults:_defaults];
	UIWindow *window			  = [self windowWith:split];
	[(id<BRSActions>)split newNote:nil];
	NSString *noteID = split.noteList.selectedNoteID;
	XCTAssertNotNil(noteID);
	XCTAssertEqualObjects(split.editor.noteID, noteID);
	XCTAssertEqual(split.noteList.numberOfNotes, 1u);
	XCTAssertTrue([_library trashNote:noteID error:NULL]);
	[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
	XCTAssertNil(split.noteList.selectedNoteID);
	XCTAssertNil(split.editor.noteID);
	// Recently Deleted shows up in the sidebar
	XCTAssertEqual([split.sidebar countOfSource:BRSSource.trash], 1u);
	window.hidden = YES;
}

// who takes an action sent from the first responder
static UIResponder *targetOf(UIResponder *_Nullable from, SEL action) { return [from targetForAction:action withSender:nil]; }

// the window's undo brings a deleted note back, out of the text only
- (void)testUndoOfADeletion {
	NSString *work = [_library createFolderNamed:@"work" error:NULL];
	NSString *a = [_library createNoteInFolder:work text:@"a" error:NULL], *b = [_library createNoteInFolder:work text:@"b" error:NULL];
	BRSSplitViewController *split	= [[BRSSplitViewController alloc] initWithLibrary:_library defaults:_defaults];
	UIWindow *window				= [self windowWith:split];
	BRSNoteListViewController *list = split.noteList;
	NSRunLoop *loop					= NSRunLoop.mainRunLoop;
	XCTAssertFalse(split.undoManager.canUndo);
	XCTAssertEqual(list.undoManager, split.undoManager);
	XCTAssertNil(targetOf(split, @selector(undo:)));

	// Delete Note in the editor's menu
	[list selectNoteID:b open:YES];
	[loop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.5]];
	[split.editor focusText];
	[(id<BRSActions>)split.editor trashNote:nil];
	[loop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1]];
	XCTAssertTrue([_library noteWithID:b].trashed);
	XCTAssertFalse(split.editor.textView.isFirstResponder);
	if (list.view.window)
		XCTAssertTrue(list.isFirstResponder); // a shake goes there
	XCTAssertTrue(split.undoManager.canUndo);
	XCTAssertEqual(targetOf(list, @selector(undo:)), split);
	UICommand *command = [UICommand commandWithTitle:@"?" image:nil action:@selector(undo:) propertyList:nil];
	[split validateCommand:command];
	NSString *name = NSLocalizedStringFromTable(@"Delete Note", @"Core", nil);
	XCTAssertEqualObjects(command.title, ([NSString stringWithFormat:NSLocalizedStringFromTable(@"Undo %@", @"Core", nil), name]));

	// from another folder: side by side the note's own folder shows it, on iPhone nothing moves
	[split showSource:[BRSSource folder:@""] note:nil open:NO];
	[(id<BRSActions>)split undo:nil];
	[loop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
	XCTAssertFalse([_library noteWithID:b].trashed);
	XCTAssertEqualObjects(list.source.value, list.keepsSelection ? work : @"");
	if (list.keepsSelection)
		XCTAssertEqualObjects(split.editor.noteID, b);
	XCTAssertFalse(split.undoManager.canUndo);
	XCTAssertTrue(split.undoManager.canRedo);

	// several are one step
	NSError *error = nil;
	XCTAssertTrue(([list trashNotes:@[ a, b ] error:&error]), @"%@", error);
	XCTAssertFalse(split.undoManager.canRedo);
	XCTAssertEqualObjects(split.undoManager.undoActionName, NSLocalizedStringFromTable(@"Delete Notes", @"Core", nil));
	[split.undoManager undo];
	XCTAssertFalse([_library noteWithID:a].trashed || [_library noteWithID:b].trashed);
	[split.undoManager redo];
	XCTAssertTrue([_library noteWithID:a].trashed && [_library noteWithID:b].trashed);

	// recovered or purged otherwise: nothing to undo
	XCTAssertTrue([_library restoreNote:a error:NULL]);
	XCTAssertTrue([_library purgeNote:b error:NULL]);
	XCTAssertFalse(split.undoManager.canUndo);
	window.hidden = YES;
}

// a note's own window keeps the deleted note, read-only: its undo recovers it there
- (void)testUndoInANoteWindow {
	NSString *a					= [_library createNoteInFolder:nil text:@"a" error:NULL];
	BRSNoteWindowController *nw = [[BRSNoteWindowController alloc] initWithLibrary:_library noteID:a];
	UIWindow *window			= [self windowWith:nw];
	[(id<BRSActions>)nw.editor trashNote:nil];
	XCTAssertTrue(nw.isFirstResponder);
	XCTAssertFalse(nw.editor.textView.isEditable);
	XCTAssertEqual(targetOf(nw, @selector(undo:)), nw);
	[nw.undoManager undo];
	[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
	XCTAssertFalse([_library noteWithID:a].trashed);
	XCTAssertTrue(nw.editor.textView.isEditable);
	window.hidden = YES;
}

@end
