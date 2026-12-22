// The player signed in to the console: each of the launcher's profiles
// (src/core/profiles.h) is one, with its own saves.
#pragma once
#include <cstdint>
#include <string>

namespace rt {

struct Profile {
  std::string gamertag = "Player";           // at most 15 characters; the game's alias keyboard starts with it
  uint64_t xuid = 0xE000000012345678ull;     // offline
  std::string saveDir;                       // empty: <app root>/save
};
// Before Boot.
void SetProfile(const Profile& profile);
// Called by Boot: the desktop's PS_PROFILE=<name>[,<xuid in hex>[,<folder of <root>/save>]].
void ProfileStart();

}  // namespace rt
