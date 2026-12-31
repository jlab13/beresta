#import "NoteList/BRSNoteListViewController.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#import "App/BRSActions.h"
#import "Editor/BRSNoteWindowController.h"

#define T(s) NSLocalizedStringFromTable(s, @"NoteList", nil)

NSPasteboardType const BRSNotePasteboardType = @"net.jlab13.beresta.note";

static NSString *const orderKey = @"BRSNoteListOrder";
// rows are read a page at a time (docs/api.md §6)
static const NSUInteger pageSize	= 100;
static const NSUInteger searchLimit = 200;
static const CGFloat thumbSide		= 42;
// two lines (title; date and snippet), or three with the folder or the days left
static const CGFloat rowHeight2 = 52, rowHeight3 = 68;


/* ==== a row ==== */

@interface BRSNoteCell : NSTableCellView
@property(nullable) BRSNote *note;
@property(copy) NSString *date;
@property(copy, nullable) NSString *info; // the third line: the folder, or the days left
@property(copy, nullable) NSString *infoSymbol;
@property BOOL search; // the snippet marks the matches
@property(nullable) NSImage *thumbnail;
- (void)render;
- (void)renderIfChanged; // nothing to lay out again when the row shows the same
@end

@implementation BRSNoteCell {
	NSTextField *_title, *_tasks, *_detail, *_infoField;
	NSImageView *_pin, *_infoIcon, *_thumb;
	NSArray *_rendered; // what renderIfChanged drew last
}

