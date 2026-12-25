// ProStreet's cameras: Camera Views (its distance, height, angle and field of view of each view, how they change with
// speed, and its shaking, nitrous and braking movement) and Shift Camera (its views' distance and angle also go by how
// hard the car pulls: with each gear change the pull stops for a moment, the camera comes closer and falls back again).
// Centered Hood Cam (ArdaCsknn's, nfsmods.xyz/mod/1127, as ../prostreet-ios has it) is for ProStreet's views, whose hood
// cameras are at the driver's side; Undercover's own are in the middle.
//
// The four views' tables are worked out by one routine of the game (8232E768), the same as in ProStreet but for what the
// tables say. The rest is numbers in the game's own records: ProStreet's are written there, and the game's put back.
//
// How the camera follows the car: Undercover still has ProStreet's routine for it (8232F8E0), instruction for instruction,
// but every one of its cameras asks for a newer one (8232EDF8) that is dragged behind the car like a trailer: it lags in
// turns and swings back afterwards. With Camera Views the four views go ProStreet's way: fixed behind the car, looking a bit
// to where the car is pulled.
//
// Shaking: Undercover's routine (823302C0) still has ProStreet's three layers, but gives them nothing to do (it multiplies
// them by 0) and has a fourth for its own events. The three get ProStreet's numbers back here (its 82504538): how fast the
// car is, the road, braking, shifting, nitrous, being near other cars.
#include "../prostreet.h"

#include "../mods.h"
#include "../rt.h"

#if __has_include("ps_cam.inc")  // (made by tools/gen_prostreet.py)
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

PPC_FUNC(sub_82275838);
PPC_FUNC(sub_82272150);
PPC_FUNC(sub_82270518);
PPC_FUNC(sub_82705A88);
PPC_FUNC(sub_8232F8E0);
PPC_FUNC_IMPL(__imp__sub_8232E768);
PPC_FUNC_IMPL(__imp__sub_8232EDF8);
PPC_FUNC_IMPL(__imp__sub_823302C0);
PPC_FUNC_IMPL(__imp__sub_8231BF78);

