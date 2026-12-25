#pragma once
// Undercover Exposed's lights as real ones: the player's headlights and the street lamps light whatever the camera sees, and
// throw shadows. Ours, not the mod's (it lays a picture of light on the road). The game's side is runtime/night_lights.cpp.
//
// The renderer keeps the solid draws of the 3D view. Before the first one that is only laid over the picture it draws them
// once more as each light sees them (depth only), then goes over the picture: from a pixel's depth comes its place, from its
// neighbours' the way it faces, and it is made brighter by what it is, colour times light. So nothing that the camera doesn't
// see throws a shadow. The shader's sums are in NIGHT_LIGHTS_CODE, which the desktop's CPU renderer runs too.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>

#include "gpu.h"
#include "xenos.h"

namespace gpu::night {

constexpr int kMaxLamps = 12, kMaxShadowed = 4, kViews = 1 + kMaxShadowed;
constexpr int kMapSize = 1024;
constexpr float kBeamNear = 0.1f, kLampNear = 1.f, kBeamTan = 1.f;  // the maps: where they begin (m), and how wide (tangent)

struct Lamp {
  float at[3], height, slope;  // the light, in the world; how far above its pool's edge, and that one's distance for each metre down
  float colour[3];
  float fade = 1, shadow = 0;  // 0 to 1; shadow: 0 for those without a map of their own
};
// One frame's, from the game: found again by its matrix among the constants of the frame's draws.
struct Frame {
  uint32_t serial = 0;
  float vp[16];  // the view: clip[j] = sum of world[i] * vp[i * 4 + j]
  int beams = 0;  // 0 off, 1 low, 2 high
  bool beamShadow = false;
  float beamStrength = 0, car[16], front = 0, wide = 0, under = 0;  // the car: x forward, y to the side, z up, its place
  float beamColour[3];
  int lamps = 0, shadowed = 0;  // (nearest first; those with a map are the first)
  Lamp lamp[kMaxLamps];
};

namespace detail {
inline std::mutex mu;
inline Frame frames[16];
inline uint32_t serial = 0;
inline std::atomic<bool> active{false};
}  // namespace detail
// Whether the game's side gives frames at all.
inline bool Active() { return detail::active; }
inline void SetActive(bool on) { detail::active = on; }
inline void Publish(Frame f) {
  std::lock_guard<std::mutex> l(detail::mu);
  f.serial = ++detail::serial;
  detail::frames[f.serial % 16] = f;
}
// The frame whose matrix is among the vertex constants (256 * 4).
inline bool Find(const float* c, Frame& out) {
  std::lock_guard<std::mutex> l(detail::mu);
  static int last = 24;
  for (uint32_t back = 0; back < 16 && back < detail::serial; back++) {
    const Frame& f = detail::frames[(detail::serial - back) % 16];
    auto at = [&](int k) {
      for (int turned = 0; turned < 2; turned++) {
        bool same = true;
        for (int i = 0; i < 16 && same; i++) {
          const float m = turned ? f.vp[(i & 3) * 4 + (i >> 2)] : f.vp[i];
          same = std::fabs(c[k * 4 + i] - m) <= 1e-5f * (1 + std::fabs(m));
        }
        if (same) return true;
      }
      return false;
    };
    if (at(last)) return out = f, true;
  }
  const Frame& f = detail::frames[detail::serial % 16];  // (another place: looked for with the newest only)
  if (detail::serial)
    for (int k = 0; k + 4 <= 256; k++) {
      bool same = f.vp[0] != 0;
      for (int i = 0; i < 16 && same; i++) same = std::fabs(c[k * 4 + i] - f.vp[(i & 3) * 4 + (i >> 2)]) <= 1e-5f * (1 + std::fabs(f.vp[(i & 3) * 4 + (i >> 2)]));
      if (same) return last = k, out = f, true;
    }
  return false;
}

// When in the 3D view the light is due. The game records the view in parts, each of which begins with draws that write no
// colour; the last has what is laid over the picture. So: at the first such draw after as many beginnings as the frame before had.
class Moment {
 public:
  // A draw to the 3D view. True: the light goes before it.
  bool Due(const RegisterFile& r) {
    const bool colour = r[RB_COLOR_MASK] & 7, over = colour && Blended(r) && (r[RB_DEPTHCONTROL] & 6) == 2;
    if (!colour && was_) parts_++;
    was_ = colour;
    return !lit_ && over && before_ && parts_ >= before_;
  }
  bool Lit() const { return lit_; }
  void Done() { lit_ = true; }
  void FrameEnds() {
    if (parts_) before_ = parts_;
    parts_ = 0, was_ = true, lit_ = false;
  }
  static bool Blended(const RegisterFile& r) { return r[RB_BLENDCONTROL0] != 0x00010001; }
  // The picture itself (not the mirror, a reflection, a shadow map, the menus).
  static bool View(const RegisterFile& r) { return (r[RB_SURFACE_INFO] & 0x3FFF) == 1280 && ((r[RB_SURFACE_INFO] >> 16) & 3) == 2; }
  static bool Solid(const RegisterFile& r) { return (r[RB_COLOR_MASK] & 7) && !Blended(r) && (r[RB_DEPTHCONTROL] & 6) == 6; }

