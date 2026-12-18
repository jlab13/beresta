#import "Sync/BRSSettingsViewController.h"

#import <LocalAuthentication/LocalAuthentication.h>

#import "Sync/BRSPairing.h"
#import "Sync/BRSSyncUI.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)

NSString *const BRSSettingsStatusRow	  = @"syncStatusDetail";
NSString *const BRSSettingsSyncNowRow	  = @"syncNow";
NSString *const BRSSettingsSaveRow		  = @"checkAndSave";
NSString *const BRSSettingsTurnOffRow	  = @"turnOffSync";
NSString *const BRSSettingsRecoveryKeyRow = @"showRecoveryKey";
NSString *const BRSSettingsPairingRow	  = @"showPairing";


static BRSFormRow *noteRow(NSString *identifier, NSString *symbol, UIColor *tint, NSString *text) {
	BRSFormRow *row = [BRSFormRow rowWithID:identifier style:BRSFormRowLabel title:nil];
	row.image		= [UIImage systemImageNamed:symbol];
	row.tint		= tint;
	row.text		= text;
	return row;
}


/* ==== the recovery key ==== */

BRSFormViewController *BRSRecoveryKeyPage(NSData *key) {
	BRSFormViewController *page				  = [[BRSFormViewController alloc] init];
	page.title								  = T(@"Recovery Key");
	page.navigationItem.largeTitleDisplayMode = UINavigationItemLargeTitleDisplayModeNever;
	BRSFormRow *keyRow						  = [BRSFormRow rowWithID:@"recoveryKey" style:BRSFormRowView title:nil];
	BRSRecoveryKeyView *view				  = [[BRSRecoveryKeyView alloc] initWithRecoveryKey:[BRSPairing recoveryKeyForKey:key]];
	view.host								  = page;
	keyRow.view								  = view;
	BRSFormSection *keySection				  = [BRSFormSection sectionWithID:@"key" rows:@[ keyRow ]];
	keySection.footer						  = BRSDeviceText(
			T(@"With this key your notes open on a new device, or on this iPhone again if it is lost or replaced. "
			  @"Beresta has no copy of it and cannot restore it for you."),
			T(@"With this key your notes open on a new device, or on this iPad again if it is lost or replaced. Beresta has no copy of "
			  @"it and cannot restore it for you."));
	page.sections = @[
		keySection,
		[BRSFormSection
				sectionWithID:@"warning"
						 rows:@[ noteRow(@"keyWarning", @"exclamationmark.triangle.fill", UIColor.systemOrangeColor,
									  T(@"Keep it safe and private: anyone who has it can read your notes. A password manager, or a "
										@"printout in a safe place, is a good home for it.")) ]],
	];
	return page;
}


/* ==== adding a device ==== */

BRSFormViewController *BRSPairingPage(NSData *key, BRSSyncSettings *settings) {
	BRSFormViewController *page				  = [[BRSFormViewController alloc] init];
	page.title								  = T(@"Add Another Device");
	page.navigationItem.largeTitleDisplayMode = UINavigationItemLargeTitleDisplayModeNever;
	BRSFormRow *intro						  = [BRSFormRow rowWithID:@"pairingIntro" style:BRSFormRowLabel title:nil];
	intro.text =
			T(@"On the new device, open Beresta and choose “Join an Existing Library”. Scan this code there, or copy the text below and "
			  @"paste it.");
	intro.plain		 = YES;
	BRSFormRow *code = [BRSFormRow rowWithID:@"pairing" style:BRSFormRowView title:nil];
	code.view		 = [[BRSPairingCodeView alloc] initWithPairingText:[BRSPairing pairingTextForKey:key storageURI:settings.publicURI]];
	NSMutableArray *notes = [NSMutableArray array];
	NSString *note		  = nil;
	switch (settings.kind) {
	case BRSStorageKindNone:
		note = T(@"Sync is off, so the code carries only the key. Set up the same storage on both devices to sync them.");
		break;
	case BRSStorageKindFolder:
		note = T(@"The new device needs the same folder, kept in sync by iCloud Drive, Dropbox or Syncthing. If its path there differs, "
				 @"choose it when joining.");
		break;
	case BRSStorageKindS3:
		note = T(@"The S3 access keys are not in the code: type them on the new device.");
		break;
	case BRSStorageKindWebDAV:
		note = T(@"The WebDAV user and password are not in the code: type them on the new device.");
		break;
	case BRSStorageKindRelay:
		break;
	}
	if (note)
		[notes addObject:noteRow(@"pairingNote", @"info.circle", UIColor.secondaryLabelColor, note)];
	[notes addObject:noteRow(@"pairingWarning", @"exclamationmark.triangle.fill", UIColor.systemOrangeColor,
							 T(@"The code holds the key to your notes: show it only to your own devices, and don't send it through apps "
							   @"you don't trust."))];
	page.sections = @[
		[BRSFormSection sectionWithID:@"intro" rows:@[ intro ]],
		[BRSFormSection sectionWithID:@"code" rows:@[ code ]],
		[BRSFormSection sectionWithID:@"notes" rows:notes],
	];
	return page;
}


