// VltEd's scripts (.nfsms): reading them, and what each line does to the databases.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "db.h"

namespace modbuild {
namespace {

std::string Lower(std::string s) {
  for (char& c : s) if (c >= 'A' && c <= 'Z') c += 32;
  return s;
}
bool Space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }
std::string Trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && Space(s[a])) a++;
  while (b > a && Space(s[b - 1])) b--;
  return s.substr(a, b - a);
}
template <class F>
void EachLine(const std::string& t, const F& f) {
  for (size_t a = 0; a < t.size();) {
    size_t e = t.find('\n', a);
    if (e == std::string::npos) e = t.size();
    f(Trim(t.substr(a, e - a)));
    a = e + 1;
  }
}
Line Split(const std::string& l) {
  Line r;
  for (size_t i = 0; i < l.size();) {
    if (Space(l[i])) {
      i++;
      continue;
    }
    size_t e;
    if (l[i] == '"' && (e = l.find('"', i + 1)) != std::string::npos) {
      r.push_back(l.substr(i + 1, e - i - 1)), i = e + 1;
      continue;
    }
    for (e = i; e < l.size() && !Space(l[e]);) e++;
    r.push_back(l.substr(i, e - i)), i = e;
  }
  return r;
}
bool Starts(const std::string& s, const char* p) { return !s.compare(0, strlen(p), p); }
// The path after "script", with or without quotes.
bool ScriptPath(const std::string& l, std::string* p) {
  if (!Starts(l, "script") || l.size() < 7 || (l[6] != ' ' && l[6] != '\t' && l[6] != '"')) return false;
  std::string s = Trim(l.substr(6));
  if (!s.empty() && s[0] == '"') s.erase(0, 1);
  *p = Trim(s.substr(0, s.find('"')));
  return !p->empty();
}
std::string Folder(const std::string& p) { return p.substr(0, p.rfind('/') + 1); }

}  // namespace

std::string Scripts::Path(std::string p) {
  p = Lower(std::move(p));
  std::replace(p.begin(), p.end(), '\\', '/');
  std::vector<std::string> v;
  for (size_t a = 0; a <= p.size();) {
    size_t e = std::min(p.find('/', a), p.size());
    std::string s = p.substr(a, e - a);
    if (s == "..") { if (!v.empty()) v.pop_back(); }
    else if (!s.empty() && s != ".") v.push_back(s);
    a = e + 1;
  }
  std::string r;
  for (auto& s : v) r += (r.empty() ? "" : "/") + s;
  return r;
}

bool Scripts::Read(const std::string& path, const std::function<void(const Line&)>& line) {
  const std::string here = Path(path);
  auto f = files.find(here);
  if (f == files.end()) return missing.push_back(path), false;
  std::vector<std::string> cur;
  EachLine(f->second, [&](const std::string& l) {
    if (l.empty() || l[0] == '#') return;
    if (Starts(l, "ui_option ") || Starts(l, "ui_option\t")) {
      std::string k;
      for (auto& w : Split(l.substr(10))) k += (k.empty() ? "" : " ") + w;
      if (!cur.empty() && cur.back() == k) cur.pop_back();
      else cur.push_back(k);
      return;
    }
    if (Starts(l, "ui_")) return;
    for (auto& k : cur) if (!on(k)) return;
    std::string p;
    if (ScriptPath(l, &p)) {
      std::string q = Path(Folder(here) + p);
      if (!files.count(q)) q = Path(p);
      if (!files.count(q)) return missing.push_back(p);
      Read(q, line);
      return;
    }
    Line a = Split(l);
    for (size_t i = 0; i < a.size(); i++) {
      const size_t h = a[i].find('#');
      if (h == std::string::npos || (h && !cutHash)) continue;
      a[i].resize(h), a.resize(h ? i + 1 : i);
      break;
    }
    if (!a.empty()) line(a);
  });
  return true;
}

