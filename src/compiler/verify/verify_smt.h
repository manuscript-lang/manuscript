/* compiler/verify/verify_smt.h: shared MIR-to-SMT encoder types and interfaces across
 * verify_smt_val.c, verify_mir_rt.c, verify_mir.c, and verify_z3.c. */
#ifndef MS_COMPILER_VERIFY_VERIFY_SMT_H
#define MS_COMPILER_VERIFY_VERIFY_SMT_H

#include "compiler/lower/lower.h"
#include "compiler/mir/mir.h"
#include "compiler/verify/verify_internal.h"

typedef struct TrackedSym {
  MsSpan smt_name;
  MsSpan display_name;
  bool is_bool;
  bool is_string;
} TrackedSym;

MS_LIST_DEFINE(TrackedSymList, tracked_sym_list, TrackedSym)

typedef struct VCObligation {
  uint32_t id;
  bool check_vacuity;
  uint32_t module_index;
  MsPos pos;
  MsSpan label;
  MsSpan decls;
  MsSpan asserts;
  MsSpan target;
  TrackedSym *syms;
  uint32_t nsyms;
} VCObligation;

MS_LIST_DEFINE(VCObligationList, vc_obligation_list, VCObligation)

typedef struct PtrStep {
  bool is_index;    /* false: struct field index; true: list element index */
  uint32_t field;   /* struct field index */
  MsSpan idx_expr;  /* Int SMT expression for list index */
} PtrStep;

typedef struct SVal SVal;
struct SVal {
  MirTy ty;
  MsSpan expr;      /* Int/Bool/Float/String/Seq/Array-values */
  MsSpan present;   /* Bool for Opt, Int tag for Alt, (Array K Bool) for Map/Set */
  MsSpan keys;      /* (Seq K) insertion-ordered keys for Map and Set */
  SVal *fields;     /* MK_TYPE fields, MK_ALT case payloads (flattened), or MK_OPT inner */
  uint32_t nfields;
  uint32_t ptr_slot; /* UINT32_MAX if not a pointer */
  PtrStep *ptr_path;
  uint32_t ptr_depth;
  MirTy meta_ty;    /* MK_PTR from TypeDesc/Shape: the described MirTy */
  uint32_t fn_id;   /* MK_FN from ClosureNew/FuncAddr: target MirFunc id (MIR_NONE if none) */
  bool valid;
};

typedef struct SmtSlot {
  MirTy ty;
  SVal val;
} SmtSlot;

typedef struct SmtCtx {
  VerifyCtx *vctx;
  MirModule *mod;
  const MsVerifyLowered *vl;
  MsStrBuild decls;
  MsStrBuild asserts;
  VCObligationList obs;
  TrackedSymList syms;
  SmtSlot *slots;
  uint32_t nslots;
  uint32_t cap_slots;
  uint32_t next_id;
  uint32_t call_depth;
  uint32_t cur_module;
  MsSpan cur_context;
  bool in_verify_block;
  bool require_as_vc; /* inside a callee called from verified code: require() becomes a VC */
  bool unsupported;          /* sticky within a context: something was not modeled */
  bool unsupported_reported; /* this context already reported MSV009 */
} SmtCtx;

/* ---- verify_smt_val.c ---- */
MsSpan smt_fmt(MsArena *arena, const char *fmt, ...);
MsSpan smt_fresh_name(SmtCtx *c, const char *prefix);
MsSpan smt_share_span(SmtCtx *c, const char *sort, MsSpan expr);
MsSpan smt_not(SmtCtx *c, MsSpan a);
MsSpan smt_and(SmtCtx *c, MsSpan a, MsSpan b);
MsSpan smt_or(SmtCtx *c, MsSpan a, MsSpan b);
MsSpan smt_implies(SmtCtx *c, MsSpan a, MsSpan b);
MsSpan smt_int_lit(MsArena *arena, int64_t v);
MsSpan smt_float_lit(MsArena *arena, double v, bool is_f32);
MsSpan smt_str_lit(MsArena *arena, MsSpan raw);

