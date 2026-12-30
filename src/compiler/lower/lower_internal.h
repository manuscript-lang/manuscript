/* compiler/lower/lower_internal.h: internal lowering state and helpers shared across src/compiler/lower/. */
#ifndef MS_COMPILER_LOWER_LOWER_INTERNAL_H
#define MS_COMPILER_LOWER_LOWER_INTERNAL_H

#include "compiler/check/properties.h"
#include "compiler/lower/lower.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_c_abi.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/hir/hir.h"

MS_MAP_DEFINE(LowerTyMap, lower_ty_map, uint32_t, uint32_t, ms_hash_u32_key, ms_equal_u32_key)

enum { LOWER_MAX_ARGS = 64 };

/* A lowerable function or method in its declaring module, keyed per concrete instance. */
typedef struct LowerTarget {
  uint32_t module, node, nvariables;
  const MsFunc *func;
  MsName name;
  MsTy ty, receiver;
  const MsTy *variables;
  uint8_t receiver_flags;
  bool place; /* the function itself, which takes `hold` parameters by address and returns an address; unset, a
                 call reads the result through its reader (`lower_target_place`) */
} LowerTarget;

typedef struct LowerInstance {
  LowerTarget target;
  const MsTy *args;
  uint32_t nargs, func;
  bool lowered;
} LowerInstance;
MS_LIST_DEFINE(LowerInstanceList, lower_instance_list, LowerInstance)

typedef struct LowerSubst {
  const MsTy *vars, *args;
  size_t count;
} LowerSubst;

typedef struct LowerDefault {
  const MsExpr *expr;
  uint32_t module, func;
  MirTy ty, record;
  LowerSubst subst;
  bool lowered;
} LowerDefault;
MS_LIST_DEFINE(LowerDefaultList, lower_default_list, LowerDefault)

typedef struct LowerGlue {
  MirTy ty;
  uint32_t eq, hash;
  bool lowered;
} LowerGlue;
MS_LIST_DEFINE(LowerGlueList, lower_glue_list, LowerGlue)

typedef struct LowerSource {
  MirTy mir;
  MsTy checked;
} LowerSource;
MS_LIST_DEFINE(LowerSourceList, lower_source_list, LowerSource)

typedef struct Lower {
  MsCheckProgram *program;
  MirModule *module;
  MsStrBuild *error;
  uint32_t unwinding;
  bool failed, verify_mode;
  LowerTyMap types, views;
  MsNames instance_keys, vtable_keys;
  LowerInstanceList instances;
  LowerDefaultList defaults;
  LowerGlueList glues;
  LowerSourceList sources;
  MirIdList vtables, hooked, files;
} Lower;

typedef struct LowerPick {
  MirBlock alt, join;
  MirValue result;
} LowerPick;

#define lower_fail(cx, ...) (ms_strbuild_append_text((cx)->error, "internal compiler error: "), lower_user_fail(cx, __VA_ARGS__))
#define lower_user_fail(cx, ...) ((cx)->failed = true, ms_strbuild_printf((cx)->error, __VA_ARGS__), ms_strbuild_append_byte((cx)->error, '\n'), false)
#define lower_fail_val(cx, ...) (lower_fail((cx), __VA_ARGS__), MIR_NONE)

/* ---- driver, instances & types (lower_func.c, lower_types.c) ---- */