 private:
  uint32_t parts_ = 0, before_ = 0;
  bool was_ = true, lit_ = false;
};

// ---- What the shaders get. (Rows of four floats, as in Metal.)
struct Uniforms {
  float ndc[4];      // device x = clip x / w * [0] + [2], y: [1], [3]
  float depth[4];    // w = [0] / (depth - [1]); [2] how far there is light
  float back[3][4];  // place from the camera = clip x * [0] + clip y * [1] + w * [2]
  float say[4];      // how much stronger by the surface's colour, and what is added; [2] headlights: 0, 1, 2; [3] their strength
  float beamAt[4], beamF[4], beamS[4], beamU[4];  // from the camera; [3] of At: half the car's width; of F: shadows
  float beamColour[4];
  float count[4];  // lamps; [1] the colour target's scale; [2], [3] a pixel in device units (Metal only)
  struct {
    float at[4], colour[4];  // [3]: height, slope
    float more[4];           // fade, shadow
  } lamp[kMaxLamps];
};
// From what the vertex shaders give (device x, y, w, 1) to a light's map: clip[j] = sum of in[i] * m[i][j].
struct View {
  float m[4][4];
};

namespace detail {
inline bool Invert3(const double a[3][3], double o[3][3]) {
  const double c0 = a[1][1] * a[2][2] - a[1][2] * a[2][1], c1 = a[1][2] * a[2][0] - a[1][0] * a[2][2], c2 = a[1][0] * a[2][1] - a[1][1] * a[2][0];
  const double d = a[0][0] * c0 + a[0][1] * c1 + a[0][2] * c2;
  if (!(std::fabs(d) > 1e-20)) return false;
  o[0][0] = c0 / d, o[1][0] = c1 / d, o[2][0] = c2 / d;
  o[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / d, o[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / d, o[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / d;
  o[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / d, o[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / d, o[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / d;
  return true;
}
}  // namespace detail

// ndcScale, ndcOffset: as the vertex shaders put a point on the screen (MslSystem). views: [0] the headlights', then the lamps'.
inline bool SetUp(const Frame& f, const float ndcScale[3], const float ndcOffset[3], Uniforms& u, View views[kViews]) {
  // The camera's place is where clip x, y and w are 0; with those three alone a point's place comes out exactly (its depth says
  // the same as w, but in far fewer digits).
  double a[3][3], inv[3][3], t[3], eye[3];
  const int of[3] = {0, 1, 3};
  for (int r = 0; r < 3; r++) {
    for (int i = 0; i < 3; i++) a[r][i] = f.vp[i * 4 + of[r]];
    t[r] = f.vp[12 + of[r]];
  }
  if (!detail::Invert3(a, inv)) return false;
  for (int i = 0; i < 3; i++) eye[i] = -(inv[i][0] * t[0] + inv[i][1] * t[1] + inv[i][2] * t[2]);
  double up = 0, down = 0;
  for (int i = 0; i < 3; i++) up += double(f.vp[i * 4 + 2]) * f.vp[i * 4 + 3], down += double(f.vp[i * 4 + 3]) * f.vp[i * 4 + 3];
  if (!(down > 0) || !ndcScale[0] || !ndcScale[1]) return false;
  const double p = up / down, q = f.vp[14] - p * f.vp[15];
  u = Uniforms{};
  u.ndc[0] = ndcScale[0], u.ndc[1] = ndcScale[1], u.ndc[2] = ndcOffset[0], u.ndc[3] = ndcOffset[1];
  u.depth[0] = float(ndcScale[2] * q), u.depth[1] = float(ndcOffset[2] + ndcScale[2] * p), u.depth[2] = 220;
  for (int r = 0; r < 3; r++)
    for (int i = 0; i < 3; i++) u.back[r][i] = float(inv[i][r]);
  // A light at `at` that looks along F, S to its side and U up in its map.
  auto view = [&](const double at[3], const double S[3], const double U[3], const double F[3], double tan, double near, View& v) {
    double m[3][3];  // [row: s, u, f][clip x, y, w]
    const double* axis[3] = {S, U, F};
    double off[3];
    for (int r = 0; r < 3; r++) {
      for (int k = 0; k < 3; k++) m[r][k] = axis[r][0] * inv[0][k] + axis[r][1] * inv[1][k] + axis[r][2] * inv[2][k];
      off[r] = axis[r][0] * at[0] + axis[r][1] * at[1] + axis[r][2] * at[2];
    }
    double d[3][3];  // of device x, y, w: clip x = (x - offset * w) / scale
    for (int r = 0; r < 3; r++) {
      d[r][0] = m[r][0] / ndcScale[0], d[r][1] = m[r][1] / ndcScale[1];
      d[r][2] = m[r][2] - m[r][0] * ndcOffset[0] / ndcScale[0] - m[r][1] * ndcOffset[1] / ndcScale[1];
    }
    for (int i = 0; i < 4; i++) {
      auto in = [&](int r) { return i < 3 ? d[r][i] : -off[r]; };
      v.m[i][0] = float(in(0) / tan), v.m[i][1] = float(in(1) / tan), v.m[i][3] = float(in(2)), v.m[i][2] = float(in(2) - (i == 3 ? near : 0));
    }
  };
  u.say[0] = f.beams == 2 ? 8.f : 14.f, u.say[1] = 0.008f, u.say[2] = float(f.beams), u.say[3] = f.beamStrength;
  if (f.beams) {
    double at[3], F[3], S[3], U[3];
    const double x = f.front + 0.05, z = f.under + 0.65;
    for (int i = 0; i < 3; i++) {
      F[i] = f.car[i], S[i] = f.car[4 + i], U[i] = f.car[8 + i];
      at[i] = f.car[12 + i] + F[i] * x + U[i] * z - eye[i];
      u.beamAt[i] = float(at[i]), u.beamF[i] = float(F[i]), u.beamS[i] = float(S[i]), u.beamU[i] = float(U[i]);
      u.beamColour[i] = f.beamColour[i];
    }
    u.beamAt[3] = f.wide * 0.72f, u.beamF[3] = f.beamShadow;
    view(at, S, U, F, kBeamTan, kBeamNear, views[0]);
  }
  u.count[0] = float(f.lamps);
  for (int n = 0; n < f.lamps; n++) {
    const Lamp& l = f.lamp[n];
    double at[3];
    for (int i = 0; i < 3; i++) at[i] = l.at[i] - eye[i], u.lamp[n].at[i] = float(at[i]), u.lamp[n].colour[i] = l.colour[i];
    u.lamp[n].at[3] = l.height, u.lamp[n].colour[3] = l.slope, u.lamp[n].more[0] = l.fade, u.lamp[n].more[1] = n < f.shadowed ? l.shadow : 0;
    const double S[3] = {1, 0, 0}, U[3] = {0, 1, 0}, F[3] = {0, 0, -1};
    if (n < f.shadowed) view(at, S, U, F, l.slope * 1.2, kLampNear, views[1 + n]);
  }
  return true;
}

// ---- The shader's sums, for Metal (as text) and for the desktop (as C++, with tests/desktop/msl_shim.h).
#define NIGHT_LIGHTS_CODE                                                                                                          \
  NIGHT_LIGHTS_SHARE(                                                                                                              \
struct NlLamp { float4 at; float4 colour; float4 more; };                                                                          \
struct NlU { float4 ndc; float4 depth; float4 back[3]; float4 say; float4 beamAt; float4 beamF; float4 beamS; float4 beamU;        \
             float4 beamColour; float4 count; NlLamp lamp[12]; };                                                                  \
static inline float nl_dot(float4 a, float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }                                       \
static inline float3 nl_place(constant NlU& u, float x, float y, float depth) {                                                    \
  float w = u.depth.x / (depth - u.depth.y);                                                                                       \
  float cx = (x - u.ndc.z) / u.ndc.x * w;                                                                                          \
  float cy = (y - u.ndc.w) / u.ndc.y * w;                                                                                          \
  float4 p = u.back[0] * cx + u.back[1] * cy + u.back[2] * w;                                                                      \
  return p.xyz;                                                                                                                    \
}                                                                                                                                  \
/* How much of the light at a map's origin comes to a point: o is the point seen from there (side, up, ahead), n the way its      \
   surface faces, seen the same. Each texel is compared with how far off that surface itself is there: a road is met at so flat    \
   an angle that it would shade itself otherwise. */                                                                               \
template <typename M> static float nl_seen(thread const M& m, int which, float3 o, float3 n, float tan, float near) {              \
  const float size = 1024.0f;                                                                                                      \
  float x = (o.x / o.z / tan * 0.5f + 0.5f) * size - 0.5f;                                                                         \
  float y = (0.5f - o.y / o.z / tan * 0.5f) * size - 0.5f;                                                                         \
  float fx = floor(x);                                                                                                             \
  float fy = floor(y);                                                                                                             \
  float ax = x - fx;                                                                                                               \
  float ay = y - fy;                                                                                                               \
  float plane = n.x * o.x + n.y * o.y + n.z * o.z;                                                                                 \
  float off = 0.04f + 0.012f * o.z;                                                                                                \
  float sum = 0.0f;                                                                                                                \
  for (int j = -1; j <= 2; j++) {                                                                                                  \
    float wy = j == -1 ? 1.0f - ay : j == 2 ? ay : 1.0f;                                                                           \
    for (int i = -1; i <= 2; i++) {                                                                                                \
      float wx = i == -1 ? 1.0f - ax : i == 2 ? ax : 1.0f;                                                                         \
      float tx = fx + float(i);                                                                                                    \
      float ty = fy + float(j);                                                                                                    \
      if (tx < 0.0f || ty < 0.0f || tx >= size || ty >= size) { sum += wx * wy; continue; }                                        \
      float sx = ((tx + 0.5f) / size * 2.0f - 1.0f) * tan;                                                                         \
      float sy = (1.0f - (ty + 0.5f) / size * 2.0f) * tan;                                                                         \
      float q = n.z + n.x * sx + n.y * sy;                                                                                         \
      float e = q != 0.0f ? plane / q : o.z;                                                                                       \
      if (!(e > 0.0f)) e = o.z;                                                                                                    \
      e = clamp(e, o.z * 0.6f, o.z);                                                                                               \
      float there = near / max(1.0f - m.at(which, int(tx), int(ty)), 1e-7f);                                                       \
      if (e - off < there) sum += wx * wy;                                                                                         \
    }                                                                                                                              \
  }                                                                                                                                \
  return sum / 9.0f;                                                                                                               \
}                                                                                                                                  \
static inline float nl_soft(float a, float b, float v) { float t = clamp((v - a) / (b - a), 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); } \
/* The light at a place p (from the camera) whose surface faces n (towards the camera). */                                         \
template <typename M> static float3 nl_light(constant NlU& u, thread const M& m, float3 p, float3 n) {                             \
  float3 sum = p * 0.0f;                                                                                                           \
  if (u.say.z > 0.0f) {                                                                                                            \
    float3 d = p - u.beamAt.xyz;                                                                                                   \
    float3 o = p;                                                                                                                  \
    o.x = nl_dot(u.beamS, d);                                                                                                      \
    o.y = nl_dot(u.beamU, d);                                                                                                      \
    o.z = nl_dot(u.beamF, d);                                                                                                      \
    bool high = u.say.z > 1.5f;                                                                                                    \
    float most = high ? 144.0f : 90.0f;                                                                                            \
    if (o.z > 0.05f && o.z < most && abs(o.x) < 1.6f * o.z + 1.0f) {                                                               \
      float3 k = p;                                                                                                                \
      k.x = nl_dot(u.beamS, n);                                                                                                    \
      k.y = nl_dot(u.beamU, n);                                                                                                    \
      k.z = nl_dot(u.beamF, n);                                                                                                    \
      float e = atan2(o.y, o.z) * 57.3f;                                                                                           \
      float reach = high ? 39.6f : 18.0f;                                                                                          \
      float wide = high ? 21.0f : 17.0f;                                                                                           \
      float up = high ? (e > 0.0f ? exp(-e * e / 128.0f) : exp(-e * e / 200.0f))                                                   \
                      : (0.07f * exp(-e * e / 200.0f) + 0.93f / (1.0f + exp((e + 0.6f) * 1.6f))) * exp(-e * e / 260.0f);           \
      float light = 0.0f;                                                                                                          \
      for (int lamp = -1; lamp <= 1; lamp += 2) {                                                                                  \
        float x = o.x - float(lamp) * u.beamAt.w;                                                                                  \
        float d2 = x * x + o.y * o.y + o.z * o.z;                                                                                  \
        float far = sqrt(d2);                                                                                                      \
        float h = atan2(x, o.z) * 57.3f;                                                                                           \
        /* (on the road the angle is nearly flat: the plain cosine would leave next to nothing) */                                 \
        float facing = sqrt(abs(k.x * x + k.y * o.y + k.z * o.z) / far);                                                           \
        light += exp(-h * h / (2.0f * wide * wide)) * up / (1.0f + d2 / (reach * reach)) * clamp((most - far) / 30.0f, 0.0f, 1.0f) * facing; \
      }                                                                                                                            \
      if (light > 0.002f && u.beamF.w > 0.0f) light *= nl_seen(m, 0, o, k, 1.0f, 0.1f);                                            \
      sum += u.beamColour.xyz * (light * u.say.w * u.say.x);                                                                       \
    }                                                                                                                              \
  }                                                                                                                                \
  int lamps = int(u.count.x);                                                                                                      \
  for (int i = 0; i < lamps; i++) {                                                                                                \
    float3 d = p - u.lamp[i].at.xyz;                                                                                               \
    float down = -d.z;                                                                                                             \
    float height = u.lamp[i].at.w;                                                                                                 \
    if (down < 0.3f || down > 1.7f * height) continue;                                                                             \
    float slope = u.lamp[i].colour.w;                                                                                              \
    float aside = sqrt(d.x * d.x + d.y * d.y) / (down * slope);                                                                    \
    if (aside > 1.15f) continue;                                                                                                   \
    float d2 = d.x * d.x + d.y * d.y + d.z * d.z;                                                                                  \
    float far = sqrt(d2);                                                                                                          \
    float facing = -(n.x * d.x + n.y * d.y + n.z * d.z) / far;                                                                     \
    if (facing <= 0.0f) continue;                                                                                                  \
    float light = (1.0f - nl_soft(0.15f, 1.15f, aside)) * min(height * height / d2, 3.0f) * sqrt(facing);                          \
    light *= clamp((1.7f * height - down) / (0.4f * height), 0.0f, 1.0f) * u.lamp[i].more.x;                                       \
    float share = u.lamp[i].more.y;                                                                                                \
    if (light > 0.002f && share > 0.0f) {                                                                                          \
      float3 o = p;                                                                                                                \
      o.x = d.x;                                                                                                                   \
      o.y = d.y;                                                                                                                   \
      o.z = down;                                                                                                                  \
      float3 k = n;                                                                                                                \
      k.z = -n.z;                                                                                                                  \
      if (down > 1.0f) light *= 1.0f - share * (1.0f - nl_seen(m, 1 + i, o, k, slope * 1.2f, 1.0f));                               \
    }                                                                                                                              \
    sum += u.lamp[i].colour.xyz * light;                                                                                           \
  }                                                                                                                                \
  return sum;                                                                                                                      \
}                                                                                                                                  \
/* What becomes of a colour in that light: never past nearly white. */                                                             \
static inline float nl_put(float c, float light, float add) {                                                                      \
  return c + max(0.9f - c, 0.0f) * (1.0f - exp(-(c + add) * light));                                                               \
}                                                                                                                                  \
  )

// The Metal side's own part, after the code above.
inline const char* const kMetalHead = R"MSL(#include <metal_stdlib>
using namespace metal;
)MSL";
inline const char* const kMetalTail = R"MSL(
static_assert(sizeof(NlU) == 768, "NlU must be as gpu::night::Uniforms");
struct NlMaps {
  depth2d_array<float> map;
  float at(int which, int x, int y) const { return map.read(uint2(uint(x), uint(y)), uint(which), 0); }
};
struct NlOut { float4 pos [[position]]; };
vertex NlOut night_vs(uint id [[vertex_id]]) {
  NlOut o;
  o.pos = float4(id == 1u ? 3.0f : -1.0f, id == 2u ? 3.0f : -1.0f, 0.0f, 1.0f);
  return o;
}
// (u.count.zw: a pixel in device units)
template <typename D> static float3 nl_at(constant NlU& u, D depth, int2 q, uint s) {
  return nl_place(u, (float(q.x) + 0.5f) * u.count.z - 1.0f, 1.0f - (float(q.y) + 0.5f) * u.count.w, depth.read(uint2(q), s));
}
template <typename D> static float4 night(D depth, uint sample, float4 c, float4 pos, constant NlU& u, depth2d_array<float> map) {
  int2 size = int2(int(depth.get_width()), int(depth.get_height())), at = int2(pos.xy);
  float d = depth.read(uint2(at), sample);
  float w = u.depth.x / (d - u.depth.y);
  if (!(w > 0.0f && w < u.depth.z)) return c;
  float3 p = nl_at(u, depth, at, sample), q = nl_at(u, depth, at, 0u);
  float3 l = q - nl_at(u, depth, max(at - int2(1, 0), int2(0)), 0u), r = nl_at(u, depth, min(at + int2(1, 0), size - 1), 0u) - q;
  float3 t = q - nl_at(u, depth, max(at - int2(0, 1), int2(0)), 0u), b = nl_at(u, depth, min(at + int2(0, 1), size - 1), 0u) - q;
  float ll = dot(l, l), rr = dot(r, r), tt = dot(t, t), bb = dot(b, b);
  float3 n = cross((ll > 0.0f && ll < rr) || rr == 0.0f ? l : r, (tt > 0.0f && tt < bb) || bb == 0.0f ? t : b);
  float len = length(n);
  if (!(len > 0.0f)) return c;
  n /= len;
  if (dot(n, p) > 0.0f) n = -n;
  NlMaps m = {map};
  float3 light = nl_light(u, m, p, n);
  float k = u.count.y;  // (how the target keeps the console's colours)
  return float4(nl_put(c.x / k, light.x, u.say.y) * k, nl_put(c.y / k, light.y, u.say.y) * k, nl_put(c.z / k, light.z, u.say.y) * k, c.w);
}
struct NlMs {
  depth2d_ms<float> t;
  uint get_width() const { return t.get_width(); }
  uint get_height() const { return t.get_height(); }
  float read(uint2 p, uint s) const { return t.read(p, s); }
};
struct NlOne {
  depth2d<float> t;
  uint get_width() const { return t.get_width(); }
  uint get_height() const { return t.get_height(); }
  float read(uint2 p, uint) const { return t.read(p, 0); }
};
fragment float4 night_fs(NlOut in [[stage_in]], float4 c [[color(0)]], constant NlU& u [[buffer(0)]], depth2d<float> depth [[texture(0)]],
                         depth2d_array<float> map [[texture(1)]]) {
  return night(NlOne{depth}, 0u, c, in.pos, u, map);
}
fragment float4 night_fs_ms(NlOut in [[stage_in]], uint s [[sample_id]], float4 c [[color(0)]], constant NlU& u [[buffer(0)]],
                            depth2d_ms<float> depth [[texture(0)]], depth2d_array<float> map [[texture(1)]]) {
  return night(NlMs{depth}, s, c, in.pos, u, map);
}
)MSL";
static_assert(sizeof(Uniforms) == 768);

}  // namespace gpu::night
