#import "Editor/BRSEditorTextView.h"


/* ==== undo through the core ==== */

// the undo manager of the text view: the core's undo behind NSUndoManager's face. Registration
// stays off for good, so UITextView's own typing undo never collects; undo and redo go to the host
@interface BRSEditorUndoManager : NSUndoManager
@property(weak, nullable) BRSEditorTextView *textView;
@end

@implementation BRSEditorUndoManager

- (instancetype)init {
	if ((self = [super init]))
		[super disableUndoRegistration];
	return self;
}

- (void)enableUndoRegistration {
	// UIKit pairs its own disable and enable calls: ours stays
}

- (BOOL)canUndo {
	BRSEditorTextView *tv = _textView;
	return tv && [tv.host textViewCanUndo:tv];
}

- (BOOL)canRedo {
	BRSEditorTextView *tv = _textView;
	return tv && [tv.host textViewCanRedo:tv];
}

- (void)undo {
	BRSEditorTextView *tv = _textView;
	if (tv)
		[tv.host textViewUndo:tv redo:NO];
}

- (void)undoNestedGroup {
	[self undo];
}

- (void)redo {
	BRSEditorTextView *tv = _textView;
	if (tv)
		[tv.host textViewUndo:tv redo:YES];
}

- (NSString *)undoActionName {
	return @"";
}

- (NSString *)redoActionName {
	return @"";
}

@end


/* ==== the text view ==== */

@implementation BRSEditorTextView {
	BRSEditorUndoManager *_undo;
}

- (NSUndoManager *)undoManager {
	if (!_undo) {
		_undo		   = [[BRSEditorUndoManager alloc] init];
		_undo.textView = self;
	}
	return _undo;
}

- (void)undoStateDidChange {
	// what UIKit listens to for the state of its undo buttons
	if (_undo)
		[NSNotificationCenter.defaultCenter postNotificationName:NSUndoManagerCheckpointNotification object:_undo];
	// the menu bar and the keys of a hardware keyboard (⌘Z) keep their validation until told
	[UIMenuSystem.mainSystem setNeedsRevalidate];
}

- (NSUInteger)characterIndexAtPoint:(CGPoint)point {
	NSLayoutManager *lm = self.layoutManager;
	NSTextContainer *tc = self.textContainer;
	if (!lm || !tc || !self.textStorage.length)
		return NSNotFound;
	const CGPoint p	   = CGPointMake(point.x - self.textContainerInset.left, point.y - self.textContainerInset.top);
	CGFloat fraction   = 0;
	const NSUInteger g = [lm glyphIndexForPoint:p inTextContainer:tc fractionOfDistanceThroughGlyph:&fraction];
	const CGRect glyph = [lm boundingRectForGlyphRange:NSMakeRange(g, 1) inTextContainer:tc];
	if (!CGRectContainsPoint(glyph, p))
		return NSNotFound;
	return [lm characterIndexForGlyphAtIndex:g];
}


/* ==== marked text (IME) ==== */

- (void)setMarkedText:(NSString *)markedText selectedRange:(NSRange)selectedRange {
	[super setMarkedText:markedText selectedRange:selectedRange];
	[self.host textViewMarkedTextDidChange:self];
}

- (void)setAttributedMarkedText:(NSAttributedString *)markedText selectedRange:(NSRange)selectedRange {
	[super setAttributedMarkedText:markedText selectedRange:selectedRange];
	[self.host textViewMarkedTextDidChange:self];
}

- (void)unmarkText {
	[super unmarkText];
	[self.host textViewMarkedTextDidChange:self];
}

// every key typed comes here (the software keyboard, a hardware one, dictation): Return and Tab
// are the core's commands, so they are asked about here rather than in the delegate's
// -textView:shouldChangeTextInRange:replacementText:, which UIKit does not ask for every path
- (void)insertText:(NSString *)text {
	id<BRSEditorTextViewHost> host = self.host;
	if (!self.markedTextRange && [host textView:self handleTypedText:text])
		return;
	[super insertText:text];
	[host textViewMarkedTextDidChange:self];
}

// Backspace, asked about here for the same reason
- (void)deleteBackward {
	if (!self.markedTextRange && [self.host textViewDeleteBackward:self])
		return;
	[super deleteBackward];
}


/* ==== the system's text actions ==== */

static BOOL hostAction(SEL a) {
	return a == @selector(toggleBoldface:) || a == @selector(toggleItalics:) || a == @selector(toggleUnderline:) ||
		   a == @selector(increaseSize:) || a == @selector(decreaseSize:) || a == @selector(paste:) || a == @selector(pasteAndMatchStyle:);
}

- (BOOL)canPerformAction:(SEL)action withSender:(id)sender {
	if (hostAction(action))
		return self.host && [self.host textView:self canPerformTextAction:action];
	if (action == @selector(undo:))
		return self.host && [self.host textViewCanUndo:self];
	if (action == @selector(redo:))
		return self.host && [self.host textViewCanRedo:self];
	if (action == @selector(cut:))
		return self.isEditable && self.selectedRange.length > 0 && !self.markedTextRange;
	if (action == @selector(copy:))
		return self.selectedRange.length > 0;
	return [super canPerformAction:action withSender:sender];
}

- (void)toggleBoldface:(id)sender {
	[self.host textView:self performTextAction:_cmd sender:sender];
}

- (void)toggleItalics:(id)sender {
	[self.host textView:self performTextAction:_cmd sender:sender];
}

- (void)toggleUnderline:(id)sender {
	// Markdown has no underline
}

- (void)increaseSize:(id)sender {
	[self.host textView:self performTextAction:_cmd sender:sender];
}

- (void)decreaseSize:(id)sender {
	[self.host textView:self performTextAction:_cmd sender:sender];
}

- (void)paste:(id)sender {
	if (!self.isEditable || ![self.host textView:self paste:UIPasteboard.generalPasteboard plain:NO])
		[self.host textView:self performTextAction:_cmd sender:nil]; // nothing to paste: the host says so
}

- (void)pasteAndMatchStyle:(id)sender {
	if (!self.isEditable || ![self.host textView:self paste:UIPasteboard.generalPasteboard plain:YES])
		[self.host textView:self performTextAction:_cmd sender:nil];
}

- (void)undo:(id)sender {
	[self.host textViewUndo:self redo:NO];
}

- (void)redo:(id)sender {
	[self.host textViewUndo:self redo:YES];
}

- (void)selectAll:(id)sender {
	// ⌘A in a table: the cell, then the table, then everything, as in Notes
	if (![self.host textViewSelectAll:self])
		[super selectAll:sender];
}


/* ==== copy ==== */

- (void)copyPlainText {
	const NSRange sel = self.selectedRange;
	if (sel.length && NSMaxRange(sel) <= self.textStorage.length)
		UIPasteboard.generalPasteboard.string = [self.textStorage.string substringWithRange:sel];
}

// the text view would copy the styled text too, and a paste anywhere would take the styles of
// the Markdown's look for formatting
- (void)copy:(id)sender {
	[self copyPlainText];
}

- (void)cut:(id)sender {
	if (!self.isEditable || !self.selectedRange.length)
		return;
	[self copyPlainText];
	// as typing does: through the text view (and its delegate), so the core hears of it
	UITextRange *r			 = self.selectedTextRange;
	id<UITextViewDelegate> d = self.delegate;
	if (r && (![d respondsToSelector:@selector(textView:shouldChangeTextInRange:replacementText:)] ||
					 [d textView:self shouldChangeTextInRange:self.selectedRange replacementText:@""]))
		[self replaceRange:r withText:@""];
}

@end