void lower_init(Lower *cx, MsCheckProgram *program, MirModule *module, MsStrBuild *error);
void lower_release(Lower *cx);
bool lower_pending(Lower *cx);
bool lower_default_bodies(Lower *cx, bool *progressed);
bool lower_glue_bodies(Lower *cx, bool *progressed);
LowerTarget lower_symbol_target(const Lower *cx, MsSymbolId symbol);
uint32_t lower_instance(Lower *cx, const LowerTarget *target, const MsTy *args, uint32_t nargs, const LowerSubst *caller);
uint32_t lower_operation_method(Lower *cx, MsTy receiver, MsName name, const MsTy *args, uint32_t nargs, MsTy instantiated, bool place);
const MsMethodEntry *lower_resolve_operation(Lower *cx, MsTy receiver, MsName name);
uint32_t lower_method_function(Lower *cx, const MsMethodEntry *entry, MsTy receiver, const MsTy *args, uint32_t nargs, MsTy instantiated, const MsTy *targs, uint32_t ntargs, bool place);
uint32_t lower_named_method(Lower *cx, MsTy receiver, MsHook hook);
uint32_t lower_own_method(Lower *cx, MsTy receiver, MsProperty property);
MsTy lower_source_type(const Lower *cx, MirTy ty);
uint32_t lower_file(Lower *cx, uint32_t module);
MirTy lower_type(Lower *cx, const LowerSubst *subst, MsTy ty);
MirTy lower_meta_partial_type(Lower *cx, MsTy rec_ms);
MirTy lower_meta_case_partial_type(Lower *cx, MsTy enum_ms, uint32_t case_idx);
MirTy lower_result_view(Lower *cx, const LowerSubst *subst, MsTy ty);
void lower_type_text(Lower *cx, const LowerSubst *subst, MsTy ty, MsStrBuild *out);
MsName lower_trace_name(Lower *cx, MsTy receiver, MsName name);
MirValue lower_shape(Lower *cx, MirBuilder *b, MirTy ty);

/* ---- HIR lowering entry points (hir_lower.c, hir_lower_c.c) ---- */

bool lower_hir_try_body(Lower *cx, uint32_t index, const MirFunc *stub, const LowerSubst *subst);
uint32_t lower_hir_try_test(Lower *cx, uint32_t module_index, const MsDecl *decl, MirTy test_fn);
bool lower_hir_default_body(Lower *cx, const LowerDefault *item);
MirValue lower_hir_vtable_native(Lower *cx, MirBuilder *b, MsTy recv, MsName op_name, const MirMethodSig *sig,
                                 MirTy data_ty, const MirValue *args, MirValue recv_slot);

/* ---- vtables, readers & static constants (lower_vtable.c) ---- */

uint32_t lower_vtable(Lower *cx, const LowerSubst *subst, MsTy receiver, MsTy iface);
MirValue lower_place_read(Lower *cx, MirBuilder *b, MirValue addr, MirTy ret, bool nullable, bool ret_borrowed);
uint32_t lower_operation_reader(Lower *cx, MirTy iface_ty, uint32_t index, bool nullable, const MirTy *params,
                                uint32_t nparams, MirTy ret);
bool lower_constant_is_view(Lower *cx, const MsFacts *facts, const MsExpr *expr);
MirValue lower_constant_view(Lower *cx, MirBuilder *b, const MsFacts *facts, const MsExpr *expr);
bool lower_parse_float_lit(MsSpan text, bool is_f32, bool neg, double *out);
bool lower_const_number(Lower *cx, uint32_t expr_mod, const MsExpr *expr, MirTy ty, uint64_t *bits);

/* ---- resource closers (lower_close.c) ---- */

uint32_t lower_part_close(Lower *cx, MsTy ty);
void lower_emit_list_close_body(Lower *cx, MirBuilder *b, MirValue list, MirValue start, bool reverse,
                                uint32_t part_close);
uint32_t lower_resource_closer(Lower *cx, MsTy concrete, MirTy data_ty);
uint32_t lower_resource_parts_closer(Lower *cx, MsTy concrete, MirTy data_ty);
uint32_t lower_vtable_close_drop(Lower *cx, MsTy receiver, MirTy data_ty);
void lower_close_check(MirBuilder *b, MirValue result);

/* ---- pure shared MIR/runtime/symbol helpers (lower_util.c) ---- */

