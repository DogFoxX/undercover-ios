// The game's audio mixer's heaviest routines, done natively (0.1.3-20).
//
// The mixer ("RWAudioCore Dac") runs on the efficiency cores, and with the phone
// hot it isn't always done in time. These seven are among its heaviest routines.
// Recompiled, every operation goes through the thread's register block in memory;
// here the values stay in registers. The order of the arithmetic is the game's.
// (From ProStreet's port: the same library, compiled anew, at other addresses.)
//
// On the desktop the results are the recompiled routines' bit for bit
// (PS_CHECK_DSP=1 runs both on every call and compares). On the phone a
// multiply-add is one operation with one rounding, as on the console, so the
// last bit may differ from the recompiled ones, which round twice.
//
// What they leave in the scratch registers isn't kept, as in guest_crt.cpp.
// PS_GAME_DSP=1 runs the game's own routines instead (to compare).

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <utility>
#include <vector>

#include "../core/log.h"
#include "rt.h"

namespace {

inline float Get(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  v = __builtin_bswap32(v);
  float f;
  memcpy(&f, &v, 4);
  return f;
}
inline void Put(uint8_t* p, float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  v = __builtin_bswap32(v);
  memcpy(p, &v, 4);
}
inline uint32_t Get32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return __builtin_bswap32(v);
}
inline void Put32(uint8_t* p, uint32_t v) {
  v = __builtin_bswap32(v);
  memcpy(p, &v, 4);
}
inline uint32_t Get16(const uint8_t* p) { return uint32_t(p[0]) << 8 | p[1]; }

// fmadds: a * b + c. fnmsubs: c - a * b.
#ifdef __aarch64__
inline float Madd(float a, float b, float c) { return __builtin_fmaf(a, b, c); }
inline float Nmsub(float a, float b, float c) { return __builtin_fmaf(-a, b, c); }
#else
inline float Madd(float a, float b, float c) { return float(double(a) * double(b) + double(c)); }
inline float Nmsub(float a, float b, float c) { return float(-(double(a) * double(b) - double(c))); }
#endif

bool Env(const char* name) {
  const char* e = std::getenv(name);
  return e && *e == '1';
}
bool GameDsp() {
  static const bool on = Env("PS_GAME_DSP");
  return on;
}
bool CheckDsp() {
  static const bool on = Env("PS_CHECK_DSP");
  return on;
}

// PS_CHECK_DSP: the native routine, then the game's on the same input, and what
// each left in `out` (address, bytes). The game's result stays.
using Areas = std::initializer_list<std::pair<uint32_t, uint32_t>>;
template <class Native>
void Check(const char* name, PPCContext& ctx, uint8_t* base, PPCFunc* game, Areas out, Native native) {
  std::vector<std::vector<uint8_t>> before, ours;
  for (auto& [a, n] : out) before.emplace_back(base + a, base + a + n);
  const PPCContext saved = ctx;
  native();
  for (auto& [a, n] : out) ours.emplace_back(base + a, base + a + n);
  size_t i = 0;
  for (auto& [a, n] : out) memcpy(base + a, before[i++].data(), n);
  const auto fpscr = ctx.fpscr;
  ctx = saved;
  ctx.fpscr = fpscr;  // (what the processor is set to now)
  game(ctx, base);
  bool same = true;
  i = 0;
  for (auto& [a, n] : out) same = same && !memcmp(base + a, ours[i++].data(), n);
  static std::atomic<uint64_t> calls{0}, bad{0};
  const uint64_t c = ++calls;
  if (!same && ++bad <= 20) PS_LOG("audio", "error: native %s differs from the game's", name);
  if ((c & (c - 1)) == 0 && c >= 1024)
    PS_LOG("audio", "native %s: %llu calls compared, %llu differ", name, (unsigned long long)c, (unsigned long long)bad.load());
}

constexpr uint32_t kTiny = 0x8216C7F4;   // 1e-18, added so that a filter that fades out doesn't end in denormals
constexpr uint32_t kFrac = 0x8216C844;   // 1 / 65536 (nearly)
constexpr uint32_t kFrame = 256;

