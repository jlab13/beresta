#import "Sidebar/BRSSidebarViewController.h"

#import "App/BRSActions.h"
#import "Sync/BRSSettingsViewController.h"
#import "Sync/BRSSyncStatusItem.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sidebar", nil)

// the selected source: {kind, value} (as on the Mac)
static NSString *const sourceKey = @"BRSSidebarSource";

typedef NS_ENUM(NSInteger, BRSSidebarSection) {
	BRSSidebarSectionFolders,
	BRSSidebarSectionTags,
};

// the item of the Tags section's header row (the rows are BRSSource)
static NSString *const tagsHeader = @"header.tags";


/* ==== rows ==== */

@interface BRSSidebarRow : NSObject
@property(copy) BRSSource *source;
@property(copy) NSString *title;
@property NSUInteger count;
@end

@implementation BRSSidebarRow
+ (instancetype)source:(BRSSource *)source title:(NSString *)title count:(NSUInteger)count {
	BRSSidebarRow *r = [[self alloc] init];
	r.source		 = source;
	r.title			 = title;
	r.count			 = count;
	return r;
}
@end

// the default folder cannot be renamed, moved or deleted
static BOOL isUserFolder(id item) {
	if (![item isKindOfClass:BRSSource.class])
		return NO;
	BRSSource *source = item;
	return source.kind == BRSSourceFolder && source.value.length > 0;
}

static BRSSource *_Nullable sourceFromPlist(NSDictionary *d) {
	if (![d isKindOfClass:NSDictionary.class])
		return nil;
	NSNumber *kind	= d[@"kind"];
	NSString *value = d[@"value"];
	if (![kind isKindOfClass:NSNumber.class] || ![value isKindOfClass:NSString.class])
		return nil;
	switch (kind.integerValue) {
	case BRSSourceAll:
		return BRSSource.all;
	case BRSSourceFolder:
		return [BRSSource folder:value];
	case BRSSourceTag:
		return value.length ? [BRSSource tag:value] : nil;
	case BRSSourceTrash:
		return BRSSource.trash;
	}
	return nil;
}


/* ==== the controller ==== */

@interface BRSSidebarViewController () <UICollectionViewDelegate, UITextFieldDelegate, BRSActions>
@end

@implementation BRSSidebarViewController {
	BRSLibrary *_library;
	NSUserDefaults *_defaults;
	UICollectionViewDiffableDataSource<NSNumber *, NSObject *> *_dataSource;
	NSArray<BRSSource *> *_folderRows, *_tagRows;
	NSDictionary<BRSSource *, BRSSidebarRow *> *_rows;
	NSUInteger _allCount, _trashCount;
	BOOL _tagsCollapsed; // for as long as the app runs (docs/ui.md §3.1)
	UIBarButtonItem *_newFolder, *_compose, *_settings;
	BRSSyncStatusItem *_syncStatus;
	__weak UIAlertAction *_saveAction; // the alert's Save: only with a name
}

- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults {
	if (!(self = [super initWithNibName:nil bundle:nil]))
		return nil;
	_library  = library;
	_defaults = defaults;
	[self rebuild];
	// the window hands the source to the list right after init: restore it now
	BRSSource *saved = sourceFromPlist([defaults dictionaryForKey:sourceKey]);
	BRSSidebarRow *r = saved ? [self rowOfSource:saved] : nil;
	_selectedSource	 = r ? r.source : BRSSource.all;
	[self rebuild]; // an empty Recently Deleted while it is selected
	self.title = T(@"Folders");
	[NSNotificationCenter.defaultCenter addObserver:self
										   selector:@selector(libraryDidChange:)
											   name:BRSLibraryDidChangeNotification
											 object:library];
	return self;
}

- (void)dealloc {
	[NSNotificationCenter.defaultCenter removeObserver:self];
}

