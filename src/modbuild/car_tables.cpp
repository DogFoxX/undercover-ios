#include "car_tables.h"

#include <algorithm>
#include <cstring>
#include <set>

#include "db.h"
#include "pictures.h"

namespace modbuild {
namespace {

constexpr uint32_t kTypes = 0x34600, kParts = 0x80034602, kShapes = 0x8003B900, kShape = 0x3B901;
constexpr uint32_t kHead = 0x34603, kPart = 0x34604, kAttr = 0x34605, kText = 0x34606, kEmpty = 0x3460A, kOf = 0x3460B, kList = 0x3460C;
constexpr size_t kType = 304;

uint32_t U32(const Bytes& b, size_t o) {
  uint32_t v = 0;
  if (o + 4 <= b.size()) memcpy(&v, b.data() + o, 4);
  return v;
}
uint32_t U16(const Bytes& b, size_t o) { return o + 2 <= b.size() ? b[o] | b[o + 1] << 8 : 0; }
void Put32(Bytes& b, uint32_t v) { b.insert(b.end(), {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)}); }
void Big32(Bytes& b, uint32_t v) { b.insert(b.end(), {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}); }
void Put16(Bytes& b, uint32_t v) { b.insert(b.end(), {uint8_t(v), uint8_t(v >> 8)}); }
std::string TextAt(const Bytes& b, size_t o, size_t most) {
  std::string s;
  for (; most-- && o < b.size() && b[o]; o++) s += char(b[o]);
  return s;
}
void PutText(Bytes& b, size_t o, const std::string& s, size_t room) {
  memset(&b[o], 0, room), memcpy(&b[o], s.data(), std::min(s.size(), room - 1));
}
// Chunks: kind, size, data.
template <class F>
void Chunks(const Bytes& b, F f) {
  for (size_t o = 0; o + 8 <= b.size();) {
    const size_t n = U32(b, o + 4);
    if (n > b.size() - o - 8) break;
    f(U32(b, o), Bytes(b.begin() + o + 8, b.begin() + o + 8 + n)), o += 8 + n;
  }
}
Bytes Chunk(const Bytes& b, uint32_t kind) {
  for (size_t o = 0; o + 8 <= b.size();) {
    const size_t n = U32(b, o + 4);
    if (n > b.size() - o - 8) break;
    if (U32(b, o) == kind) return Bytes(b.begin() + o + 8, b.begin() + o + 8 + n);
    o += 8 + n;
  }
  return {};
}

// What an attribute's value is, by its name.
enum class Is { kOne, kTwo, kName, kByte, kHalf, kWord };
Is KindOf(uint32_t h) {
  switch (h) {
    case 0x7D65A926: case 0x46B79643: return Is::kOne;
    case 0xBB318B8F: case 0xFE613B98: return Is::kTwo;
    case 0x6223C6F9: case 0x900449D3: case 0x10C98090: case 0x4B8: case 0x8E73B5DC: case 0xEBB03E66: case 0x29008B14: case 0x4B39858: case 0xB5548ED7: case 0x65F58556: case 0x5412A1D9: case 0x956326AF:
      return Is::kName;  // (a name's hash; exported as the name)
    case 0x6DB4AF51: case 0x6B66D0E0: case 0xCDAB2874: case 0x6BFA56DA: case 0x9163F9F: case 0x1BC91595: case 0x1BC91597: case 0x1BC91598: case 0x1BC9159A: case 0x1BC9159B: case 0x1BC915B5: case 0x1BC915BD:
      return Is::kByte;
    case 0x9239CF16: return Is::kHalf;
  }
  return Is::kWord;
}

struct In {
  const Bytes& b;
  size_t o = 0;
  bool bad = false;
  uint32_t N(int n) {
    uint32_t v = 0;
    if (o + n > b.size()) return bad = true, 0;
    memcpy(&v, &b[o], n), o += n;
    return v;
  }
  std::string S() {
    const std::string s = TextAt(b, o, b.size());
    o += s.size() + 1, bad |= o > b.size();
    return s;
  }
};

}  // namespace

