// The cheats of the launcher's Cheats tab. Each changes what one of the game's
// own routines does (addresses: recomp/NOTES.md, "Cheats"); with a cheat off its
// routines run as they are.
#include "cheats.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "rt.h"

namespace {

rt::CheatChoice g_on;
std::atomic<int32_t> g_setCash{-1};
std::atomic<bool> g_cashWasSet{false};
// The player's car (its ISimable), as of the game's last frame; 0 without one. The
// physics' threads compare with it, so they needn't call into the game.
std::atomic<uint32_t> g_player{0};

constexpr uint32_t kCareer = 0x832AA4D0;    // the career's address is here, 0 without one
constexpr uint32_t kRace = 0x83778D6C;      // the race status', 0 outside events
constexpr uint32_t kRaceTable = 0x8211D000;
constexpr uint32_t kPlayers = 0x837C455C;   // the array of players (IPlayer); how many is at +8
constexpr uint32_t kTicks = 0x8327A1E0;     // the game's clock, 64 bits
constexpr uint32_t kEvadeNow = 0x832A93CB;  // the developers' own switch, never set by the game
constexpr uint32_t kVehicle = 0x821E7AD8;   // the interface every vehicle has
constexpr uint32_t kBodyPart = 0x8213E728;  // what the physics' bodies of the game's objects start with
constexpr uint32_t kCash = 0x402FD74F;      // the cash's key in the database's UserData
constexpr uint32_t kUserData = 0x820F2FA8, kUDKey = 0x820F2FA0, kUDValue = 0x820F2F98;  // names, in the program

float LdF(uint32_t a) {
  PPCRegister r;
  r.u32 = rt::Ld32(a);
  return r.f32;
}
void StF(uint32_t a, float v) {
  PPCRegister r;
  r.f32 = v;
  rt::St32(a, r.u32);
}

// Calls a game routine from a hook, on a copy of the registers: the hooked routine's
// arguments stay as they are. (The rounding mode is the thread's, so that comes back.)
template <class... A>
uint32_t Ask(PPCContext& ctx, uint8_t* base, PPCFunc* fn, A... args) {
  if (!fn) return 0;
  PPCContext c = ctx;
  PPCRegister* regs[] = {&c.r3, &c.r4, &c.r5, &c.r6, &c.r7, &c.r8, &c.r9, &c.r10};
  size_t i = 0;
  ((regs[i++]->s64 = int64_t(args)), ...);
  fn(c, base);
  ctx.fpscr = c.fpscr;
  return c.r3.u32;
}
// The same for an object's own routine, by its place in the object's table.
template <class... A>
uint32_t AskObject(PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t place, A... args) {
  return Ask(ctx, base, rt::LookupFunction(rt::Ld32(rt::Ld32(object) + place)), object, args...);
}

bool IsPlayer(uint32_t simable) { return simable && simable == g_player.load(std::memory_order_relaxed); }
// A car's parts (engine, driver...) and its body have the car at +0x2C.
bool PartOfPlayer(uint32_t part) { return part && IsPlayer(rt::Ld32(part + 0x2C)); }
// Who a pursuit is after.
bool PursuitOfPlayer(uint32_t pursuit) { return PartOfPlayer(rt::Ld32(pursuit + 0xCC)); }

bool IsVehicle(uint32_t simable) {
  const uint32_t list = rt::Ld32(simable + 4);  // its interfaces: sorted pairs of name and object
  if (!list) return false;
  for (uint32_t p = rt::Ld32(list), end = rt::Ld32(list + 4); p < end; p += 8)
    if (rt::Ld32(p) == kVehicle) return true;
  return false;
}

uint32_t Race() {
  const uint32_t race = rt::Ld32(kRace);
  return race && rt::Ld32(race) == kRaceTable ? race : 0;
}

#ifndef __APPLE__
// PS_CHEATS_TRACE=1: each second, what the cheats change, for comparing runs.
const bool g_trace = getenv("PS_CHEATS_TRACE") != nullptr;
std::atomic<uint32_t> g_engine{0}, g_speedbreaker{0}, g_driver{0}, g_pursuit{0};
#define SEEN(which, address) (which = (address))
#else
#define SEEN(which, address) ((void)0)
#endif

// The log says once in a run that a cheat did something.
void Did(std::atomic<bool>& said, const char* what) {
  if (!said.exchange(true)) PS_LOG("cheats", "%s", what);
}
#define DID(what)                       \
  do {                                  \
    static std::atomic<bool> said{false}; \
    Did(said, what);                    \
  } while (0)

void LogOn(const rt::CheatChoice& c) {
  std::string on;
  auto add = [&](bool is, const std::string& name) {
    if (is) on += (on.empty() ? "" : ", ") + name;
  };
  add(c.infiniteCash, "Infinite Cash");
  add(c.infiniteNitrous, "Infinite Nitrous");
  add(c.infiniteSpeedbreaker, "Infinite Speedbreaker");
  add(c.instantEvade, "Instant Evade");
  add(c.neverBusted, "Never Get Busted");
  add(c.maxHeat, "Max Heat");
  add(c.winRaces, "Win Every Race");
  add(c.freezeTimers, "Freeze Timers");
  add(c.ghost, "Ghost Mode");
  add(c.freeCars, "Free Cars & Upgrades");
  add(c.unlockCars, "Unlock All Cars");
  add(c.unlockParts, "Unlock All Parts");
  add(c.costToState != 1, "Cost-to-State " + std::to_string(int(c.costToState)) + "x");
  add(c.reputation != 1, "Rep " + std::to_string(int(c.reputation)) + "x");
  PS_LOG("cheats", "on: %s", on.empty() ? "none" : on.c_str());
}

}  // namespace

