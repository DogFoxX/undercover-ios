#include "packages.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <set>

#include "../core/iso.h"
#include "../core/log.h"

namespace fs = std::filesystem;

namespace rt {
namespace {
uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t Le24(const uint8_t* p) { return uint32_t(p[0] | p[1] << 8 | p[2] << 16); }
uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

std::string U8(const fs::path& p) {
  auto u = p.u8string();
  return std::string(u.begin(), u.end());
}

FILE* OpenRead(const std::string& path) {
#ifdef _WIN32
  return _wfopen(fs::u8path(path).wstring().c_str(), L"rb");
#else
  return fopen(path.c_str(), "rb");
#endif
}

bool Seek(FILE* f, uint64_t off) {
#ifdef _WIN32
  return _fseeki64(f, (int64_t)off, SEEK_SET) == 0;
#else
  return fseeko(f, (off_t)off, SEEK_SET) == 0;
#endif
}

std::string Lower(std::string s) {
  for (char& c : s) c = (char)tolower((unsigned char)c);
  return s;
}

std::string DisplayName(const uint8_t* p) {  // UTF-16BE -> UTF-8
  std::string out;
  for (size_t i = 0; i + 1 < 0x80; i += 2) {
    uint32_t c = uint32_t(p[i]) << 8 | p[i + 1];
    if (!c) break;
    if (c < 0x80) out += char(c);
    else if (c < 0x800) out += char(0xC0 | c >> 6), out += char(0x80 | (c & 0x3F));
    else out += char(0xE0 | c >> 12), out += char(0x80 | ((c >> 6) & 0x3F)), out += char(0x80 | (c & 0x3F));
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}
}  // namespace

std::shared_ptr<StfsPackage> StfsPackage::Open(const std::string& path, std::string* err) {
  FILE* f = OpenRead(path);
  if (!f) return (*err = "can't open " + path), nullptr;
  std::shared_ptr<StfsPackage> pkg(new StfsPackage);
  pkg->file_ = f;
  pkg->hostPath = path;
  pkg->fileName = U8(fs::u8path(path).filename());
  std::error_code ec;
  pkg->fileSize_ = fs::file_size(fs::u8path(path), ec);
  uint8_t h[0x1000];
  if (fread(h, 1, sizeof h, f) != sizeof h || (memcmp(h, "LIVE", 4) && memcmp(h, "PIRS", 4) && memcmp(h, "CON ", 4)))
    return (*err = "not an Xbox 360 package"), nullptr;
  pkg->contentType = Be32(h + 0x344);
  pkg->mediaId = Be32(h + 0x354);
  pkg->titleId = Be32(h + 0x360);
  pkg->displayName = DisplayName(h + 0x411);
  if (h[0x379] != 0x24 || Be32(h + 0x3A9) != 0)  // the STFS volume descriptor (not SVOD)
    return (*err = "not an STFS package"), nullptr;
  pkg->firstBlock_ = (Be32(h + 0x340) + 0xFFFull) & ~0xFFFull;
  pkg->hashTables_ = (h[0x37B] & 1) ? 1 : 2;
  uint32_t tableBlocks = Le16(h + 0x37C), tableStart = Le24(h + 0x37E);
  uint8_t t[0x1000];
  for (uint32_t b = 0; b < tableBlocks; b++) {
    if (!Seek(f, pkg->BlockOffset(tableStart + b)) || fread(t, 1, sizeof t, f) != sizeof t)
      return (*err = "damaged package (file table)"), nullptr;
    for (uint32_t j = 0; j < 64; j++) {
      const uint8_t* e = t + j * 64;
      Entry en;
      uint32_t nameLen = e[0x28] & 0x3F;
      if (nameLen) {
        en.name.assign((const char*)e, std::min<uint32_t>(nameLen, 0x28));
        en.dir = e[0x28] & 0x80;
        en.consecutive = e[0x28] & 0x40;
        en.blocks = Le24(e + 0x29);
        en.start = Le24(e + 0x2F);
        en.parent = int16_t(e[0x32] << 8 | e[0x33]);
        en.size = Be32(e + 0x34);
      }
      pkg->entries_.push_back(en);
    }
  }
  return pkg;
}

StfsPackage::~StfsPackage() {
  if (file_) fclose((FILE*)file_);
}

// Data block -> file offset. After every 170 data blocks comes a level-0 hash
// table, after every 170^2 a level-1 one and so on; each table is 1 block per
// copy (read-only packages keep one copy, writable ones two).
uint64_t StfsPackage::BlockOffset(uint32_t block) const {
  uint64_t idx = block, step = 170;
  for (int i = 0; i < 3; i++) {
    idx += ((uint64_t(block) + step) / step) * hashTables_;
    if (block < step) break;
    step *= 170;
  }
  return firstBlock_ + (idx << 12);
}

bool StfsPackage::Find(const std::string& sub, int* index) const {
  int cur = -1;
  size_t i = 0;
  while (i < sub.size()) {
    size_t j = sub.find_first_of("\\/", i);
    if (j == std::string::npos) j = sub.size();
    std::string part = Lower(sub.substr(i, j - i));
    i = j + 1;
    if (part.empty() || part == ".") continue;
    int found = -2;
    for (size_t k = 0; k < entries_.size(); k++)
      if (!entries_[k].name.empty() && entries_[k].parent == cur && Lower(entries_[k].name) == part) {
        found = int(k);
        break;
      }
    if (found == -2) return false;
    if (i < sub.size() && !entries_[found].dir) return false;
    cur = found;
  }
  *index = cur;
  return true;
}

std::vector<int> StfsPackage::List(int dir) const {
  std::vector<int> out;
  for (size_t k = 0; k < entries_.size(); k++)
    if (!entries_[k].name.empty() && entries_[k].parent == dir) out.push_back(int(k));
  return out;
}

size_t StfsPackage::Read(int index, uint64_t off, void* dst, size_t len) {
  if (index < 0 || size_t(index) >= entries_.size()) return 0;
  const Entry& e = entries_[index];
  if (e.dir || off >= e.size) return 0;
  if (!e.consecutive) {  // (marketplace packages never are; follow-the-hash-chain reads aren't supported)
    static bool once = false;
    if (!once) PS_LOG("dlc", "%s: '%s' is fragmented; can't read it", fileName.c_str(), e.name.c_str()), once = true;
    return 0;
  }
  len = size_t(std::min<uint64_t>(len, e.size - off));
  std::lock_guard<std::mutex> l(mu_);
  FILE* f = (FILE*)file_;
  size_t done = 0;
  while (done < len) {
    uint64_t pos = off + done;
    uint32_t block = e.start + uint32_t(pos >> 12);
    uint64_t at = BlockOffset(block) + (pos & 0xFFF);
    // Blocks run on in the file until the next hash table (every 170 blocks).
    uint64_t run = (170 - block % 170) * 0x1000ull - (pos & 0xFFF);
    size_t n = size_t(std::min<uint64_t>(run, len - done));
    if (at + n > fileSize_ || !Seek(f, at)) break;
    size_t got = fread((uint8_t*)dst + done, 1, n, f);
    done += got;
    if (got != n) break;
  }
  return done;
}

std::vector<std::shared_ptr<StfsPackage>> ScanContentPackages(const std::string& dir) {
  std::vector<std::shared_ptr<StfsPackage>> out;
  std::set<std::string> seen;
  std::error_code ec;
  if (!fs::is_directory(fs::u8path(dir), ec)) return out;
  for (auto it = fs::recursive_directory_iterator(fs::u8path(dir), fs::directory_options::skip_permission_denied, ec);
       it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec) || it->file_size(ec) < 0x2000) continue;
    std::string err, path = U8(it->path());
    auto pkg = StfsPackage::Open(path, &err);
    if (!pkg || pkg->titleId != ps::kTitleId || pkg->contentType != 2) continue;  // 2: marketplace content
    if (!seen.insert(Lower(pkg->fileName)).second) {
      PS_LOG("dlc", "skipped a second copy of \"%s\" (%s)", pkg->displayName.c_str(), path.c_str());
      continue;
    }
    out.push_back(pkg);
  }
  std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a->displayName < b->displayName; });
  return out;
}

}  // namespace rt
