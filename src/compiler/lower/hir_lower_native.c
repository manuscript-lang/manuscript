/* compiler/lower/hir_lower_native.c: native methods, runtime-declared ops, raw buf, and @std/c.ms intrinsics for HIR -> SSA MIR. */
#include "abi/status.h"
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

static MirValue hl_as_int(HirLowerCtx *hl, MirValue v) {
  const MirTy ty = mir_b_ty(hl->b, v);
  return ty == MIR_INT ? v : mir_b_emit1(hl->b, MOP_Conv, v, mir_imm_none(), MIR_INT);
}

static MirValue hl_order_val(MirBuilder *b, MirValue gt, MirValue lt) {
  const MirValue g = mir_b_select(b, gt, mir_b_iconst(b, 1), mir_b_iconst(b, 0));
  const MirValue l = mir_b_select(b, lt, mir_b_iconst(b, 1), mir_b_iconst(b, 0));
  return mir_b_binop(b, MOP_ISub, g, l);
}

static MirValue hl_float_const(MirBuilder *b, double v, MirTy ty) {
  MirImm imm = {.tag = MI_FLOAT};
  __builtin_memcpy(&imm.i, &v, sizeof v);
  return mir_b_emit0(b, MOP_Const, imm, ty);
}

bool hl_is_len_or_empty_method(const MsCheckProgram *prog, const MsMethodEntry *entry, bool *is_empty_out) {
  if (entry == NULL || entry->source == NULL) return false;
  const MsSpan nm = ms_names_span(prog->names, entry->source->func.name);
  if (ms_span_is_text(nm, "length")) {
    if (is_empty_out != NULL) *is_empty_out = false;
    return true;
  }
  if (ms_span_is_text(nm, "is_empty")) {
    if (is_empty_out != NULL) *is_empty_out = true;
    return true;
  }
  return false;
}

static void hl_emit_len_or_empty_val(HirLowerCtx *hl, const HirTerm *t, MirValue recv, MirTy rty, MirTy dst_ty, bool is_empty) {
  MirValue len = MIR_NONE;
  if (rty == MIR_STR) {
    len = mir_b_emit1(hl->b, MOP_StrBytes, recv, mir_imm_none(), MIR_INT);
  } else {
    const MirTyData *d = mir_ty_data(hl->cx->module, rty);
    const MirTypeDef *ldef = &hl->cx->module->type_defs.ptr[d->id];
    const MirValue buf = mir_b_type_get(hl->b, recv, d->id, 0, ldef->fields[0].ty);
    const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
    const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bd->id];
    len = mir_b_type_get(hl->b, buf, bd->id, 1, bdef->fields[1].ty);
  }
  MirValue res = MIR_NONE;
  if (is_empty) {
    const MirTy lty = mir_b_ty(hl->b, len);
    res = mir_b_emit2(hl->b, MOP_ICmp, len, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), lty), mir_imm_cc(MCC_EQ), MIR_BOOL);
  } else {
    res = mir_b_ty(hl->b, len) == dst_ty ? len : mir_b_emit1(hl->b, MOP_Conv, len, mir_imm_none(), dst_ty);
  }
  hl_store_call_result(hl, t, res, dst_ty, true);
}

void hl_emit_len_or_empty(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty, bool is_empty) {
  MirTy rty = MIR_VOID;
  const MirValue recv = hl_deref_val(hl, hl_eval_op(hl, t->args[0], MIR_NONE, false), &rty);
  hl_emit_len_or_empty_val(hl, t, recv, rty, dst_ty, is_empty);
}

static MsName hl_rt_native_name(Lower *cx, MsTy owner, MirTy rty, MsSpan op) {
  if (owner != MS_TY_NONE) {
    const MsTyTable *types = &cx->program->types;
    const char *bn = ms_builtin_name(ms_ty_builtin(types, owner));
    const MsSpan tname = bn[0] != '\0' ? ms_span_of_text(bn) : ms_names_span(cx->program->names, ms_ty_row(types, owner)->name);
    if (tname.len > 0) return lower_rt_type_op_name(cx, "msrt_", tname, op);
  }
  if (rty == MIR_STR) return lower_rt_type_op_name(cx, "msrt_", ms_span_of_text("String"), op);
  if (rty == MIR_FLOAT) return lower_rt_type_op_name(cx, "msrt_", ms_span_of_text("Float"), op);
  if (rty == MIR_FLOAT32) return lower_rt_type_op_name(cx, "msrt_", ms_span_of_text("Float32"), op);
  const MirTyData *rd = mir_ty_data(cx->module, rty);
  if (rd != NULL && rd->kind == MK_TYPE && cx->module->type_defs.ptr[rd->id].bytes) {
    return lower_rt_type_op_name(cx, "msrt_", ms_span_of_text("Bytes"), op);
  }
  if (rd != NULL && rd->kind == MK_OBJ && rd->obj_class == MIR_OBJ_VALUE) {
    return lower_rt_type_op_name(cx, "msrt_", ms_names_span(&cx->module->names, rd->name), op);
  }
  return MS_NAME_EMPTY;
}

MirTy hl_post_conv_mty(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                       HirOperand op, MirTy recv_mty) {
  MirTy ty = hl_place_mty(cx, subst, hfn, op.place, recv_mty);
  if (op.ast == 0) return ty;
  for (size_t i = 0; i < facts->conversions.len; i++) {
    const MsConversion *c = &facts->conversions.ptr[i];
    if (c->node == op.ast) {
      const MirTy to = lower_type(cx, subst, c->to);
      if (to != MIR_NONE) ty = to;
    }
  }
  return ty;
}