- (void)loadView {
	_collectionView							= [[UICollectionView alloc] initWithFrame:CGRectZero collectionViewLayout:[self makeLayout]];
	_collectionView.delegate				= self;
	_collectionView.accessibilityIdentifier = @"sidebar";
	_collectionView.accessibilityLabel		= T(@"Folders");
	self.view								= _collectionView;

	__weak typeof(self) weak								  = self;
	UICollectionViewCellRegistration *cells					  = [UICollectionViewCellRegistration
			registrationWithCellClass:UICollectionViewListCell.class
				 configurationHandler:^(UICollectionViewListCell *cell, NSIndexPath *ip, BRSSource *source) {
				   [weak configureCell:cell source:source];
				 }];
	UICollectionViewCellRegistration *header				  = [UICollectionViewCellRegistration
			registrationWithCellClass:UICollectionViewListCell.class
				 configurationHandler:^(UICollectionViewListCell *cell, NSIndexPath *ip, NSString *item) {
				   UIListContentConfiguration *c				= [UIListContentConfiguration headerConfiguration];
				   c.text										= T(@"Tags");
				   cell.contentConfiguration					= c;
				   UICellAccessoryOutlineDisclosure *disclosure = [[UICellAccessoryOutlineDisclosure alloc] init];
				   disclosure.style								= UICellAccessoryOutlineDisclosureStyleHeader;
				   cell.accessories								= @[ disclosure ];
				   cell.accessibilityIdentifier					= tagsHeader;
				   cell.accessibilityTraits |= UIAccessibilityTraitHeader;
				 }];
	_dataSource												  = [[UICollectionViewDiffableDataSource alloc]
			initWithCollectionView:_collectionView
					  cellProvider:^UICollectionViewCell *(UICollectionView *cv, NSIndexPath *ip, NSObject *item) {
						if ([item isKindOfClass:BRSSource.class])
							return [cv dequeueConfiguredReusableCellWithRegistration:cells forIndexPath:ip item:item];
						return [cv dequeueConfiguredReusableCellWithRegistration:header forIndexPath:ip item:item];
					  }];
	_dataSource.sectionSnapshotHandlers.willExpandItemHandler = ^(NSObject *item) {
	  [weak setTagsCollapsed:NO];
	};
	_dataSource.sectionSnapshotHandlers.willCollapseItemHandler = ^(NSObject *item) {
	  [weak setTagsCollapsed:YES];
	};
	_dataSource.reorderingHandlers.canReorderItemHandler = ^BOOL(NSObject *item) {
	  return isUserFolder(item);
	};
	_dataSource.reorderingHandlers.didReorderHandler = ^(NSDiffableDataSourceTransaction *transaction) {
	  [weak didReorder:transaction];
	};

	_newFolder									= [[UIBarButtonItem alloc] initWithImage:[UIImage systemImageNamed:@"folder.badge.plus"]
																				   style:UIBarButtonItemStylePlain
																				  target:self
																				  action:@selector(newFolder:)];
	_newFolder.accessibilityLabel				= T(@"New Folder");
	_newFolder.accessibilityIdentifier			= @"newFolder";
	_compose									= [[UIBarButtonItem alloc] initWithImage:[UIImage systemImageNamed:@"square.and.pencil"]
																				   style:UIBarButtonItemStylePlain
																				  target:self
																				  action:@selector(compose:)];
	_compose.accessibilityLabel					= T(@"New Note");
	_compose.accessibilityIdentifier			= @"sidebarNewNote";
	_settings									= [[UIBarButtonItem alloc] initWithImage:[UIImage systemImageNamed:@"gearshape"]
																				   style:UIBarButtonItemStylePlain
																				  target:self
																				  action:@selector(showSettings:)];
	_settings.accessibilityLabel				= NSLocalizedStringFromTable(@"Settings", @"Sync", nil);
	_settings.accessibilityIdentifier			= @"settings";
	__weak typeof(self) weakSelf				= self;
	_syncStatus									= [[BRSSyncStatusItem alloc] initWithSync:_syncController
																				   action:^{
													 [weakSelf showSettings:nil];
																				   }];
	self.navigationItem.rightBarButtonItems		= @[ self.editButtonItem, _settings ];
	self.editButtonItem.accessibilityIdentifier = @"editFolders";
	[self updateToolbar];
	[self applySnapshot];
}

- (void)setTagsCollapsed:(BOOL)collapsed {
	_tagsCollapsed = collapsed;
}

- (void)viewDidAppear:(BOOL)animated {
	[super viewDidAppear:animated];
	// from the list, a note just deleted: a shake still brings it back
	if (_trashUndo.canUndo && _compact)
		[self becomeFirstResponder];
}

- (BOOL)canBecomeFirstResponder {
	return YES;
}

- (void)viewWillAppear:(BOOL)animated {
	[super viewWillAppear:animated];
	[self.navigationController setToolbarHidden:NO animated:animated];
	if (!_compact)
		return;
	// back from the notes on iPhone: the row fades out as the list goes
	NSArray<NSIndexPath *> *selected			 = _collectionView.indexPathsForSelectedItems;
	id<UIViewControllerTransitionCoordinator> tc = self.transitionCoordinator;
	if (!tc) {
		for (NSIndexPath *ip in selected)
			[_collectionView deselectItemAtIndexPath:ip animated:animated];
		return;
	}
	[tc
			animateAlongsideTransition:^(id<UIViewControllerTransitionCoordinatorContext> c) {
			  for (NSIndexPath *ip in selected)
				  [self->_collectionView deselectItemAtIndexPath:ip animated:YES];
			}
			completion:^(id<UIViewControllerTransitionCoordinatorContext> c) {
			  if (c.isCancelled)
				  for (NSIndexPath *ip in selected)
					  [self->_collectionView selectItemAtIndexPath:ip animated:NO scrollPosition:UICollectionViewScrollPositionNone];
			}];
}

