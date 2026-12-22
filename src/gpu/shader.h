// Xenos shader microcode: decoding into a flat program that the CPU
// interpreter executes and the Metal translator turns into MSL.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace gpu {

enum class ShaderStage : uint32_t { kVertex = 0, kPixel = 1 };

// ---- decoded instructions ---------------------------------------------------

struct AluInstr {
  uint32_t w[3];
  // word 0
  uint32_t vectorDest() const { return w[0] & 0x3F; }
  bool vectorDestRel() const { return (w[0] >> 6) & 1; }
  bool absConstants() const { return (w[0] >> 7) & 1; }
  uint32_t scalarDest() const { return (w[0] >> 8) & 0x3F; }
  bool scalarDestRel() const { return (w[0] >> 14) & 1; }
  bool isExport() const { return (w[0] >> 15) & 1; }
  uint32_t vectorMask() const { return (w[0] >> 16) & 0xF; }
  uint32_t scalarMask() const { return (w[0] >> 20) & 0xF; }
  bool vectorClamp() const { return (w[0] >> 24) & 1; }
  bool scalarClamp() const { return (w[0] >> 25) & 1; }
  uint32_t scalarOp() const { return w[0] >> 26; }
  // word 1
  uint32_t swizzle(int src) const { return (w[1] >> (8 * (3 - src))) & 0xFF; }  // src 1..3
  bool negate(int src) const { return (w[1] >> (24 + (3 - src))) & 1; }
  bool predCondition() const { return (w[1] >> 27) & 1; }
  bool isPredicated() const { return (w[1] >> 28) & 1; }
  bool constAddrRegRel() const { return (w[1] >> 29) & 1; }
  bool const1RelAbs() const { return (w[1] >> 30) & 1; }
  bool const0RelAbs() const { return (w[1] >> 31) & 1; }
  // word 2
  uint32_t srcReg(int src) const { return (w[2] >> (8 * (3 - src))) & 0xFF; }
  uint32_t vectorOp() const { return (w[2] >> 24) & 0x1F; }
  bool srcIsTemp(int src) const { return (w[2] >> (29 + (3 - src))) & 1; }
  // Constant slot (0 or 1) a constant operand uses.
  uint32_t constSlot(int src) const {
    if (src == 1) return 0;
    if (src == 2) return srcIsTemp(1) ? 0 : 1;
    return (srcIsTemp(1) && srcIsTemp(2)) ? 0 : 1;
  }
};

struct FetchInstr {
  uint32_t w[3];
  uint32_t opcode() const { return w[0] & 0x1F; }
  uint32_t srcReg() const { return (w[0] >> 5) & 0x3F; }
  bool srcRegRel() const { return (w[0] >> 11) & 1; }
  uint32_t dstReg() const { return (w[0] >> 12) & 0x3F; }
  bool dstRegRel() const { return (w[0] >> 18) & 1; }
  uint32_t dstSwizzle() const { return w[1] & 0xFFF; }
  bool isPredicated() const { return (w[1] >> 31) & 1; }
  bool predCondition() const { return (w[2] >> 31) & 1; }
  // vertex fetch
  uint32_t vfConstIndex() const { return ((w[0] >> 20) & 0x1F) * 3 + ((w[0] >> 25) & 3); }
  uint32_t vfSrcSwizzle() const { return (w[0] >> 30) & 3; }
  bool vfSigned() const { return (w[1] >> 12) & 1; }
  bool vfInteger() const { return (w[1] >> 13) & 1; }  // num_format_all: 1 = integer
  bool vfIndexRounded() const { return (w[1] >> 15) & 1; }
  uint32_t vfFormat() const { return (w[1] >> 16) & 0x3F; }
  int32_t vfExpAdjust() const { return int32_t(w[1] << 2) >> 26; }
  bool vfMini() const { return (w[1] >> 30) & 1; }
  uint32_t vfStride() const { return w[2] & 0xFF; }
  int32_t vfOffset() const { return int32_t(w[2] << 1) >> 9; }
  // texture fetch
  bool isTexture() const { return opcode() == 1 || isWeights(); }
  // getWeights2D: how far the coordinates are between the four texels a linear filter blends (x: across, y: down).
  bool isWeights() const { return opcode() == 19; }
  uint32_t tfConstIndex() const { return (w[0] >> 20) & 0x1F; }
  bool tfDenorm() const { return (w[0] >> 25) & 1; }
  uint32_t tfSrcSwizzle() const { return (w[0] >> 26) & 0x3F; }
  uint32_t tfMagFilter() const { return (w[1] >> 12) & 3; }
  uint32_t tfMinFilter() const { return (w[1] >> 14) & 3; }
  uint32_t tfMipFilter() const { return (w[1] >> 16) & 3; }
  bool tfUseRegLod() const { return (w[1] >> 29) & 1; }
  bool tfUseCompLod() const { return (w[1] >> 28) & 1; }
  float tfLodBias() const { return float(int32_t(w[2] << 23) >> 25) / 16.f; }
  uint32_t tfDimension() const { return (w[2] >> 14) & 3; }
  float tfOffsetX() const { return float(int32_t(w[2] << 11) >> 27) * 0.5f; }
  float tfOffsetY() const { return float(int32_t(w[2] << 6) >> 27) * 0.5f; }
  float tfOffsetZ() const { return float(int32_t(w[2] << 1) >> 27) * 0.5f; }
};

