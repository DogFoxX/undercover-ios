// The game's busy-waits, made to back off.
//
// On the console these loops spin a hardware thread until another thread (or
// the GPU) moves on; the 360 has six, and the game owns them. On a phone a
// spinning thread holds a core at full power for the whole race: heat, and
// clock speed taken from the threads doing work. Each wait here sees the same
// values as the game's, but sleeps between checks once it has spun for a
// moment. (As in ../prostreet-ios: the engine is the same, the addresses aren't.)
//
// PS_SPIN=1 (desktop comparisons): the original spinning loops.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <thread>

#include "gpu.h"
#include "rt.h"
#include "threads.h"

namespace {
bool Spin() {
  static const bool spin = getenv("PS_SPIN") != nullptr;
  return spin;
}

// One check of a wait loop has failed `n` times in a row: pause before the
// next. Spins first (the wait is often over within microseconds), then gives
// the core away, then sleeps in short steps.
void BackOff(uint32_t n) {
  if (n < 64) return;
  if (n < 128) {
    std::this_thread::yield();
    return;
  }
  std::this_thread::sleep_for(std::chrono::microseconds(100));
}

// The frame handoff (hooks in recomp/undercover.toml):
constexpr uint32_t kFrameFlag = 0x832AAD00;    // 1: the main thread handed a frame over; RenderThread clears it
constexpr uint32_t kDeviceAsked = 0x831AA900;  // 2: the main thread wants the D3D device, 1: it has it
constexpr uint32_t kDeviceHeld = 0x832AAD80;   // 1: RenderThread has it

// Each side waits for the other's store; checking every 100 us was ~10,000
// wake-ups a second between them in ProStreet. They sleep until told, checking
// after 1, 2, 4 and then every 8 ms regardless.
std::mutex g_frameMu;
std::condition_variable g_frameCv;

template <typename Done>
void WaitFrame(uint32_t n, Done done) {
  if (n < 128) {
    BackOff(n);
    return;
  }
  std::unique_lock<std::mutex> l(g_frameMu);
  if (done()) return;
  if (g_frameCv.wait_for(l, std::chrono::milliseconds(1 << std::min(n - 128, 3u))) == std::cv_status::timeout)
    rt::g_timedChecks[rt::kCheckFrameFlag].fetch_add(1, std::memory_order_relaxed);
}
}  // namespace

void UcFrameFlagChanged() {
  { std::lock_guard<std::mutex> l(g_frameMu); }  // (a waiter checks the flag under the lock: no lost wake-up)
  g_frameCv.notify_all();
}

// 8275AAE8, the main thread: lwz r10,flag; cmpwi r10,1; beq back to the lwz.
void UcFrameFlagWait() {
  if (Spin()) return;
  auto done = [] { return rt::Ld32(kFrameFlag) != 1 || rt::Stopping(); };
  for (uint32_t n = 0; !done(); n++) WaitFrame(n, done);
  if (rt::Stopping()) rt::Park();  // (never left inside the wait's lock)
}

// 8275A994, RenderThread: it goes round (giving the device up if asked) until the flag isn't 0.
void UcRenderThreadWait() {
  if (Spin()) return;
  thread_local uint32_t n = 0;
  auto done = [] {
    return rt::Ld32(kFrameFlag) != 0 || (rt::Ld32(kDeviceAsked) == 2 && rt::Ld32(kDeviceHeld) == 1) || rt::Stopping();
  };
  if (rt::Stopping()) rt::Park();
  if (done()) n = 0;
  else WaitFrame(n++, done);
}

// 8275AC28, the main thread: until RenderThread has given the device up (seldom).
void UcDeviceWait() {
  if (Spin()) return;
  for (uint32_t n = 0; rt::Ld32(kDeviceHeld) == 1; n++) {
    if (rt::Stopping()) rt::Park();
    BackOff(n);
  }
}

// 8275AA34, RenderThread in a frame: `count` commands to run now. None: the main thread is making them.
void UcQueueEmpty(PPCRegister& count) {
  if (Spin()) return;
  thread_local uint32_t n = 0;
  if (count.u32) {
    n = 0;
    return;
  }
  if (rt::Stopping()) rt::Park();
  BackOff(n++);
}

