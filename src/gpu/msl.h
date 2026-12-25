// Xenos microcode -> Metal Shading Language.
//
// Every generated vertex function reads vertex data straight from guest
// physical memory (buffer 0) using the fetch constants, so no vertex buffers
// are copied. Pixel shaders sample host textures bound per fetch constant.
//
// Bindings (both stages):
//   buffer(0)  guest physical memory (512 MiB), device const uint*
//   buffer(1)  vertex float constants c0-255 (float4[256])
//   buffer(2)  XeSystem: per-draw state (see kMslSystemStruct)
//   buffer(3)  immediate indices (vertex stage, DRAW_INDX_2)
//   buffer(4)  pixel float constants c256-511 (float4[256])
//   buffer(5)  XeMisc: fetch, bool and loop constants
//   buffer(6)  XeView: the lights' views (GenerateVertexMsl with `views`)
//   (each block uploaded only when the game changes it)
//   texture(i) / sampler(i): the i-th entry of MslShader::textures
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "const_upload.h"
#include "shader.h"

namespace gpu {

// Host vertex -> guest vertex mapping, XeSystem::prim_mode.
enum class HostPrimMode : uint32_t {
  kDirect = 0,     // lists and strips Metal draws natively
  kFanToList = 1,  // triangle fan -> list, 3 host vertices per triangle
  kQuadToList = 2, // quad list -> 2 triangles, 6 host vertices per quad
  kRectToList = 3, // rectangle list -> 2 triangles, 6 host vertices per rect
};

// Mirrors XeSystem in the generated code (std140-like: keep 16-byte rows).
struct MslSystem {
  float ndcScale[4];   // xyz
  float ndcOffset[4];  // xyz
  uint32_t flags;      // kSys* below
  uint32_t primMode;   // HostPrimMode
  uint32_t indexBase;  // physical byte address (DMA indices)
  uint32_t indexInfo;  // bit0 32-bit, bits 1-2 endian, bits 4-5 source select (0 DMA, 1 immediate, 2 auto)
  int32_t indexOffset; // VGT_INDX_OFFSET
  uint32_t alphaTest;  // bits 0-2 compare function, bit 3 enabled
  float alphaRef;
  float pointSize;     // pixels
  float rtSize[4];     // render target width, height
  float colorScale[4]; // per colour target: multiplier on output (16_16 fixed formats)
  uint32_t memBase;    // physical address at buffer(0) offset 0
  float resScale = 1;   // the pass's host pixels per guest pixel across (more with Aspect Ratio "fill")
  float resScaleY = 1;  // and down
  uint32_t pad = 0;
  // The size class of each bound texture (DrawnSize, 2 bits a slot: [0] vertex, [1] pixel slots) and what each
  // class is drawn at, across and down. Not the pass's: a shadow map or a reflection has a size of its own.
  uint32_t texClass[2] = {}, pad2[2] = {};
  float texScale[4][2] = {{1, 1}, {1, 1}, {1, 1}, {1, 1}};
};
static_assert(sizeof(MslSystem) == 160, "MslSystem layout must match XeSystem");
// What a texture's size goes by.
enum class DrawnSize : uint32_t {
  kGuest = 0,       // the game's own: its texels are the guest's
  kPicture = 1,     // the resolution scale
  kShadow = 2,      // a shadow map (Shadow Quality)
  kReflection = 3,  // the car's reflections (Reflection Quality)
};
enum : uint32_t {
  kSysXyDivided = 1u << 0,
  kSysZDivided = 1u << 1,
  kSysWNotReciprocal = 1u << 2,
};

struct MslTexture {
  uint32_t fetchIndex = 0;  // fetch constant 0..31
  uint32_t dimension = 1;   // 0 1D, 1 2D, 2 3D, 3 cube
};

struct MslShader {
  std::string source;
  std::string entry;  // "xe_vs" or "xe_ps"
  std::vector<MslTexture> textures;
  // The constants the shader reads: all the float ones when it indexes them at
  // run time (relative addressing: any of them).
  ConstUse use;
};

// interpolatorMask: VS exports the PS may read (bit i = o_i).
MslShader GenerateVertexMsl(const Shader& vs);
// The same draw as lights see it (night_lights.h): an instance for each of them, into the layer of its map. For a pixel shader that
// only tests alpha, or none (`plain`: the exports are left out).
MslShader GenerateViewsMsl(const Shader& vs, bool plain);

struct MslPixelOptions {
  uint32_t interpolatorMask = 0;  // VS exports available to the PS
  uint32_t colorMask = 0;         // colour targets bound (bit i = oC_i)
  bool depthWrite = false;        // PS exports depth and a depth target exists
  uint32_t paramGenReg = 0xFF;    // SQ_PROGRAM_CNTL param_gen register, 0xFF = off
  // The draw's alpha test is on (AlphaTests). Only then has the shader the test: a discard_fragment in it, run or
  // not, can keep an Apple GPU from leaving out the pixels that something nearer covers (to 0.1.0-5 all had it).
  bool alphaTest = false;
};
MslShader GeneratePixelMsl(const Shader& ps, const MslPixelOptions& opt);

}  // namespace gpu
