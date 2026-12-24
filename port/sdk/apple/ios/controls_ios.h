// port/sdk/apple/ios: controllers, and the on-screen controls laid over the game while there is none.
#import <UIKit/UIKit.h>

@interface ControlsView : UIView
// Follows controllers as they come and go. Once, after the view is in its window.
- (void)start;
// Lets go of everything held.
- (void)releaseAll;
@end
