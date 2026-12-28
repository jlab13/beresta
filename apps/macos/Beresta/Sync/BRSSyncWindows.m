#import "Sync/BRSSyncWindows.h"

#import "Sync/BRSPairing.h"
#import "Sync/BRSSyncStatusView.h"
#import "Sync/BRSSyncUI.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)

// the width of the text in the windows
static const CGFloat textWidth = 440;


// a window around a view, with margins; closes with Escape and ⌘W
static NSWindow *makeWindow(NSString *title, NSView *content) {
	NSWindow *w			 = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 480, 300)
													   styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
														 backing:NSBackingStoreBuffered
														   defer:YES];
	w.title				 = title;
	w.releasedWhenClosed = NO;
	NSView *root		 = [[NSView alloc] init];
	content.translatesAutoresizingMaskIntoConstraints = NO;
	[root addSubview:content];
	[NSLayoutConstraint activateConstraints:@[
		[content.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:24],
		[content.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-24],
		[content.topAnchor constraintEqualToAnchor:root.topAnchor constant:20],
		[content.bottomAnchor constraintEqualToAnchor:root.bottomAnchor constant:-20],
	]];
	w.contentView = root;
	[w setContentSize:root.fittingSize];
	[w center];
	return w;
}

// a row of buttons on the right
static NSStackView *buttonRow(NSArray<NSButton *> *buttons) {
	NSView *spacer = [[NSView alloc] init];
	[spacer setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
	NSStackView *row											 = BRSHStack([@[ spacer ] arrayByAddingObjectsFromArray:buttons], 8);
	[row.widthAnchor constraintEqualToConstant:textWidth].active = YES;
	return row;
}


/* ==== Settings: the Sync pane ==== */

@interface BRSSyncPaneController : NSViewController
- (instancetype)initWithSync:(BRSSyncController *)sync;
@property(readonly) BRSSyncController *sync;
@end

@implementation BRSSyncPaneController {
	BRSStorageForm *_form;
	NSImageView *_icon;
	NSProgressIndicator *_spinner;
	NSTextField *_status;
	NSButton *_save, *_off;
	BOOL _checking; // Check and Save: the round that follows tells how it went
	NSString *_problem;
	id _observer;
	NSTimer *_tick;
}

- (instancetype)initWithSync:(BRSSyncController *)sync {
	if ((self = [super initWithNibName:nil bundle:nil])) {
		_sync	   = sync;
		self.title = T(@"Sync");
	}
	return self;
}

- (void)dealloc {
	if (_observer)
		[NSNotificationCenter.defaultCenter removeObserver:_observer];
	[_tick invalidate];
}

- (void)loadView {
	NSTextField *intro = BRSWrappingLabel(T(@"Beresta encrypts the notes on this Mac and keeps them in a storage that your devices share. "
											@"You choose the storage; it never sees what your notes say."),
			textWidth, YES);
	_form			   = [[BRSStorageForm alloc] initWithNoneTitle:T(@"Off")];
	__weak BRSSyncPaneController *weak = self;
	_form.onChange					   = ^{
	  [weak formChanged];
	};

	_spinner					  = [[NSProgressIndicator alloc] init];
	_spinner.style				  = NSProgressIndicatorStyleSpinning;
	_spinner.controlSize		  = NSControlSizeSmall;
	_spinner.displayedWhenStopped = NO;
	_icon						  = [[NSImageView alloc] init];
	_icon.symbolConfiguration	  = [NSImageSymbolConfiguration configurationWithPointSize:14 weight:NSFontWeightRegular];
	_status						  = BRSWrappingLabel(@"", textWidth - 30, NO);
	_status.selectable			  = YES;
	NSStackView *statusRow		  = BRSHStack(@[ _spinner, _icon, _status ], 6);
	statusRow.alignment			  = NSLayoutAttributeFirstBaseline;

	_off				= BRSPushButton(T(@"Turn Off Sync"), self, @selector(turnOff:));
	_save				= BRSPushButton(T(@"Check and Save"), self, @selector(checkAndSave:));
	_save.keyEquivalent = @"\r";
	NSView *spacer		= [[NSView alloc] init];
	[spacer setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
	NSStackView *buttons											 = BRSHStack(@[ _off, spacer, _save ], 8);
	[buttons.widthAnchor constraintEqualToConstant:textWidth].active = YES;

	NSBox *line													  = [[NSBox alloc] init];
	line.boxType												  = NSBoxSeparator;
	[line.widthAnchor constraintEqualToConstant:textWidth].active = YES;

	NSStackView *stack = BRSVStack(@[ intro, _form, line, statusRow, buttons ], 14);
	[stack setCustomSpacing:20 afterView:_form];
	stack.edgeInsets = NSEdgeInsetsMake(20, 28, 20, 28);
	self.view		 = stack;
}

- (void)viewWillAppear {
	[super viewWillAppear];
	_form.settings = _sync.settings;
	_problem	   = nil;
	if (!_observer) {
		__weak BRSSyncPaneController *weak = self;
		_observer						   = [NSNotificationCenter.defaultCenter addObserverForName:BRSSyncStatusDidChangeNotification
																							 object:_sync
																							  queue:nil
																						 usingBlock:^(NSNotification *n) {
																  [weak syncChanged];
																						 }];
		_tick							   = [NSTimer scheduledTimerWithTimeInterval:30
																			 repeats:YES
																			   block:^(NSTimer *t) {
													[weak update];
																			   }];
	}
	[self update];
}

- (void)viewDidAppear {
	[super viewDidAppear];
	// credentials refused: straight to the field that needs them
	if (_sync.status == BRSSyncStatusFailed && _sync.lastError.code == BRS_ERR_AUTH)
		[_form focusCredentials];
}

- (void)formChanged {
	_problem = nil;
	[self update];
}

- (void)syncChanged {
	if (_checking && _sync.status != BRSSyncStatusRunning) {
		_checking = NO;
		if (_sync.status == BRSSyncStatusFailed && _sync.lastError.code == BRS_ERR_AUTH)
			[_form focusCredentials];
	}
	[self update];
}

- (void)update {
	if (!_status)
		return;
	BRSSyncController *sync = _sync;
	NSColor *tint			= nil;
	NSString *text;
	NSString *symbol = BRSSyncStatusSymbol(sync, &tint);
	if (_problem) {
		text   = _problem;
		symbol = @"exclamationmark.triangle.fill";
		tint   = NSColor.systemOrangeColor;
	} else {
		NSString *where = sync.settings.summary;
		switch (sync.status) {
		case BRSSyncStatusOff:
			text = T(@"Sync is off: the notes are on this Mac only.");
			break;
		case BRSSyncStatusRunning:
			text = [NSString stringWithFormat:_checking ? T(@"Checking %@…") : T(@"Syncing with %@…"), where];
			break;
		case BRSSyncStatusIdle:
			text = sync.lastSync ? [NSString stringWithFormat:T(@"%@. Synced %@."), where, BRSSyncRelativeDate(sync.lastSync)] : where;
			tint = NSColor.systemGreenColor;
			break;
		case BRSSyncStatusFailed:
			text = sync.lastError.localizedDescription ?: T(@"Sync failed.");
			if (sync.lastError.code == BRS_ERR_NET && sync.lastSync)
				text = [text stringByAppendingFormat:@" %@",
						[NSString stringWithFormat:T(@"Last synced %@."), BRSSyncRelativeDate(sync.lastSync)]];
			break;
		}
	}
	_status.stringValue	   = text;
	_icon.image			   = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:nil];
	_icon.contentTintColor = tint;
	const BOOL running	   = sync.status == BRSSyncStatusRunning;
	_icon.hidden		   = running;
	if (running)
		[_spinner startAnimation:nil];
	else
		[_spinner stopAnimation:nil];
	_off.enabled = sync.status != BRSSyncStatusOff;
}

- (void)checkAndSave:(id)sender {
	[self.view.window makeFirstResponder:nil];
	BRSSyncSettings *s = _form.settings;
	if (s.kind == BRSStorageKindNone) {
		[self turnOff:sender];
		return;
	}
	_problem = [s problem];
	if (_problem) {
		[self update];
		[_form focusFirstEmptyField];
		return;
	}
	NSError *error = nil;
	_checking	   = YES;
	if (![_sync applySettings:s error:&error]) {
		_checking = NO;
		_problem  = error.localizedDescription;
	}
	_form.settings = _sync.settings;
	[self update];
}

- (void)turnOff:(id)sender {
	BRSSyncSettings *s = _sync.settings;
	s.kind			   = BRSStorageKindNone;
	NSError *error	   = nil;
	_checking		   = NO;
	_problem		   = [_sync applySettings:s error:&error] ? nil : error.localizedDescription;
	_form.settings	   = _sync.settings;
	[self update];
}

@end


/* ==== the recovery key ==== */

static NSView *recoveryKeyContent(NSData *key, NSArray<NSButton *> *buttons) {
	NSImageView *icon = [NSImageView imageViewWithImage:[NSImage imageWithSystemSymbolName:@"key.fill" accessibilityDescription:nil]];
	icon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:22 weight:NSFontWeightRegular];
	icon.contentTintColor	 = NSColor.controlAccentColor;
	NSStackView *title		 = BRSHStack(@[ icon, BRSTitleLabel(T(@"Recovery Key")) ], 10);
	NSTextField *text		 = BRSWrappingLabel(T(@"With this key your notes open on a new device, or on this Mac again if it is lost or "
												  @"replaced. Beresta has no copy of it and cannot restore it for you."),
			textWidth, NO);
	BRSRecoveryKeyView *keyView = [[BRSRecoveryKeyView alloc] initWithRecoveryKey:[BRSPairing recoveryKeyForKey:key]];
	[keyView.widthAnchor constraintEqualToConstant:textWidth].active = YES;
	NSView *warning	   = BRSNoteView(@"exclamationmark.triangle.fill", NSColor.systemOrangeColor,
			T(@"Keep it safe and private: anyone who has it can read your notes. A password manager, or a printout in a safe place, "
			  @"is a good home for it."),
			textWidth);
	NSStackView *stack = BRSVStack(@[ title, text, keyView, warning, buttonRow(buttons) ], 14);
	[stack setCustomSpacing:20 afterView:warning];
	return stack;
}


