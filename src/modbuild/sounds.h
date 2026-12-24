#pragma once
// Engine sounds (.tmx) of the PC game as the Xbox 360's: another byte order, and loops the 360's player can't read (EALayer3)
// decoded and packed again as XAS.
#include <string>

#include "archive.h"

namespace modbuild {
bool EngineSound(const Bytes& in, Bytes* out, std::string* why);
// A stereo song of the PC's music file (EALayer3 in blocks) as blocks of XAS.
bool Song(const uint8_t* d, size_t n, uint32_t rate, uint32_t samples, Bytes* out, std::string* why);
}  // namespace modbuild
