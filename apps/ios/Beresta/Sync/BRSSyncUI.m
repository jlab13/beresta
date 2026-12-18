#import "Sync/BRSSyncUI.h"

#import "Sync/BRSPairing.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)


/* ==== words ==== */

NSString *BRSDeviceText(NSString *iPhone, NSString *iPad) {
	return UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad ? iPad : iPhone;
}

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

NSString *BRSSyncStatusSymbol(BRSSyncController *sync, UIColor **tint) {
	UIColor *color = UIColor.secondaryLabelColor;
	NSString *name = @"icloud.slash";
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
			color = UIColor.systemOrangeColor;
		}
		break;
	}
	if (tint)
		*tint = color;
	return name;
}

NSString *BRSSyncStatusDetail(BRSSyncController *sync, BOOL checking) {
	NSString *where = sync.settings.summary;
	switch (sync ? sync.status : BRSSyncStatusOff) {
	case BRSSyncStatusOff:
		return BRSDeviceText(T(@"Sync is off: the notes are on this iPhone only."), T(@"Sync is off: the notes are on this iPad only."));
	case BRSSyncStatusRunning:
		return [NSString stringWithFormat:checking ? T(@"Checking %@…") : T(@"Syncing with %@…"), where];
	case BRSSyncStatusIdle:
		return sync.lastSync ? [NSString stringWithFormat:T(@"%@. Synced %@."), where, BRSSyncRelativeDate(sync.lastSync)] : where;
	case BRSSyncStatusFailed: {
		NSString *text = sync.lastError.localizedDescription ?: T(@"Sync failed.");
		if (sync.lastError.code == BRS_ERR_NET && sync.lastSync)
			text = [text
					stringByAppendingFormat:@" %@", [NSString stringWithFormat:T(@"Last synced %@."), BRSSyncRelativeDate(sync.lastSync)]];
		return text;
	}
	}
	return @"";
}

NSString *BRSRecoveryKeyFileText(NSString *recoveryKey) {
	return [NSString
			stringWithFormat:T(@"Beresta recovery key\n\n%@\n\nWith this key your notes open on a new device. Keep it private: anyone "
							   @"who has it can read your notes.\n"),
			recoveryKey];
}

// a button of the plain kind under a box: an SF Symbol and a title
static UIButton *smallButton(NSString *title, NSString *symbol, NSString *identifier) {
	UIButtonConfiguration *c  = [UIButtonConfiguration grayButtonConfiguration];
	c.title					  = title;
	c.image					  = [UIImage systemImageNamed:symbol];
	c.imagePadding			  = 6;
	c.buttonSize			  = UIButtonConfigurationSizeMedium;
	c.cornerStyle			  = UIButtonConfigurationCornerStyleCapsule;
	UIButton *b				  = [UIButton buttonWithConfiguration:c primaryAction:nil];
	b.accessibilityIdentifier = identifier;
	return b;
}

// shows "Copied" on the button for a moment
static void flashCopied(UIButton *button, NSString *title) {
	UIButtonConfiguration *c = button.configuration;
	c.title					 = T(@"Copied");
	c.image					 = [UIImage systemImageNamed:@"checkmark"];
	button.configuration	 = c;
	UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, T(@"Copied"));
	__weak UIButton *weak = button;
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
	  UIButtonConfiguration *back = weak.configuration;
	  back.title				  = title;
	  back.image				  = [UIImage systemImageNamed:@"doc.on.doc"];
	  weak.configuration		  = back;
	});
}


/* ==== the recovery key ==== */

@interface BRSRecoveryKeyView () <UIDocumentPickerDelegate>
@end

@implementation BRSRecoveryKeyView {
	UIButton *_copy;
	NSURL *_exported; // the file handed to the picker: gone once it is done
}

