#import "TouchDrive.h"

#import <QuartzCore/QuartzCore.h>

#import "Shared.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "../runtime/touch_drive.h"
#include "touch_layout.h"

using touch::Item;

// Sizes are those of the design (docs/TOUCH_CONTROLS_DESIGN.md): pixels of a screen 603 high, scaled by the height
// and by the Scale of "Edit Positions". Where each control is: touch_layout.h.
static const CGFloat kPlateW = 134, kPlateGap = 28;  // the steering buttons
static const CGFloat kPadTravel = 64;  // how far the analogue pad goes each way: its edge is at the arrow then
#define TD_BACK PS_RGB(0x1E1E1E)
#define TD_BORDER PS_RGB(0xB6B9B8)
#define TD_PRESSED PS_RGB(0x3A3C3E)
#define TD_OFF PS_RGB(0x77797A)      // an icon whose button does nothing now
#define TD_UNLIT PS_RGB(0x37393B)
// The blue of the game's own speedometer: its digits, "km/h" and the speedbreaker's bar.
#define TD_BLUE_LIT PS_RGB(0xA6F0DB)
#define TD_BLUE PS_RGB(0x67D4C7)
#define TD_BLUE_END PS_RGB(0x8FEBD9)
#define TD_BLUE_OFF PS_RGB(0x4EAB9B)

#pragma mark - Speedometer

namespace {

// What the speedometer shows, in the steps it can show: it is only drawn when one changes.
struct SpeedoLook {
  int gear = -1, speed = -1;
  int nitrous = 0, speedbreaker = 0;  // 1/112 of the bar
  bool ready = false, kmh = true;
  bool operator==(const SpeedoLook&) const = default;
};
constexpr int kBar = 112;  // the bars' length

int Steps(float part) { return part > 0 ? std::max(1, int(std::lround(part * kBar))) : 0; }

}  // namespace

@interface PSSpeedo : UIView
@property(nonatomic) CGFloat backOpacity;  // its background's only: what it shows stays readable
- (void)show:(const rt::DriveGauges&)g;
@end

@implementation PSSpeedo {
  SpeedoLook _look;
  CFTimeInterval _drawn;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.opaque = NO;
    self.userInteractionEnabled = NO;
    self.contentMode = UIViewContentModeRedraw;
  }
  return self;
}

- (void)show:(const rt::DriveGauges&)g {
  const CFTimeInterval now = CACurrentMediaTime();
  if (now - _drawn < 1.0 / 32) return;  // (30 times a second is enough to read)
  SpeedoLook n;
  n.gear = g.gear;
  n.speed = std::clamp(int(std::lround(std::fabs(g.speed))), 0, 999);
  n.kmh = g.kmh;
  n.nitrous = Steps(g.nitrous);
  n.ready = g.nitrousReady;
  n.speedbreaker = Steps(g.speedbreaker);
  if (n == _look) return;
  _look = n;
  _drawn = now;
  [self setNeedsDisplay];
}

- (void)setBackOpacity:(CGFloat)opacity {
  _backOpacity = opacity;
  [self setNeedsDisplay];
}

// One segment of a digit from a to b, pointed at both ends.
static void Segment(CGContextRef c, CGPoint a, CGPoint b, CGFloat t) {
  const CGFloat h = t / 2, gap = t * 0.18;
  CGContextBeginPath(c);
  if (std::fabs(a.y - b.y) < 0.01) {
    const CGFloat x0 = a.x + gap, x1 = b.x - gap, y = a.y;
    const CGPoint p[] = {{x0, y}, {x0 + h, y - h}, {x1 - h, y - h}, {x1, y}, {x1 - h, y + h}, {x0 + h, y + h}};
    CGContextAddLines(c, p, 6);
  } else {
    const CGFloat y0 = a.y + gap, y1 = b.y - gap, x = a.x;
    const CGPoint p[] = {{x, y0}, {x + h, y0 + h}, {x + h, y1 - h}, {x, y1}, {x - h, y1 - h}, {x - h, y0 + h}};
    CGContextAddLines(c, p, 6);
  }
  CGContextClosePath(c);
  CGContextFillPath(c);
}

// Segments of a digital display: top, upper right, lower right, bottom, lower left, upper left, middle.
enum : uint8_t { sA = 1, sB = 2, sC = 4, sD = 8, sE = 16, sF = 32, sG = 64 };
static const uint8_t kDigits[10] = {
    sA | sB | sC | sD | sE | sF, sB | sC, sA | sB | sG | sE | sD, sA | sB | sG | sC | sD, sF | sG | sB | sC,
    sA | sF | sG | sC | sD, sA | sF | sG | sE | sC | sD, sA | sB | sC, 0x7F, sA | sB | sC | sD | sF | sG};
