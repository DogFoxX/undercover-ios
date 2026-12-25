#pragma once
// Changes the game's attribute databases while it runs (mods_live.cpp): what differs between two versions of one is
// written into the records the game has made of it.
#include <vector>

#include "mod_db.h"
#include "ppc_config.h"
#include "ppc_recomp_shared.h"

namespace moddb {

struct Change {  // of a record: before, after; `was`, `is`: it is in that version at all
  RecordImage before, after;
  bool was = false, is = false;
};
// Any thread. New records come after the ones they build on.
void Compare(Vault& before, Vault& after, std::vector<Change>* out);

struct LiveCounts {
  uint32_t values = 0, fields = 0, records = 0, left = 0;  // (left: not possible in a database that comes and goes)
};
// On the game's main thread, between frames. `stays`: the database is in memory until the game ends; without it only
// values of the same size are written, for the game frees the rest itself. `vault`: the game's object of the database that new records
// belong to (0: the one of others of their class).
void ApplyLive(PPCContext& ctx, uint8_t* base, std::vector<Change>& changes, bool stays, uint32_t vault, LiveCounts* counts);
void ForgetLive();  // the last session's guest memory is gone
uint32_t LiveMemory();  // bytes it has taken so far

// A record of the game's by class and key; 0: none.
uint32_t LiveRecord(uint32_t cls, uint32_t key);

// The cars that are there take the new values too (mods_car.cpp); how many changed.
uint32_t RemakeCars(PPCContext& ctx, uint8_t* base);
void ForgetCars();

// What the game keeps worked out from these records (effects, paints, materials, flares) is worked out again (mods_effects.cpp).
struct Name {
  uint32_t cls, key;
};
void RemakeEffects(PPCContext& ctx, uint8_t* base, const std::vector<Name>& changed);
void ForgetEffects();

// For tests: compares the game's records with what they should be; the number of values that differ.
uint32_t CheckLive(PPCContext& ctx, uint8_t* base, Vault& v, const char* name, bool tell);

}  // namespace moddb

namespace rt {
void ModsFrame(PPCContext& ctx, uint8_t* base);  // each frame, on the game's main thread (game_speed.cpp)
}
