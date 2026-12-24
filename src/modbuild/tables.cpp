// What a mod changed, as tables of changes for the 360's databases (the operations are in src/runtime/mods.cpp).
#include <algorithm>
#include <optional>

#include "db.h"

namespace modbuild {
namespace {

enum : uint32_t { kNode = 1, kSet = 2, kDelete = 5, kResize = 6, kAdd = 7, kTxt = 9, kNew = 10, kDelField = 11, kBlob = 12, kParent = 13, kVault = 14 };
constexpr uint32_t kRef = 0x2B936EB7, kPartList = 0x3BD01332, kUpgrade = 0x1C95C17F, kShopPart = 0x3DD829BA, kName = 0x9CA1C8F9, kSoundClass = 0x6D483F8F,
                   kPartClass = 0xCB83AEF7;
uint32_t Cls(Key k) { return uint32_t(k >> 32); }
uint32_t Record(Key k) { return uint32_t(k); }
bool CurveType(uint32_t t) { return IsCurve(t, 28) || IsCurve(t, 32) || t == kUpgrade; }
uint32_t Big(std::string_view s) {
  uint32_t v = 0;
  for (char c : s) v = v << 8 | uint8_t(c);
  return v;
}
void Text(Table& t, std::string b) {  // count of words, then them
  b.resize((b.size() + 3) & ~size_t(3));
  t.push_back(uint32_t(b.size() / 4));
  for (size_t i = 0; i < b.size(); i += 4) t.push_back(Big(std::string_view(b).substr(i, 4)));
}
std::string Swapped(std::string s) {
  for (size_t i = 0; i + 4 <= s.size(); i += 4) std::reverse(s.begin() + i, s.begin() + i + 4);
  return s;
}
// What an element points to, as the 360 has it.
std::optional<std::string> Target(uint32_t type, const Elem& e, int o, const std::string& s) {
  if (const int64_t z = NumbersAt(type, o, e.raw); z >= 0) return int64_t(s.size()) < z ? std::nullopt : std::optional(Swapped(s.substr(0, size_t(z))));
  if (type == 0x7D8DC244) {  // a script, ready to run: its size is given
    const size_t z = Le(e.raw, 0);
    return s.size() < z ? std::nullopt : std::optional(s.substr(0, z));
  }
  if ((type == kPartList && o == 8) || type == kShopPart || type == kUpgrade || type == 0x5CE9017B) return s;
  return s.substr(0, s.find('\0')) + '\0';
}
std::vector<std::string> Words(const std::string& s) {
  std::vector<std::string> r(1);
  for (char c : s) {
    if (c == ' ') r.emplace_back();
    else r.back().push_back(c);
  }
  return r;
}
std::string Upper(std::string s) {
  for (char& c : s) if (c >= 'a' && c <= 'z') c -= 32;
  return s;
}
bool Ends(const std::string& s, const char* e) { const size_t n = strlen(e); return s.size() >= n && !s.compare(s.size() - n, n, e); }

struct Maker {
  const Db &P, &R, &X;
  const Names& names;
  std::unordered_set<Key> bad;
  std::unordered_set<uint32_t> xvaults, sounds;  // sounds: classes only the sounds have
  std::unordered_map<uint32_t, std::vector<uint32_t>> keys;  // record -> which of the car classes have one of that name
  std::map<std::string, int> why;
  const uint32_t pv = NameHash("pvehicle"), car = NameHash("car"), preset = NameHash("presetride");
  bool withBad = false;  // (now: may what is made point to the new cars' records)
  bool choice = false;   // (R has more on top, and all of it exists)