/* ==== Settings ==== */

@implementation BRSSettingsViewController {
	BRSLibrary *_library;
	BRSSyncController *_sync;
	BRSStorageForm *_form;
	BOOL _checking; // Check and Save: the round that follows tells how it went
	id _observer;
	NSTimer *_tick;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library sync:(BRSSyncController *)sync {
	if (!(self = [super initWithNibName:nil bundle:nil]))
		return nil;
	_library								  = library;
	_sync									  = sync;
	NSNumber *ask							  = [NSUserDefaults.standardUserDefaults objectForKey:@"BRSDeviceAuth"];
	_asksForOwner							  = ask ? ask.boolValue : YES;
	self.title								  = T(@"Settings");
	self.navigationItem.largeTitleDisplayMode = UINavigationItemLargeTitleDisplayModeNever;
	UIBarButtonItem *done					  = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemDone
																							  target:self
																							  action:@selector(done:)];
	done.accessibilityIdentifier			  = @"settingsDone";
	self.navigationItem.rightBarButtonItem	  = done;

	_form					 = [[BRSStorageForm alloc] initWithNoneTitle:T(@"Off")];
	_form.settings			 = sync ? sync.settings : [[BRSSyncSettings alloc] init];
	__weak typeof(self) weak = self;
	_form.onChange			 = ^(BOOL kindChanged) {
	  typeof(self) me = weak;
	  if (!me)
		  return;
	  const BOOL had = me->_problem != nil;
	  me->_problem	 = nil;
	  if (kindChanged) {
		  [me rebuild];
		  [me focusRow:me->_form.firstEmptyRow ?: @""];
	  } else if (had)
		  [me updateStatus];
	};
	_form.onFocus = ^(NSString *row) {
	  [weak focusRow:row];
	};
	if (sync)
		_observer = [NSNotificationCenter.defaultCenter addObserverForName:BRSSyncStatusDidChangeNotification
																	object:sync
																	 queue:nil
																usingBlock:^(NSNotification *n) {
																  [weak syncChanged];
																}];
	[self rebuild];
	return self;
}

- (void)dealloc {
	if (_observer)
		[NSNotificationCenter.defaultCenter removeObserver:_observer];
	[_tick invalidate];
}

+ (void)showFrom:(UIViewController *)vc library:(BRSLibrary *)library sync:(BRSSyncController *)sync page:(BRSSettingsPage)page {
	UIViewController *top = vc.viewIfLoaded.window.rootViewController ?: vc;
	while (top.presentedViewController && !top.presentedViewController.isBeingDismissed)
		top = top.presentedViewController;
	if ([top isKindOfClass:UINavigationController.class] &&
			[((UINavigationController *)top).viewControllers.firstObject isKindOfClass:BRSSettingsViewController.class]) {
		UINavigationController *nav			= (UINavigationController *)top;
		BRSSettingsViewController *settings = nav.viewControllers.firstObject;
		[nav popToRootViewControllerAnimated:page == BRSSettingsPageMain];
		[settings openPage:page];
		return;
	}
	BRSSettingsViewController *settings = [[BRSSettingsViewController alloc] initWithLibrary:library sync:sync];
	UINavigationController *nav			= [[UINavigationController alloc] initWithRootViewController:settings];
	// a sheet in the middle of an iPad, from the bottom of an iPhone
	nav.modalPresentationStyle = UIModalPresentationFormSheet;
	[top presentViewController:nav
					  animated:YES
					completion:^{
					  [settings openPage:page];
					}];
}

