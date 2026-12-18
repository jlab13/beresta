#import "Sync/BRSOnboardingViewController.h"

#import <PhotosUI/PhotosUI.h>

#include <beresta/beresta.h>

#import "Core/BRSKeychain.h"
#import "Sync/BRSJoinCode.h"
#import "Sync/BRSPairing.h"
#import "Sync/BRSQRScannerViewController.h"
#import "Sync/BRSSyncUI.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)

NSString *const BRSOnboardingCodeRow	= @"joinCode";
NSString *const BRSOnboardingStatusRow	= @"joinStatus";
NSString *const BRSOnboardingProblemRow = @"storageProblem";
NSString *const BRSOnboardingSavedRow	= @"savedRecoveryKey";


/* ==== welcome ==== */

@interface BRSWelcomeViewController : UIViewController
@property(weak) BRSOnboardingViewController *flow;
@end

// the app's icon, as the Home Screen shows it
static UIImage *appIcon(void) {
	for (NSString *name in @[ @"AppIcon", @"AppIcon76x76", @"AppIcon60x60" ]) {
		UIImage *image = [UIImage imageNamed:name];
		if (image)
			return image;
	}
	return [UIImage systemImageNamed:@"note.text"];
}

static UILabel *label(NSString *text, UIFontTextStyle style, UIColor *color) {
	UILabel *l							= [[UILabel alloc] init];
	l.text								= text;
	l.font								= [UIFont preferredFontForTextStyle:style];
	l.adjustsFontForContentSizeCategory = YES;
	l.textColor							= color;
	l.numberOfLines						= 0;
	l.textAlignment						= NSTextAlignmentCenter;
	return l;
}

@implementation BRSWelcomeViewController

