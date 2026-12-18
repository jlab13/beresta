// THROWAWAY: a stand-in for the iOS BRSSyncController (URLSession), which another branch writes,
// so that the onboarding and settings screens build and their tests run. It syncs nothing: the
// status follows the settings (off or idle). Delete it when the real controller is merged.

#import "Sync/BRSSyncController.h"

NSNotificationName const BRSSyncStatusDidChangeNotification = @"BRSSyncStatusDidChange";

NSError *BRSSyncErrorMake(int rc) { return BRSErrorMake(rc); }

@implementation BRSSyncController {
	BRSLibrary *_library;
	NSUserDefaults *_defaults;
	id<BRSSecretStore> _secrets;
	BRSSyncSettings *_settings;
}

- (instancetype)initWithLibrary:(BRSLibrary *)library {
	return [self initWithLibrary:library defaults:BRSSyncSettings.standardDefaults secrets:BRSSyncSettings.standardSecrets];
}

- (instancetype)initWithLibrary:(BRSLibrary *)library defaults:(NSUserDefaults *)defaults secrets:(id<BRSSecretStore>)secrets {
	if ((self = [super init])) {
		_library  = library;
		_defaults = defaults;
		_secrets  = secrets;
		_settings = [BRSSyncSettings loadFromDefaults:defaults secrets:secrets];
	}
	return self;
}

- (BRSSyncSettings *)settings {
	return [_settings copy];
}

- (void)setStatus:(BRSSyncStatus)status {
	_status = status;
	[NSNotificationCenter.defaultCenter postNotificationName:BRSSyncStatusDidChangeNotification object:self];
}

- (void)start {
	self.status = _settings.kind == BRSStorageKindNone ? BRSSyncStatusOff : BRSSyncStatusIdle;
}

- (void)stop {
	self.status = BRSSyncStatusOff;
}

- (void)syncNow {
}

- (BOOL)applySettings:(BRSSyncSettings *)settings error:(NSError **)error {
	if (settings.kind != BRSStorageKindNone && !settings.storageURI) {
		if (error)
			*error = BRSSyncErrorMake(BRS_ERR_INVALID);
		return NO;
	}
	if (![settings saveToDefaults:_defaults secrets:_secrets error:error])
		return NO;
	_settings  = [settings copy];
	_lastError = nil;
	[self start];
	return YES;
}

@end
