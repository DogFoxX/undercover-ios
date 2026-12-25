// Undercover Exposed's lights and its clock (car_lights.h), as UndercoverExposed.asi does it on the PC.
#include "car_lights.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>

#include "../core/log.h"
#include "../gpu/dip_watch.h"
#include "../gpu/night_lights.h"
#include "ppc_config.h"
#include "ppc_recomp_shared.h"
#include "hd_textures.h"
#include "night_lights.h"
#include "rt.h"

namespace {
constexpr uint32_t kGameState = 0x832D0D68;             // 6: driving
constexpr uint32_t kSun = 0x831C3210 + 96;              // the light of the look that is shown now: the sun's red
constexpr uint32_t kEyeWas = 0x837B9860;                // where it was as the look was last asked for
constexpr uint32_t kEye = 0x836D8980 + 176;              // the camera whose place picks the look (+64)
constexpr uint32_t kTicks = 0x832D0C1C, kTick = 0x8216CAF8;  // game time, and how long a tick is
constexpr float kDark = 0.6f, kLightsShow = 0.5f;       // below: lamps go on; what they throw on the road is seen
constexpr uint32_t kHeadlights = 0x28EEFA9C;            // the texture HEADLIGHTS
constexpr uint32_t kLampsOn = 0x00100000, kBraking = 0x00200000;  // a draw's flags
constexpr uint32_t kTailsOn = 0x00800000;               // (ours: nothing of the game's looks at this one)
constexpr uint32_t kLampPiece = 0x40000000;             // a piece's: headlight glass
constexpr uint32_t kSeen = 22584;                       // of a car: 0 to 1
// The road one sees is up to some centimetres above the one cars drive on, from which the light's height is. So that it isn't
// cut off there, the light is this much of the way nearer to the eye: at the same place on the screen, and in front of the road.
constexpr float kNearer = 0.06f;
constexpr float kNoLight = 3, kLessLight = 1.5f;        // the ground this far off the car's plane (a bank, the sea) isn't lit

std::atomic<bool> g_lights{false}, g_cycle{false}, g_night{false};
std::atomic<float> g_lampLight{1}, g_tails{0.35f};
enum : int { kLightsOff, kLightsOn, kHighBeams };
std::atomic<int> g_mine{kLightsOff}, g_dark{-1};  // the player's lights; whether it is dark (-1: not known yet)
std::atomic<bool> g_byHand{false};                // switched since it got dark or light
constexpr float kLight = 0.66f;                   // above: it is light again
constexpr float kByDay = 0.35f;                   // what is seen by day of lights switched on by hand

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
bool Driving() { return rt::Ld32(kGameState) == 6; }
std::atomic<int> g_nets{0}, g_player{0}, g_lampsWere[8] = {}, g_tailsLit[5] = {};  // (PS_LIGHTS_TRACE)
std::atomic<int> g_litCars{0}, g_litPlayer{0}, g_noGround{0}, g_points{0};  // (Debug: this frame's)
struct Point {
  float x, y, z;
};
}  // namespace

namespace rt {
void SetCarLights(bool on) { g_lights = on; }
void SetDayCycle(bool on) { g_cycle = on; }
void SetAlwaysNight(bool on) { g_night = on; }
void SetLampLight(float times) { g_lampLight = times; }
void SetTailLights(float glow) { g_tails = glow; }
bool LightsButton() { return g_lights; }
void CycleLights() {
  if (!g_lights) return;
  const int now = (g_mine + 1) % 3;
  g_mine = now, g_byHand = true;
  PS_LOG("mods", "lights: the player's %s", now == kLightsOff ? "off" : now == kLightsOn ? "on" : "on high beam");
}
}  // namespace rt

// Each frame: as it gets dark the player's lights go on, as it gets light off, whatever they were switched to before.
static void MyLights() {
  const float sun = LdF(kSun);
  const int was = g_dark, dark = sun < kDark ? 1 : sun > kLight ? 0 : was < 0 ? 0 : was;
  if (!g_lights) g_dark = -1;
  if (!g_lights || dark == was) return;
  g_dark = dark, g_byHand = false;
  if (!dark) g_mine = kLightsOff;
  else if (g_mine == kLightsOff) g_mine = kLightsOn;
}

// ---- The light on the road ----

PPC_FUNC_IMPL(__imp__sub_82898938);
PPC_EXTERN_FUNC(sub_8290F008);  // finds the ground under a point
PPC_EXTERN_FUNC(sub_8290E278);  // its height there
PPC_EXTERN_FUNC(sub_8277ADB8);  // quads: begin
PPC_EXTERN_FUNC(sub_8277ABB8);  // the texture
PPC_EXTERN_FUNC(sub_8277A488);  // one quad
PPC_EXTERN_FUNC(sub_8277AF28);  // end
PPC_EXTERN_FUNC(sub_82760DE0);  // makes an empty quad
PPC_EXTERN_FUNC(sub_823BDB50);  // a texture by its name's hash

