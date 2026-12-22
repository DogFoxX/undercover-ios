#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ps {

// Read-only view of an Xbox 360 disc image (XDVDFS / "XISO").
class XdvdfsImage {
 public:
  struct Entry {
    std::string name;
    uint32_t sector = 0;
    uint32_t size = 0;
    uint8_t attr = 0;
    bool isDir() const { return attr & 0x10; }
  };

  static std::unique_ptr<XdvdfsImage> Open(const std::string& path, std::string* err);
  ~XdvdfsImage();

  uint64_t partitionBase() const { return base_; }
  uint64_t imageSize() const { return size_; }

  // Case-insensitive lookup of a path like "Movies/attract_english_ntsc.vp6".
  bool Find(const std::string& path, Entry* out) const;
  std::vector<Entry> List(const Entry& dir) const;
  Entry Root() const;
  // Reads from a file entry; returns bytes read.
  size_t Read(const Entry& file, uint64_t offset, void* dst, size_t len) const;
  bool ReadRaw(uint64_t offset, void* dst, size_t len) const;

 private:
  XdvdfsImage() = default;
  void Walk(const std::vector<uint8_t>& table, uint32_t off, std::vector<Entry>* out, int depth) const;
  int fd_ = -1;
  uint64_t base_ = 0, size_ = 0;
  uint32_t rootSector_ = 0, rootSize_ = 0;
};

struct GameIsoInfo {
  bool readable = false;   // XDVDFS parsed and default.xex found
  bool isUS = false;       // matches the supported US disc (Title Update 3 is applied at launch)
  uint32_t titleId = 0, mediaId = 0, region = 0;
  uint64_t fileSize = 0;
  std::string path, fileName, reason;
};

constexpr uint32_t kTitleId = 0x45410876;   // Need for Speed Undercover
constexpr uint32_t kUsMediaId = 0x37D3322A; // US v1.0 disc
constexpr uint32_t kRegionNtscU = 0x000000FF;  // (the US disc's region is 0000FDFF: it runs on Asian consoles too)

GameIsoInfo InspectGameIso(const std::string& path);

// Parses XEX2 optional headers out of a header blob (first pe_offset bytes).
bool ParseXexIds(const uint8_t* d, size_t n, uint32_t* titleId, uint32_t* mediaId, uint32_t* region,
                 uint32_t* entryPoint, uint32_t* baseAddr);

}  // namespace ps
