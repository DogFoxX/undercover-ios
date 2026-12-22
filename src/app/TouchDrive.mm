#import "TouchDrive.h"

#import <QuartzCore/QuartzCore.h>

#import "Shared.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "../runtime/touch_drive.h"

// Sizes and places are those of the design (docs/TOUCH_CONTROLS_DESIGN.md): pixels of a screen
// 1311 x 603, scaled by the height. What is on the left keeps its distance to the left edge, what
// is on the right to the right one.
static const CGFloat kDesignW = 1311, kDesignH = 603;
static const CGFloat kPadTravel = 64;  // how far the analogue pad goes each way: its edge is at the arrow then
#define TD_BACK PS_RGB(0x1E1E1E)
#define TD_BORDER PS_RGB(0xB6B9B8)
#define TD_PRESSED PS_RGB(0x3A3C3E)

#pragma mark - Speedometer

namespace {

constexpr int kRpmBars = 45, kBoostBars = 22;

// What the speedometer shows, in the steps it can show: it is only drawn when one changes.
struct SpeedoLook {
  int gear = -1, speed = -1, rpm = 0, red = 0, perfectFrom = 0, perfectTo = 0;
  int shots = 0, nitrous = 0;  // (1/60 of the bar)
  int boost = 0;
  bool hasNitrous = false, refilling = false, empty = false, hasTurbo = false;
  bool abs = false, sm = false, tc = false;
  bool operator==(const SpeedoLook&) const = default;
};

// No shot to use now: none left, or the next one is still filling up.
bool NoShotLeft(const rt::DriveGauges& g) { return g.nitrousEmpty || (g.shots <= 0 && !g.nitrousUsed); }
bool Refilling(const rt::DriveGauges& g) { return !g.nitrousUsed && g.nitrousLeft < 0.995f; }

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
  const float most = std::max(g.maxRpm, 1.f);
  auto bar = [&](float rpm) { return std::clamp(int(std::lround(rpm / most * kRpmBars)), 0, kRpmBars); };
  n.rpm = bar(g.rpm);
  n.red = bar(g.redline);
  if (g.perfectHigh > g.perfectLow && g.perfectLow > 0) {
    n.perfectFrom = bar(g.perfectLow);
    n.perfectTo = std::max(n.perfectFrom + 1, bar(g.perfectHigh));
  }
  n.hasNitrous = g.nitrous;
  if (g.nitrous) {
    n.shots = std::clamp(g.shots, 0, 9);
    n.empty = NoShotLeft(g);
    n.nitrous = n.empty ? 60 : int(std::lround(g.nitrousLeft * 60));
    n.refilling = Refilling(g);
  }
  n.hasTurbo = g.turbo;
  if (g.turbo) n.boost = std::clamp(int(std::lround(g.boost * kBoostBars)), 0, kBoostBars);
  n.abs = g.abs, n.sm = g.stability, n.tc = g.traction;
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
static const uint8_t kReverse = sE | sG, kNeutral = sE | sG | sC;  // r, n

static void Digit(CGContextRef c, CGRect r, CGFloat t, uint8_t lit, bool showUnlit) {
  const CGFloat l = CGRectGetMinX(r) + t / 2, x = CGRectGetMaxX(r) - t / 2;
  const CGFloat top = CGRectGetMinY(r) + t / 2, bottom = CGRectGetMaxY(r) - t / 2, mid = (top + bottom) / 2;
  const CGPoint ends[7][2] = {{{l, top}, {x, top}}, {{x, top}, {x, mid}}, {{x, mid}, {x, bottom}}, {{l, bottom}, {x, bottom}},
                              {{l, mid}, {l, bottom}}, {{l, top}, {l, mid}}, {{l, mid}, {x, mid}}};
  for (int pass = showUnlit ? 0 : 1; pass < 2; pass++) {
    CGContextSetFillColorWithColor(c, (pass ? TD_BORDER : PS_RGB(0x37393B)).CGColor);
    for (int i = 0; i < 7; i++)
      if (bool(lit >> i & 1) == bool(pass)) Segment(c, ends[i][0], ends[i][1], t);
  }
}

- (void)drawRect:(CGRect)rect {
  CGContextRef c = UIGraphicsGetCurrentContext();
  const CGFloat k = self.bounds.size.height / 87;
  CGContextScaleCTM(c, k, k);  // (design pixels, 317 x 87)
  [[TD_BACK colorWithAlphaComponent:self.backOpacity] setFill];
  [[UIBezierPath bezierPathWithRoundedRect:CGRectMake(0, 0, 317, 87) cornerRadius:22] fill];
  const SpeedoLook& s = _look;
  const UIColor* dim = PS_RGB(0x37393B);

  const uint8_t gear = s.gear == 0 ? kReverse : s.gear <= 1 ? kNeutral : kDigits[std::min(s.gear - 1, 9)];
  Digit(c, CGRectMake(28, 14, 16, 26), 3, gear, true);
  const int speed = std::max(s.speed, 0);
  const int digits[3] = {speed / 100, speed / 10 % 10, speed % 10};
  for (int i = 0; i < 3; i++) {
    const bool blank = (i == 0 && speed < 100) || (i == 1 && speed < 10);
    Digit(c, CGRectMake(56 + 25 * i, 7, 19, 33), 3.4, blank ? 0 : kDigits[digits[i]], true);
  }

  if (s.hasNitrous) {
    static UIImage* const icon = PSSvgImage(@"nitrous", 48);
    [[icon imageWithTintColor:TD_BORDER renderingMode:UIImageRenderingModeAlwaysOriginal] drawInRect:CGRectMake(133, 4, 20, 20)];
    const CGRect bar = CGRectMake(153, 11, 86, 6);
    [dim setFill];
    [[UIBezierPath bezierPathWithRoundedRect:bar cornerRadius:3] fill];
    if (s.nitrous > 0) {
      [(s.empty ? PS_RGB(0xD32C37) : s.refilling ? TD_BORDER : PS_ACCENT) setFill];
      CGRect f = bar;
      f.size.width = std::max<CGFloat>(6, bar.size.width * s.nitrous / 60);
      [[UIBezierPath bezierPathWithRoundedRect:f cornerRadius:3] fill];
    }
    // "x2": the x in the same strokes as the digit
    CGContextSetStrokeColorWithColor(c, TD_BORDER.CGColor);
    CGContextSetLineWidth(c, 1.4);
    const CGPoint x[] = {{246, 11.5}, {252, 18.5}, {252, 11.5}, {246, 18.5}};
    CGContextStrokeLineSegments(c, x, 4);
    Digit(c, CGRectMake(255, 9, 8, 11.5), 1.6, kDigits[s.shots], false);
  }

  if (s.hasTurbo) {
    [TD_BORDER setFill];
    for (int i = 0; i < 2; i++) {
      const CGFloat x = 138 + 8 * i, y = 36;
      UIRectFill(CGRectMake(x - 2.5, y - 0.6, 5, 1.2));
      UIRectFill(CGRectMake(x - 0.6, y - 2.5, 1.2, 5));
    }
    for (int i = 0; i < kBoostBars; i++) {
      [(i < s.boost ? TD_BORDER : dim) setFill];
      UIRectFill(CGRectMake(153 + i * 5.2, 30, 2.4, 11));
    }
  }

  for (int i = 0; i < kRpmBars; i++) {
    const bool lit = i < s.rpm, red = i >= s.red, perfect = i >= s.perfectFrom && i < s.perfectTo;
    [(perfect ? (lit ? PS_ACCENT : PS_RGB(0x7A6326)) : red ? (lit ? PS_RGB(0xD32C37) : PS_RGB(0x53272A)) : lit ? TD_BORDER : dim) setFill];
    UIRectFill(CGRectMake(25 + i * 5.36, 51, 2.8, 26));
  }

  UIFont* font = [UIFont systemFontOfSize:14 weight:UIFontWeightBold];
  auto text = [&](NSString* t, CGFloat y, bool on) {
    [t drawAtPoint:CGPointMake(274, y - font.lineHeight / 2)
        withAttributes:@{NSFontAttributeName : font, NSForegroundColorAttributeName : on ? PS_ACCENT : TD_BORDER}];
  };
  text(@"ABS", 28, s.abs);
  text(@"SM", 44.5, s.sm);
  text(@"TC", 61, s.tc);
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

constexpr CFTimeInterval kNitrousPress = 0.15;

}  // namespace

@implementation PSTouchDrive {
  PSSpeedo* _speedo;
  NSMapTable<UITouch*, NSNumber*>* _touches;  // which of _fingers each is
  std::array<Finger, 10> _fingers;
  CAShapeLayer *_pause, *_view, *_reset, *_lookBack, *_handbrake, *_brake, *_gas, *_shift;
  CAShapeLayer *_pad, *_knob, *_left, *_right;  // steering: the round pad (Analogue), the two plates (Buttons)
  CAShapeLayer *_padMarks, *_plateMarks;        // their "<" and ">"
  CAShapeLayer* _gasTop;                        // two more lines where the nitrous icon would be
  CALayer* _nitrousIcon;
  CALayer* _steering;  // all of the steering: faded as one
  CGFloat _k, _w;
  CGFloat _column;      // the middle of the left edge's buttons
  CGFloat _shiftRight;  // the camera at the right: the speedometer moves in
  UIInterfaceOrientation _laidOut;
  BOOL _analogue, _drag, _nitrous, _burnout, _noShot;
  float _steer, _target;  // now, and where the fingers want it
  CFTimeInterval _last, _nitrousUntil;
  uint32_t _held;
  BOOL _wasShown;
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
    _pause = Plate(me, false), _view = Plate(me, false), _reset = Plate(me, false);
    _lookBack = Plate(me, true), _handbrake = Plate(me, true), _brake = Plate(me, true), _gas = Plate(me, true);
    _shift = Plate(me, true);
    _steering = [CALayer layer];
    [me addSublayer:_steering];
    _left = Plate(_steering, true), _right = Plate(_steering, true), _pad = Plate(_steering, true);
    _plateMarks = Lines(_steering, PS_ACCENT), _padMarks = Lines(_steering, PS_ACCENT);
    _knob = Plate(_steering, false);
    _knob.fillColor = PS_ACCENT.CGColor;
    _gasTop = Lines(_gas, PS_ACCENT);
    _nitrousIcon = [CALayer layer];
    [_gas addSublayer:_nitrousIcon];
    _speedo = [PSSpeedo new];
    [self addSubview:_speedo];
    _dimmedOpacity = 1;
    [self fade];
  }
  return self;
}

