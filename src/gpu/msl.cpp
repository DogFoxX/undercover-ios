#include "msl.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <set>

#include "xenos.h"

namespace gpu {
namespace {

const char* kPrelude = R"MSL(#include <metal_stdlib>
using namespace metal;

// Shader constants come in three blocks, each uploaded only when the game
// changes it: vertex float constants c0-255, pixel float constants c256-511,
// and the fetch, bool and loop constants. k points at all three.
struct XeMisc {        // registers 4800-4927, as they lie:
  uint fetch[192];     // 4800-48BF
  uint unused[64];     // 48C0-48FF
  uint bools[8];       // 4900-4907
  uint loops[32];      // 4908-4927
};
struct XeK {
  constant float4* v;  // c[0..255]
  constant float4* p;  // c[256..511]
  constant XeMisc* m;
};
// c[j] for an index found at run time (relative addressing: may cross into the other block)
static inline float4 xe_c(thread const XeK& k, uint j) { return j < 256u ? k.v[j] : k.p[j - 256u]; }
struct XeSystem {
  float4 ndc_scale;
  float4 ndc_offset;
  uint flags;
  uint prim_mode;
  uint index_base;
  uint index_info;
  int index_offset;
  uint alpha_test;
  float alpha_ref;
  float point_size;
  float4 rt_size;
  float4 color_scale;
  uint mem_base;
  float res_scale;  // the pass's host pixels per guest pixel across (more with Aspect Ratio "fill")
  float res_scale_y;  // and down
  uint pad;
  uint2 tex_class;  // each texture's size class (msl.h, DrawnSize), 2 bits a slot: x vertex slots, y pixel slots
  uint2 pad2;
  float2 tex_scale[4];  // what each class is drawn at
};
// A texture's size in guest texels (resolves are drawn at a scale).
static inline float2 xe_tex_size(float2 host, uint slot, constant XeSystem& sys) {
  return host / sys.tex_scale[((slot < 16u ? sys.tex_class.x : sys.tex_class.y) >> ((slot & 15u) * 2u)) & 3u];
}

static inline uint xe_swap(uint v, uint e) {
  if (e == 1u) return ((v & 0x00FF00FFu) << 8) | ((v & 0xFF00FF00u) >> 8);
  if (e == 2u) return ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) | ((v >> 8) & 0xFF00u) | (v >> 24);
  if (e == 3u) return (v << 16) | (v >> 16);
  return v;
}
static inline uint xe_load(device const uint* mem, uint base, uint addr, uint e) {
  return xe_swap(mem[((addr & 0x1FFFFFFFu) - base) >> 2], e);
}
static inline float xe_half(uint h) { return float(as_type<half>(ushort(h))); }
static inline float xe_unorm(uint v, uint bits) { return float(v) / float((1u << bits) - 1u); }
static inline float xe_snorm(uint v, uint bits) {
  int s = int(v << (32u - bits)) >> (32u - bits);
  return max(float(s) / float((1u << (bits - 1u)) - 1u), -1.0f);
}
static inline float xe_sint(uint v, uint bits) { return float(int(v << (32u - bits)) >> (32u - bits)); }
// An operand of a multiply, where it may be infinite or not a number: 0 if the other one is 0 (Gen::Times).
static inline float xe_z(float a, float b) { return select(a, 0.0f, b == 0.0f); }
static inline float2 xe_z(float2 a, float2 b) { return select(a, float2(0.0f), b == float2(0.0f)); }
static inline float3 xe_z(float3 a, float3 b) { return select(a, float3(0.0f), b == float3(0.0f)); }
static inline float4 xe_z(float4 a, float4 b) { return select(a, float4(0.0f), b == float4(0.0f)); }
static inline bool xe_bool(thread const XeK& k, uint i) { return ((k.m->bools[i >> 5] >> (i & 31u)) & 1u) != 0u; }
)MSL";

std::string Fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string Fmt(const char* f, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, f);
  vsnprintf(buf, sizeof buf, f, ap);
  va_end(ap);
  return buf;
}

const char kComp[] = "xyzw";

// Float literal that is valid MSL ("1.0f", "0.5f", "1e-05f").
std::string Lit(double v) {
  char b[64];
  snprintf(b, sizeof b, "%.9g", v);
  std::string s = b;
  if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
  return s + "f";
}

class Gen {
 public:
  Gen(const Shader& s, bool pixel) : s_(s), pixel_(pixel) { Analyze(); }
  // The constants the program reads (MslShader::use), once Program() has run.
  const ConstUse& Use() const { return use_; }

  // Body: declarations + program. Exports go to variables x<N>.
  std::string Body() {
    std::string o;
    o += Fmt("  float4 r[%u];\n", regCount_);
    o += Fmt("  for (int i = 0; i < %u; i++) r[i] = float4(0.0f);\n", regCount_);
    for (uint32_t e : exports_) o += Fmt("  float4 x%u = float4(0.0f);\n", e);
    o += "  float ps = 0.0f;\n  bool p = false;\n  int a0 = 0;\n  int aL = 0;\n";
    o += "  uint vf_index = 0u;\n";
    o += "  (void)ps; (void)p; (void)a0; (void)aL; (void)vf_index;\n";
    return o;
  }

  std::string Program() {
    loops_ = hasFlow_ && !ForwardOnly();
    if (!loops_) return Once();
    // (parts may be run again or in another order: what a register may hold is looked for until nothing is added)
    std::string o;
    for (std::array<uint8_t, 65> before;;) {
      before = open_;
      o = Once();
      if (open_ == before) return o;
    }
  }
  std::string Once() {
    std::string o;
    SetValue(0, true, 15, nullptr);  // (each register starts with a value of its own)
    if (!hasFlow_) {
      for (const CfInstr& c : s_.cf) {
        if (!c.isExec()) continue;
        o += Exec(c, "  ");
        if (c.endsShader()) break;
      }
      return o;
    }
    if (ForwardOnly()) return Forward();
    o += "  int loop_count[4] = {0, 0, 0, 0};\n  int loop_al[4] = {0, 0, 0, 0};\n  int loop_step[4] = {0, 0, 0, 0};\n";
    o += "  int ld = 0;\n  uint call_stack[4] = {0u, 0u, 0u, 0u};\n  int cd = 0;\n";
    o += "  uint pc = 0u;\n  bool done = false;\n";
    o += "  for (uint guard = 0u; guard < 4096u && !done; guard++) {\n    switch (pc) {\n";
    for (size_t i = 0; i < s_.cf.size(); i++) {
      const CfInstr& c = s_.cf[i];
      o += Fmt("      case %zuu: {\n", i);
      std::string ind = "        ";
      switch (c.op()) {
        case CfOp::kLoopStart:
          use_.Misc(264 + c.loopId());
          o += ind + Fmt("{ uint lc = k.m->loops[%u]; int cnt = int(lc & 0xFFu);\n", c.loopId());
          o += ind + "  if (ld < 4) { loop_count[ld] = cnt; loop_al[ld] = aL; loop_step[ld] = int(char((lc >> 16) & 0xFFu)); ld++; }\n";
          o += ind + "  aL = int((lc >> 8) & 0xFFu);\n";
          o += ind + Fmt("  if (cnt == 0) { if (ld > 0) { ld--; aL = loop_al[ld]; } pc = %uu; break; } }\n", c.target());
          break;
        case CfOp::kLoopEnd:
          o += ind + "if (ld > 0) { int li = ld - 1; loop_count[li]--; aL += loop_step[li];\n";
          o += ind + Fmt("  bool brk = %s;\n", c.loopPredicatedBreak() ? (c.condition() ? "p" : "!p") : "false");
          o += ind + Fmt("  if (loop_count[li] > 0 && !brk) { pc = %uu; break; }\n", c.target());
          o += ind + "  aL = loop_al[li]; ld--; }\n";
          break;
        case CfOp::kCondCall:
        case CfOp::kCondJmp: {
          std::string cond = JumpIf(c, true);
          if (c.op() == CfOp::kCondCall)
            o += ind + Fmt("if (%s) { if (cd < 4) { call_stack[cd] = %zuu; cd++; } pc = %uu; break; }\n", cond.c_str(),
                           i + 1, c.target());
          else
            o += ind + Fmt("if (%s) { pc = %uu; break; }\n", cond.c_str(), c.target());
          break;
        }
        case CfOp::kReturn:
          o += ind + "if (cd == 0) { done = true; break; }\n";
          o += ind + "cd--; pc = call_stack[cd]; break;\n";
          break;
        default:
          if (c.isExec()) {
            o += Exec(c, ind);
            if (c.endsShader()) o += ind + "done = true; break;\n";
          }
          break;
      }
      o += "      }\n";  // fall through to the next case
    }
    o += "      default: done = true; break;\n    }\n  }\n";
    return o;
  }

