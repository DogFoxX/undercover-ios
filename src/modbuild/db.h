#pragma once
// The game's attribute databases in memory, little-endian as the PC's are, and the mods' scripts (VltEd's language) run on them.
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace modbuild {

uint32_t NameHash(std::string_view s);  // records, classes, fields (Jenkins' lookup2)
uint32_t FileHash(std::string_view s);  // textures and files

struct Pointed {
  uint16_t at;      // where in the element
  bool data;        // (false: something else than plain data; `bytes` then only tells one from another)
  std::string bytes;
  bool operator==(const Pointed&) const = default;
};
struct Elem {
  std::string raw;  // of a text: the text
  std::vector<Pointed> ptr;
  bool text = false;
  bool operator==(const Elem&) const = default;
  const std::string* At(int o) const {
    for (const Pointed& p : ptr) if (p.at == o && p.data) return &p.bytes;
    return nullptr;
  }
  bool HasPtr(int o) const {
    for (const Pointed& p : ptr) if (p.at == o) return true;
    return false;
  }
  void Put(int o, std::string b);
};
using Value = std::vector<Elem>;
using ValuePtr = std::shared_ptr<const Value>;

struct Field {
  uint32_t field, type;
  uint16_t off, size, max, flags;  // flags: 1 an array, 2 one of the fixed fields
};
using Key = uint64_t;  // class << 32 | record
inline Key MakeKey(uint32_t c, uint32_t k) { return Key(c) << 32 | k; }

struct Rec {
  int vault = -1;
  uint32_t parent = 0, id = 0, order = 0;
  std::vector<std::pair<uint32_t, ValuePtr>> val;
  const ValuePtr* Get(uint32_t f) const {
    for (const auto& v : val) if (v.first == f) return &v.second;
    return nullptr;
  }
};

class Db {
 public:
  std::map<uint32_t, std::vector<Field>> classes;  // (fields in the file's order)
  std::vector<std::string> vaults;
  std::unordered_map<Key, Rec> recs;
  uint32_t orders = 0;

  // One database file. `big`: the 360's, whose values are made little-endian.
  bool Add(const std::string& file, bool big);
  const Field* Find(uint32_t cls, uint32_t field) const;
  const Rec* Get(Key k) const { auto i = recs.find(k); return i == recs.end() ? nullptr : &i->second; }
  const ValuePtr* Get(Key k, uint32_t f) const { const Rec* r = Get(k); return r ? r->Get(f) : nullptr; }
  std::vector<Key> Keys() const;  // in the order they came
};

// How a word of a value differs between the two: kept, reversed, its halves reversed, or half of it only. kUnknown: not known.
enum class Order : uint8_t { kRaw, kSwap, kHalves, kLow, kHigh, kUnknown };
Order OrderOf(uint32_t type, int off, int size);
std::string Convert(std::string_view w, Order o);
bool IsCurve(uint32_t type, int off);  // a pointer to numbers whose count is in the next word

// Bytes of what a pointer at `off` points to when that is numbers of four bytes each; -1: it isn't (a text, or bytes as they are).
int64_t NumbersAt(uint32_t type, int off, const std::string& raw);

inline uint32_t Le(const std::string& s, size_t o) { uint32_t v; memcpy(&v, s.data() + o, 4); return v; }

// ---- scripts ----

using Line = std::vector<std::string>;
struct Scripts {
  std::unordered_map<std::string, std::string> files;  // by path: lower case, '/'
  // Which of ui_option's parts are in ("option": a checkbox, "option value": a choice).
  std::function<bool(const std::string&)> on = [](const std::string&) { return true; };
  bool cutHash = false;  // '#' ends a line anywhere (else only at the start of a word)
  std::vector<std::string> missing;

  static std::string Path(std::string p);
  // The lines that count of a script, those of the scripts it names in their places.
  bool Read(const std::string& path, const std::function<void(const Line&)>& line);
  // Of an installer: the scripts of each option, by "option value".
  std::map<std::string, std::vector<std::string>> Options(const std::string& path) const;
};

using Names = std::unordered_map<uint32_t, std::string>;

class State {
 public:
  State(const Db& d, Names& names) : db(d), names_(names) {}
  Db db;
  std::map<std::string, int> why;          // what wasn't done
  std::map<std::string, std::string> example;
  void Run(const Line& a);
  void Run(Scripts& s, const std::string& path) { s.Read(path, [&](const Line& a) { Run(a); }); }
  uint32_t H(const std::string& s);
  // New records without a vault go where most of their class are.
  void Settle(const Db& before);

 private:
  void No(const std::string& w, const Line& a);
  Rec* Find(Key k) { auto i = db.recs.find(k); return i == db.recs.end() ? nullptr : &i->second; }
  Names& names_;
};

// ---- the app's tables (src/runtime/mods.cpp) ----

using Table = std::vector<uint32_t>;
using Tables = std::map<std::string, Table>;

struct MakeRules {
  std::string handling, camera, lighting, police;  // class names, each part's; all else is "rivals"
  std::vector<std::string> newCars;                // models that aren't on the disc
  std::vector<std::string> newNames;               // starts of the records' names that are theirs, too
  bool frontendNew = false;                        // every new shop record is a new car's
  bool deletes = false;                            // records it took away go, too (they are named nowhere else)
  bool cars = true;                                // the new cars' records go into tables of their own (audio, sounds, cars)
  std::function<std::string(uint32_t cls, uint32_t rec, uint32_t field)> group;  // instead of the class lists
};
struct Made {
  Tables tables;
  std::unordered_set<Key> bad;  // the new cars' records
  std::map<std::string, int> why;
  std::map<std::string, int> count;
  std::vector<std::pair<uint32_t, uint32_t>> shop;  // cars it adds to the list of those for sale: (shop record, car)
};
// What has to change in `x` (the 360's) for the changes from `p` to `r`.
Made MakeTables(const Db& p, const Db& r, const Db& x, const Names& names, const MakeRules& rules);
// One choice on top of `r`: from `base` (r with the scripts of what is chosen now) to `s`.
Table MakeChoice(const Db& p, const Db& r, const Db& x, const Db& base, const Db& s, const Names& names, const std::unordered_set<Key>& bad,
                 std::map<std::string, int>* why);
// The fields of view alone, of the camera's near or far view.
Table MakeFov(const Db& s, bool nearView);

std::string NameOf(const Names& n, uint32_t h);

}  // namespace modbuild
