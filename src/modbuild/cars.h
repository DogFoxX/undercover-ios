#pragma once
// The PC game's cars as the Xbox 360's: other vertices, indices the other way round, pictures tiled.
#include <string>

#include "archive.h"
#include "pictures.h"

namespace modbuild {
// GEOMETRY.BIN, TEXTURES.BIN. False: not one we can read (`why`).
bool CarGeometry(const Bytes& in, Bytes* out, std::string* why);
bool CarTextures(const Bytes& in, Bytes* out, std::string* why);
Bytes PackPiece(const Bytes& b);    // a piece of a file the game reads in pieces: blocks, each packed on its own
uint16_t HalfFloat(float f);        // to the nearest, halves to even
PackEntry NormalEntry(const Picture& p);  // a normal map: two channels, all its levels
}  // namespace modbuild
