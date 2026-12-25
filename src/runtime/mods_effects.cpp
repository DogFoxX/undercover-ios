// What the game has worked out once from its databases, and keeps: after a change of the overhaul's options (mods.cpp,
// ModsFrame) its own routines work it out again. Without this a nitrous flame, a car's paint or a lamp's flare that has been on
// screen once would stay as it was until the next start.
#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

#include "../core/log.h"
#include "mods.h"
#include "mods_live.h"
#include "rt.h"

PPC_FUNC(sub_8277B858);  // an emitter's colours and sizes over its life, from its record
PPC_FUNC(sub_82735020);  // a car material's numbers for the shaders (r3), from its record (r4: the key)
PPC_FUNC_IMPL(__imp__sub_8277D988);
PPC_FUNC_IMPL(__imp__sub_8277BAF8);
PPC_FUNC_IMPL(__imp__sub_82774FD8);
PPC_FUNC_IMPL(__imp__sub_8277A488);
PPC_FUNC_IMPL(__imp__sub_828E31A8);
PPC_FUNC_IMPL(__imp__sub_828E37D8);
PPC_FUNC_IMPL(__imp__sub_82735FC8);
PPC_FUNC_IMPL(__imp__sub_827434C0);
PPC_FUNC_IMPL(__imp__sub_8278B650);

namespace {
using rt::Ld32;
using rt::St32;
constexpr uint32_t kEmitter = 0xB30B18AF, kCarMaterial = 0x407B81C8, kFlare = 0xC7C5806D;
constexpr uint32_t kMaterials = 0x831BAF3C;    // the list of all car materials: +0 the next, +12 the numbers, +32 the key
constexpr uint32_t kMakeFlares = 0x831A9974;   // not 0: the table of flares is made from the records in the next frame (82738CB8)

struct Emitter {
  uint32_t object, record;
  bool lit;
  uint8_t light[16];  // what the game last multiplied its colours by (smoke by the scene's light)
};
struct Paint {  // of a part of one car: mixed from the materials
  uint32_t object, material;
  double a, b;
  uint32_t how;
  uint8_t colour[20];
};
struct Shader {  // a world material's numbers
  uint32_t reference, cls, key, to;
};
std::vector<Emitter> g_emitters;
std::vector<Paint> g_paints;
std::vector<Shader> g_shaders;
std::mutex g_mu;

void Keep(const Paint& p) {
  std::lock_guard<std::mutex> l(g_mu);
  for (Paint& q : g_paints)
    if (q.object == p.object) return void(q = p);
  g_paints.push_back(p);
}
bool Has(const std::vector<moddb::Name>& changed, uint32_t cls) {
  return std::any_of(changed.begin(), changed.end(), [cls](const moddb::Name& n) { return n.cls == cls; });
}
}  // namespace

