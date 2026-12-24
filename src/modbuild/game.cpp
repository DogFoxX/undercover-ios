#include "game.h"

#include <algorithm>
#include <cstring>

#include "../runtime/packages.h"
#include "db.h"

namespace modbuild {

Bytes Unpack(const uint8_t* d, size_t n) {
  if (n < 16 || memcmp(d, "JDLZ", 4)) return Bytes(d, d + n);
  uint32_t size, in;
  memcpy(&size, d + 8, 4), memcpy(&in, d + 12, 4);
  if (in > n) in = uint32_t(n);
  if (size > (256u << 20)) return {};
  Bytes o;
  o.reserve(size);
  uint32_t f1 = 1, f2 = 1;
  for (size_t i = 16; i < in && o.size() < size;) {
    if (f1 == 1) f1 = d[i++] | 0x100;
    if (i < in && f2 == 1) f2 = d[i++] | 0x100;
    if (i >= in) break;
    if (f1 & 1) {
      if (i + 1 >= in) break;
      const uint32_t a = d[i], b = d[i + 1];
      const uint32_t len = f2 & 1 ? (b | (a & 0xF0) << 4) + 3 : (a & 0x1F) + 3, dist = f2 & 1 ? (a & 0xF) + 1 : (b | (a & 0xE0) << 3) + 17;
      i += 2, f2 >>= 1;
      if (dist > o.size()) return {};
      for (uint32_t k = 0; k < len; k++) o.push_back(o[o.size() - dist]);
    } else {
      o.push_back(d[i++]);
    }
    f1 >>= 1;
  }
  if (o.size() < size) return {};
  o.resize(size);
  return o;
}

uint32_t GameDisc::Hash(const std::string& name) { return FileHash(name); }

GameDisc::~GameDisc() = default;

std::unique_ptr<GameDisc> GameDisc::Open(const std::string& iso, std::string* err, const std::string& dlc) {
  auto g = std::make_unique<GameDisc>();
  if (!(g->image_ = ps::XdvdfsImage::Open(iso, err))) return nullptr;
  ps::XdvdfsImage::Entry dir, list;
  if (!g->image_->Find("NFS", &dir) || !g->image_->Find("NFS/ZDIR.BIN", &list)) return *err = "the game's files aren't on the disc image", nullptr;
  for (const auto& e : g->image_->List(dir))
    if (e.name.size() > 2 && isdigit(uint8_t(e.name[0])) && isdigit(uint8_t(e.name[1]))) g->archives_[uint32_t(atoi(e.name.substr(0, 2).c_str()))] = e;
  std::vector<uint32_t> z(list.size / 4);
  if (g->image_->Read(list, 0, z.data(), z.size() * 4) != z.size() * 4) return *err = "the disc image can't be read", nullptr;
  for (size_t i = 0; i + 6 <= z.size(); i += 6) g->files_.emplace(z[i], Place{z[i + 1], z[i + 2], z[i + 4]});
  if (dlc.empty()) return g;

  // The pack has a list for each region's disc, and one archive of its own: the list that fits this disc.
  if (!(g->pack_ = rt::StfsPackage::Open(dlc, err))) return nullptr;
  size_t best = 0;
  std::vector<uint32_t> right;
  for (int i : g->pack_->List(-1)) {
    const auto& e = g->pack_->entry(i);
    if (e.name == "50BOOST.BIN") g->packFile_ = i;
    if (e.name.compare(0, 4, "ZDIR")) continue;
    std::vector<uint32_t> q(size_t(e.size / 4));
    if (g->pack_->Read(i, 0, q.data(), q.size() * 4) != q.size() * 4) continue;
    size_t same = 0;
    for (size_t k = 0; k + 6 <= q.size(); k += 6)
      if (auto f = g->files_.find(q[k]); f != g->files_.end() && f->second.archive == q[k + 1] && f->second.sector == q[k + 2]) same++;
    if (same > best) best = same, right = std::move(q);
  }
  if (g->packFile_ < 0 || right.empty()) return *err = "the Challenge Series Expansion can't be read", nullptr;
  uint32_t last = 0;
  for (auto& [n, a] : g->archives_) last = std::max(last, n);
  for (size_t k = 0; k + 6 <= right.size(); k += 6)
    if (right[k + 1] > last) g->packArchive_ = right[k + 1], g->files_[right[k]] = Place{right[k + 1], right[k + 2], right[k + 4]};
  return g;
}
uint32_t GameDisc::Size(const std::string& name) const {
  auto f = files_.find(Hash(name));
  return f == files_.end() ? 0 : f->second.size;
}
bool GameDisc::ReadAt(const Place& p, uint64_t off, size_t n, uint8_t* out) const {
  off += uint64_t(p.sector) * 2048;
  if (p.archive == packArchive_) return pack_->Read(packFile_, off, out, n) == n;
  auto a = archives_.find(p.archive);
  return a != archives_.end() && image_->Read(a->second, off, out, n) == n;
}
bool GameDisc::ReadPart(const std::string& name, uint64_t off, size_t n, Bytes* out) const {
  auto f = files_.find(Hash(name));
  if (f == files_.end() || off > f->second.size || n > f->second.size - off) return false;
  return out->resize(n), ReadAt(f->second, off, n, out->data());
}
Bytes GameDisc::Read(const std::string& name, bool unpack) const {
  auto f = files_.find(Hash(name));
  if (f == files_.end()) return {};
  Bytes b(f->second.size);
  if (!ReadAt(f->second, 0, b.size(), b.data())) return {};
  return unpack ? Unpack(b.data(), b.size()) : b;
}

}  // namespace modbuild