- (void)viewDidLoad {
	[super viewDidLoad];
	self.view.backgroundColor = UIColor.systemBackgroundColor;

	UIImageView *icon										= [[UIImageView alloc] initWithImage:appIcon()];
	icon.layer.cornerRadius									= 16;
	icon.layer.cornerCurve									= kCACornerCurveContinuous;
	icon.clipsToBounds										= YES;
	icon.isAccessibilityElement								= NO;
	[icon.widthAnchor constraintEqualToConstant:72].active	= YES;
	[icon.heightAnchor constraintEqualToConstant:72].active = YES;
	UILabel *title			  = label(T(@"Welcome to Beresta"), UIFontTextStyleLargeTitle, UIColor.labelColor);
	title.font				  = [[UIFontMetrics metricsForTextStyle:UIFontTextStyleLargeTitle]
			scaledFontForFont:[UIFont systemFontOfSize:34 weight:UIFontWeightBold]];
	title.accessibilityTraits = UIAccessibilityTraitHeader;
	UILabel *sub			  = label(T(@"Notes that stay yours: encrypted on your devices and synced through a storage that you choose."),
			UIFontTextStyleBody, UIColor.secondaryLabelColor);
	UIStackView *top		  = [[UIStackView alloc] initWithArrangedSubviews:@[ icon, title, sub ]];
	top.axis				  = UILayoutConstraintAxisVertical;
	top.alignment			  = UIStackViewAlignmentCenter;
	top.spacing				  = 12;
	[top setCustomSpacing:20 afterView:icon];

	UIButton *create			   = [BRSFormViewController bottomButtonWithTitle:T(@"Create a New Library")
																		prominent:YES
																		   target:self
																		   action:@selector(create:)];
	create.accessibilityIdentifier = @"createLibrary";
	UILabel *createNote			   = label(BRSDeviceText(T(@"Start fresh on this iPhone. You will get a recovery key to keep."),
												   T(@"Start fresh on this iPad. You will get a recovery key to keep.")),
			UIFontTextStyleFootnote, UIColor.secondaryLabelColor);
	UIButton *join				   = [BRSFormViewController bottomButtonWithTitle:T(@"Join an Existing Library")
																		prominent:NO
																		   target:self
																		   action:@selector(join:)];
	join.accessibilityIdentifier   = @"joinLibrary";
	UILabel *joinNote = label(T(@"Your notes are already on another device: bring them here with its code or your recovery key."),
			UIFontTextStyleFootnote, UIColor.secondaryLabelColor);
	// the notes tell what the buttons do (VoiceOver: their hints)
	create.accessibilityHint		  = createNote.text;
	join.accessibilityHint			  = joinNote.text;
	createNote.isAccessibilityElement = NO;
	joinNote.isAccessibilityElement	  = NO;
	UIStackView *buttons			  = [[UIStackView alloc] initWithArrangedSubviews:@[ create, createNote, join, joinNote ]];
	buttons.axis					  = UILayoutConstraintAxisVertical;
	buttons.alignment				  = UIStackViewAlignmentFill;
	buttons.spacing					  = 8;
	[buttons setCustomSpacing:24 afterView:createNote];

	UIView *spacer								   = [[UIView alloc] init];
	UIStackView *page							   = [[UIStackView alloc] initWithArrangedSubviews:@[ top, spacer, buttons ]];
	page.axis									   = UILayoutConstraintAxisVertical;
	page.alignment								   = UIStackViewAlignmentFill;
	page.spacing								   = 32;
	page.translatesAutoresizingMaskIntoConstraints = NO;

	UIScrollView *scroll							 = [[UIScrollView alloc] init];
	scroll.alwaysBounceVertical						 = NO;
	scroll.translatesAutoresizingMaskIntoConstraints = NO;
	[scroll addSubview:page];
	[self.view addSubview:scroll];
	UILayoutGuide *frame = scroll.frameLayoutGuide, *content = scroll.contentLayoutGuide;
	// 460 wide where there is room (iPad), above the labels' wish for one long line
	NSLayoutConstraint *wide = [page.widthAnchor constraintEqualToConstant:460];
	wide.priority			 = UILayoutPriorityRequired - 1;
	[NSLayoutConstraint activateConstraints:@[
		[scroll.leadingAnchor constraintEqualToAnchor:self.view.leadingAnchor],
		[scroll.trailingAnchor constraintEqualToAnchor:self.view.trailingAnchor],
		[scroll.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor],
		[scroll.bottomAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.bottomAnchor],
		[page.topAnchor constraintEqualToAnchor:content.topAnchor constant:48],
		[page.bottomAnchor constraintEqualToAnchor:content.bottomAnchor constant:-20],
		[page.centerXAnchor constraintEqualToAnchor:frame.centerXAnchor],
		[page.leadingAnchor constraintGreaterThanOrEqualToAnchor:self.view.layoutMarginsGuide.leadingAnchor],
		[page.trailingAnchor constraintLessThanOrEqualToAnchor:self.view.layoutMarginsGuide.trailingAnchor],
		wide,
		// the buttons at the foot of a screen that has room
		[page.heightAnchor constraintGreaterThanOrEqualToAnchor:frame.heightAnchor constant:-68],
		[content.widthAnchor constraintEqualToAnchor:frame.widthAnchor],
	]];
}

- (void)create:(id)sender {
	[_flow showCreate];
}

- (void)join:(id)sender {
	[_flow showJoin];
}

@end


/* ==== the flow ==== */

@interface BRSOnboardingViewController () <UINavigationControllerDelegate, PHPickerViewControllerDelegate>
@end

@implementation BRSOnboardingViewController {
	void (^_done)(NSData *);
	BOOL _finished;

	/* create */
	BRSFormViewController *_keyPage, *_storagePage;
	UIButton *_continue, *_start;
	BRSStorageForm *_createForm;
	NSString *_createProblem;

	/* join */
	BRSFormViewController *_joinPage;
	UIButton *_joinButton;
	BRSStorageForm *_joinForm;
	BRSJoinCode *_code;		// what the field holds
	NSString *_codeMessage; // the line under it (an image without a code says so too)
	BOOL _codeError;
	NSString *_joinProblem;
	NSString *_lastCode; // the field's text before the change: a paste is many characters at once
}

- (instancetype)initWithCompletion:(void (^)(NSData *))done {
	BRSWelcomeViewController *welcome = [[BRSWelcomeViewController alloc] init];
	if (!(self = [super initWithRootViewController:welcome]))
		return nil;
	welcome.flow = self;
	_done		 = [done copy];
	_saveKey	 = ^BOOL(NSData *key, NSError **error) {
	  return [BRSKeychain saveKey:key error:error];
	};
	_defaults							  = BRSSyncSettings.standardDefaults;
	_secrets							  = BRSSyncSettings.standardSecrets;
	self.delegate						  = self;
	self.navigationBar.prefersLargeTitles = NO;
	return self;
}

