// Undercover Exposed: its cars (as its own installer puts them into the PC game), pictures and texts, made in one pass through
// its 7z, whose files can only be read one after another. What also depends on the game's own files (its list of cars, vinyls,
// global file), which its download packs replace, is kept as it came and made at the end, or again when the packs change.
#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <unordered_map>

#include "build.h"
#include "car_tables.h"
#include "cars.h"
#include "pictures.h"
#include "world.h"
#include "music.h"

namespace modbuild {
namespace {

#include "exposed_pictures.inc"

uint32_t U32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
std::string Lower(std::string s) {
  for (char& c : s) c = c == '\\' ? '/' : char(tolower(uint8_t(c)));
  return s;
}
bool Ends(const std::string& s, const char* tail) { return s.ends_with(tail); }

// ---- the queue between the one that unpacks and those that convert ----

class Queue {
 public:
  struct Job {
    int item;
    Bytes data;
  };
  void Put(Job&& j) {
    std::unique_lock<std::mutex> l(m_);
    room_.wait(l, [&] { return bytes_ < (64u << 20) || jobs_.empty(); });
    bytes_ += j.data.size(), jobs_.push_back(std::move(j)), some_.notify_one();
  }
  bool Take(Job* j) {
    std::unique_lock<std::mutex> l(m_);
    some_.wait(l, [&] { return !jobs_.empty() || end_; });
    if (jobs_.empty()) return false;
    *j = std::move(jobs_.front()), jobs_.pop_front(), bytes_ -= j->data.size(), room_.notify_one();
    return true;
  }
  void End() {
    std::lock_guard<std::mutex> l(m_);
    end_ = true, some_.notify_all();
  }