// A car with places of its own for its headlights (HEADLIGHT_LEFT or _RIGHT among its markers) has bluish ones, others are
// yellowish.
static bool Xenon(uint32_t car) {
  const uint32_t list = car + 1224;
  int n = 0;
  for (uint32_t node = rt::Ld32(list); node && node != list && n < 200; node = rt::Ld32(node), n++) {
    const uint32_t marker = rt::Ld32(node + 8), name = marker ? rt::Ld32(marker + 8) : 0;
    if (name == 0xA7E6EA53 || name == 0xA532FC46) return true;
  }
  return false;
}

// The ground's height every 2 m, kept: it is searched for once at each place (10 us; there are up to 400 points a frame), and
// between the places it changes evenly, so the light doesn't tip from one face of the road to the next.
namespace {
constexpr float kGrid = 2, kLayer = 3, kNoGround = -1e9f;
constexpr uint32_t kPlaces = 1 << 14, kKeep = 600, kAskAgain = 120;  // frames a height is kept, and one that wasn't there
std::atomic<uint32_t> g_session{1};
struct Place {
  int32_t x, y, layer;
  uint32_t frame, session;
  float from, height;
};
Place g_places[kPlaces];
uint32_t g_frame = 1;
struct Ground {
  float height, share;  // the share of it that is there at all
};
template <class Search>
Ground GroundAt(float px, float py, float pz, uint32_t session, const Search& search) {
  const float gx = px / kGrid, gy = py / kGrid;
  const int32_t x = int32_t(std::floor(gx)), y = int32_t(std::floor(gy)), layer = int32_t(std::floor(pz / kLayer));
  const float fx = gx - x, fy = gy - y;
  float sum = 0, share = 0;
  for (int n = 0; n < 4; n++) {
    const int32_t cx = x + (n & 1), cy = y + (n >> 1);
    const float w = (n & 1 ? fx : 1 - fx) * (n >> 1 ? fy : 1 - fy);
    if (!(w > 0)) continue;
    Place& at = g_places[(uint32_t(cx) * 73856093u ^ uint32_t(cy) * 19349663u ^ uint32_t(layer) * 83492791u) % kPlaces];
    const bool same = at.session == session && at.x == cx && at.y == cy && at.layer == layer;
    const uint32_t age = g_frame - at.frame;
    const bool good = same && std::fabs(at.height - pz) < 1.5f ? age < kKeep : same && age < kAskAgain && std::fabs(at.from - pz) < 1;
    if (!good) at = {cx, cy, layer, g_frame, session, pz, search(cx * kGrid, cy * kGrid, pz)};
    if (std::fabs(at.height - pz) < kNoLight) sum += w * at.height, share += w;
  }
  return share > 0.01f ? Ground{sum / share, share} : Ground{kNoGround, 0};
}
}  // namespace

