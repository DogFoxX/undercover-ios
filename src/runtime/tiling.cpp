// The 3D view (1280x720 at 4x MSAA) doesn't fit the console's 10 MiB of
// EDRAM, so the game has D3D draw it in strips of 256 rows ("predicated
// tiling"; the front end's 2x view in two of 368): BeginTiling gets the list
// of strips, the game draws the view once, and EndTiling plays the recorded
// commands back for each strip, with only the window offset and scissor
// changed, and resolves each into its part of the same texture. The console
// skips the draws that don't touch a strip, by screen extents its GPU writes
// back. We report every draw as covering the whole screen (EVENT_WRITE_EXT in
// gpu.cpp), so each strip drew the whole view again: while driving, 43-49% of a
// frame's draws were such repeats (until 0.1.0-5).
//
// Nothing here has that limit: a render target is a texture of any height. So
// the strips are given to D3D as one, the size of the view. (The game's 1x
// views are already one strip through the same path.) The renderers need to
// know, as they end a target where EDRAM does: gpu::g_wholeView.
#include <cstdlib>

#include "../gpu/gpu.h"
#include "rt.h"

namespace {
// Desktop comparisons: PS_STRIPS=1 keeps the console's strips.
bool KeepStrips() {
  static const bool keep = getenv("PS_STRIPS") != nullptr;
  return keep;
}

// The view the strips make up, when they are what's expected: full width,
// from the top, each starting where the last one ended.
bool WholeView(uint32_t rects, uint32_t count, uint32_t* width, uint32_t* rows, uint32_t* stripRows) {
  if (count < 2 || count > 15 || !rects) return false;
  const uint32_t w = rt::Ld32(rects + 8);
  uint32_t y = 0, tallest = 0;
  for (uint32_t i = 0; i < count; i++) {
    const uint32_t r = rects + i * 16, y0 = rt::Ld32(r + 4), y1 = rt::Ld32(r + 12);
    if (rt::Ld32(r) != 0 || rt::Ld32(r + 8) != w || y0 != y || y1 <= y0) return false;
    tallest = y1 - y0 > tallest ? y1 - y0 : tallest;
    y = y1;
  }
  if (!w || w > 4096 || y > 4096) return false;
  *width = w;
  *rows = y;
  *stripRows = tallest;
  return true;
}

// The one strip, on the guest stack in a frame of its own while D3D copies it.
struct OneStrip {
  PPCContext& ctx;
  const uint32_t sp;
  OneStrip(PPCContext& c, uint32_t w, uint32_t rows) : ctx(c), sp(c.r1.u32) {
    rt::St32(sp - 64, sp);
    rt::St32(Rect(), 0);
    rt::St32(Rect() + 4, 0);
    rt::St32(Rect() + 8, w);
    rt::St32(Rect() + 12, rows);
    ctx.r1.u64 = sp - 64;
  }
  ~OneStrip() { ctx.r1.u64 = sp; }
  uint32_t Rect() const { return sp - 32; }
};

thread_local bool t_whole = false;  // between BeginTiling and EndTiling, as one strip
thread_local uint32_t t_strips = 0, t_w = 0, t_rows = 0;  // and what the game gave
}  // namespace

// D3DDevice_BeginTiling(device, flags, count, rects, clear colour, z, stencil)
PPC_FUNC_IMPL(__imp__sub_82943E18);
PPC_FUNC(sub_82943E18) {
  uint32_t w, rows, stripRows;
  // Only from 82769A48, which draws all of the game's views. (82757638 belongs to a class that
  // picks the strips itself to resolve them, 82757BB0; it hasn't been seen to run.)
  t_whole = !KeepStrips() && uint32_t(ctx.lr) == 0x82769BF8 && WholeView(ctx.r6.u32, ctx.r5.u32, &w, &rows, &stripRows);
  if (!t_whole) {
    __imp__sub_82943E18(ctx, base);
    return;
  }
  gpu::g_wholeView.store(gpu::WholeView{uint16_t(w), uint16_t(rows), uint16_t(stripRows)});
  static int logged = 0;
  if (logged++ < 3) PS_LOG("rt", "view %ux%u: drawn once instead of in %u strips", w, rows, ctx.r5.u32);
  t_strips = ctx.r5.u32, t_w = w, t_rows = rows;
  OneStrip one(ctx, w, rows);
  ctx.r5.u64 = 1;
  ctx.r6.u64 = one.Rect();
  __imp__sub_82943E18(ctx, base);
}

// D3DDevice_BeginCommandBuffer(device, buffer, flags, tags, floats, rects, count): parts of a
// view are recorded ahead on other threads (827607F0), with the strips of the same view record.
// They have to agree with BeginTiling: an occlusion query recorded for three strips waited for
// two that were never drawn, and the game with it (at the first drive).
PPC_FUNC_IMPL(__imp__sub_8293AB58);
PPC_FUNC(sub_8293AB58) {
  uint32_t w, rows, stripRows;
  if (KeepStrips() || !(ctx.r5.u32 & 3) || !WholeView(ctx.r8.u32, ctx.r9.u32, &w, &rows, &stripRows)) {
    __imp__sub_8293AB58(ctx, base);
    return;
  }
  OneStrip one(ctx, w, rows);
  ctx.r8.u64 = one.Rect();
  ctx.r9.u64 = 1;
  __imp__sub_8293AB58(ctx, base);
}

// D3DDevice_EndTiling(device, flags, resolve rects, texture, ...)
PPC_FUNC_IMPL(__imp__sub_829441B0);
PPC_FUNC(sub_829441B0) {
  if (t_whole && ctx.r5.u32) {  // the game's: the same strips, so none given (then D3D takes BeginTiling's)
    uint32_t w, rows, stripRows;
    static bool told = false;
    if (!told && !(WholeView(ctx.r5.u32, t_strips, &w, &rows, &stripRows) && w == t_w && rows == t_rows)) {
      told = true;
      PS_LOG("rt", "view %ux%u: resolved by other rectangles than its strips", t_w, t_rows);
    }
    ctx.r5.u64 = 0;
  }
  t_whole = false;
  __imp__sub_829441B0(ctx, base);
}
