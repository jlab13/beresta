#import "NoteList/BRSNoteListViewController.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#import "App/BRSActions.h"
#import "App/BRSWindows.h"
#import "NoteList/BRSNoteCell.h"

#define T(s) NSLocalizedStringFromTable(s, @"NoteList", nil)

NSString *const BRSNotePasteboardType = @"net.jlab13.beresta.note";

static NSString *const orderKey = @"BRSNoteListOrder";
// rows are read a page at a time (docs/api.md §6); the next page is read this many rows before
// the list scrolls to the end of the ones read
static const NSUInteger pageSize = 100, pageAhead = 20;
static const NSUInteger searchLimit = 200;
static const CGFloat thumbSide		= 48;

static NSString *const pinnedSection = @"pinned";
static NSString *const notesSection	 = @"notes";


@interface BRSNoteListViewController () <UICollectionViewDelegate, UICollectionViewDragDelegate, UISearchResultsUpdating,
		UIDocumentPickerDelegate, BRSActions>
@end

@implementation BRSNoteListViewController {
	BRSLibrary *_library;
	NSUserDefaults *_defaults;
	UICollectionViewDiffableDataSource<NSString *, NSString *> *_dataSource;
	UISearchController *_search;

	NSUInteger _count;									// the notes of the source, or the search results
	NSMutableArray<BRSNote *> *_notes;					// the rows read: whole pages from the top
	NSMutableDictionary<NSString *, NSNumber *> *_rows; // note id -> its index in _notes
	NSUInteger _pages;									// pages read
	BOOL _exhausted;									// the last page read was short
	NSUInteger _pinned;									// the pinned notes at the top of _notes
	BOOL _showsInfo;									// the third line: the folder
	NSDictionary<NSString *, NSString *> *_folderNames;

	NSInteger _selectedIndex; // where the selected note is; -1: not in the list
	BRSNote *_selectedNote;	  // as last seen: did it leave the list, or only stop matching?
	NSString *_shownID;		  // what the delegate was last told
	BOOL _reloadPending, _loadPending;
	NSCache<NSString *, id> *_thumbs; // attachment id -> UIImage, NSNull while it has not arrived

	UIBarButtonItem *_compose, *_more, *_countItem, *_editMove, *_editDelete;
	UILabel *_countLabel;
	BOOL _searchOnAppear; // the search was asked for while the list was off screen (iPhone)
	CGRect _keyboard;	  // the on-screen keyboard's frame, as last told (screen); null: none
}

- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults {
	if (!(self = [super initWithNibName:nil bundle:nil]))
		return nil;
	_library		   = library;
	_defaults		   = defaults;
	_source			   = BRSSource.all;
	_notes			   = [NSMutableArray array];
	_rows			   = [NSMutableDictionary dictionary];
	_selectedIndex	   = -1;
	NSInteger order	   = [defaults integerForKey:orderKey];
	_order			   = order == BRSNoteOrderCreated || order == BRSNoteOrderTitle ? order : BRSNoteOrderUpdated;
	_thumbs			   = [[NSCache alloc] init];
	_thumbs.countLimit = 500;
	_keyboard		   = CGRectNull;
	[self fetchPages:1];
	self.title = self.sourceTitle;
	[NSNotificationCenter.defaultCenter addObserver:self
										   selector:@selector(libraryDidChange:)
											   name:BRSLibraryDidChangeNotification
											 object:library];
	[NSNotificationCenter.defaultCenter addObserver:self
										   selector:@selector(keyboardWillChangeFrame:)
											   name:UIKeyboardWillChangeFrameNotification
											 object:nil];
	return self;
}

- (void)dealloc {
	[NSNotificationCenter.defaultCenter removeObserver:self];
}

- (void)loadView {
	__weak typeof(self) weak							 = self;
	UICollectionViewCompositionalLayout *layout			 = [[UICollectionViewCompositionalLayout alloc]
			initWithSectionProvider:^NSCollectionLayoutSection *(NSInteger section, id<NSCollectionLayoutEnvironment> env) {
			  return [weak layoutSection:section environment:env];
			}];
	_collectionView										 = [[UICollectionView alloc] initWithFrame:CGRectZero collectionViewLayout:layout];
	_collectionView.delegate							 = self;
	_collectionView.allowsMultipleSelectionDuringEditing = YES;
	_collectionView.accessibilityIdentifier				 = @"notelist";
	_collectionView.accessibilityLabel					 = T(@"Notes");
	_collectionView.keyboardDismissMode					 = UIScrollViewKeyboardDismissModeOnDrag;
	// it bounces as the system's lists do: a drag hides the keyboard even when the rows fit
	_collectionView.alwaysBounceVertical  = YES;
	_collectionView.selectionFollowsFocus = _keepsSelection;
	// a row dragged to the side of the screen opens the note in a window of its own (iPad), into
	// another app it is its Markdown. -BRSNoteDrag NO: none (the UI tests: under a row's menu the
	// drag's lift stays pending, which XCUIAutomation waits a minute for at every step)
	if (![_defaults objectForKey:@"BRSNoteDrag"] || [_defaults boolForKey:@"BRSNoteDrag"])
		_collectionView.dragDelegate = self;
	self.view = _collectionView;

	UICollectionViewCellRegistration *cells			   = [UICollectionViewCellRegistration
			registrationWithCellClass:UICollectionViewListCell.class
				 configurationHandler:^(UICollectionViewListCell *cell, NSIndexPath *ip, NSString *noteID) {
				   [weak configureCell:cell noteID:noteID];
				 }];
	UICollectionViewSupplementaryRegistration *headers = [UICollectionViewSupplementaryRegistration
			registrationWithSupplementaryClass:UICollectionViewListCell.class
								   elementKind:UICollectionElementKindSectionHeader
						  configurationHandler:^(UICollectionViewListCell *cell, NSString *kind, NSIndexPath *ip) {
							[weak configureHeader:cell section:ip.section];
						  }];
	_dataSource										   = [[UICollectionViewDiffableDataSource alloc]
			initWithCollectionView:_collectionView
					  cellProvider:^UICollectionViewCell *(UICollectionView *cv, NSIndexPath *ip, NSString *noteID) {
						return [cv dequeueConfiguredReusableCellWithRegistration:cells forIndexPath:ip item:noteID];
					  }];
	_dataSource.supplementaryViewProvider = ^UICollectionReusableView *(UICollectionView *cv, NSString *kind, NSIndexPath *ip) {
	  return [cv dequeueConfiguredReusableSupplementaryViewWithRegistration:headers forIndexPath:ip];
	};

	_search													  = [[UISearchController alloc] initWithSearchResultsController:nil];
	_search.searchResultsUpdater							  = self;
	_search.obscuresBackgroundDuringPresentation			  = NO;
	_search.searchBar.placeholder							  = T(@"Search");
	_search.searchBar.searchTextField.accessibilityIdentifier = @"search";
	self.navigationItem.searchController					  = _search;
	// always there under the title, as in Notes
	self.navigationItem.hidesSearchBarWhenScrolling = NO;
	self.definesPresentationContext					= YES;

	[self makeBarItems];
	[self applySnapshot];
	[self updateBars];
}

