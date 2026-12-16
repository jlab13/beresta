#ifndef BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H
#define BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H

/* =========================================================
 * the list of notes of a source (or of a search): title, date, snippet, thumbnail
 *
 * Rows are read lazily in pages of 100 (docs/api.md §6) and read again on
 * BRSLibraryDidChangeNotification, the selection kept by the note's id. The note actions of
 * App/BRSActions.h (pin, delete, recover, sort, import, export, open in a window) act on the
 * selected note.
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

// a note dragged out of the list (onto a folder of the sidebar): its id, one pasteboard item per
// note; the item carries the note's Markdown as plain text too
extern NSPasteboardType const BRSNotePasteboardType;

@class BRSNoteListViewController;

@protocol BRSNoteListDelegate <NSObject>
// nil: no note is selected (the editor shows nothing)
- (void)noteList:(BRSNoteListViewController *)list didSelectNote:(nullable NSString *)noteID;
@end

@interface BRSNoteListViewController : NSViewController
- (instancetype)initWithLibrary:(BRSLibrary *)library;
// the sort order is kept in defaults (tests pass a suite of their own)
- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults;
@property(weak, nullable) id<BRSNoteListDelegate> delegate;
// a new source selects its first note
@property(copy) BRSSource *source;
// non-empty: the search results over the whole library instead of the source
@property(copy, nullable) NSString *searchQuery;
@property(readonly, copy, nullable) NSString *selectedNoteID;
// selects it (and tells the delegate)
- (void)selectNoteID:(nullable NSString *)noteID;
// a new empty note where the source puts it (a tag source: "#tag" in its text), selected; nil on error
- (nullable NSString *)createNote;

/* what the menus do, without their panels and alerts */

// kept in the defaults; a search lists the best matches first whatever the order
@property(nonatomic) BRSNoteOrder order;
// a new note in the source's folder for each file (Markdown or plain text); the last is selected
- (NSArray<NSString *> *)importFilesAtURLs:(NSArray<NSURL *> *)urls error:(NSError **)error;
- (BOOL)exportNote:(NSString *)noteID toURL:(NSURL *)url error:(NSError **)error;
// reads the list again now (it does by itself, once per turn, on BRSLibraryDidChangeNotification)
- (void)reload;

/* what it shows (tests) */
@property(readonly) NSTableView *tableView;
@property(readonly) NSUInteger numberOfNotes;
- (nullable BRSNote *)noteAtRow:(NSInteger)row;
// the row's date: the time today, the weekday within a week, else the short date
+ (NSString *)stringForDate:(NSDate *)date now:(NSDate *)now;
// "N days left" in Recently Deleted
+ (NSString *)daysLeftForTrashedAt:(NSDate *)trashedAt now:(NSDate *)now;
// a search snippet: the matches (U+0002 ... U+0003) in bold, the marks dropped
+ (NSAttributedString *)snippet:(NSString *)snippet font:(NSFont *)font color:(NSColor *)color;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H
