/* compiler/mir/mir_builder.h: builds one function inside a module, with optional SSA variables.
 *
 * Mutable source variables are MirVars (declare, def, use, seal), which the builder turns into block
 * parameters (Braun et al., Simple and Efficient Construction of SSA Form) and from which it removes the
 * trivial ones. The builder never inserts clones or drops: ownership is the caller's job and the verifier
 * checks it.
 *
 * The builder owns its scratch tables, freed by mir_b_into_func or mir_b_finish; the function it builds lives
 * in the module. Every MirBuilder ends with one of those two calls. */
#ifndef MS_COMPILER_MIR_MIR_BUILDER_H
#define MS_COMPILER_MIR_MIR_BUILDER_H

#include "base/map.h"
#include "compiler/mir/mir.h"

typedef uint32_t MirVar;

typedef struct MirVarInfo {
  MirTy ty;
  uint8_t mode;
  bool single;       /* defined exactly once, read only where that definition dominates */
  MirValue only_def; /* the one definition of a single variable, or MIR_NONE */
} MirVarInfo;

MS_LIST_DEFINE(MirVarInfoList, mir_var_info_list, MirVarInfo)
MS_LIST_DEFINE(MirVarList, mir_var_list, MirVar)

/* A variable's definition in one block. */
typedef struct MirVarBlock {
  MirVar var;
  MirBlock block;
} MirVarBlock;

static inline uint64_t mir_var_block_hash(const MirVarBlock *key) {
  return ms_hash_combine(ms_hash_int(key->var), ms_hash_int(key->block));
}

static inline bool mir_var_block_equal(const MirVarBlock *a, const MirVarBlock *b) {
  return a->var == b->var && a->block == b->block;
}

MS_MAP_DEFINE(MirDefMap, mir_def_map, MirVarBlock, MirValue, mir_var_block_hash, mir_var_block_equal)

/* What a block carries during construction. */
typedef struct MirBlockLinks {
  MirIdList preds; /* every edge into the block, with repeats */
  bool sealed;
  MirVarList waiting_var; /* block parameters waiting for the block to be sealed, with their variables */
  MirIdList waiting_param;
} MirBlockLinks;

MS_LIST_DEFINE(MirBlockLinksList, mir_block_links_list, MirBlockLinks)

typedef struct MirBuilder {
  MirModule *module;
  MirFunc func;
  MirBlock cur;
  MirLoc loc;
  MirVarInfoList vars;
  MirDefMap defs;             /* the value of a variable at the end of a block */
  MirBlockLinksList links;    /* by block */
  MirIdList forward;          /* by value: the value a removed trivial parameter stands for, or MIR_NONE */
  MirIdList def_block;        /* by value: block index where the instruction defining it was emitted, or MIR_NONE */
  MirIdList def_inst;         /* by value: instruction index within def_block[value] */
  MirIdList own_block;        /* by value: a block where MOP_ScopeOwn(value) was emitted, or MIR_NONE */
  uint32_t depth;
  bool failed; /* a read recursed too deep or met no definition; the function is not usable */
} MirBuilder;

/* Starts a function; the entry block is current and sealed. */
void mir_b_init(MirBuilder *builder, MirModule *module, MsName name, const MirParam *params, uint32_t count,
                MirTy ret);

/* A generated fast path: an internal function marked `inline(always)`. */
void mir_b_init_fast_path(MirBuilder *builder, MirModule *module, MsName name, const MirParam *params,
                          uint32_t count, MirTy ret);

/* Finishes without adding the function to the module: moves it to `out` with edge arguments naming removed
 * parameters replaced, and frees the scratch tables. False when the build failed. */
MS_NODISCARD bool mir_b_into_func(MirBuilder *builder, MirFunc *out);

/* Finishes and adds the function to the module; `*id` is its index. */
MS_NODISCARD bool mir_b_finish(MirBuilder *builder, uint32_t *id);

static inline MirFunc *mir_b_func(MirBuilder *builder) {
  return &builder->func;
}

static inline MirTy mir_b_ty(const MirBuilder *builder, MirValue value) {
  return mir_value_ty(&builder->func, value);
}

