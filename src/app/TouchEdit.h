#pragma once
#import <UIKit/UIKit.h>

// "Edit Positions" (Controls tab, Touch Controls): the touch driving controls on a picture of the game, moved by
// holding and dragging them, and their size (docs/DESIGN.md, "Edit Positions"). A whole screen of its own, in
// landscape. Each change is saved at once (PSSettings.touchPositions, touchScale, touchScales).
@interface PSTouchEditor : UIViewController
@end
