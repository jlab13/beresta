#import "Sync/BRSOnboardingWindowController.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <beresta/beresta.h>

#import "Core/BRSKeychain.h"
#import "Core/BRSLibrary.h"
#import "Sync/BRSPairing.h"
#import "Sync/BRSSyncSettings.h"
#import "Sync/BRSSyncUI.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)

static const CGFloat textWidth = 460;


// a QR image dropped or pasted: the image view tells its action
@interface BRSCodeDropView : NSImageView
@end

@implementation BRSCodeDropView

- (instancetype)init {
	if ((self = [super initWithFrame:NSMakeRect(0, 0, 96, 96)])) {
		self.editable			= YES;
		self.imageFrameStyle	= NSImageFrameGrayBezel;
		self.imageScaling		= NSImageScaleProportionallyUpOrDown;
		self.allowsCutCopyPaste = YES;
		[self showPlaceholder];
		[self.widthAnchor constraintEqualToConstant:96].active	= YES;
		[self.heightAnchor constraintEqualToConstant:96].active = YES;
		[self setAccessibilityLabel:T(@"Drop an image of the QR code here")];
	}
	return self;
}

- (void)showPlaceholder {
	NSImage *ph = [NSImage imageWithSystemSymbolName:@"qrcode.viewfinder" accessibilityDescription:nil];
	self.image	= [ph imageWithSymbolConfiguration:[NSImageSymbolConfiguration configurationWithPointSize:40 weight:NSFontWeightLight]];
	self.contentTintColor = NSColor.tertiaryLabelColor;
}

@end


@interface BRSOnboardingWindowController () <NSWindowDelegate, NSTextFieldDelegate>
@end

@implementation BRSOnboardingWindowController {
	void (^_completion)(NSData *);
	BOOL _done;
	NSData *_newKey;  // "Create": made once, so the key the user saved stays the key
	NSData *_joinKey; // "Join": the key of the code typed or dropped

	/* create */
	NSButton *_savedCheck, *_createContinue;
	BRSStorageForm *_createForm;
	NSTextField *_createProblem;

	/* join */
	NSTextField *_code;
	BRSCodeDropView *_drop;
	NSImageView *_codeIcon;
	NSTextField *_codeStatus;
	NSView *_storageSection;
	BRSStorageForm *_joinForm;
	NSTextField *_joinProblem;
	NSButton *_joinButton;
}

static BRSOnboardingWindowController *running;

+ (void)runWithCompletion:(void (^)(NSData *))completion {
	running = [[self alloc] initWithCompletion:completion];
	[running showWindow:nil];
	[running.window center];
	[NSApp activate];
}

- (instancetype)initWithCompletion:(void (^)(NSData *))completion {
	NSWindow *w =
			[[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 520, 400)
										styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable
										  backing:NSBackingStoreBuffered
											defer:YES];
	if (!(self = [super initWithWindow:w]))
		return nil;
	_completion			 = [completion copy];
	w.title				 = T(@"Welcome to Beresta");
	w.releasedWhenClosed = NO;
	w.delegate			 = self;
	[self showWelcome];
	return self;
}

// closing the window gives up: the app quits
- (void)windowWillClose:(NSNotification *)note {
	[self finishWithKey:nil];
}

- (void)finishWithKey:(NSData *)key {
	if (_done)
		return;
	_done = YES;
	// this object goes with `running`: keep it for the rest of the call
	BRSOnboardingWindowController *me = self;
	void (^completion)(NSData *)	  = _completion;
	_completion						  = nil;
	me.window.delegate				  = nil;
	[me.window orderOut:nil];
	running = nil;
	completion(key);
}

- (void)showPage:(NSView *)content {
	NSView *root									  = [[NSView alloc] init];
	content.translatesAutoresizingMaskIntoConstraints = NO;
	[root addSubview:content];
	[NSLayoutConstraint activateConstraints:@[
		[content.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:30],
		[content.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-30],
		[content.topAnchor constraintEqualToAnchor:root.topAnchor constant:26],
		[content.bottomAnchor constraintEqualToAnchor:root.bottomAnchor constant:-22],
	]];
	NSWindow *w		 = self.window;
	const NSRect old = w.frame;
	w.contentView	 = root;
	// the new page's size, the window's top edge where it was
	const NSSize size = root.fittingSize;
	NSRect frame	  = [w frameRectForContentRect:NSMakeRect(0, 0, size.width, size.height)];
	frame.origin	  = NSMakePoint(NSMidX(old) - frame.size.width / 2, NSMaxY(old) - frame.size.height);
	[w setFrame:frame display:YES animate:w.isVisible];
}