static const uint8_t kReverse = sE | sG, kNeutral = sB | sC | sE | sF;  // r, N (with a line across)

static void Digit(CGContextRef c, CGRect r, CGFloat t, uint8_t lit) {
  const CGFloat l = CGRectGetMinX(r) + t / 2, x = CGRectGetMaxX(r) - t / 2;
  const CGFloat top = CGRectGetMinY(r) + t / 2, bottom = CGRectGetMaxY(r) - t / 2, mid = (top + bottom) / 2;
  const CGPoint ends[7][2] = {{{l, top}, {x, top}}, {{x, top}, {x, mid}}, {{x, mid}, {x, bottom}}, {{l, bottom}, {x, bottom}},
                              {{l, mid}, {l, bottom}}, {{l, top}, {l, mid}}, {{l, mid}, {x, mid}}};
  for (int pass = 0; pass < 2; pass++) {
    CGContextSetFillColorWithColor(c, (pass ? TD_BLUE_LIT : TD_UNLIT).CGColor);
    for (int i = 0; i < 7; i++)
      if (bool(lit >> i & 1) == bool(pass)) Segment(c, ends[i][0], ends[i][1], t);
  }
}

// A straight bar with round ends, filled from `from` to `to` as far as `part` of it.
static void Bar(CGContextRef c, CGFloat y, int part, UIColor* from, UIColor* to) {
  const CGRect all = CGRectMake(183, y - 3.5, kBar, 7);
  [TD_UNLIT setFill];
  [[UIBezierPath bezierPathWithRoundedRect:all cornerRadius:3.5] fill];
  if (part <= 0) return;
  CGRect full = all;
  full.size.width = std::max<CGFloat>(7, part);
  CGContextSaveGState(c);
  [[UIBezierPath bezierPathWithRoundedRect:full cornerRadius:3.5] addClip];
  CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
  CGGradientRef g = CGGradientCreateWithColors(space, (__bridge CFArrayRef) @[ (__bridge id)from.CGColor, (__bridge id)to.CGColor ], nullptr);
  CGContextDrawLinearGradient(c, g, all.origin, CGPointMake(CGRectGetMaxX(all), all.origin.y), 0);
  CGGradientRelease(g);
  CGColorSpaceRelease(space);
  CGContextRestoreGState(c);
}

- (void)drawRect:(CGRect)rect {
  CGContextRef c = UIGraphicsGetCurrentContext();
  const CGFloat k = self.bounds.size.height / 87;
  CGContextScaleCTM(c, k, k);  // (design pixels, 317 x 87)
  [[TD_BACK colorWithAlphaComponent:self.backOpacity] setFill];
  [[UIBezierPath bezierPathWithRoundedRect:CGRectMake(0, 0, 317, 87) cornerRadius:22] fill];
  const SpeedoLook& s = _look;

  const uint8_t gear = s.gear == 0 ? kReverse : s.gear <= 1 ? kNeutral : kDigits[std::min(s.gear - 1, 9)];
  Digit(c, CGRectMake(24, 26.5, 16, 26), 3, gear);
  if (s.gear == 1 || s.gear < 0) {
    CGContextSetStrokeColorWithColor(c, TD_BLUE_LIT.CGColor);
    CGContextSetLineWidth(c, 3);
    const CGPoint across[] = {{27.6, 30.5}, {36.4, 48.5}};
    CGContextStrokeLineSegments(c, across, 2);
  }
  const int speed = std::max(s.speed, 0);
  const int digits[3] = {speed / 100, speed / 10 % 10, speed % 10};
  for (int i = 0; i < 3; i++) {
    const bool blank = (i == 0 && speed < 100) || (i == 1 && speed < 10);
    Digit(c, CGRectMake(54 + 28 * i, 16.5, 22, 36), 3.9, blank ? 0 : kDigits[digits[i]]);
  }
  static UIFont* const font = [UIFont systemFontOfSize:13.5 weight:UIFontWeightMedium width:UIFontWidthCondensed];
  NSDictionary* look = @{NSFontAttributeName : font, NSForegroundColorAttributeName : TD_BLUE, NSKernAttributeName : @0.5};
  NSString* unit = s.kmh ? @"km/h" : @"mph";
  [unit drawAtPoint:CGPointMake(132 - [unit sizeWithAttributes:look].width, 71 - font.ascender) withAttributes:look];

  auto icon = [](UIImage* image, CGFloat y, CGFloat size, UIColor* color) {
    [[image imageWithTintColor:color renderingMode:UIImageRenderingModeAlwaysOriginal]
        drawInRect:CGRectMake(164 - size / 2, y - size / 2, size, size)];
  };
  static UIImage *const breaker = PSSvgImage(@"speedbreaker", 48), *const bottle = PSSvgImage(@"nitrous", 52);
  icon(breaker, 28.5, 24, s.speedbreaker ? TD_BLUE_LIT : TD_BLUE_OFF);
  Bar(c, 28.5, s.speedbreaker, TD_BLUE, TD_BLUE_END);
  icon(bottle, 58.5, 26, s.ready ? PS_ACCENT : TD_OFF);
  Bar(c, 58.5, s.nitrous, s.ready ? PS_RGB(0xE0AE1E) : PS_RGB(0x6A6C6D), s.ready ? PS_RGB(0xF6CE4C) : PS_RGB(0x8A8C8D));
}

