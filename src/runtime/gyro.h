#pragma once
// Gyro steering (0.1.0, Controls tab, "Gyro Settings"): the phone turned like a steering wheel
// steers the car. The app reads the phone's motion (Game.mm) and gives the steering here; it is
// added to controller 0's left stick (xam.cpp) only while the car is driven: the HUD is up
// and no screen takes input (driving.cpp, rt::Driving). Menus, the pause menu and loading
// screens get the stick as it is.
#include "input.h"

namespace rt {

// -1 (full left) .. 1 (full right). Any thread. `on` false: nothing is added.
void SetGyroSteering(bool on, float steer);

// Adds the gyro's steering to `pad` while driving (controller 0, connected). Game threads.
void GyroSteer(uint32_t user, PadState* pad);

// Whether the car is driven: the HUD is up, no scene plays and no screen takes input. Game's FEng update
// (driving.cpp); read from any thread.
bool Driving();

}  // namespace rt
