// The launcher's profiles: each is a player of its own, as a gamertag is on the
// console, with its alias and careers in a folder of <root>/save:
//   save/<name>/profile           its name and xuid, and when it was played
//   save/<name>/settings.json     its own settings (the app's: PSSettings, src/app/Shared.h)
//   save/<name>/NFS_UNDERCOVER...   what the game writes (docs/SAVES.md)
//   save/active.txt               the folder of the active one
// Not while the game runs, all of it but the reading.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace ps {

// The xuid every save was made with before there were profiles.
constexpr uint64_t kFirstXuid = 0xE000000012345678ull;
constexpr size_t kProfileNameMax = 15;  // (a gamertag's)

struct Profile {
  std::string name;
  uint64_t xuid = kFirstXuid;
  std::string folder;  // its folder's name, which names it in the calls below
  std::string dir;     // the whole path, for ReadSaveSummary
};

constexpr char kProfileSettings[] = "settings.json";  // (goes along in a zip)

// Its `profile` file, or `profile.txt` as it was called before 0.1.0 b3. Not a save.
bool IsProfileInfo(const std::string& fileName);

// Letters, digits and single spaces between them, at most kProfileNameMax.
bool ValidProfileName(const std::string& name);

// Puts the saves in order first: a save from before there were profiles becomes one
// named after its alias, and what a crash interrupted is finished or undone. The play
// history from before each profile had its own (<root>/play-history) goes to the active one.
void PrepareProfiles(const std::string& saveDir);

std::vector<Profile> ListProfiles(const std::string& saveDir);  // by name
// The one with that name, whatever its capitals; null if there is none.
const Profile* FindProfile(const std::vector<Profile>& all, const std::string& name);
// The chosen one, or else the first; empty `folder` if there are none.
Profile ActiveProfile(const std::string& saveDir);
bool SetActiveProfile(const std::string& saveDir, const std::string& folder);

// When it was played: a line for each session in its `profile` file.
struct PlayHistory {
  int64_t lastPlayed = 0;  // unix seconds, 0 = never
  int64_t totalSeconds = 0;
};
PlayHistory ReadPlayHistory(const Profile& p);
void AppendPlaySession(const Profile& p, int64_t startUnix, int64_t seconds);  // (nothing without a folder)

// `out`: the new one (may be null). It doesn't become the active one by itself.
bool CreateProfile(const std::string& saveDir, const std::string& name, Profile* out, std::string* err);
// With its alias, careers and settings.
bool DeleteProfile(const std::string& saveDir, const std::string& folder, std::string* err);

bool ExportProfilesZip(const std::vector<Profile>& which, const std::string& zipPath, std::string* err);

// Import in two steps, so the launcher can ask about the ones that exist already:
// StageProfilesZip unpacks them beside the save folder and lists them (also the
// save of a zip exported before there were profiles), ImportProfile puts one in.
std::vector<Profile> StageProfilesZip(const std::string& zipPath, const std::string& saveDir, std::string* err);
enum class ImportMode { Replace, KeepBoth };  // for a name that exists already; "NAME 2" is made for KeepBoth
bool ImportProfile(const std::string& saveDir, const Profile& staged, ImportMode mode, Profile* out, std::string* err);
void DropStagedProfiles(const std::string& saveDir);  // once done, or given up

}  // namespace ps