  // Whether a jump or call is taken (`taken`), or isn't.
  std::string JumpIf(const CfInstr& c, bool taken) const {
    if (c.isUnconditional()) return taken ? "true" : "false";
    const bool on = (c.condition() != 0) == taken;
    if (c.isPredicatedJump()) return on ? "p" : "!p";
    return Fmt("%sxe_bool(k, %uu)", on ? "" : "!", Bool(c.boolAddress()));
  }

  // A program whose only flow is jumps ahead, each over a part of its own (within the part of any jump
  // around it), before the exec that ends it. All of the game's shaders seen with jumps are so.
  bool ForwardOnly() const {
    size_t end = 0;
    while (end < s_.cf.size() && !(s_.cf[end].isExec() && s_.cf[end].endsShader())) end++;
    if (end == s_.cf.size()) return false;
    std::vector<size_t> open;  // where the parts being skipped end
    for (size_t i = 0; i <= end; i++) {
      while (!open.empty() && open.back() == i) open.pop_back();
      const CfInstr& c = s_.cf[i];
      const CfOp op = c.op();
      if (op == CfOp::kLoopStart || op == CfOp::kLoopEnd || op == CfOp::kCondCall || op == CfOp::kReturn) return false;
      if (op != CfOp::kCondJmp) continue;
      if (c.target() <= i || c.target() > end || (!open.empty() && c.target() > open.back())) return false;
      open.push_back(c.target());
    }
    return open.empty();
  }
  // It as plain ifs: a loop around a switch (Program) is the same to look at, but more work for the GPU.
  std::string Forward() {
    std::string o;
    std::vector<size_t> open;
    std::vector<Values> before;
    for (size_t i = 0; i < s_.cf.size(); i++) {
      while (!open.empty() && open.back() == i) {
        open.pop_back();
        maybe_--;
        Unsure(before.back());
        before.pop_back();
        o += std::string(2 + 2 * open.size(), ' ') + "}\n";
      }
      const std::string ind(2 + 2 * open.size(), ' ');
      const CfInstr& c = s_.cf[i];
      if (c.op() == CfOp::kCondJmp) {
        o += ind + "if (" + JumpIf(c, false) + ") {\n";
        open.push_back(c.target());
        before.push_back(value_);
        maybe_++;
      } else if (c.isExec()) {
        o += Exec(c, ind);
        if (c.endsShader()) break;
      }
    }
    return o;
  }

  std::vector<MslTexture> textures;
  std::set<uint32_t> exports_;
  uint32_t regCount_ = 1;
  bool hasFlow_ = false;
  bool usesKill_ = false;
  uint32_t weighed_ = 0;  // textures the shader filters itself (FetchInstr::isWeights)

  std::string SamplerIndex(uint32_t fetch, uint32_t dim) {
    for (size_t i = 0; i < textures.size(); i++)
      if (textures[i].fetchIndex == fetch) return std::to_string(i);
    textures.push_back({fetch, dim});
    return std::to_string(textures.size() - 1);
  }

 private:
  void Analyze() {
    bool rel = false;
    uint32_t maxReg = 0;
    for (const CfInstr& c : s_.cf) {
      CfOp op = c.op();
      if (op == CfOp::kLoopStart || op == CfOp::kLoopEnd || op == CfOp::kCondCall || op == CfOp::kCondJmp ||
          op == CfOp::kReturn)
        hasFlow_ = true;
      if (!c.isExec()) continue;
      for (uint32_t i = 0; i < c.count(); i++) {
        uint32_t slot = c.address() + i;
        if (slot * 3 + 2 >= s_.dwords.size()) break;
        if ((c.sequence() >> (2 * i)) & 1) {
          const FetchInstr& f = s_.Fetch(slot);
          maxReg = std::max({maxReg, f.dstReg(), f.srcReg()});
          rel |= f.srcRegRel() || f.dstRegRel();
          if (f.isTexture()) SamplerIndex(f.tfConstIndex(), f.tfDimension());
          if (f.isWeights()) weighed_ |= 1u << f.tfConstIndex();
        } else {
          const AluInstr& a = s_.Alu(slot);
          for (int k = 1; k <= 3; k++)
            if (a.srcIsTemp(k)) {
              maxReg = std::max(maxReg, a.srcReg(k) & 0x3F);
              rel |= (a.srcReg(k) & 0x40) != 0;
            }
          if (a.isExport()) {
            exports_.insert(a.vectorDest() & 63);
          } else {
            maxReg = std::max({maxReg, a.vectorDest(), a.scalarDest()});
            rel |= a.vectorDestRel() || a.scalarDestRel();
          }
          uint32_t sop = a.scalarOp();
          if (sop >= 42 && sop <= 47) maxReg = std::max(maxReg, 63u);  // const/temp ops address r0..r63
          uint32_t vop = a.vectorOp();
          if ((vop >= 24 && vop <= 27) || (sop >= 35 && sop <= 39)) usesKill_ = true;
        }
      }
    }
    regCount_ = rel ? 64 : std::min(64u, maxReg + 1);
    if (pixel_) regCount_ = std::max(regCount_, 16u);  // interpolators land in r0..r15
  }

  // ---- Zero times anything is zero on the 360's GPU, also times infinity or what is not a number; Metal gives
  // "not a number", which is drawn black. The game counts on it: it normalizes vectors that are zero (a mesh
  // without tangents: rsq(0) = infinity, times 0). So a multiply's operand that may be infinite is made 0 where
  // the other one is (xe_z). To keep that off the many that can't be, open_ follows which components of which
  // registers may hold such a value: from the operations that make one of an ordinary number (Scalar), on through
  // all that is worked out of them. Constants, vertices, textures and interpolators are taken as ordinary.
  std::array<uint8_t, 65> open_{};  // a bit a component; [64]: ps
  int maybe_ = 0;                   // in a part that may not run: a write adds to what was there

  uint32_t OpenTemp(uint32_t idx, bool rel) const {
    if (!rel) return open_[idx & 63];
    uint32_t m = 0;
    for (int i = 0; i < 64; i++) m |= open_[i];
    return m;
  }
  uint32_t OpenOperand(const AluInstr& a, int i) const {
    if (!a.srcIsTemp(i)) return 0;
    const uint32_t m = OpenTemp(a.srcReg(i) & 0x3F, a.srcReg(i) & 0x40), swz = a.swizzle(i);
    uint32_t o = 0;
    for (int k = 0; k < 4; k++) o |= (m >> (((swz >> (2 * k)) + k) & 3) & 1) << k;
    return o;
  }
  void SetOpen(uint32_t idx, bool rel, uint32_t mask, uint32_t open) {
    for (uint32_t i = rel ? 0 : idx & 63; i <= (rel ? 63 : idx & 63); i++) {
      if (!maybe_ && !loops_ && !rel) open_[i] &= uint8_t(~mask);
      open_[i] |= uint8_t(mask & open);
    }
  }
  // Which value a register's component holds, for the one case that would otherwise put xe_z nearly everywhere:
  // a vector normalized, v * rsq(dot(v, v)), is ordinary again (rsq(0) times 0 is 0), and so is x * rcp(x). True
  // but for a v so short that its square is lost (under 1e-19), which no interpolated vector or texel is.
  struct Value {
    uint32_t id = 0;  // 0: not known
    enum : uint8_t { kAny, kSum, kInverse, kRoot } kind = kAny;
    uint32_t of[8] = {};  // kSum: what is added up, a value or its square; kInverse: 1 / such a sum, or 1 / its
                          // root; kRoot: the root of of[0]
    bool Has(uint32_t v) const { return v && std::find(of, of + 8, v) != of + 8; }
    bool Undoes(const Value& v) const {
      return kind == kInverse && (Has(v.id) || (v.kind == kRoot && Has(v.of[0])));
    }
    void Add(uint32_t v) {
      if (uint32_t* free = std::find(of, of + 8, 0u); free != of + 8 && !Has(v)) *free = v;
    }
    void Add(const Value& v) {
      if (v.kind == kSum)
        for (uint32_t i : v.of) if (i) Add(i);
      Add(v.id);
    }
  };
  std::array<std::array<Value, 4>, 65> value_;  // [64][0]: ps
  uint32_t lastId_ = 0;
  bool loops_ = false;  // parts may run again (Program): none of this is kept then

