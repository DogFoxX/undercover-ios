// Minimal Xenos command processor: consumes the PM4 ring the game's D3D
// writes, performs fences/memory writes/waits/interrupts so the CPU side
// keeps running, and counts swaps. Draws are skipped for now.
#include "gpu.h"
#include "aspect.h"
#include "game_speed.h"

#include <algorithm>
#include <unordered_map>
#include <vector>
#include <cmath>
#include <atomic>
#include <cstdlib>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstring>
#include <mutex>
#include <thread>
#include <string>
#include <vector>
#include <set>
#include <map>
#include <tuple>

#include "../gpu/gpu.h"
#include "../gpu/texture.h"
#include "../gpu/phases.h"
#include "pause.h"
#include "../gpu/msl.h"
#include "../gpu/shader.h"
#include "objects.h"
#include "threads.h"

using namespace rt;

namespace rt {
namespace {
constexpr uint32_t kRegBase = 0x7FC80000;  // GPU register file as the CPU sees it
constexpr uint32_t kRegCount = 0x6000;

// registers
constexpr uint32_t CP_RB_RPTR = 0x01C4, CP_RB_WPTR = 0x01C5, SCRATCH_UMSK = 0x01DC, SCRATCH_ADDR = 0x01DD,
                   SCRATCH_REG0 = 0x0578, COHER_STATUS_HOST = 0x0A2F, RB_SAMPLE_COUNT_ADDR = 0x2325;  // 0x2324 is RB_SAMPLE_COUNT_CTL

std::atomic<bool> g_running{false};
// Per session: a stopped session may leave these held by a parked thread.
std::mutex* g_ringMu = new std::mutex;  // held while the CP drains the ring, and by re-initialisation
uint32_t g_ringBase = 0, g_ringDwords = 0, g_rptr = 0, g_rptrWriteback = 0;
uint32_t g_intCallback = 0, g_intData = 0;
std::mutex* g_intMu = new std::mutex;
std::atomic<uint64_t> g_swaps{0};
std::atomic<uint32_t> g_swapInterval{2};
// The Frame Rate setting: frames a second the swaps are paced to. 30 goes by
// the guest's vblanks (2 each frame, as on the console), the others by the
// clock (and D3D's swap doesn't wait for a vblank then: sub_82947D98, at the
// end). The game's speed doesn't depend on it: it turns
// each frame's real duration into game time (game_speed.cpp).
std::atomic<uint32_t> g_fps{30};
std::atomic<uint32_t> g_efficientUpTo{60};  // GpuSetEfficientUpTo
// Input lag: when the game last read a controller (steady_clock ns), and that
// time as it was at each VdSwap (by VdSwap number, which XE_SWAP packets
// follow in order): a frame's age from its controller read when it is sent.
std::atomic<int64_t> g_lastInputNs{0};
std::atomic<uint64_t> g_vdSwaps{0};
std::atomic<int64_t> g_vdSwapInput[16];
double InputAge(uint64_t swap) {
  uint64_t vd = g_vdSwaps.load();
  if (swap > vd || vd - swap >= 8) return -1;  // (out of step: a ring the game threw away)
  int64_t t = g_vdSwapInput[swap % 16].load();
  if (!t) return -1;
  double age = (std::chrono::steady_clock::now().time_since_epoch().count() - t) * 1e-9;
  return age >= 0 && age < 0.5 ? age : -1;
}
GpuFrameHook g_frameHook;
gpu::RegisterFile g_regs;           // host-order copy of the register file
gpu::Renderer* g_renderer = nullptr;

uint32_t Reg(uint32_t r) { return Ld32(kRegBase + r * 4); }
void SetReg(uint32_t r, uint32_t v) { St32(kRegBase + r * 4, v); }

uint32_t Phys(uint32_t p) { return 0xA0000000u | (p & 0x1FFFFFFFu); }

uint32_t GpuSwap(uint32_t v, uint32_t endian) {
  switch (endian & 3) {
    case 1: return ((v & 0x00FF00FF) << 8) | ((v & 0xFF00FF00) >> 8);  // 8in16
    case 2: return __builtin_bswap32(v);                               // 8in32
    case 3: return (v << 16) | (v >> 16);                              // 16in32
    default: return v;
  }
}

// Stores as the GPU would: value after endian swap, written in host order.
void GuardLowWrite(const char* what, uint32_t a, uint32_t v) {
  static bool on = getenv("PS_GPU_LOWWRITE") != nullptr;
  if (on && (a & 0x1FFFFFFFu) < 0x1000) PS_LOG("gpu", "%s writes %08X to %08X", what, v, a);
}
void GpuStore(uint32_t addrWithEndian, uint32_t v) {
  uint32_t a = Phys(addrWithEndian & ~3u);
  GuardLowWrite("GpuStore", a, v);
  uint32_t s = GpuSwap(v, addrWithEndian & 3);
  memcpy(Host(a), &s, 4);
}
uint32_t GpuLoad(uint32_t addrWithEndian) {
  uint32_t v;
  memcpy(&v, Host(Phys(addrWithEndian & ~3u)), 4);
  return GpuSwap(v, addrWithEndian & 3);
}

void CallInterrupt(uint32_t source, uint32_t cpu) {
  std::lock_guard<std::mutex> l(*g_intMu);
  if (!g_intCallback) return;
  GuestThread* self = CurrentThread();
  if (!self) self = AdoptCurrentHostThread(source == 0 ? "vblank" : "gpu interrupt");
  SetThreadProcessor(self, cpu);  // the handler acknowledges the interrupting processor
  CallGuest(g_intCallback, {source, g_intData});
}

// GPU interrupts (INTERRUPT packets) reach the game when the GPU gets there
// (Renderer::Signal), on a thread of their own, as the console raises them:
// the command processor reads on without waiting for the GPU.
std::mutex g_irqMu;
std::condition_variable g_irqCv;
std::deque<uint32_t> g_irqs;  // processor masks, in order

void QueueInterrupt(uint32_t cpuMask) {
  {
    std::lock_guard<std::mutex> l(g_irqMu);
    g_irqs.push_back(cpuMask);
  }
  g_irqCv.notify_one();
}

// When the last of each event the game can react to happened (perf log: what
// released the command processor's waits).
std::atomic<uint64_t> g_lastLandNs{0}, g_lastIrqNs{0}, g_lastVblankNs{0};

// The same events wake the command processor's WAIT_REG_MEM (it used to check
// every 200 us: ~40 wake-ups in the 8 ms wait a race frame has, nearly all
// released by a vblank). NoteGpuEvent after each: a fence's stores landed, an
// interrupt or vblank handler returned.
std::mutex g_eventMu;
std::condition_variable g_eventCv;
uint64_t g_events = 0;  // (under g_eventMu)
// Game threads waiting for something the GPU stores (WaitGpuEvent).
struct EventWaiter {
  const std::function<bool()>* done;
  uint32_t addr = 0;  // physical; with `reached`: see WaitGpuEvent
  const std::function<bool(uint32_t)>* reached = nullptr;
  bool told = false;
  std::condition_variable cv;
};
std::vector<EventWaiter*> g_eventWaiters;  // (under g_eventMu)
// Set when a game thread waits for a store the renderer holds (Renderer::
// Signal): the command processor has it let go before its next packet.
std::atomic<bool> g_flushWanted{false};

void NoteGpuEvent() {
  {
    std::lock_guard<std::mutex> l(g_eventMu);
    g_events++;
    for (EventWaiter* w : g_eventWaiters)
      if (!w->told && (*w->done)()) {
        w->told = true;
        w->cv.notify_one();
      }
  }
  g_eventCv.notify_all();
}
uint64_t GpuEvents() {
  std::lock_guard<std::mutex> l(g_eventMu);
  return g_events;
}

// WAIT_REG_MEM waits that had to wait, by what they poll (perf log).
struct WaitStat {
  uint32_t key = 0;  // poll address (memory) or register | 0x80000000 for a register
  uint32_t ref = 0, mask = 0, fn = 0, lastStart = 0;
  uint64_t count = 0, ns = 0;
  uint64_t by[4] = {}, latNs[4] = {};  // released after: a fence landing, an interrupt, a vblank, nothing of ours
};
std::mutex g_waitStatMu;
std::vector<WaitStat> g_waitStats;

void RecordWait(uint32_t key, uint32_t fn, uint32_t ref, uint32_t mask, uint32_t start, uint64_t t0, uint64_t t1) {
  uint64_t ev[3] = {g_lastLandNs.load(), g_lastIrqNs.load(), g_lastVblankNs.load()};
  int cause = 3;
  uint64_t at = 0;
  for (int i = 0; i < 3; i++)  // the latest of ours during the wait
    if (ev[i] >= t0 && ev[i] <= t1 && ev[i] >= at) {
      at = ev[i];
      cause = i;
    }
  std::lock_guard<std::mutex> l(g_waitStatMu);
  WaitStat* w = nullptr;
  for (auto& s : g_waitStats)
    if (s.key == key) w = &s;
  if (!w) {
    if (g_waitStats.size() >= 32) return;
    g_waitStats.emplace_back();
    w = &g_waitStats.back();
    w->key = key;
  }
  w->ref = ref;
  w->mask = mask;
  w->fn = fn & 7;
  w->lastStart = start;
  w->count++;
  w->ns += t1 - t0;
  w->by[cause]++;
  if (cause < 3) w->latNs[cause] += t1 - at;
}

void InterruptThread() {
  AdoptCurrentHostThread("gpu interrupt");
  while (g_running && !Stopping()) {
    uint32_t mask;
    {
      std::unique_lock<std::mutex> l(g_irqMu);
      g_irqCv.wait_for(l, std::chrono::milliseconds(50), [] { return !g_irqs.empty() || !g_running || Stopping(); });
      if (g_irqs.empty() || !g_running || Stopping()) continue;
      mask = g_irqs.front();
      g_irqs.pop_front();
    }
    for (uint32_t cpu = 0; cpu < 6; cpu++)
      if (mask & (1u << cpu)) CallInterrupt(1, cpu);
    g_lastIrqNs = gpu::PhaseNow();
    NoteGpuEvent();
  }
  ServiceThreadDone();
}

// Before the GPU thread holds for a pause: no GPU work may still be running.
void DrainRenderer() {
  if (g_renderer) g_renderer->Sync();
}

uint64_t g_constGens = 0;  // (RegisterFile::constGen values: never repeat, across sessions too)
// PS_GPU_TRACE, or Log Level Debug (ps::LogTraces): the first 4000 packets, IBs, shader events.
const bool g_gpuTraceEnv = getenv("PS_GPU_TRACE") != nullptr;
inline bool GpuTrace() { return g_gpuTraceEnv || ps::LogTraces(); }
const bool g_drawDiagnostics = getenv("PS_GPU_DIAGNOSTICS") != nullptr;
const bool g_drawHooks = g_drawDiagnostics || getenv("PS_GPU_DRAWLOG") || getenv("PS_GPU_FIRSTUSE") ||
                         getenv("PS_GPU_TEXSTATS") || getenv("PS_GPU_TEXWATCH") || getenv("PS_GPU_TEXCHANGE") ||
                         getenv("PS_GPU_TEXDIFF") || getenv("PS_GPU_STALE");

void NoteConstantChange(uint32_t reg) {
  g_regs.constGen[gpu::RegisterFile::ConstBlockOf(reg)] = ++g_constGens;
}

void WriteRegister(uint32_t r, uint32_t v) {
  if (r >= kRegCount) return;
  if (r == COHER_STATUS_HOST) v &= ~0x80000000u;  // coherency requests complete immediately
  SetReg(r, v);
  if (r >= 0x4000 && r < 0x4928 && g_regs.v[r] != v) NoteConstantChange(r);
  g_regs.v[r] = v;
  if (r >= SCRATCH_REG0 && r < SCRATCH_REG0 + 8) {
    uint32_t i = r - SCRATCH_REG0;
    if (Reg(SCRATCH_UMSK) & (1u << i)) {
      GuardLowWrite("scratch writeback", Phys(Reg(SCRATCH_ADDR) + i * 4), v);
      St32(Phys(Reg(SCRATCH_ADDR) + i * 4), v);
    }
  }
}

// A run of register writes, index up, values from next(): shader constants
// (most of the command stream by volume) go straight into the register file
// and its guest-visible copy, one change note for the run; the rest as usual.
template <typename Next>
void WriteRegisterRun(uint32_t index, uint32_t n, Next next) {
  uint32_t i = 0;
  while (i < n) {
    uint32_t r = index + i;
    if (r >= 0x4000 && r < 0x4928) {
      // (one block at a time: 4000-43FF, 4400-47FF, 4800-4927)
      uint32_t blockEnd = r < 0x4400 ? 0x4400 : r < 0x4800 ? 0x4800 : 0x4928;
      uint32_t end = std::min<uint32_t>(n, i + (blockEnd - r));
      uint32_t changed = 0;
      for (; i < end; i++) {
        uint32_t rr = index + i, v = next();
        changed |= g_regs.v[rr] ^ v;
        g_regs.v[rr] = v;
        SetReg(rr, v);
      }
      if (changed) NoteConstantChange(r);
    } else {
      WriteRegister(r, next());
      i++;
    }
  }
}

// The same, from big-endian dwords in one piece of guest memory (a stretch of
// the ring that doesn't wrap, an indirect buffer, LOAD_ALU_CONSTANT's source):
// the constants a block at a time instead of a dword at a time (their copy
// was ~a third of the command thread's own time in a race).
void WriteRegisterRunBE(uint32_t index, uint32_t n, const uint32_t* be) {
  uint32_t i = 0;
  while (i < n) {
    uint32_t r = index + i;
    if (r >= 0x4000 && r < 0x4928) {
      uint32_t blockEnd = r < 0x4400 ? 0x4400 : r < 0x4800 ? 0x4800 : 0x4928;
      uint32_t m = std::min<uint32_t>(n - i, blockEnd - r);
      uint32_t* dst = &g_regs.v[r];
      uint32_t changed = 0;
      for (uint32_t k = 0; k < m; k++) {
        uint32_t v = __builtin_bswap32(be[i + k]);
        changed |= dst[k] ^ v;
        dst[k] = v;
      }
      memcpy(Host(kRegBase + r * 4), be + i, m * 4);  // (the guest-visible copy: big-endian, as the source)
      if (changed) NoteConstantChange(r);
      i += m;
    } else {
      WriteRegister(r, __builtin_bswap32(be[i]));
      i++;
    }
  }
}

// Fences and memory writes the GPU has yet to land (Renderer::Signal): the
// dwords they will store, as they will be in memory, by physical address.
// Only to tell, in the perf log, a WAIT_REG_MEM waiting for the GPU's own
// earlier work from one waiting for the game, and to find the one a game
// thread waits for among those the renderer holds.
struct PendingStore {
  uint32_t raw;
  uint32_t round = 0;  // held by the renderer while its heldRound is this; 0: never held
};
std::mutex g_pendingMu;
std::unordered_multimap<uint32_t, PendingStore> g_pendingStores;

void PendingAdd(uint32_t a, uint32_t raw) {
  std::lock_guard<std::mutex> l(g_pendingMu);
  g_pendingStores.emplace(a, PendingStore{raw});
}
void PendingLanded(uint32_t a, uint32_t raw) {
  std::lock_guard<std::mutex> l(g_pendingMu);
  auto range = g_pendingStores.equal_range(a);
  for (auto it = range.first; it != range.second; ++it)
    if (it->second.raw == raw) {
      g_pendingStores.erase(it);
      return;
    }
}

void PendingHeld(uint32_t a, uint32_t raw, uint32_t round) {
  std::lock_guard<std::mutex> l(g_pendingMu);
  auto range = g_pendingStores.equal_range(a);
  for (auto it = range.first; it != range.second; ++it)
    if (it->second.raw == raw) it->second.round = round;
}
// Whether a store that ends a wait at `a` is held by the renderer, and none
// that does is already on its way to the GPU.
bool HeldReaches(uint32_t a, const std::function<bool(uint32_t)>& reached, bool held = false) {
  gpu::Renderer* r = g_renderer;
  const uint32_t round = r ? r->heldRound.load() : 0;
  std::lock_guard<std::mutex> l(g_pendingMu);
  auto range = g_pendingStores.equal_range(a);
  for (auto it = range.first; it != range.second; ++it) {
    if (!reached(__builtin_bswap32(it->second.raw))) continue;
    if (it->second.round != round) return false;
    held = true;
  }
  return held;
}
// Whether a game thread waits for this store: it ends the wait, and no store
// already on its way does. (Locks: g_eventMu, then g_pendingMu.)
bool WaitedFor(uint32_t a, uint32_t raw) {
  std::lock_guard<std::mutex> l(g_eventMu);
  for (EventWaiter* w : g_eventWaiters)
    if (w->reached && w->addr == a && !w->told && (*w->reached)(__builtin_bswap32(raw)) && !(*w->done)() &&
        HeldReaches(a, *w->reached, true))
      return true;
  return false;
}

// A store the GPU makes once the work before it is done.
void SignalStores(uint32_t addrWithEndian, std::vector<uint32_t> vals) {
  uint32_t base = addrWithEndian & ~3u, endian = addrWithEndian & 3;
  const uint32_t a = Phys(base), raw = GpuSwap(vals[0], endian);
  gpu::Renderer* r = g_renderer;
  const bool urgent = r && WaitedFor(a, raw);  // (before it counts as on its way itself)
  for (size_t i = 0; i < vals.size(); i++) PendingAdd(Phys(base + uint32_t(i) * 4), GpuSwap(vals[i], endian));
  auto store = [base, endian, vals = std::move(vals)] {
    for (size_t i = 0; i < vals.size(); i++) {
      GpuStore((base + uint32_t(i) * 4) | endian, vals[i]);
      PendingLanded(Phys(base + uint32_t(i) * 4), GpuSwap(vals[i], endian));
    }
    g_lastLandNs = gpu::PhaseNow();
    NoteGpuEvent();
  };
  if (!r) return store();
  if (r->Signal(std::move(store), urgent)) {
    PendingHeld(a, raw, r->heldRound.load());
    if (WaitedFor(a, raw)) g_flushWanted = true;  // (a wait that began meanwhile)
  }
}

bool Compare(uint32_t fn, uint32_t value, uint32_t ref);
// Whether a value the GPU has yet to store at `poll` meets the wait.
bool PendingMeets(uint32_t info, uint32_t poll, uint32_t ref, uint32_t mask) {
  std::lock_guard<std::mutex> l(g_pendingMu);
  auto range = g_pendingStores.equal_range(Phys(poll & ~3u));
  for (auto it = range.first; it != range.second; ++it)
    if (Compare(info, GpuSwap(it->second.raw, poll & 3) & mask, ref)) return true;
  return false;
}

bool Compare(uint32_t fn, uint32_t value, uint32_t ref) {
  switch (fn & 7) {
    case 0: return false;
    case 1: return value < ref;
    case 2: return value <= ref;
    case 3: return value == ref;
    case 4: return value != ref;
    case 5: return value >= ref;
    case 6: return value > ref;
    default: return true;
  }
}

struct Reader {
  uint32_t base, dwords, pos;  // ring: wraps; IB: dwords = length, no wrap
  bool ring;
  uint32_t Read() {
    uint32_t v = Ld32(base + pos * 4);
    pos++;
    if (ring && pos == dwords) pos = 0;  // (no division per dword)
    return v;
  }
  void Skip(uint32_t n) { pos = ring ? (pos + n) % dwords : pos + n; }
  // The next n dwords lie in one piece (they don't wrap round the ring).
  bool Contiguous(uint32_t n) const { return !ring || pos + n <= dwords; }
  const uint32_t* Here() const { return reinterpret_cast<const uint32_t*>(Host(base + pos * 4)); }
  uint32_t Peek(uint32_t i) const { return Ld32(base + (ring ? (pos + i) % dwords : pos + i) * 4); }
};


// n register writes from the packet's next dwords.
void WriteRegistersFrom(Reader& rd, uint32_t index, uint32_t n) {
  if (rd.Contiguous(n)) {
    WriteRegisterRunBE(index, n, rd.Here());
    rd.Skip(n);
  } else {
    WriteRegisterRun(index, n, [&] { return rd.Read(); });
  }
}

void Execute(Reader& rd, uint32_t endPos, int depth);
void PaceSwap();
extern std::atomic<uint32_t> g_swapInterval;  // (below, with the pacing)

// Movie pacing probe for log.txt: how often the movie luma texture (k_8
// 1280x720) changes, against swaps, in 5 s windows while a movie plays.
struct MovieProbe {
  uint64_t lastHash = 0;
  uint32_t changes = 0, swaps = 0;
  std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
  // Per movie: distinct frames shown since the file was opened.
  std::mutex mu;
  std::string movie;
  uint32_t movieFrames = 0, movieSwaps = 0;
  std::chrono::steady_clock::time_point movieStart;
  void Opened(const std::string& name) {
    std::lock_guard<std::mutex> l(mu);
    if (name == movie) return;
    Report();
    movie = name;
    movieFrames = movieSwaps = 0;
    movieStart = std::chrono::steady_clock::now();
  }
  void Report() {
    if (movie.empty()) return;
    double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - movieStart).count();
    PS_LOG("gpu", "movie %s: %u distinct frames shown over %.1f s (%u swaps)", movie.c_str(), movieFrames, s,
           movieSwaps);
  }
  void Draw() {
    for (uint32_t i = 0; i < 32; i++) {
      gpu::TextureFetch f;
      for (int k = 0; k < 6; k++) f.d[k] = g_regs.v[gpu::SHADER_CONSTANT_FETCH_00_0 + i * 6 + k];
      if (f.type() != 2 || f.format() != 2 || f.width() != 1280 || f.height() != 720) continue;
      uint64_t h = 0, v;
      for (uint32_t j = 0; j < 1280 * 720; j += 104) {
        memcpy(&v, Host(Phys(f.base() + (j & ~7u))), 8);
        h = h * 1099511628211ull + v;
      }
      if (h != lastHash) {
        lastHash = h;
        changes++;
        movieFrames++;
      }
      return;
    }
  }
  void Swap() {
    swaps++;
    movieSwaps++;
    auto now = std::chrono::steady_clock::now();
    double s = std::chrono::duration<double>(now - t0).count();
    if (s < 5) return;
    if (changes) PS_LOG("gpu", "movie pacing: %.1f movie frames/s, %.1f swaps/s", changes / s, swaps / s);
    changes = swaps = 0;
    t0 = now;
  }
} g_movieProbe;

// Shaders loaded by IM_LOAD / IM_LOAD_IMMEDIATE (command processor thread only).
gpu::Shader g_shaders[2];

// PS_GPU_TEXSTATS: logs each distinct texture the draws sample (with its
// dimension and whether a resolve wrote it) and each distinct resolve target.
uint64_t g_drawLogFrame = UINT64_MAX;
inline float AsF(uint32_t v) {
  float f;
  memcpy(&f, &v, 4);
  return f;
}
// PS_GPU_DRAWLOG=<swap>: logs every draw and resolve of that frame with the
// state that decides where it lands (targets, scissor, viewport, tests, blend).
void DrawLog(const gpu::DrawCall& dc) {
  static const char* env = getenv("PS_GPU_DRAWLOG");
  if (!env) return;
  // =<swap>, or =ps:<hash>: the frame after the first one with 200+ draws of
  // that pixel shader.
  static uint64_t want = strncmp(env, "ps:", 3) == 0 ? UINT64_MAX : strtoull(env, nullptr, 10);
  if (want == UINT64_MAX && g_shaders[1].hash == strtoull(env + 3, nullptr, 16)) {
    static uint64_t frame = 0;
    static uint32_t count = 0;
    if (frame != g_swaps.load()) frame = g_swaps.load(), count = 0;
    if (++count == 400) want = frame + 1;
  }
  g_drawLogFrame = want;
  if (g_swaps.load() != want) return;
  static uint32_t n = 0;
  const auto& r = g_regs;
  using namespace gpu;
  bool resolve = (r[RB_MODECONTROL] & 7) == 6;
  std::string tex;
  if (!resolve) {
    uint32_t mask = g_shaders[1].textureFetchMask | g_shaders[0].textureFetchMask;
    for (uint32_t ci = 0; ci < 32; ci++) {
      if (!(mask & (1u << ci))) continue;
      TextureFetch f;
      for (int i = 0; i < 6; i++) f.d[i] = r[SHADER_CONSTANT_FETCH_00_0 + ci * 6 + i];
      char b[64];
      snprintf(b, sizeof b, " t%u=%08X/%ux%u/f%u/d%u", ci, f.base(), f.width(), f.height(), f.format(), f.dimension());
      tex += b;
    }
  }
  if (!resolve) {
    for (uint32_t i = 0; i < 96; i++) {
      if (!(g_shaders[0].vertexFetchMask[i / 32] & (1u << (i % 32)))) continue;
      uint32_t d0 = r[SHADER_CONSTANT_FETCH_00_0 + i * 2], d1 = r[SHADER_CONSTANT_FETCH_00_0 + i * 2 + 1];
      char b[64];
      snprintf(b, sizeof b, " vf%u=%08X+%X", i, d0 & ~3u, ((d1 >> 2) & 0xFFFFFF) * 4);
      tex += b;
    }
    char b[64];
    snprintf(b, sizeof b, " src %u idx %08X ioff %d clip %08X", (dc.initiator >> 6) & 3, dc.indexBase,
             (int32_t)r[VGT_INDX_OFFSET], r[PA_CL_CLIP_CNTL]);
    tex += b;
  }
  PS_LOG("draw", "#%u %s prim %u n %u mode %X surf %08X c0 %08X c1 %08X dep %08X cmask %04X wo %08X sc %08X-%08X "
         "vte %03X vp %.1f,%.1f %.1f,%.1f z %.3f,%.3f su %08X dctl %08X blend %08X cctl %08X ps %016llX vs %016llX%s%s",
         n++, resolve ? "RESOLVE" : "draw", dc.initiator & 0x3F, dc.initiator >> 16, r[RB_MODECONTROL], r[RB_SURFACE_INFO],
         r[RB_COLOR_INFO], r[RB_COLOR1_INFO], r[RB_DEPTH_INFO], r[RB_COLOR_MASK], r[PA_SC_WINDOW_OFFSET],
         r[PA_SC_WINDOW_SCISSOR_TL], r[PA_SC_WINDOW_SCISSOR_BR], r[PA_CL_VTE_CNTL], r.F(PA_CL_VPORT_XSCALE),
         r.F(PA_CL_VPORT_XOFFSET), r.F(PA_CL_VPORT_YSCALE), r.F(PA_CL_VPORT_YOFFSET), r.F(PA_CL_VPORT_ZSCALE),
         r.F(PA_CL_VPORT_ZOFFSET), r[PA_SU_SC_MODE_CNTL], r[RB_DEPTHCONTROL], r[RB_BLENDCONTROL0], r[RB_COLORCONTROL],
         (unsigned long long)g_shaders[1].hash, (unsigned long long)g_shaders[0].hash, tex.c_str(), "");
  if (resolve)
    PS_LOG("draw", "    copy control %08X dest %08X pitch %08X info %08X", r[RB_COPY_CONTROL], r[RB_COPY_DEST_BASE],
           r[RB_COPY_DEST_PITCH], r[RB_COPY_DEST_INFO]);
}

// Draws per frame by pixel shader, logged every 10 s (the busiest shaders and
// the frame's total): shows what the game submits, whatever the renderer does
// with it.
struct DrawStats {
  uint64_t frame = 0;
  uint32_t total = 0, maxTotal = 0;
  std::unordered_map<uint64_t, uint32_t> cur, peak;  // shader -> draws this frame / most in one frame
  std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
} g_drawStats;
// Logs the first draw of each pixel shader + first texture pair (swap,
// primitive, state, textures): what a scene adds over another. By default only
// blended draws with a depth test (world effects: particles, glows, decals);
// PS_GPU_FIRSTUSE=1 logs every draw.
void FirstUse(const gpu::DrawCall& dc) {
  static const bool all = getenv("PS_GPU_FIRSTUSE") != nullptr;
  if ((g_regs[gpu::RB_MODECONTROL] & 7) == 6) return;
  using namespace gpu;
  const auto& r = g_regs;
  if (!all && (!(r[RB_DEPTHCONTROL] & 2) || r[RB_BLENDCONTROL0] == 0x00010001u)) return;
  // Keyed by pixel shader and its first texture: one particle shader draws many effects.
  static std::set<std::pair<uint64_t, uint32_t>> seen;
  if (!seen.insert({g_shaders[1].hash, r[SHADER_CONSTANT_FETCH_00_0 + 1] & ~0xFFFu}).second) return;
  std::string tex;
  uint32_t mask = g_shaders[1].textureFetchMask | g_shaders[0].textureFetchMask;
  for (uint32_t ci = 0; ci < 32; ci++) {
    if (!(mask & (1u << ci))) continue;
    TextureFetch f;
    for (int i = 0; i < 6; i++) f.d[i] = r[SHADER_CONSTANT_FETCH_00_0 + ci * 6 + i];
    char b[64];
    snprintf(b, sizeof b, " t%u=%08X/%ux%u/f%u/d%u", ci, f.base(), f.width(), f.height(), f.format(), f.dimension());
    tex += b;
  }
  PS_LOG("draw", "%s: swap %llu ps %016llX vs %016llX prim %u n %u surf %08X dctl %08X blend %08X cctl %08X psz %08X%s",
         all ? "first use" : "effect", (unsigned long long)g_swaps.load(), (unsigned long long)g_shaders[1].hash,
         (unsigned long long)g_shaders[0].hash, dc.initiator & 0x3F, dc.initiator >> 16, r[RB_SURFACE_INFO],
         r[RB_DEPTHCONTROL], r[RB_BLENDCONTROL0], r[RB_COLORCONTROL], r[0x2280], tex.c_str());
}

// PS_GPU_TEXWATCH=<hex base>: per frame, the draws whose first texture is at
// that base; logs each change of the count (with time since boot).
uint32_t g_texWatchCount = 0;
void TexWatchDraw() {
  static const uint32_t base = getenv("PS_GPU_TEXWATCH") ? strtoul(getenv("PS_GPU_TEXWATCH"), nullptr, 16) : 0;
  if (base && (g_regs[gpu::SHADER_CONSTANT_FETCH_00_0 + 1] & ~0xFFFu) == base) g_texWatchCount++;
}
void TexWatchSwap() {
  static const bool on = getenv("PS_GPU_TEXWATCH") != nullptr;
  if (!on) return;
  static uint32_t last = UINT32_MAX;
  if (g_texWatchCount != last)
    PS_LOG("gpu", "texwatch: swap %llu: %u draws", (unsigned long long)g_swaps.load(), g_texWatchCount);
  last = g_texWatchCount;
  g_texWatchCount = 0;
}

// PS_GPU_TEXCHANGE=1: for every texture a draw uses, a full content hash
// next to the renderers' sampled one (gpu::TextureContentHash); logs updates
// the sampled hash misses (the cache would keep the old texture).
void TexChange() {
  static const bool on = getenv("PS_GPU_TEXCHANGE") != nullptr;
  if (!on || (g_regs[gpu::RB_MODECONTROL] & 7) == 6) return;
  struct Seen {
    uint64_t full = 0, sampled = 0, swap = 0;
    uint32_t changes = 0, missed = 0;
  };
  static std::unordered_map<uint64_t, Seen> seen;
  using namespace gpu;
  uint32_t mask = g_shaders[1].textureFetchMask | g_shaders[0].textureFetchMask;
  for (uint32_t ci = 0; ci < 32; ci++) {
    if (!(mask & (1u << ci))) continue;
    TextureFetch f;
    for (int i = 0; i < 6; i++) f.d[i] = g_regs[SHADER_CONSTANT_FETCH_00_0 + ci * 6 + i];
    if (f.type() != 2) continue;
    uint64_t key = 1469598103934665603ull;
    for (int i = 0; i < 6; i++) key = (key ^ f.d[i]) * 1099511628211ull;
    Seen& e = seen[key];
    if (e.swap == g_swaps.load()) continue;  // once a frame
    e.swap = g_swaps.load();
    uint32_t span = TextureSpanBytes(f);
    uint64_t full = 1469598103934665603ull;
    const uint64_t* p = reinterpret_cast<const uint64_t*>(Host(Phys(f.base())));
    for (uint32_t i = 0; i < span / 8; i++) full = (full ^ p[i]) * 1099511628211ull;
    uint64_t sampled = TextureContentHash(Memory{g_base}, f);
    if (e.full && full != e.full) {
      e.changes++;
      if (sampled == e.sampled) {
        e.missed++;
        if (e.missed <= 3)
          PS_LOG("gpu", "texchange: %08X %ux%u fmt %u changed, sampled hash missed it (swap %llu, %u/%u missed)",
                 f.base(), f.width(), f.height(), f.format(), (unsigned long long)g_swaps.load(), e.missed, e.changes);
      }
    }
    e.full = full;
    e.sampled = sampled;
  }
}

// PS_GPU_TEXDIFF=<first swap>,<last swap>: in those frames, logs the textures
// (any fetch of any draw) that appear or disappear against the previous frame.
std::set<uint32_t> g_texNow, g_texPrev;
void TexDiffDraw() {
  static int64_t from = -1, to = -1;
  static bool parsed = false;
  if (!parsed) {
    parsed = true;
    if (const char* e = getenv("PS_GPU_TEXDIFF")) sscanf(e, "%lld,%lld", (long long*)&from, (long long*)&to);
  }
  if (from < 0 || (g_regs[gpu::RB_MODECONTROL] & 7) == 6) return;
  int64_t sw = int64_t(g_swaps.load());
  if (sw < from - 1 || sw > to) return;
  uint32_t mask = g_shaders[1].textureFetchMask | g_shaders[0].textureFetchMask;
  for (uint32_t ci = 0; ci < 32; ci++)
    if (mask & (1u << ci)) g_texNow.insert(g_regs[gpu::SHADER_CONSTANT_FETCH_00_0 + ci * 6 + 1] & ~0xFFFu);
}
void TexDiffSwap() {
  static const bool on = getenv("PS_GPU_TEXDIFF") != nullptr;
  if (!on) return;
  if (!g_texPrev.empty() && !g_texNow.empty()) {
    std::string add, gone;
    for (uint32_t t : g_texNow)
      if (!g_texPrev.count(t)) add += " " + std::to_string(0) .substr(1) + [&] { char b[12]; snprintf(b, sizeof b, "%08X", t); return std::string(b); }();
    for (uint32_t t : g_texPrev)
      if (!g_texNow.count(t)) gone += [&] { char b[12]; snprintf(b, sizeof b, " %08X", t); return std::string(b); }();
    if (!add.empty() || !gone.empty())
      PS_LOG("gpu", "texdiff swap %llu: +%s -%s", (unsigned long long)g_swaps.load(), add.c_str(), gone.c_str());
  }
  if (!g_texNow.empty()) g_texPrev.swap(g_texNow);
  g_texNow.clear();
}

void CountDraw() {
  DrawStats& s = g_drawStats;
  uint64_t f = g_swaps.load();
  if (f != s.frame) {
    for (auto& [h, c] : s.cur) {
      uint32_t& p = s.peak[h];
      p = std::max(p, c);
    }
    s.maxTotal = std::max(s.maxTotal, s.total);
    s.cur.clear();
    s.total = 0;
    s.frame = f;
    auto now = std::chrono::steady_clock::now();
    if (now - s.last >= std::chrono::seconds(10)) {
      s.last = now;
      std::vector<std::pair<uint32_t, uint64_t>> top;
      for (auto& [h, c] : s.peak) top.push_back({c, h});
      std::sort(top.rbegin(), top.rend());
      std::string t;
      for (size_t i = 0; i < top.size() && i < 10; i++) {
        char b[48];
        snprintf(b, sizeof b, "%s%016llX x%u", i ? ", " : "", (unsigned long long)top[i].second, top[i].first);
        t += b;
      }
      PS_LOG("gpu", "draws: up to %u a frame; busiest pixel shaders (most draws in a frame): %s", s.maxTotal, t.c_str());
      s.peak.clear();
      s.maxTotal = 0;
    }
  }
  s.total++;
  s.cur[g_shaders[1].hash]++;
}

// PS_GPU_STALE=1: for every draw, hashes the vertex data it reads when the
// command is parsed and again at the frame's swap (when the Metal renderer runs
// the frame's commands); counts the draws whose data changed in between.
struct StaleDraw {
  uint32_t lo, hi;
  uint64_t hash;
  uint64_t ps;
};
std::vector<StaleDraw> g_staleDraws;
uint64_t HashRange(uint32_t lo, uint32_t hi) {
  uint64_t h = 1469598103934665603ull;
  for (uint32_t a = lo; a < hi; a += 4) h = (h ^ Ld32(Phys(a))) * 1099511628211ull;
  return h;
}
void StaleRecord(const gpu::DrawCall& dc) {
  static const bool on = getenv("PS_GPU_STALE") != nullptr;
  if (!on || (g_regs[gpu::RB_MODECONTROL] & 7) == 6) return;
  uint32_t n = dc.initiator >> 16, off = g_regs[gpu::VGT_INDX_OFFSET];
  if (((dc.initiator >> 6) & 3) != 2 || n > 4096) return;  // auto-indexed draws: their vertices are a known range
  for (uint32_t i = 0; i < 96; i++) {
    if (!(g_shaders[0].vertexFetchMask[i / 32] & (1u << (i % 32)))) continue;
    uint32_t d0 = g_regs[gpu::SHADER_CONSTANT_FETCH_00_0 + i * 2];
    // Stride from the first vertex fetch of this constant is not known here: take
    // the whole vertex range as 32 bytes a vertex (the particle layout).
    uint32_t lo = (d0 & ~3u) + off * 32, hi = lo + n * 32;
    g_staleDraws.push_back({lo, hi, HashRange(lo, hi), g_shaders[1].hash});
    break;
  }
}
void StaleCheck() {
  static const bool on = getenv("PS_GPU_STALE") != nullptr;
  if (!on) return;
  static uint64_t frames = 0, draws = 0, changed = 0;
  static std::unordered_map<uint64_t, std::pair<uint64_t, uint64_t>> byPs;
  for (const StaleDraw& d : g_staleDraws) {
    bool c = HashRange(d.lo, d.hi) != d.hash;
    draws++;
    changed += c;
    auto& e = byPs[d.ps];
    e.first++;
    e.second += c;
  }
  g_staleDraws.clear();
  if (++frames % 300 == 0) {
    std::string t;
    for (auto& [ps, e] : byPs)
      if (e.second) {
        char b[64];
        snprintf(b, sizeof b, " %016llX %llu/%llu", (unsigned long long)ps, (unsigned long long)e.second,
                 (unsigned long long)e.first);
        t += b;
      }
    PS_LOG("gpu", "stale vertex data at swap: %llu of %llu draws;%s", (unsigned long long)changed,
           (unsigned long long)draws, t.c_str());
    changed = draws = 0;
    byPs.clear();
  }
}

void TexProbe(uint32_t initiator) {
  static const bool on = getenv("PS_GPU_TEXSTATS") != nullptr;
  if (!on) return;
  static std::set<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>> seen;
  static std::map<uint32_t, uint32_t> resolved;  // base -> dest info
  const auto& r = g_regs;
  if ((r[gpu::RB_MODECONTROL] & 7) == 6) {
    uint32_t base = r[gpu::RB_COPY_DEST_BASE], info = r[gpu::RB_COPY_DEST_INFO], pitch = r[gpu::RB_COPY_DEST_PITCH];
    auto key = std::make_tuple(base, info, pitch, r[gpu::RB_COPY_CONTROL], 0xFFFFFFFFu);
    if (seen.insert(key).second && seen.size() < 4000)
      PS_LOG("texprobe", "resolve -> %08X info %08X pitch %08X control %08X surface %08X color %08X", base, info, pitch,
             r[gpu::RB_COPY_CONTROL], r[gpu::RB_SURFACE_INFO], r[gpu::RB_COLOR_INFO]);
    resolved[base & 0x1FFFF000u] = info;
    static const bool every = getenv("PS_GPU_TEXSTATS")[0] == '2';  // =2: every resolve
    if (every) PS_LOG("texprobe", "resolve %08X", base);
    return;
  }
  uint32_t mask = g_shaders[1].textureFetchMask | g_shaders[0].textureFetchMask;
  for (uint32_t ci = 0; ci < 32; ci++) {
    if (!(mask & (1u << ci))) continue;
    gpu::TextureFetch f;
    for (int i = 0; i < 6; i++) f.d[i] = r[gpu::SHADER_CONSTANT_FETCH_00_0 + ci * 6 + i];
    if (f.type() != 2) continue;
    auto key = std::make_tuple(f.base(), f.d[2], f.d[5], f.format(), g_shaders[1].hash & 0xFFFFFFFF);
    if (!seen.insert(key).second || seen.size() >= 4000) continue;
    auto it = resolved.find(f.base() & 0x1FFFF000u);
    PS_LOG("texprobe", "fetch %u: %08X dim %u fmt %u %ux%u depth/faces %u pitch %u tiled %u mips %08X %s ps %016llX",
           ci, f.base(), f.dimension(), f.format(), f.width(), f.height(), ((f.d[2] >> 26) & 0x3F) + 1, f.pitch(),
           f.tiled(), f.d[5], it != resolved.end() ? "RESOLVED" : "", (unsigned long long)g_shaders[1].hash);
  }
}
// Shaders decoded so far, by their code's hash: the game loads the same few
// hundred again and again (decoding them every time was ~10% of the command
// thread's own time in a race). A match is checked word for word.
std::unordered_map<uint64_t, gpu::Shader> g_decoded;

// Makes s the shader with this code (host-order dwords).
void SetShader(gpu::Shader& s, gpu::ShaderStage stage, const uint32_t* code, uint32_t dwords) {
  auto same = [&](const gpu::Shader& o) {
    return o.stage == stage && o.codeDwords == dwords && !memcmp(o.dwords.data(), code, dwords * 4);
  };
  if (s.hash && same(s)) return;  // (already the loaded one)
  uint64_t h = 1469598103934665603ull ^ uint64_t(stage);  // (DecodeShader's hash)
  for (uint32_t i = 0; i < dwords; i++) h = (h ^ code[i]) * 1099511628211ull;
  auto it = g_decoded.find(h);
  if (it != g_decoded.end() && same(it->second)) {
    s = it->second;
    return;
  }
  gpu::DecodeShader(s, stage, code, dwords);
  if (g_decoded.size() < 16384) g_decoded[h] = s;
}

void LoadShader(uint32_t type, uint32_t addr, uint32_t dwords) {
  static thread_local std::vector<uint32_t> code;
  code.resize(dwords);
  for (uint32_t i = 0; i < dwords; i++) code[i] = Ld32(addr + i * 4);
  gpu::Shader& s = g_shaders[type & 1];
  SetShader(s, gpu::ShaderStage(type & 1), code.data(), dwords);
  static const bool disasm = getenv("PS_GPU_DISASM") != nullptr;
  if (disasm) {
    static std::vector<uint64_t> seen;
    for (uint64_t h : seen)
      if (h == s.hash) return;
    seen.push_back(s.hash);
    if (const char* dir = getenv("PS_GPU_MSL")) {  // generated MSL per shader, for tools/check_msl.py
      char path[512];
      gpu::MslShader m;
      if (s.stage == gpu::ShaderStage::kVertex) {
        m = gpu::GenerateVertexMsl(s);
      } else {
        gpu::MslPixelOptions o;
        o.interpolatorMask = 0xFFFF;
        o.colorMask = s.colorTargetMask;
        o.depthWrite = true;
        o.paramGenReg = 2;
        o.alphaTest = true;
        m = gpu::GeneratePixelMsl(s, o);
      }
      snprintf(path, sizeof path, "%s/%s_%016llX.metal", dir, s.stage == gpu::ShaderStage::kVertex ? "vs" : "ps",
               (unsigned long long)s.hash);
      if (FILE* mf = fopen(path, "w")) {
        fputs(m.source.c_str(), mf);
        fclose(mf);
      }
    }
    static FILE* f = fopen("gpu_shaders.txt", "w");
    if (f) {
      fputs(gpu::Disassemble(s).c_str(), f);
      fputs("\n", f);
      fflush(f);
    }
  }
}

// Bin predication state (command processor thread only).
uint64_t g_binMask = ~0ull, g_binSelect = ~0ull;

// Frame capture (PS_GPU_CAPTURE=<swap number>): writes every packet of that
// frame, with its payload, to <root>/gpu_capture.txt.
FILE* g_capture = nullptr;
uint64_t g_captureFrame = 0;
void CaptureBegin(uint64_t frameAboutToStart) {
  static const char* env = getenv("PS_GPU_CAPTURE");
  if (!env || g_capture) return;
  if (frameAboutToStart == strtoull(env, nullptr, 10)) {
    g_capture = fopen("gpu_capture.txt", "w");
    g_captureFrame = frameAboutToStart;
  }
}

void ExecutePacket(Reader& rd, int depth) {
  uint32_t at = rd.base + rd.pos * 4;
  uint32_t h = rd.Read();
  if (h == 0) return;  // filler
  if (g_capture) {
    // payload length by type, then rewind
    uint32_t n = (h >> 30) == 0 ? ((h >> 16) & 0x3FFF) + 1 : (h >> 30) == 1 ? 2 : (h >> 30) == 2 ? 0 : ((h >> 16) & 0x3FFF) + 1;
    fprintf(g_capture, "%*s%08X: %08X", depth * 2, "", at, h);
    if ((h >> 30) == 0) fprintf(g_capture, " [reg %04X x%u%s]", h & 0x7FFF, n, (h & 0x8000) ? " one" : "");
    if ((h >> 30) == 3) fprintf(g_capture, " [op %02X%s]", (h >> 8) & 0x7F, (h & 1) ? " pred" : "");
    uint32_t save = rd.pos;
    for (uint32_t i = 0; i < n && i < 4096; i++) fprintf(g_capture, " %08X", rd.Read());
    fprintf(g_capture, "\n");
    rd.pos = save;
  }
  switch (h >> 30) {
    case 0: {
      uint32_t reg = h & 0x7FFF, count = ((h >> 16) & 0x3FFF) + 1;
      bool one = h & 0x8000;
      if (one) {
        for (uint32_t i = 0; i < count; i++) WriteRegister(reg, rd.Read());
      } else {
        WriteRegistersFrom(rd, reg, count);
      }
      return;
    }
    case 1: {
      uint32_t r0 = h & 0x7FF, r1 = (h >> 11) & 0x7FF;
      WriteRegister(r0, rd.Read());
      WriteRegister(r1, rd.Read());
      return;
    }
    case 2: return;
    default: break;
  }
  uint32_t op = (h >> 8) & 0x7F, count = ((h >> 16) & 0x3FFF) + 1;
  // PS_GPU_IRQTRACE: the packets before each INTERRUPT (and the callback its wait is for).
  static const bool irqTraceEnv = getenv("PS_GPU_IRQTRACE") != nullptr;
  const bool irqTrace = irqTraceEnv || ps::LogTraces();
  static uint32_t recent[24][3];
  static uint32_t recentN = 0;
  static int irqTraced = 0, irqWaitNext = 0;
  if (irqTrace) {
    uint32_t* e = recent[recentN++ % 24];
    e[0] = h;
    e[1] = rd.Peek(0);
    e[2] = count > 1 ? rd.Peek(1) : 0;
    if (op == 0x54 && irqTraced < 40) {
      irqTraced++;
      irqWaitNext = 1;
      std::string t;
      for (uint32_t i = recentN > 24 ? recentN - 24 : 0; i < recentN; i++) {
        uint32_t* r = recent[i % 24];
        char b[64];
        if (((r[0] >> 30) & 3) == 0)
          snprintf(b, sizeof b, " [reg %04X=%08X x%u]", r[0] & 0xFFFF, r[1], ((r[0] >> 16) & 0x3FFF) + 1);
        else
          snprintf(b, sizeof b, " [op %02X n%u %08X %08X]", (r[0] >> 8) & 0x7F, ((r[0] >> 16) & 0x3FFF) + 1, r[1], r[2]);
        t += b;
      }
      PS_LOG("gpu", "irq trace (swap %llu, depth %d):%s", (unsigned long long)g_swaps.load(), depth, t.c_str());
    }
  }
  if (irqTrace && op == 0x3C && irqWaitNext) {
    irqWaitNext = 0;
    uint32_t poll = rd.Peek(1);
    PS_LOG("gpu", "irq trace: wait info %08X poll %08X ref %08X mask %08X; callback %08X arg %08X", rd.Peek(0), poll,
           rd.Peek(2), rd.Peek(3), GpuLoad((poll & ~3u) + 16), GpuLoad((poll & ~3u) + 20));
  }
  static int traced = 0;
  if (GpuTrace() && traced < 4000 && op != 0x36) {
    traced++;
    PS_LOG("gpu", "pm4 op %02X count %u (depth %d)", op, count, depth);
  }
  // Predicated packet (header bit 0): runs only when the bin select and
  // bin mask overlap. D3D predicates per-tile work and sync callbacks this way.
  if ((h & 1) && !(g_binSelect & g_binMask)) {
    rd.Skip(count);
    return;
  }
  uint32_t d[12] = {};
  auto take = [&](uint32_t n) {
    for (uint32_t i = 0; i < n && i < count; i++) d[i] = rd.Read();
    if (count > n) rd.Skip(count - n);
  };
  switch (op) {
    case 0x3F:  // INDIRECT_BUFFER
    case 0x37: {
      take(2);
      if (GpuTrace() && traced < 4000) PS_LOG("gpu", "  IB %08X len %u (raw %08X)", d[0], d[1] & 0xFFFFF, d[1]);
      {
        if (g_swaps.load() == g_drawLogFrame)
          PS_LOG("draw", "IB %08X len %u", d[0], d[1] & 0xFFFFF);
      }
      Reader ib{Phys(d[0]), d[1] & 0xFFFFF, 0, false};
      Execute(ib, ib.dwords, depth + 1);
      return;
    }
    case 0x3D: {  // MEM_WRITE: the command processor writes it when it gets here, as on the
      // console (it doesn't wait for the drawing before it: that's what EVENT_WRITE_SHD is for).
      // D3D sets up its GPU callbacks this way just before their INTERRUPT.
      uint32_t addr = rd.Read();
      for (uint32_t i = 1; i < count; i++) GpuStore(addr + (i - 1) * 4, rd.Read());
      return;
    }
    case 0x3C:  // WAIT_REG_MEM
    case 0x45: {  // COND_WRITE
      take(6);
      uint32_t info = d[0], poll = d[1], ref = d[2], mask = d[3];
      bool matched = false;
      gpu::PhaseTimer waitMem(gpu::kPhaseWaitMem);
      uint64_t waitT0 = 0;  // (set: waiting for the GPU's own fence)
      uint64_t startT = 0;  // (set: had to wait)
      uint32_t startV = 0;
      uint64_t seen = GpuEvents();
      int hot = 0;    // checks left at the short step after an event
      int quiet = 0;  // checks made with no event since the last
      for (int spins = 0;; spins++) {
        uint32_t v = (info & 0x10) ? GpuLoad(poll) : Reg(poll);
        matched = Compare(info, v & mask, ref);
        if (matched || op == 0x45 || !g_running) break;
        if (spins == 0) {
          startT = gpu::PhaseNow();
          startV = v;
          gpu::g_memWaits++;
          if ((info & 0x10) && PendingMeets(info, poll, ref, mask)) {
            gpu::g_memWaitsOnGpu++;
            if (g_renderer) g_renderer->Flush();
            waitT0 = gpu::PhaseNow();
          }
        }
        if (spins == 2200)  // (about 5 s)
          PS_LOG("gpu", "WAIT_REG_MEM stuck: info %X poll %08X ref %08X mask %08X value %08X", info, poll, ref, mask, v);
        GpuHoldWhilePaused(false, DrainRenderer);  // (mid-frame: what was submitted finishes first)
        if (spins < 100) {
          std::this_thread::sleep_for(std::chrono::microseconds(0));
        } else if (hot > 0) {  // just after an event: its handler's own stores may follow it
          hot--;
          std::this_thread::sleep_for(std::chrono::microseconds(200));
        } else if (const bool wanted = g_flushWanted.exchange(false); !wanted && gpu::PhaseNow() - startT < 500000) {
          // D3D's calls into the game (3 a frame) are answered by an interrupt's handler in ~0.07 ms on the device. A
          // flush would end the open pass: the 4x view was stored and loaded again for each one that came inside it
          // (until 0.1.0-5). So only a longer wait flushes, or one with a game thread waiting for a held fence.
          std::unique_lock<std::mutex> l(g_eventMu);
          g_eventCv.wait_for(l, std::chrono::microseconds(100), [&] { return g_events != seen || !g_running; });
          if (g_events != seen) hot = 3;
          seen = g_events;
        } else {  // until one of our events (or 1, 2, then every 4 ms: something
                  // else released it, which no device log since b3 has seen)
          if (g_renderer) g_renderer->Flush();  // (nothing more to draw for now)
          std::unique_lock<std::mutex> l(g_eventMu);
          g_eventCv.wait_for(l, std::chrono::milliseconds(1 << std::min(quiet, 2)), [&] { return g_events != seen || !g_running; });
          if (g_events != seen) {
            hot = 3;
          } else {
            quiet++;
            g_timedChecks[kCheckGpuMemory].fetch_add(1, std::memory_order_relaxed);
          }
          seen = g_events;
        }
      }
      if (waitT0) gpu::g_phaseNs[gpu::kPhaseWaitGpu].fetch_add(gpu::PhaseNow() - waitT0, std::memory_order_relaxed);
      if (startT)
        RecordWait((info & 0x10) ? (poll & ~3u) : (0x80000000u | poll), info, ref, mask, startV, startT, gpu::PhaseNow());
      if (op == 0x45 && matched) {
        if (info & 0x100)
          GpuStore(d[4], d[5]);
        else
          WriteRegister(d[4], d[5]);
      }
      return;
    }
    case 0x21: {  // REG_RMW
      take(3);
      uint32_t reg = d[0] & 0x1FFF;
      uint32_t andM = (d[0] & 0x80000000) ? Reg(d[1] & 0x1FFF) : d[1];
      uint32_t orM = (d[0] & 0x40000000) ? Reg(d[2] & 0x1FFF) : d[2];
      WriteRegister(reg, (Reg(reg) & andM) | orM);
      return;
    }
    case 0x3E: {  // REG_TO_MEM
      take(2);
      GpuStore(d[1], Reg(d[0] & 0x1FFF));
      return;
    }
    case 0x58: {  // EVENT_WRITE_SHD: the fence lands when the GPU gets there
      take(3);
      uint32_t v = (d[0] & 0x80000000) ? (uint32_t)g_swaps.load() : d[2];
      uint32_t addr = d[1];
      SignalStores(addr, {v});
      if (GpuTrace() && traced < 4000) PS_LOG("gpu", "EVENT_WRITE_SHD init %08X addr %08X value %08X", d[0], d[1], v);
      return;
    }
    case 0x59: {  // EVENT_WRITE_CFL: cache flush done, writes a value like EVENT_WRITE_SHD
      take(3);
      GpuStore(d[1], d[2]);
      return;
    }
    case 0x5A: {  // EVENT_WRITE_EXT: screen extents of the draws since the last one
      // 6 x u16 in 8-pixel units: min x, max x, min y, max y, min z, max z.
      // D3D reads them back to pick which predicated-tiling strips each draw
      // goes into. Without them every draw is put in the first strip only, so
      // the lower strips of a tiled frame come out nearly empty. We don't track
      // real extents: report the whole 8192x8192 range, so every draw goes into
      // every strip (scissor keeps the result right).
      take(2);
      uint16_t ext[6] = {0, 8192 >> 3, 0, 8192 >> 3, 0, 1};
      uint32_t a = Phys(d[1] & ~3u);
      for (int i = 0; i < 6; i++) St16(a + i * 2, ext[i]);
      return;
    }
    case 0x5B: {  // EVENT_WRITE_ZPD: the counts of an occlusion query
      take(1);
      // The low two bits are the endian mode. With no address set (only those
      // bits), the hardware would write to physical page 0, which no title owns:
      // skip it rather than overwrite the bottom of the title's heap.
      // A block is 8 little-endian dwords (D3D swaps them itself): Total, ZFail,
      // ZPass, StencilFail, each as an A/B pair that D3D adds up. The hardware
      // writes its running counters; D3D takes a query's end block minus its
      // begin block, which it keeps 32 bytes after the end block. Here the begin
      // block is zeros and the end block has the samples counted between them.
      // Until the end block lands D3D finds the 0xFFFFFEED it put in ZPass and
      // waits. In a tiled view the command processor writes those too
      // (MEM_WRITE), so the block has to land after them, in order: looked for
      // here instead, they were often not there yet, and the query came back
      // empty (the sun's glare flickered, 0.1.0-2).
      uint32_t a = Reg(RB_SAMPLE_COUNT_ADDR) & ~3u;
      if (!(a & 0x1FFFFFFFu)) return;
      gpu::Renderer* r = g_renderer;
      a = Phys(a);
      static int logged = 0;
      if (a & 32) {
        memset(Host(a), 0, 32);
        if (r) r->BeginSampleCount();
        return;
      }
      std::function<uint32_t()> count = [] { return 1000u; };
      if (r) count = r->EndSampleCount();
      const bool log = logged < 12;
      if (log) logged++;
      auto store = [a, log, count = std::move(count)] {
        const uint32_t n = count();
        const uint32_t block[8] = {n, 0, 0, 0, n, 0, 0, 0};
        memcpy(Host(a), block, sizeof block);
        if (log) PS_LOG("gpu", "occlusion query at %08X: %u samples", a, n);
        NoteGpuEvent();
      };
      if (r) r->Signal(std::move(store));
      else store();
      return;
    }
    case 0x27: {  // IM_LOAD: shader microcode from memory
      take(2);
      LoadShader(d[0] & 3, Phys(d[0] & ~3u), d[1] & 0xFFFF);
      return;
    }
    case 0x2B: {  // IM_LOAD_IMMEDIATE: shader microcode inline
      uint32_t type = rd.Read(), startSize = rd.Read();
      uint32_t n = startSize & 0xFFFF;
      if (!rd.ring || rd.pos + n <= rd.dwords) {
        LoadShader(type, rd.base + rd.pos * 4, n);
      } else {  // wraps around the ring end
        std::vector<uint32_t> tmp(n);
        Reader copy = rd;
        for (uint32_t i = 0; i < n; i++) tmp[i] = copy.Read();
        SetShader(g_shaders[type & 1], gpu::ShaderStage(type & 1), tmp.data(), n);
      }
      rd.Skip(count - 2);
      return;
    }
    case 0x2D: {  // SET_CONSTANT: type in bits 16-23, index in bits 0-10
      if (count < 1) return;
      uint32_t ot = rd.Read();
      static const uint32_t bases[5] = {0x4000, 0x4800, 0x4900, 0x4908, 0x2000};
      uint32_t type = (ot >> 16) & 0xFF, index = (ot & 0x7FF) + (type < 5 ? bases[type] : 0);
      WriteRegistersFrom(rd, index, count - 1);
      return;
    }
    case 0x55:    // SET_CONSTANT2
    case 0x56: {  // SET_SHADER_CONSTANTS
      if (count < 1) return;
      uint32_t index = rd.Read() & 0xFFFF;
      WriteRegistersFrom(rd, index, count - 1);
      return;
    }
    case 0x2F: {  // LOAD_ALU_CONSTANT: constants from memory
      take(3);
      static const uint32_t bases[5] = {0x4000, 0x4800, 0x4900, 0x4908, 0x2000};
      uint32_t addr = Phys(d[0] & 0x3FFFFFFF), type = (d[1] >> 16) & 0xFF;
      uint32_t index = (d[1] & 0x7FF) + (type < 5 ? bases[type] : 0), n = d[2] & 0xFFF;
      WriteRegisterRunBE(index, n, reinterpret_cast<const uint32_t*>(Host(addr)));
      return;
    }
    case 0x22:    // DRAW_INDX: viz query, initiator, [index base, index size]
    case 0x36: {  // DRAW_INDX_2: initiator, [immediate indices]
      gpu::DrawCall dc;
      std::vector<uint32_t> imm;
      uint32_t used = 0;
      if (op == 0x22) {
        rd.Read();
        dc.initiator = rd.Read();
        used = 2;
        if (((dc.initiator >> 6) & 3) == 0 && count >= 4) {
          dc.indexBase = rd.Read();
          uint32_t size = rd.Read();
          dc.indexEndian = size >> 30;
          used = 4;
        }
      } else {
        dc.initiator = rd.Read();
        used = 1;
        for (; used < count; used++) imm.push_back(rd.Read());
        dc.immediate = imm.data();
        dc.immediateDwords = uint32_t(imm.size());
      }
      if (count > used) rd.Skip(count - used);
      if (g_drawHooks) {
        gpu::PhaseTimer hooks(gpu::kPhaseHooks);
        if (g_drawDiagnostics) {
          g_movieProbe.Draw();
          if ((g_regs[gpu::RB_MODECONTROL] & 7) != 6) CountDraw();
        }
        TexProbe(dc.initiator);
        DrawLog(dc);
        FirstUse(dc);
        TexWatchDraw();
        TexChange();
        TexDiffDraw();
        StaleRecord(dc);
      }
      if (g_renderer) {
        dc.regs = &g_regs;
        dc.vs = &g_shaders[0];
        dc.ps = &g_shaders[1];
        g_renderer->Draw(dc);
      }
      return;
    }
    case 0x50:  // SET_BIN_MASK (hi, lo)
      take(2);
      g_binMask = ((uint64_t)d[0] << 32) | d[1];
      return;
    case 0x51:  // SET_BIN_SELECT (hi, lo)
      take(2);
      g_binSelect = ((uint64_t)d[0] << 32) | d[1];
      return;
    case 0x60: take(1); g_binMask = (g_binMask & ~0xFFFFFFFFull) | d[0]; return;          // SET_BIN_MASK_LO
    case 0x61: take(1); g_binMask = (g_binMask & 0xFFFFFFFFull) | ((uint64_t)d[0] << 32); return;  // _HI
    case 0x62: take(1); g_binSelect = (g_binSelect & ~0xFFFFFFFFull) | d[0]; return;      // SET_BIN_SELECT_LO
    case 0x63: take(1); g_binSelect = (g_binSelect & 0xFFFFFFFFull) | ((uint64_t)d[0] << 32); return;  // _HI
    case 0x54: {  // INTERRUPT: raised when the command processor gets here, as on the console
      // and in Xenia. (Raised once the Metal GPU had drained, b6-b12, each of D3D's 3-5 GPU
      // callbacks a frame drained it: the GPU idled, iOS lowered its clock, 30 -> 20 fps.)
      take(1);
      QueueInterrupt(d[0] & 0x3F);
      return;
    }
    case 0x64: {  // XE_SWAP (written by VdSwap)
      take(11);
      uint64_t n = ++g_swaps;
      rt::LatMark('S');
      static const int slowMs = getenv("PS_GPU_SWAP_MS") ? atoi(getenv("PS_GPU_SWAP_MS")) : 0;
      if (slowMs > 0) {  // desktop experiments: a GPU this slow per frame
        static auto last = std::chrono::steady_clock::now();
        auto due = last + std::chrono::milliseconds(slowMs);
        if (std::chrono::steady_clock::now() < due) std::this_thread::sleep_until(due);
        last = std::chrono::steady_clock::now();
      }
      if (g_drawHooks) {
        StaleCheck();
        TexWatchSwap();
        TexDiffSwap();
        if (g_drawDiagnostics) g_movieProbe.Swap();
      }
      if (g_renderer) {
        gpu::SwapInfo si;
        si.frontbuffer = d[1];
        si.width = d[2];
        si.height = d[3];
        memcpy(si.fetch.d, &d[4], 24);
        si.frame = n;
        si.vblanks = g_swapInterval;
        si.seconds = 1.0 / g_fps.load();
        si.fill = d[10] == kSwapFillMagic;
        si.inputAge = InputAge(n);
        g_renderer->Swap(si);
      }
      if (g_capture) {
        fclose(g_capture);
        g_capture = nullptr;
        PS_LOG("gpu", "captured frame %llu to gpu_capture.txt", (unsigned long long)g_captureFrame);
      }
      CaptureBegin(n + 1);
      if (g_frameHook) g_frameHook(Phys(d[1]), d[2], d[3]);
      // The frame went to the screen as soon as it was complete; now the wait
      // for the frame rate's next slot, before the commands of the next frame
      // (which the game, waiting for this swap, starts on afterwards). Waiting
      // before presenting (to b2) held every finished frame for the rest of
      // its slot: up to a frame of input lag, and the game paced the same.
      PaceSwap();
      rt::LatMark('R');
      GpuHoldWhilePaused(false, DrainRenderer);  // (after a frame: its GPU work finishes first)
      if (n == 1 || n % 300 == 0) PS_LOG("gpu", "swap %llu (frontbuffer %08X %ux%u)", (unsigned long long)n, d[1], d[2], d[3]);
      return;
    }
    default: rd.Skip(count); return;  // state, draws, constants: not executed yet
  }
}

void Execute(Reader& rd, uint32_t endPos, int depth) {
  if (depth > 4) return;
  while (rd.pos != endPos && g_running) {
    if (g_flushWanted.load(std::memory_order_relaxed)) {
      g_flushWanted = false;
      if (g_renderer) g_renderer->Flush();
    }
    ExecutePacket(rd, depth);
  }
}

void CommandThread() {
  AdoptCurrentHostThread("gpu");
  // The game writes the ring's write pointer with a plain store: checked every
  // 250 us, or every 1 ms once nothing has come for 100 ms (long loads;
  // in play the ring is never that quiet, so frames see no extra delay).
  auto lastWork = std::chrono::steady_clock::now();
  bool wasEmpty = false;
  uint32_t coresFor = ~0u;  // the frame rate and e-core limit the thread's cores were last chosen for
  while (g_running) {
    std::unique_lock<std::mutex> l(*g_ringMu);
    uint32_t wptr = g_ringDwords ? Reg(CP_RB_WPTR) % g_ringDwords : 0;
    if (!g_ringBase || wptr == g_rptr) {
      l.unlock();
      // (empty twice running: the game isn't just behind with the next batch)
      if (g_renderer && (wasEmpty || g_flushWanted.exchange(false))) g_renderer->Flush();
      wasEmpty = true;
      if (g_renderer) g_renderer->Idle();
      GpuHoldWhilePaused(true, DrainRenderer);
      bool quiet = std::chrono::steady_clock::now() - lastWork > std::chrono::milliseconds(100);
      std::this_thread::sleep_for(std::chrono::microseconds(quiet ? 1000 : 250));
      continue;
    }
    lastWork = std::chrono::steady_clock::now();
    wasEmpty = false;
    // At the Performance tab's frame rate and below (GpuSetEfficientUpTo: 30, 48 or 60;
    // 0 never) the efficiency cores do this thread's work (~4.5 ms of a 25 ms frame
    // on a performance core, ~2.5-3 times that there: it fits a 16.7 ms frame too,
    // for much less power); above it, it keeps the scheduling it started with.
    if (const uint32_t fps = g_fps.load(std::memory_order_relaxed), upTo = g_efficientUpTo.load(std::memory_order_relaxed);
        (fps | upTo << 16) != coresFor) {
      coresFor = fps | upTo << 16;
      const bool efficient = upTo && fps <= upTo;
      SetHostEfficientWhile(efficient);
      PS_LOG("gpu", "command thread %s (%u fps; e-cores at %u fps and below)",
             efficient ? "on the efficiency cores" : "as it started", fps, upTo);
    }
    static int logged = 0;
    if (GpuTrace() && logged++ < 20) PS_LOG("gpu", "ring rptr %u -> wptr %u", g_rptr, wptr);
    Reader rd{g_ringBase, g_ringDwords, g_rptr, true};
    gpu::PhaseTimer busy(gpu::kPhaseBusy);
    while (rd.pos != wptr && g_running) {
      GpuHoldWhilePaused(false, DrainRenderer);
      ExecutePacket(rd, 0);
    }
    g_rptr = rd.pos;
    SetReg(CP_RB_RPTR, g_rptr);
    if (g_rptrWriteback) St32(g_rptrWriteback, g_rptr);
  }
  ServiceThreadDone();
}

// Vblank count, for pacing swaps: the game's frame-counted logic (menus,
// legal screens, timeouts) expects the 30 fps it ran at on the console.
std::mutex g_vblankMu;
std::condition_variable g_vblankCv;
uint64_t g_vblanks = 0, g_lastSwapVblank = 0;


// The screen's refreshes (iOS: from the display link), in steady_clock seconds.
std::atomic<double> g_dispVsync{0}, g_dispRefresh{0};

double SteadySeconds(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double>(t.time_since_epoch()).count();
}

// Nudges a tick time toward the nearest screen refresh, by at most 0.5 ms a
// tick: the guest's 60 Hz (and the slots of 48 fps and up) settle onto the screen's
// refreshes within a few frames and stay there, without a jump.
std::chrono::steady_clock::time_point InStepWithDisplay(std::chrono::steady_clock::time_point t) {
  double vs = g_dispVsync.load(), r = g_dispRefresh.load();
  if (vs <= 0 || r < 0.002 || r > 0.05) return t;
  double ts = SteadySeconds(t);
  if (std::abs(ts - vs) > 2.0) return t;  // (stale: the display link stopped)
  double err = vs + std::round((ts - vs) / r) * r - ts;
  err = std::clamp(err, -0.0005, 0.0005);
  return t + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(err));
}

