// the first run (docs/ui.md §2.5): the codes of Join row by row, the check of a storage, and the
// pages driven through what their buttons do, with the key and the settings in the test's own
// places (never the Keychain)

#import <XCTest/XCTest.h>

#import "Core/BRSKeychain.h"
#import "Core/BRSLibrary.h"
#import "Sync/BRSJoinCode.h"
#import "Sync/BRSOnboardingViewController.h"
#import "Sync/BRSPairing.h"
#import "Sync/BRSSyncUI.h"
#import "beresta/beresta.h"

#define T(s) NSLocalizedStringFromTable(s, @"Sync", nil)

// secrets in memory (the Keychain's stand-in)
@interface BRSOnboardingSecrets : NSObject <BRSSecretStore>
@property NSMutableDictionary<NSString *, NSString *> *items;
@end

@implementation BRSOnboardingSecrets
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

static NSData *newKey(void) {
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	return [NSData dataWithBytes:key length:sizeof key];
}

@interface BRSOnboardingTests : XCTestCase
@end

@implementation BRSOnboardingTests {
	NSString *_suite;
	NSUserDefaults *_defaults;
	BRSOnboardingSecrets *_secrets;
	UIWindow *_window;
	NSData *_done;		// what the completion took
	NSString *_refusal; // why it does not take a key
}

- (void)setUp {
	_suite	  = [@"BRSOnboardingTests." stringByAppendingString:NSUUID.UUID.UUIDString];
	_defaults = [[NSUserDefaults alloc] initWithSuiteName:_suite];
	_secrets  = [[BRSOnboardingSecrets alloc] init];
}

- (void)tearDown {
	_window.hidden = YES;
	_window		   = nil;
	[_defaults removePersistentDomainForName:_suite];
}

- (BRSOnboardingViewController *)flow {
	__weak typeof(self) weak		= self;
	BRSOnboardingViewController *vc = [[BRSOnboardingViewController alloc] initWithCompletion:^BOOL(NSData *key, NSError **error) {
	  typeof(self) me = weak;
	  if (me->_refusal) {
		  *error = [NSError errorWithDomain:BRSErrorDomain code:BRS_ERR_CRYPTO userInfo:@{NSLocalizedDescriptionKey : me->_refusal}];
		  return NO;
	  }
	  me->_done = key;
	  return YES;
	}];
	vc.defaults						= _defaults;
	vc.secrets						= _secrets;
	UIWindowScene *scene			= (UIWindowScene *)UIApplication.sharedApplication.connectedScenes.anyObject;
	_window							= [[UIWindow alloc] initWithWindowScene:scene];
	_window.rootViewController		= vc;
	[_window makeKeyAndVisible];
	[self spin];
	return vc;
}

// the pushes' animations and the lists' snapshots
- (void)spin {
	[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.6]];
}

- (BRSFormViewController *)top:(BRSOnboardingViewController *)vc {
	XCTAssertTrue([vc.topViewController isKindOfClass:BRSFormViewController.class]);
	return (BRSFormViewController *)vc.topViewController;
}


/* ==== the codes of Join (the table of §2.5) ==== */

- (void)testEmptyAndInvalid {
	for (NSString *text in @[ @"", @"  \n" ]) {
		BRSJoinCode *c = [BRSJoinCode codeWithText:text];
		XCTAssertEqual(c.kind, BRSJoinCodeEmpty);
		XCTAssertNil(c.message);
		XCTAssertFalse(c.showsStorage);
	}
	XCTAssertEqual([BRSJoinCode codeWithText:nil].kind, BRSJoinCodeEmpty);

	// not a code
	BRSJoinCode *c = [BRSJoinCode codeWithText:@"beresta:1:nonsense"];
	XCTAssertEqual(c.kind, BRSJoinCodeInvalid);
	XCTAssertTrue(c.isError);
	XCTAssertNil(c.key);
	XCTAssertFalse(c.showsStorage);
	XCTAssertEqualObjects(c.message, T(@"This is not a Beresta code, or it is damaged or cut short."));

	// a newer version's: on this device's kind
	c = [BRSJoinCode codeWithText:@"beresta:9:ABC"];
	XCTAssertEqual(c.kind, BRSJoinCodeInvalid);
	NSString *newer = UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad
							  ? T(@"This code was made by a newer version of Beresta. Update the app on this iPad.")
							  : T(@"This code was made by a newer version of Beresta. Update the app on this iPhone.");
	XCTAssertEqualObjects(c.message, newer);

	// a recovery key with a typo
	NSMutableString *typo = [[BRSPairing recoveryKeyForKey:newKey()] mutableCopy];
	[typo replaceCharactersInRange:NSMakeRange(0, 1) withString:[typo hasPrefix:@"A"] ? @"B" : @"A"];
	c = [BRSJoinCode codeWithText:typo];
	XCTAssertEqual(c.kind, BRSJoinCodeInvalid);
	XCTAssertEqualObjects(c.message, T(@"The recovery key has a typo. Check it and try again."));
}

