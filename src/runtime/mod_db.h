#pragma once
// The game's attribute databases and the overhauls' tables of changes to them (mods.cpp, mods_live.cpp): values are
// found by class, record and field name, so a change for something a database doesn't have is left out.
//
// A database is a list of records in `vlt` (each with its fields' types and where their data is) and the data in
// `bin`. A changed value is written in place; a new or longer one goes to the end of bin, and vlt is made again
// from the records.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../core/log.h"
#include "inflate.h"

namespace moddb {

// ---- mods.dat (tools/gen_mods.py) ----

// The databases' classes and fields, as in the game's own files.
struct FieldDef {
  uint32_t field, type;
  uint16_t offset, size, max, flags;
};
struct ClassDef {
  uint32_t key, first, count;
};
static_assert(sizeof(FieldDef) == 16 && sizeof(ClassDef) == 12);
enum FieldFlags : uint16_t { kArray = 1, kInLayout = 2 };

// A table of changes: 32-bit words, an operation in the first one's top byte.
enum Op : uint32_t {
  kNode = 1,      // the next ones are for this record: class, key
  kSet = 2,       // (size << 16 | offset), field, first << 16 | count, values
  kCopy = 3,      // class, from, parent, key, id
  kDelete = 5,    // class, key
  kResize = 6,    // field, count
  kAdd = 7,       // field, count
  kText = 9,      // field, words, characters
  kNew = 10,      // class, parent, key, id, words, name
  kDelField = 11, // field
  kBlob = 12,     // (offset), field, index << 16, words, data that an element points to
  kParent = 13,   // the record's new parent
  kVault = 14,    // new records from here on go into this vault only (0: any)
};
struct Table {
  std::string name;
  std::vector<uint32_t> words;
};

inline std::vector<FieldDef> g_fields;
inline std::vector<ClassDef> g_classes;
inline uint32_t NameHash(const char* s) {  // Jenkins' lookup2, as the databases' names
  uint32_t a = 0x9E3779B9, b = a, c = 0xABCDEF00, len = uint32_t(strlen(s)), n = len;
  auto k = reinterpret_cast<const uint8_t*>(s);
  auto mix = [&] {
    a -= b, a -= c, a ^= c >> 13, b -= c, b -= a, b ^= a << 8, c -= a, c -= b, c ^= b >> 13;
    a -= b, a -= c, a ^= c >> 12, b -= c, b -= a, b ^= a << 16, c -= a, c -= b, c ^= b >> 5;
    a -= b, a -= c, a ^= c >> 3, b -= c, b -= a, b ^= a << 10, c -= a, c -= b, c ^= b >> 15;
  };
  auto w = [&](int o) { return k[o] | k[o + 1] << 8 | k[o + 2] << 16 | uint32_t(k[o + 3]) << 24; };
  for (; n >= 12; k += 12, n -= 12) a += w(0), b += w(4), c += w(8), mix();
  c += len;
  for (uint32_t i = 0; i < n; i++) (i < 4 ? a : i < 8 ? b : c) += uint32_t(k[i]) << (i < 8 ? i % 4 * 8 : (i - 7) * 8);
  mix();
  return c;
}

// ---- a database ----

constexpr uint32_t kCollectionLoad = 0x8E112EB7, kClassLoad = 0x5E970CBC;
constexpr uint8_t kInline = 0x40, kEntryArray = 0x02;
constexpr uint32_t kNone = 0xFFFFFFFF;

inline uint16_t Be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
inline uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
inline void Put16(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 8), p[1] = uint8_t(v); }
inline void Put32(uint8_t* p, uint32_t v) { Put16(p, v >> 16), Put16(p + 2, v); }
inline void Add32(std::vector<uint8_t>& out, uint32_t v) {
  uint8_t b[4];
  Put32(b, v);
  out.insert(out.end(), b, b + 4);
}
inline uint32_t Le32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }  // (the file's own header)
inline void PutLe32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
inline uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

inline const ClassDef* FindClass(uint32_t key) {
  const ClassDef* end = g_classes.data() + g_classes.size();
  const ClassDef* c = std::lower_bound(static_cast<const ClassDef*>(g_classes.data()), end, key, [](const ClassDef& d, uint32_t k) { return d.key < k; });
  return c != end && c->key == key ? c : nullptr;
}
inline const FieldDef* FindField(uint32_t cls, uint32_t field) {
  const ClassDef* c = FindClass(cls);
  if (!c) return nullptr;
  const FieldDef *b = g_fields.data() + c->first, *e = b + c->count;
  const FieldDef* f = std::lower_bound(b, e, field, [](const FieldDef& d, uint32_t k) { return d.field < k; });
  return f != e && f->field == field ? f : nullptr;
}
inline uint32_t LayoutSize(uint32_t cls) {
  const ClassDef* c = FindClass(cls);
  uint32_t size = 0;
  for (uint32_t i = 0; c && i < c->count; i++) {
    const FieldDef& f = g_fields[c->first + i];
    if (!(f.flags & kInLayout)) continue;
    size = std::max(size, uint32_t(f.offset) + (f.flags & kArray ? 8 + uint32_t(f.size) * f.max : f.size));
  }
  return size;
}