// the welcome page has no bar: it is the start
- (void)navigationController:(UINavigationController *)nav willShowViewController:(UIViewController *)vc animated:(BOOL)animated {
	[nav setNavigationBarHidden:[vc isKindOfClass:BRSWelcomeViewController.class] animated:animated];
}

- (UIButton *)bottomButton {
	UIViewController *top = self.topViewController;
	return [top isKindOfClass:BRSFormViewController.class] ? ((BRSFormViewController *)top).bottomButtons.firstObject : nil;
}

- (BRSFormViewController *)page {
	BRSFormViewController *page				  = [[BRSFormViewController alloc] init];
	page.navigationItem.largeTitleDisplayMode = UINavigationItemLargeTitleDisplayModeNever;
	return page;
}

static BRSFormSection *introSection(NSString *symbol, NSString *title, NSString *text) {
	BRSFormRow *row = [BRSFormRow rowWithID:@"intro" style:BRSFormRowView title:nil];
	row.view		= BRSFormIntroView(symbol, title, text);
	row.plain		= YES;
	return [BRSFormSection sectionWithID:@"intro" rows:@[ row ]];
}

static BRSFormRow *noteRow(NSString *identifier, NSString *symbol, UIColor *tint, NSString *text) {
	BRSFormRow *row = [BRSFormRow rowWithID:identifier style:BRSFormRowLabel title:nil];
	row.image		= [UIImage systemImageNamed:symbol];
	row.tint		= tint;
	row.text		= text;
	return row;
}

- (void)alertError:(NSError *)error {
	UIAlertController *alert = [UIAlertController alertControllerWithTitle:error.localizedDescription
																   message:nil
															preferredStyle:UIAlertControllerStyleAlert];
	[alert addAction:[UIAlertAction actionWithTitle:T(@"OK") style:UIAlertActionStyleDefault handler:nil]];
	[self presentViewController:alert animated:YES completion:nil];
}

