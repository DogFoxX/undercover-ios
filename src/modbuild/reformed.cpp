// Project Reformed's pictures and texts, and what else of it isn't in the databases.
#include <algorithm>
#include <cstring>
#include <map>
#include <unordered_map>

#include "../runtime/inflate.h"
#include "build.h"
#include "car_tables.h"
#include "cars.h"
#include "pictures.h"
#include "sounds.h"

namespace modbuild {
namespace {
#include "reformed_pictures.inc"
#include "reformed_sounds.inc"
#include "reformed_texts.inc"

// Its new cars: whose type, shape and parts each has (its installer's GLOBAL\\GLOBALB.LZC lines).
struct NewCar {
  const char *name, *type, *shape, *parts, *maker = "";
};
constexpr NewCar kNewCars[] = {
    {"BMW_E26PROCAR", "MCL_F1_STK_94", "MCL_F1_STK_94", "MCL_F1_STK_94"},
    {"CIVICHB", "VOL_SCI_STK_08", "VOL_SCI_STK_08", "TOY_SUP_STK_98"},
    {"ECLIPSE", "VOL_SCI_STK_08", "MAZ_RX8_STK_06", "TOY_SUP_STK_98"},
    {"GALLARDOSL08", "LAM_GAL_560_09", "LAM_GAL_560_09", "NIS_SKY_R34_99"},
    {"LFA", "AUD_R8_STK_08", "AUD_R8_STK_08", "AUD_R8_STK_08"},
    {"NAZCA", "LAM_MUR_LP_06", "PAG_ZON_F_06", "LAM_GAL_560_09"},
    {"NIS_SYL2", "NIS_SYL_AER_99", "NIS_SYL_AER_99", "NIS_SYL_AER_99"},
    {"NSX", "LAM_MUR_LP_06", "LAM_MUR_LP_06", "LAM_MUR_LP_06"},
    {"S7", "LAM_MUR_LP_06", "LAM_MUR_LP_06", "LAM_MUR_LP_06"},
    {"SLRSM", "MER_SLR_722_07", "MER_SLR_722_07", "MER_SLR_722_07"},
    {"WRXSTI", "MIT_EVO_IX_06", "MIT_EVO_IX_06", "MIT_EVO_IX_06"},
    {"HON_CRX_SIR_95", "NIS_SYL_AER_99", "NIS_240_SX_89", "NIS_SYL_AER_99"},
    {"HOL_COM_HSV_96", "CAD_CTS_V_06", "CAD_CTS_V_06", "", "CAD_CTS_V_06"},
    {"HON_NSX_GT_05", "LOT_ELI_111_06", "LOT_ELI_111_06", "PAG_ZON_F_06", "LOT_ELI_111_06"},
    {"FOR_PUM_RAC_99", "FOR_ESC_RS_96", "FOR_ESC_RS_96", "FOR_ESC_RS_96"},
    {"RUF_RK_SPD_08", "POR_CAY_S_07", "POR_CAY_S_07", "POR_CAY_S_07"},
};

struct List {
  const char* file;
  const Want* want;
  size_t count;
};
#define L(name) {#name ".pak", k_##name, std::size(k_##name)}
const List kPacks[] = {L(reformed), L(reformed_sky), L(sky_beta), L(sky_evolved), L(look_beta), L(look_game),
                       L(cops_70),  L(cops_game),    L(hud_70),   L(hud_beta),    L(hud_game),  L(hud_gold)};
#undef L
constexpr size_t kSourceCount = std::size(kSources);

std::string Lower(std::string s) {
  for (char& c : s) c = c >= 'A' && c <= 'Z' ? char(c + 32) : c;
  return s;
}
uint32_t U32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }

// The archive's files each source is, by kSources' order. (What is before "Part 1" in the archive doesn't matter.)
std::vector<std::pair<int, int>> Files(const Archive& a) {  // (item, source)
  std::vector<std::pair<int, int>> r;
  std::string low[kSourceCount];
  for (size_t s = 0; s < kSourceCount; s++) low[s] = Lower(kSources[s]);
  for (size_t i = 0; i < a.items().size(); i++) {
    const std::string n = Lower(a.items()[i].name);
    const size_t at = n.find("part ");
    if (at == std::string::npos || (at && n[at - 1] != '/')) continue;
    for (size_t s = 0; s < kSourceCount; s++) {
      const std::string& q = low[s];
      if (q.back() == '/' ? n.size() > at + q.size() && !n.compare(at, q.size(), q) && n.find('/', at + q.size()) == std::string::npos && n.ends_with(".dds")
                          : !n.compare(at, std::string::npos, q))
        r.push_back({int(i), int(s)});
    }
  }
  return r;
}

}  // namespace

