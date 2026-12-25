#pragma once
// ProStreet handling (launcher, Game tab, "Handling"): the player's car, rivals' and the police's drive with Need for
// Speed ProStreet's chassis, steering, tyres and engine in place of the game's. Only in an app that was built with ProStreet's files.
#include <cstdint>
#include <string>

namespace rt {
// Before Boot. data: prostreet.dat (tools/gen_prostreet.py). mod: whose values the cars drive with, "" ProStreet's own,
// "noob" or "noob-fast" (with its 2x Faster Shifting) NoobSolid26's Handling Overhaul (nfsmods.xyz/mod/6557), "sharp"
// Silver Racer's Sharp Driving (nfsmods.xyz/mod/2175).
void SetProStreet(bool on, const std::string& data, const std::string& mod = "");
bool ProStreetIsOn();
// At any time. views: ProStreet's four cameras; shift: they come closer as a gear changes, and fall back; hood: with
// views, the hood camera is in the middle of the car (ArdaCsknn's Centered Hood Cam, nfsmods.xyz/mod/1127).
void SetProStreetCameras(bool views, bool shift, bool hood = false);
bool ProStreetViews();
// At any time: Jammygamer's Steering Input Fix for ProStreet (nfsmods.xyz/mod/7420). The wheels follow the stick.
void SetProStreetSteeringFix(bool on);
// At any time: ProStreet's driving aids, for the player's car.
void SetProStreetAids(bool brakes, bool stability, bool traction);
// At any time, the other choices of Noob's overhaul. rivals: 0 as the game has them, 1 hard, 2 extreme (cars made from
// then on); gameGrip: roads as ProStreet has them, not the mod's 1.1; hardDamage: Hardcore. Without "noob": 0, false, false.
void SetProStreetNoob(int rivals, bool gameGrip, bool hardDamage);
}
