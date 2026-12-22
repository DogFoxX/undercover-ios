#pragma once
// Pausing the game while the app is in the background.
//
// A paused game stops where it is: guest time (timebase, tick count,
// interrupt time) stands still, no vblank interrupts arrive, and the GPU
// thread holds between frames, after the last frame's GPU work has finished,
// so nothing is submitted while the app may not use the GPU. On resume the
// clocks go on from where they stopped (the game sees no time pass) and
// vblanks restart without a burst to catch up.
//
// The game is also told, as the console tells it when the Guide opens and
// closes (XN_SYS_UI), so it can pause itself as it would on a 360.
#include <chrono>
#include <cstdint>

namespace rt {

// Returns once the GPU thread holds (true), or after `timeout` (false; it
// then holds at its next frame).
bool PauseGame(std::chrono::milliseconds timeout);
void ResumeGame();
bool GamePaused();

// Host time spent paused, including a pause in progress. Guest clocks
// subtract it.
int64_t PausedNanoseconds();
uint64_t PausedHostTicks(uint64_t now);  // the same in HostTicks, as of `now` (for the timebase)

// The GPU thread: blocks while the game is paused. `idle`: between command
// batches (no frame in progress), else right after a frame was presented.
// `drain` runs first (once a pause is on): it finishes the GPU work still
// running, so nothing runs on the GPU while the app is in the background.
void GpuHoldWhilePaused(bool idle, void (*drain)() = nullptr);

// Vblank thread: blocks while paused; true if it did (the caller restarts
// its schedule).
bool VblankHoldWhilePaused();

// Queues a system notification for the game's listeners (XNotifyGetNext).
void PostNotification(uint32_t id, uint32_t param);

// Session stop: ends a pause (held threads go on to stop) and forgets the
// notification listeners.
void PauseReset();
void NotifyReset();

}  // namespace rt
