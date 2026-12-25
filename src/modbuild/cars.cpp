#include "cars.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "deflate.h"

namespace modbuild {
namespace {

uint32_t U32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
int16_t I16(const uint8_t* p) { int16_t v; memcpy(&v, p, 2); return v; }
void Put32(Bytes& b, uint32_t v) { b.insert(b.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4); }
void Set32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
void Fill(Bytes& b, size_t to, uint8_t with) { b.resize((b.size() + to - 1) / to * to, with); }
void Be16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8), p[1] = uint8_t(v); }
void Be32(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 24), p[1] = uint8_t(v >> 16), p[2] = uint8_t(v >> 8), p[3] = uint8_t(v); }

struct Part { uint32_t key, at, stored, size, flags, last; };
// The table of a file's parts, each packed on its own: 24 bytes each.
bool PartTable(const Bytes& d, uint32_t id, size_t* table, std::vector<Part>* out) {
  bool found = false;
  auto walk = [&](auto&& self, size_t o, size_t e, int depth) -> void {
    while (o + 8 <= e && !found) {
      const uint32_t i = U32(&d[o]);
      const size_t s = U32(&d[o + 4]);
      if (s > e - o - 8) return;
      if (i == id) {
        found = true, *table = o + 8;
        for (size_t k = 0; k + 24 <= s; k += 24) {
          Part p;
          memcpy(&p, &d[o + 8 + k], 24), out->push_back(p);
        }
        return;
      }
      if (i & 0x80000000 && depth < 6) self(self, o + 8, o + 8 + s, depth + 1);
      o += 8 + s;
    }
  };
  walk(walk, 0, d.size(), 0);
  for (const Part& p : *out)
    if (p.at > d.size() || p.stored > d.size() - p.at) return false;
  return found && !out->empty();
}

// ---- shapes ----

bool Sub(const uint8_t* B, uint8_t* x) {  // a material's piece of a mesh: 256 bytes
  auto p = [&](int i) { return U32(B + i * 4); };
  if (p(28) != 0x80200000 || p(27) % 32) return false;
  memset(x, 0, 256);
  auto w = [&](int i, uint32_t v) { Set32(x + i * 4, v); };
  w(9, p(27) / 32 * 24), w(10, 0x80180000), w(11, p(0)), w(12, p(1)), w(13, p(15)), w(14, p(16)), w(15, p(17));
  x[68] = B[59], x[69] = B[58];
  for (int i = 0; i < 9; i++) w(19 + i, p(3 + i));
  for (int i = 0; i < 10; i++) w(28 + i, p(35 + i)), w(38 + i, p(45 + i));
  memcpy(x + 192, B + 48, 3), memset(x + 195, 255, 7), x[202] = B[97];
  w(58, p(33));
  return true;
}
void Vertex(const uint8_t* s, uint8_t* o) {  // 32 bytes -> 24
  for (int i = 0; i < 4; i++) Be16(o + i * 2, HalfFloat(float(I16(s + i * 2) / 32767.0 * 10)));
  auto dir = [](const uint8_t* q, uint8_t* t) {
    uint32_t v = 0;
    for (int i = 0; i < 3; i++) v |= (uint32_t(int(std::nearbyint(I16(q + i * 2) / 32767.0 * 511))) & 1023) << i * 10;
    const int w = I16(q + 6);
    Be32(t, v | (w > 0 ? 1u : w < 0 ? 3u : 0u) << 30);
  };
  dir(s + 16, o + 8), dir(s + 24, o + 12);
  o[16] = s[15], o[17] = s[12], o[18] = s[13], o[19] = s[14];
  for (int i = 0; i < 2; i++) Be16(o + 20 + i * 2, HalfFloat(float(I16(s + 8 + i * 2) / 1024.0)));
}

