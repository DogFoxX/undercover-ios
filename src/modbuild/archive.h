#pragma once
// The mods' downloads as they are: ZIP, RAR (version 5 and later) and 7z. Decoders of our own; only what these
// need: no passwords, no volumes, no solid RAR, and of 7z's methods LZMA, LZMA2 and stored.
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace modbuild {

using Bytes = std::vector<uint8_t>;

class Archive {
 public:
  struct Item {
    std::string name;  // with '/' between folders
    uint64_t size = 0;
    uint32_t crc = 0;
    bool hasCrc = false;
  };
  static std::unique_ptr<Archive> Open(const std::string& path, std::string* err);
  virtual ~Archive() = default;

  const std::vector<Item>& items() const { return items_; }
  // Index of the only item whose name ends with `tail` (case ignored, '/' before it), -1: none.
  int Find(const std::string& tail) const;

  // One item. May be called from several threads at once, but not usefully so for a 7z (it unpacks all before it, too).
  virtual bool Read(int item, Bytes* out, std::string* err) = 0;
  // Several, in the archive's order. `got` returns false to stop. `done`: bytes unpacked so far.
  virtual bool ReadMany(const std::vector<int>& items, const std::function<bool(int, Bytes&&)>& got,
                        const std::function<bool(uint64_t done)>& progress, std::string* err);
  // ReadMany leaves out the item's first bytes, where that saves memory (7z); else it gives the item whole.
  void Skip(int item, uint64_t bytes) { skip_[item] = bytes; }
  // How many bytes ReadMany unpacks for these.
  virtual uint64_t Work(const std::vector<int>& items) const;
  // Straight to a file: for one too large for memory.
  virtual bool ReadToFile(int item, const std::string& path, const std::function<bool(uint64_t done)>& progress, std::string* err);

 protected:
  std::vector<Item> items_;
  std::map<int, uint64_t> skip_;
};

uint32_t Crc32(const uint8_t* p, size_t n, uint32_t crc = 0);

// A file read from any thread.
class InFile {
 public:
  explicit InFile(const std::string& path);
  ~InFile();
  bool ok() const { return fd_ >= 0; }
  uint64_t size() const { return size_; }
  bool At(uint64_t off, void* dst, size_t n) const;

 private:
  int fd_ = -1;
  uint64_t size_ = 0;
};

// A file as memory: created with `size` bytes to write, or an existing one to read (size 0).
class MappedFile {
 public:
  bool Create(const std::string& path, uint64_t size);
  bool Open(const std::string& path);
  ~MappedFile() { Close(); }
  void Close();
  uint8_t* data() const { return data_; }
  uint64_t size() const { return size_; }

 private:
  uint8_t* data_ = nullptr;
  uint64_t size_ = 0;
  void* handle_ = nullptr;
};

std::unique_ptr<Archive> OpenRar(const std::string& path, std::string* err);
std::unique_ptr<Archive> OpenSevenZip(const std::string& path, std::string* err);

}  // namespace modbuild
