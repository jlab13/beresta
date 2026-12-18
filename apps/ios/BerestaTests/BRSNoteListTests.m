// the list of notes over a library of the test's own (ported from the Mac's BRSNoteListTests)

#import <XCTest/XCTest.h>

#import "App/BRSActions.h"
#import "App/BRSWindows.h"
#import "Core/BRSLibrary.h"
#import "NoteList/BRSNoteCell.h"
#import "NoteList/BRSNoteListViewController.h"

// the actions, and what the swipes and the context menu call
@interface BRSNoteListViewController (Tests) <BRSActions>
- (nullable UIImage *)thumbnailOf:(NSString *)attachmentID;
- (nullable UISwipeActionsConfiguration *)leadingSwipeActionsAt:(NSIndexPath *)ip;
- (nullable UISwipeActionsConfiguration *)trailingSwipeActionsAt:(NSIndexPath *)ip;
- (nullable UIMenu *)menuForNotes:(NSArray<NSString *> *)noteIDs;
@end

@interface BRSNoteListTests : XCTestCase <BRSNoteListDelegate>
@end

@implementation BRSNoteListTests {
	NSString *_dir;
	BRSLibrary *_lib;
	NSString *_suite;
	NSUserDefaults *_defaults;
	NSMutableArray *_told;	 // the notes the list told its delegate of (NSNull: none)
	NSMutableArray *_opened; // and whether it asked to show them
}

- (void)setUp {
	_dir			   = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	NSMutableData *key = [NSMutableData dataWithLength:BRS_KEY_LEN];
	brs_key_generate(key.mutableBytes);
	NSError *error = nil;
	_lib		   = [BRSLibrary openAtPath:[_dir stringByAppendingPathComponent:@"lib.db"] key:key deviceName:@"test" error:&error];
	XCTAssertNotNil(_lib, @"%@", error);
	_suite	  = [@"BRSNoteListTests." stringByAppendingString:NSUUID.UUID.UUIDString];
	_defaults = [[NSUserDefaults alloc] initWithSuiteName:_suite];
	_told	  = [NSMutableArray array];
	_opened	  = [NSMutableArray array];
}