MsName lower_fmt_name(Lower *cx, const char *fmt, ...) MS_PRINTF(2, 3);
MsName lower_rt_type_op_name(Lower *cx, const char *prefix, MsSpan type_span, MsSpan op);
uint32_t lower_rt_extern(Lower *cx, const char *name, const MirParam *params, uint32_t count, MirTy ret, bool leaf);
MirValue lower_b_rt1(Lower *cx, MirBuilder *b, const char *name, MirValue a, MirTy ret);
MirValue lower_b_rt2(Lower *cx, MirBuilder *b, const char *name, MirValue a, MirValue c, MirTy ret);
MirValue lower_b_rt3(Lower *cx, MirBuilder *b, const char *name, MirValue a, MirValue c, MirValue d, MirTy ret);
uint32_t lower_ptr_reserve(Lower *cx, const char *what, uint32_t nparams, MirTy ret);
uint32_t lower_closure_func(Lower *cx, MirTy fn_ty, const MirTy *captures, uint32_t count);
bool lower_install_built(Lower *cx, uint32_t slot, MirBuilder *b, bool ok, MirFuncKind kind, MirLinkage linkage);
LowerSubst lower_subst_copy(MsArena *arena, LowerSubst subst);
uint32_t lower_drop_thunk(Lower *cx, const char *prefix, MirTy ty);
const MsSymbol *lower_find_std_fn(const Lower *cx, MsSpan name, bool require_external);
const char *fn_native_repr(MsSpan type);
MirRole fn_native_role(MsSpan name);
bool fn_native_is_leaf(MsSpan name);
bool fn_number_bits(MsSpan text, uint64_t *out);
MirValue lower_slot_eq(Lower *cx, MirBuilder *b, MirValue left, MirValue right, MirTy ty);
MirValue lower_slot_hash(Lower *cx, MirBuilder *b, MirValue value, MirTy ty);
MirValue lower_array_eq(Lower *cx, MirBuilder *b, MirValue left, MirValue right, MirTy array);
MirValue lower_array_hash(Lower *cx, MirBuilder *b, MirValue value, MirTy array,
                          MirValue (*element)(Lower *, MirBuilder *, MirValue),
                          MirValue (*combine)(Lower *, MirBuilder *, MirValue, MirValue));

static inline MirMemLayout lower_type_mem(const MirModule *m, MirTy ty) {
  MirLayouts l;
  mir_layouts_init(&l, m);
  const MirMemLayout mem = mir_type_mem(&l, ty);
  mir_layouts_free(&l);
  return mem;
}
static inline MirMemLayout lower_c_mem(const MirModule *m, MirTy ty) {
  MirLayouts l;
  mir_layouts_init(&l, m);
  const MirMemLayout mem = mir_c_layout(&l, ty, NULL);
  mir_layouts_free(&l);
  return mem;
}

/* ---- inline helpers ---- */

static inline MsTy lower_apply_subst(const Lower *cx, const LowerSubst *subst, MsTy ty) {
  if (ty == MS_TY_NONE || subst == NULL || subst->count == 0 || !ms_ty_has_variable(&cx->program->types, ty)) return ty;
  return ms_ty_subst(&cx->program->types, ty, subst->vars, subst->args, subst->count);
}

static inline void lower_set_module_name(const MsCheckProgram *program, uint32_t entry_module, MirModule *module) {
  if (entry_module >= program->modules.len) return;
  MsSpan stem = ms_names_span(program->names, program->modules.ptr[entry_module].file);
  for (size_t at = stem.len; at > 0; at--) {
    if (stem.ptr[at - 1] == '/' || stem.ptr[at - 1] == '\\') {
      stem = (MsSpan){stem.ptr + at, stem.len - at};
      break;
    }
  }
  if (stem.len > 3 && ms_span_is_text((MsSpan){stem.ptr + stem.len - 3, 3}, ".ms")) stem.len -= 3;
  module->name = mir_name(module, stem);
}

static inline MirValue lower_b_unwinding(Lower *cx, MirBuilder *b) {
  if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, true);
  return mir_b_call_rt(b, cx->unwinding, NULL, 0);
}

static inline void lower_call_void_rt(Lower *cx, MirBuilder *b, const char *name) {
  (void)mir_b_call_rt(b, lower_rt_extern(cx, name, NULL, 0, MIR_VOID, false), NULL, 0);
}