bool Remesh(const Bytes& b, Bytes* res, std::string* why) {
  Bytes& out = *res;
  out.reserve(b.size());
  const uint8_t* subs = nullptr;
  size_t n = 0, vi = 0;
  auto find = [&](auto&& self, size_t o, size_t e) -> void {
    while (o + 8 <= e && !subs) {
      const uint32_t i = U32(&b[o]);
      const size_t s = U32(&b[o + 4]);
      if (s > e - o - 8) return;
      if (i == 0x134902) subs = &b[o + 8] + s % 256, n = s / 256;
      else if (i & 0x80000000) self(self, o + 8, o + 8 + s);
      o += 8 + s;
    }
  };
  find(find, 0, b.size());
  bool ok = true;
  auto bad = [&](const char* w) { ok = false; if (why->empty()) *why = w; };
  auto walk = [&](auto&& self, size_t o, size_t e, int depth) -> void {
    while (ok && o + 8 <= e) {
      const uint32_t i = U32(&b[o]);
      const size_t s = U32(&b[o + 4]), a = o + 8, h = out.size();
      if (s > e - a || depth > 12) return bad("a part's chunks");
      const uint8_t* d = b.data() + a;
      Put32(out, i == 0x134900 ? 0x134D00 : i == 0x134901 ? 0x134D01 : i == 0x134902 ? 0x134D02 : i == 0x134903 ? 0x134D03 : i), Put32(out, 0);
      if (i & 0x80000000) {
        self(self, a, a + s, depth + 1);
      } else if (i == 0x134900) {
        if (s < 72) return bad("a mesh's header");
        Fill(out, 16, 0x11);
        uint32_t q[18], x[23] = {};
        memcpy(q, d + s - 72, 72);
        x[2] = q[2] == 48 ? 19 : q[2], x[3] = q[3], x[4] = q[4], x[18] = q[12], x[21] = q[16];
        out.insert(out.end(), reinterpret_cast<uint8_t*>(x), reinterpret_cast<uint8_t*>(x + 23));
      } else if (i == 0x134902) {
        Fill(out, 128, 0x11);
        for (size_t k = 0; k < n; k++) {
          uint8_t x[256];
          if (!Sub(subs + k * 256, x)) return bad("vertices of another kind");
          out.insert(out.end(), x, x + 256);
        }
      } else if (i == 0x134901) {
        Fill(out, 128, 0x11);
        if (vi >= n) return bad("more vertices than pieces");
        const size_t z = U32(subs + vi++ * 256 + 108);
        if (z > s || z % 32) return bad("a mesh's vertices");
        const size_t at = out.size();
        out.resize(at + z / 32 * 24);
        for (size_t k = 0; k < z / 32; k++) Vertex(d + s - z + k * 32, &out[at + k * 24]);
      } else if (i == 0x134903) {
        Fill(out, 32, 0x11);
        size_t most = 0;
        for (size_t k = 0; k < n; k++) most = std::max<size_t>(most, U32(subs + k * 256 + 4));
        most *= 2;
        const size_t up = (most + 3) & ~size_t(3), k = s >= up ? s - up : 0, z = std::min(most, s - k) & ~size_t(1), at = out.size();
        out.resize(at + z);
        for (size_t j = 0; j < z; j += 2) out[at + j] = d[k + j + 1], out[at + j + 1] = d[k + j];
        Fill(out, 4, 0);
      } else if (i == 0x134F01) {
        size_t k = s, last = s;
        for (size_t j = 0; j + 4 <= s; j += 4) {
          if (U32(d + j) == (s - j - 4) / 4 && (s - j) % 4 == 0) last = j;
          if (std::any_of(d + j, d + j + 4, [](uint8_t c) { return c != 0x11; })) break;
        }
        if ((k = last) == s) return bad("a mesh's list");
        Fill(out, 128, 0x11), out.insert(out.end(), d + k, d + s);
      } else {
        out.insert(out.end(), d, d + s);
      }
      Set32(&out[h + 4], uint32_t(out.size() - h - 8));
      o = a + s;
    }
  };
  walk(walk, 0, b.size(), 0);
  return ok;
}

// ---- pictures ----

