/* compiler/mir/mir_pass.h: helpers shared by the MIR passes between lowering and the emitter, and the
 * per-function facts the emitter reads (frames, confined slots). A pass rewrites a module in place, builds
 * everything it adds in the module's arena, and returns whether it changed anything. */
#ifndef MS_COMPILER_MIR_MIR_PASS_H
#define MS_COMPILER_MIR_MIR_PASS_H

#include "compiler/mir/mir.h"

/* ---- shared helpers ---- */

/* The extern named `name`, declared on first use with the given borrowed parameters. */
uint32_t mir_extern_get(MirModule *module, MsSpan name, const MirTy *params, uint32_t nparams, MirTy ret,
                        bool leaf, MirRole role);

/* Whether a value of `ty` is plain memory (`allow_ptr`: pointers count as plain when dropping memory). */
bool mir_is_plain_memory(const MirModule *module, MirTy ty, bool allow_ptr);

/* Whether dropping a value of `ty` only returns memory (no file, connection or closure). */
bool mir_drops_plain_memory(const MirModule *module, MirTy ty);

/* A copy of `args` in the module's arena. */
MirValue *mir_args_copy(MirModule *module, const MirValue *args, uint32_t count);

/* Instruction constructors; the argument array is borrowed, so pass an arena copy. */
MirInst mir_inst(MirOp op, MirImm imm, MirValue res, MirLoc loc, MirValue *args, uint32_t count);

/* Appends to `block` an instruction with the given operands (copied into the module arena) and, unless `ty` is
 * MIR_NONE, a fresh result of that type; returns the result or MIR_NONE. */
MirValue mir_block_emit(MirModule *module, MirFunc *func, MirBlockData *block, MirOp op, const MirValue *args,
                        uint32_t count, MirImm imm, MirTy ty, MirLoc loc);

/* Replaces the instruction list of `block` by `insts`, releasing the old one; the list is moved. */
void mir_block_set_insts(MirBlockData *block, MirInstList *insts);

/* Every use of `from` in `func` (operands, conditions and block arguments) becomes `to`, which has the same
 * type. */
void mir_func_replace_uses(MirFunc *func, MirValue from, MirValue to);

/* An empty function with `func`'s signature: a pass that takes a function out of the module to rewrite it
 * leaves this behind, so a recursive call still reads which arguments the callee consumes and whether its
 * result borrows. */
MirFunc mir_func_stand_in(MirModule *module, const MirFunc *func);

/* Per function: whether it can reach a cancellation point (a poll, an indirect call, a runtime call that is
 * not a known leaf), directly or through a callee. One entry per function, in `arena`. */
bool *mir_parking_funcs(MsArena *arena, const MirModule *module);

/* Whether `inst` can reach a cancellation point; `parks` is mir_parking_funcs' result. */
bool mir_inst_parks(const MirModule *module, const bool *parks, const MirInst *inst);

/* What is known of the task's unwinding flag at a point in a block: it may be set after an instruction that
 * can reach a cancellation point (`pending`) or after a fault site (`faulted`, by `site`), until it is tested. */
typedef struct MirUnwindState {
  bool pending, faulted;
  MirValue site;
} MirUnwindState;

/* Moves `state` past `inst`. True when `inst` tests the flag: the state before the step says whether the
 * test can pass. */
bool mir_unwind_step(const MirModule *module, const bool *parks, const MirInst *inst, MirUnwindState *state);

/* Per block of `func`: whether the flag may be set when the block is entered. The flag is clear when a
 * function is entered and on the edge a test of it leaves by when it is clear. In `arena`. */
bool *mir_unwind_entries(MsArena *arena, const MirModule *module, const bool *parks, const MirFunc *func);

/* ---- facts the emitter reads ---- */

/* A flag per value of `func` (in `arena`), set for the `iface.borrow` results that may live in the frame
 * (used only by drops and by calls that do not return a view of them); NULL when there is none. */
