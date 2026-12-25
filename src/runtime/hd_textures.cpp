// The mods' pictures (hd_textures.h).
//
// sub_82759D60 makes a texture's D3D header when its pack is in memory, and sub_82759F68 gives
// it back. In between, the header is changed to a picture of our own in physical memory: plain
// rows (not tiled), with its mip levels. A texture's record (the game's TextureInfo):
//   +0 its platform part (+24 the D3D header, its fetch constant at +28), +12 name hash,
//   +40 u16 width, +42 u16 height, +76 its texture pack (+24 name hash)
// Textures with the same name (a road is in many of the city's sections) share one picture.
//
// Skies: the game shows two styles at a time (sub_828ACCC0), looks up their four layers by name
// (SKY_STYLE_05_LAYER1, sub_823BDB50) and keeps what it found until the style changes. The disc
// has two of the ten styles that Project Reformed uses. Each of its layers gets a record, a copy
// of the disc's own for that layer, when it is first looked up.
//
// Another choice while the game runs (mods.cpp, ChangeMods): the new packs' pictures are read in the background, then
// between two frames every texture the game has goes back to its own picture or on to its new one.
#include "hd_textures.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "inflate.h"
#include "rt.h"
#include "watch.h"

namespace {

using Clock = std::chrono::steady_clock;

struct Entry {  // (as in the file, little-endian)
  uint32_t name;
  uint32_t pack;  // hash of the texture pack it is for, 0: any
  uint16_t width, height, gameWidth, gameHeight;  // (the game's size, 0: any)
  uint16_t format, levels;  // (format 0: not Project Reformed's picture, the game's)
  uint32_t offset, stored, size;
  uint32_t like;   // the disc has no such texture (skies, the beta HUD): the one whose record is copied
  uint32_t blend;  // 0: as the game has it, 2: additive
};
static_assert(sizeof(Entry) == 40);

// Guest memory for the pictures. The game itself has 447 of the 512 MiB. One that doesn't fit
// stays the game's own.
constexpr uint32_t kMaxBytes = 60u << 20;
// Of that, kept free for Project Reformed's while it is on: it had 41 MiB at most in drives and
// in the garage. HD UI has the rest.
constexpr uint32_t kReformedBytes = 42u << 20, kSkyBytes = 3u << 20;

struct Pack {
  const char* title;
  bool first;  // it can use what is kept free
  FILE* file = nullptr;
  std::vector<Entry> entries{};  // by name, then pack
  std::string path{};
};
Pack g_look{"Visual style", true}, g_hud{"HUD style", true}, g_cops{"Police design", true};  // (before g_reformed)
Pack g_reformed{"Overhaul", true}, g_city{"City", true}, g_barriers{"Race barriers", true}, g_skies{"Skies", true}, g_buttons{"Button icons", false}, g_hdUi{"HD UI", false};
std::vector<std::vector<Entry>> g_old;  // of packs that another choice put away (pictures are known by their entry)
struct Own {  // a texture of the game's as it made it
  uint32_t platform, header, fetch[6];
  uint32_t name, pack;  // (as Find wants them)
  uint16_t width, height;
  uint8_t blend;
};
std::unordered_map<uint32_t, uint32_t> g_ownOf;  // header -> texture: the game gives a header again
std::unordered_map<uint32_t, Own> g_own;  // by its record, while an overhaul is on
bool g_follow = false;
Pack* const kPacks[] = {&g_look, &g_hud, &g_cops, &g_reformed, &g_city, &g_barriers, &g_buttons, &g_hdUi};  // (a texture in several: the first one's)

struct Picture {
  Pack* pack;
  uint32_t addr, mips, bytes;
  bool old = false;  // of a pack that was put away
  uint32_t users = 0;
  Clock::time_point left;  // when it had its last user
};
std::mutex g_mu;
std::unordered_map<const Entry*, Picture> g_pictures;
std::unordered_map<uint32_t, const Entry*> g_users;  // by the D3D header's address
uint32_t g_bytes = 0, g_firstBytes = 0, g_told = 0;
uint32_t g_noRoom = 0;

constexpr uint32_t kDxt3 = 19, kDxt5 = 20, kDxn = 49, kAlphaOnly = 59;  // (59: DXT5A)

void Open(Pack& p, const std::string& path) {
  if (p.file) fclose(p.file);
  p.file = nullptr;
  p.entries.clear();
  p.path = path;
  if (path.empty()) return;
  uint32_t head[4] = {};
  p.file = fopen(path.c_str(), "rb");
  bool ok = p.file && fread(head, sizeof head, 1, p.file) == 1 && !memcmp(head, "PSTX", 4) && head[1] == 1 && head[2] < 4096;
  if (ok) {
    p.entries.resize(head[2]);
    ok = fread(p.entries.data(), sizeof(Entry), head[2], p.file) == head[2];
  }
  if (!ok) {
    PS_LOG("mods", "%s: can't read %s", p.title, path.c_str());
    p.entries.clear();
    return;
  }
  PS_LOG("mods", "on: %s (%zu textures)", p.title, p.entries.size());
}

const Entry* Find(const Pack& p, uint32_t name, uint32_t pack, uint32_t width, uint32_t height) {
  auto e = std::lower_bound(p.entries.begin(), p.entries.end(), name, [](const Entry& x, uint32_t n) { return x.name < n; });
  for (; e != p.entries.end() && e->name == name; ++e)
    if ((!e->pack || e->pack == pack) && (!e->gameWidth || (e->gameWidth == width && e->gameHeight == height))) return &*e;
  return nullptr;
}

uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }
uint32_t Blocks(uint32_t texels) { return std::max((texels + 3) / 4, 1u); }

