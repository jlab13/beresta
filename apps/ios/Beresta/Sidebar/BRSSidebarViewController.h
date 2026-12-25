#ifndef BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H
#define BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H

/* =========================================================
 * the sidebar: All Notes, the folders (the default "Notes" first), Recently Deleted, the tags
 *
 * A list (UICollectionView) over the library, its counts following
 * BRSLibraryDidChangeNotification. It looks like a sidebar in a regular width and like an inset
 * grouped list, with disclosure chevrons, when the split view is collapsed (iPhone), as Notes
 * does. Folders are created and renamed in an alert with a text field, deleted after a
 * confirmation (swipe actions, context menus) and reordered in edit mode. The selected source is
 * remembered in the user defaults. Its toolbar shows the state of sync (Sync/BRSSyncStatusItem),
 * its navigation bar a button for Settings.
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"
#import "Core/BRSTrashUndo.h"
#import "Sync/BRSSyncController.h"

NS_ASSUME_NONNULL_BEGIN

@class BRSSidebarViewController;

@protocol BRSSidebarDelegate <NSObject>
- (void)sidebar:(BRSSidebarViewController *)sidebar didSelectSource:(BRSSource *)source;
@end

@interface BRSSidebarViewController : UIViewController

// restores the source selected last time (All Notes if it is gone); defaults: tests pass a
// suite of their own
- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults NS_DESIGNATED_INITIALIZER;
- (instancetype)initWithNibName:(nullable NSString *)nib bundle:(nullable NSBundle *)bundle NS_UNAVAILABLE;
- (instancetype)initWithCoder:(NSCoder *)coder NS_UNAVAILABLE;

@property(weak, nullable) id<BRSSidebarDelegate> delegate;
// the window's: the folders take the focus for a shake while there is a deletion to undo
@property(nonatomic, nullable) BRSTrashUndo *trashUndo;
@property(readonly, copy) BRSSource *selectedSource;
// selects it without telling the delegate
- (void)selectSource:(BRSSource *)source;

// the sync of the library: its state in the toolbar, Settings over it; the window sets it
@property(nonatomic, nullable) BRSSyncController *syncController;
// Settings (the sheet of Sync/), on a page of its own
- (IBAction)showSettings:(nullable id)sender;

// NO: a sidebar (the split view shows its columns side by side); YES: an inset grouped list with
// disclosure chevrons and New Note in the toolbar (collapsed, iPhone). The window sets it
@property(nonatomic) BOOL compact;

/* what the menus do, without their alerts */

// a folder of this name (nil: "New Folder", or "New Folder 2", ...), selected in a sidebar (the
// delegate is told), not when compact (it stays among the folders, as in Notes); nil on error
// (BRS_ERR_CONFLICT: a folder of that name exists)
- (nullable NSString *)createFolderNamed:(nullable NSString *)name error:(NSError **)error;
// BRS_ERR_CONFLICT: a folder of that name exists
- (BOOL)renameFolder:(NSString *)folderID to:(NSString *)name error:(NSError **)error;
- (BOOL)deleteFolder:(NSString *)folderID error:(NSError **)error;
// before nil: at the end
- (BOOL)moveFolder:(NSString *)folderID before:(nullable NSString *)before error:(NSError **)error;
// the name a new folder gets: "New Folder", or "New Folder 2", ... if it is taken
- (NSString *)unusedFolderName;

/* the alerts of the actions (the tests look at them) */

// New Folder: an alert asking for the name
- (void)askForNewFolderNamed:(nullable NSString *)name;
- (void)askToRenameFolder:(NSString *)folderID name:(nullable NSString *)name;
- (void)askToDeleteFolder:(NSString *)folderID;

// reads the library again now (it does by itself on BRSLibraryDidChangeNotification)
- (void)reload;

/* what it shows (tests) */
@property(readonly) UICollectionView *collectionView;
// the sources in the order of their rows, the section headers left out
@property(readonly, copy) NSArray<BRSSource *> *sources;
// the title and the count of a source's row (nil, NSNotFound: no such row)
- (nullable NSString *)titleOfSource:(BRSSource *)source;
- (NSUInteger)countOfSource:(BRSSource *)source;
// the menu of a row's context menu (nil source: the empty space)
- (nullable UIMenu *)menuForSource:(nullable BRSSource *)source;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H
