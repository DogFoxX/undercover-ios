#pragma once
// Aspect Ratio "fill" (Display tab): on a screen wider than 16:9 the game's 3D views get wider (more to see at the
// sides), its HUD and menus keep their 16:9 place in the middle, their backgrounds and shades reach the screen's
// edges, and videos stay 16:9.
//
// The game still draws 1280x720, with everything squeezed horizontally by 16:9 / screen about the centre: the 3D
// views' projection (more of the world in the same pixels), the matrix of the 2D pieces, and the quads that go
// straight on the screen (video, mirror). The presenter stretches each frame back out to the screen's width. The
// Metal renderer draws those 1280 guest pixels across with screen / 16:9 times more host pixels
// (gpu::MetalOptions::widthFactor), so the stretch adds no blur: 100% on a 19.5:9 screen is 1565x720.
#include <cstdint>

namespace rt {

// The screen's width / height; 0 (or 16:9 or narrower) turns it off. Before boot.
void SetAspectFill(double screenAspect);
// VdSwap: whether the frame being handed over is to be stretched to the screen.
bool AspectFrameDone();
// 16:9 / the picture's shape: what the game draws is that much narrower in its frame (1: off).
double AspectSqueeze();

constexpr uint32_t kSwapFillMagic = 0x46494C4C;  // 'FILL' in the swap packet (gpu.cpp)

}  // namespace rt
