#pragma once
// Shared runtime definitions: guest memory, big-endian access, import helpers.
#include <ppc_config.h>
#include <ppc_context.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <cstdint>
#include <string>

#include "../core/log.h"

namespace rt {

// ---- guest memory (memory.cpp) ----
// One 4 GiB reservation; guest address A lives at g_base + A.
extern uint8_t* g_base;

bool MemoryInit(std::string* err);
bool Commit(uint32_t addr, uint32_t size);  // make [addr, addr+size) readable/writable
void MemoryShutdown();

inline uint8_t* Host(uint32_t a) { return g_base + a; }
inline uint32_t GuestAddr(const void* p) { return uint32_t(static_cast<const uint8_t*>(p) - g_base); }

inline uint8_t  Ld8(uint32_t a) { return *Host(a); }
inline uint16_t Ld16(uint32_t a) { return __builtin_bswap16(*reinterpret_cast<uint16_t*>(Host(a))); }
inline uint32_t Ld32(uint32_t a) { return __builtin_bswap32(*reinterpret_cast<uint32_t*>(Host(a))); }
inline uint64_t Ld64(uint32_t a) { return __builtin_bswap64(*reinterpret_cast<uint64_t*>(Host(a))); }
inline void St8(uint32_t a, uint8_t v) { *Host(a) = v; }
inline void St16(uint32_t a, uint16_t v) { *reinterpret_cast<uint16_t*>(Host(a)) = __builtin_bswap16(v); }
inline void St32(uint32_t a, uint32_t v) { *reinterpret_cast<uint32_t*>(Host(a)) = __builtin_bswap32(v); }
inline void St64(uint32_t a, uint64_t v) { *reinterpret_cast<uint64_t*>(Host(a)) = __builtin_bswap64(v); }
inline std::atomic<uint32_t>& Atom32(uint32_t a) { return *reinterpret_cast<std::atomic<uint32_t>*>(Host(a)); }

// Guest allocation regions (heap.cpp).
enum class Region { Virtual, Physical, System };
uint32_t Alloc(Region r, uint32_t size, uint32_t align = 0x1000);
// Physical memory from the top end, not cleared: away from the game's own, so what
// it asks for later still finds whole blocks. 0 when there is no room.
uint32_t AllocTop(uint32_t size);
void Free(uint32_t addr);
uint32_t AllocationSize(uint32_t addr);
// The guest heaps in use, for the perf log: "virtual N MiB (peak P, B blocks), ...".
std::string MemoryReport();

// ---- calling guest code ----
PPCFunc* LookupFunction(uint32_t guest);
// Calls a guest function on the current thread's context. Arguments go in r3..r10.
uint64_t CallGuest(uint32_t guest, std::initializer_list<uint64_t> args = {});
PPCContext& CurrentContext();

// ---- session stop (quit to launcher) ----
// While a session stops, every thread that runs game code parks for good at
// its next call into the runtime (or is suspended if it is spinning in game
// code), so guest memory and runtime state can be released and the game
// booted again.
extern std::atomic<bool> g_stopping;
inline bool Stopping() { return g_stopping.load(std::memory_order_relaxed); }
[[noreturn]] void Park();
// Sleeps until `deadline` or until the session stops; returns true when stopping.
bool StopWaitUntil(std::chrono::steady_clock::time_point deadline);
inline bool StopWaitFor(std::chrono::nanoseconds d) { return StopWaitUntil(std::chrono::steady_clock::now() + d); }
// Host-code markers: a thread inside the runtime is never suspended (it may hold
// runtime locks); it parks when it leaves instead.
void ImportEnter();
void ImportLeave();
struct HostScope {
  HostScope() { ImportEnter(); }
  ~HostScope() { ImportLeave(); }
};

// Called by Shutdown (session.cpp) once no thread runs game code: each module
// forgets its state so Boot starts from scratch.
void ObjectsWakeAll();
void ObjectsReset();
void KernelReset();
void LoaderReset();
void FilesReset();
// Stops the running game (threads parked or frozen, service threads ended) and
// releases guest memory and all runtime state. Call from a non-game thread,
// after the platform audio device is stopped. Boot may be called again after.
void Shutdown(const std::function<void()>& releaseRenderer);  // default argument in boot.h

// ---- misc ----
std::string ReadAnsiString(uint32_t ansiStringPtr);  // X_ANSI_STRING { be16 len, be16 max, be32 buf }
uint64_t HostTicks();                                // timebase used by mftb
uint64_t HostTickFrequency();

}  // namespace rt

#define RT_LOG(...) PS_LOG("rt", __VA_ARGS__)

// Defines a kernel/XAM import. Arguments are read from ctx.r3..; return via RT_RETURN.
// Every import goes through a small wrapper so calls can be traced
// (PS_TRACE_IMPORTS=1 logs each one with its stack pointer and arguments).
void TraceImport(const char* name, PPCContext& ctx);
#define GUEST_IMPORT(name)                                     \
  static void Impl_##name(PPCContext& __restrict ctx, uint8_t* base); \
  PPC_FUNC(__imp__##name) {                                    \
    rt::ImportEnter();                                         \
    TraceImport(#name, ctx);                                   \
    Impl_##name(ctx, base);                                    \
    rt::ImportLeave();                                         \
  }                                                            \
  static void Impl_##name(PPCContext& __restrict ctx, uint8_t* base)
#define ARG(n) (ctx.r##n.u32)
#define ARG64(n) (ctx.r##n.u64)
#define RT_RETURN(v)        \
  do {                      \
    ctx.r3.u64 = (uint64_t)(v); \
    return;                 \
  } while (0)

// NTSTATUS values
constexpr uint32_t STATUS_SUCCESS = 0;
constexpr uint32_t STATUS_TIMEOUT = 0x102;
constexpr uint32_t STATUS_PENDING = 0x103;
constexpr uint32_t STATUS_ALERTED = 0x101;
constexpr uint32_t STATUS_UNSUCCESSFUL = 0xC0000001;
constexpr uint32_t STATUS_NOT_IMPLEMENTED = 0xC0000002;
constexpr uint32_t STATUS_INVALID_HANDLE = 0xC0000008;
constexpr uint32_t STATUS_INVALID_PARAMETER = 0xC000000D;
constexpr uint32_t STATUS_NO_SUCH_FILE = 0xC000000F;
constexpr uint32_t STATUS_END_OF_FILE = 0xC0000011;
constexpr uint32_t STATUS_NO_MEMORY = 0xC0000017;
constexpr uint32_t STATUS_ACCESS_DENIED = 0xC0000022;
constexpr uint32_t STATUS_OBJECT_NAME_NOT_FOUND = 0xC0000034;
constexpr uint32_t STATUS_OBJECT_NAME_COLLISION = 0xC0000035;
constexpr uint32_t STATUS_OBJECT_PATH_NOT_FOUND = 0xC000003A;
constexpr uint32_t STATUS_NO_MORE_FILES = 0x80000006;
constexpr uint32_t STATUS_MUTANT_NOT_OWNED = 0xC0000046;
constexpr uint32_t STATUS_SEMAPHORE_LIMIT_EXCEEDED = 0xC0000047;
constexpr uint32_t STATUS_BUFFER_TOO_SMALL = 0xC0000023;