// lines of four groups: they fit a narrow screen at a readable size, and a line break is ignored
// when the key is typed or pasted back (brs_key_from_recovery)
static NSString *keyLines(NSString *key) {
	NSArray<NSString *> *groups = [key componentsSeparatedByString:@"-"];
	NSMutableArray *lines		= [NSMutableArray array];
	for (NSUInteger i = 0; i < groups.count; i += 4)
		[lines addObject:[[groups subarrayWithRange:NSMakeRange(i, MIN(4, groups.count - i))] componentsJoinedByString:@"-"]];
	return [lines componentsJoinedByString:@"-\n"];
}

- (instancetype)initWithRecoveryKey:(NSString *)text {
	if (!(self = [super initWithFrame:CGRectZero]))
		return nil;
	_recoveryKey = [text copy];

	UILabel *key						  = [[UILabel alloc] init];
	key.text							  = keyLines(text);
	key.font							  = [[UIFontMetrics metricsForTextStyle:UIFontTextStyleBody]
			scaledFontForFont:[UIFont monospacedSystemFontOfSize:18 weight:UIFontWeightMedium]];
	key.adjustsFontForContentSizeCategory = YES;
	key.adjustsFontSizeToFitWidth		  = YES;
	key.minimumScaleFactor				  = 0.6;
	key.numberOfLines					  = 0;
	key.textAlignment					  = NSTextAlignmentCenter;
	key.accessibilityLabel				  = T(@"Recovery key");
	// read out a character at a time
	key.accessibilityAttributedValue = [[NSAttributedString alloc] initWithString:text
																	   attributes:@{UIAccessibilitySpeechAttributeSpellOut : @YES}];
	key.accessibilityIdentifier		 = @"recoveryKeyText";

	_copy		   = smallButton(T(@"Copy"), @"doc.on.doc", @"copyRecoveryKey");
	UIButton *save = smallButton(T(@"Save to File…"), @"square.and.arrow.down", @"saveRecoveryKey");
	[_copy addTarget:self action:@selector(copyKey:) forControlEvents:UIControlEventPrimaryActionTriggered];
	[save addTarget:self action:@selector(saveKey:) forControlEvents:UIControlEventPrimaryActionTriggered];
	UIStackView *buttons = [[UIStackView alloc] initWithArrangedSubviews:@[ _copy, save ]];
	buttons.spacing		 = 10;
	buttons.distribution = UIStackViewDistributionFillEqually;

	UIStackView *stack								= [[UIStackView alloc] initWithArrangedSubviews:@[ key, buttons ]];
	stack.axis										= UILayoutConstraintAxisVertical;
	stack.spacing									= 14;
	stack.alignment									= UIStackViewAlignmentFill;
	stack.translatesAutoresizingMaskIntoConstraints = NO;
	[self addSubview:stack];
	[NSLayoutConstraint activateConstraints:@[
		[stack.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
		[stack.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
		[stack.topAnchor constraintEqualToAnchor:self.topAnchor constant:6],
		[stack.bottomAnchor constraintEqualToAnchor:self.bottomAnchor constant:-2],
	]];
	return self;
}

- (void)copyKey:(UIButton *)sender {
	UIPasteboard.generalPasteboard.string = _recoveryKey;
	flashCopied(_copy, T(@"Copy"));
}

- (void)saveKey:(id)sender {
	UIViewController *host = _host;
	if (!host)
		return;
	NSString *dir  = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	NSString *path = [dir stringByAppendingPathComponent:T(@"Beresta Recovery Key.txt")];
	NSError *error = nil;
	if (![NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:&error] ||
			![BRSRecoveryKeyFileText(_recoveryKey) writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:&error])
		return;
	// only the user may read it, wherever it goes
	[NSFileManager.defaultManager setAttributes:@{NSFilePosixPermissions : @0600} ofItemAtPath:path error:NULL];
	_exported							   = [NSURL fileURLWithPath:dir];
	UIDocumentPickerViewController *picker = [[UIDocumentPickerViewController alloc] initForExportingURLs:@[ [NSURL fileURLWithPath:path] ]
																								   asCopy:YES];
	picker.delegate						   = self;
	[host presentViewController:picker animated:YES completion:nil];
}

- (void)forgetExport {
	if (_exported)
		[NSFileManager.defaultManager removeItemAtURL:_exported error:NULL];
	_exported = nil;
}

- (void)documentPicker:(UIDocumentPickerViewController *)picker didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
	[self forgetExport];
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)picker {
	[self forgetExport];
}

- (void)dealloc {
	[self forgetExport];
}

@end


/* ==== adding a device ==== */

@implementation BRSPairingCodeView {
	UIButton *_copy;
}

- (instancetype)initWithPairingText:(NSString *)text {
	if (!(self = [super initWithFrame:CGRectZero]))
		return nil;
	_pairingText = [text copy];

	// a QR code wants a light quiet zone in Dark Mode too
	_codeView											= [[UIImageView alloc] initWithImage:[BRSPairing QRCodeForText:text size:220]];
	_codeView.contentMode								= UIViewContentModeCenter; // whole pixels per module: no smoothing
	_codeView.layer.magnificationFilter					= kCAFilterNearest;
	_codeView.isAccessibilityElement					= YES;
	_codeView.accessibilityLabel						= T(@"QR code for adding a device");
	_codeView.accessibilityTraits						= UIAccessibilityTraitImage;
	_codeView.accessibilityIdentifier					= @"pairingCode";
	_codeView.translatesAutoresizingMaskIntoConstraints = NO;
	UIView *box											= [[UIView alloc] init];
	box.backgroundColor									= UIColor.whiteColor;
	box.layer.cornerRadius								= 10;
	box.layer.cornerCurve								= kCACornerCurveContinuous;
	box.translatesAutoresizingMaskIntoConstraints		= NO;
	[box addSubview:_codeView];
	const CGSize size = _codeView.image ? _codeView.image.size : CGSizeMake(220, 220);
	[NSLayoutConstraint activateConstraints:@[
		[_codeView.widthAnchor constraintEqualToConstant:size.width],
		[_codeView.heightAnchor constraintEqualToConstant:size.height],
		[_codeView.leadingAnchor constraintEqualToAnchor:box.leadingAnchor constant:14],
		[_codeView.trailingAnchor constraintEqualToAnchor:box.trailingAnchor constant:-14],
		[_codeView.topAnchor constraintEqualToAnchor:box.topAnchor constant:14],
		[_codeView.bottomAnchor constraintEqualToAnchor:box.bottomAnchor constant:-14],
	]];

	UILabel *label							= [[UILabel alloc] init];
	label.text								= text;
	label.font								= [[UIFontMetrics metricsForTextStyle:UIFontTextStyleFootnote]
			scaledFontForFont:[UIFont monospacedSystemFontOfSize:12 weight:UIFontWeightRegular]];
	label.adjustsFontForContentSizeCategory = YES;
	label.textColor							= UIColor.secondaryLabelColor;
	label.numberOfLines						= 0;
	label.lineBreakMode						= NSLineBreakByCharWrapping;
	label.textAlignment						= NSTextAlignmentCenter;
	label.accessibilityIdentifier			= @"pairingText";

	UIButtonConfiguration *c	  = [UIButtonConfiguration grayButtonConfiguration];
	c.title						  = T(@"Copy");
	c.image						  = [UIImage systemImageNamed:@"doc.on.doc"];
	c.imagePadding				  = 6;
	c.cornerStyle				  = UIButtonConfigurationCornerStyleCapsule;
	_copy						  = [UIButton buttonWithConfiguration:c primaryAction:nil];
	_copy.accessibilityIdentifier = @"copyPairing";
	[_copy addTarget:self action:@selector(copyText:) forControlEvents:UIControlEventPrimaryActionTriggered];

	UIStackView *stack								= [[UIStackView alloc] initWithArrangedSubviews:@[ box, label, _copy ]];
	stack.axis										= UILayoutConstraintAxisVertical;
	stack.alignment									= UIStackViewAlignmentCenter;
	stack.spacing									= 12;
	stack.translatesAutoresizingMaskIntoConstraints = NO;
	[self addSubview:stack];
	[NSLayoutConstraint activateConstraints:@[
		[stack.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
		[stack.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
		[stack.topAnchor constraintEqualToAnchor:self.topAnchor constant:8],
		[stack.bottomAnchor constraintEqualToAnchor:self.bottomAnchor constant:-4],
		[label.widthAnchor constraintEqualToAnchor:stack.widthAnchor],
	]];
	return self;
}

- (void)copyText:(id)sender {
	UIPasteboard.generalPasteboard.string = _pairingText;
	flashCopied(_copy, T(@"Copy"));
}

@end


/* ==== the form of a storage ==== */

NSString *const BRSStorageKindRow = @"storage.kind";

@implementation BRSStorageForm {
	NSString *_noneTitle;
	BRSSyncSettings *_base;
	BRSStorageKind _kind;
	BRSFormRow *_kindRow, *_insecure;
	NSDictionary<NSString *, BRSFormRow *> *_fields; // by the settings' key
}

+ (NSArray<NSNumber *> *)kinds {
	return @[ @(BRSStorageKindNone), @(BRSStorageKindS3), @(BRSStorageKindWebDAV), @(BRSStorageKindRelay) ];
}

- (BRSFormRow *)field:(NSString *)key title:(NSString *)title placeholder:(NSString *)placeholder {
	BRSFormRow *r			 = [BRSFormRow rowWithID:[@"storage." stringByAppendingString:key] style:BRSFormRowField title:title];
	r.placeholder			 = placeholder;
	r.keyboardType			 = UIKeyboardTypeASCIICapable;
	__weak typeof(self) weak = self;
	r.changed				 = ^(BRSFormRow *row) {
	  [weak changed:NO];
	};
	return r;
}

- (instancetype)initWithNoneTitle:(NSString *)noneTitle {
	if (!(self = [super init]))
		return nil;
	_noneTitle				 = [noneTitle copy];
	__weak typeof(self) weak = self;
	_kindRow				 = [BRSFormRow rowWithID:BRSStorageKindRow style:BRSFormRowPopUp title:T(@"Storage")];
	_kindRow.choices =
			@[ _noneTitle, T(@"S3-Compatible: R2, B2, MinIO, AWS"), T(@"WebDAV: Nextcloud, Synology"), T(@"Beresta Relay (Cloudflare)") ];
	_kindRow.changed = ^(BRSFormRow *row) {
	  typeof(self) me = weak;
	  if (!me)
		  return;
	  me->_kind = (BRSStorageKind)BRSStorageForm.kinds[(NSUInteger)row.selection].integerValue;
	  [me changed:YES];
	};

	NSMutableDictionary *f = [NSMutableDictionary dictionary];
	f[@"s3Bucket"]		   = [self field:@"s3Bucket" title:T(@"Bucket") placeholder:@"notes"];
	f[@"s3Prefix"]		   = [self field:@"s3Prefix" title:T(@"Prefix") placeholder:T(@"optional: beresta")];
	f[@"s3Endpoint"]	   = [self field:@"s3Endpoint"
								   title:T(@"Endpoint")
							 placeholder:T(@"https://<account>.r2.cloudflarestorage.com; empty for AWS")];
	f[@"s3Region"]		   = [self field:@"s3Region" title:T(@"Region") placeholder:T(@"auto (R2), us-east-1 (AWS)")];
	f[@"s3AccessKey"]	   = [self field:@"s3AccessKey" title:T(@"Access Key ID") placeholder:@""];
	f[@"s3SecretKey"]	   = [self field:@"s3SecretKey" title:T(@"Secret Access Key") placeholder:@""];
	f[@"webdavURL"] = [self field:@"webdavURL" title:T(@"Server") placeholder:@"https://cloud.example.com/remote.php/dav/files/me/Beresta"];
	f[@"webdavUser"]	 = [self field:@"webdavUser" title:T(@"User") placeholder:@""];
	f[@"webdavPassword"] = [self field:@"webdavPassword" title:T(@"Password") placeholder:@""];
	f[@"relayHost"]		 = [self field:@"relayHost" title:T(@"Address") placeholder:@"beresta-relay.me.workers.dev"];
	for (NSString *k in @[ @"s3Endpoint", @"webdavURL", @"relayHost" ])
		((BRSFormRow *)f[k]).keyboardType = UIKeyboardTypeURL;
	((BRSFormRow *)f[@"s3SecretKey"]).secure		 = YES;
	((BRSFormRow *)f[@"webdavPassword"]).secure		 = YES;
	((BRSFormRow *)f[@"webdavUser"]).contentType	 = UITextContentTypeUsername;
	((BRSFormRow *)f[@"webdavPassword"]).contentType = UITextContentTypePassword;
	_fields											 = f;

	_insecure		  = [BRSFormRow rowWithID:@"storage.insecure"
										style:BRSFormRowToggle
										title:T(@"Allow an unencrypted connection (a trusted local network only)")];
	_insecure.changed = ^(BRSFormRow *row) {
	  [weak changed:NO];
	};
	self.settings = [[BRSSyncSettings alloc] init];
	return self;
}

- (NSArray<NSString *> *)keysOfKind:(BRSStorageKind)kind {
	switch (kind) {
	case BRSStorageKindS3:
		return @[ @"s3Bucket", @"s3Prefix", @"s3Endpoint", @"s3Region", @"s3AccessKey", @"s3SecretKey" ];
	case BRSStorageKindWebDAV:
		return @[ @"webdavURL", @"webdavUser", @"webdavPassword" ];
	case BRSStorageKindRelay:
		return @[ @"relayHost" ];
	case BRSStorageKindNone:
	case BRSStorageKindFolder:
		return @[];
	}
	return @[];
}

// the keys that must not be empty, in the order of the rows
- (NSArray<NSString *> *)requiredKeysOfKind:(BRSStorageKind)kind {
	switch (kind) {
	case BRSStorageKindS3:
		return @[ @"s3Bucket", @"s3AccessKey", @"s3SecretKey" ];
	case BRSStorageKindWebDAV:
		return @[ @"webdavURL", @"webdavUser", @"webdavPassword" ];
	case BRSStorageKindRelay:
		return @[ @"relayHost" ];
	case BRSStorageKindNone:
	case BRSStorageKindFolder:
		return @[];
	}
	return @[];
}

- (void)setKindLocked:(BOOL)locked {
	_kindLocked		 = locked;
	_kindRow.enabled = !locked;
}

- (void)setSettings:(BRSSyncSettings *)s {
	_base = [s copy];
	// a folder (a pairing text of a Mac) is no storage on iOS
	_kind				 = [BRSStorageForm.kinds containsObject:@(s.kind)] ? s.kind : BRSStorageKindNone;
	_kindRow.selection	 = (NSInteger)[BRSStorageForm.kinds indexOfObject:@(_kind)];
	NSDictionary *values = @{
		@"s3Bucket" : s.s3Bucket,
		@"s3Prefix" : s.s3Prefix,
		@"s3Endpoint" : s.s3Endpoint,
		@"s3Region" : s.s3Region,
		@"s3AccessKey" : s.s3AccessKey,
		@"s3SecretKey" : s.s3SecretKey,
		@"webdavURL" : s.webdavURL,
		@"webdavUser" : s.webdavUser,
		@"webdavPassword" : s.webdavPassword,
		@"relayHost" : s.relayHost,
	};
	for (NSString *k in _fields)
		_fields[k].text = values[k];
	_insecure.on = s.allowInsecure;
}

- (BRSSyncSettings *)settings {
	BRSSyncSettings *s = [_base copy] ?: [[BRSSyncSettings alloc] init];
	s.kind			   = _kind;
	s.s3Bucket		   = _fields[@"s3Bucket"].text ?: @"";
	s.s3Prefix		   = _fields[@"s3Prefix"].text ?: @"";
	s.s3Endpoint	   = _fields[@"s3Endpoint"].text ?: @"";
	s.s3Region		   = _fields[@"s3Region"].text ?: @"";
	s.s3AccessKey	   = _fields[@"s3AccessKey"].text ?: @"";
	s.s3SecretKey	   = _fields[@"s3SecretKey"].text ?: @"";
	s.webdavURL		   = _fields[@"webdavURL"].text ?: @"";
	s.webdavUser	   = _fields[@"webdavUser"].text ?: @"";
	s.webdavPassword   = _fields[@"webdavPassword"].text ?: @"";
	s.relayHost		   = _fields[@"relayHost"].text ?: @"";
	s.allowInsecure	   = _insecure.on;
	return s;
}

- (NSString *)hint {
	switch (_kind) {
	case BRSStorageKindNone:
	case BRSStorageKindFolder:
		return BRSDeviceText(T(@"Without a storage, the notes stay on this iPhone only."),
				T(@"Without a storage, the notes stay on this iPad only."));
	case BRSStorageKindS3:
		return BRSDeviceText(T(@"Cloudflare R2, Backblaze B2, MinIO or Amazon S3. Leave Endpoint empty for Amazon. The keys stay in this "
							   @"iPhone's Keychain; the storage sees only encrypted data."),
				T(@"Cloudflare R2, Backblaze B2, MinIO or Amazon S3. Leave Endpoint empty for Amazon. The keys stay in this iPad's "
				  @"Keychain; the storage sees only encrypted data."));
	case BRSStorageKindWebDAV:
		return BRSDeviceText(T(@"Nextcloud, Synology, Koofr or another WebDAV server. The password stays in this iPhone's Keychain; the "
							   @"server sees only encrypted data."),
				T(@"Nextcloud, Synology, Koofr or another WebDAV server. The password stays in this iPad's Keychain; the server sees "
				  @"only encrypted data."));
	case BRSStorageKindRelay:
		return T(@"Your own Beresta relay on Cloudflare: changes reach the other devices at once. Its secret comes from the library's key: "
				 @"deploy it with the one `beresta relay-secret` prints.");
	}
	return @"";
}

- (BRSFormSection *)sectionWithID:(NSString *)identifier header:(NSString *)header {
	NSMutableArray *rows = [NSMutableArray arrayWithObject:_kindRow];
	NSArray *keys		 = [self keysOfKind:_kind];
	for (NSString *k in keys) {
		BRSFormRow *r	= _fields[k];
		r.returnKeyType = [k isEqualToString:keys.lastObject] ? UIReturnKeyDone : UIReturnKeyNext;
		[rows addObject:r];
	}
	// Return moves on to the next field
	for (NSUInteger i = 1; i < rows.count; i++) {
		BRSFormRow *next			   = i + 1 < rows.count ? rows[i + 1] : nil;
		((BRSFormRow *)rows[i]).action = next ? [self focusNext:next.identifier] : nil;
	}
	if (_kind == BRSStorageKindWebDAV || _kind == BRSStorageKindRelay)
		[rows addObject:_insecure];
	BRSFormSection *s = [BRSFormSection sectionWithID:identifier rows:rows];
	s.header		  = header;
	s.footer		  = [self hint];
	return s;
}

- (void (^)(BRSFormRow *))focusNext:(NSString *)identifier {
	__weak typeof(self) weak = self;
	return ^(BRSFormRow *row) {
	  if (weak.onFocus)
		  weak.onFocus(identifier);
	};
}

- (NSString *)firstEmptyRow {
	for (NSString *k in [self requiredKeysOfKind:_kind])
		if (!_fields[k].text.length)
			return _fields[k].identifier;
	return nil;
}

- (NSString *)credentialsRow {
	switch (_kind) {
	case BRSStorageKindS3:
		return (_fields[@"s3AccessKey"].text.length ? _fields[@"s3SecretKey"] : _fields[@"s3AccessKey"]).identifier;
	case BRSStorageKindWebDAV:
		return (_fields[@"webdavUser"].text.length ? _fields[@"webdavPassword"] : _fields[@"webdavUser"]).identifier;
	default:
		return nil;
	}
}

- (void)changed:(BOOL)kindChanged {
	if (_onChange)
		_onChange(kindChanged);
}

@end
