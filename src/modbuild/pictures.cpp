#include "pictures.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "db.h"
#include "deflate.h"
#include "game.h"

namespace modbuild {
namespace {
uint32_t U32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
uint16_t U16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }

bool UnpackRef(const uint8_t* b, size_t n, Bytes* out) {
  if (n < 6 || b[1] != 0xFB) return false;
  const bool big = b[0] & 0x80;
  size_t o = 2, size = 0;
  for (int i = 0; i < (big ? 4 : 3); i++) size = size << 8 | b[o++];
  if (size > (512u << 20)) return false;
  out->clear(), out->resize(size);
  uint8_t* d = out->data();
  size_t at = 0;
  for (;;) {
    if (o >= n) return false;
    const uint32_t c = b[o];
    if (o + (c < 0x80 ? 2 : c < 0xC0 ? 3 : c < 0xE0 ? 4 : 1) > n) return false;
    size_t lit, len = 0, dist = 0;
    if (c < 0x80) lit = c & 3, len = ((c & 0x1C) >> 2) + 3, dist = ((c & 0x60) << 3) + b[o + 1] + 1, o += 2;
    else if (c < 0xC0) lit = b[o + 1] >> 6, len = (c & 0x3F) + 4, dist = ((b[o + 1] & 0x3F) << 8) + b[o + 2] + 1, o += 3;
    else if (c < 0xE0) lit = c & 3, len = ((c & 0x0C) << 6) + b[o + 3] + 5, dist = ((c & 0x10) << 12) + (b[o + 1] << 8) + b[o + 2] + 1, o += 4;
    else if (c < 0xFC) lit = ((c & 0x1F) << 2) + 4, o++;
    else lit = c & 3, o++;
    if (o + lit > n || at + lit + len > size || (len && dist > at + lit)) return false;
    memcpy(d + at, b + o, lit), at += lit, o += lit;
    for (size_t i = 0; i < len; i++) d[at + i] = d[at + i - dist];
    at += len;
    if (c >= 0xFC) return at == size;
  }
}
// EA's Huffman coding ("HUFF"), as described in public tools for these games' files.
bool UnpackHuff(const uint8_t* b, size_t n, Bytes* out) {
  if (n < 8 || b[1] != 0xFB || (b[0] & 0x7E) != 0x30) return false;  // (0x32 and 0x34: differences, not met)
  size_t bit = 16;
  auto peek = [&](int k) {  // up to 16 bits
    uint32_t v = 0;
    for (int i = 0; i < 3; i++) v = v << 8 | (bit / 8 + i < n ? b[bit / 8 + i] : 0);
    return v >> (24 - bit % 8 - k) & ((1u << k) - 1);
  };
  auto bits = [&](int k) { const uint32_t v = k ? peek(k) : 0; return bit += k, v; };
  auto number = [&] {
    int z = 2;
    while (bit < n * 8 && !bits(1)) z++;
    if (z > 16) return bit = n * 8 + 1, 0u;
    return (1u << z | bits(z)) - 4;
  };
  const int wide = b[0] & 0x80 ? 4 : 3;
  if (b[0] & 1) bit += wide * 8;
  size_t size = 0;
  for (int i = 0; i < wide; i++) size = size << 8 | bits(8);
  if (size > (64u << 20)) return false;
  const uint32_t clue = bits(8);
  uint32_t first[18] = {}, count[18] = {}, before[18] = {}, base = 0, all = 0;
  int longest = 0;
  for (int len = 1; len <= 16; len++) {
    base <<= 1, first[len] = base, before[len] = all;
    count[len] = number(), base += count[len], all += count[len], longest = len;
    if (all > 256 || bit > n * 8) return false;
    if (count[len] && base == 1u << len) break;  // (all codes given out)
  }
  uint8_t code[256] = {};
  bool used[256] = {};
  uint8_t c = 255;
  for (uint32_t i = 0; i < all; i++) {
    for (uint32_t skip = number() + 1; skip;) {
      if (skip > 256) return false;
      if (!used[++c]) skip--;
    }
    used[c] = true, code[i] = c;
  }
  out->clear(), out->reserve(size);
  while (bit < n * 8) {
    int len = 1;
    while (len <= longest && peek(len) >= first[len] + count[len]) len++;
    if (len > longest) return false;
    const uint32_t v = code[(before[len] + peek(len) - first[len]) & 255];
    bit += len;
    if (v != clue) {
      out->push_back(uint8_t(v));
    } else if (const uint32_t run = number()) {
      if (out->empty() || out->size() + run > size) return false;
      out->insert(out->end(), run, uint8_t(out->back()));
    } else if (bits(1)) {
      return out->size() == size;
    } else {
      out->push_back(uint8_t(bits(8)));
    }
    if (out->size() > size) return false;
  }
  return false;
}
}  // namespace

