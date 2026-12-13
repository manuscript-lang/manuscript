/* compiler/mir/mir_pass.h: MIR pass helpers, backend queries, glue table, and verifier API. */
#ifndef MS_COMPILER_MIR_MIR_PASS_H
#define MS_COMPILER_MIR_MIR_PASS_H

#include "compiler/mir/mir.h"

uint32_t mir_extern_get(MirModule *module, MsSpan name, const MirTy *params, uint32_t nparams, MirTy ret, bool leaf, MirRole role);
bool mir_is_plain_memory(const MirModule *module, MirTy ty, bool allow_ptr);
bool mir_drops_plain_memory(const MirModule *module, MirTy ty);
MirValue *mir_args_copy(MirModule *module, const MirValue *args, uint32_t count);
MirInst mir_inst(MirOp op, MirImm imm, MirValue res, MirLoc loc, MirValue *args, uint32_t count);
MirValue mir_block_emit(MirModule *module, MirFunc *func, MirBlockData *block, MirOp op, const MirValue *args, uint32_t count, MirImm imm, MirTy ty, MirLoc loc);
void mir_block_set_insts(MirBlockData *block, MirInstList *insts);
MirFunc mir_func_stand_in(MirModule *module, const MirFunc *func);
bool *mir_parking_funcs(MsArena *arena, const MirModule *module);
bool mir_inst_parks(const MirModule *module, const bool *parks, const MirInst *inst);

typedef struct MirUnwindState { bool pending, faulted; MirValue site; } MirUnwindState;
bool mir_unwind_step(const MirModule *module, const bool *parks, const MirInst *inst, MirUnwindState *state);
bool *mir_unwind_entries(MsArena *arena, const MirModule *module, const bool *parks, const MirFunc *func);
bool *mir_framed_iface_borrows(MsArena *arena, const MirModule *module, const MirFunc *func);
bool *mir_framed_closures(MsArena *arena, const MirModule *module, const MirFunc *func);

bool mir_call_temps_shared(const MirModule *module, const MirFunc *func, const MirInst *inst);
bool mir_extern_is_c(const MirModule *module, const MirExtern *def);
bool mir_fault_exit(const MirFunc *func, uint32_t block, uint32_t index, uint32_t *exit);
uint32_t mir_func_body_line(const MirFunc *func);
MirTy mir_list_elem(const MirModule *module, MirTy list_ty);

typedef enum MirGlueKind {
  MG_DROP, MG_CLONE, MG_CLOSURE_DROP, MG_CLOSURE_DROP_FRAMED, MG_CLOSURE_CLONE,
  MG_BLOCK_DROP, MG_BLOCK_CLONE, MG_BLOCK_CLONE_DENY, MG_SLOT_DROP, MG_SLOT_COPY
} MirGlueKind;
typedef struct MirGlueEntry { uint8_t kind; uint32_t a; MirTy ty; uint32_t func; } MirGlueEntry;
MS_LIST_DEFINE(MirGlueEntryList, mir_glue_entry_list, MirGlueEntry)
typedef struct MirGlue { MirGlueEntryList entries; } MirGlue;
void mir_glue_free(MirGlue *glue);
uint32_t mir_glue_find(const MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a);

typedef struct MirVerifyError { MsSpan func; MirBlock block; MsSpan message; } MirVerifyError;
MS_LIST_DEFINE(MirVerifyErrorList, mir_verify_error_list, MirVerifyError)
typedef struct MirVerifyErrors { MsArena arena; MirVerifyErrorList errors; } MirVerifyErrors;
MS_NODISCARD MS_NONNULL bool mir_verify_module(const MirModule *module, bool require_locs, MirVerifyErrors *out);
void mir_verify_errors_free(MirVerifyErrors *errors);
void mir_verify_error_text(const MirVerifyError *error, MsStrBuild *out);

#endif