void rt::SetCheats(const CheatChoice& c) {
  g_on = c;
  g_on.costToState = std::clamp(int(c.costToState), 1, kMostTimes);
  g_on.reputation = std::clamp(int(c.reputation), 1, kMostTimes);
  LogOn(g_on);
}
void rt::ChangeCheats(const CheatChoice& c) { SetCheats(c); }
bool rt::InfiniteNitrous() { return g_on.infiniteNitrous; }
void rt::SetCashOnce(int32_t cash) { g_setCash = std::min(cash, kFullCash); }
bool rt::CashWasSet() { return g_cashWasSet.exchange(false); }
void rt::CheatsStart() { g_player = 0; }

// ---- Cash: a row of the career's database (and so of its save) ----
PPC_EXTERN_FUNC(sub_828426F0);          // the row's number
PPC_FUNC_IMPL(__imp__sub_82842AB0);     // sets it
PPC_FUNC_IMPL(__imp__sub_82842C80);     // adds to it
PPC_FUNC(sub_82842AB0) {
  if (g_on.infiniteCash && ctx.r6.u32 == kCash && rt::Ld32(kCareer)) ctx.r7.s64 = rt::kFullCash;
  __imp__sub_82842AB0(ctx, base);
}
PPC_FUNC(sub_82842C80) {
  if (g_on.infiniteCash && ctx.r6.u32 == kCash && rt::Ld32(kCareer)) ctx.r7.s64 = 0;  // (nothing spent, nothing over the most)
  __imp__sub_82842C80(ctx, base);
}

static void CashFrame(PPCContext& ctx, uint8_t* base, uint32_t race) {
  static uint32_t frame = 0;
  const int32_t set = g_setCash;
  if (!g_on.infiniteCash && set < 0) return;
  if (frame++ % 60) return;
  // Only in a career that is being driven: before, the database is about to be replaced by the save's.
  if (!g_player || !rt::Ld32(kCareer) || (race && !(AskObject(ctx, base, race, 0x11C) & 0xFF))) return;
  const int32_t now = int32_t(Ask(ctx, base, sub_828426F0, kUserData, kUDKey, kUDValue, kCash));
  const int32_t want = g_on.infiniteCash ? rt::kFullCash : set;
  if (now != want) {
    PS_LOG("cheats", "cash: %d -> %d", now, want);
    Ask(ctx, base, __imp__sub_82842AB0, kUserData, kUDKey, kUDValue, kCash, want);
  }
  if (set >= 0) g_setCash = -1, g_cashWasSet = true;
}

