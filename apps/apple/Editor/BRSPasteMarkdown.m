#import "Editor/BRSPasteMarkdown.h"

#include <beresta/beresta.h>

#if TARGET_OS_OSX
@compatibility_alias BRSFont NSFont;
static const NSFontDescriptorSymbolicTraits boldTrait = NSFontDescriptorTraitBold, italicTrait = NSFontDescriptorTraitItalic,
											monoTrait = NSFontDescriptorTraitMonoSpace;
static BOOL fixedPitch(NSFont *f) { return f.isFixedPitch; }
#else
@compatibility_alias BRSFont UIFont;
static const UIFontDescriptorSymbolicTraits boldTrait = UIFontDescriptorTraitBold, italicTrait = UIFontDescriptorTraitItalic,
											monoTrait = UIFontDescriptorTraitMonoSpace;
static BOOL fixedPitch(UIFont *f) { return NO; }
#endif

// the types of rich text a pasteboard may hold, in the order they are taken
static NSString *const htmlType = @"public.html", *const rtfdType = @"com.apple.flat-rtfd", *const rtfType = @"public.rtf";

typedef NS_OPTIONS(unsigned, BRSRunStyle) {
	BRSRunBold	 = 1 << 0,
	BRSRunItalic = 1 << 1,
	BRSRunStrike = 1 << 2,
	BRSRunCode	 = 1 << 3,
};


/* ==== runs ==== */

static BOOL isSpace(unichar c) { return [NSCharacterSet.whitespaceAndNewlineCharacterSet characterIsMember:c] || c == 0x00A0; }

static BRSRunStyle styleOf(NSDictionary<NSAttributedStringKey, id> *attrs) {
	BRSRunStyle s = 0;
	BRSFont *font = attrs[NSFontAttributeName];
	if (font) {
		const uint32_t t = font.fontDescriptor.symbolicTraits;
		if (t & boldTrait)
			s |= BRSRunBold;
		if (t & italicTrait)
			s |= BRSRunItalic;
		if (fixedPitch(font) || (t & monoTrait))
			s |= BRSRunCode;
	}
	if ([attrs[NSObliquenessAttributeName] doubleValue] > 0)
		s |= BRSRunItalic;
	if ([attrs[NSStrikethroughStyleAttributeName] integerValue] != 0)
		s |= BRSRunStrike;
	return s;
}

static NSString *_Nullable linkOf(NSDictionary<NSAttributedStringKey, id> *attrs) {
	id link = attrs[NSLinkAttributeName];
	if ([link isKindOfClass:NSURL.class])
		return [link absoluteString];
	if ([link isKindOfClass:NSString.class])
		return link;
	return nil;
}

@interface BRSRun : NSObject
@property NSString *text;
@property BRSRunStyle style;
@property(nullable) NSString *link;
@end

@implementation BRSRun
@end

// the runs of a range, attachments (U+FFFC) left out, neighbours of the same look merged
static NSArray<BRSRun *> *runsIn(NSAttributedString *text, NSRange range) {
	NSMutableArray<BRSRun *> *runs = [NSMutableArray array];
	[text enumerateAttributesInRange:range
							 options:0
						  usingBlock:^(NSDictionary<NSAttributedStringKey, id> *attrs, NSRange r, BOOL *stop) {
							NSString *s = [[text.string substringWithRange:r] stringByReplacingOccurrencesOfString:@"￼" withString:@""];
							if (!s.length)
								return;
							BRSRunStyle style = styleOf(attrs);
							NSString *link	  = linkOf(attrs);
							BRSRun *last	  = runs.lastObject;
							if (last && last.style == style && (last.link == link || [last.link isEqualToString:link])) {
								last.text = [last.text stringByAppendingString:s];
								return;
							}
							BRSRun *run = [BRSRun new];
							run.text	= s;
							run.style	= style;
							run.link	= link;
							[runs addObject:run];
						  }];
	return runs;
}


/* ==== inline ==== */

static BOOL isWordChar(unichar c) { return [NSCharacterSet.alphanumericCharacterSet characterIsMember:c]; }

static NSUInteger countOf(NSString *s, unichar c) {
	NSUInteger n = 0;
	for (NSUInteger i = 0; i < s.length; i++)
		n += [s characterAtIndex:i] == c;
	return n;
}

