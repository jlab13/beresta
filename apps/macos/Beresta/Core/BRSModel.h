#ifndef BRS_CORE_BRSMODEL_H
#define BRS_CORE_BRSMODEL_H

/* =========================================================
 * value objects copied out of the core's callbacks (its strings live during the callback only)
 * ========================================================= */

#import <Foundation/Foundation.h>

#include <beresta/beresta.h>

NS_ASSUME_NONNULL_BEGIN


@interface BRSFolder : NSObject
- (instancetype)initWithFolder:(const struct brs_folder_t *)folder;
@property(readonly, copy) NSString *folderID; // @"" the default folder ("Нотатки")
@property(readonly, copy) NSString *name;
@property(readonly) NSUInteger noteCount;
@property(readonly, getter=isDefault) BOOL isDefault;
@end


@interface BRSNote : NSObject
- (instancetype)initWithNote:(const struct brs_note_t *)note;
@property(readonly, copy) NSString *noteID;
@property(readonly, copy) NSString *folderID;
@property(readonly, copy) NSString *title;	 // may be empty: the UI shows "New Note"
@property(readonly, copy) NSString *snippet; // search results: matches between U+0002 and U+0003
@property(readonly) NSDate *created;
@property(readonly) NSDate *updated; // the last edit of the text: the date a list shows
@property(readonly) NSDate *changed;
@property(readonly, getter=isPinned) BOOL pinned;
@property(readonly, getter=isTrashed) BOOL trashed;
@property(readonly, nullable) NSDate *trashedAt;
@property(readonly) NSUInteger tasksTotal;
@property(readonly) NSUInteger tasksDone;
@property(readonly) NSUInteger attachmentCount;
@property(readonly, copy) NSArray<NSString *> *tags; // without '#'
@property(readonly, copy, nullable) NSString *firstImageID;
@end


@interface BRSTag : NSObject
- (instancetype)initWithTag:(const struct brs_tag_t *)tag;
@property(readonly, copy) NSString *name; // without '#'
@property(readonly) NSUInteger noteCount;
@end


typedef NS_ENUM(NSInteger, BRSNoteOrder) {
	BRSNoteOrderUpdated = BRS_ORDER_UPDATED,
	BRSNoteOrderCreated = BRS_ORDER_CREATED,
	BRSNoteOrderTitle	= BRS_ORDER_TITLE,
};

@interface BRSNoteQuery : NSObject <NSCopying>
@property(copy, nullable) NSString *folderID; // nil: every folder; @"" the default one
@property(copy, nullable) NSString *tag;	  // without '#'
@property BOOL trash;
@property BRSNoteOrder order;
@end


@interface BRSAttachment : NSObject
- (instancetype)initWithAttachment:(const struct brs_attachment_t *)attachment;
@property(readonly, copy) NSString *attachmentID;
@property(readonly, copy) NSString *name;
@property(readonly, copy) NSString *mime;
@property(readonly) uint64_t size;
@property(readonly) NSUInteger width; // images: as attached, else 0
@property(readonly) NSUInteger height;
@property(readonly, copy, nullable) NSString *thumbPath; // a decrypted thumbnail
@property(readonly, copy, nullable) NSString *path;		 // the decrypted file if cached
@property(readonly, getter=isLocal) BOOL local;			 // NO: it comes with sync (BRSChangedAttachmentsKey)
@property(readonly, getter=isCached) BOOL cached;
@end


/* ==== what the sidebar selects ==== */

typedef NS_ENUM(NSInteger, BRSSourceKind) {
	BRSSourceAll,	 // every live note
	BRSSourceFolder, // value: the folder id (@"" the default one)
	BRSSourceTag,	 // value: the tag
	BRSSourceTrash,	 // "Recently Deleted"
};

@interface BRSSource : NSObject <NSCopying>
+ (instancetype)all;
+ (instancetype)folder:(NSString *)folderID;
+ (instancetype)tag:(NSString *)tag;
+ (instancetype)trash;
@property(readonly) BRSSourceKind kind;
@property(readonly, copy, nullable) NSString *value;
// the query of this source in an order
- (BRSNoteQuery *)queryWithOrder:(BRSNoteOrder)order;
// the folder a new note made while this source is shown goes to (the default one if none)
@property(readonly, copy) NSString *folderForNewNote;
@end


NS_ASSUME_NONNULL_END

#endif // BRS_CORE_BRSMODEL_H
