// 7z archives (LZMA, LZMA2 and stored; what else is in one can't be read, programs with BCJ for instance).
#include <algorithm>
#include <cstring>

#include "archive.h"

namespace modbuild {
namespace {

using Sink = std::function<bool(const uint8_t*, size_t)>;  // false: enough

// The packed bytes of a stream.
struct Packed {
  const InFile* f;
  uint64_t at, end;
  Bytes buf;
  size_t pos = 0, have = 0;
  bool bad = false;
  Packed(const InFile* file, uint64_t a, uint64_t n) : f(file), at(a), end(a + n), buf(1 << 20) {}
  uint8_t Byte() {
    if (pos == have) {
      have = size_t(std::min<uint64_t>(buf.size(), end - at)), pos = 0;
      if (!have || !f->At(at, buf.data(), have)) return bad = true, have = 0, uint8_t(0);
      at += have;
    }
    return buf[pos++];
  }
};

class Lzma {
 public:
  Lzma(Packed& in, uint32_t dict, const Sink& sink) : in_(in), sink_(sink), dict_(std::max<uint32_t>(dict, 4096)) { ring_.resize(dict_); }
  void Props(uint8_t b) {
    lc_ = b % 9, b /= 9, lp_ = b % 5, pb_ = b / 5;
    lit_.assign(size_t(0x300) << (lc_ + lp_), 1024);
  }
  void ResetState() {
    auto one = [](auto& a) { for (auto& v : a) v = 1024; };
    std::fill(lit_.begin(), lit_.end(), uint16_t(1024));
    one(isMatch_), one(isRep_), one(isRep0_), one(isRep1_), one(isRep2_), one(isRep0Long_), one(slot_), one(special_), one(align_);
    len_.Reset(), repLen_.Reset();
    state_ = 0, rep_[0] = rep_[1] = rep_[2] = rep_[3] = 0;
  }
  void ResetDict() { total_ = 0; }
  void InitRange() {
    in_.Byte(), code_ = 0, range_ = 0xFFFFFFFF;
    for (int i = 0; i < 4; i++) code_ = code_ << 8 | in_.Byte();
  }
  bool Flush() {
    const bool more = at_ == told_ || sink_(&ring_[told_], at_ - told_);
    told_ = at_;
    if (at_ == dict_) at_ = told_ = 0;
    return !(stopped_ = !more);
  }
  bool stopped() const { return stopped_; }
  bool Raw(uint32_t n) {
    for (; n; n--) {
      Put(in_.Byte());
      if (stopped_ || in_.bad) return false;
    }
    return true;
  }
  // `n` bytes more.
  bool Run(uint64_t n) {
    while (n && !in_.bad && !stopped_) {
      const uint32_t ps = uint32_t(total_) & ((1u << pb_) - 1);
      if (!Bit(isMatch_[state_ * 16 + ps])) {
        Literal(), n--;
        continue;
      }
      uint32_t len;
      if (!Bit(isRep_[state_])) {
        rep_[3] = rep_[2], rep_[2] = rep_[1], rep_[1] = rep_[0];
        len = len_.Read(*this, ps);
        state_ = state_ < 7 ? 7 : 10;
        const uint32_t slot = Tree(&slot_[std::min(len, 3u) * 64], 6);
        if (slot < 4) {
          rep_[0] = slot;
        } else {
          const int b = int(slot / 2 - 1);
          uint32_t d = (2 | (slot & 1)) << b;
          if (slot < 14) {
            uint32_t m = 1;
            uint16_t* p = &special_[d - slot];
            for (int i = 0; i < b; i++) {
              const uint32_t v = Bit(p[m]);
              m = m * 2 + v, d += v << i;
            }
          } else {
            uint32_t v = 0;
            for (int i = 0; i < b - 4; i++) {
              range_ >>= 1;
              const uint32_t t = 0 - ((code_ -= range_) >> 31);
              code_ += range_ & t, v = v * 2 + t + 1;
              Norm();
            }
            d += v << 4;
            uint32_t m = 1;
            for (int i = 0; i < 4; i++) {
              const uint32_t x = Bit(align_[m]);
              m = m * 2 + x, d += x << i;
            }
          }
          rep_[0] = d;
        }
        if (rep_[0] == 0xFFFFFFFF) return false;  // (an end mark: not in these)
      } else {
        if (!Bit(isRep0_[state_])) {
          if (!Bit(isRep0Long_[state_ * 16 + ps])) {
            state_ = state_ < 7 ? 9 : 11;
            if (rep_[0] >= total_) return false;
            Put(Back(rep_[0])), n--;
            continue;
          }
        } else {
          uint32_t d;
          if (!Bit(isRep1_[state_])) {
            d = rep_[1];
          } else {
            if (!Bit(isRep2_[state_])) d = rep_[2];
            else d = rep_[3], rep_[3] = rep_[2];
            rep_[2] = rep_[1];
          }
          rep_[1] = rep_[0], rep_[0] = d;
        }
        len = repLen_.Read(*this, ps);
        state_ = state_ < 7 ? 8 : 11;
      }
      len += 2;
      if (rep_[0] >= total_ || rep_[0] >= dict_ || len > n) return false;
      n -= len;
      const uint32_t back = rep_[0] + 1;
      if (at_ >= back && at_ + len < dict_) {
        uint8_t* d = &ring_[at_];
        for (uint32_t i = 0; i < len; i++) d[i] = d[int64_t(i) - back];
        at_ += len, total_ += len;
      } else {
        for (; len && !stopped_; len--) Put(Back(rep_[0]));
      }
    }
    return !n;
  }

