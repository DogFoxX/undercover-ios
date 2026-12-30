// Fingers on the game's own screens (touch_menu.h). What is on them comes from apt_screens.cpp. Lists and prompts are
// used by the controller's buttons, so that the game does the rest itself. What goes with the finger is set directly, by
// the game's own routines: the map, the camera around the car, a vinyl, the colours. Addresses: recomp/NOTES.md, "Apt",
// "The career map's input", "The garage's camera, vinyls and colours".
#include "touch_menu.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "apt_screens.h"
#include "aspect.h"
#include "gyro.h"
#include "rt.h"
#include "startup.h"
#include "touch_ui.h"

namespace rt {
namespace {

using Clock = std::chrono::steady_clock;
using apt::Box;
using apt::Clip;

double Seconds() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }

float LdF(uint32_t a) {
  const uint32_t v = Ld32(a);
  float f;
  memcpy(&f, &v, 4);
  return f;
}
void StF(uint32_t a, float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  St32(a, v);
}

// Calls of the game's routines on this thread, with room of its stack for what they write (as in apt_screens.cpp).
struct Guest {
  PPCContext& ctx = CurrentContext();
  PPCContext saved = ctx;
  uint32_t room = (saved.r1.u32 - 0x1200) & ~0xFu;
  Guest() { ctx.r1.u64 = room - 0x200; }
  ~Guest() { ctx = saved; }
  uint32_t operator()(uint32_t function, std::initializer_list<uint64_t> args) { return uint32_t(CallGuest(function, args)); }
};

// ---- the controller's buttons ----

std::atomic<uint32_t> g_buttons{0};             // held now: kPad bits and the triggers'
std::atomic<uint32_t> g_left{0}, g_right{0};    // the sticks: x and y, 16 bits each
constexpr uint32_t kLeftTrigger = 1u << 16, kRightTrigger = 1u << 17;

uint32_t Stick(float x, float y) {
  auto axis = [](float v) { return uint32_t(uint16_t(int16_t(std::clamp(v, -1.f, 1.f) * 32767.f))); };
  return axis(x) << 16 | axis(y);
}

struct Press {
  uint32_t button = 0;
  int frames = 0;     // left to go; the last ones without the button
  double until = 0;   // held at least so long
};
Press g_press;
std::vector<uint32_t> g_presses;  // still to come

void PressButton(uint32_t button) { g_presses.push_back(button); }
bool Pressing() { return g_press.button || !g_presses.empty(); }

// A button is held for a frame of the game and then let go for one, so that it sees each press once.
void Presses() {
  if (g_press.button) {
    if (g_buttons && --g_press.frames <= 0 && Seconds() >= g_press.until) g_buttons = 0, g_press.frames = 1;
    else if (!g_buttons && --g_press.frames <= 0) g_press.button = 0;
  }
  if (!g_press.button && !g_presses.empty()) {
    g_press = {g_presses.front(), 1, Seconds() + 0.02};
    g_presses.erase(g_presses.begin());
    g_buttons = g_press.button;
  }
}

// ---- what is on the screen ----

struct Prompt {
  uint32_t button;
  Box area;  // with its text
  Box icon;
  bool only = true;  // (not an arrow beside something)
};
struct Row {
  int index;  // in all of the list
  Box area;
};
struct List {
  std::string selected, first, count, ready;  // paths of the script's variables
  std::vector<Row> rows;
  Box area;
  float pitch = 30;
  bool there = false;
};
struct Slider {
  Box line, knob;
  int row = -1;       // of several, one under the other
  bool on = false;    // the one that the stick moves
};
struct Thumb {
  int column, row;
  Box picture;
};
struct Picks {  // pictures to pick from, in rows (vinyls)
  std::string path;  // of the script's object
  std::vector<Thumb> thumbs;
};

struct Screen {
  std::vector<Clip> clips;
  std::vector<Prompt> prompts;
  List list;
  bool start = false;      // the Start screen
  bool results = false;    // after a race: A goes on, wherever it is tapped
  std::vector<Slider> sliders;
  Picks picks;
  bool loading = false;
  bool rotates = false;    // the right stick turns the car
  bool moves = false;      // the left one moves something
  uint32_t vinyl = 0;      // a vinyl is moved, sized or turned: that screen's object in the game
  bool photo = false;      // Photo Mode
  bool text = false;       // or a long text (Credits)
  uint32_t map = 0;        // the map's screen in the game, 0 without one
  bool district = false;   // its near view, that can be moved and zoomed
  int wheel = -1, shade = -1;  // the paint's ring of colours, and what marks the shade in the square inside it (clips)

