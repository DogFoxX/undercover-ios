// RAR archives of version 5 (docs: rarlab's "RAR 5.0 archive format"; the compression from its description in
// open decoders' documentation). Each file is by itself (not solid), so any can be read alone.
#include <algorithm>
#include <cstring>

#include "archive.h"

namespace modbuild {
namespace {

constexpr int kNC = 306, kDC = 64, kLDC = 16, kRC = 44, kBC = 20;

struct Input {
  const InFile* f;
  uint64_t at, end;  // of the packed data in the file
  Bytes buf;
  size_t pos = 0, have = 0;
  uint64_t hold = 0;  // the next bits, from the top
  int bits = 0;
  uint64_t used = 0;  // bits taken so far
  bool bad = false;

  Input(const InFile* file, uint64_t a, uint64_t n) : f(file), at(a), end(a + n), buf(1 << 20) {}
  int Byte() {
    if (pos == have) {
      have = size_t(std::min<uint64_t>(buf.size(), end - at));
      pos = 0;
      if (!have) return -1;
      if (!f->At(at, buf.data(), have)) return bad = true, have = 0, -1;
      at += have;
    }
    return buf[pos++];
  }
  int past = 0;
  void Fill() {
    if (have - pos >= 8) {
      while (bits <= 56) hold |= uint64_t(buf[pos++]) << (56 - bits), bits += 8;
      return;
    }
    while (bits <= 56) {
      int b = Byte();
      if (b < 0) {
        if (++past > 64) bad = true;
        b = 0;
      }
      hold |= uint64_t(b) << (56 - bits), bits += 8;
    }
  }
  uint32_t Peek(int n) { return uint32_t(hold >> (64 - n)); }
  void Skip(int n) { hold <<= n, bits -= n, used += n; }
  uint32_t Get(int n) {
    if (!n) return 0;
    if (bits < n) Fill();
    uint32_t v = Peek(n);
    Skip(n);
    return v;
  }
  void Align() { Get(int((8 - used % 8) % 8)); }
};

struct Codes {
  static constexpr int kFast = 10;
  uint32_t limit[17];  // by length: first code (left-aligned to 16 bits) that is longer
  uint16_t first[16], symbol[kNC], fast[1 << kFast];
  bool Make(const uint8_t* len, int n) {
    int count[16] = {};
    for (int i = 0; i < n; i++) count[len[i]]++;
    count[0] = 0;
    int at[16], sum = 0;
    uint32_t code = 0;
    limit[0] = 0;
    for (int l = 1; l < 16; l++) {
      at[l] = sum, first[l] = uint16_t(sum);
      sum += count[l];
      code += uint32_t(count[l]) << (16 - l);
      limit[l] = code;
    }
    limit[16] = 0x10000;
    if (code > 0x10000) return false;
    for (int i = 0; i < n; i++)
      if (len[i]) symbol[at[len[i]]++] = uint16_t(i);
    for (uint32_t v = 0; v < 1u << kFast; v++) {
      const uint32_t c = v << (16 - kFast);
      int l = 1;
      while (l <= kFast && c >= limit[l]) l++;
      fast[v] = l > kFast ? 0 : uint16_t(l << 12 | symbol[first[l] + ((c - limit[l - 1]) >> (16 - l))]);
    }
    return true;
  }
  int Read(Input& in) const {
    if (in.bits < 16) in.Fill();
    const uint32_t c = in.Peek(16);
    if (const uint16_t f = fast[c >> (16 - kFast)]) {
      in.Skip(f >> 12);
      return f & 0xFFF;
    }
    int l = kFast + 1;
    while (l < 16 && c >= limit[l]) l++;
    if (l == 16) return in.bad = true, 0;
    in.Skip(l);
    return symbol[first[l] + ((c - limit[l - 1]) >> (16 - l))];
  }
};

struct Filter {
  uint64_t at, size;
  int type, channels;
};

// The whole file is the window: `out` holds all of it.
bool Unpack(Input& in, uint8_t* out, uint64_t size, const std::function<bool(uint64_t)>& progress) {
  auto nc = std::make_unique<Codes>(), dc = std::make_unique<Codes>(), ldc = std::make_unique<Codes>(), rc = std::make_unique<Codes>(), bc = std::make_unique<Codes>();
  std::vector<Filter> filters;
  uint64_t n = 0, old[4] = {}, told = 0;
  uint32_t lastLen = 0;
  bool tables = false;
  auto length = [&](uint32_t slot) {
    if (slot < 8) return 2 + slot;
    const int b = int(slot / 4 - 1);
    return 2 + ((4 | (slot & 3)) << b) + in.Get(b);
  };
  auto number = [&] {
    const int bytes = int(in.Get(2)) + 1;
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v |= in.Get(8) << (8 * i);
    return v;
  };
  for (bool last = false; !last && n < size;) {
    in.Align();
    const uint32_t flags = in.Get(8), sum = in.Get(8);
    const int count = int(flags >> 3 & 3) + 1;
    if (count == 4) return false;
    uint32_t bytes = 0, check = 0x5A ^ flags;
    for (int i = 0; i < count; i++) {
      const uint32_t b = in.Get(8);
      bytes |= b << (8 * i), check ^= b;
    }
    if (check != sum || !bytes) return false;
    last = flags & 0x40;
    const uint64_t end = in.used + uint64_t(bytes - 1) * 8 + (flags & 7) + 1;
    if (flags & 0x80) {
      uint8_t len[kNC + kDC + kLDC + kRC] = {}, small[kBC] = {};
      for (int i = 0; i < kBC;) {
        const uint32_t v = in.Get(4);
        if (v != 15) {
          small[i++] = uint8_t(v);
          continue;
        }
        uint32_t z = in.Get(4);
        if (!z) small[i++] = 15;
        else for (z += 2; z && i < kBC; z--) small[i++] = 0;
      }
      if (!bc->Make(small, kBC)) return false;
      for (int i = 0; i < int(sizeof len) && !in.bad;) {
        const int s = bc->Read(in);
        if (s < 16) {
          len[i++] = uint8_t(s);
          continue;
        }
        uint32_t k = s & 1 ? in.Get(7) + 11 : in.Get(3) + 3;
        if (s < 18 && !i) return false;
        for (; k && i < int(sizeof len); k--, i++) len[i] = s < 18 ? len[i - 1] : 0;
      }
      if (!nc->Make(len, kNC) || !dc->Make(len + kNC, kDC) || !ldc->Make(len + kNC + kDC, kLDC) || !rc->Make(len + kNC + kDC + kLDC, kRC)) return false;
      tables = true;
    }
    if (!tables) return false;
    while (in.used < end && !in.bad) {
      const int s = nc->Read(in);
      if (s < 256) {
        if (n == size) return false;
        out[n++] = uint8_t(s);
        continue;
      }
      uint64_t dist;
      uint32_t len;
      if (s >= 262) {
        len = length(uint32_t(s - 262));
        const uint32_t slot = uint32_t(dc->Read(in));
        dist = 1;
        if (slot < 4) {
          dist += slot;
        } else {
          const int b = int(slot / 2 - 1);
          dist += uint64_t(2 | (slot & 1)) << b;
          if (b >= 4) {
            if (b > 4) dist += uint64_t(in.Get(b - 4)) << 4;
            dist += uint32_t(ldc->Read(in));
          } else {
            dist += in.Get(b);
          }
        }
        len += (dist > 0x100) + (dist > 0x2000) + (dist > 0x40000);
        old[3] = old[2], old[2] = old[1], old[1] = old[0], old[0] = dist, lastLen = len;
      } else if (s == 256) {
        Filter f;
        f.at = n + number(), f.size = number(), f.type = int(in.Get(3)), f.channels = f.type ? 0 : int(in.Get(5)) + 1;
        filters.push_back(f);
        continue;
      } else if (s == 257) {
        if (!lastLen) continue;
        len = lastLen, dist = old[0];
      } else {
        const int k = s - 258;
        dist = old[k];
        for (int i = k; i; i--) old[i] = old[i - 1];
        old[0] = dist, lastLen = len = length(uint32_t(rc->Read(in)));
      }
      if (!dist || dist > n) return false;
      len = uint32_t(std::min<uint64_t>(len, size - n));
      uint8_t* d = out + n;
      const uint8_t* p = d - dist;
      n += len;
      if (dist >= len) memcpy(d, p, len);
      else while (len--) *d++ = *p++;
    }
    if (in.bad) return false;
    if (progress && n - told > 1 << 22) {
      told = n;
      if (!progress(n)) return false;
    }
  }
  if (n != size) return false;
  for (const Filter& f : filters) {
    if (f.at + f.size > size) return false;
    uint8_t* d = out + f.at;
    if (f.type == 0) {
      const Bytes src(d, d + f.size);
      size_t k = 0;
      for (int c = 0; c < f.channels; c++) {
        uint8_t v = 0;
        for (uint64_t i = c; i < f.size; i += f.channels) d[i] = v = uint8_t(v - src[k++]);
      }
    } else if (f.type == 1 || f.type == 2) {
      for (uint64_t i = 0; i + 4 < f.size;) {
        const uint8_t b = d[i++];
        if (b != 0xE8 && !(f.type == 2 && b == 0xE9)) continue;
        const uint32_t off = uint32_t((i + f.at) % 0x1000000);
        uint32_t a;
        memcpy(&a, d + i, 4);
        if (a & 0x80000000) {
          if (!((a + off) & 0x80000000)) a += 0x1000000;
        } else if ((a - 0x1000000) & 0x80000000) {
          a -= off;
        }
        memcpy(d + i, &a, 4), i += 4;
      }
    } else {
      return false;  // (ARM programs: not in these)
    }
  }
  return true;
}

class Rar : public Archive {
 public:
  explicit Rar(const std::string& path) : file_(path) {}
  bool Load(std::string* err) {
    uint8_t sig[8];
    if (!file_.ok() || !file_.At(0, sig, 8) || memcmp(sig, "Rar!\x1A\x07\x01\x00", 8)) return *err = "not a RAR file of version 5 or later", false;
    for (uint64_t at = 8; at + 7 < file_.size();) {
      uint8_t head[16] = {};
      if (!file_.At(at, head, size_t(std::min<uint64_t>(16, file_.size() - at)))) break;
      size_t p = 4;
      const uint64_t size = V(head, p, 16);
      if (!size || size > 1 << 21) return *err = "the RAR file is damaged", false;
      Bytes h(size_t(p + size));
      if (!file_.At(at, h.data(), h.size())) return *err = "the RAR file ends too early", false;
      uint32_t crc;
      memcpy(&crc, h.data(), 4);
      if (Crc32(h.data() + 4, h.size() - 4) != crc) return *err = "the RAR file is damaged", false;
      const uint64_t type = V(h, p), flags = V(h, p);
      const size_t extra = flags & 1 ? size_t(V(h, p)) : 0;
      const uint64_t data = flags & 2 ? V(h, p) : 0;
      if (type == 4) return *err = "the RAR file has a password", false;
      if (type == 5) break;
      if (type == 2) {
        const uint64_t ff = V(h, p), out = V(h, p);
        V(h, p);
        if (ff & 2) p += 4;
        Item it;
        if (ff & 4 && p + 4 <= h.size()) memcpy(&it.crc, &h[p], 4), p += 4, it.hasCrc = true;
        const uint64_t info = V(h, p);
        V(h, p);
        const uint64_t len = V(h, p);
        if (p + len > h.size()) return *err = "the RAR file is damaged", false;
        it.name.assign(reinterpret_cast<char*>(&h[p]), size_t(len)), it.size = out;
        if (flags & 0x18) return *err = "the RAR file is one of several parts", false;
        Where w = {at + h.size(), data, uint32_t(info), ""};
        for (size_t x = h.size() - std::min(extra, h.size()); x < h.size();) {  // (5: the same as another file, which is named)
          const size_t n = size_t(V(h, x)), end = x + n;
          if (!n || end > h.size()) break;
          if (V(h, x) == 5 && V(h, x) == 5) {
            V(h, x);
            const size_t k = size_t(V(h, x));
            if (x + k <= end) w.same.assign(reinterpret_cast<char*>(&h[x]), k);
          }
          x = end;
        }
        if (!(ff & 1)) items_.push_back(it), at_.push_back(w);
      }
      at += h.size() + data;
    }
    if (items_.empty()) return *err = "the RAR file is empty or damaged", false;
    return true;
  }
  bool Read(int i, Bytes* out, std::string* err) override {
    if (items_[i].size > 1ull << 30) return *err = items_[i].name + " is too large", false;
    out->resize(size_t(items_[i].size));
    return Into(i, out->data(), nullptr, err);
  }
  bool ReadToFile(int i, const std::string& path, const std::function<bool(uint64_t)>& progress, std::string* err) override {
    MappedFile m;
    if (!m.Create(path, items_[i].size)) return *err = "no room for " + items_[i].name, false;
    return Into(i, m.data(), progress, err);
  }

