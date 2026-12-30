// XAudio render driver clients and XMA contexts.
//
// The driver calls each registered client once per 256-sample frame (48 kHz,
// 5.33 ms); the game answers with XAudioSubmitRenderDriverFrame. With an
// audio device attached (AudioSetDeviceActive), the device clocks the
// callbacks: a few frames are queued ahead, then one callback per frame the
// device consumes. Without one the callbacks run on a timer and the frames
// are dropped (or written to PS_AUDIO_WAV on the desktop host).
#include "audio.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <memory>
#include <unordered_map>
#include <vector>

extern "C" {
#include "libavcodec/avcodec.h"
#include "libavutil/channel_layout.h"
#include "libavutil/mem.h"
// Added to FFmpeg's decoder by tools/build_ffmpeg.py: the 256 samples of the
// last frame's second half, which the next frame would be blended into.
void uc_xma_tail(AVCodecContext* avctx, int ch, float* out);
}

#include "threads.h"

using namespace rt;

namespace {
constexpr uint32_t kFrameSamples = 256;
constexpr uint32_t kRingFrames = 64;  // stereo frames of 256 samples
constexpr uint32_t kLeadFrames = 8;   // frames queued ahead of the device (43 ms)

struct Client {
  uint32_t callback = 0, arg = 0;
  std::atomic<bool> active{false};
};
Client g_clients[8];
std::atomic<uint64_t> g_submitted{0};

// Stereo ring written by the game (submit) and read by the device.
float g_ring[kRingFrames * kFrameSamples * 2];
std::atomic<uint64_t> g_writeFrame{0};  // frames written
std::atomic<uint64_t> g_readSample{0};  // samples consumed by the device
std::atomic<bool> g_device{false};
std::atomic<uint64_t> g_underrunSamples{0}, g_underrunEvents{0};  // device asked for samples the game had not written
std::mutex g_tickMu;
std::condition_variable g_tickCv;
FILE* g_wav = nullptr;
uint32_t g_wavBytes = 0;

// The game's mixer hands its sound to XAudio in two buffers of one frame each
// (sub_829B5620), and XAudio plays silence when neither is full: "device
// underruns" doesn't see that, as a frame is submitted all the same. So when
// the mixer is late the driver waits for it, as long as there are frames
// queued ahead of the device (from ProStreet's port, 0.1.3-20).
std::atomic<int> g_mixQueued{0};       // buffers handed over and not yet played
std::atomic<bool> g_mixLive{false};    // the mixer runs: it handed one over lately
std::atomic<bool> g_mixAwaited{false};
std::atomic<uint32_t> g_mixPending{0};  // frames played without one, since the last
std::atomic<uint32_t> g_mixGaps{0}, g_mixMissed{0};  // since the last log line
constexpr int64_t kMinLead = 3;        // no longer waited for with fewer frames queued

void MixerGave() {
  g_mixQueued++;
  if (uint32_t missed = g_mixPending.exchange(0); missed && missed < 188) {  // (a second or more: it was stopped)
    g_mixGaps++;
    g_mixMissed += missed;
  }
  g_mixLive = true;
  if (g_mixAwaited) {
    std::lock_guard<std::mutex> l(g_tickMu);
    g_tickCv.notify_all();
  }
}
void MixerTaken() {
  if (g_mixQueued > 0) g_mixQueued--;
}

void WavHeader(FILE* f, uint32_t dataBytes) {
  auto u32 = [&](uint32_t v) { fwrite(&v, 4, 1, f); };
  auto u16 = [&](uint16_t v) { fwrite(&v, 2, 1, f); };
  fseek(f, 0, SEEK_SET);
  fwrite("RIFF", 1, 4, f); u32(36 + dataBytes); fwrite("WAVEfmt ", 1, 8, f);
  u32(16); u16(3); u16(2); u32(48000); u32(48000 * 8); u16(8); u16(32);
  fwrite("data", 1, 4, f); u32(dataBytes);
  fseek(f, 0, SEEK_END);
}

// Callback spacing, logged every 5 s: the game times things off this
// callback, so it must arrive once per 256 samples, evenly spaced.
struct CallbackStats {
  uint32_t count = 0, bursts = 0;
  double minMs = 1e9, maxMs = 0;
  int64_t leadSum = 0;
  uint32_t waits = 0;  // for the game's mixer
  double waitMs = 0;   // the longest
  std::chrono::steady_clock::time_point last, report = std::chrono::steady_clock::now();
  void Add(int64_t lead) {
    auto now = std::chrono::steady_clock::now();
    if (count || last.time_since_epoch().count()) {
      double ms = std::chrono::duration<double, std::milli>(now - last).count();
      minMs = std::min(minMs, ms);
      maxMs = std::max(maxMs, ms);
      if (ms < 1.0) bursts++;
    }
    last = now;
    count++;
    leadSum += lead;
    if (now - report >= std::chrono::seconds(5)) {
      double s = std::chrono::duration<double>(now - report).count();
      PS_LOG("audio", "callbacks: %.1f/s, spacing %.2f-%.2f ms, %u back-to-back, lead %.1f frames; device underruns %llu (%.1f ms); "
             "mixer late %u times (at most %.1f ms), %u gaps heard (%u frames)",
             count / s, minMs, maxMs, bursts, double(leadSum) / count, (unsigned long long)g_underrunEvents.exchange(0),
             g_underrunSamples.exchange(0) / 48.0, waits, waitMs, g_mixGaps.exchange(0), g_mixMissed.exchange(0));
      *this = CallbackStats{};
      last = now;
    }
  }
};

void DriverThread(int index) {
  AdoptCurrentHostThread("audio driver");
  // The console calls the client from the audio hardware's interrupt, ahead of
  // any thread: run it as a real-time thread with the 5.33 ms period.
  SetHostRealtime(5.333, 2.0);
  using clock = std::chrono::steady_clock;
  const auto period = std::chrono::nanoseconds(5333333);  // 256 samples at 48 kHz
  auto next = clock::now();
  uint64_t issued = 0;
  bool synced = false;
  CallbackStats stats;
  while (g_clients[index].active && !Stopping()) {
    int64_t lead = 0;
    if (g_device) {
      // Device clocked, but evenly paced: the device pulls ~10 ms at a time,
      // so issuing per consumed frame would fire callbacks in bursts. Issue
      // one per period instead, nudging the period to hold kLeadFrames queued.
      int64_t consumed = int64_t(g_readSample / kFrameSamples);
      if (!synced || int64_t(issued) + 8 < consumed) {  // start or far behind: resync
        issued = uint64_t(consumed);
        next = clock::now();
        synced = true;
      }
      lead = int64_t(issued) - consumed;
      if (lead >= int64_t(kLeadFrames) * 2) {  // device stalled: wait for it
        std::unique_lock<std::mutex> l(g_tickMu);
        g_tickCv.wait_for(l, std::chrono::milliseconds(100), [&] {
          return int64_t(issued) - int64_t(g_readSample / kFrameSamples) < int64_t(kLeadFrames) * 2 || !g_device;
        });
        // The next one a (slow) period from now, so the queue shrinks back to
        // kLeadFrames. (At once, it was full again and waited here for every
        // frame: after the app had been in the background, sound ran ~24 ms
        // later than it should until the game was quit. 0.0.9 b12 log.)
        next = clock::now() + period * 21 / 20;
        continue;
      }
      if (lead < kMinLead) {
        next = clock::now() + period;  // about to underrun: fill now
      } else {
        auto step = period;
        if (lead > int64_t(kLeadFrames)) step = period * 21 / 20;
        else if (lead <= int64_t(kLeadFrames) / 2) step = period * 4 / 5;  // after waiting for the mixer
        else if (lead < int64_t(kLeadFrames)) step = period * 19 / 20;
        if (StopWaitUntil(next)) break;
        next += step;
        if (next < clock::now() - period * 4) next = clock::now();  // overslept: don't burst to catch up
      }
      if (g_mixLive && g_mixQueued <= 0 && lead >= kMinLead) {
        const auto from = clock::now();
        {
          std::unique_lock<std::mutex> l(g_tickMu);
          g_mixAwaited = true;
          g_tickCv.wait_for(l, period * kLeadFrames, [&] {
            return g_mixQueued > 0 || int64_t(issued) - int64_t(g_readSample / kFrameSamples) < kMinLead || !g_device ||
                   !g_clients[index].active || Stopping();
          });
          g_mixAwaited = false;
        }
        stats.waits++;
        stats.waitMs = std::max(stats.waitMs, std::chrono::duration<double, std::milli>(clock::now() - from).count());
      }
      if (g_mixLive && g_mixQueued <= 0 && ++g_mixPending >= 8) g_mixLive = false;  // stopped: don't wait for it
      issued++;
    } else {
      synced = false;
      next += period;
      if (StopWaitUntil(next)) break;
    }
    if (!g_clients[index].active || Stopping()) break;
    stats.Add(lead);
    CallGuest(g_clients[index].callback, {g_clients[index].arg});
  }
  ServiceThreadDone();
}
}  // namespace

