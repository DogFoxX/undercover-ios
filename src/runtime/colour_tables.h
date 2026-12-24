#pragma once
// The tables the whole picture's colours go through (the game's, by scene): Undercover Exposed has its own for day and night.
#include <string>

namespace rt {
// Before Boot: uce.lut, empty: the game's own for good. Then on or off, also while the game runs (its main thread).
void SetColourTables(const std::string& path, bool on);
void ChangeColourTables(bool on);
}