static NSStackView *buttons(NSArray<NSButton *> *left, NSArray<NSButton *> *right) {
	NSView *spacer = [[NSView alloc] init];
	[spacer setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationHorizontal];
	NSMutableArray *all = [left mutableCopy];
	[all addObject:spacer];
	[all addObjectsFromArray:right];
	NSStackView *row											 = BRSHStack(all, 8);
	[row.widthAnchor constraintEqualToConstant:textWidth].active = YES;
	return row;
}

static void saveSettings(BRSSyncSettings *s, NSError **error, BOOL *ok) {
	// a library new to this Mac: what an earlier one synced says nothing, the first round is whole
	NSUserDefaults *d = BRSSyncSettings.standardDefaults;
	[d removeObjectForKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastSync"]];
	[d removeObjectForKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastCompact"]];
	*ok = [s saveToDefaults:d secrets:BRSSyncSettings.standardSecrets error:error];
}

// what is wrong with a storage before anything is saved: the fields, then the core's view of
// the URI (a relay's secret does not matter here)
static NSString *storageProblem(BRSSyncSettings *s) {
	if (s.kind == BRSStorageKindNone)
		return nil;
	NSString *problem = [s problem];
	if (problem)
		return problem;
	brs_storage_t *st = NULL;
	const int rc	  = brs_storage_open(s.storageURI.UTF8String, "0000000000000000000000000000000000000000000000000000000000000000", &st);
	brs_storage_free(st);
	return rc < 0 ? T(@"These settings do not make a storage that Beresta can use.") : nil;
}

static void showError(NSWindow *w, NSError *error) {
	NSAlert *alert = [NSAlert alertWithError:error];
	[alert beginSheetModalForWindow:w completionHandler:nil];
}


/* ==== welcome ==== */

- (void)showWelcome {
	NSImageView *icon = [NSImageView imageViewWithImage:NSApp.applicationIconImage ?: [[NSImage alloc] init]];
	[icon.widthAnchor constraintEqualToConstant:72].active	= YES;
	[icon.heightAnchor constraintEqualToConstant:72].active = YES;
	NSTextField *title										= [NSTextField labelWithString:T(@"Welcome to Beresta")];
	title.font												= [NSFont systemFontOfSize:24 weight:NSFontWeightBold];
	NSTextField *sub = BRSWrappingLabel(T(@"Notes that stay yours: encrypted on your devices and synced through a storage that you "
										  @"choose."),
			textWidth, NO);
	sub.alignment	 = NSTextAlignmentCenter;
	sub.textColor	 = NSColor.secondaryLabelColor;

	NSButton *create		= BRSPushButton(T(@"Create a New Library"), self, @selector(showCreate:));
	create.controlSize		= NSControlSizeLarge;
	create.keyEquivalent	= @"\r";
	NSTextField *createNote = BRSWrappingLabel(T(@"Start fresh on this Mac. You will get a recovery key to keep."), 300, YES);
	createNote.alignment	= NSTextAlignmentCenter;
	NSButton *join			= BRSPushButton(T(@"Join an Existing Library"), self, @selector(showJoin:));
	join.controlSize		= NSControlSizeLarge;
	NSTextField *joinNote	= BRSWrappingLabel(T(@"Your notes are already on another device: bring them here with its code or your "
												 @"recovery key."),
			300, YES);
	joinNote.alignment		= NSTextAlignmentCenter;
	[create.widthAnchor constraintEqualToConstant:260].active = YES;
	[join.widthAnchor constraintEqualToConstant:260].active	  = YES;

	NSStackView *stack = BRSVStack(@[ icon, title, sub, create, createNote, join, joinNote ], 8);
	stack.alignment	   = NSLayoutAttributeCenterX;
	[stack setCustomSpacing:14 afterView:title];
	[stack setCustomSpacing:28 afterView:sub];
	[stack setCustomSpacing:22 afterView:createNote];
	[stack.widthAnchor constraintEqualToConstant:textWidth].active = YES;
	[self showPage:stack];
}


/* ==== a new library ==== */

- (void)showCreate:(id)sender {
	if (!_newKey) {
		uint8_t key[BRS_KEY_LEN];
		brs_key_generate(key);
		_newKey = [NSData dataWithBytes:key length:sizeof key];
		memset_s(key, sizeof key, 0, sizeof key);
	}
	NSTextField *text = BRSWrappingLabel(T(@"This key unlocks your notes. Save it now: it adds a device when this Mac is not at hand, and "
										   @"it brings your notes back if this Mac is lost. Beresta has no copy and cannot restore it."),
			textWidth, NO);
	BRSRecoveryKeyView *keyView = [[BRSRecoveryKeyView alloc] initWithRecoveryKey:[BRSPairing recoveryKeyForKey:_newKey]];
	[keyView.widthAnchor constraintEqualToConstant:textWidth].active = YES;
	NSView *warning				  = BRSNoteView(@"exclamationmark.triangle.fill", NSColor.systemOrangeColor,
			T(@"Keep it private: anyone who has it can read your notes. A password manager, or a printout in a safe place, is a good "
			  @"home for it."),
			textWidth);
	_savedCheck					  = [NSButton checkboxWithTitle:T(@"I have saved my recovery key in a safe place")
														 target:self
														 action:@selector(savedChanged:)];
	NSButton *back				  = BRSPushButton(T(@"Back"), self, @selector(back:));
	_createContinue				  = BRSPushButton(T(@"Continue"), self, @selector(createContinue:));
	_createContinue.keyEquivalent = @"\r";
	_createContinue.enabled		  = NO;

	NSStackView *stack = BRSVStack(
			@[ BRSTitleLabel(T(@"Your Recovery Key")), text, keyView, warning, _savedCheck, buttons(@[ back ], @[ _createContinue ]) ], 14);
	[stack setCustomSpacing:20 afterView:_savedCheck];
	[self showPage:stack];
}

- (void)savedChanged:(id)sender {
	_createContinue.enabled = _savedCheck.state == NSControlStateValueOn;
}

- (void)back:(id)sender {
	_joinKey = nil;
	[self showWelcome];
}

// the new library may sync at once; "Not Now" keeps it on this Mac
- (void)createContinue:(id)sender {
	NSTextField *text = BRSWrappingLabel(T(@"Choose where your devices meet. Every device gets the same storage; it keeps only encrypted "
										   @"data. You can do this later in Settings too."),
			textWidth, NO);
	_createForm		  = [[BRSStorageForm alloc] initWithNoneTitle:T(@"Not Now: This Mac Only")];
	_createProblem	  = BRSWrappingLabel(@"", textWidth, NO);
	_createProblem.textColor	= NSColor.systemRedColor;
	_createProblem.hidden		= YES;
	__weak NSTextField *problem = _createProblem;
	_createForm.onChange		= ^{
	  problem.hidden = YES;
	};
	NSButton *back	   = BRSPushButton(T(@"Back"), self, @selector(showCreate:));
	NSButton *done	   = BRSPushButton(T(@"Start Using Beresta"), self, @selector(createDone:));
	done.keyEquivalent = @"\r";
	NSStackView *stack =
			BRSVStack(@[ BRSTitleLabel(T(@"Sync Your Notes")), text, _createForm, _createProblem, buttons(@[ back ], @[ done ]) ], 14);
	[stack setCustomSpacing:20 afterView:_createForm];
	[self showPage:stack];
}

- (void)createDone:(id)sender {
	BRSSyncSettings *s = _createForm.settings;
	NSString *problem  = storageProblem(s);
	if (problem) {
		_createProblem.stringValue = problem;
		_createProblem.hidden	   = NO;
		[_createForm focusFirstEmptyField];
		return;
	}
	NSError *error = nil;
	BOOL ok		   = NO;
	saveSettings(s, &error, &ok);
	if (!ok || ![BRSKeychain saveKey:_newKey error:&error]) {
		showError(self.window, error);
		return;
	}
	[self finishWithKey:_newKey];
}


/* ==== joining a library ==== */

- (void)showJoin:(id)sender {
	NSTextField *text = BRSWrappingLabel(T(@"On a device that has your notes, choose File > Add Another Device…, then drop a screenshot "
										   @"of its QR code here or paste its text. You can also type your recovery key."),
			textWidth, NO);

	_drop					 = [[BRSCodeDropView alloc] init];
	_drop.target			 = self;
	_drop.action			 = @selector(imageDropped:);
	_code					 = [NSTextField textFieldWithString:@""];
	_code.placeholderString	 = T(@"beresta:1:… or XXXXX-XXXXX-…");
	_code.font				 = [NSFont monospacedSystemFontOfSize:NSFont.smallSystemFontSize weight:NSFontWeightRegular];
	_code.usesSingleLineMode = NO;
	_code.cell.wraps		 = YES;
	_code.cell.scrollable	 = NO;
	_code.delegate			 = self;
	[_code.widthAnchor constraintEqualToConstant:textWidth - 96 - 12].active = YES;
	[_code.heightAnchor constraintEqualToConstant:56].active				 = YES;
	NSButton *choose	 = BRSPushButton(T(@"Choose Image…"), self, @selector(chooseImage:));
	NSStackView *right	 = BRSVStack(@[ _code, choose ], 8);
	NSStackView *codeRow = BRSHStack(@[ _drop, right ], 12);
	codeRow.alignment	 = NSLayoutAttributeTop;

	_codeIcon			   = [[NSImageView alloc] init];
	_codeStatus			   = BRSWrappingLabel(@"", textWidth - 24, NO);
	NSStackView *statusRow = BRSHStack(@[ _codeIcon, _codeStatus ], 6);
	statusRow.alignment	   = NSLayoutAttributeFirstBaseline;

	NSTextField *storageTitle				   = BRSLabel(T(@"Storage"));
	storageTitle.font						   = [NSFont systemFontOfSize:NSFont.systemFontSize weight:NSFontWeightSemibold];
	_joinForm								   = [[BRSStorageForm alloc] initWithNoneTitle:T(@"None: Set Up Later")];
	__weak BRSOnboardingWindowController *weak = self;
	_joinForm.onChange						   = ^{
	  BRSOnboardingWindowController *me = weak;
	  if (me)
		  me->_joinProblem.hidden = YES;
	};
	_joinProblem		   = BRSWrappingLabel(@"", textWidth, NO);
	_joinProblem.textColor = NSColor.systemRedColor;
	_joinProblem.hidden	   = YES;
	_storageSection		   = BRSVStack(@[ storageTitle, _joinForm, _joinProblem ], 10);
	_storageSection.hidden = YES;

	NSButton *back			  = BRSPushButton(T(@"Back"), self, @selector(back:));
	_joinButton				  = BRSPushButton(T(@"Join"), self, @selector(join:));
	_joinButton.keyEquivalent = @"\r";
	_joinButton.enabled		  = NO;

	NSStackView *stack = BRSVStack(
			@[
				BRSTitleLabel(T(@"Join an Existing Library")), text, codeRow, statusRow, _storageSection,
				buttons(@[ back ], @[ _joinButton ])
			],
			14);
	[stack setCustomSpacing:20 afterView:_storageSection];
	[self setCodeStatus:nil error:NO];
	[self showPage:stack];
	[self.window makeFirstResponder:_code];
}

- (void)setCodeStatus:(NSString *)text error:(BOOL)error {
	_codeStatus.stringValue	   = text ?: @"";
	_codeIcon.hidden		   = !text;
	_codeIcon.image			   = [NSImage imageWithSystemSymbolName:error ? @"exclamationmark.triangle.fill" : @"checkmark.circle.fill"
										   accessibilityDescription:nil];
	_codeIcon.contentTintColor = error ? NSColor.systemOrangeColor : NSColor.systemGreenColor;
}

- (void)controlTextDidChange:(NSNotification *)note {
	if (note.object == _code)
		[self codeChanged];
}

- (void)codeChanged {
	NSString *text = [_code.stringValue stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
	const BOOL had = _joinKey != nil;
	_joinKey	   = nil;
	if (!text.length) {
		[self setCodeStatus:nil error:NO];
		[self updateJoin:had];
		return;
	}
	NSString *uri  = nil;
	NSError *error = nil;
	_joinKey	   = [BRSPairing keyFromText:text storageURI:&uri error:&error];
	if (!_joinKey) {
		[self setCodeStatus:error.localizedDescription error:YES];
		[self updateJoin:had];
		return;
	}
	if (uri.length) {
		// a pairing text: the storage comes with it, only credentials are typed here
		BRSSyncSettings *s = [BRSSyncSettings settingsWithURI:uri];
		if (s) {
			_joinForm.settings	 = s;
			_joinForm.kindLocked = YES;
			[self setCodeStatus:s.needsCredentials
										? T(@"The code is right. Type the storage's credentials below: they never travel in the code.")
										: T(@"The code is right. Its storage is filled in below.")
						  error:NO];
		} else {
			_joinForm.kindLocked = NO;
			[self setCodeStatus:T(@"The key is right, but this version of Beresta does not know the code's storage. Choose one below.")
						  error:YES];
		}
	} else if (uri) {
		_joinForm.kindLocked = NO;
		[self setCodeStatus:T(@"The code is right. The other device does not sync yet: choose the storage below, or set it up later.")
					  error:NO];
	} else {
		_joinForm.kindLocked = NO;
		[self setCodeStatus:T(@"The recovery key is right. Choose the storage where your notes are.") error:NO];
	}
	[self updateJoin:had];
	if (_joinForm.settings.needsCredentials)
		[_joinForm focusCredentials];
}

- (void)updateJoin:(BOOL)had {
	const BOOL has		   = _joinKey != nil;
	_joinButton.enabled	   = has;
	_storageSection.hidden = !has;
	if (has != had) {
		// the page grows or shrinks with the storage's form
		NSView *root	  = self.window.contentView;
		const NSSize size = root.fittingSize;
		const NSRect old  = self.window.frame;
		NSRect frame	  = [self.window frameRectForContentRect:NSMakeRect(0, 0, size.width, size.height)];
		frame.origin	  = NSMakePoint(old.origin.x, NSMaxY(old) - frame.size.height);
		[self.window setFrame:frame display:YES animate:YES];
	}
}

- (void)useImage:(NSImage *)image {
	NSString *text = image ? [BRSPairing textOfQRCodeInImage:image] : nil;
	if (!text) {
		[self setCodeStatus:T(@"No QR code was found in this image. Try a sharper screenshot, or paste the text.") error:YES];
		return;
	}
	_code.stringValue = text;
	[self codeChanged];
}

- (void)imageDropped:(id)sender {
	NSImage *image		   = _drop.image;
	_drop.contentTintColor = nil;
	[self useImage:image];
}

- (void)chooseImage:(id)sender {
	NSOpenPanel *panel		  = [NSOpenPanel openPanel];
	panel.allowedContentTypes = @[ UTTypeImage ];
	panel.message			  = T(@"Choose a screenshot or a photo of the QR code.");
	[panel beginSheetModalForWindow:self.window
				  completionHandler:^(NSModalResponse r) {
					if (r != NSModalResponseOK || !panel.URL)
						return;
					NSImage *image = [[NSImage alloc] initWithContentsOfURL:panel.URL];
					if (image) {
						self->_drop.image			 = image;
						self->_drop.contentTintColor = nil;
					}
					[self useImage:image];
				  }];
}

- (void)join:(id)sender {
	if (!_joinKey)
		return;
	BRSSyncSettings *s = _joinForm.settings;
	NSString *problem  = storageProblem(s);
	if (problem) {
		_joinProblem.stringValue = problem;
		_joinProblem.hidden		 = NO;
		[_joinForm focusFirstEmptyField];
		[self updateJoin:NO];
		return;
	}
	NSError *error = nil;
	BOOL ok		   = NO;
	saveSettings(s, &error, &ok);
	if (!ok || ![BRSKeychain saveKey:_joinKey error:&error]) {
		showError(self.window, error);
		return;
	}
	// the controller's first round (a whole one) brings the library
	[self finishWithKey:_joinKey];
}

@end
