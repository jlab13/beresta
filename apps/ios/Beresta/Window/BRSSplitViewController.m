#import "Window/BRSSplitViewController.h"

#import "Editor/BRSEditorViewController.h"
#import "NoteList/BRSNoteListViewController.h"
#import "Sidebar/BRSSidebarViewController.h"


@interface BRSSplitViewController () <UISplitViewControllerDelegate, BRSSidebarDelegate, BRSNoteListDelegate>
@end

@implementation BRSSplitViewController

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
	_sidebar.delegate			  = self;
	_noteList.delegate			  = self;
	_noteList.source			  = _sidebar.selectedSource;
	self.delegate				  = self;
	self.primaryBackgroundStyle	  = UISplitViewControllerBackgroundStyleSidebar;
	self.showsSecondaryOnlyButton = YES;
	// the split view wraps each column in a navigation controller of its own
	[self setViewController:_sidebar forColumn:UISplitViewControllerColumnPrimary];
	[self setViewController:_noteList forColumn:UISplitViewControllerColumnSupplementary];
	[self setViewController:_editor forColumn:UISplitViewControllerColumnSecondary];
	return self;
}


/* ==== the parts ==== */

- (void)sidebar:(BRSSidebarViewController *)sidebar didSelectSource:(BRSSource *)source {
	_noteList.source = source;
	[self showColumn:UISplitViewControllerColumnSupplementary];
}

- (void)noteList:(BRSNoteListViewController *)list didSelectNote:(NSString *)noteID {
	_editor.noteID = noteID;
	if (noteID)
		[self showColumn:UISplitViewControllerColumnSecondary];
}


/* ==== collapsing (compact width) ==== */

// the list of the source chosen last, or the note if one is open: where the person was
- (UISplitViewControllerColumn)splitViewController:(UISplitViewController *)svc
		 topColumnForCollapsingToProposedTopColumn:(UISplitViewControllerColumn)proposed {
	return _editor.noteID ? UISplitViewControllerColumnSecondary : UISplitViewControllerColumnSupplementary;
}

@end