double ReformedPicturesWork(const Archive& a) {
  double n = 0;
  for (auto [i, s] : Files(a)) n += double(a.items()[i].size);
  return n * 2;
}

void ReformedPictures(Archive& a, const std::string& folder, Work& w, Log& log) {
  // What is wanted of each source: (pack, its picture).
  std::unordered_multimap<uint64_t, std::pair<size_t, const Want*>> want;
  for (size_t p = 0; p < std::size(kPacks); p++)
    for (size_t i = 0; i < kPacks[p].count; i++) want.emplace(uint64_t(kPacks[p].want[i].source) << 32 | kPacks[p].want[i].key, std::pair(p, &kPacks[p].want[i]));
  std::map<uint32_t, PackEntry> packs[std::size(kPacks)];
  std::mutex m;
  auto take = [&](int source, const Picture& p) {
    PackEntry made[2];
    bool has[2] = {};
    for (auto [i, e] = want.equal_range(uint64_t(source) << 32 | p.key); i != e; ++i) {
      const auto [pack, q] = i->second;
      if (!has[q->mips]) made[q->mips] = MakeEntry(p, q->mips, source == 11 || source == 12 ? 1024 : 2048), has[q->mips] = true;  // (the police's: the console's own size)
      PackEntry x = made[q->mips];
      if (pack >= 1 && pack <= 3) x.like = FileHash("SKY_STYLE_02_" + p.name.substr(std::max<size_t>(p.name.size(), 6) - 6));  // (the disc has two styles)
      if (std::string(kPacks[pack].file) == "hud_beta.pak") {  // (pictures of its own: drawn as these are)
        static const struct { const char *name, *like; uint32_t blend; } kNew[] = {{"HUD_SPEED_OUTLINE_GLOW2", "HUD_SPEED_OUTLINE", 0}, {"HUD_TIMER_BACKING", "HUD_POSITION_BACKER", 0},
            {"HUD_TIMER_BACKING_GLOW", "HUD_POSITION_BACKER_GLOW", 2}, {"HUD_POSITION_BACKER_GLOW", nullptr, 2}};
        for (auto& k : kNew)
          if (FileHash(k.name) == p.key) {
            x.blend = k.blend;
            if (k.like) x.like = FileHash(k.like), x.gameW = x.w, x.gameH = x.h;
          }
      }
      std::lock_guard<std::mutex> l(m);
      packs[pack].insert_or_assign(p.key, std::move(x));
    }
  };

  auto files = Files(a);
  std::sort(files.begin(), files.end(), [&](auto& x, auto& y) { return a.items()[x.first].size > a.items()[y.first].size; });
  struct Job { int source; Picture p; };
  // The pictures of one large file are shared out: it alone would keep one thread busy long after the others.
  for (size_t at = 0; at < files.size() && !w.stopped();) {
    size_t n = 0, bytes = 0;
    while (at + n < files.size() && (!n || (n < 48 && bytes + a.items()[files[at + n].first].size < (48u << 20)))) bytes += a.items()[files[at + n++].first].size;
    std::vector<Job> jobs;
    Parallel(n, [&](size_t i) {
      const auto [item, source] = files[at + i];
      Bytes b;
      std::string err;
      if (w.stopped()) return;
      if (!a.Read(item, &b, &err)) return w.Fail(err);
      std::vector<Picture> v;
      const int src = source;
      ReadPictures(a.items()[item].name, b.data(), b.size(), [&](uint32_t k) { return want.count(uint64_t(src) << 32 | k) != 0; }, &v);
      std::lock_guard<std::mutex> l(m);
      for (Picture& p : v) jobs.push_back({src, std::move(p)});
    });
    w.Did(double(bytes));
    Parallel(jobs.size(), [&](size_t i) { if (!w.stopped()) take(jobs[i].source, jobs[i].p), Bytes().swap(jobs[i].p.data); });
    w.Did(double(bytes));
    at += n;
  }

  for (size_t p = 0; p < std::size(kPacks) && !w.stopped(); p++) {
    size_t missing = 0;
    std::vector<PackEntry> v;
    for (size_t i = 0; i < kPacks[p].count; i++) {
      const Want& q = kPacks[p].want[i];
      if (q.source == kGame) v.push_back(LeaveToGame(q.key));
      else if (auto it = packs[p].find(q.key); it != packs[p].end()) v.push_back(std::move(it->second));
      else missing += q.source != kWorld;
    }
    std::string err;
    if (missing) log("%s: %zu pictures not found", kPacks[p].file, missing);
    log("%s: %zu pictures", kPacks[p].file, v.size());
    if (!WritePack(folder + "/" + kPacks[p].file, std::move(v), &err)) w.Fail(err);
  }
}

