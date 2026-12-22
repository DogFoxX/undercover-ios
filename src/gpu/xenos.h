// Xenos (Xbox 360 GPU) definitions shared by the shader decoder, the CPU
// reference renderer and the Metal backend. Layouts: docs/XENOS_REFERENCE.md.
#pragma once

#include <cstdint>
#include <cstring>

namespace gpu {

// ---- registers (dword index)
enum Reg : uint32_t {
  RB_SURFACE_INFO = 0x2000,
  RB_COLOR_INFO = 0x2001,
  RB_DEPTH_INFO = 0x2002,
  RB_COLOR1_INFO = 0x2003,
  PA_SC_SCREEN_SCISSOR_TL = 0x200E,
  PA_SC_SCREEN_SCISSOR_BR = 0x200F,
  PA_SC_WINDOW_OFFSET = 0x2080,
  PA_SC_WINDOW_SCISSOR_TL = 0x2081,
  PA_SC_WINDOW_SCISSOR_BR = 0x2082,
  VGT_MAX_VTX_INDX = 0x2100,
  VGT_MIN_VTX_INDX = 0x2101,
  VGT_INDX_OFFSET = 0x2102,
  VGT_MULTI_PRIM_IB_RESET_INDX = 0x2103,
  RB_COLOR_MASK = 0x2104,
  RB_BLEND_RED = 0x2105,
  RB_STENCILREFMASK = 0x210D,
  RB_ALPHA_REF = 0x210E,
  PA_CL_VPORT_XSCALE = 0x210F,
  PA_CL_VPORT_XOFFSET = 0x2110,
  PA_CL_VPORT_YSCALE = 0x2111,
  PA_CL_VPORT_YOFFSET = 0x2112,
  PA_CL_VPORT_ZSCALE = 0x2113,
  PA_CL_VPORT_ZOFFSET = 0x2114,
  SQ_PROGRAM_CNTL = 0x2180,
  SQ_CONTEXT_MISC = 0x2181,
  SQ_INTERPOLATOR_CNTL = 0x2182,
  VGT_DMA_BASE = 0x21FA,
  VGT_DMA_SIZE = 0x21FB,
  VGT_DRAW_INITIATOR = 0x21FC,
  RB_DEPTHCONTROL = 0x2200,
  RB_BLENDCONTROL0 = 0x2201,
  RB_COLORCONTROL = 0x2202,
  PA_CL_CLIP_CNTL = 0x2204,
  PA_SU_SC_MODE_CNTL = 0x2205,
  PA_CL_VTE_CNTL = 0x2206,
  RB_MODECONTROL = 0x2208,
  RB_BLENDCONTROL1 = 0x2209,
  PA_SU_VTX_CNTL = 0x2302,
  RB_COPY_CONTROL = 0x2318,
  RB_COPY_DEST_BASE = 0x2319,
  RB_COPY_DEST_PITCH = 0x231A,
  RB_COPY_DEST_INFO = 0x231B,
  RB_DEPTH_CLEAR = 0x231D,
  RB_COLOR_CLEAR = 0x231E,
  RB_COLOR_CLEAR_LO = 0x231F,
  SHADER_CONSTANT_000_X = 0x4000,
  SHADER_CONSTANT_FETCH_00_0 = 0x4800,
  SHADER_CONSTANT_BOOL_000_031 = 0x4900,
  SHADER_CONSTANT_LOOP_00 = 0x4908,
};

enum class PrimitiveType : uint32_t {
  kNone = 0,
  kPointList = 1,
  kLineList = 2,
  kLineStrip = 3,
  kTriangleList = 4,
  kTriangleFan = 5,
  kTriangleStrip = 6,
  kRectangleList = 8,
  kLineLoop = 12,
  kQuadList = 13,
  kQuadStrip = 14,
  kPolygon = 15,
};

enum class EdramMode : uint32_t { kNop = 0, kColorDepth = 4, kDepthOnly = 5, kCopy = 6 };

enum TextureFormat : uint32_t {
  kTex_8 = 2,
  kTex_1_5_5_5 = 3,
  kTex_5_6_5 = 4,
  kTex_6_5_5 = 5,
  kTex_8_8_8_8 = 6,
  kTex_2_10_10_10 = 7,
  kTex_8_A = 8,
  kTex_8_B = 9,
  kTex_8_8 = 10,
  kTex_8_8_8_8_A = 14,
  kTex_4_4_4_4 = 15,
  kTex_DXT1 = 18,
  kTex_DXT2_3 = 19,
  kTex_DXT4_5 = 20,
  kTex_16 = 24,
  kTex_16_16 = 25,
  kTex_16_16_16_16 = 26,
  kTex_16_FLOAT = 30,
  kTex_16_16_FLOAT = 31,
  kTex_16_16_16_16_FLOAT = 32,
  kTex_32 = 33,
  kTex_32_FLOAT = 36,
  kTex_32_32_FLOAT = 37,
  kTex_32_32_32_32_FLOAT = 38,
  kTex_DXN = 49,
  kTex_DXT3A = 58,
  kTex_DXT5A = 59,
  kTex_8_8_8_8_GAMMA_EDRAM = 62,
};

enum VertexFormat : uint32_t {
  kVtx_8_8_8_8 = 6,
  kVtx_2_10_10_10 = 7,
  kVtx_10_11_11 = 16,
  kVtx_11_11_10 = 17,
  kVtx_16_16 = 25,
  kVtx_16_16_16_16 = 26,
  kVtx_16_16_FLOAT = 31,
  kVtx_16_16_16_16_FLOAT = 32,
  kVtx_32 = 33,
  kVtx_32_32 = 34,
  kVtx_32_32_32_32 = 35,
  kVtx_32_FLOAT = 36,
  kVtx_32_32_FLOAT = 37,
  kVtx_32_32_32_32_FLOAT = 38,
  kVtx_32_32_32_FLOAT = 57,
};

enum ColorFormat : uint32_t {
  kColor_8_8_8_8 = 0,
  kColor_8_8_8_8_GAMMA = 1,
  kColor_2_10_10_10 = 2,
  kColor_2_10_10_10_FLOAT = 3,
  kColor_16_16 = 4,
  kColor_16_16_16_16 = 5,
  kColor_16_16_FLOAT = 6,
  kColor_16_16_16_16_FLOAT = 7,
  kColor_2_10_10_10_AS_10_10_10_10 = 10,
  kColor_2_10_10_10_FLOAT_AS_16_16_16_16 = 12,
  kColor_32_FLOAT = 14,
  kColor_32_32_FLOAT = 15,
};

constexpr uint32_t kEdramTileWidth = 80, kEdramTileHeight = 16, kEdramTileCount = 2048;
constexpr uint32_t kEdramSizeBytes = kEdramTileCount * kEdramTileWidth * kEdramTileHeight * 4;

inline bool IsColorFormat64bpp(uint32_t f) {
  return f == kColor_16_16_16_16 || f == kColor_16_16_16_16_FLOAT || f == kColor_32_32_FLOAT;
}

// ---- helpers
inline uint32_t GpuSwap32(uint32_t v, uint32_t endian) {
  switch (endian & 3) {
    case 1: return ((v & 0x00FF00FF) << 8) | ((v & 0xFF00FF00) >> 8);
    case 2: return __builtin_bswap32(v);
    case 3: return (v << 16) | (v >> 16);
    default: return v;
  }
}
inline uint16_t GpuSwap16(uint16_t v, uint32_t endian) {
  return (endian & 3) == 1 ? uint16_t((v << 8) | (v >> 8)) : v;
}

inline float AsFloat(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}
inline uint32_t AsUint(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

inline float HalfToFloat(uint16_t h) {
  uint32_t sign = uint32_t(h & 0x8000) << 16, exp = (h >> 10) & 0x1F, man = h & 0x3FF, bits;
  if (exp == 0) {
    if (man == 0) {
      bits = sign;
    } else {
      exp = 127 - 15 + 1;
      while (!(man & 0x400)) {
        man <<= 1;
        exp--;
      }
      bits = sign | (exp << 23) | ((man & 0x3FF) << 13);
    }
  } else if (exp == 31) {
    bits = sign | 0x7F800000 | (man << 13);
  } else {
    bits = sign | ((exp + 127 - 15) << 23) | (man << 13);
  }
  return AsFloat(bits);
}

inline uint16_t FloatToHalf(float f) {
  uint32_t x = AsUint(f), sign = (x >> 16) & 0x8000;
  int32_t exp = int32_t((x >> 23) & 0xFF) - 127 + 15;
  uint32_t man = x & 0x7FFFFF;
  if (((x >> 23) & 0xFF) == 0xFF) return uint16_t(sign | 0x7C00 | (man ? 0x200 : 0));
  if (exp >= 31) return uint16_t(sign | 0x7C00);
  if (exp <= 0) {
    if (exp < -10) return uint16_t(sign);
    man |= 0x800000;
    return uint16_t(sign | (man >> (14 - exp)));
  }
  return uint16_t(sign | (exp << 10) | (man >> 13));
}

// Byte offset of block (x, y) in a tiled 2D surface. pitch is in blocks,
// aligned to 32. bpbLog2: log2 of bytes per block.
inline uint32_t Tiled2D(int32_t x, int32_t y, uint32_t pitch, uint32_t bpbLog2) {
  int32_t outer = ((y >> 5) * int32_t(pitch >> 5) + (x >> 5)) << 6;
  int32_t inner = (((y >> 1) & 7) << 3) | (x & 7);
  int32_t oi = (outer | inner) << bpbLog2;
  uint32_t bank = (y >> 4) & 1;
  uint32_t pipe = ((x >> 3) & 3) ^ (((y >> 3) & 1) << 1);
  return uint32_t(((y & 1) << 4) | (pipe << 6) | (bank << 11)) | (oi & 15) | (((oi >> 4) & 1) << 5) |
         (((oi >> 5) & 7) << 8) | ((oi >> 8) << 12);
}

// Byte offset of block (x, y, z) of a tiled 3D texture (pitch and height in
// blocks, 32-aligned). Slices go in groups of 4; the bank/pipe swizzle is the
// 2D one with the bank also flipped by the slice group.
inline uint32_t Tiled3D(int32_t x, int32_t y, int32_t z, uint32_t pitch, uint32_t height, uint32_t bpbLog2) {
  int32_t outer = ((((z >> 2) * int32_t(height >> 4) + (y >> 4)) * int32_t(pitch >> 5)) + (x >> 5)) << 7;
  int32_t inner = ((z & 3) << 5) | (((y >> 1) & 3) << 3) | (x & 7);
  int32_t oi = (outer | inner) << bpbLog2;
  uint32_t bank = ((y >> 3) ^ (z >> 2)) & 1;
  uint32_t pipe = ((x >> 3) & 3) ^ (bank << 1);
  return uint32_t(((y & 1) << 4) | (pipe << 6) | (bank << 11)) | (oi & 15) | (((oi >> 4) & 1) << 5) |
         (((oi >> 5) & 7) << 8) | ((oi >> 8) << 12);
}

// Fetch constants -----------------------------------------------------------
struct TextureFetch {
  uint32_t d[6];
  uint32_t type() const { return d[0] & 3; }
  uint32_t sign(int c) const { return (d[0] >> (2 + 2 * c)) & 3; }
  uint32_t clamp(int c) const { return (d[0] >> (10 + 3 * c)) & 7; }
  uint32_t pitch() const { return ((d[0] >> 22) & 0x1FF) * 32; }  // texels (blocks for compressed)
  bool tiled() const { return d[0] >> 31; }
  uint32_t format() const { return d[1] & 0x3F; }
  uint32_t endian() const { return (d[1] >> 6) & 3; }
  uint32_t base() const { return d[1] & 0xFFFFF000; }  // physical
  // Size: 13 + 13 bits for 1D/2D/cube, 11 + 11 + 10 bits (with depth) for 3D.
  bool is3D() const { return dimension() == 2; }
  uint32_t width() const { return (is3D() ? d[2] & 0x7FF : d[2] & 0x1FFF) + 1; }
  uint32_t height() const { return (is3D() ? (d[2] >> 11) & 0x7FF : (d[2] >> 13) & 0x1FFF) + 1; }
  uint32_t depth() const { return is3D() ? (d[2] >> 22) + 1 : 1; }
  uint32_t numFormat() const { return d[3] & 1; }
  uint32_t swizzle() const { return (d[3] >> 1) & 0xFFF; }
  int32_t expAdjust() const { return int32_t(d[3] << 13) >> 26; }
  uint32_t magFilter() const { return (d[3] >> 19) & 3; }
  uint32_t minFilter() const { return (d[3] >> 21) & 3; }
  uint32_t mipFilter() const { return (d[3] >> 23) & 3; }
  bool stacked() const { return (d[1] >> 10) & 1; }
  uint32_t mipMinLevel() const { return (d[4] >> 2) & 0xF; }
  uint32_t mipMaxLevel() const { return (d[4] >> 6) & 0xF; }
  uint32_t dimension() const { return (d[5] >> 9) & 3; }  // 0 1D, 1 2D, 2 3D, 3 cube
  bool packedMips() const { return (d[5] >> 11) & 1; }
  uint32_t mipAddress() const { return d[5] & 0xFFFFF000; }
};

struct VertexFetch {
  uint32_t d0, d1;
  uint32_t type() const { return d0 & 3; }
  uint32_t address() const { return d0 & ~3u; }  // physical byte address
  uint32_t endian() const { return d1 & 3; }
  uint32_t sizeDwords() const { return (d1 >> 2) & 0xFFFFFF; }
};

}  // namespace gpu