- (void)setCompact:(BOOL)compact {
	if (_compact == compact)
		return;
	_compact = compact;
	if (!self.isViewLoaded)
		return;
	// the look of a sidebar or of an inset list: a layout of the other appearance and new cells
	[_collectionView setCollectionViewLayout:[self makeLayout] animated:NO];
	NSDiffableDataSourceSnapshot *snap = _dataSource.snapshot;
	[snap reconfigureItemsWithIdentifiers:snap.itemIdentifiers];
	[_dataSource applySnapshot:snap animatingDifferences:NO];
	[self updateToolbar];
	[self showSelection];
}

- (void)updateToolbar {
	if (!_newFolder)
		return;
	// collapsed, the folders are a screen of their own: New Note there too, as in Notes; the state
	// of sync between, as Mail's "Updated Just Now"
	UIBarButtonItem *flex = UIBarButtonItem.flexibleSpaceItem;
	self.toolbarItems	  = _compact ? @[ _newFolder, flex, _syncStatus, UIBarButtonItem.flexibleSpaceItem, _compose ]
									 : @[ _newFolder, flex, _syncStatus, UIBarButtonItem.flexibleSpaceItem ];
}

- (void)setSyncController:(BRSSyncController *)sync {
	_syncController	 = sync;
	_syncStatus.sync = sync;
}

- (IBAction)showSettings:(id)sender {
	if (self.isEditing)
		[self setEditing:NO animated:YES];
	[BRSSettingsViewController showFrom:self.splitViewController ?: self library:_library sync:_syncController page:BRSSettingsPageMain];
}


/* ==== the layout and the rows ==== */

- (UICollectionViewLayout *)makeLayout {
	__weak typeof(self) weak = self;
	return [[UICollectionViewCompositionalLayout alloc]
			initWithSectionProvider:^NSCollectionLayoutSection *(NSInteger section, id<NSCollectionLayoutEnvironment> env) {
			  return [weak layoutSection:section environment:env];
			}];
}

- (NSCollectionLayoutSection *)layoutSection:(NSInteger)section environment:(id<NSCollectionLayoutEnvironment>)env {
	UICollectionLayoutListConfiguration *list = [[UICollectionLayoutListConfiguration alloc]
			initWithAppearance:_compact ? UICollectionLayoutListAppearanceInsetGrouped : UICollectionLayoutListAppearanceSidebar];
	NSArray<NSNumber *> *sections			  = _dataSource.snapshot.sectionIdentifiers;
	BOOL tags = (NSUInteger)section < sections.count && sections[(NSUInteger)section].integerValue == BRSSidebarSectionTags;
	// the tags under a header row that folds them, as the sections of Notes fold
	list.headerMode			 = tags ? UICollectionLayoutListHeaderModeFirstItemInSection : UICollectionLayoutListHeaderModeNone;
	__weak typeof(self) weak = self;
	list.trailingSwipeActionsConfigurationProvider = ^UISwipeActionsConfiguration *(NSIndexPath *ip) {
	  return [weak swipeActionsAt:ip];
	};
	return [NSCollectionLayoutSection sectionWithListConfiguration:list layoutEnvironment:env];
}

static NSString *symbolOf(BRSSource *source) {
	switch (source.kind) {
	case BRSSourceAll:
		return @"note.text";
	case BRSSourceFolder:
		return @"folder";
	case BRSSourceTag:
		return @"number";
	case BRSSourceTrash:
		return @"trash";
	}
	return @"questionmark";
}

// stable names for UI tests, whatever the language
static NSString *identifierOf(BRSSource *source) {
	switch (source.kind) {
	case BRSSourceAll:
		return @"source.all";
	case BRSSourceFolder:
		return source.value.length ? [@"source.folder." stringByAppendingString:source.value] : @"source.notes";
	case BRSSourceTag:
		return [@"source.tag." stringByAppendingString:source.value ?: @""];
	case BRSSourceTrash:
		return @"source.trash";
	}
	return @"source";
}