/* ==== adding a device ==== */

static NSView *pairingContent(NSData *key, BRSSyncSettings *settings, NSArray<NSButton *> *buttons, NSButton *copy, NSString **outText) {
	NSString *text = [BRSPairing pairingTextForKey:key storageURI:settings.publicURI];
	*outText	   = text;

	NSTextField *intro = BRSWrappingLabel(T(@"On the new Mac, open Beresta and choose “Join an Existing Library”. Drop a screenshot of "
											@"this code there, or copy the text below and paste it."),
			textWidth, NO);

	NSImage *code	= [BRSPairing QRCodeForText:text size:220] ?: [[NSImage alloc] init];
	NSImageView *qr = [NSImageView imageViewWithImage:code];
	qr.imageScaling = NSImageScaleNone; // whole pixels per module: no smoothing
	[qr setAccessibilityLabel:T(@"QR code for adding a device")];
	NSBox *qrBox			 = [[NSBox alloc] init];
	qrBox.boxType			 = NSBoxCustom;
	qrBox.titlePosition		 = NSNoTitle;
	qrBox.cornerRadius		 = 10;
	qrBox.borderColor		 = NSColor.separatorColor;
	qrBox.fillColor			 = NSColor.whiteColor; // a QR code wants a light quiet zone in Dark Mode too
	qrBox.contentViewMargins = NSMakeSize(14, 14);
	qrBox.contentView		 = qr;
	// the size said outright: a box does not always take it from its content, and one without a height
	// leaves the code lying over the text
	const CGFloat quiet = 2 * qrBox.contentViewMargins.width;
	[NSLayoutConstraint activateConstraints:@[
		[qrBox.widthAnchor constraintEqualToConstant:code.size.width + quiet],
		[qrBox.heightAnchor constraintEqualToConstant:code.size.height + quiet],
	]];

	NSTextField *field			  = [NSTextField wrappingLabelWithString:text];
	field.font					  = [NSFont monospacedSystemFontOfSize:NSFont.smallSystemFontSize weight:NSFontWeightRegular];
	field.selectable			  = YES;
	field.preferredMaxLayoutWidth = textWidth - copy.intrinsicContentSize.width - 10;
	[field.widthAnchor constraintEqualToConstant:field.preferredMaxLayoutWidth].active = YES;
	NSStackView *textRow															   = BRSHStack(@[ field, copy ], 10);
	textRow.alignment																   = NSLayoutAttributeTop;

	NSMutableArray *views = [NSMutableArray arrayWithObjects:BRSTitleLabel(T(@"Add Another Device")), intro, qrBox, textRow, nil];
	switch (settings.kind) {
	case BRSStorageKindNone:
		[views addObject:BRSNoteView(@"info.circle", NSColor.secondaryLabelColor,
								 T(@"Sync is off, so the code carries only the key. Set up the same storage on both devices to sync them."),
								 textWidth)];
		break;
	case BRSStorageKindFolder:
		[views addObject:BRSNoteView(@"info.circle", NSColor.secondaryLabelColor,
								 T(@"The new device needs the same folder, kept in sync by iCloud Drive, Dropbox or Syncthing. If its path "
								   @"there differs, choose it when joining."),
								 textWidth)];
		break;
	case BRSStorageKindS3:
		[views addObject:BRSNoteView(@"info.circle", NSColor.secondaryLabelColor,
								 T(@"The S3 access keys are not in the code: type them on the new device."), textWidth)];
		break;
	case BRSStorageKindWebDAV:
		[views addObject:BRSNoteView(@"info.circle", NSColor.secondaryLabelColor,
								 T(@"The WebDAV user and password are not in the code: type them on the new device."), textWidth)];
		break;
	case BRSStorageKindRelay:
		break;
	}
	NSView *warning = BRSNoteView(@"exclamationmark.triangle.fill", NSColor.systemOrangeColor,
			T(@"The code holds the key to your notes: show it only to your own devices, and don't send it through apps you don't trust."),
			textWidth);
	[views addObject:warning];
	[views addObject:buttonRow(buttons)];
	NSStackView *stack = BRSVStack(views, 14);
	[stack setCustomSpacing:20 afterView:warning];
	return stack;
}


