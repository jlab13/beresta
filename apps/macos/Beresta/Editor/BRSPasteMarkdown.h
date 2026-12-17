#ifndef BRS_EDITOR_BRSPASTEMARKDOWN_H
#define BRS_EDITOR_BRSPASTEMARKDOWN_H

/* =========================================================
 * pasted text: a note is Markdown, so rich text (RTF, RTFD, HTML) comes in as the Markdown of
 * what it shows: bold, italic, struck and code runs, links, headings (by a larger font), lists
 * (nested at the column of their parent's content) and code blocks (whole monospaced lines).
 * Nothing on the pasteboard is fetched: HTML loses its images, frames and styles sheets first.
 * ========================================================= */

#import <AppKit/AppKit.h>

NS_ASSUME_NONNULL_BEGIN

// the Markdown of an attributed string; nil if it shows nothing Markdown would (paste it plain)
NSString *_Nullable BRSMarkdownFromAttributedString(NSAttributedString *text);

// HTML as an attributed string, without what the importer would load (pictures, frames, style
// sheets, scripts); nil if it does not parse
NSAttributedString *_Nullable BRSAttributedStringFromHTML(NSData *html);

// the text to paste from a pasteboard: the Markdown of its rich text unless plain, else its
// string, line ends as "\n"; nil when it has no text
NSString *_Nullable BRSPasteTextFromPasteboard(NSPasteboard *pasteboard, BOOL plain);

NS_ASSUME_NONNULL_END

#endif // BRS_EDITOR_BRSPASTEMARKDOWN_H
