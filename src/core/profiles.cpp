#include "posix_compat.h"
#ifdef _WIN32
#include <sys/utime.h>
#else
#include <utime.h>
#endif
#include "profiles.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

#include "content.h"
#include "log.h"
#include "zip.h"

namespace fs = std::filesystem;

namespace ps {
namespace {

const char kInfo[] = "profile", kOldInfo[] = "profile.txt", kActive[] = "active.txt";
const char kPlayed[] = "played=";  // <start unix seconds> <duration seconds>
const char kManifest[] = "undercover-profiles.txt", kOldManifest[] = "undercover-save.txt";  // (in a zip)

// Beside the save folder, so that what is in it is always whole.
fs::path Side(const std::string& saveDir, const char* name) { return fs::path(saveDir).parent_path() / name; }
fs::path Migrating(const std::string& s) { return Side(s, ".profile-migrate"); }
fs::path Staging(const std::string& s) { return Side(s, ".profile-import"); }
fs::path Replaced(const std::string& s) { return Side(s, ".profile-replaced"); }  // /<folder>, put back if its place is empty
fs::path Trash(const std::string& s) { return Side(s, ".profile-trash"); }

std::string Lower(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = char(c + 32);
  return s;
}

bool IsSaveName(const std::string& n) { return n.rfind("NFS_UNDERCOVER", 0) == 0; }

// What is left of any text as a profile's name; "Player" if nothing is.
std::string CleanName(const std::string& text) {
  std::string s;
  for (char c : text) {
    const bool letter = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    if (letter) s += c;
    else if (!s.empty() && s.back() != ' ') s += ' ';
    if (s.size() == kProfileNameMax) break;
  }
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s.empty() ? "Player" : s;
}

uint64_t NewXuid() {
  std::random_device r;
  return 0xE000000000000000ull | (uint64_t(r() & 0xFFFF) << 32) | r();  // 0xE...: an offline player's
}

// A profile's own file: "name=", "xuid=", and a "played=" line for each session.
struct Info {
  std::string name;
  uint64_t xuid = 0;
  std::vector<std::string> rest;  // the lines after those two, as they are
};

std::vector<std::string> Lines(std::istream& in) {
  std::vector<std::string> all;
  for (std::string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty()) all.push_back(line);
  }
  return all;
}

bool ReadInfo(const fs::path& dir, Info* info) {
  std::ifstream in(dir / kInfo, std::ios::binary);
  if (!in) in = std::ifstream(dir / kOldInfo, std::ios::binary);
  if (!in) return false;
  for (const std::string& line : Lines(in)) {
    if (line.rfind("name=", 0) == 0) info->name = line.substr(5);
    else if (line.rfind("xuid=", 0) == 0) info->xuid = strtoull(line.c_str() + 5, nullptr, 16);
    else info->rest.push_back(line);
  }
  return true;
}

std::string InfoText(const Info& info) {
  char x[20];
  snprintf(x, sizeof x, "%016llX", (unsigned long long)info.xuid);
  std::string s = "name=" + info.name + "\nxuid=" + x + "\n";
  for (const std::string& line : info.rest) s += line + "\n";
  return s;
}

// Beside the folder first, then in place whole: a crash leaves the old one.
bool WriteInfo(const fs::path& dir, const Info& info) {
  const fs::path fresh = dir.parent_path() / ".profile-new";
  std::error_code ec, ignored;
  std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
  out << InfoText(info);
  out.close();
  if (out) fs::rename(fresh, dir / kInfo, ec);
  if (!out || ec) {
    fs::remove(fresh, ignored);
    return false;
  }
  fs::remove(dir / kOldInfo, ignored);
  return true;
}

// A new name and xuid; its sessions stay.
bool WriteInfo(const fs::path& dir, const std::string& name, uint64_t xuid) {
  Info info;
  ReadInfo(dir, &info);
  info.name = name, info.xuid = xuid;
  return WriteInfo(dir, info);
}

bool Played(const Info& info) {
  for (const std::string& line : info.rest)
    if (line.rfind(kPlayed, 0) == 0) return true;
  return false;
}

// What is in a profile's file; for a folder without one, what the launcher goes by.
bool ProfileInfo(const Profile& p, Info* info) {
  std::error_code ec;
  if (p.dir.empty() || !fs::is_directory(p.dir, ec)) return false;
  if (ReadInfo(p.dir, info)) return true;
  if (fs::exists(fs::path(p.dir) / kInfo, ec)) return false;  // (there, but it can't be read: leave it)
  info->name = p.name, info->xuid = p.xuid;
  return true;
}

// A folder with a profile's file, or with the game's saves in it, is a profile.
bool ReadProfile(const fs::path& dir, Profile* p) {
  std::error_code ec;
  p->folder = dir.filename().string();
  p->dir = dir.string();
  Info info;
  const bool there = ReadInfo(dir, &info);
  if (info.xuid) p->xuid = info.xuid;
  p->name = ValidProfileName(info.name) ? info.name : CleanName(info.name.empty() ? p->folder : info.name);
  if (there) return true;
  for (auto& e : fs::directory_iterator(dir, ec))
    if (e.is_directory(ec) && IsSaveName(e.path().filename().string())) return true;
  return false;
}

std::vector<Profile> ListIn(const fs::path& dir) {
  std::vector<Profile> all;
  std::error_code ec;
  for (auto& e : fs::directory_iterator(dir, ec)) {
    const std::string n = e.path().filename().string();
    if (!e.is_directory(ec) || n.empty() || n[0] == '.' || IsSaveName(n)) continue;
    Profile p;
    if (ReadProfile(e.path(), &p)) all.push_back(p);
  }
  std::sort(all.begin(), all.end(), [](const Profile& a, const Profile& b) {
    const std::string x = Lower(a.name), y = Lower(b.name);
    return x != y ? x < y : a.folder < b.folder;
  });
  return all;
}

// A name no profile and no folder has: the name itself, "NAME 2", "NAME 3"...
std::string FreeName(const std::string& saveDir, const std::string& name) {
  const std::vector<Profile> all = ListProfiles(saveDir);
  std::vector<std::string> folders;
  std::error_code ec;
  for (auto& e : fs::directory_iterator(saveDir, ec)) folders.push_back(Lower(e.path().filename().string()));
  for (int i = 1;; i++) {
    const std::string tail = i == 1 ? "" : " " + std::to_string(i);
    std::string n = name.substr(0, kProfileNameMax - tail.size());
    while (!n.empty() && n.back() == ' ') n.pop_back();
    n += tail;
    if (!FindProfile(all, n) && std::find(folders.begin(), folders.end(), Lower(n)) == folders.end()) return n;
  }
}

bool Fail(std::string* err, const char* why) {
  if (err) *err = why;
  return false;
}

// A save from before there were profiles: what is right in `from` goes into `to`,
// one thing after the other; run again, it carries on.
void MoveLooseSaves(const fs::path& from, const fs::path& to) {
  std::error_code ec;
  std::vector<fs::path> loose;
  for (auto& e : fs::directory_iterator(from, ec)) {
    const std::string n = e.path().filename().string();
    if ((e.is_directory(ec) && IsSaveName(n)) || e.path().extension() == ".xcontent") loose.push_back(e.path());
  }
  for (const fs::path& p : loose) {
    fs::rename(p, to / p.filename(), ec);
    if (ec) PS_LOG("profile", "could not move %s: %s", p.string().c_str(), ec.message().c_str());
  }
}

bool HasLooseSaves(const fs::path& dir) {
  std::error_code ec;
  for (auto& e : fs::directory_iterator(dir, ec))
    if (e.is_directory(ec) && IsSaveName(e.path().filename().string())) return true;
  return false;
}

// `profile.txt` gets its name of now.
void RenameOldInfo(const std::string& saveDir) {
  std::error_code ec;
  for (const Profile& p : ListProfiles(saveDir)) {
    const fs::path dir = p.dir;
    if (!fs::exists(dir / kInfo, ec) && fs::exists(dir / kOldInfo, ec)) fs::rename(dir / kOldInfo, dir / kInfo, ec);
  }
}

// The one history there was before (<root>/play-history) doesn't say who played: the active
// profile gets it, each session once, so that it can be done again.
void MoveOldHistory(const std::string& saveDir) {
  const fs::path old = Side(saveDir, "play-history");
  std::error_code ec;
  if (!fs::is_regular_file(old, ec)) return;
  const Profile p = ActiveProfile(saveDir);
  Info info;
  if (p.folder.empty() || !ProfileInfo(p, &info)) return;  // (once there is one)
  std::ifstream in(old, std::ios::binary);
  if (!in) return;
  for (const std::string& line : Lines(in))
    if (std::find(info.rest.begin(), info.rest.end(), kPlayed + line) == info.rest.end()) info.rest.push_back(kPlayed + line);
  in.close();
  const bool ok = WriteInfo(p.dir, info);
  if (ok) fs::remove(old, ec);
  PS_LOG("profile", "the play history is now '%s's%s", p.name.c_str(), ok ? "" : ": failed");
}

void SetFileTime(const std::string& path, int64_t t) {
#ifdef _WIN32
  struct __utimbuf64 u {t, t};
  _utime64(path.c_str(), &u);
#else
  struct utimbuf u {(time_t)t, (time_t)t};
  utime(path.c_str(), &u);
#endif
}

}  // namespace

