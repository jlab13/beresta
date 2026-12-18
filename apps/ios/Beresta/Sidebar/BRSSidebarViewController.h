#ifndef BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H
#define BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H

/* =========================================================
 * the sidebar: All Notes, the folders (the default "Notes" first), the tags, Recently Deleted
 *
 * A list (UICollectionView) over the library, its counts following
 * BRSLibraryDidChangeNotification. It looks like a sidebar in a regular width and like a plain
 * inset list when the split view is collapsed (iPhone). The selected source is remembered in
 * the user defaults.
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@class BRSSidebarViewController;

@protocol BRSSidebarDelegate <NSObject>
- (void)sidebar:(BRSSidebarViewController *)sidebar didSelectSource:(BRSSource *)source;
@end

@interface BRSSidebarViewController : UIViewController

// restores the source selected last time (All Notes if it is gone); defaults: tests pass a
// suite of their own
- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults;

@property(weak, nullable) id<BRSSidebarDelegate> delegate;
@property(readonly, copy) BRSSource *selectedSource;
// selects it without telling the delegate
- (void)selectSource:(BRSSource *)source;

// reads the library again now (it does by itself on BRSLibraryDidChangeNotification)
- (void)reload;

/* what it shows (tests) */
@property(readonly) UICollectionView *collectionView;
// the sources in the order of their rows
@property(readonly, copy) NSArray<BRSSource *> *sources;
// the title and the count of a source's row (nil, NSNotFound: no such row)
- (nullable NSString *)titleOfSource:(BRSSource *)source;
- (NSUInteger)countOfSource:(BRSSource *)source;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_SIDEBAR_BRSSIDEBARVIEWCONTROLLER_H