constexpr int kRows = 17, kCols = 9;  // (the most)
constexpr float kHighFar = 60;       // high beams, in metres
static std::atomic<float> g_under{0};  // the ground under the player's car, from the car's own place
static void LightRoad(const PPCContext& at, uint8_t* base, uint32_t car, uint32_t matrix, uint32_t view, bool inside = false) {
  const uint32_t connection = rt::Ld32(car + 1092), kind = connection ? rt::Ld32(connection + 0xE44) : 99;
  if (kind > 4 || kind == 1) return;  // 0 the player, 2 a rival, 3 police, 4 traffic
  // How much of the car is seen: it comes and goes between 165 and 200 m. (The mod lights the road for cars not there yet.)
  const float seen = inside ? 1 : std::clamp(LdF(car + kSeen), 0.f, 1.f);
  if (!(seen > 0)) return;
  const float back = LdF(car + 0x370), front = LdF(car + 0x380), wide = LdF(car + 0x384);
  if (kind > 2 && back < -6) return;  // (long vehicles have none in the mod either)
  if (!(front > 0.5f && front < 20 && wide > 0.3f && wide < 5)) return;
  const uint32_t on = rt::Ld32(car + 21264), broken = rt::Ld32(car + 21268);
  if (!(on & 0x1B)) return;
  const float sun = LdF(kSun);
  const bool night = sun <= kLightsShow, high = !kind && g_mine == kHighBeams;
  if (!night && (kind || !g_byHand)) return;  // (the mod's own are by night only)
  const float strength = night ? 1 : std::max(kByDay, 1 - (sun - kLightsShow) * 2);

  PPCContext c = at;
  c.r1.u64 = at.r1.u32 - 0x400;
  rt::St32(c.r1.u32, at.r1.u32);
  const uint32_t frame = c.r1.u32, wp = frame + 0x80, pt = frame + 0xD0, quad = frame + 0x100;
  float M[16];
  for (int i = 0; i < 16; i++) M[i] = LdF(matrix + 4 * i);
  auto world = [&](Point p) {
    return Point{M[0] * p.x + M[4] * p.y + M[8] * p.z + M[12], M[1] * p.x + M[5] * p.y + M[9] * p.z + M[13], M[2] * p.x + M[6] * p.y + M[10] * p.z + M[14]};
  };
  memcpy(rt::Host(wp), rt::Host(car + 1008), 72);  // the game's own search for the ground under this car: a good start
  // Searched for in the whole world. (Not among the faces the car keeps by itself, as the game does with 8290F4B0 and
  // [car + 1216]: that moves a point into the box around the car first, so the light further off lay in the plane of the face
  // under the car, up to a metre off the road, and tipped with each new one.)
  auto search = [&](float x, float y, float z) {
    StF(pt, -y), StF(pt + 4, z), StF(pt + 8, x);
    PPCContext k = c;
    k.r3.u64 = wp, k.r4.u64 = 0, k.r5.u64 = pt, k.r6.u64 = 1;
    sub_8290F008(k, base);
    if (!rt::Ld32(wp + 64)) return kNoGround;
    k = c;
    k.r3.u64 = wp + 48, k.r4.u64 = wp, k.r5.u64 = pt;
    sub_8290E278(k, base);
    return float(k.f1.f64);
  };
  auto ground = [&](Point p) { return GroundAt(p.x, p.y, p.z, g_session, search); };
  const uint32_t camera = rt::Ld32(view + 64);
  if (!camera) return;
  const Point eye{LdF(camera + 64), LdF(camera + 68), LdF(camera + 72)};
  const float under = ground({M[12], M[13], M[14]}).height - M[14], z = (under > -1.5f ? under : 0) + 0.05f;
  if (!kind) g_under = z - 0.05f;
  const bool real = !kind && rt::NightLightsOn().beams;  // (the renderer lights what is ahead of it: PlayerBeams)
  const uint32_t quads = rt::Ld32(rt::Ld32(0x832AABA8) + 104);
  PPCContext k = c;
  k.r3.u64 = kHeadlights, k.r4.u64 = 1, k.r5.u64 = 0;
  sub_823BDB50(k, base);
  const uint32_t texture = k.r3.u32;
  if (!texture) return;
  // A net of quads from the car outwards, laid over the ground: rows away from it, columns from right to left.
  auto net = [&](int rows, int cols, float x0, float dx, float y0, float spread, float v1, uint32_t colour, float alpha, auto rowAlpha, auto colAlpha) {
    Point g[kRows][kCols];
    float lit[kRows][kCols];
    for (int i = 0; i < rows; i++)
      for (int j = 0; j < cols; j++) {
        const float x = x0 + dx * i, y = (-1 + 2.0f * j / (cols - 1)) * y0;
        // Always on the ground. (The mod leaves what is over 0.1 lower in the car's plane, so points jump as they pass that, and
        // the light hangs in the air behind a crest.)
        Point p = world({x, y + spread * x * y, z});
        const Ground there = ground(p);
        const float h = there.height, off = std::fabs(h - p.z);
        g_points++, g_noGround += off >= kNoLight;
        lit[i][j] = there.share * std::clamp((kNoLight - off) / (kNoLight - kLessLight), 0.f, 1.f);
        if (off < kNoLight) p.z = h + 0.05f;
        g[i][j] = {p.x + (eye.x - p.x) * kNearer, p.y + (eye.y - p.y) * kNearer, p.z + (eye.z - p.z) * kNearer};
      }
    k = c, k.r3.u64 = quad;
    sub_82760DE0(k, base);
    k = c, k.r3.u64 = quads, k.r4.u64 = 4, k.r5.u64 = 0;
    sub_8277ADB8(k, base);
    k = c, k.r3.u64 = quads, k.r4.u64 = texture;
    sub_8277ABB8(k, base);
    for (int i = 0; i + 1 < rows; i++)
      for (int j = 0; j + 1 < cols; j++) {
        const int I[4] = {i, i, i + 1, i + 1}, J[4] = {j, j + 1, j + 1, j};
        for (int n = 0; n < 4; n++) {
          const Point& p = g[I[n]][J[n]];
          StF(quad + 16 * n, p.x), StF(quad + 16 * n + 4, p.y), StF(quad + 16 * n + 8, p.z);
          StF(quad + 64 + 8 * n, 1 - float(J[n]) / (cols - 1)), StF(quad + 68 + 8 * n, 1 - I[n] * v1);
          const float a = rowAlpha(I[n]) * colAlpha(J[n]);
          rt::St32(quad + 128 + 4 * n, colour << 8 | uint32_t(std::min(alpha * a * a * seen * strength * lit[I[n]][J[n]], 255.f)));
        }
        k = c, k.r3.u64 = quads, k.r4.u64 = quad, k.r5.u64 = 0;
        sub_8277A488(k, base);
      }
    k = c, k.r3.u64 = quads;
    sub_8277AF28(k, base);
  };
  g_nets++, g_litCars++;
  if (!kind) g_litPlayer++;
  if (!kind) g_player = int(on << 8 | broken);
  const float l = (on & 1) && !(broken & 1), r = (on & 2) && !(broken & 2);
  if (l + r > 0 && real) {
    // (no picture of light on the road as well)
  } else if (l + r > 0 && high) {
    // Ours (the mod has none): more than twice as far, wider and brighter. Held back right before the car, where it would be white.
    net(kRows, kCols, front, kHighFar / (kRows - 1), wide, 0.6f, 1.f / (kRows - 1), Xenon(car) ? 0x8C929E : 0x969685, 240,
        [&](int i) { return std::min(1.f, 0.66f + 0.068f * i) * (1 - i / float(kRows - 1)); },
        [&](int j) { return r * (1 - j / float(kCols)) + l * j / float(kCols); });
  } else if (l + r > 0) {
    const uint32_t colour = Xenon(car) ? 0x808695 : 0x909080;
    const int rows = kind < 3 ? 10 : 5;
    net(rows, 5, front, kind < 3 ? 2.77778f : 3.75f, 0.8f * wide, 0.5f, kind < 3 ? 0.111111f : 0.25f, colour, 150,
        [&](int i) { return 1 - (i + 1) / float(rows); }, [&](int j) { return r * (1 - j / 5.f) + l * j / 5.f; });
  }
  // Behind it: lit by the lamps being on, and once more by the brakes.
  const float tl = (broken & 8) ? 0 : float((on & 1) != 0) + ((on & 8) != 0), tr = (broken & 16) ? 0 : float((on & 2) != 0) + ((on & 16) != 0);
  if (tl + tr > 0 && night)
    net(2, 3, back, -3, 1.7f * wide, 0, 1, 0xA02020, 40, [](int i) { return i ? 0.f : 0.5f; },
        [&](int j) { return tr * (1 - (j + 1) / 3.f) + tl * (j + 1) / 3.f; });
}