- (void)viewWillAppear:(BOOL)animated {
	[super viewWillAppear:animated];
	[self.navigationController setToolbarHidden:!self.showsToolbar animated:animated];
	// back from the note on iPhone: its row fades out as the editor goes, as in every list of iOS
	if (_keepsSelection || self.isEditing)
		return;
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

- (void)viewIsAppearing:(BOOL)animated {
	[super viewIsAppearing:animated];
	// the keyboard may have come or gone while the list was off screen (under a note on iPhone)
	[self fitAboveKeyboard];
}

- (void)viewDidAppear:(BOOL)animated {
	[super viewDidAppear:animated];
	// collapsed, the list shows instead of the note: the note is closed, as in Notes
	if (!_keepsSelection && _selectedNoteID && self.splitViewController.isCollapsed)
		[self select:nil note:nil index:-1 scroll:NO open:NO];
	if (_searchOnAppear)
		[self beginSearch];
	// back in the list: a shake is for the deletion again
	else if (self.trashUndo.canUndo && !_search.searchBar.searchTextField.isFirstResponder)
		[self becomeFirstResponder];
}

// after a deletion the list takes the focus, so that a shake or ⌘Z finds the window's undo
- (BOOL)canBecomeFirstResponder {
	return YES;
}


/* ==== the keyboard ==== */

// the on-screen keyboard (the search's, or on iPad the editor's beside the list) covers the bottom
// of the list: its rows scroll up above it, as in Notes (a view controller that is not a
// UICollectionViewController gets no keyboard avoidance of its own)
- (void)keyboardWillChangeFrame:(NSNotification *)note {
	NSValue *end = note.userInfo[UIKeyboardFrameEndUserInfoKey];
	_keyboard	 = end ? end.CGRectValue : CGRectNull;
	[self fitAboveKeyboard];
}

- (void)fitAboveKeyboard {
	UIScreen *screen = _collectionView.window.windowScene.screen;
	if (!screen)
		return; // again when it shows
	CGFloat cover = 0;
	if (!CGRectIsNull(_keyboard) && !CGRectIsEmpty(_keyboard)) {
		// in the collection view's bounds, which move with the scroll, as the keyboard's frame does
		const CGRect keyboard = [_collectionView convertRect:_keyboard fromCoordinateSpace:screen.coordinateSpace];
		const CGRect bounds	  = _collectionView.bounds;
		if (CGRectIntersectsRect(bounds, keyboard))
			cover = MAX(0, CGRectGetMaxY(bounds) - CGRectGetMinY(keyboard) - _collectionView.safeAreaInsets.bottom);
	}
	UIEdgeInsets insets = _collectionView.contentInset;
	if (insets.bottom == cover)
		return;
	insets.bottom								  = cover;
	_collectionView.contentInset				  = insets;
	UIEdgeInsets bars							  = _collectionView.verticalScrollIndicatorInsets;
	bars.bottom									  = cover;
	_collectionView.verticalScrollIndicatorInsets = bars;
}


/* ==== the layout ==== */

- (NSCollectionLayoutSection *)layoutSection:(NSInteger)section environment:(id<NSCollectionLayoutEnvironment>)env {
	UICollectionLayoutListConfiguration *list =
			[[UICollectionLayoutListConfiguration alloc] initWithAppearance:UICollectionLayoutListAppearanceInsetGrouped];
	// headers only to tell the pinned notes from the others
	list.headerMode								  = [_dataSource.snapshot indexOfSectionIdentifier:pinnedSection] != NSNotFound
															? UICollectionLayoutListHeaderModeSupplementary
															: UICollectionLayoutListHeaderModeNone;
	__weak typeof(self) weak					  = self;
	list.leadingSwipeActionsConfigurationProvider = ^UISwipeActionsConfiguration *(NSIndexPath *ip) {
	  return [weak leadingSwipeActionsAt:ip];
	};
	list.trailingSwipeActionsConfigurationProvider = ^UISwipeActionsConfiguration *(NSIndexPath *ip) {
	  return [weak trailingSwipeActionsAt:ip];
	};
	return [NSCollectionLayoutSection sectionWithListConfiguration:list layoutEnvironment:env];
}

- (void)configureHeader:(UICollectionViewListCell *)cell section:(NSInteger)section {
	NSArray<NSString *> *sections = _dataSource.snapshot.sectionIdentifiers;
	NSString *ident				  = (NSUInteger)section < sections.count ? sections[(NSUInteger)section] : notesSection;
	UIListContentConfiguration *c = [UIListContentConfiguration prominentInsetGroupedHeaderConfiguration];
	c.text						  = [ident isEqualToString:pinnedSection] ? T(@"Pinned") : T(@"Notes");
	cell.contentConfiguration	  = c;
	cell.accessibilityTraits |= UIAccessibilityTraitHeader;
}

static BOOL sameColor(UIColor *a, UIColor *b, UITraitCollection *traits) {
	CGFloat c[2][4];
	if (!a || !b || ![[a resolvedColorWithTraitCollection:traits] getRed:&c[0][0] green:&c[0][1] blue:&c[0][2] alpha:&c[0][3]] ||
			![[b resolvedColorWithTraitCollection:traits] getRed:&c[1][0] green:&c[1][1] blue:&c[1][2] alpha:&c[1][3]])
		return NO;
	return fabs(c[0][0] - c[1][0]) + fabs(c[0][1] - c[1][1]) + fabs(c[0][2] - c[1][2]) + fabs(c[0][3] - c[1][3]) < 0.05;
}

// white text on the tint of a focused selection, the system's text on its grey (BRSNoteContentConfiguration.inverted)
static void invertOnTint(UICollectionViewCell *cell, UICellConfigurationState *state) {
	BRSNoteContentConfiguration *c = [(BRSNoteContentConfiguration *)cell.contentConfiguration copy];
	UIBackgroundConfiguration *bg  = [cell.defaultBackgroundConfiguration updatedConfigurationForState:state];
	BOOL inverted = (state.isSelected || state.isHighlighted) && !state.isEditing &&
					sameColor([bg resolvedBackgroundColorForTintColor:cell.tintColor], cell.tintColor, cell.traitCollection);
	if ([c isKindOfClass:BRSNoteContentConfiguration.class] && c.inverted != inverted) {
		c.inverted				  = inverted;
		cell.contentConfiguration = c;
	}
}

- (void)configureCell:(UICollectionViewListCell *)cell noteID:(NSString *)noteID {
	NSNumber *row = _rows[noteID];
	BRSNote *note = row ? _notes[row.unsignedIntegerValue] : nil;
	if (!note)
		return;
	BRSNoteContentConfiguration *c = [[BRSNoteContentConfiguration alloc] init];
	c.title						   = note.title.length ? note.title : T(@"New Note");
	c.tasks = note.tasksTotal
					  ? [NSString localizedStringWithFormat:@"%lu/%lu", (unsigned long)note.tasksDone, (unsigned long)note.tasksTotal]
					  : nil;
	// sorted by creation, the list shows when each note was made
	NSDate *date = _order == BRSNoteOrderCreated && !self.searching ? note.created : note.updated;
	c.date		 = date ? [BRSNoteListViewController stringForDate:date now:[NSDate date]] : @"";
	c.snippet	 = note.snippet.length ? note.snippet : T(@"No additional text");
	c.search	 = self.searching;
	if (note.trashed && note.trashedAt) {
		c.info		 = [BRSNoteListViewController daysLeftForTrashedAt:note.trashedAt now:[NSDate date]];
		c.infoSymbol = @"trash";
	} else if (_showsInfo) {
		c.info		 = _folderNames[note.folderID] ?: T(@"Notes");
		c.infoSymbol = @"folder";
	}
	c.thumbnail				  = note.firstImageID ? [self thumbnailOf:note.firstImageID] : nil;
	cell.contentConfiguration = c;
	cell.accessories		  = @[ [[UICellAccessoryMultiselect alloc] init] ];
	// a reconfigured row keeps the colours of its state
	invertOnTint(cell, cell.configurationState);
	cell.configurationUpdateHandler = ^(UICollectionViewCell *cell, UICellConfigurationState *state) {
	  invertOnTint(cell, state);
	};

	// VoiceOver reads the title, then the rest; the tests find a row by its title
	cell.accessibilityIdentifier = [@"note." stringByAppendingString:noteID];
	cell.accessibilityLabel		 = c.title;
	NSMutableArray *value		 = [NSMutableArray array];
	if (note.pinned && !note.trashed)
		[value addObject:T(@"Pinned")];
	[value addObject:c.date];
	NSString *snippet = [[c.snippet stringByReplacingOccurrencesOfString:@"\x02"
															  withString:@""] stringByReplacingOccurrencesOfString:@"\x03" withString:@""];
	[value addObject:snippet];
	if (c.info)
		[value addObject:c.info];
	if (c.tasks)
		[value addObject:c.tasks];
	cell.accessibilityValue = [value componentsJoinedByString:@", "];
}


/* ==== the rows ==== */

- (BOOL)searching {
	return _searchQuery.length > 0;
}

// counts the notes and reads the first pages again (or searches)
- (void)fetchPages:(NSUInteger)pages {
	[_notes removeAllObjects];
	[_rows removeAllObjects];
	_exhausted = NO;
	if (self.searching) {
		[self addNotes:[_library searchNotes:_searchQuery limit:searchLimit]];
		_count	   = _notes.count;
		_pages	   = 0;
		_exhausted = YES;
	} else {
		_count = [_library noteCountForQuery:[_source queryWithOrder:_order]];
		_pages = 0;
		while (_pages < MAX(pages, 1u) && [self readPage])
			;
	}
	// a folder's list needs no folder on its rows
	_showsInfo				   = self.searching || _source.kind != BRSSourceFolder;
	NSMutableDictionary *names = [NSMutableDictionary dictionary];
	for (BRSFolder *f in [_library folders])
		names[f.folderID] = f.isDefault ? T(@"Notes") : f.name;
	_folderNames = names;
	[self countPinned];
}

// the next page; NO when there is none
- (BOOL)readPage {
	if (_exhausted || self.searching)
		return NO;
	NSArray<BRSNote *> *page = [_library notesForQuery:[_source queryWithOrder:_order] limit:pageSize offset:_pages * pageSize];
	_pages++;
	[self addNotes:page];
	if (page.count < pageSize)
		_exhausted = YES;
	// the count may be older than the pages (a change between the reads): the next reload mends it
	_count = MAX(_count, _notes.count);
	return page.count > 0;
}

- (void)addNotes:(NSArray<BRSNote *> *)notes {
	for (BRSNote *n in notes) {
		// a note that moved between two reads comes twice: a diffable data source takes each once
		if (_rows[n.noteID])
			continue;
		_rows[n.noteID] = @(_notes.count);
		[_notes addObject:n];
	}
}

// the core lists the pinned notes first, but neither in the trash nor in a search
- (void)countPinned {
	_pinned = 0;
	if (self.searching || _source.kind == BRSSourceTrash)
		return;
	while (_pinned < _notes.count && _notes[_pinned].pinned)
		_pinned++;
}

- (NSUInteger)numberOfNotes {
	return _count;
}

- (NSUInteger)numberOfLoadedNotes {
	return _notes.count;
}

- (NSUInteger)numberOfPinnedNotes {
	return _pinned;
}

// reads pages up to index; YES if it read any
- (BOOL)loadThrough:(NSUInteger)index {
	BOOL read = NO;
	while (index >= _notes.count && [self readPage])
		read = YES;
	if (read)
		[self countPinned];
	return read;
}

- (BRSNote *)noteAtIndex:(NSUInteger)index {
	if (index >= _count)
		return nil;
	if ([self loadThrough:index])
		[self applySnapshot];
	return index < _notes.count ? _notes[index] : nil;
}

// the note's index, reading more pages until it is found; -1: not in the list
- (NSInteger)findNote:(NSString *)noteID {
	NSNumber *row = _rows[noteID];
	while (!row && [self readPage])
		row = _rows[noteID];
	[self countPinned];
	return row ? row.integerValue : -1;
}

- (void)applySnapshot {
	if (!_dataSource)
		return;
	NSMutableArray *pinned = [NSMutableArray array], *rest = [NSMutableArray array];
	for (NSUInteger i = 0; i < _notes.count; i++)
		[i < _pinned ? pinned : rest addObject:_notes[i].noteID];
	NSDiffableDataSourceSnapshot<NSString *, NSString *> *snap = [[NSDiffableDataSourceSnapshot alloc] init];
	if (pinned.count) {
		[snap appendSectionsWithIdentifiers:@[ pinnedSection ]];
		[snap appendItemsWithIdentifiers:pinned];
	}
	if (rest.count || !pinned.count) {
		[snap appendSectionsWithIdentifiers:@[ notesSection ]];
		[snap appendItemsWithIdentifiers:rest];
	}
	// the rows themselves change (title, date, snippet) along with their order
	[snap reconfigureItemsWithIdentifiers:snap.itemIdentifiers];
	BOOL sectionsChanged = ![snap.sectionIdentifiers isEqualToArray:_dataSource.snapshot.sectionIdentifiers];
	[_dataSource applySnapshot:snap animatingDifferences:self.viewIfLoaded.window != nil];
	// the headers come and go with the pinned section
	if (sectionsChanged)
		[_collectionView.collectionViewLayout invalidateLayout];
	[self showSelectionScroll:NO];
	// now, not at the next layout: the tests read it
	[self updateContentUnavailableConfigurationUsingState:self.contentUnavailableConfigurationState];
	[self updateCount];
}

- (void)collectionView:(UICollectionView *)cv willDisplayCell:(UICollectionViewCell *)cell forItemAtIndexPath:(NSIndexPath *)ip {
	// near the end of the rows read: the next page, after this pass of layout
	NSNumber *row = _rows[[_dataSource itemIdentifierForIndexPath:ip] ?: @""];
	if (!row || _exhausted || _loadPending || row.unsignedIntegerValue + pageAhead < _notes.count)
		return;
	_loadPending						   = YES;
	__weak BRSNoteListViewController *weak = self;
	dispatch_async(dispatch_get_main_queue(), ^{
	  BRSNoteListViewController *strong = weak;
	  if (!strong)
		  return;
	  strong->_loadPending = NO;
	  if ([strong loadThrough:strong->_notes.count])
		  [strong applySnapshot];
	});
}


/* ==== selection and reloading ==== */

// the selection is now noteID (at index; -1: not in the list); the delegate hears of a change
- (void)select:(nullable NSString *)noteID note:(nullable BRSNote *)note index:(NSInteger)index scroll:(BOOL)scroll open:(BOOL)open {
	_selectedNoteID = [noteID copy];
	_selectedNote	= note;
	_selectedIndex	= index;
	[self showSelectionScroll:scroll];
	if (!open && (_shownID == _selectedNoteID || [_shownID isEqualToString:_selectedNoteID]))
		return;
	_shownID = [_selectedNoteID copy];
	[self.delegate noteList:self didSelectNote:_selectedNoteID open:open];
}

- (void)showSelectionScroll:(BOOL)scroll {
	if (!_dataSource || _collectionView.isEditing)
		return;
	NSIndexPath *ip = _selectedNoteID ? [_dataSource indexPathForItemIdentifier:_selectedNoteID] : nil;
	for (NSIndexPath *p in _collectionView.indexPathsForSelectedItems)
		if (![p isEqual:ip])
			[_collectionView deselectItemAtIndexPath:p animated:NO];
	// collapsed, a row is selected only on its way to the editor (by the tap itself)
	if (!ip || !_keepsSelection)
		return;
	if (![_collectionView.indexPathsForSelectedItems containsObject:ip])
		[_collectionView selectItemAtIndexPath:ip animated:NO scrollPosition:UICollectionViewScrollPositionNone];
	if (scroll && self.viewIfLoaded.window) {
		UICollectionViewLayoutAttributes *a = [_collectionView layoutAttributesForItemAtIndexPath:ip];
		CGRect visible						= UIEdgeInsetsInsetRect(_collectionView.bounds, _collectionView.adjustedContentInset);
		if (a && !CGRectContainsRect(visible, a.frame))
			[_collectionView scrollToItemAtIndexPath:ip atScrollPosition:UICollectionViewScrollPositionCenteredVertically animated:NO];
	}
}

- (NSArray<NSString *> *)selectedNoteIDs {
	if (self.isEditing) {
		NSMutableArray *ids = [NSMutableArray array];
		NSArray *paths		= [_collectionView.indexPathsForSelectedItems sortedArrayUsingSelector:@selector(compare:)];
		for (NSIndexPath *ip in paths) {
			NSString *noteID = [_dataSource itemIdentifierForIndexPath:ip];
			if (noteID)
				[ids addObject:noteID];
		}
		return ids;
	}
	return _selectedNoteID ? @[ _selectedNoteID ] : @[];
}

- (void)reload {
	_reloadPending	   = NO;
	NSString *selected = _selectedNoteID;
	BRSNote *was	   = _selectedNote;
	NSInteger wasIndex = _selectedIndex;
	NSArray *checked   = self.isEditing ? self.selectedNoteIDs : nil;
	[self fetchPages:_pages];
	self.title		 = self.sourceTitle;
	NSString *noteID = selected;
	BRSNote *note	 = nil;
	NSInteger index	 = -1;
	if (selected) {
		index = [self findNote:selected];
		if (index >= 0)
			note = _notes[(NSUInteger)index];
		else {
			BRSNote *now = [_library noteWithID:selected];
			if (now && was && now.trashed == was.trashed && [now.folderID isEqualToString:was.folderID])
				note = now; // only its text stopped matching (a search, a tag) as it is typed: it stays in the editor
			else if (_keepsSelection && _count) {
				// trashed, recovered, moved or purged: the note that took its row
				index  = MIN(MAX(wasIndex, 0), (NSInteger)_count - 1);
				note   = [self noteAtIndex:(NSUInteger)index];
				noteID = note.noteID;
			} else
				noteID = nil;
		}
	}
	[self applySnapshot];
	// the checked notes that are still there stay checked
	for (NSString *c in checked) {
		NSIndexPath *ip = [_dataSource indexPathForItemIdentifier:c];
		if (ip)
			[_collectionView selectItemAtIndexPath:ip animated:NO scrollPosition:UICollectionViewScrollPositionNone];
	}
	[self select:noteID note:note index:index scroll:NO open:NO];
	[self updateBars];
}

// the first note of the list, or none
- (void)selectFirst {
	BRSNote *first = [self noteAtIndex:0];
	[self select:first.noteID note:first index:first ? 0 : -1 scroll:YES open:NO];
}

- (void)setNeedsReload {
	if (_reloadPending)
		return;
	_reloadPending						   = YES;
	__weak BRSNoteListViewController *weak = self;
	dispatch_async(dispatch_get_main_queue(), ^{
	  BRSNoteListViewController *strong = weak;
	  if (strong && strong->_reloadPending)
		  [strong reload];
	});
}

- (void)libraryDidChange:(NSNotification *)notification {
	NSDictionary *info		   = notification.userInfo;
	NSSet<NSString *> *arrived = info[BRSChangedAttachmentsKey];
	if (arrived.count)
		[self attachmentsArrived:arrived];
	// the order changes with an edit, so the rows are read again, not patched; a folder's name is
	// the title and the third line
	if ([info[BRSChangedNotesKey] count] || [info[BRSGoneNotesKey] count] || [info[BRSChangedFoldersKey] count])
		[self setNeedsReload];
}

- (void)setSource:(BRSSource *)source {
	_source = source ? [source copy] : BRSSource.all;
	if (self.searching || _search.isActive)
		[self endSearchQuietly];
	if (self.isEditing)
		[self setEditing:NO animated:NO];
	[self fetchPages:1];
	self.title = self.sourceTitle;
	[self applySnapshot];
	if (self.isViewLoaded)
		[_collectionView setContentOffset:CGPointMake(0, -_collectionView.adjustedContentInset.top) animated:NO];
	if (_keepsSelection)
		[self selectFirst];
	else
		[self select:nil note:nil index:-1 scroll:NO open:NO];
	[self updateBars];
}

- (NSString *)sourceTitle {
	switch (_source.kind) {
	case BRSSourceAll:
		return T(@"All Notes");
	case BRSSourceFolder:
		return _source.value.length ? (_folderNames[_source.value] ?: @"") : T(@"Notes");
	case BRSSourceTag:
		return [@"#" stringByAppendingString:_source.value ?: @""];
	case BRSSourceTrash:
		return T(@"Recently Deleted");
	}
	return @"";
}

- (void)setKeepsSelection:(BOOL)keeps {
	if (_keepsSelection == keeps)
		return;
	_keepsSelection = keeps;
	// with a keyboard on iPad the arrows move the selection, as on the Mac; collapsed they would open the note
	_collectionView.selectionFollowsFocus = keeps;
	[self updateBars];
	if (keeps && !_selectedNoteID && !self.isEditing)
		[self selectFirst];
}

- (BOOL)reloadAndFindNote:(NSString *)noteID {
	[self reload];
	return [self findNote:noteID] >= 0;
}

- (void)selectNoteID:(NSString *)noteID open:(BOOL)open {
	NSInteger index = noteID ? [self findNote:noteID] : -1;
	BRSNote *note	= index >= 0 ? _notes[(NSUInteger)index] : noteID ? [_library noteWithID:noteID] : nil;
	if (index >= 0)
		[self applySnapshot]; // the pages read to find it
	[self select:noteID note:note index:index scroll:YES open:open];
}

- (void)collectionView:(UICollectionView *)cv didSelectItemAtIndexPath:(NSIndexPath *)ip {
	if (cv.isEditing) {
		[self updateBars];
		return;
	}
	NSString *noteID = [_dataSource itemIdentifierForIndexPath:ip];
	NSNumber *row	 = noteID ? _rows[noteID] : nil;
	if (!row)
		return;
	[self select:noteID note:_notes[row.unsignedIntegerValue] index:row.integerValue scroll:NO open:YES];
}

- (void)collectionView:(UICollectionView *)cv didDeselectItemAtIndexPath:(NSIndexPath *)ip {
	if (cv.isEditing)
		[self updateBars];
}

// Return on a row with the keyboard's focus: into the note (docs/ui.md §6.2); before the
// collection view, which takes it for a selection the focus has already made
- (NSArray<UIKeyCommand *> *)keyCommands {
	static NSArray<UIKeyCommand *> *keys;
	if (!keys) {
		UIKeyCommand *enter					  = [UIKeyCommand keyCommandWithInput:@"\r" modifierFlags:0 action:@selector(enterNote:)];
		enter.wantsPriorityOverSystemBehavior = YES;
		keys								  = @[ enter ];
	}
	return keys;
}

- (BOOL)rowHasFocus {
	UIFocusSystem *focus = [UIFocusSystem focusSystemForEnvironment:self];
	id<UIFocusItem> item = focus.focusedItem;
	return [item isKindOfClass:UICollectionViewCell.class] && [(UIView *)item isDescendantOfView:_collectionView];
}

- (void)enterNote:(id)sender {
	id target = [self targetForAction:@selector(focusNote:) withSender:self];
	if (target)
		[UIApplication.sharedApplication sendAction:@selector(focusNote:) to:target from:self forEvent:nil];
}

// the focus comes to the list (⌘2) on the selected row, which it keeps
- (NSIndexPath *)indexPathForPreferredFocusedViewInCollectionView:(UICollectionView *)cv {
	return _selectedNoteID ? [_dataSource indexPathForItemIdentifier:_selectedNoteID] : nil;
}

- (BOOL)canCreateNote {
	return _source.kind != BRSSourceTrash || self.searching;
}

- (NSString *)createNote {
	// a tag's note carries the tag below the title line, so it shows in the tag's list
	NSString *text	 = _source.kind == BRSSourceTag && _source.value.length ? [NSString stringWithFormat:@"\n#%@ ", _source.value] : nil;
	NSError *error	 = nil;
	NSString *noteID = [_library createNoteInFolder:_source.folderForNewNote text:text error:&error];
	if (!noteID) {
		[self showError:error];
		return nil;
	}
	if (self.isEditing)
		[self setEditing:NO animated:NO];
	[self fetchPages:MAX(_pages, 1u)];
	NSInteger index = [self findNote:noteID];
	[self applySnapshot];
	[self select:noteID note:index >= 0 ? _notes[(NSUInteger)index] : [_library noteWithID:noteID] index:index scroll:YES open:YES];
	return noteID;
}


/* ==== search ==== */

- (void)setSearchQuery:(NSString *)searchQuery {
	NSString *query = searchQuery.length ? [searchQuery copy] : nil;
	if (query == _searchQuery || [query isEqualToString:_searchQuery])
		return;
	_searchQuery = query;
	[self fetchPages:1];
	[self applySnapshot];
	// the note in the editor stays if it is in the list, else the best match (or none, collapsed)
	NSInteger index = _selectedNoteID ? [self findNote:_selectedNoteID] : -1;
	if (index >= 0)
		[self select:_selectedNoteID note:_notes[(NSUInteger)index] index:index scroll:YES open:NO];
	else if (_keepsSelection)
		[self selectFirst];
	else
		[self select:nil note:nil index:-1 scroll:NO open:NO];
	[self updateBars];
}

- (void)updateSearchResultsForSearchController:(UISearchController *)controller {
	self.searchQuery = controller.searchBar.text;
}

- (void)beginSearch {
	if (self.isEditing)
		[self setEditing:NO animated:NO];
	[self loadViewIfNeeded];
	// the field takes the caret only on screen: when the list comes back (from under a note)
	_searchOnAppear = !self.view.window;
	if (_searchOnAppear)
		return;
	_search.active					  = YES;
	__weak UISearchController *search = _search;
	dispatch_async(dispatch_get_main_queue(), ^{
	  [search.searchBar becomeFirstResponder];
	});
}

// the field cleared without listing the source on the way (a new source comes next)
- (void)endSearchQuietly {
	_searchQuery		   = nil;
	_search.searchBar.text = @"";
	_search.active		   = NO;
}

- (void)endSearch {
	_search.searchBar.text = @"";
	_search.active		   = NO;
	self.searchQuery	   = nil;
}


/* ==== the bars ==== */

- (void)makeBarItems {
	__weak typeof(self) weak = self;
	_compose = [[UIBarButtonItem alloc] initWithPrimaryAction:[UIAction actionWithTitle:T(@"New Note")
																				  image:[UIImage systemImageNamed:@"square.and.pencil"]
																			 identifier:nil
																				handler:^(UIAction *a) {
																				  [weak sendNewNote:a.sender];
																				}]];
	_compose.accessibilityIdentifier = @"newNote";

	_more						  = [[UIBarButtonItem alloc] initWithImage:[UIImage systemImageNamed:@"ellipsis"] menu:[self moreMenu]];
	_more.accessibilityLabel	  = T(@"More");
	_more.accessibilityIdentifier = @"listMenu";

	_countLabel									  = [[UILabel alloc] init];
	_countLabel.font							  = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
	_countLabel.adjustsFontForContentSizeCategory = YES;
	_countLabel.textColor						  = UIColor.secondaryLabelColor;
	_countLabel.accessibilityIdentifier			  = @"noteCount";
	_countItem									  = [[UIBarButtonItem alloc] initWithCustomView:_countLabel];
	_countItem.hidesSharedBackground			  = YES;

	_editMove							= [[UIBarButtonItem alloc] initWithTitle:T(@"Move")
																		   style:UIBarButtonItemStylePlain
																		  target:self
																		  action:@selector(moveChecked:)];
	_editMove.accessibilityIdentifier	= @"moveNotes";
	_editDelete							= [[UIBarButtonItem alloc] initWithTitle:T(@"Delete")
																		   style:UIBarButtonItemStylePlain
																		  target:self
																		  action:@selector(deleteChecked:)];
	_editDelete.accessibilityIdentifier = @"deleteNotes";
}

// New Note is the window's (docs/ui.md §7.1): it ends a search and opens the note in the editor
- (void)sendNewNote:(id)sender {
	id target = [self targetForAction:@selector(newNote:) withSender:sender];
	if (target)
		[target newNote:sender];
	else
		[self createNote];
}

// the menu of the list's "…" button: read when it opens, so it shows the order and what works now
- (UIMenu *)moreMenu {
	__weak typeof(self) weak	 = self;
	UIDeferredMenuElement *items = [UIDeferredMenuElement elementWithUncachedProvider:^(void (^completion)(NSArray<UIMenuElement *> *)) {
	  completion([weak moreMenuItems] ?: @[]);
	}];
	return [UIMenu menuWithChildren:@[ items ]];
}

- (NSArray<UIMenuElement *> *)moreMenuItems {
	__weak typeof(self) weak = self;
	UIAction *select		 = [UIAction actionWithTitle:T(@"Select Notes")
												   image:[UIImage systemImageNamed:@"checkmark.circle"]
											  identifier:nil
												 handler:^(UIAction *a) {
										   [weak setEditing:YES animated:YES];
												 }];
	if (!_count)
		select.attributes = UIMenuElementAttributesDisabled;
	struct {
		NSString *title;
		BRSNoteOrder order;
	} orders[] = {
			{T(@"Date Edited"),	  BRSNoteOrderUpdated},
			{T(@"Date Created"),  BRSNoteOrderCreated},
			{T(@"Sort by Title"), BRSNoteOrderTitle	 },
	};
	NSMutableArray *sorts = [NSMutableArray array];
	for (size_t i = 0; i < sizeof orders / sizeof orders[0]; i++) {
		BRSNoteOrder order = orders[i].order;
		UIAction *it	   = [UIAction actionWithTitle:orders[i].title
												 image:nil
											identifier:nil
											   handler:^(UIAction *a) {
										   weak.order = order;
											   }];
		it.state		   = _order == order ? UIMenuElementStateOn : UIMenuElementStateOff;
		if (self.searching)
			it.attributes = UIMenuElementAttributesDisabled; // a search has its own order
		[sorts addObject:it];
	}
	UIMenu *sort	 = [UIMenu menuWithTitle:T(@"Sort Notes By")
									   image:[UIImage systemImageNamed:@"arrow.up.arrow.down"]
								  identifier:nil
									 options:0
									children:sorts];
	sort.subtitle	 = [sorts[_order == BRSNoteOrderCreated ? 1 : _order == BRSNoteOrderTitle ? 2 : 0] title];
	UIAction *import = [UIAction actionWithTitle:T(@"Import Markdown…")
										   image:[UIImage systemImageNamed:@"square.and.arrow.down"]
									  identifier:nil
										 handler:^(UIAction *a) {
										   [weak importMarkdown:a.sender];
										 }];
	return @[
		[UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline children:@[ select ]],
		[UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline children:@[ sort ]],
		[UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline children:@[ import ]],
	];
}

- (BOOL)showsToolbar {
	return !_keepsSelection || self.isEditing;
}

- (void)updateBars {
	if (!_compose)
		return;
	_compose.enabled = self.canCreateNote;
	if (self.isEditing) {
		self.navigationItem.rightBarButtonItems = @[ self.editButtonItem ];
		BOOL trash								= _source.kind == BRSSourceTrash && !self.searching;
		_editMove.title							= trash ? T(@"Recover") : T(@"Move");
		NSUInteger n							= self.selectedNoteIDs.count;
		_editMove.enabled						= n > 0;
		_editDelete.enabled						= n > 0;
		self.toolbarItems						= @[ _editMove, UIBarButtonItem.flexibleSpaceItem, _editDelete ];
	} else if (_keepsSelection) {
		self.navigationItem.rightBarButtonItems = @[ _compose, _more ];
		self.toolbarItems						= @[];
	} else {
		self.navigationItem.rightBarButtonItems = @[ _more ];
		self.toolbarItems = @[ UIBarButtonItem.flexibleSpaceItem, _countItem, UIBarButtonItem.flexibleSpaceItem, _compose ];
	}
	if (self.navigationController.topViewController == self)
		[self.navigationController setToolbarHidden:!self.showsToolbar animated:NO];
	[self updateCount];
}

- (NSString *)countText {
	return [NSString localizedStringWithFormat:T(@"%lu notes"), (unsigned long)_count];
}

- (void)updateCount {
	_countLabel.text = self.countText;
	[_countLabel sizeToFit];
	// beside the list (iPad) the count is the title's subtitle; collapsed it is in the bottom toolbar
	self.navigationItem.subtitle = _keepsSelection ? self.countText : nil;
}

- (void)updateContentUnavailableConfigurationUsingState:(UIContentUnavailableConfigurationState *)state {
	if (_count) {
		self.contentUnavailableConfiguration = nil;
		return;
	}
	UIContentUnavailableConfiguration *c = [UIContentUnavailableConfiguration emptyConfiguration];
	c.image								 = [UIImage systemImageNamed:self.searching ? @"magnifyingglass" : @"note.text"];
	c.text								 = self.searching ? T(@"No Results") : T(@"No Notes");
	self.contentUnavailableConfiguration = c;
}

- (void)setEditing:(BOOL)editing animated:(BOOL)animated {
	if (editing == self.isEditing)
		return;
	[super setEditing:editing animated:animated];
	if (editing)
		for (NSIndexPath *ip in _collectionView.indexPathsForSelectedItems)
			[_collectionView deselectItemAtIndexPath:ip animated:NO];
	_collectionView.editing = editing;
	if (!editing)
		[self showSelectionScroll:NO];
	[self updateBars];
	[self.navigationController setToolbarHidden:!self.showsToolbar animated:animated];
}

- (void)moveChecked:(UIBarButtonItem *)sender {
	NSArray<NSString *> *ids = self.selectedNoteIDs;
	if (_source.kind == BRSSourceTrash && !self.searching) {
		[self restoreNotes:ids error:NULL];
		[self setEditing:NO animated:YES];
		return;
	}
	[self chooseFolderForNotes:ids from:sender];
}

- (void)deleteChecked:(UIBarButtonItem *)sender {
	[self deleteNotes:self.selectedNoteIDs from:sender];
}


/* ==== thumbnails ==== */

// the middle square of the image at the row's size
- (nullable UIImage *)thumbnailOf:(NSString *)attachmentID {
	id cached = [_thumbs objectForKey:attachmentID];
	if (cached)
		return cached == NSNull.null ? nil : cached;
	BRSAttachment *a = [_library attachmentWithID:attachmentID error:NULL];
	UIImage *image	 = a.thumbPath ? [UIImage imageWithContentsOfFile:a.thumbPath] : nil;
	CGSize size		 = image.size;
	if (size.width > 0 && size.height > 0) {
		CGFloat side			   = thumbSide * 1.5; // room for a larger text size
		CGFloat scale			   = side / MIN(size.width, size.height);
		CGSize drawn			   = CGSizeMake(size.width * scale, size.height * scale);
		UIGraphicsImageRenderer *r = [[UIGraphicsImageRenderer alloc] initWithSize:CGSizeMake(side, side)];
		image					   = [r imageWithActions:^(UIGraphicsImageRendererContext *ctx) {
		  [image drawInRect:CGRectMake((side - drawn.width) / 2, (side - drawn.height) / 2, drawn.width, drawn.height)];
		}];
	} else
		image = nil;
	// not arrived yet: BRSChangedAttachmentsKey brings it
	[_thumbs setObject:image ?: NSNull.null forKey:attachmentID];
	return image;
}

- (void)attachmentsArrived:(NSSet<NSString *> *)ids {
	for (NSString *a in ids)
		[_thumbs removeObjectForKey:a];
	if (!_dataSource)
		return;
	NSMutableArray *rows = [NSMutableArray array];
	for (BRSNote *n in _notes)
		if (n.firstImageID && [ids containsObject:n.firstImageID] && [_dataSource indexPathForItemIdentifier:n.noteID])
			[rows addObject:n.noteID];
	if (!rows.count)
		return;
	NSDiffableDataSourceSnapshot *snap = _dataSource.snapshot;
	[snap reconfigureItemsWithIdentifiers:rows];
	[_dataSource applySnapshot:snap animatingDifferences:NO];
}


/* ==== formatting ==== */

+ (NSString *)stringForDate:(NSDate *)date now:(NSDate *)now {
	static NSDateFormatter *time, *weekday, *day;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  time			 = [[NSDateFormatter alloc] init];
	  time.dateStyle = NSDateFormatterNoStyle;
	  time.timeStyle = NSDateFormatterShortStyle;
	  weekday		 = [[NSDateFormatter alloc] init];
	  [weekday setLocalizedDateFormatFromTemplate:@"EEEE"];
	  day			= [[NSDateFormatter alloc] init];
	  day.dateStyle = NSDateFormatterShortStyle;
	  day.timeStyle = NSDateFormatterNoStyle;
	});
	NSCalendar *calendar = NSCalendar.currentCalendar;
	if ([calendar isDate:date inSameDayAsDate:now])
		return [time stringFromDate:date];
	NSDate *today	  = [calendar startOfDayForDate:now];
	NSDate *yesterday = [calendar dateByAddingUnit:NSCalendarUnitDay value:-1 toDate:today options:0];
	NSDate *weekAgo	  = [calendar dateByAddingUnit:NSCalendarUnitDay value:-6 toDate:today options:0];
	if ([date compare:today] == NSOrderedAscending && [date compare:yesterday] != NSOrderedAscending)
		return T(@"Yesterday");
	if ([date compare:today] == NSOrderedAscending && [date compare:weekAgo] != NSOrderedAscending)
		return [weekday stringFromDate:date];
	return [day stringFromDate:date];
}

