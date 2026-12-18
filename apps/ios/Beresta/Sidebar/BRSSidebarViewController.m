#import "Sidebar/BRSSidebarViewController.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sidebar", nil)

static NSString *const selectedKey = @"BRSSidebarSelection";

typedef NS_ENUM(NSInteger, BRSSidebarSection) {
	BRSSidebarSectionFolders,
	BRSSidebarSectionTags,
	BRSSidebarSectionTrash,
};


@interface BRSSidebarViewController () <UICollectionViewDelegate>
@end

@implementation BRSSidebarViewController {
	BRSLibrary *_library;
	NSUserDefaults *_defaults;
	UICollectionViewDiffableDataSource<NSNumber *, BRSSource *> *_dataSource;
	NSDictionary<BRSSource *, NSString *> *_titles;
	NSDictionary<BRSSource *, NSNumber *> *_counts;
	NSArray<BRSSource *> *_sources;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults {
	if (!(self = [super initWithNibName:nil bundle:nil]))
		return nil;
	_library		= library;
	_defaults		= defaults;
	_selectedSource = [self savedSource];
	self.title		= T(@"Folders");
	[NSNotificationCenter.defaultCenter addObserver:self
										   selector:@selector(libraryDidChange:)
											   name:BRSLibraryDidChangeNotification
											 object:library];
	return self;
}

- (void)loadView {
	UICollectionLayoutListConfiguration *list =
			[[UICollectionLayoutListConfiguration alloc] initWithAppearance:UICollectionLayoutListAppearanceSidebar];
	list.headerMode							= UICollectionLayoutListHeaderModeSupplementary;
	UICollectionViewLayout *l				= [UICollectionViewCompositionalLayout layoutWithListConfiguration:list];
	_collectionView							= [[UICollectionView alloc] initWithFrame:CGRectZero collectionViewLayout:l];
	_collectionView.delegate				= self;
	_collectionView.accessibilityIdentifier = @"sidebar";
	self.view								= _collectionView;

	__weak typeof(self) weakSelf					   = self;
	UICollectionViewCellRegistration *cells			   = [UICollectionViewCellRegistration
			registrationWithCellClass:UICollectionViewListCell.class
				 configurationHandler:^(UICollectionViewListCell *cell, NSIndexPath *ip, BRSSource *source) {
				   [weakSelf configureCell:cell source:source];
				 }];
	UICollectionViewSupplementaryRegistration *headers = [UICollectionViewSupplementaryRegistration
			registrationWithSupplementaryClass:UICollectionViewListCell.class
								   elementKind:UICollectionElementKindSectionHeader
						  configurationHandler:^(UICollectionViewListCell *cell, NSString *kind, NSIndexPath *ip) {
							UIListContentConfiguration *c = [UIListContentConfiguration headerConfiguration];
							c.text						  = ip.section == BRSSidebarSectionTags ? T(@"Tags") : nil;
							cell.contentConfiguration	  = c;
						  }];
	_dataSource										   = [[UICollectionViewDiffableDataSource alloc]
			initWithCollectionView:_collectionView
					  cellProvider:^UICollectionViewCell *(UICollectionView *cv, NSIndexPath *ip, BRSSource *source) {
						return [cv dequeueConfiguredReusableCellWithRegistration:cells forIndexPath:ip item:source];
					  }];
	_dataSource.supplementaryViewProvider = ^UICollectionReusableView *(UICollectionView *cv, NSString *kind, NSIndexPath *ip) {
	  return [cv dequeueConfiguredReusableSupplementaryViewWithRegistration:headers forIndexPath:ip];
	};
	[self reload];
}

- (void)configureCell:(UICollectionViewListCell *)cell source:(BRSSource *)source {
	UIListContentConfiguration *c = [cell defaultContentConfiguration];
	c.text						  = _titles[source];
	switch (source.kind) {
	case BRSSourceAll:
		c.image = [UIImage systemImageNamed:@"tray.full"];
		break;
	case BRSSourceFolder:
		c.image = [UIImage systemImageNamed:@"folder"];
		break;
	case BRSSourceTag:
		c.image = [UIImage systemImageNamed:@"number"];
		break;
	case BRSSourceTrash:
		c.image = [UIImage systemImageNamed:@"trash"];
		break;
	}
	cell.contentConfiguration	 = c;
	NSNumber *count				 = _counts[source];
	cell.accessories			 = count ? @[ [[UICellAccessoryLabel alloc] initWithText:count.stringValue] ] : @[];
	cell.accessibilityIdentifier = [self identifierOfSource:source];
}

// stable names for UI tests, whatever the language
- (NSString *)identifierOfSource:(BRSSource *)source {
	switch (source.kind) {
	case BRSSourceAll:
		return @"source.all";
	case BRSSourceFolder:
		return [@"source.folder." stringByAppendingString:source.value];
	case BRSSourceTag:
		return [@"source.tag." stringByAppendingString:source.value];
	case BRSSourceTrash:
		return @"source.trash";
	}
	return @"source";
}


/* ==== reading the library ==== */

- (void)libraryDidChange:(NSNotification *)note {
	[self reload];
}

- (void)reload {
	NSMutableDictionary *titles = [NSMutableDictionary dictionary], *counts = [NSMutableDictionary dictionary];
	NSMutableArray *folders = [NSMutableArray array], *tags = [NSMutableArray array];

	BRSSource *all = BRSSource.all;
	[folders addObject:all];
	titles[all] = T(@"All Notes");
	counts[all] = @([_library noteCountForQuery:[all queryWithOrder:BRSNoteOrderUpdated]]);
	for (BRSFolder *f in _library.folders) {
		BRSSource *s = [BRSSource folder:f.folderID];
		[folders addObject:s];
		titles[s] = f.isDefault ? T(@"Notes") : f.name;
		counts[s] = @(f.noteCount);
	}
	for (BRSTag *t in _library.tags) {
		BRSSource *s = [BRSSource tag:t.name];
		[tags addObject:s];
		titles[s] = [@"#" stringByAppendingString:t.name];
		counts[s] = @(t.noteCount);
	}
	BRSSource *trash = BRSSource.trash;
	titles[trash]	 = T(@"Recently Deleted");
	counts[trash]	 = @([_library noteCountForQuery:[trash queryWithOrder:BRSNoteOrderUpdated]]);
	_titles			 = titles;
	_counts			 = counts;

	NSDiffableDataSourceSnapshot<NSNumber *, BRSSource *> *snap = [[NSDiffableDataSourceSnapshot alloc] init];
	[snap appendSectionsWithIdentifiers:@[ @(BRSSidebarSectionFolders) ]];
	[snap appendItemsWithIdentifiers:folders];
	if (tags.count) {
		[snap appendSectionsWithIdentifiers:@[ @(BRSSidebarSectionTags) ]];
		[snap appendItemsWithIdentifiers:tags];
	}
	[snap appendSectionsWithIdentifiers:@[ @(BRSSidebarSectionTrash) ]];
	[snap appendItemsWithIdentifiers:@[ trash ]];
	[snap reconfigureItemsWithIdentifiers:snap.itemIdentifiers];
	_sources = snap.itemIdentifiers;
	[_dataSource applySnapshot:snap animatingDifferences:self.viewIfLoaded.window != nil];

	// the selected source went away (a folder deleted, a tag's last note changed): All Notes
	if (![_sources containsObject:_selectedSource]) {
		[self selectSource:BRSSource.all];
		[self.delegate sidebar:self didSelectSource:_selectedSource];
	} else
		[self showSelection];
}


/* ==== selection ==== */

- (void)selectSource:(BRSSource *)source {
	_selectedSource = [source copy];
	[self saveSource:source];
	[self showSelection];
}

// in a sidebar the row stays selected; a collapsed split view (iPhone) shows no selection
- (void)showSelection {
	NSIndexPath *ip = [_dataSource indexPathForItemIdentifier:_selectedSource];
	if (ip && !self.splitViewController.collapsed)
		[_collectionView selectItemAtIndexPath:ip animated:NO scrollPosition:UICollectionViewScrollPositionNone];
}

- (void)collectionView:(UICollectionView *)cv didSelectItemAtIndexPath:(NSIndexPath *)ip {
	BRSSource *source = [_dataSource itemIdentifierForIndexPath:ip];
	if (!source)
		return;
	_selectedSource = source;
	[self saveSource:source];
	if (self.splitViewController.collapsed)
		[cv deselectItemAtIndexPath:ip animated:YES];
	[self.delegate sidebar:self didSelectSource:source];
}

- (void)saveSource:(BRSSource *)source {
	[_defaults setObject:@[ @(source.kind), source.value ?: @"" ] forKey:selectedKey];
}

- (BRSSource *)savedSource {
	NSArray *saved = [_defaults arrayForKey:selectedKey];
	if (saved.count != 2)
		return BRSSource.all;
	NSString *value = saved[1];
	switch ([saved[0] integerValue]) {
	case BRSSourceFolder:
		return [BRSSource folder:value];
	case BRSSourceTag:
		return [BRSSource tag:value];
	case BRSSourceTrash:
		return BRSSource.trash;
	default:
		return BRSSource.all;
	}
}


/* ==== what it shows ==== */

- (NSString *)titleOfSource:(BRSSource *)source {
	return _titles[source];
}

- (NSUInteger)countOfSource:(BRSSource *)source {
	NSNumber *n = _counts[source];
	return n ? n.unsignedIntegerValue : NSNotFound;
}

@end
