// How tall the host's render targets are made, and clears put off until the
// next pass on their target. Shared by the Metal renderer and the desktop
// probe (tests/desktop/draw_probe.cpp), which checks it against real frames.
//
// The console clears EDRAM as part of a resolve, at no cost. Done as a render
// pass of its own, a clear stored the target and the next pass loaded it again
// (until 0.0.9 b12: 26 such passes a frame in a race). Put off, it is that next
// pass's load action, or a quad at its start.
#pragma once

#include <algorithm>
#include <cstdint>

#include "gpu.h"
#include "xenos.h"

namespace gpu {

// The most rows a target can have. EDRAM holds 2048 tiles of 80x16 samples
// (40x16 at 64bpp): rows past the end of it cannot exist. A tile covers fewer
// pixels with the guest's MSAA: 80x8 at 2x, 40x8 at 4x.
inline uint32_t TargetMaxRows(uint32_t baseTile, uint32_t pitch, uint32_t format, bool depth, uint32_t msaa) {
  const bool wide = !depth && IsColorFormat64bpp(format);
  const uint32_t tileW = (msaa >= 2 ? 40u : 80u) / (wide ? 2 : 1), tileH = msaa >= 1 ? 8 : 16;
  const uint32_t tilesPerRow = std::max(1u, (pitch + tileW - 1) / tileW);
  uint32_t rows = std::max(16u, (2048 - std::min(baseTile, 2047u)) / tilesPerRow * tileH);
  // A view drawn whole instead of in strips goes past EDRAM's end.
  if (const WholeView v = g_wholeView.load(std::memory_order_relaxed); v.pitch == pitch && msaa)
    rows = std::max<uint32_t>(rows, v.rows);
  // So does a shadow map larger than the game's (Shadow Quality High, Ultra).
  if (const WholeView v = g_largeShadow.load(std::memory_order_relaxed); depth && !msaa && v.pitch && v.pitch == pitch)
    rows = std::max<uint32_t>(rows, v.rows);
  return rows;
}

// A target's rows when a pass, resolve or clear needs `need` of them and it has
// `have` (0: new). Whole blocks of 8, as resolves and their clears are, so a
// clear of what is drawn covers all of the target. (At least 720 until b12:
// the 320x180 passes loaded and stored four times what they drew.)
inline uint32_t TargetRows(uint32_t have, uint32_t need, uint32_t maxRows) {
  need = std::min(need, maxRows);  // (a scissor left wide open is 8192)
  return std::max(have, std::min(std::max(16u, (need + 7) & ~7u), maxRows));
}

// A clear of (0,0)-(cols,rows) put off until its target is next used.
struct OwedClear {
  uint32_t cols = 0, rows = 0, stencil = 0;
  float v[4] = {};  // colour; depth in v[0]
  explicit operator bool() const { return rows != 0; }
  bool Covers(uint32_t c, uint32_t r) const { return cols >= c && rows >= r; }
};

// What a new clear does to the one already owed to a target of height `height`.
enum class ClearMerge {
  kReplace,      // covers it: only the new one counts
  kKeep,         // the same clear over less of the target: nothing to add
  kSettleFirst,  // anything else: the old one has to be done
};
inline ClearMerge MergeOwedClear(const OwedClear& owed, const OwedClear& c, uint32_t height) {
  if (c.Covers(owed.cols, std::min(owed.rows, height))) return ClearMerge::kReplace;
  const bool same = owed.stencil == c.stencil && std::equal(owed.v, owed.v + 4, c.v);
  return same && owed.Covers(c.cols, c.rows) ? ClearMerge::kKeep : ClearMerge::kSettleFirst;
}

// How a pass that uses the target does the clear owed to it.
enum class OwedClearIn {
  kLoad,     // its load action: the clear and the pass both cover the whole target
  kDraw,     // a quad before its first draw: the pass holds the clear's area
  kOwnPass,  // neither: a pass of its own first
};
inline OwedClearIn PlaceOwedClear(const OwedClear& c, uint32_t width, uint32_t height, uint32_t passRows, bool canDraw) {
  // (a load action may not stop at the pass's last row)
  if (c.Covers(width, height) && passRows >= height) return OwedClearIn::kLoad;
  if (canDraw && std::min(c.rows, height) <= passRows) return OwedClearIn::kDraw;
  return OwedClearIn::kOwnPass;
}

// A draw without depth can go on in the open pass that has its colour targets
// and a depth target too (tested and written by nothing while it draws), when
// that pass has the rows it needs and the rows it would have by itself. (Until
// 0.0.9 b14 it began a pass without the depth target, and the next draw with
// depth another one: the race's colour and depth stored and loaded twice more.)
inline bool DrawsOnWithDepth(uint32_t need, uint32_t colourRows, uint32_t passRows) {
  return need <= passRows && colourRows == passRows;
}

// The other way round: a draw that writes no colour goes on in the open pass that
// has its depth target, whatever colour targets that has (its pipeline has their
// formats, and writes none of them), when the pass has the rows it needs. The game
// draws some things depth first, then colour, by turns: until 0.1.1 each turn began
// a pass, ~30 a frame, with colour and depth stored and loaded again.
inline bool DrawsOnWithColour(uint32_t need, uint32_t passRows) { return need <= passRows; }

// Whether a fence that comes inside an open pass is held until the pass ends.
// (Until 0.0.9 b15 each ended the pass, so the next draw stored and loaded its
// targets again.) Not when something waits for it, and not when the GPU has
// nothing else to do: then the work so far starts now, as it always did.
inline bool HoldsFence(bool passOpen, bool gpuBusy, bool urgent) { return passOpen && gpuBusy && !urgent; }

// Whether a resolve's clear, (x0,y0)-(x1,y1), replaces all of its target, so
// that what the pass before it drew there need not be stored.
inline bool ClearsAll(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t width, uint32_t height) {
  return x0 <= 0 && y0 <= 0 && x1 >= int32_t(width) && y1 >= int32_t(height);
}

// Whether a resolve can give its target's texture to the destination and take
// the destination's old one for the target, instead of copying: it copies all
// of a target of the destination's size, and then clears all of it, so nothing
// needs the target's pixels again. (Until 0.0.9 b25 all were copied: ~28 MB of
// reads and writes a race frame.) The renderer also checks that both textures
// are alike. Square ones are copied: cube faces, whose pixels are copied on
// into the cube as they lie in memory (see SwapRedBlue).
inline bool HandsOver(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t width, uint32_t height, uint32_t destWidth,
                      uint32_t destHeight, bool cleared) {
  return cleared && ClearsAll(x0, y0, x1, y1, width, height) && destWidth == width && destHeight == height && width != height;
}

// Resolves mostly exchange red and blue on the way to memory. A texture handed
// over still has them as they were drawn, so whatever reads it exchanges them:
// the fetch swizzle (4 times 3 bits) for such a texture.
inline uint32_t SwapRedBlue(uint32_t swizzle) {
  uint32_t out = 0;
  for (uint32_t i = 0; i < 12; i += 3) {
    const uint32_t s = (swizzle >> i) & 7;
    out |= (s == 0 ? 2u : s == 2 ? 0u : s) << i;
  }
  return out;
}

}  // namespace gpu
