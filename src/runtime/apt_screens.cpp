// The game's Apt screens, read (apt_screens.h). Addresses: recomp/NOTES.md, "Apt".
#include "apt_screens.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

#include "rt.h"

namespace rt::apt {
namespace {

constexpr uint32_t kPlayer = 0x832ABB54;    // the player's present context: +24 its root, whose +32, +0 is the first clip
constexpr uint32_t kIdentity = 0x8329D7D4;  // a clip without a matrix of its own has this one
constexpr uint32_t kNoColour = 0x8329D7D0;  // (what the box routine wants second)
constexpr uint32_t kLock = 0x83778470, kLockCount = kLock + 32, kLockWait = 0x8207CF5C;
constexpr uint32_t kScripts = 0x837784D0;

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
bool Pointer(uint32_t a) { return a >= 0x40000000 && a < 0xE0000000 && !(a & 3); }

// Calls of the game's routines on this thread, with room of its stack for what they write. Registers are as before after it.
struct Guest {
  PPCContext& ctx = CurrentContext();
  PPCContext saved = ctx;
  uint32_t room = (saved.r1.u32 - 0x1200) & ~0xFu;
  Guest() { ctx.r1.u64 = room - 0x200; }
  ~Guest() { ctx = saved; }
  uint32_t operator()(uint32_t function, std::initializer_list<uint64_t> args) { return uint32_t(CallGuest(function, args)); }
};
struct Locked {
  Guest& g;
  explicit Locked(Guest& guest) : g(guest) { g(0x82A05850, {kLock, kLockWait}); }
  ~Locked() {
    St32(kLockCount, Ld32(kLockCount) - 1);
    g(0x83096BF4, {kLock});
  }
};

std::string String(uint32_t p) {
  if (!Pointer(p) && !(p >= 0x82000000 && p < 0x83800000)) return {};
  const char* s = reinterpret_cast<const char*>(Host(p + 8));
  return std::string(s, strnlen(s, 200));
}

uint32_t Instance(uint32_t clip) {
  const uint32_t c = Ld32(clip + 32);
  return Pointer(c) ? Ld32(c + 4) : 0;
}

void Walk(std::vector<Clip>* out, uint32_t at, int parent, const float* m, int depth) {
  for (int n = 0; Pointer(at) && n < 500; n++, at = Ld32(at + 24)) {
    const uint32_t character = Ld32(at + 32), drawn = Instance(at);
    if (!Pointer(drawn)) continue;
    Clip c;
    c.at = at, c.parent = parent, c.kind = Ld32(character + 8) >> 26;
    memcpy(c.outer, m, sizeof c.outer);
    c.name = String(Ld32(at + 8));
    const Clip* in = parent < 0 ? nullptr : &(*out)[parent];
    c.shown = (!in || in->shown) && Ld32(drawn + 28) >> 31;
    c.alpha = in ? in->alpha : 1;
    if (const uint32_t colour = Ld32(drawn + 12); Pointer(colour) || colour >= 0x82000000) c.alpha *= Ld8(colour + 4) / 255.f;
    c.overlay = in ? in->overlay : -1;
    if (c.name.compare(0, 8, "OVERLAY_") == 0) c.overlay = atoi(c.name.c_str() + 8);
    uint32_t own = Ld32(drawn + 8);
    if (!own) own = kIdentity;
    float a[6], w[6];
    for (int i = 0; i < 6; i++) a[i] = LdF(own + 4 * i);
    w[0] = a[0] * m[0] + a[1] * m[2], w[1] = a[0] * m[1] + a[1] * m[3];
    w[2] = a[2] * m[0] + a[3] * m[2], w[3] = a[2] * m[1] + a[3] * m[3];
    w[4] = a[4] * m[0] + a[5] * m[2] + m[4], w[5] = a[4] * m[1] + a[5] * m[3] + m[5];
    c.x = w[4], c.y = w[5], c.turn = std::atan2(w[1], w[0]);
    const int me = int(out->size());
    const bool goesOn = (c.kind == 5 || c.kind == 9) && c.shown && depth < 24;  // (nothing in a hidden one is seen)
    out->push_back(std::move(c));
    if (const uint32_t list = goesOn ? Ld32(character + 28) : 0; Pointer(list)) Walk(out, Ld32(list), me, w, depth + 1);
  }
}

}  // namespace

void Read(std::vector<Clip>* clips) {
  clips->clear();
  Guest g;
  Locked lock(g);
  uint32_t a = Ld32(kPlayer);
  if (Pointer(a)) a = Ld32(a + 24);
  if (Pointer(a)) a = Ld32(a + 32);
  if (!Pointer(a)) return;
  const float identity[6] = {1, 0, 0, 1, 0, 0};
  Walk(clips, Ld32(a), -1, identity, 0);
}

Box BoxOf(const Clip& clip) {
  Guest g;
  Locked lock(g);
  const uint32_t box = g.room, matrix = g.room + 0x20;
  const float none[4] = {1e8f, 1e8f, -1e8f, -1e8f};
  for (int i = 0; i < 4; i++) StF(box + 4 * i, none[i]);
  for (int i = 0; i < 6; i++) StF(matrix + 4 * i, clip.outer[i]);
  g(0x82B12E68, {clip.at, Ld32(kNoColour), matrix, box});
  Box b{LdF(box), LdF(box + 4), LdF(box + 8), LdF(box + 12)};
  return b.Empty() ? Box{} : b;
}

std::string TextOf(const Clip& clip) {
  const uint32_t drawn = clip.kind == 2 ? Instance(clip.at) : 0;
  return Pointer(drawn) ? String(Ld32(drawn + 44)) : std::string();
}

std::string Value(const std::string& path) {
  if (path.size() > 400) return "undefined";
  Guest g;
  Locked lock(g);
  const uint32_t string = g.room, text = g.room + 0x40, result = g.room + 0x400;
  memcpy(Host(text), path.c_str(), path.size() + 1);
  g(0x82B1D9B0, {string, text});
  const uint32_t root = g(0x82B1F290, {0});
  const uint32_t value = root ? g(0x82B23480, {kScripts, root, 0, string, 1, 1, 0}) : 0;
  St8(result, 0);
  if (value) g(0x82B18640, {value, result});
  g(0x82B1B670, {Ld32(string)});
  const char* s = reinterpret_cast<const char*>(Host(result));
  return value ? std::string(s, strnlen(s, 200)) : "undefined";
}

void Call(const std::string& clip, const char* function, std::initializer_list<float> numbers) {
  if (clip.size() > 400 || strlen(function) > 60 || numbers.size() > 4) return;
  Guest g;
  const uint32_t name = g.room, path = g.room + 0x40, args = g.room + 0x240, result = g.room + 0x300;
  memcpy(Host(name), function, strlen(function) + 1);
  memcpy(Host(path), clip.c_str(), clip.size() + 1);
  // (each is a text, in a doubleword of its own, as the game gives them)
  St32(args, args + 0x10);
  uint32_t n = 0;
  for (const float v : numbers) {
    const uint32_t text = args + 0x40 + 0x18 * n;
    snprintf(reinterpret_cast<char*>(Host(text)), 0x18, "%.4f", v);
    St32(args + 0x10 + 8 * n, 0), St32(args + 0x14 + 8 * n, text);
    n++;
  }
  St8(result, 0);
  g(0x82B20570, {name, result, path, n, args});
}

void Show(const Clip& clip, bool shown) {
  const uint32_t drawn = Instance(clip.at);
  if (!Pointer(drawn)) return;
  const uint32_t was = Ld32(drawn + 28), now = shown ? was | 0x80000000 : was & 0x7FFFFFFF;
  if (now != was) St32(drawn + 28, now);
}

int Number(const std::string& path, int otherwise) {
  const std::string v = Value(path);
  char* end = nullptr;
  const double n = strtod(v.c_str(), &end);
  return end == v.c_str() ? otherwise : int(n);
}

}  // namespace rt::apt
