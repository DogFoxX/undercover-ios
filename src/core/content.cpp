#include "posix_compat.h"
#include "content.h"
#include "career.h"
#include "known_dlc.h"


#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>

#include "iso.h"
#include "log.h"
#include "profiles.h"
#include "zip.h"

namespace fs = std::filesystem;

namespace ps {
namespace {
constexpr size_t kStfsHeaderBytes = 0x1800;

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

std::string Utf16BeToUtf8(const uint8_t* p, size_t bytes) {
  std::string out;
  for (size_t i = 0; i + 1 < bytes; i += 2) {
    uint32_t c = (uint32_t)p[i] << 8 | p[i + 1];
    if (c == 0) break;
    if (c >= 0xD800 && c < 0xDC00 && i + 3 < bytes) {
      uint32_t lo = (uint32_t)p[i + 2] << 8 | p[i + 3];
      if (lo >= 0xDC00 && lo < 0xE000) {
        c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
        i += 2;
      }
    }
    if (c < 0x80) out += (char)c;
    else if (c < 0x800) { out += (char)(0xC0 | c >> 6); out += (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { out += (char)(0xE0 | c >> 12); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    else { out += (char)(0xF0 | c >> 18); out += (char)(0x80 | ((c >> 12) & 0x3F)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
  }
  return out;
}

std::string Trim(std::string s) {
  while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
  size_t i = 0;
  while (i < s.size() && s[i] == ' ') i++;
  return s.substr(i);
}

bool IsGameDlc(const StfsHeader& h) { return h.titleId == kTitleId && h.contentType == 0x2; }
}  // namespace

bool ParseStfsHeader(const uint8_t* d, size_t n, StfsHeader* out) {
  if (n < 0x491) return false;
  if (memcmp(d, "LIVE", 4) && memcmp(d, "PIRS", 4) && memcmp(d, "CON ", 4)) return false;
  out->magic.assign(reinterpret_cast<const char*>(d), 4);
  out->contentType = be32(d + 0x344);
  out->titleId = be32(d + 0x360);
  out->displayName = Trim(Utf16BeToUtf8(d + 0x411, 0x80));
  return true;
}

bool ReadStfsHeader(const std::string& path, StfsHeader* out) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  uint8_t buf[kStfsHeaderBytes];
  size_t n = fread(buf, 1, sizeof buf, f);
  fclose(f);
  return ParseStfsHeader(buf, n, out);
}

std::string SafeFolderName(const std::string& name) {
  std::string s;
  for (char c : name) s += (strchr("/\\:*?\"<>|", c) || (unsigned char)c < 0x20) ? '_' : c;
  s = Trim(s);
  while (!s.empty() && s.front() == '.') s.erase(s.begin());
  return s.empty() ? "DLC" : s;
}

std::vector<DlcPackage> ScanDlc(const std::string& dir) {
  std::vector<DlcPackage> out;
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return out;
  for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
       it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec) || it->file_size(ec) < kStfsHeaderBytes) continue;
    StfsHeader h;
    std::string p = it->path().string();
    if (!ReadStfsHeader(p, &h) || !IsGameDlc(h) || !FindSupportedDlc(p, h.displayName)) continue;
    out.push_back({h.displayName.empty() ? it->path().filename().string() : h.displayName, p, it->file_size(ec)});
  }
  std::sort(out.begin(), out.end(), [](const DlcPackage& a, const DlcPackage& b) { return a.name < b.name; });
  return out;
}

std::vector<std::string> ImportDlcZip(const std::string& zipPath, const std::string& dlcDir, std::string* err,
                                      const std::function<void(double)>& progress) {
  std::vector<std::string> names;
  auto z = ZipReader::Open(zipPath, err);
  if (!z) return names;
  struct Pick { const ZipReader::Entry* e; std::string name; };
  std::vector<Pick> picks;
  uint64_t total = 0;
  for (const auto& e : z->entries()) {
    if (e.isDir() || e.size < kStfsHeaderBytes) continue;
    auto head = z->ReadPrefix(e, kStfsHeaderBytes);
    StfsHeader h;
    if (!ParseStfsHeader(head.data(), head.size(), &h) || !IsGameDlc(h)) continue;
    if (!FindSupportedDlc(e.name, h.displayName)) {
      PS_LOG("dlc", "import: '%s' skipped, not supported", h.displayName.c_str());
      continue;
    }
    picks.push_back({&e, h.displayName.empty() ? "DLC" : h.displayName});
    total += e.size;
  }
  if (picks.empty()) return names;  // (the caller says none was found)
  uint64_t base = 0;
  for (const Pick& p : picks) {
    std::string leaf = p.e->name.substr(p.e->name.find_last_of('/') + 1);
    fs::path folder = fs::path(dlcDir) / SafeFolderName(p.name);
    std::error_code ec;
    fs::create_directories(folder, ec);
    std::string dst = (folder / leaf).string();
    std::string tmp = dst + ".part";
    std::string e2;
    bool ok = z->ExtractTo(*p.e, tmp, &e2, [&](uint64_t done) {
      if (progress && total) progress(double(base + done) / double(total));
    });
    if (!ok) {
      if (err) *err = p.name + ": " + e2;
      PS_LOG("dlc", "import of '%s' failed: %s", p.name.c_str(), e2.c_str());
      continue;
    }
    fs::rename(tmp, dst, ec);
    base += p.e->size;
    names.push_back(p.name);
    PS_LOG("dlc", "imported '%s' -> %s", p.name.c_str(), dst.c_str());
  }
  return names;
}

// ---------------------------------------------------------------- saves

// The game keeps one save, save/NFS_UNDERCOVER/NFS_UNDERCOVER ("MC02" header,
// 501816 bytes), with the career in it (career.h).
SaveSummary ReadSaveSummary(const std::string& dir) {
  SaveSummary s;
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return s;
  for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (!it->is_regular_file(ec)) continue;
    const std::string name = it->path().filename().string();
    if (IsProfileInfo(name) || name == kProfileSettings) continue;  // (not saves)
    s.fileCount++;
    struct stat st {};
    if (stat(it->path().string().c_str(), &st) == 0) s.lastModified = std::max<int64_t>(s.lastModified, st.st_mtime);
    if (it->path().filename() != "NFS_UNDERCOVER" || st.st_size > (8 << 20)) continue;
    std::ifstream in(it->path(), std::ios::binary);
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Career career;
    if (!ReadCareer(file, &career)) continue;
    s.cash = career.cash;
    if (career.reputation >= 0) s.level = WheelmanLevel(career.reputation);
  }
  s.exists = s.fileCount > 0;
  return s;
}

}  // namespace ps
