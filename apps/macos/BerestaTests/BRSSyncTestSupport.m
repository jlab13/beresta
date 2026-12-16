#import "BRSSyncTestSupport.h"

@implementation BRSMemorySecrets

- (instancetype)init {
	if ((self = [super init]))
		_items = [NSMutableDictionary dictionary];
	return self;
}

- (NSString *)secretForAccount:(NSString *)account {
	return _items[account];
}

- (BOOL)setSecret:(NSString *)secret forAccount:(NSString *)account error:(NSError **)error {
	_items[account] = secret;
	return YES;
}

@end

static NSMutableDictionary<NSValue *, NSString *> *suites;

NSUserDefaults *BRSTestDefaults(void) {
	NSString *name			 = [@"net.jlab13.beresta.tests." stringByAppendingString:NSUUID.UUID.UUIDString];
	NSUserDefaults *defaults = [[NSUserDefaults alloc] initWithSuiteName:name];
	if (!suites)
		suites = [NSMutableDictionary dictionary];
	suites[[NSValue valueWithNonretainedObject:defaults]] = name;
	return defaults;
}

void BRSRemoveDefaults(NSUserDefaults *defaults) {
	NSValue *k	   = [NSValue valueWithNonretainedObject:defaults];
	NSString *name = suites[k];
	if (!name)
		return;
	[defaults removePersistentDomainForName:name];
	[suites removeObjectForKey:k];
}

NSData *BRSTestKey(void) {
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	return [NSData dataWithBytes:key length:sizeof key];
}

BRSLibrary *BRSTestLibrary(NSString *dir, NSString *name, NSData *key) {
	NSError *error = nil;
	return [BRSLibrary openAtPath:[[dir stringByAppendingPathComponent:name] stringByAppendingPathComponent:@"lib.db"]
							  key:key
					   deviceName:name
							error:&error];
}

BOOL BRSSpinUntil(NSTimeInterval timeout, BOOL (^cond)(void)) {
	NSDate *end = [NSDate dateWithTimeIntervalSinceNow:timeout];
	while (!cond() && end.timeIntervalSinceNow > 0)
		[NSRunLoop.mainRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
	return cond();
}
