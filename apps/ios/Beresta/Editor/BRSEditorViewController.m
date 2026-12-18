#import "Editor/BRSEditorViewController.h"

#define T(s) NSLocalizedStringFromTable(s, @"Editor", nil)


@implementation BRSEditorViewController {
	BRSLibrary *_library;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	if ((self = [super initWithNibName:nil bundle:nil]))
		_library = library;
	return self;
}

- (void)loadView {
	_textView									= [[UITextView alloc] init];
	_textView.font								= [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
	_textView.adjustsFontForContentSizeCategory = YES;
	_textView.alwaysBounceVertical				= YES;
	_textView.editable							= NO;
	_textView.accessibilityIdentifier			= @"editor";
	self.view									= _textView;
	self.navigationItem.largeTitleDisplayMode	= UINavigationItemLargeTitleDisplayModeNever;
	[self show];
}

- (void)setNoteID:(NSString *)noteID {
	_noteID = [noteID copy];
	[self show];
}

- (void)show {
	if (!self.isViewLoaded)
		return;
	_textView.text = _noteID ? [_library textOfNote:_noteID error:NULL] : @"";
	if (_noteID)
		self.contentUnavailableConfiguration = nil;
	else {
		UIContentUnavailableConfiguration *c = [UIContentUnavailableConfiguration emptyConfiguration];
		c.text								 = T(@"No Note Selected");
		self.contentUnavailableConfiguration = c;
	}
}

@end