// Draws a car's flares (r3 the car as it is drawn, r4 the view, r6 its matrix).
static thread_local bool t_lightOnly = false, t_mineDone = false;
static bool Mine(uint32_t car) {
  const uint32_t connection = rt::Ld32(car + 1092);
  return connection && !rt::Ld32(connection + 0xE44);
}
PPC_FUNC(sub_82898938) {
  if (!t_lightOnly) return __imp__sub_82898938(ctx, base);
  t_mineDone |= Mine(ctx.r3.u32);
  LightRoad(ctx, base, ctx.r3.u32, ctx.r6.u32, ctx.r4.u32);
}

// The player's car among those there are (828A1D60's own list and tests), its matrix written to `matrix`. 0: none.
static uint32_t PlayersCar(const PPCContext& c, uint8_t* base, uint32_t matrix) {
  constexpr uint32_t kCars = 0x837CF36C;  // +4 the list, +12 how many
  const uint32_t list = rt::Ld32(kCars + 4), n = std::min(rt::Ld32(kCars + 12), 256u);
  for (uint32_t i = 0; list && i < n; i++) {
    const uint32_t it = rt::Ld32(list + 4 * i);
    if (!it || rt::Ld8(it + 96) || rt::Ld32(it + 36) != 3) continue;
    const uint32_t car = rt::Ld32(it + 64);
    if (!car || !Mine(car)) continue;
    PPCContext k = c;
    k.r3.u64 = it, k.r4.u64 = matrix;
    (PPC_LOOKUP_FUNC(base, rt::Ld32(rt::Ld32(it) + 28)))(k, base);
    return car;
  }
  return 0;
}

// The car that the camera is in (the views from the hood and the bumper) has no flares, and is left out there. Its light on the road
// is seen all the same.
static void LightFromInside(const PPCContext& at, uint8_t* base, uint32_t view) {
  PPCContext c = at;
  c.r1.u64 = at.r1.u32 - 0x100;
  rt::St32(c.r1.u32, at.r1.u32);
  const uint32_t matrix = c.r1.u32 + 0x80;
  if (const uint32_t car = PlayersCar(c, base, matrix)) LightRoad(c, base, car, matrix, view, true);
}