- (void)configureCell:(UICollectionViewListCell *)cell source:(BRSSource *)source {
	BRSSidebarRow *row = _rows[source];
	if (!row)
		return;
	// the configuration of the layout's appearance: a sidebar row or an inset list's
	UIListContentConfiguration *c = [cell defaultContentConfiguration];
	c.text						  = row.title;
	c.image						  = [UIImage systemImageNamed:symbolOf(source)];
	cell.contentConfiguration	  = c;
	NSMutableArray *accessories	  = [NSMutableArray array];
	NSString *count				  = row.count ? [NSString localizedStringWithFormat:@"%lu", (unsigned long)row.count] : nil;
	if (count) {
		UICellAccessoryLabel *label				= [[UICellAccessoryLabel alloc] initWithText:count];
		label.adjustsFontForContentSizeCategory = YES;
		[accessories addObject:label];
	}
	if (isUserFolder(source)) {
		[accessories addObject:[[UICellAccessoryDelete alloc] init]];
		[accessories addObject:[[UICellAccessoryReorder alloc] init]];
	}
	if (_compact) {
		UICellAccessoryDisclosureIndicator *chevron = [[UICellAccessoryDisclosureIndicator alloc] init];
		chevron.displayedState						= UICellAccessoryDisplayedWhenNotEditing;
		[accessories addObject:chevron];
	}
	cell.accessories			 = accessories;
	cell.accessibilityIdentifier = identifierOf(source);
	cell.accessibilityLabel		 = row.title;
	cell.accessibilityValue		 = count;
}


/* ==== reading the library ==== */

- (void)libraryDidChange:(NSNotification *)note {
	NSDictionary *info = note.userInfo;
	BOOL changed	   = [info[BRSChangedFoldersKey] count] || [info[BRSTagsChangedKey] boolValue] || [info[BRSGoneNotesKey] count];
	// typing changes notes every second: reload only when a count moved
	if (!changed && [info[BRSChangedNotesKey] count])
		changed = [_library noteCountForQuery:nil] != _allCount ||
				  [_library noteCountForQuery:[BRSSource.trash queryWithOrder:BRSNoteOrderUpdated]] != _trashCount;
	if (changed)
		[self reload];
}

// reads the folders, tags and counts (the view is not touched)
- (void)rebuild {
	_allCount				  = [_library noteCountForQuery:nil];
	_trashCount				  = [_library noteCountForQuery:[BRSSource.trash queryWithOrder:BRSNoteOrderUpdated]];
	NSMutableDictionary *rows = [NSMutableDictionary dictionary];
	NSMutableArray *folders = [NSMutableArray array], *tags = [NSMutableArray array];
	void (^add)(NSMutableArray *, BRSSidebarRow *) = ^(NSMutableArray *to, BRSSidebarRow *r) {
	  rows[r.source] = r;
	  [to addObject:r.source];
	};
	add(folders, [BRSSidebarRow source:BRSSource.all title:T(@"All Notes") count:_allCount]);
	for (BRSFolder *f in [_library folders])
		add(folders, [BRSSidebarRow source:[BRSSource folder:f.folderID] title:f.isDefault ? T(@"Notes") : f.name count:f.noteCount]);
	// an empty Recently Deleted stays while selected, not to pull the ground from under the user
	if (_trashCount || _selectedSource.kind == BRSSourceTrash)
		add(folders, [BRSSidebarRow source:BRSSource.trash title:T(@"Recently Deleted") count:_trashCount]);
	for (BRSTag *t in [_library tags])
		add(tags, [BRSSidebarRow source:[BRSSource tag:t.name] title:[@"#" stringByAppendingString:t.name] count:t.noteCount]);
	_rows		= rows;
	_folderRows = folders;
	_tagRows	= tags;
}

// the row of a source; tags match as the core matches them, whatever the case
- (nullable BRSSidebarRow *)rowOfSource:(BRSSource *)source {
	BRSSidebarRow *r = _rows[source];
	if (r || source.kind != BRSSourceTag)
		return r;
	for (BRSSource *s in _tagRows)
		if ([s.value caseInsensitiveCompare:source.value] == NSOrderedSame)
			return _rows[s];
	return nil;
}

- (NSArray<BRSSource *> *)sources {
	return [_folderRows arrayByAddingObjectsFromArray:_tagRows];
}

- (NSString *)titleOfSource:(BRSSource *)source {
	return [self rowOfSource:source].title;
}

- (NSUInteger)countOfSource:(BRSSource *)source {
	BRSSidebarRow *r = [self rowOfSource:source];
	return r ? r.count : NSNotFound;
}

- (void)save {
	[_defaults setObject:@{@"kind" : @(_selectedSource.kind), @"value" : _selectedSource.value ?: @""} forKey:sourceKey];
}

