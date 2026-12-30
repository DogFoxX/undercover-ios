#pragma once
#import <UIKit/UIKit.h>

// Gyro steering (docs/DESIGN.md, Controls, "Gyro Settings"): the phone turned like a steering
// wheel, as you look at its screen. The game's side is src/runtime/gyro.h.

// One reading of the phone.
struct PSGyroReading {
  double roll;     // degrees it is turned right (clockwise) from level in landscape, -180..180
  double upright;  // 0 (lying flat) .. 1 (screen standing up): when flat, roll keeps its last value
  double turning;  // how fast it turns, radians a second
};

@interface PSGyro : NSObject
@property(class, nonatomic, readonly) BOOL available;  // the phone has a gyroscope
// Reads the phone 100 times a second, `reading` on `queue`. Level is that of `landscape`
// (UIInterfaceOrientationLandscapeLeft or Right: the screen's); with any other, of the landscape
// the phone is held in, followed when it is turned over to the other one.
+ (void)startOn:(NSOperationQueue*)queue landscape:(UIInterfaceOrientation)landscape reading:(void (^)(PSGyroReading r))reading;
+ (void)setLandscape:(UIInterfaceOrientation)landscape;  // the screen turned (any thread)
+ (void)stop;
// What the game gets, -1 (full left) .. 1 (full right): `roll` from level, full lock at
// `maxRotation` degrees each way. Within `deadzone` degrees of level each way it is 0, and from there it
// grows evenly to full lock.
+ (double)steering:(double)roll maxRotation:(double)maxRotation deadzone:(double)deadzone;
// How far the game's camera rolls with the phone, in degrees: as far as the phone (the horizon stays level), less and
// less as it is laid flat, where the roll can't be read. No deadzone: it would show as a jerk around level.
+ (double)cameraRoll:(PSGyroReading)r;
@end

// The roll over the game in a race: a line, filled from the middle as far as the steering goes
// (`value`, -1 .. 1, after the deadzone and Max. Rotation), with a red line through its middle.
// No numbers. Takes no taps.
@interface PSGyroRollBar : UIView
@property(nonatomic) double value;
@end