void rt::PlayerBeams(const PPCContext& at, uint8_t* base, gpu::night::Frame& f) {
  const int mine = g_mine;
  if (!g_lights || mine == kLightsOff) return;
  PPCContext c = at;
  c.r1.u64 = at.r1.u32 - 0x100;
  rt::St32(c.r1.u32, at.r1.u32);
  const uint32_t matrix = c.r1.u32 + 0x80, car = PlayersCar(c, base, matrix);
  if (!car) return;
  const uint32_t on = rt::Ld32(car + 21264), broken = rt::Ld32(car + 21268);
  const float l = (on & 1) && !(broken & 1), r = (on & 2) && !(broken & 2), sun = LdF(kSun);
  f.front = LdF(car + 0x380), f.wide = LdF(car + 0x384), f.under = g_under;
  if (!(l + r > 0) || !(f.front > 0.5f && f.front < 20 && f.wide > 0.3f && f.wide < 5)) return;
  if (sun > kLightsShow && !g_byHand) return;
  f.beams = mine == kHighBeams ? 2 : 1;
  f.beamStrength = (l + r) / 2 * (sun <= kLightsShow ? 1 : std::max(kByDay, 1 - (sun - kLightsShow) * 2));
  const float white[3] = {0.89f, 0.93f, 1.f}, yellow[3] = {1.f, 0.97f, 0.88f};
  memcpy(f.beamColour, Xenon(car) ? white : yellow, 12);
  for (int i = 0; i < 16; i++) f.car[i] = LdF(matrix + 4 * i);
}

// The quads are written into one of two lists while the other is drawn; this changes them over (r3 the quads). The game does so
// in each frame shortly before the cars' flares: light added with those was drawn a frame late, so it hung back from its car,
// further the faster that went, and by another distance whenever a frame took a little more or less game time. So it goes
// through the cars just before, for the light alone.
PPC_FUNC_IMPL(__imp__sub_82779828);
PPC_FUNC_IMPL(__imp__sub_828A1D60);  // draws the flares of all cars (r3 the view)
PPC_FUNC(sub_82779828) {
  constexpr uint32_t kFrame = 0x8275E45C, kView = 0x836D89F0, kLayer = 132;
  if (uint32_t(ctx.lr) == kFrame && g_lights && Driving() && (LdF(kSun) <= kLightsShow || (g_byHand && g_mine != kLightsOff))) {
    const uint32_t layer = ctx.r3.u32 + kLayer, was = rt::Ld32(layer);
    rt::St32(layer, 1);  // as it is after this: what is seen through, in the view
    PPCContext c = ctx;
    c.r1.u64 = ctx.r1.u32 - 0x100;
    rt::St32(c.r1.u32, ctx.r1.u32);
    c.r3.u64 = kView, c.r4.u64 = 0, c.r5.u64 = 0;
    g_frame++;
    t_lightOnly = true, t_mineDone = false;
    __imp__sub_828A1D60(c, base);
    t_lightOnly = false;
    if (!t_mineDone) LightFromInside(c, base, kView);
    rt::St32(layer, was);
  }
  __imp__sub_82779828(ctx, base);
}

// Light doesn't hide what is drawn after it: these quads write no depth. The mod says so in the texture (+0x35 on the PC); the
// game has no way here to draw something added, faded and without depth, so its state for them is given as a copy without it.
// (With it, one car's light cut pieces out of another's, others each frame, and what lay between it and the road was gone.)
namespace {
constexpr uint32_t kStateBytes = 80, kStateWritesDepth = 6;
thread_local bool t_light = false;  // a piece of light is being drawn
}  // namespace

// Draws a piece of a batch of quads (r3: +164 its texture).
PPC_FUNC_IMPL(__imp__sub_8274C8E8);
PPC_FUNC(sub_8274C8E8) {
  const uint32_t texture = g_lights ? rt::Ld32(ctx.r3.u32 + 164) : 0;
  t_light = texture && rt::Ld32(texture + 12) == kHeadlights;
  __imp__sub_8274C8E8(ctx, base);
  t_light = false;
}
// Sets all of a pass' states (r3 the pass: +64 its depth and blending; r4: +36 the one of those set now). Afterwards the copy is
// set in its place (82755B30: r5 0, only what differs). The next pass finds one that isn't its own there, and sets its own.
PPC_EXTERN_FUNC(sub_82755B30);
PPC_FUNC_IMPL(__imp__sub_82747CE8);
PPC_FUNC(sub_82747CE8) {
  const uint32_t pass = ctx.r3.u32, now = ctx.r4.u32;
  __imp__sub_82747CE8(ctx, base);
  if (!t_light) return;
  thread_local uint32_t copy = 0, session = 0;
  if (session != g_session) session = g_session, copy = rt::Alloc(rt::Region::Virtual, kStateBytes);
  if (!copy) return;
  memcpy(rt::Host(copy), rt::Host(rt::Ld32(rt::Ld32(pass + 64)) + 8), kStateBytes);
  rt::St8(copy + kStateWritesDepth, 0);
  PPCContext c = ctx;
  c.r3.u64 = copy, c.r4.u64 = now, c.r5.u64 = 0;
  sub_82755B30(c, base);
}

