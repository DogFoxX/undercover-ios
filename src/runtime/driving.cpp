// Whether the car is driven (gyro.h), which remapped controls and gyro steering go by, and pausing
// the game from outside it (driving.h).
//
// The game's menus are of two kinds: FEng's packages, as in ProStreet, and screens of its own (the
// pause menu, the map). While the car is driven the package of the HUD is loaded; the pause menu
// and the map unload it, and a package that takes input (a dialog) comes on top of it. In a
// scene (a race's introduction) it is loaded too, but the game gives the car no controls then
// and A skips the scene, so that isn't driving either.
#include "driving.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>

#include "gyro.h"
#include "rt.h"
#include "startup.h"
#include "touch_menu.h"

namespace rt {
namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kScene = 0x8377A760;  // the scene that is playing (INIS), 0 without one

std::atomic<bool> g_driving{false}, g_holdPaused{false};
std::atomic<int64_t> g_startUntil{0};  // START is pressed until then (steady clock, ns)

std::string PackageName(uint32_t pkg) {
  const uint32_t name = Ld32(pkg + 0xC);
  if (name < 0x1000) return {};
  const char* s = reinterpret_cast<const char*>(Host(name));
  return std::string(s, strnlen(s, 63));
}
bool Byte(uint32_t a) { return *static_cast<const uint8_t*>(Host(a)) != 0; }

int64_t Ns(Clock::time_point t) { return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count(); }

// START, again each second while the car is still driven (the game takes none in some moments).
void PauseIfHeld() {
  static Clock::time_point pressed;
  const Clock::time_point now = Clock::now();
  if (!g_holdPaused.load(std::memory_order_relaxed) || !g_driving.load(std::memory_order_relaxed)) return;
  if (now - pressed < std::chrono::seconds(1)) return;
  PS_LOG("input", "START, to pause the game");
  pressed = now;
  g_startUntil = Ns(now + std::chrono::milliseconds(150));
}

#ifndef __APPLE__
// Desktop: PS_DRIVING_LOG=1 writes the loaded packages (+: takes input) and Driving() at each
// change, and the game's driving actions as they are pressed. PS_HOLD_PAUSED="<from>:<to>"
// (seconds from the first update) does what Remap Controls does from the in-game menu.
bool Logging() {
  static const bool on = getenv("PS_DRIVING_LOG") != nullptr;
  return on;
}
void Desktop(uint32_t engine) {
  static const Clock::time_point t0 = Clock::now();
  const double at = std::chrono::duration<double>(Clock::now() - t0).count();
  if (static const char* hold = getenv("PS_HOLD_PAUSED"); hold && strchr(hold, ':'))
    g_holdPaused = at >= atof(hold) && at < atof(strchr(hold, ':') + 1);
  if (!Logging()) return;
  static std::string last;
  std::string now;
  for (uint32_t p = Ld32(engine + 0xE0); p; p = Ld32(p + 4))
    now += " " + PackageName(p) + (Byte(p + 0x28) && Ld32(p + 0x20) ? "+" : "");
  if (const uint32_t nis = Ld32(kScene)) {
    char b[80];
    snprintf(b, sizeof b, " | scene vt %08X", Ld32(nis));
    now += b;
  }
  now += g_driving ? " | driving" : " | not driving";
  if (now != last) PS_LOG("driving", "screens:%s", now.c_str());
  last = now;
}
#endif

}  // namespace

bool Driving() { return g_driving.load(std::memory_order_relaxed); }

void HoldRacePaused(bool on) { g_holdPaused = on; }

void PressPause(uint32_t user, PadState* pad) {
  if (user == 0 && Ns(Clock::now()) < g_startUntil.load(std::memory_order_relaxed)) pad->connected = true, pad->buttons |= kPadStart;
}

void DrivingReset() {
  g_driving = g_holdPaused = false;
  g_startUntil = 0;
}

}  // namespace rt

using namespace rt;

// FEng's update, once a frame, on the game's main thread: (engine, time). Its packages are a list
// from +0xE0, the next at +4; +0xC the name, +0x28 and +0x20 set: it takes input from a controller.
PPC_FUNC_IMPL(__imp__sub_824C72C0);
PPC_FUNC(sub_824C72C0) {
  const uint32_t engine = ctx.r3.u32;
  __imp__sub_824C72C0(ctx, base);
  bool hud = false, menu = false;
  for (uint32_t p = Ld32(engine + 0xE0); p; p = Ld32(p + 4)) {
    const bool isHud = PackageName(p).rfind("HUD_", 0) == 0;
    hud |= isHud;
    menu |= !isHud && Byte(p + 0x28) && (Ld32(p + 0x20) || PackageName(p) == "FEAnyMovie.fng");
  }
  g_driving = hud && !menu && Ld32(kScene) == 0;
  if (menu) NoteScreenWaits();
  PauseIfHeld();
  TouchMenuFrame();
#ifndef __APPLE__
  Desktop(engine);
#endif
}

#ifndef __APPLE__
// Each action the controls give: (queue, {id, port, value}). Only logged (PS_DRIVING_LOG).
PPC_FUNC_IMPL(__imp__sub_82619810);
PPC_FUNC(sub_82619810) {
  if (Logging()) {
    const uint32_t id = Ld32(ctx.r4.u32), bits = Ld32(ctx.r4.u32 + 8);
    float value;
    memcpy(&value, &bits, sizeof value);
    const uint32_t name = id < 200 ? Ld32(0x831ADD8C + 8 * id) : 0;
    const std::string n = name >= 0x82000000 && name < 0x83800000 ? reinterpret_cast<const char*>(Host(name)) : "?";
    if (value > 0.9f && (n.rfind("GAMEACTION", 0) == 0 || n.rfind("CAMERAACTION", 0) == 0 || n.rfind("HUDACTION", 0) == 0))
      PS_LOG("driving", "action %s", n.c_str());
  }
  __imp__sub_82619810(ctx, base);
}
#endif
