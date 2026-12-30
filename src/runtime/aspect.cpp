// Aspect Ratio "fill" (aspect.h; addresses: recomp/NOTES.md, "Picture settings and controls").
#include "aspect.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

#include "rt.h"

using namespace rt;

namespace {

std::atomic<double> g_squeeze{1};  // 16:9 / the screen's shape: < 1 when a wider screen is filled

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

// PS_ASPECT_DUMP="<s>,...": every group of 2D pieces of one frame at those seconds.
std::atomic<int> g_dump{0};
constexpr uint32_t kTextureName = 89;  // where a texture keeps its name
std::string TextureName(uint32_t tex) {
  if (!tex) return "-";
  const char* s = reinterpret_cast<const char*>(Host(tex + kTextureName));
  return std::string(s, strnlen(s, 40));
}

}  // namespace

namespace rt {

void SetAspectFill(double screenAspect) {
  const double s = screenAspect > 16.0 / 9 + 0.01 ? (16.0 / 9) / screenAspect : 1;
  g_squeeze = s;
  PS_LOG("aspect", s < 1 ? "fill: screen %.3f:1, the game's 3D views %.1f%% wider" : "16:9 (screen %.3f:1)", screenAspect, (1 / s - 1) * 100);
}

double AspectSqueeze() { return g_squeeze.load(std::memory_order_relaxed); }

bool AspectFrameDone() {
#ifndef __APPLE__
  static const char* next = getenv("PS_ASPECT_DUMP");
  static const auto t0 = std::chrono::steady_clock::now();
  if (g_dump) PS_LOG("aspect", "dump: end of the frame"), g_dump = 0;
  if (next && std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() >= atof(next)) {
    PS_LOG("aspect", "dump: the frame at %s", next);
    g_dump = 1;
    next = strchr(next, ',');
    if (next) next++;
  }
#endif
  return g_squeeze.load(std::memory_order_relaxed) < 1;
}

}  // namespace rt

// A 3D view's horizontal scale, as 823C8678 has just worked it out (f1; r29 the view, +4 its id).
// The matrices and the culling planes all come from it.
void UcProjectionScale(PPCRegister& f1, PPCRegister& r29) {
  const double s = g_squeeze.load(std::memory_order_relaxed);
  if (s >= 1) return;
  const uint32_t id = Ld32(r29.u32 + 4);
  // The players' cameras. Shadow maps, reflections and the rest keep their shape.
  if (id == 1 || id == 2 || id == 5 || id == 6) f1.f64 = double(float(f1.f64 * s));
}

// The matrix of the 2D pieces, from the console's 1280x720 pixels to the screen (+0x30: x' = x * 2/1280 - 1).
PPC_FUNC_IMPL(__imp__sub_82779580);
PPC_FUNC(sub_82779580) {
  const uint32_t batch = ctx.r3.u32;
  __imp__sub_82779580(ctx, base);
  const double s = g_squeeze.load(std::memory_order_relaxed);
  if (s >= 1) return;
  for (uint32_t a : {batch + 0x30, batch + 0x60}) StF(a, float(LdF(a) * s));
}

// A quad straight on the screen (f1 left, f2 top, f3 width, f4 height, the screen being -1 to 1). Called from the
// end of 8276EBD8 it is a video, which stays 16:9 with black at the sides; the rest covers the screen (effects).
PPC_FUNC_IMPL(__imp__sub_82770ED0);
PPC_FUNC(sub_82770ED0) {
  const double s = g_squeeze.load(std::memory_order_relaxed);
  if (s < 1 && uint32_t(ctx.lr) == 0x8276EE54) {
    ctx.f1.f64 = double(float(ctx.f1.f64 * s));
    ctx.f3.f64 = double(float(ctx.f3.f64 * s));
  }
  if (g_dump) PS_LOG("aspect", "screen quad lr %08X %.3f %.3f %.3f %.3f", uint32_t(ctx.lr), ctx.f1.f64, ctx.f2.f64, ctx.f3.f64, ctx.f4.f64);
  __imp__sub_82770ED0(ctx, base);
}

