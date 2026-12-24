#pragma once
// The game's own files, read from the player's disc image: they are in archives, by the hashes of their names.
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "archive.h"
#include "../core/iso.h"

namespace rt {
class StfsPackage;
}
namespace modbuild {

Bytes Unpack(const uint8_t* d, size_t n);  // EA's JDLZ; anything else as it is

class GameDisc {
 public:
  // `dlc`: a content package (the Challenge Series Expansion) whose files the game takes in place of the disc's; empty: none.
  static std::unique_ptr<GameDisc> Open(const std::string& iso, std::string* err, const std::string& dlc = "");
  ~GameDisc();
  bool Has(const std::string& name) const { return files_.count(Hash(name)) != 0; }
  uint32_t Size(const std::string& name) const;
  // "GLOBAL\\ATTRIBUTES.BIN". Empty: not there, or not read. Any thread.
  Bytes Read(const std::string& name, bool unpack = true) const;
  bool ReadPart(const std::string& name, uint64_t off, size_t n, Bytes* out) const;  // as it is on the disc
  std::string Text(const std::string& name) const {
    const Bytes b = Read(name);
    return std::string(b.begin(), b.end());
  }

 private:
  struct Place {
    uint32_t archive, sector, size;
  };
  static uint32_t Hash(const std::string& name);
  bool ReadAt(const Place& p, uint64_t off, size_t n, uint8_t* out) const;
  std::unique_ptr<ps::XdvdfsImage> image_;
  std::shared_ptr<rt::StfsPackage> pack_;
  int packFile_ = -1;  // its archive
  uint32_t packArchive_ = ~0u;
  std::unordered_map<uint32_t, ps::XdvdfsImage::Entry> archives_;
  std::unordered_map<uint32_t, Place> files_;
};

}  // namespace modbuild
