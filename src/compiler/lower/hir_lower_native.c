/* compiler/lower/hir_lower_native.c: native methods, runtime-declared ops, raw buf, and @std/c.ms intrinsics for HIR -> SSA MIR. */
#include "abi/status.h"
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

static HirOperand hl_native_arg_op(const HirTerm *t, const MsCall *call, uint32_t param_idx) {
  const MsNode target = call->args[param_idx].node.node;
  for (uint32_t j = 0; j < t->nargs; j++) {
    if (t->args[j].ast == target) return t->args[j];
  }
  return t->args[param_idx < t->nargs ? param_idx : 0];
}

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

void hl_emit_len_or_empty(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty, bool is_empty) {
  MirValue recv = hl_apply_conv(hl, t->args[0].ast, hl_load_operand(hl, t->args[0], false, NULL), false);
  MirTy rty = mir_b_ty(hl->b, recv);
  const MirTyData *rd0 = mir_ty_data(hl->cx->module, rty);
  if (rd0 != NULL && rd0->kind == MK_REF) {
    rty = rd0->elem;
    recv = mir_b_load(hl->b, recv, rty);
  }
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
  hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, true) : res);
}

typedef enum HlNativeKind {
  HLN_NONE, HLN_LEN, HLN_EMPTY, HLN_CLONE,
  HLN_INT_CONV, HLN_INT_NARROW, HLN_INT_WRAP, HLN_INT_TO_FLOAT, HLN_F32_WIDEN,
  HLN_INT_COMPARE, HLN_INT_ABS, HLN_INT_SIGN, HLN_INT_RADIX, HLN_TO_STRING,
  HLN_FLOAT_NAN, HLN_FLOAT_FINITE, HLN_FLOAT_ABS, HLN_FLOAT_SIGN, HLN_FLOAT_COMPARE, HLN_FLOAT_TRUNC_INT,
  HLN_STR_VIEW_BYTES, HLN_PTR_READ, HLN_PTR_WRITE, HLN_PTR_IDENTITY, HLN_PTR_ADDR, HLN_PTR_EQ,
  HLN_RT_DECLARED, HLN_SIMD_METHOD, HLN_SIMD_LOAD, HLN_SIMD_STORE, HLN_STR_SCALAR_AT
} HlNativeKind;

static bool is_int_conv_name(MsSpan nm) {
  static const char *const NAMES[] = {"to_int",    "to_int8",   "to_int16",  "to_int32",  "to_int64",
                                      "to_uint8",  "to_uint16", "to_uint32", "to_uint64"};
  for (size_t i = 0; i < MS_COUNT_OF(NAMES); i++) {
    if (ms_span_is_text(nm, NAMES[i])) return true;
  }
  return false;
}

static MsName hl_rt_native_name(Lower *cx, MirTy rty, MsSpan op) {
  if (rty == MIR_STR) return lower_rt_type_op_name(cx, "msrt_", ms_span_of_text("String"), op);
  const MirTyData *rd = mir_ty_data(cx->module, rty);
  if (rd != NULL && rd->kind == MK_TYPE && cx->module->type_defs.ptr[rd->id].bytes) {
    return lower_rt_type_op_name(cx, "msrt_", ms_span_of_text("Bytes"), op);
  }
  if (rd != NULL && rd->kind == MK_OBJ && rd->obj_class == MIR_OBJ_VALUE) {
    return lower_rt_type_op_name(cx, "msrt_", ms_names_span(&cx->module->names, rd->name), op);
  }
  return MS_NAME_EMPTY;
}

static bool hl_rt_arg_ok(const MirModule *m, MirTy ty) {
  if (ty == MIR_NONE || ty == MIR_VOID) return false;
  const MirTyData *d = mir_ty_data(m, ty);
  if (d != NULL && d->kind == MK_REF) { ty = d->elem; d = mir_ty_data(m, ty); }
  if (ty == MIR_STR || ty == MIR_PTR || mir_is_scalar(m, ty)) return true;
  if (d != NULL && d->kind == MK_OBJ && d->obj_class == MIR_OBJ_VALUE) return true;
  return d != NULL && d->kind == MK_TYPE && m->type_defs.ptr[d->id].bytes;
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

static bool hl_is_known_str_rt(MsSpan nm) {
  static const char *const OPS[] = {
      "starts_with", "ends_with", "contains",   "equals",        "compare",     "slice",
      "split",       "split_at",  "split_first","replace",       "repeat",      "parse_int",
      "parse_float", "trim",      "trim_start", "trim_end",      "trim_by",     "scalar_at",
      "scalar_length", "scalar_text", "index_of", "last_index_of", "to_lowercase", "to_uppercase",
      "upper",       "lower",     "quote",      "between",       "to_bytes",    "view_bytes",
      "is_ascii",    "lines",     "fields",     "chars",         "concat",      "count"};
  for (size_t i = 0; i < MS_COUNT_OF(OPS); i++) {
    if (ms_span_is_text(nm, OPS[i])) return true;
  }
  return false;
}

static bool hl_rt_declared_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                                     MirTy recv_mty, const HirTerm *t, const MsCall *call, MirTy rty, MirTy dst_ty,
                                     MsSpan nm) {
  if (t->nargs > 6) return false;
  if (ms_own_declared_view_result(cx->program, &call->callee) && dst_ty != MIR_STR &&
      !mir_ty_is_list(cx->module, dst_ty, NULL)) {
    return false;
  }
  const MsName rt_name = hl_rt_native_name(cx, rty, nm);
  if (rt_name == MS_NAME_EMPTY) return false;
  const MsSpan span = ms_names_span(&cx->module->names, rt_name);
  const MsSymbol *sym = lower_find_std_fn(cx, span, true);
  if (sym != NULL) {
    if (sym->decl == NULL || sym->decl->kind != MS_D_FN || sym->decl->u.fn.type_params.len != 0) return false;
    MsTyTable *types = &cx->program->types;
    if (ms_ty_param_count(types, sym->ty) != t->nargs) return false;
    const MsTyParam *params = ms_ty_params(types, sym->ty);
    for (uint32_t i = 0; i < t->nargs; i++) {
      if ((params[i].flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) != 0) return false;
      if (ms_ty_variable(types, params[i].ty) != NULL) return false;
    }
  } else if (!(rty == MIR_STR && hl_is_known_str_rt(nm))) {
    return false;
  }
  for (uint32_t i = 0; i < t->nargs; i++) {
    if (!hl_rt_arg_ok(cx->module, hl_post_conv_mty(cx, facts, subst, hfn, t->args[i], recv_mty))) return false;
  }
  const MirTyData *dd = mir_ty_data(cx->module, dst_ty);
  if (dd != NULL && dd->is_opt) return dd->elem != MIR_PTR;
  if (lower_result_def(cx->module, dst_ty, NULL)) return false;
  return dst_ty == MIR_VOID || dst_ty == MIR_STR || mir_is_scalar(cx->module, dst_ty) ||
         (dd != NULL && (dd->kind == MK_TYPE || dd->kind == MK_OBJ));
}