+ (NSString *)daysLeftForTrashedAt:(NSDate *)trashedAt now:(NSDate *)now {
	NSTimeInterval left = trashedAt.timeIntervalSince1970 + BRS_TRASH_DAYS * 86400.0 - now.timeIntervalSince1970;
	long days			= left <= 0 ? 0 : (long)ceil(left / 86400.0);
	return [NSString localizedStringWithFormat:T(@"%ld days left"), days];
}


/* ==== alerts and sheets ==== */

// who presents: the list if it is on screen, else the window's split view (the editor covers the
// list on iPhone, and the menu bar may still send the list an action)
- (nullable UIViewController *)presenter {
	UIViewController *vc = self.viewIfLoaded.window ? self : self.splitViewController;
	if (!vc.viewIfLoaded.window)
		return nil;
	while (vc.presentedViewController)
		vc = vc.presentedViewController;
	return vc;
}

// a popover (iPad) points at what was touched: a bar button, a row, else the list. It waits while
// something is on its way in or out: an alert's action runs while its alert goes away, and UIKit
// drops a presentation made then
- (void)present:(UIViewController *)vc from:(nullable id)source {
	[self present:vc from:source tries:20];
}

- (void)present:(UIViewController *)vc from:(nullable id)source tries:(NSUInteger)tries {
	UIViewController *presenter = [self presenter];
	if (!presenter)
		return;
	if ((presenter.isBeingDismissed || presenter.isBeingPresented) && tries) {
		__weak typeof(self) weak = self;
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.1 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
		  [weak present:vc from:source tries:tries - 1];
		});
		return;
	}
	UIPopoverPresentationController *p = vc.popoverPresentationController;
	if ([source isKindOfClass:UIBarButtonItem.class])
		p.sourceItem = source;
	else if ([source isKindOfClass:UIView.class] && [(UIView *)source window]) {
		p.sourceView = source;
		p.sourceRect = [(UIView *)source bounds];
	} else {
		p.sourceView			   = presenter.view;
		p.sourceRect			   = CGRectMake(CGRectGetMidX(presenter.view.bounds), CGRectGetMidY(presenter.view.bounds), 1, 1);
		p.permittedArrowDirections = 0;
	}
	[presenter presentViewController:vc animated:YES completion:nil];
}

