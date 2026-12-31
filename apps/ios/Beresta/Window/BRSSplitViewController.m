#import "Window/BRSSplitViewController.h"

#import "App/BRSActions.h"
#import "Attachments/BRSAttachmentPresenter.h"
#import "Editor/BRSEditorViewController.h"
#import "NoteList/BRSNoteListViewController.h"
#import "Sidebar/BRSSidebarViewController.h"


@interface BRSSplitViewController () <UISplitViewControllerDelegate, BRSSidebarDelegate, BRSNoteListDelegate,
		BRSEditorViewControllerDelegate, BRSTrashUndoDelegate, BRSActions>
@end

@implementation BRSSplitViewController {
	// the column the focus is to go to (⌘1, ⌘2), while the focus moves
	UIViewController *_focusTarget;
	BRSTrashUndo *_trashUndo;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	return [self initWithLibrary:library defaults:NSUserDefaults.standardUserDefaults];
}

- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults {
	if (!(self = [super initWithStyle:UISplitViewControllerStyleTripleColumn]))
		return nil;
	_library					  = library;
	_sidebar					  = [[BRSSidebarViewController alloc] initWithLibrary:library defaults:defaults];
	_noteList					  = [[BRSNoteListViewController alloc] initWithLibrary:library defaults:defaults];
	_editor						  = [[BRSEditorViewController alloc] initWithLibrary:library];
	_editor.attachmentPresenter	  = [[BRSAttachmentPresenter alloc] initWithLibrary:library];
	_sidebar.delegate			  = self;
	_noteList.delegate			  = self;
	_editor.delegate			  = self;
	_trashUndo					  = [[BRSTrashUndo alloc] initWithLibrary:library];
	_trashUndo.delegate			  = self;
	_sidebar.trashUndo			  = _trashUndo;
	_noteList.trashUndo			  = _trashUndo;
	_editor.trashUndo			  = _trashUndo;
	_noteList.source			  = _sidebar.selectedSource;
	self.delegate				  = self;
	self.primaryBackgroundStyle	  = UISplitViewControllerBackgroundStyleSidebar;
	self.showsSecondaryOnlyButton = YES;
	// the split view wraps each column in a navigation controller of its own
	[self setViewController:_sidebar forColumn:UISplitViewControllerColumnPrimary];
	[self setViewController:_noteList forColumn:UISplitViewControllerColumnSupplementary];
	[self setViewController:_editor forColumn:UISplitViewControllerColumnSecondary];
	// large titles over the folders and the notes, as in Notes
	_sidebar.navigationController.navigationBar.prefersLargeTitles	= YES;
	_noteList.navigationController.navigationBar.prefersLargeTitles = YES;
	return self;
}

- (void)viewIsAppearing:(BOOL)animated {
	[super viewIsAppearing:animated];
	[self updateMode];
}

// the parts follow the window: side by side (a sidebar, a list that keeps a note selected) or one
// stack (an inset list of folders, a list that only opens notes)
- (void)updateMode {
	// before its first layout a split view in a compact width is not collapsed yet, but will be
	const BOOL collapsed	 = self.isCollapsed || self.traitCollection.horizontalSizeClass == UIUserInterfaceSizeClassCompact;
	_sidebar.compact		 = collapsed;
	_noteList.keepsSelection = !collapsed;
}


/* ==== the parts ==== */

- (void)sidebar:(BRSSidebarViewController *)sidebar didSelectSource:(BRSSource *)source {
	// the same source again (a tap on its row, the way back on iPhone) keeps the list and its note;
	// a search still ends (docs/ui.md §3.2)
	if (![source isEqual:_noteList.source] || _noteList.searchQuery)
		_noteList.source = source;
	[self showColumn:UISplitViewControllerColumnSupplementary];
}

- (void)noteList:(BRSNoteListViewController *)list didSelectNote:(NSString *)noteID open:(BOOL)open {
	// setting the editor's note closes the one it had: not for the same note
	if (!(noteID == _editor.noteID || [noteID isEqualToString:_editor.noteID]))
		_editor.noteID = noteID;
	if (noteID && open)
		[self showNote];
	else if (!noteID && self.isCollapsed && _editor.viewIfLoaded.window)
		// the note left the list (deleted, moved, gone on another device): back to the list, as in Notes
		[self showColumn:UISplitViewControllerColumnSupplementary];
}

- (void)showSource:(BRSSource *)source note:(NSString *)noteID open:(BOOL)open {
	[_sidebar selectSource:source];
	if (![source isEqual:_noteList.source] || _noteList.searchQuery)
		_noteList.source = source;
	if (noteID)
		[_noteList selectNoteID:noteID open:open];
}

