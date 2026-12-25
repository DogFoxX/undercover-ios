// Motion Blur (boot.h) and Shadow Quality's Off (shadow.h): both are questions the game asks
// itself each frame (addresses: recomp/NOTES.md, "Picture settings and controls"). The sizes of
// the shadow maps and the car's reflections are the renderer's (gpu.h, MetalOptions).
#include <atomic>
#include <cstdlib>
#include <cstring>

#include "boot.h"
#include "prostreet.h"
#include "rt.h"
#include "shadow.h"

namespace {

std::atomic<bool> g_motionBlur{true}, g_shadows{true};
constexpr uint32_t kDrawShadows = 0x830E696A;  // a byte of the game's: are the shadow maps drawn into

#ifndef __APPLE__
// Desktop: PS_MOTION_BLUR=0; PS_SHADOWS=0, or 0,<n>: back on from the nth frame that asks.
void ReadSwitches() {
  static const bool read = [] {
    if (const char* s = getenv("PS_MOTION_BLUR")) g_motionBlur = atoi(s) != 0;
    if (const char* s = getenv("PS_SHADOWS")) g_shadows = atoi(s) != 0;
    return true;
  }();
  (void)read;
}
#else
void ReadSwitches() {}
#endif

}  // namespace

namespace rt {
void SetMotionBlur(bool enabled) { g_motionBlur.store(enabled, std::memory_order_relaxed); }
void SetShadows(bool drawn) { g_shadows.store(drawn, std::memory_order_relaxed); }
}  // namespace rt

// Whether the picture is blurred now (r3). The routine that draws the blur asks at 8275CF50; without
// it that one goes on as it does for a slow car. Anyone else gets the game's own answer.
// How strong it is goes by the camera's speed, in ProStreet's program (822836B8) by the same sum, but there from 10 to
// 130 m/s and here from 40 to 140 mph (+108, +112 of its settings): with ProStreet's camera views it is ProStreet's.
PPC_FUNC_IMPL(__imp__sub_82751238);
PPC_FUNC(sub_82751238) {
  const bool toDraw = uint32_t(ctx.lr) == 0x8275CF54;
  if (rt::ProStreetViews()) {
    const uint32_t from = ctx.r3.u32 + 108, to = ctx.r3.u32 + 112, was[2] = {rt::Ld32(from), rt::Ld32(to)};
    rt::St32(from, 0x41B2F5C3), rt::St32(to, 0x439167AE);  // 22.37 and 290.81 mph
    __imp__sub_82751238(ctx, base);
    rt::St32(from, was[0]), rt::St32(to, was[1]);
  } else {
    __imp__sub_82751238(ctx, base);
  }
  ReadSwitches();
  if (toDraw && !g_motionBlur.load(std::memory_order_relaxed)) ctx.r3.u64 = 0;
}

// Draws the shadow maps, each frame. With the game's own switch off it empties them and draws no
// object into them, so nothing is in shadow.
PPC_FUNC_IMPL(__imp__sub_8275EBE0);
PPC_FUNC(sub_8275EBE0) {
  static std::atomic<bool> ours{false};  // (the switch is off because we put it there)
  ReadSwitches();
  uint8_t* drawn = static_cast<uint8_t*>(rt::Host(kDrawShadows));
#ifndef __APPLE__
  static int frames = 0;
  static const char* again = getenv("PS_SHADOWS") ? strchr(getenv("PS_SHADOWS"), ',') : nullptr;
  if (again && ++frames == atoi(again + 1)) {
    PS_LOG("gpu", "shadows back on");
    g_shadows = true;
  }
#endif
  if (!g_shadows.load(std::memory_order_relaxed)) {
    if (*drawn) *drawn = 0, ours = true;
  } else if (ours.exchange(false)) {
    *drawn = 1;
  }
  __imp__sub_8275EBE0(ctx, base);
}
