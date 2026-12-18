// the sidebar over a library of the test's own (ported from the Mac's BRSSidebarTests)

#import <XCTest/XCTest.h>

#import "Core/BRSLibrary.h"
#import "Sidebar/BRSSidebarViewController.h"

// what the swipe actions and the context menu call
@interface BRSSidebarViewController (Tests)
- (nullable UISwipeActionsConfiguration *)swipeActionsAt:(NSIndexPath *)ip;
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
	_dir			   = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	NSMutableData *key = [NSMutableData dataWithLength:BRS_KEY_LEN];
	brs_key_generate(key.mutableBytes);
	NSError *error = nil;
	_lib		   = [BRSLibrary openAtPath:[_dir stringByAppendingPathComponent:@"lib.db"] key:key deviceName:@"test" error:&error];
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
	[s loadViewIfNeeded];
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

static UICollectionViewDiffableDataSource *dataSourceOf(BRSSidebarViewController *s) {
	return (UICollectionViewDiffableDataSource *)s.collectionView.dataSource;
}

static NSIndexPath *pathOf(BRSSidebarViewController *s, BRSSource *source) { return [dataSourceOf(s) indexPathForItemIdentifier:source]; }

// the source of the selected row; nil: none
static BRSSource *selectedRowOf(BRSSidebarViewController *s) {
	NSIndexPath *ip = s.collectionView.indexPathsForSelectedItems.firstObject;
	return ip ? [dataSourceOf(s) itemIdentifierForIndexPath:ip] : nil;
}

// what a tap on the row does
static void tap(BRSSidebarViewController *s, BRSSource *source) {
	NSIndexPath *ip = pathOf(s, source);
	[s.collectionView selectItemAtIndexPath:ip animated:NO scrollPosition:UICollectionViewScrollPositionNone];
	[s.collectionView.delegate collectionView:s.collectionView didSelectItemAtIndexPath:ip];
}


- (void)testRowsAndCounts {
	NSString *work = [_lib createFolderNamed:@"Робота" error:NULL];
	[self note:@"one" in:nil];
	[self note:@"two" in:nil];
	[self note:@"plan #дім" in:work];
	BRSSidebarViewController *s = [self makeSidebar];
	NSArray *expected			= @[ BRSSource.all, [BRSSource folder:@""], [BRSSource folder:work], [BRSSource tag:@"дім"] ];
	XCTAssertEqualObjects(s.sources, expected); // no Recently Deleted while it is empty
	XCTAssertEqual([s countOfSource:BRSSource.all], 3u);
	XCTAssertEqual([s countOfSource:[BRSSource folder:@""]], 2u);
	XCTAssertEqual([s countOfSource:[BRSSource folder:work]], 1u);
	XCTAssertEqual([s countOfSource:BRSSource.trash], (NSUInteger)NSNotFound);
	XCTAssertEqualObjects([s titleOfSource:[BRSSource folder:work]], @"Робота");
	XCTAssertEqualObjects([s titleOfSource:[BRSSource tag:@"дім"]], @"#дім");
	XCTAssertEqualObjects([s titleOfSource:[BRSSource folder:@""]], NSLocalizedStringFromTable(@"Notes", @"Sidebar", nil));
	// the folders; the tags under their header row
	UICollectionView *cv = s.collectionView;
	XCTAssertEqual(cv.numberOfSections, 2);
	XCTAssertEqual([cv numberOfItemsInSection:0], 3);
	XCTAssertEqual([cv numberOfItemsInSection:1], 2);
	XCTAssertEqualObjects(s.selectedSource, BRSSource.all);
	XCTAssertEqualObjects(selectedRowOf(s), BRSSource.all);

	// a note goes to the trash: Recently Deleted shows (last of the folders), the counts follow
	NSString *one = [self note:@"three" in:nil];
	[_lib trashNote:one error:NULL];
	[self spin];
	XCTAssertEqualObjects(s.sources[3], BRSSource.trash);
	XCTAssertEqual([s countOfSource:BRSSource.trash], 1u);
	XCTAssertEqual([s countOfSource:BRSSource.all], 3u);
	XCTAssertEqual(_told.count, 0u);

	// the rows tell VoiceOver and the UI tests what they are
	s.view.frame = CGRectMake(0, 0, 320, 800);
	[cv layoutIfNeeded];
	UICollectionViewCell *cell = [cv cellForItemAtIndexPath:pathOf(s, [BRSSource folder:work])];
	XCTAssertEqualObjects(cell.accessibilityIdentifier, ([@"source.folder." stringByAppendingString:work]));
	XCTAssertEqualObjects(cell.accessibilityLabel, @"Робота");
	XCTAssertEqualObjects(cell.accessibilityValue, @"1");
}

