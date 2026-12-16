#import <XCTest/XCTest.h>

#import "BRSSyncTestSupport.h"
#import "Sync/BRSRelayListener.h"
#import "Sync/BRSSyncSettings.h"

@interface BRSSyncSettingsTests : XCTestCase
@end

// the core takes the URI (the relay's secret given apart, as the controller does)
static int coreOpens(NSString *uri) {
	brs_storage_t *st = NULL;
	const int rc	  = brs_storage_open(uri.UTF8String, "0123456789abcdef0123456789abcdef", &st);
	brs_storage_free(st);
	return rc;
}

@implementation BRSSyncSettingsTests

- (void)testS3URIEncodesCredentials {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindS3;
	s.s3Bucket		   = @"notes";
	s.s3Prefix		   = @"/my folder/";
	s.s3Endpoint	   = @"https://acc.r2.cloudflarestorage.com/";
	s.s3Region		   = @"auto";
	s.s3AccessKey	   = @"AK/+:@ ї";
	s.s3SecretKey	   = @"s3cr:t@/%?&=#";
	// the core signs the path as it is: no characters to escape in it
	XCTAssertNotNil([s problem]);
	s.s3Prefix = @"/my-folder/beresta/";
	XCTAssertNil([s problem]);
	XCTAssertEqualObjects(s.storageURI, @"s3://AK%2F%2B%3A%40%20%D1%97:s3cr%3At%40%2F%25%3F%26%3D%23@notes/my-folder/beresta"
										@"?endpoint=https%3A%2F%2Facc.r2.cloudflarestorage.com&region=auto");
	XCTAssertEqualObjects(s.publicURI, @"s3://notes/my-folder/beresta?endpoint=https%3A%2F%2Facc.r2.cloudflarestorage.com&region=auto");
	XCTAssertEqual(coreOpens(s.storageURI), BRS_OK);

	// back from the URI: every field, the credentials decoded
	BRSSyncSettings *back = [BRSSyncSettings settingsWithURI:s.storageURI];
	XCTAssertEqual(back.kind, BRSStorageKindS3);
	XCTAssertEqualObjects(back.s3Bucket, @"notes");
	XCTAssertEqualObjects(back.s3Prefix, @"my-folder/beresta");
	XCTAssertEqualObjects(back.s3Endpoint, @"https://acc.r2.cloudflarestorage.com");
	XCTAssertEqualObjects(back.s3Region, @"auto");
	XCTAssertEqualObjects(back.s3AccessKey, s.s3AccessKey);
	XCTAssertEqualObjects(back.s3SecretKey, s.s3SecretKey);
	XCTAssertTrue(back.needsCredentials);

	s.s3SecretKey = @"";
	XCTAssertNotNil([s problem]);
	XCTAssertNil(s.storageURI);
	s.s3SecretKey = @"x";
	s.s3Bucket	  = @"a/b";
	XCTAssertNotNil([s problem]);
}

- (void)testS3OnAWS {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindS3;
	s.s3Bucket		   = @"my-notes";
	s.s3AccessKey	   = @"AKIA";
	s.s3SecretKey	   = @"secret";
	XCTAssertEqualObjects(s.storageURI, @"s3://AKIA:secret@my-notes");
	XCTAssertEqual(coreOpens(s.storageURI), BRS_OK);
}

- (void)testWebDAVURI {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindWebDAV;
	s.webdavURL		   = @" https://dav.example.com:8443/remote.php/dav/files/ü ser/Beresta ";
	s.webdavUser	   = @"me@example.com";
	s.webdavPassword   = @"p:a@ss/w%rd ї";
	XCTAssertNil([s problem]);
	XCTAssertEqualObjects(s.storageURI,
			@"webdavs://me%40example.com:p%3Aa%40ss%2Fw%25rd%20%D1%97@dav.example.com:8443/remote.php/dav/files/"
			@"%C3%BC%20ser/Beresta");
	XCTAssertEqualObjects(s.publicURI, @"webdavs://dav.example.com:8443/remote.php/dav/files/%C3%BC%20ser/Beresta");
	XCTAssertEqual(coreOpens(s.storageURI), BRS_OK);
	BRSSyncSettings *back = [BRSSyncSettings settingsWithURI:s.storageURI];
	XCTAssertEqual(back.kind, BRSStorageKindWebDAV);
	XCTAssertEqualObjects(back.webdavURL, @"https://dav.example.com:8443/remote.php/dav/files/%C3%BC%20ser/Beresta");
	XCTAssertEqualObjects(back.webdavUser, s.webdavUser);
	XCTAssertEqualObjects(back.webdavPassword, s.webdavPassword);

	// no scheme: https; plain http only on loopback or when allowed
	s.webdavURL = @"nas.local/dav";
	XCTAssertEqualObjects(s.publicURI, @"webdavs://nas.local/dav");
	s.webdavURL = @"http://127.0.0.1:8080/dav";
	XCTAssertEqualObjects(s.publicURI, @"webdav://127.0.0.1:8080/dav");
	XCTAssertEqual(coreOpens(s.storageURI), BRS_OK);
	s.webdavURL = @"http://nas.lan/dav";
	XCTAssertNotNil([s problem]);
	XCTAssertNil(s.storageURI);
	s.allowInsecure = YES;
	XCTAssertEqualObjects(s.publicURI, @"webdav://nas.lan/dav?insecure=1");
	XCTAssertEqual(coreOpens(s.storageURI), BRS_OK);
	back = [BRSSyncSettings settingsWithURI:s.publicURI];
	XCTAssertEqualObjects(back.webdavURL, @"http://nas.lan/dav");
	XCTAssertTrue(back.allowInsecure);
	s.webdavURL = @"ftp://nas.lan/dav";
	XCTAssertNotNil([s problem]);
}

