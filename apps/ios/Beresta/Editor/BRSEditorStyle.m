#import "Editor/BRSEditorStyle.h"

NSAttributedStringKey const BRSTaskAttribute				 = @"BRSTask";
NSAttributedStringKey const BRSCodeBlockAttribute			 = @"BRSCodeBlock";
NSAttributedStringKey const BRSQuoteAttribute				 = @"BRSQuote";
NSAttributedStringKey const BRSRuleAttribute				 = @"BRSRule";
NSAttributedStringKey const BRSTableAttribute				 = @"BRSTable";
NSAttributedStringKey const BRSURLAttribute					 = @"BRSURL";
NSAttributedStringKey const BRSConcealAttribute				 = @"BRSConceal";
NSAttributedStringKey const BRSTablePipeAttribute			 = @"BRSTablePipe";
NSNotificationName const BRSEditorStyleDidChangeNotification = @"BRSEditorStyleDidChange";

static NSString *const fontSizeKey	= @"BRSEditorFontSize";
static NSString *const formattedKey = @"BRSFormattedView";
// the body text of iOS at the default content size category (the Mac's is 15)
static const CGFloat defaultSize = 17;
static const CGFloat sizes[]	 = {10, 11, 12, 13, 14, 15, 16, 17, 18, 20, 22, 24, 28, 32, 36};
static const size_t nsizes		 = sizeof sizes / sizeof sizes[0];


/* ==== fonts ==== */

static UIFont *withTraits(UIFont *f, UIFontDescriptorSymbolicTraits add) {
	UIFontDescriptor *d = [f.fontDescriptor fontDescriptorWithSymbolicTraits:f.fontDescriptor.symbolicTraits | add];
	return d ? [UIFont fontWithDescriptor:d size:f.pointSize] : f;
}

// monospaced, keeping the weight and slant the text had
static UIFont *monospaced(UIFont *f, CGFloat size) {
	const UIFontDescriptorSymbolicTraits t = f.fontDescriptor.symbolicTraits;
	UIFont *m = [UIFont monospacedSystemFontOfSize:size weight:(t & UIFontDescriptorTraitBold) ? UIFontWeightBold : UIFontWeightRegular];
	return (t & UIFontDescriptorTraitItalic) ? withTraits(m, UIFontDescriptorTraitItalic) : m;
}

// the URL a span's text is, if it is one a tap may open
static NSURL *linkURL(NSString *s) {
	NSURL *u		 = [NSURL URLWithString:[s stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet]];
	NSString *scheme = u.scheme.lowercaseString;
	if ([scheme isEqualToString:@"http"] || [scheme isEqualToString:@"https"] || [scheme isEqualToString:@"mailto"])
		return u;
	return nil;
}


@implementation BRSEditorStyle {
	NSParagraphStyle *_body, *_heading, *_quote, *_code;
	UIColor *_tint;
}

+ (CGFloat)defaultFontSize {
	return defaultSize;
}

+ (CGFloat)fontSize {
	const double v = [NSUserDefaults.standardUserDefaults doubleForKey:fontSizeKey];
	return v >= sizes[0] && v <= sizes[nsizes - 1] ? (CGFloat)v : defaultSize;
}

+ (void)stepFontSize:(NSInteger)step {
	const CGFloat now = [self fontSize];
	CGFloat to		  = defaultSize;
	if (step > 0) {
		to = sizes[nsizes - 1];
		for (size_t i = 0; i < nsizes; i++)
			if (sizes[i] > now) {
				to = sizes[i];
				break;
			}
	} else if (step < 0) {
		to = sizes[0];
		for (size_t i = nsizes; i-- > 0;)
			if (sizes[i] < now) {
				to = sizes[i];
				break;
			}
	}
	if (to == defaultSize)
		[NSUserDefaults.standardUserDefaults removeObjectForKey:fontSizeKey];
	else
		[NSUserDefaults.standardUserDefaults setDouble:to forKey:fontSizeKey];
	if (to != now)
		[NSNotificationCenter.defaultCenter postNotificationName:BRSEditorStyleDidChangeNotification object:nil];
}

+ (BOOL)formatted {
	return [NSUserDefaults.standardUserDefaults boolForKey:formattedKey];
}

+ (void)setFormatted:(BOOL)formatted {
	if (formatted == [self formatted])
		return;
	if (formatted)
		[NSUserDefaults.standardUserDefaults setBool:YES forKey:formattedKey];
	else
		[NSUserDefaults.standardUserDefaults removeObjectForKey:formattedKey];
	[NSNotificationCenter.defaultCenter postNotificationName:BRSEditorStyleDidChangeNotification object:nil];
}

