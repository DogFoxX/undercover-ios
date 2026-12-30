// ProStreet handling: ProStreet's own chassis, steering, tyres and engine (its recompiled routines, renamed ps_*) in
// place of the game's, for the player's car, rivals' and the police's.
//
// ProStreet's objects are made in guest memory beside Undercover's own ChassisHuman and EngineRacer. Those stay what the
// game holds; the tables of functions they are used through are changed for ones that lead to ProStreet's object. What
// ProStreet's code asks of its game (rigid body, input, player, attributes, roads) is answered here, from Undercover's.
#include "../prostreet.h"

#include <cstdint>

#include "../rt.h"

#if __has_include("ps_code.h")  // (made by tools/gen_prostreet.py; without it the app has no ProStreet handling)
#include "ps_code.h"
#include "ps_glue.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "../guest_build.h"
#include "../mods.h"

namespace ps {
using rt::Ld16;
using rt::Ld32;
using rt::Ld8;
using rt::St16;
using rt::St32;
using rt::St8;
constexpr uint32_t kDelta = 0x0E000000;  // ProStreet's image is at 90000000 here
constexpr uint32_t At(uint32_t a) { return a + kDelta; }
static float LdF(uint32_t a) { uint32_t v = Ld32(a); float f; memcpy(&f, &v, 4); return f; }
static void StF(uint32_t a, float f) { uint32_t v; memcpy(&v, &f, 4); St32(a, v); }
static void Copy(uint32_t to, uint32_t from, int words) { for (int i = 0; i < words; ++i) St32(to + 4 * i, Ld32(from + 4 * i)); }

static bool g_on = false, g_trace = false;
static const bool g_flatTracks = getenv("PS_PS_BUMPS") && !atoi(getenv("PS_PS_BUMPS"));  // desktop: 0 = suspension and tipping as in ProStreet
static std::string g_path;  // prostreet.dat
static std::string g_mod;   // whose values the cars have: "" ProStreet's own, or a part of that file by name ("noob", "noob-fast", "sharp")
static std::atomic<int> g_aids{7};  // of the player's car: 1 anti-lock brakes, 2 stability control, 4 traction control
static std::atomic<int> g_rivals{0};  // Noob's AI Difficulty: 0 as the game has them, 1 hard, 2 extreme
static std::atomic<bool> g_gameGrip{false}, g_hardDamage{false};

// ---- Memory ----
// One block of guest memory for all of it; freed pieces are kept by size.
struct Heap {
  uint32_t at = 0, end = 0;
  std::map<uint32_t, std::vector<uint32_t>> free;
  std::mutex mu;
};
static Heap g_heap;
static uint32_t Take(uint32_t size) {
  size = (size + 31) & ~15u;
  std::lock_guard l(g_heap.mu);
  auto& f = g_heap.free[size];
  uint32_t a;
  if (!f.empty()) a = f.back(), f.pop_back();
  else {
    if (g_heap.at + size > g_heap.end) {
      const uint32_t chunk = std::max(size, 0x80000u);
      g_heap.at = rt::Alloc(rt::Region::System, chunk), g_heap.end = g_heap.at + chunk;
      if (!g_heap.at) { g_heap.end = 0; return 0; }
    }
    a = g_heap.at, g_heap.at += size;
  }
  memset(rt::Host(a), 0, size);
  St32(a, size);
  return a + 16;
}
static void Give(uint32_t a) {
  if (!a) return;
  std::lock_guard l(g_heap.mu);
  g_heap.free[Ld32(a - 16)].push_back(a - 16);
}

// ---- ProStreet's attributes ----
struct Field { uint32_t count, size, data, node; };
struct Record {
  uint32_t cls, key, handle, layout, layoutSize;
  std::string name;
  std::vector<uint32_t> curves;  // where its layout has one
  std::map<uint32_t, Field> fields;
};
static std::vector<Record*> g_records;
static std::map<uint32_t, Record*> g_byHandle;
static std::map<std::pair<uint32_t, uint32_t>, Record*> g_byKey;
static std::mutex g_attributes;
constexpr uint32_t kVehicle = 0xCA832D18, kDefault = 0xEEC2271A;
static uint32_t g_surfaceClass;
static std::map<uint32_t, uint32_t> g_steeringFixed;  // a table's name -> the handle of its record as the Steering Input Fix has it
static std::atomic<bool> g_steeringFix{false};

static void MakeHandle(Record* r) {  // what the game's code reads of a collection itself
  r->handle = Take(64);
  St16(r->handle + 8, 0x4000);
  St32(r->handle + 16, r->key);
  St32(r->handle + 24, r->layout);
  for (auto& [key, f] : r->fields) {
    f.node = Take(16);
    St32(f.node, key), St32(f.node + 4, f.data - 8), St8(f.node + 11, 0x82);
    St16(f.data - 8, uint16_t(f.count)), St16(f.data - 6, uint16_t(f.count)), St16(f.data - 4, uint16_t(f.size));
  }
}
// Jammygamer's Steering Input Fix, a script for ProStreet's tables, as ../prostreet-ios applies it: the stick's way to the
// wheels is an even line in each kind of race, and how fast they turn doesn't hang on the stick's speed or place.
// (Its other three tables aren't read by any routine of ProStreet's.) A table: count at +2, up to 100 numbers from +8.
constexpr uint32_t kTables = 0xE1800567;
static void MakeSteeringFix() {
  static constexpr struct { uint32_t table; bool line; } kFixed[] = {
      {0x0986B59F, true},  {0x2C62FDCF, true},  {0xBBDAC07B, true}, {0x379B7231, true},  // steering_input_remap: _table, _drift_table, _speed_challenge; physics_equipments
      {0x9E236477, false}, {0xFDA2CB68, false}};                                         // steering_input, steering_input_speed_table
  for (auto [table, line] : kFixed) {
    const auto it = g_byKey.find({kTables, table});
    if (it == g_byKey.end() || it->second->layoutSize < 416) { PS_LOG("mods", "ProStreet: no table %08X for the Steering Input Fix", table); continue; }
    auto* r = new Record();
    r->cls = kTables, r->key = table, r->layoutSize = it->second->layoutSize;
    r->layout = Take(r->layoutSize + 256);
    Copy(r->layout, it->second->layout, r->layoutSize / 4);
    const int count = line ? 100 : 1;
    St16(r->layout + 2, uint16_t(count));
    for (int i = 0; i < count; ++i) StF(r->layout + 8 + 4 * i, i == count - 1 ? 1.f : float(i * 101 / 10000.0));
    MakeHandle(r);
    g_records.push_back(r), g_byHandle[r->handle] = r, g_steeringFixed[table] = r->handle;
  }
}
static size_t LoadCars(const std::string& d, size_t p) {  // -> where what comes after them starts
  auto U = [&] { uint32_t v; memcpy(&v, &d[p], 4); p += 4; return v; };
  const uint32_t count = U(), blobSize = U();
  const uint32_t blob = Take(blobSize);
  memcpy(rt::Host(blob), &d[p], blobSize), p += (blobSize + 3) & ~3u;
  for (uint32_t i = 0; i < count; ++i) {
    auto* r = new Record();
    r->cls = U(), r->key = U(), r->layoutSize = U();
    const uint32_t relocs = U(), fields = U(), name = U();
    r->name = d.substr(p, name), p += (name + 3) & ~3u;
    r->layout = Take(r->layoutSize + 256);
    memcpy(rt::Host(r->layout), &d[p], r->layoutSize), p += r->layoutSize;
    std::set<uint32_t> curves;
    for (uint32_t k = 0; k < relocs; ++k) {
      const uint32_t at = U(), to = U();
      St32(r->layout + at, blob + to);
    }
    for (uint32_t k = 0; k < fields; ++k) {
      const uint32_t key = U();
      Field f{};
      f.count = U(), f.size = U();
      const uint32_t rel = U();
      f.data = Take(f.count * f.size + 16) + 16;
      memcpy(rt::Host(f.data), &d[p], f.count * f.size), p += (f.count * f.size + 3) & ~3u;
      for (uint32_t q = 0; q < rel; ++q) {
        const uint32_t at = U(), to = U();
        St32(f.data + at, blob + to);
      }
      r->fields[key] = f;
    }
    MakeHandle(r);
    g_records.push_back(r), g_byHandle[r->handle] = r;
    if (r->cls == kVehicle) g_byKey[{kVehicle, rt::RecordHash(r->name.c_str())}] = r;
    else g_byKey[{r->cls, r->key}] = r;
  }
  return p;
}
static Record* ByHandle(uint32_t h) {
  std::lock_guard l(g_attributes);
  auto it = g_byHandle.find(h);
  return it == g_byHandle.end() ? nullptr : it->second;
}
static uint32_t Collection(uint32_t cls, uint32_t key) {
  std::lock_guard l(g_attributes);
  if (cls == kTables && g_steeringFix.load(std::memory_order_relaxed))
    if (auto f = g_steeringFixed.find(key); f != g_steeringFixed.end()) return f->second;
  auto it = g_byKey.find({cls, key});
  if (it == g_byKey.end() && cls != g_surfaceClass && cls != g_surfaceClass + 1) {
    static std::set<std::pair<uint32_t, uint32_t>> said;
    if (said.insert({cls, key}).second) PS_LOG("mods", "ProStreet: no record %08X of %08X", key, cls);
  }
  if (it == g_byKey.end()) it = g_byKey.find({cls, kDefault});
  return it == g_byKey.end() ? 0 : it->second->handle;
}
static void Instance(uint32_t to, uint32_t handle) {  // {collection, layout, owner, flags}
  St32(to, handle), St32(to + 4, handle ? Ld32(handle + 24) : At(0x830A8D10)), St32(to + 8, 0), St32(to + 12, handle ? 1 : 0);
}

// ---- Cars ----
enum Driver { kHuman = 0, kCop = 2, kRival = 3 };
static bool Drives(uint32_t driver) { return driver == kHuman || driver == kRival || driver == kCop; }
enum Kind { kSimable, kRigidBody, kCollisionBody, kInput, kIVehicle, kHumanAI, kDamage, kTyreDamage, kPlayer, kWheelDevice, kDriver, kHelp, kOther, kCone, kKinds };
constexpr uint32_t kProxy = 0x7E000000;
struct Car {
  uint32_t block = 0;     // ours: O, the stand-ins and so on
  uint32_t vehicle = 0;   // Undercover's PVehicle
  uint32_t simable = 0;
  std::atomic<uint32_t> ucChassis{0}, ucEngine{0};
  uint32_t chassis = 0, engine = 0;  // ProStreet's
  uint32_t values = 0;    // the car's record (handle)
  Record* mixed = nullptr;
  std::string name;
  std::vector<uint32_t> taken;
  std::map<uint32_t, uint32_t> slipstreams;  // other cars (by the game's number of them) -> what is known of theirs: a node of ProStreet's map
  float height = 0, tipping = 0;  // of the centre of gravity (inches above the road); how far the car is tipping over: 0-1
  bool used = false;
};
static Car g_cars[32];
static std::mutex g_carsLock;
static thread_local Car* t_car;  // whose code is running
constexpr uint32_t kOwner = 0x40, kPveh = 0x100, kScratch = 0x140, kZeroNode = 0x200, kProxies = 0x400;

static Car* CarOf(uint32_t token) {
  for (Car& c : g_cars)
    if (c.used && c.block == token) return &c;
  return nullptr;
}
static uint32_t Proxy(Car* c, Kind k, uint32_t uc) {
  if (!uc) return 0;
  const uint32_t p = k == kSimable ? c->block + kOwner + 0x24 : c->block + kProxies + 16 * k;
  St32(p + 8, uc);
  return p;
}

// ---- Undercover's side ----
static uint32_t Uc(PPCContext& ctx, uint8_t* base, uint32_t object, int slot) {  // (other arguments as they are)
  ctx.r3.u64 = object;
  rt::FunctionSlot(base, Ld32(Ld32(object) + 4 * slot))(ctx, base);
  return ctx.r3.u32;
}
static uint32_t UcLook(PPCContext& ctx, uint8_t* base, uint32_t simable, uint32_t key) {
  ctx.r3.u64 = Ld32(simable + 4), ctx.r4.u64 = key;
  rt::FunctionSlot(base, 0x824F1668)(ctx, base);
  return ctx.r3.u32;
}

struct Lead { uint32_t draft, id, cone, body; Car* car; };  // another car, with its slipstream
static thread_local const Lead* t_lead;

// ---- What is asked of the stand-ins ----
static void Unknown(Kind k, int slot, uint64_t lr) {
  static std::mutex mu;
  static std::set<int> said;
  std::lock_guard l(mu);
  if (said.insert(k * 1000 + slot).second) PS_LOG("mods", "ProStreet: interface %d has no answer for its function %d (from %08llX)", int(k), slot, (unsigned long long)lr);
}
// ProStreet's functions of an interface -> Undercover's (-1: none)
static const int kInputMap[] = {-1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, -1, 19, 20, 21, 22, 23, 25, 29, 30};
static const int kVehicleMap[] = {-1, 1, 2, 3, 4, 5, 6, 7, 8, 9, -1, -1, -1, -1, 10, 11, 12, 13, 14, 15, 16, 17, 18, 20, 22, 24, 25, 26, 27, -1, 30, 31, 34, 35, 36, 37, 38, 39,
                                  40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, -1, 61, 63};
static const int kBodyMap[] = {-1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, -1, -1, -1, -1, 16, -1, 19, -1, -1, -1, 22, 23, 24, 25, 26, -1, -1, 29, 30, 31, -1, -1, -1, -1, -1, 32, 33, 34, 35, 36, 40, 39, 44, 45};

static void RigidBody(PPCContext& ctx, uint8_t* base, uint32_t uc, int slot, uint32_t self) {
  switch (slot) {
    case 13: case 14: case 15: {  // forward, right, up
      const uint32_t to = ctx.r4.u32;
      Copy(to, Uc(ctx, base, uc, slot), 3);
      return;
    }
    case 16: {
      const uint32_t to = ctx.r4.u32;
      Copy(to, Uc(ctx, base, uc, 16), 16);
      return;
    }
    case 18: {  // dimension (r3: where to, r4: the body)
      const uint32_t to = ctx.r3.u32;
      ctx.r4.u64 = to;
      Uc(ctx, base, uc, 19);
      ctx.r3.u64 = to;
      return;
    }
    case 21: {  // what it is on, for looking up roads
      const uint32_t cb = UcLook(ctx, base, t_car->simable, 0x821E31E0);
      if (cb) Uc(ctx, base, cb, 23);
      else ctx.r3.u64 = 0;
      return;
    }
  }
  const int to = slot < int(std::size(kBodyMap)) ? kBodyMap[slot] : -1;
  if (to < 0) { Unknown(kRigidBody, slot, ctx.lr); ctx.r3.u64 = 0, ctx.f1.f64 = 0; return; }
  Uc(ctx, base, uc, to);
}
static void CollisionBody(PPCContext& ctx, uint8_t* base, uint32_t uc, int slot, uint32_t self) {
  const uint32_t rb = [&] {
    const PPCContext saved = ctx;
    const uint32_t r = UcLook(ctx, base, t_car->simable, 0x821E2EB8);
    const auto f = ctx.fpscr;
    ctx = saved, ctx.fpscr = f;
    return r;
  }();
  if (!rb) { ctx.r3.u64 = 0, ctx.f1.f64 = 0; return; }
  auto Rb = [&](int s) { Uc(ctx, base, rb, s); };
  auto Cb = [&](int s) { Uc(ctx, base, uc, s); };
  const uint32_t scratch = t_car->block + kScratch;
  switch (slot) {
    case 1: return Rb(8);
    case 2: return Rb(9);
    case 3: return Rb(10);
    case 4: { const uint32_t to = ctx.r3.u32; ctx.r4.u64 = to; Rb(19); ctx.r3.u64 = to; return; }
    case 5: {
      const float k = 1.f - float(ctx.f1.f64);
      for (int s : {9, 10}) { Rb(s); const uint32_t v = ctx.r3.u32; for (int i = 0; i < 3; ++i) StF(scratch + 4 * i, LdF(v + 4 * i) * k); ctx.r4.u64 = scratch; Rb(s + 14); }
      return;
    }
    case 7: return Cb(4);
    case 13: return Cb(10);
    case 14: { const uint32_t v = ctx.r4.u32; Rb(46); ctx.r4.u64 = v; Rb(43); return; }  // centre of gravity
    case 15: return Rb(47);
    case 16: return Cb(11);
    case 17: return Cb(12);
    case 18: return Cb(13);
    case 19: return Cb(14);
    case 21: return;  // (works the centre of gravity out from the parts it is made of: set right after it)
    case 24: return Cb(16);
    case 25: return Cb(17);
    case 28: return Rb(48);
    case 29: ctx.r4.u64 = scratch + 32; Rb(49); ctx.r3.u64 = scratch + 32; return;
    case 30: { Cb(19); const uint32_t n = ctx.r3.u32; const float x = LdF(n), y = LdF(n + 4), z = LdF(n + 8); Rb(15); const uint32_t u = ctx.r3.u32; ctx.f1.f64 = x * LdF(u) + y * LdF(u + 4) + z * LdF(u + 8); return; }
    case 31: case 32: return Cb(18);
    case 33: return Cb(19);
    case 34: case 35: { const uint32_t v = ctx.r4.u32; Rb(slot + 3); Copy(ctx.r3.u32, v, 3); return; }
    case 36: return Rb(37);
    case 37: return Rb(38);
    case 38: return Cb(21);
    case 39: return Rb(13);
    case 40: return Rb(14);
    case 41: return Rb(15);
    case 42: return Rb(16);
  }
  Unknown(kCollisionBody, slot, ctx.lr);
  ctx.r3.u64 = 0, ctx.f1.f64 = 0;
}

// How dented the worst part of a car is: 0 not, 1 lightly, 2 badly. ProStreet takes its level of damage from its 25 body parts
// that way (its 821A2300), Undercover has 10 zones with the same three states, 3 bits each (IDamageable; 826DF0F0 sets them).
static int Dented(PPCContext& ctx, uint8_t* base, uint32_t simable) {
  const PPCContext saved = ctx;
  const uint32_t damageable = UcLook(ctx, base, simable, 0x821EDB80), zones = damageable ? Ld32(damageable + 72) : 0;
  const auto f = ctx.fpscr;
  ctx = saved, ctx.fpscr = f;
  int worst = 0;
  for (int i = 0; i < 30; i += 3) worst = std::max<int>(worst, zones >> i & 7);
  return std::min(worst, 2);
}
// What that does to its downforce (+8) and drag (+4): "physicsdamage". (The engine's share, +0, is never asked for by
// ProStreet's own program.) Noob's Hardcore is the class after it. Only with Noob's: a race day's repairs aren't here.
constexpr uint32_t kDamageLevels = 0x0DF2B3FE;
static float DamageShare(int level, uint32_t offset) {
  if (!level || g_mod.compare(0, 4, "noob")) return 1;
  const uint32_t h = Collection(kDamageLevels + (g_hardDamage.load(std::memory_order_relaxed) ? 1 : 0), rt::RecordHash(level == 2 ? "damage_level_2" : "damage_level_1"));
  const uint32_t layout = h ? Ld32(h + 24) : 0;
  return layout ? LdF(layout + offset) : 1;
}
static void AskProxy(PPCContext& ctx, uint8_t* base, uint32_t target) {
  const Kind k = Kind((target >> 16) & 0xFF);
  const int slot = (target & 0xFFFF) >> 2;
  // (a function that gives back a whole vector has the object in r4)
  const bool second = (k == kRigidBody && slot == 18) || (k == kCollisionBody && slot == 4);
  const uint32_t self = second ? ctx.r4.u32 : ctx.r3.u32, uc = Ld32(self + 8);
  auto Pass = [&](int to) {
    if (to < 0) { Unknown(k, slot, ctx.lr); ctx.r3.u64 = 0, ctx.f1.f64 = 0; return; }
    Uc(ctx, base, uc, to);
  };
  switch (k) {
    case kSimable:
      if (slot == 8) { ctx.r3.u64 = Proxy(t_car, kPlayer, Uc(ctx, base, uc, 8)); return; }
      if (slot == 9) return Pass(9);
      if (slot == 17) { ctx.r3.u64 = t_car->block + kPveh; return; }
      if (slot == 21) { ctx.r3.u64 = Proxy(t_car, kRigidBody, UcLook(ctx, base, t_car->simable, 0x821E2EB8)); return; }
      return Pass(-1);
    case kRigidBody: return RigidBody(ctx, base, uc, slot, self);
    case kCollisionBody: return CollisionBody(ctx, base, uc, slot, self);
    case kInput:
      return Pass(slot < int(std::size(kInputMap)) ? kInputMap[slot] : -1);
    case kIVehicle:
      if (slot == 68) return Pass(72);
      if (slot == 69) return Pass(73);
      if (slot == 71) return Pass(75);
      return Pass(slot < int(std::size(kVehicleMap)) ? kVehicleMap[slot] : -1);
    case kHumanAI: return Pass(slot == 1 ? 1 : -1);
    case kDamage: {  // how much a battered car's downforce (1) and drag (2) are changed: Undercover's own cars don't have that
      if (slot != 1 && slot != 2) return Pass(-1);
      ctx.f1.f64 = float(ctx.f1.f64 * DamageShare(Dented(ctx, base, t_car->simable), slot == 1 ? 8 : 4));
      return;
    }
    case kTyreDamage: return Pass(slot == 1 ? 1 : -1);
    case kPlayer:
      if (slot == 17) { ctx.r3.u64 = Proxy(t_car, kWheelDevice, Uc(ctx, base, uc, 17)); return; }
      return Pass(slot == 18 ? 18 : -1);
    case kWheelDevice: return Pass(slot == 3 || slot == 5 ? slot : -1);
    case kDriver:  // (a car far away, which its driver moves without the physics; the values are Undercover's own there)
      if (slot != 98) return Pass(-1);
      ctx.r4.u64 = t_car->ucChassis + 1152;
      return Pass(98);
    case kHelp:  // how much a computer's driver is helped to catch up, 0 to 1: Undercover's own
      if (slot != 1) return Pass(-1);
      ctx.f1.f64 = LdF(Uc(ctx, base, uc, 69) + 8);
      return;
    case kOther: {  // (the other car of a slipstream: how fast it goes, as a vector)
      if (slot != 26 || !t_lead) return Pass(-1);
      const uint32_t to = ctx.r4.u32;
      Copy(to, Uc(ctx, base, t_lead->body, 9), 3);
      return;
    }
    case kCone: ctx.r3.u64 = slot == 9 && t_lead ? t_lead->cone : 0; return;
    default: Unknown(k, slot, ctx.lr);
  }
}

// ---- Calls through ProStreet's tables ----
struct Named { uint32_t at; PPCFunc* f; };
static const Named kFunctions[] = {
#include "ps_map.inc"
};
static struct { uint32_t at; PPCFunc* f; } g_look[2048];
static PPCFunc* Look(uint32_t at) {
  for (uint32_t h = (at >> 2) * 2654435761u >> 21;; h = (h + 1) & 2047) {
    if (g_look[h].at == at) return g_look[h].f;
    if (!g_look[h].at) return nullptr;
  }
}
void Dispatch(PPCContext& __restrict ctx, uint8_t* base, uint32_t target) {
  if ((target & 0xFF000000) == kProxy) return AskProxy(ctx, base, target);
  if (PPCFunc* f = Look(target)) return f(ctx, base);
  static std::mutex mu;
  static std::set<uint32_t> said;
  {
    std::lock_guard l(mu);
    if (said.insert(target).second) PS_LOG("mods", "ProStreet: nothing at %08X (from %08llX)", target, (unsigned long long)ctx.lr);
  }
  ctx.r3.u64 = 0, ctx.f1.f64 = 0;
}

// ---- Undercover's calls into ProStreet's objects ----
struct Inside {  // while its code runs
  Car* before;
  explicit Inside(Car* c) : before(t_car) { t_car = c; }
  ~Inside() { t_car = before; }
};
static Car* Find(uint32_t object, bool engine) {
  for (Car& c : g_cars)
    if ((engine ? c.ucEngine : c.ucChassis).load(std::memory_order_acquire) == object) return &c;
  return nullptr;
}
static void Mechanics() {  // the kinds of parts a car is made of: the same names, the game's own hashes of them
  const uint32_t ai = Ld32(0x832D779C), body = Ld32(0x832D7778), chassis = Ld32(0x832D7888), engine = Ld32(0x832D762C), damage = Ld32(0x832D7840);
  St32(At(0x83096B80), engine), St32(At(0x83096C78), body), St32(At(0x83096C8C), ai), St32(At(0x83096CD0), damage);
  St32(At(0x83096D04), chassis), St32(At(0x83096B34), damage);
}
template <bool engine, int ucOffset, int psOffset, int psSlot, bool second = false>
void Forward(PPCContext& __restrict ctx, uint8_t* base) {
  PPCRegister& self = second ? ctx.r4 : ctx.r3;
  Car* c = Find(self.u32 - ucOffset, engine);
  if (!c) { ctx.r3.u64 = 0, ctx.f1.f64 = 0; return; }
  Inside in(c);
  const uint32_t object = (engine ? c->engine : c->chassis) + psOffset;
  self.u64 = object;
  Dispatch(ctx, base, Ld32(Ld32(object) + 4 * psSlot));
}
static void Nothing(PPCContext& __restrict ctx, uint8_t*) { ctx.r3.u64 = 0, ctx.f1.f64 = 0; }

static void WheelsBack(Car* c) {  // Undercover's own wheels, which the game reads the road from: as ProStreet's are now
  for (int i = 0; i < 4; ++i) {
    const uint32_t ps = c->chassis + 0x7E0 + 0xD0 * i, uc = c->ucChassis + 1824 + 224 * i;
    Copy(uc + 96, ps + 0x50, 3);
    Copy(uc + 112, ps + 0x60, 16);  // (not the surface after it: each game has its own)
    Copy(uc + 192, ps + 0xB0, 1), Copy(uc + 208, ps + 0xC0, 1);
  }
}
static void Trace(PPCContext& ctx, uint8_t* base, Car* c, float dt);
struct CarName { const char *name, *from; bool near_; };
static const CarName kCars[] = {
#include "ps_cars.inc"
};
static uint32_t Mix(PPCContext& ctx, uint8_t* base, Car* c);
// ProStreet's driving aids, as its own "King" grip style has them: anti-lock brakes 2, stability 1, traction 2. (The
// other styles' racing line and braking help follow a race track's line, which a city doesn't have.) Each can be turned
// off for the player's car; rivals and police cars keep them.
static void Aids(PPCContext& ctx, uint8_t* base, Car* c) {
  const int aids = Ld32(c->vehicle + 332) == kHuman ? g_aids.load(std::memory_order_relaxed) : 7;
  const PPCContext saved = ctx;
  auto Ps = [&](uint32_t object, int slot, uint32_t a) { ctx.r3.u64 = object, ctx.r4.u64 = a; Dispatch(ctx, base, Ld32(Ld32(object) + 4 * slot)); return ctx.r3.s32; };
  const struct { int get; int level; } kLevels[] = {{47, aids & 1 ? 2 : 0}, {50, aids & 2 ? 1 : 0}, {53, 0}, {56, 0}, {59, 0}, {62, 0}, {65, 0}, {68, 0}};
  for (auto [get, level] : kLevels)
    if (Ps(c->chassis + 0x50, get, 0) != level) Ps(c->chassis + 0x50, get + 1, level);
  const int traction = aids & 4 ? 2 : 0;
  if (c->engine && Ps(c->engine + 0x58, 25, 0) != traction) Ps(c->engine + 0x58, 26, traction);
  const auto fp = ctx.fpscr;
  ctx = saved, ctx.fpscr = fp;
}
// Slipstreams. Undercover still has ProStreet's cone of air behind every car, with the same numbers, but nothing in it works
// them out any more, and it has lost what makes ProStreet's strong: who has been in one keeps it for as long after pulling
// out, up to 5 s, and at its full strength. So ProStreet's own routines (82219D18 for a pair of cars, 8221A0A0 for all of
// them) look at Undercover's cones, in the order of ProStreet's 8264DBB0, once a step.
constexpr uint32_t kDraft = 0x58, kDrafts = 0x837C289C;  // (the interface in ProStreet's chassis; the game's list of all cars')
static void Slipstreams(PPCContext& ctx, uint8_t* base, float dt) {
  static std::mutex mu;
  static uint32_t last;
  std::lock_guard l(mu);
  if (const uint32_t now = Ld32(0x8327A1E8); now == last) return;
  else last = now;
  const PPCContext saved = ctx;
  std::vector<Lead> cars;
  const uint32_t list = Ld32(kDrafts + 4), n = Ld32(kDrafts + 12);
  for (uint32_t i = 0; list && i < n && i < 256; ++i) {
    Lead o{Ld32(list + 4 * i)};
    if (!o.draft) continue;
    Uc(ctx, base, o.draft, 1);
    o.cone = Uc(ctx, base, o.draft, 6);
    const uint32_t vehicle = Uc(ctx, base, o.draft, 9);
    if (!o.cone || !vehicle) continue;
    o.id = Ld32(vehicle + 8), o.body = UcLook(ctx, base, vehicle, 0x821E2EB8);
    for (Car& c : g_cars)
      if (c.used && c.ucChassis && c.chassis && o.draft - c.ucChassis < 0x1000) o.car = &c;
    if (o.body) cars.push_back(o);
  }
  for (const Lead& own : cars) {
    if (!own.car) continue;
    Car* c = own.car;
    Inside in(c);
    Copy(c->chassis + kDraft + 152, Uc(ctx, base, own.body, 8), 3);
    std::map<uint32_t, uint32_t> before;
    before.swap(c->slipstreams);
    for (const Lead& o : cars) {
      if (o.id == own.id) continue;
      const auto it = before.find(o.id);
      const uint32_t known = it == before.end() ? 0 : it->second, a = c->chassis + kDraft + 152;
      const float x = LdF(a) - LdF(o.cone), y = LdF(a + 4) - LdF(o.cone + 4), z = LdF(a + 8) - LdF(o.cone + 8);
      if (x * x + y * y + z * z > 80 * 80 && !(known && LdF(known + 28) > 0)) continue;  // (a cone is 70 m long at most)
      if (known) c->slipstreams[o.id] = known, before.erase(it);
      t_lead = &o;
      ctx.r3.u64 = c->chassis + kDraft, ctx.r4.u64 = o.id, ctx.f1.f64 = dt;
      ps_82219D18(ctx, base);
      t_lead = nullptr;
    }
    for (auto [id, node] : before) std::erase(c->taken, node), Give(node);
    // the map as its routines walk it: {the greater, the lesser, the one above}
    const uint32_t head = c->chassis + kDraft + 604;
    uint32_t above = head;
    St32(head, head), St32(head + 4, head), St32(head + 8, 0);
    for (auto [id, node] : c->slipstreams) {
      St32(node, 0), St32(node + 4, 0), St32(node + 8, above);
      if (above == head) St32(head + 4, node), St32(head + 8, node);
      else St32(above, node);
      St32(head, node), above = node;
    }
    ctx.r3.u64 = c->chassis + kDraft;
    ps_8221A0A0(ctx, base);
  }
  for (const Lead& own : cars) {  // (8221A228: being followed helps a little too, a tenth of what the others have from it)
    if (!own.car) continue;
    float sum = 0;
    for (const Lead& o : cars)
      if (o.car && o.car != own.car)
        if (auto it = o.car->slipstreams.find(own.id); it != o.car->slipstreams.end()) sum += LdF(it->second + 36);
    StF(own.car->chassis + kDraft + 340, std::clamp(sum * 0.1f, 0.f, 1.f));
  }
  const auto f = ctx.fpscr;
  ctx = saved, ctx.fpscr = f;
}
// Undercover's kerbs, ramps and traffic tip cars over that ProStreet's flat tracks never do. ProStreet's centre of gravity
// is right for how the car drives, so it stays, but with wheels off the road and the car leaning it goes down, and the car
// falls back on its wheels.
static void Tipping(PPCContext& ctx, uint8_t* base, Car* c, float dt) {
  constexpr float kLow = 6;  // inches: knocked over as hard as it takes, a car then comes back as with the game's own handling
  if (!c->mixed || c->height <= kLow || g_flatTracks) return;
  const PPCContext saved = ctx;
  float to = 0;
  if (const uint32_t body = UcLook(ctx, base, c->simable, 0x821E2EB8); body) {
    const float side = std::fabs(LdF(Uc(ctx, base, body, 14) + 4));  // the car's right-hand side up or down: 6 to 17 degrees
    ctx.r3.u64 = c->chassis + 0x50;
    Dispatch(ctx, base, Ld32(Ld32(c->chassis + 0x50) + 4 * 24));  // wheels on the road
    if (ctx.r3.s32 < 4) to = std::clamp((side - 0.1f) / 0.2f, 0.f, 1.f);
  }
  const auto f = ctx.fpscr;
  ctx = saved, ctx.fpscr = f;
  c->tipping += std::clamp(to - c->tipping, -dt * 2, dt * 10);
  StF(c->mixed->layout + 532, c->height + (kLow - c->height) * c->tipping);
}
static void ChassisSimulate(PPCContext& __restrict ctx, uint8_t* base) {
  Car* c = Find(ctx.r3.u32, false);
  if (!c) return;
  Inside in(c);
  St32(At(0x82BC3DA4), Ld32(0x8327A1E8));
  const float dt = float(ctx.f1.f64);
  Aids(ctx, base, c);
  Slipstreams(ctx, base, dt);
  Tipping(ctx, base, c, dt);
  ctx.r3.u64 = c->chassis;
  ps_822224F8(ctx, base);
  WheelsBack(c);
  if (g_trace) Trace(ctx, base, c, dt);
}
static void EngineSimulate(PPCContext& __restrict ctx, uint8_t* base) {
  Car* c = Find(ctx.r3.u32, true);
  if (!c) return;
  Inside in(c);
  St32(At(0x82BC3DA4), Ld32(0x8327A1E8));
  ctx.r3.u64 = c->engine;
  ps_8222C288(ctx, base);
}
static void MaxTravel(PPCContext& __restrict ctx, uint8_t* base) {
  Car* c = Find(ctx.r3.u32 - 80, false);
  ctx.f1.f64 = c ? LdF(Ld32(c->values + 24) + 256 + 4 * (ctx.r4.u32 >> 1)) * 0.0254f : 0.f;
}

struct Change { int entry; PPCFunc* f; };
struct Table { int offset; uint32_t table; int entries; std::vector<Change> changes; };
#define CH(uc, ps) {uc, &Forward<false, 80, 0x50, ps>}
#define GB(n) {n, &Forward<true, 80, 0x50, n>}
#define EN(uc, ps) {uc, &Forward<true, 88, 0x58, ps>}
#define IN(n) {n, &Forward<true, 100, 0x64, n>}
#define DM(n) {n, &Forward<true, 124, 0x7C, n>}
static const std::vector<Table> kChassis = {
    {0, 0x8213F888, 20, {{2, &Forward<false, 0, 0, 2>}, {6, &ChassisSimulate}, {7, &Forward<false, 0, 0, 7>}}},
    {80, 0x8213F8E0, 81,
     {CH(2, 2), CH(3, 3), CH(4, 4), CH(5, 5), {8, &Forward<false, 80, 0x50, 8, true>}, CH(9, 9), CH(10, 10), CH(11, 11), CH(13, 13), CH(14, 14), {15, &MaxTravel}, CH(16, 15), CH(17, 16),
      {18, &Nothing}, CH(19, 17), CH(20, 18), CH(21, 19), CH(22, 20), CH(26, 24), CH(27, 25), CH(28, 26), CH(29, 27), CH(30, 28), CH(31, 29), CH(32, 30), CH(33, 31), CH(34, 32),
      CH(35, 35), CH(36, 36), CH(37, 37), CH(38, 38), CH(39, 39), CH(40, 40), CH(41, 41), CH(42, 42), CH(43, 43), CH(44, 44), CH(45, 45), CH(46, 46), CH(47, 47), CH(48, 48), CH(49, 49),
      CH(50, 50), CH(51, 51), CH(52, 52), CH(53, 53), CH(54, 54), CH(55, 55), CH(56, 56), CH(57, 57), CH(58, 58), CH(59, 59), CH(60, 60), CH(61, 61), CH(62, 62), CH(63, 63), CH(64, 64),
      CH(65, 65), CH(66, 66), CH(67, 67), CH(68, 68), CH(69, 69), CH(70, 70), CH(71, 71), CH(72, 74), CH(73, 75), CH(74, 76), {75, &Nothing}, CH(76, 77), CH(77, 78), CH(78, 79),
      CH(79, 80), CH(80, 84)}},
    {936, 0x8213FA4C, 1, {{0, &Forward<false, 936, 0x2D4, 0>}}}};
static const std::vector<Table> kEngine = {
    {0, 0x821403B0, 48, {{2, &Forward<true, 0, 0, 2>}, {6, &EngineSimulate}, {7, &Forward<true, 0, 0, 7>}}},
    {80, 0x82140478, 25,
     {GB(1), GB(2), GB(3), GB(4), GB(5), GB(6), GB(7), GB(8), GB(9), GB(10), GB(11), GB(12), GB(13), GB(14), GB(15), GB(16), GB(17), GB(18), GB(19), GB(20), GB(21), GB(22), GB(23), GB(24)}},
    {88, 0x821404E0, 26,
     {EN(1, 1), EN(2, 2), EN(3, 3), EN(4, 4), EN(5, 5), EN(6, 6), EN(7, 9), EN(8, 10), EN(17, 16), EN(18, 17), EN(19, 20), EN(20, 21), EN(21, 22), EN(22, 23), EN(23, 24), EN(25, 27)}},
    {96, 0x82140548, 2, {{1, &Nothing}}},
    {100, 0x82140550, 11, {IN(1), IN(2), IN(3), IN(4), IN(5), IN(6), IN(7), IN(8), IN(9), IN(10)}},
    {108, 0x8214057C, 2, {{1, &Forward<true, 108, 0x6C, 1>}}},
    {116, 0x82140584, 2, {{1, &Forward<true, 116, 0x74, 1>}}},
    {124, 0x8214058C, 6, {DM(1), DM(2), DM(3), DM(4), DM(5)}}};
constexpr uint32_t kAddresses = 0x82EE5254 + 4 * 400;  // (after MW Physics' own)
static uint32_t g_copies[2][8];

static bool Prepare(uint8_t* base) {
  static PPCFunc* first;
  static std::mutex mu;
  std::lock_guard l(mu);
  if (first && rt::FunctionSlot(base, kAddresses) == first) return true;
  // (a new session: its memory has none of this)
  for (Record* r : g_records) delete r;
  g_records.clear(), g_byHandle.clear(), g_byKey.clear(), g_steeringFixed.clear(), g_heap.free.clear(), g_heap.at = g_heap.end = 0;
  for (Car& x : g_cars) x.block = x.vehicle = x.simable = x.chassis = x.engine = x.values = 0, x.ucChassis = x.ucEngine = 0, x.taken.clear(), x.slipstreams.clear(), x.mixed = nullptr, x.used = false;
  // ProStreet's constants and globals
  std::ifstream in(g_path, std::ios::binary);
  const std::string d((std::istreambuf_iterator<char>(in)), {});
  uint32_t pages = 0;
  if (d.size() > 8 && !d.compare(0, 4, "PSH1")) memcpy(&pages, &d[4], 4);
  const size_t cars = 8 + size_t(pages) * 4100;
  if (!pages || d.size() < cars + 8) {
    PS_LOG("mods", "ProStreet handling: %s can't be read", g_path.c_str());
    g_on = false;
    return false;
  }
  for (size_t p = 8; p < cars; p += 4100) {
    uint32_t at;
    memcpy(&at, &d[p], 4);
    if (!rt::Commit(at, 4096)) return false;
    memcpy(rt::Host(at), &d[p + 4], 4096);
  }
  if (Ld32(At(0x82B51840)) == 0x82B51820) St32(At(0x82B51840), At(0x82B51820));
  memset(g_look, 0, sizeof g_look);
  for (const Named& n : kFunctions)
    for (uint32_t h = (n.at >> 2) * 2654435761u >> 21;; h = (h + 1) & 2047)
      if (!g_look[h].at) { g_look[h].at = n.at, g_look[h].f = n.f; break; }
  bool found = g_mod.empty();
  for (size_t p = LoadCars(d, cars), next; p + 20 < d.size(); p = next) {  // (the mods' parts: a name, how long)
    uint32_t size;
    memcpy(&size, &d[p + 16], 4);
    next = p + 20 + size;
    if (found || std::string(d.c_str() + p, strnlen(d.c_str() + p, 16)) != g_mod) continue;
    LoadCars(d, p + 20), found = true;
  }
  if (!found) PS_LOG("mods", "ProStreet handling: %s has no '%s'", g_path.c_str(), g_mod.c_str());
  MakeSteeringFix();
  g_surfaceClass = rt::RecordHash("simsurface");
  St32(At(0x82C3230C), Collection(g_surfaceClass, kDefault));
  // the tables
  uint32_t address = kAddresses, memory = Take(0x1000);
  const std::vector<Table>* all[] = {&kChassis, &kEngine};
  for (int k = 0; k < 2; ++k)
    for (size_t i = 0; i < all[k]->size(); ++i) {
      const Table& t = (*all[k])[i];
      St32(memory, Ld32(t.table - 4)), memory += 4;
      g_copies[k][i] = memory;
      Copy(memory, t.table, t.entries);
      for (const Change& c : t.changes) rt::FunctionSlot(base, address) = c.f, St32(memory + 4 * c.entry, address), address += 4;
      memory += 4 * t.entries;
    }
  first = rt::FunctionSlot(base, kAddresses);
  PS_LOG("mods", "ProStreet: %zu records, %zu functions, cars' values: %s", g_records.size(), std::size(kFunctions), g_mod.empty() ? "ProStreet's" : g_mod.c_str());
  return true;
}

// ---- A car's values ----
// The game mixes the player's car from its stock and its best values, each by how good the part is that it belongs to.
// Which weight each value got is kept here, by the record that came out, for ProStreet's own stock and best values.
struct Mixed { uint32_t stock; std::map<uint32_t, float> weights; };  // (stock: the key of the values it is from)
static std::map<uint32_t, Mixed> g_mixed;
static std::mutex g_mixedLock;
struct Upgraded { uint32_t field; int offset, size, count, type; uint32_t weight, set; };  // type 0: numbers, 1: pairs, 2: a curve; set: the kind of part (its name's hash)
static const Upgraded kUpgraded[] = {
#include "upgrades.inc"
};
static bool SameStart(const char* a, const char* b) {
  while (*b && (*a | 32) == (*b | 32)) ++a, ++b;
  return !*b;
}
static const CarName* CarFor(const std::string& name) {
  for (const CarName& c : kCars)
    if (SameStart(name.c_str(), c.name)) return &c;
  return nullptr;
}
static const Record* Values(const CarName& c, bool best) { return ByHandle(Collection(kVehicle, rt::RecordHash((std::string(c.name) + (best ? "/1" : "/0")).c_str()))); }
static void Collected(PPCContext& ctx, uint8_t* base, uint32_t vehicle, uint32_t* collection, uint32_t* layout) {  // the car_tuning record a vehicle uses
  const PPCContext saved = ctx;
  *collection = *layout = 0;
  if (const uint32_t attributes = Ld32(vehicle + 208)) {
    ctx.r1.u64 = saved.r1.u32 - 256;
    const uint32_t record = ctx.r1.u32 + 128;
    St32(ctx.r1.u32, saved.r1.u32);
    ctx.r3.u64 = attributes, ctx.r4.u64 = 0xF1E1032A, ctx.r5.u64 = 0;
    rt::FunctionSlot(base, 0x82272150)(ctx, base);
    if (ctx.r3.u32) {
      ctx.r4.u64 = ctx.r3.u32, ctx.r3.u64 = record, ctx.r5.u64 = 0;
      rt::FunctionSlot(base, 0x82275838)(ctx, base);
      *collection = Ld32(record), *layout = Ld32(record + 4);
      if (*collection) {  // (the game holds it itself)
        ctx.r3.u64 = *collection, ctx.r4.u64 = 0;
        rt::FunctionSlot(base, 0x82270518)(ctx, base);
      }
    }
  }
  const auto f = ctx.fpscr;
  ctx = saved, ctx.fpscr = f;
}
// ProStreet's curves are mixed by its own routine (825EA718).
static void MixCurve(PPCContext& ctx, uint8_t* base, uint32_t to, uint32_t a, uint32_t b, float w) {
  const PPCContext saved = ctx;
  ctx.r1.u64 = saved.r1.u32 - 512, St32(ctx.r1.u32, saved.r1.u32);
  const uint32_t r1 = ctx.r1.u32, na = Ld32(a + 20), nb = Ld32(b + 20), n = std::max(na, nb);
  const uint32_t x = Take(4 * n), y = Take(4 * n), y2 = Take(4 * n);
  for (uint32_t t : {x, y, y2}) t_car->taken.push_back(t);
  PPCRegister* f[] = {&ctx.f1, &ctx.f2, &ctx.f3, &ctx.f4, &ctx.f5, &ctx.f6, &ctx.f7, &ctx.f8};
  for (int i = 0; i < 4; ++i) f[i]->f64 = LdF(a + 4 * i), f[4 + i]->f64 = LdF(b + 4 * i);
  ctx.f9.f64 = w;
  ctx.r3.u64 = Ld32(a + 16), ctx.r4.u64 = Ld32(a + 24), ctx.r5.u64 = Ld32(a + 32), ctx.r10.u64 = na;
  St32(r1 + 0x54, Ld32(b + 16)), St32(r1 + 0x5C, Ld32(b + 24)), St32(r1 + 0x64, Ld32(b + 32)), St32(r1 + 0x8C, nb);
  St32(r1 + 0x9C, x), St32(r1 + 0xA4, y), St32(r1 + 0xAC, y2);
  St32(r1 + 0xB4, to), St32(r1 + 0xBC, to + 4), St32(r1 + 0xC4, to + 8), St32(r1 + 0xCC, to + 12), St32(r1 + 0xD4, n);
  ps_825EA718(ctx, base);
  St32(to + 16, x), St32(to + 20, n), St32(to + 24, y), St32(to + 28, n), St32(to + 32, y2), St32(to + 36, n);
  const auto fp = ctx.fpscr;
  ctx = saved, ctx.fpscr = fp;
}
// Noob's AI Difficulty: ProStreet makes the opponents' cars so much better or worse than the player's, in percent of how it
// rates them ("performancematch"), 0 to 1, within limits. Undercover doesn't do that, so with it on the parts of a rival's car are at least that
// good. Rated here by what ProStreet has measured of each car: 0 to 60 (1), 0 to 100 (0), the quarter mile's time and speed (7, 8), top speed (10).
constexpr uint32_t kMatch = 0x06156061;
static std::atomic<float> g_playerRating{-1.f};
static float Rating(const Record* r) {
  static constexpr struct { uint32_t what; float slow, fast; } kMeasured[] = {{1, 9, 2.5f}, {0, 21, 5}, {7, 17, 9.5f}, {8, 85, 170}, {10, 105, 255}};
  const auto it = r->fields.find(rt::RecordHash("MeasuredPerformance"));
  float sum = 0;
  int n = 0;
  if (it != r->fields.end())
    for (uint32_t i = 0; i < it->second.count; ++i)
      for (auto [what, slow, fast] : kMeasured)
        if (Ld32(it->second.data + 8 * i) == what) sum += (LdF(it->second.data + 8 * i + 4) - slow) / (fast - slow), ++n;
  return n ? sum / n : -1;
}
static std::map<uint32_t, float> Weights(uint32_t vehicle, uint32_t collection, const CarName& car) {  // how good each part is, 0 to 1
  const uint32_t driver = Ld32(vehicle + 332);
  std::map<uint32_t, float> weights;
  {
    std::lock_guard l(g_mixedLock);
    if (auto it = g_mixed.find(collection); it != g_mixed.end()) weights = it->second.weights;
    else if (driver == kRival)  // (a boss's car, which isn't mixed: the best parts)
      for (const Upgraded& u : kUpgraded) weights[u.weight] = 1;
  }
  std::set<uint32_t> raised;
  if (driver == kHuman && !strcmp(car.name, "nis_240_sx_89"))
    // The career's first car. ProStreet starts with a 240SX too, but not a stock one ("player_d_day": gearbox, tyres). This
    // is that one, with ProStreet's first engine package as well: stock it takes 8 s to 60 mph, Undercover's first rivals
    // 5 to 7. The parts that are bought come on top.
    for (auto [set, least] : std::initializer_list<std::pair<const char*, float>>{{"transmission", .25f}, {"tires", .25f}, {"engine", .25f}, {"mass", .2f}, {"aerodynamics", .25f}, {"speed_limiter", 1.f}})
      for (const Upgraded& u : kUpgraded)
        if (u.set == rt::RecordHash(set) && raised.insert(u.weight).second) {
          float& w = weights[u.weight];
          w = least + (1 - least) * w;
        }
  const float stock = Rating(Values(car, false)), best = Rating(Values(car, true));
  if (driver == kHuman && !weights.empty()) {
    float sum = 0;
    static constexpr const char* kCounted[] = {"TORQUE", "LOW_BOOST", "SHIFT_SPEED", "Mu0", "MASS"};
    for (const char* n : kCounted)
      if (auto it = weights.find(rt::RecordHash(n)); it != weights.end()) sum += it->second;
    g_playerRating = stock + (best - stock) * sum / std::size(kCounted);
  }
  const int hard = g_rivals.load(std::memory_order_relaxed);
  const float player = g_playerRating;
  if (driver != kRival || !hard || player < 0 || best <= stock) return weights;
  const Record* match = ByHandle(Collection(kMatch + hard - 1, kDefault));
  if (!match) return weights;
  auto Number = [&](const char* n) {
    auto it = match->fields.find(rt::RecordHash(n));
    return it == match->fields.end() ? 0u : Ld32(it->second.data);
  };
  // (its row for medium difficulty: Undercover's events don't say which of the four they are)
  const float from = float(int32_t(Number("DifficultyMediumMinPercent"))), to = float(int32_t(Number("DifficultyMediumMaxPercent")));
  const float least = std::bit_cast<float>(Number("ClampMediumMinPerformance")), most = std::bit_cast<float>(Number("ClampMediumMaxPerformance"));
  const float some = float((collection >> 4) * 2654435761u >> 16) / 65536.f;  // (each car its own, the same each time it is asked)
  const float wanted = std::clamp(player * (1 + (from + (to - from) * some) / 100), least, most);
  const float w = std::clamp((wanted - stock) / (best - stock), 0.f, 1.f);
  if (g_trace) PS_LOG("mods", "PS rival %s: stock %.3f best %.3f, the player %.3f, wanted %.3f: parts at least %.2f", car.name, stock, best, player, wanted, w);
  for (const Upgraded& u : kUpgraded) weights[u.weight] = std::max(weights[u.weight], w);
  return weights;
}
static float CurveAt(uint32_t c, float x) {  // one of Undercover's curves: {from, to, least, most, scale, xs, n, ys, n, ...}
  const float from = LdF(c), to = LdF(c + 4), least = LdF(c + 8), most = LdF(c + 12);
  const uint32_t xs = Ld32(c + 20), n = std::min(Ld32(c + 24), 16u), ys = Ld32(c + 28);
  if (!xs || !ys || !n || to <= from) return least;
  const float t = std::clamp((x - from) / (to - from), 0.f, 1.f);
  uint32_t i = 1;
  while (i + 1 < n && LdF(xs + 4 * i) < t) ++i;
  float y = LdF(ys);
  if (n > 1) {
    const float a = LdF(xs + 4 * (i - 1)), b = LdF(xs + 4 * i), k = b > a ? std::clamp((t - a) / (b - a), 0.f, 1.f) : 0.f;
    y = LdF(ys + 4 * (i - 1)) * (1 - k) + LdF(ys + 4 * i) * k;
  }
  return least + (most - least) * y;
}
// Undercover's streets have kerbs, crests and bumps that ProStreet's flat tracks haven't, and ProStreet's cars, low and on
// stiff springs with weak shocks, hop over them. So the springs, shocks, wheel travel and ride height are the game's own
// for that car and its parts, which were made for these streets. The anti-roll bars and the height of the centre of
// gravity stay ProStreet's: they are what it turns like.
static void Suspension(Record* r, uint32_t live, std::vector<uint32_t>& taken) {
  static constexpr struct { int ps, uc, words; } kPlain[] = {{288, 2588, 4}, {304, 2604, 4}, {256, 2572, 2}, {336, 2636, 2}};
  for (auto [ps, uc, words] : kPlain) Copy(r->layout + ps, live + uc, words);
  static constexpr struct { const char* name; int uc; } kShocks[] = {{"SHOCK_STIFFNESS", 304}, {"SHOCK_EXT_STIFFNESS", 400}};
  constexpr float kSpeed = 80;  // (Undercover's go by the speed, ProStreet's hardly do)
  for (auto [name, uc] : kShocks) {
    auto it = r->fields.find(rt::RecordHash(name));
    if (it == r->fields.end()) continue;
    Field f = it->second;
    const uint32_t to = Take(f.count * f.size + 16) + 16;
    taken.push_back(to - 16);
    for (uint32_t i = 0; i < f.count; ++i)
      for (int k = 0; k < 2; ++k) StF(to + f.size * i + 4 * k, CurveAt(live + uc + 48 * k, kSpeed));
    f.data = to, it->second = f;
  }
}
// The car's own record: ProStreet's stock car with the parts that are fitted, on the wheels of Undercover's model.
static uint32_t Mix(PPCContext& ctx, uint8_t* base, Car* c) {
  const CarName* car = CarFor(c->name);
  if (!car) return 0;
  const Record *stock = Values(*car, false), *best = Values(*car, true);
  uint32_t collection, live;
  Collected(ctx, base, c->vehicle, &collection, &live);
  const std::map<uint32_t, float> weights = Weights(c->vehicle, collection, *car);
  static const char* const all = getenv("PS_PS_PARTS");  // desktop: every part this good, 0 to 1
  auto* r = new Record();
  r->cls = kVehicle, r->key = kDefault, r->layoutSize = stock->layoutSize, r->name = c->name;
  r->layout = Take(r->layoutSize + 256);
  Copy(r->layout, stock->layout, r->layoutSize / 4);
  r->fields = stock->fields;
  std::string said;
  float induction = 0;
  for (const Upgraded& u : kUpgraded) {
    auto it = weights.find(u.weight);
    const float w = all ? float(atof(all)) : it == weights.end() ? 0.f : it->second;
    if (u.field == rt::RecordHash("LOW_BOOST")) induction = w;
    if (w == 0) continue;
    uint32_t a, b, to, na = 1, nb = 1;
    if (u.offset >= 0) a = stock->layout + u.offset, b = best->layout + u.offset, to = r->layout + u.offset;
    else {
      auto s = stock->fields.find(u.field), t = best->fields.find(u.field);
      if (s == stock->fields.end() || t == best->fields.end()) continue;
      a = s->second.data, b = t->second.data, na = s->second.count, nb = t->second.count;
      Field f = s->second;
      f.count = uint32_t(na * (1 - w) + nb * w + 0.01f);
      f.data = Take(std::max({na, nb, f.count}) * f.size + 16) + 16, to = f.data;
      c->taken.push_back(to - 16);
      r->fields[u.field] = f;
      na = std::min(na, f.count), nb = std::min(nb, f.count);
    }
    if (u.type == 2) { MixCurve(ctx, base, to, a, b, w); continue; }
    for (uint32_t i = 0; i < std::max(na, nb) * u.size / 4; ++i) {
      const bool ia = i < na * u.size / 4, ib = i < nb * u.size / 4;
      StF(to + 4 * i, ia && ib ? LdF(a + 4 * i) * (1 - w) + LdF(b + 4 * i) * w : LdF((ia ? a : b) + 4 * i));
    }
  }
  if (induction > 0) Copy(r->layout + 236, best->layout + 236, 3);
  if (live) {
    static constexpr struct { int ps, uc, words; } kWheels[] = {{472, 2688, 1}, {588, 2844, 1}, {264, 2580, 2}, {320, 2620, 2}, {328, 2628, 2}, {424, 2676, 2}};
    for (auto [ps, uc, words] : kWheels) Copy(r->layout + ps, live + uc, words);
    if (!g_flatTracks) Suspension(r, live, c->taken);
    c->height = LdF(r->layout + 532), c->tipping = 0;
  }
  for (auto& [key, f] : r->fields) f.node = 0;
  MakeHandle(r);
  std::lock_guard l(g_attributes);
  g_records.push_back(r), g_byHandle[r->handle] = r;
  c->mixed = r;
  auto W = [&](const char* n) { auto it = weights.find(rt::RecordHash(n)); return it == weights.end() ? -1.f : it->second; };
  PS_LOG("mods", "ProStreet handling: '%s' has %s's values%s; parts (%zu known): engine %.2f gearbox %.2f induction %.2f suspension %.2f tyres %.2f brakes %.2f; mass %.0f, red line %.0f, torque %.0f", c->name.c_str(),
         car->from, car->near_ ? " (a car like it: ProStreet hasn't this one)" : "", weights.size(), W("TORQUE"), W("SHIFT_SPEED"), W("LOW_BOOST"), W("SPRING_STIFFNESS"), W("Mu0"), W("BRAKES"),
         LdF(r->layout + 560), LdF(r->layout + 540), LdF(r->layout + 104 + 12));
  return r->handle;
}
static std::string VehicleName(PPCContext& ctx, uint8_t* base, uint32_t vehicle) {
  const PPCContext saved = ctx;
  const uint32_t at = Uc(ctx, base, vehicle + 184, 26);
  const char* s = at ? reinterpret_cast<const char*>(rt::Host(at)) : "";
  std::string n(s, strnlen(s, 64));
  const auto f = ctx.fpscr;
  ctx = saved, ctx.fpscr = f;
  return n;
}
// Police cars have records of their own instead of a car's stock and best ones: those names are in the list as well.
static std::string PoliceName(PPCContext& ctx, uint8_t* base, uint32_t vehicle) {
  static const char* const all = getenv("PS_PS_COP");  // desktop: every police car with that one's values
  if (all) return all;
  uint32_t collection, layout;
  Collected(ctx, base, vehicle, &collection, &layout);
  if (collection)
    for (const CarName& c : kCars)
      if (rt::RecordHash(c.name) == Ld32(collection + 16)) return c.name;
  return {};
}
static bool Applies(PPCContext& ctx, uint8_t* base, uint32_t vehicle, std::string* name = nullptr) {
  const uint32_t driver = Ld32(vehicle + 332);
  if (!g_on || !Drives(driver) || Ld32(vehicle + 280) == Ld32(0x832D75E8)) return false;  // (class: a helicopter)
  if (!Prepare(base)) return false;
  std::string n = VehicleName(ctx, base, vehicle);
  if (driver == kCop)
    if (const std::string own = PoliceName(ctx, base, vehicle); !own.empty()) n = own;
  if (name) *name = n;
  if (CarFor(n)) return true;
  static std::set<std::string> said;
  if (said.insert(n).second) PS_LOG("mods", "ProStreet handling: nothing for '%s', which keeps the game's own", n.c_str());
  return false;
}

static void TakeOver(PPCContext& __restrict ctx, uint8_t* base, uint32_t object, bool engine) {
  if (!g_on || !object) return;
  const PPCContext saved = ctx;
  const uint32_t iv = Ld32(object + 64);
  std::string name;
  if (iv && Applies(ctx, base, iv - 184, &name)) {
    Car* c = nullptr;
    {
      std::lock_guard l(g_carsLock);
      for (Car& x : g_cars)
        if (x.used && x.vehicle == iv - 184) c = &x;
      if (!c)
        for (Car& x : g_cars)
          if (!x.used) {
            c = &x, c->used = true, c->vehicle = iv - 184, c->name = name;
            break;
          }
    }
    if (c) {
      Inside in(c);
      if (!c->block) {
        const uint32_t b = c->block = Take(0x4000);
        c->simable = Ld32(object + 44);
        c->values = Mix(ctx, base, c);
        St32(b + kOwner + 0x24 + 4, b), St32(b + kOwner + 0x24 + 8, c->simable);
        for (int k = 0; k < kKinds; ++k) {
          const uint32_t table = b + 0x800 + 0x200 * k, p = k == kSimable ? b + kOwner + 0x24 : b + kProxies + 16 * k;
          for (int s = 0; s < 128; ++s) St32(table + 4 * s, kProxy | k << 16 | s << 2);
          St32(p, table);
        }
        St32(b + kPveh, b + kZeroNode), St32(b + kPveh + 4, b + kZeroNode);  // the vehicle's own attributes: none
      }
      Mechanics();
      const uint32_t size = engine ? 0x290 : 0x1200, o = Take(size + 0x100), params = c->block + kScratch + 64;
      St32(params + 4, c->block + kOwner);
      St32(params + 8, params + 16), St32(params + 12, params + 20);
      St32(params + 16, Ld32(object + 0x34)), St32(params + 20, Ld32(object + 0x30));
      ctx.r1.u64 = saved.r1.u32 - 512, St32(ctx.r1.u32, saved.r1.u32);
      (engine ? c->engine : c->chassis) = o;
      ctx.r3.u64 = o, ctx.r4.u64 = params;
      if (engine) ps_82228CE0(ctx, base);
      else ps_82220A60(ctx, base);
      const auto& tables = engine ? kEngine : kChassis;
      for (size_t i = 0; i < tables.size(); ++i) {
        if (Ld32(object + tables[i].offset) != tables[i].table) PS_LOG("mods", "ProStreet: %08X has %08X at +%d", object, Ld32(object + tables[i].offset), tables[i].offset);
        St32(object + tables[i].offset, g_copies[engine][i]);
      }
      (engine ? c->ucEngine : c->ucChassis).store(object, std::memory_order_release);
      PS_LOG("mods", "ProStreet handling: %s of '%s'", engine ? "engine" : "chassis", name.c_str());
    }
  }
  const auto f = ctx.fpscr;
  ctx = saved, ctx.fpscr = f;
}
static void Forget(uint32_t object, bool engine) {
  Car* c = Find(object, engine);
  if (!c || !object) return;
  std::lock_guard l(g_carsLock);
  (engine ? c->ucEngine : c->ucChassis) = 0;
  uint32_t& mine = engine ? c->engine : c->chassis;
  Give(mine), mine = 0;
  if (c->ucEngine || c->ucChassis) return;
  for (uint32_t a : c->taken) Give(a);
  c->taken.clear(), c->slipstreams.clear();
  if (Record* r = c->mixed) {
    std::lock_guard a(g_attributes);
    g_byHandle.erase(r->handle), g_records.erase(std::find(g_records.begin(), g_records.end(), r));
    for (auto& [key, f] : r->fields) Give(f.node);
    Give(r->handle), Give(r->layout), delete r, c->mixed = nullptr;
  }
  Give(c->block), c->block = 0, c->vehicle = 0, c->used = false;
}

static void Trace(PPCContext& ctx, uint8_t* base, Car* c, float dt) {
  static float all[std::size(g_cars)];
  float& since = all[c - g_cars];
  static const float every = float(atof(getenv("PS_PS_TRACE")));  // (below 1: how often, in seconds)
  if ((since += dt) < (every > 0 && every < 1 ? every : 0.5f)) return;
  since = 0;
  const PPCContext saved = ctx;
  auto V = [&](uint32_t o, int s, uint32_t a = 0) { ctx.r4.u64 = a; Uc(ctx, base, o, s); return std::pair(ctx.r3.u32, float(ctx.f1.f64)); };
  const uint32_t iv = c->vehicle + 184, rb = UcLook(ctx, base, c->simable, 0x821E2EB8), in = UcLook(ctx, base, c->simable, 0x821E3AC8);
  const uint32_t uch = c->ucChassis + 80, ue = c->ucEngine ? c->ucEngine + 88 : 0;
  const float speed = V(iv, 47).second;
  const uint32_t p = rb ? V(rb, 8).first : 0, up = rb ? V(rb, 15).first : 0;
  const uint32_t turning = rb ? V(rb, 10).first : 0, steering = Ld32(c->chassis + 1108);  // (what steers in this kind of race: 822268C0)
  char w[200] = {};
  for (int i = 0; i < 4; ++i) snprintf(w + strlen(w), sizeof w - strlen(w), " %.3f/%.2f/%.0f", V(uch, 14, i).second, V(uch, 19, i).second, V(uch, 11, i).second);
  PS_LOG("mods", "PS %s#%d d%u t %.2f: %.1f mph gear %d rpm %.0f torque %.0f at %.1f %.2f %.1f up %.2f ground %u gas %.1f brake %.1f steer %.2f, wheels turned %.2f, turning %.3f, slip %.2f, wheels%s, dented %d x%.2f x%.2f", c->name.c_str(), int(c - g_cars), Ld32(c->vehicle + 332), LdF(0x8327A1E8), speed * 2.23694f,
         ue ? int(V(c->ucEngine + 80, 1).first) : -9, ue ? V(ue, 1).second : 0, ue ? V(c->ucEngine + 80, 10).second : 0, p ? LdF(p) : 0, p ? LdF(p + 4) : 0, p ? LdF(p + 8) : 0, up ? LdF(up + 4) : 0,
         V(uch, 26).first, in ? V(in, 3).second : 0, in ? V(in, 2).second : 0, in ? V(in, 4).second : 0, steering ? LdF(steering + 4) : 0, turning ? LdF(turning + 4) : 0, V(uch, 31, 0).second, w, Dented(ctx, base, c->simable), DamageShare(Dented(ctx, base, c->simable), 8), DamageShare(Dented(ctx, base, c->simable), 4));
  const auto f = ctx.fpscr;
  ctx = saved, ctx.fpscr = f;
}
}  // namespace ps


