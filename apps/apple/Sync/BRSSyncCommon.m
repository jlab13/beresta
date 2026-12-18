#import "Core/BRSPlatform.h"
#import "Sync/BRSSyncController.h"

/* =========================================================
 * what the two sync controllers (macOS: brs_lib_sync_start, iOS: URLSession) share: the
 * notification of their status and the messages of a round's errors
 * ========================================================= */

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)

NSNotificationName const BRSSyncStatusDidChangeNotification = @"BRSSyncStatusDidChange";

// "this Mac", "this iPhone", "this iPad": the device whose history forked
static NSString *forkedMessage(void) {
#if TARGET_OS_OSX
	return T(@"The history of this Mac forked while syncing. Beresta will try again later.");
#else
	return UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad
				   ? T(@"The history of this iPad forked while syncing. Beresta will try again later.")
				   : T(@"The history of this iPhone forked while syncing. Beresta will try again later.");
#endif
}

NSError *BRSSyncErrorMake(int rc) {
	NSString *msg = nil;
	switch (rc) {
	case BRS_ERR_CRYPTO:
		msg = T(@"This storage belongs to another library: its notes were encrypted with another key.");
		break;
	case BRS_ERR_AUTH:
		msg = T(@"The storage refused the credentials. Check them in Settings.");
		break;
	case BRS_ERR_NET:
		msg = T(@"The storage cannot be reached. Beresta will try again.");
		break;
	case BRS_ERR_CONFLICT:
		msg = forkedMessage();
		break;
	case BRS_ERR_CORRUPT:
		msg = T(@"A note restored from a backup could not be rebuilt. Nothing was changed.");
		break;
	case BRS_ERR_VERSION:
		msg = T(@"The storage was written by a newer version of Beresta. Update the app.");
		break;
	case BRS_ERR_INVALID:
		msg = T(@"The storage settings are not valid.");
		break;
	default:
		return BRSErrorMake(rc);
	}
	return [NSError errorWithDomain:BRSErrorDomain
							   code:rc
						   userInfo:@{
							   NSLocalizedDescriptionKey : msg,
							   NSDebugDescriptionErrorKey : [NSString stringWithUTF8String:brs_strerror(rc)],
						   }];
}
