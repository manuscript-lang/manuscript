/* compiler/lower/hir_lower_internal.h: shared state and helpers for hir_lower.c and hir_lower_ops.c. */
#ifndef MS_COMPILER_LOWER_HIR_LOWER_INTERNAL_H
#define MS_COMPILER_LOWER_HIR_LOWER_INTERNAL_H

#include "compiler/hir/hir.h"
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_c_abi.h"

typedef struct HlUnwindPad {
  HirLocal local;
  MirBlock next;
  MirBlock bb;
  uint32_t next_bucket;
} HlUnwindPad;

typedef struct HlUnwindPlan HlUnwindPlan;

typedef struct HlInflightDrop {
  MirValue val;
  MsTy ms;
  MirTy slot_ty;
  bool opt_box_only;
} HlInflightDrop;

typedef struct HlMetaField {
  HirLocal loop_var;
  MsTy owner_ms;
  uint32_t case_idx;
  uint32_t field_idx;
  MsTy field_ms;
  bool is_case;
} HlMetaField;

typedef struct HlMetaCase {
  HirLocal loop_var;
  MsTy enum_ms;
  uint32_t case_idx;
} HlMetaCase;

typedef struct HlMetaSwitchVal {
  HirLocal scrut_root;
  MsTy target_ms;
  uint32_t array_len;
} HlMetaSwitchVal;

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
  uint8_t *non_owning_local;
  uint8_t *owned_written;
  uint8_t *c_view_local;
  uint32_t *res_closer;
  MirValue *res_live;
  MirValue *res_field_mask;
  HlUnwindPlan **res_field_plans;
  bool has_res_unwind;
  bool has_drop_unwind;
  MirBlock *mblocks;
  MsTy receiver_ty;
  MirTy receiver_mty;
  MirValue close_err_slot;
  uint32_t ret_alt_id;
  MirTy err_ty;
  MirTy opt_err_ty;
  const HirLocal *cur_unwind_drops;
  uint32_t cur_nunwind_drops;
  const MirFunc *stub;
  uint32_t poff;
  bool is_drop;
  MirBlock unwind_bb;
  MsArena *scratch;
  uint8_t *single_def_ok;
  MirValue *single_def_val;
  HlUnwindPad *unwind_pads;
  uint32_t unwind_pad_len, unwind_pad_cap;
  uint32_t *unwind_pad_head;
  const MirValue *def_drop_flags;
  HlInflightDrop *inflight;
  uint32_t inflight_len, inflight_cap;
  const LowerInstance *inst;
  const MirValue *opt_params;
  uint8_t *mir_reachable;
  uint8_t *needs_slot;
  uint8_t *meta_handled_bb;
  bool ret_view_res;
  HlMetaField *meta_fields;
  uint32_t meta_field_len;
  HlMetaCase *meta_cases;
  uint32_t meta_case_len;
  HlMetaSwitchVal *meta_switches;
  uint32_t meta_switch_len;
} HirLowerCtx;

static inline void hl_inflight_push_raw(HirLowerCtx *hl, HlInflightDrop item) {
  if (hl->inflight_len == hl->inflight_cap) {
    const uint32_t ncap = hl->inflight_cap == 0 ? 16u : hl->inflight_cap * 2u;
    HlInflightDrop *buf = MS_ARENA_NEW_ARRAY(hl->scratch, HlInflightDrop, ncap);
    if (hl->inflight_len > 0) __builtin_memcpy(buf, hl->inflight, hl->inflight_len * sizeof *buf);
    hl->inflight = buf;
    hl->inflight_cap = ncap;
  }
  hl->inflight[hl->inflight_len++] = item;
}

static inline void hl_inflight_push(HirLowerCtx *hl, MirValue val, MsTy ms, bool opt_box_only) {
  if (val == MIR_NONE || hl->scratch == NULL) return;
  if (!opt_box_only && !mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, val)) &&
      (ms == MS_TY_NONE || !ms_check_holds_resource(hl->cx->program, ms))) return;
  hl_inflight_push_raw(hl, (HlInflightDrop){val, ms, MIR_NONE, opt_box_only});
}

static inline void hl_inflight_push_slot(HirLowerCtx *hl, MirValue slot, MirTy slot_ty) {
  if (slot == MIR_NONE || slot_ty == MIR_NONE || hl->scratch == NULL || !mir_needs_drop(hl->cx->module, slot_ty)) return;
  hl_inflight_push_raw(hl, (HlInflightDrop){slot, MS_TY_NONE, slot_ty, false});
}