static HlNativeKind classify_native_call(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                                         MirTy recv_mty, const HirTerm *t, const MsCall *call) {
  if (t->expr == NULL || t->expr->kind != MS_E_CALL || t->expr->u.call.callee == NULL ||
      t->expr->u.call.callee->kind != MS_E_MEMBER || t->nargs < 1) {
    return HLN_NONE;
  }
  MirTy rty = hl_post_conv_mty(cx, facts, subst, hfn, t->args[0], recv_mty);
  if (rty == MIR_NONE) return HLN_NONE;
  const MirTyData *rd0 = mir_ty_data(cx->module, rty);
  if (rd0 != NULL && rd0->kind == MK_REF) rty = rd0->elem;
  const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
  if (dst_ty == MIR_NONE) return HLN_NONE;
  const MsSpan nm = ms_names_span(cx->program->names, t->expr->u.call.callee->u.member.name);
  if (t->nargs == 1 && ms_span_is_text(nm, "clone") && dst_ty == rty) return HLN_CLONE;
  if (t->nargs == 1 && ms_span_is_text(nm, "to_string") && dst_ty == MIR_STR &&
      (rty == MIR_STR || rty == MIR_BOOL || hl_ty_is_float(rty) || hl_ty_is_int_or_bool(cx->module, rty))) {
    return HLN_TO_STRING;
  }
  if (hl_ty_is_int_or_bool(cx->module, rty) && rty != MIR_BOOL) {
    if (t->nargs == 2 && ms_span_is_text(nm, "compare") && dst_ty == MIR_INT &&
        hl_place_mty(cx, subst, hfn, t->args[1].place, recv_mty) == rty) {
      return HLN_INT_COMPARE;
    }
    if (t->nargs == 1 && ms_span_is_text(nm, "abs") && dst_ty == rty && rty == MIR_INT) return HLN_INT_ABS;
    if (t->nargs == 1 && ms_span_is_text(nm, "sign") && rty != MIR_UINT64 &&
        hl_ty_is_int_or_bool(cx->module, dst_ty) && dst_ty != MIR_BOOL) {
      return HLN_INT_SIGN;
    }
    if (t->nargs == 1 && dst_ty == MIR_STR && (ms_span_is_text(nm, "to_hex") || ms_span_is_text(nm, "to_binary"))) {
      return HLN_INT_RADIX;
    }
    if (t->nargs == 1 && (ms_span_is_text(nm, "to_float") || ms_span_is_text(nm, "to_float32")) &&
        hl_ty_is_float(dst_ty)) {
      return HLN_INT_TO_FLOAT;
    }
    if (t->nargs == 1 && hl_ty_is_int_or_bool(cx->module, dst_ty) && dst_ty != MIR_BOOL &&
        ms_span_ends_with_text(nm, "_wrapping")) {
      return HLN_INT_WRAP;
    }
    if (t->nargs == 1 && is_int_conv_name(nm)) {
      const MirTyData *dd = mir_ty_data(cx->module, dst_ty);
      if (dd != NULL && dd->is_opt && hl_ty_is_int_or_bool(cx->module, dd->elem) && dd->elem != MIR_BOOL) {
        return HLN_INT_NARROW;
      }
      if (dd != NULL && !dd->is_opt && hl_ty_is_int_or_bool(cx->module, dst_ty) && dst_ty != MIR_BOOL) {
        return HLN_INT_CONV;
      }
    }
  }
  if (hl_ty_is_float(rty)) {
    if (t->nargs == 1 && rty == MIR_FLOAT32 && dst_ty == MIR_FLOAT &&
        (ms_span_is_text(nm, "to_float") || ms_span_is_text(nm, "to_float64"))) {
      return HLN_F32_WIDEN;
    }
    if (t->nargs == 1 && ms_span_is_text(nm, "is_nan") && dst_ty == MIR_BOOL) return HLN_FLOAT_NAN;
    if (t->nargs == 1 && ms_span_is_text(nm, "is_finite") && dst_ty == MIR_BOOL) return HLN_FLOAT_FINITE;
    if (t->nargs == 1 && ms_span_is_text(nm, "abs") && dst_ty == rty) return HLN_FLOAT_ABS;
    if (t->nargs == 1 && ms_span_is_text(nm, "sign") && dst_ty == rty) return HLN_FLOAT_SIGN;
    const MirTyData *dd = mir_ty_data(cx->module, dst_ty);
    if (t->nargs == 1 && ms_span_is_text(nm, "truncate_to_int") && dd != NULL && dd->is_opt && dd->elem == MIR_INT) {
      return HLN_FLOAT_TRUNC_INT;
    }
    if (t->nargs == 2 && ms_span_is_text(nm, "compare") && dst_ty == MIR_INT &&
        hl_place_mty(cx, subst, hfn, t->args[1].place, recv_mty) == rty) {
      return HLN_FLOAT_COMPARE;
    }
  }
  if (rty == MIR_PTR) {
    const MirTyData *dd = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    if (t->nargs == 1 && ms_span_is_text(nm, "read") &&
        (mir_is_scalar(cx->module, dst_ty) || dst_ty == MIR_PTR ||
         (dd != NULL && dd->is_opt && dd->elem == MIR_PTR) || mir_is_c_struct(cx->module, dst_ty))) {
      return HLN_PTR_READ;
    }
    if (t->nargs == 2 && ms_span_is_text(nm, "write") && dst_ty == MIR_VOID) {
      const MirTy vty = hl_place_mty(cx, subst, hfn, t->args[1].place, recv_mty);
      const MirTyData *vd = vty != MIR_NONE ? mir_ty_data(cx->module, vty) : NULL;
      if (mir_is_scalar(cx->module, vty) || vty == MIR_PTR ||
          (vd != NULL && vd->is_opt && vd->elem == MIR_PTR) || mir_is_c_struct(cx->module, vty)) {
        return HLN_PTR_WRITE;
      }
    }
    if (t->nargs == 1 && (ms_span_is_text(nm, "as_const") || ms_span_is_text(nm, "to_fn")) && dst_ty == MIR_PTR) {
      return HLN_PTR_IDENTITY;
    }
    if (t->nargs == 1 && ms_span_is_text(nm, "address") && dst_ty == MIR_UINT64) return HLN_PTR_ADDR;
    if (t->nargs == 2 && ms_span_is_text(nm, "equals") && dst_ty == MIR_BOOL &&
        hl_place_mty(cx, subst, hfn, t->args[1].place, recv_mty) == MIR_PTR) {
      return HLN_PTR_EQ;
    }
  }
  if (rty == MIR_STR && ms_span_is_text(nm, "scalar_at") && dst_ty == MIR_INT && (t->nargs == 2 || t->nargs == 3)) {
    return HLN_STR_SCALAR_AT;
  }
  if (rty == MIR_STR && t->nargs == 1 && ms_span_is_text(nm, "view_bytes")) {
    const MirTyData *dd = mir_ty_data(cx->module, dst_ty);
    if (dd != NULL && dd->kind == MK_TYPE && cx->module->type_defs.ptr[dd->id].bytes) return HLN_STR_VIEW_BYTES;
  }
  const MirTyData *rd1 = mir_ty_data(cx->module, rty);
  if (rd1 != NULL && rd1->kind == MK_VEC && hl_simd_method_supported(nm, t->nargs)) return HLN_SIMD_METHOD;
  const bool is_seq = (rd1 != NULL && rd1->kind == MK_TYPE && cx->module->type_defs.ptr[rd1->id].bytes) ||
                      mir_ty_is_list(cx->module, rty, NULL);
  if (is_seq && t->nargs == 2 && ms_span_is_text(nm, "load") && mir_ty_data(cx->module, dst_ty)->kind == MK_VEC) return HLN_SIMD_LOAD;
  if (is_seq && t->nargs == 3 && ms_span_is_text(nm, "store") && dst_ty == MIR_VOID &&
      mir_ty_data(cx->module, hl_place_mty(cx, subst, hfn, t->args[2].place, recv_mty))->kind == MK_VEC) return HLN_SIMD_STORE;
  if (t->nargs == 1 && (rty == MIR_STR || is_seq)) {
    if (ms_span_is_text(nm, "length")) return HLN_LEN;
    if (ms_span_is_text(nm, "is_empty")) return HLN_EMPTY;
  }
  if (hl_rt_declared_supported(cx, facts, subst, hfn, recv_mty, t, call, rty, dst_ty, nm)) return HLN_RT_DECLARED;
  return HLN_NONE;
}

