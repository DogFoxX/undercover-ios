#pragma once
#include <algorithm>
#include <cmath>

// Where the touch driving controls are and how large: worked out here for the game (TouchDrive.mm) and
// for "Edit Positions" (TouchEdit.mm) alike. Everything is in design pixels: a screen 603 high, as wide
// as the phone's is then (1311 for the design itself, docs/TOUCH_CONTROLS_DESIGN.md).
namespace touch {

constexpr double kDesignW = 1311, kDesignH = 603;

// In the order they are drawn: a later one is over an earlier one.
enum Item { kMenu, kPause, kView, kReset, kMap, kLookBack, kSpeedbreaker, kRaceNow, kHandbrake, kBrake, kGas, kSteering, kSpeedo, kItems };
// Their names in the settings (PSSettings.touchPositions).
constexpr const char* kItemIds[kItems] = {"menu", "pause", "view", "reset", "map", "lookBack", "speedbreaker", "raceNow",
                                            "handbrake", "brake", "gas", "steering", "speedo"};

struct Point {
  double x = 0, y = 0;
};
struct Box {
  double left = 0, top = 0, right = 0, bottom = 0;
};

// The phone's screen.
struct Screen {
  double w = kDesignW;
  double px = 1.5;                       // design pixels to a point
  double safeLeft = 0, safeRight = 0;    // what iOS keeps free at the sides
  int camera = 0;                        // the side with the camera cut-out: -1 left, 1 right, 0 neither
};

// How large one is drawn: the scale of all of them times its own, within what "Edit Positions" lets it be.
constexpr int kLeastPercent = 50, kMostPercent = 200, kStepPercent = 5;
inline double Scale(double all, double own) { return std::clamp(all * own, kLeastPercent / 100.0, kMostPercent / 100.0); }

// Half its size with its border, at 100%.
inline Point Half(Item i, bool analogue) {
  switch (i) {
    case kLookBack:
    case kSpeedbreaker:
    case kRaceNow:
    case kHandbrake: return {35.5, 35.5};
    case kBrake: return {76, 64};
    case kGas: return {47, 90};
    case kSteering: return analogue ? Point{142.5, 64.5} : Point{150.5, 56.5};  // the arrows and pad | the two plates
    case kSpeedo: return {158.5, 43.5};
    default: return {30, 30};
  }
}

// The analogue pad's middle from that of the two plates, which is the one that is saved.
constexpr Point kPadFromPlates = {-7, -34};

// Where the middle of each is until it is moved. What is on the left keeps its distance to the left edge,
// what is on the right to the right one. The column at the left edge is clear of the camera cut-out either way
// round: just inside the 16:9 picture, and never in the unsafe area.
inline Point DefaultCenter(Item i, const Screen& s) {
  const double right = s.w - kDesignW;
  const double column = std::max({44.0, (s.w - kDesignH * 16 / 9) / 2 + 30, s.safeLeft + 4 * s.px + 30});
  // An iPad: Speedbreaker and Race Now would be on Look Back and the steering. The three are one over the other then,
  // over the gap between the steering and the brake.
  if (s.w < 987) {
    if (i == kSpeedbreaker) return {right + 913, 375};
    if (i == kRaceNow) return {right + 913, 279};
    if (i == kLookBack) return {right + 913, 183};
  }
  switch (i) {
    case kMenu: return {column, 44};
    case kPause: return {column, 118};
    case kView: return {column, 192};
    case kReset: return {column, 266};
    case kMap: return {column, 340};
    case kLookBack: return {s.w / 2, 543};
    case kSpeedbreaker: return {right + 905, 543};
    case kRaceNow: return {right + 905, 447};
    case kHandbrake: return {right + 1033, 352};
    case kBrake: return {right + 1032.5, 504.5};
    case kGas: return {right + 1181.5, 478.5};
    case kSteering: return {249, 512};
    case kSpeedo: return {right + 1115.5, 251.5};
    default: return {};
  }
}

inline Box Around(Point c, Point half) { return {c.x - half.x, c.y - half.y, c.x + half.x, c.y + half.y}; }

// The area they stay in: as far out as the outermost of them is until they are moved, at 100%, and the same
// at both sides, and at the top and bottom.
inline Box SafeArea(const Screen& s) {
  double x = s.w, y = kDesignH;
  for (int i = 0; i < kItems; i++) {
    const Box b = Around(DefaultCenter(Item(i), s), Half(Item(i), false));
    x = std::min({x, b.left, s.w - b.right});
    y = std::min({y, b.top, kDesignH - b.bottom});
  }
  return {x, y, s.w - x, kDesignH - y};
}

// `c` moved as little as it takes for all of it to be in `area` (its middle, if it is larger).
inline Point Inside(Point c, Point half, const Box& area) {
  auto keep = [](double v, double h, double lo, double hi) {
    return 2 * h >= hi - lo ? (lo + hi) / 2 : std::clamp(v, lo + h, hi - h);
  };
  return {keep(c.x, half.x, area.left, area.right), keep(c.y, half.y, area.top, area.bottom)};
}

// Off the camera cut-out: what would be under it moves in from that side, until it is in iOS's safe area.
inline Point OffCamera(Point c, Point half, const Screen& s) {
  const double inset = s.camera < 0 ? s.safeLeft : s.camera > 0 ? s.safeRight : 0;
  if (inset <= 30 * s.px) return c;  // (no cut-out: an iPad, or a home button)
  const double tall = (inset >= 55 * s.px ? 67 : 108) * s.px;  // half of it: the Dynamic Island, or the older notch
  if (std::fabs(c.y - kDesignH / 2) >= tall + half.y) return c;
  const double deep = inset - 14 * s.px;  // (as far in as the cut-out itself reaches)
  if (s.camera < 0 && c.x - half.x < deep) c.x = inset + half.x;
  if (s.camera > 0 && c.x + half.x > s.w - deep) c.x = s.w - inset - half.x;
  return c;
}

// Where an item is drawn: `saved` is its middle as moved, from the middle of the screen's top edge, or null.
inline Point Place(Item i, const Point* saved, double scale, bool analogue, const Screen& s, bool camera) {
  Point c = saved ? Point{s.w / 2 + saved->x, saved->y} : DefaultCenter(i, s);
  if (i == kSteering && analogue) c.x += kPadFromPlates.x, c.y += kPadFromPlates.y;
  Point half = Half(i, analogue);
  half.x *= scale, half.y *= scale;
  c = Inside(c, half, SafeArea(s));
  return camera ? OffCamera(c, half, s) : c;
}

// How far outside the box a point is (0: in it).
inline double Outside(Point p, const Box& b) {
  return std::hypot(std::max({0.0, b.left - p.x, p.x - b.right}), std::max({0.0, b.top - p.y, p.y - b.bottom}));
}

// How much further than what is drawn each one takes touches, as thumbs aren't looked at. Not scaled: small
// ones need it most.
inline Box Margin(Item i, bool analogue) {
  switch (i) {
    case kMenu: return {};
    case kLookBack:
    case kHandbrake: return {17, 17, 17, 17};
    case kSpeedbreaker: return {17, 13, 10, 40};
    case kRaceNow: return {17, 17, 10, 13};
    case kBrake: return {28, 18, 28, 40};
    case kGas: return {24, 20, 88, 40};
    case kSteering: return analogue ? Box{50, 28, 50, 60} : Box{48, 70, 34, 35};
    case kSpeedo: return {};
    default: return {10, 10, 10, 10};
  }
}
inline bool Takes(Item i, Point p, const Box& b, bool analogue) {
  const Box m = Margin(i, analogue);
  return p.x >= b.left - m.left && p.x < b.right + m.right && p.y >= b.top - m.top && p.y < b.bottom + m.bottom;
}

}  // namespace touch