// ---- Free Cars & Upgrades ----
// A car's price in the game's list of cars. Zero where the car lot's list is made; the price of a car
// that is sold comes from here too.
PPC_FUNC_IMPL(__imp__sub_82381730);
PPC_FUNC(sub_82381730) {
  const uint32_t from = uint32_t(ctx.lr);
  __imp__sub_82381730(ctx, base);
  if (g_on.freeCars && (from == 0x8239CF24 || from == 0x8239F2F0 || from == 0x8239F5F8)) ctx.r3.u64 = 0;
}
// Prices of parts, where the game gives 0 for what the player has: visual, performance (by the car's
// tier), vinyls, and visual packages.
static void PartPrice(PPCContext& ctx, uint8_t* base, PPCFunc* game) {
  game(ctx, base);
  if (g_on.freeCars) ctx.r3.u64 = 0;
}
PPC_FUNC_IMPL(__imp__sub_824E4870);
PPC_FUNC(sub_824E4870) { PartPrice(ctx, base, __imp__sub_824E4870); }
PPC_FUNC_IMPL(__imp__sub_824E4988);
PPC_FUNC(sub_824E4988) { PartPrice(ctx, base, __imp__sub_824E4988); }
PPC_FUNC_IMPL(__imp__sub_824E90B0);
PPC_FUNC(sub_824E90B0) { PartPrice(ctx, base, __imp__sub_824E90B0); }
PPC_FUNC_IMPL(__imp__sub_824E2D30);
PPC_FUNC(sub_824E2D30) { PartPrice(ctx, base, __imp__sub_824E2D30); }
// The performance shop's screen looks at a level: what it costs goes to +0x58, which is what is shown and
// paid. A package's price ("Quick Upgrade") is only here.
PPC_FUNC_IMPL(__imp__sub_82468DA8);
PPC_FUNC(sub_82468DA8) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_82468DA8(ctx, base);
  if (g_on.freeCars) rt::St32(screen + 0x58, 0);
}

// ---- Unlock All Cars, Unlock All Parts ----
// Is the car's showroom open? r4: where the answer goes, r3 0 if there is none (no career).
PPC_FUNC_IMPL(__imp__sub_82388930);
PPC_FUNC(sub_82388930) {
  const uint32_t out = ctx.r4.u32;
  __imp__sub_82388930(ctx, base);
  if (g_on.unlockCars && rt::Ld32(kCareer)) rt::St32(out, 1), ctx.r3.u64 = 1;
}
// Can a car be had: its showroom, or for three cars what they are the reward for. A car of a pack
// that isn't there stays out.
PPC_EXTERN_FUNC(sub_82382390);
PPC_FUNC_IMPL(__imp__sub_82382630);
PPC_FUNC(sub_82382630) {
  const uint32_t car = ctx.r3.u32;
  __imp__sub_82382630(ctx, base);
  if (g_on.unlockCars && !ctx.r3.u8 && rt::Ld32(kCareer) && !(Ask(ctx, base, sub_82382390, car) & 0xFF)) ctx.r3.u64 = 1;
}
PPC_FUNC_IMPL(__imp__sub_824E6050);  // a part
PPC_FUNC(sub_824E6050) {
  if (!g_on.unlockParts) return __imp__sub_824E6050(ctx, base);
  ctx.r3.u64 = 1;
}
PPC_FUNC_IMPL(__imp__sub_824E6188);  // a performance part, for a car of tier r4
PPC_FUNC(sub_824E6188) {
  if (!g_on.unlockParts) return __imp__sub_824E6188(ctx, base);
  ctx.r3.u64 = 1;
}
PPC_FUNC_IMPL(__imp__sub_824E9198);  // a vinyl
PPC_FUNC(sub_824E9198) {
  if (!g_on.unlockParts) return __imp__sub_824E9198(ctx, base);
  ctx.r3.u64 = 1;
}