void hl_emit_live_cleanup(HirLowerCtx *hl, bool unwind_pause);
void hl_emit_cur_ssa_drops(HirLowerCtx *hl);
void hl_emit_unwind_pads(HirLowerCtx *hl);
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

MirValue hl_apply_conv(HirLowerCtx *hl, MsNode node, MirValue val, bool want_owned);
MirValue hl_apply_conv_op(HirLowerCtx *hl, HirOperand op, MirValue val, bool want_owned);
MirValue hl_box_borrowed_ret_view(HirLowerCtx *hl, MirValue raw_rv, MirValue rv, MirTy rty);
bool hl_bound_resolve_op(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirRvalue *rv,
                         uint32_t *callee_out, bool *mutating_out, const MsMethodEntry **entry_out);

MirValue hl_place_addr(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty);
MirValue hl_var_arg_addr(HirLowerCtx *hl, HirPlaceId pid);
MirValue hl_coerce_ref(HirLowerCtx *hl, MirValue v, MirTy expected_ty, bool want_owned);
MirValue hl_load_place(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty);
MirValue hl_load_operand(HirLowerCtx *hl, HirOperand op, bool want_owned, MirTy *out_ty);
void hl_store_place(HirLowerCtx *hl, HirPlaceId pid, MirValue val);

static inline MirValue hl_eval_op(HirLowerCtx *hl, HirOperand op, MirTy want_ty, bool want_owned) {
  MirValue v = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, want_owned, NULL), want_owned);
  return want_ty != MIR_NONE ? hl_coerce_ref(hl, v, want_ty, want_owned) : v;
}

static inline HirOperand hl_call_arg_op(const HirTerm *t, const MsCall *call, uint32_t param_idx) {
  const MsNode target = call->args[param_idx].node.node;
  if (target != 0) {
    for (uint32_t j = 0; j < t->nargs; j++) {
      if (t->args[j].ast == target) return t->args[j];
    }
  }
  return t->args[param_idx < t->nargs ? param_idx : 0];
}

MirValue hl_convert_result_alt(HirLowerCtx *hl, MirValue rv, MirTy ret_ty, bool ret_owned);

static inline void hl_store_call_result(HirLowerCtx *hl, const HirTerm *t, MirValue res, MirTy dst_ty, bool want_owned) {
  if (dst_ty == MIR_VOID || res == MIR_NONE) return;
  const MirTy res_ty = mir_b_ty(hl->b, res);
  if (res_ty != dst_ty) {
    if (lower_result_def(hl->cx->module, res_ty, NULL) && lower_result_def(hl->cx->module, dst_ty, NULL)) {
      res = hl_convert_result_alt(hl, res, dst_ty, want_owned);
    } else {
      res = hl_apply_conv(hl, t->ast, res, want_owned);
    }
  }
  hl_store_place(hl, t->dst, res);
}

static inline MirValue hl_read_local(const HirLowerCtx *hl, HirLocal loc) {
  return hl->slots[loc] != MIR_NONE ? mir_b_load(hl->b, hl->slots[loc], hl->local_tys[loc])
                                    : mir_b_use_var(hl->b, hl->vars[loc]);
}

static inline MirValue hl_deref_val(HirLowerCtx *hl, MirValue v, MirTy *ty_out) {
  MirTy ty = mir_b_ty(hl->b, v);
  const MirTyData *d = mir_ty_data(hl->cx->module, ty);
  if (d != NULL && d->kind == MK_REF) {
    ty = d->elem;
    v = mir_b_load(hl->b, v, ty);
  }
  if (ty_out != NULL) *ty_out = ty;
  return v;
}
static inline MirValue hl_as_int(HirLowerCtx *hl, MirValue v) {
  return mir_b_ty(hl->b, v) == MIR_INT ? v : mir_b_emit1(hl->b, MOP_Conv, v, mir_imm_none(), MIR_INT);
}

static inline MirValue hl_strided_ptr(MirBuilder *b, MirValue base, MirValue idx, int64_t stride) {
  return mir_b_emit2(b, MOP_PtrAdd, base, mir_b_binop(b, MOP_IMul, idx, mir_b_iconst(b, stride)), mir_imm_none(), MIR_PTR);
}

MirValue hl_eval_deref_op(HirLowerCtx *hl, HirOperand op, MirTy *ty_out);

