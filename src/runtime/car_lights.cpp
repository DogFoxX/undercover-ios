// Undercover Exposed's lights and its clock (car_lights.h), as UndercoverExposed.asi does it on the PC.
#include "car_lights.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include "../core/log.h"
#include "ppc_config.h"
#include "ppc_recomp_shared.h"
#include "rt.h"

namespace {
constexpr uint32_t kGameState = 0x832D0D68;             // 6: driving
constexpr uint32_t kSun = 0x831C3210 + 96;              // the light of the look that is shown now: the sun's red
constexpr uint32_t kTicks = 0x832D0C1C, kTick = 0x8216CAF8;  // game time, and how long a tick is
constexpr float kDark = 0.6f, kLightsShow = 0.5f;       // below: lamps go on; what they throw on the road is seen
constexpr uint32_t kHeadlights = 0x28EEFA9C;            // the texture HEADLIGHTS
constexpr uint32_t kLampsOn = 0x00100000, kBraking = 0x00200000;  // a draw's flags
constexpr uint32_t kLampPiece = 0x40000000;             // a piece's: headlight glass

std::atomic<bool> g_lights{false}, g_cycle{false};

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
std::atomic<int> g_nets{0}, g_player{0}, g_lampsWere[8] = {};  // (PS_LIGHTS_TRACE)
struct Point {
  float x, y, z;
};
}  // namespace

namespace rt {
void SetCarLights(bool on) { g_lights = on; }
void SetDayCycle(bool on) { g_cycle = on; }
}  // namespace rt

// ---- The light on the road ----

PPC_FUNC_IMPL(__imp__sub_82898938);
PPC_EXTERN_FUNC(sub_8290F4B0);  // finds the ground under a point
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

static void LightRoad(const PPCContext& at, uint8_t* base, uint32_t car, uint32_t matrix) {
  const uint32_t connection = rt::Ld32(car + 1092), kind = connection ? rt::Ld32(connection + 0xE44) : 99;
  if (kind > 4 || kind == 1) return;  // 0 the player, 2 a rival, 3 police, 4 traffic
  const float back = LdF(car + 0x370), front = LdF(car + 0x380), wide = LdF(car + 0x384);
  if (kind > 2 && back < -6) return;  // (long vehicles have none in the mod either)
  if (!(front > 0.5f && front < 20 && wide > 0.3f && wide < 5)) return;
  const uint32_t on = rt::Ld32(car + 21264), broken = rt::Ld32(car + 21268);
  if (!(on & 0x1B)) return;

  PPCContext c = at;
  c.r1.u64 = at.r1.u32 - 0x400;
  rt::St32(c.r1.u32, at.r1.u32);
  const uint32_t frame = c.r1.u32, wp = frame + 0x80, pt = frame + 0xD0, normal = frame + 0xE0, quad = frame + 0x100;
  float M[16];
  for (int i = 0; i < 16; i++) M[i] = LdF(matrix + 4 * i);
  auto world = [&](Point p) {
    return Point{M[0] * p.x + M[4] * p.y + M[8] * p.z + M[12], M[1] * p.x + M[5] * p.y + M[9] * p.z + M[13], M[2] * p.x + M[6] * p.y + M[10] * p.z + M[14]};
  };
  memcpy(rt::Host(wp), rt::Host(car + 1008), 72);  // the game's own search for the ground under this car: a good start
  auto height = [&](Point p) {
    StF(pt, -p.y), StF(pt + 4, p.z), StF(pt + 8, p.x);
    PPCContext k = c;
    k.r3.u64 = wp, k.r4.u64 = pt, k.r5.u64 = normal, k.r6.u64 = 1, k.r7.u64 = rt::Ld32(car + 1216), k.r8.u64 = 0;
    sub_8290F4B0(k, base);
    if (!rt::Ld32(wp + 64)) return -1e9f;
    k = c;
    k.r3.u64 = wp + 48, k.r4.u64 = wp, k.r5.u64 = pt;
    sub_8290E278(k, base);
    return float(k.f1.f64);
  };
  const float under = height({M[12], M[13], M[14]}) - M[14], z = (under > -1.5f ? under : 0) + 0.05f;
  const uint32_t quads = rt::Ld32(rt::Ld32(0x832AABA8) + 104);
  PPCContext k = c;
  k.r3.u64 = kHeadlights, k.r4.u64 = 1, k.r5.u64 = 0;
  sub_823BDB50(k, base);
  const uint32_t texture = k.r3.u32;
  if (!texture) return;
  // A net of quads from the car outwards, laid over the ground: rows away from it, columns from right to left.
  auto net = [&](int rows, int cols, float x0, float dx, float y0, float spread, float v1, uint32_t colour, float alpha, auto rowAlpha, auto colAlpha) {
    Point g[10][5];
    for (int i = 0; i < rows; i++)
      for (int j = 0; j < cols; j++) {
        const float x = x0 + dx * i, y = (-1 + 2.0f * j / (cols - 1)) * y0;
        Point p = world({x, y + spread * x * y, z});
        const float h = height(p);
        if (h - p.z > -0.1f) p.z = h + 0.05f;
        g[i][j] = p;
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
          rt::St32(quad + 128 + 4 * n, colour << 8 | uint32_t(std::min(alpha * a * a, 255.f)));
        }
        k = c, k.r3.u64 = quads, k.r4.u64 = quad, k.r5.u64 = 0;
        sub_8277A488(k, base);
      }
    k = c, k.r3.u64 = quads;
    sub_8277AF28(k, base);
  };
  g_nets++;
  if (!kind) g_player = int(on << 8 | broken);
  const float l = (on & 1) && !(broken & 1), r = (on & 2) && !(broken & 2);
  if (l + r > 0) {
    const uint32_t colour = Xenon(car) ? 0x808695 : 0x909080;
    const int rows = kind < 3 ? 10 : 5;
    net(rows, 5, front, kind < 3 ? 2.77778f : 3.75f, 0.8f * wide, 0.5f, kind < 3 ? 0.111111f : 0.25f, colour, 150,
        [&](int i) { return 1 - (i + 1) / float(rows); }, [&](int j) { return r * (1 - j / 5.f) + l * j / 5.f; });
  }
  // Behind it: lit by the lamps being on, and once more by the brakes.
  const float tl = (broken & 8) ? 0 : float((on & 1) != 0) + ((on & 8) != 0), tr = (broken & 16) ? 0 : float((on & 2) != 0) + ((on & 16) != 0);
  if (tl + tr > 0)
    net(2, 3, back, -3, 1.7f * wide, 0, 1, 0xA02020, 40, [](int i) { return i ? 0.f : 0.5f; },
        [&](int j) { return tr * (1 - (j + 1) / 3.f) + tl * (j + 1) / 3.f; });
}