 private:
  struct Where {
    uint64_t at, size;
    uint32_t info;
    std::string same;
  };
  template <class T>
  static uint64_t V(const T& b, size_t& p, size_t n = 0) {
    uint64_t v = 0;
    if constexpr (requires { b.size(); }) n = b.size();
    for (int s = 0; p < n && s < 64; s += 7) {
      const uint8_t c = b[p++];
      v |= uint64_t(c & 127) << s;
      if (!(c & 128)) break;
    }
    return v;
  }
  bool Into(int i, uint8_t* out, const std::function<bool(uint64_t)>& progress, std::string* err) {
    const Where& w = at_[i];
    if (!w.same.empty()) {
      for (int k = 0; k < int(items_.size()); k++)
        if (k != i && items_[k].name == w.same && items_[k].size == items_[i].size && at_[k].same.empty()) return Into(k, out, progress, err);
      return *err = items_[i].name + " isn't in the RAR file", false;
    }
    const uint32_t method = w.info >> 7 & 7;
    bool ok = !(w.info & 0x40) && (w.info & 0x3F) <= 1;
    if (!ok) return *err = "the RAR file is a kind the app can't read", false;
    if (!items_[i].size) return true;
    if (!method) {
      ok = w.size == items_[i].size;
      for (uint64_t o = 0; ok && o < w.size; o += 1 << 22) ok = file_.At(w.at + o, out + o, size_t(std::min<uint64_t>(1 << 22, w.size - o))) && (!progress || progress(o));
    } else {
      Input in(&file_, w.at, w.size);
      ok = Unpack(in, out, items_[i].size, progress);
    }
    if (ok && items_[i].hasCrc) ok = Crc32(out, size_t(items_[i].size)) == items_[i].crc;
    if (!ok) *err = items_[i].name + " couldn't be unpacked";
    return ok;
  }
  InFile file_;
  std::vector<Where> at_;
};

}  // namespace

std::unique_ptr<Archive> OpenRar(const std::string& path, std::string* err) {
  auto r = std::make_unique<Rar>(path);
  if (!r->Load(err)) return nullptr;
  return r;
}

}  // namespace modbuild
