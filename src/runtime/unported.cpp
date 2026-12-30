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
#include "touch_ui.h"

namespace rt {

// A text field over the game's on-screen keyboard (touch_ui.h): Undercover has none of its own, it asks the console's.
GameKeyboard KeyboardState() { return {}; }
void KeyboardDone(const std::string&) {}
void KeyboardCancel() {}
void SetSkipStartScreen(bool) {}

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