- (void)viewWillAppear:(BOOL)animated {
	[super viewWillAppear:animated];
	[self updateStatus];
	if (!_tick) {
		__weak typeof(self) weak = self;
		// "2 min ago" grows older while nothing happens
		_tick			= [NSTimer scheduledTimerWithTimeInterval:30
														  repeats:YES
															block:^(NSTimer *t) {
													[weak updateStatus];
															}];
		_tick.tolerance = 5;
	}
}

- (void)viewDidAppear:(BOOL)animated {
	[super viewDidAppear:animated];
	// credentials refused: straight to the field that needs them
	if (_sync.status == BRSSyncStatusFailed && _sync.lastError.code == BRS_ERR_AUTH && self.navigationController.topViewController == self)
		[self focusRow:_form.credentialsRow ?: @""];
}

- (void)viewDidDisappear:(BOOL)animated {
	[super viewDidDisappear:animated];
	if (!self.navigationController || self.navigationController.isBeingDismissed) {
		[_tick invalidate];
		_tick = nil;
	}
}

- (void)done:(id)sender {
	[self.view endEditing:YES];
	[self.presentingViewController dismissViewControllerAnimated:YES completion:nil];
}


/* ==== the rows ==== */

- (void)rebuild {
	__weak typeof(self) weak = self;
	BRSFormRow *status		 = [BRSFormRow rowWithID:BRSSettingsStatusRow style:BRSFormRowLabel title:nil];
	BRSFormRow *now			 = [BRSFormRow rowWithID:BRSSettingsSyncNowRow style:BRSFormRowButton title:T(@"Sync Now")];
	now.image				 = [UIImage systemImageNamed:@"arrow.clockwise"];
	now.action				 = ^(BRSFormRow *row) {
	  [weak syncNow];
	};
	BRSFormSection *state = [BRSFormSection sectionWithID:@"status" rows:@[ status, now ]];
	state.header		  = T(@"Sync");
	state.footer = BRSDeviceText(T(@"Beresta encrypts the notes on this iPhone and keeps them in a storage that your devices share. You "
								   @"choose the storage; it never sees what your notes say."),
			T(@"Beresta encrypts the notes on this iPad and keeps them in a storage that your devices share. You choose the "
			  @"storage; it never sees what your notes say."));

	BRSFormRow *save = [BRSFormRow rowWithID:BRSSettingsSaveRow style:BRSFormRowButton title:T(@"Check and Save")];
	save.action		 = ^(BRSFormRow *row) {
	  [weak checkAndSave];
	};
	BRSFormRow *off = [BRSFormRow rowWithID:BRSSettingsTurnOffRow style:BRSFormRowButton title:T(@"Turn Off Sync")];
	off.destructive = YES;
	off.action		= ^(BRSFormRow *row) {
	  [weak turnOff];
	};

	BRSFormRow *key = [BRSFormRow rowWithID:BRSSettingsRecoveryKeyRow style:BRSFormRowLink title:T(@"Recovery Key")];
	key.image		= [UIImage systemImageNamed:@"key"];
	key.action		= ^(BRSFormRow *row) {
	  [weak openPage:BRSSettingsPageRecoveryKey];
	};
	BRSFormRow *pair = [BRSFormRow rowWithID:BRSSettingsPairingRow style:BRSFormRowLink title:T(@"Add Another Device")];
	pair.image		 = [UIImage systemImageNamed:@"qrcode"];
	pair.action		 = ^(BRSFormRow *row) {
	  [weak openPage:BRSSettingsPagePairing];
	};
	BRSFormSection *keys = [BRSFormSection sectionWithID:@"keys" rows:@[ key, pair ]];
	keys.footer			 = T(@"The recovery key and the code for another device open your notes: Beresta asks for your passcode before "
							 @"it shows them.");

	NSDictionary *info	= NSBundle.mainBundle.infoDictionary;
	BRSFormRow *version = [BRSFormRow rowWithID:@"version" style:BRSFormRowValue title:T(@"Version")];
	version.text = [NSString stringWithFormat:@"%@ (%@)", info[@"CFBundleShortVersionString"] ?: @"", info[@"CFBundleVersion"] ?: @""];

	self.sections = @[
		state,
		[_form sectionWithID:@"storage" header:nil],
		[BRSFormSection sectionWithID:@"save" rows:@[ save, off ]],
		keys,
		[BRSFormSection sectionWithID:@"about" rows:@[ version ]],
	];
	[self updateStatus];
}

