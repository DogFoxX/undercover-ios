#pragma once
// Which of the guest's shader constants a draw reads, and when a copy of them
// already handed to the GPU can be used again.
//
// The constants lie in three blocks of registers (vertex floats, pixel floats,
// and the fetch/bool/loop constants), each bound to the shaders as one buffer
// laid out like the registers. A copy ("snapshot") only holds the constants
// its draw reads; what lies between them is left unwritten, as no shader
// looks there. So a draw uploads a block when one of the constants it reads
// has a new value, and then only what it reads.
#include <cstdint>
#include <cstring>

namespace gpu {

// 256 units of a block, a bit each. A unit is one float4 in the float blocks
// and two dwords (a vertex fetch constant) in the third.
struct ConstMask {
  uint64_t w[4] = {};
  void Set(uint32_t unit) { w[unit >> 6] |= 1ull << (unit & 63); }
  void SetAll() { for (uint64_t& x : w) x = ~0ull; }
  bool Empty() const { return !(w[0] | w[1] | w[2] | w[3]); }
  bool Has(const ConstMask& o) const {  // all of o's units are in here
    return !((o.w[0] & ~w[0]) | (o.w[1] & ~w[1]) | (o.w[2] & ~w[2]) | (o.w[3] & ~w[3]));
  }
  ConstMask& operator|=(const ConstMask& o) {
    for (int i = 0; i < 4; i++) w[i] |= o.w[i];
    return *this;
  }
  // f(first unit, count) for each run of units; stops when f returns false.
  template <typename F>
  bool Runs(F f) const {
    for (uint32_t i = 0; i < 4; i++) {
      uint64_t x = w[i];
      while (x) {
        uint32_t at = uint32_t(__builtin_ctzll(x));
        uint64_t rest = ~(x >> at);
        uint32_t n = rest ? uint32_t(__builtin_ctzll(rest)) : 64;
        if (!f(i * 64 + at, n)) return false;
        if (at + n >= 64) break;
        x &= ~0ull << (at + n);
      }
    }
    return true;
  }
  uint32_t End() const {  // the last unit + 1
    for (uint32_t i = 4; i--;)
      if (w[i]) return i * 64 + 64 - uint32_t(__builtin_clzll(w[i]));
    return 0;
  }
  uint32_t Count() const {
    uint32_t n = 0;
    for (uint64_t x : w) n += uint32_t(__builtin_popcountll(x));
    return n;
  }
};

struct ConstBlock {
  uint32_t reg, dwords;  // registers
  uint32_t index;        // Metal buffer index, both stages (msl.h)
  uint32_t unitDwords;   // ConstMask's unit
};
inline constexpr ConstBlock kConstBlocks[3] = {
    {0x4000, 1024, 1, 4},                  // vertex float constants c0-255
    {0x4400, 1024, 4, 4},                  // pixel float constants c256-511
    {0x4800, 0x4928 - 0x4800, 5, 2},       // fetch, bool and loop constants
};

// The constants a shader reads, by block (filled in by the MSL generator,
// the only place that writes a constant read).
struct ConstUse {
  ConstMask block[3];
  void Float(uint32_t c) { block[c >> 8 & 1].Set(c & 255); }
  void AnyFloat() { block[0].SetAll(), block[1].SetAll(); }
  void Misc(uint32_t dword) { block[2].Set(dword / 2); }
  static ConstUse Everything() {
    ConstUse u;
    u.AnyFloat();
    for (uint32_t d = 0; d < kConstBlocks[2].dwords; d++) u.Misc(d);
    return u;
  }
  ConstUse& operator|=(const ConstUse& o) {
    for (int b = 0; b < 3; b++) block[b] |= o.block[b];
    return *this;
  }
};

// The latest copy of one block.
class ConstSnapshot {
 public:
  static constexpr uint32_t kNone = UINT32_MAX;
  uint32_t offset() const { return offset_; }
  // The copy's memory is gone (another arena, or the arena started over).
  void Drop() { offset_ = kNone; }

  // Whether the copy holds the current value of everything in `use`. `regs`:
  // the block's registers; `gen`: changes whenever any of them does.
  bool Holds(const ConstBlock& b, const ConstMask& use, const uint32_t* regs, uint64_t gen) {
    if (offset_ == kNone || !written_.Has(use)) return false;
    if (gen == gen_ && checked_.Has(use)) return true;
    const uint32_t u = b.unitDwords;
    if (!use.Runs([&](uint32_t at, uint32_t n) {
          return Same(&data_[at * u], &regs[at * u], n * u);
        }))
      return false;
    if (gen == gen_) checked_ |= use;
    else gen_ = gen, checked_ = use;
    return true;
  }

  // Writes a new copy of `use` at `dst`, `offset` into the arena. Returns the bytes written.
  uint32_t Write(const ConstBlock& b, const ConstMask& use, const uint32_t* regs, uint64_t gen, void* dst,
                 uint32_t offset) {
    const uint32_t u = b.unitDwords;
    uint32_t dwords = 0;
    uint32_t* to = data_ = static_cast<uint32_t*>(dst);
    use.Runs([&](uint32_t at, uint32_t n) {
      Copy(&to[at * u], &regs[at * u], n * u);
      dwords += n * u;
      return true;
    });
    offset_ = offset;
    gen_ = gen;
    written_ = checked_ = use;
    return dwords * 4;
  }

 private:
  // Runs are mostly a few constants (always an even number of dwords): a loop
  // here beats a call.
  static bool Same(const uint32_t* a, const uint32_t* b, uint32_t n) {
    if (n > 64) return memcmp(a, b, size_t(n) * 4) == 0;
    for (uint32_t i = 0; i < n; i += 2) {
      uint64_t x, y;
      memcpy(&x, a + i, 8);
      memcpy(&y, b + i, 8);
      if (x != y) return false;
    }
    return true;
  }
  static void Copy(uint32_t* to, const uint32_t* from, uint32_t n) {
    if (n > 64) {
      memcpy(to, from, size_t(n) * 4);
      return;
    }
    for (uint32_t i = 0; i < n; i += 2) memcpy(to + i, from + i, 8);
  }

  uint32_t offset_ = kNone;
  uint64_t gen_ = 0;        // the registers' generation `checked_` was found equal at
  ConstMask written_, checked_;
  uint32_t* data_ = nullptr;  // the copy itself (shared memory: the GPU only reads it)
};

}  // namespace gpu
