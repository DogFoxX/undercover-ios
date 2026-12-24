// Undercover Exposed's vinyls and hints. The places of the vinyls in VINYLS.BIN are a table in the program (two, by a setting):
// ours instead, with the mod's own file (src/modbuild/exposed.cpp, "tables\\vinyls").
#include <cstring>
#include <string>

#include "files.h"
#include "guest_build.h"
#include "rt.h"

PPC_FUNC_IMPL(__imp__sub_828BC908);
PPC_FUNC(sub_828BC908) {
  constexpr uint32_t kTable = 0x831C3E94, kDiscs = 0x830F8478;
  if (rt::Ld32(kTable) == kDiscs) {
    const auto d = rt::ReadModFile("tables\\vinyls");
    if (const uint32_t at = d.empty() ? 0 : rt::Alloc(rt::Region::Virtual, uint32_t(d.size()))) {
      memcpy(rt::Host(at), d.data(), d.size());
      for (uint32_t t : {kTable - 8, kTable}) rt::St32(t, at), rt::St32(t + 4, uint32_t(d.size() / 12));
      PS_LOG("mods", "vinyls: %zu", d.size() / 12);
    }
  }
  __imp__sub_828BC908(ctx, base);
}

// A hint's picture (r3 its name's hash) comes from a streamed pack (DYNTEX.BIN) that has none for the mod's: one of the
// game's is loaded for them. What is drawn is in the mod's pictures (hd_textures.cpp).
PPC_FUNC_IMPL(__imp__sub_823B1AF0);
PPC_FUNC(sub_823B1AF0) {
  constexpr auto hash = [](const char* s, int i) {
    uint32_t h = 0xFFFFFFFF;
    for (; *s; s++) h = h * 33 + uint8_t(*s);
    return h * 33 + uint32_t('0' + i);
  };
  for (int i = 0; i < 3; i++)
    if (ctx.r3.u32 == hash("HT_UCE_PRES_", i)) {
      ctx.r3.u64 = hash("HT_CAREER_EVENTSELECT_", i);
      break;
    }
  __imp__sub_823B1AF0(ctx, base);
}
