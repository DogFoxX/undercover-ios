#include "world.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "cars.h"
#include "db.h"

namespace modbuild {
namespace {

#include "world.inc"

uint32_t U32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
int16_t I16(const uint8_t* p) { int16_t v; memcpy(&v, p, 2); return v; }
void Set32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
void Put32(Bytes& b, uint32_t v) { b.insert(b.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4); }
void Be16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8), p[1] = uint8_t(v); }
void Be32(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 24), p[1] = uint8_t(v >> 16), p[2] = uint8_t(v >> 8), p[3] = uint8_t(v); }

constexpr uint32_t kSolid = 0x80134010, kSolids = 0x80134000, kHead = 0x00134011;

// The key of a solid (its data, without the chunk's 8 bytes): in its first header, which starts after some padding. 0: not found.
uint32_t KeyOf(const uint8_t* d, size_t n) {
  for (size_t o = 0; o + 8 <= n;) {
    const size_t s = U32(d + o + 4);
    if (s > n - o - 8) return 0;
    if (U32(d + o) == kHead) {
      size_t k = 0;
      while (k < 16 && k < s && d[o + 8 + k] == 0x11) k++;
      return k + 20 <= s ? U32(d + o + 8 + k + 16) : 0;
    }
    o += 8 + s;
  }
  return 0;
}
template <class F>
void EachSolid(const uint8_t* d, size_t o, size_t e, F got, int depth = 0) {
  while (o + 8 <= e) {
    const uint32_t i = U32(d + o);
    const size_t s = U32(d + o + 4);
    if (s > e - o - 8) return;
    if (i == kSolid) got(KeyOf(d + o + 8, s), o, 8 + s);
    else if (i & 0x80000000 && depth < 8) EachSolid(d, o + 8, o + 8 + s, got, depth + 1);
    o += 8 + s;
  }
}

// ---- a piece as the 360 has it ----

