// File system imports. Guest paths resolve through drive mounts and symbolic
// links to either the game ISO (read-only) or a host directory.
#include <chrono>
#include "files.h"

#include <atomic>
#include <cstdio>
#include "gpu.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>

#include "../core/iso.h"
#include "objects.h"
#include "packages.h"
#include "rt.h"
#include "watch.h"

namespace fs = std::filesystem;

namespace {
std::string PathString(const fs::path& p) {
  auto u = p.u8string();
  return std::string(u.begin(), u.end());
}
}  // namespace
using namespace rt;

namespace rt {
namespace {
std::atomic<int64_t> g_startScreen{0}, g_openAnchor{0};
std::string g_openAnchorName;  // set before boot
}
int64_t StartScreenTime() { return g_startScreen.load(); }
void SetOpenAnchor(const std::string& lowerSubstring) {
  g_openAnchorName = lowerSubstring;
  g_openAnchor = 0;
}
int64_t OpenAnchorTime() { return g_openAnchor.load(); }

namespace {
std::unique_ptr<ps::XdvdfsImage> g_iso;
std::mutex g_isoMu;
std::string g_root;

struct Mount {
  bool iso = false;
  std::string host;  // host directory for writable mounts
  std::shared_ptr<StfsPackage> pkg;  // a read-only content package (DLC)
};
std::mutex g_mountMu;
std::map<std::string, Mount> g_mounts;          // "game", "d", "cache", "save"...
std::map<std::string, std::string> g_symlinks;  // "\??\x:" style -> target prefix

std::string Lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
  return s;
}

struct Resolved {
  bool ok = false, iso = false;
  std::string sub;   // path inside the ISO or package, or host path
  std::shared_ptr<StfsPackage> pkg;
};

Resolved Resolve(std::string path) {
  std::replace(path.begin(), path.end(), '/', '\\');
  std::string low = Lower(path);
  std::lock_guard<std::mutex> l(g_mountMu);
  for (int guard = 0; guard < 4; guard++) {
    bool changed = false;
    for (auto& [from, to] : g_symlinks) {
      if (low.compare(0, from.size(), from) == 0) {
        path = to + path.substr(from.size());
        low = Lower(path);
        changed = true;
        break;
      }
    }
    if (!changed) break;
  }
  std::string drive, rest;
  if (low.compare(0, 15, "\\device\\cdrom0\\") == 0 || low == "\\device\\cdrom0") {
    drive = "game";
    rest = path.size() > 15 ? path.substr(15) : "";
  } else if (low.compare(0, 24, "\\device\\harddisk0\\cache0") == 0) {
    drive = "cache";
    rest = path.size() > 25 ? path.substr(25) : "";
  } else {
    if (low.compare(0, 4, "\\??\\") == 0) {
      path = path.substr(4);
      low = low.substr(4);
    }
    size_t colon = low.find(':');
    if (colon == std::string::npos) return {};
    drive = low.substr(0, colon);
    rest = path.substr(colon + 1);
  }
  while (!rest.empty() && rest[0] == '\\') rest.erase(0, 1);
  auto it = g_mounts.find(drive);
  if (it == g_mounts.end()) return {};
  Resolved r;
  r.ok = true;
  r.iso = it->second.iso;
  r.pkg = it->second.pkg;
  if (r.iso || r.pkg) {
    r.sub = rest;
  } else {
    std::string p = rest;
    std::replace(p.begin(), p.end(), '\\', '/');
    r.sub = (fs::path(it->second.host) / fs::u8path(p)).string();
  }
  return r;
}

// ---- skipped movies ----
// A skipped movie is reported as not on the disc, and the game moves straight
// on as it does for a missing movie: no frame, no sound. The EA logo only plays
// at boot; Attract only after idling on the Start screen, so it is never skipped.
std::atomic<bool> g_skipStartup{false}, g_skipCareer{false};

bool ShouldSkipMovie(std::string name) {
  for (char& c : name) c = (char)tolower((unsigned char)c);
  if (name.size() < 4 || name.compare(name.size() - 4, 4, ".vp6") != 0) return false;
  auto starts = [&](const char* p) { return name.compare(0, strlen(p), p) == 0; };
  if (starts("ea_bumper")) return g_skipStartup;
  if (starts("storey_") || starts("nissan")) return g_skipCareer;  // the career's cutscenes
  return false;
}

// ---- a mod's own files ----
// The overhauls' cars and sounds (src/modbuild, FilePack): read in place of the disc's, by name.
// Pack: "PSFP", version, count, 0; then for each file its name (48, lower case, backslashes), offset, size.
struct ModFile {
  std::string pack;
  uint64_t at = 0, size = 0;
};
std::map<std::string, ModFile> g_modFiles;  // (filled before the game starts)

const ModFile* FindModFile(const std::string& path) {
  if (g_modFiles.empty()) return nullptr;
  std::string low = Lower(path);
  std::replace(low.begin(), low.end(), '/', '\\');
  size_t at = low.find(':');
  if (at == std::string::npos) return nullptr;
  at++;
  while (at < low.size() && low[at] == '\\') at++;
  if (ShouldSkipMovie(low.substr(low.find_last_of('\\') + 1))) return nullptr;
  auto it = g_modFiles.find(low.substr(at));
  return it == g_modFiles.end() ? nullptr : &it->second;
}

// Undercover Exposed's world and songs are parts of large files the game reads piece by piece from its archives (NFS\\NNxxx.BIN).
// Its pieces lie over an archive's start, or behind its end; the lists that say where a piece is come with them (src/modbuild:
// world.cpp, music.cpp, WithPacks).
struct Over {
  const char* name;     // of the mod's file
  const char* archive;  // lower case
  uint64_t at;
  uint32_t file;  // hash of the game's file it belongs to: that has its end now, 0: none has
  bool moved;     // that file is ours altogether
  const char* instead = nullptr;  // the name's other version
};
constexpr Over kOver[] = {
    {"world\\sections", "02tracks.bin", 0x33100000, 2476993709u, false},  // STREAML8R_MW2.BUN
    {"world\\list", "01tracks.bin", 0, 0, false},                        // L8R_MW2.BUN, first in it
    {"world\\global", "00global.bin", 0x20000000, 1284741942u, true, "world\\global exient"},  // GLOBALB.LZC
    {"sound\\pfdata\\nfs09rc.mpf", "05sound.bin", 0x10000000, 3880099174u, true},
    {"music\\head", "06sound.bin", 0, 0, false},                         // NFS09RC.MUS, all of it
    {"music\\tail", "06sound.bin", 315817984, 3880099352u, false},
};
struct Placed {
  const Over* over;
  const ModFile* file;
};
std::vector<Placed> g_placed;  // (filled with g_modFiles)
struct PackReader {  // the packs those are in, kept open
  std::string path;
  FILE* f;
};
std::vector<PackReader> g_readers;
std::mutex g_readerMu;

size_t ReadPlaced(const ModFile& m, uint64_t off, void* dst, size_t len) {
  if (off >= m.size) return 0;
  len = size_t(std::min<uint64_t>(len, m.size - off));
  std::lock_guard<std::mutex> l(g_readerMu);
  auto r = std::find_if(g_readers.begin(), g_readers.end(), [&](const PackReader& x) { return x.path == m.pack; });
  if (r == g_readers.end()) {
#ifdef _WIN32
    FILE* f = _wfopen(fs::u8path(m.pack).wstring().c_str(), L"rb");
#else
    FILE* f = fopen(m.pack.c_str(), "rb");
#endif
    g_readers.push_back({m.pack, f}), r = g_readers.end() - 1;
  }
  if (!r->f) return 0;
#ifdef _WIN32
  _fseeki64(r->f, int64_t(m.at + off), SEEK_SET);
#else
  fseeko(r->f, off_t(m.at + off), SEEK_SET);
#endif
  return fread(dst, 1, len, r->f);
}
uint64_t PlacedEnd(const std::string& archive, uint64_t size) {
  for (const Placed& p : g_placed)
    if (archive == p.over->archive) size = std::max(size, p.over->at + p.file->size);
  return size;
}

// The game reads a file of its archive with the length in its own list (ZDIR.BIN, or one of a download pack's: name's hash,
// archive, place, ..., length, sum; little-endian): there a mod's file gets the length it has.
void GiveModSizes(uint8_t* list, uint64_t at, size_t n) {
  std::map<uint32_t, uint32_t> sizes;
  for (const auto& [name, m] : g_modFiles) {
    uint32_t h = 0xFFFFFFFF;
    for (char c : name) h = h * 33 + uint8_t(c >= 'a' && c <= 'z' ? c - 32 : c);
    sizes[h] = uint32_t(m.size);
  }
  int done = 0;
  for (size_t o = size_t((24 - at % 24) % 24); o + 24 <= n; o += 24) {
    uint32_t h;
    memcpy(&h, list + o, 4);
    if (auto it = sizes.find(h); it != sizes.end()) memcpy(list + o + 16, &it->second, 4), done++;
    for (const Placed& p : g_placed) {
      if (p.over->file != h) continue;
      const uint32_t sector = uint32_t(p.over->at / 2048), size = uint32_t(p.file->size), end = uint32_t(p.over->at + p.file->size);
      const uint32_t to[4] = {uint32_t(atoi(p.over->archive)), sector, sector, size};
      if (p.over->moved) memcpy(list + o + 4, to, 16);
      else memcpy(list + o + 16, &end, 4);
      done++;
    }
  }
  PS_LOG("file", "mod files: %d are the disc's too", done);
}

std::string BaseName(const std::string& path) { return path.substr(path.find_last_of("\\/") + 1); }

// ---- open files ----
struct OpenFile : HandleData {
  std::string guestPath;
  bool iso = false, dir = false;
  ps::XdvdfsImage::Entry entry;
  std::shared_ptr<StfsPackage> pkg;  // a file in a content package
  int pkgIndex = -1;
  std::string hostPath;
  FILE* f = nullptr;
  const ModFile* mod = nullptr;  // a part of a mod's pack
  uint64_t pos = 0;
  std::mutex mu;
  // directory enumeration
  std::vector<std::pair<std::string, std::pair<uint64_t, bool>>> listing;  // name -> (size, isDir)
  size_t listPos = 0;
  bool listed = false;
  ~OpenFile() override {
    if (f) fclose(f);
  }
  uint64_t Size() {
    if (iso) return g_placed.empty() ? entry.size : PlacedEnd(Lower(BaseName(guestPath)), entry.size);
    if (mod) return mod->size;
    if (dir) return 0;
    if (pkg) return pkg->entry(pkgIndex).size;
    std::error_code ec;
    auto s = fs::file_size(fs::u8path(hostPath), ec);
    return ec ? 0 : s;
  }
};

std::shared_ptr<OpenFile> GetFile(uint32_t handle) {
  std::shared_ptr<HandleData> d;
  uint32_t obj;
  if (!HandleObject(handle, &obj, &d)) return nullptr;
  return std::dynamic_pointer_cast<OpenFile>(d);
}

size_t ReadAt(OpenFile& f, uint64_t off, void* dst, size_t len) {
  if (f.iso) {
    if (!g_placed.empty()) {
      const std::string name = Lower(BaseName(f.guestPath));
      for (const Placed& p : g_placed)
        if (name == p.over->archive && p.over->at && off + len > p.over->at) {
          // (a read never runs from the disc's part into ours: whole sectors lie between)
          return off < p.over->at ? 0 : ReadPlaced(*p.file, off - p.over->at, dst, len);
        }
      size_t n;
      {
        std::lock_guard<std::mutex> l(g_isoMu);
        n = g_iso->Read(f.entry, off, dst, len);
      }
      for (const Placed& p : g_placed)
        if (name == p.over->archive && !p.over->at && off < p.file->size) ReadPlaced(*p.file, off, dst, size_t(std::min<uint64_t>(n, p.file->size - off)));
      return n;
    }
    std::lock_guard<std::mutex> l(g_isoMu);
    return g_iso->Read(f.entry, off, dst, len);
  }
  if (f.pkg) return f.pkg->Read(f.pkgIndex, off, dst, len);
  if (!f.f) return 0;
  if (f.mod) {
    if (off >= f.mod->size) return 0;
    len = size_t(std::min<uint64_t>(len, f.mod->size - off));
    off += f.mod->at;
  }
#ifdef _WIN32
  _fseeki64(f.f, (int64_t)off, SEEK_SET);
#else
  fseeko(f.f, (off_t)off, SEEK_SET);
#endif
  return fread(dst, 1, len, f.f);
}

void SetIoStatus(uint32_t iosb, uint32_t status, uint32_t info) {
  if (!iosb) return;
  St32(iosb, status);
  St32(iosb + 4, info);
}

uint32_t StackArg(PPCContext& ctx, int index) {  // index 8 = 9th argument
  return Ld32(ctx.r1.u32 + 0x54 + (index - 8) * 8);
}

// Writes FILE_NETWORK_OPEN_INFORMATION (0x38 bytes).
void WriteNetworkOpenInfo(uint32_t p, uint64_t size, bool dir) {
  for (int i = 0; i < 4; i++) St64(p + i * 8, 0x01D0000000000000ull);  // a fixed 2015-ish timestamp
  St64(p + 0x20, (size + 0xFFF) & ~0xFFFull);
  St64(p + 0x28, size);
  St32(p + 0x30, dir ? 0x10 : 0x80);
  St32(p + 0x34, 0);
}

uint32_t ObjectPath(uint32_t objAttr, std::string* out) {
  if (!objAttr) return STATUS_INVALID_PARAMETER;
  uint32_t root = Ld32(objAttr);
  *out = ReadAnsiString(Ld32(objAttr + 4));
  if (root && root != 0xFFFFFFFD) {
    if (auto parent = GetFile(root)) *out = parent->guestPath + "\\" + *out;
  }
  return STATUS_SUCCESS;
}

// createDisposition: 0 supersede, 1 open, 2 create, 3 open_if, 4 overwrite, 5 overwrite_if
uint32_t OpenPath(const std::string& path, uint32_t disposition, uint32_t options, bool write, uint32_t* handle,
                  uint32_t* info) {
  Resolved r = Resolve(path);
  if (!r.ok) {
    PS_LOG("file", "open '%s': no such device", path.c_str());
    return STATUS_OBJECT_PATH_NOT_FOUND;
  }
  if (!g_openAnchorName.empty() && !g_openAnchor.load()) {
    std::string lower = path;
    for (char& c : lower) c = (char)tolower((unsigned char)c);
    if (lower.find(g_openAnchorName) != std::string::npos) {
      g_openAnchor = (int64_t)std::chrono::steady_clock::now().time_since_epoch().count();
      PS_LOG("file", "input anchor: '%s' opened", path.c_str());
    }
  }
  auto f = std::make_shared<OpenFile>();
  f->guestPath = path;
  while (!f->guestPath.empty() && f->guestPath.back() == '\\') f->guestPath.pop_back();
  if (const ModFile* m = write || disposition != 1 ? nullptr : FindModFile(path)) {
    f->hostPath = m->pack;
    f->mod = m;
#ifdef _WIN32
    f->f = _wfopen(fs::u8path(m->pack).wstring().c_str(), L"rb");
#else
    f->f = fopen(m->pack.c_str(), "rb");
#endif
    if (!f->f) return STATUS_OBJECT_NAME_NOT_FOUND;
    *info = 1;
  } else if (r.iso) {
    if (disposition == 2) return STATUS_ACCESS_DENIED;
    if (ShouldSkipMovie(BaseName(r.sub))) {
      PS_LOG("file", "open '%s': skipped movie (reported as not found)", path.c_str());
      return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    std::lock_guard<std::mutex> l(g_isoMu);
    if (!g_iso->Find(r.sub, &f->entry)) {
      PS_LOG("file", "open '%s': not found", path.c_str());
      return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    f->iso = true;
    f->dir = r.sub.empty() || f->entry.isDir();
    if (path.size() > 4 && (path.compare(path.size() - 4, 4, ".vp6") == 0 || path.compare(path.size() - 4, 4, ".VP6") == 0)) {
      GpuMovieOpened(BaseName(path));
    }
    *info = 1;  // FILE_OPENED
  } else if (r.pkg) {
    if (disposition == 2) return STATUS_ACCESS_DENIED;
    if (!r.pkg->Find(r.sub, &f->pkgIndex)) {
      PS_LOG("file", "open '%s': not found", path.c_str());
      return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    f->pkg = r.pkg;
    f->dir = f->pkgIndex < 0 || r.pkg->entry(f->pkgIndex).dir;
    *info = 1;
  } else {
    fs::path hp = fs::u8path(r.sub);
    std::error_code ec;
    bool exists = fs::exists(hp, ec);
    bool wantDir = options & 1;  // FILE_DIRECTORY_FILE
    f->hostPath = r.sub;
    if (exists && fs::is_directory(hp, ec)) {
      if (disposition == 2) return STATUS_OBJECT_NAME_COLLISION;
      f->dir = true;
      *info = 1;
    } else if (wantDir) {
      if (!exists && (disposition == 2 || disposition == 3)) {
        fs::create_directories(hp, ec);
        *info = 2;
      } else if (!exists) {
        return STATUS_OBJECT_NAME_NOT_FOUND;
      }
      f->dir = true;
    } else {
      if (!exists && (disposition == 1 || disposition == 4)) {
        PS_LOG("file", "open '%s': not found", path.c_str());
        return STATUS_OBJECT_NAME_NOT_FOUND;
      }
      if (exists && disposition == 2) return STATUS_OBJECT_NAME_COLLISION;
      fs::create_directories(hp.parent_path(), ec);
      bool truncate = !exists || disposition == 0 || disposition == 4 || disposition == 5;
      std::string mode = truncate ? "w+b" : (write ? "r+b" : "rb");
#ifdef _WIN32
      f->f = _wfopen(hp.wstring().c_str(), std::wstring(mode.begin(), mode.end()).c_str());
#else
      f->f = fopen(hp.c_str(), mode.c_str());
#endif
      if (!f->f) return STATUS_ACCESS_DENIED;
      *info = !exists ? 2 : truncate ? 3 : 1;  // CREATED / OVERWRITTEN / OPENED
    }
  }
  *handle = NewHandle(0, f);
  PS_LOG("file", "open '%s' -> %08X%s", path.c_str(), *handle, f->dir ? " (dir)" : "");
  return STATUS_SUCCESS;
}
}  // namespace

bool FilesInit(const std::string& isoPath, const std::string& appRoot, std::string* err) {
  g_iso = ps::XdvdfsImage::Open(isoPath, err);
  if (!g_iso) return false;
  g_root = appRoot;
  std::error_code ec;
  fs::create_directories(fs::u8path(appRoot) / "cache", ec);
  fs::create_directories(fs::u8path(appRoot) / "save", ec);
  MountIsoDrive("game");
  MountIsoDrive("d");
  MountHostDrive("cache", (fs::u8path(appRoot) / "cache").string());
  return true;
}

void SetMovieSkips(bool startup, bool career) {
  g_startScreen = 0;
  g_skipStartup = startup;
  g_skipCareer = career;
  PS_LOG("file", "skip startup videos: %s, skip career videos: %s", startup ? "on" : "off", career ? "on" : "off");
}

void FilesReset() {
  {
    std::lock_guard<std::mutex> l(g_mountMu);
    g_mounts.clear();
    g_symlinks.clear();
  }
  std::lock_guard<std::mutex> l(g_isoMu);
  g_iso.reset();
}

void SetModFiles(const std::vector<std::string>& packs, const std::vector<std::string>& without) {
  g_modFiles.clear(), g_placed.clear();
  {
    std::lock_guard<std::mutex> l(g_readerMu);
    for (PackReader& r : g_readers)
      if (r.f) fclose(r.f);
    g_readers.clear();
  }
  for (const std::string& pack : packs) {
    std::ifstream in(fs::u8path(pack), std::ios::binary);
    uint32_t h[4] = {};
    in.read(reinterpret_cast<char*>(h), sizeof h);
    if (!in || h[0] != 0x50465350 || h[1] != 1 || h[2] > 4096) {
      PS_LOG("file", "mod files: can't read %s", pack.c_str());
      continue;
    }
    struct Entry {
      char name[48];
      uint64_t at, size;
    };
    std::vector<Entry> list(h[2]);
    in.read(reinterpret_cast<char*>(list.data()), std::streamsize(list.size() * sizeof(Entry)));
    if (!in) continue;
    for (Entry& e : list) {
      e.name[47] = 0;
      g_modFiles[e.name] = {pack, e.at, e.size};
    }
    PS_LOG("file", "mod files: %zu from %s", list.size(), pack.c_str());
  }
  for (const std::string& name : without) g_modFiles.erase(name);
  for (const Over& o : kOver) {
    auto it = g_modFiles.find(o.name);
    if (it == g_modFiles.end() && o.instead) it = g_modFiles.find(o.instead);
    if (it != g_modFiles.end()) g_placed.push_back({&o, &it->second});
  }
}
std::vector<uint8_t> ReadModFile(const std::string& name, size_t most, uint64_t* size) {
  const auto it = g_modFiles.find(name);
  if (it == g_modFiles.end()) return {};
  if (size) *size = it->second.size;
  std::vector<uint8_t> data(size_t(std::min<uint64_t>(it->second.size, most)));
  std::ifstream in(fs::u8path(it->second.pack), std::ios::binary);
  in.seekg(std::streamoff(it->second.at));
  in.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size()));
  if (!in) data.clear();
  return data;
}
void MountHostDrive(const std::string& drive, const std::string& dir) {
  std::lock_guard<std::mutex> l(g_mountMu);
  g_mounts[Lower(drive)] = {false, dir, nullptr};
  PS_LOG("file", "mount %s: -> %s", drive.c_str(), dir.c_str());
}
void MountIsoDrive(const std::string& drive) {
  std::lock_guard<std::mutex> l(g_mountMu);
  g_mounts[Lower(drive)] = {true, {}, nullptr};
}
void MountPackage(const std::string& drive, std::shared_ptr<StfsPackage> pkg) {
  std::lock_guard<std::mutex> l(g_mountMu);
  PS_LOG("file", "mount %s: -> package %s", drive.c_str(), pkg->fileName.c_str());
  g_mounts[Lower(drive)] = {false, {}, std::move(pkg)};
}
void Unmount(const std::string& drive) {
  std::lock_guard<std::mutex> l(g_mountMu);
  g_mounts.erase(Lower(drive));
}
std::string AppRoot() { return g_root; }

}  // namespace rt

