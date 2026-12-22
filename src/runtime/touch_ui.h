#pragma once
// Touch on the game's own screens: menus, dialogs, button prompts, the career
// map, option values. Not the car's controls: in a race nothing is done.
//
// The menu engine (FEng) still has the PC version's mouse, switched off on the
// console. A tap is given to it as a click; the few things the console's code
// ignores (rows, map hubs, option values) are put right in the game's handlers
// (touch_ui.cpp). A tap on a button prompt ("A Select") presses that button.
#include <cstdint>
#include <string>

#include "input.h"

namespace rt {

// A finger was tapped (lifted without moving) at x, y of a screen w x h, the
// game's picture centred in it as large as fits. Any thread; what it does
// happens on the game's thread at its next frame.
void TouchTap(double x, double y, double w, double h);

// What the game reads from controller `user`: `pad` with the button a tap
// presses. Without any controller connected, the first tap connects one of its
// own, until a real one is there (xam.cpp).
PadState TouchPad(uint32_t user, const PadState& pad);
// Whether the game is played by touch: with that one, or with a controller connected but the screen tapped since its
// last button press.
bool PlayedByTouch();
void NoteTap();  // the screen was tapped (TouchTap does it too)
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
