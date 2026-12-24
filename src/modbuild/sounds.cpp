#include "sounds.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

extern "C" {
#include "libavcodec/avcodec.h"
}

namespace modbuild {
namespace {

uint32_t Le32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}
uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
void Put32(Bytes* o, uint32_t v) { o->insert(o->end(), {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}); }

struct Bits {
  const uint8_t* d;
  size_t n, p = 0;
  uint32_t Get(int k) {
    uint32_t v = 0;
    for (; k--; p++) v = v << 1 | (p < n * 8 ? d[p >> 3] >> (7 - (p & 7)) & 1 : 0);
    return v;
  }
};
struct BitsOut {
  Bytes b;
  size_t p = 0;
  void Put(uint32_t v, int k) {
    while (k--) {
      if ((p >> 3) >= b.size()) b.push_back(0);
      if (v >> k & 1) b[p >> 3] |= 0x80 >> (p & 7);
      p++;
    }
  }
};

// One half of an MPEG frame, as EA stores it.
struct Granule {
  int rate = 0, mode = 0, more = 0, half = 0;
  int scfsi[2] = {}, size[2] = {};  // of each channel
  uint64_t side[2] = {};
  size_t at = 0;  // of its data, in bits: one channel's after the other
  std::vector<int16_t> pcm;  // (stereo: by turns)
  int channels() const { return mode == 3 ? 1 : 2; }
};
bool Read(const Bytes& d, size_t* o, Granule* g) {
  if (*o >= d.size()) return false;
  Bits b{&d[*o], d.size() - *o};
  const uint32_t pcm = b.Get(8);
  if ((pcm && pcm != 0xEE) || b.Get(2) != 3) return false;  // MPEG 1
  g->rate = int(b.Get(2));
  g->mode = int(b.Get(2)), g->more = int(b.Get(2)), g->half = int(b.Get(1));
  const int ch = g->channels();
  for (int c = 0; g->half && c < ch; c++) g->scfsi[c] = int(b.Get(4));
  for (int c = 0; c < ch; c++) g->size[c] = int(b.Get(12)), g->side[c] = uint64_t(b.Get(24)) << 23, g->side[c] |= b.Get(23);
  g->at = *o * 8 + b.p, b.p += g->size[0] + g->size[1];
  size_t e = *o + (b.p + 7) / 8;
  if (pcm) {
    if (e + 8 > d.size()) return false;
    const size_t n = (size_t(d[e + 2]) << 8 | d[e + 3]) * ch;
    e += 8;
    if (e + 2 * n > d.size()) return false;
    for (size_t i = 0; i < n; i++) g->pcm.push_back(int16_t(d[e + 2 * i] << 8 | d[e + 2 * i + 1]));
    e += 2 * n;
  }
  if (e > d.size()) return false;
  return *o = e, true;
}

bool DecodeMp3(const std::vector<Bytes>& frames, std::vector<int16_t>* out) {
  const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_MP3);
  AVCodecContext* c = codec ? avcodec_alloc_context3(codec) : nullptr;
  AVPacket* p = av_packet_alloc();
  AVFrame* f = av_frame_alloc();
  bool ok = c && p && f && avcodec_open2(c, codec, nullptr) >= 0;
  auto take = [&] {
    while (avcodec_receive_frame(c, f) == 0) {
      const float* s = reinterpret_cast<const float*>(f->data[0]);
      if (f->format != AV_SAMPLE_FMT_FLTP && f->format != AV_SAMPLE_FMT_FLT) return void(ok = false);
      const int ch = f->ch_layout.nb_channels;
      if (ch == 2 && f->format != AV_SAMPLE_FMT_FLTP) return void(ok = false);
      auto put = [&](float v) { out->push_back(int16_t(std::clamp(lrintf(v * 32768.f), -32768l, 32767l))); };
      for (int i = 0; i < f->nb_samples; i++) {
        put(s[i]);
        if (ch == 2) put(reinterpret_cast<const float*>(f->data[1])[i]);
      }
    }
  };
  for (const Bytes& b : frames) {
    if (!ok || av_new_packet(p, int(b.size())) < 0) {
      ok = false;
      break;
    }
    memcpy(p->data, b.data(), b.size());
    ok = avcodec_send_packet(c, p) >= 0;
    av_packet_unref(p);
    if (ok) take();
  }
  if (ok) avcodec_send_packet(c, nullptr), take();
  av_frame_free(&f), av_packet_free(&p), avcodec_free_context(&c);
  return ok;
}

