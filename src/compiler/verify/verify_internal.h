/* compiler/verify/verify_internal.h: internal types shared across compiler/verify/. */
#ifndef MS_COMPILER_VERIFY_INTERNAL_H
#define MS_COMPILER_VERIFY_INTERNAL_H

#include "compiler/lower/lower.h"
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pipeline.h"
#include "compiler/opt/opt.h"
#include "compiler/verify/verify.h"

typedef enum MsVerifyTrust {
  MS_VT_PROVEN = 0,
  MS_VT_ASSUMED = 1,
  MS_VT_UNVERIFIED = 2
} MsVerifyTrust;

typedef struct MsVerifyFuncInfo {
  uint8_t trust;                 /* MsVerifyTrust */
  bool has_loops;                /* local CFG contains a back-edge */
  bool counted_loop;             /* natural loop matches counted induction pattern */
  bool trans_has_loops;          /* local or transitive user-callee loop */
  bool trans_has_uncounted_loop; /* local or transitive user-callee non-counted loop */
  bool trans_has_indirect;       /* local or transitive user-callee indirect call */
  bool trans_has_fault_sites;    /* local or transitive user-callee unguarded fault site */
} MsVerifyFuncInfo;

typedef struct MsVerifyLeanMeta {
  const MirModule *module;
  const MsVerifyLowered *lowered;
  const MsVerifyFuncInfo *finfo; /* length module->funcs.len */
  MsSpan only_filter;
  uint32_t proven_count;
  uint32_t assumed_count;
  uint32_t unverified_count;
} MsVerifyLeanMeta;

static inline bool ms_verify_is_uint_kind(MirTyKind k) {
  return k == MK_UINT8 || k == MK_UINT16 || k == MK_UINT32 || k == MK_UINT64;
}

static inline bool ms_verify_is_int_kind(MirTyKind k) {
  return k == MK_INT || k == MK_INT8 || k == MK_INT16 || k == MK_INT32 || ms_verify_is_uint_kind(k);
}

static inline bool ms_verify_is_int_ty(const MirModule *m, MirTy ty) {
  return ms_verify_is_int_kind((MirTyKind)mir_ty_data(m, mir_ty_unscoped(ty))->kind);
}

static inline bool ms_verify_is_uint_ty(const MirModule *m, MirTy ty) {
  return ms_verify_is_uint_kind((MirTyKind)mir_ty_data(m, mir_ty_unscoped(ty))->kind);
}

static inline uint32_t ms_verify_clone_callee(const MirModule *m, MirTy ty) {
  const MirTyData *cd = mir_ty_data(m, mir_ty_unscoped(ty));
  if (cd == NULL) return 0;
  if (cd->kind == MK_TYPE) return m->type_defs.ptr[cd->id].clone_fn1;
  if (cd->kind == MK_ALTERNATIVE && !cd->is_opt) return m->alts.ptr[cd->id].clone_fn1;
  return 0;
}

static inline MirValue ms_verify_strip_clone(const MirInst *const *defs, uint32_t nvals, MirValue v) {
  for (uint32_t s = 0; s < nvals && v < nvals && defs[v] != NULL && defs[v]->op == MOP_Clone &&
                       defs[v]->nargs >= 1 && defs[v]->args[0] != v;
       s++) {
    v = defs[v]->args[0];
  }
  return v;
}

static inline bool ms_verify_const_i64(const MirModule *m, const MirFunc *fn, const MirInst *const *defs,
                                       uint32_t nvals, MirValue v, int64_t *out) {
  if (v >= nvals || defs[v] == NULL) return false;
  const MirInst *d = defs[v];
  if (d->op != MOP_Const || d->imm.tag != MI_INT || d->imm.a != 0) return false;
  if (mir_ty_data(m, mir_ty_unscoped(mir_value_ty(fn, v)))->kind == MK_UINT64 && d->imm.i < 0) return false;
  *out = d->imm.i;
  return true;
}

/* Classifies an extern name against the Lean `Manuscript.Runtime` contract table. */
MsVerifyTrust ms_verify_extern_trust(MsSpan name);

/* Shared Lean formatting helpers (`verify_lean.c`). */
void ms_lean_ident(MsStrBuild *out, MsSpan raw);
void ms_lean_string(MsStrBuild *out, MsSpan text);
void ms_lean_comment_span(MsStrBuild *out, MsSpan text);
void ms_lean_byte_list(MsStrBuild *out, MsSpan bytes);
void ms_lean_int_lit(MsStrBuild *out, int64_t v, bool is_u64);
void ms_lean_typed_int(MsStrBuild *out, int64_t v, bool is_u64);
void ms_lean_emit_tpl(MsStrBuild *out, const char *tpl, const MsSpan *args);
const char *ms_lean_ty_kind(const MirModule *m, MirTy ty);
void ms_verify_copy_findings(MsArena *arena, const MsVerifyFinding *ptr, size_t len, MsVerifyResult *out);

