/* compiler/lower/hir_lower_internal.h: shared state and helpers for hir_lower.c and hir_lower_ops.c. */
#ifndef MS_COMPILER_LOWER_HIR_LOWER_INTERNAL_H
#define MS_COMPILER_LOWER_HIR_LOWER_INTERNAL_H

#include "compiler/hir/hir.h"
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_c_abi.h"

typedef struct HirLowerCtx {
  Lower *cx;
  const MsFacts *facts;
  const LowerSubst *subst;
  const HirFunc *hfn;
  MirBuilder *b;
  MirValue *slots;
  MirVar *vars;
  MirTy *local_tys;
  uint8_t *borrowed_local;
  uint8_t *c_view_local;
  uint32_t *res_closer;
  MirValue *res_live;
  MirValue *res_field_mask;
  bool has_res_unwind;
  bool has_drop_unwind;
  MirBlock *mblocks;
  MsTy receiver_ty;
  MirTy receiver_mty;
  MirValue close_err_slot;
  uint32_t ret_alt_id;
  MirTy err_ty;
  MirTy opt_err_ty;
  const HirTerm *cur_call;
  const MirFunc *stub;
  uint32_t poff;
  bool is_drop;
  MirBlock unwind_bb;
} HirLowerCtx;

void hl_res_field_mask_init(HirLowerCtx *hl);
void hl_res_field_mask_update(HirLowerCtx *hl, HirPlaceId pid, bool live);
bool hl_emit_res_field_unwind(HirLowerCtx *hl, uint32_t idx);
void hl_emit_resource_drop(HirLowerCtx *hl, HirPlaceId dst, HirLocal flag_local, uint32_t closer, bool mid_fn);
MirValue hl_emit_return_with_close_err(HirLowerCtx *hl, MirValue rv, MirTy ret_ty);

bool hl_ty_is_float(MirTy ty);
bool hl_ty_is_unsigned(const MirModule *m, MirTy ty);
bool hl_ty_is_int_or_bool(const MirModule *m, MirTy ty);
MirTy hl_local_mty(Lower *cx, const LowerSubst *subst, const HirLocalInfo *li, MirTy recv_mty);
bool hl_param_by_addr(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const LowerSubst *subst,
                      const HirFunc *hfn, MirTy recv_mty, uint32_t pi);
MirTy hl_place_mty(Lower *cx, const LowerSubst *subst, const HirFunc *hfn, HirPlaceId pid, MirTy recv_mty);

bool hl_conv_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, MsNode node);
MirValue hl_apply_conv(HirLowerCtx *hl, MsNode node, MirValue val, bool want_owned);

MirValue hl_place_addr(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty);
MirValue hl_var_arg_addr(HirLowerCtx *hl, HirPlaceId pid);
MirValue hl_coerce_ref(HirLowerCtx *hl, MirValue v, MirTy expected_ty, bool want_owned);
MirValue hl_load_place(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty);
MirValue hl_load_operand(HirLowerCtx *hl, HirOperand op, bool want_owned, MirTy *out_ty);
void hl_store_place(HirLowerCtx *hl, HirPlaceId pid, MirValue val);

bool hl_rvalue_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                         MirTy recv_mty, const HirStmt *s);
bool hl_call_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                       MirTy recv_mty, const HirTerm *t);
bool hl_switch_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                         MirTy recv_mty, const HirTerm *t);

bool hl_literal_expr_supported(Lower *cx, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty);
MirValue hl_emit_literal_expr(HirLowerCtx *hl, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty);
MirValue hl_emit_number(HirLowerCtx *hl, const MsExpr *expr, MirTy ty, bool negate);
MirValue hl_emit_text(HirLowerCtx *hl, const MsExpr *expr);
MirValue hl_call_join(HirLowerCtx *hl, const char *name_text, const MirTy *params, uint32_t nparams,
                      const MirValue *args, MirRole role);
MirValue hl_emit_make_text(HirLowerCtx *hl, const HirRvalue *rv);