bool hl_native_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                         MirTy recv_mty, const HirTerm *t, const MsCall *call) {
  const HlNativeKind nk = classify_native_call(cx, facts, subst, hfn, recv_mty, t, call);
  return nk != HLN_NONE && (call->arg_count == t->nargs || nk == HLN_STR_SCALAR_AT);
}

void hl_emit_native_call(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty) {
  const HlNativeKind nk = classify_native_call(hl->cx, hl->facts, hl->subst, hl->hfn, hl->receiver_mty, t, call);
  if (nk == HLN_LEN || nk == HLN_EMPTY) {
    hl_emit_len_or_empty(hl, t, dst_ty, nk == HLN_EMPTY);
    return;
  }
  MirValue recv = hl_apply_conv(hl, t->args[0].ast, hl_load_operand(hl, t->args[0], false, NULL), false);
  MirTy rty = mir_b_ty(hl->b, recv);
  const MirTyData *rd0 = mir_ty_data(hl->cx->module, rty);
  if (rd0 != NULL && rd0->kind == MK_REF) {
    rty = rd0->elem;
    recv = mir_b_load(hl->b, recv, rty);
  }
  const MirTy ret_ty = lower_type(hl->cx, hl->subst, ms_facts_type(hl->facts, t->ast));
  MirValue res = MIR_NONE;
  if (nk == HLN_CLONE) {
    res = mir_needs_drop(hl->cx->module, rty) ? mir_b_clone(hl->b, recv, rty) : recv;
  } else if (nk == HLN_TO_STRING) {
    if (rty == MIR_STR) {
      res = mir_b_clone(hl->b, recv, MIR_STR);
    } else {
      const char *rt = rty == MIR_BOOL ? "msrt_bool_to_string"
                       : rty == MIR_FLOAT ? "msrt_float_to_string"
                       : rty == MIR_FLOAT32 ? "msrt_float32_to_string"
                       : rty == MIR_UINT64 ? "msrt_uint_to_string" : "msrt_int_to_string";
      const MirTy pty = (rty == MIR_BOOL || rty == MIR_FLOAT || rty == MIR_FLOAT32 || rty == MIR_UINT64) ? rty : MIR_INT;
      const MirValue arg = rty == pty ? recv : mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), pty);
      const MirParam p = {pty, (uint8_t)MM_BORROW};
      res = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, rt, &p, 1, MIR_STR, false), &arg, 1);
    }
  } else if (nk == HLN_INT_CONV || nk == HLN_F32_WIDEN) {
    res = rty == ret_ty ? recv : mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), ret_ty);
  } else if (nk == HLN_INT_NARROW) {
    res = mir_b_emit1(hl->b, MOP_Cast, recv, mir_imm_cast(MCA_NARROW_OPT, 0), ret_ty);
  } else if (nk == HLN_INT_WRAP) {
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
    res = w;
  } else if (nk == HLN_INT_TO_FLOAT) {
    res = mir_b_emit1(hl->b, MOP_Cast, recv, mir_imm_cast(rty == MIR_UINT64 ? MCA_U2F : MCA_I2F, 0), ret_ty);
  } else if (nk == HLN_INT_COMPARE) {
    const MirValue arg = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], false, NULL), false);
    const bool uns = hl_ty_is_unsigned(hl->cx->module, rty);
    res = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_ICmp, recv, arg, mir_imm_cc(uns ? MCC_UGT : MCC_GT), MIR_BOOL),
                       mir_b_emit2(hl->b, MOP_ICmp, recv, arg, mir_imm_cc(uns ? MCC_ULT : MCC_LT), MIR_BOOL));
  } else if (nk == HLN_INT_ABS) {
    const MirValue z = mir_b_iconst(hl->b, 0);
    res = mir_b_select(hl->b, mir_b_icmp(hl->b, MCC_LT, recv, z),
                       mir_b_emit2(hl->b, MOP_ISubChk, z, recv, mir_imm_none(), MIR_INT), recv);
  } else if (nk == HLN_INT_SIGN) {
    const MirValue z = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), rty);
    const bool uns = hl_ty_is_unsigned(hl->cx->module, rty);
    const MirValue ord = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_ICmp, recv, z, mir_imm_cc(uns ? MCC_UGT : MCC_GT), MIR_BOOL),
                                      mir_b_emit2(hl->b, MOP_ICmp, recv, z, mir_imm_cc(uns ? MCC_ULT : MCC_LT), MIR_BOOL));
    res = ret_ty == MIR_INT ? ord : mir_b_emit1(hl->b, MOP_Conv, ord, mir_imm_none(), ret_ty);
  } else if (nk == HLN_INT_RADIX) {
    const MsSpan nm = ms_names_span(hl->cx->program->names, t->expr->u.call.callee->u.member.name);
    const int64_t radix = ms_span_is_text(nm, "to_hex") ? 16 : 2;
    const MirTy ity = rty == MIR_UINT64 ? MIR_UINT64 : MIR_INT;
    const MirValue val = rty == ity ? recv : mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), ity);
    const MirValue slot = mir_b_slot(hl->b, MIR_STR);
    const MirParam p[3] = {{ity, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue a[3] = {val, mir_b_iconst(hl->b, radix), slot};
    (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, ity == MIR_UINT64 ? "msrt_uint_to_string_radix" : "msrt_int_to_string_radix",
                                               p, 3, MIR_UINT8, false),
                        a, 3);
    res = mir_b_take(hl->b, slot, MIR_STR);
  } else if (nk == HLN_FLOAT_NAN) {
    res = mir_b_emit2(hl->b, MOP_FCmp, recv, recv, mir_imm_cc(MCC_NE), MIR_BOOL);
  } else if (nk == HLN_FLOAT_FINITE) {
    const MirValue diff = mir_b_emit2(hl->b, MOP_FBin, recv, recv, mir_imm_kind(MFB_SUB), rty);
    res = mir_b_emit2(hl->b, MOP_FCmp, diff, hl_float_const(hl->b, 0.0, rty), mir_imm_cc(MCC_EQ), MIR_BOOL);
  } else if (nk == HLN_FLOAT_ABS) {
    res = mir_b_emit1(hl->b, MOP_FUn, recv, mir_imm_kind(MFU_ABS), rty);
  } else if (nk == HLN_FLOAT_SIGN) {
    const MirValue z = hl_float_const(hl->b, 0.0, rty);
    res = mir_b_select(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, z, mir_imm_cc(MCC_GT), MIR_BOOL),
                       hl_float_const(hl->b, 1.0, rty),
                       mir_b_select(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, z, mir_imm_cc(MCC_LT), MIR_BOOL),
                                    hl_float_const(hl->b, -1.0, rty), recv));
  } else if (nk == HLN_FLOAT_COMPARE) {
    const MirValue arg = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], false, NULL), false);
    const MirValue a = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, arg, mir_imm_cc(MCC_GT), MIR_BOOL),
                                    mir_b_emit2(hl->b, MOP_FCmp, recv, arg, mir_imm_cc(MCC_LT), MIR_BOOL));
    const MirValue b = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, recv, mir_imm_cc(MCC_NE), MIR_BOOL),
                                    mir_b_emit2(hl->b, MOP_FCmp, arg, arg, mir_imm_cc(MCC_NE), MIR_BOOL));
    res = mir_b_binop(hl->b, MOP_IAdd, a, b);
  } else if (nk == HLN_FLOAT_TRUNC_INT) {
    res = mir_b_emit1(hl->b, MOP_Cast, recv, mir_imm_cast(MCA_F2I_OPT, 0), ret_ty);
  } else if (nk == HLN_STR_VIEW_BYTES) {
    const MirValue str_slot = mir_b_slot(hl->b, MIR_STR);
    mir_b_store(hl->b, str_slot, recv);
    const MirValue slot = mir_b_slot(hl->b, ret_ty);
    static const MirParam p[] = {{MIR_PTR, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue a[2] = {str_slot, slot};
    (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_view_bytes", p, 2, MIR_VOID, false), a, 2);
    res = mir_b_load(hl->b, slot, ret_ty);
  } else if (nk == HLN_PTR_READ) {
    const MirValue p = rty == MIR_PTR ? recv : mir_b_opt_get(hl->b, recv, MIR_PTR);
    if (mir_ty_data(hl->cx->module, dst_ty)->kind == MK_REF) {
      res = mir_b_emit1(hl->b, MOP_Conv, p, mir_imm_none(), dst_ty);
    } else if (mir_is_c_struct(hl->cx->module, ret_ty)) {
      res = hl_c_load_val(hl, p, ret_ty);
    } else {
      res = mir_b_load(hl->b, p, ret_ty);
    }
  } else if (nk == HLN_PTR_WRITE) {
    const MirValue p = rty == MIR_PTR ? recv : mir_b_opt_get(hl->b, recv, MIR_PTR);
    const MirValue v = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], true, NULL), true);
    if (mir_is_c_struct(hl->cx->module, mir_b_ty(hl->b, v))) hl_c_store_val(hl, p, v, mir_b_ty(hl->b, v));
    else mir_b_store(hl->b, p, v);
    return;
  } else if (nk == HLN_PTR_IDENTITY) {
    res = recv;
  } else if (nk == HLN_PTR_ADDR) {
    res = mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), MIR_UINT64);
  } else if (nk == HLN_PTR_EQ) {
    const MirValue arg = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], false, NULL), false);
    res = mir_b_icmp(hl->b, MCC_EQ, recv, arg);
  } else if (nk == HLN_RT_DECLARED) {
    const MsSpan nm = ms_names_span(hl->cx->program->names, t->expr->u.call.callee->u.member.name);
    const MsName rt_name = hl_rt_native_name(hl->cx, rty, nm);
    MirValue vals[9];
    MirTy tys[9];
    vals[0] = recv;
    tys[0] = rty;
    for (uint32_t i = 1; i < t->nargs; i++) {
      const HirOperand op = hl_native_arg_op(t, call, i);
      vals[i] = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, NULL), false);
      tys[i] = mir_b_ty(hl->b, vals[i]);
      const MirTyData *ad = mir_ty_data(hl->cx->module, tys[i]);
      if (ad != NULL && ad->kind == MK_REF) {
        vals[i] = mir_b_load(hl->b, vals[i], ad->elem);
        tys[i] = ad->elem;
      }
    }
    const MirTyData *rd = mir_ty_data(hl->cx->module, ret_ty);
    if (rd != NULL && rd->is_opt && !mir_is_scalar(hl->cx->module, rd->elem)) {
      const MirValue slot = mir_b_slot(hl->b, rd->elem);
      vals[t->nargs] = slot;
      tys[t->nargs] = MIR_PTR;
      const MsSpan rt_span = ms_names_span(&hl->cx->module->names, rt_name);
      const uint32_t ext = mir_extern_get(hl->cx->module, rt_span, tys, t->nargs + 1, MIR_UINT8, false, fn_native_role(rt_span));
      const MirValue st = mir_b_call_rt(hl->b, ext, vals, t->nargs + 1);
      const MirValue ok = mir_b_icmp(hl->b, MCC_NE, st, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT8));
      LowerPick pick = lower_pick_begin(hl->b, ok, ret_ty, MM_MOVE);
      const MirValue val = mir_b_load_or_take(hl->b, slot, rd->elem, mir_needs_drop(hl->cx->module, rd->elem));
      lower_pick_else(hl->b, &pick, mir_b_opt_some(hl->b, val, ret_ty));
      res = lower_pick_end(hl->b, &pick, mir_b_opt_none(hl->b, ret_ty));
    } else {
      const bool declared_view = ms_own_declared_view_result(hl->cx->program, &call->callee);
      const bool views = declared_view && ret_ty == MIR_STR;
      const bool view_list = declared_view && mir_ty_is_list(hl->cx->module, ret_ty, NULL);
      uint32_t ext = MIR_NONE;
      const MsSpan rt_span0 = ms_names_span(&hl->cx->module->names, rt_name);
      if (views || view_list) {
        MirParam *mp = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirParam, t->nargs);
        for (uint32_t i = 0; i < t->nargs; i++) mp[i] = (MirParam){tys[i], (uint8_t)MM_BORROW};
        ext = mir_extern_intern(hl->cx->module,
                                &(const MirExtern){.name = mir_name(hl->cx->module, rt_span0),
                                                   .params = mp,
                                                   .nparams = t->nargs,
                                                   .ret = ret_ty,
                                                   .fresh = false,
                                                   .views = true,
                                                   .role = (uint8_t)MR_VIEW_RESULT});
      } else {
        const MsName twin = lower_fmt_name(hl->cx, "%.*s_take", (int)rt_span0.len, (const char *)rt_span0.ptr);
        const MsSpan rt_span = ms_names_span(&hl->cx->module->names, rt_name);
        const MsSymbol *decl = lower_find_std_fn(hl->cx, rt_span, true);
        const bool changes = decl != NULL && ms_ty_param_count(&hl->cx->program->types, decl->ty) > 0 &&
                             (ms_ty_params(&hl->cx->program->types, decl->ty)[0].flags & MS_PARAM_VAR) != 0;
        const bool takes_dying = !changes && lower_find_std_fn(hl->cx, ms_names_span(&hl->cx->module->names, twin), true) != NULL;
        ext = mir_extern_get(hl->cx->module, rt_span, tys, t->nargs, ret_ty, false,
                             takes_dying ? MR_TAKES_DYING : fn_native_role(rt_span));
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
  } else if (nk == HLN_SIMD_METHOD) {
    MirValue sa[4];
    for (uint32_t i = 0; i < t->nargs; i++) {
      const HirOperand op = hl_native_arg_op(t, call, i);
      sa[i] = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, NULL), false);
    }
    const MsMethodEntry *me = ms_check_method_at(hl->cx->program, call->callee.decl.module, call->callee.decl.node);
    (void)hl_emit_simd_method(hl, ms_names_span(hl->cx->program->names, me->source->func.name), sa, t->nargs, &res);
  } else if (nk == HLN_SIMD_LOAD) {
    const HirOperand op1 = hl_native_arg_op(t, call, 1);
    res = hl_emit_simd_load(hl, recv, hl_apply_conv(hl, op1.ast, hl_load_operand(hl, op1, false, NULL), false), ret_ty);
  } else if (nk == HLN_SIMD_STORE) {
    const HirOperand op1 = hl_native_arg_op(t, call, 1), op2 = hl_native_arg_op(t, call, 2);
    hl_emit_simd_store(hl, recv, hl_apply_conv(hl, op1.ast, hl_load_operand(hl, op1, false, NULL), false),
                       hl_apply_conv(hl, op2.ast, hl_load_operand(hl, op2, false, NULL), false));
  } else if (nk == HLN_STR_SCALAR_AT) {
    const HirOperand op1 = hl_native_arg_op(t, call, 1);
    const MirValue off = hl_as_int(hl, hl_apply_conv(hl, op1.ast, hl_load_operand(hl, op1, false, NULL), false));
    const MirTy opt_int = mir_ty_opt(hl->cx->module, MIR_INT);
    MirValue defv = mir_b_opt_none(hl->b, opt_int);
    if (t->nargs == 3) {
      const HirOperand op2 = hl_native_arg_op(t, call, 2);
      const MirValue opt = hl_apply_conv(hl, op2.ast, hl_load_operand(hl, op2, false, NULL), false);
      if (mir_b_ty(hl->b, opt) == MIR_INT) defv = mir_b_opt_some(hl->b, opt, opt_int);
      else if (mir_b_ty(hl->b, opt) == opt_int) defv = opt;
    }
    const MirTy pt[3] = {MIR_STR, MIR_INT, opt_int};
    const MirValue pa[3] = {recv, off, defv};
    res = mir_b_call_rt(hl->b, mir_extern_get(hl->cx->module, ms_span_of_text("msrt_string_scalar_at"), pt, 3, MIR_INT, false, MR_NONE), pa, 3);
    hl_emit_unwind_check(hl);
  }
  if (ret_ty != MIR_VOID && dst_ty != MIR_VOID) {
    const bool is_view = nk == HLN_STR_VIEW_BYTES;
    hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, !is_view) : res);
    if (is_view && t->dst < hl->hfn->places.len && hl->hfn->places.ptr[t->dst].proj_len == 0 &&
        hl->borrowed_local != NULL) {
      hl->borrowed_local[hl->hfn->places.ptr[t->dst].root] = 1;
    }
  }
}

