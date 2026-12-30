// XAM imports: profile, input, content (saves), UI, tasks, loader, messages.
#include <fstream>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <deque>
#include <map>
#include <mutex>
#include <vector>

#include "../core/known_dlc.h"
#include "driving.h"
#include "game_speed.h"
#include "gpu.h"
#include "files.h"
#include "input.h"
#include "objects.h"
#include "packages.h"
#include "pause.h"
#include "profile.h"
#include "threads.h"
#include "gyro.h"
#include "remap.h"
#include "touch_drive.h"
#include "touch_ui.h"

namespace fs = std::filesystem;

namespace {
std::string PathString(const fs::path& p) {
  auto u = p.u8string();
  return std::string(u.begin(), u.end());
}
}  // namespace
using namespace rt;

namespace {
constexpr uint32_t ERROR_SUCCESS_ = 0;
constexpr uint32_t ERROR_PATH_NOT_FOUND_ = 3;
constexpr uint32_t ERROR_ACCESS_DENIED_ = 5;
constexpr uint32_t ERROR_NO_MORE_FILES_ = 18;
constexpr uint32_t ERROR_FILE_EXISTS_ = 80;
constexpr uint32_t ERROR_INSUFFICIENT_BUFFER_ = 122;
constexpr uint32_t ERROR_IO_PENDING_ = 997;
constexpr uint32_t ERROR_DEVICE_NOT_CONNECTED_ = 1167;
constexpr uint32_t ERROR_NOT_FOUND_ = 1168;
constexpr uint32_t ERROR_CANCELLED_ = 1223;
constexpr uint32_t ERROR_FUNCTION_FAILED_ = 1627;

constexpr uint32_t kDeviceId = 1;                  // the one storage device we report

// The signed-in player (profile.h): set before boot, read by game threads after.
rt::Profile g_profile;

// Completes an XOVERLAPPED and returns what the import should return.
uint32_t Complete(uint32_t overlapped, uint32_t result, uint32_t length = 0) {
  if (!overlapped) return result;
  St32(overlapped + 0, result);
  St32(overlapped + 4, length);
  St32(overlapped + 0x18, result);
  uint32_t ev = Ld32(overlapped + 0xC);
  if (ev) {
    uint32_t obj;
    if (HandleObject(ev, &obj)) SetEvent(obj);
  }
  if (Ld32(overlapped + 0x10)) PS_LOG("xam", "overlapped completion routine %08X not called", Ld32(overlapped + 0x10));
  return ERROR_IO_PENDING_;
}

uint32_t StackArg(PPCContext& ctx, int index) { return Ld32(ctx.r1.u32 + 0x54 + (index - 8) * 8); }

void PutWide(uint32_t p, const char* s, uint32_t maxChars) {
  uint32_t i = 0;
  for (; s[i] && i + 1 < maxChars; i++) St16(p + i * 2, (uint8_t)s[i]);
  St16(p + i * 2, 0);
}

// ---- enumerators ----
struct Enumerator : HandleData {
  uint32_t itemSize = 0;
  std::vector<std::vector<uint8_t>> items;  // big-endian item bytes
  size_t pos = 0;
};

std::string SaveRoot() {
  return g_profile.saveDir.empty() ? (fs::u8path(AppRoot()) / "save").string() : g_profile.saveDir;
}

// Like the 360, each save keeps its content type and display name (the name
// the dashboard and the game show) apart from its file name, which the game
// picks (Undercover: NFS_UNDERCOVER). They live in <file>.xcontent beside it:
// line 1 the content type in hex, line 2 the display name (UTF-8).
struct ContentMeta {
  uint32_t type = 1;  // saved game
  std::string displayName;
};
fs::path MetaPath(const std::string& file) { return fs::u8path(SaveRoot()) / fs::u8path(file + ".xcontent"); }
ContentMeta ReadMeta(const std::string& file) {
  ContentMeta m;
  m.displayName = file;
  std::ifstream in(MetaPath(file));
  std::string type, name;
  if (std::getline(in, type) && std::getline(in, name)) {
    m.type = (uint32_t)strtoul(type.c_str(), nullptr, 16);
    m.displayName = name;
  }
  return m;
}
void WriteMeta(const std::string& file, const ContentMeta& m) {
  std::ofstream out(MetaPath(file), std::ios::trunc);
  char type[16];
  snprintf(type, sizeof type, "%08X", m.type);
  out << type << "\n" << m.displayName << "\n";
}
// UTF-16BE guest string -> UTF-8
std::string WideToUtf8(uint32_t p, uint32_t maxChars) {
  std::string out;
  for (uint32_t i = 0; i < maxChars; i++) {
    uint32_t c = Ld16(p + i * 2);
    if (!c) break;
    if (c < 0x80) out += char(c);
    else if (c < 0x800) out += char(0xC0 | c >> 6), out += char(0x80 | (c & 0x3F));
    else out += char(0xE0 | c >> 12), out += char(0x80 | ((c >> 6) & 0x3F)), out += char(0x80 | (c & 0x3F));
  }
  return out;
}

// XCONTENT_DATA (0x134): deviceId, contentType, displayName[128] (wchar), fileName[42]
std::vector<uint8_t> ContentData(uint32_t type, const std::string& file, const std::string& display) {
  std::vector<uint8_t> d(0x134, 0);
  auto be32 = [&](size_t o, uint32_t v) {
    for (int i = 0; i < 4; i++) d[o + i] = uint8_t(v >> (24 - 8 * i));
  };
  be32(0, kDeviceId);
  be32(4, type);
  // UTF-8 -> UTF-16BE
  size_t o = 8;
  for (size_t i = 0; i < display.size() && o < 8 + 127 * 2;) {
    uint32_t c = (uint8_t)display[i++];
    if (c >= 0xE0 && i + 1 < display.size()) {
      c = ((c & 0x0F) << 12) | ((display[i] & 0x3F) << 6) | (display[i + 1] & 0x3F);
      i += 2;
    } else if (c >= 0xC0 && i < display.size()) {
      c = ((c & 0x1F) << 6) | (display[i] & 0x3F);
      i += 1;
    }
    d[o] = uint8_t(c >> 8);
    d[o + 1] = uint8_t(c);
    o += 2;
  }
  memcpy(&d[0x108], file.data(), std::min<size_t>(file.size(), 42));  // (42 chars, not always 0-terminated)
  return d;
}

// Downloadable content: the supported Undercover packages (known_dlc.h) anywhere
// below <root>/DLC, found once (on the game's first look) and read in place.
std::vector<std::shared_ptr<StfsPackage>>& DlcPackages() {
  static std::vector<std::shared_ptr<StfsPackage>> pkgs = [] {
    auto v = ScanContentPackages((fs::u8path(AppRoot()) / "DLC").string());
    PS_LOG("dlc", "%zu packages in DLC", v.size());
    std::erase_if(v, [](const std::shared_ptr<StfsPackage>& p) {
      const bool supported = ps::FindSupportedDlc(p->fileName, p->displayName) != nullptr;
      PS_LOG("dlc", "  \"%s\" (%s)%s", p->displayName.c_str(), p->fileName.c_str(),
             supported ? "" : ": left out, not supported");
      return !supported;
    });
    return v;
  }();
  return pkgs;
}
std::shared_ptr<StfsPackage> FindDlc(const std::string& file) {
  for (auto& p : DlcPackages())
    if (p->fileName.size() == file.size() && std::equal(file.begin(), file.end(), p->fileName.begin(), [](char a, char b) {
          return tolower((unsigned char)a) == tolower((unsigned char)b);
        }))
      return p;
  return nullptr;
}
}  // namespace

