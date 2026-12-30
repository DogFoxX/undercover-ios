#include "threads.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <thread>

#include "guest_build.h"
#include "objects.h"

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#endif
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread/qos.h>
#endif

namespace rt {
void ApplyPriority(GuestThread* t);  // applies t->priority to the calling (its own) host thread

namespace {
// X_KPCR (r13 points here)
constexpr uint32_t kPcrSize = 0x2D8;
constexpr uint32_t kPcrTls = 0x000, kPcrSelf = 0x030, kPcrStackBase = 0x070, kPcrStackEnd = 0x074,
                   kPcrThread = 0x100, kPcrCpu = 0x10C;
// X_KTHREAD fields we fill in
constexpr uint32_t kThreadSize = 0xAB0;
constexpr uint32_t kThStackBase = 0x5C, kThStackLimit = 0x60, kThTls = 0x68, kThId = 0x14C;
constexpr size_t kHostStack = 16u << 20;  // recompiled frames live on the host stack

TlsInfo g_tls;
std::mutex g_mu;
std::map<uint32_t, GuestThread*> g_byObject;
std::map<uint32_t, GuestThread*> g_byHandle;
std::atomic<uint32_t> g_nextId{1};
thread_local GuestThread* t_current = nullptr;
std::vector<GuestThread*> g_all;      // every thread of the session (under g_mu)
std::atomic<int> g_services{0};       // ServiceScope count
std::atomic<uint64_t> g_staleBefore{0};  // threads with id below this belong to a stopped session

std::mutex g_slotMu;
std::vector<bool> g_slotUsed;

uintptr_t CurrentNative() {
#ifdef _WIN32
  return (uintptr_t)OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentThreadId());
#elif defined(__APPLE__)
  return (uintptr_t)pthread_mach_thread_np(pthread_self());
#else
  return 0;
#endif
}

// Seconds of CPU the host thread has used (0 if unknown).
double NativeCpuSeconds(uintptr_t native) {
#ifdef _WIN32
  FILETIME c, e, k, u;
  if (!native || !GetThreadTimes((HANDLE)native, &c, &e, &k, &u)) return 0;
  auto ft = [](const FILETIME& f) { return double((uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime) * 1e-7; };
  return ft(k) + ft(u);
#elif defined(__APPLE__)
  thread_basic_info_data_t info{};
  mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
  if (!native || thread_info((thread_act_t)native, THREAD_BASIC_INFO, (thread_info_t)&info, &n) != KERN_SUCCESS) return 0;
  return info.user_time.seconds + info.user_time.microseconds * 1e-6 + info.system_time.seconds +
         info.system_time.microseconds * 1e-6;
#else
  return 0;
#endif
}

bool Stale(GuestThread* t) { return t && t->id < g_staleBefore.load(std::memory_order_relaxed); }

// Suspends a running thread. It stays suspended (frozen) if it is in game
// code, or whatever it is doing when `force` is set; otherwise it is resumed.
void TryFreeze(GuestThread* t, bool force) {
  if (!t->native) return;
#ifdef _WIN32
  HANDLE h = (HANDLE)t->native;
  if (SuspendThread(h) == (DWORD)-1) return;
  CONTEXT c{};
  c.ContextFlags = CONTEXT_CONTROL;
  GetThreadContext(h, &c);  // waits until the suspension has taken effect
  if (t->hostDepth.load() == 0 || force) {
    t->state = GuestThread::kFrozen;
  } else {
    ResumeThread(h);
  }
#elif defined(__APPLE__)
  if (thread_suspend((thread_act_t)t->native) != KERN_SUCCESS) return;
  if (t->hostDepth.load() == 0 || force) {
    t->state = GuestThread::kFrozen;
  } else {
    thread_resume((thread_act_t)t->native);
  }
#else
  (void)force;
#endif
}

void SetupGuestState(GuestThread* t, uint32_t stackSize) {
  t->id = g_nextId++;
  t->stackSize = (stackSize ? stackSize : 0x40000) + 0xFFF & ~0xFFFu;
  t->stack = Alloc(Region::System, t->stackSize + 0x1000);
  t->pcr = Alloc(Region::System, kPcrSize);
  t->kthread = NewDispatcher(kThread, 0, kThreadSize);
  uint32_t slots = g_tls.slotCount ? g_tls.slotCount : 64;
  t->tls = Alloc(Region::System, g_tls.dataSize + slots * 4);
  t->tlsSlots = t->tls + g_tls.dataSize;
  if (g_tls.rawAddress && g_tls.rawSize) memcpy(Host(t->tls), Host(g_tls.rawAddress), g_tls.rawSize);

  uint32_t stackTop = t->stack + t->stackSize;
  St32(t->pcr + kPcrTls, t->tls);
  St32(t->pcr + kPcrSelf, t->pcr);
  St32(t->pcr + kPcrStackBase, stackTop);
  St32(t->pcr + kPcrStackEnd, t->stack);
  St32(t->pcr + kPcrThread, t->kthread);
  St8(t->pcr + kPcrCpu, t_current ? Ld8(t_current->pcr + kPcrCpu) : 0);  // inherit the creator's processor
  St32(t->kthread + kThStackBase, stackTop);
  St32(t->kthread + kThStackLimit, t->stack);
  St32(t->kthread + kThTls, t->tls);
  St32(t->kthread + kThId, t->id);

  t->ctx = new PPCContext();
  t->ctx->r1.u64 = stackTop - 0x100;  // leave room for the callee's back chain
  t->ctx->r13.u64 = t->pcr;
  t->ctx->fpscr.csr = t->ctx->fpscr.getcsr();  // host default: exceptions masked
}

void RunThread(GuestThread* t) {
  t_current = t;
  t->native = CurrentNative();
  {
    std::unique_lock<std::mutex> l(t->mu);
    t->cv.wait_for(l, std::chrono::hours(1000000),
                   [&] { return t->suspendCount.load() <= 0 || Stopping() || Stale(t); });
  }
  if (Stopping() || Stale(t)) Park();
  ApplyPriority(t);
  PS_LOG("thread", "start %u '%s' entry %08X ctx %08X%s", t->id, t->name.c_str(), t->startAddress, t->startContext,
         t->xapiStartup ? " (via xapi startup)" : "");
  uint64_t rc;
  if (t->xapiStartup)
    rc = CallGuest(t->xapiStartup, {t->startAddress, t->startContext});
  else
    rc = CallGuest(t->startAddress, {t->startContext});
  PS_LOG("thread", "exit %u '%s' rc %llu", t->id, t->name.c_str(), (unsigned long long)rc);
  AbandonMutants(t->id);
  SignalObject(t->kthread, 1);
  t->state = GuestThread::kExited;
}

#ifdef _WIN32
unsigned __stdcall ThreadMain(void* p) {
  RunThread(static_cast<GuestThread*>(p));
  return 0;
}
#else
void* ThreadMain(void* p) {
  RunThread(static_cast<GuestThread*>(p));
  return nullptr;
}
#endif

struct ThreadExit {
  uint32_t code;
};
}  // namespace

void SetTlsInfo(const TlsInfo& t) { g_tls = t; }

GuestThread* CreateGuestThread(uint32_t stackSize, uint32_t xapiStartup, uint32_t start, uint32_t context,
                               bool suspended, const char* name) {
  auto* t = new GuestThread();
  SetupGuestState(t, stackSize);
  t->xapiStartup = xapiStartup;
  t->startAddress = start;
  t->startContext = context;
  t->name = name ? name : "";
  t->suspendCount = suspended ? 1 : 0;
  t->handle = NewHandle(t->kthread);
  {
    std::lock_guard<std::mutex> l(g_mu);
    g_byObject[t->kthread] = t;
    g_byHandle[t->handle] = t;
    g_all.push_back(t);
  }
#ifdef _WIN32
  uintptr_t h = _beginthreadex(nullptr, (unsigned)kHostStack, ThreadMain, t, 0, nullptr);
  if (!h) return nullptr;
  ::CloseHandle((HANDLE)h);
#else
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, kHostStack);
  pthread_t th;
  int rc = pthread_create(&th, &attr, ThreadMain, t);
  pthread_attr_destroy(&attr);
  if (rc != 0) return nullptr;
  pthread_detach(th);
#endif
  return t;
}