  Value OperandValue(const AluInstr& a, int i, int k) const {
    if (!a.srcIsTemp(i) || (a.srcReg(i) & 0x40)) return {};
    return value_[a.srcReg(i) & 0x3F][((a.swizzle(i) >> (2 * k)) + k) & 3];
  }
  bool OperandAbs(const AluInstr& a, int i) const { return a.srcIsTemp(i) ? a.srcReg(i) & 0x80 : a.absConstants(); }
  void SetValue(uint32_t idx, bool rel, uint32_t mask, const Value* v) {
    for (uint32_t i = rel ? 0 : idx; i <= (rel ? 63 : idx); i++)
      for (int k = 0; k < 4; k++)
        if (mask >> k & 1) {
          value_[i][k] = v && !rel ? v[k] : Value{};
          if (!value_[i][k].id) value_[i][k].id = ++lastId_;
        }
  }
  // At the end of a part that may not have run: what it wrote may be that, or what was there before.
  using Values = std::array<std::array<Value, 4>, 65>;
  void Unsure(const Values& before) {
    for (size_t i = 0; i < value_.size(); i++)
      for (int k = 0; k < 4; k++)
        if (value_[i][k].id != before[i][k].id) value_[i][k] = Value{++lastId_};
  }
  // The operands of a multiply, x and y, with that rule.
  static std::string Zeroed(const std::string& x, const std::string& y, bool open) {
    return open ? "xe_z(" + x + ", " + y + ")" : x;
  }
  static std::string Times(const std::string& x, const std::string& y, bool openX, bool openY) {
    return Zeroed(x, y, openX) + " * " + Zeroed(y, x, openY);
  }
  static uint32_t All(uint32_t m) { return m ? 15 : 0; }
  // Which components of a vector operation's result may be infinite or not a number, by its operands'.
  static uint32_t VectorOpen(uint32_t op, uint32_t n1, uint32_t n2, uint32_t n3) {
    switch (op) {
      case 0: case 1: case 2: case 3: case 29: return n1 | n2;
      case 8: case 9: case 10: return n1;
      case 11: return n1 | n2 | n3;
      case 12: case 13: case 14: return n2 | n3;
      case 15: case 18: return All(n1 | n2);
      case 16: return All((n1 | n2) & 7);
      case 17: return All(((n1 | n2) & 3) | (n3 & 1));
      case 19: return All(n1);
      case 20: case 21: case 22: case 23: return All(n1 & 1);
      case 28: return ((n1 | n2) & 2) | (n1 & 4) | (n2 & 8);
      default: return 0;  // comparisons, kills
    }
  }
  // The same for a scalar one, of A, B and ps. log, rcp and rsq (uncapped) give one by themselves, sqrt of
  // something negative too; exp is kept under infinity where it is made.
  static bool ScalarOpen(uint32_t op, bool A, bool B, bool ps, bool positive) {
    switch (op) {
      case 16: case 19: case 22: return true;
      case 21: case 40: return A || !positive;
      case 14: return A;
      case 0: case 2: case 5: case 6: case 23: case 24: case 25: return A || B;
      case 1: case 3: case 4: case 26: return A || ps;
      case 11: case 12: case 13: case 15: case 17: case 18: case 20: case 31: case 32: case 34: case 48: case 49: return A;
      case 50: return ps;
      default: return false;  // comparisons, kills
    }
  }

  std::string Temp(uint32_t idx, bool rel) const {
    if (rel) return Fmt("r[(%u + aL) & 63]", idx);
    if (idx >= regCount_) return "r[" + std::to_string(regCount_ - 1) + "]";  // out of range (should not happen)
    return Fmt("r[%u]", idx);
  }

  std::string Const(uint32_t idx, const char* rel) const {
    uint32_t base = pixel_ ? 256 : 0;
    if (rel) {
      use_.AnyFloat();
      return Fmt("xe_c(k, (%u + %s) & 511)", idx + base, rel);
    }
    uint32_t j = (idx + base) & 511;
    use_.Float(j);
    return j < 256 ? Fmt("k.v[%u]", j) : Fmt("k.p[%u]", j - 256);
  }

  std::string Operand(const AluInstr& a, int i) const {
    uint32_t reg = a.srcReg(i);
    std::string v;
    bool abs;
    if (a.srcIsTemp(i)) {
      v = Temp(reg & 0x3F, reg & 0x40);
      abs = reg & 0x80;
    } else {
      bool rel = a.constSlot(i) == 0 ? a.const0RelAbs() : a.const1RelAbs();
      v = Const(reg, rel ? (a.constAddrRegRel() ? "a0" : "aL") : nullptr);
      abs = a.absConstants();
    }
    uint32_t swz = a.swizzle(i);
    std::string sw = ".";
    for (int k = 0; k < 4; k++) sw += kComp[((swz >> (2 * k)) + k) & 3];
    if (sw != ".xyzw") v += sw;
    if (abs) v = "abs(" + v + ")";
    if (a.negate(i)) v = "-" + v;
    return v;
  }

  static int VectorOperands(uint32_t op) {
    switch (op) {
      case 8: case 9: case 10: case 19: return 1;
      case 11: case 12: case 13: case 14: case 17: return 3;
      default: return 2;
    }
  }
  static bool ScalarUsesSrc3(uint32_t op) { return !(op == 33 || op == 50 || (op >= 42 && op <= 47)); }

