#import "Sync/BRSOnboardingWindowController.h"

#include <beresta/beresta.h>

#import "Core/BRSKeychain.h"

// placeholder: Sync/ is written by its own agent; for now a new library with a new key

@implementation BRSOnboardingWindowController

+ (void)runWithCompletion:(void (^)(NSData *))completion {
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	NSData *data = [NSData dataWithBytes:key length:sizeof key];
	memset(key, 0, sizeof key);
	NSError *error = nil;
	completion([BRSKeychain saveKey:data error:&error] ? data : nil);
}

@end
