#import "MenuPad.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "../runtime/input.h"
#include "../runtime/touch_ui.h"
#import "Shared.h"
#include "touch_layout.h"

namespace {

// Middles in the touch controls' design pixels (touch_layout.h: 603 high): x from the left edge, or from the right one.
struct Key {
  uint32_t button;
  const char* name;    // what is on it; a symbol's name for the d-pad
  const char* spoken;
  double x, y;
  double w, h;         // round where they are the same
  bool right;
};
constexpr double kPadX = 178, kPadY = 470, kArm = 58, kFaceX = 158, kFaceY = 470, kFace = 60;
const Key kKeys[] = {
    {rt::kPadUp, "chevron.up", "Up", kPadX, kPadY - kArm, 56, 56, false},
    {rt::kPadDown, "chevron.down", "Down", kPadX, kPadY + kArm, 56, 56, false},
    {rt::kPadLeft, "chevron.left", "Left", kPadX - kArm, kPadY, 56, 56, false},
    {rt::kPadRight, "chevron.right", "Right", kPadX + kArm, kPadY, 56, 56, false},
    {rt::kPadA, "A", "A", kFaceX, kFaceY + kFace, 60, 60, true},
    {rt::kPadB, "B", "B", kFaceX - kFace, kFaceY, 60, 60, true},  // (right of the middle)
    {rt::kPadX, "X", "X", kFaceX + kFace, kFaceY, 60, 60, true},
    {rt::kPadY, "Y", "Y", kFaceX, kFaceY - kFace, 60, 60, true},
    {rt::kMenuLeftTrigger, "LT", "Left trigger", kPadX - 41, 300, 74, 44, false},
    {rt::kPadLShoulder, "LB", "Left bumper", kPadX + 41, 300, 74, 44, false},
    {rt::kPadRShoulder, "RB", "Right bumper", kFaceX + 41, 300, 74, 44, true},
    {rt::kMenuRightTrigger, "RT", "Right trigger", kFaceX - 41, 300, 74, 44, true},
    {rt::kPadStart, "START", "Start", kFaceX, 44, 96, 44, true},
};
constexpr size_t kKeyCount = std::size(kKeys);
constexpr uint32_t kDpad = rt::kPadUp | rt::kPadDown | rt::kPadLeft | rt::kPadRight;
constexpr double kAround = 12;              // each one takes this much around it too
constexpr CFTimeInterval kRest = 4;         // untouched for this long: it fades, so the game's screen is seen
constexpr CGFloat kResting = 0.35;

}  // namespace

@implementation PSMenuPad {
  CAShapeLayer* _plates[kKeyCount];
  CGPoint _centers[kKeyCount];
  NSMapTable<UITouch*, NSNumber*>* _touches;  // to the button each finger is on (0: none now)
  uint32_t _held;
  CGFloat _k;
  CFTimeInterval _touchedAt;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.multipleTouchEnabled = YES;
    self.hidden = YES;
    _touches = [NSMapTable strongToStrongObjectsMapTable];
    for (size_t i = 0; i < kKeyCount; i++) {
      CAShapeLayer* l = _plates[i] = [CAShapeLayer layer];
      l.fillColor = PS_RGB(0x1E1E1E).CGColor;
      l.strokeColor = PS_RGB(0xB6B9B8).CGColor;
      [self.layer addSublayer:l];
    }
  }
  return self;
}

- (void)safeAreaInsetsDidChange {
  [super safeAreaInsetsDidChange];
  [self setNeedsLayout];
}

- (void)layoutSubviews {
  [super layoutSubviews];
  const CGSize size = self.bounds.size;
  if (size.width <= size.height) return;  // (only in landscape, as the game)
  _k = size.height / touch::kDesignH;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  // Never in the unsafe area: at the design's distance from the edges otherwise.
  const CGFloat least = kPadX - kArm - 28;
  const CGFloat left = std::max<CGFloat>(0, self.safeAreaInsets.left / _k + 4 - least);
  const CGFloat right = std::max<CGFloat>(0, self.safeAreaInsets.right / _k + 4 - (kFaceX - kFace - 30));
  for (size_t i = 0; i < kKeyCount; i++) {
    const Key& key = kKeys[i];
    _centers[i] = CGPointMake(key.right ? size.width - (key.x + right) * _k : (key.x + left) * _k, key.y * _k);
    CAShapeLayer* l = _plates[i];
    l.sublayers = nil;
    l.lineWidth = 3 * _k;
    l.position = _centers[i];
    const CGRect about = CGRectMake(-key.w / 2 * _k, -key.h / 2 * _k, key.w * _k, key.h * _k);
    l.path = [UIBezierPath bezierPathWithRoundedRect:about cornerRadius:key.h / 2 * _k].CGPath;
    UIImage* label = [self label:key];
    CALayer* on = [CALayer layer];
    on.contents = (__bridge id)label.CGImage;
    on.contentsScale = label.scale;
    on.frame = CGRectMake(-label.size.width / 2, -label.size.height / 2, label.size.width, label.size.height);
    [l addSublayer:on];
  }
  [CATransaction commit];
}