// Retextured Tri-City: the PC game's world file with other roads. Its pictures alone, as a pack of their own.
bool TriCity(Archive& a, const std::string& folder, const Progress& progress, Log& log, std::string* err) {
  int big = -1;
  for (size_t i = 0; i < a.items().size(); i++)
    if (Lower(a.items()[i].name).ends_with("streaml8r_mw2.bun")) big = int(i);
  if (big < 0) return *err = "its world file isn't there", false;
  std::unordered_multimap<uint32_t, const Want*> want;
  for (const Want& q : k_reformed)
    if (q.source == kWorld) want.emplace(q.key, &q);
  const std::string temp = folder + "/world.tmp";  // (1.4 GB: too large for memory)
  const double size = double(a.items()[big].size);
  std::map<uint32_t, Picture> best;
  {
    const bool ok = a.ReadToFile(big, temp, [&](uint64_t d) { return !progress || progress(double(d) / size * 0.95); }, err);
    MappedFile f;
    if (!ok || !f.Open(temp)) {
      remove(temp.c_str());
      if (ok) *err = "can't read the unpacked world file";
      return false;
    }
    std::vector<Picture> v;
    ReadPictures(temp, f.data(), size_t(f.size()), [&](uint32_t k) { return want.count(k) != 0; }, &v);
    for (Picture& p : v)
      if (Picture& b = best[p.key]; p.w * p.h > b.w * b.h) b = std::move(p);
  }
  remove(temp.c_str());
  std::vector<const Picture*> v;
  for (auto& [k, p] : best) v.push_back(&p);
  std::vector<PackEntry> e(v.size());
  Parallel(v.size(), [&](size_t i) { e[i] = MakeEntry(*v[i], want.find(v[i]->key)->second->mips); });
  log("Retextured Tri-City: %zu of %zu pictures", e.size(), want.size());
  if (e.empty()) return *err = "its roads weren't found", false;
  return WritePack(folder + "/city.pak", std::move(e), err);
}

void ReformedTexts(Archive& a, DataBlocks* out, Log& log) {
  std::unordered_map<uint32_t, std::string> all;
  for (const char* n : {"English/English_Global.bin", "English/English_Frontend.bin", "English/English_InGame.bin"}) {
    Bytes b;
    std::string err;
    const int i = a.Find(n);
    if (i < 0 || !a.Read(i, &b, &err) || b.size() < 24) continue;
    const uint8_t* d = b.data() + 8;
    const size_t z = b.size() - 8, count = U32(d), at = U32(d + 4), text = U32(d + 8);
    if (at > z || count > (z - at) / 8) continue;
    for (size_t k = 0; k < count; k++) {
      const size_t o = text + U32(d + at + k * 8 + 4);
      if (o < z) all[U32(d + at + k * 8)] = std::string(reinterpret_cast<const char*>(d + o), strnlen(reinterpret_cast<const char*>(d + o), z - o));
    }
  }
  all.emplace(0x5C667FD3, "Gentera Lip 2");
  static const char* const kGroups[] = {"handling", "rivals", "cars", "police"};
  std::map<uint32_t, std::string> g[4];
  size_t missing = 0;
  for (auto& t : kTexts)
    if (auto it = all.find(t[0]); it != all.end()) g[t[1]][t[0]] = it->second;
    else missing++;
  g[2].emplace(0x5C667FD3, all[0x5C667FD3]);
  for (int i = 0; i < 4; i++) {
    std::string head, text;
    auto u32 = [&](size_t v) { const uint32_t x = uint32_t(v); head.append(reinterpret_cast<const char*>(&x), 4); };
    u32(g[i].size());
    for (auto& [k, s] : g[i]) u32(k), u32(4 + 8 * g[i].size() + text.size()), text += s, text += '\0';
    out->blocks.push_back({std::string("reformed.texts.") + kGroups[i], head + text});
  }
  if (missing) log("texts: %zu not found", missing);
}

