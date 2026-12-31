#import <XCTest/XCTest.h>

#import "BRSSyncTestSupport.h"
#import "Core/BRSKeychain.h"
#import "Core/BRSLibrary.h"

@interface BRSLibraryTests : XCTestCase
@end

@implementation BRSLibraryTests {
	NSString *_dir;
	BRSLibrary *_lib;
}

- (void)setUp {
	_dir = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	uint8_t key[BRS_KEY_LEN];
	brs_key_generate(key);
	NSError *error = nil;
	_lib		   = [BRSLibrary openAtPath:[_dir stringByAppendingPathComponent:@"lib.db"]
										key:[NSData dataWithBytes:key length:sizeof key]
								 deviceName:@"test"
									  error:&error];
	XCTAssertNotNil(_lib, @"%@", error);
}

- (void)tearDown {
	[_lib close];
	[NSFileManager.defaultManager removeItemAtPath:_dir error:NULL];
}

- (void)testFoldersAndNotes {
	NSArray<BRSFolder *> *folders = [_lib folders];
	XCTAssertEqual(folders.count, 1u);
	XCTAssertTrue(folders[0].isDefault);

	NSError *error	 = nil;
	NSString *folder = [_lib createFolderNamed:@"Робота" error:&error];
	XCTAssertNotNil(folder, @"%@", error);
	XCTAssertNil([_lib createFolderNamed:@"робота" error:&error]);
	XCTAssertEqual(error.code, BRS_ERR_CONFLICT);

	NSString *note = [_lib createNoteInFolder:folder text:@"Покупки\nхліб #дім" error:&error];
	XCTAssertNotNil(note, @"%@", error);
	BRSNote *n = [_lib noteWithID:note];
	XCTAssertEqualObjects(n.title, @"Покупки");
	XCTAssertEqualObjects(n.folderID, folder);
	XCTAssertEqualObjects(n.tags, @[ @"дім" ]);

	XCTAssertEqual([_lib noteCountForQuery:[[BRSSource folder:folder] queryWithOrder:BRSNoteOrderUpdated]], 1u);
	XCTAssertEqual([_lib noteCountForQuery:[[BRSSource folder:@""] queryWithOrder:BRSNoteOrderUpdated]], 0u);
	XCTAssertEqual([_lib tags].count, 1u);
	XCTAssertEqual([_lib searchNotes:@"хлі" limit:10].count, 1u);

	XCTAssertTrue([_lib trashNote:note error:&error]);
	XCTAssertEqual([_lib noteCountForQuery:[[BRSSource trash] queryWithOrder:BRSNoteOrderUpdated]], 1u);
	XCTAssertEqualObjects([_lib textOfNote:note error:&error], @"Покупки\nхліб #дім");
}

- (void)testChangesComeOncePerTurn {
	__block NSUInteger posts = 0;
	__block NSDictionary *info;
	id token	= [NSNotificationCenter.defaultCenter addObserverForName:BRSLibraryDidChangeNotification
																  object:_lib
																   queue:nil
															  usingBlock:^(NSNotification *n) {
															 posts++;
															 info = n.userInfo;
															  }];
	NSString *a = [_lib createNoteInFolder:nil text:@"a" error:NULL];
	NSString *b = [_lib createNoteInFolder:nil text:@"b" error:NULL];
	XCTAssertEqual(posts, 0u);
	[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
	XCTAssertEqual(posts, 1u);
	NSSet *expected = [NSSet setWithObjects:a, b, nil];
	XCTAssertEqualObjects(info[BRSChangedNotesKey], expected);
	XCTAssertTrue([info[BRSChangedFoldersKey] containsObject:@""]);
	[NSNotificationCenter.defaultCenter removeObserver:token];
}


/* ==== the key of the first run ==== */

// it is kept only once it has opened the library
- (void)testKeyIsKeptOnceItOpens {
	NSString *dir	= [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
	NSString *path	= [dir stringByAppendingPathComponent:@"lib.db"];
	NSString *file	= [dir stringByAppendingPathComponent:@"key"]; // never the Keychain
	NSString *other = [dir stringByAppendingPathComponent:@"other.db"];
	NSData *own = BRSTestKey(), *foreign = BRSTestKey();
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

@end
