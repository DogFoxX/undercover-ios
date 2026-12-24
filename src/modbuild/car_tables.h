#pragma once
// What the game knows of its cars before it loads one (GLOBAL\GLOBALB.LZC): their types, their parts and the shapes they collide
// with. With a mod's cars added: "tables\cars" of its pack (src/runtime/new_cars.cpp).
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "game.h"

namespace modbuild {

// Of a file the Binary tool exported: what each entry holds, unpacked.
std::vector<Bytes> Exports(const Bytes& file);

class CarTables {
 public:
  bool Load(const GameDisc& g, std::string* err);
  // A car made from those of the disc: type, shape and parts each from another. An empty one: not copied.
  // `maker`: another car whose maker's name it keeps.
  bool Copy(const std::string& name, const std::string& type, const std::string& shape, const std::string& parts, const std::string& maker = "");
  // One export each; a car that is there already gets the new one. False: not one we can read.
  bool ImportType(const Bytes& b);
  bool ImportParts(const Bytes& b);
  bool ImportShape(const Bytes& b);  // (the mods' are all a disc's car's, under another name)
  Bytes Write() const;

 private:
  struct Attr {
    uint32_t hash = 0, value = 0;  // (value: of a text none)
    std::string a, b;
    uint8_t has = 0;  // 1 the first text, 2 the second
    auto operator<=>(const Attr&) const = default;
  };
  using Part = std::vector<Attr>;
  using Parts = std::pair<uint32_t, std::vector<Part>>;
  std::vector<Part>* PartsOf(const std::string& name, bool make);
  void SetType(const std::string& name, const std::string& maker, Bytes rec);
  void SetShape(const std::string& name, const std::string& from);

  Bytes typesHead_;                                 // the 8 bytes before the types
  std::vector<std::pair<std::string, Bytes>> types_;
  std::vector<Parts> parts_;                        // by the hash of the name, in the disc's order
  std::map<std::string, Bytes> discShapes_;
  std::vector<std::pair<std::string, Bytes>> shapes_;  // the mod's
};

}  // namespace modbuild