std::map<std::string, std::vector<std::string>> Scripts::Options(const std::string& path) const {
  std::map<std::string, std::vector<std::string>> r;
  auto f = files.find(Path(path));
  std::string cur;
  if (f == files.end()) return r;
  EachLine(f->second, [&](const std::string& l) {
    std::string p;
    if (Starts(l, "ui_option ")) {
      const std::string k = Trim(l.substr(10));
      cur = cur == k ? "" : k;
    } else if (!cur.empty() && ScriptPath(l, &p)) {
      r[cur].push_back(Path(Folder(Path(path)) + p));
    }
  });
  return r;
}

// ---- where each named part of a value is ----
namespace {

enum Kind : uint8_t { F, I, B, Hs, Tx, P, HsText4, HsText0 };  // float, number, byte, name's hash, texture, a string pointed to; a hash with the name at +4 / +0, too
struct Part {
  uint32_t type;
  const char* name;
  uint16_t off;
  Kind kind;
};
constexpr const char* kCurveNames[] = {"MinX", "MaxX", "MinY", "MaxY", "GraphScale"};
constexpr Part kPartsOf[] = {
    {0x3DFD8048, "TextureType", 0, Tx}, {0x3DFD8048, "Index", 4, I}, {0x4021E2C0, "StartFrame", 0, F}, {0x4021E2C0, "RandomStartFrame", 4, F},
    {0x414C4280, "5", 16, F}, {0x4CB36381, "Front", 0, F}, {0x4CB36381, "Rear", 4, F},
    {0x080BEB94, "Type", 0, I}, {0x080BEB94, "InputMin", 4, F}, {0x080BEB94, "ValueMin1", 8, F}, {0x080BEB94, "ValueMin2", 12, F},
    {0x080BEB94, "InputMax", 16, F}, {0x080BEB94, "ValueMax1", 20, F}, {0x080BEB94, "ValueMax2", 24, F},
    {0x56937AA4, "X", 0, F}, {0x56937AA4, "Y", 4, F},
    {0x63E3B021, "Elasticity", 0, F}, {0x63E3B021, "RollHeight", 4, F}, {0x63E3B021, "WeightBias", 8, F}, {0x63E3B021, "MassScale", 12, F},
    {0xD680287D, "X", 0, F}, {0xD680287D, "Y", 4, F}, {0xD680287D, "Z", 8, F}, {0xD99B853C, "HitPointScale", 4, F},
    {0x34FDE6BB, "X", 0, F}, {0x34FDE6BB, "Y", 4, F}, {0x34FDE6BB, "Z", 8, F}, {0x34FDE6BB, "W", 12, F},
    {0x16DCF3AF, "1", 0, I}, {0x16DCF3AF, "2", 4, Hs}, {0x16DCF3AF, "3", 8, Hs}, {0x16DCF3AF, "4", 12, I}, {0x16DCF3AF, "5", 16, I},
    {0x16DCF3AF, "6", 20, I}, {0x16DCF3AF, "7", 24, F}, {0x16DCF3AF, "8", 28, I},
    {0xE8E8CF0C, "SpeedMin", 0, F}, {0xE8E8CF0C, "ValueMin", 4, F}, {0xE8E8CF0C, "SpeedMax", 8, F}, {0xE8E8CF0C, "ValueMax", 12, F},
    {0xFFE92A3B, "WindowCrack", 24, F}, {0xFFE92A3B, "WindowShatter", 28, F}, {0x2B936EB7, "Class", 0, Hs}, {0x2B936EB7, "Collection", 4, Hs},
    {0xA502A824, "Visual", 0, Hs}, {0xA502A824, "Collision", 4, P},
    {0x1C95C17F, "Tier1Cost", 8, F}, {0x1C95C17F, "Tier2Cost", 12, F}, {0x1C95C17F, "Tier3Cost", 16, F}, {0x1C95C17F, "Tier4Cost", 20, F},
    {0x371B3A60, "Percentage", 4, F}, {0x37D45D8F, "VehicleCategory", 16, I}, {0x37D45D8F, "ChannelName", 20, P}, {0x37D45D8F, "PresetRideCollectionKey", 4, Hs},
    {0x3DD829BA, "HAL_ID", 0, Hs}, {0x3DD829BA, "CF_HAL_ID", 4, Hs}, {0x3DD829BA, "Price", 8, I}, {0x3DD829BA, "ShowroomUnlock", 12, I},
    {0x3DD829BA, "Tier1Price", 16, I}, {0x3DD829BA, "Tier2Price", 20, I}, {0x3DD829BA, "Tier3Price", 24, I}, {0x3DD829BA, "Tier4Price", 28, I},
    {0x3DD829BA, "Tier", 32, B}, {0x3DD829BA, "Tier1ShowroomUnlock", 33, B}, {0x3DD829BA, "Tier2ShowroomUnlock", 34, B}, {0x3DD829BA, "Tier3ShowroomUnlock", 35, B},
    {0x3DD829BA, "Tier4ShowroomUnlock", 36, B}, {0x3DD829BA, "DetailHash", 40, Hs}, {0x3DD829BA, "LogoTextureId", 44, Hs}, {0x3DD829BA, "BrandHALId", 48, Hs},
    {0x3DD829BA, "OfferID", 56, P}, {0x3DD829BA, "IsOnlineLockable", 60, B},
    {0x59AA6FC2, "ClassKey", 0, Hs}, {0x59AA6FC2, "DefinitionKey", 4, Hs}, {0x59AA6FC2, "BlendingPower", 8, F}, {0xAA229CD7, "Goal", 0, I}, {0xAA229CD7, "ClassKey", 4, Hs}, {0xAA229CD7, "DefinitionKey", 8, Hs},
    {0xBA089C9C, "Allow", 0, I}, {0xBA089C9C, "MaxCausalityTime", 8, F}, {0xBD74A9C1, "Set", 0, Hs}, {0xBD74A9C1, "Type", 4, Hs}, {0xBD74A9C1, "4", 12, F},
    {0xFCAA46E2, "CopType", 4, HsText0}, {0xFCAA46E2, "Count", 8, I}, {0xFCAA46E2, "Chance", 12, I},
    {0x78AADAD6, "SlotID", 0, I}, {0x78AADAD6, "PartClassKey", 4, Hs}, {0x78AADAD6, "PartCollectionKey", 8, Hs}, {0x78AADAD6, "KitNumber", 16, I},
    {0x16C13F1D, "RegionID", 0, I}, {0xD552C548, "Group", 0, Hs}, {0xD552C548, "Name", 4, Hs}, {0xD552C548, "Type", 12, P},
    {0x600994C4, "Group", 0, Hs}, {0x600994C4, "Name", 4, Hs}, {0x600994C4, "Density", 12, F}, {0x600994C4, "5", 16, I}, {0x600994C4, "6", 20, I},
    {0x7A310DE7, "1", 0, Hs}, {0x7A310DE7, "2", 4, Hs}, {0x7A310DE7, "3", 8, I}, {0x7A310DE7, "4", 12, I},
    {0x1DFE9335, "Group", 0, Hs}, {0x1DFE9335, "Name", 4, Hs}, {0x1DFE9335, "4", 12, Hs}, {0x1DFE9335, "5", 16, Hs}, {0x1DFE9335, "6", 20, Hs}, {0x1DFE9335, "7", 24, Hs},
    {0x6746B364, "SlotName", 0, P}, {0x6746B364, "CameraClassKey", 4, Hs}, {0x6746B364, "CameraCollectionKey", 8, Hs}, {0x6746B364, "Camera_4_3ClassKey", 16, Hs},
    {0x6746B364, "Camera_4_3CollectionKey", 20, Hs},
    {0x99CFB824, "GroupClassKey", 4, Hs}, {0x99CFB824, "GroupCollectionKey", 8, Hs}, {0x99CFB824, "5", 16, I}, {0x99CFB824, "6", 20, F}, {0x99CFB824, "7", 24, F}, {0x99CFB824, "Chance", 32, F},
    {0x96702A62, "Index", 0, I}, {0x96702A62, "2", 4, Hs}, {0x96702A62, "3", 8, I}, {0x96702A62, "4", 12, I}, {0x96702A62, "5", 16, I},
    {0x1E9400AE, "DegPerG", 0, F}, {0x1E9400AE, "DegPerSec", 4, F}, {0x1E9400AE, "MaxG", 8, F}, {0x5FDE6463, "Class", 0, Hs}, {0x5FDE6463, "Collection", 4, Hs},
    {0xC616662D, "ClassKey", 0, Hs}, {0xC616662D, "DefinitionKey", 4, Hs}, {0xA575DBA0, "FrequencyStart", 0, F}, {0xA575DBA0, "FrequencyEnd", 4, F},
    {0xA575DBA0, "VolumeAmplitude", 8, F}, {0xA575DBA0, "4", 12, F}, {0xA575DBA0, "Lifespan", 16, F}, {0x1F5D923A, "DeviceName", 4, P}, {0x1F5D923A, "UpdateType", 8, I},
    {0x1F5D923A, "LowerDZ", 12, F}, {0x1F5D923A, "UpperDZ", 16, F}, {0xAE88E5CA, "Subject", 0, Hs}, {0xAE88E5CA, "Text", 4, Hs}, {0xAE88E5CA, "Picture", 8, P}, {0x3BD01332, "Type", 8, P},
};
constexpr struct { const char* name; uint16_t off; Kind kind; } kEmitter[] = {
    {"TireCondition", 0, I}, {"EmitterClass", 4, Hs}, {"EmitterCollection", 8, Hs}, {"EmitterLowLodClass", 16, Hs}, {"EmitterLowLodCollection", 20, Hs},
    {"MinSpeed", 28, F}, {"MaxSpeed", 32, F}, {"MinTime", 28, F}, {"MaxTime", 32, F}};

int CurvePart(const std::string& n) {
  for (int i = 0; i < 5; i++) if (n == kCurveNames[i]) return i * 4;
  return -1;
}
int CurveList(const std::string& n) { return n == "XValues" ? 20 : n == "YValues" ? 28 : n == "Y2Values" ? 36 : -1; }
// "Front_MaxX" of a curve of two: the name in the half, and where that starts (-1: neither half's).
int Half(uint32_t type, std::string& n) {
  const bool grip = type == 0x9DF6FF3B, skill = type == 0xC97ED338;
  if (type == 0xB2D362A1) return 0;
  for (int i = 0; i < 2 && (grip || skill); i++) {
    const std::string p = grip ? (i ? "Rear_" : "Front_") : (i ? "Hard_" : "Easy_");
    if (!n.compare(0, p.size(), p)) return n.erase(0, p.size()), i * 48;
  }
  return -1;
}
bool FindPart(uint32_t type, std::string n, int* off, Kind* kind) {
  if (std::string c = n; Half(type, c) >= 0) {
    const int at = CurvePart(c);
    if (at < 0) return false;
    return *off = Half(type, n) + at, *kind = F, true;
  }
  if (type == 0x681D219C || type == 0x537FB992)
    for (auto& e : kEmitter) if (n == e.name) return *off = e.off, *kind = e.kind, true;
  if (type == 0xA1E54784 && n.size() == 6 && n[0] == 'M') return *off = 16 * (n[2] - '0') + 4 * (n[4] - '0') - 20, *kind = F, *off >= 0 && *off < 64;
  if (type == 0xDD0C923B && n.size() == 1 && n[0] >= '1' && n[0] <= '7') return *off = 4 * (n[0] - '1'), *kind = I, true;
  if (type == 0x16C13F1D && !n.compare(0, 4, "Zone")) return *off = 4 * atoi(n.c_str() + 4), *kind = F, *off > 0 && *off < 48;
  for (const Part& p : kPartsOf) if (p.type == type && n == p.name) return *off = p.off, *kind = p.kind, true;
  return false;
}

bool WholeInt(const std::string& t, int64_t* v) {
  if (t.empty()) return false;
  const size_t s = t[0] == '-' || t[0] == '+';
  const bool hex = t.size() > s + 2 && t[s] == '0' && (t[s + 1] | 32) == 'x';
  char* e;
  *v = int64_t(strtoull(t.c_str() + s + (hex ? 2 : 0), &e, hex ? 16 : 10));
  if (t[0] == '-') *v = -*v;
  return !*e && e != t.c_str() + s + (hex ? 2 : 0);
}
bool WholeFloat(const std::string& t, double* v) {
  char* e;
  *v = strtod(t.c_str(), &e);
  return e != t.c_str() && !*e;
}
std::string Bytes32(uint32_t v) { return std::string(reinterpret_cast<char*>(&v), 4); }
std::string Float(const std::string& t) {
  double v = 0;
  WholeFloat(t, &v);
  const float f = float(v);
  uint32_t u;
  memcpy(&u, &f, 4);
  return Bytes32(u);
}

constexpr uint32_t kName = 0x9CA1C8F9, kTextType = 0xA3F0C234, kPartList = 0x3BD01332, kEngineSound = 0xA502A824;

}  // namespace