 private:
  std::mutex m_;
  std::condition_variable room_, some_;
  std::deque<Job> jobs_;
  size_t bytes_ = 0;
  bool end_ = false;
};

// ---- its installer's scripts ----

struct Install {
  std::vector<std::pair<std::string, std::string>> imports;  // what (DBModelParts...), file
  std::map<std::string, std::string> moves;                  // file -> where it goes in the game
  std::vector<std::array<std::string, 2>> texts;             // label, text
};
std::vector<std::string> Words(const std::string& l) {
  std::vector<std::string> r;
  for (size_t i = 0; i < l.size();) {
    if (isspace(uint8_t(l[i]))) { i++; continue; }
    const bool q = l[i] == '"';
    const size_t s = i + q;
    size_t e = s;
    while (e < l.size() && (q ? l[e] != '"' : !isspace(uint8_t(l[e])))) e++;
    r.push_back(l.substr(s, e - s)), i = e + q;
  }
  return r;
}
void Follow(const std::map<std::string, std::string>& scripts, const std::string& path, Install* o, int depth = 0) {
  auto it = scripts.find(Lower(path));
  if (it == scripts.end() || depth > 8) return;
  std::string t = it->second;
  for (size_t p; (p = t.find("[VERSN2]")) != std::string::npos;) t.replace(p, 8, "\n");
  for (size_t a = 0; a < t.size();) {
    size_t e = std::min(t.find('\n', a), t.size());
    const auto w = Words(t.substr(a, e - a));
    a = e + 1;
    if (w.empty() || !w[0].compare(0, 2, "//")) continue;
    if (w[0] == "append" && w.size() > 1) Follow(scripts, w[1], o, depth + 1);
    else if (w[0] == "import" && w.size() > 4) o->imports.push_back({w[3], Lower(w[4])});
    else if (w[0] == "move_file" && w.size() > 5) o->moves[Lower(w[4])] = w[5];
    else if (w[0] == "update_string" && w.size() > 6) o->texts.push_back({w[4], w[6]});
    else if (w[0] == "add_or_update_string" && w.size() > 6) o->texts.push_back({w[4] == "AUTO" ? w[5] : w[4], w[6]});
  }
}

// ---- texts ----

uint32_t Label(const std::string& s) { return s.size() == 10 && !s.compare(0, 2, "0x") ? uint32_t(strtoul(s.c_str(), nullptr, 16)) : FileHash(s); }
// The Binary tool's export of a language file: name, count, then a label and its text each.
void ReadTexts(const Bytes& b, const std::function<void(const std::string&, const std::string&)>& got) {
  for (const Bytes& e : Exports(b)) {
    size_t o = 0;
    auto next = [&] {
      const size_t a = o;
      while (o < e.size() && e[o]) o++;
      std::string s(e.begin() + a, e.begin() + o);
      return o++, s;
    };
    next();
    if (o + 4 > e.size()) return;
    const uint32_t n = U32(&e[o]);
    o += 4;
    for (uint32_t i = 0; i < n && o < e.size(); i++) {
      const std::string label = next(), text = next();
      got(label, text);
    }
  }
}
std::set<uint32_t> DiscTexts(const GameDisc& g) {
  std::set<uint32_t> r;
  for (const char* n : {"LANGUAGES\\ENGLISH_GLOBAL.BIN", "LANGUAGES\\ENGLISH_FRONTEND.BIN", "LANGUAGES\\ENGLISH_INGAME.BIN"}) {
    const Bytes b = g.Read(n);
    if (b.size() < 24) continue;
    const size_t count = U32(&b[8]), at = 8 + size_t(U32(&b[12]));
    if (at > b.size() || count > (b.size() - at) / 8) continue;
    for (size_t k = 0; k < count; k++) r.insert(U32(&b[at + k * 8]));
  }
  return r;
}
// What the mod named anew. The rest that differs is the PC's own wording (keys, monitors, its online play).
int Ours(const std::string& label) {
  if (!label.compare(0, 21, "CHALLENGE_SERIES_CAR_")) return 2;
  for (const char* p : {"CARNAME_", "HOOD_", "PART_HOOD", "EXHAUST_", "WHL_", "TIP__HEADER_"})
    if (!label.compare(0, strlen(p), p)) return 1;
  return 0;
}

// ---- pictures ----

constexpr const char* kPacks[] = {"uce.pak", "uce_map.pak", "uce_hud.pak", "uce_hud_legacy.pak", "uce_sky.pak", "uce_plate_yellow.pak", "uce_plate_red.pak", "uce_plate_purple.pak", "uce_plate_white.pak",
                                  "uce_world.pak", "uce_barrier_yellow.pak", "uce_barrier_cyan.pak", "uce_barrier_green.pak", "uce_barrier_purple.pak", "uce_barrier_red.pak", "uce_barrier_exient.pak"};
constexpr size_t kWorldPack = 9;  // from there on: whole texture packs
constexpr const char* kWorldPacks[] = {"worldmappatch", "neonbarriers", "neonbarriers-cyan", "neonbarriers-green", "neonbarriers-purple", "neonbarriers-red", "neonbarriers-exient"};
constexpr uint32_t kPlate = 0x4C95C6F8, kPlateN = 0xC9237185;
enum : uint8_t { kAll, kOnlyHud, kOnlyLegacy, kOnlyIcons, kOnlySky, kCar };
struct Source {
  const char* file;
  uint8_t pack;
  bool mips;
  uint32_t as;       // the game's name for it, 0: its own
  const char* like;  // the disc has none of this name: drawn as this one is
  uint8_t which;
};
constexpr Source kSources[] = {
    {"nfs_undercover_logo.dds", 0, false, 0, nullptr, kAll},
    {"grill_01.dds", 0, true, 0, nullptr, kAll}, {"grill_02.dds", 0, true, 0, nullptr, kAll}, {"grill_05.dds", 0, true, 0, nullptr, kAll},
    {"grill_06.dds", 0, true, 0, nullptr, kAll}, {"silver_slats.dds", 0, true, 0, nullptr, kAll}, {"headlights.dds", 0, true, 0, nullptr, kAll},
    {"cars/vinyls/bmw_m6_stk_08_boss_chase.dds", 0, true, 0, nullptr, kAll},
    {"text/carselect_manufacturer_chrysler.dds", 0, false, 0, nullptr, kAll},
    {"text/carselect_manufacturer_honda.dds", 0, false, 0, "CARSELECT_MANUFACTURER_CHRYSLER", kAll},
    {"text/carselect_manufacturer_subaru.dds", 0, false, 0, "CARSELECT_MANUFACTURER_CHRYSLER", kAll},
    {"text/carselect_manufacturer_seat.dds", 0, false, 0, "CARSELECT_MANUFACTURER_CHRYSLER", kAll},
    {"text/carselect_manufacturer_buick.dds", 0, false, 0, "CARSELECT_MANUFACTURER_CHRYSLER", kAll},
    {"text/carselect_manufacturer_hennessey.dds", 0, false, 0, "CARSELECT_MANUFACTURER_CHRYSLER", kAll},
    {"text/carselect_manufacturer_lancia.dds", 0, false, 0, "CARSELECT_MANUFACTURER_CHRYSLER", kAll},
    {"text/map_manufacturer_chrysler.dds", 0, false, 0, nullptr, kAll}, {"text/map_manufacturer_subaru.dds", 0, false, 0, nullptr, kAll},
    {"text/map_manufacturer_honda.dds", 0, false, 0, "MAP_MANUFACTURER_CHRYSLER", kAll},
    {"text/map_manufacturer_seat.dds", 0, false, 0, "MAP_MANUFACTURER_CHRYSLER", kAll},
    {"text/map_manufacturer_buick.dds", 0, false, 0, "MAP_MANUFACTURER_CHRYSLER", kAll},
    {"text/map_manufacturer_hennessey.dds", 0, false, 0, "MAP_MANUFACTURER_CHRYSLER", kAll},
    {"text/map_manufacturer_lancia.dds", 0, false, 0, "MAP_MANUFACTURER_CHRYSLER", kAll},
    {"text/ht_uce_pres_0.dds", 0, false, 0, "HT_CAREER_EVENTSELECT_0", kAll},  // (its hints: hints.cpp)
    {"text/ht_uce_pres_1.dds", 0, false, 0, "HT_CAREER_EVENTSELECT_1", kAll},
    {"text/ht_uce_pres_2.dds", 0, false, 0, "HT_CAREER_EVENTSELECT_2", kAll},
    {"cars/vinyls/manufacturer_buick-small.dds", 0, false, 0, "MANUFACTURER_BMW-SMALL", kAll},
    {"cars/vinyls/manufacturer_chrysler-small.dds", 0, false, 0, "MANUFACTURER_BMW-SMALL", kAll},
    {"cars/vinyls/manufacturer_hennessey-small.dds", 0, false, 0, "MANUFACTURER_BMW-SMALL", kAll},
    {"cars/vinyls/manufacturer_honda-small.dds", 0, false, 0, "MANUFACTURER_BMW-SMALL", kAll},
    {"cars/vinyls/manufacturer_lancia-small.dds", 0, false, 0, "MANUFACTURER_BMW-SMALL", kAll},
    {"cars/vinyls/manufacturer_seat-small.dds", 0, false, 0, "MANUFACTURER_BMW-SMALL", kAll},
    {"cars/vinyls/manufacturer_subaru-small.dds", 0, false, 0, "MANUFACTURER_BMW-SMALL", kAll},
    {"cars/vinyls/uce_logo-small.dds", 0, false, 0, "MANUFACTURER_BMW-SMALL", kAll},
    {"text/ucechallengeseriestextures.bin", 0, false, 0, nullptr, kAll},
    {"mini_map_mw2.bin", 1, false, 0, nullptr, kAll},
    {"worldmaptextures.bin", 1, false, 0, nullptr, kOnlyIcons},
    {"ucehudv2.bin", 2, false, 0, nullptr, kOnlyHud},
    {"hudtexturessinglerace.bin", 3, false, 0, nullptr, kOnlyLegacy},
    {"visttmt/ingametextures.bin", 4, false, 0, nullptr, kOnlySky},
    {"text/plates/licenseplate_1.dds", 5, true, kPlate, nullptr, kAll}, {"text/plates/licenseplate_2.dds", 6, true, kPlate, nullptr, kAll},
    {"text/plates/licenseplate_3.dds", 7, true, kPlate, nullptr, kAll}, {"text/plates/licenseplate_4.dds", 8, true, kPlate, nullptr, kAll},
    {"text/plates/licenseplate_n.dds", 5, true, kPlateN, nullptr, kAll}, {"text/plates/licenseplate_3_n.dds", 7, true, kPlateN, nullptr, kAll},
};
// Pictures of the changed cars that aren't in the cars' own files (badges, lights), and what all of them share.
const Source kCarSource{"", 0, true, 0, "", kCar};

bool Wanted(uint8_t which, const Picture& p) {
  auto in = [&](const uint32_t* a, size_t n) { return std::binary_search(a, a + n, p.key); };
  switch (which) {
    case kOnlyHud: return in(kHudNew, std::size(kHudNew));
    case kOnlyLegacy: return in(kHudLegacy, std::size(kHudLegacy));
    case kOnlyIcons: return in(kMapIcons, std::size(kMapIcons));
    case kOnlySky: return !p.name.compare(0, 9, "SKY_STYLE");
    default: return true;
  }
}

constexpr uint64_t kBeforeSongs = 240000000;  // of its music: the PC's own pieces, which end at 250 MB
constexpr const char* kFull = "can't write the mod's files (is the storage full?)";

// ---- what is kept for its options ----

// The scripts and the texts in one file: count, then name and bytes of each.
bool WriteKept(const std::string& path, const std::map<std::string, std::string>& m) {
  FILE* f = fopen(path.c_str(), "wb");
  auto u32 = [&](size_t v) { const uint32_t x = uint32_t(v); return fwrite(&x, 4, 1, f) == 1; };
  bool ok = f && u32(m.size());
  for (auto& [k, v] : m) ok = ok && u32(k.size()) && u32(v.size()) && fwrite(k.data(), 1, k.size(), f) == k.size() && fwrite(v.data(), 1, v.size(), f) == v.size();
  return !(f && fclose(f)) && ok;
}
bool ReadKept(const std::string& path, std::map<std::string, std::string>* m) {
  MappedFile f;
  if (!f.Open(path) || f.size() < 4) return false;
  size_t o = 4;
  for (uint32_t n = U32(f.data()); n; n--) {
    if (o + 8 > f.size()) return false;
    const size_t k = U32(f.data() + o), v = U32(f.data() + o + 4);
    o += 8;
    if (k > f.size() - o || v > f.size() - o - k) return false;
    const char* p = reinterpret_cast<const char*>(f.data() + o);
    (*m)[std::string(p, k)] = std::string(p + k, v), o += k + v;
  }
  return true;
}

}  // namespace

bool Exposed(Archive& a, const GameDisc& g, const std::string& folder, const Progress& progress, Log& log, std::string* err) {
  // Names are kept from "DATA/" on, in lower case.
  std::vector<std::string> name(a.items().size());
  std::string root;
  for (auto& i : a.items())
    if (const std::string n = Lower(i.name); Ends(n, "data/visttmt/ingametextures.bin")) root = n.substr(0, n.size() - 31);
  std::unordered_map<std::string, const Source*> pictures;
  for (const Source& s : kSources) pictures[s.file] = &s;
  std::vector<int> want;
  for (size_t i = 0; i < a.items().size(); i++) {
    const std::string n = Lower(a.items()[i].name);
    if (Ends(n, ".nfsms")) { name[i] = n, want.push_back(int(i)); continue; }
    if (!n.compare(0, root.size() + 16, root + "world map patch/") && Ends(n, ".bin")) { name[i] = n.substr(root.size()), want.push_back(int(i)); continue; }
    if (n.compare(0, root.size() + 5, root + "data/")) continue;
    const std::string s = n.substr(root.size() + 5);
    if (s == "sound/pfdata/nfs09rc.mus") a.Skip(int(i), kBeforeSongs);
    const bool car = !s.compare(0, 5, "cars/") && s.compare(0, 14, "cars/vinylsres");
    if (Ends(s, ".end") || pictures.count(s) || (car && (Ends(s, ".bin") || Ends(s, ".damage") || Ends(s, ".tmx") || Ends(s, "/dbmp") || Ends(s, "/cols") || Ends(s, "/cartype"))) || s == "uceglobal.bin" || !s.compare(0, 20, "sound/pfdata/nfs09rc") || s == "movies/storey_00_english_ntsc.vp6" || s == "visttmt/lut.dds" ||
        s == "visttmt/night v4.dds" || s == "text/global.bin" || s == "text/ingame.bin" || s == "text/frontend.bin")
      name[i] = s, want.push_back(int(i));
  }

  const double kUnpacking = double(a.Work(want));
  const double kWorld = kUnpacking * 0.1;  // (the map's sections)
  Work w(progress, kUnpacking * 1.05 + kWorld);
  std::map<std::string, std::string> scripts, installer;
  std::map<std::string, Bytes> small;  // imports, texts, colour tables: used at the end
  std::vector<PackEntry> packs[std::size(kPacks)];
  FilePack cars;
  std::mutex m;
  size_t left = 0;
  uint64_t musicFrom = 0;  // (what the archive left out of the music)
  if (!cars.Open(folder + "/uce_cars.pak", 400)) return *err = kFull, false;

  auto addPicture = [&](const Source& s, const Picture& p) {
    const bool normal = Ends(p.name, "_N");
    PackEntry e = normal ? NormalEntry(p) : MakeEntry(p, s.mips);
    if (s.as) e.key = s.as;
    if (s.which == kOnlySky) e.like = FileHash("SKY_STYLE_02_" + p.name.substr(p.name.size() - 6));
    if (s.which == kCar) e.like = normal ? kPlateN : kPlate, e.gameW = p.w, e.gameH = p.h;
    else if (s.like) e.like = FileHash(s.like), e.gameW = p.w, e.gameH = p.h;
    std::lock_guard<std::mutex> l(m);
    packs[s.pack].push_back(std::move(e));
  };
  auto convert = [&](Queue::Job& j) {
    const std::string& n = name[j.item];
    if (Ends(n, ".nfsms")) {
      std::lock_guard<std::mutex> l(m);
      scripts[a.items()[j.item].name] = std::string(j.data.begin(), j.data.end());
    } else if (Ends(n, ".end")) {
      std::lock_guard<std::mutex> l(m);
      installer[n] = std::string(j.data.begin(), j.data.end());
    } else if (auto s = pictures.find(n); s != pictures.end()) {
      std::vector<Picture> v;
      ReadPictures(n, j.data.data(), j.data.size(), {}, &v);
      Bytes().swap(j.data);
      for (Picture& p : v)
        if (Wanted(s->second->which, p)) addPicture(*s->second, p);
    } else if (!n.compare(0, 20, "world map patch/tpk/")) {
      for (size_t k = 0; k < std::size(kWorldPacks); k++)
        if (n.compare(20, std::string::npos, std::string(kWorldPacks[k]) + ".bin") == 0) {
          std::vector<PackEntry> v;
          WorldPictures(n, j.data, &v);
          std::lock_guard<std::mutex> l(m);
          packs[kWorldPack + k] = std::move(v);
          small[n] = std::move(j.data);
        }
    } else if (Ends(n, "geometry.bin") || Ends(n, "textures.bin") || Ends(n, ".damage") || Ends(n, ".tmx")) {
      Bytes out;
      std::string why;
      const bool ok = GameFile(n, std::move(j.data), &out, &why);
      std::lock_guard<std::mutex> l(m);
      if (!ok) log("%s left out: %s", n.c_str(), why.c_str()), left++;
      else if (!cars.Add("#" + std::to_string(j.item), out.data(), out.size())) w.Fail(kFull);
    } else {
      std::lock_guard<std::mutex> l(m);
      if (n == "sound/pfdata/nfs09rc.mus") musicFrom = a.items()[j.item].size - j.data.size();
      small[n] = std::move(j.data);
    }
  };
  {
    Queue q;
    std::vector<std::thread> t;
    for (unsigned i = 0; i < std::clamp(std::thread::hardware_concurrency(), 3u, 6u) - 1; i++)
      t.emplace_back([&] { for (Queue::Job j; q.Take(&j);) if (!w.stopped()) convert(j); });
    uint64_t was = 0;
    std::string why;
    const bool ok = a.ReadMany(want, [&](int i, Bytes&& b) { return q.Put({i, std::move(b)}), !w.stopped(); },
                               [&](uint64_t d) { return w.Did(double(d - was)), was = d, !w.stopped(); }, &why);
    q.End();
    for (auto& x : t) x.join();
    if (!ok) w.Fail(why);
  }
  if (w.stopped()) return *err = w.why(), false;

  // The cars, where its installer puts them.
  Install in;
  for (const char* s : {"cars/traffic/end.end", "cars/hotfixes/end.end", "cars/cars.end", "cars/vinyls/vinyls_uce1.1.end", "cars/vinyls/vinyls_uce1.2.end", "cars/vinyls/vinyls_uce1.3+.end"})
    Follow(installer, s, &in);
  std::map<std::string, std::string> parts;  // for ExposedGame, in this order
  size_t unread = 0;
  for (auto& [what, file] : in.imports) {
    const auto f = small.find(file);
    if (f == small.end()) { unread++, log("%s (%s) isn't there", file.c_str(), what.c_str()); continue; }
    if (what == "TPKBlocks") {
      std::vector<Picture> v;
      ReadPictures(file, f->second.data(), f->second.size(), {}, &v);
      Parallel(v.size(), [&](size_t i) { addPicture(kCarSource, v[i]); });
    } else if (what == "DBModelParts" || what == "CarTypeInfos" || what == "Collisions" || what == "VectorVinyls") {
      char k[8];
      snprintf(k, sizeof k, "%05zu", parts.size());
      parts[k + (" " + what + " " + file)] = std::string(f->second.begin(), f->second.end());
    }
  }
  if (auto f = small.find("uceglobal.bin"); f != small.end()) {
    std::vector<Picture> v;
    ReadPictures(f->first, f->second.data(), f->second.size(), {}, &v);
    Parallel(v.size(), [&](size_t i) { addPicture(kCarSource, v[i]); });
  }
  std::map<std::string, std::string> to;
  for (int i : want)
    if (auto mv = in.moves.find(name[i]); mv != in.moves.end()) {
      std::string n = Lower(mv->second);
      std::replace(n.begin(), n.end(), '/', '\\'), to["#" + std::to_string(i)] = n;
    }
  cars.Rename(to);
  if (!cars.Close(err)) return false;
  log("cars: %zu files, %zu left out, %zu tables not there", to.size(), left, unread);

  // Its songs and its first video.
  FilePack music, intro;
  Bytes &songs = small["sound/pfdata/nfs09rc.mpf"], &mus = small["sound/pfdata/nfs09rc.mus"], &movie = small["movies/storey_00_english_ntsc.vp6"];
  if (!music.Open(folder + "/uce_music.pak", 4) || !intro.Open(folder + "/uce_intro.pak", 4)) return *err = kFull, false;
  if (std::string why; !MoreSongs(songs, mus, musicFrom, g, &music, log, &why)) log("its songs left out: %s", why.c_str());
  Bytes().swap(mus);
  if (movie.size() > 32 && !memcmp(movie.data(), "MVhd", 4)) {
    if (!movie[8]) memcpy(&movie[8], "vp60", 4);  // (as the disc's have it)
    if (!intro.Add("movies\\storey_00_english_ntsc.vp6", movie.data(), movie.size())) return *err = kFull, false;
  } else log("its first video left out");
  Bytes().swap(movie);
  if (!music.Close(err) || !intro.Close(err)) return false;

  // Its world.
  Solids solids;
  for (auto& [n, b] : small)
    if (!n.compare(0, 16, "world map patch/") && n.compare(16, 4, "tpk/")) ReadSolids(b, &solids);
  FilePack map;
  if (!map.Open(folder + "/uce_world_map.pak", 4) || !WriteWorld(solids, g, &map, w, kWorld, log) || !map.Close(err)) return *err = w.why().empty() ? kFull : w.why(), false;
  Bytes global;
  const Bytes packed = g.Read("GLOBAL\\GLOBALB.LZC", false);
  if (!UnpackAny(packed.data(), packed.size(), &global)) return *err = "the game's cars aren't as expected", false;
  for (const char* n : {"worldmappatch", "neonbarriers", "neonbarriers-exient"}) {  // (the other colours have the same names)
    const Bytes s = StandIns(n[0] == 'w' ? "WorldMapPatch" : "NeonBarriers", small[std::string("world map patch/tpk/") + n + ".bin"], global);
    if (s.empty()) return *err = "the World Map Patch's pictures can't be read", false;
    parts[std::string("world ") + n] = std::string(s.begin(), s.end());
  }
  if (!WriteKept(folder + "/uce_game.kept", parts)) return *err = kFull, false;

  // Pictures. (Three of the four plates have the same relief.)
  for (int k : {6, 8})
    for (const PackEntry& e : std::vector<PackEntry>(packs[5]))
      if (e.key == kPlateN) packs[k].push_back(e);
  for (size_t p = 0; p < std::size(kPacks); p++) {
    std::sort(packs[p].begin(), packs[p].end(), [](const PackEntry& x, const PackEntry& y) { return x.key < y.key; });
    packs[p].erase(std::unique(packs[p].begin(), packs[p].end(), [](const PackEntry& x, const PackEntry& y) { return x.key == y.key; }), packs[p].end());
    log("%s: %zu pictures", kPacks[p], packs[p].size());
    if (!WritePack(folder + "/" + kPacks[p], std::move(packs[p]), err)) return false;
  }
  // Its colour tables as the 360 keeps them: 32 squares of 32x32, rows of 64, the bytes the other way round. Day, then night.
  Bytes lut(2 * 262144);
  int k = 0;
  for (const char* n : {"visttmt/lut.dds", "visttmt/night v4.dds"}) {
    const auto f = small.find(n);
    if (f == small.end() || f->second.size() != 128 + 131072) return *err = "the mod's colour tables aren't as expected", false;
    for (int y = 0; y < 1024; y++)
      for (int x = 0; x < 128; x++) lut[size_t(k) * 262144 + y * 256 + x] = f->second[128 + y * 128 + (x ^ 3)];
    k++;
  }
  FILE* o = fopen((folder + "/uce.lut").c_str(), "wb");
  const bool ok = o && fwrite(lut.data(), 1, lut.size(), o) == lut.size();
  if ((o && fclose(o)) || !ok) return *err = kFull, false;

  // Texts, as mods.dat has them; and the scripts, for its options.
  std::string texts;  // key, 1 if it counts also where the game has one (2: with the mod's challenges only), the text and a 0
  size_t count = 0;
  auto text = [&](const std::string& label, std::string s, int ours = 1) {
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    const uint32_t key = Label(label);
    if (!s.empty()) texts.append(reinterpret_cast<const char*>(&key), 4), texts += char(ours), texts += s, texts += '\0', count++;
  };
  for (const char* n : {"text/global.bin", "text/ingame.bin", "text/frontend.bin"})
    if (auto f = small.find(n); f != small.end())
      ReadTexts(f->second, [&](const std::string& label, const std::string& s) { text(label, s, Ours(label)); });
  for (auto& x : in.texts) text(x[0], x[1]);
  log("texts: %zu", count);
  scripts["texts"] = texts;
  if (!WriteKept(folder + "/uce.kept", scripts)) return *err = kFull, false;
  return true;
}

bool ExposedGame(const std::string& folder, const std::string& iso, const std::string& dlc, const std::string& out, Log& log, std::string* err) {
  std::map<std::string, std::string> parts;
  if (!ReadKept(folder + "/uce_game.kept", &parts)) return *err = "Undercover Exposed has to be set up again", false;
  const auto g = GameDisc::Open(iso, err, dlc);
  CarTables tables;
  if (!g || !tables.Load(*g, err)) return false;
  // Vinyls: the same file as the PC's, one after the other. The mod's in place of the game's of that name, or behind them.
  std::vector<std::pair<uint32_t, Bytes>> vinyls;
  std::unordered_map<uint32_t, size_t> known;
  auto read = [&](const uint8_t* b, size_t n) {
    for (size_t o = 0; o + 8 <= n;) {
      const size_t s = U32(b + o + 4);
      if (s > n - o - 8) break;
      if (U32(b + o) == 0x8003CE00 && s >= 40) {
        const uint32_t h = U32(b + o + 32);
        const auto [k, fresh] = known.emplace(h, vinyls.size());
        if (fresh) vinyls.push_back({h, {}});
        vinyls[k->second].second.assign(b + o, b + o + 8 + s);
      }
      o += 8 + s;
    }
  };
  const Bytes own = g->Read("CARS\\VINYLS\\VINYLS.BIN");
  read(own.data(), own.size());
  const size_t were = vinyls.size();
  std::vector<Bytes> world;
  for (auto& [k, v] : parts) {
    const Bytes b(v.begin(), v.end());
    if (!k.compare(0, 6, "world ")) { world.push_back(b); continue; }
    const std::string what = k.substr(6, k.find(' ', 6) - 6);
    if (what == "VectorVinyls") { read(b.data(), b.size()); continue; }
    for (const Bytes& e : Exports(b))
      if (!(what[0] == 'D' ? tables.ImportParts(e) : what == "Collisions" ? tables.ImportShape(e) : tables.ImportType(e))) log("%s not read (%zu bytes)", k.c_str(), e.size());
  }
  const Bytes t = tables.Write();
  if (t.empty() || !were || world.size() != 3) return *err = "the mod's cars can't be read", false;
  Bytes all, index;
  std::map<uint32_t, std::array<uint32_t, 2>> places;
  for (auto& [h, b] : vinyls) {  // each from a multiple of 2048 on, the rest an empty chunk
    const size_t at = all.size();
    all.insert(all.end(), b.begin(), b.end());
    size_t pad = (2048 - all.size() % 2048) % 2048;
    if (pad && pad < 8) pad += 2048;
    if (pad) {
      const uint32_t c[2] = {0, uint32_t(pad - 8)};
      const uint8_t* q = reinterpret_cast<const uint8_t*>(c);
      all.insert(all.end(), q, q + 8), all.resize(all.size() + pad - 8);
    }
    places[h] = {uint32_t(at), uint32_t(all.size() - at)};
  }
  for (auto& [h, q] : places)
    for (uint32_t x : {h, q[0], q[1]}) index.insert(index.end(), {uint8_t(x >> 24), uint8_t(x >> 16), uint8_t(x >> 8), uint8_t(x)});
  log("vinyls: %zu of the game, %zu now", were, vinyls.size());
  Bytes global, one, two;
  const Bytes packed = g->Read("GLOBAL\\GLOBALB.LZC", false);
  if (!UnpackAny(packed.data(), packed.size(), &global)) return *err = "the game's cars aren't as expected", false;
  std::thread other([&] { two = WithPacks(global, {world[2], world[1]}); });  // (by name: neonbarriers, -exient, worldmappatch)
  one = WithPacks(global, {world[2], world[0]}), other.join();
  FilePack p;
  if (!p.Open(out, 8)) return *err = kFull, false;
  p.Add("tables\\cars", t.data(), t.size()), p.Add("tables\\vinyls", index.data(), index.size()), p.Add("cars\\vinyls\\vinyls.bin", all.data(), all.size());
  p.Add("world\\global", one.data(), one.size()), p.Add("world\\global exient", two.data(), two.size());
  return p.Close(err);
}

ExposedOptions ExposedDefaults() {
  ExposedOptions o;
  o.on = {"CARS", "PRESETS", "FIZICS", "RETUNES", "WMPATCH", "VISUALS", "SHADING", "SMOKE", "NOS", "CAMERAS", "DARKSMK", "UNLOCKS", "AI", "COPS", "HEAT", "STARTERS", "MUSIC", "TUNING", "TRAFFIC", "HINTSNTIPS", "cameradodge", "camerahb"};
  o.choice = {{"difficulty", "medium"}, {"visualmode", "day"}, {"tuning", "default"}, {"minimaproutecolor", "orange"}, {"nosStyle", "vanilla"}, {"nosColor", "vanilla"}, {"nightbrightness", "normal"}};
  return o;
}

bool ExposedTable(const std::string& folder, const std::string& iso, const std::string& dlc, const ExposedOptions& o, const std::string& out, std::string* err) {
  std::map<std::string, std::string> kept;
  if (!ReadKept(folder + "/uce.kept", &kept)) return *err = "Undercover Exposed has to be set up again", false;
  const auto g = GameDisc::Open(iso, err, dlc);
  Db x;
  if (!g || !ReadGameDb(*g, &x, err)) return false;
  DataBlocks d;
  Log log;
  AddDefinitions(x, &d);
  // Texts, as mods.dat has them. The game's own stay, but for what the mod named anew.
  const std::set<uint32_t> own = DiscTexts(*g);
  const std::string& t = kept["texts"];
  std::map<uint32_t, const char*> texts;
  for (size_t i = 0; i + 6 <= t.size(); i += strlen(&t[i + 5]) + 6) {
    uint32_t key;
    memcpy(&key, &t[i], 4);
    if (t[i + 4] == 1 || (t[i + 4] && o.on.count("CHALLENGE")) || !own.count(key)) texts[key] = &t[i + 5];
  }
  std::string head, body;
  auto u32 = [&](size_t v) { const uint32_t n = uint32_t(v); head.append(reinterpret_cast<const char*>(&n), 4); };
  u32(texts.size());
  for (auto& [key, s] : texts) u32(key), u32(4 + 8 * texts.size() + body.size()), body += s, body += '\0';
  d.blocks.push_back({"uce.texts.shared", head + body});
  kept.erase("texts");
  ExposedData(x, kept, o, &d, log);
  return d.Write(out, err);
}

}  // namespace modbuild