// Bytes of a level in guest memory: rows of 256 bytes or a multiple; levels 1 and
// up in whole 32x32 blocks and pages (src/gpu/texture.cpp, StorageOf).
uint32_t RowBytes(uint32_t width, uint32_t block, bool base) {
  uint32_t b = Blocks(width);
  return AlignUp((base ? b : AlignUp(b, 32)) * block, 256);
}
uint32_t LevelBytes(uint32_t width, uint32_t height, uint32_t block, bool base) {
  uint32_t rows = Blocks(height);
  return AlignUp(RowBytes(width, block, base) * (base ? rows : AlignUp(rows, 32)), 4096);
}

bool ReadFile(Pack& p, const Entry& e, std::vector<uint8_t>& out) {
  std::vector<uint8_t> in(e.stored);
  if (fseek(p.file, long(e.offset), SEEK_SET) || fread(in.data(), 1, in.size(), p.file) != in.size()) return false;
  out.resize(e.size);
  return std::make_unique<rt::Inflate>(in.data(), in.size(), out.data(), out.size())->Run();
}

// Room for a picture. One without users is kept for the next time until its room is needed,
// at least as long as the GPU may still read it.
bool MakeRoom(const Pack& p, uint32_t bytes) {
  uint32_t kept = 0;
  if (!g_reformed.entries.empty()) kept += kReformedBytes;
  if (!g_skies.entries.empty()) kept += kSkyBytes;
  auto fits = [&] {
    return g_bytes + bytes <= kMaxBytes && (p.first || g_bytes - g_firstBytes + bytes + kept <= kMaxBytes);
  };
  const auto now = Clock::now();
  while (!fits()) {
    auto oldest = g_pictures.end();
    for (auto it = g_pictures.begin(); it != g_pictures.end(); ++it)
      if (!it->second.users && now - it->second.left > std::chrono::milliseconds(250) &&
          (g_bytes + bytes > kMaxBytes || it->second.pack->first == p.first) &&
          (oldest == g_pictures.end() || it->second.left < oldest->second.left))
        oldest = it;
    if (oldest == g_pictures.end()) return false;
    rt::Free(oldest->second.addr);
    g_bytes -= oldest->second.bytes;
    if (oldest->second.pack->first) g_firstBytes -= oldest->second.bytes;
    g_pictures.erase(oldest);
  }
  return true;
}

