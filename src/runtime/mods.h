#pragma once
// The overhauls (launcher, Game tab, "Overhauls"): Director's Cut, Project Reformed or Undercover
// Exposed, one of them. Changes to the game's attribute databases and texts, made in memory as the
// game loads them, from the mod's mods.dat, which the app makes from the mod's download
// (src/modbuild). The disc and the save aren't changed.
#include <string>
#include <functional>
#include <utility>
#include <vector>

#include "hd_textures.h"

namespace rt {

enum class Overhaul { Off, DirectorsCut, Reformed, Exposed };  // (Exposed: its options are in its mods.dat already)
struct ModChoice {
  Overhaul overhaul = Overhaul::Off;
  // Its parts.
  bool lighting = true, handling = true, camera = true, police = true, rivals = true;
  bool rivalSpeed = true, sounds = true;  // (Director's Cut only)
  // Project Reformed's choices, by their names in mods.dat ("handling.run"); empty or one that isn't
  // there: what it has anyway. Each only with its part: handling, difficulty (rivals), look
  // (lighting), view and fields of view (camera), police paint (police); the last two always.
  std::string handlingMode, difficulty, look, view, closeFov, farFov, copDesign, nitrous, route;
  bool cars = false, engineSounds = false;  // its new cars, its sounds (with their files: rt::SetModFiles)
  std::vector<std::string> extras;  // its installer's on/off extras ("x.nopatrol"), on top of all that
};

// Before Boot. dataFile: mods.dat.
void SetMods(const ModChoice& choice, const std::string& dataFile);
// Another choice of the same overhaul while the game runs, any thread: made ready in the background (a fraction of a
// second), then written into the game's memory between two frames. New cars, engine sounds, the beta HUD's part and
// Reformed's events and rivals stay as they were at Boot (files, and objects the game only makes then). With the choice's
// pictures (give the beta HUD's as they were at Boot), and whether its colour tables are on.
void ChangeMods(ModChoice choice, const std::string& dataFile, const TexturePacks& packs, bool colourTables);
uint32_t RecordHash(const char* name);  // as the databases have names
bool ReformedIsOn();
bool ModsAreOn();  // any overhaul
// The new cars to sell: the shop's record of each, and the car's (hashes).
const std::vector<std::pair<uint32_t, uint32_t>>& ModShop();

// The packs of files that go with Project Reformed's choices (rt::SetModFiles): the new cars, the sounds, and the beta HUD,
// whose screen has no place for the countdown to a race. `file`: a pack's path from its name, empty when it isn't there.
inline std::vector<std::string> ReformedFiles(ModChoice& c, bool betaHud, const std::function<std::string(const std::string&)>& file) {
  std::vector<std::string> files;
  auto add = [&](bool on, const char* name) {
    if (const std::string path = on ? file(name) : ""; !path.empty()) files.push_back(path);
    else return false;
    return true;
  };
  c.cars = add(c.cars, "reformed_cars.pak"), c.engineSounds = add(c.engineSounds, "reformed_sounds.pak");
  if (add(betaHud, "hud_beta_screen.pak")) c.extras.push_back("x.nocountdown");
  return files;
}

// Undercover Exposed's ride heights by body kit (kit_height.cpp). Before Boot.
void SetKitHeights(bool on);

// Undercover Exposed's. Its songs are there with or without being picked for races.
struct ExposedParts {
  bool cars = true;     // with the few sounds they have, and its vinyls
  bool world = true;    // the World Map Patch
  std::string barriers = "yellow";  // the race barriers' colour ("exient": another kind)
  bool intro = true;    // its first video
};
struct ExposedFileList {
  std::vector<std::string> packs, without;  // (rt::SetModFiles)
  bool world = false;  // the World Map Patch is among them
};
inline ExposedFileList ExposedFiles(ModChoice& c, const ExposedParts& p, const std::function<std::string(const std::string&)>& file) {
  ExposedFileList r;
  auto add = [&](const char* name) {
    const std::string path = file(name);
    if (!path.empty()) r.packs.push_back(path);
    return !path.empty();
  };
  const bool game = add("uce_game.pak");
  c.cars = p.cars && game && add("uce_cars.pak");
  if (!c.cars) r.without = {"tables\\cars", "tables\\vinyls", "cars\\vinyls\\vinyls.bin"};
  const bool world = p.world && game && add("uce_world_map.pak");
  r.world = world;
  if (!world || p.barriers == "exient") r.without.push_back("world\\global");
  if (!world || p.barriers != "exient") r.without.push_back("world\\global exient");
  add("uce_music.pak");
  if (p.intro) add("uce_intro.pak");
  return r;
}

}  // namespace rt
