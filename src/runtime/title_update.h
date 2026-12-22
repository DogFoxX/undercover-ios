#pragma once
// Title Update 3, applied at launch: required (the recompiled code is the
// game with it applied, src/runtime/guest_build.h).
//
// TU3.zip (as distributed: one title-update package per disc version, each an
// STFS "LIVE" package), or one such package on its own, is looked for next to
// the ISO, then in the app's root.
// The package used is the one whose header carries the disc executable's media
// ID. Its default.xexp is applied to the disc's default.xex in memory and its
// data files (ZDIR.BIN, NAMES.HOO, 50BOOST.BIN) are written to <root>/update,
// which becomes the game's update: drive.
#include <cstdint>
#include <string>
#include <vector>

namespace rt {

struct TitleUpdate {
  bool found = false;          // a TU3.zip was found
  std::string zipPath;
  std::string name;            // the package's display name
  uint32_t mediaId = 0;
  std::vector<uint8_t> xex;    // the patched executable
  std::string dataDir;         // host directory of the update: drive
};

// A title update chosen in the launcher (System tab, "Choose TU3 from Files") is
// applied at once instead: the package for the disc is unpacked into a folder
// of the app's own (not Documents), and that is used, before any file.

// The title update file in `dir`: TU3.zip (any case), else a bare TU package
// (TU_*, an STFS "LIVE" file such as TU_12K2212_000001C000000.00000000000GB).
// Empty when there is none.
std::string FindTitleUpdateFile(const std::string& dir);

// Checks a title update file against the disc (launcher): whether it holds a
// package for `discMediaId`, and that package's display name.
struct TitleUpdateCheck {
  bool ok = false;
  std::string name, error;
};
TitleUpdateCheck CheckTitleUpdate(const std::string& path, uint32_t discMediaId);

// The applied one: unpacks the package for `discMediaId` from `path` into `dir`
// (default.xexp, the update: drive's files in update/, and applied.txt), in place
// of what was there. The file itself is only read.
TitleUpdateCheck ApplyTitleUpdate(const std::string& path, uint32_t discMediaId, const std::string& dir);
struct AppliedTitleUpdate {
  bool found = false;
  std::string file, name;  // the file it came from (its name), the package's display name
  uint32_t mediaId = 0;
};
AppliedTitleUpdate ReadAppliedTitleUpdate(const std::string& dir);
// Where it is, for PrepareTitleUpdate (set before boot; empty: none).
void SetAppliedTitleUpdateDir(const std::string& dir);

// Finds and applies the title update for the game in isoPath (the applied one
// if it is for this disc, else a file next to the ISO, then in appRoot). False (err set) when there is none, or when it
// cannot be used for this disc.
bool PrepareTitleUpdate(const std::string& isoPath, const std::string& appRoot, TitleUpdate* tu, std::string* err);

}  // namespace rt