// ------------------------------------------------------------------ imports

GUEST_IMPORT(NtCreateFile) {
  // (handle*, access, objAttr*, iosb*, allocSize*, fileAttributes, shareAccess, disposition, options)
  std::string path;
  ObjectPath(ARG(5), &path);
  uint32_t access = ARG(4), disposition = ARG(10), options = StackArg(ctx, 8);
  uint32_t h = 0, info = 0;
  bool write = access & (0x40000000 | 0x2 | 0x4 | 0x10000000);
  uint32_t st = OpenPath(path, disposition, options, write, &h, &info);
  static const bool fcacheEnv = getenv("PS_FCACHE_TRACE") != nullptr;
  if ((fcacheEnv || ps::LogTraces()) && path.find("TRACKS") != std::string::npos)
    PS_LOG("file", "  NtCreateFile %s from lr %08llX r1 %08X", path.c_str(), (unsigned long long)ctx.lr, ctx.r1.u32);
  if (st == STATUS_SUCCESS) St32(ARG(3), h);
  SetIoStatus(ARG(6), st, info);
  RT_RETURN(st);
}

GUEST_IMPORT(NtOpenFile) {
  // (handle*, access, objAttr*, iosb*, shareAccess, openOptions)
  std::string path;
  ObjectPath(ARG(5), &path);
  uint32_t h = 0, info = 0;
  uint32_t st = OpenPath(path, 1, ARG(8), false, &h, &info);
  if (st == STATUS_SUCCESS) St32(ARG(3), h);
  SetIoStatus(ARG(6), st, info);
  RT_RETURN(st);
}