void ms_verify_emit_lean_ir(const MirModule *module, const MsVerifyLowered *lowered,
                            MsSpan only_filter, MsArena *arena, MsVerifyLeanMeta *meta_out,
                            MsStrBuild *out);
void ms_verify_emit_lean_proofs(MsVerifyLeanMeta *meta, MsStrBuild *out);

/* Shared lifting helpers (`verify_lean_proofs.c` <-> `verify_lean_lift.c` <-> `verify_lean_coll.c`). */
typedef enum MsVerifyCollKind {
  MS_VC_NONE = 0,
  MS_VC_BYTES,
  MS_VC_LIST,
  MS_VC_SET,
  MS_VC_MAP
} MsVerifyCollKind;

MsVerifyCollKind ms_verify_coll_kind(const MirModule *m, uint32_t tid);
bool ms_verify_is_liftable_record(const MirModule *m, uint32_t tid);
bool ms_verify_is_liftable_alt(const MirModule *m, uint32_t aid);
bool ms_verify_is_liftable_iface(const MirModule *m, uint32_t iid);
bool ms_verify_is_liftable_ty(const MirModule *m, MirTy ty);
bool ms_verify_ty_has_fn(const MirModule *m, MirTy ty);
void ms_verify_emit_lean_type(const MirModule *m, MirTy ty, MsStrBuild *out);
void ms_verify_emit_range_prop(const MirModule *m, MirTy ty, const char *expr, MsStrBuild *out);
void ms_verify_emit_default_val(const MirModule *m, MirTy ty, MsStrBuild *out);
void ms_verify_emit_lean_types(const MirModule *m, MsArena *scratch, MsStrBuild *out);

typedef struct LitBuf {
  MsSpan *elems;
  int64_t *offs;
  uint32_t len, cap;
} LitBuf;

typedef struct PathStep {
  bool is_alt;
  uint32_t field_idx;
  uint32_t rec_tid;
  uint32_t alt_id;
  uint32_t case_idx;
} PathStep;

typedef struct SymVal {
  bool valid;
  MsSpan expr;
  bool is_slot;
  uint32_t slot_id;
  PathStep *field_path;
  uint32_t path_len;
  bool is_const_bool;
  bool const_bool;
  bool is_const_int;
  int64_t const_int;
  bool is_empty_coll;
  uint8_t list_tag; /* 0=none, 1=Buf[T], 2=data ptr, 3=elem ptr, 4=alloc literal buf */
  MirTy elem_ty;
  MsSpan idx_expr;
  bool has_src_slot;
  uint32_t src_slot_id;
  PathStep *src_field_path;
  uint32_t src_path_len;
  bool has_mul_lhs;
  MirValue mul_lhs;
  int64_t mul_const;
  LitBuf *lit_buf;
  int64_t lit_off;
  bool is_cap_env; /* closure param 0 env pointer */
  bool is_cap_ptr; /* pointer to capture slot `cap_idx` */
  uint32_t cap_idx;
} SymVal;

typedef struct GivenSym {
  MirTy ty;
  MirValue val;
} GivenSym;

typedef struct LoopFrame {
  uint32_t hdr;
  uint32_t pre_nslots;
  bool early_ret;
  uint32_t *mut_slots;
  uint32_t nmut_slots;
  uint8_t *mut_seen;
  bool mut_seen_any;
} LoopFrame;

typedef struct MsVerifyLiftEnv {
  const bool *lifted_fn;
  const bool *mut_recv_fn;
  const bool *is_closure_fn;
  const bool *iface_m_lifted;
  uint32_t max_iface_methods;
} MsVerifyLiftEnv;

typedef struct LiftCx {
  const MirModule *m;
  const MirFunc *fn;
  MsVerifyLiftEnv env;
  MsArena scratch;
  MirLayouts layouts;
  SymVal *vals;
  MsSpan *slot_exprs;
  MirTy *slot_tys;
  uint32_t nslots, cap_slots, tmp_counter;
  GivenSym *givens;
  uint32_t ngivens, cap_givens;
  uint8_t *in_stack;
  uint8_t *is_loop_hdr;
  LoopFrame *loop_stack;
  uint32_t loop_depth;
  bool is_verify_block, is_mut_method, failed;
} LiftCx;

void ms_verify_lift_cx_init(LiftCx *c, const MirModule *m, const MirFunc *fn, const MsVerifyLiftEnv *env,
                            bool counted_loop, bool is_verify_block, bool is_mut_method);
void ms_verify_lift_cx_free(LiftCx *c);
MsSpan ms_verify_lift_copy_sb(LiftCx *c, MsStrBuild *sb);
MsSpan ms_verify_lift_val_expr(LiftCx *c, MirValue v);
void ms_verify_lift_indent(MsStrBuild *out, uint32_t n);
void ms_verify_lift_emit_field_read(MsSpan base, const PathStep *path, uint32_t n, MsStrBuild *out);
void ms_verify_lift_emit_field_update(const MirModule *m, MsSpan base, const PathStep *path, uint32_t idx, uint32_t n,
                                      MsSpan nv, MsStrBuild *out);
