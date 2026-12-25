// Remapped driving controls (remap.h).
#include "remap.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

#include "car_lights.h"
#include "gyro.h"  // rt::Driving
#include "../core/log.h"

namespace rt {
namespace {

using C = DriveControl;

std::atomic<uint8_t> g_binds[kDriveActionCount];
std::atomic<bool> g_identity{true};  // every action on its Configuration 1 control: nothing to do

uint16_t ButtonBit(C c) {
  switch (c) {
    case C::kA: return kPadA;
    case C::kB: return kPadB;
    case C::kX: return kPadX;
    case C::kY: return kPadY;
    case C::kLB: return kPadLShoulder;
    case C::kRB: return kPadRShoulder;
    case C::kView: return kPadBack;
    case C::kL3: return kPadLThumb;
    case C::kR3: return kPadRThumb;
    case C::kDpadUp: return kPadUp;
    case C::kDpadDown: return kPadDown;
    case C::kDpadLeft: return kPadLeft;
    case C::kDpadRight: return kPadRight;
    default: return 0;
  }
}
bool IsTrigger(C c) { return c == C::kLT || c == C::kRT; }
bool IsStick(C c) { return c >= C::kRsUp && c <= C::kRsRight; }

// How far `c` is pressed, 0..1.
float Level(const PadState& p, C c) {
  if (uint16_t bit = ButtonBit(c)) return (p.buttons & bit) ? 1.f : 0.f;
  switch (c) {
    case C::kLT: return p.leftTrigger / 255.f;
    case C::kRT: return p.rightTrigger / 255.f;
    case C::kRsUp: return std::min(1.f, std::max(0, int(p.ry)) / 32767.f);
    case C::kRsDown: return std::min(1.f, std::max(0, -int(p.ry)) / 32767.f);
    case C::kRsLeft: return std::min(1.f, std::max(0, -int(p.rx)) / 32767.f);
    case C::kRsRight: return std::min(1.f, std::max(0, int(p.rx)) / 32767.f);
    default: return 0.f;
  }
}

// Whether `c` counts as pressed when it stands for a button: XInput's trigger threshold for the
// triggers, half way for the stick.
bool Pressed(const PadState& p, C c) {
  if (IsTrigger(c)) return Level(p, c) > 30 / 255.f;
  if (IsStick(c)) return Level(p, c) >= 0.5f;
  return Level(p, c) > 0.5f;
}

// Takes what `c` gives out of `p`.
void Clear(PadState& p, C c) {
  if (uint16_t bit = ButtonBit(c)) {
    p.buttons &= uint16_t(~bit);
    return;
  }
  switch (c) {
    case C::kLT: p.leftTrigger = 0; break;
    case C::kRT: p.rightTrigger = 0; break;
    case C::kRsUp: p.ry = std::min<int16_t>(p.ry, 0); break;
    case C::kRsDown: p.ry = std::max<int16_t>(p.ry, 0); break;
    case C::kRsLeft: p.rx = std::max<int16_t>(p.rx, 0); break;
    case C::kRsRight: p.rx = std::min<int16_t>(p.rx, 0); break;
    default: break;
  }
}

int16_t AddAxis(int16_t v, float by) {
  return int16_t(std::clamp<long>(long(v) + std::lround(by * 32767.f), -32768, 32767));
}

// Gives `to` the press of `from` in `raw`.
void Add(PadState& out, C to, const PadState& raw, C from) {
  if (uint16_t bit = ButtonBit(to)) {
    if (Pressed(raw, from)) out.buttons |= bit;
    return;
  }
  const float v = Level(raw, from);
  switch (to) {
    case C::kLT: out.leftTrigger = std::max<uint8_t>(out.leftTrigger, uint8_t(std::lround(v * 255.f))); break;
    case C::kRT: out.rightTrigger = std::max<uint8_t>(out.rightTrigger, uint8_t(std::lround(v * 255.f))); break;
    case C::kRsUp: out.ry = AddAxis(out.ry, v); break;
    case C::kRsDown: out.ry = AddAxis(out.ry, -v); break;
    case C::kRsLeft: out.rx = AddAxis(out.rx, -v); break;
    case C::kRsRight: out.rx = AddAxis(out.rx, v); break;
    default: break;
  }
}

std::string Describe() {
  std::string s;
  for (int i = 0; i < kDriveActionCount; i++) {
    const C b = C(g_binds[i].load(std::memory_order_relaxed));
    if (b == kDriveActions[i].config1) continue;
    if (!s.empty()) s += ", ";
    s += kDriveActions[i].title;
    s += " ";
    s += b == C::kNone ? "unbound" : kDriveControls[size_t(b)].title;
  }
  return s.empty() ? "as Configuration 1" : s;
}

#ifndef __APPLE__
// Desktop tests: PS_REMAP="<action>=<control>,..." (the settings' names, remap.h; an empty control
// unbinds). The rest keep Configuration 1.
bool ScriptedBinds() {
  {
    const char* s = getenv("PS_REMAP");
    if (!s) s = "";  // (the defaults)
    DriveControl binds[kDriveActionCount];
    for (int i = 0; i < kDriveActionCount; i++) binds[i] = kDriveActions[i].config1;
    for (const char* p = s; p && *p;) {
      const char* end = strchr(p, ',');
      const std::string item(p, end ? end : p + strlen(p));
      if (const size_t eq = item.find('='); eq != item.npos) {
        const std::string action = item.substr(0, eq), control = item.substr(eq + 1);
        for (int i = 0; i < kDriveActionCount; i++)
          if (action == kDriveActions[i].id)
            for (size_t c = 0; c < size_t(C::kCount); c++)
              if (control == kDriveControls[c].id) binds[i] = C(c);
      }
      p = end ? end + 1 : nullptr;
    }
    SetDriveBinds(binds);
  }
  return true;
}
#endif

// The actions that are the port's own: done once for each press. (Several game threads read the controller.)
bool OwnAction(int i) { return !strcmp(kDriveActions[i].id, "cycleLights") && LightsButton(); }
void OwnActions(const PadState& pad, bool driving) {
  static std::atomic<bool> down[kDriveActionCount] = {};
  static std::atomic<int64_t> last{0};
  for (int i = 0; i < kDriveActionCount; i++) {
    if (!kDriveActions[i].ours) continue;
    const C bind = C(g_binds[i].load(std::memory_order_relaxed));
    const bool now = bind != C::kNone && Pressed(pad, bind);
    if (down[i].exchange(now) || !now || !driving || !OwnAction(i)) continue;
    const int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (ms - last.exchange(ms) > 100) CycleLights();
  }
}

}  // namespace

void SetDriveBinds(const DriveControl (&binds)[kDriveActionCount]) {
  bool identity = true;
  for (int i = 0; i < kDriveActionCount; i++) {
    g_binds[i].store(uint8_t(binds[i]), std::memory_order_relaxed);
    identity &= binds[i] == kDriveActions[i].config1;
  }
  g_identity.store(identity, std::memory_order_release);
  PS_INFO("input", "driving controls: %s", Describe().c_str());
}

PadState DriveRemap(uint32_t user, const PadState& pad) {
#ifndef __APPLE__
  static const bool scripted = ScriptedBinds();
  (void)scripted;
#endif
  if (user != 0 || !pad.connected) return pad;
  const bool driving = Driving();
  OwnActions(pad, driving);
  if (g_identity.load(std::memory_order_acquire)) {
    PadState as = pad;
    for (int i = 0; driving && i < kDriveActionCount; i++)
      if (kDriveActions[i].ours && OwnAction(i)) Clear(as, kDriveActions[i].config1);
    return as;
  }
  static std::atomic<int> logged{-1};
  if (logged.exchange(driving) != int(driving))
    PS_LOG("input", "%s", driving ? "driving: controls remapped" : "not driving: controls as they are");
  if (!driving) return pad;

  C binds[kDriveActionCount];
  for (int i = 0; i < kDriveActionCount; i++) binds[i] = C(g_binds[i].load(std::memory_order_relaxed));
  // The actions' own controls only give what is bound to them, and a control bound to an action
  // only gives that action. The rest (the left stick, Start, anything unused) pass as they are.
  PadState out = pad;
  for (int i = 0; i < kDriveActionCount; i++) {
    if (kDriveActions[i].ours && !OwnAction(i)) continue;
    if (!kDriveActions[i].ours) Clear(out, kDriveActions[i].config1);
    if (binds[i] != C::kNone) Clear(out, binds[i]);
  }
  for (int i = 0; i < kDriveActionCount; i++)
    if (binds[i] != C::kNone && !kDriveActions[i].ours) Add(out, kDriveActions[i].config1, pad, binds[i]);
  return out;
}

}  // namespace rt