- (void)testSelectionTellsTheDelegateAndIsRestored {
	NSString *work				= [_lib createFolderNamed:@"Робота" error:NULL];
	BRSSidebarViewController *s = [self makeSidebar];
	tap(s, [BRSSource folder:work]);
	XCTAssertEqualObjects(_told, @[ [BRSSource folder:work] ]);
	XCTAssertEqualObjects(s.selectedSource, [BRSSource folder:work]);

	// the next launch starts there
	BRSSidebarViewController *again = [[BRSSidebarViewController alloc] initWithLibrary:_lib defaults:_defaults];
	XCTAssertEqualObjects(again.selectedSource, [BRSSource folder:work]);

	// selectSource: is quiet
	[s selectSource:BRSSource.all];
	XCTAssertEqual(_told.count, 1u);
	XCTAssertEqualObjects(selectedRowOf(s), BRSSource.all);

	// a tag's case does not matter: the core matches them whatever the case
	[self note:@"x #Дім" in:nil];
	[self spin];
	[s selectSource:[BRSSource tag:@"дім"]];
	[s reload];
	XCTAssertEqual(_told.count, 1u);
	XCTAssertEqual(s.selectedSource.kind, BRSSourceTag);
	XCTAssertEqual([s.selectedSource.value caseInsensitiveCompare:@"дім"], NSOrderedSame);
}

// collapsed (iPhone), the folders are a list of their own: a row is selected only on the way to its notes
- (void)testCompactSelectsNoRow {
	BRSSidebarViewController *s = [self makeSidebar];
	XCTAssertEqualObjects(selectedRowOf(s), BRSSource.all);
	s.compact = YES;
	XCTAssertNil(selectedRowOf(s));
	XCTAssertEqualObjects(s.selectedSource, BRSSource.all);
	s.compact = NO;
	XCTAssertEqualObjects(selectedRowOf(s), BRSSource.all);
}

- (void)testRestoreFallsBackWhenTheSourceIsGone {
	NSString *work				= [_lib createFolderNamed:@"Робота" error:NULL];
	BRSSidebarViewController *s = [self makeSidebar];
	[s selectSource:[BRSSource folder:work]];
	XCTAssertTrue([_lib deleteFolder:work error:NULL]);
	XCTAssertEqualObjects([[BRSSidebarViewController alloc] initWithLibrary:_lib defaults:_defaults].selectedSource, BRSSource.all);

	// an empty Recently Deleted is not restored either
	[s selectSource:BRSSource.trash];
	XCTAssertEqualObjects([[BRSSidebarViewController alloc] initWithLibrary:_lib defaults:_defaults].selectedSource, BRSSource.all);
}

- (void)testDeletedFolderFallsBackToAllNotes {
	NSString *work				= [_lib createFolderNamed:@"Робота" error:NULL];
	NSString *note				= [self note:@"in work" in:work];
	BRSSidebarViewController *s = [self makeSidebar];
	[s selectSource:[BRSSource folder:work]];
	// deleted elsewhere (another device): the change event does it
	XCTAssertTrue([_lib deleteFolder:work error:NULL]);
	[self spin];
	XCTAssertEqualObjects(s.selectedSource, BRSSource.all);
	XCTAssertEqualObjects(_told, @[ BRSSource.all ]);
	XCTAssertFalse([s.sources containsObject:[BRSSource folder:work]]);
	// its notes went to Recently Deleted
	XCTAssertTrue([_lib noteWithID:note].trashed);
	XCTAssertEqual([s countOfSource:BRSSource.trash], 1u);
	XCTAssertEqualObjects(selectedRowOf(s), BRSSource.all);
}