static bool hl_try_emit_int_native(HirLowerCtx *hl, const HirTerm *t, MsSpan nm, MirValue recv, MirTy rty, MirTy ret_ty,
                                   MirValue *out) {
  if (t->nargs == 2 && ms_span_is_text(nm, "compare") && ret_ty == MIR_INT) {
    const MirValue arg = hl_eval_op(hl, t->args[1], MIR_NONE, false);
    const bool uns = hl_ty_is_unsigned(hl->cx->module, rty);
    *out = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_ICmp, recv, arg, mir_imm_cc(uns ? MCC_UGT : MCC_GT), MIR_BOOL),
                        mir_b_emit2(hl->b, MOP_ICmp, recv, arg, mir_imm_cc(uns ? MCC_ULT : MCC_LT), MIR_BOOL));
    return true;
  }
  if (t->nargs == 1 && ms_span_is_text(nm, "abs") && ret_ty == rty) {
    const MirValue z = mir_b_iconst(hl->b, 0);
    if (rty == MIR_INT) {
      const MirValue neg = mir_b_emit2(hl->b, MOP_ISubChk, z, recv, mir_imm_none(), MIR_INT);
      hl_emit_fault_site(hl, neg);
      *out = mir_b_select(hl->b, mir_b_icmp(hl->b, MCC_LT, recv, z), neg, recv);
    } else {
      const MirValue w = mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), MIR_INT);
      const MirValue mag = mir_b_select(hl->b, mir_b_icmp(hl->b, MCC_LT, w, z), mir_b_binop(hl->b, MOP_ISub, z, w), w);
      *out = mir_b_emit1(hl->b, MOP_NarrowChk, mag, mir_imm_none(), rty);
      hl_emit_fault_site(hl, *out);
    }
    return true;
  }
  if (t->nargs == 1 && ms_span_is_text(nm, "sign") && rty != MIR_UINT64) {
    const MirValue z = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), rty);
    const bool uns = hl_ty_is_unsigned(hl->cx->module, rty);
    const MirValue ord = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_ICmp, recv, z, mir_imm_cc(uns ? MCC_UGT : MCC_GT), MIR_BOOL),
                                      mir_b_emit2(hl->b, MOP_ICmp, recv, z, mir_imm_cc(uns ? MCC_ULT : MCC_LT), MIR_BOOL));
    *out = ret_ty == MIR_INT ? ord : mir_b_emit1(hl->b, MOP_Conv, ord, mir_imm_none(), ret_ty);
    return true;
  }
  if (t->nargs == 1 && ret_ty == MIR_STR && (ms_span_is_text(nm, "to_hex") || ms_span_is_text(nm, "to_binary"))) {
    const MirTy ity = rty == MIR_UINT64 ? MIR_UINT64 : MIR_INT;
    const MirValue val = rty == ity ? recv : mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), ity);
    const MirValue slot = mir_b_slot(hl->b, MIR_STR);
    const MirParam p[3] = {{ity, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue a[3] = {val, mir_b_iconst(hl->b, ms_span_is_text(nm, "to_hex") ? 16 : 2), slot};
    (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, ity == MIR_UINT64 ? "msrt_uint_to_string_radix" : "msrt_int_to_string_radix",
                                               p, 3, MIR_UINT8, false),
                        a, 3);
    *out = mir_b_take(hl->b, slot, MIR_STR);
    return true;
  }
  if (t->nargs == 2 && ms_span_is_text(nm, "to_string_radix")) {
    const MirValue radix = hl_eval_op(hl, t->args[1], MIR_NONE, false);
    const MirTy ity = rty == MIR_UINT64 ? MIR_UINT64 : MIR_INT;
    const MirValue val = rty == ity ? recv : mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), ity);
    const MirValue slot = mir_b_slot(hl->b, MIR_STR);
    const MirParam p[3] = {{ity, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue a[3] = {val, radix, slot};
    const MirValue st = mir_b_call_rt(
        hl->b, lower_rt_extern(hl->cx, ity == MIR_UINT64 ? "msrt_uint_to_string_radix" : "msrt_int_to_string_radix",
                               p, 3, MIR_UINT8, false),
        a, 3);
    const MirValue ok = mir_b_icmp(hl->b, MCC_NE, st, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT8));
    LowerPick pick = lower_pick_begin(hl->b, ok, ret_ty, MM_MOVE);
    lower_pick_else(hl->b, &pick, mir_b_opt_some(hl->b, mir_b_take(hl->b, slot, MIR_STR), ret_ty));
    *out = lower_pick_end(hl->b, &pick, mir_b_opt_none(hl->b, ret_ty));
    return true;
  }
  if (t->nargs == 1 && (ms_span_is_text(nm, "to_float") || ms_span_is_text(nm, "to_float32")) && hl_ty_is_float(ret_ty)) {
    *out = mir_b_emit1(hl->b, MOP_Cast, recv, mir_imm_cast(rty == MIR_UINT64 ? MCA_U2F : MCA_I2F, 0), ret_ty);
    return true;
  }
  if (t->nargs == 1 && hl_ty_is_int_or_bool(hl->cx->module, ret_ty) && ret_ty != MIR_BOOL &&
      ms_span_ends_with_text(nm, "_wrapping")) {
    MirValue w = rty == ret_ty ? recv : mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), ret_ty);
    const uint32_t dbits = (ret_ty == MIR_INT8 || ret_ty == MIR_UINT8) ? 8u
                           : (ret_ty == MIR_INT16 || ret_ty == MIR_UINT16) ? 16u
                           : (ret_ty == MIR_INT32 || ret_ty == MIR_UINT32) ? 32u : 64u;
    if (dbits < 64u) {
      if (hl_ty_is_unsigned(hl->cx->module, ret_ty)) {
        w = mir_b_binop(hl->b, MOP_And, w, mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)((UINT64_C(1) << dbits) - 1)), ret_ty));
      } else {
        const MirValue up = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(64 - (int64_t)dbits), ret_ty);
        w = mir_b_shift(hl->b, MSH_SSHR, mir_b_shift(hl->b, MSH_SHL, w, up), up);
      }
    }
    *out = w;
    return true;
  }
  if (t->nargs == 1 && (ms_span_starts_with_text(nm, "to_int") || ms_span_starts_with_text(nm, "to_uint"))) {
    const MirTyData *dd = mir_ty_data(hl->cx->module, ret_ty);
    if (dd != NULL && dd->is_opt) {
      *out = mir_b_emit1(hl->b, MOP_Cast, recv, mir_imm_cast(MCA_NARROW_OPT, 0), ret_ty);
    } else {
      *out = rty == ret_ty ? recv : mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), ret_ty);
    }
    return true;
  }
  return false;
}

