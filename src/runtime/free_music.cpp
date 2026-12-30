// Music in Free Roam (free_music.h). Addresses: recomp/NOTES.md, "Music".
//
// The game's music is a state machine, and driving freely is no state of it: it stays in Ready,
// where nothing plays. It has a state for a song that a mission's script asks for, Custom, and that one is
// asked for here, with a song from the races' own shuffle. So the volume, the pause menu, the map, the garage and
// pursuits are the game's own work. Races and scenes aren't: Custom would play on, so it is told to leave.
//
// The card with the song's name is the garage's own. It is asked for as the garage does it, and put above the minimap.
#include "free_music.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "gyro.h"
#include "rt.h"
#include "touch_drive.h"

using namespace rt;

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kFlags = 0x832A974C, kProject = 0x831B4724, kAudio = 0x832A9634, kScene = 0x8377A760;
constexpr uint32_t kKept = 0x10, kLeave = 0x200, kEnded = 0x1000, kCustomWanted = 0x40000;  // of kFlags
constexpr uint32_t kReady = 0x822EA150, kCustom = 0x822EAFD0;                              // the states' routines
constexpr uint32_t kMachine = 0x30, kPursuit = 0x2E0, kScreen = 0x2F4, kEvent = 0x2F8, kCustomSong = 0x3C8;  // of the music's object
constexpr uint32_t kNone = ~0u, kNoPursuit = 2, kLicensed = 3;

std::atomic<bool> g_on{false};
bool g_ours = false;  // Custom's song is from here, not from a script
Clock::time_point g_notFree, g_driven;  // the last time it wasn't free driving; that the car was driven

// The songs by their event. The game has names for the garage's only; these were found by the songs' lengths
// (recomp/NOTES.md, "Music"). Not found, so without a card: 08ACBC93, 08C648FA, 081B944D, 08ED4EF9.
struct Song {
  uint32_t event;
  const char *title, *artist;
};
constexpr Song kSongs[] = {
    {0x08A2DD09, "Girls In Black", "Airbourne"},
    {0x08AB8D0A, "Burning Fence", "Asian Dub Foundation"},
    {0x08C829C8, "Blame It On Me", "Floor Thirteen"},
    {0x08CF1927, "I Once Was Lost, But Now Am Profound", "From First To Last"},
    {0x08C17895, "The Formula Of Fear (Matrix Dub)", "Hybrid"},
    {0x0887BBCA, "The Formula Of Fear (Matrix Dub)", "Hybrid"},
    {0x087E6594, "Genesis", "Justice"},
    {0x08E32EC7, "Genesis", "Justice"},
    {0x087954F9, "Ghosts", "Ladytron"},
    {0x08C01C5D, "Never Wanted To Dance (Electro Hurtz Mix)", "Mindless Self Indulgence"},
    {0x08C72C00, "Piedras vs. Tanques", "Ojos De Brujo"},
    {0x08ADD87B, "9,000 Miles", "Pendulum"},
    {0x08AAE7F4, "Granite", "Pendulum"},
    {0x088EEACD, "Granite", "Pendulum"},
    {0x08A3B9E1, "Tempest", "Pendulum"},
    {0x08A4892E, "First Warning", "The Prodigy"},
    {0x081CA3C0, "Bad Blood", "Supergrass"},
    {0x08EA7FD6, "Like Knives", "The Fashion"},
    {0x08CE7DDF, "Stompbox (Spor Remix)", "The Qemists"},
    {0x08E41EE8, "Stompbox (Spor Remix)", "The Qemists"},
    {0x08808B13, "Fire", "The Whip"},
    {0x08C94D3E, "Diamond Life", "Tyga"},
    {0x0889DAD0, "God Damn", "Qba Libre & M1"},
};

constexpr uint32_t kNoCard = 0x830E69B7;  // a byte: a song's card goes at once (0 in the garage only)
constexpr uint32_t kCardUp = 0x832AA21F;  // a byte
constexpr uint32_t kTextSize = 512;
constexpr float kCardMove = -185;  // of the screen's 720: from over the minimap to just above it

std::atomic<bool> g_cards{false};  // Show Music Card
bool g_card = false;      // a card is ours
uint32_t g_cardText = 0;  // guest memory for it

}  // namespace

namespace rt {
void SetFreeRoamMusic(bool on, bool card) { g_on = on, g_cards = card; }
void FreeRoamMusicReset() {
  g_on = g_cards = false;
  g_ours = g_card = false;
  g_cardText = 0;  // (the session's guest memory is gone)
  g_notFree = g_driven = {};
}
}  // namespace rt

PPC_FUNC_IMPL(__imp__sub_822E9D08);  // the shuffle: (the music's object, which list) -> the song's number
PPC_FUNC_IMPL(__imp__sub_82272150);  // (attributes, key, number) -> where the value is