- (void)tearDown {
	[_defaults removePersistentDomainForName:_suite];
	[_lib close];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

- (void)noteList:(BRSNoteListViewController *)list didSelectNote:(NSString *)noteID open:(BOOL)open {
	[_told addObject:noteID ?: NSNull.null];
	[_opened addObject:@(open)];
}

// a list beside the editor (iPad): it keeps a note selected, as on the Mac
- (BRSNoteListViewController *)makeList:(BRSSource *)source {
	return [self makeList:source keepsSelection:YES];
}

- (BRSNoteListViewController *)makeList:(BRSSource *)source keepsSelection:(BOOL)keeps {
	BRSNoteListViewController *list = [[BRSNoteListViewController alloc] initWithLibrary:_lib defaults:_defaults];
	list.delegate					= self;
	[list loadViewIfNeeded];
	list.view.frame = CGRectMake(0, 0, 400, 800);
	// as the window does: the sidebar's source, then the mode
	list.source			= source;
	list.keepsSelection = keeps;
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
	for (NSUInteger i = 0; i < list.numberOfNotes; i++)
		[out addObject:[list noteAtIndex:i].title];
	return out;
}

static UICollectionViewDiffableDataSource *dataSourceOf(BRSNoteListViewController *list) {
	return (UICollectionViewDiffableDataSource *)list.collectionView.dataSource;
}

// the selected row as an index into the whole list (the pinned section first); -1: none
static NSInteger selectedRowOf(BRSNoteListViewController *list) {
	NSIndexPath *ip = list.collectionView.indexPathsForSelectedItems.firstObject;
	if (!ip)
		return -1;
	return ip.section == 0 ? ip.item : (NSInteger)list.numberOfPinnedNotes + ip.item;
}

static NSIndexPath *pathOf(BRSNoteListViewController *list, NSString *noteID) {
	return [dataSourceOf(list) indexPathForItemIdentifier:noteID];
}

// what a tap on the row does
static void tap(BRSNoteListViewController *list, NSString *noteID) {
	NSIndexPath *ip = pathOf(list, noteID);
	[list.collectionView selectItemAtIndexPath:ip animated:NO scrollPosition:UICollectionViewScrollPositionNone];
	[list.collectionView.delegate collectionView:list.collectionView didSelectItemAtIndexPath:ip];
}

static UICommand *command(SEL action) { return [UICommand commandWithTitle:@"" image:nil action:action propertyList:nil]; }


- (void)testRowsComeInPages {
	for (int i = 0; i < 250; i++)
		[self note:[NSString stringWithFormat:@"Note %03d", i] in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource folder:@""]];
	XCTAssertEqual(list.numberOfNotes, 250u);
	// the first page only, until the list scrolls to the rest
	XCTAssertEqual(list.numberOfLoadedNotes, 100u);
	XCTAssertEqual([list.collectionView numberOfItemsInSection:0], 100);
	XCTAssertEqualObjects([list noteAtIndex:0].title, @"Note 249"); // the last edited first
	XCTAssertEqualObjects([list noteAtIndex:249].title, @"Note 000");
	XCTAssertEqual(list.numberOfLoadedNotes, 250u);
	XCTAssertEqual([list.collectionView numberOfItemsInSection:0], 250);
	XCTAssertNil([list noteAtIndex:250]);
	// the first note is selected
	XCTAssertEqualObjects(list.selectedNoteID, [list noteAtIndex:0].noteID);
	XCTAssertEqualObjects(_told, @[ [list noteAtIndex:0].noteID ]);
	XCTAssertEqualObjects(_opened, @[ @NO ]);
	XCTAssertEqual(selectedRowOf(list), 0);

	// a selection far down is found again after a change
	NSString *old = [list noteAtIndex:200].noteID;
	[list selectNoteID:old open:NO];
	XCTAssertEqual(selectedRowOf(list), 200);
	[self note:@"newest" in:nil];
	[self spin];
	XCTAssertEqual(list.numberOfNotes, 251u);
	XCTAssertEqualObjects(list.selectedNoteID, old);
	XCTAssertEqual(selectedRowOf(list), 201);

	// a new source starts with its first page again
	list.source = BRSSource.all;
	XCTAssertEqual(list.numberOfLoadedNotes, 100u);
}

- (void)testSelectionFollowsTheNoteWhenTheOrderChanges {
	NSString *a						= [self note:@"A" in:nil];
	NSString *b						= [self note:@"B" in:nil];
	NSString *c						= [self note:@"C" in:nil];
	BRSNoteListViewController *list = [self makeList:BRSSource.all];
	XCTAssertEqualObjects(([self titlesOf:list]), (@[ @"C", @"B", @"A" ]));
	XCTAssertEqual(list.numberOfPinnedNotes, 0u);
	XCTAssertEqual(list.collectionView.numberOfSections, 1);
	[list selectNoteID:b open:NO];
	XCTAssertEqual(selectedRowOf(list), 1);

	// pinned first, in a section of their own
	XCTAssertTrue([_lib pinNote:a pinned:YES error:NULL]);
	[self spin];
	XCTAssertEqualObjects(([self titlesOf:list]), (@[ @"A", @"C", @"B" ]));
	XCTAssertEqual(list.numberOfPinnedNotes, 1u);
	XCTAssertEqual(list.collectionView.numberOfSections, 2);
	XCTAssertEqualObjects(list.selectedNoteID, b);
	XCTAssertEqualObjects(pathOf(list, b), [NSIndexPath indexPathForItem:1 inSection:1]);
	XCTAssertEqual(selectedRowOf(list), 2);

	// an edit brings it up (after the pinned one)
	[self setText:@"B edited" ofNote:b];
	[self spin];
	XCTAssertEqualObjects(([self titlesOf:list]), (@[ @"A", @"B edited", @"C" ]));
	XCTAssertEqual(selectedRowOf(list), 1);
	XCTAssertEqualObjects(_told, (@[ c, b ]));
}