@end

#pragma mark - Controls

namespace {

// What a finger is on. Steering follows the finger; the others are held until it is lifted, but a finger on the
// brake can go over to the accelerator.
enum class Hold { None, Steer, Brake, Gas, Button };
struct Finger {
  Hold hold = Hold::None;
  uint32_t control = 0;  // Button: its rt::TouchControl
  CGPoint at = CGPointZero;
  bool onNitrous = false;  // Gas: on its nitrous icon
};

}  // namespace

@implementation PSTouchDrive {
  PSSpeedo* _speedo;
  NSMapTable<UITouch*, NSNumber*>* _touches;  // which of _fingers each is
  std::array<Finger, 10> _fingers;
  CAShapeLayer *_pause, *_view, *_reset, *_map, *_lookBack, *_breaker, *_raceNow, *_handbrake, *_brake, *_gas;
  CAShapeLayer *_pad, *_knob, *_left, *_right;  // steering: the round pad and its knob (Analogue), the two plates (Buttons)
  CAShapeLayer *_padMarks, *_plateMarks;        // their "<" and ">"
  CALayer *_nitrousIcon, *_breakerIcon;
  CALayer* _steering;  // all of the steering: faded as one
  CAShapeLayer* _gear;                          // only in "Edit Positions": over the game it is the in-game menu's own
  CGFloat _k;       // points to a design pixel
  double _scales[touch::kItems];  // 1: the design's size
  touch::Screen _screen;
  touch::Point _saved[touch::kItems];  // as moved in "Edit Positions"
  bool _moved[touch::kItems];
  touch::Point _centers[touch::kItems];   // where they are now
  UIInterfaceOrientation _laidOut;
  BOOL _analogue, _ready, _breakerLeft, _raceNowShown;  // (nitrous can be used, there is speedbreaker, Race Now is there)
  float _steer, _target;  // now, and where the fingers want it
  CFTimeInterval _last;
  uint32_t _held;
  BOOL _wasShown;
  BOOL _editing;  // in "Edit Positions", shrunk: how large the screen itself is, and its safe area
  CGSize _editScreen;
  UIEdgeInsets _editSafe;
}

static CAShapeLayer* Plate(CALayer* in, bool border) {
  CAShapeLayer* l = [CAShapeLayer layer];
  l.fillColor = TD_BACK.CGColor;
  if (border) l.strokeColor = TD_BORDER.CGColor;
  l.lineJoin = kCALineJoinRound;
  [in addSublayer:l];
  return l;
}

static CAShapeLayer* Lines(CALayer* in, UIColor* color) {
  CAShapeLayer* l = [CAShapeLayer layer];
  l.fillColor = nil;
  l.strokeColor = color.CGColor;
  l.lineCap = kCALineCapRound;
  l.lineJoin = kCALineJoinRound;
  [in addSublayer:l];
  return l;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.multipleTouchEnabled = YES;
    self.exclusiveTouch = NO;
    self.hidden = YES;
    _touches = [NSMapTable strongToStrongObjectsMapTable];
    _analogue = [PSSettings.shared.touchSteering isEqualToString:@"analogue"];
    CALayer* me = self.layer;
    _pause = Plate(me, false), _view = Plate(me, false), _reset = Plate(me, false), _map = Plate(me, false);
    _lookBack = Plate(me, true), _breaker = Plate(me, true), _raceNow = Plate(me, true);
    _handbrake = Plate(me, true), _brake = Plate(me, true), _gas = Plate(me, true);
    _steering = [CALayer layer];
    [me addSublayer:_steering];
    _left = Plate(_steering, true), _right = Plate(_steering, true), _pad = Plate(_steering, true);
    _plateMarks = Lines(_steering, PS_ACCENT), _padMarks = Lines(_steering, PS_ACCENT);
    _knob = Plate(_steering, false);
    _knob.fillColor = PS_ACCENT.CGColor;
    _nitrousIcon = [CALayer layer];
    _breakerIcon = [CALayer layer];
    _speedo = [PSSpeedo new];
    [self addSubview:_speedo];
    _dimmedOpacity = 1;
    [self readLayout];
    [self fade];
  }
  return self;
}

