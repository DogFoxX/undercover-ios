// xboxkrnl imports: threads, synchronisation, time, memory, objects, Rtl, Xex.
#include <chrono>
#include <cstdarg>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <thread>

#include <TinySHA1.hpp>

#include "loader.h"
#include "objects.h"
#include "pause.h"
#include "threads.h"

using namespace rt;

namespace {

void Spin(uint32_t lock) {
  uint32_t me = __builtin_bswap32(CurrentThreadObject() ? CurrentThreadObject() : 1);
  int n = 0;
  for (;;) {
    uint32_t expected = 0;
    if (Atom32(lock).compare_exchange_weak(expected, me, std::memory_order_acquire)) return;
    if (++n > 64) {
      if (Stopping()) Park();  // the holder may never release it now
      std::this_thread::yield();
    }
  }
}

int64_t FileTimeNow() {
  using namespace std::chrono;
  return duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count() / 100 + 116444736000000000ll;
}

std::string FormatGuest(PPCContext& ctx, uint32_t fmt, int firstArg, uint32_t vaList = 0);
}  // namespace

// ------------------------------------------------------------------ time

namespace rt {
uint64_t HostTicks() { return __rdtsc(); }
uint64_t HostTickFrequency() {
#if defined(__aarch64__)
  uint64_t f;
  asm volatile("mrs %0, cntfrq_el0" : "=r"(f));
  return f;
#else
  // Calibrate the TSC once against the steady clock.
  static uint64_t freq = [] {
    using namespace std::chrono;
    auto t0 = steady_clock::now();
    uint64_t c0 = __rdtsc();
    std::this_thread::sleep_for(milliseconds(50));
    uint64_t c1 = __rdtsc();
    double s = duration<double>(steady_clock::now() - t0).count();
    return (uint64_t)((c1 - c0) / s);
  }();
  return freq;
#endif
}
}  // namespace rt

// The console's timebase runs at 50 MHz from power-on; KeQueryPerformanceFrequency
// reports 50,000,000. mftb in recompiled code calls PsGuestTimebase.
constexpr uint64_t kGuestTimebaseHz = 50000000;
extern "C" uint64_t PsGuestTimebase() {
  static const uint64_t base = HostTicks();
  static const uint64_t freq = HostTickFrequency();
  // Time spent paused (app in the background) does not pass for the game.
  uint64_t now = HostTicks();
  uint64_t d = now - base - rt::PausedHostTicks(now);  // split so the product stays in 64 bits
  return d / freq * kGuestTimebaseHz + d % freq * kGuestTimebaseHz / freq;
}

GUEST_IMPORT(KeQueryPerformanceFrequency) { RT_RETURN(kGuestTimebaseHz); }

GUEST_IMPORT(KeQuerySystemTime) {
  if (ARG(3)) St64(ARG(3), (uint64_t)FileTimeNow());
}

GUEST_IMPORT(KeDelayExecutionThread) {
  // (mode, alertable, interval*) ; negative = relative 100 ns
  int64_t t = ARG(5) ? (int64_t)Ld64(ARG(5)) : 0;
  int64_t rel = t < 0 ? -t : std::max<int64_t>(0, t - FileTimeNow());
  if (rel == 0)
    std::this_thread::yield();
  else
    StopWaitFor(std::chrono::nanoseconds(rel * 100));
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtYieldExecution) {
  std::this_thread::yield();
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(RtlTimeToTimeFields) {
  int64_t t = (int64_t)Ld64(ARG(3));
  int64_t ms = (t / 10000) % 1000;
  time_t unix = (time_t)(t / 10000000 - 11644473600ll);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &unix);
#else
  gmtime_r(&unix, &tm);
#endif
  uint32_t f = ARG(4);
  St16(f + 0, (uint16_t)(tm.tm_year + 1900));
  St16(f + 2, (uint16_t)(tm.tm_mon + 1));
  St16(f + 4, (uint16_t)tm.tm_mday);
  St16(f + 6, (uint16_t)tm.tm_hour);
  St16(f + 8, (uint16_t)tm.tm_min);
  St16(f + 10, (uint16_t)tm.tm_sec);
  St16(f + 12, (uint16_t)ms);
  St16(f + 14, (uint16_t)tm.tm_wday);
}

GUEST_IMPORT(RtlTimeFieldsToTime) {
  uint32_t f = ARG(3);
  std::tm tm{};
  tm.tm_year = Ld16(f) - 1900;
  tm.tm_mon = Ld16(f + 2) - 1;
  tm.tm_mday = Ld16(f + 4);
  tm.tm_hour = Ld16(f + 6);
  tm.tm_min = Ld16(f + 8);
  tm.tm_sec = Ld16(f + 10);
#ifdef _WIN32
  int64_t unix = _mkgmtime(&tm);
#else
  int64_t unix = timegm(&tm);
#endif
  St64(ARG(4), (uint64_t)((unix + 11644473600ll) * 10000000 + Ld16(f + 12) * 10000ll));
  RT_RETURN(1);
}

// ------------------------------------------------------------------ threads

GUEST_IMPORT(ExCreateThread) {
  // (handle*, stackSize, threadId*, xapiStartup, start, context, flags)
  uint32_t flags = ARG(9);
  GuestThread* t = CreateGuestThread(ARG(4), ARG(6), ARG(7), ARG(8), flags & 1);
  if (!t) RT_RETURN(STATUS_NO_MEMORY);
  if (uint32_t mask = flags >> 24) SetThreadProcessor(t, __builtin_ctz(mask));  // high byte: processor mask
  if (ARG(3)) St32(ARG(3), t->handle);
  if (ARG(5)) St32(ARG(5), t->id);
  PS_LOG("thread", "ExCreateThread id %u start %08X ctx %08X stack %X flags %X", t->id, ARG(7), ARG(8), ARG(4), flags);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(ExTerminateThread) { ExitCurrentThread(ARG(3)); }

GUEST_IMPORT(NtResumeThread) {
  GuestThread* t = ThreadByHandle(ARG(3));
  if (!t) RT_RETURN(STATUS_INVALID_HANDLE);
  uint32_t prev = (uint32_t)t->suspendCount.load();
  ResumeGuestThread(t);
  if (ARG(4)) St32(ARG(4), prev);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(KeResumeThread) {
  GuestThread* t = ThreadByObject(ARG(3));
  if (!t) RT_RETURN(0);
  uint32_t prev = (uint32_t)t->suspendCount.load();
  ResumeGuestThread(t);
  RT_RETURN(prev);
}

GUEST_IMPORT(NtSuspendThread) {
  GuestThread* t = ThreadByHandle(ARG(3));
  if (!t) RT_RETURN(STATUS_INVALID_HANDLE);
  uint32_t prev = (uint32_t)t->suspendCount.load();
  SuspendGuestThread(t);
  if (ARG(4)) St32(ARG(4), prev);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(KeSetAffinityThread) {
  // (thread, affinity mask, previous*)
  GuestThread* t = ThreadByObject(ARG(3));
  uint32_t prev = 1u << ThreadProcessor(t);
  if (t && ARG(4)) SetThreadProcessor(t, __builtin_ctz(ARG(4)));
  if (ARG(5)) St32(ARG(5), prev);
  RT_RETURN(prev);
}
GUEST_IMPORT(KeQueryBasePriorityThread) {
  GuestThread* t = ThreadByObject(ARG(3));
  RT_RETURN(t ? t->priority.load() : 0);
}
GUEST_IMPORT(KeSetBasePriorityThread) {
  GuestThread* t = ThreadByObject(ARG(3));
  int prev = t ? t->priority.load() : 0;
  if (t) {
    t->priority = (int)ARG(4);
    PS_LOG("thread", "priority: thread %u '%s' -> %d", t->id, t->name.c_str(), (int)ARG(4));
  }
  RT_RETURN(prev);
}
GUEST_IMPORT(KeSetDisableBoostThread) { RT_RETURN(0); }
GUEST_IMPORT(KeGetCurrentProcessType) { RT_RETURN(1); }  // title process
GUEST_IMPORT(KeEnterCriticalRegion) {}
GUEST_IMPORT(KeLeaveCriticalRegion) {}
GUEST_IMPORT(KeLockL2) {}
GUEST_IMPORT(KeUnlockL2) {}
GUEST_IMPORT(KeEnableFpuExceptions) {}
GUEST_IMPORT(KiApcNormalRoutineNop) {}

GUEST_IMPORT(KeTlsAlloc) { RT_RETURN(TlsAllocSlot()); }
GUEST_IMPORT(KeTlsFree) {
  TlsFreeSlot(ARG(3));
  RT_RETURN(1);
}
GUEST_IMPORT(KeTlsGetValue) { RT_RETURN(TlsGet(ARG(3))); }
GUEST_IMPORT(KeTlsSetValue) {
  TlsSet(ARG(3), ARG(4));
  RT_RETURN(1);
}

GUEST_IMPORT(ObLookupThreadByThreadId) {
  // Thread ids are small and sequential; search the handle table by id.
  for (uint32_t h = 0xF8000004; h < 0xF8000004 + 4 * 4096; h += 4) {
    GuestThread* t = ThreadByHandle(h);
    if (t && t->id == ARG(3)) {
      St32(ARG(4), t->kthread);
      RT_RETURN(STATUS_SUCCESS);
    }
  }
  RT_RETURN(STATUS_INVALID_PARAMETER);
}

// ------------------------------------------------------------------ dispatcher objects (Ke*)

GUEST_IMPORT(KeInitializeSemaphore) {
  uint32_t s = ARG(3);
  St8(s, kSemaphore);
  St8(s + 2, 0x14 / 4);
  St32(s + 4, ARG(4));
  St32(s + 8, s + 8);
  St32(s + 12, s + 8);
  St32(s + 0x10, ARG(5));
}

GUEST_IMPORT(KeSetEvent) { RT_RETURN(SetEvent(ARG(3))); }
GUEST_IMPORT(KeResetEvent) { RT_RETURN(ResetEvent(ARG(3))); }
GUEST_IMPORT(KePulseEvent) { RT_RETURN(PulseEvent(ARG(3))); }

GUEST_IMPORT(KeReleaseSemaphore) {
  bool overflow;
  int32_t prev = ReleaseSemaphore(ARG(3), (int32_t)ARG(5), &overflow);
  RT_RETURN(prev);
}

GUEST_IMPORT(KeWaitForSingleObject) {
  // (object, reason, mode, alertable, timeout*)
  uint32_t obj = ARG(3);
  bool inf;
  int64_t t;
  ReadTimeout(ARG(7), &inf, &t);
  RT_RETURN(WaitObjects(&obj, 1, true, inf, t));
}

GUEST_IMPORT(KeWaitForMultipleObjects) {
  // (count, objects**, waitType(0=all,1=any), reason, mode, alertable, timeout*, waitBlocks)
  uint32_t n = ARG(3);
  if (n > 64) RT_RETURN(STATUS_INVALID_PARAMETER);
  uint32_t objs[64];
  for (uint32_t i = 0; i < n; i++) objs[i] = Ld32(ARG(4) + i * 4);
  bool inf;
  int64_t t;
  ReadTimeout(ARG(9), &inf, &t);
  RT_RETURN(WaitObjects(objs, (int)n, ARG(5) == 0, inf, t));
}

// ------------------------------------------------------------------ dispatcher objects (Nt*, handles)

GUEST_IMPORT(NtCreateEvent) {
  // (handle*, attributes, type(0 notification,1 sync), initialState)
  uint32_t o = NewDispatcher(ARG(5) ? kSynchronizationEvent : kNotificationEvent, ARG(6) ? 1 : 0);
  St32(ARG(3), NewHandle(o));
  RT_RETURN(STATUS_SUCCESS);
}

#define HANDLE_OBJ(h, var)                                   \
  uint32_t var = 0;                                          \
  if (!HandleObject((h), &var)) RT_RETURN(STATUS_INVALID_HANDLE)

GUEST_IMPORT(NtSetEvent) {
  HANDLE_OBJ(ARG(3), o);
  int32_t prev = SetEvent(o);
  if (ARG(4)) St32(ARG(4), (uint32_t)prev);
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(NtClearEvent) {
  HANDLE_OBJ(ARG(3), o);
  ResetEvent(o);
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(NtPulseEvent) {
  HANDLE_OBJ(ARG(3), o);
  int32_t prev = PulseEvent(o);
  if (ARG(4)) St32(ARG(4), (uint32_t)prev);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtCreateSemaphore) {
  // (handle*, attributes, initial, maximum)
  uint32_t o = NewDispatcher(kSemaphore, (int32_t)ARG(5));
  St32(o + 0x10, ARG(6));
  St32(ARG(3), NewHandle(o));
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(NtReleaseSemaphore) {
  HANDLE_OBJ(ARG(3), o);
  bool overflow;
  int32_t prev = ReleaseSemaphore(o, (int32_t)ARG(4), &overflow);
  if (ARG(5)) St32(ARG(5), (uint32_t)prev);
  RT_RETURN(overflow ? STATUS_SEMAPHORE_LIMIT_EXCEEDED : STATUS_SUCCESS);
}

GUEST_IMPORT(NtCreateMutant) {
  // (handle*, attributes, initialOwner)
  uint32_t o = NewDispatcher(kMutant, ARG(5) ? 0 : 1);
  if (ARG(5)) St32(o + 0x10, CurrentThreadId());
  St32(ARG(3), NewHandle(o));
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(NtReleaseMutant) {
  HANDLE_OBJ(ARG(3), o);
  bool notOwner;
  int32_t prev = ReleaseMutant(o, false, &notOwner);
  if (ARG(4)) St32(ARG(4), (uint32_t)prev);
  RT_RETURN(notOwner ? STATUS_MUTANT_NOT_OWNED : STATUS_SUCCESS);
}

GUEST_IMPORT(NtWaitForSingleObjectEx) {
  // (handle, mode, alertable, timeout*)
  HANDLE_OBJ(ARG(3), o);
  bool inf;
  int64_t t;
  ReadTimeout(ARG(6), &inf, &t);
  RT_RETURN(WaitObjects(&o, 1, true, inf, t));
}

GUEST_IMPORT(NtWaitForMultipleObjectsEx) {
  // (count, handles*, waitType, mode, alertable, timeout*)
  uint32_t n = ARG(3);
  if (n > 64) RT_RETURN(STATUS_INVALID_PARAMETER);
  uint32_t objs[64];
  for (uint32_t i = 0; i < n; i++)
    if (!HandleObject(Ld32(ARG(4) + i * 4), &objs[i])) RT_RETURN(STATUS_INVALID_HANDLE);
  bool inf;
  int64_t t;
  ReadTimeout(ARG(8), &inf, &t);
  RT_RETURN(WaitObjects(objs, (int)n, ARG(5) == 0, inf, t));
}

GUEST_IMPORT(NtSignalAndWaitForSingleObjectEx) {
  // (signal handle, wait handle, mode, alertable, timeout*)
  HANDLE_OBJ(ARG(3), s);
  HANDLE_OBJ(ARG(4), w);
  switch (Ld8(s)) {
    case kSemaphore: {
      bool o;
      ReleaseSemaphore(s, 1, &o);
      break;
    }
    case kMutant: {
      bool no;
      ReleaseMutant(s, false, &no);
      break;
    }
    default: SetEvent(s); break;
  }
  bool inf;
  int64_t t;
  ReadTimeout(ARG(7), &inf, &t);
  RT_RETURN(WaitObjects(&w, 1, true, inf, t));
}

GUEST_IMPORT(NtClose) { RT_RETURN(CloseHandle(ARG(3)) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE); }

GUEST_IMPORT(NtDuplicateObject) {
  // (source handle, target handle*, options) ; DUPLICATE_CLOSE_SOURCE = 1
  uint32_t h = DuplicateHandle(ARG(3));
  if (!h) RT_RETURN(STATUS_INVALID_HANDLE);
  if (ARG(4)) St32(ARG(4), h);
  if (ARG(5) & 1) CloseHandle(ARG(3));
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(ObReferenceObjectByHandle) {
  // (handle, objectType, object*)
  uint32_t o = 0;
  if (!HandleObject(ARG(3), &o)) RT_RETURN(STATUS_INVALID_HANDLE);
  if (ARG(5)) St32(ARG(5), o);
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(ObDereferenceObject) {}
GUEST_IMPORT(ObReferenceObject) {}  // (TU3; objects here are not reference counted)
GUEST_IMPORT(ObOpenObjectByPointer) {
  // (object, type, handle*)
  if (ARG(5)) St32(ARG(5), NewHandle(ARG(3)));
  RT_RETURN(STATUS_SUCCESS);
}

// ---- timers: a host thread per armed timer signals the guest object ----
namespace {
struct TimerState {
  std::mutex mu;
  uint64_t generation = 0;
};
std::mutex g_timerMu;
std::map<uint32_t, std::shared_ptr<TimerState>> g_timers;
}  // namespace

GUEST_IMPORT(NtCreateTimer) {
  // (handle*, attributes, type(0 notification, 1 sync))
  uint32_t o = NewDispatcher(ARG(5) ? kSynchronizationTimer : kNotificationTimer, 0);
  St32(ARG(3), NewHandle(o));
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtSetTimerEx) {
  // (handle, dueTime*, apcRoutine, apcMode, apcContext, resume, period(ms), previousState*)
  HANDLE_OBJ(ARG(3), o);
  int64_t due = (int64_t)Ld64(ARG(4));
  int64_t rel = due < 0 ? -due : std::max<int64_t>(0, due - FileTimeNow());
  uint32_t periodMs = ARG(9);
  if (ARG(5)) PS_LOG("rt", "NtSetTimerEx: APC routine %08X not delivered", ARG(5));
  std::shared_ptr<TimerState> st;
  {
    std::lock_guard<std::mutex> l(g_timerMu);
    auto& p = g_timers[o];
    if (!p) p = std::make_shared<TimerState>();
    st = p;
  }
  uint64_t gen;
  {
    std::lock_guard<std::mutex> l(st->mu);
    gen = ++st->generation;
  }
  SignalObject(o, 0);
  ServiceStarting();
  std::thread([st, gen, o, rel, periodMs, session = SessionId()] {
    ServiceScope live;
    auto next = std::chrono::steady_clock::now() + std::chrono::nanoseconds(rel * 100);
    for (;;) {
      if (StopWaitUntil(next) || SessionId() != session) return;
      {
        std::lock_guard<std::mutex> l(st->mu);
        if (st->generation != gen) return;
      }
      SignalObject(o, 1);
      if (!periodMs) return;
      next += std::chrono::milliseconds(periodMs);
    }
  }).detach();
  if (ARG(10)) St32(ARG(10), 0);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtCancelTimer) {
  HANDLE_OBJ(ARG(3), o);
  {
    std::lock_guard<std::mutex> l(g_timerMu);
    auto it = g_timers.find(o);
    if (it != g_timers.end()) {
      std::lock_guard<std::mutex> l2(it->second->mu);
      it->second->generation++;
    }
  }
  if (ARG(4)) St32(ARG(4), Ld32(o + 4));
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtQueueApcThread) {
  PS_LOG("rt", "NtQueueApcThread(%08X, routine %08X) not delivered", ARG(3), ARG(4));
  RT_RETURN(STATUS_SUCCESS);
}

// ------------------------------------------------------------------ critical sections & spinlocks
// X_RTL_CRITICAL_SECTION: +0 header (sync event), +0x10 lock_count (-1 free), +0x14 recursion, +0x18 owner

static void InitCriticalSection(uint32_t cs) {
  St8(cs, kSynchronizationEvent);
  St8(cs + 2, 4);
  St32(cs + 4, 0);
  St32(cs + 8, cs + 8);
  St32(cs + 12, cs + 8);
  St32(cs + 0x10, 0xFFFFFFFF);
  St32(cs + 0x14, 0);
  St32(cs + 0x18, 0);
}
GUEST_IMPORT(RtlInitializeCriticalSection) { InitCriticalSection(ARG(3)); }
// (section, spin count): waiting threads spin as RtlEnterCriticalSection has them do.
GUEST_IMPORT(RtlInitializeCriticalSectionAndSpinCount) {
  InitCriticalSection(ARG(3));
  RT_RETURN(STATUS_SUCCESS);
}

namespace {
int32_t AtomicAddBE(uint32_t addr, int32_t delta) {
  auto& a = Atom32(addr);
  uint32_t cur = a.load();
  for (;;) {
    int32_t v = (int32_t)__builtin_bswap32(cur) + delta;
    if (a.compare_exchange_weak(cur, __builtin_bswap32((uint32_t)v))) return v;
  }
}
}  // namespace

GUEST_IMPORT(RtlEnterCriticalSection) {
  uint32_t cs = ARG(3), me = CurrentThreadObject();
  if (Ld32(cs + 0x18) == me) {
    St32(cs + 0x14, Ld32(cs + 0x14) + 1);
    AtomicAddBE(cs + 0x10, 1);
    return;
  }
  // brief spin before blocking
  for (int i = 0; i < 256; i++) {
    uint32_t expected = 0xFFFFFFFF;  // -1 is byte-order symmetric
    if (Atom32(cs + 0x10).compare_exchange_weak(expected, 0)) {
      St32(cs + 0x18, me);
      St32(cs + 0x14, 1);
      return;
    }
  }
  if (AtomicAddBE(cs + 0x10, 1) != 0) {
    uint32_t ev = cs;
    WaitObjects(&ev, 1, true, true, 0);
  }
  St32(cs + 0x18, me);
  St32(cs + 0x14, 1);
}

GUEST_IMPORT(RtlTryEnterCriticalSection) {
  uint32_t cs = ARG(3), me = CurrentThreadObject();
  if (Ld32(cs + 0x18) == me) {
    St32(cs + 0x14, Ld32(cs + 0x14) + 1);
    AtomicAddBE(cs + 0x10, 1);
    RT_RETURN(1);
  }
  uint32_t expected = 0xFFFFFFFF;
  if (Atom32(cs + 0x10).compare_exchange_strong(expected, 0)) {
    St32(cs + 0x18, me);
    St32(cs + 0x14, 1);
    RT_RETURN(1);
  }
  RT_RETURN(0);
}

GUEST_IMPORT(RtlLeaveCriticalSection) {
  uint32_t cs = ARG(3);
  uint32_t rec = Ld32(cs + 0x14) - 1;
  St32(cs + 0x14, rec);
  if (rec) {
    AtomicAddBE(cs + 0x10, -1);
    return;
  }
  St32(cs + 0x18, 0);
  if (AtomicAddBE(cs + 0x10, -1) >= 0) SetEvent(cs);  // wake one waiter (sync event)
}

// IRQL: raising to DISPATCH_LEVEL on the 360 stops other threads from running
// on that hardware thread, and the XDK relies on it for per-processor data.
// Several host threads share each emulated processor number, so DPC level
// holds a per-processor recursive lock.
namespace {
std::recursive_mutex* g_cpuLock = new std::recursive_mutex[6];  // per session (see KernelReset)
thread_local uint32_t t_irql = 0;

uint32_t CpuIndex() {
  GuestThread* t = CurrentThread();
  return t ? Ld8(t->pcr + 0x10C) % 6 : 0;
}
uint32_t RaiseToDpc() {
  uint32_t old = t_irql;
  if (old < 2) g_cpuLock[CpuIndex()].lock();
  t_irql = 2;
  return old;
}
void LowerTo(uint32_t irql) {
  if (t_irql >= 2 && irql < 2) g_cpuLock[CpuIndex()].unlock();
  t_irql = irql;
}
}  // namespace

namespace rt {
void KernelReset() {
  g_cpuLock = new std::recursive_mutex[6];  // the old ones may be held by a stopped thread
  std::lock_guard<std::mutex> l(g_timerMu);
  g_timers.clear();
}
}  // namespace rt

GUEST_IMPORT(KeAcquireSpinLockAtRaisedIrql) { Spin(ARG(3)); }
GUEST_IMPORT(KeReleaseSpinLockFromRaisedIrql) { Atom32(ARG(3)).store(0, std::memory_order_release); }
GUEST_IMPORT(KeTryToAcquireSpinLockAtRaisedIrql) {
  uint32_t expected = 0, me = __builtin_bswap32(CurrentThreadObject() ? CurrentThreadObject() : 1);
  RT_RETURN(Atom32(ARG(3)).compare_exchange_strong(expected, me) ? 1 : 0);
}
GUEST_IMPORT(KfAcquireSpinLock) {
  uint32_t old = RaiseToDpc();
  Spin(ARG(3));
  RT_RETURN(old);
}
GUEST_IMPORT(KfReleaseSpinLock) {
  // (lock, oldIrql)
  Atom32(ARG(3)).store(0, std::memory_order_release);
  LowerTo(ARG(4));
}
GUEST_IMPORT(KeRaiseIrqlToDpcLevel) { RT_RETURN(RaiseToDpc()); }
GUEST_IMPORT(KfLowerIrql) { LowerTo(ARG(3)); }

// ------------------------------------------------------------------ memory

GUEST_IMPORT(ExAllocatePool) { RT_RETURN(Alloc(Region::Virtual, ARG(3), 0x1000)); }
GUEST_IMPORT(ExAllocatePoolWithTag) { RT_RETURN(Alloc(Region::Virtual, ARG(3), 0x1000)); }
GUEST_IMPORT(ExFreePool) { Free(ARG(3)); }
GUEST_IMPORT(ExAllocatePoolTypeWithTag) { RT_RETURN(Alloc(Region::Virtual, ARG(3), 0x1000)); }  // (TU3)

GUEST_IMPORT(NtAllocateVirtualMemory) {
  // (base*, size*, allocationType, protect, unknown)
  uint32_t want = Ld32(ARG(3)), size = Ld32(ARG(4)), type = ARG(5);
  if (want && AllocationSize(want)) RT_RETURN(STATUS_SUCCESS);  // commit of a reserved range
  if (want) PS_LOG("rt", "NtAllocateVirtualMemory at fixed %08X (+%X) not honoured", want, size);
  uint32_t align = (type & 0x20000000) ? 0x1000000 : 0x10000;  // large pages: 16 MiB
  uint32_t a = Alloc(Region::Virtual, size, align);
  if (!a) RT_RETURN(STATUS_NO_MEMORY);
  St32(ARG(3), a);
  St32(ARG(4), (size + 0xFFF) & ~0xFFFu);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtFreeVirtualMemory) {
  // (base*, size*, freeType, unknown) ; MEM_RELEASE = 0x8000
  if (ARG(5) & 0x8000) Free(Ld32(ARG(3)));
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtQueryVirtualMemory) {
  // (base, info*) -> MEMORY_BASIC_INFORMATION
  uint32_t a = ARG(3), info = ARG(4);
  uint32_t size = AllocationSize(a);
  St32(info + 0, a & ~0xFFFu);
  St32(info + 4, a & ~0xFFFu);
  St32(info + 8, 4);
  St32(info + 12, size ? size : 0x1000);
  St32(info + 16, size ? 0x1000 : 0x10000);  // MEM_COMMIT / MEM_FREE
  St32(info + 20, 4);                        // PAGE_READWRITE
  St32(info + 24, 0x20000);                  // MEM_PRIVATE
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(NtProtectVirtualMemory) { RT_RETURN(STATUS_SUCCESS); }

// PS_TRACE_PHYS, or Log Level Debug: physical allocations with who made them.
static bool PhysTrace() {
  static const bool env = getenv("PS_TRACE_PHYS") != nullptr;
  return env || ps::LogTraces();
}

GUEST_IMPORT(MmAllocatePhysicalMemoryEx) {
  // (flags, size, protect, minAddress, maxAddress, alignment)
  uint32_t align = ARG(8) ? ARG(8) : 0x1000;
  if (align < 0x1000) align = 0x1000;
  if ((ARG(5) & 0x80000000u) && align < 0x1000000) align = 0x1000000;  // MEM_16MB_PAGES
  else if ((ARG(5) & 0x20000000u) && align < 0x10000) align = 0x10000;  // MEM_LARGE_PAGES (64 KiB)
  uint32_t a = Alloc(Region::Physical, ARG(4), align);
  if (PhysTrace())
    PS_LOG("mem", "phys alloc %X (prot %X, range %08X-%08X, align %X) -> %08X%s", ARG(4), ARG(5), ARG(6), ARG(7),
           ARG(8), a, GuestBacktrace(&ctx).c_str());
  RT_RETURN(a);
}
GUEST_IMPORT(MmAllocatePhysicalMemory) { RT_RETURN(Alloc(Region::Physical, ARG(4), 0x1000)); }
GUEST_IMPORT(MmFreePhysicalMemory) {
  if (PhysTrace()) PS_LOG("mem", "phys free %08X (type %X)%s", ARG(4), ARG(3), GuestBacktrace(&ctx).c_str());
  Free(ARG(4));
}
GUEST_IMPORT(MmGetPhysicalAddress) { RT_RETURN(ARG(3) & 0x1FFFFFFF); }
GUEST_IMPORT(MmQueryAddressProtect) { RT_RETURN(4); }
GUEST_IMPORT(MmSetAddressProtect) {}
GUEST_IMPORT(MmQueryAllocationSize) { RT_RETURN(AllocationSize(ARG(3))); }
GUEST_IMPORT(MmQueryStatistics) {
  uint32_t s = ARG(3);
  uint32_t len = Ld32(s);
  memset(Host(s + 4), 0, len > 4 ? len - 4 : 0);
  St32(s + 4, 0x20000);  // total physical pages (512 MiB / 4 KiB)
  St32(s + 8, 0x10000);  // kernel pages
  St32(s + 12, 0x8000);  // title available pages
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(MmLockAndMapSegmentArray) { RT_RETURN(STATUS_SUCCESS); }
GUEST_IMPORT(MmUnlockAndUnmapSegmentArray) {}

// ------------------------------------------------------------------ Rtl helpers

GUEST_IMPORT(RtlInitAnsiString) {
  uint32_t s = ARG(3), src = ARG(4);
  uint16_t len = src ? (uint16_t)strlen((const char*)Host(src)) : 0;
  St16(s, len);
  St16(s + 2, src ? len + 1 : 0);
  St32(s + 4, src);
}

// (TU3) Compares two char strings of given lengths (0xFFFFFFFF: zero-terminated):
// <0, 0 or >0, like strncmp then the lengths; case-insensitively when asked.
GUEST_IMPORT(RtlCompareStringN) {
  uint32_t s1 = ARG(3), n1 = ARG(4), s2 = ARG(5), n2 = ARG(6);
  bool ci = ARG(7) != 0;
  if (n1 == 0xFFFFFFFFu) n1 = s1 ? (uint32_t)strlen((const char*)Host(s1)) : 0;
  if (n2 == 0xFFFFFFFFu) n2 = s2 ? (uint32_t)strlen((const char*)Host(s2)) : 0;
  uint32_t n = std::min(n1, n2);
  for (uint32_t i = 0; i < n; i++) {
    int a = Ld8(s1 + i), b = Ld8(s2 + i);
    if (ci) {
      a = toupper(a);
      b = toupper(b);
    }
    if (a != b) RT_RETURN(uint32_t(a - b));
  }
  RT_RETURN(uint32_t(int32_t(n1) - int32_t(n2)));
}
// (TU3) Upper case of a UTF-16 character (ASCII and Latin-1 letters).
GUEST_IMPORT(RtlUpcaseUnicodeChar) {
  uint32_t c = ARG(3) & 0xFFFF;
  if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7)) c -= 0x20;
  RT_RETURN(c);
}

GUEST_IMPORT(RtlCompareMemory) {
  uint32_t n = ARG(5), i = 0;
  while (i < n && Ld8(ARG(3) + i) == Ld8(ARG(4) + i)) i++;
  RT_RETURN(i);
}
GUEST_IMPORT(RtlCompareMemoryUlong) {
  uint32_t n = ARG(4) & ~3u, i = 0;
  while (i < n && Ld32(ARG(3) + i) == ARG(5)) i += 4;
  RT_RETURN(i);
}
GUEST_IMPORT(RtlFillMemoryUlong) {
  for (uint32_t i = 0; i + 4 <= ARG(4); i += 4) St32(ARG(3) + i, ARG(5));
}

GUEST_IMPORT(RtlMultiByteToUnicodeN) {
  // (unicode out, maxBytes, resultBytes*, multibyte, multibyteBytes)
  uint32_t n = std::min(ARG(4) / 2, ARG(7));
  for (uint32_t i = 0; i < n; i++) St16(ARG(3) + i * 2, Ld8(ARG(6) + i));
  if (ARG(5)) St32(ARG(5), n * 2);
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(RtlUnicodeToMultiByteN) {
  // (multibyte out, maxBytes, resultBytes*, unicode, unicodeBytes)
  uint32_t n = std::min(ARG(4), ARG(7) / 2);
  for (uint32_t i = 0; i < n; i++) {
    uint16_t c = Ld16(ARG(6) + i * 2);
    St8(ARG(3) + i, c < 0x100 ? (uint8_t)c : '?');
  }
  if (ARG(5)) St32(ARG(5), n);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(RtlNtStatusToDosError) {
  uint32_t s = ARG(3);
  switch (s) {
    case STATUS_SUCCESS: RT_RETURN(0);
    case STATUS_NO_SUCH_FILE:
    case STATUS_OBJECT_NAME_NOT_FOUND: RT_RETURN(2);
    case STATUS_OBJECT_PATH_NOT_FOUND: RT_RETURN(3);
    case STATUS_ACCESS_DENIED: RT_RETURN(5);
    case STATUS_INVALID_HANDLE: RT_RETURN(6);
    case STATUS_NO_MEMORY: RT_RETURN(8);
    case STATUS_NO_MORE_FILES: RT_RETURN(18);
    case STATUS_END_OF_FILE: RT_RETURN(38);
    case STATUS_INVALID_PARAMETER: RT_RETURN(87);
    case STATUS_OBJECT_NAME_COLLISION: RT_RETURN(183);
    case STATUS_PENDING: RT_RETURN(997);
    default: RT_RETURN((s & 0xFFFF0000) == 0x80070000 ? (s & 0xFFFF) : 317);
  }
}

GUEST_IMPORT(RtlRaiseException) {
  uint32_t rec = ARG(3);
  uint32_t code = Ld32(rec);
  if (code == 0x406D1388) {  // SetThreadName: params[1] = name, params[2] = thread id
    uint32_t info = rec + 0x14;
    uint32_t name = Ld32(info + 4);
    PS_LOG("thread", "thread %d named '%s'", (int)Ld32(info + 8), name ? (const char*)Host(name) : "");
    uint32_t id = Ld32(info + 8);
    GuestThread* t = id == 0xFFFFFFFF ? CurrentThread() : nullptr;
    for (uint32_t h = 0xF8000004; !t && h < 0xF8000004 + 4 * 4096; h += 4)
      if (GuestThread* c = ThreadByHandle(h); c && c->id == id) t = c;
    if (t && name) t->name = (const char*)Host(name);
    return;
  }
  PS_LOG("rt", "RtlRaiseException code %08X flags %08X at %08X", code, Ld32(rec + 4), Ld32(rec + 12));
}

GUEST_IMPORT(RtlUnwind) { PS_LOG("rt", "RtlUnwind(%08X, %08X) unsupported", ARG(3), ARG(4)); }

GUEST_IMPORT(RtlImageXexHeaderField) {
  // (xexHeaderBase, key) -> inline value for keys ending 0x00/0x01, else pointer
  uint32_t hdr = ARG(3), key = ARG(4);
  if (!hdr) RT_RETURN(0);
  uint32_t count = Ld32(hdr + 20);
  for (uint32_t i = 0; i < count; i++) {
    uint32_t k = Ld32(hdr + 24 + i * 8), v = Ld32(hdr + 28 + i * 8);
    if (k != key) continue;
    if ((key & 0xFF) == 0) RT_RETURN(v);
    if ((key & 0xFF) == 1) RT_RETURN(hdr + 28 + i * 8);
    RT_RETURN(hdr + v);
  }
  RT_RETURN(0);
}

// ------------------------------------------------------------------ debug, config, misc

GUEST_IMPORT(DbgPrint) { PS_LOG("guest", "%s", FormatGuest(ctx, ARG(3), 4).c_str()); }
GUEST_IMPORT(DbgBreakPoint) { PS_LOG("rt", "DbgBreakPoint"); }
GUEST_IMPORT(sprintf) {
  std::string s = FormatGuest(ctx, ARG(4), 5);
  memcpy(Host(ARG(3)), s.c_str(), s.size() + 1);
  RT_RETURN(s.size());
}

GUEST_IMPORT(_vsnprintf) {
  // (buffer, count, format, va_list)
  std::string s = FormatGuest(ctx, ARG(5), 0, ARG(6));
  uint32_t n = ARG(4);
  if (!n) RT_RETURN(0xFFFFFFFF);
  uint32_t len = std::min<uint32_t>((uint32_t)s.size(), n);
  memcpy(Host(ARG(3)), s.data(), len);
  if (len < n) St8(ARG(3) + len, 0);
  RT_RETURN(s.size() < n ? (uint32_t)s.size() : 0xFFFFFFFF);
}

GUEST_IMPORT(__C_specific_handler) {
  PS_LOG("rt", "__C_specific_handler called: SEH is not supported");
  RT_RETURN(1);  // ExceptionContinueSearch
}

GUEST_IMPORT(KeBugCheck) {
  PS_LOG("rt", "KeBugCheck %08X", ARG(3));
  abort();
}
GUEST_IMPORT(KeBugCheckEx) {
  PS_LOG("rt", "KeBugCheckEx %08X (%08X %08X %08X %08X)", ARG(3), ARG(4), ARG(5), ARG(6), ARG(7));
  abort();
}
GUEST_IMPORT(HalReturnToFirmware) {
  PS_LOG("rt", "HalReturnToFirmware(%u): game requested exit", ARG(3));
  _Exit(0);
}

GUEST_IMPORT(ExGetXConfigSetting) {
  // (category, setting, buffer, bufferSize, requiredSize*)
  uint16_t cat = (uint16_t)ARG(3), set = (uint16_t)ARG(4);
  uint32_t buf = ARG(5), size = ARG(6);
  uint32_t value = 0, len = 4;
  if (cat == 3 && set == 9) value = 1;               // XCONFIG_USER_LANGUAGE: English
  else if (cat == 3 && set == 10) value = 0x00040000;  // video flags: widescreen
  else if (cat == 3 && set == 0xE) value = 0;          // retail flags
  else if (cat == 2 && set == 0xB) value = 1;           // country: US
  if (buf && size >= len) St32(buf, value);
  if (ARG(7)) St16(ARG(7), (uint16_t)len);
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(ExRegisterTitleTerminateNotification) {}

GUEST_IMPORT(XGetAVPack) { RT_RETURN(6); }  // HDMI
GUEST_IMPORT(XGetGameRegion) { RT_RETURN(0xFF); }
GUEST_IMPORT(XGetLanguage) { RT_RETURN(1); }
GUEST_IMPORT(XGetVideoMode) {
  uint32_t m = ARG(3);
  St32(m + 0, 1280);
  St32(m + 4, 720);
  St32(m + 8, 0);   // interlaced
  St32(m + 12, 1);  // widescreen
  St32(m + 16, 1);  // HD
  float hz = 60.f;
  uint32_t bits;
  memcpy(&bits, &hz, 4);
  St32(m + 20, bits);
  St32(m + 24, 1);  // NTSC
}
GUEST_IMPORT(XCustomSetAction) {}

GUEST_IMPORT(XexCheckExecutablePrivilege) { RT_RETURN(0); }
GUEST_IMPORT(XexGetModuleHandle) {
  // (name, handle*) ; null name = the title
  uint32_t h = Ld32(KernelVariable("XexExecutableModuleHandle"));
  if (ARG(3)) PS_LOG("rt", "XexGetModuleHandle('%s')", (const char*)Host(ARG(3)));
  if (ARG(4)) St32(ARG(4), h);
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(XexGetProcedureAddress) {
  PS_LOG("rt", "XexGetProcedureAddress(%08X, #%u) unsupported", ARG(3), ARG(4));
  if (ARG(5)) St32(ARG(5), 0);
  RT_RETURN(STATUS_NOT_IMPLEMENTED);
}

GUEST_IMPORT(XeCryptSha) {
  // (in1, size1, in2, size2, in3, size3, digest, digestSize)
  sha1::SHA1 s;
  for (int i = 0; i < 3; i++) {
    uint32_t p = i == 0 ? ARG(3) : i == 1 ? ARG(5) : ARG(7);
    uint32_t n = i == 0 ? ARG(4) : i == 1 ? ARG(6) : ARG(8);
    if (p && n) s.processBytes(Host(p), n);
  }
  sha1::SHA1::digest8_t d;
  s.finalize(d);
  memcpy(Host(ARG(9)), d, std::min<uint32_t>(20, ARG(10)));
}
GUEST_IMPORT(XeKeysConsolePrivateKeySign) { RT_RETURN(1); }
GUEST_IMPORT(XeKeysConsoleSignatureVerification) { RT_RETURN(1); }

// ------------------------------------------------------------------ guest printf

namespace {
// Formats with Xbox varargs: integers/pointers come from r(firstArg).., then the
// stack; doubles from f1... Good enough for debug output.
std::string FormatGuest(PPCContext& ctx, uint32_t fmtPtr, int firstArg, uint32_t vaList) {
  if (!fmtPtr) return {};
  const char* f = (const char*)Host(fmtPtr);
  PPCRegister* gpr[] = {&ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10};
  int gi = firstArg - 3, fi = 0;
  auto nextInt = [&]() -> uint64_t {
    if (vaList) {  // va_list: 8-byte slots
      uint64_t v = Ld64(vaList);
      vaList += 8;
      return v;
    }
    if (gi < 8) return gpr[gi++]->u64;
    uint64_t v = Ld64(ctx.r1.u32 + 0x50 + (gi - 8) * 8);
    gi++;
    return v;
  };
  PPCRegister* fpr[] = {&ctx.f1, &ctx.f2, &ctx.f3, &ctx.f4, &ctx.f5, &ctx.f6, &ctx.f7, &ctx.f8};
  std::string out;
  for (; *f; f++) {
    if (*f != '%') {
      out += *f;
      continue;
    }
    std::string spec = "%";
    f++;
    while (*f && strchr("-+ #0123456789.", *f)) spec += *f++;
    bool isLong = false;
    while (*f && strchr("lhzI", *f)) {
      if (*f == 'l' || *f == 'I') isLong = true;
      f++;
    }
    if (!*f) break;
    char c = *f;
    char buf[512];
    switch (c) {
      case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'c':
        snprintf(buf, sizeof buf, (spec + (isLong ? "ll" : "") + c).c_str(),
                 isLong ? (long long)nextInt() : (long long)(int32_t)nextInt());
        out += buf;
        break;
      case 'p':
        snprintf(buf, sizeof buf, "%08X", (uint32_t)nextInt());
        out += buf;
        break;
      case 's': {
        uint32_t p = (uint32_t)nextInt();
        snprintf(buf, sizeof buf, (spec + "s").c_str(), p ? (const char*)Host(p) : "(null)");
        out += buf;
        break;
      }
      case 'f': case 'g': case 'e': {
        double v;
        if (vaList) {
          uint64_t bits = Ld64(vaList);
          vaList += 8;
          memcpy(&v, &bits, 8);
        } else {
          gi++;
          v = fi < 8 ? fpr[fi++]->f64 : 0.0;
        }
        snprintf(buf, sizeof buf, (spec + c).c_str(), v);
        out += buf;
        break;
      }
      case '%': out += '%'; break;
      default: out += spec + c; break;
    }
  }
  return out;
}
}  // namespace

namespace rt {
std::string FormatGuestPrintf(PPCContext& ctx, uint32_t fmt, int firstArg) { return FormatGuest(ctx, fmt, firstArg); }
}  // namespace rt
