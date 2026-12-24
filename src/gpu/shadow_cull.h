#pragma once
// The world's geometry in the shadow maps: what lies wholly outside the map isn't drawn.
//
// Undercover draws whole sections of road and buildings into each of its three maps, by one vertex
// shader that only moves a position by a matrix. More than half of their triangles are outside the
// map, and the GPU shades their vertices for nothing. So each mesh gets a box around every
// kRunTriangles triangles, once; runs whose box is outside the drawn area are left out. A triangle
// that touches the area is never left out: the boxes are of the vertices themselves, and the test
// has a margin. The boxes hold while the vertices are unwritten (write watch) and the indices the
// same (compared: the game writes other data beside them every frame).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "gpu.h"
#include "index_convert.h"
#include "xenos.h"

namespace gpu {

class ShadowCull {
 public:
  static constexpr uint64_t kWorldShader = 0x6FD469E6EBDD044Dull;  // position (3 floats) times c36-c39
  static constexpr uint32_t kRunTriangles = 128;
  struct Part {
    uint32_t first = 0, count = 0;  // indices
  };

  // The parts of the draw to make, in order, for the area (x0,y0)-(x1,y1) of its target. False: draw it whole.
  // Watch: Seq(), Protect(address, bytes), Unchanged(address, bytes, seq), as runtime/watch.h.
  template <class Watch>
  bool Visible(const DrawCall& d, const Memory& mem, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint64_t frame, Watch&& watch,
               std::vector<Part>& parts) {
    parts.clear();
    if (d.vs->hash != kWorldShader || d.prim() != PrimitiveType::kTriangleList || d.sourceSelect() != 0 || d.index32()) return false;
    float ax[4], ay[4];  // pixel = a[0] * x + a[1] * y + a[2] * z + a[3]
    if (!ToPixels(*d.regs, ax, ay)) return false;
    const Mesh* m = Boxes(d, mem, frame, watch);
    if (!m) return false;
    const uint32_t n = d.count() / 3 * 3;
    for (size_t i = 0; i < m->runs.size(); i++) {
      const Box& b = m->runs[i];
      if (!b.always && (Outside(ax, b, float(x0), float(x1)) || Outside(ay, b, float(y0), float(y1)))) continue;
      const uint32_t first = uint32_t(i) * kRunTriangles * 3, count = std::min(n - first, kRunTriangles * 3);
      if (!parts.empty() && parts.back().first + parts.back().count == first) parts.back().count += count;
      else parts.push_back({first, count});
    }
    return true;
  }
  void Clear() { meshes_.clear(); }

 private:
  static constexpr float kMargin = 2;  // guest pixels
  static constexpr size_t kMaxMeshes = 4096;
  struct Box {
    float mid[3], half[3];
    bool always = false;  // (a coordinate that is no number, or huge)
  };
  struct Mesh {
    uint32_t base = 0, info = 0, fetch0 = 0, fetch1 = 0, offset = 0;  // what it was made for
    std::vector<uint8_t> indices;  // as in guest memory
    std::vector<Box> runs;
    uint32_t vertexAt = 0, vertexBytes = 0;
    uint64_t seq = 0, made = 0, used = 0, retry = 0;
    uint32_t rewrites = 0;
  };

  static bool Outside(const float a[4], const Box& b, float from, float to) {
    const float mid = a[0] * b.mid[0] + a[1] * b.mid[1] + a[2] * b.mid[2] + a[3];
    const float half = std::fabs(a[0]) * b.half[0] + std::fabs(a[1]) * b.half[1] + std::fabs(a[2]) * b.half[2];
    return mid + half < from - kMargin || mid - half > to + kMargin;
  }

  // The shader's matrix and the viewport in one. False: not the plain case (the shader's w is 1 for
  // every vertex, and the viewport scales x and y).
  static bool ToPixels(const RegisterFile& r, float ax[4], float ay[4]) {
    constexpr uint32_t kC = 0x4000;  // vertex constants
    const float at = r.F(kC + 251 * 4) * std::trunc(r.F(kC + 188 * 4));
    if (!(std::fabs(at) < 256.f)) return false;
    const int32_t first = 36 + int32_t(std::floor(at + 0.5f));
    if (first < 0 || first + 3 > 255) return false;
    const uint32_t vte = r[PA_CL_VTE_CNTL];
    if ((vte & 0xF) != 0xF || (vte & 0x300)) return false;
    float m[4][4];
    for (uint32_t i = 0; i < 4; i++)
      for (uint32_t k = 0; k < 4; k++) {
        m[i][k] = r.F(kC + (uint32_t(first) + i) * 4 + k);
        if (!(std::fabs(m[i][k]) < 1e9f)) return false;
      }
    if (m[0][3] != 0.f || m[1][3] != 0.f || m[2][3] != 0.f || m[3][3] != 1.f) return false;
    float wx = 0, wy = 0;
    if (r[PA_SU_SC_MODE_CNTL] & (1u << 16)) {
      const uint32_t wo = r[PA_SC_WINDOW_OFFSET];
      wx = float(int32_t(wo << 17) >> 17);
      wy = float(int32_t((wo >> 16) << 17) >> 17);
    }
    const float xs = r.F(PA_CL_VPORT_XSCALE), ys = r.F(PA_CL_VPORT_YSCALE);
    for (uint32_t i = 0; i < 4; i++) ax[i] = m[i][0] * xs, ay[i] = m[i][1] * ys;
    ax[3] += r.F(PA_CL_VPORT_XOFFSET) + wx;
    ay[3] += r.F(PA_CL_VPORT_YOFFSET) + wy;
    return std::isfinite(ax[3]) && std::isfinite(ay[3]);
  }

