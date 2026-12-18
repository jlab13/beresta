#ifndef BRS_WINDOW_BRSSPLITVIEWCONTROLLER_H
#define BRS_WINDOW_BRSSPLITVIEWCONTROLLER_H

/* =========================================================
 * a window of the app: sidebar | list of notes | editor, as on the Mac
 *
 * A UISplitViewController of three columns. In a regular width (iPad) it shows two or three of
 * them side by side; in a compact one (iPhone, a narrow window on iPad) it collapses into one
 * navigation stack: sources, then notes, then the note. It wires the parts together (they know
 * nothing of each other): a source picked in the sidebar fills the list, a note picked in the
 * list opens in the editor, a note that leaves the list leaves the editor. The note stays open
 * across collapsing and expanding (rotation, Split View, Stage Manager).
 *
 * Actions (App/BRSActions.h) that the responder chain from the focus does not handle go to the
 * part they belong to, wherever the focus is: New Folder to the sidebar; pin, delete, recover,
 * sort, import and export to the list (-targetForAction:withSender:). New Note and the search are
 * the window's own.
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@class BRSSidebarViewController, BRSNoteListViewController, BRSEditorViewController;

@interface BRSSplitViewController : UISplitViewController

- (instancetype)initWithLibrary:(BRSLibrary *)library;
// the sidebar and the list keep their state in defaults (tests pass a suite of their own)
- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults NS_DESIGNATED_INITIALIZER;
- (instancetype)initWithStyle:(UISplitViewControllerStyle)style NS_UNAVAILABLE;
- (instancetype)initWithCoder:(NSCoder *)coder NS_UNAVAILABLE;
- (instancetype)initWithNibName:(nullable NSString *)nib bundle:(nullable NSBundle *)bundle NS_UNAVAILABLE;

@property(readonly) BRSLibrary *library;
@property(readonly) BRSSidebarViewController *sidebar;
@property(readonly) BRSNoteListViewController *noteList;
@property(readonly) BRSEditorViewController *editor;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_WINDOW_BRSSPLITVIEWCONTROLLER_H