  std::string Alu(const AluInstr& a, const std::string& ind) {
    std::string o;
    uint32_t vop = a.vectorOp(), sop = a.scalarOp();
    uint32_t vm = a.vectorMask(), sm = a.scalarMask();
    std::string in = ind;
    if (a.isPredicated()) {
      o += ind + (a.predCondition() ? "if (p) {\n" : "if (!p) {\n");
      in += "  ";
    }
    o += in + "{\n";
    maybe_ += a.isPredicated();
    std::string b = in + "  ";
    int nv = VectorOperands(vop);
    bool needVector = vm || a.isExport() || (vop >= 20 && vop <= 27) || vop == 29;
    if (needVector) {
      for (int i = 1; i <= nv; i++) o += b + Fmt("float4 s%d = %s;\n", i, Operand(a, i).c_str());
    }
    bool scalarValid = sop <= 50 && sop != 41;
    if (scalarValid && ScalarUsesSrc3(sop)) o += b + Fmt("float4 t3 = %s;\n", Operand(a, 3).c_str());
    o += b + "bool np = p;\n" + b + "int na0 = a0;\n";
    // ---- vector
    uint32_t n1 = OpenOperand(a, 1), n2 = nv > 1 ? OpenOperand(a, 2) : 0, n3 = OpenOperand(a, 3);
    uint32_t vopen = 0;
    Value vvalue[4], svalue;
    if (needVector) {
      vopen = VectorOpen(vop, n1, n2, n3);
      const bool alike = nv > 1 && a.negate(1) == a.negate(2) && OperandAbs(a, 1) == OperandAbs(a, 2);
      Value x[4], y[4], sum;
      bool same = alike;  // the operands of a dot product
      const int nd = vop == 15 ? 4 : vop == 16 ? 3 : vop == 17 ? 2 : 0;
      for (int k = 0; k < 4; k++) {
        x[k] = OperandValue(a, 1, k);
        if (nv > 1) y[k] = OperandValue(a, 2, k);
        if (k < nd) same &= x[k].id && x[k].id == y[k].id;
      }
      for (int k = 0; k < 4; k++) {
        const bool square = alike && x[k].id && x[k].id == y[k].id;
        Value& v = vvalue[k];
        if ((vop == 2 || vop == 3) && square) v = x[k];  // a move
        if (vop == 0) {
          if (!a.negate(1)) v.Add(x[k]);
          if (!a.negate(2)) v.Add(y[k]);
        }
        if ((vop == 1 || vop == 11) && square) v.Add(x[k].id);
        if (vop == 11 && !a.negate(3)) v.Add(OperandValue(a, 3, k));
        if (k < nd && same) sum.Add(x[k].id);
        if (vop == 1 || vop == 11)
          if ((x[k].Undoes(y[k]) && !(n2 >> k & 1)) || (y[k].Undoes(x[k]) && !(n1 >> k & 1)))
            if (vop == 1 || !(n3 >> k & 1)) vopen &= ~(1u << k);
      }
      if (vop == 17 && !a.negate(3)) sum.Add(OperandValue(a, 3, 0));
      if (nd) for (Value& v : vvalue) v = sum;
      for (Value& v : vvalue)
        if (!v.id && v.of[0]) v.id = ++lastId_, v.kind = Value::kSum;
      if (a.vectorClamp()) {
        vopen = 0;
        for (Value& v : vvalue) v = {};
      }
      std::string v;
      switch (vop) {
        case 0: v = "s1 + s2"; break;
        case 1: v = Times("s1", "s2", n1 & vm, n2 & vm); break;
        case 2: v = "select(s2, s1, s1 >= s2)"; break;
        case 3: v = "select(s2, s1, s1 < s2)"; break;
        case 4: v = "select(float4(0.0f), float4(1.0f), s1 == s2)"; break;
        case 5: v = "select(float4(0.0f), float4(1.0f), s1 > s2)"; break;
        case 6: v = "select(float4(0.0f), float4(1.0f), s1 >= s2)"; break;
        case 7: v = "select(float4(0.0f), float4(1.0f), s1 != s2)"; break;
        case 8: v = "s1 - floor(s1)"; break;
        case 9: v = "trunc(s1)"; break;
        case 10: v = "floor(s1)"; break;
        case 11: v = "fma(" + Zeroed("s1", "s2", n1 & vm) + ", " + Zeroed("s2", "s1", n2 & vm) + ", s3)"; break;
        case 12: v = "select(s3, s2, s1 == 0.0f)"; break;
        case 13: v = "select(s3, s2, s1 >= 0.0f)"; break;
        case 14: v = "select(s3, s2, s1 > 0.0f)"; break;
        case 15: v = "float4(dot(" + Zeroed("s1", "s2", n1) + ", " + Zeroed("s2", "s1", n2) + "))"; break;
        case 16: v = "float4(dot(" + Zeroed("s1.xyz", "s2.xyz", n1 & 7) + ", " + Zeroed("s2.xyz", "s1.xyz", n2 & 7) + "))"; break;
        case 17: v = "float4(" + Times("s1.x", "s2.x", n1 & 1, n2 & 1) + " + " + Times("s1.y", "s2.y", n1 & 2, n2 & 2) + " + s3.x)"; break;
        case 18:
          o += b + "float4 v;\n" + b + "{ float cx = s2.y, cy = s2.x, cz = s1.x;\n";
          o += b + "  if (abs(cz) >= abs(cx) && abs(cz) >= abs(cy)) v = float4(-cy, cz < 0.0f ? -cx : cx, 2.0f * cz, cz < 0.0f ? 5.0f : 4.0f);\n";
          o += b + "  else if (abs(cy) >= abs(cx)) v = float4(cy < 0.0f ? -cz : cz, cx, 2.0f * cy, cy < 0.0f ? 3.0f : 2.0f);\n";
          o += b + "  else v = float4(-cy, cx < 0.0f ? cz : -cz, 2.0f * cx, cx < 0.0f ? 1.0f : 0.0f); }\n";
          break;
        case 19: v = "float4(max(max(s1.x, s1.y), max(s1.z, s1.w)))"; break;
        case 20: case 21: case 22: case 23: {
          const char* cmp[] = {"== 0.0f", "!= 0.0f", "> 0.0f", ">= 0.0f"};
          const char* c = cmp[vop - 20];
          o += b + Fmt("np = (s1.w == 0.0f && s2.w %s);\n", c);
          v = Fmt("float4((s1.x == 0.0f && s2.x %s) ? 0.0f : s1.x + 1.0f)", c);
          break;
        }
        case 24: case 25: case 26: case 27: {
          const char* cmp[] = {"==", ">", ">=", "!="};
          o += b + Fmt("bool vk = any(s1 %s s2);\n", cmp[vop - 24]);
          if (pixel_) o += b + "if (vk) discard_fragment();\n";
          v = "float4(vk ? 1.0f : 0.0f)";
          break;
        }
        case 28: v = "float4(1.0f, " + Times("s1.y", "s2.y", n1 & 2, n2 & 2) + ", s1.z, s2.w)"; break;
        case 29:
          o += b + "na0 = int(clamp(floor(s1.w + 0.5f), -256.0f, 255.0f));\n";
          v = "select(s2, s1, s1 >= s2)";
          break;
        default: v = "float4(0.0f)"; break;
      }
      if (!v.empty()) o += b + "float4 v = " + v + ";\n";
      if (a.vectorClamp()) o += b + "v = saturate(v);\n";
    }
    // ---- scalar: a = t3.w (W slot), b = t3.x (X slot)
    bool sopen = false;
    if (scalarValid) {
      const bool nA = n3 & 8, nB = n3 & 1, nps = open_[64] & 1;
      sopen = ScalarOpen(sop, nA, nB, nps, OperandAbs(a, 3) && !a.negate(3));
      const Value vA = OperandValue(a, 3, 3), vB = OperandValue(a, 3, 0), vps = value_[64][0];
      if (sop == 50) svalue = vps;
      if ((sop == 5 || sop == 6) && vA.id && vA.id == vB.id) svalue = vA;
      if (sop == 0 || sop == 1) {
        if (!a.negate(3)) svalue.Add(vA), svalue.Add(sop == 0 ? vB : Value{});
        if (sop == 1) svalue.Add(vps);
      }
      if (sop == 2 && vA.id == vB.id) svalue.Add(vA.id);
      if (!svalue.id && svalue.of[0]) svalue.id = ++lastId_, svalue.kind = Value::kSum;
      if (((sop == 19 || sop == 22) && vA.id && !nA) || (sop == 40 && vA.id)) {
        svalue = {++lastId_, sop == 40 ? Value::kRoot : Value::kInverse};
        if (sop == 22) svalue.Add(vA);
        else svalue.Add(vA.id);
      }
      if (sop == 2 && ((vA.Undoes(vB) && !nB) || (vB.Undoes(vA) && !nA))) sopen = false;
      if (sop == 3 && ((vA.Undoes(vps) && !nps) || (vps.Undoes(vA) && !nA))) sopen = false;
      std::string s;
      const char* A = "t3.w";
      const char* B = "t3.x";
      switch (sop) {
        case 0: s = Fmt("%s + %s", A, B); break;
        case 1: s = Fmt("%s + ps", A); break;
        case 2: s = Times(A, B, nA, nB); break;
        case 3: s = Times(A, "ps", nA, nps); break;
        case 4: s = Fmt("(ps == -FLT_MAX || !isfinite(ps) || !isfinite(%s) || %s <= 0.0f) ? -FLT_MAX : %s", B, B, Times(A, "ps", nA, false).c_str()); break;
        case 5: s = Fmt("%s >= %s ? %s : %s", A, B, A, B); break;
        case 6: s = Fmt("%s < %s ? %s : %s", A, B, A, B); break;
        case 7: s = Fmt("%s == 0.0f ? 1.0f : 0.0f", A); break;
        case 8: s = Fmt("%s > 0.0f ? 1.0f : 0.0f", A); break;
        case 9: s = Fmt("%s >= 0.0f ? 1.0f : 0.0f", A); break;
        case 10: s = Fmt("%s != 0.0f ? 1.0f : 0.0f", A); break;
        case 11: s = Fmt("%s - floor(%s)", A, A); break;
        case 12: s = Fmt("trunc(%s)", A); break;
        case 13: s = Fmt("floor(%s)", A); break;
        case 14: s = Fmt("min(exp2(%s), FLT_MAX)", A); break;
        case 15: s = Fmt("%s == 1.0f ? 0.0f : max(log2(%s), -FLT_MAX)", A, A); break;
        case 16: s = Fmt("%s == 1.0f ? 0.0f : log2(%s)", A, A); break;
        case 17: s = Fmt("%s == 1.0f ? 1.0f : clamp(1.0f / %s, -FLT_MAX, FLT_MAX)", A, A); break;
        case 18: s = Fmt("%s == 1.0f ? 1.0f : (isinf(1.0f / %s) ? copysign(0.0f, %s) : 1.0f / %s)", A, A, A, A); break;
        case 19: s = Fmt("%s == 1.0f ? 1.0f : 1.0f / %s", A, A); break;
        case 20: s = Fmt("%s == 1.0f ? 1.0f : clamp(rsqrt(%s), -FLT_MAX, FLT_MAX)", A, A); break;
        case 21: s = Fmt("%s == 1.0f ? 1.0f : (isinf(rsqrt(%s)) ? 0.0f : rsqrt(%s))", A, A, A); break;
        case 22: s = Fmt("%s == 1.0f ? 1.0f : rsqrt(%s)", A, A); break;
        case 23: case 24:
          o += b + Fmt("na0 = int(clamp(floor(%s%s), -256.0f, 255.0f));\n", A, sop == 23 ? " + 0.5f" : "");
          s = Fmt("%s >= %s ? %s : %s", A, B, A, B);
          break;
        case 25: s = Fmt("%s - %s", A, B); break;
        case 26: s = Fmt("%s - ps", A); break;
        case 27: o += b + Fmt("np = %s == 0.0f;\n", A); s = "np ? 0.0f : 1.0f"; break;
        case 28: o += b + Fmt("np = %s != 0.0f;\n", A); s = "np ? 0.0f : 1.0f"; break;
        case 29: o += b + Fmt("np = %s > 0.0f;\n", A); s = "np ? 0.0f : 1.0f"; break;
        case 30: o += b + Fmt("np = %s >= 0.0f;\n", A); s = "np ? 0.0f : 1.0f"; break;
        case 31:
          o += b + Fmt("np = %s == 1.0f;\n", A);
          s = Fmt("np ? 0.0f : (%s == 0.0f ? 1.0f : %s)", A, A);
          break;
        case 32:
          o += b + Fmt("np = %s - 1.0f <= 0.0f;\n", A);
          s = Fmt("np ? 0.0f : %s - 1.0f", A);
          break;
        case 33: o += b + "np = false;\n"; s = "FLT_MAX"; break;
        case 34:
          o += b + Fmt("np = %s == 0.0f;\n", A);
          s = Fmt("np ? 0.0f : %s", A);
          break;
        case 35: case 36: case 37: case 38: case 39: {
          const char* cmp[] = {"== 0.0f", "> 0.0f", ">= 0.0f", "!= 0.0f", "== 1.0f"};
          o += b + Fmt("bool sk = %s %s;\n", A, cmp[sop - 35]);
          if (pixel_) o += b + "if (sk) discard_fragment();\n";
          s = "sk ? 1.0f : 0.0f";
          break;
        }
        case 40: s = Fmt("sqrt(%s)", A); break;
        case 42: case 43: case 44: case 45: case 46: case 47: {
          uint32_t t = (sop & 1) | (uint32_t(a.srcIsTemp(3)) << 1) | (a.swizzle(3) & 0x3C);
          std::string cv = Const(a.srcReg(3), nullptr) + "." + kComp[((a.swizzle(3) >> 6) + 3) & 3];
          std::string tv = Temp(t, false) + "." + kComp[a.swizzle(3) & 3];
          if (a.absConstants()) { cv = "abs(" + cv + ")"; tv = "abs(" + tv + ")"; }
          if (a.negate(3)) { cv = "-" + cv; tv = "-" + tv; }
          const char* op = sop <= 43 ? "*" : sop <= 45 ? "+" : "-";
          const bool nt = OpenTemp(t, false) >> (a.swizzle(3) & 3) & 1;  // (the constant isn't)
          sopen = nt;
          s = cv + " " + op + " " + (sop <= 43 ? Zeroed(tv, cv, nt) : tv);
          break;
        }
        case 48: s = Fmt("sin(%s)", A); break;
        case 49: s = Fmt("cos(%s)", A); break;
        case 50: s = "ps"; break;
        default: break;
      }
      o += b + "float s = " + s + ";\n";
      if (a.scalarClamp()) o += b + "s = saturate(s);\n";
      if (a.scalarClamp()) sopen = false, svalue = {};
    }
    // ---- writes
    if (a.isExport()) {
      uint32_t d = a.vectorDest() & 63;
      for (int k = 0; k < 4; k++) {
        bool bv = (vm >> k) & 1, bs = (sm >> k) & 1;
        std::string dst = Fmt("x%u.%c", d, kComp[k]);
        if (bv && bs) o += b + dst + " = 1.0f;\n";
        else if (bv) o += b + dst + Fmt(" = v.%c;\n", kComp[k]);
        else if (bs && scalarValid) o += b + dst + " = s;\n";
        else if (a.scalarDestRel()) o += b + dst + " = 0.0f;\n";
      }
    } else {
      if (vm && needVector) {
        std::string m;
        for (int k = 0; k < 4; k++)
          if ((vm >> k) & 1) m += kComp[k];
        o += b + Temp(a.vectorDest(), a.vectorDestRel()) + "." + m + " = v." + m + ";\n";
      }
      if (sm && scalarValid) {
        std::string m;
        for (int k = 0; k < 4; k++)
          if ((sm >> k) & 1) m += kComp[k];
        o += b + Temp(a.scalarDest(), a.scalarDestRel()) + "." + m + " = s;\n";
      }
    }
    if (scalarValid) o += b + "ps = s;\n";
    const bool keep = !loops_ && !a.isPredicated();
    if (!a.isExport()) {
      if (vm && needVector) {
        SetOpen(a.vectorDest(), a.vectorDestRel(), vm, vopen);
        SetValue(a.vectorDest(), a.vectorDestRel(), vm, keep ? vvalue : nullptr);
      }
      if (sm && scalarValid) {
        const Value v[4] = {svalue, svalue, svalue, svalue};
        SetOpen(a.scalarDest(), a.scalarDestRel(), sm, sopen ? 15 : 0);
        SetValue(a.scalarDest(), a.scalarDestRel(), sm, keep ? v : nullptr);
      }
    }
    if (scalarValid) SetValue(64, false, 1, keep ? &svalue : nullptr);
    if (scalarValid) open_[64] = (maybe_ || loops_) && open_[64] ? 1 : sopen;
    maybe_ -= a.isPredicated();
    o += b + "p = np;\n" + b + "a0 = na0;\n";
    o += in + "}\n";
    if (a.isPredicated()) o += ind + "}\n";
    return o;
  }