static inline MirBlock lower_b_new_block(MirBuilder *b, bool cold) {
  const MirBlock bb = mir_b_new_block(b);
  if (cold) mir_b_func(b)->blocks.ptr[bb].cold = true;
  return bb;
}

static inline MirValue lower_u64_const(MirBuilder *b, uint64_t val) {
  return mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)val), MIR_UINT64);
}

/* Whether a function with a body takes a parameter with `flags` by address because something outlives the call
 * and keeps stored borrows (`keeps`): its result, or what the caller passes for a `var` parameter. A `hold` parameter
 * is what those borrows point into, so the callee needs where the caller keeps it. Read from the signature alone, so
 * the caller and the callee agree. */
static inline bool lower_held_by_address(bool keeps, uint8_t flags) {
  return keeps && (flags & MS_PARAM_HOLD) != 0 && (flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) == 0;
}

/* A function written with a plain `&T` result and a body returns the address of a part of a `hold` parameter:
 * each `hold` parameter arrives as an address and the result is an address. Its body is lowered once, in that
 * form. A call that only reads goes through the function's reader, a generated adapter that puts each held
 * argument in a slot, calls the function and loads the part. */
static inline HirPlaceResult lower_target_place(const Lower *cx, const LowerTarget *t) {
  return t->func == NULL ? HIR_PLACE_NONE : hir_place_result(cx->program, t->module, t->node, t->func);
}

static inline MsSymbolId fn_symbol_at(const Lower *cx, MsNodeRef d) { return ms_check_decl_symbol(cx->program, d.module, d.node); }

static inline LowerTarget lower_method_target(const MsMethodEntry *e) {
  return (LowerTarget){
      e->module,
      e->source->id,
      (uint32_t)e->variables.len,
      &e->source->func,
      e->source->func.name,
      e->ty,
      e->receiver,
      e->variables.ptr,
      (uint8_t)((e->source->mutating ? MS_PARAM_VAR : 0) | (e->source->consuming ? MS_PARAM_MOVE : 0) |
                (e->source->holding ? MS_PARAM_HOLD : 0)),
      false,
  };
}

static inline bool mir_is_narrow_int(MirTy ty) {
  return ty == MIR_INT8 || ty == MIR_INT16 || ty == MIR_INT32 || ty == MIR_UINT8 || ty == MIR_UINT16 || ty == MIR_UINT32;
}
static inline bool fn_is_c_ptr_builtin(const MsTyTable *t, MsTy ty) {
  return ms_ty_is(t, ty, MS_BUILTIN_Ptr) || ms_ty_is(t, ty, MS_BUILTIN_ConstPtr);
}
static inline bool lower_name_is(const Lower *cx, MsName n, const char *t) {
  return ms_span_is_text(ms_names_span(cx->program->names, n), t);
}

static inline bool lower_result_def(const MirModule *m, MirTy ty, uint32_t *id_out) {
  if (ty == MIR_NONE) return false;
  const MirTyData *d = mir_ty_data(m, ty);
  if (d->kind != MK_ALTERNATIVE || m->alts.ptr[d->id].std != MSTD_RESULT) return false;
  if (id_out != NULL) *id_out = d->id;
  return true;
}

/* Text, bytes and interface values are views by nature (own/own.c), whatever spelled the type: a `&` result of
 * one of them, or of a nullable one, is the view by value, never an address. A generic function or operation
 * is decided by the type its result has in each use. */
static inline bool lower_ty_is_view(const MirModule *m, MirTy ty) {
  if (ty == MIR_NONE) return false;
  const MirTyData *d = mir_ty_data(m, ty);
  if (d->is_opt) d = mir_ty_data(m, d->elem);
  return d->kind == MK_STR || (d->kind == MK_TYPE && m->type_defs.ptr[d->id].bytes) || d->kind == MK_IFACE;
}

static inline bool lower_is_iface_or_opt(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  return d->kind == MK_IFACE || (d->is_opt && mir_ty_data(m, d->elem)->kind == MK_IFACE);
}

