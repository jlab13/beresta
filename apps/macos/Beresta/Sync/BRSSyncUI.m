#import "Sync/BRSSyncUI.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)

// the width of a field of the form
static const CGFloat fieldWidth = 300;


/* ==== labels ==== */

NSTextField *BRSLabel(NSString *text) { return [NSTextField labelWithString:text]; }

NSTextField *BRSWrappingLabel(NSString *text, CGFloat width, BOOL secondary) {
	NSTextField *l			  = [NSTextField wrappingLabelWithString:text];
	l.preferredMaxLayoutWidth = width;
	l.selectable			  = NO;
	if (secondary) {
		l.textColor = NSColor.secondaryLabelColor;
		l.font		= [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
	}
	[l.widthAnchor constraintEqualToConstant:width].active = YES;
	return l;
}

NSTextField *BRSTitleLabel(NSString *text) {
	NSTextField *l = [NSTextField labelWithString:text];
	l.font		   = [NSFont systemFontOfSize:17 weight:NSFontWeightSemibold];
	return l;
}

NSView *BRSNoteView(NSString *symbol, NSColor *tint, NSString *text, CGFloat width) {
	NSImageView *icon		 = [NSImageView imageViewWithImage:[NSImage imageWithSystemSymbolName:symbol accessibilityDescription:nil]];
	icon.contentTintColor	 = tint;
	icon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:15 weight:NSFontWeightRegular];
	[icon setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
	NSTextField *label = BRSWrappingLabel(text, width - 26, NO);
	NSStackView *row   = BRSHStack(@[ icon, label ], 8);
	row.alignment	   = NSLayoutAttributeTop;
	return row;
}

NSButton *BRSPushButton(NSString *title, id target, SEL action) { return [NSButton buttonWithTitle:title target:target action:action]; }

NSStackView *BRSVStack(NSArray<NSView *> *views, CGFloat spacing) {
	NSStackView *s = [NSStackView stackViewWithViews:views];
	s.orientation  = NSUserInterfaceLayoutOrientationVertical;
	s.alignment	   = NSLayoutAttributeLeading;
	s.spacing	   = spacing;
	return s;
}

NSStackView *BRSHStack(NSArray<NSView *> *views, CGFloat spacing) {
	NSStackView *s = [NSStackView stackViewWithViews:views];
	s.orientation  = NSUserInterfaceLayoutOrientationHorizontal;
	s.alignment	   = NSLayoutAttributeCenterY;
	s.spacing	   = spacing;
	return s;
}


/* ==== the recovery key ==== */

@implementation BRSRecoveryKeyView {
	NSButton *_copy;
}

// two lines of groups: the key fits a narrow window, and a line break is ignored when it is
// typed or pasted back (brs_key_from_recovery)
static NSString *twoLines(NSString *key) {
	NSArray<NSString *> *groups = [key componentsSeparatedByString:@"-"];
	if (groups.count < 4)
		return key;
	const NSUInteger half = (groups.count + 1) / 2;
	return [NSString stringWithFormat:@"%@-\n%@", [[groups subarrayWithRange:NSMakeRange(0, half)] componentsJoinedByString:@"-"],
			[[groups subarrayWithRange:NSMakeRange(half, groups.count - half)] componentsJoinedByString:@"-"]];
}

- (instancetype)initWithRecoveryKey:(NSString *)text {
	if (!(self = [super initWithFrame:NSZeroRect]))
		return nil;
	_recoveryKey = [text copy];

	// a plain label shows its first line only: a wrapping one as wide as the longer line
	NSString *lines	 = twoLines(text);
	NSTextField *key = [NSTextField wrappingLabelWithString:lines];
	key.font		 = [NSFont monospacedSystemFontOfSize:15 weight:NSFontWeightMedium];
	key.selectable	 = YES;
	key.alignment	 = NSTextAlignmentCenter;
	CGFloat width	 = 0;
	for (NSString *line in [lines componentsSeparatedByString:@"\n"])
		width = MAX(width, [line sizeWithAttributes:@{NSFontAttributeName : key.font}].width);
	key.preferredMaxLayoutWidth = ceil(width) + 8;
	[key setAccessibilityLabel:T(@"Recovery key")];

	NSBox *box		  = [[NSBox alloc] init];
	box.boxType		  = NSBoxCustom;
	box.cornerRadius  = 8;
	box.borderColor	  = NSColor.separatorColor;
	box.fillColor	  = NSColor.textBackgroundColor;
	box.titlePosition = NSNoTitle;
	// a box takes no size from its content: the key holds it open
	key.translatesAutoresizingMaskIntoConstraints = NO;
	[box.contentView addSubview:key];
	[NSLayoutConstraint activateConstraints:@[
		[key.topAnchor constraintEqualToAnchor:box.topAnchor constant:12],
		[key.bottomAnchor constraintEqualToAnchor:box.bottomAnchor constant:-12],
		[key.centerXAnchor constraintEqualToAnchor:box.centerXAnchor],
		[key.leadingAnchor constraintGreaterThanOrEqualToAnchor:box.leadingAnchor constant:16],
	]];

	_copy				= BRSPushButton(T(@"Copy"), self, @selector(copyKey:));
	_copy.image			= [NSImage imageWithSystemSymbolName:@"doc.on.doc" accessibilityDescription:nil];
	_copy.imagePosition = NSImageLeading;
	NSButton *save		= BRSPushButton(T(@"Save to File…"), self, @selector(saveKey:));
	save.image			= [NSImage imageWithSystemSymbolName:@"square.and.arrow.down" accessibilityDescription:nil];
	save.imagePosition	= NSImageLeading;

	NSStackView *stack								= BRSVStack(@[ box, BRSHStack(@[ _copy, save ], 8) ], 10);
	stack.alignment									= NSLayoutAttributeCenterX;
	stack.translatesAutoresizingMaskIntoConstraints = NO;
	[self addSubview:stack];
	[NSLayoutConstraint activateConstraints:@[
		[stack.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
		[stack.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
		[stack.topAnchor constraintEqualToAnchor:self.topAnchor],
		[stack.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
		[box.widthAnchor constraintEqualToAnchor:stack.widthAnchor],
	]];
	return self;
}

- (void)copyKey:(id)sender {
	[NSPasteboard.generalPasteboard clearContents];
	[NSPasteboard.generalPasteboard setString:_recoveryKey forType:NSPasteboardTypeString];
	_copy.title				= T(@"Copied");
	__weak NSButton *button = _copy;
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
	  button.title = T(@"Copy");
	});
	if (_onExport)
		_onExport();
}

- (void)saveKey:(id)sender {
	NSSavePanel *panel		   = [NSSavePanel savePanel];
	panel.nameFieldStringValue = T(@"Beresta Recovery Key.txt");
	panel.allowedContentTypes  = @[ UTTypePlainText ];
	panel.canCreateDirectories = YES;
	NSString *text = [NSString stringWithFormat:T(@"Beresta recovery key\n\n%@\n\nWith this key your notes open on a new device. "
												  @"Keep it private: anyone who has it can read your notes.\n"),
			_recoveryKey];
	void (^write)(NSModalResponse) = ^(NSModalResponse r) {
	  if (r != NSModalResponseOK || !panel.URL)
		  return;
	  NSError *error = nil;
	  if (![text writeToURL:panel.URL atomically:YES encoding:NSUTF8StringEncoding error:&error]) {
		  [[NSAlert alertWithError:error] runModal];
		  return;
	  }
	  // only the user may read it
	  [NSFileManager.defaultManager setAttributes:@{NSFilePosixPermissions : @0600} ofItemAtPath:panel.URL.path error:NULL];
	  if (self.onExport)
		  self.onExport();
	};
	if (self.window)
		[panel beginSheetModalForWindow:self.window completionHandler:write];
	else
		write([panel runModal]);
}

@end


/* ==== the form of a storage ==== */

@interface BRSStorageForm () <NSTextFieldDelegate>
@end

@implementation BRSStorageForm {
	BRSSyncSettings *_base;
	NSPopUpButton *_kind;
	NSGridView *_grid;
	NSTextField *_folder;
	NSTextField *_bucket, *_prefix, *_endpoint, *_region, *_access;
	NSSecureTextField *_secret;
	NSTextField *_davURL, *_davUser;
	NSSecureTextField *_davPassword;
	NSTextField *_relayHost;
	NSButton *_insecure;
	NSTextField *_hint;
	NSMutableDictionary<NSNumber *, NSArray<NSGridRow *> *> *_rows;
	NSMutableDictionary<NSNumber *, NSArray<NSTextField *> *> *_fields;
	NSGridRow *_insecureRow;
}

- (NSTextField *)field:(NSString *)placeholder secure:(BOOL)secure {
	return [self field:placeholder secure:secure width:fieldWidth];
}

- (NSTextField *)field:(NSString *)placeholder secure:(BOOL)secure width:(CGFloat)width {
	NSTextField *f										   = secure ? [[NSSecureTextField alloc] init] : [[NSTextField alloc] init];
	f.placeholderString									   = placeholder;
	f.delegate											   = self;
	f.usesSingleLineMode								   = YES;
	f.lineBreakMode										   = NSLineBreakByTruncatingTail;
	f.cell.scrollable									   = YES;
	f.translatesAutoresizingMaskIntoConstraints			   = NO;
	[f.widthAnchor constraintEqualToConstant:width].active = YES;
	return f;
}

- (NSGridRow *)row:(NSString *)label view:(NSView *)view {
	return [_grid addRowWithViews:@[ BRSLabel(label), view ]];
}

- (instancetype)initWithNoneTitle:(NSString *)noneTitle {
	if (!(self = [super initWithFrame:NSZeroRect]))
		return nil;
	_rows											= [NSMutableDictionary dictionary];
	_fields											= [NSMutableDictionary dictionary];
	_grid											= [NSGridView gridViewWithNumberOfColumns:2 rows:0];
	_grid.rowSpacing								= 8;
	_grid.columnSpacing								= 8;
	_grid.rowAlignment								= NSGridRowAlignmentFirstBaseline;
	_grid.translatesAutoresizingMaskIntoConstraints = NO;

	_kind		   = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
	NSArray *kinds = @[
		@[ @(BRSStorageKindNone), noneTitle ],
		@[ @(BRSStorageKindFolder), T(@"Folder: iCloud Drive, Dropbox, Syncthing") ],
		@[ @(BRSStorageKindS3), T(@"S3-Compatible: R2, B2, MinIO, AWS") ],
		@[ @(BRSStorageKindWebDAV), T(@"WebDAV: Nextcloud, Synology") ],
		@[ @(BRSStorageKindRelay), T(@"Beresta Relay (Cloudflare)") ],
	];
	for (NSArray *k in kinds) {
		[_kind addItemWithTitle:k[1]];
		_kind.lastItem.tag = [k[0] integerValue];
	}
	NSMenuItem *sep = NSMenuItem.separatorItem;
	sep.tag			= -1;
	[[_kind menu] insertItem:sep atIndex:1];
	_kind.target = self;
	_kind.action = @selector(kindChanged:);
	[self row:T(@"Storage:") view:_kind];

	// a folder
	NSButton *choose				 = BRSPushButton(T(@"Choose…"), self, @selector(chooseFolder:));
	_folder							 = [self field:@"~/Library/Mobile Documents/com~apple~CloudDocs/Beresta"
											secure:NO
											 width:fieldWidth - 8 - choose.intrinsicContentSize.width];
	_rows[@(BRSStorageKindFolder)]	 = @[ [self row:T(@"Folder:") view:BRSHStack(@[ _folder, choose ], 8)] ];
	_fields[@(BRSStorageKindFolder)] = @[ _folder ];

	// S3
	_bucket					   = [self field:@"notes" secure:NO];
	_prefix					   = [self field:T(@"optional: beresta") secure:NO];
	_endpoint				   = [self field:T(@"https://<account>.r2.cloudflarestorage.com; empty for AWS") secure:NO];
	_region					   = [self field:T(@"auto (R2), us-east-1 (AWS)") secure:NO];
	_access					   = [self field:@"" secure:NO];
	_secret					   = (NSSecureTextField *)[self field:@"" secure:YES];
	_rows[@(BRSStorageKindS3)] = @[
		[self row:T(@"Bucket:") view:_bucket], [self row:T(@"Prefix:") view:_prefix], [self row:T(@"Endpoint:") view:_endpoint],
		[self row:T(@"Region:") view:_region], [self row:T(@"Access Key ID:") view:_access],
		[self row:T(@"Secret Access Key:") view:_secret]
	];
	_fields[@(BRSStorageKindS3)] = @[ _bucket, _endpoint, _access, _secret ];

	// WebDAV
	_davURL		 = [self field:@"https://cloud.example.com/remote.php/dav/files/me/Beresta" secure:NO];
	_davUser	 = [self field:@"" secure:NO];
	_davPassword = (NSSecureTextField *)[self field:@"" secure:YES];
	_rows[@(BRSStorageKindWebDAV)] =
			@[ [self row:T(@"Server:") view:_davURL], [self row:T(@"User:") view:_davUser], [self row:T(@"Password:") view:_davPassword] ];
	_fields[@(BRSStorageKindWebDAV)] = @[ _davURL, _davUser, _davPassword ];

	// relay
	_relayHost						= [self field:@"beresta-relay.me.workers.dev" secure:NO];
	_rows[@(BRSStorageKindRelay)]	= @[ [self row:T(@"Address:") view:_relayHost] ];
	_fields[@(BRSStorageKindRelay)] = @[ _relayHost ];

	_insecure	 = [NSButton checkboxWithTitle:T(@"Allow an unencrypted connection (a trusted local network only)")
										target:self
										action:@selector(changed:)];
	_insecureRow = [_grid addRowWithViews:@[ [NSGridCell emptyContentView], _insecure ]];

	_hint			= BRSWrappingLabel(@"", 120 + fieldWidth, YES);
	NSGridRow *hint = [_grid addRowWithViews:@[ _hint, [NSGridCell emptyContentView] ]];
	hint.topPadding = 4;
	[hint mergeCellsInRange:NSMakeRange(0, 2)];

	[_grid columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;
	[self addSubview:_grid];
	[NSLayoutConstraint activateConstraints:@[
		[_grid.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
		[_grid.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
		[_grid.topAnchor constraintEqualToAnchor:self.topAnchor],
		[_grid.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
	]];
	self.settings = [[BRSSyncSettings alloc] init];
	return self;
}

- (BRSStorageKind)kind {
	return (BRSStorageKind)_kind.selectedTag;
}

- (void)setKindLocked:(BOOL)locked {
	_kindLocked	  = locked;
	_kind.enabled = !locked;
}

- (void)updateRows {
	const BRSStorageKind kind = self.kind;
	for (NSNumber *k in _rows)
		for (NSGridRow *r in _rows[k])
			r.hidden = k.integerValue != kind;
	_insecureRow.hidden = kind != BRSStorageKindWebDAV && kind != BRSStorageKindRelay;
	switch (kind) {
	case BRSStorageKindNone:
		_hint.stringValue = T(@"Without a storage, the notes stay on this Mac only.");
		break;
	case BRSStorageKindFolder:
		_hint.stringValue = T(@"A folder that another service keeps in sync: iCloud Drive, Dropbox, Syncthing. Every device picks the same "
							  @"folder. Everything Beresta puts there is encrypted.");
		break;
	case BRSStorageKindS3:
		_hint.stringValue =
				T(@"Cloudflare R2, Backblaze B2, MinIO or Amazon S3. Leave Endpoint empty for Amazon. The keys stay in this Mac's "
				  @"Keychain; the storage sees only encrypted data.");
		break;
	case BRSStorageKindWebDAV:
		_hint.stringValue = T(@"Nextcloud, Synology, Koofr or another WebDAV server. The password stays in this Mac's Keychain; the server "
							  @"sees only encrypted data.");
		break;
	case BRSStorageKindRelay:
		_hint.stringValue = T(@"Your own Beresta relay on Cloudflare: changes reach the other devices at once. Its secret comes from the "
							  @"library's key: deploy it with the one `beresta relay-secret` prints.");
		break;
	}
}

- (void)setSettings:(BRSSyncSettings *)s {
	_base					 = [s copy];
	_folder.stringValue		 = s.folderPath;
	_bucket.stringValue		 = s.s3Bucket;
	_prefix.stringValue		 = s.s3Prefix;
	_endpoint.stringValue	 = s.s3Endpoint;
	_region.stringValue		 = s.s3Region;
	_access.stringValue		 = s.s3AccessKey;
	_secret.stringValue		 = s.s3SecretKey;
	_davURL.stringValue		 = s.webdavURL;
	_davUser.stringValue	 = s.webdavUser;
	_davPassword.stringValue = s.webdavPassword;
	_relayHost.stringValue	 = s.relayHost;
	_insecure.state			 = s.allowInsecure ? NSControlStateValueOn : NSControlStateValueOff;
	[_kind selectItemWithTag:s.kind];
	[self updateRows];
}

- (BRSSyncSettings *)settings {
	BRSSyncSettings *s = [_base copy] ?: [[BRSSyncSettings alloc] init];
	s.kind			   = self.kind;
	s.folderPath	   = _folder.stringValue;
	s.s3Bucket		   = _bucket.stringValue;
	s.s3Prefix		   = _prefix.stringValue;
	s.s3Endpoint	   = _endpoint.stringValue;
	s.s3Region		   = _region.stringValue;
	s.s3AccessKey	   = _access.stringValue;
	s.s3SecretKey	   = _secret.stringValue;
	s.webdavURL		   = _davURL.stringValue;
	s.webdavUser	   = _davUser.stringValue;
	s.webdavPassword   = _davPassword.stringValue;
	s.relayHost		   = _relayHost.stringValue;
	s.allowInsecure	   = _insecure.state == NSControlStateValueOn;
	return s;
}

- (void)focusFirstEmptyField {
	for (NSTextField *f in _fields[@(self.kind)])
		if (!f.stringValue.length) {
			[self.window makeFirstResponder:f];
			return;
		}
}

- (void)focusCredentials {
	NSTextField *f = self.kind == BRSStorageKindS3		 ? (_access.stringValue.length ? _secret : _access)
					 : self.kind == BRSStorageKindWebDAV ? (_davUser.stringValue.length ? _davPassword : _davUser)
														 : nil;
	if (f)
		[self.window makeFirstResponder:f];
}

- (void)kindChanged:(id)sender {
	[self updateRows];
	[self changed:sender];
	[self focusFirstEmptyField];
}

- (void)changed:(id)sender {
	if (_onChange)
		_onChange();
}

- (void)controlTextDidChange:(NSNotification *)note {
	[self changed:note.object];
}

- (void)chooseFolder:(id)sender {
	NSOpenPanel *panel			  = [NSOpenPanel openPanel];
	panel.canChooseDirectories	  = YES;
	panel.canChooseFiles		  = NO;
	panel.canCreateDirectories	  = YES;
	panel.allowsMultipleSelection = NO;
	panel.prompt				  = T(@"Choose");
	panel.message				  = T(@"Choose the folder that your devices share. Beresta keeps its encrypted files in it.");
	if (_folder.stringValue.length)
		panel.directoryURL = [NSURL fileURLWithPath:_folder.stringValue.stringByExpandingTildeInPath];
	void (^done)(NSModalResponse) = ^(NSModalResponse r) {
	  if (r != NSModalResponseOK || !panel.URL)
		  return;
	  self->_folder.stringValue = panel.URL.path;
	  [self changed:nil];
	};
	if (self.window)
		[panel beginSheetModalForWindow:self.window completionHandler:done];
	else
		done([panel runModal]);
}

@end
