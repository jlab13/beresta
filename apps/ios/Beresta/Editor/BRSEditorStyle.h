#ifndef BRS_EDITOR_BRSEDITORSTYLE_H
#define BRS_EDITOR_BRSEDITORSTYLE_H

/* =========================================================
 * the look of the editor: the style spans of the core (docs/design.md §6, level "a": markers
 * shown, dimmed) turned into text attributes, at the user's text size scaled by Dynamic Type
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

// the text size changed (⌘+, ⌘−, ⌘0): every editor restyles itself
extern NSNotificationName const BRSEditorStyleDidChangeNotification;

@interface BRSEditorStyle : NSObject

// the user's base size of the text before Dynamic Type, kept in the user defaults
+ (CGFloat)fontSize;
+ (CGFloat)defaultFontSize;
// a step up or down the list of sizes (0: the default); posts BRSEditorStyleDidChangeNotification
+ (void)stepFontSize:(NSInteger)step;

// size: the user's base size; traits: their content size category scales it (Dynamic Type);
// tint: the colour of tags (the app's accent)
- (instancetype)initWithFontSize:(CGFloat)size traits:(nullable UITraitCollection *)traits tint:(nullable UIColor *)tint;
// the base size after Dynamic Type: the size of body text
@property(readonly) CGFloat fontSize;
// the plain text of a note (and what the user types)
@property(readonly, copy) NSDictionary<NSAttributedStringKey, id> *bodyAttributes;

// the text with the attributes of these spans (sorted, outer before inner; clamped to the text)
- (NSAttributedString *)styledString:(NSString *)text spans:(const struct brs_span_t *_Nullable)spans count:(size_t)n;
// gives storage the attributes of styled (the same characters) where they differ, so only what
// changed is laid out again; attributes not ours (someone else's) are kept
+ (void)applyStyled:(NSAttributedString *)styled toStorage:(NSTextStorage *)storage;

@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORSTYLE_H