std::vector<Bytes> Exports(const Bytes& f) {
  std::vector<Bytes> r;
  for (size_t o = 0; o + 0x28 <= f.size();) {
    if (memcmp(&f[o], "gMpB", 4)) {
      o++;
      continue;
    }
    const size_t n = std::min<size_t>(U32(f, o + 4), f.size() - o - 8);
    size_t q = o + 0x14;
    while (q + 16 < o + 8 + n && memcmp(&f[q], "RAWW", 4) && memcmp(&f[q], "JDLZ", 4) && memcmp(&f[q], "RFPK", 4) && memcmp(&f[q], "HUFF", 4)) q++;
    Bytes d;
    if (q + 16 < o + 8 + n && UnpackAny(&f[q], o + 8 + n - q, &d)) r.push_back(std::move(d));
    o += 8 + std::max<size_t>(n, 1);
  }
  return r;
}

bool CarTables::Load(const GameDisc& g, std::string* err) {
  Bytes all;
  {
    const Bytes packed = g.Read("GLOBAL\\GLOBALB.LZC", false);
    if (packed.empty() || !UnpackAny(packed.data(), packed.size(), &all)) all = packed;
  }
  Bytes types, parts, shapes;
  Chunks(all, [&](uint32_t k, Bytes&& b) {
    if (k == kTypes) types = std::move(b);
    else if (k == kParts) parts = std::move(b);
    else if (k == kShapes) shapes = std::move(b);
  });
  if (types.size() < 8 + kType || parts.empty() || shapes.empty()) return *err = "can't read the cars' tables from the disc image", false;
  typesHead_.assign(types.begin(), types.begin() + 8);
  for (size_t o = 8; o + kType <= types.size(); o += kType) types_.push_back({TextAt(types, o, 32), Bytes(types.begin() + o, types.begin() + o + kType)});
  Chunks(shapes, [&](uint32_t k, Bytes&& b) {
    if (k == kShape && b.size() > 136) discShapes_[TextAt(b, 104, 32)] = std::move(b);
  });
  const Bytes text = Chunk(parts, kText), attr = Chunk(parts, kAttr), list = Chunk(parts, kList), of = Chunk(parts, kOf), part = Chunk(parts, kPart);
  auto say = [&](uint32_t at, uint32_t none, std::string* s) { return at != none && (*s = TextAt(text, size_t(at) * 4, 256), true); };
  for (size_t o = 0; o + 16 <= part.size(); o += 16) {
    const uint32_t t = U32(of, (U16(part, o) >> 8) * 4), at = U16(part, o + 2);
    if (parts_.empty() || parts_.back().first != t) parts_.push_back({t, {}});
    Part p;
    for (uint32_t i = 0, n = U16(list, at * 2); i < n; i++) {
      const uint32_t k = U16(list, (at + 1 + i) * 2);
      Attr a;
      a.hash = U32(attr, k * 8);
      const uint32_t v = U32(attr, k * 8 + 4);
      switch (KindOf(a.hash)) {
        case Is::kOne: a.has = v != 0xFFFF && say(v, 0xFFFFFFFF, &a.a); break;
        case Is::kTwo: a.has = uint8_t(say(v & 0xFFFF, 0xFFFF, &a.a) | say(v >> 16, 0xFFFF, &a.b) << 1); break;
        default: a.value = v;
      }
      p.push_back(std::move(a));
    }
    parts_.back().second.push_back(std::move(p));
  }
  return true;
}

std::vector<CarTables::Part>* CarTables::PartsOf(const std::string& name, bool make) {
  const uint32_t h = FileHash(name);
  for (Parts& p : parts_) if (p.first == h) return &p.second;
  if (!make) return nullptr;
  parts_.push_back({h, {}});
  return &parts_.back().second;
}

void CarTables::SetType(const std::string& name, const std::string& maker, Bytes r) {
  const uint32_t h = FileHash(name);
  PutText(r, 0, name, 32), PutText(r, 32, name, 16), PutText(r, 48, "CARS\\" + name + "\\GEOMETRY.BIN", 64), PutText(r, 112, maker, 16);
  memcpy(&r[176], &h, 4), memcpy(&r[240], &h, 4);
  for (auto& t : types_) if (t.first == name) return void(t.second = std::move(r));
  types_.push_back({name, std::move(r)});
}