// The rear-view mirror (f1 x, f2 y, f3 width, f4 height, in fractions of the screen; a negative width mirrors it).
PPC_FUNC_IMPL(__imp__sub_82751A00);
PPC_FUNC(sub_82751A00) {
  const double s = g_squeeze.load(std::memory_order_relaxed);
  if (g_dump) PS_LOG("aspect", "mirror lr %08X %.3f %.3f %.3f %.3f", uint32_t(ctx.lr), ctx.f1.f64, ctx.f2.f64, ctx.f3.f64, ctx.f4.f64);
  if (s < 1) {
    ctx.f1.f64 = double(float(0.5 + (ctx.f1.f64 - 0.5) * s));
    ctx.f3.f64 = double(float(ctx.f3.f64 * s));
  }
  __imp__sub_82751A00(ctx, base);
}

namespace {

// Textures by name: a shade (stretched, it is still the same shade), and a tile of the career map.
bool Named(uint32_t tex, const char* name) { return memcmp(Host(tex + kTextureName), name, strlen(name)) == 0; }
bool Shade(uint32_t tex) {
  return !tex /* a plain colour */ || Named(tex, "BLACK32X32") || Named(tex, "BASEGRAD") || Named(tex, "DIALOGGRAD") || Named(tex, "CURVEFADE");
}
bool MapTile(uint32_t tex) { return tex && Named(tex, "WORLDMAP"); }

// Backgrounds and shades end at the console's 16:9 edges or a little past them, where it never shows an end. On a
// wider screen such an end is moved out until it is off the screen again. The piece: a rectangle, turned or not, in
// six corners of two triangles.
void ReachScreenEdges(uint32_t at, uint32_t step, double squeeze) {
  double x[6], y[6], cx[4], cy[4];
  int of[6], n = 0;
  for (int i = 0; i < 6; i++) {
    x[i] = LdF(at + i * step), y[i] = LdF(at + i * step + 4);
    int k = 0;
    while (k < n && (std::fabs(cx[k] - x[i]) > 0.01 || std::fabs(cy[k] - y[i]) > 0.01)) k++;
    if (k == 4) return;
    if (k == n) cx[n] = x[i], cy[n++] = y[i];
    of[i] = k;
  }
  if (n != 4) return;
  // The corners in order around the middle.
  const double mx = (cx[0] + cx[1] + cx[2] + cx[3]) / 4, my = (cy[0] + cy[1] + cy[2] + cy[3]) / 4;
  int o[4] = {0, 1, 2, 3};
  std::sort(o, o + 4, [&](int a, int b) { return std::atan2(cy[a] - my, cx[a] - mx) < std::atan2(cy[b] - my, cx[b] - mx); });
  if (std::fabs(cx[o[0]] + cx[o[2]] - 2 * mx) > 0.5 || std::fabs(cy[o[0]] + cy[o[2]] - 2 * my) > 0.5) return;
  const bool straight = std::fabs(cx[o[0]] - cx[o[1]]) < 0.01 || std::fabs(cy[o[0]] - cy[o[1]]) < 0.01;
  if (straight && !(std::min({cx[0], cx[1], cx[2], cx[3]}) <= 4 && std::max({cx[0], cx[1], cx[2], cx[3]}) >= 1276)) return;

  const double past = 640 / squeeze - 640;  // console pixels to each side
  double dx[4] = {}, dy[4] = {};
  bool moved = false;
  for (int e = 0; e < 4; e++) {
    const int a = o[e], b = o[(e + 1) & 3], back = o[(e + 3) & 3];  // the side a-b, and the corner behind a
    double ux = cx[a] - cx[back], uy = cy[a] - cy[back];
    const double deep = std::hypot(ux, uy), len = std::hypot(cx[b] - cx[a], cy[b] - cy[a]);
    if (deep < 1 || len < 1) return;
    ux /= deep, uy /= deep;  // (outwards; the corners are square)
    auto beyond = [&](double px, double py) { return (px - cx[a]) * ux + (py - cy[a]) * uy; };
    double console = -1e9, wide = -1e9;
    for (int c = 0; c < 4; c++) {
      console = std::max(console, beyond(c & 1 ? 1280 : 0, c & 2 ? 720 : 0));
      wide = std::max(wide, beyond(c & 1 ? 1280 + past : -past, c & 2 ? 720 : 0));
    }
    if (console > 4 || wide <= 0 || wide > deep / 2) continue;  // seen on the console, or not here either
    for (int c : {a, b}) dx[c] += ux * (wide + 1), dy[c] += uy * (wide + 1);
    moved = true;
  }
  if (!moved) return;
  for (int i = 0; i < 6; i++) {
    StF(at + i * step, float(x[i] + dx[of[i]]));
    StF(at + i * step + 4, float(y[i] + dy[of[i]]));
  }
}

}  // namespace