// sub_8297F6E8(filter, system): a filter of the fourth order over each channel of
// the system's current buffer, into its other one, which then becomes the current.
void Filter4(PPCContext& ctx, uint8_t* base) {
  ctx.fpscr.disableFlushMode();
  uint8_t* const s = base + ctx.r3.u32;
  uint8_t* const cur = base + (ctx.r4.u32 + 0x30000 + 12);
  uint8_t* const other = base + (ctx.r4.u32 + 0x30000 + 16);
  const uint32_t from = Get32(cur), to = Get32(other), channels = Get32(s + 40);
  const float tiny = Get(base + kTiny);
  const float b0 = Get(s), b1 = Get(s + 4), b2 = Get(s + 8), b3 = Get(s + 12), b4 = Get(s + 16);
  const float a0 = Get(s + 24), a1 = Get(s + 28), a2 = Get(s + 32), a3 = Get(s + 36);
  uint8_t* hx = s + Get16(s + 44);
  uint8_t* hy = s + Get16(s + 46);
  for (uint32_t ch = 0; ch < channels; ch++, hx += 20, hy += 20) {
    const uint8_t* in = base + (Get32(base + from + 4) + ch * Get16(base + from + 14) * 4);
    uint8_t* out = base + (Get32(base + to + 4) + ch * Get16(base + to + 14) * 4);
    float x1 = Get(hx), x2 = Get(hx + 4), x3 = Get(hx + 8), x4 = Get(hx + 12), x5 = Get(hx + 16);
    float y1 = Get(hy + 4), y2 = Get(hy + 8), y3 = Get(hy + 12), y4 = Get(hy + 16);
    for (uint32_t i = 0; i < kFrame; i++) {
      const float x = Get(in + i * 4);
      float fb = a1 * y2;
      fb = Madd(a0, y1, fb);
      fb = Madd(a2, y3, fb);
      fb = Madd(a3, y4, fb);
      float ff = b1 * x1;
      ff = Madd(b0, x, ff);
      ff = Madd(x2, b2, ff);
      ff = Madd(b3, x3, ff);
      ff = Madd(x4, b4, ff);
      const float y = (ff - fb) + tiny;
      Put(out + i * 4, y);
      x5 = x4, x4 = x3, x3 = x2, x2 = x1, x1 = x;
      y4 = y3, y3 = y2, y2 = y1, y1 = y;
    }
    Put(hx, x1), Put(hx + 4, x2), Put(hx + 8, x3), Put(hx + 12, x4), Put(hx + 16, x5);
    Put(hy + 4, y1), Put(hy + 8, y2), Put(hy + 12, y3), Put(hy + 16, y4);
  }
  Put32(other, from);
  Put32(cur, to);
}

// sub_8298B680(state, out, in, coefficients): a biquad over 256 samples.
void Biquad(PPCContext& ctx, uint8_t* base) {
  ctx.fpscr.disableFlushMode();
  uint8_t* const s = base + ctx.r3.u32;
  uint8_t* out = base + ctx.r4.u32;
  const uint8_t* in = base + ctx.r5.u32;
  const uint8_t* k = base + ctx.r6.u32;
  const float a1 = Get(k), a2 = Get(k + 4), b0 = Get(k + 8), b1 = Get(k + 12), b2 = Get(k + 16);
  const float tiny = Get(base + kTiny);
  float x1 = Get(s), x2 = Get(s + 4), y1 = Get(s + 8), y2 = Get(s + 12);
  for (uint32_t i = 0; i < kFrame; i += 8, in += 32, out += 32) {
    float x[10] = {x2, x1};
    for (int j = 0; j < 8; j++) x[j + 2] = Get(in + j * 4);  // (out may be in: all read first)
    for (int j = 0; j < 8; j++) {
      const float now = x[j + 2], p1 = x[j + 1], p2 = x[j];
      // The game's order: the first two of eight start with the newest sample.
      const float u = j == 0   ? Madd(p1, b1, Madd(p2, b2, now * b0))
                      : j == 1 ? Madd(p2, b2, Madd(p1, b1, now * b0))
                               : Madd(now, b0, Madd(p2, b2, p1 * b1));
      const float y = Nmsub(y2, a2, Nmsub(y1, a1, u + tiny));
      Put(out + j * 4, y);
      y2 = y1, y1 = y;
    }
    x1 = x[9], x2 = x[8];
  }
  Put(s, x1), Put(s + 4, x2), Put(s + 8, y1), Put(s + 12, y2);
}