// ---- The lamps ----

// Puts what the game sends with a car each frame (r4) into the car as it is drawn: +224 which lamps are on (1, 2 the
// headlights, 4 the middle one).
PPC_FUNC_IMPL(__imp__sub_828A70B0);
PPC_FUNC(sub_828A70B0) {
  if (g_lights && Driving()) {
    // Not all at the same moment: each car has its own idea of dark, up to a tenth more or less.
    const float mine = 1 + (float((ctx.r3.u32 >> 4) * 0x9E3779B1u >> 16) - 32768) / 327670;
    const uint32_t at = ctx.r4.u32 + 224, lamps = rt::Ld32(at);
    g_lampsWere[lamps & 7]++;
    const uint32_t car = rt::Ld32(ctx.r3.u32 + 36) >= 2 ? rt::Ld32(ctx.r3.u32 + 64) : 0;  // (there once it is loaded)
    const uint32_t connection = car ? rt::Ld32(car + 1092) : 0;
    const bool player = connection && !rt::Ld32(connection + 0xE44);
    rt::St32(at, (player ? g_mine != kLightsOff : LdF(kSun) < kDark * mine) ? lamps | 7 : lamps & ~7u);
  }
  __imp__sub_828A70B0(ctx, base);
}

// Chooses the textures of a car's lamps, and what its draws are told (+21704): the brakes there, the headlights here.
PPC_FUNC_IMPL(__imp__sub_82897460);
PPC_FUNC(sub_82897460) {
  const uint32_t car = ctx.r3.u32;
  __imp__sub_82897460(ctx, base);
  const bool on = !g_lights || !Driving() || (rt::Ld32(car + 21264) & 3);
  // The tail lights, if they are to be on: not with a broken one, as the game has it for the brakes.
  const bool tails = g_lights && g_tails > 0 && Driving() && (rt::Ld32(car + 21264) & 3) && !(rt::Ld32(car + 21268) & 0x18);
  rt::St32(car + 21704, (rt::Ld32(car + 21704) & ~(kLampsOn | kTailsOn)) | (on ? kLampsOn : 0) | (tails ? kTailsOn : 0));
  if (const uint32_t connection = tails ? rt::Ld32(car + 1092) : 0) g_tailsLit[std::min(rt::Ld32(connection + 0xE44), 4u)]++;
}

// The renderer lets a car's glowing pieces glow while it brakes, and the headlights' glass always. With the lights on it is
// the lamps that count for that glass. (undercover.toml: a draw's flags and its piece; then that piece's flags as just read, and
// its glow: +12, 0 to 1.) The mod has no tail lights but the red light on the road; ours glow less than the brakes.
void UcLampFlags(PPCRegister& flags, PPCRegister& piece) {
  if (g_lights && (rt::Ld32(piece.u32 + 56) & kLampPiece)) flags.u64 = flags.u32 & ~kBraking;
}
void UcLampPiece(PPCRegister& piece, PPCRegister& flags, PPCRegister& glow) {
  if (flags.u32 & kTailsOn && !(piece.u32 & kLampPiece)) StF(glow.u32 + 12, g_tails);  // (it doesn't brake: no glow so far)
  if (g_lights && !(flags.u32 & kLampsOn)) piece.u64 = piece.u32 & ~kLampPiece;
}

// ---- The clock ----

namespace {
// The mod's looks (zone_visual_style), 80 seconds each: the plugin's own list.
const char* const kLooks[] = {"sunny6_0", "sunny4_22.5", "sunny2_45", "lessnukedsunny_90", "wet_135", "wet2_150",
                              "wet3_180", "wet_180", "sunny7_180", "sunset_180", "sunset3_180", "night_4_180",
                              "night_2_210", "night_3_240", "night_7_270", "night_1_300", "night_6_330", "night_5_360"};
constexpr int kCount = int(std::size(kLooks));
constexpr float kEach = 1440.f / kCount;
constexpr int kNameBytes = 32;
uint32_t g_names = 0;  // guest memory: 16 zero bytes (a district without anything), a pointer, the names
float g_start = 0;     // where in the day this session began
std::atomic<bool> g_first{false};
thread_local int t_look = -1;  // while the game asks which look is due
thread_local bool t_place = false;  // the same, in Always Night
constexpr double kNightAt[2] = {-1200, -1200};            // in a district with a night of its own
double g_nightAt[2] = {kNightAt[0], kNightAt[1]};         // where one was last (not its address: the world is loaded anew)

int LookNow() {
  static const char* at = getenv("PS_DAY_AT");  // (desktop: seconds into the day at the start)
  const float s = float(rt::Ld32(kTicks)) * LdF(kTick) + (at ? float(atof(at)) : g_start);
  return int(std::fmod(s, 1440.f) / kEach) % kCount;
}
}  // namespace

