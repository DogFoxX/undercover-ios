#include "posix_compat.h"
#include "iso.h"


#include <cstring>

#include "log.h"

namespace ps {
namespace {
constexpr uint64_t kSector = 2048;
// Game partition offsets: XGD2, XGD3, XGD1 and plain XISO (rebuilt image).
constexpr uint64_t kBases[] = {0xFD90000ull, 0x2080000ull, 0x18300000ull, 0};
const char kMagic[] = "MICROSOFT*XBOX*MEDIA";

uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
uint16_t le16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

std::string baseName(const std::string& p) {
  auto i = p.find_last_of('/');
  return i == std::string::npos ? p : p.substr(i + 1);
}
}  // namespace

XdvdfsImage::~XdvdfsImage() {
  if (fd_ >= 0) close(fd_);
}

std::unique_ptr<XdvdfsImage> XdvdfsImage::Open(const std::string& path, std::string* err) {
  std::unique_ptr<XdvdfsImage> img(new XdvdfsImage());
  img->fd_ = open(path.c_str(), O_RDONLY);
  if (img->fd_ < 0) {
    if (err) *err = "cannot open file";
    return nullptr;
  }
  struct stat st {};
  fstat(img->fd_, &st);
  img->size_ = (uint64_t)st.st_size;
  for (uint64_t b : kBases) {
    uint8_t vd[0x20];
    if (b + 32 * kSector + sizeof vd > img->size_) continue;
    if (!img->ReadRaw(b + 32 * kSector, vd, sizeof vd)) continue;
    if (memcmp(vd, kMagic, 20) != 0) continue;
    img->base_ = b;
    img->rootSector_ = le32(vd + 20);
    img->rootSize_ = le32(vd + 24);
    return img;
  }
  if (err) *err = "not an Xbox 360 disc image";
  return nullptr;
}

bool XdvdfsImage::ReadRaw(uint64_t offset, void* dst, size_t len) const {
  uint8_t* p = static_cast<uint8_t*>(dst);
  while (len) {
    ssize_t n = pread(fd_, p, len, (off_t)offset);
    if (n <= 0) return false;
    p += n;
    offset += (uint64_t)n;
    len -= (size_t)n;
  }
  return true;
}

size_t XdvdfsImage::Read(const Entry& f, uint64_t offset, void* dst, size_t len) const {
  if (offset >= f.size) return 0;
  if (offset + len > f.size) len = (size_t)(f.size - offset);
  return ReadRaw(base_ + (uint64_t)f.sector * kSector + offset, dst, len) ? len : 0;
}

XdvdfsImage::Entry XdvdfsImage::Root() const {
  Entry e;
  e.sector = rootSector_;
  e.size = rootSize_;
  e.attr = 0x10;
  return e;
}

void XdvdfsImage::Walk(const std::vector<uint8_t>& t, uint32_t off, std::vector<Entry>* out, int depth) const {
  // Directory tables are binary trees; offsets are in 4-byte units.
  if (depth > 64 || off + 14 > t.size()) return;
  const uint8_t* e = t.data() + off;
  uint16_t left = le16(e), right = le16(e + 2);
  if (left == 0xFFFF && right == 0xFFFF) return;  // padding
  uint8_t nameLen = e[13];
  if (off + 14 + nameLen > t.size()) return;
  if (left) Walk(t, (uint32_t)left * 4, out, depth + 1);
  Entry en;
  en.sector = le32(e + 4);
  en.size = le32(e + 8);
  en.attr = e[12];
  en.name.assign(reinterpret_cast<const char*>(e + 14), nameLen);
  out->push_back(en);
  if (right) Walk(t, (uint32_t)right * 4, out, depth + 1);
}

std::vector<XdvdfsImage::Entry> XdvdfsImage::List(const Entry& dir) const {
  std::vector<Entry> out;
  if (!dir.isDir() || dir.size == 0 || dir.size > (64u << 20)) return out;
  std::vector<uint8_t> t(dir.size);
  if (!ReadRaw(base_ + (uint64_t)dir.sector * kSector, t.data(), t.size())) return out;
  Walk(t, 0, &out, 0);
  return out;
}

bool XdvdfsImage::Find(const std::string& path, Entry* out) const {
  Entry cur = Root();
  size_t pos = 0;
  while (pos <= path.size()) {
    size_t slash = path.find_first_of("/\\", pos);
    std::string part = path.substr(pos, slash == std::string::npos ? std::string::npos : slash - pos);
    pos = slash == std::string::npos ? path.size() + 1 : slash + 1;
    if (part.empty()) continue;
    bool found = false;
    for (const Entry& e : List(cur)) {
      if (strcasecmp(e.name.c_str(), part.c_str()) == 0) {
        cur = e;
        found = true;
        break;
      }
    }
    if (!found) return false;
  }
  *out = cur;
  return true;
}

bool ParseXexIds(const uint8_t* d, size_t n, uint32_t* titleId, uint32_t* mediaId, uint32_t* region,
                 uint32_t* entryPoint, uint32_t* baseAddr) {
  if (n < 24 || memcmp(d, "XEX2", 4) != 0) return false;
  uint32_t secOff = be32(d + 16), count = be32(d + 20);
  bool haveExec = false;
  for (uint32_t i = 0; i < count && 24 + i * 8 + 8 <= n; i++) {
    uint32_t key = be32(d + 24 + i * 8), val = be32(d + 28 + i * 8);
    if (key == 0x00040006 && val + 24 <= n) {  // execution info
      *mediaId = be32(d + val);
      *titleId = be32(d + val + 12);
      haveExec = true;
    } else if (key == 0x00010100 && entryPoint) {
      *entryPoint = val;
    } else if (key == 0x00010201 && baseAddr) {
      *baseAddr = val;
    }
  }
  if (secOff + 0x17C <= n) *region = be32(d + secOff + 0x178);
  return haveExec;
}

GameIsoInfo InspectGameIso(const std::string& path) {
  GameIsoInfo info;
  info.path = path;
  info.fileName = baseName(path);
  struct stat st {};
  if (stat(path.c_str(), &st) == 0) info.fileSize = (uint64_t)st.st_size;

  std::string err;
  auto img = XdvdfsImage::Open(path, &err);
  if (!img) {
    info.reason = err;
    return info;
  }
  XdvdfsImage::Entry xex;
  if (!img->Find("default.xex", &xex)) {
    info.reason = "default.xex not found on disc";
    return info;
  }
  std::vector<uint8_t> hdr(std::min<uint32_t>(xex.size, 0x10000));
  img->Read(xex, 0, hdr.data(), hdr.size());
  uint32_t ep = 0, base = 0;
  if (!ParseXexIds(hdr.data(), hdr.size(), &info.titleId, &info.mediaId, &info.region, &ep, &base)) {
    info.reason = "default.xex is not a valid XEX2";
    return info;
  }
  info.readable = true;
  if (info.titleId != kTitleId) {
    info.reason = "not Need for Speed Undercover";
  } else if (info.mediaId != kUsMediaId || !(info.region & kRegionNtscU)) {
    info.reason = "not the US release";
  } else {
    info.isUS = true;
  }
  PS_LOG("iso", "%s: base=0x%llx title=%08X media=%08X region=%08X entry=%08X image=%08X -> %s",
         info.fileName.c_str(), (unsigned long long)img->partitionBase(), info.titleId, info.mediaId, info.region, ep,
         base, info.isUS ? "US OK" : info.reason.c_str());
  return info;
}

}  // namespace ps
