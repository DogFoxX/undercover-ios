#include <algorithm>
#include <cstring>

#include "db.h"

namespace modbuild {

uint32_t NameHash(std::string_view s) {
  uint32_t a = 0x9E3779B9, b = a, c = 0xABCDEF00;
  size_t n = s.size();
  auto k = reinterpret_cast<const uint8_t*>(s.data());
  auto mix = [&] {
    a -= b, a -= c, a ^= c >> 13, b -= c, b -= a, b ^= a << 8, c -= a, c -= b, c ^= b >> 13;
    a -= b, a -= c, a ^= c >> 12, b -= c, b -= a, b ^= a << 16, c -= a, c -= b, c ^= b >> 5;
    a -= b, a -= c, a ^= c >> 3, b -= c, b -= a, b ^= a << 10, c -= a, c -= b, c ^= b >> 15;
  };
  auto w = [&](int o) { return k[o] | k[o + 1] << 8 | k[o + 2] << 16 | uint32_t(k[o + 3]) << 24; };
  for (; n >= 12; k += 12, n -= 12) a += w(0), b += w(4), c += w(8), mix();
  c += uint32_t(s.size());
  for (uint32_t i = 0; i < n; i++) (i < 4 ? a : i < 8 ? b : c) += uint32_t(k[i]) << (i < 8 ? i % 4 * 8 : (i - 7) * 8);
  mix();
  return c;
}
uint32_t FileHash(std::string_view s) {
  uint32_t x = 0xFFFFFFFF;
  for (char c : s) x = x * 33 + uint8_t(c >= 'a' && c <= 'z' ? c - 32 : c);
  return x;
}
std::string NameOf(const Names& n, uint32_t h) {
  auto i = n.find(h);
  return i == n.end() ? "" : i->second;
}

void Elem::Put(int o, std::string b) {
  for (Pointed& p : ptr)
    if (p.at == o) return p.data = true, p.bytes = std::move(b), void();
  Pointed p{uint16_t(o), true, std::move(b)};
  ptr.insert(std::upper_bound(ptr.begin(), ptr.end(), p, [](const Pointed& x, const Pointed& y) { return x.at < y.at; }), std::move(p));
}

namespace {
struct Exception {
  uint32_t type;
  uint16_t off;
  Order order;
};
// Learned from the databases both releases have (11,000 records); all other words are simply reversed.
constexpr Exception kOrders[] = {
    {0x064BEC37, 0, Order::kRaw}, {0x10894738, 4, Order::kRaw}, {0x16AB1E0C, 4, Order::kHalves}, {0x16AB1E0C, 8, Order::kHalves},
    {0x16DCF3AF, 16, Order::kRaw}, {0x1A94D460, 44, Order::kRaw}, {0x1A94D460, 52, Order::kRaw}, {0x1C95C17F, 28, Order::kRaw},
    {0x1F5D923A, 0, Order::kUnknown}, {0x1F5D923A, 12, Order::kUnknown}, {0x2AEA2C9D, 4, Order::kRaw}, {0x391C6E95, 0, Order::kHalves},
    {0x3DD829BA, 12, Order::kRaw}, {0x3DD829BA, 32, Order::kRaw}, {0x3DD829BA, 36, Order::kRaw}, {0x3DD829BA, 60, Order::kRaw},
    {0x4021E2C0, 4, Order::kRaw}, {0x4EDDE921, 0, Order::kHalves}, {0x671ECBE2, 0, Order::kRaw}, {0x6F27B5BC, 0, Order::kRaw},
    {0x7A310DE7, 12, Order::kRaw}, {0x87C75A65, 12, Order::kRaw}, {0x92CD53C4, 0, Order::kRaw}, {0x96702A62, 0, Order::kRaw},
    {0x96702A62, 8, Order::kRaw}, {0x96702A62, 12, Order::kRaw}, {0x99CFB824, 16, Order::kRaw}, {0xA181DDF2, 0, Order::kHalves}, {0xB2705EB6, 0, Order::kRaw},
    {0xCEA9E5CD, 8, Order::kRaw}, {0xCEA9E5CD, 16, Order::kRaw}, {0xDA1597EE, 0, Order::kHalves}, {0xDD0C923B, 4, Order::kLow},
    {0xDD0C923B, 8, Order::kHigh}, {0xDD0C923B, 12, Order::kRaw}, {0xDD0C923B, 16, Order::kRaw}, {0xDD0C923B, 20, Order::kRaw},
    {0xDD0C923B, 24, Order::kRaw}, {0xDF74586B, 4, Order::kRaw}, {0xDF74586B, 128, Order::kRaw}, {0xDF74586B, 144, Order::kRaw},
    {0xE51A99C1, 0, Order::kHalves}, {0xF25E609B, 0, Order::kRaw}, {0xF25E609B, 12, Order::kRaw}};
constexpr uint32_t kText = 0xA3F0C234;
}  // namespace

Order OrderOf(uint32_t type, int off, int size) {
  if (size == 1) return Order::kRaw;
  if (size == 4)
    for (const Exception& e : kOrders)
      if (e.type == type && e.off == off) return e.order;
  return Order::kSwap;
}
std::string Convert(std::string_view w, Order o) {
  std::string r(w);
  switch (o) {
    case Order::kSwap: std::reverse(r.begin(), r.end()); break;
    case Order::kHalves: std::swap(r[0], r[1]), std::swap(r[2], r[3]); break;
    case Order::kLow: std::swap(r[2], r[3]); break;
    case Order::kHigh: std::swap(r[0], r[1]); break;
    default: break;
  }
  return r;
}
int64_t NumbersAt(uint32_t type, int off, const std::string& raw) {
  auto count = [&](int o) { return size_t(o + 4) <= raw.size() ? int64_t(Le(raw, o)) : 0; };
  if (IsCurve(type, off)) return count(off + 4) * 4;
  if (type == 0x1C95C17F && off == 0) return 32;
  if (type == 0x3BD01332 && off == 0) return count(4) * 12;  // (class, collection, a word)
  if (type == 0xF25E609B && off == 8) return count(12) * 8;
  return -1;
}
bool IsCurve(uint32_t type, int off) {
  switch (type) {
    case 0xB2D362A1: return off == 20 || off == 28 || off == 36;
    case 0x414C4280: return off == 24 || off == 32 || off == 40;
    case 0x9DF6FF3B: case 0xC97ED338: return off == 20 || off == 28 || off == 36 || off == 68 || off == 76 || off == 84;
  }
  return false;
}

const Field* Db::Find(uint32_t cls, uint32_t field) const {
  auto c = classes.find(cls);
  if (c != classes.end())
    for (const Field& f : c->second) if (f.field == field) return &f;
  return nullptr;
}
std::vector<Key> Db::Keys() const {
  std::vector<std::pair<uint32_t, Key>> v;
  v.reserve(recs.size());
  for (const auto& [k, r] : recs) v.push_back({r.order, k});
  std::sort(v.begin(), v.end());
  std::vector<Key> out;
  out.reserve(v.size());
  for (const auto& p : v) out.push_back(p.second);
  return out;
}

namespace {
struct View {
  std::string_view s;
  bool big;
  uint32_t U32(size_t o) const {
    if (o + 4 > s.size()) return 0;
    uint32_t v;
    memcpy(&v, s.data() + o, 4);
    return big ? (v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24) : v;
  }
  uint16_t U16(size_t o) const {
    if (o + 2 > s.size()) return 0;
    const uint8_t a = uint8_t(s[o]), b = uint8_t(s[o + 1]);
    return big ? uint16_t(a << 8 | b) : uint16_t(b << 8 | a);
  }
  std::string_view Cut(size_t o, size_t n) const { return o > s.size() ? std::string_view() : s.substr(o, n); }
};
using Fixes = std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>>;  // place -> section, target

// The databases' collections and classes ("loads").
constexpr uint32_t kCollection = 0x8E112EB7, kClass = 0x5E970CBC;

struct VaultFile {
  int index;
  View b, v;
  Fixes fix, bfix;
  std::vector<std::array<uint32_t, 4>> exports;
};

std::string Words(std::string_view s) {  // every word reversed
  std::string r(s);
  for (size_t i = 0; i + 4 <= r.size(); i += 4) std::swap(r[i], r[i + 3]), std::swap(r[i + 1], r[i + 2]);
  return r;
}
}  // namespace

bool Db::Add(const std::string& d, bool big) {
  const View h{d, false};
  if (d.compare(0, 4, "VPAK")) return false;
  std::vector<VaultFile> files;
  for (uint32_t i = 0, n = h.U32(4), st = h.U32(8); i < n; i++) {
    const size_t e = 16 + i * 20;
    VaultFile f{int(vaults.size()), {h.Cut(h.U32(e + 12), h.U32(e + 4)), big}, {h.Cut(h.U32(e + 16), h.U32(e + 8)), big}};
    const auto nm = h.Cut(st + h.U32(e), 256);
    vaults.emplace_back(nm.substr(0, nm.find('\0')));
    const View &v = f.v, &b = f.b;
    uint32_t ptr = 0, ptrSize = 0, exp = 0;
    for (size_t o = 0; o + 8 <= v.s.size();) {
      const uint32_t tag = v.U32(o), size = v.U32(o + 4);
      if (size < 8) break;
      if (tag == 'PtrN') ptr = uint32_t(o), ptrSize = size;
      if (tag == 'ExpN') exp = uint32_t(o);
      o += size;
    }
    if (!ptr || !exp) return false;
    uint32_t cur = 0;
    for (uint32_t q = ptr + 8; q + 12 <= ptr + ptrSize; q += 12) {
      const uint16_t ty = v.U16(q + 4), ix = v.U16(q + 6);
      if (!ty) break;
      if (ty == 2) cur = ix;
      else if (ty == 3) (cur ? f.bfix : f.fix)[v.U32(q)] = {ix, v.U32(q + 8)};
    }
    for (uint32_t k = 0, cnt = v.U32(exp + 8); k < cnt; k++) f.exports.push_back({v.U32(exp + 12 + k * 16), v.U32(exp + 16 + k * 16), v.U32(exp + 20 + k * 16), v.U32(exp + 24 + k * 16)});
    for (const auto& x : f.exports) {
      if (x[1] != kClass) continue;
      const uint32_t c = v.U32(x[3]), nd = v.U32(x[3] + 8);
      if (classes.count(c)) continue;
      for (int o = 12; o < 32; o += 4) {
        auto s = f.fix.find(x[3] + o);
        if (s == f.fix.end()) continue;
        const View& t = s->second.first == 1 ? b : v;
        auto& D = classes[c];
        for (uint32_t j = 0; j < nd; j++) {
          const size_t a = s->second.second + j * 16;
          D.push_back({t.U32(a), t.U32(a + 4), t.U16(a + 8), t.U16(a + 10), t.U16(a + 12), uint8_t(t.Cut(a + 14, 1).empty() ? 0 : t.s[a + 14])});
        }
        break;
      }
    }
    files.push_back(std::move(f));
  }
  for (const VaultFile& f : files) {
    const View &v = f.v, &b = f.b;
    std::vector<uint32_t> ends{uint32_t(b.s.size())};
    for (const Fixes* m : {&f.fix, &f.bfix})
      for (const auto& p : *m) if (p.second.first == 1) ends.push_back(p.second.second);
    std::sort(ends.begin(), ends.end());
    auto blob = [&](uint32_t to) -> std::string_view {
      if (to >= b.s.size()) return {};
      auto e = std::upper_bound(ends.begin(), ends.end(), to);
      return b.Cut(to, (e == ends.end() ? uint32_t(b.s.size()) : *e) - to);
    };
    auto one = [&](uint32_t a, const Field& d) {
      Elem e;
      e.raw = std::string(b.Cut(a, d.size));
      if (e.raw.size() < d.size) e.raw.resize(d.size);
      for (int x = 0; x < d.size; x += 4) {
        auto p = f.bfix.find(a + x);
        if (p == f.bfix.end()) continue;
        const auto [sec, to] = p->second;
        if (sec != 1) {
          e.ptr.push_back({uint16_t(x), false, std::to_string(sec) + ":" + std::to_string(to)});
          continue;
        }
        std::string_view z = blob(to);
        const bool curveType = d.type == 0xB2D362A1 || d.type == 0x9DF6FF3B || d.type == 0xC97ED338 || d.type == 0x414C4280;
        if (curveType && x + 8 <= d.size)  // (a curve's points may be shared with another's: as many as it says)
          if (const uint64_t k = uint64_t(b.U32(a + x + 4)) * 4; z.size() < k && k < 256 && to + k <= b.s.size()) z = b.Cut(to, size_t(k));
        std::string s(z);
        if (big && NumbersAt(d.type, x, e.raw) >= 0) s = Words(s);
        e.ptr.push_back({uint16_t(x), true, std::move(s)});
      }
      if (big) {
        const int step = d.size >= 4 ? 4 : d.size;
        for (int o = 0; o < d.size; o += step) {
          const int n = std::min<int>(step, d.size - o);
          const Order w = OrderOf(d.type, o, n);
          e.raw.replace(o, n, Convert(std::string_view(e.raw).substr(o, n), w));
        }
      }
      return e;
    };
    auto el = [&](uint32_t at, const Field& d) {
      auto r = std::make_shared<Value>();
      if (!(d.flags & 1)) return r->push_back(one(at, d)), ValuePtr(r);
      const uint32_t cnt = b.U16(at + 2);
      at += (b.U16(at + 6) >> 15) * 8;  // (vectors: 8 bytes of padding)
      for (uint32_t j = 0; j < cnt; j++) r->push_back(one(at + 8 + j * d.size, d));
      return ValuePtr(r);
    };
    for (const auto& x : f.exports) {
      if (x[1] != kCollection) continue;
      const uint32_t at = x[3], k = v.U32(at), c = v.U32(at + 4), n = v.U32(at + 20), nr = v.U16(at + 26);
      Rec& r = recs[MakeKey(c, k)];
      r = {f.index, v.U32(at + 8), x[0], orders++, {}};
      auto lay = f.fix.find(at + 28);
      if (lay != f.fix.end())
        for (const Field& d : classes[c]) if (d.flags & 2) r.val.push_back({d.field, el(lay->second.second + d.off, d)});
      for (uint32_t q = 0; q < n; q++) {
        const uint32_t eo = at + 32 + nr * 4 + q * 12, fl = v.U32(eo);
        const Field* d = Find(c, fl);
        if (!d) continue;
        auto p = f.fix.find(eo + 4);
        ValuePtr val;
        if (p == f.fix.end()) {
          Elem e;
          e.raw = std::string(v.Cut(eo + 4, 4));
          if (big) {
            // (in the entry itself: four bytes whatever its size; the first ones are the value's)
            e.raw = Convert(e.raw, d->size == 1 ? Order::kRaw : d->size == 2 ? Order::kHalves : OrderOf(d->type, 0, 4));
          }
          val = std::make_shared<Value>(Value{e});
        } else if (d->type == kText && !(d->flags & 1)) {
          Elem e;
          const auto s = blob(p->second.second);
          e.text = true, e.raw = std::string(s.substr(0, s.find('\0')));
          val = std::make_shared<Value>(Value{e});
        } else {
          val = el(p->second.second, *d);
        }
        r.val.push_back({fl, std::move(val)});
      }
    }
  }
  return true;
}

}  // namespace modbuild