PPC_FUNC_IMPL(__imp__sub_8241B410);  // (a label's hash, a word that is -1, 1) -> its text
PPC_FUNC_IMPL(__imp__sub_8247B738);  // queues a card: (text, what it is of, 1: wait for a good moment)

static void DropCard(uint8_t* base) {
  if (g_card) base[kNoCard] = 1;  // (as the game has it outside the garage)
  g_card = false;
}

static void ShowCard(PPCContext& ctx, uint8_t* base, uint32_t event) {
  if (!g_cards) return;
  DropCard(base);
  const Song* song = nullptr;
  for (const Song& s : kSongs)
    if (s.event == event) song = &s;
  if (!song) return;
  if (!g_cardText) g_cardText = Alloc(Region::System, kTextSize + 16);
  if (!g_cardText) return;
  PPCContext c = ctx;
  auto label = [&](uint32_t hash) {
    St32(g_cardText + kTextSize, ~0u);
    c.r3.u64 = hash;
    c.r4.u64 = g_cardText + kTextSize;
    c.r5.u64 = 1;
    __imp__sub_8241B410(c, base);
    return c.r3.u32 ? reinterpret_cast<const char*>(Host(c.r3.u32)) : "";
  };
  // As 824D89A0 writes the garage's, without its album: "%s %s  %s %s  %s %s".
  const char *name = label(0x127C15F0), *artist = label(0x74C7B7D0);
  char* text = reinterpret_cast<char*>(Host(g_cardText));
  snprintf(text, kTextSize, "%s %s  %s %s", name, song->title, artist, song->artist);
  PS_LOG("audio", "free roam: card: %s", text);
  base[kNoCard] = 0;
  g_card = true;
  c.r3.u64 = g_cardText;
  c.r4.u64 = 10;  // a song
  c.r5.u64 = 0;
  __imp__sub_8247B738(c, base);
  ctx.fpscr = c.fpscr;
}

// The next song, as a race chooses it (822AB9AC): 27 of them, each once before one comes again.
static uint32_t NextSong(PPCContext& ctx, uint8_t* base, uint32_t music) {
  PPCContext c = ctx;
  c.r3.u64 = music;
  c.r4.u64 = 2;
  __imp__sub_822E9D08(c, base);
  int32_t number = c.r3.s32;
  static const char* fixed = getenv("PS_SONG");  // (desktop tests)
  if (fixed) number = atoi(fixed);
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
  ShowCard(ctx, base, Ld32(at));
  return Ld32(at);
}

// The music's update, each frame: (its object).
PPC_FUNC_IMPL(__imp__sub_822E96E8);
PPC_FUNC(sub_822E96E8) {
  const bool on = g_on;
  const uint32_t music = ctx.r3.u32, machine = on || g_ours ? Ld32(music + kMachine) : 0;
  if (g_card && !g_cards) DropCard(base);
  if (!on) g_notFree = Clock::now();
  if (machine && !on) {  // switched off while the game runs: the song ends as before a race
    const uint32_t state = Ld32(machine + 4), flags = Ld32(kFlags);
    if (state == kCustom) {
      if (!(flags & kLeave)) PS_LOG("audio", "free roam: switched off, music leaves");
      DropCard(base);
      St32(kFlags, flags | kLeave);
    } else if (state == kReady) {  // (or it was kept through a pause: Ready stops it then)
      DropCard(base);
      if (flags & kCustomWanted) St32(kFlags, (flags & ~(kCustomWanted | kKept)) | kLeave);
      g_ours = false;
    }  // (else it is paused, or a pursuit's or the garage's music plays: when that is over)
  } else if (machine) {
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
        DropCard(base);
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
  DropCard(base);
  __imp__sub_822E9320(ctx, base);
}

// A row of the screens' clips is drawn. From this one call the caller's r29 is the clip the row is in, and that
// clip's place is on top of the stack of matrices. The card's is moved, with all that is in it.
PPC_FUNC_IMPL(__imp__sub_82B32628);
PPC_FUNC(sub_82B32628) {
  if (g_card && uint32_t(ctx.lr) == 0x82B32888 && base[kCardUp] && Driving()) {
    const uint32_t name = Ld32(ctx.r29.u32 + 8);
    if (name >= 0xA0000000 && name < 0xC0000000 && !memcmp(Host(name + 8), "OVERLAY_901", 12)) {
      const uint32_t place = Ld32(0x832AB874) + Ld16(0x832AB880) * 0x58 + 0x30;
      float mapX, mapY;  // (with the minimap, which is elsewhere while touch controls are used)
      TouchMinimapMoved(&mapX, &mapY);
      auto move = [](uint32_t a, float by) {
        const uint32_t was = Ld32(a);
        float at;
        memcpy(&at, &was, 4);
        at += by;
        uint32_t now;
        memcpy(&now, &at, 4);
        St32(a, now);
      };
      move(place, mapX);
      move(place + 4, kCardMove + mapY);
    }
  }
  __imp__sub_82B32628(ctx, base);
}