void CarTables::SetShape(const std::string& name, const std::string& from) {
  Bytes b = discShapes_.at(from);
  PutText(b, 104, name, 32);
  const uint32_t h = NameHash(name);
  for (int i = 0; i < 4; i++) b[56 + i] = uint8_t(h >> (24 - 8 * i));
  for (auto& s : shapes_) if (s.first == name) return void(s.second = std::move(b));
  shapes_.push_back({name, std::move(b)});
}

bool CarTables::Copy(const std::string& name, const std::string& type, const std::string& shape, const std::string& parts, const std::string& maker) {
  if (!type.empty()) {
    auto t = std::find_if(types_.begin(), types_.end(), [&](auto& q) { return q.first == type; });
    if (t == types_.end()) return false;
    SetType(name, maker.empty() ? name : maker, Bytes(t->second));
  }
  if (!shape.empty()) {
    if (!discShapes_.count(shape)) return false;
    SetShape(name, shape);
  }
  if (!parts.empty()) {
    const auto* p = PartsOf(parts, false);
    if (!p) return false;
    std::vector<Part> q = *p;
    const uint32_t from = FileHash(parts), to = FileHash(name);
    for (Part& l : q)
      for (Attr& a : l)
        if (a.hash == 0x4B8 && a.value == from) a.value = to;  // (whose model it is)
    *PartsOf(name, true) = std::move(q);
  }
  return true;
}

bool CarTables::ImportType(const Bytes& b) {
  const std::string name = TextAt(b, 0, 32), maker = TextAt(b, name.size() + 1, 16);
  const size_t at = name.size() + maker.size() + 2;
  if (name.empty() || b.size() != at + 113) return false;
  Bytes r(kType);
  auto put = [&](size_t o, size_t from, size_t n) { memcpy(&r[o], &b[at + from], n); };
  put(184, 4, 8), put(244, 59, 4), put(248, 63, 4), put(292, 105, 4), put(300, 109, 4);
  SetType(name, maker, std::move(r));
  return true;
}

bool CarTables::ImportParts(const Bytes& b) {
  In i{b};
  const std::string name = i.S();
  std::vector<Part> parts;
  for (uint32_t n = i.N(4); n-- && !i.bad;) {
    Part p;
    const uint32_t k = i.N(4);
    if (k > 64) return false;
    for (uint32_t j = 0; j < k && !i.bad; j++) {
      Attr a;
      a.hash = i.N(4);
      switch (KindOf(a.hash)) {
        case Is::kOne:
          if ((a.has = uint8_t(i.N(1)))) a.a = i.S();
          break;
        case Is::kTwo: {
          const uint32_t f = i.N(1), s = i.N(1);
          if (f) a.a = i.S(), a.has |= 1;
          if (s) a.b = i.S(), a.has |= 2;
          break;
        }
        case Is::kName: {
          const std::string s = i.S();
          a.value = s.empty() ? 0xFFFFFFFF : !s.compare(0, 2, "0x") ? uint32_t(strtoul(s.c_str(), nullptr, 16)) : FileHash(s);
          break;
        }
        case Is::kByte: a.value = i.N(1); break;
        case Is::kHalf: a.value = i.N(2); break;
        case Is::kWord: a.value = i.N(4); break;
      }
      p.push_back(std::move(a));
    }
    parts.push_back(std::move(p));
  }
  if (i.bad || i.o != b.size() || name.empty()) return false;
  *PartsOf(name, true) = std::move(parts);
  return true;
}

bool CarTables::ImportShape(const Bytes& b) {
  const std::string name = TextAt(b, 0, 32);
  if (name.empty() || name.size() == 32) return false;
  // The disc's car with the same numbers: those of its points and boxes tell.
  auto number = [](const uint8_t* p) { const uint8_t e = p[3] & 0x7F; return e >= 0x3D && e <= 0x40 && (p[0] || p[1]); };
  std::set<uint32_t> have;
  for (size_t o = name.size() + 1; o + 4 <= b.size(); o += 4) if (number(&b[o])) have.insert(U32(b, o));
  std::string best;
  size_t most = 0;
  for (const auto& [n, d] : discShapes_) {
    std::set<uint32_t> s;
    for (size_t o = 136; o + 4 <= d.size(); o += 4) s.insert(uint32_t(d[o]) << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3]);
    size_t k = 0;
    for (uint32_t v : have) k += s.count(v);
    if (k > most) most = k, best = n;
  }
  if (have.empty() || most * 100 < have.size() * 95) return false;
  SetShape(name, best);
  return true;
}