- (void)updateStatus {
	BRSFormRow *row = [self rowWithID:BRSSettingsStatusRow];
	if (!row)
		return;
	BRSSyncController *sync = _sync;
	UIColor *tint			= nil;
	NSString *symbol		= BRSSyncStatusSymbol(sync, &tint);
	NSString *text			= BRSSyncStatusDetail(sync, _checking);
	if (_problem) {
		text   = _problem;
		symbol = @"exclamationmark.triangle.fill";
		tint   = UIColor.systemOrangeColor;
	} else if (sync.status == BRSSyncStatusIdle)
		tint = UIColor.systemGreenColor;
	row.text		= text;
	row.image		= [UIImage systemImageNamed:symbol];
	row.tint		= tint;
	row.busy		= !_problem && sync.status == BRSSyncStatusRunning;
	_statusText		= text;
	BRSFormRow *now = [self rowWithID:BRSSettingsSyncNowRow];
	now.enabled		= sync && (sync.status == BRSSyncStatusIdle || sync.status == BRSSyncStatusFailed);
	BRSFormRow *off = [self rowWithID:BRSSettingsTurnOffRow];
	off.enabled		= sync && sync.status != BRSSyncStatusOff;
	[self reconfigureRows:@[ BRSSettingsStatusRow, BRSSettingsSyncNowRow, BRSSettingsTurnOffRow ]];
}

- (void)syncChanged {
	if (_checking && _sync.status != BRSSyncStatusRunning) {
		_checking = NO;
		if (_sync.status == BRSSyncStatusFailed && _sync.lastError.code == BRS_ERR_AUTH)
			[self focusRow:_form.credentialsRow ?: @""];
	}
	[self updateStatus];
	if (_sync.status == BRSSyncStatusFailed && _sync.lastError)
		UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, _sync.lastError.localizedDescription);
}


/* ==== the buttons ==== */

- (BRSSyncSettings *)formSettings {
	return _form.settings;
}

- (void)setFormSettings:(BRSSyncSettings *)settings {
	_form.settings = settings;
	[self rebuild];
}

- (void)syncNow {
	[_sync syncNow];
}

- (void)checkAndSave {
	[self.view endEditing:YES];
	BRSSyncSettings *s = _form.settings;
	if (s.kind == BRSStorageKindNone) {
		[self turnOff];
		return;
	}
	_problem = [s problem];
	if (_problem) {
		[self updateStatus];
		[self focusRow:_form.firstEmptyRow ?: @""];
		UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, _problem);
		return;
	}
	NSError *error = nil;
	_checking	   = YES;
	if (![_sync applySettings:s error:&error]) {
		_checking = NO;
		_problem  = error.localizedDescription ?: T(@"The storage settings are not valid.");
	}
	_form.settings = _sync.settings ?: s;
	[self rebuild];
}

- (void)turnOff {
	BRSSyncSettings *s = _sync.settings ?: [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindNone;
	NSError *error	   = nil;
	_checking		   = NO;
	_problem		   = [_sync applySettings:s error:&error] ? nil : error.localizedDescription;
	_form.settings	   = _sync.settings ?: s;
	[self rebuild];
}


/* ==== the pages of the key ==== */

- (void)openPage:(BRSSettingsPage)page {
	if (page == BRSSettingsPageMain)
		return;
	__weak typeof(self) weak = self;
	void (^show)(void)		 = ^{
	  typeof(self) me = weak;
	  if (!me || !me->_library.key)
		  return;
	  [me.view endEditing:YES];
	  BRSFormViewController *vc = page == BRSSettingsPageRecoveryKey
										  ? BRSRecoveryKeyPage(me->_library.key)
										  : BRSPairingPage(me->_library.key, me->_sync.settings ?: [[BRSSyncSettings alloc] init]);
	  [me.navigationController pushViewController:vc animated:YES];
	};
	if (!_asksForOwner) {
		show();
		return;
	}
	// the key opens the notes: the owner of the device sees it, as with the passwords of Settings
	LAContext *context = [[LAContext alloc] init];
	NSError *error	   = nil;
	if (![context canEvaluatePolicy:LAPolicyDeviceOwnerAuthentication error:&error]) {
		// no passcode set: nothing to ask
		show();
		return;
	}
	[context evaluatePolicy:LAPolicyDeviceOwnerAuthentication
			localizedReason:T(@"Unlock to see the key to your notes.")
					  reply:^(BOOL ok, NSError *e) {
						dispatch_async(dispatch_get_main_queue(), ^{
						  if (ok)
							  show();
						});
					  }];
}

@end