/* The instruction that defined `value` during construction, or NULL for parameters; sets `*block_out` if non-NULL. */
static inline const MirInst *mir_b_def_inst(const MirBuilder *builder, MirValue value, MirBlock *block_out) {
  if (value >= builder->def_block.len || builder->def_block.ptr[value] == MIR_NONE) {
    return NULL;
  }
  const MirBlock block = builder->def_block.ptr[value];
  if (block_out != NULL) {
    *block_out = block;
  }
  return &builder->func.blocks.ptr[block].insts.ptr[builder->def_inst.ptr[value]];
}

static inline MirBlock mir_b_current(const MirBuilder *builder) {
  return builder->cur;
}

static inline void mir_b_set_loc(MirBuilder *builder, MirLoc loc) {
  builder->loc = loc;
}

static inline void mir_b_switch_to(MirBuilder *builder, MirBlock block) {
  builder->cur = block;
}

/* Opens a debugger scope for code that runs in another function's frame but is emitted here (a default
 * argument): fault traces show `name` called from `call_line`. Every position set after it carries the
 * scope. Returns the scope to give mir_b_close_scope. */
uint32_t mir_b_open_scope(MirBuilder *builder, MsName name, uint32_t file, uint32_t call_line);
void mir_b_close_scope(MirBuilder *builder, uint32_t outer);

/* Writes the entry block's parameter values to `out[0..count)`; a missing one is MIR_NONE. */
void mir_b_params(const MirBuilder *builder, MirValue *out, uint32_t count);

MirBlock mir_b_new_block(MirBuilder *builder); /* starts unsealed */
MirValue mir_b_add_block_param(MirBuilder *builder, MirBlock block, MirTy ty, MirMode mode);

/* Emits an instruction; `res_ty` is MIR_NONE for one without a result. Returns the result value or MIR_NONE.
 * `args` is copied. */
MirValue mir_b_emit(MirBuilder *builder, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm,
                    MirTy res_ty);

MirValue mir_b_iconst(MirBuilder *builder, int64_t value);
MirValue mir_b_bconst(MirBuilder *builder, bool value);
MirValue mir_b_unit(MirBuilder *builder);
MirValue mir_b_binop(MirBuilder *builder, MirOp op, MirValue left, MirValue right); /* typed like `left` */
MirValue mir_b_shift(MirBuilder *builder, MirShift kind, MirValue left, MirValue right); /* typed like `left` */

/* `icmp`; ordered comparison of UInt64 operands uses `MCC_ULT..MCC_UGE`. */
MirValue mir_b_icmp(MirBuilder *builder, MirCc cc, MirValue left, MirValue right);
MirValue mir_b_select(MirBuilder *builder, MirValue cond, MirValue then, MirValue otherwise);
MirValue mir_b_list_new(MirBuilder *builder, MirTy elem, MirValue capacity);

/* `call` a module function; a borrowing variant passed where its ordinary alternative is expected is read as
 * one (`alt.plain`). */
MirValue mir_b_call(MirBuilder *builder, uint32_t func, const MirValue *args, uint32_t nargs);
MirValue mir_b_call_rt(MirBuilder *builder, uint32_t external, const MirValue *args, uint32_t nargs);

/* Terminators of the current block. */
void mir_b_br(MirBuilder *builder, MirBlock to, const MirValue *args, uint32_t nargs);
void mir_b_br_if(MirBuilder *builder, MirValue cond, MirBlock then, const MirValue *then_args, uint32_t nthen,
                 MirBlock otherwise, const MirValue *else_args, uint32_t nelse);
void mir_b_switch(MirBuilder *builder, MirValue value, const MirCase *cases, uint32_t ncases,
                  MirBlock fallback);
void mir_b_ret(MirBuilder *builder, MirValue value); /* MIR_NONE returns nothing */
void mir_b_fault(MirBuilder *builder, MirFault kind);
void mir_b_unreachable(MirBuilder *builder);

/* Variables. A single variable has exactly one definition that dominates every read. */
MirVar mir_b_declare_var(MirBuilder *builder, MirTy ty, MirMode mode);
MirVar mir_b_declare_single(MirBuilder *builder, MirTy ty, MirMode mode);
void mir_b_def_var(MirBuilder *builder, MirVar var, MirValue value);
MirValue mir_b_use_var(MirBuilder *builder, MirVar var);
void mir_b_seal_block(MirBuilder *builder, MirBlock block);