// does the source list the note (as the core's query for it would)?
static BOOL sourceLists(BRSSource *source, BRSNote *note) {
	switch (source.kind) {
	case BRSSourceAll:
		return !note.trashed;
	case BRSSourceFolder:
		return !note.trashed && [note.folderID isEqualToString:source.value ?: @""];
	case BRSSourceTag:
		for (NSString *tag in note.tags)
			if (!note.trashed && [tag caseInsensitiveCompare:source.value ?: @""] == NSOrderedSame)
				return YES;
		return NO;
	case BRSSourceTrash:
		return note.trashed;
	}
	return NO;
}

- (BOOL)revealNote:(NSString *)noteID {
	BRSNote *note = [_library noteWithID:noteID];
	if (!note)
		return NO;
	// where it is, unless the list shows it already
	BRSSource *source = _noteList.source;
	if (!sourceLists(source, note))
		source = note.trashed ? BRSSource.trash : [BRSSource folder:note.folderID];
	[self showSource:source note:noteID open:YES];
	return YES;
}

- (void)newNoteAnywhere {
	if (!_noteList.canCreateNote)
		[self showSource:BRSSource.all note:nil open:NO];
	[self newNote:nil];
}

- (void)showNote {
	if (self.isCollapsed && !_noteList.viewIfLoaded.window && !_editor.viewIfLoaded.window)
		// from the folders (iPhone): the list goes under the note, so Back leads to it
		[self showColumn:UISplitViewControllerColumnSupplementary];
	[self showColumn:UISplitViewControllerColumnSecondary];
}


// the note was purged (here or on another device) while the list may not know yet: on iPhone the
// stack goes back to the list, as when the list lets the note go
- (void)editorViewControllerNoteDidGoAway:(BRSEditorViewController *)editor {
	if (self.isCollapsed && _editor.viewIfLoaded.window)
		[self showColumn:UISplitViewControllerColumnSupplementary];
}


/* ==== collapsing (compact width) and expanding ==== */

// the note if one is open, else the list of the source chosen last: where the person was
- (UISplitViewControllerColumn)splitViewController:(UISplitViewController *)svc
		 topColumnForCollapsingToProposedTopColumn:(UISplitViewControllerColumn)proposed {
	return _noteList.selectedNoteID ? UISplitViewControllerColumnSecondary : UISplitViewControllerColumnSupplementary;
}

- (void)splitViewControllerDidCollapse:(UISplitViewController *)svc {
	[self updateMode];
}

- (void)splitViewControllerDidExpand:(UISplitViewController *)svc {
	[self updateMode];
}


/* ==== undo of a deletion ==== */

// a shake, the gestures and ⌘Z out of the text: up the responder chain to here. The text has the
// core's undo of its own
- (NSUndoManager *)undoManager {
	return _trashUndo;
}

// the focus is in a text with an undo of its own (in Recently Deleted it is read-only: none)
- (BOOL)typing {
	return _editor.textView.isFirstResponder && _editor.textView.isEditable;
}

- (void)undo:(id)sender {
	[_trashUndo undo];
}

- (void)redo:(id)sender {
	[_trashUndo redo];
}

// the focus leaves the text (of the note that took the deleted one's place, on iPad) and a search
// field; on iPhone the list is not on screen yet after Delete Note in the editor: it takes the
// focus when it appears
- (void)trashUndoDidTrash:(BRSTrashUndo *)undo {
	if (_editor.textView.isFirstResponder)
		[_editor.textView resignFirstResponder];
	if (_noteList.viewIfLoaded.window)
		[_noteList becomeFirstResponder];
	[UIMenuSystem.mainSystem setNeedsRevalidate];
}

// side by side the note is selected again, in its folder if the list shows another place; on
// iPhone it is only back in the list
- (void)trashUndo:(BRSTrashUndo *)undo didRestoreNotes:(NSArray<NSString *> *)noteIDs {
	[UIMenuSystem.mainSystem setNeedsRevalidate];
	BRSNote *note = [_library noteWithID:noteIDs.lastObject];
	if (!note || !_noteList.keepsSelection)
		return;
	if ([_noteList reloadAndFindNote:note.noteID])
		[_noteList selectNoteID:note.noteID open:NO];
	else
		[self showSource:[BRSSource folder:note.folderID] note:note.noteID open:NO];
}

- (void)trashUndo:(BRSTrashUndo *)undo didFailWithError:(NSError *)error {
	[_noteList showError:error];
}


/* ==== actions ==== */

- (IBAction)newNote:(id)sender {
	// a search ends first (docs/ui.md §4.4); New Note works in it even in Recently Deleted
	const BOOL can = _noteList.canCreateNote;
	[_noteList endSearch];
	if (!can || ![_noteList createNote])
		return;
	// the text takes the keyboard once the editor is on screen, the caret before a tag's "#tag"
	BRSEditorViewController *editor = _editor;
	dispatch_async(dispatch_get_main_queue(), ^{
	  if (editor.textView.isEditable && editor.textView.window)
		  [editor focusText];
	});
}