- (void)showError:(nullable NSError *)error {
	UIAlertController *alert =
			[UIAlertController alertControllerWithTitle:error.localizedDescription ?: T(@"The note could not be changed.")
												message:nil
										 preferredStyle:UIAlertControllerStyleAlert];
	[alert addAction:[UIAlertAction actionWithTitle:T(@"OK") style:UIAlertActionStyleDefault handler:nil]];
	[self present:alert from:nil];
}

// the view of a row, for a popover
- (nullable UIView *)cellOfNote:(NSString *)noteID {
	NSIndexPath *ip = [_dataSource indexPathForItemIdentifier:noteID];
	return ip ? [_collectionView cellForItemAtIndexPath:ip] : nil;
}


/* ==== the note actions ==== */

- (NSArray<BRSNote *> *)notesWithIDs:(NSArray<NSString *> *)noteIDs {
	NSMutableArray *notes = [NSMutableArray array];
	for (NSString *noteID in noteIDs) {
		BRSNote *note = [_library noteWithID:noteID];
		if (note)
			[notes addObject:note];
	}
	return notes;
}

// for each note; the first error is kept
static BOOL forNotes(NSArray<BRSNote *> *notes, NSError **error, BOOL (^action)(BRSNote *note, NSError **error)) {
	NSError *first = nil;
	for (BRSNote *note in notes) {
		NSError *e = nil;
		if (!action(note, &e))
			first = first ?: e;
	}
	if (first && error)
		*error = first;
	return first == nil;
}