// ------------------------------------------------------------------ system

GUEST_IMPORT(XamGetSystemVersion) { RT_RETURN(0x20446700); }  // 2.0.17511.0
GUEST_IMPORT(XamGetExecutionId) {
  static uint32_t info = 0;
  if (!info) {
    info = Alloc(Region::System, 0x18, 0x10);
    St32(info + 0, 0x37D3322A);  // media id
    St32(info + 4, 0);           // version
    St32(info + 8, 0);           // base version
    St32(info + 12, 0x45410876); // title id
    St8(info + 16, 0);           // platform
    St8(info + 17, 0);           // executable type
    St8(info + 18, 1);           // disc number
    St8(info + 19, 1);           // disc count
    St32(info + 20, 0);
  }
  St32(ARG(3), info);
  RT_RETURN(STATUS_SUCCESS);
}

GUEST_IMPORT(XamAlloc) {
  // (flags, size, out*)
  uint32_t a = Alloc(Region::Virtual, ARG(4), 0x1000);
  St32(ARG(5), a);
  RT_RETURN(a ? ERROR_SUCCESS_ : 0x8007000E);
}
GUEST_IMPORT(XamFree) {
  Free(ARG(3));
  RT_RETURN(ERROR_SUCCESS_);
}

GUEST_IMPORT(XamLoaderGetLaunchDataSize) {
  if (ARG(3)) St32(ARG(3), 0);
  RT_RETURN(ERROR_NOT_FOUND_);
}
GUEST_IMPORT(XamLoaderGetLaunchData) { RT_RETURN(ERROR_NOT_FOUND_); }
GUEST_IMPORT(XamLoaderSetLaunchData) { RT_RETURN(ERROR_SUCCESS_); }
GUEST_IMPORT(XamLoaderLaunchTitle) {
  PS_LOG("xam", "XamLoaderLaunchTitle('%s'): exiting", ARG(3) ? (const char*)Host(ARG(3)) : "");
  _Exit(0);
}
GUEST_IMPORT(XamLoaderTerminateTitle) {
  PS_LOG("xam", "XamLoaderTerminateTitle: exiting");
  _Exit(0);
}

// ------------------------------------------------------------------ profile

namespace rt {
void SetProfile(const Profile& profile) {
  g_profile = profile;
  PS_LOG("xam", "profile '%s' (%016llX), saves in %s", g_profile.gamertag.c_str(), (unsigned long long)g_profile.xuid,
         g_profile.saveDir.empty() ? "save" : g_profile.saveDir.c_str());
}
void ProfileStart() {
  const char* env = getenv("PS_PROFILE");
  if (!env || !*env) return;
  Profile p;
  const std::string v = env;
  const size_t xuid = v.find(','), dir = xuid == std::string::npos ? xuid : v.find(',', xuid + 1);
  p.gamertag = v.substr(0, xuid);
  if (xuid != std::string::npos) p.xuid = strtoull(v.c_str() + xuid + 1, nullptr, 16);
  if (dir != std::string::npos) p.saveDir = (fs::u8path(AppRoot()) / "save" / fs::u8path(v.substr(dir + 1))).string();
  SetProfile(p);
}
}  // namespace rt