// what would read as Markdown in plain words: emphasis marks (an "_" inside a word is not one,
// a lone mark pairs with nothing: "2*3" stays as it is) and code spans; "]" inside a link's text
static NSString *escaped(NSString *s, BOOL inLink) {
	const BOOL stars = countOf(s, '*') > 1, ticks = countOf(s, '`') > 1, lows = countOf(s, '_') > 1;
	NSMutableString *out = [NSMutableString stringWithCapacity:s.length];
	for (NSUInteger i = 0; i < s.length; i++) {
		const unichar c = [s characterAtIndex:i];
		BOOL esc		= (c == '*' && stars) || (c == '`' && ticks) || (inLink && (c == ']' || c == '['));
		if (c == '_' && lows) {
			const BOOL before = i > 0 && isWordChar([s characterAtIndex:i - 1]);
			const BOOL after  = i + 1 < s.length && isWordChar([s characterAtIndex:i + 1]);
			esc				  = !(before && after);
		}
		if (c == '~' && i + 1 < s.length && [s characterAtIndex:i + 1] == '~')
			esc = YES;
		if (esc)
			[out appendString:@"\\"];
		[out appendFormat:@"%C", c];
	}
	return out;
}

static NSString *codeSpan(NSString *s) {
	NSString *fence = @"`";
	while ([s containsString:fence])
		fence = [fence stringByAppendingString:@"`"];
	const BOOL pad = [s hasPrefix:@"`"] || [s hasSuffix:@"`"];
	return [NSString stringWithFormat:pad ? @"%@ %@ %@" : @"%@%@%@", fence, s, fence];
}

// a run with its marks around the words, spaces outside: "** x**" would not be bold
static void appendRun(NSMutableString *out, BRSRun *run, BRSRunStyle mask, BOOL inLink, BOOL *formatted) {
	NSString *s		= run.text;
	NSUInteger lead = 0, trail = s.length;
	while (lead < trail && isSpace([s characterAtIndex:lead]))
		lead++;
	while (trail > lead && isSpace([s characterAtIndex:trail - 1]))
		trail--;
	const BRSRunStyle style = run.style & mask;
	if (lead == trail || !style) {
		[out appendString:(style & BRSRunCode) ? s : escaped(s, inLink)];
		return;
	}
	NSString *words = [s substringWithRange:NSMakeRange(lead, trail - lead)];
	[out appendString:[s substringToIndex:lead]];
	if (style & BRSRunCode)
		[out appendString:codeSpan(words)];
	else {
		NSMutableString *open = [NSMutableString string], *close = [NSMutableString string];
		if (style & BRSRunStrike) {
			[open appendString:@"~~"];
			[close insertString:@"~~" atIndex:0];
		}
		if (style & BRSRunBold) {
			[open appendString:@"**"];
			[close insertString:@"**" atIndex:0];
		}
		if (style & BRSRunItalic) {
			[open appendString:@"*"];
			[close insertString:@"*" atIndex:0];
		}
		[out appendFormat:@"%@%@%@", open, escaped(words, inLink), close];
	}
	[out appendString:[s substringFromIndex:trail]];
	*formatted = YES;
}

