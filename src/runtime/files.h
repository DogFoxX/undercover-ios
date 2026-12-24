#pragma once
#include <memory>
#include <string>
#include <vector>

namespace rt {

// Mounts the game ISO (read-only game:, d:, \Device\Cdrom0) and the app root
// for writable storage (cache: and content roots under <root>/save).
bool FilesInit(const std::string& isoPath, const std::string& appRoot, std::string* err);

// Maps a guest drive name ("save", "dlc0"...) to a host directory.
void MountHostDrive(const std::string& drive, const std::string& hostDir);
void MountIsoDrive(const std::string& drive);
// Maps a guest drive to a read-only content package (DLC), read in place.
class StfsPackage;
void MountPackage(const std::string& drive, std::shared_ptr<StfsPackage> pkg);
void Unmount(const std::string& drive);
// Launcher settings: report the startup videos (EA logo, Attract; until the
// Start screen first shows) and the career cutscenes/tutorials as missing, so
// the game moves straight past them.
void SetMovieSkips(bool startup, bool career);
// A mod's own files, read in place of the disc's (before Boot): the packs they are in, and names left out.
void SetModFiles(const std::vector<std::string>& packs, const std::vector<std::string>& without = {});
// One of them, or its first `most` bytes (`size`: how many it has); empty: not there.
std::vector<uint8_t> ReadModFile(const std::string& name, size_t most = SIZE_MAX, uint64_t* size = nullptr);
// Steady-clock nanoseconds when the Start screen's background movie first
// opened this session (0 before): an anchor for scripted desktop input.
int64_t StartScreenTime();
// Desktop scripting: the time the first file whose path contains this text
// (lower case) was opened, 0 before.
void SetOpenAnchor(const std::string& lowerSubstring);
int64_t OpenAnchorTime();
// Logs the most recent file reads (for crash reports).
void DumpRecentReads();
std::string AppRoot();

}  // namespace rt
