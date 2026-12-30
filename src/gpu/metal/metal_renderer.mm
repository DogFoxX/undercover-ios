// Metal backend: executes Xenos draws with shaders translated to MSL
// (src/gpu/msl.cpp), emulates EDRAM with host render targets keyed by tile
// base / pitch / format, turns resolves into texture copies kept in a cache
// keyed by guest address, and presents the frontbuffer to a CAMetalLayer.
//
// Vertex and index data are read by the shaders straight from guest
// physical memory, bound once as a no-copy MTLBuffer.
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <QuartzCore/CAMetalLayer.h>

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <optional>

#include "../phases.h"
#include "../../runtime/watch.h"
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../../core/log.h"
#include "../edram_targets.h"
#include "../frame_pacer.h"
#include "../gpu.h"
#include "../index_convert.h"
#include "../looks.h"
#include "../mip_tail.h"
#include "../msl.h"
#include "../night_lights.h"
#include "../pipeline_record.h"
#include "../resolve_part.h"
#include "../shadow_cull.h"
#include "../texture.h"

// (of the Objective-C runtime, in no public header: a pool that outlives a block)
extern "C" void* objc_autoreleasePoolPush(void);
extern "C" void objc_autoreleasePoolPop(void* pool);

namespace gpu {
namespace looks = ps::looks;
namespace {

std::atomic<uint64_t> g_frames{0};
std::atomic<double> g_gpuMs{0};
std::atomic<double> g_vsync{0}, g_refresh{1.0 / 60};  // from the display link
std::atomic<uint64_t> g_metalBytes{0};
std::atomic<bool> g_fxFailed{false};  // MetalFX is on but could not be set up
const char* kAaNames[] = {"Off", "MSAA 2x (Game)", "FXAA", "SMAA", "Bilinear", "TAA", "MSAA 4x"};
// Settings changed in game (the in-game menu), picked up at the next swap: -1 / 0 = none.
std::atomic<int32_t> g_liveAa{-1};
std::atomic<uint32_t> g_liveAniso{0}, g_livePacing{0};  // (pacing: 8 | buffer | triple << 1 | hold << 2)
std::atomic<uint64_t> g_liveUpscaling{0};  // (the resolution scale's bits | MetalFX << 32 | 1 << 33)
std::atomic<uint32_t> g_liveMips{0};  // (Extended Mipmaps: 1 off, 2 on)
std::atomic<float> g_liveShadow{0}, g_liveReflection{0};  // (their scales)
std::mutex g_liveLookMu;
std::optional<std::pair<std::string, std::string>> g_liveLook;  // name, colour table
std::atomic<bool> g_liveLookSet{false};
std::mutex g_pictureMu;
PictureTaken g_picture;  // (TakePicture)
std::atomic<bool> g_pictureWanted{false};
struct PaceCounters {
  std::atomic<uint64_t> even{0}, longer{0}, shorter{0}, held{0}, late{0}, early{0}, latencyUs{0}, latencyFrames{0};
  std::atomic<uint64_t> inputUs{0}, inputFrames{0};
  // How long each frame's GPU work ran on after it was handed over (the last
  // 8), and when the last frame came on screen. (Globals: completion handlers
  // can run after a renderer is gone.)
  std::atomic<double> lags[8] = {}, lastShown{0};
  std::atomic<uint32_t> lagPos{0};
} g_pace;
// GPU busy time of every command buffer (microseconds), and the time the GPU
// thread waited for the GPU at swaps and syncs: per-frame averages are their
// growth over a window divided by its frames.
std::atomic<uint64_t> g_gpuBusyUs{0}, g_gpuWaitUs{0};
// What the GPU thread did (totals, read as per-frame averages over a window):
// to see what grows when the frame rate drops in an unchanging scene.
struct WorkCounters {
  std::atomic<uint64_t> commits{0}, syncs{0}, texSyncs{0}, uploadSyncs{0}, passes{0}, resolves{0}, draws{0};
  std::atomic<uint64_t> depthKept{0}, depthUnstored{0}, colorKept{0};    // (edram_targets.h)
  std::atomic<uint64_t> clearsLoaded{0}, clearsDrawn{0}, clearPasses{0};  // (edram_targets.h)
  std::atomic<uint64_t> texUploads{0}, texUploadBytes{0}, presentUs{0}, presentBesideUs{0}, signals{0}, heldSignals{0}, handedOver{0},
      resolvedInPass{0}, inPassUnused{0}, colourUnstored{0}, racePasses{0};
  std::atomic<uint64_t> indexedDraws{0}, indexConverts{0}, indexBytes{0};
  std::atomic<uint64_t> shadowsInPlace{0}, shadowBreaks{0}, shadowCopies{0};  // (ShadowPlan)
  std::atomic<uint64_t> worldDraws{0}, worldLeftOut{0}, worldIndices{0}, worldDrawn{0}, worldUnjudged{0};  // (shadow_cull.h)
  std::atomic<uint64_t> nightLit{0}, nightLate{0}, nightLost{0}, nightCasters{0}, nightMaps{0}, nightWaiting{0};  // (night_lights.h)
  std::atomic<uint64_t> probeNs{0}, probes{0};
  std::atomic<uint64_t> constUploads{0}, texSlotHits{0}, texSlotLookups{0}, texBindsSkipped{0};
  std::atomic<uint64_t> alreadyBoundCacheHits{0};
  std::atomic<uint64_t> cropBlitsAvoided{0};
  std::atomic<uint64_t> constUploadBytes{0};
  std::atomic<uint64_t> hashes{0}, hashBytes{0};
  std::atomic<uint64_t> stateSkips{0};  // render state calls skipped as already set
  std::atomic<uint64_t> watchSkips{0};  // texture/resolve checks without a hash: the write watch saw no write  // guest memory hashed to see textures and resolves change
} g_work;

// GPU busy time with overlapping command buffers counted once (Apple GPUs run
// the next one's work while the last finishes): adds the part of [start, end]
// after everything counted so far.
std::mutex g_busyMu;
double g_busyEnd = 0;
void AddGpuBusy(double start, double end) {
  if (!(end > start)) return;
  std::lock_guard<std::mutex> l(g_busyMu);
  double from = std::max(start, g_busyEnd);
  if (end > from) g_gpuBusyUs += uint64_t((end - from) * 1e6);
  g_busyEnd = std::max(g_busyEnd, end);
}

// The GPU clock probe: a fixed chain of dependent multiply-adds on one
// threadgroup, so its time is set by the shader clock alone.
const char* kProbeSource = R"MSL(#include <metal_stdlib>
using namespace metal;
kernel void clock_probe(device float* out [[buffer(0)]], constant uint& n [[buffer(1)]],
                        uint tid [[thread_position_in_grid]]) {
  float a = float(tid) * 1e-3f, b = 1.0001f, c = 0.9999f;
  for (uint i = 0; i < n; i++) {
    a = fma(a, b, c);
    b = fma(b, c, a) * 0.5f;
  }
  out[tid] = a + b;
}
)MSL";

// Fences and memory writes for the CPU (Renderer::Signal), each held until the
// command buffers before it have completed, then run in order. Shared with the
// completion handlers, which may run after the renderer is gone.
struct SignalQueue {
  std::mutex mu;
  uint64_t completed = 0;  // command buffers completed (by commit number)
  std::deque<std::pair<uint64_t, std::function<void()>>> pending;  // (commit it waits for, store)
  // Command buffer `n` (and every one before it: one queue) has completed.
  void Complete(uint64_t n) {
    std::lock_guard<std::mutex> l(mu);
    if (n > completed) completed = n;
    while (!pending.empty() && pending.front().first <= completed) {
      pending.front().second();
      pending.pop_front();
    }
  }
};

constexpr uint32_t kPhysSize = 0x20000000;
// Constants and inline vertices: one arena per frame (the GPU draws one frame
// while the next is prepared), each for a whole frame now that fences no
// longer wait (~9.5 KB of constants a draw, ~5,600 draws in a race-day frame).
constexpr uint32_t kUploadSize = 96u << 20;

uint64_t Fnv(const void* p, size_t n, uint64_t h = 1469598103934665603ull) {
  const uint8_t* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
  return h;
}
uint64_t Mix(uint64_t h, uint64_t v) { return Fnv(&v, 8, h); }

// ---------------------------------------------------------------- formats

MTLPixelFormat ColorTargetFormat(uint32_t f) { return MTLPixelFormat(HostColorFormat(f)); }
static_assert(HostColorFormat(kColor_8_8_8_8) == MTLPixelFormatRGBA8Unorm);
static_assert(HostColorFormat(kColor_8_8_8_8_GAMMA) == MTLPixelFormatRGBA8Unorm_sRGB);
static_assert(HostColorFormat(kColor_2_10_10_10) == MTLPixelFormatRGB10A2Unorm);
static_assert(HostColorFormat(kColor_16_16) == MTLPixelFormatRG16Snorm);
static_assert(HostColorFormat(kColor_16_16_16_16) == MTLPixelFormatRGBA16Snorm);
static_assert(HostColorFormat(kColor_16_16_FLOAT) == MTLPixelFormatRG16Float);
static_assert(HostColorFormat(kColor_32_FLOAT) == MTLPixelFormatR32Float);
static_assert(HostColorFormat(kColor_32_32_FLOAT) == MTLPixelFormatRG32Float);
static_assert(HostColorFormat(kColor_16_16_16_16_FLOAT) == MTLPixelFormatRGBA16Float);
// Colour formats Apple GPUs multisample (32-bit float pairs and quads are not).
bool MultisampleFormat(MTLPixelFormat f) {
  return f != MTLPixelFormatRG32Float && f != MTLPixelFormatRGBA32Float;
}
float ColorTargetScale(uint32_t f) { return (f == kColor_16_16 || f == kColor_16_16_16_16) ? 1.f / 32.f : 1.f; }

MTLPixelFormat ResolveDestFormat(uint32_t f) {
  switch (f) {
    case 2: return MTLPixelFormatR8Unorm;
    case 7: return MTLPixelFormatRGB10A2Unorm;
    case 10: return MTLPixelFormatRG8Unorm;
    case 25: return MTLPixelFormatRG16Unorm;
    case 26: return MTLPixelFormatRGBA16Unorm;
    case 31: return MTLPixelFormatRG16Float;
    case 32: return MTLPixelFormatRGBA16Float;
    case 36: return MTLPixelFormatR32Float;
    case 37: return MTLPixelFormatRG32Float;
    case 38: return MTLPixelFormatRGBA32Float;
    default: return MTLPixelFormatRGBA8Unorm;
  }
}

// Native upload format for a fetch constant, or Invalid when the texture
// must be decoded on the CPU.
MTLPixelFormat TextureFormat(const TextureFetch& f, bool bc) {
  uint32_t s0 = f.sign(0), s1 = f.sign(1), s2 = f.sign(2), s3 = f.sign(3);
  bool allU = !s0 && !s1 && !s2 && !s3;
  bool allS = s0 == 1 && s1 == 1 && s2 == 1 && s3 == 1;
  bool gamma = s0 == 3 && s1 == 3 && s2 == 3 && (s3 == 0 || s3 == 3);
  switch (f.format()) {
    case 2: case 8: case 9: return allU ? MTLPixelFormatR8Unorm : allS ? MTLPixelFormatR8Snorm : MTLPixelFormatInvalid;
    case 6: case 14: case 50: case 62:
      return allU ? MTLPixelFormatRGBA8Unorm : allS ? MTLPixelFormatRGBA8Snorm : gamma ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatInvalid;
    case 7: case 54: return allU ? MTLPixelFormatRGB10A2Unorm : MTLPixelFormatInvalid;
    case 10: return allU ? MTLPixelFormatRG8Unorm : allS ? MTLPixelFormatRG8Snorm : MTLPixelFormatInvalid;
    case 18: return !bc ? MTLPixelFormatInvalid : allU ? MTLPixelFormatBC1_RGBA : gamma ? MTLPixelFormatBC1_RGBA_sRGB : MTLPixelFormatInvalid;
    case 19: return !bc ? MTLPixelFormatInvalid : allU ? MTLPixelFormatBC2_RGBA : gamma ? MTLPixelFormatBC2_RGBA_sRGB : MTLPixelFormatInvalid;
    case 20: return !bc ? MTLPixelFormatInvalid : allU ? MTLPixelFormatBC3_RGBA : gamma ? MTLPixelFormatBC3_RGBA_sRGB : MTLPixelFormatInvalid;
    case 49: return bc && allU ? MTLPixelFormatBC5_RGUnorm : MTLPixelFormatInvalid;
    case 59: return bc && allU ? MTLPixelFormatBC4_RUnorm : MTLPixelFormatInvalid;
    case 24: return allU ? MTLPixelFormatR16Unorm : allS ? MTLPixelFormatR16Snorm : MTLPixelFormatInvalid;
    case 25: return allU ? MTLPixelFormatRG16Unorm : allS ? MTLPixelFormatRG16Snorm : MTLPixelFormatInvalid;
    case 26: return allU ? MTLPixelFormatRGBA16Unorm : allS ? MTLPixelFormatRGBA16Snorm : MTLPixelFormatInvalid;
    case 30: return MTLPixelFormatR16Float;
    case 31: return MTLPixelFormatRG16Float;
    case 32: return MTLPixelFormatRGBA16Float;
    case 36: return MTLPixelFormatR32Float;
    case 37: return MTLPixelFormatRG32Float;
    case 38: return MTLPixelFormatRGBA32Float;
    default: return MTLPixelFormatInvalid;
  }
}

// Extended Mipmaps: the formats mip_tail.h can make levels in. (Signed and
// wider ones keep the game's levels only.)
bool TailFormatOf(MTLPixelFormat pf, gpu::TailFormat& t) {
  switch (pf) {
    case MTLPixelFormatBC1_RGBA: case MTLPixelFormatBC1_RGBA_sRGB: t = gpu::TailFormat::kBc1; return true;
    case MTLPixelFormatBC2_RGBA: case MTLPixelFormatBC2_RGBA_sRGB: t = gpu::TailFormat::kBc2; return true;
    case MTLPixelFormatBC3_RGBA: case MTLPixelFormatBC3_RGBA_sRGB: t = gpu::TailFormat::kBc3; return true;
    case MTLPixelFormatBC4_RUnorm: t = gpu::TailFormat::kBc4; return true;
    case MTLPixelFormatBC5_RGUnorm: t = gpu::TailFormat::kBc5; return true;
    case MTLPixelFormatR8Unorm: t = gpu::TailFormat::kU8x1; return true;
    case MTLPixelFormatRG8Unorm: t = gpu::TailFormat::kU8x2; return true;
    case MTLPixelFormatRGBA8Unorm: case MTLPixelFormatRGBA8Unorm_sRGB: t = gpu::TailFormat::kU8x4; return true;
    default: return false;
  }
}

// Levels of a full chain, down to 1x1.
uint32_t FullMipLevels(uint32_t w, uint32_t h) {
  uint32_t n = 1;
  for (uint32_t s = std::max(w, h); s > 1; s >>= 1) n++;
  return n;
}

MTLTextureSwizzleChannels Swizzle(uint32_t swz) {
  auto c = [](uint32_t v) -> MTLTextureSwizzle {
    switch (v) {
      case 0: return MTLTextureSwizzleRed;
      case 1: return MTLTextureSwizzleGreen;
      case 2: return MTLTextureSwizzleBlue;
      case 3: return MTLTextureSwizzleAlpha;
      case 4: return MTLTextureSwizzleZero;
      default: return MTLTextureSwizzleOne;
    }
  };
  return MTLTextureSwizzleChannelsMake(c(swz & 7), c((swz >> 3) & 7), c((swz >> 6) & 7), c((swz >> 9) & 7));
}

MTLBlendFactor BlendFactor(uint32_t f) {
  switch (f) {
    case 0: return MTLBlendFactorZero;
    case 1: return MTLBlendFactorOne;
    case 4: return MTLBlendFactorSourceColor;
    case 5: return MTLBlendFactorOneMinusSourceColor;
    case 6: return MTLBlendFactorSourceAlpha;
    case 7: return MTLBlendFactorOneMinusSourceAlpha;
    case 8: return MTLBlendFactorDestinationColor;
    case 9: return MTLBlendFactorOneMinusDestinationColor;
    case 10: return MTLBlendFactorDestinationAlpha;
    case 11: return MTLBlendFactorOneMinusDestinationAlpha;
    case 12: return MTLBlendFactorBlendColor;
    case 13: return MTLBlendFactorOneMinusBlendColor;
    case 14: return MTLBlendFactorBlendAlpha;
    case 15: return MTLBlendFactorOneMinusBlendAlpha;
    case 16: return MTLBlendFactorSourceAlphaSaturated;
    default: return MTLBlendFactorOne;
  }
}
MTLBlendOperation BlendOp(uint32_t o) {
  switch (o) {
    case 1: return MTLBlendOperationSubtract;
    case 2: return MTLBlendOperationMin;
    case 3: return MTLBlendOperationMax;
    case 4: return MTLBlendOperationReverseSubtract;
    default: return MTLBlendOperationAdd;
  }
}
MTLCompareFunction Compare(uint32_t f) {
  switch (f & 7) {
    case 0: return MTLCompareFunctionNever;
    case 1: return MTLCompareFunctionLess;
    case 2: return MTLCompareFunctionEqual;
    case 3: return MTLCompareFunctionLessEqual;
    case 4: return MTLCompareFunctionGreater;
    case 5: return MTLCompareFunctionNotEqual;
    case 6: return MTLCompareFunctionGreaterEqual;
    default: return MTLCompareFunctionAlways;
  }
}
MTLStencilOperation StencilOp(uint32_t o) {
  switch (o & 7) {
    case 0: return MTLStencilOperationKeep;
    case 1: return MTLStencilOperationZero;
    case 2: return MTLStencilOperationReplace;
    case 3: return MTLStencilOperationIncrementClamp;
    case 4: return MTLStencilOperationDecrementClamp;
    case 5: return MTLStencilOperationInvert;
    case 6: return MTLStencilOperationIncrementWrap;
    default: return MTLStencilOperationDecrementWrap;
  }
}
MTLSamplerAddressMode AddressMode(uint32_t c) {
  switch (c) {
    case 0: return MTLSamplerAddressModeRepeat;
    case 1: return MTLSamplerAddressModeMirrorRepeat;
    case 6: case 7: return MTLSamplerAddressModeClampToZero;
    default: return MTLSamplerAddressModeClampToEdge;
  }
}

// Fixed-function helper shaders: present, resolve copy and clears.
const char* kUtilitySource = R"MSL(#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut util_vs(uint vid [[vertex_id]]) {
  float2 p = float2((vid << 1) & 2, vid & 2);
  VOut o;
  o.pos = float4(p * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
  o.uv = p;
  return o;
}
struct PresentArgs { uint swizzle; uint pad[3]; };
static float pick(float4 c, uint s) { return s < 4u ? c[s] : (s == 4u ? 0.0f : 1.0f); }
fragment float4 present_ps(VOut in [[stage_in]], texture2d<float> t [[texture(0)]], constant PresentArgs& a [[buffer(0)]]) {
  constexpr sampler s(filter::linear, address::clamp_to_edge);
  float4 c = t.sample(s, in.uv);
  return float4(pick(c, a.swizzle & 7u), pick(c, (a.swizzle >> 3) & 7u), pick(c, (a.swizzle >> 6) & 7u), 1.0f);
}
struct CopyArgs { int2 offset; float scale; uint flags; };  // flags: 1 swap R/B, 2 encode gamma
// A symmetric four-tap bilinear footprint in source texels. Unlike ordinary
// present filtering, it also smooths edges when source and drawable are 1:1.
fragment float4 bilinear_ps(VOut in [[stage_in]], texture2d<float> t [[texture(0)]], constant PresentArgs& a [[buffer(0)]]) {
  constexpr sampler s(filter::linear, address::clamp_to_edge);
  float2 delta = 0.25f / float2(t.get_width(), t.get_height());
  float2 other = float2(delta.x, -delta.y);
  float4 c = 0.25f * (t.sample(s, in.uv + delta) + t.sample(s, in.uv - delta) +
                       t.sample(s, in.uv + other) + t.sample(s, in.uv - other));
  return float4(pick(c, a.swizzle & 7u), pick(c, (a.swizzle >> 3) & 7u), pick(c, (a.swizzle >> 6) & 7u), 1.0f);
}
static float gamma_encode(float v) {
  v = saturate(v);
  return v <= 0.0031308f ? v * 12.92f : 1.055f * pow(v, 1.0f / 2.4f) - 0.055f;
}
fragment float4 copy_ps(VOut in [[stage_in]], texture2d<float> src [[texture(0)]], constant CopyArgs& a [[buffer(0)]]) {
  uint2 p = uint2(int2(in.pos.xy) + a.offset);
  float4 c = src.read(p) * a.scale;
  if ((a.flags & 2u) != 0u) c = float4(gamma_encode(c.x), gamma_encode(c.y), gamma_encode(c.z), c.w);
  if ((a.flags & 1u) != 0u) c = c.zyxw;
  return c;
}
// Depth resolve: depth goes to .x, as a k_24_8 / k_24_8_FLOAT fetch returns it.
fragment float4 copy_depth_ps(VOut in [[stage_in]], depth2d<float> src [[texture(0)]], constant CopyArgs& a [[buffer(0)]]) {
  uint2 p = uint2(int2(in.pos.xy) + a.offset);
  return float4(src.read(p), 0.0f, 0.0f, 1.0f);
}
// A cube face from a resolve drawn wider than tall (Aspect Ratio "fill"): the
// face's part of the texture, resampled square. Also what is kept when the
// resolution scale changes (Rescale).
fragment float4 resample_ps(VOut in [[stage_in]], texture2d<float> src [[texture(0)]], constant float2& uv [[buffer(0)]]) {
  constexpr sampler s(filter::linear, address::clamp_to_edge);
  return src.sample(s, in.uv * uv);
}
// (32-bit floats, depth among them: not every GPU filters them)
fragment float4 resample_near_ps(VOut in [[stage_in]], texture2d<float> src [[texture(0)]], constant float2& uv [[buffer(0)]]) {
  constexpr sampler s(filter::nearest, address::clamp_to_edge);
  return src.sample(s, in.uv * uv);
}
struct ClearOut { float4 c [[color(0)]]; };
fragment ClearOut clear_color_ps(VOut in [[stage_in]], constant float4& v [[buffer(0)]]) { ClearOut o; o.c = v; return o; }
struct DepthOut { float d [[depth(any)]]; };
fragment DepthOut clear_depth_ps(VOut in [[stage_in]], constant float4& v [[buffer(0)]]) { DepthOut o; o.d = v.x; return o; }
)MSL";

// Anti-aliasing shaders, built only when anti-aliasing is on (a failure here
// turns it off; the utility shaders above stay). Same vertex stage (util_vs).
const char* kAaSource = R"MSL(#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
struct CopyArgs { int2 offset; float scale; uint flags; };
static float gamma_encode(float v) {
  v = saturate(v);
  return v <= 0.0031308f ? v * 12.92f : 1.055f * pow(v, 1.0f / 2.4f) - 0.055f;
}

// ---- MSAA: resolves average the samples, as the console's resolve does;
// depth takes sample 0.
fragment float4 copy_ms_ps(VOut in [[stage_in]], texture2d_ms<float> src [[texture(0)]], constant CopyArgs& a [[buffer(0)]]) {
  uint2 p = uint2(int2(in.pos.xy) + a.offset);
  uint n = src.get_num_samples();
  float4 c = float4(0.0f);
  for (uint i = 0; i < n; i++) c += src.read(p, i);
  c = c / float(n) * a.scale;
  if ((a.flags & 2u) != 0u) c = float4(gamma_encode(c.x), gamma_encode(c.y), gamma_encode(c.z), c.w);
  if ((a.flags & 1u) != 0u) c = c.zyxw;
  return c;
}
fragment float4 copy_depth_ms_ps(VOut in [[stage_in]], depth2d_ms<float> src [[texture(0)]], constant CopyArgs& a [[buffer(0)]]) {
  uint2 p = uint2(int2(in.pos.xy) + a.offset);
  return float4(src.read(p, 0), 0.0f, 0.0f, 1.0f);
}

// ---- post-process: the frame, through a view with the present's swizzle (DisplayView)
static float luma(float3 c) { return dot(c, float3(0.299f, 0.587f, 0.114f)); }

// Screen-space temporal AA: alternate the subpixel sampling diagonal, then
// accumulate the other phase from history. No guest motion vectors are available.
fragment float4 taa_ps(VOut in [[stage_in]], texture2d<float> frame [[texture(0)]],
                       texture2d<float> history [[texture(1)]], constant uint& phase [[buffer(0)]]) {
  constexpr sampler s(filter::linear, address::clamp_to_edge);
  float2 pixel = 1.0f / float2(frame.get_width(), frame.get_height());
  float2 uv = in.pos.xy * pixel;
  float2 offset = float2(0.375f, phase ? 0.375f : -0.375f) * pixel;
  float3 a = frame.sample(s, uv + offset).rgb;
  float3 b = frame.sample(s, uv - offset).rgb;
  float3 center = frame.read(uint2(in.pos.xy)).rgb;
  float3 current = (a + b + 2.0f * center) * 0.25f;
  float3 old = history.read(uint2(in.pos.xy)).rgb;
  float3 diff = abs(old - current);
  float weight = 0.5f * (1.0f - smoothstep(0.03f, 0.15f, max(diff.r, max(diff.g, diff.b))));
  old = clamp(old, min(center, min(a, b)), max(center, max(a, b)));
  return float4(mix(current, old, weight), 1.0f);
}

// ---- FXAA 3.11 (quality): find the edge through the pixel, walk along it
// to both ends, and shift the sample across it by how far the pixel is from
// the nearer end; plus sub-pixel smoothing.
static float fxaa_luma(texture2d<float> t, sampler s, float2 uv) { return luma(t.sample(s, uv).rgb); }
// `origin`: where the frame's corner is on the target (0, or within the screen).
fragment float4 fxaa_ps(VOut in [[stage_in]], texture2d<float> t [[texture(0)]], constant float2& origin [[buffer(0)]]) {
  constexpr sampler s(filter::linear, address::clamp_to_edge);
  float2 rcp = 1.0f / float2(t.get_width(), t.get_height());
  float2 pos = (in.pos.xy - origin) * rcp;
  float4 rgbM = t.sample(s, pos);
  float M = luma(rgbM.rgb);
  float N = fxaa_luma(t, s, pos + float2(0.0f, -rcp.y));
  float S = fxaa_luma(t, s, pos + float2(0.0f, rcp.y));
  float E = fxaa_luma(t, s, pos + float2(rcp.x, 0.0f));
  float W = fxaa_luma(t, s, pos + float2(-rcp.x, 0.0f));
  float maxL = max(max(max(N, S), max(E, W)), M);
  float minL = min(min(min(N, S), min(E, W)), M);
  float range = maxL - minL;
  if (range < max(0.0312f, maxL * 0.125f)) return float4(rgbM.rgb, 1.0f);
  float NW = fxaa_luma(t, s, pos + float2(-rcp.x, -rcp.y));
  float NE = fxaa_luma(t, s, pos + float2(rcp.x, -rcp.y));
  float SW = fxaa_luma(t, s, pos + float2(-rcp.x, rcp.y));
  float SE = fxaa_luma(t, s, pos + float2(rcp.x, rcp.y));
  float edgeH = abs(-2.0f * W + NW + SW) + 2.0f * abs(-2.0f * M + N + S) + abs(-2.0f * E + NE + SE);
  float edgeV = abs(-2.0f * N + NW + NE) + 2.0f * abs(-2.0f * M + W + E) + abs(-2.0f * S + SW + SE);
  bool horz = edgeH >= edgeV;
  float subA = (2.0f * (N + S + E + W) + (NW + NE + SW + SE)) / 12.0f;
  float subB = saturate(abs(subA - M) / range);
  float subC = (-2.0f * subB + 3.0f) * subB * subB;
  float subH = subC * subC * 0.75f;
  float lengthSign = horz ? rcp.y : rcp.x;
  float lumaN = horz ? N : W, lumaS = horz ? S : E;
  float gradN = abs(lumaN - M), gradS = abs(lumaS - M);
  bool pairN = gradN >= gradS;
  if (pairN) lengthSign = -lengthSign;
  float lumaLocalAvg = 0.5f * ((pairN ? lumaN : lumaS) + M);
  float gradient = max(gradN, gradS) * 0.25f;
  float2 posB = pos;
  if (horz) posB.y += lengthSign * 0.5f;
  else posB.x += lengthSign * 0.5f;
  float2 off = horz ? float2(rcp.x, 0.0f) : float2(0.0f, rcp.y);
  float2 posN = posB - off, posP = posB + off;
  float endN = fxaa_luma(t, s, posN) - lumaLocalAvg;
  float endP = fxaa_luma(t, s, posP) - lumaLocalAvg;
  bool doneN = abs(endN) >= gradient, doneP = abs(endP) >= gradient;
  const float steps[10] = {1.5f, 2.0f, 2.0f, 2.0f, 2.0f, 4.0f, 8.0f, 8.0f, 8.0f, 8.0f};
  for (int i = 0; i < 10 && !(doneN && doneP); i++) {
    if (!doneN) {
      posN -= off * steps[i];
      endN = fxaa_luma(t, s, posN) - lumaLocalAvg;
      doneN = abs(endN) >= gradient;
    }
    if (!doneP) {
      posP += off * steps[i];
      endP = fxaa_luma(t, s, posP) - lumaLocalAvg;
      doneP = abs(endP) >= gradient;
    }
  }
  float dstN = horz ? pos.x - posN.x : pos.y - posN.y;
  float dstP = horz ? posP.x - pos.x : posP.y - pos.y;
  bool mBelow = (M - lumaLocalAvg) < 0.0f;
  bool goodN = (endN < 0.0f) != mBelow, goodP = (endP < 0.0f) != mBelow;
  bool nearN = dstN < dstP;
  float dst = min(dstN, dstP);
  float offset = (nearN ? goodN : goodP) ? 0.5f - dst / (dstN + dstP) : 0.0f;
  offset = max(offset, subH);
  if (horz) pos.y += offset * lengthSign;
  else pos.x += offset * lengthSign;
  return float4(t.sample(s, pos).rgb, 1.0f);
}

// ---- SMAA 1x (orthogonal patterns): luma edges with local contrast
// adaptation; for each edge, the distances to both ends and the crossing
// edges there give the silhouette's shape, whose area over the pixel is how
// much it blends with its neighbour across the edge. (The areas are computed
// here rather than read from SMAA's precomputed area texture.)
static float luma_at(texture2d<float> t, int2 q) {
  q = clamp(q, int2(0), int2(int(t.get_width()) - 1, int(t.get_height()) - 1));
  return luma(t.read(uint2(q)).rgb);
}
fragment float4 smaa_edges_ps(VOut in [[stage_in]], texture2d<float> t [[texture(0)]]) {
  int2 p = int2(in.pos.xy);
  float L = luma_at(t, p), Ll = luma_at(t, p + int2(-1, 0)), Lt = luma_at(t, p + int2(0, -1));
  float2 delta = abs(L - float2(Ll, Lt));
  float2 edges = step(float2(0.1f), delta);
  if (edges.x + edges.y == 0.0f) discard_fragment();
  float2 d2 = abs(L - float2(luma_at(t, p + int2(1, 0)), luma_at(t, p + int2(0, 1))));
  float2 d3 = abs(float2(Ll, Lt) - float2(luma_at(t, p + int2(-2, 0)), luma_at(t, p + int2(0, -2))));
  float2 m = max(max(delta, d2), d3);
  edges *= step(float2(max(m.x, m.y)), 2.0f * delta);
  return float4(edges, 0.0f, 0.0f);
}
static float2 edge_at(texture2d<float> e, int2 q) {
  if (q.x < 0 || q.y < 0 || q.x >= int(e.get_width()) || q.y >= int(e.get_height())) return float2(0.0f);
  return e.read(uint2(q)).rg;
}
// Area between the line p1-p2 and the edge (y = 0) over pixel column [x, x+1]:
// (on the pixel's side, y < 0; on its neighbour's side, y > 0).
static float2 line_area(float2 p1, float2 p2, float x) {
  float2 d = p2 - p1;
  float x1 = x, x2 = x + 1.0f;
  if (!((x1 >= p1.x && x1 < p2.x) || (x2 > p1.x && x2 <= p2.x))) return float2(0.0f);
  float y1 = p1.y + d.y * (x1 - p1.x) / d.x, y2 = p1.y + d.y * (x2 - p1.x) / d.x;
  if ((y1 < 0.0f) == (y2 < 0.0f) || abs(y1) < 1e-4f || abs(y2) < 1e-4f) {
    float a = (y1 + y2) * 0.5f;
    return a < 0.0f ? float2(-a, 0.0f) : float2(0.0f, a);
  }
  float xc = -p1.y * d.x / d.y + p1.x;  // where the line crosses the edge: two triangles
  float f = fract(xc);
  float a1 = xc > p1.x ? y1 * f * 0.5f : 0.0f;
  float a2 = xc < p2.x ? y2 * (1.0f - f) * 0.5f : 0.0f;
  float a = abs(a1) > abs(a2) ? a1 : -a2;
  return a < 0.0f ? float2(abs(a1), abs(a2)) : float2(abs(a2), abs(a1));
}
// left/right: pixels to each end; pattern: crossing edges at the ends
// (1 near end on the pixel's side, 4 near end the other side, 2 / 8 far end).
static float2 smaa_area(float left, float right, uint pattern) {
  float d = left + right + 1.0f, h = d * 0.5f;
  const float o1 = 0.5f, o2 = -0.5f;
  switch (pattern) {
    case 1: return left <= right ? line_area(float2(0.0f, o2), float2(h, 0.0f), left) : float2(0.0f);
    case 2: return left >= right ? line_area(float2(h, 0.0f), float2(d, o2), left) : float2(0.0f);
    case 3: return line_area(float2(0.0f, o2), float2(h, 0.0f), left) + line_area(float2(h, 0.0f), float2(d, o2), left);
    case 4: return left <= right ? line_area(float2(0.0f, o1), float2(h, 0.0f), left) : float2(0.0f);
    case 6: case 7: case 14: return line_area(float2(0.0f, o1), float2(d, o2), left);
    case 8: return left >= right ? line_area(float2(h, 0.0f), float2(d, o1), left) : float2(0.0f);
    case 9: case 11: case 13: return line_area(float2(0.0f, o2), float2(d, o1), left);
    case 12: return line_area(float2(0.0f, o1), float2(h, 0.0f), left) + line_area(float2(h, 0.0f), float2(d, o1), left);
    default: return float2(0.0f);  // no ends, or crossings on both sides of one end
  }
}
fragment float4 smaa_weights_ps(VOut in [[stage_in]], texture2d<float> e [[texture(0)]]) {
  const int kMax = 32;
  int2 p = int2(in.pos.xy);
  float2 ed = e.read(uint2(p)).rg;
  float4 w = float4(0.0f);
  if (ed.y > 0.0f) {  // edge along the pixel's top: blends with the pixel above
    int l = 0, r = 0;
    while (l < kMax && edge_at(e, p + int2(-l - 1, 0)).y > 0.0f) l++;
    while (r < kMax && edge_at(e, p + int2(r + 1, 0)).y > 0.0f) r++;
    uint pat = 0u;
    if (edge_at(e, p + int2(-l, 0)).x > 0.0f) pat |= 1u;
    if (edge_at(e, p + int2(-l, -1)).x > 0.0f) pat |= 4u;
    if (edge_at(e, p + int2(r + 1, 0)).x > 0.0f) pat |= 2u;
    if (edge_at(e, p + int2(r + 1, -1)).x > 0.0f) pat |= 8u;
    w.xy = smaa_area(float(l), float(r), pat);
  }
  if (ed.x > 0.0f) {  // edge along the pixel's left side: blends with the pixel to the left
    int u = 0, dn = 0;
    while (u < kMax && edge_at(e, p + int2(0, -u - 1)).x > 0.0f) u++;
    while (dn < kMax && edge_at(e, p + int2(0, dn + 1)).x > 0.0f) dn++;
    uint pat = 0u;
    if (edge_at(e, p + int2(0, -u)).y > 0.0f) pat |= 1u;
    if (edge_at(e, p + int2(-1, -u)).y > 0.0f) pat |= 4u;
    if (edge_at(e, p + int2(0, dn + 1)).y > 0.0f) pat |= 2u;
    if (edge_at(e, p + int2(-1, dn + 1)).y > 0.0f) pat |= 8u;
    w.zw = smaa_area(float(u), float(dn), pat);
  }
  return w;
}
static float4 weight_at(texture2d<float> w, int2 q) {
  if (q.x < 0 || q.y < 0 || q.x >= int(w.get_width()) || q.y >= int(w.get_height())) return float4(0.0f);
  return w.read(uint2(q));
}
fragment float4 smaa_blend_ps(VOut in [[stage_in]], texture2d<float> c [[texture(0)]], texture2d<float> w [[texture(1)]]) {
  constexpr sampler s(filter::linear, address::clamp_to_edge);
  int2 p = int2(in.pos.xy);
  float4 here = weight_at(w, p);
  // x: towards the right, y: down, z: left, w: up
  float4 a = float4(weight_at(w, p + int2(1, 0)).w, weight_at(w, p + int2(0, 1)).y, here.z, here.x);
  if (dot(a, float4(1.0f)) < 1e-5f) return float4(c.read(uint2(p)).rgb, 1.0f);
  float2 rcp = 1.0f / float2(c.get_width(), c.get_height());
  float2 uv = in.pos.xy * rcp;
  bool horz = max(a.x, a.z) > max(a.y, a.w);
  float2 offA = horz ? float2(a.x, 0.0f) : float2(0.0f, a.y);
  float2 offB = horz ? float2(-a.z, 0.0f) : float2(0.0f, -a.w);
  float2 bw = horz ? a.xz : a.yw;
  bw /= bw.x + bw.y;
  float3 col = bw.x * c.sample(s, uv + offA * rcp).rgb + bw.y * c.sample(s, uv + offB * rcp).rgb;
  return float4(col, 1.0f);
}
)MSL";