- (void)testPairingTexts {
	NSData *key = newKey();

	// S3 and WebDAV: their credentials are typed here, the kind is the code's
	for (NSString *uri in @[
			 @"s3://notes/beresta?endpoint=https%3A%2F%2Facc.r2.cloudflarestorage.com&region=auto",
			 @"webdavs://dav.example.com/remote.php/dav/files/me/Beresta"
		 ]) {
		BRSJoinCode *c = [BRSJoinCode codeWithText:[BRSPairing pairingTextForKey:key storageURI:uri]];
		XCTAssertEqual(c.kind, BRSJoinCodeCredentials, @"%@", uri);
		XCTAssertEqualObjects(c.key, key);
		XCTAssertFalse(c.isError);
		XCTAssertTrue(c.showsStorage);
		XCTAssertTrue(c.locksKind);
		XCTAssertTrue(c.settings.needsCredentials);
		XCTAssertEqualObjects(c.message, T(@"The code is right. Type the storage's credentials below: they never travel in the code."));
	}

	// a relay: all of it in the code
	BRSJoinCode *c = [BRSJoinCode codeWithText:[BRSPairing pairingTextForKey:key storageURI:@"relays://relay.me.workers.dev"]];
	XCTAssertEqual(c.kind, BRSJoinCodeStorage);
	XCTAssertEqual(c.settings.kind, BRSStorageKindRelay);
	XCTAssertTrue(c.locksKind);
	XCTAssertEqualObjects(c.message, T(@"The code is right. Its storage is filled in below."));

	// a Mac's folder: no such path here, another storage is chosen
	c = [BRSJoinCode codeWithText:[BRSPairing pairingTextForKey:key storageURI:@"dir:/Users/me/Library/Mobile Documents/Beresta"]];
	XCTAssertEqual(c.kind, BRSJoinCodeFolder);
	XCTAssertEqualObjects(c.key, key);
	XCTAssertTrue(c.isError);
	XCTAssertTrue(c.showsStorage);
	XCTAssertFalse(c.locksKind);

	// a storage this version does not know
	c = [BRSJoinCode codeWithText:[BRSPairing pairingTextForKey:key storageURI:@"ftp://example.com/notes"]];
	XCTAssertEqual(c.kind, BRSJoinCodeUnknownStorage);
	XCTAssertTrue(c.isError);
	XCTAssertTrue(c.showsStorage);
	XCTAssertFalse(c.locksKind);

	// the other device does not sync
	c = [BRSJoinCode codeWithText:[BRSPairing pairingTextForKey:key storageURI:nil]];
	XCTAssertEqual(c.kind, BRSJoinCodeNoStorage);
	XCTAssertFalse(c.isError);
	XCTAssertFalse(c.locksKind);
	XCTAssertTrue(c.showsStorage);

	// the recovery key, as typed: any case, spaces and line breaks
	NSString *recovery = [BRSPairing recoveryKeyForKey:key];
	for (NSString *typed in
			@[ recovery, recovery.lowercaseString, [recovery stringByReplacingOccurrencesOfString:@"-" withString:@"\n"] ]) {
		c = [BRSJoinCode codeWithText:typed];
		XCTAssertEqual(c.kind, BRSJoinCodeRecoveryKey, @"%@", typed);
		XCTAssertEqualObjects(c.key, key);
		XCTAssertFalse(c.locksKind);
		XCTAssertTrue(c.showsStorage);
		XCTAssertEqualObjects(c.message, T(@"The recovery key is right. Choose the storage where your notes are."));
	}
}

