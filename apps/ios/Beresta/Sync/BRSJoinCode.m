#import "Sync/BRSJoinCode.h"

#include <beresta/beresta.h>

#import "Sync/BRSPairing.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)


@implementation BRSJoinCode

+ (instancetype)codeWithText:(NSString *)text {
	BRSJoinCode *c = [[self alloc] init];
	c->_text	   = [text copy];
	NSString *t	   = [text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
	if (!t.length) {
		c->_kind = BRSJoinCodeEmpty;
		return c;
	}
	NSString *uri  = nil;
	NSError *error = nil;
	c->_key		   = [BRSPairing keyFromText:t storageURI:&uri error:&error];
	if (!c->_key) {
		c->_kind	= BRSJoinCodeInvalid;
		c->_message = error.localizedDescription;
		c->_isError = YES;
		return c;
	}
	c->_showsStorage = YES;
	if (!uri) {
		c->_kind	= BRSJoinCodeRecoveryKey;
		c->_message = T(@"The recovery key is right. Choose the storage where your notes are.");
		return c;
	}
	if (!uri.length) {
		c->_kind	= BRSJoinCodeNoStorage;
		c->_message = T(@"The code is right. The other device does not sync yet: choose the storage below, or set it up later.");
		return c;
	}
	BRSSyncSettings *s = [BRSSyncSettings settingsWithURI:uri];
	if (s.kind == BRSStorageKindFolder) {
		// a folder that a Mac shares through iCloud Drive or Dropbox: an iOS app sees no such path
		c->_kind = BRSJoinCodeFolder;
		c->_message =
				T(@"The key is right, but Beresta on iPhone and iPad cannot sync through a folder. Choose another storage below, or set "
				  @"it up later.");
		c->_isError = YES;
		return c;
	}
	if (!s) {
		c->_kind	= BRSJoinCodeUnknownStorage;
		c->_message = T(@"The key is right, but this version of Beresta does not know the code's storage. Choose one below.");
		c->_isError = YES;
		return c;
	}
	c->_settings  = s;
	c->_locksKind = YES;
	if (s.needsCredentials) {
		c->_kind	= BRSJoinCodeCredentials;
		c->_message = T(@"The code is right. Type the storage's credentials below: they never travel in the code.");
	} else {
		c->_kind	= BRSJoinCodeStorage;
		c->_message = T(@"The code is right. Its storage is filled in below.");
	}
	return c;
}

+ (instancetype)codeWithImage:(UIImage *)image {
	NSString *text = image ? [BRSPairing textOfQRCodeInImage:image] : nil;
	if (text)
		return [self codeWithText:text];
	BRSJoinCode *c = [[self alloc] init];
	c->_kind	   = BRSJoinCodeNoQRCode;
	c->_message	   = T(@"No QR code was found in this image. Try a sharper screenshot, or paste the text.");
	c->_isError	   = YES;
	return c;
}

@end


NSString *BRSStorageProblem(BRSSyncSettings *s) {
	if (s.kind == BRSStorageKindNone)
		return nil;
	NSString *problem = [s problem];
	if (problem)
		return problem;
	// the core reads the URI as the controller will (a relay's secret does not matter here);
	// without libcurl (iOS) a network storage stops at BRS_ERR_STATE once its URI is read
	brs_storage_t *st = NULL;
	const int rc	  = brs_storage_open(s.storageURI.UTF8String, "0000000000000000000000000000000000000000000000000000000000000000", &st);
	brs_storage_free(st);
	return rc < 0 && rc != BRS_ERR_STATE ? T(@"These settings do not make a storage that Beresta can use.") : nil;
}