struct RenderTarget {
  id<MTLTexture> tex;
  uint32_t baseTile = 0, pitch = 0, format = 0;
  bool depth = false;
  uint32_t width = 0, height = 0;  // in guest pixels (the texture is that times the resolution scale)
  uint32_t msaa = 0;  // RB_SURFACE_INFO's sample count when last drawn to (sets its EDRAM tile size)
  uint32_t samples = 1;  // the texture's: anti-aliasing (MSAA)
  // A clear not done yet: its own, or a depth clear of another target over the
  // same EDRAM tiles. Done when this target is next used (edram_targets.h).
  OwedClear owed;
};

struct ResolveEntry {
  id<MTLTexture> tex;
  uint32_t width = 0, height = 0, format = 0;
  DrawnSize size = DrawnSize::kPicture;  // what its size goes by (SizeClass)
  bool swapped = false;  // handed over: red and blue as drawn, not as in memory (SwapRedBlue)
  uint64_t memHash = 0, checkedFrame = 0;  // (width, height: guest pixels; tex: at the resolution scale)
  TextureFetch memProbe{};  // describes the resolved range for memHash
  uint64_t version = 0;     // bumped by every resolve into it
  uint64_t watchSeq = 0;    // write watch: memProbe's memory unwritten since (0: not watched)
  std::unordered_map<uint64_t, id<MTLTexture>> views;  // (swizzle, size) -> view or copy
  // Immutable crops of tex at this version. Always mip/slice 0, origin (0,0),
  // single sample, same format; only the scaled extent varies within the entry.
  std::unordered_map<uint64_t, id<MTLTexture>> rawCrops;
};

struct TexEntry {
  id<MTLTexture> tex;
  uint64_t contentHash = 0, checkedFrame = 0, lastUsed = 0;
  uint64_t watchSeq = 0;  // write watch: the texture's memory unwritten since (0: not watched)
};

// A guest index buffer converted for Metal (index_convert.h), kept while the
// write watch says its memory is unwritten.
struct IndexEntry {
  id<MTLBuffer> buf;
  uint32_t offset = 0;
  uint64_t watchSeq = 0;
  uint32_t rewrites = 0;  // times its memory had been written since
  bool restart = false;   // holds an all-ones index: not drawn with indices
};

// A cube map: six faces, each from a resolve (the race's live environment
// map: six render-to-texture copies a face apart) or from guest memory.
struct CubeEntry {
  id<MTLTexture> tex, view;  // the faces, and the view with the fetch's swizzle that shaders sample
  uint64_t face[6] = {};  // per face: resolve version or memory content hash it holds
  uint64_t checkedFrame = 0, checkedGen = 0, lastUsed = 0;
};

// The shadow maps drawn straight into their places. The game draws three maps, one after another, on one
// EDRAM surface, and copies each into its part of one 3072x1024 texture. Once two frames in a row did
// that the same way, the next frame draws them all into a new texture of that size, in one pass, and that
// texture becomes the copies' destination: no copies. The old one is the spare for the next frame. If the
// game does anything else, what was drawn is copied to where it would have been, and it is done as before.
struct ShadowPlan {
  struct Part {
    uint32_t base = 0, col = 0, row = 0;  // the copy's destination, and where that is in the texture
    bool operator==(const Part& o) const { return base == o.base && col == o.col && row == o.row; }
  };
  struct Shape {
    uint32_t key = 0, destWidth = 0, destHeight = 0, format = 0;  // the texture
    uint32_t width = 0, height = 0, tile = 0, pitch = 0;          // each map, and its surface
    bool operator==(const Shape& o) const { return !memcmp(this, &o, sizeof o); }
  };
  bool able = false;  // the GPU gives shaders a depth texture as it gives them the copies (TestDepthReads)
  bool between = false;  // also where it is read between texels (a linear filter)
  bool on = false;    // the next frame's maps go into place
  Shape shape, seenShape;
  std::vector<Part> parts, seen, before;  // the plan's; this frame's copies; the last frame's
  bool seenOdd = false;                   // this frame had one that doesn't fit the others
  uint32_t draws = 0;                     // into the surface since its last copy
  uint32_t breaks = 0, steady = 0;        // times given up; frames in place since (after 600 it starts from 0)
  id<MTLTexture> next = nil;  // drawn into
  // The frame at hand
  bool begun = false;     // a pass has been made on `next` (cleared as it began, to `clear`)
  bool drawing = false;   // a map is being drawn: parts[at]
  bool owesClear = false;  // and its surface was to be cleared first, to `mapClear`
  uint32_t at = 0;
  RenderTarget* target = nullptr;
  float clear = 1, mapClear = 1;
  uint32_t stencil = 0, mapStencil = 0;
  bool last = false;  // the pass that ends now was the last: nothing reads its stencil again
};
// What runtime/watch.h gives ShadowCull.
struct WriteWatch {
  static uint64_t Seq() { return rt::WatchSeq(); }
  static bool Protect(uint32_t a, uint32_t bytes) { return rt::WatchProtect(a, bytes); }
  static bool Unchanged(uint32_t a, uint32_t bytes, uint64_t seq) { return rt::WatchUnchanged(a, bytes, seq); }
};

struct PixelVariant {
  id<MTLFunction> fn;
  std::vector<MslTexture> textures;
  bool failed = false;
  ConstUse use;  // constants it reads (MslShader)
};

struct VsInfo {
  id<MTLFunction> fn;
  id<MTLFunction> fnPoints;  // compiled on first use by a point list
  MslShader msl;
  std::vector<MslTexture> textures;
};

// PipelineDesc is in pipeline_record.h.
MslPixelOptions Options(const PipelineDesc& p) {
  MslPixelOptions o;
  o.interpolatorMask = p.interpolatorMask;
  o.colorMask = p.colorMask;
  o.depthWrite = p.depthWrite & kPixelDepthWrite;
  o.alphaTest = p.depthWrite & kPixelAlphaTest;
  o.paramGenReg = p.paramGenReg;
  return o;
}
uint64_t KeyOf(const PipelineDesc& p) { return Fnv(&p, sizeof p); }
constexpr size_t kPipelineDescV1Size = 88;  // (version 1 records: no samples, alphaToCoverage)

uint32_t PixelBits(const MslPixelOptions& o) { return (o.depthWrite ? kPixelDepthWrite : 0) | (o.alphaTest ? kPixelAlphaTest : 0); }
uint64_t PixelKey(uint64_t psHash, const MslPixelOptions& o) {
  return Mix(Mix(Mix(Mix(psHash, o.interpolatorMask), o.colorMask), PixelBits(o)), o.paramGenReg);
}
uint64_t PointsKey(uint64_t vsHash) { return Mix(vsHash, 0x504F494E54ull); }

// Shaders and pipelines outlive a renderer: the prebuild fills them before
// the game starts, and a later session in the same run reuses them. Touched
// by one thread at a time (the prebuild, then the GPU thread).
struct PipelineStore {
  std::unordered_map<uint64_t, id<MTLFunction>> functions;
  std::unordered_map<uint64_t, VsInfo> vsInfo;
  std::unordered_map<uint64_t, PixelVariant> psInfo;
  std::unordered_map<uint64_t, id<MTLRenderPipelineState>> pipelines;
  // pipelines.bin, appended to as the game makes new pipelines
  FILE* record = nullptr;
  std::unordered_set<uint64_t> recordedShaders, recordedPipelines;
};
PipelineStore& Store() {
  static PipelineStore* s = new PipelineStore;
  return *s;
}

id<MTLFunction> CompileMsl(id<MTLDevice> dev, const MslShader& m, bool points, uint64_t key, const char* what,
                           double* ms) {
  NSError* err = nil;
  MTLCompileOptions* opt = [MTLCompileOptions new];
  opt.fastMathEnabled = NO;
  // Pixel shaders may reorder and join their arithmetic (0.1.3-20). Infinities and NaNs are still kept, which the
  // generated code tests for ("zero times anything is zero", msl.cpp), and so are the precise functions. Vertex
  // shaders stay strict: the same vertex must land on the same spot in every pass. So do the few that write depth.
  if (m.entry == "xe_ps" && m.source.find("[[depth(") == std::string::npos) {
    if (@available(iOS 18.0, *)) {
      opt.mathMode = MTLMathModeRelaxed;
      opt.mathFloatingPointFunctions = MTLMathFloatingPointFunctionsPrecise;
    }
  }
  if (points) opt.preprocessorMacros = @{@"XE_POINTS" : @1};
  auto t0 = std::chrono::steady_clock::now();
  id<MTLLibrary> lib = [dev newLibraryWithSource:@(m.source.c_str()) options:opt error:&err];
  id<MTLFunction> fn = lib ? [lib newFunctionWithName:@(m.entry.c_str())] : nil;
  if (ms) *ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  if (!fn) {
    PS_LOG("metal", "%s %016llX failed to compile: %s", what, (unsigned long long)key,
           err ? err.localizedDescription.UTF8String : "no function");
    // The source goes to the log once so it can be fixed on the desktop.
    static std::atomic<int> dumped{0};
    if (dumped++ < 3) PS_LOG("metal", "source:\n%s", m.source.c_str());
  }
  return fn;
}

MTLRenderPipelineDescriptor* PipelineDescriptor(const PipelineDesc& p, id<MTLFunction> vs, id<MTLFunction> ps) {
  MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
  d.vertexFunction = vs;
  d.fragmentFunction = ps;
  for (uint32_t i = 0; i < 4; i++) {
    if (p.colorFormat[i] == MTLPixelFormatInvalid) continue;
    MTLRenderPipelineColorAttachmentDescriptor* a = d.colorAttachments[i];
    a.pixelFormat = MTLPixelFormat(p.colorFormat[i]);
    uint32_t m = p.writeMask[i];
    a.writeMask = ((m & 1) ? MTLColorWriteMaskRed : 0) | ((m & 2) ? MTLColorWriteMaskGreen : 0) |
                  ((m & 4) ? MTLColorWriteMaskBlue : 0) | ((m & 8) ? MTLColorWriteMaskAlpha : 0);
    uint32_t b = p.blend[i];
    bool on = b != 0x00010001;
    a.blendingEnabled = on;
    if (on) {
      a.sourceRGBBlendFactor = BlendFactor(b & 0x1F);
      a.rgbBlendOperation = BlendOp((b >> 5) & 7);
      a.destinationRGBBlendFactor = BlendFactor((b >> 8) & 0x1F);
      a.sourceAlphaBlendFactor = BlendFactor((b >> 16) & 0x1F);
      a.alphaBlendOperation = BlendOp((b >> 21) & 7);
      a.destinationAlphaBlendFactor = BlendFactor((b >> 24) & 0x1F);
    }
  }
  if (p.depth) {
    d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
    d.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
  }
  d.rasterSampleCount = std::max(1u, p.samples);
  d.alphaToCoverageEnabled = p.samples > 1 && p.alphaToCoverage;
  d.inputPrimitiveTopology = p.topology == 1   ? MTLPrimitiveTopologyClassPoint
                             : p.topology == 2 ? MTLPrimitiveTopologyClassLine
                                               : MTLPrimitiveTopologyClassTriangle;
  return d;
}

// ---- pipelines.bin (pipeline_record.h): written as the game makes each new
// pipeline, so nothing is lost when the app is closed.

void RecordShader(PipelineStore& st, const Shader& s) {
  if (!st.recordedShaders.insert(s.hash).second) return;
  uint8_t tag = 'S';
  uint32_t stage = uint32_t(s.stage), n = s.codeDwords;
  fwrite(&tag, 1, 1, st.record);
  fwrite(&s.hash, 8, 1, st.record);
  fwrite(&stage, 4, 1, st.record);
  fwrite(&n, 4, 1, st.record);
  fwrite(s.dwords.data(), 4, n, st.record);
}

void RecordPipeline(const PipelineDesc& p, const Shader& vs, const Shader& ps) {
  PipelineStore& st = Store();
  if (!st.record || !st.recordedPipelines.insert(KeyOf(p)).second) return;
  RecordShader(st, vs);
  if (p.ps) RecordShader(st, ps);
  uint8_t tag = 'P';
  fwrite(&tag, 1, 1, st.record);
  fwrite(&p, sizeof p, 1, st.record);
  fflush(st.record);
}

// Reads the records; returns the bytes that hold whole records (a record cut
// short by the app being closed mid-write is dropped).
size_t ReadRecord(const std::string& path, std::unordered_map<uint64_t, Shader>& shaders, std::vector<PipelineDesc>& pipes,
                  bool* upgrade) {
  *upgrade = false;
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return 0;
  char magic[4];
  uint32_t version = 0;
  size_t good = 0;
  if (fread(magic, 1, 4, f) == 4 && !memcmp(magic, "PSPL", 4) && fread(&version, 4, 1, f) == 1 &&
      version >= 1 && version <= kRecordVersion) {
    if (version != kRecordVersion) *upgrade = true;
    good = 8;
    std::unordered_set<uint64_t> seen;
    for (;;) {
      uint8_t tag;
      if (fread(&tag, 1, 1, f) != 1) break;
      if (tag == 'S') {
        uint64_t hash;
        uint32_t stage, n;
        if (fread(&hash, 8, 1, f) != 1 || fread(&stage, 4, 1, f) != 1 || fread(&n, 4, 1, f) != 1 || n > 0x10000) break;
        std::vector<uint32_t> dw(n);
        if (fread(dw.data(), 4, n, f) != n) break;
        Shader s;
        DecodeShader(s, ShaderStage(stage & 1), dw.data(), n);
        // (versions 1-2: n held the padding, 3 to 5 zeros past the code)
        for (uint32_t pad = 3; s.hash != hash && version < 3 && pad <= 5 && pad < n; pad++)
          DecodeShader(s, ShaderStage(stage & 1), dw.data(), n - pad);
        if (s.hash == hash) shaders[hash] = std::move(s);  // (else decoded differently now: dropped)
      } else if (tag == 'P') {
        PipelineDesc p;  // (a version 1 record leaves samples 1, no alpha to coverage)
        if (fread(&p, version == 1 ? kPipelineDescV1Size : sizeof p, 1, f) != 1) break;  // (2-3: same layout)
        if (seen.insert(KeyOf(p)).second) pipes.push_back(p);
      } else {
        break;
      }
      good = size_t(ftell(f));
    }
  }
  fclose(f);
  return good;
}

class MetalRenderer final : public Renderer {
 public:
  MetalRenderer(const Memory& mem, CAMetalLayer* layer, const MetalOptions& o)
      : mem_(mem), layer_(layer), scale_(o.resolutionScale > 0 ? o.resolutionScale : 1.f),
        widthFactor_(std::clamp(o.widthFactor, 1.f, 2.f)), scaleX_(scale_ * widthFactor_), fx_(o.metalFx),
        outScale_(o.outputScale), outScaleX_(outScale_ * widthFactor_), aa_(UsedAa(o.aa)),
        aniso_(std::clamp(o.anisotropy, 1u, 16u)), extendMips_(o.extendMipmaps) {
    if (o.shadowScale > 0) shadowScale_ = o.shadowScale;
    if (o.reflectionScale > 0) reflectionScale_ = o.reflectionScale;
    dev_ = layer.device ?: MTLCreateSystemDefaultDevice();
    layer_.device = dev_;
    layer_.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer_.framebufferOnly = YES;
    layer_.maximumDrawableCount = 3;  // (one on screen, up to two waiting for their slots)
    pacer_.SetOptions({o.frameBuffer, o.frameBuffer && o.tripleBuffer, o.holdLate});
    PS_LOG("metal", "frame buffer %s, triple buffering %s, hold frames when late %s", o.frameBuffer ? "on" : "off",
           o.frameBuffer && o.tripleBuffer ? "on" : "off", o.holdLate ? "on" : "off");
    queue_ = [dev_ newCommandQueue];
    g_fxFailed = false;
    g_liveUpscaling = 0;
    g_liveMips = 0;
    g_liveShadow = g_liveReflection = 0;
    g_liveLookSet = false;
    PS_LOG("metal", "extended mipmaps %s", extendMips_ ? "on" : "off");
    LogSizes();
    bc_ = NO;
    if (@available(iOS 16.4, *)) bc_ = dev_.supportsBCTextureCompression;
    NSUInteger maxBuf = dev_.maxBufferLength;
    uint8_t* phys = mem_.Phys(0);
    if (maxBuf >= kPhysSize) {
      Window w;
      w.base = 0;
      w.buf = [dev_ newBufferWithBytesNoCopy:phys length:kPhysSize options:MTLResourceStorageModeShared deallocator:nil];
      windows_.push_back(w);
    } else {
      // Overlapping windows of half the maximum size.
      uint32_t size = 1u << 20;
      while (uint64_t(size) * 2 <= maxBuf && size * 2 <= kPhysSize) size *= 2;
      for (uint32_t base = 0; base + size <= kPhysSize; base += size / 2) {
        Window w;
        w.base = base;
        w.size = size;
        w.buf = [dev_ newBufferWithBytesNoCopy:phys + base length:size options:MTLResourceStorageModeShared deallocator:nil];
        windows_.push_back(w);
      }
    }
    for (auto& u : upload_) u = [dev_ newBufferWithLength:kUploadSize options:MTLResourceStorageModeShared];
    NSError* err = nil;
    MTLCompileOptions* opt = [MTLCompileOptions new];
    util_ = [dev_ newLibraryWithSource:@(kUtilitySource) options:opt error:&err];
    if (!util_) PS_LOG("metal", "utility shaders failed: %s", err.localizedDescription.UTF8String);
    if (aa_ != AntiAliasing::kOff && aa_ != AntiAliasing::kBilinear) {
      err = nil;
      aaLib_ = [dev_ newLibraryWithSource:@(kAaSource) options:opt error:&err];
      if (!aaLib_) {
        PS_LOG("metal", "anti-aliasing shaders failed, anti-aliasing off: %s", err.localizedDescription.UTF8String);
        aa_ = AntiAliasing::kOff;
      }
    }
    SetUpLook(o);
    if (getenv("PS_GPU_DIAGNOSTICS")) {
      err = nil;
      MTLCompileOptions* po = [MTLCompileOptions new];
      po.fastMathEnabled = NO;
      id<MTLLibrary> lib = [dev_ newLibraryWithSource:@(kProbeSource) options:po error:&err];
      id<MTLFunction> fn = [lib newFunctionWithName:@"clock_probe"];
      if (fn) probePipe_ = [dev_ newComputePipelineStateWithFunction:fn error:&err];
      if (!probePipe_) PS_LOG("metal", "clock probe unavailable: %s", err ? err.localizedDescription.UTF8String : "no function");
      probeOut_ = [dev_ newBufferWithLength:64 * sizeof(float) options:MTLResourceStorageModePrivate];
    }
    SetUpPassTimes();
    ms2_ = [dev_ supportsTextureSampleCount:2];
    ms4_ = [dev_ supportsTextureSampleCount:4];
    PS_LOG("metal", "device %s, max buffer %llu MiB (%zu memory window%s), BC textures %s, resolution scale %.3gx "
           "(%.4gx across; 1280x720 draws at %dx%d), anti-aliasing %s (MSAA 2x %s, 4x %s), anisotropic filtering %ux",
           dev_.name.UTF8String, (unsigned long long)(maxBuf >> 20), windows_.size(), windows_.size() == 1 ? "" : "s",
           bc_ ? "yes" : "no", scale_, scaleX_, SX(1280), SY(720), kAaNames[uint32_t(aa_)], ms2_ ? "yes" : "no",
           ms4_ ? "yes" : "no", aniso_);
    for (auto& w : windows_)
      if (!w.buf) PS_LOG("metal", "could not wrap guest memory at +%08X", w.base);
    NewCommandBuffer();
    TestDepthReads();
  }

  // ------------------------------------------------------------ interface
  void Draw(const DrawCall& d) override {
    if (depthCopyHeld_) ReleaseDepthCopy(d.regs);
    regs_ = d.regs;
    NextCommand();
    uint32_t mode = (*regs_)[RB_MODECONTROL] & 7;
    if (mode == 6) {
      // (the picture is copied away: its light is due, if nothing was laid over it so far)
      if (night_.found && ((*regs_)[RB_COPY_CONTROL] & 7) < 4 && night::Moment::View(*regs_) && !night_.when.Lit()) NightLight(nullptr);
      Resolve();
      return;
    }
    if (mode != 4 && mode != 5) return;
    if (!d.vs || !d.ps || d.vs->dwords.empty() || d.ps->dwords.empty()) return;
    DrawPrimitives(d, mode == 5);
  }

  // Commits the command buffer, counting its GPU time; waits for it (and the
  // wait) when asked. Its completion releases the signals waiting for it.
  void Commit(bool wait) {
    uint64_t n = ++submitted_;
    std::shared_ptr<SignalQueue> sq = signals_;
    [cmd_ addCompletedHandler:^(id<MTLCommandBuffer> cb) {
      AddGpuBusy(cb.GPUStartTime, cb.GPUEndTime);
      sq->Complete(n);
    }];
    g_work.commits++;
    if (measuring_) measuredCbs_.push_back(cmd_);
    [cmd_ commit];
    last_ = cmd_;
    if (wait) WaitLast();
  }
  void CommitAndWait() { Commit(true); }

  // Committed work still running on the GPU.
  bool InFlight() const { return last_ && last_.status < MTLCommandBufferStatusCompleted; }
  // Waits for every committed command buffer (one queue: the last one), and
  // runs the signals they held (completion handlers may come later).
  void WaitLast() {
    if (!last_) return;
    auto t0 = std::chrono::steady_clock::now();
    [last_ waitUntilCompleted];
    g_gpuWaitUs += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
    signals_->Complete(submitted_);
  }

  void WaitIdle() override {
    ReleaseDepthCopy();
    // The queue runs in order: once this buffer completes, all earlier ones have.
    EndEncoder();
    CommitAndWait();
    NewCommandBuffer();
  }

