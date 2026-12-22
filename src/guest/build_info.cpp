// Describes the recompiled build to the runtime (src/runtime/guest_build.h):
// tools/build_guest.py builds it into the guest library with the generated
// headers in out/recomp/ppc.
#include "ppc_config.h"
#include "ppc_context.h"

#include "../runtime/guest_build.h"

namespace rt {
extern const GuestBuild kGuestBuild = {"Title Update 3", PPC_IMAGE_BASE, PPC_IMAGE_SIZE, PPC_CODE_BASE, PPC_CODE_SIZE,
                                       PPCFuncMappings};
}  // namespace rt
