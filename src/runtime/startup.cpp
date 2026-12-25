// How far the game's start is (startup.h).
//
// The Start screen isn't one of FEng's: it is OVERLAY_1 of the game's second UI. It comes up without its prompt and
// takes no START yet; some seconds later its state (XenonBootFlowStateManager, 824EAE98) tells the screen to show the prompt.
#include "startup.h"

#include <atomic>

#include "rt.h"

namespace rt {
namespace {

constexpr uint32_t kShowPressStart = 0x82101E58;  // "ShowPressStart"

std::atomic<Startup> g_reached{Startup::Loading};

void Reached(const char* by) {
  if (g_reached.load(std::memory_order_relaxed) != Startup::Loading) return;
  g_reached = Startup::StartScreen;
  PS_LOG("game", "start: %s", by);
}

}  // namespace

Startup StartupReached() { return g_reached.load(std::memory_order_relaxed); }

void NoteScreenWaits() { Reached("a screen waits for the player"); }

void StartupReset() { g_reached = Startup::Loading; }

}  // namespace rt

using namespace rt;

// Tells a screen of the second UI to do something: (screen, what, ...). All three senders of this one name the same text.
PPC_FUNC_IMPL(__imp__sub_8248A140);
PPC_FUNC(sub_8248A140) {
  const bool start = ctx.r4.u32 == kShowPressStart;
  __imp__sub_8248A140(ctx, base);
  if (start) Reached("the Start screen is there");
}
