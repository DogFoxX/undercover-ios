#include "texture.h"

#include <algorithm>
#include <cmath>

namespace gpu {

FormatInfo GetFormatInfo(uint32_t f) {
  switch (f) {
    case 2: case 8: case 9: return {1, 1, 1};
    case 3: case 4: case 5: case 10: case 15: case 24: case 27: case 30: return {1, 1, 2};
    case 6: case 7: case 14: case 16: case 17: case 22: case 23: case 25: case 28: case 31: case 33: case 36:
    case 50: case 54: case 55: case 56: case 62: case 63: return {1, 1, 4};
    case 21: case 26: case 29: case 32: case 34: case 37: return {1, 1, 8};
    case 35: case 38: return {1, 1, 16};
    case 18: case 51: case 58: case 59: case 60: case 61: return {4, 4, 8};
    case 19: case 20: case 49: case 52: case 53: return {4, 4, 16};
    default: return {};
  }
}

uint32_t SurfaceBlockOffset(bool tiled, uint32_t bx, uint32_t by, uint32_t pitchBlocks, uint32_t bpb) {
  if (tiled) {
    uint32_t log2 = bpb == 1 ? 0 : bpb == 2 ? 1 : bpb == 4 ? 2 : bpb == 8 ? 3 : 4;
    return Tiled2D(int32_t(bx), int32_t(by), (pitchBlocks + 31) & ~31u, log2);
  }
  uint32_t rowBytes = (pitchBlocks * bpb + 255) & ~255u;
  return by * rowBytes + bx * bpb;
}

namespace {

inline float Unorm(uint32_t v, uint32_t bits) { return float(v) / float((1u << bits) - 1); }
inline float Snorm(uint32_t v, uint32_t bits) {
  int32_t s = int32_t(v << (32 - bits)) >> (32 - bits);
  float f = float(s) / float((1u << (bits - 1)) - 1);
  return f < -1.f ? -1.f : f;
}
inline float GammaToLinear(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }

// Component conversion by the fetch constant's per-component sign mode.
inline float Comp(uint32_t raw, uint32_t bits, uint32_t sign) {
  switch (sign) {
    case 1: return Snorm(raw, bits);
    case 2: return Unorm(raw, bits) * 2.f - 1.f;
    case 3: return GammaToLinear(Unorm(raw, bits));
    default: return Unorm(raw, bits);
  }
}

void Rgb565(uint16_t c, float* o) {
  o[0] = float((c >> 11) & 31) / 31.f;
  o[1] = float((c >> 5) & 63) / 63.f;
  o[2] = float(c & 31) / 31.f;
  o[3] = 1.f;
}

// DXT colour block (8 bytes) into 16 RGBA texels.
void DecodeColorBlock(const uint8_t* b, float out[16][4], bool dxt1) {
  uint16_t c0 = uint16_t(b[0] | (b[1] << 8)), c1 = uint16_t(b[2] | (b[3] << 8));
  float pal[4][4];
  Rgb565(c0, pal[0]);
  Rgb565(c1, pal[1]);
  for (int k = 0; k < 4; k++) {
    if (!dxt1 || c0 > c1) {
      pal[2][k] = (2 * pal[0][k] + pal[1][k]) / 3;
      pal[3][k] = (pal[0][k] + 2 * pal[1][k]) / 3;
    } else {
      pal[2][k] = (pal[0][k] + pal[1][k]) / 2;
      pal[3][k] = 0;
    }
  }
  if (!(!dxt1 || c0 > c1)) pal[2][3] = 1.f;
  uint32_t bits = uint32_t(b[4]) | (uint32_t(b[5]) << 8) | (uint32_t(b[6]) << 16) | (uint32_t(b[7]) << 24);
  for (int i = 0; i < 16; i++) memcpy(out[i], pal[(bits >> (2 * i)) & 3], 16);
}

// DXT5-style alpha block (8 bytes) into 16 values.
void DecodeAlphaBlock(const uint8_t* b, float out[16]) {
  float a0 = b[0] / 255.f, a1 = b[1] / 255.f, pal[8] = {a0, a1};
  if (b[0] > b[1]) {
    for (int i = 1; i < 7; i++) pal[i + 1] = ((7 - i) * a0 + i * a1) / 7;
  } else {
    for (int i = 1; i < 5; i++) pal[i + 1] = ((5 - i) * a0 + i * a1) / 5;
    pal[6] = 0;
    pal[7] = 1;
  }
  uint64_t bits = 0;
  for (int i = 0; i < 6; i++) bits |= uint64_t(b[2 + i]) << (8 * i);
  for (int i = 0; i < 16; i++) out[i] = pal[(bits >> (3 * i)) & 7];
}

}  // namespace

namespace {
uint32_t Log2Bpb(uint32_t bpb) { return bpb == 1 ? 0 : bpb == 2 ? 1 : bpb == 4 ? 2 : bpb == 8 ? 3 : 4; }

// 3D: slices one after another in the output.
bool UntileVolume(const Memory& mem, const TextureFetch& f, const FormatInfo& fi, std::vector<uint8_t>& out,
                  uint32_t bw, uint32_t bh, uint32_t pitchBlocks) {
  uint32_t depth = f.depth(), bpb = fi.bytesPerBlock;
  out.resize(size_t(bw) * bh * depth * bpb);
  uint32_t x = EndianXor(f.endian()), base = f.base();
  uint32_t pitchA = (pitchBlocks + 31) & ~31u, heightA = (bh + 31) & ~31u;
  uint32_t rowBytes = (pitchBlocks * bpb + 255) & ~255u;
  uint32_t sliceBytes = (rowBytes * heightA + 4095) & ~4095u;
  const uint8_t* src = mem.Phys(0);
  for (uint32_t z = 0; z < depth; z++)
    for (uint32_t by = 0; by < bh; by++) {
      uint8_t* dst = &out[(size_t(z) * bh + by) * bw * bpb];
      for (uint32_t bx = 0; bx < bw; bx++) {
        uint32_t a = base + (f.tiled() ? Tiled3D(int32_t(bx), int32_t(by), int32_t(z), pitchA, heightA, Log2Bpb(bpb))
                                       : z * sliceBytes + by * rowBytes + bx * bpb);
        for (uint32_t i = 0; i < bpb; i++) dst[bx * bpb + i] = src[((a + i) ^ x) & 0x1FFFFFFFu];
      }
    }
  return true;
}
}  // namespace

namespace {

uint32_t Log2Ceil(uint32_t v) { return v <= 1 ? 0 : 32 - uint32_t(__builtin_clz(v - 1)); }

// The first level stored in the packed tail (its short side 16 texels or less).
uint32_t PackedLevel(const TextureFetch& f) {
  uint32_t s = Log2Ceil(std::min(f.width(), f.height()));
  return s > 4 ? s - 4 : 0;
}
// A packed level's position in its tile, in texels (Xenia GetPackedMipOffset, 2D).
void PackedOffset(const TextureFetch& f, uint32_t level, uint32_t& x, uint32_t& y) {
  x = y = 0;
  if (!f.packedMips() || level < PackedLevel(f)) return;
  uint32_t lw = Log2Ceil(f.width()), lh = Log2Ceil(f.height());
  uint32_t base = std::min(lw, lh) > 4 ? std::min(lw, lh) - 4 : 0;
  uint32_t sub = level - base;
  if (sub < 3) {
    if (lw > lh) y = 16 >> sub;  // wider than tall: down the tile
    else x = 16 >> sub;          // taller (or square): across it
  } else if (lw > lh) {
    x = (1u << (lw - base)) >> (sub - 2);
  } else {
    y = (1u << (lh - base)) >> (sub - 2);
  }
}
// The same for the first level, in blocks: a texture whose short side is 16 texels or less is all
// packed tail, so it doesn't start at its tile's corner either.
void BaseOffset(const TextureFetch& f, const FormatInfo& fi, uint32_t& x, uint32_t& y) {
  x = y = 0;
  if (f.is3D()) return;
  PackedOffset(f, 0, x, y);
  x /= fi.blockW;
  y /= fi.blockH;
}

}  // namespace

bool UntileTexture(const Memory& mem, const TextureFetch& f, std::vector<uint8_t>& out, uint32_t& bw, uint32_t& bh,
                   uint32_t& bpb) {
  FormatInfo fi = GetFormatInfo(f.format());
  if (!fi.bytesPerBlock) return false;
  bpb = fi.bytesPerBlock;
  bw = (f.width() + fi.blockW - 1) / fi.blockW;
  bh = (f.height() + fi.blockH - 1) / fi.blockH;
  uint32_t pitchBlocks = (f.pitch() ? f.pitch() : f.width()) / fi.blockW;
  if (pitchBlocks < bw) pitchBlocks = bw;
  if (f.is3D()) return UntileVolume(mem, f, fi, out, bw, bh, pitchBlocks);
  out.resize(size_t(bw) * bh * bpb);
  uint32_t x = EndianXor(f.endian()), base = f.base(), ox, oy;
  BaseOffset(f, fi, ox, oy);
  const uint8_t* src = mem.Phys(0);
  for (uint32_t by = 0; by < bh; by++) {
    uint8_t* dst = &out[size_t(by) * bw * bpb];
    if (!f.tiled() && x == 0) {
      memcpy(dst, src + ((base + SurfaceBlockOffset(false, ox, by + oy, pitchBlocks, bpb)) & 0x1FFFFFFFu), size_t(bw) * bpb);
      continue;
    }
    for (uint32_t bx = 0; bx < bw; bx++) {
      uint32_t a = base + SurfaceBlockOffset(f.tiled(), bx + ox, by + oy, pitchBlocks, bpb);
      for (uint32_t i = 0; i < bpb; i++) dst[bx * bpb + i] = src[((a + i) ^ x) & 0x1FFFFFFFu];
    }
  }
  return true;
}

namespace {

// Where one stored mip level is (storage level s >= 1, or 0 when the base is
// small enough that the packed tail starts at level 0).
struct MipStorage {
  uint32_t pitchBlocks = 0, rowsBlocks = 0, rowBytes = 0, sliceBytes = 0;
};
MipStorage StorageOf(const TextureFetch& f, const FormatInfo& fi, uint32_t s) {
  MipStorage m;
  uint32_t tw = std::max((1u << Log2Ceil(f.width())) >> s, 1u), th = std::max((1u << Log2Ceil(f.height())) >> s, 1u);
  m.pitchBlocks = ((tw + fi.blockW - 1) / fi.blockW + 31) & ~31u;
  m.rowsBlocks = ((th + fi.blockH - 1) / fi.blockH + 31) & ~31u;
  m.rowBytes = (m.pitchBlocks * fi.bytesPerBlock + 255) & ~255u;
  uint32_t bytes = f.tiled() ? m.pitchBlocks * m.rowsBlocks * fi.bytesPerBlock : m.rowBytes * m.rowsBlocks;
  m.sliceBytes = (bytes + 4095) & ~4095u;
  return m;
}
uint32_t StorageLevel(const TextureFetch& f, uint32_t level) {
  return f.packedMips() ? std::min(level, PackedLevel(f)) : level;
}
// Offset of a stored level from the mip address.
uint32_t StorageOffset(const TextureFetch& f, const FormatInfo& fi, uint32_t storage) {
  uint32_t off = 0;
  for (uint32_t s = 1; s < storage; s++) off += StorageOf(f, fi, s).sliceBytes;
  return off;
}
}  // namespace

uint32_t TextureMipLevels(const TextureFetch& f) {
  if (f.dimension() != 1 || f.stacked() || !f.mipAddress() || !GetFormatInfo(f.format()).bytesPerBlock) return 1;
  uint32_t last = 31 - uint32_t(__builtin_clz(std::max(f.width(), f.height())));
  return std::min(f.mipMaxLevel(), last) + 1;
}

bool UntileTextureLevel(const Memory& mem, const TextureFetch& f, uint32_t level, std::vector<uint8_t>& out,
                        uint32_t& bw, uint32_t& bh, uint32_t& bpb) {
  FormatInfo fi = GetFormatInfo(f.format());
  if (!fi.bytesPerBlock || level == 0) return false;
  bpb = fi.bytesPerBlock;
  uint32_t lw = std::max(f.width() >> level, 1u), lh = std::max(f.height() >> level, 1u);
  bw = (lw + fi.blockW - 1) / fi.blockW;
  bh = (lh + fi.blockH - 1) / fi.blockH;
  uint32_t storage = StorageLevel(f, level);
  MipStorage m = StorageOf(f, fi, storage);
  uint32_t ox, oy;
  PackedOffset(f, level, ox, oy);
  ox /= fi.blockW;
  oy /= fi.blockH;
  uint32_t base = f.mipAddress() + StorageOffset(f, fi, storage);
  out.resize(size_t(bw) * bh * bpb);
  uint32_t x = EndianXor(f.endian());
  const uint8_t* src = mem.Phys(0);
  for (uint32_t by = 0; by < bh; by++) {
    uint8_t* dst = &out[size_t(by) * bw * bpb];
    for (uint32_t bx = 0; bx < bw; bx++) {
      uint32_t a = base + SurfaceBlockOffset(f.tiled(), bx + ox, by + oy, m.pitchBlocks, bpb);
      for (uint32_t i = 0; i < bpb; i++) dst[bx * bpb + i] = src[((a + i) ^ x) & 0x1FFFFFFFu];
    }
  }
  return true;
}

uint32_t TextureMipSpanBytes(const TextureFetch& f, uint32_t levels) {
  FormatInfo fi = GetFormatInfo(f.format());
  if (levels <= 1 || !fi.bytesPerBlock) return 0;
  uint32_t last = StorageLevel(f, levels - 1);
  return StorageOffset(f, fi, last) + StorageOf(f, fi, last).sliceBytes;
}

uint64_t TextureMipContentHash(const Memory& mem, const TextureFetch& f, uint32_t levels) {
  uint64_t h = 1469598103934665603ull ^ levels;
  uint32_t span = TextureMipSpanBytes(f, levels);
  const uint64_t* p = reinterpret_cast<const uint64_t*>(mem.Phys(f.mipAddress()));
  for (uint32_t i = 0; i < span / 8; i += 7) h = (h ^ p[i]) * 1099511628211ull;
  return h;
}

uint32_t TextureSpanBytes(const TextureFetch& f) {
  FormatInfo fi = GetFormatInfo(f.format());
  if (!fi.bytesPerBlock) return 0;
  uint32_t pitchBlocks = (f.pitch() ? f.pitch() : f.width()) / fi.blockW;
  uint32_t rows = (f.height() + fi.blockH - 1) / fi.blockH;
  if (f.is3D()) {
    uint32_t rowsA = (rows + 31) & ~31u;
    return f.tiled() ? ((pitchBlocks + 31) & ~31u) * rowsA * ((f.depth() + 3) & ~3u) * fi.bytesPerBlock
                     : ((((pitchBlocks * fi.bytesPerBlock + 255) & ~255u) * rowsA + 4095) & ~4095u) * f.depth();
  }
  uint32_t ox, oy;
  BaseOffset(f, fi, ox, oy);  // (a tile has room for it; rows don't)
  rows += oy;
  return f.tiled() ? ((pitchBlocks + 31) & ~31u) * ((rows + 31) & ~31u) * fi.bytesPerBlock
                   : ((pitchBlocks * fi.bytesPerBlock + 255) & ~255u) * rows;
}

uint64_t TextureContentHash(const Memory& mem, const TextureFetch& f) {
  uint64_t h = 1469598103934665603ull;
  for (int i = 0; i < 6; i++) h = (h ^ f.d[i]) * 1099511628211ull;
  uint32_t span = TextureSpanBytes(f);
  const uint64_t* p = reinterpret_cast<const uint64_t*>(mem.Phys(f.base()));
  for (uint32_t i = 0; i < span / 8; i += 7) h = (h ^ p[i]) * 1099511628211ull;
  return h;
}

void ApplyTextureSwizzle(uint32_t swizzle, const float in[4], float out[4]) {
  for (int i = 0; i < 4; i++) {
    uint32_t s = (swizzle >> (3 * i)) & 7;
    out[i] = s < 4 ? in[s] : s == 4 ? 0.f : 1.f;
  }
}

bool DecodeTexture(const Memory& mem, const TextureFetch& f, DecodedTexture& out) {
  uint32_t fmt = f.format();
  FormatInfo fi = GetFormatInfo(fmt);
  if (!fi.bytesPerBlock) return false;
  uint32_t w = f.width(), h = f.height(), depth = f.depth();
  out.width = w;
  out.height = h;
  out.depth = depth;
  out.rgba.assign(size_t(w) * h * depth * 4, 0.f);
  uint32_t pitchBlocks = (f.pitch() ? f.pitch() : w) / fi.blockW;
  if (!pitchBlocks) pitchBlocks = 1;
  uint32_t bw = (w + fi.blockW - 1) / fi.blockW, bh = (h + fi.blockH - 1) / fi.blockH;
  uint32_t x = EndianXor(f.endian()), base = f.base(), ox, oy;
  BaseOffset(f, fi, ox, oy);
  uint32_t s[4] = {f.sign(0), f.sign(1), f.sign(2), f.sign(3)};
  uint8_t blk[16];
  // 3D: tiled volumes go in slice groups of 4; linear ones a 4 KB-aligned slice apart.
  uint32_t pitchA = (pitchBlocks + 31) & ~31u, heightA = (bh + 31) & ~31u;
  uint32_t sliceBytes = (((pitchBlocks * fi.bytesPerBlock + 255) & ~255u) * heightA + 4095) & ~4095u;
  uint32_t bpbLog2 = fi.bytesPerBlock == 1 ? 0 : fi.bytesPerBlock == 2 ? 1 : fi.bytesPerBlock == 4 ? 2 : fi.bytesPerBlock == 8 ? 3 : 4;
  for (uint32_t z = 0; z < depth; z++) {
  const size_t sliceOff = size_t(z) * w * h * 4;
  for (uint32_t by = 0; by < bh; by++) {
    for (uint32_t bx = 0; bx < bw; bx++) {
      uint32_t addr = base + (!f.is3D() ? SurfaceBlockOffset(f.tiled(), bx + ox, by + oy, pitchBlocks, fi.bytesPerBlock)
                              : f.tiled() ? Tiled3D(int32_t(bx), int32_t(by), int32_t(z), pitchA, heightA, bpbLog2)
                                          : z * sliceBytes + SurfaceBlockOffset(false, bx, by, pitchBlocks, fi.bytesPerBlock));
      for (uint32_t i = 0; i < fi.bytesPerBlock; i++) blk[i] = *mem.Phys((addr + i) ^ x);
      if (fi.blockW == 4) {
        float px[16][4] = {};
        float a[16];
        switch (fmt) {
          case 18: DecodeColorBlock(blk, px, true); break;  // DXT1
          case 19:                                          // DXT2_3
            DecodeColorBlock(blk + 8, px, false);
            for (int i = 0; i < 16; i++) px[i][3] = float((blk[i / 2] >> (4 * (i & 1))) & 15) / 15.f;
            break;
          case 20:  // DXT4_5
            DecodeColorBlock(blk + 8, px, false);
            DecodeAlphaBlock(blk, a);
            for (int i = 0; i < 16; i++) px[i][3] = a[i];
            break;
          case 49: {  // DXN: two alpha blocks (red, green)
            float g[16];
            DecodeAlphaBlock(blk, a);
            DecodeAlphaBlock(blk + 8, g);
            for (int i = 0; i < 16; i++) {
              px[i][0] = a[i];
              px[i][1] = g[i];
              px[i][2] = 0;
              px[i][3] = 1;
            }
            break;
          }
          case 59:  // DXT5A
            DecodeAlphaBlock(blk, a);
            for (int i = 0; i < 16; i++) px[i][0] = px[i][1] = px[i][2] = px[i][3] = a[i];
            break;
          case 58:  // DXT3A
            for (int i = 0; i < 16; i++)
              px[i][0] = px[i][1] = px[i][2] = px[i][3] = float((blk[i / 2] >> (4 * (i & 1))) & 15) / 15.f;
            break;
          default: return false;
        }
        for (uint32_t i = 0; i < 16; i++) {
          uint32_t tx = bx * 4 + (i & 3), ty = by * 4 + i / 4;
          if (tx < w && ty < h) memcpy(&out.rgba[sliceOff + (size_t(ty) * w + tx) * 4], px[i], 16);
        }
        continue;
      }
      float* o = &out.rgba[sliceOff + (size_t(by) * w + bx) * 4];
      uint32_t v32 = uint32_t(blk[0]) | (uint32_t(blk[1]) << 8) | (uint32_t(blk[2]) << 16) | (uint32_t(blk[3]) << 24);
      uint16_t v16 = uint16_t(v32);
      o[3] = 1.f;
      switch (fmt) {
        case 2: case 8: case 9: o[0] = Comp(blk[0], 8, s[0]); o[1] = o[2] = 0; break;
        case 3:
          o[0] = Comp(v16 & 31, 5, s[0]); o[1] = Comp((v16 >> 5) & 31, 5, s[1]);
          o[2] = Comp((v16 >> 10) & 31, 5, s[2]); o[3] = Comp(v16 >> 15, 1, s[3]);
          break;
        case 4:
          o[0] = Comp(v16 & 31, 5, s[0]); o[1] = Comp((v16 >> 5) & 63, 6, s[1]); o[2] = Comp(v16 >> 11, 5, s[2]);
          break;
        case 5:
          o[0] = Comp(v16 & 63, 6, s[0]); o[1] = Comp((v16 >> 6) & 31, 5, s[1]); o[2] = Comp(v16 >> 11, 5, s[2]);
          break;
        case 6: case 14: case 50: case 62:
          for (int c = 0; c < 4; c++) o[c] = Comp((v32 >> (8 * c)) & 0xFF, 8, s[c]);
          break;
        case 7: case 54:
          o[0] = Comp(v32 & 0x3FF, 10, s[0]); o[1] = Comp((v32 >> 10) & 0x3FF, 10, s[1]);
          o[2] = Comp((v32 >> 20) & 0x3FF, 10, s[2]); o[3] = Comp(v32 >> 30, 2, s[3]);
          break;
        case 10: o[0] = Comp(blk[0], 8, s[0]); o[1] = Comp(blk[1], 8, s[1]); o[2] = 0; break;
        case 15:
          for (int c = 0; c < 4; c++) o[c] = Comp((v16 >> (4 * c)) & 15, 4, s[c]);
          break;
        case 16: case 55:
          o[0] = Comp(v32 & 0x7FF, 11, s[0]); o[1] = Comp((v32 >> 11) & 0x7FF, 11, s[1]);
          o[2] = Comp(v32 >> 22, 10, s[2]);
          break;
        case 17: case 56:
          o[0] = Comp(v32 & 0x3FF, 10, s[0]); o[1] = Comp((v32 >> 10) & 0x7FF, 11, s[1]);
          o[2] = Comp(v32 >> 21, 11, s[2]);
          break;
        case 23: {  // depth as a 20e4 float
          const uint32_t e = v32 >> 28, m = (v32 >> 8) & 0xFFFFF;
          o[0] = e ? std::ldexp(1.f + float(m) / 1048576.f, int(e) - 15) : std::ldexp(float(m), -34);
          o[1] = float(v32 & 0xFF);
          o[2] = 0;
          break;
        }
        case 22: o[0] = float(v32 >> 8) / 16777215.f; o[1] = float(v32 & 0xFF); o[2] = 0; break;
        case 24: o[0] = Comp(v16, 16, s[0]); o[1] = o[2] = 0; break;
        case 25: o[0] = Comp(v32 & 0xFFFF, 16, s[0]); o[1] = Comp(v32 >> 16, 16, s[1]); o[2] = 0; break;
        case 26: {
          uint64_t v = 0;
          for (int i = 0; i < 8; i++) v |= uint64_t(blk[i]) << (8 * i);
          for (int c = 0; c < 4; c++) o[c] = Comp(uint32_t(v >> (16 * c)) & 0xFFFF, 16, s[c]);
          break;
        }
        case 30: o[0] = HalfToFloat(v16); o[1] = o[2] = 0; break;
        case 31: o[0] = HalfToFloat(uint16_t(v32)); o[1] = HalfToFloat(uint16_t(v32 >> 16)); o[2] = 0; break;
        case 32:
          for (int c = 0; c < 4; c++) o[c] = HalfToFloat(uint16_t(blk[2 * c] | (blk[2 * c + 1] << 8)));
          break;
        case 33: o[0] = float(v32); o[1] = o[2] = 0; break;
        case 36: o[0] = AsFloat(v32); o[1] = o[2] = 0; break;
        case 37: case 38:
          for (int c = 0; c < (fmt == 37 ? 2 : 4); c++) {
            uint32_t u;
            memcpy(&u, blk + 4 * c, 4);
            o[c] = AsFloat(u);
          }
          if (fmt == 37) o[2] = 0;
          break;
        default: return false;
      }
    }
  }
  }  // slices
  // Exponent adjust (scales the fetched values by 2^exp_adjust).
  if (int32_t e = f.expAdjust()) {
    float m = std::ldexp(1.f, e);
    for (float& v : out.rgba) v *= m;
  }
  return true;
}

}  // namespace gpu
