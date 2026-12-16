#import "Attachments/BRSAttachmentPresenter.h"

// placeholder: Attachments/ is written by its own agent

@implementation BRSAttachmentPresenter

- (instancetype)initWithLibrary:(BRSLibrary *)library textView:(NSTextView *)textView {
	return [super init];
}

- (void)updateWithRefs:(const struct brs_attachment_ref_t *)refs count:(size_t)n {
}

- (NSRange)attachmentRangeAtIndex:(NSUInteger)index {
	return NSMakeRange(NSNotFound, 0);
}

- (BOOL)clickAtCharacterIndex:(NSUInteger)index {
	return NO;
}

- (BOOL)canInsertFromPasteboard:(NSPasteboard *)pasteboard {
	return NO;
}

- (BOOL)insertFromPasteboard:(NSPasteboard *)pasteboard atPosition:(NSUInteger)position {
	return NO;
}

- (void)chooseFilesAndInsertAtPosition:(NSUInteger)position {
}

@end
