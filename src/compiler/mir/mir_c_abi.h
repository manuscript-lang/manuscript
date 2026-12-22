/* compiler/mir/mir_c_abi.h: C struct by-value and variadic ABI classification for System V, AAPCS64, and Win64. */
#ifndef MS_COMPILER_MIR_MIR_C_ABI_H
#define MS_COMPILER_MIR_MIR_C_ABI_H

#include "compiler/mir/mir.h"
#include "compiler/mir/mir_layout.h"

typedef enum MirCAbi { MIR_CABI_SYSV, MIR_CABI_AAPCS64, MIR_CABI_WIN64, MIR_CABI_APPLE_ARM64 } MirCAbi;
MirCAbi mir_c_abi_host(void);
bool mir_c_abi_variadic_floats_in_ints(void);

typedef enum MirCVarKind { MIR_CVAR_SCALAR, MIR_CVAR_SEXT64, MIR_CVAR_ZEXT64, MIR_CVAR_FLOAT_BITS } MirCVarKind;
MirCVarKind mir_c_vararg_kind(MirCAbi abi, MirLeaf leaf);
bool mir_c_vararg_stack_only(MirCAbi abi);
MirMemLayout mir_c_layout(MirLayouts *layouts, MirTy ty, uint32_t *offsets);
bool mir_is_c_struct(const MirModule *module, MirTy ty);

typedef enum MirCPartKind { MIR_CPART_I8, MIR_CPART_I16, MIR_CPART_I32, MIR_CPART_I64, MIR_CPART_F32, MIR_CPART_F64 } MirCPartKind;
typedef struct MirCPart { uint8_t kind; uint32_t offset; } MirCPart;
typedef enum MirCPass { MIR_CPASS_PLAIN, MIR_CPASS_PARTS, MIR_CPASS_ADDRESS, MIR_CPASS_SRET } MirCPass;
enum { MIR_C_MAX_PARTS = 4 };
typedef struct MirCArg { uint8_t pass, nparts; bool memory; MirCPart parts[MIR_C_MAX_PARTS]; uint32_t size, align; } MirCArg;
typedef struct MirCSig { MirCArg ret, *params; bool any_memory, indirect; uint8_t free_ints, free_floats; } MirCSig;

bool mir_c_classify(MirLayouts *layouts, const MirExtern *def, MirCAbi abi, bool places_varargs, MirCSig *sig);
bool mir_c_sig(MirLayouts *layouts, const MirExtern *def, MirCSig *sig);
bool mir_c_sig_placed(MirLayouts *layouts, const MirExtern *def, MirCSig *sig);
void mir_c_sig_free(MirCSig *sig);
uint32_t mir_c_slot_bytes(MirLayouts *layouts, const MirExtern *def, uint32_t param);
static inline uint32_t mir_c_area_bytes(const MirCArg *arg) { return (arg->size + 15u) / 16u * 16u; }

#define MIR_C_FILLERS UINT32_MAX
uint32_t mir_c_operand_order(const MirCSig *sig, uint32_t nparams, uint32_t *order);
bool mir_c_plain_ok(MirLayouts *layouts, const MirExtern *def, const MirCSig *sig);

#endif
