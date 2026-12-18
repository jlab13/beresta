#import <XCTest/XCTest.h>

#import "Editor/BRSPasteMarkdown.h"

// rich text from other apps becomes the Markdown of what it shows (the code is the macOS app's,
// apps/apple/Editor/BRSPasteMarkdown.m: these are its cases on UIKit)
@interface BRSPasteMarkdownTests : XCTestCase
@end

@implementation BRSPasteMarkdownTests

static NSAttributedString *html(NSString *s) {
	NSData *data = [s dataUsingEncoding:NSUTF8StringEncoding];
	return [[NSAttributedString alloc] initWithData:data
											options:@{
												NSDocumentTypeDocumentOption : NSHTMLTextDocumentType,
												NSCharacterEncodingDocumentOption : @(NSUTF8StringEncoding),
											}
								 documentAttributes:NULL
											  error:NULL];
}

// a pasteboard of the test's own, never the user's
static NSString *pasted(NSString *type, NSData *data, NSString *_Nullable plain, BOOL asPlain) {
	UIPasteboard *pb		  = [UIPasteboard pasteboardWithUniqueName];
	NSMutableDictionary *item = [NSMutableDictionary dictionaryWithObject:data forKey:type];
	if (plain)
		item[@"public.utf8-plain-text"] = plain;
	pb.items	   = @[ item ];
	NSString *text = BRSPasteTextFromPasteboard(pb, asPlain);
	[UIPasteboard removePasteboardWithName:pb.name];
	return text;
}

- (void)testInlineStyles {
	NSString *md = BRSMarkdownFromAttributedString(
			html(@"<p>a <b>bold</b>, <i>italic</i>, <s>gone</s>, <code>x()</code> and <a href=\"https://e.org/a\">a link</a></p>"));
	XCTAssertEqualObjects(md, @"a **bold**, *italic*, ~~gone~~, `x()` and [a link](https://e.org/a)\n");
}

- (void)testMarksStayOutsideSpaces {
	NSString *md = BRSMarkdownFromAttributedString(html(@"<p>one<b> two </b>three</p>"));
	XCTAssertEqualObjects(md, @"one **two** three\n");
}

- (void)testHeadingsAndLists {
	NSString *md = BRSMarkdownFromAttributedString(
			html(@"<h1>Title</h1><p>text</p><h2>Part</h2><ol><li>one<ul><li>inner</li></ul></li><li>two</li></ol><ul><li>dot</li></ul>"));
	XCTAssertEqualObjects(md, @"# Title\ntext\n## Part\n1. one\n   - inner\n2. two\n- dot\n");
}

- (void)testCodeBlock {
	NSString *md = BRSMarkdownFromAttributedString(html(@"<p>run <b>this</b>:</p><pre>make\nmake test</pre><p>done</p>"));
	XCTAssertEqualObjects(md, @"run **this**:\n```\nmake\nmake test\n```\ndone\n");
}

// a table (HTML of a browser, Numbers, a spreadsheet) becomes an aligned pipe table: its
// first row the header, a cell's paragraphs joined with <br>, a pipe escaped
- (void)testTable {
	NSString *md = BRSMarkdownFromAttributedString(html(@"<p>before</p><table><tr><th>Що</th><th>Скільки</th></tr>"
														@"<tr><td>Молоко 🥛</td><td><i>2</i></td></tr>"
														@"<tr><td>a|b</td><td></td></tr>"
														@"<tr><td><p>one</p><p>two</p></td><td>中文</td></tr></table><p>after</p>"));
	XCTAssertEqualObjects(md, @"before\n\n"
							  @"| Що         | Скільки |\n"
							  @"| ---------- | ------- |\n"
							  @"| Молоко 🥛  | *2*     |\n"
							  @"| a\\|b       |         |\n"
							  @"| one<br>two | 中文    |\n"
							  @"\nafter\n");
}

// a table of plain cells is still formatting Markdown has to keep
- (void)testPlainTableIsATable {
	NSString *md = BRSMarkdownFromAttributedString(html(@"<table><tr><td>a</td><td>b</td></tr><tr><td>c</td><td>d</td></tr></table>"));
	XCTAssertEqualObjects(md, @"| a   | b   |\n| --- | --- |\n| c   | d   |\n");
}

- (void)testPlainLooksGivePlainText {
	// nothing Markdown would show, or all of it code (copied from an editor): pasted as it is
	XCTAssertNil(BRSMarkdownFromAttributedString(html(@"<p>just words</p><p>more</p>")));
	XCTAssertNil(BRSMarkdownFromAttributedString(html(@"<pre>int main(void) { return 0; }</pre>")));
}

- (void)testMarksInWordsAreEscapedOnlyWhenTheyPair {
	NSString *md = BRSMarkdownFromAttributedString(html(@"<p><b>x</b> snake_case 2*3, a *b* c</p>"));
	XCTAssertEqualObjects(md, @"**x** snake_case 2\\*3, a \\*b\\* c\n");
	md = BRSMarkdownFromAttributedString(html(@"<p><b>x</b> 2*3</p>"));
	XCTAssertEqualObjects(md, @"**x** 2*3\n");
}

- (void)testPasteboardHTMLAsUTF8WithoutFetching {
	// Cyrillic survives (browsers write UTF-8 without saying so) and the picture is not loaded
	NSString *src = @"<meta charset='utf-8'><p>Привіт, <b>світе</b><img src=\"https://example.invalid/x.png\"></p>";
	NSString *md  = pasted(@"public.html", [src dataUsingEncoding:NSUTF8StringEncoding], @"Привіт, світе", NO);
	XCTAssertEqualObjects(md, @"Привіт, **світе**");
}

- (void)testPasteboardRTF {
	NSAttributedString *rich = html(@"<p>a <b>b</b></p>");
	NSData *rtf				 = [rich dataFromRange:NSMakeRange(0, rich.length)
								documentAttributes:@{NSDocumentTypeDocumentAttribute : NSRTFTextDocumentType}
											 error:NULL];
	XCTAssertEqualObjects(pasted(@"public.rtf", rtf, @"a b\n", NO), @"a **b**\n");
	// Paste and Match Style: the plain text, line ends made "\n"
	XCTAssertEqualObjects(pasted(@"public.rtf", rtf, @"a b\r\nc", YES), @"a b\nc");
	// rich text only: its text when plain
	XCTAssertEqualObjects(pasted(@"public.rtf", rtf, nil, YES), @"a b\n");
}

@end