// Frees the pictures of packs that were put away and that nothing shows any more.
bool FreeOld() {
  bool any = false;
  for (auto it = g_pictures.begin(); it != g_pictures.end();) {
    if (!it->second.old || it->second.users) { ++it; continue; }
    rt::Free(it->second.addr);
    g_bytes -= it->second.bytes;
    if (it->second.pack->first) g_firstBytes -= it->second.bytes;
    it = g_pictures.erase(it), any = true;
  }
  return any;
}

// The light under Undercover Exposed's street lamps: cones and pools on the road, of two small pictures that are at most 6 of 255
// opaque. Their alpha (DXT5: two ends a block) times this.
constexpr uint32_t kLampBlue = 0x9FDC9792, kLampOrange = 0xA88497A6;  // STREETLIGHTBLOOMBLUE_D, _ORANGE_D
float g_lampStrength = 1;
bool LampLight(const Pack& p, const Entry& e) { return &p == &g_city && (e.name == kLampBlue || e.name == kLampOrange) && e.format == kDxt5; }

// Puts the entry's picture (as in the pack: level after level) into its place; returns where its smaller levels are.
uint32_t Fill(const Pack& p, const Entry& e, std::vector<uint8_t>& data, uint32_t addr) {
  const uint32_t block = e.format == kDxt3 || e.format == kDxt5 || e.format == kDxn ? 16 : 8;
  if (g_lampStrength != 1 && LampLight(p, e))
    for (size_t i = 0; i + 16 <= data.size(); i += 16)
      for (int end = 0; end < 2; end++) data[i + end] = uint8_t(std::min(data[i + end] * g_lampStrength + 0.5f, 255.f));
  uint32_t at = addr, mips = 0;
  const uint8_t* src = data.data();
  for (uint32_t i = 0; i < e.levels; i++) {
    const uint32_t w = std::max(e.width >> i, 1), h = std::max(e.height >> i, 1);
    const uint32_t row = Blocks(w) * block, step = RowBytes(w, block, !i);
    if (i == 1) mips = at;
    for (uint32_t y = 0; y < Blocks(h); y++, src += row) memcpy(rt::Host(at + y * step), src, row);
    at += LevelBytes(w, h, block, !i);
  }
  return mips;
}

// The entry's picture in guest memory, or null.
Picture* Load(Pack& p, const Entry& e) {
  if (auto it = g_pictures.find(&e); it != g_pictures.end()) return &it->second;
  const uint32_t block = e.format == kDxt3 || e.format == kDxt5 || e.format == kDxn ? 16 : 8;
  uint32_t bytes = LevelBytes(e.width, e.height, block, true);
  for (uint32_t i = 1; i < e.levels; i++) bytes += LevelBytes(e.width >> i, e.height >> i, block, false);
  uint32_t addr = 0;
  if (!MakeRoom(p, bytes) || !(addr = rt::AllocTop(bytes))) {
    if (g_noRoom++ < 8) PS_LOG("mods", "%s: no room for %08X (%u KiB), the game's own stays", p.title, e.name, bytes >> 10);
    return nullptr;
  }
  std::vector<uint8_t> data;
  if (!ReadFile(p, e, data)) {
    PS_LOG("mods", "%s: picture %08X is damaged", p.title, e.name);
    rt::Free(addr);
    return nullptr;
  }
  rt::WatchHostWrite(addr, bytes);
  const uint32_t mips = Fill(p, e, data, addr);
  g_bytes += bytes;
  if (p.first) g_firstBytes += bytes;
  static const bool trace = getenv("PS_HD_TRACE") != nullptr;
  if (trace) PS_LOG("mods", "%s: %08X, %ux%u, %u KiB", p.title, e.name, e.width, e.height, bytes >> 10);
  if (g_bytes >= g_told + (8u << 20)) {
    g_told = g_bytes;
    PS_LOG("mods", "pictures: %zu in %u MiB", g_pictures.size() + 1, g_bytes >> 20);
  }
  return &g_pictures.emplace(&e, Picture{&p, addr, mips, bytes}).first->second;
}

void Release(uint32_t header) {
  auto user = g_users.find(header);
  if (user == g_users.end()) return;
  Picture& pic = g_pictures.at(user->second);
  if (!--pic.users) pic.left = Clock::now();
  g_users.erase(user);
}

