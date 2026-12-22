#pragma once

namespace rt {
// Shadow Quality "Off" (Display tab): the game draws nothing into its shadow maps. Before boot or
// while the game runs, from any thread; it holds from the next frame. The other choices are sizes,
// which the renderer makes (gpu::MetalOptions::shadowScale).
void SetShadows(bool drawn);
}  // namespace rt
