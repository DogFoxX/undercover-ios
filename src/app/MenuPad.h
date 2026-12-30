#pragma once
#import <UIKit/UIKit.h>

// The controller's buttons on the screen, for the game's menus, its map and its scenes while it is played by touch
// (docs/DESIGN.md, "Menu pad"): d-pad, A, B, X, Y, START and the four at a controller's top. The touch driving
// controls (TouchDrive.h) take its place while the car is driven. Touches beside its buttons go on to what is under it.
@interface PSMenuPad : UIView
- (void)tick:(BOOL)wanted;  // each refresh: whether it is there
- (void)settingsChanged;    // its opacity is the touch controls'
- (void)releaseAll;
@end
