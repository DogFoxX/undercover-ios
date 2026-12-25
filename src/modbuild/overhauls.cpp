#include "overhauls.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <thread>

#include "deflate.h"

namespace modbuild {

void Log::operator()(const char* f, ...) {
  char b[600];
  va_list a;
  va_start(a, f), vsnprintf(b, sizeof b, f, a), va_end(a);
  lines.push_back(b);
}

bool DataBlocks::Write(const std::string& path, std::string* err) const {
  std::string head("PSMD"), data;
  auto u32 = [&](uint32_t v) { head.append(reinterpret_cast<char*>(&v), 4); };
  u32(1), u32(uint32_t(blocks.size()));
  const uint32_t first = uint32_t(12 + 36 * blocks.size());
  for (const auto& [name, b] : blocks) {
    const Bytes z = Deflate(reinterpret_cast<const uint8_t*>(b.data()), b.size());
    std::string n = name.substr(0, 23);
    n.resize(24), head += n;
    u32(first + uint32_t(data.size())), u32(uint32_t(z.size())), u32(uint32_t(b.size()));
    data.append(reinterpret_cast<const char*>(z.data()), z.size());
  }
  FILE* f = fopen(path.c_str(), "wb");
  const bool ok = f && fwrite(head.data(), 1, head.size(), f) == head.size() && fwrite(data.data(), 1, data.size(), f) == data.size();
  if ((f && fclose(f)) || !ok) return *err = "can't write the mod's data (is the storage full?)", false;
  return true;
}

bool ReadGameDb(const GameDisc& g, Db* x, std::string* err) {
  for (const char* n : {"GLOBAL\\ATTRIBUTES.BIN", "GLOBAL\\FE_ATTRIB.BIN", "GLOBAL\\CARS_VAULT.BIN", "GLOBAL\\GAMEPLAY.BIN"})
    if (!x->Add(g.Text(n), true)) return *err = std::string("can't read ") + n + " from the disc image", false;
  return true;
}

void AddDefinitions(const Db& x, DataBlocks* out) {
  Table f, c;
  uint32_t n = 0;
  for (const auto& [cls, list] : x.classes) {
    std::map<uint32_t, Field> m;
    for (const Field& d : list) m[d.field] = d;
    c.insert(c.end(), {cls, n, uint32_t(m.size())}), n += uint32_t(m.size());
    for (const auto& [k, d] : m) f.insert(f.end(), {k, d.type, uint32_t(d.off) | uint32_t(d.size) << 16, uint32_t(d.max) | uint32_t(d.flags) << 16});
  }
  out->Add("fields", f), out->Add("classes", c);
}

namespace {

// The cars it adds to those for sale: (shop record, car).
void AddShop(const Made& m, DataBlocks* out) {
  Table t;
  for (auto [s, c] : m.shop) t.insert(t.end(), {s, c});
  out->Add("shop", t);
}
// Names a script says, so that a record can be told by it.
void Learn(const std::string& t, Names& names) {
  for (size_t i = 0; i < t.size();) {
    auto word = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '/'; };
    size_t e = i;
    while (e < t.size() && word(t[e])) e++;
    if (e > i) names.emplace(NameHash(std::string_view(t).substr(i, e - i)), t.substr(i, e - i));
    i = e + 1;
  }
}
void Learn(const Db& d, Names& names) {
  for (const auto& [k, r] : d.recs)
    if (const ValuePtr* v = r.Get(0x9CA1C8F9); v && !(*v)->empty()) {
      const Elem& e = (**v)[0];
      std::string s = e.text ? e.raw : e.ptr.empty() ? "" : e.ptr[0].bytes;
      s.resize(std::min(s.size(), s.find('\0')));
      if (!s.empty() && NameHash(s) == uint32_t(k)) names.emplace(uint32_t(k), s);
    }
}
void Say(Log& log, const char* what, const State& s, const Scripts& f) {
  std::string l;
  for (const auto& [w, n] : s.why) l += w + " x" + std::to_string(n) + " (" + s.example.at(w) + "); ";
  if (!l.empty()) log("%s: lines not applied: %.500s", what, l.c_str());
  if (!f.missing.empty()) log("%s: %zu scripts not found (%s)", what, f.missing.size(), f.missing[0].c_str());
}
void Say(Log& log, const Made& m) {
  std::string l;
  for (const auto& [k, n] : m.count) l += k + " " + std::to_string(n) + ", ";
  log("made: %s", l.c_str());
  l.clear();
  for (const auto& [k, n] : m.why) l += k + " " + std::to_string(n) + ", ";
  if (!l.empty()) log("left out: %s", l.c_str());
}
Scripts Load(const std::map<std::string, std::string>& text) {
  Scripts s;
  for (const auto& [n, t] : text) s.files[Scripts::Path(n)] = t;
  return s;
}
std::string Tail(const Scripts& s, const char* tail) {  // the script whose path ends so
  const std::string t = Scripts::Path(tail);
  for (const auto& [n, x] : s.files)
    if (n == t || (n.size() > t.size() && !n.compare(n.size() - t.size() - 1, std::string::npos, "/" + t))) return n;
  return "";
}

}  // namespace

