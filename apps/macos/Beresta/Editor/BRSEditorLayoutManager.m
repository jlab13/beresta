#import "Editor/BRSEditorLayoutManager.h"

#import "Editor/BRSEditorStyle.h"

@implementation BRSEditorLayoutManager

// the union of the line fragments of a range of characters, in container coordinates
- (NSRect)linesRectForCharacterRange:(NSRange)chars {
	NSRange glyphs	 = [self glyphRangeForCharacterRange:chars actualCharacterRange:NULL];
	__block NSRect u = NSZeroRect;
	if (!glyphs.length)
		return u;
	[self enumerateLineFragmentsForGlyphRange:glyphs
								   usingBlock:^(NSRect rect, NSRect used, NSTextContainer *tc, NSRange range, BOOL *stop) {
									 u = NSIsEmptyRect(u) ? rect : NSUnionRect(u, rect);
								   }];
	return u;
}

- (NSRect)checkboxRectForCharacterRange:(NSRange)range origin:(NSPoint)origin {
	NSTextContainer *tc = self.textContainers.firstObject;
	if (!tc || !range.length)
		return NSZeroRect;
	NSRange glyphs = [self glyphRangeForCharacterRange:range actualCharacterRange:NULL];
	if (!glyphs.length)
		return NSZeroRect;
	NSRect box = [self boundingRectForGlyphRange:glyphs inTextContainer:tc];
	// a circle a bit taller than the letters, centred on the brackets and on the middle of the
	// letters (the line fragment is taller: line height)
	NSFont *font	 = [self.textStorage attribute:NSFontAttributeName atIndex:range.location effectiveRange:NULL];
	const CGFloat d	 = round((font ? font.pointSize : 15) * 1.1);
	NSRect frag		 = [self lineFragmentRectForGlyphAtIndex:glyphs.location effectiveRange:NULL];
	CGFloat baseline = NSMinY(frag) + [self locationForGlyphAtIndex:glyphs.location].y;
	CGFloat middle	 = font ? baseline - (font.ascender + font.descender) / 2 : NSMidY(box);
	NSRect r		 = NSMakeRect(round(NSMidX(box) - d / 2), round(middle - d / 2), d, d);
	return NSOffsetRect(r, origin.x, origin.y);
}

static void drawCheckbox(NSRect r, BOOL checked) {
	NSRect c = NSInsetRect(r, 1, 1);
	if (checked) {
		[NSColor.controlAccentColor setFill];
		[[NSBezierPath bezierPathWithOvalInRect:c] fill];
		NSBezierPath *tick = [NSBezierPath bezierPath];
		const CGFloat w	   = NSWidth(c);
		[tick moveToPoint:NSMakePoint(NSMinX(c) + w * 0.27, NSMinY(c) + w * 0.52)];
		[tick lineToPoint:NSMakePoint(NSMinX(c) + w * 0.44, NSMinY(c) + w * 0.69)];
		[tick lineToPoint:NSMakePoint(NSMinX(c) + w * 0.74, NSMinY(c) + w * 0.33)];
		tick.lineWidth	   = MAX(1.5, w * 0.11);
		tick.lineCapStyle  = NSLineCapStyleRound;
		tick.lineJoinStyle = NSLineJoinStyleRound;
		[NSColor.whiteColor setStroke];
		[tick stroke];
	} else {
		NSBezierPath *ring = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(c, 0.75, 0.75)];
		ring.lineWidth	   = 1.5;
		[NSColor.tertiaryLabelColor setStroke];
		[ring stroke];
	}
}

- (void)drawBackgroundForGlyphRange:(NSRange)glyphsToShow atPoint:(NSPoint)origin {
	[super drawBackgroundForGlyphRange:glyphsToShow atPoint:origin];
	NSTextStorage *ts	= self.textStorage;
	NSTextContainer *tc = self.textContainers.firstObject;
	if (!ts.length || !tc)
		return;
	const NSRange chars = [self characterRangeForGlyphRange:glyphsToShow actualGlyphRange:NULL];
	const NSRange all	= NSMakeRange(0, ts.length);
	const CGFloat left = tc.lineFragmentPadding, width = tc.size.width - 2 * tc.lineFragmentPadding;

	// blocks are drawn whole, whatever part of them is being redrawn, so they look the same
	[ts enumerateAttribute:BRSCodeBlockAttribute
				   inRange:chars
				   options:NSAttributedStringEnumerationLongestEffectiveRangeNotRequired
				usingBlock:^(id v, NSRange r, BOOL *stop) {
				  if (!v)
					  return;
				  NSRange whole;
				  [ts attribute:BRSCodeBlockAttribute atIndex:r.location longestEffectiveRange:&whole inRange:all];
				  NSRect lines = [self linesRectForCharacterRange:whole];
				  NSRect box   = NSMakeRect(origin.x + left, origin.y + NSMinY(lines), width, NSHeight(lines));
				  [NSColor.quinarySystemFillColor setFill];
				  [[NSBezierPath bezierPathWithRoundedRect:box xRadius:6 yRadius:6] fill];
				}];
	[ts enumerateAttribute:BRSQuoteAttribute
				   inRange:chars
				   options:NSAttributedStringEnumerationLongestEffectiveRangeNotRequired
				usingBlock:^(id v, NSRange r, BOOL *stop) {
				  if (!v)
					  return;
				  NSRange whole;
				  [ts attribute:BRSQuoteAttribute atIndex:r.location longestEffectiveRange:&whole inRange:all];
				  NSRect lines = [self linesRectForCharacterRange:whole];
				  NSRect bar   = NSMakeRect(origin.x + left + 4, origin.y + NSMinY(lines) + 2, 3, NSHeight(lines) - 4);
				  [NSColor.tertiaryLabelColor setFill];
				  [[NSBezierPath bezierPathWithRoundedRect:bar xRadius:1.5 yRadius:1.5] fill];
				}];
	[ts enumerateAttribute:BRSRuleAttribute
				   inRange:chars
				   options:NSAttributedStringEnumerationLongestEffectiveRangeNotRequired
				usingBlock:^(id v, NSRange r, BOOL *stop) {
				  if (!v)
					  return;
				  NSRect lines = [self linesRectForCharacterRange:r];
				  NSRect line  = NSMakeRect(origin.x + left, origin.y + round(NSMidY(lines)), width, 1);
				  [NSColor.separatorColor setFill];
				  NSRectFill(line);
				}];
	[ts enumerateAttribute:BRSTaskAttribute
				   inRange:chars
				   options:0
				usingBlock:^(NSNumber *v, NSRange r, BOOL *stop) {
				  if (v)
					  drawCheckbox([self checkboxRectForCharacterRange:r origin:origin], v.boolValue);
				}];
}

@end