- (void)testImages {
	// a QR code (a screenshot of the other device): its text
	NSString *text = [BRSPairing pairingTextForKey:newKey() storageURI:@"webdavs://dav.example.com/beresta"];
	UIImage *qr	   = [BRSPairing QRCodeForText:text size:240];
	XCTAssertNotNil(qr);
	BRSJoinCode *c = [BRSJoinCode codeWithImage:qr];
	XCTAssertEqual(c.kind, BRSJoinCodeCredentials);
	XCTAssertEqualObjects(c.text, text);

	// a picture without one
	UIGraphicsImageRenderer *r = [[UIGraphicsImageRenderer alloc] initWithSize:CGSizeMake(120, 120)];
	UIImage *blank			   = [r imageWithActions:^(UIGraphicsImageRendererContext *ctx) {
	  [UIColor.systemTealColor setFill];
	  [ctx fillRect:CGRectMake(0, 0, 120, 120)];
	}];
	c						   = [BRSJoinCode codeWithImage:blank];
	XCTAssertEqual(c.kind, BRSJoinCodeNoQRCode);
	XCTAssertTrue(c.isError);
	XCTAssertEqualObjects(c.message, T(@"No QR code was found in this image. Try a sharper screenshot, or paste the text."));
}

- (void)testStorageProblem {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	XCTAssertNil(BRSStorageProblem(s)); // none

	// the fields first (§8.2)
	s.kind = BRSStorageKindS3;
	XCTAssertEqualObjects(BRSStorageProblem(s), T(@"Enter the bucket."));
	s.s3Bucket = @"notes/beresta";
	XCTAssertEqualObjects(BRSStorageProblem(s), T(@"The bucket is a name without slashes: put the folder inside it into Prefix."));
	s.s3Bucket = @"notes";
	XCTAssertEqualObjects(BRSStorageProblem(s), T(@"Enter the access key and the secret key."));
	s.s3AccessKey = @"AK";
	s.s3SecretKey = @"SK";
	s.s3Endpoint  = @"https://acc.r2.cloudflarestorage.com";
	XCTAssertNil(BRSStorageProblem(s)); // the core reads its URI

	s.kind = BRSStorageKindWebDAV;
	XCTAssertEqualObjects(BRSStorageProblem(s),
			T(@"Enter the server's address, such as https://cloud.example.com/remote.php/dav/files/me/Beresta."));
	s.webdavURL = @"http://cloud.example.com/dav";
	XCTAssertEqualObjects(BRSStorageProblem(s), T(@"Use https://, or allow an unencrypted connection on a trusted network."));

	s.kind = BRSStorageKindRelay;
	XCTAssertEqualObjects(BRSStorageProblem(s), T(@"Enter the address of your relay, such as beresta-relay.me.workers.dev."));
	s.relayHost = @"relay.me.workers.dev";
	XCTAssertNil(BRSStorageProblem(s));
}

- (void)testStorageFormKinds {
	// no folder on iOS: a folder's settings show as none
	XCTAssertFalse([[BRSStorageForm kinds] containsObject:@(BRSStorageKindFolder)]);
	BRSStorageForm *form = [[BRSStorageForm alloc] initWithNoneTitle:@"Off"];
	BRSSyncSettings *s	 = [[BRSSyncSettings alloc] init];
	s.kind				 = BRSStorageKindFolder;
	s.folderPath		 = @"/tmp/x";
	form.settings		 = s;
	XCTAssertEqual(form.settings.kind, BRSStorageKindNone);

	s.kind			= BRSStorageKindWebDAV;
	s.webdavURL		= @"https://dav.example.com/beresta";
	s.webdavUser	= @"me";
	s.allowInsecure = YES;
	form.settings	= s;
	XCTAssertEqual(form.settings.kind, BRSStorageKindWebDAV);
	XCTAssertEqualObjects(form.settings.webdavURL, s.webdavURL);
	XCTAssertTrue(form.settings.allowInsecure);
	XCTAssertEqualObjects(form.firstEmptyRow, @"storage.webdavPassword");
	// the credentials' first field to fill (the user is there: the password)
	XCTAssertEqualObjects(form.credentialsRow, @"storage.webdavPassword");
	BRSFormSection *section = [form sectionWithID:@"storage" header:nil];
	XCTAssertEqual(section.rows.count, 5u); // kind, server, user, password, insecure
	XCTAssertEqualObjects(section.footer, form.hint);
}