- (UIImage*)label:(const Key&)key {
  NSString* name = @(key.name);
  if (key.button & kDpad) {
    UIImage* arrow = [PSSymbol(name, 22 * _k, UIImageSymbolWeightBold) imageWithTintColor:PS_ACCENT
                                                                            renderingMode:UIImageRenderingModeAlwaysOriginal];
    UIGraphicsImageRenderer* r = [[UIGraphicsImageRenderer alloc] initWithSize:arrow.size];
    return [r imageWithActions:^(UIGraphicsImageRendererContext*) { [arrow drawAtPoint:CGPointZero]; }];
  }
  NSDictionary* look = @{
    NSFontAttributeName : [UIFont systemFontOfSize:(name.length == 1 ? 26 : name.length == 2 ? 20 : 17) * _k weight:UIFontWeightBold],
    NSForegroundColorAttributeName : PS_ACCENT,
  };
  const CGSize size = [name sizeWithAttributes:look];
  UIGraphicsImageRenderer* r = [[UIGraphicsImageRenderer alloc] initWithSize:size];
  return [r imageWithActions:^(UIGraphicsImageRendererContext*) { [name drawAtPoint:CGPointZero withAttributes:look]; }];
}

// The button at a point: the closest one that takes it.
- (uint32_t)at:(CGPoint)p {
  uint32_t best = 0;
  double least = kAround;
  for (size_t i = 0; i < kKeyCount && _k > 0; i++) {
    const touch::Box b = touch::Around({_centers[i].x / _k, _centers[i].y / _k}, {kKeys[i].w / 2, kKeys[i].h / 2});
    const double d = touch::Outside({p.x / _k, p.y / _k}, b);
    if (d < least || (d == 0 && !best)) best = kKeys[i].button, least = d;
  }
  return best;
}

- (UIView*)hitTest:(CGPoint)point withEvent:(UIEvent*)event {
  return !self.hidden && self.userInteractionEnabled && [self at:point] ? self : nil;
}

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  for (UITouch* t in touches) [_touches setObject:@([self at:[t locationInView:self]]) forKey:t];
  [self apply];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  // A thumb may slide about on the d-pad. Any other button is the one it came down on, until it is lifted.
  for (UITouch* t in touches) {
    NSNumber* on = [_touches objectForKey:t];
    if (!on || !(on.unsignedIntValue & kDpad)) continue;
    if (const uint32_t now = [self at:[t locationInView:self]] & kDpad) [_touches setObject:@(now) forKey:t];
  }
  [self apply];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  for (UITouch* t in touches) [_touches removeObjectForKey:t];
  [self apply];
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  [self touchesEnded:touches withEvent:event];
}

- (void)releaseAll {
  [_touches removeAllObjects];
  [self apply];
}

- (void)apply {
  uint32_t held = 0;
  for (UITouch* t in _touches) held |= [_touches objectForKey:t].unsignedIntValue;
  if (held) [self touched];
  if (held == _held) return;
  if (held & ~_held) rt::NoteTap();
  _held = held;
  rt::SetTouchMenu(held, 0, 0);
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  for (size_t i = 0; i < kKeyCount; i++)
    _plates[i].fillColor = (held & kKeys[i].button ? PS_RGB(0x3A3C3E) : PS_RGB(0x1E1E1E)).CGColor;
  [CATransaction commit];
}

- (void)touched {
  _touchedAt = CACurrentMediaTime();
  self.alpha = [self most];
}
- (CGFloat)most {
  return CGFloat(PSSettings.shared.touchOpacity) / 100;
}
- (void)settingsChanged {
  [self touched];
}

- (void)tick:(BOOL)wanted {
  if (wanted == self.hidden) {
    [self releaseAll];
    self.hidden = !wanted;
    [self touched];
  }
  if (!wanted) return;
  if (_held) {
    [self touched];
  } else if (const CFTimeInterval rested = CACurrentMediaTime() - _touchedAt; rested > kRest) {
    const CGFloat most = [self most], rest = std::min(most, kResting);
    self.alpha = most + (rest - most) * std::min<CGFloat>(1, (rested - kRest) / 0.5);
  }
}

@end