MirValue hl_emit_literal_expr(HirLowerCtx *hl, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty);
MirValue hl_emit_number(HirLowerCtx *hl, const MsExpr *expr, MirTy ty, bool negate);
MirValue hl_emit_text(HirLowerCtx *hl, const MsExpr *expr);
MirValue hl_call_join(HirLowerCtx *hl, const char *name_text, const MirTy *params, uint32_t nparams,
                      const MirValue *args, MirRole role);
MirValue hl_emit_make_text(HirLowerCtx *hl, const HirRvalue *rv);

MirValue hl_emit_rvalue(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty, MsNode ast);
MirValue hl_emit_collection_ctor(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty);
void hl_emit_unwind_body(HirLowerCtx *hl);
void hl_emit_unwind_exit(HirLowerCtx *hl);
void hl_emit_fault_site(HirLowerCtx *hl, MirValue checked);
void hl_emit_unwind_check(HirLowerCtx *hl);
bool hl_is_len_or_empty_method(const MsCheckProgram *prog, const MsMethodEntry *entry, bool *is_empty_out);
void hl_emit_len_or_empty(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty, bool is_empty);
void hl_emit_native_call(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty);
bool hl_is_raw_buf_fn(const Lower *cx, MsSymbolId sym);
void hl_emit_raw_buf(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty);
bool hl_is_c_fn(const Lower *cx, MsSymbolId sym);
void hl_emit_c_fn(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty);
MirTy hl_post_conv_mty(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                       HirOperand op, MirTy recv_mty);
MirValue hl_emit_closure(HirLowerCtx *hl, uint32_t child_id, MirTy fn_ty);
bool hl_emit_call(HirLowerCtx *hl, const HirTerm *t, bool *diverged);
bool hl_emit_switch(HirLowerCtx *hl, const HirTerm *t);

void hl_emit_guarded_cleanup(HirLowerCtx *hl, uint32_t idx, bool is_close, bool shield);
MirValue hl_emit_empty_map(HirLowerCtx *hl, MirTy ty);
void hl_resolve_view_results(Lower *cx, MsArena *scratch, const MirFunc *stub, const MsFacts *facts,
                             const LowerSubst *subst, const HirFunc *hfn, MirTy *local_tys);
bool hl_place_case_borrowed(const HirLowerCtx *hl, HirPlace p);
void hl_resolve_iter_locals(Lower *cx, MsArena *scratch, const LowerInstance *inst, const MirFunc *stub,
                            const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty,
                            MirTy *local_tys, uint8_t *needs_slot, uint8_t *borrowed_local);
bool hl_conv_is_non_allocating(const MsFacts *facts, MsNode node);
void hl_premark_borrowed(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty,
                         const MirValue *slots, const MirTy *local_tys, const uint8_t *def_cnt,
                         uint8_t *borrowed_local, uint8_t *non_owning_local);
HirPlaceId hl_place_ret_src(const MsFacts *facts, const HirFunc *hfn, const HirBlockData *bb, HirPlaceId pid,
                            bool *is_null_out);
MirValue hl_emit_iter_init(HirLowerCtx *hl, const HirRvalue *rv);
MirValue hl_emit_iter_next(HirLowerCtx *hl, const HirRvalue *rv);
MirValue hl_load_index(HirLowerCtx *hl, HirLocal idx_loc);
MirValue hl_buf_slot(HirLowerCtx *hl, MirValue seq, MirTy seq_ty, MirValue idx, MirTy *elem_out);
MirValue hl_map_slot(HirLowerCtx *hl, MirValue map, MirTy map_ty, HirLocal key_loc, MirTy *val_out);
void hl_panic_with_repr(HirLowerCtx *hl, const char *prefix, MirValue val, MirTy ty);
bool hl_emit_simd_method(HirLowerCtx *hl, MsSpan op, const MirValue *args, uint32_t argc, MirValue *out);
MirValue hl_emit_simd_load(HirLowerCtx *hl, MirValue seq, MirValue index, MirTy vec);
void hl_emit_simd_store(HirLowerCtx *hl, MirValue seq, MirValue index, MirValue vec);
MirValue hl_emit_c_callback_addr(HirLowerCtx *hl, const HirTerm *t);
bool hl_emit_cfn_call(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty);
bool hl_try_inline_extern(HirLowerCtx *hl, MsSpan nm, const MirValue *vals, uint32_t n, MirTy ret_ty, MirValue *out);
MirValue hl_var_arg_pass(HirLowerCtx *hl, HirOperand op, MirValue *box_slot, MirTy *box_ty, MirValue *wb_addr);
void hl_var_arg_cleanup(HirLowerCtx *hl, const MirValue *slots, const MirTy *tys, const MirValue *wb_addrs, uint32_t n);
bool hl_is_int_wrapper(const MirModule *m, MirTy ty);
bool hl_is_plain_enum_ty(const MirModule *m, MirTy ty);
bool hl_is_all_opt_record(const MirModule *m, MirTy ty);
void hl_emit_opt_pair(HirLowerCtx *hl, MirValue v, MirValue *vals, uint8_t *modes, MirTy *tys, uint32_t *cnt);
void hl_emit_unwind_check_dropping_list(HirLowerCtx *hl, const MirValue *vals, const bool *drop, uint32_t count);
void hl_emit_unwind_check_dropping(HirLowerCtx *hl, MirValue v);
MirValue hl_emit_shielded_close_result(HirLowerCtx *hl, uint32_t slot_result_fn, MirValue addr);
MirValue hl_emit_clone_dropping(HirLowerCtx *hl, MirValue v, MirTy ty, const MirValue *vals, const bool *drop,
                                uint32_t count);