bool UnpackAny(const uint8_t* d, size_t n, Bytes* out) {
  if (n < 16) return false;
  if (!memcmp(d, "JDLZ", 4)) return *out = Unpack(d, n), !out->empty();
  if (!memcmp(d, "RFPK", 4)) return UnpackRef(d + 16, n - 16, out);
  if (!memcmp(d, "HUFF", 4)) return UnpackHuff(d + 16, n - 16, out);
  if (!memcmp(d, "RAWW", 4)) {
    const size_t s = U32(d + 8);
    if (s > n - 16) return false;
    return out->assign(d + 16, d + 16 + s), true;
  }
  if (U32(d) != 0x55441122) return false;
  out->clear();
  for (size_t o = 0; o + 24 <= n && U32(d + o) == 0x55441122;) {
    const size_t cs = U32(d + o + 8), to = U32(d + o + 12);
    Bytes part;
    if (cs < 24 || cs > n - o || to > (512u << 20) || !UnpackAny(d + o + 24, cs - 24, &part)) return false;
    if (out->size() < to + part.size()) out->resize(to + part.size());
    if (!part.empty()) memcpy(out->data() + to, part.data(), part.size());
    o = (o + cs + 3) & ~size_t(3);
  }
  return true;
}

Bytes PackRef(const Bytes& in) {
  const int n = int(in.size());
  const uint8_t* s = in.data();
  Bytes o;
  o.reserve(n / 2 + 64);
  for (uint32_t v : {uint32_t('KPFR'), 0x1001u, uint32_t(n), 0u}) o.insert(o.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4);
  o[0] = 'R', o[1] = 'F', o[2] = 'P', o[3] = 'K';
  o.push_back(0x10), o.push_back(0xFB);  // (its size has three bytes here, also over 16 MB: the game takes the one in the header)
  o.push_back(uint8_t(n >> 16)), o.push_back(uint8_t(n >> 8)), o.push_back(uint8_t(n));
  std::vector<int> head(65536, -1), prev(size_t(n) + 1, -1);
  auto hash = [&](int i) { return (s[i] * 0x9E5Fu ^ s[i + 1] * 0x3D4Du ^ s[i + 2] * 0x1F35u) & 65535; };
  auto cost = [](int len, int d) { return d <= 1024 && len <= 10 ? 2 : d <= 16384 && len <= 67 ? 3 : 4; };
  auto find = [&](int i, int* bl, int* bd) {
    *bl = *bd = 0;
    if (i + 3 > n) return;
    int best = 0, c = 0;
    const int lim = std::min(1028, n - i);
    for (int j = head[hash(i)]; j >= 0 && i - j <= 131071 && c < 32; j = prev[j], c++) {
      if (*bl && *bl < lim && s[j + *bl] != s[i + *bl]) continue;
      int l = 0;
      while (l < lim && s[j + l] == s[i + l]) l++;
      const int d = i - j;
      if (!((d <= 1024 && l >= 3) || (d <= 16384 && l >= 4) || l >= 5)) continue;
      if (const int g = l - cost(l, d); g > best) {
        best = g, *bl = l, *bd = d;
        if (l == lim) break;
      }
    }
  };
  auto add = [&](int i) {
    if (i + 3 <= n) { const uint32_t h = hash(i); prev[i] = head[h], head[h] = i; }
  };
  int lit = 0, i = 0;
  auto flush = [&] {
    while (lit > 3) {
      const int k = std::min(lit & ~3, 112);
      o.push_back(uint8_t(0xE0 | (k / 4 - 1))), o.insert(o.end(), s + i - lit, s + i - lit + k), lit -= k;
    }
  };
  while (i < n) {
    int l, d;
    find(i, &l, &d), add(i);
    if (l && l < 200 && i + 1 < n) {
      int l2, d2;
      find(i + 1, &l2, &d2);
      if (l2 && l2 - cost(l2, d2) > l - cost(l, d) + 1) l = 0;
    }
    if (!l) {
      i++, lit++;
      continue;
    }
    flush();
    const int D = d - 1;
    auto put = [&](int v) { o.push_back(uint8_t(v)); };
    if (d <= 1024 && l <= 10) put((D >> 3 & 0x60) | (l - 3) << 2 | lit), put(D);
    else if (d <= 16384 && l <= 67) put(0x80 | (l - 4)), put(lit << 6 | D >> 8), put(D);
    else put(0xC0 | (D >> 12 & 0x10) | ((l - 5) >> 6 & 0xC) | lit), put(D >> 8), put(D), put(l - 5);
    o.insert(o.end(), s + i - lit, s + i), lit = 0;
    for (int k = 1; k < l; k++) add(i + k);
    i += l;
  }
  flush(), o.push_back(uint8_t(0xFC | lit)), o.insert(o.end(), s + n - lit, s + n);
  const uint32_t size = uint32_t(o.size());
  memcpy(&o[12], &size, 4);
  return o;
}