struct Pointer {  // a PtrN entry of type 3
  uint32_t at, to;
  uint16_t section;
};

struct Entry {
  uint32_t field, value, type;  // type: the hash (the record's type list is made again)
  uint8_t flags, more;
  uint32_t to = kNone;  // where it points to in bin
};

struct Record {
  uint32_t id = 0, type = 0;
  uint32_t at = 0, size = 0;  // in the vault it was read from; unused for new ones
  bool collection = false, changed = false, gone = false;
  // Collections only.
  uint32_t key = 0, cls = 0, parent = 0;
  uint32_t shift = 0;
  uint32_t layout = kNone;
  std::vector<uint32_t> types;
  std::vector<Entry> entries;
};

// A record as it is, for comparing two versions of a database: its bytes, and what pointers in them point to.
struct Bytes {
  std::string data;
  std::vector<std::pair<uint32_t, std::shared_ptr<Bytes>>> at;  // places of pointers (0 in data), by place
  uint32_t origin = 0xFFFFFFFF;  // where it is in the disc's own database, if it is that

  const Bytes* To(uint32_t place) const {
    for (const auto& [p, b] : at)
      if (p == place) return b.get();
    return nullptr;
  }
  bool Same(const Bytes& o) const {
    if (origin != 0xFFFFFFFF && origin == o.origin) return true;
    if (data != o.data || at.size() != o.at.size()) return false;
    for (size_t i = 0; i < at.size(); i++)
      if (at[i].first != o.at[i].first || !at[i].second->Same(*o.at[i].second)) return false;
    return true;
  }
};
struct FieldImage {
  uint32_t field = 0, type = 0, value = 0;
  uint8_t flags = 0;
  bool here = false;  // `value` is it
  bool text = false;  // or a pointer to it: `data`
  Bytes data;

  bool Same(const FieldImage& o) const {
    return here == o.here && flags == o.flags && type == o.type && text == o.text && (here ? value == o.value : data.Same(o.data));
  }
};
struct RecordImage {
  uint32_t cls = 0, key = 0, parent = 0;
  bool hasLayout = false;
  Bytes layout;
  std::vector<FieldImage> fields;  // by field

  bool Same(const RecordImage& o) const {
    if (parent != o.parent || hasLayout != o.hasLayout || fields.size() != o.fields.size() || !layout.Same(o.layout)) return false;
    for (size_t i = 0; i < fields.size(); i++)
      if (fields[i].field != o.fields[i].field || !fields[i].Same(o.fields[i])) return false;
    return true;
  }
};

struct Counts {
  uint32_t values = 0, missed = 0, nodes = 0, nodesMissed = 0;
};

class Vault {
 public:
  uint32_t name = 0;  // its hash

