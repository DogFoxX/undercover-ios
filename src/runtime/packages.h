#pragma once
// Read-only access to Xbox 360 STFS packages (LIVE/PIRS/CON) in place, without
// extracting them: the game's downloadable content is mounted from these.
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace rt {

class StfsPackage {
 public:
  struct Entry {
    std::string name;
    bool dir = false;
    bool consecutive = true;  // the file's blocks follow each other (marketplace packages)
    uint32_t start = 0, blocks = 0;
    uint64_t size = 0;
    int parent = -1;  // index of the folder entry, -1 = the package root
  };
  // Reads the header and the file table. nullptr (and *err) if not a package.
  static std::shared_ptr<StfsPackage> Open(const std::string& path, std::string* err);
  ~StfsPackage();

  // Finds a path inside the package ('\' or '/', any case). "" is the root
  // (*index -1).
  bool Find(const std::string& sub, int* index) const;
  std::vector<int> List(int dir) const;  // the entries in a folder (-1 = root)
  const Entry& entry(int i) const { return entries_[i]; }
  size_t Read(int index, uint64_t off, void* dst, size_t len);  // thread-safe

  std::string hostPath, fileName;  // the package file and its name (the content's file name)
  std::string displayName;         // English display name
  uint32_t contentType = 0, titleId = 0, mediaId = 0;

 private:
  uint64_t BlockOffset(uint32_t block) const;
  std::vector<Entry> entries_;  // indexed by file table slot (empty slots kept, unnamed)
  uint64_t firstBlock_ = 0;
  uint32_t hashTables_ = 1;  // hash table copies per level: 1 read-only, 2 writable
  uint64_t fileSize_ = 0;
  void* file_ = nullptr;  // FILE*
  std::mutex mu_;
};

// The Undercover downloadable content found anywhere below `dir` (folder names
// don't matter), each package once.
std::vector<std::shared_ptr<StfsPackage>> ScanContentPackages(const std::string& dir);

}  // namespace rt