/* ---- arity emit and call helpers ---- */

static inline MirValue mir_b_emit0(MirBuilder *b, MirOp op, MirImm imm, MirTy ty) { return mir_b_emit(b, op, NULL, 0, imm, ty); }
static inline MirValue mir_b_emit1(MirBuilder *b, MirOp op, MirValue a, MirImm imm, MirTy ty) { return mir_b_emit(b, op, &a, 1, imm, ty); }
static inline MirValue mir_b_emit2(MirBuilder *b, MirOp op, MirValue a, MirValue c, MirImm imm, MirTy ty) {
  const MirValue args[2] = {a, c};
  return mir_b_emit(b, op, args, 2, imm, ty);
}
static inline MirValue mir_b_emit3(MirBuilder *b, MirOp op, MirValue a, MirValue c, MirValue d, MirImm imm, MirTy ty) {
  const MirValue args[3] = {a, c, d};
  return mir_b_emit(b, op, args, 3, imm, ty);
}
static inline MirValue mir_b_call1(MirBuilder *b, uint32_t fn, MirValue a) { return mir_b_call(b, fn, &a, 1); }
static inline MirValue mir_b_call2(MirBuilder *b, uint32_t fn, MirValue a, MirValue c) {
  const MirValue args[2] = {a, c};
  return mir_b_call(b, fn, args, 2);
}
static inline MirValue mir_b_call_rt1(MirBuilder *b, uint32_t ext, MirValue a) { return mir_b_call_rt(b, ext, &a, 1); }
static inline MirValue mir_b_call_rt2(MirBuilder *b, uint32_t ext, MirValue a, MirValue c) {
  const MirValue args[2] = {a, c};
  return mir_b_call_rt(b, ext, args, 2);
}

/* ---- typed instruction builders ---- */

