// The attribute databases while the game runs (mods_live.h).
//
// The game makes an object of each record as it loads a database ("Collection", 32 bytes):
//   +0 its fields' table, +4 u16 its size, +6 u16 how many, +8 u16 users, +10 u8 the longest way, +11 u8 the key's turn,
//   +12 the parent, +16 key, +20 class, +24 fixed fields' data (layout), +28 the database
// The table's entries are 12 bytes: field, value or where it is, u16 type, u8 longest way from here, u8 flags; free: flag
// 0x80 not set. A field is at (key turned left % size) or up to that way further on. The objects of cars, cameras and so on
// keep a record's address and that of its fixed data, and read the values from there each time: so values are changed where
// they are, and a table that is full is replaced rather than moved.
#include "mods_live.h"

#include <algorithm>
#include <map>

#include "rt.h"

PPC_FUNC(sub_8227B888);  // the place of a key in a table of records
PPC_FUNC(sub_8227C430);  // takes what is at a place out
PPC_FUNC(sub_8227B7D0);  // puts one in
PPC_FUNC(sub_82274CD8);  // a type by its name

namespace moddb {
namespace {

constexpr uint32_t kDatabase = 0x832A9484;
constexpr uint8_t kUsed = 0x80, kFixed = 0x10, kStatic = 0x20;

using rt::Ld16;
using rt::Ld32;
using rt::Ld8;
using rt::St16;
using rt::St32;
using rt::St8;

// ---- guest memory of our own ----

uint32_t g_at = 0, g_left = 0, g_taken = 0;
uint32_t Grab(uint32_t size, uint32_t past16 = 0) {  // on 16 bytes, plus `past16`
  size = AlignUp(size + past16, 16);
  if (size > g_left) {
    const uint32_t chunk = std::max(size, 65536u), at = rt::Alloc(rt::Region::Virtual, chunk);
    if (!at) return 0;
    g_at = at, g_left = chunk, g_taken += chunk;
  }
  const uint32_t at = g_at + past16;
  g_at += size, g_left -= size;
  return at;
}

// What pointers point to: written once, then shared.
std::map<std::string, uint32_t> g_placed;
void Serial(const Bytes& b, std::string* s) {
  s->append(std::to_string(b.data.size())).append(":").append(b.data);
  for (const auto& [at, to] : b.at) s->append("@").append(std::to_string(at)).append("="), Serial(*to, s);
}
uint32_t Place(const Bytes& b) {
  std::string key;
  Serial(b, &key);
  uint32_t& at = g_placed[key];
  if (at) return at;
  const uint32_t mine = Grab(std::max(uint32_t(b.data.size()), 4u));
  if (!mine) return 0;
  memcpy(rt::Host(mine), b.data.data(), b.data.size());
  for (const auto& [o, to] : b.at) St32(mine + o, Place(*to));
  return g_placed[key] = mine;
}

// ---- finding things ----

uint32_t FindIn(uint32_t table, uint32_t key) {
  const uint32_t slots = Ld32(table), size = Ld16(table + 4);
  if (!size || !Ld16(table + 6)) return 0;
  uint32_t i = key % size;
  for (uint32_t n = 0, most = Ld32(slots + i * 12 + 8); n <= most; n++, i = (i + 1) % size) {
    const uint32_t s = slots + i * 12, v = Ld32(s + 4);
    if (v != s && Ld32(s) == key) return v;
  }
  return 0;
}
uint32_t ClassOf(uint32_t cls) {
  const uint32_t db = Ld32(kDatabase);
  return db ? FindIn(Ld32(db + 4) + 8, cls) : 0;
}
uint32_t RecordsOf(uint32_t cls) { return Ld32(cls + 4) + 20; }
uint32_t FindRecord(uint32_t cls, uint32_t key) {
  const uint32_t c = ClassOf(cls);
  return c ? FindIn(RecordsOf(c), key) : 0;
}

uint32_t Home(uint32_t record, uint32_t field, uint32_t size) {
  // (as the PowerPC shifts: by 32 to 63 leaves nothing, and some records' turn is that)
  auto by = [](uint32_t n) { return n & 63; };
  const uint32_t turn = by(Ld8(record + 11)), back = by(32 - Ld8(record + 11));
  return ((turn < 32 ? field << turn : 0) | (back < 32 ? field >> back : 0)) % size;
}
uint32_t FindNode(uint32_t record, uint32_t field) {
  const uint32_t slots = Ld32(record), size = Ld16(record + 4);
  if (!size || !Ld16(record + 6)) return 0;
  uint32_t i = Home(record, field, size);
  for (uint32_t n = 0, most = Ld8(slots + i * 12 + 10); n <= most; n++, i = (i + 1) % size) {
    const uint32_t s = slots + i * 12;
    if (Ld8(s + 11) & kUsed && Ld32(s) == field) return s;
  }
  return 0;
}

std::map<uint32_t, uint32_t> g_types;  // name -> number
uint32_t TypeOf(PPCContext& ctx, uint8_t* base, uint32_t name) {
  auto [t, isNew] = g_types.insert({name, 0});
  if (isNew) {
    PPCContext c = ctx;
    const uint32_t db = Ld32(kDatabase);
    c.r3.u64 = db, c.r4.u64 = name;
    sub_82274CD8(c, base);
    t->second = (c.r3.u32 - Ld32(Ld32(db + 4) + 24)) / 16;
  }
  return t->second;
}

// ---- writing ----

// The game's note of the record that a reference (class, key, note) leads to: no longer right once the key changes.
void ForgetNote(uint32_t word) {
  const uint32_t note = Ld32(word);
  if (note >= 0x10000 && !(note & 3) && rt::AllocationSize(note) && Ld32(note + 16) == Ld32(word - 4)) St32(word, 0);
}

// `size` bytes from `at` in b go to `live`; those that are the same in a (from atA) stay as they are.
uint32_t Write(uint32_t live, const Bytes* a, uint32_t atA, const Bytes& b, uint32_t at, uint32_t size) {
  uint32_t n = 0;
  auto byte = [](const Bytes& x, uint32_t i) { return i < x.data.size() ? uint8_t(x.data[i]) : uint8_t(0); };
  auto same = [&](uint32_t o) { return a && atA + o < a->data.size() && byte(*a, atA + o) == byte(b, at + o); };
  for (uint32_t o = 0; o < size;) {
    if (!((live + o) & 3) && o + 4 <= size) {
      const Bytes *was = a ? a->To(atA + o) : nullptr, *is = b.To(at + o);
      if (is) {
        if (!was || !was->Same(*is)) St32(live + o, Place(*is)), n++;
      } else if (was || !(same(o) && same(o + 1) && same(o + 2) && same(o + 3))) {
        const uint32_t v = byte(b, at + o) << 24 | byte(b, at + o + 1) << 16 | byte(b, at + o + 2) << 8 | byte(b, at + o + 3);
        // (a reference whose key changes: the note after it first)
        if (o + 8 <= size && rt::Ld32(live + o) != v && at + o + 8 <= b.data.size() && !Be32(reinterpret_cast<const uint8_t*>(&b.data[at + o + 4])) &&
            !b.To(at + o + 4))
          ForgetNote(live + o + 4);
        St32(live + o, v), n++;
      }
      o += 4;
    } else {
      if (!same(o)) St8(live + o, byte(b, at + o)), n++;
      o++;
    }
  }
  return n;
}

struct ArrayHead {
  uint32_t room = 0, count = 0, size = 0, first = 8;
};
ArrayHead HeadOf(const Bytes& b, uint32_t at) {
  ArrayHead h;
  if (b.data.size() < at + 8) return h;
  const auto* p = reinterpret_cast<const uint8_t*>(&b.data[at]);
  return {Be16(p), Be16(p + 2), Be16(p + 4), Be16(p + 6) & 0x8000 ? 16u : 8u};
}

// An array in the game's memory; false: it has no room for it.
bool WriteArray(uint32_t live, const Bytes* a, uint32_t atA, const Bytes& b, uint32_t at, uint32_t* n) {
  const ArrayHead h = HeadOf(b, at), was = a ? HeadOf(*a, atA) : ArrayHead{};
  const uint32_t room = Ld16(live), count = Ld16(live + 2), size = Ld16(live + 4), first = Ld16(live + 6) & 0x8000 ? 16 : 8;
  if (h.count > room || h.size != size || h.first != first) return false;
  if (h.count < count) St16(live + 2, uint16_t(h.count)), ++*n;
  for (uint32_t i = 0; i < h.count; i++) {
    const bool had = a && i < was.count && i < count;
    *n += Write(live + first + i * size, had ? a : nullptr, atA + was.first + i * size, b, at + h.first + i * size, size);
  }
  if (h.count > count) St16(live + 2, uint16_t(h.count)), ++*n;
  return true;
}

uint32_t NewData(PPCContext& ctx, uint8_t* base, const FieldImage& f, const FieldDef& d) {
  const Bytes& b = f.data;
  if (!(d.flags & kArray)) {
    const uint32_t at = Grab(std::max(uint32_t(b.data.size()), 4u));
    if (at) Write(at, nullptr, 0, b, 0, uint32_t(b.data.size()));
    return at;
  }
  const ArrayHead h = HeadOf(b, 0);
  const uint32_t at = Grab(h.first + std::max(h.count, 1u) * h.size, h.first == 8 ? 8 : 0);  // (elements on 16)
  if (!at) return 0;
  St16(at, uint16_t(std::max(h.count, 1u))), St16(at + 2, 0), St16(at + 4, uint16_t(h.size));
  St16(at + 6, uint16_t(TypeOf(ctx, base, f.type) | (h.first == 16 ? 0x8000 : 0)));
  uint32_t n = 0;
  WriteArray(at, nullptr, 0, b, 0, &n);
  return at;
}

// ---- a record's table of fields ----

void Put(uint32_t record, uint32_t slots, uint32_t size, uint32_t field, uint32_t value, uint32_t type, uint8_t flags) {
  const uint32_t home = Home(record, field, size);
  uint32_t i = home, way = 0;
  while (Ld8(slots + i * 12 + 11) & kUsed) i = (i + 1) % size, way++;
  const uint32_t s = slots + i * 12;
  St32(s, field), St32(s + 4, value), St16(s + 8, uint16_t(type));
  St8(s + 11, flags | kUsed);
  if (way > Ld8(slots + home * 12 + 10)) St8(slots + home * 12 + 10, uint8_t(way));
  if (way > Ld8(record + 10)) St8(record + 10, uint8_t(way));
}
uint32_t NewTable(uint32_t size) {
  const uint32_t slots = Grab(size * 12);
  for (uint32_t i = 0; slots && i < size; i++) {
    const uint32_t s = slots + i * 12;
    St32(s, 0), St32(s + 4, s), St16(s + 8, 0), St8(s + 10, 0), St8(s + 11, 0);
  }
  return slots;
}
bool AddNode(uint32_t record, uint32_t field, uint32_t value, uint32_t type, uint8_t flags) {
  const uint32_t size = Ld16(record + 4), n = Ld16(record + 6), slots = Ld32(record);
  if (n >= size) {
    const uint32_t more = n + 8, mine = NewTable(more);
    if (!mine) return false;
    St8(record + 10, 0);
    for (uint32_t i = 0; i < size; i++) {
      const uint32_t s = slots + i * 12;
      if (Ld8(s + 11) & kUsed) Put(record, mine, more, Ld32(s), Ld32(s + 4), Ld16(s + 8), Ld8(s + 11));
    }
    Put(record, mine, more, field, value, type, flags);
    St32(record, mine);  // (the old one stays as it is, for who is reading it)
    St16(record + 4, uint16_t(more));
  } else {
    Put(record, slots, size, field, value, type, flags);
  }
  St16(record + 6, uint16_t(n + 1));
  return true;
}
void RemoveNode(uint32_t record, uint32_t node) {
  St8(node + 11, 0), St32(node + 4, node), St32(node, 0);
  St16(record + 6, uint16_t(Ld16(record + 6) - 1));
}

// Data of a field that was taken out or outgrown its place, for when it comes back.
std::map<std::pair<uint32_t, uint32_t>, uint32_t> g_spare;  // record, field

struct Parked {
  uint32_t record;
  RecordImage as;
  bool found;  // the game still finds it: something there has it as its parent
};
std::map<std::pair<uint32_t, uint32_t>, Parked> g_parked;  // class, key: records taken out

void WriteField(PPCContext& ctx, uint8_t* base, uint32_t record, const RecordImage& r, const FieldImage* a, const FieldImage* b, bool stays,
                LiveCounts* c) {
  const uint32_t field = a ? a->field : b->field;
  const FieldDef* d = FindField(r.cls, field);
  if (!d || (a && b && a->Same(*b))) return;
  const uint32_t node = FindNode(record, field);
  if (!b) {
    if (!stays) return void(c->left++);
    if (!node) return;
    if (!(Ld8(node + 11) & (kInline | kFixed | kStatic))) g_spare[{record, field}] = Ld32(node + 4);
    RemoveNode(record, node), c->fields++;
    return;
  }
  if (node && Ld8(node + 11) & (kFixed | kStatic)) return void(c->left++);
  const bool here = node && Ld8(node + 11) & kInline;
  const bool inside = b->here || b->text;  // (in the table itself)
  if (node && here && inside) return St32(node + 4, b->text ? Place(b->data) : b->value), void(c->values++);
  const bool array = d->flags & kArray;
  if (node && !here && !inside) {
    const uint32_t live = Ld32(node + 4);
    const Bytes* was = a && !a->here && !a->text ? &a->data : nullptr;
    if (!array) return void(c->values += Write(live, was, 0, b->data, 0, uint32_t(b->data.data.size())));
    if (WriteArray(live, was, 0, b->data, 0, &c->values)) return;
  }
  if (!stays) return void(c->left++);
  uint32_t value = b->text ? Place(b->data) : b->value;
  if (!inside) {
    value = 0;
    uint32_t& spare = g_spare[{record, field}];
    if (spare && !array) Write(value = spare, nullptr, 0, b->data, 0, uint32_t(b->data.data.size()));
    else if (uint32_t n = 0; spare && WriteArray(spare, nullptr, 0, b->data, 0, &n)) value = spare;
    if (!value) value = NewData(ctx, base, *b, *d);
    if (!value) return void(c->left++);
    spare = 0;
    if (node && !here) spare = Ld32(node + 4);  // (outgrown)
  }
  const uint32_t type = TypeOf(ctx, base, b->type);
  if (node) St32(node + 4, value), St8(node + 11, b->flags | kUsed), c->fields++;
  else if (AddNode(record, field, value, type, b->flags)) c->fields++;
  else c->left++;
}

void SetParent(uint32_t record, uint32_t parent) {
  const uint32_t was = Ld32(record + 12);
  if (was == parent) return;
  if (parent) St16(parent + 8, uint16_t(Ld16(parent + 8) + 1));
  St32(record + 12, parent);
  if (was && Ld16(was + 8) > 1) St16(was + 8, uint16_t(Ld16(was + 8) - 1));
}

void WriteRecord(PPCContext& ctx, uint8_t* base, uint32_t record, const RecordImage& a, const RecordImage& b, bool stays, LiveCounts* c) {
  if (a.parent != b.parent) {
    const uint32_t parent = b.parent ? FindRecord(b.cls, b.parent) : 0;
    if (stays && (parent || !b.parent)) SetParent(record, parent), c->fields++;
    else c->left++;
  }
  const uint32_t layout = Ld32(record + 24);
  if (a.hasLayout && b.hasLayout && layout && !a.layout.Same(b.layout)) {
    const ClassDef* cls = FindClass(b.cls);
    for (uint32_t i = 0; cls && i < cls->count; i++) {
      const FieldDef& d = g_fields[cls->first + i];
      if (!(d.flags & kInLayout)) continue;
      if (!(d.flags & kArray)) c->values += Write(layout + d.offset, &a.layout, d.offset, b.layout, d.offset, d.size);
      else if (!WriteArray(layout + d.offset, &a.layout, d.offset, b.layout, d.offset, &c->values)) c->left++;
    }
  }
  size_t i = 0, k = 0;
  while (i < a.fields.size() || k < b.fields.size()) {
    const FieldImage *x = i < a.fields.size() ? &a.fields[i] : nullptr, *y = k < b.fields.size() ? &b.fields[k] : nullptr;
    if (x && y && x->field != y->field) (x->field < y->field ? y : x) = nullptr;
    WriteField(ctx, base, record, b, x, y, stays, c);
    i += x != nullptr, k += y != nullptr;
  }
}

void Enter(PPCContext& ctx, uint8_t* base, uint32_t cls, uint32_t key, uint32_t record) {
  PPCContext c = ctx;
  c.r3.u64 = RecordsOf(cls), c.r4.u64 = key, c.r5.u64 = record;
  sub_8227B7D0(c, base);
}
void TakeOut(PPCContext& ctx, uint8_t* base, uint32_t cls, uint32_t key) {
  PPCContext c = ctx;
  c.r3.u64 = RecordsOf(cls), c.r4.u64 = key;
  sub_8227B888(c, base);
  c.r4.u64 = c.r3.u32, c.r3.u64 = RecordsOf(cls);
  sub_8227C430(c, base);
}

// A record that the database didn't have when the game loaded it.
uint32_t NewRecord(PPCContext& ctx, uint8_t* base, uint32_t cls, const RecordImage& r, uint32_t vault) {
  const uint32_t parent = r.parent ? FindRecord(r.cls, r.parent) : 0;
  if (r.parent && !parent) return 0;
  uint32_t like = parent;  // (any of the class: it is in the same database)
  const uint32_t table = RecordsOf(cls);
  for (uint32_t i = 0, n = Ld16(table + 4); !like && i < n; i++)
    if (const uint32_t s = Ld32(table) + i * 12; Ld32(s + 4) != s) like = Ld32(s + 4);
  if (!like) return 0;
  const uint32_t size = uint32_t(r.layout.data.size()), at = Grab(32), layout = r.hasLayout ? Grab(std::max(size, 4u)) : 0;
  const uint32_t fields = uint32_t(r.fields.size()), slots = fields ? NewTable(fields) : 0;
  if (!at || (r.hasLayout && !layout) || (fields && !slots)) return 0;
  St32(at, slots), St16(at + 4, uint16_t(fields)), St16(at + 6, 0), St16(at + 8, 1), St8(at + 10, 0), St8(at + 11, 0);
  St32(at + 12, 0), St32(at + 16, r.key), St32(at + 20, cls), St32(at + 24, layout), St32(at + 28, vault ? vault : Ld32(like + 28));
  if ((vault = Ld32(at + 28))) St32(vault + 12, Ld32(vault + 12) + 1);
  const uint32_t users = Ld32(cls + 4) + 16;
  St16(users, uint16_t(Ld16(users) + 1));
  SetParent(at, parent);
  if (layout) {
    memcpy(rt::Host(layout), r.layout.data.data(), size);
    for (const auto& [o, to] : r.layout.at) St32(layout + o, Place(*to));
    // (an array in it keeps its type's number)
    const ClassDef* c = FindClass(r.cls);
    for (uint32_t i = 0; c && i < c->count; i++)
      if (const FieldDef& d = g_fields[c->first + i]; (d.flags & (kInLayout | kArray)) == (kInLayout | kArray)) {
        const uint32_t h = layout + d.offset + 6;
        St16(h, uint16_t(TypeOf(ctx, base, d.type) | (Ld16(h) & 0x8000)));
      }
  }
  for (const FieldImage& f : r.fields) {
    const FieldDef* d = FindField(r.cls, f.field);
    const uint32_t value = f.here ? f.value : f.text ? Place(f.data) : d ? NewData(ctx, base, f, *d) : 0;
    if (f.here || value) AddNode(at, f.field, value, TypeOf(ctx, base, f.type), f.flags);
  }
  return at;
}

bool IsParent(uint32_t cls, uint32_t record) {
  const uint32_t table = RecordsOf(cls);
  for (uint32_t i = 0, n = Ld16(table + 4); i < n; i++) {
    const uint32_t s = Ld32(table) + i * 12, r = Ld32(s + 4);
    if (r != s && Ld32(r + 12) == record) return true;
  }
  return false;
}

// Takes out what isn't wanted any more. The game looks a record's parents up by their names, so one stays until
// nothing there comes from it (an event that is loaded has the records of the choice it was loaded with).
void TakeOutParked(PPCContext& ctx, uint8_t* base) {
  for (bool again = true; again;) {
    again = false;
    for (auto& [name, p] : g_parked) {
      const uint32_t cls = p.found ? ClassOf(name.first) : 0;
      if (!cls || IsParent(cls, p.record)) continue;
      TakeOut(ctx, base, cls, name.second);
      p.found = false, again = true;
    }
  }
}

}  // namespace

void Compare(Vault& before, Vault& after, std::vector<Change>* out) {
  std::vector<Change> added;
  after.Order();
  after.Each([&](Record& r) {
    Change c;
    c.is = true, c.after = after.Image(r);
    if (Record* w = before.Find(r.cls, r.key)) {
      c.was = true, c.before = before.Image(*w);
      if (!c.before.Same(c.after)) out->push_back(std::move(c));
    } else {
      added.push_back(std::move(c));
    }
  });
  // (records that others may name as their parent come first, those that go last)
  out->insert(out->begin(), std::make_move_iterator(added.begin()), std::make_move_iterator(added.end()));
  before.Each([&](Record& r) {
    if (after.Find(r.cls, r.key)) return;
    Change c;
    c.was = true, c.before = before.Image(r);
    out->push_back(std::move(c));
  });
}

void ApplyLive(PPCContext& ctx, uint8_t* base, std::vector<Change>& changes, bool stays, uint32_t vault, LiveCounts* counts) {
  bool out = false;
  for (Change& c : changes) {
    const RecordImage& r = c.is ? c.after : c.before;
    const uint32_t cls = ClassOf(r.cls), record = cls ? FindIn(RecordsOf(cls), r.key) : 0;
    if (!cls || (c.was && !record)) {
      if (stays) counts->left++;
      continue;
    }
    if (c.was && c.is) {
      WriteRecord(ctx, base, record, c.before, c.after, stays, counts);
    } else if (!stays) {
      counts->left++;
    } else if (c.is) {
      auto parked = g_parked.find({r.cls, r.key});
      if (parked != g_parked.end()) {
        if (!parked->second.found) Enter(ctx, base, cls, r.key, parked->second.record);
        WriteRecord(ctx, base, parked->second.record, parked->second.as, c.after, true, counts);
        g_parked.erase(parked), counts->records++;
      } else if (const uint32_t made = record ? 0 : NewRecord(ctx, base, cls, r, vault)) {
        Enter(ctx, base, cls, r.key, made), counts->records++;
      } else {
        counts->left++;
      }
    } else {  // (what still uses it keeps it)
      g_parked[{r.cls, r.key}] = {record, std::move(c.before), true}, counts->records++, out = true;
    }
  }
  if (out) TakeOutParked(ctx, base);
}

uint32_t LiveRecord(uint32_t cls, uint32_t key) { return FindRecord(cls, key); }

void ForgetLive() {
  g_at = g_left = g_taken = 0;
  g_placed.clear(), g_types.clear(), g_spare.clear(), g_parked.clear();
}
uint32_t LiveMemory() { return g_taken; }

// ---- for tests ----

namespace {
uint32_t Differ(uint32_t live, const Bytes& b, uint32_t at, uint32_t size, int depth = 0) {
  uint32_t n = 0;
  for (uint32_t o = 0; o + 4 <= size; o += 4) {
    if (at + o + 4 > b.data.size()) break;
    const uint32_t v = Be32(reinterpret_cast<const uint8_t*>(&b.data[at + o])), l = Ld32(live + o);
    if (const Bytes* to = b.To(at + o)) {
      if (!l) n++;
      else if (depth < 3) n += Differ(l, *to, 0, std::min(uint32_t(to->data.size()), 64u), depth + 1) != 0;
    } else if (l != v && !(!v && o && l >= 0x10000 && !(l & 3) && rt::AllocationSize(l) && Ld32(l + 16) == Ld32(live + o - 4))) {
      n++;
    }
  }
  for (uint32_t o = size & ~3u; o < size; o++) n += at + o < b.data.size() && Ld8(live + o) != uint8_t(b.data[at + o]);
  return n;
}
uint32_t DifferArray(uint32_t live, const Bytes& b, uint32_t at) {
  const ArrayHead h = HeadOf(b, at);
  if (Ld16(live + 2) != h.count || Ld16(live + 4) != h.size) return 1;
  return Differ(live + h.first, b, at + h.first, h.count * h.size);
}
}  // namespace

uint32_t CheckLive(PPCContext& ctx, uint8_t* base, Vault& v, const char* name, bool tell) {
  uint32_t wrong = 0, records = 0, told = 0;
  std::map<uint32_t, uint32_t> per, had;
  v.Each([&](Record& rec) {
    const RecordImage r = v.Image(rec);
    records++, had[r.cls]++;
    const uint32_t live = FindRecord(r.cls, r.key);
    uint32_t n = 0;
    auto say = [&](const char* what, uint32_t field, uint32_t k) {
      if (!k) return;
      n += k;
      if (tell && told++ < 9000) PS_LOG("mods", "check: %s %08X/%08X %s %08X: %u", name, r.cls, r.key, what, field, k);
    };
    if (!live) return say("record", 0, 1), void(per[r.cls] += n), void(wrong += n);
    const uint32_t parent = Ld32(live + 12);
    say("parent", r.parent, (parent ? Ld32(parent + 16) : 0) != r.parent && (parent || FindRecord(r.cls, r.parent)));
    const ClassDef* c = FindClass(r.cls);
    for (uint32_t i = 0; r.hasLayout && c && i < c->count; i++) {
      const FieldDef& d = g_fields[c->first + i];
      if (d.flags & kInLayout)
        say("fixed", d.field, d.flags & kArray ? DifferArray(Ld32(live + 24) + d.offset, r.layout, d.offset) : Differ(Ld32(live + 24) + d.offset, r.layout, d.offset, d.size));
    }
    say("fields", uint32_t(r.fields.size()), Ld16(live + 6) != r.fields.size());
    for (const FieldImage& f : r.fields) {
      const uint32_t node = FindNode(live, f.field);
      const FieldDef* d = FindField(r.cls, f.field);
      if (!node || !d) { say("no field", f.field, 1); continue; }
      if (Ld16(node + 8) != TypeOf(ctx, base, f.type)) say("type", f.field, 1);
      if (f.text) say("text", f.field, !Ld32(node + 4) || strncmp(reinterpret_cast<const char*>(rt::Host(Ld32(node + 4))), f.data.data.c_str(), f.data.data.size()));
      else if (f.here) say("value", f.field, Ld32(node + 4) != f.value);
      else say("data", f.field, d->flags & kArray ? DifferArray(Ld32(node + 4), f.data, 0) : Differ(Ld32(node + 4), f.data, 0, uint32_t(f.data.data.size())));
    }
    if (n) per[r.cls] += n;
    wrong += n;
  });
  for (const auto& [cls, n] : had) {  // more in the game than there should be
    const uint32_t c = ClassOf(cls), live = c ? Ld16(RecordsOf(c) + 6) : 0;
    if (tell && live > n) PS_LOG("mods", "check: %s class %08X: %u records, %u in the game", name, cls, n, live);
  }
  PS_LOG("mods", "check: %s: %u records, %u values differ in %zu classes", name, records, wrong, per.size());
  return wrong;
}

}  // namespace moddb