 private:
  void Norm() {
    if (range_ < 1u << 24) range_ <<= 8, code_ = code_ << 8 | in_.Byte();
  }
  uint32_t Bit(uint16_t& p) {
    const uint32_t bound = (range_ >> 11) * p;
    uint32_t v;
    if (code_ < bound) range_ = bound, p += (2048 - p) >> 5, v = 0;
    else range_ -= bound, code_ -= bound, p -= p >> 5, v = 1;
    Norm();
    return v;
  }
  uint32_t Tree(uint16_t* p, int bits) {
    uint32_t m = 1;
    for (int i = 0; i < bits; i++) m = m * 2 + Bit(p[m]);
    return m - (1u << bits);
  }
  uint8_t Back(uint32_t d) const { return ring_[at_ > d ? at_ - d - 1 : at_ + dict_ - d - 1]; }
  void Put(uint8_t v) {
    ring_[at_++] = v, total_++;
    if (at_ == dict_) Flush();
  }
  void Literal() {
    const uint32_t prev = total_ ? Back(0) : 0;
    uint16_t* p = &lit_[size_t(0x300) * (((total_ & ((1u << lp_) - 1)) << lc_) + (prev >> (8 - lc_)))];
    uint32_t s = 1;
    if (state_ >= 7) {
      uint32_t m = Back(rep_[0]);
      do {
        const uint32_t mb = m >> 7 & 1;
        m <<= 1;
        const uint32_t b = Bit(p[((1 + mb) << 8) + s]);
        s = s * 2 + b;
        if (mb != b) break;
      } while (s < 0x100);
    }
    while (s < 0x100) s = s * 2 + Bit(p[s]);
    Put(uint8_t(s));
    state_ = state_ < 4 ? 0 : state_ < 10 ? state_ - 3 : state_ - 6;
  }
  struct Length {
    uint16_t choice[2], low[16 * 8], mid[16 * 8], high[256];
    void Reset() {
      for (uint16_t* p = choice; p < reinterpret_cast<uint16_t*>(this) + sizeof(*this) / 2; p++) *p = 1024;
    }
    uint32_t Read(Lzma& z, uint32_t ps) {
      if (!z.Bit(choice[0])) return z.Tree(&low[ps * 8], 3);
      if (!z.Bit(choice[1])) return 8 + z.Tree(&mid[ps * 8], 3);
      return 16 + z.Tree(high, 8);
    }
  };
  Packed& in_;
  const Sink& sink_;
  uint32_t dict_, at_ = 0, told_ = 0;
  uint64_t total_ = 0;
  Bytes ring_;
  bool stopped_ = false;
  uint32_t range_ = 0, code_ = 0, rep_[4] = {}, state_ = 0;
  int lc_ = 0, lp_ = 0, pb_ = 0;
  std::vector<uint16_t> lit_;
  uint16_t isMatch_[12 * 16], isRep_[12], isRep0_[12], isRep1_[12], isRep2_[12], isRep0Long_[12 * 16], slot_[4 * 64], special_[128], align_[16];
  Length len_, repLen_;
};

enum Kind { kStored, kLzma, kLzma2, kOther };
struct Folder {
  Kind kind = kOther;
  Bytes props;
  uint64_t at = 0, packed = 0, size = 0;
  std::vector<uint64_t> sizes;  // of its files
  std::vector<uint32_t> crcs;
  std::vector<bool> has;
};

bool Unpack(const InFile& f, const Folder& d, const Sink& sink) {
  Packed in(&f, d.at, d.packed);
  if (d.kind == kStored) {
    for (uint64_t n = d.size; n;) {
      const size_t k = size_t(std::min<uint64_t>(n, in.buf.size()));
      if (!f.At(d.at + d.size - n, in.buf.data(), k)) return false;
      if (!sink(in.buf.data(), k)) return true;
      n -= k;
    }
    return true;
  }
  if (d.kind == kLzma) {
    if (d.props.size() != 5) return false;
    uint32_t dict;
    memcpy(&dict, &d.props[1], 4);
    Lzma z(in, uint32_t(std::min<uint64_t>(dict, d.size)), sink);
    if (d.props[0] >= 225) return false;
    z.Props(d.props[0]), z.ResetState(), z.InitRange();
    return (z.Run(d.size) && z.Flush()) || z.stopped();
  }
  if (d.kind != kLzma2 || d.props.size() != 1 || d.props[0] > 40) return false;
  const uint8_t b = d.props[0];
  const uint64_t dict = b == 40 ? 0xFFFFFFFFull : uint64_t(2 | (b & 1)) << (b / 2 + 11);
  if (dict > 1u << 29) return false;
  Lzma z(in, uint32_t(dict), sink);
  for (;;) {
    const uint8_t c = in.Byte();
    if (in.bad) return false;
    if (!c) break;
    uint32_t n = uint32_t(in.Byte()) << 8;
    n |= in.Byte();
    if (c < 3) {
      if (c == 1) z.ResetDict();
      if (!z.Raw(n + 1)) return z.stopped();
      continue;
    }
    if (c < 0x80) return false;
    n += uint32_t(c & 31) << 16;
    in.Byte(), in.Byte();
    const int reset = c >> 5 & 3;
    if (reset == 3) z.ResetDict();
    if (reset >= 2) z.Props(in.Byte());
    if (reset) z.ResetState();
    z.InitRange();
    if (!z.Run(n + 1)) return z.stopped();
  }
  return z.Flush() || z.stopped();
}

class SevenZip : public Archive {
 public:
  explicit SevenZip(const std::string& path) : file_(path) {}
  bool Load(std::string* err) {
    uint8_t h[32];
    if (!file_.ok() || !file_.At(0, h, 32) || memcmp(h, "7z\xBC\xAF\x27\x1C", 6)) return *err = "not a 7z file", false;
    uint64_t off, size;
    memcpy(&off, h + 12, 8), memcpy(&size, h + 20, 8);
    if (off + size + 32 > file_.size() || size > 1 << 26 || !size) return *err = "the 7z file ends too early", false;
    Bytes b(static_cast<size_t>(size));
    if (!file_.At(32 + off, b.data(), b.size())) return *err = "the 7z file can't be read", false;
    for (int i = 0; i < 4; i++) {
      p_ = b.data(), e_ = p_ + b.size(), bad_ = false;
      const uint64_t id = Num();
      if (id == 1) return Header() && !bad_ ? true : (*err = "the 7z file is damaged", false);
      std::vector<Folder> f;
      if (id != 0x17 || !Streams(f) || f.empty() || bad_) break;
      Bytes u;
      if (!Unpack(file_, f[0], [&](const uint8_t* d, size_t n) { return u.insert(u.end(), d, d + n), true; }) || u.size() != f[0].size) break;
      b = std::move(u);
    }
    return *err = "the 7z file is damaged", false;
  }
  bool Read(int i, Bytes* out, std::string* err) override {
    return ReadMany({i}, [&](int, Bytes&& b) { return *out = std::move(b), true; }, nullptr, err);
  }
  uint64_t Work(const std::vector<int>& want) const override {
    std::vector<uint64_t> up(folders_.size());
    for (int i : want)
      if (at_[i].folder >= 0) up[at_[i].folder] = std::max(up[at_[i].folder], at_[i].from + items_[i].size);
    uint64_t n = 0;
    for (uint64_t u : up) n += u;
    return n;
  }
  bool ReadMany(const std::vector<int>& want, const std::function<bool(int, Bytes&&)>& got, const std::function<bool(uint64_t)>& progress, std::string* err) override {
    std::vector<int> s = want;
    std::sort(s.begin(), s.end(), [&](int a, int b) { return at_[a].folder != at_[b].folder ? at_[a].folder < at_[b].folder : at_[a].from < at_[b].from; });
    uint64_t before = 0;
    size_t k = 0;
    while (k < s.size() && at_[s[k]].folder < 0) {
      if (!got(s[k++], {})) return true;
    }
    while (k < s.size()) {
      const int fd = at_[s[k]].folder;
      uint64_t pos = 0;
      Bytes cur;
      uint64_t had = 0;  // of the item, with what is left out
      uint32_t crc = 0;
      bool stop = false, wrong = false, on = false;
      auto next = [&] { return k < s.size() && at_[s[k]].folder == fd; };
      auto done = [&] {
        if (items_[s[k]].hasCrc && crc != items_[s[k]].crc) return wrong = true, false;
        const int i = s[k++];
        on = false;
        if (!got(i, std::move(cur))) return stop = true, false;
        cur = {};
        return true;
      };
      const bool ok = Unpack(file_, folders_[fd], [&](const uint8_t* d, size_t n) {
        while (next()) {
          const uint64_t from = at_[s[k]].from, size = items_[s[k]].size;
          if (!on && from >= pos + n && size) break;
          const uint64_t skip = std::min(size, skip_.count(s[k]) ? skip_[s[k]] : 0);
          if (!on) cur.clear(), cur.reserve(size_t(size - skip)), on = true, had = 0, crc = 0;
          const uint64_t a = std::max(pos, from + had), z = std::min(pos + n, from + size);
          if (z > a) {
            crc = Crc32(d + (a - pos), size_t(z - a), crc), had += z - a;
            if (const uint64_t b = std::max(a, from + skip); z > b) cur.insert(cur.end(), d + (b - pos), d + (z - pos));
          }
          if (had < size) break;
          if (!done()) return false;
        }
        pos += n;
        if (progress && !progress(before + pos)) return stop = true, false;
        return next();
      });
      if (stop) return true;
      if (!ok || wrong || next()) return *err = (k < s.size() ? items_[s[k]].name : "") + " couldn't be unpacked", false;
      before += pos;
    }
    return true;
  }

