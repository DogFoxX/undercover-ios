// A mod's new cars: their car types, parts and collision shapes. The disc has these for all cars in
// GLOBALB.LZC; the game keeps loaded ones in lists, so ours go in as its own are loaded. They are in
// the cars' pack (files.h, SetModFiles) as "tables\cars" (src/modbuild/car_tables.cpp): 'PSCT', where the
// three chunks start, the chunks (headers big-endian, as the game has them by then). The cars to sell are
// in mods.dat (ModShop).
//
// And their files' headers. The game has those of all the disc's cars in one file (GLOBAL\CARHEADERSMEMORYFILE.BIN)
// and doesn't read them from the cars' own files: a mod's file for a car the disc has too needs its own.
#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../core/log.h"
#include "files.h"
#include "mods.h"
#include "ppc_config.h"
#include "ppc_recomp_shared.h"
#include "rt.h"

namespace {

constexpr uint32_t kTypes = 0x34600, kParts = 0x80034602, kShapes = 0x8003B900;
uint32_t g_at = 0;                              // our tables in guest memory
uint32_t g_partsOf = 0, g_shapesOf = 0;         // the game's own chunks ours went with
std::mutex g_headerMu;
std::map<std::string, uint32_t> g_headers;      // by file, 0: the disc's own

uint32_t Le(uint32_t at) {
  uint32_t v;
  memcpy(&v, rt::Host(at), 4);
  return v;
}
// Our chunk of that kind, 0 without new cars.
uint32_t Mine(uint32_t kind) {
  return !g_at ? 0 : g_at + Le(g_at + (kind == kTypes ? 4 : kind == kParts ? 8 : 12));
}
// The game changes them as it loads them: a fresh copy each time the car types come (the first of the three).
void Read() {
  g_at = g_partsOf = g_shapesOf = 0;
  {
    std::lock_guard<std::mutex> l(g_headerMu);
    g_headers.clear();  // (the last session's guest memory is gone)
  }
  const std::vector<uint8_t> data = rt::ReadModFile("tables\\cars");
  if (data.size() < 32 || memcmp(data.data(), "PSCT", 4)) return;
  g_at = rt::Alloc(rt::Region::Virtual, uint32_t(data.size()));
  if (!g_at) return PS_LOG("mods", "new cars: no memory for %zu KiB", data.size() >> 10);
  memcpy(rt::Host(g_at), data.data(), data.size());
  PS_LOG("mods", "new cars: tables, %zu KiB", data.size() >> 10);
}

}  // namespace

// Car types and parts (r3 the chunk): ours hold all of the disc's too.
PPC_FUNC_IMPL(__imp__sub_828AE518);
PPC_FUNC(sub_828AE518) {
  const uint32_t chunk = ctx.r3.u32, kind = rt::Ld32(chunk);
  if (kind == kTypes) Read();
  if (kind == kTypes || kind == kParts) {
    if (const uint32_t mine = Mine(kind)) {
      if (kind == kParts) g_partsOf = chunk;
      ctx.r3.u64 = mine;
    }
  }
  __imp__sub_828AE518(ctx, base);
}
PPC_FUNC_IMPL(__imp__sub_828AEC80);
PPC_FUNC(sub_828AEC80) {
  if (g_partsOf && ctx.r3.u32 == g_partsOf) ctx.r3.u64 = Mine(kParts), g_partsOf = 0;
  __imp__sub_828AEC80(ctx, base);
}
// Collision shapes: the disc's, then ours.
PPC_FUNC_IMPL(__imp__sub_82691880);
PPC_FUNC(sub_82691880) {
  const uint32_t chunk = ctx.r3.u32;
  const PPCRegister r3 = ctx.r3;
  __imp__sub_82691880(ctx, base);
  if (rt::Ld32(chunk) != kShapes || !Mine(kShapes) || g_shapesOf) return;
  g_shapesOf = chunk;
  const PPCRegister result = ctx.r3;
  ctx.r3 = r3, ctx.r3.u64 = Mine(kShapes);
  __imp__sub_82691880(ctx, base);
  ctx.r3 = result;
}
PPC_FUNC_IMPL(__imp__sub_82691958);
PPC_FUNC(sub_82691958) {
  if (g_shapesOf && ctx.r3.u32 == g_shapesOf) {
    const PPCRegister r3 = ctx.r3;
    ctx.r3.u64 = Mine(kShapes), g_shapesOf = 0;
    __imp__sub_82691958(ctx, base);
    ctx.r3 = r3;
  }
  __imp__sub_82691958(ctx, base);
}

