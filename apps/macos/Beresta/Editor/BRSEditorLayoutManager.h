#ifndef BRS_EDITOR_BRSEDITORLAYOUTMANAGER_H
#define BRS_EDITOR_BRSEDITORLAYOUTMANAGER_H

/* =========================================================
 * the editor's layout manager (TextKit 1): draws what the text attributes of BRSEditorStyle
 * only mark: checkboxes over "[ ]", the background of code blocks, the bar of quotes, rules.
 * Its delegate is the attachment presenter's, never the editor's.
 * ========================================================= */

#import <AppKit/AppKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface BRSEditorLayoutManager : NSLayoutManager
// the checkbox drawn over the characters of a task's "[ ]", in text view coordinates (origin:
// the text container's)
- (NSRect)checkboxRectForCharacterRange:(NSRange)range origin:(NSPoint)origin;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORLAYOUTMANAGER_H