// ---- Nitrous and Speedbreaker ----
// An engine's nitrous, each step: +0x10C is what is left, 0 to 1. Without a nitrous kit there is
// nothing to fill (+0x138: the kit's data, its capacity at +0xAF0).
PPC_FUNC_IMPL(__imp__sub_826FB1E0);
PPC_FUNC(sub_826FB1E0) {
  const uint32_t engine = ctx.r3.u32;
  __imp__sub_826FB1E0(ctx, base);
  if (PartOfPlayer(engine)) SEEN(g_engine, engine);
  if (!g_on.infiniteNitrous || !PartOfPlayer(engine) || !rt::Ld32(engine + 0x134)) return;
  const uint32_t kit = rt::Ld32(engine + 0x138);
  if (!kit || !(LdF(kit + 0xAF0) > 0)) return;
  if (LdF(engine + 0x10C) < 1) DID("nitrous: filled");
  StF(engine + 0x10C, 1.0f);
}
// The player's Speedbreaker, each frame: +0x78 is what is left, 0 to 1.
PPC_FUNC_IMPL(__imp__sub_827B0D80);
PPC_FUNC(sub_827B0D80) {
  const uint32_t player = ctx.r3.u32;
  SEEN(g_speedbreaker, player);
  if (g_on.infiniteSpeedbreaker) StF(player + 0x78, 1.0f);
  __imp__sub_827B0D80(ctx, base);
  if (!g_on.infiniteSpeedbreaker) return;
  if (LdF(player + 0x78) < 1) DID("speedbreaker: filled");
  StF(player + 0x78, 1.0f);
}

// ---- Pursuits ----
// Both take a pursuit's meters (r3, pursuit + 0x2EC: +4 how close to busted, +8 how close to away) a
// step on, and tell their caller through a pointer in its frame.
constexpr uint32_t kMeters = 0x2EC, kPursuitState = 0x2AC, kCooldown = 2;  // (its step, 82221B00, has r3 = pursuit + 4)
PPC_FUNC_IMPL(__imp__sub_8221B678);
PPC_FUNC(sub_8221B678) {
  const uint32_t meters = ctx.r3.u32, busted = rt::Ld32(ctx.r1.u32 + 0x84);
  if (PursuitOfPlayer(meters - kMeters)) SEEN(g_pursuit, meters - kMeters);
  if (!g_on.neverBusted || !PursuitOfPlayer(meters - kMeters)) return __imp__sub_8221B678(ctx, base);
  StF(meters + 4, 0.0f);
  __imp__sub_8221B678(ctx, base);
  if (LdF(meters + 4) > 0) DID("busted meter: emptied");
  StF(meters + 4, 0.0f);
  rt::St8(meters, 0);
  if (busted) rt::St8(busted, 0);
}
PPC_FUNC_IMPL(__imp__sub_8221BB38);
PPC_FUNC(sub_8221BB38) {
  const uint32_t pursuit = ctx.r3.u32 - kMeters;
  const bool away = g_on.instantEvade && rt::Ld32(pursuit + kPursuitState) == kCooldown && PursuitOfPlayer(pursuit);
  if (!away) return __imp__sub_8221BB38(ctx, base);
  DID("pursuit: evaded at once");
  const uint8_t was = rt::Ld8(kEvadeNow);
  rt::St8(kEvadeNow, 1);
  __imp__sub_8221BB38(ctx, base);
  rt::St8(kEvadeNow, was);
}
// What the player's pursuit has cost the state so far: for the HUD, the milestones and the rewards.
PPC_FUNC_IMPL(__imp__sub_8221DA40);
PPC_FUNC(sub_8221DA40) {
  const uint32_t pursuit = ctx.r3.u32;
  __imp__sub_8221DA40(ctx, base);
  const int times = g_on.costToState;
  if (times == 1 || ctx.r3.s32 <= 0 || !PursuitOfPlayer(pursuit)) return;
  DID("cost to state: multiplied");
  ctx.r3.s64 = std::min<int64_t>(int64_t(ctx.r3.s32) * times, INT32_MAX);
}
// The player's driver, each step: heat is lost here. The game's own routine sets the heat, and
// keeps it to the most allowed (and to a level that is fixed).
PPC_FUNC_IMPL(__imp__sub_82232938);
PPC_FUNC(sub_82232938) {
  const uint32_t driver = ctx.r3.u32;
  __imp__sub_82232938(ctx, base);
  if (PartOfPlayer(driver)) SEEN(g_driver, driver);
  if (!g_on.maxHeat || !PartOfPlayer(driver)) return;
  const uint32_t heat = driver + 0x13E0;
  const float was = LdF(heat + 0x14);
  const PPCRegister f1 = ctx.f1;
  ctx.f1.f64 = 1000;
  AskObject(ctx, base, heat, 8);
  ctx.f1 = f1;
  if (LdF(heat + 0x14) >= was + 1) DID("heat: raised to the most");
}

