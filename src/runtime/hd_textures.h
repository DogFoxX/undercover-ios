#pragma once
// The mods' pictures (launcher, Game tab): when the game makes one of its textures, its header
// is pointed at a picture from a mod's pack (src/modbuild/pictures.cpp). The renderer draws it like
// any other texture; what the game itself knows about the texture stays the same.
#include <functional>
#include <string>

namespace rt {

// Before Boot: the packs' files, empty for one that is off.
struct TexturePacks {
  std::string reformed;  // the overhaul's own: Project Reformed's plants, billboards, HUD
  std::string skies;     // the overhaul's skies: the disc has two styles of them
  // What its choices have in place of those: the visual style's, the HUD's, the police's paint (Undercover Exposed: number
  // plates, HUD, map).
  std::string look, hud, cops;
  std::string city;      // Retextured Tri-City's roads, with Project Reformed; Undercover Exposed's World Map Patch
  std::string barriers;  // its race barriers
  std::string buttons;   // HD UI: a controller's button icons
  std::string hdUi;
};
// `follow`: other packs may come while the game runs (an overhaul is on).
void SetHdTextures(const TexturePacks& packs, bool follow = false);
// Those, for ChangeMods: any thread; then the game's main thread between two frames (how many textures changed), and there
// each frame.
bool OtherPictures(const TexturePacks& packs);
void ReadPictures(const TexturePacks& packs);
uint32_t ShowPictures();
void PicturesFrame();
// How strong the light of Undercover Exposed's street lamps is (1: as the mod has it). The game's main thread.
void SetLampStrength(float strength);
std::string PicturesShown();  // (for a check: how many of each pack)

// Project Reformed's packs for its parts Textures and Lighting and its choices ("": what it has anyway; the names are
// mods.dat's, "look.evolved" as "evolved"). `file`: a pack's path from its name, empty when it isn't there.
inline void AddReformedPacks(TexturePacks& t, bool textures, bool lighting, const std::string& look, const std::string& hud,
                             const std::string& cops, const std::function<std::string(const std::string&)>& file) {
  const bool evolved = look == "evolved" || look == "evowet", beta = look == "xenia" || look == "x360", game = look == "game";
  // (its lighting has its own skies: without them the sky is black)
  if (lighting && !game) t.skies = file(evolved ? "sky_evolved.pak" : beta ? "sky_beta.pak" : "reformed_sky.pak");
  if (!textures) return;
  t.reformed = file("reformed.pak"), t.city = file("city.pak");
  if (lighting && (beta || game)) t.look = file(beta ? "look_beta.pak" : "look_game.pak");
  if (!hud.empty()) t.hud = file("hud_" + hud + ".pak");
  if (!cops.empty()) t.cops = file("cops_" + cops + ".pak");
}

// Undercover Exposed's: hud "", "legacy" or "game"; plate "yellow", "red", "purple", "white" or "game". Its skies go with its
// visuals. barriers: "yellow", "cyan", "green", "purple", "red", "exient", or "" without the World Map Patch, whose models need
// their pictures whatever else is off.
inline void AddExposedPacks(TexturePacks& t, bool textures, bool visuals, const std::string& hud, const std::string& plate,
                            const std::string& barriers, const std::function<std::string(const std::string&)>& file) {
  if (visuals) t.skies = file("uce_sky.pak");
  if (!barriers.empty()) t.city = file("uce_world.pak"), t.barriers = file("uce_barrier_" + barriers + ".pak");
  if (!textures) return;
  t.reformed = file("uce.pak");
  if (hud != "game") t.cops = file("uce_map.pak"), t.hud = file(hud == "legacy" ? "uce_hud_legacy.pak" : "uce_hud.pak");
  if (plate != "game") t.look = file("uce_plate_" + plate + ".pak");
}

}  // namespace rt
