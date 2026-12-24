#pragma once
// The three overhauls' databases: what each one's download changes, as mods.dat has it.
#include <atomic>
#include <map>
#include <set>
#include <string>

#include "db.h"
#include "game.h"

namespace modbuild {

enum class Mod { DirectorsCut, Reformed, Exposed, TriCity };  // (TriCity: Retextured Tri-City, roads for Project Reformed)

struct DataBlocks {
  std::vector<std::pair<std::string, std::string>> blocks;  // name, bytes
  void Add(const std::string& name, const Table& t) { blocks.push_back({name, std::string(reinterpret_cast<const char*>(t.data()), t.size() * 4)}); }
  bool Write(const std::string& path, std::string* err) const;  // mods.dat
};

struct Log {
  std::vector<std::string> lines;
  void operator()(const char* f, ...);
};

bool ReadGameDb(const GameDisc& g, Db* x, std::string* err);
void AddDefinitions(const Db& x, DataBlocks* out);  // "fields", "classes"

// `text`: a script's path in the archive and what it says.
void DirectorsCutData(const Db& x, const std::map<std::string, std::string>& text, DataBlocks* out, Log& log);
// `p`: the PC's own databases, which come with it. `bad`: the new cars' records.
void ReformedData(const Db& p, const Db& x, const std::map<std::string, std::string>& text, DataBlocks* out, Log& log);
// Its options are switches in its scripts: made anew when they change. on: names that are on; choice: name -> value.
struct ExposedOptions {
  std::set<std::string> on;
  std::map<std::string, std::string> choice;
};
void ExposedData(const Db& x, const std::map<std::string, std::string>& text, const ExposedOptions& o, DataBlocks* out, Log& log);

}  // namespace modbuild
