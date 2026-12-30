#pragma once
// Whether the game is played by touch, and the buttons of the app's own menu pad (src/app/TouchDrive.mm).
//
// Undercover's screens don't take a tap themselves yet, as ProStreet's do in its port (its touch_ui.cpp gives them to
// the menu engine's mouse): the pause menu and the map are of another kind. So a small pad with the controller's
// buttons is there in the menus. The keyboard and Skip Start Screen aren't ported (unported.cpp).
#include <cstdint>
#include <string>

#include "input.h"

namespace rt {

// The menu pad's buttons that are held (kPad bits, input.h, and these two) and its stick (-1 .. 1, up is positive). Any thread. A button
// let go at once is still held long enough for the game to see it.
enum : uint32_t { kMenuLeftTrigger = 1u << 16, kMenuRightTrigger = 1u << 17 };
void SetTouchMenu(uint32_t buttons, float x, float y);

// What the game reads from controller `user`: `pad` with the menu pad's buttons.
// Without any controller connected, the first tap connects one of its
// own, until a real one is there (xam.cpp).
PadState TouchPad(uint32_t user, const PadState& pad);
// Whether the game is played by touch: with that one, or with a controller connected but the screen tapped since its
// last button press.
bool PlayedByTouch();
void NoteTap();  // the screen was tapped
void NoteController(uint32_t user, const PadState& pad);  // a controller as it is, at each reading

// The game's on-screen keyboard (Keyboard.fng: an alias, Code Entry, names). The app puts a text
// field of its own over it; what is typed there goes into the game's box, and Done or Cancel press
// the game's own START or B, so the game checks it and goes on as with its keys.
struct GameKeyboard {
  uint32_t opened = 0;  // counts the times it opened (0: never)
  uint32_t asked = 0;   // counts taps on it that pressed no button prompt
  bool open = false;
  std::string text;     // what was in its box when it opened (the game fills some in)
  uint32_t longest = 0;
  bool capitals = false;   // letters are made capitals
  uint64_t takes[2] = {};  // the ASCII characters it takes (a bit each)
  bool Takes(char c) const { return uint8_t(c) < 128 && (takes[uint8_t(c) >> 6] >> (uint8_t(c) & 63) & 1); }
};
GameKeyboard KeyboardState();  // any thread
// Puts `text` in its box (as far as it takes it) and presses Done.
void KeyboardDone(const std::string& text);
// Presses Back (B).
void KeyboardCancel();

// Skip Start Screen: its START is pressed by itself, once a session. Before boot.
void SetSkipStartScreen(bool on);

// The session ended.
void TouchReset();

}  // namespace rt