int StrideOf(uint32_t material, int pc) {
  for (auto& s : kStrides)
    if (s.material == material && s.pc == pc) return s.x360;
  return 0;
}
// What a vertex is made of: f a float, c a colour, s two shorts (halves here), n four shorts (a direction).
const char* LayoutOf(int pc, int x360) {
  switch (pc << 8 | x360) {
    case 20 << 8 | 20: return "ffffs";
    case 24 << 8 | 24: return "ffffcs";
    case 32 << 8 | 28: return "ffffcsn";
    case 36 << 8 | 32: return "ffffcssn";
    case 40 << 8 | 32: return "ffffcsnn";
    case 44 << 8 | 36: return "ffffcssnn";
    case 48 << 8 | 44: return "ffffffffffn";
  }
  return nullptr;
}
void Vertices(const uint8_t* s, size_t n, const char* layout, Bytes* out) {
  for (const uint8_t* e = s + n; s < e;) {
    for (const char* l = layout; *l; l++) {
      uint8_t o[4];
      if (*l == 'f') Be32(o, U32(s)), s += 4;
      else if (*l == 'c') o[0] = s[3], o[1] = s[0], o[2] = s[1], o[3] = s[2], s += 4;
      else if (*l == 's') Be16(o, HalfFloat(float(I16(s)) / 1024)), Be16(o + 2, HalfFloat(float(I16(s + 2)) / 1024)), s += 4;
      else {
        uint32_t v = 0;
        for (int i = 0; i < 3; i++) v |= (uint32_t(int(I16(s + i * 2) / 32767.0 * 511)) & 1023) << i * 10;
        const int w = I16(s + 6);
        Be32(o, v | (w > 0 ? 1u : w < 0 ? 3u : 0u) << 30), s += 8;
      }
      out->insert(out->end(), o, o + 4);
    }
  }
}
bool Sub(const uint8_t* B, uint8_t* x, int* pc, const char** layout) {
  auto p = [&](int i) { return U32(B + i * 4); };
  *pc = p(28) >> 16 & 255;
  const int xs = StrideOf(p(33), *pc);
  if (!xs || !(*layout = LayoutOf(*pc, xs)) || p(27) % *pc) return false;
  memset(x, 0, 256);
  auto w = [&](int i, uint32_t v) { Set32(x + i * 4, v); };
  w(9, p(27) / *pc * xs), w(10, 0x80000000 | uint32_t(xs) << 16), w(11, p(0)), w(12, p(1)), w(13, p(15)), w(14, p(16)), w(15, p(17)), w(18, p(2));
  x[68] = B[59], x[69] = B[58];
  for (int i = 0; i < 9; i++) w(19 + i, p(3 + i));
  for (int i = 0; i < 10; i++) w(28 + i, p(35 + i)), w(38 + i, p(45 + i));
  memcpy(x + 192, B + 48, 8), x[200] = x[201] = 255, x[202] = B[97];
  w(58, p(33));
  return true;
}
// `at`: the place its first byte gets, for some of it is aligned.
bool Remesh(const Bytes& b, size_t at, Bytes* res) {
  Bytes& out = *res;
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
  find(find, 8, b.size());
  auto align = [&](size_t k) { while ((at + out.size()) % k) out.push_back(0x11); };
  auto padding = [](const uint8_t* d, size_t s) { size_t k = 0; while (k < s && d[k] == 0x11) k++; return k & ~size_t(3); };
  auto walk = [&](auto&& self, size_t o, size_t e, int depth) -> bool {
    while (o + 8 <= e) {
      const uint32_t i = U32(&b[o]);
      const size_t s = U32(&b[o + 4]), a = o + 8, h = out.size();
      if (s > e - a || depth > 12) return false;
      const uint8_t* d = b.data() + a;
      Put32(out, i >= 0x134900 && i <= 0x134903 ? i + 0x400 : i), Put32(out, 0);
      if (i & 0x80000000) {
        if (!self(self, a, a + s, depth + 1)) return false;
      } else if (i == 0x134900) {
        if (s < 72) return false;
        align(16);
        uint32_t q[18], x[23] = {};
        memcpy(q, d + s - 72, 72);
        x[2] = q[2] == 48 ? 19 : q[2], x[3] = q[3], x[4] = q[4], x[18] = q[12], x[21] = q[16];
        for (uint32_t v : x) Put32(out, v);
      } else if (i == 0x134902) {
        align(128);
        for (size_t k = 0; k < n; k++) {
          uint8_t x[256];
          int pc;
          const char* l;
          if (!Sub(subs + k * 256, x, &pc, &l)) return false;
          out.insert(out.end(), x, x + 256);
        }
      } else if (i == 0x134901) {
        align(128);
        if (vi >= n) return false;
        const uint8_t* t = subs + vi++ * 256;
        const size_t z = U32(t + 108);
        uint8_t x[256];
        int pc;
        const char* l;
        if (z > s || !Sub(t, x, &pc, &l)) return false;
        Vertices(d + s - z, z, l, &out);
      } else if (i == 0x134903) {  // (a second, shorter list can follow that the header doesn't count: all of it)
        align(32);
        for (size_t k = padding(d, s); k + 2 <= s; k += 2) out.push_back(d[k + 1]), out.push_back(d[k]);
        while (out.size() % 4) out.push_back(0);
      } else if (i == 0x134F01) {
        size_t from = s;
        for (size_t j = 0; j + 4 <= s; j += 4) {
          if (size_t(U32(d + j)) * 4 + 4 == s - j) from = j;
          if (U32(d + j) != 0x11111111) break;
        }
        if (from == s) return false;
        align(128), out.insert(out.end(), d + from, d + s);
      } else if (i >= kHead && i <= 0x13401A && i != 0x134014 && i != 0x134016) {
        const size_t k = padding(d, std::min<size_t>(s, 128));
        if (i == kHead || k) align(16);
        out.insert(out.end(), d + k, d + s);
      } else {
        out.insert(out.end(), d, d + s);
      }
      Set32(&out[h + 4], uint32_t(out.size() - h - 8));
      o = a + s;
    }
    return true;
  };
  out.assign(b.begin(), b.begin() + 8);
  if (!walk(walk, 8, b.size(), 0)) return false;
  Set32(&out[4], uint32_t(out.size() - 8));
  return true;
}

// A section with its pieces changed. What comes after one stays as aligned as it was.
int Rebuild(const Bytes& b, const Solids& want, Bytes* res, int* failed) {
  Bytes& out = *res;
  int done = 0;
  auto keep = [&](size_t m, size_t was) {
    size_t k = (was - out.size()) % m;
    if (!k) return;
    if (k < 8) k += m;
    Put32(out, 0), Put32(out, uint32_t(k - 8)), out.resize(out.size() + k - 8);
  };
  size_t o = 0;
  while (o + 8 <= b.size()) {
    const uint32_t i = U32(&b[o]);
    const size_t e = o + 8 + U32(&b[o + 4]);
    if (e > b.size()) break;
    if (i == kSolids) {
      const size_t h = out.size();
      out.insert(out.end(), b.begin() + o, b.begin() + o + 8);
      for (size_t p = o + 8; p + 8 <= e;) {
        const size_t q = p + 8 + U32(&b[p + 4]);
        if (q > e) break;
        auto w = U32(&b[p]) == kSolid ? want.find(KeyOf(&b[p + 8], q - p - 8)) : want.end();
        Bytes m;
        if (w != want.end() && !Remesh(w->second, out.size(), &m)) ++*failed, w = want.end();
        if (w != want.end()) out.insert(out.end(), m.begin(), m.end()), keep(128, q), done++;
        else out.insert(out.end(), b.begin() + p, b.begin() + q);
        p = q;
      }
      Set32(&out[h + 4], uint32_t(out.size() - h - 8));
    } else {
      if (done && i) keep(4096, o);
      out.insert(out.end(), b.begin() + o, b.begin() + e);
    }
    o = e;
  }
  out.insert(out.end(), b.begin() + o, b.end());
  return done;
}

