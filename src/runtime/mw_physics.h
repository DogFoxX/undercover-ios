#pragma once
// MW Physics (launcher, Game tab, "Handling"): cars drive with Need for Speed Most Wanted's engine, gearbox, suspension and
// tyres in place of the game's.

namespace rt {
// Before Boot. rivals, police: theirs too, not only the player's; revLimiter: the engine cuts out at the red line.
void SetMwPhysics(bool on, bool rivals, bool police, bool revLimiter);
bool MwPhysicsIsOn();
}
