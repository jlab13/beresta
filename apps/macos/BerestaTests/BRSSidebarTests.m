#import <XCTest/XCTest.h>

#import "Core/BRSLibrary.h"
#import "NoteList/BRSNoteListViewController.h"
#import "Sidebar/BRSSidebarViewController.h"

// the context menu's actions
@interface BRSSidebarViewController (Tests)
- (IBAction)renameFolder:(id)sender;
@end

@interface BRSSidebarTests : XCTestCase <BRSSidebarDelegate>
@end

@implementation BRSSidebarTests {
	NSString *_dir;
	BRSLibrary *_lib;
	NSString *_suite;
	NSUserDefaults *_defaults;
	NSMutableArray<BRSSource *> *_told; // what the sidebar told its delegate
}

- (void)setUp {
	_dir = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	NSError *error = nil;
	_lib		   = [BRSLibrary openAtPath:[_dir stringByAppendingPathComponent:@"lib.db"]
										key:[NSData dataWithBytes:key length:sizeof key]
								 deviceName:@"test"
									  error:&error];
	XCTAssertNotNil(_lib, @"%@", error);
	_suite	  = [@"BRSSidebarTests." stringByAppendingString:NSUUID.UUID.UUIDString];
	_defaults = [[NSUserDefaults alloc] initWithSuiteName:_suite];
	_told	  = [NSMutableArray array];
}

- (void)tearDown {
	[_defaults removePersistentDomainForName:_suite];
	[_lib close];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

- (void)sidebar:(BRSSidebarViewController *)sidebar didSelectSource:(BRSSource *)source {
	[_told addObject:source];
}

- (BRSSidebarViewController *)makeSidebar {
	BRSSidebarViewController *s = [[BRSSidebarViewController alloc] initWithLibrary:_lib defaults:_defaults];
	s.delegate					= self;
	[s view];
	return s;
}

// the library's change notification and the reloads after it
- (void)spin {
	[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
}

- (NSString *)note:(NSString *)text in:(nullable NSString *)folder {
	NSError *error	 = nil;
	NSString *noteID = [_lib createNoteInFolder:folder text:text error:&error];
	XCTAssertNotNil(noteID, @"%@", error);
	return noteID;
}


- (void)testRowsAndCounts {
	NSString *work = [_lib createFolderNamed:@"Робота" error:NULL];
	[self note:@"one" in:nil];
	[self note:@"two" in:nil];
	[self note:@"plan #дім" in:work];
	BRSSidebarViewController *s = [self makeSidebar];
	NSArray *expected			= @[ [BRSSource all], [BRSSource folder:@""], [BRSSource folder:work], [BRSSource tag:@"дім"] ];
	XCTAssertEqualObjects(s.sources, expected); // no Recently Deleted while it is empty
	XCTAssertEqual([s countOfSource:[BRSSource all]], 3u);
	XCTAssertEqual([s countOfSource:[BRSSource folder:@""]], 2u);
	XCTAssertEqual([s countOfSource:[BRSSource folder:work]], 1u);
	XCTAssertEqualObjects([s titleOfSource:[BRSSource folder:work]], @"Робота");
	XCTAssertEqualObjects([s titleOfSource:[BRSSource tag:@"дім"]], @"#дім");
	XCTAssertEqualObjects([s titleOfSource:[BRSSource folder:@""]], NSLocalizedStringFromTable(@"Notes", @"Sidebar", nil));
	// two section headers and the rows
	XCTAssertEqual(s.outlineView.numberOfRows, 6);
	XCTAssertEqualObjects(s.selectedSource, [BRSSource all]);
	XCTAssertEqual(s.outlineView.selectedRow, 1);

	// a note goes to the trash: Recently Deleted shows, the counts follow
	NSString *one = [self note:@"three" in:nil];
	[_lib trashNote:one error:NULL];
	[self spin];
	XCTAssertTrue([s.sources containsObject:[BRSSource trash]]);
	XCTAssertEqual([s countOfSource:[BRSSource trash]], 1u);
	XCTAssertEqual([s countOfSource:[BRSSource all]], 3u);
	XCTAssertEqual(_told.count, 0u);
}

- (void)testSelectionTellsTheDelegateAndIsRestored {
	NSString *work				= [_lib createFolderNamed:@"Робота" error:NULL];
	BRSSidebarViewController *s = [self makeSidebar];
	NSOutlineView *outline		= s.outlineView;
	// the user clicks the folder
	NSInteger row = -1;
	for (NSInteger r = 0; r < outline.numberOfRows; r++)
		if ([[outline viewAtColumn:0 row:r makeIfNecessary:YES] isKindOfClass:NSTableCellView.class] &&
				[((NSTableCellView *)[outline viewAtColumn:0 row:r makeIfNecessary:YES]).textField.stringValue isEqualToString:@"Робота"])
			row = r;
	XCTAssertGreaterThan(row, 0);
	[outline selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)row] byExtendingSelection:NO];
	XCTAssertEqualObjects(_told, @[ [BRSSource folder:work] ]);
	XCTAssertEqualObjects(s.selectedSource, [BRSSource folder:work]);

	// a section header cannot be selected
	XCTAssertFalse([outline.delegate outlineView:outline shouldSelectItem:[outline itemAtRow:0]]);

	// the next launch starts there
	BRSSidebarViewController *again = [[BRSSidebarViewController alloc] initWithLibrary:_lib defaults:_defaults];
	XCTAssertEqualObjects(again.selectedSource, [BRSSource folder:work]);

	// selectSource: is quiet
	[s selectSource:[BRSSource all]];
	XCTAssertEqual(_told.count, 1u);
	XCTAssertEqual(outline.selectedRow, 1);
}