bool hl_is_raw_buf_fn(const Lower *cx, MsSymbolId sym) {
  if (sym == 0) return false;
  const MsSpan mod = ms_names_span(cx->program->names, cx->program->modules.ptr[cx->program->symbols.ptr[sym].module].id);
  return ms_span_is_text(mod, "@std/internal/runtime/buf.ms");
}

bool hl_raw_buf_supported(Lower *cx, const MsCall *call, MsSymbolId sym, uint32_t nargs) {
  if (call->type_arg_count != 1) return false;
  const MsSpan nm = ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name);
  return (ms_span_is_text(nm, "buf_elem_size") && nargs == 0) ||
         ((ms_span_is_text(nm, "buf_slot_at") || ms_span_is_text(nm, "buf_view_at")) && nargs == 3) ||
         ((ms_span_is_text(nm, "buf_take_slot") || ms_span_is_text(nm, "buf_slot_hash") ||
           ms_span_is_text(nm, "buf_clone_val")) &&
          nargs == 1) ||
         (ms_span_is_text(nm, "buf_put_slot") && nargs == 2);
}

static MirValue hl_buf_checked_slot(HirLowerCtx *hl, MirValue ptr, MirValue len, MirValue idx, MirTy elem) {
  const MirValue iv = hl_as_int(hl, idx), lv = hl_as_int(hl, len);
  const MirValue checked = mir_b_emit2(hl->b, MOP_BoundsChk, iv, lv, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, checked);
  const MirValue base = mir_b_ty(hl->b, ptr) == MIR_PTR ? ptr : mir_b_opt_get(hl->b, ptr, MIR_PTR);
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const int64_t stride = (int64_t)mir_type_mem(&l, elem).size;
  mir_layouts_free(&l);
  return mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, checked, mir_b_iconst(hl->b, stride)),
                     mir_imm_none(), MIR_PTR);
}

