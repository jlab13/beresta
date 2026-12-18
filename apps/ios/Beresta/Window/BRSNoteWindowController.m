#import "Window/BRSNoteWindowController.h"

#import "App/BRSActions.h"
#import "App/BRSWindows.h"
#import "Attachments/BRSAttachmentPresenter.h"
#import "Editor/BRSEditorViewController.h"

#define T(s) NSLocalizedStringFromTable(s, @"Window", nil)


@interface BRSNoteWindowController () <BRSEditorViewControllerDelegate, BRSActions>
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
	_library		 = library;
	_noteID			 = [noteID copy];
	_editor			 = editor;
	_editor.delegate = self;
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


/* ==== actions ==== */

// a note beside this one, in a window of its own (one note per window)
- (IBAction)newNote:(id)sender {
	BRSNote *n		 = [_library noteWithID:_noteID];
	NSError *error	 = nil;
	NSString *noteID = [_library createNoteInFolder:n.trashed ? nil : n.folderID text:nil error:&error];
	if (noteID)
		[BRSWindows openNote:noteID library:_library from:self.view.window.windowScene];
}

- (IBAction)focusNote:(id)sender {
	[_editor enterText];
}

- (BOOL)canPerformAction:(SEL)action withSender:(id)sender {
	if (action == @selector(newNote:))
		return BRSWindows.canOpenWindows;
	if (action == @selector(focusNote:))
		return _editor.noteID != nil;
	return [super canPerformAction:action withSender:sender];
}

@end
