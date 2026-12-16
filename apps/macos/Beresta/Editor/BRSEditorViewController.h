#ifndef BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H
#define BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H

/* =========================================================
 * the editor of one note: an NSTextView (TextKit 1) kept in step with brs_editor_t
 * ========================================================= */

#import <AppKit/AppKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSEditorViewController : NSViewController
- (instancetype)initWithLibrary:(BRSLibrary *)library;
// the note shown; nil: none (an empty view). Setting it closes the previous editor
@property(copy, nullable) NSString *noteID;
// make the text view the first responder, the caret at the end of an empty note
- (void)focusText;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H