namespace {
void CompleteAsync(PPCContext& ctx, uint32_t event, uint32_t iosb, uint32_t status, uint32_t info) {
  SetIoStatus(iosb, status, info);
  if (event) {
    uint32_t obj;
    if (HandleObject(event, &obj)) SetEvent(obj);
  }
  (void)ctx;
}
}  // namespace

namespace {
// Last reads, for crash reports: a bad chunk usually means bad data was read.
struct ReadRecord {
  char name[48];
  uint64_t offset;
  uint32_t length, done, buffer;
};
ReadRecord g_reads[16];
std::atomic<uint32_t> g_readSeq{0};
std::atomic<uint64_t> g_readBytes{0}, g_readCalls{0};
void RecordRead(const OpenFile& f, uint64_t off, uint32_t len, uint32_t done, uint32_t buffer) {
  g_readBytes += done;
  g_readCalls++;
  static const bool readEnv = getenv("PS_READ_TRACE") != nullptr;  // (or Log Level Debug)
  if (readEnv || ps::LogTraces()) {
    size_t p = f.guestPath.find_last_of('\\');
    PS_LOG("file", "read %s @%llX %X", f.guestPath.c_str() + (p == std::string::npos ? 0 : p + 1),
           (unsigned long long)off, done);
  }
  ReadRecord& r = g_reads[g_readSeq++ % 16];
  size_t p = f.guestPath.find_last_of('\\');
  snprintf(r.name, sizeof r.name, "%s", f.guestPath.c_str() + (p == std::string::npos ? 0 : p + 1));
  r.offset = off;
  r.length = len;
  r.done = done;
  r.buffer = buffer;
}
}  // namespace