- (void)testTheNeighbourIsSelectedWhenTheNoteLeaves {
	NSString *work					= [_lib createFolderNamed:@"Робота" error:NULL];
	NSString *n1					= [self note:@"1" in:nil];
	NSString *n2					= [self note:@"2" in:nil];
	NSString *n3					= [self note:@"3" in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource folder:@""]];
	[list selectNoteID:n2 open:NO];
	XCTAssertTrue([_lib trashNote:n2 error:NULL]);
	[self spin];
	XCTAssertEqualObjects(list.selectedNoteID, n1); // it took the row
	XCTAssertEqual(selectedRowOf(list), 1);

	// moved away, at the end: the one before
	XCTAssertTrue([_lib moveNote:n1 toFolder:work error:NULL]);
	[self spin];
	XCTAssertEqualObjects(list.selectedNoteID, n3);

	// the last one gone: nothing
	XCTAssertTrue([_lib trashNote:n3 error:NULL]);
	[self spin];
	XCTAssertNil(list.selectedNoteID);
	XCTAssertEqual(selectedRowOf(list), -1);
	XCTAssertEqualObjects(_told, (@[ n3, n2, n1, n3, NSNull.null ]));
	XCTAssertFalse([_opened containsObject:@YES]);

	// Recently Deleted: purged, the next
	list.source = BRSSource.trash;
	XCTAssertEqual(list.numberOfNotes, 2u);
	XCTAssertEqualObjects(list.selectedNoteID, n3);
	XCTAssertTrue([_lib purgeNote:n3 error:NULL]);
	[self spin];
	XCTAssertEqualObjects(list.selectedNoteID, n2);
}

// collapsed (iPhone) the list selects nothing itself: a tap opens a note, a note that leaves is let go
- (void)testCollapsedListOnlyOpensNotes {
	NSString *a						= [self note:@"A" in:nil];
	NSString *b						= [self note:@"B" in:nil];
	BRSNoteListViewController *list = [self makeList:BRSSource.all keepsSelection:NO];
	XCTAssertNil(list.selectedNoteID);
	XCTAssertEqual(selectedRowOf(list), -1);
	XCTAssertEqual(_told.count, 0u);
	tap(list, a);
	XCTAssertEqualObjects(list.selectedNoteID, a);
	XCTAssertEqualObjects(_told, @[ a ]);
	XCTAssertEqualObjects(_opened, @[ @YES ]);
	XCTAssertTrue([_lib trashNote:a error:NULL]);
	[self spin];
	XCTAssertNil(list.selectedNoteID); // not b: the editor closes, the list shows
	XCTAssertEqualObjects(_told, (@[ a, NSNull.null ]));
	// a new source selects nothing either
	list.source = [BRSSource folder:@""];
	XCTAssertNil(list.selectedNoteID);
	// expanded (rotated, Split View): the first note
	list.keepsSelection = YES;
	XCTAssertEqualObjects(list.selectedNoteID, b);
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
	BRSNoteListViewController *list = [self makeList:BRSSource.all];
	XCTAssertEqualObjects(list.selectedNoteID, b);
	list.searchQuery = @"хлі";
	XCTAssertEqual(list.numberOfNotes, 1u);
	XCTAssertEqualObjects([list noteAtIndex:0].noteID, a);
	NSString *mark = [NSString stringWithFormat:@"%C", (unichar)0x02];
	XCTAssertTrue([[list noteAtIndex:0].snippet containsString:mark]);
	XCTAssertEqualObjects(list.selectedNoteID, a); // the best match
	// the sort is the search's own
	XCTAssertFalse([list canPerformAction:@selector(sortByTitle:) withSender:nil]);
	// New Note works in a search, even over Recently Deleted
	XCTAssertTrue(list.canCreateNote);

	list.searchQuery = @"нічого такого";
	XCTAssertEqual(list.numberOfNotes, 0u);
	XCTAssertNil(list.selectedNoteID);
	XCTAssertNotNil(list.contentUnavailableConfiguration);

	list.searchQuery = @"";
	XCTAssertEqual(list.numberOfNotes, 2u);
	XCTAssertNil(list.contentUnavailableConfiguration);
	XCTAssertEqualObjects(list.selectedNoteID, b);
	XCTAssertEqualObjects(_told, (@[ b, a, NSNull.null, b ]));

	// a new source ends the search
	list.searchQuery = @"хлі";
	list.source		 = BRSSource.all;
	XCTAssertNil(list.searchQuery);
	XCTAssertEqual(list.numberOfNotes, 2u);
}