namespace {

// A picture's rows from a PNG: 8 bits a channel, with or without alpha, not interlaced.
bool ReadPng(const Bytes& b, int* w, int* h, std::vector<uint8_t>* rgba) {
  auto be = [&](size_t o) { return uint32_t(b[o]) << 24 | b[o + 1] << 16 | b[o + 2] << 8 | b[o + 3]; };
  if (b.size() < 45 || memcmp(b.data(), "\x89PNG", 4)) return false;
  *w = int(be(16)), *h = int(be(20));
  const int kind = b[25], n = kind == 6 ? 4 : kind == 2 ? 3 : 0;
  if (b[24] != 8 || !n || b[28] || *w <= 0 || *h <= 0 || *w > 8192 || *h > 8192) return false;
  Bytes z;
  for (size_t o = 8; o + 12 <= b.size();) {
    const size_t s = be(o);
    if (s > b.size() - o - 12) return false;
    if (!memcmp(&b[o + 4], "IDAT", 4)) z.insert(z.end(), b.begin() + o + 8, b.begin() + o + 8 + s);
    o += 12 + s;
  }
  const size_t row = size_t(*w) * n;
  Bytes d((row + 1) * *h);
  if (!std::make_unique<rt::Inflate>(z.data(), z.size(), d.data(), d.size())->Run()) return false;
  rgba->resize(size_t(*w) * *h * 4);
  for (int y = 0; y < *h; y++) {
    uint8_t* p = &d[(row + 1) * y + 1];
    const uint8_t* up = y ? p - row - 1 : nullptr;
    for (size_t i = 0; i < row; i++) {
      const int l = i >= size_t(n) ? p[i - n] : 0, u = up ? up[i] : 0, c = up && i >= size_t(n) ? up[i - n] : 0, e = l + u - c;
      const int pl = std::abs(e - l), pu = std::abs(e - u), pc = std::abs(e - c);
      const int add[] = {0, l, u, (l + u) / 2, pl <= pu && pl <= pc ? l : pu <= pc ? u : c};
      if (p[-1] > 4) return false;
      p[i] = uint8_t(p[i] + add[p[-1]]);
    }
    for (int x = 0; x < *w; x++)
      for (int k = 0; k < 4; k++) (*rgba)[(size_t(y) * *w + x) * 4 + k] = k < n ? p[x * n + k] : 255;
  }
  return true;
}

}  // namespace

void ReformedScreens(Archive& a, const GameDisc& g, const std::string& folder, Work& w, Log& log) {
  std::string err;
  Bytes b;
  // The colour tables of its ReShade presets: row 5 of 17, 32 pictures of 32x32 side by side.
  int i = a.Find("Evolved 2.0/reshade-shaders/Textures/MultiLut_atlas1.png"), pw = 0, ph = 0;
  std::vector<uint8_t> px;
  if (i >= 0 && a.Read(i, &b, &err) && ReadPng(b, &pw, &ph, &px) && pw == 1024 && ph == 544) {
    FILE* f = fopen((folder + "/looks.lut").c_str(), "wb");
    const bool ok = f && fwrite(&px[160 * 1024 * 4], 1, 32 * 1024 * 4, f) == 32 * 1024 * 4;
    if ((f && fclose(f)) || !ok) return w.Fail("can't write the mod's files (is the storage full?)");
  } else {
    log("the presets' colour table wasn't found");
  }
  // The beta HUD's screen, in the disc's file of screens.
  i = a.Find("HUDOptions/Beta/HUD_SINGLERACE.bin");
  if (i < 0 || !a.Read(i, &b, &err)) return log("the beta HUD's screen wasn't found");
  Bytes x;
  const Bytes packed = g.Read("GLOBAL\\INGAMEB.LZC", false);
  const uint8_t* s = b.data();
  const uint8_t* e = s + b.size();
  while (s + 8 < e && memcmp(s, "FEn\xe7", 4)) s++;
  const size_t n = size_t(e - s);
  if (n < 16 || U32(s + 4) + 8 != n || packed.empty() || !UnpackAny(packed.data(), packed.size(), &x)) return log("the beta HUD's screen wasn't read");
  size_t o = 0;
  while (o + 8 <= x.size() && U32(&x[o]) != 0x30203) o += 8 + U32(&x[o + 4]);
  if (o + 16 > x.size() || memcmp(&x[o + 8], "FEn\xe7", 4)) return log("the disc's screens aren't as expected");
  const size_t room = U32(&x[o + 4]);
  if (room < n + 8 || (room - n) % 4 || room > x.size() - o - 8) return log("the beta HUD's screen has no room");
  const uint32_t size = uint32_t(n), pad[2] = {0, uint32_t(room - n - 8)};  // (what comes after stays where it was)
  memcpy(&x[o + 4], &size, 4), memcpy(&x[o + 8], s, n), memcpy(&x[o + 8 + n], pad, 8), memset(&x[o + 16 + n], 0, pad[1]);
  const Bytes r = PackRef(x);
  FilePack f;
  if (!f.Open(folder + "/hud_beta_screen.pak", 1) || !f.Add("global\\ingameb.lzc", r.data(), r.size()) || !f.Close(&err)) w.Fail(err.empty() ? "can't write the mod's files (is the storage full?)" : err);
}

