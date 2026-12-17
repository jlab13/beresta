#ifndef BRS_IMPORT_BRSAPPLENOTESIMPORTCONTROLLER_H
#define BRS_IMPORT_BRSAPPLENOTESIMPORTCONTROLLER_H

/* =========================================================
 * File > Import from Notes: reads Apple Notes with osascript (notes-export.js, which only reads;
 * macOS asks once whether Beresta may control Notes), imports each note as it comes with
 * BRSAppleNotesImporter and shows the progress in a sheet, then what was done
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

// reads the JSON lines of notes-export.js from a running task; the callbacks on the main thread
@interface BRSAppleNotesReader : NSObject
// the script and its interpreter: osascript, or for tests a command that prints the lines
- (instancetype)initWithLaunchPath:(NSString *)launchPath arguments:(NSArray<NSString *> *)arguments;
// the reader of Apple Notes
+ (instancetype)notesReader;
@property(copy, nullable) void (^onTotal)(NSUInteger total);
@property(copy, nullable) void (^onNote)(NSDictionary *json);
// error nil if it read everything
@property(copy, nullable) void (^onDone)(NSError *_Nullable error);
- (void)start;
// no callback comes after it
- (void)cancel;
@end

@interface BRSAppleNotesImportController : NSObject
// starts at once: a sheet on window
+ (void)importIntoLibrary:(BRSLibrary *)library window:(NSWindow *)window;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_IMPORT_BRSAPPLENOTESIMPORTCONTROLLER_H
