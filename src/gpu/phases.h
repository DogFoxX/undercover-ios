// Where the GPU thread's time goes: nanosecond totals per phase, read as
// per-frame averages over a window (Game.mm's perf log). Phases nest as
// noted; the GPU thread alone adds to them.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace gpu {

enum Phase : uint32_t {
  kPhaseBusy,       // the command thread reading the ring (pacing excluded below)
  kPhasePace,       //   waiting for the swap's vblank (PaceSwap), inside Busy
  kPhaseWaitMem,    //   WAIT_REG_MEM: waiting for a value the game (or a fence) writes, with:
  kPhaseWaitGpu,    //     waiting for one of the GPU's own fences or memory writes to land
  kPhaseHooks,      //   the runtime's per-draw probes and counters
  kPhaseDraws,      //   the renderer's draws (DrawPrimitives), with:
  kPhaseShaders,    //     shader functions and the pipeline lookup
  kPhaseTextures,   //     texture lookups, change checks and uploads, binding
  kPhaseConstants,  //     comparing and copying the shader constants
  kPhaseResolves,   //   resolves (copies out of render targets, clears)
  kPhaseHash,       //   (inside textures and resolves: hashing guest memory to see it change)
  kPhaseSignals,    //   fences and interrupts: committing the work before them
  kPhaseSwap,       //   the swap: post-process, present, the frame-in-flight wait, with:
  kPhaseDrawable,   //     waiting for a drawable from the layer
  kPhaseCount
};

inline std::atomic<uint64_t> g_phaseNs[kPhaseCount];
// WAIT_REG_MEM packets that had to wait, and those of them waiting for a
// fence or memory write of the GPU's own that had yet to land.
inline std::atomic<uint64_t> g_memWaits{0}, g_memWaitsOnGpu{0};

inline uint64_t PhaseNow() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch()).count());
}

struct PhaseTimer {
  Phase phase;
  uint64_t t0;
  explicit PhaseTimer(Phase p) : phase(p), t0(PhaseNow()) {}
  ~PhaseTimer() { g_phaseNs[phase].fetch_add(PhaseNow() - t0, std::memory_order_relaxed); }
};

}  // namespace gpu
