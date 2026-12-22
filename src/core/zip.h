#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ps {

// Minimal ZIP reader (stored + deflate, zip64) and a stored-only writer.
class ZipReader {
 public:
  struct Entry {
    std::string name;
    uint16_t method = 0;
    uint32_t crc = 0;
    uint64_t compSize = 0, size = 0, localOffset = 0;
    int64_t mtime = 0;  // Unix time from the entry's DOS date and time (local time); 0 if unset
    bool isDir() const { return !name.empty() && name.back() == '/'; }
  };

  static std::unique_ptr<ZipReader> Open(const std::string& path, std::string* err);
  ~ZipReader();
  const std::vector<Entry>& entries() const { return entries_; }

  // Streams the decompressed entry to `sink`; sink returns false to stop early.
  // Returns true when the entry was fully read (or stopped by the sink) without error.
  bool Stream(const Entry& e, const std::function<bool(const uint8_t*, size_t)>& sink, std::string* err) const;
  std::vector<uint8_t> ReadPrefix(const Entry& e, size_t n) const;
  bool ExtractTo(const Entry& e, const std::string& dst, std::string* err,
                 const std::function<void(uint64_t done)>& progress = nullptr) const;

 private:
  ZipReader() = default;
  bool readAt(uint64_t off, void* dst, size_t n) const;
  int fd_ = -1;
  uint64_t size_ = 0;
  std::vector<Entry> entries_;
};

class ZipWriter {
 public:
  explicit ZipWriter(const std::string& path);
  ~ZipWriter();
  bool ok() const { return f_ != nullptr; }
  bool AddFile(const std::string& name, const std::string& srcPath);
  bool AddBytes(const std::string& name, const void* data, size_t n);
  bool Finish();

 private:
  struct Rec {
    std::string name;
    uint32_t crc;
    uint64_t size, offset;
    uint16_t dosTime, dosDate;
  };
  bool putEntry(const std::string& name, int64_t mtime, const std::function<bool(const std::function<bool(const void*, size_t)>&)>& gen);
  FILE* f_ = nullptr;
  std::vector<Rec> recs_;
};

}  // namespace ps
