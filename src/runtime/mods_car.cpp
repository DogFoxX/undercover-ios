// The player's car after a change of the overhaul's options (mods.cpp, ModsFrame). As a car is made, the game works out a
// record for it alone from its model's: the stock and the fully tuned values mixed by the upgrades and sliders (828B90C0:
// r3 what is fitted, r4 {record, layout, -, flags} of the car, whose reference F1E1032A leads to the values). The car's
// parts read that one. So the game works it out once more, and what is new in it goes over the one in use.
#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

#include "../core/log.h"
#include "mods.h"
#include "mods_live.h"
#include "mw_physics.h"
#include "rt.h"

PPC_FUNC(sub_82272150);  // a field's data: record, field, which element
PPC_FUNC(sub_82275838);  // {record, layout, ...} from a reference
PPC_FUNC(sub_82270518);  // one user less
PPC_FUNC(sub_826F9C10);  // an engine's shift points and peak torque, from its values
PPC_FUNC_IMPL(__imp__sub_828B90C0);
PPC_FUNC(sub_826E6ED8);  // a chassis' springs, tyres, brakes, drag and so on, from its values
PPC_FUNC(sub_826D3B60);  // a body's mass (f1)
PPC_FUNC(sub_826D4A80);  // how hard it is to turn (r4: three numbers)
PPC_FUNC_IMPL(__imp__sub_826F8B38);
PPC_FUNC_IMPL(__imp__sub_826E1F50);