// ---- What ProStreet's routines call outside themselves ----
using namespace ps;
#define ANSWER(at) PPC_FUNC(ps_##at)
ANSWER(821F16A0) {  // an interface of the car (r3: the car, r4: which)
  Car* c = CarOf(ctx.r3.u32);
  const uint32_t key = ctx.r4.u32 - kDelta;
  if (!c) { ctx.r3.u64 = 0; return; }
  auto P = [&](Kind k, uint32_t uc) { ctx.r3.u64 = Proxy(c, k, UcLook(ctx, base, c->simable, uc)); };
  switch (key) {
    case 0x82142BC8: ctx.r3.u64 = c->block + kOwner + 0x24; return;
    case 0x82142E10: return P(kRigidBody, 0x821E2EB8);
    case 0x82142DA0: return P(kCollisionBody, 0x821E31E0);
    case 0x821442E0: return P(kInput, 0x821E3AC8);
    case 0x821432E0: return P(kIVehicle, 0x821E7AD8);
    case 0x82149A88: return P(kHumanAI, 0x82208830);
    case 0x82216BD0: ctx.r3.u64 = t_lead ? Proxy(c, kCone, t_lead->id) : 0; return;
    case 0x82216438: ctx.r3.u64 = c->block + kProxies + 16 * kDamage; return;
    case 0x822151B0: return P(kTyreDamage, 0x8221C588);
    case 0x82145710: ctx.r3.u64 = c->ucChassis ? c->chassis + 0x50 : 0; return;
    case 0x8214C580: ctx.r3.u64 = c->ucEngine ? c->engine + 0x50 : 0; return;
    case 0x82149BB8: ctx.r3.u64 = c->ucEngine ? c->engine + 0x58 : 0; return;
    case 0x82228100: ctx.r3.u64 = c->ucEngine ? c->engine + 0x64 : 0; return;
    case 0x8214C5B0: ctx.r3.u64 = c->ucEngine ? c->engine + 0x6C : 0; return;
    case 0x82217078: ctx.r3.u64 = c->ucEngine ? c->engine + 0x74 : 0; return;
    case 0x82199010: ctx.r3.u64 = c->ucEngine ? c->engine + 0x7C : 0; return;
    case 0x82143ED0: case 0x82144DF0:  // a computer's driver, and what helps it
      if (!Ld32(c->vehicle + 332)) { ctx.r3.u64 = 0; return; }
      return P(key == 0x82143ED0 ? kDriver : kHelp, 0x821E2D88);
  }
  PS_LOG("mods", "ProStreet: interface %08X isn't known", key);
  ctx.r3.u64 = 0;
}
#define NOTHING(at) ANSWER(at) { ctx.r3.u64 = 0; }
NOTHING(821F1620) NOTHING(821FF538) NOTHING(82246E40) NOTHING(822476D0) NOTHING(822A9F38) NOTHING(822A9FF0) NOTHING(821480D0) NOTHING(8252CB88) NOTHING(8234D5D8) NOTHING(8235A4E0) 
NOTHING(82204010) NOTHING(821E4918) NOTHING(821E19C0) NOTHING(8234E868) NOTHING(8234BF50) NOTHING(8234B7F8) NOTHING(82357890) NOTHING(8234DBE8) NOTHING(8234E900) NOTHING(8218BDB8) NOTHING(821E1968) NOTHING(82730590)
ANSWER(82538D90) { ctx.r3.s64 = -1; }
ANSWER(82191158) { const uint32_t a = Take(ctx.r3.u32); if (t_car && a) t_car->taken.push_back(a); ctx.r3.u64 = a; }
ANSWER(821FA528) { const uint32_t a = Take(ctx.r4.u32); if (t_car && a) t_car->taken.push_back(a); ctx.r3.u64 = a; }
ANSWER(821FA750) { const uint32_t a = Take(ctx.r4.u32); if (t_car && a) t_car->taken.push_back(a); ctx.r3.u64 = a; }
ANSWER(821FA9F0) {  // a pool is empty: one more piece of the size
  const uint32_t pool = ctx.r3.u32, k = ctx.r4.u32, a = Take((k + 1) * 16);
  St32(pool + 4 * k, a);
  ctx.r3.u64 = 1;
}
static void GiveOne(uint32_t a) {
  if (!t_car) return;
  auto& t = t_car->taken;
  if (auto it = std::find(t.begin(), t.end(), a); it != t.end()) t.erase(it), Give(a);
}
ANSWER(82191458) { GiveOne(ctx.r3.u32); }
ANSWER(82142130) { GiveOne(ctx.r4.u32); }
// Attributes
ANSWER(822437D8) { ctx.r3.u64 = t_car->values; }
ANSWER(822438B8) { ctx.r3.u64 = kDefault; }
ANSWER(82243388) { Instance(ctx.r3.u32, ByHandle(ctx.r4.u32) ? ctx.r4.u32 : t_car->values); }
ANSWER(822432C8) { const uint32_t z = t_car->block + kZeroNode; St32(ctx.r3.u32, z), St32(ctx.r3.u32 + 4, z), St32(ctx.r3.u32 + 8, 0), St32(ctx.r3.u32 + 12, 0); }
ANSWER(8234E998) {
  const Record* r = ByHandle(ctx.r3.u32);
  uint32_t a = 0;
  if (r)
    if (auto it = r->fields.find(ctx.r4.u32); it != r->fields.end() && ctx.r5.u32 < it->second.count) a = it->second.data + it->second.size * ctx.r5.u32;
  ctx.r3.u64 = a;
}
ANSWER(82352170) {
  const uint32_t to = ctx.r3.u32, inst = ctx.r4.u32, key = ctx.r5.u32;
  const Record* r = ByHandle(Ld32(inst));
  uint32_t node = 0;
  if (r)
    if (auto it = r->fields.find(key); it != r->fields.end()) node = it->second.node;
  St32(to, inst), St32(to + 4, key), St32(to + 8, node), St32(to + 12, 0);
}
ANSWER(8234C2B0) { ctx.r3.u64 = ctx.r3.u32 ? Ld16(Ld32(ctx.r3.u32 + 4) + 2) : 0; }
ANSWER(823543C0) {
  const uint32_t ref = ctx.r3.u32;
  ctx.r3.u64 = Ld32(ref + 4) ? Collection(Ld32(ref), Ld32(ref + 4)) : 0;
}
ANSWER(82351F90) {
  const uint32_t to = ctx.r3.u32, ref = ctx.r4.u32, h = Ld32(ref + 4) ? Collection(Ld32(ref), Ld32(ref + 4)) : 0;
  St32(to, h), St32(to + 4, h ? Ld32(h + 24) : 0), St32(to + 8, ctx.r5.u32), St32(to + 12, h ? 1 : 0);
}
ANSWER(82354038) { ctx.r3.u64 = Collection(ctx.r3.u32, ctx.r4.u32); }
ANSWER(82352980) {
  const uint32_t to = ctx.r3.u32, h = ctx.r4.u32;
  St32(to, h);
  if (h) St32(to + 4, Ld32(h + 24)), St32(to + 12, Ld32(to + 12) | 1);
}
// Other cars' slipstreams: the map of them (find; the one there is or a new one), and the car that is looked at
ANSWER(822449F8) {
  const auto it = t_car->slipstreams.find(Ld32(ctx.r5.u32));
  St32(ctx.r3.u32, it == t_car->slipstreams.end() ? ctx.r4.u32 + 4 : it->second);
}
ANSWER(82244868) {
  const uint32_t id = Ld32(ctx.r4.u32);
  uint32_t& node = t_car->slipstreams[id];
  if (!node) node = Take(64), t_car->taken.push_back(node), St32(node + 16, id);
  ctx.r3.u64 = node + 20;
}
ANSWER(8216CDB0) {
  ctx.r3.u64 = t_lead ? Proxy(t_car, kOther, t_lead->id) : 0;
  if (t_lead) St32(ctx.r3.u32 + 4, t_car->block);
}
// The road
ANSWER(82720400) { StF(ctx.r5.u32 + 12, -1.f); ctx.r3.u64 = 0; }
ANSWER(827042F8) {  // how high the ground is at r4 -> r5, its normal -> r6
  const uint32_t pos = ctx.r4.u32, out = ctx.r5.u32, normal = ctx.r6.u32;
  const uint32_t r1 = ctx.r1.u32;
  const uint32_t at = t_car->block + 0x300;
  memset(rt::Host(at), 0, 0x60);
  ctx.r3.u64 = at, ctx.r4.u64 = 0, ctx.r5.u64 = pos, ctx.r6.u64 = 1;
  rt::FunctionSlot(base, 0x8290F008)(ctx, base);
  ctx.r1.u64 = r1;
  if (!Ld32(at + 0x40)) { ctx.r3.u64 = 0; return; }
  const float nx = LdF(at + 0x30), ny = LdF(at + 0x34), nz = LdF(at + 0x38);
  ctx.r3.u64 = at + 0x30, ctx.r4.u64 = at, ctx.r5.u64 = pos;
  rt::FunctionSlot(base, 0x8290E278)(ctx, base);
  ctx.r1.u64 = r1;
  StF(out, float(ctx.f1.f64));
  if (normal) StF(normal, nx), StF(normal + 4, ny), StF(normal + 8, nz);
  ctx.r3.u64 = 1;
}
ANSWER(8222B6F8) {  // nitrous: Undercover's own (its kit, its way to fill up again), for ProStreet's engine
  const uint32_t engine = ctx.r3.u32, uc = t_car->ucEngine;
  if (!uc) { ctx.f1.f64 = 1; return; }
  const PPCContext saved = ctx;
  ctx.r3.u64 = engine + 0x50;
  Dispatch(ctx, base, Ld32(Ld32(engine + 0x50) + 4));
  St32(uc + 0x90, ctx.r3.u32);
  ctx = saved;
  ctx.r3.u64 = uc;
  rt::FunctionSlot(base, 0x826FB1E0)(ctx, base);
  Copy(engine + 0x10C, uc + 0x10C, 1), Copy(engine + 0x114, uc + 0x114, 1);
}
ANSWER(82634988) {}
ANSWER(82634B28) {  // a wheel's place on the road: Undercover's own routine, on its own wheel
  const uint32_t ps = ctx.r3.u32, i = (ps - t_car->chassis - 0x7E0) / 0xD0, own = t_car->ucChassis ? t_car->ucChassis.load() : 0;
  if (!own || i > 7) { ctx.r3.u64 = 0; return; }
  uint32_t uc = own + 1824 + 224 * (i & 3);
  if (i > 3) Copy(t_car->block + 0x3000, uc, 56), uc = t_car->block + 0x3000;  // (its second set, for trying things: a copy)
  Copy(uc + 128, ps + 0x70, 4);
  ctx.r3.u64 = uc;
  rt::FunctionSlot(base, 0x8268F098)(ctx, base);
  const bool on = ctx.r3.u8 != 0;
  Copy(ps + 0x40, uc + 80, 3);
  StF(ps + 0x4C, on ? -LdF(uc + 92) : -1.f);
  Copy(ps + 0x50, uc + 96, 3);
  Copy(ps + 0x80, uc + 144, 3);
  Copy(ps + 0x90, uc + 160, 3);
  if (LdF(ps + 0xB0) <= 0) {
    const uint32_t surface = Ld32(uc + 0x1C), h = Collection(g_surfaceClass + (g_gameGrip.load(std::memory_order_relaxed) ? 1 : 0), surface ? Ld32(surface + 16) : kDefault);
    if (h) Instance(ps + 0xA0, h), StF(ps + 0xB0, LdF(Ld32(h + 24) + 0xD8));
  }
  ctx.r3.u64 = on;
}

