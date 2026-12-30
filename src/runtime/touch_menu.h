#pragma once
// Fingers on the game's own menus, its map and its other screens, while it is played by touch: what is on the screen
// there is what is touched, as in an app (docs/DESIGN.md, "Touch in the menus").
//
// What a finger moves (the camera, a vinyl, a colour) goes exactly as far as the finger, and stays when that does.
//
//   Lists: a finger scrolls them, a tap highlights an entry, a tap on the highlighted one opens it.
//   The map: one finger moves it, two zoom, a tap goes to an event's icon, a tap on that one opens it.
//   Button prompts ("Back", LB and RB beside a page): a tap presses that button. With only one prompt there, and on
//   the race results, a tap anywhere does; on the Start screen it is START.
#include <cstdint>

#include "input.h"

namespace rt {

// A finger, from the app (any thread). Places in the game's picture, 0 .. 1 from its left and top edge.
enum class FingerIs { Down, Moved, Up, Gone };  // Gone: taken away by the system, not lifted
void MenuFinger(uint32_t id, FingerIs phase, double x, double y);
void MenuFingersGone();  // all of them

// Once a frame, on the game's main thread (driving.cpp).
void TouchMenuFrame();
// What the fingers hold down on controller 1 now (touch_ui.cpp).
void TouchMenuPad(PadState* pad);
void TouchMenuReset();

// Photo Mode by touch: its prompts are hidden, and the app shows two buttons of its own for them. Any thread.
bool PhotoModeByTouch();
void PhotoSnapshot();  // presses A
void PhotoExit();      // presses B

}  // namespace rt
