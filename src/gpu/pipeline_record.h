#pragma once
// What makes a game pipeline, and its record in pipelines.bin: shared by the
// Metal renderer and the desktop host's recorder (tests/desktop/
// pipeline_recorder.cpp), which makes the list that ships in the app.
#include <cstddef>
#include <cstdint>

#include "xenos.h"

namespace gpu {

// Without padding: it is the pipeline's key (hashed as bytes) and its record.
struct PipelineDesc {
  uint64_t vs = 0, ps = 0;  // shader hashes
  uint32_t interpolatorMask = 0, colorMask = 0, depthWrite = 0, paramGenReg = 0xFF;  // MslPixelOptions (depthWrite: kPixel...)
  uint32_t colorFormat[4] = {};  // MTLPixelFormat per colour attachment (0 = none)
  uint32_t writeMask[4] = {};
  uint32_t blend[4] = {};
  uint32_t depth = 0;     // has a depth/stencil attachment
  uint32_t topology = 3;  // 1 points, 2 lines, 3 triangles
  uint32_t samples = 1;   // MSAA sample count of the pass (record version 2)
  uint32_t alphaToCoverage = 0;  // RB_COLORCONTROL alpha-to-mask, when multisampled
};
static_assert(sizeof(PipelineDesc) == 96, "PipelineDesc must have no padding");
// The bits of depthWrite. (Records made to 0.1.0-5 have no kPixelAlphaTest: theirs are the pipelines without the test.)
constexpr uint32_t kPixelDepthWrite = 1, kPixelAlphaTest = 2;

// Whether RB_COLORCONTROL tests alpha: enabled, and not with "always".
inline bool AlphaTests(uint32_t colorControl) { return (colorControl & 8) && (colorControl & 7) != 7; }

// A draw in depth-only mode (RB_MODECONTROL 5). The console doesn't run a pixel
// shader for it: the one that is set is left from an earlier draw, and may
// discard pixels. ps 0: the pipeline has none, nor what only one would use.
inline void SetDepthOnly(PipelineDesc& p) {
  p.ps = 0;
  p.interpolatorMask = 0;
  p.paramGenReg = 0xFF;
  p.depthWrite &= kPixelDepthWrite;
  for (uint32_t& b : p.blend) b = 0x00010001;
}

// pipelines.bin: "PSPL", version, then records: 'S' shader (hash, stage,
// dword count, dwords) and 'P' pipeline (PipelineDesc).
// Version 3: a shader's own dwords. (Version 2 wrote the decoder's zero
// padding too, so its shaders hashed differently when read back and every
// pipeline was dropped; they are recovered by trimming the padding.)
constexpr uint32_t kRecordVersion = 3;

// The MTLPixelFormat a colour target is drawn in, as a number (checked against
// Metal's names in metal_renderer.mm).
constexpr uint32_t HostColorFormat(uint32_t f) {
  switch (f) {
    case kColor_8_8_8_8: return 70;        // RGBA8Unorm
    case kColor_8_8_8_8_GAMMA: return 71;  // RGBA8Unorm_sRGB
    case kColor_2_10_10_10: case kColor_2_10_10_10_AS_10_10_10_10: return 90;  // RGB10A2Unorm
    case kColor_16_16: return 62;           // RG16Snorm
    case kColor_16_16_16_16: return 112;    // RGBA16Snorm
    case kColor_16_16_FLOAT: return 65;     // RG16Float
    case kColor_32_FLOAT: return 55;        // R32Float
    case kColor_32_32_FLOAT: return 105;    // RG32Float
    default: return 115;                    // RGBA16Float: 7, 3, 12 (7e3 floats approximated)
  }
}

}  // namespace gpu