  int Parent(int c) const { return clips[c].parent; }
};

struct Way {  // a list's selection on its way to an entry
  List list;
  int to = -1;           // -1: none
  bool open = false;     // and then A
  int was = -1;
  double pressed = 0, began = 0;
};
Way g_way;

constexpr float kSeen = 0.5f;  // a screen that is behind a dialog, or on its way, is fainter

uint32_t ButtonOf(const std::string& name) {
  static const struct { const char* name; uint32_t button; } kNames[] = {
      {"a", kPadA}, {"b", kPadB}, {"x", kPadX}, {"y", kPadY}, {"lb", kPadLShoulder}, {"rb", kPadRShoulder},
      {"rt", kRightTrigger}, {"l3", kPadLThumb}, {"r3", kPadRThumb}, {"start", kPadStart},
      {"backbtn", kPadBack}};
  if (name.compare(0, 8, "helpbtn_") != 0) return 0;
  std::string s = name.substr(8);
  for (char& c : s) c = char(tolower(uint8_t(c)));
  for (const auto& n : kNames)
    if (s == n.name) return n.button;
  return 0;
}

Box Around(const Box& a, const Box& b) {
  if (a.Empty()) return b;
  if (b.Empty()) return a;
  return {std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
}
bool Starts(const std::string& s, const char* with) { return s.compare(0, strlen(with), with) == 0; }
std::string Overlay(int n) { return "_level0.OVERLAY_" + std::to_string(n) + "."; }

std::string PathOf(const Screen& s, int c) {
  std::string path;
  for (; c >= 0 && s.clips[c].name.compare(0, 8, "OVERLAY_") != 0; c = s.clips[c].parent) path = path.empty() ? s.clips[c].name : s.clips[c].name + "." + path;
  return c < 0 ? path : "_level0." + s.clips[c].name + "." + path;
}

// ---- the camera around the car: the garage's and Photo Mode's are the same ----
//
// +208 what it does (0: goes somewhere by itself, 1 and 2: free), +224 its tilt (90 is level), +236 its turn, both in
// degrees, +248 metres away, +252 its roll, +256 the angle of view, +280 how far over the car's place it looks. The game
// keeps the tilt between +232 and +228 and the turn between +240 and +244 itself, each frame (82337DF0).

constexpr uint32_t kGarage = 0x832AA2F0, kPhotoMode = 0x832AA268, kCameraTable = 0x820EE5B0;

bool IsCamera(uint32_t c) { return c && Ld32(c) == kCameraTable; }
uint32_t PhotoCamera() {
  const uint32_t photo = Ld32(kPhotoMode), c = photo ? Ld32(photo + 112) : 0;
  return IsCamera(c) ? c : 0;
}
uint32_t GarageCamera() {
  const uint32_t garage = Ld32(kGarage), c = garage ? Ld32(garage + 24) : 0;
  return IsCamera(c) ? c : 0;
}
// The one that turns with the finger; 0 while the game doesn't let it be turned.
uint32_t TurningCamera() {
  uint32_t c = PhotoCamera();
  if (!c && (c = GarageCamera()) && Ld8(Ld32(kGarage) + 100)) return 0;
  return c && Ld32(c + 208) ? c : 0;
}

void TurnCamera(float dx, float dy) {
  const uint32_t c = TurningCamera();
  if (!c) return;
  StF(c + 236, std::fmod(LdF(c + 236) + dx * 0.25f + 720, 360.f));
  StF(c + 224, LdF(c + 224) + dy * 0.15f);
  St32(c + 208, 1);
}

// Photo Mode's: as near and as far as the triggers bring it.
void ZoomCamera(float by) {
  const uint32_t c = TurningCamera(), photo = Ld32(kPhotoMode);
  if (!c || !photo || !Ld8(photo + 133)) return;
  const bool narrow = Ld32(photo + 8) == 1;
  const float was = LdF(c + 248), least = std::min(was, narrow ? 5.f : 2.f), most = std::max(was, narrow ? 10.f : 20.f);
  StF(c + 248, std::clamp(was * by, least, most));
  St32(c + 208, 1);
}

// ---- a vinyl that is moved, sized, turned or skewed ----
//
// Its screen: +132 the vinyl, +136 what is done (0 move, 1 scale, 2 rotate, 3 skew), +140 the side the camera is on
// (82473668 works it out: 0 left, 1 right, 3 and 4 behind and in front). The vinyl: +38 s16 across the car from the
// middle of its roof (right positive), +40 s16 along it (back positive), +42 u8 its turn, +43 and +44 u8 its sizes, +45 its
// skew (7 bits), +58 on when it is on the car's other side too, +36 on while it changes (a quicker preview).

uint32_t VinylScreen() {
  const uint32_t s = Ld32(0x83778C1C);
  return s && Ld32(s + 132) ? s : 0;
}

constexpr uint32_t kDistrictView = 0x832A9C08, kWorldView = 0x832A9C0C;  // the two views' objects while they are there
constexpr uint32_t kDistrictTable = 0x82110498, kWorldTable = 0x821105A0;

void Look(Screen* s) {
  *s = {};
  apt::Read(&s->clips);
  s->photo = s->rotates = PhotoCamera() != 0;  // (its prompts are hidden while it is played by touch)
  int dialog = -1;
  for (size_t i = 0; i < s->clips.size(); i++)
    if (const Clip& c = s->clips[i]; c.shown && c.alpha >= kSeen && c.name == "popup_mc") dialog = c.overlay;
  for (size_t i = 0; i < s->clips.size(); i++) {
    const Clip& c = s->clips[i];
    if (!c.shown || c.overlay < 0) continue;
    if (c.overlay == 601) s->loading = true;
    if (dialog >= 0) s->photo = s->rotates = false;
    if (dialog >= 0 && c.overlay != dialog) continue;  // (nothing behind a dialog can be touched)
    if (c.name == "mTexture") {  // (all but the marked one are clear: a smaller one shows instead)
      int t = c.parent;
      while (t >= 0 && !(Starts(s->clips[t].name, "thumb") && s->clips[t].name.size() == 7)) t = s->clips[t].parent;
      const int base = t < 0 ? -1 : s->Parent(t), picker = base < 0 ? -1 : s->Parent(base);
      const Box b = apt::BoxOf(c);
      if (picker < 0 || b.Empty() || s->clips[picker].alpha < kSeen) continue;
      if (s->picks.path.empty()) s->picks.path = PathOf(*s, picker);
      s->picks.thumbs.push_back({s->clips[t].name[6] - '0', s->clips[t].name[5] - '0', b});
      continue;
    }
    if (c.name.empty() || c.alpha < 0.05f) continue;
    if (Starts(c.name, "mLeaf")) {
      const int leaf = atoi(c.name.c_str() + 5);
      const int container = c.parent, tree = container < 0 ? -1 : s->Parent(container);
      if (tree < 0 || s->clips[container].alpha < kSeen) continue;
      List& l = s->list;
      if (!l.there || l.selected.find(Overlay(c.overlay)) == std::string::npos) {
        const std::string path = Overlay(c.overlay) + s->clips[tree].name + ".";
        l = {};
        l.there = true;
        l.selected = path + "mnDataY", l.first = path + "mnOffset", l.count = path + "mnDataRange", l.ready = path + "meInputState";
      }
      l.rows.push_back({leaf, apt::BoxOf(c)});
      continue;
    }
    if (c.alpha < kSeen) continue;
    if (c.name == "startAnimation" || c.name == "mStart") {
      s->start |= c.kind == 2 && apt::TextOf(c) == "~FE_COMMON_PRESS_START";
    } else if (c.name == "mcMyCursor") {
      const uint32_t near = Ld32(kDistrictView), far = Ld32(kWorldView);
      bool background = false;
      for (const Clip& o : s->clips) background |= o.overlay == c.overlay && o.name == "mciMapBackground" && o.shown;
      if (background && near && Ld32(near) == kDistrictTable) s->map = near, s->district = true;
      else if (far && Ld32(far) == kWorldTable) s->map = far;
    } else if (c.name == "anim_lb" || c.name == "anim_rb") {
      Box b = apt::BoxOf(c);
      if (!b.Empty()) s->prompts.push_back({c.name == "anim_lb" ? kPadLShoulder : kPadRShoulder, {b.x0 - 22, b.y0 - 22, b.x1 + 22, b.y1 + 22}, b, false});
    } else if (c.name == "mLeftArrow" || c.name == "mRightArrow") {
      // A switch: its arrows, and half of what is between them for each.
      const Box b = apt::BoxOf(c), all = apt::BoxOf(s->clips[c.parent]);
      const bool left = c.name == "mLeftArrow";
      if (!b.Empty())
        s->prompts.push_back({left ? kPadLeft : kPadRight, {left ? b.x0 - 30 : all.MidX(), b.y0 - 20, left ? all.MidX() : b.x1 + 30, b.y1 + 20}, b, false});
    } else if (c.name == "mcOptionsBumper") {
      // Pages, one beside the other, without arrows.
      const Box b = apt::BoxOf(c);
      s->prompts.push_back({kPadLeft, {b.x0 - 20, b.y0 - 20, b.MidX(), b.y1 + 16}, {b.x0, b.y0, b.MidX(), b.y1}, false});
      s->prompts.push_back({kPadRight, {b.MidX(), b.y0 - 20, b.x1 + 20, b.y1 + 16}, {b.MidX(), b.y0, b.x1, b.y1}, false});
    } else if (c.name == "mHandle" || c.name == "mArrow") {
      for (const Clip& o : s->clips)
        if (o.parent == c.parent && o.name == "mBacking" && o.shown) {
          const std::string& name = s->clips[c.parent].name;
          s->sliders.push_back({apt::BoxOf(o), apt::BoxOf(c), Starts(name, "slider") ? atoi(name.c_str() + 6) : -1, o.alpha > 0.7f});
        }
    } else if (c.name == "mHelpBox") {
      s->results = true;  // (PostRace's own, and so are these three)
    } else if (c.name == "mContinueButton" || c.name == "mRestartButton" || c.name == "mStandingsButton") {
      const Box b = apt::BoxOf(c);
      Box icon = b;
      for (const Clip& o : s->clips)
        if (o.parent == int(i) && o.name == "mButton") icon = apt::BoxOf(o);
      if (!icon.Empty()) s->prompts.push_back({c.name[1] == 'C' ? kPadA : c.name[1] == 'R' ? kPadY : kPadX, {b.x0 - 12, icon.y0 - 12, b.x1 + 12, icon.y1 + 12}, icon});
    } else if (Starts(c.name, "listItem") && c.parent >= 0) {
      // TextList: listItem1 is the first that shows.
      const std::string path = PathOf(*s, c.parent) + ".";
      List& l = s->list;
      if (l.selected != path + "DataY") {
        l = {};
        l.there = true;
        l.selected = path + "DataY", l.first = path + "Offset", l.count = path + "mnDataRange";
      }
      l.rows.push_back({atoi(c.name.c_str() + 8) - 1, apt::BoxOf(c)});
    } else if (c.name == "mcBumperIcon") {
      if ((s->vinyl = VinylScreen())) s->rotates = true;
    } else if (c.name == "helpbtn_rs") {
      s->rotates = true;
    } else if (Starts(c.name, "regText")) {
      s->text = true;
    } else if (c.name == "helpbtn_ls") {
      s->moves = true;
    } else if (c.name == "mcWheel") {
      s->wheel = int(i);
    } else if (c.name == "colour_selected") {
      s->shade = int(i);
    } else if (const uint32_t button = ButtonOf(c.name)) {
      // With its text, which is beside it: in a group of the two, or straight on the screen.
      const Clip& group = s->clips[c.parent];
      Box b = apt::BoxOf(c);
      if (Starts(group.name, "help") || Starts(group.name, "mHelp")) b = Around(b, apt::BoxOf(group));
      else
        for (const Clip& o : s->clips)
          if (o.parent == c.parent && o.shown && o.name == "helptext" + c.name.substr(7)) b = Around(b, apt::BoxOf(o));
      const Box icon = apt::BoxOf(c);
      if (b.Empty()) continue;
      s->prompts.push_back({button, {b.x0 - 12, b.y0 - 12, b.x1 + 40, b.y1 + 12}, icon});
      if (button == kPadLShoulder && b.x1 > icon.x1 + 20)  // Photo Mode's: RB is beside it, without a name
        s->prompts.push_back({kPadRShoulder, {icon.x1, b.y0 - 12, b.x1 + 40, b.y1 + 12}, {icon.x1, icon.y0, b.x1, icon.y1}});
    }
  }
  List& l = s->list;
  // (what it leads to can be there with the list still behind it, which takes nothing then)
  if (l.there && !l.ready.empty() && g_way.to < 0 && apt::Number(l.ready, 1) != 1) l = {};
  if (dialog >= 0) {
    l = {};
    // A dialog's answers: button1 .. button3.
    for (const Clip& c : s->clips)
      if (c.shown && c.overlay == dialog && c.kind == 5 && c.name.size() == 7 && Starts(c.name, "button") && isdigit(uint8_t(c.name[6])))
        for (const Clip& t : s->clips)
          if (t.parent >= 0 && s->clips[t.parent].at == c.at && t.kind == 2 && t.shown && apt::TextOf(t).size() > 1) {
            l.there = true;
            l.rows.push_back({c.name[6] - '1', apt::BoxOf(c)});
          }
    if (l.there) l.selected = "_global.Dialog.mCurrentSelection", l.count = "_global.Dialog.mNumButtons";
  }
  if (l.there) {
    std::sort(l.rows.begin(), l.rows.end(), [](const Row& a, const Row& b) { return a.area.y0 < b.area.y0; });
    const int first = l.first.empty() ? 0 : apt::Number(l.first, 0);
    for (Row& r : l.rows) r.index += first, l.area = Around(l.area, r.area);
    if (l.rows.size() > 1) l.pitch = std::max(18.f, (l.rows.back().area.MidY() - l.rows.front().area.MidY()) / (l.rows.size() - 1));
  }
}

// ---- a list's selection on its way to an entry ----

void GoTo(const List& list, int entry, bool open) {
  const int count = apt::Number(list.count, 0);
  if (count <= 0) return;
  if (g_way.to < 0 || g_way.list.selected != list.selected) g_way.was = -1, g_way.pressed = 0;
  g_way.list = list;
  g_way.to = std::clamp(entry, 0, count - 1);
  g_way.open = open;
  g_way.began = Seconds();
}

void OnTheWay() {
  if (g_way.to < 0 || Pressing()) return;
  const double now = Seconds();
  const int at = apt::Number(g_way.list.selected, -1);
  if (at < 0 || now - g_way.began > 6) {
    g_way.to = -1;
    return;
  }
#ifndef __APPLE__
  static const bool trace = getenv("PS_TOUCH_STEPS") != nullptr;
  if (trace) PS_LOG("touch", "way: at %d to %d, ready %d", at, g_way.to, g_way.list.ready.empty() ? 1 : apt::Number(g_way.list.ready, 1));
#endif
  const bool ready = g_way.list.ready.empty() || apt::Number(g_way.list.ready, 1) == 1;
  if (at == g_way.to) {
    if (!ready) return;
    if (g_way.open) PressButton(kPadA);
    g_way.to = -1;
    return;
  }
  if (!ready) return;
  if (!g_way.list.ready.empty()) {
    // The tree's own step, which a button also comes to: several buttons a second it doesn't take.
    const std::string& path = g_way.list.selected;
    return apt::Call(path.substr(0, path.rfind('.')), g_way.to > at ? "GoDown" : "GoUp");
  }
  if (at == g_way.was && now - g_way.pressed < 0.25) return;  // (that press isn't done yet)
  g_way.was = at;
  g_way.pressed = now;
  PressButton(g_way.to > at ? kPadDown : kPadUp);
}

// ---- the pictures ----

struct PickWay {
  std::string path;  // empty: none
  bool view = false;  // x and y are the first column and row that show; else the picture to go to
  int x = 0, y = 0;
  bool open = false;
  int was[4] = {-1, -1, -1, -1};
  double moved = 0;
};
PickWay g_pickWay;

void ReadPicks(const std::string& path, int (&at)[4]) {
  static const char* const kNames[] = {".mnDataX", ".mnDataY", ".mnSelectionX", ".mnSelectionY"};
  for (int i = 0; i < 4; i++) at[i] = apt::Number(path + kNames[i], 0);
}

// One step of the picker's own at a time: the marked picture goes to the edge, and from there takes the others along.
void Picking() {
  PickWay& w = g_pickWay;
  if (w.path.empty() || Pressing()) return;
  const std::string free = apt::Value(w.path + ".mbInputEnabled");
  const double now = Seconds();
  if (free != "true" && free != "1") {
    if (now - w.moved > 2) w = {};  // (the screen is gone)
    return;
  }
  int at[4];
  ReadPicks(w.path, at);
  if (memcmp(at, w.was, sizeof(at))) memcpy(w.was, at, sizeof(at)), w.moved = now;
  const int x = w.x - at[0] - (w.view ? 0 : at[2]), y = w.y - at[1] - (w.view ? 0 : at[3]);
  if (!x && !y) {
    if (w.open) PressButton(kPadA);
    w = {};
  } else if (now - w.moved > 0.5) {
    w = {};  // (nothing further there)
  } else {
    apt::Call(w.path, x > 0 ? "MoveSelectionRight" : x < 0 ? "MoveSelectionLeft" : y > 0 ? "MoveSelectionDown" : "MoveSelectionUp");
  }
}

void PickTo(const std::string& path, bool view, int x, int y, bool open) {
  g_pickWay = {path, view, x, y, open, {-1, -1, -1, -1}, Seconds()};
}

// ---- the map ----

constexpr uint32_t kFrameTime = 0x832D08A8;
// The view: its cursor, its icons (a list), the icon under the cursor, no input for so long, the map itself.
constexpr uint32_t kCursor = 196, kInput = 216, kIcons = 228, kOver = 236, kBusy = 240, kMap = 412;
constexpr uint32_t kPlaceX = 152, kPlaceY = 156;  // of the cursor and of each icon, on the screen
// The map: where its middle is and is going to be (x and y), frames to go there, its zoom, and that one's.
constexpr uint32_t kAtX = 40, kToX = 48, kGoingX = 80, kAtY = 84, kToY = 92, kGoingY = 124, kZoom = 128, kToZoom = 136, kZooming = 168;

struct MapWay {
  uint32_t view = 0;      // 0: none
  uint32_t icon = 0;      // to this one, or to the place
  float x = 0, y = 0;
  bool open = false;
  double began = 0;
};
MapWay g_mapWay;
float g_mapX = 0, g_mapY = 0;  // how far the cursor goes in this frame

struct Call {  // of the game's routines on this thread
  PPCContext& ctx = CurrentContext();
  PPCContext saved = ctx;
  uint32_t room = (saved.r1.u32 - 0x400) & ~0xFu;
  Call() { ctx.r1.u64 = room - 0x200; }
  ~Call() { ctx = saved; }
};

uint32_t IconAt(uint32_t view, float x, float y, float within) {
  uint32_t best = 0;
  for (uint32_t node = Ld32(view + kIcons), n = 0; node && node != view + kIcons && n < 600; node = Ld32(node), n++) {
    const uint32_t icon = node - 4;
    {
      Call c;
      if (!(CallGuest(0x823E9730, {icon}) & 0xFF)) continue;  // (not shown)
    }
    const float d = std::hypot(LdF(icon + kPlaceX) - x, LdF(icon + kPlaceY) - y);
    if (d < within) best = icon, within = d;
  }
  return best;
}

void PanTo(uint32_t map, float x, float y) {
  Call c;
  StF(c.room, x), StF(c.room + 4, y);
  CallGuest(0x823E7BD0, {map, c.room});  // (no further than its edges)
  // At once, as the game does it where its cursor pushes the map on.
  St32(map + kAtX, Ld32(map + kToX)), St32(map + kAtY, Ld32(map + kToY));
  St16(map + kGoingX, 0), St16(map + kGoingY, 0);
}
float Zoom(uint32_t map) { return std::max(0.001f, LdF(map + kZoom)); }
void ZoomTo(uint32_t map, float zoom) {
  Call c;
  c.ctx.f1.f64 = zoom;
  CallGuest(0x823E7CD0, {map});
  St32(map + kZoom, Ld32(map + kToZoom));
  St16(map + kZooming, 0);
}

void MapOnTheWay(const Screen& s) {
  g_mapX = g_mapY = 0;
  MapWay& w = g_mapWay;
  if (!w.view) return;
  const uint32_t cursor = s.map == w.view ? Ld32(w.view + kCursor) : 0;
  if (!cursor || Seconds() - w.began > 3) {
    w = {};
    return;
  }
  if (LdF(w.view + kBusy) > 0) return;
  if (w.icon) w.x = LdF(w.icon + kPlaceX), w.y = LdF(w.icon + kPlaceY);
  const float x = w.x - LdF(cursor + kPlaceX), y = w.y - LdF(cursor + kPlaceY), far = std::hypot(x, y);
  if (far < 4 && (!w.icon || Ld32(w.view + kOver) == w.icon)) {
    if (w.open) PressButton(kPadA);
    w = {};
    return;
  }
  const float part = far < 12 ? 1.f : 0.45f;
  g_mapX = x * part, g_mapY = y * part;
}

// ---- a slider's knob on its way to the finger ----

struct Slide {
  bool on = false;
  int row = -1;
  float x = 0;
  double until = 0;
  int stepped = 0;  // the last single step: -1 or 1
  float steppedFor = 0;
  double at = 0;
};
Slide g_slide;

void Sliding() {
  if (!g_slide.on || Pressing()) return;
  static Screen s;
  Look(&s);
  const Slider *to = nullptr, *now = nullptr;
  for (const Slider& l : s.sliders) {
    if (l.row == g_slide.row) to = &l;
    if (l.on) now = &l;
  }
  if (!to || Seconds() > g_slide.until) {
    g_slide.on = false;
    return;
  }
  if (g_slide.row >= 0 && now && now->row != g_slide.row) {  // first to its line
    static double pressed = 0;
    if (Seconds() - pressed > 0.2) pressed = Seconds(), PressButton(now->row < g_slide.row ? kPadDown : kPadUp);
    return;
  }
  const float far = g_slide.x - to->knob.MidX();
  const int way = far > 0 ? 1 : -1;
  if (std::fabs(far) > 45) {
    g_slide.stepped = 0;
    g_left = Stick(float(way), 0);
    return;
  }
  // The rest step by step, until it is there or one too far.
  if (std::fabs(far) < 3.5f || (g_slide.stepped && g_slide.stepped != way && std::fabs(g_slide.x - g_slide.steppedFor) < 4)) return;
  if (Seconds() - g_slide.at < 0.1) return;
  g_slide.stepped = way, g_slide.steppedFor = g_slide.x, g_slide.at = Seconds();
  PressButton(way > 0 ? kPadRight : kPadLeft);
}

// ---- the paint's colours: a ring for the colour, turned, and in it a square for the shade ----

struct Colour {
  bool on = false, ring = false;
  std::string screen, wheel;     // paths: the movie's Screen, the ring's own object
  bool vinyl = false;            // a vinyl's colours: another screen, which does more in its script
  float midX = 0, midY = 0;      // the ring's middle
  float turn0 = 0, finger0 = 0;  // of the ring and of the finger as it came down
  float outer[6] = {};           // the ring's object on the screen
  float markX = 0, markY = 0;    // the mark's own middle, from its place
};
Colour g_colour;
bool g_painted = false;  // the car is to have the colour that the ring shows now (the hook of 8246D790)

float Wrapped(float a) { return std::remainder(a, 6.2831853f); }
float Angle(const Colour& c, float x, float y) { return std::atan2(y - c.midY, x - c.midX); }

// The ring turned by this much (radians), or the shade under the finger: at once.
void Paint(const Colour& c, float x, float y, float turn) {
  if (c.ring) {
    apt::Call(c.wheel, "SetRotation", {Wrapped(turn) * 57.29578f});
  } else {
    // The square's own coordinates: 70 to 185 across, 70 to 180 down.
    const float* m = c.outer;
    const float dx = x - c.markX - m[4], dy = y - c.markY - m[5], det = m[0] * m[3] - m[1] * m[2];
    if (std::fabs(det) < 1e-6f) return;
    const float sx = (dx * m[3] - dy * m[2]) / det, sy = (dy * m[0] - dx * m[1]) / det;
    apt::Call(c.wheel, "SetColourSelectX", {std::clamp((sx - 70) / 115, 0.f, 1.f)});
    apt::Call(c.wheel, "SetColourSelectY", {std::clamp((sy - 70) / 110, 0.f, 1.f)});
  }
  if (c.vinyl) apt::Call(c.screen, "PreviewHue");
  else g_painted = true;
}
void PaintEnds() {
  if (g_colour.on && g_colour.vinyl) apt::Call(g_colour.screen, "Apply");  // (as its script does once the stick is let go)
  g_colour.on = false;
}

// Whether a finger that came down at x0, y0 is on them.
bool ColourFrom(const Screen& s, float x0, float y0, float x, float y, bool tap) {
  if (s.wheel < 0 || s.shade < 0) return false;
  const Clip &wheel = s.clips[s.wheel], &shade = s.clips[s.shade];
  Colour c;
  c.midX = wheel.x, c.midY = wheel.y;
  const float far = std::hypot(x0 - c.midX, y0 - c.midY);
  if (far > 140 || shade.parent < 0) return false;
  c.on = true, c.ring = far > 90;
  c.wheel = PathOf(s, shade.parent), c.screen = Overlay(shade.overlay) + "Screen";
  c.vinyl = apt::Value(c.screen + ".mApplyTimer") != "undefined";
  c.turn0 = wheel.turn, c.finger0 = Angle(c, x0, y0);
  memcpy(c.outer, shade.outer, sizeof c.outer);
  const Box b = apt::BoxOf(shade);
  c.markX = b.MidX() - shade.x, c.markY = b.MidY() - shade.y;
  g_colour = c;
  // The colour at the top is the chosen one: a tap brings its own there, a finger takes the ring along.
  Paint(c, x, y, c.turn0 + (tap ? -1.5707963f : Angle(c, x, y)) - c.finger0);
  if (tap) PaintEnds();
  return true;
}

// ---- a vinyl by a finger ----

struct Point { float x = 0, y = 0; };

struct Transform {
  uint32_t screen = 0, vinyl = 0;
  bool one = false;   // one size for both ways, and no skew
  bool copy = false;  // the finger is on the one on the other side: across, turn and skew are the other way round
  Point last;
  float x = 0, y = 0;        // what is left of the movement, less than a step
  float wide = 1, tall = 1;  // which side of its middle the finger started on (1: right, above)
  Point start, out;          // which way makes it larger (0: not known yet)
};
Transform g_transform;
double g_quickUntil = 0;  // the preview while it changes: until then

// Where things are from the point the camera turns around, in metres: fitted to 23 places of a vinyl on a 240SX, seen
// from all sides (7 units off on average). Past the edge of the roof (kHalfRoof) it goes down the car's side. Good
// enough for what it is for: how far a step goes on the screen, and which way is outwards.
constexpr float kAcross = 0.007f, kAlong = 0.0112f, kAhead = 0.031f, kHalfRoof = 0.845f, kRoof = 0.774f, kDown = 0.934f;
constexpr float kBehind = 115, kLens = 0.6825f;  // (the turn from which it is seen from behind)

struct View { float turn = 0, tilt = 0, roll = 0, away = 8.7f, size = 1, roof = 0; };  // size: units on the screen for a metre at a metre
View ViewOf() {
  View v;
  constexpr float kRad = 3.14159265f / 180;
  if (const uint32_t c = GarageCamera()) {
    v.tilt = (LdF(c + 224) - 90) * kRad;
    v.turn = (LdF(c + 236) - kBehind) * kRad;
    v.roll = LdF(c + 252) * kRad;
    v.away = LdF(c + 248);
    v.size = kLens * 640 / std::tan(std::clamp(LdF(c + 256), 10.f, 120.f) / 2 * kRad);
    v.roof = kRoof - LdF(c + 280);
  }
  return v;
}

// About where the middle of the vinyl is, from the middle of the screen.
Point MiddleOf(float x, float y, const View& v) {
  const float across = x * kAcross, along = -y * kAlong + kAhead;
  const float out = std::min(std::fabs(across), kHalfRoof), down = std::fabs(across) - out;
  const float side = std::copysign(out, across), up = v.roof - down * kDown;
  const float s = std::sin(v.turn), c = std::cos(v.turn), ts = std::sin(v.tilt), tc = std::cos(v.tilt);
  const float right = side * c - along * s;  // (to the right on the screen)
  const float near_ = -along * c - side * s;  // (towards the camera, level)
  const float depth = std::max(v.away - near_ * tc - up * ts, 1.f);
  const float sx = v.size * right / depth, sy = -v.size * (up * tc - near_ * ts) / depth;
  return {sx * std::cos(v.roll) - sy * std::sin(v.roll), sy * std::cos(v.roll) + sx * std::sin(v.roll)};
}
Point MiddleOf(uint32_t vinyl, const View& v, bool copy) {
  const float x = int16_t(Ld16(vinyl + 38));
  return MiddleOf(copy ? -x : x, int16_t(Ld16(vinyl + 40)), v);
}

// With one on both sides: whether the copy is the one meant. From the car's side the one there, else the one closer to the finger.
bool OnCopy(uint32_t vinyl, const View& v, Point at) {
  if (!Ld8(vinyl + 58)) return false;
  const float x = int16_t(Ld16(vinyl + 38)), side = -std::sin(v.turn);  // (1: the car's right side is towards the camera)
  if (std::fabs(side) > 0.6f && std::fabs(x) * kAcross > kHalfRoof) return x * side < 0;
  const Point a = MiddleOf(vinyl, v, false), b = MiddleOf(vinyl, v, true);
  return std::hypot(at.x - b.x, at.y - b.y) < std::hypot(at.x - a.x, at.y - a.y);
}

// Which way makes it larger: away from its middle. From close to that, the way the finger goes.
float Outwards(float start, float middle, float now) {
  const float d = std::fabs(start - middle) >= 24 ? start - middle : now - start;
  return std::fabs(d) < 4 ? 0.f : std::copysign(1.f, d);
}
int Whole(float& left) {
  const int n = int(left);
  left -= n;
  return n;
}

// Many of the stick's steps in one go. what: 0 across, 1 along, 2 its turn (256 a circle), 3 its skew, 5 and 6 its sizes.
int g_changes = 0;
void Change(int what, int steps) {
  if (!steps) return;
  Guest g;
  g(0x824E8AC8, {g_transform.vinyl, uint64_t(what), uint64_t(int64_t(steps))});
  g_changes++;
}
// Shown as after a step of the stick, and once it is let go.
void ShowVinyl(uint32_t vinyl, bool quick) {
  Guest g;
  if (!quick) return void(g(0x82473A78, {}));
  St8(vinyl + 36, 1);
  g(0x824DE5F8, {0, vinyl});
  if (const uint32_t garage = Ld32(kGarage)) St8(garage + 188, 1);
}

bool TransformBegins(uint32_t screen, float x, float y) {
  Transform& t = g_transform;
  t = {};
  if (!screen || !GarageCamera()) return false;
  t.screen = screen, t.vinyl = Ld32(screen + 132);
  t.start = t.last = {x - 640, y - 360};
  {
    Guest g;
    const uint32_t kind = g(0x828AF8F8, {t.vinyl + 20}), about = g.room;
    t.one = g(0x824E98F0, {uint64_t(int64_t(int8_t(kind))), about}) & 0xFF && Ld8(about + 13);
  }
  const View view = ViewOf();
  t.copy = OnCopy(t.vinyl, view, t.start);
  const Point m = MiddleOf(t.vinyl, view, t.copy);
  if (t.start.x < m.x - 12) t.wide = -1;
  if (t.start.y > m.y + 12) t.tall = -1;
  return true;
}

void TransformTo(float toX, float toY) {
  Transform& t = g_transform;
  const Point at = {toX - 640, toY - 360}, from = t.last;
  if (!t.vinyl || VinylScreen() != t.screen || Ld32(t.screen + 132) != t.vinyl) return void(t.vinyl = 0);
  const float dx = at.x - from.x, dy = at.y - from.y;
  t.last = at;
  const uint32_t vinyl = t.vinyl, mode = Ld32(t.screen + 136);
  const View view = ViewOf();
  const Point middle = MiddleOf(vinyl, view, t.copy);
  const int way = t.copy ? -1 : 1;
  const float metre = view.size / std::max(view.away - kHalfRoof, 1.f);  // (on the near side of the car)
  int a = 0, b = 0;
  g_changes = 0;
  if (mode == 0) {
    // As many steps across and along the car as bring it there on the screen. Where those hardly show (into the
    // picture), not without end. The hood and the rear slope towards the camera: seen as from a bit higher.
    const float x = way * int16_t(Ld16(vinyl + 38)), y = int16_t(Ld16(vinyl + 40));
    View v = view;
    if (std::fabs(x) * kAcross < kHalfRoof) v.tilt += 0.25f;
    const Point x0 = MiddleOf(x - 4, y, v), x1 = MiddleOf(x + 4, y, v), y0 = MiddleOf(x, y - 4, v), y1 = MiddleOf(x, y + 4, v);
    const float xx = (x1.x - x0.x) / 8, xy = (x1.y - x0.y) / 8, yx = (y1.x - y0.x) / 8, yy = (y1.y - y0.y) / 8;
    const float p = xx * xx + xy * xy + 0.05f, q = xx * yx + xy * yy, r = yx * yx + yy * yy + 0.05f, det = p * r - q * q;
    const float u = xx * dx + xy * dy, w = yx * dx + yy * dy;
    t.x += (r * u - q * w) / det, t.y += (p * w - q * u) / det;
    Change(0, way * (a = Whole(t.x)));
    Change(1, b = Whole(t.y));
  } else if (mode == 1 && t.one) {
    if (!t.out.x && !t.out.y) {
      Point o = {t.start.x - middle.x, t.start.y - middle.y};
      if (std::hypot(o.x, o.y) < 24) o = {at.x - t.start.x, at.y - t.start.y};
      if (const float d = std::hypot(o.x, o.y)) t.out = {o.x / d, o.y / d};
    }
    t.x += (dx * t.out.x + dy * t.out.y) / (metre * (kAcross + kAlong) / 2);
    Change(6, a = Whole(t.x));
  } else if (mode == 1) {
    if (!t.out.x) t.out.x = Outwards(t.start.x, middle.x, at.x);
    if (!t.out.y) t.out.y = Outwards(t.start.y, middle.y, at.y);
    {
      Guest g;
      g(0x82473668, {t.screen});
    }
    const bool ends = Ld32(t.screen + 140) >= 3;  // (from behind or in front the two are the other way round)
    t.x += dx * t.out.x / (metre * (ends ? kAcross : kAlong)), t.y += dy * t.out.y / (metre * (ends ? kAlong : kAcross));
    Change(ends ? 5 : 6, a = Whole(t.x));
    Change(ends ? 6 : 5, b = Whole(t.y));
  } else if (mode == 2) {  // around its middle; close to that, sideways
    const float ax = from.x - middle.x, ay = from.y - middle.y, bx = at.x - middle.x, by = at.y - middle.y;
    if (std::min(std::hypot(ax, ay), std::hypot(bx, by)) > 40) t.x += std::atan2(ax * by - ay * bx, ax * bx + ay * by) * 128 / 3.14159265f;
    else t.x += dx / 3;
    Change(2, way * (a = Whole(t.x)));
  } else {
    // The side the finger is on goes with it, up and down or sideways. One of the vinyl's two directions leans then,
    // the other stays: the skew leans the one that is up, for the other the vinyl is turned under it.
    constexpr float kUnits = 4;
    t.x += dx * t.tall / kUnits, t.y += dy * t.wide / kUnits;
    a = Whole(t.x), b = Whole(t.y);
    const float up = way * (Ld8(vinyl + 42) * 3.14159265f / 128 + (Ld8(vinyl + 45) & 127) * 3.14159265f / 64) - view.turn;
    const bool lying = std::fabs(std::cos(up)) < 0.7071f;
    const int lean = lying ? b : a, other = lying ? a : b;
    const uint8_t was = Ld8(vinyl + 45);
    Change(3, way * (lean - other));
    if (lean == other || Ld8(vinyl + 45) != was) Change(2, way * 2 * other);  // (some can't be skewed)
  }
  if (g_changes) ShowVinyl(vinyl, true), g_quickUntil = Seconds() + 1;  // (the script's own time for it)
#ifndef __APPLE__
  static const bool trace = getenv("PS_TOUCH_STEPS") != nullptr;
  if (trace && g_changes)
    PS_LOG("touch", "vinyl%s%s: mode %u, %d %d, middle at %.0f %.0f: x %d y %d turn %u sizes %u %u skew %u", t.copy ? " (copy)" : "", t.one ? " (one size)" : "", mode, a, b, middle.x + 640, middle.y + 360, int16_t(Ld16(vinyl + 38)),
           int16_t(Ld16(vinyl + 40)), Ld8(vinyl + 42), Ld8(vinyl + 43), Ld8(vinyl + 44), Ld8(vinyl + 45));
#endif
}

void VinylFrame() {
  if (g_quickUntil <= 0 || Seconds() < g_quickUntil) return;
  g_quickUntil = 0;
  if (const uint32_t s = VinylScreen(); s && s == g_transform.screen) ShowVinyl(Ld32(s + 132), false);
}

// ---- Photo Mode ----

std::atomic<bool> g_photo{false};       // by touch, with nothing in front of it
std::atomic<uint32_t> g_photoPress{0};  // the app's exit button
bool g_helpHidden = false;

void PhotoFrame() {
  const uint32_t press = g_photoPress.exchange(0);
  if (!PhotoCamera()) {
    g_photo = g_helpHidden = false;  // (its movie is gone, and is as it was the next time)
    return;
  }
  const bool touch = PlayedByTouch();
  bool dialog = false;
  if (touch || g_helpHidden) {
    static std::vector<Clip> clips;
    apt::Read(&clips);
    const Clip* help = nullptr;
    for (const Clip& c : clips) {
      if (c.name == "ConsoleHelp" && clips[c.parent].name == "content") help = &c;
      dialog |= c.name == "popup_mc" && c.shown && c.alpha >= kSeen;
    }
    if (help) apt::Show(*help, !touch), g_helpHidden = touch;
  }
  g_photo = touch && !dialog;
  if (press && g_photo && !Pressing()) PressButton(press);
}

// ---- fingers ----

struct Event {
  uint32_t id;
  FingerIs phase;
  float x, y;
  double at;
};
std::mutex g_eventsLock;
std::vector<Event> g_events;

struct Finger {
  uint32_t id;
  float x0, y0, x, y;
  double since;
};
std::vector<Finger> g_fingers;
enum class Doing { Nothing, Tapping, Scrolling, Panning, Pointing, Leafing, Colour, Sliding, Turning, Vinyl, Reading, Stepping, Pinching, Circling, Waiting, Over };
Doing g_doing = Doing::Nothing;
Screen g_screen;            // as it was when the finger came down, or later
int g_scrollFrom = 0;
float g_steppedX = 0, g_steppedY = 0, g_apart = 0, g_midX = 0, g_midY = 0;
bool g_pinchedOut = false;
int g_leafX = 0, g_leafY = 0;  // the pictures that showed first as the finger came down

Box g_sliderFrom;
struct { float x, y; double at; } g_trail[8];
int g_trailN = 0;
struct { float x = 0, y = 0; double at = 0; int entry = -1; std::string list; } g_lastTap;

constexpr float kSlop = 14;  // a finger that moves less is still a tap

void Tap(float x, float y) {
  Screen& s = g_screen;
  Look(&s);
  auto log = [&](const char* what, int n = -1) {
    if (n >= 0) PS_LOG("touch", "tap at %.0f %.0f: %s %d", x, y, what, n);
    else PS_LOG("touch", "tap at %.0f %.0f: %s", x, y, what);
  };
  const auto last = g_lastTap;
  g_lastTap = {x, y, Seconds(), -1, {}};
  if (s.start) {
    log("START");
    return PressButton(kPadStart);
  }
  if (s.photo) return log("nothing (Photo Mode)");
  if (ColourFrom(s, x, y, x, y, true)) return log(g_colour.ring ? "a colour" : "a shade");
  // A prompt: the one whose line is nearest. Those in one line have wide texts that lie over one another, each to the
  // left of its button: so the first button to the right of the finger.
  const Prompt* hit = nullptr;
  for (const Prompt& p : s.prompts) {
    if (x < p.area.x0 || x > p.area.x1 || y < p.area.y0 || y > p.area.y1) continue;
    if (hit && std::fabs(p.icon.MidY() - hit->icon.MidY()) < 10) {
      auto beside = [&](const Prompt& q) { return x <= q.icon.x1 + 8 ? q.icon.x1 - x : 1000 + x - q.icon.x1; };
      if (beside(p) < beside(*hit)) hit = &p;
    } else if (!hit || std::fabs(p.icon.MidY() - y) < std::fabs(hit->icon.MidY() - y)) {
      hit = &p;
    }
  }
  if (hit) {
    log("button", int(hit->button));
    g_way.to = -1, g_mapWay = {}, g_slide.on = false;
    return PressButton(hit->button);
  }
  if (s.list.there) {
    const List& l = s.list;
    // Twice at the same place: the entry that the first one went to, which the list has moved since.
    if (last.entry >= 0 && last.list == l.selected && g_lastTap.at - last.at < 0.6 && std::hypot(x - last.x, y - last.y) < 40) {
      log("the same entry, open it", last.entry);
      return GoTo(l, last.entry, true);
    }
    const Row* row = nullptr;
    for (const Row& r : l.rows)
      if (std::fabs(y - r.area.MidY()) <= l.pitch * 0.75f && (!row || std::fabs(y - r.area.MidY()) < std::fabs(y - row->area.MidY()))) row = &r;
    if (row && x >= l.area.x0 - 60 && x <= l.area.x1 + 30) {
      const int at = g_way.to >= 0 ? g_way.to : apt::Number(l.selected, -1);
      log(row->index == at ? "open entry" : "to entry", row->index);
      g_lastTap.entry = row->index, g_lastTap.list = l.selected;
      return GoTo(l, row->index, row->index == at);
    }
    return log("beside the list");
  }
  if (!s.picks.thumbs.empty()) {
    const Thumb* t = nullptr;
    auto far = [&](const Thumb& q) { return std::hypot(x - q.picture.MidX(), y - q.picture.MidY()); };
    for (const Thumb& q : s.picks.thumbs)
      if (std::fabs(x - q.picture.MidX()) < 84 && std::fabs(y - q.picture.MidY()) < 56 && (!t || far(q) < far(*t))) t = &q;
    if (!t) return log("beside the pictures");
    int at[4];
    ReadPicks(s.picks.path, at);
    const bool marked = t->column == at[2] && t->row == at[3];
    log(marked ? "open picture" : "to picture", (at[1] + t->row) * 100 + at[0] + t->column);
    return PickTo(s.picks.path, false, at[0] + t->column, at[1] + t->row, marked);
  }
  for (const Slider& l : s.sliders)
    if (x > l.line.x0 - 40 && x < l.line.x1 + 40 && std::fabs(y - l.line.MidY()) < 30) {
      log("slider", l.row);
      g_slide = {true, l.row, std::clamp(x, l.line.x0, l.line.x1), Seconds() + 3};
      return;
    }
  if (s.map) {
    const uint32_t cursor = Ld32(s.map + kCursor);
    if (!cursor) return;
    g_lastTap.entry = -2;
    // Twice at the same place: the icon that the first one went to, which the map has moved since.
    const bool again = last.entry == -2 && g_lastTap.at - last.at < 0.8 && std::hypot(x - last.x, y - last.y) < 30;
    uint32_t over = Ld32(s.map + kOver);
    if (!s.district) {
      // The whole city: to the place, and from there into its district.
      const bool open = again || std::hypot(LdF(cursor + kPlaceX) - x, LdF(cursor + kPlaceY) - y) < 35;
      log(open ? "into the district" : "the city");
      g_mapWay = {s.map, 0, open ? LdF(cursor + kPlaceX) : x, open ? LdF(cursor + kPlaceY) : y, open, Seconds()};
      return;
    }
    const uint32_t icon = again && over ? over : IconAt(s.map, x, y, 48);
    log(!icon ? "the map" : icon == over ? "open icon" : "to icon", icon ? int(Ld32(icon + 184)) : -1);
    if (icon) g_mapWay = {s.map, icon, 0, 0, icon == over, Seconds()};
    return;
  }
  uint32_t only = s.prompts.empty() ? 0 : s.prompts[0].button;
  for (const Prompt& p : s.prompts) only = p.button == only && p.only ? only : 0;
  if (s.results) only = kPadA;
  if (!only && s.prompts.empty() && !s.loading && !Driving()) only = kPadA;  // (a scene that can be skipped)
  if (only) {
    log("anywhere", int(only));
    return PressButton(only);
  }
  log("nothing");
}

void DragBegins(const Finger& f) {
  Screen& s = g_screen;
  Look(&s);
  const float dx = f.x - f.x0, dy = f.y - f.y0;
  g_steppedX = f.x0, g_steppedY = f.y0;
  if (s.map) {
    g_mapWay = {};
    g_doing = s.district ? Doing::Panning : Doing::Pointing;
    g_steppedX = f.x, g_steppedY = f.y;
    return;
  }
  if (s.vinyl && TransformBegins(s.vinyl, f.x, f.y)) {
    g_doing = Doing::Vinyl;
    return;
  }
  if (ColourFrom(s, f.x0, f.y0, f.x, f.y, false)) {
    g_doing = Doing::Colour;
    return;
  }
  for (const Slider& l : s.sliders)
    if (f.x0 > l.line.x0 - 40 && f.x0 < l.line.x1 + 40 && std::fabs(f.y0 - l.line.MidY()) < 30 && std::fabs(dx) > std::fabs(dy)) {
      g_doing = Doing::Sliding;
      g_slide = {true, l.row, std::clamp(f.x, l.line.x0, l.line.x1), Seconds() + 1e9};
      g_sliderFrom = l.line;
      return;
    }
  if (!s.picks.thumbs.empty() && f.y0 > 230 && f.y0 < 480) {
    int at[4];
    ReadPicks(s.picks.path, at);
    g_doing = Doing::Leafing;
    g_leafX = at[0], g_leafY = at[1];
    return;
  }
  const bool onList = s.list.there && f.x0 > s.list.area.x0 - 80 && f.x0 < s.list.area.x1 + 40;
  if (s.list.there && std::fabs(dy) > std::fabs(dx) && (onList || !s.rotates)) {
    g_doing = Doing::Scrolling;
    g_scrollFrom = g_way.to >= 0 ? g_way.to : apt::Number(s.list.selected, 0);
    return;
  }
  g_doing = s.rotates ? Doing::Turning : s.moves && s.sliders.empty() ? Doing::Reading : Doing::Stepping;
}

void Drag(const Finger& f, float dx, float dy) {
  const Screen& s = g_screen;
  switch (g_doing) {
    case Doing::Scrolling: {
      const int to = g_scrollFrom - int(std::lround((f.y - f.y0) / s.list.pitch));
      if (to != g_way.to) GoTo(s.list, to, false);
      break;
    }
    case Doing::Panning:
      if (const uint32_t map = Ld32(s.map + kMap)) PanTo(map, LdF(map + kAtX) - dx / Zoom(map), LdF(map + kAtY) - dy / Zoom(map));
      break;
    case Doing::Leafing: {
      const int x = std::max(0, g_leafX - int(std::lround((f.x - f.x0) / 167))), y = std::max(0, g_leafY - int(std::lround((f.y - f.y0) / 104)));
      if (!g_pickWay.view || x != g_pickWay.x || y != g_pickWay.y) PickTo(s.picks.path, true, x, y, false);
      break;
    }
    case Doing::Colour:
      if (g_colour.on) Paint(g_colour, f.x, f.y, g_colour.turn0 + Angle(g_colour, f.x, f.y) - g_colour.finger0);
      break;
    case Doing::Turning: TurnCamera(dx, dy); break;
    case Doing::Vinyl: TransformTo(f.x, f.y); break;
    case Doing::Sliding: g_slide.x = std::clamp(f.x, g_sliderFrom.x0, g_sliderFrom.x1); break;
    case Doing::Pointing:
      g_mapX += dx, g_mapY += dy;
      break;
    case Doing::Stepping: {
      constexpr float kStep = 55;
      for (; std::fabs(f.y - g_steppedY) >= kStep && g_presses.size() < 4; g_steppedY += f.y > g_steppedY ? kStep : -kStep)
        PressButton(f.y > g_steppedY ? kPadUp : kPadDown);  // (what is above comes down with the finger)
      if (!s.list.there)
        for (; std::fabs(f.x - g_steppedX) >= kStep && g_presses.size() < 4; g_steppedX += f.x > g_steppedX ? kStep : -kStep)
          PressButton(f.x > g_steppedX ? kPadRight : kPadLeft);
      break;
    }
    default: break;
  }
}

void Pinch(float apart, float midX, float midY) {
  const Screen& s = g_screen;
  if (g_apart <= 0) return;
  if (s.photo) {
    ZoomCamera(g_apart / apart);
    g_apart = apart;
    return;
  }
  if (!s.map) return;
  const float by = apart / g_apart;
  if (!s.district) {
    if (by > 1.25f && !g_pinchedOut) {  // into the district that is there
      g_pinchedOut = true;
      g_mapWay = {s.map, 0, midX, midY, true, Seconds()};
      PS_LOG("touch", "fingers apart at %.0f %.0f: into the district", midX, midY);
    }
    return;
  }
  const uint32_t map = Ld32(s.map + kMap);
  if (!map) return;
  // What is between the fingers stays there.
  const float before = Zoom(map);
  const float x = LdF(map + kAtX) + (g_midX - 640) / before, y = LdF(map + kAtY) + (g_midY - 360) / before;
  ZoomTo(map, before * by);
  const float now = Zoom(map);
  PanTo(map, x - (midX - 640) / now, y - (midY - 360) / now);
  if (std::fabs(now - before) < 1e-5f && by < 1) return;  // (as far out as it goes: g_apart stays, so it adds up)
  g_apart = apart, g_midX = midX, g_midY = midY;
}

void DragEnds(const Finger& f, double now) {
  if (g_doing == Doing::Sliding) g_slide.until = Seconds() + 2;
  if (g_doing == Doing::Colour) PaintEnds();
  // As fast as it was moving at its end: over the last tenth of a second.
  float vy = 0;
  for (int i = std::max(0, g_trailN - 8); i < g_trailN; i++)
    if (const auto& t = g_trail[i % 8]; now - t.at < 0.12 && now - t.at > 0.015) {
      vy = float((f.y - t.y) / (now - t.at));
      break;
    }
  if (g_doing == Doing::Scrolling && std::fabs(vy) > 300) {
    const int to = g_scrollFrom - int(std::lround((f.y - f.y0 + vy * 0.22f) / g_screen.list.pitch));
    GoTo(g_screen.list, to, false);
  }
}

void Handle(const Event& e) {
  auto it = std::find_if(g_fingers.begin(), g_fingers.end(), [&](const Finger& f) { return f.id == e.id; });
  auto apart = [] { return std::max(20.f, std::hypot(g_fingers[0].x - g_fingers[1].x, g_fingers[0].y - g_fingers[1].y)); };
  if (e.phase == FingerIs::Down) {
    if (it != g_fingers.end()) g_fingers.erase(it);
    g_fingers.push_back({e.id, e.x, e.y, e.x, e.y, e.at});
    if (g_fingers.size() == 1) {
      g_doing = Doing::Tapping, g_trailN = 0;
    } else if (g_fingers.size() == 2) {
      if (g_doing == Doing::Colour) PaintEnds();
      if (g_doing != Doing::Panning && g_doing != Doing::Pointing) Look(&g_screen);
      // Two fingers beside a list or on a vinyl turn the camera.
      g_doing = g_screen.map || g_screen.photo ? Doing::Pinching : g_screen.rotates ? Doing::Circling : Doing::Over;
      g_mapWay = {}, g_pinchedOut = false;
      g_apart = apart(), g_midX = (g_fingers[0].x + g_fingers[1].x) / 2, g_midY = (g_fingers[0].y + g_fingers[1].y) / 2;
    }
    return;
  }
  if (it == g_fingers.end()) return;
  const float dx = e.x - it->x, dy = e.y - it->y;
  it->x = e.x, it->y = e.y;
  if (g_doing == Doing::Pinching && g_fingers.size() >= 2) {
    Pinch(apart(), (g_fingers[0].x + g_fingers[1].x) / 2, (g_fingers[0].y + g_fingers[1].y) / 2);
  } else if (g_doing == Doing::Circling && g_fingers.size() >= 2) {
    const float x = (g_fingers[0].x + g_fingers[1].x) / 2, y = (g_fingers[0].y + g_fingers[1].y) / 2;
    TurnCamera(x - g_midX, y - g_midY);
    g_midX = x, g_midY = y;
  } else if (g_fingers.size() == 1) {
    g_trail[g_trailN++ % 8] = {e.x, e.y, e.at};
    if (g_doing == Doing::Tapping && std::hypot(e.x - it->x0, e.y - it->y0) > kSlop) DragBegins(*it);
    else if (g_doing == Doing::Waiting && std::hypot(e.x - it->x0, e.y - it->y0) >= 10) DragBegins(*it);
    else if (g_doing != Doing::Tapping) Drag(*it, dx, dy);
  }
  if (e.phase != FingerIs::Up && e.phase != FingerIs::Gone) return;
  const Finger f = *it;
  g_fingers.erase(it);
  if (e.phase == FingerIs::Up && g_fingers.empty()) {
    if (g_doing == Doing::Tapping) Tap(f.x, f.y);
    else DragEnds(f, e.at);
  }
  if (g_doing == Doing::Pinching && g_fingers.size() == 1) {  // the other one goes on moving it
    // Closed as far as it goes and further: back to the whole city.
    const uint32_t map = g_screen.district ? Ld32(g_screen.map + kMap) : 0;
    const Finger& o = g_fingers[0];
    if (g_screen.photo) {
      g_doing = Doing::Waiting;
    } else if (map && std::hypot(o.x - f.x, o.y - f.y) < g_apart * 0.7f) {
      PS_LOG("touch", "fingers together: the whole city");
      PressButton(kPadY);
      g_doing = Doing::Over;
    } else {
      g_doing = g_screen.district ? Doing::Panning : g_screen.map ? Doing::Pointing : Doing::Waiting;
    }
  }
  if (g_doing == Doing::Circling && g_fingers.size() == 1) g_doing = Doing::Waiting;
  if (g_doing == Doing::Waiting && g_fingers.size() == 1 && g_fingers[0].id != e.id) {
    // The one that stays goes on, once it has moved a bit: two are never lifted at quite the same time.
    g_fingers[0].x0 = g_fingers[0].x, g_fingers[0].y0 = g_fingers[0].y;
    g_trailN = 0;
  }
  if (g_fingers.empty()) g_doing = Doing::Nothing;
}

#ifndef __APPLE__
// Desktop tests. PS_TOUCH_DO="<s>:tap:<x>:<y>,<s>:drag:<x>:<y>:<x>:<y>:<how long>,<s>:pinch:<x>:<y>:<apart>:<apart>:<how long>,
// <s>:two:<x>:<y>:<x>:<y>:<how long>,..." (two: both move so, then one is lifted and the other goes on as far again)
// (seconds from the first frame; places in 1280x720): fingers. PS_TOUCH_SEE="<s>,...": what is on the screen then.
void Scripted() {
  static const Clock::time_point t0 = Clock::now();
  const double t = std::chrono::duration<double>(Clock::now() - t0).count();
  struct Act { double at; char what[8]; float v[5]; int state; };
  static std::vector<Act> acts = [] {
    std::vector<Act> a;
    for (const char* p = getenv("PS_TOUCH_DO"); p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : nullptr) {
      Act x{};
      if (sscanf(p, "%lf:%7[a-z]:%f:%f:%f:%f:%f", &x.at, x.what, x.v, x.v + 1, x.v + 2, x.v + 3, x.v + 4) >= 4) a.push_back(x);
    }
    return a;
  }();
  auto put = [](uint32_t id, FingerIs phase, float x, float y) {
    if (phase == FingerIs::Down) NoteTap();
    MenuFinger(id, phase, 0.5 + (x - 640) / 1280 * AspectSqueeze(), y / 720);
  };
  for (size_t i = 0; i < acts.size(); i++) {
    Act& a = acts[i];
    const uint32_t id = uint32_t(i) * 2 + 1;
    if (t < a.at || a.state == 2) continue;
    const bool tap = !strcmp(a.what, "tap"), pinch = !strcmp(a.what, "pinch");
    const float part = tap ? (t > a.at + 0.06 ? 1.f : 0.f) : std::clamp(float((t - a.at) / std::max(0.05f, a.v[4])), 0.f, 1.f);
    const FingerIs phase = a.state == 0 ? FingerIs::Down : part >= 1 ? FingerIs::Up : FingerIs::Moved;
    if (!strcmp(a.what, "photo")) {  // <s>:photo:<1 snapshot, 0 exit>:0: the app's buttons
      a.v[0] != 0 ? PhotoSnapshot() : PhotoExit();
      a.state = 2;
      continue;
    }
    if (!strcmp(a.what, "two")) {
      const float two = std::clamp(float((t - a.at) / std::max(0.05f, a.v[4])), 0.f, 2.f);
      const float x = a.v[0] + (a.v[2] - a.v[0]) * two, y = a.v[1] + (a.v[3] - a.v[1]) * two;
      const bool first = a.state == 0;
      put(id, first ? FingerIs::Down : two >= 2 ? FingerIs::Up : FingerIs::Moved, x - 60, y);
      if (a.state < 3) put(id + 1, first ? FingerIs::Down : two >= 1 ? FingerIs::Up : FingerIs::Moved, x + 60, y);
      a.state = two >= 2 ? 2 : two >= 1 ? 3 : 1;
      continue;
    }
    if (pinch) {
      const float half = (a.v[2] + (a.v[3] - a.v[2]) * (a.state ? part : 0)) / 2;
      put(id, phase, a.v[0] - half, a.v[1]), put(id + 1, phase, a.v[0] + half, a.v[1]);
    } else {
      const float k = tap || !a.state ? 0 : part;
      put(id, phase, a.v[0] + (tap ? 0 : a.v[2] - a.v[0]) * k, a.v[1] + (tap ? 0 : a.v[3] - a.v[1]) * k);
    }
    a.state = phase == FingerIs::Up ? 2 : 1;
  }
  static const char* see = getenv("PS_TOUCH_SEE");
  if (!see || t < atof(see)) return;
  see = strchr(see, ',') ? strchr(see, ',') + 1 : nullptr;
  Screen s;
  Look(&s);
  PS_LOG("touch", "see %.1f: %zu clips%s%s%s%s%s", t, s.clips.size(), PhotoModeByTouch() ? ", photo" : "", s.start ? ", start" : s.results ? ", results" : "", s.loading ? ", loading" : "", s.rotates ? ", rotates" : s.moves ? ", moves" : "", Driving() ? ", driving" : "");
  for (const Prompt& p : s.prompts) PS_LOG("touch", "  prompt %05X: %.0f %.0f %.0f %.0f", p.button, p.area.x0, p.area.y0, p.area.x1, p.area.y1);
  if (s.list.there) {
    PS_LOG("touch", "  list %s = %s of %s, pitch %.1f", s.list.selected.c_str(), apt::Value(s.list.selected).c_str(), apt::Value(s.list.count).c_str(), s.list.pitch);
    for (const Row& r : s.list.rows) PS_LOG("touch", "    %d: %.0f %.0f %.0f %.0f", r.index, r.area.x0, r.area.y0, r.area.x1, r.area.y1);
  }
  if (!s.picks.thumbs.empty()) {
    int at[4];
    ReadPicks(s.picks.path, at);
    PS_LOG("touch", "  %zu pictures of %s: from %d %d, marked %d %d, free %s", s.picks.thumbs.size(), s.picks.path.c_str(), at[0], at[1], at[2], at[3], apt::Value(s.picks.path + ".mbInputEnabled").c_str());
  }
  if (s.wheel >= 0) PS_LOG("touch", "  ring at %.0f %.0f turned by %.2f, shade at %.0f %.0f", s.clips[s.wheel].x, s.clips[s.wheel].y, s.clips[s.wheel].turn, s.shade < 0 ? 0 : apt::BoxOf(s.clips[s.shade]).MidX(), s.shade < 0 ? 0 : apt::BoxOf(s.clips[s.shade]).MidY());
  for (const Slider& l : s.sliders) PS_LOG("touch", "  slider %d%s: %.0f of %.0f - %.0f", l.row, l.on ? " (on)" : "", l.knob.MidX(), l.line.x0, l.line.x1);
  if (s.map) {
    const uint32_t cursor = Ld32(s.map + kCursor), map = s.district ? Ld32(s.map + kMap) : 0;
    PS_LOG("touch", "  map %s, cursor %.0f %.0f over %08X, at %.1f %.1f zoom %.3f", s.district ? "near" : "far", LdF(cursor + kPlaceX), LdF(cursor + kPlaceY), Ld32(s.map + kOver),
           map ? LdF(map + kAtX) : 0, map ? LdF(map + kAtY) : 0, map ? LdF(map + kZoom) : 0);
    for (uint32_t node = Ld32(s.map + kIcons), n = 0; node && node != s.map + kIcons && n < 40; node = Ld32(node), n++)
      PS_LOG("touch", "    icon %08X kind %u: %.0f %.0f", node - 4, Ld32(node - 4 + 184), LdF(node - 4 + kPlaceX), LdF(node - 4 + kPlaceY));
  }
}
#endif

}  // namespace

void MenuFinger(uint32_t id, FingerIs phase, double x, double y) {
  std::lock_guard<std::mutex> lock(g_eventsLock);
  if (g_events.size() > 400) return;
  if (!g_events.empty() && phase == FingerIs::Moved && g_events.back().id == id && g_events.back().phase == phase) g_events.pop_back();
  g_events.push_back({id, phase, float(640 + (x - 0.5) * 1280 / AspectSqueeze()), float(y * 720), Seconds()});
}

bool PhotoModeByTouch() { return g_photo.load(std::memory_order_relaxed); }
void PhotoSnapshot() { g_photoPress = kPadA; }
void PhotoExit() { g_photoPress = kPadB; }

void MenuFingersGone() {
  std::lock_guard<std::mutex> lock(g_eventsLock);
  g_events.clear();
  g_events.push_back({~0u, FingerIs::Gone, 0, 0, 0});
}

void TouchMenuFrame() {
#ifndef __APPLE__
  Scripted();
#endif
  std::vector<Event> events;
  {
    std::lock_guard<std::mutex> lock(g_eventsLock);
    events.swap(g_events);
  }
  g_mapX = g_mapY = 0;
  g_left = g_right = 0;
  if (g_mapWay.view) {
    Screen s;
    Look(&s);
    MapOnTheWay(s);
  }
  for (const Event& e : events) {
    if (e.id == ~0u) g_fingers.clear(), g_doing = Doing::Nothing;
    else Handle(e);
  }
  if (g_fingers.size() == 1) {
    const Finger& f = g_fingers[0];
    if (g_doing == Doing::Reading && g_trailN > 1 && Seconds() - g_trail[(g_trailN - 1) % 8].at < 0.08) {
      // A long text: by the left stick, as fast as the finger goes, so that the text goes with it.
      const auto& t = g_trail[std::max(0, g_trailN - 4) % 8];
      const float dt = float(std::max(0.02, Seconds() - t.at));
      g_left = Stick(-(f.x - t.x) / dt / 500, -(t.y - f.y) / dt / 500);
    }
  }
  Sliding();
  VinylFrame();
  PhotoFrame();
  Picking();
  OnTheWay();
  Presses();
}

void TouchMenuPad(PadState* pad) {
  const uint32_t now = g_buttons.load(std::memory_order_relaxed);
  pad->buttons |= uint16_t(now);
  if (now & kLeftTrigger) pad->leftTrigger = 255;
  if (now & kRightTrigger) pad->rightTrigger = 255;
  if (const uint32_t v = g_left.load(std::memory_order_relaxed)) pad->lx = int16_t(v >> 16), pad->ly = int16_t(v);
  if (const uint32_t v = g_right.load(std::memory_order_relaxed)) pad->rx = int16_t(v >> 16), pad->ry = int16_t(v);
}

void TouchMenuReset() {
  std::lock_guard<std::mutex> lock(g_eventsLock);
  g_events.clear();
  g_fingers.clear();
  g_presses.clear();
  g_press = {};
  g_buttons = 0, g_left = 0, g_right = 0;
  g_way = {}, g_mapWay = {}, g_slide = {}, g_colour = {}, g_pickWay = {}, g_transform = {};
  g_quickUntil = 0, g_painted = false;
  g_photo = g_helpHidden = false, g_photoPress = 0;
  g_doing = Doing::Nothing;
  g_lastTap = {};
  g_screen = {};
}

}  // namespace rt

