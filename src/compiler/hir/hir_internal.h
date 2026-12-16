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
bool hir_ty_has_own_cleanup(const MsCheckProgram *prog, MsTy ty);
HirLocal hir_ensure_drop_flag(HirFunc *fn, HirLocal *flags, HirPlaceId pid, HirOwnStats *stats);
void hir_park_place(HirFunc *fn, HirPlaceId pid, HirParkedCloseList *parked, HirStmtList *out, MsPos pos, MsNode ast);
void hir_emit_partial_drops(const MsCheckProgram *prog, HirFunc *fn, HirPlaceId pid, const uint8_t *st,
                            HirLocal *flags, uint32_t nplaces, HirParkedCloseList *parked, HirStmtList *out,
                            MsPos pos, MsNode ast, HirOwnStats *stats);
HirPlaceId hir_find_switch_arm_scrutinee(const MsCheckProgram *prog, const HirFunc *fn, HirBlock bi, uint32_t nplaces);
bool hir_bind_is_place_call(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr, MsTy pty);
bool hir_is_c_read_call(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr);
bool hir_is_generic_apply(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr);
bool hir_arm_is_opt_some(const MsCheckProgram *prog, const MsArm *arm);
bool hir_if_var_is_place_call(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *expr);
void hir_for_iter_classify(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *iter_expr, MsTy ety,
                           bool *is_range_out, bool *is_seq_out);
void hir_for_iter_types(const MsCheckProgram *prog, const MsFacts *facts, const MsExpr *iter_expr, MsTy *cur_ty_out,
                        MsTy *stream_res_out);
HirPlaceId hir_unwrap_place(const MsCheckProgram *prog, HirFunc *fn, HirPlaceId inner, MsTy inner_ty, MsTy payload_ty);
HirPlaceId hir_place_extend(HirFunc *fn, HirPlaceId base_id, HirProj proj, MsTy ty);
bool hir_call_arg_is_var(const MsCall *call, MsNode node, bool call_returns_ref);
uint8_t hir_call_arg_mode(const MsCheckProgram *prog, const MsFacts *facts, const MsCall *call, MsNode node);
void hir_rvalue_clear_unused(HirRvalue *rv);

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
                                bool *has_ref_result, bool *ret_wrapped);
void hir_check_func_ownership(MsCheckProgram *prog, const HirProgram *hir, const HirFunc *fn);
bool hir_is_non_escaping_text_dst(const MsCheckProgram *prog, const HirFunc *fn, HirLocal dst, MsTy ty);
bool hir_var_is_view_only(const HirFunc *fn, HirLocal dr, const uint8_t *borrowed);
bool hir_local_has_inner_drop(const HirFunc *fn, HirLocal loc);
void hir_add_op_live(const HirFunc *fn, HirOperand op, uint64_t *bits);
void hir_live_assign_step(const HirFunc *fn, HirStmt s, uint64_t *cur);
void hir_compute_liveness(MsArena *scratch, const HirFunc *fn, uint64_t **live_in_out, uint64_t **live_out_out,
                          uint32_t *nw_out);
bool hir_type_ref_has_ref(const MsTypeRef *t);
void hir_reportf(MsCheckProgram *prog, uint32_t mod, MsPos pos, MsCode code, const char *fmt, ...);

#endif
