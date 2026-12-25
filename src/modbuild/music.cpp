#include "music.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "db.h"
#include "sounds.h"

namespace modbuild {
namespace {
constexpr size_t kPieces = 51, kEntry = 28;  // the disc's; an entry of the .MUS's list, from byte 40 on
constexpr uint32_t kDiscHead = 0x930;
uint32_t Be(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint32_t Swap16(uint32_t v) { return (v & 0xFF) << 8 | (v >> 8 & 0xFF); }
}  // namespace

bool MoreSongs(const Bytes& map, const Bytes& music, uint64_t from, const GameDisc& g, FilePack* out, Log& log, std::string* why) {
  auto no = [&](const char* w) { return *why = w, false; };
  const Bytes disc = g.Read("SOUND\\PFDATA\\NFS09RC.MPF");
  Bytes head;
  if (disc.size() < 72 || map.size() < 72 || disc.size() % 4 || map.size() % 4 || !g.ReadPart("SOUND\\PFDATA\\NFS09RC.MUS", 0, kDiscHead, &head)) return no("the music isn't as expected");
  std::vector<uint32_t> d(disc.size() / 4), m(map.size() / 4);
  for (size_t i = 0; i < d.size(); i++) d[i] = Be(&disc[i * 4]);
  memcpy(m.data(), map.data(), map.size());
  // The map's seven parts: the nodes' places, nodes, the events' places, events, three small ones, pieces (place / 128, ms).
  auto at = [](const std::vector<uint32_t>& v, size_t i) { return size_t((v[5 + i]) / 4); };
  size_t D[10], M[10];
  for (size_t i = 0; i < 10; i++) {
    D[i] = at(d, i), M[i] = at(m, i);
    if (D[i] > d.size() || M[i] > m.size() || (i && (D[i] < D[i - 1] || M[i] < M[i - 1]))) return no("the music's map isn't as expected");
  }
  if (D[9] != d.size() || M[9] != m.size() || D[9] - D[8] != kPieces * 2) return no("the music's map isn't as expected");
  const uint32_t nodes = d[4], more = m[4] >> 16, pieces = uint32_t(M[9] - M[8]) / 2;
  auto place = [](const std::vector<uint32_t>& v, size_t part, size_t i, bool big) { return size_t(v[part + i / 2] >> ((i & 1) == big ? 0 : 16) & 0xFFFF); };
  if (more <= nodes || pieces <= kPieces || pieces > 80 || (more + 1) / 2 != M[1] - M[0]) return no("no new songs in the music's map");
  for (uint32_t i = 0; i < nodes; i++)
    if (place(d, D[0], i, true) - D[1] != place(m, M[0], i, false) - M[1]) return no("the music's map differs");

  std::vector<uint32_t> r = m;  // (as large as the mod's)
  r[0] = d[0], r[1] = d[1], r[2] = d[2], r[3] = (d[3] & 0xFFFFFF00) | m[3] >> 24, r[4] = more;
  for (size_t p : {size_t(0), size_t(2)})
    for (size_t i = M[p]; i < M[p + 1]; i++) r[i] = m[i] << 16 | m[i] >> 16;
  std::copy(d.begin() + D[1], d.begin() + D[2], r.begin() + M[1]);
  size_t differ = 0;
  for (uint32_t i = 0; i < more; i++) {
    const size_t a = place(m, M[0], i, false), z = i + 1 < more ? place(m, M[0], i + 1, false) : M[2];
    if (a < M[1] || z > M[2] || z < a + 4) return no("a node of another kind");
    for (size_t k = a; k < z; k++) {
      const uint32_t v = m[k], hi = v >> 16;
      uint32_t w = (v & 0xFF) << 24 | (v >> 8 & 0xFF) << 16 | hi;
      if (k == a) w = v << 16 | (hi & 0x7FF) << 5 | hi >> 11;
      else if (k == a + 1) {
        w = v == 0x01101000 ? 0x8101 : v == 0x01100000 ? 0x101 : v == 0x01401000 ? 0x8401 : v == 0x01102000 ? 0x10101 : v == 0x01126000 ? 0x31101 : v == 0x0112C000 ? 0x61101 : 0;
        if (!w) return no("a node of another kind");
      } else if (k == a + 2) w = v << 16 | hi >> 4;
      else if (k == a + 3) w = v << 8 | v >> 24;
      if (i >= nodes) r[k] = w;
      else differ += r[k] != w;
    }
  }
  // The new events are like the disc's last one (a licensed song), but for their own number and their first node.
  const size_t events = D[4] - D[3], last = 11;
  if (events < last || (M[4] - M[3] - events) != (more - nodes) / 3 * last) return no("the music's events aren't as expected");
  std::copy(d.begin() + D[3], d.begin() + D[4], r.begin() + M[3]);
  for (size_t a = M[3] + events; a < M[4]; a += last)
    for (size_t k = 0; k < last; k++) {
      const uint32_t v = m[a + k];
      if (k != 3 && k != 10 && v != m[M[3] + events - last + k]) return no("an event of another kind");
      r[a + k] = k == 3 ? v << 8 | v >> 24 : k == 10 ? v << 16 | Swap16(v >> 16) : d[D[4] - last + k];
    }

  // The .MUS's head: the list, then 16 bytes for each piece. It grows into the first piece, which moves to the end.
  const uint32_t heads = (40 + pieces * uint32_t(kEntry) + 15) / 16, size = (heads * 16 + pieces * 16 + 127) & ~127u;
  Bytes h(size), tail;
  auto put = [](uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 24), p[1] = uint8_t(v >> 16), p[2] = uint8_t(v >> 8), p[3] = uint8_t(v); };
  memcpy(h.data(), head.data(), 40), h[4] = uint8_t(pieces);
  std::copy(d.begin() + D[8], d.end(), r.begin() + M[8]);
  auto close = [&] { tail.resize((tail.size() + 127) & ~size_t(127)); };
  for (uint32_t i = 0; i < kPieces; i++) {
    uint8_t* e = &h[40 + i * kEntry];
    memcpy(e, &head[40 + i * kEntry], kEntry);
    const uint32_t from16 = Be(e + 8) * 16;
    if (Be(e + 4) != i << 16 || from16 + 16 > head.size() || Be(e + 12) != d[D[8] + 2 * i]) return no("the music's list isn't as expected");
    memcpy(&h[(heads + i) * 16], &head[from16], 16);
    put(e + 8, heads + i);
    if (Be(e + 12) * 128 >= size) continue;
    Bytes first;
    if (!g.ReadPart("SOUND\\PFDATA\\NFS09RC.MUS", uint64_t(Be(e + 12)) * 128, Be(e + 20), &first)) return no("the music can't be read");
    r[M[8] + 2 * i] = uint32_t((kMusicAt + tail.size()) / 128), put(e + 12, r[M[8] + 2 * i]);
    tail.insert(tail.end(), first.begin(), first.end()), close();
  }
  for (uint32_t i = kPieces; i < pieces; i++) {
    const uint64_t a = uint64_t(m[M[8] + 2 * i]) * 128, z = i + 1 < pieces ? uint64_t(m[M[8] + 2 * i + 2]) * 128 : from + music.size();
    if (a < from || z < a || z > from + music.size()) return no("a song isn't in the music");
    // (its header in the mod's file isn't kept: two channels, 48000 Hz, and as many samples as its blocks say)
    uint32_t samples = 0;
    for (uint64_t o = a; o + 8 <= z;) {
      const uint8_t* p = &music[size_t(o - from)];
      samples += Be(p + 4);
      if (Be(p) >> 31 || (Be(p) & 0xFFFFFF) < 8) break;
      o += Be(p) & 0xFFFFFF;
    }
    Bytes song;
    if (!Song(&music[size_t(a - from)], size_t(z - a), 48000, samples, &song, why)) return false;
    r[M[8] + 2 * i] = uint32_t((kMusicAt + tail.size()) / 128);
    uint8_t* e = &h[40 + i * kEntry];
    put(e, Be(&h[40]) + i), put(e + 4, i << 16), put(e + 8, heads + i), put(e + 12, r[M[8] + 2 * i]), put(e + 16, Be(&h[56])), put(e + 20, uint32_t(song.size()));
    put(&h[(heads + i) * 16], 0x0404BB80), put(&h[(heads + i) * 16 + 4], 0x40000000 | samples);
    tail.insert(tail.end(), song.begin(), song.end()), close();
  }
  // The list goes by place: the game takes the first piece in it that isn't before the one it wants (8297CC38). Out of order, the
  // first piece, now behind the disc's others, was what it found for each of those. (By their number, +4, it looks at all.)
  std::vector<Bytes> list;
  for (uint32_t i = 0; i < pieces; i++) list.emplace_back(h.begin() + 40 + i * kEntry, h.begin() + 40 + (i + 1) * kEntry);
  std::stable_sort(list.begin(), list.end(), [](const Bytes& a, const Bytes& b) { return Be(&a[12]) < Be(&b[12]); });
  for (uint32_t i = 0; i < pieces; i++) memcpy(&h[40 + i * kEntry], list[i].data(), kEntry);
  // The small parts: places, and the .MUS's name and how long its head is.
  for (size_t i = M[4]; i < M[8]; i++) r[i] = m[i];
  if (D[8] - D[4] != M[8] - M[4] || Be(&map[(M[8] - 3) * 4]) != d[D[8] - 3] || d[D[8] - 2] != kDiscHead) return no("the music's map isn't as expected");
  r[M[8] - 3] = d[D[8] - 3];
  r[M[8] - 2] = size;
  Bytes b(r.size() * 4);
  for (size_t i = 0; i < r.size(); i++) put(&b[i * 4], r[i]);
  log("music: %u songs more, %zu of the disc's nodes differ, %.0f MB", pieces - uint32_t(kPieces), differ, double(tail.size()) / (1 << 20));
  if (!out->Add("sound\\pfdata\\nfs09rc.mpf", b.data(), b.size()) || !out->Add("music\\head", h.data(), h.size()) || !out->Add("music\\tail", tail.data(), tail.size())) return no("can't write the mod's files (is the storage full?)");
  return true;
}

}  // namespace modbuild