static bool hl_try_emit_float_native(HirLowerCtx *hl, const HirTerm *t, MsSpan nm, MirValue recv, MirTy rty, MirTy ret_ty,
                                     MirValue *out) {
  if (t->nargs == 1 && rty == MIR_FLOAT32 && ret_ty == MIR_FLOAT &&
      (ms_span_is_text(nm, "to_float") || ms_span_is_text(nm, "to_float64"))) {
    *out = mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), ret_ty);
    return true;
  }
  if (t->nargs == 1 && ms_span_is_text(nm, "is_nan")) {
    *out = mir_b_emit2(hl->b, MOP_FCmp, recv, recv, mir_imm_cc(MCC_NE), MIR_BOOL);
    return true;
  }
  if (t->nargs == 1 && ms_span_is_text(nm, "is_finite")) {
    const MirValue diff = mir_b_emit2(hl->b, MOP_FBin, recv, recv, mir_imm_kind(MFB_SUB), rty);
    *out = mir_b_emit2(hl->b, MOP_FCmp, diff, hl_float_const(hl->b, 0.0, rty), mir_imm_cc(MCC_EQ), MIR_BOOL);
    return true;
  }
  if (t->nargs == 1 && ms_span_is_text(nm, "abs")) {
    *out = mir_b_emit1(hl->b, MOP_FUn, recv, mir_imm_kind(MFU_ABS), rty);
    return true;
  }
  if (t->nargs == 1 && ms_span_is_text(nm, "sign")) {
    const MirValue z = hl_float_const(hl->b, 0.0, rty);
    *out = mir_b_select(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, z, mir_imm_cc(MCC_GT), MIR_BOOL),
                        hl_float_const(hl->b, 1.0, rty),
                        mir_b_select(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, z, mir_imm_cc(MCC_LT), MIR_BOOL),
                                     hl_float_const(hl->b, -1.0, rty), recv));
    return true;
  }
  if (t->nargs == 1 && ms_span_is_text(nm, "truncate_to_int")) {
    *out = mir_b_emit1(hl->b, MOP_Cast, recv, mir_imm_cast(MCA_F2I_OPT, 0), ret_ty);
    return true;
  }
  if (t->nargs == 2 && rty == MIR_FLOAT && ret_ty == MIR_STR &&
      (ms_span_is_text(nm, "to_fixed") || ms_span_is_text(nm, "to_precision") || ms_span_is_text(nm, "to_exponential"))) {
    const MirValue digits = hl_eval_op(hl, t->args[1], MIR_NONE, false);
    const MirValue slot = mir_b_slot(hl->b, MIR_STR);
    static const MirParam p[3] = {{MIR_FLOAT, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue a[3] = {recv, digits, slot};
    const char *rt = ms_span_is_text(nm, "to_precision") ? "msrt_float_to_precision"
                     : ms_span_is_text(nm, "to_exponential") ? "msrt_float_to_exponential"
                                                             : "msrt_float_to_fixed";
    (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, rt, p, 3, MIR_VOID, false), a, 3);
    *out = mir_b_take(hl->b, slot, MIR_STR);
    return true;
  }
  if (t->nargs == 2 && ms_span_is_text(nm, "compare") && ret_ty == MIR_INT) {
    const MirValue arg = hl_eval_op(hl, t->args[1], MIR_NONE, false);
    const MirValue a = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, arg, mir_imm_cc(MCC_GT), MIR_BOOL),
                                    mir_b_emit2(hl->b, MOP_FCmp, recv, arg, mir_imm_cc(MCC_LT), MIR_BOOL));
    const MirValue b = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, recv, mir_imm_cc(MCC_NE), MIR_BOOL),
                                    mir_b_emit2(hl->b, MOP_FCmp, arg, arg, mir_imm_cc(MCC_NE), MIR_BOOL));
    *out = mir_b_binop(hl->b, MOP_IAdd, a, b);
    return true;
  }
  return false;
}

