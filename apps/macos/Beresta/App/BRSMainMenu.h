#ifndef BRS_APP_BRSMAINMENU_H
#define BRS_APP_BRSMAINMENU_H

#import <AppKit/AppKit.h>

NS_ASSUME_NONNULL_BEGIN

// the main menu, built in code (no nib); every item sends a BRSActions selector or a standard
// AppKit one to the first responder
NSMenu *BRSMakeMainMenu(void);

NS_ASSUME_NONNULL_END

#endif // BRS_APP_BRSMAINMENU_H
