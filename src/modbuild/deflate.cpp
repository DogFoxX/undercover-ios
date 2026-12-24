#include "deflate.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace modbuild {
namespace {

constexpr int kLenBase[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr int kLenBits[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr int kDistBase[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr int kDistBits[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

struct Codes {
  std::vector<uint8_t> len;
  std::vector<uint16_t> code;
};
// Huffman code lengths of at most `limit` bits, and the codes with their bits reversed as they are written.
Codes Make(std::vector<uint32_t> freq, int limit) {
  const int n = int(freq.size());
  Codes c{std::vector<uint8_t>(n), std::vector<uint16_t>(n)};
  int used = 0;
  for (uint32_t f : freq) used += f != 0;
  for (int i = 0; i < n && used < 2; i++) if (!freq[i]) freq[i] = 1, used++;  // (a tree of one code isn't allowed everywhere)
  for (;;) {
    struct Node { uint64_t f; int a, b; };
    std::vector<Node> t;
    std::vector<int> leaf, heap;
    auto more = [&](int a, int b) { return t[a].f != t[b].f ? t[a].f > t[b].f : a > b; };
    for (int i = 0; i < n; i++) if (freq[i]) t.push_back({freq[i], -1, i}), heap.push_back(int(t.size()) - 1);
    std::make_heap(heap.begin(), heap.end(), more);
    auto pop = [&] { std::pop_heap(heap.begin(), heap.end(), more); int v = heap.back(); heap.pop_back(); return v; };
    while (heap.size() > 1) {
      const int a = pop(), b = pop();
      t.push_back({t[a].f + t[b].f, a, b}), heap.push_back(int(t.size()) - 1), std::push_heap(heap.begin(), heap.end(), more);
    }
    std::vector<int> depth(t.size());
    int most = 0;
    for (int i = int(t.size()) - 1; i >= 0; i--) {
      if (t[i].a < 0) c.len[t[i].b] = uint8_t(std::min(depth[i], 255)), most = std::max(most, depth[i]);
      else depth[t[i].a] = depth[t[i].b] = depth[i] + 1;
    }
    if (most <= limit) break;
    for (auto& f : freq) if (f) f = (f >> 2) + 1;  // (flatter, until it fits)
  }
  int count[17] = {}, next[17] = {};
  for (uint8_t l : c.len) if (l) count[l]++;
  for (int l = 1, v = 0; l <= 16; l++) next[l] = v = (v + count[l - 1]) << 1;
  for (int i = 0; i < n; i++)
    if (const int l = c.len[i]) {
      int v = next[l]++, r = 0;
      for (int b = 0; b < l; b++) r |= (v >> b & 1) << (l - 1 - b);
      c.code[i] = uint16_t(r);
    }
  return c;
}

struct Out {
  Bytes b;
  uint64_t acc = 0;
  int have = 0;
  void Put(uint32_t v, int n) {
    acc |= uint64_t(v) << have, have += n;
    while (have >= 8) b.push_back(uint8_t(acc)), acc >>= 8, have -= 8;
  }
};

}  // namespace

Bytes Deflate(const uint8_t* p, size_t n) {
  Out o;
  o.b = {0x78, 0xDA};
  constexpr int kHash = 15, kWindow = 32768;
  std::vector<int32_t> head(1 << kHash, -1), prev(kWindow, -1);
  auto hash = [&](size_t i) { return (uint32_t(p[i] | p[i + 1] << 8 | p[i + 2] << 16) * 0x9E3779B1u) >> (32 - kHash); };
  std::vector<uint32_t> sym;  // literal, or length << 16 | distance
  uint8_t lenCode[259], *lc = lenCode;
  for (int i = 0, c = 0; i <= 258; i++) { while (c < 28 && i >= kLenBase[c + 1]) c++; lc[i] = uint8_t(c); }
  auto distCode = [](int d) { return int(std::upper_bound(std::begin(kDistBase), std::end(kDistBase), d) - std::begin(kDistBase)) - 1; };
  size_t in = 0;
  auto find = [&](size_t i, int* dist) {
    int best = 2;
    if (i + 3 > n) return 0;
    const int max = int(std::min<size_t>(258, n - i));
    int c = head[hash(i)];
    for (int tries = 64; c >= 0 && i - size_t(c) <= size_t(kWindow - 262) && tries--; c = prev[c & (kWindow - 1)]) {
      if (best < max && p[c + best] != p[i + best]) continue;
      int l = 0;
      while (l < max && p[c + l] == p[i + l]) l++;
      if (l > best) {
        best = l, *dist = int(i - size_t(c));
        if (l == max) break;
      }
    }
    return best > 2 ? best : 0;
  };
  auto add = [&](size_t i) {
    if (i + 3 > n) return;
    const uint32_t h = hash(i);
    prev[i & (kWindow - 1)] = head[h], head[h] = int32_t(i);
  };
  do {
    sym.clear();
    while (in < n && sym.size() < 32000) {
      int dist = 0, len = find(in, &dist);
      add(in);
      if (len && len < 64 && in + 1 < n) {  // (is the next place's match longer? then this one is a letter)
        int d2 = 0;
        if (find(in + 1, &d2) > len) len = 0;
      }
      if (!len) {
        sym.push_back(p[in++]);
        continue;
      }
      sym.push_back(uint32_t(len) << 16 | uint32_t(dist));
      for (int k = 1; k < len; k++) add(in + k);
      in += len;
    }
    std::vector<uint32_t> fl(286), fd(30);
    for (uint32_t s : sym)
      if (s >> 16) fl[257 + lc[s >> 16]]++, fd[distCode(s & 0xFFFF)]++;
      else fl[s]++;
    fl[256] = 1;
    const Codes l = Make(fl, 15), d = Make(fd, 15);
    std::vector<uint8_t> lens(l.len);
    lens.insert(lens.end(), d.len.begin(), d.len.end());
    std::vector<std::array<int, 3>> rle;  // code, extra, its bits
    for (size_t i = 0; i < lens.size();) {
      size_t r = 1;
      while (i + r < lens.size() && lens[i + r] == lens[i]) r++;
      if (!lens[i] && r >= 3) {
        r = std::min<size_t>(r, 138);
        rle.push_back(r < 11 ? std::array<int, 3>{17, int(r) - 3, 3} : std::array<int, 3>{18, int(r) - 11, 7});
      } else if (lens[i] && r >= 4) {
        r = std::min<size_t>(r, 7);
        rle.push_back({lens[i], 0, 0}), rle.push_back({16, int(r) - 4, 2});
      } else {
        r = 1, rle.push_back({lens[i], 0, 0});
      }
      i += r;
    }
    std::vector<uint32_t> fc(19);
    for (auto& r : rle) fc[r[0]]++;
    const Codes c = Make(fc, 7);
    o.Put(in >= n, 1), o.Put(2, 2), o.Put(286 - 257, 5), o.Put(29, 5), o.Put(15, 4);
    for (int i : {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15}) o.Put(c.len[i], 3);
    for (auto& r : rle) o.Put(c.code[r[0]], c.len[r[0]]), o.Put(uint32_t(r[1]), r[2]);
    for (uint32_t s : sym) {
      if (!(s >> 16)) {
        o.Put(l.code[s], l.len[s]);
        continue;
      }
      const int len = s >> 16, dist = s & 0xFFFF, a = lc[len], b = distCode(dist);
      o.Put(l.code[257 + a], l.len[257 + a]), o.Put(uint32_t(len - kLenBase[a]), kLenBits[a]);
      o.Put(d.code[b], d.len[b]), o.Put(uint32_t(dist - kDistBase[b]), kDistBits[b]);
    }
    o.Put(l.code[256], l.len[256]);
  } while (in < n);
  if (o.have) o.Put(0, 8 - o.have);
  uint32_t a = 1, b = 0;
  for (size_t i = 0; i < n;) {
    for (size_t e = std::min(n, i + 5552); i < e; i++) a += p[i], b += a;
    a %= 65521, b %= 65521;
  }
  for (uint32_t v : {b >> 8, b & 255, a >> 8, a & 255}) o.b.push_back(uint8_t(v));
  return o.b;
}

}  // namespace modbuild