bool ReformedCarTables(Archive& a, const GameDisc& g, Bytes* out, std::string* err) {
  CarTables t;
  if (!t.Load(g, err)) return false;
  for (const NewCar& c : kNewCars)
    if (!t.Copy(c.name, c.type, c.shape, c.parts, c.maker)) return *err = std::string("the disc's cars aren't as expected (") + c.name + ")", false;
  Bytes b;
  const int i = a.Find("HSVParts/HOL_COM_HSV_96.bin");
  if (i < 0 || !a.Read(i, &b, err)) return *err = "a new car's parts aren't in the mod's file", false;
  bool ok = false;
  for (const Bytes& e : Exports(b)) ok |= t.ImportParts(e);
  *out = t.Write();
  if (!ok || out->empty()) return *err = "a new car's parts can't be read", false;
  return true;
}

namespace {
constexpr const char* kFiles = "BinaryData/Files/";
struct CarFile {
  int item;
  std::string name;  // the game's: "cars\\nsx\\geometry.bin"
  bool forNew;       // only its new cars have it
};
std::vector<CarFile> CarFiles(const Archive& a) {
  std::vector<CarFile> r;
  std::map<std::string, bool> sounds;
  for (const char* n : kSounds) sounds["sound/engine/" + std::string(n) + ".tmx"] = false;
  for (const char* n : kNewSounds) sounds["sound/engine/" + std::string(n) + ".tmx"] = true;
  for (size_t i = 0; i < a.items().size(); i++) {
    const std::string full = Lower(a.items()[i].name);
    const size_t at = full.find(Lower(kFiles));
    if (at == std::string::npos) continue;
    std::string n = full.substr(at + strlen(kFiles));
    CarFile f{int(i), "", true};
    if (auto s = sounds.find(n); s != sounds.end()) f.forNew = s->second;
    else if (n.compare(0, 5, "cars/") || n.find("350") != std::string::npos) continue;  // (the 350Z stays the disc's)
    else if (!n.compare(0, 12, "cars/damage/") && (n.size() < 7 || n.compare(n.size() - 7, 7, ".damage"))) continue;
    std::replace(n.begin(), n.end(), '/', '\\');
    f.name = n, r.push_back(std::move(f));
  }
  return r;
}
}  // namespace

double ReformedCarsWork(const Archive& a) {
  double n = 0;
  for (const CarFile& f : CarFiles(a)) n += double(a.items()[f.item].size);
  return n;
}
void ReformedCars(Archive& a, const GameDisc& g, const std::string& folder, Work& w, Log& log) {
  const auto files = CarFiles(a);
  FilePack cars, sounds;
  std::mutex m;
  std::string err;
  Bytes tables;
  if (!ReformedCarTables(a, g, &tables, &err)) return w.Fail(err);
  if (!cars.Open(folder + "/reformed_cars.pak", files.size() + 1) || !cars.Add("tables\\cars", tables.data(), tables.size()) || !sounds.Open(folder + "/reformed_sounds.pak", files.size()))
    return w.Fail("can't write the mod's files (is the storage full?)");
  size_t left = 0;
  Parallel(files.size(), [&](size_t i) {
    if (w.stopped()) return;
    Bytes in, out;
    std::string why;
    const CarFile& f = files[i];
    if (!a.Read(f.item, &in, &why)) return w.Fail(why);
    const double size = double(in.size());
    if (GameFile(f.name, std::move(in), &out, &why)) {
      std::lock_guard<std::mutex> l(m);
      if (!(f.forNew ? cars : sounds).Add(f.name, out.data(), out.size())) w.Fail("can't write the mod's files (is the storage full?)");
    } else {
      std::lock_guard<std::mutex> l(m);
      log("%s left out: %s", f.name.c_str(), why.c_str()), left++;
    }
    w.Did(size);
  });
  if (w.stopped()) return;
  if (!cars.Close(&err) || !sounds.Close(&err)) return w.Fail(err);
  log("cars and sounds: %zu files, %zu left out", files.size(), left);
}

}  // namespace modbuild
