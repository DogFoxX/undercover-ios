#pragma once
// The World Map Patch (part of Undercover Exposed's download): pieces of the PC's world in place of the 360's, with their pictures and
// the race barriers'.
#include <map>
#include <string>
#include <vector>

#include "build.h"
#include "pictures.h"

namespace modbuild {

using Solids = std::map<uint32_t, Bytes>;  // by the hash of the name
void ReadSolids(const Bytes& file, Solids* out);  // (one that is there already gives way)

// The map's sections with these pieces, as "world\sections", and the list of all sections as "world\list" (its places from kWorldAt
// on are those in the first). `work`: what it counts for in `w`.
bool WriteWorld(const Solids& s, const GameDisc& g, FilePack* out, Work& w, double work, Log& log);
constexpr uint32_t kWorldAt = 0x33100000;

// A pack of its textures (the Binary tool's export): the pictures for the app; and a pack for the game with their names, their
// animations and one small picture for all, for the game's own memory has no room for them.
void WorldPictures(const std::string& name, const Bytes& file, std::vector<PackEntry>* out);
Bytes StandIns(const std::string& name, const Bytes& file, const Bytes& globalB);
// The game's global file with such packs at its end, packed again.
Bytes WithPacks(Bytes globalB, const std::vector<Bytes>& packs);

}  // namespace modbuild
