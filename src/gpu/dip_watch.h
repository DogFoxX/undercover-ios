#pragma once
// Finds what flickers in a number that is taken once a frame (Log Level Debug): it falls away, or shoots up, and is back within
// a few frames. A number that changes and stays changed is the game going on.
#include <cstdint>

namespace gpu {

struct DipWatch {
  explicit DipWatch(float least = 0, float part = 0.6f) : least(least), part(part) {}
  float least;         // smaller numbers aren't looked at
  float part;          // a dip: below this much of what it was; a jump: above that divided by this
  uint32_t most = 6;   // frames
  // The last one found
  uint64_t from = 0;
  uint32_t frames = 0;
  float was = 0, went = 0;

  // The number of `frame`. True: it is back from a dip or a jump, told above.
  bool See(uint64_t frame, float v) {
    if (out_) {
      const uint32_t n = uint32_t(frame - from);
      if (Alike(v, was)) return out_ = false, last_ = v, frames = n, true;
      if (n >= most) out_ = false;  // (it stays)
      else went = went < was ? (v < went ? v : went) : (v > went ? v : went);
    } else if (last_ >= least && !Alike(v, last_)) {
      out_ = true, from = frame, was = last_, went = v;
    } else if (last_ < least && v >= least * 2) {
      out_ = last_ >= 0, from = frame, was = last_, went = v;
    }
    last_ = v;
    return false;
  }

 private:
  bool Alike(float a, float b) const { return a >= b * part && a * part <= b + least; }
  bool out_ = false;
  float last_ = -1;
};

}  // namespace gpu
