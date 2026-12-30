#pragma once
// Gyro steering (0.1.0, Controls tab, "Gyro Settings"): the phone turned like a steering wheel
// steers the car. The app reads the phone's motion (Game.mm) and gives the steering here; it is
// added to controller 0's left stick (xam.cpp) only while the car is driven: the HUD is up
// and no screen takes input (driving.cpp, rt::Driving). Menus, the pause menu and loading
// screens get the stick as it is.
// The game's own left stick deadzone is worked out of it (gyro.cpp): the gyro only has the one from
// its settings, and the stick keeps the game's.
// The driving camera can follow the phone too (0.1.3-20): rolled with it, and in the hood and bumper
// cameras turned a little into the corner.
#include "input.h"

namespace rt {

// `steer`: -1 (full left) .. 1 (full right), after the gyro's own deadzone. `roll`: degrees the phone
// is turned right from level, for the camera. Any thread. `on` false: nothing is added.
void SetGyroSteering(bool on, float steer, float roll = 0);

// What the driving camera does while the gyro steers: `roll` it with the phone, `look` into the corner
// (hood and bumper cameras only). Any thread, also while the game runs.
void SetGyroCamera(bool roll, bool look);

// Adds the gyro's steering to `pad` while driving (controller 0, connected). Game threads.
void GyroSteer(uint32_t user, PadState* pad);

// Whether the car is driven: the HUD is up, no scene plays and no screen takes input. Game's FEng update
// (driving.cpp); read from any thread.
bool Driving();

}  // namespace rt