namespace rt {
void AudioRead(float* out, uint32_t frames) {
  uint64_t r = g_readSample, w = g_writeFrame * kFrameSamples;
  // Far behind (the device stalled): skip to recent data.
  if (w > r + (kRingFrames - 2) * kFrameSamples) r = w - kLeadFrames * kFrameSamples;
  uint32_t missing = 0;
  for (uint32_t i = 0; i < frames; i++, r++) {
    if (r < w) {
      const float* s = &g_ring[(r % (kRingFrames * kFrameSamples)) * 2];
      out[i * 2] = s[0];
      out[i * 2 + 1] = s[1];
    } else {
      out[i * 2] = out[i * 2 + 1] = 0.f;  // underrun: the clock keeps running
      missing++;
    }
  }
  if (missing && w) {  // (before the first frame it is just start-up)
    g_underrunSamples += missing;
    g_underrunEvents++;
  }
  uint64_t before = g_readSample / kFrameSamples;
  g_readSample = r;
  uint64_t after = r / kFrameSamples;
  if (after > before) g_tickCv.notify_all();
}
void AudioSetDeviceActive(bool active) {
  g_device = active;
  g_tickCv.notify_all();
  PS_LOG("audio", "output device %s", active ? "started" : "stopped");
}
}  // namespace rt

