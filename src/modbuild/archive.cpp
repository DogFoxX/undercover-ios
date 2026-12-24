#include "../core/posix_compat.h"

#include "archive.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "../runtime/inflate.h"
#ifndef _WIN32
#include <sys/mman.h>
#endif

namespace modbuild {

uint32_t Crc32(const uint8_t* p, size_t n, uint32_t crc) {
  static const auto t = [] {
    std::vector<uint32_t> v(8 * 256);
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320 & (0 - (c & 1)));
      v[i] = c;
    }
    for (int k = 1; k < 8; k++)
      for (int i = 0; i < 256; i++) v[k * 256 + i] = v[(k - 1) * 256 + i] >> 8 ^ v[v[(k - 1) * 256 + i] & 255];
    return v;
  }();
  crc = ~crc;
  for (; n >= 8; n -= 8, p += 8) {
    uint32_t a, b;
    memcpy(&a, p, 4), memcpy(&b, p + 4, 4);
    a ^= crc;
    crc = t[7 * 256 + (a & 255)] ^ t[6 * 256 + (a >> 8 & 255)] ^ t[5 * 256 + (a >> 16 & 255)] ^ t[4 * 256 + (a >> 24)] ^ t[3 * 256 + (b & 255)] ^
          t[2 * 256 + (b >> 8 & 255)] ^ t[256 + (b >> 16 & 255)] ^ t[b >> 24];
  }
  for (; n; n--) crc = crc >> 8 ^ t[(crc ^ *p++) & 255];
  return ~crc;
}

InFile::InFile(const std::string& path) : fd_(open(path.c_str(), O_RDONLY)) {
  struct stat st;
  if (fd_ >= 0 && !fstat(fd_, &st)) size_ = uint64_t(st.st_size);
}
InFile::~InFile() {
  if (fd_ >= 0) close(fd_);
}
bool InFile::At(uint64_t off, void* dst, size_t n) const {
  auto p = static_cast<uint8_t*>(dst);
  while (n) {
    const ssize_t r = pread(fd_, p, n, (off_t)off);
    if (r <= 0) return false;
    p += r, off += uint64_t(r), n -= size_t(r);
  }
  return true;
}

#ifdef _WIN32
static bool Map(const std::string& path, uint64_t size, uint8_t** data, uint64_t* got, void** handle) {
  HANDLE f = CreateFileA(path.c_str(), size ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ, nullptr, size ? CREATE_ALWAYS : OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER z;
  if (!size && GetFileSizeEx(f, &z)) *got = uint64_t(z.QuadPart);
  else *got = size;
  HANDLE m = CreateFileMappingA(f, nullptr, size ? PAGE_READWRITE : PAGE_READONLY, DWORD(size >> 32), DWORD(size), nullptr);
  *data = m ? static_cast<uint8_t*>(MapViewOfFile(m, size ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, 0)) : nullptr;
  if (m) CloseHandle(m);
  *handle = f;
  if (!*data) CloseHandle(f);
  return *data;
}
void MappedFile::Close() {
  if (data_) UnmapViewOfFile(data_), CloseHandle(handle_);
  data_ = nullptr;
}
#else
static bool Map(const std::string& path, uint64_t size, uint8_t** data, uint64_t* got, void**) {
  const int fd = size ? open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644) : open(path.c_str(), O_RDONLY);
  if (fd < 0) return false;
  struct stat st;
  void* p = MAP_FAILED;
  if (size ? !ftruncate(fd, (off_t)size) : !fstat(fd, &st)) {
    *got = size ? size : uint64_t(st.st_size);
    if (*got) p = mmap(nullptr, size_t(*got), size ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd, 0);
  }
  close(fd);
  *data = p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
  return *data;
}
void MappedFile::Close() {
  if (data_) munmap(data_, size_t(size_));
  data_ = nullptr;
}
#endif
bool MappedFile::Create(const std::string& path, uint64_t size) { return Close(), size && Map(path, size, &data_, &size_, &handle_); }
bool MappedFile::Open(const std::string& path) { return Close(), Map(path, 0, &data_, &size_, &handle_); }

int Archive::Find(const std::string& tail) const {
  int found = -1;
  for (size_t i = 0; i < items_.size(); i++) {
    const std::string& n = items_[i].name;
    if (n.size() < tail.size() || strcasecmp(n.c_str() + n.size() - tail.size(), tail.c_str())) continue;
    if (n.size() > tail.size() && n[n.size() - tail.size() - 1] != '/') continue;
    if (found >= 0) return -1;
    found = int(i);
  }
  return found;
}
bool Archive::ReadMany(const std::vector<int>& items, const std::function<bool(int, Bytes&&)>& got, const std::function<bool(uint64_t)>& progress,
                       std::string* err) {
  uint64_t done = 0;
  for (int i : items) {
    Bytes b;
    if (!Read(i, &b, err)) return false;
    done += b.size();
    if (!got(i, std::move(b)) || (progress && !progress(done))) return true;
  }
  return true;
}
uint64_t Archive::Work(const std::vector<int>& items) const {
  uint64_t n = 0;
  for (int i : items) n += items_[i].size;
  return n;
}
bool Archive::ReadToFile(int item, const std::string& path, const std::function<bool(uint64_t)>&, std::string* err) {
  Bytes b;
  if (!Read(item, &b, err)) return false;
  FILE* f = fopen(path.c_str(), "wb");
  bool ok = f && fwrite(b.data(), 1, b.size(), f) == b.size();
  if (f) ok = !fclose(f) && ok;
  if (!ok) *err = "no room for " + items_[item].name;
  return ok;
}