/* ==== the windows ==== */

@implementation BRSSyncWindows

static NSWindowController *settingsWindow, *recoveryWindow, *pairingWindow;
static BRSSyncController *settingsSync;
static NSString *pairingText;

+ (void)showSettingsWithLibrary:(BRSLibrary *)library sync:(BRSSyncController *)sync {
	if (!settingsWindow || settingsSync != sync) {
		[settingsWindow close];
		BRSSyncPaneController *pane = [[BRSSyncPaneController alloc] initWithSync:sync];
		NSTabViewController *tabs	= [[NSTabViewController alloc] init];
		tabs.tabStyle				= NSTabViewControllerTabStyleToolbar;
		NSTabViewItem *item			= [NSTabViewItem tabViewItemWithViewController:pane];
		item.label					= T(@"Sync");
		item.image = [NSImage imageWithSystemSymbolName:@"arrow.triangle.2.circlepath.icloud" accessibilityDescription:nil];
		[tabs addTabViewItem:item];
		NSWindow *w			 = [NSWindow windowWithContentViewController:tabs];
		w.styleMask			 = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable;
		w.toolbarStyle		 = NSWindowToolbarStylePreference;
		w.title				 = T(@"Sync");
		w.releasedWhenClosed = NO;
		w.frameAutosaveName	 = @"BRSSettings";
		settingsWindow		 = [[NSWindowController alloc] initWithWindow:w];
		settingsSync		 = sync;
		if (![w setFrameUsingName:@"BRSSettings"])
			[w center];
	}
	[settingsWindow showWindow:nil];
	[settingsWindow.window makeKeyAndOrderFront:nil];
}