void ms_verify_lift_read_slot(const LiftCx *c, uint32_t slot_id, const PathStep *path, uint32_t path_len,
                              MsStrBuild *out);
bool ms_verify_lift_write_slot(LiftCx *c, uint32_t slot_id, const PathStep *path, uint32_t path_len, MsSpan nv,
                               bool is_early_ret_blk);
void ms_verify_lift_read_list_elem(const LiftCx *c, const SymVal *sv, bool apply_field_path, MsStrBuild *out);
bool ms_verify_lift_note_slot_mut(LiftCx *c, uint32_t slot_id, bool is_early_ret_blk);
bool ms_verify_is_modeled_std_fn(const MirModule *m, uint32_t fid, bool *may_fault_out);
bool ms_verify_lift_coll_ext(LiftCx *c, const MirInst *in, MsSpan ename, MsStrBuild *expr, bool *out_set_res);
bool ms_verify_lift_coll_call(LiftCx *c, const MirInst *in, MirTy rty, uint32_t *indent, MsStrBuild *out,
                              MsStrBuild *expr, bool *out_set_res);
bool ms_verify_lift_coll_type_new(LiftCx *c, const MirInst *in, MirTy rty, MsStrBuild *expr, bool *out_set_res);
bool ms_verify_lift_coll_type_get(LiftCx *c, const MirInst *in, MirTy rty, MsStrBuild *expr, bool *out_set_res);
bool ms_verify_lift_coll_alt_new(LiftCx *c, const MirInst *in, bool *out_set_res);
bool ms_verify_lift_coll_alt_get(LiftCx *c, const MirInst *in, bool *out_set_res);
bool ms_verify_lift_coll_ptr_add(LiftCx *c, const MirInst *in, bool *out_set_res);
bool ms_verify_lift_coll_load(LiftCx *c, const MirInst *in, MsStrBuild *expr, bool *out_set_res);
bool ms_verify_lift_coll_store(LiftCx *c, const MirInst *in, bool *out_set_res);

/* Closure & closed-world interface lifting (`verify_lean_closure.c`). */
void ms_verify_emit_const_view(const MirModule *m, const MirListConst *lc, MsStrBuild *out);
uint32_t ms_verify_unwrap_vtable_thunk(const MirModule *m, uint32_t thunk_fid);
void ms_verify_collect_closures(const MirModule *m, bool *is_closure_fn);
bool ms_verify_emit_iface_dispatchers(const MirModule *m, const bool *lifted_fn, const bool *mut_recv_fn,
                                      bool *iface_m_lifted, uint32_t max_slots, MsStrBuild *out);
bool ms_verify_lift_closure_new(LiftCx *c, const MirInst *in, MsStrBuild *expr, bool *out_set_res);
bool ms_verify_lift_iface_new(LiftCx *c, const MirInst *in, MsStrBuild *expr, bool *out_set_res);
bool ms_verify_lift_cap_field(LiftCx *c, const MirInst *in, bool *out_set_res);
bool ms_verify_lift_cap_load(LiftCx *c, const MirInst *in, MsStrBuild *expr, bool *out_set_res);
bool ms_verify_lift_ind_call(LiftCx *c, const MirInst *in, MirTy rty, uint32_t *indent, MsStrBuild *out,
                             MsStrBuild *expr, bool *out_set_res);

/* Counted, mutating, nested, & early-exit loop lifting (`verify_lean_loop.c`). */
void ms_verify_lift_block(LiftCx *c, uint32_t bid, uint32_t indent, MsStrBuild *out);
void ms_verify_lift_bin(LiftCx *c, const MirInst *in, MirTy rty, MsStrBuild *out);
void ms_verify_lift_cmp(LiftCx *c, const MirInst *in, MsStrBuild *out);
typedef struct MsVerifyCallEdge {
  uint32_t callee;
  struct MsVerifyCallEdge *next;
} MsVerifyCallEdge;

void ms_verify_mark_call_cycles(const MirModule *m, const MsVerifyCallEdge *const *extra_edges,
                                MsVerifyFuncInfo *info);
void ms_verify_collect_loop_headers(const MirFunc *fn, uint8_t *is_loop_hdr);
bool ms_verify_is_counted_loop_header(const MirModule *m, const MirFunc *fn, const MirDomTree *dom,
                                      const MirPreds *preds, const MirInst *const *defs, uint32_t hdr_id);
void ms_verify_lift_counted_loop(LiftCx *c, uint32_t hdr_id, const MirTarget *entry_edge, uint32_t indent,
                                 MsStrBuild *out);
void ms_verify_lift_loop_backedge(LiftCx *c, const MirTarget *edge, uint32_t indent, MsStrBuild *out);
bool ms_verify_lift_func(const MsVerifyLeanMeta *meta, uint32_t fid, bool is_mut_method, MirTy mut_self_ty,
                         bool is_closure, const MsVerifyLiftEnv *env, MsStrBuild *out);

#endif
