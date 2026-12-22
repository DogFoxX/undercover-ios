#include "title_update.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>

#include <xex_patcher.h>

// (deflated zips: iOS links zlib; the desktop host does not, and its include
// path has an unrelated zlib.h)
#if defined(__APPLE__) && __has_include(<zlib.h>)
#include <zlib.h>
#define PS_HAVE_ZLIB 1
#endif

#include "../core/iso.h"
#include "../core/log.h"

namespace fs = std::filesystem;

namespace rt {
namespace {

// A path as UTF-8 (C++20's u8string is char8_t).
std::string U8(const fs::path& p) {
  auto s = p.u8string();
  return std::string(s.begin(), s.end());
}

uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t Le32(const uint8_t* p) { return uint32_t(p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24); }
uint32_t Be32(const uint8_t* p) { return uint32_t(p[3] | p[2] << 8 | p[1] << 16 | uint32_t(p[0]) << 24); }
uint32_t Le24(const uint8_t* p) { return uint32_t(p[0] | p[1] << 8 | p[2] << 16); }

bool ReadFile(const fs::path& p, std::vector<uint8_t>* out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  f.seekg(0, std::ios::end);
  out->resize(size_t(f.tellg()));
  f.seekg(0);
  return bool(f.read((char*)out->data(), std::streamsize(out->size())));
}

// ---- ZIP (stored entries; deflated ones where zlib is available) ----

struct ZipEntry {
  std::string name;
  uint16_t method;
  uint32_t compSize, size, localOffset;
};

bool ZipEntries(const std::vector<uint8_t>& z, std::vector<ZipEntry>* out, std::string* err) {
  if (z.size() < 22) return (*err = "not a zip file"), false;
  size_t eocd = std::string::npos;
  for (size_t i = z.size() - 22;; i--) {
    if (Le32(&z[i]) == 0x06054B50) {
      eocd = i;
      break;
    }
    if (i == 0 || z.size() - i > 0x10000 + 22) break;
  }
  if (eocd == std::string::npos) return (*err = "not a zip file (no end record)"), false;
  uint32_t count = Le16(&z[eocd + 10]), cd = Le32(&z[eocd + 16]);
  size_t p = cd;
  for (uint32_t i = 0; i < count; i++) {
    if (p + 46 > z.size() || Le32(&z[p]) != 0x02014B50) return (*err = "damaged zip directory"), false;
    ZipEntry e;
    e.method = Le16(&z[p + 10]);
    e.compSize = Le32(&z[p + 20]);
    e.size = Le32(&z[p + 24]);
    uint16_t nl = Le16(&z[p + 28]), xl = Le16(&z[p + 30]), cl = Le16(&z[p + 32]);
    e.localOffset = Le32(&z[p + 42]);
    if (p + 46 + nl > z.size()) return (*err = "damaged zip directory"), false;
    e.name.assign((const char*)&z[p + 46], nl);
    out->push_back(e);
    p += 46 + nl + xl + cl;
  }
  return true;
}

bool ZipRead(const std::vector<uint8_t>& z, const ZipEntry& e, std::vector<uint8_t>* out, std::string* err) {
  size_t lh = e.localOffset;
  if (lh + 30 > z.size() || Le32(&z[lh]) != 0x04034B50) return (*err = "damaged zip entry " + e.name), false;
  size_t data = lh + 30 + Le16(&z[lh + 26]) + Le16(&z[lh + 28]);
  if (data + e.compSize > z.size()) return (*err = "damaged zip entry " + e.name), false;
  if (e.method == 0) {
    out->assign(z.begin() + data, z.begin() + data + e.compSize);
    return true;
  }
#ifdef PS_HAVE_ZLIB
  if (e.method == 8) {
    out->resize(e.size);
    z_stream s{};
    if (inflateInit2(&s, -MAX_WBITS) != Z_OK) return (*err = "zlib init failed"), false;
    s.next_in = (Bytef*)&z[data];
    s.avail_in = e.compSize;
    s.next_out = out->data();
    s.avail_out = e.size;
    int r = inflate(&s, Z_FINISH);
    inflateEnd(&s);
    if (r != Z_STREAM_END || s.total_out != e.size) return (*err = "could not decompress " + e.name), false;
    return true;
  }
#endif
  *err = "zip entry " + e.name + " uses an unsupported compression method (" + std::to_string(e.method) + ")";
  return false;
}

// ---- STFS packages ----

bool IsStfs(const std::vector<uint8_t>& p) {
  return p.size() > 0x1000 && (!memcmp(p.data(), "LIVE", 4) || !memcmp(p.data(), "PIRS", 4) ||
                               !memcmp(p.data(), "CON ", 4));
}
uint32_t StfsMediaId(const std::vector<uint8_t>& p) { return Be32(&p[0x354]); }
std::string StfsName(const std::vector<uint8_t>& p) {
  std::string s;  // UTF-16BE display name; ASCII is enough for the log
  for (size_t i = 0x411; i + 1 < 0x491 && i + 1 < p.size(); i += 2) {
    uint16_t c = uint16_t(p[i] << 8 | p[i + 1]);
    if (!c) break;
    s += c < 0x80 ? char(c) : '?';
  }
  return s;
}

// Files of a read-only STFS package whose files lie in consecutive blocks
// (as title updates are built). Paths use '/'.
bool StfsFiles(const std::vector<uint8_t>& p, std::map<std::string, std::vector<uint8_t>>* out, std::string* err) {
  uint32_t header = Be32(&p[0x340]);
  uint32_t per = (p[0x37B] & 1) ? 1 : 2;  // hash tables per level
  uint32_t tableBlocks = Le16(&p[0x37C]), tableStart = Le24(&p[0x37E]);
  uint64_t base0 = (header + 0xFFF) & ~0xFFFull;
  auto offset = [&](uint32_t block) {
    uint64_t idx = block, step = 170;
    for (int i = 0; i < 3; i++) {
      idx += ((block + step) / step) * per;
      if (block < step) break;
      step *= 170;
    }
    return base0 + (idx << 12);
  };
  struct Entry {
    std::string name;
    bool dir, consecutive;
    uint32_t blocks, start, size;
    int16_t parent;
  };
  std::vector<Entry> entries;
  for (uint32_t b = 0; b < tableBlocks; b++) {
    uint64_t o = offset(tableStart + b);
    for (uint32_t j = 0; j < 64; j++) {
      if (o + j * 64 + 64 > p.size()) return (*err = "damaged update package"), false;
      const uint8_t* e = &p[o + j * 64];
      uint32_t nl = e[0x28] & 0x3F;
      if (!nl) continue;
      entries.push_back({std::string((const char*)e, nl), bool(e[0x28] & 0x80), bool(e[0x28] & 0x40), Le24(e + 0x29),
                         Le24(e + 0x2F), Be32(e + 0x34), int16_t(e[0x32] << 8 | e[0x33])});
    }
  }
  for (const Entry& e : entries) {
    if (e.dir) continue;
    if (!e.consecutive) return (*err = "update package file " + e.name + " is fragmented (not supported)"), false;
    std::string path = e.name;
    for (int16_t par = e.parent, guard = 0; par >= 0 && size_t(par) < entries.size() && guard < 16; guard++) {
      path = entries[par].name + "/" + path;
      par = entries[par].parent;
    }
    std::vector<uint8_t> data;
    data.reserve(size_t(e.blocks) * 0x1000);
    for (uint32_t k = 0; k < e.blocks; k++) {
      uint64_t o = offset(e.start + k);
      if (o + 0x1000 > p.size()) return (*err = "damaged update package"), false;
      data.insert(data.end(), p.begin() + o, p.begin() + o + 0x1000);
    }
    data.resize(e.size);
    (*out)[path] = std::move(data);
  }
  return true;
}

bool StartsWithLive(const fs::path& p) {
  char m[4] = {};
  std::ifstream f(p, std::ios::binary);
  return f.read(m, 4) && !memcmp(m, "LIVE", 4);
}

// The package for `mediaId` in a title update file (TU3.zip or a bare package).
bool LoadPackage(const fs::path& path, uint32_t mediaId, std::vector<uint8_t>* pkg, std::string* err) {
  std::vector<uint8_t> file, data;
  std::string e, label = U8(path.filename());
  if (!ReadFile(path, &file)) return (*err = "could not read " + label), false;
  int packages = 0;
  auto consider = [&](std::vector<uint8_t>& d, const std::string& where) {
    if (!IsStfs(d)) return;
    packages++;
    uint32_t media = StfsMediaId(d);
    PS_LOG("tu", "  %s: media ID %08X, \"%s\"", where.c_str(), media, StfsName(d).c_str());
    if (media == mediaId && pkg->empty()) *pkg = std::move(d);
  };
  if (IsStfs(file)) {
    consider(file, label);
  } else {
    std::vector<ZipEntry> entries;
    if (!ZipEntries(file, &entries, &e)) return (*err = label + ": " + e), false;
    for (const ZipEntry& ze : entries) {
      if (ze.size < 0x1000 || ze.name.empty() || ze.name.back() == '/') continue;
      if (!ZipRead(file, ze, &data, &e)) return (*err = label + ": " + e), false;
      consider(data, ze.name);
    }
  }
  if (pkg->empty()) {
    char m[96];
    snprintf(m, sizeof m, "no update for this disc (media ID %08X; %d package%s checked)", mediaId, packages,
             packages == 1 ? "" : "s");
    *err = label + " has " + m;
    return false;
  }
  return true;
}

std::string g_appliedDir;

std::string Trim(std::string s) {
  while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
  return s;
}
}  // namespace

void SetAppliedTitleUpdateDir(const std::string& dir) { g_appliedDir = dir; }

AppliedTitleUpdate ReadAppliedTitleUpdate(const std::string& dir) {
  AppliedTitleUpdate a;
  if (dir.empty()) return a;
  std::ifstream f(fs::u8path(dir) / "applied.txt");
  std::string line;
  while (std::getline(f, line)) {
    line = Trim(line);
    const size_t eq = line.find('=');
    if (eq == line.npos) continue;
    const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
    if (k == "file") a.file = v;
    else if (k == "name") a.name = v;
    else if (k == "media") a.mediaId = uint32_t(strtoul(v.c_str(), nullptr, 16));
  }
  std::error_code ec;
  a.found = a.mediaId && fs::is_regular_file(fs::u8path(dir) / "default.xexp", ec);
  return a;
}

TitleUpdateCheck ApplyTitleUpdate(const std::string& path, uint32_t discMediaId, const std::string& dir) {
  TitleUpdateCheck c;
  std::vector<uint8_t> pkg;
  if (!LoadPackage(fs::u8path(path), discMediaId, &pkg, &c.error)) return c;
  std::map<std::string, std::vector<uint8_t>> files;
  std::string e;
  if (!StfsFiles(pkg, &files, &e)) return (c.error = "title update: " + e), c;
  if (!files.count("default.xexp")) return (c.error = "title update: the package has no default.xexp"), c;
  c.name = StfsName(pkg);
  // Written beside it first, so a failure leaves the one there as it was.
  const fs::path target = fs::u8path(dir), fresh = fs::u8path(dir + ".new");
  std::error_code ec;
  fs::remove_all(fresh, ec);
  fs::create_directories(fresh / "update", ec);
  auto write = [&](const fs::path& p, const void* d, size_t n) {
    fs::create_directories(p.parent_path(), ec);
    std::ofstream o(p, std::ios::binary);
    return bool(o.write((const char*)d, std::streamsize(n)));
  };
  for (auto& [name, d] : files) {
    const fs::path p = name == "default.xexp" ? fresh / "default.xexp" : fresh / "update" / fs::u8path(name);
    if (!write(p, d.data(), d.size())) return (c.error = "could not write " + U8(p)), fs::remove_all(fresh, ec), c;
  }
  char media[16];
  snprintf(media, sizeof media, "%08X", discMediaId);
  const std::string info = "file=" + U8(fs::u8path(path).filename()) + "\nname=" + c.name + "\nmedia=" + media + "\n";
  if (!write(fresh / "applied.txt", info.data(), info.size()))
    return (c.error = "could not write the update"), fs::remove_all(fresh, ec), c;
  fs::remove_all(target, ec);
  fs::rename(fresh, target, ec);
  if (ec) return (c.error = "could not keep the update: " + ec.message()), c;
  PS_LOG("tu", "applied %s: \"%s\" for media ID %08X, %zu files in %s", path.c_str(), c.name.c_str(), discMediaId,
         files.size(), dir.c_str());
  c.ok = true;
  return c;
}

std::string FindTitleUpdateFile(const std::string& dir) {
  std::error_code ec;
  fs::path zip, package;
  for (auto& f : fs::directory_iterator(fs::u8path(dir), ec)) {
    if (!f.is_regular_file(ec)) continue;
    std::string n = U8(f.path().filename());
    for (char& c : n) c = (char)tolower((unsigned char)c);
    if (n == "tu3.zip") zip = f.path();
    else if (n.compare(0, 3, "tu_") == 0 && package.empty() && StartsWithLive(f.path())) package = f.path();
  }
  return U8(zip.empty() ? package : zip);
}

TitleUpdateCheck CheckTitleUpdate(const std::string& path, uint32_t discMediaId) {
  TitleUpdateCheck c;
  std::vector<uint8_t> pkg;
  if (!LoadPackage(fs::u8path(path), discMediaId, &pkg, &c.error)) return c;
  c.ok = true;
  c.name = StfsName(pkg);
  return c;
}

bool PrepareTitleUpdate(const std::string& isoPath, const std::string& appRoot, TitleUpdate* tu, std::string* err) {
  *tu = {};
  auto t0 = std::chrono::steady_clock::now();

  // The disc's executable and its media ID.
  std::string e;
  auto iso = ps::XdvdfsImage::Open(isoPath, &e);
  ps::XdvdfsImage::Entry xe;
  if (!iso || !iso->Find("default.xex", &xe)) return (*err = iso ? "default.xex not found" : e), false;
  std::vector<uint8_t> xex(xe.size);
  if (iso->Read(xe, 0, xex.data(), xex.size()) != xex.size()) return (*err = "could not read default.xex"), false;
  uint32_t title = 0, region = 0, ep = 0, base = 0;
  if (!ps::ParseXexIds(xex.data(), xex.size(), &title, &tu->mediaId, &region, &ep, &base))
    return (*err = "could not read the disc executable's media ID"), false;

  // The one applied in the launcher, as it is: nothing to unpack.
  if (const AppliedTitleUpdate a = ReadAppliedTitleUpdate(g_appliedDir); a.found && a.mediaId == tu->mediaId) {
    std::vector<uint8_t> xexp;
    if (ReadFile(fs::u8path(g_appliedDir) / "default.xexp", &xexp)) {
      auto r = XexPatcher::apply(xex.data(), xex.size(), xexp.data(), xexp.size(), tu->xex, false);
      if (r == XexPatcher::Result::Success) {
        tu->found = true;
        tu->zipPath = a.file;
        tu->name = a.name;
        tu->dataDir = U8(fs::u8path(g_appliedDir) / "update");
        PS_LOG("tu", "applied %s: \"%s\" for media ID %08X: executable patched (%zu bytes), update: %s; %.0f ms",
               a.file.c_str(), a.name.c_str(), tu->mediaId, tu->xex.size(), tu->dataDir.c_str(),
               std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        return true;
      }
      PS_LOG("tu", "the applied update's patch could not be applied (%d); looking for a file", int(r));
    }
  } else if (a.found) {
    PS_LOG("tu", "the applied update is for media ID %08X, the disc is %08X; looking for a file", a.mediaId, tu->mediaId);
  }

  std::string found = FindTitleUpdateFile(U8(fs::u8path(isoPath).parent_path()));
  if (found.empty()) found = FindTitleUpdateFile(appRoot);
  if (found.empty()) {
    PS_LOG("tu", "no TU3.zip next to the ISO or in %s", appRoot.c_str());
    *err = "Title Update 3 is required: choose it in Settings, under System";
    return false;
  }
  tu->found = true;
  tu->zipPath = found;

  // The package with that media ID.
  std::vector<uint8_t> pkg;
  PS_LOG("tu", "%s:", tu->zipPath.c_str());
  if (!LoadPackage(fs::u8path(tu->zipPath), tu->mediaId, &pkg, err)) return false;
  tu->name = StfsName(pkg);

  std::map<std::string, std::vector<uint8_t>> files;
  if (!StfsFiles(pkg, &files, &e)) return (*err = "title update: " + e), false;
  auto xexp = files.find("default.xexp");
  if (xexp == files.end()) return (*err = "title update: the package has no default.xexp"), false;
  auto r = XexPatcher::apply(xex.data(), xex.size(), xexp->second.data(), xexp->second.size(), tu->xex, false);
  if (r != XexPatcher::Result::Success)
    return (*err = "title update: the executable patch could not be applied (" + std::to_string(int(r)) + ")"), false;

  // The update: drive: the package's other files, rewritten each launch.
  fs::path dir = fs::u8path(appRoot) / "update";
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  size_t bytes = 0;
  for (auto& [name, d] : files) {
    if (name == "default.xexp") continue;
    fs::path p = dir / fs::u8path(name);
    fs::create_directories(p.parent_path(), ec);
    std::ofstream o(p, std::ios::binary);
    if (!o.write((const char*)d.data(), std::streamsize(d.size())))
      return (*err = "could not write " + U8(p)), false;
    bytes += d.size();
  }
  tu->dataDir = U8(dir);
  double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  PS_LOG("tu", "%s: \"%s\" for media ID %08X: executable patched (%zu bytes), %zu data files (%zu bytes) in %s; %.0f ms",
         tu->zipPath.c_str(), tu->name.c_str(), tu->mediaId, tu->xex.size(), files.size() - 1, bytes,
         tu->dataDir.c_str(), ms);
  return true;
}

}  // namespace rt