bool IsProfileInfo(const std::string& fileName) { return fileName == kInfo || fileName == kOldInfo; }

PlayHistory ReadPlayHistory(const Profile& p) {
  PlayHistory h;
  Info info;
  if (p.dir.empty() || !ReadInfo(p.dir, &info)) return h;
  for (const std::string& line : info.rest) {
    if (line.rfind(kPlayed, 0) != 0) continue;
    std::istringstream ss(line.substr(sizeof kPlayed - 1));
    long long start = 0, dur = 0;
    if (!(ss >> start >> dur)) continue;
    h.lastPlayed = std::max<int64_t>(h.lastPlayed, start);
    if (dur > 0) h.totalSeconds += dur;
  }
  return h;
}

void AppendPlaySession(const Profile& p, int64_t startUnix, int64_t seconds) {
  Info info;
  if (!ProfileInfo(p, &info)) return;
  info.rest.push_back(kPlayed + std::to_string(startUnix) + " " + std::to_string(std::max<int64_t>(0, seconds)));
  if (!WriteInfo(p.dir, info)) PS_LOG("profile", "the session of '%s' couldn't be written", p.name.c_str());
}

bool ValidProfileName(const std::string& name) { return !name.empty() && CleanName(name) == name; }

std::vector<Profile> ListProfiles(const std::string& saveDir) { return ListIn(saveDir); }

