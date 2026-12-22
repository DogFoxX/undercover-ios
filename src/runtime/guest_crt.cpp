// The game's memcpy and memset, done natively (0.1.0, thermals session).
//
// Both are the C library's, called all over the game: together 2-3% of the
// main thread's, RenderThread's and the audio mixer's own time on the desktop,
// recompiled as 8-, 4- and 1-byte loads and stores. Guest memory is the 360's
// bytes as they are (big-endian), so a native copy or fill of those bytes does
// what the game's routine does.
//
// - sub_82E26940 (memcpy: r3 dest, r4 source, r5 length; returns dest, so r3
//   is left as it is). It copies forward. When the destination starts inside
//   the source, after it, its 8-byte steps give a result of their own, so that
//   case still runs the game's routine. Otherwise memmove gives the same bytes.
// - 82E26E70 (memset: r3 dest, r4 the byte, r5 length; returns dest). The
//   recompiled one fills every byte since b17 (recomp/undercover.toml).
//
// What they leave in the scratch registers (r0, r4-r12, ctr, cr0) isn't kept:
// the game's code doesn't read those after a call. PS_GAME_CRT=1 runs the
// game's own routines instead (to compare).

#include <cstdlib>
#include <cstring>

#include "rt.h"

namespace {
bool GameCrt() {
  static const bool on = [] {
    const char* e = std::getenv("PS_GAME_CRT");
    return e && *e == '1';
  }();
  return on;
}
}  // namespace

PPC_FUNC_IMPL(__imp__sub_82E26940);
PPC_FUNC(sub_82E26940) {
  const uint32_t dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32;
  if (GameCrt() || (dst > src && dst - src < n)) {
    __imp__sub_82E26940(ctx, base);
    return;
  }
  if (n) memmove(base + dst, base + src, n);
}

PPC_FUNC_IMPL(__imp__sub_82E26E70);
PPC_FUNC(sub_82E26E70) {
  if (GameCrt()) {
    __imp__sub_82E26E70(ctx, base);
    return;
  }
  const uint32_t dst = ctx.r3.u32, n = ctx.r5.u32;
  if (n) memset(base + dst, ctx.r4.u8, n);
}
