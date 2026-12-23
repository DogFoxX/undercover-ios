#pragma once
// Music in Free Roam (launcher, Game tab, "Misc"; off by default: the console's game is silent while
// driving freely). The races' licensed songs play there, one after another.
namespace rt {

// Before the game starts.
void SetFreeRoamMusic(bool on);

// The session ended.
void FreeRoamMusicReset();

}  // namespace rt
