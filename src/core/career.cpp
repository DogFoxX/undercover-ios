#include "career.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace ps {
namespace {

uint32_t Be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint32_t Be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }

// ---- The scrambling ----

// MD5 of exactly 16 bytes.
void Md5Of16(const uint8_t in[16], uint8_t out[16]) {
  static const uint32_t* const k = [] {
    static uint32_t t[64];
    for (int i = 0; i < 64; i++) t[i] = uint32_t(std::floor(std::fabs(std::sin(double(i + 1))) * 4294967296.0));
    return t;
  }();
  static const uint8_t turn[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
  uint32_t w[16] = {};
  for (int i = 0; i < 4; i++) w[i] = in[4 * i] | in[4 * i + 1] << 8 | in[4 * i + 2] << 16 | (uint32_t)in[4 * i + 3] << 24;
  w[4] = 0x80;
  w[14] = 128;  // (bits)
  const uint32_t start[4] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476};
  uint32_t a = start[0], b = start[1], c = start[2], d = start[3];
  for (int i = 0; i < 64; i++) {
    uint32_t f;
    int g;
    switch (i / 16) {
      case 0: f = (b & c) | (~b & d), g = i; break;
      case 1: f = (d & b) | (~d & c), g = (5 * i + 1) % 16; break;
      case 2: f = b ^ c ^ d, g = (3 * i + 5) % 16; break;
      default: f = c ^ (b | ~d), g = (7 * i) % 16;
    }
    const uint32_t x = a + f + k[i] + w[g];
    const int s = turn[i / 16][i % 4];
    a = d, d = c, c = b;
    b += x << s | x >> (32 - s);
  }
  const uint32_t sum[4] = {start[0] + a, start[1] + b, start[2] + c, start[3] + d};
  for (int i = 0; i < 16; i++) out[i] = uint8_t(sum[i / 4] >> (8 * (i % 4)));
}

constexpr uint32_t kDatabase = 0x3DD1CAB7;  // the database's part of the save: this, its size, 8 bytes, then itself
constexpr uint8_t kStart[16] = {0x21, 0xF3, 0xC6, 0xD2, 0x08, 0x63, 0xAA, 0xAC,  // (the program's, at 830FD5C0)
                                0x38, 0xE2, 0x20, 0x62, 0x0D, 0x0D, 0x4D, 0x52};
constexpr char kMagic[] = "SQLite format 3";  // (16 bytes with its end)

// ---- SQLite's file format, as much of it as two tables of numbers need ----

struct Record {
  int64_t row = 0;
  const uint8_t* at = nullptr;  // of its bytes, those in its page
  size_t size = 0;
};

class Database {
 public:
  explicit Database(const std::vector<uint8_t>& d) : d_(d) {
    page_ = Be16(&d[16]) == 1 ? 65536 : Be16(&d[16]);
    if (page_ < 512 || (page_ & (page_ - 1)) || d[20] > page_ - 480) page_ = 0;
    else usable_ = page_ - d[20], pages_ = d.size() / page_;
  }

  // Every record of the table whose tree starts at that page (1: the list of tables). False if it is damaged.
  template <class F>
  bool Each(uint32_t root, F&& each) const {
    size_t left = pages_;  // (a tree has each page once: no loops)
    return page_ && Walk(root, each, left, 0);
  }

  // A record's nth value as a number; false if it is none.
  static bool Number(const Record& r, int n, double* out) {
    uint32_t type;
    const uint8_t* p = Value(r, n, &type);
    if (!p) return false;
    static const int bytes[] = {0, 1, 2, 3, 4, 6, 8, 8};
    if (type == 8 || type == 9) return *out = type - 8, true;
    if (type < 1 || type > 7) return false;
    uint64_t v = type != 7 && (p[0] & 0x80) ? ~0ull : 0;
    for (int i = 0; i < bytes[type]; i++) v = v << 8 | p[i];
    if (type == 7) memcpy(out, &v, 8);
    else *out = double(int64_t(v));
    return true;
  }
  static bool Is(const Record& r, int n, const char* text) {
    uint32_t type;
    const uint8_t* p = Value(r, n, &type);
    const size_t size = strlen(text);
    return p && type == 13 + 2 * size && !memcmp(p, text, size);
  }

 private:
  // 1 to 9 bytes. Null: it goes on past `end`.
  static const uint8_t* Varint(const uint8_t* p, const uint8_t* end, uint64_t* out) {
    uint64_t v = 0;
    for (int i = 0; i < 9 && p < end; i++) {
      const uint8_t b = *p++;
      v = i == 8 ? v << 8 | b : v << 7 | (b & 0x7F);
      if (i == 8 || !(b & 0x80)) return *out = v, p;
    }
    return nullptr;
  }

  static const uint8_t* Value(const Record& r, int n, uint32_t* type) {
    const uint8_t* const end = r.at + r.size;
    uint64_t header, t;
    const uint8_t* p = Varint(r.at, end, &header);
    if (!p || header > r.size) return nullptr;
    const uint8_t *const body = r.at + header, *v = body;
    for (int i = 0;; i++) {
      if (p >= body || !(p = Varint(p, body, &t))) return nullptr;
      static const uint8_t bytes[12] = {0, 1, 2, 3, 4, 6, 8, 8};
      const uint64_t size = t < 12 ? bytes[t] : (t - 12) / 2;
      if (size > size_t(end - v)) return nullptr;
      if (i == n) return *type = t > 0xFFFFFFFF ? 0 : uint32_t(t), v;
      v += size;
    }
  }