  // Both point into the file as the game read it.
  bool Read(const uint8_t* bin, uint32_t binSize, const uint8_t* vlt, uint32_t vltSize) {
    bin_.assign(bin, bin + binSize);
    vlt_.assign(vlt, vlt + vltSize);
    uint32_t expAt = 0, ptrAt = 0, ptrSize = 0;
    for (uint32_t o = 0; o + 8 <= vltSize;) {
      uint32_t tag = Be32(vlt + o), size = Be32(vlt + o + 4);
      if (size < 8 || size > vltSize - o) break;
      if (tag == 'DatN') datAt_ = o;
      if (tag == 'ExpN') expAt = o;
      if (tag == 'PtrN') ptrAt = o, ptrSize = size;
      o += size;
    }
    if (!datAt_ || !expAt || !ptrAt) return false;
    uint32_t section = 0;
    std::unordered_map<uint32_t, uint32_t> fromVlt;
    for (uint32_t o = ptrAt + 8; o + 12 <= ptrAt + ptrSize; o += 12) {
      uint32_t at = Be32(vlt + o), type = Be16(vlt + o + 4), index = Be16(vlt + o + 6), to = Be32(vlt + o + 8);
      if (type == 0) break;
      if (type == 2) {
        section = index;
      } else if (type == 3 && section == 1) {
        binPointers_.push_back({at, to, uint16_t(index)});
      } else if (type == 3 && section == 0 && index == 1) {
        fromVlt[at] = to;
      } else {
        return false;  // (no database has any other kind)
      }
    }
    for (uint32_t i = 0; i < binPointers_.size(); i++) binPointerAt_[binPointers_[i].at] = i, starts_.push_back(binPointers_[i].to);
    readSize_ = binSize;
    uint32_t count = Be32(vlt + expAt + 8);
    records_.reserve(count + 512);
    for (uint32_t i = 0; i < count; i++) {
      const uint8_t* e = vlt + expAt + 12 + i * 16;
      auto r = std::make_unique<Record>();
      r->id = Be32(e), r->type = Be32(e + 4), r->size = Be32(e + 8), r->at = Be32(e + 12);
      if (r->at + uint64_t(r->size) > vltSize) return false;
      const uint8_t* p = vlt + r->at;
      if (r->type == kCollectionLoad) {
        r->collection = true;
        r->key = Be32(p), r->cls = Be32(p + 4), r->parent = Be32(p + 8);
        r->shift = Be32(p + 16);
        uint32_t entries = Be32(p + 20), types = Be16(p + 24), typesRoom = Be16(p + 26);
        if (32 + typesRoom * 4ull + entries * 12ull > r->size) return false;
        for (uint32_t t = 0; t < types; t++) r->types.push_back(Be32(p + 32 + t * 4));
        auto to = fromVlt.find(r->at + 28);
        if (to != fromVlt.end()) r->layout = to->second, refs_[to->second]++;
        for (uint32_t n = 0; n < entries; n++) {
          uint32_t o = 32 + typesRoom * 4 + n * 12;
          const uint8_t* q = p + o;
          uint32_t type = Be16(q + 8);
          if (type >= types) return false;
          Entry en{Be32(q), Be32(q + 4), r->types[type], q[10], q[11]};
          auto f = fromVlt.find(r->at + o + 4);
          if (f != fromVlt.end()) en.to = f->second, refs_[f->second]++;
          r->entries.push_back(en);
        }
        byKey_[Key(r->cls, r->key)] = r.get();
      } else {
        for (uint32_t o = 0; o + 4 <= r->size; o += 4) {
          auto f = fromVlt.find(r->at + o);
          if (f != fromVlt.end()) otherPointers_.push_back({r.get(), {o, f->second, 1}});
        }
        if (r->type == kClassLoad) classes_[Be32(p)] = r.get();
      }
      records_.push_back(std::move(r));
    }
    for (const auto& [to, n] : refs_) starts_.push_back(to);
    starts_.push_back(binSize);
    std::sort(starts_.begin(), starts_.end());
    return true;
  }

  // Before it is given to the game, so that it can be changed there (mods_live.cpp): each record gets data of its own,
  // and the classes that may get new ones room for them (class -> how many).
  void MakeChangeable(const std::unordered_map<uint32_t, uint32_t>& room) {
    for (auto& r : records_) {
      if (!r->collection || r->gone) continue;
      if (r->layout != kNone && refs_[r->layout] > 1) Own(r->layout, LayoutSize(r->cls)), Touch(*r);
      for (Entry& e : r->entries) {
        if (e.to == kNone || e.flags & kInline || refs_[e.to] <= 1) continue;  // (texts are never changed in place)
        if (const FieldDef* f = FindField(r->cls, e.field)) Own(e.to, DataSize(e.to, *f)), Touch(*r);
      }
    }
    for (const auto& [cls, n] : room) Count(cls, int(n));
    changed_ = true;
  }

  RecordImage Image(const Record& r) {
    RecordImage o{r.cls, r.key, r.parent, r.layout != kNone};
    if (o.hasLayout) o.layout = Take(r.layout, LayoutSize(r.cls));
    for (const Entry& e : r.entries) {
      FieldImage f{e.field, e.type, e.value, e.flags, e.to == kNone};
      if (!f.here) {
        const FieldDef* d = FindField(r.cls, e.field);
        if (!d) continue;
        f.value = 0, f.text = e.flags & kInline;
        f.data = Take(e.to, f.text ? Extent(e.to) : DataSize(e.to, *d));
        if (f.text && e.to < readSize_) f.data.origin = e.to;
      }
      o.fields.push_back(std::move(f));
    }
    std::sort(o.fields.begin(), o.fields.end(), [](const FieldImage& a, const FieldImage& b) { return a.field < b.field; });
    return o;
  }
  template <class F>
  void Each(F&& f) {
    for (auto& r : records_)
      if (r->collection && !r->gone) f(*r);
  }
  Record* Find(uint32_t cls, uint32_t key) {
    auto f = byKey_.find(Key(cls, key));
    return f == byKey_.end() ? nullptr : f->second;
  }

