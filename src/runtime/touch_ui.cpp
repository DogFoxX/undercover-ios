// Playing by touch (touch_ui.h): whether it is, and the buttons of the app's own menu pad.
#include "touch_ui.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace rt {
namespace {

using Clock = std::chrono::steady_clock;

std::atomic<bool> g_ownPad{false};  // no controller connected: touch has one of its own
std::atomic<bool> g_tapped{false};  // the screen was tapped since the controller's last button
std::atomic<uint32_t> g_held{0}, g_latched{0}, g_reads{0};
std::atomic<int64_t> g_pressedAt{0};
std::atomic<int32_t> g_stick{0};  // x and y, 16 bits each

#ifndef __APPLE__
// Desktop tests: PS_TOUCH_MENU="<seconds>:<buttons>:<x>:<y>,...": SetTouchMenu from then on, counted from the first reading.
void Scripted() {
  static const char* next = getenv("PS_TOUCH_MENU");
  static const Clock::time_point t0 = Clock::now();
  double t;
  uint32_t buttons;
  float x, y;
  if (!next || sscanf(next, "%lf:%u:%f:%f", &t, &buttons, &x, &y) != 4 || std::chrono::duration<double>(Clock::now() - t0).count() < t) return;
  next = strchr(next, ',');
  if (next) next++;
  NoteTap();
  SetTouchMenu(buttons, x, y);
}
#endif

}  // namespace

void NoteTap() { g_ownPad = g_tapped = true; }  // (the first only counts while no controller is connected)

void SetTouchMenu(uint32_t buttons, float x, float y) {
  auto axis = [](float v) { return uint32_t(uint16_t(int16_t(std::clamp(v, -1.f, 1.f) * 32767.f))); };
  g_stick = int32_t(axis(x) << 16 | axis(y));
  const uint32_t before = g_held.exchange(buttons);
  if (const uint32_t pressed = buttons & ~before) {
    g_reads = 0;
    g_pressedAt = Clock::now().time_since_epoch().count();
    g_latched |= pressed;
  }
}

PadState TouchPad(uint32_t user, const PadState& pad) {
  if (user != 0) return pad;
#ifndef __APPLE__
  Scripted();
#endif
  PadState s = pad;
  if (s.connected) g_ownPad = false;
  else if (g_ownPad.load()) s.connected = true;
  else return s;
  const uint32_t now = g_held.load() | g_latched.load();
  s.buttons |= uint16_t(now);
  if (now & kMenuLeftTrigger) s.leftTrigger = 255;
  if (now & kMenuRightTrigger) s.rightTrigger = 255;
  if (g_latched.load()) {  // held long enough for a few of the game's readings
    const auto held = Clock::duration(Clock::now().time_since_epoch().count() - g_pressedAt.load());
    if (++g_reads >= 4 && held > std::chrono::milliseconds(100)) g_latched = 0;
  }
  if (const uint32_t stick = uint32_t(g_stick.load())) s.lx = int16_t(stick >> 16), s.ly = int16_t(stick);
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
  g_held = g_latched = 0;
  g_stick = 0;
}

}  // namespace rt
