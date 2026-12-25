// The overhauls, Director's Cut and Project Reformed (mods.h). They change values of the
// game's attribute databases (VPAK files: ATTRIBUTES.BIN, CARS_VAULT.BIN, FE_ATTRIB.BIN,
// GAMEPLAY.BIN) after the game has read one and before it uses it. Values are found by
// class, record and field name, so a change for something a database doesn't have is left out.
#include "mods.h"
#include "colour_tables.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>

#include "mods_live.h"
#include "rt.h"

namespace {

using namespace moddb;

// The player's choice: tables, texts.
struct Label {
  uint32_t label, at;  // (the label's hash)
};
struct Choice {
  std::vector<Table> tables;
  std::vector<Label> texts;  // by label
  std::shared_ptr<const std::vector<uint8_t>> textData;
};
std::shared_ptr<const Choice> g_now;  // null: no overhaul
std::shared_ptr<const Choice> Now() { return std::atomic_load(&g_now); }
std::unordered_map<uint32_t, uint32_t> g_room;  // class -> records that a choice may add

// The disc's own files, for another choice while the game runs. Held while a file is changed or a choice applied.
std::mutex g_mu;
std::map<std::string, std::vector<uint8_t>> g_files;
constexpr const char* kGameplay = "gameplay";
struct FileVault {  // an entry of the file's header, which is little-endian until the game swaps it
  uint32_t binSize, vltSize, bin, vlt;
};
struct EventRoom {
  FileVault at;
  uint32_t objects;
};
std::vector<EventRoom> g_events;  // of each vault in the gameplay file, as the game started

// ---- the files the game loads ----

FileVault ReadEntry(const uint8_t* file, uint32_t i) {
  const uint8_t* e = file + 16 + i * 20;
  return {Le32(e + 4), Le32(e + 8), Le32(e + 12), Le32(e + 16)};
}
const char* VaultName(const uint8_t* file, uint32_t i) {
  return reinterpret_cast<const char*>(file + Le32(file + 8) + Le32(file + 16 + i * 20));
}

void Report(const char* file, const std::vector<Table>& tables, const std::vector<Counts>& counts) {
  for (size_t i = 0; i < tables.size(); i++) {
    const Counts& c = counts[i];
    if (c.values || c.missed || c.nodes || c.nodesMissed)
      PS_LOG("mods", "%s: %s: %u values (%u not there), %u records (%u not there)", file, tables[i].name.c_str(), c.values,
             c.missed, c.nodes, c.nodesMissed);
  }
}

// PS_MODS_DUMP=<folder>: the databases as changed, for tests.
void Dump(const char* name, const std::vector<uint8_t>& data) {
  static const char* dir = getenv("PS_MODS_DUMP");
  if (!dir) return;
  if (FILE* f = fopen((std::string(dir) + "/" + name + ".BIN").c_str(), "wb")) {
    fwrite(data.data(), 1, data.size(), f);
    fclose(f);
  }
}

// The career's events come and go, each into room of the size it had as the game started: a little more than that, so that
// one from another choice fits (at most 552, 512 and 360 bytes more in all three overhauls' choices; the career's list of
// races 2680, 6816 and 7488).
struct Room {
  uint32_t bin, vlt, objects;
};
Room RoomFor(const char* vault) {
  if (!strcmp(vault, "gpcore")) return {0, 0, 0};  // (always there)
  if (!strcmp(vault, "race_bin_career")) return {3072, 7168, 8192};
  return {640, 640, 512};
}

bool Changed(const uint8_t* file, uint32_t i, const std::vector<Table>& tables, Vault* vault, std::vector<Counts>* counts) {
  const FileVault v = ReadEntry(file, i);
  vault->name = NameHash(VaultName(file, i));
  if (!vault->Read(file + v.bin, v.binSize, file + v.vlt, v.vltSize)) return false;
  Counts none;
  for (size_t m = 0; m < tables.size(); m++) vault->Apply(tables[m], counts ? (*counts)[m] : none);
  return true;
}

// The database file with every vault in it changed (`only`: just that one); empty if nothing is.
std::vector<uint8_t> Rebuild(const uint8_t* file, uint32_t only, const char* name, const std::vector<Table>& tables) {
  const uint32_t n = Le32(file + 4);
  const bool events = only == kNone;
  if (events) g_events.assign(n, EventRoom{});
  uint32_t first = kNone, changed = 0;
  for (uint32_t i = 0; i < n; i++) first = std::min(first, ReadEntry(file, i).bin);
  std::vector<uint8_t> out(file, file + first);
  std::vector<Counts> counts(tables.size());
  for (uint32_t i = 0; i < n; i++) {
    const FileVault v = ReadEntry(file, i);
    Vault vault;
    const uint8_t *bin = file + v.bin, *vlt = file + v.vlt;
    uint32_t binSize = v.binSize, vltSize = v.vltSize;
    if (events || only == i) {
      if (Changed(file, i, tables, &vault, &counts)) {
        const Room room = RoomFor(VaultName(file, i));
        if (events) g_events[i].objects = vault.ObjectBytes() + room.objects;
        if (!events || !room.bin) vault.MakeChangeable(g_room);
        if (vault.restructured()) vault.Build();
        if (events && room.bin)
          vault.Pad(AlignUp(uint32_t(vault.bin().size()) + room.bin, 128), AlignUp(uint32_t(vault.vlt().size()) + room.vlt, 128));
        bin = vault.bin().data(), binSize = uint32_t(vault.bin().size());
        vlt = vault.vlt().data(), vltSize = uint32_t(vault.vlt().size());
        changed++;
      } else {
        PS_LOG("mods", "%s: vault %s not read; left as it is", name, VaultName(file, i));
      }
    }
    auto put = [&](const uint8_t* p, uint32_t size) {
      out.resize(AlignUp(uint32_t(out.size()), 128));
      const uint32_t at = uint32_t(out.size());
      out.insert(out.end(), p, p + size);
      return at;
    };
    const uint32_t b = put(bin, binSize), t = put(vlt, vltSize);
    uint8_t* e = &out[16 + i * 20];
    PutLe32(e + 4, binSize), PutLe32(e + 8, vltSize), PutLe32(e + 12, b), PutLe32(e + 16, t);
    if (events) g_events[i].at = {binSize, vltSize, b, t};
  }
  out.resize(AlignUp(uint32_t(out.size()), 2048));
  Report(name, tables, counts);
  if (!changed) return {};
  PS_LOG("mods", "%s: %zu KiB", name, out.size() >> 10);
  Dump(name, out);
  return out;
}

uint32_t FileSize(const uint8_t* file) {
  uint32_t end = 0;
  for (uint32_t i = 0, n = Le32(file + 4); i < n; i++) {
    const FileVault v = ReadEntry(file, i);
    end = std::max({end, v.bin + v.binSize, v.vlt + v.vltSize});
  }
  return end;
}

uint32_t ToGuest(const std::vector<uint8_t>& data) {
  const uint32_t at = rt::Alloc(rt::Region::Virtual, uint32_t(data.size()));
  if (at) memcpy(rt::Host(at), data.data(), data.size());
  else PS_LOG("mods", "no memory for %zu KiB", data.size() >> 10);
  return at;
}

uint32_t g_gameplay = 0;        // the changed gameplay file, in guest memory
uint32_t g_gameplayObject = 0;  // the game's object of it: +8 how many vaults, +12 their list (76 bytes each)

// ---- texts ----

struct Texts {
  std::shared_ptr<const std::vector<uint8_t>> data;
  uint32_t at = 0;  // in guest memory
};
std::vector<Texts> g_texts;  // (kept: the game may still show one of an earlier choice)
std::mutex g_textMu;

const Label* FindText(const Choice& c, uint32_t label) {
  auto t = std::lower_bound(c.texts.begin(), c.texts.end(), label, [](const Label& x, uint32_t l) { return x.label < l; });
  return t != c.texts.end() && t->label == label ? &*t : nullptr;
}

}  // namespace

