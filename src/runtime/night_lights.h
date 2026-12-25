#pragma once
// The player's headlights and the street lamps as real lights, with shadows (gpu/night_lights.h). Ours, not the mod's.
#include <cstdint>

struct PPCContext;

namespace rt {

struct NightLights {
  bool beams = false, beamShadows = false;  // the player's headlights
  bool lamps = false, lampShadows = false;  // Undercover Exposed's street lamps
};
// Any thread, while the game runs too.
void SetNightLights(const NightLights& on);
const NightLights NightLightsOn();
void NightLightsReset();  // before Boot

// A cone of light that the game draws or lets cast (lamp_cones.cpp): where its lamp is, is kept.
void SeeLamp(uint32_t part, uint32_t object, uint32_t place);

}  // namespace rt
