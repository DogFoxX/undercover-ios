// Touch driving controls (touch_drive.h). Addresses: recomp/NOTES.md, "The driving HUD".
//
// The HUD (FEngHud) has 28 parts at +0x2F8, and at +0x368 a bit for each that is shown. 824A7928
// works those out each frame and 824A81E0 shows and hides the parts. So the gauges are left out
// there, as the game does it. Places are in the console's pixels, from the middle of the picture.
#include "touch_drive.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "gyro.h"
#include "rt.h"
#include "touch_ui.h"

using namespace rt;
using Clock = std::chrono::steady_clock;

namespace {
constexpr uint32_t kParts = 0x2F8, kPackage = 0x28;
enum Part { kTach = 0, kNitrous = 2, kSpeedbreaker = 3, kMinimap = 18 };
constexpr uint64_t Bit(int p) { return 1ull << p; }
constexpr uint64_t kGauges = Bit(kTach) | Bit(kNitrous) | Bit(kSpeedbreaker);
constexpr uint64_t kWholeHud = 0x80C0;  // the parts that are on whenever the HUD is

// Speedometer: +0x68 the car's values, which their function at +8 reads again: +0xC speed, +0x10 1: km/h,
// +0x14 gear.
constexpr uint32_t kTachValues = 0x68;
// The game's values for its screens by number, in groups: a pointer each in this table. +0x10 of a group's
// functions gives a float, +0x20 a whole number, and whether there is one.
constexpr uint32_t kValues = 0x831B9D70, kCarGroup = 0x10, kRaceGroup = 0x14, kOnlineGroup = 0x2C;
constexpr uint32_t kNitrousLeft = 2007, kNitrousReady = 2008, kSpeedbreakerLeft = 2009, kInEvent = 3010, kOnline = 9009;
constexpr uint32_t kEventNear = 0x83778D64;  // its function at +8: the event whose marker is shown, 0 without one

// Minimap: +0x8C and +0x90 what marks the player, +0xBC and +0xC0 its middle, which all that is on it goes by. Its
// frame, with the heat beside it, is a group of its own (the one around it is held by its script "WIDE").
// With a text in it that the game has parked below the screen.
constexpr uint32_t kMapPulse = 0x8C, kMapPlayer = 0x90, kMapMiddle = 0xBC;
constexpr uint32_t kMapFrame = 0x157C5B37, kMapBelow = 0x1722D698, kEventMarker = 0x2F5A213E;
constexpr float kMarkerUp = -70, kBarsUp = -115;  // clear of Look Back

float LdF(uint32_t a) {
  const uint32_t v = Ld32(a);
  float f;
  memcpy(&f, &v, 4);
  return f;
}
void StF(uint32_t a, float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  St32(a, v);
}
constexpr uint32_t Hash(const char* s) {  // FEng's, of an object's name
  uint32_t h = ~0u;
  while (*s) h = h * 33 + uint8_t(*s++);
  return h;
}

// A call into the game from one of its own functions: the registers are put back.
struct Guest {
  PPCContext& ctx = CurrentContext();
  PPCContext saved = ctx;
  uint32_t scratch = (saved.r1.u32 - 0x200) & ~0xFu;  // 64 bytes
  Guest() { ctx.r1.u64 = scratch - 0x200; }
  ~Guest() { ctx = saved; }
  uint32_t operator()(uint32_t f, std::initializer_list<uint64_t> args) { return uint32_t(CallGuest(f, args)); }
  uint32_t Virtual(uint32_t object, uint32_t slot) { return (*this)(Ld32(Ld32(object) + slot), {object}); }
};

std::atomic<uint32_t> g_held{0}, g_latched{0}, g_reads{0};
std::atomic<int64_t> g_pressedAt{0};
std::atomic<float> g_steer{0};
std::atomic<float> g_mapX{0}, g_mapY{0};
std::atomic<bool> g_mapSet{false};

std::mutex g_mu;
DriveGauges g_gauges;
Clock::time_point g_gaugesAt;
uint64_t g_wanted = 0;  // the parts the game wanted shown

// One of the game's values, as the HUD's parts ask for them: whether there is one.
bool Value(uint32_t group, uint32_t slot, uint32_t number, uint64_t player, uint32_t* bits) {
  const uint32_t object = Ld32(kValues + group);
  *bits = 0;
  if (!object || Ld8(kValues + 0x49)) return false;
  Guest call;
  St32(call.scratch, 0);
  const uint32_t there = call(Ld32(Ld32(object) + slot), {object, number, call.scratch, player, uint64_t(-1), uint64_t(-1)});
  *bits = Ld32(call.scratch);
  return there & 0xFF;
}
float Amount(uint32_t number, uint64_t player) {
  uint32_t bits;
  Value(kCarGroup, 0x10, number, player, &bits);
  float f;
  memcpy(&f, &bits, 4);
  return std::isfinite(f) ? std::clamp(f, 0.f, 1.f) : 0;
}

// As the HUD's own answer to the button (824A7110).
bool TakesRaceNow() {
  const uint32_t near = Ld32(kEventNear);
  if (!near) return false;
  uint32_t event, bits;
  { Guest call; event = call.Virtual(near, 8); }
  if (!event) return false;
  if (Value(kOnlineGroup, 0x20, kOnline, uint64_t(-1), &bits), bits) return false;
  return !Value(kRaceGroup, 0x20, kInEvent, uint64_t(-1), &bits);
}

void ReadGauges(uint32_t hud, uint32_t player) {
  const uint32_t tach = Ld32(hud + kParts + 4 * kTach);
  if (!tach || !player) return;
  DriveGauges g;
  const uint32_t v = tach + kTachValues;
  { Guest call; call.Virtual(v, 8); }  // (while it is hidden the game doesn't)
  g.controls = (g_wanted & kWholeHud) == kWholeHud && PlayedByTouch() && Driving();
  g.speedo = g_wanted & Bit(kTach);
  g.speed = std::fabs(LdF(v + 0xC));
  g.kmh = Ld32(v + 0x10) == 1;
  g.gear = int(Ld32(v + 0x14));
  uint32_t index, bits;
  { Guest call; index = call.Virtual(player, 0x1C); }
  g.nitrous = Amount(kNitrousLeft, index);
  g.nitrousReady = Value(kCarGroup, 0x20, kNitrousReady, index, &bits), g.nitrousReady = bits && g.nitrous > 0;
  g.speedbreaker = Amount(kSpeedbreakerLeft, index);
  g.raceNow = TakesRaceNow();
#ifndef __APPLE__
  static const bool trace = getenv("PS_TOUCH_TRACE") != nullptr;  // what the speedometer gets, each second and at each change
  static DriveGauges before;
  static Clock::time_point said;
  if (trace && (Clock::now() - said > std::chrono::seconds(1) || g.controls != before.controls || g.speedo != before.speedo ||
                g.nitrousReady != before.nitrousReady || g.raceNow != before.raceNow)) {
    PS_LOG("touch", "gauges: controls %d speedo %d, %.1f %s gear %d, nitrous %.2f %s, speedbreaker %.2f, race now %d, parts %llX", g.controls,
           g.speedo, g.speed, g.kmh ? "km/h" : "mph", g.gear, g.nitrous, g.nitrousReady ? "ready" : "not ready", g.speedbreaker, g.raceNow,
           (unsigned long long)g_wanted);
    said = Clock::now();
  }
  before = g;
#endif
  std::lock_guard<std::mutex> l(g_mu);
  g_gauges = g;
  g_gaugesAt = Clock::now();
}

// ---- places ----

// A group moved from where the game has it: its data (+0x2C) has the place at +0x1C and +0x20.
struct Moved {
  uint32_t object = 0;
  float x = 0, y = 0, setX = 0, setY = 0;  // as the game has it, as last put
  void By(uint32_t o, float dx, float dy) {
    if (!o || !Ld32(o + 0x2C)) {
      object = 0;
      return;
    }
    const uint32_t d = Ld32(o + 0x2C);
    const float nowX = LdF(d + 0x1C), nowY = LdF(d + 0x20);
    if (object != o || nowX != setX || nowY != setY) object = o, x = setX = nowX, y = setY = nowY;  // (new, or the game moved it)
    if (setX == x + dx && setY == y + dy) return;
    StF(d + 0x1C, setX = x + dx);
    StF(d + 0x20, setY = y + dy);
    St32(o + 0x1C, Ld32(o + 0x1C) | 0x02400000);  // (worked out again, with what is in it)
  }
};

struct Places {
  uint32_t hud = 0, package = 0, map = 0;
  uint32_t frame = 0, below = 0, marker = 0, bars = 0, main = 0;
  float middleX = 0, middleY = 0;  // of the minimap, as the game has it, in the HUD's main group
  Moved movedFrame, movedBelow, movedMarker, movedBars;
  float setX = 0, setY = 0;        // as last put
  float dx = 0, dy = 0;
} g_places;

uint32_t Find(uint32_t package, uint32_t name) {
  Guest call;
  return call(0x823FDD18, {package, name});
}

void PutPlaces(uint32_t hud) {
  Places& p = g_places;
  const uint32_t package = Ld32(hud + kPackage), map = Ld32(hud + kParts + 4 * kMinimap);
  if (!package || !map) return;
  if (p.hud != hud || p.package != package || p.map != map) {
    p = {};
    p.hud = hud, p.package = package, p.map = map;
    p.frame = Find(package, kMapFrame), p.below = Find(package, kMapBelow), p.marker = Find(package, kEventMarker), p.bars = Find(package, Hash("BUST_BOARD"));
    p.main = Find(package, Hash("MAIN_GROUP"));
    p.middleX = p.setX = LdF(map + kMapMiddle), p.middleY = p.setY = LdF(map + kMapMiddle + 4);
    if (!p.frame || !p.marker || !p.bars || !p.main) PS_LOG("touch", "the HUD hasn't all that is moved: %08X %08X %08X %08X", p.frame, p.marker, p.bars, p.main);
  }
  // The game moves it too, from where it is: to the side for 16:9, once (8249B268).
  p.middleX += LdF(map + kMapMiddle) - p.setX, p.middleY += LdF(map + kMapMiddle + 4) - p.setY;
  const bool touch = PlayedByTouch();
  float dx = 0, dy = 0;
  if (touch && g_mapSet && p.main && Ld32(p.main + 0x2C)) {
    const uint32_t d = Ld32(p.main + 0x2C);
    dx = g_mapX - (LdF(d + 0x1C) + p.middleX), dy = g_mapY - (LdF(d + 0x20) + p.middleY);
  }
  if (!p.frame) dx = dy = 0;
  const float x = p.middleX + dx, y = p.middleY + dy;
  p.dx = dx, p.dy = dy;
  const bool moves = std::fabs(LdF(map + kMapMiddle) - x) > 0.01f || std::fabs(LdF(map + kMapMiddle + 4) - y) > 0.01f;
  if (moves) StF(map + kMapMiddle, x), StF(map + kMapMiddle + 4, y);
  p.setX = LdF(map + kMapMiddle), p.setY = LdF(map + kMapMiddle + 4);
  if (moves) {
    for (uint32_t at : {kMapPulse, kMapPlayer})  // (the game puts these there once)
      if (const uint32_t o = Ld32(map + at); o && Ld32(o + 0x2C)) {
        StF(Ld32(o + 0x2C) + 0x1C, x), StF(Ld32(o + 0x2C) + 0x20, y);
        St32(o + 0x1C, Ld32(o + 0x1C) | 0x02400000);
      }
  }
  p.movedFrame.By(p.frame, p.dx, p.dy);
  p.movedBelow.By(p.below, -p.dx, -p.dy);
  p.movedMarker.By(p.marker, 0, touch ? kMarkerUp : 0);
  p.movedBars.By(p.bars, 0, touch ? kBarsUp : 0);
}

#ifndef __APPLE__
// Desktop tests: PS_TOUCH_DRIVE="<seconds>:<held, TouchControl bits>:<steer>,..." from then on, counted from the first
// reading. PS_TOUCH_MAP="<x>:<y>:<screen's w>:<h>": SetTouchMinimap.
void Scripted() {
  static const bool mapped = [] {
    double x, y, w, h;
    const char* m = getenv("PS_TOUCH_MAP");
    if (m && sscanf(m, "%lf:%lf:%lf:%lf", &x, &y, &w, &h) == 4) SetTouchMinimap(x, y, w, h);
    return true;
  }();
  (void)mapped;
  struct Step {
    double t;
    uint32_t held;
    float steer;
  };
  static std::vector<Step> steps = [] {
    std::vector<Step> v;
    for (const char* s = getenv("PS_TOUCH_DRIVE"); s && *s;) {
      Step e{};
      if (sscanf(s, "%lf:%u:%f", &e.t, &e.held, &e.steer) == 3) v.push_back(e);
      s = strchr(s, ',');
      if (s) s++;
    }
    return v;
  }();
  static const Clock::time_point t0 = Clock::now();
  const double now = std::chrono::duration<double>(Clock::now() - t0).count();
  while (!steps.empty() && now >= steps.front().t) {
    PS_LOG("touch", "scripted: held %u, steer %.2f", steps.front().held, double(steps.front().steer));
    SetTouchDrive(steps.front().held, steps.front().steer);
    steps.erase(steps.begin());
  }
}
#endif
}  // namespace