namespace rt {
void DumpRecentReads() {
  uint32_t n = g_readSeq;
  for (uint32_t i = n > 16 ? n - 16 : 0; i < n; i++) {
    const ReadRecord& r = g_reads[i % 16];
    PS_LOG("crash", "read #%u %s @%llX len %X (%X done) -> %08X", i, r.name, (unsigned long long)r.offset, r.length,
           r.done, r.buffer);
  }
}
}  // namespace rt

GUEST_IMPORT(NtReadFile) {
  // (handle, event, apcRoutine, apcContext, iosb*, buffer, length, byteOffset*)
  auto f = GetFile(ARG(3));
  if (!f) RT_RETURN(STATUS_INVALID_HANDLE);
  std::lock_guard<std::mutex> l(f->mu);
  uint64_t off = ARG(10) ? Ld64(ARG(10)) : f->pos;
  if (ARG(10) && (int64_t)off < 0) off = f->pos;  // FILE_USE_FILE_POINTER_POSITION
  uint64_t size = f->Size();
  if (off >= size && ARG(9)) {
    CompleteAsync(ctx, ARG(4), ARG(7), STATUS_END_OF_FILE, 0);
    RT_RETURN(STATUS_END_OF_FILE);
  }
  WatchHostWrite(ARG(8), ARG(9));  // (a read() into a watched page can't fault: opened first)
  size_t n = ReadAt(*f, off, Host(ARG(8)), ARG(9));
  if (!g_modFiles.empty() && Lower(BaseName(f->guestPath)).compare(0, 4, "zdir") == 0) GiveModSizes(Host(ARG(8)), off, n);
  RecordRead(*f, off, ARG(9), (uint32_t)n, ARG(8));
  f->pos = off + n;
  CompleteAsync(ctx, ARG(4), ARG(7), STATUS_SUCCESS, (uint32_t)n);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtReadFileScatter) {
  // (handle, event, apc, apcContext, iosb*, segmentArray*, length, byteOffset*)
  auto f = GetFile(ARG(3));
  if (!f) RT_RETURN(STATUS_INVALID_HANDLE);
  std::lock_guard<std::mutex> l(f->mu);
  uint64_t off = ARG(10) ? Ld64(ARG(10)) : f->pos;
  uint32_t total = ARG(9), done = 0;
  static int logged = 0;
  if (logged++ < 4)
    PS_LOG("file", "scatter read %s @%llX len %X: segments %08X %08X %08X %08X", f->guestPath.c_str(),
           (unsigned long long)off, total, Ld32(ARG(8)), Ld32(ARG(8) + 4), Ld32(ARG(8) + 8), Ld32(ARG(8) + 12));
  for (uint32_t seg = 0; done < total; seg++) {
    uint32_t page = Ld32(ARG(8) + seg * 8 + 4) ? Ld32(ARG(8) + seg * 8 + 4) : Ld32(ARG(8) + seg * 8);
    uint32_t chunk = std::min<uint32_t>(0x1000, total - done);
    WatchHostWrite(page, chunk);
    size_t n = ReadAt(*f, off + done, Host(page), chunk);
    done += (uint32_t)n;
    if (n < chunk) break;
  }
  RecordRead(*f, off, total, done, Ld32(ARG(8) + 4) ? Ld32(ARG(8) + 4) : Ld32(ARG(8)));
  f->pos = off + done;
  CompleteAsync(ctx, ARG(4), ARG(7), STATUS_SUCCESS, done);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtWriteFile) {
  auto f = GetFile(ARG(3));
  if (!f) RT_RETURN(STATUS_INVALID_HANDLE);
  if (f->iso || f->pkg || !f->f) RT_RETURN(STATUS_ACCESS_DENIED);
  std::lock_guard<std::mutex> l(f->mu);
  uint64_t off = ARG(10) ? Ld64(ARG(10)) : f->pos;
  if (ARG(10) && (int64_t)off < 0) off = f->pos;
#ifdef _WIN32
  _fseeki64(f->f, (int64_t)off, SEEK_SET);
#else
  fseeko(f->f, (off_t)off, SEEK_SET);
#endif
  size_t n = fwrite(Host(ARG(8)), 1, ARG(9), f->f);
  f->pos = off + n;
  CompleteAsync(ctx, ARG(4), ARG(7), STATUS_SUCCESS, (uint32_t)n);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtWriteFileGather) {
  auto f = GetFile(ARG(3));
  if (!f || !f->f) RT_RETURN(STATUS_INVALID_HANDLE);
  std::lock_guard<std::mutex> l(f->mu);
  uint64_t off = ARG(10) ? Ld64(ARG(10)) : f->pos;
  uint32_t total = ARG(9), done = 0;
#ifdef _WIN32
  _fseeki64(f->f, (int64_t)off, SEEK_SET);
#else
  fseeko(f->f, (off_t)off, SEEK_SET);
#endif
  for (uint32_t seg = 0; done < total; seg++) {
    uint32_t page = Ld32(ARG(8) + seg * 8 + 4) ? Ld32(ARG(8) + seg * 8 + 4) : Ld32(ARG(8) + seg * 8);
    uint32_t chunk = std::min<uint32_t>(0x1000, total - done);
    done += (uint32_t)fwrite(Host(page), 1, chunk, f->f);
  }
  f->pos = off + done;
  CompleteAsync(ctx, ARG(4), ARG(7), STATUS_SUCCESS, done);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtFlushBuffersFile) {
  if (auto f = GetFile(ARG(3)))
    if (f->f) fflush(f->f);
  SetIoStatus(ARG(4), 0, 0);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtQueryInformationFile) {
  // (handle, iosb*, info*, length, class)
  auto f = GetFile(ARG(3));
  if (!f) RT_RETURN(STATUS_INVALID_HANDLE);
  uint32_t p = ARG(5), cls = ARG(7);
  uint64_t size = f->Size();
  uint32_t written = 0;
  switch (cls) {
    case 4:  // FileBasicInformation
      for (int i = 0; i < 4; i++) St64(p + i * 8, 0x01D0000000000000ull);
      St32(p + 32, f->dir ? 0x10 : 0x80);
      written = 0x28;
      break;
    case 5:  // FileStandardInformation
      St64(p, (size + 0xFFF) & ~0xFFFull);
      St64(p + 8, size);
      St32(p + 16, 1);
      St8(p + 20, 0);
      St8(p + 21, f->dir);
      written = 0x18;
      break;
    case 14:  // FilePositionInformation
      St64(p, f->pos);
      written = 8;
      break;
    case 34:  // FileNetworkOpenInformation
      WriteNetworkOpenInfo(p, size, f->dir);
      written = 0x38;
      break;
    case 27: {  // FileXctdCompressionInformation: 1 = XCompress'd disc file
      // The XDK file cache decompresses these transparently, but only when
      // the file system reports them (Undercover's TRACKS archives are).
      uint8_t magic[4] = {};
      bool xctd = !f->dir && ReadAt(*f, 0, magic, 4) == 4 && magic[0] == 0x0F && magic[1] == 0xF5 &&
                  magic[2] == 0x12 && magic[3] == 0xED;
      memset(Host(p), 0, std::min<uint32_t>(ARG(6), 8));
      if (ARG(6) >= 4) St32(p, xctd ? 1 : 0);
      written = std::min<uint32_t>(ARG(6), 4);
      if (xctd) PS_LOG("file", "%s is XCTD-compressed", f->guestPath.c_str());
      break;
    }
    default:
      PS_LOG("file", "NtQueryInformationFile class %u unsupported", cls);
      SetIoStatus(ARG(4), STATUS_INVALID_PARAMETER, 0);
      RT_RETURN(STATUS_INVALID_PARAMETER);
  }
  SetIoStatus(ARG(4), STATUS_SUCCESS, written);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtSetInformationFile) {
  // (handle, iosb*, info*, length, class)
  auto f = GetFile(ARG(3));
  if (!f) RT_RETURN(STATUS_INVALID_HANDLE);
  uint32_t p = ARG(5), cls = ARG(7);
  switch (cls) {
    case 14: f->pos = Ld64(p); break;  // position
    case 19:                          // allocation
    case 20:                          // end of file
      if (f->f) {
        fflush(f->f);
        std::error_code ec;
        fs::resize_file(fs::u8path(f->hostPath), Ld64(p), ec);
      }
      break;
    case 13:  // disposition (delete on close)
      if (!f->iso && !f->pkg && Ld8(p)) {
        std::error_code ec;
        if (f->f) {
          fclose(f->f);
          f->f = nullptr;
        }
        fs::remove(fs::u8path(f->hostPath), ec);
      }
      break;
    default: PS_LOG("file", "NtSetInformationFile class %u ignored", cls); break;
  }
  SetIoStatus(ARG(4), STATUS_SUCCESS, 0);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtQueryFullAttributesFile) {
  // (objAttr*, FILE_NETWORK_OPEN_INFORMATION*)
  std::string path;
  ObjectPath(ARG(3), &path);
  Resolved r = Resolve(path);
  if (!r.ok) RT_RETURN(STATUS_OBJECT_PATH_NOT_FOUND);
  if (const ModFile* m = FindModFile(path)) {
    WriteNetworkOpenInfo(ARG(4), m->size, false);
  } else if (r.iso) {
    ps::XdvdfsImage::Entry e;
    std::lock_guard<std::mutex> l(g_isoMu);
    if (!g_iso->Find(r.sub, &e) || (!e.isDir() && ShouldSkipMovie(BaseName(r.sub))))
      RT_RETURN(STATUS_OBJECT_NAME_NOT_FOUND);
    WriteNetworkOpenInfo(ARG(4), e.size, r.sub.empty() || e.isDir());
  } else if (r.pkg) {
    int i;
    if (!r.pkg->Find(r.sub, &i)) RT_RETURN(STATUS_OBJECT_NAME_NOT_FOUND);
    bool dir = i < 0 || r.pkg->entry(i).dir;
    WriteNetworkOpenInfo(ARG(4), dir ? 0 : r.pkg->entry(i).size, dir);
  } else {
    std::error_code ec;
    fs::path hp = fs::u8path(r.sub);
    if (!fs::exists(hp, ec)) RT_RETURN(STATUS_OBJECT_NAME_NOT_FOUND);
    bool dir = fs::is_directory(hp, ec);
    WriteNetworkOpenInfo(ARG(4), dir ? 0 : fs::file_size(hp, ec), dir);
  }
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtQueryVolumeInformationFile) {
  // (handle, iosb*, info*, length, class)
  auto f = GetFile(ARG(3));
  if (!f) RT_RETURN(STATUS_INVALID_HANDLE);
  uint32_t p = ARG(5), cls = ARG(7), written = 0;
  switch (cls) {
    case 1:  // FileFsVolumeInformation
      St64(p, 0);
      St32(p + 8, 0x12345678);
      St32(p + 12, 0);
      St8(p + 16, 0);
      written = 0x12;
      break;
    case 3:  // FileFsSizeInformation
      St64(p, 0x100000);  // total allocation units
      St64(p + 8, 0x80000);
      St32(p + 16, 1);
      St32(p + 20, 0x4000);
      written = 0x18;
      break;
    case 5: {  // FileFsAttributeInformation
      St32(p, 0);
      St32(p + 4, 255);
      const char* name = f->iso ? "GDFX" : "FATX";
      St32(p + 8, 4);
      memcpy(Host(p + 12), name, 4);
      written = 16;
      break;
    }
    default:
      PS_LOG("file", "NtQueryVolumeInformationFile class %u unsupported", cls);
      RT_RETURN(STATUS_INVALID_PARAMETER);
  }
  SetIoStatus(ARG(4), STATUS_SUCCESS, written);
  RT_RETURN(STATUS_SUCCESS);
}