GUEST_IMPORT(XamUserGetSigninState) { RT_RETURN(ARG(3) == 0 ? 1 : 0); }  // signed in locally

GUEST_IMPORT(XamUserGetSigninInfo) {
  // (user, flags, info*) ; XUSER_SIGNIN_INFO 0x28
  uint32_t p = ARG(5);
  memset(Host(p), 0, 0x28);
  if (ARG(3) != 0) RT_RETURN(0x534);  // ERROR_NO_SUCH_USER
  St64(p, g_profile.xuid);
  St32(p + 8, 0);
  St32(p + 12, 1);
  strncpy((char*)Host(p + 0x18), g_profile.gamertag.c_str(), 15);
  RT_RETURN(ERROR_SUCCESS_);
}

GUEST_IMPORT(XamUserGetXUID) {
  if (ARG(3) != 0) RT_RETURN(0x534);
  St64(ARG(5), g_profile.xuid);
  RT_RETURN(ERROR_SUCCESS_);
}

GUEST_IMPORT(XamUserGetName) {
  if (ARG(3) != 0) RT_RETURN(0x534);
  uint32_t n = std::min<uint32_t>(ARG(5), 16);
  if (n) {
    strncpy((char*)Host(ARG(4)), g_profile.gamertag.c_str(), n);
    St8(ARG(4) + n - 1, 0);
  }
  RT_RETURN(ERROR_SUCCESS_);
}

GUEST_IMPORT(XamUserCheckPrivilege) {
  // (user, privilege, result*) ; no online privileges
  St32(ARG(5), 0);
  RT_RETURN(ERROR_SUCCESS_);
}
GUEST_IMPORT(XamUserAreUsersFriends) {
  if (ARG(6)) St32(ARG(6), 0);
  RT_RETURN(Complete(ARG(7), ERROR_SUCCESS_));
}
GUEST_IMPORT(XamUserGetMembershipTierFromXUID) { RT_RETURN(0); }
GUEST_IMPORT(XamUserGetOnlineCountryFromXUID) { RT_RETURN(103); }

GUEST_IMPORT(XamUserReadProfileSettings) {
  // (titleId, user, xuidCount, xuids*, settingCount, settingIds*, bufferSize*, buffer*, overlapped)
  uint32_t count = ARG(7), ids = ARG(8), sizePtr = ARG(9), buf = ARG(10), ov = StackArg(ctx, 8);
  uint32_t need = 8 + count * 0x28;
  if (!buf || Ld32(sizePtr) < need) {
    St32(sizePtr, need);
    RT_RETURN(ERROR_INSUFFICIENT_BUFFER_);
  }
  St32(buf, count);
  St32(buf + 4, buf + 8);
  for (uint32_t i = 0; i < count; i++) {
    uint32_t s = buf + 8 + i * 0x28;
    memset(Host(s), 0, 0x28);
    St32(s + 0, 0);  // source: default/no value
    St32(s + 8, ARG(4));
    St32(s + 0x10, Ld32(ids + i * 4));
  }
  RT_RETURN(Complete(ov, ERROR_SUCCESS_));
}
GUEST_IMPORT(XamUserWriteProfileSettings) { RT_RETURN(Complete(ARG(8), ERROR_SUCCESS_)); }

GUEST_IMPORT(XamUserCreateAchievementEnumerator) {
  // (titleId, user, xuid, flags, offset, count, bufferSize*, handle*)
  auto e = std::make_shared<Enumerator>();
  if (ARG(9)) St32(ARG(9), 0x20);
  St32(ARG(10), NewHandle(0, e));
  RT_RETURN(ERROR_SUCCESS_);
}
GUEST_IMPORT(XamUserCreateStatsEnumerator) { RT_RETURN(ERROR_FUNCTION_FAILED_); }
GUEST_IMPORT(XamParseGamerTileKey) { RT_RETURN(ERROR_FUNCTION_FAILED_); }
GUEST_IMPORT(XamReadTileToTexture) { RT_RETURN(ERROR_FUNCTION_FAILED_); }
GUEST_IMPORT(XamWriteGamerTile) { RT_RETURN(ERROR_FUNCTION_FAILED_); }

// ------------------------------------------------------------------ input (no controller yet)

