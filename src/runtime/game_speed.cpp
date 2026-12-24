// The game's speed: the game turns each frame's real duration into whole
// 1/3600 s ticks of game time (carrying the remainder; a very long frame counts
// for less), so at any frame rate it should advance 3600 ticks a real second.
// The perf log and the desktop host report it.
#include "game_speed.h"

#include <algorithm>
#include <atomic>

#include "cheats.h"
#include "mods_live.h"
#include "rt.h"

namespace {
std::atomic<uint64_t> g_ticks{0}, g_frames{0};
constexpr uint32_t kFrameTicks = 0x832AA718;  // the ticks of the frame just begun, as sub_8263D2B8 left them
}

namespace rt {
void GameTicks(uint64_t* ticks, uint64_t* frames) {
  *ticks = g_ticks.load();
  *frames = g_frames.load();
}
}  // namespace rt

// The frame's duration (f1, seconds) into game time.
PPC_FUNC_IMPL(__imp__sub_8263D2B8);
PPC_FUNC(sub_8263D2B8) {
  __imp__sub_8263D2B8(ctx, base);
  g_ticks += uint32_t(std::max(0, int32_t(rt::Ld32(kFrameTicks))));
  g_frames++;
  rt::CheatsFrame(ctx, base);
  rt::ModsFrame(ctx, base);
}
