// Write watch over the guest's physical memory (Apple platforms): pages made
// read-only stay so until something writes them. The first write faults; the
// fault handler opens the page again and notes when. The renderer uses it to
// skip re-hashing textures and resolves whose memory nothing has written since
// it last looked (hashing them every frame was ~8 ms a frame in a race).
//
// Addresses are physical (0 - 0x1FFFFFFF, as texture fetches give them; the
// views at A0/C0/E0 share the pages and are protected together). Elsewhere
// (Windows) the watch is off: Unchanged() is always false, so callers hash.
#pragma once

#include <cstdint>

namespace rt {

struct WatchCounters {
  uint64_t faults = 0;      // writes that opened a watched page
  uint64_t hostWrites = 0;  // host writes (file reads into guest memory) that did
  uint64_t protects = 0;    // pages made read-only
  uint64_t pages = 0;       // pages read-only now
};

bool WatchAvailable();
// The current write sequence. Take it before Protect() and the hash; the
// range is unchanged since while Unchanged(range, seq) holds.
uint64_t WatchSeq();
// Makes every page of the range read-only. False: the watch can't cover it
// (off, or the system refused): hash every time.
bool WatchProtect(uint32_t phys, uint32_t bytes);
// Every page of the range read-only and unwritten since seq.
bool WatchUnchanged(uint32_t phys, uint32_t bytes, uint64_t seq);
// Before host code that can't take a fault (a read() into guest memory)
// writes a guest range: opens its watched pages and notes the write.
void WatchHostWrite(uint32_t guestAddr, uint32_t bytes);
// From the fault handler: true when the fault was a write to a watched page
// (now open again: the write can be retried).
bool WatchFault(uintptr_t hostAddr);
// The guest memory goes away (session end): forget every page.
void WatchReset();
WatchCounters WatchCounts();

}  // namespace rt
