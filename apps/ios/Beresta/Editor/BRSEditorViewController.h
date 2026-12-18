#ifndef BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H
#define BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H

/* =========================================================
 * the editor of one note: a UITextView kept in step with brs_editor_t (docs/api.md §8)
 * ========================================================= */

#import <UIKit/UIKit.h>

#import "Core/BRSLibrary.h"

NS_ASSUME_NONNULL_BEGIN

@interface BRSEditorViewController : UIViewController

- (instancetype)initWithLibrary:(BRSLibrary *)library;

// the note shown; nil: none (an empty view). Setting it closes the previous editor
@property(nonatomic, copy, nullable) NSString *noteID;

// the text view (tests)
@property(readonly) UITextView *textView;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORVIEWCONTROLLER_H
