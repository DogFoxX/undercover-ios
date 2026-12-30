#pragma once
#import <UIKit/UIKit.h>

// The launcher with a controller (docs/DESIGN.md, "Controller"): a white outline on the control it
// is at, moved with the D-pad or the left stick. Touch works as it does without one.

BOOL PSPadConnected(void);
extern NSNotificationName const PSPadChanged;  // the first one was connected, or the last one has gone

// Whose buttons the connected controller has. With more than one, the one used last counts; Xbox
// while there is none.
BOOL PSPadIsPlayStation(void);
extern NSNotificationName const PSPadStyleChanged;  // the icons are other ones now
// The controller's own icon name for "view" or "menu" (a DualSense's Create and Options have no
// fixed one); nil if it has none, or the same for both.
NSString* PSPadSystemSymbol(NSString* control);
// What a PlayStation controller's button is called ("a": "Cross"); nil with others, and for what
// has the same name on both.
NSString* PSPadPlayStationTitle(NSString* control);
// Calls `set` now and whenever the icons change, as long as `owner` lives (one for each owner;
// `set` must hold it weakly).
void PSPadKeepIcon(NSObject* owner, void (^set)(void));

// The controller's buttons.
typedef NS_ENUM(NSInteger, PSPadKey) { PSPadA = 1, PSPadB, PSPadX, PSPadY, PSPadLB, PSPadRB };
UIImage* PSPadIcon(PSPadKey key, CGFloat size);  // the connected controller's glyph, white; `size` as a font's

@interface UIView (PSPad)
@property(nonatomic) PSPadKey padKey;  // a button: pressed with this one, wherever the outline is
@property(nonatomic) BOOL padSkip;     // the outline doesn't go to it, or to anything in it
@property(nonatomic) BOOL padFirst;    // where the outline starts
@property(nonatomic) float padStep;    // a slider: how far left and right move it
// The outline goes around all of it, not to what is in it. A and Y press the buttons in it with those
// as their padKey. The one for Y only shows while the outline is there.
@property(nonatomic) BOOL padCard;
@property(nonatomic) BOOL padTop;  // a scroll view: what the outline goes to is always scrolled to its top
@end

// A view controller over the launcher that reads the controller itself (Remap.mm's "press a
// button"): while it is in front the outline stays away and no button does anything.
@protocol PSPadOwnInput <NSObject>
@end

// A button whose menu a controller can use too. With one, it gets a list of our own: nothing can
// move through the system's menu. (B also closes the system's, when a tap opened it.)
// It is a whole setting: `row` is what it shows, with the help texts under it.
@interface PSMenuButton : UIButton
- (instancetype)initWithRow:(UIView*)row;
- (void)addHelp:(UILabel*)help;
@property(nonatomic, readonly) UIStackView* rows;
@end

// Looks after `root` and whatever is shown over it, between start and stop, while there is a controller.
@interface PSPadNav : NSObject
- (instancetype)initWithRoot:(UIViewController*)root;
- (void)start;
- (void)stop;
// B kept down on `root` itself, with nothing over it: called each frame with the seconds it has been
// held, and once with a negative number when it was let go or something else came up.
@property(nonatomic, copy) void (^holdB)(double seconds);
@property(nonatomic) BOOL blocked;  // (something is being imported)
@end
