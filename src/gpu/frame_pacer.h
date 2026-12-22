#pragma once
// When a finished frame goes on screen (the Display tab's Frame Buffer, Triple
// buffering and Hold frames when late). Times are seconds on the display's
// clock (CACurrentMediaTime on iOS).
//
// The game hands over a frame every `interval` (2 vblanks: 1/30 s). Frames go
// on a grid of slots `interval` apart, lined up with the display's refreshes:
//  - Frame Buffer off: a frame shows at the first refresh after it's drawn
//    (with Hold off too, nothing is scheduled: the way it always was, except
//    at 40 fps on a 120 Hz screen: see NextTimed).
//  - Frame Buffer on: a frame waits one interval before its slot (two with
//    Triple buffering), so a slow frame still makes its slot: an even pace for
//    one (two) frames of latency.
//  - Hold frames when late: a frame that would miss its slot goes in the next
//    one, the previous frame staying up for an extra interval, so every frame
//    is on screen a whole number of intervals. Off: it shows as soon as it can
//    and the grid moves to it.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gpu {

struct PacerOptions {
  bool buffer = false, triple = false, holdLate = false;
};

class FramePacer {
 public:
  struct Plan {
    double at = 0;      // present at this time (0: as soon as drawn)
    bool held = false;  // late: went in a later slot (the previous frame stayed up)
    bool late = false;  // late: shown off the grid (Hold off)
    bool early = false; // a slot dropped to bring the latency back down (the frames ran ahead)
  };

  void SetOptions(const PacerOptions& o) { opt_ = o; }
  const PacerOptions& options() const { return opt_; }
  // A recent refresh time and the time between refreshes.
  void SetDisplay(double vsync, double refresh) {
    vsync_ = vsync;
    if (refresh > 0.002) refresh_ = refresh;
  }
  void Reset() { last_ = 0, spare_ = 0; }

  // Whether frames get their times from NextTimed. Its GPU estimate is best the
  // second longest of the last few frames: one slow frame then shows late by
  // itself, instead of moving the ones after it too.
  bool Timed(double interval) const {
    return !opt_.buffer && !opt_.holdLate && refresh_ < 1.0 / 75 && interval > 1.5 * refresh_;
  }

  // A frame handed over at `now`, its GPU work expected to take `gpu` s, the
  // game's pace `interval` s.
  Plan Next(double now, double gpu, double interval) {
    Plan p;
    if (!opt_.buffer && !opt_.holdLate) {
      if (Timed(interval)) return NextTimed(now, gpu, interval);
      last_ = 0;
      return p;
    }
    const double r = refresh_;
    const double I = std::max(interval, r);
    double ready = Snap(now + gpu + 0.001);  // the first refresh it can make
    double lead = opt_.buffer ? (opt_.triple ? 2 * I : I) : 0;
    double earliest = std::max(ready, Snap(now + lead - r / 4));
    double ideal = last_ + I;
    if (last_ == 0 || ideal < now - 4 * I) ideal = earliest;  // first frame, or after a pause: start over
    // A whole slot ahead of the latency asked for (the game's clock runs a
    // little fast against the display's): drop one slot. After a hold the
    // frames run a slot ahead on purpose (else timing jitter near a slot's edge
    // would hold and drop by turns), so with Hold on the limit is a slot later.
    double slack = opt_.holdLate ? I : 0;
    if (ideal > earliest + slack + I - r / 2) {
      ideal -= I * std::floor((ideal - earliest - slack + r / 2) / I);
      p.early = true;
    }
    double at = ideal;
    if (ideal < earliest - r / 4) {  // it would miss its slot
      if (opt_.holdLate) {
        at = ideal + I * std::ceil((earliest - r / 4 - ideal) / I);
        p.held = true;
      } else {
        at = earliest;
        p.late = true;
      }
    }
    last_ = at;
    p.at = at - r / 2;  // (Metal shows it at the first refresh from then on: this one)
    return p;
  }

 private:
  // Frame Buffer and Hold off, the screen refreshing at 120 (or 80) Hz and a frame
  // meant to stay up for several refreshes (40 fps: 3). Without a time to show
  // them, iOS put those frames on a 60 Hz beat: 33 and 17 ms by turns (0.0.9
  // b11), where the same frames given times (Frame Buffer) came evenly. So
  // give each one: the first refresh it can make, `interval` after the one
  // before. No frame is held back for a buffer: a late one shows as soon as it
  // can and the rest follow it, and once kSpareFrames in a row have had a
  // refresh or more to spare, that many refreshes come off again.
  Plan NextTimed(double now, double gpu, double interval) {
    Plan p;
    const double r = refresh_;
    const double earliest = Snap(now + gpu + 0.001);
    double at = last_ + interval;
    if (last_ == 0 || at < now - 4 * interval || at > earliest + 4 * interval) {
      at = earliest;
      spare_ = 0;
    } else if (at < earliest - r / 2) {
      at = earliest;
      p.late = true;
      spare_ = 0;
    } else {
      at = vsync_ + std::round((at - vsync_) / r) * r;  // (stays on the screen's refreshes as the clocks drift)
      const double spare = std::round((at - earliest) / r);
      least_ = spare_ ? std::min(least_, spare) : spare;
      spare_ = spare >= 1 ? spare_ + 1 : 0;
      if (spare_ >= kSpareFrames) {
        at -= least_ * r;
        p.early = true;
        spare_ = 0;
      }
    }
    last_ = at;
    p.at = at - r / 2;
    return p;
  }

  static constexpr int kSpareFrames = 40;
  int spare_ = 0;     // frames in a row with a refresh or more to spare
  double least_ = 0;  // the fewest refreshes any of them had
  double Snap(double t) const {  // the first refresh at or after t
    if (vsync_ == 0) return t;
    return vsync_ + std::ceil((t - vsync_) / refresh_ - 1e-3) * refresh_;
  }
  PacerOptions opt_;
  double vsync_ = 0, refresh_ = 1.0 / 60, last_ = 0;
};

}  // namespace gpu