- (void)reload {
	[self rebuild];
	BRSSidebarRow *selected = [self rowOfSource:_selectedSource];
	if (!selected) {
		// the folder was deleted (here or on another device), the tag left its last note
		_selectedSource = BRSSource.all;
		[self save];
		[self rebuild];
	} else
		_selectedSource = selected.source;
	[self applySnapshot];
	if (!selected)
		[self.delegate sidebar:self didSelectSource:_selectedSource];
}

- (void)applySnapshot {
	if (!_dataSource)
		return;
	BOOL animated					   = self.viewIfLoaded.window != nil;
	NSDiffableDataSourceSnapshot *full = _dataSource.snapshot;
	if (!_tagRows.count && [full indexOfSectionIdentifier:@(BRSSidebarSectionTags)] != NSNotFound) {
		[full deleteSectionsWithIdentifiers:@[ @(BRSSidebarSectionTags) ]];
		[_dataSource applySnapshot:full animatingDifferences:animated];
	}
	NSDiffableDataSourceSectionSnapshot *folders = [[NSDiffableDataSourceSectionSnapshot alloc] init];
	[folders appendItems:_folderRows];
	[_dataSource applySnapshot:folders toSection:@(BRSSidebarSectionFolders) animatingDifferences:animated];
	if (_tagRows.count) {
		NSDiffableDataSourceSectionSnapshot *tags = [[NSDiffableDataSourceSectionSnapshot alloc] init];
		[tags appendItems:@[ tagsHeader ]];
		[tags appendItems:_tagRows intoParentItem:tagsHeader];
		if (!_tagsCollapsed)
			[tags expandItems:@[ tagsHeader ]];
		[_dataSource applySnapshot:tags toSection:@(BRSSidebarSectionTags) animatingDifferences:animated];
	}
	// the titles and counts of the rows that stay
	full = _dataSource.snapshot;
	[full reconfigureItemsWithIdentifiers:full.itemIdentifiers];
	[_dataSource applySnapshot:full animatingDifferences:NO];
	[self showSelection];
}


/* ==== selection ==== */

- (void)selectSource:(BRSSource *)source {
	BOOL trash		= _selectedSource.kind == BRSSourceTrash || source.kind == BRSSourceTrash;
	_selectedSource = [source copy];
	[self save];
	if (trash && !_trashCount) {
		[self rebuild];
		[self applySnapshot];
	} else
		[self showSelection];
}

// a sidebar keeps its row selected; collapsed (iPhone) a row is selected only on the way to its notes
- (void)showSelection {
	if (!_dataSource || _collectionView.isEditing)
		return;
	NSIndexPath *ip = _compact ? nil : [_dataSource indexPathForItemIdentifier:_selectedSource];
	for (NSIndexPath *p in _collectionView.indexPathsForSelectedItems)
		if (![p isEqual:ip] && (!_compact || !self.viewIfLoaded.window))
			[_collectionView deselectItemAtIndexPath:p animated:NO];
	if (ip && ![_collectionView.indexPathsForSelectedItems containsObject:ip])
		[_collectionView selectItemAtIndexPath:ip animated:NO scrollPosition:UICollectionViewScrollPositionNone];
}

// the focus comes to the sidebar (⌘1) on the selected source
- (NSIndexPath *)indexPathForPreferredFocusedViewInCollectionView:(UICollectionView *)cv {
	return [_dataSource indexPathForItemIdentifier:_selectedSource];
}

- (BOOL)collectionView:(UICollectionView *)cv shouldSelectItemAtIndexPath:(NSIndexPath *)ip {
	return [[_dataSource itemIdentifierForIndexPath:ip] isKindOfClass:BRSSource.class];
}

- (void)collectionView:(UICollectionView *)cv didSelectItemAtIndexPath:(NSIndexPath *)ip {
	BRSSource *source = (BRSSource *)[_dataSource itemIdentifierForIndexPath:ip];
	if (![source isKindOfClass:BRSSource.class])
		return;
	BOOL fromTrash	= _selectedSource.kind == BRSSourceTrash && source.kind != BRSSourceTrash;
	_selectedSource = source;
	[self save];
	[self.delegate sidebar:self didSelectSource:source];
	if (fromTrash && !_trashCount) {
		// the empty Recently Deleted was there only while selected
		[self rebuild];
		[self applySnapshot];
	}
}

- (void)setEditing:(BOOL)editing animated:(BOOL)animated {
	[super setEditing:editing animated:animated];
	_collectionView.editing = editing;
	if (!editing)
		[self showSelection];
}


/* ==== folders ==== */

