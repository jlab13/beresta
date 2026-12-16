#import "Sync/BRSSyncStatusView.h"

#import "App/BRSActions.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)


/* ==== the words ==== */

NSString *BRSSyncRelativeDate(NSDate *date) {
	if (!date)
		return @"";
	if (-date.timeIntervalSinceNow < 60)
		return T(@"just now");
	NSRelativeDateTimeFormatter *f = [[NSRelativeDateTimeFormatter alloc] init];
	f.unitsStyle				   = NSRelativeDateTimeFormatterUnitsStyleShort;
	return [f localizedStringForDate:date relativeToDate:[NSDate date]];
}

NSString *BRSSyncStatusText(BRSSyncController *sync) {
	switch (sync ? sync.status : BRSSyncStatusOff) {
	case BRSSyncStatusOff:
		return T(@"Sync Off");
	case BRSSyncStatusRunning:
		return T(@"Syncing…");
	case BRSSyncStatusIdle:
		return sync.lastSync ? [NSString stringWithFormat:T(@"Synced %@"), BRSSyncRelativeDate(sync.lastSync)] : T(@"Synced");
	case BRSSyncStatusFailed:
		switch (sync.lastError.code) {
		case BRS_ERR_NET:
			return T(@"Offline");
		case BRS_ERR_AUTH:
			return T(@"Credentials Refused");
		case BRS_ERR_CRYPTO:
			return T(@"Another Library's Storage");
		case BRS_ERR_VERSION:
			return T(@"Update Beresta");
		default:
			return T(@"Sync Failed");
		}
	}
	return @"";
}

NSString *BRSSyncStatusSymbol(BRSSyncController *sync, NSColor **tint) {
	NSColor *color = NSColor.secondaryLabelColor;
	NSString *name;
	switch (sync ? sync.status : BRSSyncStatusOff) {
	case BRSSyncStatusOff:
		name = @"icloud.slash";
		break;
	case BRSSyncStatusRunning:
		name = @"arrow.triangle.2.circlepath";
		break;
	case BRSSyncStatusIdle:
		name = @"checkmark.icloud";
		break;
	case BRSSyncStatusFailed:
		// a network that comes and goes is no alarm: it is retried by itself
		if (sync.lastError.code == BRS_ERR_NET)
			name = @"wifi.slash";
		else {
			name  = @"exclamationmark.triangle.fill";
			color = NSColor.systemOrangeColor;
		}
		break;
	}
	if (tint)
		*tint = color;
	return name;
}


/* ==== the view ==== */

@implementation BRSSyncStatusView {
	NSImageView *_icon;
	NSTextField *_label;
	NSTimer *_tick;
	id _observer;
}

- (instancetype)initWithSync:(BRSSyncController *)sync {
	if (!(self = [super initWithFrame:NSZeroRect]))
		return nil;
	_icon					  = [[NSImageView alloc] init];
	_icon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:12 weight:NSFontWeightRegular];
	[_icon setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
	_label				 = [NSTextField labelWithString:@""];
	_label.font			 = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
	_label.textColor	 = NSColor.secondaryLabelColor;
	_label.lineBreakMode = NSLineBreakByTruncatingTail;
	[_label setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

	NSStackView *row							  = [NSStackView stackViewWithViews:@[ _icon, _label ]];
	row.spacing									  = 5;
	row.alignment								  = NSLayoutAttributeCenterY;
	row.translatesAutoresizingMaskIntoConstraints = NO;
	[self addSubview:row];
	[NSLayoutConstraint activateConstraints:@[
		[row.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
		[row.trailingAnchor constraintLessThanOrEqualToAnchor:self.trailingAnchor],
		[row.topAnchor constraintEqualToAnchor:self.topAnchor],
		[row.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
	]];
	self.sync = sync;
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
	_observer					   = nil;
	_sync						   = sync;
	__weak BRSSyncStatusView *weak = self;
	if (sync)
		_observer = [NSNotificationCenter.defaultCenter addObserverForName:BRSSyncStatusDidChangeNotification
																	object:sync
																	 queue:nil
																usingBlock:^(NSNotification *n) {
																  [weak update];
																}];
	[self update];
}

- (void)update {
	NSColor *tint		   = nil;
	NSString *sym		   = BRSSyncStatusSymbol(_sync, &tint);
	_icon.image			   = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:nil];
	_icon.contentTintColor = tint;
	_label.stringValue	   = BRSSyncStatusText(_sync);
	NSString *tip		   = _sync.status == BRSSyncStatusFailed ? _sync.lastError.localizedDescription : nil;
	if (!tip && _sync.status != BRSSyncStatusOff)
		tip = _sync.settings.summary;
	self.toolTip = tip;
}

// "2 min ago" grows older while nothing happens
- (void)viewDidMoveToWindow {
	[super viewDidMoveToWindow];
	[_tick invalidate];
	_tick = nil;
	if (!self.window)
		return;
	__weak BRSSyncStatusView *weak = self;
	_tick						   = [NSTimer scheduledTimerWithTimeInterval:30
																	 repeats:YES
																	   block:^(NSTimer *t) {
												[weak update];
																	   }];
	_tick.tolerance				   = 5;
	[self update];
}

- (void)mouseDown:(NSEvent *)event {
	[self openSettings];
}

- (void)openSettings {
	[NSApp sendAction:@selector(showSettings:) to:nil from:self];
}

- (void)resetCursorRects {
	[self addCursorRect:self.bounds cursor:NSCursor.pointingHandCursor];
}

/* accessibility: a button that opens Settings */

- (BOOL)isAccessibilityElement {
	return YES;
}

- (NSAccessibilityRole)accessibilityRole {
	return NSAccessibilityButtonRole;
}

- (NSString *)accessibilityLabel {
	return _label.stringValue;
}

- (NSString *)accessibilityHelp {
	return T(@"Opens the sync settings");
}

- (BOOL)accessibilityPerformPress {
	[self openSettings];
	return YES;
}

@end
