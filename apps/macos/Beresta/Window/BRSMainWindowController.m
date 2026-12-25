#import "Window/BRSMainWindowController.h"

#import "App/BRSActions.h"
#import "Editor/BRSEditorViewController.h"
#import "Import/BRSAppleNotesImportController.h"
#import "NoteList/BRSNoteListViewController.h"
#import "Sidebar/BRSSidebarViewController.h"
#import "Sync/BRSSyncStatusView.h"

#define T(s) NSLocalizedStringFromTable(s, @"Window", nil)

static NSToolbarItemIdentifier const itemNewNote   = @"newNote";
static NSToolbarItemIdentifier const itemTrash	   = @"trash";
static NSToolbarItemIdentifier const itemFormat	   = @"format";
static NSToolbarItemIdentifier const itemChecklist = @"checklist";
static NSToolbarItemIdentifier const itemAttach	   = @"attach";
static NSToolbarItemIdentifier const itemSearch	   = @"search";
static NSToolbarItemIdentifier const itemListSep   = @"listSeparator";


/* ==== undo of a deletion ==== */

// ⌘Z and ⇧⌘Z out of the text (the folders, the list) are for the notes deleted; the text view
// takes them before for its own text. Here and not in the window controller: NSWindow has undo:
// of its own, and it comes first
@interface BRSMainSplitController : NSSplitViewController <NSMenuItemValidation, BRSActions>
@property BRSTrashUndo *trashUndo;
@end

@implementation BRSMainSplitController

// a name being typed (a folder's) keeps the undo of its field: NSWindow's
- (BOOL)typing {
	NSResponder *first = self.view.window.firstResponder;
	return [first isKindOfClass:NSText.class] && ((NSText *)first).isFieldEditor;
}

- (void)undo:(id)sender {
	if (self.typing)
		[self.view.window tryToPerform:_cmd with:sender];
	else if (self.trashUndo.canUndo)
		[self.trashUndo undo];
	else
		NSBeep();
}

- (void)redo:(id)sender {
	if (self.typing)
		[self.view.window tryToPerform:_cmd with:sender];
	else if (self.trashUndo.canRedo)
		[self.trashUndo redo];
	else
		NSBeep();
}

- (BOOL)validateMenuItem:(NSMenuItem *)item {
	const BOOL undo = item.action == @selector(undo:);
	if (!undo && item.action != @selector(redo:))
		return YES;
	if (self.typing)
		return [self.view.window validateMenuItem:item];
	item.title = undo ? self.trashUndo.undoMenuItemTitle : self.trashUndo.redoMenuItemTitle;
	return undo ? self.trashUndo.canUndo : self.trashUndo.canRedo;
}

@end


/* ==== the window ==== */

@interface BRSMainWindowController () <BRSTrashUndoDelegate, BRSSidebarDelegate, BRSNoteListDelegate, BRSEditorViewControllerDelegate,
		NSToolbarDelegate, NSSearchFieldDelegate, NSMenuItemValidation, BRSActions>
@end