- (void)testSortIsKept {
	[self note:@"Бджола" in:nil];
	[self note:@"Акація" in:nil];
	[self note:@"Ґанок" in:nil];
	BRSNoteListViewController *list = [self makeList:BRSSource.all];
	[list sortByTitle:nil];
	XCTAssertEqualObjects(([self titlesOf:list]), (@[ @"Акація", @"Бджола", @"Ґанок" ]));
	UICommand *title = command(@selector(sortByTitle:)), *edited = command(@selector(sortByUpdated:));
	XCTAssertTrue([list canPerformAction:@selector(sortByTitle:) withSender:nil]);
	[list validateCommand:title];
	[list validateCommand:edited];
	XCTAssertEqual(title.state, UIMenuElementStateOn);
	XCTAssertEqual(edited.state, UIMenuElementStateOff);

	BRSNoteListViewController *again = [self makeList:BRSSource.all];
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
	XCTAssertEqual(selectedRowOf(list), 0);
	XCTAssertEqualObjects(_told.lastObject, note);
	XCTAssertEqualObjects(_opened.lastObject, @YES); // the editor shows it

	// a tag's note carries the tag and shows in its list
	list.source		 = [BRSSource tag:@"дім"];
	NSString *tagged = [list createNote];
	XCTAssertEqualObjects([_lib noteWithID:tagged].tags, @[ @"дім" ]);
	XCTAssertEqualObjects([_lib noteWithID:tagged].folderID, @"");
	XCTAssertEqual(list.numberOfNotes, 1u);
	XCTAssertEqualObjects(list.selectedNoteID, tagged);

	// not in Recently Deleted
	list.source = BRSSource.trash;
	XCTAssertFalse(list.canCreateNote);
}

- (void)testActionsAndTheirValidation {
	NSString *note					= [self note:@"Нотатка" in:nil];
	BRSNoteListViewController *list = [self makeList:BRSSource.all];
	UICommand *pin					= command(@selector(togglePinned:));
	XCTAssertTrue([list canPerformAction:@selector(togglePinned:) withSender:nil]);
	[list validateCommand:pin];
	XCTAssertEqualObjects(pin.title, NSLocalizedStringFromTable(@"Pin Note", @"NoteList", nil));
	XCTAssertFalse([list canPerformAction:@selector(restoreNote:) withSender:nil]);
	XCTAssertFalse([list canPerformAction:@selector(purgeNote:) withSender:nil]);
	[list togglePinned:nil];
	XCTAssertTrue([_lib noteWithID:note].pinned);
	[list validateCommand:pin];
	XCTAssertEqualObjects(pin.title, NSLocalizedStringFromTable(@"Unpin Note", @"NoteList", nil));

	// Delete in a folder: to Recently Deleted at once (Notes asks nothing either)
	[list trashNote:nil];
	XCTAssertTrue([_lib noteWithID:note].trashed);
	[self spin];
	XCTAssertNil(list.selectedNoteID);
	XCTAssertFalse([list canPerformAction:@selector(trashNote:) withSender:nil]);
	XCTAssertFalse([list canPerformAction:@selector(exportMarkdown:) withSender:nil]);

	list.source = BRSSource.trash;
	XCTAssertEqualObjects(list.selectedNoteID, note);
	XCTAssertTrue([list canPerformAction:@selector(restoreNote:) withSender:nil]);
	XCTAssertTrue([list canPerformAction:@selector(purgeNote:) withSender:nil]);
	XCTAssertFalse([list canPerformAction:@selector(togglePinned:) withSender:nil]);
	[list restoreNote:nil];
	XCTAssertFalse([_lib noteWithID:note].trashed);
}