- (NSString *)unusedFolderName {
	NSMutableSet *taken = [NSMutableSet set];
	for (BRSFolder *f in [_library folders])
		[taken addObject:f.name.lowercaseString];
	NSString *base = T(@"New Folder"), *name = base;
	for (NSUInteger i = 2; [taken containsObject:name.lowercaseString]; i++)
		name = [NSString stringWithFormat:@"%@ %lu", base, (unsigned long)i];
	return name;
}

- (NSString *)createFolderNamed:(NSString *)name error:(NSError **)error {
	NSString *folderID = [_library createFolderNamed:name.length ? name : [self unusedFolderName] error:error];
	if (!folderID)
		return nil;
	if (_compact) {
		// a screen of folders (iPhone): the new one shows up among them, as in Notes
		[self reload];
		return folderID;
	}
	_selectedSource = [BRSSource folder:folderID];
	[self save];
	[self reload];
	[self.delegate sidebar:self didSelectSource:_selectedSource];
	return folderID;
}

- (BOOL)renameFolder:(NSString *)folderID to:(NSString *)name error:(NSError **)error {
	if (![_library renameFolder:folderID to:name error:error])
		return NO;
	[self reload];
	return YES;
}

- (BOOL)deleteFolder:(NSString *)folderID error:(NSError **)error {
	if (![_library deleteFolder:folderID error:error])
		return NO;
	[self reload];
	return YES;
}

- (BOOL)moveFolder:(NSString *)folderID before:(NSString *)before error:(NSError **)error {
	if (![_library moveFolder:folderID before:before error:error])
		return NO;
	[self reload];
	return YES;
}

// a folder dragged in edit mode: where it landed among the user's folders
- (void)didReorder:(NSDiffableDataSourceTransaction *)transaction {
	BRSSource *moved = nil;
	for (NSOrderedCollectionChange *change in transaction.difference.insertions)
		if (isUserFolder(change.object))
			moved = change.object;
	if (!moved)
		return;
	NSMutableArray<BRSSource *> *order = [NSMutableArray array];
	for (NSObject *item in [transaction.finalSnapshot itemIdentifiersInSectionWithIdentifier:@(BRSSidebarSectionFolders)])
		if (isUserFolder(item))
			[order addObject:(BRSSource *)item];
	NSUInteger at	 = [order indexOfObject:moved];
	BRSSource *after = at + 1 < order.count ? order[at + 1] : nil;
	NSError *error	 = nil;
	if (![self moveFolder:moved.value before:after.value error:&error]) {
		[self reload];
		[self showError:error then:nil];
	}
}

// the user's folders stay between Notes (always first) and Recently Deleted
- (NSIndexPath *)collectionView:(UICollectionView *)cv
		targetIndexPathForMoveOfItemFromOriginalIndexPath:(NSIndexPath *)from
									   atCurrentIndexPath:(NSIndexPath *)current
									  toProposedIndexPath:(NSIndexPath *)proposed {
	NSInteger first = NSNotFound, last = NSNotFound;
	for (NSUInteger i = 0; i < _folderRows.count; i++)
		if (isUserFolder(_folderRows[i])) {
			first = first == NSNotFound ? (NSInteger)i : first;
			last  = (NSInteger)i;
		}
	if (first == NSNotFound)
		return from;
	NSInteger section = [_dataSource.snapshot indexOfSectionIdentifier:@(BRSSidebarSectionFolders)];
	NSInteger item	  = proposed.section == section ? MIN(MAX(proposed.item, first), last) : proposed.section > section ? last : first;
	return [NSIndexPath indexPathForItem:item inSection:section];
}


/* ==== alerts ==== */

// presents over whatever is presented once nothing is on its way in or out: an alert's action
// runs while its alert goes away, and UIKit drops a presentation made then
static void presentWhenFree(UIViewController *from, UIViewController *vc, NSUInteger tries) {
	if (!from.viewIfLoaded.window)
		return;
	UIViewController *top = from;
	while (top.presentedViewController)
		top = top.presentedViewController;
	if ((top.isBeingDismissed || top.isBeingPresented) && tries) {
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.1 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
		  presentWhenFree(from, vc, tries - 1);
		});
		return;
	}
	[top presentViewController:vc animated:YES completion:nil];
}

- (void)present:(UIAlertController *)alert {
	presentWhenFree(self.viewIfLoaded.window ? self : self.splitViewController, alert, 20);
}

