#ifndef BRS_EDITOR_BRSEDITORSTYLE_H
#define BRS_EDITOR_BRSEDITORSTYLE_H

/* =========================================================
 * the look of the editor: the style spans of the core turned into text attributes, in either
 * view (docs/ui.md §5.1): the source with its markers dimmed (level "a"), or formatted (the
 * markup not drawn: the layout manager's delegate gives the hidden ranges glyphs of no width);
 * at the user's text size scaled by Dynamic Type
 * ========================================================= */

#import <UIKit/UIKit.h>

#include <beresta/beresta.h>

NS_ASSUME_NONNULL_BEGIN

// attributes of our own, drawn by BRSEditorLayoutManager or read by the editor
extern NSAttributedStringKey const BRSTaskAttribute;	  // NSNumber: the checkbox "[ ]" (YES if checked)
extern NSAttributedStringKey const BRSCodeBlockAttribute; // @YES: a fenced or indented code block
extern NSAttributedStringKey const BRSQuoteAttribute;	  // @YES: a block quote
extern NSAttributedStringKey const BRSRuleAttribute;	  // @YES: a thematic break
extern NSAttributedStringKey const BRSTableAttribute;	  // @YES: a pipe table (its keys are the core's table commands)
extern NSAttributedStringKey const BRSURLAttribute;		  // NSURL: a tap (out of editing) or a Command-tap opens it
extern NSAttributedStringKey const BRSConcealAttribute;	  // NSNumber: enum brs_conceal_t, text the formatted view does not draw as it is
extern NSAttributedStringKey const BRSTablePipeAttribute; // @YES: a pipe of a table the formatted view draws as a grid line

// the text size or the view changed (⌘+, ⌘−, ⌘0, Hide Markdown): every editor restyles itself
extern NSNotificationName const BRSEditorStyleDidChangeNotification;

@interface BRSEditorStyle : NSObject

// the user's base size of the text before Dynamic Type, kept in the user defaults
+ (CGFloat)fontSize;
+ (CGFloat)defaultFontSize;
// a step up or down the list of sizes (0: the default); posts BRSEditorStyleDidChangeNotification
+ (void)stepFontSize:(NSInteger)step;

// the formatted view (View > Hide Markdown, the note's … menu), kept in the user defaults; setting
// it posts BRSEditorStyleDidChangeNotification
@property(class) BOOL formatted;

// size: the user's base size; traits: their content size category scales it (Dynamic Type);
// tint: the colour of tags (the app's accent); formatted: the formatted view
- (instancetype)initWithFontSize:(CGFloat)size
						  traits:(nullable UITraitCollection *)traits
							tint:(nullable UIColor *)tint
					   formatted:(BOOL)formatted;
@property(readonly) BOOL formatted;
// the base size after Dynamic Type: the size of body text
@property(readonly) CGFloat fontSize;
// the plain text of a note (and what the user types)
@property(readonly, copy) NSDictionary<NSAttributedStringKey, id> *bodyAttributes;

// the text with the attributes of these spans (sorted, outer before inner; clamped to the text)
// and, in the formatted view, of the hidden ranges
- (NSAttributedString *)styledString:(NSString *)text
							   spans:(const struct brs_span_t *_Nullable)spans
							   count:(size_t)n
						   concealed:(const struct brs_concealed_t *_Nullable)hidden
							   count:(size_t)nh;
// gives storage the attributes of styled (the same characters) where they differ, so only what
// changed is laid out again; attributes not ours (someone else's) are kept
+ (void)applyStyled:(NSAttributedString *)styled toStorage:(NSTextStorage *)storage;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORSTYLE_H
