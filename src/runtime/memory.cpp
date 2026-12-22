// Guest address space: a single 4 GiB reservation, committed on demand,
// plus first-fit allocators for the guest's memory regions.
#include "rt.h"
#include "watch.h"

#include <map>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif
#endif

namespace rt {

uint8_t* g_base = nullptr;

namespace {
constexpr uint64_t kSpace = 0x100000000ull;

size_t PageSize() {
#ifdef _WIN32
  return 0x1000;
#else
  static size_t p = (size_t)sysconf(_SC_PAGESIZE);
  return p;
#endif
}

struct Heap {
  const char* name;
  uint32_t lo, hi;
  std::map<uint32_t, uint32_t> free;  // addr -> size
  std::map<uint32_t, uint32_t> used;  // addr -> size
  uint64_t inUse = 0, peak = 0;
};

std::mutex g_heapMu;
// Layout (guest addresses):
//   0x20000000-0x3FFFFFFF  runtime-owned (stacks, PCRs, TLS, kernel objects)
//   0x40000000-0x7EFFFFFF  NtAllocateVirtualMemory / pools
//   0x7FC80000             GPU registers (committed by the GPU module)
//   0x82000000-            executable image (to 83840000), then the
//                          function table (8 bytes per code word: to 8451C7A8)
//   0xA0000000-0xBFFFFFFF  MmAllocatePhysicalMemory (512 MiB)
Heap g_heaps[] = {
    {"virtual", 0x40000000u, 0x7F000000u, {}, {}},
    // The first 64 KiB of physical memory is not handed out: on the 360 it
    // belongs to the system, and GPU writes to unset (zero) addresses land there.
    {"physical", 0xA0010000u, 0xC0000000u, {}, {}},
    {"system", 0x20000000u, 0x40000000u, {}, {}},
};

Heap& HeapFor(Region r) { return g_heaps[(int)r]; }

// Physical memory (512 MiB) is visible at three guest addresses, like the
// 360's 64 KiB / 16 MiB / 4 KiB page views. All views share one backing.
constexpr uint32_t kPhysViews[] = {0xA0000000u, 0xC0000000u, 0xE0000000u};
constexpr uint32_t kPhysSize = 0x20000000u;

#ifdef _WIN32
HANDLE g_section = nullptr;
bool ReservePlatform(std::string* err) {
  using VirtualAlloc2Fn = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);
  using MapViewOfFile3Fn = PVOID(WINAPI*)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG,
                                          MEM_EXTENDED_PARAMETER*, ULONG);
  HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
  auto va2 = (VirtualAlloc2Fn)GetProcAddress(kb, "VirtualAlloc2");
  auto map3 = (MapViewOfFile3Fn)GetProcAddress(kb, "MapViewOfFile3");
  if (!va2 || !map3) {
    *err = "Windows 10 1803+ required (placeholder APIs)";
    return false;
  }
  g_base = (uint8_t*)va2(nullptr, nullptr, kSpace, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0);
  if (!g_base) return false;
  HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_COMMIT, 0, kPhysSize, nullptr);
  if (!section) return false;
  g_section = section;
  // Split the placeholder at the view boundaries: [0, A0) [A0..C0) [C0..E0) [E0..4G)
  VirtualFree(g_base, 0xA0000000ull, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
  VirtualFree(g_base + 0xA0000000ull, kPhysSize, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
  VirtualFree(g_base + 0xC0000000ull, kPhysSize, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
  for (uint32_t v : kPhysViews)
    if (!map3(section, nullptr, g_base + v, 0, kPhysSize, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0)) {
      *err = "could not map the physical memory views";
      return false;
    }
  // the low 2.5 GiB become ordinary reserved memory, committed on demand
  if (!va2(nullptr, g_base, 0xA0000000ull, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0)) {
    *err = "could not reserve the guest virtual range";
    return false;
  }
  return true;
}
#else
bool ReservePlatform(std::string* err) {
  void* p = mmap(nullptr, kSpace, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (p == MAP_FAILED) return false;
  g_base = (uint8_t*)p;
  // physical memory: read/write from the start (pages are allocated lazily)
  if (mmap(g_base + kPhysViews[0], kPhysSize, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED | MAP_ANON, -1, 0) ==
      MAP_FAILED) {
    *err = "could not map physical memory";
    return false;
  }
#ifdef __APPLE__
  for (int i = 1; i < 3; i++) {
    vm_address_t target = (vm_address_t)(g_base + kPhysViews[i]);
    vm_prot_t cur, max;
    kern_return_t kr = vm_remap(mach_task_self(), &target, kPhysSize, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                                mach_task_self(), (vm_address_t)(g_base + kPhysViews[0]), FALSE, &cur, &max,
                                VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS) {
      *err = "could not mirror physical memory (vm_remap " + std::to_string(kr) + ")";
      return false;
    }
  }
#endif
  return true;
}
#endif

bool IsPhysical(uint64_t addr) { return addr >= 0xA0000000ull; }
}  // namespace

bool MemoryInit(std::string* err) {
  std::string e;
  if (!ReservePlatform(&e) || !g_base) {
    if (err) *err = e.empty() ? "could not reserve the 4 GiB guest address space" : e;
    RT_LOG("guest memory: setup FAILED: %s", err ? err->c_str() : "");
    return false;
  }
  for (Heap& h : g_heaps) {
    h.free.clear();
    h.used.clear();
    h.inUse = h.peak = 0;
    h.free[h.lo] = h.hi - h.lo;
  }
  RT_LOG("guest memory: reserved 4 GiB at %p (host page %zu), physical mirrored at A0/C0/E0", (void*)g_base,
         PageSize());
  return true;
}

void MemoryShutdown() {
  if (!g_base) return;
  WatchReset();
#ifdef _WIN32
  for (uint32_t v : kPhysViews) UnmapViewOfFile(g_base + v);
  VirtualFree(g_base, 0, MEM_RELEASE);
  if (g_section) CloseHandle(g_section);
  g_section = nullptr;
#else
  munmap(g_base, kSpace);
#endif
  g_base = nullptr;
}

bool Commit(uint32_t addr, uint32_t size) {
  if (!size || IsPhysical(addr)) return true;  // physical views are always backed
  size_t pg = PageSize();
  uint64_t lo = addr & ~(uint64_t)(pg - 1);
  uint64_t hi = ((uint64_t)addr + size + pg - 1) & ~(uint64_t)(pg - 1);
#ifdef _WIN32
  bool ok = VirtualAlloc(g_base + lo, hi - lo, MEM_COMMIT, PAGE_READWRITE) != nullptr;
#else
  bool ok = mprotect(g_base + lo, hi - lo, PROT_READ | PROT_WRITE) == 0;
#endif
  if (!ok) RT_LOG("commit failed: %08X+%X", addr, size);
  return ok;
}

uint32_t Alloc(Region r, uint32_t size, uint32_t align) {
  if (!size) size = 1;
  if (align < 0x1000) align = 0x1000;
  size = (size + 0xFFF) & ~0xFFFu;
  std::lock_guard<std::mutex> l(g_heapMu);
  Heap& h = HeapFor(r);
  for (auto it = h.free.begin(); it != h.free.end(); ++it) {
    uint32_t start = (it->first + align - 1) & ~(align - 1);
    uint64_t end = (uint64_t)start + size;
    if (end > (uint64_t)it->first + it->second) continue;
    uint32_t fAddr = it->first, fSize = it->second;
    h.free.erase(it);
    if (start > fAddr) h.free[fAddr] = start - fAddr;
    if (end < (uint64_t)fAddr + fSize) h.free[(uint32_t)end] = (uint32_t)((uint64_t)fAddr + fSize - end);
    h.used[start] = size;
    h.inUse += size;
    if (h.inUse > h.peak) h.peak = h.inUse;
    Commit(start, size);
    memset(Host(start), 0, size);
    return start;
  }
  RT_LOG("%s heap exhausted (request %X, in use %llu MiB)", h.name, size, (unsigned long long)(h.inUse >> 20));
  return 0;
}

uint32_t AllocTop(uint32_t size) {
  size = (size + 0xFFF) & ~0xFFFu;
  std::lock_guard<std::mutex> l(g_heapMu);
  Heap& h = HeapFor(Region::Physical);
  for (auto it = h.free.rbegin(); it != h.free.rend(); ++it) {
    if (it->second < size) continue;
    uint32_t start = it->first + it->second - size;
    if (it->second == size) h.free.erase(it->first);
    else it->second -= size;
    h.used[start] = size;
    h.inUse += size;
    if (h.inUse > h.peak) h.peak = h.inUse;
    return start;
  }
  return 0;
}

void Free(uint32_t addr) {
  std::lock_guard<std::mutex> l(g_heapMu);
  for (Heap& h : g_heaps) {
    auto it = h.used.find(addr);
    if (it == h.used.end()) continue;
    uint32_t size = it->second;
    h.used.erase(it);
    h.inUse -= size;
#ifndef _WIN32
    if (size >= 0x10000 && !IsPhysical(addr)) madvise(Host(addr), size, MADV_FREE);  // return large frees to the OS
#endif
    // insert and coalesce
    auto [ins, _] = h.free.emplace(addr, size);
    auto next = std::next(ins);
    if (next != h.free.end() && ins->first + ins->second == next->first) {
      ins->second += next->second;
      h.free.erase(next);
    }
    if (ins != h.free.begin()) {
      auto prev = std::prev(ins);
      if (prev->first + prev->second == ins->first) {
        prev->second += ins->second;
        h.free.erase(ins);
      }
    }
    return;
  }
}

std::string MemoryReport() {
  std::lock_guard<std::mutex> l(g_heapMu);
  std::string s;
  for (Heap& h : g_heaps) {
    char b[160];
    snprintf(b, sizeof b, "%s%s %llu MiB (peak %llu, %zu blocks)", s.empty() ? "" : ", ", h.name,
             (unsigned long long)(h.inUse >> 20), (unsigned long long)(h.peak >> 20), h.used.size());
    s += b;
  }
  return s;
}

uint32_t AllocationSize(uint32_t addr) {
  std::lock_guard<std::mutex> l(g_heapMu);
  for (Heap& h : g_heaps) {
    auto it = h.used.upper_bound(addr);
    if (it == h.used.begin()) continue;
    --it;
    if (addr >= it->first && addr < it->first + it->second) return it->second;
  }
  return 0;
}

std::string ReadAnsiString(uint32_t p) {
  if (!p) return {};
  uint16_t len = Ld16(p);
  uint32_t buf = Ld32(p + 4);
  if (!buf) return {};
  return std::string(reinterpret_cast<const char*>(Host(buf)), len);
}

}  // namespace rt
