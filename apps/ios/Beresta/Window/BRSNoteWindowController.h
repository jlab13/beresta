#ifndef BRS_WINDOW_BRSNOTEWINDOWCONTROLLER_H
#define BRS_WINDOW_BRSNOTEWINDOWCONTROLLER_H

/* =========================================================
 * a note in a window of its own (iPad; docs/ui.md §2.4): the editor alone, as on the Mac
 *
 * The root of a note window's scene: a navigation controller over the editor, whose bar items
 * are the editor's own. The window's title is the note's; the window goes when the note is
 * purged (here or on another device). The menus and keys act on its editor; New Note makes a
 * note beside this one (in its folder) in a window of its own.
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@class BRSNoteWindowController, BRSEditorViewController;

@protocol BRSNoteWindowDelegate <NSObject>
// the note was purged: the window is to close (its scene destroyed)
- (void)noteWindowShouldClose:(BRSNoteWindowController *)window;
@optional
// the note's title changed: the scene's title follows
- (void)noteWindowTitleDidChange:(BRSNoteWindowController *)window;
@end

@interface BRSNoteWindowController : UINavigationController

- (instancetype)initWithLibrary:(BRSLibrary *)library noteID:(NSString *)noteID NS_DESIGNATED_INITIALIZER;
- (instancetype)initWithRootViewController:(UIViewController *)root NS_UNAVAILABLE;
- (instancetype)initWithNavigationBarClass:(nullable Class)bar toolbarClass:(nullable Class)toolbar NS_UNAVAILABLE;
- (instancetype)initWithNibName:(nullable NSString *)nib bundle:(nullable NSBundle *)bundle NS_UNAVAILABLE;
- (instancetype)initWithCoder:(NSCoder *)coder NS_UNAVAILABLE;

@property(readonly) BRSLibrary *library;
@property(readonly, copy) NSString *noteID;
@property(readonly) BRSEditorViewController *editor;
// the note's title, "New Note" without one: the window's
@property(readonly, copy) NSString *windowTitle;
@property(weak, nullable) id<BRSNoteWindowDelegate> windowDelegate;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_WINDOW_BRSNOTEWINDOWCONTROLLER_H