namespace {
using rt::Ld32;
using rt::St32;
float LdF(uint32_t a) { const uint32_t v = Ld32(a); float f; memcpy(&f, &v, 4); return f; }
void StF(uint32_t a, float f) { uint32_t v; memcpy(&v, &f, 4); St32(a, v); }

struct Row { uint32_t view; const char* table; int by; float from, a, b, to, c, d; };
struct Number { uint32_t cls, record, field; float value; };
struct Switch { uint32_t cls, record, field; uint8_t on; };
struct Curve { uint32_t cls, record, field; float range[5]; uint32_t points; float at[3][12]; };
const Row kViews[] = {
#define VIEWS
#include "ps_cam.inc"
#undef VIEWS
};
const Row kHoods[] = {  // tables of the hood cameras as the Centered Hood Cam has them
#define HOODS
#include "ps_cam.inc"
#undef HOODS
};
const Number kNumbers[] = {
#define NUMBERS
#include "ps_cam.inc"
#undef NUMBERS
};
const Switch kSwitches[] = {
#define SWITCHES
#include "ps_cam.inc"
#undef SWITCHES
};
const Curve kCurves[] = {
#define CURVES
#include "ps_cam.inc"
#undef CURVES
};
constexpr uint32_t kClose = 0xC6ECEB8C, kFar = 0x18EC50C6, kHood = 0x201893D0, kBumper = 0x1F4B1746, kGearChange = 0x8D6C7A61, kSideways = 0xDDF7170C, kController = 0x2DEE1998;

bool g_views, g_shift, g_hood;  // as set
int g_done = -1;              // what is written: 1 the views', 2 no gear change effect of the game's own, 4 hood cameras in the middle, 8 the stick
struct Old { uint32_t at, value, mine; };
std::vector<Old> g_old;
uint32_t g_points;            // the curves' points, in guest memory

void Write(uint32_t at, uint32_t value) { g_old.push_back({at, Ld32(at), value}), St32(at, value); }
uint32_t Bits(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }

// Where a record of the game's has a value (0: nowhere).
uint32_t ValueOf(PPCContext& ctx, uint8_t* base, uint32_t cls, uint32_t record, uint32_t field) {
  const PPCContext saved = ctx;
  ctx.r1.u64 = saved.r1.u32 - 256, St32(ctx.r1.u32, saved.r1.u32);
  const uint32_t name = ctx.r1.u32 + 96, instance = ctx.r1.u32 + 128;
  St32(name, cls), St32(name + 4, record), St32(name + 8, 0);
  ctx.r3.u64 = instance, ctx.r4.u64 = name, ctx.r5.u64 = 0;
  sub_82275838(ctx, base);
  uint32_t at = 0;
  if (const uint32_t collection = Ld32(instance); collection && Ld32(collection + 16) == record) {
    ctx.r3.u64 = collection, ctx.r4.u64 = field, ctx.r5.u64 = 0;
    sub_82272150(ctx, base);
    at = ctx.r3.u32;
  }
  if (Ld32(instance)) ctx.r3.u64 = Ld32(instance), ctx.r4.u64 = 0, sub_82270518(ctx, base);
  const auto f = ctx.fpscr;
  ctx = saved, ctx.fpscr = f;
  return at;
}

void Records(PPCContext& ctx, uint8_t* base) {
  if (!g_old.empty() && Ld32(g_old.back().at) != g_old.back().mine) g_old.clear(), g_points = 0, g_done = -1;  // (a new session)
  const int want = (g_views ? 1 : 0) | (g_views || g_shift ? 2 : 0) | (g_views && g_hood ? 4 : 0) | (rt::ProStreetIsOn() ? 8 : 0);
  if (want == g_done || (!want && g_old.empty())) return;
  for (auto o = g_old.rbegin(); o != g_old.rend(); ++o) St32(o->at, o->value);
  g_old.clear();
  g_done = want;
  int missing = 0;
  auto At = [&](uint32_t c, uint32_t r, uint32_t f) { const uint32_t a = ValueOf(ctx, base, c, r, f); missing += !a; return a; };
  if (want & 1) {
    for (const Number& n : kNumbers)
      if (const uint32_t a = At(n.cls, n.record, n.field)) Write(a, Bits(want & 4 && n.field == kSideways ? 0.f : n.value));
    if (!g_points) g_points = rt::Alloc(rt::Region::System, sizeof(float) * 36 * std::size(kCurves));
    uint32_t to = g_points;
    for (const Curve& c : kCurves) {
      const uint32_t a = At(c.cls, c.record, c.field);
      if (!a || !g_points) continue;
      for (int i = 0; i < 4; ++i) Write(a + 4 * i, Bits(c.range[i]));
      for (int i = 0; i < 3; ++i, to += 48) {
        for (uint32_t k = 0; k < c.points; ++k) StF(to + 4 * k, c.at[i][k]);
        Write(a + 20 + 8 * i, to), Write(a + 24 + 8 * i, c.points);
      }
    }
  }
  // How far the stick has to go before it steers: 0.1 in ProStreet, 0.2 or 0.3 here, by the controller layout.
  if (want & 8)
    for (uint32_t layout : {0x73928352u, 0x00671CBAu, 0x2D2FBB07u, 0x3BC5A090u})
      for (uint32_t steer : {0x37B1B6A8u, 0xB3A37C41u})  // GAMEACTION_STEERLEFT, STEERRIGHT
        if (const uint32_t a = At(kController, layout, steer)) Write(a + 12, Bits(0.1f));
  for (const Switch& s : kSwitches)
    if (want & (s.cls == kGearChange ? 2 : 1))
      if (const uint32_t a = At(s.cls, s.record, s.field)) Write(a & ~3u, (Ld32(a & ~3u) & ~(0xFFu << (24 - 8 * (a & 3)))) | uint32_t(s.on) << (24 - 8 * (a & 3)));
  PS_LOG("mods", "ProStreet cameras: views %s, shift movement %s%s (%zu words written, %d values not found)", g_views ? "on" : "off", g_shift ? "on" : "off", want & 4 ? ", hood camera in the middle" : "", g_old.size(), missing);
}

float Between(float x, const Row& r, float unit, int which) {
  const float from = r.from * unit, to = r.to * unit;
  const float t = to > from ? std::fmin(1.f, std::fmax(0.f, (x - from) / (to - from))) : 0.f;
  return (1 - t) * (which ? r.b : r.a) + t * (which ? r.d : r.c);
}

// Is the camera (r3 of its routines) in one of the four views to drive in? (Each car has its own hood camera.)
bool OneOfTheViews(uint32_t camera) {
  const uint32_t record = Ld32(camera + 0x1DC), view = record ? Ld32(record + 16) : 0;
  if (view == kClose || view == kFar || view == kHood || view == kBumper) return true;
  for (const Row& r : kViews)
    if (view && r.view == view) return true;
  return false;
}

// ProStreet's shaking (82504538), as numbers for the camera's layers: how fast and how far each shakes, in place and angle.
thread_local uint32_t t_shaken;  // the camera whose shaking is being worked out
constexpr uint32_t kVibration = 0x8377C714;  // the game's instance of the view's record for it
void Shake(PPCContext& ctx, uint8_t* base, uint32_t chase, uint32_t camera) {
  const uint32_t rec = Ld32(kVibration + 4), car = Ld32(chase + 0xD0);
  if (!rec || !car) return;
  const PPCContext saved = ctx;
  ctx.r1.u64 = saved.r1.u32 - 256, St32(ctx.r1.u32, saved.r1.u32);
  const float mph = LdF(car + 144) * 2.23694f;
  auto Curve = [&](uint32_t at) { ctx.r3.u64 = rec + at, ctx.f1.f64 = mph; sub_82705A88(ctx, base); return float(ctx.f1.f64); };
  auto Surface = [&](int i) {
    const uint32_t surface = Ld32(car + 164);
    if (!surface) return 0.f;
    ctx.r3.u64 = surface, ctx.r4.u64 = 0xF0C9E498, ctx.r5.u64 = i;
    sub_82272150(ctx, base);
    return ctx.r3.u32 ? LdF(ctx.r3.u32) : 0.f;
  };
  auto Clamp = [](float x, float a, float b) { return x < a ? a : x > b ? b : x; };
  float amount = Curve(96), often = Curve(144);
  const float roadAmount = Surface(0) * Curve(0), roadOften = Surface(1) * Curve(48);
  // Pulling away: from 0 to 20 g, of which 1/20.
  const float pull = 0.05f * Clamp(LdF(car + 48) * LdF(car + 112) + LdF(car + 52) * LdF(car + 116) + LdF(car + 56) * LdF(car + 120), 0, 20);
  amount += LdF(rec + 536) * pull, often += (LdF(rec + 540) - often) * pull;
  if (rt::Ld8(car + 243) && LdF(rec + 504) > 0) amount += LdF(rec + 504), often *= LdF(rec + 508);  // near the red line
  if (const int n = std::min<int>(int32_t(Ld32(car + 252)), 2); n > 0 && n <= rt::Ld16(rec + 486)) amount += Curve(96) * LdF(rec + 492 + 4 * (n - 1));
  if (rt::Ld8(car + 236)) amount = LdF(rec + 512), often = LdF(rec + 516);
  if (rt::Ld8(car + 237) || rt::Ld8(car + 239)) amount = LdF(rec + 528), often = LdF(rec + 532);
  const float scale = LdF(rec + 500), wobble = scale * Curve(384), wobbleOften = Curve(432);
  const auto fp = ctx.fpscr;
  ctx = saved, ctx.fpscr = fp;
  amount *= scale;
  auto Three = [&](uint32_t at, float x, float y, float z, float times, float w) { StF(camera + at, x * times), StF(camera + at + 4, y * times), StF(camera + at + 8, w >= 0 ? w : z * times); };
  const float road = roadAmount * scale;
  Three(112, 1.8f, 2, 0, often, 1), Three(128, 0.03f, 0.075f, 0, amount, 0);
  Three(240, 2.125f, 2, 0, often, 1), Three(256, 0.8f, 0.4f, 0, amount, 0);
  Three(144, 3, 5, 0, roadOften, 1), Three(160, 0.014f, 0.02f, 0, road, 0);
  Three(272, 7, 5.5f, 0, roadOften, 1), Three(288, 0.6f, 0.8f, 0, road, 0);
  Three(176, 3.1f, 3.5f, 3.3f, wobbleOften, -1), Three(192, 0.1f, 0.1f, 0.1f, wobble, -1);
  Three(304, 2.11f, 3.13f, 3.7f, wobbleOften, -1), Three(320, 1, 1, 1, wobble, -1);
}
}  // namespace