// ---- input: XInput over the platform's controller provider (input.h) ----
namespace {
std::atomic<rt::PadProvider> g_padProvider{nullptr};
std::atomic<rt::RumbleSink> g_rumbleSink{nullptr};
constexpr uint32_t ERROR_EMPTY_ = 4306;

rt::PadState Pad(uint32_t user) {
  rt::PadProvider p = g_padProvider.load();
  if (user > 3) return {};
  // Remapped driving controls first (in a race only), on the controller as it is: the touch UI
  // presses the game's own buttons.
  const rt::PadState real = p ? p(user) : rt::PadState{};
  rt::NoteController(user, real);
  rt::PadState s = rt::TouchPad(user, rt::DriveRemap(user, real));
  rt::TouchDrive(user, &s);  // (these two in a race only)
  rt::GyroSteer(user, &s);
  rt::PressPause(user, &s);
  return s;
}
// User 0xFF means "any controller": the first connected one.
uint32_t ResolveUser(uint32_t user) {
  if (user != 0xFF) return user;
  for (uint32_t i = 0; i < 4; i++)
    if (Pad(i).connected) return i;
  return 0;
}
void StoreGamepad(uint32_t a, const rt::PadState& s) {  // XINPUT_GAMEPAD, 12 bytes
  St16(a, s.buttons);
  St8(a + 2, s.leftTrigger);
  St8(a + 3, s.rightTrigger);
  St16(a + 4, uint16_t(s.lx));
  St16(a + 6, uint16_t(s.ly));
  St16(a + 8, uint16_t(s.rx));
  St16(a + 10, uint16_t(s.ry));
}

// Keystrokes are made from button and stick transitions between polls.
struct KeyQueue {
  std::mutex mu;
  uint32_t prev[4] = {};
  std::vector<std::pair<uint32_t, uint32_t>> events;  // (user, vk | flags << 16)
} g_keys;
uint32_t KeyBits(const rt::PadState& s) {
  uint32_t b = s.buttons;
  if (s.leftTrigger > 30) b |= 1u << 16;
  if (s.rightTrigger > 30) b |= 1u << 17;
  return b;
}
uint16_t VirtualKey(uint32_t bit) {
  switch (bit) {
    case rt::kPadA: return 0x5800;
    case rt::kPadB: return 0x5801;
    case rt::kPadX: return 0x5802;
    case rt::kPadY: return 0x5803;
    case rt::kPadRShoulder: return 0x5804;
    case rt::kPadLShoulder: return 0x5805;
    case 1u << 16: return 0x5806;  // left trigger
    case 1u << 17: return 0x5807;  // right trigger
    case rt::kPadUp: return 0x5810;
    case rt::kPadDown: return 0x5811;
    case rt::kPadLeft: return 0x5812;
    case rt::kPadRight: return 0x5813;
    case rt::kPadStart: return 0x5814;
    case rt::kPadBack: return 0x5815;
    case rt::kPadLThumb: return 0x5816;
    case rt::kPadRThumb: return 0x5817;
    default: return 0;
  }
}
}  // namespace

namespace rt {
void InputSetProvider(PadProvider provider) { g_padProvider = provider; }
void InputSetRumbleSink(RumbleSink sink) { g_rumbleSink = sink; }
}  // namespace rt

GUEST_IMPORT(XamInputGetCapabilities) {
  // (user, flags, XINPUT_CAPABILITIES*)
  uint32_t user = ResolveUser(ARG(3));
  if (!Pad(user).connected) RT_RETURN(ERROR_DEVICE_NOT_CONNECTED_);
  uint32_t c = ARG(5);
  memset(Host(c), 0, 20);
  St8(c, 1);      // XINPUT_DEVTYPE_GAMEPAD
  St8(c + 1, 1);  // XINPUT_DEVSUBTYPE_GAMEPAD
  rt::PadState all;
  all.buttons = 0xF3FF;
  all.leftTrigger = all.rightTrigger = 0xFF;
  all.lx = all.ly = all.rx = all.ry = -64;
  StoreGamepad(c + 4, all);
  St16(c + 16, 0xFFFF);
  St16(c + 18, 0xFFFF);
  RT_RETURN(ERROR_SUCCESS_);
}
GUEST_IMPORT(XamInputGetState) {
  // (user, flags, XINPUT_STATE* { be32 packet; XINPUT_GAMEPAD })
  uint32_t user = ResolveUser(ARG(3));
  rt::PadState s = Pad(user);
  rt::LatMark('I');
  rt::GpuNoteInputRead();
  if (!s.connected) {
    // Nothing is pressed on a controller that isn't there: the game (8261D898) doesn't look at the answer, only at
    // the state, which would still be the one it read just before. So controllers 2 to 4 pressed what 1 did, and the
    // menus' sliders, which take the last controller's word, never moved.
    if (ARG(5)) memset(Host(ARG(5)), 0, 16);
    RT_RETURN(ERROR_DEVICE_NOT_CONNECTED_);
  }
  static std::atomic<uint32_t> packet[4];
  static rt::PadState last[4];
  if (memcmp(&last[user], &s, sizeof s) != 0) {
    last[user] = s;
    packet[user]++;
  }
  if (uint32_t st = ARG(5)) {
    St32(st, packet[user]);
    StoreGamepad(st + 4, s);
  }
  static bool logged = false;
  if (!logged) {
    logged = true;
    PS_LOG("input", "game reads controller %u", user);
  }
  RT_RETURN(ERROR_SUCCESS_);
}
GUEST_IMPORT(XamInputSetState) {
  // (user, flags, XINPUT_VIBRATION* { be16 left, be16 right })
  uint32_t user = ResolveUser(ARG(3));
  if (!Pad(user).connected) RT_RETURN(ERROR_DEVICE_NOT_CONNECTED_);
  if (ARG(5)) {
    uint16_t left = Ld16(ARG(5)), right = Ld16(ARG(5) + 2);
    // Log the first changes (the game sends the motors' speeds whenever they change).
    static std::atomic<uint32_t> logged{0};
    static std::atomic<uint32_t> lastSent{0xFFFFFFFFu};
    uint32_t now = (uint32_t(left) << 16) | right;
    if (lastSent.exchange(now) != now && logged.fetch_add(1) < 12)
      PS_LOG("input", "rumble user %u: left %u right %u", user, left, right);
    if (rt::RumbleSink sink = g_rumbleSink.load()) sink(user, left, right);
  }
  RT_RETURN(ERROR_SUCCESS_);
}
GUEST_IMPORT(XamInputGetKeystrokeEx) {
  // (user*, flags, XINPUT_KEYSTROKE* { be16 vk, be16 unicode, be16 flags, u8 user, u8 hid })
  uint32_t userPtr = ARG(3), out = ARG(5);
  uint32_t want = userPtr ? Ld32(userPtr) : 0xFF;
  bool any = false;
  std::lock_guard<std::mutex> l(g_keys.mu);
  for (uint32_t u = 0; u < 4; u++) {
    rt::PadState s = Pad(u);
    if (!s.connected) continue;
    any = true;
    uint32_t now = KeyBits(s), changed = now ^ g_keys.prev[u];
    for (uint32_t bit = 1; bit && bit <= (1u << 17); bit <<= 1) {
      if (!(changed & bit) || !VirtualKey(bit)) continue;
      g_keys.events.push_back({u, VirtualKey(bit) | ((now & bit) ? 1u : 2u) << 16});
    }
    g_keys.prev[u] = now;
  }
  if (!any) RT_RETURN(ERROR_DEVICE_NOT_CONNECTED_);
  for (size_t i = 0; i < g_keys.events.size(); i++) {
    auto [u, ev] = g_keys.events[i];
    if (want != 0xFF && u != want) continue;
    g_keys.events.erase(g_keys.events.begin() + i);
    if (out) {
      St16(out, uint16_t(ev));
      St16(out + 2, 0);
      St16(out + 4, uint16_t(ev >> 16));
      St8(out + 6, uint8_t(u));
      St8(out + 7, 0);
    }
    if (userPtr) St32(userPtr, u);
    RT_RETURN(ERROR_SUCCESS_);
  }
  RT_RETURN(ERROR_EMPTY_);
}