// a row's menu without its first section, Open in New Window, where there are windows (iPad)
- (NSArray<UIMenuElement *> *)sectionsOfMenu:(UIMenu *)menu {
	NSArray<UIMenuElement *> *sections = menu.children;
	if (!BRSWindows.canOpenWindows)
		return sections;
	NSArray<UIMenuElement *> *window = ((UIMenu *)sections.firstObject).children;
	XCTAssertEqual(window.count, 1u);
	XCTAssertEqualObjects(window.firstObject.title, NSLocalizedStringFromTable(@"Open in New Window", @"NoteList", nil));
	return [sections subarrayWithRange:NSMakeRange(1, sections.count - 1)];
}

- (void)testSwipeActionsAndContextMenus {
	NSString *work					= [_lib createFolderNamed:@"Робота" error:NULL];
	NSString *note					= [self note:@"Нотатка" in:nil];
	BRSNoteListViewController *list = [self makeList:BRSSource.all];
	NSIndexPath *ip					= pathOf(list, note);
	// leading: Pin; trailing: Delete, Move
	UISwipeActionsConfiguration *lead = [list leadingSwipeActionsAt:ip];
	XCTAssertEqual(lead.actions.count, 1u);
	XCTAssertEqualObjects(lead.actions[0].title, NSLocalizedStringFromTable(@"Pin", @"NoteList", nil));
	UISwipeActionsConfiguration *trail = [list trailingSwipeActionsAt:ip];
	XCTAssertEqual(trail.actions.count, 2u);
	XCTAssertEqual(trail.actions[0].style, UIContextualActionStyleDestructive);
	XCTAssertEqualObjects(trail.actions[1].title, NSLocalizedStringFromTable(@"Move", @"NoteList", nil));
	// the menu: Open in New Window (iPad) — Pin, Move To ▸ (the folders it is not in), Copy, Export —
	// Delete
	NSArray<UIMenuElement *> *sections = [self sectionsOfMenu:[list menuForNotes:@[ note ]]];
	XCTAssertEqual(sections.count, 2u);
	NSArray<UIMenuElement *> *top = ((UIMenu *)sections[0]).children;
	XCTAssertEqual(top.count, 4u);
	XCTAssertEqualObjects(top[0].title, NSLocalizedStringFromTable(@"Pin Note", @"NoteList", nil));
	XCTAssertEqualObjects(((UIMenu *)top[1]).children.firstObject.title, @"Робота");
	XCTAssertEqual(((UIMenu *)top[1]).children.count, 1u);
	UIAction *delete = (UIAction *)((UIMenu *)sections[1]).children.firstObject;
	XCTAssertTrue(delete.attributes & UIMenuElementAttributesDestructive);

	// in Recently Deleted: Recover; Delete asks first
	XCTAssertTrue([list moveNotes:@[ note ] toFolder:work error:NULL]);
	XCTAssertTrue([list trashNotes:@[ note ] error:NULL]);
	list.source = BRSSource.trash;
	ip			= pathOf(list, note);
	lead		= [list leadingSwipeActionsAt:ip];
	XCTAssertEqualObjects(lead.actions[0].title, NSLocalizedStringFromTable(@"Recover", @"NoteList", nil));
	XCTAssertEqual([list trailingSwipeActionsAt:ip].actions.count, 1u);
	NSArray<UIMenuElement *> *bottom = ((UIMenu *)[self sectionsOfMenu:[list menuForNotes:@[ note ]]][1]).children;
	XCTAssertEqualObjects(bottom[0].title, NSLocalizedStringFromTable(@"Recover", @"NoteList", nil));
	XCTAssertEqualObjects(bottom[1].title, NSLocalizedStringFromTable(@"Delete Permanently…", @"NoteList", nil));

	// moved out of the trash: recovered into the folder
	XCTAssertTrue([list moveNotes:@[ note ] toFolder:@"" error:NULL]);
	BRSNote *n = [_lib noteWithID:note];
	XCTAssertFalse(n.trashed);
	XCTAssertEqualObjects(n.folderID, @"");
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
	XCTAssertEqualObjects(_opened.lastObject, @YES);

	NSURL *out = [dir URLByAppendingPathComponent:@"out.md"];
	XCTAssertTrue([list exportNote:notes[0] toURL:out error:&error], @"%@", error);
	XCTAssertEqualObjects([NSString stringWithContentsOfURL:out encoding:NSUTF8StringEncoding error:NULL], @"# Заголовок\nтекст");

	// for the share sheet: a file each, named by the title
	NSArray<NSURL *> *files = [list exportFilesForNotes:@[ notes[0], notes[1], notes[0] ] error:&error];
	XCTAssertEqual(files.count, 3u);
	XCTAssertEqualObjects(([files valueForKey:@"lastPathComponent"]), (@[ @"Заголовок.md", @"Друга.md", @"Заголовок 2.md" ]));
	XCTAssertEqualObjects([NSString stringWithContentsOfURL:files[1] encoding:NSUTF8StringEncoding error:NULL], @"Друга\nрядок");
	[NSFileManager.defaultManager removeItemAtURL:files[0].URLByDeletingLastPathComponent error:NULL];

	// copied: the id and the Markdown of each note
	UIPasteboard *board = [UIPasteboard pasteboardWithUniqueName];
	[list copyNotes:notes toPasteboard:board];
	XCTAssertEqual(board.numberOfItems, 2);
	NSData *noteID = [board dataForPasteboardType:BRSNotePasteboardType inItemSet:[NSIndexSet indexSetWithIndex:0]].firstObject;
	XCTAssertEqualObjects([[NSString alloc] initWithData:noteID encoding:NSUTF8StringEncoding], notes[0]);
	XCTAssertEqualObjects(board.strings, (@[ @"# Заголовок\nтекст", @"Друга\nрядок" ]));
	[UIPasteboard removePasteboardWithName:board.name];
}