@implementation BRSMainWindowController {
	NSString *_shownNoteID; // what the list last gave the editor
	BRSLibrary *_library;
	BRSMainSplitController *_split;
	BRSTrashUndo *_trashUndo;
	NSSplitViewItem *_sideItem;
	BRSSidebarViewController *_sidebar;
	BRSNoteListViewController *_list;
	BRSEditorViewController *_editor;
	NSSearchToolbarItem *_search;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library sync:(BRSSyncController *)sync {
	NSWindow *window =
			[[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1100, 700)
										styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable |
												  NSWindowStyleMaskResizable | NSWindowStyleMaskFullSizeContentView
										  backing:NSBackingStoreBuffered
											defer:YES];
	if (!(self = [super initWithWindow:window]))
		return nil;
	_library			   = library;
	window.title		   = @"Beresta";
	window.titleVisibility = NSWindowTitleHidden;
	window.minSize		   = NSMakeSize(700, 400);
	window.tabbingMode	   = NSWindowTabbingModeDisallowed;

	_sidebar		  = [[BRSSidebarViewController alloc] initWithLibrary:library];
	_list			  = [[BRSNoteListViewController alloc] initWithLibrary:library];
	_editor			  = [[BRSEditorViewController alloc] initWithLibrary:library];
	_sidebar.delegate = self;
	if (sync)
		_sidebar.footerView = [[BRSSyncStatusView alloc] initWithSync:sync];
	_list.delegate	 = self;
	_editor.delegate = self;

	_trashUndo			= [[BRSTrashUndo alloc] initWithLibrary:library];
	_trashUndo.delegate = self;
	_sidebar.trashUndo	= _trashUndo;
	_list.trashUndo		= _trashUndo;
	_editor.trashUndo	= _trashUndo;

	_split						  = [[BRSMainSplitController alloc] init];
	_split.trashUndo			  = _trashUndo;
	NSSplitViewItem *side		  = [NSSplitViewItem sidebarWithViewController:_sidebar];
	side.minimumThickness		  = 160;
	side.maximumThickness		  = 320;
	_sideItem					  = side;
	NSSplitViewItem *list		  = [NSSplitViewItem contentListWithViewController:_list];
	list.minimumThickness		  = 220;
	list.maximumThickness		  = 420;
	NSSplitViewItem *editor		  = [NSSplitViewItem splitViewItemWithViewController:_editor];
	editor.minimumThickness		  = 300;
	editor.titlebarSeparatorStyle = NSTitlebarSeparatorStyleLine;
	[_split addSplitViewItem:side];
	[_split addSplitViewItem:list];
	[_split addSplitViewItem:editor];
	_split.splitView.autosaveName = @"BRSMainSplit";
	window.contentViewController  = _split;

	NSToolbar *toolbar				= [[NSToolbar alloc] initWithIdentifier:@"BRSMainToolbar"];
	toolbar.delegate				= self;
	toolbar.displayMode				= NSToolbarDisplayModeIconOnly;
	toolbar.allowsUserCustomization = YES;
	toolbar.autosavesConfiguration	= YES;
	window.toolbar					= toolbar;
	window.toolbarStyle				= NSWindowToolbarStyleUnified;

	[window setFrameAutosaveName:@"BRSMainWindow"];
	if (![window setFrameUsingName:@"BRSMainWindow"])
		[window center];

	[_list setSource:_sidebar.selectedSource];
	return self;
}


/* ==== the panes ==== */

- (void)sidebar:(BRSSidebarViewController *)sidebar didSelectSource:(BRSSource *)source {
	_search.searchField.stringValue = @"";
	_list.searchQuery				= nil;
	_list.source					= source;
}

- (void)noteList:(BRSNoteListViewController *)list didSelectNote:(NSString *)noteID {
	_shownNoteID	  = [noteID copy];
	_editor.emptyText = nil;
	_editor.noteID	  = noteID;
}

- (void)noteList:(BRSNoteListViewController *)list didSelectNotes:(NSArray<NSString *> *)noteIDs {
	_editor.emptyText = [NSString localizedStringWithFormat:T(@"%lu notes selected"), (unsigned long)noteIDs.count];
}

// the note could not be opened or was purged: the list must not keep a selection the editor
// does not show (unless it has already moved on to another note)
- (void)editorViewControllerNoteDidGoAway:(BRSEditorViewController *)editor {
	if (_shownNoteID && [_list.selectedNoteID isEqualToString:_shownNoteID])
		[_list selectNoteID:nil];
}


/* ==== a deletion and its undo ==== */

// the focus goes to the list, so that ⌘Z is for the deletion, not for the text of the note that
// took its place (the folders keep it: ⌘Z is the same there)
- (void)trashUndoDidTrash:(BRSTrashUndo *)undo {
	NSResponder *first = self.window.firstResponder;
	for (NSView *part in @[ _list.view, _sidebar.view ])
		if ([first isKindOfClass:NSView.class] && [(NSView *)first isDescendantOf:part])
			return;
	[self.window makeFirstResponder:_list.tableView];
}

// where they are listed already (a search too), else in the folder of the last one
- (void)trashUndo:(BRSTrashUndo *)undo didRestoreNotes:(NSArray<NSString *> *)noteIDs {
	if ([_list selectListedNotes:noteIDs])
		return;
	BRSNote *note = [_library noteWithID:noteIDs.lastObject];
	if (!note)
		return;
	BRSSource *source = [BRSSource folder:note.folderID];
	[_sidebar selectSource:source];
	[self sidebar:_sidebar didSelectSource:source];
	[_list selectListedNotes:noteIDs];
}

- (void)trashUndo:(BRSTrashUndo *)undo didFailWithError:(NSError *)error {
	[self presentError:error modalForWindow:self.window delegate:nil didPresentSelector:NULL contextInfo:NULL];
}


/* ==== actions ==== */

- (IBAction)newNote:(id)sender {
	if (_list.searchQuery.length) {
		_search.searchField.stringValue = @"";
		_list.searchQuery				= nil;
	}
	if ([_list createNote])
		[_editor focusText];
}

// the focus between the columns, as Tab and ⌘Return move it in Notes
- (IBAction)focusFolders:(id)sender {
	if (_sideItem.isCollapsed)
		_sideItem.collapsed = NO; // without animation: a hidden outline takes no focus
	[self.window makeFirstResponder:_sidebar.outlineView];
}

- (IBAction)focusNoteList:(id)sender {
	NSTableView *table = _list.tableView;
	[self.window makeFirstResponder:table];
	if (table.selectedRow >= 0)
		[table scrollRowToVisible:table.selectedRow];
	else if (table.numberOfRows)
		[table selectRowIndexes:[NSIndexSet indexSetWithIndex:0] byExtendingSelection:NO];
}

- (IBAction)focusNote:(id)sender {
	[_editor enterText];
}

- (IBAction)focusSearch:(id)sender {
	[_search beginSearchInteraction];
}

- (void)searchChanged:(NSSearchField *)field {
	_list.searchQuery = field.stringValue;
}

- (BOOL)validateMenuItem:(NSMenuItem *)item {
	if (item.action == @selector(newNote:))
		return _sidebar.selectedSource.kind != BRSSourceTrash || _list.searchQuery.length;
	if (item.action == @selector(focusNote:))
		return _editor.noteID != nil;
	return YES;
}

// what nobody on the responder chain handles (New Folder, the sort, a note action while the
// editor does not take it) goes to the sidebar or the list, wherever the focus is
- (id)supplementalTargetForAction:(SEL)action sender:(id)sender {
	if (action == @selector(newFolder:))
		return _sidebar;
	const SEL listActions[] = {
			@selector(togglePinned:),
			@selector(trashNote:),
			@selector(restoreNote:),
			@selector(purgeNote:),
			@selector(sortByUpdated:),
			@selector(sortByCreated:),
			@selector(sortByTitle:),
			@selector(importMarkdown:),
			@selector(openNoteInNewWindow:),
			@selector(exportMarkdown:),
	};
	for (size_t i = 0; i < sizeof listActions / sizeof listActions[0]; i++)
		if (action == listActions[i])
			return _list;
	return [super supplementalTargetForAction:action sender:sender];
}


/* ==== import ==== */

- (IBAction)importAppleNotes:(id)sender {
	[BRSAppleNotesImportController importIntoLibrary:_library window:self.window];
}


/* ==== the toolbar ==== */

- (NSArray<NSToolbarItemIdentifier> *)toolbarDefaultItemIdentifiers:(NSToolbar *)toolbar {
	return @[
		NSToolbarToggleSidebarItemIdentifier, NSToolbarSidebarTrackingSeparatorItemIdentifier, itemTrash,
		NSToolbarFlexibleSpaceItemIdentifier, itemNewNote, itemListSep, itemFormat, itemChecklist, itemAttach,
		NSToolbarFlexibleSpaceItemIdentifier, itemSearch
	];
}

- (NSArray<NSToolbarItemIdentifier> *)toolbarAllowedItemIdentifiers:(NSToolbar *)toolbar {
	return [[self toolbarDefaultItemIdentifiers:toolbar] arrayByAddingObject:NSToolbarSpaceItemIdentifier];
}

static NSToolbarItem *button(NSToolbarItemIdentifier ident, NSString *label, NSString *symbol, SEL action) {
	NSToolbarItem *it = [[NSToolbarItem alloc] initWithItemIdentifier:ident];
	it.label		  = label;
	it.paletteLabel	  = label;
	it.toolTip		  = label;
	it.image		  = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:label];
	it.action		  = action; // to the first responder
	it.bordered		  = YES;
	return it;
}