namespace rt {
void CarLightsReset() {
  g_session++;
  g_names = 0;
  g_mine = kLightsOff, g_dark = -1, g_byHand = false;
  g_nightAt[0] = kNightAt[0], g_nightAt[1] = kNightAt[1];
  g_start = float(std::chrono::steady_clock::now().time_since_epoch().count() / 1000 % 1440);
}
}  // namespace rt

PPC_FUNC_IMPL(__imp__sub_82880370);
PPC_FUNC_IMPL(__imp__sub_828AB120);

static std::mutex g_whereMu;
static char g_where[120] = "";  // (Debug: for WhereNow)
std::string rt::WhereNow() {
  std::lock_guard<std::mutex> l(g_whereMu);
  return g_where;
}

// Debug: each change of the look with its place and the speed it goes by, what the light does between two frames, and whether the
// lights on the road come and go.
static void Watch(uint32_t looks, const PPCContext& at, uint8_t* base) {
  static uint32_t look = 0, frames = 0, without = 0, changes = 0;
  static uint64_t frame = 0;
  static float was[4] = {-1, -1, -1, -1};
  static long cars = 0, points = 0, off = 0;
  static gpu::DipWatch player{1, 0.5f}, lit{3, 0.6f};
  frame++;
  const uint32_t eye = rt::Ld32(kEye), now = rt::Ld32(looks + 4);
  const float x = eye ? LdF(eye + 64) : 0, y = eye ? LdF(eye + 68) : 0;
  {
    std::lock_guard<std::mutex> l(g_whereMu);
    snprintf(g_where, sizeof g_where, "at %.0f %.0f, look %08X, light %.3f %.3f %.3f", x, y, now, LdF(kSun), LdF(kSun + 144), LdF(kSun + 160));
  }
  const float light[4] = {LdF(kSun), LdF(kSun + 144), LdF(kSun + 160), LdF(kSun + 292)};  // sun, ambient, scene, strength
  if (now != look) {
    PPCContext c = at;
    c.r3.u64 = looks;
    __imp__sub_828AB120(c, base);
    PS_DEBUG("mods", "look: %08X to %08X at %.0f %.0f, the change goes at %.2f; light now %.3f %.3f %.3f %.2f", look, now, x, y, c.f1.f64, light[0], light[1], light[2], light[3]);
    look = now;
  }
  for (int i = 0; i < 4; i++) {
    const float d = std::fabs(light[i] - was[i]), most = std::max({std::fabs(light[i]), std::fabs(was[i]), 0.02f});
    if (was[i] >= 0 && d > 0.15f * most && changes++ < 40)
      PS_DEBUG("mods", "light: number %d jumps from %.3f to %.3f in one frame at %.0f %.0f", i, was[i], light[i], x, y);
    was[i] = light[i];
  }
  const int mine = g_litPlayer.exchange(0), all = g_litCars.exchange(0);
  if (g_lights && light[0] <= kLightsShow) {
    static int told = 0;
    if (player.See(frame, float(mine)) && told++ < 40)
      PS_DEBUG("mods", "lights: the player's were %.0f a frame, then %.0f for %u frames, at %.0f %.0f", player.was, player.went, player.frames, x, y);
    if (lit.See(frame, float(all)) && told++ < 40)
      PS_DEBUG("mods", "lights: %.0f cars lit the road, then %.0f for %u frames, at %.0f %.0f", lit.was, lit.went, lit.frames, x, y);
    frames++, cars += all, points += g_points.exchange(0), off += g_noGround.exchange(0), without += !mine;
    if (frames == 600) {
      PS_DEBUG("mods", "lights: %.1f cars a frame, the player's missing in %u of 600; %.1f%% of the points have no ground near", cars / 600.0, without, 100.0 * off / std::max(points, 1L));
      frames = without = 0, cars = points = off = 0;
    }
  }
}

// The street lamps' light is made stronger by night only (it is there by day too, as faint), over two seconds or so.
static void LampLight() {
  static float now = 1, given = 1;
  const float to = LdF(kSun) < kDark ? g_lampLight.load() : 1.f;
  now += std::clamp(to - now, -0.06f, 0.06f);
  if (std::fabs(now - given) >= 0.25f || (now == to && now != given)) rt::SetLampStrength(given = now);
}