// D3D fence wait: called once per check while the GPU has not reached the
// fence (a short delay, then the GPU-hang check: 5 s without progress); it
// returns 1 to keep waiting. Back off between checks.
//
// Called from 8292D63C it waits for a fence the GPU stores (SignalStores), so
// it sleeps until that has landed (one wake-up), checking every 32 ms regardless.
PPC_FUNC_IMPL(__imp__sub_8292E530);
PPC_FUNC(sub_8292E530) {
  const bool fence = uint32_t(ctx.lr) == 0x8292D640;
  __imp__sub_8292E530(ctx, base);
  if (Spin() || ctx.r3.u32 == 0) return;
  thread_local uint32_t n = 0;
  thread_local std::chrono::steady_clock::time_point last;
  auto now = std::chrono::steady_clock::now();
  if (now - last > std::chrono::milliseconds(2)) n = 0;
  static std::atomic<bool> untold{false};
  if (fence && !untold.load(std::memory_order_relaxed)) {
    // The caller's own test (8292D648): r31 its device, r30 the fence. Passed
    // once it is no further behind the last one issued than the GPU's is.
    const uint32_t device = ctx.r31.u32, want = ctx.r30.u32;
    const std::function<bool()> passed = [base, device, want] {
      const uint32_t issued = PPC_LOAD_U32(device + 10908);
      return issued - want >= issued - PPC_LOAD_U32(PPC_LOAD_U32(device + 10896));
    };
    const std::function<bool(uint32_t)> reached = [base, device, want](uint32_t gpu) {
      const uint32_t issued = PPC_LOAD_U32(device + 10908);
      return issued - want >= issued - gpu;
    };
    if (n >= 16) {
      if (rt::Stopping()) rt::Park();  // (never left inside the wait's lock)
      static std::atomic<uint32_t> missed{0};  // checks in a row that found it passed with nothing having told us
      if (rt::WaitGpuEvent(passed, std::chrono::milliseconds(32), PPC_LOAD_U32(device + 10896), reached)) {
        missed = 0;
      } else {
        rt::g_timedChecks[rt::kCheckFence].fetch_add(1, std::memory_order_relaxed);
        if (passed() && !rt::Stopping() && ++missed == 4) {  // (one can be a store landing at that moment)
          untold = true;
          PS_LOG("gpu", "D3D's fence passes without an event: checked every 100 us");
        }
      }
    }
    n++;
  } else {
    if (n == 16) rt::GpuFlushWanted();  // (the renderer may hold the fence: Renderer::Signal)
    if (n >= 128) rt::g_timedChecks[rt::kCheckFence].fetch_add(1, std::memory_order_relaxed);
    BackOff(n++);
  }
  last = std::chrono::steady_clock::now();
}

// The in-game adverts: an occlusion query around the draws of each one in view (up to
// 35, table 836D9E10) counts how much of it is seen, for the impressions of Massive's
// ad client, a service that has closed. Nothing else reads the counts (82750B80, only
// from 8274FEE8). The main thread waits for the frame before's: on the phone at 60 fps
// that took busy stretches from 58 fps to 51 (0.1.1). So the queries aren't made: their
// begin does nothing (their end then does neither), and the adverts are drawn as ever.
// The sun's glare has a query of its own (827774D8), which never waits.
bool AdQueries() {
  static const bool on = getenv("PS_AD_QUERIES") != nullptr;  // (as to 0.1.1)
  return on;
}
PPC_FUNC_IMPL(__imp__sub_82750988);
PPC_FUNC(sub_82750988) {
  if (AdQueries()) __imp__sub_82750988(ctx, base);
}

// With PS_AD_QUERIES: sub_82750DB8, on the main thread, asks D3D for such a query's
// count (GetData, sub_82941810: 1 while it isn't there) in a loop with no
// pause, until the GPU has drawn that far. It sleeps until one of the GPU's events
// makes GetData's own test pass, and asks again after 4 ms regardless.
namespace {
std::atomic<uint64_t> g_queryWaits{0}, g_queryWaitNs{0};
}
void rt::QueryWaits(uint64_t* waits, uint64_t* ns) {
  *waits = g_queryWaits.exchange(0);
  *ns = g_queryWaitNs.exchange(0);
}

PPC_FUNC_IMPL(__imp__sub_82941810);
PPC_FUNC(sub_82941810) {
  const bool loop = uint32_t(ctx.lr) == 0x82750DF4;
  const uint32_t query = ctx.r3.u32;
  __imp__sub_82941810(ctx, base);
  if (!loop || ctx.r3.u32 != 1 || Spin()) return;
  if (rt::Stopping()) rt::Park();  // (never left inside the wait's lock)
  // The query's fence (0: its commands have none), or the marker in each of its end blocks.
  const uint32_t device = rt::Ld32(query), fence = rt::Ld32(query + 24), blocks = rt::Ld32(query + 148);
  const std::function<bool(uint32_t)> reached = [device, fence](uint32_t gpu) {
    const uint32_t issued = rt::Ld32(device + 10908);
    return issued - fence >= issued - gpu;
  };
  const std::function<bool()> there = [&] {
    if (fence) return reached(rt::Ld32(rt::Ld32(device + 10896)));
    for (uint32_t i = 0; i < blocks; i++) {
      const uint32_t a = rt::Ld32(query + 28 + i * 4);
      const uint32_t block = (((a >> 20) + 512) & 0x1000) + (a & 0x1FFFFFFF) - 0x40000000u;  // (as GetData does)
      if (rt::Ld32(block + 16) == 0xFFFFFEEDu || rt::Ld32(block + 20) == 0xFFFFFEEDu) return false;
    }
    return true;
  };
  const auto t0 = std::chrono::steady_clock::now();
  if (fence) rt::WaitGpuEvent(there, std::chrono::milliseconds(4), rt::Ld32(device + 10896), reached);
  else rt::WaitGpuEvent(there, std::chrono::milliseconds(4));
  g_queryWaitNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
  g_queryWaits++;
}