void Chunk(Bytes& b, uint32_t id, const Bytes& d) { Put32(b, id), Put32(b, uint32_t(d.size())), b.insert(b.end(), d.begin(), d.end()); }

struct Animation {
  std::string name;
  uint8_t speed = 0, base = 0;
  std::vector<std::string> frames;
};
// The export's animations stand before its first texture: name, its hash, speed, time base, number of frames, their names.
std::vector<Animation> Animations(const Bytes& b) {
  std::vector<Animation> r;
  size_t e = 5;
  while (e + 4 <= b.size() && memcmp(&b[e], "gMpB", 4)) e++;
  for (size_t o = 0; o < e;) {
    size_t z = o;
    while (z < e && (isupper(b[z]) || isdigit(b[z]) || b[z] == '_')) z++;
    if (z - o >= 5 && !b[z] && z + 8 < b.size()) {
      Animation a;
      a.name.assign(b.begin() + o, b.begin() + z);
      if (U32(&b[z + 1]) == FileHash(a.name)) {
        a.speed = b[z + 5], a.base = b[z + 6];
        size_t q = z + 8;
        for (int n = b[z + 7]; n && q < b.size(); n--) {
          size_t t = q;
          while (t < b.size() && b[t]) t++;
          a.frames.emplace_back(b.begin() + q, b.begin() + t), q = t + 1;
        }
        r.push_back(std::move(a));
        o = q;
        continue;
      }
    }
    o = z + 1;
  }
  return r;
}

}  // namespace

void ReadSolids(const Bytes& f, Solids* out) {
  EachSolid(f.data(), 0, f.size(), [&](uint32_t key, size_t o, size_t n) {
    if (key) (*out)[key].assign(f.begin() + o, f.begin() + o + n);
  });
}

bool WriteWorld(const Solids& s, const GameDisc& g, FilePack* out, Work& w, double work, Log& log) {
  constexpr size_t kTable = 356528 + 8, kEntry = 92, kCount = 403788 / kEntry;
  const std::string stream = "TRACKS\\STREAML8R_MW2.BUN";
  Bytes list = g.Read("TRACKS\\L8R_MW2.BUN", false);
  if (list.size() < kTable + kCount * kEntry || !g.Has(stream)) return w.Fail("the game's map isn't as expected"), false;
  std::map<uint32_t, size_t> at;
  for (size_t i = 0; i < kCount; i++) at[U32(&list[kTable + i * kEntry])] = kTable + i * kEntry;
  std::mutex m;
  uint64_t place = 0;
  int pieces = 0, failed = 0, changed = 0;
  if (!out->Start("world\\sections")) return w.Fail("can't write the mod's files (is the storage full?)"), false;
  Parallel(std::size(kSections), [&](size_t k) {
    if (w.stopped()) return;
    const auto r = at.find(kSections[k]);
    Bytes b, u, made;
    int bad = 0, n = 0;
    if (r != at.end() && g.ReadPart(stream, U32(&list[r->second + 20]), U32(&list[r->second + 28]), &b) && UnpackAny(b.data(), b.size(), &u))
      n = Rebuild(u, s, &made, &bad);
    if (n) {
      Bytes c = PackPiece(made);
      const uint32_t size = uint32_t(c.size());
      c.resize((c.size() + 2047) & ~size_t(2047));
      std::lock_guard<std::mutex> l(m);
      const uint32_t v[4] = {uint32_t(kWorldAt + place), uint32_t(made.size()), size, uint32_t(made.size())};
      memcpy(&list[r->second + 20], v, 16);
      if (!out->More(c.data(), c.size())) w.Fail("can't write the mod's files (is the storage full?)");
      place += c.size(), changed++;
    }
    {
      std::lock_guard<std::mutex> l(m);
      pieces += n, failed += bad;
    }
    w.Did(work / std::size(kSections));
  });
  log("world: %d of %zu sections changed, %d pieces, %d left as they are", changed, std::size(kSections), pieces, failed);
  if (w.stopped() || !changed) return false;
  return out->Add("world\\list", list.data(), list.size()) || (w.Fail("can't write the mod's files (is the storage full?)"), false);
}

