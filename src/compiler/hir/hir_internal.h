/* compiler/hir/hir_internal.h: internal helpers shared across hir_*.c translation units. */
#ifndef MS_COMPILER_HIR_HIR_INTERNAL_H
#define MS_COMPILER_HIR_HIR_INTERNAL_H

#include "compiler/hir/hir.h"

typedef enum HirPlaceState {
  HSTATE_UNINIT = 0,
  HSTATE_LIVE = 1,
  HSTATE_MOVED = 2,
  HSTATE_MAYBE = 3
} HirPlaceState;

typedef struct HirParkedClose {
  HirLocal owner;
  HirPlaceId place;
  HirLocal flag;
} HirParkedClose;
MS_LIST_DEFINE(HirParkedCloseList, hir_parked_close_list, HirParkedClose)

bool hir_ty_needs_drop(const MsCheckProgram *prog, MsTy ty);
bool hir_ty_needs_clone(const MsCheckProgram *prog, MsTy ty);
bool hir_ty_has_own_cleanup(const MsCheckProgram *prog, MsTy ty);
HirLocal hir_ensure_drop_flag(HirFunc *fn, HirLocal *flags, HirPlaceId pid, HirOwnStats *stats);
void hir_park_place(HirFunc *fn, HirPlaceId pid, HirParkedCloseList *parked, HirStmtList *out, MsPos pos, MsNode ast);
void hir_emit_parked_drops(HirFunc *fn, const HirParkedCloseList *parked);
bool hir_ty_can_hold_error(MsCheckProgram *prog, MsTy ty, int depth);
void hir_emit_partial_drops(const MsCheckProgram *prog, HirFunc *fn, HirPlaceId pid, const uint8_t *st,
                            HirLocal *flags, uint32_t nplaces, HirParkedCloseList *parked, HirStmtList *out,
                            MsPos pos, MsNode ast, HirOwnStats *stats);
void hir_promote_dying_result_alias(HirFunc *fn, const HirTerm *t, uint32_t nplaces);
void hir_collect_unwind_drops(HirProgram *hir, const HirFunc *fn, const uint8_t *unwind_cand, const uint8_t *st,
                              const uint32_t *active, uint32_t n_active, HirPlaceId exclude_root,
                              HirLocal **out_drops, uint32_t *out_n);
void hir_unwind_drops_append(HirProgram *hir, HirLocal extra, HirLocal **drops, uint32_t *n);
void hir_attach_drop_unwinds(const MsCheckProgram *prog, HirProgram *hir, const HirFunc *fn, const uint8_t *unwind_cand,
                             const uint8_t *st, const uint32_t *active, uint32_t n_active, HirPlaceId exclude_root,
                             HirStmtList *out, size_t from);
bool hir_stmt_may_unwind(const HirFunc *fn, const HirStmt *s);
HirPlaceId *hir_build_switch_arm_scrutinees(MsArena *arena, const MsCheckProgram *prog, const HirFunc *fn, uint32_t nplaces);
bool hir_bind_is_place_call(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr, MsTy pty);
bool hir_is_c_read_call(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr);
bool hir_is_generic_apply(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr);
bool hir_if_var_is_place_call(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr);
void hir_for_iter_classify(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *iter_expr, MsTy ety,
                           bool *is_range_out, bool *is_seq_out);
void hir_for_iter_types(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *iter_expr, MsTy *cur_ty_out,
                        MsTy *stream_res_out);
uint8_t hir_str_iter_match(const MsCheckProgram *prog, const MsFacts *facts, const HirProgram *hir, const HirFunc *fn,
                           const MsExpr *iter_expr, MsStmts body, MsTy ety, const MsExpr **text_out,
                           const MsExpr **sep_out);