namespace {

int FormatOf(const uint8_t* cc) {
  if (!memcmp(cc, "DXT1", 4)) return kDxt1;
  if (!memcmp(cc, "DXT3", 4)) return kDxt3;
  if (!memcmp(cc, "DXT5", 4)) return kDxt5;
  return U32(cc) == 21 ? kArgb : 0;
}
size_t LevelSize(int f, int w, int h) { return f == kArgb ? size_t(w) * h * 4 : size_t((w + 3) / 4) * ((h + 3) / 4) * (f == kDxt1 || f == kAlpha ? 8 : 16); }

// A record of a pack: 89 bytes and the name; `at`: its picture.
void One(const uint8_t* r, const uint8_t* end, const uint8_t* cc, const uint8_t* at, size_t have, const std::function<bool(uint32_t)>& want, std::vector<Picture>* out) {
  Picture p;
  p.key = U32(r + 12);
  if (want && !want(p.key)) return;
  p.w = U16(r + 40), p.h = U16(r + 42), p.format = FormatOf(cc);
  const size_t z = LevelSize(p.format, p.w, p.h);
  if (!p.format || !p.w || !p.h || p.w > 4096 || p.h > 4096 || z > have) return;
  p.name.assign(reinterpret_cast<const char*>(r + 89), std::min<size_t>(r[88], size_t(end - r - 89)));
  p.name.resize(std::min(p.name.size(), p.name.find('\0')));
  p.data.assign(at, at + z);
  out->push_back(std::move(p));
}

void Pack(const uint8_t* d, size_t file, size_t o, size_t e, const std::function<bool(uint32_t)>& want, std::vector<Picture>* out) {
  struct Part { size_t at = 0, size = 0; } t, f, px, dir;
  auto walk = [&](auto&& self, size_t o, size_t e, int depth) -> void {
    while (o + 8 <= e) {
      const uint32_t id = U32(d + o);
      const size_t s = U32(d + o + 4);
      if (s > e - o - 8) return;
      if (id == 0x33310004) t = {o + 8, s};
      if (id == 0x33310005) f = {o + 8, s};
      if (id == 0x33310003) dir = {o + 8, s};
      if (id == 0x33320002 || id == 0x33320003) px = {o + 8, s};
      if (id & 0x80000000 && depth < 6) self(self, o + 8, o + 8 + s, depth + 1);
      o += 8 + s;
    }
  };
  walk(walk, o, e, 0);
  if (t.size && px.size) {
    const size_t base = (px.at + 127) & ~size_t(127);
    for (size_t q = t.at, k = 0; q + 89 <= t.at + t.size && (k + 1) * 24 <= f.size; k++) {
      const size_t at = base + U32(d + q + 20);
      if (at < file) One(d + q, d + t.at + t.size, d + f.at + k * 24 + 12, d + at, file - at, want, out);
      q += 89 + d[q + 88];
    }
  }
  for (size_t k = 0; (k + 1) * 24 <= dir.size; k++) {  // (each packed on its own, its record in front)
    const uint8_t* a = d + dir.at + k * 24;
    if (want && !want(U32(a))) continue;
    const size_t at = U32(a + 4), z = U32(a + 8);
    Bytes b;
    if (at > file || z > file - at || !UnpackAny(d + at, z, &b) || b.size() < 0x120) continue;
    for (size_t o = std::max<size_t>(0x68, (89 + b[88] + 3) & ~size_t(3)); o < 0xE0; o += 4)
      if (FormatOf(&b[o])) {
        One(b.data(), b.data() + o, &b[o], b.data() + 0x100, b.size() - 0x100, want, out);
        break;
      }
  }
}

// The Binary tool's export: name, record and picture, each as pieces of "RAWW".
void Exports(const uint8_t* d, size_t n, const std::function<bool(uint32_t)>& want, std::vector<Picture>* out) {
  auto piece = [&](size_t o, size_t* size) -> const uint8_t* {
    if (o + 16 > n || memcmp(d + o, "RAWW", 4)) return nullptr;
    *size = U32(d + o + 8);
    return *size <= n - o - 16 ? d + o + 16 : nullptr;
  };
  for (size_t o = 0; o + 0x20 < n; o++) {
    if (d[o] != 'g' || memcmp(d + o, "gMpB", 4)) continue;
    size_t q = o + 0x18, z;
    while (q + 16 < n && q < o + 0x40 && memcmp(d + q, "RAWW", 4)) q++;
    const uint8_t* h = piece(q, &z);
    if (!h) continue;
    const size_t nameLen = size_t(std::find(h, h + z, 0) - h);
    if (nameLen + 1 + 29 > z) continue;
    Picture p;
    p.name.assign(reinterpret_cast<const char*>(h), nameLen), p.key = FileHash(p.name);
    if (want && !want(p.key)) continue;
    const uint8_t* r = h + nameLen + 1;
    p.w = U16(r + 24), p.h = U16(r + 26);
    p.format = r[28] == 0x22 ? kDxt1 : r[28] == 0x24 ? kDxt3 : r[28] == 0x26 ? kDxt5 : r[28] == 0x20 ? kArgb : 0;
    p.record.assign(r + 28, std::min(r + 70, h + z)), p.record.resize(42);
    if (!p.format || !p.w || !p.h || p.w > 4096 || p.h > 4096) continue;
    q += 16 + z;
    for (int skip = 0; skip < 32 && q + 16 < n && memcmp(d + q, "RAWW", 4); skip++) q++;
    for (;;) {
      size_t at = q;
      const uint8_t* x = piece(at, &z);
      if (!x) x = piece(at += 4, &z);  // (their number may stand between)
      if (!x) break;
      p.data.insert(p.data.end(), x, x + z), q = at + 16 + z;
    }
    const size_t need = LevelSize(p.format, p.w, p.h);
    if (p.data.size() < need) continue;
    p.data.resize(need), out->push_back(std::move(p));
    o = q - 1;
  }
}

}  // namespace

