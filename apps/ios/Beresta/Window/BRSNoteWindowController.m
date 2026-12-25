#import "Window/BRSNoteWindowController.h"

#import "App/BRSActions.h"
#import "App/BRSWindows.h"
#import "Attachments/BRSAttachmentPresenter.h"
#import "Editor/BRSEditorViewController.h"

#define T(s) NSLocalizedStringFromTable(s, @"Window", nil)


@interface BRSNoteWindowController () <BRSEditorViewControllerDelegate, BRSTrashUndoDelegate, BRSActions>
@end

@implementation BRSNoteWindowController {
	BOOL _appeared;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library noteID:(NSString *)noteID {
	BRSEditorViewController *editor = [[BRSEditorViewController alloc] initWithLibrary:library];
	// the attachments as in the main window's editor
	editor.attachmentPresenter = [[BRSAttachmentPresenter alloc] initWithLibrary:library];
	if (!(self = [super initWithRootViewController:editor]))
		return nil;
	_library				   = library;
	_noteID					   = [noteID copy];
	_editor					   = editor;
	_editor.delegate		   = self;
	_editor.trashUndo.delegate = self;
	// a purged note: the editor says so on the next turn (editorViewControllerNoteDidGoAway:)
	_editor.noteID = noteID;
	[self updateTitle];
	[NSNotificationCenter.defaultCenter addObserver:self
										   selector:@selector(libraryDidChange:)
											   name:BRSLibraryDidChangeNotification
											 object:library];
	return self;
}

- (void)dealloc {
	[NSNotificationCenter.defaultCenter removeObserver:self];
}

- (void)viewDidAppear:(BOOL)animated {
	[super viewDidAppear:animated];
	if (_appeared)
		return;
	_appeared = YES;
	// a new note waits for its title; another one is read first (the keyboard would cover it)
	if (_editor.noteID && ![_library noteWithID:_noteID].title.length && _editor.textView.text.length <= 1)
		[_editor focusText];
}


/* ==== the title ==== */

- (void)updateTitle {
	BRSNote *n		= [_library noteWithID:_noteID];
	NSString *title = n.title.length ? n.title : T(@"New Note");
	if ([title isEqualToString:_windowTitle])
		return;
	_windowTitle				= [title copy];
	id<BRSNoteWindowDelegate> d = self.windowDelegate;
	if ([d respondsToSelector:@selector(noteWindowTitleDidChange:)])
		[d noteWindowTitleDidChange:self];
}

- (void)libraryDidChange:(NSNotification *)note {
	if ([note.userInfo[BRSChangedNotesKey] containsObject:_noteID])
		[self updateTitle];
	// a purge reaches the editor too, which then says so
}

- (void)editorViewControllerNoteDidGoAway:(BRSEditorViewController *)editor {
	[self.windowDelegate noteWindowShouldClose:self];
}


/* ==== undo of a deletion ==== */

// a shake, the gestures and ⌘Z out of the text: up the responder chain to here. The text has the
// core's undo of its own
- (NSUndoManager *)undoManager {
	return _editor.trashUndo;
}

// the focus is in a text with an undo of its own (in Recently Deleted it is read-only: none)
- (BOOL)typing {
	return _editor.textView.isFirstResponder && _editor.textView.isEditable;
}

- (void)undo:(id)sender {
	[_editor.trashUndo undo];
}

- (void)redo:(id)sender {
	[_editor.trashUndo redo];
}

// the note stays in its window, read-only: the text has nothing for the focus any more
- (BOOL)canBecomeFirstResponder {
	return YES;
}

- (void)trashUndoDidTrash:(BRSTrashUndo *)undo {
	[self becomeFirstResponder];
	[UIMenuSystem.mainSystem setNeedsRevalidate];
}

- (void)trashUndo:(BRSTrashUndo *)undo didRestoreNotes:(NSArray<NSString *> *)noteIDs {
	[UIMenuSystem.mainSystem setNeedsRevalidate];
}

- (void)trashUndo:(BRSTrashUndo *)undo didFailWithError:(NSError *)error {
	UIAlertController *alert = [UIAlertController alertControllerWithTitle:error.localizedDescription
																   message:nil
															preferredStyle:UIAlertControllerStyleAlert];
	[alert addAction:[UIAlertAction actionWithTitle:T(@"OK") style:UIAlertActionStyleDefault handler:nil]];
	[self presentViewController:alert animated:YES completion:nil];
}


/* ==== actions ==== */

// a note beside this one, in a window of its own (one note per window)
- (IBAction)newNote:(id)sender {
	BRSNote *n		 = [_library noteWithID:_noteID];
	NSError *error	 = nil;
	NSString *noteID = [_library createNoteInFolder:n.trashed ? nil : n.folderID text:nil error:&error];
	if (noteID)
		[BRSWindows openNote:noteID library:_library from:self.view.window.windowScene];
}

- (void)validateCommand:(UICommand *)command {
	[super validateCommand:command];
	if (command.action == @selector(undo:))
		command.title = _editor.trashUndo.undoMenuItemTitle;
	else if (command.action == @selector(redo:))
		command.title = _editor.trashUndo.redoMenuItemTitle;
}

- (IBAction)focusNote:(id)sender {
	[_editor enterText];
}

- (BOOL)canPerformAction:(SEL)action withSender:(id)sender {
	if (action == @selector(newNote:))
		return BRSWindows.canOpenWindows;
	if (action == @selector(focusNote:))
		return _editor.noteID != nil;
	if (action == @selector(undo:))
		return !self.typing && _editor.trashUndo.canUndo;
	if (action == @selector(redo:))
		return !self.typing && _editor.trashUndo.canRedo;
	return [super canPerformAction:action withSender:sender];
}

@end
