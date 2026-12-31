#import <XCTest/XCTest.h>

#import "App/BRSActions.h"
#import "Core/BRSLibrary.h"
#import "NoteList/BRSNoteListViewController.h"
#import "Sidebar/BRSSidebarViewController.h"
#import "Window/BRSMainWindowController.h"

@interface BRSNoteListViewController (Tests) <BRSActions, NSMenuItemValidation>
@end

@interface BRSNoteListTests : XCTestCase <BRSNoteListDelegate>
@end

@implementation BRSNoteListTests {
	NSString *_dir;
	BRSLibrary *_lib;
	NSString *_suite;
	NSUserDefaults *_defaults;
	NSMutableArray *_told; // the notes the list told its delegate of (NSNull: none)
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
	_suite	  = [@"BRSNoteListTests." stringByAppendingString:NSUUID.UUID.UUIDString];
	_defaults = [[NSUserDefaults alloc] initWithSuiteName:_suite];
	_told	  = [NSMutableArray array];
}

- (void)tearDown {
	[_defaults removePersistentDomainForName:_suite];
	[_lib close];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

- (void)noteList:(BRSNoteListViewController *)list didSelectNote:(NSString *)noteID {
	[_told addObject:noteID ?: NSNull.null];
}

- (BRSNoteListViewController *)makeList:(BRSSource *)source {
	BRSNoteListViewController *list = [[BRSNoteListViewController alloc] initWithLibrary:_lib defaults:_defaults];
	list.delegate					= self;
	[list view];
	list.source = source;
	return list;
}

- (void)spin {
	[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
}

- (NSString *)note:(NSString *)text in:(nullable NSString *)folder {
	NSError *error	 = nil;
	NSString *noteID = [_lib createNoteInFolder:folder text:text error:&error];
	XCTAssertNotNil(noteID, @"%@", error);
	return noteID;
}

// what typing does: the editor changes the text, the core the title, tags and snippet
- (void)setText:(NSString *)text ofNote:(NSString *)noteID {
	brs_editor_t *ed = NULL;
	XCTAssertEqual(brs_editor_open(_lib.handle, noteID.UTF8String, BRS_UNIT_UTF16, &ed), BRS_OK);
	NSData *utf8 = [text dataUsingEncoding:NSUTF8StringEncoding];
	XCTAssertEqual(brs_editor_replace(ed, 0, brs_editor_length(ed), utf8.bytes, utf8.length), BRS_OK);
	brs_editor_close(ed);
}

- (NSArray<NSString *> *)titlesOf:(BRSNoteListViewController *)list {
	NSMutableArray *out = [NSMutableArray array];
	for (NSInteger row = 0; row < (NSInteger)list.numberOfNotes; row++)
		[out addObject:[list noteAtRow:row].title];
	return out;
}


- (void)testRowsComeInPages {
	for (int i = 0; i < 250; i++)
		[self note:[NSString stringWithFormat:@"Note %03d", i] in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource folder:@""]];
	XCTAssertEqual(list.numberOfNotes, 250u);
	XCTAssertEqual(list.tableView.numberOfRows, 250);
	// the visible rows only: the first page
	XCTAssertEqual([[list valueForKey:@"pages"] count], 1u);
	XCTAssertEqualObjects([list noteAtRow:0].title, @"Note 249"); // the last edited first
	XCTAssertEqualObjects([list noteAtRow:249].title, @"Note 000");
	XCTAssertEqual([[list valueForKey:@"pages"] count], 2u);
	XCTAssertNil([list noteAtRow:250]);
	// the first note is selected
	XCTAssertEqualObjects(list.selectedNoteID, [list noteAtRow:0].noteID);
	XCTAssertEqualObjects(_told, @[ [list noteAtRow:0].noteID ]);
	XCTAssertEqual(list.tableView.selectedRow, 0);

	// a selection far down is found again after a change
	NSString *old = [list noteAtRow:200].noteID;
	[list selectNoteID:old];
	XCTAssertEqual(list.tableView.selectedRow, 200);
	[self note:@"newest" in:nil];
	[self spin];
	XCTAssertEqual(list.numberOfNotes, 251u);
	XCTAssertEqualObjects(list.selectedNoteID, old);
	XCTAssertEqual(list.tableView.selectedRow, 201);
}

// typing in the note at the top changes its row where it is: the cells are not made again
- (void)testTypingKeepsTheCells {
	[self note:@"A" in:nil];
	NSString *b						= [self note:@"B" in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource all]];
	NSTableView *table				= list.tableView;
	[table layoutSubtreeIfNeeded];
	NSTableCellView *top = [table viewAtColumn:0 row:0 makeIfNecessary:YES], *below = [table viewAtColumn:0 row:1 makeIfNecessary:YES];
	XCTAssertEqualObjects(top.textField.stringValue, @"B");
	[self setText:@"B edited" ofNote:b];
	[self spin];
	XCTAssertEqual([table viewAtColumn:0 row:0 makeIfNecessary:YES], top);
	XCTAssertEqual([table viewAtColumn:0 row:1 makeIfNecessary:YES], below);
	XCTAssertEqualObjects(top.textField.stringValue, @"B edited");
	XCTAssertEqualObjects(below.textField.stringValue, @"A");
	XCTAssertEqual(table.selectedRow, 0);
	// the order changes: each row shows its note
	NSString *a = [list noteAtRow:1].noteID;
	[self setText:@"A edited" ofNote:a];
	[self spin];
	XCTAssertEqualObjects(((NSTableCellView *)[table viewAtColumn:0 row:0 makeIfNecessary:YES]).textField.stringValue, @"A edited");
	XCTAssertEqualObjects(((NSTableCellView *)[table viewAtColumn:0 row:1 makeIfNecessary:YES]).textField.stringValue, @"B edited");
	XCTAssertEqual(table.selectedRow, 1);
}

