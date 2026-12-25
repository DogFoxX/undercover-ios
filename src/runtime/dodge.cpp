// The camera's lean as one passes close by another car ("Dodge Effect" of Undercover Exposed). The routine is the game's own, but
// its data has it switched off (class cameradodge, Enable), so nobody saw it on the console. It adds each car's push straight to
// the camera's upward direction: the lean is there within a few frames, and gone in one as the car leaves the cone it looks at.
// Here the camera follows that push instead of taking it at once. Switched off, nothing is changed.
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "../core/log.h"
#include "guest_build.h"
#include "rt.h"

namespace {
constexpr uint32_t kSettings = 0x8377C6C4 + 4;  // the values of the record in use: +4 Enable
constexpr uint32_t kUpwards = 84;           // of the caller's stack: where the direction is
constexpr float kIn = 14, kOut = 6;         // how fast it leans and comes back (1/s, without overshoot)
struct Lean {
  uint32_t effect = 0;
  float at[3] = {}, speed[3] = {};
};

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
}  // namespace

// The effect, once a frame (r3 the effect, f1 the frame's seconds).
PPC_FUNC_IMPL(__imp__sub_82332398);
PPC_FUNC(sub_82332398) {
  static const bool raw = getenv("PS_DODGE_RAW") != nullptr, trace = getenv("PS_DODGE_TRACE") != nullptr;
  static Lean lean;
  const uint32_t effect = ctx.r3.u32, up = rt::Ld32(ctx.r1.u32 + kUpwards);
  const float dt = float(ctx.f1.f64);
  float was[3], push[3];
  for (int i = 0; i < 3; i++) was[i] = LdF(up + 4 * i);
  __imp__sub_82332398(ctx, base);
  const uint32_t settings = rt::Ld32(kSettings);
  if (!settings || !rt::Ld8(settings + 4)) {
    lean = {};
    return;
  }
  if (lean.effect != effect || !(dt >= 0 && dt < 0.25f)) lean = {}, lean.effect = effect;  // another camera, or a long wait
  float to = 0, now = 0;
  for (int i = 0; i < 3; i++) push[i] = LdF(up + 4 * i) - was[i], to += push[i] * push[i], now += lean.at[i] * lean.at[i];
  if (!std::isfinite(to)) return;
  const float rate = to > now ? kIn : kOut, e = std::exp(-rate * dt);
  for (int i = 0; i < 3; i++) {
    const float off = lean.at[i] - push[i], turn = (lean.speed[i] + rate * off) * dt;
    lean.at[i] = push[i] + (off + turn) * e;
    lean.speed[i] = (lean.speed[i] - rate * turn) * e;
    if (!raw) StF(up + 4 * i, was[i] + lean.at[i]);
  }
  if (trace && (to > 0 || now > 1e-6f)) PS_LOG("dodge", "push %.3f %.3f %.3f lean %.3f %.3f %.3f dt %.4f", push[0], push[1], push[2], lean.at[0], lean.at[1], lean.at[2], dt);
}
