// Which lights there are in a frame, for the renderer (gpu/night_lights.h): the player's headlights and the street lamps.
#include "night_lights.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "../core/log.h"
#include "../gpu/night_lights.h"
#include "car_lights.h"
#include "guest_build.h"
#include "rt.h"

namespace {
constexpr uint32_t kGameState = 0x832D0D68, kSun = 0x831C3210 + 96;  // (car_lights.cpp)
constexpr uint32_t kOrange = 0xA88497A6;  // STREETLIGHTBLOOMORANGE_D (the other one is blue: 9FDC9792)
constexpr float kSeen = 170, kSeenFrom = 130;       // m: a lamp's light is there, and all of it
constexpr float kShadow = 90, kShadowFrom = 65;     // the same for its shadows
constexpr float kForget = 700;                      // lamps this far off are looked for again
constexpr float kSure = 80;                         // a post this near, in the picture, is drawn, or was knocked over:
constexpr uint32_t kGone = 45;                      // then it is dark after so many frames
constexpr float kDusk = 0.6f, kNight = 0.4f;        // the sun: lamps begin to be seen, and are

std::atomic<uint32_t> g_on{0};

float LdF(uint32_t a) {
  const uint32_t v = rt::Ld32(a);
  float f;
  memcpy(&f, &v, 4);
  return f;
}

// A lamp post's mesh of light: a cone (or two) from the lamp down to the ground, in the piece's own space.
struct Shape {
  uint32_t vertices = 0, bytes = 0, frame = 0;
  int n = 0;
  float at[4][3], height = 0, slope = 0;
};
struct Known {
  gpu::night::Lamp lamp;
  uint32_t frame;       // it was last seen in
  uint32_t missed = 0;  // frames it should have been seen in since, one after another
};
std::mutex g_mu;
std::unordered_map<uint32_t, Shape> g_shapes;
std::unordered_map<uint64_t, Known> g_lamps;  // by place
std::atomic<uint32_t> g_frame{1};

const Shape& ShapeOf(uint32_t part) {
  Shape& s = g_shapes[part];
  const uint32_t v = rt::Ld32(part + 28) & ~3u, bytes = rt::Ld32(part + 36), stride = rt::Ld32(part + 40) & 0xFF;
  if (s.vertices == v && s.bytes == bytes && g_frame - s.frame < 600) return s;
  s = Shape{v, bytes, g_frame};
  if (stride < 12 || bytes < stride * 3 || bytes > 1 << 20) return s;
  float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
  for (uint32_t i = 0; i + stride <= bytes; i += stride)
    for (int k = 0; k < 3; k++) {
      const float x = LdF(v + i + 4 * k);
      if (!(std::fabs(x) < 1000)) return s;
      lo[k] = std::min(lo[k], x), hi[k] = std::max(hi[k], x);
    }
  s.height = hi[2] - lo[2];
  const float radius = (hi[1] - lo[1]) / 2;
  if (!(s.height > 2 && radius > 1)) return s;
  s.slope = std::clamp(radius / s.height, 0.3f, 2.f);
  for (uint32_t i = 0; i + stride <= bytes; i += stride) {
    const float p[3] = {LdF(v + i), LdF(v + i + 4), LdF(v + i + 8)};
    if (p[2] < hi[2] - 0.05f * s.height) continue;
    bool known = false;
    for (int k = 0; k < s.n; k++) known |= std::hypot(p[0] - s.at[k][0], p[1] - s.at[k][1]) < 1.5f;
    if (!known && s.n < 4) memcpy(s.at[s.n++], p, 12);
  }
  return s;
}
}  // namespace

namespace rt {
void SetNightLights(const NightLights& on) { g_on = on.beams | on.beamShadows << 1 | on.lamps << 2 | on.lampShadows << 3; }
const NightLights NightLightsOn() {
  const uint32_t on = g_on;
  return {bool(on & 1), bool(on & 2), bool(on & 4), bool(on & 8)};
}
void NightLightsReset() {
  std::lock_guard<std::mutex> l(g_mu);
  g_shapes.clear(), g_lamps.clear();
}

void SeeLamp(uint32_t part, uint32_t object, uint32_t place) {
  if (!(g_on & 4) || !place) return;
  std::lock_guard<std::mutex> l(g_mu);
  const Shape& s = ShapeOf(part);
  if (!s.n) return;
  const uint32_t names = Ld32(object + 44), name = names ? Ld32(names + 12 * Ld8(part + 192)) : 0;
  float m[16];
  for (int i = 0; i < 16; i++) m[i] = LdF(place + 4 * i);
  for (int n = 0; n < s.n; n++) {
    Known k{};
    for (int i = 0; i < 3; i++) k.lamp.at[i] = s.at[n][0] * m[i] + s.at[n][1] * m[4 + i] + s.at[n][2] * m[8 + i] + m[12 + i];
    const float* at = k.lamp.at;
    if (!(std::fabs(at[0]) < 1e5f && std::fabs(at[1]) < 1e5f && std::fabs(at[2]) < 1e4f)) continue;
    k.lamp.height = s.height, k.lamp.slope = s.slope;
    // The colours of the mod's two pictures of this light.
    const float blue[3] = {0.80f, 0.92f, 1.f}, orange[3] = {1.f, 0.74f, 0.42f};
    memcpy(k.lamp.colour, name == kOrange ? orange : blue, 12);
    k.frame = g_frame;
    // (each lamp once, whichever of its meshes, near or far, it was seen by)
    g_lamps[uint64_t(uint32_t(std::lround(at[0] / 2)) & 0x1FFFFF) << 42 | uint64_t(uint32_t(std::lround(at[1] / 2)) & 0x1FFFFF) << 21 | (uint32_t(std::lround(at[2] / 4)) & 0x1FFFFF)] = k;
  }
}
}  // namespace rt

