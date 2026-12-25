#pragma once
// What ProStreet's lifted routines (ps_code_*.cpp, made by tools/gen_prostreet.py) are compiled against.
#include <ppc_config.h>
#include <ppc_context.h>
namespace ps { void Dispatch(PPCContext& __restrict ctx, uint8_t* base, uint32_t target); }
#define PS_CALL(x) ps::Dispatch(ctx, base, x)
PPC_EXTERN_FUNC(__restfpr_14);
PPC_EXTERN_FUNC(__restfpr_17);
PPC_EXTERN_FUNC(__restfpr_18);
PPC_EXTERN_FUNC(__restfpr_19);
PPC_EXTERN_FUNC(__restfpr_20);
PPC_EXTERN_FUNC(__restfpr_21);
PPC_EXTERN_FUNC(__restfpr_22);
PPC_EXTERN_FUNC(__restfpr_23);
PPC_EXTERN_FUNC(__restfpr_24);
PPC_EXTERN_FUNC(__restfpr_25);
PPC_EXTERN_FUNC(__restfpr_26);
PPC_EXTERN_FUNC(__restfpr_27);
PPC_EXTERN_FUNC(__restfpr_28);
PPC_EXTERN_FUNC(__restgprlr_14);
PPC_EXTERN_FUNC(__restgprlr_17);
PPC_EXTERN_FUNC(__restgprlr_18);
PPC_EXTERN_FUNC(__restgprlr_21);
PPC_EXTERN_FUNC(__restgprlr_22);
PPC_EXTERN_FUNC(__restgprlr_23);
PPC_EXTERN_FUNC(__restgprlr_24);
PPC_EXTERN_FUNC(__restgprlr_25);
PPC_EXTERN_FUNC(__restgprlr_26);
PPC_EXTERN_FUNC(__restgprlr_27);
PPC_EXTERN_FUNC(__restgprlr_28);
PPC_EXTERN_FUNC(__restgprlr_29);
PPC_EXTERN_FUNC(__savefpr_14);
PPC_EXTERN_FUNC(__savefpr_17);
PPC_EXTERN_FUNC(__savefpr_18);
PPC_EXTERN_FUNC(__savefpr_19);
PPC_EXTERN_FUNC(__savefpr_20);
PPC_EXTERN_FUNC(__savefpr_21);
PPC_EXTERN_FUNC(__savefpr_22);
PPC_EXTERN_FUNC(__savefpr_23);
PPC_EXTERN_FUNC(__savefpr_24);
PPC_EXTERN_FUNC(__savefpr_25);
PPC_EXTERN_FUNC(__savefpr_26);
PPC_EXTERN_FUNC(__savefpr_27);
PPC_EXTERN_FUNC(__savefpr_28);
PPC_EXTERN_FUNC(__savegprlr_14);
PPC_EXTERN_FUNC(__savegprlr_17);
PPC_EXTERN_FUNC(__savegprlr_18);
PPC_EXTERN_FUNC(__savegprlr_21);
PPC_EXTERN_FUNC(__savegprlr_22);
PPC_EXTERN_FUNC(__savegprlr_23);
PPC_EXTERN_FUNC(__savegprlr_24);
PPC_EXTERN_FUNC(__savegprlr_25);
PPC_EXTERN_FUNC(__savegprlr_26);
PPC_EXTERN_FUNC(__savegprlr_27);
PPC_EXTERN_FUNC(__savegprlr_28);
PPC_EXTERN_FUNC(__savegprlr_29);
PPC_EXTERN_FUNC(ps_82A4A910);  // memcpy
PPC_EXTERN_FUNC(ps_82A4AE40);  // memset