void hl_emit_native_call(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty) {
  const MsExpr *cal = t->expr->u.call.callee->kind == MS_E_APPLY ? t->expr->u.call.callee->u.apply.left : t->expr->u.call.callee;
  const MsSpan nm = ms_names_span(hl->cx->program->names, cal->u.member.name);
  MirTy rty = MIR_NONE;
  MirValue recv = hl_eval_deref_op(hl, t->args[0], &rty);
  const MirTy ret_ty = t->ast != 0 ? lower_type(hl->cx, hl->subst, ms_facts_type(hl->facts, t->ast)) : dst_ty;
  const MirTyData *rd1 = mir_ty_data(hl->cx->module, rty);
  const bool is_seq = (rd1 != NULL && rd1->kind == MK_TYPE && hl->cx->module->type_defs.ptr[rd1->id].bytes) ||
                      mir_ty_is_list(hl->cx->module, rty, NULL);
  if (t->nargs == 1 && (rty == MIR_STR || is_seq) && (ms_span_is_text(nm, "length") || ms_span_is_text(nm, "is_empty"))) {
    hl_emit_len_or_empty_val(hl, t, recv, rty, dst_ty, ms_span_is_text(nm, "is_empty"));
    return;
  }
  MirValue res = MIR_NONE;
  bool is_view = false;
  if (t->nargs == 1 && ms_span_is_text(nm, "clone")) {
    uint32_t sid = 0, did = 0;
    if (ret_ty == rty) {
      res = mir_needs_drop(hl->cx->module, rty) ? mir_b_clone(hl->b, recv, rty) : recv;
    } else if (lower_result_def(hl->cx->module, rty, &sid) && lower_result_def(hl->cx->module, ret_ty, &did)) {
      const MirAltDef *sa = &hl->cx->module->alts.ptr[sid];
      const MirBlock ok_bb = mir_b_new_block(hl->b), err_bb = mir_b_new_block(hl->b), join = mir_b_new_block(hl->b);
      const MirValue out = mir_b_add_block_param(hl->b, join, ret_ty, MM_MOVE);
      mir_b_cond_seal(hl->b, mir_b_icmp(hl->b, MCC_EQ, mir_b_alt_tag(hl->b, recv), mir_b_iconst(hl->b, 0)), ok_bb, err_bb);
      mir_b_switch_to(hl->b, ok_bb);
      MirValue ok_res = MIR_NONE;
      if (sa->cases[0].nfields == 1) {
        MirTy oty = sa->cases[0].fields[0].ty;
        MirValue v = hl_deref_val(hl, mir_b_alt_get(hl->b, recv, sid, 0, 0, oty), &oty);
        if (mir_needs_drop(hl->cx->module, oty)) v = mir_b_clone(hl->b, v, oty);
        ok_res = mir_b_emit(hl->b, MOP_AltNew, &v, 1, mir_imm_case(did, 0), ret_ty);
      } else {
        ok_res = mir_b_emit(hl->b, MOP_AltNew, NULL, 0, mir_imm_case(did, 0), ret_ty);
      }
      mir_b_br(hl->b, join, &ok_res, 1);
      mir_b_switch_to(hl->b, err_bb);
      const MirTy ety = sa->cases[1].fields[0].ty;
      MirValue e = mir_b_alt_get(hl->b, recv, sid, 1, 0, ety);
      if (mir_needs_drop(hl->cx->module, ety)) e = mir_b_clone(hl->b, e, ety);
      const MirValue err_res = mir_b_emit(hl->b, MOP_AltNew, &e, 1, mir_imm_case(did, 1), ret_ty);
      mir_b_br(hl->b, join, &err_res, 1);
      mir_b_enter(hl->b, join);
      res = out;
    }
  } else if (t->nargs == 1 && ms_span_is_text(nm, "to_string") && ret_ty == MIR_STR) {
    res = hl_emit_value_text(hl, recv, rty, t->args[0].ast);
  } else if (hl_ty_is_int_or_bool(hl->cx->module, rty) && rty != MIR_BOOL &&
             hl_try_emit_int_native(hl, t, nm, recv, rty, ret_ty, &res)) {
    /* handled */
  } else if (hl_ty_is_float(rty) && hl_try_emit_float_native(hl, t, nm, recv, rty, ret_ty, &res)) {
    /* handled */
  } else if (rty == MIR_PTR && t->nargs == 1 && ms_span_is_text(nm, "read")) {
    if (mir_ty_data(hl->cx->module, dst_ty)->kind == MK_REF) res = mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), dst_ty);
    else if (mir_is_c_struct(hl->cx->module, ret_ty)) res = hl_c_load_val(hl, recv, ret_ty);
    else res = mir_b_load(hl->b, recv, ret_ty);
  } else if (rty == MIR_PTR && t->nargs == 2 && ms_span_is_text(nm, "write") && ret_ty == MIR_VOID) {
    const MirValue v = hl_eval_op(hl, t->args[1], MIR_NONE, true);
    if (mir_is_c_struct(hl->cx->module, mir_b_ty(hl->b, v))) hl_c_store_val(hl, recv, v, mir_b_ty(hl->b, v));
    else mir_b_store(hl->b, recv, v);
    return;
  } else if (rty == MIR_PTR && t->nargs == 1 && (ms_span_is_text(nm, "as_const") || ms_span_is_text(nm, "to_fn"))) {
    res = recv;
  } else if (rty == MIR_PTR && t->nargs == 1 && ms_span_is_text(nm, "address")) {
    res = mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), MIR_UINT64);
  } else if (rty == MIR_PTR && t->nargs == 2 && ms_span_is_text(nm, "equals") && ret_ty == MIR_BOOL) {
    res = mir_b_icmp(hl->b, MCC_EQ, recv, hl_eval_op(hl, t->args[1], MIR_NONE, false));
  } else if (rty == MIR_STR && ms_span_is_text(nm, "scalar_at") && ret_ty == MIR_INT && (t->nargs == 2 || t->nargs == 3)) {
    const MirValue off = hl_as_int(hl, hl_eval_op(hl, hl_call_arg_op(t, call, 1), MIR_NONE, false));
    const MirTy opt_int = mir_ty_opt(hl->cx->module, MIR_INT);
    MirValue defv = mir_b_opt_none(hl->b, opt_int);
    if (t->nargs == 3) {
      const MirValue opt = hl_eval_op(hl, hl_call_arg_op(t, call, 2), MIR_NONE, false);
      const MirTy oty = mir_b_ty(hl->b, opt);
      const MirTyData *od = oty != MIR_NONE ? mir_ty_data(hl->cx->module, oty) : NULL;
      if (oty == MIR_INT) defv = mir_b_opt_some(hl->b, opt, opt_int);
      else if (oty == opt_int) defv = opt;
      else if (od != NULL && od->is_opt && od->elem == opt_int) {
        const LowerPick pk = lower_pick_begin(hl->b, mir_b_opt_is_some(hl->b, opt), opt_int, MM_BORROW);
        lower_pick_else(hl->b, &pk, mir_b_opt_get(hl->b, opt, opt_int));
        defv = lower_pick_end(hl->b, &pk, mir_b_opt_none(hl->b, opt_int));
      }
    }
    const MirTy pt[3] = {MIR_STR, MIR_INT, opt_int};
    const MirValue pa[3] = {recv, off, defv};
    res = mir_b_call_rt(hl->b, mir_extern_get(hl->cx->module, ms_span_of_text("msrt_string_scalar_at"), pt, 3, MIR_INT, false, MR_NONE), pa, 3);
    hl_emit_unwind_check(hl);
  } else if (rty == MIR_STR && t->nargs == 1 && ms_span_is_text(nm, "view_bytes")) {
    MirValue str_slot = MIR_NONE;
    if (hl->slots != NULL && t->args[0].place < hl->hfn->places.len &&
        hl->hfn->places.ptr[t->args[0].place].proj_len == 0) {
      str_slot = hl->slots[hl->hfn->places.ptr[t->args[0].place].root];
    }
    if (str_slot == MIR_NONE) str_slot = mir_b_slot_with(hl->b, MIR_STR, recv, false);
    const MirValue slot = mir_b_slot(hl->b, ret_ty);
    static const MirParam p[] = {{MIR_PTR, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue a[2] = {str_slot, slot};
    (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_view_bytes", p, 2, MIR_VOID, false), a, 2);
    res = mir_b_load(hl->b, slot, ret_ty);
    is_view = true;
  } else if (t->nargs == 1 && ms_span_is_text(nm, "hash") && ret_ty == MIR_INT) {
    res = lower_slot_hash(hl->cx, hl->b, recv, rty);
  } else if (t->nargs == 2 && ms_span_is_text(nm, "equals") && ret_ty == MIR_BOOL) {
    res = lower_slot_eq(hl->cx, hl->b, recv, hl_eval_op(hl, t->args[1], MIR_NONE, false), rty);
  } else if (rd1 != NULL && rd1->kind == MK_VEC) {
    MirValue sa[4] = {recv};
    for (uint32_t i = 1; i < t->nargs && i < 4; i++) sa[i] = hl_eval_op(hl, hl_call_arg_op(t, call, i), MIR_NONE, false);
    const MsMethodEntry *me = ms_check_method_at(hl->cx->program, call->callee.decl.module, call->callee.decl.node);
    (void)hl_emit_simd_method(hl, ms_names_span(hl->cx->program->names, me->source->func.name), sa, t->nargs, &res);
  } else if (is_seq && t->nargs == 2 && ms_span_is_text(nm, "load") && mir_ty_data(hl->cx->module, ret_ty)->kind == MK_VEC) {
    res = hl_emit_simd_load(hl, recv, hl_eval_op(hl, hl_call_arg_op(t, call, 1), MIR_NONE, false), ret_ty);
  } else if (is_seq && t->nargs == 3 && ms_span_is_text(nm, "store") && ret_ty == MIR_VOID &&
             mir_ty_data(hl->cx->module, hl_place_mty(hl->cx, hl->subst, hl->hfn, t->args[2].place, hl->receiver_mty))->kind == MK_VEC) {
    hl_emit_simd_store(hl, recv, hl_eval_op(hl, hl_call_arg_op(t, call, 1), MIR_NONE, false),
                       hl_eval_op(hl, hl_call_arg_op(t, call, 2), MIR_NONE, false));
  } else if (hl_c_emit_mem_native(hl, t, recv, rty, nm, ret_ty, &res)) {
    if (ret_ty == MIR_VOID) return;
  } else {
    const MsName rt_name = hl_rt_native_name(hl->cx, call->callee.owner, rty, nm);
    MirValue vals[9];
    MirTy tys[9];
    vals[0] = recv;
    tys[0] = rty;
    if (ms_span_is_text(nm, "to_decimal") && mir_is_narrow_int(rty)) {
      vals[0] = mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), MIR_INT);
      tys[0] = MIR_INT;
    }
    for (uint32_t i = 1; i < t->nargs; i++) {
      vals[i] = hl_deref_val(hl, hl_eval_op(hl, hl_call_arg_op(t, call, i), MIR_NONE, false), &tys[i]);
    }
    const MirTyData *rd = mir_ty_data(hl->cx->module, ret_ty);
    const MsSpan rt_span = ms_names_span(&hl->cx->module->names, rt_name);
    const MsSymbol *decl_sym = lower_find_std_fn(hl->cx, rt_span, true);
    const bool decl_opt = decl_sym != NULL &&
                          ms_ty_unwrap_nullable(&hl->cx->program->types, ms_ty_result(&hl->cx->program->types, decl_sym->ty)) != MS_TY_NONE;
    if (rd != NULL && rd->is_opt && (!mir_is_scalar(hl->cx->module, rd->elem) || decl_opt)) {
      const MirValue slot = mir_b_slot(hl->b, rd->elem);
      vals[t->nargs] = slot;
      tys[t->nargs] = MIR_PTR;
      const uint32_t ext = mir_extern_get(hl->cx->module, rt_span, tys, t->nargs + 1, MIR_UINT8, false, fn_native_role(rt_span));
      const MirValue st = mir_b_call_rt(hl->b, ext, vals, t->nargs + 1);
      const MirValue ok = mir_b_icmp(hl->b, MCC_NE, st, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT8));
      LowerPick pick = lower_pick_begin(hl->b, ok, ret_ty, MM_MOVE);
      const MirValue val = mir_b_load_or_take(hl->b, slot, rd->elem, mir_needs_drop(hl->cx->module, rd->elem));
      lower_pick_else(hl->b, &pick, mir_b_opt_some(hl->b, val, ret_ty));
      res = lower_pick_end(hl->b, &pick, mir_b_opt_none(hl->b, ret_ty));
    } else {
      const bool declared_view = ms_own_declared_view_result(hl->cx->program, &call->callee) || hl->b->func.ret_borrowed;
      const bool is_bytes_ret = rd != NULL && rd->kind == MK_TYPE && hl->cx->module->type_defs.ptr[rd->id].bytes;
      const bool views = declared_view && (ret_ty == MIR_STR || is_bytes_ret);
      const bool view_list = declared_view && mir_ty_is_list(hl->cx->module, ret_ty, NULL);
      if (declared_view && hl->b->func.ret_borrowed && rty == MIR_STR && hl->slots != NULL &&
          t->args[0].place < hl->hfn->places.len && hl->hfn->places.ptr[t->args[0].place].proj_len == 0 &&
          hl->slots[hl->hfn->places.ptr[t->args[0].place].root] != MIR_NONE) {
        vals[0] = hl->slots[hl->hfn->places.ptr[t->args[0].place].root];
        tys[0] = MIR_PTR;
      }
      uint32_t ext = MIR_NONE;
      if (views || view_list) {
        MirParam *mp = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirParam, t->nargs);
        for (uint32_t i = 0; i < t->nargs; i++) mp[i] = (MirParam){tys[i], (uint8_t)MM_BORROW};
        ext = mir_extern_intern(hl->cx->module,
                                &(const MirExtern){.name = mir_name(hl->cx->module, rt_span),
                                                   .params = mp, .nparams = t->nargs, .ret = ret_ty,
                                                   .fresh = false, .views = true, .role = (uint8_t)MR_VIEW_RESULT});
      } else {
        const MsName twin = lower_fmt_name(hl->cx, "%.*s_take", (int)rt_span.len, (const char *)rt_span.ptr);
        const MsSpan rt_span2 = ms_names_span(&hl->cx->module->names, rt_name);
        const MsSymbol *decl = lower_find_std_fn(hl->cx, rt_span2, true);
        const bool changes = decl != NULL && ms_ty_param_count(&hl->cx->program->types, decl->ty) > 0 &&
                             (ms_ty_params(&hl->cx->program->types, decl->ty)[0].flags & MS_PARAM_VAR) != 0;
        const bool takes_dying = !changes && lower_find_std_fn(hl->cx, ms_names_span(&hl->cx->module->names, twin), true) != NULL;
        ext = mir_extern_get(hl->cx->module, rt_span2, tys, t->nargs, ret_ty, false,
                             takes_dying ? MR_TAKES_DYING : fn_native_role(rt_span2));
      }
      res = mir_b_call_rt(hl->b, ext, vals, t->nargs);
      const bool recv_temp = t->nargs > 0 && t->args[0].place < hl->hfn->places.len &&
                             hl->hfn->places.ptr[t->args[0].place].proj_len == 0 &&
                             (hl->hfn->locals.ptr[hl->hfn->places.ptr[t->args[0].place].root].flags & HIR_LF_TEMP) != 0;
      const bool keep_view = views && !recv_temp && (t->nargs == 0 || t->args[0].mode != HIR_MOVE);
      if (views && !keep_view && mir_needs_drop(hl->cx->module, ret_ty)) res = mir_b_clone(hl->b, res, ret_ty);
      if (keep_view && t->dst < hl->hfn->places.len && hl->hfn->places.ptr[t->dst].proj_len == 0 &&
          hl->borrowed_local != NULL) {
        hl->borrowed_local[hl->hfn->places.ptr[t->dst].root] = 1;
      }
    }
  }
  if (ret_ty != MIR_VOID) {
    hl_store_call_result(hl, t, res, dst_ty, !is_view);
    if (res != MIR_NONE && dst_ty != MIR_VOID && is_view && t->dst < hl->hfn->places.len &&
        hl->hfn->places.ptr[t->dst].proj_len == 0 && hl->borrowed_local != NULL) {
      hl->borrowed_local[hl->hfn->places.ptr[t->dst].root] = 1;
    }
  }
}

