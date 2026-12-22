// A guest index buffer as one Metal can draw with: the byte order changed,
// nothing else. Drawn with indices, a vertex shared by neighbouring triangles
// is shaded once; until 0.0.9 b6 the vertex shader fetched the index itself,
// which shaded it again for every use (1.8 times the work in a race).
#pragma once

#include <cstdint>
#include <cstring>

#include "gpu.h"

namespace gpu {

// Writes `count` indices (16 or 32 bits each, as the guest's) to `out`, the
// values xe_index (msl.cpp) reads: a 16-bit index is half of a dword swapped
// whole. False: one of them is all ones, which Metal takes as the start of a
// new strip (the guest's reset index isn't used), so draw without indices.
inline bool ConvertIndices(const Memory& mem, uint32_t base, uint32_t count, bool index32, uint32_t endian, void* out) {
  if (index32) {
    uint32_t* o = static_cast<uint32_t*>(out);
    const uint8_t* p = mem.Phys(base & ~3u);
    uint32_t ones = 0;
    for (uint32_t i = 0; i < count; i++) {
      uint32_t v;
      memcpy(&v, p + i * 4, 4);
      o[i] = v = GpuSwap32(v, endian);
      ones |= uint32_t(v == UINT32_MAX);
    }
    return !ones;
  }
  uint16_t* o = static_cast<uint16_t*>(out);
  const uint8_t* p = mem.Phys(base & ~1u);
  uint16_t ones = 0;
  if (endian <= 1) {  // each index on its own: vectorizes
    const bool swap = endian == 1;
    for (uint32_t i = 0; i < count; i++) {
      uint16_t v;
      memcpy(&v, p + i * 2, 2);
      o[i] = v = swap ? uint16_t(v << 8 | v >> 8) : v;
      ones |= uint16_t(v == 0xFFFF);
    }
    return !ones;
  }
  for (uint32_t i = 0; i < count; i++) {
    const uint32_t a = (base & ~1u) + i * 2;
    uint32_t w;
    memcpy(&w, mem.Phys(a & ~3u), 4);
    w = GpuSwap32(w, endian);
    o[i] = uint16_t((a & 2) ? w >> 16 : w);
    ones |= uint16_t(o[i] == 0xFFFF);
  }
  return !ones;
}

}  // namespace gpu