namespace rt {

static std::vector<std::pair<uint32_t, uint32_t>> g_shop;
const std::vector<std::pair<uint32_t, uint32_t>>& ModShop() { return g_shop; }

static bool g_reformed = false;
bool ModsAreOn() { return Now() != nullptr; }
bool ReformedIsOn() { return g_reformed; }
uint32_t RecordHash(const char* name) { return NameHash(name); }

// The choice's tables and texts; null if they can't be read. `boot`: also what stays as it is until the game ends.
static std::shared_ptr<const Choice> Load(const ModChoice& c, const std::string& path, bool boot) {
  auto out = std::make_shared<Choice>();
  const bool cut = c.overhaul == Overhaul::DirectorsCut, reformed = c.overhaul == Overhaul::Reformed;
  const std::string mod = cut ? "dc." : reformed ? "reformed." : "uce.";
  DataFile file(path);
  bool ok = !boot || (file.Read("fields", g_fields) && file.Read("classes", g_classes));
  std::map<uint32_t, std::string> texts;
  auto add = [&](const char* part, bool on) {
    if (!on || !ok) return;
    Table t{mod + part, {}};
    ok = file.Read(t.name, t.words);
    out->tables.push_back(std::move(t));
    std::vector<uint8_t> d;  // count, then label and place of each text, then the texts
    if (!file.Read(mod + "texts." + part, d) || d.size() < 4) return;
    for (uint32_t i = 0, n = Le32(d.data()); i < n; i++)
      texts[Le32(&d[4 + i * 8])] = reinterpret_cast<const char*>(&d[Le32(&d[8 + i * 8])]);
  };
  // (new records that several parts point to: without them a car of the rivals' has no tuning)
  if (!cut) add("shared", c.lighting || c.handling || c.camera || c.police || c.rivals || c.cars);
  add("lighting", c.lighting), add("handling", c.handling), add("camera", c.camera), add("police", c.police);
  add("rivals", c.rivals);
  if (cut) add("speed", c.rivalSpeed), add("sounds", c.sounds);
  else add("audio", c.cars || c.engineSounds), add("sounds", c.engineSounds), add("cars", c.cars);
  // Reformed's choices go on top of its parts (the fields of view after the camera, which has some too).
  auto choose = [&](const std::string& name, bool on) {
    if (reformed && on && !name.empty() && file.Has(mod + name)) add(name.c_str(), true);
  };
  choose(c.handlingMode, c.handling), choose(c.difficulty, c.rivals), choose(c.look, c.lighting);
  choose(c.view, c.camera), choose(c.closeFov, c.camera), choose(c.farFov, c.camera);
  choose(c.copDesign, c.police), choose(c.nitrous, true), choose(c.route, true);
  for (const std::string& x : c.extras) choose(x, true);
  if (std::vector<uint32_t> d; boot && c.cars && file.Has("shop") && file.Read("shop", d))
    for (size_t i = 0; i + 1 < d.size(); i += 2) g_shop.push_back({d[i], d[i + 1]});
  if (!ok) {
    PS_LOG("mods", "can't read %s", path.c_str());
    return nullptr;
  }
  auto data = std::make_shared<std::vector<uint8_t>>();
  for (const auto& [label, text] : texts) {
    out->texts.push_back({label, uint32_t(data->size())});
    data->insert(data->end(), text.c_str(), text.c_str() + text.size() + 1);
  }
  out->textData = data;
  std::string on;
  for (const Table& t : out->tables) on += (on.empty() ? "" : ", ") + t.name;
  PS_LOG("mods", "on: %s; %zu texts", on.c_str(), out->texts.size());
  if (!boot) return out;
  // How many records any of the mod's parts adds to each class.
  g_room.clear();
  for (const std::string& name : file.Names()) {
    Table t{name, {}};
    if (name.rfind(mod, 0) || name.rfind(mod + "texts.", 0) == 0 || !file.Read(name, t.words)) continue;
    Vault::Walk(t, [](const uint32_t* w) {
      if (w[0] >> 24 == kNew || w[0] >> 24 == kCopy) g_room[w[1]]++;
    });
  }
  return out;
}

// ---- another choice while the game runs ----

namespace {
constexpr uint32_t kVaultBytes = 76;

struct Pending {
  std::shared_ptr<const Choice> choice;
  struct Part {
    std::string name;
    bool stays;
    uint32_t event;  // of the gameplay file, kNone: another one
    std::vector<Change> changes;
  };
  std::vector<Part> parts;
  struct Event {
    uint32_t index;
    std::vector<uint8_t> bin, vlt;
  };
  std::vector<Event> events;
  bool pictures = false, colourTables = false;
  uint32_t left = 0;
  double ms = 0;
};
std::mutex g_changeMu;
std::condition_variable g_changed;
struct Wanted {
  ModChoice choice;
  std::string dataFile;
  TexturePacks packs;
  bool colourTables;
};
std::optional<Wanted> g_wanted;
ModChoice g_booted;  // as the game started
std::unique_ptr<Pending> g_pending;
std::atomic<bool> g_ready{false};  // g_pending is there
bool g_working = false, g_stop = false;
std::thread g_worker;

std::unique_ptr<Pending> Prepare(const ModChoice& c, const std::string& path) {
  const auto start = std::chrono::steady_clock::now();
  auto p = std::make_unique<Pending>();
  p->choice = Load(c, path, false);
  const auto now = Now();
  if (!p->choice || !now) return nullptr;
  std::lock_guard<std::mutex> l(g_mu);
  for (const auto& [name, data] : g_files) {
    const uint8_t* file = data.data();
    const bool gameplay = name == kGameplay;
    for (uint32_t i = 0, n = Le32(file + 4); i < n; i++) {
      if (!gameplay && name != VaultName(file, i)) continue;
      Vault a, b;
      if (!Changed(file, i, now->tables, &a, nullptr) || !Changed(file, i, p->choice->tables, &b, nullptr)) continue;
      Pending::Part part{gameplay ? VaultName(file, i) : name, true, gameplay ? i : kNone, {}};
      Compare(a, b, &part.changes);
      if (part.changes.empty()) continue;
      if (gameplay && RoomFor(part.name.c_str()).bin) {  // an event: the next time it is loaded, all of it is right
        part.stays = false;
        if (b.restructured()) b.Build();
        const EventRoom& room = g_events[i];
        if (b.bin().size() <= room.at.binSize && b.vlt().size() <= room.at.vltSize && b.ObjectBytes() <= room.objects)
          b.Pad(room.at.binSize, room.at.vltSize), p->events.push_back({i, b.bin(), b.vlt()});
        else
          p->left++;
      }
      part.stays = part.stays && name != "frontend";  // (the garage's: read again at each visit)
      p->parts.push_back(std::move(part));
    }
  }
  p->ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  return p;
}

void Work() {
  std::unique_lock<std::mutex> l(g_changeMu);
  while (g_wanted && !g_stop) {
    const Wanted w = *std::exchange(g_wanted, std::nullopt);
    l.unlock();
    auto p = Prepare(w.choice, w.dataFile);
    if (p) {
      p->colourTables = w.colourTables;
      if ((p->pictures = OtherPictures(w.packs))) ReadPictures(w.packs);
    }
    l.lock();
    if (g_stop || !p) continue;
    g_pending = std::move(p), g_ready = true;
    g_changed.wait(l, [] { return !g_pending || g_stop; });  // (the next one builds on it)
  }
  g_working = false;
}

void ForgetChanges() {
  {
    std::lock_guard<std::mutex> l(g_changeMu);
    g_stop = true, g_wanted.reset();
  }
  g_changed.notify_all();
  if (g_worker.joinable()) g_worker.join();
  g_pending.reset(), g_ready = false, g_stop = g_working = false;
}

void Check(PPCContext& ctx, uint8_t* base) {
  static const char* how = getenv("PS_MODS_CHECK");
  if (!how) return;
  PS_LOG("mods", "check: pictures: %s", PicturesShown().c_str());
  const auto now = Now();
  for (const auto& [name, data] : g_files)
    for (uint32_t i = 0, n = Le32(data.data() + 4); i < n; i++) {
      const bool gameplay = name == kGameplay;
      if (strcmp(VaultName(data.data(), i), gameplay ? "gpcore" : name.c_str())) continue;
      Vault v;
      if (Changed(data.data(), i, now->tables, &v, nullptr)) CheckLive(ctx, base, v, name.c_str(), atoi(how) > 1);
    }
}
}  // namespace

void ChangeMods(ModChoice c, const std::string& path, const TexturePacks& packs, bool colourTables) {
  std::lock_guard<std::mutex> l(g_changeMu);
  if (!Now() || c.overhaul != g_booted.overhaul) return;
  // These have files or objects of the game's own that it only makes as it starts.
  c.cars = g_booted.cars, c.engineSounds = g_booted.engineSounds;
  if (c.overhaul == Overhaul::Reformed) c.rivals = g_booted.rivals;
  auto countdown = [](const std::string& x) { return x == "x.nocountdown"; };
  std::erase_if(c.extras, countdown);
  if (std::any_of(g_booted.extras.begin(), g_booted.extras.end(), countdown)) c.extras.push_back("x.nocountdown");
  g_wanted = {c, path, packs, colourTables};
  if (g_working) return;
  g_working = true;
  if (g_worker.joinable()) g_worker.join();
  g_worker = std::thread(Work);
}

void ModsFrame(PPCContext& ctx, uint8_t* base) {
  static const char* once = getenv("PS_MODS_CHECK_AT");  // (a frame's number: checked then too)
  static int frame = 0, checkAt = 0;  // (and a while after a change)
  frame++;
  if (once && (frame == atoi(once) || frame == checkAt)) {
    std::lock_guard<std::mutex> l(g_mu);
    if (Now()) Check(ctx, base);
  }
  PicturesFrame();
  if (!g_ready.exchange(false)) return;
  std::unique_ptr<Pending> p;
  {
    std::lock_guard<std::mutex> l(g_changeMu);
    if (!(p = std::move(g_pending))) return;
  }
  const auto start = std::chrono::steady_clock::now();
  LiveCounts all;
  std::vector<Name> changed;
  uint32_t events = 0;
  {
    std::lock_guard<std::mutex> l(g_mu);
    for (Pending::Part& part : p->parts) {
      uint32_t vault = 0;
      if (part.event != kNone) {
        const uint32_t v = g_gameplayObject ? rt::Ld32(g_gameplayObject + 12) + part.event * kVaultBytes : 0;
        if (!v || !(vault = rt::Ld32(v))) continue;  // (an event that isn't loaded)
      }
      LiveCounts c;
      for (const Change& change : part.changes) {
        const RecordImage& r = change.is ? change.after : change.before;
        changed.push_back({r.cls, r.key});
      }
      ApplyLive(ctx, base, part.changes, part.stays, vault, &c);
      PS_LOG("mods", "changed in %s: %u values, %u fields, %u records%s", part.name.c_str(), c.values, c.fields, c.records,
             c.left ? (", " + std::to_string(c.left) + (part.stays ? " not possible" : " when it is loaded again")).c_str() : "");
      all.values += c.values, all.fields += c.fields, all.records += c.records;
    }
    for (const Pending::Event& e : p->events) {
      const FileVault& at = g_events[e.index].at;
      memcpy(rt::Host(g_gameplay + at.bin), e.bin.data(), e.bin.size());
      memcpy(rt::Host(g_gameplay + at.vlt), e.vlt.data(), e.vlt.size());
      events++;
    }
    std::atomic_store(&g_now, p->choice);
    RemakeCars(ctx, base);
    RemakeEffects(ctx, base, changed);
    ChangeColourTables(p->colourTables);
    if (p->pictures) PS_LOG("mods", "%u pictures changed", ShowPictures());
    PS_LOG("mods", "changed while the game runs: %u values, %u fields, %u records, %u events%s; %.0f ms ready, %.1f ms in the frame, %u KiB",
           all.values, all.fields, all.records, events, p->left ? (", " + std::to_string(p->left) + " events have no room").c_str() : "", p->ms,
           std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), LiveMemory() >> 10);
    Check(ctx, base);
    checkAt = frame + 90;
  }
  g_changed.notify_all();
}