- (void)testRelayURIAndWebSocket {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindRelay;
	s.relayHost		   = @"beresta.me.workers.dev";
	XCTAssertEqualObjects(s.storageURI, @"relays://beresta.me.workers.dev");
	XCTAssertFalse(s.needsCredentials);
	XCTAssertEqual(coreOpens(s.storageURI), BRS_OK);
	XCTAssertEqualObjects([BRSRelayListener webSocketURLForStorageURI:s.storageURI].absoluteString, @"wss://beresta.me.workers.dev/v1/ws");
	XCTAssertEqualObjects([BRSSyncSettings settingsWithURI:s.storageURI].relayHost, @"beresta.me.workers.dev");

	s.relayHost = @"https://beresta.me.workers.dev/";
	XCTAssertEqualObjects(s.storageURI, @"relays://beresta.me.workers.dev");
	s.relayHost = @"http://localhost:8787";
	XCTAssertEqualObjects(s.storageURI, @"relay://localhost:8787");
	XCTAssertEqualObjects([BRSRelayListener webSocketURLForStorageURI:s.storageURI].absoluteString, @"ws://localhost:8787/v1/ws");
	XCTAssertEqualObjects([BRSSyncSettings settingsWithURI:s.storageURI].relayHost, @"http://localhost:8787");
	s.relayHost = @"http://relay.lan";
	XCTAssertNil(s.storageURI);
	s.allowInsecure = YES;
	XCTAssertEqualObjects(s.storageURI, @"relay://relay.lan?insecure=1");
	XCTAssertEqualObjects([BRSRelayListener webSocketURLForStorageURI:s.storageURI].absoluteString, @"ws://relay.lan/v1/ws");
	// the rule of the core: no secret over plain http to another host
	XCTAssertNil([BRSRelayListener webSocketURLForStorageURI:@"relay://relay.lan"]);
	XCTAssertNil([BRSRelayListener webSocketURLForStorageURI:@"webdavs://relay.lan"]);
}

- (void)testPokes {
	XCTAssertEqualObjects([BRSRelayListener senderOfPoke:@"{\"type\":\"poke\",\"from\":\"0123456789abcdef\"}"], @"0123456789abcdef");
	XCTAssertNil([BRSRelayListener senderOfPoke:@"pong"]);
	XCTAssertNil([BRSRelayListener senderOfPoke:@"{\"type\":\"other\",\"from\":\"a\"}"]);
	XCTAssertNil([BRSRelayListener senderOfPoke:@"{\"type\":\"poke\",\"from\":7}"]);
	XCTAssertNil([BRSRelayListener senderOfPoke:@"[1]"]);
}

- (void)testFolder {
	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindFolder;
	XCTAssertNotNil([s problem]);
	s.folderPath	   = @"~/Library/Mobile Documents/com~apple~CloudDocs/Beresta";
	NSString *expanded = [@"dir:"
			stringByAppendingString:[NSHomeDirectory()
											stringByAppendingPathComponent:@"Library/Mobile Documents/com~apple~CloudDocs/Beresta"]];
	XCTAssertEqualObjects(s.storageURI, expanded);
	XCTAssertEqualObjects(s.publicURI, expanded);
	BRSSyncSettings *back = [BRSSyncSettings settingsWithURI:@"dir:///tmp/x y"];
	XCTAssertEqual(back.kind, BRSStorageKindFolder);
	XCTAssertEqualObjects(back.folderPath, @"/tmp/x y");
	s.folderPath = @"relative/path";
	XCTAssertNotNil([s problem]);
	XCTAssertNil([BRSSyncSettings settingsWithURI:@"ftp://x"]);
	XCTAssertNil([BRSSyncSettings settingsWithURI:@""]);
}

- (void)testPersistence {
	NSUserDefaults *defaults  = BRSTestDefaults();
	BRSMemorySecrets *secrets = [[BRSMemorySecrets alloc] init];
	BRSSyncSettings *none	  = [BRSSyncSettings loadFromDefaults:defaults secrets:secrets];
	XCTAssertEqual(none.kind, BRSStorageKindNone);

	BRSSyncSettings *s = [[BRSSyncSettings alloc] init];
	s.kind			   = BRSStorageKindWebDAV;
	s.webdavURL		   = @"https://dav.example.com/x";
	s.webdavUser	   = @"me";
	s.webdavPassword   = @"pw";
	s.s3SecretKey	   = @"s3pw";
	s.s3Bucket		   = @"b";
	NSError *error	   = nil;
	XCTAssertTrue([s saveToDefaults:defaults secrets:secrets error:&error], @"%@", error);
	// the secrets only in the secret store
	NSDictionary *saved = [defaults dictionaryForKey:[BRSSyncSettings defaultsKey:@"BRSSyncStorage"]];
	XCTAssertEqualObjects(saved[@"kind"], @"webdav");
	XCTAssertFalse([saved.description containsString:@"pw"]);
	XCTAssertEqualObjects(secrets.items[@"sync-webdav-password"], @"pw");
	XCTAssertEqualObjects(secrets.items[@"sync-s3-secret-key"], @"s3pw");

	BRSSyncSettings *loaded = [BRSSyncSettings loadFromDefaults:defaults secrets:secrets];
	XCTAssertEqualObjects(loaded, s);
	// an emptied secret goes away
	loaded.webdavPassword = @"";
	XCTAssertTrue([loaded saveToDefaults:defaults secrets:secrets error:&error]);
	XCTAssertNil(secrets.items[@"sync-webdav-password"]);
	BRSRemoveDefaults(defaults);
}

@end