// ------------------------------------------------------------------ notifications

// Listeners get the notifications of the areas in their mask (XNID: area in
// bits 16-21; mask bit = 1 << area), queued in order. The listener's event is
// set while its queue is not empty.
namespace {
struct Listener {
  uint32_t event = 0;
  uint64_t mask = 0;
  std::deque<std::pair<uint32_t, uint32_t>> queue;  // (id, param)
};
std::mutex g_notifyMu;
std::map<uint32_t, Listener> g_listeners;  // by handle
}  // namespace

namespace rt {
void PostNotification(uint32_t id, uint32_t param) {
  std::lock_guard<std::mutex> l(g_notifyMu);
  uint32_t area = (id >> 16) & 0x3F;
  int n = 0;
  for (auto& [h, li] : g_listeners) {
    if (!(li.mask & (1ull << area))) continue;
    li.queue.push_back({id, param});
    SetEvent(li.event);
    n++;
  }
  PS_LOG("xam", "notification %08X (%u) to %d listener%s", id, param, n, n == 1 ? "" : "s");
}
void NotifyReset() {
  std::lock_guard<std::mutex> l(g_notifyMu);
  g_listeners.clear();
}
}  // namespace rt

GUEST_IMPORT(XamNotifyCreateListener) {
  uint32_t ev = NewDispatcher(kNotificationEvent, 0);
  uint32_t h = NewHandle(ev);
  uint64_t mask = ARG64(3);
  {
    std::lock_guard<std::mutex> l(g_notifyMu);
    g_listeners[h] = Listener{ev, mask, {}};
  }
  PS_LOG("xam", "notify listener %08X mask %llX", h, (unsigned long long)mask);
  RT_RETURN(h);
}
GUEST_IMPORT(XNotifyGetNext) {
  // (handle, matchId, id*, param*) -> TRUE when a notification was returned
  uint32_t h = ARG(3), match = ARG(4);
  std::lock_guard<std::mutex> l(g_notifyMu);
  auto it = g_listeners.find(h);
  if (it != g_listeners.end()) {
    auto& q = it->second.queue;
    for (auto e = q.begin(); e != q.end(); ++e) {
      if (match && e->first != match) continue;
      if (ARG(5)) St32(ARG(5), e->first);
      if (ARG(6)) St32(ARG(6), e->second);
      PS_LOG("xam", "listener %08X read notification %08X (%u)", h, e->first, e->second);
      q.erase(e);
      if (q.empty()) ResetEvent(it->second.event);
      RT_RETURN(1);
    }
  }
  if (ARG(5)) St32(ARG(5), 0);
  if (ARG(6)) St32(ARG(6), 0);
  RT_RETURN(0);
}

// ------------------------------------------------------------------ UI: everything cancels