// the key and the storage, then the app opens the library
- (void)finishWithKey:(NSData *)key settings:(BRSSyncSettings *)settings {
	if (_finished)
		return;
	// a library new to this device: what an earlier one synced says nothing, the first round is whole
	[_defaults removeObjectForKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastSync"]];
	[_defaults removeObjectForKey:[BRSSyncSettings defaultsKey:@"BRSSyncLastCompact"]];
	NSError *error = nil;
	if (![settings saveToDefaults:_defaults secrets:_secrets error:&error] || !_saveKey(key, &error)) {
		[self alertError:error];
		return;
	}
	_finished = YES;
	[self.view endEditing:YES];
	if (_done)
		_done(key);
}


/* ==== a new library: the recovery key ==== */

- (void)showCreate {
	if (!_createdKey) {
		uint8_t key[BRS_KEY_LEN];
		brs_key_generate(key);
		_createdKey = [NSData dataWithBytes:key length:sizeof key];
		memset_s(key, sizeof key, 0, sizeof key);
	}
	_keyPage				 = [self page];
	BRSFormRow *keyRow		 = [BRSFormRow rowWithID:@"recoveryKey" style:BRSFormRowView title:nil];
	BRSRecoveryKeyView *view = [[BRSRecoveryKeyView alloc] initWithRecoveryKey:[BRSPairing recoveryKeyForKey:_createdKey]];
	view.host				 = _keyPage;
	keyRow.view				 = view;
	BRSFormRow *warning		 = noteRow(@"keyWarning", @"exclamationmark.triangle.fill", UIColor.systemOrangeColor,
			T(@"Keep it private: anyone who has it can read your notes. A password manager, or a printout in a safe place, is a good home "
			  @"for it."));
	BRSFormRow *saved		 = [BRSFormRow rowWithID:BRSOnboardingSavedRow
											   style:BRSFormRowToggle
											   title:T(@"I have saved my recovery key in a safe place")];
	__weak typeof(self) weak = self;
	saved.changed			 = ^(BRSFormRow *row) {
	  typeof(self) me = weak;
	  if (me)
		  me->_continue.enabled = row.on;
	};
	_keyPage.sections = @[
		introSection(@"key.fill", T(@"Your Recovery Key"),
				BRSDeviceText(
						T(@"This key unlocks your notes. Save it now: it adds a device when this iPhone is not at hand, and it brings "
						  @"your notes back if this iPhone is lost. Beresta has no copy and cannot restore it."),
						T(@"This key unlocks your notes. Save it now: it adds a device when this iPad is not at hand, and it brings your "
						  @"notes back if this iPad is lost. Beresta has no copy and cannot restore it."))),
		[BRSFormSection sectionWithID:@"key" rows:@[ keyRow ]],
		[BRSFormSection sectionWithID:@"warning" rows:@[ warning ]],
	];
	// in the bar above Continue, not at the end of the list: on a phone the list runs under the bar
	// and the switch that enables Continue would start hidden
	_keyPage.bottomToggle = saved;
	_continue = [BRSFormViewController bottomButtonWithTitle:T(@"Continue") prominent:YES target:self action:@selector(createContinue)];
	_continue.accessibilityIdentifier = @"continue";
	_continue.enabled				  = NO;
	_keyPage.bottomButtons			  = @[ _continue ];
	[self pushViewController:_keyPage animated:YES];
}


/* ==== a new library: the storage ==== */

- (void)createContinue {
	if (!_continue.enabled)
		return;
	[self showCreateStorage];
}

- (void)showCreateStorage {
	_storagePage = [self page];
	_createForm	 = [[BRSStorageForm alloc] initWithNoneTitle:BRSDeviceText(T(@"Not Now: This iPhone Only"), T(@"Not Now: This iPad Only"))];
	_createProblem			 = nil;
	__weak typeof(self) weak = self;
	_createForm.onChange	 = ^(BOOL kindChanged) {
	  typeof(self) me = weak;
	  if (!me)
		  return;
	  const BOOL had	 = me->_createProblem != nil;
	  me->_createProblem = nil;
	  if (had || kindChanged)
		  [me updateCreateStorage];
	  if (kindChanged)
		  [me->_storagePage focusRow:me->_createForm.firstEmptyRow ?: @""];
	};
	_createForm.onFocus = ^(NSString *row) {
	  typeof(self) me = weak;
	  [me->_storagePage focusRow:row];
	};
	_start = [BRSFormViewController bottomButtonWithTitle:T(@"Start Using Beresta") prominent:YES target:self action:@selector(createDone)];
	_start.accessibilityIdentifier = @"startUsing";
	_storagePage.bottomButtons	   = @[ _start ];
	[self updateCreateStorage];
	[self pushViewController:_storagePage animated:YES];
}

- (void)updateCreateStorage {
	NSMutableArray *sections = [NSMutableArray arrayWithObjects:introSection(@"arrow.triangle.2.circlepath.icloud", T(@"Sync Your Notes"),
																		T(@"Choose where your devices meet. Every device gets the same "
																		  @"storage; it keeps only encrypted data. You can do this later "
																		  @"in Settings too.")),
			nil];
	// above the form: the keyboard, up for the field to fix, would hide it below
	if (_createProblem)
		[sections addObject:[BRSFormSection sectionWithID:@"problem" rows:@[ [self problemRow:_createProblem] ]]];
	[sections addObject:[_createForm sectionWithID:@"storage" header:nil]];
	_storagePage.sections = sections;
}

- (BRSFormRow *)problemRow:(NSString *)text {
	BRSFormRow *row = noteRow(BRSOnboardingProblemRow, @"exclamationmark.circle.fill", UIColor.systemRedColor, text);
	row.textTinted	= YES;
	return row;
}

- (void)createDone {
	BRSSyncSettings *s = _createForm.settings;
	NSString *problem  = BRSStorageProblem(s);
	if (problem) {
		_createProblem = problem;
		[self updateCreateStorage];
		[_storagePage focusRow:_createForm.firstEmptyRow ?: @""];
		UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, problem);
		return;
	}
	[self finishWithKey:_createdKey settings:s];
}


/* ==== joining a library ==== */

