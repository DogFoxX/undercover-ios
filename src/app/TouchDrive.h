#pragma once
#import <UIKit/UIKit.h>

// The touch driving controls over the game, and the speedometer that takes the place of its
// gauges (docs/DESIGN.md, "Touch driving controls"). They show while the car is driven without a
// controller. The game's side is src/runtime/touch_drive.h.
@interface PSTouchDrive : UIView
- (void)tick;          // each display refresh
- (void)releaseAll;    // every finger's control let go (the app leaves the foreground, the game ends)
- (void)settingsChanged;  // Steering Mode or Opacity
@property(nonatomic) BOOL dimmed;  // the left edge's buttons, as the gear once its time is over
@property(nonatomic) float dimmedOpacity;
@property(nonatomic, readonly) BOOL shown;
// Where the in-game menu's gear goes, shown or not (in this view), and its size (0: not laid out yet).
@property(nonatomic, readonly) CGPoint gearCenter;
@property(nonatomic, readonly) CGFloat gearSize;
@property(nonatomic, readonly) CGFloat lookBackTop;  // the top of what is at the bottom middle

// For "Edit Positions" (TouchEdit.h): the same controls on a smaller picture of the screen. They take no touches and
// tell the game nothing. `screen` and `safe` are the whole screen's; an item is a touch::Item (touch_layout.h).
- (instancetype)initForScreen:(CGSize)screen safeArea:(UIEdgeInsets)safe;
- (void)edited;                      // the settings' layout or scales changed
@property(nonatomic, readonly) CGRect safeArea;  // where the controls can be
- (NSInteger)itemAt:(CGPoint)p;      // NSNotFound: none
- (CGRect)frameOf:(NSInteger)item;
- (CGFloat)cornerOf:(NSInteger)item;
- (double)scaleOf:(NSInteger)item;   // 1: its size at first
- (void)move:(NSInteger)item to:(CGPoint)center;  // as far as the safe area lets it
- (void)keepMoves;                   // to the settings
@end