void SetThreadProcessor(GuestThread* t, uint32_t cpu) {
  if (t && cpu < 6) St8(t->pcr + kPcrCpu, (uint8_t)cpu);
}
uint32_t ThreadProcessor(GuestThread* t) { return t ? Ld8(t->pcr + kPcrCpu) : 0; }

GuestThread* AdoptCurrentHostThread(const char* name) {
  auto* t = new GuestThread();
  SetupGuestState(t, 0x40000);
  t->name = name;
  t->handle = NewHandle(t->kthread);
  t->native = CurrentNative();
  {
    std::lock_guard<std::mutex> l(g_mu);
    g_byObject[t->kthread] = t;
    g_byHandle[t->handle] = t;
    g_all.push_back(t);
  }
  t_current = t;
  return t;
}

void ResumeGuestThread(GuestThread* t) {
  std::lock_guard<std::mutex> l(t->mu);
  if (t->suspendCount > 0) t->suspendCount--;
  t->cv.notify_all();
}

void SuspendGuestThread(GuestThread* t) {
  // Only honoured before the thread starts; suspending a running thread at an
  // arbitrary point is not possible with recompiled code.
  t->suspendCount++;
}

GuestThread* ThreadByObject(uint32_t kthread) {
  std::lock_guard<std::mutex> l(g_mu);
  auto it = g_byObject.find(kthread);
  return it == g_byObject.end() ? nullptr : it->second;
}