- (void)showJoin {
	_joinPage				 = [self page];
	_joinForm				 = [[BRSStorageForm alloc] initWithNoneTitle:T(@"None: Set Up Later")];
	_code					 = [BRSJoinCode codeWithText:nil];
	_codeMessage			 = nil;
	_joinProblem			 = nil;
	_lastCode				 = @"";
	__weak typeof(self) weak = self;
	_joinForm.onChange		 = ^(BOOL kindChanged) {
	  typeof(self) me = weak;
	  if (!me)
		  return;
	  const BOOL had   = me->_joinProblem != nil;
	  me->_joinProblem = nil;
	  if (had || kindChanged)
		  [me updateJoin];
	  if (kindChanged)
		  [me->_joinPage focusRow:me->_joinForm.firstEmptyRow ?: @""];
	};
	_joinForm.onFocus = ^(NSString *row) {
	  typeof(self) me = weak;
	  [me->_joinPage focusRow:row];
	};
	_joinButton = [BRSFormViewController bottomButtonWithTitle:T(@"Join") prominent:YES target:self action:@selector(join)];
	_joinButton.accessibilityIdentifier = @"join";
	_joinPage.bottomButtons				= @[ _joinButton ];
	[self updateJoin];
	[self pushViewController:_joinPage animated:YES];
}

- (void)updateJoin {
	__weak typeof(self) weak = self;
	NSMutableArray *sections = [NSMutableArray array];
	[sections
			addObject:introSection(@"qrcode.viewfinder", T(@"Join an Existing Library"),
							  T(@"On a device that has your notes, open Add Another Device: in Settings on an iPhone or iPad, in the File "
								@"menu on a Mac. Scan its QR code, or paste its text below. You can also type your recovery key."))];

	BRSFormRow *scan = [BRSFormRow rowWithID:@"scanCode" style:BRSFormRowButton title:T(@"Scan QR Code")];
	scan.image		 = [UIImage systemImageNamed:@"qrcode.viewfinder"];
	scan.enabled	 = BRSQRScannerViewController.cameraAccess != BRSCameraAccessNone;
	scan.action		 = ^(BRSFormRow *row) {
	  [weak scan];
	};
	BRSFormRow *image = [BRSFormRow rowWithID:@"chooseImage" style:BRSFormRowButton title:T(@"Choose Image…")];
	image.image		  = [UIImage systemImageNamed:@"photo"];
	image.action	  = ^(BRSFormRow *row) {
	  [weak chooseImage];
	};
	[sections addObject:[BRSFormSection sectionWithID:@"sources" rows:@[ scan, image ]]];

	BRSFormRow *code = [_joinPage rowWithID:BRSOnboardingCodeRow];
	if (!code) {
		code			 = [BRSFormRow rowWithID:BRSOnboardingCodeRow style:BRSFormRowArea title:T(@"Code")];
		code.placeholder = T(@"beresta:1:… or XXXXX-XXXXX-…");
		code.changed	 = ^(BRSFormRow *row) {
		  [weak joinCodeChanged];
		};
		code.pastedImage = ^(UIImage *img) {
		  [weak joinWithImage:img];
		};
	}
	NSMutableArray *codeRows = [NSMutableArray arrayWithObject:code];
	if (_codeMessage) {
		BRSFormRow *status = noteRow(BRSOnboardingStatusRow, _codeError ? @"exclamationmark.triangle.fill" : @"checkmark.circle.fill",
				_codeError ? UIColor.systemOrangeColor : UIColor.systemGreenColor, _codeMessage);
		[codeRows addObject:status];
	}
	[sections addObject:[BRSFormSection sectionWithID:@"code" rows:codeRows]];

	if (_joinProblem)
		[sections addObject:[BRSFormSection sectionWithID:@"problem" rows:@[ [self problemRow:_joinProblem] ]]];
	if (_code.showsStorage)
		[sections addObject:[_joinForm sectionWithID:@"storage" header:nil]];
	_joinPage.sections	= sections;
	_joinButton.enabled = _code.key != nil;
}

- (void)joinCodeChanged {
	NSString *text = [_joinPage rowWithID:BRSOnboardingCodeRow].text ?: @"";
	// a paste, a scan or an image puts the whole code at once: then on to its credentials, not
	// while it is typed (the typing would go on in another field)
	const BOOL at_once = text.length > _lastCode.length + 1;
	_lastCode		   = text;
	[self takeCode:[BRSJoinCode codeWithText:text] focus:at_once];
}