MirValue hl_emit_clone(HirLowerCtx *hl, MirValue v, MirTy ty);
bool hl_lower_body_into(Lower *cx, const LowerInstance *inst, const MirFunc *stub, uint32_t func_slot,
                        const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, bool is_closure);
bool hl_check_place_ref_view(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty);
void hl_call_void_rt(HirLowerCtx *hl, const char *name);
bool hl_compute_needs_slot(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                           const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, bool is_closure,
                           uint8_t *needs_slot);
void hl_mark_multi_move_slots(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                              MirTy recv_mty, uint8_t *needs_slot, bool *fn_has_call);
MirTy hl_list_cursor_ty(Lower *cx, MirTy list_ty, MsTy elem_ms);
bool hl_array_info(Lower *cx, MirTy ty, uint32_t *len_out, MirTy *elem_out);
MirValue hl_emit_array_init(HirLowerCtx *hl, MirTy dst_ty, const HirOperand *ops, uint32_t nops, bool fill);
MirValue hl_emit_probe(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty);
MirValue hl_emit_value_text(HirLowerCtx *hl, MirValue val, MirTy ty, MsNode ast);
MirValue hl_c_load_val(HirLowerCtx *hl, MirValue ptr, MirTy ty);
bool hl_place_is_c_view(const HirLowerCtx *hl, HirPlaceId pid);
void hl_c_store_val(HirLowerCtx *hl, MirValue ptr, MirValue val, MirTy ty);
uint32_t hl_c_field_offset(const MirModule *m, MirTy ty, uint32_t field_idx);
bool hl_c_memory_elem(Lower *cx, MirTy ty, MirTy *elem_out);
bool hl_c_errno_info(Lower *cx, MirTy ty, MirTy *inner_out, bool *is_last_out);
MirValue hl_c_memory_at(HirLowerCtx *hl, MirValue mem, MirValue idx, MirTy elem_ty);
bool hl_c_emit_mem_native(HirLowerCtx *hl, const HirTerm *t, MirValue recv, MirTy rty, MsSpan op, MirTy ret, MirValue *out);
bool hl_indexed_at_info(Lower *cx, MirTy cont_ty, MirTy *key_out, MirTy *val_out, uint32_t *fn_or_mid_out,
                        bool *is_iface_out);
MirValue hl_emit_indexed_at(HirLowerCtx *hl, MirValue cont, MirValue cont_addr, MirTy cont_ty, HirLocal key_loc,
                            MirTy *val_out);
MirValue hl_emit_indexed_slot(HirLowerCtx *hl, MirValue cont_addr, MirTy cont_ty, HirLocal key_loc, MirTy *val_out);
uint32_t hl_member_field_index(const Lower *cx, MirTy base_ty, MsName field_name);
MirValue hl_emit_len_or_empty_val(Lower *cx, MirBuilder *b, MirValue recv, MirTy rty, MirTy dst_ty, bool is_empty);
MirValue hl_emit_fn_val(HirLowerCtx *hl, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty);
MirValue hl_emit_bound_method(HirLowerCtx *hl, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty);
uint32_t hl_build_default_thunk(Lower *cx, uint32_t expr_mod, const MsExpr *def, MsParams prev, const MsDef *rec_def,
                                MsTy self_ty, const LowerSubst *dsubst, MirTy drecv, MirTy thunk_ret,
                                MsName display, MirBuilder *fallback_b, const MirValue *fallback_args,
                                const HirFunc *pre_hfn, uint32_t *nparams_out, MirParam **mp_out);