- (void)testRestoreFallsBackWhenTheSourceIsGone {
	NSString *work				= [_lib createFolderNamed:@"Робота" error:NULL];
	BRSSidebarViewController *s = [self makeSidebar];
	[s selectSource:[BRSSource folder:work]];
	XCTAssertTrue([_lib deleteFolder:work error:NULL]);
	XCTAssertEqualObjects([[BRSSidebarViewController alloc] initWithLibrary:_lib defaults:_defaults].selectedSource, [BRSSource all]);

	// an empty Recently Deleted is not restored either
	[s selectSource:[BRSSource trash]];
	XCTAssertEqualObjects([[BRSSidebarViewController alloc] initWithLibrary:_lib defaults:_defaults].selectedSource, [BRSSource all]);
}

// ⌫ on a folder asks to delete it (a sheet on the window); on All Notes it does nothing
- (void)testDeleteKeyAsksToDeleteTheFolder {
	NSString *work				= [_lib createFolderNamed:@"Робота" error:NULL];
	BRSSidebarViewController *s = [self makeSidebar];
	NSWindow *w					= [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 300, 400)
															  styleMask:NSWindowStyleMaskTitled
																backing:NSBackingStoreBuffered
																  defer:NO];
	w.releasedWhenClosed		= NO;
	w.contentView				= s.view;
	NSEvent *del				= [NSEvent keyEventWithType:NSEventTypeKeyDown
												   location:NSZeroPoint
											  modifierFlags:0
												  timestamp:0
											   windowNumber:w.windowNumber
													context:nil
												 characters:@"\x7f"
								charactersIgnoringModifiers:@"\x7f"
												  isARepeat:NO
													keyCode:51];
	[s selectSource:[BRSSource all]];
	[s.outlineView keyDown:del];
	XCTAssertNil(w.attachedSheet);
	[s selectSource:[BRSSource folder:work]];
	[s.outlineView keyDown:del];
	XCTAssertNotNil(w.attachedSheet);
	[w endSheet:w.attachedSheet returnCode:NSAlertSecondButtonReturn];
	[self spin];
	XCTAssertTrue([s.sources containsObject:[BRSSource folder:work]]);
	w.contentView = nil;
	[w close];
}

- (void)testDeletedFolderFallsBackToAllNotes {
	NSString *work				= [_lib createFolderNamed:@"Робота" error:NULL];
	NSString *note				= [self note:@"in work" in:work];
	BRSSidebarViewController *s = [self makeSidebar];
	[s selectSource:[BRSSource folder:work]];
	// deleted elsewhere (another device): the change event does it
	XCTAssertTrue([_lib deleteFolder:work error:NULL]);
	[self spin];
	XCTAssertEqualObjects(s.selectedSource, [BRSSource all]);
	XCTAssertEqualObjects(_told, @[ [BRSSource all] ]);
	XCTAssertFalse([s.sources containsObject:[BRSSource folder:work]]);
	// its notes went to Recently Deleted
	XCTAssertTrue([_lib noteWithID:note].trashed);
	XCTAssertEqual([s countOfSource:[BRSSource trash]], 1u);
	XCTAssertEqual(s.outlineView.selectedRow, 1);
}

- (void)testTagThatLeavesItsLastNoteFallsBack {
	NSString *note				= [self note:@"plan #дім" in:nil];
	BRSSidebarViewController *s = [self makeSidebar];
	[s selectSource:[BRSSource tag:@"дім"]];
	XCTAssertTrue([_lib trashNote:note error:NULL]);
	[self spin];
	XCTAssertFalse([s.sources containsObject:[BRSSource tag:@"дім"]]);
	XCTAssertEqualObjects(s.selectedSource, [BRSSource all]);
	XCTAssertEqualObjects(_told, @[ [BRSSource all] ]);
}