// Points a D3D header at the entry's picture.
bool Give(Pack& p, const Entry& e, uint32_t header) {
  uint32_t fetch[6];
  for (int i = 0; i < 6; i++) fetch[i] = rt::Ld32(header + 28 + 4 * i);
  if ((fetch[0] & 3) != 2 || ((fetch[5] >> 9) & 3) != 1) return false;  // (not a 2D texture)
  Picture* loaded = Load(p, e);
  if (!loaded) return false;
  Picture& pic = *loaded;

  // The fetch constant: the picture's place, size, levels and format; the game's filters,
  // wrapping and channel order stay.
  const uint32_t high = fetch[1] & 0xE0000000;
  fetch[0] = (fetch[0] & 0x003FFFFF) | (AlignUp(e.width, 32) / 32) << 22;  // (the top bit: not tiled)
  fetch[1] = high | (pic.addr & 0x1FFFF000) | (fetch[1] & 0xF00) | e.format;  // (byte order as it is)
  fetch[2] = (e.width - 1u) | (e.height - 1u) << 13;
  if (e.format == kAlphaOnly) {  // white, and the picture's only channel as alpha
    uint32_t from = (fetch[3] >> 1) & 0xFFF, to = 0;
    for (int c = 0; c < 12; c += 3) {
      uint32_t s = (from >> c) & 7;
      to |= (s < 3 ? 5u : s == 3 ? 0u : s) << c;
    }
    fetch[3] = (fetch[3] & ~0x1FFEu) | to << 1;
  }
  fetch[4] = (fetch[4] & ~0x3FCu) | (e.levels - 1u) << 6;
  fetch[5] = (fetch[5] & 0x7FF) | (pic.mips ? high | (pic.mips & 0x1FFFF000) : 0);  // (levels not packed)
  for (int i = 0; i < 6; i++) rt::St32(header + 28 + 4 * i, fetch[i]);
  pic.users++;
  g_users[header] = &e;
  return true;
}

// The picture for a texture of the game's, if any (`p`: its pack).
const Entry* Pick(const Own& t, Pack** p) {
  bool own = false;
  for (Pack* q : kPacks) {
    const Entry* e = Find(*q, t.name, t.pack, t.width, t.height);
    if (e && q->first && !e->format) own = true;
    if (!e || (own && q->first)) continue;
    if (!Load(*q, *e)) continue;
    return *p = q, e;
  }
  return nullptr;
}

// Is the texture still there? (Some go with all the memory they are in, without the game's routine for that.)
bool Alive(uint32_t texture, const Own& t) {
  return rt::Ld32(texture) == t.platform && rt::Ld32(texture + 12) == t.name && rt::Ld32(t.platform + 24) == t.header;
}

bool On() {
  return std::any_of(std::begin(kPacks), std::end(kPacks), [](const Pack* p) { return !p->entries.empty(); });
}

// ---- textures the disc doesn't have: skies, the beta HUD's, some of Undercover Exposed's cars' ----

constexpr uint32_t kBlendAt = 58;  // (a byte of the texture's record: 0 copied, 1 blended, 2 added)
constexpr uint32_t kRecordBytes = 128, kPlatformBytes = 32, kHeaderBytes = 64;
struct Layer {
  uint32_t record = 0, header = 0, like = 0;
};
std::unordered_map<uint32_t, Layer> g_layers;  // by name hash
uint32_t g_layerMemory = 0, g_layerRoom = 0;   // for the next ones
int g_styles[2] = {-1, -1};                    // shown now
Clock::time_point g_sweep{};                   // when to free pictures of an earlier choice
uint32_t g_noRoomBefore = 0;                   // (g_noRoom as that choice came)

uint32_t LayerName(int style, int layer) {
  char s[32];
  snprintf(s, sizeof s, "SKY_STYLE_%02d_LAYER%d", style, layer);
  uint32_t h = 0xFFFFFFFF;
  for (const char* c = s; *c; c++) h = h * 33 + uint8_t(*c);
  return h;
}

