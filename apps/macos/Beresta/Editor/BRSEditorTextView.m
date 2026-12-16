#import "Editor/BRSEditorTextView.h"

@implementation BRSEditorTextView {
	BOOL _expanding;
}

- (NSUInteger)characterIndexAtPoint:(NSPoint)point {
	NSLayoutManager *lm = self.layoutManager;
	NSTextContainer *tc = self.textContainer;
	if (!lm || !tc || !self.textStorage.length)
		return NSNotFound;
	NSPoint p		   = NSMakePoint(point.x - self.textContainerOrigin.x, point.y - self.textContainerOrigin.y);
	CGFloat fraction   = 0;
	const NSUInteger g = [lm glyphIndexForPoint:p inTextContainer:tc fractionOfDistanceThroughGlyph:&fraction];
	const NSRect glyph = [lm boundingRectForGlyphRange:NSMakeRange(g, 1) inTextContainer:tc];
	if (!NSPointInRect(p, glyph))
		return NSNotFound;
	return [lm characterIndexForGlyphAtIndex:g];
}


/* ==== marked text (IME) ==== */

- (void)setMarkedText:(id)string selectedRange:(NSRange)selectedRange replacementRange:(NSRange)replacementRange {
	[super setMarkedText:string selectedRange:selectedRange replacementRange:replacementRange];
	[self.host textViewMarkedTextDidChange:self];
}

- (void)unmarkText {
	[super unmarkText];
	[self.host textViewMarkedTextDidChange:self];
}

- (void)insertText:(id)string replacementRange:(NSRange)replacementRange {
	[super insertText:string replacementRange:replacementRange];
	[self.host textViewMarkedTextDidChange:self];
}


/* ==== mouse ==== */

- (void)mouseDown:(NSEvent *)event {
	if ([self.host textView:self mouseDown:event])
		return;
	[super mouseDown:event]; // tracks until the mouse goes up
	[self.host textViewDidTrackMouse:self];
}


/* ==== edits over attachment links ==== */

// an edit that takes a part of an attachment link takes all of it: the link is one thing on
// screen. NSTextView cannot be told another range, so the edit is made here and the original refused
- (BOOL)shouldChangeTextInRanges:(NSArray<NSValue *> *)ranges replacementStrings:(NSArray<NSString *> *)strings {
	if (_expanding || !self.host || ranges.count != 1 || strings.count != 1 || self.hasMarkedText)
		return [super shouldChangeTextInRanges:ranges replacementStrings:strings];
	const NSRange r = ranges[0].rangeValue, wide = [self.host textView:self rangeForEditOfRange:r];
	if (NSEqualRanges(r, wide))
		return [super shouldChangeTextInRanges:ranges replacementStrings:strings];
	_expanding = YES;
	if ([super shouldChangeTextInRanges:@[ [NSValue valueWithRange:wide] ] replacementStrings:strings]) {
		[self.textStorage replaceCharactersInRange:wide withString:strings[0]];
		[self didChangeText];
		[self setSelectedRange:NSMakeRange(wide.location + strings[0].length, 0)];
	}
	_expanding = NO;
	return NO;
}


/* ==== paste and drop ==== */

- (void)paste:(id)sender {
	if ([self.host textViewPaste:self])
		return;
	[super pasteAsPlainText:sender];
	[self.host textViewDidPaste:self];
}

- (void)pasteAsPlainText:(id)sender {
	if ([self.host textViewPaste:self])
		return;
	[super pasteAsPlainText:sender];
	[self.host textViewDidPaste:self];
}

- (void)pasteAsRichText:(id)sender {
	if ([self.host textViewPaste:self])
		return;
	[super pasteAsPlainText:sender];
	[self.host textViewDidPaste:self];
}

- (NSArray<NSPasteboardType> *)acceptableDragTypes {
	NSArray *own		  = @[ NSPasteboardTypeFileURL, NSPasteboardTypePNG, NSPasteboardTypeTIFF ];
	NSMutableArray *types = [[super acceptableDragTypes] mutableCopy] ?: [NSMutableArray array];
	for (NSPasteboardType t in own)
		if (![types containsObject:t])
			[types addObject:t];
	return types;
}

- (NSDragOperation)dragOperationForDraggingInfo:(id<NSDraggingInfo>)info type:(NSPasteboardType)type {
	if (self.isEditable && [self.host textView:self canTakeDrop:info])
		return NSDragOperationCopy;
	return [super dragOperationForDraggingInfo:info type:type];
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
	if (self.isEditable && [self.host textView:self canTakeDrop:info]) {
		NSPoint p = [self convertPoint:info.draggingLocation fromView:nil];
		return [self.host textView:self takeDrop:info atIndex:[self characterIndexForInsertionAtPoint:p]];
	}
	return [super performDragOperation:info];
}


/* ==== keys and menus ==== */

// Command-Delete is "Delete Note" in the menu, but in text it deletes to the start of the line,
// as everywhere else in macOS: a slip of the finger must not throw the note away
- (BOOL)performKeyEquivalent:(NSEvent *)event {
	const NSEventModifierFlags mods = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask & ~NSEventModifierFlagCapsLock;
	if (self.window.firstResponder == self && mods == NSEventModifierFlagCommand &&
			[event.charactersIgnoringModifiers isEqualToString:@"\x7f"]) {
		[self doCommandBySelector:@selector(deleteToBeginningOfLine:)];
		return YES;
	}
	return [super performKeyEquivalent:event];
}

- (void)undo:(id)sender {
	[self.host undo:sender];
}

- (void)redo:(id)sender {
	[self.host redo:sender];
}

- (BOOL)validateMenuItem:(NSMenuItem *)item {
	if (item.action == @selector(undo:) || item.action == @selector(redo:))
		return self.host ? [self.host validateMenuItem:item] : NO;
	return [super validateMenuItem:item];
}

@end
