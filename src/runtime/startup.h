#pragma once
// How far the game's start is, for the start message that the app shows over it.

namespace rt {

enum class Startup {
  Loading,      // nothing yet, or the startup videos
  StartScreen,  // the Start screen asks for START and takes it (or another screen waits for the player before it)
};
Startup StartupReached();  // any thread

void NoteScreenWaits();  // a screen that takes input is there (driving.cpp). The game's main thread

// The session ended.
void StartupReset();

}  // namespace rt
