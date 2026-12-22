// What the ProStreet port does with hooks in that game's own routines, not done for Undercover yet.
//
// Undercover is another executable: none of ProStreet's addresses mean anything here, and a hook at
// a wrong one breaks the game. So the interfaces the app and the runtime use are kept, and each does
// nothing (the game runs as on the console) until its routine has been found in Undercover. A feature
// that is ported gets its own file back, as in ../prostreet-ios/src/runtime, and leaves this one. The
// launcher doesn't show the settings that need them (src/app/Launcher.mm, "Not ported yet").
#include <chrono>
#include <cstdlib>
#include <functional>
#include <thread>

#include "game_speed.h"
#include "rt.h"
#include "touch_drive.h"
#include "touch_ui.h"

namespace rt {

// Touch on the game's screens and touch driving (touch_ui.h, touch_drive.h): a controller is needed.
void TouchTap(double, double, double, double) {}
PadState TouchPad(uint32_t, const PadState& pad) { return pad; }
bool PlayedByTouch() { return false; }
void NoteTap() {}
void NoteController(uint32_t, const PadState&) {}
GameKeyboard KeyboardState() { return {}; }
void KeyboardDone(const std::string&) {}
void KeyboardCancel() {}
void SetSkipStartScreen(bool) {}
void TouchReset() {}
void SetTouchDrive(uint32_t, float) {}
void TouchDrive(uint32_t, PadState*) {}
void SetLaunchControl(bool) {}
void SetTouchMinimap(double, double, double, double, double) {}
DriveGauges TouchGauges() { return {}; }
bool RaceGaugesUp() { return false; }
void TouchDriveReset() {}

// The input lag timeline (game_speed.h).
void LatMark(char what) {
  using clock = std::chrono::steady_clock;
  static const double from = getenv("PS_LAT_LOG") ? atof(getenv("PS_LAT_LOG")) : -1;
  if (from < 0) return;
  static const clock::time_point t0 = clock::now();
  double t = std::chrono::duration<double>(clock::now() - t0).count();
  if (t < from || t > from + 3) return;
  PS_LOG("lat", "%c %.2f ms thread %zx", what, t * 1000, std::hash<std::thread::id>()(std::this_thread::get_id()) & 0xFFFF);
}

}  // namespace rt