static BOOL allPinned(NSArray<BRSNote *> *notes) {
	NSUInteger live = 0;
	for (BRSNote *n in notes) {
		if (n.trashed)
			continue;
		live++;
		if (!n.pinned)
			return NO;
	}
	return live > 0;
}

- (BOOL)togglePinnedNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error {
	NSArray<BRSNote *> *notes = [self notesWithIDs:noteIDs];
	const BOOL pin			  = !allPinned(notes);
	BRSLibrary *lib			  = _library;
	return forNotes(notes, error, ^BOOL(BRSNote *note, NSError **e) {
	  return note.trashed || note.pinned == pin || [lib pinNote:note.noteID pinned:pin error:e];
	});
}

// the window gives its parts one; alone, a part has its own
- (BRSTrashUndo *)trashUndo {
	if (!_trashUndo)
		_trashUndo = [[BRSTrashUndo alloc] initWithLibrary:_library];
	return _trashUndo;
}

- (BOOL)trashNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error {
	return [self.trashUndo trashNotes:noteIDs error:error];
}

- (BOOL)restoreNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error {
	BRSLibrary *lib = _library;
	return forNotes([self notesWithIDs:noteIDs], error, ^BOOL(BRSNote *note, NSError **e) {
	  return !note.trashed || [lib restoreNote:note.noteID error:e];
	});
}

