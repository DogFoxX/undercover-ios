#pragma once
#include <functional>
#include <string>

namespace rt {

void SetMotionBlur(bool enabled);

// Reserves guest memory, mounts the ISO, loads default.xex, starts the GPU
// front end and the game's main thread. Returns false (with err) on failure.
bool Boot(const std::string& isoPath, const std::string& appRoot, std::string* err);

// Stops the running game and releases its memory and state (quit to the
// launcher); Boot may be called again afterwards. Not from a game thread.
// `releaseRenderer` runs once no game code runs and before guest memory is
// released: finish and delete the renderer there.
void Shutdown(const std::function<void()>& releaseRenderer = {});

// Blocks until the game's main thread exits (desktop host).
void WaitForExit();

}  // namespace rt
