#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <functional>

namespace gpu {
class Renderer;
}

namespace rt {

// Called on each swap with the frontbuffer's guest address and size.
using GpuFrameHook = std::function<void(uint32_t frontbuffer, uint32_t width, uint32_t height)>;

void GpuInit();
void GpuShutdown();  // stops the command processor and vblank threads
void GpuReset();     // after a session stop: forgets all GPU state
void GpuSetFrameHook(GpuFrameHook hook);
uint64_t GpuSwapCount();
// The command processor's waits (WAIT_REG_MEM) since the last call, the
// longest first, per game frame: what each polls and what released it.
std::vector<std::string> GpuWaitReport(uint64_t frames);
// Backend that executes draws, resolves and swaps (none: commands are only consumed).
void GpuSetRenderer(gpu::Renderer* renderer);
// Minimum vblanks between swaps (2 = 30 fps, the console's rate; 0 = unpaced).
void GpuSetSwapInterval(uint32_t vblanks);
// The Frame Rate setting: 30 (the console's), 48, 60, 80 or 120 frames a second;
// takes effect from the next frame.
void GpuSetFrameRate(uint32_t fps);
uint32_t GpuFrameRate();
// The GPU command thread runs on the efficiency cores at this frame rate and below
// (Performance tab: 30, 48 or 60; 0 never; 60 until set). Any time, from the next batch.
void GpuSetEfficientUpTo(uint32_t fps);
// The screen's latest refresh (steady_clock seconds) and the time between
// refreshes: the guest's vblanks (and 48/80/120 fps swaps) keep in step with it,
// so a frame finished a fixed time after a vblank always makes the same refresh.
void GpuSetDisplayVsync(double steadySeconds, double refresh);
// The game read a controller (XamInputGetState): for "controller read to on screen".
void GpuNoteInputRead();
// Movie file opened (for the per-movie frame count in log.txt).
void GpuMovieOpened(const std::string& name);

}  // namespace rt
