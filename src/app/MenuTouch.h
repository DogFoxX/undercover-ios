#pragma once
#import <UIKit/UIKit.h>

// The fingers on the game's own menus, map and other screens while it is played by touch (docs/DESIGN.md, "Touch in
// the menus"). What they do is the game's side (runtime/touch_menu.h). It shows
// nothing, but in Photo Mode, whose prompts are hidden then, two buttons: camButton (saves the picture
// to Photos; the game's own Snapshot only sends it to EA's closed server) and exitButton (Back). It lies right over the game's
// picture, under the driving controls and all else.
@interface PSMenuTouch : UIView
- (void)tick:(BOOL)wanted;  // each refresh: whether the fingers are for the menus
- (void)releaseAll;
@property(nonatomic, copy) void (^message)(NSString*);  // a line to show for a moment
@end
