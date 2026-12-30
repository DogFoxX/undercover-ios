// Playing by touch (touch_ui.h): whether it is.
#include "touch_ui.h"

#include <atomic>
#include <cstdlib>

#include "touch_menu.h"

namespace rt {
namespace {

std::atomic<bool> g_ownPad{false};  // no controller connected: touch has one of its own
std::atomic<bool> g_tapped{false};  // the screen was tapped since the controller's last button

}  // namespace

void NoteTap() { g_ownPad = g_tapped = true; }  // (the first only counts while no controller is connected)

PadState TouchPad(uint32_t user, const PadState& pad) {
  if (user != 0) return pad;
  PadState s = pad;
  if (s.connected) g_ownPad = false;
  else if (g_ownPad.load()) s.connected = true;
  else return s;
  TouchMenuPad(&s);
  return s;
}

bool PlayedByTouch() {
#ifndef __APPLE__
  // Desktop tests: PS_TOUCH_PLAY: as if by touch, with the host's scripted controller there.
  static const bool always = getenv("PS_TOUCH_PLAY") != nullptr;
  if (always) return true;
#endif
  return g_ownPad.load(std::memory_order_relaxed) || g_tapped.load(std::memory_order_relaxed);
}

void NoteController(uint32_t user, const PadState& pad) {
  if (user != 0) return;
  // (only what is newly pressed counts, not what is held through a tap; triggers from XInput's own 30 on)
  static std::atomic<uint32_t> before{0};
  static std::atomic<bool> there{false};
  const uint32_t held = !pad.connected ? 0
                                       : pad.buttons | (pad.leftTrigger > 30 ? 1u << 16 : 0) | (pad.rightTrigger > 30 ? 1u << 17 : 0);
  const uint32_t was = before.exchange(held);
  const bool connects = pad.connected && !there.exchange(pad.connected);
  if (!pad.connected) there = false;
  if (connects || held & ~was) g_tapped = false;
}

void TouchReset() {
  g_ownPad = g_tapped = false;
  TouchMenuReset();
}

}  // namespace rt