void VblankThread() {
  AdoptCurrentHostThread("vblank");
  auto next = std::chrono::steady_clock::now();
  while (g_running) {
    next += std::chrono::microseconds(16667);
    next = InStepWithDisplay(next);
    if (StopWaitUntil(next)) break;
    if (VblankHoldWhilePaused()) {  // none while paused; then on from now, no burst
      next = std::chrono::steady_clock::now();
      continue;
    }
    {
      std::lock_guard<std::mutex> l(g_vblankMu);
      g_vblanks++;
    }
    g_vblankCv.notify_all();
    CallInterrupt(0, 2);
    g_lastVblankNs = gpu::PhaseNow();
    NoteGpuEvent();
  }
  ServiceThreadDone();
}

// Whether swaps at this rate go by the guest's vblanks, not the clock (PS_VBLANK_SWAP: 60 too, as to 0.1.1).
bool SwapsByVblank(uint32_t fps) {
  static const bool old = getenv("PS_VBLANK_SWAP") != nullptr;
  return fps == 30 || (old && fps == 60);
}

// Holds a swap until its time has come.
void PaceSwap() {
  gpu::PhaseTimer pace(gpu::kPhasePace);
  uint32_t fps = g_fps;
  if (!SwapsByVblank(fps)) {
    using clock = std::chrono::steady_clock;
    static clock::time_point next{};
    auto period = std::chrono::nanoseconds(1000000000 / fps);
    auto now = clock::now();
    if (next.time_since_epoch().count() == 0 || now > next + 4 * period) next = now;  // first, or after a stall: from now
    // At 60 a frame makes up for its own lateness, but a refresh that was missed stays missed: caught up on,
    // it would leave one more finished frame waiting for the screen from then on, which is input lag.
    if (fps == 60)
      while (now - next > period / 2) next += period;
    if (next > now) StopWaitUntil(next);
    next = InStepWithDisplay(next + period);
    std::lock_guard<std::mutex> l(g_vblankMu);
    g_lastSwapVblank = g_vblanks;
    return;
  }
  uint32_t interval = 60 / fps;
  std::unique_lock<std::mutex> l(g_vblankMu);
  if (interval) {
    // After a long stall, don't rush to catch up.
    if (g_vblanks > g_lastSwapVblank + 4 * interval) g_lastSwapVblank = g_vblanks - interval;
    g_vblankCv.wait_for(l, std::chrono::milliseconds(200),
                        [&] { return g_vblanks >= g_lastSwapVblank + interval || !g_running; });
  }
  g_lastSwapVblank = g_vblanks;
}
}  // namespace

