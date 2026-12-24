#pragma once
// More songs for races: Undercover Exposed's own version of the PC's music (SOUND\PFDATA\NFS09RC.MPF, the map, and .MUS, the pieces)
// has five more at its end. They go behind the disc's, as blocks of XAS.
#include <string>

#include "archive.h"
#include "game.h"
#include "overhauls.h"
#include "pictures.h"

namespace modbuild {
// `map`: the mod's .MPF; `music`: the end of its .MUS, from byte `from` on. Adds to the pack: the disc's map with the new songs (under
// its own name), "music\\head" (the .MUS's first bytes) and "music\\tail" (what comes at kMusicAt).
constexpr uint64_t kMusicAt = 315817984;
bool MoreSongs(const Bytes& map, const Bytes& music, uint64_t from, const GameDisc& g, FilePack* out, Log& log, std::string* why);
}  // namespace modbuild