// Draws a car's flares (r3 the car as it is drawn, r6 its matrix).
PPC_FUNC(sub_82898938) {
  const uint32_t car = ctx.r3.u32, matrix = ctx.r6.u32;
  __imp__sub_82898938(ctx, base);
  if (g_lights && Driving() && LdF(kSun) <= kLightsShow) LightRoad(ctx, base, car, matrix);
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
    rt::St32(at, LdF(kSun) < kDark * mine ? lamps | 7 : lamps & ~7u);
  }
  __imp__sub_828A70B0(ctx, base);
}

// Chooses the textures of a car's lamps, and what its draws are told (+21704): the brakes there, the headlights here.
PPC_FUNC_IMPL(__imp__sub_82897460);
PPC_FUNC(sub_82897460) {
  const uint32_t car = ctx.r3.u32;
  __imp__sub_82897460(ctx, base);
  const bool on = !g_lights || !Driving() || (rt::Ld32(car + 21264) & 3);
  rt::St32(car + 21704, (rt::Ld32(car + 21704) & ~kLampsOn) | (on ? kLampsOn : 0));
}

// The renderer lets a car's glowing pieces glow while it brakes, and the headlights' glass always. With the lights on it is
// the lamps that count for that glass. (undercover.toml: a draw's flags and its piece; then that piece's flags as just read.)
void UcLampFlags(PPCRegister& flags, PPCRegister& piece) {
  if (g_lights && (rt::Ld32(piece.u32 + 56) & kLampPiece)) flags.u64 = flags.u32 & ~kBraking;
}
void UcLampPiece(PPCRegister& piece, PPCRegister& flags) {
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

int LookNow() {
  static const char* at = getenv("PS_DAY_AT");  // (desktop: seconds into the day at the start)
  const float s = float(rt::Ld32(kTicks)) * LdF(kTick) + (at ? float(atof(at)) : g_start);
  return int(std::fmod(s, 1440.f) / kEach) % kCount;
}
}  // namespace

namespace rt {
void CarLightsReset() {
  g_names = 0;
  g_start = float(std::chrono::steady_clock::now().time_since_epoch().count() / 1000 % 1440);
}
}  // namespace rt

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
  __imp__sub_828AAE30(ctx, base);
  t_look = -1;
  static const bool trace = getenv("PS_LIGHTS_TRACE") != nullptr;
  if (static int n = 0; trace && ++n % 60 == 0) {
    int w[8];
    for (int i = 0; i < 8; i++) w[i] = g_lampsWere[i].exchange(0);
    PS_LOG("mods", "lights: state %u, sun %.3f, lit %d, the player's %04X, lamps as the game has them: %d %d %d %d %d %d %d %d", rt::Ld32(kGameState), LdF(kSun), g_nets.exchange(0), g_player.exchange(0), w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
  }
}
// The district at a place (0: none), its look's name (a pointer to the string), how fast the player goes (a change takes its
// time from that: 0 to 1), and the change's beginning (r3: +20 the seconds it takes).
PPC_FUNC_IMPL(__imp__sub_8254BB68);
PPC_FUNC(sub_8254BB68) {
  if (t_look < 0) return __imp__sub_8254BB68(ctx, base);
  ctx.r3.u64 = g_names;
}
PPC_FUNC_IMPL(__imp__sub_82880370);
PPC_FUNC(sub_82880370) {
  if (t_look < 0) return __imp__sub_82880370(ctx, base);
  rt::St32(g_names + 16, g_names + 32 + t_look * kNameBytes);
  ctx.r3.u64 = g_names + 16;
}
PPC_FUNC_IMPL(__imp__sub_828AB120);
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
