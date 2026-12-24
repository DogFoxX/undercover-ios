// Undercover Exposed's ride heights by body kit (its PC plugin's KitRideHeightEnabled): the game lowers a car's body by its
// suspension's setting, which it works out in two places (inches): where the body is drawn, and what is drawn to the car's
// reflections and shadow with it. The mod gives some cars a height for each kit (FXAngularDeviation, a field of `ecar` the
// game itself doesn't read), added there.
#include <cstring>

#include "mods.h"
#include "rt.h"

PPC_FUNC(sub_82272150);           // a field's data: record, field, which element
PPC_FUNC_IMPL(__imp__sub_82891348);  // where a car's body is (r3)
PPC_FUNC_IMPL(__imp__sub_828A7770);

namespace {
constexpr uint32_t kHeights = 0xDC04998F;
constexpr uint32_t kKit = 4852, kRecord = 21672;  // in the car as it is drawn: which kit, its `ecar` record

bool g_on = false;
struct In {
  PPCContext* ctx;
  uint8_t* base;
};
thread_local In t_in{};

struct Inside {
  In was = t_in;
  Inside(PPCContext& ctx, uint8_t* base) { t_in = {&ctx, base}; }
  ~Inside() { t_in = was; }
};
}  // namespace

namespace rt {
void SetKitHeights(bool on) { g_on = on; }
}  // namespace rt

PPC_FUNC(sub_82891348) {
  Inside in(ctx, base);
  __imp__sub_82891348(ctx, base);
}
PPC_FUNC(sub_828A7770) {
  Inside in(ctx, base);
  __imp__sub_828A7770(ctx, base);
}

// (recomp/undercover.toml) just worked out: how much lower than stock; the car
void UcKitHeight(PPCRegister& lower, PPCRegister& car) {
  if (!g_on || !t_in.ctx || !car.u32) return;
  const uint32_t record = rt::Ld32(car.u32 + kRecord), kit = rt::Ld32(car.u32 + kKit);
  if (!record || kit > 15) return;
  PPCContext c = *t_in.ctx;
  c.r3.u64 = record, c.r4.u64 = kHeights, c.r5.u64 = kit;
  sub_82272150(c, t_in.base);
  if (!c.r3.u32) return;
  const uint32_t bits = rt::Ld32(c.r3.u32);
  float height;
  memcpy(&height, &bits, 4);
  if (height > -20 && height < 20) lower.f64 = float(lower.f64 + height);
}