void ReadPictures(const std::string& fileName, const uint8_t* d, size_t n, const std::function<bool(uint32_t)>& want, std::vector<Picture>* out) {
  if (n < 32) return;
  if (!memcmp(d, "DDS ", 4)) {
    Picture p;
    const size_t s = fileName.find_last_of("/\\") + 1, e = fileName.rfind('.');
    p.name = fileName.substr(s, e == std::string::npos || e < s ? std::string::npos : e - s), p.key = FileHash(p.name);
    if (n < 128 || (want && !want(p.key))) return;
    p.h = int(U32(d + 12)), p.w = int(U32(d + 16));
    p.format = FormatOf(d + 84);
    if (!p.format && U32(d + 88) == 32 && U32(d + 92) == 0xFF0000 && U32(d + 96) == 0xFF00 && U32(d + 100) == 0xFF) p.format = kArgb;
    if (!p.format || p.w <= 0 || p.h <= 0 || p.w > 8192 || p.h > 8192) return;
    const size_t z = LevelSize(p.format, p.w, p.h);
    if (z > n - 128) return;
    p.data.assign(d + 128, d + 128 + z), out->push_back(std::move(p));
    return;
  }
  Bytes b;
  if (!memcmp(d, "JDLZ", 4) || !memcmp(d, "RFPK", 4) || !memcmp(d, "RAWW", 4)) {
    if (!UnpackAny(d, n, &b)) return;
    d = b.data(), n = b.size();
  }
  if (n >= 8 && !memcmp(d, "gMpB", 4)) return Exports(d, n, want, out);
  auto walk = [&](auto&& self, size_t o, size_t e, int depth) -> void {
    while (o + 8 <= e) {
      const uint32_t id = U32(d + o);
      const size_t s = U32(d + o + 4);
      if (s > e - o - 8) return;
      if (id == 0xB3300000) Pack(d, n, o + 8, o + 8 + s, want, out);
      else if (id & 0x80000000 && depth < 6) self(self, o + 8, o + 8 + s, depth + 1);
      o += 8 + s;
    }
  };
  walk(walk, 0, n, 0);
}