  std::string VertexFetch(const FetchInstr& f, const std::string& in) {
    std::string o;
    if (!f.vfMini()) {
      const char* rnd = f.vfIndexRounded() ? " + 0.5f" : "";
      o += in + Fmt("vf_index = uint(int(floor(%s.%c%s)));\n", Temp(f.srcReg(), f.srcRegRel()).c_str(),
                    kComp[f.vfSrcSwizzle()], rnd);
      lastStride_ = f.vfStride();
      lastConst_ = f.vfConstIndex();
    }
    uint32_t ci = lastConst_;
    use_.Misc(ci * 2);
    o += in + "{\n";
    std::string b = in + "  ";
    o += b + Fmt("uint fa = k.m->fetch[%u] & 0xFFFFFFFCu, fe = k.m->fetch[%u] & 3u;\n", ci * 2, ci * 2 + 1);
    o += b + Fmt("uint addr = fa + (vf_index * %uu + %uu) * 4u;\n", lastStride_, uint32_t(f.vfOffset()));
    o += b + "float4 f = float4(0.0f, 0.0f, 0.0f, 1.0f);\n";
    bool sgn = f.vfSigned(), integer = f.vfInteger();
    auto N = [&](const std::string& raw, int bits) {
      if (integer) return sgn ? Fmt("xe_sint(%s, %du)", raw.c_str(), bits) : Fmt("float(%s)", raw.c_str());
      return sgn ? Fmt("xe_snorm(%s, %du)", raw.c_str(), bits) : Fmt("xe_unorm(%s, %du)", raw.c_str(), bits);
    };
    auto W = [&](int i) { return Fmt("xe_load(mem, sys.mem_base, addr + %du, fe)", i * 4); };
    switch (f.vfFormat()) {
      case kVtx_8_8_8_8:
        o += b + "{ uint w = " + W(0) + ";\n";
        for (int k = 0; k < 4; k++) o += b + Fmt("  f.%c = %s;\n", kComp[k], N(Fmt("((w >> %du) & 0xFFu)", 8 * k), 8).c_str());
        o += b + "}\n";
        break;
      case kVtx_2_10_10_10:
        o += b + "{ uint w = " + W(0) + ";\n";
        for (int k = 0; k < 3; k++) o += b + Fmt("  f.%c = %s;\n", kComp[k], N(Fmt("((w >> %du) & 0x3FFu)", 10 * k), 10).c_str());
        o += b + "  f.w = " + N("(w >> 30u)", 2) + ";\n" + b + "}\n";
        break;
      case kVtx_10_11_11:
        o += b + "{ uint w = " + W(0) + ";\n";
        o += b + "  f.x = " + N("(w & 0x7FFu)", 11) + ";\n" + b + "  f.y = " + N("((w >> 11u) & 0x7FFu)", 11) + ";\n";
        o += b + "  f.z = " + N("(w >> 22u)", 10) + ";\n" + b + "}\n";
        break;
      case kVtx_11_11_10:
        o += b + "{ uint w = " + W(0) + ";\n";
        o += b + "  f.x = " + N("(w & 0x3FFu)", 10) + ";\n" + b + "  f.y = " + N("((w >> 10u) & 0x7FFu)", 11) + ";\n";
        o += b + "  f.z = " + N("(w >> 21u)", 11) + ";\n" + b + "}\n";
        break;
      case kVtx_16_16:
        o += b + "{ uint w = " + W(0) + ";\n";
        o += b + "  f.x = " + N("(w & 0xFFFFu)", 16) + ";\n" + b + "  f.y = " + N("(w >> 16u)", 16) + ";\n" + b + "}\n";
        break;
      case kVtx_16_16_16_16:
        o += b + "{ uint w0 = " + W(0) + ", w1 = " + W(1) + ";\n";
        o += b + "  f.x = " + N("(w0 & 0xFFFFu)", 16) + ";\n" + b + "  f.y = " + N("(w0 >> 16u)", 16) + ";\n";
        o += b + "  f.z = " + N("(w1 & 0xFFFFu)", 16) + ";\n" + b + "  f.w = " + N("(w1 >> 16u)", 16) + ";\n" + b + "}\n";
        break;
      case kVtx_16_16_FLOAT:
        o += b + "{ uint w = " + W(0) + "; f.x = xe_half(w & 0xFFFFu); f.y = xe_half(w >> 16u); }\n";
        break;
      case kVtx_16_16_16_16_FLOAT:
        o += b + "{ uint w0 = " + W(0) + ", w1 = " + W(1) + ";\n";
        o += b + "  f = float4(xe_half(w0 & 0xFFFFu), xe_half(w0 >> 16u), xe_half(w1 & 0xFFFFu), xe_half(w1 >> 16u)); }\n";
        break;
      case kVtx_32: case kVtx_32_32: case kVtx_32_32_32_32: {
        int n = f.vfFormat() == kVtx_32 ? 1 : f.vfFormat() == kVtx_32_32 ? 2 : 4;
        for (int k = 0; k < n; k++) {
          std::string w = W(k);
          std::string e = integer ? (sgn ? "float(int(" + w + "))" : "float(" + w + ")")
                                  : (sgn ? "max(float(int(" + w + ")) / 2147483647.0f, -1.0f)" : "float(" + w + ") / 4294967295.0f");
          o += b + Fmt("f.%c = %s;\n", kComp[k], e.c_str());
        }
        break;
      }
      case kVtx_32_FLOAT: o += b + "f.x = as_type<float>(" + W(0) + ");\n"; break;
      case kVtx_32_32_FLOAT:
        o += b + "f.x = as_type<float>(" + W(0) + ");\n" + b + "f.y = as_type<float>(" + W(1) + ");\n";
        break;
      case kVtx_32_32_32_FLOAT:
        for (int k = 0; k < 3; k++) o += b + Fmt("f.%c = as_type<float>(%s);\n", kComp[k], W(k).c_str());
        break;
      case kVtx_32_32_32_32_FLOAT:
        for (int k = 0; k < 4; k++) o += b + Fmt("f.%c = as_type<float>(%s);\n", kComp[k], W(k).c_str());
        break;
      default: o += b + Fmt("// unsupported vertex format %u\n", f.vfFormat()); break;
    }
    if (int32_t e = f.vfExpAdjust()) o += b + "f *= " + Lit(std::ldexp(1.0, e)) + ";\n";
    o += WriteFetchResult(f, b);
    o += in + "}\n";
    return o;
  }