  // Once a second, while nothing is queued or running: the clock probe.
  void Idle() override {
    if (!probePipe_ || encoder_ || dirty_ || InFlight()) return;
    auto now = std::chrono::steady_clock::now();
    if (now - lastProbe_ < std::chrono::seconds(1)) return;
    lastProbe_ = now;
    id<MTLCommandBuffer> cb = [queue_ commandBuffer];
    id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
    [e setComputePipelineState:probePipe_];
    [e setBuffer:probeOut_ offset:0 atIndex:0];
    uint32_t n = 20000;
    [e setBytes:&n length:sizeof n atIndex:1];
    [e dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    [e endEncoding];
    [cb addCompletedHandler:^(id<MTLCommandBuffer> c) {
      double t = c.GPUEndTime - c.GPUStartTime;
      if (t > 0) {
        g_work.probeNs += uint64_t(t * 1e9);
        g_work.probes++;
      }
    }];
    [cb commit];
  }

  // Everything queued has finished on the GPU (and every signal has landed)
  // when this returns.
  void Sync() override {
    ReleaseDepthCopy();
    if (encoder_ || dirty_) {
      g_work.syncs++;
      EndEncoder();
      CommitAndWait();
      NewCommandBuffer();
    } else if (last_) {
      WaitLast();
      if (!encoder_ && !dirty_) {
        uploadPos_ = 0;  // nothing in flight reads the arena now
        for (auto& c : const_) c.Drop();
      }
    }
  }

  // The work queued so far goes to the GPU without waiting; `store` runs when
  // it has completed. (The command processor reads on meanwhile, as the
  // console's does: the game waits for its fences itself.)
  bool Signal(std::function<void()> store, bool urgent) override {
    PhaseTimer pt(kPhaseSignals);
    ReleaseDepthCopy();
    g_work.signals++;
    if (HoldsFence(encoder_ && !needPassRestart_, InFlight(), urgent)) {
      held_.push_back(std::move(store));
      g_work.heldSignals++;
      return true;
    }
    EndEncoder();  // (lets the held ones go first)
    if (dirty_) {
      Commit(false);
      NewCommandBuffer(false);  // (the arena's data is still being read)
    }
    Land(std::move(store));
    return false;
  }

  void Flush() override {
    if (!held_.empty()) EndEncoder();
  }

  // Occlusion queries. Each pass that draws for one counts in a slot of its own; the count is in the
  // drawn pixels' samples, so it is scaled to the guest's.
  void BeginSampleCount() override {
    if (!countBuf_) {  // (the first: passes have the buffer from here on)
      countBuf_ = [dev_ newBufferWithLength:kCountSlots * 8 options:MTLResourceStorageModeShared];
      needPassRestart_ = true;
    }
    counting_ = countBuf_ != nil;
    counts_.clear();
    countPass_ = 0;
  }
  std::function<uint32_t()> EndSampleCount() override {
    if (encoder_ && counting_ && countPass_ == passSerial_)
      [encoder_ setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
    if (!countBuf_) return [] { return 1000u; };
    counting_ = false;
    countPass_ = 0;
    return [counts = std::exchange(counts_, {}), buf = countBuf_] {
      double n = 0;
      for (const CountSlot& c : counts) n += double(static_cast<const uint64_t*>(buf.contents)[c.slot]) * c.scale;
      return uint32_t(std::min(std::lround(n), 0x7FFFFFFFl));
    };
  }
  void CountDraw(uint32_t guestMsaa, uint32_t samples) {
    if (!counting_ || countPass_ == passSerial_) return;
    countPass_ = passSerial_;
    const uint32_t slot = countNext_++ % kCountSlots;
    counts_.push_back({slot, double(1u << std::min(guestMsaa, 2u)) / (double(samples) * scaleX_ * scale_)});
    [encoder_ setVisibilityResultMode:MTLVisibilityResultModeCounting offset:slot * 8];
  }

  // Runs `store` once everything committed so far has completed.
  void Land(std::function<void()> store) {
    std::lock_guard<std::mutex> l(signals_->mu);
    if (signals_->completed >= submitted_ && signals_->pending.empty()) store();  // nothing before it is running
    else signals_->pending.emplace_back(submitted_, std::move(store));
  }

  void Swap(const SwapInfo& s) override {
    PhaseTimer pt(kPhaseSwap);
    ReleaseDepthCopy();
    ShadowFrameEnds();
    NightFrameEnds();
    EndEncoder();
    NextCommand();
    ApplyLiveSettings();
    frame_++;
    texGen_++;
    g_work.alreadyBoundCacheHits.fetch_add(frameAlreadyBoundHits_, std::memory_order_relaxed);
    frameAlreadyBoundHits_ = 0;
    g_work.cropBlitsAvoided.fetch_add(frameCropBlitsAvoided_, std::memory_order_relaxed);
    frameCropBlitsAvoided_ = 0;
    id<MTLTexture> src = nil;
    uint32_t swizzle = 0x688;  // zyxw: frontbuffers are BGRA
    TextureFetch f = s.fetch;
    if (f.type() == 2) swizzle = f.swizzle();
    auto it = resolves_.find(s.frontbuffer & 0x1FFFF000u);
    if (it != resolves_.end()) {
      src = it->second.tex;
      if (it->second.swapped) swizzle = SwapRedBlue(swizzle);
    }
    if (!src && f.type() == 2) {
      TextureFetch raw = f;
      raw.d[3] = (raw.d[3] & ~(0xFFFu << 1)) | (0x688u << 1);  // swizzle applied when presenting
      src = GetTexture(raw);
    }
    // The frame's own work first; the post-process and present in a command
    // buffer of their own, queued right behind it. Their GPU time is the same
    // work every frame, so it shows whether the GPU itself gets slower.
    Commit(false);
    NewCommandBuffer(false);
    id<MTLCommandBuffer> own = last_;
    [cmd_ addCompletedHandler:^(id<MTLCommandBuffer> cb) {
      double t = cb.GPUEndTime - cb.GPUStartTime;
      if (t > 0) g_work.presentUs += uint64_t(t * 1e6);
      // (of it, while the frame's own work was still running)
      double both = std::min(own.GPUEndTime, cb.GPUEndTime) - cb.GPUStartTime;
      if (both > 0) g_work.presentBesideUs += uint64_t(both * 1e6);
    }];
    id<CAMetalDrawable> drawable = nil;
    if (src && util_) {
      PhaseTimer dt(kPhaseDrawable);
      drawable = [layer_ nextDrawable];
    }
    if (drawable) {
      double dw = drawable.texture.width, dh = drawable.texture.height;
      double sw = s.width ? s.width : src.width, sh = s.height ? s.height : src.height;
      double scale = std::min(dw / sw, dh / sh);
      double vw = sw * scale, vh = sh * scale;
      // Aspect Ratio "fill": the game drew this frame squeezed to the screen's
      // shape (runtime/aspect.h): stretch it back out across the screen.
      if (s.fill) vw = std::min(dw, vw * (dw / dh) / (sw / sh));
      MTLViewport view = {(dw - vw) / 2, (dh - vh) / 2, vw, vh, 0, 1};
      const bool drawn = it != resolves_.end() && src == it->second.tex;  // by the GPU, at the resolution scale
      bool direct = false;  // FXAA straight to the screen: the frame goes there pixel for pixel
      if (aaLib_ && (aa_ == AntiAliasing::kFxaa || aa_ == AntiAliasing::kSmaa || aa_ == AntiAliasing::kTaa)) {
        if (id<MTLTexture> shown = DisplayView(src, swizzle)) {
          const double ox = std::round(view.originX), oy = std::round(view.originY);
          direct = !fx_ && !lookLib_ && aa_ == AntiAliasing::kFxaa && std::abs(vw - double(src.width)) < 0.01 && std::abs(vh - double(src.height)) < 0.01 &&
                   std::abs(view.originX - ox) < 0.01 && std::abs(view.originY - oy) < 0.01;
          if (direct) view = {ox, oy, double(src.width), double(src.height), 0, 1};
          src = direct ? shown : PostProcess(shown);
          swizzle = 0x88;  // (applied)
        }
      }
      if (lookLib_)
        if (id<MTLTexture> shown = ApplyLook(src, swizzle, float(vw / vh), s.seconds)) {
          src = shown;
          swizzle = 0x88;
        }
      // (after anti-aliasing: the scaler sharpens edges, it doesn't smooth them.
      // Only frames the GPU drew. Without FXAA or SMAA, red and blue are still in
      // their stored order; the present pass puts them right)
      if (fx_ && drawn) src = Upscale(src, it->second.width, it->second.height);
      MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
      rp.colorAttachments[0].texture = drawable.texture;
      rp.colorAttachments[0].loadAction = MTLLoadActionClear;
      rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
      rp.colorAttachments[0].storeAction = MTLStoreActionStore;
      MeasurePass(rp, "present");
      id<MTLRenderCommandEncoder> e = [cmd_ renderCommandEncoderWithDescriptor:rp];
      const char* presentShader = direct ? "fxaa_ps" : aa_ == AntiAliasing::kBilinear ? "bilinear_ps" : "present_ps";
      [e setRenderPipelineState:UtilityPipeline(presentShader, MTLPixelFormatBGRA8Unorm, MTLPixelFormatInvalid)];
      [e setViewport:view];
      struct { uint32_t swizzle, pad[3]; } args = {swizzle, {0, 0, 0}};
      const float origin[2] = {float(view.originX), float(view.originY)};
      if (direct) [e setFragmentBytes:origin length:sizeof origin atIndex:0];
      else [e setFragmentBytes:&args length:sizeof args atIndex:0];
      [e setFragmentTexture:src atIndex:0];
      [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [e endEncoding];
      if (g_pictureWanted.load(std::memory_order_acquire)) DrawPicture(src, presentShader, direct, swizzle, vw, vh);
      // When it goes on screen (frame_pacer.h): with Frame Buffer and Hold
      // frames when late off, as soon as it is drawn. (A minimum time on
      // screen, b8, backed up the drawable queue and slowed the menus to ~27 fps.)
      double now = CACurrentMediaTime(), interval = s.seconds > 0 ? s.seconds : 1.0 / 30;
      pacer_.SetDisplay(g_vsync.load(), g_refresh.load());
      double longest = 0, second = 0;
      for (auto& l : g_pace.lags) {
        const double v = l.load();
        if (v > longest) second = longest, longest = v;
        else second = std::max(second, v);
      }
      const double readyLag = pacer_.Timed(interval) ? second : longest;
      FramePacer::Plan plan = pacer_.Next(now, readyLag, interval);
      if (plan.held) g_pace.held++;
      if (plan.late) g_pace.late++;
      if (plan.early) g_pace.early++;
      if (plan.at > 0) [cmd_ presentDrawable:drawable atTime:plan.at];
      else [cmd_ presentDrawable:drawable];
      // (the pacer's guess for the next frame comes from the last 8)
      [cmd_ addCompletedHandler:^(id<MTLCommandBuffer> cb) {
        if (cb.GPUEndTime > 0) g_pace.lags[g_pace.lagPos++ % 8] = std::max(0.0, cb.GPUEndTime - now);
      }];
      double inputAge = s.inputAge;
      [drawable addPresentedHandler:^(id<MTLDrawable> d) {
        double t = d.presentedTime;
        if (t <= 0) return;  // (dropped: never on screen)
        g_pace.latencyUs += uint64_t(std::max(0.0, t - now) * 1e6);
        g_pace.latencyFrames++;
        if (inputAge >= 0) {
          g_pace.inputUs += uint64_t((inputAge + std::max(0.0, t - now)) * 1e6);
          g_pace.inputFrames++;
        }
        // (at most 3.5 ms either way, under half a 120 Hz refresh: with the display link at 48 Hz, half of its 20.8 ms
        // would count a 60 Hz screen's 17 and 33 ms frames as even, and at 80 fps 8 and 17 ms are 4.2 ms off)
        double last = g_pace.lastShown.exchange(t), r = std::min(g_refresh.load(), 0.007);
        if (last <= 0 || t - last > 4 * interval) return;  // (first, or after a pause)
        double d2 = t - last;
        if (d2 > interval + r / 2) g_pace.longer++;
        else if (d2 < interval - r / 2) g_pace.shorter++;
        else g_pace.even++;
      }];
    } else if (frame_ % 300 == 1) {
      PS_LOG("metal", "swap %llu: frontbuffer %08X has no texture yet", (unsigned long long)frame_, s.frontbuffer);
    }
    [cmd_ addCompletedHandler:^(id<MTLCommandBuffer> cb) {
      g_gpuMs = (cb.GPUEndTime - cb.GPUStartTime) * 1000.0;
      g_frames++;
      if (cb.status == MTLCommandBufferStatusError)
        PS_LOG("metal", "command buffer error: %s", cb.error.localizedDescription.UTF8String);
    }];
    // One frame in flight: the GPU draws this frame while the next one is
    // prepared, so a frame takes the longer of the two, not both, and the GPU
    // stays busy. Before that, the frame before this one must be done: the
    // next frame reuses its upload arena.
    Commit(false);
    id<MTLCommandBuffer> thisFrame = cmd_;
    uint64_t thisSeq = submitted_;
    if (measuring_) {
      measuring_ = false;
      measuredFrame_ = frame_;
    }
    if (prevFrame_) {
      auto t0 = std::chrono::steady_clock::now();
      [prevFrame_ waitUntilCompleted];
      g_gpuWaitUs += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
      signals_->Complete(prevSeq_);
    }
    prevFrame_ = thisFrame;
    prevSeq_ = thisSeq;
    arena_ ^= 1;
    if (measuredFrame_ && frame_ > measuredFrame_) LogPassTimes();
    NewCommandBuffer();
    if (passSamples_ && !measuredFrame_ && frame_ % kMeasureEvery == 0) {
      passRecs_.clear();
      measuredCbs_.clear();
      measuring_ = true;
    }
    if (frame_ % 600 == 0) {
      PS_LOG("metal", "frame %llu: %zu pipelines, %zu textures, %zu resolves, %zu render targets, gpu %.2f ms; "
             "draws dropped: %u no shader, %u memory window, %u no pipeline; %u upload wraps",
             (unsigned long long)frame_, pipelines_.size(), textures_.size(), resolves_.size(), rts_.size(),
             g_gpuMs.load(), dropped_[0], dropped_[1], dropped_[2], wraps_);
      dropped_[0] = dropped_[1] = dropped_[2] = wraps_ = 0;
      EvictTextures();
    }
    RenewPool();
  }

  // What Metal hands out autoreleased (encoders, pass descriptors, drawables) is freed with the thread's pool, and
  // the game's gpu thread, which draws all this, has none of its own: until 0.1.1 all of it stayed until the thread
  // ended, ~0.7 MiB a second. One pool a frame, renewed here: nothing autoreleased is used past a frame's end.
  static void RenewPool() {
    static thread_local void* pool = nullptr;
    if (pool) objc_autoreleasePoolPop(pool);
    pool = objc_autoreleasePoolPush();
  }

 private:
  struct Window {
    uint32_t base = 0, size = kPhysSize;
    id<MTLBuffer> buf;
  };

  // The in-game menu's changes, between frames: anti-aliasing (render targets
  // take the new sample count at their next pass, pipelines build as they
  // come), anisotropy (samplers built again), frame pacing.
  void ApplyLiveSettings() {
    if (frame_ % 60 == 0) g_metalBytes = uint64_t(dev_.currentAllocatedSize);
    // (before anti-aliasing: which modes can be used depends on it)
    if (const uint64_t up = g_liveUpscaling.exchange(0)) {
      const uint32_t bits = uint32_t(up);
      float scale;
      memcpy(&scale, &bits, sizeof scale);
      Rescale(scale, (up >> 32) & 1);
    }
    const float shadow = g_liveShadow.exchange(0), reflection = g_liveReflection.exchange(0);
    if ((shadow > 0 && shadow != shadowScale_) || (reflection > 0 && reflection != reflectionScale_)) {
      if (shadow > 0) shadowScale_ = shadow;
      if (reflection > 0) reflectionScale_ = reflection;
      ResizeDrawn();
      LogSizes();
    }
    if (g_liveLookSet.exchange(false)) {
      std::optional<std::pair<std::string, std::string>> want;
      {
        std::lock_guard<std::mutex> l(g_liveLookMu);
        want.swap(g_liveLook);
      }
      if (want && want->first != (lookLib_ ? look_.name : std::string())) {
        ClearLook();
        MetalOptions o;
        o.look = want->first, o.lookTable = want->second;
        SetUpLook(o);
        if (o.look.empty()) PS_LOG("metal", "look off (in game)");
      }
    }
    int32_t aa = g_liveAa.exchange(-1);
    if (aa >= 0 && UsedAa(AntiAliasing(aa)) != aa_) {
      AntiAliasing want = UsedAa(AntiAliasing(aa));
      if (want != AntiAliasing::kOff && want != AntiAliasing::kBilinear && !aaLib_) {
        NSError* err = nil;
        aaLib_ = [dev_ newLibraryWithSource:@(kAaSource) options:[MTLCompileOptions new] error:&err];
        if (!aaLib_) PS_LOG("metal", "anti-aliasing shaders failed: %s", err.localizedDescription.UTF8String);
      }
      if (aaLib_ || want == AntiAliasing::kOff || want == AntiAliasing::kBilinear || want == AntiAliasing::kGame) {
        aa_ = want;
        taaHistory_ = nil;
        post_[4] = nil;
        texGen_++;
        PS_LOG("metal", "anti-aliasing now %s (in game)", kAaNames[uint32_t(aa_)]);
      }
    }
    uint32_t an = g_liveAniso.exchange(0);
    if (an && std::clamp(an, 1u, 16u) != aniso_) {
      aniso_ = std::clamp(an, 1u, 16u);
      samplers_.clear();
      texGen_++;  // (slots look their samplers up again)
      PS_LOG("metal", "anisotropic filtering now %ux (in game)", aniso_);
    }
    if (const uint32_t mips = g_liveMips.exchange(0); mips && (mips == 2) != extendMips_) {
      extendMips_ = mips == 2;
      samplers_.clear();
      for (auto& [key, e] : textures_) {  // (each uploaded again at its next use, with or without the levels)
        e.contentHash = 0;
        e.checkedFrame = ~0ull;
        e.watchSeq = 0;
      }
      texGen_++;
      PS_LOG("metal", "extended mipmaps now %s (in game)", extendMips_ ? "on" : "off");
    }
    uint32_t pc = g_livePacing.exchange(0);
    if (pc) {
      pacer_.SetOptions({bool(pc & 1), bool(pc & 1) && bool(pc & 2), bool(pc & 4)});
      pacer_.Reset();
      PS_LOG("metal", "frame buffer %s, triple buffering %s, hold frames when late %s (in game)", pc & 1 ? "on" : "off",
             (pc & 1) && (pc & 2) ? "on" : "off", pc & 4 ? "on" : "off");
    }
  }

  // MetalFX Upscaling switched, or another target (in game), between frames:
  // from now on drawn at `scale`. Resolves may be read for many frames yet (the
  // reflections, a menu's background), so they go on at the new size. Render
  // targets too; what depth and multisampled ones hold isn't carried over, as
  // in a new target. A clear still owed to one stays owed.
  void Rescale(float scale, bool fx) {
    if (scale <= 0) return;
    fx_ = fx;
    scaler_ = nil;
    scaled_ = nil;
    scalerKey_ = 0;
    g_fxFailed = false;
    const bool resize = scale != scale_;
    if (resize) {
      scale_ = scale;
      scaleX_ = scale * widthFactor_;
      ResizeDrawn();
    }
    PS_LOG("metal", "MetalFX upscaling now %s: 1280x720 draws at %dx%d%s (in game)", fx ? "on" : "off", SX(1280), SY(720),
           resize ? "" : ", as before");
  }
  // Every target and resolve whose size isn't what the scales make it now.
  void ResizeDrawn() {
    ShadowsToColour("their size changes");  // (a depth texture isn't carried over, below)
    auto fit = [&](id<MTLTexture> t, uint32_t width, uint32_t height) {
      const uint32_t w = std::max(SX(width), 1u), h = std::max(SY(height), 1u);
      return t.width == w && t.height == h ? t : Resized(t, w, h);
    };
    for (auto& [key, rt] : rts_)
      if (rt.tex) {
        SizeOf size(drawnSize_, SizeClass(rt.pitch));
        rt.tex = fit(rt.tex, rt.width, rt.height);
      }
    for (auto& [base, e] : resolves_) {
      if (!e.tex) continue;
      SizeOf size(drawnSize_, e.size);
      id<MTLTexture> t = fit(e.tex, e.width, e.height);
      if (t == e.tex) continue;
      e.tex = t;
      e.views.clear();
      e.rawCrops.clear();
    }
    resolveGen_++;  // (cubes take the faces' new size)
    texGen_++;
    dirty_ = true;
  }
  void LogSizes() const {
    PS_LOG("metal", "shadow maps at %.4gx (1024x1024 drawn at %ldx%ld), reflections at %.4gx (256x256 drawn at %ldx%ld)", shadowScale_,
           std::lround(1024 * ScaleX(DrawnSize::kShadow)), std::lround(1024 * ScaleY(DrawnSize::kShadow)), reflectionScale_,
           std::lround(256 * ScaleX(DrawnSize::kReflection)), std::lround(256 * ScaleY(DrawnSize::kReflection)));
  }
  id<MTLTexture> Resized(id<MTLTexture> t, uint32_t w, uint32_t h) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:t.pixelFormat
                                                                                 width:std::max(w, 1u)
                                                                                height:std::max(h, 1u)
                                                                             mipmapped:NO];
    d.textureType = t.textureType;
    d.sampleCount = t.sampleCount;
    d.usage = t.usage;
    d.storageMode = t.storageMode;
    id<MTLTexture> n = [dev_ newTextureWithDescriptor:d];
    const bool depth = t.pixelFormat == MTLPixelFormatDepth32Float_Stencil8;
    if (!depth && t.sampleCount <= 1) {
      const bool f32 = t.pixelFormat == MTLPixelFormatR32Float || t.pixelFormat == MTLPixelFormatRG32Float ||
                       t.pixelFormat == MTLPixelFormatRGBA32Float;
      const float all[2] = {1, 1};
      PostPass(n, f32 ? "resample_near_ps" : "resample_ps", t, nil, all, sizeof all, false);
      return n;
    }
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    if (depth) {
      rp.depthAttachment.texture = n;
      rp.depthAttachment.loadAction = MTLLoadActionClear;
      rp.depthAttachment.clearDepth = 1.0;
      rp.depthAttachment.storeAction = MTLStoreActionStore;
      rp.stencilAttachment.texture = n;
      rp.stencilAttachment.loadAction = MTLLoadActionClear;
      rp.stencilAttachment.storeAction = MTLStoreActionStore;
    } else {
      rp.colorAttachments[0].texture = n;
      rp.colorAttachments[0].loadAction = MTLLoadActionClear;
      rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
      rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    }
    MeasurePass(rp, depth ? "new texture, cleared (depth)" : "new texture, cleared");
    [[cmd_ renderCommandEncoderWithDescriptor:rp] endEncoding];
    return n;
  }

  // A new command buffer; the upload arena starts over unless committed work
  // may still read it (then it carries on: a full arena syncs, see Upload).
  void NewCommandBuffer(bool resetArena = true) {
    cmd_ = [queue_ commandBuffer];
    if (resetArena) {
      uploadPos_ = 0;
      for (auto& c : const_) c.Drop();
    }
    dirty_ = false;
  }

  void EndEncoder(id<MTLTexture> fullyClearedNext = nil) {
    if (encoder_) {
      for (NSUInteger i = 0; i < 4; ++i) {
        if (!passColor_[i]) continue;
        MTLStoreAction action = passColor_[i] == fullyClearedNext ? MTLStoreActionDontCare : MTLStoreActionStore;
        // Its copy comes now (Resolve): averaged into the plan's spare as the pass ends. If the copy also clears all of
        // it, nothing reads the 4x image again, so it isn't stored.
        if (resolveNow_ && int(i) == passResolveIdx_ && action == MTLStoreActionStore)
          action = inPass_.only ? MTLStoreActionMultisampleResolve : MTLStoreActionStoreAndMultisampleResolve;
        [encoder_ setColorStoreAction:action atIndex:i];
      }
      if (passDepth_) {
        MTLStoreAction action = passDepth_ == fullyClearedNext ? MTLStoreActionDontCare : MTLStoreActionStore;
        [encoder_ setDepthStoreAction:action];
        [encoder_ setStencilStoreAction:shadow_.last && passDepth_ == shadow_.next ? MTLStoreActionDontCare : action];
      }
      [encoder_ endEncoding];
    }
    encoder_ = nil;
    curRec_ = -1;
    resolveNow_ = false;
    passResolveIdx_ = -1;
    passResolveSrc_ = passResolveDest_ = nil;
    passReadsDest_ = false;
    for (auto& c : passColor_) c = nil;
    passDepth_ = nil;
    if (held_.empty()) return;
    // The fences that came during the pass: its work goes to the GPU now.
    Commit(false);
    NewCommandBuffer(false);
    heldRound++;
    for (auto& store : std::exchange(held_, {})) Land(std::move(store));
  }

  // ------------------------------------------------------------ in-pass resolves
  void NextCommand() {
    cmdSeq_++;
    if (inPass_.src && cmdSeq_ - inPass_.seq > 1) {  // the copy didn't come: averaged early, the copy (if any) as before
      inPass_ = {};
      g_work.inPassUnused++;
    }
  }
  // At a pass's start: the resolve texture for the 4x target the frame before copied whole as this pass ended. It
  // must cover the whole target (or the rows below the pass would be left out) and be none of its attachments.
  void PlanInPassResolve(MTLRenderPassDescriptor* rp, RenderTarget* const* color, RenderTarget* depth) {
    passResolveIdx_ = -1;
    passResolveSrc_ = passResolveDest_ = nil;
    passReadsDest_ = false;
    for (int i = 0; i < 4; i++) {
      if (!color[i] || color[i]->samples <= 1 || !color[i]->tex) continue;
      for (ResolvePlan& p : plans_) {
        if (p.src != color[i]->tex) continue;
        auto it = resolves_.find(p.destKey);
        id<MTLTexture> d = it != resolves_.end() ? it->second.tex : nil;
        if (!d || d.width != p.src.width || d.height != p.src.height || d.pixelFormat != p.src.pixelFormat ||
            rp.renderTargetWidth < p.src.width || rp.renderTargetHeight < p.src.height)
          break;
        if (!p.spare || p.spare.width != d.width || p.spare.height != d.height || p.spare.pixelFormat != d.pixelFormat) {
          MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:d.pixelFormat
                                                                                       width:d.width
                                                                                      height:d.height
                                                                                   mipmapped:NO];
          td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;  // (as CopyToResolve makes them)
          td.storageMode = MTLStorageModePrivate;
          p.spare = [dev_ newTextureWithDescriptor:td];
        }
        if (!p.spare || p.spare == d) break;
        rp.colorAttachments[i].resolveTexture = p.spare;
        passResolveIdx_ = i;
        passResolveSrc_ = p.src;
        passResolveDest_ = p.spare;
        passResolveKey_ = p.destKey;
        return;
      }
    }
  }
  // Whether the colour copy in *regs_ is the one planned for the open pass: its target, whole, into that destination.
  bool PlannedCopy(uint32_t src, uint32_t pitch, uint32_t rows, uint32_t samples, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    if (!encoder_ || passResolveIdx_ < 0 || passReadsDest_ || passColor_[passResolveIdx_] != passResolveSrc_) return false;
    const RegisterFile& r = *regs_;
    const uint32_t ci = r[src == 0 ? RB_COLOR_INFO : RB_COLOR1_INFO + src - 1], info = r[RB_COPY_DEST_INFO];
    const uint32_t fmt = (ci >> 16) & 0xF;
    RenderTarget& rt = Target(ci & 0xFFF, pitch, fmt, false, rows, samples);
    return encoder_ && rt.tex == passResolveSrc_ && fmt != kColor_8_8_8_8_GAMMA && (int32_t(info << 10) >> 26) == 0 &&
           (r[RB_COPY_DEST_BASE] & 0x1FFFF000u) == passResolveKey_ && ClearsAll(x0, y0, x1, y1, rt.width, rt.height);
  }
  // The pass that ends now averages its target for that copy. `cleared`: the copy then clears all of it.
  void AverageInPass(bool cleared) {
    resolveNow_ = true;
    inPass_ = {passResolveSrc_, passResolveDest_, passResolveKey_, cmdSeq_, cleared};
    if (cleared) g_work.colourUnstored++;
  }
  // The 3D view ends with a copy of its depth, then one of its colour that clears both. The depth's would end the pass
  // before the colour's is known, so in a pass with a planned resolve it waits for the next command (its registers kept).
  bool HoldDepthCopy() {
    if (!encoder_ || passResolveIdx_ < 0 || passReadsDest_) return false;
    depthCopyRegs_ = *regs_;
    depthCopyHeld_ = true;
    return true;
  }
  // The waiting depth copy is done now: before the command in `next`, or (nil) before a fence, sync or swap.
  void ReleaseDepthCopy(const RegisterFile* next = nullptr) {
    if (!depthCopyHeld_) return;
    depthCopyHeld_ = false;
    const RegisterFile* now = regs_;
    if (next && ((*next)[RB_MODECONTROL] & 7) == 6) {
      regs_ = next;
      const uint32_t cc = (*next)[RB_COPY_CONTROL], src = cc & 7;
      int32_t x0, y0, x1, y1;
      if (src < 4 && ((cc >> 20) & 3) <= 1 && ResolveArea(x0, y0, x1, y1) &&
          PlannedCopy(src, (*next)[RB_SURFACE_INFO] & 0x3FFF, uint32_t(y1), PassSamples((*next)[RB_SURFACE_INFO]), x0, y0, x1, y1))
        AverageInPass((cc >> 8) & 1);
    }
    regs_ = &depthCopyRegs_;
    Resolve(true);
    regs_ = now;
  }
  // A 4x colour target's copy: whole into `dest` (nil: not, or not the way an in-pass resolve can do it).
  // The plan keeps its spare while the destination stays (its texture may change: handovers, the spare swapped in).
  void LearnInPassResolve(id<MTLTexture> src, id<MTLTexture> dest, uint32_t key) {
    auto it = std::find_if(plans_.begin(), plans_.end(), [&](const ResolvePlan& p) { return p.src == src; });
    if (!dest) {
      if (it != plans_.end()) plans_.erase(it);
      return;
    }
    if (it == plans_.end()) {
      if (plans_.size() >= 16) plans_.erase(plans_.begin());
      it = plans_.insert(plans_.end(), ResolvePlan{});
    }
    id<MTLTexture> spare = it->destKey == key ? it->spare : nil;
    *it = ResolvePlan{src, spare, key};
  }

