#pragma once
#import <UIKit/UIKit.h>

// Full-screen landscape game session. Until the recompiled runtime lands it
// mounts the ISO, verifies the disc contents and hosts the overlays.
@interface PSGame : UIViewController
- (instancetype)initWithIsoPath:(NSString*)isoPath dlc:(NSUInteger)dlcCount;
@end

// FPS counter + performance overlay (Display tab settings).
@interface PSPerfOverlay : UIView
@property(nonatomic, weak) UIView* clearOf;  // the in-game menu's gear: at the left it goes beside it
- (instancetype)initInView:(UIView*)host;
- (instancetype)initInView:(UIView*)host below:(UIView*)below;  // (placed under `below`, e.g. the in-game menu)
- (void)frameRendered:(CFTimeInterval)frameSeconds;  // one call per presented game frame
- (void)stop;
@end

// The "Keep holding to ..." box: `text` and under it `bar`, in `color`, for how long it was held.
UIView* PSHoldNotice(NSString* text, UIColor* color, UIProgressView* bar);