// Whether a triangle just added lies wholly outside the 2D area (+0x3FC left, +0x404 right): the game leaves such
// ones out. The career map's tiles go on past the console's edge.
PPC_FUNC_IMPL(__imp__sub_82779F28);
PPC_FUNC(sub_82779F28) {
  const uint32_t batch = ctx.r3.u32;
  const double s = g_squeeze.load(std::memory_order_relaxed);
  if (s >= 1 || LdF(batch + 0x3FC) != 0 || LdF(batch + 0x404) != 1280 || !MapTile(Ld32(batch + 0x7C))) return __imp__sub_82779F28(ctx, base);
  const float past = float(640 / s - 640);
  StF(batch + 0x3FC, -past), StF(batch + 0x404, 1280 + past);
  __imp__sub_82779F28(ctx, base);
  StF(batch + 0x3FC, 0), StF(batch + 0x404, 1280);
}

// The end of a group of 2D pieces (r3 the batch: +0x14 the corners, +0x24 the words in each, +0x70 how many).
PPC_FUNC_IMPL(__imp__sub_8277AF28);
PPC_FUNC(sub_8277AF28) {
  const uint32_t batch = ctx.r3.u32, n = Ld32(batch + 0x70), step = Ld32(batch + 0x24) * 4, at = Ld32(batch + 0x14);
  if (g_dump && *static_cast<uint8_t*>(Host(batch + 0xD4)) && n && n < 9000) {
    std::string at4;
    for (uint32_t i = 0; i < n && i < 6; i++) {
      const uint32_t v = at + i * step;
      char b[80];
      snprintf(b, sizeof b, " (%.0f %.0f %.2f|%.2f %.2f %.2f %.2f|%.2f %.2f)", LdF(v), LdF(v + 4), LdF(v + 8), LdF(v + 16), LdF(v + 20), LdF(v + 24), LdF(v + 28), step >= 40 ? LdF(v + 32) : 0.f, step >= 40 ? LdF(v + 36) : 0.f);
      at4 += b;
    }
    PS_LOG("aspect", "lr %08X %s n%u step%u e4=%u%s", uint32_t(ctx.lr), TextureName(Ld32(batch + 0x7C)).c_str(), n, step, Ld32(batch + 0xE4), at4.c_str());
  }
  const double s = g_squeeze.load(std::memory_order_relaxed);
  // (+0xD4: the group is open; the callers: the screens' pieces and the career map's black)
  const uint32_t from = uint32_t(ctx.lr);
  if (s < 1 && n == 6 && (from == 0x82869A40 || from == 0x8286E4D4) && *static_cast<uint8_t*>(Host(batch + 0xD4)) && Shade(Ld32(batch + 0x7C)))
    ReachScreenEdges(at, step, s);
  __imp__sub_8277AF28(ctx, base);
}