bool WaitGpuEvent(const std::function<bool()>& done, std::chrono::milliseconds most, uint32_t addr,
                  const std::function<bool(uint32_t)>& reached) {
  std::unique_lock<std::mutex> l(g_eventMu);
  if (done()) return true;
  EventWaiter w;
  w.done = &done;
  if (reached) w.addr = Phys(addr & ~3u), w.reached = &reached;
  g_eventWaiters.push_back(&w);
  // (SignalStores marks a store held, then looks for a waiter; here it's the
  // other way round: one of the two sees the other)
  if (reached && HeldReaches(w.addr, reached)) g_flushWanted = true;
  w.cv.wait_for(l, most, [&] { return w.told || !g_running; });
  std::erase(g_eventWaiters, &w);
  return w.told;
}

void GpuFlushWanted() { g_flushWanted = true; }

void GpuInit() {
  Commit(kRegBase, kRegCount * 4);
  SetReg(0x1951, 1);  // D1MODE_VBLANK_STATUS: the vblank handler only runs when set
  Commit(0x7FEA0000, 0x10000);  // XMA decoder registers (read with lwbrx; zero = idle)
  g_running = true;
  std::thread(CommandThread).detach();
  std::thread(VblankThread).detach();
  std::thread(InterruptThread).detach();
}
void GpuShutdown() {
  g_running = false;
  g_vblankCv.notify_all();
  g_irqCv.notify_all();
  std::lock_guard<std::mutex> l(g_eventMu);
  g_eventCv.notify_all();
  for (EventWaiter* w : g_eventWaiters) w->cv.notify_one();
}