void DirectorsCutData(const Db& x, const std::map<std::string, std::string>& text, DataBlocks* out, Log& log) {
  Names names;
  Scripts f = Load(text);
  for (const auto& t : text) Learn(t.second, names);
  Learn(x, names);
  State s(x, names);
  // (The parts between are earlier versions of what the fifth sets again.)
  s.Run(f, Tail(f, "NFSUCDC PT1.nfsms")), s.Run(f, Tail(f, "NFSUCDC PT5.nfsms"));
  s.Settle(x), Say(log, "Director's Cut", s, f);
  MakeRules r;
  r.cars = false, r.deletes = true;
  const uint32_t pv = NameHash("pvehicle");
  std::map<uint32_t, std::string> part;
  for (auto [g, l] : {std::pair("lighting", "zone_visual_style sunandsky shader_parameters"), {"handling", "car_tuning ecar driver_assist rigidbodyspecs"}, {"camera", "camera cameracorner camerainfo"},
                      {"police", "pursuitlevels heat cost_to_state"}, {"speed", "aivehicle"}})
    for (std::string w, t = std::string(l) + " "; !t.empty(); t.erase(0, t.find(' ') + 1)) w = t.substr(0, t.find(' ')), part[NameHash(w)] = g;
  std::set<uint32_t> audio;
  for (const auto& [h, n] : names) if (!n.compare(0, 5, "Audio")) audio.insert(h);
  r.group = [&](uint32_t c, uint32_t k, uint32_t fl) -> std::string {
    if (c == pv && audio.count(fl)) {
      const std::string n = NameOf(names, k);
      if (n.size() < 5 || n.compare(n.size() - 5, 5, "_boss")) return "sounds";
    }
    auto i = part.find(c);
    return i == part.end() ? "rivals" : i->second;
  };
  Made m = MakeTables(x, s.db, x, names, r);
  Say(log, m);
  for (const char* g : {"lighting", "handling", "camera", "police", "rivals", "speed", "sounds"}) out->Add(std::string("dc.") + g, m.tables[g]);
}

namespace {
struct Choice {
  const char *name, *options, *base;  // (options: "a b;c d")
};
constexpr const char *kHandling = "handlingtune option6", *kDifficulty = "difficulty option9", *kLook = "visuallook option16", *kCam = "camero option24", *kClose = "closefov option32", *kFar = "farfov option39",
                     *kCops = "copdes option13", *kNos = "nos option41", *kRoute = "minimap option50", *kDamage = "betamorph";
// Its installer's choices, as the app names them. The base: what its ready-made copy was built with, which the app starts from.
constexpr Choice kChoices[] = {
    {"handling.run", "handlingtune option7", kHandling}, {"diff.easy", "difficulty option8", kDifficulty}, {"diff.hard", "difficulty option10", kDifficulty},
    {"look.evolved", "visuallook option17", kLook}, {"look.evowet", "visuallook option18", kLook}, {"look.xenia", "visuallook option19", kLook}, {"look.x360", "visuallook option20", kLook},
    {"look.game", "visuallook option21", kLook}, {"cam.static", "camero option25", kCam}, {"cam.run", "camero option26", kCam}, {"cam.special", "camero option27", kCam}, {"cam.game", "camero option28", kCam},
    {"close.70", "closefov option29", ""}, {"close.75", "closefov option30", ""}, {"close.80", "closefov option31", ""}, {"close.85", "closefov option32", ""}, {"close.90", "closefov option33", ""},
    {"close.100", "closefov option34", ""}, {"far.70", "farfov option35", ""}, {"far.75", "farfov option36", ""}, {"far.80", "farfov option37", ""}, {"far.85", "farfov option38", ""}, {"far.90", "farfov option39", ""},
    {"far.100", "farfov option40", ""}, {"cops.70", "copdes option14", kCops}, {"cops.game", "copdes option15", kCops}, {"nos.flame", "nos option42", kNos}, {"nos.gold", "nos option43", kNos},
    {"nos.candy", "nos option44", kNos}, {"nos.bluespark", "nos option45", kNos}, {"nos.blue", "nos option46", kNos}, {"nos.purple", "nos option47", kNos}, {"nos.violet", "nos option48", kNos},
    {"nos.pink", "nos option49", kNos}, {"route.purple", "minimap option51", kRoute}, {"route.white", "minimap option52", kRoute}, {"route.green", "minimap option53", kRoute}, {"route.pink", "minimap option54", kRoute},
    {"x.collisions", "faircol", ""}, {"x.coprewards", "coprew option11", ""}, {"x.nopause", "pausevt", ""}, {"x.noshake", "cameravibration", ""}, {"x.nogearcam", "cameragear", ""}, {"x.nopink", "dipshiet", ""},
    {"x.damage", "failracer", ""}, {"x.aidamage", "failracerai", ""}, {"x.nopatrol", "notanemergency", ""}, {"x.plaindamage", "betamorphalt", ""}, {"x.nowhine", "tranny", ""}, {"x.transporter", "ctdporter", ""},
    {"x.portcity", "l8_b", ""}, {"x.finishsmoke", "emitterfix", ""}, {"x.nocountdown", "hud option23", ""}};
}  // namespace