- (BOOL)purgeNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error {
	BRSLibrary *lib = _library;
	return forNotes([self notesWithIDs:noteIDs], error, ^BOOL(BRSNote *note, NSError **e) {
	  return !note.trashed || [lib purgeNote:note.noteID error:e];
	});
}

- (BOOL)moveNotes:(NSArray<NSString *> *)noteIDs toFolder:(NSString *)folderID error:(NSError **)error {
	BRSLibrary *lib = _library;
	return forNotes([self notesWithIDs:noteIDs], error, ^BOOL(BRSNote *note, NSError **e) {
	  return (!note.trashed || [lib restoreNote:note.noteID error:e]) && [lib moveNote:note.noteID toFolder:folderID error:e];
	});
}

- (NSArray<BRSFolder *> *)foldersToMoveNotes:(NSArray<NSString *> *)noteIDs {
	NSArray<BRSNote *> *notes = [self notesWithIDs:noteIDs];
	NSMutableArray *out		  = [NSMutableArray array];
	for (BRSFolder *f in [_library folders]) {
		// a folder is left out only when every note the item moves is in it already
		BOOL allThere = notes.count > 0;
		for (BRSNote *n in notes)
			if (n.trashed || ![f.folderID isEqualToString:n.folderID])
				allThere = NO;
		if (!allThere)
			[out addObject:f];
	}
	return out;
}

// Delete: to Recently Deleted; there, for good after a confirmation
- (void)deleteNotes:(NSArray<NSString *> *)noteIDs from:(nullable id)source {
	NSArray<BRSNote *> *notes = [self notesWithIDs:noteIDs];
	if (!notes.count)
		return;
	if (notes.lastObject.trashed) {
		[self confirmPurgeNotes:noteIDs from:source];
		return;
	}
	NSError *error = nil;
	if (![self trashNotes:noteIDs error:&error])
		[self showError:error];
	if (self.isEditing)
		[self setEditing:NO animated:YES];
}

- (void)confirmPurgeNotes:(NSArray<NSString *> *)noteIDs from:(nullable id)source {
	NSMutableArray<NSString *> *ids = [NSMutableArray array];
	BRSNote *last					= nil;
	for (BRSNote *note in [self notesWithIDs:noteIDs])
		if (note.trashed) {
			[ids addObject:note.noteID];
			last = note;
		}
	if (!ids.count)
		return;
	NSString *title = ids.count == 1
							  ? [NSString stringWithFormat:T(@"Delete “%@” permanently?"), last.title.length ? last.title : T(@"New Note")]
							  : [NSString localizedStringWithFormat:T(@"Delete %lu notes permanently?"), (unsigned long)ids.count];
	UIAlertController *alert = [UIAlertController alertControllerWithTitle:title
																   message:T(@"You can’t undo this action.")
															preferredStyle:UIAlertControllerStyleAlert];
	__weak typeof(self) weak = self;
	[alert addAction:[UIAlertAction actionWithTitle:T(@"Delete")
											  style:UIAlertActionStyleDestructive
											handler:^(UIAlertAction *a) {
											  NSError *error = nil;
											  if (![weak purgeNotes:ids error:&error])
												  [weak showError:error];
											  if (weak.isEditing)
												  [weak setEditing:NO animated:YES];
											}]];
	[alert addAction:[UIAlertAction actionWithTitle:T(@"Cancel") style:UIAlertActionStyleCancel handler:nil]];
	[self present:alert from:source];
}

// Move To from a swipe or the edit toolbar: the folders in an action sheet
- (void)chooseFolderForNotes:(NSArray<NSString *> *)noteIDs from:(nullable id)source {
	NSArray<BRSFolder *> *folders = [self foldersToMoveNotes:noteIDs];
	if (!folders.count)
		return;
	UIAlertController *sheet = [UIAlertController alertControllerWithTitle:T(@"Move To")
																   message:nil
															preferredStyle:UIAlertControllerStyleActionSheet];
	__weak typeof(self) weak = self;
	for (BRSFolder *f in folders) {
		NSString *folderID = f.folderID;
		[sheet addAction:[UIAlertAction actionWithTitle:f.isDefault ? T(@"Notes") : f.name
												  style:UIAlertActionStyleDefault
												handler:^(UIAlertAction *a) {
												  NSError *error = nil;
												  if (![weak moveNotes:noteIDs toFolder:folderID error:&error])
													  [weak showError:error];
												  if (weak.isEditing)
													  [weak setEditing:NO animated:YES];
												}]];
	}
	[sheet addAction:[UIAlertAction actionWithTitle:T(@"Cancel") style:UIAlertActionStyleCancel handler:nil]];
	[self present:sheet from:source];
}

- (void)shareNotes:(NSArray<NSString *> *)noteIDs from:(nullable id)source {
	NSError *error		   = nil;
	NSArray<NSURL *> *urls = [self exportFilesForNotes:noteIDs error:&error];
	if (!urls.count) {
		if (error)
			[self showError:error];
		return;
	}
	UIActivityViewController *share	 = [[UIActivityViewController alloc] initWithActivityItems:urls applicationActivities:nil];
	NSURL *folder					 = urls.firstObject.URLByDeletingLastPathComponent;
	share.completionWithItemsHandler = ^(UIActivityType type, BOOL completed, NSArray *items, NSError *e) {
	  [NSFileManager.defaultManager removeItemAtURL:folder error:NULL];
	};
	[self present:share from:source];
}

- (void)copyNotes:(NSArray<NSString *> *)noteIDs toPasteboard:(UIPasteboard *)pasteboard {
	NSMutableArray *items = [NSMutableArray array];
	for (BRSNote *note in [self notesWithIDs:noteIDs]) {
		NSMutableDictionary *item	= [NSMutableDictionary dictionary];
		item[BRSNotePasteboardType] = [note.noteID dataUsingEncoding:NSUTF8StringEncoding];
		// elsewhere (a text editor, Files) the note is its Markdown
		NSString *text = [_library textOfNote:note.noteID error:NULL];
		if (text)
			item[UTTypeUTF8PlainText.identifier] = text;
		[items addObject:item];
	}
	if (items.count)
		pasteboard.items = items;
}


/* ==== the actions of App/BRSActions.h ==== */

- (IBAction)togglePinned:(id)sender {
	NSError *error = nil;
	if (![self togglePinnedNotes:self.selectedNoteIDs error:&error])
		[self showError:error];
}

- (IBAction)trashNote:(id)sender {
	[self deleteNotes:self.selectedNoteIDs from:sender];
}

- (IBAction)restoreNote:(id)sender {
	NSError *error = nil;
	if (![self restoreNotes:self.selectedNoteIDs error:&error])
		[self showError:error];
}

- (IBAction)purgeNote:(id)sender {
	[self confirmPurgeNotes:self.selectedNoteIDs from:sender];
}