- (void)testSelectionFollowsTheNoteWhenTheOrderChanges {
	NSString *a						= [self note:@"A" in:nil];
	NSString *b						= [self note:@"B" in:nil];
	NSString *c						= [self note:@"C" in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource all]];
	XCTAssertEqualObjects(([self titlesOf:list]), (@[ @"C", @"B", @"A" ]));
	[list selectNoteID:b];
	XCTAssertEqual(list.tableView.selectedRow, 1);

	// pinned first
	XCTAssertTrue([_lib pinNote:a pinned:YES error:NULL]);
	[self spin];
	XCTAssertEqualObjects(([self titlesOf:list]), (@[ @"A", @"C", @"B" ]));
	XCTAssertEqualObjects(list.selectedNoteID, b);
	XCTAssertEqual(list.tableView.selectedRow, 2);

	// an edit brings it up (after the pinned one)
	[self setText:@"B edited" ofNote:b];
	[self spin];
	XCTAssertEqualObjects(([self titlesOf:list]), (@[ @"A", @"B edited", @"C" ]));
	XCTAssertEqual(list.tableView.selectedRow, 1);
	XCTAssertEqualObjects(_told, (@[ c, b ]));
}

- (void)testTheNeighbourIsSelectedWhenTheNoteLeaves {
	NSString *work					= [_lib createFolderNamed:@"Робота" error:NULL];
	NSString *n1					= [self note:@"1" in:nil];
	NSString *n2					= [self note:@"2" in:nil];
	NSString *n3					= [self note:@"3" in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource folder:@""]];
	[list selectNoteID:n2];
	XCTAssertTrue([_lib trashNote:n2 error:NULL]);
	[self spin];
	XCTAssertEqualObjects(list.selectedNoteID, n1); // it took the row
	XCTAssertEqual(list.tableView.selectedRow, 1);

	// moved away, at the end: the one before
	XCTAssertTrue([_lib moveNote:n1 toFolder:work error:NULL]);
	[self spin];
	XCTAssertEqualObjects(list.selectedNoteID, n3);

	// the last one gone: nothing
	XCTAssertTrue([_lib trashNote:n3 error:NULL]);
	[self spin];
	XCTAssertNil(list.selectedNoteID);
	XCTAssertEqual(list.tableView.selectedRow, -1);
	XCTAssertEqualObjects(_told, (@[ n3, n2, n1, n3, NSNull.null ]));

	// Recently Deleted: purged, the next
	list.source = [BRSSource trash];
	XCTAssertEqual(list.numberOfNotes, 2u);
	XCTAssertEqualObjects(list.selectedNoteID, n3);
	XCTAssertTrue([_lib purgeNote:n3 error:NULL]);
	[self spin];
	XCTAssertEqualObjects(list.selectedNoteID, n2);
}

- (void)testATypedNoteThatStopsMatchingStaysSelected {
	NSString *note					= [self note:@"plan #дім" in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource tag:@"дім"]];
	XCTAssertEqualObjects(list.selectedNoteID, note);
	// the user deletes the tag in the editor: the note leaves the list but stays in the editor
	[self setText:@"plan" ofNote:note];
	[self spin];
	XCTAssertEqual(list.numberOfNotes, 0u);
	XCTAssertEqualObjects(list.selectedNoteID, note);
	XCTAssertEqualObjects(_told, @[ note ]);
}