 private:
  struct Where {
    int folder = -1;
    uint64_t from = 0;
  };
  uint8_t U8() { return p_ < e_ ? *p_++ : (bad_ = true, uint8_t(0)); }
  uint32_t U32() {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= uint32_t(U8()) << (8 * i);
    return v;
  }
  uint64_t Num() {
    const uint8_t f = U8();
    uint64_t v = 0;
    for (int i = 0, m = 0x80; i < 8; i++, m >>= 1) {
      if (!(f & m)) return v | uint64_t(f & (m - 1)) << (8 * i);
      v |= uint64_t(U8()) << (8 * i);
    }
    return v;
  }
  size_t Count() {
    const uint64_t v = Num();
    if (v > 1 << 20) return bad_ = true, 0;
    return size_t(v);
  }
  std::vector<bool> Bits(size_t n) {
    std::vector<bool> r(n);
    for (size_t i = 0, v = 0; i < n; i++, v <<= 1) {
      if (!(i & 7)) v = U8();
      r[i] = v & 0x80;
    }
    return r;
  }
  std::vector<bool> AllOrBits(size_t n) { return U8() ? std::vector<bool>(n, true) : Bits(n); }
  bool Streams(std::vector<Folder>& out) {
    uint64_t at = 32;
    std::vector<uint64_t> packs;
    std::vector<size_t> packOf;
    std::vector<uint32_t> crc;
    std::vector<bool> has;
    bool sub = false;
    for (;;) {
      const uint64_t id = Num();
      if (bad_) return false;
      if (id == 0) break;
      if (id == 6) {
        at += Num();
        packs.resize(Count());
        for (uint64_t t; (t = Num()) && !bad_;) {
          if (t == 9) for (auto& s : packs) s = Num();
          else if (t == 10) for (bool b : AllOrBits(packs.size())) b ? U32() : 0;
          else return false;
        }
      } else if (id == 7) {
        if (Num() != 11) return false;
        out.resize(Count());
        if (U8()) return false;
        std::vector<size_t> outs, mainOut;
        size_t pack = 0;
        for (Folder& f : out) {
          const size_t coders = Count();
          size_t in = 0, no = 0;
          for (size_t c = 0; c < coders && !bad_; c++) {
            const uint8_t t = U8();
            uint32_t method = 0;
            for (int i = 0; i < (t & 15); i++) method = method << 8 | U8();
            size_t a = 1, b = 1;
            if (t & 0x10) a = Count(), b = Count();
            Bytes props;
            if (t & 0x20) for (size_t n = Count(); n && !bad_; n--) props.push_back(U8());
            in += a, no += b;
            if (coders == 1) f.kind = method == 0x21 ? kLzma2 : method == 0x30101 ? kLzma : method == 0 ? kStored : kOther, f.props = props;
          }
          if (!no) return false;
          std::vector<bool> bound(no);
          for (size_t i = 0; i + 1 < no; i++) {
            Num();
            const size_t o = Count();
            if (o < no) bound[o] = true;
          }
          const size_t np = in - (no - 1);
          if (np > 1) for (size_t i = 0; i < np; i++) Num();
          packOf.push_back(pack), pack += np, outs.push_back(no);
          mainOut.push_back(size_t(std::find(bound.begin(), bound.end(), false) - bound.begin()));
        }
        has.assign(out.size(), false), crc.assign(out.size(), 0);
        for (uint64_t t; (t = Num()) && !bad_;) {
          if (t == 12) {
            for (size_t i = 0; i < out.size(); i++)
              for (size_t o = 0; o < outs[i]; o++) {
                const uint64_t v = Num();
                if (o == mainOut[i]) out[i].size = v;
              }
          } else if (t == 10) {
            has = AllOrBits(out.size());
            for (size_t i = 0; i < out.size(); i++) if (has[i]) crc[i] = U32();
          } else {
            return false;
          }
        }
      } else if (id == 8) {
        sub = true;
        std::vector<size_t> n(out.size(), 1);
        uint64_t t = Num();
        if (t == 13) {
          for (auto& v : n) v = Count();
          t = Num();
        }
        for (size_t i = 0; i < out.size(); i++) {
          uint64_t left = out[i].size;
          for (size_t k = 0; k + 1 < n[i]; k++) {
            const uint64_t v = t == 9 ? Num() : 0;
            out[i].sizes.push_back(v), left -= v;
          }
          if (n[i]) out[i].sizes.push_back(left);
          out[i].crcs.assign(n[i], 0), out[i].has.assign(n[i], false);
          if (n[i] == 1 && has[i]) out[i].crcs[0] = crc[i], out[i].has[0] = true;
        }
        if (t == 9) t = Num();
        for (; t && !bad_; t = Num()) {
          if (t != 10) return false;
          size_t m = 0;
          for (auto& f : out) for (bool b : f.has) m += !b;
          const auto h = AllOrBits(m);
          m = 0;
          for (auto& f : out)
            for (size_t k = 0; k < f.has.size(); k++)
              if (!f.has[k] && h[m++]) f.crcs[k] = U32(), f.has[k] = true;
        }
      } else {
        return false;
      }
    }
    for (size_t i = 0; i < out.size(); i++) {
      uint64_t o = at;
      for (size_t k = 0; k < packOf[i] && k < packs.size(); k++) o += packs[k];
      if (packOf[i] >= packs.size()) return false;
      out[i].at = o, out[i].packed = packs[packOf[i]];
      if (out[i].at + out[i].packed > file_.size()) return false;
      if (!sub) out[i].sizes = {out[i].size}, out[i].crcs = {crc[i]}, out[i].has = {bool(has[i])};
    }
    return true;
  }
  bool Header() {
    std::vector<std::string> names;
    std::vector<bool> empty;
    for (;;) {
      const uint64_t id = Num();
      if (bad_) return false;
      if (id == 0) break;
      if (id == 4) {
        if (!Streams(folders_)) return false;
      } else if (id == 5) {
        const size_t n = Count();
        names.resize(n), empty.assign(n, false);
        std::vector<bool> file;
        for (uint64_t t; (t = Num()) && !bad_;) {
          const uint64_t size = Num();
          if (size > uint64_t(e_ - p_)) return false;
          const uint8_t* next = p_ + size;
          if (t == 14) empty = Bits(n);
          if (t == 15) {
            size_t m = 0;
            for (bool b : empty) m += b;
            file = Bits(m);
          }
          if (t == 17) {
            if (U8()) return false;
            for (auto& s : names)
              while (p_ + 1 < next) {
                const uint32_t c = p_[0] | p_[1] << 8;
                p_ += 2;
                if (!c) break;
                if (c < 0x80) s += c == '\\' ? '/' : char(c);
                else if (c < 0x800) s += char(0xC0 | c >> 6), s += char(0x80 | (c & 63));
                else s += char(0xE0 | c >> 12), s += char(0x80 | (c >> 6 & 63)), s += char(0x80 | (c & 63));
              }
          }
          p_ = next;
        }
        size_t f = 0, k = 0, m = 0;
        uint64_t from = 0;
        for (size_t i = 0; i < n; i++) {
          Item it;
          it.name = names[i];
          Where w;
          if (empty[i]) {
            const bool isFile = m < file.size() && file[m];
            m++;
            if (!isFile) continue;
          } else {
            while (f < folders_.size() && k == folders_[f].sizes.size()) f++, k = 0, from = 0;
            if (f == folders_.size()) return false;
            it.size = folders_[f].sizes[k], it.crc = folders_[f].crcs[k], it.hasCrc = folders_[f].has[k];
            w.folder = int(f), w.from = from, from += it.size, k++;
          }
          items_.push_back(it), at_.push_back(w);
        }
      } else {
        return false;
      }
    }
    return !items_.empty();
  }
  InFile file_;
  const uint8_t *p_ = nullptr, *e_ = nullptr;
  bool bad_ = false;
  std::vector<Folder> folders_;
  std::vector<Where> at_;
};

}  // namespace

std::unique_ptr<Archive> OpenSevenZip(const std::string& path, std::string* err) {
  auto z = std::make_unique<SevenZip>(path);
  if (!z->Load(err)) return nullptr;
  return z;
}

}  // namespace modbuild