+ (void)showRecoveryKeyWithLibrary:(BRSLibrary *)library {
	[recoveryWindow close];
	NSButton *done	   = BRSPushButton(T(@"Done"), self, @selector(closeRecoveryKey:));
	done.keyEquivalent = @"\r";
	NSWindow *w		   = makeWindow(T(@"Recovery Key"), recoveryKeyContent(library.key, @[ done ]));
	recoveryWindow	   = [[NSWindowController alloc] initWithWindow:w];
	[recoveryWindow showWindow:nil];
}

+ (void)closeRecoveryKey:(id)sender {
	[recoveryWindow close];
	recoveryWindow = nil;
}

+ (void)showPairingWithLibrary:(BRSLibrary *)library sync:(BRSSyncController *)sync {
	[pairingWindow close];
	NSButton *done	   = BRSPushButton(T(@"Done"), self, @selector(closePairing:));
	done.keyEquivalent = @"\r";
	NSButton *copy	   = BRSPushButton(T(@"Copy"), self, @selector(copyPairing:));
	copy.image		   = [NSImage imageWithSystemSymbolName:@"doc.on.doc" accessibilityDescription:nil];
	copy.imagePosition = NSImageLeading;
	NSString *text	   = nil;
	BRSSyncSettings *s = sync ? sync.settings : [[BRSSyncSettings alloc] init];
	NSWindow *w		   = makeWindow(T(@"Add Another Device"), pairingContent(library.key, s, @[ done ], copy, &text));
	pairingText		   = text;
	pairingWindow	   = [[NSWindowController alloc] initWithWindow:w];
	[pairingWindow showWindow:nil];
}

+ (void)copyPairing:(NSButton *)sender {
	[NSPasteboard.generalPasteboard clearContents];
	[NSPasteboard.generalPasteboard setString:pairingText ?: @"" forType:NSPasteboardTypeString];
	sender.title = T(@"Copied");
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
	  sender.title = T(@"Copy");
	});
}

+ (void)closePairing:(id)sender {
	[pairingWindow close];
	pairingWindow = nil;
	pairingText	  = nil;
}

@end