// The layer's record, made from the disc's (`like`); 0: the game's own answer stands.
uint32_t LayerRecord(Pack& p, const Entry& e, uint32_t like) {
  Layer& layer = g_layers[e.name];
  if (!layer.record) {
    const uint32_t platform = like ? rt::Ld32(like) : 0, header = platform ? rt::Ld32(platform + 24) : 0;
    if (!header) return 0;
    const uint32_t each = kRecordBytes + kPlatformBytes + kHeaderBytes;
    if (!g_layerRoom) {
      const uint32_t more = uint32_t(g_skies.entries.size() + g_hud.entries.size() + g_reformed.entries.size());
      if (!(g_layerMemory = rt::Alloc(rt::Region::Virtual, more * each))) return 0;
      g_layerRoom = more;
    }
    const uint32_t at = g_layerMemory;
    g_layerMemory += each, g_layerRoom--;
    memcpy(rt::Host(at), rt::Host(like), kRecordBytes);
    memcpy(rt::Host(at + kRecordBytes), rt::Host(platform), kPlatformBytes);
    memcpy(rt::Host(at + kRecordBytes + kPlatformBytes), rt::Host(header), kHeaderBytes);
    layer.header = at + kRecordBytes + kPlatformBytes;
    rt::St32(at, at + kRecordBytes);
    rt::St32(at + kRecordBytes + 24, layer.header);
    rt::St32(at + 12, e.name);
    if (e.gameWidth) rt::St16(at + 40, e.gameWidth), rt::St16(at + 42, e.gameHeight);
    if (e.blend) rt::St8(at + kBlendAt, uint8_t(e.blend));
    layer.record = at, layer.like = like;
    // (as the disc's own layer is, not as we have changed that one)
    if (auto o = g_own.find(like); o != g_own.end())
      for (int i = 0; i < 6; i++) rt::St32(layer.header + 28 + 4 * i, o->second.fetch[i]);
  }
  if (!g_users.count(layer.header) && !Give(p, e, layer.header)) return 0;
  return layer.record;
}

}  // namespace