// ---- Reputation ----
// The career gets reputation: f1 for the event, f2 its bonus.
PPC_FUNC_IMPL(__imp__sub_825556F8);
PPC_FUNC(sub_825556F8) {
  if (const int times = g_on.reputation; times != 1) {
    PS_LOG("cheats", "reputation: %g + %g, times %d", ctx.f1.f64, ctx.f2.f64, times);
    ctx.f1.f64 *= times;
    ctx.f2.f64 *= times;
  }
  __imp__sub_825556F8(ctx, base);
}

// ---- Win Every Race ----
// How a racer's race ended, bits of racer + 0x40: 2 it is over, 4 finished, 8 lost. The player's
// place is left alone while the race runs, so the HUD shows the real one.
constexpr uint32_t kOver = 2, kLost = 8;
constexpr uint32_t kRacers = 0x20, kRacerSize = 0x460, kRacerCount = 0x2340, kRacerCar = 0xC, kPlace = 0x38, kEnd = 0x40;
static uint32_t PlayersRacer(PPCContext& ctx, uint8_t* base) {
  const uint32_t race = Race(), car = g_player;
  return race && car ? AskObject(ctx, base, race, 0x30, car) : 0;
}
// Lost, knocked out, wrecked. Not busted (0x8A) or given up (0x20A).
static bool IsLoss(uint32_t end) { return end == 0xA || end == 0x1A || end == 0x2A; }
PPC_EXTERN_FUNC(sub_82547C68);
static uint32_t WinningEnd(PPCContext& ctx, uint8_t* base) {
  const uint32_t event = AskObject(ctx, base, Race(), 0x20);
  return event && Ask(ctx, base, sub_82547C68, event) == 2 ? 0x102 : 6;  // (as the game's sub_825BB978 has it)
}
// The game posts a message: "this racer's race has ended", to its scripts.
PPC_FUNC_IMPL(__imp__sub_823D70A0);
PPC_FUNC(sub_823D70A0) {
  const uint32_t message = ctx.r4.u32;
  if (g_on.winRaces && rt::Ld32(message) == 0x6BFF60A2 && rt::Ld32(message + 4) == 0x20D60DBF && IsLoss(rt::Ld32(message + 0x14)))
    if (const uint32_t racer = PlayersRacer(ctx, base); racer && rt::Ld32(racer + kRacerCar) == rt::Ld32(message + 0x10)) {
      const uint32_t end = WinningEnd(ctx, base);
      PS_LOG("cheats", "race: lost (%X), made finished (%X)", rt::Ld32(message + 0x14), end);
      rt::St32(message + 0x14, end);
    }
  __imp__sub_823D70A0(ctx, base);
}
PPC_FUNC_IMPL(__imp__sub_82531450);  // a racer's race ends: r3 the racer, r4 how
PPC_FUNC(sub_82531450) {
  if (g_on.winRaces && IsLoss(ctx.r4.u32) && ctx.r3.u32 == PlayersRacer(ctx, base)) ctx.r4.u64 = WinningEnd(ctx, base);
  __imp__sub_82531450(ctx, base);
}
PPC_FUNC_IMPL(__imp__sub_82536D98);  // gives the racers their places
PPC_FUNC(sub_82536D98) {
  const uint32_t race = ctx.r3.u32;
  __imp__sub_82536D98(ctx, base);
  if (!g_on.winRaces || race != Race()) return;
  const uint32_t racer = PlayersRacer(ctx, base);
  if (!racer || (rt::Ld32(racer + kEnd) & (kOver | kLost)) != kOver) return;
  const uint32_t place = rt::Ld32(racer + kPlace);
  if (place <= 1) return;
  static uint32_t said = 0;  // (the game does this each frame)
  if (const uint32_t started = rt::Ld32(race + 0x235C); said != started) {
    said = started;
    PS_LOG("cheats", "race: finished in place %u, made 1", place);
  }
  for (uint32_t i = 0, n = std::min(rt::Ld32(race + kRacerCount), 8u); i < n; i++) {
    const uint32_t other = race + kRacers + i * kRacerSize;
    if (const uint32_t p = rt::Ld32(other + kPlace); p < place) rt::St32(other + kPlace, p + 1);
  }
  rt::St32(racer + kPlace, 1);
}

