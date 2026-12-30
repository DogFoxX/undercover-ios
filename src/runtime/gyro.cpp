// Gyro steering and the camera that follows it (gyro.h). Title Update 3 addresses.
//
// The game's stick deadzone: its input map (sub_82619090, for a controller) turns each axis into an
// action with a ramp from a lower deadzone to 1 less an upper one. The map's entries are a list at
// [map+0x274], each with its values from +8: +0 its kind (0: a ramp), +4 the lower one, +8 the upper
// one, +0xC the action. The menus' and the debug camera's actions are in the list as well, on the same
// axes and with other deadzones, so only the steering's entries count. The controller's number is at
// +0x24 of the device. The lower one is 0.2 or 0.3 by the controller layout, and 0.1 with the ProStreet handling
// (prostreet_cameras.cpp), so it is read there each time; what goes to the game is the stick that comes
// out of that ramp as the steering wanted.
//
// The driving camera, its update sub_8232F8E0 (ProStreet's way) or sub_8232EDF8 (Undercover's own), ends
// by handing its world to view matrix to the camera (sub_8231B5A8): row vectors, view space x right, y
// down, z ahead. It is turned there, after the shaking and the step that keeps it out of walls, so what
// is drawn, left out and blurred all go by it. The mover (r31): +0x1C the view (1: the first player's),
// +0x151 looking back; r26 or r23: 0 when the camera is fixed to the car (hood and bumper).
#include "gyro.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "files.h"
#include "rt.h"

namespace {
std::atomic<bool> g_on{false};
std::atomic<float> g_steer{0}, g_roll{0};
std::atomic<bool> g_cameraRoll{false}, g_cameraLook{false};
// The game's deadzones for steering, and whether they were read since the driving began: the layout can be
// changed in the pause menu, and the handling before the next Play.
std::atomic<float> g_lower{0.3f}, g_upper{0};
std::atomic<bool> g_zoneRead{false};

constexpr float kLook = 10;          // degrees the hood and bumper cameras look into the corner at full lock
constexpr float kLookTime = 0.25f;   // seconds: how lazily they do
constexpr float kEaseTime = 0.35f;   // seconds from the game's own camera to the phone's, and back
constexpr uint32_t kSteerLeft = 1, kSteerRight = 2;  // GAMEACTION_STEERLEFT, GAMEACTION_STEERRIGHT
constexpr uint32_t kProStreetWaySet = 0x823302A8, kOwnWaySet = 0x8232F8CC;  // (after the two updates' calls of sub_8231B5A8)

#ifndef __APPLE__
// Desktop tests: PS_GYRO="<seconds>:<steer>,..." turns gyro steering on with that value from then
// on ("<seconds>:off" turns it off); "<seconds>:<steer>:<roll>" the phone's roll too, in degrees.
// Counted from PS_HOST_ANCHOR's file when that is set (none before it), else from the first reading.
void ScriptedGyro() {
  struct Step {
    double t;
    bool on;
    float steer, roll;
  };
  static std::vector<Step> steps = [] {
    std::vector<Step> v;
    for (const char* s = getenv("PS_GYRO"); s && *s;) {
      const char* end = strchr(s, ',');
      const std::string item(s, end ? end : s + strlen(s));
      if (const size_t colon = item.find(':'); colon != item.npos) {
        const std::string what = item.substr(colon + 1);
        const size_t second = what.find(':');
        v.push_back({atof(item.c_str()), what != "off", what == "off" ? 0.f : float(atof(what.c_str())),
                     second == what.npos ? 0.f : float(atof(what.c_str() + second + 1))});
      }
      s = end ? end + 1 : nullptr;
    }
    return v;
  }();
  static const bool camera = [] {  // PS_GYRO_CAMERA=roll|look|both
    const std::string c = getenv("PS_GYRO_CAMERA") ? getenv("PS_GYRO_CAMERA") : "";
    rt::SetGyroCamera(c == "roll" || c == "both", c == "look" || c == "both");
    return true;
  }();
  if (steps.empty()) return;
  using Clock = std::chrono::steady_clock;
  static const Clock::time_point t0 = Clock::now();
  static const bool anchored = getenv("PS_HOST_ANCHOR") != nullptr;
  double now;
  if (anchored) {
    const int64_t at = rt::OpenAnchorTime();
    if (!at) return;
    now = std::chrono::duration<double>(Clock::now().time_since_epoch() - Clock::duration(at)).count();
  } else {
    now = std::chrono::duration<double>(Clock::now() - t0).count();
  }
  while (!steps.empty() && now >= steps.front().t) {
    PS_LOG("gyro", "scripted: %s %.3f, roll %.1f", steps.front().on ? "on" : "off", double(steps.front().steer),
           double(steps.front().roll));
    rt::SetGyroSteering(steps.front().on, steps.front().steer, steps.front().roll);
    steps.erase(steps.begin());
  }
}
#endif

float LdF(uint32_t a) {
  const uint32_t v = rt::Ld32(a);
  float f;
  memcpy(&f, &v, 4);
  return f;
}
void StF(uint32_t a, float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  rt::St32(a, v);
}

// Turns the view a matrix gives (at `m`): right by `yaw`, then clockwise by `roll` (degrees).
void TurnView(uint32_t m, float yaw, float roll) {
  constexpr float kRad = 3.14159265f / 180;
  const float cy = std::cos(yaw * kRad), sy = std::sin(yaw * kRad), cr = std::cos(roll * kRad), sr = std::sin(roll * kRad);
  for (uint32_t row = m; row < m + 64; row += 16) {
    const float x = LdF(row), y = LdF(row + 4), z = LdF(row + 8);
    const float x1 = x * cy - z * sy;
    StF(row, x1 * cr + y * sr);
    StF(row + 4, y * cr - x1 * sr);
    StF(row + 8, x * sy + z * cy);
  }
}

// The driving camera's matrix, each frame (the game's main thread).
void FollowPhone(uint32_t m, float dt, bool hood, bool back) {
  static float rollShare = 0, lookShare = 0, look = 0;
  dt = std::isfinite(dt) ? std::clamp(dt, 0.f, 0.1f) : 0.f;
  const bool on = g_on && rt::Driving();
  auto ease = [&](float& share, bool to) { share = std::clamp(share + (to ? dt : -dt) / kEaseTime, 0.f, 1.f); };
  auto smooth = [](float s) { return s * s * (3 - 2 * s); };
  ease(rollShare, on && g_cameraRoll);
  // (another camera, or looking back: straight ahead at once)
  if (!hood || back) lookShare = look = 0;
  else ease(lookShare, on && g_cameraLook);
  look += (kLook * g_steer - look) * (1 - std::exp(-dt / kLookTime));
  const float yaw = look * smooth(lookShare), roll = g_roll * smooth(rollShare);
  if (yaw == 0 && roll == 0) return;
  TurnView(m, yaw, roll);
}
}  // namespace