namespace {
class Zip : public Archive {
 public:
  explicit Zip(const std::string& path) : file_(path) {}
  bool Load(std::string* err) {
    *err = "the ZIP file is damaged";
    const uint64_t n = file_.size(), k = std::min<uint64_t>(n, 65557);
    Bytes t(static_cast<size_t>(k));
    if (k < 22 || !file_.At(n - k, t.data(), t.size())) return false;
    int64_t e = int64_t(k) - 22;
    while (e >= 0 && memcmp(&t[size_t(e)], "PK\5\6", 4)) e--;
    if (e < 0) return false;
    uint64_t count = U(&t[size_t(e) + 10], 2), size = U(&t[size_t(e) + 12], 4), at = U(&t[size_t(e) + 16], 4);
    if (e >= 20 && !memcmp(&t[size_t(e) - 20], "PK\6\7", 4)) {
      uint8_t z[56];
      if (!file_.At(U(&t[size_t(e) - 12], 8), z, 56) || memcmp(z, "PK\6\6", 4)) return false;
      count = U(z + 32, 8), size = U(z + 40, 8), at = U(z + 48, 8);
    }
    if (size > 1 << 28 || at + size > n) return false;
    Bytes c(static_cast<size_t>(size));
    if (size && !file_.At(at, c.data(), c.size())) return false;
    for (size_t o = 0; count && o + 46 <= c.size(); count--) {
      if (memcmp(&c[o], "PK\1\2", 4)) return false;
      const size_t nl = size_t(U(&c[o + 28], 2)), xl = size_t(U(&c[o + 30], 2)), cl = size_t(U(&c[o + 32], 2));
      if (o + 46 + nl + xl > c.size()) return false;
      Item it;
      Where w;
      it.crc = uint32_t(U(&c[o + 16], 4)), it.hasCrc = true;
      w.packed = U(&c[o + 20], 4), it.size = U(&c[o + 24], 4), w.at = U(&c[o + 42], 4), w.method = int(U(&c[o + 10], 2));
      if (c[o + 8] & 1) return *err = "the ZIP file has a password", false;
      it.name.assign(reinterpret_cast<char*>(&c[o + 46]), nl);
      std::replace(it.name.begin(), it.name.end(), '\\', '/');
      for (size_t x = o + 46 + nl, end = x + xl; x + 4 <= end; x += 4 + size_t(U(&c[x + 2], 2))) {
        if (U(&c[x], 2) != 1) continue;
        size_t p = x + 4;
        for (uint64_t* v : {&it.size, &w.packed, &w.at})
          if (*v == 0xFFFFFFFF && p + 8 <= end) *v = U(&c[p], 8), p += 8;
      }
      if (!it.name.empty() && it.name.back() != '/') items_.push_back(it), at_.push_back(w);
      o += 46 + nl + xl + cl;
    }
    if (items_.empty()) return *err = "the ZIP file is empty", false;
    return err->clear(), true;
  }
  bool Read(int i, Bytes* out, std::string* err) override {
    const Where& w = at_[i];
    *err = items_[i].name + " couldn't be unpacked";
    uint8_t h[30];
    if (items_[i].size > 1u << 30 || w.packed > 1u << 30 || !file_.At(w.at, h, 30) || memcmp(h, "PK\3\4", 4)) return false;
    Bytes in(static_cast<size_t>(w.packed));
    if (w.packed && !file_.At(w.at + 30 + U(h + 26, 2) + U(h + 28, 2), in.data(), in.size())) return false;
    out->resize(size_t(items_[i].size));
    if (w.method == 0) {
      if (in.size() != out->size()) return false;
      *out = std::move(in);
    } else if (w.method != 8 || (!out->empty() && !rt::Inflate(in.data(), in.size(), out->data(), out->size()).Run(true))) {
      return false;
    }
    if (Crc32(out->data(), out->size()) != items_[i].crc) return false;
    return err->clear(), true;
  }

 private:
  struct Where {
    uint64_t at = 0, packed = 0;
    int method = 0;
  };
  static uint64_t U(const uint8_t* p, int n) {
    uint64_t v = 0;
    memcpy(&v, p, size_t(n));
    return v;
  }
  InFile file_;
  std::vector<Where> at_;
};
}  // namespace

std::unique_ptr<Archive> Archive::Open(const std::string& path, std::string* err) {
  uint8_t h[8] = {};
  {
    InFile f(path);
    if (!f.ok() || f.size() < 32 || !f.At(0, h, 8)) return *err = "the file can't be read", nullptr;
  }
  if (!memcmp(h, "Rar!\x1A\x07\x00", 7)) return *err = "a RAR file of an old kind: pack it as ZIP", nullptr;
  if (!memcmp(h, "Rar!", 4)) return OpenRar(path, err);
  if (!memcmp(h, "7z\xBC\xAF", 4)) return OpenSevenZip(path, err);
  if (memcmp(h, "PK", 2)) return *err = "not a ZIP, RAR or 7z file", nullptr;
  auto z = std::make_unique<Zip>(path);
  if (!z->Load(err)) return nullptr;
  return z;
}

}  // namespace modbuild