namespace moddb {
void ForgetEffects() {
  std::lock_guard<std::mutex> l(g_mu);
  g_emitters.clear(), g_paints.clear(), g_shaders.clear();
}

void RemakeEffects(PPCContext& ctx, uint8_t* base, const std::vector<Name>& changed) {
  PPCContext c = ctx;
  c.r1.u64 = (ctx.r1.u32 - 256) & ~15u;
  const uint32_t colour = c.r1.u32 + 160;
  uint32_t emitters = 0, materials = 0, paints = 0, shaders = 0;
  if (Has(changed, kEmitter)) {
    std::lock_guard<std::mutex> l(g_mu);
    for (const Emitter& e : g_emitters) {
      if (Ld32(e.object) != e.record) continue;
      PPCContext d = c;
      d.r3.u64 = e.object;
      sub_8277B858(d, base), emitters++;
      if (!e.lit) continue;
      memcpy(rt::Host(colour), e.light, sizeof e.light);
      d = c, d.r3.u64 = e.object, d.r4.u64 = colour;
      __imp__sub_8277BAF8(d, base);
    }
  }
  if (Has(changed, kCarMaterial)) {
    // (As 827372D8 does it, which also sets a number of the renderer's.)
    for (uint32_t m = Ld32(kMaterials); m && m != kMaterials && materials < 4096; m = Ld32(m), materials++) {
      PPCContext d = c;
      d.r3.u64 = Ld32(m + 12), d.r4.u64 = Ld32(m + 32);
      sub_82735020(d, base);
    }
    std::vector<Paint> all;
    {
      std::lock_guard<std::mutex> l(g_mu);
      all = g_paints;
    }
    for (const Paint& p : all) {
      if (Ld32(p.object) != p.material) continue;
      memcpy(rt::Host(colour), p.colour, sizeof p.colour);
      PPCContext d = c;
      d.r3.u64 = p.object, d.r4.u64 = p.object + 4, d.r5.u64 = colour, d.r8.u64 = p.how, d.f1.f64 = p.a, d.f2.f64 = p.b;
      __imp__sub_828E31A8(d, base), paints++;
    }
  }
  const bool flares = Has(changed, kFlare);
  if (flares) St32(kMakeFlares, 1);
  {
    std::lock_guard<std::mutex> l(g_mu);
    for (const Shader& s : g_shaders) {
      if (std::none_of(changed.begin(), changed.end(), [&s](const Name& n) { return n.cls == s.cls && n.key == s.key; })) continue;
      if (Ld32(s.reference) != s.cls || Ld32(s.reference + 4) != s.key || Ld32(s.reference + 112) != s.to) continue;
      PPCContext d = c;
      d.r3.u64 = s.reference, d.r4.u64 = s.to;
      __imp__sub_827434C0(d, base), shaders++;
    }
  }
  if (emitters || materials || shaders || flares)
    PS_LOG("mods", "worked out again: %u effects, %u car materials, %u paints, %u materials of the world%s", emitters, materials, paints, shaders,
           flares ? ", flares" : "");
}
}  // namespace moddb

// An effect's emitter (r3 the object, r4 the record): made when it is first shown.
PPC_FUNC(sub_8277D988) {
  const uint32_t object = ctx.r3.u32;
  __imp__sub_8277D988(ctx, base);
  if (!rt::ModsAreOn() || !Ld32(object)) return;
  std::lock_guard<std::mutex> l(g_mu);
  for (Emitter& e : g_emitters)
    if (e.object == object) return void(e = {object, Ld32(object), false, {}});
  g_emitters.push_back({object, Ld32(object), false, {}});
}
PPC_FUNC(sub_8277BAF8) {  // its colours times r4
  const uint32_t object = ctx.r3.u32;
  uint8_t light[16];
  memcpy(light, rt::Host(ctx.r4.u32), sizeof light);
  __imp__sub_8277BAF8(ctx, base);
  std::lock_guard<std::mutex> l(g_mu);
  for (Emitter& e : g_emitters)
    if (e.object == object) e.lit = true, memcpy(e.light, light, sizeof light);
}

// Mixes a paint (r3 the object, r4 its reference, r5 its colour, f1, f2, r8). The colour is kept by value: a copy has none.
PPC_FUNC(sub_828E31A8) {
  Paint p{ctx.r3.u32, 0, ctx.f1.f64, ctx.f2.f64, ctx.r8.u32, {}};
  const bool own = rt::ModsAreOn() && ctx.r4.u32 == p.object + 4;
  if (own) memcpy(p.colour, rt::Host(ctx.r5.u32), sizeof p.colour);
  __imp__sub_828E31A8(ctx, base);
  if (own && (p.material = Ld32(p.object))) Keep(p);
}
PPC_FUNC(sub_828E37D8) {  // r3 becomes a copy of r4
  const uint32_t to = ctx.r3.u32, from = ctx.r4.u32;
  __imp__sub_828E37D8(ctx, base);
  if (!rt::ModsAreOn() || !Ld32(to)) return;
  Paint p{};
  {
    std::lock_guard<std::mutex> l(g_mu);
    const auto at = std::find_if(g_paints.begin(), g_paints.end(), [from](const Paint& q) { return q.object == from && q.material == Ld32(from); });
    if (at == g_paints.end()) return;
    p = *at;
  }
  p.object = to, p.material = Ld32(to);
  Keep(p);
}
PPC_FUNC(sub_82735FC8) {  // a material's end
  const uint32_t material = ctx.r3.u32;
  __imp__sub_82735FC8(ctx, base);
  std::lock_guard<std::mutex> l(g_mu);
  g_paints.erase(std::remove_if(g_paints.begin(), g_paints.end(), [material](const Paint& p) { return p.material == material; }), g_paints.end());
}