namespace {
bool WildMatch(const char* pat, const char* s) {
  if (!*pat) return !*s;
  if (*pat == '*') return WildMatch(pat + 1, s) || (*s && WildMatch(pat, s + 1));
  if (*s && (*pat == '?' || tolower((unsigned char)*pat) == tolower((unsigned char)*s))) return WildMatch(pat + 1, s + 1);
  return false;
}
}  // namespace

GUEST_IMPORT(NtQueryDirectoryFile) {
  // (handle, event, apc, apcContext, iosb*, info*, length, fileMask*, restartScan)
  auto f = GetFile(ARG(3));
  if (!f || !f->dir) RT_RETURN(STATUS_INVALID_HANDLE);
  std::lock_guard<std::mutex> l(f->mu);
  bool restart = StackArg(ctx, 8) & 0xFF;
  std::string mask = ARG(10) ? ReadAnsiString(ARG(10)) : "*";
  if (mask.empty()) mask = "*";
  if (!f->listed || restart) {
    f->listing.clear();
    if (f->iso) {
      std::lock_guard<std::mutex> il(g_isoMu);
      const ps::XdvdfsImage::Entry& dir = f->entry;
      for (auto& e : g_iso->List(dir)) f->listing.push_back({e.name, {e.size, e.isDir()}});
    } else if (f->pkg) {
      for (int i : f->pkg->List(f->pkgIndex)) {
        const StfsPackage::Entry& e = f->pkg->entry(i);
        f->listing.push_back({e.name, {e.dir ? 0 : e.size, e.dir}});
      }
    } else {
      std::error_code ec;
      for (auto& de : fs::directory_iterator(fs::u8path(f->hostPath), ec))
        f->listing.push_back({PathString(de.path().filename()), {de.is_directory() ? 0 : de.file_size(), de.is_directory()}});
    }
    f->listed = true;
    f->listPos = 0;
  }
  while (f->listPos < f->listing.size() && !WildMatch(mask.c_str(), f->listing[f->listPos].first.c_str())) f->listPos++;
  if (f->listPos >= f->listing.size()) {
    SetIoStatus(ARG(7), STATUS_NO_MORE_FILES, 0);
    RT_RETURN(STATUS_NO_MORE_FILES);
  }
  auto& [name, meta] = f->listing[f->listPos++];
  uint32_t p = ARG(8);
  uint32_t need = 0x40 + (uint32_t)name.size();
  if (ARG(9) < need) RT_RETURN(STATUS_BUFFER_TOO_SMALL);
  St32(p, 0);
  St32(p + 4, 0);
  WriteNetworkOpenInfo(p + 8, meta.first, meta.second);  // times, alloc, eof, attributes share the layout
  St32(p + 0x3C, (uint32_t)name.size());
  memcpy(Host(p + 0x40), name.data(), name.size());
  SetIoStatus(ARG(7), STATUS_SUCCESS, need);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtDeviceIoControlFile) {
  PS_LOG("file", "NtDeviceIoControlFile(%08X, code %08X)", ARG(3), ARG(8));
  RT_RETURN(STATUS_NOT_IMPLEMENTED);
}

