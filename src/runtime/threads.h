#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "rt.h"

namespace rt {

struct TlsInfo {
  uint32_t slotCount = 64, rawAddress = 0, dataSize = 0, rawSize = 0;
};
void SetTlsInfo(const TlsInfo& t);

struct GuestThread {
  uint32_t id = 0;
  uint32_t kthread = 0;  // guest KTHREAD (dispatcher type 6; signalled on exit)
  uint32_t pcr = 0, tls = 0, tlsSlots = 0, stack = 0, stackSize = 0;
  uint32_t handle = 0;
  uint32_t startAddress = 0, startContext = 0, xapiStartup = 0;
  std::string name;
  PPCContext* ctx = nullptr;
  std::atomic<int> priority{0};      // guest base priority (KeSetBasePriorityThread)
  std::atomic<int> hostPriority{0};  // the priority last applied to the host thread
  std::atomic<int> suspendCount{0};
  // diagnostics: what the thread is blocked on (0 = running)
  std::atomic<uint32_t> waitObject{0}, waitCount{0}, waitLr{0};
  std::mutex mu;
  std::condition_variable cv;
  // Session stop: > 0 while in runtime (host) code, 0 while running game code.
  std::atomic<int> hostDepth{1};
  enum State { kRunning, kParked, kExited, kFrozen };
  std::atomic<int> state{kRunning};
  uintptr_t native = 0;  // mach thread port / Windows thread handle (0 until the thread starts)
};

// Creates a guest thread (ExCreateThread semantics). Returns null on failure.
GuestThread* CreateGuestThread(uint32_t stackSize, uint32_t xapiStartup, uint32_t start, uint32_t context,
                               bool suspended, const char* name = nullptr);
void ResumeGuestThread(GuestThread* t);  // decrements the suspend count
void SuspendGuestThread(GuestThread* t);
void SetThreadProcessor(GuestThread* t, uint32_t cpu);  // 0..5, stored in the PCR
uint32_t ThreadProcessor(GuestThread* t);
GuestThread* ThreadByObject(uint32_t kthread);
GuestThread* ThreadByHandle(uint32_t handle);
GuestThread* CurrentThread();  // null on non-guest host threads

// Host scheduling for the calling thread from a guest priority, as the console
// schedules it: 15 and up (time critical; the game's audio threads) runs above
// everything else, 1..14 above normal, 0 and below as created. A thread applies
// its own guest priority when it changes (at its next import).
void SetHostPriority(int guestPriority);
// CPU use of the guest threads since the previous call, busiest first:
// "RenderThread 92%, Job Manager - Job Thread #6 41%, ...", up to `top`
// threads (100% = one core). Also returns their total.
std::string GuestThreadCpuReport(double seconds, int top, double* totalPercent);
// Waits sleep until told, and check again after a while in case nothing tells
// them. These count the checks made with nothing having told them, by wait:
// a guest wait on objects, the command processor's WAIT_REG_MEM, the frame
// flag between the main thread and RenderThread, D3D's fence wait.
enum TimedCheck { kCheckObjects, kCheckGpuMemory, kCheckFrameFlag, kCheckFence, kTimedChecks };
extern std::atomic<uint64_t> g_timedChecks[kTimedChecks];
// Sleeps until `done` holds, `most` at longest. `done` is checked, under a
// lock and on the thread that raised it, at each GPU event: a fence's stores
// landed, an interrupt or vblank handler returned. The caller wakes only once
// it holds. False if nothing told it (time up, or the session is ending).
// `addr` and `reached`, if given: what the GPU stores that makes it hold (a
// guest address, and whether a value there, as the game reads it, is enough).
// The renderer may be holding that store until a render pass ends: it lets go.
bool WaitGpuEvent(const std::function<bool()>& done, std::chrono::milliseconds most, uint32_t addr = 0,
                  const std::function<bool(uint32_t)>& reached = nullptr);
// The main thread's waits for the adverts' occlusion queries (waits.cpp) since the last call.
void QueryWaits(uint64_t* waits, uint64_t* ns);
// A game thread waits for a fence, which one isn't known: held ones go.
void GpuFlushWanted();
// Perf log: those a second, and how many object waits found their object
// signalled with nothing having told them (the game signalled it with its own
// code, not an import), over the window since the last call.
std::string ObjectWaitReport(double seconds);
// Desktop diagnostics: samples every guest thread's link register (its last
// call site) for `seconds` and logs the most frequent ones per thread.
// The native handle (Windows) / port (Apple) of the live thread with that name, 0 if none (desktop profiling).
uintptr_t NativeThreadNamed(const std::string& name);
void ProfileGuestThreads(double seconds);
// Real-time scheduling for a host thread with a fixed period (the audio driver).
void SetHostRealtime(double periodMs, double computeMs);
// The calling thread's work may run on the efficiency cores (iOS: QoS utility; elsewhere as SetHostPriority(15)):
// the game's mixer and the XMA decoder, which work ahead of the audio driver.
void SetHostEfficient();
// The same while `on`; off puts the calling thread back to the scheduling it had at its first call (iOS; elsewhere
// nothing). For the GPU command thread at 30, 40 and 60 fps.
void SetHostEfficientWhile(bool on);
[[noreturn]] void ExitCurrentThread(uint32_t exitCode);

// Runs `fn` on the calling host thread as a guest thread (used for the
// runtime's own callback threads, e.g. vblank interrupts).
GuestThread* AdoptCurrentHostThread(const char* name);

// Dynamic TLS (KeTlsAlloc/Free/GetValue/SetValue).
uint32_t TlsAllocSlot();
void TlsFreeSlot(uint32_t slot);
uint32_t TlsGet(uint32_t slot);
void TlsSet(uint32_t slot, uint32_t value);

// Session stop: marks an adopted service thread as finished (its loop ended).
void ServiceThreadDone();
// Waits until every game thread is parked, exited or frozen (suspended while in
// game code); after `timeout` the rest are frozen wherever they are. The caller
// must not be a guest thread. Then forgets all threads (they never run again).
void StopAllThreads(std::chrono::milliseconds timeout);
// Host threads that touch guest state without running game code (timers, the
// timestamp bundle): counted so a stop waits for them to finish.
// Count one before starting the thread (ServiceStarting) and hold a
// ServiceScope in it, so a stop also waits for threads not yet running. The
// thread must return without touching guest state if Stopping() or if the
// session it was started in has ended (SessionId changed).
void ServiceStarting();
struct ServiceScope {
  ServiceScope() = default;  // adopts the count taken by ServiceStarting
  ~ServiceScope();
};
uint64_t SessionId();

// Logs every guest thread's state (diagnostics).
void DumpThreads();

// Guest call chain from ctx (diagnostics only).
std::string GuestBacktrace(PPCContext* ctx);
}  // namespace rt