GuestThread* ThreadByHandle(uint32_t handle) {
  if (handle == 0xFFFFFFFE) return t_current;
  std::lock_guard<std::mutex> l(g_mu);
  auto it = g_byHandle.find(handle);
  return it == g_byHandle.end() ? nullptr : it->second;
}

GuestThread* CurrentThread() { return t_current; }
uint32_t CurrentThreadId() { return t_current ? t_current->id : 0xFFFF; }
uint32_t CurrentThreadObject() { return t_current ? t_current->kthread : 0; }

PPCContext& CurrentContext() {
  if (!t_current) AdoptCurrentHostThread("host");
  return *t_current->ctx;
}

void ExitCurrentThread(uint32_t code) {
  GuestThread* t = t_current;
  PS_LOG("thread", "ExTerminateThread %u code %u", t ? t->id : 0, code);
  if (t) {
    AbandonMutants(t->id);
    SignalObject(t->kthread, 1);
    t->state = GuestThread::kExited;
  }
#ifdef _WIN32
  _endthreadex(code);
#else
  pthread_exit(nullptr);
#endif
  for (;;) {}
}

PPCFunc* LookupFunction(uint32_t guest) {
  if (!IsGuestCode(guest)) return nullptr;
  return FunctionSlot(g_base, guest);
}

uint64_t CallGuest(uint32_t guest, std::initializer_list<uint64_t> args) {
  PPCContext& ctx = CurrentContext();
  PPCFunc* fn = LookupFunction(guest);
  if (!fn) {
    PS_LOG("rt", "CallGuest: no function at %08X", guest);
    return 0;
  }
  PPCRegister* regs[] = {&ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10};
  size_t i = 0;
  for (uint64_t a : args) regs[i++]->u64 = a;
  GuestThread* t = t_current;
  t->hostDepth--;
  fn(ctx, g_base);
  t->hostDepth++;
  return ctx.r3.u64;
}

// ---- session stop ----

