// Music in Free Roam (free_music.h). Addresses: recomp/NOTES.md, "Music".
//
// The game's music is a state machine, and driving freely is no state of it: it stays in Ready,
// where nothing plays. It has a state for a song that a mission's script asks for, Custom, and that one is
// asked for here, with a song from the races' own shuffle. So the volume, the pause menu, the map, the garage and
// pursuits are the game's own work. Races and scenes aren't: Custom would play on, so it is told to leave.
#include "free_music.h"

#include <chrono>

#include "gyro.h"
#include "rt.h"

using namespace rt;

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kFlags = 0x832A974C, kProject = 0x831B4724, kAudio = 0x832A9634, kScene = 0x8377A760;
constexpr uint32_t kKept = 0x10, kLeave = 0x200, kEnded = 0x1000, kCustomWanted = 0x40000;  // of kFlags
constexpr uint32_t kReady = 0x822EA150, kCustom = 0x822EAFD0;                              // the states' routines
constexpr uint32_t kMachine = 0x30, kPursuit = 0x2E0, kScreen = 0x2F4, kEvent = 0x2F8, kCustomSong = 0x3C8;  // of the music's object
constexpr uint32_t kNone = ~0u, kNoPursuit = 2, kLicensed = 3;

bool g_on = false;
bool g_ours = false;  // Custom's song is from here, not from a script
Clock::time_point g_notFree, g_driven;  // the last time it wasn't free driving; that the car was driven

}  // namespace

namespace rt {
void SetFreeRoamMusic(bool on) { g_on = on; }
void FreeRoamMusicReset() {
  g_on = g_ours = false;
  g_notFree = g_driven = {};
}
}  // namespace rt

PPC_FUNC_IMPL(__imp__sub_822E9D08);  // the shuffle: (the music's object, which list) -> the song's number
PPC_FUNC_IMPL(__imp__sub_82272150);  // (attributes, key, number) -> where the value is

// The next song, as a race chooses it (822AB9AC): 27 of them, each once before one comes again.
static uint32_t NextSong(PPCContext& ctx, uint8_t* base, uint32_t music) {
  PPCContext c = ctx;
  c.r3.u64 = music;
  c.r4.u64 = 2;
  __imp__sub_822E9D08(c, base);
  const int32_t number = c.r3.s32;
  uint32_t at = 0;
  if (const uint32_t attributes = Ld32(Ld32(Ld32(kAudio) + 0xA4))) {
    c.r3.u64 = attributes;
    c.r4.u64 = 0xED621139;
    c.r5.s64 = number;
    __imp__sub_82272150(c, base);
    at = c.r3.u32;
  }
  ctx.fpscr = c.fpscr;
  if (!at) at = 0x8377B230;  // (the game's own answer for "none")
  PS_LOG("audio", "free roam: song %d (%08X)", number, Ld32(at));
  return Ld32(at);
}

// The music's update, each frame: (its object).
PPC_FUNC_IMPL(__imp__sub_822E96E8);
PPC_FUNC(sub_822E96E8) {
  const uint32_t music = ctx.r3.u32, machine = g_on ? Ld32(music + kMachine) : 0;
  if (machine) {
    const auto now = Clock::now();
    const uint32_t state = Ld32(machine + 4), flags = Ld32(kFlags), event = Ld32(music + kEvent);
    const bool inWorld = Ld32(music + kScreen) == 0, driving = Driving();
    if (state != kReady || flags || !inWorld || event != kNone || Ld32(music + kPursuit) != kNoPursuit || !driving) g_notFree = now;
    if (driving || !inWorld) g_driven = now;
    if (state == kReady) {
      if (now - g_notFree > std::chrono::seconds(2)) {
        St32(music + kCustomSong, NextSong(ctx, base, music));
        St32(kFlags, flags | kCustomWanted);
        g_ours = true;
        g_notFree = now;
      } else if (g_ours && (flags & kCustomWanted) && (!(flags & kKept) || Ld32(kProject) != kLicensed)) {
        // Back from a pursuit or the garage: other music has played, the song is gone. Another one.
        St32(music + kCustomSong, NextSong(ctx, base, music));
        St32(kFlags, flags & ~kKept);
      }
    } else if (state == kCustom && g_ours) {
      if (Ld32(kScene) || event != kNone || now - g_driven > std::chrono::seconds(3)) {
        if (!(flags & kLeave)) PS_LOG("audio", "free roam: music leaves");
        St32(kFlags, flags | kLeave);
        g_driven = now;
      } else if (flags & kEnded) {
        St32(music + kCustomSong, NextSong(ctx, base, music));
      }
    }
  }
  __imp__sub_822E96E8(ctx, base);
}

// Custom: (the state machine, what happens; -1: a frame). It ends by itself outside events, where a script
// has no song. For a song from here that question is answered "in an event".
PPC_FUNC_IMPL(__imp__sub_822EAFD0);
PPC_FUNC(sub_822EAFD0) {
  const uint32_t event = Ld32(ctx.r3.u32 + 0x20) + kEvent;
  const bool answer = g_ours && ctx.r4.s32 == -1 && Ld32(event) == kNone;
  if (answer) St32(event, 0);
  __imp__sub_822EAFD0(ctx, base);
  if (answer) St32(event, kNone);
}

// A script asks for its song: that one plays, and as long as the script wants.
PPC_FUNC_IMPL(__imp__sub_822E9320);
PPC_FUNC(sub_822E9320) {
  g_ours = false;
  __imp__sub_822E9320(ctx, base);
}