  // ------------------------------------------------------------ GPU times per pass (Log Level Debug)
  void SetUpPassTimes() {
    if (!ps::LogTraces()) return;
    if (@available(iOS 14.0, *)) {
      if ([dev_ supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]) {
        for (id<MTLCounterSet> cs in dev_.counterSets) {
          if (![cs.name isEqualToString:MTLCommonCounterSetTimestamp]) continue;
          MTLCounterSampleBufferDescriptor* d = [MTLCounterSampleBufferDescriptor new];
          d.counterSet = cs;
          d.sampleCount = kPassSamples;
          d.storageMode = MTLStorageModeShared;
          NSError* err = nil;
          passSamples_ = [dev_ newCounterSampleBufferWithDescriptor:d error:&err];
          if (!passSamples_) PS_LOG("metal", "GPU times per pass: no sample buffer: %s", err.localizedDescription.UTF8String);
        }
      }
    }
    MTLTimestamp cpu = 0;
    [dev_ sampleTimestamps:&cpu gpuTimestamp:&gpuBase_];
    timeBase_ = CACurrentMediaTime();
    PS_LOG("metal", "GPU times per pass: %s", passSamples_ ? "on, one frame each 240" : "not available on this GPU");
  }
  static std::string TargetDesc(const RenderTarget* t) {
    if (!t) return "no target";
    char b[64];
    snprintf(b, sizeof b, "%ux%u %ux", t->width, t->height, t->samples);
    return b;
  }
  // Timestamps for a render pass about to be made, while a frame is measured. `game`: the game's own
  // draws go in it (counted per pass).
  void MeasurePass(MTLRenderPassDescriptor* rp, std::string kind, bool game = false) {
    if (game) curRec_ = -1;
    if (!measuring_ || (passRecs_.size() + 1) * 4 > kPassSamples) return;
    const NSUInteger n = passRecs_.size() * 4;
    MTLRenderPassSampleBufferAttachmentDescriptor* a = rp.sampleBufferAttachments[0];
    a.sampleBuffer = passSamples_;
    a.startOfVertexSampleIndex = n;
    a.endOfVertexSampleIndex = n + 1;
    a.startOfFragmentSampleIndex = n + 2;
    a.endOfFragmentSampleIndex = n + 3;
    passRecs_.push_back({std::move(kind), 0});
    if (game) curRec_ = int(passRecs_.size()) - 1;
  }
  // The measured frame's passes, added up by kind (their stages can overlap other passes' on the GPU).
  void LogPassTimes() {
    const uint64_t frame = std::exchange(measuredFrame_, 0);
    for (id<MTLCommandBuffer> cb : measuredCbs_) [cb waitUntilCompleted];
    measuredCbs_.clear();
    if (passRecs_.empty()) return;
    MTLTimestamp cpu = 0, gpu = 0;
    [dev_ sampleTimestamps:&cpu gpuTimestamp:&gpu];
    const double secs = CACurrentMediaTime() - timeBase_;
    if (secs < 1 || gpu <= gpuBase_) return;
    const double msPerTick = 1000.0 * secs / double(gpu - gpuBase_);
    NSData* data = [passSamples_ resolveCounterRange:NSMakeRange(0, passRecs_.size() * 4)];
    if (!data || data.length < passRecs_.size() * 4 * sizeof(MTLCounterResultTimestamp)) {
      PS_LOG("metal", "GPU times per pass: frame %llu not resolved", (unsigned long long)frame);
      return;
    }
    const MTLCounterResultTimestamp* ts = static_cast<const MTLCounterResultTimestamp*>(data.bytes);
    struct Agg {
      uint32_t passes = 0, draws = 0;
      double vertex = 0, fragment = 0;
    };
    std::map<std::string, Agg> by;
    uint64_t first = UINT64_MAX, last = 0;
    double total = 0;
    auto stage = [&](uint64_t a, uint64_t b) {
      if (a == MTLCounterErrorValue || b == MTLCounterErrorValue || !a || b <= a) return 0.0;
      first = std::min(first, a);
      last = std::max(last, b);
      return double(b - a) * msPerTick;
    };
    for (size_t i = 0; i < passRecs_.size(); i++) {
      const double v = stage(ts[4 * i].timestamp, ts[4 * i + 1].timestamp);
      const double f = stage(ts[4 * i + 2].timestamp, ts[4 * i + 3].timestamp);
      Agg& g = by[passRecs_[i].kind];
      g.passes++;
      g.draws += passRecs_[i].draws;
      g.vertex += v;
      g.fragment += f;
      total += v + f;
    }
    std::vector<std::pair<std::string, Agg>> sorted(by.begin(), by.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto& x, const auto& y) {
      return x.second.vertex + x.second.fragment > y.second.vertex + y.second.fragment;
    });
    PS_LOG("metal", "GPU times per pass, frame %llu: %zu passes, %.2f ms from the first to the last, their stages add up "
           "to %.2f ms (vertex and fragment work of passes overlaps); MetalFX isn't a pass (in present)",
           (unsigned long long)frame, passRecs_.size(), last > first ? double(last - first) * msPerTick : 0.0, total);
    for (size_t i = 0; i < sorted.size() && i < 16; i++) {
      const Agg& g = sorted[i].second;
      PS_LOG("metal", "  %s: %u passes, %u draws, vertex %.2f ms, fragment %.2f ms", sorted[i].first.c_str(), g.passes,
             g.draws, g.vertex, g.fragment);
    }
  }

  uint8_t* Arena(uint32_t off) const { return static_cast<uint8_t*>(upload_[arena_].contents) + off; }

  // Upload space's offset in the arena, syncing if the arena is full.
  uint32_t Reserve(uint32_t size) {
    uint32_t aligned = (size + 255) & ~255u;
    if (uploadPos_ + aligned > kUploadSize) {
      bool hadEncoder = encoder_ != nil;
      g_work.uploadSyncs++;
      if (!night_.casters.empty()) {  // (what they need is in the arena)
        EndEncoder();
        DrawNightMaps();
      }
      Sync();
      if (hadEncoder) needPassRestart_ = true;
    }
    uint32_t off = uploadPos_;
    uploadPos_ += aligned;
    return off;
  }
  uint32_t Upload(const void* data, uint32_t size) {
    uint32_t off = Reserve(size);
    memcpy(Arena(off), data, size);
    return off;
  }

  // ------------------------------------------------------------ post-process anti-aliasing
  id<MTLTexture> PostTexture(int i, MTLPixelFormat pf, NSUInteger w, NSUInteger h) {
    __strong id<MTLTexture>& t = post_[i];
    if (!t || t.width != w || t.height != h) {
      MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:w height:h mipmapped:NO];
      d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
      d.storageMode = MTLStorageModePrivate;
      t = [dev_ newTextureWithDescriptor:d];
    }
    return t;
  }
  void PostPass(id<MTLTexture> dst, const char* fs, id<MTLTexture> in0, id<MTLTexture> in1, const void* args, size_t argBytes,
                bool clear) {
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = dst;
    rp.colorAttachments[0].loadAction = clear ? MTLLoadActionClear : MTLLoadActionDontCare;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    if (measuring_) MeasurePass(rp, std::string("post-process ") + fs);
    id<MTLRenderCommandEncoder> e = [cmd_ renderCommandEncoderWithDescriptor:rp];
    [e setRenderPipelineState:UtilityPipeline(fs, dst.pixelFormat, MTLPixelFormatInvalid)];
    [e setFragmentTexture:in0 atIndex:0];
    if (in1) [e setFragmentTexture:in1 atIndex:1];
    if (args) [e setFragmentBytes:args length:argBytes atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
  }
  // The finished frame as it is displayed: channels in order, alpha 1. (A pass
  // that copied it that way until 0.0.9 b25.)
  id<MTLTexture> DisplayView(id<MTLTexture> src, uint32_t swizzle) {
    return [src newTextureViewWithPixelFormat:src.pixelFormat
                                  textureType:MTLTextureType2D
                                       levels:NSMakeRange(0, 1)
                                       slices:NSMakeRange(0, 1)
                                      swizzle:Swizzle((swizzle & 0x1FFu) | (5u << 9))];
  }
  // Filter the finished frame in display channel order, at its rendered size.
  id<MTLTexture> PostProcess(id<MTLTexture> frame) {
    NSUInteger w = frame.width, h = frame.height;
    if (aa_ == AntiAliasing::kTaa) {
      bool valid = taaHistory_ && taaHistory_.width == w && taaHistory_.height == h &&
                   taaFrame_ + 1 == frame_;
      id<MTLTexture> out = PostTexture(taaHistory_ && taaHistory_ == post_[3] ? 4 : 3, MTLPixelFormatRGBA8Unorm, w, h);
      uint32_t phase = uint32_t(frame_ & 1);
      PostPass(out, "taa_ps", frame, valid ? taaHistory_ : frame, &phase, sizeof phase, false);
      taaHistory_ = out;
      taaFrame_ = frame_;
      return out;
    }
    id<MTLTexture> out = PostTexture(3, MTLPixelFormatRGBA8Unorm, w, h);
    if (aa_ == AntiAliasing::kFxaa) {
      const float origin[2] = {0, 0};
      PostPass(out, "fxaa_ps", frame, nil, origin, sizeof origin, false);
    } else {
      id<MTLTexture> edges = PostTexture(1, MTLPixelFormatRG8Unorm, w, h);
      id<MTLTexture> weights = PostTexture(2, MTLPixelFormatRGBA8Unorm, w, h);
      PostPass(edges, "smaa_edges_ps", frame, nil, nullptr, 0, true);
      PostPass(weights, "smaa_weights_ps", edges, nil, nullptr, 0, true);
      PostPass(out, "smaa_blend_ps", frame, weights, nullptr, 0, false);
    }
    return out;
  }

  // ------------------------------------------------------------ ReShade presets (looks.h)
  void ClearLook() {  // (command buffers under way keep what they use)
    look_ = {}, lookLib_ = nil, lookTable_ = nil;
    lookPipes_.clear(), lookTex_.clear();
    for (LookTex& t : lookFrame_) t = {};
    lookW_ = lookH_ = 0, lookFirst_ = true, lookClock_ = 0;
  }
  void SetUpLook(const MetalOptions& o) {
    if (o.look.empty() || !util_) return;
    for (looks::Look& l : looks::MakeLooks())
      if (l.name == o.look) look_ = std::move(l);
    if (look_.name.empty()) {
      PS_LOG("metal", "look %s: not known", o.look.c_str());
      return;
    }
    const double t0 = CACurrentMediaTime();
    lookNone_ = LookTexture(MTLPixelFormatR32Float, 1, 1, 1);
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = lookNone_;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [queue_ commandBuffer];
    [[cb renderCommandEncoderWithDescriptor:rp] endEncoding];
    [cb commit];
    if (look_.lut) {
      constexpr size_t kBytes = 1024 * 32 * 4;
      NSData* d = [NSData dataWithContentsOfFile:@(o.lookTable.c_str())];
      if (d.length != kBytes) {
        PS_LOG("metal", "look %s: no colour table (%s), off", look_.name.c_str(), o.lookTable.c_str());
        return;
      }
      MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1024 height:32 mipmapped:NO];
      td.storageMode = MTLStorageModeShared;
      lookTable_ = [dev_ newTextureWithDescriptor:td];
      [lookTable_ replaceRegion:MTLRegionMake2D(0, 0, 1024, 32) mipmapLevel:0 withBytes:d.bytes bytesPerRow:4096];
    }
    NSError* err = nil;
    id<MTLLibrary> lib = [dev_ newLibraryWithSource:@(looks::Msl(look_, dev_.supports32BitFloatFiltering).c_str())
                                            options:[MTLCompileOptions new]
                                              error:&err];
    if (!lib) {
      PS_LOG("metal", "look %s: shaders failed, off: %s", look_.name.c_str(), err.localizedDescription.UTF8String);
      return;
    }
    for (const looks::Pass& p : look_.passes) {  // (all of them now, not while driving)
      const MTLPixelFormat pf = LookFormat(p.out);
      if (!LookPipeline(lib, p.shader, pf)) return;
    }
    lookLib_ = lib;
    PS_LOG("metal", "look %s: %zu passes, ready in %.0f ms%s", look_.name.c_str(), look_.passes.size(), (CACurrentMediaTime() - t0) * 1000,
           dev_.supports32BitFloatFiltering ? "" : " (depth isn't filtered)");
  }
  id<MTLTexture> LookTexture(MTLPixelFormat pf, NSUInteger w, NSUInteger h, NSUInteger mips) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:w height:h mipmapped:NO];
    d.mipmapLevelCount = mips;
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModePrivate;
    return [dev_ newTextureWithDescriptor:d];
  }
  static MTLPixelFormat LookFormat(looks::Format f) {
    switch (f) {
      case looks::Format::kRgba8: return MTLPixelFormatRGBA8Unorm;
      case looks::Format::kR8: return MTLPixelFormatR8Unorm;
      case looks::Format::kRgba16F: return MTLPixelFormatRGBA16Float;
      case looks::Format::kR16F: return MTLPixelFormatR16Float;
      case looks::Format::kR32F: return MTLPixelFormatR32Float;
    }
    return MTLPixelFormatRGBA8Unorm;
  }
  MTLPixelFormat LookFormat(const std::string& out) const {
    if (out == "frame:s") return MTLPixelFormatRGBA8Unorm_sRGB;
    for (const looks::Texture& t : look_.textures)
      if (out == t.name) return LookFormat(t.format);
    return MTLPixelFormatRGBA8Unorm;
  }
  id<MTLRenderPipelineState> LookPipeline(id<MTLLibrary> lib, const char* shader, MTLPixelFormat pf) {
    const std::string name = std::string("look_") + shader;
    const uint64_t key = Mix(Fnv(name.data(), name.size()), pf);
    auto it = lookPipes_.find(key);
    if (it != lookPipes_.end()) return it->second;
    MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [util_ newFunctionWithName:@"util_vs"];
    d.fragmentFunction = [lib newFunctionWithName:@(name.c_str())];
    d.colorAttachments[0].pixelFormat = pf;
    NSError* err = nil;
    id<MTLRenderPipelineState> p = d.fragmentFunction ? [dev_ newRenderPipelineStateWithDescriptor:d error:&err] : nil;
    if (!p) PS_LOG("metal", "look pipeline %s failed: %s", name.c_str(), err ? err.localizedDescription.UTF8String : "no function");
    return lookPipes_[key] = p;
  }
  // A texture of the look, and its other one if it is kept from frame to frame.
  struct LookTex {
    id<MTLTexture> tex, linear, other;
  };
  static id<MTLTexture> LinearView(id<MTLTexture> t) { return [t newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB]; }
  // The finished frame (as `swizzle` shows it) with the preset over it, at its drawn size: RGBA, in display order.
  id<MTLTexture> ApplyLook(id<MTLTexture> src, uint32_t swizzle, float aspect, double seconds) {
    const NSUInteger w = src.width, h = src.height;
    if (w != lookW_ || h != lookH_ || std::abs(aspect - lookAspect_) > 0.001f) {
      // (videos and what the game draws can have different sizes: the frame's eye starts again then)
      lookW_ = w, lookH_ = h, lookAspect_ = aspect;
      lookTex_.clear();
      lookFirst_ = true;
      for (const looks::Texture& t : look_.textures) {
        uint32_t tw, th;
        looks::TextureSize(t, uint32_t(w), uint32_t(h), aspect, tw, th);
        LookTex& e = lookTex_[t.name];
        e.tex = LookTexture(LookFormat(t.format), tw, th, t.mips);
        if (t.kept) e.other = LookTexture(LookFormat(t.format), tw, th, t.mips);
      }
      for (int i = 0; i < 2; i++) {
        lookFrame_[i].tex = LookTexture(MTLPixelFormatRGBA8Unorm, w, h, 1);
        lookFrame_[i].linear = LinearView(lookFrame_[i].tex);
      }
      PS_LOG("metal", "look %s: for %lux%lu, shown %.3f:1", look_.name.c_str(), (unsigned long)w, (unsigned long)h, aspect);
    }
    // The 3D view's depth, if this frame has one.
    id<MTLTexture> depth = lookNone_;
    if (auto it = resolves_.find(sceneDepth_); it != resolves_.end() && sceneDepthFrame_ + 1 == frame_ && it->second.tex) depth = it->second.tex;
    // In display order first: a copy, for the frame's own format need not have an sRGB twin.
    int cur = 0;
    PostPass(lookFrame_[0].tex, "present_ps", src, nil, std::array<uint32_t, 4>{swizzle, 0, 0, 0}.data(), 16, false);
    seconds = seconds > 0 ? std::min(seconds, 0.1) : 1.0 / 30;
    lookClock_ += seconds;
    for (const looks::Pass& p : look_.passes) {
      if (p.once && !lookFirst_) continue;
      const std::string out = p.out;
      const bool toFrame = !out.compare(0, 5, "frame");
      LookTex& to = toFrame ? lookFrame_[cur ^ 1] : lookTex_[out];
      if (to.other) std::swap(to.tex, to.other);
      const MTLPixelFormat pf = LookFormat(out);
      MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
      rp.colorAttachments[0].texture = out == "frame:s" ? to.linear : to.tex;
      rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
      rp.colorAttachments[0].storeAction = MTLStoreActionStore;
      if (measuring_) MeasurePass(rp, std::string("look ") + p.shader);
      id<MTLRenderCommandEncoder> e = [cmd_ renderCommandEncoderWithDescriptor:rp];
      [e setRenderPipelineState:LookPipeline(lookLib_, p.shader, pf)];
      NSUInteger n = 0;
      for (const char* at = p.in; *at;) {
        const char* end = std::strchr(at, ' ');
        const std::string in(at, end ? size_t(end - at) : std::strlen(at));
        at = end ? end + 1 : at + in.size();
        id<MTLTexture> t;
        if (in == "frame") t = lookFrame_[cur].tex;
        else if (in == "frame:s") t = lookFrame_[cur].linear;
        else if (in == "depth") t = depth;
        else if (in == "lut") t = lookTable_;
        else t = in == out ? to.other : lookTex_[in].tex;  // (its own: the last frame's)
        [e setFragmentTexture:t atIndex:n++];
      }
      const looks::Args args = looks::MakeArgs(p, uint32_t(w), uint32_t(h), aspect, seconds, lookClock_, lookFirst_);
      [e setFragmentBytes:&args length:sizeof args atIndex:0];
      [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [e endEncoding];
      if (to.tex.mipmapLevelCount > 1) {
        id<MTLBlitCommandEncoder> b = [cmd_ blitCommandEncoder];
        [b generateMipmapsForTexture:to.tex];
        [b endEncoding];
      }
      if (toFrame) cur ^= 1;
    }
    lookFirst_ = false;
    return lookFrame_[cur].tex;
  }

  // The frame drawn once more for TakePicture, as the present pass draws it, into a picture of just its size.
  void DrawPicture(id<MTLTexture> src, const char* shader, bool direct, uint32_t swizzle, double width, double height) {
    PictureTaken taken;
    {
      std::lock_guard<std::mutex> l(g_pictureMu);
      taken = std::exchange(g_picture, nullptr);
      g_pictureWanted = false;
    }
    if (!taken) return;
    const NSUInteger w = NSUInteger(std::lround(direct ? double(src.width) : width)), h = NSUInteger(std::lround(direct ? double(src.height) : height));
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:w height:h mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget;
    d.storageMode = MTLStorageModePrivate;
    id<MTLTexture> picture = [dev_ newTextureWithDescriptor:d];
    id<MTLBuffer> out = [dev_ newBufferWithLength:w * h * 4 options:MTLResourceStorageModeShared];
    if (!picture || !out) return taken(0, 0, {});
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = picture;
    rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> e = [cmd_ renderCommandEncoderWithDescriptor:rp];
    [e setRenderPipelineState:UtilityPipeline(shader, MTLPixelFormatBGRA8Unorm, MTLPixelFormatInvalid)];
    const uint32_t args[4] = {swizzle, 0, 0, 0};
    const float origin[2] = {0, 0};
    if (direct) [e setFragmentBytes:origin length:sizeof origin atIndex:0];
    else [e setFragmentBytes:args length:sizeof args atIndex:0];
    [e setFragmentTexture:src atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
    id<MTLBlitCommandEncoder> b = [cmd_ blitCommandEncoder];
    [b copyFromTexture:picture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1)
                     toBuffer:out destinationOffset:0 destinationBytesPerRow:w * 4 destinationBytesPerImage:w * h * 4];
    [b endEncoding];
    [cmd_ addCompletedHandler:^(id<MTLCommandBuffer> cb) {
      if (cb.status != MTLCommandBufferStatusCompleted) return taken(0, 0, {});
      const uint8_t* p = (const uint8_t*)out.contents;
      taken(uint32_t(w), uint32_t(h), std::vector<uint8_t>(p, p + w * h * 4));
    }];
  }

  // ------------------------------------------------------------ MetalFX upscaling
  // Bilinear is done by the present pass, after the scaler, and only softens;
  // TAA has no motion vectors here, and upscaling would show its blur more.
  AntiAliasing UsedAa(AntiAliasing aa) const {
    return fx_ && (aa == AntiAliasing::kBilinear || aa == AntiAliasing::kTaa) ? AntiAliasing::kOff : aa;
  }
  // The finished frame (guestW x guestH guest pixels) upscaled to outputScale,
  // or as it is when MetalFX can't take it. The spatial scaler: the game has no
  // motion vectors or jitter for the temporal one.
  id<MTLTexture> Upscale(id<MTLTexture> src, uint32_t guestW, uint32_t guestH) {
    const NSUInteger w = NSUInteger(std::lround(double(guestW) * outScaleX_)), h = NSUInteger(std::lround(double(guestH) * outScale_));
    if (w < src.width || h < src.height) return src;
    const uint64_t key = Mix(Mix(Mix(Mix(Mix(1, src.width), src.height), w), h), src.pixelFormat);
    if (key != scalerKey_) {  // (the frame's size only changes in Rescale)
      scalerKey_ = key;
      scaler_ = nil;
      scaled_ = nil;
      MTLFXSpatialScalerDescriptor* d = [MTLFXSpatialScalerDescriptor new];
      d.inputWidth = src.width;
      d.inputHeight = src.height;
      d.outputWidth = w;
      d.outputHeight = h;
      d.colorTextureFormat = src.pixelFormat;
      d.outputTextureFormat = MTLPixelFormatRGBA8Unorm;
      d.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;  // (the frame is gamma-encoded)
      if ([MTLFXSpatialScalerDescriptor supportsDevice:dev_]) scaler_ = [d newSpatialScalerWithDevice:dev_];
      if (scaler_ && (src.usage & scaler_.colorTextureUsage) != scaler_.colorTextureUsage) scaler_ = nil;
      if (scaler_) {
        MTLTextureDescriptor* t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                     width:w
                                                                                    height:h
                                                                                 mipmapped:NO];
        t.usage = scaler_.outputTextureUsage | MTLTextureUsageShaderRead;
        t.storageMode = MTLStorageModePrivate;
        scaled_ = [dev_ newTextureWithDescriptor:t];
      }
      g_fxFailed = !scaled_;
      PS_LOG("metal", "MetalFX upscaling %lux%lu -> %lux%lu (format %lu)%s", (unsigned long)src.width, (unsigned long)src.height,
             (unsigned long)w, (unsigned long)h, (unsigned long)src.pixelFormat, scaled_ ? "" : " not available: shown without it");
    }
    if (!scaled_) return src;
    scaler_.colorTexture = src;
    scaler_.inputContentWidth = src.width;
    scaler_.inputContentHeight = src.height;
    scaler_.outputTexture = scaled_;
    [scaler_ encodeToCommandBuffer:cmd_];
    return scaled_;
  }

  // ------------------------------------------------------------ pipelines
  id<MTLRenderPipelineState> UtilityPipeline(const char* fs, MTLPixelFormat color, MTLPixelFormat depth,
                                             uint32_t samples = 1) {
    uint64_t key = Mix(Mix(Mix(Fnv(fs, strlen(fs)), color), depth), samples);
    auto it = utilPipes_.find(key);
    if (it != utilPipes_.end()) return it->second;
    MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [util_ newFunctionWithName:@"util_vs"];
    d.fragmentFunction = [util_ newFunctionWithName:@(fs)] ?: [aaLib_ newFunctionWithName:@(fs)];
    d.colorAttachments[0].pixelFormat = color;
    d.depthAttachmentPixelFormat = depth;
    if (depth != MTLPixelFormatInvalid) d.stencilAttachmentPixelFormat = depth;
    d.rasterSampleCount = samples;
    NSError* err = nil;
    id<MTLRenderPipelineState> p = [dev_ newRenderPipelineStateWithDescriptor:d error:&err];
    if (!p) PS_LOG("metal", "utility pipeline %s failed: %s", fs, err.localizedDescription.UTF8String);
    utilPipes_[key] = p;
    return p;
  }

  id<MTLFunction> Compile(const MslShader& m, uint64_t key, const char* what, bool points = false) {
    if (points) key = PointsKey(key);
    auto it = functions_.find(key);
    if (it != functions_.end()) return it->second;
    double ms = 0;
    id<MTLFunction> fn = CompileMsl(dev_, m, points, key, what, &ms);
    if (fn) {
      compiled_++;
      if (compiled_ <= 50 || compiled_ % 50 == 0)
        PS_LOG("metal", "compiled %s %016llX in %.1f ms (%u total)", what, (unsigned long long)key, ms, compiled_);
    }
    functions_[key] = fn;
    return fn;
  }

  const VsInfo& VertexFunction(const Shader& vs) {
    auto it = vsInfo_.find(vs.hash);
    if (it != vsInfo_.end()) return it->second;
    MslShader m = GenerateVertexMsl(vs);
    VsInfo& v = vsInfo_[vs.hash];
    v.fn = Compile(m, vs.hash, "vertex shader");
    v.textures = m.textures;
    v.msl = std::move(m);
    return v;
  }
  const PixelVariant& PixelFunction(const Shader& ps, const MslPixelOptions& o) {
    uint64_t key = PixelKey(ps.hash, o);
    auto it = psInfo_.find(key);
    if (it != psInfo_.end()) return it->second;
    MslShader m = GeneratePixelMsl(ps, o);
    PixelVariant& v = psInfo_[key];
    v.fn = Compile(m, key, "pixel shader");
    v.textures = m.textures;
    v.use = m.use;
    v.failed = !v.fn;
    return v;
  }

  // ------------------------------------------------------------ render targets
  // samples: the MSAA sample count (PassSamples of the RB_SURFACE_INFO it's
  // used with). Each count is a target of its own: at "Game" anti-aliasing
  // Undercover draws the race at 4x and another pass at 1x on the same EDRAM
  // tiles, and one target for both was made again at each switch (b3: ~70
  // 65 MiB textures a second, all session long).
  RenderTarget& Target(uint32_t baseTile, uint32_t pitch, uint32_t format, bool depth, uint32_t minHeight,
                       uint32_t samples) {
    SizeOf size(drawnSize_, SizeClass(pitch));
    if (!samples) samples = 1;
    uint64_t key = (uint64_t(baseTile) << 40) | (uint64_t(pitch) << 24) | (uint64_t(format) << 8) |
                   (uint64_t(std::min(samples, 15u)) << 1) | (depth ? 1 : 0);
    RenderTarget& rt = rts_[key];
    uint32_t msaa = regs_ ? ((*regs_)[RB_SURFACE_INFO] >> 16) & 3 : 0;
    uint32_t h = TargetRows(rt.tex ? rt.height : 0, minHeight, TargetMaxRows(baseTile, pitch, format, depth, msaa));
    if (rt.tex && rt.height >= h && rt.samples == samples) return rt;
    MTLPixelFormat pf = depth ? MTLPixelFormatDepth32Float_Stencil8 : ColorTargetFormat(format);
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf
                                                                                 width:SX(std::max(pitch, 16u))
                                                                                height:SY(h)
                                                                             mipmapped:NO];
    if (samples > 1) {
      d.textureType = MTLTextureType2DMultisample;
      d.sampleCount = samples;
    }
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModePrivate;
    id<MTLTexture> t = [dev_ newTextureWithDescriptor:d];
    if (rt.tex && rt.samples != samples) {  // (contents are not carried between sample counts)
      static int logged = 0;
      if (logged++ < 10)
        PS_LOG("metal", "render target %s at tile %u: %u -> %u samples", depth ? "depth" : "color", baseTile, rt.samples,
               samples);
      rt.tex = nil;
    }
    id<MTLTexture> grown = nil;  // the old texture, when its contents go on in the new one
    if (rt.tex && rt.owed.Covers(rt.width, rt.height)) {  // (all to be cleared anyway)
      rt.owed.rows = std::max(rt.owed.rows, h);
    } else if (rt.tex) {
      SettleClear(rt);
      grown = rt.tex;
    }
    bool fresh = !rt.tex;
    if (!fresh) {
      static int logged = 0;
      if (logged++ < 20)
        PS_LOG("metal", "render target %s: tile %u pitch %u format %u, %u -> %u rows", depth ? "depth" : "color", baseTile,
               pitch, format, rt.height, h);
    }
    rt.tex = t;
    rt.baseTile = baseTile;
    rt.pitch = pitch;
    rt.format = format;
    rt.depth = depth;
    rt.width = std::max(pitch, 16u);
    rt.height = h;
    rt.samples = samples;
    // New targets start cleared (EDRAM contents are undefined anyway), and so do
    // the rows one grows by.
    EndEncoder();
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    if (depth) {
      rp.depthAttachment.texture = t;
      rp.depthAttachment.loadAction = MTLLoadActionClear;
      rp.depthAttachment.clearDepth = 1.0;
      rp.depthAttachment.storeAction = MTLStoreActionStore;
      rp.stencilAttachment.texture = t;
      rp.stencilAttachment.loadAction = MTLLoadActionClear;
      rp.stencilAttachment.storeAction = MTLStoreActionStore;
    } else {
      rp.colorAttachments[0].texture = t;
      rp.colorAttachments[0].loadAction = MTLLoadActionClear;
      rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
      rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    }
    if (measuring_) MeasurePass(rp, std::string("new render target, cleared: ") + TargetDesc(&rt));
    [[cmd_ renderCommandEncoderWithDescriptor:rp] endEncoding];
    dirty_ = true;
    if (grown) {
      id<MTLBlitCommandEncoder> b = [cmd_ blitCommandEncoder];
      [b copyFromTexture:grown sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
              sourceSize:MTLSizeMake(grown.width, grown.height, 1) toTexture:t destinationSlice:0 destinationLevel:0
       destinationOrigin:MTLOriginMake(0, 0, 0)];
      [b endEncoding];
    }
    if (fresh)
      PS_LOG("metal", "render target %s: tile %u pitch %u format %u, %ux%u (%lux%lu drawn, %u sample%s)",
             depth ? "depth" : "color", baseTile, pitch, format, std::max(pitch, 16u), h, (unsigned long)t.width,
             (unsigned long)t.height, samples, samples == 1 ? "" : "s");
    return rt;
  }

  // The MSAA sample count for a pass drawn with this RB_SURFACE_INFO.
  uint32_t PassSamples(uint32_t surfaceInfo) const {
    uint32_t n = 1;
    switch (aa_) {
      case AntiAliasing::kGame: n = 1u << ((surfaceInfo >> 16) & 3); break;  // the console's 1x/2x/4x
      case AntiAliasing::kMsaa4: n = 4; break;
      default: break;
    }
    if (n >= 4 && !ms4_) n = 2;
    if (n >= 2 && !ms2_) n = 1;
    return std::min(n, 4u);
  }

  // Guest pixels to drawn (host) pixels, across (SX) and down (SY): the same
  // scale, unless Aspect Ratio "fill" draws more across (MetalOptions::
  // widthFactor). Edges are scaled, not sizes, so neighbouring rectangles
  // (the race's strips) still meet.
  //
  // The shadow maps aren't part of the picture that is upscaled: at Shadow
  // Quality "Normal" they are never drawn smaller than the console's. At 0.667x
  // their thin objects, 1-2 pixels wide in the middle and far maps, came and went,
  // and had no shadow until the near map reached them. The car's reflections go by
  // the resolution scale times Reflection Quality. drawnSize_ says which size
  // SX and SY give: that of the target, resolve or pass at hand (SizeOf).
  // (only the picture is stretched to the screen, so only it is drawn wider)
  float ScaleX(DrawnSize s) const { return Scale(s, s == DrawnSize::kPicture ? scaleX_ : scale_); }
  float ScaleY(DrawnSize s) const { return Scale(s, scale_); }
  float ScaleX() const { return ScaleX(drawnSize_); }
  float ScaleY() const { return ScaleY(drawnSize_); }
  float Scale(DrawnSize s, float picture) const {
    switch (s) {
      case DrawnSize::kGuest: return 1.f;
      case DrawnSize::kShadow: return std::max(picture, 1.f) * shadowScale_;
      case DrawnSize::kReflection: return picture * reflectionScale_;
      default: return picture;
    }
  }
  // The game's surface for the shadow maps is 1024x1024 in a pitch of 1040, the one for the car's
  // reflections 256x512 (two round maps) in a pitch of 280. Nothing else has either pitch.
  static DrawnSize SizeClass(uint32_t pitch) {
    return pitch == 1040 ? DrawnSize::kShadow : pitch == 280 ? DrawnSize::kReflection : DrawnSize::kPicture;
  }
  struct SizeOf {
    SizeOf(DrawnSize& now, DrawnSize s) : now_(now), was_(now) { now = s; }
    ~SizeOf() { now_ = was_; }
    DrawnSize& now_;
    DrawnSize was_;
  };
  int32_t SX(int32_t v) const { return ScaleX() == 1.f ? v : int32_t(std::lround(double(v) * ScaleX())); }
  uint32_t SX(uint32_t v) const { return uint32_t(SX(int32_t(v))); }
  int32_t SY(int32_t v) const { return ScaleY() == 1.f ? v : int32_t(std::lround(double(v) * ScaleY())); }
  uint32_t SY(uint32_t v) const { return uint32_t(SY(int32_t(v))); }
  void SetScissor(id<MTLRenderCommandEncoder> e, int32_t x0, int32_t y0, int32_t x1, int32_t y1) const {
    int32_t a = SX(x0), b = SY(y0), c = SX(x1), d = SY(y1);
    [e setScissorRect:(MTLScissorRect){NSUInteger(a), NSUInteger(b), NSUInteger(std::max(c - a, 0)), NSUInteger(std::max(d - b, 0))}];
  }

  void Scissor(int32_t& x0, int32_t& y0, int32_t& x1, int32_t& y1) const {
    const RegisterFile& r = *regs_;
    uint32_t tl = r[PA_SC_WINDOW_SCISSOR_TL], br = r[PA_SC_WINDOW_SCISSOR_BR];
    x0 = int32_t(tl & 0x3FFF);
    y0 = int32_t((tl >> 16) & 0x3FFF);
    x1 = int32_t(br & 0x3FFF);
    y1 = int32_t((br >> 16) & 0x3FFF);
    if (!(tl >> 31)) {
      uint32_t wo = r[PA_SC_WINDOW_OFFSET];
      int32_t ox = int32_t(wo << 17) >> 17, oy = int32_t((wo >> 16) << 17) >> 17;
      x0 += ox; x1 += ox; y0 += oy; y1 += oy;
    }
    uint32_t stl = r[PA_SC_SCREEN_SCISSOR_TL], sbr = r[PA_SC_SCREEN_SCISSOR_BR];
    x0 = std::max(x0, int32_t(stl & 0x7FFF));
    y0 = std::max(y0, int32_t((stl >> 16) & 0x7FFF));
    x1 = std::min(x1, int32_t(sbr & 0x7FFF));
    y1 = std::min(y1, int32_t((sbr >> 16) & 0x7FFF));
    x0 = std::max(x0, 0);
    y0 = std::max(y0, 0);
    x1 = std::max(x1, x0);
    y1 = std::max(y1, y0);
  }

  // ------------------------------------------------------------ textures
  id<MTLTexture> Dummy(uint32_t dim) {
    __strong id<MTLTexture>& t = dummy_[dim & 3];
    if (t) return t;
    MTLTextureDescriptor* d = [MTLTextureDescriptor new];
    d.pixelFormat = MTLPixelFormatRGBA8Unorm;
    d.width = d.height = 1;
    d.textureType = dim == 3 ? MTLTextureTypeCube : dim == 2 ? MTLTextureType3D : MTLTextureType2D;
    d.storageMode = MTLStorageModeShared;
    t = [dev_ newTextureWithDescriptor:d];
    uint32_t px = 0;
    for (uint32_t s = 0; s < (dim == 3 ? 6u : 1u); s++)
      [t replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 slice:s withBytes:&px bytesPerRow:4 bytesPerImage:4];
    return t;
  }

  // The resolve at the fetch's base, unless the CPU has since written new
  // data over the resolved range (then it is dropped).
  ResolveEntry* LiveResolve(const TextureFetch& f) {
    auto it = resolves_.find(f.base());
    if (it == resolves_.end()) return nullptr;
    if (shadow_.at && it->first == shadow_.shape.key) BreakShadowPlan("read before the last map was drawn");
    ResolveEntry& e = it->second;
    if (e.checkedFrame != frame_) {
      // Nothing wrote the resolved memory since the last look: still live.
      uint32_t span = TextureSpanBytes(e.memProbe);
      if (rt::WatchUnchanged(e.memProbe.base(), span, e.watchSeq)) {
        g_work.watchSkips++;
      } else {
        // (hashed as at the resolve: the fetch's own constant would never match;
        // watched first, so a write during the hash is seen next time)
        uint64_t seq = rt::WatchSeq();
        bool watched = rt::WatchProtect(e.memProbe.base(), span);
        if (HashMem(e.memProbe) != e.memHash) {
          resolves_.erase(it);
          texGen_++;
          return nullptr;
        }
        e.watchSeq = watched ? seq : 0;
      }
      e.checkedFrame = frame_;
    }
    return &e;
  }

  id<MTLTexture> CopyResolveCrop(id<MTLTexture> source, uint32_t width, uint32_t height) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:source.pixelFormat
                                                                                 width:width height:height mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModePrivate;
    id<MTLTexture> crop = [dev_ newTextureWithDescriptor:d];
    if (!crop) return nil;
    EndEncoder();
    id<MTLBlitCommandEncoder> b = [cmd_ blitCommandEncoder];
    if (!b) return nil;
    [b copyFromTexture:source sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
            sourceSize:MTLSizeMake(width, height, 1) toTexture:crop destinationSlice:0 destinationLevel:0
     destinationOrigin:MTLOriginMake(0, 0, 0)];
    [b endEncoding];
    dirty_ = true;
    return crop;
  }

  id<MTLTexture> FromResolve(const TextureFetch& f) {
    ResolveEntry* ep = LiveResolve(f);
    if (!ep) return nil;
    ResolveEntry& e = *ep;
    SizeOf size(drawnSize_, e.size);
    uint32_t w = std::min(f.width(), e.width), h = std::min(f.height(), e.height);
    // (a depth texture that isn't filtered as its copy would be: this read gets the copy, kept until the next maps)
    const uint64_t copied = e.tex && IsDepth(e.tex) && !shadow_.between && (f.magFilter() == 1 || f.minFilter() == 1) ? 1ull << 63 : 0;
    uint64_t vkey = copied | (uint64_t(f.swizzle()) << 32) | (uint64_t(w) << 16) | h;
    auto v = e.views.find(vkey);
    if (v != e.views.end()) return v->second;
    id<MTLTexture> src = e.tex;
    if (copied) {
      __strong id<MTLTexture>& c = e.rawCrops[copied];
      if (!c) {
        MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float
                                                                                     width:src.width
                                                                                    height:src.height
                                                                                 mipmapped:NO];
        d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModePrivate;
        c = [dev_ newTextureWithDescriptor:d];
        if (!c) return nil;
        EndEncoder();
        DepthToColour(src, c, 0, 0, e.width, e.height, true);
        g_work.shadowCopies++;
      }
      src = c;
    }
    bool reusedCrop = false;
    if (w != e.width || h != e.height) {  // the fetch covers part of the resolve: copy that part
      uint32_t hw = std::min<uint32_t>(SX(w), uint32_t(e.tex.width)), hh = std::min<uint32_t>(SY(h), uint32_t(e.tex.height));
      if (!src || !hw || !hh) return nil;
      uint64_t extent = copied | (uint64_t(hw) << 32) | hh;
      auto crop = e.rawCrops.find(extent);
      if (crop != e.rawCrops.end()) {
        src = crop->second;
        reusedCrop = true;
      } else {
        src = CopyResolveCrop(src, hw, hh);
        if (!src) return nil;
        e.rawCrops.emplace(extent, src);
      }
    }
    id<MTLTexture> view = [src newTextureViewWithPixelFormat:src.pixelFormat
                                                 textureType:MTLTextureType2D
                                                      levels:NSMakeRange(0, 1)
                                                      slices:NSMakeRange(0, 1)
                                                     swizzle:Swizzle(IsDepth(src)  ? DepthSwizzle(f.swizzle())
                                                                     : e.swapped ? SwapRedBlue(f.swizzle())
                                                                                 : f.swizzle())];
    if (!view) return nil;
    e.views[vkey] = view;
    if (reusedCrop) frameCropBlitsAvoided_++;
    return view;
  }

  // Content hashes of guest memory (to see a texture or resolve change),
  // timed and counted for the perf log.
  uint64_t HashMem(const TextureFetch& f) {
    PhaseTimer pt(kPhaseHash);
    g_work.hashes++;
    g_work.hashBytes += TextureSpanBytes(f);
    return TextureContentHash(mem_, f);
  }
  uint64_t HashMips(const TextureFetch& f, uint32_t levels) {
    PhaseTimer pt(kPhaseHash);
    g_work.hashBytes += TextureMipSpanBytes(f, levels);
    return TextureMipContentHash(mem_, f, levels);
  }

  id<MTLTexture> GetTexture(const TextureFetch& f) {
    if (f.type() != 2) return nil;
    if (f.is3D()) return GetVolume(f);
    if (id<MTLTexture> r = FromResolve(f)) return r;
    uint64_t key = Fnv(f.d, sizeof f.d);
    TexEntry& e = textures_[key];
    e.lastUsed = frame_;
    if (e.tex && e.checkedFrame == frame_) return e.tex;
    uint32_t levels = TextureMipLevels(f);
    uint32_t span = TextureSpanBytes(f), mipSpan = levels > 1 ? TextureMipSpanBytes(f, levels) : 0;
    e.checkedFrame = frame_;
    // Nothing wrote the texture's memory since the last look: no hash needed.
    if (e.tex && rt::WatchUnchanged(f.base(), span, e.watchSeq) &&
        (!mipSpan || rt::WatchUnchanged(f.mipAddress(), mipSpan, e.watchSeq))) {
      g_work.watchSkips++;
      return e.tex;
    }
    // (watched before the hash: a write during it is seen next time)
    uint64_t seq = rt::WatchSeq();
    bool watched = rt::WatchProtect(f.base(), span) && (!mipSpan || rt::WatchProtect(f.mipAddress(), mipSpan));
    e.watchSeq = watched ? seq : 0;
    uint64_t h = HashMem(f);
    if (levels > 1) h = (h ^ HashMips(f, levels)) * 1099511628211ull;
    if (e.tex && h == e.contentHash) return e.tex;
    e.contentHash = h;
    MTLPixelFormat pf = TextureFormat(f, bc_);
    uint32_t w = f.width(), hgt = f.height();
    std::vector<uint8_t> data;
    uint32_t rowBytes = 0;
    if (pf != MTLPixelFormatInvalid) {
      uint32_t bw, bh, bpb;
      if (!UntileTexture(mem_, f, data, bw, bh, bpb)) pf = MTLPixelFormatInvalid;
      rowBytes = bw * bpb;
    }
    if (pf == MTLPixelFormatInvalid) {
      DecodedTexture dt;
      if (!DecodeTexture(mem_, f, dt)) {
        static int warned = 0;
        if (warned++ < 20) PS_LOG("metal", "texture format %u unsupported", f.format());
        e.tex = Dummy(1);
        return e.tex;
      }
      pf = MTLPixelFormatRGBA16Float;
      levels = 1;  // (decoded on the CPU: the base level only)
      data.resize(size_t(w) * hgt * 8);
      uint16_t* o = reinterpret_cast<uint16_t*>(data.data());
      for (size_t i = 0; i < size_t(w) * hgt * 4; i++) o[i] = FloatToHalf(dt.rgba[i]);
      rowBytes = w * 8;
    }
    // Extended Mipmaps: a texture the game gave mips gets them down to 1x1.
    // Not past a last level of 256 (1-2 ms to make; 1024: ~40, a stall; of a
    // race's 447 textures, 4 end above 256).
    gpu::TailFormat tailFormat{};
    const bool extend = extendMips_ && levels > 1 && TailFormatOf(pf, tailFormat) &&
                        std::max(w, hgt) >> (levels - 1) <= 256;
    const uint32_t allLevels = extend ? FullMipLevels(w, hgt) : levels;
    // One that queued work may still read isn't overwritten: the new contents get a texture of their own. (That
    // work was waited for, until 0.1.0-2: 12-30 ms each time, and Undercover changes one in most frames.)
    if (!e.tex || e.tex.pixelFormat != pf || e.tex.width != w || e.tex.height != hgt ||
        e.tex.mipmapLevelCount != allLevels || GpuMayRead()) {
      if (e.tex) texGen_++;  // (slots that hold the old one look again)
      MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf
                                                                                   width:w
                                                                                  height:hgt
                                                                               mipmapped:NO];
      d.mipmapLevelCount = allLevels;
      d.usage = MTLTextureUsageShaderRead;
      d.storageMode = MTLStorageModeShared;
      d.swizzle = Swizzle(f.swizzle());
      e.tex = [dev_ newTextureWithDescriptor:d];
    }
    [e.tex replaceRegion:MTLRegionMake2D(0, 0, w, hgt) mipmapLevel:0 withBytes:data.data() bytesPerRow:rowBytes];
    g_work.texUploads++;
    g_work.texUploadBytes += data.size();
    // The game's own mip levels, from where the console keeps them.
    uint32_t gameLevels = 1;
    for (uint32_t level = 1; level < levels; level++) {
      uint32_t bw, bh, bpb;
      if (!UntileTextureLevel(mem_, f, level, data, bw, bh, bpb)) break;
      [e.tex replaceRegion:MTLRegionMake2D(0, 0, std::max(w >> level, 1u), std::max(hgt >> level, 1u))
               mipmapLevel:level
                 withBytes:data.data()
               bytesPerRow:bw * bpb];
      g_work.texUploadBytes += data.size();
      gameLevels = level + 1;
    }
    // Then the ones it leaves out, from its last (`data` holds it).
    if (allLevels > levels && gameLevels == levels) {
      const uint32_t lw = std::max(w >> (levels - 1), 1u), lh = std::max(hgt >> (levels - 1), 1u);
      std::vector<gpu::TailLevel> tail;
      gpu::MakeMipTail(tailFormat, lw, lh, data.data(), tail);
      for (uint32_t i = 0; i < tail.size() && levels + i < allLevels; i++) {
        const gpu::TailLevel& t = tail[i];
        [e.tex replaceRegion:MTLRegionMake2D(0, 0, t.width, t.height)
                 mipmapLevel:levels + i
                   withBytes:t.data.data()
                 bytesPerRow:t.rowBytes];
        g_work.texUploadBytes += t.data.size();
      }
      static int logged = 0;
      if (logged++ < 8)
        PS_LOG("metal", "extended mipmaps: %08X %ux%u fmt %u, the game's %u levels to %ux%u, %u made", f.base(), w, hgt,
               f.format(), levels, lw, lh, allLevels - levels);
    }
    return e.tex;
  }

  bool GpuMayRead() const { return encoder_ || dirty_ || InFlight(); }

  // 3D textures (the noise volume surface shaders sample), from guest memory.
  id<MTLTexture> GetVolume(const TextureFetch& f) {
    uint64_t key = Fnv(f.d, sizeof f.d);
    TexEntry& e = textures_[key];
    e.lastUsed = frame_;
    if (e.tex && e.checkedFrame == frame_) return e.tex;
    uint64_t h = HashMem(f);
    e.checkedFrame = frame_;
    if (e.tex && h == e.contentHash) return e.tex;
    e.contentHash = h;
    MTLPixelFormat pf = TextureFormat(f, bc_);
    std::vector<uint8_t> data;
    uint32_t bw = 0, bh = 0, bpb = 0;
    if (pf == MTLPixelFormatInvalid || !UntileTexture(mem_, f, data, bw, bh, bpb)) {
      static int warned = 0;
      if (warned++ < 20) PS_LOG("metal", "3D texture format %u unsupported", f.format());
      e.tex = Dummy(2);
      return e.tex;
    }
    uint32_t w = f.width(), hgt = f.height(), dep = f.depth();
    if (!e.tex || e.tex.pixelFormat != pf || e.tex.width != w || e.tex.height != hgt || e.tex.depth != dep ||
        GpuMayRead()) {  // (as in GetTexture: the race's colour table changes often)
      if (e.tex) texGen_++;
      MTLTextureDescriptor* d = [MTLTextureDescriptor new];
      d.textureType = MTLTextureType3D;
      d.pixelFormat = pf;
      d.width = w;
      d.height = hgt;
      d.depth = dep;
      d.usage = MTLTextureUsageShaderRead;
      d.storageMode = MTLStorageModeShared;
      d.swizzle = Swizzle(f.swizzle());
      e.tex = [dev_ newTextureWithDescriptor:d];
      static int logged = 0;
      if (logged++ < 8)
        PS_LOG("metal", "3D texture %08X: %ux%ux%u fmt %u%s", f.base(), w, hgt, dep, f.format(), f.tiled() ? " tiled" : "");
    }
    [e.tex replaceRegion:MTLRegionMake3D(0, 0, 0, w, hgt, dep) mipmapLevel:0 slice:0 withBytes:data.data()
             bytesPerRow:bw * bpb bytesPerImage:size_t(bw) * bh * bpb];
    return e.tex;
  }

  // Cube maps: faces are 2D surfaces one aligned face size apart, as D3D
  // lays them out and as the game resolves its live environment map.
  id<MTLTexture> GetCube(const TextureFetch& f) {
    if (f.type() != 2) return nil;
    uint32_t w = f.width(), h = f.height();
    TextureFetch face = f;
    face.d[2] = (w - 1) | ((h - 1) << 13);              // one face
    face.d[5] = (f.d[5] & ~(3u << 9)) | (1u << 9);    // as a 2D texture
    uint32_t faceBytes = (TextureSpanBytes(face) + 4095) & ~4095u;
    if (!faceBytes) return nil;
    uint64_t key = Fnv(f.d, sizeof f.d);
    CubeEntry& c = cubes_[key];
    c.lastUsed = frame_;
    if (c.tex && c.checkedFrame == frame_ && c.checkedGen == resolveGen_) return c.view;
    c.checkedFrame = frame_;
    c.checkedGen = resolveGen_;

    ResolveEntry* res[6];
    MTLPixelFormat pf = MTLPixelFormatInvalid;
    for (uint32_t i = 0; i < 6; i++) {
      face.d[1] = (f.d[1] & 0xFFFu) | (f.base() + i * faceBytes);
      res[i] = LiveResolve(face);
      if (res[i] && (res[i]->width < w || res[i]->height < h)) res[i] = nullptr;
      if (res[i] && pf == MTLPixelFormatInvalid) pf = res[i]->tex.pixelFormat;
    }
    bool bcData = false;  // memory faces upload blocks as they are (else decoded to RGBA16F)
    if (pf == MTLPixelFormatInvalid) {
      pf = TextureFormat(face, bc_);
      bcData = pf != MTLPixelFormatInvalid;
      if (!bcData) pf = MTLPixelFormatRGBA16Float;
    } else {
      bcData = TextureFormat(face, bc_) == pf;
    }
    // Faces from resolves are drawn at the resolution scale: so is the cube
    // (square: the scale down; a face drawn wider is resampled to it).
    uint32_t cw = res[0] || res[1] || res[2] || res[3] || res[4] || res[5] ? uint32_t(SY(w)) : w;
    if (!c.tex || c.tex.pixelFormat != pf || c.tex.width != cw) {
      MTLTextureDescriptor* d = [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:pf size:cw mipmapped:NO];
      d.usage = MTLTextureUsageShaderRead |
                (scaleX_ != scale_ ? MTLTextureUsageRenderTarget : 0);  // (faces resampled into it)
      d.storageMode = MTLStorageModeShared;
      c.tex = [dev_ newTextureWithDescriptor:d];
      c.view = [c.tex newTextureViewWithPixelFormat:pf
                                        textureType:MTLTextureTypeCube
                                             levels:NSMakeRange(0, 1)
                                             slices:NSMakeRange(0, 6)
                                            swizzle:Swizzle(f.swizzle())];
      for (auto& v : c.face) v = 0;
    }
    bool synced = false;
    for (uint32_t i = 0; i < 6; i++) {
      face.d[1] = (f.d[1] & 0xFFFu) | (f.base() + i * faceBytes);
      if (res[i]) {
        uint64_t v = res[i]->version | (1ull << 63);
        if (c.face[i] == v) continue;
        c.face[i] = v;
        if (res[i]->tex.pixelFormat != pf) continue;
        if (static int told = 0; res[i]->swapped && told++ < 4)  // (HandsOver leaves square ones out)
          PS_LOG("metal", "cube face %08X was handed over: red and blue exchanged", face.base());
        EndEncoder();  // the draw is redone in a new pass (see DrawPrimitives)
        if (scaleX_ != scale_) {  // drawn wider than tall: the face's part, resampled square
          MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
          rp.colorAttachments[0].texture = c.tex;
          rp.colorAttachments[0].slice = i;
          rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
          rp.colorAttachments[0].storeAction = MTLStoreActionStore;
          MeasurePass(rp, "cube face resampled");
          id<MTLRenderCommandEncoder> e = [cmd_ renderCommandEncoderWithDescriptor:rp];
          [e setRenderPipelineState:UtilityPipeline("resample_ps", pf, MTLPixelFormatInvalid)];
          float uv[2] = {std::min(1.f, float(SX(w)) / float(res[i]->tex.width)),
                         std::min(1.f, float(SY(h)) / float(res[i]->tex.height))};
          [e setFragmentBytes:uv length:sizeof uv atIndex:0];
          [e setFragmentTexture:res[i]->tex atIndex:0];
          [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
          [e endEncoding];
          dirty_ = true;
          continue;
        }
        id<MTLBlitCommandEncoder> b = [cmd_ blitCommandEncoder];
        [b copyFromTexture:res[i]->tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                sourceSize:MTLSizeMake(std::min<NSUInteger>(cw, res[i]->tex.width), std::min<NSUInteger>(cw, res[i]->tex.height), 1)
                 toTexture:c.tex destinationSlice:i destinationLevel:0
         destinationOrigin:MTLOriginMake(0, 0, 0)];
        [b endEncoding];
        dirty_ = true;
        continue;
      }
      if (cw != w) continue;  // (a memory face of a cube drawn at the resolution scale)
      uint64_t hsh = HashMem(face) & ~(1ull << 63);
      if (c.face[i] == hsh) continue;
      c.face[i] = hsh;
      std::vector<uint8_t> data;
      uint32_t rowBytes = 0, bw, bh, bpb;
      if (bcData && UntileTexture(mem_, face, data, bw, bh, bpb)) {
        rowBytes = bw * bpb;
      } else if (pf == MTLPixelFormatRGBA16Float) {
        DecodedTexture dt;
        if (!DecodeTexture(mem_, face, dt)) continue;
        data.resize(size_t(w) * h * 8);
        uint16_t* o = reinterpret_cast<uint16_t*>(data.data());
        for (size_t k = 0; k < size_t(w) * h * 4; k++) o[k] = FloatToHalf(dt.rgba[k]);
        rowBytes = w * 8;
      } else {
        continue;  // a memory face of a resolved cube in another format
      }
      if (!synced && (encoder_ || dirty_ || InFlight())) {  // queued work may still sample the old faces
        bool hadEncoder = encoder_ != nil;
        g_work.texSyncs++;
        Sync();
        if (hadEncoder) needPassRestart_ = true;
        synced = true;
      }
      [c.tex replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 slice:i withBytes:data.data()
               bytesPerRow:rowBytes bytesPerImage:0];
    }
    static int logged = 0;
    if (logged++ < 8)
      PS_LOG("metal", "cube map %08X: %ux%u fmt %u, faces from %s", f.base(), w, h, f.format(),
             res[0] ? "resolves" : "memory");
    return c.view;
  }

  void EvictTextures() {
    texGen_++;
    for (auto it = textures_.begin(); it != textures_.end();) {
      if (frame_ - it->second.lastUsed > 1200) it = textures_.erase(it);
      else ++it;
    }
    for (auto it = cubes_.begin(); it != cubes_.end();) {
      if (frame_ - it->second.lastUsed > 1200) it = cubes_.erase(it);
      else ++it;
    }
  }

  id<MTLSamplerState> Sampler(const TextureFetch& f) {
    uint64_t key = (uint64_t(f.d[0]) & 0x7FFC00) | (uint64_t((f.d[3] >> 19) & 0x3F) << 32) |
                   (uint64_t((f.d[4] >> 2) & 0xFF) << 40);  // (filters, mip_min/max_level)
    auto it = samplers_.find(key);
    if (it != samplers_.end()) return it->second;
    MTLSamplerDescriptor* d = [MTLSamplerDescriptor new];
    d.sAddressMode = AddressMode(f.clamp(0));
    d.tAddressMode = AddressMode(f.clamp(1));
    d.rAddressMode = AddressMode(f.clamp(2));
    d.magFilter = f.magFilter() == 1 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    d.minFilter = f.minFilter() == 1 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    // Mips as the fetch constant asks: point, linear, or the base map only.
    uint32_t mf = f.mipFilter();
    d.mipFilter = mf == 0 ? MTLSamplerMipFilterNearest : mf == 2 ? MTLSamplerMipFilterNotMipmapped : MTLSamplerMipFilterLinear;
    d.lodMinClamp = float(f.mipMinLevel());
    d.lodMaxClamp = float(std::max(f.mipMinLevel(), f.mipMaxLevel()));
    // Extended Mipmaps: past the game's last level, to the texture's last (only
    // where the game uses mips: a texture with one level has no others).
    if (extendMips_ && f.mipMaxLevel() > 0) d.lodMaxClamp = FLT_MAX;
    // The setting's anisotropy where the game filters linearly (point-sampled
    // textures, such as lookups and the HUD's, stay exact).
    if (f.minFilter() == 1) d.maxAnisotropy = aniso_;
    id<MTLSamplerState> s = [dev_ newSamplerStateWithDescriptor:d];
    samplers_[key] = s;
    return s;
  }

  // Returns each slot's size class (DrawnSize, 2 bits a slot).
  // What each stage's texture slot last resolved to (fetch constant -> texture,
  // sampler) and what it has bound in the current render encoder. Lookups
  // repeat only when the fetch constant changes or texGen_ does (a resolve,
  // a new frame: the times a lookup's answer can change); Metal binds only
  // when the texture or sampler differs from what the encoder has.
  struct TexSlot {
    uint32_t d[6] = {};
    uint32_t dimension = 0;
    uint64_t gen = 0;  // (texGen_ at the lookup; 0: never)
    DrawnSize drawn = DrawnSize::kGuest;
    id<MTLTexture> tex = nil;
    id<MTLSamplerState> sampler = nil;
    uint64_t boundPass = 0;
    id<MTLTexture> boundTex = nil;
    id<MTLSamplerState> boundSampler = nil;
  };
  TexSlot slots_[2][16];
  // The state the current render encoder has (DrawPrimitives sets only what differs).
  struct EncState {
    uint64_t pass = 0;
    id<MTLRenderPipelineState> pipe = nil;
    id<MTLDepthStencilState> depthState = nil;
    bool viewport = false, scissorSet = false, blendSet = false, sysSet = false;
    uint32_t placeX = 0, placeY = 0;  // the viewport's corner
    int32_t scissor[4] = {};
    int cull = -1, winding = -1, clip = -1;
    int64_t stencilRef = -1;
    uint32_t blend[4] = {};
    id<MTLBuffer> mem = nil, buf3 = nil;
    id<MTLBuffer> constBuf[3] = {nil, nil, nil};
    uint32_t constOffset[3] = {UINT32_MAX, UINT32_MAX, UINT32_MAX};
    MslSystem sys{};
  };
  EncState es_;
  uint64_t texGen_ = 1, passSerial_ = 1;
  uint64_t frameAlreadyBoundHits_ = 0;  // GPU thread only; publish once per swap.
  uint64_t frameCropBlitsAvoided_ = 0;

  uint32_t BindTextures(const std::vector<MslTexture>& list, bool fragment) {
    uint32_t classes = 0;
    for (size_t i = 0; i < list.size() && i < 16; i++) {
      const uint32_t* fetchWords = &regs_->v[SHADER_CONSTANT_FETCH_00_0 + list[i].fetchIndex * 6];
      TexSlot& c = slots_[fragment ? 1 : 0][i];
      bool cacheHit = c.gen == texGen_ && c.dimension == list[i].dimension && memcmp(c.d, fetchWords, sizeof c.d) == 0;
      if (cacheHit) {
        g_work.texSlotHits++;
        // Compare the owning slot references directly, before ARC takes temporary references.
        if (encoder_ && c.boundPass == passSerial_ && c.boundTex == c.tex && c.boundSampler == c.sampler) {
          classes |= uint32_t(c.drawn) << (2 * i);
          g_work.texBindsSkipped++;
          frameAlreadyBoundHits_++;
          continue;
        }
      }
      id<MTLTexture> t = nil;
      id<MTLSamplerState> s = nil;
      if (cacheHit) {
        t = c.tex;
        s = c.sampler;
      } else {
        TextureFetch f;
        memcpy(f.d, fetchWords, sizeof f.d);
        DrawnSize drawn = DrawnSize::kGuest;
        // The bound texture must be of the type the shader declares (2D, 3D or cube).
        if (list[i].dimension <= 1 && !f.is3D()) {
          t = GetTexture(f);
          if (t && f.type() == 2)
            if (const ResolveEntry* e = LiveResolve(f)) drawn = e->size;
        } else if (list[i].dimension == 2 && f.is3D()) {
          t = GetTexture(f);
        } else if (list[i].dimension == 3) {
          t = GetCube(f);
        }
        if (!t) t = Dummy(list[i].dimension <= 1 ? 1 : list[i].dimension);
        s = Sampler(f);
        memcpy(c.d, f.d, sizeof c.d);
        c.dimension = list[i].dimension;
        c.gen = texGen_;  // (after the lookup: it may have dropped a stale resolve)
        c.drawn = drawn;
        c.tex = t;
        c.sampler = s;
        g_work.texSlotLookups++;
      }
      classes |= uint32_t(c.drawn) << (2 * i);
      if (encoder_ && passResolveDest_ && t && (t == passResolveDest_ || t.parentTexture == passResolveDest_))
        passReadsDest_ = true;  // (the spare: not read, as nothing has it; only if something kept it)
      if (c.boundPass == passSerial_ && c.boundTex == t && c.boundSampler == s && encoder_) {
        g_work.texBindsSkipped++;
        continue;
      }
      c.boundPass = encoder_ ? passSerial_ : 0;  // (none: this draw is redone in a new pass)
      c.boundTex = t;
      c.boundSampler = s;
      if (fragment) {
        [encoder_ setFragmentTexture:t atIndex:i];
        [encoder_ setFragmentSamplerState:s atIndex:i];
      } else {
        [encoder_ setVertexTexture:t atIndex:i];
        [encoder_ setVertexSamplerState:s atIndex:i];
      }
    }
    return classes;
  }

  // ------------------------------------------------------------ indices
  // The draw's indices in Metal's byte order; false to draw without. Most of
  // a race's index buffers never change (~500 in use, 1-6 new a frame), so
  // they are converted once into a pool. Ones the game keeps writing go
  // through the upload arena at each draw instead: watching their pages would
  // cost a fault at every write. (The arena may wrap: the caller redoes the
  // draw then, as for constants.)
  bool Indices(const DrawCall& d, uint32_t count, id<MTLBuffer> __strong& buf, uint32_t& offset) {
    constexpr uint32_t kMaxRewrites = 4;
    const bool i32 = d.index32();
    const uint32_t bytes = count * (i32 ? 4 : 2), base = d.indexBase & 0x1FFFFFFF;
    if (bytes > kIndexPoolSize) return false;
    const uint64_t key = uint64_t(base) | uint64_t(d.indexEndian & 3) << 29 | uint64_t(i32) << 31 | uint64_t(count) << 32;
    IndexEntry& e = indices_[key];
    if (e.watchSeq) {
      if (rt::WatchUnchanged(base, bytes, e.watchSeq)) {
        buf = e.buf;
        offset = e.offset;
        return !e.restart;
      }
      e.watchSeq = 0;
      e.rewrites++;
    }
    g_work.indexConverts++;
    g_work.indexBytes += bytes;
    if (e.rewrites < kMaxRewrites) {
      const uint64_t seq = rt::WatchSeq();
      if (rt::WatchProtect(base, bytes)) {  // (before reading: a write from here on is seen)
        if (!indexPool_ || indexPos_ + bytes > kIndexPoolSize) {
          // A new pool: the old one lives until the draws using it are done.
          indexPool_ = [dev_ newBufferWithLength:kIndexPoolSize options:MTLResourceStorageModeShared];
          indexPos_ = 0;
          indices_.clear();  // (e is gone: made again below)
          if (!indexPool_) return false;
        }
        IndexEntry& n = indices_[key];
        n.restart = !ConvertIndices(mem_, base, count, i32, d.indexEndian, static_cast<uint8_t*>(indexPool_.contents) + indexPos_);
        n.buf = buf = indexPool_;
        n.offset = offset = indexPos_;
        n.watchSeq = seq;
        indexPos_ += (bytes + 15) & ~15u;
        return !n.restart;
      }
    }
    offset = Reserve(bytes);
    buf = upload_[arena_];
    return ConvertIndices(mem_, base, count, i32, d.indexEndian, Arena(offset));
  }
  static constexpr uint32_t kIndexPoolSize = 8u << 20;
  std::unordered_map<uint64_t, IndexEntry> indices_;
  id<MTLBuffer> indexPool_ = nil;
  uint32_t indexPos_ = 0;

  // ------------------------------------------------------------ draws
  // The same draw again, in a new pass.
  void Redo(const DrawCall& d, bool depthOnly) {
    const bool was = std::exchange(redoing_, true);
    DrawPrimitives(d, depthOnly);
    redoing_ = was;
  }
  bool redoing_ = false;
  void DrawPrimitives(const DrawCall& d, bool depthOnly) {
    PhaseTimer pt(kPhaseDraws);
    const RegisterFile& r = *regs_;
    SizeOf size(drawnSize_, SizeClass(r[RB_SURFACE_INFO] & 0x3FFF));
    PrimitiveType prim = d.prim();
    uint32_t n = d.count();
    MTLPrimitiveType mt = MTLPrimitiveTypeTriangle;
    HostPrimMode pm = HostPrimMode::kDirect;
    uint32_t hostCount = n;
    switch (prim) {
      case PrimitiveType::kPointList: mt = MTLPrimitiveTypePoint; break;
      case PrimitiveType::kLineList: mt = MTLPrimitiveTypeLine; break;
      case PrimitiveType::kLineStrip: mt = MTLPrimitiveTypeLineStrip; break;
      case PrimitiveType::kTriangleList: hostCount = n / 3 * 3; break;
      case PrimitiveType::kTriangleStrip: mt = MTLPrimitiveTypeTriangleStrip; break;
      case PrimitiveType::kTriangleFan: pm = HostPrimMode::kFanToList; hostCount = n >= 3 ? (n - 2) * 3 : 0; break;
      case PrimitiveType::kQuadList: pm = HostPrimMode::kQuadToList; hostCount = n / 4 * 6; break;
      case PrimitiveType::kRectangleList: pm = HostPrimMode::kRectToList; hostCount = n / 3 * 6; break;
      default: {
        static int w = 0;
        if (w++ < 10) PS_LOG("metal", "primitive type %u not drawn", uint32_t(prim));
        return;
      }
    }
    if (!hostCount) return;
    if (!depthOnly && night::Active() && night::Moment::View(r) && night_.when.Due(r)) NightLight(&d);

    // Targets.
    uint32_t si = r[RB_SURFACE_INFO], pitch = si & 0x3FFF;
    if (!pitch) return;
    int32_t sx0, sy0, sx1, sy1;
    Scissor(sx0, sy0, sx1, sy1);
    // World geometry outside the shadow map being drawn is left out (shadow_cull.h).
    bool inParts = false;
    if (SizeClass(pitch) == DrawnSize::kShadow) {
      shadow_.draws++;
      if (depthOnly && d.vs->hash == ShadowCull::kWorldShader) {
        inParts = cull_.Visible(d, mem_, sx0, sy0, sx1, sy1, frame_, WriteWatch{}, cullParts_);
        if (!redoing_) {  // (a draw made again in a new pass counts once)
          g_work.worldDraws++;
          g_work.worldIndices += hostCount;
          if (!inParts) g_work.worldUnjudged++, g_work.worldDrawn += hostCount;
          for (const ShadowCull::Part& p : cullParts_) g_work.worldDrawn += p.count;
        }
        if (inParts && cullParts_.empty()) {
          g_work.worldLeftOut++;
          return;
        }
      }
    }
    uint32_t needH = uint32_t(sy1);
    const uint32_t msaa = (si >> 16) & 3;
    uint32_t colorMask = 0, writeMasks[4] = {};
    RenderTarget* color[4] = {};
    // Anti-aliasing: the pass's sample count, one for all its attachments.
    uint32_t samples = PassSamples(r[RB_SURFACE_INFO]);
    if (samples > 1 && !depthOnly) {
      uint32_t cm = r[RB_COLOR_MASK];
      for (uint32_t i = 0; i < 4; i++) {
        if (!((cm >> (4 * i)) & 0xF) || !(d.ps->colorTargetMask & (1u << i))) continue;
        uint32_t ci = r[i == 0 ? RB_COLOR_INFO : RB_COLOR1_INFO + i - 1];
        if (!MultisampleFormat(ColorTargetFormat((ci >> 16) & 0xF))) samples = 1;
      }
    }
    uint32_t dc = r[RB_DEPTHCONTROL];
    bool useDepth = (dc & 3) != 0;
    // A pass has the rows all its attachments can have (those near the end of
    // EDRAM are capped lower): no more than that is made of any of them.
    if (useDepth) needH = std::min(needH, TargetMaxRows(r[RB_DEPTH_INFO] & 0xFFF, pitch, 0, true, msaa));
    if (!depthOnly) {
      uint32_t cm = r[RB_COLOR_MASK];
      for (uint32_t i = 0; i < 4; i++) {
        if (!((cm >> (4 * i)) & 0xF) || !(d.ps->colorTargetMask & (1u << i))) continue;
        uint32_t ci = r[i == 0 ? RB_COLOR_INFO : RB_COLOR1_INFO + i - 1];
        needH = std::min(needH, TargetMaxRows(ci & 0xFFF, pitch, (ci >> 16) & 0xF, false, msaa));
      }
      for (uint32_t i = 0; i < 4; i++) {
        uint32_t m = (cm >> (4 * i)) & 0xF;
        if (!m || !(d.ps->colorTargetMask & (1u << i))) continue;
        uint32_t ci = r[i == 0 ? RB_COLOR_INFO : RB_COLOR1_INFO + i - 1];
        color[i] = &Target(ci & 0xFFF, pitch, (ci >> 16) & 0xF, false, needH, samples);
        colorMask |= 1u << i;
        writeMasks[i] = m;
      }
    }
    RenderTarget* depth = useDepth ? &Target(r[RB_DEPTH_INFO] & 0xFFF, pitch, 0, true, needH, samples) : nullptr;
    if (!colorMask && !depth) return;  // (writes nothing)
    if (depth) depth->msaa = msaa;
    // A shadow map that goes straight into its place in the texture the game copies it to (ShadowPlan).
    const bool inPlace = depth && DrawInPlace(*depth, !colorMask && (depthOnly || !(r[SQ_PROGRAM_CNTL] & (1u << 18))));
    id<MTLTexture> depthTex = inPlace ? shadow_.next : depth ? depth->tex : nil;
    const uint32_t placeX = inPlace ? shadow_.parts[shadow_.at].col : 0, placeY = inPlace ? shadow_.parts[shadow_.at].row : 0;
    // The pass covers the smallest attachment's rows (all have those needed).
    uint32_t passH = UINT32_MAX;
    for (auto* c : color)
      if (c) passH = std::min(passH, c->height);
    if (depth) passH = std::min(passH, depth->height);
    // Without depth, but the open pass has these colour targets and a depth
    // target: it stays open (edram_targets.h).
    bool keepDepth = !depth && encoder_ && !needPassRestart_ && passDepth_ && DrawsOnWithDepth(needH, passH, passH_);
    for (uint32_t i = 0; i < 4 && keepDepth; i++)
      keepDepth = color[i] ? passColor_[i] == color[i]->tex && !color[i]->owed : !passColor_[i];
    // No colour written, but the open pass has this depth target and colour targets: it stays open too.
    bool keepColor = !colorMask && depth && encoder_ && !needPassRestart_ && passDepth_ == depth->tex && !depth->owed &&
                     DrawsOnWithColour(needH, passH_);
    if (keepColor) {
      keepColor = false;
      for (uint32_t i = 0; i < 4; i++) keepColor |= passColor_[i] != nil;
    }

    // Shaders.
    uint64_t shadersT0 = PhaseNow();
    VsInfo& vs = const_cast<VsInfo&>(VertexFunction(*d.vs));
    bool points = mt == MTLPrimitiveTypePoint;
    if (points && !vs.fnPoints) vs.fnPoints = Compile(vs.msl, d.vs->hash, "vertex shader (points)", true);
    id<MTLFunction> vsFn = points ? vs.fnPoints : vs.fn;
    MslPixelOptions po;
    po.interpolatorMask = d.vs->interpolatorMask;
    po.colorMask = colorMask;
    po.depthWrite = depth && (dc & 4);
    po.alphaTest = AlphaTests(r[RB_COLORCONTROL]);
    uint32_t pc = r[SQ_PROGRAM_CNTL];
    po.paramGenReg = (pc & (1u << 18)) ? ((r[SQ_CONTEXT_MISC] >> 8) & 0xFF) : 0xFF;
    // (depth only: no pixel shader, SetDepthOnly. Undercover's solid objects go into the shadow maps so, with a
    // shader left set that discards by a texture: until 0.1.0-3 it ran, and parts of their shadows were gone)
    static const PixelVariant kNoPixelShader{};
    const PixelVariant& ps = depthOnly ? kNoPixelShader : PixelFunction(*d.ps, po);
    if (!vsFn || ps.failed) {
      dropped_[0]++;
      return;
    }

    // A single window covers all guest physical memory; no draw-range scan needed.
    const Window* win = &windows_[0];
    if (windows_.size() > 1) {
      uint32_t lo = UINT32_MAX, hi = 0;
      for (uint32_t i = 0; i < 96; i++) {
        if (!(d.vs->vertexFetchMask[i / 32] & (1u << (i % 32)))) continue;
        VertexFetch vf{r[SHADER_CONSTANT_FETCH_00_0 + i * 2], r[SHADER_CONSTANT_FETCH_00_0 + i * 2 + 1]};
        uint32_t a = vf.address() & 0x1FFFFFFF;
        lo = std::min(lo, a);
        hi = std::max(hi, a + vf.sizeDwords() * 4);
      }
      if (d.sourceSelect() == 0) {
        uint32_t a = d.indexBase & 0x1FFFFFFF;
        lo = std::min(lo, a);
        hi = std::max(hi, a + n * (d.index32() ? 4 : 2));
      }
      if (lo != UINT32_MAX) {
        win = nullptr;
        for (const Window& w : windows_)
          if (lo >= w.base && hi <= w.base + w.size) {
            win = &w;
            break;
          }
        if (!win) {
          static int warned = 0;
          if (warned++ < 10) PS_LOG("metal", "draw data %08X-%08X spans memory windows; skipped", lo, hi);
          dropped_[1]++;
          return;
        }
      }
    }

    // Pipeline.
    PipelineDesc pd;
    pd.vs = d.vs->hash;
    pd.ps = d.ps->hash;
    pd.interpolatorMask = po.interpolatorMask;
    pd.colorMask = po.colorMask;
    pd.depthWrite = PixelBits(po);
    pd.paramGenReg = po.paramGenReg;
    for (uint32_t i = 0; i < 4; i++) {
      id<MTLTexture> attached = color[i] ? color[i]->tex : keepColor ? passColor_[i] : nil;
      pd.colorFormat[i] = uint32_t(attached ? attached.pixelFormat : MTLPixelFormatInvalid);
      pd.writeMask[i] = writeMasks[i];
      pd.blend[i] = r[i == 0 ? RB_BLENDCONTROL0 : RB_BLENDCONTROL1 + i - 1];
    }
    pd.depth = depth || keepDepth ? 1 : 0;
    pd.topology = mt == MTLPrimitiveTypePoint ? 1 : mt == MTLPrimitiveTypeLine || mt == MTLPrimitiveTypeLineStrip ? 2 : 3;
    pd.samples = samples;
    pd.alphaToCoverage = samples > 1 && colorMask && ((r[RB_COLORCONTROL] >> 4) & 1);  // ALPHA_TO_MASK_ENABLE
    if (depthOnly) SetDepthOnly(pd);
    id<MTLRenderPipelineState> pipe = lastPipeline_;
    if (!pipe || memcmp(&pd, &lastPipelineDesc_, sizeof pd) != 0) {
      pipe = Pipeline(pd, vsFn, ps.fn, *d.vs, *d.ps);
      if (pipe) {
        lastPipelineDesc_ = pd;
        lastPipeline_ = pipe;
      }
    }
    g_phaseNs[kPhaseShaders].fetch_add(PhaseNow() - shadersT0, std::memory_order_relaxed);
    if (!pipe) {
      dropped_[2]++;
      return;
    }

    // Pass. Clears owed to its targets are done as it begins (edram_targets.h).
    RenderTarget* att[5] = {color[0], color[1], color[2], color[3], depth};
    OwedClearIn clearIn[5] = {};
    bool owed = false;
    for (uint32_t i = 0; i < 5; i++) {
      if (!att[i] || !att[i]->owed) continue;
      clearIn[i] = PlaceOwedClear(att[i]->owed, att[i]->width, att[i]->height, passH, i == 0 || i == 4);
      if (clearIn[i] == OwedClearIn::kOwnPass) SettleClear(*att[i]);
      else owed = true;
    }
    bool same = !owed && encoder_ && !needPassRestart_ && (keepDepth || passDepth_ == depthTex);
    for (uint32_t i = 0; i < 4 && same && !keepColor; i++) same = passColor_[i] == (color[i] ? color[i]->tex : nil);
    if (keepDepth) g_work.depthKept++;
    if (keepColor) g_work.colorKept++;
    if (!same) {
      EndEncoder();
      needPassRestart_ = false;
      MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
      // The pass covers its area only (the smallest attachment's rows): the
      // GPU loads and stores nothing outside it, and leaves it as it was.
      rp.renderTargetWidth = inPlace ? depthTex.width : SX(std::max(pitch, 16u));
      rp.renderTargetHeight = inPlace ? depthTex.height : SY(passH);
      auto onLoad = [&](uint32_t i) { return att[i]->owed && clearIn[i] == OwedClearIn::kLoad; };
      for (uint32_t i = 0; i < 4; i++) {
        if (!color[i]) continue;
        const float* v = color[i]->owed.v;
        rp.colorAttachments[i].texture = color[i]->tex;
        rp.colorAttachments[i].loadAction = onLoad(i) ? MTLLoadActionClear : MTLLoadActionLoad;
        rp.colorAttachments[i].clearColor = MTLClearColorMake(v[0], v[1], v[2], v[3]);
        rp.colorAttachments[i].storeAction = MTLStoreActionUnknown;  // finalized by EndEncoder
        passColor_[i] = color[i]->tex;
      }
      if (depth) {
        const bool first = inPlace && !shadow_.begun;  // (all of the texture is cleared to what its first map is)
        if (first) {
          shadow_.begun = true;
          shadow_.clear = shadow_.mapClear;
          shadow_.stencil = shadow_.mapStencil;
        }
        rp.depthAttachment.texture = depthTex;
        rp.depthAttachment.loadAction = first || onLoad(4) ? MTLLoadActionClear : MTLLoadActionLoad;
        rp.depthAttachment.clearDepth = first ? shadow_.clear : depth->owed.v[0];
        rp.depthAttachment.storeAction = MTLStoreActionUnknown;
        rp.stencilAttachment.texture = depthTex;
        rp.stencilAttachment.loadAction = first || onLoad(4) ? MTLLoadActionClear : MTLLoadActionLoad;
        rp.stencilAttachment.clearStencil = first ? shadow_.stencil : depth->owed.stencil;
        rp.stencilAttachment.storeAction = MTLStoreActionUnknown;
        passDepth_ = depthTex;
      }
      PlanInPassResolve(rp, color, depth);
      rp.visibilityResultBuffer = countBuf_;
      if (measuring_) {
        const RenderTarget* first = nullptr;
        uint32_t nColor = 0;
        for (uint32_t i = 0; i < 4; i++)
          if (color[i]) nColor++, first = first ? first : color[i];
        std::string kind = std::string("draws to ") + TargetDesc(first ? first : depth);
        if (nColor > 1) kind += " (" + std::to_string(nColor) + " colour)";
        if (inPlace) kind = "draws to the shadow maps in place";
        else if (!nColor) kind += " depth only";
        else if (depth) kind += " + depth";
        MeasurePass(rp, std::move(kind), true);
      }
      encoder_ = [cmd_ renderCommandEncoderWithDescriptor:rp];
      for (uint32_t i = 0; i < 5; i++) {  // (colour before depth: its quad must not write depth)
        if (!att[i] || !att[i]->owed) continue;
        if (onLoad(i)) {
          g_work.clearsLoaded++;
        } else {
          DrawOwedClear(encoder_, color, depth, i == 4, passH, samples);
          g_work.clearsDrawn++;
        }
        att[i]->owed = {};
      }
      passSerial_++;  // (a new encoder: nothing bound yet)
      g_work.passes++;
      if (pitch >= 1280 && depth && colorMask) g_work.racePasses++;
      passW_ = pitch;
      passH_ = passH;
      dirty_ = true;
    }
    if (inPlace && shadow_.owesClear) {  // (its place was cleared with the whole texture, unless to something else)
      shadow_.owesClear = false;
      if (shadow_.mapClear != shadow_.clear || shadow_.mapStencil != shadow_.stencil) {
        [encoder_ setViewport:(MTLViewport){0, 0, double(depthTex.width), double(depthTex.height), 0, 1}];
        depth->owed = {shadow_.shape.width, shadow_.shape.height, shadow_.mapStencil, {shadow_.mapClear, 0, 0, 0}};
        DrawOwedClear(encoder_, color, depth, true, passH, samples, placeX, placeY);
        depth->owed = {};
        passSerial_++;  // (its state and buffers replaced those of this pass's draws: all set again)
        g_work.clearsDrawn++;
      }
    }
    id<MTLRenderCommandEncoder> e = encoder_;
    // Render state is set only where it differs from what this pass's encoder
    // already has (a new encoder starts from nothing: es_ resets with it).
    EncState& es = es_;
    if (es.pass != passSerial_) {
      es = EncState{};
      es.pass = passSerial_;
    }
    if (es.pipe != pipe) {
      [e setRenderPipelineState:pipe];
      es.pipe = pipe;
    } else {
      g_work.stateSkips++;
    }
    id<MTLDepthStencilState> dss = DepthState(depth != nullptr);
    if (es.depthState != dss) {
      [e setDepthStencilState:dss];
      es.depthState = dss;
    } else {
      g_work.stateSkips++;
    }

    // Fixed function state.
    if (!es.viewport || es.placeX != placeX || es.placeY != placeY) {
      [e setViewport:(MTLViewport){double(SX(placeX)), double(SY(placeY)), double(SX(passW_)), double(SY(passH_)), 0, 1}];
      es.viewport = true;
      es.placeX = placeX;
      es.placeY = placeY;
    }
    int32_t x0 = std::min<int32_t>(sx0, passW_), y0 = std::min<int32_t>(sy0, passH_);
    int32_t x1 = std::min<int32_t>(sx1, passW_), y1 = std::min<int32_t>(sy1, passH_);
    if (inPlace) {  // (what the surface has beside the map isn't copied: the next map is there)
      x1 = std::min<int32_t>(x1, int32_t(shadow_.shape.width));
      y1 = std::min<int32_t>(y1, int32_t(shadow_.shape.height));
    }
    if (x1 <= x0 || y1 <= y0) return;
    x0 += int32_t(placeX), x1 += int32_t(placeX), y0 += int32_t(placeY), y1 += int32_t(placeY);
    if (!es.scissorSet || es.scissor[0] != x0 || es.scissor[1] != y0 || es.scissor[2] != x1 || es.scissor[3] != y1) {
      SetScissor(e, x0, y0, x1, y1);
      es.scissorSet = true;
      es.scissor[0] = x0;
      es.scissor[1] = y0;
      es.scissor[2] = x1;
      es.scissor[3] = y1;
    }
    uint32_t mc = r[PA_SU_SC_MODE_CNTL];
    bool triangles = mt == MTLPrimitiveTypeTriangle || mt == MTLPrimitiveTypeTriangleStrip;
    MTLCullMode cull = MTLCullModeNone;
    if (triangles && pm != HostPrimMode::kRectToList) {
      if ((mc & 3) == 1) cull = MTLCullModeFront;
      else if ((mc & 3) == 2) cull = MTLCullModeBack;
    }
    int winding = (mc & 4) ? 1 : 0;
    int clip = (r[PA_CL_CLIP_CNTL] & (1u << 16)) ? 1 : 0;
    if (es.cull != int(cull)) {
      [e setCullMode:cull];
      es.cull = int(cull);
    }
    if (es.winding != winding) {
      [e setFrontFacingWinding:winding ? MTLWindingClockwise : MTLWindingCounterClockwise];
      es.winding = winding;
    }
    if (es.clip != clip) {
      [e setDepthClipMode:clip ? MTLDepthClipModeClamp : MTLDepthClipModeClip];
      es.clip = clip;
    }
    uint32_t srm = r[RB_STENCILREFMASK], srmBf = r[0x210C];
    int64_t stencilRef = int64_t((srm & 0xFF) | ((((dc & 0x80) ? srmBf : srm) & 0xFF) << 8));
    if (es.stencilRef != stencilRef) {
      [e setStencilFrontReferenceValue:srm & 0xFF backReferenceValue:((dc & 0x80) ? srmBf : srm) & 0xFF];
      es.stencilRef = stencilRef;
    }
    if (!es.blendSet || memcmp(es.blend, &r.v[RB_BLEND_RED], sizeof es.blend) != 0) {
      [e setBlendColorRed:r.F(RB_BLEND_RED) green:r.F(RB_BLEND_RED + 1) blue:r.F(RB_BLEND_RED + 2) alpha:r.F(RB_BLEND_RED + 3)];
      memcpy(es.blend, &r.v[RB_BLEND_RED], sizeof es.blend);
      es.blendSet = true;
    }

    // Constants: a block is uploaded again only when a constant this draw's
    // shaders read has a new value, and then only the ones they read
    // (const_upload.h; b3 uploaded from a block's start to the last constant
    // read whenever any in between changed: ~16-26 MiB a frame in a race).
    uint64_t constT0 = PhaseNow();
    ConstUse use = vs.msl.use;
    use |= ps.use;
    for (uint32_t b = 0; b < 3; b++) {
      const ConstBlock& k = kConstBlocks[b];
      const uint32_t* regs = &r.v[k.reg];
      if (use.block[b].Empty() || const_[b].Holds(k, use.block[b], regs, r.constGen[b])) continue;
      uint32_t off = Reserve(use.block[b].End() * k.unitDwords * 4);  // (may start the arena over, dropping the copies)
      g_work.constUploadBytes += const_[b].Write(k, use.block[b], regs, r.constGen[b], Arena(off), off);
      g_work.constUploads++;
      if (!encoder_ || needPassRestart_) {  // the arena wrapped: a sync ended the pass, redo this draw in a new one
        g_phaseNs[kPhaseConstants].fetch_add(PhaseNow() - constT0, std::memory_order_relaxed);
        wraps_++;
        Redo(d, depthOnly);
        return;
      }
    }
    g_phaseNs[kPhaseConstants].fetch_add(PhaseNow() - constT0, std::memory_order_relaxed);
    // Triangles with guest indices are drawn with them: the GPU then shades a
    // vertex once for the triangles around it that share it. The shader gets
    // the index as its vertex id, so it sees an unindexed draw.
    bool indexed = d.sourceSelect() == 0 && (prim == PrimitiveType::kTriangleList || prim == PrimitiveType::kTriangleStrip);
    id<MTLBuffer> indexBuf = nil;
    uint32_t indexOff = 0;
    if (indexed) {
      indexed = Indices(d, hostCount, indexBuf, indexOff);
      if (!encoder_ || needPassRestart_) {  // the arena wrapped: redo in a new pass
        wraps_++;
        Redo(d, depthOnly);
        return;
      }
    }
    e = encoder_;
    if (es.pass != passSerial_) {  // (a sync for the upload began a new pass: the redo above handles it)
      es = EncState{};
      es.pass = passSerial_;
    }
    if (es.mem != win->buf) {
      [e setVertexBuffer:win->buf offset:0 atIndex:0];
      [e setFragmentBuffer:win->buf offset:0 atIndex:0];
      es.mem = win->buf;
    }
    for (uint32_t b = 0; b < 3; b++) {
      NSUInteger at = kConstBlocks[b].index;
      // (nothing read from this block: any valid offset will do)
      const uint32_t off = const_[b].offset() == ConstSnapshot::kNone ? 0 : const_[b].offset();
      if (es.constBuf[b] != upload_[arena_]) {
        [e setVertexBuffer:upload_[arena_] offset:off atIndex:at];
        [e setFragmentBuffer:upload_[arena_] offset:off atIndex:at];
        es.constBuf[b] = upload_[arena_];
        es.constOffset[b] = off;
      } else if (es.constOffset[b] != off) {
        [e setVertexBufferOffset:off atIndex:at];
        [e setFragmentBufferOffset:off atIndex:at];
        es.constOffset[b] = off;
      } else {
        g_work.stateSkips++;
      }
    }

    MslSystem sys{};
    uint32_t vte = r[PA_CL_VTE_CNTL];
    float xs = (vte & 1) ? r.F(PA_CL_VPORT_XSCALE) : 1.f, xo = (vte & 2) ? r.F(PA_CL_VPORT_XOFFSET) : 0.f;
    float ys = (vte & 4) ? r.F(PA_CL_VPORT_YSCALE) : 1.f, yo = (vte & 8) ? r.F(PA_CL_VPORT_YOFFSET) : 0.f;
    float zs = (vte & 16) ? r.F(PA_CL_VPORT_ZSCALE) : 1.f, zo = (vte & 32) ? r.F(PA_CL_VPORT_ZOFFSET) : 0.f;
    if (mc & (1u << 16)) {
      uint32_t wo = r[PA_SC_WINDOW_OFFSET];
      xo += float(int32_t(wo << 17) >> 17);
      yo += float(int32_t((wo >> 16) << 17) >> 17);
    }
    float half = (r[PA_SU_VTX_CNTL] & 1) ? 0.f : 0.5f;
    float W = float(passW_), H = float(passH_);
    sys.ndcScale[0] = 2.f * xs / W;
    sys.ndcOffset[0] = 2.f * (xo + half) / W - 1.f;
    sys.ndcScale[1] = -2.f * ys / H;
    sys.ndcOffset[1] = 1.f - 2.f * (yo + half) / H;
    sys.ndcScale[2] = zs;
    sys.ndcOffset[2] = zo;
    sys.flags = ((vte >> 8) & 1 ? kSysXyDivided : 0) | ((vte >> 9) & 1 ? kSysZDivided : 0) |
                ((vte >> 10) & 1 ? kSysWNotReciprocal : 0);
    sys.primMode = uint32_t(pm);
    if (indexed) {
      sys.indexInfo = 2u << 4;  // (the vertex id is the index already)
    } else {
      sys.indexBase = d.indexBase & 0x1FFFFFFF;
      sys.indexInfo = (d.index32() ? 1 : 0) | ((d.indexEndian & 3) << 1) | (d.sourceSelect() << 4);
    }
    sys.indexOffset = int32_t(r[VGT_INDX_OFFSET]);
    uint32_t cc = r[RB_COLORCONTROL];
    sys.alphaTest = cc & 0xF;
    sys.alphaRef = r.F(RB_ALPHA_REF);
    uint32_t psz = r[0x2280];
    sys.pointSize = float(std::max(psz & 0xFFFF, psz >> 16)) / 8.f;  // 12.4 half size -> diameter
    sys.rtSize[0] = W;
    sys.rtSize[1] = H;
    for (uint32_t i = 0; i < 4; i++) sys.colorScale[i] = color[i] ? ColorTargetScale(color[i]->format) : 1.f;
    sys.memBase = win->base;
    sys.resScale = ScaleX();
    sys.resScaleY = ScaleY();
    for (uint32_t i = 0; i < 4; i++) sys.texScale[i][0] = ScaleX(DrawnSize(i)), sys.texScale[i][1] = ScaleY(DrawnSize(i));
    if (d.sourceSelect() == 1 && d.immediateDwords) {
      es.buf3 = nil;  // (index 3 now holds something else)
      if (d.immediateDwords * 4 <= 4096) {
        [e setVertexBytes:d.immediate length:d.immediateDwords * 4 atIndex:3];
      } else {
        uint32_t off = Upload(d.immediate, d.immediateDwords * 4);
        if (!encoder_ || needPassRestart_) {  // the arena wrapped: redo in a new pass
          wraps_++;
          Redo(d, depthOnly);
          return;
        }
        [e setVertexBuffer:upload_[arena_] offset:off atIndex:3];
      }
    } else if (es.buf3 != win->buf) {
      [e setVertexBuffer:win->buf offset:0 atIndex:3];
      es.buf3 = win->buf;
    }
    {
      PhaseTimer tt(kPhaseTextures);
      sys.texClass[0] = BindTextures(vs.textures, false);
      sys.texClass[1] = BindTextures(ps.textures, true);
    }
    if (needPassRestart_ || !encoder_) {  // a texture upload had to sync: redo in a new pass
      Redo(d, depthOnly);
      return;
    }
    if (es.pass != passSerial_) {  // (can't happen: a new pass above redoes the draw)
      es = EncState{};
      es.pass = passSerial_;
    }
    if (!es.sysSet || memcmp(&es.sys, &sys, sizeof sys) != 0) {
      [encoder_ setVertexBytes:&sys length:sizeof sys atIndex:2];
      [encoder_ setFragmentBytes:&sys length:sizeof sys atIndex:2];
      es.sys = sys;
      es.sysSet = true;
    } else {
      g_work.stateSkips++;
    }
    CountDraw(msaa, samples);
    if (indexed && inParts) {
      for (const ShadowCull::Part& p : cullParts_)
        [encoder_ drawIndexedPrimitives:mt
                             indexCount:p.count
                              indexType:MTLIndexTypeUInt16
                            indexBuffer:indexBuf
                      indexBufferOffset:indexOff + p.first * 2];
      g_work.indexedDraws++;
    } else if (indexed) {
      [encoder_ drawIndexedPrimitives:mt
                           indexCount:hostCount
                            indexType:d.index32() ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                          indexBuffer:indexBuf
                    indexBufferOffset:indexOff];
      g_work.indexedDraws++;
    } else {
      [encoder_ drawPrimitives:mt vertexStart:0 vertexCount:hostCount];
    }
    draws_++;
    g_work.draws++;
    if (curRec_ >= 0) passRecs_[curRec_].draws++;
    if (!depthOnly && indexed && !inParts && night::Active() && !night_.when.Lit() && night::Moment::View(r) && night::Moment::Solid(r))
      KeepCaster(d, vs, sys, win->buf, indexBuf, indexOff, hostCount, mt);
  }

  // ------------------------------------------------------------ headlights and street lamps (night_lights.h)
  // A solid draw of the 3D view, as it was made: drawn again as the lights see it. Its constants stay in the arena until the frame
  // after the next (Reserve sees to a wrap).
  struct ViewPipe {
    std::atomic<int> state{0};  // 0 being made, 1 there, 2 failed
    id<MTLRenderPipelineState> pipe = nil;
    std::vector<MslTexture> textures;  // of its pixel shader
  };
  struct Caster {
    std::shared_ptr<ViewPipe> pipe;
    id<MTLBuffer> mem, arena, index;
    uint32_t constOff[3], indexOff, count;
    MTLIndexType type;
    MTLPrimitiveType prim;
    MslSystem sys;
    std::vector<std::pair<id<MTLTexture>, id<MTLSamplerState>>> textures;
  };
  struct NightState {
    night::Moment when;
    std::vector<Caster> casters;
    std::unordered_map<uint64_t, std::shared_ptr<ViewPipe>> pipes;
    bool found = false;                  // this frame's lights are known
    bool ready = false, begun = false;   // uniforms and views hold for this frame; its maps have been cleared
    uint32_t across = 0, down = 0;       // the draws' viewport, in guest pixels
    night::Frame frame;
    night::Uniforms uniforms;
    night::View views[night::kViews];
    id<MTLTexture> maps = nil;
    id<MTLLibrary> lib = nil;
    std::map<std::pair<uint32_t, uint32_t>, id<MTLRenderPipelineState>> light;  // (colour format, samples)
    id<MTLDepthStencilState> depth = nil;
    dispatch_queue_t queue = nil;
    bool failed = false, layers = false;
  } night_;

  // Whether this frame has such lights, told by the first of the view's draws whose constants have the frame's matrix.
  bool NightFrame(const MslSystem& sys) {
    if (night_.found) return night_.frame.beams || night_.frame.lamps;
    if (!night::Find(reinterpret_cast<const float*>(&regs_->v[kConstBlocks[0].reg]), night_.frame)) return false;
    night_.found = true;
    night_.across = passW_, night_.down = passH_;
    night_.ready = night::SetUp(night_.frame, sys.ndcScale, sys.ndcOffset, night_.uniforms, night_.views);
    return night_.frame.beams || night_.frame.lamps;
  }

  void KeepCaster(const DrawCall& d, const VsInfo& vs, const MslSystem& sys, id<MTLBuffer> mem, id<MTLBuffer> index, uint32_t indexOff, uint32_t count,
                  MTLPrimitiveType prim) {
    if (!NightFrame(sys) || !night_.ready || (!(night_.frame.beamShadow && night_.frame.beams) && !night_.frame.shadowed)) return;
    if (!vs.textures.empty() || (prim != MTLPrimitiveTypeTriangle && prim != MTLPrimitiveTypeTriangleStrip)) return;
    // (drawn to another depth range or place: not of the same view)
    if (sys.ndcScale[0] != night_.uniforms.ndc[0] || sys.ndcScale[1] != night_.uniforms.ndc[1]) return;
    const bool tested = AlphaTests((*regs_)[RB_COLORCONTROL]);
    std::shared_ptr<ViewPipe>& pipe = night_.pipes[Mix(d.vs->hash, tested ? d.ps->hash : 0)];
    if (!pipe) pipe = MakeViewPipe(*d.vs, tested ? d.ps : nullptr);
    if (pipe->state.load(std::memory_order_acquire) != 1) {
      g_work.nightWaiting++;
      return;
    }
    Caster c{pipe, mem, upload_[arena_], index, {}, indexOff, count, d.index32() ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16, prim, sys, {}};
    for (uint32_t b = 0; b < 3; b++) c.constOff[b] = es_.constOffset[b] == UINT32_MAX ? 0 : es_.constOffset[b];
    c.sys.texClass[1] = 0;
    for (const MslTexture& want : pipe->textures) {  // (as BindTextures has them for this draw: the same fetch constants)
      const uint32_t* words = &regs_->v[SHADER_CONSTANT_FETCH_00_0 + want.fetchIndex * 6];
      const TexSlot* slot = nullptr;
      for (const TexSlot& s : slots_[1])
        if (s.tex && s.dimension == want.dimension && !memcmp(s.d, words, sizeof s.d)) slot = &s;
      if (!slot) return;
      if (c.textures.size() < 16) c.sys.texClass[1] |= uint32_t(slot->drawn) << (2 * c.textures.size());
      c.textures.emplace_back(slot->tex, slot->sampler);
    }
    night_.casters.push_back(std::move(c));
  }

  // Shaders and pipeline for a caster, made beside the game: until they are there it throws no shadow.
  std::shared_ptr<ViewPipe> MakeViewPipe(const Shader& vs, const Shader* ps) {
    auto out = std::make_shared<ViewPipe>();
    if (!night_.queue)
      night_.queue = dispatch_queue_create("night lights", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));
    MslShader v = GenerateViewsMsl(vs, !ps), p;
    if (ps) {
      MslPixelOptions o;
      o.interpolatorMask = vs.interpolatorMask;
      o.alphaTest = true;
      p = GeneratePixelMsl(*ps, o);
      out->textures = p.textures;
    }
    const uint64_t vsKey = vs.hash, psKey = ps ? ps->hash : 0;
    const bool pixel = ps != nullptr;
    id<MTLDevice> dev = dev_;
    dispatch_async(night_.queue, ^{
      @autoreleasepool {
        MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = CompileMsl(dev, v, false, vsKey, "vertex shader (a light's view)", nullptr);
        if (pixel) d.fragmentFunction = CompileMsl(dev, p, false, psKey, "pixel shader (a light's view)", nullptr);
        d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        d.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;
        NSError* err = nil;
        if (d.vertexFunction && (!pixel || d.fragmentFunction)) out->pipe = [dev newRenderPipelineStateWithDescriptor:d error:&err];
        if (!out->pipe)
          PS_LOG("metal", "lights: no pipeline for %016llX %016llX: %s", (unsigned long long)vsKey, (unsigned long long)psKey,
                 err ? err.localizedDescription.UTF8String : "a shader failed");
        out->state.store(out->pipe ? 1 : 2, std::memory_order_release);
      }
    });
    return out;
  }

  // The casters kept so far, into the lights' maps. (Outside of a pass.)
  void DrawNightMaps() {
    std::vector<Caster> casters;
    casters.swap(night_.casters);
    if (!night_.ready || !NightSetUp() || !night_.layers || (casters.empty() && night_.begun)) return;
    struct ViewArg {
      float m[4][4];
      uint32_t layer[4];
    } views[night::kViews];
    NSUInteger n = 0, layers = 1;
    for (int i = 0; i < night::kViews; i++) {
      if (i ? i > night_.frame.shadowed : !(night_.frame.beams && night_.frame.beamShadow)) continue;
      memcpy(views[n].m, night_.views[i].m, sizeof views[n].m);
      views[n++].layer[0] = uint32_t(i);
      layers = NSUInteger(i) + 1;
    }
    if (!n) return;
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.depthAttachment.texture = night_.maps;
    rp.depthAttachment.loadAction = night_.begun ? MTLLoadActionLoad : MTLLoadActionClear;
    rp.depthAttachment.clearDepth = 1;
    rp.depthAttachment.storeAction = MTLStoreActionStore;
    rp.renderTargetArrayLength = layers;
    night_.begun = true;
    if (measuring_) MeasurePass(rp, "headlights' and lamps' shadows (" + std::to_string(n) + " maps, " + std::to_string(casters.size()) + " draws)");
    id<MTLRenderCommandEncoder> e = [cmd_ renderCommandEncoderWithDescriptor:rp];
    [e setDepthStencilState:night_.depth];
    [e setCullMode:MTLCullModeNone];
    [e setVertexBytes:views length:n * sizeof(ViewArg) atIndex:6];
    id<MTLRenderPipelineState> pipe = nil;
    id<MTLBuffer> mem = nil, arena = nil;
    uint32_t off[3] = {};
    for (const Caster& c : casters) {
      if (c.pipe->pipe != pipe) [e setRenderPipelineState:pipe = c.pipe->pipe];
      const bool pixel = c.pipe->textures.size() > 0;
      if (c.mem != mem) {
        mem = c.mem;
        [e setVertexBuffer:mem offset:0 atIndex:0];
        [e setVertexBuffer:mem offset:0 atIndex:3];
        [e setFragmentBuffer:mem offset:0 atIndex:0];
      }
      for (uint32_t b = 0; b < 3; b++) {
        if (c.arena == arena && off[b] == c.constOff[b]) continue;
        off[b] = c.constOff[b];
        [e setVertexBuffer:c.arena offset:off[b] atIndex:kConstBlocks[b].index];
        [e setFragmentBuffer:c.arena offset:off[b] atIndex:kConstBlocks[b].index];
      }
      arena = c.arena;
      [e setVertexBytes:&c.sys length:sizeof c.sys atIndex:2];
      if (pixel) [e setFragmentBytes:&c.sys length:sizeof c.sys atIndex:2];
      for (NSUInteger i = 0; i < c.textures.size(); i++) {
        [e setFragmentTexture:c.textures[i].first atIndex:i];
        [e setFragmentSamplerState:c.textures[i].second atIndex:i];
      }
      [e drawIndexedPrimitives:c.prim indexCount:c.count indexType:c.type indexBuffer:c.index indexBufferOffset:c.indexOff instanceCount:n];
    }
    [e endEncoding];
    dirty_ = true;
    g_work.nightCasters += casters.size();
    g_work.nightMaps += n;
  }

  bool NightSetUp() {
    if (night_.failed) return false;
    if (night_.maps) return true;
    NSError* err = nil;
    MTLCompileOptions* o = [MTLCompileOptions new];
    o.fastMathEnabled = NO;  // (a depth of the sky's divides by nothing)
#define NIGHT_LIGHTS_SHARE(...) #__VA_ARGS__
    const std::string source = std::string(night::kMetalHead) + NIGHT_LIGHTS_CODE + night::kMetalTail;
#undef NIGHT_LIGHTS_SHARE
    night_.lib = [dev_ newLibraryWithSource:@(source.c_str()) options:o error:&err];
    night_.layers = [dev_ supportsFamily:MTLGPUFamilyApple5];
    MTLTextureDescriptor* t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                width:night::kMapSize
                                                                               height:night::kMapSize
                                                                            mipmapped:NO];
    t.textureType = MTLTextureType2DArray;
    t.arrayLength = night::kViews;
    t.storageMode = MTLStorageModePrivate;
    t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    MTLDepthStencilDescriptor* d = [MTLDepthStencilDescriptor new];
    d.depthCompareFunction = MTLCompareFunctionLess;
    d.depthWriteEnabled = YES;
    night_.depth = [dev_ newDepthStencilStateWithDescriptor:d];
    night_.maps = [dev_ newTextureWithDescriptor:t];
    night_.failed = !night_.lib || !night_.maps;
    PS_LOG("metal", "headlights and street lamps: %s, shadows %s", night_.failed ? (err ? err.localizedDescription.UTF8String : "no room") : "ready",
           night_.layers ? "yes" : "no (this GPU can't draw to several maps at once)");
    return !night_.failed;
  }

  // The lights go over the picture: its colour is read and made brighter, its depth and the maps are read. `d` is the draw that
  // comes after (nil: a copy).
  void NightLight(const DrawCall* d) {
    night_.when.Done();
    if (!night_.found || !night_.ready || !(night_.frame.beams || night_.frame.lamps) || !NightSetUp()) {
      night_.casters.clear();
      return;
    }
    const RegisterFile& r = *regs_;
    SizeOf size(drawnSize_, DrawnSize::kPicture);
    const uint32_t pitch = r[RB_SURFACE_INFO] & 0x3FFF, ci = r[RB_COLOR_INFO], fmt = (ci >> 16) & 0xF, rows = 720;
    uint32_t samples = PassSamples(r[RB_SURFACE_INFO]);
    if (!MultisampleFormat(ColorTargetFormat(fmt))) samples = 1;
    RenderTarget& colour = Target(ci & 0xFFF, pitch, fmt, false, rows, samples);
    RenderTarget& depth = Target(r[RB_DEPTH_INFO] & 0xFFF, pitch, 0, true, rows, samples);
    if (!colour.tex || !depth.tex || colour.owed || depth.owed) {
      night_.casters.clear();
      return;
    }
    EndEncoder();
    if (!night_.layers) night_.casters.clear(), night_.frame.shadowed = 0, night_.frame.beamShadow = false;
    DrawNightMaps();
    night::Uniforms& u = night_.uniforms;
    if (!night_.begun) {  // (no map was drawn: nothing to look into)
      u.beamF[3] = 0;
      for (auto& l : u.lamp) l.more[1] = 0;
    }
    const auto key = std::make_pair(uint32_t(colour.tex.pixelFormat), samples);
    __strong id<MTLRenderPipelineState>& pipe = night_.light[key];
    if (!pipe) {
      MTLRenderPipelineDescriptor* pd = [MTLRenderPipelineDescriptor new];
      pd.vertexFunction = [night_.lib newFunctionWithName:@"night_vs"];
      pd.fragmentFunction = [night_.lib newFunctionWithName:samples > 1 ? @"night_fs_ms" : @"night_fs"];
      pd.colorAttachments[0].pixelFormat = colour.tex.pixelFormat;
      pd.colorAttachments[0].writeMask = MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue;
      pd.rasterSampleCount = samples;
      NSError* err = nil;
      pipe = [dev_ newRenderPipelineStateWithDescriptor:pd error:&err];
      if (!pipe) PS_LOG("metal", "headlights and street lamps: no pipeline: %s", err.localizedDescription.UTF8String), night_.failed = true;
    }
    if (!pipe) return;
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.renderTargetWidth = SX(pitch);
    rp.renderTargetHeight = SY(rows);
    rp.colorAttachments[0].texture = colour.tex;
    rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    if (measuring_) MeasurePass(rp, "headlights' and lamps' light");
    id<MTLRenderCommandEncoder> e = [cmd_ renderCommandEncoderWithDescriptor:rp];
    u.count[2] = 2.f / float(SX(night_.across)), u.count[3] = 2.f / float(SY(night_.down));
    u.count[1] = ColorTargetScale(fmt);
    [e setRenderPipelineState:pipe];
    [e setFragmentBytes:&u length:sizeof u atIndex:0];
    [e setFragmentTexture:depth.tex atIndex:0];
    [e setFragmentTexture:night_.maps atIndex:1];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
    dirty_ = true;
    g_work.passes++;
    g_work.nightLit++;
    if (!d) g_work.nightLate++;
  }

  void NightFrameEnds() {
    if (night::Active() && !night_.casters.empty()) g_work.nightLost++;
    night_.when.FrameEnds();
    night_.casters.clear();
    night_.found = night_.ready = night_.begun = false;
  }

  // A pipeline made here (not prebuilt) is recorded for the next prebuild.
  id<MTLRenderPipelineState> Pipeline(const PipelineDesc& pd, id<MTLFunction> vs, id<MTLFunction> ps, const Shader& vsCode,
                                      const Shader& psCode) {
    uint64_t key = KeyOf(pd);
    auto it = pipelines_.find(key);
    if (it != pipelines_.end()) return it->second;
    NSError* err = nil;
    auto t0 = std::chrono::steady_clock::now();
    id<MTLRenderPipelineState> p = [dev_ newRenderPipelineStateWithDescriptor:PipelineDescriptor(pd, vs, ps) error:&err];
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (!p) PS_LOG("metal", "pipeline %016llX failed: %s", (unsigned long long)key, err.localizedDescription.UTF8String);
    pipelines_[key] = p;
    if (p) {
      RecordPipeline(pd, vsCode, psCode);
      newPipelines_++;
      if (newPipelines_ <= 20 || newPipelines_ % 50 == 0)
        PS_LOG("metal", "new pipeline %016llX in %.1f ms (%u made in game; recorded for the next prebuild)",
               (unsigned long long)key, ms, newPipelines_);
    }
    return p;
  }

  id<MTLDepthStencilState> DepthState(bool hasDepth) {
    const RegisterFile& r = *regs_;
    uint32_t dc = hasDepth ? r[RB_DEPTHCONTROL] : 0;
    uint32_t srm = r[RB_STENCILREFMASK], bf = r[0x210C];
    uint64_t key = (uint64_t(dc) << 32) | (hasDepth && (dc & 1) ? ((srm >> 8) & 0xFFFF) ^ (((bf >> 8) & 0xFFFF) << 16) : 0);
    auto it = depthStates_.find(key);
    if (it != depthStates_.end()) return it->second;
    MTLDepthStencilDescriptor* d = [MTLDepthStencilDescriptor new];
    bool z = dc & 2;
    d.depthCompareFunction = z ? Compare(dc >> 4) : MTLCompareFunctionAlways;
    d.depthWriteEnabled = z && (dc & 4);
    if (dc & 1) {
      auto face = [&](bool back) {
        MTLStencilDescriptor* s = [MTLStencilDescriptor new];
        bool useBf = back && (dc & 0x80);
        s.stencilCompareFunction = Compare(useBf ? dc >> 20 : dc >> 8);
        s.stencilFailureOperation = StencilOp(useBf ? dc >> 23 : dc >> 11);
        s.depthStencilPassOperation = StencilOp(useBf ? dc >> 26 : dc >> 14);
        s.depthFailureOperation = StencilOp(useBf ? dc >> 29 : dc >> 17);
        uint32_t m = useBf ? bf : srm;
        s.readMask = (m >> 8) & 0xFF;
        s.writeMask = (m >> 16) & 0xFF;
        return s;
      };
      d.frontFaceStencil = face(false);
      d.backFaceStencil = face(true);
    }
    id<MTLDepthStencilState> s = [dev_ newDepthStencilStateWithDescriptor:d];
    depthStates_[key] = s;
    return s;
  }

  // ------------------------------------------------------------ resolves
  // The area the copy or clear in *regs_ takes, in its target; false: none.
  bool ResolveArea(int32_t& x0, int32_t& y0, int32_t& x1, int32_t& y1) {
    const RegisterFile& r = *regs_;
    VertexFetch vf{r[SHADER_CONSTANT_FETCH_00_0], r[SHADER_CONSTANT_FETCH_00_0 + 1]};
    if (vf.type() != 3 || vf.sizeDwords() != 6) return false;
    float half = (r[PA_SU_VTX_CNTL] & 1) ? 0.f : 0.5f;
    int32_t fx[6];
    for (int i = 0; i < 6; i++)
      fx[i] = int32_t(std::lround((AsFloat(mem_.Load32(vf.address() + i * 4, vf.endian())) + half) * 256.f));
    x0 = (std::min({fx[0], fx[2], fx[4]}) + 127) >> 8, y0 = (std::min({fx[1], fx[3], fx[5]}) + 127) >> 8;
    x1 = (std::max({fx[0], fx[2], fx[4]}) + 127) >> 8, y1 = (std::max({fx[1], fx[3], fx[5]}) + 127) >> 8;
    // The resolve quad is in screen space; the window offset moves it into EDRAM.
    int32_t ox = 0, oy = 0;
    if (r[PA_SU_SC_MODE_CNTL] & (1u << 16)) {
      uint32_t wo = r[PA_SC_WINDOW_OFFSET];
      ox = int32_t(wo << 17) >> 17;
      oy = int32_t((wo >> 16) << 17) >> 17;
      x0 += ox; x1 += ox; y0 += oy; y1 += oy;
    }
    int32_t sx0, sy0, sx1, sy1;
    Scissor(sx0, sy0, sx1, sy1);
    x0 = std::clamp(x0, sx0, sx1); x1 = std::clamp(x1, sx0, sx1);
    y0 = std::clamp(y0, sy0, sy1); y1 = std::clamp(y1, sy0, sy1);
    x0 &= ~7; y0 &= ~7;
    x1 = (x1 + 7) & ~7; y1 = (y1 + 7) & ~7;
    uint32_t pitch = r[RB_SURFACE_INFO] & 0x3FFF;
    x1 = std::min(x1, int32_t(pitch & ~7u));
    x0 = std::min(x0, x1);
    return x0 < x1 && y0 < y1;
  }

  // (`released`: a depth copy that waited, see HoldDepthCopy)
  void Resolve(bool released = false) {
    PhaseTimer pt(kPhaseResolves);
    texGen_++;  // (what a fetch reads may now come from this resolve)
    const RegisterFile& r = *regs_;
    uint32_t cc = r[RB_COPY_CONTROL];
    uint32_t src = cc & 7, cmd = (cc >> 20) & 3;
    bool colorClear = (cc >> 8) & 1, depthClear = (cc >> 9) & 1;
    int32_t x0, y0, x1, y1;
    if (!ResolveArea(x0, y0, x1, y1)) return;
    const uint32_t pitch = r[RB_SURFACE_INFO] & 0x3FFF;
    if (SizeClass(pitch) == DrawnSize::kShadow) {
      if (src == 4 && cmd <= 1 && !colorClear && CopyInPlace(x0, y0, x1, y1, depthClear)) return;
      if (src == 4 && cmd <= 1) SeeShadowCopy(x0, y0, x1, y1, depthClear);
      shadow_.draws = 0;
    }
    // Copies must see all producer stores. Only a clear-only packet can defer
    // ending the producer until OweClear knows the exact texture and extent.
    const uint32_t surfSamples = PassSamples(r[RB_SURFACE_INFO]);  // (the targets the pass before it drew to)
    if (cmd <= 1) {
      if (src < 4 && PlannedCopy(src, pitch, uint32_t(y1), surfSamples, x0, y0, x1, y1)) AverageInPass(colorClear);
      if (src == 4 && !released && !colorClear && !depthClear && HoldDepthCopy()) return;
      // A colour copy that also clears all of the depth target: nothing reads
      // the depth just drawn, so it isn't stored.
      id<MTLTexture> unread = nil;
      if (depthClear && src < 4 && passDepth_) {
        RenderTarget& rt = Target(r[RB_DEPTH_INFO] & 0xFFF, pitch, 0, true, uint32_t(y1), surfSamples);
        if (rt.tex == passDepth_ && ClearsAll(x0, y0, x1, y1, rt.width, rt.height)) {
          unread = rt.tex;
          g_work.depthUnstored++;
        }
      }
      EndEncoder(unread);
    }

    if (cmd <= 1 && src < 4) {
      uint32_t ci = r[src == 0 ? RB_COLOR_INFO : RB_COLOR1_INFO + src - 1];
      RenderTarget& rt = Target(ci & 0xFFF, pitch, (ci >> 16) & 0xF, false, uint32_t(y1), surfSamples);
      SettleClear(rt);
      CopyToResolve(rt, x0, y0, x1, y1, false, colorClear);
    } else if (cmd <= 1) {  // depth (shadow maps; the race's depth for its speed effects)
      RenderTarget& rt = Target(r[RB_DEPTH_INFO] & 0xFFF, pitch, 0, true, uint32_t(y1), surfSamples);
      SettleClear(rt);
      CopyToResolve(rt, x0, y0, x1, y1, true);
    }
    if (colorClear && src < 4) {
      uint32_t ci = r[src == 0 ? RB_COLOR_INFO : RB_COLOR1_INFO + src - 1];
      uint32_t fmt = (ci >> 16) & 0xF;
      RenderTarget& rt = Target(ci & 0xFFF, pitch, fmt, false, uint32_t(y1), surfSamples);
      float v[4];
      ClearColor(fmt, r[RB_COLOR_CLEAR], r[RB_COLOR_CLEAR_LO], v);
      OweClear(rt, x0, y0, x1, y1, v);
    }
    if (depthClear) {
      RenderTarget& rt = Target(r[RB_DEPTH_INFO] & 0xFFF, pitch, 0, true, uint32_t(y1), surfSamples);
      uint32_t raw = r[RB_DEPTH_CLEAR];
      float v[4] = {DepthFromRaw(raw >> 8, (r[RB_DEPTH_INFO] >> 16) & 1), 0, 0, 0};
      rt.msaa = (r[RB_SURFACE_INFO] >> 16) & 3;
      OweClear(rt, x0, y0, x1, y1, v, raw & 0xFF);
      ClearOverlappedDepth(rt, y0, y1, v, raw & 0xFF);
    }
    EndEncoder();  // also end the producer for empty or clipped-away clears
  }

  // EDRAM tiles are 80x16 samples: 80x16 pixels without MSAA, 80x8 at 2x, 40x8 at 4x.
  static uint32_t TileW(uint32_t msaa) { return msaa >= 2 ? 40 : 80; }
  static uint32_t TileH(uint32_t msaa) { return msaa >= 1 ? 8 : 16; }
  static uint32_t TilesPerRow(const RenderTarget& t) { return std::max(1u, (t.pitch + TileW(t.msaa) - 1) / TileW(t.msaa)); }

  // On the console, targets are views of one EDRAM: a depth clear also clears
  // any other depth target whose tiles lie inside the cleared ones. Here each
  // target is its own texture, so do that by hand. Undercover relies on it: its
  // quarter-size particle pass (tire smoke, dust) keeps its depth at EDRAM
  // tile 2000, inside the race's 4x MSAA depth (tiles 1024-2047), and never
  // clears it itself. Left stale, its depth rebuild (LEQUAL) kept the nearest
  // depth ever seen, and smoke behind it was cut away.
  void ClearOverlappedDepth(const RenderTarget& rt, int32_t y0, int32_t y1, const float v[4], uint32_t stencil) {
    uint32_t tpr = TilesPerRow(rt), th = TileH(rt.msaa);
    // (a view drawn whole: on the console its strips all clear the same tiles)
    if (const WholeView v = g_wholeView.load(std::memory_order_relaxed); v.pitch == rt.pitch && rt.msaa && y0 == 0)
      y1 = std::min<int32_t>(y1, v.stripRows);
    uint32_t first = rt.baseTile + uint32_t(y0) / th * tpr;
    uint32_t end = std::min(2048u, rt.baseTile + (uint32_t(y1) + th - 1) / th * tpr);
    for (auto& [key, o] : rts_) {
      if (!o.depth || !o.tex || &o == &rt || o.baseTile < first || o.baseTile >= end) continue;
      uint32_t rows = (end - o.baseTile) / TilesPerRow(o) * TileH(o.msaa);
      if (!rows) continue;
      static int logged = 0;
      if (logged++ < 4)
        PS_LOG("metal", "depth clear at tile %u-%u also clears depth target at tile %u (%ux%u rows)", first, end,
               o.baseTile, o.pitch, rows);
      OweClear(o, {o.width, rows, stencil, {v[0], 0, 0, 0}});
    }
  }

  // A resolve's clear of its source: put off until the target is next used
  // (edram_targets.h), unless it starts away from the corner.
  void OweClear(RenderTarget& rt, int32_t x0, int32_t y0, int32_t x1, int32_t y1, const float v[4], uint32_t stencil = 0) {
    x1 = std::min<int32_t>(x1, int32_t(rt.width));
    y1 = std::min<int32_t>(y1, int32_t(rt.height));
    if (x1 <= x0 || y1 <= y0) return;
    const bool corner = x0 == 0 && y0 == 0;
    const bool whole = corner && uint32_t(x1) == rt.width && uint32_t(y1) == rt.height;
    // What the pass before drew is all replaced: it isn't stored.
    EndEncoder(whole ? rt.tex : nil);
    OwedClear c{uint32_t(x1), uint32_t(y1), stencil, {v[0], v[1], v[2], v[3]}};
    if (corner) {
      OweClear(rt, c);
    } else {
      SettleClear(rt);
      ClearRect(rt, x0, y0, x1, y1, v, stencil);
    }
  }

  void OweClear(RenderTarget& t, const OwedClear& c) {
    const ClearMerge m = MergeOwedClear(t.owed, c, t.height);
    if (m == ClearMerge::kKeep) return;
    if (m == ClearMerge::kSettleFirst) SettleClear(t);
    t.owed = c;
  }

  // Does the clear owed to this target now, in a pass of its own.
  void SettleClear(RenderTarget& t) {
    if (!t.owed) return;
    const OwedClear c = t.owed;
    t.owed = {};
    ClearRect(t, 0, 0, int32_t(c.cols), int32_t(c.rows), c.v, c.stencil);
  }

  // Does the clear owed to the first colour target or the depth target as a
  // quad at the start of the pass `e` (a new encoder; the draws after it set all
  // the state they need).
  // (col, row): where the target is in the pass's texture (ShadowPlan)
  void DrawOwedClear(id<MTLRenderCommandEncoder> e, RenderTarget* const color[4], const RenderTarget* depth, bool clearDepth,
                     uint32_t passRows, uint32_t samples, uint32_t col = 0, uint32_t row = 0) {
    const RenderTarget& t = clearDepth ? *depth : *color[0];
    MTLPixelFormat formats[5];
    for (int i = 0; i < 4; i++) formats[i] = color[i] ? color[i]->tex.pixelFormat : MTLPixelFormatInvalid;
    formats[4] = depth ? depth->tex.pixelFormat : MTLPixelFormatInvalid;
    uint64_t key = Mix(Mix(Fnv(formats, sizeof formats), samples), clearDepth ? 2 : 1);
    id<MTLRenderPipelineState> p = utilPipes_[key];
    if (!p) {
      MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
      d.vertexFunction = [util_ newFunctionWithName:@"util_vs"];
      d.fragmentFunction = [util_ newFunctionWithName:clearDepth ? @"clear_depth_ps" : @"clear_color_ps"];
      for (int i = 0; i < 4; i++) {
        d.colorAttachments[i].pixelFormat = formats[i];
        d.colorAttachments[i].writeMask = !clearDepth && i == 0 ? MTLColorWriteMaskAll : MTLColorWriteMaskNone;
      }
      d.depthAttachmentPixelFormat = formats[4];
      d.stencilAttachmentPixelFormat = formats[4];
      d.rasterSampleCount = samples;
      NSError* err = nil;
      p = [dev_ newRenderPipelineStateWithDescriptor:d error:&err];
      if (!p) PS_LOG("metal", "clear pipeline failed: %s", err.localizedDescription.UTF8String);
      utilPipes_[key] = p;
    }
    if (!p) return;
    [e setRenderPipelineState:p];
    if (clearDepth) {
      [e setDepthStencilState:ClearDepthState()];
      [e setStencilReferenceValue:t.owed.stencil];
    }
    SetScissor(e, int32_t(col), int32_t(row), int32_t(col + std::min(t.owed.cols, t.width)), int32_t(row + std::min(t.owed.rows, passRows)));
    [e setFragmentBytes:t.owed.v length:16 atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  }

  // Writes depth and stencil whatever was there.
  id<MTLDepthStencilState> ClearDepthState() {
    if (clearDepthState_) return clearDepthState_;
    MTLDepthStencilDescriptor* dd = [MTLDepthStencilDescriptor new];
    dd.depthCompareFunction = MTLCompareFunctionAlways;
    dd.depthWriteEnabled = YES;
    MTLStencilDescriptor* s = [MTLStencilDescriptor new];
    s.stencilCompareFunction = MTLCompareFunctionAlways;
    s.depthStencilPassOperation = MTLStencilOperationReplace;
    dd.frontFaceStencil = s;
    dd.backFaceStencil = s;
    return clearDepthState_ = [dev_ newDepthStencilStateWithDescriptor:dd];
  }

  static float DepthFromRaw(uint32_t d24, uint32_t format) {
    if (format == 0) return float(d24) / 16777215.f;
    // 20e4 float: 4-bit exponent, 20-bit mantissa.
    uint32_t e = d24 >> 20, m = d24 & 0xFFFFF;
    if (!e) return std::ldexp(float(m), -20 - 14);
    return std::ldexp(1.f + float(m) / 1048576.f, int(e) - 15);
  }

  static void ClearColor(uint32_t fmt, uint32_t hi, uint32_t lo, float v[4]) {
    switch (fmt) {
      case kColor_8_8_8_8: case kColor_8_8_8_8_GAMMA:
        for (int k = 0; k < 4; k++) v[k] = float((hi >> (8 * k)) & 0xFF) / 255.f;
        break;
      case kColor_2_10_10_10: case kColor_2_10_10_10_AS_10_10_10_10:
        for (int k = 0; k < 3; k++) v[k] = float((hi >> (10 * k)) & 0x3FF) / 1023.f;
        v[3] = float(hi >> 30) / 3.f;
        break;
      case kColor_16_16_FLOAT:
        v[0] = HalfToFloat(uint16_t(hi)); v[1] = HalfToFloat(uint16_t(hi >> 16)); v[2] = 0; v[3] = 1;
        break;
      case kColor_16_16_16_16_FLOAT:
        v[0] = HalfToFloat(uint16_t(lo)); v[1] = HalfToFloat(uint16_t(lo >> 16));
        v[2] = HalfToFloat(uint16_t(hi)); v[3] = HalfToFloat(uint16_t(hi >> 16));
        break;
      case kColor_32_FLOAT: v[0] = AsFloat(hi); v[1] = v[2] = 0; v[3] = 1; break;
      case kColor_32_32_FLOAT: v[0] = AsFloat(lo); v[1] = AsFloat(hi); v[2] = 0; v[3] = 1; break;
      case kColor_16_16:
        v[0] = float(int16_t(hi)) / 32767.f; v[1] = float(int16_t(hi >> 16)) / 32767.f; v[2] = 0; v[3] = 1;
        break;
      case kColor_16_16_16_16:
        v[0] = float(int16_t(lo)) / 32767.f; v[1] = float(int16_t(lo >> 16)) / 32767.f;
        v[2] = float(int16_t(hi)) / 32767.f; v[3] = float(int16_t(hi >> 16)) / 32767.f;
        break;
      default:
        for (int k = 0; k < 3; k++) v[k] = float((hi >> (10 * k)) & 0x3FF) / 1023.f;
        v[3] = float(hi >> 30) / 3.f;
        break;
    }
  }

  void ClearRect(RenderTarget& rt, int32_t x0, int32_t y0, int32_t x1, int32_t y1, const float v[4], uint32_t stencil = 0) {
    SizeOf size(drawnSize_, SizeClass(rt.pitch));
    x1 = std::min<int32_t>(x1, int32_t(rt.width));
    y1 = std::min<int32_t>(y1, int32_t(rt.height));
    if (x1 <= x0 || y1 <= y0) return;
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    bool whole = x0 == 0 && y0 == 0 && uint32_t(x1) == rt.width && uint32_t(y1) == rt.height;
    // No intervening GPU operation: the load-action clear below replaces every
    // sample (and both aspects for depth/stencil) of this exact allocation.
    EndEncoder(whole ? rt.tex : nil);
    // A part: the pass covers (0,0)-(x1,y1) only, so the rest isn't loaded and stored.
    rp.renderTargetWidth = SX(uint32_t(x1));
    rp.renderTargetHeight = SY(uint32_t(y1));
    if (rt.depth) {
      rp.depthAttachment.texture = rt.tex;
      rp.depthAttachment.loadAction = whole ? MTLLoadActionClear : MTLLoadActionLoad;
      rp.depthAttachment.clearDepth = v[0];
      rp.depthAttachment.storeAction = MTLStoreActionStore;
      rp.stencilAttachment.texture = rt.tex;
      rp.stencilAttachment.loadAction = whole ? MTLLoadActionClear : MTLLoadActionLoad;
      rp.stencilAttachment.clearStencil = stencil;
      rp.stencilAttachment.storeAction = MTLStoreActionStore;
    } else {
      rp.colorAttachments[0].texture = rt.tex;
      rp.colorAttachments[0].loadAction = whole ? MTLLoadActionClear : MTLLoadActionLoad;
      rp.colorAttachments[0].clearColor = MTLClearColorMake(v[0], v[1], v[2], v[3]);
      rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    }
    if (measuring_) MeasurePass(rp, std::string("clear of part: ") + TargetDesc(&rt));
    id<MTLRenderCommandEncoder> e = [cmd_ renderCommandEncoderWithDescriptor:rp];
    if (!whole) {
      if (rt.depth) {
        [e setRenderPipelineState:UtilityPipeline("clear_depth_ps", MTLPixelFormatInvalid, MTLPixelFormatDepth32Float_Stencil8,
                                                  rt.samples)];
        [e setDepthStencilState:ClearDepthState()];
        [e setStencilReferenceValue:stencil];
      } else {
        [e setRenderPipelineState:UtilityPipeline("clear_color_ps", rt.tex.pixelFormat, MTLPixelFormatInvalid, rt.samples)];
      }
      SetScissor(e, x0, y0, x1, y1);
      [e setFragmentBytes:v length:16 atIndex:0];
      [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    [e endEncoding];
    g_work.clearPasses++;
    dirty_ = true;
  }

  // ------------------------------------------------------------ shadow maps in place (ShadowPlan)
  static bool IsDepth(id<MTLTexture> t) { return t.pixelFormat == MTLPixelFormatDepth32Float_Stencil8; }
  // A depth texture's own channels all hold the depth; the copies' (R32Float) are depth, 0, 0, 1.
  static uint32_t DepthSwizzle(uint32_t swizzle) {
    uint32_t o = 0;
    for (uint32_t i = 0; i < 4; i++) {
      const uint32_t c = (swizzle >> (3 * i)) & 7;
      o |= (c == 1 || c == 2 ? 4u : c == 3 ? 5u : c) << (3 * i);
    }
    return o;
  }
  // Whether a shader gets from a depth texture, through a view, what it gets from the copies: read at its texels,
  // and between them. If not at its texels, the copies stay; if not between them, only what reads so gets a copy.
  void TestDepthReads() {
    SizeOf size(drawnSize_, DrawnSize::kGuest);
    auto make = [&](MTLPixelFormat f, uint32_t w, MTLStorageMode mode) {
      MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:w height:w mipmapped:NO];
      d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
      d.storageMode = mode;
      return [dev_ newTextureWithDescriptor:d];
    };
    auto view = [&](id<MTLTexture> t, uint32_t swizzle) {
      return [t newTextureViewWithPixelFormat:t.pixelFormat
                                  textureType:MTLTextureType2D
                                       levels:NSMakeRange(0, 1)
                                       slices:NSMakeRange(0, 1)
                                      swizzle:Swizzle(swizzle)];
    };
    RenderTarget t;  // 4x4: its left half 0.75, the rest 0.25
    t.tex = make(MTLPixelFormatDepth32Float_Stencil8, 4, MTLStorageModePrivate);
    t.width = t.height = 4;
    t.owed = {2, 4, 3, {0.75f, 0, 0, 0}};
    id<MTLTexture> copy = make(MTLPixelFormatR32Float, 4, MTLStorageModePrivate);
    id<MTLTexture> from[2] = {t.tex ? view(t.tex, DepthSwizzle(0x688)) : nil, copy ? view(copy, 0x688) : nil};  // (x y z w)
    id<MTLTexture> out[4];
    for (auto& o : out) o = make(MTLPixelFormatRGBA32Float, 8, MTLStorageModeShared);
    float got[4][8][8][4] = {};
    if (from[0] && from[1] && out[0] && out[1] && out[2] && out[3] && util_) {
      MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
      rp.depthAttachment.texture = t.tex;
      rp.depthAttachment.loadAction = MTLLoadActionClear;
      rp.depthAttachment.clearDepth = 0.25;
      rp.depthAttachment.storeAction = MTLStoreActionStore;
      rp.stencilAttachment.texture = t.tex;
      rp.stencilAttachment.loadAction = MTLLoadActionClear;
      rp.stencilAttachment.clearStencil = 1;
      rp.stencilAttachment.storeAction = MTLStoreActionDontCare;
      id<MTLRenderCommandEncoder> e = [cmd_ renderCommandEncoderWithDescriptor:rp];
      RenderTarget* const none[4] = {};
      DrawOwedClear(e, none, &t, true, 4, 1);
      [e endEncoding];
      DepthToColour(t.tex, copy, 0, 0, 4, 4, true);
      const float all[2] = {1, 1};
      for (int i = 0; i < 4; i++) PostPass(out[i], i < 2 ? "resample_near_ps" : "resample_ps", from[i & 1], nil, all, sizeof all, false);
      CommitAndWait();
      NewCommandBuffer();
      for (int i = 0; i < 4; i++) [out[i] getBytes:got[i] bytesPerRow:sizeof got[i][0] fromRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0];
    }
    bool near = true;
    float worst = 0;
    for (int y = 0; y < 8; y++)
      for (int x = 0; x < 8; x++) {
        const float want[4] = {x < 4 ? 0.75f : 0.25f, 0, 0, 1};
        near = near && !memcmp(got[0][y][x], want, sizeof want) && !memcmp(got[1][y][x], want, sizeof want);
        for (int c = 0; c < 4; c++) worst = std::max(worst, std::fabs(got[2][y][x][c] - got[3][y][x][c]));
      }
    shadow_.able = near;
    shadow_.between = worst < 1e-6f;
    const float* d = got[0][0][0];
    PS_LOG("metal", "shadow maps: %s (a depth texture reads as %g %g %g %g for 0.75; between texels %s: %g for %g)",
           near ? "drawn straight into their places once two frames are alike" : "copied into their places", d[0], d[1], d[2], d[3],
           shadow_.between ? "as the copies" : "not as the copies, copied for that", got[2][0][3][0], got[3][0][3][0]);
  }

  // A copy of the shadow maps' surface that is made (not in place): what the next frames may do in place.
  void SeeShadowCopy(int32_t x0, int32_t y0, int32_t x1, int32_t y1, bool cleared) {
    if (!shadow_.able) return;
    const RegisterFile& r = *regs_;
    const uint32_t info = r[RB_COPY_DEST_INFO], base = r[RB_COPY_DEST_BASE] & 0x1FFFF000u, fmt = (info >> 7) & 0x3F, dp = r[RB_COPY_DEST_PITCH];
    ShadowPlan::Shape at;
    at.destWidth = dp & 0x3FFF, at.destHeight = (dp >> 16) & 0x3FFF, at.format = fmt;
    at.width = uint32_t(x1), at.height = uint32_t(y1);
    at.tile = r[RB_DEPTH_INFO] & 0xFFF, at.pitch = r[RB_SURFACE_INFO] & 0x3FFF;
    at.key = shadow_.seen.empty() ? base : shadow_.seenShape.key;
    ShadowPlan::Part p{base, 0, 0};
    bool fits = cleared && shadow_.draws && !x0 && !y0 && ((r[RB_SURFACE_INFO] >> 16) & 3) == 0;
    if (shadow_.seen.empty()) {
      shadow_.seenShape = at;
      fits = fits && at.width <= at.destWidth && at.height <= at.destHeight;
    } else {
      const uint32_t bpp = GetFormatInfo(fmt).bytesPerBlock;
      const ResolvePart part = base > at.key ? FindResolvePart(base - at.key, at.destWidth, at.destHeight, bpp, at.width, at.height) : ResolvePart{};
      p.col = part.col, p.row = part.row;
      fits = fits && at == shadow_.seenShape && part.found;
      for (const ShadowPlan::Part& o : shadow_.seen)  // (none over another)
        fits = fits && (p.col >= o.col + at.width || o.col >= p.col + at.width || p.row >= o.row + at.height || o.row >= p.row + at.height);
    }
    if (!fits) shadow_.seenOdd = true;
    shadow_.seen.push_back(p);
  }
  void ShadowFrameEnds() {
    if (shadow_.begun || shadow_.drawing || shadow_.at) BreakShadowPlan("not all of them drawn in a frame");
    if (!shadow_.on && shadow_.able && !shadow_.seenOdd && shadow_.seen.size() >= 2 && shadow_.seen == shadow_.before &&
        shadow_.seenShape == shadow_.shape && shadow_.breaks < 20) {
      shadow_.on = true;
      shadow_.parts = shadow_.seen;
      static int told = 0;
      if (told++ < 8)
        PS_LOG("metal", "shadow maps: %zu of %ux%u drawn straight into %08X (%ux%u) from here on", shadow_.parts.size(), shadow_.shape.width,
               shadow_.shape.height, shadow_.shape.key, shadow_.shape.destWidth, shadow_.shape.destHeight);
    }
    if (!shadow_.on) {
      shadow_.before = shadow_.seenOdd ? std::vector<ShadowPlan::Part>{} : shadow_.seen;
      shadow_.shape = shadow_.seenShape;
    }
    shadow_.seen.clear();
    shadow_.seenOdd = false;
    shadow_.seenShape = {};
  }
  bool ShadowSurface(uint32_t tile, uint32_t pitch) const {
    return shadow_.on && tile == shadow_.shape.tile && pitch == shadow_.shape.pitch;
  }

  // A draw to `depth`: into its map's place? `plain`: it writes nothing but depth, and doesn't ask where it is.
  bool DrawInPlace(RenderTarget& depth, bool plain) {
    if (!ShadowSurface(depth.baseTile, depth.pitch) || depth.samples > 1) return false;
    if (shadow_.drawing) {
      if (plain && !depth.owed && &depth == shadow_.target) return true;
      BreakShadowPlan(plain ? "cleared while drawn" : "a draw of another kind");
      return false;
    }
    SizeOf size(drawnSize_, DrawnSize::kShadow);
    const ShadowPlan::Shape& sh = shadow_.shape;
    const NSUInteger w = SX(sh.destWidth), h = SY(sh.destHeight);
    auto it = resolves_.find(sh.key);
    const bool ready = plain && shadow_.at < shadow_.parts.size() && depth.owed && depth.owed.cols >= sh.width && depth.owed.rows >= sh.height &&
                       it != resolves_.end() && it->second.tex && it->second.size == DrawnSize::kShadow && it->second.width == sh.destWidth &&
                       it->second.height == sh.destHeight && it->second.format == sh.format && it->second.tex.width == w && it->second.tex.height == h;
    if (!ready) {
      BreakShadowPlan("drawn another way");
      return false;
    }
    if (!shadow_.at && (!shadow_.next || shadow_.next.width != w || shadow_.next.height != h)) {
      MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float_Stencil8
                                                                                   width:w
                                                                                  height:h
                                                                               mipmapped:NO];
      d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
      d.storageMode = MTLStorageModePrivate;
      shadow_.next = [dev_ newTextureWithDescriptor:d];
      if (!shadow_.next) {
        shadow_.able = false;
        BreakShadowPlan("no texture");
        return false;
      }
    }
    shadow_.target = &depth;
    shadow_.drawing = shadow_.owesClear = true;
    shadow_.mapClear = depth.owed.v[0];
    shadow_.mapStencil = depth.owed.stencil;
    depth.owed = {};
    return true;
  }

  // The copy in *regs_, of the shadow maps' surface: true when the map is in its place already.
  bool CopyInPlace(int32_t x0, int32_t y0, int32_t x1, int32_t y1, bool cleared) {
    const RegisterFile& r = *regs_;
    const uint32_t tile = r[RB_DEPTH_INFO] & 0xFFF, pitch = r[RB_SURFACE_INFO] & 0x3FFF;
    if (!ShadowSurface(tile, pitch)) return false;
    const ShadowPlan::Shape& sh = shadow_.shape;
    const uint32_t base = r[RB_COPY_DEST_BASE] & 0x1FFFF000u, dp = r[RB_COPY_DEST_PITCH];
    RenderTarget& rt = Target(tile, pitch, 0, true, uint32_t(y1), PassSamples(r[RB_SURFACE_INFO]));
    bool ok = cleared && shadow_.at < shadow_.parts.size() && base == shadow_.parts[shadow_.at].base && !x0 && !y0 && uint32_t(x1) == sh.width &&
              uint32_t(y1) == sh.height && (dp & 0x3FFF) == sh.destWidth && ((dp >> 16) & 0x3FFF) == sh.destHeight &&
              ((r[RB_COPY_DEST_INFO] >> 7) & 0x3F) == sh.format && shadow_.begun && resolves_.count(sh.key);
    if (ok && shadow_.drawing) {
      ok = &rt == shadow_.target && !rt.owed && (!shadow_.owesClear || (shadow_.mapClear == shadow_.clear && shadow_.mapStencil == shadow_.stencil));
    } else if (ok) {  // (nothing was drawn into it: its place is as the texture was cleared)
      ok = rt.owed.cols >= sh.width && rt.owed.rows >= sh.height && rt.owed.v[0] == shadow_.clear && rt.owed.stencil == shadow_.stencil;
      if (ok) rt.owed = {};
    }
    if (!ok) {
      BreakShadowPlan("copied another way");
      return false;
    }
    ResolveEntry& e = resolves_[sh.key];
    if (!shadow_.at) WatchResolved(e, base, sh.destWidth, sh.destHeight);
    e.version++;
    g_work.resolves++;
    g_work.shadowsInPlace++;
    shadow_.draws = 0;
    shadow_.drawing = shadow_.owesClear = false;
    shadow_.target = nullptr;
    shadow_.at++;
    const uint32_t raw = r[RB_DEPTH_CLEAR];
    const float v[4] = {DepthFromRaw(raw >> 8, (r[RB_DEPTH_INFO] >> 16) & 1), 0, 0, 0};
    rt.msaa = (r[RB_SURFACE_INFO] >> 16) & 3;
    OweClear(rt, OwedClear{std::min(uint32_t(x1), rt.width), std::min(uint32_t(y1), rt.height), raw & 0xFF, {v[0], 0, 0, 0}});
    ClearOverlappedDepth(rt, y0, y1, v, raw & 0xFF);
    if (shadow_.at == shadow_.parts.size()) {  // the last: the texture is the copies' destination now
      shadow_.last = true;
      EndEncoder();
      shadow_.last = false;
      id<MTLTexture> old = e.tex;
      e.tex = shadow_.next;
      e.swapped = false;
      shadow_.next = IsDepth(old) ? old : nil;
      shadow_.begun = false;
      shadow_.at = 0;
      if (++shadow_.steady >= 600) shadow_.breaks = shadow_.steady = 0;
      ShadowsChanged(e);
    }
    return true;
  }
  void ShadowsChanged(ResolveEntry& e) {
    e.views.clear();
    e.rawCrops.clear();
    resolveGen_++;
    texGen_++;
  }

  // The game does it another way: the maps drawn so far go where their copies would have put them, one half drawn to
  // its surface, and from here on it is as before (until two frames in a row are alike again).
  void BreakShadowPlan(const char* why) {
    if (!shadow_.on) return;
    static int told = 0;
    if (told++ < 20) PS_LOG("metal", "shadow maps: copied again: %s (map %u%s)", why, shadow_.at, shadow_.drawing ? ", being drawn" : "");
    SizeOf size(drawnSize_, DrawnSize::kShadow);
    const ShadowPlan::Shape& sh = shadow_.shape;
    auto it = resolves_.find(sh.key);
    if (shadow_.begun) {
      EndEncoder();
      if (it != resolves_.end() && it->second.tex && it->second.tex.width == shadow_.next.width && it->second.tex.height == shadow_.next.height)
        for (uint32_t i = 0; i < shadow_.at; i++) {
          const ShadowPlan::Part& p = shadow_.parts[i];
          if (IsDepth(it->second.tex)) CopyDepthPart(shadow_.next, SX(p.col), SY(p.row), it->second.tex, SX(p.col), SY(p.row), SX(sh.width), SY(sh.height));
          else DepthToColour(shadow_.next, it->second.tex, p.col, p.row, sh.width, sh.height, false);
        }
    }
    if (shadow_.drawing) {
      RenderTarget& rt = *shadow_.target;
      if (shadow_.owesClear) {
        if (!rt.owed) rt.owed = {sh.width, sh.height, shadow_.mapStencil, {shadow_.mapClear, 0, 0, 0}};
      } else if (shadow_.begun && rt.tex) {
        const ShadowPlan::Part& p = shadow_.parts[shadow_.at];
        CopyDepthPart(shadow_.next, SX(p.col), SY(p.row), rt.tex, 0, 0, SX(sh.width), SY(sh.height));
      }
    }
    if (it != resolves_.end()) ShadowsChanged(it->second);
    shadow_.on = shadow_.begun = shadow_.drawing = shadow_.owesClear = false;
    shadow_.at = 0;
    shadow_.target = nullptr;
    shadow_.next = nil;
    shadow_.before.clear();
    shadow_.breaks++;
    shadow_.steady = 0;
    g_work.shadowBreaks++;
  }
  void CopyDepthPart(id<MTLTexture> from, uint32_t fx, uint32_t fy, id<MTLTexture> to, uint32_t tx, uint32_t ty, uint32_t w, uint32_t h) {
    w = std::min<uint32_t>({w, uint32_t(from.width) - fx, uint32_t(to.width) - tx});
    h = std::min<uint32_t>({h, uint32_t(from.height) - fy, uint32_t(to.height) - ty});
    id<MTLBlitCommandEncoder> b = [cmd_ blitCommandEncoder];
    [b copyFromTexture:from sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(fx, fy, 0) sourceSize:MTLSizeMake(w, h, 1)
             toTexture:to destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(tx, ty, 0)];
    [b endEncoding];
    dirty_ = true;
  }
  // Part of a depth texture into the same part of a copies' one, as CopyToResolve makes it.
  void DepthToColour(id<MTLTexture> from, id<MTLTexture> to, uint32_t col, uint32_t row, uint32_t w, uint32_t h, bool all) {
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = to;
    rp.colorAttachments[0].loadAction = all ? MTLLoadActionDontCare : MTLLoadActionLoad;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    if (measuring_) MeasurePass(rp, "shadow maps back to copies");
    id<MTLRenderCommandEncoder> e = [cmd_ renderCommandEncoderWithDescriptor:rp];
    [e setRenderPipelineState:UtilityPipeline("copy_depth_ps", to.pixelFormat, MTLPixelFormatInvalid)];
    if (!all) SetScissor(e, int32_t(col), int32_t(row), int32_t(col + w), int32_t(row + h));  // (all: whatever size it has)
    struct { int32_t ox, oy; float scale; uint32_t flags; } args = {0, 0, 1.f, 0};
    [e setFragmentBytes:&args length:sizeof args atIndex:0];
    [e setFragmentTexture:from atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
    dirty_ = true;
  }
  // Before a copy of the shadow maps that is made: their texture is one that copies can go into.
  void ShadowsToColour(const char* why) {
    BreakShadowPlan(why);
    for (auto& [key, e] : resolves_) {
      if (e.size != DrawnSize::kShadow || !e.tex || !IsDepth(e.tex)) continue;
      SizeOf size(drawnSize_, DrawnSize::kShadow);
      EndEncoder();
      MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float
                                                                                   width:e.tex.width
                                                                                  height:e.tex.height
                                                                               mipmapped:NO];
      d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
      d.storageMode = MTLStorageModePrivate;
      id<MTLTexture> t = [dev_ newTextureWithDescriptor:d];
      if (!t) continue;
      DepthToColour(e.tex, t, 0, 0, e.width, e.height, true);
      e.tex = t;
      ShadowsChanged(e);
    }
  }

  // The guest memory under a resolve, for LiveResolve.
  void WatchResolved(ResolveEntry& e, uint32_t base, uint32_t dw, uint32_t dh) {
    TextureFetch probe{};
    probe.d[0] = 2u | (((dw + 31) / 32) << 22) | 0x80000000u;
    probe.d[1] = base | 6u;
    probe.d[2] = (dw - 1) | ((dh - 1) << 13);
    // The guest memory under the resolve, hashed to see the CPU write over it
    // later. Unless it's the same range as last time and nothing has written
    // it since that hash (write watch): then that hash still holds. (Hashing
    // at every resolve was ~3 ms a frame in a race: 25 resolves, ~35 MiB.)
    uint32_t span = TextureSpanBytes(probe);
    bool same = !memcmp(e.memProbe.d, probe.d, sizeof probe.d);
    if (same && e.watchSeq && rt::WatchUnchanged(probe.base(), span, e.watchSeq)) {
      g_work.watchSkips++;
    } else {
      uint64_t seq = rt::WatchSeq();
      bool watched = rt::WatchProtect(probe.base(), span);
      e.memHash = HashMem(probe);
      e.memProbe = probe;
      e.watchSeq = watched ? seq : 0;
    }
    e.checkedFrame = frame_;
  }

  // Copies EDRAM (x0,y0)-(x1,y1) to the same position of the destination.
  // Predicated tiling (the race: three 256-row strips) resolves each strip to
  // the destination base moved down by the strip's rows, and then samples the
  // whole image from the first base; the shadow maps are resolved side by side
  // the same way. So a resolve into part of a target already in the cache goes
  // into that target, at the matching place (resolve_part.h).
  // `cleared`: the resolve clears what it copies afterwards.
  void CopyToResolve(RenderTarget& rt, int32_t x0, int32_t y0, int32_t x1, int32_t y1, bool depth = false, bool cleared = false) {
    const RegisterFile& r = *regs_;
    const DrawnSize drawn = SizeClass(rt.pitch);
    SizeOf size(drawnSize_, drawn);
    uint32_t info = r[RB_COPY_DEST_INFO], base = r[RB_COPY_DEST_BASE] & 0x1FFFF000u;
    uint32_t fmt = (info >> 7) & 0x3F;
    int32_t bias = int32_t(info << 10) >> 26;
    bool swap = (info >> 24) & 1;
    uint32_t dp = r[RB_COPY_DEST_PITCH];
    MTLPixelFormat pf = depth ? MTLPixelFormatR32Float : ResolveDestFormat(fmt);
    uint32_t pitchW = dp & 0x3FFF;
    if (depth && drawn == DrawnSize::kShadow) ShadowsToColour("copied");
    ResolvePart part;  // where this resolve's base is in the parent target
    uint32_t key = base;
    if (uint32_t bpp = GetFormatInfo(fmt).bytesPerBlock; bpp && pitchW) {
      for (auto& [b, pe] : resolves_) {
        if (b >= base || pe.size != drawn || pe.format != fmt || pe.width != pitchW || !pe.tex || pe.tex.pixelFormat != pf) continue;
        part = FindResolvePart(base - b, pe.width, pe.height, bpp, uint32_t(x1), uint32_t(y1));
        if (!part.found) continue;
        key = b;
        break;
      }
    }
    const bool isPart = part.found;  // (a part: not the parent's first pixel)
    int32_t ox = -int32_t(part.col), oy = -int32_t(part.row);  // destination = source - (ox, oy)
    int32_t dx0 = x0 - ox, dy0 = y0 - oy;
    if (depth && drawn == DrawnSize::kPicture && !isPart && !x0 && !y0 && x1 >= 1280 && y1 >= 720) sceneDepth_ = key, sceneDepthFrame_ = frame_;
    ResolveEntry& e = resolves_[key];
    uint32_t dw, dh;
    if (isPart) {
      dw = e.width;
      dh = e.height;
      if (resolves_.count(base)) resolves_.erase(base);  // an older separate copy of this strip
    } else {
      dw = std::max<uint32_t>(pitchW, uint32_t(x1));
      dh = std::max<uint32_t>((dp >> 16) & 0x3FFF, uint32_t(y1));
      if (!e.tex || e.size != drawn || e.width != dw || e.height != dh || e.tex.pixelFormat != pf) {
        e.size = drawn;
        MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf
                                                                                     width:SX(dw)
                                                                                    height:SY(dh)
                                                                                 mipmapped:NO];
        // (not PixelFormatView: its views only reorder channels, which needs no
        // flag, and the flag would turn off Metal's lossless compression)
        d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModePrivate;
        e.tex = [dev_ newTextureWithDescriptor:d];
        e.swapped = false;
        e.width = dw;
        e.height = dh;
        e.format = fmt;
      }
      WatchResolved(e, base, dw, dh);
    }
    e.views.clear();
    e.rawCrops.clear();  // includes writes through a strip's alias into this parent
    e.version++;
    g_work.resolves++;
    resolveGen_++;

    // A 4x colour target copied whole: learned for the next frame's passes on it (PlanInPassResolve); and not
    // copied if its pass has just averaged it into this destination (AverageInPass).
    if (!depth && rt.samples > 1) {
      const bool whole = !isPart && !bias && rt.format != kColor_8_8_8_8_GAMMA && rt.tex && e.tex && rt.tex != e.tex &&
                         ClearsAll(x0, y0, x1, y1, rt.width, rt.height) && dw == rt.width && dh == rt.height &&
                         rt.width != rt.height && rt.tex.pixelFormat == e.tex.pixelFormat &&
                         rt.tex.width == e.tex.width && rt.tex.height == e.tex.height;
      LearnInPassResolve(rt.tex, whole ? e.tex : nil, key);
      if (whole && inPass_.src == rt.tex && inPass_.key == key && inPass_.dest && inPass_.dest != e.tex &&
          inPass_.dest.width == e.tex.width && inPass_.dest.height == e.tex.height &&
          inPass_.dest.pixelFormat == e.tex.pixelFormat && cmdSeq_ - inPass_.seq <= 1) {
        // The spare has it: it becomes the destination's texture, the old one the plan's next spare.
        for (ResolvePlan& p : plans_)
          if (p.spare == inPass_.dest) p.spare = e.tex;
        e.tex = inPass_.dest;
        inPass_ = {};
        e.swapped = swap;  // (averaged as drawn: whatever reads it exchanges red and blue, as for one handed over)
        g_work.resolvedInPass++;
        static int told = 0;
        if (told++ < 8)
          PS_LOG("metal", "resolve %d,%d-%d,%d from tile %u fmt %u (%ux) -> %08X fmt %u (%ux%u) done in its pass, not copied",
                 x0, y0, x1, y1, rt.baseTile, rt.format, rt.samples, base, fmt, dw, dh);
        return;
      }
    }

    // Not copied: the destination takes the target's texture, and the target the
    // destination's old one, which its clear (Resolve) overwrites before any use.
    if (!depth && !isPart && !bias && rt.samples <= 1 && rt.tex && e.tex && rt.tex != e.tex &&
        HandsOver(x0, y0, x1, y1, rt.width, rt.height, dw, dh, cleared) && rt.tex.pixelFormat == e.tex.pixelFormat &&
        rt.tex.width == e.tex.width && rt.tex.height == e.tex.height) {
      std::swap(rt.tex, e.tex);
      e.swapped = swap;
      g_work.handedOver++;
      static int told = 0;
      if (told++ < 12)
        PS_LOG("metal", "resolve %d,%d-%d,%d from tile %u fmt %u -> %08X fmt %u (%ux%u) handed over, not copied", x0, y0, x1, y1,
               rt.baseTile, rt.format, base, fmt, dw, dh);
      return;
    }

    // Clip to the source target (in destination coordinates) and the destination.
    int32_t cx1 = std::min<int32_t>(x1, int32_t(rt.width)) - ox, cy1 = std::min<int32_t>(y1, int32_t(rt.height)) - oy;
    cx1 = std::min<int32_t>(cx1, int32_t(dw));
    cy1 = std::min<int32_t>(cy1, int32_t(dh));
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = e.tex;
    id<MTLTexture> from = rt.tex;
    bool ms = rt.samples > 1;
    if (!depth && inPass_.only && inPass_.src == rt.tex) from = inPass_.dest, ms = false, inPass_ = {};  // (the 4x image wasn't stored)
    const char* fs = ms ? (depth ? "copy_depth_ms_ps" : "copy_ms_ps") : (depth ? "copy_depth_ps" : "copy_ps");
    id<MTLRenderPipelineState> copyPipe = UtilityPipeline(fs, pf, MTLPixelFormatInvalid);
    // Utility triangle: all channels, no blending, depth test or discard.
    // Test the final scaled rectangle against the parent texture, not the pass area.
    bool replacesAll = copyPipe && rt.tex && e.tex && rt.tex != e.tex && cx1 > dx0 && cy1 > dy0 && !isPart &&
                       SX(dx0) == 0 && SY(dy0) == 0 &&
                       SX(uint32_t(cx1)) == e.tex.width && SY(uint32_t(cy1)) == e.tex.height;
    if (replacesAll) e.swapped = false;
    // (into part of a texture handed over: in its order)
    if (e.swapped) swap = !swap;
    rp.colorAttachments[0].loadAction = replacesAll ? MTLLoadActionDontCare : MTLLoadActionLoad;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    if (cx1 > dx0 && cy1 > dy0) {  // (the pass covers (0,0)-(cx1,cy1) of the destination only)
      rp.renderTargetWidth = std::min<NSUInteger>(SX(uint32_t(cx1)), e.tex.width);
      rp.renderTargetHeight = std::min<NSUInteger>(SY(uint32_t(cy1)), e.tex.height);
    }
    if (measuring_) MeasurePass(rp, std::string("resolve copy from ") + TargetDesc(&rt) + (depth ? " depth" : ""));
    id<MTLRenderCommandEncoder> enc = [cmd_ renderCommandEncoderWithDescriptor:rp];
    // (a multisampled source is averaged, as the console's resolve does; depth takes sample 0)
    [enc setRenderPipelineState:copyPipe];
    if (cx1 > dx0 && cy1 > dy0) {
      SetScissor(enc, dx0, dy0, cx1, cy1);
      // (the offset in drawn pixels: from where the copy starts in each)
      struct { int32_t ox, oy; float scale; uint32_t flags; } args = {
          SX(x0) - SX(dx0), SY(y0) - SY(dy0), std::ldexp(1.f, bias),
          (swap ? 1u : 0u) | (rt.format == kColor_8_8_8_8_GAMMA ? 2u : 0u)};
      [enc setFragmentBytes:&args length:sizeof args atIndex:0];
      [enc setFragmentTexture:from atIndex:0];
      [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    [enc endEncoding];
    dirty_ = true;
    static int logged = 0, loggedTiled = 0;
    if (logged++ < 20 || (isPart && loggedTiled++ < 12))
      PS_LOG("metal", "resolve %d,%d-%d,%d from tile %u fmt %u -> %08X fmt %u (%ux%u)%s", x0, y0, x1, y1, rt.baseTile,
             rt.format, base, fmt, dw, dh, isPart ? " (part of an earlier resolve)" : "");
  }

  // Occlusion queries (BeginSampleCount)
  static constexpr uint32_t kCountSlots = 8192;  // (a frame uses a few dozen)
  struct CountSlot { uint32_t slot; double scale; };
  id<MTLBuffer> countBuf_ = nil;
  std::vector<CountSlot> counts_;  // the open query's
  bool counting_ = false;
  uint64_t countPass_ = 0;  // the pass counting now
  uint32_t countNext_ = 0;

  Memory mem_;
  CAMetalLayer* layer_;
  FramePacer pacer_;
  float scale_ = 1;   // resolution scale: host pixels per guest pixel (down; across without "fill")
  float widthFactor_ = 1;  // MetalOptions::widthFactor
  float scaleX_ = 1;  // across: scale_ times widthFactor_
  float shadowScale_ = 1, reflectionScale_ = 1;  // MetalOptions
  DrawnSize drawnSize_ = DrawnSize::kPicture;  // what SX and SY are for
  bool fx_ = false;   // MetalFX Upscaling, to outScale_ (outScaleX_ across)
  float outScale_ = 1, outScaleX_ = 1;
  id<MTLFXSpatialScaler> scaler_ = nil;
  id<MTLTexture> scaled_ = nil;  // the upscaled frame
  uint64_t scalerKey_ = 0;       // the sizes and format scaler_ was made for
  // A ReShade preset (ApplyLook)
  looks::Look look_;
  id<MTLLibrary> lookLib_ = nil;  // nil: none
  std::unordered_map<uint64_t, id<MTLRenderPipelineState>> lookPipes_;
  std::unordered_map<std::string, LookTex> lookTex_;
  LookTex lookFrame_[2];
  id<MTLTexture> lookNone_ = nil, lookTable_ = nil;
  NSUInteger lookW_ = 0, lookH_ = 0;
  float lookAspect_ = 0;
  bool lookFirst_ = true;
  double lookClock_ = 0;
  uint32_t sceneDepth_ = 0;  // the 3D view's depth copy (resolves_), and the frame it was made in
  uint64_t sceneDepthFrame_ = 0;
  AntiAliasing aa_ = AntiAliasing::kOff;
  uint32_t aniso_ = 1;  // samplers' maximum anisotropy (1: off)
  bool extendMips_ = false;
  // GPU times per pass (Log Level Debug): one frame each kMeasureEvery has every render pass's
  // vertex and fragment stages timestamped; logged at the next frame (LogPassTimes).
  static constexpr uint32_t kPassSamples = 4 * 1024, kMeasureEvery = 240;
  struct PassRec {
    std::string kind;
    uint32_t draws = 0;
  };
  id<MTLCounterSampleBuffer> passSamples_ = nil;
  std::vector<PassRec> passRecs_;
  std::vector<id<MTLCommandBuffer>> measuredCbs_;
  int curRec_ = -1;             // the game pass being measured (draws counted)
  bool measuring_ = false;      // this frame's passes are timestamped
  uint64_t measuredFrame_ = 0;  // the frame measured, until logged
  MTLTimestamp gpuBase_ = 0;    // a GPU timestamp and CACurrentMediaTime() at the same time: ticks a second
  double timeBase_ = 0;
  // In-pass resolves (0.1.2): a 4x colour target that the game copies whole into the same destination each frame
  // gets that destination as its pass's resolve texture, and the pass that ends at the copy averages it there.
  // It is averaged into a spare texture of the destination's size and format, which becomes the destination's at the
  // copy (the destination's old one the next spare): the pass may read the destination (the race view's second
  // drawing reads the first's copy), and a prediction that misses writes nothing the game sees.
  struct ResolvePlan {
    id<MTLTexture> src, spare;
    uint32_t destKey = 0;
  };
  std::vector<ResolvePlan> plans_;  // learned from the frame before (LearnInPassResolve)
  int passResolveIdx_ = -1;         // the open pass's attachment with a resolve texture
  id<MTLTexture> passResolveSrc_ = nil, passResolveDest_ = nil;  // (Dest: the plan's spare)
  uint32_t passResolveKey_ = 0;
  bool passReadsDest_ = false;
  bool resolveNow_ = false;  // the pass ends for that copy (EndEncoder: resolve, and store unless inPass_.only)
  struct InPass {
    id<MTLTexture> src, dest;  // (dest: the spare averaged into)
    uint32_t key = 0;
    uint64_t seq = 0;
    bool only = false;  // the 4x image wasn't stored: the average is all there is
  } inPass_;  // averaged at a pass's end, for the copy done now or as the next command
  RegisterFile depthCopyRegs_;  // of a depth copy that waits for the next command (HoldDepthCopy)
  bool depthCopyHeld_ = false;
  uint64_t cmdSeq_ = 0;  // Draw calls (draws, copies, clears), for "the next command"  // Extended Mipmaps (MetalOptions::extendMipmaps)
  bool ms2_ = true, ms4_ = true;  // the device multisamples at 2x / 4x
  id<MTLTexture> post_[5];  // (unused), edges, weights, result, alternate TAA result
  id<MTLTexture> taaHistory_ = nil;
  uint64_t taaFrame_ = 0;
  id<MTLDevice> dev_;
  id<MTLCommandQueue> queue_;
  id<MTLCommandBuffer> cmd_;
  id<MTLCommandBuffer> last_;  // the last one committed
  id<MTLCommandBuffer> prevFrame_;  // the last frame's present (one frame in flight)
  id<MTLComputePipelineState> probePipe_;
  id<MTLBuffer> probeOut_;
  std::chrono::steady_clock::time_point lastProbe_{};
  uint64_t prevSeq_ = 0;
  uint64_t submitted_ = 0;     // command buffers committed
  std::shared_ptr<SignalQueue> signals_ = std::make_shared<SignalQueue>();
  id<MTLRenderCommandEncoder> encoder_;
  id<MTLLibrary> util_;
  id<MTLLibrary> aaLib_;  // anti-aliasing shaders (kAaSource)
  id<MTLBuffer> upload_[2];  // per frame (frame N's while N+1 is prepared)
  uint32_t arena_ = 0;
  id<MTLDepthStencilState> clearDepthState_;
  id<MTLTexture> passColor_[4];
  id<MTLTexture> passDepth_;
  id<MTLTexture> dummy_[4];
  std::vector<Window> windows_;
  BOOL bc_;
  const RegisterFile* regs_ = nullptr;
  uint32_t uploadPos_ = 0, passW_ = 0, passH_ = 0, compiled_ = 0;
  ConstSnapshot const_[3];  // each constant block's latest copy in the arena
  bool dirty_ = false, needPassRestart_ = false;
  std::vector<std::function<void()>> held_;  // fences of the open pass (HoldsFence), in order
  uint32_t dropped_[3] = {}, wraps_ = 0;  // since the last stats line
  uint64_t frame_ = 0, draws_ = 0;
  std::unordered_map<uint64_t, RenderTarget> rts_;
  std::unordered_map<uint32_t, ResolveEntry> resolves_;
  ShadowPlan shadow_;
  ShadowCull cull_;
  std::vector<ShadowCull::Part> cullParts_;  // the draw's at hand
  std::unordered_map<uint64_t, CubeEntry> cubes_;
  uint64_t resolveGen_ = 0;  // bumped by every resolve
  std::unordered_map<uint64_t, TexEntry> textures_;
  std::unordered_map<uint64_t, id<MTLSamplerState>> samplers_;
  // (shared with the prebuild and later sessions)
  std::unordered_map<uint64_t, id<MTLFunction>>& functions_ = Store().functions;
  std::unordered_map<uint64_t, VsInfo>& vsInfo_ = Store().vsInfo;
  std::unordered_map<uint64_t, PixelVariant>& psInfo_ = Store().psInfo;
  std::unordered_map<uint64_t, id<MTLRenderPipelineState>>& pipelines_ = Store().pipelines;
  PipelineDesc lastPipelineDesc_{};
  id<MTLRenderPipelineState> lastPipeline_ = nil;  // lookup cache, not the current encoder binding
  uint32_t newPipelines_ = 0;
  std::unordered_map<uint64_t, id<MTLRenderPipelineState>> utilPipes_;
  std::unordered_map<uint64_t, id<MTLDepthStencilState>> depthStates_;
};

}  // namespace