void hl_emit_raw_buf(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty) {
  const MsSpan nm = ms_names_span(hl->cx->program->names, hl->cx->program->symbols.ptr[sym].name);
  const MirTy elem = lower_type(hl->cx, hl->subst, call->type_args[0]);
  const bool put = ms_span_is_text(nm, "buf_put_slot");
  MirValue a[4] = {MIR_NONE, MIR_NONE, MIR_NONE, MIR_NONE};
  for (uint32_t i = 0; i < call->arg_count && i < 4; i++) {
    const HirOperand op = hl_native_arg_op(t, call, i);
    const bool owned = put && i == 1;
    a[i] = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, owned, NULL), owned);
  }
  MirValue res = MIR_NONE;
  if (ms_span_is_text(nm, "buf_elem_size")) {
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const int64_t bytes = (int64_t)mir_type_mem(&l, elem).size;
    mir_layouts_free(&l);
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
  if (dst_ty != MIR_VOID && res != MIR_NONE) {
    hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, true) : res);
  }
}

bool hl_is_c_fn(const Lower *cx, MsSymbolId sym) {
  if (sym == 0) return false;
  const MsSpan mod = ms_names_span(cx->program->names, cx->program->modules.ptr[cx->program->symbols.ptr[sym].module].id);
  return ms_span_is_text(mod, "@std/c.ms");
}