void GpuReset() {
  g_ringMu = new std::mutex;  // the old ones may be held by a stopped thread
  g_intMu = new std::mutex;
  g_ringBase = g_ringDwords = g_rptr = g_rptrWriteback = 0;
  g_intCallback = g_intData = 0;
  {
    std::lock_guard<std::mutex> l(g_irqMu);
    g_irqs.clear();
  }
  {
    std::lock_guard<std::mutex> l(g_pendingMu);
    g_pendingStores.clear();
  }
  {
    std::lock_guard<std::mutex> l(g_eventMu);
    g_eventWaiters.clear();
  }
  g_flushWanted = false;
  g_swaps = 0;
  g_vdSwaps = 0;
  g_lastInputNs = 0;
  g_regs = gpu::RegisterFile{};
  g_renderer = nullptr;
  g_binMask = g_binSelect = ~0ull;
  {
    std::lock_guard<std::mutex> l(g_vblankMu);
    g_vblanks = g_lastSwapVblank = 0;
  }
  g_swapInterval = 2;
}
void GpuSetFrameHook(GpuFrameHook hook) { g_frameHook = std::move(hook); }
void GpuSetRenderer(gpu::Renderer* r) { g_renderer = r; }
void GpuSetSwapInterval(uint32_t vblanks) { g_swapInterval = vblanks; }
void GpuSetFrameRate(uint32_t fps) {
  fps = fps == 48 || fps == 60 || fps == 80 || fps == 120 ? fps : 30;
  if (g_fps.exchange(fps) != fps) PS_LOG("gpu", "frame rate: %u fps", fps);
}
uint32_t GpuFrameRate() { return g_fps; }
void GpuSetEfficientUpTo(uint32_t fps) { g_efficientUpTo = fps; }
void GpuSetDisplayVsync(double steadySeconds, double refresh) {
  g_dispRefresh = refresh;
  g_dispVsync = steadySeconds;
}
void GpuNoteInputRead() {
  g_lastInputNs = std::chrono::steady_clock::now().time_since_epoch().count();
}
void GpuMovieOpened(const std::string& name) {
  if (g_drawDiagnostics) g_movieProbe.Opened(name);
}
uint64_t GpuSwapCount() { return g_swaps; }

