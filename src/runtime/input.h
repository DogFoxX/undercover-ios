#pragma once
// Controller state the platform layer feeds to the XInput imports (xam.cpp).
#include <cstdint>

namespace rt {

// XINPUT_GAMEPAD button bits.
enum : uint16_t {
  kPadUp = 0x0001, kPadDown = 0x0002, kPadLeft = 0x0004, kPadRight = 0x0008,
  kPadStart = 0x0010, kPadBack = 0x0020, kPadLThumb = 0x0040, kPadRThumb = 0x0080,
  kPadLShoulder = 0x0100, kPadRShoulder = 0x0200, kPadGuide = 0x0400,
  kPadA = 0x1000, kPadB = 0x2000, kPadX = 0x4000, kPadY = 0x8000,
};

struct PadState {
  bool connected = false;
  uint16_t buttons = 0;
  uint8_t leftTrigger = 0, rightTrigger = 0;
  int16_t lx = 0, ly = 0, rx = 0, ry = 0;  // up is positive, like XInput
};

// Returns the current state of controller `user` (0-3). Called from game
// threads; must be cheap and thread-safe.
using PadProvider = PadState (*)(uint32_t user);
void InputSetProvider(PadProvider provider);

// Rumble requests from the game (0-65535 per motor); optional.
using RumbleSink = void (*)(uint32_t user, uint16_t left, uint16_t right);
void InputSetRumbleSink(RumbleSink sink);

}  // namespace rt
