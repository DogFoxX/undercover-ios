// Kernel hashes in steps (XeCryptSha*, XeCryptMd5*) and RtlComputeCrc32. The states are the kernel's own
// structures in the game's memory, so the game may copy or keep them.
//   XECRYPT_SHA_STATE: count, state[5], buffer[64]     XECRYPT_MD5_STATE: count, state[4], buffer[64]
#include <algorithm>
#include <cstring>

#include "rt.h"

using namespace rt;

namespace {
uint32_t Rol(uint32_t v, int n) { return v << n | v >> (32 - n); }

void ShaBlock(uint32_t state, const uint8_t* p) {
  uint32_t w[80], h[5];
  for (int i = 0; i < 16; i++) w[i] = uint32_t(p[i * 4]) << 24 | p[i * 4 + 1] << 16 | p[i * 4 + 2] << 8 | p[i * 4 + 3];
  for (int i = 16; i < 80; i++) w[i] = Rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  for (int i = 0; i < 5; i++) h[i] = Ld32(state + i * 4);
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999;
    else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1;
    else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
    else f = b ^ c ^ d, k = 0xCA62C1D6;
    const uint32_t t = Rol(a, 5) + f + e + k + w[i];
    e = d, d = c, c = Rol(b, 30), b = a, a = t;
  }
  const uint32_t r[5] = {a, b, c, d, e};
  for (int i = 0; i < 5; i++) St32(state + i * 4, h[i] + r[i]);
}

void Md5Block(uint32_t state, const uint8_t* p) {
  static const uint8_t kShift[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};
  static const uint32_t kSine[64] = {
      0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
      0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
      0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
      0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
      0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
      0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
      0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
      0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
  uint32_t m[16], h[4];
  memcpy(m, p, 64);  // (little-endian, as the hosts are)
  // The state is kept as MD5's bytes: words that read little-endian.
  memcpy(h, Host(state), 16);
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
  for (int i = 0; i < 64; i++) {
    uint32_t f, g;
    switch (i / 16) {
      case 0: f = (b & c) | (~b & d), g = i; break;
      case 1: f = (d & b) | (~d & c), g = (5 * i + 1) & 15; break;
      case 2: f = b ^ c ^ d, g = (3 * i + 5) & 15; break;
      default: f = c ^ (b | ~d), g = (7 * i) & 15; break;
    }
    const uint32_t t = d;
    d = c, c = b;
    b += Rol(a + f + kSine[i] + m[g], kShift[(i / 16) * 4 + (i & 3)]);
    a = t;
  }
  h[0] += a, h[1] += b, h[2] += c, h[3] += d;
  memcpy(Host(state), h, 16);
}

using Block = void(uint32_t, const uint8_t*);

void Update(uint32_t s, uint32_t words, Block* block, const uint8_t* in, uint32_t n) {
  const uint32_t count = Ld32(s), buffer = s + 4 + words * 4;
  uint32_t have = count & 63;
  St32(s, count + n);
  while (n) {
    const uint32_t take = std::min(64 - have, n);
    memcpy(Host(buffer + have), in, take);
    in += take, n -= take, have += take;
    if (have == 64) block(s + 4, Host(buffer)), have = 0;
  }
}
void Final(uint32_t s, uint32_t words, Block* block, bool bigEndian, uint32_t out, uint32_t size) {
  const uint64_t bits = uint64_t(Ld32(s)) * 8;
  uint8_t pad[72] = {0x80};
  const uint32_t have = Ld32(s) & 63, n = (have < 56 ? 56 : 120) - have;
  for (int i = 0; i < 8; i++) pad[n + i] = uint8_t(bits >> 8 * (bigEndian ? 7 - i : i));
  Update(s, words, block, pad, n + 8);
  if (out) memmove(Host(out), Host(s + 4), std::min(size, words * 4));
}
}  // namespace

GUEST_IMPORT(XeCryptShaInit) {
  static const uint32_t kInit[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  St32(ARG(3), 0);
  for (int i = 0; i < 5; i++) St32(ARG(3) + 4 + i * 4, kInit[i]);
}
GUEST_IMPORT(XeCryptShaUpdate) { Update(ARG(3), 5, ShaBlock, Host(ARG(4)), ARG(5)); }
GUEST_IMPORT(XeCryptShaFinal) { Final(ARG(3), 5, ShaBlock, true, ARG(4), ARG(5)); }

GUEST_IMPORT(XeCryptMd5Init) {
  static const uint32_t kInit[4] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476};
  St32(ARG(3), 0);
  memcpy(Host(ARG(3) + 4), kInit, 16);
}
GUEST_IMPORT(XeCryptMd5Update) { Update(ARG(3), 4, Md5Block, Host(ARG(4)), ARG(5)); }
GUEST_IMPORT(XeCryptMd5Final) { Final(ARG(3), 4, Md5Block, false, ARG(4), ARG(5)); }

// (initial, buffer, length): the zip CRC.
GUEST_IMPORT(RtlComputeCrc32) {
  uint32_t crc = ~ARG(3);
  const uint8_t* p = Host(ARG(4));
  for (uint32_t i = 0, n = ARG(5); i < n; i++) {
    crc ^= p[i];
    for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0);
  }
  RT_RETURN(~crc);
}
