#ifndef BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H
#define BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H

/* =========================================================
 * the list of notes of a source (or of a search): title, date, snippet, thumbnail
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@class BRSNoteListViewController;

@protocol BRSNoteListDelegate <NSObject>
// nil: no note is selected (the editor shows nothing)
- (void)noteList:(BRSNoteListViewController *)list didSelectNote:(nullable NSString *)noteID;
@end

@interface BRSNoteListViewController : NSViewController
- (instancetype)initWithLibrary:(BRSLibrary *)library;
@property(weak, nullable) id<BRSNoteListDelegate> delegate;
@property(copy) BRSSource *source;
// non-empty: the search results over the whole library instead of the source
@property(copy, nullable) NSString *searchQuery;
@property(readonly, copy, nullable) NSString *selectedNoteID;
// selects it (and tells the delegate)
- (void)selectNoteID:(nullable NSString *)noteID;
// a new empty note where the source puts it (a tag source: "#tag" in its text), selected; nil on error
- (nullable NSString *)createNote;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H