namespace rt {
void SetProStreetCameras(bool views, bool shift, bool hood) { g_views = views, g_shift = shift, g_hood = hood; }
bool ProStreetViews() { return g_views; }
}

// A frame of the newer camera (r3, f1: how long). ProStreet's asks the view's record whether it is wanted, or this byte.
PPC_FUNC(sub_8232EDF8) {
  const uint32_t flag = ctx.r3.u32 + 0x160;
  static const bool trail = getenv("PS_CAM_TRAIL") != nullptr;  // (desktop: ProStreet's views on Undercover's newer camera)
  if (!g_views || trail || rt::Ld8(flag) || !OneOfTheViews(ctx.r3.u32)) return __imp__sub_8232EDF8(ctx, base);
  rt::St8(flag, 1);
  sub_8232F8E0(ctx, base);
  rt::St8(flag, 0);
}

// The shaking of a frame (r3 the camera, r4 its matrix), which ends in 8231BF78 (r3 where the layers are).
PPC_FUNC(sub_823302C0) {
  const uint32_t before = t_shaken;
  t_shaken = g_views && OneOfTheViews(ctx.r3.u32) ? ctx.r3.u32 : 0;
  __imp__sub_823302C0(ctx, base);
  t_shaken = before;
}
PPC_FUNC(sub_8231BF78) {
  if (t_shaken) Shake(ctx, base, t_shaken, ctx.r3.u32);
  __imp__sub_8231BF78(ctx, base);
}