HirPlaceId hir_unwrap_place(const MsCheckProgram *prog, HirFunc *fn, HirPlaceId inner, MsTy inner_ty, MsTy payload_ty);
HirPlaceId hir_place_extend(HirFunc *fn, HirPlaceId base_id, HirProj proj, MsTy ty);
bool hir_call_arg_is_var(const MsCall *call, MsNode node, bool call_returns_ref);
uint8_t hir_call_arg_mode(const MsCheckProgram *prog, const MsFacts *facts, const MsCall *call, MsNode node);
void hir_rvalue_clear_unused(HirRvalue *rv);

typedef struct HirLoop { HirBlock break_bb, continue_bb; uint32_t scope_depth, temp_depth; } HirLoop;
MS_LIST_DEFINE(HirLoopList, hir_loop_list, HirLoop)
typedef struct HirScope { uint32_t first_local; } HirScope;
MS_LIST_DEFINE(HirScopeList, hir_scope_list, HirScope)
MS_LIST_DEFINE(HirLocalIdList, hir_local_id_list, HirLocal)

typedef struct HirBuilder {
  HirProgram *hir; const MsCheckProgram *prog; const MsFacts *facts; HirFunc *fn;
  struct HirBuilder *parent; const MsStmt *bench_sink; HirLocal *local_map;
  uint32_t module, local_map_cap; HirBlock cur; bool terminated; MsPos stmt_pos;
  HirLocalIdList scope_locals, live_temps; HirScopeList scopes; HirLoopList loops;
} HirBuilder;

HirBlock hir_b_new_block(HirBuilder *b);
void hir_b_switch(HirBuilder *b, HirBlock bb);
void hir_b_stmt(HirBuilder *b, HirStmt st);
void hir_b_term(HirBuilder *b, HirTerm term);
HirLocal hir_b_temp(HirBuilder *b, MsTy ty, MsPos pos, MsNode ast);
HirPlaceId hir_b_place_local(HirBuilder *b, HirLocal root, MsTy ty);
HirLocal hir_b_ensure_local(HirBuilder *b, uint32_t check_local, MsName name, MsTy ty, MsPos pos, MsNode ast, uint16_t flags);
void hir_b_scope_push(HirBuilder *b);
void hir_b_scope_pop(HirBuilder *b, MsPos pos, MsNode ast);
void hir_b_assign(HirBuilder *b, HirPlaceId dst, HirRvalue rv, MsPos pos, MsNode ast);
HirPlaceId hir_b_assign_temp(HirBuilder *b, HirRvalue rv, MsTy ty, MsPos pos, MsNode ast);
void hir_b_kill_temps_since(HirBuilder *b, uint32_t t0, MsPos pos, MsNode ast);
HirPlaceId hir_b_place_of_expr(HirBuilder *b, const MsExpr *expr);
HirPlaceId hir_b_expr(HirBuilder *b, const MsExpr *expr);
void hir_b_stmts(HirBuilder *b, MsStmts stmts);
HirPlaceId hir_build_match(HirBuilder *b, const MsExpr *expr, MsTy ty);

void hir_build_init_params(HirFunc *fn, const MsCheckProgram *prog, uint32_t module, MsNode node, MsParams params,
                           uint8_t method_kind, MsTy fixture_ty, uint8_t test_kind, bool is_lambda, MsPos pos);
uint32_t hir_build_top_func(HirProgram *hir, const MsCheckProgram *prog, uint32_t module, MsNode node, MsName name,
                            MsParams params, MsTy ret, MsStmts body, uint8_t method_kind, MsTy fixture_ty,
                            uint8_t test_kind, MsPos pos);
bool hir_own_func_in(const MsCheckProgram *prog, HirProgram *hir, HirFunc *fn, HirOwnStats *stats, HirDiagList *diags);
void hir_program_free_cb(void *p);

bool hir_is_look_or_ref(const MsCheckProgram *prog, MsTy ty);
bool hir_is_copy_ty(MsCheckProgram *prog, MsTy ty);
uint64_t hir_declared_hold_mask(const MsCheckProgram *prog, const HirFunc *fn, bool *has_hold_param,
                                bool *has_ref_result, bool *ret_wrapped, bool *ret_place);