// ---- pixels ----

std::vector<uint8_t> Decode(const Picture& p) {
  std::vector<uint8_t> o(size_t(p.w) * p.h * 4);
  if (p.format == kArgb) {
    for (size_t i = 0; i + 4 <= o.size() && i + 4 <= p.data.size(); i += 4) o[i] = p.data[i + 2], o[i + 1] = p.data[i + 1], o[i + 2] = p.data[i], o[i + 3] = p.data[i + 3];
    return o;
  }
  const uint8_t* s = p.data.data();
  for (int by = 0; by < p.h; by += 4)
    for (int bx = 0; bx < p.w; bx += 4) {
      uint8_t alpha[16];
      memset(alpha, 255, 16);
      if (p.format == kDxt3)
        for (int i = 0; i < 16; i++) alpha[i] = uint8_t((s[i / 2] >> (i & 1) * 4 & 15) * 17);
      if (p.format == kDxt5) {
        int a[8] = {s[0], s[1]};
        if (a[0] > a[1]) for (int i = 1; i < 7; i++) a[i + 1] = (a[0] * (7 - i) + a[1] * i) / 7;
        else { for (int i = 1; i < 5; i++) a[i + 1] = (a[0] * (5 - i) + a[1] * i) / 5; a[6] = 0, a[7] = 255; }
        uint64_t bits = 0;
        for (int i = 0; i < 6; i++) bits |= uint64_t(s[2 + i]) << i * 8;
        for (int i = 0; i < 16; i++) alpha[i] = uint8_t(a[bits >> i * 3 & 7]);
      }
      if (p.format != kDxt1) s += 8;
      const int c0 = U16(s), c1 = U16(s + 2);
      int c[4][4];
      for (int k = 0; k < 2; k++) {
        const int v = k ? c1 : c0, r = v >> 11, g = v >> 5 & 63, b = v & 31;
        c[k][0] = r << 3 | r >> 2, c[k][1] = g << 2 | g >> 4, c[k][2] = b << 3 | b >> 2, c[k][3] = 255;
      }
      const bool four = p.format != kDxt1 || c0 > c1;
      for (int k = 0; k < 4; k++) {
        c[2][k] = four ? (2 * c[0][k] + c[1][k]) / 3 : (c[0][k] + c[1][k]) / 2;
        c[3][k] = four ? (c[0][k] + 2 * c[1][k]) / 3 : 0;
      }
      const uint32_t bits = U32(s + 4);
      s += 8;
      for (int i = 0; i < 16; i++) {
        const int x = bx + i % 4, y = by + i / 4;
        if (x >= p.w || y >= p.h) continue;
        const int* q = c[bits >> i * 2 & 3];
        uint8_t* t = &o[(size_t(y) * p.w + x) * 4];
        t[0] = uint8_t(q[0]), t[1] = uint8_t(q[1]), t[2] = uint8_t(q[2]), t[3] = p.format == kDxt1 ? uint8_t(q[3]) : alpha[i];
      }
    }
  return o;
}