// Sample counts a mode draws with (bit n: n samples).
uint32_t SampleCounts(AntiAliasing aa) {
  switch (aa) {
    case AntiAliasing::kGame: return (1u << 1) | (1u << 2) | (1u << 4);
    case AntiAliasing::kMsaa4: return (1u << 1) | (1u << 4);
    default: return 1u << 1;
  }
}

size_t CountRecordedPipelines(const std::string& dir) {
  std::unordered_map<uint64_t, Shader> shaders;
  std::vector<PipelineDesc> pipes;
  bool upgrade = false;
  ReadRecord(dir + "/pipelines.bin", shaders, pipes, &upgrade);
  return pipes.size();
}

void PrebuildMetalPipelines(const std::string& dir, const std::string& shipped, AntiAliasing aa,
                            const PrebuildProgress& progress) {
  @autoreleasepool {
  PipelineStore& st = Store();
  auto t0 = std::chrono::steady_clock::now();
  mkdir(dir.c_str(), 0755);
  std::string recPath = dir + "/pipelines.bin";
  NSString* archPath = @((dir + "/pipelines.metalar").c_str());
  NSString* stampPath = @((dir + "/pipelines.stamp").c_str());

  std::unordered_map<uint64_t, Shader> shaders;
  std::vector<PipelineDesc> all;
  bool upgrade = false;
  size_t good = ReadRecord(recPath, shaders, all, &upgrade);
  const size_t own = all.size();
  if (!st.record) {  // record from now on, after what is there
    if (good < 8 || upgrade) {
      st.record = fopen(recPath.c_str(), "wb");
      if (st.record) {
        fwrite("PSPL", 1, 4, st.record);
        fwrite(&kRecordVersion, 4, 1, st.record);
        if (upgrade) {  // an older record, rewritten in this version
          for (auto& [h, sh] : shaders) RecordShader(st, sh);
          for (auto& p : all) {
            uint8_t tag = 'P';
            fwrite(&tag, 1, 1, st.record);
            fwrite(&p, sizeof p, 1, st.record);
          }
          PS_LOG("metal", "prebuild: record upgraded to version %u", kRecordVersion);
        }
        fflush(st.record);
      }
    } else {
      truncate(recPath.c_str(), off_t(good));  // (drops a record cut short)
      st.record = fopen(recPath.c_str(), "ab");
    }
    for (auto& [h, sh] : shaders) st.recordedShaders.insert(h);
    for (auto& p : all) st.recordedPipelines.insert(KeyOf(p));
    if (!st.record) PS_LOG("metal", "prebuild: cannot write %s", recPath.c_str());
  }
  // The list that comes with the app (made on desktop), for what this phone
  // hasn't met yet. Its own record stays its own: the list isn't copied into it.
  if (!shipped.empty()) {
    std::unordered_set<uint64_t> have;
    for (auto& p : all) have.insert(KeyOf(p));
    std::vector<PipelineDesc> more;
    bool old = false;
    ReadRecord(shipped, shaders, more, &old);
    for (auto& p : more)
      if (have.insert(KeyOf(p)).second) all.push_back(p);
    PS_LOG("metal", "prebuild: %zu pipelines met on this device, %zu more from the app's list of %zu", own, all.size() - own,
           more.size());
  }
  std::vector<PipelineDesc> todo;
  uint32_t counts = SampleCounts(aa), otherAa = 0;
  for (auto& p : all) {
    if (!(counts & (1u << std::min(p.samples, 31u)))) {  // (made for another anti-aliasing setting)
      otherAa++;
      continue;
    }
    if (!st.pipelines.count(KeyOf(p)) && shaders.count(p.vs) && (!p.ps || shaders.count(p.ps))) todo.push_back(p);
  }
  if (otherAa) PS_LOG("metal", "prebuild: %u recorded pipelines are for other anti-aliasing settings", otherAa);
  uint32_t total = uint32_t(todo.size());

  // The binary archive holds the compiled pipelines; it is only good for the
  // GPU and OS that made it.
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  // (kMslLayout: the generated shaders' interface; a new one makes the old
  // archive's functions useless, so it starts over instead of growing)
  constexpr uint32_t kMslLayout = 9;  // 2: constants in three blocks (b18); 3: resolution scale across and down (0.0.8 b9);
                                      // 4: getWeights (0.1.0-5); 5: the alpha test only where it is used;
                                      // 6: jumps ahead as plain ifs (0.1.0-9);
                                      // 7: sizes of their own for shadow maps and reflections (0.1.0-12)
                                      // 8: zero times anything is zero (0.1.2-5)
                                      // 9: pixel shaders' relaxed math (0.1.3-20)
  NSString* stamp = [NSString stringWithFormat:@"%u %@ %@ msl%u", kRecordVersion, dev.name,
                                               NSProcessInfo.processInfo.operatingSystemVersionString, kMslLayout];
  NSFileManager* fm = NSFileManager.defaultManager;
  bool haveArchive = [fm fileExistsAtPath:archPath] &&
                     [[NSString stringWithContentsOfFile:stampPath encoding:NSUTF8StringEncoding error:nil] isEqualToString:stamp];
  id<MTLBinaryArchive> archive = nil;
  NSError* err = nil;
  MTLBinaryArchiveDescriptor* ad = [MTLBinaryArchiveDescriptor new];
  if (haveArchive) {
    ad.url = [NSURL fileURLWithPath:archPath];
    archive = [dev newBinaryArchiveWithDescriptor:ad error:&err];
    if (!archive) PS_LOG("metal", "prebuild: archive unreadable (%s); building", err.localizedDescription.UTF8String);
  }
  if (!archive) {
    haveArchive = false;
    [fm removeItemAtPath:archPath error:nil];
    ad.url = nil;
    archive = [dev newBinaryArchiveWithDescriptor:ad error:&err];
  }
  bool loading = haveArchive && total;
  progress(0, total, loading);
  if (!total) {
    PS_LOG("metal", "prebuild: no pipelines recorded yet (%zu in this run already)", st.pipelines.size());
    return;
  }

  // Vertex shader MSL up front (cheap); compiling runs on every core.
  std::unordered_map<uint64_t, MslShader> vsMsl;
  for (auto& p : todo)
    if (!vsMsl.count(p.vs)) {
      auto it = st.vsInfo.find(p.vs);
      vsMsl[p.vs] = it != st.vsInfo.end() ? it->second.msl : GenerateVertexMsl(shaders[p.vs]);
    }
  std::mutex mu;
  std::unordered_map<uint64_t, std::shared_future<id<MTLFunction>>> fns;  // by function key
  std::unordered_map<uint64_t, std::vector<MslTexture>> psTextures;
  std::unordered_map<uint64_t, ConstUse> psUse;  // (MslShader::use)
  auto function = [&](uint64_t key, const std::function<id<MTLFunction>()>& make) -> id<MTLFunction> {
    if (auto it = st.functions.find(key); it != st.functions.end() && it->second) return it->second;
    std::promise<id<MTLFunction>> made;
    std::shared_future<id<MTLFunction>> f;
    bool mine = false;
    {
      std::lock_guard<std::mutex> l(mu);
      auto it = fns.find(key);
      if (it == fns.end()) {
        f = made.get_future().share();
        fns[key] = f;
        mine = true;
      } else {
        f = it->second;
      }
    }
    if (mine) made.set_value(make());
    return f.get();
  };
  std::vector<id<MTLRenderPipelineState>> out(total);
  std::vector<uint8_t> missed(total, 0);
  std::atomic<uint32_t> next{0}, done{0}, hits{0};
  auto work = [&] {
    for (;;) {
      uint32_t i = next++;
      if (i >= total) return;
      @autoreleasepool {
        const PipelineDesc& p = todo[i];
        const MslShader& vm = vsMsl.at(p.vs);
        id<MTLFunction> vfn = function(p.vs, [&] { return CompileMsl(dev, vm, false, p.vs, "vertex shader", nullptr); });
        if (p.topology == 1)
          vfn = function(PointsKey(p.vs), [&] { return CompileMsl(dev, vm, true, p.vs, "vertex shader (points)", nullptr); });
        MslPixelOptions o = Options(p);
        uint64_t pk = PixelKey(p.ps, o);
        id<MTLFunction> pfn = !p.ps ? nil : function(pk, [&] {
          MslShader m = GeneratePixelMsl(shaders.at(p.ps), o);
          {
            std::lock_guard<std::mutex> l(mu);
            psTextures[pk] = m.textures;
            psUse[pk] = m.use;
          }
          return CompileMsl(dev, m, false, pk, "pixel shader", nullptr);
        });
        if (vfn && (pfn || !p.ps)) {
          MTLRenderPipelineDescriptor* d = PipelineDescriptor(p, vfn, pfn);
          id<MTLRenderPipelineState> pso = nil;
          if (haveArchive) {
            d.binaryArchives = @[ archive ];
            pso = [dev newRenderPipelineStateWithDescriptor:d
                                                    options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                                 reflection:nil
                                                      error:nil];
            if (pso) hits++;
            d.binaryArchives = nil;
          }
          if (!pso) {
            NSError* e = nil;
            pso = [dev newRenderPipelineStateWithDescriptor:d error:&e];
            if (!pso) PS_LOG("metal", "prebuild: pipeline %016llX failed: %s", (unsigned long long)KeyOf(p),
                             e.localizedDescription.UTF8String);
            else missed[i] = 1;
          }
          out[i] = pso;
        }
        progress(++done, total, loading);
      }
    }
  };
  unsigned n = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
  std::vector<std::thread> pool;
  for (unsigned k = 1; k < n; k++) pool.emplace_back(work);
  work();
  for (auto& t : pool) t.join();

  // Into the store (one thread again).
  uint32_t failed = 0;
  for (uint32_t i = 0; i < total; i++) {
    const PipelineDesc& p = todo[i];
    VsInfo& v = st.vsInfo[p.vs];
    if (!v.fn) {
      auto f = fns.find(p.vs);
      v.fn = f != fns.end() ? f->second.get() : st.functions[p.vs];
      v.msl = vsMsl[p.vs];
      v.textures = v.msl.textures;
      st.functions[p.vs] = v.fn;
    }
    if (p.topology == 1 && !v.fnPoints) {
      auto f = fns.find(PointsKey(p.vs));
      if (f != fns.end()) v.fnPoints = st.functions[PointsKey(p.vs)] = f->second.get();
    }
    uint64_t pk = PixelKey(p.ps, Options(p));
    if (p.ps && !st.psInfo.count(pk)) {
      auto f = fns.find(pk);
      PixelVariant& pv = st.psInfo[pk];
      pv.fn = f != fns.end() ? f->second.get() : st.functions[pk];
      pv.textures = psTextures[pk];
      auto u = psUse.find(pk);
      pv.use = u != psUse.end() ? u->second : ConstUse::Everything();
      pv.failed = !pv.fn;
      st.functions[pk] = pv.fn;
    }
    if (out[i]) st.pipelines[KeyOf(p)] = out[i];
    else failed++;
  }

  // New pipelines into the archive, for the next launch.
  auto functionsOf = [&](const PipelineDesc& p, __strong id<MTLFunction>& vfn, __strong id<MTLFunction>& pfn) {
    vfn = p.topology == 1 ? st.vsInfo[p.vs].fnPoints : st.vsInfo[p.vs].fn;
    pfn = st.psInfo[PixelKey(p.ps, Options(p))].fn;
  };
  // A pipeline that writes no colour can have its fragment stage compiled
  // away, and the archive then fails to pack ("expecting 'fragment' stage in
  // pipeline no. N"), every save after it with it. Such pipelines stay out.
  auto writesColor = [](const PipelineDesc& p) {
    for (uint32_t c = 0; c < 4; c++)
      if (p.colorFormat[c] != MTLPixelFormatInvalid && p.writeMask[c]) return true;
    return false;
  };
  auto save = [&](id<MTLBinaryArchive> a, NSString** why) {
    NSError* e = nil;
    // (to a new file first: the archive may be reading the old one)
    NSString* tmp = [archPath stringByAppendingString:@".new"];
    [fm removeItemAtPath:tmp error:nil];
    if (![a serializeToURL:[NSURL fileURLWithPath:tmp] error:&e]) {
      *why = e.localizedDescription;
      [fm removeItemAtPath:tmp error:nil];
      return false;
    }
    [fm removeItemAtPath:archPath error:nil];
    if (![fm moveItemAtPath:tmp toPath:archPath error:&e]) {
      *why = e.localizedDescription;
      return false;
    }
    [stamp writeToFile:stampPath atomically:YES encoding:NSUTF8StringEncoding error:nil];
    return true;
  };
  uint32_t added = 0;
  for (uint32_t i = 0; i < total; i++) {
    if (!missed[i] || !archive || !out[i] || !writesColor(todo[i])) continue;
    id<MTLFunction> vfn, pfn;
    functionsOf(todo[i], vfn, pfn);
    if (!vfn || !pfn) continue;
    NSError* e = nil;
    if ([archive addRenderPipelineFunctionsWithDescriptor:PipelineDescriptor(todo[i], vfn, pfn) error:&e]) added++;
    else if (added == 0) PS_LOG("metal", "prebuild: archive add failed: %s", e.localizedDescription.UTF8String);
  }
  uint32_t saved = 0;
  if (added) {
    NSString* why = nil;
    if (save(archive, &why)) {
      saved = added;
    } else {
      // The archive already on disk holds a pipeline that can't be packed
      // (from before the colour check): made again, from this run's pipelines.
      PS_LOG("metal", "prebuild: archive not saved (%s); making a new one", why.UTF8String);
      id<MTLBinaryArchive> fresh = [dev newBinaryArchiveWithDescriptor:[MTLBinaryArchiveDescriptor new] error:nil];
      uint32_t kept = 0, left = 0;
      for (uint32_t i = 0; fresh && i < total; i++) {
        if (!out[i]) continue;
        if (!writesColor(todo[i])) {
          left++;
          continue;
        }
        id<MTLFunction> vfn, pfn;
        functionsOf(todo[i], vfn, pfn);
        if (vfn && pfn && [fresh addRenderPipelineFunctionsWithDescriptor:PipelineDescriptor(todo[i], vfn, pfn) error:nil])
          kept++;
      }
      if (fresh && save(fresh, &why)) {
        saved = kept;
        PS_LOG("metal", "prebuild: new archive saved: %u pipelines (%u writing no colour left out)", kept, left);
      } else {
        PS_LOG("metal", "prebuild: new archive not saved either: %s", why ? why.UTF8String : "no archive");
      }
    }
  }
  double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  PS_LOG("metal", "prebuild: %u pipelines (%zu shaders, %zu functions) in %.2f s on %u threads: %u from the archive, "
         "%u compiled (%u saved to the archive), %u failed",
         total, shaders.size(), fns.size(), secs, n, hits.load(), total - hits.load() - failed, saved, failed);
  }
}

