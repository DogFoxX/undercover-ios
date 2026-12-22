// The career in the game's save (docs/SAVES.md): an SQLite database, scrambled. Only read.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ps {

struct Career {
  int64_t cash = -1;        // -1: not found
  int64_t reputation = -1;  // -1: not found
};
// `file`: the whole save, save/<profile>/NFS_UNDERCOVER/NFS_UNDERCOVER. False if there is no career in it to read.
bool ReadCareer(const std::vector<uint8_t>& file, Career* out);

// The wheelman level the game gives that much reputation, 1 to 18.
int WheelmanLevel(int64_t reputation);

// The database in a save as the game has it in memory; empty if there is none.
std::vector<uint8_t> CareerDatabase(const std::vector<uint8_t>& file);

}  // namespace ps