namespace {
using rt::Ld16;
using rt::Ld32;
using rt::St32;
constexpr uint32_t kCar = 0x4A97EC8F, kValues = 0xF1E1032A;
constexpr uint32_t kFittedBytes = 8192;  // (looked at up to 6936)
constexpr uint32_t kMass = 2816;  // in a car's values
uint32_t g_fitted = 0;

struct Made {
  uint32_t record, key, model;  // the car's own record, its key, its model's key
  uint32_t how;
  std::vector<uint8_t> fitted;  // (what the game had there: gone once the car is made)
};
std::vector<Made> g_made;
std::vector<uint32_t> g_engines;  // the game's objects of them, some gone
std::vector<uint32_t> g_chassis;
constexpr uint32_t kEngineValues = 308, kChassisTable = 0x8213F888, kChassisValues = 1152, kBodyTable = 0x8213E650;
std::mutex g_mu;

uint32_t Data(PPCContext& ctx, uint8_t* base, uint32_t record, uint32_t field, uint32_t n) {
  PPCContext c = ctx;
  c.r3.u64 = record, c.r4.u64 = field, c.r5.u64 = n;
  sub_82272150(c, base);
  return c.r3.u32;
}
void Open(PPCContext& ctx, uint8_t* base, uint32_t to, uint32_t reference) {
  PPCContext c = ctx;
  c.r3.u64 = to, c.r4.u64 = reference, c.r5.u64 = 0;
  sub_82275838(c, base);
}
void Close(PPCContext& ctx, uint8_t* base, uint32_t record) {
  if (!record) return;
  PPCContext c = ctx;
  c.r3.u64 = record, c.r4.u64 = 0;
  sub_82270518(c, base);
}
// The record that a car's reference to its values leads to; null if it isn't one of its own.
uint32_t ValuesOf(PPCContext& ctx, uint8_t* base, uint32_t car) {
  const uint32_t reference = Data(ctx, base, car, kValues, 0);
  const uint32_t values = reference ? moddb::LiveRecord(kValues, Ld32(reference + 4)) : 0;
  return values && !Ld32(values + 28) ? values : 0;  // (+28: the database it is from)
}

// All the values of such a record are in its fixed part (it has no table), curves with memory of their own among them. So
// the two records change places: what goes with `other` when it is closed is then what the car had.
uint32_t Exchange(uint32_t other, uint32_t mine, bool mwPhysics) {
  const uint32_t a = Ld32(other + 24), b = Ld32(mine + 24), parent = Ld32(mine + 12);
  if (!a || !b || a == b || Ld16(other + 6) || Ld16(mine + 6) || (parent && Ld32(parent + 24) == b)) return 0;
  uint32_t n = 0, end = 0;
  for (const moddb::ClassDef& c : moddb::g_classes)
    for (uint32_t i = 0; c.key == kValues && i < c.count; i++)
      if (const moddb::FieldDef& f = moddb::g_fields[c.first + i]; f.flags & moddb::kInLayout)
        end = std::max(end, f.offset + (f.flags & moddb::kArray ? 8u + f.size * f.max : f.size));
  // (the first three: how hard the car is to turn, which MW Physics has written there)
  for (uint32_t o = mwPhysics ? 12 : 0; o + 4 <= end; o += 4) {
    const uint32_t x = Ld32(a + o), y = Ld32(b + o);
    if (x != y) St32(a + o, y), St32(b + o, x), n++;
  }
  return n;
}
float LdF(uint32_t at) {
  const uint32_t v = Ld32(at);
  float f;
  memcpy(&f, &v, 4);
  return f;
}
void StF(uint32_t at, float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  St32(at, v);
}
// A chassis of the game's own that goes by this record; 0: none (MW Physics' has another table).
uint32_t ChassisOf(uint32_t values) {
  for (uint32_t chassis : g_chassis)
    if (Ld32(chassis) == kChassisTable && Ld32(chassis + kChassisValues) == values) return chassis;
  return 0;
}
// The engines that go by this record work out again what they keep of it. (Several kinds: their tables of functions are in the
// program's data. MW Physics' has a table of ours, and its own values.)
void RetuneEngines(PPCContext& ctx, uint8_t* base, uint32_t values) {
  for (uint32_t engine : g_engines) {
    if (Ld32(engine) >> 20 != 0x821 || Ld32(engine + kEngineValues) != values) continue;
    PPCContext c = ctx;
    c.r3.u64 = engine;
    sub_826F9C10(c, base);
  }
}
// And the chassis: the game has a routine for just that, and nothing that calls it. It starts the wheels' movement anew as
// well, which goes on here: at these places of each wheel's (first, distance to the next wheel's).
void RetuneChassis(PPCContext& ctx, uint8_t* base, uint32_t chassis) {
  constexpr uint32_t kMoving[][2] = {{2844, 208}, {2848, 208}, {2872, 208}, {3940, 52}, {3944, 52}, {3948, 52}, {3960, 52}, {3964, 52},
                                     {4144, 1},   {4148, 4},   {4176, 16},  {4180, 16}, {4184, 16}, {4240, 4}};
  uint8_t kept[5120];
  uint8_t* const at = rt::Host(chassis);
  memcpy(kept, at, sizeof kept);
  PPCContext c = ctx;
  c.r3.u64 = chassis, c.r4.u64 = chassis + kChassisValues;
  sub_826E6ED8(c, base);
  for (const auto& [first, next] : kMoving)
    for (uint32_t w = 0; w < 4; w++) memcpy(at + first + w * next, kept + first + w * next, next == 1 ? 1 : 4);
  memcpy(at + 1240, kept + 1240, 4);
}
// The body: its mass, and what it takes to turn it about each axis, which is its box's times mass times the record's first
// three. `before`: those three and the mass as they were. +144: from the body's own record, a copy too.
void RetuneBody(PPCContext& ctx, uint8_t* base, uint32_t chassis, uint32_t layout, const float before[4]) {
  const uint32_t body = Ld32(chassis + 88);
  if (!body || Ld32(body) != kBodyTable) return;
  const float mass = LdF(layout + kMass), scale = before[3] > 0 ? mass / before[3] : 1;
  PPCContext c = ctx;
  c.r1.u64 = (ctx.r1.u32 - 160) & ~15u;
  const uint32_t three = c.r1.u32 + 96;
  bool turns = false;
  for (uint32_t i = 0; i < 3; i++) {
    const float now = before[i] > 0 ? LdF(layout + 4 * i) / before[i] * scale : 1;
    StF(three + 4 * i, LdF(body + 112 + 4 * i) * now);
    turns |= now != 1;
  }
  if (mass > 0 && mass != before[3]) {
    PPCContext d = c;
    d.r3.u64 = body, d.f1.f64 = mass;
    sub_826D3B60(d, base);
  }
  if (turns) {
    PPCContext d = c;
    d.r3.u64 = body, d.r4.u64 = three;
    sub_826D4A80(d, base);
  }
  const uint32_t owner = Ld32(body + 40), record = owner ? Ld32(owner + 104) : 0;
  if (record) St32(body + 144, Ld32(record + 168));
}
}  // namespace