- (instancetype)initWithFontSize:(CGFloat)base traits:(UITraitCollection *)traits tint:(UIColor *)tint formatted:(BOOL)formatted {
	if (!(self = [super init]))
		return nil;
	_formatted = formatted;
	// Dynamic Type scales the user's size as it scales body text
	UIFontMetrics *metrics = [UIFontMetrics metricsForTextStyle:UIFontTextStyleBody];
	const CGFloat size	   = round(traits ? [metrics scaledValueForValue:base compatibleWithTraitCollection:traits] : base);
	_fontSize			   = size;
	_tint				   = tint ?: UIColor.systemBlueColor;

	NSMutableParagraphStyle *p = [[NSMutableParagraphStyle alloc] init];
	p.lineHeightMultiple	   = 1.2;
	p.paragraphSpacing		   = round(size * 0.15);
	_body					   = [p copy];

	p.paragraphSpacingBefore = round(size * 0.6);
	p.paragraphSpacing		 = round(size * 0.25);
	_heading				 = [p copy];

	p					  = [_body mutableCopy];
	p.firstLineHeadIndent = 18;
	p.headIndent		  = 18;
	_quote				  = [p copy];

	p					  = [_body mutableCopy];
	p.lineHeightMultiple  = 1.1;
	p.firstLineHeadIndent = 12;
	p.headIndent		  = 12;
	p.tailIndent		  = -12;
	_code				  = [p copy];

	_bodyAttributes = @{
		NSFontAttributeName : [UIFont systemFontOfSize:size],
		NSForegroundColorAttributeName : UIColor.labelColor,
		NSParagraphStyleAttributeName : _body,
	};
	return self;
}


/* ==== spans to attributes ==== */

// a table is aligned in character cells (the core counts wide characters as two): a glyph of
// another font (emoji, CJK) gets the kerning that makes it a whole number of the font's cells
static void snapToCells(NSMutableAttributedString *s, NSRange table) {
	NSString *str				   = s.string;
	NSMutableDictionary *cellWidth = [NSMutableDictionary dictionary];
	for (NSUInteger i = table.location; i < NSMaxRange(table);) {
		const NSRange c = [str rangeOfComposedCharacterSequenceAtIndex:i];
		i				= NSMaxRange(c);
		if (c.length == 1 && [str characterAtIndex:c.location] < 0x80)
			continue;
		UIFont *f = [s attribute:NSFontAttributeName atIndex:c.location effectiveRange:NULL];
		if (!f)
			continue;
		NSNumber *cell = cellWidth[f];
		if (!cell)
			cellWidth[f] = cell = @([@"0" sizeWithAttributes:@{NSFontAttributeName : f}].width);
		const CGFloat w		= cell.doubleValue;
		const CGFloat glyph = [[str substringWithRange:c] sizeWithAttributes:@{NSFontAttributeName : f}].width;
		if (w <= 0 || glyph <= 0)
			continue;
		const CGFloat want = MAX(1.0, round(glyph / w)) * w;
		if (fabs(want - glyph) > 0.25)
			[s addAttribute:NSKernAttributeName value:@(want - glyph) range:c];
	}
}

// changes the font of every run in r
static void mapFont(NSMutableAttributedString *s, NSRange r, CGFloat size, UIFont * (^f)(UIFont *)) {
	[s enumerateAttribute:NSFontAttributeName
				  inRange:r
				  options:0
			   usingBlock:^(UIFont *font, NSRange run, BOOL *stop) {
				 [s addAttribute:NSFontAttributeName value:f(font ?: [UIFont systemFontOfSize:size]) range:run];
			   }];
}