static const uint32_t kTemplate = NameHash("Template");  // (never taken over from another record)

uint32_t State::H(const std::string& s) {
  if (s.size() == 10 && s[0] == '0' && (s[1] | 32) == 'x') return uint32_t(strtoul(s.c_str() + 2, nullptr, 16));
  if (s.empty() || s == "null") return 0;
  const uint32_t h = NameHash(s);
  names_.emplace(h, s);
  return h;
}
void State::No(const std::string& w, const Line& a) {
  if (!why[w]++) {
    std::string l;
    for (auto& s : a) l += s + " ";
    example[w] = l.substr(0, 120);
  }
}

void State::Run(const Line& a) {
  const std::string& op = a[0];
  if (op == "file_copy" || op == "resource" || op == "evolved" || op == "game" || op == "version" || a.size() < 2) return;
  const uint32_t c = H(a[1]);
  auto cl = db.classes.find(c);
  if (cl == db.classes.end()) return No("class", a);
  if (a.size() < 3) return No("short", a);
  auto rename = [&](Rec& r, const std::string& name) {
    for (auto& v : r.val)
      if (v.first == kName && !v.second->empty()) {
        Elem e = (*v.second)[0];
        if (e.text || e.ptr.empty()) e = Elem{name, {}, true};
        else e.ptr = {{e.ptr[0].at, true, name + '\0'}};
        v.second = std::make_shared<Value>(Value{e});
      }
  };
  if (op == "copy_node" || op == "add_node") {
    const bool copy = op == "copy_node";
    const std::string par = !copy || a.size() > 4 ? a[a.size() - 2] : "", name = a.back();
    const Key k = MakeKey(c, H(name));
    const Rec* src = copy ? Find(MakeKey(c, H(a[2]))) : nullptr;
    if (copy && !src) return No("copy: no source", a);
    if (Find(k)) return No("node is there", a);
    const uint32_t ph = H(par);
    const Rec* pr = Find(MakeKey(c, ph));
    Rec r;
    r.vault = src ? src->vault : pr ? pr->vault : -1;
    r.parent = ph, r.id = NameHash(a[1] + "/" + name), r.order = db.orders++;
    if (src) r.val = src->val;
    else
      for (const Field& d : cl->second) {  // (its fixed fields, as the parent's)
        if (!(d.flags & 2)) continue;
        const ValuePtr* v = pr ? pr->Get(d.field) : nullptr;
        r.val.push_back({d.field, v ? *v : std::make_shared<Value>(d.flags & 1 ? Value{} : Value{Elem{std::string(d.size, '\0')}})});
      }
    for (auto& v : r.val)
      if (v.first == kTemplate) v.second = std::make_shared<Value>(Value{Elem{std::string(v.second->empty() ? 1 : (*v.second)[0].raw.size(), '\0')}});
    rename(r, name);
    db.recs[k] = std::move(r);
    return;
  }
  const Key k = MakeKey(c, H(a[2]));
  Rec* r = Find(k);
  if (!r) return No("no record", a);
  if (op == "change_vault") {
    if (a.size() < 4) return No("short", a);
    auto v = std::find(db.vaults.begin(), db.vaults.end(), a[3]);
    if (v == db.vaults.end()) return No("vault", a);
    r->vault = int(v - db.vaults.begin());
    return;
  }
  if (op == "delete_node") {  // (with its children, as VltEd does)
    std::vector<Key> l{k};
    for (size_t i = 0; i < l.size(); i++)
      for (const auto& [q, x] : db.recs)
        if (uint32_t(q >> 32) == c && x.parent == uint32_t(l[i]) && std::find(l.begin(), l.end(), q) == l.end()) l.push_back(q);
    for (Key q : l) db.recs.erase(q);
    return;
  }
  if (a.size() < 4) return No("short", a);
  if (op == "rename_node") {
    const uint32_t h = H(a[3]);
    Rec m = std::move(*r);
    db.recs.erase(k);
    m.id = NameHash(a[1] + "/" + a[3]);
    rename(m, a[3]);
    db.recs[MakeKey(c, h)] = std::move(m);
    for (auto& [q, x] : db.recs) if (uint32_t(q >> 32) == c && x.parent == uint32_t(k)) x.parent = h;
    return;
  }
  if (op == "copy_fields") {
    Rec* d = Find(MakeKey(c, H(a[3])));
    if (!d) return No("copy_fields: no target", a);
    const std::string mode = "|" + (a.size() > 4 ? a[4] : "base|optional|overwrite") + "|";
    auto has = [&](const char* m) { return mode.find(std::string("|") + m + "|") != std::string::npos; };
    for (const auto& v : std::vector(r->val)) {
      const Field* f = db.Find(c, v.first);
      if (v.first == kName || !f) continue;
      const bool base = f->flags & 2, there = d->Get(v.first);
      if (!has(base ? "base" : "optional") || (there && !has("overwrite") && !base)) continue;
      if (there) { for (auto& x : d->val) if (x.first == v.first) x.second = v.second; }
      else d->val.push_back(v);
    }
    return;
  }
  std::string fn = a[3];
  size_t ix = 0;
  if (const size_t b = fn.find('['); b != std::string::npos) ix = size_t(atoi(fn.c_str() + b + 1)), fn.resize(b);
  const uint32_t fl = H(fn);
  const Field* f = db.Find(c, fl);
  if (!f) return No("no field", a);
  size_t vi = 0;
  while (vi < r->val.size() && r->val[vi].first != fl) vi++;
  const bool there = vi < r->val.size();
  if (op == "delete_field") {
    if (there) r->val.erase(r->val.begin() + vi);
    return;
  }
  const uint32_t ty = f->type;
  if (op == "add_field") {
    if (there) return No("field is there", a);
    Elem e;
    if (ty == kTextType && !(f->flags & 1)) e.text = true;
    else e.raw = std::string(f->size, '\0');
    ValuePtr v = std::make_shared<Value>(Value(f->flags & 1 ? size_t(a.size() > 4 ? atoi(a[4].c_str()) : 0) : 1, e));
    if (!(f->flags & 1) && fl != kTemplate)  // (a new field starts with what it had from its parents)
      for (const Rec* p = Find(MakeKey(c, r->parent)); p; p = Find(MakeKey(c, p->parent)))
        if (const ValuePtr* q = p->Get(fl)) {
          v = *q;
          break;
        }
    r->val.push_back({fl, v});
    return;
  }
  if (!there) return No("value not there", a);
  auto nv = std::make_shared<Value>(*r->val[vi].second);
  Value& v = *nv;
  auto keep = [&] { r->val[vi].second = nv; };
  if (op == "resize_field") {
    Elem e;
    e.raw = std::string(f->size, '\0');
    v.resize(size_t(a.size() > 4 ? atoi(a[4].c_str()) : 0), e);
    return keep();
  }
  if (ix >= v.size()) return No("index", a);
  Elem& e = v[ix];
  if (op == "update_collection" || op == "resize_collection") {
    if (a.size() < 6 || (op[0] == 'u' && a.size() < 7)) return No("short", a);
    const size_t at = size_t(atoi(a[5].c_str()));
    auto count = [&](int o) { return size_t(Le(e.raw, o)); };
    auto setCount = [&](int o, size_t n) { e.raw.replace(o, 4, Bytes32(uint32_t(n))); };
    if (ty == kPartList) {  // (class, collection) and a word
      std::string b = e.At(0) ? *e.At(0) : "";
      size_t n = count(4);
      b.resize(n * 12);
      if (op[0] == 'r') b.resize(at * 12), setCount(4, at);
      else {
        if (at * 12 >= b.size()) return No("parts index", a);
        b.replace(at * 12 + (a[6] == "Name" ? 4 : 0), 4, Bytes32(H(a.back())));
      }
      e.Put(0, b);
      return keep();
    }
    std::string l = a[4];
    const int half = Half(ty, l), o = half < 0 ? -1 : CurveList(l) < 0 ? -1 : half + CurveList(l);
    if (o < 0) return No("part " + a[4], a);
    std::string b = e.At(o) ? *e.At(o) : "";
    const size_t n = count(o + 4);
    b.resize(n * 4);
    if (op[0] == 'r') b.resize(at * 4), setCount(o + 4, at);
    else {
      if (at >= n) return No("curve index", a);
      b.replace(at * 4, 4, Float(a.back()));
    }
    e.Put(o, b);
    return keep();
  }
  if (op != "update_field" || a.size() < 5) return No("unknown", a);
  const std::string& t = a.back();
  if (ty == kTextType) {  // (a field of its own is the text; a fixed one or a list's points to it)
    if (f->flags & 3) e.text = false, e.raw.resize(f->size), e.Put(0, t + '\0');
    else e = Elem{t, {}, true};
    return keep();
  }
  int o = 0, z = 4;
  Kind kind = I;
  if (a.size() == 5) {
    kind = ty == 0x3C16EC5E ? F : ty == 0x6CD4B70A ? Hs : ty == kEngineSound ? HsText4 : I;
    if (kind == I) z = std::min<int>(f->size, 8);
  } else {
    std::string sub;
    for (size_t i = 4; i + 1 < a.size(); i++) sub += (i > 4 ? " " : "") + a[i];
    if (!FindPart(ty, sub, &o, &kind)) {
      char b[16];
      snprintf(b, sizeof b, "%08x ", ty);
      return No("part " + (b + sub), a);
    }
    if (kind == B) z = 1;
  }
  if (e.text) return No("text", a);
  if (kind == P) return e.Put(o, t + '\0'), keep();
  if (kind == HsText4 || kind == HsText0) e.Put(kind == HsText4 ? 4 : 0, t + '\0'), kind = Hs;
  else if (ty != kEngineSound && e.HasPtr(o)) return No("pointer there", a);
  if (o + z > int(e.raw.size())) return No("size", a);
  std::string b;
  int64_t n = 0;
  double d;
  if (kind == F) b = Float(t);
  else if (kind == Hs) b = Bytes32(H(t));
  else if (kind == Tx) b = Bytes32(t.empty() ? 0 : WholeInt(t, &n) && t.size() > 1 && (t[1] | 32) == 'x' ? uint32_t(n) : FileHash(t));
  else {
    std::string l = Lower(t);
    if (l == "true" || l == "false") n = l == "true";
    else if (!WholeInt(t, &n)) n = WholeFloat(t, &d) ? int64_t(d) : int64_t(H(t));
    b = std::string(reinterpret_cast<char*>(&n), size_t(z));
  }
  e.raw.replace(o, z, b);
  keep();
}

void State::Settle(const Db& before) {
  std::unordered_map<uint32_t, std::map<int, int>> n;
  for (const auto& [k, r] : before.recs) n[uint32_t(k >> 32)][r.vault]++;
  for (auto& [k, r] : db.recs) {
    const uint32_t c = uint32_t(k >> 32);
    if (r.parent == c && !db.recs.count(MakeKey(c, c))) r.parent = 0;  // (the class itself as the parent: none)
    if (r.vault >= 0) continue;
    int most = 0;
    for (const auto& [v, m] : n[c]) if (m > most) most = m, r.vault = v;
  }
}

}  // namespace modbuild