namespace {

// A block's colours: the ends along the direction they spread most, then fitted to the choice made, twice.
void ColourBlock(const uint8_t px[16][4], uint8_t* out, bool holes) {
  float mean[3] = {}, cov[6] = {};
  int n = 0;
  for (int i = 0; i < 16; i++) if (!holes || px[i][3] >= 128) { for (int k = 0; k < 3; k++) mean[k] += px[i][k]; n++; }
  auto pack = [](const float* c) {
    auto q = [](float v, int m) { return int(std::clamp(v, 0.f, 255.f) * m / 255 + 0.5f); };
    return q(c[0], 31) << 11 | q(c[1], 63) << 5 | q(c[2], 31);
  };
  auto unpack = [](int v, float* c) { const int r = v >> 11, g = v >> 5 & 63, b = v & 31; c[0] = float(r << 3 | r >> 2), c[1] = float(g << 2 | g >> 4), c[2] = float(b << 3 | b >> 2); };
  if (!n) {  // (nothing to see)
    const uint8_t none[8] = {0, 0, 255, 255, 255, 255, 255, 255};
    return void(memcpy(out, none, 8));
  }
  for (float& m : mean) m /= n;
  for (int i = 0; i < 16; i++) {
    if (holes && px[i][3] < 128) continue;
    const float r = px[i][0] - mean[0], g = px[i][1] - mean[1], b = px[i][2] - mean[2];
    cov[0] += r * r, cov[1] += r * g, cov[2] += r * b, cov[3] += g * g, cov[4] += g * b, cov[5] += b * b;
  }
  float v[3] = {1, 1, 1};
  for (int i = 0; i < 6; i++) {
    const float x = v[0] * cov[0] + v[1] * cov[1] + v[2] * cov[2], y = v[0] * cov[1] + v[1] * cov[3] + v[2] * cov[4], z = v[0] * cov[2] + v[1] * cov[4] + v[2] * cov[5];
    const float m = std::max({std::abs(x), std::abs(y), std::abs(z), 1e-6f});
    v[0] = x / m, v[1] = y / m, v[2] = z / m;
  }
  int lo = -1, hi = -1;
  float least = 0, most = 0;
  for (int i = 0; i < 16; i++) {
    if (holes && px[i][3] < 128) continue;
    const float d = px[i][0] * v[0] + px[i][1] * v[1] + px[i][2] * v[2];
    if (lo < 0 || d < least) least = d, lo = i;
    if (hi < 0 || d > most) most = d, hi = i;
  }
  float a[3], b[3];
  for (int k = 0; k < 3; k++) a[k] = px[hi][k], b[k] = px[lo][k];
  uint32_t bestErr = ~0u, bestBits = 0;
  int best0 = 0, best1 = 0;
  for (int round = 0; round < 3; round++) {
    int c0 = pack(a), c1 = pack(b);
    if (holes ? c0 > c1 : c0 < c1) std::swap(c0, c1);
    float c[4][3];
    unpack(c0, c[0]), unpack(c1, c[1]);
    for (int k = 0; k < 3; k++) c[2][k] = holes ? (c[0][k] + c[1][k]) / 2 : (2 * c[0][k] + c[1][k]) / 3, c[3][k] = holes ? 0 : (c[0][k] + 2 * c[1][k]) / 3;
    uint32_t bits = 0;
    float err = 0, aa = 0, ab = 0, bb = 0, ax[3] = {}, bx[3] = {};
    const int kinds = holes ? 3 : c0 == c1 ? 1 : 4;
    for (int i = 0; i < 16; i++) {
      if (holes && px[i][3] < 128) {
        bits |= 3u << i * 2;
        continue;
      }
      int at = 0;
      float e = 1e30f;
      for (int j = 0; j < kinds; j++) {
        const float r = px[i][0] - c[j][0], g = px[i][1] - c[j][1], l = px[i][2] - c[j][2], d = r * r + g * g + l * l;
        if (d < e) e = d, at = j;
      }
      bits |= uint32_t(at) << i * 2, err += e;
      const float w = at == 0 ? 1 : at == 1 ? 0 : holes ? 0.5f : at == 2 ? 2 / 3.f : 1 / 3.f, u = 1 - w;
      aa += w * w, ab += w * u, bb += u * u;
      for (int k = 0; k < 3; k++) ax[k] += w * px[i][k], bx[k] += u * px[i][k];
    }
    if (uint32_t(err) < bestErr) bestErr = uint32_t(err), bestBits = bits, best0 = c0, best1 = c1;
    const float det = aa * bb - ab * ab;
    if (std::abs(det) < 1e-4f || !bestErr) break;
    for (int k = 0; k < 3; k++) a[k] = (ax[k] * bb - bx[k] * ab) / det, b[k] = (bx[k] * aa - ax[k] * ab) / det;
  }
  if (!holes && best0 == best1) bestBits = 0;  // (equal ends mean holes in DXT1: the first is right in both)
  out[0] = uint8_t(best0), out[1] = uint8_t(best0 >> 8), out[2] = uint8_t(best1), out[3] = uint8_t(best1 >> 8), memcpy(out + 4, &bestBits, 4);
}
void AlphaBlock(const uint8_t px[16][4], uint8_t* out) {
  int lo = 255, hi = 0;
  for (int i = 0; i < 16; i++) lo = std::min<int>(lo, px[i][3]), hi = std::max<int>(hi, px[i][3]);
  out[0] = uint8_t(hi), out[1] = uint8_t(lo);
  uint64_t bits = 0;
  if (hi > lo)
    for (int i = 0; i < 16; i++) {
      const int t = ((px[i][3] - lo) * 14 + (hi - lo)) / (2 * (hi - lo));  // 0 (lo) to 7 (hi)
      bits |= uint64_t(t == 7 ? 0 : t == 0 ? 1 : 8 - t) << i * 3;
    }
  for (int i = 0; i < 6; i++) out[2 + i] = uint8_t(bits >> i * 8);
}

void Encode(const std::vector<uint8_t>& im, int w, int h, int f, Bytes* out) {
  for (int by = 0; by < h; by += 4)
    for (int bx = 0; bx < w; bx += 4) {
      uint8_t px[16][4];
      bool holes = false;
      for (int i = 0; i < 16; i++) {
        memcpy(px[i], &im[(size_t(std::min(by + i / 4, h - 1)) * w + std::min(bx + i % 4, w - 1)) * 4], 4);
        holes |= px[i][3] < 128;
      }
      uint8_t b[16];
      if (f == kDxt3) for (int i = 0; i < 8; i++) b[i] = uint8_t((px[i * 2][3] + 8) / 17 | (px[i * 2 + 1][3] + 8) / 17 << 4);
      else if (f != kDxt1) AlphaBlock(px, b);
      if (f != kAlpha) ColourBlock(px, b + (f == kDxt1 ? 0 : 8), f == kDxt1 && holes);
      out->insert(out->end(), b, b + (f == kDxt1 || f == kAlpha ? 8 : 16));
    }
}
}  // namespace