// EA's Layer 3: `count` samples of each channel.
bool DecodeEl3(const Bytes& d, uint32_t rate, int channels, size_t count, std::vector<int16_t>* out) {
  std::vector<Granule> g;
  for (size_t o = 0; o < d.size();) {
    if (!d[o] && (d.size() - o < 8 || !d[o + 1]) && std::all_of(d.begin() + o, d.end(), [](uint8_t v) { return !v; })) break;
    Granule q;
    if (!Read(d, &o, &q) || q.half != int(g.size() & 1) || (!g.empty() && q.rate != g[0].rate) || q.channels() != channels) return false;
    g.push_back(std::move(q));
  }
  if (g.size() < 2 || g[1].pcm.empty()) return false;
  if (g.size() & 1) {
    Granule last;
    last.half = 1, last.rate = g[0].rate, last.mode = g.back().mode, last.more = g.back().more, g.push_back(last);
  }
  constexpr uint32_t kRates[] = {44100, 48000, 32000, 0};
  const uint32_t r = kRates[g[0].rate];
  if (r != rate) return false;
  // As MP3 frames of the largest kind. EA's may be larger: then the data starts in the frames before (up to 511 bytes back).
  const size_t n = 144 * 320000 / r, fixed = channels == 1 ? 21 : 36, room = n - fixed;
  std::vector<Bytes> frames(g.size() / 2 + 1, Bytes(n));  // (the last one is empty)
  Bits src{d.data(), d.size()};
  size_t end = 0;  // of the data so far, the frames' fixed parts not counted
  for (size_t i = 0; i < g.size(); i += 2) {
    const size_t own = i / 2 * room, begin = std::max(end, own > 511 ? own - 511 : 0);
    BitsOut b, data;
    b.Put(0xFFFBE000 | g[0].rate << 10 | g[i].mode << 6 | g[i].more << 4, 32), b.Put(uint32_t(own - std::min(own, begin)), 9), b.Put(0, channels == 1 ? 5 : 3);
    for (int c = 0; c < channels; c++) b.Put(g[i + 1].scfsi[c], 4);
    for (int k = 0; k < 2; k++)
      for (int c = 0; c < channels; c++)
        b.Put(g[i + k].size[c], 12), b.Put(uint32_t(g[i + k].side[c] >> 24), 23), b.Put(uint32_t(g[i + k].side[c]) & 0xFFFFFF, 24);
    std::copy(b.b.begin(), b.b.end(), frames[i / 2].begin());
    for (int k = 0; k < 2; k++) {
      src.p = g[i + k].at;
      for (int q = g[i + k].size[0] + g[i + k].size[1]; q > 0; q -= 24) data.Put(src.Get(std::min(q, 24)), std::min(q, 24));
    }
    if (begin > own || begin + data.b.size() > own + room) return false;
    for (size_t k = 0; k < data.b.size(); k++) frames[(begin + k) / room][fixed + (begin + k) % room] = data.b[k];
    end = begin + data.b.size();
  }
  memcpy(frames.back().data(), frames[0].data(), 4);
  std::vector<int16_t> x;
  if (!DecodeMp3(frames, &x)) return false;
  constexpr size_t skip = 1105;  // (the decoder is 528 and one samples late, the encoder 576; the first samples, stored as they are, tell)
  if ((skip + count) * channels > x.size()) return false;
  const auto& head = g[1].pcm;
  out->assign(x.begin() + skip * channels, x.begin() + (skip + count) * channels);
  std::copy_n(head.begin(), std::min(head.size(), count * channels), out->begin());
  return true;
}

// XAS: 128 samples in 76 bytes, in four groups of 2 as they are and 30 of 4 bits. Of `x`, those from `from` to `to`, every `step`th.
void EncodeXas(const std::vector<int16_t>& x, size_t from, size_t to, size_t step, uint8_t* out) {
  constexpr int K[4][2] = {{0, 0}, {240, 0}, {460, -208}, {392, -220}};
  auto top = [](int v) { return std::clamp((v + 8) >> 4, -2048, 2047) * 16; };
  auto cut = [](int v) { return std::clamp(v, -32768, 32767); };
  for (size_t at = from; at < to; at += 128 * step, out += 76 * step) {
    uint8_t b[76] = {};
    for (int g = 0; g < 4; g++) {
      int s[32];
      for (int i = 0; i < 32; i++) s[i] = x[std::min(at + (g * 32 + i) * step, x.size() - step + at % step)];
      const int first = top(s[0]), second = top(s[1]);
      const double e0 = double(first - s[0]) * (first - s[0]) + double(second - s[1]) * (second - s[1]);
      double best = 1e30;
      uint32_t head = 0;
      int8_t n[30] = {};
      for (int f = 0; f < 4; f++)
        for (int sh = 0; sh < 13; sh++) {
          int h2 = first, h1 = second;
          double e = e0;
          int8_t t[30];
          const int st = (1 << 20) >> sh;
          for (int i = 0; i < 30 && e < best; i++) {
            const int pr = h1 * K[f][0] + h2 * K[f][1], v = (s[2 + i] << 8) - pr + (st >> 1);
            const int q = std::clamp(v >= 0 ? v / st : -((-v + st - 1) / st), -8, 7), r = cut((q * st + pr + 128) >> 8);
            t[i] = int8_t(q), e += double(r - s[2 + i]) * (r - s[2 + i]), h2 = h1, h1 = r;
          }
          if (e < best) best = e, memcpy(n, t, 30), head = (uint32_t(first) & 0xFFF0) | f | ((uint32_t(second) & 0xFFF0) | sh) << 16;
        }
      memcpy(b + 4 * g, &head, 4);
      for (int i = 0; i < 15; i++) b[16 + i * 4 + g] = uint8_t((n[2 * i] & 15) << 4 | (n[2 * i + 1] & 15));
    }
    memcpy(out, b, 76);
  }
}

}  // namespace