MirValue hl_emit_default_val(HirLowerCtx *hl, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty);
typedef struct HlConvDrop {
  MirValue val;
  bool opt_box_only;
} HlConvDrop;

static inline void hl_emit_conv_drops(HirLowerCtx *hl, const HlConvDrop *drops, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) {
    if (drops[i].opt_box_only) {
      const MirTyData *vd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, drops[i].val));
      mir_b_alt_release(hl->b, drops[i].val, vd->id, MIR_OPT_SOME, UINT32_MAX);
    } else {
      mir_b_drop(hl->b, drops[i].val);
    }
  }
}

static inline void hl_inflight_push_conv(HirLowerCtx *hl, const HlConvDrop *drops, uint32_t from, uint32_t to) {
  for (uint32_t i = from; i < to; i++) hl_inflight_push(hl, drops[i].val, MS_TY_NONE, drops[i].opt_box_only);
}

MsTy hl_call_arg_ms(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t, const MsCall *call,
                    uint32_t fi);

static inline void hl_inflight_push_arg(HirLowerCtx *hl, uint64_t *mask, uint32_t i, MirValue val,
                                        const HirTerm *t, const MsCall *call, bool no_ms) {
  if (mask != NULL && i < 64) *mask |= UINT64_C(1) << i;
  hl_inflight_push(hl, val, no_ms ? MS_TY_NONE : hl_call_arg_ms(hl->cx, hl->facts, hl->subst, t, call, i), false);
}
void hl_emit_unwind_check_conv_drops(HirLowerCtx *hl, const HlConvDrop *drops, uint32_t n);
MirValue hl_emit_clone_conv_drops(HirLowerCtx *hl, MirValue v, MirTy ty, const HlConvDrop *drops, uint32_t n);
MirValue hl_clone_drop_view(HirLowerCtx *hl, MirValue orig, MirTy ty, const HlConvDrop *drops, uint32_t ndrops);
MirValue hl_clone_borrowed_ret(Lower *cx, MirBuilder *b, MirValue res, bool callee_borrowed, bool callee_view,
                               const MirFunc *stub);

MirValue hl_emit_default_arg(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, uint32_t param_idx,
                             MirTy dst_ty, const MirValue *prev_args, const HlConvDrop *conv_drops,
                             uint32_t nconv_drops, uint64_t owned_mask, MirValue *err_out, MirTy *err_ty_out);
MirValue hl_emit_fallible_default_unwrap(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy param_ty,
                                         uint64_t owned_mask, uint32_t param_idx, MirTy dst_ty, MirValue err_res,
                                         MirTy err_rty, const MirValue *args, const MirValue *dbslots,
                                         const MirTy *dbtys, const MirValue *dwb, uint32_t dnbox,
                                         const HlConvDrop *conv_drops, uint32_t nconv_drops);
MirValue hl_emit_c_union_ctor(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty);
uint32_t hl_member_op_index(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsExpr *mem,
                            uint32_t fallback);
bool hl_emit_embed_bytes(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty);
bool hl_emit_array_call(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty);
MirValue hl_emit_adapt_fn(HirLowerCtx *hl, MirValue value, MsTy from_ms, MsTy to_ms, MirTy to_ty, bool owned);
void hl_emit_default_branch(HirLowerCtx *hl, const HirTerm *t, const MirValue *opt_params, uint8_t *mir_reachable);
void hl_emit_default_drops(HirLowerCtx *hl, const MirValue *def_drop_flags);
const MsExpr *hl_const_expr(Lower *cx, const MsRef *ref);
MirTy hl_c_union_field_ty(Lower *cx, MirTy uty, uint32_t idx);
MirValue hl_run_synthetic_native(Lower *cx, const MsFacts *facts, const LowerSubst *subst, MirBuilder *b,
                                 const MsExpr *mem, const MsRef *ref, MsTy callee_ty, MirTy recv_slot,
                                 const HirLocalInfo *locals, const MsCallArg *cargs, const MirTy *local_tys,
                                 const MirValue *arg_vals, uint32_t nargs, MirTy ret_mty, bool unit_on_void);
MirValue hl_emit_bound_native(HirLowerCtx *hl, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty, MirBuilder *b,
                              MirValue cap0, const MirValue *pvals);
