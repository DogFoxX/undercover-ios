#import "Audio.h"

#import <AVFAudio/AVFAudio.h>
#import <AudioToolbox/AudioToolbox.h>

#include <algorithm>
#include <atomic>

#include "../core/log.h"
#include "../runtime/audio.h"

static AudioUnit g_unit = nullptr;

static std::atomic<bool> g_muted{false};

void PSAudioMute(bool muted) { g_muted = muted; }

static OSStatus Render(void*, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32 frames,
                       AudioBufferList* io) {
  float* out = static_cast<float*>(io->mBuffers[0].mData);
  rt::AudioRead(out, frames);
  static float gain = 1;  // (only here)
  const float to = g_muted.load(std::memory_order_relaxed) ? 0 : 1;
  if (gain == 1 && to == 1) return noErr;
  const float step = to ? 1.f / 24000 : -1.f / 480;  // in over half a second, out over 10 ms
  for (UInt32 i = 0; i < frames; i++) {
    gain = std::min(1.f, std::max(0.f, gain + step));
    out[i * 2] *= gain;
    out[i * 2 + 1] *= gain;
  }
  return noErr;
}

// Where the sound goes and how much later it is heard there, as iOS reports it
// (Bluetooth headsets: usually most of the delay).
static void LogRoute(const char* what) {
  AVAudioSession* s = AVAudioSession.sharedInstance;
  AVAudioSessionPortDescription* o = s.currentRoute.outputs.firstObject;
  PS_LOG("audio", "%s: %.0f Hz hardware, %.1f ms buffer, %s (%s), output latency %.0f ms", what, s.sampleRate,
         s.IOBufferDuration * 1000, o.portName.UTF8String ?: "?", o.portType.UTF8String ?: "?", s.outputLatency * 1000);
}
static id g_routeObserver = nil;

void PSAudioStart() {
  if (g_unit) return;
  NSError* err = nil;
  AVAudioSession* s = AVAudioSession.sharedInstance;
  [s setCategory:AVAudioSessionCategoryPlayback error:&err];
  [s setPreferredSampleRate:48000 error:nil];
  [s setPreferredIOBufferDuration:0.01 error:nil];
  if (![s setActive:YES error:&err])
    PS_LOG("audio", "audio session failed: %s", err.localizedDescription.UTF8String);

  AudioComponentDescription d = {kAudioUnitType_Output, kAudioUnitSubType_RemoteIO, kAudioUnitManufacturer_Apple, 0, 0};
  AudioComponent c = AudioComponentFindNext(nullptr, &d);
  if (!c || AudioComponentInstanceNew(c, &g_unit) != noErr) {
    PS_LOG("audio", "no RemoteIO unit");
    g_unit = nullptr;
    return;
  }
  AudioStreamBasicDescription f = {};
  f.mSampleRate = 48000;
  f.mFormatID = kAudioFormatLinearPCM;
  f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
  f.mChannelsPerFrame = 2;
  f.mBitsPerChannel = 32;
  f.mBytesPerFrame = 8;
  f.mFramesPerPacket = 1;
  f.mBytesPerPacket = 8;
  AudioUnitSetProperty(g_unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f);
  AURenderCallbackStruct cb = {Render, nullptr};
  AudioUnitSetProperty(g_unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb);
  OSStatus st = AudioUnitInitialize(g_unit);
  if (st == noErr) st = AudioOutputUnitStart(g_unit);
  if (st != noErr) {
    PS_LOG("audio", "audio unit start failed: %d", (int)st);
    AudioComponentInstanceDispose(g_unit);
    g_unit = nullptr;
    return;
  }
  rt::AudioSetDeviceActive(true);
  LogRoute("output");
  g_routeObserver = [NSNotificationCenter.defaultCenter
      addObserverForName:AVAudioSessionRouteChangeNotification
                  object:nil
                   queue:nil
              usingBlock:^(NSNotification*) { LogRoute("output changed"); }];
}

void PSAudioStop() {
  if (!g_unit) return;
  if (g_routeObserver) [NSNotificationCenter.defaultCenter removeObserver:g_routeObserver];
  g_routeObserver = nil;
  rt::AudioSetDeviceActive(false);
  AudioOutputUnitStop(g_unit);
  AudioUnitUninitialize(g_unit);
  AudioComponentInstanceDispose(g_unit);
  g_unit = nullptr;
}

// The app left the foreground: the output stops but stays attached, so the
// game's audio driver waits for it (audio time stops with the game).
void PSAudioPause() {
  if (!g_unit) return;
  AudioOutputUnitStop(g_unit);
}

// Back in the foreground: the session may have been deactivated meanwhile.
void PSAudioResume() {
  if (!g_unit) return;
  NSError* err = nil;
  if (![AVAudioSession.sharedInstance setActive:YES error:&err])
    PS_LOG("audio", "audio session failed on resume: %s", err.localizedDescription.UTF8String);
  OSStatus st = AudioOutputUnitStart(g_unit);
  if (st != noErr) PS_LOG("audio", "audio unit restart failed: %d", (int)st);
}