// The lamps whose light is in the picture, nearest first.
static void Lamps(gpu::night::Frame& f, const float eye[3], bool shadows) {
  using namespace gpu::night;
  const float sun = LdF(kSun), night = std::clamp((kDusk - sun) / (kDusk - kNight), 0.f, 1.f);
  if (!(night > 0)) return;
  // The picture's sides: a point is inside if w + x, w - x, w + y, w - y and w are over 0.
  float side[5][4];
  for (int i = 0; i < 4; i++) {
    const float x = f.vp[i * 4], y = f.vp[i * 4 + 1], w = f.vp[i * 4 + 3];
    side[0][i] = w + x, side[1][i] = w - x, side[2][i] = w + y, side[3][i] = w - y, side[4][i] = w;
  }
  for (auto& s : side) {
    const float l = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
    for (float& x : s) x /= l;
  }
  struct Near {
    float far;
    const Lamp* lamp;
  };
  static std::vector<Near> near;
  near.clear();
  std::lock_guard<std::mutex> l(g_mu);
  for (auto it = g_lamps.begin(); it != g_lamps.end();) {
    const Lamp& p = it->second.lamp;
    const float middle[3] = {p.at[0], p.at[1], p.at[2] - p.height * 0.6f}, reach = std::hypot(p.height * 0.6f, p.height * p.slope * 1.15f);
    const float far = std::hypot(middle[0] - eye[0], middle[1] - eye[1], middle[2] - eye[2]);
    // Its post from top to ground in the picture, but not among what the game draws.
    bool post = far < kSure && g_frame - it->second.frame > 3;
    for (auto& s : side)
      for (float down : {0.f, p.height}) post = post && p.at[0] * s[0] + p.at[1] * s[1] + (p.at[2] - down) * s[2] + s[3] > 1;
    it->second.missed = post ? it->second.missed + 1 : 0;
    if (far > kForget || it->second.missed > kGone) {
      it = g_lamps.erase(it);
      continue;
    }
    ++it;
    if (far > kSeen) continue;
    bool in = true;
    for (auto& s : side) in &= middle[0] * s[0] + middle[1] * s[1] + middle[2] * s[2] + s[3] > -reach;
    if (in) near.push_back({far, &p});
  }
  std::sort(near.begin(), near.end(), [](const Near& a, const Near& b) { return a.far < b.far; });
  // Those one too many decide how far there is light, and how far shadows: so nothing goes at once.
  const float last = near.size() > kMaxLamps ? near[kMaxLamps].far : 1e9f, lastShadow = near.size() > kMaxShadowed ? near[kMaxShadowed].far : 1e9f;
  f.lamps = int(std::min<size_t>(near.size(), kMaxLamps));
  for (int i = 0; i < f.lamps; i++) {
    const float far = near[i].far;
    f.lamp[i] = *near[i].lamp;
    f.lamp[i].fade = night * std::clamp((kSeen - far) / (kSeen - kSeenFrom), 0.f, 1.f) * std::clamp((last - far) / 15, 0.f, 1.f);
    f.lamp[i].shadow = shadows && i < kMaxShadowed ? std::clamp((kShadow - far) / (kShadow - kShadowFrom), 0.f, 1.f) * std::clamp((lastShadow - far) / 8, 0.f, 1.f) : 0;
    if (f.lamp[i].shadow > 0) f.shadowed = i + 1;
    static const float strength = getenv("PS_LAMP_K") ? float(atof(getenv("PS_LAMP_K"))) : 2.f;
    for (float& c : f.lamp[i].colour) c *= strength;
  }
}

// Makes a view's matrices (r3: +192 from the world to the screen; r4 the view: +4 which, 1 the picture; +64 its camera, that one's
// place at +64). All of the frame's draws come after it.
PPC_FUNC_IMPL(__imp__sub_823C8678);
PPC_FUNC(sub_823C8678) {
  const uint32_t out = ctx.r3.u32, view = ctx.r4.u32, camera = rt::Ld32(view + 4) == 1 ? rt::Ld32(view + 64) : 0;
  __imp__sub_823C8678(ctx, base);
  static bool was = false;
  const rt::NightLights on = rt::NightLightsOn();
  const bool any = on.beams || on.lamps;
  if (!camera || !(any || was)) return;
  was = any;  // (once more after it is switched off: a camera that stands still has the same matrix)
  gpu::night::Frame f;
  for (int i = 0; i < 16; i++) f.vp[i] = LdF(out + 192 + 4 * i);
  g_frame++;
  if (any && rt::Ld32(kGameState) == 6) {
    const float eye[3] = {LdF(camera + 64), LdF(camera + 68), LdF(camera + 72)};
    if (on.beams) rt::PlayerBeams(ctx, base, f), f.beamShadow = on.beamShadows;
    if (on.lamps) Lamps(f, eye, on.lampShadows);
  }
  gpu::night::Publish(f);
  gpu::night::SetActive(any);
}
