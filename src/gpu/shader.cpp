#include "shader.h"

#include <cstdio>

namespace gpu {
namespace {

const char* kVectorOps[32] = {"add", "mul", "max", "min", "seq", "sgt", "sge", "sne", "frc", "trunc", "floor",
                              "mad", "cndeq", "cndge", "cndgt", "dp4", "dp3", "dp2add", "cube", "max4",
                              "setp_eq_push", "setp_ne_push", "setp_gt_push", "setp_ge_push", "kill_eq",
                              "kill_gt", "kill_ge", "kill_ne", "dst", "maxa", "op30", "op31"};
const char* kScalarOps[64] = {
    "adds",   "adds_prev", "muls",   "muls_prev", "muls_prev2", "maxs",    "mins",     "seqs",     "sgts",
    "sges",   "snes",      "frcs",   "truncs",    "floors",     "exp",     "logc",     "log",      "rcpc",
    "rcpf",   "rcp",       "rsqc",   "rsqf",      "rsq",        "maxas",   "maxasf",   "subs",     "subs_prev",
    "setp_eq", "setp_ne",  "setp_gt", "setp_ge",  "setp_inv",   "setp_pop", "setp_clr", "setp_rstr", "kills_eq",
    "kills_gt", "kills_ge", "kills_ne", "kills_one", "sqrt",    "op41",    "mulsc0",   "mulsc1",   "addsc0",
    "addsc1", "subsc0",    "subsc1", "sin",       "cos",        "retain_prev"};

// Operands used by each vector op (1, 2 or 3).
int VectorOperandCount(uint32_t op) {
  switch (op) {
    case 8: case 9: case 10: case 19: return 1;  // frc trunc floor max4
    case 11: case 12: case 13: case 14: case 17: return 3;  // mad cnd* dp2add
    default: return 2;
  }
}

// 0: none, 1: one component (a), 2: two components (a, b), 3: const and temp.
int ScalarOperandKind(uint32_t op) {
  switch (op) {
    case 0: case 2: case 4: case 5: case 6: case 23: case 24: case 25: return 2;  // adds muls muls_prev2 max min maxas maxasf subs
    case 33: case 50: return 0;  // setp_clr retain_prev
    case 42: case 43: case 44: case 45: case 46: case 47: return 3;
    default: return 1;
  }
}

std::string Swz4(uint32_t swz) {
  static const char c[] = "xyzw";
  std::string s;
  for (int i = 0; i < 4; i++) s += c[((swz >> (2 * i)) + i) & 3];
  return s == "xyzw" ? "" : "." + s;
}

std::string Mask(uint32_t m) {
  std::string s = ".";
  for (int i = 0; i < 4; i++) s += (m >> i) & 1 ? "xyzw"[i] : '_';
  return s;
}

std::string Operand(const AluInstr& a, int src, int components) {
  std::string s;
  uint32_t reg = a.srcReg(src);
  if (a.negate(src)) s += "-";
  bool abs = false;
  if (a.srcIsTemp(src)) {
    abs = reg & 0x80;
    char b[16];
    snprintf(b, sizeof b, "r%u", reg & 0x3F);
    s += abs ? "|" : "";
    s += b;
    if (reg & 0x40) s += "[aL]";
  } else {
    abs = a.absConstants();
    char b[16];
    snprintf(b, sizeof b, "c%u", reg);
    s += abs ? "|" : "";
    s += b;
    bool rel = a.constSlot(src) == 0 ? a.const0RelAbs() : a.const1RelAbs();
    if (rel) s += a.constAddrRegRel() ? "[a0]" : "[aL]";
  }
  if (abs) s += "|";
  uint32_t swz = a.swizzle(src);
  if (components == 4) {
    s += Swz4(swz);
  } else {
    static const char c[] = "xyzw";
    s += ".";
    s += c[((swz >> 6) + 3) & 3];
    if (components == 2) s += c[swz & 3];
  }
  return s;
}

std::string ExportName(ShaderStage st, uint32_t r) {
  char b[24];
  if (st == ShaderStage::kVertex) {
    if (r == 62) return "oPos";
    if (r == 63) return "oPts";
    snprintf(b, sizeof b, "o%u", r);
  } else {
    if (r == 61) return "oDepth";
    snprintf(b, sizeof b, "oC%u", r);
  }
  if (r == 32) return "eA";
  if (r >= 33 && r <= 37) {
    snprintf(b, sizeof b, "eM%u", r - 33);
  }
  return b;
}

void DisasmAlu(const Shader& s, const AluInstr& a, std::string& out) {
  char line[256];
  std::string pred = a.isPredicated() ? (a.predCondition() ? "(p) " : "(!p) ") : "";
  uint32_t vop = a.vectorOp(), sop = a.scalarOp();
  bool exp = a.isExport();
  uint32_t vm = a.vectorMask(), sm = a.scalarMask();
  // vector
  if (vm || (exp && !sm) || vop >= 20) {
    std::string dst = exp ? ExportName(s.stage, a.vectorDest()) : "r" + std::to_string(a.vectorDest());
    if (a.vectorDestRel()) dst += "[aL]";
    std::string ops;
    int n = VectorOperandCount(vop);
    for (int i = 1; i <= n; i++) ops += (i > 1 ? ", " : "") + Operand(a, i, 4);
    snprintf(line, sizeof line, "      %s%s%s %s%s, %s\n", pred.c_str(), kVectorOps[vop], a.vectorClamp() ? "_sat" : "",
             dst.c_str(), Mask(exp ? (vm & ~sm) : vm).c_str(), ops.c_str());
    out += line;
  }
  // scalar
  if (sm || sop != 50) {
    std::string dst = exp ? ExportName(s.stage, a.vectorDest()) : "r" + std::to_string(a.scalarDest());
    if (!exp && a.scalarDestRel()) dst += "[aL]";
    std::string ops;
    int kind = ScalarOperandKind(sop);
    if (kind == 1) ops = Operand(a, 3, 1);
    if (kind == 2) ops = Operand(a, 3, 2);
    if (kind == 3) {
      uint32_t temp = (sop & 1) | (a.srcIsTemp(3) << 1) | (a.swizzle(3) & 0x3C);
      static const char c[] = "xyzw";
      char b[64];
      snprintf(b, sizeof b, "c%u.%c, r%u.%c", a.srcReg(3), c[((a.swizzle(3) >> 6) + 3) & 3], temp,
               c[a.swizzle(3) & 3]);
      ops = b;
    }
    snprintf(line, sizeof line, "      %s+%s%s %s%s, %s\n", pred.c_str(), kScalarOps[sop],
             a.scalarClamp() ? "_sat" : "", dst.c_str(), Mask(exp ? (sm & ~vm) : sm).c_str(), ops.c_str());
    out += line;
  }
  if (exp) {
    uint32_t ones = vm & sm, zeros = a.scalarDestRel() ? (0xF & ~(vm | sm)) : 0;
    if (ones || zeros) {
      snprintf(line, sizeof line, "      (export constants: 1 -> %s, 0 -> %s)\n", Mask(ones).c_str(), Mask(zeros).c_str());
      out += line;
    }
  }
}

std::string DstSwizzle(uint32_t swz) {
  std::string s = ".";
  for (int i = 0; i < 4; i++) s += "xyzw01?_"[(swz >> (3 * i)) & 7];
  return s;
}

void DisasmFetch(const FetchInstr& f, std::string& out) {
  char line[256];
  std::string pred = f.isPredicated() ? (f.predCondition() ? "(p) " : "(!p) ") : "";
  static const char c[] = "xyzw";
  if (f.opcode() == 0) {
    snprintf(line, sizeof line,
             "      %svfetch%s r%u%s, r%u.%c, vf%u (fmt %u%s%s stride %u offset %d exp %d)\n", pred.c_str(),
             f.vfMini() ? "_mini" : "", f.dstReg(), DstSwizzle(f.dstSwizzle()).c_str(), f.srcReg(),
             c[f.vfSrcSwizzle()], f.vfConstIndex(), f.vfFormat(), f.vfSigned() ? " signed" : "",
             f.vfInteger() ? " int" : "", f.vfStride(), f.vfOffset(), f.vfExpAdjust());
  } else if (f.opcode() == 1) {
    uint32_t sw = f.tfSrcSwizzle();
    snprintf(line, sizeof line,
             "      %stfetch%uD r%u%s, r%u.%c%c%c, tf%u (filter %u/%u/%u%s lod_bias %.2f offset %.1f,%.1f)\n",
             pred.c_str(), f.tfDimension() + 1, f.dstReg(), DstSwizzle(f.dstSwizzle()).c_str(), f.srcReg(),
             c[sw & 3], c[(sw >> 2) & 3], c[(sw >> 4) & 3], f.tfConstIndex(), f.tfMagFilter(), f.tfMinFilter(),
             f.tfMipFilter(), f.tfDenorm() ? " denorm" : "", f.tfLodBias(), f.tfOffsetX(), f.tfOffsetY());
  } else {
    snprintf(line, sizeof line, "      %sfetch_op%u r%u%s, r%u (tf%u)\n", pred.c_str(), f.opcode(), f.dstReg(),
             DstSwizzle(f.dstSwizzle()).c_str(), f.srcReg(), f.tfConstIndex());
  }
  out += line;
}

}  // namespace

void DecodeShader(Shader& s, ShaderStage stage, const uint32_t* dwords, uint32_t count) {
  s.stage = stage;
  s.dwords.assign(dwords, dwords + count);
  s.codeDwords = count;
  s.dwords.resize((count + 2) / 3 * 3 + 3, 0);
  s.cf.clear();
  uint64_t h = 1469598103934665603ull ^ uint64_t(stage);
  for (uint32_t i = 0; i < count; i++) h = (h ^ dwords[i]) * 1099511628211ull;
  s.hash = h;

  uint32_t slots = (count + 2) / 3, firstCode = slots;
  for (uint32_t slot = 0; slot < firstCode && slot < slots; slot++) {
    const uint32_t* d = &s.dwords[slot * 3];
    CfInstr pair[2] = {{d[0], d[1] & 0xFFFF}, {(d[1] >> 16) | (d[2] << 16), d[2] >> 16}};
    for (const CfInstr& c : pair) {
      s.cf.push_back(c);
      if (c.isExec() && c.count() && c.address() < firstCode) firstCode = c.address();
    }
  }

  // Derived information.
  s.maxTempReg = 0;
  s.interpolatorMask = s.colorTargetMask = s.textureFetchMask = 0;
  s.vertexFetchMask[0] = s.vertexFetchMask[1] = s.vertexFetchMask[2] = 0;
  s.writesDepth = s.hasKill = false;
  for (const CfInstr& c : s.cf) {
    if (!c.isExec()) continue;
    for (uint32_t i = 0; i < c.count(); i++) {
      uint32_t slot = c.address() + i;
      if (slot >= slots) break;
      bool fetch = (c.sequence() >> (2 * i)) & 1;
      if (fetch) {
        const FetchInstr& f = s.Fetch(slot);
        if (f.dstReg() > s.maxTempReg) s.maxTempReg = f.dstReg();
        if (f.opcode() == 0) s.vertexFetchMask[f.vfConstIndex() / 32] |= 1u << (f.vfConstIndex() % 32);
        if (f.isTexture()) s.textureFetchMask |= 1u << f.tfConstIndex();
      } else {
        const AluInstr& a = s.Alu(slot);
        if (a.isExport()) {
          uint32_t r = a.vectorDest();
          if (stage == ShaderStage::kVertex && r < 16) s.interpolatorMask |= 1u << r;
          if (stage == ShaderStage::kPixel && r < 4) s.colorTargetMask |= 1u << r;
          if (stage == ShaderStage::kPixel && r == 61) s.writesDepth = true;
        } else {
          if (a.vectorMask() && a.vectorDest() > s.maxTempReg) s.maxTempReg = a.vectorDest();
        }
        if (a.scalarMask() && !a.isExport() && a.scalarDest() > s.maxTempReg) s.maxTempReg = a.scalarDest();
        uint32_t v = a.vectorOp(), sc = a.scalarOp();
        if ((v >= 24 && v <= 27) || (sc >= 35 && sc <= 39)) s.hasKill = true;
      }
    }
  }
}

std::string Disassemble(const Shader& s) {
  std::string out;
  char line[200];
  snprintf(line, sizeof line, "; %s shader %016llX, %zu dwords\n", s.stage == ShaderStage::kVertex ? "vertex" : "pixel",
           (unsigned long long)s.hash, s.dwords.size());
  out += line;
  static const char* kCf[16] = {"nop", "exec", "exec_end", "cexec", "cexec_end", "pexec", "pexec_end",
                                "loop_start", "loop_end", "ccall", "ret", "cjmp", "alloc", "cexec_pc",
                                "cexec_pc_end", "vfetch_done"};
  for (size_t i = 0; i < s.cf.size(); i++) {
    const CfInstr& c = s.cf[i];
    switch (c.op()) {
      case CfOp::kNop: continue;
      case CfOp::kAlloc: {
        static const char* t[4] = {"none", "position", "interpolators/colors", "memory"};
        snprintf(line, sizeof line, "  %2zu alloc %s, %u\n", i, t[c.allocType()], c.allocSize());
        out += line;
        continue;
      }
      case CfOp::kLoopStart:
      case CfOp::kLoopEnd:
      case CfOp::kCondCall:
      case CfOp::kCondJmp:
        snprintf(line, sizeof line, "  %2zu %s -> %u (loop %u, uncond %d, cond %d, bool %u)\n", i, kCf[uint32_t(c.op())],
                 c.target(), c.loopId(), c.isUnconditional(), c.condition(), c.boolAddress());
        out += line;
        continue;
      case CfOp::kReturn:
      case CfOp::kMarkVsFetchDone:
        snprintf(line, sizeof line, "  %2zu %s\n", i, kCf[uint32_t(c.op())]);
        out += line;
        continue;
      default: break;
    }
    std::string cond;
    CfOp o = c.op();
    if (o == CfOp::kCondExec || o == CfOp::kCondExecEnd || o == CfOp::kCondExecPredClean ||
        o == CfOp::kCondExecPredCleanEnd)
      cond = (c.condition() ? " if b" : " if !b") + std::to_string(c.boolAddress());
    if (o == CfOp::kCondExecPred || o == CfOp::kCondExecPredEnd) cond = c.condition() ? " if p" : " if !p";
    snprintf(line, sizeof line, "  %2zu %s @%u x%u%s\n", i, kCf[uint32_t(o)], c.address(), c.count(), cond.c_str());
    out += line;
    for (uint32_t k = 0; k < c.count(); k++) {
      uint32_t slot = c.address() + k;
      if (slot * 3 + 2 >= s.dwords.size()) break;
      if ((c.sequence() >> (2 * k)) & 1)
        DisasmFetch(s.Fetch(slot), out);
      else
        DisasmAlu(s, s.Alu(slot), out);
    }
  }
  return out;
}

}  // namespace gpu
