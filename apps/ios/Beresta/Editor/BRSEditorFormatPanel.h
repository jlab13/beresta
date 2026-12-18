#ifndef BRS_EDITOR_BRSEDITORFORMATPANEL_H
#define BRS_EDITOR_BRSEDITORFORMATPANEL_H

/* =========================================================
 * the Format panel ("Aa"), as in Notes: the paragraph styles (Title, Heading, Subheading, Body,
 * Monostyle), bold, italic and strikethrough, the three lists, indent and quote. Each control
 * sends its action of App/BRSActions.h to the editor; the editor tells the panel what the
 * selection has, so the styles in use show selected.
 *
 * On iPhone the editor shows it in the keyboard's place (the text view's input view, its
 * selection still shown); on iPad in a popover from the Format button.
 * ========================================================= */

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, BRSParagraphKind) {
	BRSParagraphBody,
	BRSParagraphTitle,
	BRSParagraphHeading,
	BRSParagraphSubheading,
	BRSParagraphMonostyle,
};

typedef NS_ENUM(NSInteger, BRSListKind) {
	BRSListNone,
	BRSListBulleted,
	BRSListDashed,
	BRSListNumbered,
	BRSListChecklist,
};

// what the selection has, from the core's spans
struct BRSFormatState {
	BRSParagraphKind paragraph;
	BRSListKind list;
	BOOL bold, italic, strike, quote;
	BOOL enabled; // the note can be edited now (no composition, not in the trash)
};

@interface BRSEditorFormatPanel : UIView
// target: who gets the actions (the editor); close: the Done button's action on it
- (instancetype)initWithTarget:(id)target close:(SEL)close;
- (instancetype)initWithFrame:(CGRect)frame NS_UNAVAILABLE;
- (instancetype)initWithCoder:(NSCoder *)coder NS_UNAVAILABLE;
@property(nonatomic) struct BRSFormatState state;
// a popover's panel has no title row of its own (the popover is its frame)
@property(nonatomic) BOOL showsHeader;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORFORMATPANEL_H
