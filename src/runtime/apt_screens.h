#pragma once
// The game's menus, its map and its result screens as they are on the screen: movies of EA's Apt (a Flash player), one
// a screen, at _level0.OVERLAY_<n> (recomp/NOTES.md, "Apt"). Only read here, for touch_menu.cpp. On the game's main
// thread, outside of the player's own update.
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace rt::apt {

struct Box {
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // in the game's 1280x720, whatever the Aspect Ratio
  bool Empty() const { return x1 <= x0 || y1 <= y0; }
  float MidX() const { return (x0 + x1) / 2; }
  float MidY() const { return (y0 + y1) / 2; }
};

struct Clip {
  uint32_t at = 0;   // in the game's memory
  int parent = -1;   // in the same list, which has each one before those in it
  int overlay = -1;  // the n of the OVERLAY_<n> it is in (-1: none)
  uint32_t kind = 0; // 1 shape, 2 text, 4 button, 5 sprite, 9 movie
  bool shown = false;  // and all that it is in
  float alpha = 0;     // times that of all that it is in
  float outer[6] = {}; // the matrix of what it is in
  float x = 0, y = 0;  // its own origin on the screen
  float turn = 0;      // radians, clockwise
  std::string name;
};

// All clips there are now, back to front.
void Read(std::vector<Clip>* clips);
// What it covers, with all that is in it.
Box BoxOf(const Clip& clip);
// What a text shows: the text's key ("~COMMON_BACK") or itself after a ^.
std::string TextOf(const Clip& clip);
// A script's variable by its path ("_level0.OVERLAY_1.mTree.mnDataY"); "undefined" without one.
std::string Value(const std::string& path);
int Number(const std::string& path, int otherwise);
// Calls a clip's script function, with numbers (at most 4).
void Call(const std::string& clip, const char* function, std::initializer_list<float> numbers = {});
// Shows or hides it, as a script's _visible.
void Show(const Clip& clip, bool shown);

}  // namespace rt::apt