size_t TiledAt(int x, int y, int lg, int pitch) {
  const int mac = ((x >> 5) + (y >> 5) * (pitch >> 5)) << (lg + 7), mic = ((x & 7) + ((y & 0xE) << 2)) << lg;
  const int o = mac + ((mic & ~0xF) << 1) + (mic & 0xF) + ((y & 1) << 4);
  return size_t(((o & ~0x1FF) << 3) + ((y & 16) << 7) + ((o & 0x1C0) << 2) + (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (o & 0x3F));
}
void Tile(const uint8_t* s, int w, int h, int bytes, Bytes* out) {  // a level's blocks
  const int bw = std::max(1, (w + 3) / 4), bh = std::max(1, (h + 3) / 4), pitch = (bw + 31) & ~31, lg = bytes == 8 ? 3 : 4;
  const size_t at = out->size();
  out->resize(at + size_t(pitch) * ((bh + 31) & ~31) * bytes);
  for (int y = 0; y < bh; y++)
    for (int x = 0; x < bw; x++) {
      uint8_t* d = &(*out)[at + TiledAt(x, y, lg, pitch)];
      for (int k = 0; k < bytes; k += 2, s += 2) d[k] = s[1], d[k + 1] = s[0];
    }
}
void OneChannel(const uint8_t* v, uint8_t* o) {  // 16 values (every 4th byte) -> 8 bytes
  int hi = 0, lo = 255;
  for (int i = 0; i < 16; i++) hi = std::max<int>(hi, v[i * 4]), lo = std::min<int>(lo, v[i * 4]);
  if (hi == lo && lo) lo--;
  if (hi == lo) hi++;
  o[0] = uint8_t(hi), o[1] = uint8_t(lo);
  uint64_t bits = 0;
  for (int i = 0; i < 16; i++) {
    const int t = ((v[i * 4] - lo) * 14 + (hi - lo)) / (2 * (hi - lo));
    bits |= uint64_t(t >= 7 ? 0 : t == 0 ? 1 : 8 - t) << i * 3;
  }
  for (int i = 0; i < 6; i++) o[2 + i] = uint8_t(bits >> i * 8);
}
// A normal map keeps its x and y, each as well as an alpha channel.
Bytes Normals(const std::vector<uint8_t>& px, int w, int h) {
  Bytes o;
  for (int y = 0; y < h; y += 4)
    for (int x = 0; x < w; x += 4) {
      uint8_t b[64], d[16];
      for (int i = 0; i < 16; i++) memcpy(b + i * 4, &px[(size_t(std::min(y + i / 4, h - 1)) * w + std::min(x + i % 4, w - 1)) * 4], 4);
      OneChannel(b, d), OneChannel(b + 1, d + 8), o.insert(o.end(), d, d + 16);
    }
  return o;
}

constexpr size_t kPlatformPart = 0x7C;  // of a car's texture, however long its name is (up to 35)

bool OnePicture(const Bytes& b, Bytes* out, std::string* why) {
  const auto bad = [&](const char* w) { return *why = w, false; };
  if (b.size() < 0x108) return bad("a picture ends too early");
  Picture p;
  size_t at = std::max<size_t>(0x68, (size_t(89) + b[88] + 3) & ~size_t(3));
  for (; at < 0xE0 && !p.format; at += 4) {
    const uint32_t cc = U32(&b[at]);
    p.format = !memcmp(&b[at], "DXT1", 4) ? kDxt1 : !memcmp(&b[at], "DXT3", 4) ? kDxt3 : !memcmp(&b[at], "DXT5", 4) ? kDxt5 : cc == 21 ? kArgb : 0;
  }
  uint16_t w, h;
  memcpy(&w, &b[40], 2), memcpy(&h, &b[42], 2);
  p.w = w, p.h = h;
  if (!p.format || !w || !h || w > 4096 || h > 4096) return bad("a picture of another kind");
  int mips = std::max<int>(1, b[50]);
  Bytes d(b.begin() + 0x100, b.end());
  if (p.format == kArgb) {  // (these get packed: DXT5, one level)
    p.data = d;
    if (d.size() < size_t(w) * h * 4) return bad("a picture ends too early");
    d.clear(), EncodeDxt5(Decode(p), w, h, &d), p.format = kDxt5, mips = 1;
  }
  const size_t nameEnd = 89 + b[88];
  if (nameEnd > kPlatformPart) return bad("a picture's name is too long");
  std::string name(reinterpret_cast<const char*>(&b[89]), strnlen(reinterpret_cast<const char*>(&b[89]), b[88]));
  const bool normal = name.size() > 2 && !name.compare(name.size() - 2, 2, "_N");
  const int bytes = p.format == kDxt1 ? 8 : 16;
  Bytes tiled;
  size_t from = 0, first = 0;
  int levels = 0;
  for (int i = 0; i < mips; i++) {
    const int lw = w >> i, lh = h >> i;
    if (i && std::min(lw, lh) < 32) break;
    const size_t n = size_t((lw + 3) / 4) * ((lh + 3) / 4) * bytes;
    if (from + n > d.size()) break;
    if (normal) {
      Picture q;
      q.w = lw, q.h = lh, q.format = p.format, q.data.assign(d.begin() + from, d.begin() + from + n);
      Tile(Normals(Decode(q), lw, lh).data(), lw, lh, 16, &tiled);
    } else {
      Tile(&d[from], lw, lh, bytes, &tiled);
    }
    if (!i) first = tiled.size();
    from += n, levels++;
  }
  if (!levels) return bad("a picture ends too early");
  out->assign(b.begin(), b.begin() + nameEnd);
  Set32(&(*out)[28], uint32_t(tiled.size())), Set32(&(*out)[32], 0), Set32(&(*out)[36], uint32_t(first));
  (*out)[46] = normal ? 0x27 : p.format == kDxt1 ? 0x22 : p.format == kDxt3 ? 0x24 : 0x26, (*out)[50] = uint8_t(levels);
  out->resize(kPlatformPart);
  for (int i = 0; i < 8; i++) Put32(*out, i == 5 ? 0x1A200100u | (normal ? 0x71 : 0x40 | p.format) : 0);
  out->resize(0x1000), out->insert(out->end(), tiled.begin(), tiled.end());
  return true;
}

}  // namespace

