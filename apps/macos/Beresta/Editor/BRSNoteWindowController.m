#import "Editor/BRSNoteWindowController.h"

#import "Editor/BRSEditorViewController.h"

#define T(s) NSLocalizedStringFromTable(s, @"Editor", nil)

// the note windows open now: a window controller lives as long as its window is open
static NSMutableArray<BRSNoteWindowController *> *openWindows;


@interface BRSNoteWindowController () <NSWindowDelegate, BRSEditorViewControllerDelegate>
@end

@implementation BRSNoteWindowController {
	BRSLibrary *_library;
	NSString *_noteID;
	BRSEditorViewController *_editor;
}

+ (void)openNote:(NSString *)noteID library:(BRSLibrary *)library {
	if (!openWindows)
		openWindows = [NSMutableArray array];
	// a second request for the same note brings its window forward rather than stacking copies
	for (BRSNoteWindowController *wc in openWindows)
		if ([wc->_noteID isEqualToString:noteID] && wc->_library == library) {
			[wc showWindow:nil];
			return;
		}
	BRSNoteWindowController *wc = [[self alloc] initWithNote:noteID library:library];
	if (!wc)
		return;
	[openWindows addObject:wc];
	[wc showWindow:nil];
	[wc->_editor focusText];
}

+ (void)closeAll {
	NSArray *all = [openWindows copy];
	for (BRSNoteWindowController *wc in all)
		[wc close];
	[openWindows removeAllObjects];
}

- (instancetype)initWithNote:(NSString *)noteID library:(BRSLibrary *)library {
	NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 560, 640)
												   styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
															 NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
													 backing:NSBackingStoreBuffered
													   defer:YES];
	if (!(self = [super initWithWindow:window]))
		return nil;
	_library				  = library;
	_noteID					  = [noteID copy];
	window.releasedWhenClosed = NO;
	window.minSize			  = NSMakeSize(320, 240);
	window.tabbingMode		  = NSWindowTabbingModeDisallowed;
	window.delegate			  = self;

	_editor						 = [[BRSEditorViewController alloc] initWithLibrary:library];
	_editor.delegate			 = self;
	window.contentViewController = _editor;
	[window setContentSize:NSMakeSize(560, 640)];
	_editor.noteID = noteID;
	if (!_editor.noteID)
		return nil; // purged meanwhile

	[self updateTitle];
	NSWindow *key = NSApp.keyWindow ?: NSApp.mainWindow;
	if (key)
		[window setFrameTopLeftPoint:[window cascadeTopLeftFromPoint:NSMakePoint(NSMinX(key.frame), NSMaxY(key.frame))]];
	else
		[window center];
	[NSNotificationCenter.defaultCenter addObserver:self
										   selector:@selector(libraryDidChange:)
											   name:BRSLibraryDidChangeNotification
											 object:library];
	return self;
}

- (void)dealloc {
	[NSNotificationCenter.defaultCenter removeObserver:self];
}

- (void)updateTitle {
	BRSNote *n		  = [_library noteWithID:_noteID];
	self.window.title = n.title.length ? n.title : T(@"New Note");
}

- (void)libraryDidChange:(NSNotification *)note {
	if ([note.userInfo[BRSChangedNotesKey] containsObject:_noteID])
		[self updateTitle];
	// a purge reaches the editor too, which then says so (editorViewControllerNoteDidGoAway:)
}

- (void)editorViewControllerNoteDidGoAway:(BRSEditorViewController *)editor {
	[self close];
}

- (void)windowWillClose:(NSNotification *)note {
	[NSNotificationCenter.defaultCenter removeObserver:self];
	_editor.noteID = nil; // closes the core's editor now, not whenever the window goes
	// released after the close has finished with it
	BRSNoteWindowController *me = self;
	dispatch_async(dispatch_get_main_queue(), ^{
	  [openWindows removeObject:me];
	});
}

@end
