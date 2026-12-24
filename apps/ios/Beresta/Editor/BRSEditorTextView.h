#ifndef BRS_EDITOR_BRSEDITORTEXTVIEW_H
#define BRS_EDITOR_BRSEDITORTEXTVIEW_H

/* =========================================================
 * the editor's text view (TextKit 1): a UITextView that hands what the core must decide (marked
 * text, paste, Select All in a table, undo, the system's Bold and Italic) to its host, the editor
 * view controller. It changes no text of its own beyond what UITextView does.
 *
 * Undo: its undoManager is the core's. Whatever asks it (⌘Z, the iPad keyboard's buttons,
 * shake, the three-finger gestures) gets brs_editor_undo/redo; UITextView's own registrations
 * are ignored.
 * ========================================================= */

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@class BRSEditorTextView;

@protocol BRSEditorTextViewHost <NSObject>
// marked text (IME) may have begun or ended
- (void)textViewMarkedTextDidChange:(BRSEditorTextView *)textView;
// text typed at the selection (no marked text): YES if the host did what it means itself (Return
// and Tab as the core's commands, an edit widened to a whole attachment link), so the view
// types nothing
- (BOOL)textView:(BRSEditorTextView *)textView handleTypedText:(NSString *)text;
// Backspace (no marked text): YES if the host made it itself (the formatted view: the core
// decides what of the hidden markup goes)
- (BOOL)textViewDeleteBackward:(BRSEditorTextView *)textView;
// paste what the pasteboard has (attachments, rich text as Markdown, text; only text when
// plain); NO if nothing was pasted
- (BOOL)textView:(BRSEditorTextView *)textView paste:(UIPasteboard *)pasteboard plain:(BOOL)plain;
// Select All: YES if the host selected something smaller (a table cell, the table)
- (BOOL)textViewSelectAll:(BRSEditorTextView *)textView;
// undo and redo through the core
- (BOOL)textViewCanUndo:(BRSEditorTextView *)textView;
- (BOOL)textViewCanRedo:(BRSEditorTextView *)textView;
- (void)textViewUndo:(BRSEditorTextView *)textView redo:(BOOL)redo;
// the system's own text actions the host answers for: toggleBoldface:, toggleItalics:,
// increaseSize:, decreaseSize: (sent on to the host's actions), paste:, pasteAndMatchStyle:
- (BOOL)textView:(BRSEditorTextView *)textView canPerformTextAction:(SEL)action;
- (void)textView:(BRSEditorTextView *)textView performTextAction:(SEL)action sender:(nullable id)sender;
@end

@interface BRSEditorTextView : UITextView
@property(weak, nullable) id<BRSEditorTextViewHost> host;
// the undo or redo the core can do changed: the keyboard's buttons and menus ask again
- (void)undoStateDidChange;
// the character under a point in the view (not the insertion point near it), or NSNotFound
- (NSUInteger)characterIndexAtPoint:(CGPoint)point;
// the text of the selection; the pasteboard gets plain text only (a note is Markdown)
- (void)copyPlainText;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORTEXTVIEW_H