MirValue hl_emit_map_from_entries(HirLowerCtx *hl, MirValue entries_list, MirTy map_ty, bool unpack_pair);
MsName hl_default_callee_display(Lower *cx, const MsCall *call, MsName fallback);
MsTy hl_fn_param_ms(const Lower *cx, MsTy fn_ms, uint32_t idx);
MsTy hl_call_arg_ms(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t, const MsCall *call,
                    uint32_t fi);
bool hl_type_has_closer(Lower *cx, MirTy ty, MsTy src_ms);
bool hl_type_needs_release(Lower *cx, MirTy ty, MsTy src_ms);
void hl_release_moved_param(Lower *cx, MirBuilder *b, MirValue val, MirTy ty, MsTy src_ms);
MirValue hl_ensure_fresh_iface_box(HirLowerCtx *hl, MirValue v, MirTy ty);
uint32_t hl_operation_index(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t, uint32_t index);
void hl_emit_map_insert(HirLowerCtx *hl, HirPlaceId dst, const HirRvalue *rv, MirTy dst_ty);

bool hl_can_borrow_prop(const HirLowerCtx *hl, size_t bi, size_t si, HirLocal droot, HirPlace sp, MirTy dty,
                        uint8_t rv_mode);
MirValue hl_mask_int(HirLowerCtx *hl, MirValue val, MirTy ty);
MirValue hl_emit_string_cmp(HirLowerCtx *hl, MirValue lhs, MirValue rhs, bool eq_only);
MirValue hl_emit_compare_val(HirLowerCtx *hl, MirValue lhs, MirValue rhs, MirTy ty);
MirValue hl_emit_eq_val(HirLowerCtx *hl, MirValue lhs, MirValue rhs, MirTy ty);
MirValue hl_checked_elem_ptr(HirLowerCtx *hl, MirValue base, MirValue idx, MirValue len, int64_t stride);

static inline HirLocal hl_root_local(const HirLowerCtx *hl, HirPlaceId pid) {
  return pid < hl->hfn->places.len && hl->hfn->places.ptr[pid].proj_len == 0 ? hl->hfn->places.ptr[pid].root : HIR_NO_LOCAL;
}

static inline bool hl_local_is_temp(const HirLowerCtx *hl, HirLocal loc) {
  return loc != HIR_NO_LOCAL && (hl->hfn->locals.ptr[loc].flags & HIR_LF_TEMP) != 0;
}

static inline void hl_clear_res_live(HirLowerCtx *hl, HirLocal loc) {
  if (loc != HIR_NO_LOCAL && hl->res_live != NULL && hl->res_live[loc] != MIR_NONE) {
    mir_b_store(hl->b, hl->res_live[loc], mir_b_bconst(hl->b, false));
  }
  if (loc != HIR_NO_LOCAL && hl->res_field_mask != NULL && hl->res_field_mask[loc] != MIR_NONE) {
    mir_b_store(hl->b, hl->res_field_mask[loc], mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT64));
  }
}

static inline void hl_mark_borrowed(HirLowerCtx *hl, HirPlaceId pid, uint8_t tag) {
  const HirLocal loc = hl_root_local(hl, pid);
  if (loc != HIR_NO_LOCAL && hl->borrowed_local != NULL) hl->borrowed_local[loc] = tag;
}

/* ---- hir_lower_meta.c & loop/block helpers ---- */
bool hl_lower_block(HirLowerCtx *hl, HirBlock bi);
void hl_resolve_iter_stmt(HirLowerCtx *hl, HirStmt s);
bool hl_eval_const_bool(const HirLowerCtx *hl, MirValue v, bool *out);
bool hl_is_meta_switch(const HirLowerCtx *hl, const HirTerm *t);
bool hl_emit_meta_switch(HirLowerCtx *hl, const HirTerm *t);
bool hl_load_meta_place(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty, MirValue *out_val);
const HirMetaLoop *hl_find_meta_loop_head(const HirFunc *hfn, HirBlock bb);
bool hl_unroll_meta_loop(HirLowerCtx *hl, const HirMetaLoop *loop);
const HlMetaField *hl_find_meta_field(const HirLowerCtx *hl, HirPlaceId pid);
const HlMetaCase *hl_find_meta_case(const HirLowerCtx *hl, HirPlaceId pid);
const HlMetaCase *hl_active_case_for(const HirLowerCtx *hl, MsTy enum_ms);
bool hl_try_emit_meta_call(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty,
                           bool *diverged, bool *handled);

#endif