// Which look is due where the player is, and how far the change to it has come (r3: 831C3210).
PPC_FUNC_IMPL(__imp__sub_828AAE30);
PPC_FUNC(sub_828AAE30) {
  static std::atomic<bool> was{false};
  const bool on = g_cycle && Driving();
  if (g_cycle != was.exchange(g_cycle)) g_first = true;
  if (on) {
    if (!g_names && (g_names = rt::Alloc(rt::Region::Virtual, 32 + kCount * kNameBytes))) {
      memset(rt::Host(g_names), 0, 32 + kCount * kNameBytes);
      for (int i = 0; i < kCount; i++) strcpy(reinterpret_cast<char*>(rt::Host(g_names + 32 + i * kNameBytes)), kLooks[i]);
    }
    if (g_names) t_look = LookNow();
    static int said = -1;
    if (t_look != said) PS_LOG("mods", "day and night: %s (sun %.2f)", kLooks[said = t_look], LdF(kSun));
  }
  t_place = g_night && !on && Driving();
  const uint32_t looks = ctx.r3.u32;
  // A camera that moves over 10 m between two frames (a race's introduction, a reset) is somewhere else for the game: it shows that
  // place's look at once. The clock's is the same everywhere, but in the middle of its change the sky jumped to the end of it.
  static const bool jumps = getenv("PS_CLOCK_JUMPS") != nullptr;  // (desktop: as it was)
  static bool ran = false;
  if (const uint32_t eye = on && ran && !jumps ? rt::Ld32(kEye) : 0) {
    if (ps::LogDebug()) {
      const float x = LdF(eye + 64) - LdF(kEyeWas), y = LdF(eye + 68) - LdF(kEyeWas + 4), z = LdF(eye + 72) - LdF(kEyeWas + 8);
      if (const float far = std::sqrt(x * x + y * y + z * z); far > 10) PS_LOG("mods", "look: the camera went %.0f m between two frames; the sky stays as it was", far);
    }
    memcpy(rt::Host(kEyeWas), rt::Host(eye + 64), 12);
  } else if (on) g_first = false;  // (it is there at once)
  ran = on;
  __imp__sub_828AAE30(ctx, base);
  t_look = -1, t_place = false;
  if (Driving()) LampLight(), MyLights();
  if (ps::LogDebug() && Driving()) Watch(looks, ctx, base);
  static const bool trace = getenv("PS_LIGHTS_TRACE") != nullptr;
  if (static int n = 0; trace && ++n % 60 == 0) {
    int w[8];
    for (int i = 0; i < 8; i++) w[i] = g_lampsWere[i].exchange(0);
    PS_LOG("mods", "lights: state %u, sun %.3f, lit %d, the player's %04X, lamps as the game has them: %d %d %d %d %d %d %d %d", rt::Ld32(kGameState), LdF(kSun), g_nets.exchange(0), g_player.exchange(0), w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
    PS_LOG("mods", "lights: tail lights of the player %d, rivals %d, police %d, traffic %d", g_tailsLit[0].exchange(0), g_tailsLit[2].exchange(0), g_tailsLit[3].exchange(0), g_tailsLit[4].exchange(0));
  }
}
// The district at a place (0: none), its look's name (a pointer to the string), how fast the player goes (a change takes its
// time from that: 0 to 1), and the change's beginning (r3: +20 the seconds it takes).
PPC_FUNC_IMPL(__imp__sub_8254BB68);
PPC_FUNC(sub_8254BB68) {
  if (t_look >= 0) {
    ctx.r3.u64 = g_names;
    return;
  }
  if (!t_place) return __imp__sub_8254BB68(ctx, base);
  // Always Night: where there is no district, or one with the game's own daylight, it stays as in the last one.
  const PPCContext at = ctx;
  auto night = [&](PPCContext& c) {
    __imp__sub_8254BB68(c, base);
    if (!c.r3.u32) return false;
    PPCContext k = c;
    __imp__sub_82880370(k, base);
    const uint32_t name = rt::Ld32(k.r3.u32);
    return name && !strncmp(reinterpret_cast<const char*>(rt::Host(name)), "night", 5);
  };
  if (night(ctx)) {
    g_nightAt[0] = at.f1.f64, g_nightAt[1] = at.f2.f64;
    return;
  }
  PPCContext last = at;
  last.f1.f64 = g_nightAt[0], last.f2.f64 = g_nightAt[1];
  if (night(last)) ctx.r3.u64 = last.r3.u64;
}
PPC_FUNC(sub_82880370) {
  if (t_look < 0) return __imp__sub_82880370(ctx, base);
  rt::St32(g_names + 16, g_names + 32 + t_look * kNameBytes);
  ctx.r3.u64 = g_names + 16;
}
PPC_FUNC(sub_828AB120) {
  if (t_look < 0) return __imp__sub_828AB120(ctx, base);
  ctx.f1.f64 = 1;
}
PPC_FUNC_IMPL(__imp__sub_8288E878);
PPC_FUNC(sub_8288E878) {
  // All the time there is, so that it never stands still; but the first is quick: it was just switched on.
  if (t_look >= 0) StF(ctx.r3.u32 + 20, g_first.exchange(false) ? 3 : kEach);
  __imp__sub_8288E878(ctx, base);
}