/* ==== the pages ==== */

- (void)testCreate {
	BRSOnboardingViewController *vc = [self flow];
	[vc showCreate];
	[self spin];
	NSData *made = vc.createdKey;
	XCTAssertEqual(made.length, (NSUInteger)BRS_KEY_LEN);

	// the key on the page is the one made, and stays it when the page comes again
	BRSFormViewController *page = [self top:vc];
	BRSRecoveryKeyView *view	= (BRSRecoveryKeyView *)[page rowWithID:@"recoveryKey"].view;
	XCTAssertEqualObjects([BRSPairing keyFromText:view.recoveryKey storageURI:NULL error:NULL], made);
	[vc popViewControllerAnimated:NO];
	[vc showCreate];
	[self spin];
	XCTAssertEqualObjects(vc.createdKey, made);
	page = [self top:vc];

	// Continue only once the switch says the key is saved
	XCTAssertFalse(vc.bottomButton.enabled);
	[vc createContinue];
	XCTAssertEqual(vc.topViewController, page);
	BRSFormRow *saved = [page rowWithID:BRSOnboardingSavedRow];
	saved.on		  = YES;
	saved.changed(saved);
	XCTAssertTrue(vc.bottomButton.enabled);
	[vc createContinue];
	[self spin];
	page = [self top:vc];
	XCTAssertNotNil([page rowWithID:BRSStorageKindRow]);

	// a storage half filled: said above the form, nothing saved
	BRSStorageForm *form = [vc valueForKey:@"createForm"];
	BRSSyncSettings *s	 = [[BRSSyncSettings alloc] init];
	s.kind				 = BRSStorageKindS3;
	form.settings		 = s;
	[vc createDone];
	[self spin];
	XCTAssertEqualObjects([page rowWithID:BRSOnboardingProblemRow].text, T(@"Enter the bucket."));
	XCTAssertNil(_done);

	// Not Now, but the app does not take the key (a library of another one is here): said, and the
	// page stays
	s.kind		  = BRSStorageKindNone;
	form.settings = s;
	_refusal	  = @"another key's library";
	[vc createDone];
	[self spin];
	XCTAssertNil(_done);
	XCTAssertEqual(vc.topViewController, page);
	UIAlertController *alert = (UIAlertController *)vc.presentedViewController;
	XCTAssertTrue([alert isKindOfClass:UIAlertController.class]);
	XCTAssertEqualObjects(alert.title, _refusal);
	[alert dismissViewControllerAnimated:NO completion:nil];
	[self spin];

	// it takes it: done, sync off
	_refusal = nil;
	[vc createDone];
	XCTAssertEqualObjects(_done, made);
	XCTAssertEqual([BRSSyncSettings loadFromDefaults:_defaults secrets:_secrets].kind, BRSStorageKindNone);
}

