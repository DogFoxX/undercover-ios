#include "build.h"

#include "cars.h"
#include "sounds.h"

#include <algorithm>
#include <cstring>

namespace modbuild {
namespace {

bool Ends(const std::string& s, const char* tail) {
  const size_t n = strlen(tail);
  if (s.size() < n) return false;
  for (size_t i = 0; i < n; i++)
    if (tolower(uint8_t(s[s.size() - n + i])) != tolower(uint8_t(tail[i]))) return false;
  return true;
}
bool Any(const Archive& a, const char* tail) {
  for (auto& i : a.items())
    if (Ends(i.name, tail)) return true;
  return false;
}

// The mod's scripts, by their places in the archive.
bool Texts(Archive& a, std::map<std::string, std::string>* text, std::string* err) {
  std::vector<int> want;
  for (size_t i = 0; i < a.items().size(); i++)
    if (Ends(a.items()[i].name, ".nfsms") && a.items()[i].size < (16u << 20)) want.push_back(int(i));
  return a.ReadMany(want, [&](int i, Bytes&& b) { return (*text)[a.items()[i].name] = std::string(b.begin(), b.end()), true; }, nullptr, err);
}

bool DirectorsCut(Archive& a, const GameDisc& g, const std::string& folder, const Progress& progress, Log& log, std::string* err) {
  std::map<std::string, std::string> text;
  Db x;
  DataBlocks out;
  if (!Texts(a, &text, err) || !ReadGameDb(g, &x, err)) return false;
  if (progress && !progress(0.4)) return false;
  AddDefinitions(x, &out), DirectorsCutData(x, text, &out, log);
  return out.Write(folder + "/mods.dat", err);
}

bool Reformed(Archive& a, const GameDisc& g, const std::string& folder, const Progress& progress, Log& log, std::string* err) {
  const double kData = 60e6;
  Work w(progress, kData + ReformedPicturesWork(a) + ReformedCarsWork(a));
  {
    std::map<std::string, std::string> text;
    Db p, x;
    DataBlocks out;
    if (!Texts(a, &text, err) || !ReadGameDb(g, &x, err)) return false;
    w.Did(kData / 3);
    for (const char* f : {"attributes.bin", "FE_ATTRIB.BIN", "cars_vault.BIN", "gameplay.bin"}) {  // (the PC's own, for its installer to take the mod out again)
      Bytes b;
      const int i = a.Find(std::string("BinaryData/Uninstaller/GLOBAL/") + f);
      if (i < 0) return *err = std::string(f) + " isn't in the mod's file", false;
      if (!a.Read(i, &b, err)) return false;
      if (!p.Add(std::string(b.begin(), b.end()), false)) return *err = std::string("can't read the mod's ") + f, false;
    }
    if (w.stopped()) return false;
    AddDefinitions(x, &out), ReformedData(p, x, text, &out, log), ReformedTexts(a, &out, log);
    if (!out.Write(folder + "/mods.dat", err)) return false;
    w.Did(kData * 2 / 3);
  }
  if (!w.stopped()) ReformedScreens(a, g, folder, w, log);
  if (!w.stopped()) ReformedPictures(a, folder, w, log);
  if (!w.stopped()) ReformedCars(a, g, folder, w, log);
  return *err = w.why(), !w.stopped();
}

}  // namespace

bool GameFile(const std::string& name, Bytes&& in, Bytes* out, std::string* why) {
  if (Ends(name, "geometry.bin")) return CarGeometry(in, out, why);
  if (Ends(name, "textures.bin")) return CarTextures(in, out, why);
  if (Ends(name, ".tmx")) return EngineSound(in, out, why);
  *out = std::move(in);
  return true;
}

std::optional<Mod> Identify(const Archive& a) {
  if (Any(a, "/NFSUCDC PT5.nfsms")) return Mod::DirectorsCut;
  if (Any(a, "BinaryData/VisualMods/UCVE/INGAMEA.BUN") && Any(a, "BinaryData/Uninstaller/GLOBAL/attributes.bin")) return Mod::Reformed;
  if (Any(a, "DATA/visttmt/INGAMETEXTURES.bin")) return Mod::Exposed;
  if (a.items().size() < 20 && Any(a, "STREAML8R_MW2.BUN")) return Mod::TriCity;
  return {};
}

bool Build(const std::string& archive, const std::string& iso, const std::string& folder, const Progress& progress, Log& log, std::string* err) {
  err->clear();
  const auto a = Archive::Open(archive, err);
  if (!a) return false;
  const auto what = Identify(*a);
  if (!what) return *err = "this isn't one of the supported mods", false;
  if (*what == Mod::TriCity) return TriCity(*a, folder, progress, log, err);
  const auto g = GameDisc::Open(iso, err);
  if (!g) return false;
  if (*what == Mod::DirectorsCut) return DirectorsCut(*a, *g, folder, progress, log, err);
  if (*what == Mod::Reformed) return Reformed(*a, *g, folder, progress, log, err);
  return Exposed(*a, *g, folder, progress, log, err) && ExposedGame(folder, iso, "", folder + "/uce_game.pak", log, err) &&
         ExposedTable(folder, iso, "", ExposedDefaults(), folder + "/mods.dat", err);
}

}  // namespace modbuild