// Half as large, each side at least 1. Colours count by how much is seen of them.
void Half(std::vector<uint8_t>* im, int* w, int* h, bool sky) {
  const int W = std::max(*w / 2, 1), H = std::max(*h / 2, 1), sx = *w / W, sy = *h / H;
  std::vector<uint8_t> o(size_t(W) * H * 4);
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      int c[3] = {}, a = 0, n = 0, plain[3] = {};
      for (int j = 0; j < sy; j++)
        for (int i = 0; i < sx; i++) {
          const uint8_t* p = &(*im)[(size_t(y * sy + j) * *w + x * sx + i) * 4];
          for (int k = 0; k < 3; k++) c[k] += p[k] * p[3], plain[k] += p[k];
          a += p[3], n++;
        }
      uint8_t* t = &o[(size_t(y) * W + x) * 4];
      for (int k = 0; k < 3; k++) t[k] = uint8_t(a && !sky ? (c[k] + a / 2) / a : (plain[k] + n / 2) / n);
      t[3] = uint8_t((a + n / 2) / n);
    }
  im->swap(o), *w = W, *h = H;
}

void EncodeDxt5(const std::vector<uint8_t>& im, int w, int h, Bytes* out) { Encode(im, w, h, kDxt5, out); }

PackEntry MakeEntry(const Picture& p, bool mips, int side) {
  PackEntry e;
  e.key = p.key;
  std::vector<uint8_t> im = Decode(p);
  int w = p.w, h = p.h;
  // A sky's alpha isn't how much is seen of it but how it glows: its colours count everywhere.
  const bool sky = !p.name.compare(0, 9, "SKY_STYLE");
  while (std::max(w, h) > side) Half(&im, &w, &h, sky);
  const bool asIs = w == p.w && p.format != kArgb;
  e.w = w, e.h = h;
  int f = asIs ? p.format : kDxt5;
  bool white = f == kDxt5 && !sky, any = false;
  for (size_t i = 0; white && i < im.size(); i += 4)
    if (im[i + 3] > 8) any = true, white = im[i] >= 247 && im[i + 1] >= 247 && im[i + 2] >= 247;
  if (white && any) f = kAlpha;  // (half the room)
  e.format = f;
  int most = std::max(w, h);
  for (e.levels = 1; most > 1 && (mips || e.levels < 2); most >>= 1) e.levels++;  // (never drawn much smaller without `mips`)
  Bytes d;
  for (int i = 0; i < e.levels; i++) {
    if (i) Half(&im, &w, &h, sky);
    if (i || !asIs) Encode(im, w, h, f, &d);
    else if (f == kAlpha) for (size_t k = 0; k + 16 <= p.data.size(); k += 16) d.insert(d.end(), p.data.begin() + k, p.data.begin() + k + 8);
    else d = p.data;
  }
  e.size = uint32_t(d.size()), e.packed = Deflate(d.data(), d.size());
  return e;
}
PackEntry LeaveToGame(uint32_t key) {
  PackEntry e;
  e.key = key;
  return e;
}