- (void)testEmptyTrashStaysWhileSelected {
	NSString *note = [self note:@"gone soon" in:nil];
	[_lib trashNote:note error:NULL];
	BRSSidebarViewController *s = [self makeSidebar];
	[s selectSource:[BRSSource trash]];
	XCTAssertTrue([_lib purgeNote:note error:NULL]);
	[self spin];
	XCTAssertEqualObjects(s.selectedSource, [BRSSource trash]);
	XCTAssertEqual([s countOfSource:[BRSSource trash]], 0u);
	XCTAssertEqual(_told.count, 0u);
	// once left, it goes
	[s selectSource:[BRSSource all]];
	XCTAssertFalse([s.sources containsObject:[BRSSource trash]]);
}

- (void)testNewFolderHasAUniqueNameAndIsSelected {
	BRSSidebarViewController *s = [self makeSidebar];
	NSString *base				= NSLocalizedStringFromTable(@"New Folder", @"Sidebar", nil);
	NSError *error				= nil;
	NSString *a					= [s createFolderWithError:&error];
	XCTAssertNotNil(a, @"%@", error);
	NSString *b = [s createFolderWithError:&error];
	XCTAssertNotNil(b, @"%@", error);
	XCTAssertEqualObjects([s titleOfSource:[BRSSource folder:a]], base);
	XCTAssertEqualObjects([s titleOfSource:[BRSSource folder:b]], ([NSString stringWithFormat:@"%@ 2", base]));
	XCTAssertEqualObjects(s.selectedSource, [BRSSource folder:b]);
	XCTAssertEqualObjects(_told, (@[ [BRSSource folder:a], [BRSSource folder:b] ]));
	XCTAssertEqual(s.outlineView.selectedRow, 4); // header, All Notes, Notes, the two new ones
}

- (void)testRenameConflict {
	NSString *work				= [_lib createFolderNamed:@"Робота" error:NULL];
	NSString *home				= [_lib createFolderNamed:@"Дім" error:NULL];
	BRSSidebarViewController *s = [self makeSidebar];
	NSError *error				= nil;
	XCTAssertFalse([s renameFolder:home to:@"робота" error:&error]);
	XCTAssertEqual(error.code, BRS_ERR_CONFLICT);
	XCTAssertEqualObjects([s titleOfSource:[BRSSource folder:home]], @"Дім");
	XCTAssertTrue([s renameFolder:work to:@"Справи" error:&error], @"%@", error);
	XCTAssertEqualObjects([s titleOfSource:[BRSSource folder:work]], @"Справи");
	// a menu item for the default folder is disabled: it cannot be renamed or deleted
	[s selectSource:[BRSSource folder:@""]];
	NSMenuItem *rename = [[NSMenuItem alloc] initWithTitle:@"" action:@selector(renameFolder:) keyEquivalent:@""];
	XCTAssertFalse([(id<NSMenuItemValidation>)s validateMenuItem:rename]);
	[s selectSource:[BRSSource folder:work]];
	XCTAssertTrue([(id<NSMenuItemValidation>)s validateMenuItem:rename]);
}

- (void)testMoveFolder {
	NSString *a					= [_lib createFolderNamed:@"A" error:NULL];
	NSString *b					= [_lib createFolderNamed:@"B" error:NULL];
	NSString *c					= [_lib createFolderNamed:@"C" error:NULL];
	BRSSidebarViewController *s = [self makeSidebar];
	XCTAssertTrue([s moveFolder:c before:a error:NULL]);
	NSArray *expected = @[ [BRSSource all], [BRSSource folder:@""], [BRSSource folder:c], [BRSSource folder:a], [BRSSource folder:b] ];
	XCTAssertEqualObjects(s.sources, expected);
	XCTAssertTrue([s moveFolder:c before:nil error:NULL]);
	expected = @[ [BRSSource all], [BRSSource folder:@""], [BRSSource folder:a], [BRSSource folder:b], [BRSSource folder:c] ];
	XCTAssertEqualObjects(s.sources, expected);
}

- (void)testDropNotes {
	NSString *work				= [_lib createFolderNamed:@"Робота" error:NULL];
	NSString *note				= [self note:@"move me" in:nil];
	BRSSidebarViewController *s = [self makeSidebar];
	XCTAssertTrue([s dropNotes:@[ note ] onSource:[BRSSource folder:work]]);
	XCTAssertEqualObjects([_lib noteWithID:note].folderID, work);
	XCTAssertEqual([s countOfSource:[BRSSource folder:work]], 1u);

	XCTAssertTrue([s dropNotes:@[ note ] onSource:[BRSSource trash]]);
	XCTAssertTrue([_lib noteWithID:note].trashed);
	XCTAssertEqual([s countOfSource:[BRSSource trash]], 1u);

	// out of the trash onto a folder: recovered there
	XCTAssertTrue([s dropNotes:@[ note ] onSource:[BRSSource folder:@""]]);
	BRSNote *n = [_lib noteWithID:note];
	XCTAssertFalse(n.trashed);
	XCTAssertEqualObjects(n.folderID, @"");
	XCTAssertFalse([s dropNotes:@[ note ] onSource:[BRSSource all]]);
}

@end