void ReformedData(const Db& p, const Db& x, const std::map<std::string, std::string>& text, DataBlocks* out, Log& log) {
  Names names;
  Scripts f = Load(text);
  for (const auto& t : text) Learn(t.second, names);
  Learn(p, names), Learn(x, names);
  const auto opts = f.Options(Tail(f, "Part 2 (Vault)/Installer.nfsms"));
  auto run = [&](State& s, Scripts& f, const std::string& o) {
    auto i = opts.find(o);
    if (i == opts.end()) return void(f.missing.push_back(o));
    for (const auto& q : i->second) s.Run(f, q);
  };
  State s(p, names);
  for (const char* o : {"reformed", kHandling, kDifficulty, kLook, kCam, kClose, kFar, kCops, kNos, kRoute, kDamage}) run(s, f, o);
  s.Settle(p), Say(log, "Reformed", s, f);
  MakeRules r;
  r.handling = "car_tuning ecar rigidbodyspecs damagespecs driver_assist aicurves", r.camera = "camera cameracorner camerainfo";
  r.lighting = "zone_visual_style sunandsky shader_parameters visuallook", r.police = "pursuitlevels heat cost_to_state";
  r.newCars = {"BMW_E26PROCAR", "CIVICHB", "ECLIPSE", "FOR_PUM_RAC_99", "GALLARDOSL08", "HOL_COM_HSV_96", "HON_CRX_SIR_95", "HON_NSX_GT_05", "LFA", "NAZCA", "NIS_SYL2", "NSX", "RUF_RK_SPD_08", "S7", "SLRSM", "WRXSTI"};
  r.newNames = {"nazca", "s7", "civichb"}, r.frontendNew = true;
  Made m = MakeTables(p, s.db, x, names, r);
  Say(log, m);
  for (const char* g : {"shared", "lighting", "handling", "camera", "police", "rivals", "audio", "sounds", "cars"}) out->Add(std::string("reformed.") + g, m.tables[g]);
  AddShop(m, out);
  // The choices, each on its own, several at a time.
  constexpr size_t n = std::size(kChoices);
  std::vector<Table> made(n);
  std::vector<std::string> said(n);
  std::atomic<size_t> next{0};
  auto work = [&] {
    for (size_t i; (i = next++) < n;) {
      const Choice& c = kChoices[i];
      Names mine = names;
      Scripts g = f;
      g.missing.clear();
      State a(s.db, mine);
      run(a, g, c.options);
      if (const bool nearView = !strncmp(c.name, "close.", 6); nearView || !strncmp(c.name, "far.", 4)) {
        made[i] = MakeFov(a.db, nearView);
      } else {
        a.Settle(s.db);
        State b(s.db, mine);
        if (*c.base) run(b, g, c.base);
        std::map<std::string, int> why;
        made[i] = MakeChoice(p, s.db, x, b.db, a.db, mine, m.bad, &why);
        for (const auto& [w, k] : why) said[i] += w + " " + std::to_string(k) + ", ";
      }
      for (const auto& [w, k] : a.why) said[i] += w + " x" + std::to_string(k) + " (" + a.example[w] + "), ";
      for (const auto& w : g.missing) said[i] += "no script for " + w + ", ";
    }
  };
  std::vector<std::thread> threads;
  for (int i = 0; i < 4; i++) threads.emplace_back(work);
  for (auto& t : threads) t.join();
  for (size_t i = 0; i < n; i++) {
    if (!said[i].empty()) log("%s: %.300s", kChoices[i].name, said[i].c_str());
    if (!made[i].empty()) out->Add(std::string("reformed.") + kChoices[i].name, made[i]);
  }
}

