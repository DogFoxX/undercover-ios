// Interface between the command processor (src/runtime/gpu.cpp) and a
// renderer backend: the CPU reference renderer (src/gpu/soft) on the desktop
// host, or the Metal backend on iOS.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>
#include <string>

#include "shader.h"
#include "xenos.h"

namespace gpu {

constexpr uint32_t kRegisterCount = 0x6000;

// Guest memory as the GPU sees it: physical addresses map to 0xA0000000.
struct Memory {
  uint8_t* base = nullptr;  // host address of guest address 0
  uint8_t* Phys(uint32_t p) const { return base + (0xA0000000u | (p & 0x1FFFFFFFu)); }
  // Reads a dword the way the GPU does: native little-endian load, then the
  // fetch's endian swap (2 = 8in32 gives the big-endian value).
  uint32_t Load32(uint32_t p, uint32_t endian) const {
    uint32_t v;
    memcpy(&v, Phys(p), 4);
    return GpuSwap32(v, endian);
  }
};

struct RegisterFile {
  uint32_t v[kRegisterCount] = {};
  // Per constant block (vertex floats 4000-43FF, pixel floats 4400-47FF,
  // fetch/bool/loop 4800-4927): changes, to a value never used before,
  // whenever one of its constants gets a new value, so the renderer looks
  // at that block again only then (const_upload.h).
  uint64_t constGen[3] = {};
  static uint32_t ConstBlockOf(uint32_t r) { return r < 0x4400 ? 0 : r < 0x4800 ? 1 : 2; }
  uint32_t operator[](uint32_t r) const { return v[r]; }
  float F(uint32_t r) const { return AsFloat(v[r]); }
};

struct DrawCall {
  const RegisterFile* regs = nullptr;
  const Shader* vs = nullptr;
  const Shader* ps = nullptr;
  uint32_t initiator = 0;  // VGT_DRAW_INITIATOR
  PrimitiveType prim() const { return PrimitiveType(initiator & 0x3F); }
  uint32_t sourceSelect() const { return (initiator >> 6) & 3; }  // 0 DMA, 1 immediate, 2 auto
  bool index32() const { return (initiator >> 11) & 1; }
  uint32_t count() const { return initiator >> 16; }
  // DMA indices
  uint32_t indexBase = 0;  // physical
  uint32_t indexEndian = 0;
  // Immediate indices (DRAW_INDX_2 with source select 1), host order dwords.
  const uint32_t* immediate = nullptr;
  uint32_t immediateDwords = 0;
};

// A view the game means to draw in EDRAM strips, but which is drawn whole
// (runtime/tiling.cpp): its targets are `rows` high, past the end of EDRAM.
// Set before the first such view's commands; all zero until then.
struct WholeView {
  uint16_t pitch = 0, rows = 0;
  uint16_t stripRows = 0;  // the tallest strip: what the view takes up of EDRAM
  uint16_t unused = 0;
};
inline std::atomic<WholeView> g_wholeView{WholeView{}};
// The same for the shadow map (a depth target at 1x) when Shadow Quality makes
// it larger than EDRAM holds (runtime/shadow.cpp). All zero otherwise.
inline std::atomic<WholeView> g_largeShadow{WholeView{}};

struct SwapInfo {
  uint32_t frontbuffer = 0;  // physical
  uint32_t width = 0, height = 0;
  TextureFetch fetch{};  // the frontbuffer texture as D3D describes it
  uint64_t frame = 0;
  uint32_t vblanks = 2;  // the swap interval: vblanks (60 Hz) each frame stays up, 0 = unpaced
  bool fill = false;     // drawn squeezed for a wider screen: stretch it to the screen (runtime/aspect.h)
  double seconds = 1.0 / 30;  // the frame rate's frame time: how long each frame is meant to stay up
  double inputAge = -1;       // s since the game's last controller read before this frame's VdSwap (-1: none)
};

class Renderer {
 public:
  virtual ~Renderer() = default;
  virtual void Draw(const DrawCall& draw) = 0;  // RB_MODECONTROL copy mode = resolve
  virtual void Swap(const SwapInfo& swap) = 0;
  // Called before the command processor makes progress visible to the CPU
  // (fences, memory writes, interrupts): queued GPU work must finish first,
  // since it reads guest memory directly.
  virtual void Sync() {}
  // A fence or memory write the command processor makes visible to the CPU
  // (EVENT_WRITE_SHD, MEM_WRITE): `store` runs once all the work queued before
  // it has finished on the GPU, as the console's GPU writes it when it gets
  // there. The command processor carries on meanwhile. Stores run in order.
  // True: held back until the render pass it came in ends, or Flush. `urgent`:
  // something waits for it now, so it isn't.
  virtual bool Signal(std::function<void()> store, bool urgent = false) {
    (void)urgent;
    Sync();
    store();
    return false;
  }
  // Lets held stores go: their work is submitted. Called before the command
  // processor sleeps, and when a game thread waits for one of them.
  virtual void Flush() {}
  // Goes up each time held stores are let go: those held under an earlier
  // number are on their way.
  std::atomic<uint32_t> heldRound{1};
  // Occlusion queries: counts the samples that pass the depth test in the draws
  // from here to EndSampleCount, in the guest's samples (its resolution and
  // MSAA). What that returns gives the count, once the work queued before it has
  // finished on the GPU: call it in a Signal's store.
  virtual void BeginSampleCount() {}
  virtual std::function<uint32_t()> EndSampleCount() {
    return [] { return 1000u; };  // (doesn't count: all visible)
  }
  // Before guest memory goes away: finish all submitted GPU work, which may
  // still read guest memory.
  virtual void WaitIdle() { Sync(); }
  // The command processor has nothing to read (between batches): a moment
  // when the GPU may be idle too.
  virtual void Idle() {}
};

// CPU reference renderer (desktop host); dumps frames as PNG.
Renderer* CreateSoftRenderer(const Memory& mem);

// Metal renderer (iOS). layer: a CAMetalLayer (bridged); presentHook is
// called on the GPU thread after each presented frame.
struct MetalPresentStats {
  uint64_t frames = 0;
  double gpuMs = 0;  // last frame's command buffer GPU time
  uint64_t gpuBusyUs = 0, gpuWaitUs = 0;  // totals: GPU busy time, GPU thread's waits for the GPU
  // Totals of the GPU thread's work: command buffers committed; syncs (each a
  // commit and wait), of them for texture updates and a full upload arena;
  // render passes begun; resolves; draws; texture uploads and their bytes;
  // GPU time of the post-process and present (the same work every frame).
  uint64_t commits = 0, syncs = 0, texSyncs = 0, uploadSyncs = 0, passes = 0, resolves = 0, draws = 0;
  // Clears done by the next pass on their target, as its load action or a quad
  // in it; clears that took a pass of their own (edram_targets.h).
  uint64_t clearsLoaded = 0, clearsDrawn = 0, clearPasses = 0;
  // Draws without depth that went on in a pass with a depth target; depth
  // targets not stored, as a clear replaces them unread (edram_targets.h).
  uint64_t depthKept = 0, depthUnstored = 0, colorKept = 0;
  uint64_t presentBesideUs = 0;  // of presentUs, while the frame's own work still ran
  uint64_t texUploads = 0, texUploadBytes = 0, presentUs = 0;
  uint64_t shadowsInPlace = 0, shadowBreaks = 0, shadowCopies = 0;  // shadow maps drawn where the game copies them to; times that was given up; copies for a linear filter
  // World geometry in the shadow maps (shadow_cull.h): draws, those left out whole, indices, those drawn, draws not judged.
  uint64_t worldDraws = 0, worldLeftOut = 0, worldIndices = 0, worldDrawn = 0, worldUnjudged = 0;
  // Headlights and street lamps (night_lights.h): frames lit, those only as the picture was copied, those not lit though there were
  // casters; draws and maps for the shadows; draws whose pipeline wasn't there yet.
  uint64_t nightLit = 0, nightLate = 0, nightLost = 0, nightCasters = 0, nightMaps = 0, nightWaiting = 0;
  uint64_t racePasses = 0;  // of passes, those of the 3D view (1280 across, with depth)
  uint64_t colourUnstored = 0;  // of resolvedInPass, the 4x image not stored (the copy clears it)
  uint64_t resolvedInPass = 0, inPassUnused = 0;  // of 4x resolves, averaged as their pass ended (not copied); averaged for a copy that didn't come
  uint64_t handedOver = 0;  // of resolves, not copied: the target's texture given to the destination (HandsOver)
  uint64_t heldSignals = 0;  // of signals, held until their pass ended (Renderer::Signal)
  uint64_t signals = 0;  // fences and memory writes, landed when the GPU got there (no wait)
  // GPU clock probe: the same small compute job, timed while nothing else is
  // on the GPU (its time grows as the GPU's clock drops). Total and count.
  uint64_t probeNs = 0, probes = 0;
  // Shader constant uploads; texture slots bound from the per-slot cache
  // (no lookup) and Metal texture/sampler binds skipped as already bound.
  uint64_t constUploads = 0, texSlotHits = 0, texSlotLookups = 0, texBindsSkipped = 0, constUploadBytes = 0;
  // Draws with an index buffer (vertices shared by triangles shaded once); of
  // them, those whose indices were converted for the draw, and their bytes.
  uint64_t indexedDraws = 0, indexConverts = 0, indexBytes = 0;
  uint64_t alreadyBoundCacheHits = 0;
  uint64_t cropBlitsAvoided = 0;
  uint64_t hashes = 0, hashBytes = 0;  // guest memory hashed to see textures and resolves change
  uint64_t stateSkips = 0;             // render state calls skipped as already set in the pass
  // Write watch: checks that needed no hash; writes that opened a watched page
  // (guest code, and host file reads); pages made read-only; read-only now.
  uint64_t watchSkips = 0, watchFaults = 0, watchHostWrites = 0, watchProtects = 0, watchPages = 0;
  // Frame pacing (frame_pacer.h), from when each frame actually came on
  // screen: intervals the game's pace long (even), longer, shorter; frames
  // held for the next slot, shown off the grid, slots dropped; the sum of
  // (on screen - handed over) and its count.
  uint64_t paceEven = 0, paceLonger = 0, paceShorter = 0, paceHeld = 0, paceLate = 0, paceEarly = 0;
  uint64_t latencyUs = 0, latencyFrames = 0;
  uint64_t metalBytes = 0;
  bool upscalingFailed = false;  // MetalFX is on but could not be set up: frames are shown without it
  uint64_t inputUs = 0, inputFrames = 0;  // controller read to on screen (SwapInfo::inputAge + handed over to shown)  // what the Metal device has allocated (textures, buffers, render targets)
};
enum class AntiAliasing : uint32_t {
  kOff,
  kGame,   // multisampling where the game asks for it (the console's own 2x/4x MSAA)
  kFxaa,   // post-process on the finished frame
  kSmaa,
  kBilinear,
  kTaa,
  kMsaa4,
};
struct MetalOptions {
  float resolutionScale = 1;  // pixels drawn per guest pixel (1 = the console's resolution)
  // Aspect Ratio "fill": the game draws its view squeezed into 1280 pixels
  // across (runtime/aspect.h); this many times more pixels are drawn across
  // (screen / 16:9), so the frame has the screen's shape at full resolution
  // instead of being stretched. 1: 16:9.
  float widthFactor = 1;
  // MetalFX Upscaling: the finished frame, drawn at resolutionScale, is upscaled
  // to outputScale pixels per guest pixel (times widthFactor across) before it
  // goes on screen, after anti-aliasing. Not with kBilinear or kTaa: off then.
  bool metalFx = false;
  float outputScale = 1;
  // Shadow Quality and Reflection Quality: the shadow maps and the car's reflections are drawn this many times
  // larger, across and down, than without it. Only here: the game's own surfaces and textures stay as they are.
  float shadowScale = 1, reflectionScale = 1;
  AntiAliasing aa = AntiAliasing::kOff;
  uint32_t anisotropy = 1;  // samplers' maximum anisotropy, 1 (off) to 16, for linear-filtered textures
  // Extended Mipmaps (Display tab): textures with mip levels get the smaller
  // ones the game leaves out, down to 1x1, made on the CPU (mip_tail.h).
  bool extendMipmaps = false;
  // Display tab: Frame Buffer, Triple buffering, Hold frames when late (frame_pacer.h).
  bool frameBuffer = false, tripleBuffer = false, holdLate = false;
  // Project Reformed's ReShade Preset (looks.h): its name ("": none), and the file with its colour table (looks.lut).
  std::string look, lookTable;
};
// The display's latest refresh time (CACurrentMediaTime) and the time between
// refreshes, for lining frames up with them (from the display link).
void SetDisplayTiming(double vsync, double refresh);
// The in-game menu: settings changed while the game runs, from the next frame.
void SetLiveAntiAliasing(AntiAliasing aa);
void SetLiveAnisotropy(uint32_t anisotropy);
void SetLiveMipmaps(bool extend);  // MetalOptions::extendMipmaps (textures are uploaded again)
void SetLivePacing(bool frameBuffer, bool tripleBuffer, bool holdLate);
// MetalOptions::metalFx and resolutionScale; what is kept from earlier frames is
// resized. outputScale stays. (Anti-aliasing, if it changes too, after this.)
void SetLiveUpscaling(bool metalFx, float resolutionScale);
void SetLiveShadowScale(float scale);  // MetalOptions::shadowScale, reflectionScale
void SetLiveReflectionScale(float scale);
void SetLiveLook(const std::string& look, const std::string& lookTable);  // MetalOptions::look, lookTable
Renderer* CreateMetalRenderer(const Memory& mem, void* metalLayer, const MetalOptions& options = {});
MetalPresentStats GetMetalStats();
// The next frame as it is shown: with anti-aliasing, look and upscaling, at the screen's resolution, without the black
// beside it and without what the app draws over it. BGRA, rows without a gap; empty if it failed. Called once, on a
// thread of Metal's; not at all if the game ends before.
using PictureTaken = std::function<void(uint32_t width, uint32_t height, std::vector<uint8_t> pixels)>;
void TakePicture(PictureTaken taken);

// Before the game starts: builds every pipeline the game made in earlier
// sessions (recorded in `dir`/pipelines.bin), from the Metal binary archive
// in `dir` when it is there ("loading"), else compiling them ("building").
// From then on, new pipelines are recorded. `progress` is called from worker
// threads.
using PrebuildProgress = std::function<void(uint32_t done, uint32_t total, bool loading)>;
// (pipelines recorded with a sample count `aa` does not use are skipped)
// `shipped`: a record that comes with the app ("": none), for pipelines not met on this device yet.
void PrebuildMetalPipelines(const std::string& dir, const std::string& shipped, AntiAliasing aa,
                            const PrebuildProgress& progress);

// Pipelines recorded in `dir`/pipelines.bin (the launcher's Cache section).
size_t CountRecordedPipelines(const std::string& dir);

}  // namespace gpu