- (void)showError:(nullable NSError *)error then:(void (^_Nullable)(void))done {
	UIAlertController *alert;
	if (error.code == BRS_ERR_CONFLICT)
		alert = [UIAlertController alertControllerWithTitle:T(@"A folder with this name already exists.")
													message:T(@"Please choose a different name.")
											 preferredStyle:UIAlertControllerStyleAlert];
	else
		alert = [UIAlertController alertControllerWithTitle:error.localizedDescription ?: T(@"The folder could not be changed.")
													message:nil
											 preferredStyle:UIAlertControllerStyleAlert];
	[alert addAction:[UIAlertAction actionWithTitle:T(@"OK")
											  style:UIAlertActionStyleDefault
											handler:^(UIAlertAction *a) {
											  if (done)
												  done();
											}]];
	[self present:alert];
}

static NSString *trimmed(NSString *s) { return [s ?: @"" stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet]; }

// an alert with the name in a text field (all of it selected) and Cancel / Save
- (UIAlertController *)nameAlertTitled:(NSString *)title
							   message:(nullable NSString *)message
								  name:(NSString *)name
								  save:(void (^)(NSString *name))save {
	UIAlertController *alert = [UIAlertController alertControllerWithTitle:title
																   message:message
															preferredStyle:UIAlertControllerStyleAlert];
	__weak typeof(self) weak = self;
	// the field itself: by the time Save runs, its alert may be gone
	__block UITextField *nameField = nil;
	[alert addTextFieldWithConfigurationHandler:^(UITextField *field) {
	  nameField							  = field;
	  field.text						  = name;
	  field.placeholder					  = T(@"Name");
	  field.clearButtonMode				  = UITextFieldViewModeWhileEditing;
	  field.autocapitalizationType		  = UITextAutocapitalizationTypeSentences;
	  field.returnKeyType				  = UIReturnKeyDone;
	  field.enablesReturnKeyAutomatically = YES;
	  field.accessibilityIdentifier		  = @"folderName";
	  field.delegate					  = weak;
	  [field addTarget:weak action:@selector(nameChanged:) forControlEvents:UIControlEventEditingChanged];
	}];
	[alert addAction:[UIAlertAction actionWithTitle:T(@"Cancel") style:UIAlertActionStyleCancel handler:nil]];
	UIAlertAction *ok = [UIAlertAction actionWithTitle:T(@"Save")
												 style:UIAlertActionStyleDefault
											   handler:^(UIAlertAction *a) {
												 save(trimmed(nameField.text));
											   }];
	ok.enabled		  = trimmed(name).length > 0;
	[alert addAction:ok];
	alert.preferredAction = ok;
	_saveAction			  = ok;
	return alert;
}

- (void)nameChanged:(UITextField *)field {
	_saveAction.enabled = trimmed(field.text).length > 0;
}

- (void)textFieldDidBeginEditing:(UITextField *)field {
	// the whole name, ready to be typed over (after the field has placed its caret)
	dispatch_async(dispatch_get_main_queue(), ^{
	  [field selectAll:nil];
	});
}

- (void)askForNewFolderNamed:(NSString *)name {
	__weak typeof(self) weak = self;
	[self present:[self nameAlertTitled:T(@"New Folder")
								message:T(@"Enter a name for this folder.")
								   name:name ?: [self unusedFolderName]
								   save:^(NSString *typed) {
									 NSError *error = nil;
									 if (typed.length && ![weak createFolderNamed:typed error:&error])
										 [weak showError:error
													then:^{
													  [weak askForNewFolderNamed:typed];
													}];
								   }]];
}

- (void)askToRenameFolder:(NSString *)folderID name:(NSString *)name {
	BRSSidebarRow *row = [self rowOfSource:[BRSSource folder:folderID]];
	if (!row || !isUserFolder(row.source))
		return;
	NSString *old			 = row.title;
	__weak typeof(self) weak = self;
	[self present:[self nameAlertTitled:T(@"Rename Folder")
								message:nil
								   name:name ?: old
								   save:^(NSString *typed) {
									 NSError *error = nil;
									 // an empty or the same name changes nothing
									 if (typed.length && ![typed isEqualToString:old] &&
											 ![weak renameFolder:folderID to:typed error:&error])
										 [weak showError:error
													then:^{
													  [weak askToRenameFolder:folderID name:typed];
													}];
								   }]];
}

- (void)askToDeleteFolder:(NSString *)folderID {
	BRSSidebarRow *row = [self rowOfSource:[BRSSource folder:folderID]];
	if (!row || !isUserFolder(row.source))
		return;
	UIAlertController *alert =
			[UIAlertController alertControllerWithTitle:[NSString stringWithFormat:T(@"Delete the folder “%@”?"), row.title]
												message:row.count ? T(@"Its notes will be moved to Recently Deleted.") : nil
										 preferredStyle:UIAlertControllerStyleAlert];
	__weak typeof(self) weak = self;
	[alert addAction:[UIAlertAction actionWithTitle:T(@"Delete")
											  style:UIAlertActionStyleDestructive
											handler:^(UIAlertAction *a) {
											  NSError *error = nil;
											  if (![weak deleteFolder:folderID error:&error])
												  [weak showError:error then:nil];
											}]];
	[alert addAction:[UIAlertAction actionWithTitle:T(@"Cancel") style:UIAlertActionStyleCancel handler:nil]];
	[self present:alert];
}


