#import "Sync/BRSSyncStatusItem.h"

#import "Sync/BRSSyncUI.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)


@implementation BRSSyncStatusItem {
	id _observer;
	NSTimer *_tick;
}

- (instancetype)initWithSync:(BRSSyncController *)sync action:(void (^)(void))action {
	UIButtonConfiguration *c			   = [UIButtonConfiguration plainButtonConfiguration];
	c.imagePadding						   = 5;
	c.preferredSymbolConfigurationForImage = [UIImageSymbolConfiguration configurationWithTextStyle:UIFontTextStyleCaption1];
	c.baseForegroundColor				   = UIColor.secondaryLabelColor;
	c.titleLineBreakMode				   = NSLineBreakByTruncatingTail;
	c.contentInsets						   = NSDirectionalEdgeInsetsMake(6, 8, 6, 8);
	c.titleTextAttributesTransformer	   = ^NSDictionary *(NSDictionary *attrs) {
	  NSMutableDictionary *a = [attrs mutableCopy];
	  a[NSFontAttributeName] = [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote];
	  return a;
	};
	UIButton *button									= [UIButton buttonWithConfiguration:c
																			  primaryAction:[UIAction actionWithHandler:^(UIAction *a) {
											 action();
																			  }]];
	button.accessibilityIdentifier						= @"syncStatus";
	button.accessibilityHint							= T(@"Opens the sync settings");
	button.titleLabel.adjustsFontForContentSizeCategory = YES;
	button.pointerInteractionEnabled					= YES;
	if (!(self = [super initWithCustomView:button]))
		return nil;
	_button = button;
	// a line of text, not a glass button among the toolbar's
	self.hidesSharedBackground = YES;
	self.sync				   = sync;
	return self;
}

- (void)dealloc {
	[_tick invalidate];
	if (_observer)
		[NSNotificationCenter.defaultCenter removeObserver:_observer];
}

- (void)setSync:(BRSSyncController *)sync {
	if (_observer)
		[NSNotificationCenter.defaultCenter removeObserver:_observer];
	_observer				 = nil;
	_sync					 = sync;
	__weak typeof(self) weak = self;
	if (sync)
		_observer = [NSNotificationCenter.defaultCenter addObserverForName:BRSSyncStatusDidChangeNotification
																	object:sync
																	 queue:nil
																usingBlock:^(NSNotification *n) {
																  [weak update];
																}];
	if (!_tick) {
		_tick			= [NSTimer scheduledTimerWithTimeInterval:30
														  repeats:YES
															block:^(NSTimer *t) {
													[weak update];
															}];
		_tick.tolerance = 5;
	}
	[self update];
}

- (void)update {
	UIColor *tint			 = nil;
	NSString *symbol		 = BRSSyncStatusSymbol(_sync, &tint);
	NSString *text			 = BRSSyncStatusText(_sync);
	UIButtonConfiguration *c = _button.configuration;
	c.title					 = text;
	c.image					 = [UIImage systemImageNamed:symbol];
	c.imageColorTransformer	 = ^UIColor *(UIColor *color) {
	  return tint;
	};
	_button.configuration	   = c;
	_button.accessibilityLabel = text;
	// the error's message, or where the notes go: VoiceOver reads it after the state
	NSString *more = _sync.status == BRSSyncStatusFailed ? _sync.lastError.localizedDescription : nil;
	if (!more && _sync && _sync.status != BRSSyncStatusOff)
		more = _sync.settings.summary;
	_button.accessibilityValue = more;
	[_button sizeToFit];
}

@end