- (NSAttributedString *)styledString:(NSString *)text
							   spans:(const struct brs_span_t *)spans
							   count:(size_t)n
						   concealed:(const struct brs_concealed_t *)hidden
							   count:(size_t)nh {
	NSMutableAttributedString *s   = [[NSMutableAttributedString alloc] initWithString:text attributes:_bodyAttributes];
	const NSUInteger len		   = text.length;
	const CGFloat size			   = _fontSize;
	static const CGFloat heading[] = {1.6, 1.35, 1.18, 1.05, 1.0, 1.0};
	NSRange table				   = NSMakeRange(NSNotFound, 0); // the table the spans are in
	for (size_t i = 0; i < n; i++) {
		const NSUInteger a = MIN(spans[i].start, len), b = MIN(spans[i].end, len);
		if (a >= b)
			continue;
		const NSRange r = NSMakeRange(a, b - a);
		if (spans[i].style == BRS_STYLE_TABLE)
			table = r;
		// the formatted view: what markers it does not hide look like text, the pipes of a table
		// and the characters of a rule give way to lines
		if (_formatted && (spans[i].style == BRS_STYLE_MARKER || spans[i].style == BRS_STYLE_TABLE_DELIM)) {
			if (table.location != NSNotFound && NSLocationInRange(a, table))
				for (NSUInteger k = a; k < b; k++)
					if ([text characterAtIndex:k] == '|') {
						[s addAttribute:NSForegroundColorAttributeName value:UIColor.clearColor range:NSMakeRange(k, 1)];
						[s addAttribute:BRSTablePipeAttribute value:@YES range:NSMakeRange(k, 1)];
					}
			continue;
		}
		switch (spans[i].style) {
		case BRS_STYLE_HEADING: {
			const unsigned level = MAX(1u, MIN(spans[i].level, 6u));
			[s addAttribute:NSFontAttributeName
					  value:[UIFont systemFontOfSize:round(size * heading[level - 1]) weight:UIFontWeightBold]
					  range:r];
			[s addAttribute:NSParagraphStyleAttributeName value:_heading range:r];
			break;
		}
		case BRS_STYLE_MARKER:
		case BRS_STYLE_TABLE_DELIM:
			[s addAttribute:NSForegroundColorAttributeName value:UIColor.tertiaryLabelColor range:r];
			break;
		case BRS_STYLE_EMPHASIS:
			mapFont(s, r, size, ^(UIFont *f) {
			  return withTraits(f, UIFontDescriptorTraitItalic);
			});
			break;
		case BRS_STYLE_STRONG:
			mapFont(s, r, size, ^(UIFont *f) {
			  return withTraits(f, UIFontDescriptorTraitBold);
			});
			break;
		case BRS_STYLE_STRIKE:
			[s addAttribute:NSStrikethroughStyleAttributeName value:@(NSUnderlineStyleSingle) range:r];
			break;
		case BRS_STYLE_CODE:
			mapFont(s, r, size, ^(UIFont *f) {
			  return monospaced(f, round(f.pointSize * 0.9));
			});
			// iOS has no quinary fill: inline code takes the tertiary, a code block the quaternary
			[s addAttribute:NSBackgroundColorAttributeName value:UIColor.tertiarySystemFillColor range:r];
			break;
		case BRS_STYLE_CODE_BLOCK:
			mapFont(s, r, size, ^(UIFont *f) {
			  return monospaced(f, round(size * 0.9));
			});
			[s addAttribute:NSParagraphStyleAttributeName value:_code range:r];
			[s addAttribute:BRSCodeBlockAttribute value:@YES range:r];
			break;
		case BRS_STYLE_LINK:
		case BRS_STYLE_URL: {
			[s addAttribute:NSForegroundColorAttributeName value:UIColor.linkColor range:r];
			NSURL *u = linkURL([text substringWithRange:r]);
			// the text of [text](url) opens its url, which follows it after "]("
			for (size_t j = i + 1; !u && spans[i].style == BRS_STYLE_LINK && j < n && spans[j].start <= b + 3; j++)
				if (spans[j].style == BRS_STYLE_URL && spans[j].start >= b && spans[j].end <= len)
					u = linkURL([text substringWithRange:NSMakeRange(spans[j].start, spans[j].end - spans[j].start)]);
			if (u)
				[s addAttribute:BRSURLAttribute value:u range:r];
			break;
		}
		case BRS_STYLE_IMAGE:
		case BRS_STYLE_TABLE_CELL:
			// the attachment presenter draws images; cells only line up (TABLE)
			break;
		case BRS_STYLE_QUOTE:
			[s addAttribute:NSForegroundColorAttributeName value:UIColor.secondaryLabelColor range:r];
			[s addAttribute:NSParagraphStyleAttributeName value:_quote range:r];
			[s addAttribute:BRSQuoteAttribute value:@YES range:r];
			break;
		case BRS_STYLE_LIST_MARKER:
		case BRS_STYLE_HTML:
			[s addAttribute:NSForegroundColorAttributeName value:UIColor.secondaryLabelColor range:r];
			break;
		case BRS_STYLE_TASK:
			[s addAttribute:BRSTaskAttribute value:@(spans[i].level != 0) range:r];
			break;
		case BRS_STYLE_TASK_DONE:
			[s addAttribute:NSStrikethroughStyleAttributeName value:@(NSUnderlineStyleSingle) range:r];
			[s addAttribute:NSForegroundColorAttributeName value:UIColor.secondaryLabelColor range:r];
			break;
		case BRS_STYLE_TABLE:
			mapFont(s, r, size, ^(UIFont *f) {
			  return monospaced(f, round(size * 0.9));
			});
			[s addAttribute:BRSTableAttribute value:@YES range:r];
			break;
		case BRS_STYLE_TABLE_HEADER:
			mapFont(s, r, size, ^(UIFont *f) {
			  return withTraits(monospaced(f, f.pointSize), UIFontDescriptorTraitBold);
			});
			break;
		case BRS_STYLE_RULE:
			[s addAttribute:NSForegroundColorAttributeName value:_formatted ? UIColor.clearColor : UIColor.tertiaryLabelColor range:r];
			[s addAttribute:BRSRuleAttribute value:@YES range:r];
			break;
		case BRS_STYLE_TAG:
			[s addAttribute:NSForegroundColorAttributeName value:_tint range:r];
			break;
		}
	}
	// the brackets of a checkbox stay in the text but the layout manager draws a circle over them
	[s enumerateAttribute:BRSTaskAttribute
				  inRange:NSMakeRange(0, len)
				  options:0
			   usingBlock:^(id v, NSRange r, BOOL *stop) {
				 if (v)
					 [s addAttribute:NSForegroundColorAttributeName value:UIColor.clearColor range:r];
			   }];
	[s enumerateAttribute:BRSTableAttribute
				  inRange:NSMakeRange(0, len)
				  options:0
			   usingBlock:^(id v, NSRange r, BOOL *stop) {
				 if (v)
					 snapToCells(s, r);
			   }];
	// outer ranges first: an inner one says what its characters are
	for (size_t i = 0; _formatted && i < nh; i++) {
		const NSUInteger a = MIN(hidden[i].start, len), b = MIN(hidden[i].end, len);
		if (a < b)
			[s addAttribute:BRSConcealAttribute value:@(hidden[i].kind) range:NSMakeRange(a, b - a)];
	}
	return s;
}