#define XAM_UI_CANCEL(name, ovArg)                                      \
  GUEST_IMPORT(name) {                                                  \
    PS_LOG("xam", #name " -> cancelled");                               \
    RT_RETURN(ovArg ? Complete(ovArg, ERROR_CANCELLED_) : ERROR_CANCELLED_); \
  }
XAM_UI_CANCEL(XamShowAchievementsUI, 0)
XAM_UI_CANCEL(XamShowFriendRequestUI, 0)
XAM_UI_CANCEL(XamShowFriendsUI, 0)
XAM_UI_CANCEL(XamShowGameInviteUI, 0)
XAM_UI_CANCEL(XamShowGamerCardUIForXUID, 0)
XAM_UI_CANCEL(XamShowMarketplaceUI, 0)
XAM_UI_CANCEL(XamShowMessageComposeUI, 0)
XAM_UI_CANCEL(XamShowMessagesUI, 0)
XAM_UI_CANCEL(XamShowPlayerReviewUI, 0)
XAM_UI_CANCEL(XamShowPlayersUI, 0)
XAM_UI_CANCEL(XamShowQuickChatUI, 0)
XAM_UI_CANCEL(XamShowVoiceMailUI, 0)
XAM_UI_CANCEL(XamShowSigninUIp, 0)
XAM_UI_CANCEL(XamShowDirtyDiscErrorUI, 0)

GUEST_IMPORT(XamShowSigninUI) { RT_RETURN(ERROR_SUCCESS_); }

GUEST_IMPORT(XamShowKeyboardUI) {
  // (user, flags, default, title, desc, result, maxLen, overlapped)
  PS_LOG("xam", "XamShowKeyboardUI -> cancelled");
  RT_RETURN(Complete(ARG(10), ERROR_CANCELLED_));
}

GUEST_IMPORT(XamShowMessageBoxUI) {
  // (user, title, text, buttonCount, buttons, focus, flags, result*, overlapped)
  PS_LOG("xam", "XamShowMessageBoxUI -> button 0");
  if (ARG(10)) St32(ARG(10), 0);
  RT_RETURN(Complete(StackArg(ctx, 8), ERROR_SUCCESS_));
}
GUEST_IMPORT(XamShowMessageBoxUIEx) {
  PS_LOG("xam", "XamShowMessageBoxUIEx -> button 0");
  if (ARG(10)) St32(ARG(10), 0);
  RT_RETURN(Complete(StackArg(ctx, 8), ERROR_SUCCESS_));
}

GUEST_IMPORT(XamShowDeviceSelectorUI) {
  // (user, contentType, flags, totalRequested(64), deviceId*, overlapped)
  St32(ARG(7), kDeviceId);
  RT_RETURN(Complete(ARG(8), ERROR_SUCCESS_));
}

// ------------------------------------------------------------------ content (saves)

GUEST_IMPORT(XamContentGetDeviceState) { RT_RETURN(Complete(ARG(4), ARG(3) == kDeviceId ? 0 : ERROR_DEVICE_NOT_CONNECTED_)); }

GUEST_IMPORT(XamContentGetDeviceData) {
  // (deviceId, XDEVICE_DATA*) 0x50
  if (ARG(3) != kDeviceId) RT_RETURN(ERROR_DEVICE_NOT_CONNECTED_);
  uint32_t p = ARG(4);
  memset(Host(p), 0, 0x50);
  St32(p, kDeviceId);
  St32(p + 4, 1);  // hard drive
  St64(p + 8, 4ull << 30);
  St64(p + 16, 2ull << 30);
  PutWide(p + 24, "iPhone", 28);
  RT_RETURN(ERROR_SUCCESS_);
}

GUEST_IMPORT(XamContentGetDeviceName) {
  if (ARG(3) != kDeviceId) RT_RETURN(ERROR_DEVICE_NOT_CONNECTED_);
  PutWide(ARG(4), "iPhone", ARG(5));
  RT_RETURN(ERROR_SUCCESS_);
}

GUEST_IMPORT(XamContentCreateDeviceEnumerator) {
  // (contentType, flags, maxDevices, bufferSize*, handle*)
  auto e = std::make_shared<Enumerator>();
  e->itemSize = 0x50;
  std::vector<uint8_t> d(0x50, 0);
  d[3] = kDeviceId;
  d[7] = 1;
  e->items.push_back(d);
  if (ARG(6)) St32(ARG(6), 0x50 * ARG(5));
  St32(ARG(7), NewHandle(0, e));
  RT_RETURN(ERROR_SUCCESS_);
}

GUEST_IMPORT(XamContentCreateEnumerator) {
  // (user, deviceId, contentType, flags, maxItems, bufferSize*, handle*)
  auto e = std::make_shared<Enumerator>();
  e->itemSize = 0x134;
  std::error_code ec;
  if (ARG(4) == 0 || ARG(4) == kDeviceId) {
    for (auto& de : fs::directory_iterator(fs::u8path(SaveRoot()), ec)) {
      if (!de.is_directory()) continue;
      std::string file = PathString(de.path().filename());
      ContentMeta m = ReadMeta(file);
      if (m.type == ARG(5)) e->items.push_back(ContentData(m.type, file, m.displayName));
    }
    if (ARG(5) == 2)  // marketplace content
      for (auto& p : DlcPackages()) e->items.push_back(ContentData(2, p->fileName, p->displayName));
  }
  PS_LOG("xam", "content enumerator type %08X: %zu items", ARG(5), e->items.size());
  if (ARG(8)) St32(ARG(8), 0x134 * ARG(7));
  St32(ARG(9), NewHandle(0, e));
  RT_RETURN(ERROR_SUCCESS_);
}

GUEST_IMPORT(XamEnumerate) {
  // (handle, flags, buffer, bufferSize, itemsReturned*, overlapped)
  std::shared_ptr<HandleData> d;
  uint32_t obj;
  if (!HandleObject(ARG(3), &obj, &d)) RT_RETURN(6);
  auto e = std::dynamic_pointer_cast<Enumerator>(d);
  if (!e) RT_RETURN(6);
  uint32_t n = 0, buf = ARG(5), cap = e->itemSize ? ARG(6) / e->itemSize : 0;
  while (e->pos < e->items.size() && n < cap) {
    memcpy(Host(buf + n * e->itemSize), e->items[e->pos].data(), e->itemSize);
    e->pos++;
    n++;
  }
  if (ARG(7)) St32(ARG(7), n);
  uint32_t r = n ? ERROR_SUCCESS_ : ERROR_NO_MORE_FILES_;
  RT_RETURN(ARG(8) ? Complete(ARG(8), r, n) : r);
}

GUEST_IMPORT(XamContentCreateEx) {
  // (user, rootName, contentData*, flags, disposition*, license*, cacheSize, contentSize(64), overlapped)
  std::string root = (const char*)Host(ARG(4));
  uint32_t cd = ARG(5), flags = ARG(6), ov = StackArg(ctx, 8);
  std::string file((const char*)Host(cd + 0x108), strnlen((const char*)Host(cd + 0x108), 42));
  if (Ld32(cd + 4) == 2) {  // downloadable content: open its package read-only
    auto pkg = FindDlc(file);
    uint32_t result = ERROR_SUCCESS_;
    if (!pkg) result = ERROR_PATH_NOT_FOUND_;
    else if ((flags & 0xF) == 1 || (flags & 0xF) == 2 || (flags & 0xF) == 5) result = ERROR_ACCESS_DENIED_;  // (read-only)
    else MountPackage(root, pkg);
    if (ARG(7)) St32(ARG(7), 2);  // opened
    if (ARG(8)) St32(ARG(8), 0xFFFFFFFF);
    PS_LOG("xam", "XamContentCreateEx %s: DLC \"%s\" mode %u result %u", root.c_str(),
           pkg ? pkg->displayName.c_str() : file.c_str(), flags & 0xF, result);
    RT_RETURN(Complete(ov, result));
  }
  fs::path dir = fs::u8path(SaveRoot()) / fs::u8path(file);
  std::error_code ec;
  bool exists = fs::exists(dir, ec);
  uint32_t mode = flags & 0xF, result = ERROR_SUCCESS_, disp = 2;
  if ((mode == 1) && exists) result = ERROR_FILE_EXISTS_;
  else if ((mode == 3 || mode == 5) && !exists) result = ERROR_PATH_NOT_FOUND_;
  else {
    if (!exists) {
      fs::create_directories(dir, ec);
      disp = 1;
    } else if (mode == 2 || mode == 5) {
      fs::remove_all(dir, ec);
      fs::create_directories(dir, ec);
      disp = 1;
    }
    MountHostDrive(root, dir.string());
    if (disp == 1) {  // created: keep its type and display name, as the 360 does
      ContentMeta m;
      m.type = Ld32(cd + 4);
      m.displayName = WideToUtf8(cd + 8, 128);
      if (m.displayName.empty()) m.displayName = file;
      WriteMeta(file, m);
      PS_LOG("xam", "save '%s' created, shown as '%s'", file.c_str(), m.displayName.c_str());
    }
  }
  if (ARG(7)) St32(ARG(7), disp);
  if (ARG(8)) St32(ARG(8), 0xFFFFFFFF);
  PS_LOG("xam", "XamContentCreateEx %s: -> '%s' mode %u result %u", root.c_str(), file.c_str(), mode, result);
  RT_RETURN(Complete(ov, result));
}

GUEST_IMPORT(XamContentClose) {
  Unmount((const char*)Host(ARG(3)));
  RT_RETURN(Complete(ARG(4), ERROR_SUCCESS_));
}
GUEST_IMPORT(XamContentFlush) { RT_RETURN(Complete(ARG(4), ERROR_SUCCESS_)); }
GUEST_IMPORT(XamContentDelete) {
  // (user, contentData*, overlapped)
  std::string file((const char*)Host(ARG(4) + 0x108), strnlen((const char*)Host(ARG(4) + 0x108), 42));
  std::error_code ec;
  if (Ld32(ARG(4) + 4) == 2) RT_RETURN(Complete(ARG(5), ERROR_ACCESS_DENIED_));  // (DLC stays)
  if (!file.empty()) {
    fs::remove_all(fs::u8path(SaveRoot()) / fs::u8path(file), ec);
    fs::remove(MetaPath(file), ec);
  }
  RT_RETURN(Complete(ARG(5), ERROR_SUCCESS_));
}
GUEST_IMPORT(XamContentGetCreator) {
  // (user, contentData*, isCreator*, xuid*, overlapped)
  if (ARG(5)) St32(ARG(5), 1);
  if (ARG(6)) St64(ARG(6), g_profile.xuid);
  RT_RETURN(Complete(ARG(7), ERROR_SUCCESS_));
}
GUEST_IMPORT(XamContentGetLicenseMask) {
  if (ARG(3)) St32(ARG(3), 0xFFFFFFFF);
  RT_RETURN(Complete(ARG(4), ERROR_SUCCESS_));
}
GUEST_IMPORT(XamContentGetThumbnail) { RT_RETURN(Complete(ARG(6), ERROR_FUNCTION_FAILED_)); }
GUEST_IMPORT(XamContentSetThumbnail) { RT_RETURN(Complete(ARG(7), ERROR_SUCCESS_)); }
GUEST_IMPORT(XamContentInstall) { RT_RETURN(ERROR_FUNCTION_FAILED_); }
GUEST_IMPORT(XamContentLaunchImage) { RT_RETURN(ERROR_FUNCTION_FAILED_); }
GUEST_IMPORT(XamContentResolve) { RT_RETURN(ERROR_FUNCTION_FAILED_); }

// ------------------------------------------------------------------ tasks

GUEST_IMPORT(XamTaskSchedule) {
  // (callback, context, unknown, handle*)
  GuestThread* t = CreateGuestThread(0x10000, 0, ARG(3), ARG(4), false, "xam task");
  if (ARG(6)) St32(ARG(6), t ? t->handle : 0);
  RT_RETURN(t ? ERROR_SUCCESS_ : ERROR_FUNCTION_FAILED_);
}
GUEST_IMPORT(XamTaskShouldExit) { RT_RETURN(0); }
GUEST_IMPORT(XamTaskCloseHandle) {
  CloseHandle(ARG(3));
  RT_RETURN(ERROR_SUCCESS_);
}

GUEST_IMPORT(XamCreateEnumeratorHandle) {
  PS_LOG("xam", "XamCreateEnumeratorHandle unsupported");
  RT_RETURN(ERROR_FUNCTION_FAILED_);
}
GUEST_IMPORT(XamGetPrivateEnumStructureFromHandle) { RT_RETURN(ERROR_FUNCTION_FAILED_); }
GUEST_IMPORT(XamSessionCreateHandle) { RT_RETURN(ERROR_FUNCTION_FAILED_); }
GUEST_IMPORT(XamSessionRefObjByHandle) { RT_RETURN(ERROR_FUNCTION_FAILED_); }

// ------------------------------------------------------------------ voice

GUEST_IMPORT(XamVoiceHeadsetPresent) { RT_RETURN(0); }
GUEST_IMPORT(XamVoiceCreate) { RT_RETURN(ERROR_DEVICE_NOT_CONNECTED_); }
GUEST_IMPORT(XamVoiceClose) { RT_RETURN(ERROR_SUCCESS_); }
GUEST_IMPORT(XamVoiceSubmitPacket) { RT_RETURN(ERROR_SUCCESS_); }

// ------------------------------------------------------------------ messages to system apps

// The console's own music player (app FA, "XMP"). The game asks it at boot who
// has the music: with 0 and 0 it is the game. Any other answer, or none (it then
// reads what is left on its stack), means the player listens to their own, and
// the game keeps its music off for good.
namespace {
constexpr uint32_t kXmpApp = 0xFA;
constexpr uint32_t kXmpSetPlaybackController = 0x7001A;  // (client, controller, 1: the game takes it, 0: gives it back)
constexpr uint32_t kXmpGetPlaybackController = 0x7001B;  // (client, controller*, locked*)
}  // namespace

GUEST_IMPORT(XMsgInProcessCall) {
  // (app, msg, arguments, 0)
  if (ARG(3) == kXmpApp && ARG(4) == kXmpGetPlaybackController) {
    uint32_t args = ARG(5);
    St32(Ld32(args + 4), 0);
    St32(Ld32(args + 8), 0);
    RT_RETURN(ERROR_SUCCESS_);
  }
  PS_LOG("xam", "XMsgInProcessCall(app %08X, msg %08X)", ARG(3), ARG(4));
  RT_RETURN(ERROR_NOT_FOUND_);
}
GUEST_IMPORT(XMsgSystemProcessCall) {
  PS_LOG("xam", "XMsgSystemProcessCall(app %08X, msg %08X)", ARG(3), ARG(4));
  RT_RETURN(ERROR_NOT_FOUND_);
}
GUEST_IMPORT(XMsgStartIORequest) {
  // (app, msg, overlapped, buffer, size)
  PS_LOG("xam", "XMsgStartIORequest(app %08X, msg %08X)", ARG(3), ARG(4));
  RT_RETURN(Complete(ARG(5), ERROR_NOT_FOUND_));
}
GUEST_IMPORT(XMsgStartIORequestEx) {
  // Nobody else plays music here, so the game always gets it.
  if (ARG(3) == kXmpApp && ARG(4) == kXmpSetPlaybackController) RT_RETURN(Complete(ARG(5), ERROR_SUCCESS_));
  PS_LOG("xam", "XMsgStartIORequestEx(app %08X, msg %08X)", ARG(3), ARG(4));
  RT_RETURN(Complete(ARG(5), ERROR_NOT_FOUND_));
}
GUEST_IMPORT(XMsgCancelIORequest) { RT_RETURN(ERROR_SUCCESS_); }