static NSData *pngOfSize(CGFloat width, CGFloat height) {
	UIGraphicsImageRendererFormat *format = [UIGraphicsImageRendererFormat preferredFormat];
	format.scale						  = 1;
	UIGraphicsImageRenderer *r			  = [[UIGraphicsImageRenderer alloc] initWithSize:CGSizeMake(width, height) format:format];
	return [r PNGDataWithActions:^(UIGraphicsImageRendererContext *ctx) {
	  [UIColor.redColor setFill];
	  [ctx fillRect:CGRectMake(0, 0, width, height)];
	}];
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

	BRSNoteListViewController *list = [self makeList:BRSSource.all];
	NSString *imageID				= [list noteAtIndex:0].firstImageID;
	XCTAssertNotNil(imageID);
	UIImage *image = [list thumbnailOf:imageID];
	XCTAssertNotNil(image);
	XCTAssertEqual(image.size.width, image.size.height); // the middle square
	// the row shows it
	[list.collectionView layoutIfNeeded];
	UICollectionViewListCell *cell = (UICollectionViewListCell *)[list.collectionView cellForItemAtIndexPath:pathOf(list, note)];
	XCTAssertNotNil(((BRSNoteContentConfiguration *)cell.contentConfiguration).thumbnail);
}

// Select Notes: several checked, the actions take them all
- (void)testSeveralNotesSelected {
	NSString *a = [self note:@"a" in:nil], *b = [self note:@"b" in:nil], *c = [self note:@"c" in:nil];
	BRSNoteListViewController *list = [self makeList:[BRSSource folder:@""]];
	XCTAssertEqualObjects(list.selectedNoteID, c); // the newest first
	[list setEditing:YES animated:NO];
	XCTAssertTrue(list.collectionView.isEditing);
	XCTAssertEqualObjects(list.selectedNoteIDs, @[]);
	for (NSString *noteID in @[ c, a ])
		[list.collectionView selectItemAtIndexPath:pathOf(list, noteID) animated:NO scrollPosition:UICollectionViewScrollPositionNone];
	XCTAssertEqualObjects([NSSet setWithArray:list.selectedNoteIDs], ([NSSet setWithObjects:a, c, nil]));

	// a reload keeps them; pin pins both, then unpins both
	[list reload];
	XCTAssertEqual(list.selectedNoteIDs.count, 2u);
	[list togglePinned:nil];
	[self spin];
	XCTAssertTrue([_lib noteWithID:a].pinned && [_lib noteWithID:c].pinned && ![_lib noteWithID:b].pinned);
	XCTAssertEqual(list.selectedNoteIDs.count, 2u);
	UICommand *pin = command(@selector(togglePinned:));
	[list validateCommand:pin];
	XCTAssertEqualObjects(pin.title, NSLocalizedStringFromTable(@"Unpin Note", @"NoteList", nil));
	[list togglePinned:nil];
	XCTAssertFalse([_lib noteWithID:a].pinned || [_lib noteWithID:c].pinned);
	[self spin];

	// Delete: both to Recently Deleted, out of edit mode, the one left selected
	[list trashNote:nil];
	[self spin];
	XCTAssertTrue([_lib noteWithID:a].trashed && [_lib noteWithID:c].trashed && ![_lib noteWithID:b].trashed);
	XCTAssertFalse(list.isEditing);
	XCTAssertEqualObjects(list.selectedNoteIDs, @[ b ]);
	XCTAssertEqualObjects(_told.lastObject, b);
}