- (void)testSearch {
	NSString *a						= [self note:@"Покупки\nхліб і молоко" in:nil];
	NSString *b						= [self note:@"Робота\nзвіт" in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource all]];
	XCTAssertEqualObjects(list.selectedNoteID, b);
	list.searchQuery = @"хлі";
	XCTAssertEqual(list.numberOfNotes, 1u);
	XCTAssertEqualObjects([list noteAtRow:0].noteID, a);
	NSString *mark = [NSString stringWithFormat:@"%C", (unichar)0x02];
	XCTAssertTrue([[list noteAtRow:0].snippet containsString:mark]);
	XCTAssertEqualObjects(list.selectedNoteID, a); // the best match
	// the sort is the search's own
	NSMenuItem *sort = [[NSMenuItem alloc] initWithTitle:@"" action:@selector(sortByTitle:) keyEquivalent:@""];
	XCTAssertFalse([list validateMenuItem:sort]);

	list.searchQuery = @"нічого такого";
	XCTAssertEqual(list.numberOfNotes, 0u);
	XCTAssertNil(list.selectedNoteID);

	list.searchQuery = @"";
	XCTAssertEqual(list.numberOfNotes, 2u);
	XCTAssertEqualObjects(list.selectedNoteID, b);
	XCTAssertEqualObjects(_told, (@[ b, a, NSNull.null, b ]));
}

- (void)testSortIsKept {
	[self note:@"Бджола" in:nil];
	[self note:@"Акація" in:nil];
	[self note:@"Ґанок" in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource all]];
	[list sortByTitle:nil];
	XCTAssertEqualObjects(([self titlesOf:list]), (@[ @"Акація", @"Бджола", @"Ґанок" ]));
	NSMenuItem *title  = [[NSMenuItem alloc] initWithTitle:@"" action:@selector(sortByTitle:) keyEquivalent:@""];
	NSMenuItem *edited = [[NSMenuItem alloc] initWithTitle:@"" action:@selector(sortByUpdated:) keyEquivalent:@""];
	XCTAssertTrue([list validateMenuItem:title]);
	XCTAssertTrue([list validateMenuItem:edited]);
	XCTAssertEqual(title.state, NSControlStateValueOn);
	XCTAssertEqual(edited.state, NSControlStateValueOff);

	BRSNoteListViewController *again = [self makeList:[BRSSource all]];
	XCTAssertEqual(again.order, BRSNoteOrderTitle);
	[again sortByCreated:nil];
	XCTAssertEqualObjects(([self titlesOf:again]), (@[ @"Ґанок", @"Акація", @"Бджола" ]));
}

- (void)testCreateNote {
	NSString *work					= [_lib createFolderNamed:@"Робота" error:NULL];
	BRSNoteListViewController *list = [self makeList:[BRSSource folder:work]];
	NSString *note					= [list createNote];
	XCTAssertNotNil(note);
	XCTAssertEqualObjects([_lib noteWithID:note].folderID, work);
	XCTAssertEqual(list.numberOfNotes, 1u);
	XCTAssertEqualObjects(list.selectedNoteID, note);
	XCTAssertEqual(list.tableView.selectedRow, 0);
	XCTAssertEqualObjects(_told.lastObject, note);

	// a tag's note carries the tag and shows in its list
	list.source		 = [BRSSource tag:@"дім"];
	NSString *tagged = [list createNote];
	XCTAssertEqualObjects([_lib noteWithID:tagged].tags, @[ @"дім" ]);
	XCTAssertEqualObjects([_lib noteWithID:tagged].folderID, @"");
	XCTAssertEqual(list.numberOfNotes, 1u);
	XCTAssertEqualObjects(list.selectedNoteID, tagged);
}

- (void)testActionsAndTheirValidation {
	NSString *note					= [self note:@"Нотатка" in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource all]];
	NSMenuItem *pin					= [[NSMenuItem alloc] initWithTitle:@"" action:@selector(togglePinned:) keyEquivalent:@""];
	NSMenuItem *restore				= [[NSMenuItem alloc] initWithTitle:@"" action:@selector(restoreNote:) keyEquivalent:@""];
	NSMenuItem *trash				= [[NSMenuItem alloc] initWithTitle:@"" action:@selector(trashNote:) keyEquivalent:@""];
	XCTAssertTrue([list validateMenuItem:pin]);
	XCTAssertEqualObjects(pin.title, NSLocalizedStringFromTable(@"Pin Note", @"NoteList", nil));
	XCTAssertFalse([list validateMenuItem:restore]);
	[list togglePinned:nil];
	XCTAssertTrue([_lib noteWithID:note].pinned);
	XCTAssertTrue([list validateMenuItem:pin]);
	XCTAssertEqualObjects(pin.title, NSLocalizedStringFromTable(@"Unpin Note", @"NoteList", nil));

	[list trashNote:nil];
	XCTAssertTrue([_lib noteWithID:note].trashed);
	[self spin];
	XCTAssertNil(list.selectedNoteID);
	XCTAssertFalse([list validateMenuItem:trash]);

	list.source = [BRSSource trash];
	XCTAssertEqualObjects(list.selectedNoteID, note);
	XCTAssertTrue([list validateMenuItem:restore]);
	XCTAssertFalse([list validateMenuItem:pin]);
	[list restoreNote:nil];
	XCTAssertFalse([_lib noteWithID:note].trashed);
}