- (void)testJoin {
	BRSOnboardingViewController *vc = [self flow];
	[vc showJoin];
	[self spin];
	BRSFormViewController *page = [self top:vc];
	BRSFormRow *code			= [page rowWithID:BRSOnboardingCodeRow];
	XCTAssertNotNil(code);
	XCTAssertFalse(vc.bottomButton.enabled);
	XCTAssertNil([page rowWithID:BRSStorageKindRow]);

	// typed wrong: the line says so, no storage
	code.text = @"beresta:1:nonsense";
	[vc joinCodeChanged];
	[self spin];
	XCTAssertEqualObjects([page rowWithID:BRSOnboardingStatusRow].text, T(@"This is not a Beresta code, or it is damaged or cut short."));
	XCTAssertNil([page rowWithID:BRSStorageKindRow]);
	XCTAssertFalse(vc.bottomButton.enabled);
	[vc join];
	XCTAssertNil(_done);

	// the other device's QR code from an image: the field takes its text, the S3 storage is
	// filled in and locked, its keys asked for
	NSData *key	   = newKey();
	NSString *text = [BRSPairing pairingTextForKey:key
										storageURI:@"s3://notes/beresta?endpoint=https%3A%2F%2Facc.r2.cloudflarestorage.com&region=auto"];
	[vc joinWithImage:[BRSPairing QRCodeForText:text size:240]];
	[self spin];
	XCTAssertEqualObjects([page rowWithID:BRSOnboardingCodeRow].text, text);
	XCTAssertEqualObjects([page rowWithID:BRSOnboardingStatusRow].text,
			T(@"The code is right. Type the storage's credentials below: they never travel in the code."));
	XCTAssertTrue(vc.bottomButton.enabled);
	BRSStorageForm *form = [vc valueForKey:@"joinForm"];
	XCTAssertTrue(form.kindLocked);
	XCTAssertEqual(form.settings.kind, BRSStorageKindS3);
	XCTAssertEqualObjects(form.settings.s3Bucket, @"notes");
	XCTAssertFalse([page rowWithID:BRSStorageKindRow].enabled);

	// Join without the keys: said, nothing saved
	[vc join];
	[self spin];
	XCTAssertEqualObjects([page rowWithID:BRSOnboardingProblemRow].text, T(@"Enter the access key and the secret key."));
	XCTAssertNil(_done);

	// with them: saved, the secret key among the secrets
	BRSSyncSettings *s = form.settings;
	s.s3AccessKey	   = @"AK";
	s.s3SecretKey	   = @"SK";
	form.settings	   = s;
	[vc join];
	XCTAssertEqualObjects(_done, key);
	BRSSyncSettings *loaded = [BRSSyncSettings loadFromDefaults:_defaults secrets:_secrets];
	XCTAssertEqual(loaded.kind, BRSStorageKindS3);
	XCTAssertEqualObjects(loaded.s3Endpoint, @"https://acc.r2.cloudflarestorage.com");
	XCTAssertEqualObjects(loaded.s3SecretKey, @"SK");
}

- (void)testJoinWithRecoveryKey {
	BRSOnboardingViewController *vc = [self flow];
	[vc showJoin];
	[self spin];
	BRSFormViewController *page = [self top:vc];
	NSData *key					= newKey();
	BRSFormRow *code			= [page rowWithID:BRSOnboardingCodeRow];
	code.text					= [BRSPairing recoveryKeyForKey:key];
	[vc joinCodeChanged];
	[self spin];
	XCTAssertEqualObjects([page rowWithID:BRSOnboardingStatusRow].text,
			T(@"The recovery key is right. Choose the storage where your notes are."));
	BRSFormRow *kind = [page rowWithID:BRSStorageKindRow];
	XCTAssertNotNil(kind);
	XCTAssertTrue(kind.enabled);
	XCTAssertEqualObjects(kind.choices.firstObject, T(@"None: Set Up Later"));
	XCTAssertTrue(vc.bottomButton.enabled);

	// an image without a code: said, the key typed stays
	UIGraphicsImageRenderer *r = [[UIGraphicsImageRenderer alloc] initWithSize:CGSizeMake(80, 80)];
	[vc joinWithImage:[r imageWithActions:^(UIGraphicsImageRendererContext *ctx) {
	  [UIColor.whiteColor setFill];
	  [ctx fillRect:CGRectMake(0, 0, 80, 80)];
	}]];
	[self spin];
	XCTAssertEqualObjects([page rowWithID:BRSOnboardingStatusRow].text,
			T(@"No QR code was found in this image. Try a sharper screenshot, or paste the text."));
	XCTAssertEqualObjects([page rowWithID:BRSOnboardingCodeRow].text, [BRSPairing recoveryKeyForKey:key]);

	[vc join];
	XCTAssertEqualObjects(_done, key);
	XCTAssertEqual([BRSSyncSettings loadFromDefaults:_defaults secrets:_secrets].kind, BRSStorageKindNone);
}

/* ==== the key of the first run ==== */

