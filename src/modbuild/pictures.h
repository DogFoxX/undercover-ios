#pragma once
// The mods' pictures: read from the PC game's texture packs, DDS files and the exports of the Binary tool; written as the app's
// packs (src/runtime/hd_textures.cpp).
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "archive.h"

namespace modbuild {

// EA's packings by what the data starts with (JDLZ, RFPK, RAWW, and the kind in pieces); false: none of them, or broken.
bool UnpackAny(const uint8_t* d, size_t n, Bytes* out);
Bytes PackRef(const Bytes& in);  // RFPK, header and all

enum : int { kDxt1 = 18, kDxt3 = 19, kDxt5 = 20, kArgb = 6, kAlpha = 59, kDxn = 49 };
struct Picture {
  uint32_t key = 0;
  std::string name;
  int w = 0, h = 0, format = 0;
  Bytes data;    // the largest level
  Bytes record;  // of an export: 42 bytes of what it says about it
};
// All pictures of a file, whatever it is of those. `want` (if any): only those keys.
void ReadPictures(const std::string& fileName, const uint8_t* d, size_t n, const std::function<bool(uint32_t)>& want, std::vector<Picture>* out);

struct PackEntry {
  uint32_t key = 0, like = 0, blend = 0;
  int w = 0, h = 0, gameW = 0, gameH = 0, format = 0, levels = 0;
  uint32_t size = 0;
  Bytes packed;
};
// `mips`: down to 1x1, else two levels. Larger than `side` is made smaller.
PackEntry MakeEntry(const Picture& p, bool mips, int side = 2048);
PackEntry LeaveToGame(uint32_t key);
bool WritePack(const std::string& path, std::vector<PackEntry> e, std::string* err);

// Pixels as RGBA, one byte each.
std::vector<uint8_t> Decode(const Picture& p);
void Half(std::vector<uint8_t>* rgba, int* w, int* h, bool sky = false);  // half as large, each side at least 1
void EncodeDxt5(const std::vector<uint8_t>& rgba, int w, int h, Bytes* out);

// Files of a mod's own in place of the game's (src/runtime/files.cpp): written one after the other.
class FilePack {
 public:
  bool Open(const std::string& path, size_t room);  // room: for how many files at most
  bool Add(const std::string& name, const uint8_t* d, size_t n);
  bool Start(const std::string& name);  // one in parts, each after the last
  bool More(const uint8_t* d, size_t n);
  void Rename(const std::map<std::string, std::string>& to);  // before Close; one that isn't in it isn't listed
  bool Close(std::string* err);
  ~FilePack();

 private:
  std::string path_;
  FILE* f_ = nullptr;
  uint64_t at_ = 0;
  struct Item {
    std::string name;
    uint64_t at, size;
  };
  std::vector<Item> items_;
  size_t first_ = 0;
  bool bad_ = false;
};

}  // namespace modbuild
