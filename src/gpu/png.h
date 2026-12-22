#pragma once
#include <cstdint>
#include <string>

namespace gpu {
// Writes 8-bit RGBA (row-major, width*4 bytes per row) as an uncompressed PNG.
bool WritePng(const std::string& path, const uint8_t* rgba, uint32_t width, uint32_t height);
}
