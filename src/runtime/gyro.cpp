// Gyro steering (gyro.h).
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
std::atomic<float> g_steer{0};

#ifndef __APPLE__
// Desktop tests: PS_GYRO="<seconds>:<steer>,..." turns gyro steering on with that value from then
// on ("<seconds>:off" turns it off). Counted from PS_HOST_ANCHOR's file when that is set (none
// before it), else from the first reading.
void ScriptedGyro() {
  struct Step {
    double t;
    bool on;
    float steer;
  };
  static std::vector<Step> steps = [] {
    std::vector<Step> v;
    for (const char* s = getenv("PS_GYRO"); s && *s;) {
      const char* end = strchr(s, ',');
      const std::string item(s, end ? end : s + strlen(s));
      if (const size_t colon = item.find(':'); colon != item.npos) {
        const std::string what = item.substr(colon + 1);
        v.push_back({atof(item.c_str()), what != "off", what == "off" ? 0.f : float(atof(what.c_str()))});
      }
      s = end ? end + 1 : nullptr;
    }
    return v;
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
    PS_LOG("gyro", "scripted: %s %.2f", steps.front().on ? "on" : "off", double(steps.front().steer));
    rt::SetGyroSteering(steps.front().on, steps.front().steer);
    steps.erase(steps.begin());
  }
}
#endif
}  // namespace

namespace rt {

void SetGyroSteering(bool on, float steer) {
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
    PS_LOG("gyro", "%s", driving ? "steering: driving (a race's HUD, no menu)" : "steering: not driving, the stick as it is");
  if (!driving) return;
  // Added to the stick: with it centred the gyro alone steers, and the stick can still be used.
  const float lx = float(pad->lx) / 32767.f + g_steer.load(std::memory_order_relaxed);
  pad->lx = int16_t(std::lround(std::clamp(lx, -1.f, 1.f) * 32767.f));
}

}  // namespace rt