  // f(w) for each change in a table.
  template <class F>
  static void Walk(const Table& t, F&& f) {
    for (size_t i = 0; i < t.words.size();) {
      const uint32_t* w = t.words.data() + i;
      f(w);
      switch (w[0] >> 24) {
        case kNode: case kDelete: case kResize: case kAdd: i += 3; break;
        case kSet: i += 3 + (w[2] & 0xFFFF); break;
        case kCopy: i += 6; break;
        case kText: i += 3 + w[2]; break;
        case kNew: i += 6 + w[5]; break;
        case kBlob: i += 4 + w[3]; break;
        case kParent: case kVault: case kDelField: i += 2; break;
        default: return;
      }
    }
  }

  void Apply(const Table& t, Counts& c) {
    Record* node = nullptr;
    bool had = false;
    uint32_t only = 0;  // a new record goes into this vault alone
    for (uint32_t i = 0; i < t.words.size();) {
      const uint32_t* w = t.words.data() + i;
      switch (w[0] >> 24) {
        case kNode:
          node = only && only != name ? nullptr : Find(w[1], w[2]);
          had = node != nullptr;
          i += 3;
          break;
        case kSet: {
          uint32_t count = w[2] & 0xFFFF, first = w[2] >> 16;
          for (uint32_t n = 0; n < count; n++) {
            bool ok = node && Set(*node, w[1], first + n, w[0] & 0xFFFF, w[0] >> 16 & 0xFF, w[3 + n]);
            if (ok) c.values++;
            else if (had) c.missed++;
          }
          i += 3 + count;
          break;
        }
        case kCopy: Tell(c, Copy(w[1], w[2], w[3], w[4], w[5]), Has(w[1])); i += 6; break;
        case kDelete: Tell(c, Delete(w[1], w[2]), Has(w[1])); i += 3; break;
        case kResize: if (node) Tell(c, Resize(*node, w[1], w[2]), true); i += 3; break;
        case kAdd: if (node) Tell(c, Add(*node, w[1], w[2]), true); i += 3; break;
        case kText:
          if (node) Tell(c, Text(*node, w[1], w + 3, w[2]), true);
          i += 3 + w[2];
          break;
        case kNew:
          if (!only || only == name) Tell(c, New(w[1], w[2], w[3], w[4], w + 6, w[5]), Has(w[1]));
          i += 6 + w[5];
          break;
        case kBlob:
          if (node) Tell(c, Blob(*node, w[1], w[2] >> 16, w[0] & 0xFFFF, w + 4, w[3]), true);
          i += 4 + w[3];
          break;
        case kParent: if (node) node->parent = w[1], Touch(*node); i += 2; break;
        case kVault: only = w[1]; i += 2; break;
        case kDelField: if (node) Tell(c, DelField(*node, w[1]), true); i += 2; break;
        default: PS_LOG("mods", "bad table"); return;
      }
    }
  }

  bool changed() const { return changed_; }        // any value
  bool restructured() const { return restructured_; }  // records or sizes: needs Build
  const std::vector<uint8_t>& bin() const { return bin_; }
  const std::vector<uint8_t>& vlt() const { return vlt_; }

  // Unused room at the end of both, for a version that is a little larger.
  void Pad(uint32_t binSize, uint32_t vltSize) {
    if (bin_.size() < binSize) bin_.resize(binSize);
    uint32_t last = 0;
    for (uint32_t o = 0; o + 8 <= vlt_.size() && Be32(&vlt_[o + 4]) >= 8; o += Be32(&vlt_[o + 4])) last = o;
    if (vlt_.size() >= vltSize) return;
    vlt_.resize(vltSize);
    Put32(&vlt_[last + 4], vltSize - last);  // (its own end is marked in it)
  }
  // What the game's objects of the records take, about.
  uint32_t ObjectBytes() const {
    uint32_t n = 0;
    for (const auto& r : records_)
      if (r->collection && !r->gone) n += 32 + AlignUp(uint32_t(r->entries.size()) * 12, 16);
    return n;
  }

  // The game finds a record's parent as it reads the record: parents first.
  void Order() {
    std::vector<std::unique_ptr<Record>> out;
    std::unordered_map<Record*, size_t> at;
    for (size_t i = 0; i < records_.size(); i++) at[records_[i].get()] = i;
    out.reserve(records_.size());
    auto put = [&](auto&& self, Record* r) -> void {
      auto i = at.find(r);
      if (i == at.end()) return;
      size_t n = i->second;
      at.erase(i);
      if (r->collection && !r->gone && r->parent)
        if (Record* p = Find(r->cls, r->parent)) self(self, p);
      out.push_back(std::move(records_[n]));
    };
    for (size_t i = 0, n = records_.size(); i < n; i++)
      if (records_[i]) put(put, records_[i].get());
    records_ = std::move(out);
  }