void SetHostPriority(int p) {
#ifdef _WIN32
  int w = p >= 15 ? THREAD_PRIORITY_TIME_CRITICAL : p >= 1 ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_NORMAL;
  SetThreadPriority(GetCurrentThread(), w);
#elif defined(__APPLE__)
  // QoS picks the core type and the scheduling band on iOS: user-interactive
  // threads run on the performance cores ahead of everything else.
  qos_class_t q = p >= 15 ? QOS_CLASS_USER_INTERACTIVE : p >= 1 ? QOS_CLASS_USER_INITIATED : QOS_CLASS_DEFAULT;
  pthread_set_qos_class_self_np(q, 0);
#else
  (void)p;
#endif
}

void SetHostRealtime(double periodMs, double computeMs) {
#ifdef __APPLE__
  mach_timebase_info_data_t tb;
  mach_timebase_info(&tb);
  auto ticks = [&](double ms) { return (uint32_t)(ms * 1e6 * tb.denom / tb.numer); };
  thread_time_constraint_policy_data_t pol;
  pol.period = ticks(periodMs);
  pol.computation = ticks(computeMs);
  pol.constraint = ticks(periodMs);
  pol.preemptible = 1;
  if (thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&pol,
                        THREAD_TIME_CONSTRAINT_POLICY_COUNT) != KERN_SUCCESS)
    SetHostPriority(15);
#else
  (void)periodMs, (void)computeMs;
  SetHostPriority(15);
#endif
}

void SetHostEfficient() {
#ifdef __APPLE__
  // Utility QoS: iOS runs it on the efficiency cores, which are nearly idle in a
  // race, for far less power than the performance cores the game's priority 16
  // would put it on. The mixer is ~12% of a performance core. The driver waits
  // for it while it has frames queued (audio.cpp); "gaps heard" in the [audio]
  // callbacks log line shows it falling behind.
  pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#else
  SetHostPriority(15);
#endif
}

void SetHostEfficientWhile(bool on) {
#ifdef __APPLE__
  thread_local bool saved = false;
  thread_local qos_class_t before = QOS_CLASS_UNSPECIFIED;
  thread_local int beforeRel = 0;
  if (!saved) {
    saved = true;
    before = qos_class_self();
    pthread_get_qos_class_np(pthread_self(), &before, &beforeRel);
  }
  if (on) pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
  else if (before != QOS_CLASS_UNSPECIFIED) pthread_set_qos_class_self_np(before, beforeRel);
#else
  (void)on;
#endif
}

void ApplyPriority(GuestThread* t) {
  int p = t->priority.load(std::memory_order_relaxed);
  if (p == t->hostPriority.load(std::memory_order_relaxed)) return;
  t->hostPriority = p;
  // The game's mixer (priority 16): see SetHostEfficient. Its name is set before its priority.
  if (p >= 15 && t->name == "RWAudioCore Dac") {
    SetHostEfficient();
    return;
  }
  SetHostPriority(p);
}

void ImportEnter() {
  GuestThread* t = t_current;
  if (Stopping() || Stale(t)) Park();
  if (t) {
    t->hostDepth.fetch_add(1, std::memory_order_relaxed);
    ApplyPriority(t);
  }
}

void ImportLeave() {
  GuestThread* t = t_current;
  if (t) t->hostDepth.fetch_sub(1, std::memory_order_relaxed);
  if (Stopping() || Stale(t)) Park();
}

void Park() {
  if (GuestThread* t = t_current) t->state = GuestThread::kParked;
  for (;;) std::this_thread::sleep_for(std::chrono::hours(24));
}

void ServiceThreadDone() {
  if (GuestThread* t = t_current) t->state = GuestThread::kExited;
}

void ServiceStarting() { g_services++; }
ServiceScope::~ServiceScope() { g_services--; }
uint64_t SessionId() { return g_staleBefore.load(); }