// ---- Freeze Timers ----
// The race's clock (race + 0x2358: when it started, +0xC it runs) starts later by what has passed, so
// the time left stands still. Only in events with a time limit, and the racers' own times go on.
static void TimerFrame(PPCContext& ctx, uint8_t* base, uint32_t race) {
  static uint64_t last = 0;
  const uint64_t now = rt::Ld64(kTicks), passed = now - last;
  last = now;
  if (!g_on.freezeTimers || !race || int64_t(passed) <= 0 || passed > now / 2) return;
  const uint32_t clock = race + 0x2358;
  if (!rt::Ld8(clock + 0xC) || !(AskObject(ctx, base, race, 0x98) & 0xFF)) return;
  DID("timer: frozen");
  rt::St64(clock, std::min(rt::Ld64(clock) + passed, now));
}

// ---- Ghost Mode ----
// Can two bodies touch? r5 and r7: where each one's owner is (0 for a ray).
PPC_FUNC_IMPL(__imp__sub_826AB4F0);
static uint32_t CarOf(uint32_t owner) {
  if (!owner || rt::Ld32(owner) != kBodyPart) return 0;
  const uint32_t body = rt::Ld32(owner - 8 + 0x28);
  return body ? rt::Ld32(body + 0x2C) : 0;
}
PPC_FUNC(sub_826AB4F0) {
  if (g_on.ghost) {
    const uint32_t a = CarOf(rt::Ld32(ctx.r5.u32)), b = CarOf(rt::Ld32(ctx.r7.u32));
    if (a && b && a != b && (IsPlayer(a) || IsPlayer(b)) && IsVehicle(IsPlayer(a) ? b : a)) {
      DID("ghost: a vehicle let through");
      ctx.r3.u64 = 0;
      return;
    }
  }
  __imp__sub_826AB4F0(ctx, base);
}