  // Makes vlt again from the records.
  void Build() {
    Order();
    std::vector<uint8_t> out(vlt_.begin(), vlt_.begin() + datAt_);
    std::vector<Pointer> pointers;
    auto chunk = [&](uint32_t tag) {
      uint32_t at = uint32_t(out.size());
      Add32(out, tag), Add32(out, 0);
      return at;
    };
    auto close = [&](uint32_t at) {
      out.resize(AlignUp(uint32_t(out.size()), 16));
      Put32(&out[at + 4], uint32_t(out.size()) - at);
    };
    uint32_t dat = chunk('DatN');
    std::unordered_map<const Record*, uint32_t> newAt;
    for (auto& rp : records_) {
      Record& r = *rp;
      if (r.gone) continue;
      out.resize(AlignUp(uint32_t(out.size()), 8));
      uint32_t at = uint32_t(out.size());
      newAt[&r] = at;
      if (!r.collection) {
        out.insert(out.end(), vlt_.begin() + r.at, vlt_.begin() + r.at + r.size);
        continue;
      }
      Add32(out, r.key), Add32(out, r.cls), Add32(out, r.parent);
      uint32_t n = uint32_t(r.entries.size()), types = uint32_t(r.types.size()), room = (types + 1) & ~1u;
      Add32(out, n), Add32(out, r.shift), Add32(out, n);
      Add32(out, types << 16 | room);
      if (r.layout != kNone) pointers.push_back({at + 28, r.layout, 1});
      Add32(out, 0);
      for (uint32_t t : r.types) Add32(out, t);
      if (room != types) Add32(out, 0);
      for (const Entry& e : r.entries) {
        Add32(out, e.field);
        if (e.to != kNone) pointers.push_back({uint32_t(out.size()), e.to, 1});
        Add32(out, e.to != kNone ? 0 : e.value);
        uint32_t type = uint32_t(std::find(r.types.begin(), r.types.end(), e.type) - r.types.begin());
        Add32(out, type << 16 | e.flags << 8 | e.more);
      }
      r.size = uint32_t(out.size()) - at;
    }
    for (auto& [r, p] : otherPointers_) pointers.push_back({newAt[r] + p.at, p.to, 1});
    close(dat);
    uint32_t exp = chunk('ExpN');
    uint32_t countAt = uint32_t(out.size()), count = 0;
    Add32(out, 0);
    for (auto& r : records_) {
      if (r->gone) continue;
      Add32(out, r->id), Add32(out, r->type), Add32(out, r->size), Add32(out, newAt[r.get()]);
      count++;
    }
    Put32(&out[countAt], count);
    close(exp);
    uint32_t ptr = chunk('PtrN');
    auto add = [&](uint32_t at, uint32_t type, uint32_t index, uint32_t to) {
      Add32(out, at), Add32(out, type << 16 | index), Add32(out, to);
    };
    add(0, 2, 1, 0);
    for (const Pointer& p : binPointers_) add(p.at, 3, p.section, p.to);
    add(0, 2, 0, 0);
    for (const Pointer& p : pointers) add(p.at, 3, p.section, p.to);
    add(0, 0, 0, 0);
    close(ptr);
    vlt_ = std::move(out);
  }

 private:
  static uint64_t Key(uint32_t cls, uint32_t key) { return uint64_t(cls) << 32 | key; }
  static void Tell(Counts& c, bool ok, bool here) {
    if (ok) c.nodes++;
    else if (here) c.nodesMissed++;
  }
  bool Has(uint32_t cls) const { return classes_.count(cls) != 0; }

  // The size of what a pointer leads to, at most.
  uint32_t Extent(uint32_t to) const {
    uint32_t n = 0;
    if (auto m = made_.find(to); m != made_.end()) n = m->second;
    else if (auto e = std::upper_bound(starts_.begin(), starts_.end(), to); e != starts_.end()) n = *e - to;
    return std::min(n, 4096u);
  }
  // `size` bytes of bin at `at`, with what they point to.
  Bytes Take(uint32_t at, uint32_t size, int depth = 0) {
    Bytes b;
    size = std::min(size, uint32_t(bin_.size()) - at);
    b.data.assign(reinterpret_cast<const char*>(&bin_[at]), size);
    for (uint32_t o = 0; o + 4 <= size; o += 4) {
      auto p = binPointerAt_.find(at + o);
      if (p == binPointerAt_.end()) continue;
      memset(&b.data[o], 0, 4);
      const uint32_t to = binPointers_[p->second].to;
      if (depth > 3 || to >= bin_.size()) continue;
      auto q = std::make_shared<Bytes>(Take(to, Extent(to), depth + 1));
      if (to < readSize_) q->origin = to;
      b.at.push_back({o, std::move(q)});
    }
    return b;
  }