bool hl_c_fn_supported(Lower *cx, const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, const HirTerm *t,
                       const MsCall *call, MsSymbolId sym) {
  const MsSpan nm = ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name);
  if ((ms_span_is_text(nm, "c_size") || ms_span_is_text(nm, "c_align")) && call->type_arg_count >= 1 && t->nargs == 0) {
    const MirTy elem = lower_type(cx, subst, call->type_args[0]);
    if (elem == MIR_NONE) return false;
    MirLayouts l;
    mir_layouts_init(&l, cx->module);
    const uint32_t sz = mir_type_mem(&l, elem).size;
    mir_layouts_free(&l);
    return sz > 0;
  }
  if ((ms_span_is_text(nm, "bytes_ptr") || ms_span_is_text(nm, "list_ptr")) && t->nargs == 1) {
    const MirTy aty = hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty);
    const MirTyData *ad = aty != MIR_NONE ? mir_ty_data(cx->module, aty) : NULL;
    return (ad != NULL && ad->kind == MK_TYPE && cx->module->type_defs.ptr[ad->id].bytes) ||
           mir_ty_is_list(cx->module, aty, NULL);
  }
  if ((ms_span_is_text(nm, "const_ptr_at") || ms_span_is_text(nm, "ptr_at")) && call->type_arg_count >= 1 &&
      t->nargs == 2) {
    return lower_type(cx, subst, call->type_args[0]) != MIR_NONE;
  }
  if ((ms_span_is_text(nm, "const_pointer_to") || ms_span_is_text(nm, "pointer_to")) && t->nargs == 1) {
    const MirTy aty = hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty);
    return aty != MIR_NONE && aty != MIR_VOID;
  }
  if (ms_span_is_text(nm, "c_fn") && t->nargs == 1) {
    return hl_c_callback_supported(cx, &cx->program->modules.ptr[hfn->module].facts, t);
  }
  return false;
}

void hl_emit_c_fn(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty) {
  const MsSpan nm = ms_names_span(hl->cx->program->names, hl->cx->program->symbols.ptr[sym].name);
  MirValue res = MIR_NONE;
  if (ms_span_is_text(nm, "c_size") || ms_span_is_text(nm, "c_align")) {
    const MirTy elem = lower_type(hl->cx, hl->subst, call->type_args[0]);
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const MirMemLayout lo = mir_type_mem(&l, elem);
    mir_layouts_free(&l);
    const int64_t v = (int64_t)(ms_span_is_text(nm, "c_size") ? lo.size : lo.align);
    res = dst_ty == MIR_UINT64 ? mir_b_emit0(hl->b, MOP_Const, mir_imm_int(v), MIR_UINT64) : mir_b_iconst(hl->b, v);
  } else if (ms_span_is_text(nm, "bytes_ptr") || ms_span_is_text(nm, "list_ptr")) {
    const HirOperand op = hl_native_arg_op(t, call, 0);
    const MirValue seq = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, NULL), false);
    const MirTyData *d = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, seq));
    const MirValue buf = mir_b_type_get(hl->b, seq, d->id, 0, hl->cx->module->type_defs.ptr[d->id].fields[0].ty);
    const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
    res = mir_b_type_get(hl->b, buf, bd->id, 0, hl->cx->module->type_defs.ptr[bd->id].fields[0].ty);
    if (mir_b_ty(hl->b, res) != dst_ty && dst_ty == MIR_PTR) res = mir_b_opt_get(hl->b, res, MIR_PTR);
  } else if (ms_span_is_text(nm, "const_ptr_at") || ms_span_is_text(nm, "ptr_at")) {
    const HirOperand op0 = hl_native_arg_op(t, call, 0), op1 = hl_native_arg_op(t, call, 1);
    const MirValue base = hl_apply_conv(hl, op0.ast, hl_load_operand(hl, op0, false, NULL), false);
    const MirValue idx = hl_as_int(hl, hl_apply_conv(hl, op1.ast, hl_load_operand(hl, op1, false, NULL), false));
    const MirTy elem = lower_type(hl->cx, hl->subst, call->type_args[0]);
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const int64_t stride = (int64_t)mir_type_mem(&l, elem).size;
    mir_layouts_free(&l);
    res = mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, idx, mir_b_iconst(hl->b, stride)),
                      mir_imm_none(), MIR_PTR);
  } else if (ms_span_is_text(nm, "pointer_to")) {
    const HirOperand op = hl_native_arg_op(t, call, 0);
    res = hl_var_arg_addr(hl, op.place);
  } else if (ms_span_is_text(nm, "c_fn")) {
    res = hl_emit_c_callback_addr(hl, t);
  } else if (ms_span_is_text(nm, "const_pointer_to")) {
    const HirOperand op = hl_native_arg_op(t, call, 0);
    MirValue v = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, NULL), false);
    const MirTyData *vd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, v));
    if (vd != NULL && vd->is_opt && vd->elem == MIR_PTR) {
      v = mir_b_select(hl->b, mir_b_opt_is_some(hl->b, v), mir_b_opt_get(hl->b, v, MIR_PTR), mir_b_ptr_null(hl->b));
    }
    const MirValue slot = mir_b_slot(hl->b, mir_b_ty(hl->b, v));
    mir_b_store(hl->b, slot, v);
    res = slot;
  }
  if (dst_ty != MIR_VOID && res != MIR_NONE) {
    hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, true) : res);
  }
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