void StopAllThreads(std::chrono::milliseconds timeout) {
  using clock = std::chrono::steady_clock;
  GuestThread* self = t_current;
  auto start = clock::now();
  std::vector<GuestThread*> all;
  for (;;) {
    {
      std::lock_guard<std::mutex> l(g_mu);
      all = g_all;
    }
    auto elapsed = clock::now() - start;
    bool late = elapsed > std::chrono::milliseconds(100), force = elapsed > timeout;
    int running = 0;
    for (GuestThread* t : all) {
      if (t == self || t->state != GuestThread::kRunning) continue;
      {
        std::lock_guard<std::mutex> l(t->mu);
        t->cv.notify_all();  // threads that never started
      }
      if (late) TryFreeze(t, force);
      if (t->state == GuestThread::kRunning) {
        running++;
        if (force)
          PS_LOG("thread", "stop: %u '%s' did not stop (host depth %d)", t->id, t->name.c_str(), t->hostDepth.load());
      }
    }
    if ((!running && !g_services) || force) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  int n[4] = {};
  std::string frozen;
  for (GuestThread* t : all) {
    if (t == self) continue;
    int s = t->state;
    n[s & 3]++;
    if (s == GuestThread::kFrozen) frozen += (frozen.empty() ? "" : ", ") + t->name;
  }
  PS_LOG("thread", "stop: %d parked, %d exited, %d frozen in game code (%s), %d still running, %d service threads; %.0f ms",
         n[GuestThread::kParked], n[GuestThread::kExited], n[GuestThread::kFrozen], frozen.c_str(),
         n[GuestThread::kRunning], g_services.load(),
         std::chrono::duration<double, std::milli>(clock::now() - start).count());
  // Forget them: they never run game code again.
  std::lock_guard<std::mutex> l(g_mu);
  g_staleBefore = g_nextId.load();
  g_byObject.clear();
  g_byHandle.clear();
  g_all.clear();
  std::lock_guard<std::mutex> s(g_slotMu);
  g_slotUsed.clear();
}

// Walks the guest back chain: each frame's first word links to the caller's
// frame, and functions that call others save lr at -8 from that frame.
// Racy for a running thread, so it is only used for diagnostics.
std::string GuestBacktrace(PPCContext* ctx) {
  if (!ctx) return {};
  std::string out;
  uint32_t sp = ctx->r1.u32;
  char buf[16];
  for (int i = 0; i < 12; i++) {
    if (sp < 0x10000 || sp >= 0xFFFF0000u) break;
    uint32_t next = Ld32(sp);
    if (next <= sp || next - sp > 0x100000) break;
    uint32_t ret = Ld32(next - 8);
    if (!IsGuestCode(ret)) break;
    snprintf(buf, sizeof buf, i ? " %08X" : " <- %08X", ret);
    out += buf;
    sp = next;
  }
  return out;
}

void DumpThreads() {
  std::lock_guard<std::mutex> l(g_mu);
  for (auto& [obj, t] : g_byObject) {
    uint32_t w = t->waitObject;
    if (w)
      PS_LOG("thread", "  %2u %-26s waiting on %u object(s) [%08X type %u%s] from %08X", t->id, t->name.c_str(),
             t->waitCount.load(), w, Ld8(w),
             MutantOwnerOf(w) ? (" owner " + std::to_string(MutantOwnerOf(w))).c_str() : "", t->waitLr.load());
    else
      PS_LOG("thread", "  %2u %-26s running (lr %08llX)%s%s", t->id, t->name.c_str(),
             t->ctx ? (unsigned long long)t->ctx->lr : 0ull, Ld32(t->kthread + 4) ? " [exited]" : "",
             GuestBacktrace(t->ctx).c_str());
  }
}

uint32_t TlsAllocSlot() {
  std::lock_guard<std::mutex> l(g_slotMu);
  uint32_t n = g_tls.slotCount ? g_tls.slotCount : 64;
  if (g_slotUsed.size() < n) g_slotUsed.resize(n);
  for (uint32_t i = 0; i < n; i++)
    if (!g_slotUsed[i]) {
      g_slotUsed[i] = true;
      return i;
    }
  return 0xFFFFFFFF;
}

void TlsFreeSlot(uint32_t slot) {
  std::lock_guard<std::mutex> l(g_slotMu);
  if (slot < g_slotUsed.size()) g_slotUsed[slot] = false;
}

uint32_t TlsGet(uint32_t slot) {
  GuestThread* t = t_current;
  return t ? Ld32(t->tlsSlots + slot * 4) : 0;
}

void TlsSet(uint32_t slot, uint32_t v) {
  if (GuestThread* t = t_current) St32(t->tlsSlots + slot * 4, v);
}

std::string GuestThreadCpuReport(double seconds, int top, double* totalPercent) {
  static std::map<uint32_t, double> last;  // thread id -> CPU seconds at the previous call
  std::vector<std::pair<double, std::string>> use;
  double total = 0;
  {
    std::lock_guard<std::mutex> l(g_mu);
    for (GuestThread* t : g_all) {
      if (!t->native || Stale(t) || t->state.load() == GuestThread::kExited) continue;
      double cpu = NativeCpuSeconds(t->native);
      auto it = last.find(t->id);
      double d = it == last.end() ? 0 : cpu - it->second;
      last[t->id] = cpu;
      if (d <= 0 || seconds <= 0) continue;
      double pct = 100.0 * d / seconds;
      total += pct;
      use.push_back({pct, (t->name.empty() ? std::string("thread") : t->name) + " #" + std::to_string(t->id)});
    }
  }
  std::sort(use.begin(), use.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::string out;
  for (int i = 0; i < int(use.size()) && i < top; i++) {
    char b[96];
    snprintf(b, sizeof b, "%s%s %.0f%%", out.empty() ? "" : ", ", use[i].second.c_str(), use[i].first);
    out += b;
  }
  if (totalPercent) *totalPercent = total;
  return out;
}

uintptr_t NativeThreadNamed(const std::string& name) {
  std::lock_guard<std::mutex> l(g_mu);
  for (GuestThread* t : g_all)
    if (t->name == name && t->native && !Stale(t)) return t->native;
  return 0;
}

void ProfileGuestThreads(double seconds) {
  std::map<uint32_t, std::map<uint32_t, uint32_t>> hist;  // thread id -> lr -> samples
  std::map<uint32_t, std::string> names;
  auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  uint32_t samples = 0;
  while (std::chrono::steady_clock::now() < end) {
    {
      std::lock_guard<std::mutex> l(g_mu);
      for (GuestThread* t : g_all) {
        if (!t->ctx || Stale(t) || t->state.load() != GuestThread::kRunning || t->waitObject.load()) continue;
        hist[t->id][uint32_t(t->ctx->lr)]++;
        names[t->id] = t->name;
      }
    }
    samples++;
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  for (auto& [id, h] : hist) {
    std::vector<std::pair<uint32_t, uint32_t>> v(h.begin(), h.end());
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
    std::string out;
    for (size_t i = 0; i < v.size() && i < 14; i++) {
      char b[40];
      snprintf(b, sizeof b, " %08X:%.0f%%", v[i].first, 100.0 * v[i].second / samples);
      out += b;
    }
    PS_LOG("profile", "thread %u '%s' (%u samples running):%s", id, names[id].c_str(), samples, out.c_str());
  }
}

}  // namespace rt

// Declared in rt.h outside the namespace, next to GUEST_IMPORT.
void TraceImport(const char* name, PPCContext& ctx) {
  // PS_TRACE_IMPORTS: all of them; Log Level Debug: the first 20000 (a few seconds' worth).
  static const bool env = getenv("PS_TRACE_IMPORTS") != nullptr;
  static std::atomic<uint32_t> traced{0};
  if (!env && (!ps::LogTraces() || traced.load(std::memory_order_relaxed) >= 20000)) return;
  rt::GuestThread* t = rt::CurrentThread();
  if (!t || t->id != 1) return;  // main thread only
  if (!env && traced.fetch_add(1, std::memory_order_relaxed) == 19999)
    PS_LOG("imp", "(the first 20000 traced; PS_TRACE_IMPORTS for all)");
  PS_LOG("imp", "%s r1 %08X lr %08llX args %08X %08X %08X %08X %08X", name, ctx.r1.u32, (unsigned long long)ctx.lr,
         ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32);
}

