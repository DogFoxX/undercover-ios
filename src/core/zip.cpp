#include "posix_compat.h"
#include "zip.h"

#include <zlib.h>

#include <cstring>
#include <ctime>

namespace {
// DOS date/time of a Unix time, in local time (as zip tools expect).
void ToDos(int64_t t, uint16_t* time, uint16_t* date) {
  time_t tt = (time_t)t;
  struct tm lt {};
  localtime_r(&tt, &lt);
  if (lt.tm_year < 80) { *time = 0; *date = 0x21; return; }
  *time = (uint16_t)(lt.tm_hour << 11 | lt.tm_min << 5 | lt.tm_sec / 2);
  *date = (uint16_t)((lt.tm_year - 80) << 9 | (lt.tm_mon + 1) << 5 | lt.tm_mday);
}

int64_t FromDos(uint16_t time, uint16_t date) {
  if (date == 0 || date == 0x21) return 0;  // unset (1980-01-01)
  struct tm lt {};
  lt.tm_year = (date >> 9) + 80;
  lt.tm_mon = ((date >> 5) & 15) - 1;
  lt.tm_mday = date & 31;
  lt.tm_hour = time >> 11;
  lt.tm_min = (time >> 5) & 63;
  lt.tm_sec = (time & 31) * 2;
  lt.tm_isdst = -1;
  return (int64_t)mktime(&lt);
}
}  // namespace

