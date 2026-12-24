#pragma once
// Music in Free Roam (launcher, Game tab, "Misc"; off by default: the console's game is silent while
// driving freely). The races' licensed songs play there, one after another.
namespace rt {

// Before the game starts or while it runs, any thread: switched off, a song that plays ends, and on, one comes after a moment
// of free driving. `card`: the garage's card with the song's name and artist, as each one starts.
void SetFreeRoamMusic(bool on, bool card);

// The session ended.
void FreeRoamMusicReset();

}  // namespace rt