bool hl_collection_ctor_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                                  MirTy recv_mty, const HirTerm *t, const MsCall *call, MirTy dst_ty) {
  (void)facts;
  const MirTyData *d = mir_ty_data(cx->module, dst_ty);
  if (d == NULL || d->kind != MK_TYPE) return false;
  const MsExpr *written = t->expr->u.call.args.len == 1 ? t->expr->u.call.args.ptr[0].value : NULL;
  const bool empty_list = written != NULL && written->kind == MS_E_LIST && written->u.list.len == 0;
  const bool default_only = call->arg_count == 1 && t->nargs == 0 &&
                            (call->args[0].source == MS_ARG_DEFAULT || call->args[0].source == MS_ARG_OMITTED);
  if (mir_ty_is_list(cx->module, dst_ty, NULL)) {
    if (call->arg_count == 0 || default_only) return true;
    if (call->arg_count == 1 && t->nargs == 1) {
      const MirTy aty = hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty);
      if (aty == MIR_UINT64) return true;
      const MirTyData *ad = aty != MIR_NONE ? mir_ty_data(cx->module, aty) : NULL;
      return ad != NULL && ad->is_opt && ad->elem == MIR_UINT64;
    }
    return false;
  }
  if (cx->module->type_defs.ptr[d->id].bytes) {
    if (call->arg_count == 0 && t->nargs == 0) return true;
    if (default_only) return true;
    if (t->nargs == 1) {
      const MirTy aty = hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty);
      if (aty == cx->module->type_defs.ptr[d->id].fields[0].ty) return true;
      if (call->arg_count == 0 && (empty_list || mir_ty_is_list(cx->module, aty, NULL))) return true;
    }
    return false;
  }
  if (mir_ty_is_map_or_set(cx->module, dst_ty)) {
    if ((call->arg_count == 0 || default_only) && (written == NULL || empty_list)) return true;
    if (call->arg_count == 1 && t->nargs == 1 &&
        hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty) == cx->module->type_defs.ptr[d->id].fields[0].ty) {
      return true;
    }
    return false;
  }
  return false;
}

MirValue hl_emit_collection_ctor(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty) {
  MirTy elem = MIR_NONE;
  const MirTyData *dd = mir_ty_data(hl->cx->module, dst_ty);
  if (t->nargs == 1 && dd != NULL && dd->kind == MK_TYPE &&
      hl_place_mty(hl->cx, hl->subst, hl->hfn, t->args[0].place, hl->receiver_mty) ==
          hl->cx->module->type_defs.ptr[dd->id].fields[0].ty) {
    const MirValue f0 = hl_apply_conv(hl, t->args[0].ast, hl_load_operand(hl, t->args[0], true, NULL), true);
    return mir_b_emit(hl->b, MOP_TypeNew, &f0, 1, mir_imm_type(dd->id), dst_ty);
  }
  if (mir_ty_is_list(hl->cx->module, dst_ty, &elem)) {
    if (call->arg_count == 0 || t->nargs == 0) return hl_emit_empty_seq(hl, dst_ty);
    const MirValue opt_cap = hl_apply_conv(hl, t->args[0].ast, hl_load_operand(hl, t->args[0], false, NULL), false);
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
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const uint32_t sz = mir_type_mem(&l, elem).size;
    mir_layouts_free(&l);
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
  if (mir_ty_is_map_or_set(hl->cx->module, dst_ty)) return hl_emit_empty_map(hl, dst_ty);
  const MsExpr *written = t->expr->u.call.args.len == 1 ? t->expr->u.call.args.ptr[0].value : NULL;
  const bool empty_list = written != NULL && written->kind == MS_E_LIST && written->u.list.len == 0;
  if (t->nargs == 1 && !empty_list) {
    const MirValue vals = hl_apply_conv(hl, t->args[0].ast, hl_load_operand(hl, t->args[0], false, NULL), false);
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

static bool hl_local_is_place_ptr(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                                  const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, HirLocal root,
                                  int depth, bool *from_view_call_out) {
  if (from_view_call_out != NULL) *from_view_call_out = false;
  if (depth > 4 || root < hfn->nparams || root >= hfn->locals.len) return false;
  const bool is_place = inst != NULL && inst->target.place;
  if (!is_place && (hfn->locals.ptr[root].flags & HIR_LF_TEMP) == 0) return false;
  uint32_t ndefs = 0;
  bool has_addr_def = false, has_view_call = false;
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= hfn->places.len || hfn->places.ptr[s.dst].root != root) continue;
      if (hfn->places.ptr[s.dst].proj_len != 0) return false;
      ndefs++;
      if (s.rvalue.kind == HRV_CONST_VOID) continue;
      if (s.rvalue.kind == HRV_REF) { has_addr_def = true; continue; }
      if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < hfn->places.len) {
        const HirPlace sp = hfn->places.ptr[s.rvalue.a.place];
        const MirTy sty = hl_place_mty(cx, subst, hfn, s.rvalue.a.place, recv_mty);
        const bool from_param = sp.root < hfn->nparams && hl_param_by_addr(cx, inst, stub, subst, hfn, recv_mty, sp.root);
        const bool from_ref = (hfn->locals.ptr[sp.root].flags & HIR_LF_BY_REF) != 0;
        bool sub_view = false;
        const bool from_ptr = sp.root != root &&
                              hl_local_is_place_ptr(cx, inst, stub, facts, subst, hfn, recv_mty, sp.root, depth + 1, &sub_view);
        if (sub_view) has_view_call = true;
        if (sty == MIR_PTR || from_param || from_ref || from_ptr) { has_addr_def = true; continue; }
      }
      return false;
    }
    const HirTerm t = bb->term;
    if (t.kind != HT_CALL || t.dst >= hfn->places.len || hfn->places.ptr[t.dst].root != root) continue;
    if (hfn->places.ptr[t.dst].proj_len != 0) return false;
    ndefs++;
    const MsCall *c = ms_facts_call(facts, t.ast);
    if (c == NULL) return false;
    if (c->callee.kind == MS_REF_FUNCTION) {
      const MsSymbolId sym = fn_symbol_at(cx, c->callee.decl);
      if (hl_is_raw_buf_fn(cx, sym) &&
          ms_span_is_text(ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name), "buf_view_at")) {
        has_addr_def = true;
        has_view_call = true;
        continue;
      }
      if (ms_own_declared_view_result(cx->program, &c->callee)) { has_addr_def = true; has_view_call = true; continue; }
      return false;
    }
    if ((c->callee.kind == MS_REF_METHOD || c->callee.kind == MS_REF_OPERATION) &&
        ms_own_declared_view_result(cx->program, &c->callee)) {
      has_addr_def = true;
      has_view_call = true;
      continue;
    }
    return false;
  }
  if (from_view_call_out != NULL) *from_view_call_out = has_view_call;
  return ndefs > 0 && has_addr_def;
}