// ---- Called by the hooks in mw_physics.cpp ----
void ProStreetPart(PPCContext& ctx, uint8_t* base, uint32_t answer, uint32_t vehicle, uint32_t mechanic) {
  if (!g_on) return;
  const bool engine = mechanic == Ld32(0x832D762C), chassis = mechanic == Ld32(0x832D7888);
  if (!engine && !chassis) return;
  const auto r3 = ctx.r3;
  if (Applies(ctx, base, vehicle)) St32(answer, engine ? 0xB2809518 : 0x8E5ADA27);
  ctx.r3 = r3;
}
void ProStreetMade(PPCContext& __restrict ctx, uint8_t* base, bool engine) { TakeOver(ctx, base, ctx.r3.u32, engine); }
// The game mixes a car's values (r3: instance of the new record, r4: of the stock values, r7: the weights, a tree by value).
PPC_FUNC_IMPL(__imp__sub_82697418);
PPC_FUNC(sub_82697418) {
  const uint32_t to = ctx.r3.u32, stock = Ld32(ctx.r4.u32), tree = ctx.r7.u32;
  __imp__sub_82697418(ctx, base);
  if (!g_on) return;
  Mixed m{stock ? Ld32(stock + 16) : 0, {}};
  const uint32_t end = tree + 4;
  int left = 1000;
  for (uint32_t n = Ld32(tree + 8); n && n != end && left--;) {
    m.weights[Ld32(n + 0x14)] = LdF(n + 0x1C);
    if (uint32_t r = Ld32(n)) {
      while (Ld32(r + 4)) r = Ld32(r + 4);
      n = r;
    } else {
      uint32_t up = Ld32(n + 8);
      while (n == Ld32(up)) n = up, up = Ld32(up + 8);
      if (Ld32(n) != up) n = up;
    }
  }
  if (g_trace) {
    std::string s;
    for (auto& [k, w] : m.weights) { char b[24]; if (w) snprintf(b, sizeof b, " %08X:%.2f", k, w), s += b; }
    PS_LOG("mods", "ProStreet: a car is mixed from %08X:%s", m.stock, s.c_str());
  }
  std::lock_guard l(g_mixedLock);
  if (g_mixed.size() > 2000) g_mixed.clear();
  g_mixed[Ld32(to)] = std::move(m);
}
// A vehicle is made: how hard it is to turn over and around is in its record too, where the game's own body reads it.
void ProStreetVehicle(PPCContext& ctx, uint8_t* base, uint32_t vehicle) {
  const uint32_t driver = Ld32(vehicle + 332);
  if (!g_on || !Drives(driver)) return;
  uint32_t collection, layout;
  Collected(ctx, base, vehicle, &collection, &layout);
  if (!collection || !layout || !Prepare(base)) return;
  if (driver == kCop) {  // (its mass is its own)
    if (const std::string n = PoliceName(ctx, base, vehicle); !n.empty()) Copy(layout, Values(*CarFor(n), false)->layout, 3);
    return;
  }
  uint32_t from;
  {
    std::lock_guard l(g_mixedLock);
    auto it = g_mixed.find(collection);
    if (it == g_mixed.end()) return;
    from = it->second.stock;
  }
  for (const CarName& c : kCars)
    if (rt::RecordHash((std::string(c.name) + "_track").c_str()) == from) {
      const Record *r = Values(c, false), *best = Values(c, true);
      if (g_trace) PS_LOG("mods", "ProStreet handling: '%s' tensor %g %g %g -> %g %g %g", c.name, LdF(layout), LdF(layout + 4), LdF(layout + 8), LdF(r->layout), LdF(r->layout + 4), LdF(r->layout + 8));
      Copy(layout, r->layout, 3);
      const auto weights = Weights(vehicle, collection, c);
      auto w = weights.find(rt::RecordHash("MASS"));
      const float part = getenv("PS_PS_PARTS") ? float(atof(getenv("PS_PS_PARTS"))) : w == weights.end() ? 0.f : w->second;
      StF(layout + 2816, LdF(r->layout + 560) * (1 - part) + LdF(best->layout + 560) * part);
      return;
    }
}
void ProStreetGone(uint32_t object, bool engine) { if (g_on) Forget(object, engine); }