namespace rt {

static const std::pair<Pack*, std::string TexturePacks::*> kPaths[] = {
    {&g_look, &TexturePacks::look}, {&g_hud, &TexturePacks::hud}, {&g_cops, &TexturePacks::cops}, {&g_reformed, &TexturePacks::reformed},
    {&g_city, &TexturePacks::city}, {&g_barriers, &TexturePacks::barriers}, {&g_skies, &TexturePacks::skies}, {&g_buttons, &TexturePacks::buttons}, {&g_hdUi, &TexturePacks::hdUi}};

void SetHdTextures(const TexturePacks& packs, bool follow) {
  std::lock_guard<std::mutex> l(g_mu);
  g_pictures.clear(), g_users.clear(), g_layers.clear(), g_own.clear(), g_ownOf.clear(), g_old.clear();  // (the last session's guest memory is gone)
  g_bytes = g_firstBytes = g_told = g_noRoom = g_layerMemory = g_layerRoom = 0;
  g_styles[0] = g_styles[1] = -1;
  g_follow = follow, g_sweep = {}, g_noRoomBefore = 0;
  for (auto [pack, path] : kPaths) Open(*pack, packs.*path);
}

bool OtherPictures(const TexturePacks& packs) {
  std::lock_guard<std::mutex> l(g_mu);
  for (auto [pack, path] : kPaths)
    if (pack->path != packs.*path) return true;
  return false;
}

// (What is shown stays as it is until ShowPictures. A texture that is made meanwhile gets its new picture at once.)
void ReadPictures(const TexturePacks& packs) {
  std::vector<uint32_t> textures;
  {
    std::lock_guard<std::mutex> l(g_mu);
    g_noRoomBefore = g_noRoom;
    for (auto [pack, path] : kPaths) {
      if (pack->path == packs.*path) continue;
      for (auto& [entry, picture] : g_pictures)
        if (picture.pack == pack) picture.old = true;
      g_old.push_back(std::move(pack->entries));
      Open(*pack, packs.*path);
    }
    for (auto it = g_own.begin(); it != g_own.end();) {
      if (Alive(it->first, it->second)) textures.push_back(it++->first);
      else Release(it->second.header), g_ownOf.erase(it->second.header), it = g_own.erase(it);
    }
  }
  for (uint32_t texture : textures) {  // (the game can have the lock in between)
    std::lock_guard<std::mutex> l(g_mu);
    Pack* p;
    if (auto own = g_own.find(texture); own != g_own.end()) Pick(own->second, &p);
  }
}

uint32_t ShowPictures() {
  std::lock_guard<std::mutex> l(g_mu);
  uint32_t changed = 0;
  auto show = [&](uint32_t header, const uint32_t* fetch, Pack* p, const Entry* e) {
    Release(header);
    for (int i = 0; i < 6; i++) rt::St32(header + 28 + 4 * i, fetch[i]);
    if (e) Give(*p, *e, header);
    changed++;
  };
  auto shown = [](uint32_t header) {
    auto u = g_users.find(header);
    return u == g_users.end() ? nullptr : u->second;
  };
  for (const auto& [texture, own] : g_own) {
    if (!Alive(texture, own)) continue;
    Pack* p = nullptr;
    const Entry* e = Pick(own, &p);
    if (e == shown(own.header)) continue;
    show(own.header, own.fetch, p, e);
    rt::St8(texture + kBlendAt, e && e->blend ? uint8_t(e->blend) : own.blend);
  }
  for (auto& [name, layer] : g_layers) {
    if (!layer.header) continue;
    Pack* p = nullptr;
    const Entry* e = nullptr;
    for (Pack* q : {&g_skies, &g_hud, &g_reformed}) {
      auto h = std::lower_bound(q->entries.begin(), q->entries.end(), name, [](const Entry& x, uint32_t n) { return x.name < n; });
      if (!e && h != q->entries.end() && h->name == name && (q == &g_skies || h->like)) e = &*h, p = q;
    }
    const Entry* now = shown(layer.header);
    if (e == now || (e && p == &g_skies && !now)) continue;  // (a sky style that isn't shown: when it is)
    if (auto like = g_own.find(layer.like); like != g_own.end()) show(layer.header, like->second.fetch, p, e);
  }
  // The pictures of what was put away: the GPU may still read them for a moment.
  g_sweep = Clock::now() + std::chrono::milliseconds(500);
  return changed;
}

void SetLampStrength(float strength) {
  std::lock_guard<std::mutex> l(g_mu);
  if (strength == g_lampStrength) return;
  g_lampStrength = strength;
  for (auto& [entry, pic] : g_pictures) {
    std::vector<uint8_t> data;
    if (pic.old || !LampLight(*pic.pack, *entry) || !ReadFile(*pic.pack, *entry, data)) continue;
    rt::WatchHostWrite(pic.addr, pic.bytes);
    Fill(*pic.pack, *entry, data, pic.addr);
  }
}

std::string PicturesShown() {
  std::lock_guard<std::mutex> l(g_mu);
  std::map<std::string, std::pair<uint32_t, uint32_t>> n;  // by pack: how many, a sum that tells which
  for (const auto& [header, entry] : g_users) {
    auto& [count, sum] = n[g_pictures.at(entry).pack->title];
    count++, sum += (entry->name ^ entry->width) * 2654435761u;
  }
  std::string s;
  for (const auto& [title, c] : n) {
    char one[96];
    snprintf(one, sizeof one, "%s%s %u (%08X)", s.empty() ? "" : ", ", title.c_str(), c.first, c.second);
    s += one;
  }
  return s;
}

void PicturesFrame() {
  if (g_sweep == Clock::time_point{} || Clock::now() < g_sweep) return;
  bool again = false;
  {
    std::lock_guard<std::mutex> l(g_mu);
    g_sweep = {};
    const bool freed = FreeOld(), short_ = g_noRoomBefore != g_noRoom;
    g_noRoomBefore = g_noRoom;
    again = freed && short_;
  }
  if (again) ShowPictures();  // (those that had no room beside the earlier ones)
}

}  // namespace rt

