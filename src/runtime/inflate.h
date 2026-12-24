#pragma once
// zlib streams (the mods' files). A decoder of our own: the desktop host has no zlib.
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rt {

class Inflate {
 public:
  Inflate(const uint8_t* in, size_t n, uint8_t* out, size_t size)
      : in_(in), end_(in + n), out_(out), size_(size) {}

  // True when the stream held exactly `size` bytes.
  bool Run(bool raw = false) {
    if (end_ - in_ < 2) return false;
    if (!raw) in_ += 2;  // (zlib's header)
    for (bool last = false; !last;) {
      last = Bits(1);
      uint32_t type = Bits(2);
      bool ok = type == 0 ? Stored() : type == 1 ? Fixed() : type == 2 && Dynamic();
      if (!ok || over_) return false;
    }
    return at_ == size_;
  }

 private:
  static constexpr int kFast = 10;
  struct Huffman {
    uint16_t fast[1 << kFast];  // length << 12 | symbol, 0: longer than kFast
    uint16_t count[16], symbol[288];
  };

  void Fill() {
    while (have_ <= 24) {
      if (in_ < end_) hold_ |= uint32_t(*in_++) << have_;
      else if (++past_ > 4) over_ = true;  // (a few zero bytes past the end are fine)
      have_ += 8;
    }
  }
  uint32_t Bits(int n) {
    if (have_ < n) Fill();
    uint32_t v = hold_ & ((1u << n) - 1);
    hold_ >>= n, have_ -= n;
    return v;
  }

  static bool Build(Huffman& h, const uint8_t* lengths, int n) {
    memset(&h, 0, sizeof h);
    for (int i = 0; i < n; i++) h.count[lengths[i]]++;
    h.count[0] = 0;
    uint16_t offs[16] = {}, code[16] = {};
    int left = 1;
    for (int l = 1; l < 16; l++) {
      left = left * 2 - h.count[l];
      if (left < 0) return false;
      offs[l] = uint16_t(offs[l - 1] + h.count[l - 1]);
      code[l] = uint16_t((code[l - 1] + h.count[l - 1]) << 1);
    }
    for (int i = 0; i < n; i++) {
      int l = lengths[i];
      if (!l) continue;
      h.symbol[offs[l]++] = uint16_t(i);
      uint32_t c = code[l]++, r = 0;
      if (l > kFast) continue;
      for (int b = 0; b < l; b++) r |= ((c >> b) & 1) << (l - 1 - b);
      for (; r < (1u << kFast); r += 1u << l) h.fast[r] = uint16_t(l << 12 | i);
    }
    return true;
  }
  int Symbol(const Huffman& h) {
    if (have_ < 15) Fill();
    if (uint16_t f = h.fast[hold_ & ((1 << kFast) - 1)]) {
      hold_ >>= f >> 12, have_ -= f >> 12;
      return f & 0xFFF;
    }
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
      code |= (hold_ >> (l - 1)) & 1;
      int count = h.count[l];
      if (code - count < first) {
        hold_ >>= l, have_ -= l;
        return h.symbol[index + (code - first)];
      }
      index += count, first = (first + count) << 1, code <<= 1;
    }
    return -1;
  }

  bool Stored() {
    int drop = have_ & 7;
    hold_ >>= drop, have_ -= drop;
    uint32_t n = Bits(16), inverse = Bits(16);
    if ((n ^ inverse) != 0xFFFF || n > size_ - at_) return false;
    for (; n && have_; n--) out_[at_++] = uint8_t(Bits(8));
    if (n > size_t(end_ - in_)) return false;
    memcpy(out_ + at_, in_, n);
    at_ += n, in_ += n;
    return true;
  }
  bool Fixed() {
    uint8_t l[288 + 30];
    for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    for (int i = 0; i < 30; i++) l[288 + i] = 5;
    return Build(lit_, l, 288) && Build(dist_, l + 288, 30) && Codes();
  }
  bool Dynamic() {
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint32_t nlit = Bits(5) + 257, ndist = Bits(5) + 1, ncode = Bits(4) + 4;
    if (nlit > 286 || ndist > 30) return false;
    uint8_t l[320] = {};
    for (uint32_t i = 0; i < ncode; i++) l[order[i]] = uint8_t(Bits(3));
    if (!Build(lit_, l, 19)) return false;
    uint8_t lengths[320] = {};
    for (uint32_t i = 0; i < nlit + ndist;) {
      int s = Symbol(lit_);
      if (s < 0 || over_) return false;
      if (s < 16) {
        lengths[i++] = uint8_t(s);
        continue;
      }
      if (s == 16 && !i) return false;
      uint8_t v = s == 16 ? lengths[i - 1] : 0;
      uint32_t n = s == 16 ? 3 + Bits(2) : s == 17 ? 3 + Bits(3) : 11 + Bits(7);
      if (i + n > nlit + ndist) return false;
      while (n--) lengths[i++] = v;
    }
    return Build(lit_, lengths, int(nlit)) && Build(dist_, lengths + nlit, int(ndist)) && Codes();
  }
  bool Codes() {
    static const uint16_t lenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                         31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t lenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t distBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                          193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t distExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
      int s = Symbol(lit_);
      if (s < 0 || over_) return false;
      if (s < 256) {
        if (at_ >= size_) return false;
        out_[at_++] = uint8_t(s);
        continue;
      }
      if (s == 256) return true;
      s -= 257;
      if (s >= 29) return false;
      uint32_t n = lenBase[s] + Bits(lenExtra[s]);
      int d = Symbol(dist_);
      if (d < 0 || d >= 30) return false;
      uint32_t back = distBase[d] + Bits(distExtra[d]);
      if (back > at_ || n > size_ - at_) return false;
      uint8_t* to = out_ + at_;
      at_ += n;
      if (back >= n) memcpy(to, to - back, n);
      else for (; n; n--, to++) *to = to[-int(back)];
    }
  }

  const uint8_t *in_, *end_;
  uint8_t* out_;
  size_t size_, at_ = 0;
  uint32_t hold_ = 0;
  int have_ = 0, past_ = 0;
  bool over_ = false;
  Huffman lit_, dist_;
};

}  // namespace rt