// Gives a world material (r4) the numbers of a record (r3: its class and key, in the object at -16, whose +128 is r4).
PPC_FUNC(sub_827434C0) {
  const Shader s{ctx.r3.u32, Ld32(ctx.r3.u32), Ld32(ctx.r3.u32 + 4), ctx.r4.u32};
  __imp__sub_827434C0(ctx, base);
  if (!rt::ModsAreOn()) return;
  std::lock_guard<std::mutex> l(g_mu);
  for (Shader& q : g_shaders)
    if (q.reference == s.reference) return void(q = s);
  g_shaders.push_back(s);
}
PPC_FUNC(sub_8278B650) {  // such an object's end
  const uint32_t reference = ctx.r3.u32 + 16;
  __imp__sub_8278B650(ctx, base);
  std::lock_guard<std::mutex> l(g_mu);
  g_shaders.erase(std::remove_if(g_shaders.begin(), g_shaders.end(), [reference](const Shader& s) { return s.reference == reference; }), g_shaders.end());
}

// The nitrous flame is drawn as a strip whose corners have a colour of four bytes: the game packs it for a processor that
// has the lowest byte first (as a PC), and reads it byte by byte. So on the console red changes places with the opacity, and
// green with blue. The game's own colours stay as the console shows them. A mod's were picked on a PC, where its yellow is
// yellow (here it was violet): those are read as there.
namespace {
constexpr uint32_t kFlames[2] = {0x78F47BF0, 0xFB75C5EE};  // emcar_nos_fire, emcar_nos_fire2
constexpr uint32_t kColours = 268;                         // in an emitter's values: the fourth first
constexpr uint32_t kGames[2][4] = {{0, 0x634426FF, 0xFF6363FF, 0xFFFFFFFF}, {0, 0x630D017F, 0xFFD50D7F, 0x1808FFFF}};
thread_local bool t_modsFlame = false;

bool ModsFlames() {
  for (int i = 0; i < 2; i++) {
    const uint32_t record = moddb::LiveRecord(kEmitter, kFlames[i]), values = record ? Ld32(record + 24) : 0;
    for (int k = 0; values && k < 4; k++)
      if (Ld32(values + kColours + 4 * k) != kGames[i][k]) return true;
  }
  return false;
}
}  // namespace

PPC_FUNC(sub_82774FD8) {  // draws such a strip (r3: +3444 its emitter)
  const uint32_t emitter = Ld32(ctx.r3.u32 + 3444), record = emitter && rt::ModsAreOn() ? Ld32(emitter) : 0, key = record ? Ld32(record + 16) : 0;
  t_modsFlame = (key == kFlames[0] || key == kFlames[1]) && ModsFlames();
  __imp__sub_82774FD8(ctx, base);
  t_modsFlame = false;
}
PPC_FUNC(sub_8277A488) {  // a piece of it: r4 four corners, their colours at +128
  if (t_modsFlame)
    for (uint32_t at = ctx.r4.u32 + 128; at < ctx.r4.u32 + 144; at += 4) St32(at, __builtin_bswap32(Ld32(at)));
  __imp__sub_8277A488(ctx, base);
}