void hir_check_func_ownership(MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn);
bool hir_is_non_escaping_text_dst(const MsCheckProgram *prog, const HirFunc *fn, HirLocal dst, MsTy ty);
bool hir_var_is_view_only(const HirFunc *fn, HirLocal dr, const uint8_t *borrowed);
typedef struct HirLiveSet {
  uint64_t *live_in, *live_out;
  uint32_t *slot;
  uint32_t nw, nslots;
} HirLiveSet;
static inline bool hir_live_bit(const uint64_t *bits, uint32_t slot) {
  return ((bits[slot / 64] >> (slot % 64)) & 1u) != 0;
}
static inline bool hir_bit_set(uint64_t *bits, uint32_t idx) {
  const uint64_t m = UINT64_C(1) << (idx % 64);
  if ((bits[idx / 64] & m) != 0) return false;
  bits[idx / 64] |= m;
  return true;
}
static inline uint32_t hir_rv_elem_ops(const HirRvalue *rv, HirOperand mops[2], const HirOperand **ops_out) {
  if (rv->kind == HRV_MAKE_MAP && rv->flag) {
    mops[0] = rv->a;
    mops[1] = rv->b;
    *ops_out = mops;
    return 2u;
  }
  *ops_out = rv->args;
  return rv->nargs;
}
void hir_add_op_live(const HirFunc *fn, HirOperand op, const uint32_t *slot, uint64_t *bits);
void hir_live_assign_step(const HirProgram *hir, const HirFunc *fn, HirStmt s, const uint32_t *slot, uint64_t *cur);
void hir_compute_liveness(MsArena *scratch, const HirProgram *hir, const HirFunc *fn, const uint8_t *extra_track, HirLiveSet *out);
bool hir_closure_mutates_local(const MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn, HirLocal target, uint32_t depth);
bool hir_ref_stores_hold_borrow(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr);
bool hir_call_mutates_index_key(const MsFacts *facts, const HirFunc *fn, const HirTerm *t, HirLocal ar);
bool hir_call_var_refills(const HirFunc *fn, const HirTerm *t, HirLocal ar);
bool hir_local_assigned_after(const HirFunc *fn, size_t bi, size_t si, HirLocal loc);
bool hir_call_arg_takes_owner(MsCheckProgram *prog, const MsFacts *facts, const MsCall *call, const HirFunc *fn,
                              const HirTerm *t, uint32_t k, MsTy dst_ty, bool is_ok_in_borrow);
#define hir_reportf ms_check_reportf
bool hir_call_is_clone(const MsCheckProgram *prog, const MsCall *call, const MsExpr *expr, MsTy dst_ty);
bool hir_ref_is_mutating(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr, MsTy recv_ty);
void hir_check_res_closure_dups(MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn);

void hir_check_var_param_refill(const MsCheckProgram *prog, const HirFunc *fn, const HirPlaceId *roots, const uint8_t *proj_moved, uint32_t nlocals, uint32_t nplaces, const uint8_t *st, MsPos pos, HirDiagList *diags);
bool hir_place_can_implicit_move(const MsCheckProgram *prog, const HirFunc *fn, const uint32_t *first,
                                 const uint32_t *next, uint32_t nlocals, HirPlaceId pid);
typedef struct HirPlaceIndex {
  uint32_t *first;      /* [nlocals] head place id or HIR_NO_PLACE */
  uint32_t *root;       /* [nlocals] canonical proj_len == 0 place id or HIR_NO_PLACE */
  uint32_t *next;       /* [nplaces] next place id with same root local */
  uint8_t *proj_moved;  /* [nlocals] 1 if any projected sub-place was moved */
  uint8_t *needs_drop;  /* [nplaces] cached hir_ty_needs_drop(prog, p.ty) */
  uint8_t *needs_clone; /* [nplaces] cached hir_ty_needs_clone(prog, p.ty) */
  uint8_t *track_move;  /* [nplaces] 1 if place or its root participates in move/drop state */
  uint8_t *unwind_cand; /* [nplaces] 1 if eligible for HT_CALL unwind drop */
  uint32_t nlocals;
} HirPlaceIndex;

