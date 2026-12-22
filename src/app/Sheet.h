#pragma once
#import <UIKit/UIKit.h>

#import "PadNav.h"

// The launcher's pop-ups: sheets of glass over it (docs/DESIGN.md, "Sheets").

// Makes `vc` a sheet of the system's glass. `full`: most of the screen, as Settings is; otherwise
// half of it, with a grabber. Don't give its view a background: that hides the glass. Call it from the view controller's init.
void PSGlassSheet(UIViewController* vc, BOOL full);
// Behind the sheet's content; call it first in viewDidLoad.
void PSGlassBackdrop(UIViewController* vc);
// A glass box on its own, as the progress box is.
UIVisualEffectView* PSGlassBox(CGFloat radius);

// The top of every sheet: a close button on the left, the title (`vc.title`) in the middle and the
// `right` buttons (PSSheetHeaderButton). Gives the close button; what comes next goes under it.
UIView* PSSheetHeader(UIViewController* vc, NSArray<UIView*>* right);

// The system's glass buttons, for a sheet's corners and bottom: round with an icon (`label`: for
// VoiceOver), or with a text and perhaps an icon. `primary`: in the accent colour.
UIButton* PSSheetIconButton(UIImage* icon, NSString* label, void (^tapped)(void));
UIButton* PSSheetTextButton(NSString* title, UIImage* icon, BOOL primary, void (^tapped)(void));
UIImage* PSSheetSymbol(NSString* name);  // a system icon in their size

// A button for a sheet's top. While a controller is connected it is `key`'s icon and `padTitle`,
// and that button of the controller presses it. Otherwise `icon` and `title`, or only `icon`.
UIView* PSSheetHeaderButton(UIImage* icon, NSString* title, PSPadKey key, NSString* padTitle, void (^tapped)(void));

// A full sheet with `content`; `actions` are at the top right.
@interface PSSheet : UIViewController
- (instancetype)initWithTitle:(NSString*)title actions:(NSArray<UIView*>*)actions content:(UIView*)content;
@property(nonatomic, copy) void (^laidOut)(void);  // after each layout (the sheet's size may have changed)
@property(nonatomic, copy) void (^closed)(void);   // once it is gone, however it was closed
@end

// "New Profile": asks for a name. `create` makes the profile and gives what was wrong
// with the name, or nil: then the sheet closes.
@interface PSNameSheet : UIViewController
- (instancetype)initWithMaxLength:(NSUInteger)max create:(NSString* (^)(NSString* name))create;
@end