// several notes leave the list at once (Recently Deleted emptied, all trashed): none stays selected
- (void)testSeveralSelectedNotesLeaveAtOnce {
	NSMutableArray *ids = [NSMutableArray array];
	for (int i = 0; i < 20; i++)
		[ids addObject:[self note:[NSString stringWithFormat:@"n%d", i] in:nil]];
	for (NSString *noteID in ids)
		XCTAssertTrue([_lib trashNote:noteID error:NULL]);
	BRSNoteListViewController *list = [self makeList:BRSSource.trash];
	XCTAssertEqual(list.numberOfNotes, 20u);
	[list setEditing:YES animated:NO];
	for (NSString *noteID in ids)
		[list.collectionView selectItemAtIndexPath:pathOf(list, noteID) animated:NO scrollPosition:UICollectionViewScrollPositionNone];
	XCTAssertEqual(list.selectedNoteIDs.count, 20u);
	for (NSString *noteID in ids)
		XCTAssertTrue([_lib purgeNote:noteID error:NULL]);
	[self spin];
	XCTAssertEqual(list.numberOfNotes, 0u);
	XCTAssertEqualObjects(list.selectedNoteIDs, @[]);
	XCTAssertNotNil(list.contentUnavailableConfiguration);

	// some of them: the rest stay checked
	NSMutableArray *more = [NSMutableArray array];
	for (int i = 0; i < 25; i++)
		[more addObject:[self note:[NSString stringWithFormat:@"m%d", i] in:nil]];
	BRSNoteListViewController *all = [self makeList:[BRSSource folder:@""]];
	[all setEditing:YES animated:NO];
	for (NSUInteger i = 0; i < 22; i++)
		[all.collectionView selectItemAtIndexPath:pathOf(all, more[i]) animated:NO scrollPosition:UICollectionViewScrollPositionNone];
	for (NSUInteger i = 0; i < 20; i++)
		XCTAssertTrue([_lib trashNote:more[i] error:NULL]);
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

	UIFont *font = [UIFont systemFontOfSize:12];
	NSAttributedString *text =
			BRSSnippetString([NSString stringWithFormat:@"свіжий %Cхлі%Cб", (unichar)0x02, (unichar)0x03], font, UIColor.labelColor);
	XCTAssertEqualObjects(text.string, @"свіжий хліб");
	UIFont *matched = [text attribute:NSFontAttributeName atIndex:7 effectiveRange:NULL];
	UIFont *plain	= [text attribute:NSFontAttributeName atIndex:10 effectiveRange:NULL];
	XCTAssertTrue(matched.fontDescriptor.symbolicTraits & UIFontDescriptorTraitBold);
	XCTAssertFalse(plain.fontDescriptor.symbolicTraits & UIFontDescriptorTraitBold);
}

