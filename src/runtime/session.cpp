// Session stop: quitting the game to the launcher without ending the app.
//
// Recompiled game threads cannot be cancelled, so they are stopped where it is
// safe: a thread parks for good at its next call into the runtime (imports,
// waits, spin locks), and one that is spinning in game code is suspended there
// (it holds no runtime locks while in game code). Service threads (vblank, GPU
// command processor, audio, timers) end their loops. Then guest memory and
// every module's state are released, and Boot can start the game again.
#include <condition_variable>
#include <functional>
#include <mutex>

#include "audio.h"
#include "driving.h"
#include "free_music.h"
#include "gpu.h"
#include "pause.h"
#include "rt.h"
#include "startup.h"
#include "threads.h"
#include "touch_drive.h"
#include "touch_ui.h"

namespace rt {

std::atomic<bool> g_stopping{false};

namespace {
std::mutex g_stopMu;
std::condition_variable g_stopCv;
}  // namespace

bool StopWaitUntil(std::chrono::steady_clock::time_point deadline) {
  std::unique_lock<std::mutex> l(g_stopMu);
  return g_stopCv.wait_until(l, deadline, [] { return Stopping(); });
}

void Shutdown(const std::function<void()>& releaseRenderer) {
  PS_LOG("rt", "stop: ending the game session");
  {
    std::lock_guard<std::mutex> l(g_stopMu);
    g_stopping = true;
  }
  g_stopCv.notify_all();
  PauseReset();  // (held GPU and vblank threads go on, to stop)
  GpuShutdown();
  ObjectsWakeAll();
  StopAllThreads(std::chrono::milliseconds(3000));

  // Nothing runs game code now. The renderer goes first: it maps guest
  // physical memory as a GPU buffer, which must not outlive that memory.
  if (releaseRenderer) releaseRenderer();
  GpuReset();
  AudioReset();
  NotifyReset();
  KernelReset();
  ObjectsReset();
  FilesReset();
  LoaderReset();
  TouchReset();
  DrivingReset();
  StartupReset();
  FreeRoamMusicReset();
  TouchDriveReset();
  MemoryShutdown();
  g_stopping = false;
  PS_LOG("rt", "stop: game session ended, guest memory released");
}

}  // namespace rt