- (void)testImportAndExport {
	NSString *work = [_lib createFolderNamed:@"Робота" error:NULL];
	NSURL *dir	   = [NSURL fileURLWithPath:_dir];
	NSURL *md	   = [dir URLByAppendingPathComponent:@"a.md"];
	NSURL *txt	   = [dir URLByAppendingPathComponent:@"b.txt"];
	XCTAssertTrue([@"# Заголовок\nтекст" writeToURL:md atomically:YES encoding:NSUTF8StringEncoding error:NULL]);
	XCTAssertTrue([@"Друга\r\nрядок" writeToURL:txt atomically:YES encoding:NSUTF8StringEncoding error:NULL]);

	BRSNoteListViewController *list = [self makeList:[BRSSource folder:work]];
	NSError *error					= nil;
	NSArray<NSString *> *notes		= [list importFilesAtURLs:@[ md, txt, [dir URLByAppendingPathComponent:@"missing.md"] ] error:&error];
	XCTAssertEqual(notes.count, 2u);
	XCTAssertNotNil(error); // the missing one
	XCTAssertEqualObjects([_lib noteWithID:notes[0]].title, @"Заголовок");
	XCTAssertEqualObjects([_lib noteWithID:notes[0]].folderID, work);
	XCTAssertEqualObjects([_lib textOfNote:notes[1] error:NULL], @"Друга\nрядок");
	XCTAssertEqual(list.numberOfNotes, 2u);
	XCTAssertEqualObjects(list.selectedNoteID, notes[1]);

	NSURL *out = [dir URLByAppendingPathComponent:@"out.md"];
	XCTAssertTrue([list exportNote:notes[0] toURL:out error:&error], @"%@", error);
	XCTAssertEqualObjects([NSString stringWithContentsOfURL:out encoding:NSUTF8StringEncoding error:NULL], @"# Заголовок\nтекст");
}

static NSData *pngOfSize(NSInteger width, NSInteger height) {
	NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
																	pixelsWide:width
																	pixelsHigh:height
																 bitsPerSample:8
															   samplesPerPixel:4
																	  hasAlpha:YES
																	  isPlanar:NO
																colorSpaceName:NSDeviceRGBColorSpace
																   bytesPerRow:0
																  bitsPerPixel:0];
	return [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

- (void)testThumbnail {
	// blobs are named by their content: the image and its thumbnail must differ
	NSData *png	   = pngOfSize(20, 10);
	NSData *thumb  = pngOfSize(8, 4);
	NSString *file = [_dir stringByAppendingPathComponent:@"red.png"];
	XCTAssertTrue([png writeToFile:file atomically:YES]);

	NSString *note	 = [self note:@"Фото\n" in:nil];
	brs_editor_t *ed = NULL;
	XCTAssertEqual(brs_editor_open(_lib.handle, note.UTF8String, BRS_UNIT_UTF16, &ed), BRS_OK);
	XCTAssertEqual(brs_editor_attach(ed, brs_editor_length(ed), file.fileSystemRepresentation, "red.png", "image/png", thumb.bytes,
						   thumb.length, 20, 10),
			BRS_OK);
	brs_editor_close(ed);

	BRSNoteListViewController *list = [self makeList:[BRSSource all]];
	XCTAssertNotNil([list noteAtRow:0].firstImageID);
	NSTableCellView *cell = [list.tableView viewAtColumn:0 row:0 makeIfNecessary:YES];
	NSImage *image		  = [cell valueForKey:@"thumbnail"];
	XCTAssertNotNil(image);
	XCTAssertEqual(image.size.width, image.size.height); // the middle square
}

// New Folder, the sort and the note actions work wherever the focus is (the editor's text too)
- (void)testTheMainWindowForwardsActions {
	BRSMainWindowController *main = [[BRSMainWindowController alloc] initWithLibrary:_lib sync:nil];
	NSWindow *window			  = main.window;
	XCTAssertEqual(window.nextResponder, main);
	XCTAssertTrue([[main supplementalTargetForAction:@selector(newFolder:) sender:nil] isKindOfClass:BRSSidebarViewController.class]);
	for (NSString *action in @[ @"togglePinned:", @"trashNote:", @"sortByTitle:", @"importMarkdown:", @"exportMarkdown:" ])
		XCTAssertTrue([[main supplementalTargetForAction:NSSelectorFromString(action)
												  sender:nil] isKindOfClass:BRSNoteListViewController.class],
				@"%@", action);
	XCTAssertNil([main supplementalTargetForAction:@selector(formatBold:) sender:nil]);
	[main close];
}

static id<NSMenuItemValidation, BRSActions> targetOf(NSWindow *w, SEL action) {
	NSResponder *r = w.firstResponder;
	while (r && ![r respondsToSelector:action])
		r = r.nextResponder;
	return (id)r;
}

// the tests run in the system's language
#define TITLE(action, name)                                                                                                                \
	([NSString stringWithFormat:NSLocalizedStringFromTable(@action " %@", @"Core", nil), NSLocalizedStringFromTable(@name, @"Core", nil)])

// the title of Edit > Undo or Redo for the focus of the window; nil: disabled
static NSString *undoTitle(NSWindow *w, SEL action) {
	NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:@"?" action:action keyEquivalent:@""];
	return [targetOf(w, action) validateMenuItem:item] ? item.title : nil;
}

