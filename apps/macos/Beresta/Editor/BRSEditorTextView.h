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
// paste: YES if the host inserted it (attachments); NO: the text view pastes plain text
- (BOOL)textViewPaste:(BRSEditorTextView *)textView;
// the text view pasted plain text (a user edit)
- (void)textViewDidPaste:(BRSEditorTextView *)textView;
// a drop: YES if the host takes the dragged things (files, images)
- (BOOL)textView:(BRSEditorTextView *)textView canTakeDrop:(id<NSDraggingInfo>)info;
- (BOOL)textView:(BRSEditorTextView *)textView takeDrop:(id<NSDraggingInfo>)info atIndex:(NSUInteger)index;
// the range an edit of range must change instead (a part of an attachment link takes the whole)
- (NSRange)textView:(BRSEditorTextView *)textView rangeForEditOfRange:(NSRange)range;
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
@end

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSEDITORTEXTVIEW_H
