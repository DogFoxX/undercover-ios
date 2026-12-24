#include "objects.h"

#include "threads.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rt {
namespace {
std::mutex g_mu;

// Threads blocked in WaitObjects, by object (under g_mu): a signal wakes only
// the threads waiting on that object, not every waiting thread.
struct Waiter {
  std::condition_variable cv;
  uint32_t signals = 0;  // times it was told
};
std::unordered_map<uint32_t, std::vector<Waiter*>> g_waiting;
std::atomic<uint64_t> g_untoldFound{0};  // (ObjectWaitReport)
// Objects seen signalled with nothing having told their waiter (under g_mu):
// checked often from then on.
std::unordered_set<uint32_t> g_untold;
void NoteUntold(uint32_t o, uint32_t lr) {
  g_untoldFound.fetch_add(1, std::memory_order_relaxed);
  if (g_untold.insert(o).second && g_untold.size() <= 16)
    PS_LOG("thread", "object %08X (type %u, waited for at %08X) was signalled without an import: checked every 2 ms", o, Ld8(o), lr);
}
void Wake(uint32_t o) {
  auto it = g_waiting.find(o);
  if (it != g_waiting.end())
    for (Waiter* w : it->second) {
      w->signals++;
      w->cv.notify_one();
    }
}
void WakeAll() {
  for (auto& [o, list] : g_waiting)
    for (Waiter* w : list) {
      w->signals++;
      w->cv.notify_one();
    }
}

struct HandleEntry {
  uint32_t object;
  std::shared_ptr<HandleData> data;
};
std::mutex g_handleMu;
std::unordered_map<uint32_t, HandleEntry> g_handles;
uint32_t g_nextHandle = 0xF8000004;

int32_t Sig(uint32_t o) { return (int32_t)Ld32(o + 4); }
void SetSig(uint32_t o, int32_t v) { St32(o + 4, (uint32_t)v); }
uint8_t Type(uint32_t o) { return Ld8(o); }
// KMUTANT: +0x10 OwnerThread(be32), KSEMAPHORE: +0x10 Limit
uint32_t MutantOwner(uint32_t o) { return Ld32(o + 0x10); }

// Mutants each thread holds (under g_mu), so a thread that exits while
// holding one abandons it to the next waiter as on the real kernel.
std::unordered_map<uint32_t, std::unordered_set<uint32_t>> g_held;
std::unordered_set<uint32_t> g_abandoned;

bool Satisfied(uint32_t o, uint32_t me) {
  switch (Type(o)) {
    case kMutant: return Sig(o) > 0 || MutantOwner(o) == me;
    default: return Sig(o) > 0;
  }
}

void Acquire(uint32_t o, uint32_t me) {
  switch (Type(o)) {
    case kSynchronizationEvent:
    case kSynchronizationTimer: SetSig(o, 0); break;
    case kSemaphore: SetSig(o, Sig(o) - 1); break;
    case kMutant:
      SetSig(o, Sig(o) - 1);  // 1 = free, <=0 = owned (recursion depth = 1 - state)
      St32(o + 0x10, me);
      g_held[me].insert(o);
      break;
    default: break;  // notification events/timers, threads stay signalled
  }
}

// FILETIME "now" in 100 ns units since 1601.
int64_t NowFileTime() {
  using namespace std::chrono;
  auto since1970 = duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count() / 100;
  return since1970 + 116444736000000000ll;
}
}  // namespace

uint32_t NewDispatcher(uint8_t type, int32_t signal, uint32_t size) {
  uint32_t o = Alloc(Region::System, size < 0x20 ? 0x20 : size, 0x10);
  St8(o, type);
  St8(o + 2, (uint8_t)(size / 4));
  SetSig(o, signal);
  St32(o + 8, o + 8);  // empty wait list
  St32(o + 12, o + 8);
  if (type == kMutant) St32(o + 0x10, 0);
  return o;
}

void NotifyWaiters() {
  std::lock_guard<std::mutex> l(g_mu);
  WakeAll();
}

int32_t SetEvent(uint32_t o) {
  std::lock_guard<std::mutex> l(g_mu);
  int32_t prev = Sig(o);
  SetSig(o, 1);
  Wake(o);
  return prev;
}

int32_t ResetEvent(uint32_t o) {
  std::lock_guard<std::mutex> l(g_mu);
  int32_t prev = Sig(o);
  SetSig(o, 0);
  return prev;
}

int32_t PulseEvent(uint32_t o) {
  int32_t prev;
  {
    std::lock_guard<std::mutex> l(g_mu);
    prev = Sig(o);
    SetSig(o, 1);
    Wake(o);
  }
  // give current waiters a chance to observe the pulse, then reset
  std::this_thread::yield();
  std::lock_guard<std::mutex> l(g_mu);
  SetSig(o, 0);
  return prev;
}

int32_t ReleaseSemaphore(uint32_t o, int32_t count, bool* overflow) {
  std::lock_guard<std::mutex> l(g_mu);
  int32_t prev = Sig(o), limit = (int32_t)Ld32(o + 0x10);
  *overflow = limit > 0 && prev + count > limit;
  if (!*overflow) SetSig(o, prev + count);
  Wake(o);
  return prev;
}

int32_t ReleaseMutant(uint32_t o, bool abandon, bool* notOwner) {
  std::lock_guard<std::mutex> l(g_mu);
  int32_t prev = Sig(o);
  uint32_t me = CurrentThreadId();
  *notOwner = !abandon && MutantOwner(o) != me;
  if (*notOwner) return prev;
  int32_t s = abandon ? 1 : prev + 1;
  SetSig(o, s);
  if (s > 0) {
    g_held[MutantOwner(o)].erase(o);
    St32(o + 0x10, 0);
  }
  Wake(o);
  return prev;
}

void AbandonMutants(uint32_t thread) {
  std::lock_guard<std::mutex> l(g_mu);
  auto it = g_held.find(thread);
  if (it == g_held.end()) return;
  for (uint32_t o : it->second) {
    if (MutantOwner(o) != thread || Sig(o) > 0) continue;
    PS_LOG("thread", "thread %u exited holding mutant %08X: abandoned", thread, o);
    SetSig(o, 1);
    St32(o + 0x10, 0);
    g_abandoned.insert(o);
    Wake(o);
  }
  g_held.erase(it);
}

uint32_t MutantOwnerOf(uint32_t o) { return Ld8(o) == kMutant ? MutantOwner(o) : 0; }

void SignalObject(uint32_t o, int32_t v) {
  std::lock_guard<std::mutex> l(g_mu);
  SetSig(o, v);
  Wake(o);
}

uint32_t WaitObjects(const uint32_t* objs, int count, bool waitAll, bool infinite, int64_t timeout) {
  using namespace std::chrono;
  uint32_t me = CurrentThreadId();
  steady_clock::time_point deadline = steady_clock::time_point::max();
  if (!infinite) {
    int64_t rel = timeout < 0 ? -timeout : std::max<int64_t>(0, timeout - NowFileTime());
    deadline = steady_clock::now() + nanoseconds(rel * 100);
  }
  GuestThread* self = CurrentThread();
  struct Mark {
    GuestThread* t;
    ~Mark() {
      if (t) t->waitObject = 0;
    }
  } mark{self};
  if (self) {
    self->waitCount = count;
    self->waitLr = (uint32_t)self->ctx->lr;
    self->waitObject = objs[0];
  }
  std::unique_lock<std::mutex> l(g_mu);
  Waiter w;
  struct Registration {
    Waiter* w;
    const uint32_t* objs;
    int count;
    Registration(Waiter* w, const uint32_t* objs, int count) : w(w), objs(objs), count(count) {
      for (int i = 0; i < count; i++) g_waiting[objs[i]].push_back(w);
    }
    ~Registration() {  // (g_mu is held: the lock above outlives this)
      for (int i = 0; i < count; i++) {
        auto it = g_waiting.find(objs[i]);
        if (it == g_waiting.end()) continue;
        auto& v = it->second;
        for (size_t k = 0; k < v.size(); k++)
          if (v[k] == w) {
            v[k] = v.back();
            v.pop_back();
            break;
          }
        if (v.empty()) g_waiting.erase(it);
      }
    }
  } reg(&w, objs, count);
  bool untold = false;  // (woken by the timed check: whatever is found signalled now, no import signalled it)
  const uint32_t lr = self ? self->waitLr.load() : 0;
  // The timed check, for objects the game signals with inline code (no import
  // call), which never tells us. None is known: 800,000 checks in a desktop
  // run (menus, videos, a race) found none. So it starts at 8 ms and doubles
  // to 64 (a check every 2 ms was ~4,250 wake-ups a second, the game's idle
  // threads each 500 times), but an object found that way keeps 2 ms.
  milliseconds step(8);
  for (int i = 0; i < count && !g_untold.empty(); i++)
    if (g_untold.count(objs[i])) step = milliseconds(2);
  for (;;) {
    if (Stopping()) {  // the session is ending: take nothing, stop here
      l.unlock();
      Park();
    }
    if (waitAll) {
      bool all = true;
      for (int i = 0; i < count && all; i++) all = Satisfied(objs[i], me);
      if (all) {
        if (untold)
          for (int i = 0; i < count; i++) NoteUntold(objs[i], lr);
        for (int i = 0; i < count; i++) Acquire(objs[i], me);
        return 0;
      }
    } else {
      for (int i = 0; i < count; i++) {
        if (Satisfied(objs[i], me)) {
          if (untold) NoteUntold(objs[i], lr);
          Acquire(objs[i], me);
          return (uint32_t)i + (g_abandoned.erase(objs[i]) ? 0x80u : 0u);  // STATUS_ABANDONED_WAIT_0
        }
      }
    }
    if (!infinite && steady_clock::now() >= deadline) return STATUS_TIMEOUT;
    const auto check = steady_clock::now() + step;
    const auto wake = std::min(deadline, check);
    const uint32_t told = w.signals;
    const bool timedOut = w.cv.wait_until(l, wake) == std::cv_status::timeout && wake == check;
    untold = timedOut && w.signals == told;  // (told just as the time ran out: an ordinary signal)
    if (untold) {
      g_timedChecks[kCheckObjects].fetch_add(1, std::memory_order_relaxed);
      if (step > milliseconds(2)) step = std::min(step * 2, milliseconds(64));
    }
  }
}

std::atomic<uint64_t> g_timedChecks[kTimedChecks];

std::string ObjectWaitReport(double seconds) {
  static uint64_t last[kTimedChecks] = {}, lastFound = 0;
  double rate[kTimedChecks];
  for (int i = 0; i < kTimedChecks; i++) {
    const uint64_t v = g_timedChecks[i].load();
    rate[i] = seconds > 0 ? (v - last[i]) / seconds : 0.0;
    last[i] = v;
  }
  const uint64_t found = g_untoldFound.load();
  uint64_t queries, queryNs;
  QueryWaits(&queries, &queryNs);
  char buf[320];
  snprintf(buf, sizeof buf, "timed checks a second: %.0f on objects (%llu in all found theirs signalled without an import), "
           "%.0f on GPU memory, %.0f on the frame flag, %.0f on D3D's fence; the adverts' queries: %.1f waits a second, %.2f ms each",
           rate[kCheckObjects], (unsigned long long)(found - lastFound), rate[kCheckGpuMemory], rate[kCheckFrameFlag], rate[kCheckFence],
           seconds > 0 ? queries / seconds : 0.0, queries ? queryNs / 1e6 / queries : 0.0);
  lastFound = found;
  return buf;
}

void ObjectsWakeAll() {
  std::lock_guard<std::mutex> l(g_mu);
  WakeAll();
}

void ObjectsReset() {
  std::unordered_map<uint32_t, HandleEntry> old;  // closes open files outside the lock
  {
    std::lock_guard<std::mutex> l(g_handleMu);
    old.swap(g_handles);
    g_nextHandle = 0xF8000004;
  }
  std::lock_guard<std::mutex> l(g_mu);
  g_held.clear();
  g_abandoned.clear();
  g_untold.clear();
  g_waiting.clear();  // (parked threads of the old session keep their waits forever)
}

uint32_t NewHandle(uint32_t object, std::shared_ptr<HandleData> data) {
  std::lock_guard<std::mutex> l(g_handleMu);
  uint32_t h = g_nextHandle;
  g_nextHandle += 4;
  g_handles[h] = {object, std::move(data)};
  return h;
}

bool HandleObject(uint32_t handle, uint32_t* object, std::shared_ptr<HandleData>* data) {
  if (handle == 0xFFFFFFFE) {  // NtCurrentThread
    *object = CurrentThreadObject();
    return true;
  }
  std::lock_guard<std::mutex> l(g_handleMu);
  auto it = g_handles.find(handle);
  if (it == g_handles.end()) return false;
  if (object) *object = it->second.object;
  if (data) *data = it->second.data;
  return true;
}

bool CloseHandle(uint32_t handle) {
  std::lock_guard<std::mutex> l(g_handleMu);
  return g_handles.erase(handle) > 0;
}

uint32_t DuplicateHandle(uint32_t handle) {
  uint32_t obj = 0;
  std::shared_ptr<HandleData> data;
  if (!HandleObject(handle, &obj, &data)) return 0;
  return NewHandle(obj, data);
}

}  // namespace rt