  Maker(const Db& p, const Db& r, const Db& x, const Names& n) : P(p), R(r), X(x), names(n) {
    for (const auto& v : X.vaults) xvaults.insert(NameHash(v));
    for (const Db* d : {&X, &R, &P})
      for (const auto& [k, rec] : d->recs)
        if (const uint32_t c = Cls(k); c == pv || c == car || c == preset) {
          auto& v = keys[Record(k)];
          if (std::find(v.begin(), v.end(), c) == v.end()) v.push_back(c);
        }
  }
  bool IsNew(Key k) const { return !P.Get(k) && !X.Get(k); }
  bool Exists(Key k) const {
    if (!X.Get(k) && !(R.Get(k) && (choice || IsNew(k)))) return false;
    if (withBad) return true;
    return !bad.count(k) && !(sounds.count(Cls(k)) && R.Get(k) && IsNew(k));
  }
  template <class F>
  void Refs(Key k, uint32_t field, const Value& v, const F& f) const {
    const Field* d = R.Find(Cls(k), field);
    if (!d) return;
    for (const Elem& e : v) {
      if (e.text) continue;
      if (d->type == kRef && e.raw.size() >= 8) {
        if (Le(e.raw, 4)) f(MakeKey(Le(e.raw, 0), Le(e.raw, 4)));
      } else if (!CurveType(d->type)) {
        for (size_t i = 0; i + 4 <= e.raw.size(); i += 4)
          if (const uint32_t w = Le(e.raw, i); w > 0xFFFF)
            if (auto q = keys.find(w); q != keys.end())
              for (uint32_t c : q->second) f(MakeKey(c, w));
      }
    }
  }
  template <class F>
  void RefsOf(Key k, const F& f) const {
    if (const Rec* r = R.Get(k))
      for (const auto& v : r->val) Refs(k, v.first, *v.second, f);
  }

