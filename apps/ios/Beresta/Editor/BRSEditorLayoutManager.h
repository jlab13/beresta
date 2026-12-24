#ifndef BRS_EDITOR_BRSEDITORLAYOUTMANAGER_H
#define BRS_EDITOR_BRSEDITORLAYOUTMANAGER_H

/* =========================================================
 * the editor's layout manager (TextKit 1): draws what the text attributes of BRSEditorStyle
 * only mark: checkboxes over "[ ]", the background of code blocks, the bar of quotes, rules, the
 * grid of tables in the formatted view. Its delegate belongs to the attachment presenter
 * (BRSEditorAttachments.h), never the editor.
 * ========================================================= */

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

// the formatted view (docs/ui.md §5.1), for the delegate's glyph generation: the characters of
// glyphs (n of them, from chars) under BRSConcealAttribute get control glyphs of no width (hidden
// markup), null glyphs (hidden line breaks) or a bullet or dash glyph in font (a list marker); NO
// if none of them is hidden
BOOL BRSEditorConcealGlyphs(NSTextStorage *storage, const NSUInteger *chars, NSUInteger n, UIFont *font, CGGlyph *glyphs,
		NSGlyphProperty *props);
// whether the control glyph of character c is hidden markup: the delegate gives it
// NSControlCharacterActionZeroAdvancement
BOOL BRSEditorHiddenAction(NSTextStorage *storage, NSUInteger c);
// whether a line fragment of glyphs is a line the formatted view hides whole (a fence line, a
// setext underline, a table's delimiter row): it takes no room
BOOL BRSEditorCollapsesLine(NSLayoutManager *lm, NSRange glyphs);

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