  // A copy of `size` bytes of bin at the end of it, with its pointers; as aligned as the original.
  uint32_t Clone(uint32_t from, uint32_t size, uint32_t room = 0) {
    room = std::max(room, size);
    uint32_t at = AlignUp(uint32_t(bin_.size()), 16) + (from & 15);
    bin_.resize(at + room);
    uint32_t have = std::min(size, at - from);
    memcpy(&bin_[at], &bin_[from], have);
    for (uint32_t o = 0; o + 4 <= size; o += 4) {
      auto p = binPointerAt_.find(from + o);
      if (p == binPointerAt_.end()) continue;
      binPointerAt_[at + o] = uint32_t(binPointers_.size());
      Pointer copy = binPointers_[p->second];
      copy.at = at + o;
      binPointers_.push_back(copy);
    }
    restructured_ = true;
    return at;
  }
  // Records share data until it is written.
  void Own(uint32_t& to, uint32_t size) {
    uint32_t& n = refs_[to];
    if (n <= 1) return;
    n--;
    to = Clone(to, size);
    refs_[to] = 1;
  }
  // Where an array's elements start: after its header (room, count, size, flags), and 8 more for vectors, which
  // are on 16 (the tyres' places, ecar 5E39D209; nothing else has them).
  uint32_t Elements(uint32_t at) const { return at + (Be16(&bin_[at + 6]) & 0x8000 ? 16 : 8); }
  uint32_t DataSize(uint32_t at, const FieldDef& f) const {
    return f.flags & kArray ? Elements(at) - at + uint32_t(Be16(&bin_[at])) * Be16(&bin_[at + 4]) : f.size;
  }

  // Where a field's data is in bin (kNone if it is in the entry itself, or not there).
  uint32_t Locate(Record& r, const FieldDef& f, Entry** entry) {
    *entry = nullptr;
    if (f.flags & kInLayout) {
      if (r.layout == kNone) return kNone;
      Own(r.layout, LayoutSize(r.cls));
      return r.layout + f.offset;
    }
    for (Entry& e : r.entries) {
      if (e.field != f.field) continue;
      *entry = &e;
      if (e.to == kNone) return kNone;
      Own(e.to, DataSize(e.to, f));
      return e.to;
    }
    return kNone;
  }

  bool Set(Record& r, uint32_t field, uint32_t index, uint32_t offset, uint32_t size, uint32_t value) {
    const FieldDef* f = FindField(r.cls, field);
    if (!f) return false;
    Entry* e;
    uint32_t at = Locate(r, *f, &e);
    if (at == kNone) {
      if (!e || !(e->flags & kInline) || index || offset) return false;
      e->value = size == 1   ? value << 24 | (e->value & 0xFFFFFF)
                 : size == 2 ? value << 16 | (e->value & 0xFFFF)
                             : value;
      // Keeps vlt_ right too, for the files that are changed in place.
      if (r.size && !r.changed) {
        uint32_t i = uint32_t(e - r.entries.data());
        Put32(&vlt_[r.at + 32 + ((r.types.size() + 1) & ~size_t(1)) * 4 + i * 12 + 4], e->value);
      }
      changed_ = true;
      return true;
    }
    if (f->flags & kArray) {
      if (index >= Be16(&bin_[at + 2])) return false;
      at = Elements(at) + index * Be16(&bin_[at + 4]);
    } else if (index) {
      return false;
    }
    if (at + offset + size > bin_.size()) return false;
    if (size == 1) bin_[at + offset] = uint8_t(value);
    else if (size == 2) Put16(&bin_[at + offset], value);
    else Put32(&bin_[at + offset], value);
    changed_ = true;
    return true;
  }

  bool Resize(Record& r, uint32_t field, uint32_t count) {
    const FieldDef* f = FindField(r.cls, field);
    if (!f || !(f->flags & kArray) || (count > f->max && f->flags & kInLayout)) return false;
    Entry* e;
    uint32_t at = Locate(r, *f, &e);
    if (at == kNone) return false;
    uint32_t room = Be16(&bin_[at]), had = Be16(&bin_[at + 2]);
    if (count > room) {
      if (!e) return false;
      refs_[e->to] = 0;
      const uint32_t head = Elements(at) - at;
      e->to = at = Clone(at, head + had * f->size, head + count * f->size);
      refs_[at] = 1;
      Put16(&bin_[at], count);
    } else if (count > had) {
      memset(&bin_[Elements(at) + had * f->size], 0, (count - had) * f->size);
    }
    Put16(&bin_[at + 2], count);
    changed_ = true;
    return true;
  }