bool EngineSound(const Bytes& in, Bytes* out, std::string* why) {
  auto no = [&](const char* w) { return *why = w, false; };
  if (in.size() < 100) return no("too short");
  const uint32_t base = Le32(&in[92]);
  if (base < 100 || base % 4 || base > in.size()) return no("not a sound of this kind");
  std::vector<uint32_t> w(base / 4);
  memcpy(w.data(), in.data(), base);
  std::vector<std::pair<uint32_t, size_t>> part;  // where, the header's word
  for (size_t i = 0; i + 2 < w.size(); i++)
    if (w[i] == 0x534E5220 || w[i] == 0x47494E20) {
      if (w[i + 2] >= in.size() - base) return no("a piece is outside the file");
      part.push_back({w[i + 2], i});
    }
  std::sort(part.begin(), part.end());
  if (part.empty() || part[0].first) return no("no sounds in it");
  Bytes body;
  for (size_t k = 0; k < part.size(); k++) {
    const auto [at, i] = part[k];
    Bytes d(in.begin() + base + at, k + 1 < part.size() ? in.begin() + base + part[k + 1].first : in.end());
    if (w[i] == 0x534E5220 && d.size() >= 20 && (d[0] & 15) == 5) {
      const uint32_t h0 = Be32(&d[0]), h1 = Be32(&d[4]), z = Be32(&d[12]), n = h1 & 0x1FFFFFFF;  // (at 8: where it starts again)
      const size_t size = z & 0xFFFFFF;
      if (!(h1 >> 29 & 1) || Be32(&d[8]) || h0 >> 18 & 63 || Be32(&d[16]) < n || size < 8 || 12 + size > d.size()) return no("a loop of another kind");
      std::vector<int16_t> x;
      if (!DecodeEl3(Bytes(d.begin() + 20, d.begin() + 12 + size), h0 & 0x3FFFF, 1, n, &x)) return no("a loop wasn't decoded");
      Bytes y((x.size() + 127) / 128 * 76);
      EncodeXas(x, 0, x.size(), 1, y.data());
      d.clear();
      Put32(&d, 4u << 24 | (h0 & 0xFFFFFF)), Put32(&d, h1), Put32(&d, 0), Put32(&d, uint32_t(8 + y.size())), Put32(&d, n);
      d.insert(d.end(), y.begin(), y.end());
    }
    w[i + 2] = uint32_t(body.size());
    body.insert(body.end(), d.begin(), d.end()), body.resize((body.size() + 3) & ~size_t(3));
  }
  out->clear();
  for (uint32_t v : w) Put32(out, v);
  out->insert(out->end(), body.begin(), body.end());
  return true;
}

bool Song(const uint8_t* d, size_t n, uint32_t rate, uint32_t count, Bytes* out, std::string* why) {
  auto no = [&](const char* w) { return *why = w, false; };
  Bytes in;  // the blocks' (size and flags, samples) contents
  size_t samples = 0;
  for (size_t o = 0;;) {
    if (o + 8 > n) return no("it ends too early");
    const uint32_t z = Be32(d + o), size = z & 0xFFFFFF;
    if (size < 8 || size > n - o) return no("a block of another kind");
    in.insert(in.end(), d + o + 8, d + o + size), samples += Be32(d + o + 4);
    if (z >> 31) break;
    o += size;
  }
  std::vector<int16_t> x;
  if (samples != count || !DecodeEl3(in, rate, 2, count, &x)) return no("not decoded");
  Bytes().swap(in);
  constexpr size_t kFrames = 13;  // of 128 samples, in a block: 2 KB, as the disc's own are at most
  const size_t frames = (count + 127) / 128, blocks = (frames + kFrames - 1) / kFrames, full = 8 + kFrames * 152;
  out->assign(blocks * 8 + frames * 152, 0);
  auto part = [&](size_t a, size_t z) {
    for (size_t b = a; b < z; b++) {
      const size_t f = std::min(kFrames, frames - b * kFrames), s = b * kFrames * 128, e = std::min<size_t>(s + f * 128, count);
      uint8_t* p = out->data() + b * full;
      const uint32_t head[2] = {uint32_t(8 + f * 152) | uint32_t(b + 1 == blocks) << 31, uint32_t(e - s)};
      for (int i = 0; i < 8; i++) p[i] = uint8_t(head[i / 4] >> (24 - i % 4 * 8));
      for (size_t c = 0; c < 2; c++) EncodeXas(x, s * 2 + c, e * 2, 2, p + 8 + c * 76);
    }
  };
  std::vector<std::thread> t;
  const size_t k = std::clamp(std::thread::hardware_concurrency(), 2u, 6u);
  for (size_t i = 1; i < k; i++) t.emplace_back(part, blocks * i / k, blocks * (i + 1) / k);
  part(0, blocks / k);
  for (auto& y : t) y.join();
  return true;
}

}  // namespace modbuild