HirPlaceIndex hir_place_index_build(MsArena *arena, const MsCheckProgram *prog, const HirFunc *fn, uint32_t nplaces);
void hir_own_prepend_flag_inits(HirFunc *fn, const HirLocal *flags, uint32_t nplaces, const HirParkedCloseList *parked);
bool hir_is_whole_case_move(const MsCheckProgram *prog, const HirFunc *fn, HirPlace p);
bool hir_place_index_uses_local(const HirFunc *fn, HirPlaceId pid, HirLocal loc);
HirPlaceId hir_find_case_parent(const HirFunc *fn, const HirPlaceIndex *pix, HirPlaceId mp);
bool hir_place_used_from(const HirProgram *hir, const HirFunc *fn, const HirPlaceIndex *pix, HirBlock bi,
                         uint32_t from_si, HirPlaceId target, HirLocal fallback_loc, const uint64_t *live_out_bi,
                         const uint32_t *pslot, uint32_t nplaces, bool include_writes);

static inline bool hir_local_is_captured(const HirFunc *fn, HirLocal loc) {
  for (size_t k = 0; k < fn->captures.len; k++) {
    if (fn->captures.ptr[k].inner_local == loc) return true;
  }
  return false;
}

void hir_check_fn_param_escape(MsCheckProgram *prog, const HirFunc *fn, HirLocal loc, MsPos pos, const char *how,
                               const char *tail, bool *reported);
void hir_report_imm_borrow_at(MsCheckProgram *prog, const HirFunc *fn, HirLocal imm, MsPos pos, bool fallback_anon);
void hir_check_move_of_borrowed_op(MsCheckProgram *prog, const HirFunc *fn, const uint8_t *flags, uint8_t borrowed_bit,
                                   HirOperand op, MsPos pos, bool *reported);
bool hir_places_overlap(const MsCheckProgram *prog, const HirFunc *fn, HirPlaceId aid, HirPlaceId bid);

enum {
  OS_BORROWED = 1u << 0,
  OS_CARRIES = 1u << 1,
  OS_ORIG_TEMP = 1u << 2,
  OS_ORIG_IMM = 1u << 3,
  OS_CONST_LIT = 1u << 4,
  OS_FIELD_ALIAS = 1u << 5,
  OS_FULL_BORROW = 1u << 6,
  OS_CLONED_CAP = 1u << 7,
};

typedef struct HirOwnState {
  MsArena *arena;
  uint8_t *f;
  uint64_t *orig_params, **orig_locals;
  HirLocal *orig_local, *orig_imm_loc, *alias_src;
  HirPlaceId *alias_place;
  uint32_t *scope_depth, *orig_scope, nw;
} HirOwnState;

static inline bool hir_os_has(const HirOwnState *st, HirLocal l, uint8_t bit) { return (st->f[l] & bit) != 0; }
static inline bool hir_os_set(HirOwnState *st, HirLocal l, uint8_t bit) {
  if ((st->f[l] & bit) != 0) return false;
  st->f[l] |= bit;
  return true;
}

void hir_check_active_borrow_freezes(MsArena *scratch, MsCheckProgram *prog, const HirProgram *hir,
                                     const HirFunc *fn, const HirOwnState *st, const HirLiveSet *lv,
                                     const HirLocal *carriers, uint32_t ncarriers);
bool hir_local_is_borrowed_fn(MsCheckProgram *prog, const HirFunc *fn, const HirOwnState *st, HirLocal sr);
uint64_t hir_call_borrow_arg_mask(MsCheckProgram *prog, const MsCall *call, const HirFunc *fn, const HirTerm *t);
bool hir_result_has_live_borrow(const MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn,
                                const HirPlaceIndex *pix, const HirTerm *cur_t, const uint32_t *live_st,
                                uint32_t cur_st, uint32_t nplaces);

#endif