- (void)readLayout {
  PSSettings* st = PSSettings.shared;
  for (int i = 0; i < touch::kItems; i++) {
    NSNumber* own = st.touchScales[@(touch::kItemIds[i])];
    _scales[i] = touch::Scale(double(st.touchScale) / 100, own ? own.doubleValue : 1);
  }
  for (int i = 0; i < touch::kItems; i++) {
    NSArray<NSNumber*>* at = st.touchPositions[@(touch::kItemIds[i])];
    _moved[i] = at != nil;
    if (at) _saved[i] = {at[0].doubleValue, at[1].doubleValue};
  }
}

// The Opacity setting: each control as a whole, but the speedometer's background only. Each has its own, so what is
// blended is no larger than they are.
- (void)fade {
  float opacity = float(PSSettings.shared.touchOpacity) / 100;
  if (_editing) opacity = std::max(opacity, 0.6f);  // (what can't be seen can't be moved)
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  for (CALayer* l in @[ _steering, _lookBack, _breaker, _raceNow, _handbrake, _brake, _gas ]) l.opacity = opacity;
  [CATransaction commit];
  for (CALayer* l in @[ _pause, _view, _reset, _map ]) l.opacity = _dimmed ? std::min(opacity, _dimmedOpacity) : opacity;
  _speedo.backOpacity = opacity;
}

- (void)setDimmed:(BOOL)dimmed {
  if (_dimmed == dimmed) return;
  _dimmed = dimmed;
  [self fade];
}

- (void)settingsChanged {
  const BOOL analogue = [PSSettings.shared.touchSteering isEqualToString:@"analogue"];
  if (analogue != _analogue) {
    [self releaseAll];
    _analogue = analogue;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    [self place];
    [self arrange];
    [CATransaction commit];
  }
  [self fade];
}

- (BOOL)shown {
  return !self.hidden;
}
- (CGPoint)middle:(Item)i {
  return CGPointMake(_centers[i].x * _k, _centers[i].y * _k);
}
// What an item covers, in design pixels.
- (touch::Box)box:(Item)i {
  const touch::Point half = touch::Half(i, _analogue);
  return touch::Around(_centers[i], {half.x * _scales[i], half.y * _scales[i]});
}
- (CGPoint)gearCenter {
  return [self middle:touch::kMenu];
}
- (CGFloat)gearSize {
  return 60 * _k * _scales[touch::kMenu];
}
// The top of what is in the lower middle of the screen, where the gyro's roll line goes: its bottom if nothing is.
- (CGFloat)lookBackTop {
  double top = touch::kDesignH;
  for (int i = 0; i < touch::kItems; i++) {
    const touch::Box b = [self box:Item(i)];
    if (b.right > _screen.w * 0.35 && b.left < _screen.w * 0.65 && b.bottom > touch::kDesignH * 0.75) top = std::min(top, b.top);
  }
  return std::max(top, touch::kDesignH / 2) * _k;
}

- (void)icon:(UIImage*)image in:(CALayer*)parent at:(CGPoint)center color:(UIColor*)color {
  if (!image) return;
  CALayer* l = [CALayer layer];
  [self put:image on:l at:center color:color];
  [parent addSublayer:l];
}
- (void)put:(UIImage*)image on:(CALayer*)l at:(CGPoint)center color:(UIColor*)color {
  UIImage* tinted = [image imageWithTintColor:color renderingMode:UIImageRenderingModeAlwaysOriginal];
  // (a tinted symbol has no CGImage of its own colour: drawn once)
  UIGraphicsImageRenderer* r = [[UIGraphicsImageRenderer alloc] initWithSize:tinted.size];
  UIImage* drawn = [r imageWithActions:^(UIGraphicsImageRendererContext*) { [tinted drawAtPoint:CGPointZero]; }];
  l.contents = (__bridge id)drawn.CGImage;
  l.contentsScale = drawn.scale;
  l.frame = CGRectMake(center.x - drawn.size.width / 2, center.y - drawn.size.height / 2, drawn.size.width, drawn.size.height);
}