- (IBAction)focusSearch:(id)sender {
	[self showColumn:UISplitViewControllerColumnSupplementary];
	[_noteList beginSearch];
}

// ⌘F out of the text (the list, the sidebar): the search, as in Notes; in the text it is the
// text view's find
- (void)find:(id)sender {
	[self focusSearch:sender];
}

- (IBAction)focusFolders:(id)sender {
	[self showColumn:UISplitViewControllerColumnPrimary];
	[self moveFocusTo:_sidebar];
}

- (IBAction)focusNoteList:(id)sender {
	[self showColumn:UISplitViewControllerColumnSupplementary];
	[self moveFocusTo:_noteList];
}

// with a keyboard: the column takes the focus (its selected row), so the arrows move in it
- (void)moveFocusTo:(UIViewController *)column {
	if (_editor.textView.isFirstResponder)
		[_editor.textView resignFirstResponder];
	// once the column is on screen (it may slide in); the window asks for it, as the focus is
	// somewhere inside it (a column may only ask for what it has already)
	__weak BRSSplitViewController *weak = self;
	__weak UIViewController *target		= column;
	dispatch_async(dispatch_get_main_queue(), ^{
	  BRSSplitViewController *me = weak;
	  // the sidebar that slides over the list (an upright iPad) may not be in the window yet
	  [me.view layoutIfNeeded];
	  if (!me || !target.viewIfLoaded.window)
		  return;
	  // the focus stays in the column of the first responder: a column with the focus is one, and
	  // would keep it. Before the focus is there, too: it comes with the first key
	  [target becomeFirstResponder];
	  if (![UIFocusSystem focusSystemForEnvironment:me])
		  return; // no keyboard focus here (iPhone)
	  me->_focusTarget = target;
	  [me setNeedsFocusUpdate];
	  [me updateFocusIfNeeded];
	  me->_focusTarget = nil;
	});
}

- (NSArray<id<UIFocusEnvironment>> *)preferredFocusEnvironments {
	return _focusTarget ? @[ _focusTarget ] : [super preferredFocusEnvironments];
}

// ⌘Return in the text: back to the list (docs/ui.md §6.2)
- (NSArray<UIKeyCommand *> *)keyCommands {
	static NSArray<UIKeyCommand *> *keys;
	if (!keys) {
		UIKeyCommand *back = [UIKeyCommand keyCommandWithInput:@"\r" modifierFlags:UIKeyModifierCommand action:@selector(focusNoteList:)];
		back.wantsPriorityOverSystemBehavior = YES;
		keys								 = @[ back ];
	}
	return _editor.textView.isFirstResponder ? keys : @[];
}

- (IBAction)focusNote:(id)sender {
	if (!_editor.noteID)
		return;
	[self showNote];
	// the caret where it was in this note, at its end the first time (docs/ui.md §7.1)
	[_editor enterText];
}

- (BOOL)canPerformAction:(SEL)action withSender:(id)sender {
	if (action == @selector(newNote:))
		return _noteList.canCreateNote;
	if (action == @selector(focusNote:))
		return _editor.noteID != nil;
	// in the text ⌘Z is the text's, also when it has nothing to undo
	if (action == @selector(undo:))
		return !self.typing && _trashUndo.canUndo;
	if (action == @selector(redo:))
		return !self.typing && _trashUndo.canRedo;
	if (action == @selector(focusSearch:) || action == @selector(focusFolders:) || action == @selector(focusNoteList:) ||
			action == @selector(find:))
		return YES;
	return [super canPerformAction:action withSender:sender];
}

- (void)validateCommand:(UICommand *)command {
	[super validateCommand:command];
	if (command.action == @selector(undo:))
		command.title = _trashUndo.undoMenuItemTitle;
	else if (command.action == @selector(redo:))
		command.title = _trashUndo.redoMenuItemTitle;
}

// what the chain from the focus does not handle (New Folder, the sort, a note action the editor
// does not take, Open in New Window) goes to the sidebar or the list, wherever the focus is
// (docs/ui.md §7.1)
- (id)targetForAction:(SEL)action withSender:(id)sender {
	if ([self canPerformAction:action withSender:sender])
		return self;
	if (action == @selector(newFolder:) && [_sidebar canPerformAction:action withSender:sender])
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
			@selector(exportMarkdown:),
			@selector(openNoteInNewWindow:),
	};
	for (size_t i = 0; i < sizeof listActions / sizeof listActions[0]; i++)
		if (action == listActions[i])
			return [_noteList canPerformAction:action withSender:sender] ? _noteList : nil;
	return [super targetForAction:action withSender:sender];
}

@end
