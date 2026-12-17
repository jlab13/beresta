#ifndef BRS_EDITOR_BRSPASTEMARKDOWN_H
#define BRS_EDITOR_BRSPASTEMARKDOWN_H

/* =========================================================
 * pasted text: a note is Markdown, so rich text comes in as the Markdown of what it shows. HTML
 * (what browsers and most apps put first) goes through the core, as on every platform; RTF and
 * RTFD through AppKit's reader: bold, italic, struck and code runs, links, headings (by a larger
 * font), lists (nested at the column of their parent's content) and code blocks (whole
 * monospaced lines). Nothing on the pasteboard is fetched.
 * ========================================================= */

#import <AppKit/AppKit.h>

#include <beresta/beresta.h>

NS_ASSUME_NONNULL_BEGIN

// the Markdown of an attributed string; nil if it shows nothing Markdown would (paste it plain)
NSString *_Nullable BRSMarkdownFromAttributedString(NSAttributedString *text);

// the Markdown of HTML (any of the encodings browsers write) by the core's brs_md_from_html, so
// it is the same on every platform; nil if it shows nothing Markdown would (unless
// BRS_HTML_PLAIN) or on an error. status, if given, gets brs_md_from_html's result
NSString *_Nullable BRSMarkdownFromHTML(NSData *html, unsigned flags, brs_html_image_cb _Nullable images, void *_Nullable arg,
		int *_Nullable status);

// the text to paste from a pasteboard: the Markdown of its rich text unless plain, else its
// string, line ends as "\n"; nil when it has no text
NSString *_Nullable BRSPasteTextFromPasteboard(NSPasteboard *pasteboard, BOOL plain);

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSPASTEMARKDOWN_H