- (IBAction)sortByUpdated:(id)sender {
	self.order = BRSNoteOrderUpdated;
}

- (IBAction)sortByCreated:(id)sender {
	self.order = BRSNoteOrderCreated;
}

- (IBAction)sortByTitle:(id)sender {
	self.order = BRSNoteOrderTitle;
}

- (IBAction)exportMarkdown:(id)sender {
	[self shareNotes:self.selectedNoteIDs from:sender];
}

// a window for each (or the one that shows it already)
- (IBAction)openNoteInNewWindow:(id)sender {
	for (NSString *noteID in self.selectedNoteIDs)
		[BRSWindows openNote:noteID library:_library from:self.view.window.windowScene];
}

- (void)copy:(id)sender {
	[self copyNotes:self.selectedNoteIDs toPasteboard:UIPasteboard.generalPasteboard];
}

- (void)setOrder:(BRSNoteOrder)order {
	_order = order;
	[_defaults setInteger:order forKey:orderKey];
	[self fetchPages:MAX(_pages, 1u)];
	NSInteger index = _selectedNoteID ? [self findNote:_selectedNoteID] : -1;
	[self applySnapshot];
	[self select:_selectedNoteID note:index >= 0 ? _notes[(NSUInteger)index] : _selectedNote index:index scroll:YES open:NO];
}

- (BOOL)canPerformAction:(SEL)action withSender:(id)sender {
	if (action == @selector(importMarkdown:))
		return YES;
	if (action == @selector(openNoteInNewWindow:))
		return BRSWindows.canOpenWindows && self.selectedNoteIDs.count > 0;
	if (action == @selector(enterNote:))
		return !self.isEditing && _selectedNoteID && self.rowHasFocus;
	if (action == @selector(sortByUpdated:) || action == @selector(sortByCreated:) || action == @selector(sortByTitle:))
		return !self.searching;
	if (action == @selector(togglePinned:) || action == @selector(trashNote:) || action == @selector(restoreNote:) ||
			action == @selector(purgeNote:) || action == @selector(exportMarkdown:) || action == @selector(copy:)) {
		NSArray<BRSNote *> *notes = [self notesWithIDs:self.selectedNoteIDs];
		NSUInteger trashed		  = 0;
		for (BRSNote *n in notes)
			trashed += n.trashed;
		if (action == @selector(togglePinned:))
			return notes.count > trashed;
		if (action == @selector(restoreNote:) || action == @selector(purgeNote:))
			return trashed > 0;
		return notes.count > 0;
	}
	return [super canPerformAction:action withSender:sender];
}

- (void)validateCommand:(UICommand *)command {
	[super validateCommand:command];
	SEL action = command.action;
	if (action == @selector(sortByUpdated:))
		command.state = _order == BRSNoteOrderUpdated ? UIMenuElementStateOn : UIMenuElementStateOff;
	else if (action == @selector(sortByCreated:))
		command.state = _order == BRSNoteOrderCreated ? UIMenuElementStateOn : UIMenuElementStateOff;
	else if (action == @selector(sortByTitle:))
		command.state = _order == BRSNoteOrderTitle ? UIMenuElementStateOn : UIMenuElementStateOff;
	else if (action == @selector(togglePinned:))
		// Unpin only if all of them are pinned (it pins them all otherwise)
		command.title = allPinned([self notesWithIDs:self.selectedNoteIDs]) ? T(@"Unpin Note") : T(@"Pin Note");
}


/* ==== swipe actions and context menus ==== */

- (nullable BRSNote *)noteAtIndexPath:(NSIndexPath *)ip {
	NSNumber *row = _rows[[_dataSource itemIdentifierForIndexPath:ip] ?: @""];
	return row ? _notes[row.unsignedIntegerValue] : nil;
}

- (nullable UISwipeActionsConfiguration *)leadingSwipeActionsAt:(NSIndexPath *)ip {
	BRSNote *note = [self noteAtIndexPath:ip];
	if (!note || _collectionView.isEditing)
		return nil;
	NSString *noteID		 = note.noteID;
	__weak typeof(self) weak = self;
	UIContextualAction *action;
	if (note.trashed) {
		action				   = [UIContextualAction contextualActionWithStyle:UIContextualActionStyleNormal
																		 title:T(@"Recover")
																	   handler:^(UIContextualAction *a, UIView *v, void (^done)(BOOL)) {
														 NSError *error = nil;
														 if (![weak restoreNotes:@[ noteID ] error:&error])
															 [weak showError:error];
														 done(YES);
																	   }];
		action.image		   = [UIImage systemImageNamed:@"arrow.uturn.backward"];
		action.backgroundColor = UIColor.systemBlueColor;
	} else {
		action				   = [UIContextualAction contextualActionWithStyle:UIContextualActionStyleNormal
																		 title:note.pinned ? T(@"Unpin") : T(@"Pin")
																	   handler:^(UIContextualAction *a, UIView *v, void (^done)(BOOL)) {
														 NSError *error = nil;
														 if (![weak togglePinnedNotes:@[ noteID ] error:&error])
															 [weak showError:error];
														 done(YES);
																	   }];
		action.image		   = [UIImage systemImageNamed:note.pinned ? @"pin.slash.fill" : @"pin.fill"];
		action.backgroundColor = UIColor.systemOrangeColor;
	}
	return [UISwipeActionsConfiguration configurationWithActions:@[ action ]];
}

- (nullable UISwipeActionsConfiguration *)trailingSwipeActionsAt:(NSIndexPath *)ip {
	BRSNote *note = [self noteAtIndexPath:ip];
	if (!note || _collectionView.isEditing)
		return nil;
	NSString *noteID		   = note.noteID;
	__weak typeof(self) weak   = self;
	UIContextualAction *delete = [UIContextualAction contextualActionWithStyle:UIContextualActionStyleDestructive
																		 title:T(@"Delete")
																	   handler:^(UIContextualAction *a, UIView *v, void (^done)(BOOL)) {
																		 [weak deleteNotes:@[ noteID ] from:[weak cellOfNote:noteID]];
																		 // in the trash the row stays until the confirmation
																		 done(!note.trashed);
																	   }];
	delete.image			   = [UIImage systemImageNamed:@"trash.fill"];
	if (note.trashed || ![self foldersToMoveNotes:@[ noteID ]].count)
		return [UISwipeActionsConfiguration configurationWithActions:@[ delete ]];
	UIContextualAction *move = [UIContextualAction contextualActionWithStyle:UIContextualActionStyleNormal
																	   title:T(@"Move")
																	 handler:^(UIContextualAction *a, UIView *v, void (^done)(BOOL)) {
																	   [weak chooseFolderForNotes:@[ noteID ]
																							 from:[weak cellOfNote:noteID]];
																	   done(YES);
																	 }];
	move.image				 = [UIImage systemImageNamed:@"folder.fill"];
	move.backgroundColor	 = UIColor.systemIndigoColor;
	return [UISwipeActionsConfiguration configurationWithActions:@[ delete, move ]];
}

- (nullable UIContextMenuConfiguration *)collectionView:(UICollectionView *)cv
		   contextMenuConfigurationForItemsAtIndexPaths:(NSArray<NSIndexPath *> *)paths
												  point:(CGPoint)point {
	NSMutableArray<NSString *> *ids = [NSMutableArray array];
	for (NSIndexPath *ip in paths) {
		NSString *noteID = [_dataSource itemIdentifierForIndexPath:ip];
		if (noteID)
			[ids addObject:noteID];
	}
	if (!ids.count)
		return nil;
	__weak typeof(self) weak = self;
	return [UIContextMenuConfiguration configurationWithIdentifier:nil
												   previewProvider:nil
													actionProvider:^UIMenu *(NSArray<UIMenuElement *> *suggested) {
													  return [weak menuForNotes:ids];
													}];
}

