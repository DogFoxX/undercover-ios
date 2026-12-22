#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ps {

// ---- DLC (Xbox 360 STFS LIVE/PIRS/CON packages) ----
struct StfsHeader {
  std::string magic;        // "LIVE", "PIRS" or "CON "
  uint32_t contentType = 0; // 0x2 = marketplace content
  uint32_t titleId = 0;
  std::string displayName;  // English display name, UTF-8
};

bool ParseStfsHeader(const uint8_t* d, size_t n, StfsHeader* out);
bool ReadStfsHeader(const std::string& path, StfsHeader* out);

struct DlcPackage {
  std::string name;  // real DLC name from the package header
  std::string path;
  uint64_t size = 0;
};

// Recursively finds the supported Undercover DLC packages (known_dlc.h) below `dir`
// (folder names ignored).
std::vector<DlcPackage> ScanDlc(const std::string& dir);

// Scans a zip recursively for Undercover DLC packages and extracts each into
// <dlcDir>/<real name>/<package file name>. Returns the imported names.
// Only the supported packs (known_dlc.h) are imported, others are skipped. A zip without a supported one gives none
// and no error.
std::vector<std::string> ImportDlcZip(const std::string& zipPath, const std::string& dlcDir, std::string* err,
                                      const std::function<void(double)>& progress = nullptr);

// Makes a DLC/save name safe as a single path component.
std::string SafeFolderName(const std::string& name);

// ---- Saves: the folder of one profile (profiles.h) ----
struct SaveSummary {
  bool exists = false;
  int fileCount = 0;
  int64_t lastModified = 0;
  int64_t cash = -1;  // the career's; -1: no career, or not one that can be read
  int level = 0;      // its wheelman level, 1 to 18; 0 as -1 above
};
SaveSummary ReadSaveSummary(const std::string& saveDir);  // (the profile's own file doesn't count as a save)

}  // namespace ps
