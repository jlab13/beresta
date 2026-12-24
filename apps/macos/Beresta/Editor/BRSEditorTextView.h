#ifndef BRS_EDITOR_BRSEDITORTEXTVIEW_H
#define BRS_EDITOR_BRSEDITORTEXTVIEW_H

/* =========================================================
 * the editor's text view (TextKit 1): an NSTextView that hands what the core must decide (marked
 * text, clicks, paste, drops, undo, deletions over attachment links) to its host, the editor
 * view controller. It changes no text of its own beyond what NSTextView does.
 * ========================================================= */

#import <AppKit/AppKit.h>

NS_ASSUME_NONNULL_BEGIN

@class BRSEditorTextView;

@protocol BRSEditorTextViewHost <NSObject>
// marked text (IME) may have begun or ended
- (void)textViewMarkedTextDidChange:(BRSEditorTextView *)textView;
// a mouse down before the text view's own handling; YES: handled (a checkbox, an attachment)
- (BOOL)textView:(BRSEditorTextView *)textView mouseDown:(NSEvent *)event;
// the text view tracked a mouse down itself (the caret moved by mouse)
- (void)textViewDidTrackMouse:(BRSEditorTextView *)textView;
// paste what a pasteboard has (attachments, rich text as Markdown, text; only text when plain);
// NO if nothing was pasted
- (BOOL)textView:(BRSEditorTextView *)textView paste:(NSPasteboard *)pasteboard plain:(BOOL)plain;
// Select All: YES if the host selected something smaller (a table cell, the table)
- (BOOL)textViewSelectAll:(BRSEditorTextView *)textView;
// a drop: YES if the host takes the dragged things (files, images)
- (BOOL)textView:(BRSEditorTextView *)textView canTakeDrop:(id<NSDraggingInfo>)info;
- (BOOL)textView:(BRSEditorTextView *)textView takeDrop:(id<NSDraggingInfo>)info atIndex:(NSUInteger)index;
// the range an edit of range must change instead (a part of an attachment link takes the whole)
- (NSRange)textView:(BRSEditorTextView *)textView rangeForEditOfRange:(NSRange)range;
// the formatted view: YES if the host made this edit itself (a selection typed over or deleted:
// the core decides what of the hidden markup goes); NSTextView's is refused then
- (BOOL)textView:(BRSEditorTextView *)textView takeEditOfRange:(NSRange)range string:(NSString *)string;
// the formatted view: Backspace or Delete with no selection; YES if the host made it
- (BOOL)textView:(BRSEditorTextView *)textView deleteForward:(BOOL)forward;
// an insertion point moved out of an attachment link (to its nearer edge)
- (NSUInteger)textView:(BRSEditorTextView *)textView insertionIndexForIndex:(NSUInteger)index;
- (void)undo:(nullable id)sender;
- (void)redo:(nullable id)sender;
- (BOOL)validateMenuItem:(NSMenuItem *)item;
@end

@interface BRSEditorTextView : NSTextView
@property(weak, nullable) id<BRSEditorTextViewHost> host;
// the character under a point in the view (not the insertion point near it), or NSNotFound
- (NSUInteger)characterIndexAtPoint:(NSPoint)point;
// a link Command-click opens is at the point (view coordinates): the pointing hand shows there
- (BOOL)linkAtPoint:(NSPoint)point modifiers:(NSEventModifierFlags)modifiers;
// what paste: does, from any pasteboard
- (void)pasteFromPasteboard:(NSPasteboard *)pasteboard plain:(BOOL)plain;
@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORTEXTVIEW_H