const Profile* FindProfile(const std::vector<Profile>& all, const std::string& name) {
  for (const Profile& p : all)
    if (Lower(p.name) == Lower(name)) return &p;
  return nullptr;
}

Profile ActiveProfile(const std::string& saveDir) {
  const std::vector<Profile> all = ListProfiles(saveDir);
  std::ifstream in(fs::path(saveDir) / kActive, std::ios::binary);
  std::string folder;
  std::getline(in, folder);
  for (const Profile& p : all)
    if (p.folder == folder) return p;
  return all.empty() ? Profile{} : all.front();
}

bool SetActiveProfile(const std::string& saveDir, const std::string& folder) {
  std::ofstream out(fs::path(saveDir) / kActive, std::ios::binary | std::ios::trunc);
  out << folder << "\n";
  out.close();
  PS_LOG("profile", "active: %s%s", folder.c_str(), out ? "" : " (not saved)");
  return bool(out);
}

static void PrepareSaves(const std::string& saveDir) {
  std::error_code ec;
  fs::create_directories(saveDir, ec);
  fs::remove_all(Trash(saveDir), ec);
  // A replacement that was interrupted: the old one goes back if the new one isn't there.
  if (fs::is_directory(Replaced(saveDir), ec)) {
    std::vector<fs::path> old;
    for (auto& e : fs::directory_iterator(Replaced(saveDir), ec)) old.push_back(e.path());
    bool kept = true;
    for (const fs::path& p : old) {
      const fs::path place = fs::path(saveDir) / p.filename();
      if (fs::exists(place, ec)) continue;
      fs::rename(p, place, ec);
      if (ec) kept = false;
      PS_LOG("profile", "put back %s%s", place.string().c_str(), ec ? " failed" : "");
    }
    if (kept) fs::remove_all(Replaced(saveDir), ec);
  }
  const fs::path moving = Migrating(saveDir);
  if (!HasLooseSaves(saveDir) && !fs::is_directory(moving, ec)) return;
  fs::create_directories(moving, ec);
  MoveLooseSaves(saveDir, moving);
  if (HasLooseSaves(saveDir)) return;  // (next time)
  if (!HasLooseSaves(moving)) {
    fs::remove_all(moving, ec);
    return;
  }
  const bool first = ListProfiles(saveDir).empty();
  const std::string name = FreeName(saveDir, CleanName(""));
  if (!WriteInfo(moving, name, kFirstXuid)) return;
  fs::rename(moving, fs::path(saveDir) / name, ec);
  PS_LOG("profile", "the save is now the profile '%s'%s", name.c_str(), ec ? (": " + ec.message()).c_str() : "");
  if (!ec && first) SetActiveProfile(saveDir, name);
}