ANSWER(82A4A910) { memcpy(base + ctx.r3.u32, base + ctx.r4.u32, ctx.r5.u32); }
ANSWER(82A4AE40) { memset(base + ctx.r3.u32, ctx.r4.u8, ctx.r5.u32); }

namespace rt {
void SetProStreet(bool on, const std::string& data, const std::string& mod) {
  ps::g_path = data, ps::g_mod = mod, ps::g_on = on && !data.empty(), ps::g_trace = getenv("PS_PS_TRACE") != nullptr;
  ps::g_playerRating = -1.f;
}
bool ProStreetIsOn() { return ps::g_on; }
void SetProStreetSteeringFix(bool on) {
  if (ps::g_steeringFix.exchange(on) != on) PS_LOG("mods", "ProStreet handling: Steering Input Fix %s", on ? "on" : "off");
}
void SetProStreetAids(bool brakes, bool stability, bool traction) {
  const int aids = (brakes ? 1 : 0) | (stability ? 2 : 0) | (traction ? 4 : 0);
  if (ps::g_aids.exchange(aids) != aids)
    PS_LOG("mods", "ProStreet handling: ABS %s, stability control %s, traction control %s", brakes ? "on" : "off", stability ? "on" : "off", traction ? "on" : "off");
}
void SetProStreetNoob(int rivals, bool gameGrip, bool hardDamage) {
  const bool grip = ps::g_gameGrip.exchange(gameGrip) != gameGrip, damage = ps::g_hardDamage.exchange(hardDamage) != hardDamage;
  if (ps::g_rivals.exchange(rivals) != rivals || grip || damage)
    PS_LOG("mods", "ProStreet handling: rivals %d, grip %s, damage %s", rivals, gameGrip ? "1.0" : "the mod's", hardDamage ? "hardcore" : "normal");
}
}  // namespace rt
#else
void ProStreetPart(PPCContext&, uint8_t*, uint32_t, uint32_t, uint32_t) {}
void ProStreetMade(PPCContext& __restrict, uint8_t*, bool) {}
void ProStreetGone(uint32_t, bool) {}
void ProStreetVehicle(PPCContext&, uint8_t*, uint32_t) {}
namespace rt {
void SetProStreet(bool, const std::string&, const std::string&) {}
bool ProStreetIsOn() { return false; }
void SetProStreetSteeringFix(bool) {}
void SetProStreetAids(bool, bool, bool) {}
void SetProStreetNoob(int, bool, bool) {}
}  // namespace rt
#endif