static void appendInline(NSMutableString *out, NSArray<BRSRun *> *runs, BRSRunStyle mask, BOOL *formatted) {
	for (NSUInteger i = 0; i < runs.count;) {
		NSString *link = runs[i].link;
		NSUInteger j   = i + 1;
		while (j < runs.count && link && [runs[j].link isEqualToString:link])
			j++;
		NSMutableString *label = [NSMutableString string];
		for (NSUInteger k = i; k < j; k++)
			appendRun(label, runs[k], mask, link != nil, formatted);
		NSString *plain	  = [[[runs subarrayWithRange:NSMakeRange(i, j - i)] valueForKey:@"text"] componentsJoinedByString:@""];
		NSString *trimmed = [plain stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
		// a bare address is an autolink already; a fragment or javascript: is no use in a note
		if (!link || [trimmed isEqualToString:link] || [link hasPrefix:@"#"] || [link.lowercaseString hasPrefix:@"javascript:"] ||
				!trimmed.length) {
			[out appendString:label];
		} else {
			NSString *url = [[link stringByReplacingOccurrencesOfString:@"("
															 withString:@"%28"] stringByReplacingOccurrencesOfString:@")"
																										  withString:@"%29"];
			url			  = [url stringByReplacingOccurrencesOfString:@" " withString:@"%20"];
			[out appendFormat:@"[%@](%@)", [label stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet], url];
			*formatted = YES;
		}
		i = j;
	}
}


/* ==== blocks ==== */

// the font size most of the text has: headings are what is larger
static CGFloat bodySize(NSAttributedString *text) {
	NSCountedSet *sizes = [NSCountedSet set];
	[text enumerateAttribute:NSFontAttributeName
					 inRange:NSMakeRange(0, text.length)
					 options:0
				  usingBlock:^(BRSFont *font, NSRange r, BOOL *stop) {
					NSUInteger n = 0;
					for (NSUInteger i = r.location; i < NSMaxRange(r); i++)
						n += !isSpace([text.string characterAtIndex:i]);
					for (NSUInteger k = 0; k < n; k++)
						[sizes addObject:@(font ? font.pointSize : 12)];
				  }];
	NSNumber *best = nil;
	for (NSNumber *s in sizes)
		if (!best || [sizes countForObject:s] > [sizes countForObject:best])
			best = s;
	return best ? best.doubleValue : 12;
}

// every visible character of a range has the style
static BOOL allOf(NSArray<BRSRun *> *runs, BRSRunStyle style) {
	BOOL any = NO;
	for (BRSRun *r in runs) {
		NSString *t = [r.text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
		if (!t.length)
			continue;
		if ((r.style & style) != style)
			return NO;
		any = YES;
	}
	return any;
}

static CGFloat smallestSize(NSAttributedString *text, NSRange range) {
	__block CGFloat min = CGFLOAT_MAX;
	[text enumerateAttribute:NSFontAttributeName
					 inRange:range
					 options:0
				  usingBlock:^(BRSFont *font, NSRange r, BOOL *stop) {
					NSString *s = [[text.string substringWithRange:r]
							stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
					if (s.length)
						min = MIN(min, font ? font.pointSize : 12);
				  }];
	return min;
}

// the number of a list item: AppKit counts it; elsewhere the items of the list before it
static NSInteger itemNumber(NSAttributedString *text, NSTextList *list, NSUInteger at) {
#if TARGET_OS_OSX
	return [text itemNumberInTextList:list atIndex:at];
#else
	NSString *s	 = text.string;
	NSInteger n	 = list.startingItemNumber;
	NSUInteger i = [s paragraphRangeForRange:NSMakeRange(at, 0)].location;
	while (i > 0) {
		const NSRange prev = [s paragraphRangeForRange:NSMakeRange(i - 1, 0)];
		NSParagraphStyle *para =
				prev.length ? [text attribute:NSParagraphStyleAttributeName atIndex:prev.location effectiveRange:NULL] : nil;
		NSArray<NSTextList *> *ls = para.textLists;
		if (![ls containsObject:list])
			break;
		if (ls.lastObject == list)
			n++;
		i = prev.location;
	}
	return n;
#endif
}

static BOOL isOrdered(NSTextList *list) {
	NSString *f = list.markerFormat;
	return [f containsString:@"decimal"] || [f containsString:@"alpha"] || [f containsString:@"roman"] || [f containsString:@"latin"];
}

// "\t•\t", "\t1.\t": the marker text the importers put before an item
static NSUInteger markerTextLength(NSString *s) {
	static NSRegularExpression *re;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
	  re = [NSRegularExpression regularExpressionWithPattern:@"^\\t?[^\\t\\n ]{1,8}\\t" options:0 error:NULL];
	});
	NSTextCheckingResult *m = [re firstMatchInString:s options:0 range:NSMakeRange(0, s.length)];
	return m ? m.range.length : 0;
}

/* ==== tables ==== */

// the cell of the outermost table a paragraph is in (a nested table goes into its cell's text)
static NSTextTableBlock *_Nullable cellOf(NSAttributedString *text, NSUInteger at) {
	if (at >= text.length)
		return nil;
	NSParagraphStyle *para = [text attribute:NSParagraphStyleAttributeName atIndex:at effectiveRange:NULL];
	for (NSTextBlock *b in para.textBlocks)
		if ([b isKindOfClass:NSTextTableBlock.class])
			return (NSTextTableBlock *)b;
	return nil;
}

// the columns a cell's text takes in a monospaced font, as the core counts them: wide (East
// Asian, emoji) as two. The core aligns the table again at its first command if this guesses wrong
static NSUInteger cellWidth(NSString *s) {
	__block NSUInteger w = 0;
	[s enumerateSubstringsInRange:NSMakeRange(0, s.length)
						  options:NSStringEnumerationByComposedCharacterSequences
					   usingBlock:^(NSString *c, NSRange r, NSRange er, BOOL *stop) {
						 UTF32Char u = [c characterAtIndex:0];
						 if (CFStringIsSurrogateHighCharacter((UniChar)u) && c.length > 1)
							 u = CFStringGetLongCharacterForSurrogatePair((UniChar)u, [c characterAtIndex:1]);
						 const BOOL wide = (u >= 0x1100 && u <= 0x115F) || (u >= 0x2E80 && u <= 0xA4CF) || (u >= 0xAC00 && u <= 0xD7A3) ||
										   (u >= 0xF900 && u <= 0xFAFF) || (u >= 0xFE30 && u <= 0xFE4F) || (u >= 0xFF00 && u <= 0xFF60) ||
										   (u >= 0xFFE0 && u <= 0xFFE6) || (u >= 0x1F000 && u <= 0x1FAFF) ||
										   (u >= 0x20000 && u <= 0x3FFFD) || [c containsString:@"\uFE0F"];
						 w += wide ? 2 : 1;
					   }];
	return w;
}

// the paragraphs of one table from `at` as an aligned GFM table (the first row its header);
// `at` moves past them
static NSString *tableAt(NSAttributedString *text, NSUInteger *at, BOOL *formatted) {
	NSString *string										  = text.string;
	NSTextTable *table										  = cellOf(text, *at).table;
	NSMutableArray<NSMutableArray<NSMutableString *> *> *rows = [NSMutableArray array];
	NSUInteger cols											  = table.numberOfColumns;
	while (*at < string.length) {
		NSTextTableBlock *cell = cellOf(text, *at);
		if (cell.table != table)
			break;
		NSUInteger start, end, contentsEnd;
		[string getParagraphStart:&start end:&end contentsEnd:&contentsEnd forRange:NSMakeRange(*at, 0)];
		*at				   = end;
		const NSUInteger r = (NSUInteger)MAX(cell.startingRow, 0), c = (NSUInteger)MAX(cell.startingColumn, 0);
		if (r > 4096 || c > 64)
			continue;
		while (rows.count <= r)
			[rows addObject:[NSMutableArray array]];
		while (rows[r].count <= c)
			[rows[r] addObject:[NSMutableString string]];
		cols = MAX(cols, c + 1);
		// a header is bold anyway; a cell holds one line: its paragraphs are joined with <br>
		NSMutableString *line = [NSMutableString string];
		appendInline(line, runsIn(text, NSMakeRange(start, contentsEnd - start)),
				r ? BRSRunBold | BRSRunItalic | BRSRunStrike | BRSRunCode : BRSRunItalic | BRSRunStrike | BRSRunCode, formatted);
		NSString *content = [[line stringByReplacingOccurrencesOfString:@"|" withString:@"\\|"]
				stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
		content			  = [content stringByReplacingOccurrencesOfString:@"\u2028" withString:@"<br>"];
		if (content.length)
			[rows[r][c] appendFormat:@"%@%@", rows[r][c].length ? @"<br>" : @"", content];
	}
	if (!rows.count || !cols)
		return @"";
	cols							   = MIN(cols, 64);
	NSMutableArray<NSNumber *> *widths = [NSMutableArray array];
	for (NSUInteger c = 0; c < cols; c++) {
		NSUInteger w = 3;
		for (NSArray<NSMutableString *> *row in rows)
			if (c < row.count)
				w = MAX(w, cellWidth(row[c]));
		[widths addObject:@(w)];
	}
	NSMutableString *out							= [NSMutableString string];
	void (^emit)(NSArray<NSString *> *, NSString *) = ^(NSArray<NSString *> *row, NSString *pad) {
	  [out appendString:@"|"];
	  for (NSUInteger c = 0; c < cols; c++) {
		  NSString *cell = c < row.count ? row[c] : @"";
		  if ([pad isEqualToString:@"-"])
			  cell = @"";
		  const NSUInteger w = widths[c].unsignedIntegerValue, have = cellWidth(cell);
		  [out appendFormat:@" %@%@ |", cell, [@"" stringByPaddingToLength:w - MIN(have, w) withString:pad startingAtIndex:0]];
	  }
	  [out appendString:@"\n"];
	};
	emit(rows[0], @" ");
	emit(@[], @"-");
	for (NSUInteger r = 1; r < rows.count; r++)
		emit(rows[r], @" ");
	*formatted = YES;
	return out;
}


/* ==== the text ==== */

NSString *BRSMarkdownFromAttributedString(NSAttributedString *text) {
	NSString *string = text.string;
	if (!string.length)
		return nil;
	const CGFloat body = bodySize(text);

	// all monospaced: code copied from an editor, its text as it is
	if (allOf(runsIn(text, NSMakeRange(0, text.length)), BRSRunCode))
		return nil;

	NSMutableString *out			 = [NSMutableString string];
	NSMutableArray<NSNumber *> *cols = [NSMutableArray array]; // the content column of each open list level
	BOOL formatted = NO, fenced = NO;
	NSUInteger blanks = 0; // empty lines not yet written: inside a code block or after it
	NSUInteger at	  = 0;
	BOOL afterTable	  = NO;
	while (at < string.length) {
		// a table: a blank line around it, else a paragraph next to it would be one of its rows
		if (cellOf(text, at)) {
			if (fenced) {
				[out appendString:@"```\n"];
				fenced = NO;
			}
			if (out.length && ![out hasSuffix:@"\n\n"])
				[out appendString:@"\n"];
			blanks = 0;
			[cols removeAllObjects];
			[out appendString:tableAt(text, &at, &formatted)];
			afterTable = YES;
			continue;
		}
		NSUInteger start, end, contentsEnd;
		[string getParagraphStart:&start end:&end contentsEnd:&contentsEnd forRange:NSMakeRange(at, 0)];
		at						  = end;
		NSRange range			  = NSMakeRange(start, contentsEnd - start);
		NSArray<BRSRun *> *runs	  = runsIn(text, range);
		NSString *plain			  = [[runs valueForKey:@"text"] componentsJoinedByString:@""];
		NSString *trimmed		  = [plain stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
		NSParagraphStyle *para	  = range.length ? [text attribute:NSParagraphStyleAttributeName atIndex:start effectiveRange:NULL] : nil;
		NSArray<NSTextList *> *ls = para.textLists;

		if (!trimmed.length) {
			blanks++;
			continue;
		}
		const BOOL code = !ls.count && allOf(runs, BRSRunCode);
		if (fenced && !code) {
			[out appendString:@"```\n"];
			fenced = NO;
		}
		if (afterTable && !blanks)
			blanks = 1;
		afterTable = NO;
		for (; blanks; blanks--)
			[out appendString:@"\n"];
		if (code) {
			if (!fenced)
				[out appendString:@"```\n"];
			fenced = formatted = YES;
			[out appendFormat:@"%@\n", plain];
			continue;
		}

		if (ls.count) {
			// the marker the importer wrote goes: the list's own takes its place
			NSUInteger drop = markerTextLength(plain);
			if (drop) {
				range.location += drop;
				range.length -= drop;
				runs = runsIn(text, range);
			}
			NSTextList *list = ls.lastObject;
			NSString *marker = @"- ";
			if ([list.markerFormat containsString:@"check"])
				marker = @"- [ ] ";
			else if (isOrdered(list)) {
				NSInteger n = itemNumber(text, list, start);
				marker		= [NSString stringWithFormat:@"%ld. ", (long)MAX(n, 1)];
			}
			// an item sits at the content column of its parent, where Tab puts it
			while (cols.count > ls.count - 1)
				[cols removeLastObject];
			while (cols.count < ls.count - 1)
				[cols addObject:cols.count ? cols.lastObject : @0];
			const NSUInteger indent = cols.count ? cols.lastObject.unsignedIntegerValue : 0;
			[cols addObject:@(indent + marker.length)];
			[out appendFormat:@"%@%@", [@"" stringByPaddingToLength:indent withString:@" " startingAtIndex:0], marker];
			appendInline(out, runs, BRSRunBold | BRSRunItalic | BRSRunStrike | BRSRunCode, &formatted);
			[out appendString:@"\n"];
			formatted = YES;
			continue;
		}
		[cols removeAllObjects];

		// a heading: a short line, all of it larger than the body
		const CGFloat ratio = smallestSize(text, range) / body;
		if (trimmed.length <= 160 && ratio >= 1.15 && ![trimmed containsString:@" "]) {
			NSString *level = ratio >= 1.7 ? @"# " : ratio >= 1.35 ? @"## " : @"### ";
			[out appendString:level];
			NSMutableString *line = [NSMutableString string];
			appendInline(line, runs, BRSRunItalic | BRSRunStrike | BRSRunCode, &formatted);
			[out appendFormat:@"%@\n", [line stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet]];
			formatted = YES;
			continue;
		}
		appendInline(out, runs, BRSRunBold | BRSRunItalic | BRSRunStrike | BRSRunCode, &formatted);
		[out appendString:@"\n"];
	}
	if (fenced)
		[out appendString:@"```\n"];
	if (!formatted)
		return nil;
	[out replaceOccurrencesOfString:@" " withString:@"\n" options:0 range:NSMakeRange(0, out.length)];
	return out;
}


/* ==== the pasteboard ==== */

// HTML as UTF-8 without a byte order mark: browsers write UTF-8 (UTF-16 with a byte order mark)
static NSData *_Nullable utf8HTML(NSData *html) {
	NSString *text	 = nil;
	const uint8_t *b = html.bytes;
	if (html.length >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF)))
		text = [[NSString alloc] initWithData:html encoding:NSUTF16StringEncoding];
	if (!text)
		text = [[NSString alloc] initWithData:html encoding:NSUTF8StringEncoding];
	if (!text)
		text = [[NSString alloc] initWithData:html encoding:NSWindowsCP1252StringEncoding];
	if ([text hasPrefix:@"\uFEFF"])
		text = [text substringFromIndex:1];
	return [text dataUsingEncoding:NSUTF8StringEncoding];
}

static void collect(void *arg, const char *md, size_t len) {
	NSString *s = [[NSString alloc] initWithBytes:md length:len encoding:NSUTF8StringEncoding];
	if (s)
		[(__bridge NSMutableString *)arg appendString:s];
}

NSString *BRSMarkdownFromHTML(NSData *html, unsigned flags, brs_html_image_cb images, void *arg, int *status) {
	NSData *utf8		 = utf8HTML(html);
	NSMutableString *out = [NSMutableString string];
	int rc = utf8 ? brs_md_from_html(utf8.bytes, utf8.length, flags, images, arg, collect, (__bridge void *)out) : BRS_ERR_CORRUPT;
	if (status)
		*status = rc;
	if (rc < 0 || (rc == BRS_DONE && !(flags & BRS_HTML_PLAIN)))
		return nil;
	return out;
}

// the Markdown of the pasteboard's rich text: HTML through the core (as on every platform), RTF
// through the system's reader. nil if it shows nothing Markdown would
static NSString *_Nullable richMarkdown(BOOL (^has)(NSString *), NSData * (^data)(NSString *)) {
	NSString *type = has(htmlType) ? htmlType : has(rtfdType) ? rtfdType : has(rtfType) ? rtfType : nil;
	NSData *bytes  = type ? data(type) : nil;
	if (!bytes)
		return nil;
	if ([type isEqualToString:htmlType])
		return BRSMarkdownFromHTML(bytes, 0, NULL, NULL, NULL);
	NSDictionary *options =
			@{NSDocumentTypeDocumentOption : [type isEqualToString:rtfdType] ? NSRTFDTextDocumentType : NSRTFTextDocumentType};
	NSAttributedString *rich = [[NSAttributedString alloc] initWithData:bytes options:options documentAttributes:NULL error:NULL];
	return rich ? BRSMarkdownFromAttributedString(rich) : nil;
}

// the text of the pasteboard's rich text, for a pasteboard without a plain string
static NSString *_Nullable richString(BOOL (^has)(NSString *), NSData * (^data)(NSString *)) {
	NSData *html = has(htmlType) ? data(htmlType) : nil;
	if (html)
		return BRSMarkdownFromHTML(html, BRS_HTML_PLAIN, NULL, NULL, NULL);
	NSString *type = has(rtfdType) ? rtfdType : has(rtfType) ? rtfType : nil;
	NSData *bytes  = type ? data(type) : nil;
	return bytes ? [[NSAttributedString alloc] initWithData:bytes options:@{} documentAttributes:NULL error:NULL].string : nil;
}

static NSString *unixLines(NSString *s) {
	s = [s stringByReplacingOccurrencesOfString:@"\r\n" withString:@"\n"];
	return [s stringByReplacingOccurrencesOfString:@"\r" withString:@"\n"];
}

NSString *BRSPasteText(NSString *string, BOOL (^has)(NSString *), NSData * (^data)(NSString *), BOOL plain) {
	NSString *md = nil;
	if (!plain) {
		md = richMarkdown(has, data);
		// the importers end the last paragraph: the copied text may not have
		if (md && ![string hasSuffix:@"\n"] && ![string hasSuffix:@"\r"])
			while ([md hasSuffix:@"\n"] && ![md hasSuffix:@"```\n"])
				md = [md substringToIndex:md.length - 1];
	}
	if (!md && !string)
		string = richString(has, data);
	NSString *text = md ?: string;
	return text.length ? unixLines(text) : nil;
}

#if TARGET_OS_OSX
NSString *BRSPasteTextFromPasteboard(NSPasteboard *pb, BOOL plain) {
	return BRSPasteText(
			[pb stringForType:NSPasteboardTypeString],
			^BOOL(NSString *type) {
			  return [pb availableTypeFromArray:@[ type ]] != nil;
			},
			^NSData *(NSString *type) {
			  return [pb dataForType:type];
			},
			plain);
}
#else
NSString *BRSPasteTextFromPasteboard(UIPasteboard *pb, BOOL plain) {
	return BRSPasteText(
			pb.hasStrings ? pb.string : nil,
			^BOOL(NSString *type) {
			  return [pb containsPasteboardTypes:@[ type ]];
			},
			^NSData *(NSString *type) {
			  return [pb dataForPasteboardType:type];
			},
			plain);
}

BOOL BRSPasteboardHasText(UIPasteboard *pb) { return pb.hasStrings || [pb containsPasteboardTypes:@[ htmlType, rtfdType, rtfType ]]; }
#endif


/* ==== a pasted table ==== */

static BOOL lineHasText(NSString *note, NSUInteger index) {
	NSUInteger s, e, ce;
	[note getLineStart:&s end:&e contentsEnd:&ce forRange:NSMakeRange(index, 0)];
	return [[note substringWithRange:NSMakeRange(s, ce - s)] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet].length >
		   0;
}

NSString *BRSSeparatedTable(NSString *md, NSString *note, NSRange sel) {
	if (!md.length || NSMaxRange(sel) > note.length)
		return md;
	NSCharacterSet *ws = NSCharacterSet.whitespaceCharacterSet;
	NSString *lines	   = [md stringByTrimmingCharactersInSet:NSCharacterSet.newlineCharacterSet];
	NSString *first = [lines componentsSeparatedByString:@"\n"].firstObject, *last = [lines componentsSeparatedByString:@"\n"].lastObject;
	NSUInteger ls, le, lce;
	if ([first hasPrefix:@"|"]) {
		[note getLineStart:&ls end:&le contentsEnd:&lce forRange:NSMakeRange(sel.location, 0)];
		NSString *before	= [note substringWithRange:NSMakeRange(ls, sel.location - ls)];
		const BOOL prevText = ls > 0 && lineHasText(note, ls - 1);
		if ([before stringByTrimmingCharactersInSet:ws].length)
			md = [@"\n\n" stringByAppendingString:md];
		else if (!before.length && prevText)
			md = [@"\n" stringByAppendingString:md];
	}
	if ([last hasPrefix:@"|"]) {
		const NSUInteger end = NSMaxRange(sel);
		[note getLineStart:&ls end:&le contentsEnd:&lce forRange:NSMakeRange(end, 0)];
		NSString *after		= [note substringWithRange:NSMakeRange(end, lce - end)];
		const BOOL nextText = le < note.length && lineHasText(note, le);
		const BOOL nl		= [md hasSuffix:@"\n"];
		if ([after stringByTrimmingCharactersInSet:ws].length)
			md = [md stringByAppendingString:nl ? @"\n" : @"\n\n"];
		else if (!after.length && nextText)
			md = [md stringByAppendingString:nl ? @"" : @"\n"];
	}
	return md;
}
