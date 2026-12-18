#ifndef BRS_SYNC_BRSFORM_H
#define BRS_SYNC_BRSFORM_H

/* =========================================================
 * a form as iOS shows one: an inset grouped list (UICollectionView) of rows of a few kinds (a
 * text field with its title, a switch, a pop-up menu, a button, a line of text with an icon, a
 * view of its own), in sections with a header and a footer. The screens of Sync/ (the first
 * run, Settings, the recovery key, adding a device) are such forms; the first run's pages put
 * their buttons in a bar at the bottom.
 * ========================================================= */

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, BRSFormRowStyle) {
	BRSFormRowField,  // a title and a one-line text field (secure: a password)
	BRSFormRowArea,	  // a text view of a few lines, monospaced (a code typed or pasted)
	BRSFormRowToggle, // a title and a switch
	BRSFormRowPopUp,  // a title and a pop-up menu of choices
	BRSFormRowButton, // a title (and image) in the tint colour (red: destructive) that acts when tapped
	BRSFormRowLink,	  // a title and an image, a chevron: opens a page when tapped
	BRSFormRowLabel,  // an image (or a spinner: busy) and a wrapping text: a status, a note
	BRSFormRowValue,  // a title and a value beside it
	BRSFormRowView,	  // a view of its own (the recovery key's box, a QR code)
};

@class BRSFormRow;
typedef void (^BRSFormRowHandler)(BRSFormRow *row);

@interface BRSFormRow : NSObject
+ (instancetype)rowWithID:(NSString *)identifier style:(BRSFormRowStyle)style title:(nullable NSString *)title;
// the list's item and the accessibility identifier of the control (the field, the switch, the cell)
@property(readonly, copy) NSString *identifier;
@property(readonly) BRSFormRowStyle style;
@property(copy, nullable) NSString *title;
// a field's text, a label's or a value's
@property(copy, nullable) NSString *text;
@property(copy, nullable) NSString *placeholder;
@property(nullable) UIImage *image;
@property(nullable) UIColor *tint; // the image's; a label's text too if textTinted
@property BOOL textTinted;
@property BOOL enabled; // YES at first
@property BOOL busy;	// a label: a spinner instead of the image
@property BOOL destructive;
@property BOOL plain; // no background: text on the list's own (an introduction)
/* fields */
@property BOOL secure;
@property UIKeyboardType keyboardType;
@property UITextAutocapitalizationType autocapitalization; // none at first
@property(copy, nullable) UITextContentType contentType;
@property UIReturnKeyType returnKeyType;
/* a switch */
@property BOOL on;
/* a pop-up menu: the titles of its choices and the one chosen */
@property(copy, nullable) NSArray<NSString *> *choices;
@property NSInteger selection;
// a field typed in, a switch flipped, a choice made
@property(copy, nullable) BRSFormRowHandler changed;
// a button or a link tapped; Return in a field
@property(copy, nullable) BRSFormRowHandler action;
// BRSFormRowArea: an image pasted (a screenshot of a QR code), not text
@property(copy, nullable) void (^pastedImage)(UIImage *image);
// BRSFormRowView: the view, as tall as it says (Auto Layout)
@property(nullable) UIView *view;
// VoiceOver: a label or value read instead of the text
@property(copy, nullable) NSString *accessibilityText;
@end

@interface BRSFormSection : NSObject
+ (instancetype)sectionWithID:(NSString *)identifier rows:(NSArray<BRSFormRow *> *)rows;
@property(readonly, copy) NSString *identifier;
@property(copy, nullable) NSString *header;
@property(copy, nullable) NSString *footer;
@property(copy) NSArray<BRSFormRow *> *rows;
@end

@interface BRSFormViewController : UIViewController
@property(readonly) UICollectionView *collectionView;
// what the list shows; a change of rows animates once the list is on screen
@property(nonatomic, copy) NSArray<BRSFormSection *> *sections;
- (nullable BRSFormRow *)rowWithID:(NSString *)identifier;
- (nullable BRSFormSection *)sectionWithID:(NSString *)identifier;
// the rows changed in place (text, image, enabled): their cells again, a field keeps its focus
- (void)reconfigureRows:(NSArray<NSString *> *)identifiers;
// a section's footer changed
- (void)reconfigureFooterOfSection:(NSString *)identifier;
// the field (or text view) of the row takes the keyboard
- (void)focusRow:(NSString *)identifier;
// the field (or text view) of the row, once its cell is on screen (tests)
- (nullable UIView *)inputOfRow:(NSString *)identifier;

// buttons at the bottom, over the list (the first run): the first one prominent
@property(nonatomic, copy) NSArray<UIButton *> *bottomButtons;
// a toggle row shown in the bottom bar above the buttons, not in the list: the condition of the
// button it enables stays in sight however long the page is; rowWithID: finds it too
@property(nonatomic, nullable) BRSFormRow *bottomToggle;
// a large button for the bottom bar
+ (UIButton *)bottomButtonWithTitle:(NSString *)title prominent:(BOOL)prominent target:(id)target action:(SEL)action;
@end

// a title and a text above a form's first section (the pages of the first run), as a plain row's
// view
UIView *BRSFormIntroView(NSString *_Nullable symbol, NSString *title, NSString *_Nullable text);

NS_ASSUME_NONNULL_END

#endif // BRS_SYNC_BRSFORM_H
