#import "Gyro.h"

#import <CoreMotion/CoreMotion.h>

#include <algorithm>
#include <atomic>
#include <cmath>

#import "Shared.h"

namespace {
// An angle in degrees as -180 .. 180.
double Wrap(double a) {
  a = std::fmod(a + 180.0, 360.0);
  if (a < 0) a += 360.0;
  return a - 180.0;
}

CMMotionManager* Manager() {
  static CMMotionManager* m;
  static dispatch_once_t once;
  dispatch_once(&once, ^{ m = [CMMotionManager new]; });
  return m;
}

// Where level is: 0 follows the phone, 1 the screen's landscape left (gravity along the phone's +x),
// 2 its landscape right (along -x).
std::atomic<int> g_level{0};
int LevelOf(UIInterfaceOrientation o) {
  return o == UIInterfaceOrientationLandscapeLeft ? 1 : o == UIInterfaceOrientationLandscapeRight ? 2 : 0;
}
}  // namespace

@implementation PSGyro

+ (BOOL)available { return Manager().deviceMotionAvailable; }

+ (void)setLandscape:(UIInterfaceOrientation)landscape { g_level = LevelOf(landscape); }

// The phone's axes (CoreMotion): x to the right and y to the top of it held upright, z out of the
// screen. Turned clockwise as you look at it, gravity turns the other way in those axes, so its
// angle in the screen's plane grows: that is the roll. Lying flat, gravity is nearly all z and that
// angle means nothing.
+ (void)startOn:(NSOperationQueue*)queue landscape:(UIInterfaceOrientation)landscape reading:(void (^)(PSGyroReading))reading {
  CMMotionManager* m = Manager();
  if (!m.deviceMotionAvailable) return;
  [m stopDeviceMotionUpdates];
  g_level = LevelOf(landscape);
  m.deviceMotionUpdateInterval = 1.0 / 100;
  __block double level = 0, roll = 0;
  __block bool found = false;  // (a level, when it follows the phone)
  [m startDeviceMotionUpdatesToQueue:queue
                         withHandler:^(CMDeviceMotion* motion, NSError* error) {
                           if (!motion) return;
                           const CMAcceleration g = motion.gravity;
                           const double upright = std::min(1.0, std::hypot(g.x, g.y));
                           const double a = std::atan2(g.y, g.x) * 180.0 / M_PI;
                           switch (g_level.load()) {
                             case 1: level = 0, found = true; break;
                             case 2: level = 180, found = true; break;
                             default:
                               if (upright > 0.5 && (!found || std::fabs(Wrap(a - level)) > 135))
                                 level = g.x >= 0 ? 0 : 180, found = true;
                           }
                           if (found && upright >= 0.25) roll = Wrap(a - level);
                           const CMRotationRate r = motion.rotationRate;
                           reading({roll, upright, std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z)});
                         }];
}

+ (void)stop { [Manager() stopDeviceMotionUpdates]; }

+ (double)steering:(double)roll maxRotation:(double)maxRotation deadzone:(double)deadzone {
  const double full = std::max(1.0, maxRotation), dz = std::clamp(deadzone, 0.0, full / 2);  // (full lock each way)
  const double past = std::fabs(roll) - dz;
  if (past <= 0) return 0;
  return std::copysign(std::min(1.0, past / (full - dz)), roll);
}

+ (double)cameraRoll:(PSGyroReading)r {
  const double s = std::clamp((r.upright - 0.25) / 0.25, 0.0, 1.0);  // (0.25, 15 degrees from flat: its last value stays)
  return r.roll * s * s * (3 - 2 * s);
}

@end

#pragma mark - Roll overlay

@implementation PSGyroRollBar {
  UIView* _track;
  UIView* _fill;
  UIView* _center;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.userInteractionEnabled = NO;  // (taps go to the game)
    self.isAccessibilityElement = NO;
    _track = [UIView new];
    _track.backgroundColor = [UIColor colorWithWhite:0 alpha:0.45];
    _track.layer.cornerRadius = 3;
    _track.layer.borderWidth = 1;
    _track.layer.borderColor = [UIColor colorWithWhite:1 alpha:0.35].CGColor;
    _track.clipsToBounds = YES;
    [self addSubview:_track];
    _fill = [UIView new];
    _fill.backgroundColor = PS_PRIMARY;
    [_track addSubview:_fill];
    _center = [UIView new];
    _center.backgroundColor = UIColor.systemRedColor;
    _center.layer.cornerRadius = 1;
    [self addSubview:_center];
  }
  return self;
}

- (CGSize)intrinsicContentSize { return CGSizeMake(UIViewNoIntrinsicMetric, 14); }

- (void)setValue:(double)value {
  value = std::clamp(std::isfinite(value) ? value : 0.0, -1.0, 1.0);
  if (value == _value) return;
  _value = value;
  [self setNeedsLayout];
}

- (void)layoutSubviews {
  [super layoutSubviews];
  const CGRect b = self.bounds;
  const CGFloat h = 6, w = b.size.width, mid = w / 2;
  _track.frame = CGRectMake(0, (b.size.height - h) / 2, w, h);
  const CGFloat reach = CGFloat(_value) * mid;
  _fill.frame = CGRectMake(reach < 0 ? mid + reach : mid, 0, std::fabs(reach), h);
  _center.frame = CGRectMake(mid - 1, 0, 2, b.size.height);  // (through the line, above and below it)
}

@end