  // The words that make the 360's value what R has. `full`: all of it, not only what differs from P.
  std::optional<Table> Make(Key k, uint32_t field, bool full) {
    const Field& d = *R.Find(Cls(k), field);
    const Value& now = **R.Get(k, field);
    const ValuePtr *po = full ? nullptr : P.Get(k, field), *px = full ? nullptr : X.Get(k, field);
    const Value* old = po ? po->get() : nullptr;
    bool lost = false;
    Refs(k, field, now, [&](Key r) { lost |= !Exists(r) && R.classes.count(Cls(r)) && (d.type == kRef || bad.count(r)); });
    if (lost) return why["refers to something left out"]++, std::nullopt;
    Table out;
    if (!now.empty() && now[0].text) {
      out = {kTxt << 24, field};
      Text(out, now[0].raw + '\0');
      return out;
    }
    if ((d.flags & 1) && (!px || (*px)->size() != now.size())) {
      out = {kResize << 24, field, uint32_t(now.size())};
      if (!px || (*px)->size() < now.size() || !old || old->size() != now.size()) old = nullptr;
    }
    for (size_t i = 0; i < now.size(); i++) {
      const Elem& e = now[i];
      const Elem* oe = old && i < old->size() && !(*old)[i].text ? &(*old)[i] : nullptr;
      const int n = int(e.raw.size()), step = n >= 4 ? 4 : n;
      for (int o = 0; o < n; o += step) {
        if (e.HasPtr(o)) {
          const std::string *a = e.At(o), *b = oe ? oe->At(o) : nullptr;
          if (oe && a && b && *a == *b) {
            continue;
          }
          if (!a) {
            if (oe && oe->HasPtr(o) && !b) continue;
            return why["pointer"]++, std::nullopt;
          }
          auto t = Target(d.type, e, o, *a);
          if (!t) return why["pointer"]++, std::nullopt;
          if (b && Target(d.type, *oe, o, *b) == t) continue;
          out.insert(out.end(), {kBlob << 24 | uint32_t(o), field, uint32_t(i) << 16});
          if (t->empty()) out.push_back(0);
          else Text(out, *t);
          continue;
        }
        const std::string_view w = std::string_view(e.raw).substr(o, step);
        if (oe && std::string_view(oe->raw).substr(std::min<size_t>(o, oe->raw.size()), step) == w) continue;
        Order m = OrderOf(d.type, o, int(w.size()));
        if (n == 4 && !(d.flags & 1)) m = d.size == 1 ? Order::kRaw : d.size == 2 ? Order::kHalves : m;
        if (m == Order::kUnknown) return why["byte order not known"]++, std::nullopt;
        out.insert(out.end(), {kSet << 24 | uint32_t(w.size()) << 16 | uint32_t(o), field, uint32_t(i) << 16 | 1, Big(Convert(w, m))});
      }
    }
    return out;
  }
  std::string TextOf(Key k) const {
    if (const ValuePtr* v = R.Get(k, kName); v && !(*v)->empty()) {
      const Elem& e = (**v)[0];
      if (e.text) return e.raw;
      if (!e.ptr.empty()) return e.ptr[0].bytes.substr(0, e.ptr[0].bytes.find('\0'));
    }
    return NameOf(names, Record(k));
  }
  // A record the 360 doesn't have.
  void New(Table& t, Key k, const Table& body) {
    const Rec& r = *R.Get(k);
    t.insert(t.end(), {kVault << 24, NameHash(R.vaults[r.vault]), kNew << 24, Cls(k), r.parent, Record(k), r.id});
    Text(t, TextOf(k) + '\0');
    t.insert(t.end(), {kNode << 24, Cls(k), Record(k)});
    t.insert(t.end(), body.begin(), body.end());
    t.insert(t.end(), {kVault << 24, 0});
  }
  bool HasVault(Key k) const {
    const Rec& r = *R.Get(k);
    return r.vault >= 0 && xvaults.count(NameHash(R.vaults[r.vault]));
  }
  std::unordered_map<Key, int> depth;
  int Depth(Key k) {
    if (auto i = depth.find(k); i != depth.end()) return i->second;
    depth[k] = 0;
    const Rec* r = R.Get(k);
    const Key p = MakeKey(Cls(k), r ? r->parent : 0);
    return depth[k] = R.Get(p) ? 1 + Depth(p) : 0;
  }
  std::vector<Key> ParentsFirst() {
    std::vector<Key> v = R.Keys();
    std::stable_sort(v.begin(), v.end(), [&](Key a, Key b) { return Depth(a) < Depth(b); });
    return v;
  }
};

}  // namespace

constexpr uint32_t kListClass = 0x776F8686, kOrdinary = 0xCDCA884C, kListCars = 0xA28B3B3D;

Made MakeTables(const Db& p, const Db& r, const Db& x, const Names& names, const MakeRules& rules) {
  Maker m(p, r, x, names);
  Made out;
  auto& T = out.tables;
  if (rules.cars) m.sounds = {NameHash("caraudio"), kSoundClass};
  std::unordered_map<uint32_t, const char*> part;
  for (auto [list, name] : {std::pair(&rules.handling, "handling"), {&rules.camera, "camera"}, {&rules.lighting, "lighting"}, {&rules.police, "police"}})
    for (const std::string& w : Words(*list)) part.emplace(NameHash(w), name);
  auto group = [&](Key k, uint32_t f) -> std::string {
    if (rules.group) return rules.group(Cls(k), Record(k), f);
    if (m.sounds.count(Cls(k))) return "sounds";
    auto i = part.find(Cls(k));
    return i == part.end() ? "rivals" : i->second;
  };
  const std::vector<Key> all = m.ParentsFirst();
  // What depends on the cars that aren't on the disc.
  auto& bad = m.bad;
  if (rules.cars) {
    const uint32_t shop = NameHash("frontend"), model = NameHash("MODEL");
    auto listed = [&](const std::string& s) { return std::find(rules.newCars.begin(), rules.newCars.end(), s) != rules.newCars.end(); };
    for (Key k : all) {
      const uint32_t c = Cls(k);
      const std::string nm = NameOf(names, Record(k));
      if (c == shop && ((m.IsNew(k) && (rules.frontendNew || listed(Upper(nm)))) || (rules.frontendNew && nm == "s7"))) bad.insert(k);
      if (!m.IsNew(k)) continue;
      if (c == m.car || c == kPartClass) bad.insert(k);
      if (c != m.pv) continue;
      std::string u = Upper(nm);
      for (size_t i; (i = u.find("_AI")) != std::string::npos;) u.erase(i, 3);
      bool is = listed(u);
      for (const auto& s : rules.newNames) is |= !nm.compare(0, s.size(), s);
      if (const ValuePtr* v = r.Get(k, model))
        for (const Elem& e : **v)
          for (const Pointed& q : e.ptr)
            if (q.data)
              for (const auto& s : rules.newCars) is |= Upper(q.bytes.substr(0, q.bytes.find('\0'))).find(s) != std::string::npos;
      if (is) bad.insert(k);
    }
    for (bool more = true; more;) {
      std::vector<Key> add;
      for (Key k : all) {
        if (!m.IsNew(k) || bad.count(k) || m.sounds.count(Cls(k))) continue;
        bool is = bad.count(MakeKey(Cls(k), r.Get(k)->parent));
        if (!is) m.RefsOf(k, [&](Key q) { is |= bad.count(q) != 0; });
        if (is) add.push_back(k);
      }
      bad.insert(add.begin(), add.end());
      more = !add.empty();
    }
  }
  // New records that another part's records point to: they go in whichever parts are on.
  std::unordered_set<Key> shared;
  if (rules.cars) {
    auto in = [&](Key k) { return r.Get(k) && !bad.count(k) && !m.sounds.count(Cls(k)); };
    std::vector<Key> todo;
    auto put = [&](Key k) { if (in(k) && m.IsNew(k) && shared.insert(k).second) todo.push_back(k); };
    for (Key k : all) {
      const bool b = bad.count(k);
      if (!b && !in(k)) continue;
      auto one = [&](Key q) { if (b || group(q, 0) != group(k, 0)) put(q); };
      m.RefsOf(k, one), one(MakeKey(Cls(k), r.Get(k)->parent));
    }
    while (!todo.empty()) {
      const Key k = todo.back();
      todo.pop_back();
      put(MakeKey(Cls(k), r.Get(k)->parent)), m.RefsOf(k, put);
    }
  }
  const Key helicopter = MakeKey(NameHash("damagespecs"), NameHash("choppers"));
  auto add = [](Table& t, const Table& b) { t.insert(t.end(), b.begin(), b.end()); };
  for (Key k : all) {
    const Rec& rec = *r.Get(k);
    const bool isBad = bad.count(k), sound = m.sounds.count(Cls(k)), isNew = m.IsNew(k), full = isBad || sound;
    auto name = [&](uint32_t f) -> std::string {
      if (shared.count(k)) return "shared";
      return isBad ? "cars" : sound && isNew ? "audio" : group(k, f);
    };
    m.withBad = full;
    if (isNew) {
      if (!m.HasVault(k)) {
        m.why["vault not on the 360"]++;
        continue;
      }
      Table body;
      for (const auto& [f, v] : rec.val) {
        const Field *d = r.Find(Cls(k), f), *dx = x.Find(Cls(k), f);
        if (!d || !dx) {
          m.why["field not on the 360"]++;
          continue;
        }
        auto b = m.Make(k, f, true);
        if (!b) continue;
        if (!(d->flags & 2)) body.insert(body.end(), {kAdd << 24, f, uint32_t(v->size())});
        add(body, *b), out.count[name(0) + " values"]++;
      }
      m.New(T[name(0)], k, body), out.count[name(0) + " new"]++;
    } else if (const Rec* xr = x.Get(k)) {
      const Rec* pr = p.Get(k);
      std::map<std::string, Table> ts;
      if (pr && rec.parent != pr->parent) {
        const Key q = MakeKey(Cls(k), rec.parent);
        // The helicopter under the police cars: it then gets their damage, for which the 360 loads a .damage file; it has none (nor
        // has the PC's) and the 360's game writes over memory as it loads the first mission of a career, or any with a helicopter.
        if (k == helicopter) m.why["helicopter's damage"]++;
        else if (!rec.parent || m.Exists(q)) add(ts[name(0)], {kParent << 24, rec.parent}), out.count[name(0) + " parent"]++;
        else m.why["parent left out"]++;
      }
      for (const auto& [f, v] : rec.val) {
        const ValuePtr* o = pr ? pr->Get(f) : nullptr;
        if (o && (*o == v || **o == *v)) continue;
        const Field *d = r.Find(Cls(k), f), *dx = x.Find(Cls(k), f);
        if (!d || !dx) {
          m.why["field not on the 360"]++;
          continue;
        }
        const bool have = xr->Get(f);
        auto b = m.Make(k, f, !have);
        if ((!b || b->empty()) && !full && have) {
          bool lists = false;
          m.Refs(k, f, *v, [&](Key q) { lists |= bad.count(q) != 0; });
          if (lists) {
            m.withBad = true, b = m.Make(k, f, false), m.withBad = full;
            if (b && !b->empty()) add(T["cars"], {kNode << 24, Cls(k), Record(k)}), add(T["cars"], *b), out.count["cars lists"]++;
            continue;
          }
        }
        if (!b || b->empty()) continue;
        Table& t = ts[name(f)];
        if (!have) {
          if (d->flags & 2) {
            m.why["layout not there"]++;
            continue;
          }
          add(t, {kAdd << 24, f, uint32_t(v->size())});
        }
        add(t, *b), out.count[name(f) + " values"]++;
      }
      for (auto& [g, t] : ts)
        if (!t.empty()) add(T[g], {kNode << 24, Cls(k), Record(k)}), add(T[g], t);
    }
  }
  // Fields a mod took away.
  for (Key k : p.Keys()) {
    const Rec *rr = r.Get(k), *xr = x.Get(k);
    if (!rr || !xr) continue;
    std::map<std::string, Table> ts;
    for (const auto& v : p.Get(k)->val) {
      if (rr->Get(v.first) || !xr->Get(v.first)) continue;
      const Field* d = p.Find(Cls(k), v.first);
      if (d && !(d->flags & 2)) add(ts[group(k, v.first)], {kDelField << 24, v.first});
    }
    for (auto& [g, t] : ts) add(T[g], {kNode << 24, Cls(k), Record(k)}), add(T[g], t), out.count[g + " removed fields"] += int(t.size() / 2);
  }
  // Records a mod took away. (In the lists of others they may still be named, so only where that is known to be right.)
  if (rules.deletes)
    for (Key k : p.Keys())
      if (!r.Get(k) && x.Get(k)) add(T[group(k, 0)], {kDelete << 24, Cls(k), Record(k)}), out.count[group(k, 0) + " removed"]++;
  // The list of ordinary cars (a career's shop has those).
  {
    const Key list = MakeKey(kListClass, kOrdinary);
    const uint32_t shop = NameHash("frontend");
    std::unordered_set<uint32_t> have;
    if (const ValuePtr* v = x.Get(list, kListCars))
      for (const Elem& e : **v) if (e.raw.size() >= 8) have.insert(Le(e.raw, 4));
    if (const ValuePtr* v = r.Get(list, kListCars))
      for (const Elem& e : **v) {
        const uint32_t car = e.raw.size() >= 8 ? Le(e.raw, 4) : 0;
        if (!car || !have.insert(car).second) continue;
        const ValuePtr* s = r.Get(MakeKey(m.pv, car), shop);
        if (s && !(*s)->empty() && (**s)[0].raw.size() >= 8) out.shop.push_back({Le((**s)[0].raw, 4), car});
      }
  }
  out.bad = std::move(bad), out.why = m.why;
  return out;
}

Table MakeChoice(const Db& p, const Db& r, const Db& x, const Db& base, const Db& s, const Names& names, const std::unordered_set<Key>& bad,
                 std::map<std::string, int>* why) {
  Maker m(p, s, x, names);
  m.bad = bad, m.choice = true;
  auto same = [](const ValuePtr* a, const ValuePtr* b) { return a == b || (a && b && (*a == *b || **a == **b)); };
  auto skip = [&](Key k) { return bad.count(k) || Ends(NameOf(names, Record(k)), "_backup"); };
  std::vector<std::pair<std::pair<int, Key>, std::vector<uint32_t>>> todo;
  Table T;
  std::vector<Key> gone;
  for (const Db* d : {&s, &r})
    for (const auto& [k, rec] : d->recs) {
      if (skip(k) || (d == &r && s.Get(k))) continue;
      const Rec *sr = s.Get(k), *rr = r.Get(k), *br = base.Get(k);
      if (!sr) {
        if (!br) continue;  // (what is chosen now has taken it away, too)
        if (x.Get(k) || !p.Get(k)) gone.push_back(k);
        continue;
      }
      std::vector<uint32_t> f;
      auto look = [&](uint32_t fl) {
        if (fl == kName || std::find(f.begin(), f.end(), fl) != f.end()) return;
        const ValuePtr *a = sr->Get(fl), *b = rr ? rr->Get(fl) : nullptr, *c = br ? br->Get(fl) : nullptr;
        if (!same(a, b) && !same(a, c)) f.push_back(fl);
      };
      for (const auto& v : sr->val) look(v.first);
      if (rr) for (const auto& v : rr->val) look(v.first);
      if (!f.empty() || (!rr && !br)) std::sort(f.begin(), f.end()), todo.push_back({{m.Depth(k), k}, f});
    }
  std::sort(todo.begin(), todo.end()), std::sort(gone.begin(), gone.end());
  for (Key k : gone) T.insert(T.end(), {kDelete << 24, Cls(k), Record(k)});
  for (auto& [dk, fields] : todo) {
    const Key k = dk.second;
    const bool isNew = !r.Get(k);
    if (!isNew && !x.Get(k) && p.Get(k)) continue;
    if (isNew) {
      fields.clear();
      for (const auto& v : s.Get(k)->val) if (v.first != kName) fields.push_back(v.first);
      std::sort(fields.begin(), fields.end());
    }
    Table t;
    for (uint32_t f : fields) {
      const Field* d = x.Find(Cls(k), f);
      if (!d) {
        m.why["field not on the 360"]++;
        continue;
      }
      const ValuePtr* v = s.Get(k, f);
      if (!v) {
        if (!(d->flags & 2)) t.insert(t.end(), {kDelField << 24, f});
        continue;
      }
      auto b = m.Make(k, f, true);
      if (!b) continue;
      if (!(d->flags & 2) && (isNew || !r.Get(k, f) || !x.Get(k, f))) t.insert(t.end(), {kAdd << 24, f, uint32_t((*v)->size())});
      t.insert(t.end(), b->begin(), b->end());
    }
    if (isNew) {
      if (m.HasVault(k)) m.New(T, k, t);
      else m.why["vault not on the 360"]++;
    } else if (!t.empty()) {
      T.insert(T.end(), {kNode << 24, Cls(k), Record(k)}), T.insert(T.end(), t.begin(), t.end());
    }
  }
  if (why) *why = m.why;
  return T;
}

Table MakeFov(const Db& s, bool nearView) {  // (two numbers of a value the camera's scripts write too: only those)
  const uint32_t camera = NameHash("camera"), fov = NameHash("Fov");
  Table t;
  for (const char* n : {nearView ? "close" : "far", nearView ? "long_a_close" : "long_a_far"}) {
    const ValuePtr* v = s.Get(MakeKey(camera, NameHash(n)), fov);
    if (!v || (*v)->empty()) continue;
    t.insert(t.end(), {kNode << 24, camera, NameHash(n)});
    for (int o : {8, 20}) t.insert(t.end(), {kSet << 24 | 4 << 16 | uint32_t(o), fov, 1, Le((**v)[0].raw, o)});
  }
  return t;
}

}  // namespace modbuild