// ⌘Z out of the text brings the notes deleted last back, selected; ⇧⌘Z deletes them again
- (void)testUndoOfADeletion {
	NSString *work = [_lib createFolderNamed:@"work" error:NULL];
	NSString *a = [self note:@"a" in:work], *b = [self note:@"b" in:work], *c = [self note:@"c" in:work];
	NSUserDefaults *defaults		= NSUserDefaults.standardUserDefaults;
	NSDictionary *source			= [defaults dictionaryForKey:@"BRSSidebarSource"];
	BRSMainWindowController *main	= [[BRSMainWindowController alloc] initWithLibrary:_lib sync:nil];
	NSWindow *w						= main.window;
	BRSNoteListViewController *list = [main supplementalTargetForAction:@selector(trashNote:) sender:nil];
	BRSSidebarViewController *side	= [main supplementalTargetForAction:@selector(newFolder:) sender:nil];
	[side selectSource:BRSSource.all];
	list.source = BRSSource.all;
	[(id<BRSActions>)main focusNoteList:nil];
	XCTAssertNil(undoTitle(w, @selector(undo:)));

	// from the text of the note: the focus goes to the list, so ⌘Z is the deletion's
	[list selectNoteID:b];
	[(id<BRSActions>)main focusNote:nil];
	NSTextView *text = (NSTextView *)w.firstResponder;
	[text insertText:@"x" replacementRange:text.selectedRange];
	XCTAssertEqualObjects(undoTitle(w, @selector(undo:)), NSLocalizedStringFromTable(@"Undo", @"Core", nil));
	[targetOf(w, @selector(trashNote:)) trashNote:nil];
	[self spin];
	XCTAssertTrue([_lib noteWithID:b].trashed);
	XCTAssertEqual(w.firstResponder, list.tableView);
	XCTAssertNotEqualObjects(list.selectedNoteID, b);
	XCTAssertEqualObjects(undoTitle(w, @selector(undo:)), TITLE("Undo", "Delete Note"));
	XCTAssertNil(undoTitle(w, @selector(redo:)));
	// in the text ⌘Z stays the text's
	[(id<BRSActions>)main focusNote:nil];
	XCTAssertNil(undoTitle(w, @selector(undo:)));
	[(id<BRSActions>)main focusNoteList:nil];
	[targetOf(w, @selector(undo:)) undo:nil];
	XCTAssertFalse([_lib noteWithID:b].trashed);
	XCTAssertEqualObjects([_lib noteWithID:b].folderID, work);
	XCTAssertEqualObjects(list.selectedNoteID, b);
	[self spin];
	XCTAssertEqualObjects(list.selectedNoteID, b);
	XCTAssertEqualObjects(undoTitle(w, @selector(redo:)), TITLE("Redo", "Delete Note"));

	// several at once are one step, and the folders' ⌘Z is the same
	[list.tableView selectAll:nil];
	[list trashNote:nil];
	[self spin];
	XCTAssertEqual(list.numberOfNotes, 0u);
	[(id<BRSActions>)main focusFolders:nil];
	XCTAssertEqualObjects(undoTitle(w, @selector(undo:)), TITLE("Undo", "Delete Notes"));
	[targetOf(w, @selector(undo:)) undo:nil];
	XCTAssertEqual(list.numberOfNotes, 3u);
	XCTAssertEqual(list.selectedNoteIDs.count, 3u);
	[self spin];
	XCTAssertEqual(list.selectedNoteIDs.count, 3u);
	[targetOf(w, @selector(redo:)) redo:nil];
	XCTAssertTrue([_lib noteWithID:a].trashed && [_lib noteWithID:b].trashed && [_lib noteWithID:c].trashed);
	[self spin];

	// from Recently Deleted: the folder of the note shows it. A purged note is passed over
	[side selectSource:BRSSource.trash];
	list.source = BRSSource.trash;
	XCTAssertTrue([_lib purgeNote:c error:NULL]);
	[targetOf(w, @selector(undo:)) undo:nil];
	[self spin];
	XCTAssertEqualObjects(list.source, [BRSSource folder:work]);
	XCTAssertEqual(list.numberOfNotes, 2u);

	// recovered by hand: nothing is left to undo
	[list selectNoteID:a];
	[list trashNote:nil];
	XCTAssertTrue([_lib restoreNote:a error:NULL]);
	XCTAssertNil(undoTitle(w, @selector(undo:)));

	// dropped onto Recently Deleted
	XCTAssertTrue([side dropNotes:@[ a ] onSource:BRSSource.trash]);
	XCTAssertEqualObjects(undoTitle(w, @selector(undo:)), TITLE("Undo", "Delete Note"));
	[main close];
	[self spin];
	if (source)
		[defaults setObject:source forKey:@"BRSSidebarSource"];
	else
		[defaults removeObjectForKey:@"BRSSidebarSource"];
}