PackEntry NormalEntry(const Picture& p) {
  PackEntry e;
  e.key = p.key, e.w = p.w, e.h = p.h, e.format = kDxn;
  std::vector<uint8_t> im = Decode(p);
  for (size_t i = 3; i < im.size(); i += 4) im[i] = 255;
  int w = p.w, h = p.h;
  Bytes d;
  for (;; Half(&im, &w, &h)) {
    const Bytes n = Normals(im, w, h);
    d.insert(d.end(), n.begin(), n.end()), e.levels++;
    if (std::max(w, h) == 1) break;
  }
  e.size = uint32_t(d.size()), e.packed = Deflate(d.data(), d.size());
  return e;
}

uint16_t HalfFloat(float f) {  // to the nearest, halves to even
  uint32_t x;
  memcpy(&x, &f, 4);
  const uint32_t sign = x >> 16 & 0x8000;
  x &= 0x7FFFFFFF;
  if (x >= 0x47800000) return uint16_t(sign | 0x7C00);
  if (x < 0x38800000) {  // (small ones: units of 2^-24)
    float a;
    memcpy(&a, &x, 4);
    return uint16_t(sign | uint32_t(std::nearbyint(a * 16777216.f)));
  }
  const uint32_t r = x & 0x1FFF;
  uint32_t v = (x >> 13) - (112u << 10);
  if (r > 0x1000 || (r == 0x1000 && v & 1)) v++;
  return uint16_t(sign | v);
}

// A piece as these files have them: blocks of 32768, the first of them last. The game unpacks in place, from the last in
// the file, and stops at the one that goes to 0.
Bytes PackPiece(const Bytes& b) {
  Bytes o;
  std::vector<size_t> at;
  for (size_t a = 32768; a < b.size(); a += 32768) at.push_back(a);
  at.push_back(0);
  for (size_t a : at) {
    const Bytes s(b.begin() + a, b.begin() + std::min(b.size(), a + 32768));
    Bytes c = PackRef(s);
    Fill(c, 4, 0);
    const size_t start = o.size();
    for (uint32_t v : {0x55441122u, uint32_t(s.size()), uint32_t(c.size() + 24), uint32_t(a), uint32_t(start), 0u}) Put32(o, v);
    o.insert(o.end(), c.begin(), c.end());
  }
  return o;
}