  std::string WriteFetchResult(const FetchInstr& f, const std::string& b) {
    std::string o, dst = Temp(f.dstReg(), f.dstRegRel());
    uint32_t swz = f.dstSwizzle(), written = 0;
    for (int k = 0; k < 4; k++) {
      uint32_t sel = (swz >> (3 * k)) & 7;
      if (sel >= 6) continue;
      std::string val = sel < 4 ? Fmt("f.%c", kComp[sel]) : sel == 4 ? "0.0f" : "1.0f";
      o += b + Fmt("%s.%c = %s;\n", dst.c_str(), kComp[k], val.c_str());
      written |= 1u << k;
    }
    maybe_ += f.isPredicated();
    SetOpen(f.dstReg(), f.dstRegRel(), written, 0);
    SetValue(f.dstReg(), f.dstRegRel(), written, nullptr);
    maybe_ -= f.isPredicated();
    return o;
  }

  std::string TextureFetch(const FetchInstr& f, const std::string& in) {
    std::string o = in + "{\n", b = in + "  ";
    if (!f.isTexture() || (f.isWeights() && f.tfDimension() != 1)) {
      o += b + "float4 f = float4(0.0f);\n" + WriteFetchResult(f, b) + in + "}\n";
      return o;
    }
    std::string idx = SamplerIndex(f.tfConstIndex(), f.tfDimension());
    std::string src = Temp(f.srcReg(), f.srcRegRel());
    uint32_t sw = f.tfSrcSwizzle();
    o += b + Fmt("float3 uv = float3(%s.%c, %s.%c, %s.%c);\n", src.c_str(), kComp[sw & 3], src.c_str(),
                 kComp[(sw >> 2) & 3], src.c_str(), kComp[(sw >> 4) & 3]);
    uint32_t dim = f.tfDimension();
    if (dim == 3) {
      // Cube: uv = (s, t, face), s and t in [1, 2] as the game makes them from
      // the cube instruction (x = tc, y = sc): mad r.xy, cube.yx, 1/|2 ma|, 1.5.
      o += b + "float sc = uv.x * 2.0f - 3.0f, tc = uv.y * 2.0f - 3.0f; int face = int(uv.z);\n";
      o += b + "float3 dir;\n";
      o += b + "switch (face) { case 0: dir = float3(1.0f, -tc, -sc); break; case 1: dir = float3(-1.0f, -tc, sc); break;\n";
      o += b + "  case 2: dir = float3(sc, 1.0f, tc); break; case 3: dir = float3(sc, -1.0f, -tc); break;\n";
      o += b + "  case 4: dir = float3(sc, -tc, 1.0f); break; default: dir = float3(-sc, -tc, -1.0f); break; }\n";
      o += b + Fmt("float4 f = tex%s.sample(smp%s, dir%s);\n", idx.c_str(), idx.c_str(), pixel_ ? "" : ", level(0.0f)");
    } else if (dim == 2) {
      if (f.tfDenorm())
        o += b + Fmt("uv /= float3(tex%s.get_width(), tex%s.get_height(), tex%s.get_depth());\n", idx.c_str(), idx.c_str(), idx.c_str());
      o += b + Fmt("float4 f = tex%s.sample(smp%s, uv%s);\n", idx.c_str(), idx.c_str(), pixel_ ? "" : ", level(0.0f)");
    } else {
      // (texel coordinates and offsets are in guest texels)
      std::string size = Fmt("xe_tex_size(float2(tex%s.get_width(), tex%s.get_height()), %uu, sys)", idx.c_str(),
                             idx.c_str(), uint32_t(std::stoi(idx)) + (pixel_ ? 16u : 0u));
      // A texture the shader filters itself (Undercover's shadow maps): four point samples half a texel to each
      // side, and getWeights to blend them. The texels are worked out here, from the same numbers as the weights,
      // and read at their centres: a sampler rounds in its own way, and this one's filter is the texture's, not
      // the point filter these fetches ask for. In drawn texels, so that both go with the resolution scale.
      const bool point = f.tfMagFilter() == 0 && f.tfMinFilter() == 0;
      if ((weighed_ >> f.tfConstIndex() & 1) && (f.isWeights() || point)) {
        o += b + Fmt("float2 size = float2(tex%s.get_width(), tex%s.get_height());\n", idx.c_str(), idx.c_str());
        o += b + (f.tfDenorm() ? Fmt("float2 at = uv.xy * size / %s;\n", size.c_str()) : std::string("float2 at = uv.xy * size;\n"));
        o += b + Fmt("at += float2(%s, %s);\n", Lit(f.tfOffsetX()).c_str(), Lit(f.tfOffsetY()).c_str());
        if (f.isWeights())
          o += b + "float4 f = float4(fract(at - 0.5f), 0.0f, 0.0f);\n";
        else
          o += b + Fmt("float4 f = tex%s.sample(smp%s, (floor(at) + 0.5f) / size, level(0.0f));\n", idx.c_str(), idx.c_str());
        return o + WriteFetchResult(f, b) + in + "}\n";
      }
      if (f.tfDenorm()) o += b + Fmt("uv.xy /= %s;\n", size.c_str());
      if (f.tfOffsetX() != 0.f || f.tfOffsetY() != 0.f)
        o += b + Fmt("uv.xy += float2(%s, %s) / %s;\n", Lit(f.tfOffsetX()).c_str(), Lit(f.tfOffsetY()).c_str(),
                     size.c_str());
      std::string lod;
      if (f.tfLodBias() != 0.f) lod = ", bias(" + Lit(f.tfLodBias()) + ")";
      if (!pixel_) lod = ", level(0.0f)";
      o += b + Fmt("float4 f = tex%s.sample(smp%s, uv.xy%s);\n", idx.c_str(), idx.c_str(), lod.c_str());
    }
    o += WriteFetchResult(f, b) + in + "}\n";
    return o;
  }