// The ordinary cars of a career (the shop's among them) are put in its list as it starts (8237FA70). A
// career from before the mod gets them as it is loaded (r3: 1 when it was). Without the mod the game takes
// out of a loaded career what it has no data for, by itself (82380640).
PPC_EXTERN_FUNC(sub_8237DED8);  // a free place in the list (r3), 0: full
PPC_EXTERN_FUNC(sub_823814C0);  // fills in the rest
PPC_FUNC_IMPL(__imp__sub_82486990);
PPC_FUNC(sub_82486990) {
  __imp__sub_82486990(ctx, base);
  if (!ctx.r3.u8 || !g_at) return;
  constexpr uint32_t kList = 330, kSize = 28;
  const PPCRegister result = ctx.r3;
  const uint32_t cars = rt::Ld32(0x831E3D10) + 136;
  uint32_t added = 0;
  for (const auto& [shop, car] : rt::ModShop()) {
    bool there = false;
    for (uint32_t k = 0; k < kList && !there; k++) {
      const uint32_t c = cars + k * kSize;  // +0 its number (-1: free), +8 the car, +16 kind, +20 the player's own: which
      there = rt::Ld32(c) != 0xFFFFFFFF && rt::Ld32(c + 8) == car && !(rt::Ld32(c + 16) & 0x18) && rt::Ld8(c + 20) == 0xFF;
    }
    if (there) continue;
    ctx.r3.u64 = cars;
    sub_8237DED8(ctx, base);
    const uint32_t c = ctx.r3.u32;
    if (!c) break;
    rt::St32(c + 4, shop), rt::St32(c + 8, car);
    sub_823814C0(ctx, base);
    added++;
  }
  if (added) PS_LOG("mods", "new cars: %u added to this career", added);
  ctx.r3 = result;
}

// The header kept for a car's file (r3 its path): 20 bytes, the name's hash, the header's place, the file's size, the header's
// size, where it is in memory. 0: none is kept, the game reads the file's own.
PPC_FUNC_IMPL(__imp__sub_826312B0);
PPC_FUNC(sub_826312B0) {
  const char* path = reinterpret_cast<const char*>(rt::Host(ctx.r3.u32));
  std::string name(path, strnlen(path, 80));
  __imp__sub_826312B0(ctx, base);
  const uint32_t disc = ctx.r3.u32;
  if (!disc || !g_at) return;
  for (char& c : name) c = char(tolower(uint8_t(c)));
  std::lock_guard<std::mutex> l(g_headerMu);
  auto it = g_headers.find(name);
  if (it == g_headers.end()) {
    uint32_t mine = 0;
    uint64_t size = 0;
    const std::vector<uint8_t> d = rt::ReadModFile(name, 1 << 20, &size);
    // It ends where the first of the file's parts starts: their table is in it, 24 bytes each, +4 the place.
    auto word = [&](size_t o) { uint32_t v; memcpy(&v, &d[o], 4); return v; };
    uint32_t end = 0xFFFFFFFF;
    for (size_t o = 0; o + 8 <= d.size() && end == 0xFFFFFFFF; o += 4) {
      if (word(o) != 0x134004 && word(o) != 0x33310003) continue;
      const uint32_t n = word(o + 4);
      if (!n || n % 24 || n > d.size() - o - 8) continue;
      for (uint32_t i = 0; i < n; i += 24) end = std::min(end, word(o + 8 + i + 4));
    }
    end &= ~15u;
    if (end <= d.size() && (mine = rt::Alloc(rt::Region::Virtual, end + 64))) {
      memcpy(rt::Host(mine + 32), d.data(), end);
      rt::St32(mine, rt::Ld32(disc)), rt::St32(mine + 4, 32), rt::St32(mine + 8, uint32_t(size)), rt::St32(mine + 12, end), rt::St32(mine + 16, mine + 32);
    } else if (!d.empty()) {
      PS_LOG("mods", "new cars: no header for %s", name.c_str());
    }
    it = g_headers.emplace(name, mine).first;
  }
  if (it->second) ctx.r3.u64 = it->second;
}