GUEST_IMPORT(XAudioRegisterRenderDriverClient) {
  // (callback struct* {fn, arg}, driver*)
  uint32_t cb = ARG(3);
  for (int i = 0; i < 8; i++) {
    if (g_clients[i].active) continue;
    g_clients[i].callback = Ld32(cb);
    g_clients[i].arg = Ld32(cb + 4);
    g_clients[i].active = true;
    St32(ARG(4), 0x41550000u | i);
    PS_LOG("audio", "render client %d: callback %08X arg %08X", i, g_clients[i].callback, g_clients[i].arg);
    if (const char* path = getenv("PS_AUDIO_WAV"); path && !g_wav) {
      g_wav = fopen(path, "wb");
      if (g_wav) WavHeader(g_wav, 0);
    }
    std::thread(DriverThread, i).detach();
    RT_RETURN(STATUS_SUCCESS);
  }
  RT_RETURN(STATUS_UNSUCCESSFUL);
}
GUEST_IMPORT(XAudioUnregisterRenderDriverClient) {
  g_clients[ARG(3) & 7].active = false;
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(XAudioSubmitRenderDriverFrame) {
  // (driver, samples*): 6 channels x 256 big-endian floats, channel-major
  // (front L, front R, centre, LFE, surround L, surround R).
  uint32_t src = ARG(4);
  uint64_t n = g_submitted++;
  static int who = 0;
  if (who++ < 3) {
    GuestThread* t = CurrentThread();
    PS_LOG("audio", "frame %llu submitted by thread %u '%s' (lr %08X)", (unsigned long long)n, t ? t->id : 0,
           t ? t->name.c_str() : "?", uint32_t(ctx.lr));
  }
  if (!src) RT_RETURN(STATUS_SUCCESS);
  float frame[kFrameSamples * 2];
  float peak = 0;
  for (uint32_t i = 0; i < kFrameSamples; i++) {
    float c[6];
    for (int ch = 0; ch < 6; ch++) {
      uint32_t bits = Ld32(src + (ch * kFrameSamples + i) * 4);
      memcpy(&c[ch], &bits, 4);
      if (!(c[ch] == c[ch])) c[ch] = 0;  // NaN
    }
    float l = c[0] + 0.7071f * (c[2] + c[4]) + 0.5f * c[3];
    float r = c[1] + 0.7071f * (c[2] + c[5]) + 0.5f * c[3];
    l = l > 1.f ? 1.f : l < -1.f ? -1.f : l;
    r = r > 1.f ? 1.f : r < -1.f ? -1.f : r;
    frame[i * 2] = l;
    frame[i * 2 + 1] = r;
    peak = std::max(peak, std::max(l > 0 ? l : -l, r > 0 ? r : -r));
  }
  uint64_t rFrame = (g_readSample + kFrameSamples - 1) / kFrameSamples;
  uint64_t w = std::max<uint64_t>(g_writeFrame, rFrame);  // after an underrun, continue at the read position
  if (!g_device || w - rFrame < kRingFrames - 1) {
    memcpy(&g_ring[(w % kRingFrames) * kFrameSamples * 2], frame, sizeof frame);
    g_writeFrame = w + 1;
  }
  if (g_wav) {
    fwrite(frame, sizeof frame, 1, g_wav);
    g_wavBytes += sizeof frame;
    if ((n & 255) == 0) {
      WavHeader(g_wav, g_wavBytes);
      fflush(g_wav);
    }
  }
  static float windowPeak = 0;
  windowPeak = std::max(windowPeak, peak);
  if (n % 1875 == 0) {  // every 10 s
    PS_LOG("audio", "%llu frames submitted, peak level %.3f", (unsigned long long)n, windowPeak);
    windowPeak = 0;
  }
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(XAudioGetSpeakerConfig) {
  St32(ARG(3), 0x00010001);
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(XAudioGetVoiceCategoryVolume) {
  float one = 1.f;
  uint32_t bits;
  memcpy(&bits, &one, 4);
  St32(ARG(4), bits);
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(XAudioGetVoiceCategoryVolumeChangeMask) {
  St32(ARG(4), 0);
  RT_RETURN(STATUS_SUCCESS);
}
GUEST_IMPORT(XAudioQueryDriverPerformance) { RT_RETURN(STATUS_SUCCESS); }

// The mixer (sub_829B5620) hands a full buffer to its XAudio voice, and is told
// when one has been played.
PPC_FUNC_IMPL(__imp__sub_82FB0A90);
PPC_FUNC(sub_82FB0A90) {
  const uint32_t from = uint32_t(ctx.lr);
  __imp__sub_82FB0A90(ctx, base);
  if (from >= 0x829B5620 && from < 0x829B5888) MixerGave();
}
PPC_FUNC_IMPL(__imp__sub_829B5960);
PPC_FUNC(sub_829B5960) {
  MixerTaken();  // (first: the game's own part wakes the mixer)
  __imp__sub_829B5960(ctx, base);
}

// ---- XMA ----
// Contexts are the 64-byte hardware structures (XMA_CONTEXT_DATA, big-endian
// dwords, bitfields from bit 0 up as in Xenia's xma_context.h). A decoder
// thread plays the hardware's part: it feeds the valid input buffers' 2048-byte
// packets to FFmpeg's XMA2 decoder (one decoder per context, which holds one
// mono or stereo stream) and writes 512-sample frames of big-endian 16-bit PCM
// into the output ring, interleaved for stereo, stopping when the ring is full.
namespace {
struct XmaField {
  uint32_t dword, shift, bits;
};
constexpr XmaField kIn0Count{0, 0, 12}, kIn0Valid{0, 20, 1}, kIn1Valid{0, 21, 1}, kOutBlocks{0, 22, 5},
    kOutWrite{0, 27, 5}, kIn1Count{1, 0, 12}, kSampleRate{1, 27, 2}, kStereo{1, 29, 1}, kOutValid{1, 31, 1},
    kReadOffset{2, 0, 26}, kCurrentBuffer{4, 31, 1}, kOutRead{9, 0, 5};
constexpr uint32_t kIn0Ptr = 5, kIn1Ptr = 6, kOutPtr = 7, kWorkPtr = 8;
constexpr uint32_t kPacketBytes = 2048, kPacketBits = kPacketBytes * 8, kXmaFrame = 512;
// The game leaves out the first 384 samples of a sound; FFmpeg's frames have it
// start at 576. So the first 192 are left out here, and a sound's last 192 come
// from the half frame that is still open at its end.
constexpr uint32_t kXmaLead = 192;

uint32_t XGet(uint32_t c, XmaField f) { return (Ld32(c + f.dword * 4) >> f.shift) & ((1u << f.bits) - 1); }
void XSet(uint32_t c, XmaField f, uint32_t v) {
  uint32_t a = c + f.dword * 4, m = ((1u << f.bits) - 1) << f.shift;
  St32(a, (Ld32(a) & ~m) | ((v << f.shift) & m));
}

// g_xmaMu guards the map of contexts and the spare decoders (briefly); each context's
// registers and decoder are guarded by its stripe lock, so a game call on one
// context never waits for the decoder's work on the others. Order: stripe
// lock, then g_xmaMu.
std::mutex g_xmaMu;
std::mutex g_xmaStripes[64];
std::mutex& Stripe(uint32_t c) { return g_xmaStripes[((c >> 6) ^ (c >> 12)) & 63]; }
struct XmaDecoder;
struct XmaSlot {
  uint32_t c = 0;
  std::atomic<bool> enabled{false};
  bool released = false;
  std::unique_ptr<XmaDecoder> dec;  // with the context's stripe lock
  // What the registers were when there was nothing to do for it: until one of
  // them changes there still isn't, and the decoder thread passes it by without
  // a lock or a lookup (from ProStreet's port, 0.1.3-20: for most of the 256, on
  // ~2200 passes a second).
  std::atomic<bool> parked{false};
  uint32_t seen[5] = {};  // the decoder thread's own
};
constexpr uint32_t kSeen[5] = {0, 4, 8, 16, 36};  // valid flags and write offset, output valid, read offset, current buffer, output read
std::unordered_map<uint32_t, std::unique_ptr<XmaSlot>> g_xma;  // kept until AudioReset, also those released
std::atomic<uint32_t> g_xmaListed{0};                          // changes when one is added
XmaSlot* Slot(uint32_t c) {
  std::lock_guard<std::mutex> l(g_xmaMu);
  auto& s = g_xma[c];
  if (!s) {
    s = std::make_unique<XmaSlot>();
    s->c = c;
    g_xmaListed++;
  }
  return s.get();
}
// Wakes the decoder: the hardware refills as soon as the game frees output
// space or queues input, not on a timer.
std::mutex g_xmaWakeMu;
std::condition_variable g_xmaWakeCv;
bool g_xmaWake = false;
void XmaWake() {
  {
    std::lock_guard<std::mutex> l(g_xmaWakeMu);
    if (g_xmaWake) return;  // told already, and not yet looked
    g_xmaWake = true;
  }
  g_xmaWakeCv.notify_one();
}
std::atomic<bool> g_xmaThread{false};
std::atomic<uint64_t> g_xmaPackets{0}, g_xmaErrors{0}, g_xmaFrames{0};
std::atomic<int> g_xmaPeak{0};  // loudest decoded sample since the last log
// The game's view of an output ring found empty at a decoder pass: with input
// queued it is the decoder's lateness (audible as a gap); without, the game
// had not fed the context (normal at the end of a sound).
std::atomic<uint64_t> g_xmaDryLate{0}, g_xmaDryIdle{0};
std::atomic<uint64_t> g_xmaEnds{0}, g_xmaEndsEarly{0};  // half frames handed over at an end; and it wasn't the end
std::atomic<uint64_t> g_xmaAtOnce{0};  // passes made on the game's thread: the decoder's hadn't been there yet
std::atomic<uint64_t> g_xmaInits{0}, g_xmaEnables{0}, g_xmaDisables{0};  // calls since the last log

struct XmaDecoder {
  AVCodecContext* ctx = nullptr;
  AVPacket* pkt = nullptr;
  AVFrame* frame = nullptr;
  uint32_t channels = 0, rate = 0;
  std::vector<int16_t> pcm;  // decoded, interleaved, not yet in the ring
  size_t pcmPos = 0;
  uint32_t drop = kXmaLead;  // samples (of each channel) to leave out of what is decoded next
  bool ended = false;        // the open half frame has been handed over
  uint32_t lastRead = 0;
  uint64_t consumedBlocks = 0;  // 256-byte output blocks the game has read
  bool started = false;  // has produced output
  bool dry = false;      // output ring empty at the last pass
  std::chrono::steady_clock::time_point used = std::chrono::steady_clock::now();  // last packet decoded
  ~XmaDecoder() {
    avcodec_free_context(&ctx);
    av_packet_free(&pkt);
    av_frame_free(&frame);
  }
};
std::atomic<uint64_t> g_xmaDecFreed{0};

// ffmpeg's XMA2 decoder was sized for 8 streams of 8 channels: ~5.6 MiB each
// (3.6 MiB of state, 16 sample buffers of 128 KiB) whatever the sound; now for
// one stream of two (tools/build_ffmpeg.py). The game keeps a pool of 256 contexts, each used now and then: kept for every
// one, the decoders took ~1.4 GiB (b1-b3: iOS memory warnings, then the app
// was closed). A decoder is freed once its sound is over (nothing decoded for
// 5 s, nothing left to hand over, no input queued) and made again when the
// context next has input; a new sound starts a fresh decoder anyway.
// Making one takes ~0.3 ms (desktop), and a crash starts many sounds at once: up
// to kSpareDecoders that are done with are kept for the next sounds.
constexpr size_t kSpareDecoders = 32;
std::vector<std::unique_ptr<XmaDecoder>> g_xmaSpare;  // with g_xmaMu held
void Retire(std::unique_ptr<XmaDecoder> d) {
  if (!d || !d->ctx) return;
  avcodec_flush_buffers(d->ctx);
  d->pcm = {};
  std::lock_guard<std::mutex> l(g_xmaMu);
  if (g_xmaSpare.size() >= kSpareDecoders) g_xmaSpare.erase(g_xmaSpare.begin());  // the oldest
  g_xmaSpare.push_back(std::move(d));
}
std::unique_ptr<XmaDecoder> TakeSpare(uint32_t channels, uint32_t rate) {
  std::unique_ptr<XmaDecoder> d;
  {
    std::lock_guard<std::mutex> l(g_xmaMu);
    for (size_t i = g_xmaSpare.size(); i-- && !d;)
      if (g_xmaSpare[i]->channels == channels && g_xmaSpare[i]->rate == rate) {
        d = std::move(g_xmaSpare[i]);
        g_xmaSpare.erase(g_xmaSpare.begin() + ptrdiff_t(i));
      }
  }
  if (!d) return nullptr;
  auto fresh = std::make_unique<XmaDecoder>();  // everything of the last sound's but FFmpeg's objects is left behind
  std::swap(fresh->ctx, d->ctx);
  std::swap(fresh->pkt, d->pkt);
  std::swap(fresh->frame, d->frame);
  fresh->channels = channels;
  fresh->rate = rate;
  return fresh;
}

bool KeepDecoders() {  // PS_XMA_KEEP: the way to b3 (desktop comparisons)
  static const bool keep = getenv("PS_XMA_KEEP") != nullptr;
  return keep;
}

void FreeIdleDecoders(const std::vector<XmaSlot*>& slots) {
  if (KeepDecoders()) return;
  auto now = std::chrono::steady_clock::now();
  for (XmaSlot* s : slots) {
    std::lock_guard<std::mutex> l(Stripe(s->c));
    XmaDecoder* d = s->dec.get();
    if (!d || now - d->used <= std::chrono::seconds(5) || d->pcm.size() - d->pcmPos >= kXmaFrame * d->channels) continue;
    if (!s->released && (XGet(s->c, kIn0Valid) || XGet(s->c, kIn1Valid))) continue;  // input waiting: a paused sound
    Retire(std::move(s->dec));
    g_xmaDecFreed++;
  }
}

XmaDecoder* Decoder(XmaSlot* s) {  // with its stripe lock held
  const uint32_t c = s->c;
  uint32_t channels = XGet(c, kStereo) ? 2 : 1;
  static const uint32_t kRates[4] = {24000, 32000, 44100, 48000};
  uint32_t rate = kRates[XGet(c, kSampleRate)];
  auto& d = s->dec;
  if (d && d->channels == channels && d->rate == rate) return d.get();
  if (auto spare = TakeSpare(channels, rate)) {
    d = std::move(spare);
    return d.get();
  }
  d = std::make_unique<XmaDecoder>();
  d->channels = channels;
  d->rate = rate;
  const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_XMA2);
  d->ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
  if (!d->ctx) return nullptr;
  d->ctx->sample_rate = int(rate);
  av_channel_layout_default(&d->ctx->ch_layout, int(channels));
  // XMA2WAVEFORMATEX tail (34 bytes, little-endian): one stream, channel mask.
  d->ctx->extradata = static_cast<uint8_t*>(av_mallocz(34 + AV_INPUT_BUFFER_PADDING_SIZE));
  d->ctx->extradata_size = 34;
  d->ctx->extradata[0] = 1;
  d->ctx->extradata[2] = channels == 2 ? 3 : 4;  // FL|FR, or FC
  if (avcodec_open2(d->ctx, codec, nullptr) < 0) {
    PS_LOG("audio", "XMA %08X: decoder failed to open (%u ch, %u Hz)", c, channels, rate);
    avcodec_free_context(&d->ctx);
    return nullptr;
  }
  d->pkt = av_packet_alloc();
  d->frame = av_frame_alloc();
  return d.get();
}

// Decodes one packet of the current input buffer into d->pcm. False when no
// input buffer is valid.
bool XmaFeed(uint32_t c, XmaDecoder* d) {
  for (int tries = 0; tries < 2; tries++) {
    uint32_t buf = XGet(c, kCurrentBuffer);
    XmaField valid = buf ? kIn1Valid : kIn0Valid;
    if (!XGet(c, valid)) {
      // Current buffer empty: the hardware moves on to the other one.
      if (!XGet(c, buf ? kIn0Valid : kIn1Valid)) return false;
      XSet(c, kCurrentBuffer, buf ^ 1);
      XSet(c, kReadOffset, 32);
      continue;
    }
    uint32_t inPtr = Ld32(c + (buf ? kIn1Ptr : kIn0Ptr) * 4);
    uint32_t packets = XGet(c, buf ? kIn1Count : kIn0Count);
    uint32_t index = XGet(c, kReadOffset) / kPacketBits;
    if (index < packets) {
      uint32_t at = inPtr + index * kPacketBytes;
      uint32_t skip = Ld32(at) & 0xFF;  // packets of other streams to step over
      if (av_new_packet(d->pkt, kPacketBytes) == 0) {
        memcpy(d->pkt->data, Host(at), kPacketBytes);
        int r = avcodec_send_packet(d->ctx, d->pkt);
        av_packet_unref(d->pkt);
        if (r < 0 && g_xmaErrors++ < 10) PS_LOG("audio", "XMA %08X: packet %u rejected (%d)", c, index, r);
        while (avcodec_receive_frame(d->ctx, d->frame) == 0) {
          int all = d->frame->nb_samples, ch = std::min<int>(d->frame->ch_layout.nb_channels, int(d->channels));
          if (d->ended) {  // the sound went on after all
            d->ended = false;
            g_xmaEndsEarly++;
          }
          int skipped = std::min(all, int(d->drop)), n = all - skipped;
          d->drop -= uint32_t(skipped);
          size_t base = d->pcm.size();
          d->pcm.resize(base + size_t(n) * d->channels, 0);
          int peak = 0;
          for (int k = 0; k < ch; k++) {
            const float* src = reinterpret_cast<const float*>(d->frame->extended_data[k]) + skipped;
            int16_t* dst = d->pcm.data() + base + k;
            const size_t step = d->channels;
            for (int i = 0; i < n; i++) {  // rounded as lround does, in a form the compiler can do four at a time
              const float x = std::min(std::max(src[i], -1.f), 1.f) * 32767.f;
              const int whole = int(x);
              const float rest = x - float(whole);
              const int v = whole + (rest >= 0.5f) - (rest <= -0.5f);
              dst[size_t(i) * step] = int16_t(v);
              peak = std::max(peak, v < 0 ? -v : v);
            }
          }
          if (peak > g_xmaPeak.load(std::memory_order_relaxed)) g_xmaPeak = peak;
          av_frame_unref(d->frame);
        }
      }
      g_xmaPackets++;
      d->used = std::chrono::steady_clock::now();
      if (getenv("PS_XMA_STATS")) {
        static std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> st;  // packets, header frames
        auto& e = st[c];
        e.first++;
        e.second += Ld32(at) >> 26;
        if (e.first % 50 == 0)
          PS_LOG("audio", "XMA %08X: %llu packets, %llu frames in headers, %zu samples decoded so far, skip %u, count %u",
                 c, (unsigned long long)e.first, (unsigned long long)e.second, d->pcm.size() / d->channels, skip, packets);
      }
      index = std::min(packets, index + 1 + (skip == 0xFF ? 0 : skip));
      XSet(c, kReadOffset, index * kPacketBits + 32);
    }
    if (index >= packets) {  // buffer consumed: hand it back, switch to the other
      XSet(c, valid, 0);
      XSet(c, kCurrentBuffer, buf ^ 1);
      XSet(c, kReadOffset, 32);
    }
    return true;
  }
  return false;
}

// No more input, and part of a frame left: the end of a sound. Fills the frame up
// with the open half. If more input comes after all, what was handed over early
// is left out of it. False when there is nothing to fill up.
bool XmaEnd(XmaDecoder* d) {
  if (!d->ctx || d->pcm.size() - d->pcmPos != size_t(kXmaFrame - kXmaLead) * d->channels) return false;
  size_t base = d->pcm.size();
  d->pcm.resize(base + size_t(kXmaLead) * d->channels);
  float half[256];
  for (uint32_t k = 0; k < d->channels; k++) {
    uc_xma_tail(d->ctx, int(k), half);
    for (uint32_t i = 0; i < kXmaLead; i++)
      d->pcm[base + size_t(i) * d->channels + k] = int16_t(std::lround(std::clamp(half[i], -1.f, 1.f) * 32767.f));
  }
  d->drop = kXmaLead;
  d->ended = true;
  g_xmaEnds++;
  return true;
}

// False when there is nothing more to do for it until its registers change.
bool XmaStep(XmaSlot* s) {
  const uint32_t c = s->c;
  // Once: this runs for every context (256 in a race) on every pass, and the
  // lookups were most of this thread's work (0.0.9 b4).
  static const bool debug = getenv("PS_XMA_DEBUG") != nullptr;
  static int dbg = 0;
  if (debug && (Ld32(c) & 0x300000) && dbg++ < 20)
    PS_LOG("audio", "XMA step %08X: d0 %08X d1 %08X d4 %08X d9 %08X", c, Ld32(c), Ld32(c + 4), Ld32(c + 16), Ld32(c + 36));
  uint32_t outBlocks = XGet(c, kOutBlocks);
  if (!XGet(c, kOutValid) || !outBlocks) return false;
  // No decoder (freed, or never made) and nothing to decode: don't make one yet.
  if (!s->dec && !KeepDecoders() && !XGet(c, kIn0Valid) && !XGet(c, kIn1Valid)) return false;
  XmaDecoder* d = Decoder(s);
  if (!d || !d->ctx) return false;
  {  // consumption rate: how fast the game reads this context's output
    uint32_t r = XGet(c, kOutRead);
    if (r != d->lastRead) {
      d->consumedBlocks += (r + outBlocks - d->lastRead) % outBlocks;
      d->lastRead = r;
    }
  }
  static const uint32_t trace = getenv("PS_XMA_TRACE") ? uint32_t(strtoul(getenv("PS_XMA_TRACE"), nullptr, 16)) : 0;
  static int traced = 0;
  static uint32_t lastD0 = 0, lastD2 = 0;
  if (c == trace && (Ld32(c) != lastD0 || Ld32(c + 8) != lastD2) && traced++ < 400 && ((lastD0 = Ld32(c)), (lastD2 = Ld32(c + 8)), true))
    PS_LOG("audio", "XMA trace %08X: d0 %08X d1 %08X d2 %08X d4 %08X in0 %08X in1 %08X d9 %08X pcm %zu", c, Ld32(c),
           Ld32(c + 4), Ld32(c + 8), Ld32(c + 16), Ld32(c + 20), Ld32(c + 24), Ld32(c + 36), d->pcm.size() - d->pcmPos);
  uint32_t frameSamples = kXmaFrame * d->channels;
  uint32_t frameBlocks = frameSamples * 2 / 256;
  uint32_t out = Ld32(c + kOutPtr * 4);
  {
    uint32_t w = XGet(c, kOutWrite), r = XGet(c, kOutRead);
    bool dry = w == r && d->started;
    if (dry && !d->dry) {  // newly ran empty
      bool input = XGet(c, kIn0Valid) || XGet(c, kIn1Valid) || d->pcm.size() - d->pcmPos >= frameSamples;
      (input ? g_xmaDryLate : g_xmaDryIdle)++;
    }
    d->dry = dry;
  }
  for (int written = 0; written < 4;) {
    uint32_t w = XGet(c, kOutWrite), r = XGet(c, kOutRead);
    uint32_t used = (w + outBlocks - r) % outBlocks;
    if (outBlocks - used <= frameBlocks) return false;  // full (one block kept free, like a ring)
    if (d->pcm.size() - d->pcmPos < frameSamples) {
      if (d->pcmPos) {
        d->pcm.erase(d->pcm.begin(), d->pcm.begin() + ptrdiff_t(d->pcmPos));
        d->pcmPos = 0;
      }
      if (!XmaFeed(c, d) && !XmaEnd(d)) return false;
      continue;
    }
    // One frame of big-endian PCM, block by block (the ring wraps per block).
    const int16_t* src = d->pcm.data() + d->pcmPos;
    for (uint32_t b = 0; b < frameBlocks; b++) {
      uint8_t* dst = Host(out + ((w + b) % outBlocks) * 256);
      for (uint32_t i = 0; i < 128; i++) {
        uint16_t v = uint16_t(src[b * 128 + i]);
        dst[i * 2] = uint8_t(v >> 8);
        dst[i * 2 + 1] = uint8_t(v);
      }
    }
    d->pcmPos += frameSamples;
    XSet(c, kOutWrite, (w + frameBlocks) % outBlocks);
    d->started = true;
    g_xmaFrames++;
    written++;
  }
  return true;
}

void XmaThread() {
  AdoptCurrentHostThread("xma decoder");
  SetHostEfficient();  // stands in for the XMA hardware; decodes ahead of the game, so the efficiency cores do
  std::vector<XmaSlot*> slots;
  uint32_t listed = ~0u;
  uint64_t passes = 0, looked = 0, worked = 0;  // since the last [audio] XMA line
  for (;;) {
    {  // woken by the game's XMA calls; a pass at least every 2 ms regardless
      std::unique_lock<std::mutex> l(g_xmaWakeMu);
      g_xmaWakeCv.wait_for(l, std::chrono::milliseconds(2), [] { return g_xmaWake || Stopping(); });
      g_xmaWake = false;
    }
    if (Stopping()) break;
    passes++;
    if (listed != g_xmaListed) {
      std::lock_guard<std::mutex> l(g_xmaMu);
      listed = g_xmaListed;
      slots.clear();
      for (auto& [c, s] : g_xma) slots.push_back(s.get());
    }
    uint32_t active = 0;
    for (XmaSlot* s : slots) {
      if (!s->enabled.load(std::memory_order_acquire)) continue;
      active++;
      if (s->parked.load(std::memory_order_acquire)) {
        bool same = true;
        for (int i = 0; i < 5; i++) same = same && Ld32(s->c + kSeen[i]) == s->seen[i];
        if (same) continue;
      }
      std::lock_guard<std::mutex> l(Stripe(s->c));
      if (!s->enabled || s->released) continue;  // disabled or released meanwhile
      worked++;
      // Parked only after a step that found and left the registers as they were:
      // whatever the game changes meanwhile differs from `seen`, so isn't missed.
      // (Nor what a pass on the game's thread writes: that moves the write offset.)
      for (int i = 0; i < 5; i++) s->seen[i] = Ld32(s->c + kSeen[i]);
      bool park = !XmaStep(s);
      for (int i = 0; i < 5; i++) park = park && Ld32(s->c + kSeen[i]) == s->seen[i];
      s->parked.store(park, std::memory_order_release);
    }
    looked += active;
    {  // every second: free the decoders of sounds that are over
      static auto lastFree = std::chrono::steady_clock::now();
      if (std::chrono::steady_clock::now() - lastFree >= std::chrono::seconds(1)) {
        lastFree = std::chrono::steady_clock::now();
        FreeIdleDecoders(slots);
      }
    }
    {  // every 10 s: the busiest contexts' consumption rates (diagnostics for the playback speed)
      static auto lastRate = std::chrono::steady_clock::now();
      double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - lastRate).count();
      if (secs >= 10) {
        lastRate = std::chrono::steady_clock::now();
        struct Busy {
          uint64_t blocks;
          uint32_t c, channels, rate;
        };
        std::vector<Busy> busy;
        for (XmaSlot* s : slots) {
          std::lock_guard<std::mutex> l(Stripe(s->c));
          XmaDecoder* dec = s->dec.get();
          if (!dec) continue;
          if (dec->consumedBlocks > 200) busy.push_back({dec->consumedBlocks / dec->channels, s->c, dec->channels, dec->rate});
          dec->consumedBlocks = 0;
        }
        std::sort(busy.begin(), busy.end(), [](const Busy& a, const Busy& b) { return a.blocks > b.blocks; });
        for (size_t i = 0; i < busy.size() && i < 8; i++)
          PS_LOG("audio", "XMA %08X (%u ch, %u Hz): game consumed %.0f samples/s", busy[i].c, busy[i].channels, busy[i].rate,
                 busy[i].blocks * 128.0 / secs);
      }
    }
    static auto lastLog = std::chrono::steady_clock::now();
    static uint64_t lastPackets = 0;
    if (std::chrono::steady_clock::now() - lastLog > std::chrono::seconds(10) && g_xmaPackets != lastPackets) {
      const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - lastLog).count();
      lastLog = std::chrono::steady_clock::now();
      PS_LOG("audio", "XMA: %u active contexts, %llu packets decoded (%llu new), %llu frames out, peak %.3f; "
             "output found empty %llu times with input waiting, %llu without; %llu initialised, %llu enabled, %llu disabled; "
             "%zu decoders (%llu freed when their sound was over); %.0f passes a second over %.0f contexts each, "
             "%.0f of them with something to do; "
             "%llu sounds ended (%llu went on), %llu decoded on the spot for the game",
             active, (unsigned long long)g_xmaPackets.load(), (unsigned long long)(g_xmaPackets - lastPackets),
             (unsigned long long)g_xmaFrames.load(), g_xmaPeak.exchange(0) / 32767.0,
             (unsigned long long)g_xmaDryLate.exchange(0), (unsigned long long)g_xmaDryIdle.exchange(0),
             (unsigned long long)g_xmaInits.exchange(0), (unsigned long long)g_xmaEnables.exchange(0),
             (unsigned long long)g_xmaDisables.exchange(0),
             size_t(std::count_if(slots.begin(), slots.end(), [](XmaSlot* s) {
               std::lock_guard<std::mutex> l(Stripe(s->c));
               return s->dec != nullptr;
             })),
             (unsigned long long)g_xmaDecFreed.load(),
             passes / secs, passes ? double(looked) / double(passes) : 0.0,
             passes ? double(worked) / double(passes) : 0.0, (unsigned long long)g_xmaEnds.exchange(0),
             (unsigned long long)g_xmaEndsEarly.exchange(0), (unsigned long long)g_xmaAtOnce.exchange(0));
      lastPackets = g_xmaPackets;
      passes = looked = worked = 0;
    }
  }
  ServiceThreadDone();
}
}  // namespace

GUEST_IMPORT(XMACreateContext) {
  uint32_t c = Alloc(Region::Physical, 0x40, 0x100);
  St32(ARG(3), c);
  static std::atomic<uint32_t> created{0};
  uint32_t n = c ? ++created : created.load();
  if (!c) PS_LOG("audio", "XMA: context %u could not be allocated", n + 1);
  else if ((n & (n - 1)) == 0 && n >= 64) PS_LOG("audio", "XMA: %u contexts created", n);
  if (c) {
    XmaSlot* s = Slot(c);
    std::lock_guard<std::mutex> l(Stripe(c));
    memset(Host(c), 0, 0x40);
    s->enabled = s->released = s->parked = false;
  }
  if (!g_xmaThread.exchange(true)) {
    av_log_set_level(AV_LOG_ERROR);
    PS_LOG("audio", "XMA: contexts decoded with FFmpeg %s", av_version_info());
    std::thread(XmaThread).detach();
  }
  RT_RETURN(c ? STATUS_SUCCESS : STATUS_NO_MEMORY);
}
GUEST_IMPORT(XMAReleaseContext) {
  {
    XmaSlot* s = Slot(ARG(3));
    std::lock_guard<std::mutex> l(Stripe(ARG(3)));
    s->enabled = false;
    s->released = true;
    Retire(std::move(s->dec));
  }
  Free(ARG(3));
  RT_RETURN(0);
}
GUEST_IMPORT(XMAInitializeContext) {
  // (context, XMA_CONTEXT_INIT*): in0 ptr, in0 packets, in1 ptr, in1 packets,
  // read offset (bits), out ptr, out blocks, work buffer, subframes, channels-1,
  // sample rate, loop start/end/count/subframes.
  uint32_t c = ARG(3), i = ARG(4);
  XmaSlot* s = Slot(c);
  std::lock_guard<std::mutex> l(Stripe(c));
  s->enabled = s->parked = false;
  memset(Host(c), 0, 0x40);
  St32(c + kIn0Ptr * 4, Ld32(i + 0));
  XSet(c, kIn0Count, Ld32(i + 4));
  St32(c + kIn1Ptr * 4, Ld32(i + 8));
  XSet(c, kIn1Count, Ld32(i + 12));
  XSet(c, kReadOffset, Ld32(i + 16));
  St32(c + kOutPtr * 4, Ld32(i + 20));
  XSet(c, kOutBlocks, Ld32(i + 24));
  St32(c + kWorkPtr * 4, Ld32(i + 28));
  XSet(c, kStereo, Ld32(i + 36) ? 1 : 0);
  XSet(c, kSampleRate, Ld32(i + 40));
  Retire(std::move(s->dec));  // a fresh stream
  g_xmaInits++;
  if (uint32_t loops = Ld32(i + 52)) {
    static int logged = 0;
    if (logged++ < 20)
      PS_LOG("audio", "XMA %08X: loop requested: start %u end %u count %u subframes %u/%u (not emulated)", c, Ld32(i + 44),
             Ld32(i + 48), loops, Ld32(i + 56), Ld32(i + 60));
  }
  static int logged = 0;
  if (logged++ < 4)
    PS_LOG("audio", "XMA context %08X: %u output blocks, %s, rate code %u", c, Ld32(i + 24),
           Ld32(i + 36) ? "stereo" : "mono", Ld32(i + 40));
  RT_RETURN(0);
}
GUEST_IMPORT(XMAEnableContext) {
  Slot(ARG(3))->enabled = true;
  g_xmaEnables++;
  XmaWake();
  RT_RETURN(0);
}
GUEST_IMPORT(XMADisableContext) {
  // (context, wait): the decoder holds the context's lock while it works on
  // it, so after this returns it is idle.
  XmaSlot* s = Slot(ARG(3));
  std::lock_guard<std::mutex> l(Stripe(ARG(3)));
  s->enabled = false;
  g_xmaDisables++;
  RT_RETURN(0);
}
#define XMA_LOCKED(body)                              \
  {                                                   \
    std::lock_guard<std::mutex> l(Stripe(ARG(3)));    \
    body;                                             \
  }
GUEST_IMPORT(XMASetInputBuffer0) {
  XMA_LOCKED(St32(ARG(3) + kIn0Ptr * 4, ARG(4)); XSet(ARG(3), kIn0Count, ARG(5)));
  RT_RETURN(0);
}
GUEST_IMPORT(XMASetInputBuffer1) {
  XMA_LOCKED(St32(ARG(3) + kIn1Ptr * 4, ARG(4)); XSet(ARG(3), kIn1Count, ARG(5)));
  RT_RETURN(0);
}
GUEST_IMPORT(XMASetInputBuffer0Valid) {
  static int logged = 0;
  if (logged++ < 3)
    PS_LOG("audio", "XMA %08X: input buffer 0 queued (%08X, header %08X)", ARG(3), Ld32(ARG(3) + kIn0Ptr * 4),
           Ld32(Ld32(ARG(3) + kIn0Ptr * 4)));
  XMA_LOCKED(XSet(ARG(3), kIn0Valid, 1));
  XmaWake();
  RT_RETURN(0);
}
GUEST_IMPORT(XMASetInputBuffer1Valid) {
  static int logged = 0;
  if (logged++ < 3)
    PS_LOG("audio", "XMA %08X: input buffer 1 queued (%08X, header %08X)", ARG(3), Ld32(ARG(3) + kIn1Ptr * 4),
           Ld32(Ld32(ARG(3) + kIn1Ptr * 4)));
  XMA_LOCKED(XSet(ARG(3), kIn1Valid, 1));
  XmaWake();
  RT_RETURN(0);
}
GUEST_IMPORT(XMAIsInputBuffer0Valid) {
  uint32_t v;
  XMA_LOCKED(v = XGet(ARG(3), kIn0Valid));
  RT_RETURN(v);
}
GUEST_IMPORT(XMAIsInputBuffer1Valid) {
  uint32_t v;
  XMA_LOCKED(v = XGet(ARG(3), kIn1Valid));
  RT_RETURN(v);
}
GUEST_IMPORT(XMASetInputBufferReadOffset) {
  // A jump (a seek or a loop) breaks the decoder's continuity across packets.
  XMA_LOCKED(if (XGet(ARG(3), kReadOffset) != ARG(4)) {
    XmaSlot* slot = Slot(ARG(3));
    slot->parked = false;
    XmaDecoder* dec = slot->dec.get();
    if (dec && dec->ctx) {
      avcodec_flush_buffers(dec->ctx);
      dec->pcm.clear();
      dec->pcmPos = 0;
      dec->drop = kXmaLead;
      dec->ended = false;
    }
  } XSet(ARG(3), kReadOffset, ARG(4)));
  RT_RETURN(0);
}
GUEST_IMPORT(XMASetOutputBufferValid) {
  XMA_LOCKED(XSet(ARG(3), kOutValid, 1));
  XmaWake();
  RT_RETURN(0);
}
GUEST_IMPORT(XMAIsOutputBufferValid) {
  uint32_t v;
  XMA_LOCKED(v = XGet(ARG(3), kOutValid));
  RT_RETURN(v);
}
GUEST_IMPORT(XMASetOutputBufferReadOffset) {
  XMA_LOCKED(XSet(ARG(3), kOutRead, ARG(4)));
  XmaWake();  // output space freed: refill it now
  RT_RETURN(0);
}
GUEST_IMPORT(XMAGetOutputBufferReadOffset) {
  uint32_t v;
  XMA_LOCKED(v = XGet(ARG(3), kOutRead));
  RT_RETURN(v);
}
GUEST_IMPORT(XMAGetOutputBufferWriteOffset) {
  // The game's player (829DF228) looks here for samples. If there are too few it
  // gives the sound up at once, for silence: its wait of 4 ms counts from the
  // start of the console's clock. The console had them ready; here the decoder
  // thread may be at another sound, or asleep, so what is missing is decoded now.
  // (Under half a ring: where a sound loops, up to 895 samples are skipped first.)
  uint32_t v, c = ARG(3);
  XmaSlot* s = Slot(c);
  {
    std::lock_guard<std::mutex> l(Stripe(c));
    uint32_t blocks = XGet(c, kOutBlocks);
    if (blocks && (XGet(c, kOutWrite) + blocks - XGet(c, kOutRead)) % blocks < blocks / 2 && s->enabled) {
      uint32_t before = XGet(c, kOutWrite);
      XmaStep(s);
      if (XGet(c, kOutWrite) != before) g_xmaAtOnce++;
    }
    v = XGet(c, kOutWrite);
  }
  RT_RETURN(v);
}

namespace rt {
void AudioReset() {
  for (Client& c : g_clients) {
    c.active = false;
    c.callback = c.arg = 0;
  }
  g_submitted = 0;
  memset(g_ring, 0, sizeof g_ring);
  g_writeFrame = 0;
  g_readSample = 0;
  g_underrunSamples = g_underrunEvents = 0;
  g_mixQueued = 0;
  g_mixLive = false;
  g_mixPending = g_mixGaps = g_mixMissed = 0;
  g_xmaDryLate = g_xmaDryIdle = 0;
  g_xmaEnds = g_xmaEndsEarly = g_xmaAtOnce = 0;
  {
    std::lock_guard<std::mutex> l(g_xmaMu);
    g_xma.clear();
    g_xmaSpare.clear();
  }
  g_xmaThread = false;
  if (g_wav) {
    fclose(g_wav);
    g_wav = nullptr;
  }
}
}  // namespace rt