- (void)layoutSubviews {
  [super layoutSubviews];
  const CGSize size = self.bounds.size;
  if (size.width <= size.height) return;  // (only in landscape, as the game)
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _k = size.height / touch::kDesignH;
  // Shrunk in "Edit Positions": the room at its edges is that of the whole screen, shrunk as well.
  const CGFloat shrunk = _editing ? size.height / std::max<CGFloat>(1, _editScreen.height) : 1;
  const UIEdgeInsets safe = _editing ? _editSafe : self.safeAreaInsets;
  const UIInterfaceOrientation o = self.window.windowScene.interfaceOrientation;
  _laidOut = o;
  _screen.w = size.width / _k;
  _screen.px = shrunk / _k;
  _screen.safeLeft = safe.left * _screen.px;
  _screen.safeRight = safe.right * _screen.px;
  // The camera cut-out is in the middle of one of the short sides.
  _screen.camera = o == UIInterfaceOrientationLandscapeLeft ? 1 : o == UIInterfaceOrientationLandscapeRight ? -1 : 0;
  CGFloat k = _k;  // points to a design pixel of the control being drawn
  auto of = [&](Item i) { k = self->_k * self->_scales[i]; };

  auto round = [&](CAShapeLayer* l, CGFloat r, UIImage* icon, UIColor* color) {
    l.sublayers = nil;
    l.lineWidth = 3 * k;
    l.path = [UIBezierPath bezierPathWithArcCenter:CGPointZero radius:r * k startAngle:0 endAngle:2 * M_PI clockwise:YES].CGPath;
    [self icon:icon in:l at:CGPointZero color:color];
  };
  of(touch::kMenu);
  if (_gear) round(_gear, 30, PSSymbol(@"gearshape.fill", 27 * k, UIImageSymbolWeightRegular), UIColor.whiteColor);
  of(touch::kPause);
  round(_pause, 30, PSSymbol(@"pause.fill", 24 * k, UIImageSymbolWeightBold), UIColor.whiteColor);
  of(touch::kView);
  round(_view, 30, PSSymbol(@"camera.fill", 21 * k, UIImageSymbolWeightRegular), UIColor.whiteColor);
  of(touch::kReset);
  round(_reset, 30, PSSymbol(@"arrow.clockwise", 25 * k, UIImageSymbolWeightSemibold), UIColor.whiteColor);
  of(touch::kMap);
  round(_map, 30, PSSvgImage(@"map", 33 * k), UIColor.whiteColor);
  of(touch::kLookBack);
  round(_lookBack, 34, PSSvgImage(@"rear-view", 48 * k), PS_ACCENT);
  of(touch::kSpeedbreaker);
  round(_breaker, 34, nil, nil);
  [self drawBreaker];
  [_breaker addSublayer:_breakerIcon];
  of(touch::kRaceNow);
  round(_raceNow, 34, nil, nil);
  [self icon:PSSvgImage(@"race-now", 42 * k) in:_raceNow at:CGPointMake(0.6 * k, 0) color:PS_ACCENT];
  of(touch::kHandbrake);
  round(_handbrake, 34, PSSvgImage(@"handbrake", 48 * k), PS_ACCENT);

  auto plate = [&](CAShapeLayer* l, CGFloat width, CGFloat height, CGFloat radius) {
    l.sublayers = nil;
    l.lineWidth = 5 * k;
    const CGRect about = CGRectMake(-width / 2 * k, -height / 2 * k, width * k, height * k);
    l.path = [UIBezierPath bezierPathWithRoundedRect:about cornerRadius:radius * k].CGPath;
  };
  auto rows = [&](CAShapeLayer* l, CGFloat halfWidth, CGFloat first, int n) {  // (accent lines, 18 apart)
    UIBezierPath* p = [UIBezierPath bezierPath];
    for (int i = 0; i < n; i++) {
      [p moveToPoint:CGPointMake(-halfWidth * k, (first + 18 * i) * k)];
      [p addLineToPoint:CGPointMake(halfWidth * k, (first + 18 * i) * k)];
    }
    l.lineWidth = 3 * k;
    l.path = p.CGPath;
  };
  of(touch::kBrake);
  plate(_brake, 147, 123, 30);
  rows(Lines(_brake, PS_ACCENT), 58, -36, 5);
  of(touch::kGas);
  plate(_gas, 89, 175, 30);
  rows(Lines(_gas, PS_ACCENT), 29, -8.5, 5);
  [self drawNitrous];
  [_gas addSublayer:_nitrousIcon];

  of(touch::kSteering);
  round(_pad, 62, nil, nil);
  _pad.lineWidth = 5 * k;
  _knob.path = [UIBezierPath bezierPathWithArcCenter:CGPointZero radius:26 * k startAngle:0 endAngle:2 * M_PI clockwise:YES].CGPath;
  for (CAShapeLayer* l in @[ _left, _right ]) plate(l, kPlateW, 108, 30);
  auto marks = [&](CAShapeLayer* l, CGFloat x, CGFloat halfWidth, CGFloat halfHeight) {  // "<" and ">", x from the middle
    UIBezierPath* p = [UIBezierPath bezierPath];
    for (int side = -1; side <= 1; side += 2) {
      [p moveToPoint:CGPointMake(side * (x - halfWidth) * k, -halfHeight * k)];
      [p addLineToPoint:CGPointMake(side * (x + halfWidth) * k, 0)];
      [p addLineToPoint:CGPointMake(side * (x - halfWidth) * k, halfHeight * k)];
    }
    l.lineWidth = 3 * k;
    l.path = p.CGPath;
  };
  marks(_plateMarks, (kPlateW + kPlateGap) / 2, 8, 18);
  marks(_padMarks, 135, 6, 14);
  [self place];
  [self arrange];
  [CATransaction commit];
  // The minimap, at its own size: above where the steering is until it is moved, beside the column of buttons.
  if (!_editing) {
    const touch::Point menu = touch::DefaultCenter(touch::kMenu, _screen);
    rt::SetTouchMinimap((menu.x + 139) * _k, 332 * _k, size.width, size.height);
  }
}