static inline uint32_t *lower_mask_words(Lower *cx, uint32_t nfields, uint32_t *single, uint32_t *nwords) {
  *nwords = (nfields + 31u) / 32u;
  *single = 0;
  return *nwords <= 1 ? single : MS_ARENA_NEW_ARRAY(&cx->module->arena, uint32_t, *nwords);
}
static inline void lower_mask_set(uint32_t *words, uint32_t i) { words[i / 32u] |= UINT32_C(1) << (i % 32u); }
static inline void lower_ret_undef(MirBuilder *b, bool borrowed) {
  const MirValue u = b->func.ret != MIR_VOID ? mir_b_emit0(b, MOP_Const, (MirImm){.tag = MI_NONE, .a = borrowed ? 2u : 1u}, b->func.ret) : MIR_NONE;
  mir_b_ret(b, u);
}

static inline uint32_t lower_b_finish(MirBuilder *b) {
  uint32_t id = MIR_NONE;
  return mir_b_finish(b, &id) ? id : MIR_NONE;
}
static inline void lower_b_discard(MirBuilder *b) {
  MirFunc unused = {0};
  (void)mir_b_into_func(b, &unused);
  mir_func_release(&unused);
}
static inline MirValue lower_b_thunk_begin(Lower *cx, MirBuilder *b, MsName name, MirTy ty, MirMode mode, MirTy ret) {
  mir_b_init(b, cx->module, name, &(const MirParam){ty, (uint8_t)mode}, 1, ret);
  b->func.linkage = ML_INTERNAL;
  MirValue arg = MIR_NONE;
  mir_b_params(b, &arg, 1);
  return arg;
}

static inline LowerPick lower_pick_begin(MirBuilder *b, MirValue cond, MirTy ty, MirMode mode) {
  const MirBlock then_blk = mir_b_new_block(b), alt_blk = mir_b_new_block(b), join_blk = mir_b_new_block(b);
  const MirValue result = mir_b_add_block_param(b, join_blk, ty, mode);
  mir_b_cond_enter(b, cond, then_blk, alt_blk);
  return (LowerPick){alt_blk, join_blk, result};
}
static inline void lower_pick_else(MirBuilder *b, const LowerPick *p, MirValue then_val) {
  mir_b_br(b, p->join, &then_val, 1);
  mir_b_switch_to(b, p->alt);
}
static inline MirValue lower_pick_end(MirBuilder *b, const LowerPick *p, MirValue else_val) {
  mir_b_br(b, p->join, &else_val, 1);
  mir_b_enter(b, p->join);
  return p->result;
}

/* A nullable view of the part at `addr`, where a null address means none. A boxed nullable is that address. */
static inline MirValue lower_opt_view_at(MirBuilder *b, MirValue addr, MirTy opt) {
  const MirTy elem = mir_ty_data(b->module, opt)->elem;
  if (mir_ty_opt_boxed(b->module, elem)) return mir_b_emit1(b, MOP_Conv, addr, mir_imm_none(), opt);
  const LowerPick pick = lower_pick_begin(b, mir_b_ptr_is_null(b, addr), opt, MM_BORROW);
  lower_pick_else(b, &pick, mir_b_opt_none(b, opt));
  return lower_pick_end(b, &pick, mir_b_opt_view(b, mir_b_load(b, addr, elem), opt));
}

static inline MirBlock lower_branch_fail(MirBuilder *b, MirValue cond, bool fail_when_true, bool cold) {
  const MirBlock fail = lower_b_new_block(b, cold), pass = mir_b_new_block(b);
  mir_b_cond_seal(b, cond, fail_when_true ? fail : pass, fail_when_true ? pass : fail);
  mir_b_switch_to(b, fail);
  return pass;
}

void lower_buf_parts(const MirModule *m, MirBuilder *b, MirValue seq, MirTy seq_ty, MirValue *ptr_opt_out,
                     MirValue *len_int_out, MirValue *cap_int_out);
MirValue lower_build_list(Lower *cx, MirBuilder *b, MirTy list_ty, MirTy elem, const MirValue *items, uint32_t count);

#endif