MirValue hl_emit_rvalue(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty, MsNode ast);
bool hl_collection_ctor_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                                  MirTy recv_mty, const HirTerm *t, const MsCall *call, MirTy dst_ty);
MirValue hl_emit_collection_ctor(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty);
void hl_emit_unwind_body(HirLowerCtx *hl);
void hl_emit_unwind_exit(HirLowerCtx *hl);
void hl_emit_fault_site(HirLowerCtx *hl, MirValue checked);
void hl_emit_unwind_check(HirLowerCtx *hl);
bool hl_is_len_or_empty_method(const MsCheckProgram *prog, const MsMethodEntry *entry, bool *is_empty_out);
void hl_emit_len_or_empty(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty, bool is_empty);
bool hl_native_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                         MirTy recv_mty, const HirTerm *t, const MsCall *call);
void hl_emit_native_call(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty);
bool hl_is_raw_buf_fn(const Lower *cx, MsSymbolId sym);
bool hl_raw_buf_supported(Lower *cx, const MsCall *call, MsSymbolId sym, uint32_t nargs);
void hl_emit_raw_buf(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty);
bool hl_is_c_fn(const Lower *cx, MsSymbolId sym);
bool hl_c_fn_supported(Lower *cx, const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, const HirTerm *t,
                       const MsCall *call, MsSymbolId sym);
void hl_emit_c_fn(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty);
MirTy hl_post_conv_mty(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                       HirOperand op, MirTy recv_mty);
bool hl_closure_supported(Lower *cx, const LowerSubst *subst, const HirFunc *parent, MirTy recv_mty,
                          uint32_t child_id, MirTy fn_ty);
MirValue hl_emit_closure(HirLowerCtx *hl, uint32_t child_id, MirTy fn_ty);
bool hl_emit_call(HirLowerCtx *hl, const HirTerm *t, bool *diverged);
bool hl_emit_switch(HirLowerCtx *hl, const HirTerm *t);

MirValue hl_emit_empty_table(HirLowerCtx *hl, MirTy table_ty);
MirValue hl_emit_empty_buf(HirLowerCtx *hl, MirTy buf_ty);
MirValue hl_emit_empty_map(HirLowerCtx *hl, MirTy ty);
MirValue hl_emit_empty_seq(HirLowerCtx *hl, MirTy seq_ty);
bool hl_iter_resolve(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsExpr *iter_expr, MsTy elem_ms,
                     uint32_t *iter_fn_out, uint32_t *next_fn_out, MirTy *cur_mty_out, MirTy *next_mty_out);
void hl_resolve_iter_locals(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                            const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, MirTy *local_tys,
                            uint8_t *needs_slot, uint8_t *borrowed_local);
HirPlaceId hl_place_ret_src(const HirFunc *hfn, const HirBlockData *bb, HirPlaceId pid, bool *is_null_out);
bool hl_is_place_ptr_temp(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                          const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, HirPlaceId pid);
MirValue hl_emit_iter_init(HirLowerCtx *hl, const HirRvalue *rv);
MirValue hl_emit_iter_next(HirLowerCtx *hl, const HirRvalue *rv);
MirValue hl_convert_result_alt(HirLowerCtx *hl, MirValue rv, MirTy ret_ty);
MirValue hl_load_index(HirLowerCtx *hl, HirLocal idx_loc);
MirValue hl_buf_slot(HirLowerCtx *hl, MirValue seq, MirTy seq_ty, MirValue idx, MirTy *elem_out);
MirValue hl_map_slot(HirLowerCtx *hl, MirValue map, MirTy map_ty, HirLocal key_loc, MirTy *val_out);
bool hl_simd_method_supported(MsSpan op, uint32_t argc);
bool hl_emit_simd_method(HirLowerCtx *hl, MsSpan op, const MirValue *args, uint32_t argc, MirValue *out);
MirValue hl_emit_simd_load(HirLowerCtx *hl, MirValue seq, MirValue index, MirTy vec);
void hl_emit_simd_store(HirLowerCtx *hl, MirValue seq, MirValue index, MirValue vec);
bool hl_c_callback_supported(Lower *cx, const MsFacts *facts, const HirTerm *t);
MirValue hl_emit_c_callback_addr(HirLowerCtx *hl, const HirTerm *t);
bool hl_cfn_call_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t);
bool hl_emit_cfn_call(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty);
bool hl_try_inline_extern(HirLowerCtx *hl, MsSpan nm, const MirValue *vals, uint32_t n, MirTy ret_ty, MirValue *out);
MirValue hl_var_arg_pass(HirLowerCtx *hl, HirOperand op, MirValue *box_slot, MirTy *box_ty);
void hl_var_arg_cleanup(HirLowerCtx *hl, const MirValue *slots, const MirTy *tys, uint32_t n);
const char *hir_func_ineligible(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const LowerSubst *subst,
                                const HirFunc *hfn, MirTy recv_mty);