void ExposedData(const Db& x, const std::map<std::string, std::string>& text, const ExposedOptions& o, DataBlocks* out, Log& log) {
  Names names;
  Scripts f = Load(text);
  for (const auto& t : text) Learn(t.second, names);
  Learn(x, names);
  f.cutHash = true;
  f.on = [&](const std::string& k) {
    const size_t s = k.find(' ');
    if (s == std::string::npos) return o.on.count(k) != 0;
    auto c = o.choice.find(k.substr(0, s));
    return c != o.choice.end() && c->second == k.substr(s + 1);
  };
  State s(x, names);
  s.Run(f, Tail(f, "Undercover Exposed.nfsms"));
  s.Settle(x), Say(log, "Undercover Exposed", s, f);
  // Its nights have no haze around the sun (0), with which the 360's shaders draw the whole scene black.
  // It is an exponent (the game's own: 15 to 100): the higher, the smaller the haze.
  const uint32_t zone = NameHash("zone_visual_style"), haze = NameHash("SunHazeSize");
  for (auto& [key, rec] : s.db.recs)
    for (auto& [field, value] : rec.val)
      if (uint32_t(key >> 32) == zone && field == haze && value && value->size() == 1 && (*value)[0].raw == std::string(4, '\0')) {
        Value v = *value;
        const float least = 1000;
        v[0].raw.assign(reinterpret_cast<const char*>(&least), 4), value = std::make_shared<Value>(v);
      }
  // Night Brightness. The light on the world, and on cars alone (SHColour). The mod has 0.035 and 0.12, but 0.3 for the cars in the two
  // districts where a career begins. Here it is the same everywhere: "dark" is what the mod's makers had for that once, "bright" is ours,
  // about twice the picture's brightness.
  if (const auto night = o.choice.find("nightbrightness"); night != o.choice.end()) {
    const bool dark = night->second == "dark", more = night->second == "bright";
    const float world = dark ? 0.02f : more ? 0.1f : 0.035f, cars = dark ? 0.1f : more ? 0.45f : 0.3f;
    const uint32_t scene = NameHash("SHColour");
    const std::set<uint32_t> lights = {NameHash("AmbientColour"), NameHash("SpecularColour"), NameHash("SunColour")};
    for (const char* name : {"night", "night_", "night_audition"}) {
      const auto it = s.db.recs.find(MakeKey(zone, NameHash(name)));
      if (it == s.db.recs.end()) continue;
      for (auto& [field, value] : it->second.val) {
        if ((field != scene && !lights.count(field)) || !value || value->size() != 1 || (*value)[0].raw.size() != 16) continue;
        Value v = *value;
        for (int i = 0; i < 3; i++) v[0].raw.replace(4 * i, 4, reinterpret_cast<const char*>(field == scene ? &cars : &world), 4);
        value = std::make_shared<Value>(v);
      }
    }
  }
  MakeRules r;
  r.handling = "car_tuning ecar rigidbodyspecs damagespecs driver_assist aicurves simsurface aiperformance", r.camera = "camera cameracorner camerainfo";
  r.lighting = "zone_visual_style sunandsky shader_parameters visuallook shader_parameters_car_materials render_param_car_lighting light_flares_cg render_materials", r.police = "pursuitlevels heat cost_to_state";
  r.newCars = {"AST_VANTAGEV12", "AUD_S3", "BMW_E26PROCAR", "BMW_M2", "BMW_X6M", "CHE_COBALTSS", "E36", "FOR_MUS_GT_03", "HEN_VEN_GT", "LAM_DIA_SV_95", "LAN_DEL_INT", "LEX_IS300", "LEX_LFA", "MAZ_RX7_FC", "MER_G63AMG",
               "MIT_ECL_GT_06", "MX5", "NSX", "PON_GTO_05", "POR_911_TUS_05", "S2000", "SEAT_LEONCUPRA", "SUB_BRZ", "SUB_WRX_STI_06", "LAM_GAL_SUP_08"};
  Made m = MakeTables(x, s.db, x, names, r);
  Say(log, m);
  for (const char* g : {"shared", "lighting", "handling", "camera", "police", "rivals", "audio", "sounds", "cars"}) out->Add(std::string("uce.") + g, m.tables[g]);
  AddShop(m, out);
}

}  // namespace modbuild
