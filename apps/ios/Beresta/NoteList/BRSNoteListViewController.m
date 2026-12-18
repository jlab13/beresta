#import "NoteList/BRSNoteListViewController.h"

#define T(s) NSLocalizedStringFromTable(s, @"NoteList", nil)


@interface BRSNoteListViewController () <UICollectionViewDelegate>
@end

@implementation BRSNoteListViewController {
	BRSLibrary *_library;
	NSUserDefaults *_defaults;
	UICollectionViewDiffableDataSource<NSNumber *, NSString *> *_dataSource;
	NSArray<BRSNote *> *_notes;
	NSDictionary<NSString *, BRSNote *> *_byID;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults {
	if (!(self = [super initWithNibName:nil bundle:nil]))
		return nil;
	_library  = library;
	_defaults = defaults;
	_source	  = BRSSource.all;
	_notes	  = @[];
	[NSNotificationCenter.defaultCenter addObserver:self
										   selector:@selector(libraryDidChange:)
											   name:BRSLibraryDidChangeNotification
											 object:library];
	return self;
}

- (void)loadView {
	UICollectionLayoutListConfiguration *list =
			[[UICollectionLayoutListConfiguration alloc] initWithAppearance:UICollectionLayoutListAppearancePlain];
	UICollectionViewLayout *l				= [UICollectionViewCompositionalLayout layoutWithListConfiguration:list];
	_collectionView							= [[UICollectionView alloc] initWithFrame:CGRectZero collectionViewLayout:l];
	_collectionView.delegate				= self;
	_collectionView.accessibilityIdentifier = @"notelist";
	self.view								= _collectionView;

	__weak typeof(self) weakSelf			= self;
	UICollectionViewCellRegistration *cells = [UICollectionViewCellRegistration
			registrationWithCellClass:UICollectionViewListCell.class
				 configurationHandler:^(UICollectionViewListCell *cell, NSIndexPath *ip, NSString *noteID) {
				   [weakSelf configureCell:cell noteID:noteID];
				 }];
	_dataSource								= [[UICollectionViewDiffableDataSource alloc]
			initWithCollectionView:_collectionView
					  cellProvider:^UICollectionViewCell *(UICollectionView *cv, NSIndexPath *ip, NSString *noteID) {
						return [cv dequeueConfiguredReusableCellWithRegistration:cells forIndexPath:ip item:noteID];
					  }];

	UIBarButtonItem *compose		= [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemCompose
																					target:self
																					action:@selector(newNote:)];
	compose.accessibilityIdentifier = @"newNote";
	compose.accessibilityLabel		= T(@"New Note");
	self.toolbarItems				= @[ UIBarButtonItem.flexibleSpaceItem, compose ];
	[self reload];
}

- (void)viewWillAppear:(BOOL)animated {
	[super viewWillAppear:animated];
	[self.navigationController setToolbarHidden:NO animated:animated];
}

- (void)configureCell:(UICollectionViewListCell *)cell noteID:(NSString *)noteID {
	BRSNote *note				  = _byID[noteID];
	UIListContentConfiguration *c = [UIListContentConfiguration subtitleCellConfiguration];
	c.text						  = note.title.length ? note.title : T(@"New Note");
	c.textProperties.font		  = [UIFont preferredFontForTextStyle:UIFontTextStyleHeadline];
	NSString *date				  = [NSDateFormatter localizedStringFromDate:note.updated
																   dateStyle:NSDateFormatterShortStyle
																   timeStyle:NSDateFormatterNoStyle];
	c.secondaryText = [NSString stringWithFormat:@"%@  %@", date, note.snippet.length ? note.snippet : T(@"No additional text")];
	c.secondaryTextProperties.color			= UIColor.secondaryLabelColor;
	c.secondaryTextProperties.numberOfLines = 1;
	cell.contentConfiguration				= c;
	cell.accessibilityIdentifier			= [@"note." stringByAppendingString:noteID];
}


/* ==== reading the library ==== */

- (void)setSource:(BRSSource *)source {
	_source = [source copy];
	[self reload];
	[self selectNoteID:nil];
}

- (void)libraryDidChange:(NSNotification *)note {
	[self reload];
}

- (void)reload {
	self.title				  = nil;
	_notes					  = [_library notesForQuery:[_source queryWithOrder:BRSNoteOrderUpdated] limit:1000 offset:0];
	NSMutableDictionary *byID = [NSMutableDictionary dictionaryWithCapacity:_notes.count];
	NSMutableArray *ids		  = [NSMutableArray arrayWithCapacity:_notes.count];
	for (BRSNote *n in _notes) {
		byID[n.noteID] = n;
		[ids addObject:n.noteID];
	}
	_byID = byID;

	NSDiffableDataSourceSnapshot<NSNumber *, NSString *> *snap = [[NSDiffableDataSourceSnapshot alloc] init];
	[snap appendSectionsWithIdentifiers:@[ @0 ]];
	[snap appendItemsWithIdentifiers:ids];
	[snap reconfigureItemsWithIdentifiers:ids];
	[_dataSource applySnapshot:snap animatingDifferences:self.viewIfLoaded.window != nil];

	if (_selectedNoteID && !byID[_selectedNoteID])
		[self selectNoteID:nil];
	else if (_selectedNoteID) {
		NSIndexPath *ip = [_dataSource indexPathForItemIdentifier:_selectedNoteID];
		if (ip)
			[_collectionView selectItemAtIndexPath:ip animated:NO scrollPosition:UICollectionViewScrollPositionNone];
	}
}

- (NSUInteger)numberOfNotes {
	return _notes.count;
}

- (BRSNote *)noteAtIndex:(NSUInteger)index {
	return index < _notes.count ? _notes[index] : nil;
}


/* ==== selection and new notes ==== */

- (void)selectNoteID:(NSString *)noteID {
	_selectedNoteID = [noteID copy];
	for (NSIndexPath *ip in _collectionView.indexPathsForSelectedItems)
		[_collectionView deselectItemAtIndexPath:ip animated:NO];
	NSIndexPath *ip = noteID ? [_dataSource indexPathForItemIdentifier:noteID] : nil;
	if (ip)
		[_collectionView selectItemAtIndexPath:ip animated:NO scrollPosition:UICollectionViewScrollPositionNone];
	[self.delegate noteList:self didSelectNote:_selectedNoteID];
}

- (void)collectionView:(UICollectionView *)cv didSelectItemAtIndexPath:(NSIndexPath *)ip {
	NSString *noteID = [_dataSource itemIdentifierForIndexPath:ip];
	_selectedNoteID	 = noteID;
	[self.delegate noteList:self didSelectNote:noteID];
}

- (NSString *)createNote {
	if (_source.kind == BRSSourceTrash)
		self.source = BRSSource.all;
	NSString *text	 = _source.kind == BRSSourceTag ? [NSString stringWithFormat:@"\n#%@ ", _source.value] : nil;
	NSString *noteID = [_library createNoteInFolder:_source.folderForNewNote text:text error:NULL];
	if (noteID) {
		[self reload];
		[self selectNoteID:noteID];
	}
	return noteID;
}

- (void)newNote:(id)sender {
	[self createNote];
}

@end
