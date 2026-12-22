// Guest texture layout and decoding (untiling, endian, format conversion).
#pragma once

#include <cstdint>
#include <vector>

#include "gpu.h"

namespace gpu {

struct FormatInfo {
  uint32_t blockW = 1, blockH = 1, bytesPerBlock = 0;  // 0 = unsupported
};
FormatInfo GetFormatInfo(uint32_t textureFormat);

// Byte XOR applied to addresses to read data stored with a GPU endian mode.
inline uint32_t EndianXor(uint32_t endian128) {
  static const uint32_t x[8] = {0, 1, 3, 2, 7, 15, 0, 0};
  return x[endian128 & 7];
}

// Byte offset of block (bx, by) of a 2D surface.
uint32_t SurfaceBlockOffset(bool tiled, uint32_t bx, uint32_t by, uint32_t pitchBlocks, uint32_t bytesPerBlock);

struct DecodedTexture {
  uint32_t width = 0, height = 0, depth = 1;
  std::vector<float> rgba;  // width * height * depth * 4, row-major (slice after slice), top level only
};

// Decodes mip level 0 of a 2D or 3D texture into RGBA floats (before the fetch
// constant's swizzle). Returns false for unsupported formats.
bool DecodeTexture(const Memory& mem, const TextureFetch& f, DecodedTexture& out);

// Copies mip level 0 as linear rows of blocks (endian swap applied), the
// layout Metal/BCn uploads expect. Returns false for unsupported formats.
bool UntileTexture(const Memory& mem, const TextureFetch& f, std::vector<uint8_t>& out, uint32_t& blocksW,
                   uint32_t& blocksH, uint32_t& bytesPerBlock);

// Mip levels (Xenos layout, as Xenia's texture_util has it). Levels 1.. are
// stored one after another from the fetch's mip address, each with a pitch
// and height from the base size rounded up to a power of two, shifted to the
// level and aligned to 32x32 blocks (linear rows to 256 bytes), 4 KB-aligned.
// With packed mips, the levels from the one whose short side is 16 texels
// share that level's storage (one 32x32-block tile), each at an offset in it.

// Levels to load for a 2D texture: 1 (the base only) unless it has a mip
// address, up to its mip_max_level and its size's last level.
uint32_t TextureMipLevels(const TextureFetch& f);

// Copies mip level `level` (1..TextureMipLevels-1) like UntileTexture: linear
// rows of blocks, endian swap applied, max(1, size >> level) texels a side.
bool UntileTextureLevel(const Memory& mem, const TextureFetch& f, uint32_t level, std::vector<uint8_t>& out,
                        uint32_t& blocksW, uint32_t& blocksH, uint32_t& bytesPerBlock);

// Bytes levels 1..levels-1 span from the mip address (0 for one level).
uint32_t TextureMipSpanBytes(const TextureFetch& f, uint32_t levels);

// Cheap content hash of those bytes, as TextureContentHash samples the base.
uint64_t TextureMipContentHash(const Memory& mem, const TextureFetch& f, uint32_t levels);

// Bytes the first mip level spans in guest memory.
uint32_t TextureSpanBytes(const TextureFetch& f);

// Cheap content hash of the first mip level (samples every 7th qword) plus
// the fetch constant; used to notice CPU updates.
uint64_t TextureContentHash(const Memory& mem, const TextureFetch& f);

// Applies the fetch constant swizzle (3 bits per component; 4 = 0, 5 = 1).
void ApplyTextureSwizzle(uint32_t swizzle, const float in[4], float out[4]);

}  // namespace gpu