GUEST_IMPORT(ObCreateSymbolicLink) {
  // (name ANSI*, target ANSI*)  e.g. "\??\update:" -> "\Device\..."
  std::string name = Lower(ReadAnsiString(ARG(3))), target = ReadAnsiString(ARG(4));
  {
    std::lock_guard<std::mutex> l(g_mountMu);
    g_symlinks[name] = target;
    if (name.compare(0, 4, "\\??\\") == 0) g_symlinks[name.substr(4)] = target;
  }
  PS_LOG("file", "symlink %s -> %s", name.c_str(), target.c_str());
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(ObDeleteSymbolicLink) {
  std::string name = Lower(ReadAnsiString(ARG(3)));
  std::lock_guard<std::mutex> l(g_mountMu);
  g_symlinks.erase(name);
  if (name.compare(0, 4, "\\??\\") == 0) g_symlinks.erase(name.substr(4));
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(ObOpenObjectByName) {
  // (objAttr*, objectType, parseContext, handle*)
  std::string path;
  ObjectPath(ARG(3), &path);
  uint32_t h = 0, info = 0;
  uint32_t st = OpenPath(path, 1, 0, false, &h, &info);
  if (st == STATUS_SUCCESS) St32(ARG(6), h);
  RT_RETURN(st);
}

GUEST_IMPORT(IoDismountVolume) { RT_RETURN(STATUS_SUCCESS); }
GUEST_IMPORT(IoDismountVolumeByFileHandle) { RT_RETURN(STATUS_SUCCESS); }
GUEST_IMPORT(FscGetCacheElementCount) { RT_RETURN(0); }
GUEST_IMPORT(FscSetCacheElementCount) { RT_RETURN(STATUS_SUCCESS); }
GUEST_IMPORT(StfsCreateDevice) { RT_RETURN(STATUS_SUCCESS); }
GUEST_IMPORT(StfsControlDevice) { RT_RETURN(STATUS_SUCCESS); }