namespace ps {
namespace {
uint16_t le16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
uint64_t le64(const uint8_t* p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
void put16(std::vector<uint8_t>& b, uint16_t v) { b.push_back(v & 0xFF); b.push_back(v >> 8); }
void put32(std::vector<uint8_t>& b, uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((v >> (8 * i)) & 0xFF); }
}  // namespace

ZipReader::~ZipReader() {
  if (fd_ >= 0) close(fd_);
}

bool ZipReader::readAt(uint64_t off, void* dst, size_t n) const {
  uint8_t* p = static_cast<uint8_t*>(dst);
  while (n) {
    ssize_t r = pread(fd_, p, n, (off_t)off);
    if (r <= 0) return false;
    p += r;
    off += (uint64_t)r;
    n -= (size_t)r;
  }
  return true;
}

std::unique_ptr<ZipReader> ZipReader::Open(const std::string& path, std::string* err) {
  std::unique_ptr<ZipReader> z(new ZipReader());
  z->fd_ = open(path.c_str(), O_RDONLY);
  if (z->fd_ < 0) {
    if (err) *err = "cannot open zip";
    return nullptr;
  }
  struct stat st {};
  fstat(z->fd_, &st);
  z->size_ = (uint64_t)st.st_size;

  // Locate the end-of-central-directory record in the trailing 64 KiB.
  size_t tail = (size_t)std::min<uint64_t>(z->size_, 0x10000 + 22);
  std::vector<uint8_t> t(tail);
  if (tail < 22 || !z->readAt(z->size_ - tail, t.data(), tail)) {
    if (err) *err = "not a zip file";
    return nullptr;
  }
  long eocd = -1;
  for (long i = (long)tail - 22; i >= 0; i--)
    if (le32(&t[i]) == 0x06054b50) { eocd = i; break; }
  if (eocd < 0) {
    if (err) *err = "not a zip file";
    return nullptr;
  }
  uint64_t count = le16(&t[eocd + 10]);
  uint64_t cdSize = le32(&t[eocd + 12]);
  uint64_t cdOff = le32(&t[eocd + 16]);
  uint64_t eocdAbs = z->size_ - tail + (uint64_t)eocd;
  if ((count == 0xFFFF || cdOff == 0xFFFFFFFF) && eocdAbs >= 20) {
    uint8_t loc[20];
    if (z->readAt(eocdAbs - 20, loc, 20) && le32(loc) == 0x07064b50) {
      uint8_t z64[56];
      if (z->readAt(le64(loc + 8), z64, 56) && le32(z64) == 0x06064b50) {
        count = le64(z64 + 32);
        cdSize = le64(z64 + 40);
        cdOff = le64(z64 + 48);
      }
    }
  }
  if (cdOff + cdSize > z->size_ || cdSize > (256u << 20)) {
    if (err) *err = "corrupt zip directory";
    return nullptr;
  }
  std::vector<uint8_t> cd(cdSize);
  if (!z->readAt(cdOff, cd.data(), cd.size())) {
    if (err) *err = "cannot read zip directory";
    return nullptr;
  }
  size_t p = 0;
  for (uint64_t i = 0; i < count && p + 46 <= cd.size(); i++) {
    if (le32(&cd[p]) != 0x02014b50) break;
    Entry e;
    e.method = le16(&cd[p + 10]);
    e.crc = le32(&cd[p + 16]);
    e.mtime = FromDos(le16(&cd[p + 12]), le16(&cd[p + 14]));
    e.compSize = le32(&cd[p + 20]);
    e.size = le32(&cd[p + 24]);
    uint16_t nl = le16(&cd[p + 28]), xl = le16(&cd[p + 30]), cl = le16(&cd[p + 32]);
    e.localOffset = le32(&cd[p + 42]);
    if (p + 46 + nl + xl + cl > cd.size()) break;
    e.name.assign(reinterpret_cast<const char*>(&cd[p + 46]), nl);
    for (char& c : e.name) if (c == '\\') c = '/';
    // zip64 extra field: values present only for fields saturated above.
    size_t x = p + 46 + nl, xe = x + xl;
    while (x + 4 <= xe) {
      uint16_t id = le16(&cd[x]), sz = le16(&cd[x + 2]);
      if (id == 0x0001) {
        size_t q = x + 4;
        if (e.size == 0xFFFFFFFF && q + 8 <= x + 4 + sz) { e.size = le64(&cd[q]); q += 8; }
        if (e.compSize == 0xFFFFFFFF && q + 8 <= x + 4 + sz) { e.compSize = le64(&cd[q]); q += 8; }
        if (e.localOffset == 0xFFFFFFFF && q + 8 <= x + 4 + sz) { e.localOffset = le64(&cd[q]); q += 8; }
      }
      x += 4 + sz;
    }
    z->entries_.push_back(e);
    p += 46 + nl + xl + cl;
  }
  return z;
}

bool ZipReader::Stream(const Entry& e, const std::function<bool(const uint8_t*, size_t)>& sink, std::string* err) const {
  uint8_t lh[30];
  if (!readAt(e.localOffset, lh, 30) || le32(lh) != 0x04034b50) {
    if (err) *err = "bad local header";
    return false;
  }
  uint64_t off = e.localOffset + 30 + le16(lh + 26) + le16(lh + 28);
  if (off + e.compSize > size_) {
    if (err) *err = "entry beyond end of zip";
    return false;
  }
  constexpr size_t kChunk = 1 << 20;
  std::vector<uint8_t> in(kChunk);
  uint64_t left = e.compSize;
  if (e.method == 0) {
    while (left) {
      size_t n = (size_t)std::min<uint64_t>(left, kChunk);
      if (!readAt(off, in.data(), n)) { if (err) *err = "read failed"; return false; }
      if (!sink(in.data(), n)) return true;
      off += n;
      left -= n;
    }
    return true;
  }
  if (e.method != 8) {
    if (err) *err = "unsupported compression (use Store or Deflate)";
    return false;
  }
  z_stream zs{};
  if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;
  std::vector<uint8_t> out(kChunk);
  int rc = Z_OK;
  bool ok = true;
  while (rc != Z_STREAM_END) {
    if (zs.avail_in == 0) {
      if (!left) { ok = false; break; }
      size_t n = (size_t)std::min<uint64_t>(left, kChunk);
      if (!readAt(off, in.data(), n)) { ok = false; break; }
      off += n;
      left -= n;
      zs.next_in = in.data();
      zs.avail_in = (uInt)n;
    }
    zs.next_out = out.data();
    zs.avail_out = (uInt)out.size();
    rc = inflate(&zs, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_STREAM_END) { ok = false; break; }
    size_t produced = out.size() - zs.avail_out;
    if (produced && !sink(out.data(), produced)) break;
  }
  inflateEnd(&zs);
  if (!ok && err) *err = "corrupt deflate data";
  return ok;
}

std::vector<uint8_t> ZipReader::ReadPrefix(const Entry& e, size_t n) const {
  std::vector<uint8_t> r;
  Stream(e, [&](const uint8_t* d, size_t k) {
    size_t take = std::min(k, n - r.size());
    r.insert(r.end(), d, d + take);
    return r.size() < n;
  }, nullptr);
  return r;
}

bool ZipReader::ExtractTo(const Entry& e, const std::string& dst, std::string* err,
                          const std::function<void(uint64_t)>& progress) const {
  FILE* f = fopen(dst.c_str(), "wb");
  if (!f) {
    if (err) *err = "cannot create " + dst;
    return false;
  }
  uint64_t done = 0;
  uLong crc = crc32(0, nullptr, 0);
  bool wrote = true;
  bool ok = Stream(e, [&](const uint8_t* d, size_t n) {
    if (fwrite(d, 1, n, f) != n) { wrote = false; return false; }
    crc = crc32(crc, d, (uInt)n);
    done += n;
    if (progress) progress(done);
    return true;
  }, err);
  fclose(f);
  if (ok && wrote && (done != e.size || crc != e.crc)) {
    ok = false;
    if (err) *err = "checksum mismatch";
  }
  if (!wrote && err) *err = "write failed (storage full?)";
  if (!ok || !wrote) unlink(dst.c_str());
  return ok && wrote;
}

// ---------------------------------------------------------------- writer

ZipWriter::ZipWriter(const std::string& path) { f_ = fopen(path.c_str(), "wb"); }
ZipWriter::~ZipWriter() {
  if (f_) fclose(f_);
}


bool ZipWriter::putEntry(const std::string& name, int64_t mtime,
                         const std::function<bool(const std::function<bool(const void*, size_t)>&)>& gen) {
  // First pass computes CRC and size, second pass writes data (stored).
  uLong crc = crc32(0, nullptr, 0);
  uint64_t size = 0;
  if (!gen([&](const void* d, size_t n) { crc = crc32(crc, (const Bytef*)d, (uInt)n); size += n; return true; }))
    return false;
  if (size >= 0xFFFFFFFFull) return false;
  Rec r{name, (uint32_t)crc, size, (uint64_t)ftello(f_), 0, 0x21};
  ToDos(mtime, &r.dosTime, &r.dosDate);
  std::vector<uint8_t> h;
  put32(h, 0x04034b50); put16(h, 20); put16(h, 0x0800); put16(h, 0); put16(h, r.dosTime); put16(h, r.dosDate);
  put32(h, r.crc); put32(h, (uint32_t)size); put32(h, (uint32_t)size);
  put16(h, (uint16_t)name.size()); put16(h, 0);
  h.insert(h.end(), name.begin(), name.end());
  if (fwrite(h.data(), 1, h.size(), f_) != h.size()) return false;
  if (!gen([&](const void* d, size_t n) { return fwrite(d, 1, n, f_) == n; })) return false;
  recs_.push_back(r);
  return true;
}

bool ZipWriter::AddBytes(const std::string& name, const void* data, size_t n) {
  if (!f_) return false;
  return putEntry(name, (int64_t)time(nullptr),
                  [&](const std::function<bool(const void*, size_t)>& out) { return out(data, n); });
}

bool ZipWriter::AddFile(const std::string& name, const std::string& src) {
  if (!f_) return false;
  struct stat st {};
  int64_t mtime = stat(src.c_str(), &st) == 0 ? (int64_t)st.st_mtime : (int64_t)time(nullptr);
  return putEntry(name, mtime, [&](const std::function<bool(const void*, size_t)>& out) {
    FILE* in = fopen(src.c_str(), "rb");
    if (!in) return false;
    std::vector<uint8_t> buf(1 << 20);
    size_t n;
    bool ok = true;
    while (ok && (n = fread(buf.data(), 1, buf.size(), in)) > 0) ok = out(buf.data(), n);
    fclose(in);
    return ok;
  });
}

bool ZipWriter::Finish() {
  if (!f_) return false;
  uint64_t cdStart = (uint64_t)ftello(f_);
  std::vector<uint8_t> c;
  for (const Rec& r : recs_) {
    put32(c, 0x02014b50); put16(c, 20); put16(c, 20); put16(c, 0x0800); put16(c, 0); put16(c, r.dosTime);
    put16(c, r.dosDate);
    put32(c, r.crc); put32(c, (uint32_t)r.size); put32(c, (uint32_t)r.size);
    put16(c, (uint16_t)r.name.size()); put16(c, 0); put16(c, 0); put16(c, 0); put16(c, 0); put32(c, 0);
    put32(c, (uint32_t)r.offset);
    c.insert(c.end(), r.name.begin(), r.name.end());
  }
  put32(c, 0x06054b50); put16(c, 0); put16(c, 0); put16(c, (uint16_t)recs_.size()); put16(c, (uint16_t)recs_.size());
  put32(c, (uint32_t)(c.size() - 0)); put32(c, (uint32_t)cdStart); put16(c, 0);
  // fix central directory size (excludes the 22-byte EOCD itself)
  uint32_t cdSize = (uint32_t)(c.size() - 22);
  for (int i = 0; i < 4; i++) c[c.size() - 22 + 12 + i] = (cdSize >> (8 * i)) & 0xFF;
  bool ok = fwrite(c.data(), 1, c.size(), f_) == c.size();
  ok = (fclose(f_) == 0) && ok;
  f_ = nullptr;
  return ok;
}

}  // namespace ps
