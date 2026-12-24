#import "Editor/BRSEditorTextView.h"

#import "Editor/BRSEditorStyle.h"

@implementation BRSEditorTextView {
	BOOL _expanding;
	BOOL _composing; // in setMarkedText:
	BOOL _hand;		 // the pointing hand is shown over a link
	NSTrackingArea *_tracking;
	id _flagsMonitor;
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
	// the input method replaces what it replaces: the host takes no part of a composition
	_composing = YES;
	[super setMarkedText:string selectedRange:selectedRange replacementRange:replacementRange];
	_composing = NO;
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

- (BOOL)linkAtPoint:(NSPoint)point modifiers:(NSEventModifierFlags)modifiers {
	if ((modifiers & NSEventModifierFlagDeviceIndependentFlagsMask & ~NSEventModifierFlagCapsLock) != NSEventModifierFlagCommand)
		return NO;
	const NSUInteger i = [self characterIndexAtPoint:point];
	return i != NSNotFound && i < self.textStorage.length && [self.textStorage attribute:BRSURLAttribute atIndex:i effectiveRange:NULL];
}

// Command over a link shows the pointing hand, as a browser does: on moving the mouse and on
// pressing or letting go of Command with the mouse still (the text view need not have the focus)
- (void)updateLinkCursorAt:(NSPoint)windowPoint modifiers:(NSEventModifierFlags)modifiers {
	const NSPoint p = [self convertPoint:windowPoint fromView:nil];
	const BOOL over = NSPointInRect(p, self.visibleRect);
	const BOOL hand = over && self.window.isKeyWindow && [self linkAtPoint:p modifiers:modifiers];
	if (hand)
		[NSCursor.pointingHandCursor set];
	else if (_hand && over)
		[NSCursor.IBeamCursor set];
	_hand = hand;
}

- (void)updateTrackingAreas {
	[super updateTrackingAreas];
	if (!_tracking) {
		_tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect
												 options:NSTrackingMouseMoved | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
												   owner:self
												userInfo:nil];
		[self addTrackingArea:_tracking];
	}
}

- (void)viewDidMoveToWindow {
	[super viewDidMoveToWindow];
	if (_flagsMonitor) {
		[NSEvent removeMonitor:_flagsMonitor];
		_flagsMonitor = nil;
	}
	if (!self.window)
		return;
	__weak BRSEditorTextView *weakSelf = self;
	_flagsMonitor					   = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskFlagsChanged
																			   handler:^NSEvent *(NSEvent *event) {
															BRSEditorTextView *me = weakSelf;
															if (me && event.window == me.window)
																[me updateLinkCursorAt:me.window.mouseLocationOutsideOfEventStream
																			 modifiers:event.modifierFlags];
															return event;
																			   }];
}

- (void)dealloc {
	if (_flagsMonitor)
		[NSEvent removeMonitor:_flagsMonitor];
}

- (void)mouseMoved:(NSEvent *)event {
	[super mouseMoved:event];
	[self updateLinkCursorAt:event.locationInWindow modifiers:event.modifierFlags];
}

- (void)cursorUpdate:(NSEvent *)event {
	if ([self linkAtPoint:[self convertPoint:event.locationInWindow fromView:nil] modifiers:event.modifierFlags])
		[NSCursor.pointingHandCursor set];
	else
		[super cursorUpdate:event];
}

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
	if (!_composing && [self.host textView:self takeEditOfRange:ranges[0].rangeValue string:strings[0]])
		return NO;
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


/* ==== deleting in the formatted view ==== */

- (void)deleteBackward:(id)sender {
	if (!self.host || ![self.host textView:self deleteForward:NO])
		[super deleteBackward:sender];
}

- (void)deleteBackwardByDecomposingPreviousCharacter:(id)sender {
	if (!self.host || ![self.host textView:self deleteForward:NO])
		[super deleteBackwardByDecomposingPreviousCharacter:sender];
}

- (void)deleteForward:(id)sender {
	if (!self.host || ![self.host textView:self deleteForward:YES])
		[super deleteForward:sender];
}


/* ==== paste and drop ==== */

// every paste goes to the host: attachments, the Markdown of rich text, plain text
- (void)paste:(id)sender {
	[self pasteFromPasteboard:NSPasteboard.generalPasteboard plain:NO];
}

- (void)pasteAsPlainText:(id)sender {
	[self pasteFromPasteboard:NSPasteboard.generalPasteboard plain:YES];
}

- (void)pasteAsRichText:(id)sender {
	[self pasteFromPasteboard:NSPasteboard.generalPasteboard plain:NO];
}

- (void)pasteFromPasteboard:(NSPasteboard *)pasteboard plain:(BOOL)plain {
	if (!self.isEditable || ![self.host textView:self paste:pasteboard plain:plain])
		NSBeep();
}

static BOOL canPaste(NSPasteboard *pb) {
	NSArray *types = @[
		NSPasteboardTypeString, NSPasteboardTypeRTF, NSPasteboardTypeRTFD, NSPasteboardTypeHTML, NSPasteboardTypeFileURL,
		NSPasteboardTypePNG, NSPasteboardTypeTIFF, @"public.jpeg"
	];
	return [pb availableTypeFromArray:types] != nil;
}

- (NSArray<NSPasteboardType> *)acceptableDragTypes {
	NSArray *own		  = @[ NSPasteboardTypeFileURL, NSPasteboardTypePNG, NSPasteboardTypeTIFF ];
	NSMutableArray *types = [[super acceptableDragTypes] mutableCopy] ?: [NSMutableArray array];
	for (NSPasteboardType t in own)
		if (![types containsObject:t])
			[types addObject:t];
	return types;
}

// never inside an attachment link: the caret of a drag and where its text lands
- (NSUInteger)characterIndexForInsertionAtPoint:(NSPoint)point {
	const NSUInteger i = [super characterIndexForInsertionAtPoint:point];
	return self.host && i != NSNotFound ? [self.host textView:self insertionIndexForIndex:i] : i;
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

// ⌘A in a table: the cell, then the table, then everything, as in Notes
- (void)selectAll:(id)sender {
	if (![self.host textViewSelectAll:self])
		[super selectAll:sender];
}

// ⌘Return leaves the note for the list, as in Notes (no menu item has it: one key per item)
- (BOOL)performKeyEquivalent:(NSEvent *)event {
	const NSEventModifierFlags mods = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask & ~NSEventModifierFlagNumericPad;
	NSString *chars					= event.charactersIgnoringModifiers;
	const unichar c					= chars.length ? [chars characterAtIndex:0] : 0;
	if (self.window.firstResponder == self && mods == NSEventModifierFlagCommand && (c == '\r' || c == NSEnterCharacter) &&
			[self tryToPerform:@selector(focusNoteList:) with:self])
		return YES;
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
	// NSTextView enables these by the types it reads itself: plain text only, without rich text
	if (item.action == @selector(paste:) || item.action == @selector(pasteAsPlainText:) || item.action == @selector(pasteAsRichText:))
		return self.isEditable && self.host && canPaste(NSPasteboard.generalPasteboard);
	return [super validateMenuItem:item];
}

@end