std::vector<std::string> GpuWaitReport(uint64_t frames) {
  std::vector<WaitStat> w;
  {
    std::lock_guard<std::mutex> l(g_waitStatMu);
    w.swap(g_waitStats);
  }
  std::sort(w.begin(), w.end(), [](const WaitStat& a, const WaitStat& b) { return a.ns > b.ns; });
  std::vector<std::string> out;
  if (!frames) return out;
  static const char* kFn[] = {"never", "<", "<=", "==", "!=", ">=", ">", "always"};
  double f = double(frames);
  auto lat = [](const WaitStat& s, int i) { return s.by[i] ? s.latNs[i] / 1e6 / double(s.by[i]) : 0.0; };
  for (size_t i = 0; i < w.size() && i < 4; i++) {
    const WaitStat& s = w[i];
    char line[400];
    snprintf(line, sizeof line,
             "%s %08X (value & %08X %s %08X; was %08X): %.2f a frame, %.1f ms; released after a fence landed %.2f "
             "(%.2f ms later), an interrupt %.2f (%.2f ms), a vblank %.2f (%.2f ms), none of ours %.2f",
             (s.key & 0x80000000u) ? "register" : "memory", s.key & 0x7FFFFFFFu, s.mask, kFn[s.fn], s.ref, s.lastStart,
             s.count / f, s.ns / 1e6 / f, s.by[0] / f, lat(s, 0), s.by[1] / f, lat(s, 1), s.by[2] / f, lat(s, 2),
             s.by[3] / f);
    out.push_back(line);
  }
  return out;
}

}  // namespace rt