Renderer* CreateMetalRenderer(const Memory& mem, void* metalLayer, const MetalOptions& options) {
  TakePicture(nullptr);  // (one that the last game still owed)
  g_pictureWanted = false;
  return new MetalRenderer(mem, (__bridge CAMetalLayer*)metalLayer, options);
}

void TakePicture(PictureTaken taken) {
  std::lock_guard<std::mutex> l(g_pictureMu);
  g_picture = std::move(taken);
  g_pictureWanted.store(true, std::memory_order_release);
}

void SetLiveAntiAliasing(AntiAliasing aa) { g_liveAa = int32_t(aa); }
void SetLiveUpscaling(bool metalFx, float resolutionScale) {
  uint32_t bits;
  memcpy(&bits, &resolutionScale, sizeof bits);
  g_liveUpscaling = uint64_t(bits) | (metalFx ? 1ull << 32 : 0) | (1ull << 33);
}
void SetLiveShadowScale(float scale) { g_liveShadow = scale; }
void SetLiveReflectionScale(float scale) { g_liveReflection = scale; }
void SetLiveLook(const std::string& look, const std::string& lookTable) {
  std::lock_guard<std::mutex> l(g_liveLookMu);
  g_liveLook = {look, lookTable}, g_liveLookSet = true;
}
void SetLiveAnisotropy(uint32_t anisotropy) { g_liveAniso = std::max(1u, anisotropy); }
void SetLiveMipmaps(bool extend) { g_liveMips = extend ? 2 : 1; }
void SetLivePacing(bool frameBuffer, bool tripleBuffer, bool holdLate) {
  g_livePacing = 8 | (frameBuffer ? 1 : 0) | (tripleBuffer ? 2 : 0) | (holdLate ? 4 : 0);
}