// The Opacity setting: each control as a whole, but the speedometer's background only. Each has its own, so what is
// blended is no larger than they are.
- (void)fade {
  const float opacity = float(PSSettings.shared.touchOpacity) / 100;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  for (CALayer* l in @[ _steering, _shift, _lookBack, _handbrake, _brake, _gas ]) l.opacity = opacity;
  [CATransaction commit];
  for (CALayer* l in @[ _pause, _view, _reset ]) l.opacity = _dimmed ? std::min(opacity, _dimmedOpacity) : opacity;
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
    [self placePad];
    [self arrange];
    [CATransaction commit];
  }
  [self fade];
}

- (BOOL)shown {
  return !self.hidden;
}
- (CGFloat)left:(CGFloat)x {
  return x * _k;
}
- (CGFloat)right:(CGFloat)x {
  return _w - (kDesignW - x) * _k;
}
- (CGPoint)gearCenter {
  return CGPointMake(_column, 44 * _k);
}
- (CGFloat)gearSize {
  return 60 * _k;
}
- (CGFloat)lookBackTop {
  return 508 * _k;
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
  _w = size.width;
  _k = size.height / kDesignH;
  const CGFloat k = _k;
  // The camera cut-out is in the middle of one of the short sides. The left edge's buttons are clear of it either
  // way round: just inside the 16:9 picture, and never in the unsafe area. The speedometer makes room for it.
  _shiftRight = 0;
  const UIInterfaceOrientation o = self.window.windowScene.interfaceOrientation;
  const UIEdgeInsets safe = self.safeAreaInsets;
  _laidOut = o;
  _column = std::max({44 * k, (_w - size.height * 16 / 9) / 2 + 30 * k, safe.left + 4 + 30 * k});
  if (o == UIInterfaceOrientationLandscapeLeft && safe.right > 30)
    _shiftRight = std::max<CGFloat>(0, safe.right - (kDesignW - 1274) * k);

  auto round = [&](CAShapeLayer* l, CGPoint at, CGFloat r, UIImage* icon, UIColor* color) {
    l.sublayers = nil;
    l.lineWidth = 3 * k;
    l.position = at;
    l.path = [UIBezierPath bezierPathWithArcCenter:CGPointZero radius:r * k startAngle:0 endAngle:2 * M_PI clockwise:YES].CGPath;
    [self icon:icon in:l at:CGPointZero color:color];
  };
  const CGFloat column = _column;
  round(_pause, {column, 118 * k}, 30, PSSymbol(@"pause.fill", 24 * k, UIImageSymbolWeightBold), UIColor.whiteColor);
  round(_view, {column, 192 * k}, 30, PSSymbol(@"camera.fill", 21 * k, UIImageSymbolWeightRegular), UIColor.whiteColor);
  round(_reset, {column, 266 * k}, 30, PSSymbol(@"arrow.clockwise", 25 * k, UIImageSymbolWeightSemibold), UIColor.whiteColor);
  round(_lookBack, {_w / 2, 543 * k}, 34, PSSvgImage(@"rear-view", 48 * k), PS_ACCENT);
  round(_handbrake, {[self right:1033], 352 * k}, 34, PSSvgImage(@"handbrake", 48 * k), PS_ACCENT);

  auto plate = [&](CAShapeLayer* l, CGRect r, CGFloat radius) {
    l.sublayers = nil;
    l.lineWidth = 5 * k;
    l.position = CGPointMake(CGRectGetMidX(r), CGRectGetMidY(r));
    const CGRect about = CGRectMake(-r.size.width / 2, -r.size.height / 2, r.size.width, r.size.height);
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
  plate(_brake, CGRectMake([self right:959], 443 * k, 147 * k, 123 * k), 30);
  rows(Lines(_brake, PS_ACCENT), 58, -36, 5);
  plate(_gas, CGRectMake([self right:1137], 391 * k, 89 * k, 175 * k), 30);
  rows(Lines(_gas, PS_ACCENT), 29, -8.5, 5);
  rows(_gasTop, 29, -44.5, 2);
  [_gas addSublayer:_gasTop];
  [self drawNitrous];
  [_gas addSublayer:_nitrousIcon];

  plate(_shift, CGRectMake([self left:197], 174 * k, 91 * k, 176 * k), 26);
  {
    CAShapeLayer* marks = Lines(_shift, PS_ACCENT);
    marks.lineWidth = 3 * k;
    UIBezierPath* p = [UIBezierPath bezierPath];
    for (int up = -1; up <= 1; up += 2) {
      [p moveToPoint:CGPointMake(-15 * k, 46 * up * k)];
      [p addLineToPoint:CGPointMake(0, 60 * up * k)];
      [p addLineToPoint:CGPointMake(15 * k, 46 * up * k)];
    }
    marks.path = p.CGPath;
    CAShapeLayer* gate = Lines(_shift, TD_BORDER);  // (a gear stick's gate)
    gate.lineWidth = 3 * k;
    p = [UIBezierPath bezierPath];
    const CGFloat g[][4] = {{-11, -10, -11, 10}, {0, -10, 0, 10}, {11, -10, 11, -4}, {-11, 0, 7, 0}};
    for (auto& s : g) {
      [p moveToPoint:CGPointMake(s[0] * k, s[1] * k)];
      [p addLineToPoint:CGPointMake(s[2] * k, s[3] * k)];
    }
    [p moveToPoint:CGPointMake(11 * k, -4 * k)];
    [p addQuadCurveToPoint:CGPointMake(7 * k, 0) controlPoint:CGPointMake(11 * k, 0)];
    gate.path = p.CGPath;
  }

  const CGPoint middle = [self steering];
  round(_pad, middle, 62, nil, nil);
  _pad.lineWidth = 5 * k;
  [self placePad];
  _knob.path = [UIBezierPath bezierPathWithArcCenter:CGPointZero radius:26 * k startAngle:0 endAngle:2 * M_PI clockwise:YES].CGPath;
  for (int side = -1; side <= 1; side += 2) {
    CAShapeLayer* l = side < 0 ? _left : _right;
    l.lineWidth = 4 * k;
    l.position = middle;
    // From the arrow's point around to the knob, which it leaves room for.
    const CGFloat r = 47, half = 32, in = std::sqrt(r * r - half * half), a = std::asin(half / r);
    UIBezierPath* p = [UIBezierPath bezierPath];
    [p moveToPoint:CGPointMake(side * 139 * k, 0)];
    [p addLineToPoint:CGPointMake(side * 106 * k, -half * k)];
    [p addLineToPoint:CGPointMake(side * in * k, -half * k)];
    if (side > 0)
      [p addArcWithCenter:CGPointZero radius:r * k startAngle:-a endAngle:a clockwise:YES];
    else
      [p addArcWithCenter:CGPointZero radius:r * k startAngle:M_PI + a endAngle:M_PI - a clockwise:NO];
    [p addLineToPoint:CGPointMake(side * 106 * k, half * k)];
    [p closePath];
    l.path = p.CGPath;
  }
  auto marks = [&](CAShapeLayer* l, CGFloat x) {
    UIBezierPath* p = [UIBezierPath bezierPath];
    for (int side = -1; side <= 1; side += 2) {
      [p moveToPoint:CGPointMake(side * (x - 6) * k, -14 * k)];
      [p addLineToPoint:CGPointMake(side * (x + 6) * k, 0)];
      [p addLineToPoint:CGPointMake(side * (x - 6) * k, 14 * k)];
    }
    l.lineWidth = 3 * k;
    l.position = middle;
    l.path = p.CGPath;
  };
  marks(_plateMarks, 84);
  marks(_padMarks, 135);
  _speedo.frame = CGRectMake([self right:957] - _shiftRight, 208 * k, 317 * k, 87 * k);
  [self arrange];
  [CATransaction commit];
  // The minimap, at its own size: straight above the steering. Its top runs over the drivers' list in the races that
  // show one (the user's choice).
  rt::SetTouchMinimap(middle.x, 405 * k, 1, _w, size.height);
}

- (void)placePad {  // the analogue pad, where it is steered to: sideways only
  const CGPoint m = [self steering];
  _pad.position = _knob.position = CGPointMake(m.x + (_analogue ? _steer : 0) * kPadTravel * _k, m.y);
}

- (void)drawNitrous {  // the bottle: grey while there is no shot to use
  [self put:PSSvgImage(@"nitrous", 54 * _k) on:_nitrousIcon at:CGPointMake(0, -47 * _k) color:_noShot ? TD_BORDER : PS_ACCENT];
}

- (CGPoint)steering {
  return CGPointMake([self left:242], 478 * _k);
}

- (void)arrange {  // what depends on the race and the settings
  _pad.hidden = _padMarks.hidden = !_analogue;
  _left.hidden = _right.hidden = _plateMarks.hidden = _analogue;
  _shift.hidden = !_drag;
  // The burnout before a drag race only needs the accelerator.
  _steering.hidden = _pause.hidden = _view.hidden = _reset.hidden = _lookBack.hidden = _handbrake.hidden = _brake.hidden = _burnout;
  _nitrousIcon.hidden = !_nitrous;
  _gasTop.hidden = _nitrous;
}

- (void)safeAreaInsetsDidChange {
  [super safeAreaInsetsDidChange];
  [self setNeedsLayout];
}

#pragma mark Fingers

static bool In(CGPoint p, CGFloat x0, CGFloat y0, CGFloat x1, CGFloat y1) { return p.x >= x0 && p.x < x1 && p.y >= y0 && p.y < y1; }

// Which control is at a point: larger than what is drawn, as thumbs aren't looked at.
- (Finger)at:(CGPoint)p {
  const CGFloat k = _k;
  Finger f;
  f.at = p;
  auto button = [&](uint32_t c) {
    f.hold = Hold::Button;
    f.control = c;
    return f;
  };
  if (_burnout) {  // (the only one shown)
    if (In(p, [self right:1121], 370 * k, _w, kDesignH * k)) f.hold = Hold::Gas;
    return f;
  }
  const CGFloat column = _column;
  if (std::fabs(p.x - column) < 40 * k) {
    if (p.y >= 81 * k && p.y < 155 * k) return button(rt::kTouchPause);
    if (p.y >= 155 * k && p.y < 229 * k) return button(rt::kTouchView);
    if (p.y >= 229 * k && p.y < 306 * k) return button(rt::kTouchReset);
  }
  if (_drag && In(p, [self left:190], 160 * k, [self left:305], 366 * k))
    return button(p.y < 262 * k ? rt::kTouchShiftUp : rt::kTouchShiftDown);
  if (std::hypot(p.x - _w / 2, p.y - 543 * k) < 52 * k) return button(rt::kTouchLookBack);
  if (std::hypot(p.x - [self right:1033], p.y - 352 * k) < 54 * k) return button(rt::kTouchHandbrake);
  if (In(p, [self left:50], 385 * k, [self left:434], kDesignH * k)) {
    f.hold = Hold::Steer;
    return f;
  }
  if (In(p, [self right:930], 425 * k, _w, kDesignH * k) || In(p, [self right:1112], 370 * k, _w, kDesignH * k)) f.hold = p.x < [self right:1121] ? Hold::Brake : Hold::Gas;
  return f;
}

- (UIView*)hitTest:(CGPoint)point withEvent:(UIEvent*)event {
  if (self.hidden || !self.userInteractionEnabled) return nil;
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
  _nitrousUntil = 0;
  _steer = 0;
  [self apply];
}

// What the fingers hold now, to the game and onto the controls.
- (void)apply {
  const CFTimeInterval now = CACurrentMediaTime();
  uint32_t held = 0;
  float want = 0;  // steering
  for (Finger& f : _fingers) {
    if (f.hold == Hold::Button) held |= f.control;
    if (f.hold == Hold::Brake && f.at.x >= [self right:1121]) f.hold = Hold::Gas;
    if (f.hold == Hold::Brake) held |= rt::kTouchBrake;
    if (f.hold == Hold::Gas) {  // (until the finger is lifted, wherever it goes)
      held |= rt::kTouchGas;
      // Coming onto the icon is one press of nitrous, so staying there uses no more shots. Leaving it takes a bit more
      // than coming onto it, so a thumb at its edge doesn't press twice.
      const bool on = _nitrous && (f.onNitrous ? f.at.y < 467 * _k && f.at.x > [self right:1105]
                                               : f.at.y < 450 * _k && f.at.x > [self right:1121]);
      if (on && !f.onNitrous) _nitrousUntil = now + kNitrousPress;
      f.onNitrous = on;
    }
    if (f.hold == Hold::Steer) {
      const CGFloat x = f.at.x - [self steering].x;
      if (_analogue)
        want = float(std::clamp<CGFloat>(x / (kPadTravel * _k), -1, 1));  // (the pad stays under the finger)
      else
        want = x < 0 ? -1 : 1;
    }
  }
  if (now < _nitrousUntil) held |= rt::kTouchNitrous;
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
    lit(_shift, rt::kTouchShiftUp | rt::kTouchShiftDown);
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
  const BOOL shifts = g.drag && !g.burnout;  // (the burnout has no gears to change)
  const BOOL noShot = g.nitrous && (NoShotLeft(g) || Refilling(g));
  if (shifts != _drag || g.nitrous != _nitrous || g.burnout != _burnout || noShot != _noShot) {
    const BOOL burnout = g.burnout != _burnout, bottle = noShot != _noShot;
    _drag = shifts;
    _nitrous = g.nitrous;
    _burnout = g.burnout;
    _noShot = noShot;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (bottle) [self drawNitrous];
    [self arrange];
    [CATransaction commit];
    if (burnout) {
      if (_burnout)  // (what is no longer there is let go)
        for (Finger& f : _fingers)
          if (f.hold != Hold::Gas) f.hold = Hold::None;
      [self apply];
    }
  }
  _speedo.hidden = !g.speedo || g.burnout;
  if (!_speedo.hidden) [_speedo show:g];
  if (_steer != _target || _held & rt::kTouchNitrous)
    [self apply];  // (the wheel is still turning, or nitrous is pressed for a moment)
  else
    _last = CACurrentMediaTime();
}

@end
