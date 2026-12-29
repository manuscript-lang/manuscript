/* compiler/verify/verify_internal.h: internal types shared across compiler/verify/. */
#ifndef MS_COMPILER_VERIFY_INTERNAL_H
#define MS_COMPILER_VERIFY_INTERNAL_H

#include "compiler/lower/lower.h"
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/mir/mir_pipeline.h"
#include "compiler/opt/opt.h"
#include "compiler/verify/verify.h"

typedef enum MsVerifyIntrinsic {
  MS_VI_NONE = 0,
  MS_VI_GIVEN,
  MS_VI_REQUIRE,
  MS_VI_PROVE
} MsVerifyIntrinsic;

typedef enum MsVerifyTrust {
  MS_VT_PROVEN = 0,
  MS_VT_ASSUMED = 1,
  MS_VT_UNVERIFIED = 2
} MsVerifyTrust;

typedef struct MsVerifyFuncInfo {
  uint8_t trust;              /* MsVerifyTrust */
  bool has_loops;             /* local CFG contains a back-edge */
  bool counted_loop;          /* natural loop matches counted induction pattern */
  bool has_indirect;          /* local CFG calls indirect closure or dynamic interface method */
  bool has_fault_sites;       /* local CFG contains unguarded MOP_Chk or MT_FAULT */
  bool trans_has_loops;          /* local or transitive user-callee loop */
  bool trans_has_uncounted_loop; /* local or transitive user-callee non-counted loop */
  bool trans_has_indirect;       /* local or transitive user-callee indirect call */
  bool trans_has_fault_sites;    /* local or transitive user-callee unguarded fault site */
  uint32_t chk_count;
  uint32_t fault_term_count;
  uint32_t extern_count;
  uint32_t unmodeled_extern_count;
  uint32_t loop_header; /* first detected loop header block, or MIR_NONE */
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

/* Classifies an extern name against the Lean `Manuscript.Runtime` contract table. */
MsVerifyTrust ms_verify_extern_trust(MsSpan name);

/* Emits Lean-safe identifier from a MIR/source name. */
void ms_lean_ident(MsStrBuild *out, MsSpan raw);

/* Emits a Lean string literal `"..."` with exact escaping. */
void ms_lean_string(MsStrBuild *out, MsSpan text);

/* Emits single-line comment text, replacing any CR/LF with spaces so markers stay one line. */
void ms_lean_comment_span(MsStrBuild *out, MsSpan text);

/* Emits a `MirTyKind` constructor name (`.int`, `.bool`, ...). */
const char *ms_lean_ty_kind(const MirModule *m, MirTy ty);

/* Analyzes every function in `module` (trust propagation, loop detection, fault sites) and
 * emits the `MirModule` Lean definition plus all proof obligations into `out`. */
void ms_verify_emit_lean_ir(const MirModule *module, const MsVerifyLowered *lowered,
                            MsSpan only_filter, MsArena *arena, MsVerifyLeanMeta *meta_out,
                            MsStrBuild *out);

/* Emits functional specifications, `verify` block theorems, type-law theorems, loop-induction
 * theorems, and `verifyReport` metadata after `def module : MirModule`. */
void ms_verify_emit_lean_proofs(const MsVerifyLeanMeta *meta, MsStrBuild *out);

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
bool ms_verify_emit_inv_hyps(const MsVerifyLeanMeta *meta, const bool *lifted_fn, uint32_t self_fid,
                             MirTy ty, const char *expr, const char *hyp_prefix, uint32_t idx, MsStrBuild *out);
uint32_t ms_verify_func_line(const MirFunc *fn);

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
  MirTy ty;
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
  bool is_cap_env;   /* closure param 0 env pointer */
  bool is_cap_ptr;   /* pointer to capture slot `cap_idx` */
  uint32_t cap_idx;
} SymVal;

typedef struct GivenSym {
  uint32_t id;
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

typedef struct LiftCx {
  const MirModule *m;
  const MirFunc *fn;
  const bool *lifted_fn;
  const bool *mut_recv_fn;
  const bool *is_closure_fn;
  const bool *iface_m_lifted;
  uint32_t max_iface_methods;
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
  bool is_verify_block, is_mut_method, is_closure, failed;
} LiftCx;

MsSpan ms_verify_lift_copy_sb(LiftCx *c, MsStrBuild *sb);
MsSpan ms_verify_lift_val_expr(LiftCx *c, MirValue v);
void ms_verify_lift_indent(MsStrBuild *out, uint32_t n);
void ms_verify_lift_emit_field_read(MsSpan base, const PathStep *path, uint32_t n, MsStrBuild *out);
void ms_verify_lift_emit_field_update(const MirModule *m, MsSpan base, const PathStep *path, uint32_t idx, uint32_t n,
                                      MsSpan nv, MsStrBuild *out);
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
void ms_verify_lift_counted_loop(LiftCx *c, uint32_t hdr_id, const MirTarget *entry_edge, uint32_t indent, MsStrBuild *out);
void ms_verify_lift_loop_backedge(LiftCx *c, const MirTarget *edge, uint32_t indent, MsStrBuild *out);

bool ms_verify_lift_func(const MsVerifyLeanMeta *meta, uint32_t fid, bool is_mut_method, MirTy mut_self_ty,
                         bool is_closure, const bool *lifted_fn, const bool *mut_recv_fn,
                         const bool *is_closure_fn, const bool *iface_m_lifted, uint32_t max_iface_methods,
                         MsStrBuild *out);
bool ms_verify_lift_verify_block(const MsVerifyLeanMeta *meta, const MsVerifyBlockMir *vb, uint32_t vb_idx,
                                 const bool *lifted_fn, const bool *mut_recv_fn, const bool *is_closure_fn,
                                 const bool *iface_m_lifted, uint32_t max_iface_methods, MsStrBuild *out);

/* Utility: checks if a callee reference refers to `@std/test/verify.ms` given/require/prove. */
MsVerifyIntrinsic ms_verify_intrinsic(const MsCheckProgram *program, const MsRef *callee);

#endif
