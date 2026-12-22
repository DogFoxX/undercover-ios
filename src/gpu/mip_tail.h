// Extended Mipmaps (Display tab): the mip levels a texture doesn't have, below
// its last one down to 1x1, made on the CPU from that level.
//
// The game's textures stop at 32 to 256 texels (their fetch constants'
// mip_max_level; a desktop race: 447 of 447), so farther away the GPU has no
// smaller level to pick and fine detail (fences, rails, road markings)
// shimmers. The console does the same. Most of them are DXT, for which the GPU
// can't make mips: each level is decoded, averaged 2x2 and encoded again with
// a simple encoder (each block's endpoints from its range of colours).
#pragma once

#include <cstdint>
#include <vector>

namespace gpu {

// What a level is made of. The 8-bit ones are any order of unsigned channels.
enum class TailFormat : uint8_t { kBc1, kBc2, kBc3, kBc4, kBc5, kU8x1, kU8x2, kU8x4 };

struct TailLevel {
  uint32_t width = 0, height = 0;  // texels
  uint32_t rowBytes = 0;           // a row of 4x4 blocks (of texels for the 8-bit formats)
  std::vector<uint8_t> data;
};

// `last`: the texture's last level, width x height texels, as linear rows of
// blocks (as UntileTextureLevel gives them). Fills `out` with the levels after
// it, each half the size (at least 1 a side), down to 1x1.
void MakeMipTail(TailFormat format, uint32_t width, uint32_t height, const uint8_t* last, std::vector<TailLevel>& out);

}  // namespace gpu
