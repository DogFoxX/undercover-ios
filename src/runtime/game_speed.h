#pragma once
#include <cstdint>

namespace rt {
// Game time handed out so far, in 1/3600 s ticks, and the frames it went to
// (game_speed.cpp): ticks per real second / 3600 is the game's speed.
void GameTicks(uint64_t* ticks, uint64_t* frames);
// Input lag timeline (PS_LAT_LOG=<seconds>: 3 s of it from then): the
// controller read, the game's frame tick, VdSwap, the swap reached and sent.
void LatMark(char what);
}  // namespace rt
