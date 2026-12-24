#pragma once
// The built-in cheats (docs/DESIGN.md, Cheats tab). All off by default; they
// change what the game's own routines do, and only for the player's car. The
// disc, the packs and the databases are never changed.
#include <atomic>
#include <cstdint>

struct PPCContext;

namespace rt {

// On or off; the in-game menu changes it while the game's threads read it.
class CheatSwitch {
 public:
  CheatSwitch(bool on = false) : on_(on) {}
  CheatSwitch(const CheatSwitch& o) : on_(bool(o)) {}
  CheatSwitch& operator=(const CheatSwitch& o) { return *this = bool(o); }
  CheatSwitch& operator=(bool on) {
    on_.store(on, std::memory_order_relaxed);
    return *this;
  }
  operator bool() const { return on_.load(std::memory_order_relaxed); }

 private:
  std::atomic<bool> on_;
};

// A number the in-game menu changes the same way.
class CheatNumber {
 public:
  CheatNumber(int n = 1) : n_(n) {}
  CheatNumber(const CheatNumber& o) : n_(int(o)) {}
  CheatNumber& operator=(const CheatNumber& o) { return *this = int(o); }
  CheatNumber& operator=(int n) {
    n_.store(n, std::memory_order_relaxed);
    return *this;
  }
  operator int() const { return n_.load(std::memory_order_relaxed); }

 private:
  std::atomic<int> n_;
};

struct CheatChoice {
  CheatSwitch infiniteCash;          // the career's cash is kFullCash and stays there; kept when turned off
  CheatSwitch infiniteNitrous;
  CheatSwitch infiniteSpeedbreaker;
  CheatSwitch instantEvade;          // got away as soon as the cops have lost sight of the player
  CheatSwitch neverBusted;
  CheatSwitch maxHeat;               // the most heat the game allows at that point; a level a job has fixed stays
  CheatSwitch winRaces;              // finishing is winning; a race lost before the end is finished
  CheatSwitch freezeTimers;          // the countdown of events with a time limit
  CheatSwitch ghost;                 // no collisions between the player's car and other vehicles
  CheatSwitch freeCars;              // cars and upgrades cost $0
  CheatSwitch unlockCars;
  CheatSwitch unlockParts;
  CheatNumber costToState;           // times the game's own, 1 to kMostTimes
  CheatNumber reputation;
};
constexpr int kMostTimes = 10;
constexpr int32_t kFullCash = 99999999;  // also the most Set Cash takes

// Before Boot.
void SetCheats(const CheatChoice& choice);
// While the game runs, from any thread.
void ChangeCheats(const CheatChoice& choice);
bool InfiniteNitrous();  // (for MW Physics, whose engine isn't the game's)
// Set Cash: what the career's cash becomes, once, as soon as a career is being
// played (its save's body isn't readable from outside). -1: nothing to do.
void SetCashOnce(int32_t cash);
// True once after that was done: the app forgets the amount.
bool CashWasSet();
// Each of the game's frames, on its thread, from a hook of one of its routines.
void CheatsFrame(PPCContext& ctx, uint8_t* base);
// By Boot, with the game in memory and not started yet.
void CheatsStart();

}  // namespace rt