// sub_8297FEE8: n samples of a one-pole filter whose input is `in` less b times
// `mod`, kept in `mem`; what is heard goes to `out`, set or (mode) added.
void OnePole(PPCContext& ctx, uint8_t* base) {
  ctx.fpscr.disableFlushMode();
  const int32_t n = ctx.r3.s32;
  const uint32_t sp = ctx.r1.u32;
  uint8_t* const mem = base + Get32(base + sp + 84);
  uint8_t* const out = base + Get32(base + sp + 92);
  const bool add = Get32(base + sp + 100) != 0;
  const uint8_t* const in = base + ctx.r9.u32;
  const uint8_t* const mod = base + ctx.r10.u32;
  const float a = float(ctx.f1.f64), b = float(ctx.f2.f64), c = float(ctx.f3.f64), d = float(ctx.f4.f64);
  float s = float(ctx.f5.f64);
  for (int32_t i = 0; i < n; i++) {
    s = Nmsub(Get(mod + i * 4 + 4), b, Nmsub(s, a, Get(in + i * 4)));
    Put(mem + i * 4, s);
    float o = Madd(Get(mod + i * 4), c, Get(mod + i * 4 + 4));
    o = add ? Madd(o, d, Get(out + i * 4)) : o * d;
    Put(out + i * 4, o);
    s = Get(mem + i * 4);
  }
}

// sub_8298B928(count, in, out, &position, &fraction, step): linear resampling.
void Resample(PPCContext& ctx, uint8_t* base) {
  ctx.fpscr.disableFlushMode();
  const uint32_t count = (ctx.r3.u32 << 2) >> 2, step = ctx.r8.u32;
  const uint8_t* const in = base + ctx.r4.u32;
  uint8_t* const out = base + ctx.r5.u32;
  uint8_t* const posAt = base + ctx.r6.u32;
  uint8_t* const fracAt = base + ctx.r7.u32;
  const float unit = Get(base + kFrac);
  uint32_t pos = Get32(posAt), frac = Get16(fracAt);
  for (uint32_t i = 0; i < count; i++) {
    const uint8_t* p = in + uint32_t(pos << 2);
    const float a = Get(p), b = Get(p + 4);
    Put(out + i * 4, Madd(b - a, float(frac) * unit, a));
    frac += step;
    pos += frac >> 16;
    frac &= 0xFFFF;
  }
  Put32(posAt, pos);
  Put32(fracAt, frac << 16);
}

// The game's own way for whole 128-byte blocks is the vector unit, where
// denormals are zero; otherwise the scalar one.
bool VectorPath(PPCContext& ctx) {
  const bool vec = !((ctx.r3.u32 | ctx.r4.u32) & 127) && !(ctx.r6.u32 & 63);
  if (vec) ctx.fpscr.enableFlushMode();
  else ctx.fpscr.disableFlushMode();
  return vec;
}

// sub_82982948(out, in, -, count, f1): out = in * gain.
void Gain(PPCContext& ctx, uint8_t* base) {
  VectorPath(ctx);
  uint8_t* const out = base + ctx.r3.u32;
  const uint8_t* const in = base + ctx.r4.u32;
  const uint32_t n = ctx.r6.u32 & 0x3FFFFFFF;
  const float g = float(ctx.f1.f64);
  for (uint32_t i = 0; i < n; i++) Put(out + i * 4, Get(in + i * 4) * g);
}

// sub_8298C580(out, in, -, count, f1): out += in * gain.
void MixAdd(PPCContext& ctx, uint8_t* base) {
  const bool vec = VectorPath(ctx);
  uint8_t* const out = base + ctx.r3.u32;
  const uint8_t* const in = base + ctx.r4.u32;
  const uint32_t n = ctx.r6.u32 & 0x3FFFFFFF;
  const float g = float(ctx.f1.f64);
#ifndef __aarch64__
  if (vec) {  // as the recompiled one: two roundings
    for (uint32_t i = 0; i < n; i++) {
      const float m = Get(in + i * 4) * g;
      Put(out + i * 4, Get(out + i * 4) + m);
    }
    return;
  }
#endif
  (void)vec;
  for (uint32_t i = 0; i < n; i++) Put(out + i * 4, Madd(Get(in + i * 4), g, Get(out + i * 4)));
}

}  // namespace