void PrepareProfiles(const std::string& saveDir) {
  PrepareSaves(saveDir);
  RenameOldInfo(saveDir);
  MoveOldHistory(saveDir);
}

bool CreateProfile(const std::string& saveDir, const std::string& name, Profile* out, std::string* err) {
  if (!ValidProfileName(name)) return Fail(err, "Use 1 to 15 letters, digits and spaces.");
  if (FindProfile(ListProfiles(saveDir), name)) return Fail(err, "There is already a profile with that name.");
  const std::string folder = FreeName(saveDir, name);  // (a stray folder may have the name)
  const fs::path dir = fs::path(saveDir) / folder;
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec || !WriteInfo(dir, name, NewXuid())) {
    fs::remove_all(dir, ec);
    return Fail(err, "The profile couldn't be written.");
  }
  PS_LOG("profile", "created '%s'", name.c_str());
  if (out) ReadProfile(dir, out);
  return true;
}

bool DeleteProfile(const std::string& saveDir, const std::string& folder, std::string* err) {
  for (const Profile& p : ListProfiles(saveDir)) {
    if (p.folder != folder) continue;
    // Out of the way in one go first, so that no half of it stays.
    std::error_code ec;
    fs::remove_all(Trash(saveDir), ec);
    fs::rename(p.dir, Trash(saveDir), ec);
    if (ec) return Fail(err, "The profile couldn't be deleted.");
    fs::remove_all(Trash(saveDir), ec);
    PS_LOG("profile", "deleted '%s'", p.name.c_str());
    return true;
  }
  return Fail(err, "The profile isn't there any more.");
}

bool ExportProfilesZip(const std::vector<Profile>& which, const std::string& zipPath, std::string* err) {
  ZipWriter w(zipPath);
  if (!w.ok()) return Fail(err, "cannot create zip");
  const char manifest[] = "Undercover iOS profiles v1\n";
  if (!w.AddBytes(kManifest, manifest, sizeof manifest - 1)) return Fail(err, "failed writing zip");
  for (const Profile& p : which) {
    const std::string top = "profiles/" + p.folder + "/";
    Info info;
    ReadInfo(p.dir, &info);
    info.name = p.name, info.xuid = p.xuid;
    const std::string text = InfoText(info);
    if (!w.AddBytes(top + kInfo, text.data(), text.size())) return Fail(err, "failed writing zip");
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(p.dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (!it->is_regular_file(ec)) continue;
      const std::string rel = fs::relative(it->path(), p.dir, ec).generic_string();
      if (IsProfileInfo(rel)) continue;
      if (!w.AddFile(top + rel, it->path().string())) {
        if (err) *err = "failed adding " + rel;
        return false;
      }
    }
    if (ec) return Fail(err, "a save couldn't be read");
  }
  if (!w.Finish()) return Fail(err, "failed writing zip");
  PS_LOG("profile", "exported %zu", which.size());
  return true;
}