bool hl_is_raw_buf_fn(const Lower *cx, MsSymbolId sym) {
  if (sym == 0) return false;
  const MsSpan mod = ms_names_span(cx->program->names, cx->program->modules.ptr[cx->program->symbols.ptr[sym].module].id);
  return ms_span_is_text(mod, "@std/internal/runtime/buf.ms");
}

static MirValue hl_buf_checked_slot(HirLowerCtx *hl, MirValue ptr, MirValue len, MirValue idx, MirTy elem) {
  const MirValue iv = hl_as_int(hl, idx), lv = hl_as_int(hl, len);
  const MirValue checked = mir_b_emit2(hl->b, MOP_BoundsChk, iv, lv, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, checked);
  const MirValue base = mir_b_ty(hl->b, ptr) == MIR_PTR ? ptr : mir_b_opt_get(hl->b, ptr, MIR_PTR);
  const int64_t stride = (int64_t)lower_type_mem(hl->cx->module, elem).size;
  return mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, checked, mir_b_iconst(hl->b, stride)),
                     mir_imm_none(), MIR_PTR);
}

void hl_emit_raw_buf(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty) {
  const MsSpan nm = ms_names_span(hl->cx->program->names, hl->cx->program->symbols.ptr[sym].name);
  const MirTy elem = lower_type(hl->cx, hl->subst, call->type_args[0]);
  const bool put = ms_span_is_text(nm, "buf_put_slot");
  MirValue a[4] = {MIR_NONE, MIR_NONE, MIR_NONE, MIR_NONE};
  for (uint32_t i = 0; i < call->arg_count && i < 4; i++) {
    a[i] = hl_eval_op(hl, hl_call_arg_op(t, call, i), MIR_NONE, put && i == 1);
  }
  MirValue res = MIR_NONE;
  if (ms_span_is_text(nm, "buf_elem_size")) {
    const int64_t bytes = (int64_t)lower_type_mem(hl->cx->module, elem).size;
    res = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(bytes), MIR_UINT64);
  } else if (ms_span_is_text(nm, "buf_slot_at")) {
    res = hl_buf_checked_slot(hl, a[0], a[1], a[2], elem);
  } else if (ms_span_is_text(nm, "buf_view_at")) {
    const MirValue slot = hl_buf_checked_slot(hl, a[0], a[1], a[2], elem);
    if (dst_ty == MIR_PTR) {
      res = slot;
    } else {
      res = mir_b_load(hl->b, slot, elem);
      if (mir_needs_drop(hl->cx->module, elem)) res = mir_b_clone(hl->b, res, elem);
    }
  } else if (ms_span_is_text(nm, "buf_take_slot")) {
    res = mir_b_take(hl->b, a[0], elem);
  } else if (put) {
    mir_b_store_or_put(hl->b, a[0], a[1], mir_needs_drop(hl->cx->module, elem));
    return;
  } else if (ms_span_is_text(nm, "buf_slot_hash")) {
    res = mir_b_load(hl->b, a[0], MIR_UINT64);
  } else if (ms_span_is_text(nm, "buf_clone_val")) {
    res = mir_needs_drop(hl->cx->module, elem) ? mir_b_clone(hl->b, a[0], elem) : a[0];
  }
  hl_store_call_result(hl, t, res, dst_ty, true);
}

