#ifndef BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H
#define BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H

/* =========================================================
 * the sidebar: All Notes, the folders (the default "Notes" first), the tags, Recently Deleted
 *
 * A source list over the library: counts follow BRSLibraryDidChangeNotification, the folders
 * are created, renamed in place, reordered by dragging and deleted here, and notes dragged from
 * the list (BRSNotePasteboardType) drop onto a folder (moved there) or Recently Deleted
 * (trashed). The selected source is remembered in the user defaults.
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"
#import "Core/BRSTrashUndo.h"

NS_ASSUME_NONNULL_BEGIN

@class BRSSidebarViewController;

@protocol BRSSidebarDelegate <NSObject>
- (void)sidebar:(BRSSidebarViewController *)sidebar didSelectSource:(BRSSource *)source;
@end

@interface BRSSidebarViewController : NSViewController
// restores the source selected last time (All Notes if it is gone)
- (instancetype)initWithLibrary:(BRSLibrary *)library;
// the selected source is kept in defaults (tests pass a suite of their own)
- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults;
@property(weak, nullable) id<BRSSidebarDelegate> delegate;
// what deletes the notes dropped on Recently Deleted and brings them back (the window's)
@property(nonatomic) BRSTrashUndo *trashUndo;
@property(readonly, copy) BRSSource *selectedSource;
// selects it without telling the delegate
- (void)selectSource:(BRSSource *)source;
// a view pinned under the outline (the state of sync); nil: none
@property(nonatomic, nullable) NSView *footerView;

/* what the menus do, without their alerts */

// a folder named "New Folder" (or "New Folder 2", ...), selected (the delegate is told) and
// renamed in place when the sidebar is in a window; nil on error
- (nullable NSString *)createFolderWithError:(NSError **)error;
// BRS_ERR_CONFLICT: a folder of that name exists
- (BOOL)renameFolder:(NSString *)folderID to:(NSString *)name error:(NSError **)error;
- (BOOL)deleteFolder:(NSString *)folderID error:(NSError **)error;
// before nil: at the end
- (BOOL)moveFolder:(NSString *)folderID before:(nullable NSString *)before error:(NSError **)error;
// notes dropped onto a source: a folder takes them (from the trash too), the trash trashes them
- (BOOL)dropNotes:(NSArray<NSString *> *)noteIDs onSource:(BRSSource *)source;
// reads the library again now (it does by itself on BRSLibraryDidChangeNotification)
- (void)reload;

/* what it shows (tests) */
@property(readonly) NSOutlineView *outlineView;
// the sources in the order of their rows, the section headers left out
@property(readonly, copy) NSArray<BRSSource *> *sources;
// the title and the count of a source's row (nil, NSNotFound: no such row)
- (nullable NSString *)titleOfSource:(BRSSource *)source;
- (NSUInteger)countOfSource:(BRSSource *)source;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H