bool hl_is_place_ptr_temp(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                          const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, HirPlaceId pid) {
  if (pid >= hfn->places.len) return false;
  return hl_local_is_place_ptr(cx, inst, stub, facts, subst, hfn, recv_mty, hfn->places.ptr[pid].root, 0, NULL);
}

HirPlaceId hl_place_ret_src(const HirFunc *hfn, const HirBlockData *bb, HirPlaceId pid, bool *is_null_out) {
  if (is_null_out != NULL) *is_null_out = false;
  for (int hop = 0; hop < 4 && pid < hfn->places.len && hfn->places.ptr[pid].proj_len == 0; hop++) {
    bool found = false;
    for (size_t si = bb->stmts.len; si > 0; si--) {
      const HirStmt s = bb->stmts.ptr[si - 1];
      if (s.kind != HS_ASSIGN || s.dst != pid) continue;
      if (s.rvalue.kind == HRV_CONST_VOID || s.rvalue.kind == HRV_REF) {
        if (is_null_out != NULL) *is_null_out = true;
        return pid;
      }
      if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < hfn->places.len) {
        pid = s.rvalue.a.place;
        found = true;
      }
      break;
    }
    if (!found) break;
  }
  return pid;
}

void hl_resolve_iter_locals(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                            const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, MirTy *local_tys,
                            uint8_t *needs_slot) {
  const bool is_place = inst != NULL && inst->target.place;
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= hfn->places.len) continue;
      if (s.rvalue.kind != HRV_ITER_INIT && s.rvalue.kind != HRV_ITER_NEXT) continue;
      MirTy cur_mty = MIR_NONE, next_mty = MIR_NONE;
      if (!hl_iter_resolve(cx, facts, subst, s.rvalue.expr, s.rvalue.ty, NULL, NULL, &cur_mty, &next_mty)) continue;
      const HirLocal root = hfn->places.ptr[s.dst].root;
      if (s.rvalue.kind == HRV_ITER_INIT) {
        local_tys[root] = cur_mty;
        needs_slot[root] = 1;
      } else {
        local_tys[root] = next_mty;
      }
    }
  }
  if (is_place) {
    uint8_t *ret_flow = ms_alloc_zeroed(hfn->locals.len + 1);
    for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
      const HirTerm t = hfn->blocks.ptr[bi].term;
      if (t.kind == HT_RETURN && t.value.place < hfn->places.len) {
        ret_flow[hfn->places.ptr[t.value.place].root] = 1;
      }
    }
    for (bool changed = true; changed;) {
      changed = false;
      for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
        const HirBlockData *bb = &hfn->blocks.ptr[bi];
        for (size_t si = 0; si < bb->stmts.len; si++) {
          const HirStmt s = bb->stmts.ptr[si];
          if (s.kind == HS_ASSIGN && s.dst < hfn->places.len && s.rvalue.kind == HRV_USE &&
              s.rvalue.a.place < hfn->places.len && ret_flow[hfn->places.ptr[s.dst].root] != 0) {
            const HirLocal sr = hfn->places.ptr[s.rvalue.a.place].root;
            if (sr >= hfn->nparams && ret_flow[sr] == 0) { ret_flow[sr] = 1; changed = true; }
          }
        }
      }
    }
    for (HirLocal root = hfn->nparams; root < hfn->locals.len; root++) {
      bool from_view_call = false;
      if (hl_local_is_place_ptr(cx, inst, stub, facts, subst, hfn, recv_mty, root, 0, &from_view_call) &&
          (from_view_call || ret_flow[root] != 0)) {
        local_tys[root] = MIR_PTR;
      }
    }
    ms_free(ret_flow);
  }
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.rvalue.kind != HRV_USE || s.dst >= hfn->places.len || s.rvalue.a.place >= hfn->places.len) continue;
      const HirPlace dp = hfn->places.ptr[s.dst], sp = hfn->places.ptr[s.rvalue.a.place];
      if (dp.proj_len != 0 || sp.proj_len != 0 || dp.root < hfn->nparams || sp.root < hfn->nparams) continue;
      if ((hfn->locals.ptr[dp.root].flags & HIR_LF_ALIAS) == 0 || (hfn->locals.ptr[sp.root].flags & HIR_LF_TEMP) == 0) continue;
      const MirTy dty = local_tys[dp.root];
      if (dty == MIR_PTR || dty == MIR_VOID ||
          (dty != MIR_NONE && (mir_ty_data(cx->module, dty)->is_opt || mir_ty_data(cx->module, dty)->kind == MK_REF))) continue;
      bool is_view_call = false;
      for (size_t bj = 0; bj < hfn->blocks.len && !is_view_call; bj++) {
        const HirTerm t = hfn->blocks.ptr[bj].term;
        if (t.kind != HT_CALL || t.dst >= hfn->places.len || hfn->places.ptr[t.dst].root != sp.root) continue;
        if (t.expr != NULL && ms_own_call_is_place(cx->program, facts, t.expr) && t.nargs > 0 &&
            t.args[0].place < hfn->places.len && (hfn->locals.ptr[hfn->places.ptr[t.args[0].place].root].flags & HIR_LF_VAR) != 0) {
          is_view_call = true;
        }
      }
      if (is_view_call) {
        local_tys[sp.root] = MIR_PTR;
        local_tys[dp.root] = MIR_PTR;
        needs_slot[sp.root] = 0;
        needs_slot[dp.root] = 0;
      }
    }
  }
}