- (void)testTagThatLeavesItsLastNoteFallsBack {
	NSString *note				= [self note:@"plan #дім" in:nil];
	BRSSidebarViewController *s = [self makeSidebar];
	[s selectSource:[BRSSource tag:@"дім"]];
	XCTAssertTrue([_lib trashNote:note error:NULL]);
	[self spin];
	XCTAssertFalse([s.sources containsObject:[BRSSource tag:@"дім"]]);
	XCTAssertEqualObjects(s.selectedSource, BRSSource.all);
	XCTAssertEqualObjects(_told, @[ BRSSource.all ]);
	// no tags, no Tags section
	XCTAssertEqual(s.collectionView.numberOfSections, 1);
}

- (void)testEmptyTrashStaysWhileSelected {
	NSString *note = [self note:@"gone soon" in:nil];
	[_lib trashNote:note error:NULL];
	BRSSidebarViewController *s = [self makeSidebar];
	tap(s, BRSSource.trash);
	XCTAssertTrue([_lib purgeNote:note error:NULL]);
	[self spin];
	XCTAssertEqualObjects(s.selectedSource, BRSSource.trash);
	XCTAssertEqual([s countOfSource:BRSSource.trash], 0u);
	XCTAssertEqualObjects(_told, @[ BRSSource.trash ]);
	// once left, it goes
	tap(s, BRSSource.all);
	XCTAssertFalse([s.sources containsObject:BRSSource.trash]);
	XCTAssertEqualObjects(selectedRowOf(s), BRSSource.all);
}

- (void)testNewFolderHasAUniqueNameAndIsSelected {
	BRSSidebarViewController *s = [self makeSidebar];
	NSString *base				= NSLocalizedStringFromTable(@"New Folder", @"Sidebar", nil);
	XCTAssertEqualObjects(s.unusedFolderName, base);
	NSError *error = nil;
	NSString *a	   = [s createFolderNamed:nil error:&error];
	XCTAssertNotNil(a, @"%@", error);
	XCTAssertEqualObjects(s.unusedFolderName, ([NSString stringWithFormat:@"%@ 2", base]));
	NSString *b = [s createFolderNamed:nil error:&error];
	XCTAssertNotNil(b, @"%@", error);
	XCTAssertEqualObjects([s titleOfSource:[BRSSource folder:a]], base);
	XCTAssertEqualObjects([s titleOfSource:[BRSSource folder:b]], ([NSString stringWithFormat:@"%@ 2", base]));
	XCTAssertEqualObjects(s.selectedSource, [BRSSource folder:b]);
	XCTAssertEqualObjects(_told, (@[ [BRSSource folder:a], [BRSSource folder:b] ]));
	XCTAssertEqualObjects(selectedRowOf(s), [BRSSource folder:b]);

	// a name of its own; a taken one (whatever the case) is a conflict
	NSString *c = [s createFolderNamed:@"Книги" error:&error];
	XCTAssertEqualObjects([s titleOfSource:[BRSSource folder:c]], @"Книги");
	XCTAssertNil([s createFolderNamed:@"книги" error:&error]);
	XCTAssertEqual(error.code, BRS_ERR_CONFLICT);

	// collapsed (iPhone) the new folder shows up among the others, not opened
	s.compact	= YES;
	NSString *d = [s createFolderNamed:@"Дім" error:&error];
	XCTAssertNotNil(d, @"%@", error);
	XCTAssertTrue([s.sources containsObject:[BRSSource folder:d]]);
	XCTAssertEqualObjects(s.selectedSource, [BRSSource folder:c]);
	XCTAssertEqual(_told.count, 3u);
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

	// the default folder, All Notes and the tags have no Rename or Delete (menu or swipe)
	XCTAssertEqual([s menuForSource:[BRSSource folder:@""]].children.count, 1u);
	XCTAssertEqual([s menuForSource:BRSSource.all].children.count, 1u);
	XCTAssertNil([s swipeActionsAt:pathOf(s, [BRSSource folder:@""])]);
	XCTAssertNil([s swipeActionsAt:pathOf(s, BRSSource.all)]);
	UIMenu *menu = [s menuForSource:[BRSSource folder:work]];
	XCTAssertEqual(menu.children.count, 2u); // New Folder; Rename, Delete
	XCTAssertEqual(((UIMenu *)menu.children[1]).children.count, 2u);
	UISwipeActionsConfiguration *swipe = [s swipeActionsAt:pathOf(s, [BRSSource folder:work])];
	XCTAssertEqual(swipe.actions.count, 2u);
	XCTAssertEqual(swipe.actions[0].style, UIContextualActionStyleDestructive);
	XCTAssertFalse(swipe.performsFirstActionWithFullSwipe); // a folder needs the confirmation
}