static NSEvent *key(NSWindow *w, NSString *chars, unsigned short code, NSEventModifierFlags mods) {
	return [NSEvent keyEventWithType:NSEventTypeKeyDown
							   location:NSZeroPoint
						  modifierFlags:mods
							  timestamp:0
						   windowNumber:w.windowNumber
								context:nil
							 characters:chars
			charactersIgnoringModifiers:chars
							  isARepeat:NO
								keyCode:code];
}

// ⌘1 ⌘2 ⌘3, Tab and Shift-Tab, Return in the sidebar and the list and ⌘Return in the note move the focus between the columns
- (void)testFocusMovesBetweenColumns {
	XCTAssertNotNil([_lib createNoteInFolder:nil text:@"one\ntext" error:NULL]);
	BRSMainWindowController *main = [[BRSMainWindowController alloc] initWithLibrary:_lib sync:nil];
	NSWindow *w					  = main.window;
	id<BRSActions> actions		  = (id<BRSActions>)main;
	[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
	NSView *outline = nil, *table = nil, *text = nil;
	[actions focusFolders:nil];
	outline = (NSView *)w.firstResponder;
	XCTAssertTrue([outline isKindOfClass:NSOutlineView.class]);
	[actions focusNoteList:nil];
	table = (NSView *)w.firstResponder;
	XCTAssertTrue([table isKindOfClass:NSTableView.class] && ![table isKindOfClass:NSOutlineView.class]);
	XCTAssertEqual(((NSTableView *)table).selectedRow, 0);
	[actions focusNote:nil];
	text = (NSView *)w.firstResponder;
	XCTAssertTrue([text isKindOfClass:NSTextView.class]);
	// a note just opened: at the start, then where it was left
	XCTAssertEqual(((NSTextView *)text).selectedRange.location, 0u);
	[(NSTextView *)text setSelectedRange:NSMakeRange(2, 0)];
	[actions focusNoteList:nil];
	[actions focusNote:nil];
	XCTAssertEqual(((NSTextView *)text).selectedRange.location, 2u);

	// the keys
	XCTAssertTrue([text performKeyEquivalent:key(w, @"\r", 36, NSEventModifierFlagCommand)]);
	XCTAssertEqual(w.firstResponder, table);
	[table keyDown:key(w, @"\r", 36, 0)];
	XCTAssertEqual(w.firstResponder, text);
	[actions focusNoteList:nil];
	[table keyDown:key(w, @"\t", 48, 0)];
	XCTAssertEqual(w.firstResponder, text);
	[actions focusNoteList:nil];
	[table keyDown:key(w, [NSString stringWithFormat:@"%C", (unichar)NSBackTabCharacter], 48, NSEventModifierFlagShift)];
	XCTAssertEqual(w.firstResponder, outline);
	[outline keyDown:key(w, @"\t", 48, 0)];
	XCTAssertEqual(w.firstResponder, table);
	for (NSString *enter in @[ @"\r", @"\x03" ]) { // Return, and Enter of the numeric pad
		[actions focusFolders:nil];
		XCTAssertGreaterThanOrEqual(((NSOutlineView *)outline).selectedRow, 0);
		const BOOL pad = [enter isEqualToString:@"\x03"];
		[outline keyDown:key(w, enter, pad ? 76 : 36, pad ? NSEventModifierFlagNumericPad : 0)];
		XCTAssertEqual(w.firstResponder, table);
	}
	// Shift-Tab in the text goes back to the list, the text as it was
	[actions focusNote:nil];
	[(NSTextView *)text doCommandBySelector:@selector(insertBacktab:)];
	XCTAssertEqual(w.firstResponder, table);
	XCTAssertEqualObjects(((NSTextView *)text).string, @"one\ntext");
	// ⌘Return is the note's only while it has the focus
	XCTAssertFalse([text performKeyEquivalent:key(w, @"\r", 36, NSEventModifierFlagCommand)]);
	[main close];
}

- (void)noteList:(BRSNoteListViewController *)list didSelectNotes:(NSArray<NSString *> *)noteIDs {
	[_told addObject:@(noteIDs.count)];
}

// Shift- and Command-click select several notes: the editor shows none, the actions take them all
- (void)testSeveralNotesSelected {
	NSString *a = [self note:@"a" in:nil], *b = [self note:@"b" in:nil], *c = [self note:@"c" in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource folder:@""]];
	XCTAssertEqualObjects(list.selectedNoteID, c); // the newest first
	[_told removeAllObjects];
	NSMutableIndexSet *rows = [NSMutableIndexSet indexSetWithIndex:0];
	[rows addIndex:2]; // c and a
	[list.tableView selectRowIndexes:rows byExtendingSelection:NO];
	XCTAssertEqualObjects([NSSet setWithArray:list.selectedNoteIDs], ([NSSet setWithObjects:a, c, nil]));
	XCTAssertEqualObjects(_told, (@[ NSNull.null, @2 ]));

	// a reload keeps them; pin pins both, then unpins both
	[list reload];
	XCTAssertEqual(list.tableView.selectedRowIndexes.count, 2u);
	[list togglePinned:nil];
	[self spin];
	XCTAssertTrue([_lib noteWithID:a].pinned && [_lib noteWithID:c].pinned && ![_lib noteWithID:b].pinned);
	XCTAssertEqual(list.tableView.selectedRowIndexes.count, 2u);
	NSMenuItem *pin = [[NSMenuItem alloc] initWithTitle:@"" action:@selector(togglePinned:) keyEquivalent:@""];
	[list validateMenuItem:pin];
	XCTAssertEqualObjects(pin.title, NSLocalizedStringFromTable(@"Unpin Note", @"NoteList", nil));
	[list togglePinned:nil];
	XCTAssertFalse([_lib noteWithID:a].pinned || [_lib noteWithID:c].pinned);

	// the context menu of a note outside the selection is for that note only
	NSMenuItem *one		  = [[NSMenuItem alloc] initWithTitle:@"" action:@selector(togglePinned:) keyEquivalent:@""];
	one.representedObject = b;
	[list togglePinned:one];
	XCTAssertTrue([_lib noteWithID:b].pinned && ![_lib noteWithID:a].pinned);
	[list togglePinned:one];

	// export: a file each
	NSURL *folder = [NSURL fileURLWithPath:[_dir stringByAppendingPathComponent:@"out"]];
	[NSFileManager.defaultManager createDirectoryAtURL:folder withIntermediateDirectories:YES attributes:nil error:NULL];
	NSError *error = nil;
	XCTAssertTrue([list exportNotes:list.selectedNoteIDs toFolder:folder error:&error], @"%@", error);
	XCTAssertTrue([list exportNotes:@[ a ] toFolder:folder error:&error], @"%@", error);
	NSArray *files = [[NSFileManager.defaultManager contentsOfDirectoryAtPath:folder.path
																		error:NULL] sortedArrayUsingSelector:@selector(compare:)];
	XCTAssertEqualObjects(files, (@[ @"a 2.md", @"a.md", @"c.md" ]));

	// ⌫ in the list trashes them all; the one left is selected
	NSWindow *w			 = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 300, 400)
													   styleMask:NSWindowStyleMaskTitled
														 backing:NSBackingStoreBuffered
														   defer:YES];
	w.releasedWhenClosed = NO;
	w.contentView		 = list.view;
	[rows removeAllIndexes];
	for (NSInteger r = 0; r < (NSInteger)list.numberOfNotes; r++)
		if (![[list noteAtRow:r].noteID isEqualToString:b])
			[rows addIndex:(NSUInteger)r];
	[list.tableView selectRowIndexes:rows byExtendingSelection:NO];
	NSEvent *del = key(w, @"\x7f", 51, 0);
	[list.tableView keyDown:del];
	[self spin];
	XCTAssertTrue([_lib noteWithID:a].trashed && [_lib noteWithID:c].trashed && ![_lib noteWithID:b].trashed);
	XCTAssertEqualObjects(list.selectedNoteIDs, @[ b ]);
	XCTAssertEqualObjects(_told.lastObject, b);
	w.contentView = nil;
	[w close];
}