MirValue hl_emit_empty_table(HirLowerCtx *hl, MirTy table_ty) {
  const uint32_t tid = mir_ty_data(hl->cx->module, table_ty)->id;
  const MirTypeDef *tdef = &hl->cx->module->type_defs.ptr[tid];
  const MirValue z = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT64);
  const MirValue tf[6] = {mir_b_opt_none(hl->b, tdef->fields[0].ty), mir_b_opt_none(hl->b, tdef->fields[1].ty), z, z, z, z};
  return mir_b_emit(hl->b, MOP_TypeNew, tf, 6, mir_imm_type(tid), table_ty);
}

MirValue hl_emit_empty_buf(HirLowerCtx *hl, MirTy buf_ty) {
  const MirTyData *bd = mir_ty_data(hl->cx->module, buf_ty);
  const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bd->id];
  const MirValue z[3] = {mir_b_opt_none(hl->b, bdef->fields[0].ty),
                         mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), bdef->fields[1].ty),
                         mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), bdef->fields[2].ty)};
  return mir_b_emit(hl->b, MOP_TypeNew, z, 3, mir_imm_type(bd->id), buf_ty);
}

MirValue hl_emit_empty_map(HirLowerCtx *hl, MirTy ty) {
  const uint32_t mid = mir_ty_data(hl->cx->module, ty)->id;
  const MirValue table = hl_emit_empty_table(hl, hl->cx->module->type_defs.ptr[mid].fields[0].ty);
  return mir_b_emit(hl->b, MOP_TypeNew, &table, 1, mir_imm_type(mid), ty);
}

MirValue hl_emit_empty_seq(HirLowerCtx *hl, MirTy seq_ty) {
  const uint32_t sid = mir_ty_data(hl->cx->module, seq_ty)->id;
  const MirValue buf = hl_emit_empty_buf(hl, hl->cx->module->type_defs.ptr[sid].fields[0].ty);
  return mir_b_emit(hl->b, MOP_TypeNew, &buf, 1, mir_imm_type(sid), seq_ty);
}