namespace rt {

void SetTouchDrive(uint32_t held, float steer) {
  g_steer = std::isfinite(steer) ? std::clamp(steer, -1.f, 1.f) : 0.f;
  const uint32_t before = g_held.exchange(held);
  if (const uint32_t pressed = held & ~before) {
    g_reads = 0;
    g_pressedAt = Clock::now().time_since_epoch().count();
    g_latched |= pressed;
  }
}

void TouchDrive(uint32_t user, PadState* pad) {
#ifndef __APPLE__
  if (user == 0) Scripted();
#endif
  if (user != 0 || !pad->connected || !PlayedByTouch()) return;
  if (!Driving()) {
    g_latched = 0;
    return;
  }
  const uint32_t now = g_held.load() | g_latched.load();
  if (g_latched.load()) {
    const auto held = Clock::duration(Clock::now().time_since_epoch().count() - g_pressedAt.load());
    if (++g_reads >= 4 && held > std::chrono::milliseconds(70)) g_latched = 0;
  }
  if (now & kTouchGas) pad->rightTrigger = 255;
  if (now & kTouchBrake) pad->leftTrigger = 255;
  if (now & kTouchHandbrake) pad->buttons |= kPadA;
  if (now & kTouchNitrous) pad->buttons |= kPadB;
  if (now & kTouchSpeedbreaker) pad->buttons |= kPadX;
  if (now & kTouchLookBack) pad->buttons |= kPadLShoulder;
  if (now & kTouchView) pad->buttons |= kPadRShoulder;
  if (now & kTouchReset) pad->buttons |= kPadBack;
  if (now & kTouchPause) pad->buttons |= kPadStart;
  if (now & kTouchMap) pad->buttons |= kPadUp;
  if (now & kTouchRaceNow) pad->buttons |= kPadDown;
  const float lx = float(pad->lx) / 32767.f + g_steer.load();
  pad->lx = int16_t(std::lround(std::clamp(lx, -1.f, 1.f) * 32767.f));
}

void SetTouchMinimap(double x, double y, double w, double h) {
  if (w <= 0 || h <= 0) return;
  const double unit = std::max(1280 / w, 720 / h);  // (the 16:9 picture is as large as fits)
  g_mapX = float((x - w / 2) * unit);
  g_mapY = float((y - h / 2) * unit);
  g_mapSet = true;
}

void TouchMinimapMoved(float* dx, float* dy) { *dx = g_places.dx, *dy = g_places.dy; }

DriveGauges TouchGauges() {
  std::lock_guard<std::mutex> l(g_mu);
  DriveGauges g = g_gauges;
  // (no HUD any more: the world was left)
  if (Clock::now() - g_gaugesAt > std::chrono::milliseconds(500) || !Driving() || !PlayedByTouch()) g.controls = g.speedo = false;
  return g;
}

void TouchDriveReset() {
  g_held = g_latched = 0;
  g_steer = 0;
  g_places = {};
  std::lock_guard<std::mutex> l(g_mu);
  g_gauges = {};
  g_wanted = 0;
}

}  // namespace rt

// Which parts of the HUD are shown: (hud, player).
PPC_FUNC_IMPL(__imp__sub_824A7928);
PPC_FUNC(sub_824A7928) {
  __imp__sub_824A7928(ctx, base);
  {
    std::lock_guard<std::mutex> l(g_mu);
    g_wanted = ctx.r3.u64;
  }
  if (PlayedByTouch()) ctx.r3.u64 &= ~kGauges;
}

// The HUD's update, each frame: (hud, player).
PPC_FUNC_IMPL(__imp__sub_824A6CE0);
PPC_FUNC(sub_824A6CE0) {
  const uint32_t hud = ctx.r3.u32, player = ctx.r4.u32;
  if (Ld8(hud + 0x370)) PutPlaces(hud);  // (its package is loaded)
  __imp__sub_824A6CE0(ctx, base);
  if (Ld8(hud + 0x370)) ReadGauges(hud, player);
}
