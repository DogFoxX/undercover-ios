#pragma once
// Audio output: the game's XAudio render driver frames (256 samples, 6
// channels, 48 kHz) are mixed down to stereo into a ring the platform's
// audio device reads from.
#include <cstdint>

namespace rt {

// Called by the platform audio device (any thread). Fills `frames` stereo
// float samples (interleaved L R) and advances the driver clock: the game's
// render callback runs once per 256 samples read. Missing data is silence.
void AudioRead(float* out, uint32_t frames);

// Tells the runtime a device is pulling samples (true) or not (false); while
// no device is attached the driver runs on a timer.
void AudioSetDeviceActive(bool active);

// After a session stop (the device stopped): forgets all audio and XMA state.
void AudioReset();

}  // namespace rt