PPC_FUNC_IMPL(__imp__sub_8297F6E8);
PPC_FUNC(sub_8297F6E8) {
  if (GameDsp()) return __imp__sub_8297F6E8(ctx, base);
  if (CheckDsp()) {
    const uint32_t s = ctx.r3.u32, sys = ctx.r4.u32 + 0x30000, to = Get32(base + sys + 16), n = Get32(base + s + 40);
    return Check("sub_8297F6E8", ctx, base, __imp__sub_8297F6E8,
                 {{s + Get16(base + s + 44), n * 20}, {s + Get16(base + s + 46), n * 20}, {sys + 12, 8},
                  {Get32(base + to + 4), n ? ((n - 1) * Get16(base + to + 14) + kFrame) * 4 : 0}},
                 [&] { Filter4(ctx, base); });
  }
  Filter4(ctx, base);
}

PPC_FUNC_IMPL(__imp__sub_8298B680);
PPC_FUNC(sub_8298B680) {
  if (GameDsp()) return __imp__sub_8298B680(ctx, base);
  if (CheckDsp())
    return Check("sub_8298B680", ctx, base, __imp__sub_8298B680, {{ctx.r3.u32, 16}, {ctx.r4.u32, kFrame * 4}},
                 [&] { Biquad(ctx, base); });
  Biquad(ctx, base);
}

PPC_FUNC_IMPL(__imp__sub_8297FEE8);
PPC_FUNC(sub_8297FEE8) {
  if (GameDsp()) return __imp__sub_8297FEE8(ctx, base);
  if (CheckDsp()) {
    const uint32_t bytes = ctx.r3.s32 > 0 ? ctx.r3.u32 * 4 : 0;
    return Check("sub_8297FEE8", ctx, base, __imp__sub_8297FEE8,
                 {{Get32(base + ctx.r1.u32 + 84), bytes}, {Get32(base + ctx.r1.u32 + 92), bytes}},
                 [&] { OnePole(ctx, base); });
  }
  OnePole(ctx, base);
}

PPC_FUNC_IMPL(__imp__sub_8298B928);
PPC_FUNC(sub_8298B928) {
  if (GameDsp()) return __imp__sub_8298B928(ctx, base);
  if (CheckDsp())
    return Check("sub_8298B928", ctx, base, __imp__sub_8298B928,
                 {{ctx.r5.u32, ctx.r3.u32 * 4}, {ctx.r6.u32, 4}, {ctx.r7.u32, 4}}, [&] { Resample(ctx, base); });
  Resample(ctx, base);
}

PPC_FUNC_IMPL(__imp__sub_82982948);
PPC_FUNC(sub_82982948) {
  if (GameDsp()) return __imp__sub_82982948(ctx, base);
  if (CheckDsp())
    return Check("sub_82982948", ctx, base, __imp__sub_82982948, {{ctx.r3.u32, ctx.r6.u32 * 4}}, [&] { Gain(ctx, base); });
  Gain(ctx, base);
}

PPC_FUNC_IMPL(__imp__sub_8298C580);
PPC_FUNC(sub_8298C580) {
  if (GameDsp()) return __imp__sub_8298C580(ctx, base);
  if (CheckDsp())
    return Check("sub_8298C580", ctx, base, __imp__sub_8298C580, {{ctx.r3.u32, ctx.r6.u32 * 4}}, [&] { MixAdd(ctx, base); });
  MixAdd(ctx, base);
}

// sub_82E4F208(dest, source, length): the 360 library's memcpy for the vector
// unit; returns dest. Areas that overlap still go through the game's.
PPC_FUNC_IMPL(__imp__sub_82E4F208);
PPC_FUNC(sub_82E4F208) {
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32;
  if (GameDsp() || (dst < src ? src - dst : dst - src) < n) return __imp__sub_82E4F208(ctx, base);
  if (CheckDsp())
    return Check("sub_82E4F208", ctx, base, __imp__sub_82E4F208, {{dst, n}}, [&] { memcpy(base + dst, base + src, n); });
  if (n) memcpy(base + dst, base + src, n);
}