// ---- control flow -----------------------------------------------------------

enum class CfOp : uint32_t {
  kNop = 0,
  kExec = 1,
  kExecEnd = 2,
  kCondExec = 3,
  kCondExecEnd = 4,
  kCondExecPred = 5,
  kCondExecPredEnd = 6,
  kLoopStart = 7,
  kLoopEnd = 8,
  kCondCall = 9,
  kReturn = 10,
  kCondJmp = 11,
  kAlloc = 12,
  kCondExecPredClean = 13,
  kCondExecPredCleanEnd = 14,
  kMarkVsFetchDone = 15,
};

struct CfInstr {
  uint32_t w0, w1;  // w1 holds 16 bits
  CfOp op() const { return CfOp(w1 >> 12); }
  // exec family
  uint32_t address() const { return w0 & 0xFFF; }
  uint32_t count() const { return (w0 >> 12) & 7; }
  uint32_t sequence() const { return (w0 >> 16) & 0xFFF; }
  uint32_t boolAddress() const { return (w1 >> 2) & 0xFF; }
  bool condition() const { return (w1 >> 10) & 1; }
  bool isExec() const {
    CfOp o = op();
    return o == CfOp::kExec || o == CfOp::kExecEnd || o == CfOp::kCondExec || o == CfOp::kCondExecEnd ||
           o == CfOp::kCondExecPred || o == CfOp::kCondExecPredEnd || o == CfOp::kCondExecPredClean ||
           o == CfOp::kCondExecPredCleanEnd;
  }
  bool endsShader() const {
    CfOp o = op();
    return o == CfOp::kExecEnd || o == CfOp::kCondExecEnd || o == CfOp::kCondExecPredEnd ||
           o == CfOp::kCondExecPredCleanEnd;
  }
  // loops, calls, jumps
  uint32_t target() const { return w0 & 0x1FFF; }
  uint32_t loopId() const { return (w0 >> 16) & 0x1F; }
  bool isUnconditional() const { return (w0 >> 13) & 1; }
  bool isPredicatedJump() const { return (w0 >> 14) & 1; }
  bool loopPredicatedBreak() const { return (w0 >> 21) & 1; }
  // alloc
  uint32_t allocSize() const { return w0 & 7; }
  uint32_t allocType() const { return (w1 >> 9) & 3; }
};

struct Shader {
  ShaderStage stage = ShaderStage::kVertex;
  std::vector<uint32_t> dwords;  // host-order microcode (padded with zeros past codeDwords)
  uint32_t codeDwords = 0;       // the microcode's own length, which the hash covers
  std::vector<CfInstr> cf;
  uint64_t hash = 0;
  // Derived info.
  uint32_t maxTempReg = 0;
  uint32_t interpolatorMask = 0;  // VS: exported interpolators; PS: read count via SQ_PROGRAM_CNTL
  uint32_t colorTargetMask = 0;   // PS exports
  bool writesDepth = false;
  bool hasKill = false;
  uint32_t vertexFetchMask[3] = {};  // fetch constants used (bit per index, 96 total)
  uint32_t textureFetchMask = 0;

  const AluInstr& Alu(uint32_t slot) const { return *reinterpret_cast<const AluInstr*>(&dwords[slot * 3]); }
  const FetchInstr& Fetch(uint32_t slot) const { return *reinterpret_cast<const FetchInstr*>(&dwords[slot * 3]); }
};

// Decodes microcode (dwords already in host order).
void DecodeShader(Shader& s, ShaderStage stage, const uint32_t* dwords, uint32_t count);
std::string Disassemble(const Shader& s);

}  // namespace gpu