#ifndef __APPLE__
static void Trace(PPCContext& ctx, uint8_t* base, uint32_t race) {
  static uint32_t frame = 0;
  static uint32_t before = 0;
  if (!g_trace || frame++ % 30) return;
  if (g_player != before) g_engine = g_speedbreaker = g_driver = g_pursuit = 0, before = g_player;
  if (!g_player) return PS_LOG("cheats", "trace: not driving");
  const uint32_t racer = PlayersRacer(ctx, base), engine = g_engine, sb = g_speedbreaker, driver = g_driver, pursuit = g_pursuit;
  const uint32_t kit = engine ? rt::Ld32(engine + 0x138) : 0;
  PS_LOG("cheats", "trace: car %08X career %08X cash %d | nitrous %.3f of %g sb %.3f heat %.3f | pursuit %08X state %u meters %.3f %.3f %.3f cost %d",
         uint32_t(g_player), rt::Ld32(kCareer), int32_t(Ask(ctx, base, sub_828426F0, kUserData, kUDKey, kUDValue, kCash)),
         engine ? LdF(engine + 0x10C) : -1, kit ? LdF(kit + 0xAF0) : -1, sb ? LdF(sb + 0x78) : -1, driver ? LdF(driver + 0x13F4) : -1, pursuit,
         pursuit ? rt::Ld32(pursuit + kPursuitState) : 0, pursuit ? LdF(pursuit + kMeters + 4) : 0,
         pursuit ? LdF(pursuit + kMeters + 8) : 0, pursuit ? LdF(pursuit + kMeters + 0xC) : 0,
         pursuit ? int32_t(Ask(ctx, base, sub_8221DA40, pursuit)) : 0);
  if (!race) return;
  PPCContext c = ctx;  // (this one answers in f1)
  c.r3.u64 = race;
  rt::LookupFunction(rt::Ld32(rt::Ld32(race) + 0x9C))(c, base);
  const uint32_t event = AskObject(ctx, base, race, 0x20);
  PS_LOG("cheats", "trace: race type %u career %d limit %d, %.2f s left, runs %d | end %X place %u of %u",
         event ? Ask(ctx, base, sub_82547C68, event) : 0, int(AskObject(ctx, base, race, 0x11C) & 0xFF),
         int(AskObject(ctx, base, race, 0x98) & 0xFF), c.f1.f64, rt::Ld8(race + 0x2364), racer ? rt::Ld32(racer + kEnd) : 0,
         racer ? rt::Ld32(racer + kPlace) : 0, rt::Ld32(race + kRacerCount));
}
#endif

void rt::CheatsFrame(PPCContext& ctx, uint8_t* base) {
  uint32_t car = 0;
  const uint32_t race = Race();
  if (rt::Ld32(kPlayers + 8))
    if (const uint32_t players = rt::Ld32(kPlayers))
      if (const uint32_t player = rt::Ld32(players)) car = AskObject(ctx, base, player, 4);
  g_player = car;
  TimerFrame(ctx, base, race);
  CashFrame(ctx, base, race);
#ifndef __APPLE__
  Trace(ctx, base, race);
#endif
}

#ifndef __APPLE__
// Desktop tests: PS_CHEATS="infcash,nos,sbreaker,evade,busted,heat,win,timers,ghost,free,cars,parts,cts5,rep5"
// PS_CHEATS_THEN="<seconds>:<list>" changes them to that list while the game runs. PS_SET_CASH=<cash>.
static rt::CheatChoice ParseCheats(const char* e) {
  const std::string s = "," + std::string(e) + ",";
  auto has = [&](const char* n) { return s.find("," + std::string(n) + ",") != s.npos; };
  auto times = [&](const char* n) {
    const size_t at = s.find("," + std::string(n));
    return at == s.npos ? 1 : atoi(s.c_str() + at + 1 + strlen(n));
  };
  rt::CheatChoice c;
  c.infiniteCash = has("infcash"), c.infiniteNitrous = has("nos"), c.infiniteSpeedbreaker = has("sbreaker");
  c.instantEvade = has("evade"), c.neverBusted = has("busted"), c.maxHeat = has("heat"), c.winRaces = has("win");
  c.freezeTimers = has("timers"), c.ghost = has("ghost"), c.freeCars = has("free"), c.unlockCars = has("cars");
  c.unlockParts = has("parts"), c.costToState = times("cts"), c.reputation = times("rep");
  return c;
}
static const bool g_fromEnvironment = [] {
  if (const char* e = getenv("PS_CHEATS")) rt::SetCheats(ParseCheats(e));
  if (const char* e = getenv("PS_SET_CASH")) rt::SetCashOnce(atoi(e));
  if (const char* e = getenv("PS_CHEATS_THEN"); e && strchr(e, ':'))
    std::thread([e] {
      std::this_thread::sleep_for(std::chrono::seconds(atoi(e)));
      rt::ChangeCheats(ParseCheats(strchr(e, ':') + 1));
    }).detach();
  return true;
}();
#endif