// several notes leave the list at once (Recently Deleted emptied, all trashed): none stays selected
- (void)testSeveralSelectedNotesLeaveAtOnce {
	NSMutableArray *ids = [NSMutableArray array];
	// more than 16: fast enumeration takes 16 at a time, a list changed under it throws past them
	for (int i = 0; i < 20; i++)
		[ids addObject:[self note:[NSString stringWithFormat:@"n%d", i] in:nil]];
	for (NSString *noteID in ids)
		XCTAssertTrue([_lib trashNote:noteID error:NULL]);
	BRSNoteListViewController *list = [self makeList:[BRSSource trash]];
	XCTAssertEqual(list.numberOfNotes, 20u);
	[list.tableView selectRowIndexes:[NSIndexSet indexSetWithIndexesInRange:NSMakeRange(0, 20)] byExtendingSelection:NO];
	XCTAssertEqual(list.selectedNoteIDs.count, 20u);
	for (NSString *noteID in ids)
		XCTAssertTrue([_lib purgeNote:noteID error:NULL]);
	[self spin];
	XCTAssertEqual(list.numberOfNotes, 0u);
	XCTAssertEqualObjects(list.selectedNoteIDs, @[]);
	XCTAssertEqualObjects(_told.lastObject, NSNull.null);

	// some of them: the rest stay selected
	NSMutableArray *more = [NSMutableArray array];
	for (int i = 0; i < 25; i++)
		[more addObject:[self note:[NSString stringWithFormat:@"m%d", i] in:nil]];
	BRSNoteListViewController *all = [self makeList:[BRSSource folder:@""]];
	[all.tableView selectRowIndexes:[NSIndexSet indexSetWithIndexesInRange:NSMakeRange(0, 22)] byExtendingSelection:NO];
	NSArray *chosen = all.selectedNoteIDs;
	for (int i = 0; i < 20; i++)
		XCTAssertTrue([_lib trashNote:chosen[(NSUInteger)i] error:NULL]);
	[self spin];
	XCTAssertEqual(all.numberOfNotes, 5u);
	XCTAssertEqual(all.selectedNoteIDs.count, 2u);
}