- (void)testDeleteFolder {
	NSString *work				= [_lib createFolderNamed:@"Робота" error:NULL];
	NSString *note				= [self note:@"in work" in:work];
	BRSSidebarViewController *s = [self makeSidebar];
	tap(s, [BRSSource folder:work]);
	NSError *error = nil;
	XCTAssertTrue([s deleteFolder:work error:&error], @"%@", error);
	XCTAssertFalse([s.sources containsObject:[BRSSource folder:work]]);
	XCTAssertEqualObjects(s.selectedSource, BRSSource.all);
	XCTAssertEqualObjects(_told, (@[ [BRSSource folder:work], BRSSource.all ]));
	XCTAssertTrue([_lib noteWithID:note].trashed);
	XCTAssertEqual([s countOfSource:BRSSource.trash], 1u);
}

- (void)testMoveFolder {
	NSString *a					= [_lib createFolderNamed:@"A" error:NULL];
	NSString *b					= [_lib createFolderNamed:@"B" error:NULL];
	NSString *c					= [_lib createFolderNamed:@"C" error:NULL];
	BRSSidebarViewController *s = [self makeSidebar];
	XCTAssertTrue([s moveFolder:c before:a error:NULL]);
	NSArray *expected = @[ BRSSource.all, [BRSSource folder:@""], [BRSSource folder:c], [BRSSource folder:a], [BRSSource folder:b] ];
	XCTAssertEqualObjects(s.sources, expected);
	XCTAssertTrue([s moveFolder:c before:nil error:NULL]);
	expected = @[ BRSSource.all, [BRSSource folder:@""], [BRSSource folder:a], [BRSSource folder:b], [BRSSource folder:c] ];
	XCTAssertEqualObjects(s.sources, expected);

	// a drag in edit mode stays among the user's folders: not above Notes, not below them
	UICollectionView *cv		   = s.collectionView;
	id<UICollectionViewDelegate> d = cv.delegate;
	NSIndexPath *from			   = pathOf(s, [BRSSource folder:b]);
	NSIndexPath *top			   = [d collectionView:cv
			targetIndexPathForMoveOfItemFromOriginalIndexPath:from
										   atCurrentIndexPath:from
										  toProposedIndexPath:[NSIndexPath indexPathForItem:0 inSection:0]];
	XCTAssertEqualObjects(top, pathOf(s, [BRSSource folder:a]));
	NSIndexPath *tags = [d collectionView:cv
			targetIndexPathForMoveOfItemFromOriginalIndexPath:from
										   atCurrentIndexPath:from
										  toProposedIndexPath:[NSIndexPath indexPathForItem:0 inSection:1]];
	XCTAssertEqualObjects(tags, pathOf(s, [BRSSource folder:c]));
}

@end
