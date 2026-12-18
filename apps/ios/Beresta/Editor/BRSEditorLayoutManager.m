#import "Editor/BRSEditorLayoutManager.h"

#import "Editor/BRSEditorStyle.h"

@implementation BRSEditorLayoutManager

- (CGRect)linesRectForCharacterRange:(NSRange)chars {
	NSRange glyphs	 = [self glyphRangeForCharacterRange:chars actualCharacterRange:NULL];
	__block CGRect u = CGRectZero;
	if (!glyphs.length)
		return u;
	[self enumerateLineFragmentsForGlyphRange:glyphs
								   usingBlock:^(CGRect rect, CGRect used, NSTextContainer *tc, NSRange range, BOOL *stop) {
									 u = CGRectIsEmpty(u) ? rect : CGRectUnion(u, rect);
								   }];
	return u;
}

- (CGRect)checkboxRectForCharacterRange:(NSRange)range origin:(CGPoint)origin {
	NSTextContainer *tc = self.textContainers.firstObject;
	if (!tc || !range.length || NSMaxRange(range) > self.textStorage.length)
		return CGRectZero;
	NSRange glyphs = [self glyphRangeForCharacterRange:range actualCharacterRange:NULL];
	if (!glyphs.length)
		return CGRectZero;
	CGRect box = [self boundingRectForGlyphRange:glyphs inTextContainer:tc];
	// a circle a bit taller than the letters, centred on the brackets and on the middle of the
	// letters (the line fragment is taller: line height)
	UIFont *font	 = [self.textStorage attribute:NSFontAttributeName atIndex:range.location effectiveRange:NULL];
	const CGFloat d	 = round((font ? font.pointSize : 17) * 1.1);
	CGRect frag		 = [self lineFragmentRectForGlyphAtIndex:glyphs.location effectiveRange:NULL];
	CGFloat baseline = CGRectGetMinY(frag) + [self locationForGlyphAtIndex:glyphs.location].y;
	CGFloat middle	 = font ? baseline - (font.ascender + font.descender) / 2 : CGRectGetMidY(box);
	CGRect r		 = CGRectMake(round(CGRectGetMidX(box) - d / 2), round(middle - d / 2), d, d);
	return CGRectOffset(r, origin.x, origin.y);
}

static void drawCheckbox(CGRect r, BOOL checked, UIColor *accent) {
	CGRect c = CGRectInset(r, 1, 1);
	if (checked) {
		[accent setFill];
		[[UIBezierPath bezierPathWithOvalInRect:c] fill];
		UIBezierPath *tick = [UIBezierPath bezierPath];
		const CGFloat w	   = CGRectGetWidth(c);
		[tick moveToPoint:CGPointMake(CGRectGetMinX(c) + w * 0.27, CGRectGetMinY(c) + w * 0.52)];
		[tick addLineToPoint:CGPointMake(CGRectGetMinX(c) + w * 0.44, CGRectGetMinY(c) + w * 0.69)];
		[tick addLineToPoint:CGPointMake(CGRectGetMinX(c) + w * 0.74, CGRectGetMinY(c) + w * 0.33)];
		tick.lineWidth	   = MAX(1.5, w * 0.11);
		tick.lineCapStyle  = kCGLineCapRound;
		tick.lineJoinStyle = kCGLineJoinRound;
		[UIColor.whiteColor setStroke];
		[tick stroke];
	} else {
		UIBezierPath *ring = [UIBezierPath bezierPathWithOvalInRect:CGRectInset(c, 0.75, 0.75)];
		ring.lineWidth	   = 1.5;
		[UIColor.tertiaryLabelColor setStroke];
		[ring stroke];
	}
}

- (void)drawBackgroundForGlyphRange:(NSRange)glyphsToShow atPoint:(CGPoint)origin {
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
				  CGRect lines = [self linesRectForCharacterRange:whole];
				  CGRect box   = CGRectMake(origin.x + left, origin.y + CGRectGetMinY(lines), width, CGRectGetHeight(lines));
				  [UIColor.quaternarySystemFillColor setFill];
				  [[UIBezierPath bezierPathWithRoundedRect:box cornerRadius:6] fill];
				}];
	[ts enumerateAttribute:BRSQuoteAttribute
				   inRange:chars
				   options:NSAttributedStringEnumerationLongestEffectiveRangeNotRequired
				usingBlock:^(id v, NSRange r, BOOL *stop) {
				  if (!v)
					  return;
				  NSRange whole;
				  [ts attribute:BRSQuoteAttribute atIndex:r.location longestEffectiveRange:&whole inRange:all];
				  CGRect lines = [self linesRectForCharacterRange:whole];
				  CGRect bar   = CGRectMake(origin.x + left + 4, origin.y + CGRectGetMinY(lines) + 2, 3, CGRectGetHeight(lines) - 4);
				  [UIColor.tertiaryLabelColor setFill];
				  [[UIBezierPath bezierPathWithRoundedRect:bar cornerRadius:1.5] fill];
				}];
	[ts enumerateAttribute:BRSRuleAttribute
				   inRange:chars
				   options:NSAttributedStringEnumerationLongestEffectiveRangeNotRequired
				usingBlock:^(id v, NSRange r, BOOL *stop) {
				  if (!v)
					  return;
				  CGRect lines = [self linesRectForCharacterRange:r];
				  [UIColor.separatorColor setFill];
				  UIRectFill(CGRectMake(origin.x + left, origin.y + round(CGRectGetMidY(lines)), width, 1));
				}];
	// the accent of the text view the text is drawn in (the tint), or the system's
	UIColor *accent = self.accentColor ?: UIColor.systemBlueColor;
	[ts enumerateAttribute:BRSTaskAttribute
				   inRange:chars
				   options:0
				usingBlock:^(NSNumber *v, NSRange r, BOOL *stop) {
				  if (v)
					  drawCheckbox([self checkboxRectForCharacterRange:r origin:origin], v.boolValue, accent);
				}];
}

@end
