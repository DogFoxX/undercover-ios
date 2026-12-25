#pragma once
// Undercover Exposed's lights and its clock, which on the PC are the work of the mod's plugin (its numbers are kept).
#include <cstdint>
#include <string>

struct PPCContext;
namespace gpu::night {
struct Frame;
}

namespace rt {

// Cars' headlights and tail lights light the road in front of and behind them, and the lamps go on by themselves when it gets
// dark and off when it is light. Any thread, while the game runs too.
void SetCarLights(bool on);
// A day and a night in 24 minutes of game time, through the mod's 18 looks, in place of each district's own. Any thread.
void SetDayCycle(bool on);
// It is always night: where the map has no district, or one that keeps the game's daylight, the look stays as it was. Any thread.
void SetAlwaysNight(bool on);
// The light under Undercover Exposed's street lamps (World Map Patch) by night: this many times the mod's. Any thread.
void SetLampLight(float times);
// Cars' tail lights glow while their lamps are on: this much of what the brakes do (0.35 unless told otherwise; the mod has none).
void SetTailLights(float glow);
// The player's own lights by a button: off, on, high beams, and around again. They still go on by themselves as it gets dark, and
// off as it gets light. Any thread. LightsButton: whether there is anything to switch (SetCarLights).
void CycleLights();
bool LightsButton();
// Log Level Debug: the camera's place and the light there, for the log. Any thread.
std::string WhereNow();
// The chase camera exactly behind the car, where the game's own rounding puts it up to 0.2 m beside it (chase_camera.cpp). Any thread.
void SetCentredCamera(bool on);
// The player's headlights as they are now, for gpu/night_lights.h (nothing: they are off, or there is no car).
void PlayerBeams(const PPCContext& at, uint8_t* base, gpu::night::Frame& frame);
void CarLightsReset();  // before Boot: the last session's guest memory is gone

}  // namespace rt
