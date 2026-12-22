#pragma once
// Kernel dispatcher objects. The guest DISPATCHER_HEADER is the source of truth:
//   +0 u8 Type, +1 Absolute, +2 Size, +3 Inserted, +4 be32 SignalState, +8 WaitListHead
// Waits re-check guest state under one lock, so objects the game initialises
// inline (without an import) work too.
#include <functional>
#include <memory>
#include <string>

#include "rt.h"

namespace rt {

enum DispatcherType : uint8_t {
  kNotificationEvent = 0,
  kSynchronizationEvent = 1,
  kMutant = 2,
  kProcess = 3,
  kQueue = 4,
  kSemaphore = 5,
  kThread = 6,
  kNotificationTimer = 8,
  kSynchronizationTimer = 9,
};

// Creates a dispatcher object in runtime-owned guest memory.
uint32_t NewDispatcher(uint8_t type, int32_t signal, uint32_t size = 0x20);

// Signal operations (all notify waiters).
int32_t SetEvent(uint32_t obj);            // returns previous state
int32_t ResetEvent(uint32_t obj);
int32_t PulseEvent(uint32_t obj);
int32_t ReleaseSemaphore(uint32_t obj, int32_t count, bool* overflow);
int32_t ReleaseMutant(uint32_t obj, bool abandon, bool* notOwner);
void SignalObject(uint32_t obj, int32_t value);  // raw set + notify (threads, timers)
// Releases every mutant `thread` still owns (called when it exits).
void AbandonMutants(uint32_t thread);
uint32_t MutantOwnerOf(uint32_t obj);  // 0 if not an owned mutant

// Waits on guest dispatcher objects. timeout100ns: <0 relative, >0 absolute (FILETIME),
// 0 poll; nullopt-equivalent is `infinite`. Returns STATUS_WAIT_0+i, STATUS_TIMEOUT.
uint32_t WaitObjects(const uint32_t* objs, int count, bool waitAll, bool infinite, int64_t timeout100ns);
void NotifyWaiters();

// ---- handles ----
struct HandleData {
  virtual ~HandleData() = default;
};
uint32_t NewHandle(uint32_t guestObject, std::shared_ptr<HandleData> data = nullptr);
bool HandleObject(uint32_t handle, uint32_t* guestObject, std::shared_ptr<HandleData>* data = nullptr);
bool CloseHandle(uint32_t handle);
uint32_t DuplicateHandle(uint32_t handle);

// Current guest thread id (non-zero), used for mutant/critical-section ownership.
uint32_t CurrentThreadId();
uint32_t CurrentThreadObject();  // guest KTHREAD address

// Converts a guest LARGE_INTEGER* timeout argument.
inline void ReadTimeout(uint32_t ptr, bool* infinite, int64_t* t) {
  *infinite = ptr == 0;
  *t = ptr ? (int64_t)Ld64(ptr) : 0;
}

}  // namespace rt