/* ==== applying ==== */

static NSSet<NSAttributedStringKey> *ownedKeys(void) {
	static NSSet *keys;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  keys = [NSSet setWithObjects:NSFontAttributeName, NSForegroundColorAttributeName, NSBackgroundColorAttributeName,
			  NSParagraphStyleAttributeName, NSStrikethroughStyleAttributeName, BRSTaskAttribute, BRSCodeBlockAttribute, BRSQuoteAttribute,
			  BRSRuleAttribute, BRSURLAttribute, BRSTableAttribute, NSKernAttributeName, BRSConcealAttribute, BRSTablePipeAttribute, nil];
	});
	return keys;
}

static BOOL sameOwned(NSDictionary *have, NSDictionary *want) {
	for (NSAttributedStringKey k in ownedKeys()) {
		id a = have[k], b = want[k];
		if (a != b && ![a isEqual:b])
			return NO;
	}
	return YES;
}

+ (void)applyStyled:(NSAttributedString *)styled toStorage:(NSTextStorage *)storage {
	const NSUInteger len = MIN(styled.length, storage.length);
	if (!len)
		return;
	NSSet *owned = ownedKeys();
	[storage beginEditing];
	[styled enumerateAttributesInRange:NSMakeRange(0, len)
							   options:0
							usingBlock:^(NSDictionary *want, NSRange run, BOOL *stop) {
							  NSUInteger i = run.location;
							  while (i < NSMaxRange(run)) {
								  NSRange part;
								  NSDictionary *have = [storage attributesAtIndex:i
															longestEffectiveRange:&part
																		  inRange:NSMakeRange(i, NSMaxRange(run) - i)];
								  if (!sameOwned(have, want)) {
									  NSMutableDictionary *d = [want mutableCopy];
									  [have enumerateKeysAndObjectsUsingBlock:^(NSAttributedStringKey k, id v, BOOL *stop2) {
										if (![owned containsObject:k])
											d[k] = v;
									  }];
									  [storage setAttributes:d range:part];
								  }
								  i = NSMaxRange(part);
							  }
							}];
	[storage endEditing];
}

@end
