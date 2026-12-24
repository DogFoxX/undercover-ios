#pragma once
// Packs as zlib does (its format), for what src/runtime/inflate.h unpacks.
#include "archive.h"

namespace modbuild {
Bytes Deflate(const uint8_t* p, size_t n);
}