namespace moddb {
void ForgetCars() {
  std::lock_guard<std::mutex> l(g_mu);
  g_made.clear(), g_engines.clear(), g_chassis.clear(), g_fitted = 0;
}

uint32_t RemakeCars(PPCContext& ctx, uint8_t* base) {
  uint32_t changed = 0, cars = 0;
  std::lock_guard<std::mutex> l(g_mu);
  g_made.erase(std::remove_if(g_made.begin(), g_made.end(), [](const Made& m) { return LiveRecord(kCar, m.key) != m.record; }), g_made.end());
  PPCContext c = ctx;
  c.r1.u64 = (ctx.r1.u32 - 256) & ~15u;
  const uint32_t reference = c.r1.u32 + 128, car = c.r1.u32 + 160;
  for (const Made& m : g_made) {
    const uint32_t values = ValuesOf(c, base, m.record);
    if (!values) continue;
    if (!g_fitted && !(g_fitted = rt::Alloc(rt::Region::Virtual, kFittedBytes))) break;
    memcpy(rt::Host(g_fitted), m.fitted.data(), kFittedBytes);
    St32(reference, kCar), St32(reference + 4, m.model), St32(reference + 8, 0);
    Open(c, base, car, reference);
    PPCContext d = c;
    d.r3.u64 = g_fitted, d.r4.u64 = car, d.r5.u64 = m.how;
    __imp__sub_828B90C0(d, base);
    const uint32_t made = Ld32(car), better = made ? ValuesOf(c, base, made) : 0;
    if (d.r3.u32 & 0xFF && better && better != values) {
      const uint32_t layout = Ld32(values + 24), chassis = ChassisOf(values);
      const float before[4] = {LdF(layout), LdF(layout + 4), LdF(layout + 8), LdF(layout + kMass)};
      if (const uint32_t n = Exchange(better, values, rt::MwPhysicsIsOn() && !chassis)) {
        changed += n, RetuneEngines(c, base, values);
        if (chassis) RetuneChassis(c, base, chassis), RetuneBody(c, base, chassis, layout, before);
      }
      cars++;
    }
    Close(c, base, made);
  }
  if (cars) PS_LOG("mods", "%u cars worked out again: %u values changed", cars, changed);
  return changed;
}
}  // namespace moddb

PPC_FUNC(sub_828B90C0) {
  const uint32_t fitted = ctx.r3.u32, car = ctx.r4.u32, how = ctx.r5.u32, before = Ld32(car), model = before ? Ld32(before + 16) : 0;
  __imp__sub_828B90C0(ctx, base);
  const uint32_t record = Ld32(car);
  if (!rt::ModsAreOn() || !model || !(ctx.r3.u32 & 0xFF) || !record || record == before) return;
  std::lock_guard<std::mutex> l(g_mu);
  if (g_made.size() >= 256) g_made.erase(g_made.begin(), g_made.begin() + 128);
  g_made.push_back({record, Ld32(record + 16), model, how, {rt::Host(fitted), rt::Host(fitted) + kFittedBytes}});
}

namespace {
void Remember(std::vector<uint32_t>& of, uint32_t object) {
  if (!rt::ModsAreOn()) return;
  std::lock_guard<std::mutex> l(g_mu);
  if (std::find(of.begin(), of.end(), object) != of.end()) return;
  if (of.size() >= 256) of.erase(of.begin());
  of.push_back(object);
}
}  // namespace
PPC_FUNC(sub_826F8B38) {
  const uint32_t engine = ctx.r3.u32;
  __imp__sub_826F8B38(ctx, base);
  Remember(g_engines, engine);
}
PPC_FUNC(sub_826E1F50) {
  const uint32_t chassis = ctx.r3.u32;
  __imp__sub_826E1F50(ctx, base);
  Remember(g_chassis, chassis);
}