namespace rt {

void SetGyroCamera(bool roll, bool look) {
  g_cameraRoll = roll;
  g_cameraLook = look;
}

void SetGyroSteering(bool on, float steer, float roll) {
  g_roll = std::isfinite(roll) ? roll : 0.f;
  g_steer = std::isfinite(steer) ? std::clamp(steer, -1.f, 1.f) : 0.f;
  g_on = on;
}

void GyroSteer(uint32_t user, PadState* pad) {
#ifndef __APPLE__
  ScriptedGyro();
#endif
  if (user != 0 || !pad->connected || !g_on.load(std::memory_order_relaxed)) return;
  const bool driving = Driving();
  static std::atomic<int> logged{-1};
  if (logged.exchange(driving) != int(driving))
    PS_LOG("gyro", "%s", driving ? "steering: driving (the HUD, no menu)" : "steering: not driving, the stick as it is");
  if (!driving) g_zoneRead = false;
  if (!driving || !g_zoneRead) return;
  const float gyro = g_steer.load(std::memory_order_relaxed);
  if (gyro == 0) return;
  // Added to what the game makes of the stick, so the stick keeps the game's deadzone and the gyro
  // has none of it: then the stick that gives that sum.
  const float lower = g_lower.load(std::memory_order_relaxed), full = 1 - g_upper.load(std::memory_order_relaxed);
  const float stick = float(pad->lx) / 32767.f;
  const float past = std::clamp((std::fabs(stick) - lower) / (full - lower), 0.f, 1.f);
  const float sum = std::clamp(std::copysign(past, stick) + gyro, -1.f, 1.f), much = std::fabs(sum);
  const float out = much <= 0 ? 0 : much >= 1 ? 1 : lower + much * (full - lower);
  pad->lx = int16_t(std::lround(std::copysign(out, sum) * 32767.f));
}

}  // namespace rt

// The game's input map for a controller, each time it is read.
PPC_FUNC_IMPL(__imp__sub_82619090);
PPC_FUNC(sub_82619090) {
  using namespace rt;
  const uint32_t list = Ld32(ctx.r3.u32 + 0x274), device = ctx.r4.u32;
  if (list && device && Ld32(device + 0x24) == 0 && g_on && Driving()) {
    uint32_t n = 0;
    for (uint32_t node = Ld32(list); node && node != list && n < 256; node = Ld32(node), n++) {
      const uint32_t entry = node + 8;
      if (Ld32(entry) != 0 || (Ld32(entry + 0xC) != kSteerLeft && Ld32(entry + 0xC) != kSteerRight)) continue;
      const float lower = LdF(entry + 4), upper = LdF(entry + 8);
      if (!(lower >= 0 && upper >= 0 && lower + upper < 0.95f)) continue;
      if (lower != g_lower || upper != g_upper) {
        PS_LOG("gyro", "the game's left stick deadzone: %.3f, full at %.3f", double(lower), double(1 - upper));
        g_lower = lower, g_upper = upper;
      }
      g_zoneRead = true;
      break;
    }
  }
  __imp__sub_82619090(ctx, base);
}

// A camera gets its matrix (r4), f1 seconds after the last.
PPC_FUNC_IMPL(__imp__sub_8231B5A8);
PPC_FUNC(sub_8231B5A8) {
  const uint32_t from = uint32_t(ctx.lr);
  if ((from == kProStreetWaySet || from == kOwnWaySet) && rt::Ld32(ctx.r31.u32 + 0x1C) == 1)
    FollowPhone(ctx.r4.u32, float(ctx.f1.f64), (from == kOwnWaySet ? ctx.r23.u32 : ctx.r26.u32) == 0, rt::Ld8(ctx.r31.u32 + 0x151) != 0);
  __imp__sub_8231B5A8(ctx, base);
}
