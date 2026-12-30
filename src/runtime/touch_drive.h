#pragma once
// Touch driving controls: what the fingers do on the app's own controls over the game
// (src/app/TouchDrive.mm) becomes the controls of the game's controller Configuration 1, and the
// app gets what its speedometer shows. As in the ProStreet port, for Undercover's HUD.
//
// They are there while the game is played without a controller or the screen was tapped since its last
// button (rt::PlayedByTouch, touch_ui.h). Then the game's own speedometer, nitrous and speedbreaker
// gauges are left out, its minimap is where the app says, and what the game shows at the bottom middle
// (an event's marker, the busted and cooldown bars) is a little higher, clear of Look Back.
#include <cstdint>

#include "input.h"

namespace rt {

enum TouchControl : uint32_t {
  kTouchGas = 1, kTouchBrake = 2, kTouchHandbrake = 4, kTouchNitrous = 8, kTouchLookBack = 16,
  kTouchSpeedbreaker = 32, kTouchRaceNow = 64, kTouchView = 128, kTouchReset = 256, kTouchPause = 512, kTouchMap = 1024,
};

// What is held now (TouchControl bits) and the steering (-1 left .. 1 right). Any thread. A
// control let go at once is still held long enough for the game to see it.
void SetTouchDrive(uint32_t held, float steer);

// Adds the touch controls to controller 0 while the car is driven. Game threads (xam.cpp).
void TouchDrive(uint32_t user, PadState* pad);

// Where the middle of the minimap goes while touch controls are used, in pixels or points of a screen w x h. Any thread.
void SetTouchMinimap(double x, double y, double w, double h);
// How far it is moved now, in the game's pixels (1280x720). Game's main thread.
void TouchMinimapMoved(float* dx, float* dy);

// The gauges of the player's car, as the game's own HUD has them.
struct DriveGauges {
  bool controls = false;  // the car is driven by touch and its HUD is up
  bool speedo = false;    // the game would show its speedometer
  bool kmh = true;
  float speed = 0;        // in km/h or mph
  int gear = 1;           // 0 R, 1 N, 2 first ...
  float nitrous = 0;      // how much is left, 0 .. 1 (0: also without a kit)
  bool nitrousReady = false;  // the game lights its gauge: there is some, and it may be used now
  float speedbreaker = 0;     // 0 .. 1
  bool raceNow = false;   // the game takes Race Now here: an event is near
};
DriveGauges TouchGauges();  // any thread

void TouchDriveReset();  // the session ended

}  // namespace rt