bool mir_ty_is_int(MirTyKind k);
bool mir_ty_is_unsigned(MirTyKind k);
bool mir_ty_int_bounds(MirTyKind k, MsSpan *lo, MsSpan *hi);
MsSpan smt_int_in_range(SmtCtx *c, MirTy ty, MsSpan e);
MsSpan smt_int_wrap(SmtCtx *c, MirTy ty, MsSpan e);
SVal smt_int_checked(SmtCtx *c, MirTy ty, MsSpan e, MsSpan path_cond, MsPos pos);
bool mir_ty_is_map(const MirModule *mod, MirTy ty, MirTy *k_out, MirTy *v_out);
bool mir_ty_is_set(const MirModule *mod, MirTy ty, MirTy *e_out);
MsSpan mir_smt_sort(SmtCtx *c, MirTy ty);

SVal sval_invalid(void);
SVal sval_void(void);
SVal sval_bool(MsSpan expr);
SVal sval_int(MirTy ty, MsSpan expr);
SVal sval_str(MsSpan expr);
SVal sval_default(SmtCtx *c, MirTy ty);
SVal sval_fresh(SmtCtx *c, MirTy ty, const char *hint, MsSpan track_name);
SVal sval_ite(SmtCtx *c, MsSpan cond, SVal t, SVal f);
MsSpan sval_eq(SmtCtx *c, SVal a, SVal b);

/* Ordered Map & Set operations (preserving insertion order via `keys: (Seq K)`). */
SVal smt_map_empty(SmtCtx *c, MirTy map_ty);
SVal smt_map_set(SmtCtx *c, SVal m, SVal k, SVal v);
SVal smt_map_remove(SmtCtx *c, SVal m, SVal k);
SVal smt_map_get(SmtCtx *c, SVal m, SVal k, MirTy opt_ty);
SVal smt_map_contains(SmtCtx *c, SVal m, SVal k);
SVal smt_map_length(SmtCtx *c, SVal m);
SVal smt_map_keys(SmtCtx *c, SVal m, MirTy list_ty);
SVal smt_map_values(SmtCtx *c, SVal m, MirTy list_ty);

SVal smt_set_empty(SmtCtx *c, MirTy set_ty);
SVal smt_set_add(SmtCtx *c, SVal s, SVal elem);
SVal smt_set_remove(SmtCtx *c, SVal s, SVal elem);
SVal smt_set_contains(SmtCtx *c, SVal s, SVal elem);
SVal smt_set_length(SmtCtx *c, SVal s);
SVal smt_set_values(SmtCtx *c, SVal s, MirTy list_ty);

/* Slot memory operations for MK_PTR. */
uint32_t smt_slot_alloc(SmtCtx *c, MirTy ty, SVal init);
SVal smt_ptr_of_slot(uint32_t slot_id);
SVal smt_ptr_field(SmtCtx *c, SVal ptr, uint32_t field_idx);
SVal smt_ptr_index(SmtCtx *c, SVal ptr, MsSpan idx_expr);
SVal smt_slot_load(SmtCtx *c, SVal ptr);
void smt_slot_store(SmtCtx *c, SVal ptr, SVal val, MsSpan path_cond);

/* ---- verify_mir_rt.c ---- */
SVal mir_eval_call_rt(SmtCtx *c, MsSpan rt_name, const SVal *args, uint32_t nargs,
                      MirTy ret_ty, MsSpan path_cond, MsPos pos);

/* ---- verify_mir.c ---- */
void smt_emit_vc(SmtCtx *c, uint32_t mod_idx, MsPos pos, MsSpan label, MsSpan goal, bool check_vacuity);
void smt_emit_unsupported(SmtCtx *c, uint32_t mod_idx, MsPos pos, MsSpan label);
void smt_reset_context(SmtCtx *c, uint32_t mod_idx, MsSpan ctx_name);
SVal mir_exec_func(SmtCtx *c, uint32_t func_id, const SVal *args, uint32_t nargs, MsSpan entry_cond);

/* ---- verify_z3.c ---- */
void verify_z3_solve_all(VerifyCtx *vctx, const VCObligation *obs, uint32_t nobs);

#endif