bool *mir_framed_iface_borrows(MsArena *arena, const MirModule *module, const MirFunc *func);

/* The same for closure objects of closures that close nothing and that only drops and borrowing calls use. */
bool *mir_framed_closures(MsArena *arena, const MirModule *module, const MirFunc *func);

/* Whether a runtime call's result or the runtime may keep the address of an argument beyond the call. */
bool mir_extern_pins_argument(const MirExtern *external);

/* Which stack `slot`s of `func`, and which values flagged in `values` (NULL for none; values kept in a stack cell),
 * may share storage. Each is an object, numbered from 0 in value order: `value[object]` is its value and
 * `ordinal[value]` its number (MIR_NONE for a value that is not one). Row `o` of `conflict` (`words` words per row)
 * has a bit for every object that is live where `o` is made or written, which `o` must not share storage with.
 * A value kept in a cell is made where it is defined, and a block parameter where each predecessor ends. An object
 * with `shareable` false (a slot whose address is stored, returned, passed to a block or kept by the runtime)
 * keeps its place for the whole function. False when `func` has no object or is too large to analyse. */
typedef struct MirCellDeath {
  uint32_t block, index, object; /* the instruction after which `object` is not read again on any path out of the block */
} MirCellDeath;

typedef struct MirCellMap {
  uint32_t nobjects, words;
  const uint32_t *value, *ordinal;
  const uint64_t *conflict;
  const bool *shareable;
  const bool *promotable; /* only loaded, stored and copied: the backend keeps it in registers, so it needs no shared cell */
  const MirCellDeath *deaths; /* filled when the caller asks (MS_POISON_SLOTS), else NULL */
  uint32_t ndeaths;
} MirCellMap;

bool mir_cell_conflicts(MsArena *arena, const MirModule *module, const MirFunc *func, const bool *values,
                        bool want_deaths, MirCellMap *map);

/* ---- backend queries shared by emit and emit_cl ---- */

bool mir_call_temps_shared(const MirModule *module, const MirFunc *func, const MirInst *inst);
bool mir_extern_is_c(const MirModule *module, const MirExtern *def);
bool mir_fault_exit(const MirFunc *func, uint32_t block, uint32_t index, uint32_t *exit);
uint32_t mir_func_body_line(const MirFunc *func);
MirTy mir_list_elem(const MirModule *module, MirTy list_ty);

/* ---- generated glue table (formerly mir_glue.h) ---- */
typedef enum MirGlueKind {
  MG_DROP, MG_CLONE, MG_CLOSURE_DROP, MG_CLOSURE_DROP_FRAMED, MG_CLOSURE_CLONE,
  MG_BLOCK_DROP, MG_BLOCK_CLONE, MG_BLOCK_CLONE_DENY, MG_SLOT_DROP, MG_SLOT_COPY
} MirGlueKind;
typedef struct MirGlueEntry { uint8_t kind; uint32_t a; MirTy ty; uint32_t func; } MirGlueEntry;
MS_LIST_DEFINE(MirGlueEntryList, mir_glue_entry_list, MirGlueEntry)
typedef struct MirGlue { MirGlueEntryList entries; } MirGlue;
void mir_glue_free(MirGlue *glue);
uint32_t mir_glue_find(const MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a);

/* ---- MIR verifier (formerly mir_verify.h) ---- */
typedef struct MirVerifyError { MsSpan func; MirBlock block; MsSpan message; } MirVerifyError;
MS_LIST_DEFINE(MirVerifyErrorList, mir_verify_error_list, MirVerifyError)
typedef struct MirVerifyErrors { MsArena arena; MirVerifyErrorList errors; } MirVerifyErrors;
MS_NODISCARD MS_NONNULL bool mir_verify_module(const MirModule *module, bool require_locs, MirVerifyErrors *out);
void mir_verify_errors_free(MirVerifyErrors *errors);
void mir_verify_error_text(const MirVerifyError *error, MsStrBuild *out);

#endif
