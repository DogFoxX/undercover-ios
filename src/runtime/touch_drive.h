#pragma once
// Touch driving controls (0.1.3): what the fingers do on the app's own controls over a race
// (src/app/TouchDrive.mm) becomes the controls of the game's controller Configuration 1, and the
// app gets what its speedometer shows.
//
// They are there while the game is played without a controller or the screen was tapped since its last button (rt::PlayedByTouch, touch_ui.h).
// Then the game's own tachometer, nitrous and boost gauges are left out, and its minimap is moved
// to where the app says.
#include <cstdint>

#include "input.h"

namespace rt {

enum TouchControl : uint32_t {
  kTouchGas = 1, kTouchBrake = 2, kTouchHandbrake = 4, kTouchNitrous = 8, kTouchLookBack = 16,
  kTouchShiftUp = 32, kTouchShiftDown = 64, kTouchView = 128, kTouchReset = 256, kTouchPause = 512,
};

// What is held now (TouchControl bits) and the steering (-1 left .. 1 right). Any thread. A
// control let go at once is still held long enough for the game to see it.
void SetTouchDrive(uint32_t held, float steer);

// Adds the touch controls to controller 0 while a race is driven. Game threads (xam.cpp).
void TouchDrive(uint32_t user, PadState* pad);

// Drag Launch Control (on at first): before the start of a drag race, in neutral, the accelerator held by touch keeps
// the rpm in the range for a perfect launch instead of at the limiter. Once a gear is in it is full. Any thread.
void SetLaunchControl(bool on);

// Where the minimap goes while touch controls are used, in pixels or points of a screen w x h: the
// middle of its bottom edge, and how large it is of the game's own (1). Any thread.
void SetTouchMinimap(double x, double bottom, double scale, double w, double h);

// The gauges of the player's car, as the game's own HUD has them.
struct DriveGauges {
  bool controls = false;  // a race is driven by touch and its HUD is up
  bool speedo = false;    // the game would show its tachometer
  bool drag = false;      // a drag race
  bool burnout = false;   // its burnout, to warm the tyres
  bool kmh = true;
  float speed = 0;        // in km/h or mph
  int gear = 1;           // 0 R, 1 N, 2 first ...
  float rpm = 0, maxRpm = 8000, redline = 7000;  // maxRpm: the end of the scale
  float perfectLow = 0, perfectHigh = 0;         // a perfect shift's rpm (drag; 0 and 0: none in this gear)
  bool nitrous = false;   // installed
  int shots = 0;
  float nitrousLeft = 0;  // 0 .. 1: of the shot in use, or how far the next one is
  bool nitrousUsed = false, nitrousEmpty = false;
  bool turbo = false;     // installed
  float boost = 0;        // 0 .. 1
  bool abs = false, stability = false, traction = false;  // working now
};
DriveGauges TouchGauges();  // any thread
bool RaceGaugesUp();  // whether or not it is played by touch (false: no race, or its introduction). Any thread

void TouchDriveReset();  // the session ended

}  // namespace rt
