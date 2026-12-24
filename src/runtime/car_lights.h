#pragma once
// Undercover Exposed's lights and its clock, which on the PC are the work of the mod's plugin (its numbers are kept).
#include <string>

namespace rt {

// Cars' headlights and tail lights light the road in front of and behind them, and the lamps go on by themselves when it gets
// dark and off when it is light. Any thread, while the game runs too.
void SetCarLights(bool on);
// A day and a night in 24 minutes of game time, through the mod's 18 looks, in place of each district's own. Any thread.
void SetDayCycle(bool on);
void CarLightsReset();  // before Boot: the last session's guest memory is gone

}  // namespace rt
