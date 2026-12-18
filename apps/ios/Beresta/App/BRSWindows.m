#import "App/BRSWindows.h"

NSString *const BRSNoteWindowActivityType = @"net.jlab13.beresta.note-window";
NSString *const BRSMainWindowActivityType = @"net.jlab13.beresta.main-window";

NSString *const BRSWindowSourceKindKey	= @"sourceKind";
NSString *const BRSWindowSourceValueKey = @"sourceValue";
NSString *const BRSWindowNoteKey		= @"note";
NSString *const BRSWindowActionKey		= @"action";

static NSString *const noteKey	  = @"noteID";
static NSString *const libraryKey = @"library";


@implementation BRSWindows

+ (BOOL)canOpenWindows {
	return UIApplication.sharedApplication.supportsMultipleScenes;
}


/* ==== activities ==== */

static NSUserActivity *activity(NSString *type, NSString *title, NSDictionary *userInfo) {
	NSUserActivity *a = [[NSUserActivity alloc] initWithActivityType:type];
	a.title			  = title;
	a.userInfo		  = userInfo;
	// a window's own state: nothing for Handoff, Spotlight or Siri
	a.eligibleForHandoff		= NO;
	a.eligibleForSearch			= NO;
	a.eligibleForPublicIndexing = NO;
	a.eligibleForPrediction		= NO;
	a.requiredUserInfoKeys		= [NSSet setWithArray:userInfo.allKeys];
	a.needsSave					= NO;
	return a;
}

+ (NSUserActivity *)activityForNote:(NSString *)noteID library:(BRSLibrary *)library {
	return activity(BRSNoteWindowActivityType, [library noteWithID:noteID].title ?: @"",
			@{noteKey : noteID, libraryKey : library.path ?: @""});
}

static BOOL ofLibrary(NSUserActivity *a, NSString *type, BRSLibrary *library) {
	return [a.activityType isEqualToString:type] && [a.userInfo[libraryKey] isEqual:library.path];
}

+ (NSString *)noteIDOfActivity:(NSUserActivity *)activity library:(BRSLibrary *)library {
	if (!ofLibrary(activity, BRSNoteWindowActivityType, library))
		return nil;
	NSString *noteID = activity.userInfo[noteKey];
	return [noteID isKindOfClass:NSString.class] && noteID.length ? noteID : nil;
}

+ (NSUserActivity *)mainWindowActivityWithState:(NSDictionary<NSString *, id> *)state library:(BRSLibrary *)library {
	NSMutableDictionary *info = [state mutableCopy];
	info[libraryKey]		  = library.path ?: @"";
	return activity(BRSMainWindowActivityType, @"", info);
}

+ (NSDictionary<NSString *, id> *)stateOfMainWindowActivity:(NSUserActivity *)activity library:(BRSLibrary *)library {
	if (!ofLibrary(activity, BRSMainWindowActivityType, library))
		return nil;
	NSMutableDictionary *state = [activity.userInfo mutableCopy];
	[state removeObjectForKey:libraryKey];
	return state;
}


/* ==== opening ==== */

+ (void)session:(UISceneSession *)session showsNote:(NSString *)noteID library:(BRSLibrary *)library {
	NSMutableDictionary *info = [session.userInfo mutableCopy] ?: [NSMutableDictionary dictionary];
	if (noteID) {
		info[noteKey]	 = noteID;
		info[libraryKey] = library.path ?: @"";
	} else
		[info removeObjectsForKeys:@[ noteKey, libraryKey ]];
	session.userInfo = info;
}

+ (NSString *)noteOfSession:(UISceneSession *)session library:(BRSLibrary *)library {
	NSString *noteID = session.userInfo[noteKey];
	return [noteID isKindOfClass:NSString.class] && [session.userInfo[libraryKey] isEqual:library.path] ? noteID : nil;
}

static void activate(UISceneSessionActivationRequest *request, UIScene *from) {
	request.options.requestingScene = from;
	[UIApplication.sharedApplication activateSceneSessionForRequest:request
													   errorHandler:^(NSError *error){
															   // the system said no (too many windows): nothing to do
													   }];
}

+ (void)openNote:(NSString *)noteID library:(BRSLibrary *)library from:(UIScene *)scene {
	if (!self.canOpenWindows)
		return;
	for (UISceneSession *s in UIApplication.sharedApplication.openSessions)
		if ([s.userInfo[noteKey] isEqual:noteID] && [s.userInfo[libraryKey] isEqual:library.path]) {
			activate([UISceneSessionActivationRequest requestWithSession:s], scene);
			return;
		}
	UISceneSessionActivationRequest *r = [UISceneSessionActivationRequest requestWithRole:UIWindowSceneSessionRoleApplication];
	r.userActivity					   = [self activityForNote:noteID library:library];
	activate(r, scene);
}

+ (void)openMainWindowFrom:(UIScene *)scene {
	if (self.canOpenWindows)
		activate([UISceneSessionActivationRequest requestWithRole:UIWindowSceneSessionRoleApplication], scene);
}

+ (void)activateMainWindowWithActivity:(NSUserActivity *)activity from:(UIScene *)scene {
	// the main window seen last (a connected one first), else a new one
	UISceneSession *best = nil;
	for (UISceneSession *s in UIApplication.sharedApplication.openSessions) {
		if (s.userInfo[noteKey] || ![s.role isEqualToString:UIWindowSceneSessionRoleApplication])
			continue;
		if (!best || (s.scene && !best.scene) ||
				(s.scene && s.scene.activationState < best.scene.activationState)) // foreground active first
			best = s;
	}
	UISceneSessionActivationRequest *r = best ? [UISceneSessionActivationRequest requestWithSession:best]
											  : [UISceneSessionActivationRequest requestWithRole:UIWindowSceneSessionRoleApplication];
	r.userActivity					   = activity;
	activate(r, scene);
}

@end
