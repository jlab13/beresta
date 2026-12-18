#ifndef BRS_EDITOR_BRSEDITORLAYOUTMANAGER_H
#define BRS_EDITOR_BRSEDITORLAYOUTMANAGER_H

/* =========================================================
 * the editor's layout manager (TextKit 1): draws what the text attributes of BRSEditorStyle
 * only mark: checkboxes over "[ ]", the background of code blocks, the bar of quotes, rules.
 * Its delegate belongs to the attachment presenter (BRSEditorAttachments.h), never the editor.
 * ========================================================= */

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface BRSEditorLayoutManager : NSLayoutManager
// the fill of a checked checkbox: the text view's tint (nil: the system blue)
@property(nonatomic, nullable) UIColor *accentColor;
// the checkbox drawn over the characters of a task's "[ ]", in text view coordinates (origin:
// the text container's)
- (CGRect)checkboxRectForCharacterRange:(NSRange)range origin:(CGPoint)origin;
// the union of the line fragments of a range of characters, in container coordinates
- (CGRect)linesRectForCharacterRange:(NSRange)chars;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORLAYOUTMANAGER_H
