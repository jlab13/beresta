#ifndef BRS_IMPORT_BRSAPPLENOTESIMPORTER_H
#define BRS_IMPORT_BRSAPPLENOTESIMPORTER_H

/* =========================================================
 * the import from Apple Notes, one note at a time (BRSAppleNotesReader reads them): its body
 * HTML becomes Markdown as a paste does, its pictures attachments, its folder a folder of the
 * same name (nested ones "Parent / Child", an account's default folder the default one), its
 * dates the note's dates. A note imported once into a library is not imported again.
 * ========================================================= */

#import <Foundation/Foundation.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

// a note as notes-export.js writes it
@interface BRSAppleNote : NSObject
@property(copy) NSString *appleID;
@property(copy) NSString *account;
@property(copy) NSArray<NSString *> *folder; // names from the account down, empty: its default folder
@property(copy) NSString *name;
@property(copy) NSString *html;
@property int64_t created; // ms since 1970, 0 if unknown
@property int64_t modified;
@property BOOL locked;												  // password protected: Notes does not give its body
@property(copy) NSArray<NSDictionary<NSString *, id> *> *attachments; // {name, url (NSString or NSNull)}
// nil if the JSON is not a note
+ (nullable instancetype)noteWithJSON:(NSDictionary *)json;
@end

// a picture the body holds (a data: URL), in the order of the placeholders
@interface BRSNotesImage : NSObject
@property(copy) NSData *data;
@property(copy) NSString *mime;
@property(copy) NSString *placeholder; // the text in the Markdown that stands for it, on a line of its own
@end

// the Markdown of a body; its pictures are placeholders on lines of their own, given back in
// images (in order) and replaced by BRSAppleNotesImporter with the attachments
NSString *BRSMarkdownFromNotesHTML(NSString *html, NSMutableArray<BRSNotesImage *> *_Nullable images);

@interface BRSAppleNotesImporter : NSObject
// what was imported is kept in the standard defaults, per library
- (instancetype)initWithLibrary:(BRSLibrary *)library;
- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults NS_DESIGNATED_INITIALIZER;
- (instancetype)init NS_UNAVAILABLE;
// the id of the new note; nil with no error when skipped (locked, imported before)
- (nullable NSString *)importNote:(BRSAppleNote *)note error:(NSError **)error;

@property(readonly) NSUInteger imported;
@property(readonly) NSUInteger locked; // skipped: password protected
@property(readonly) NSUInteger again;  // skipped: imported before
@property(readonly) NSUInteger failed;
@property(readonly) NSUInteger lostAttachments; // files Notes does not give (PDFs, scans, drawings)
@end

NS_ASSUME_NONNULL_END

#endif // BRS_IMPORT_BRSAPPLENOTESIMPORTER_H
