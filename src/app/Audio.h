#pragma once
// iOS audio output for the game: a RemoteIO unit pulling 48 kHz stereo from
// the runtime (runtime/audio.h).
void PSAudioStart();
void PSAudioStop();
// While the app is in the background (the game is paused too).
void PSAudioPause();
void PSAudioResume();
// Silence while the start message is over the game: the game plays on, unheard. Back on it fades in.
void PSAudioMute(bool muted);