using namespace rt;

// The map's cursor by the stick, once a frame: (the view), which has the stick's two axes at +216. Where a finger, or
// an icon that was tapped, wants it goes by the same way, so the game pushes the map on at the screen's edges.
PPC_FUNC_IMPL(__imp__sub_823EADF8);
PPC_FUNC(sub_823EADF8) {
  const uint32_t view = ctx.r3.u32;
  const float time = LdF(kFrameTime);
  if ((g_mapX == 0 && g_mapY == 0) || time <= 0) return __imp__sub_823EADF8(ctx, base);
  const uint32_t x = Ld32(view + kInput), y = Ld32(view + kInput + 4);
  StF(view + kInput, g_mapX / time), StF(view + kInput + 4, g_mapY / time);
  g_mapX = g_mapY = 0;
  __imp__sub_823EADF8(ctx, base);
  St32(view + kInput, x), St32(view + kInput + 4, y);
}

// The body's paint each frame, by the triggers and the stick: (the screen). What the car is shown in is worked out
// there after each of their moves, and so after a finger's.
PPC_FUNC_IMPL(__imp__sub_8246D790);
PPC_FUNC(sub_8246D790) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_8246D790(ctx, base);
  if (!std::exchange(g_painted, false)) return;
  Guest g;
  const uint32_t x = g.room, y = g.room + 8;
  const uint32_t hue = g(0x8246DDC0, {screen});
  g(0x8246DD20, {screen, x, y});
  St8(0x832AB109, uint8_t(hue));
  St32(0x832AB14C, Ld32(x)), St32(0x832AB150, Ld32(y));
}