// it is kept only once it has opened the library
- (void)testKeyIsKeptOnceItOpens {
	NSString *dir	= [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	NSString *path	= [dir stringByAppendingPathComponent:@"lib.db"];
	NSString *file	= [dir stringByAppendingPathComponent:@"key"]; // never the Keychain
	NSString *other = [dir stringByAppendingPathComponent:@"other.db"];
	NSData *own = newKey(), *foreign = newKey();
	NSUserDefaults *d = NSUserDefaults.standardUserDefaults;
	[d registerDefaults:@{@"BRSKeyFile" : file}];
	XCTAssertEqualObjects([d stringForKey:@"BRSKeyFile"], file);

	// a library whose key the Keychain has lost
	NSError *error	= nil;
	BRSLibrary *lib = [BRSLibrary openAtPath:path key:own deviceName:@"test" error:&error];
	XCTAssertNotNil(lib, @"%@", error);
	NSString *note = [lib createNoteInFolder:nil text:@"тут" error:&error];
	[lib close];
	XCTAssertNil([BRSKeychain loadKeyWithError:&error]);

	// "Create a New Library" makes another key: it does not open the library, and is not kept
	XCTAssertNil([BRSLibrary openAtPath:path keepingKey:foreign deviceName:@"test" error:&error]);
	XCTAssertEqualObjects(error.domain, BRSErrorDomain);
	XCTAssertEqual(error.code, BRS_ERR_CRYPTO);
	XCTAssertNil([BRSKeychain loadKeyWithError:&error]);

	// the library's own key (its recovery key, typed in) opens it, as it was, and is kept
	lib = [BRSLibrary openAtPath:path keepingKey:own deviceName:@"test" error:&error];
	XCTAssertNotNil(lib, @"%@", error);
	XCTAssertEqualObjects([lib textOfNote:note error:&error], @"тут");
	XCTAssertEqualObjects([BRSKeychain loadKeyWithError:&error], own);
	[lib close];

	// no library yet: any key makes one and is kept
	lib = [BRSLibrary openAtPath:other keepingKey:foreign deviceName:@"test" error:&error];
	XCTAssertNotNil(lib, @"%@", error);
	XCTAssertEqualObjects([BRSKeychain loadKeyWithError:&error], foreign);
	[lib close];

	// a key that cannot be kept (its file's folder is a file): no library, and the reason
	[d registerDefaults:@{@"BRSKeyFile" : [path stringByAppendingPathComponent:@"key"]}];
	error = nil;
	XCTAssertNil([BRSLibrary openAtPath:path keepingKey:own deviceName:@"test" error:&error]);
	XCTAssertNotNil(error);

	NSMutableDictionary *reg = [[d volatileDomainForName:NSRegistrationDomain] mutableCopy];
	[reg removeObjectForKey:@"BRSKeyFile"];
	[d setVolatileDomain:reg forName:NSRegistrationDomain];
	XCTAssertNil([d stringForKey:@"BRSKeyFile"]);
	[NSFileManager.defaultManager removeItemAtPath:dir error:NULL];
}


/* ==== the strings ==== */

- (void)testUkrainianTable {
	NSString *path = [NSBundle.mainBundle pathForResource:@"Sync" ofType:@"strings" inDirectory:nil forLocalization:@"uk"];
	XCTAssertNotNil(path);
	NSDictionary *table = [NSDictionary dictionaryWithContentsOfFile:path];
	XCTAssertEqualObjects(table[@"Sync Off"], @"Синхронізацію вимкнено");
	XCTAssertEqualObjects(table[@"Not Now: This iPhone Only"], @"Не зараз: лише цей iPhone");
	// every key of the Mac's table that iOS says too, and each of its own
	for (NSString *k in @[
			 @"Welcome to Beresta", @"Scan QR Code", @"Check and Save", @"Bucket", @"Secret Access Key", @"Version",
			 @"This code was made by a newer version of Beresta. Update the app on this iPhone.",
			 @"This code was made by a newer version of Beresta. Update the app on this iPad."
		 ])
		XCTAssertNotNil(table[k], @"%@", k);
	table = [NSDictionary dictionaryWithContentsOfFile:[NSBundle.mainBundle pathForResource:@"App"
																					 ofType:@"strings"
																				inDirectory:nil
																			forLocalization:@"uk"]];
	for (NSString *k in @[
			 @"This iPhone already has a library, and this key does not open it. Join it with its own recovery key.",
			 @"This iPad already has a library, and this key does not open it. Join it with its own recovery key."
		 ])
		XCTAssertNotNil(table[k], @"%@", k);
}

@end
