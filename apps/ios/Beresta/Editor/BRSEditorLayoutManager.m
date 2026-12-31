#import "Editor/BRSEditorLayoutManager.h"

#import <CoreText/CoreText.h>

#import "Editor/BRSEditorStyle.h"


/* ==== the formatted view's glyphs (as on the Mac) ==== */

BOOL BRSEditorConcealGlyphs(NSTextStorage *storage, const NSUInteger *chars, NSUInteger n, UIFont *font, CGGlyph *glyphs,
		NSGlyphProperty *props) {
	const NSUInteger len = storage.length;
	BOOL changed		 = NO;
	NSRange run			 = NSMakeRange(0, 0); // the attribute run of the last character asked about
	NSNumber *kind		 = nil;
	for (NSUInteger i = 0; i < n; i++) {
		const NSUInteger c = chars[i];
		if (c >= len)
			continue;
		if (!NSLocationInRange(c, run))
			// not longestEffectiveRange: it walks the whole text when nothing is hidden, at every chunk of glyphs
			kind = [storage attribute:BRSConcealAttribute atIndex:c effectiveRange:&run];
		if (!kind)
			continue;
		switch (kind.intValue) {
		case BRS_CONCEAL_HIDE:
		case BRS_CONCEAL_LINE: {
			// a control character of no width (BRSEditorHiddenAction), not a null glyph: the typesetter
			// skips those, and hidden text at a line's start would lie in the line before it, where a
			// tap at the left of that line or the Up arrow would land in it. A hidden line break is
			// null: the lines around it are one
			const unichar ch = [storage.string characterAtIndex:c];
			props[i]		 = ch == '\n' || ch == '\r' ? NSGlyphPropertyNull : NSGlyphPropertyControlCharacter;
			changed			 = YES;
			break;
		}
		case BRS_CONCEAL_BULLET:
		case BRS_CONCEAL_DASH: {
			// the marker itself (its first glyph); the white space after it stays
			if (c != run.location || (i && chars[i - 1] == c))
				break;
			// the run may be cut by another attribute inside the marker
			if (c && [[storage attribute:BRSConcealAttribute atIndex:c - 1 effectiveRange:NULL] isEqual:kind])
				break;
			const UniChar u = kind.intValue == BRS_CONCEAL_BULLET ? 0x2022 : 0x2013;
			CGGlyph g		= 0;
			if (CTFontGetGlyphsForCharacters((__bridge CTFontRef)font, &u, &g, 1) && g) {
				glyphs[i] = g;
				changed	  = YES;
			}
			break;
		}
		}
	}
	return changed;
}

BOOL BRSEditorHiddenAction(NSTextStorage *storage, NSUInteger c) {
	if (c >= storage.length)
		return NO;
	const int kind = [[storage attribute:BRSConcealAttribute atIndex:c effectiveRange:NULL] intValue];
	return kind == BRS_CONCEAL_HIDE || kind == BRS_CONCEAL_LINE;
}

BOOL BRSEditorCollapsesLine(NSLayoutManager *lm, NSRange glyphs) {
	NSTextStorage *ts = lm.textStorage;
	BOOL whole		  = NO;
	for (NSUInteger g = glyphs.location; g < NSMaxRange(glyphs); g++) {
		const NSUInteger c = [lm characterIndexForGlyphAtIndex:g];
		if (c >= ts.length)
			return NO;
		NSNumber *kind = [ts attribute:BRSConcealAttribute atIndex:c effectiveRange:NULL];
		whole |= kind.intValue == BRS_CONCEAL_LINE;
		if (kind.intValue == BRS_CONCEAL_HIDE || kind.intValue == BRS_CONCEAL_LINE)
			continue;
		// the line break the hidden line leaves (that of the line before it is hidden)
		const unichar ch = [ts.string characterAtIndex:c];
		if (g + 1 == NSMaxRange(glyphs) && (ch == '\n' || ch == '\r'))
			continue;
		return NO;
	}
	return whole;
}


@implementation BRSEditorLayoutManager

