#pragma once
// A mod's download made into what this port uses, on the device: into a folder with mods.dat, packs of pictures (.pak) and
// of files. The download itself isn't changed, and nothing of it is run.
#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "overhauls.h"

namespace modbuild {

// By what is in it, not by its name.
std::optional<Mod> Identify(const Archive& a);

// How far it is: 0 to 1, from any thread. Returning false stops the build.
using Progress = std::function<bool(double)>;

// Changes when what a build makes does: an older one is made again.
constexpr int BuildVersion(Mod m) { return m == Mod::Exposed ? 5 : m == Mod::Reformed ? 2 : 1; }

// Everything into `folder` (there already, empty). False: what went wrong is in `err`, empty when stopped.
bool Build(const std::string& archive, const std::string& iso, const std::string& folder, const Progress& progress, Log& log, std::string* err);

// UCE's options are switches in its scripts: its table is made from the scripts kept in `folder` (well under a second).
ExposedOptions ExposedDefaults();
// `dlc`: the file of the Challenge Series Expansion pack, or empty: its files stand in for the disc's.
bool ExposedTable(const std::string& folder, const std::string& iso, const std::string& dlc, const ExposedOptions& o, const std::string& out, std::string* err);
// What else depends on the game's own files: the cars' tables, vinyls, and the global file with the World Map Patch's names. A build
// makes it for the disc alone (uce_game.pak); made again when the pack comes or goes.
bool ExposedGame(const std::string& folder, const std::string& iso, const std::string& dlc, const std::string& out, Log& log, std::string* err);

// ---- parts of it ----

class Work {
 public:
  Work(const Progress& p, double total) : progress_(p), total_(total) {}
  void Did(double n) {
    std::lock_guard<std::mutex> l(m_);
    done_ += n;
    if (progress_ && !progress_(std::min(done_ / total_, 1.0))) stop_ = true;
  }
  void Fail(const std::string& why) {
    std::lock_guard<std::mutex> l(m_);
    if (err_.empty()) err_ = why;
    stop_ = true;
  }
  bool stopped() const { return stop_; }
  const std::string& why() const { return err_; }

 private:
  const Progress& progress_;
  double total_, done_ = 0;
  std::mutex m_;
  std::atomic<bool> stop_{false};
  std::string err_;
};
template <class F>
void Parallel(size_t n, F fn, unsigned most = 6) {
  std::atomic<size_t> next{0};
  auto run = [&] { for (size_t i; (i = next++) < n;) fn(i); };
  std::vector<std::thread> t;
  const unsigned k = std::min<unsigned>({most, std::max(2u, std::thread::hardware_concurrency()), unsigned(n)});
  for (unsigned i = 1; i < k; i++) t.emplace_back(run);
  run();
  for (auto& x : t) x.join();
}

// A file of the PC game as the 360's, by its name in the game (cars, engine sounds; others as they are).
bool GameFile(const std::string& name, Bytes&& in, Bytes* out, std::string* why);

bool TriCity(Archive& a, const std::string& folder, const Progress& progress, Log& log, std::string* err);
// exposed.cpp
bool Exposed(Archive& a, const GameDisc& g, const std::string& folder, const Progress& progress, Log& log, std::string* err);
// reformed.cpp
bool ReformedCarTables(Archive& a, const GameDisc& g, Bytes* out, std::string* err);
double ReformedCarsWork(const Archive& a);
void ReformedCars(Archive& a, const GameDisc& g, const std::string& folder, Work& w, Log& log);  // its new cars, all engine sounds
double ReformedPicturesWork(const Archive& a);
void ReformedPictures(Archive& a, const std::string& folder, Work& w, Log& log);
void ReformedTexts(Archive& a, DataBlocks* out, Log& log);
void ReformedScreens(Archive& a, const GameDisc& g, const std::string& folder, Work& w, Log& log);  // looks.lut, the beta HUD

}  // namespace modbuild