// Everything to its place, for the steering in use.
- (void)place {
  for (int i = 0; i < touch::kItems; i++)
    _centers[i] = touch::Place(Item(i), _moved[i] ? &_saved[i] : nullptr, _scales[i], _analogue, _screen, !_editing);
  const struct {
    Item item;
    CALayer* layer;
  } all[] = {{touch::kMenu, _gear},   {touch::kPause, _pause},       {touch::kView, _view},
             {touch::kReset, _reset}, {touch::kMap, _map},           {touch::kLookBack, _lookBack},
             {touch::kSpeedbreaker, _breaker}, {touch::kRaceNow, _raceNow}, {touch::kHandbrake, _handbrake},
             {touch::kBrake, _brake}, {touch::kGas, _gas}};
  for (const auto& a : all) a.layer.position = [self middle:a.item];
  const CGPoint m = [self middle:touch::kSteering];
  const CGFloat out = (kPlateW + kPlateGap) / 2 * _k * _scales[touch::kSteering];
  _left.position = CGPointMake(m.x - out, m.y);
  _right.position = CGPointMake(m.x + out, m.y);
  _plateMarks.position = _padMarks.position = m;
  [self placePad];
  const CGFloat k = _k * _scales[touch::kSpeedo];
  const CGRect speedo = CGRectMake(0, 0, 317 * k, 87 * k);
  if (!CGSizeEqualToSize(_speedo.bounds.size, speedo.size)) _speedo.bounds = speedo;
  _speedo.center = [self middle:touch::kSpeedo];
}

- (void)placePad {  // the analogue pad, where it is steered to: sideways only
  const CGPoint m = [self middle:touch::kSteering];
  _pad.position = _knob.position = CGPointMake(m.x + (_analogue ? _steer : 0) * kPadTravel * _k * _scales[touch::kSteering], m.y);
}

- (void)drawNitrous {  // the bottle: grey while the game takes no nitrous (none fitted, none left, not now)
  const CGFloat k = _k * _scales[touch::kGas];
  [self put:PSSvgImage(@"nitrous", 54 * k) on:_nitrousIcon at:CGPointMake(0, -47 * k) color:_ready ? PS_ACCENT : TD_OFF];
}
- (void)drawBreaker {
  const CGFloat k = _k * _scales[touch::kSpeedbreaker];
  [self put:PSSvgImage(@"speedbreaker", 42 * k) on:_breakerIcon at:CGPointZero color:_breakerLeft ? PS_ACCENT : TD_OFF];
}

- (void)arrange {  // what depends on the settings and on where the car is
  _pad.hidden = _knob.hidden = _padMarks.hidden = !_analogue;
  _left.hidden = _right.hidden = _plateMarks.hidden = _analogue;
  _raceNow.hidden = !_raceNowShown;
}

- (void)safeAreaInsetsDidChange {
  [super safeAreaInsetsDidChange];
  [self setNeedsLayout];
}

#pragma mark Fingers

// Which control is at a point: more than what is drawn (touch::Margin), as thumbs aren't looked at. Where two could
// be, the closest one, or the one on top.
- (Finger)at:(CGPoint)p {
  Finger f;
  f.at = p;
  const touch::Point at = {p.x / _k, p.y / _k};
  int best = -1;
  double least = 0;
  for (int i = touch::kPause; i <= touch::kSteering; i++) {  // (the gear is the in-game menu's; the speedometer takes none)
    if (i == touch::kRaceNow && !_raceNowShown) continue;
    const touch::Box b = [self box:Item(i)];
    if (!touch::Takes(Item(i), at, b, _analogue)) continue;
    const double d = touch::Outside(at, b);
    if (best < 0 || d <= least) best = i, least = d;
  }
  auto button = [&](uint32_t c) {
    f.hold = Hold::Button;
    f.control = c;
  };
  switch (best) {
    case touch::kPause: button(rt::kTouchPause); break;
    case touch::kView: button(rt::kTouchView); break;
    case touch::kReset: button(rt::kTouchReset); break;
    case touch::kLookBack: button(rt::kTouchLookBack); break;
    case touch::kHandbrake: button(rt::kTouchHandbrake); break;
    case touch::kMap: button(rt::kTouchMap); break;
    case touch::kSpeedbreaker: button(rt::kTouchSpeedbreaker); break;
    case touch::kRaceNow: button(rt::kTouchRaceNow); break;
    case touch::kBrake: f.hold = Hold::Brake; break;
    case touch::kGas: f.hold = Hold::Gas; break;
    case touch::kSteering: f.hold = Hold::Steer; break;
    default: break;
  }
  return f;
}

