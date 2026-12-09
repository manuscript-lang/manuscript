/* compiler/mir/mir_c_abi.h: how a call of a C function passes a C struct (an `extern type` with fields) by value and
 * gets one back, decided once here for both back ends. The rules are the platform's C ABI: System V x86-64, AAPCS64
 * (and Apple's variant, whose stack arguments take only their own size) and Win64, for structs of up to 16 bytes (the
 * checker rejects bigger ones). A back end only maps the parts. */
#ifndef MS_COMPILER_MIR_MIR_C_ABI_H
#define MS_COMPILER_MIR_MIR_C_ABI_H

#include "compiler/mir/mir.h"
#include "compiler/mir/mir_layout.h"

/* MIR_CABI_APPLE_ARM64 is AAPCS64 with Apple's stack: each stack argument takes only its own size. */
typedef enum MirCAbi { MIR_CABI_SYSV, MIR_CABI_AAPCS64, MIR_CABI_WIN64, MIR_CABI_APPLE_ARM64 } MirCAbi;

/* The C ABI of the machine the compiler runs on, which is the machine it builds for. */
MirCAbi mir_c_abi_host(void);
/* True where a variadic call passes floating-point arguments in integer registers: Windows on x86-64 and on
 * arm64 (whose fixed arguments otherwise follow AAPCS64, so mir_c_abi_host does not say it). */
bool mir_c_abi_variadic_floats_in_ints(void);

/* How a back end that places arguments itself (Cranelift) passes one scalar argument of a C variadic call after the
 * declared parameters. The value is already promoted (lower_extern.c): an int or wider, or a double. A back end that
 * lets the compiler library do it (LLVM's `...` call) needs none of this. */
typedef enum MirCVarKind {
  MIR_CVAR_SCALAR,     /* in its own register type */
  MIR_CVAR_SEXT64,     /* widened to 64 bits (Apple arm64 gives every variadic argument an 8-byte stack slot) */
  MIR_CVAR_ZEXT64,
  MIR_CVAR_FLOAT_BITS, /* the double's bits in an integer register (Windows) */
} MirCVarKind;
MirCVarKind mir_c_vararg_kind(MirCAbi abi, MirLeaf leaf);
/* Apple arm64 passes every variadic argument on the stack: a caller fills the 8 integer and 8 float registers first. */
bool mir_c_vararg_stack_only(MirCAbi abi);

/* The C layout of the leaves of `ty`: each field at its natural alignment in declaration order, a nested struct
 * aligned and padded as a whole. `offsets` receives one offset per leaf of `ty` (mir_leaves). */
MirMemLayout mir_c_layout(MirLayouts *layouts, MirTy ty, uint32_t *offsets);

/* Whether `ty` is a C struct: an `extern type` with fields, whose fields the checker holds to C values and C structs. */
bool mir_is_c_struct(const MirModule *module, MirTy ty);

/* One register's worth of a struct: `kind` bits read from (or written to) the struct's bytes at `offset`. A float
 * part may carry two floats' bits (System V packs them into one SSE register). */
typedef enum MirCPartKind { MIR_CPART_I8, MIR_CPART_I16, MIR_CPART_I32, MIR_CPART_I64, MIR_CPART_F32, MIR_CPART_F64 } MirCPartKind;

typedef struct MirCPart {
  uint8_t kind; /* a MirCPartKind */
  uint32_t offset;
} MirCPart;

typedef enum MirCPass {
  MIR_CPASS_PLAIN,   /* not a struct: passed as any other extern parameter or result */
  MIR_CPASS_PARTS,   /* one per part: in registers, or on the stack when `memory` */
  MIR_CPASS_ADDRESS, /* the address of a copy the caller makes */
  MIR_CPASS_SRET     /* a result written through a hidden pointer the caller passes */
} MirCPass;

enum { MIR_C_MAX_PARTS = 4 };

typedef struct MirCArg {
  uint8_t pass; /* a MirCPass */
  uint8_t nparts;
  bool memory; /* C passes it on the stack: see MirCSig */
  MirCPart parts[MIR_C_MAX_PARTS];
  uint32_t size, align; /* the struct's C layout; the copy area is `size` rounded up to 16 */
} MirCArg;

/* The classification of one extern: `params` holds one entry per parameter.
 *
 * C may put a struct on the stack while a later argument still takes a free register; a back end assigns registers
 * and stack slots in parameter order, so when `any_memory` it passes every operand that is not `memory` first, then
 * one unused filler per register left free (`free_ints` I64s, `free_floats` F64s), then the `memory` ones in order. */
typedef struct MirCSig {
  MirCArg ret;
  MirCArg *params;
  bool any_memory;
  uint8_t free_ints, free_floats;
} MirCSig;

/* Classifies the parameters and the result of extern `def` under `abi` into `sig`, whose `params` has room for
 * `def->nparams` entries. Returns false, leaving `sig` unspecified, when `def` is not a C function (`c_abi`) or
 * neither a parameter nor the result is a C struct: the call then takes the usual path. */
bool mir_c_classify(MirLayouts *layouts, const MirExtern *def, MirCAbi abi, bool places_varargs, MirCSig *sig);

/* Classifies extern `def` for the host (mir_c_classify); on true, free `sig` with mir_c_sig_free. */
bool mir_c_sig(MirLayouts *layouts, const MirExtern *def, MirCSig *sig);
/* As mir_c_sig, and a C variadic `def` is classified too, its extra arguments placed like the declared ones (all on
 * the stack on Apple arm64). For a back end that places arguments itself; LLVM's `...` call does that natively. */
bool mir_c_sig_placed(MirLayouts *layouts, const MirExtern *def, MirCSig *sig);
void mir_c_sig_free(MirCSig *sig);

/* The bytes of the C-layout copy that parameter `param` of `def` (UINT32_MAX: its result) needs, 0 for none. */
uint32_t mir_c_slot_bytes(MirLayouts *layouts, const MirExtern *def, uint32_t param);

/* The bytes of the copy area a struct of `arg` needs: its size rounded up to 16, so every part can read whole. */
static inline uint32_t mir_c_area_bytes(const MirCArg *arg) {
  return (arg->size + 15u) / 16u * 16u;
}

/* Writes to `order` the order a back end passes the parameters of `sig` in (MirCSig): parameter indices, and
 * MIR_C_FILLERS where the fillers go. `order` has room for `nparams + 1`; returns how many it wrote. */
#define MIR_C_FILLERS UINT32_MAX
uint32_t mir_c_operand_order(const MirCSig *sig, uint32_t nparams, uint32_t *order);

/* Whether every parameter and the result of `def` that is not a struct is a C value passed directly (or a Void
 * result): the checker accepts only those beside a C struct, so false is a compiler bug. */
bool mir_c_plain_ok(MirLayouts *layouts, const MirExtern *def, const MirCSig *sig);

#endif