bool hl_is_int_wrapper(const MirModule *m, MirTy ty);
bool hl_is_plain_enum_ty(const MirModule *m, MirTy ty);
bool hl_is_all_opt_record(const MirModule *m, MirTy ty);
void hl_emit_opt_pair(HirLowerCtx *hl, MirValue v, MirValue *vals, uint8_t *modes, MirTy *tys, uint32_t *cnt);
void hl_emit_unwind_check_dropping(HirLowerCtx *hl, MirValue v);
bool hl_lower_body_into(Lower *cx, const LowerInstance *inst, const MirFunc *stub, uint32_t func_slot,
                        const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, bool is_closure);
const MsTy *hl_subst_targs(Lower *cx, const LowerSubst *subst, const MsTy *targs, uint32_t n, MsTy *buf);
bool hl_check_place_ref_view(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty);
void hl_mark_proj_move_slots(const HirFunc *hfn, uint8_t *needs_slot);
const MsExpr *hl_default_expr(Lower *cx, const MsFacts *facts, const HirTerm *t, const MsCall *call, uint32_t param_idx);
bool hl_compute_needs_slot(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                           const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, bool is_closure,
                           uint8_t *needs_slot);
MirTy hl_list_cursor_ty(Lower *cx, MirTy list_ty, MsTy elem_ms);
bool hl_array_info(Lower *cx, MirTy ty, uint32_t *len_out, MirTy *elem_out);
MirValue hl_emit_make_array(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty);
MirValue hl_emit_probe(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty);
MirValue hl_emit_value_text(HirLowerCtx *hl, MirValue val, MirTy ty, MsNode ast);
MirValue hl_c_load_val(HirLowerCtx *hl, MirValue ptr, MirTy ty);
bool hl_place_is_c_view(const HirLowerCtx *hl, HirPlaceId pid);
void hl_c_store_val(HirLowerCtx *hl, MirValue ptr, MirValue val, MirTy ty);
uint32_t hl_c_field_offset(const MirModule *m, MirTy ty, uint32_t field_idx);
bool hl_c_memory_elem(Lower *cx, MirTy ty, MirTy *elem_out);
bool hl_c_errno_info(Lower *cx, MirTy ty, MirTy *inner_out, bool *is_last_out);
MirValue hl_c_memory_at(HirLowerCtx *hl, MirValue mem, MirValue idx, MirTy elem_ty);
bool hl_c_mem_native_supported(Lower *cx, MirTy rty, MsSpan op, uint32_t argc);
MirValue hl_c_emit_mem_native(HirLowerCtx *hl, MirValue recv, MirTy rty, MsSpan op, const MirValue *args, uint32_t argc, MirTy ret);
bool hl_indexed_at_info(Lower *cx, MirTy cont_ty, MirTy *key_out, MirTy *val_out, uint32_t *fn_or_mid_out,
                        bool *is_iface_out);
MirValue hl_emit_indexed_at(HirLowerCtx *hl, MirValue cont, MirValue cont_addr, MirTy cont_ty, HirLocal key_loc,
                            MirTy *val_out);
