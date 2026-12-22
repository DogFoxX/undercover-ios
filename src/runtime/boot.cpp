#include "boot.h"

#include "cheats.h"
#include "files.h"
#include "gpu.h"
#include "loader.h"
#include "objects.h"
#include "profile.h"
#include "threads.h"
#include "title_update.h"

namespace rt {
namespace {
GuestThread* g_main = nullptr;
}

void InstallCrashHandler();

bool Boot(const std::string& isoPath, const std::string& appRoot, std::string* err) {
  InstallCrashHandler();
  if (!MemoryInit(err)) return false;
  if (!FilesInit(isoPath, appRoot, err)) return false;
  ProfileStart();
  TitleUpdate tu;
  if (!PrepareTitleUpdate(isoPath, appRoot, &tu, err)) return false;  // (required)
  MountHostDrive("update", tu.dataDir);
  LoadedModule mod;
  if (!LoadExecutable(isoPath, &tu.xex, &mod, err)) return false;
  CheatsStart();
  GpuInit();
  g_main = CreateGuestThread(mod.stackSize, 0, mod.entry, 0, false, "main");
  if (!g_main) {
    *err = "could not start the main thread";
    return false;
  }
  RT_LOG("boot: main thread started at %08X", mod.entry);
  return true;
}

void WaitForExit() {
  if (!g_main || Stopping()) return;
  uint32_t obj = g_main->kthread;
  WaitObjects(&obj, 1, true, true, 0);
}

}  // namespace rt