  std::string Exec(const CfInstr& c, const std::string& ind) {
    std::string o, in = ind;
    CfOp op = c.op();
    bool cond = false;
    if (op == CfOp::kCondExec || op == CfOp::kCondExecEnd || op == CfOp::kCondExecPredClean ||
        op == CfOp::kCondExecPredCleanEnd) {
      o += ind + Fmt("if (%sxe_bool(k, %uu)) {\n", c.condition() ? "" : "!", Bool(c.boolAddress()));
      cond = true;
    } else if (op == CfOp::kCondExecPred || op == CfOp::kCondExecPredEnd) {
      o += ind + (c.condition() ? "if (p) {\n" : "if (!p) {\n");
      cond = true;
    }
    if (cond) in += "  ";
    maybe_ += cond;
    const Values before = value_;
    for (uint32_t i = 0; i < c.count(); i++) {
      uint32_t slot = c.address() + i;
      if (slot * 3 + 2 >= s_.dwords.size()) break;
      if ((c.sequence() >> (2 * i)) & 1) {
        const FetchInstr& f = s_.Fetch(slot);
        std::string fi = in;
        if (f.isPredicated()) {
          o += in + (f.predCondition() ? "if (p) {\n" : "if (!p) {\n");
          fi += "  ";
        }
        o += f.opcode() == 0 ? VertexFetch(f, fi) : TextureFetch(f, fi);
        if (f.isPredicated()) o += in + "}\n";
      } else {
        o += Alu(s_.Alu(slot), in);
      }
    }
    if (cond) o += ind + "}\n";
    maybe_ -= cond;
    if (cond) Unsure(before);
    return o;
  }

  const Shader& s_;
  bool pixel_;
  uint32_t lastStride_ = 0, lastConst_ = 0;
  mutable ConstUse use_;
  // A bool constant's word, noted as read.
  uint32_t Bool(uint32_t i) const {
    use_.Misc(256 + (i >> 5));
    return i;
  }
};

std::string TextureParams(const std::vector<MslTexture>& t) {
  std::string o;
  for (size_t i = 0; i < t.size(); i++) {
    const char* type = t[i].dimension == 3 ? "texturecube<float>" : t[i].dimension == 2 ? "texture3d<float>" : "texture2d<float>";
    o += Fmt(",\n    %s tex%zu [[texture(%zu)]], sampler smp%zu [[sampler(%zu)]]", type, i, i, i, i);
  }
  return o;
}

}  // namespace

MslShader GenerateVertexMsl(const Shader& vs) {
  Gen g(vs, false);
  std::string body = g.Body(), prog = g.Program();
  uint32_t interp = vs.interpolatorMask;
  MslShader out;
  out.entry = "xe_vs";
  out.textures = g.textures;
  out.use = g.Use();
  std::string& o = out.source;
  o = kPrelude;
  // Metal rejects a point size output in line/triangle pipelines: the host
  // compiles a second variant with XE_POINTS for point lists.
  o += "\nstruct XeVsOut {\n  float4 pos [[position]];\n#if XE_POINTS\n  float psize [[point_size]];\n#endif\n";
  for (uint32_t i = 0; i < 16; i++)
    if (interp & (1u << i)) o += Fmt("  float4 o%u [[user(o%u)]];\n", i, i);
  o += "};\n\n";
  // Shader body as a function of the guest vertex index.
  std::string texArgs, texParams;
  for (size_t i = 0; i < g.textures.size(); i++) {
    const char* type = g.textures[i].dimension == 3 ? "texturecube<float>" : g.textures[i].dimension == 2 ? "texture3d<float>" : "texture2d<float>";
    texParams += Fmt(", %s tex%zu, sampler smp%zu", type, i, i);
    texArgs += Fmt(", tex%zu, smp%zu", i, i);
  }
  o += "static XeVsOut xe_vs_run(int vertex_index, device const uint* mem, thread const XeK& k, constant XeSystem& sys" +
       texParams + ") {\n";
  o += body;
  o += "  r[0].x = float(vertex_index);\n";
  o += prog;
  o += "  XeVsOut out;\n";
  if (g.exports_.count(62))
    o += "  float4 pos = x62;\n";
  else
    o += "  float4 pos = float4(0.0f, 0.0f, 0.0f, 1.0f);\n";
  o += "  if ((sys.flags & 4u) == 0u) pos.w = 1.0f / pos.w;\n";
  o += "  if ((sys.flags & 1u) != 0u) pos.xy *= pos.w;\n";
  o += "  if ((sys.flags & 2u) != 0u) pos.z *= pos.w;\n";
  o += "  pos.xyz = pos.xyz * sys.ndc_scale.xyz + sys.ndc_offset.xyz * pos.w;\n";
  o += "  out.pos = pos;\n";
  o += "#if XE_POINTS\n";
  // (points are square: the scale down)
  o += g.exports_.count(63) ? "  out.psize = (x63.x > 0.0f ? x63.x : sys.point_size) * sys.res_scale_y;\n"
                            : "  out.psize = sys.point_size * sys.res_scale_y;\n";
  o += "#endif\n";
  for (uint32_t i = 0; i < 16; i++)
    if (interp & (1u << i)) o += Fmt("  out.o%u = %s;\n", i, g.exports_.count(i) ? Fmt("x%u", i).c_str() : "float4(0.0f)");
  o += "  return out;\n}\n\n";

  // Guest index for a position in the guest index stream.
  o += R"MSL(static int xe_index(uint i, device const uint* mem, constant XeSystem& sys, device const uint* imm) {
  uint src = (sys.index_info >> 4) & 3u, e = (sys.index_info >> 1) & 3u;
  bool is32 = (sys.index_info & 1u) != 0u;
  uint v = i;
  if (src == 0u) {
    if (is32) {
      v = xe_load(mem, sys.mem_base, sys.index_base + i * 4u, e);
    } else {
      uint a = sys.index_base + i * 2u;
      uint w = xe_load(mem, sys.mem_base, a & ~3u, e);
      v = (a & 2u) != 0u ? (w >> 16) : (w & 0xFFFFu);
    }
  } else if (src == 1u) {
    v = is32 ? imm[i] : ((imm[i >> 1] >> ((i & 1u) * 16u)) & 0xFFFFu);
  }
  return int(v) + sys.index_offset;
}

