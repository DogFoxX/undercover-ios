#pragma once
// The recompiled game linked into the app: the US disc's executable with
// Title Update 3 applied (tools/recomp.py), the only build the app runs.
#include <cstdint>

struct PPCFuncMapping;
struct PPCContext;
using PPCFunc = void(PPCContext& __restrict ctx, uint8_t* base);

namespace rt {

struct GuestBuild {
  const char* name;
  uint64_t imageBase, imageSize;  // the loaded image; the function table follows it
  uint64_t codeBase, codeSize;    // .text: the addresses the function table covers
  PPCFuncMapping* functions;      // {guest address, host function} ..., {0, nullptr}
};

extern const GuestBuild kGuestBuild;  // src/guest/build_info.cpp, in the guest library

// Function-table slot of a guest code address (the layout PPC_LOOKUP_FUNC
// uses inside the recompiled code).
inline PPCFunc*& FunctionSlot(uint8_t* guestBase, uint32_t guest) {
  const GuestBuild& b = kGuestBuild;
  return *(PPCFunc**)(guestBase + b.imageBase + b.imageSize + (uint64_t(guest - uint32_t(b.codeBase)) * 2));
}
inline bool IsGuestCode(uint32_t a) { return a >= kGuestBuild.codeBase && a < kGuestBuild.codeBase + kGuestBuild.codeSize; }

}  // namespace rt