  bool Add(Record& r, uint32_t field, uint32_t count) {
    const FieldDef* f = FindField(r.cls, field);
    if (!f || f->flags & kInLayout) return false;
    for (const Entry& e : r.entries)
      if (e.field == field) return false;
    bool array = f->flags & kArray;
    if (!array && f->size <= 4) {
      r.entries.push_back({field, 0, f->type, kInline, 0});
    } else {
      const bool vectors = array && f->type == 0x34FDE6BB;
      uint32_t at = AlignUp(uint32_t(bin_.size()), 16) + (array && !vectors ? 8 : 0);  // (elements on 16)
      bin_.resize(at + (array ? (vectors ? 16 : 8) + count * f->size : f->size));
      if (array) Put16(&bin_[at], count), Put16(&bin_[at + 2], count), Put16(&bin_[at + 4], f->size), Put16(&bin_[at + 6], vectors ? 0x8000 : 0);
      refs_[at] = 1;
      r.entries.push_back({field, 0, f->type, array ? kEntryArray : uint8_t(0), 0, at});
    }
    r.shift = 0;  // (the game's own value only spreads the fields it was made for)
    if (std::find(r.types.begin(), r.types.end(), f->type) == r.types.end()) r.types.push_back(f->type);
    Touch(r);
    return true;
  }

  bool Copy(uint32_t cls, uint32_t from, uint32_t parent, uint32_t key, uint32_t id) {
    Record* s = Find(cls, from);
    if (!s || Find(cls, key) || !Find(cls, parent)) return false;
    auto r = std::make_unique<Record>(*s);
    r->id = id, r->key = key, r->parent = parent;
    r->at = r->size = 0;
    if (r->layout != kNone) refs_[r->layout]++;
    for (Entry& e : r->entries)
      if (e.to != kNone) refs_[e.to]++;
    Touch(*r);
    byKey_[Key(cls, key)] = r.get();
    records_.push_back(std::move(r));
    Count(cls, 1);
    return true;
  }

  uint32_t String(const uint32_t* t, uint32_t n) {
    uint32_t at = uint32_t(bin_.size());
    for (uint32_t i = 0; i < n; i++) Add32(bin_, t[i]);
    made_[at] = n * 4;
    restructured_ = changed_ = true;
    return at;
  }
  bool Text(Record& r, uint32_t field, const uint32_t* t, uint32_t n) {
    for (Entry& e : r.entries)
      if (e.field == field) { e.to = String(t, n); Touch(r); return true; }
    return false;
  }
  bool DelField(Record& r, uint32_t field) {
    for (size_t i = 0; i < r.entries.size(); i++)
      if (r.entries[i].field == field) { r.entries.erase(r.entries.begin() + i); r.shift = 0; Touch(r); return true; }
    return false;
  }
  // Data that an element points to.
  bool Blob(Record& r, uint32_t field, uint32_t index, uint32_t offset, const uint32_t* t, uint32_t n) {
    const FieldDef* f = FindField(r.cls, field);
    if (!f) return false;
    Entry* e;
    uint32_t at = Locate(r, *f, &e);
    if (at == kNone) return false;
    if (f->flags & kArray) {
      if (index >= Be16(&bin_[at + 2])) return false;
      at = Elements(at) + index * Be16(&bin_[at + 4]);
    }
    at += offset;
    bin_.resize(AlignUp(uint32_t(bin_.size()), 16));
    uint32_t to = String(t, n);
    if (!n) Add32(bin_, 0);
    auto q = binPointerAt_.find(at);
    if (q != binPointerAt_.end()) binPointers_[q->second].to = to, binPointers_[q->second].section = 1;
    else binPointerAt_[at] = uint32_t(binPointers_.size()), binPointers_.push_back({at, to, 1});
    return true;
  }
  // A record of its own with its parent's fixed fields and nothing else.
  bool New(uint32_t cls, uint32_t parent, uint32_t key, uint32_t id, const uint32_t* name, uint32_t n) {
    Record* p = Find(cls, parent);
    if (Find(cls, key)) return false;
    // (with no parent, any record of the class has the same fixed fields)
    for (size_t i = 0; !p && i < records_.size(); i++)
      if (records_[i]->collection && !records_[i]->gone && records_[i]->cls == cls) p = records_[i].get();
    if (!p) return false;
    auto r = std::make_unique<Record>();
    r->id = id, r->type = p->type, r->collection = true, r->key = key, r->cls = cls, r->parent = parent;
    if (p->layout != kNone) {
      r->layout = Clone(p->layout, LayoutSize(cls));
      refs_[r->layout] = 1;
      if (const FieldDef* f = FindField(cls, 0x9CA1C8F9)) {  // CollectionName
        uint32_t at = r->layout + f->offset, to = String(name, n);
        auto q = binPointerAt_.find(at);
        if (q != binPointerAt_.end()) binPointers_[q->second].to = to;
        else binPointerAt_[at] = uint32_t(binPointers_.size()), binPointers_.push_back({at, to, 1});
      }
    }
    Touch(*r);
    byKey_[Key(cls, key)] = r.get();
    records_.push_back(std::move(r));
    Count(cls, 1);
    return true;
  }