static inline MirValue mir_b_slot(MirBuilder *b, MirTy ty) { return mir_b_emit0(b, MOP_Slot, mir_imm_ty(ty), MIR_PTR); }
static inline MirValue mir_b_load(MirBuilder *b, MirValue addr, MirTy ty) { return mir_b_emit1(b, MOP_Load, addr, mir_imm_ty(ty), ty); }
static inline MirValue mir_b_take(MirBuilder *b, MirValue addr, MirTy ty) { return mir_b_emit1(b, MOP_Take, addr, mir_imm_ty(ty), ty); }
static inline MirValue mir_b_load_or_take(MirBuilder *b, MirValue addr, MirTy ty, bool owns) {
  return mir_b_emit1(b, owns ? MOP_Take : MOP_Load, addr, mir_imm_ty(ty), ty);
}
static inline void mir_b_store(MirBuilder *b, MirValue addr, MirValue v) { (void)mir_b_emit2(b, MOP_Store, addr, v, mir_imm_none(), MIR_NONE); }
static inline void mir_b_put(MirBuilder *b, MirValue addr, MirValue v) { (void)mir_b_emit2(b, MOP_Put, addr, v, mir_imm_none(), MIR_NONE); }
static inline void mir_b_store_or_put(MirBuilder *b, MirValue addr, MirValue v, bool owns) {
  (void)mir_b_emit2(b, owns ? MOP_Put : MOP_Store, addr, v, mir_imm_none(), MIR_NONE);
}
static inline MirValue mir_b_slot_with(MirBuilder *b, MirTy ty, MirValue v, bool owns) {
  const MirValue slot = mir_b_slot(b, ty);
  mir_b_store_or_put(b, slot, v, owns);
  return slot;
}
static inline void mir_b_drop(MirBuilder *b, MirValue v) { (void)mir_b_emit1(b, MOP_Drop, v, mir_imm_none(), MIR_NONE); }
static inline void mir_b_drop_if_owned(MirBuilder *b, MirValue v) {
  if (v != MIR_NONE && mir_needs_drop(b->module, mir_b_ty(b, v))) {
    mir_b_drop(b, v);
  }
}
static inline void mir_b_disown(MirBuilder *b, MirValue v) { (void)mir_b_emit1(b, MOP_ScopeMark, v, mir_imm_int(MSM_DISOWN), MIR_NONE); }
static inline void mir_b_forget(MirBuilder *b, MirValue v) { (void)mir_b_emit1(b, MOP_Forget, v, mir_imm_none(), MIR_NONE); }
static inline MirValue mir_b_clone(MirBuilder *b, MirValue v, MirTy ty) { return mir_b_emit1(b, MOP_Clone, v, mir_imm_none(), ty); }
static inline MirValue mir_b_move_out(MirBuilder *b, MirValue v, MirTy ty) { return mir_b_emit1(b, MOP_MoveOut, v, mir_imm_none(), ty); }
static inline MirValue mir_b_type_desc(MirBuilder *b, MirTy ty) { return mir_b_emit0(b, MOP_TypeDesc, mir_imm_ty(ty), MIR_PTR); }
static inline MirValue mir_b_type_get(MirBuilder *b, MirValue v, uint32_t def, uint32_t f, MirTy ty) {
  return mir_b_emit1(b, MOP_TypeGet, v, mir_imm_field(def, f), ty);
}
static inline void mir_b_type_release(MirBuilder *b, MirValue v, uint32_t def, uint32_t mask) {
  (void)mir_b_emit1(b, MOP_TypeRelease, v, mir_imm_typemask(def, mask), MIR_NONE);
}
static inline MirValue mir_b_alt_tag(MirBuilder *b, MirValue v) { return mir_b_emit1(b, MOP_AltTag, v, mir_imm_none(), MIR_INT); }
static inline MirValue mir_b_alt_get(MirBuilder *b, MirValue v, uint32_t alt, uint32_t k, uint32_t f, MirTy ty) {
  return mir_b_emit1(b, MOP_AltGet, v, mir_imm_altfield(alt, k, f), ty);
}
static inline MirValue mir_b_alt_take(MirBuilder *b, MirValue v, uint32_t alt, uint32_t k, uint32_t f, MirTy ty) {
  return mir_b_emit1(b, MOP_AltTake, v, mir_imm_altfield(alt, k, f), ty);
}
static inline MirValue mir_b_alt_load_or_take(MirBuilder *b, MirValue v, uint32_t alt, uint32_t k, uint32_t f, MirTy ty, bool owns) {
  return mir_b_emit1(b, owns ? MOP_AltTake : MOP_AltGet, v, mir_imm_altfield(alt, k, f), ty);
}
/* `T?` is the alternative `none | some(T)`: these build and read it with the ordinary alternative operations. */
#define MIR_OPT_NONE 0u
#define MIR_OPT_SOME 1u
static inline uint32_t mir_b_opt_alt(const MirBuilder *b, MirTy opt) { return mir_ty_data(b->module, opt)->id; }
static inline MirValue mir_b_opt_is_some(MirBuilder *b, MirValue opt) {
  return mir_b_icmp(b, MCC_NE, mir_b_alt_tag(b, opt), mir_b_iconst(b, MIR_OPT_NONE));
}
static inline MirValue mir_b_opt_get(MirBuilder *b, MirValue opt, MirTy elem) {
  return mir_b_alt_get(b, opt, mir_b_opt_alt(b, mir_b_ty(b, opt)), MIR_OPT_SOME, 0, elem);
}
static inline MirValue mir_b_opt_some(MirBuilder *b, MirValue v, MirTy opt) { return mir_b_emit1(b, MOP_AltNew, v, mir_imm_case(mir_b_opt_alt(b, opt), MIR_OPT_SOME), opt); }
static inline MirValue mir_b_opt_view(MirBuilder *b, MirValue v, MirTy opt) { return mir_b_emit1(b, MOP_AltView, v, mir_imm_case(mir_b_opt_alt(b, opt), MIR_OPT_SOME), opt); }
static inline MirValue mir_b_opt_none(MirBuilder *b, MirTy opt) { return mir_b_emit0(b, MOP_AltNew, mir_imm_case(mir_b_opt_alt(b, opt), MIR_OPT_NONE), opt); }
static inline MirValue mir_b_opt_unbox(MirBuilder *b, MirValue opt, MirTy elem) {
  return mir_b_emit1(b, MOP_AltUnbox, opt, mir_imm_altfield(mir_b_opt_alt(b, mir_b_ty(b, opt)), MIR_OPT_SOME, 0), elem);
}
static inline void mir_b_alt_release(MirBuilder *b, MirValue v, uint32_t alt, uint32_t k, uint32_t mask) {
  (void)mir_b_emit1(b, MOP_AltRelease, v, mir_imm_altmask(alt, k, mask), MIR_NONE);
}
static inline MirValue mir_b_list_len(MirBuilder *b, MirValue list) { return mir_b_emit1(b, MOP_ListLen, list, mir_imm_none(), MIR_INT); }
static inline MirValue mir_b_str_lit(MirBuilder *b, MsSpan text) {
  return mir_b_emit0(b, MOP_StrLit, mir_imm_str(mir_add_string(b->module, text)), MIR_STR);
}
static inline MirValue mir_b_str_cstr(MirBuilder *b, const char *text) { return mir_b_str_lit(b, ms_span_of_text(text)); }
static inline MirValue mir_b_not(MirBuilder *b, MirValue v) { return mir_b_emit1(b, MOP_Not, v, mir_imm_none(), MIR_BOOL); }
static inline MirValue mir_b_ptr_field(MirBuilder *b, MirValue a, uint32_t def, uint32_t f) {
  return mir_b_emit1(b, MOP_PtrField, a, mir_imm_field(def, f), MIR_PTR);
}
static inline MirValue mir_b_ptr_alt(MirBuilder *b, MirValue a, uint32_t alt, uint32_t k, uint32_t f) {
  return mir_b_emit1(b, MOP_PtrAlt, a, mir_imm_altfield(alt, k, f), MIR_PTR);
}
static inline MirValue mir_b_ptr_of(MirBuilder *b, MirValue v) { return mir_b_emit1(b, MOP_PtrOf, v, mir_imm_none(), MIR_PTR); }
static inline MirValue mir_b_ptr_null(MirBuilder *b) { return mir_b_emit0(b, MOP_IConst, mir_imm_int(0), MIR_PTR); }
static inline MirValue mir_b_ptr_is_null(MirBuilder *b, MirValue a) { return mir_b_icmp(b, MCC_EQ, a, mir_b_ptr_null(b)); }
static inline MirValue mir_b_str_byte(MirBuilder *b, MirValue s, MirValue at) {
  const MirValue data = mir_b_emit1(b, MOP_StrData, s, mir_imm_none(), MIR_PTR);
  return mir_b_emit1(b, MOP_PtrLoadU, mir_b_emit2(b, MOP_PtrAdd, data, at, mir_imm_none(), MIR_PTR), mir_imm_int(1), MIR_INT);
}
static inline MirValue mir_b_closure_cap(MirBuilder *b, MirValue env, uint32_t i, MirTy ty) {
  return mir_b_emit1(b, MOP_ClosureCap, env, mir_imm_idx(i), ty);
}

/* ---- control-flow shortcuts ---- */

static inline void mir_b_jmp(MirBuilder *b, MirBlock to) { mir_b_br(b, to, NULL, 0); }
static inline void mir_b_cond(MirBuilder *b, MirValue c, MirBlock t, MirBlock e) { mir_b_br_if(b, c, t, NULL, 0, e, NULL, 0); }
static inline void mir_b_cond_seal(MirBuilder *b, MirValue c, MirBlock t, MirBlock e) {
  mir_b_cond(b, c, t, e);
  mir_b_seal_block(b, t);
  mir_b_seal_block(b, e);
}
static inline void mir_b_enter(MirBuilder *b, MirBlock blk) { mir_b_seal_block(b, blk); mir_b_switch_to(b, blk); }
static inline void mir_b_cond_enter(MirBuilder *b, MirValue c, MirBlock t, MirBlock e) { mir_b_cond_seal(b, c, t, e); mir_b_switch_to(b, t); }
static inline void mir_b_jmp_enter(MirBuilder *b, MirBlock blk) { mir_b_jmp(b, blk); mir_b_enter(b, blk); }

#endif