// ------------------------------------------------------------------ Vd imports

namespace {
void WriteVideoMode(uint32_t m) {
  memset(Host(m), 0, 0x30);
  St32(m + 0, 1280);
  St32(m + 4, 720);
  St32(m + 8, 0);
  St32(m + 12, 1);
  St32(m + 16, 1);
  float hz = 60.f;
  uint32_t bits;
  memcpy(&bits, &hz, 4);
  St32(m + 20, bits);
  St32(m + 24, 1);
  St32(m + 28, 0x4A);
  St32(m + 32, 0x01);
}
}  // namespace

GUEST_IMPORT(VdInitializeRingBuffer) {
  std::lock_guard<std::mutex> l(*g_ringMu);
  g_ringBase = Phys(ARG(3));
  g_ringDwords = (1u << (ARG(4) + 3)) / 4;
  g_rptr = 0;
  SetReg(CP_RB_WPTR, 0);
  SetReg(CP_RB_RPTR, 0);
  if (g_rptrWriteback) St32(g_rptrWriteback, 0);
  PS_LOG("gpu", "ring buffer %08X, %u dwords", g_ringBase, g_ringDwords);
}
GUEST_IMPORT(VdEnableRingBufferRPtrWriteBack) {
  std::lock_guard<std::mutex> l(*g_ringMu);
  g_rptrWriteback = Phys(ARG(3));
  St32(g_rptrWriteback, g_rptr);
  PS_LOG("gpu", "rptr writeback %08X (block log2 %u)", g_rptrWriteback, ARG(4));
}
GUEST_IMPORT(VdSetGraphicsInterruptCallback) {
  std::lock_guard<std::mutex> l(*g_intMu);
  g_intCallback = ARG(3);
  g_intData = ARG(4);
  PS_LOG("gpu", "interrupt callback %08X data %08X", ARG(3), ARG(4));
}
GUEST_IMPORT(VdInitializeEngines) { RT_RETURN(1); }
GUEST_IMPORT(VdShutdownEngines) {}
GUEST_IMPORT(VdGetSystemCommandBuffer) {
  St32(ARG(3), 0xBEEF0000);
  St32(ARG(4), 0xBEEF0001);
}
GUEST_IMPORT(VdQuerySystemCommandBuffer) { RT_RETURN(0); }
GUEST_IMPORT(VdSetSystemCommandBuffer) {}
GUEST_IMPORT(VdSetSystemCommandBufferGpuIdentifierAddress) {}
GUEST_IMPORT(VdQueryVideoMode) { WriteVideoMode(ARG(3)); }
GUEST_IMPORT(VdQueryVideoFlags) { RT_RETURN(3); }  // widescreen | hi-def
GUEST_IMPORT(VdGetCurrentDisplayGamma) {
  St32(ARG(3), 1);
  float g = 2.22222233f;
  uint32_t bits;
  memcpy(&bits, &g, 4);
  St32(ARG(4), bits);
}
GUEST_IMPORT(VdGetCurrentDisplayInformation) {
  uint32_t p = ARG(3);
  memset(Host(p), 0, 0x58);
  St16(p + 0, 1280);
  St16(p + 2, 720);
  St32(p + 0x10, 1280);  // scaler source rect right
  St32(p + 0x14, 720);   // bottom
  St32(p + 0x18, 1280);  // scaled output
  St32(p + 0x1C, 720);
  St16(p + 0x50, 1280);
  St16(p + 0x52, 720);
}
GUEST_IMPORT(VdPersistDisplay) {
  if (ARG(4)) St32(ARG(4), 0);
  RT_RETURN(0);
}
GUEST_IMPORT(VdIsHSIOTrainingSucceeded) { RT_RETURN(1); }
GUEST_IMPORT(VdRetrainEDRAM) { RT_RETURN(0); }
GUEST_IMPORT(VdRetrainEDRAMWorker) { RT_RETURN(0); }
GUEST_IMPORT(VdEnableDisableClockGating) {}
GUEST_IMPORT(VdSetDisplayMode) { RT_RETURN(0); }
GUEST_IMPORT(VdCallGraphicsNotificationRoutines) { RT_RETURN(0); }
GUEST_IMPORT(VdInitializeScalerCommandBuffer) {
  // (srcXY, srcWH, scaledXY, scaledWH, frontbufferWH, vFilterType, vFilter*, hFilterType,
  //  hFilter*, unk, dest*, destCount) - arguments 9..12 are on the stack
  auto stackArg = [&](int i) { return Ld32(ctx.r1.u32 + 0x54 + (i - 8) * 8); };
  uint32_t dest = stackArg(10), n = stackArg(11);
  for (uint32_t i = 0; i < n; i++) St32(dest + i * 4, 0x80000000);  // type-2 NOPs
  RT_RETURN(n);
}
GUEST_IMPORT(VdSwap) {
  // (buffer*, fetchConstant*, unk, unk, unk, frontbuffer*, format*, colorSpace*, width*, height*)
  uint32_t buf = ARG(3);
  rt::LatMark('V');
  g_vdSwapInput[(g_vdSwaps + 1) % 16] = g_lastInputNs.load();
  g_vdSwaps++;
  uint32_t front = ARG(8) ? Ld32(ARG(8)) : 0;
  uint32_t wPtr = Ld32(ctx.r1.u32 + 0x54), hPtr = Ld32(ctx.r1.u32 + 0x5C);
  uint32_t w = wPtr ? Ld32(wPtr) : 1280, hgt = hPtr ? Ld32(hPtr) : 720;
  St32(buf + 0, (3u << 30) | ((63u - 1) << 16) | (0x64u << 8));
  St32(buf + 4, 0x53574150);  // 'SWAP'
  St32(buf + 8, front & 0x1FFFFFFF);
  St32(buf + 12, w);
  St32(buf + 16, hgt);
  uint32_t fetch = ARG(4);
  for (int i = 0; i < 6; i++) St32(buf + 20 + i * 4, fetch ? Ld32(fetch + i * 4) : 0);
  for (int i = 11; i < 64; i++) St32(buf + i * 4, 0x80000000);
  if (AspectFrameDone()) St32(buf + 44, kSwapFillMagic);  // (payload word 10: the presenter stretches this frame)
}

