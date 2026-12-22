// Extended Mipmaps: see mip_tail.h.
#include "mip_tail.h"

#include <algorithm>
#include <cstring>

namespace gpu {
namespace {

// A level as 8-bit RGBA texels (BC4 in R, BC5 in R and G; the 8-bit formats'
// channels in their own order).
struct Image {
  uint32_t w = 0, h = 0;
  std::vector<uint8_t> px;
  uint8_t* at(uint32_t x, uint32_t y) { return &px[(size_t(y) * w + x) * 4]; }
  const uint8_t* at(uint32_t x, uint32_t y) const { return &px[(size_t(y) * w + x) * 4]; }
};

bool IsBc(TailFormat f) { return f <= TailFormat::kBc5; }
uint32_t BlockBytes(TailFormat f) { return f == TailFormat::kBc1 || f == TailFormat::kBc4 ? 8 : 16; }
uint32_t Channels(TailFormat f) { return f == TailFormat::kU8x1 ? 1 : f == TailFormat::kU8x2 ? 2 : 4; }

void Rgb565(uint16_t c, uint8_t o[3]) {
  const uint32_t r = c >> 11, g = (c >> 5) & 63, b = c & 31;
  o[0] = uint8_t((r << 3) | (r >> 2));
  o[1] = uint8_t((g << 2) | (g >> 4));
  o[2] = uint8_t((b << 3) | (b >> 2));
}
uint16_t To565(const int c[3]) {
  return uint16_t(((c[0] * 31 + 127) / 255) << 11 | ((c[1] * 63 + 127) / 255) << 5 | ((c[2] * 31 + 127) / 255));
}

// A colour block's four colours. `four`: the 4-colour mode (BC2 and BC3 always
// use it; BC1 when c0 > c1, else its 4th colour is transparent black).
void Palette(uint16_t c0, uint16_t c1, bool four, uint8_t p[4][4]) {
  Rgb565(c0, p[0]);
  Rgb565(c1, p[1]);
  for (int k = 0; k < 3; k++) {
    if (four) {
      p[2][k] = uint8_t((2 * p[0][k] + p[1][k] + 1) / 3);
      p[3][k] = uint8_t((p[0][k] + 2 * p[1][k] + 1) / 3);
    } else {
      p[2][k] = uint8_t((p[0][k] + p[1][k] + 1) / 2);
      p[3][k] = 0;
    }
  }
  p[0][3] = p[1][3] = p[2][3] = 255;
  p[3][3] = four ? 255 : 0;
}

void DecodeColor(const uint8_t* b, bool bc1, uint8_t out[16][4]) {
  const uint16_t c0 = uint16_t(b[0] | b[1] << 8), c1 = uint16_t(b[2] | b[3] << 8);
  uint8_t p[4][4];
  Palette(c0, c1, !bc1 || c0 > c1, p);
  const uint32_t idx = uint32_t(b[4]) | uint32_t(b[5]) << 8 | uint32_t(b[6]) << 16 | uint32_t(b[7]) << 24;
  for (int i = 0; i < 16; i++) memcpy(out[i], p[(idx >> (2 * i)) & 3], 4);
}

// Encodes with the given ends; gives the block's squared error.
int EncodeColorWith(const uint8_t px[16][4], bool transparent, const int hi[3], const int lo[3], uint8_t* b) {
  uint16_t c0 = To565(hi), c1 = To565(lo);
  const bool four = !transparent;  // (with transparent texels: the 3-colour mode, c0 <= c1)
  if (four ? c0 < c1 : c0 > c1) std::swap(c0, c1);
  uint8_t p[4][4];
  Palette(c0, c1, four || c0 > c1, p);
  uint32_t idx = 0;
  int total = 0;
  for (int i = 0; i < 16; i++) {
    uint32_t best = 0;
    if (transparent && px[i][3] < 128) {
      best = 3;
    } else {
      int bestD = 1 << 30;
      for (uint32_t j = 0; j < (four ? 4u : 3u); j++) {
        int d = 0;
        for (int k = 0; k < 3; k++) d += (px[i][k] - p[j][k]) * (px[i][k] - p[j][k]);
        if (d < bestD) bestD = d, best = j;
      }
      total += bestD;
    }
    idx |= best << (2 * i);
  }
  b[0] = uint8_t(c0);
  b[1] = uint8_t(c0 >> 8);
  b[2] = uint8_t(c1);
  b[3] = uint8_t(c1 >> 8);
  for (int i = 0; i < 4; i++) b[4 + i] = uint8_t(idx >> (8 * i));
  return total;
}

void EncodeColor(const uint8_t px[16][4], bool bc1, uint8_t* b) {
  int lo[3] = {255, 255, 255}, hi[3] = {0, 0, 0};
  bool transparent = false, any = false;
  for (int i = 0; i < 16; i++) {
    if (bc1 && px[i][3] < 128) {
      transparent = true;
      continue;
    }
    any = true;
    for (int k = 0; k < 3; k++) lo[k] = std::min<int>(lo[k], px[i][k]), hi[k] = std::max<int>(hi[k], px[i][k]);
  }
  if (!any) {  // all transparent: the 3-colour mode's index 3 everywhere
    memset(b, 0, 4);
    memset(b + 4, 0xFF, 4);
    return;
  }
  for (int k = 0; k < 3; k++) {  // (a little inside the range: the ends are seldom the best)
    const int inset = (hi[k] - lo[k]) / 16;
    lo[k] += inset;
    hi[k] -= inset;
  }
  // The colours lie along one of the box's four diagonals more or less: which
  // one, from how the other channels go with the widest one (one that runs the
  // other way has its ends swapped).
  int m = 0;
  for (int k = 1; k < 3; k++)
    if (hi[k] - lo[k] > hi[m] - lo[m]) m = k;
  int mean[3] = {}, n = 0;
  for (int i = 0; i < 16; i++)
    if (!(bc1 && px[i][3] < 128)) {
      for (int k = 0; k < 3; k++) mean[k] += px[i][k];
      n++;
    }
  for (int k = 0; k < 3; k++) mean[k] /= n;
  for (int k = 0; k < 3; k++) {
    if (k == m) continue;
    int cov = 0;
    for (int i = 0; i < 16; i++)
      if (!(bc1 && px[i][3] < 128)) cov += (px[i][m] - mean[m]) * (px[i][k] - mean[k]);
    if (cov < 0) std::swap(hi[k], lo[k]);
  }
  EncodeColorWith(px, transparent, hi, lo, b);
}

// DXT5-style block: 8 values between two ends, 3 bits a texel.
void DecodeAlpha(const uint8_t* b, uint8_t out[16]) {
  const int a0 = b[0], a1 = b[1];
  uint8_t p[8] = {uint8_t(a0), uint8_t(a1)};
  if (a0 > a1) {
    for (int i = 1; i < 7; i++) p[i + 1] = uint8_t(((7 - i) * a0 + i * a1 + 3) / 7);
  } else {
    for (int i = 1; i < 5; i++) p[i + 1] = uint8_t(((5 - i) * a0 + i * a1 + 2) / 5);
    p[6] = 0;
    p[7] = 255;
  }
  uint64_t bits = 0;
  for (int i = 0; i < 6; i++) bits |= uint64_t(b[2 + i]) << (8 * i);
  for (int i = 0; i < 16; i++) out[i] = p[(bits >> (3 * i)) & 7];
}

void EncodeAlpha(const uint8_t v[16], uint8_t* b) {
  int lo = 255, hi = 0;
  for (int i = 0; i < 16; i++) lo = std::min<int>(lo, v[i]), hi = std::max<int>(hi, v[i]);
  b[0] = uint8_t(hi);
  b[1] = uint8_t(lo);
  uint64_t bits = 0;  // (equal ends: index 0, the value itself)
  if (hi > lo) {
    int p[8] = {hi, lo};
    for (int i = 1; i < 7; i++) p[i + 1] = ((7 - i) * hi + i * lo + 3) / 7;
    for (int i = 0; i < 16; i++) {
      uint64_t best = 0;
      int bestD = 1 << 30;
      for (int j = 0; j < 8; j++) {
        const int d = std::abs(v[i] - p[j]);
        if (d < bestD) bestD = d, best = uint64_t(j);
      }
      bits |= best << (3 * i);
    }
  }
  for (int i = 0; i < 6; i++) b[2 + i] = uint8_t(bits >> (8 * i));
}

Image Decode(TailFormat f, uint32_t w, uint32_t h, const uint8_t* src) {
  Image im;
  im.w = w;
  im.h = h;
  im.px.assign(size_t(w) * h * 4, 0);
  if (!IsBc(f)) {
    const uint32_t n = Channels(f);
    for (uint32_t y = 0; y < h; y++)
      for (uint32_t x = 0; x < w; x++) memcpy(im.at(x, y), src + (size_t(y) * w + x) * n, n);
    return im;
  }
  const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4, bpb = BlockBytes(f);
  for (uint32_t by = 0; by < bh; by++)
    for (uint32_t bx = 0; bx < bw; bx++) {
      const uint8_t* b = src + (size_t(by) * bw + bx) * bpb;
      uint8_t t[16][4] = {};
      uint8_t a[16], g[16];
      switch (f) {
        case TailFormat::kBc1: DecodeColor(b, true, t); break;
        case TailFormat::kBc2:
          DecodeColor(b + 8, false, t);
          for (int i = 0; i < 16; i++) t[i][3] = uint8_t(((b[i / 2] >> (4 * (i & 1))) & 15) * 17);
          break;
        case TailFormat::kBc3:
          DecodeColor(b + 8, false, t);
          DecodeAlpha(b, a);
          for (int i = 0; i < 16; i++) t[i][3] = a[i];
          break;
        case TailFormat::kBc4:
          DecodeAlpha(b, a);
          for (int i = 0; i < 16; i++) t[i][0] = a[i];
          break;
        default:  // BC5
          DecodeAlpha(b, a);
          DecodeAlpha(b + 8, g);
          for (int i = 0; i < 16; i++) t[i][0] = a[i], t[i][1] = g[i];
          break;
      }
      for (uint32_t i = 0; i < 16; i++) {
        const uint32_t x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
        if (x < w && y < h) memcpy(im.at(x, y), t[i], 4);
      }
    }
  return im;
}

TailLevel Encode(TailFormat f, const Image& im) {
  TailLevel l;
  l.width = im.w;
  l.height = im.h;
  if (!IsBc(f)) {
    const uint32_t n = Channels(f);
    l.rowBytes = im.w * n;
    l.data.resize(size_t(l.rowBytes) * im.h);
    for (uint32_t y = 0; y < im.h; y++)
      for (uint32_t x = 0; x < im.w; x++) memcpy(&l.data[(size_t(y) * im.w + x) * n], im.at(x, y), n);
    return l;
  }
  const uint32_t bw = (im.w + 3) / 4, bh = (im.h + 3) / 4, bpb = BlockBytes(f);
  l.rowBytes = bw * bpb;
  l.data.resize(size_t(l.rowBytes) * bh);
  for (uint32_t by = 0; by < bh; by++)
    for (uint32_t bx = 0; bx < bw; bx++) {
      uint8_t t[16][4];
      for (uint32_t i = 0; i < 16; i++)  // (past the edge of a small level: its last texel again)
        memcpy(t[i], im.at(std::min(bx * 4 + (i & 3), im.w - 1), std::min(by * 4 + (i >> 2), im.h - 1)), 4);
      uint8_t* b = &l.data[(size_t(by) * bw + bx) * bpb];
      uint8_t a[16], g[16];
      switch (f) {
        case TailFormat::kBc1: EncodeColor(t, true, b); break;
        case TailFormat::kBc2:
          for (int i = 0; i < 8; i++)
            b[i] = uint8_t((t[2 * i][3] * 15 + 127) / 255 | ((t[2 * i + 1][3] * 15 + 127) / 255) << 4);
          EncodeColor(t, false, b + 8);
          break;
        case TailFormat::kBc3:
          for (int i = 0; i < 16; i++) a[i] = t[i][3];
          EncodeAlpha(a, b);
          EncodeColor(t, false, b + 8);
          break;
        case TailFormat::kBc4:
          for (int i = 0; i < 16; i++) a[i] = t[i][0];
          EncodeAlpha(a, b);
          break;
        default:  // BC5
          for (int i = 0; i < 16; i++) a[i] = t[i][0], g[i] = t[i][1];
          EncodeAlpha(a, b);
          EncodeAlpha(g, b + 8);
          break;
      }
    }
  return l;
}

// Half the size, each texel the average of the 2x2 under it. BC1's transparent
// texels are black: their colour is left out (weighted by alpha), or edges
// would darken; elsewhere alpha may be any data (a gloss mask), so not.
Image Half(TailFormat f, const Image& s) {
  Image d;
  d.w = std::max(s.w / 2, 1u);
  d.h = std::max(s.h / 2, 1u);
  d.px.resize(size_t(d.w) * d.h * 4);
  const bool weighted = f == TailFormat::kBc1;
  for (uint32_t y = 0; y < d.h; y++)
    for (uint32_t x = 0; x < d.w; x++) {
      const uint8_t* q[4] = {s.at(std::min(2 * x, s.w - 1), std::min(2 * y, s.h - 1)),
                             s.at(std::min(2 * x + 1, s.w - 1), std::min(2 * y, s.h - 1)),
                             s.at(std::min(2 * x, s.w - 1), std::min(2 * y + 1, s.h - 1)),
                             s.at(std::min(2 * x + 1, s.w - 1), std::min(2 * y + 1, s.h - 1))};
      uint8_t* o = d.at(x, y);
      uint32_t alpha = 0;
      for (auto* t : q) alpha += t[3];
      o[3] = uint8_t((alpha + 2) / 4);
      for (int k = 0; k < 3; k++) {
        uint32_t sum = 0;
        if (weighted) {
          for (auto* t : q) sum += uint32_t(t[k]) * t[3];
          o[k] = alpha ? uint8_t((sum + alpha / 2) / alpha) : 0;
        } else {
          for (auto* t : q) sum += t[k];
          o[k] = uint8_t((sum + 2) / 4);
        }
      }
    }
  return d;
}

}  // namespace

void MakeMipTail(TailFormat format, uint32_t width, uint32_t height, const uint8_t* last, std::vector<TailLevel>& out) {
  out.clear();
  if (!width || !height || !last) return;
  Image im = Decode(format, width, height, last);
  while (im.w > 1 || im.h > 1) {
    im = Half(format, im);
    out.push_back(Encode(format, im));
  }
}

}  // namespace gpu
