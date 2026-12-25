// The car in the middle of the picture in the two chase views, with Undercover Exposed or ProStreet's Camera Views on.
//
// The game works its chase camera out exactly behind the car. Then come two kinds of shaking, up to six small turns, most of them
// by nothing at all, but the game's sine is a polynomial of five terms by which cos(0) is 1.0000036. So the camera's axes are some
// 0.0015% too long afterwards. That alone shows nowhere. The step after it, though, which keeps the camera out of walls and off the
// ground (8231EC20), takes the camera's place out of its matrix by turning that back, which is only right for axes of length 1: the
// place comes out too far from the middle of the map by twice that, 0.1 m where a career starts, 0.2 m at the map's edges, always
// the same way on the map, so to the car's left or right depending on where it heads. The console has this too. The mod's camera
// is nearer to the car (4 to 5.6 m, not 6 to 8), which makes it plainer. ProStreet has the same fault, but its race tracks are so
// near the middle of their maps that it comes to 2 mm. Here the axes get their length back before that step.
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "guest_build.h"
#include "prostreet.h"
#include "rt.h"

namespace {
std::atomic<bool> g_centred{false};

float LdF(uint32_t a) {
  const uint32_t v = rt::Ld32(a);
  float f;
  memcpy(&f, &v, 4);
  return f;
}
void StF(uint32_t a, float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  rt::St32(a, v);
}
}  // namespace

namespace rt {
void SetCentredCamera(bool on) { g_centred = on; }
}  // namespace rt

// r4 the camera's matrix (from the world to the camera: each column an axis, the last row the place).
PPC_FUNC_IMPL(__imp__sub_8231EC20);
PPC_FUNC(sub_8231EC20) {
  const uint32_t matrix = ctx.r4.u32;
  const bool centre = g_centred || rt::ProStreetViews();
  for (int axis = 0; centre && axis < 3; axis++) {
    double sum = 0;
    for (int i = 0; i < 3; i++) {
      const double v = LdF(matrix + 16 * i + 4 * axis);
      sum += v * v;
    }
    const double length = std::sqrt(sum);
    if (!(std::fabs(length - 1) < 0.001)) continue;  // (not this fault)
    for (int i = 0; i < 4; i++) StF(matrix + 16 * i + 4 * axis, float(LdF(matrix + 16 * i + 4 * axis) / length));
  }
  __imp__sub_8231EC20(ctx, base);
}
