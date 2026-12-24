// Undercover Exposed's colour tables (colour_tables.h). At its start the game goes through the ten of GLOBAL\DYNTEX.BIN one by
// one: of nine it keeps the colours (82752DB0: 32x32x32 times red, green, blue), the tenth becomes a texture (82752D28).
// Each frame it mixes the ones the scene asks for. So the overhaul's are written over a table just before it is
// taken in, and later over what was made of it.
#include "colour_tables.h"

#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#include "../core/log.h"
#include "ppc_config.h"
#include "ppc_recomp_shared.h"
#include "rt.h"
#include "watch.h"

namespace {
constexpr uint32_t kColours = 32 * 32 * 32;
constexpr uint32_t kBytes = 262144;  // 32 squares of 32x32, rows of 64, not tiled; big-endian ARGB
constexpr uint32_t kNight = 0x25A5FEDE;
constexpr uint32_t kDay[] = {0x3A76DB0D, 0xE1E8EA4D, 0x5B55A9C9, 0xD001E435, 0xA2378254, 0x1EA33093, 0x953787DC, 0x60CA5F25, 0xDFBA4A31};
using Colours = std::vector<uint8_t>;  // red, green, blue
Colours g_mine[2];                     // day, night
bool g_on = false;
struct Table {
  uint32_t name;
  uint32_t at;   // the game's copy
  bool texture;  // the tenth: the texture's memory, as in the file
  bool night;
  Colours own;
};
std::vector<Table> g_tables;
std::mutex g_mu;

Colours Take(const uint8_t* argb) {
  Colours c(kColours * 3);
  for (uint32_t i = 0; i < kColours; i++) memcpy(&c[3 * i], argb + 256 * (i / 32) + 4 * (i % 32) + 1, 3);
  return c;
}
void Put(const Colours& c, uint32_t at) {
  rt::WatchHostWrite(at, kBytes);
  for (uint32_t i = 0; i < kColours; i++) memcpy(rt::Host(at + 256 * (i / 32) + 4 * (i % 32) + 1), &c[3 * i], 3);
}

// Before the game takes a table in (r4: its texture): the overhaul's over it. What to remember, for a later change.
bool Before(uint32_t texture, Table& t) {
  if (g_mine[0].empty()) return false;
  const uint32_t name = rt::Ld32(texture + 12), at = rt::Ld32(texture + 80);
  bool day = false;
  for (uint32_t k : kDay) day |= name == k;
  t.night = name == kNight;
  if ((!day && !t.night) || !at) return false;
  t.name = name, t.own = Take(rt::Host(at));
  for (const Table& before : g_tables)  // (one is taken in twice: ours is over it by then)
    if (before.name == name) t.own = before.own;
  if (g_on) Put(g_mine[t.night], at);
  return true;
}
}  // namespace

namespace rt {
void SetColourTables(const std::string& path, bool on) {
  std::lock_guard<std::mutex> l(g_mu);
  g_mine[0].clear(), g_mine[1].clear(), g_tables.clear();
  g_on = on;
  if (path.empty()) return;
  std::vector<uint8_t> file(2 * kBytes);
  FILE* f = fopen(path.c_str(), "rb");
  if (f && fread(file.data(), 1, file.size(), f) == file.size())
    for (int i = 0; i < 2; i++) g_mine[i] = Take(file.data() + i * kBytes);
  else
    PS_LOG("mods", "colour tables: can't read %s", path.c_str());
  if (f) fclose(f);
}

void ChangeColourTables(bool on) {
  std::lock_guard<std::mutex> l(g_mu);
  if (g_mine[0].empty() || on == g_on) return;
  g_on = on;
  for (const Table& t : g_tables) {
    const Colours& c = on ? g_mine[t.night] : t.own;
    if (t.texture) Put(c, t.at);
    else memcpy(rt::Host(t.at), c.data(), c.size());
  }
  PS_LOG("mods", "colour tables: %zu, %s", g_tables.size(), on ? "the overhaul's" : "the game's");
}
}  // namespace rt

PPC_FUNC_IMPL(__imp__sub_82752DB0);
PPC_FUNC(sub_82752DB0) {
  Table t{0, 0, false, false, {}};
  std::lock_guard<std::mutex> l(g_mu);
  const bool known = Before(ctx.r4.u32, t);
  __imp__sub_82752DB0(ctx, base);
  if (known && (t.at = ctx.r3.u32)) g_tables.push_back(std::move(t));
}

PPC_FUNC_IMPL(__imp__sub_82752D28);
PPC_FUNC(sub_82752D28) {
  const uint32_t mixer = ctx.r3.u32;
  Table t{0, 0, true, false, {}};
  std::lock_guard<std::mutex> l(g_mu);
  const bool known = Before(ctx.r4.u32, t);
  __imp__sub_82752D28(ctx, base);
  const uint32_t header = rt::Ld32(mixer + 96);
  if (known && header && (t.at = rt::Ld32(header + 32) & 0x1FFFF000)) t.at |= 0xA0000000, g_tables.push_back(std::move(t));
}
