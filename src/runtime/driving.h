#pragma once
// Pausing the game from outside it, for a sheet of the app over it (Remap Controls in the in-game
// menu). Whether the car is driven is Driving(), in gyro.h.
#include <cstdint>

#include "input.h"

namespace rt {

// While on, a car that is driven is taken to the game's pause menu: START is pressed. It isn't
// closed again when this goes off.
void HoldRacePaused(bool on);

// Puts that START into controller 0's state (xam.cpp). Game threads.
void PressPause(uint32_t user, PadState* pad);

// The session ended.
void DrivingReset();

}  // namespace rt