- (CGRect)linesRectForCharacterRange:(NSRange)chars {
	// hidden text at the ends of a block (a code block's fences) is not a line of its own
	NSTextStorage *ts = self.textStorage;
	while (chars.length && [ts attribute:BRSConcealAttribute atIndex:chars.location effectiveRange:NULL]) {
		chars.location++;
		chars.length--;
	}
	while (chars.length && [ts attribute:BRSConcealAttribute atIndex:NSMaxRange(chars) - 1 effectiveRange:NULL])
		chars.length--;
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
	[ts enumerateAttribute:BRSTableAttribute
				   inRange:chars
				   options:NSAttributedStringEnumerationLongestEffectiveRangeNotRequired
				usingBlock:^(id v, NSRange r, BOOL *stop) {
				  if (!v)
					  return;
				  NSRange whole;
				  [ts attribute:BRSTableAttribute atIndex:r.location longestEffectiveRange:&whole inRange:all];
				  [self drawGridOfTable:whole origin:origin];
				}];
}

// the formatted view's table: a line through every pipe of a row, a line between rows and a
// frame around (the pipes are clear, the delimiter row takes no room)
- (void)drawGridOfTable:(NSRange)table origin:(CGPoint)origin {
	NSTextStorage *ts = self.textStorage;
	NSString *text	  = ts.string;
	__block BOOL any  = NO;
	[ts enumerateAttribute:BRSTablePipeAttribute
				   inRange:table
				   options:NSAttributedStringEnumerationLongestEffectiveRangeNotRequired
				usingBlock:^(id v, NSRange r, BOOL *stop) {
				  any |= v != nil;
				  *stop = any;
				}];
	if (!any)
		return;
	NSMutableArray<NSValue *> *rows = [NSMutableArray array]; // the rows' line fragments
	__block CGFloat left = CGFLOAT_MAX, right = -CGFLOAT_MAX;
	const NSRange glyphs = [self glyphRangeForCharacterRange:table actualCharacterRange:NULL];
	UIBezierPath *grid	 = [UIBezierPath bezierPath];
	const CGFloat px	 = 1 / UIScreen.mainScreen.scale;
	[self enumerateLineFragmentsForGlyphRange:glyphs
								   usingBlock:^(CGRect rect, CGRect used, NSTextContainer *tc, NSRange range, BOOL *stop) {
									 if (CGRectGetHeight(rect) <= 0)
										 return;
									 [rows addObject:[NSValue valueWithCGRect:rect]];
									 const NSRange chars = [self characterRangeForGlyphRange:range actualGlyphRange:NULL];
									 for (NSUInteger c = chars.location; c < NSMaxRange(chars) && c < text.length; c++) {
										 // the hidden delimiter row's pipes take no room at the end of the header row
										 if (![ts attribute:BRSTablePipeAttribute atIndex:c effectiveRange:NULL] ||
												 [ts attribute:BRSConcealAttribute atIndex:c effectiveRange:NULL])
											 continue;
										 const CGRect g =
												 [self boundingRectForGlyphRange:[self glyphRangeForCharacterRange:NSMakeRange(c, 1)
																							  actualCharacterRange:NULL]
																 inTextContainer:tc];
										 const CGFloat x = round(origin.x + CGRectGetMidX(g)) + px / 2;
										 left			 = MIN(left, x);
										 right			 = MAX(right, x);
										 [grid moveToPoint:CGPointMake(x, origin.y + CGRectGetMinY(rect))];
										 [grid addLineToPoint:CGPointMake(x, origin.y + CGRectGetMaxY(rect))];
									 }
								   }];
	if (!rows.count || left >= right)
		return;
	for (NSUInteger i = 0; i <= rows.count; i++) {
		const CGFloat y =
				round(origin.y + (i < rows.count ? CGRectGetMinY(rows[i].CGRectValue) : CGRectGetMaxY(rows.lastObject.CGRectValue))) +
				px / 2;
		[grid moveToPoint:CGPointMake(left, y)];
		[grid addLineToPoint:CGPointMake(right, y)];
	}
	grid.lineWidth = px;
	[UIColor.separatorColor setStroke];
	[grid stroke];
}

@end