  bool Delete(uint32_t cls, uint32_t key) {
    Record* r = Find(cls, key);
    if (!r) return false;
    // Its children go too, as in VltEd .
    for (auto& c : records_)
      if (c->collection && !c->gone && c->cls == cls && c->parent == key && c.get() != r) Delete(cls, c->key);
    r->gone = true;
    if (r->layout != kNone) refs_[r->layout]--;
    for (Entry& e : r->entries)
      if (e.to != kNone) refs_[e.to]--;
    byKey_.erase(Key(cls, key));
    restructured_ = changed_ = true;
    Count(cls, -1);
    return true;
  }

  void Touch(Record& r) { r.changed = true, restructured_ = changed_ = true; }
  // The class keeps how many records it has.
  void Count(uint32_t cls, int d) {
    auto c = classes_.find(cls);
    if (c == classes_.end()) return;
    uint8_t* n = &vlt_[c->second->at + 4];
    Put32(n, Be32(n) + d);
  }

  std::vector<uint8_t> bin_, vlt_;
  uint32_t datAt_ = 0;
  std::vector<std::unique_ptr<Record>> records_;
  std::unordered_map<uint64_t, Record*> byKey_;
  std::unordered_map<uint32_t, Record*> classes_;
  std::vector<Pointer> binPointers_;
  std::unordered_map<uint32_t, uint32_t> binPointerAt_;  // place -> index
  std::vector<std::pair<Record*, Pointer>> otherPointers_;  // of the other records; `at` within the record
  std::unordered_map<uint32_t, uint32_t> refs_;  // data in bin -> records that use it
  std::unordered_map<uint32_t, uint32_t> made_;  // texts and such that were added: place -> size
  std::vector<uint32_t> starts_;                 // where data starts in bin as read, and its end
  uint32_t readSize_ = 0;
  bool changed_ = false, restructured_ = false;
};

// ---- reading mods.dat ----

struct Block {
  char name[24];
  uint32_t offset, stored, size;
};
static_assert(sizeof(Block) == 36);

class DataFile {
 public:
  explicit DataFile(const std::string& path) : file_(fopen(path.c_str(), "rb")) {
    uint32_t head[3] = {};
    if (!file_ || fread(head, sizeof head, 1, file_) != 1 || memcmp(head, "PSMD", 4) || head[1] != 1 || head[2] > 256) return;
    blocks_.resize(head[2]);
    if (fread(blocks_.data(), sizeof(Block), head[2], file_) != head[2]) blocks_.clear();
  }
  ~DataFile() {
    if (file_) fclose(file_);
  }
  bool Has(const std::string& name) const {
    for (const Block& b : blocks_)
      if (!strncmp(b.name, name.c_str(), sizeof b.name)) return true;
    return false;
  }
  std::vector<std::string> Names() const {
    std::vector<std::string> n;
    for (const Block& b : blocks_) n.push_back(std::string(b.name, strnlen(b.name, sizeof b.name)));
    return n;
  }
  template <class T>
  bool Read(const std::string& name, std::vector<T>& out) {
    for (const Block& b : blocks_) {
      if (strncmp(b.name, name.c_str(), sizeof b.name)) continue;
      std::vector<uint8_t> in(b.stored);
      if (fseek(file_, long(b.offset), SEEK_SET) || fread(in.data(), 1, in.size(), file_) != in.size()) return false;
      out.resize(b.size / sizeof(T));
      return std::make_unique<rt::Inflate>(in.data(), in.size(), reinterpret_cast<uint8_t*>(out.data()), out.size() * sizeof(T))->Run();
    }
    return false;
  }

 private:
  FILE* file_;
  std::vector<Block> blocks_;
};

}  // namespace moddb