- (void)takeCode:(BRSJoinCode *)code focus:(BOOL)focus {
	_code		 = code;
	_codeMessage = code.message;
	_codeError	 = code.isError;
	if (code.settings) {
		// the storage comes with the code: only credentials are typed here
		_joinForm.settings	 = code.settings;
		_joinForm.kindLocked = YES;
	} else if (code.key)
		_joinForm.kindLocked = NO;
	[self updateJoin];
	if (focus && code.kind == BRSJoinCodeCredentials)
		[_joinPage focusRow:_joinForm.credentialsRow ?: @""];
	if (code.message)
		UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, code.message);
}

// an image chosen or pasted: its QR code's text goes into the field
- (void)joinWithImage:(UIImage *)image {
	BRSJoinCode *code = [BRSJoinCode codeWithImage:image];
	if (code.kind == BRSJoinCodeNoQRCode) {
		// the code of the field stays as it was
		_codeMessage = code.message;
		_codeError	 = YES;
		[self updateJoin];
		UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, code.message);
		return;
	}
	[self putCode:code.text];
}

- (void)putCode:(NSString *)text {
	BRSFormRow *row = [_joinPage rowWithID:BRSOnboardingCodeRow];
	row.text		= text;
	_lastCode		= text ?: @"";
	[_joinPage reconfigureRows:@[ BRSOnboardingCodeRow ]];
	[self takeCode:[BRSJoinCode codeWithText:text] focus:YES];
}

- (void)scan {
	switch (BRSQRScannerViewController.cameraAccess) {
	case BRSCameraAccessNone:
		return;
	case BRSCameraAccessDenied: {
		UIAlertController *alert = [UIAlertController alertControllerWithTitle:T(@"Allow Beresta to use the camera in Settings.")
																	   message:nil
																preferredStyle:UIAlertControllerStyleAlert];
		[alert addAction:[UIAlertAction actionWithTitle:T(@"Cancel") style:UIAlertActionStyleCancel handler:nil]];
		UIAlertAction *settings =
				[UIAlertAction actionWithTitle:T(@"Settings")
										 style:UIAlertActionStyleDefault
									   handler:^(UIAlertAction *a) {
										 [UIApplication.sharedApplication openURL:[NSURL URLWithString:UIApplicationOpenSettingsURLString]
																		  options:@{}
																completionHandler:nil];
									   }];
		[alert addAction:settings];
		alert.preferredAction = settings;
		[self presentViewController:alert animated:YES completion:nil];
		return;
	}
	case BRSCameraAccessAllowed:
		break;
	}
	__weak typeof(self) weak = self;
	[self presentViewController:[BRSQRScannerViewController scannerWithCompletion:^(NSString *text) {
	  if (text)
		  [weak putCode:text];
	}]
					   animated:YES
					 completion:nil];
}

- (void)chooseImage {
	PHPickerConfiguration *c  = [[PHPickerConfiguration alloc] init];
	c.filter				  = PHPickerFilter.imagesFilter;
	c.selectionLimit		  = 1;
	PHPickerViewController *p = [[PHPickerViewController alloc] initWithConfiguration:c];
	p.delegate				  = self;
	[self presentViewController:p animated:YES completion:nil];
}

- (void)picker:(PHPickerViewController *)picker didFinishPicking:(NSArray<PHPickerResult *> *)results {
	[picker dismissViewControllerAnimated:YES completion:nil];
	NSItemProvider *item = results.firstObject.itemProvider;
	if (![item canLoadObjectOfClass:UIImage.class])
		return;
	__weak typeof(self) weak = self;
	[item loadObjectOfClass:UIImage.class
			completionHandler:^(id<NSItemProviderReading> object, NSError *error) {
			  dispatch_async(dispatch_get_main_queue(), ^{
				[weak joinWithImage:[(id)object isKindOfClass:UIImage.class] ? (UIImage *)object : nil];
			  });
			}];
}

- (void)join {
	if (!_code.key)
		return;
	BRSSyncSettings *s = _joinForm.settings;
	NSString *problem  = BRSStorageProblem(s);
	if (problem) {
		_joinProblem = problem;
		[self updateJoin];
		[_joinPage focusRow:_joinForm.firstEmptyRow ?: @""];
		UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, problem);
		return;
	}
	// the controller's first round (a whole one) brings the library
	[self finishWithKey:_code.key settings:s];
}

@end