void DropStagedProfiles(const std::string& saveDir) {
  std::error_code ec;
  fs::remove_all(Staging(saveDir), ec);
}

std::vector<Profile> StageProfilesZip(const std::string& zipPath, const std::string& saveDir, std::string* err) {
  DropStagedProfiles(saveDir);
  auto z = ZipReader::Open(zipPath, err);
  if (!z) return {};
  bool profiles = false, old = false;
  for (const auto& e : z->entries()) profiles |= e.name == kManifest, old |= e.name == kOldManifest;
  if (!profiles && !old) {
    Fail(err, "this zip was not exported from Undercover");
    return {};
  }
  const std::string top = profiles ? "profiles/" : "save/";
  const fs::path stage = Staging(saveDir), loose = stage / ".save";
  std::error_code ec;
  for (const auto& e : z->entries()) {
    if (e.isDir() || e.name.rfind(top, 0) != 0) continue;
    const fs::path rel = fs::path(e.name.substr(top.size())).lexically_normal();
    if (rel.empty() || !rel.is_relative() || rel.has_root_name() || *rel.begin() == ".." || (*rel.begin()).string()[0] == '.') continue;
    if (profiles && std::distance(rel.begin(), rel.end()) < 2) continue;  // (not in a profile)
    const fs::path dst = (profiles ? stage : loose) / rel;
    fs::create_directories(dst.parent_path(), ec);
    if (!z->ExtractTo(e, dst.string(), err)) {
      DropStagedProfiles(saveDir);
      return {};
    }
    if (e.mtime > 0) SetFileTime(dst.string(), e.mtime);  // keep the save's own date ("Last saved")
  }
  if (!profiles && HasLooseSaves(loose)) {
    const std::string name = CleanName("");
    WriteInfo(loose, name, kFirstXuid);
    fs::rename(loose, stage / name, ec);
  }
  std::vector<Profile> found = ListIn(stage);
  if (found.empty()) {
    Fail(err, "there are no profiles in this zip");
    DropStagedProfiles(saveDir);
  }
  return found;
}

bool ImportProfile(const std::string& saveDir, const Profile& staged, ImportMode mode, Profile* out, std::string* err) {
  const std::vector<Profile> all = ListProfiles(saveDir);
  const Profile* there = FindProfile(all, staged.name);
  const bool replace = there && mode == ImportMode::Replace;
  const std::string name = there && !replace ? FreeName(saveDir, staged.name) : staged.name;
  const std::string folder = replace ? there->folder : FreeName(saveDir, name);
  const fs::path dir = fs::path(saveDir) / folder, aside = Replaced(saveDir) / folder;
  std::error_code ec;
  Info info, now;
  ReadInfo(staged.dir, &info);
  info.name = name, info.xuid = staged.xuid;
  // (a zip from before 0.1.0 b3 has no sessions: the ones that are there stay)
  if (replace && !Played(info) && ReadInfo(there->dir, &now)) info.rest = now.rest;
  if (!WriteInfo(staged.dir, info)) return Fail(err, "The profile couldn't be written.");
  // (and one from 0.1.3-14 or before has no settings: the same)
  if (replace && !fs::exists(fs::path(staged.dir) / kProfileSettings, ec) && fs::exists(dir / kProfileSettings, ec)) {
    fs::copy_file(dir / kProfileSettings, fs::path(staged.dir) / kProfileSettings, ec);
    if (ec) return Fail(err, "The profile's settings couldn't be kept.");
  }
  if (replace) {
    fs::remove_all(aside, ec);
    fs::create_directories(Replaced(saveDir), ec);
    fs::rename(dir, aside, ec);
    if (ec) return Fail(err, "The profile that is there couldn't be replaced.");
  }
  fs::rename(staged.dir, dir, ec);
  if (ec) {
    if (replace) fs::rename(aside, dir, ec);
    return Fail(err, "The profile couldn't be added.");
  }
  if (replace) fs::remove_all(Replaced(saveDir), ec);
  PS_LOG("profile", "imported '%s'%s", name.c_str(), replace ? " (replaced)" : "");
  if (out) ReadProfile(dir, out);
  return true;
}

}  // namespace ps
