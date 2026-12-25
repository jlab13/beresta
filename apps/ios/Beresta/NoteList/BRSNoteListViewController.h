#ifndef BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H
#define BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H

/* =========================================================
 * the list of notes of a source (or of a search): title, date, snippet, thumbnail
 *
 * A list (UICollectionView, inset grouped as in Notes) with the pinned notes in a section of their
 * own. Rows are read in pages of 100 as the list scrolls to them (docs/api.md §6); after each
 * change the pages read are read again and only the differences move (a diffable data source).
 * The selection is kept by the notes' ids. In edit mode ("Select Notes") several notes are
 * checked for Move and Delete. Search (UISearchController) covers the whole library but Recently
 * Deleted. The note actions of App/BRSActions.h (pin, delete, recover, export, import, sort) are
 * this list's, validated with -canPerformAction:withSender: and -validateCommand:; swipe actions
 * and context menus do the same for one row.
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"
#import "Core/BRSTrashUndo.h"

NS_ASSUME_NONNULL_BEGIN

// a note copied from the list: its id, one pasteboard item per note with its Markdown as plain
// text too (docs/ui.md §4.9)
extern NSString *const BRSNotePasteboardType;

@class BRSNoteListViewController;

@protocol BRSNoteListDelegate <NSObject>
// the note for the editor; nil: none. open: the person asked for it (a tap, a new or imported
// note), so the window shows the editor; else the list only follows a change (the note left the
// list, a new source) and the window shows what it showed
- (void)noteList:(BRSNoteListViewController *)list didSelectNote:(nullable NSString *)noteID open:(BOOL)open;
@end

@interface BRSNoteListViewController : UIViewController

// the sort order is kept in defaults (tests pass a suite of their own)
- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults NS_DESIGNATED_INITIALIZER;
- (instancetype)initWithNibName:(nullable NSString *)nib bundle:(nullable NSBundle *)bundle NS_UNAVAILABLE;
- (instancetype)initWithCoder:(NSCoder *)coder NS_UNAVAILABLE;

@property(weak, nullable) id<BRSNoteListDelegate> delegate;
// what deletes the notes and brings them back (the window's)
@property(nonatomic) BRSTrashUndo *trashUndo;
// a new source ends the search; it selects its first note while keepsSelection
@property(nonatomic, copy) BRSSource *source;
// the source's name: the list's title
@property(readonly, copy) NSString *sourceTitle;

// YES (the window is expanded: the editor beside the list): a note stays selected, a new source
// selects its first note and a note that leaves the list gives its row to the next one, as on
// the Mac. NO (collapsed, iPhone): the list selects nothing by itself, and the note open in the
// editor is let go when the list shows again. Also: the note count and New Note in the bottom
// toolbar when NO, in the navigation bar when YES
@property(nonatomic) BOOL keepsSelection;

// non-empty: the search results over the whole library instead of the source
@property(nonatomic, copy, nullable) NSString *searchQuery;
// shows the search field and puts the focus in it
- (void)beginSearch;
// clears the search field and leaves it
- (void)endSearch;

// the note the editor shows
@property(readonly, copy, nullable) NSString *selectedNoteID;
// what the note actions act on: the checked notes in edit mode, else the selected one
@property(readonly, copy) NSArray<NSString *> *selectedNoteIDs;
// selects it (and tells the delegate, as opened when open)
- (void)selectNoteID:(nullable NSString *)noteID open:(BOOL)open;
// reads the list again; is the note in it?
- (BOOL)reloadAndFindNote:(NSString *)noteID;
// New Note works here: not in Recently Deleted, unless searching
@property(readonly) BOOL canCreateNote;
// a new empty note where the source puts it (a tag source: "#tag" in its text), selected and
// opened; nil on error (shown)
- (nullable NSString *)createNote;

// an alert over the list; nil: "The note could not be changed."
- (void)showError:(nullable NSError *)error;

/* what the menus do, without their sheets and alerts */

// kept in the defaults; a search lists the best matches first whatever the order
@property(nonatomic) BRSNoteOrder order;
// pins them all unless all are pinned (then unpins them); notes in the trash are skipped
- (BOOL)togglePinnedNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error;
// one step of trashUndo
- (BOOL)trashNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error;
- (BOOL)restoreNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error;
- (BOOL)purgeNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error;
// notes in the trash are recovered first
- (BOOL)moveNotes:(NSArray<NSString *> *)noteIDs toFolder:(NSString *)folderID error:(NSError **)error;
// the folders "Move To" offers for these notes: all but the one every note is in already
- (NSArray<BRSFolder *> *)foldersToMoveNotes:(NSArray<NSString *> *)noteIDs;
// a new note in the source's folder for each file (Markdown or plain text); the last is selected
- (NSArray<NSString *> *)importFilesAtURLs:(NSArray<NSURL *> *)urls error:(NSError **)error;
- (BOOL)exportNote:(NSString *)noteID toURL:(NSURL *)url error:(NSError **)error;
// a file each in a new temporary folder ("Title.md", "Title 2.md"): what the share sheet sends
- (nullable NSArray<NSURL *> *)exportFilesForNotes:(NSArray<NSString *> *)noteIDs error:(NSError **)error;
// the notes on the pasteboard: their ids and their Markdown (docs/ui.md §4.9)
- (void)copyNotes:(NSArray<NSString *> *)noteIDs toPasteboard:(UIPasteboard *)pasteboard;

// reads the list again now (it does by itself, once per turn, on BRSLibraryDidChangeNotification)
- (void)reload;

/* what it shows (tests) */
@property(readonly) UICollectionView *collectionView;
// all the notes of the source (or the search results)
@property(readonly) NSUInteger numberOfNotes;
// the rows read so far (whole pages)
@property(readonly) NSUInteger numberOfLoadedNotes;
// the pinned notes at the top, in a section of their own (0: one section, no headers)
@property(readonly) NSUInteger numberOfPinnedNotes;
// reads its page if it was not read yet
- (nullable BRSNote *)noteAtIndex:(NSUInteger)index;
// the text of the note count ("3 notes")
@property(readonly, copy) NSString *countText;
// the row's date: the time today, "Yesterday", the weekday within a week, else the short date
+ (NSString *)stringForDate:(NSDate *)date now:(NSDate *)now;
// "N days left" in Recently Deleted
+ (NSString *)daysLeftForTrashedAt:(NSDate *)trashedAt now:(NSDate *)now;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_NOTELIST_BRSNOTELISTVIEWCONTROLLER_H