/* ==== actions, swipe actions and context menus ==== */

- (IBAction)newFolder:(id)sender {
	if (self.isEditing)
		[self setEditing:NO animated:YES];
	[self askForNewFolderNamed:nil];
}

// New Note is the window's: it opens the note
- (void)compose:(id)sender {
	id target = [self targetForAction:@selector(newNote:) withSender:sender];
	[target newNote:sender];
}

- (nullable UISwipeActionsConfiguration *)swipeActionsAt:(NSIndexPath *)ip {
	NSObject *item = [_dataSource itemIdentifierForIndexPath:ip];
	if (!isUserFolder(item))
		return nil;
	NSString *folderID			   = ((BRSSource *)item).value;
	__weak typeof(self) weak	   = self;
	UIContextualAction *delete	   = [UIContextualAction contextualActionWithStyle:UIContextualActionStyleDestructive
																			 title:T(@"Delete")
																		   handler:^(UIContextualAction *a, UIView *v, void (^done)(BOOL)) {
																		 [weak askToDeleteFolder:folderID];
																		 done(NO); // the row stays until the confirmation
																		   }];
	delete.image				   = [UIImage systemImageNamed:@"trash.fill"];
	UIContextualAction *rename	   = [UIContextualAction contextualActionWithStyle:UIContextualActionStyleNormal
																			 title:T(@"Rename")
																		   handler:^(UIContextualAction *a, UIView *v, void (^done)(BOOL)) {
																		 [weak askToRenameFolder:folderID name:nil];
																		 done(YES);
																		   }];
	rename.image				   = [UIImage systemImageNamed:@"pencil"];
	rename.backgroundColor		   = UIColor.systemIndigoColor;
	UISwipeActionsConfiguration *c = [UISwipeActionsConfiguration configurationWithActions:@[ delete, rename ]];
	c.performsFirstActionWithFullSwipe = NO; // a folder is not deleted by a swipe alone
	return c;
}

- (UIMenu *)menuForSource:(BRSSource *)source {
	__weak typeof(self) weak = self;
	UIAction *create		 = [UIAction actionWithTitle:T(@"New Folder")
												   image:[UIImage systemImageNamed:@"folder.badge.plus"]
											  identifier:nil
												 handler:^(UIAction *a) {
										   [weak newFolder:a];
												 }];
	if (!isUserFolder(source))
		return [UIMenu menuWithChildren:@[ create ]];
	NSString *folderID = source.value;
	UIAction *rename   = [UIAction actionWithTitle:T(@"Rename Folder")
											 image:[UIImage systemImageNamed:@"pencil"]
										identifier:nil
										   handler:^(UIAction *a) {
										   [weak askToRenameFolder:folderID name:nil];
										   }];
	UIAction *delete   = [UIAction actionWithTitle:T(@"Delete Folder")
											 image:[UIImage systemImageNamed:@"trash"]
										identifier:nil
										   handler:^(UIAction *a) {
										   [weak askToDeleteFolder:folderID];
										   }];
	delete.attributes  = UIMenuElementAttributesDestructive;
	return [UIMenu menuWithChildren:@[
		[UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline children:@[ create ]],
		[UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline children:@[ rename, delete ]],
	]];
}

- (nullable UIContextMenuConfiguration *)collectionView:(UICollectionView *)cv
		   contextMenuConfigurationForItemsAtIndexPaths:(NSArray<NSIndexPath *> *)paths
												  point:(CGPoint)point {
	if (cv.isEditing)
		return nil;
	NSObject *item			 = paths.count == 1 ? [_dataSource itemIdentifierForIndexPath:paths.firstObject] : nil;
	BRSSource *source		 = [item isKindOfClass:BRSSource.class] ? (BRSSource *)item : nil;
	__weak typeof(self) weak = self;
	return [UIContextMenuConfiguration configurationWithIdentifier:nil
												   previewProvider:nil
													actionProvider:^UIMenu *(NSArray<UIMenuElement *> *suggested) {
													  return [weak menuForSource:source];
													}];
}

- (BOOL)canPerformAction:(SEL)action withSender:(id)sender {
	if (action == @selector(newFolder:))
		return YES;
	return [super canPerformAction:action withSender:sender];
}

@end
