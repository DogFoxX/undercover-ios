#import "MenuTouch.h"

#include <algorithm>
#include <cmath>

#include "../runtime/touch_menu.h"
#include "../runtime/touch_ui.h"
#import "Shared.h"

// Photo Mode's buttons: as the round ones of the driving controls (TouchDrive.mm), in pixels of a screen 603 high.
static const CGFloat kRound = 71, kApart = 88, kFromEdge = 60;

@interface PSPhotoButton : UIButton
@end
@implementation PSPhotoButton
- (void)setHighlighted:(BOOL)highlighted {
  [super setHighlighted:highlighted];
  self.backgroundColor = highlighted ? PS_RGB(0x3A3C3E) : PS_RGB(0x1E1E1E);
}
- (BOOL)pointInside:(CGPoint)p withEvent:(UIEvent*)event {  // (a bit outside what is drawn too)
  const CGSize size = self.bounds.size;
  return std::hypot(p.x - size.width / 2, p.y - size.height / 2) < size.width * 0.62;
}
@end

@implementation PSMenuTouch {
  PSPhotoButton *camButton, *exitButton;
  NSMapTable<UITouch*, NSNumber*>* _fingers;  // each one's number for the game
  uint32_t _next;
  BOOL _wanted;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.multipleTouchEnabled = YES;
    self.backgroundColor = UIColor.clearColor;
    _fingers = [NSMapTable strongToStrongObjectsMapTable];
    camButton = [self photoButton:@"Take a photo" action:@selector(snapshot)];
    exitButton = [self photoButton:@"Leave Photo Mode" action:@selector(leavePhoto)];
  }
  return self;
}

- (PSPhotoButton*)photoButton:(NSString*)label action:(SEL)action {
  PSPhotoButton* b = [PSPhotoButton buttonWithType:UIButtonTypeCustom];
  b.highlighted = NO;
  b.layer.borderColor = PS_RGB(0xB6B9B8).CGColor;
  b.adjustsImageWhenHighlighted = NO;
  b.accessibilityLabel = label;
  b.hidden = YES;
  [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  [self addSubview:b];
  return b;
}
- (void)snapshot {
  rt::PhotoSnapshot();
}
- (void)leavePhoto {
  rt::PhotoExit();
}

// In the bottom right corner, one beside the other.
- (void)layoutSubviews {
  [super layoutSubviews];
  const CGSize size = self.bounds.size;
  if (size.width <= size.height) return;  // (only in landscape, as the game)
  const CGFloat k = size.height / 603, d = kRound * k;
  CGFloat x = size.width - std::max<CGFloat>(kFromEdge * k, self.safeAreaInsets.right + d / 2 + 4);
  for (PSPhotoButton* b in @[ exitButton, camButton ]) {
    if (std::fabs(b.bounds.size.width - d) > 0.5) {
      b.bounds = CGRectMake(0, 0, d, d);
      b.layer.cornerRadius = d / 2;
      b.layer.borderWidth = 3 * k;
      [b setImage:[PSSvgImage(b == camButton ? @"camera" : @"exit", 38 * k) imageWithTintColor:PS_ACCENT renderingMode:UIImageRenderingModeAlwaysOriginal]
          forState:UIControlStateNormal];
    }
    b.center = CGPointMake(x, size.height - kFromEdge * k);
    x -= kApart * k;
  }
}
- (void)safeAreaInsetsDidChange {
  [super safeAreaInsetsDidChange];
  [self setNeedsLayout];
}

// Where the game's picture is: all of the screen with Aspect Ratio "fill", else 16:9 in its middle.
- (CGRect)picture {
  const CGSize size = self.bounds.size;
  const double shape = 16.0 / 9 * PSSettings.fillWidthFactor;
  const CGFloat w = std::min<CGFloat>(size.width, size.height * shape), h = w / shape;
  return CGRectMake((size.width - w) / 2, (size.height - h) / 2, w, h);
}

- (void)send:(NSSet<UITouch*>*)touches as:(rt::FingerIs)phase {
  const CGRect picture = self.picture;
  if (picture.size.width <= 0 || picture.size.height <= 0) return;
  for (UITouch* touch in touches) {
    NSNumber* finger = [_fingers objectForKey:touch];
    if (!finger) continue;  // (it came down before the menus were there)
    const CGPoint p = [touch locationInView:self];
    rt::MenuFinger(finger.unsignedIntValue, phase, (p.x - picture.origin.x) / picture.size.width, (p.y - picture.origin.y) / picture.size.height);
    if (phase == rt::FingerIs::Up || phase == rt::FingerIs::Gone) [_fingers removeObjectForKey:touch];
  }
}

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  rt::NoteTap();  // played by touch from here on
  if (!_wanted) return;
  for (UITouch* touch in touches) [_fingers setObject:@(++_next) forKey:touch];
  [self send:touches as:rt::FingerIs::Down];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  [self send:touches as:rt::FingerIs::Moved];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  [self send:touches as:rt::FingerIs::Up];
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  [self send:touches as:rt::FingerIs::Gone];
}

- (void)tick:(BOOL)wanted {
  if (_wanted && !wanted) [self releaseAll];
  _wanted = wanted;
  const BOOL photo = wanted && rt::PhotoModeByTouch();
  if (camButton.hidden == photo) {
    camButton.hidden = exitButton.hidden = !photo;
    if (photo) camButton.alpha = exitButton.alpha = CGFloat(PSSettings.shared.touchOpacity) / 100;
  }
}

- (void)releaseAll {
  [_fingers removeAllObjects];
  rt::MenuFingersGone();
}
@end