void SetDisplayTiming(double vsync, double refresh) {
  g_vsync = vsync;
  g_refresh = refresh;
}

MetalPresentStats GetMetalStats() {
  MetalPresentStats s;
  s.paceEven = g_pace.even.load();
  s.paceLonger = g_pace.longer.load();
  s.paceShorter = g_pace.shorter.load();
  s.paceHeld = g_pace.held.load();
  s.paceLate = g_pace.late.load();
  s.paceEarly = g_pace.early.load();
  s.latencyUs = g_pace.latencyUs.load();
  s.latencyFrames = g_pace.latencyFrames.load();
  s.metalBytes = g_metalBytes.load();
  s.upscalingFailed = g_fxFailed.load();
  s.inputUs = g_pace.inputUs.load();
  s.inputFrames = g_pace.inputFrames.load();
  s.frames = g_frames.load();
  s.gpuMs = g_gpuMs.load();
  s.gpuBusyUs = g_gpuBusyUs.load();
  s.gpuWaitUs = g_gpuWaitUs.load();
  s.commits = g_work.commits.load();
  s.syncs = g_work.syncs.load();
  s.texSyncs = g_work.texSyncs.load();
  s.uploadSyncs = g_work.uploadSyncs.load();
  s.passes = g_work.passes.load();
  s.clearsLoaded = g_work.clearsLoaded.load();
  s.clearsDrawn = g_work.clearsDrawn.load();
  s.clearPasses = g_work.clearPasses.load();
  s.resolves = g_work.resolves.load();
  s.draws = g_work.draws.load();
  s.texUploads = g_work.texUploads.load();
  s.texUploadBytes = g_work.texUploadBytes.load();
  s.indexedDraws = g_work.indexedDraws.load();
  s.shadowsInPlace = g_work.shadowsInPlace.load();
  s.shadowBreaks = g_work.shadowBreaks.load();
  s.shadowCopies = g_work.shadowCopies.load();
  s.worldDraws = g_work.worldDraws.load();
  s.worldLeftOut = g_work.worldLeftOut.load();
  s.worldIndices = g_work.worldIndices.load();
  s.worldDrawn = g_work.worldDrawn.load();
  s.worldUnjudged = g_work.worldUnjudged.load();
  s.nightLit = g_work.nightLit.load();
  s.nightLate = g_work.nightLate.load();
  s.nightLost = g_work.nightLost.load();
  s.nightCasters = g_work.nightCasters.load();
  s.nightMaps = g_work.nightMaps.load();
  s.nightWaiting = g_work.nightWaiting.load();
  s.indexConverts = g_work.indexConverts.load();
  s.indexBytes = g_work.indexBytes.load();
  s.presentUs = g_work.presentUs.load();
  s.presentBesideUs = g_work.presentBesideUs.load();
  s.depthKept = g_work.depthKept.load();
  s.colorKept = g_work.colorKept.load();
  s.depthUnstored = g_work.depthUnstored.load();
  s.signals = g_work.signals.load();
  s.heldSignals = g_work.heldSignals.load();
  s.handedOver = g_work.handedOver.load();
  s.resolvedInPass = g_work.resolvedInPass.load();
  s.inPassUnused = g_work.inPassUnused.load();
  s.colourUnstored = g_work.colourUnstored.load();
  s.racePasses = g_work.racePasses.load();
  s.probeNs = g_work.probeNs.load();
  s.probes = g_work.probes.load();
  s.constUploads = g_work.constUploads.load();
  s.constUploadBytes = g_work.constUploadBytes.load();
  s.texSlotHits = g_work.texSlotHits.load();
  s.texSlotLookups = g_work.texSlotLookups.load();
  s.texBindsSkipped = g_work.texBindsSkipped.load();
  s.alreadyBoundCacheHits = g_work.alreadyBoundCacheHits.load(std::memory_order_relaxed);
  s.cropBlitsAvoided = g_work.cropBlitsAvoided.load(std::memory_order_relaxed);
  s.hashes = g_work.hashes.load();
  s.hashBytes = g_work.hashBytes.load();
  s.stateSkips = g_work.stateSkips.load();
  s.watchSkips = g_work.watchSkips.load();
  rt::WatchCounters wc = rt::WatchCounts();
  s.watchFaults = wc.faults;
  s.watchHostWrites = wc.hostWrites;
  s.watchProtects = wc.protects;
  s.watchPages = wc.pages;
  return s;
}

}  // namespace gpu
