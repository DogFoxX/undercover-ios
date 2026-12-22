#include "watch.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>

#include "../core/log.h"
#include "rt.h"

#if defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>
#define PS_WATCH 1
#else
#define PS_WATCH 0
#endif

namespace rt {
namespace {

constexpr uint32_t kPhysSize = 0x20000000u;
constexpr uint32_t kViews[] = {0xA0000000u, 0xC0000000u, 0xE0000000u};

std::atomic<bool> g_on{false};
bool g_tried = false;
uint32_t g_shift = 14;  // host page: 16 KiB on iOS
uint32_t g_pages = 0;
std::atomic<uint8_t>* g_prot = nullptr;   // per page: read-only now
std::atomic<uint64_t>* g_last = nullptr;  // per page: write sequence when it was last opened
std::atomic<uint64_t> g_seq{1};
std::atomic<uint64_t> g_faults{0}, g_hostWrites{0}, g_protects{0}, g_protNow{0};
// Pages change state under this (the protector and the fault handler); no
// one holding it touches guest memory, so a fault never waits on itself.
std::atomic_flag g_lock = ATOMIC_FLAG_INIT;

struct Spin {
  Spin() {
    while (g_lock.test_and_set(std::memory_order_acquire)) {
    }
  }
  ~Spin() { g_lock.clear(std::memory_order_release); }
};

#if PS_WATCH
bool SetPages(uint32_t first, uint32_t count, bool readOnly) {
  size_t off = size_t(first) << g_shift, len = size_t(count) << g_shift;
  for (uint32_t v : kViews)
    if (mprotect(g_base + v + off, len, readOnly ? PROT_READ : PROT_READ | PROT_WRITE) != 0) return false;
  return true;
}
#endif

bool Start() {
  if (g_on.load(std::memory_order_acquire)) return true;
  if (g_tried) return false;
  g_tried = true;
#if PS_WATCH
  if (!g_base) return false;
  long pg = sysconf(_SC_PAGESIZE);
  if (pg <= 0 || (pg & (pg - 1))) return false;
  g_shift = uint32_t(__builtin_ctzl(uint64_t(pg)));
  g_pages = kPhysSize >> g_shift;
  g_prot = new std::atomic<uint8_t>[g_pages];
  g_last = new std::atomic<uint64_t>[g_pages];
  for (uint32_t i = 0; i < g_pages; i++) {
    g_prot[i].store(0, std::memory_order_relaxed);
    g_last[i].store(0, std::memory_order_relaxed);
  }
  g_on.store(true, std::memory_order_release);
  PS_LOG("watch", "write watch on: %u pages of %ld KiB over physical memory", g_pages, pg / 1024);
  return true;
#else
  return false;
#endif
}

// Opens page p (fault handler and host writes; the lock is held).
void Open(uint32_t p) {
#if PS_WATCH
  if (g_prot[p].load(std::memory_order_relaxed)) {
    SetPages(p, 1, false);
    g_prot[p].store(0, std::memory_order_relaxed);
    g_protNow.fetch_sub(1, std::memory_order_relaxed);
  }
  g_last[p].store(g_seq.fetch_add(1, std::memory_order_acq_rel) + 1, std::memory_order_release);
#else
  (void)p;
#endif
}

}  // namespace

bool WatchAvailable() { return g_on.load(std::memory_order_acquire); }

uint64_t WatchSeq() { return g_seq.load(std::memory_order_acquire); }

bool WatchProtect(uint32_t phys, uint32_t bytes) {
#if PS_WATCH
  if (!bytes || !Start()) return false;
  phys &= kPhysSize - 1;
  uint64_t end = std::min<uint64_t>(uint64_t(phys) + bytes, kPhysSize);
  uint32_t first = phys >> g_shift, last = uint32_t((end - 1) >> g_shift);
  Spin s;
  uint32_t run = 0, runStart = 0;
  bool ok = true;
  auto flush = [&] {
    if (!run) return;
    if (SetPages(runStart, run, true)) {
      for (uint32_t i = runStart; i < runStart + run; i++) g_prot[i].store(1, std::memory_order_relaxed);
      g_protects.fetch_add(run, std::memory_order_relaxed);
      g_protNow.fetch_add(run, std::memory_order_relaxed);
    } else {
      ok = false;
      SetPages(runStart, run, false);
    }
    run = 0;
  };
  for (uint32_t p = first; p <= last; p++) {
    if (g_prot[p].load(std::memory_order_relaxed)) {
      flush();
      continue;
    }
    if (!run) runStart = p;
    run++;
  }
  flush();
  if (!ok) {
    static int said = 0;
    if (said++ < 3) PS_LOG("watch", "could not protect physical %08X+%X: hashing it instead", phys, bytes);
  }
  return ok;
#else
  (void)phys;
  (void)bytes;
  return false;
#endif
}

bool WatchUnchanged(uint32_t phys, uint32_t bytes, uint64_t seq) {
  if (!seq || !bytes || !g_on.load(std::memory_order_acquire)) return false;
  phys &= kPhysSize - 1;
  uint64_t end = std::min<uint64_t>(uint64_t(phys) + bytes, kPhysSize);
  uint32_t first = phys >> g_shift, last = uint32_t((end - 1) >> g_shift);
  for (uint32_t p = first; p <= last; p++)
    if (!g_prot[p].load(std::memory_order_acquire) || g_last[p].load(std::memory_order_acquire) > seq) return false;
  return true;
}

void WatchHostWrite(uint32_t guestAddr, uint32_t bytes) {
  if (!bytes || !g_on.load(std::memory_order_acquire) || guestAddr < 0xA0000000u) return;
  uint32_t phys = guestAddr & (kPhysSize - 1);
  uint64_t end = std::min<uint64_t>(uint64_t(phys) + bytes, kPhysSize);
  uint32_t first = phys >> g_shift, last = uint32_t((end - 1) >> g_shift);
  Spin s;
  for (uint32_t p = first; p <= last; p++) Open(p);
  g_hostWrites.fetch_add(1, std::memory_order_relaxed);
}

bool WatchFault(uintptr_t hostAddr) {
  if (!g_on.load(std::memory_order_acquire) || !g_base) return false;
  uintptr_t lo = uintptr_t(g_base) + kViews[0], hi = uintptr_t(g_base) + 0x100000000ull;
  bool ours = false;
  // (an unaligned store across a page edge may report the address before it)
  for (uintptr_t a : {hostAddr, hostAddr + 15}) {
    if (a < lo || a >= hi) continue;
    ours = true;
    uint32_t p = uint32_t(((a - lo) & (kPhysSize - 1)) >> g_shift);
    Spin s;
    if (g_prot[p].load(std::memory_order_relaxed)) {
      Open(p);
      g_faults.fetch_add(1, std::memory_order_relaxed);
    }
  }
  // Physical memory is always mapped read/write except where the watch made
  // it read-only, so a fault there is the watch's (a page another thread just
  // opened is retried too).
  return ours;
}

void WatchReset() {
  if (!g_on.load(std::memory_order_acquire)) return;
  Spin s;
  for (uint32_t i = 0; i < g_pages; i++) {
#if PS_WATCH
    if (g_prot[i].load(std::memory_order_relaxed) && g_base) SetPages(i, 1, false);
#endif
    g_prot[i].store(0, std::memory_order_relaxed);
  }
  g_protNow.store(0, std::memory_order_relaxed);
  g_seq.fetch_add(1, std::memory_order_acq_rel);
}

WatchCounters WatchCounts() {
  WatchCounters c;
  c.faults = g_faults.load(std::memory_order_relaxed);
  c.hostWrites = g_hostWrites.load(std::memory_order_relaxed);
  c.protects = g_protects.load(std::memory_order_relaxed);
  c.pages = g_protNow.load(std::memory_order_relaxed);
  return c;
}

}  // namespace rt
