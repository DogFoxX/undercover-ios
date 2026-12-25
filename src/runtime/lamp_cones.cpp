// The cones of light under Undercover Exposed's street lamps. Its World Map Patch gives a lamp post its cone as a part of the
// same piece; the game's own cones are pieces of their own.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "guest_build.h"
#include "night_lights.h"
#include "rt.h"

namespace {
constexpr uint32_t kCone = 0x170E6EBF;        // the cones' material
constexpr uint32_t kShadowPass = 0x00010000;  // of what a view draws: what casts

// D3D's device: what is still to be told the GPU (bits), and its copy of the constants.
constexpr uint32_t kVertexOwed = 0, kPixelOwed = 8, kStateOwed = 16, kVertexConstants = 1920, kPixelConstants = 6016;
constexpr uint64_t kShadersOwed = 0x001E0000;
constexpr uint32_t kEye = kPixelConstants + 32 * 16;       // the camera, seen from the piece (the cones' pixel shader)
constexpr uint32_t kNumbers = kPixelConstants + 247 * 16;  // that shader's own numbers: 1, 3, -1, 0. Its opacity is times the 3
constexpr uint32_t kNumbersOwed = 1u << 2;                 // (of the lower 32 bits: a bit for four constants)
constexpr float kStrength = 3;
constexpr float kFades = 20;  // m outside the piece's box from which on a cone is as the mod has it

thread_local uint32_t t_piece = 0;  // the lamp whose cone is being drawn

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

// Cones cast no shadow. The game asks that of an object as a whole, so with the patch they did: wide shadows on the road by day,
// which were gone as one came near, for the object's box is still the thin post's, and the shadow map around the camera leaves
// out what has its box outside.
// Puts a part on a view's list (r5 the part, r6 the object's model: [[r6]+16] parts; on the stack +84 the view's flags, +92 the
// object's place).
PPC_FUNC_IMPL(__imp__sub_82746140);
PPC_FUNC(sub_82746140) {
  // No piece of the disc has a cone beside another part, so all else is as the game has it.
  static const bool cast = getenv("PS_LAMP_CONES") != nullptr;
  const bool cone = rt::Ld32(ctx.r5.u32 + 232) == kCone;
  if (cone) rt::SeeLamp(ctx.r5.u32, ctx.r6.u32, rt::Ld32(ctx.r1.u32 + 92));
  if (cone && rt::Ld32(ctx.r1.u32 + 84) & kShadowPass && rt::Ld32(rt::Ld32(ctx.r6.u32) + 16) > 1 && !cast) return;
  __imp__sub_82746140(ctx, base);
}

// A cone fades as the camera comes to it. From inside, its walls lay over all of the sky, which got up to twice as bright under
// each lamp and was as before a few metres on.
// Draws a part (r3: +0 the part, +184 its piece: +16 how many parts, +32 and +48 its box).
PPC_FUNC_IMPL(__imp__sub_82754110);
PPC_FUNC(sub_82754110) {
  static const bool whole = getenv("PS_CONE_WHOLE") != nullptr;
  const uint32_t piece = rt::Ld32(ctx.r3.u32 + 184);
  t_piece = rt::Ld32(rt::Ld32(ctx.r3.u32) + 232) == kCone && !whole && rt::Ld32(piece + 16) > 1 ? piece : 0;
  __imp__sub_82754110(ctx, base);
  t_piece = 0;
}

// The draw itself, all its constants set (r4 the device).
PPC_EXTERN_FUNC(sub_8293E6F0);  // tells the GPU constants (r3 the device, r4 which, r5 the first's register, r6 the copy)
PPC_EXTERN_FUNC(sub_8293F848);  // the shaders, and with them their own numbers (r4 what is owed; gives what is now)
PPC_FUNC_IMPL(__imp__sub_8263B968);
PPC_FUNC(sub_8263B968) {
  if (!t_piece) return __imp__sub_8263B968(ctx, base);
  const uint32_t device = ctx.r4.u32;
  float far = 0;
  for (uint32_t i = 0; i < 12; i += 4) {
    const float eye = LdF(device + kEye + i), off = std::max({LdF(t_piece + 32 + i) - eye, eye - LdF(t_piece + 48 + i), 0.f});
    far += off * off;
  }
  const float x = std::min(std::sqrt(far) / kFades, 1.f), seen = x * x * (3 - 2 * x);
  if (seen >= 1) return __imp__sub_8263B968(ctx, base);
  // A shader's numbers are told after the constants, so what is owed goes first, in D3D's own order (8292ABF8).
  auto tell = [&](auto* what, uint64_t owed, uint32_t first, uint32_t copy) {
    PPCContext c = ctx;
    c.r1.u64 = ctx.r1.u32 - 0x100;
    rt::St32(c.r1.u32, ctx.r1.u32);
    c.r3.u64 = device, c.r4.u64 = owed, c.r5.u64 = first, c.r6.u64 = copy;
    what(c, base);
    return c.r3.u64;
  };
  if (const uint64_t owed = rt::Ld64(device + kVertexOwed)) tell(sub_8293E6F0, owed, 0x4000, device + kVertexConstants), rt::St64(device + kVertexOwed, 0);
  if (const uint64_t owed = rt::Ld64(device + kPixelOwed)) tell(sub_8293E6F0, owed, 0x4400, device + kPixelConstants), rt::St64(device + kPixelOwed, 0);
  if (const uint64_t owed = rt::Ld64(device + kStateOwed); owed & kShadersOwed) rt::St64(device + kStateOwed, tell(sub_8293F848, owed, 0, 0) & ~kShadersOwed);
  auto strength = [&](float times) {
    StF(device + kNumbers, 1), StF(device + kNumbers + 4, kStrength * times), StF(device + kNumbers + 8, -1), StF(device + kNumbers + 12, 0);
    rt::St32(device + kPixelOwed + 4, rt::Ld32(device + kPixelOwed + 4) | kNumbersOwed);
  };
  strength(seen);
  __imp__sub_8263B968(ctx, base);
  strength(1);
}
