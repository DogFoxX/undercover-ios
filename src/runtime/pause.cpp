#include "pause.h"

#include <atomic>
#include <condition_variable>
#include <mutex>

#include "../core/log.h"
#include "rt.h"

namespace rt {
namespace {
using clock = std::chrono::steady_clock;

std::mutex g_mu;
std::condition_variable g_cv;
bool g_paused = false;
bool g_gpuHeld = false;
clock::time_point g_pauseStart;
std::atomic<int64_t> g_pausedTotalNs{0};  // completed pauses
std::atomic<int64_t> g_pauseStartNs{0};   // the pause in progress (0 = none), in steady-clock ns
// The same in host ticks (the clock mftb reads), so the timebase stands
// exactly still while paused and never steps back.
std::atomic<uint64_t> g_pausedTotalTicks{0}, g_pauseStartTicks{0};
std::atomic<uint32_t> g_tickSeq{0};  // odd while the two above change (a sequence lock)
void SetTicks(uint64_t start, uint64_t total) {
  g_tickSeq.fetch_add(1, std::memory_order_acq_rel);
  g_pauseStartTicks.store(start, std::memory_order_relaxed);
  g_pausedTotalTicks.store(total, std::memory_order_relaxed);
  g_tickSeq.fetch_add(1, std::memory_order_acq_rel);
}

int64_t NowNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now().time_since_epoch()).count(); }

constexpr uint32_t kXnSysUi = 0x00000009;  // XN_SYS_UI: param 1 = the Guide (system UI) is shown, 0 = closed
}  // namespace

bool PauseGame(std::chrono::milliseconds timeout) {
  std::unique_lock<std::mutex> l(g_mu);
  if (g_paused) return g_gpuHeld;
  g_paused = true;
  g_pauseStart = clock::now();
  SetTicks(HostTicks(), g_pausedTotalTicks.load());
  g_pauseStartNs = NowNs();
  l.unlock();
  PostNotification(kXnSysUi, 1);
  l.lock();
  bool held = g_cv.wait_for(l, timeout, [] { return g_gpuHeld; });
  PS_LOG("pause", "game paused (%s after %.0f ms)", held ? "GPU idle" : "GPU still busy: holds at its next frame",
         std::chrono::duration<double, std::milli>(clock::now() - g_pauseStart).count());
  return held;
}

void ResumeGame() {
  {
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_paused) return;
    int64_t start = g_pauseStartNs.exchange(0);
    g_pausedTotalNs += NowNs() - start;
    SetTicks(0, g_pausedTotalTicks.load() + (HostTicks() - g_pauseStartTicks.load()));
    g_paused = false;
    PS_LOG("pause", "game resumed after %.1f s paused", (NowNs() - start) / 1e9);
  }
  g_cv.notify_all();
  PostNotification(kXnSysUi, 0);
}

bool GamePaused() {
  std::lock_guard<std::mutex> l(g_mu);
  return g_paused;
}

uint64_t PausedHostTicks(uint64_t now) {
  for (;;) {  // (re-read if a pause starts or ends meanwhile)
    uint32_t seq = g_tickSeq.load(std::memory_order_acquire);
    if (seq & 1) continue;
    uint64_t start = g_pauseStartTicks.load(std::memory_order_relaxed);
    uint64_t total = g_pausedTotalTicks.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (g_tickSeq.load(std::memory_order_relaxed) != seq) continue;
    return total + (start && now > start ? now - start : 0);
  }
}

int64_t PausedNanoseconds() {
  int64_t start = g_pauseStartNs.load();
  return g_pausedTotalNs.load() + (start ? NowNs() - start : 0);
}

void GpuHoldWhilePaused(bool idle, void (*drain)()) {
  if (!g_pauseStartNs.load(std::memory_order_relaxed)) return;
  std::unique_lock<std::mutex> l(g_mu);
  if (!g_paused) return;
  if (drain) {
    l.unlock();
    drain();
    l.lock();
    if (!g_paused) return;
  }
  g_gpuHeld = true;
  g_cv.notify_all();
  PS_LOG("pause", "GPU thread holds (%s)", idle ? "between command batches" : "within a frame, nothing submitted");
  g_cv.wait(l, [] { return !g_paused || Stopping(); });
  g_gpuHeld = false;
}

bool VblankHoldWhilePaused() {
  if (!g_pauseStartNs.load(std::memory_order_relaxed)) return false;
  std::unique_lock<std::mutex> l(g_mu);
  if (!g_paused) return false;
  g_cv.wait(l, [] { return !g_paused || Stopping(); });
  return true;
}

void PauseReset() {
  {
    std::lock_guard<std::mutex> l(g_mu);
    if (int64_t start = g_pauseStartNs.exchange(0)) g_pausedTotalNs += NowNs() - start;
    if (uint64_t start = g_pauseStartTicks.load()) SetTicks(0, g_pausedTotalTicks.load() + (HostTicks() - start));
    g_paused = false;
  }
  g_cv.notify_all();
}

}  // namespace rt