// D3D's Swap. The game presents with interval ONE, so each swap waits for a guest
// vblank, and those come at 60 Hz: a 120 fps limit gave 60 (to 0.1.0-6), 48 fps swaps
// had to come at 60 Hz steps, and at 60 (to 0.1.1) a frame a little late held the next
// one up to a whole vblank. At 48 and up PaceSwap alone sets the pace:
// the swap is made with the immediate interval, and with its threshold (how much of
// a refresh may have passed, %: bits 23-29) at 100, or it would still wait
// (sub_82947BE8). Both are the game's own again after it. 30 goes by the vblanks.
PPC_FUNC_IMPL(__imp__sub_82947D98);
PPC_FUNC(sub_82947D98) {
  if (rt::SwapsByVblank(rt::GpuFrameRate())) {
    __imp__sub_82947D98(ctx, base);
    return;
  }
  const uint32_t interval = ctx.r3.u32 + 13596, threshold = ctx.r3.u32 + 11852;
  const uint32_t intervalWas = rt::Ld32(interval), thresholdWas = rt::Ld32(threshold);
  rt::St32(interval, 0x80000000u);
  rt::St32(threshold, (thresholdWas & ~(0x7Fu << 23)) | (100u << 23));
  __imp__sub_82947D98(ctx, base);
  rt::St32(interval, intervalWas);
  rt::St32(threshold, thresholdWas);
}
