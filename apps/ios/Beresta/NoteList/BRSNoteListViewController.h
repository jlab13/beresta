#ifndef BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H
#define BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H

/* =========================================================
 * the list of notes of a source: title, date and snippet; a new note
 *
 * A list (UICollectionView) read again on BRSLibraryDidChangeNotification, the selection kept by
 * the notes' ids.
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@class BRSNoteListViewController;

@protocol BRSNoteListDelegate <NSObject>
// nil: no note is selected (the editor shows nothing)
- (void)noteList:(BRSNoteListViewController *)list didSelectNote:(nullable NSString *)noteID;
@end

@interface BRSNoteListViewController : UIViewController

// defaults: tests pass a suite of their own
- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults;

@property(weak, nullable) id<BRSNoteListDelegate> delegate;
@property(nonatomic, copy) BRSSource *source;

// the note the editor shows
@property(readonly, copy, nullable) NSString *selectedNoteID;
// selects it (and tells the delegate)
- (void)selectNoteID:(nullable NSString *)noteID;
// a new empty note where the source puts it, selected; nil on error
- (nullable NSString *)createNote;

// reads the list again now (it does by itself on BRSLibraryDidChangeNotification)
- (void)reload;

/* what it shows (tests) */
@property(readonly) UICollectionView *collectionView;
@property(readonly) NSUInteger numberOfNotes;
- (nullable BRSNote *)noteAtIndex:(NSUInteger)index;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H