- (NSToolbarItem *)toolbar:(NSToolbar *)toolbar itemForItemIdentifier:(NSToolbarItemIdentifier)ident willBeInsertedIntoToolbar:(BOOL)flag {
	if ([ident isEqualToString:itemNewNote])
		return button(ident, T(@"New Note"), @"square.and.pencil", @selector(newNote:));
	if ([ident isEqualToString:itemTrash])
		return button(ident, T(@"Delete"), @"trash", @selector(trashNote:));
	if ([ident isEqualToString:itemChecklist])
		return button(ident, T(@"Checklist"), @"checklist", @selector(formatChecklist:));
	if ([ident isEqualToString:itemAttach])
		return button(ident, T(@"Attach File"), @"paperclip", @selector(attachFile:));
	if ([ident isEqualToString:itemListSep])
		return [NSTrackingSeparatorToolbarItem trackingSeparatorToolbarItemWithIdentifier:ident splitView:_split.splitView dividerIndex:1];
	if ([ident isEqualToString:itemFormat]) {
		NSMenu *menu = [[NSMenu alloc] initWithTitle:T(@"Format")];
		struct {
			NSString *title;
			SEL action;
		} formats[] = {
				{T(@"Title"),		  @selector(formatTitle:)		 },
				{T(@"Heading"),		  @selector(formatHeading:)		 },
				{T(@"Subheading"),	  @selector(formatSubheading:)	 },
				{T(@"Body"),		  @selector(formatBody:)		 },
				{T(@"Monostyle"),	  @selector(formatMonostyle:)	 },
				{nil,				  NULL							 },
				{T(@"Bold"),		  @selector(formatBold:)		 },
				{T(@"Italic"),		  @selector(formatItalic:)		 },
				{T(@"Strikethrough"), @selector(formatStrikethrough:)},
				{nil,				  NULL							 },
				{T(@"Bulleted List"), @selector(formatBulletList:)	 },
				{T(@"Dashed List"),	  @selector(formatDashedList:)	 },
				{T(@"Numbered List"), @selector(formatNumberedList:) },
				{T(@"Quote"),		  @selector(formatQuote:)		 },
		};
		for (size_t i = 0; i < sizeof formats / sizeof formats[0]; i++)
			if (formats[i].title)
				[menu addItemWithTitle:formats[i].title action:formats[i].action keyEquivalent:@""];
			else
				[menu addItem:NSMenuItem.separatorItem];
		NSMenuToolbarItem *it = [[NSMenuToolbarItem alloc] initWithItemIdentifier:ident];
		it.label			  = T(@"Format");
		it.paletteLabel		  = T(@"Format");
		it.toolTip			  = T(@"Format");
		it.image			  = [NSImage imageWithSystemSymbolName:@"textformat" accessibilityDescription:T(@"Format")];
		it.menu				  = menu;
		it.showsIndicator	  = YES;
		return it;
	}
	if ([ident isEqualToString:itemSearch]) {
		_search											 = [[NSSearchToolbarItem alloc] initWithItemIdentifier:ident];
		_search.label									 = T(@"Search");
		_search.searchField.delegate					 = self;
		_search.searchField.target						 = self;
		_search.searchField.action						 = @selector(searchChanged:);
		_search.searchField.sendsSearchStringImmediately = YES;
		_search.searchField.placeholderString			 = T(@"Search");
		return _search;
	}
	return nil;
}

@end