Bytes CarTables::Write() const {
  Bytes types = typesHead_, parts, shapes;
  for (const auto& t : types_) types.insert(types.end(), t.second.begin(), t.second.end());
  for (const auto& s : shapes_) Big32(shapes, kShape), Big32(shapes, uint32_t(s.second.size())), shapes.insert(shapes.end(), s.second.begin(), s.second.end());
  // Texts, attributes and lists once each.
  Bytes text, attr, list, of, part;
  std::map<std::string, uint32_t> texts;
  std::map<Attr, uint32_t> attrs;
  std::map<std::vector<uint32_t>, uint32_t> lists;
  auto say = [&](const std::string& s) {
    auto [i, isNew] = texts.emplace(s, uint32_t(text.size() / 4));
    if (isNew) text.insert(text.end(), s.begin(), s.end()), text.resize((text.size() + 4) & ~size_t(3));
    return i->second;
  };
  for (const Parts& p : parts_) {
    const uint32_t t = uint32_t(of.size() / 4);
    Put32(of, p.first);
    for (const Part& l : p.second) {
      std::vector<uint32_t> ids;
      for (const Attr& a : l) {
        auto [i, isNew] = attrs.emplace(a, uint32_t(attr.size() / 8));
        if (isNew) {
          uint32_t v = a.value;
          if (KindOf(a.hash) == Is::kOne) v = a.has & 1 ? say(a.a) : 0xFFFFFFFF;
          if (KindOf(a.hash) == Is::kTwo) {
            const uint32_t first = a.has & 1 ? say(a.a) : 0xFFFF;
            v = first | (a.has & 2 ? say(a.b) : 0xFFFF) << 16;
          }
          Put32(attr, a.hash), Put32(attr, v);
        }
        ids.push_back(i->second);
      }
      auto [i, isNew] = lists.emplace(ids, uint32_t(list.size() / 2));
      if (isNew) {
        Put16(list, uint32_t(ids.size()));
        for (uint32_t k : ids) Put16(list, k);
      }
      Put16(part, t << 8), Put16(part, i->second);
      part.resize(part.size() + 12);
    }
  }
  if (list.size() > 0x20000 || attr.size() > 0x80000 || text.size() > 0x3FFFC || of.size() > 0x400) return {};  // (places are 16 bits)
  list.resize((list.size() + 3) & ~size_t(3));
  Bytes head(64);
  for (auto [i, v] : {std::pair<int, size_t>{2, 6}, {8, attr.size() / 8}, {10, of.size() / 4}, {14, part.size() / 16}}) {
    const uint32_t w = uint32_t(v);
    memcpy(&head[i * 4], &w, 4);
  }
  const Bytes none;
  for (auto [k, d] : {std::pair<uint32_t, const Bytes*>{kHead, &head}, {kText, &text}, {kList, &list}, {kAttr, &attr}, {kEmpty, &none}, {kOf, &of}, {kPart, &part}})
    Big32(parts, k), Big32(parts, uint32_t(d->size())), parts.insert(parts.end(), d->begin(), d->end());

  Bytes o(32);
  memcpy(&o[0], "PSCT", 4);
  uint32_t at[3];
  int n = 0;
  for (auto [k, d, align] : {std::tuple<uint32_t, const Bytes*, size_t>{kTypes, &types, 0}, {kParts, &parts, 0}, {kShapes, &shapes, 8}}) {
    while (o.size() % 16 != align) o.push_back(0);
    at[n++] = uint32_t(o.size());
    Big32(o, k), Big32(o, uint32_t(d->size())), o.insert(o.end(), d->begin(), d->end());
  }
  o.resize((o.size() + 15) & ~size_t(15));
  memcpy(&o[4], at, 12);
  return o;
}

}  // namespace modbuild