- (UIView*)hitTest:(CGPoint)point withEvent:(UIEvent*)event {
  if (self.hidden || !self.userInteractionEnabled || _editing) return nil;
  return [self at:point].hold != Hold::None ? self : nil;  // (the rest of the screen is the game's)
}

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  for (UITouch* t in touches) {
    const Finger f = [self at:[t locationInView:self]];
    for (size_t i = 0; i < _fingers.size() && f.hold != Hold::None; i++) {
      if (_fingers[i].hold != Hold::None) continue;
      _fingers[i] = f;
      [_touches setObject:@(i) forKey:t];
      break;
    }
  }
  [self apply];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  for (UITouch* t in touches)
    if (NSNumber* i = [_touches objectForKey:t]) _fingers[i.unsignedIntegerValue].at = [t locationInView:self];
  [self apply];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  for (UITouch* t in touches)
    if (NSNumber* i = [_touches objectForKey:t]) {
      _fingers[i.unsignedIntegerValue] = Finger();
      [_touches removeObjectForKey:t];
    }
  [self apply];
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  [self touchesEnded:touches withEvent:event];
}

- (void)releaseAll {
  _fingers.fill(Finger());
  [_touches removeAllObjects];
  _steer = 0;
  [self apply];
}

// What the fingers hold now, to the game and onto the controls.
- (void)apply {
  const CFTimeInterval now = CACurrentMediaTime();
  uint32_t held = 0;
  float want = 0;  // steering
  const touch::Box gas = [self box:touch::kGas], brake = [self box:touch::kBrake];
  for (Finger& f : _fingers) {
    if (f.hold == Hold::Button) held |= f.control;
    const touch::Point at = {f.at.x / _k, f.at.y / _k};
    if (f.hold == Hold::Brake && touch::Takes(touch::kGas, at, gas, _analogue) && touch::Outside(at, gas) < touch::Outside(at, brake))
      f.hold = Hold::Gas;
    if (f.hold == Hold::Brake) held |= rt::kTouchBrake;
    if (f.hold == Hold::Gas) {  // (until the finger is lifted, wherever it goes)
      held |= rt::kTouchGas;
      // Nitrous for as long as the finger is on the icon. Leaving it takes a bit more than coming onto it, so a thumb at
      // its edge doesn't switch it on and off.
      const double middle = _centers[touch::kGas].y, size = _scales[touch::kGas];
      f.onNitrous = f.onNitrous ? at.y < middle - 11.5 * size && at.x > gas.left - 30
                                : at.y < middle - 28.5 * size && at.x > gas.left - 14;
      if (f.onNitrous) held |= rt::kTouchNitrous;
    }
    if (f.hold == Hold::Steer) {
      const double x = at.x - _centers[touch::kSteering].x;
      if (_analogue)
        want = float(std::clamp(x / (kPadTravel * _scales[touch::kSteering]), -1.0, 1.0));  // (the pad stays under the finger)
      else
        want = x < 0 ? -1 : 1;
    }
  }
  const CFTimeInterval dt = std::min(now - _last, 0.1);
  _last = now;
  const bool turned = want != _target;
  _target = want;
  if (_analogue) {
    _steer = want;
  } else if (_steer != want) {  // the buttons turn the wheel quickly, not at once: 0.14 s to full lock, 0.1 s back
    const bool back = want == 0 || want * _steer < 0;
    const float step = float(dt / (back ? 0.10 : 0.14));
    _steer = want > _steer ? std::min(want, _steer + step) : std::max(want, _steer - step);
  }
  rt::SetTouchDrive(held, _steer);

  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  if (_analogue) [self placePad];
  if (turned) {
    _left.fillColor = (want < 0 ? TD_PRESSED : TD_BACK).CGColor;
    _right.fillColor = (want > 0 ? TD_PRESSED : TD_BACK).CGColor;
  }
  if (held != _held) {
    _held = held;
    auto lit = [&](CAShapeLayer* l, uint32_t c) { l.fillColor = (held & c ? TD_PRESSED : TD_BACK).CGColor; };
    lit(_pause, rt::kTouchPause);
    lit(_view, rt::kTouchView);
    lit(_reset, rt::kTouchReset);
    lit(_lookBack, rt::kTouchLookBack);
    lit(_handbrake, rt::kTouchHandbrake);
    lit(_brake, rt::kTouchBrake);
    lit(_gas, rt::kTouchGas);
    lit(_map, rt::kTouchMap);
    lit(_breaker, rt::kTouchSpeedbreaker);
    lit(_raceNow, rt::kTouchRaceNow);
  }
  [CATransaction commit];
}