// r3 the chase camera, r4 a table's name -> f1 what it comes to.
PPC_FUNC(sub_8232E768) {
  const uint32_t c = ctx.r3.u32, name = ctx.r4.u32;
  Records(ctx, base);
  __imp__sub_8232E768(ctx, base);
  const uint32_t record = Ld32(c + 0x1DC);
  if ((g_views || g_shift) && name && record) {
    const uint32_t view = Ld32(record + 16), body = Ld32(c + 0xD0), motion = Ld32(c + 0x128);
    const char* table = reinterpret_cast<const char*>(rt::Host(name));
    const bool chase = view == kClose || view == kFar;
    const int which = Ld32(c + 0x154) ? 1 : 0;
    float add = 0, times = 1, more = 0, pull = 0;
    bool found = false;
    auto Add = [&](const Row& r) {
      if (r.view != view || strcmp(r.table, table)) return;
      found = true;
      const float speed = LdF(c + 0x130);
      if (r.by == 0) add += Between(speed, r, 0.44704f, which);
      if (r.by == 1) times *= Between(speed, r, 0.44704f, which) * 0.01f;
      if (r.by == 2) more += Between(speed, r, 0.44704f, which);
      if (r.by >= 3 && !rt::Ld8(body + 0xEE)) {
        const float x = LdF(body + 0x30), y = LdF(body + 0x34), l = std::hypot(x, y), ax = LdF(motion + 0x20), ay = LdF(motion + 0x24);
        const float g = l > 0 ? (r.by == 3 ? ax * x + ay * y : ay * x - ax * y) / l : 0.f;
        (chase ? pull : more) += Between(g, r, 0.01f, which);
      }
    };
    if (g_hood)
      for (const Row& r : kHoods) Add(r);
    if (!found)
      for (const Row& r : kViews) Add(r);
    if (found && g_views) ctx.f1.f64 = add + times * (more + (g_shift ? pull : 0));
    else if (found && chase) ctx.f1.f64 += pull;
  }
  static const bool log = getenv("PS_CAM_LOG") != nullptr;
  if (!log || !name) return;
  static std::string line;
  const char* n = reinterpret_cast<const char*>(rt::Host(name));
  if (*n == 'F' && line.size()) {
    static int k;
    const uint32_t m = Ld32(c + 0xD0), a = Ld32(c + 0x128);
    if (k++ % 6 == 0) PS_LOG("cam", "t %.2f view %08X mph %.1f acc %.3f%s", LdF(0x8327A1E8), record ? Ld32(record + 16) : 0, LdF(c + 0x130) * 2.23694f, (LdF(a + 0x20) * LdF(m + 0x30) + LdF(a + 0x24) * LdF(m + 0x34)) / std::hypot(LdF(m + 0x30), LdF(m + 0x34)), line.c_str());
    line.clear();
  }
  char b[64];
  snprintf(b, sizeof b, " %.12s %.2f", n, ctx.f1.f64);
  line += b;
}
#else
namespace rt {
void SetProStreetCameras(bool, bool, bool) {}
bool ProStreetViews() { return false; }
}
#endif