PPC_FUNC_IMPL(__imp__sub_82759D60);
PPC_FUNC(sub_82759D60) {
  const uint32_t texture = ctx.r3.u32;
  __imp__sub_82759D60(ctx, base);
  const uint32_t platform = rt::Ld32(texture), header = platform ? rt::Ld32(platform + 24) : 0;
  if (!header) return;
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_follow && !On()) return;
  Release(header);
  const uint32_t owner = rt::Ld32(texture + 76);
  Own own{platform, header, {}, rt::Ld32(texture + 12), owner ? rt::Ld32(owner + 24) : 0, rt::Ld16(texture + 40), rt::Ld16(texture + 42),
          rt::Ld8(texture + kBlendAt)};
  if (g_follow) {
    for (int i = 0; i < 6; i++) own.fetch[i] = rt::Ld32(header + 28 + 4 * i);
    if (auto of = g_ownOf.find(header); of != g_ownOf.end() && of->second != texture) g_own.erase(of->second);
    g_ownOf[header] = texture, g_own[texture] = own;
  }
  Pack* p;
  const Entry* e = Pick(own, &p);
  if (e && Give(*p, *e, header) && e->blend) rt::St8(texture + kBlendAt, uint8_t(e->blend));
}

PPC_FUNC_IMPL(__imp__sub_82759F68);
PPC_FUNC(sub_82759F68) {
  const uint32_t texture = ctx.r3.u32, platform = rt::Ld32(texture), header = platform ? rt::Ld32(platform + 24) : 0;
  __imp__sub_82759F68(ctx, base);
  if (!header) return;
  std::lock_guard<std::mutex> l(g_mu);
  if (g_own.erase(texture)) g_ownOf.erase(header);
  Release(header);
}

// The texture with a name (r3 its hash; r4: a default one if there is none).
PPC_FUNC_IMPL(__imp__sub_823BDB50);
PPC_FUNC(sub_823BDB50) {
  Pack* p = &g_skies;
  std::unique_lock<std::mutex> l(g_mu);
  const Entry* e = p->entries.empty() ? nullptr : Find(*p, ctx.r3.u32, 0, 0, 0);
  for (Pack* q : {&g_hud, &g_reformed}) {
    if (e || q->entries.empty()) continue;
    auto h = std::lower_bound(q->entries.begin(), q->entries.end(), ctx.r3.u32, [](const Entry& x, uint32_t n) { return x.name < n; });
    if (h != q->entries.end() && h->name == ctx.r3.u32 && h->like) e = &*h, p = q;
  }
  const uint32_t likeName = e ? e->like : 0;
  l.unlock();
  if (!e) return __imp__sub_823BDB50(ctx, base);
  PPCContext like = ctx;
  like.r3.u64 = likeName, like.r4.u64 = 0;
  __imp__sub_823BDB50(like, base);
  uint32_t record = 0;
  {
    std::lock_guard<std::mutex> l(g_mu);  // (e stays: another choice only puts entries away)
    record = LayerRecord(*p, *e, like.r3.u32);
  }
  if (!record) return __imp__sub_823BDB50(ctx, base);
  ctx.r3.u64 = record;
}

// The two sky styles to show (r3, r4), and how much of each (f1); every frame.
PPC_FUNC_IMPL(__imp__sub_828ACCC0);
PPC_FUNC(sub_828ACCC0) {
  const int now[2] = {ctx.r3.s32, ctx.r4.s32};
  if (memcmp(now, g_styles, sizeof now) && (g_follow || !g_skies.entries.empty())) {
    std::lock_guard<std::mutex> l(g_mu);
    PS_LOG("mods", "skies: styles %d and %d", now[0], now[1]);
    for (int old : g_styles)
      for (int i = 1; i <= 4 && old != now[0] && old != now[1]; i++)
        if (auto layer = g_layers.find(LayerName(old, i)); layer != g_layers.end()) Release(layer->second.header);
    // (One that is back may still be known to the game, which doesn't look it up again then.)
    for (int style : now)
      for (int i = 1; i <= 4; i++) {
        const Entry* e = Find(g_skies, LayerName(style, i), 0, 0, 0);
        auto layer = e ? g_layers.find(e->name) : g_layers.end();
        if (layer != g_layers.end() && layer->second.header && !g_users.count(layer->second.header)) Give(g_skies, *e, layer->second.header);
      }
    memcpy(g_styles, now, sizeof now);
  }
  __imp__sub_828ACCC0(ctx, base);
}