MirValue hl_emit_indexed_slot(HirLowerCtx *hl, MirValue cont_addr, MirTy cont_ty, HirLocal key_loc, MirTy *val_out);
bool hl_plain_extern_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                               MirTy recv_mty, const HirTerm *t, const MsCall *call, MsSymbolId sym);
uint32_t hl_term_succ_count(const HirTerm *t);
HirBlock hl_term_succ_at(const HirTerm *t, uint32_t i);
uint32_t hl_compute_rpo(const HirFunc *fn, HirBlock *rpo);
uint32_t hl_member_field_index(const Lower *cx, MirTy base_ty, MsName field_name);
bool hl_fn_val_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirRvalue *rv,
                         const MsRef *ref, MirTy dst_ty);
MirValue hl_emit_fn_val(HirLowerCtx *hl, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty);
bool hl_bound_method_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                               MirTy recv_mty, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty);
MirValue hl_emit_bound_method(HirLowerCtx *hl, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty);
bool hl_default_val_supported(Lower *cx, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty);
MirValue hl_emit_default_val(HirLowerCtx *hl, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty);
bool hl_default_arg_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t,
                              const MsCall *call, uint32_t param_idx, MirTy dst_ty);
MirValue hl_emit_default_arg(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, uint32_t param_idx,
                             MirTy dst_ty, const MirValue *prev_args, MirValue *err_out, MirTy *err_ty_out);
MirValue hl_emit_fallible_default_unwrap(HirLowerCtx *hl, const HirTerm *t, const MirFunc *cf, uint32_t param_idx,
                                         MirTy dst_ty, MirValue err_res, MirTy err_rty, const MirValue *args,
                                         const MirValue *dbslots, const MirTy *dbtys, uint32_t dnbox);
MirValue hl_emit_array_fill_ctor(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty);
MirValue hl_emit_c_union_ctor(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty);
bool hl_emit_embed_bytes(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty);
bool hl_array_call_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                             MirTy recv_mty, const HirTerm *t);
bool hl_emit_array_call(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty);
MirValue hl_emit_array_equal(HirLowerCtx *hl, MirValue left, MirValue right, MirTy array_ty);
MirTy hl_default_param_mty(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsCall *call,
                           const HirTerm *t, uint32_t i);
bool hl_adapt_fn_supported(Lower *cx, MirTy from_ty, MirTy to_ty);
MirValue hl_emit_adapt_fn(HirLowerCtx *hl, MirValue value, MirTy to_ty);
void hl_emit_default_branch(HirLowerCtx *hl, const HirTerm *t, const MirValue *opt_params, uint8_t *mir_reachable);
void hl_emit_default_drops(HirLowerCtx *hl, const MirValue *def_drop_flags);
MirTy hl_c_union_field_ty(Lower *cx, MirTy uty, uint32_t idx);
void hl_trace_fallback(Lower *cx, const MirFunc *stub, const char *why);
bool hl_bound_native_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                               MirTy recv_mty, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty);
MirValue hl_emit_bound_native(HirLowerCtx *hl, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty, MirBuilder *b,
                              MirValue cap0, const MirValue *pvals);
MirValue hl_emit_map_from_entries(HirLowerCtx *hl, MirValue entries_list, MirTy map_ty);
MsName hl_default_callee_display(Lower *cx, const MsCall *call, MsName fallback);
void hl_release_moved_param(Lower *cx, MirBuilder *b, MirValue val, MirTy ty);
uint32_t hl_operation_index(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t, uint32_t index);
void hl_emit_map_insert(HirLowerCtx *hl, HirPlaceId dst, const HirRvalue *rv, MirTy dst_ty);

bool hl_can_borrow_prop(const HirLowerCtx *hl, size_t bi, size_t si, HirLocal droot, HirPlace sp, MirTy dty,
                        uint8_t rv_mode);

#endif
