#ifndef BRS_CORE_BRSLIBRARY_H
#define BRS_CORE_BRSLIBRARY_H

/* =========================================================
 * BRSLibrary: the library of notes (brs_lib_t) for the app
 *
 * Lives on the main thread, like every text view (docs/api.md §3). Wraps the list calls of the
 * core into value objects and turns its change events into one notification per turn of the run
 * loop. The editor (Editor/) and sync (Sync/) use the brs_lib_t handle themselves.
 * ========================================================= */

#import <Foundation/Foundation.h>

#include <beresta/beresta.h>

#import "Core/BRSModel.h"

NS_ASSUME_NONNULL_BEGIN


/* ==== notifications ==== */

// what changed, collected over one turn of the main run loop; object: the library
extern NSNotificationName const BRSLibraryDidChangeNotification;
extern NSString *const BRSChangedNotesKey;		 // NSSet<NSString *>: notes created, changed, moved, pinned, trashed, restored
extern NSString *const BRSGoneNotesKey;			 // NSSet<NSString *>: notes purged
extern NSString *const BRSChangedFoldersKey;	 // NSSet<NSString *>: folders ("" the default one)
extern NSString *const BRSTagsChangedKey;		 // NSNumber YES if the tags changed
extern NSString *const BRSChangedAttachmentsKey; // NSSet<NSString *>: attachments that arrived

// a step of sync (or anything else not typed in the view) changed open notes: editors ask for
// their spans and attachments again
extern NSNotificationName const BRSLibraryDidApplyRemoteChangesNotification;
// the user edited a note: sync plans a round ~2 s later
extern NSNotificationName const BRSLibraryDidEditNotification;
// no editor has marked text (IME) any more: sync hands the held responses to the core
extern NSNotificationName const BRSLibraryCompositionDidEndNotification;


/* ==== the library ==== */

@interface BRSLibrary : NSObject

// ~/Library/Application Support/Beresta/library.db (attachments next to it), or the
// -BRSLibraryPath argument (a test library, with -BRSKeyFile: see BRSKeychain)
+ (NSString *)defaultPath;

+ (nullable instancetype)openAtPath:(NSString *)path key:(NSData *)key deviceName:(nullable NSString *)deviceName error:(NSError **)error;
// the first run: opens (or makes) the library with a key that is not kept yet, and keeps the key
// (BRSKeychain) only once it has opened it. A key that does not open a library already there
// (BRS_ERR_CRYPTO) is not kept: it would be loaded at every start, each ending in an error
+ (nullable instancetype)openAtPath:(NSString *)path
						 keepingKey:(NSData *)key
						 deviceName:(nullable NSString *)deviceName
							  error:(NSError **)error;

@property(readonly) brs_lib_t *handle;
@property(readonly, copy) NSString *path;
// the master key (BRS_KEY_LEN bytes): for the recovery key and pairing
@property(readonly, copy) NSData *key;

// stops sync, saves open notes and closes; later calls fail with BRS_ERR_STATE
- (void)close;

/* folders */
- (NSArray<BRSFolder *> *)folders;
- (nullable NSString *)createFolderNamed:(NSString *)name error:(NSError **)error;
- (BOOL)renameFolder:(NSString *)folderID to:(NSString *)name error:(NSError **)error;
// before nil: at the end
- (BOOL)moveFolder:(NSString *)folderID before:(nullable NSString *)before error:(NSError **)error;
// its notes go to the trash
- (BOOL)deleteFolder:(NSString *)folderID error:(NSError **)error;

/* notes */
- (NSArray<BRSNote *> *)notesForQuery:(nullable BRSNoteQuery *)query limit:(NSUInteger)limit offset:(NSUInteger)offset;
- (NSUInteger)noteCountForQuery:(nullable BRSNoteQuery *)query;
- (nullable BRSNote *)noteWithID:(NSString *)noteID;
// folder nil or "": the default one
- (nullable NSString *)createNoteInFolder:(nullable NSString *)folderID text:(nullable NSString *)text error:(NSError **)error;
- (BOOL)moveNote:(NSString *)noteID toFolder:(nullable NSString *)folderID error:(NSError **)error;
- (BOOL)pinNote:(NSString *)noteID pinned:(BOOL)pinned error:(NSError **)error;
- (BOOL)trashNote:(NSString *)noteID error:(NSError **)error;
- (BOOL)restoreNote:(NSString *)noteID error:(NSError **)error;
- (BOOL)purgeNote:(NSString *)noteID error:(NSError **)error;
// the whole text as Markdown
- (nullable NSString *)textOfNote:(NSString *)noteID error:(NSError **)error;

/* tags and search */
- (NSArray<BRSTag *> *)tags;
// the snippets mark matches with U+0002 ... U+0003
- (NSArray<BRSNote *> *)searchNotes:(NSString *)query limit:(NSUInteger)limit;

/* attachments */
- (nullable BRSAttachment *)attachmentWithID:(NSString *)attachmentID error:(NSError **)error;
// the decrypted file (decrypts it now unless cached)
- (nullable NSString *)openAttachment:(NSString *)attachmentID error:(NSError **)error;

/* housekeeping (docs/api.md §14) */
- (void)flush;
- (void)maintain;
- (void)trimCacheToBytes:(uint64_t)maxBytes;

/* hooks between the editor and sync */

// an editor began or ended marked text (IME); balanced
- (void)beginComposition;
- (void)endComposition;
@property(readonly, getter=isComposing) BOOL composing;
// the user typed in a note
- (void)noteDidEdit;
// remote changes reached open notes (sync calls it after brs_lib_sync_pump)
- (void)didApplyRemoteChanges;

@end


/* ==== errors ==== */

extern NSErrorDomain const BRSErrorDomain;

// an NSError for a return code of the core, with a message for the user
NSError *BRSErrorMake(int rc);
// sets *error (if error) and returns NO when rc is negative
BOOL BRSCheck(int rc, NSError **error);


NS_ASSUME_NONNULL_END

#endif // BRS_CORE_BRSLIBRARY_H
