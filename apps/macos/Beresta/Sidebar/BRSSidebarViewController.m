#import "Sidebar/BRSSidebarViewController.h"

#import "App/BRSActions.h"
#import "NoteList/BRSNoteListViewController.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sidebar", nil)

// the selected source: {kind, value}
static NSString *const sourceKey = @"BRSSidebarSource";
// a folder dragged to another place among the folders: its id (within the sidebar only)
static NSPasteboardType const folderType = @"net.jlab13.beresta.folder";


/* ==== rows ==== */

typedef NS_ENUM(NSInteger, BRSSidebarRow) {
	BRSSidebarRowHeader,
	BRSSidebarRowAll,
	BRSSidebarRowFolder,
	BRSSidebarRowTrash,
	BRSSidebarRowTag,
};

@interface BRSSidebarItem : NSObject
@property BRSSidebarRow kind;
@property(copy) NSString *title;
@property(copy, nullable) BRSSource *source;
@property NSUInteger count;
@property(copy) NSArray<BRSSidebarItem *> *children; // a header's rows
@property BOOL collapsed;							 // a header the user collapsed
@property(readonly) BOOL renamable;
@end

@implementation BRSSidebarItem

+ (instancetype)row:(BRSSidebarRow)row title:(NSString *)title source:(nullable BRSSource *)source count:(NSUInteger)count {
	BRSSidebarItem *it = [[self alloc] init];
	it.kind			   = row;
	it.title		   = title;
	it.source		   = source;
	it.count		   = count;
	it.children		   = @[];
	return it;
}

// the default folder cannot be renamed, moved or deleted
- (BOOL)renamable {
	return _kind == BRSSidebarRowFolder && _source.value.length > 0;
}

@end


// a source's row: an icon, the title, the count on the right
@interface BRSSidebarCell : NSTableCellView
@property(readonly) NSTextField *countField;
@end

@implementation BRSSidebarCell