- (void)testFormatting {
	NSCalendar *calendar = NSCalendar.currentCalendar;
	NSDate *now			 = [calendar dateBySettingHour:12 minute:0 second:0 ofDate:[NSDate date] options:0];
	NSDate *hourAgo		 = [now dateByAddingTimeInterval:-3600];
	NSDate *yesterday	 = [calendar dateByAddingUnit:NSCalendarUnitDay value:-1 toDate:now options:0];
	NSDate *threeDays	 = [calendar dateByAddingUnit:NSCalendarUnitDay value:-3 toDate:now options:0];
	NSDate *month		 = [calendar dateByAddingUnit:NSCalendarUnitDay value:-30 toDate:now options:0];
	XCTAssertEqualObjects([BRSNoteListViewController stringForDate:hourAgo now:now],
			[NSDateFormatter localizedStringFromDate:hourAgo dateStyle:NSDateFormatterNoStyle timeStyle:NSDateFormatterShortStyle]);
	XCTAssertEqualObjects([BRSNoteListViewController stringForDate:yesterday now:now],
			NSLocalizedStringFromTable(@"Yesterday", @"NoteList", nil));
	NSDateFormatter *weekday = [[NSDateFormatter alloc] init];
	[weekday setLocalizedDateFormatFromTemplate:@"EEEE"];
	XCTAssertEqualObjects([BRSNoteListViewController stringForDate:threeDays now:now], [weekday stringFromDate:threeDays]);
	XCTAssertEqualObjects([BRSNoteListViewController stringForDate:month now:now],
			[NSDateFormatter localizedStringFromDate:month dateStyle:NSDateFormatterShortStyle timeStyle:NSDateFormatterNoStyle]);

	XCTAssertTrue([[BRSNoteListViewController daysLeftForTrashedAt:now now:now] containsString:@"30"]);
	XCTAssertTrue([[BRSNoteListViewController daysLeftForTrashedAt:[now dateByAddingTimeInterval:-29.5 * 86400]
															   now:now] containsString:@"1"]);
	XCTAssertTrue([[BRSNoteListViewController daysLeftForTrashedAt:[now dateByAddingTimeInterval:-40 * 86400]
															   now:now] containsString:@"0"]);

	NSFont *font = [NSFont systemFontOfSize:12];
	NSAttributedString *text =
			[BRSNoteListViewController snippet:[NSString stringWithFormat:@"свіжий %Cхлі%Cб", (unichar)0x02, (unichar)0x03]
										  font:font
										 color:NSColor.textColor];
	XCTAssertEqualObjects(text.string, @"свіжий хліб");
	NSFont *matched = [text attribute:NSFontAttributeName atIndex:7 effectiveRange:NULL];
	NSFont *plain	= [text attribute:NSFontAttributeName atIndex:10 effectiveRange:NULL];
	XCTAssertTrue(matched.fontDescriptor.symbolicTraits & NSFontDescriptorTraitBold);
	XCTAssertFalse(plain.fontDescriptor.symbolicTraits & NSFontDescriptorTraitBold);
}

@end