// docs/ui.md §7.3: Open in New Window (iPad) — Pin, Move To ▸, Export, Copy — Delete; in the
// trash Recover and Delete Permanently
- (nullable UIMenu *)menuForNotes:(NSArray<NSString *> *)noteIDs {
	NSArray<BRSNote *> *notes = [self notesWithIDs:noteIDs];
	if (!notes.count)
		return nil;
	__weak typeof(self) weak = self;
	BOOL trashed			 = notes.lastObject.trashed;
	NSString *first			 = noteIDs.firstObject;
	NSMutableArray *window = [NSMutableArray array], *top = [NSMutableArray array], *bottom = [NSMutableArray array];
	if (BRSWindows.canOpenWindows) {
		BRSLibrary *library = _library;
		UIAction *open		= [UIAction actionWithTitle:T(@"Open in New Window")
												  image:[UIImage systemImageNamed:@"macwindow.badge.plus"]
											 identifier:nil
												handler:^(UIAction *a) {
											 for (NSString *noteID in noteIDs)
												 [BRSWindows openNote:noteID library:library from:weak.view.window.windowScene];
												}];
		[window addObject:open];
	}
	if (!trashed) {
		BOOL unpin = allPinned(notes);
		[top addObject:[UIAction actionWithTitle:unpin ? T(@"Unpin Note") : T(@"Pin Note")
										   image:[UIImage systemImageNamed:unpin ? @"pin.slash" : @"pin"]
									  identifier:nil
										 handler:^(UIAction *a) {
										   NSError *error = nil;
										   if (![weak togglePinnedNotes:noteIDs error:&error])
											   [weak showError:error];
										 }]];
	}
	NSMutableArray *folders = [NSMutableArray array];
	for (BRSFolder *f in [self foldersToMoveNotes:noteIDs]) {
		NSString *folderID = f.folderID;
		[folders addObject:[UIAction actionWithTitle:f.isDefault ? T(@"Notes") : f.name
											   image:[UIImage systemImageNamed:@"folder"]
										  identifier:nil
											 handler:^(UIAction *a) {
											   NSError *error = nil;
											   if (![weak moveNotes:noteIDs toFolder:folderID error:&error])
												   [weak showError:error];
											 }]];
	}
	if (folders.count)
		[top addObject:[UIMenu menuWithTitle:T(@"Move To")
									   image:[UIImage systemImageNamed:@"folder"]
								  identifier:nil
									 options:0
									children:folders]];
	[top addObject:[UIAction actionWithTitle:T(@"Export as Markdown…")
									   image:[UIImage systemImageNamed:@"square.and.arrow.up"]
								  identifier:nil
									 handler:^(UIAction *a) {
									   [weak shareNotes:noteIDs from:[weak cellOfNote:first]];
									 }]];
	[top addObject:[UIAction actionWithTitle:T(@"Copy")
									   image:[UIImage systemImageNamed:@"doc.on.doc"]
								  identifier:nil
									 handler:^(UIAction *a) {
									   [weak copyNotes:noteIDs toPasteboard:UIPasteboard.generalPasteboard];
									 }]];
	if (trashed) {
		[bottom addObject:[UIAction actionWithTitle:T(@"Recover")
											  image:[UIImage systemImageNamed:@"arrow.uturn.backward"]
										 identifier:nil
											handler:^(UIAction *a) {
											  NSError *error = nil;
											  if (![weak restoreNotes:noteIDs error:&error])
												  [weak showError:error];
											}]];
		UIAction *purge	 = [UIAction actionWithTitle:T(@"Delete Permanently…")
											   image:[UIImage systemImageNamed:@"trash"]
										  identifier:nil
											 handler:^(UIAction *a) {
											  [weak confirmPurgeNotes:noteIDs from:[weak cellOfNote:first]];
											 }];
		purge.attributes = UIMenuElementAttributesDestructive;
		[bottom addObject:purge];
	} else {
		UIAction *delete  = [UIAction actionWithTitle:T(@"Delete")
												image:[UIImage systemImageNamed:@"trash"]
										   identifier:nil
											  handler:^(UIAction *a) {
											   [weak deleteNotes:noteIDs from:[weak cellOfNote:first]];
											  }];
		delete.attributes = UIMenuElementAttributesDestructive;
		[bottom addObject:delete];
	}
	NSMutableArray<UIMenuElement *> *sections = [NSMutableArray array];
	for (NSArray *items in @[ window, top, bottom ])
		if (items.count)
			[sections addObject:[UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline children:items]];
	return [UIMenu menuWithChildren:sections];
}


/* ==== dragging a row ==== */

// a note: its window's activity (dropped beside the window, it opens there, iPad) and its
// Markdown as plain text for other apps (docs/ui.md §4.9)
- (NSArray<UIDragItem *> *)collectionView:(UICollectionView *)cv
			 itemsForBeginningDragSession:(id<UIDragSession>)session
							  atIndexPath:(NSIndexPath *)ip {
	NSString *noteID = cv.isEditing ? nil : [_dataSource itemIdentifierForIndexPath:ip];
	if (!noteID)
		return @[];
	// as Copy puts it (§4.9): the note's id, its Markdown elsewhere; and the window it opens in
	NSItemProvider *provider = [[NSItemProvider alloc] init];
	if (BRSWindows.canOpenWindows)
		[provider registerObject:[BRSWindows activityForNote:noteID library:_library] visibility:NSItemProviderRepresentationVisibilityAll];
	NSData *noteData = [noteID dataUsingEncoding:NSUTF8StringEncoding];
	[provider registerDataRepresentationForTypeIdentifier:BRSNotePasteboardType
											   visibility:NSItemProviderRepresentationVisibilityOwnProcess
											  loadHandler:^NSProgress *(void (^done)(NSData *, NSError *)) {
												done(noteData, nil);
												return nil;
											  }];
	BRSLibrary *library = _library;
	[provider registerDataRepresentationForTypeIdentifier:UTTypeUTF8PlainText.identifier
											   visibility:NSItemProviderRepresentationVisibilityAll
											  loadHandler:^NSProgress *(void (^done)(NSData *, NSError *)) {
												// the provider asks on the main thread or not: the library lives on it
												dispatch_async(dispatch_get_main_queue(), ^{
												  NSError *error = nil;
												  NSString *text = [library textOfNote:noteID error:&error];
												  done([text dataUsingEncoding:NSUTF8StringEncoding], text ? nil : error);
												});
												return nil;
											  }];
	UIDragItem *item = [[UIDragItem alloc] initWithItemProvider:provider];
	item.localObject = noteID;
	return @[ item ];
}


/* ==== import and export ==== */

static NSArray<UTType *> *textTypes(void) {
	NSMutableArray *types = [NSMutableArray arrayWithObject:UTTypePlainText];
	UTType *markdown	  = [UTType typeWithIdentifier:@"net.daringfireball.markdown"];
	if (markdown)
		[types addObject:markdown];
	for (NSString *ext in @[ @"md", @"markdown" ]) {
		UTType *t = [UTType typeWithFilenameExtension:ext];
		if (t && ![types containsObject:t])
			[types addObject:t];
	}
	return types;
}

- (IBAction)importMarkdown:(id)sender {
	UIDocumentPickerViewController *picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:textTypes() asCopy:YES];
	picker.allowsMultipleSelection		   = YES;
	picker.delegate						   = self;
	[self present:picker from:sender];
}

- (void)documentPicker:(UIDocumentPickerViewController *)picker didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
	NSError *error = nil;
	[self importFilesAtURLs:urls error:&error];
	if (error)
		[self showError:error];
}

- (NSArray<NSString *> *)importFilesAtURLs:(NSArray<NSURL *> *)urls error:(NSError **)error {
	NSMutableArray *created = [NSMutableArray array];
	NSError *first			= nil;
	for (NSURL *url in urls) {
		BOOL scoped			  = [url startAccessingSecurityScopedResource];
		NSError *e			  = nil;
		NSStringEncoding used = 0;
		NSString *text		  = [NSString stringWithContentsOfURL:url usedEncoding:&used error:&e];
		if (!text) {
			// no BOM and not UTF-8: an old Windows text, most likely Cyrillic
			NSData *data = [NSData dataWithContentsOfURL:url options:0 error:&e];
			text		 = data ? [[NSString alloc] initWithData:data encoding:NSWindowsCP1251StringEncoding] : nil;
		}
		if (scoped)
			[url stopAccessingSecurityScopedResource];
		if (!text) {
			first = first ?: e;
			continue;
		}
		text			 = [text stringByReplacingOccurrencesOfString:@"\r\n" withString:@"\n"];
		NSString *noteID = [_library createNoteInFolder:_source.folderForNewNote text:text error:&e];
		if (noteID)
			[created addObject:noteID];
		else
			first = first ?: e;
	}
	if (created.count) {
		[self fetchPages:MAX(_pages, 1u)];
		[self selectNoteID:created.lastObject open:YES];
	}
	if (first && error)
		*error = first;
	return created;
}

// a file name from the title: no slashes or colons, not too long
static NSString *fileNameFor(BRSNote *note) {
	NSString *name = note.title.length ? note.title : T(@"New Note");
	for (NSString *bad in @[ @"/", @":" ])
		name = [name stringByReplacingOccurrencesOfString:bad withString:@"-"];
	if (name.length > 100)
		name = [name substringToIndex:[name rangeOfComposedCharacterSequenceAtIndex:100].location];
	return [name stringByAppendingPathExtension:@"md"];
}

- (NSArray<NSURL *> *)exportFilesForNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error {
	NSURL *folder =
			[NSURL fileURLWithPath:[NSTemporaryDirectory()
										   stringByAppendingPathComponent:[@"Export-" stringByAppendingString:NSUUID.UUID.UUIDString]]
					   isDirectory:YES];
	if (![NSFileManager.defaultManager createDirectoryAtURL:folder withIntermediateDirectories:YES attributes:nil error:error])
		return nil;
	NSMutableArray<NSURL *> *urls  = [NSMutableArray array];
	NSMutableSet<NSString *> *used = [NSMutableSet set];
	for (BRSNote *note in [self notesWithIDs:noteIDs]) {
		// "Title.md", "Title 2.md", ...
		NSString *file = fileNameFor(note), *base = file.stringByDeletingPathExtension;
		for (NSUInteger n = 2; [used containsObject:file.lowercaseString]; n++)
			file = [[NSString stringWithFormat:@"%@ %lu", base, (unsigned long)n] stringByAppendingPathExtension:@"md"];
		[used addObject:file.lowercaseString];
		NSURL *url = [folder URLByAppendingPathComponent:file];
		if (![self exportNote:note.noteID toURL:url error:error]) {
			[NSFileManager.defaultManager removeItemAtURL:folder error:NULL];
			return nil;
		}
		[urls addObject:url];
	}
	return urls;
}

- (BOOL)exportNote:(NSString *)noteID toURL:(NSURL *)url error:(NSError **)error {
	NSString *text = [_library textOfNote:noteID error:error];
	return text && [text writeToURL:url atomically:YES encoding:NSUTF8StringEncoding error:error];
}

@end