bool CarGeometry(const Bytes& in, Bytes* out, std::string* why) {
  std::vector<Part> p;
  size_t table;
  why->clear();
  if (!PartTable(in, 0x134004, &table, &p)) return *why = "no table of parts", false;
  size_t head = in.size();
  std::vector<size_t> order;
  std::vector<size_t> doubles;  // (one car's table names three parts twice, the second time without a place)
  for (size_t i = 0; i < p.size(); i++) {
    if (p[i].at < table) doubles.push_back(i);
    else head = std::min<size_t>(head, p[i].at), order.push_back(i);
  }
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return p[a].at < p[b].at; });
  if (table + p.size() * 24 > head) return *why = "the table of parts", false;
  out->assign(in.begin(), in.begin() + head);
  std::vector<size_t> damaged;
  for (size_t i : order) {
    Bytes b, n;
    const uint8_t* s = in.data() + p[i].at;
    if (p[i].stored >= 4 && U32(s) == 0x80134010) b.assign(s, s + p[i].stored);
    else if (!UnpackAny(s, p[i].stored, &b)) {
      // One car has a part that is damaged in the download: the car goes without it, as it does without a part it never had.
      if (damaged.size() >= 2) return *why = "its parts are damaged", false;
      damaged.push_back(i);
      continue;
    }
    if (!Remesh(b, &n, why)) return false;
    Fill(*out, 128, 0);
    const Bytes c = p[i].flags & 0x200 ? PackPiece(n) : n;
    const Part q{p[i].key, uint32_t(out->size()), uint32_t(c.size()), uint32_t(n.size()), p[i].flags, p[i].last};
    memcpy(&(*out)[table + i * 24], &q, 24), out->insert(out->end(), c.begin(), c.end());
  }
  for (size_t i : damaged) {  // (the table is in order of the names: one next to it, that nobody asks for)
    const size_t other = i ? i - 1 : 1;
    if (other >= p.size() || std::count(damaged.begin(), damaged.end(), other)) return *why = "its parts are damaged", false;
    memcpy(&(*out)[table + i * 24], &(*out)[table + other * 24], 24), Set32(&(*out)[table + i * 24], p[i].key + 1);
  }
  for (size_t i : doubles) {
    const auto it = std::find_if(order.begin(), order.end(), [&](size_t k) { return p[k].key == p[i].key; });
    if (it == order.end()) return *why = "a part without a place", false;
    memcpy(&(*out)[table + i * 24], &(*out)[table + *it * 24], 24);
  }
  Fill(*out, 128, 0), Set32(&(*out)[4], uint32_t(out->size() - 8));
  return true;
}

bool CarTextures(const Bytes& in, Bytes* out, std::string* why) {
  Bytes P = in;
  why->clear();
  if (P.size() > 8 && U32(P.data()) == 0xB3300001) P[0] = 0;  // (some tools' packs)
  std::vector<Part> t;
  size_t table, px = 0;
  if (!PartTable(P, 0x33310003, &table, &t)) return *why = "no table of pictures", false;
  std::vector<size_t> holds;  // the chunks around the pictures
  auto walk = [&](auto&& self, size_t o, size_t e) -> bool {
    while (o + 8 <= e) {
      const uint32_t i = U32(&P[o]);
      const size_t s = U32(&P[o + 4]);
      if (s > e - o - 8) return false;
      if (i == 0x33320002) return px = o + 8, true;
      if ((i == 0xB3300000 || i == 0xB3320000) && self(self, o + 8, o + 8 + s)) return holds.push_back(o + 8), true;
      o += 8 + s;
    }
    return false;
  };
  if (!walk(walk, 0, P.size()) || table + t.size() * 24 > px) return *why = "no pictures", false;
  std::vector<Bytes> made(t.size());
  std::vector<size_t> byPlace, byFile;
  std::vector<uint32_t> place(t.size());
  for (size_t i = 0; i < t.size(); i++) {
    Bytes b;
    if (!UnpackAny(&P[t[i].at], t[i].stored, &b)) return *why = "a picture isn't packed in a way we know", false;
    if (!OnePicture(b, &made[i], why)) return false;
    place[i] = U32(&b[20]), byPlace.push_back(i), byFile.push_back(i);
  }
  std::stable_sort(byPlace.begin(), byPlace.end(), [&](size_t a, size_t b) { return place[a] < place[b]; });
  std::stable_sort(byFile.begin(), byFile.end(), [&](size_t a, size_t b) { return t[a].at < t[b].at; });
  uint32_t at = 0;
  for (size_t i : byPlace) Set32(&made[i][20], at), at += uint32_t(made[i].size() - 0x1000);
  out->assign(P.begin(), P.begin() + px);
  Set32(&(*out)[px - 8], 0x33320003), Fill(*out, 128, 0x11);
  for (size_t i : byFile) {
    Fill(*out, 64, 0);
    const Bytes c = PackPiece(made[i]);
    const Part q{t[i].key, uint32_t(out->size()), uint32_t(c.size()), uint32_t(made[i].size()), t[i].flags, t[i].last};
    memcpy(&(*out)[table + i * 24], &q, 24), out->insert(out->end(), c.begin(), c.end());
  }
  Fill(*out, 128, 0);
  holds.push_back(px);
  for (size_t a : holds) Set32(&(*out)[a - 4], uint32_t(out->size() - a));
  return true;
}

}  // namespace modbuild