void WorldPictures(const std::string& name, const Bytes& file, std::vector<PackEntry>* out) {
  std::vector<Picture> v;
  ReadPictures(name, file.data(), file.size(), {}, &v);
  for (Picture& p : v) {
    if (p.format == kArgb && p.w == 1) {  // (one column: the least a block has)
      Bytes d;
      for (size_t i = 0; i + 4 <= p.data.size(); i += 4)
        for (int k = 0; k < 4; k++) d.insert(d.end(), p.data.begin() + i, p.data.begin() + i + 4);
      p.data.swap(d), p.w = 4;
    }
    out->push_back(MakeEntry(p, p.w >= 64));
  }
}

Bytes StandIns(const std::string& name, const Bytes& file, const Bytes& globalB) {
  std::vector<Picture> v;
  ReadPictures("", file.data(), file.size(), {}, &v);
  std::sort(v.begin(), v.end(), [](const Picture& a, const Picture& b) { return a.key < b.key; });
  // The head of a pack, from the first in the game's own file.
  Bytes head;
  for (size_t o = 0; o + 132 <= globalB.size() && head.empty(); o += 4)
    if (U32(&globalB[o]) == 0x33310001 && U32(&globalB[o + 4]) == 124) head.assign(globalB.begin() + o + 8, globalB.begin() + o + 132);
  if (head.empty() || v.empty()) return {};
  const uint32_t hash = FileHash(name);
  const std::string xml = name + ".xml";
  memset(&head[4], 0, 92), memcpy(&head[4], name.data(), std::min<size_t>(name.size(), 27)), memcpy(&head[32], xml.data(), std::min<size_t>(xml.size(), 63));
  Set32(&head[96], hash);
  Bytes picture(32 * 32 * 8);  // one level of 32x32, one colour: the same wherever its blocks stand
  for (int i = 0; i < 64; i++) {
    static const uint8_t block[8] = {0x18, 0xE3, 0x18, 0xE3, 0, 0, 0, 0};
    memcpy(&picture[i * 8], block, 8);
  }
  Bytes keys, records, formats, animations;
  for (const Picture& p : v) {
    if (p.record.size() < 42) return {};
    std::string n = p.name + '\0';
    while ((89 + n.size()) % 4) n += '\0';
    uint8_t r[89] = {};
    const uint32_t a[8] = {p.key, 0x1A93CF, 0, 0, uint32_t(picture.size()), 0, uint32_t(picture.size()), 0};
    memcpy(r + 12, a, 32), r[40] = r[42] = 32, r[44] = r[45] = 5;
    memcpy(r + 46, p.record.data(), 42), r[46] = 0x22, r[50] = 1, r[88] = uint8_t(n.size());
    records.insert(records.end(), r, r + 89), records.insert(records.end(), n.begin(), n.end());
    Put32(keys, p.key), Put32(keys, 0);
    for (uint32_t x : {0u, 0u, 0u, 0u, 0u, 0x1A200152u, 0u, 0u}) Put32(formats, x);
  }
  for (const Animation& a : Animations(file)) {
    Bytes one(44), frames, both;
    memcpy(&one[8], a.name.data(), std::min<size_t>(a.name.size(), 15)), Set32(&one[24], FileHash(a.name));
    one[28] = uint8_t(a.frames.size()), one[29] = a.speed, one[30] = a.base;
    for (const std::string& f : a.frames) Put32(frames, FileHash(f)), Put32(frames, 0), Put32(frames, 0);
    Chunk(both, 0x33312001, one), Chunk(both, 0x33312002, frames), Chunk(animations, 0xB3312004, both);
  }
  Bytes info, body, data, all;
  Chunk(info, 0x33310001, head), Chunk(info, 0x33310002, keys), Chunk(info, 0x33310004, records), Chunk(info, 0x33310005, formats);
  if (!animations.empty()) Chunk(info, 0xB3312000, animations);
  Chunk(body, 0, Bytes(0x30)), Chunk(body, 0xB3310000, info);
  Bytes which;
  for (uint32_t x : {0u, 0u, 1u, hash, 0u, 0u}) Put32(which, x);
  Chunk(data, 0x33320001, which), Chunk(data, 0, {});
  Bytes pixels((4096 - (8 + body.size() + 8 + data.size() + 8) % 4096) % 4096, 0x11);  // the picture on a multiple of 4096
  pixels.insert(pixels.end(), picture.begin(), picture.end());
  Chunk(data, 0x33320003, pixels), Chunk(body, 0xB3320000, data), Chunk(all, 0xB3300000, body);
  return all;
}

Bytes WithPacks(Bytes g, const std::vector<Bytes>& packs) {
  auto fill = [&](size_t m) { Put32(g, 0), Put32(g, 0), Set32(&g[g.size() - 4], uint32_t((m - g.size() % m) % m)), g.resize((g.size() + m - 1) / m * m); };
  for (const Bytes& p : packs) fill(4096), g.insert(g.end(), p.begin(), p.end());
  fill(2048);
  return PackRef(g);
}

}  // namespace modbuild
