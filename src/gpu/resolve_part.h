#pragma once
// A resolve into part of a larger texture: its destination base is the
// address of the part's first pixel inside that texture. Used for strips, one
// under another (predicated tiling), and for parts side by side (Undercover's
// three 1024x1024 shadow maps, near to far, in one 3072x1024 texture).
#include <cstdint>

#include "xenos.h"

namespace gpu {

struct ResolvePart {
  bool found = false;
  uint32_t col = 0, row = 0;  // pixels of the texture left of and above the part
};

// Where the part at `delta` bytes past a tiled texture's base starts, for a
// part that reaches (x1, y1) from there. Not found when the address isn't the
// corner of a 32x32 tile of the texture, or the part doesn't fit in it.
inline ResolvePart FindResolvePart(uint32_t delta, uint32_t width, uint32_t height, uint32_t bytesPerPixel, uint32_t x1,
                                   uint32_t y1) {
  if (!delta || !width || !bytesPerPixel) return {};
  const uint32_t pitch = (width + 31) & ~31u, tileBytes = 32 * 32 * bytesPerPixel;
  if (delta % tileBytes) return {};
  const uint32_t tile = delta / tileBytes, across = pitch / 32;
  ResolvePart p{true, tile % across * 32, tile / across * 32};
  uint32_t log2 = 0;
  while ((1u << log2) < bytesPerPixel) log2++;
  // (small formats interleave their tiles: only some corners are where this puts them)
  if (Tiled2D(int32_t(p.col), int32_t(p.row), pitch, log2) != delta) return {};
  if (p.col + x1 > pitch || p.row + y1 > height) return {};
  return p;
}

}  // namespace gpu