MirValue hl_emit_collection_ctor(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty) {
  MirTy elem = MIR_NONE;
  const MirTyData *dd = mir_ty_data(hl->cx->module, dst_ty);
  if (t->nargs == 1 && dd != NULL && dd->kind == MK_TYPE &&
      hl_place_mty(hl->cx, hl->subst, hl->hfn, t->args[0].place, hl->receiver_mty) ==
          hl->cx->module->type_defs.ptr[dd->id].fields[0].ty) {
    const MirValue f0 = hl_eval_op(hl, t->args[0], MIR_NONE, true);
    return mir_b_emit(hl->b, MOP_TypeNew, &f0, 1, mir_imm_type(dd->id), dst_ty);
  }
  if (mir_ty_is_list(hl->cx->module, dst_ty, &elem)) {
    if (call->arg_count == 0 || t->nargs == 0) return hl_emit_empty_seq(hl, dst_ty);
    const MirValue opt_cap = hl_eval_op(hl, t->args[0], MIR_NONE, false);
    const bool is_opt = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, opt_cap))->is_opt;
    const MirValue asked = is_opt ? mir_b_opt_get(hl->b, opt_cap, MIR_UINT64) : opt_cap;
    const MirValue limit = mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)1 << 27), MIR_UINT64);
    const MirValue capped = mir_b_select(hl->b, mir_b_emit2(hl->b, MOP_ICmp, asked, limit, mir_imm_cc(MCC_UGT), MIR_BOOL),
                                         limit, asked);
    const MirValue capped_i = mir_b_emit1(hl->b, MOP_Conv, capped, mir_imm_none(), MIR_INT);
    const MirValue cap = is_opt ? mir_b_select(hl->b, mir_b_opt_is_some(hl->b, opt_cap), capped_i, mir_b_iconst(hl->b, 0))
                                : capped_i;
    const MirTy buf_ty = hl->cx->module->type_defs.ptr[dd->id].fields[0].ty;
    const MirTyData *bd = mir_ty_data(hl->cx->module, buf_ty);
    const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bd->id];
    const MirTy ptr_opt = bdef->fields[0].ty, u64_ty = bdef->fields[1].ty;
    const uint32_t sz = lower_type_mem(hl->cx->module, elem).size;
    const MirValue nz = mir_b_icmp(hl->b, MCC_NE, cap, mir_b_iconst(hl->b, 0));
    LowerPick pick = lower_pick_begin(hl->b, nz, ptr_opt, MM_BORROW);
    const MirValue bytes = mir_b_binop(hl->b, MOP_IMul, cap, mir_b_iconst(hl->b, (int64_t)(sz > 0 ? sz : 1)));
    static const MirParam ap[] = {{MIR_INT, (uint8_t)MM_BORROW}};
    const MirValue raw = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_alloc", ap, 1, MIR_PTR, false), &bytes, 1);
    lower_pick_else(hl->b, &pick, mir_b_opt_some(hl->b, raw, ptr_opt));
    const MirValue ptr = lower_pick_end(hl->b, &pick, mir_b_opt_none(hl->b, ptr_opt));
    const MirValue cap_u = mir_b_emit1(hl->b, MOP_Conv, cap, mir_imm_none(), u64_ty);
    const MirValue f[3] = {ptr, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), u64_ty), cap_u};
    const MirValue buf = mir_b_emit(hl->b, MOP_TypeNew, f, 3, mir_imm_type(bd->id), buf_ty);
    return mir_b_emit(hl->b, MOP_TypeNew, &buf, 1, mir_imm_type(dd->id), dst_ty);
  }
  if (mir_ty_is_map_or_set(hl->cx->module, dst_ty)) {
    MirValue set_v = hl_emit_empty_map(hl, dst_ty);
    if (t->nargs == 1 && mir_ty_is_list(hl->cx->module, hl_place_mty(hl->cx, hl->subst, hl->hfn, t->args[0].place, hl->receiver_mty), &elem)) {
      const MirValue list_v = hl_eval_op(hl, t->args[0], MIR_NONE, false);
      const MirTy lty = mir_b_ty(hl->b, list_v);
      const uint32_t lid = mir_ty_data(hl->cx->module, lty)->id;
      const MirTy buf_ty = hl->cx->module->type_defs.ptr[lid].fields[0].ty;
      const uint32_t bid = mir_ty_data(hl->cx->module, buf_ty)->id;
      const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bid];
      const MirValue buf = mir_b_type_get(hl->b, list_v, lid, 0, buf_ty);
      const MirValue len = mir_b_emit1(hl->b, MOP_Conv, mir_b_type_get(hl->b, buf, bid, 1, bdef->fields[1].ty),
                                       mir_imm_none(), MIR_INT);
      const MsTy src = lower_source_type(hl->cx, dst_ty);
      MsName add = MS_NAME_EMPTY;
      (void)ms_names_find(hl->cx->program->names, ms_span_of_text("add"), &add);
      const uint32_t add_fn = lower_operation_method(hl->cx, src, add, NULL, 0, MS_TY_NONE, false);
      const MirFunc *af = &hl->cx->module->funcs.ptr[add_fn];
      const MirValue slot = mir_b_slot(hl->b, dst_ty);
      mir_b_store(hl->b, slot, set_v);
      const MirBlock head = mir_b_new_block(hl->b), body = mir_b_new_block(hl->b), done = mir_b_new_block(hl->b);
      const MirValue idx = mir_b_add_block_param(hl->b, head, MIR_INT, MM_BORROW);
      const MirValue z = mir_b_iconst(hl->b, 0);
      mir_b_br(hl->b, head, &z, 1);
      mir_b_switch_to(hl->b, head);
      mir_b_cond(hl->b, mir_b_icmp(hl->b, MCC_LT, idx, len), body, done);
      mir_b_seal_block(hl->b, done);
      mir_b_enter(hl->b, body);
      MirTy ety = MIR_NONE;
      const MirValue ep = hl_buf_slot(hl, list_v, lty, idx, &ety);
      MirValue ev = mir_b_load(hl->b, ep, ety);
      if (af->params[1].mode == MM_MOVE && mir_needs_drop(hl->cx->module, ety)) ev = mir_b_clone(hl->b, ev, ety);
      (void)mir_b_call2(hl->b, add_fn, slot, ev);
      hl_emit_unwind_check(hl);
      const MirValue next = mir_b_binop(hl->b, MOP_IAdd, idx, mir_b_iconst(hl->b, 1));
      mir_b_br(hl->b, head, &next, 1);
      mir_b_seal_block(hl->b, head);
      mir_b_switch_to(hl->b, done);
      if (t->args[0].mode == HIR_MOVE && mir_needs_drop(hl->cx->module, lty)) mir_b_drop(hl->b, list_v);
      return mir_b_load(hl->b, slot, dst_ty);
    }
    return set_v;
  }
  const MsExpr *written = t->expr->u.call.args.len == 1 ? t->expr->u.call.args.ptr[0].value : NULL;
  const bool empty_list = written != NULL && written->kind == MS_E_LIST && written->u.list.len == 0;
  if (t->nargs == 1 && !empty_list) {
    const MirValue vals = hl_eval_op(hl, t->args[0], MIR_NONE, false);
    const MirValue slot = mir_b_slot(hl->b, dst_ty);
    MirTy v_elem = MIR_NONE;
    const char *rt = mir_ty_is_list(hl->cx->module, mir_b_ty(hl->b, vals), &v_elem) && v_elem == MIR_UINT8
                         ? "msrt_bytes_copy"
                         : "msrt_bytes_from_ints";
    const MirParam bp[2] = {{mir_b_ty(hl->b, vals), (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue ba[2] = {vals, slot};
    (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, rt, bp, 2, MIR_VOID, false), ba, 2);
    return mir_b_take(hl->b, slot, dst_ty);
  }
  return hl_emit_empty_seq(hl, dst_ty);
}

/* Builds a synthetic single-call HIR frame for a bound native member (e.g. `"abc".contains` or `3.to_string`). */
static bool hl_bound_native_frame(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirRvalue *rv,
                                  const MsRef *ref, MirTy dst_ty, HirLocalInfo locals[17], HirPlace places[17],
                                  HirOperand args[16], MsCallArg cargs[16], HirFunc *fake_hfn, MsExpr *fake_expr,
                                  MsCall *fake_call, HirTerm *fake_term) {
  const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
  const MsExpr *mem = rv->expr != NULL && rv->expr->kind == MS_E_APPLY ? rv->expr->u.apply.left : rv->expr;
  if (d == NULL || d->kind != MK_FN || d->nargs > 15 || mem == NULL || mem->kind != MS_E_MEMBER) return false;
  const MsTy fn_raw = ms_facts_type(facts, rv->ref_id);
  const MsTy fn_ms = fn_raw != MS_TY_NONE
                         ? ms_ty_subst(&cx->program->types, fn_raw, subst->vars, subst->args, subst->count)
                         : MS_TY_NONE;
  if (fn_ms == MS_TY_NONE || ms_ty_param_count(&cx->program->types, fn_ms) != d->nargs) return false;
  const MsTyParam *fp = ms_ty_params(&cx->program->types, fn_ms);
  const MsTy raw_recv = ms_facts_type(facts, mem->u.member.left->id);
  const uint32_t nargs = d->nargs + 1u;
  for (uint32_t i = 0; i < nargs; i++) {
    const MsTy lty = i == 0 ? raw_recv : ms_ty_unref(&cx->program->types, fp[i - 1].ty);
    locals[i] = (HirLocalInfo){.ty = lty, .flags = i == 0 ? HIR_LF_SELF : 0};
    places[i] = (HirPlace){.root = i, .ty = lty};
    args[i] = (HirOperand){.place = i, .mode = HIR_BORROW, .ast = i == 0 ? mem->u.member.left->id : 0};
    cargs[i] = (MsCallArg){.source = MS_ARG_WRITTEN, .flags = i > 0 ? fp[i - 1].flags : 0};
  }
  locals[nargs] = (HirLocalInfo){.ty = ms_ty_result(&cx->program->types, fn_ms)};
  places[nargs] = (HirPlace){.root = nargs, .ty = locals[nargs].ty};
  *fake_hfn = (HirFunc){.locals = {.ptr = locals, .len = nargs + 1u},
                        .places = {.ptr = places, .len = nargs + 1u},
                        .nparams = nargs};
  *fake_expr = (MsExpr){.kind = MS_E_CALL, .u.call.callee = (MsExpr *)(uintptr_t)mem};
  *fake_call = (MsCall){.callee = *ref, .callee_ty = fn_ms, .arg_count = nargs, .args = cargs};
  *fake_term = (HirTerm){.kind = HT_CALL, .expr = fake_expr, .dst = nargs, .args = args, .nargs = nargs};
  return true;
}

MirValue hl_emit_bound_native(HirLowerCtx *hl, const HirRvalue *rv, const MsRef *ref, MirTy dst_ty, MirBuilder *b,
                              MirValue cap0, const MirValue *pvals) {
  HirLocalInfo locals[17];
  HirPlace places[17];
  HirOperand args[16];
  MsCallArg cargs[16];
  HirFunc fake_hfn;
  MsExpr fake_expr;
  MsCall fake_call;
  HirTerm fake_term;
  (void)hl_bound_native_frame(hl->cx, hl->facts, hl->subst, rv, ref, dst_ty, locals, places, args, cargs, &fake_hfn,
                              &fake_expr, &fake_call, &fake_term);
  const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
  const uint32_t nargs = d->nargs + 1u;
  MirValue slots[17];
  MirVar vars[17];
  MirTy local_tys[17];
  uint8_t borrowed[17] = {0};
  for (uint32_t i = 0; i <= nargs; i++) {
    slots[i] = MIR_NONE;
    vars[i] = MIR_NONE;
    local_tys[i] = i == 0 ? mir_b_ty(b, cap0) : (i < nargs ? d->args[i - 1] : d->elem);
    if (local_tys[i] == MIR_VOID) continue;
    vars[i] = mir_b_declare_var(b, local_tys[i], MM_BORROW);
    if (i == 0) {
      mir_b_def_var(b, vars[0], cap0);
      borrowed[0] = 1;
    } else if (i < nargs) {
      MirValue pv = pvals[i];
      const MirTy want = hl_local_mty(hl->cx, hl->subst, &locals[i], local_tys[0]);
      const MirTy pty = mir_b_ty(b, pv);
      const MirTyData *pd = pty != MIR_NONE ? mir_ty_data(hl->cx->module, pty) : NULL;
      if (want != MIR_NONE && pty != want && pd != NULL && pd->is_opt && pd->elem == want &&
          mir_ty_data(hl->cx->module, want)->is_opt) {
        const LowerPick pk = lower_pick_begin(b, mir_b_opt_is_some(b, pv), want, MM_BORROW);
        lower_pick_else(b, &pk, mir_b_opt_get(b, pv, want));
        pv = lower_pick_end(b, &pk, mir_b_opt_none(b, want));
        local_tys[i] = want;
        vars[i] = mir_b_declare_var(b, want, MM_BORROW);
      }
      mir_b_def_var(b, vars[i], pv);
      borrowed[i] = 1;
    }
  }
  HirLowerCtx mini = {.cx = hl->cx,
                      .facts = hl->facts,
                      .subst = hl->subst,
                      .hfn = &fake_hfn,
                      .b = b,
                      .slots = slots,
                      .vars = vars,
                      .local_tys = local_tys,
                      .borrowed_local = borrowed,
                      .receiver_mty = local_tys[0],
                      .unwind_bb = MIR_NONE};
  hl_emit_native_call(&mini, &fake_term, &fake_call, d->elem);
  return d->elem == MIR_VOID ? MIR_NONE : mir_b_use_var(b, vars[nargs]);
}