  template <class F>
  bool Walk(uint32_t number, F& each, size_t& left, int depth) const {
    if (!number || number > pages_ || !left-- || depth > 20) return false;
    const uint8_t *const page = &d_[(number - 1) * page_], *const end = page + usable_;
    const uint8_t* const h = page + (number == 1 ? 100 : 0);
    const bool leaf = h[0] == 13;
    if (!leaf && h[0] != 5) return false;
    const uint32_t cells = Be16(h + 3);
    const uint8_t* const list = h + (leaf ? 8 : 12);
    if (cells > size_t(end - list) / 2) return false;
    for (uint32_t i = 0; i < cells; i++) {
      const uint32_t at = Be16(list + 2 * i);
      if (at + 4 > usable_) return false;
      const uint8_t* p = page + at;
      if (!leaf) {
        if (!Walk(Be32(p), each, left, depth + 1)) return false;
        continue;
      }
      uint64_t size, row;
      if (!(p = Varint(p, end, &size)) || !(p = Varint(p, end, &row))) return false;
      uint64_t here = size;
      if (size > usable_ - 35) {  // (the rest is in other pages; what is wanted comes first)
        const uint64_t least = (usable_ - 12) * 32 / 255 - 23;
        here = least + (size - least) % (usable_ - 4);
        if (here > usable_ - 35) here = least;
      }
      if (here > size_t(end - p)) return false;
      each(Record{int64_t(row), p, size_t(here)});
    }
    return leaf || Walk(Be32(h + 8), each, left, depth + 1);
  }

  const std::vector<uint8_t>& d_;
  size_t page_ = 0, usable_ = 0, pages_ = 0;
};

constexpr uint32_t kCash = 0x402FD74F;        // in UserData
constexpr uint32_t kReputation = 0xE691BAE9;  // in CareerData: "CurrentCareerXP"

int64_t Whole(double v) { return v >= 0 && v < 1e15 ? int64_t(v) : -1; }

}  // namespace

std::vector<uint8_t> CareerDatabase(const std::vector<uint8_t>& file) {
  std::vector<uint8_t> out;
  if (file.size() < 0x1000 || memcmp(file.data(), "MC02", 4)) return out;
  for (size_t at = 0x1C; at < 0x1000 - 32; at += 4) {
    if (Be32(&file[at]) != kDatabase) continue;
    const size_t size = Be32(&file[at + 4]);  // (from 12 on)
    if (size < 4 + 16 + 512 || size > file.size() - at - 12) continue;
    // Each 16 bytes are mixed with the MD5 of the 16 before them as they are in the file, the first ones with that of
    // the random 16 in front, themselves mixed with the program's.
    const uint8_t* in = &file[at + 16];
    const size_t count = size - 4 - 16;
    uint8_t before[16], mix[16];
    for (int i = 0; i < 16; i++) before[i] = in[i] ^ kStart[i];
    in += 16;
    out.resize(count);
    for (size_t i = 0; i < count; i += 16) {
      const size_t n = std::min<size_t>(16, count - i);
      Md5Of16(before, mix);
      for (size_t j = 0; j < n; j++) out[i + j] = in[i + j] ^ mix[j];
      memcpy(before, in + i, n);
      if (i == 0 && memcmp(out.data(), kMagic, 16)) break;
    }
    if (!memcmp(out.data(), kMagic, 16)) return out;
    out.clear();
  }
  return out;
}

bool ReadCareer(const std::vector<uint8_t>& file, Career* out) {
  *out = Career();
  const std::vector<uint8_t> data = CareerDatabase(file);
  if (data.empty()) return false;
  const Database db(data);
  double user = 0, career = 0;
  const bool listed = db.Each(1, [&](const Record& r) {  // type, name, tbl_name, rootpage, sql
    if (!Database::Is(r, 0, "table")) return;
    if (Database::Is(r, 1, "UserData")) Database::Number(r, 3, &user);
    if (Database::Is(r, 1, "CareerData")) Database::Number(r, 3, &career);
  });
  if (!listed) return false;
  double key, value;
  if (user >= 1 && user < 1e9)  // UDKey integer primary key (so it is the row's number), UDValue
    db.Each(uint32_t(user), [&](const Record& r) {
      if (uint32_t(r.row) == kCash && Database::Number(r, 1, &value)) out->cash = Whole(value);
    });
  if (career >= 1 && career < 1e9)  // CDKey, CDValue
    db.Each(uint32_t(career), [&](const Record& r) {
      if (Database::Number(r, 0, &key) && uint32_t(int64_t(key)) == kReputation && Database::Number(r, 1, &value))
        out->reputation = Whole(value);
    });
  return out->cash >= 0 || out->reputation >= 0;
}

int WheelmanLevel(int64_t reputation) {
  // The game's own table, read out of it while it ran ([career + 0xC], recomp/NOTES.md).
  static const int64_t from[] = {0,       20000,   50000,   120000,  200000,  330000,  480000,  640000,  850000,
                                 1080000, 1350000, 1650000, 2080000, 2600000, 3200000, 3500000, 3800000, 4200000};
  int level = 1;
  while (level < int(std::size(from)) && reputation >= from[level]) level++;
  return level;
}

}  // namespace ps