void SetMods(const ModChoice& c, const std::string& path) {
  g_reformed = c.overhaul == Overhaul::Reformed;
  g_booted = c;
  std::lock_guard<std::mutex> l(g_mu);
  std::atomic_store(&g_now, std::shared_ptr<const Choice>());
  g_shop.clear(), g_files.clear(), g_texts.clear();  // (the last session's guest memory is gone)
  g_gameplay = g_gameplayObject = 0;
  ForgetLive(), ForgetChanges(), ForgetCars(), ForgetEffects();
  if (c.overhaul != Overhaul::Off) std::atomic_store(&g_now, Load(c, path, true));
}

}  // namespace rt

// Registers a database (r3 the file, r4 its name, r8: the game makes a copy of it).
PPC_FUNC_IMPL(__imp__sub_82627CE8);
PPC_FUNC(sub_82627CE8) {
  const uint8_t* file = rt::Host(ctx.r3.u32);
  const auto now = Now();
  if (!now || memcmp(file, "VPAK", 4)) return __imp__sub_82627CE8(ctx, base);
  const char* name = reinterpret_cast<const char*>(rt::Host(ctx.r4.u32));
  const auto start = std::chrono::steady_clock::now();
  uint32_t mine = 0;
  for (uint32_t i = 0, n = Le32(file + 4); i < n; i++) {
    if (strcmp(VaultName(file, i), name)) continue;
    std::lock_guard<std::mutex> l(g_mu);
    const std::vector<uint8_t> changed = Rebuild(file, i, name, now->tables);
    if (!changed.empty()) mine = ToGuest(changed);
    if (mine) g_files[name].assign(file, file + FileSize(file));
    break;
  }
  if (!mine) return __imp__sub_82627CE8(ctx, base);
  PS_LOG("mods", "%s: %.0f ms", name, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
  const bool copied = ctx.r8.u8 != 0;
  ctx.r3.u64 = mine;
  __imp__sub_82627CE8(ctx, base);
  if (copied) rt::Free(mine);
}

// The gameplay file (the career's events, a vault each): sub_8251A808 loads it (r3 its object,
// the file at +20), sub_8250F508 is the first to use it there.
static thread_local uint32_t t_loading = 0;
PPC_FUNC_IMPL(__imp__sub_8251A808);
PPC_FUNC(sub_8251A808) {
  t_loading = ctx.r3.u32;
  const uint32_t object = ctx.r3.u32;
  __imp__sub_8251A808(ctx, base);
  t_loading = 0;
  if (!g_gameplay) return;
  // Room for what an event's records become (the game has just measured it: +36 of each vault).
  g_gameplayObject = object;
  for (uint32_t i = 0, n = rt::Ld32(object + 8), v = rt::Ld32(object + 12); i < n; i++, v += rt::kVaultBytes)
    if (rt::Ld32(v + 36)) rt::St32(v + 36, rt::Ld32(v + 36) + RoomFor(reinterpret_cast<const char*>(rt::Host(rt::Ld32(v + 4)))).objects);
}
PPC_FUNC_IMPL(__imp__sub_8250F508);
PPC_FUNC(sub_8250F508) {
  const uint8_t* file = rt::Host(ctx.r3.u32);
  const auto now = Now();
  if (const uint32_t object = t_loading; object && now && !memcmp(file, "VPAK", 4)) {
    t_loading = 0, g_gameplay = 0;
    std::lock_guard<std::mutex> l(g_mu);
    const std::vector<uint8_t> changed = Rebuild(file, kNone, kGameplay, now->tables);
    if (const uint32_t mine = changed.empty() ? 0 : ToGuest(changed)) {
      g_files[kGameplay].assign(file, file + FileSize(file));
      g_gameplay = mine;
      ctx.r3.u64 = mine;
      rt::St32(object + 20, mine);
    }
  }
  __imp__sub_8250F508(ctx, base);
}
// An event's vault (r4) is read from the disc again when it starts, into r5 (data) and r6
// (records), at the places the file's header gave: with a changed file, from that.
PPC_FUNC_IMPL(__imp__sub_8251FF60);
PPC_FUNC(sub_8251FF60) {
  const uint32_t v = ctx.r4.u32;
  if (!g_gameplay) return __imp__sub_8251FF60(ctx, base);
  std::lock_guard<std::mutex> l(g_mu);
  memcpy(rt::Host(ctx.r5.u32), rt::Host(g_gameplay + rt::Ld32(v + 16)), rt::Ld32(v + 20));
  memcpy(rt::Host(ctx.r6.u32), rt::Host(g_gameplay + rt::Ld32(v + 24)), rt::Ld32(v + 28));
  PS_LOG("mods", "event vault %s from the changed file", reinterpret_cast<const char*>(rt::Host(rt::Ld32(v + 4))));
}

// The text of a label (r3 its hash).
PPC_FUNC_IMPL(__imp__sub_8241C880);
PPC_FUNC(sub_8241C880) {
  const auto now = Now();
  const Label* t = now ? FindText(*now, ctx.r3.u32) : nullptr;
  if (!t) return __imp__sub_8241C880(ctx, base);
  std::lock_guard<std::mutex> l(g_textMu);
  auto in = std::find_if(g_texts.begin(), g_texts.end(), [&](const Texts& x) { return x.data == now->textData; });
  if (in == g_texts.end()) {  // (most options have no texts of their own: the same ones as another choice's)
    in = std::find_if(g_texts.begin(), g_texts.end(), [&](const Texts& x) { return *x.data == *now->textData; });
    g_texts.push_back({now->textData, in != g_texts.end() ? in->at : ToGuest(*now->textData)});
    in = std::prev(g_texts.end());
  }
  if (!in->at) return __imp__sub_8241C880(ctx, base);
  ctx.r3.u64 = in->at + t->at;
}