static NSTextField *label(NSFont *font) {
	NSTextField *f		 = [NSTextField labelWithString:@""];
	f.font				 = font;
	f.lineBreakMode		 = NSLineBreakByTruncatingTail;
	f.usesSingleLineMode = YES;
	[f setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
	[f setContentHuggingPriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
	return f;
}

static NSImageView *symbol(NSString *name, CGFloat size) {
	NSImageView *v		  = [NSImageView imageViewWithImage:[NSImage imageWithSystemSymbolName:name accessibilityDescription:nil]];
	v.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:size weight:NSFontWeightRegular];
	[v setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
	[v setContentCompressionResistancePriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
	return v;
}

- (instancetype)initWithFrame:(NSRect)frame {
	if (!(self = [super initWithFrame:frame]))
		return nil;
	_title	   = label([NSFont boldSystemFontOfSize:13]);
	_tasks	   = label([NSFont monospacedDigitSystemFontOfSize:11 weight:NSFontWeightRegular]);
	_detail	   = label([NSFont systemFontOfSize:12]);
	_infoField = label([NSFont systemFontOfSize:11]);
	_pin	   = symbol(@"pin.fill", 10);
	_infoIcon  = symbol(@"folder", 10);
	[_tasks setContentCompressionResistancePriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
	[_tasks setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
	self.textField = _title;

	_thumb					   = [[NSImageView alloc] init];
	_thumb.imageScaling		   = NSImageScaleProportionallyUpOrDown;
	_thumb.wantsLayer		   = YES;
	_thumb.layer.cornerRadius  = 5;
	_thumb.layer.masksToBounds = YES;
	[NSLayoutConstraint activateConstraints:@[
		[_thumb.widthAnchor constraintEqualToConstant:thumbSide],
		[_thumb.heightAnchor constraintEqualToConstant:thumbSide],
	]];

	NSStackView *titleRow = [NSStackView stackViewWithViews:@[ _pin, _title, _tasks ]];
	titleRow.spacing	  = 4;
	NSStackView *infoRow  = [NSStackView stackViewWithViews:@[ _infoIcon, _infoField ]];
	infoRow.spacing		  = 3;
	NSStackView *lines	  = [NSStackView stackViewWithViews:@[ titleRow, _detail, infoRow ]];
	lines.orientation	  = NSUserInterfaceLayoutOrientationVertical;
	lines.alignment		  = NSLayoutAttributeLeading;
	lines.spacing		  = 2;
	for (NSView *v in @[ titleRow, _detail, infoRow ])
		[v.trailingAnchor constraintLessThanOrEqualToAnchor:lines.trailingAnchor].active = YES;
	[lines setContentHuggingPriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
	[lines setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
	NSStackView *row							  = [NSStackView stackViewWithViews:@[ lines, _thumb ]];
	row.spacing									  = 8;
	row.translatesAutoresizingMaskIntoConstraints = NO;
	[self addSubview:row];
	[NSLayoutConstraint activateConstraints:@[
		[row.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:6],
		[row.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-6],
		[row.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
	]];
	return self;
}

// the colours change with the row's selection
- (void)setBackgroundStyle:(NSBackgroundStyle)style {
	[super setBackgroundStyle:style];
	[self render];
}

- (void)renderIfChanged {
	id none			 = NSNull.null;
	BRSNote *n		 = _note;
	NSArray *content = @[
		n.title ?: none, n.snippet ?: none, @(n.pinned), @(n.trashed), @(n.tasksDone), @(n.tasksTotal), _date ?: none, _info ?: none,
		_infoSymbol ?: none, @(_search), _thumbnail ?: none
	];
	if ([content isEqual:_rendered])
		return;
	_rendered = content;
	[self render];
}

- (void)render {
	BOOL selected	   = self.backgroundStyle == NSBackgroundStyleEmphasized;
	NSColor *primary   = selected ? NSColor.alternateSelectedControlTextColor : NSColor.labelColor;
	NSColor *secondary = selected ? [NSColor.alternateSelectedControlTextColor colorWithAlphaComponent:0.8] : NSColor.secondaryLabelColor;
	BRSNote *note	   = _note;

	_title.stringValue	  = note.title.length ? note.title : T(@"New Note");
	_title.textColor	  = primary;
	_pin.hidden			  = !note.pinned || note.trashed;
	_pin.contentTintColor = selected ? primary : NSColor.systemOrangeColor;
	_tasks.hidden		  = note.tasksTotal == 0;
	_tasks.stringValue	  = [NSString localizedStringWithFormat:@"%lu/%lu", (unsigned long)note.tasksDone, (unsigned long)note.tasksTotal];
	_tasks.textColor	  = secondary;

	NSMutableParagraphStyle *para = [[NSMutableParagraphStyle alloc] init];
	para.lineBreakMode			  = NSLineBreakByTruncatingTail;
	NSFont *font				  = _detail.font;
	NSMutableAttributedString *detail =
			[[NSMutableAttributedString alloc] initWithString:[_date stringByAppendingString:@"  "]
												   attributes:@{NSFontAttributeName : font, NSForegroundColorAttributeName : primary}];
	NSString *snippet = [note.snippet stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
	snippet			  = [snippet stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
	if (!snippet.length && note)
		snippet = T(@"No additional text");
	[detail appendAttributedString:_search ? [BRSNoteListViewController snippet:snippet font:font color:secondary]
										   : [[NSAttributedString alloc] initWithString:snippet
																			 attributes:@{
																				 NSFontAttributeName : font,
																				 NSForegroundColorAttributeName : secondary
																			 }]];
	[detail addAttribute:NSParagraphStyleAttributeName value:para range:NSMakeRange(0, detail.length)];
	_detail.attributedStringValue = detail;

	_infoField.superview.hidden = !_info;
	_infoField.stringValue		= _info ?: @"";
	_infoField.textColor		= secondary;
	_infoIcon.image				= _infoSymbol ? [NSImage imageWithSystemSymbolName:_infoSymbol accessibilityDescription:nil] : nil;
	_infoIcon.contentTintColor	= secondary;

	_thumb.image  = _thumbnail;
	_thumb.hidden = !_thumbnail;
}

@end


// ⌫ and ⌦ delete the note, as ⌘⌫ does; a click on no row selects nothing
@interface BRSNoteTableView : NSTableView
@end

@implementation BRSNoteTableView

// a click below the rows keeps the note open, as in Notes
- (void)mouseDown:(NSEvent *)event {
	if ([self rowAtPoint:[self convertPoint:event.locationInWindow fromView:nil]] < 0) {
		[self.window makeFirstResponder:self];
		return;
	}
	[super mouseDown:event];
}

- (void)keyDown:(NSEvent *)event {
	NSString *chars = event.charactersIgnoringModifiers;
	unichar c		= chars.length ? [chars characterAtIndex:0] : 0;
	// ⌫ and ⌘⌫ here only: as a menu key equivalent ⌘⌫ would trash the note from any text field
	const NSEventModifierFlags mods = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask &
									  ~(NSEventModifierFlagFunction | NSEventModifierFlagCapsLock);
	if ((c == NSDeleteCharacter || c == NSDeleteFunctionKey) && (mods == 0 || mods == NSEventModifierFlagCommand)) {
		[self tryToPerform:@selector(trashNote:) with:self];
		return;
	}
	// Return and Tab go into the note, Shift-Tab back to the folders
	if ((c == '\r' || c == NSEnterCharacter || c == '\t') && mods == 0 && [self tryToPerform:@selector(focusNote:) with:self])
		return;
	if (c == NSBackTabCharacter && [self tryToPerform:@selector(focusFolders:) with:self])
		return;
	[super keyDown:event];
}

@end


/* ==== the controller ==== */

@interface BRSNoteListViewController () <NSTableViewDataSource, NSTableViewDelegate, NSMenuDelegate, NSMenuItemValidation,
		NSToolbarItemValidation, BRSActions>
@end

@implementation BRSNoteListViewController {
	BRSLibrary *_library;
	NSUserDefaults *_defaults;
	BRSSource *_source;
	NSString *_searchQuery;
	BRSNoteTableView *_table;
	NSTextField *_empty;

	NSUInteger _count;
	NSMutableDictionary<NSNumber *, NSArray<BRSNote *> *> *_pages; // page number -> its notes
	NSArray<BRSNote *> *_results;								   // a search's, all at once
	BOOL _showsInfo;											   // the third line
	NSDictionary<NSString *, NSString *> *_folderNames;

	NSInteger _selectedRow; // where the selected note is; -1: not in the list
	BRSNote *_selectedNote; // as last seen: did it leave the list, or only stop matching?
	// the other selected notes (Shift- and Command-click); the selected note above is the last one
	// clicked, the one the editor would show
	NSMutableOrderedSet<NSString *> *_others;
	NSString *_shownID; // what the delegate was last told: the selected note, nil for none or several
	NSUInteger _shownCount;
	BOOL _quiet; // the table's selection changes by code
	BOOL _reloadPending;
	NSCache<NSString *, id> *_thumbs; // attachment id -> NSImage, NSNull while it has not arrived
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	return [self initWithLibrary:library defaults:NSUserDefaults.standardUserDefaults];
}

- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults {
	if (!(self = [super initWithNibName:nil bundle:nil]))
		return nil;
	_library		   = library;
	_defaults		   = defaults;
	_source			   = [BRSSource all];
	_selectedRow	   = -1;
	_others			   = [NSMutableOrderedSet orderedSet];
	NSInteger order	   = [defaults integerForKey:orderKey];
	_order			   = order == BRSNoteOrderCreated || order == BRSNoteOrderTitle ? order : BRSNoteOrderUpdated;
	_pages			   = [NSMutableDictionary dictionary];
	_thumbs			   = [[NSCache alloc] init];
	_thumbs.countLimit = 500;
	[self fetch];
	[NSNotificationCenter.defaultCenter addObserver:self
										   selector:@selector(libraryDidChange:)
											   name:BRSLibraryDidChangeNotification
											 object:library];
	return self;
}

- (void)dealloc {
	[NSNotificationCenter.defaultCenter removeObserver:self];
}

- (void)viewDidLayout {
	[super viewDidLayout];
	[_table sizeLastColumnToFit]; // the rows' text as wide as the pane
}

- (void)loadView {
	NSView *root = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 300, 400)];

	_table				  = [[BRSNoteTableView alloc] initWithFrame:root.bounds];
	NSTableColumn *column = [[NSTableColumn alloc] initWithIdentifier:@"note"];
	column.resizingMask	  = NSTableColumnAutoresizingMask;
	column.width		  = root.bounds.size.width; // the column then follows the table's width, not 100 pt less
	[_table addTableColumn:column];
	_table.headerView			   = nil;
	_table.style				   = NSTableViewStyleInset;
	_table.gridStyleMask		   = NSTableViewSolidHorizontalGridLineMask; // separators, as in Notes
	_table.columnAutoresizingStyle = NSTableViewFirstColumnOnlyAutoresizingStyle;
	_table.allowsTypeSelect		   = NO; // it would read every page
	_table.allowsMultipleSelection = YES;
	_table.dataSource			   = self;
	_table.delegate				   = self;
	_table.target				   = self;
	_table.doubleAction			   = @selector(openClicked:);
	_table.menu					   = [[NSMenu alloc] initWithTitle:@""];
	_table.menu.delegate		   = self;
	_table.accessibilityLabel	   = T(@"Notes");
	[_table setDraggingSourceOperationMask:NSDragOperationMove | NSDragOperationCopy forLocal:YES];
	[_table setDraggingSourceOperationMask:NSDragOperationCopy forLocal:NO];

	NSScrollView *scroll	   = [[NSScrollView alloc] initWithFrame:root.bounds];
	scroll.autoresizingMask	   = NSViewWidthSizable | NSViewHeightSizable;
	scroll.documentView		   = _table;
	scroll.hasVerticalScroller = YES;
	scroll.autohidesScrollers  = YES;
	scroll.drawsBackground	   = NO;
	[root addSubview:scroll];

	_empty											 = [NSTextField labelWithString:@""];
	_empty.font										 = [NSFont systemFontOfSize:15];
	_empty.textColor								 = NSColor.tertiaryLabelColor;
	_empty.translatesAutoresizingMaskIntoConstraints = NO;
	[root addSubview:_empty];
	[NSLayoutConstraint activateConstraints:@[
		[_empty.centerXAnchor constraintEqualToAnchor:root.centerXAnchor],
		[_empty.centerYAnchor constraintEqualToAnchor:root.centerYAnchor],
	]];

	self.view = root;
	[self reloadTable];
	if (_selectedRow >= 0)
		[_table scrollRowToVisible:_selectedRow];
}

- (NSTableView *)tableView {
	[self view];
	return _table;
}


/* ==== the rows ==== */

- (BOOL)searching {
	return _searchQuery.length > 0;
}

// counts the rows (or searches) and forgets the pages read
- (void)fetch {
	[_pages removeAllObjects];
	if (self.searching) {
		_results = [_library searchNotes:_searchQuery limit:searchLimit];
		_count	 = _results.count;
	} else {
		_results = nil;
		_count	 = [_library noteCountForQuery:[_source queryWithOrder:_order]];
	}
	// a folder's list needs no folder on its rows
	_showsInfo = self.searching || _source.kind != BRSSourceFolder;
	if (!_showsInfo)
		return;
	NSMutableDictionary *names = [NSMutableDictionary dictionary];
	for (BRSFolder *f in [_library folders])
		names[f.folderID] = f.isDefault ? T(@"Notes") : f.name;
	_folderNames = names;
}

- (NSUInteger)numberOfNotes {
	return _count;
}

- (BRSNote *)noteAtRow:(NSInteger)row {
	if (row < 0 || (NSUInteger)row >= _count)
		return nil;
	if (_results)
		return _results[(NSUInteger)row];
	NSUInteger number = (NSUInteger)row / pageSize, i = (NSUInteger)row % pageSize;
	NSArray<BRSNote *> *page = _pages[@(number)];
	if (!page) {
		page			  = [_library notesForQuery:[_source queryWithOrder:_order] limit:pageSize offset:number * pageSize];
		_pages[@(number)] = page;
	}
	return i < page.count ? page[i] : nil;
}

// the note's row, or -1; looks in the page of hint first (where it was), then from the top
- (NSInteger)rowOfNote:(NSString *)noteID hint:(NSInteger)hint {
	if (_results) {
		NSUInteger i = [_results indexOfObjectPassingTest:^BOOL(BRSNote *n, NSUInteger idx, BOOL *stop) {
		  return [n.noteID isEqualToString:noteID];
		}];
		return i == NSNotFound ? -1 : (NSInteger)i;
	}
	NSInteger pages = (NSInteger)((_count + pageSize - 1) / pageSize);
	NSInteger first = hint >= 0 && (NSUInteger)hint < _count ? hint / (NSInteger)pageSize : -1;
	NSInteger row	= first >= 0 ? [self rowOfNote:noteID inPage:first] : -1;
	for (NSInteger p = 0; row < 0 && p < pages; p++)
		if (p != first)
			row = [self rowOfNote:noteID inPage:p];
	return row;
}

- (NSInteger)rowOfNote:(NSString *)noteID inPage:(NSInteger)page {
	NSInteger start = page * (NSInteger)pageSize;
	for (NSInteger row = start; row < start + (NSInteger)pageSize && (NSUInteger)row < _count; row++)
		if ([[self noteAtRow:row].noteID isEqualToString:noteID])
			return row;
	return -1;
}


/* ==== selection and reloading ==== */

// the selection is now noteID (at row; -1: not in the list); the delegate hears of a change
- (void)select:(nullable NSString *)noteID note:(nullable BRSNote *)note row:(NSInteger)row scroll:(BOOL)scroll {
	_selectedNoteID = [noteID copy];
	_selectedNote	= note;
	_selectedRow	= row;
	[_others removeObject:noteID ?: @""];
	[self reloadTable];
	if (scroll && row >= 0 && self.isViewLoaded)
		[_table scrollRowToVisible:row];
	[self tellDelegate];
}

// the delegate hears of a change: one note, none, or several (the editor shows none then)
- (void)tellDelegate {
	const NSUInteger count = _selectedNoteID ? 1 + _others.count : 0;
	NSString *shown		   = count == 1 ? _selectedNoteID : nil;
	if ((shown == _shownID || [shown isEqualToString:_shownID]) && (count > 1) == (_shownCount > 1) && (count < 2 || count == _shownCount))
		return;
	_shownID	= [shown copy];
	_shownCount = count;
	[self.delegate noteList:self didSelectNote:shown];
	if (count > 1 && [self.delegate respondsToSelector:@selector(noteList:didSelectNotes:)])
		[self.delegate noteList:self didSelectNotes:self.selectedNoteIDs];
}

- (NSArray<NSString *> *)selectedNoteIDs {
	if (!_selectedNoteID)
		return @[];
	NSMutableArray *ids = [_others.array mutableCopy];
	[ids addObject:_selectedNoteID];
	return ids;
}

// the rows on screen are still those of the same notes (typing in the note at the top): their cells
// take the new contents. reloadData would make every one of them anew, at each key. NO: it has to
- (BOOL)updateRowsInPlace {
	if (_table.numberOfRows != (NSInteger)_count || _table.rowHeight != (_showsInfo ? rowHeight3 : rowHeight2))
		return NO;
	NSMutableDictionary<NSNumber *, BRSNoteCell *> *cells = [NSMutableDictionary dictionary];
	__block BOOL same									  = YES;
	[_table enumerateAvailableRowViewsUsingBlock:^(NSTableRowView *view, NSInteger row) {
	  BRSNoteCell *cell = view.numberOfColumns ? [view viewAtColumn:0] : nil;
	  if (![cell isKindOfClass:BRSNoteCell.class] || ![cell.note.noteID isEqualToString:[self noteAtRow:row].noteID])
		  same = NO;
	  else
		  cells[@(row)] = cell;
	}];
	if (!same)
		return NO;
	[cells enumerateKeysAndObjectsUsingBlock:^(NSNumber *row, BRSNoteCell *cell, BOOL *stop) {
	  [self fillCell:cell row:row.integerValue];
	}];
	return YES;
}

- (void)reloadTable {
	if (!self.isViewLoaded)
		return;
	_quiet = YES;
	if (![self updateRowsInPlace]) {
		_table.rowHeight = _showsInfo ? rowHeight3 : rowHeight2;
		[_table reloadData];
	}
	// the other selected notes where they are now; gone from the list, they are no longer selected
	NSMutableIndexSet *rows = [NSMutableIndexSet indexSet];
	for (NSString *other in [_others.array copy]) { // a copy: the gone ones are taken out on the way
		const NSInteger r = [self rowOfNote:other hint:-1];
		if (r >= 0)
			[rows addIndex:(NSUInteger)r];
		else
			[_others removeObject:other];
	}
	if (_selectedRow >= 0)
		[rows addIndex:(NSUInteger)_selectedRow];
	else
		[_others removeAllObjects];
	if (rows.count)
		[_table selectRowIndexes:rows byExtendingSelection:NO];
	else
		[_table deselectAll:nil];
	_quiet			   = NO;
	_empty.stringValue = self.searching ? T(@"No Results") : T(@"No Notes");
	_empty.hidden	   = _count > 0;
}

- (void)reload {
	_reloadPending	   = NO;
	NSString *selected = _selectedNoteID;
	BRSNote *was	   = _selectedNote;
	NSInteger wasRow   = _selectedRow;
	[self fetch];
	NSString *noteID = selected;
	BRSNote *note	 = nil;
	NSInteger row	 = -1;
	if (selected) {
		row = [self rowOfNote:selected hint:wasRow];
		if (row >= 0)
			note = [self noteAtRow:row];
		else {
			BRSNote *now = [_library noteWithID:selected];
			if (now && was && now.trashed == was.trashed && [now.folderID isEqualToString:was.folderID])
				note = now; // only its text stopped matching (a search, a tag) as it is typed: it stays in the editor
			else if (_count) {
				// trashed, recovered, moved or purged: the note that took its row
				row	   = MIN(MAX(wasRow, 0), (NSInteger)_count - 1);
				note   = [self noteAtRow:row];
				noteID = note.noteID;
			} else
				noteID = nil;
		}
	}
	[self select:noteID note:note row:row scroll:NO];
}

// the first note of the list, or none
- (void)selectFirst {
	[_others removeAllObjects];
	BRSNote *first = [self noteAtRow:0];
	[self select:first.noteID note:first row:first ? 0 : -1 scroll:YES];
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
	// the order changes with an edit, so the rows are read again, not patched
	if ([info[BRSChangedNotesKey] count] || [info[BRSGoneNotesKey] count] || (_showsInfo && [info[BRSChangedFoldersKey] count]))
		[self setNeedsReload];
}

- (BRSSource *)source {
	return _source;
}

- (void)setSource:(BRSSource *)source {
	_source = source ? [source copy] : [BRSSource all];
	[self fetch];
	[self selectFirst];
}

- (NSString *)searchQuery {
	return _searchQuery;
}

- (void)setSearchQuery:(NSString *)searchQuery {
	NSString *query = searchQuery.length ? [searchQuery copy] : nil;
	if (query == _searchQuery || [query isEqualToString:_searchQuery])
		return;
	_searchQuery = query;
	[self fetch];
	// the note in the editor stays if it is in the list, else the best match
	NSInteger row = _selectedNoteID ? [self rowOfNote:_selectedNoteID hint:_selectedRow] : -1;
	[_others removeAllObjects];
	if (row >= 0)
		[self select:_selectedNoteID note:[self noteAtRow:row] row:row scroll:YES];
	else
		[self selectFirst];
}

- (void)selectNoteID:(NSString *)noteID {
	[_others removeAllObjects];
	NSInteger row = noteID ? [self rowOfNote:noteID hint:_selectedRow] : -1;
	BRSNote *note = row >= 0 ? [self noteAtRow:row] : noteID ? [_library noteWithID:noteID] : nil;
	[self select:noteID note:note row:row scroll:YES];
}

- (BOOL)selectListedNotes:(NSArray<NSString *> *)noteIDs {
	[self reload];
	NSMutableArray<NSString *> *listed = [NSMutableArray array];
	for (NSString *noteID in noteIDs)
		if ([self rowOfNote:noteID hint:-1] >= 0)
			[listed addObject:noteID];
	NSString *last = listed.lastObject;
	if (!last)
		return NO;
	[_others removeAllObjects];
	[_others addObjectsFromArray:listed];
	const NSInteger row = [self rowOfNote:last hint:-1];
	[self select:last note:[self noteAtRow:row] row:row scroll:YES];
	return YES;
}

- (void)setOrder:(BRSNoteOrder)order {
	_order = order;
	[_defaults setInteger:order forKey:orderKey];
	[self fetch];
	NSInteger row = _selectedNoteID ? [self rowOfNote:_selectedNoteID hint:-1] : -1;
	[self select:_selectedNoteID note:row >= 0 ? [self noteAtRow:row] : _selectedNote row:row scroll:YES];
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
	[self fetch];
	[_others removeAllObjects];
	NSInteger row = [self rowOfNote:noteID hint:0];
	[self select:noteID note:row >= 0 ? [self noteAtRow:row] : [_library noteWithID:noteID] row:row scroll:YES];
	return noteID;
}

- (void)tableViewSelectionDidChange:(NSNotification *)notification {
	if (_quiet)
		return;
	NSIndexSet *rows = _table.selectedRowIndexes;
	NSInteger row	 = _table.selectedRow; // the last one selected
	if (rows.count && ![rows containsIndex:(NSUInteger)row])
		row = (NSInteger)rows.lastIndex;
	BRSNote *note	= [self noteAtRow:row];
	_selectedNoteID = note.noteID;
	_selectedNote	= note;
	_selectedRow	= note ? row : -1;
	[_others removeAllObjects];
	[rows enumerateIndexesUsingBlock:^(NSUInteger r, BOOL *stop) {
	  NSString *other = [self noteAtRow:(NSInteger)r].noteID;
	  if (other && (NSInteger)r != row)
		  [self->_others addObject:other];
	}];
	[self tellDelegate];
}


/* ==== the table ==== */

- (NSInteger)numberOfRowsInTableView:(NSTableView *)tableView {
	return (NSInteger)_count;
}

- (NSView *)tableView:(NSTableView *)tableView viewForTableColumn:(NSTableColumn *)column row:(NSInteger)row {
	BRSNoteCell *cell = [tableView makeViewWithIdentifier:@"note" owner:self];
	if (!cell) {
		cell			= [[BRSNoteCell alloc] initWithFrame:NSZeroRect];
		cell.identifier = @"note";
	}
	[self fillCell:cell row:row];
	return cell;
}

- (void)fillCell:(BRSNoteCell *)cell row:(NSInteger)row {
	BRSNote *note = [self noteAtRow:row];
	cell.note	  = note;
	cell.search	  = self.searching;
	// sorted by creation, the list shows when each note was made
	NSDate *date = _order == BRSNoteOrderCreated && !self.searching ? note.created : note.updated;
	cell.date	 = date ? [BRSNoteListViewController stringForDate:date now:[NSDate date]] : @"";
	if (note.trashed && note.trashedAt) {
		cell.info		= [BRSNoteListViewController daysLeftForTrashedAt:note.trashedAt now:[NSDate date]];
		cell.infoSymbol = @"trash";
	} else if (_showsInfo && note) {
		cell.info		= _folderNames[note.folderID] ?: T(@"Notes");
		cell.infoSymbol = @"folder";
	} else {
		cell.info		= nil;
		cell.infoSymbol = nil;
	}
	cell.thumbnail = note.firstImageID ? [self thumbnailOf:note.firstImageID] : nil;
	[cell renderIfChanged];
}

- (nullable id<NSPasteboardWriting>)tableView:(NSTableView *)tableView pasteboardWriterForRow:(NSInteger)row {
	BRSNote *note = [self noteAtRow:row];
	return note ? [self pasteboardItemForNote:note.noteID] : nil;
}

- (NSPasteboardItem *)pasteboardItemForNote:(NSString *)noteID {
	NSPasteboardItem *item = [[NSPasteboardItem alloc] init];
	[item setString:noteID forType:BRSNotePasteboardType];
	// elsewhere (a text editor, Finder) the note is its Markdown
	NSString *text = [_library textOfNote:noteID error:NULL];
	if (text)
		[item setString:text forType:NSPasteboardTypeString];
	return item;
}


/* ==== thumbnails ==== */

// the middle square of the image, drawn at the row's size
static NSImage *_Nullable square(NSImage *image) {
	NSSize size = image.size;
	if (size.width <= 0 || size.height <= 0)
		return nil;
	CGFloat edge = MIN(size.width, size.height);
	NSRect from	 = NSMakeRect((size.width - edge) / 2, (size.height - edge) / 2, edge, edge);
	return [NSImage imageWithSize:NSMakeSize(thumbSide, thumbSide)
						  flipped:NO
				   drawingHandler:^BOOL(NSRect rect) {
					 [image drawInRect:rect fromRect:from operation:NSCompositingOperationCopy fraction:1];
					 return YES;
				   }];
}

- (nullable NSImage *)thumbnailOf:(NSString *)attachmentID {
	id cached = [_thumbs objectForKey:attachmentID];
	if (cached)
		return cached == NSNull.null ? nil : cached;
	BRSAttachment *a = [_library attachmentWithID:attachmentID error:NULL];
	NSImage *image	 = a.thumbPath ? [[NSImage alloc] initWithContentsOfFile:a.thumbPath] : nil;
	image			 = image ? square(image) : nil;
	// not arrived yet: BRSChangedAttachmentsKey brings it
	[_thumbs setObject:image ?: NSNull.null forKey:attachmentID];
	return image;
}

- (void)attachmentsArrived:(NSSet<NSString *> *)ids {
	for (NSString *a in ids)
		[_thumbs removeObjectForKey:a];
	if (!self.isViewLoaded)
		return;
	NSRange visible			= [_table rowsInRect:_table.visibleRect];
	NSMutableIndexSet *rows = [NSMutableIndexSet indexSet];
	for (NSUInteger row = visible.location; row < NSMaxRange(visible); row++) {
		NSString *image = [self noteAtRow:(NSInteger)row].firstImageID;
		if (image && [ids containsObject:image])
			[rows addIndex:row];
	}
	if (rows.count)
		[_table reloadDataForRowIndexes:rows columnIndexes:[NSIndexSet indexSetWithIndex:0]];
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

+ (NSAttributedString *)snippet:(NSString *)snippet font:(NSFont *)font color:(NSColor *)color {
	NSFont *bold				   = [NSFontManager.sharedFontManager convertFont:font toHaveTrait:NSBoldFontMask];
	NSDictionary *plain			   = @{NSFontAttributeName : font, NSForegroundColorAttributeName : color};
	NSDictionary *strong		   = @{NSFontAttributeName : bold, NSForegroundColorAttributeName : color};
	NSMutableAttributedString *out = [[NSMutableAttributedString alloc] init];
	BOOL match					   = NO;
	NSUInteger start = 0, length = snippet.length;
	for (NSUInteger i = 0; i <= length; i++) {
		unichar c = i < length ? [snippet characterAtIndex:i] : 0;
		if (i < length && c != 0x02 && c != 0x03)
			continue;
		if (i > start)
			[out appendAttributedString:[[NSAttributedString alloc]
												initWithString:[snippet substringWithRange:NSMakeRange(start, i - start)]
													attributes:match ? strong : plain]];
		match = c == 0x02 ? YES : c == 0x03 ? NO : match;
		start = i + 1;
	}
	return out;
}


/* ==== alerts ==== */

- (void)runAlert:(NSAlert *)alert then:(void (^_Nullable)(NSModalResponse response))done {
	NSWindow *window = self.isViewLoaded ? self.view.window : nil;
	if (window) {
		[alert beginSheetModalForWindow:window completionHandler:done];
		return;
	}
	NSModalResponse response = [alert runModal];
	if (done)
		done(response);
}

- (void)showError:(nullable NSError *)error {
	NSAlert *alert	  = [[NSAlert alloc] init];
	alert.messageText = error.localizedDescription ?: T(@"The note could not be changed.");
	[self runAlert:alert then:nil];
}


/* ==== actions ==== */

// the notes an action is for: of the context menu, its note, or all the selected ones if it is
// one of them (as Finder does); else the selected ones (as they are now)
- (NSArray<BRSNote *> *)notesFor:(id)sender {
	NSArray<NSString *> *ids = self.selectedNoteIDs;
	if ([sender isKindOfClass:NSMenuItem.class] && [[sender representedObject] isKindOfClass:NSString.class] &&
			![ids containsObject:[sender representedObject]])
		ids = @[ [sender representedObject] ];
	NSMutableArray *notes = [NSMutableArray array];
	for (NSString *noteID in ids) {
		BRSNote *note = [_library noteWithID:noteID];
		if (note)
			[notes addObject:note];
	}
	return notes;
}

// the one note of an action that takes one (the last selected of several)
- (nullable BRSNote *)noteFor:(id)sender {
	return [self notesFor:sender].lastObject;
}

// for each note; the first error is shown
- (void)forNotes:(NSArray<BRSNote *> *)notes do:(BOOL (^)(BRSNote *note, NSError **error))action {
	NSError *first = nil;
	for (BRSNote *note in notes) {
		NSError *error = nil;
		if (!action(note, &error))
			first = first ?: error;
	}
	if (first)
		[self showError:first];
}

- (IBAction)togglePinned:(id)sender {
	NSMutableArray<BRSNote *> *notes = [NSMutableArray array];
	for (BRSNote *note in [self notesFor:sender])
		if (!note.trashed)
			[notes addObject:note];
	// pins them all unless all are pinned, as Notes does
	const BOOL pin	= [notes indexOfObjectPassingTest:^BOOL(BRSNote *n, NSUInteger i, BOOL *stop) {
	  return !n.pinned;
	}] != NSNotFound;
	BRSLibrary *lib = _library;
	[self forNotes:notes
				do:^BOOL(BRSNote *note, NSError **error) {
				  return note.pinned == pin || [lib pinNote:note.noteID pinned:pin error:error];
				}];
}

// the window gives its parts one; alone, a part has its own
- (BRSTrashUndo *)trashUndo {
	if (!_trashUndo)
		_trashUndo = [[BRSTrashUndo alloc] initWithLibrary:_library];
	return _trashUndo;
}

- (IBAction)trashNote:(id)sender {
	NSArray<BRSNote *> *notes = [self notesFor:sender];
	if (!notes.count)
		return;
	// in Recently Deleted, delete means for good
	if (notes.lastObject.trashed) {
		[self purgeNote:sender];
		return;
	}
	NSError *error = nil;
	if (![self.trashUndo trashNotes:[notes valueForKey:@"noteID"] error:&error])
		[self showError:error];
}

- (IBAction)delete:(id)sender {
	[self trashNote:sender];
}

- (IBAction)restoreNote:(id)sender {
	BRSLibrary *lib = _library;
	[self forNotes:[self notesFor:sender]
				do:^BOOL(BRSNote *note, NSError **error) {
				  return !note.trashed || [lib restoreNote:note.noteID error:error];
				}];
}

- (IBAction)purgeNote:(id)sender {
	NSMutableArray<NSString *> *ids = [NSMutableArray array];
	BRSNote *last					= nil;
	for (BRSNote *note in [self notesFor:sender])
		if (note.trashed) {
			[ids addObject:note.noteID];
			last = note;
		}
	if (!ids.count)
		return;
	NSAlert *alert = [[NSAlert alloc] init];
	alert.messageText =
			ids.count == 1 ? [NSString stringWithFormat:T(@"Delete “%@” permanently?"), last.title.length ? last.title : T(@"New Note")]
						   : [NSString localizedStringWithFormat:T(@"Delete %lu notes permanently?"), (unsigned long)ids.count];
	alert.informativeText										 = T(@"You can’t undo this action.");
	[alert addButtonWithTitle:T(@"Delete")].hasDestructiveAction = YES;
	[alert addButtonWithTitle:T(@"Cancel")];
	__weak BRSNoteListViewController *weak = self;
	[self runAlert:alert
			  then:^(NSModalResponse response) {
				BRSNoteListViewController *strong = weak;
				if (!strong || response != NSAlertFirstButtonReturn)
					return;
				NSError *first = nil;
				for (NSString *noteID in ids) {
					NSError *error = nil;
					if (![strong->_library purgeNote:noteID error:&error])
						first = first ?: error;
				}
				if (first)
					[strong showError:first];
			  }];
}

- (IBAction)moveNoteToFolder:(NSMenuItem *)sender {
	NSArray<NSString *> *pair = sender.representedObject; // note, folder
	if (![pair isKindOfClass:NSArray.class] || pair.count != 2)
		return;
	// the clicked note, or all the selected ones if it is one of them
	NSArray<NSString *> *ids = [self.selectedNoteIDs containsObject:pair[0]] ? self.selectedNoteIDs : @[ pair[0] ];
	NSMutableArray *notes	 = [NSMutableArray array];
	for (NSString *noteID in ids) {
		BRSNote *note = [_library noteWithID:noteID];
		if (note)
			[notes addObject:note];
	}
	BRSLibrary *lib = _library;
	NSString *to	= pair[1];
	[self forNotes:notes
				do:^BOOL(BRSNote *note, NSError **error) {
				  return (!note.trashed || [lib restoreNote:note.noteID error:error]) && [lib moveNote:note.noteID toFolder:to error:error];
				}];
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

- (IBAction)openNoteInNewWindow:(id)sender {
	for (BRSNote *note in [self notesFor:sender])
		[BRSNoteWindowController openNote:note.noteID library:_library];
}

- (void)openClicked:(id)sender {
	BRSNote *note = [self noteAtRow:_table.clickedRow];
	if (note)
		[BRSNoteWindowController openNote:note.noteID library:_library];
}

- (IBAction)copy:(id)sender {
	NSMutableArray *items = [NSMutableArray array];
	for (BRSNote *note in [self notesFor:sender])
		[items addObject:[self pasteboardItemForNote:note.noteID]];
	if (!items.count)
		return;
	[NSPasteboard.generalPasteboard clearContents];
	[NSPasteboard.generalPasteboard writeObjects:items];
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
	NSOpenPanel *panel					   = [NSOpenPanel openPanel];
	panel.allowsMultipleSelection		   = YES;
	panel.canChooseDirectories			   = NO;
	panel.allowedContentTypes			   = textTypes();
	panel.prompt						   = T(@"Import");
	panel.message						   = T(@"Each file becomes a note.");
	__weak BRSNoteListViewController *weak = self;
	void (^done)(NSModalResponse)		   = ^(NSModalResponse response) {
	  BRSNoteListViewController *strong = weak;
	  NSError *error					= nil;
	  if (strong && response == NSModalResponseOK) {
		  [strong importFilesAtURLs:panel.URLs error:&error];
		  if (error)
			  [strong showError:error];
	  }
	};
	NSWindow *window = self.isViewLoaded ? self.view.window : nil;
	if (window)
		[panel beginSheetModalForWindow:window completionHandler:done];
	else
		done([panel runModal]);
}

- (NSArray<NSString *> *)importFilesAtURLs:(NSArray<NSURL *> *)urls error:(NSError **)error {
	NSMutableArray *created = [NSMutableArray array];
	NSError *first			= nil;
	for (NSURL *url in urls) {
		NSError *e			  = nil;
		NSStringEncoding used = 0;
		NSString *text		  = [NSString stringWithContentsOfURL:url usedEncoding:&used error:&e];
		if (!text) {
			// no BOM and not UTF-8: an old Windows text, most likely Cyrillic
			NSData *data = [NSData dataWithContentsOfURL:url options:0 error:&e];
			text		 = data ? [[NSString alloc] initWithData:data encoding:NSWindowsCP1251StringEncoding] : nil;
		}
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
		[self fetch];
		[self selectNoteID:created.lastObject];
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

- (IBAction)exportMarkdown:(id)sender {
	NSArray<BRSNote *> *notes = [self notesFor:sender];
	if (notes.count > 1) {
		[self exportNotesToChosenFolder:notes];
		return;
	}
	BRSNote *note = notes.lastObject;
	if (!note)
		return;
	NSString *noteID					   = note.noteID;
	NSSavePanel *panel					   = [NSSavePanel savePanel];
	panel.nameFieldStringValue			   = fileNameFor(note);
	panel.canCreateDirectories			   = YES;
	UTType *markdown					   = [UTType typeWithFilenameExtension:@"md"];
	panel.allowedContentTypes			   = @[ markdown ?: UTTypePlainText ];
	__weak BRSNoteListViewController *weak = self;
	void (^done)(NSModalResponse)		   = ^(NSModalResponse response) {
	  BRSNoteListViewController *strong = weak;
	  NSError *error					= nil;
	  if (strong && response == NSModalResponseOK && panel.URL && ![strong exportNote:noteID toURL:panel.URL error:&error])
		  [strong showError:error];
	};
	NSWindow *window = self.isViewLoaded ? self.view.window : nil;
	if (window)
		[panel beginSheetModalForWindow:window completionHandler:done];
	else
		done([panel runModal]);
}

// several notes: a file each in a folder the user picks
- (void)exportNotesToChosenFolder:(NSArray<BRSNote *> *)notes {
	NSArray<NSString *> *ids			   = [notes valueForKey:@"noteID"];
	NSOpenPanel *panel					   = [NSOpenPanel openPanel];
	panel.canChooseFiles				   = NO;
	panel.canChooseDirectories			   = YES;
	panel.canCreateDirectories			   = YES;
	panel.prompt						   = T(@"Export");
	panel.message						   = T(@"Each note becomes a Markdown file in the folder.");
	__weak BRSNoteListViewController *weak = self;
	void (^done)(NSModalResponse)		   = ^(NSModalResponse response) {
	  BRSNoteListViewController *strong = weak;
	  NSError *error					= nil;
	  if (strong && response == NSModalResponseOK && panel.URL && ![strong exportNotes:ids toFolder:panel.URL error:&error])
		  [strong showError:error];
	};
	NSWindow *window = self.isViewLoaded ? self.view.window : nil;
	if (window)
		[panel beginSheetModalForWindow:window completionHandler:done];
	else
		done([panel runModal]);
}

- (BOOL)exportNotes:(NSArray<NSString *> *)noteIDs toFolder:(NSURL *)folder error:(NSError **)error {
	NSMutableSet<NSString *> *used = [NSMutableSet set];
	BOOL ok						   = YES;
	for (NSString *noteID in noteIDs) {
		BRSNote *note = [_library noteWithID:noteID];
		if (!note)
			continue;
		// "Title.md", "Title 2.md", ...: never over another file
		NSString *file = fileNameFor(note), *base = file.stringByDeletingPathExtension;
		for (NSUInteger n = 2; [used containsObject:file.lowercaseString] ||
							   [NSFileManager.defaultManager fileExistsAtPath:[folder URLByAppendingPathComponent:file].path];
				n++)
			file = [[NSString stringWithFormat:@"%@ %lu", base, (unsigned long)n] stringByAppendingPathExtension:@"md"];
		[used addObject:file.lowercaseString];
		NSError *e = nil;
		if (![self exportNote:noteID toURL:[folder URLByAppendingPathComponent:file] error:&e]) {
			if (ok && error)
				*error = e;
			ok = NO;
		}
	}
	return ok;
}

- (BOOL)exportNote:(NSString *)noteID toURL:(NSURL *)url error:(NSError **)error {
	NSString *text = [_library textOfNote:noteID error:error];
	return text && [text writeToURL:url atomically:YES encoding:NSUTF8StringEncoding error:error];
}


/* ==== validation and the context menu ==== */

- (BOOL)validateAction:(SEL)action sender:(id)sender {
	if (action == @selector(importMarkdown:) || action == @selector(moveNoteToFolder:))
		return YES;
	if (action == @selector(sortByUpdated:) || action == @selector(sortByCreated:) || action == @selector(sortByTitle:))
		return !self.searching;
	BRSNote *note = [self noteFor:sender];
	if (action == @selector(restoreNote:) || action == @selector(purgeNote:))
		return note.trashed;
	if (action == @selector(togglePinned:))
		return note && !note.trashed;
	if (action == @selector(trashNote:) || action == @selector(delete:) || action == @selector(openNoteInNewWindow:) ||
			action == @selector(exportMarkdown:) || action == @selector(copy:))
		return note != nil;
	return YES;
}

- (BOOL)validateMenuItem:(NSMenuItem *)item {
	SEL action = item.action;
	if (action == @selector(sortByUpdated:))
		item.state = _order == BRSNoteOrderUpdated ? NSControlStateValueOn : NSControlStateValueOff;
	else if (action == @selector(sortByCreated:))
		item.state = _order == BRSNoteOrderCreated ? NSControlStateValueOn : NSControlStateValueOff;
	else if (action == @selector(sortByTitle:))
		item.state = _order == BRSNoteOrderTitle ? NSControlStateValueOn : NSControlStateValueOff;
	else if (action == @selector(togglePinned:)) {
		// Unpin only if all of them are pinned (it pins them all otherwise)
		NSArray<BRSNote *> *notes = [self notesFor:item];
		const BOOL allPinned	  = notes.count && [notes indexOfObjectPassingTest:^BOOL(BRSNote *n, NSUInteger i, BOOL *stop) {
		  return !n.pinned;
		}] == NSNotFound;
		item.title				  = allPinned ? T(@"Unpin Note") : T(@"Pin Note");
	}
	return [self validateAction:action sender:item];
}

- (BOOL)validateToolbarItem:(NSToolbarItem *)item {
	return [self validateAction:item.action sender:item];
}

static NSMenuItem *menuItem(NSMenu *menu, NSString *title, SEL action, id target, id _Nullable object) {
	NSMenuItem *it		 = [menu addItemWithTitle:title action:action keyEquivalent:@""];
	it.target			 = target;
	it.representedObject = object;
	return it;
}

- (void)menuNeedsUpdate:(NSMenu *)menu {
	[menu removeAllItems];
	BRSNote *note = [self noteAtRow:_table.clickedRow];
	if (!note)
		return;
	NSString *noteID = note.noteID;
	menuItem(menu, T(@"Open in New Window"), @selector(openNoteInNewWindow:), self, noteID);
	[menu addItem:NSMenuItem.separatorItem];
	if (!note.trashed)
		menuItem(menu, note.pinned ? T(@"Unpin Note") : T(@"Pin Note"), @selector(togglePinned:), self, noteID);

	// a folder is left out only when every note the item moves is in it already
	NSMenuItem *probe		  = [[NSMenuItem alloc] init];
	probe.representedObject	  = noteID;
	NSArray<BRSNote *> *moved = [self notesFor:probe];
	NSMenu *folders			  = [[NSMenu alloc] initWithTitle:T(@"Move To")];
	for (BRSFolder *f in [_library folders]) {
		BOOL allThere = YES;
		for (BRSNote *n in moved)
			if (n.trashed || ![f.folderID isEqualToString:n.folderID])
				allThere = NO;
		if (allThere)
			continue;
		NSMenuItem *it = menuItem(folders, f.isDefault ? T(@"Notes") : f.name, @selector(moveNoteToFolder:), self, @[ noteID, f.folderID ]);
		it.image	   = [NSImage imageWithSystemSymbolName:@"folder" accessibilityDescription:nil];
	}
	if (folders.numberOfItems)
		menuItem(menu, T(@"Move To"), NULL, nil, nil).submenu = folders;

	menuItem(menu, T(@"Export as Markdown…"), @selector(exportMarkdown:), self, noteID);
	menuItem(menu, T(@"Copy"), @selector(copy:), self, noteID);
	[menu addItem:NSMenuItem.separatorItem];
	if (note.trashed) {
		menuItem(menu, T(@"Recover"), @selector(restoreNote:), self, noteID);
		menuItem(menu, T(@"Delete Permanently…"), @selector(purgeNote:), self, noteID);
	} else
		menuItem(menu, T(@"Delete"), @selector(trashNote:), self, noteID);
}

@end