- (instancetype)initWithFrame:(NSRect)frame {
	if (!(self = [super initWithFrame:frame]))
		return nil;
	NSImageView *image = [[NSImageView alloc] init];
	NSTextField *text  = [NSTextField labelWithString:@""];
	_countField		   = [NSTextField labelWithString:@""];
	text.lineBreakMode = NSLineBreakByTruncatingTail;
	[text setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
	_countField.textColor = NSColor.secondaryLabelColor;
	_countField.font	  = [NSFont monospacedDigitSystemFontOfSize:NSFont.smallSystemFontSize weight:NSFontWeightRegular];
	_countField.alignment = NSTextAlignmentRight;
	[_countField setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
	[_countField setContentCompressionResistancePriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
	for (NSView *v in @[ image, text, _countField ]) {
		v.translatesAutoresizingMaskIntoConstraints = NO;
		[self addSubview:v];
	}
	self.imageView = image;
	self.textField = text;
	[NSLayoutConstraint activateConstraints:@[
		[image.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:2],
		[image.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
		[image.widthAnchor constraintEqualToConstant:18],
		[text.leadingAnchor constraintEqualToAnchor:image.trailingAnchor constant:5],
		[text.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
		[_countField.leadingAnchor constraintGreaterThanOrEqualToAnchor:text.trailingAnchor constant:6],
		[_countField.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-4],
		[_countField.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
	]];
	return self;
}

@end


// ⌫ deletes the selected folder, as in Finder; Return and Tab move to the list
@interface BRSSidebarOutlineView : NSOutlineView
@end

@implementation BRSSidebarOutlineView

- (void)keyDown:(NSEvent *)event {
	NSString *chars					= event.charactersIgnoringModifiers;
	unichar c						= chars.length ? [chars characterAtIndex:0] : 0;
	const NSEventModifierFlags mods = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask &
									  ~(NSEventModifierFlagFunction | NSEventModifierFlagCapsLock);
	if ((c == NSDeleteCharacter || c == NSDeleteFunctionKey) && (mods == 0 || mods == NSEventModifierFlagCommand)) {
		[self tryToPerform:@selector(delete:) with:self];
		return;
	}
	// Tab and Return go on to the list (while a name is edited they are its field's)
	const BOOL enter = (c == '\r' || c == NSEnterCharacter) && self.selectedRow >= 0;
	if ((c == '\t' || enter) && !(mods & ~NSEventModifierFlagNumericPad) && [self tryToPerform:@selector(focusNoteList:) with:self])
		return;
	[super keyDown:event];
}

@end


/* ==== the controller ==== */

@interface BRSSidebarViewController () <NSOutlineViewDataSource, NSOutlineViewDelegate, NSTextFieldDelegate, NSMenuDelegate,
		NSMenuItemValidation, BRSActions>
@end

static BRSSource *_Nullable sourceFromPlist(NSDictionary *d) {
	if (![d isKindOfClass:NSDictionary.class])
		return nil;
	NSNumber *kind	= d[@"kind"];
	NSString *value = d[@"value"];
	if (![kind isKindOfClass:NSNumber.class] || ![value isKindOfClass:NSString.class])
		return nil;
	switch (kind.integerValue) {
	case BRSSourceAll:
		return [BRSSource all];
	case BRSSourceFolder:
		return [BRSSource folder:value];
	case BRSSourceTag:
		return value.length ? [BRSSource tag:value] : nil;
	case BRSSourceTrash:
		return [BRSSource trash];
	}
	return nil;
}

@implementation BRSSidebarViewController {
	NSScrollView *_scroll;
	NSLayoutConstraint *_scrollBottom;
	BRSLibrary *_library;
	NSUserDefaults *_defaults;
	BRSSidebarOutlineView *_outline;
	BRSSidebarItem *_foldersHeader, *_tagsHeader; // kept across reloads: their collapsed state
	NSArray<BRSSidebarItem *> *_roots;
	NSUInteger _allCount, _trashCount;
	BOOL _quiet; // the selection changes by code: not the user's
	BOOL _stale; // a change came while a folder was being renamed
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	return [self initWithLibrary:library defaults:NSUserDefaults.standardUserDefaults];
}

- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults {
	if (!(self = [super initWithNibName:nil bundle:nil]))
		return nil;
	_library	   = library;
	_defaults	   = defaults;
	_foldersHeader = [BRSSidebarItem row:BRSSidebarRowHeader title:T(@"Folders") source:nil count:0];
	_tagsHeader	   = [BRSSidebarItem row:BRSSidebarRowHeader title:T(@"Tags") source:nil count:0];
	[self rebuild];
	// the main window hands the source to the list right after init: restore it now
	BRSSource *saved = sourceFromPlist([defaults dictionaryForKey:sourceKey]);
	_selectedSource	 = saved && [self itemForSource:saved] ? saved : [BRSSource all];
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
	_outline			  = [[BRSSidebarOutlineView alloc] initWithFrame:NSMakeRect(0, 0, 220, 400)];
	NSTableColumn *column = [[NSTableColumn alloc] initWithIdentifier:@"source"];
	column.resizingMask	  = NSTableColumnAutoresizingMask;
	column.width		  = _outline.frame.size.width; // the column then follows the outline's width
	[_outline addTableColumn:column];
	_outline.outlineTableColumn		 = column;
	_outline.headerView				 = nil;
	_outline.style					 = NSTableViewStyleSourceList;
	_outline.floatsGroupRows		 = NO;
	_outline.allowsEmptySelection	 = NO;
	_outline.columnAutoresizingStyle = NSTableViewFirstColumnOnlyAutoresizingStyle;
	_outline.dataSource				 = self;
	_outline.delegate				 = self;
	_outline.target					 = self;
	_outline.doubleAction			 = @selector(doubleClicked:);
	_outline.menu					 = [[NSMenu alloc] initWithTitle:@""];
	_outline.menu.delegate			 = self;
	_outline.accessibilityLabel		 = T(@"Folders");
	[_outline registerForDraggedTypes:@[ BRSNotePasteboardType, folderType ]];
	[_outline setDraggingSourceOperationMask:NSDragOperationMove forLocal:YES];

	NSScrollView *scroll							 = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 220, 400)];
	scroll.documentView								 = _outline;
	scroll.drawsBackground							 = NO;
	scroll.hasVerticalScroller						 = YES;
	scroll.autohidesScrollers						 = YES;
	scroll.translatesAutoresizingMaskIntoConstraints = NO;

	// the outline over an optional footer (the state of sync, as at the foot of Apple Notes)
	NSView *root = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 220, 400)];
	[root addSubview:scroll];
	_scrollBottom = [scroll.bottomAnchor constraintEqualToAnchor:root.bottomAnchor];
	[NSLayoutConstraint activateConstraints:@[
		[scroll.topAnchor constraintEqualToAnchor:root.topAnchor],
		[scroll.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
		[scroll.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
		_scrollBottom,
	]];
	_scroll	  = scroll;
	self.view = root;
	[self reloadOutline];
}

- (void)viewDidLayout {
	[super viewDidLayout];
	[_outline sizeLastColumnToFit]; // the rows' text as wide as the pane
}

- (void)setFooterView:(NSView *)footer {
	[self view];
	[_footerView removeFromSuperview];
	_footerView			 = footer;
	_scrollBottom.active = NO;
	if (!footer) {
		_scrollBottom		 = [_scroll.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor];
		_scrollBottom.active = YES;
		return;
	}
	footer.translatesAutoresizingMaskIntoConstraints = NO;
	[self.view addSubview:footer];
	_scrollBottom = [_scroll.bottomAnchor constraintEqualToAnchor:footer.topAnchor constant:-4];
	[NSLayoutConstraint activateConstraints:@[
		_scrollBottom,
		[footer.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor constant:10],
		[footer.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor constant:-10],
		[footer.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor constant:-8],
		[footer.heightAnchor constraintEqualToConstant:22],
	]];
}

- (NSOutlineView *)outlineView {
	[self view];
	return _outline;
}


/* ==== the model ==== */

static NSString *symbolOf(BRSSidebarRow row) {
	switch (row) {
	case BRSSidebarRowAll:
		return @"note.text";
	case BRSSidebarRowFolder:
		return @"folder";
	case BRSSidebarRowTrash:
		return @"trash";
	case BRSSidebarRowTag:
		return @"number";
	case BRSSidebarRowHeader:
		break;
	}
	return @"questionmark";
}

// reads the folders, tags and counts (the views are not touched)
- (void)rebuild {
	_allCount	= [_library noteCountForQuery:nil];
	_trashCount = [_library noteCountForQuery:[[BRSSource trash] queryWithOrder:BRSNoteOrderUpdated]];

	NSMutableArray *rows = [NSMutableArray array];
	[rows addObject:[BRSSidebarItem row:BRSSidebarRowAll title:T(@"All Notes") source:[BRSSource all] count:_allCount]];
	for (BRSFolder *f in [_library folders])
		[rows addObject:[BRSSidebarItem row:BRSSidebarRowFolder
									  title:f.isDefault ? T(@"Notes") : f.name
									 source:[BRSSource folder:f.folderID]
									  count:f.noteCount]];
	// an empty Recently Deleted stays while selected, not to pull the ground from under the user
	if (_trashCount || _selectedSource.kind == BRSSourceTrash)
		[rows addObject:[BRSSidebarItem row:BRSSidebarRowTrash title:T(@"Recently Deleted") source:[BRSSource trash] count:_trashCount]];
	_foldersHeader.children = rows;

	NSMutableArray *tags = [NSMutableArray array];
	for (BRSTag *t in [_library tags])
		[tags addObject:[BRSSidebarItem row:BRSSidebarRowTag
									  title:[@"#" stringByAppendingString:t.name]
									 source:[BRSSource tag:t.name]
									  count:t.noteCount]];
	_tagsHeader.children = tags;
	_roots				 = tags.count ? @[ _foldersHeader, _tagsHeader ] : @[ _foldersHeader ];
}

- (nullable BRSSidebarItem *)itemForSource:(BRSSource *)source {
	for (BRSSidebarItem *header in _roots)
		for (BRSSidebarItem *it in header.children) {
			if (it.source.kind != source.kind)
				continue;
			// tags match as the core matches them, whatever the case
			if (source.kind == BRSSourceTag ? [it.source.value caseInsensitiveCompare:source.value] == NSOrderedSame
											: [it.source isEqual:source])
				return it;
		}
	return nil;
}

- (NSArray<BRSSource *> *)sources {
	NSMutableArray *out = [NSMutableArray array];
	for (BRSSidebarItem *header in _roots)
		for (BRSSidebarItem *it in header.children)
			[out addObject:it.source];
	return out;
}

- (NSString *)titleOfSource:(BRSSource *)source {
	return [self itemForSource:source].title;
}

- (NSUInteger)countOfSource:(BRSSource *)source {
	BRSSidebarItem *it = [self itemForSource:source];
	return it ? it.count : NSNotFound;
}

- (NSUInteger)folderRowCount {
	NSUInteger n = 0;
	for (BRSSidebarItem *it in _foldersHeader.children)
		n += it.kind == BRSSidebarRowFolder;
	return n;
}

- (void)save {
	[_defaults setObject:@{@"kind" : @(_selectedSource.kind), @"value" : _selectedSource.value ?: @""} forKey:sourceKey];
}


/* ==== reloading ==== */

- (void)reload {
	if (self.isEditing) {
		_stale = YES;
		return;
	}
	_stale = NO;
	[self rebuild];
	BOOL gone = ![self itemForSource:_selectedSource];
	if (gone) {
		// the folder was deleted (here or on another device), the tag left its last note
		_selectedSource = [BRSSource all];
		[self save];
	}
	[self reloadOutline];
	if (gone)
		[self.delegate sidebar:self didSelectSource:_selectedSource];
}

- (void)reloadOutline {
	if (!self.isViewLoaded)
		return;
	_quiet = YES;
	[_outline reloadData];
	for (BRSSidebarItem *header in _roots)
		if (!header.collapsed)
			[_outline expandItem:header];
	_quiet = NO;
	[self showSelection];
}

- (void)showSelection {
	if (!self.isViewLoaded)
		return;
	_quiet		  = YES;
	NSInteger row = [_outline rowForItem:[self itemForSource:_selectedSource]];
	if (row >= 0) {
		[_outline selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)row] byExtendingSelection:NO];
		[_outline scrollRowToVisible:row];
	} else
		[_outline deselectAll:nil];
	_quiet = NO;
}

- (void)libraryDidChange:(NSNotification *)note {
	NSDictionary *info = note.userInfo;
	BOOL changed	   = [info[BRSChangedFoldersKey] count] || [info[BRSTagsChangedKey] boolValue] || [info[BRSGoneNotesKey] count];
	// typing changes notes every second: reload only when a count moved
	if (!changed && [info[BRSChangedNotesKey] count])
		changed = [_library noteCountForQuery:nil] != _allCount ||
				  [_library noteCountForQuery:[[BRSSource trash] queryWithOrder:BRSNoteOrderUpdated]] != _trashCount;
	if (changed)
		[self reload];
}


/* ==== selection ==== */

- (void)selectSource:(BRSSource *)source {
	BOOL fromTrash	= _selectedSource.kind == BRSSourceTrash;
	_selectedSource = [source copy];
	[self save];
	if ((fromTrash || source.kind == BRSSourceTrash) && !_trashCount) {
		[self rebuild];
		[self reloadOutline];
	} else
		[self showSelection];
}

- (void)outlineViewSelectionDidChange:(NSNotification *)note {
	if (_quiet)
		return;
	BRSSidebarItem *it = _outline.selectedRow >= 0 ? [_outline itemAtRow:_outline.selectedRow] : nil;
	if (!it.source || [it.source isEqual:_selectedSource])
		return;
	BOOL fromTrash	= _selectedSource.kind == BRSSourceTrash;
	_selectedSource = it.source;
	[self save];
	[self.delegate sidebar:self didSelectSource:_selectedSource];
	if (fromTrash && !_trashCount)
		[self reload]; // the empty Recently Deleted was there only while selected
}


/* ==== the outline ==== */

- (NSInteger)outlineView:(NSOutlineView *)outline numberOfChildrenOfItem:(nullable id)item {
	return item ? (NSInteger)[item children].count : (NSInteger)_roots.count;
}

- (id)outlineView:(NSOutlineView *)outline child:(NSInteger)index ofItem:(nullable id)item {
	return item ? [item children][(NSUInteger)index] : _roots[(NSUInteger)index];
}

- (BOOL)outlineView:(NSOutlineView *)outline isItemExpandable:(id)item {
	return ((BRSSidebarItem *)item).kind == BRSSidebarRowHeader;
}

- (BOOL)outlineView:(NSOutlineView *)outline isGroupItem:(id)item {
	return ((BRSSidebarItem *)item).kind == BRSSidebarRowHeader;
}

- (BOOL)outlineView:(NSOutlineView *)outline shouldSelectItem:(id)item {
	return ((BRSSidebarItem *)item).kind != BRSSidebarRowHeader;
}

- (void)outlineViewItemDidCollapse:(NSNotification *)note {
	if (!_quiet)
		[note.userInfo[@"NSObject"] setCollapsed:YES];
}

- (void)outlineViewItemDidExpand:(NSNotification *)note {
	if (!_quiet)
		[note.userInfo[@"NSObject"] setCollapsed:NO];
}

- (NSView *)outlineView:(NSOutlineView *)outline viewForTableColumn:(nullable NSTableColumn *)column item:(id)item {
	BRSSidebarItem *it = item;
	if (it.kind == BRSSidebarRowHeader) {
		NSTableCellView *cell = [outline makeViewWithIdentifier:@"header" owner:self];
		if (!cell) {
			cell										   = [[NSTableCellView alloc] init];
			cell.identifier								   = @"header";
			NSTextField *text							   = [NSTextField labelWithString:@""];
			text.translatesAutoresizingMaskIntoConstraints = NO;
			[cell addSubview:text];
			cell.textField = text;
			[NSLayoutConstraint activateConstraints:@[
				[text.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:2],
				[text.trailingAnchor constraintLessThanOrEqualToAnchor:cell.trailingAnchor],
				[text.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
			]];
		}
		cell.textField.stringValue = it.title;
		return cell;
	}
	BRSSidebarCell *cell = [outline makeViewWithIdentifier:@"source" owner:self];
	if (!cell) {
		cell			= [[BRSSidebarCell alloc] initWithFrame:NSZeroRect];
		cell.identifier = @"source";
	}
	cell.textField.stringValue	= it.title;
	cell.textField.editable		= it.renamable;
	cell.textField.delegate		= self;
	cell.imageView.image		= [NSImage imageWithSystemSymbolName:symbolOf(it.kind) accessibilityDescription:nil];
	cell.countField.stringValue = it.count ? [NSString localizedStringWithFormat:@"%lu", (unsigned long)it.count] : @"";
	cell.countField.hidden		= it.count == 0;
	return cell;
}


/* ==== folders ==== */

- (nullable NSString *)createFolderWithError:(NSError **)error {
	// a rename in progress ends first, so the new row is there to rename
	if (self.isEditing)
		[_outline.window makeFirstResponder:_outline];
	NSMutableSet *taken = [NSMutableSet set];
	for (BRSFolder *f in [_library folders])
		[taken addObject:f.name.lowercaseString];
	NSString *base = T(@"New Folder"), *name = base;
	for (NSUInteger i = 2; [taken containsObject:name.lowercaseString]; i++)
		name = [NSString stringWithFormat:@"%@ %lu", base, (unsigned long)i];
	NSString *folderID = [_library createFolderNamed:name error:error];
	if (!folderID)
		return nil;

	_selectedSource = [BRSSource folder:folderID];
	[self save];
	_foldersHeader.collapsed = NO;
	[self reload];
	[self.delegate sidebar:self didSelectSource:_selectedSource];
	if (self.isViewLoaded)
		[self beginRenameAtRow:[_outline rowForItem:[self itemForSource:_selectedSource]]];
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

// the window gives its parts one; alone, a part has its own
- (BRSTrashUndo *)trashUndo {
	if (!_trashUndo)
		_trashUndo = [[BRSTrashUndo alloc] initWithLibrary:_library];
	return _trashUndo;
}

- (BOOL)dropNotes:(NSArray<NSString *> *)noteIDs onSource:(BRSSource *)source {
	BOOL done = source.kind == BRSSourceTrash && [self.trashUndo trashNotes:noteIDs error:NULL];
	for (NSString *noteID in noteIDs) {
		if (source.kind != BRSSourceFolder)
			continue;
		BRSNote *note = [_library noteWithID:noteID];
		if (!note)
			continue;
		// out of the trash and into the folder
		if (note.trashed && ![_library restoreNote:noteID error:NULL])
			continue;
		done |= [_library moveNote:noteID toFolder:source.value error:NULL];
	}
	if (done)
		[self reload];
	return done;
}


/* ==== renaming in place ==== */

- (BOOL)isEditing {
	if (!self.isViewLoaded)
		return NO;
	NSResponder *r = _outline.window.firstResponder;
	if (![r isKindOfClass:NSTextView.class] || !((NSTextView *)r).isFieldEditor)
		return NO;
	id field = ((NSTextView *)r).delegate;
	return [field isKindOfClass:NSView.class] && [(NSView *)field isDescendantOf:_outline];
}

- (void)beginRenameAtRow:(NSInteger)row {
	BRSSidebarItem *it = row >= 0 ? [_outline itemAtRow:row] : nil;
	if (!it.renamable || !_outline.window)
		return;
	[_outline selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)row] byExtendingSelection:NO];
	[_outline scrollRowToVisible:row];
	[_outline editColumn:0 row:row withEvent:nil select:YES];
}

- (void)doubleClicked:(id)sender {
	[self beginRenameAtRow:_outline.clickedRow];
}

- (void)controlTextDidEndEditing:(NSNotification *)note {
	NSTextField *field = note.object;
	NSInteger row	   = [_outline rowForView:field];
	BRSSidebarItem *it = row >= 0 ? [_outline itemAtRow:row] : nil;
	if (!it.renamable)
		return;
	NSString *folderID = it.source.value;
	NSString *name	   = [field.stringValue stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
	field.stringValue  = it.title;
	NSError *error	   = nil;
	BOOL failed		   = name.length && ![name isEqualToString:it.title] && ![_library renameFolder:folderID to:name error:&error];
	// not inside the field's own end of editing
	__weak BRSSidebarViewController *weak = self;
	dispatch_async(dispatch_get_main_queue(), ^{
	  BRSSidebarViewController *strong = weak;
	  [strong reload];
	  if (failed)
		  [strong showError:error
					   then:^{
						 [weak renameFolderWithID:folderID];
					   }];
	});
}

// Escape gives the old name back
- (BOOL)control:(NSControl *)control textView:(NSTextView *)textView doCommandBySelector:(SEL)command {
	if (command != @selector(cancelOperation:))
		return NO;
	NSInteger row	   = [_outline rowForView:control];
	BRSSidebarItem *it = row >= 0 ? [_outline itemAtRow:row] : nil;
	if (it.title)
		textView.string = it.title;
	[control.window makeFirstResponder:_outline];
	return YES;
}

- (void)renameFolderWithID:(NSString *)folderID {
	[self beginRenameAtRow:[_outline rowForItem:[self itemForSource:[BRSSource folder:folderID]]]];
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

- (void)showError:(NSError *)error then:(void (^_Nullable)(void))done {
	NSAlert *alert = [[NSAlert alloc] init];
	if (error.code == BRS_ERR_CONFLICT) {
		alert.messageText	  = T(@"A folder with this name already exists.");
		alert.informativeText = T(@"Please choose a different name.");
	} else
		alert.messageText = error.localizedDescription ?: T(@"The folder could not be changed.");
	[self runAlert:alert
			  then:^(NSModalResponse response) {
				if (done)
					done();
			  }];
}


/* ==== actions ==== */

// the folder an action is for: the context menu's, else the selected one
- (nullable NSString *)targetFolder:(id)sender {
	if ([sender isKindOfClass:NSMenuItem.class] && [[sender representedObject] isKindOfClass:NSString.class])
		return [sender representedObject];
	if (_selectedSource.kind == BRSSourceFolder && _selectedSource.value.length)
		return _selectedSource.value;
	return nil;
}

- (IBAction)newFolder:(id)sender {
	NSError *error = nil;
	if (![self createFolderWithError:&error])
		[self showError:error then:nil];
}

- (IBAction)renameFolder:(id)sender {
	NSString *folderID = [self targetFolder:sender];
	if (folderID)
		[self renameFolderWithID:folderID];
}

- (IBAction)deleteFolder:(id)sender {
	NSString *folderID = [self targetFolder:sender];
	BRSSidebarItem *it = folderID ? [self itemForSource:[BRSSource folder:folderID]] : nil;
	if (!it)
		return;
	NSAlert *alert	  = [[NSAlert alloc] init];
	alert.messageText = [NSString stringWithFormat:T(@"Delete the folder “%@”?"), it.title];
	if (it.count)
		alert.informativeText = T(@"Its notes will be moved to Recently Deleted.");
	[alert addButtonWithTitle:T(@"Delete")].hasDestructiveAction = YES;
	[alert addButtonWithTitle:T(@"Cancel")];
	__weak BRSSidebarViewController *weak = self;
	[self runAlert:alert
			  then:^(NSModalResponse response) {
				NSError *error = nil;
				if (response == NSAlertFirstButtonReturn && ![weak deleteFolder:folderID error:&error])
					[weak showError:error then:nil];
			  }];
}

// Edit > Delete and ⌫ while the sidebar has the focus
- (IBAction)delete:(id)sender {
	[self deleteFolder:sender];
}

- (BOOL)validateMenuItem:(NSMenuItem *)item {
	SEL action = item.action;
	if (action == @selector(renameFolder:) || action == @selector(deleteFolder:) || action == @selector(delete:))
		return [self targetFolder:item] != nil;
	return YES;
}

- (void)menuNeedsUpdate:(NSMenu *)menu {
	[menu removeAllItems];
	NSInteger row	   = _outline.clickedRow;
	BRSSidebarItem *it = row >= 0 ? [_outline itemAtRow:row] : nil;
	[menu addItemWithTitle:T(@"New Folder") action:@selector(newFolder:) keyEquivalent:@""].target = self;
	if (!it.renamable)
		return;
	[menu addItem:NSMenuItem.separatorItem];
	NSMenuItem *rename		 = [menu addItemWithTitle:T(@"Rename Folder") action:@selector(renameFolder:) keyEquivalent:@""];
	rename.target			 = self;
	rename.representedObject = it.source.value;
	NSMenuItem *remove		 = [menu addItemWithTitle:T(@"Delete Folder") action:@selector(deleteFolder:) keyEquivalent:@""];
	remove.target			 = self;
	remove.representedObject = it.source.value;
}


/* ==== drag and drop ==== */

- (nullable id<NSPasteboardWriting>)outlineView:(NSOutlineView *)outline pasteboardWriterForItem:(id)item {
	BRSSidebarItem *it = item;
	if (!it.renamable) // the default folder stays first
		return nil;
	NSPasteboardItem *p = [[NSPasteboardItem alloc] init];
	[p setString:it.source.value forType:folderType];
	return p;
}

- (NSDragOperation)outlineView:(NSOutlineView *)outline
				  validateDrop:(id<NSDraggingInfo>)info
				  proposedItem:(nullable id)item
			proposedChildIndex:(NSInteger)index {
	NSArray *types	   = info.draggingPasteboard.types;
	BRSSidebarItem *it = item;
	if ([types containsObject:folderType]) {
		if (info.draggingSource != outline)
			return NSDragOperationNone;
		// the folders are rows 1...n of the header; the default one (row 1) stays first
		NSInteger last = (NSInteger)self.folderRowCount + 1, at;
		if (it == _foldersHeader && index >= 0)
			at = index;
		else if (it.kind == BRSSidebarRowFolder && index == NSOutlineViewDropOnItemIndex)
			at = (NSInteger)[_foldersHeader.children indexOfObject:it];
		else if (it.kind == BRSSidebarRowTrash)
			at = last;
		else
			return NSDragOperationNone;
		[outline setDropItem:_foldersHeader dropChildIndex:MAX(2, MIN(at, last))];
		return NSDragOperationMove;
	}
	if ([types containsObject:BRSNotePasteboardType] && index == NSOutlineViewDropOnItemIndex &&
			(it.kind == BRSSidebarRowFolder || it.kind == BRSSidebarRowTrash))
		return NSDragOperationMove;
	return NSDragOperationNone;
}

- (BOOL)outlineView:(NSOutlineView *)outline acceptDrop:(id<NSDraggingInfo>)info item:(nullable id)item childIndex:(NSInteger)index {
	NSPasteboard *pb = info.draggingPasteboard;
	if ([pb.types containsObject:folderType]) {
		NSString *folderID = [pb.pasteboardItems.firstObject stringForType:folderType];
		if (!folderID)
			return NO;
		// before the first folder at or after the drop that is not the dragged one; none: the end
		NSString *before				= nil;
		NSArray<BRSSidebarItem *> *rows = _foldersHeader.children;
		for (NSUInteger i = (NSUInteger)MAX(index, 0); i < rows.count && rows[i].kind == BRSSidebarRowFolder; i++)
			if (![rows[i].source.value isEqualToString:folderID]) {
				before = rows[i].source.value;
				break;
			}
		return [self moveFolder:folderID before:before error:NULL];
	}
	NSMutableArray *notes = [NSMutableArray array];
	for (NSPasteboardItem *p in pb.pasteboardItems) {
		NSString *noteID = [p stringForType:BRSNotePasteboardType];
		if (noteID)
			[notes addObject:noteID];
	}
	BRSSidebarItem *it = item;
	return it.source && [self dropNotes:notes onSource:it.source];
}

@end