static XeVsOut xe_lerp_rect(XeVsOut p, XeVsOut q, XeVsOut o) {
  XeVsOut d = o;
  d.pos = p.pos + q.pos - o.pos;
)MSL";
  for (uint32_t i = 0; i < 16; i++)
    if (interp & (1u << i)) o += Fmt("  d.o%u = p.o%u + q.o%u - o.o%u;\n", i, i, i, i);
  o += "  return d;\n}\n\n";
  o += "vertex XeVsOut xe_vs(uint vid [[vertex_id]], device const uint* mem [[buffer(0)]],\n"
       "    constant float4* kv [[buffer(1)]], constant XeSystem& sys [[buffer(2)]],\n"
       "    device const uint* imm [[buffer(3)]], constant float4* kp [[buffer(4)]], constant XeMisc& km [[buffer(5)]]" +
       TextureParams(g.textures) + ") {\n";
  o += R"MSL(  XeK k = {kv, kp, &km};
  uint mode = sys.prim_mode;
  if (mode == 3u) {
    uint rect = vid / 6u, corner = vid % 6u;
    XeVsOut v0 = xe_vs_run(xe_index(rect * 3u, mem, sys, imm), mem, k, sys)MSL" + texArgs + R"MSL();
    XeVsOut v1 = xe_vs_run(xe_index(rect * 3u + 1u, mem, sys, imm), mem, k, sys)MSL" + texArgs + R"MSL();
    XeVsOut v2 = xe_vs_run(xe_index(rect * 3u + 2u, mem, sys, imm), mem, k, sys)MSL" + texArgs + R"MSL();
    float2 a = v0.pos.xy / v0.pos.w, b = v1.pos.xy / v1.pos.w, c = v2.pos.xy / v2.pos.w;
    float ab = distance_squared(a, b), bc = distance_squared(b, c), ca = distance_squared(c, a);
    // The longest edge is the diagonal; the fourth corner mirrors the remaining vertex.
    XeVsOut p = v0, q = v1, o = v2;
    if (ab >= bc && ab >= ca) { p = v0; q = v1; o = v2; }
    else if (bc >= ca) { p = v1; q = v2; o = v0; }
    else { p = v2; q = v0; o = v1; }
    if (corner == 0u || corner == 3u) return p;
    if (corner == 1u || corner == 4u) return q;
    if (corner == 2u) return o;
    return xe_lerp_rect(p, q, o);
  }
  uint gv = vid;
  if (mode == 1u) {
    uint t = vid / 3u, c = vid % 3u;
    gv = c == 0u ? 0u : t + c;
  } else if (mode == 2u) {
    uint q = vid / 6u, c = vid % 6u;
    uint pat = c == 0u ? 0u : c == 1u ? 1u : c == 2u ? 2u : c == 3u ? 0u : c == 4u ? 2u : 3u;
    gv = q * 4u + pat;
  }
  return xe_vs_run(xe_index(gv, mem, sys, imm), mem, k, sys)MSL" + texArgs + R"MSL();
}
)MSL";
  return out;
}

MslShader GenerateViewsMsl(const Shader& vs, bool plain) {
  MslShader out = GenerateVertexMsl(vs);
  std::string& o = out.source;
  // The vertex function becomes one that another can call.
  const size_t at = o.find("vertex XeVsOut xe_vs(");
  size_t end = o.find(") {\n", at);
  std::string head = o.substr(at, end - at), args = "vid, mem, kv, sys, imm, kp, km";
  for (size_t i = 0; i < out.textures.size(); i++) args += Fmt(", tex%zu, smp%zu", i, i);
  std::string called = "static XeVsOut xe_vs_at(" + head.substr(head.find('(') + 1), outer = head.substr(head.find('(') + 1);
  for (size_t a; (a = called.find(" [[")) != std::string::npos;) called.erase(a, called.find("]]", a) + 2 - a);
  o.replace(at, end - at, called);
  o += "\nstruct XeView { float4 m[4]; uint4 layer; };\nstruct XeViewOut {\n  float4 pos [[position]];\n  uint layer [[render_target_array_index]];\n";
  const uint32_t interp = plain ? 0 : vs.interpolatorMask;
  for (uint32_t i = 0; i < 16; i++)
    if (interp & (1u << i)) o += Fmt("  float4 o%u [[user(o%u)]];\n", i, i);
  o += "};\nvertex XeViewOut xe_views(" + outer + ",\n    constant XeView* views [[buffer(6)]], uint inst [[instance_id]]) {\n";
  o += "  XeVsOut v = xe_vs_at(" + args + ");\n  XeViewOut o;\n  constant XeView& to = views[inst];\n";
  o += "  o.pos = to.m[0] * v.pos.x + to.m[1] * v.pos.y + to.m[2] * v.pos.w + to.m[3];\n  o.layer = to.layer.x;\n";
  for (uint32_t i = 0; i < 16; i++)
    if (interp & (1u << i)) o += Fmt("  o.o%u = v.o%u;\n", i, i);
  o += "  return o;\n}\n";
  out.entry = "xe_views";
  return out;
}

MslShader GeneratePixelMsl(const Shader& ps, const MslPixelOptions& opt) {
  Gen g(ps, true);
  std::string body = g.Body(), prog = g.Program();
  MslShader out;
  out.entry = "xe_ps";
  out.textures = g.textures;
  out.use = g.Use();
  std::string& o = out.source;
  o = kPrelude;
  o += "\nstruct XePsIn {\n  float4 pos [[position]];\n  bool front [[front_facing]];\n";
  for (uint32_t i = 0; i < 16; i++)
    if (opt.interpolatorMask & (1u << i)) o += Fmt("  float4 o%u [[user(o%u)]];\n", i, i);
  o += "};\nstruct XePsOut {\n";
  bool any = false;
  for (uint32_t i = 0; i < 4; i++)
    if (opt.colorMask & (1u << i)) {
      o += Fmt("  float4 c%u [[color(%u)]];\n", i, i);
      any = true;
    }
  bool depth = opt.depthWrite && ps.writesDepth;
  if (depth) o += "  float depth [[depth(any)]];\n";
  bool none = !any && !depth;
  if (none) o += "  float4 unused;\n";  // keep the struct non-empty (not returned)
  o += "};\n\n";
  o += std::string("fragment ") + (none ? "void" : "XePsOut") +
       " xe_ps(XePsIn in [[stage_in]], device const uint* mem [[buffer(0)]],\n"
       "    constant float4* kv [[buffer(1)]], constant XeSystem& sys [[buffer(2)]],\n"
       "    constant float4* kp [[buffer(4)]], constant XeMisc& km [[buffer(5)]]" +
       TextureParams(g.textures) + ") {\n";
  o += "  XeK k = {kv, kp, &km};\n";
  o += body;
  o += "  (void)mem;\n";
  for (uint32_t i = 0; i < 16; i++)
    if (opt.interpolatorMask & (1u << i)) o += Fmt("  r[%u] = in.o%u;\n", i, i);
  if (opt.paramGenReg < 64) {
    // (the guest pixel position: the target is drawn at the resolution scale)
    o += Fmt("  float2 gpos = float2(floor(in.pos.x / sys.res_scale), floor(in.pos.y / sys.res_scale_y));\n"
             "  r[%u] = float4(in.front ? gpos.x : -gpos.x, gpos.y, 0.0f, 0.0f);\n",
             std::min(opt.paramGenReg, g.regCount_ - 1));
  }
  o += prog;
  o += "  XePsOut out;\n";
  for (uint32_t i = 0; i < 4; i++)
    if (opt.colorMask & (1u << i))
      o += Fmt("  out.c%u = %s * sys.color_scale[%u];\n", i, g.exports_.count(i) ? Fmt("x%u", i).c_str() : "float4(0.0f)", i);
  if (none) o += "  out.unused = float4(0.0f);\n";
  if (depth) o += "  out.depth = x61.x;\n";
  // Alpha test against oC0.a.
  if (opt.alphaTest)
    o += R"MSL(  if ((sys.alpha_test & 8u) != 0u) {
    float a = )MSL" + std::string(g.exports_.count(0) ? "x0.w" : "0.0f") + R"MSL(, ref = sys.alpha_ref;
    bool pass;
    switch (sys.alpha_test & 7u) {
      case 0u: pass = false; break;
      case 1u: pass = a < ref; break;
      case 2u: pass = a == ref; break;
      case 3u: pass = a <= ref; break;
      case 4u: pass = a > ref; break;
      case 5u: pass = a != ref; break;
      case 6u: pass = a >= ref; break;
      default: pass = true; break;
    }
    if (!pass) discard_fragment();
  }
)MSL";
  o += none ? "  (void)out;\n}\n" : "  return out;\n}\n";
  return out;
}

}  // namespace gpu