bool WritePack(const std::string& path, std::vector<PackEntry> e, std::string* err) {
  std::sort(e.begin(), e.end(), [](const PackEntry& a, const PackEntry& b) { return a.key < b.key; });
  Bytes head;
  auto u32 = [&](uint32_t v) { head.insert(head.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4); };
  auto u16 = [&](int v) { head.push_back(uint8_t(v)), head.push_back(uint8_t(v >> 8)); };
  u32('XTSP'), memcpy(head.data(), "PSTX", 4), u32(1), u32(uint32_t(e.size())), u32(0);
  uint32_t at = uint32_t(16 + 40 * e.size());
  for (const PackEntry& x : e) {
    u32(x.key), u32(0);
    for (int v : {x.w, x.h, x.gameW, x.gameH, x.format, x.levels}) u16(v);
    u32(at), u32(uint32_t(x.packed.size())), u32(x.size), u32(x.like), u32(x.blend);
    at += uint32_t(x.packed.size());
  }
  FILE* f = fopen(path.c_str(), "wb");
  bool ok = f && fwrite(head.data(), 1, head.size(), f) == head.size();
  for (const PackEntry& x : e) ok = ok && fwrite(x.packed.data(), 1, x.packed.size(), f) == x.packed.size();
  if ((f && fclose(f)) || !ok) return *err = "can't write the mod's pictures (is the storage full?)", false;
  return true;
}

// ---- files ----

void FilePack::Rename(const std::map<std::string, std::string>& to) {
  std::vector<Item> v;
  for (Item& i : items_)
    if (auto n = to.find(i.name); n != to.end() && n->second.size() <= 47) v.push_back({n->second, i.at, i.size});
  items_.swap(v);
}
bool FilePack::Open(const std::string& path, size_t room) {
  path_ = path, items_.clear(), bad_ = false;
  first_ = std::max<size_t>(4096, (16 + room * 64 + 4095) & ~size_t(4095));
  f_ = fopen(path.c_str(), "wb");
  const Bytes zero(first_);
  at_ = first_;
  return f_ && fwrite(zero.data(), 1, zero.size(), f_) == zero.size();
}
bool FilePack::Add(const std::string& name, const uint8_t* d, size_t n) {
  if (!f_ || name.size() > 47 || 16 + (items_.size() + 1) * 64 > first_) return bad_ = true, false;
  items_.push_back({name, at_, n});
  static const uint8_t zero[64] = {};
  const size_t pad = (64 - n % 64) % 64;
  if (fwrite(d, 1, n, f_) != n || fwrite(zero, 1, pad, f_) != pad) bad_ = true;
  at_ += n + pad;
  return !bad_;
}
bool FilePack::Start(const std::string& name) { return Add(name, nullptr, 0); }
bool FilePack::More(const uint8_t* d, size_t n) {
  if (!f_ || items_.empty() || fwrite(d, 1, n, f_) != n) return bad_ = true, false;
  items_.back().size += n, at_ += n;
  static const uint8_t zero[64] = {};
  if (const size_t pad = (64 - n % 64) % 64; pad) bad_ |= fwrite(zero, 1, pad, f_) != pad, at_ += pad;  // (so only the last may be odd)
  return !bad_;
}
bool FilePack::Close(std::string* err) {
  if (!f_) return *err = "can't write the mod's files (is the storage full?)", false;
  std::sort(items_.begin(), items_.end(), [](const Item& a, const Item& b) { return a.name < b.name; });
  Bytes head(16 + items_.size() * 64);
  const uint32_t n[2] = {1, uint32_t(items_.size())};
  memcpy(head.data(), "PSFP", 4), memcpy(&head[4], n, 8);
  for (size_t i = 0; i < items_.size(); i++) {
    memcpy(&head[16 + i * 64], items_[i].name.data(), items_[i].name.size());
    memcpy(&head[64 + i * 64], &items_[i].at, 8), memcpy(&head[72 + i * 64], &items_[i].size, 8);
  }
  bad_ |= fseek(f_, 0, SEEK_SET) || fwrite(head.data(), 1, head.size(), f_) != head.size();
  bad_ |= fclose(f_) != 0, f_ = nullptr;
  if (bad_) return *err = "can't write the mod's files (is the storage full?)", false;
  return true;
}
FilePack::~FilePack() {
  if (f_) fclose(f_);
}

}  // namespace modbuild
