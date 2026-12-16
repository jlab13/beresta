#import <AppKit/AppKit.h>

#import "App/BRSAppDelegate.h"
#import "App/BRSMainMenu.h"

int main(int argc, const char *argv[]) {
	@autoreleasepool {
		NSApplication *app				= NSApplication.sharedApplication;
		static BRSAppDelegate *delegate = nil; // the app's delegate is weak
		delegate						= [[BRSAppDelegate alloc] init];
		app.delegate					= delegate;
		app.mainMenu					= BRSMakeMainMenu();
		app.activationPolicy			= NSApplicationActivationPolicyRegular;
		[app run];
	}
	return 0;
}