- (void)tick {
  // Turned from one landscape to the other, nothing else asks for a new layout: size and safe area stay the same.
  if (self.window.windowScene.interfaceOrientation != _laidOut) [self setNeedsLayout];
  const rt::DriveGauges g = rt::TouchGauges();
  if (g.controls != _wasShown) {
    _wasShown = g.controls;
    if (!g.controls) [self releaseAll];
    [self placePad];
    self.hidden = !g.controls;
  }
  if (!g.controls) return;
  const BOOL breakerLeft = g.speedbreaker > 0;
  if (g.nitrousReady != _ready || breakerLeft != _breakerLeft || g.raceNow != _raceNowShown) {
    const BOOL bottle = g.nitrousReady != _ready, clock = breakerLeft != _breakerLeft;
    _ready = g.nitrousReady;
    _breakerLeft = breakerLeft;
    _raceNowShown = g.raceNow;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (bottle) [self drawNitrous];
    if (clock) [self drawBreaker];
    [self arrange];
    [CATransaction commit];
  }
  _speedo.hidden = !g.speedo;
  if (g.speedo) [_speedo show:g];
  if (_steer != _target)
    [self apply];  // (the wheel is still turning)
  else
    _last = CACurrentMediaTime();
}

#pragma mark Edit Positions

- (instancetype)initForScreen:(CGSize)screen safeArea:(UIEdgeInsets)safe {
  if ((self = [self initWithFrame:CGRectZero])) {
    _editing = YES;
    _editScreen = screen;
    _editSafe = safe;
    _gear = Plate(self.layer, false);
    _ready = _breakerLeft = _raceNowShown = YES;
    self.hidden = NO;
    [self fade];
    rt::DriveGauges g;  // (what they look like)
    g.speed = 128, g.gear = 5;
    g.nitrous = 0.85f, g.nitrousReady = true;
    g.speedbreaker = 0.72f;
    [_speedo show:g];
  }
  return self;
}

- (void)edited {
  [self readLayout];
  [self setNeedsLayout];
  [self layoutIfNeeded];
}

- (CGRect)safeArea {
  const touch::Box b = touch::SafeArea(_screen);
  return CGRectMake(b.left * _k, b.top * _k, (b.right - b.left) * _k, (b.bottom - b.top) * _k);
}

- (CGRect)frameOf:(NSInteger)item {
  const touch::Box b = [self box:Item(item)];
  return CGRectMake(b.left * _k, b.top * _k, (b.right - b.left) * _k, (b.bottom - b.top) * _k);
}

- (double)scaleOf:(NSInteger)item {
  return _scales[item];
}

- (CGFloat)cornerOf:(NSInteger)item {
  const CGFloat k = _k * _scales[item];
  switch (item) {
    case touch::kBrake:
    case touch::kGas:
    case touch::kSteering: return 32.5 * k;
    case touch::kSpeedo: return 22 * k;
    default: return [self frameOf:item].size.height / 2;
  }
}

- (NSInteger)itemAt:(CGPoint)p {
  const touch::Point at = {p.x / _k, p.y / _k};
  NSInteger best = NSNotFound;
  double least = 24;  // (as small as they may be: this much around them counts too)
  for (int i = 0; i < touch::kItems; i++) {
    const double d = touch::Outside(at, [self box:Item(i)]);
    if (d <= least) best = i, least = d;
  }
  return best;
}

- (void)move:(NSInteger)item to:(CGPoint)p {
  touch::Point half = touch::Half(Item(item), _analogue);
  half.x *= _scales[item], half.y *= _scales[item];
  touch::Point c = touch::Inside({p.x / _k, p.y / _k}, half, touch::SafeArea(_screen));
  if (item == touch::kSteering && _analogue) c.x -= touch::kPadFromPlates.x, c.y -= touch::kPadFromPlates.y;
  c.x -= _screen.w / 2;
  _saved[item] = c;
  _moved[item] = true;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  [self place];
  [CATransaction commit];
}

- (void)keepMoves {
  PSSettings* st = PSSettings.shared;
  NSMutableDictionary* at = [NSMutableDictionary dictionary];
  for (int i = 0; i < touch::kItems; i++)
    if (_moved[i]) at[@(touch::kItemIds[i])] = @[ @(std::round(_saved[i].x * 10) / 10), @(std::round(_saved[i].y * 10) / 10) ];
  st.touchPositions = at;
  [st save];
}

@end