- (void)testTitleAndCount {
	NSString *work = [_lib createFolderNamed:@"Робота" error:NULL];
	[self note:@"one" in:work];
	BRSNoteListViewController *list = [self makeList:[BRSSource folder:work]];
	XCTAssertEqualObjects(list.title, @"Робота");
	NSString *format = NSLocalizedStringFromTable(@"%lu notes", @"NoteList", nil);
	XCTAssertEqualObjects(list.countText, ([NSString localizedStringWithFormat:format, 1ul]));
	XCTAssertNotEqualObjects(list.countText, ([NSString localizedStringWithFormat:format, 2ul]));
	// a renamed folder renames its list
	XCTAssertTrue([_lib renameFolder:work to:@"Справи" error:NULL]);
	[self spin];
	XCTAssertEqualObjects(list.title, @"Справи");
	list.source = BRSSource.trash;
	XCTAssertEqualObjects(list.title, NSLocalizedStringFromTable(@"Recently Deleted", @"NoteList", nil));
	XCTAssertNotNil(list.contentUnavailableConfiguration);
}

// the on-screen keyboard covers the bottom of the list: the rows scroll above it; once it goes,
// the list is whole again
- (void)testTheListScrollsAboveTheKeyboard {
	for (int i = 0; i < 3; i++)
		[self note:[NSString stringWithFormat:@"Note %d", i] in:nil];
	BRSNoteListViewController *list = [self makeList:BRSSource.all];
	UIWindowScene *scene			= (UIWindowScene *)UIApplication.sharedApplication.connectedScenes.anyObject;
	UIWindow *window				= [[UIWindow alloc] initWithWindowScene:scene];
	window.rootViewController		= list;
	[window makeKeyAndVisible];
	[self spin];
	UICollectionView *cv = (UICollectionView *)list.view;
	XCTAssertTrue(cv.alwaysBounceVertical);
	XCTAssertEqual(cv.contentInset.bottom, 0);

	const CGRect screen = scene.screen.bounds;
	const CGRect up		= CGRectMake(0, CGRectGetMaxY(screen) - 300, CGRectGetWidth(screen), 300);
	[NSNotificationCenter.defaultCenter postNotificationName:UIKeyboardWillChangeFrameNotification
													  object:nil
													userInfo:@{UIKeyboardFrameEndUserInfoKey : [NSValue valueWithCGRect:up]}];
	XCTAssertEqualWithAccuracy(cv.contentInset.bottom, 300 - cv.safeAreaInsets.bottom, 0.5);
	XCTAssertEqualWithAccuracy(cv.verticalScrollIndicatorInsets.bottom, 300 - cv.safeAreaInsets.bottom, 0.5);

	const CGRect down = CGRectOffset(up, 0, 300);
	[NSNotificationCenter.defaultCenter postNotificationName:UIKeyboardWillChangeFrameNotification
													  object:nil
													userInfo:@{UIKeyboardFrameEndUserInfoKey : [NSValue valueWithCGRect:down]}];
	XCTAssertEqual(cv.contentInset.bottom, 0);
	window.hidden = YES;
}

@end
