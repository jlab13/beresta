#ifndef BRS_NOTELIST_BRSNOTECELL_H
#define BRS_NOTELIST_BRSNOTECELL_H

/* =========================================================
 * a row of the list of notes: the title (and its tasks), the date and the snippet, a third line
 * with the folder or the days left in Recently Deleted, the first image as a thumbnail on the
 * right (docs/ui.md §4.1)
 *
 * A content configuration of its own (UIListContentConfiguration has no image on the trailing
 * side and no third line), in the fonts of Dynamic Type.
 * ========================================================= */

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface BRSNoteContentConfiguration : NSObject <UIContentConfiguration>
@property(copy) NSString *title;
@property(copy, nullable) NSString *tasks; // "2/5", nil without tasks
@property(copy) NSString *date;
// the snippet, the matches of a search between U+0002 and U+0003 (shown in bold)
@property(copy) NSString *snippet;
@property BOOL search;
@property(copy, nullable) NSString *info; // the third line: the folder or the days left
@property(copy, nullable) NSString *infoSymbol;
@property(nullable) UIImage *thumbnail;
// on the tint of a selection that has the focus: the text in white, as in the system's rows
@property BOOL inverted;
@end

@interface BRSNoteContentView : UIView <UIContentView>
- (instancetype)initWithConfiguration:(BRSNoteContentConfiguration *)configuration;
@end

// a search snippet: the matches (U+0002 ... U+0003) in bold, the marks dropped
NSAttributedString *BRSSnippetString(NSString *snippet, UIFont *font, UIColor *color);

NS_ASSUME_NONNULL_END

#endif // BRS_NOTELIST_BRSNOTECELL_H
