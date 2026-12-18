#import "App/BRSSceneDelegate.h"

#import "App/BRSAppDelegate.h"
#import "Window/BRSSplitViewController.h"

#define T(s) NSLocalizedStringFromTable(s, @"App", nil)


@implementation BRSSceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options {
	if (![scene isKindOfClass:UIWindowScene.class])
		return;
	self.window			= [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
	BRSAppDelegate *app = BRSAppDelegate.shared;
	if (app.library)
		self.window.rootViewController = [[BRSSplitViewController alloc] initWithLibrary:app.library];
	else if (app.libraryError)
		self.window.rootViewController = [self failureWithError:app.libraryError];
	else // unit tests: no library
		self.window.rootViewController = [[UIViewController alloc] init];
	[self.window makeKeyAndVisible];
}

// the library did not open: say so where the notes would be
- (UIViewController *)failureWithError:(nullable NSError *)error {
	UIViewController *vc					  = [[UIViewController alloc] init];
	UIContentUnavailableConfiguration *config = [UIContentUnavailableConfiguration emptyConfiguration];
	config.image							  = [UIImage systemImageNamed:@"exclamationmark.triangle"];
	config.text								  = T(@"Beresta cannot open the library.");
	config.secondaryText					  = error.localizedDescription;
	vc.contentUnavailableConfiguration		  = config;
	vc.view.backgroundColor					  = UIColor.systemBackgroundColor;
	return vc;
}

@end
