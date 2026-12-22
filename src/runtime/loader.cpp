// Loads default.xex from the ISO into guest memory: decrypt/decompress (via
// XenonUtils), map the image, provide kernel data imports, build the
// indirect-call function table, and read TLS/stack/entry information.
#include "loader.h"

#include <chrono>
#include <cstring>
#include <thread>
#include <unordered_map>
#include <vector>

#include <image.h>
#include <xex.h>

#include "../core/iso.h"
#include "guest_build.h"
#include "pause.h"
#include "threads.h"

namespace rt {
namespace {
// Every table slot without a recompiled function points here, so a bad
// indirect call reports its target instead of jumping to null.
PPC_FUNC(MissingFunction) {
  (void)base;
  PS_LOG("crash", "indirect call to unrecompiled guest code %08X (lr %08llX, r3 %08X)", ctx.ctr.u32,
         (unsigned long long)ctx.lr, ctx.r3.u32);
  abort();
}

#define STRINGIFY_(x) #x
struct ExportInfo {
  const char* name;
  bool variable;
};
constexpr bool kFunction = false, kVariable = true;
#define XE_EXPORT(MODULE, ORDINAL, NAME, TYPE) {(ORDINAL), {STRINGIFY_(NAME), TYPE}}
const std::unordered_map<uint32_t, ExportInfo> kKernelNames = {
#include "xbox/xboxkrnl_table.inc"
};
const std::unordered_map<uint32_t, ExportInfo> kXamNames = {
#include "xbox/xam_table.inc"
};
#undef XE_EXPORT

uint32_t g_vars[0x400];  // xboxkrnl ordinal -> guest address of the variable we provide

uint32_t AllocVar(uint32_t size) { return Alloc(Region::System, size, 0x10); }

void UpdateTimeStampBundle(uint32_t a) {
  using namespace std::chrono;
  static const auto boot = steady_clock::now();
  // Interrupt time and tick count stand still while the game is paused.
  int64_t since = duration_cast<nanoseconds>(steady_clock::now() - boot).count() - PausedNanoseconds();
  int64_t fileTime = duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count() / 100 +
                     116444736000000000ll;
  St64(a + 0, uint64_t(since / 100));
  St64(a + 8, uint64_t(fileTime));
  St32(a + 16, uint32_t(since / 1000000));
}

void StartTimeStampBundle(uint32_t a) {
  UpdateTimeStampBundle(a);
  ServiceStarting();
  std::thread([a, session = SessionId()] {
    ServiceScope live;
    auto next = std::chrono::steady_clock::now();
    for (;;) {
      next += std::chrono::milliseconds(1);
      if (StopWaitUntil(next) || SessionId() != session) return;
      UpdateTimeStampBundle(a);
    }
  }).detach();
}

// Guest data for kernel variable imports. Unknown variables get zeroed storage.
uint32_t ProvideKernelVariable(uint32_t ordinal, const char* name) {
  if (ordinal < 0x400 && g_vars[ordinal]) return g_vars[ordinal];
  std::string n = name ? name : "";
  uint32_t a;
  if (n == "XboxHardwareInfo") {
    a = AllocVar(0x10);
    St32(a + 0, 0x20);   // flags (no HDD bit games care about at boot)
    St8(a + 4, 6);       // number of hardware threads
  } else if (n == "XboxKrnlVersion" || n == "XboxKrnlVersion4Digit") {
    a = AllocVar(0x10);
    St16(a + 0, 2);
    St16(a + 2, 0);
    St16(a + 4, 17489);
    St16(a + 6, 0);
  } else if (n == "ExLoadedImageName") {
    a = AllocVar(0x100);
    strcpy((char*)Host(a), "\\Device\\Cdrom0\\default.xex");
  } else if (n == "ExConsoleGameRegion") {
    a = AllocVar(0x10);
    St32(a, 0x000000FF);  // NTSC-U
  } else if (n == "VdGpuClockInMHz") {
    a = AllocVar(0x10);
    St32(a, 500);
  } else if (n == "VdHSIOCalibrationLock") {
    // RTL_CRITICAL_SECTION, initially free (lock count -1)
    a = AllocVar(0x20);
    St8(a, 1);
    St8(a + 2, 4);
    St32(a + 8, a + 8);
    St32(a + 12, a + 8);
    St32(a + 0x10, 0xFFFFFFFF);
  } else if (n == "KeTimeStampBundle") {
    // KE_TIMESTAMP_BUNDLE: interrupt time (u64, 100 ns since boot), system time
    // (u64 FILETIME), tick count (u32, ms since boot). The kernel refreshes it
    // every millisecond; GetTickCount reads the tick count from it.
    a = AllocVar(0x20);
    StartTimeStampBundle(a);
    // Pointer to a pointer to the module's loader entry.
    uint32_t module = AllocVar(0x100);
    a = AllocVar(0x10);
    St32(a, module);
  } else {
    a = AllocVar(0x400);  // object types, monitor data, locks: zeroed is a sane default
  }
  if (ordinal < 0x400) g_vars[ordinal] = a;
  return a;
}

const void* OptHeader(const std::vector<uint8_t>& xex, uint32_t key) { return getOptHeaderPtr(xex.data(), key); }
}  // namespace

void LoaderReset() { memset(g_vars, 0, sizeof g_vars); }

uint32_t KernelVariable(const char* name) {
  for (auto& [ord, e] : kKernelNames)
    if (!strcmp(e.name, name)) return ord < 0x400 ? g_vars[ord] : 0;
  return 0;
}

bool LoadExecutable(const std::string& isoPath, const std::vector<uint8_t>* patched, LoadedModule* out,
                    std::string* err) {
  std::vector<uint8_t> xex;
  if (patched) {
    xex = *patched;
  } else {
    std::string e;
    auto iso = ps::XdvdfsImage::Open(isoPath, &e);
    ps::XdvdfsImage::Entry xe;
    if (!iso || !iso->Find("default.xex", &xe)) {
      *err = iso ? "default.xex not found" : e;
      return false;
    }
    xex.resize(xe.size);
    if (iso->Read(xe, 0, xex.data(), xex.size()) != xex.size()) {
      *err = "could not read default.xex";
      return false;
    }
  }

  // Raw import thunk values must be read before ParseImage rewrites the slots.
  Image img = Image::ParseImage(xex.data(), xex.size());
  if (!img.data) {
    *err = "could not decrypt/decompress default.xex";
    return false;
  }
  // The recompiled code is the executable with Title Update 3 applied: an
  // executable without it (another image base or size) cannot run.
  if (img.base != kGuestBuild.imageBase || img.size != kGuestBuild.imageSize) {
    *err = "default.xex is not the game with Title Update 3 applied";
    RT_LOG("image base %zx size %x is not the recompiled build's (%s: %llx+%llx)", img.base, img.size,
           kGuestBuild.name, (unsigned long long)kGuestBuild.imageBase, (unsigned long long)kGuestBuild.imageSize);
    return false;
  }
  RT_LOG("executable: %s build", kGuestBuild.name);

  Commit((uint32_t)img.base, img.size);
  memcpy(Host((uint32_t)img.base), img.data.get(), img.size);

  // ---- imports: functions were turned into stubs by ParseImage; fill variables ----
  int vars = 0, funcs = 0;
  if (auto* ih = (const Xex2ImportHeader*)OptHeader(xex, XEX_HEADER_IMPORT_LIBRARIES)) {
    std::vector<std::string> names;
    const char* str = reinterpret_cast<const char*>(ih + 1);
    size_t off = 0;
    for (uint32_t i = 0; i < ih->numImports; i++) {
      names.emplace_back(str + off);
      off += ((names.back().size() + 1) + 3) & ~size_t(3);
    }
    auto* lib = (const Xex2ImportLibrary*)((const char*)(ih + 1) + ih->sizeOfStringTable);
    for (uint32_t li = 0; li < names.size(); li++) {
      bool kernel = names[li] == "xboxkrnl.exe";
      auto* desc = (const Xex2ImportDescriptor*)(lib + 1);
      for (uint32_t k = 0; k < lib->numberOfImports; k++) {
        uint32_t slot = desc[k].firstThunk;
        // ParseImage turned function thunks into nops + blr and left other
        // records as host-order { type:8 | hint:8 | ordinal:16 }.
        static const uint32_t kNopThunk[4] = {0x00000060, 0x00000060, 0x00000060, 0x2000804E};
        const uint8_t* rec = img.data.get() + (slot - img.base);
        if (!memcmp(rec, kNopThunk, 16)) {
          funcs++;
          continue;
        }
        uint32_t raw;
        memcpy(&raw, rec, 4);
        uint32_t ordinal = raw & 0xFFFF;
        auto& table = kernel ? kKernelNames : kXamNames;
        auto it = table.find(ordinal);
        if (it == table.end() || !it->second.variable) {
          St32(slot, 0);  // import address slot of a function: calls are resolved statically
          continue;
        }
        const char* nm = it->second.name;
        uint32_t addr = kernel ? ProvideKernelVariable(ordinal, nm) : AllocVar(0x400);
        St32(slot, addr);
        vars++;
        RT_LOG("data import %s!%s (#%u) at %08X -> %08X", names[li].c_str(), nm, ordinal, slot, addr);
      }
      lib = (const Xex2ImportLibrary*)((const char*)(lib + 1) + lib->numberOfImports * sizeof(Xex2ImportDescriptor));
    }
  }

  // ---- indirect-call table: 8 bytes per 4-byte instruction slot after the image ----
  const GuestBuild* build = &kGuestBuild;
  uint32_t tableBase = (uint32_t)(build->imageBase + build->imageSize);
  Commit(tableBase, (uint32_t)(build->codeSize * 2));
  size_t mapped = 0;
  for (uint64_t a = build->codeBase; a < build->codeBase + build->codeSize; a += 4)
    FunctionSlot(g_base, (uint32_t)a) = MissingFunction;
  for (PPCFuncMapping* m = build->functions; m->host; m++) {
    FunctionSlot(g_base, (uint32_t)m->guest) = m->host;
    mapped++;
  }

  // ---- entry, stack, TLS ----
  auto* ep = (const be<uint32_t>*)nullptr;
  (void)ep;
  out->entry = (uint32_t)img.entry_point;
  out->stackSize = 0x40000;
  if (auto* ss = (const uint8_t*)OptHeader(xex, XEX_HEADER_DEFAULT_STACK_SIZE)) {
    // small headers store the value inline; getOptHeaderPtr returns a pointer to it
    out->stackSize = __builtin_bswap32(*(const uint32_t*)ss) ? __builtin_bswap32(*(const uint32_t*)ss) : 0x40000;
  }
  TlsInfo tls;
  if (auto* t = (const uint8_t*)OptHeader(xex, XEX_HEADER_TLS_INFO)) {
    auto be32 = [&](int i) { return __builtin_bswap32(*(const uint32_t*)(t + 4 * i)); };
    tls.slotCount = be32(0);
    tls.rawAddress = be32(1);
    tls.dataSize = be32(2);
    tls.rawSize = be32(3);
  }
  SetTlsInfo(tls);
  out->tls = tls;

  RT_LOG("loaded default.xex: image %08X+%X, entry %08X, stack %X, TLS slots %u data %X (raw %08X+%X)",
         (uint32_t)img.base, img.size, out->entry, out->stackSize, tls.slotCount, tls.dataSize, tls.rawAddress,
         tls.rawSize);
  RT_LOG("imports: %d functions, %d variables; function table %zu entries", funcs, vars, mapped);
  return true;
}

}  // namespace rt