  template <class Watch>
  const Mesh* Boxes(const DrawCall& d, const Memory& mem, uint64_t frame, Watch&& watch) {
    const RegisterFile& r = *d.regs;
    const uint32_t base = d.indexBase & 0x1FFFFFFEu, n = d.count() / 3 * 3, bytes = n * 2;
    const uint32_t f0 = r[SHADER_CONSTANT_FETCH_00_0 + 95 * 2], f1 = r[SHADER_CONSTANT_FETCH_00_0 + 95 * 2 + 1];
    const uint32_t info = n | (d.indexEndian & 3) << 16, offset = r[VGT_INDX_OFFSET];
    if (!n || uint64_t(base) + bytes > 0x20000000u) return nullptr;
    uint64_t key = 14695981039346656037ull;
    for (uint32_t v : {base, info, f0, f1, offset}) key = (key ^ v) * 1099511628211ull, key ^= key >> 32;
    if (meshes_.size() > kMaxMeshes)  // (sections of the world left behind)
      for (auto it = meshes_.begin(); it != meshes_.end();) it = it->second.used + 120 < frame ? meshes_.erase(it) : std::next(it);
    Mesh& m = meshes_[key];
    m.used = frame;
    if (m.retry > frame) return nullptr;
    if (!m.runs.empty() && m.base == base && m.info == info && m.fetch0 == f0 && m.fetch1 == f1 && m.offset == offset &&
        !memcmp(m.indices.data(), mem.Phys(base), bytes) && watch.Unchanged(m.vertexAt, m.vertexBytes, m.seq))
      return &m;
    // New, or written since. One that keeps being written isn't watched for a while: each write would fault.
    if (!m.runs.empty()) m.rewrites = frame - m.made < 60 ? m.rewrites + 1 : 0;
    m.runs.clear();
    if (m.rewrites >= 4) {
      m.rewrites = 0;
      m.retry = frame + 300;
      return nullptr;
    }
    m.base = base, m.info = info, m.fetch0 = f0, m.fetch1 = f1, m.offset = offset;
    m.made = frame;
    m.retry = frame + 300;  // (if it can't be judged, below: not tried again at every draw)
    m.indices.assign(mem.Phys(base), mem.Phys(base) + bytes);
    index_.resize(n);
    if (!ConvertIndices(mem, base, n, false, d.indexEndian, index_.data())) return nullptr;
    const auto [lo, hi] = std::minmax_element(index_.begin(), index_.end());
    const VertexFetch f{f0, f1};
    const int64_t from = int64_t(*lo) + int32_t(offset), to = int64_t(*hi) + int32_t(offset);
    const int64_t start = int64_t(f.address() & 0x1FFFFFFF) + from * 12, end = int64_t(f.address() & 0x1FFFFFFF) + (to + 1) * 12;
    if (f.type() != 3 || from < 0 || end > 0x20000000) return nullptr;
    m.vertexAt = uint32_t(start);
    m.vertexBytes = uint32_t(end - start);
    m.seq = watch.Seq();
    if (!watch.Protect(m.vertexAt, m.vertexBytes)) return nullptr;  // (before reading: a write from here on is seen)
    std::vector<Box> runs;
    runs.reserve((n + kRunTriangles * 3 - 1) / (kRunTriangles * 3));
    for (uint32_t i = 0; i < n; i += kRunTriangles * 3) {
      float l[3] = {INFINITY, INFINITY, INFINITY}, h[3] = {-INFINITY, -INFINITY, -INFINITY};
      Box b;
      for (uint32_t k = i; k < std::min(n, i + kRunTriangles * 3); k++) {
        const uint8_t* p = mem.Phys(m.vertexAt + (index_[k] - *lo) * 12);
        for (uint32_t c = 0; c < 3; c++) {
          uint32_t w;
          float v;
          memcpy(&w, p + c * 4, 4);
          w = GpuSwap32(w, f.endian());
          memcpy(&v, &w, 4);
          if (!(std::fabs(v) < 1e7f)) b.always = true;
          l[c] = std::min(l[c], v);
          h[c] = std::max(h[c], v);
        }
      }
      for (uint32_t c = 0; c < 3; c++) b.mid[c] = (l[c] + h[c]) / 2, b.half[c] = (h[c] - l[c]) / 2;
      runs.push_back(b);
    }
    m.runs = std::move(runs);
    m.retry = 0;
    return &m;
  }

  std::unordered_map<uint64_t, Mesh> meshes_;
  std::vector<uint16_t> index_;
};

}  // namespace gpu
