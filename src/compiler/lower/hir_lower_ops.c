/* compiler/lower/hir_lower_ops.c: HIR rvalue, conversion, call/method, and match/switch MIR emission. */
#include <stdlib.h>
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

typedef struct HirBinOp {
  MsBinaryOp ms;
  MirOp sop, uop, fop;
  MirFBin fk;
  MirCc cc;
  bool compare;
} HirBinOp;

static const HirBinOp HIR_BIN_OPS[] = {
    {MS_B_ADD, MOP_IAddChk, MOP_UAddChk, MOP_FBin, MFB_ADD, MCC_EQ, false},
    {MS_B_SUB, MOP_ISubChk, MOP_USubChk, MOP_FBin, MFB_SUB, MCC_EQ, false},
    {MS_B_MUL, MOP_IMulChk, MOP_UMulChk, MOP_FBin, MFB_MUL, MCC_EQ, false},
    {MS_B_DIV, MOP_SDivChk, MOP_UDivChk, MOP_FBin, MFB_DIV, MCC_EQ, false},
    {MS_B_REM, MOP_SRemChk, MOP_URemChk, 0, 0, MCC_EQ, false},
    {MS_B_BITAND, MOP_And, MOP_And, 0, 0, MCC_EQ, false},
    {MS_B_BITOR, MOP_Or, MOP_Or, 0, 0, MCC_EQ, false},
    {MS_B_BITXOR, MOP_Xor, MOP_Xor, 0, 0, MCC_EQ, false},
    {MS_B_EQ, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_EQ, true},
    {MS_B_NE, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_NE, true},
    {MS_B_LT, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_LT, true},
    {MS_B_GT, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_GT, true},
    {MS_B_LE, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_LE, true},
    {MS_B_GE, MOP_ICmp, MOP_ICmp, MOP_FCmp, 0, MCC_GE, true},
};

static const HirBinOp *find_hir_binop(MsBinaryOp op) {
  for (size_t i = 0; i < MS_COUNT_OF(HIR_BIN_OPS); i++) {
    if (HIR_BIN_OPS[i].ms == op) return &HIR_BIN_OPS[i];
  }
  return NULL;
}

static const MsExpr *hl_const_expr(Lower *cx, const MsRef *ref) {
  if (ref == NULL || ref->kind != MS_REF_CONSTANT) return NULL;
  const MsSymbolId id = fn_symbol_at(cx, ref->decl);
  const MsDecl *decl = id == 0 ? NULL : cx->program->symbols.ptr[id].decl;
  return decl != NULL && decl->kind == MS_D_CONST ? decl->u.konst.value : NULL;
}

static bool hl_is_null_expr(const MsNames *names, const MsExpr *e) {
  return e != NULL && (e->kind == MS_E_VOID || (e->kind == MS_E_NAME && ms_span_is_text(ms_names_span(names, e->u.sym), "null")));
}

static bool hl_const_literal_supported(Lower *cx, const MsRef *ref, MirTy dst_ty) {
  return hl_literal_expr_supported(cx, ref->decl.module, hl_const_expr(cx, ref), dst_ty);
}

/* Finds a stdlib value-object operator (e.g. msstd_bigint_negate, msstd_decimal_negate) for `ty`. */
static const MsSymbol *hl_value_op_sym(Lower *cx, MirTy ty, const char *word) {
  const MirTyData *d = ty != MIR_NONE ? mir_ty_data(cx->module, ty) : NULL;
  if (d == NULL) return NULL;
  MsName type_name = MS_NAME_EMPTY;
  if (d->kind == MK_OBJ && d->obj_class == MIR_OBJ_VALUE) type_name = d->name;
  else if (d->kind == MK_TYPE && cx->module->type_defs.ptr[d->id].native) type_name = cx->module->type_defs.ptr[d->id].name;
  else return NULL;
  const MsName fnm = lower_rt_type_op_name(cx, "msstd_", ms_names_span(&cx->module->names, type_name), ms_span_of_text(word));
  return lower_find_std_fn(cx, ms_names_span(&cx->module->names, fnm), false);
}

static bool hl_one_conv_supported(Lower *cx, const LowerSubst *subst, const MsConversion *c) {
  if (c->kind == MS_CONV_UINT_INDEX) return true;
  if (c->kind == MS_CONV_OPTIONAL_WRAP) {
    const MsTy payload = ms_ty_arg_count(&cx->program->types, c->to) > 0 ? ms_ty_args(&cx->program->types, c->to)[0] : MS_TY_NONE;
    const MirTy to = lower_type(cx, subst, c->to);
    const MirTy from = lower_type(cx, subst, c->from);
    const MirTy pty = payload != MS_TY_NONE ? lower_type(cx, subst, payload) : MIR_NONE;
    return to != MIR_NONE && from != MIR_NONE && pty == from;
  }
  if (c->kind == MS_CONV_NARROW || c->kind == MS_CONV_DEREF) {
    return lower_type(cx, subst, c->to) != MIR_NONE;
  }
  if (c->kind == MS_CONV_SHARED_BORROW) {
    const MirTy from = lower_type(cx, subst, c->from);
    const MirTy to = lower_type(cx, subst, c->to);
    const MirTyData *sd = from != MIR_NONE ? mir_ty_data(cx->module, from) : NULL;
    return to != MIR_NONE && sd != NULL && sd->kind == MK_TYPE && cx->module->type_defs.ptr[sd->id].nfields >= 1;
  }
  if (c->kind == MS_CONV_INTERFACE_VIEW) {
    const MirTy from = lower_type(cx, subst, c->from);
    const MirTy to = lower_type(cx, subst, c->to);
    return from != MIR_NONE && to != MIR_NONE && lower_vtable(cx, subst, c->from, c->to) != MIR_NONE;
  }
  if (c->kind == MS_CONV_REF) {
    return lower_type(cx, subst, c->to) != MIR_NONE;
  }
  return false;
}

bool hl_conv_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, MsNode node) {
  if (node == 0) return true;
  for (size_t i = 0; i < facts->conversions.len; i++) {
    const MsConversion *c = &facts->conversions.ptr[i];
    if (c->node == node && !hl_one_conv_supported(cx, subst, c)) return false;
  }
  return true;
}

MirValue hl_apply_conv(HirLowerCtx *hl, MsNode node, MirValue val, bool want_owned) {
  if (node == 0) return val;
  for (size_t i = 0; i < hl->facts->conversions.len; i++) {
    const MsConversion *c = &hl->facts->conversions.ptr[i];
    if (c->node != node) continue;
    if (c->kind == MS_CONV_REF) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      const MirTyData *td = mir_ty_data(hl->cx->module, to);
      if (td != NULL && td->kind == MK_REF) continue;
      const MirTy vty = mir_b_ty(hl->b, val);
      const MirTyData *vd = mir_ty_data(hl->cx->module, vty);
      const bool is_bytes = vd != NULL && vd->kind == MK_TYPE && hl->cx->module->type_defs.ptr[vd->id].bytes;
      if (vty == MIR_STR || is_bytes) {
        const MirParam p = {vty, (uint8_t)MM_BORROW};
        const char *rt = vty == MIR_STR ? "msrt_string_borrow" : "msrt_bytes_borrow";
        val = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, rt, &p, 1, vty, true), &val, 1);
      } else if (mir_needs_drop(hl->cx->module, vty)) {
        val = mir_b_clone(hl->b, val, vty);
      }
      continue;
    }
    if (c->kind != MS_CONV_DEREF) {
      const MirTy from = lower_type(hl->cx, hl->subst, c->from);
      if (from != MIR_NONE) val = hl_coerce_ref(hl, val, from, want_owned);
    }
    if (c->kind == MS_CONV_UINT_INDEX) {
      val = mir_b_emit1(hl->b, MOP_Conv, val, mir_imm_none(), MIR_INT);
    } else if (c->kind == MS_CONV_OPTIONAL_WRAP) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      if (mir_b_ty(hl->b, val) != to &&
          !(mir_b_ty(hl->b, val) == MIR_PTR && mir_ty_data(hl->cx->module, to)->elem != MIR_PTR)) {
        val = want_owned ? mir_b_opt_some(hl->b, val, to) : mir_b_opt_view(hl->b, val, to);
      }
    } else if (c->kind == MS_CONV_NARROW) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      if (mir_b_ty(hl->b, val) != to && mir_b_ty(hl->b, val) != MIR_PTR) {
        val = want_owned ? mir_b_opt_unbox(hl->b, val, to) : mir_b_opt_get(hl->b, val, to);
      }
    } else if (c->kind == MS_CONV_DEREF) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      if (mir_ty_data(hl->cx->module, mir_b_ty(hl->b, val))->kind == MK_REF) {
        val = mir_b_load(hl->b, val, to);
        if (want_owned && mir_needs_drop(hl->cx->module, to)) val = mir_b_clone(hl->b, val, to);
      }
    } else if (c->kind == MS_CONV_SHARED_BORROW) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      const MirTyData *sd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, val));
      const MirTy cell_ty = hl->cx->module->type_defs.ptr[sd->id].fields[0].ty;
      MirValue cell = mir_b_type_get(hl->b, val, sd->id, 0, cell_ty);
      if (mir_ty_data(hl->cx->module, cell_ty)->is_opt) cell = mir_b_opt_get(hl->b, cell, MIR_PTR);
      val = mir_b_load(hl->b, cell, to);
      if (want_owned && mir_needs_drop(hl->cx->module, to)) val = mir_b_clone(hl->b, val, to);
    } else if (c->kind == MS_CONV_INTERFACE_VIEW) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      if (mir_b_ty(hl->b, val) != to) {
        const uint32_t vt = lower_vtable(hl->cx, hl->subst, c->from, c->to);
        const MirImm imm = {.tag = MI_VTABLE, .a = vt};
        const MirOp op = (!want_owned && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, val))) ? MOP_IfaceBorrow
                                                                                               : MOP_IfaceNew;
        val = mir_b_emit1(hl->b, op, val, imm, to);
      }
    }
  }
  return val;
}

static bool hl_is_plain_enum(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  if (d == NULL || d->kind != MK_ALT || d->is_opt) return false;
  const MirAltDef *ad = &m->alts.ptr[d->id];
  for (uint32_t i = 0; i < ad->ncases; i++) {
    if (ad->cases[i].nfields != 0) return false;
  }
  return true;
}

bool hl_rvalue_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                         MirTy recv_mty, const HirStmt *s) {
  if (!hl_conv_supported(cx, facts, subst, s->ast)) return false;
  const HirRvalue rv = s->rvalue;
  switch ((HirRvalueKind)rv.kind) {
  case HRV_USE:
    return hl_conv_supported(cx, facts, subst, rv.a.ast);
  case HRV_ADDR_OF: {
    const MirTy dst = hl_place_mty(cx, subst, hfn, s->dst, recv_mty);
    const MirTyData *dd = dst != MIR_NONE ? mir_ty_data(cx->module, dst) : NULL;
    return rv.a.place < hfn->places.len && (dst == MIR_PTR || (dd != NULL && dd->kind == MK_REF));
  }
  case HRV_CONST_INT: {
    const MirTy ty = hl_place_mty(cx, subst, hfn, s->dst, recv_mty);
    return mir_is_scalar(cx->module, ty);
  }
  case HRV_CONST_BOOL:
    return true;
  case HRV_CONST_VOID: {
    const MirTy ty = hl_place_mty(cx, subst, hfn, s->dst, recv_mty);
    const MirTyData *d = mir_ty_data(cx->module, ty);
    return ty == MIR_VOID || ty == MIR_PTR || (d != NULL && d->is_opt);
  }
  case HRV_CONST_TEXT:
    return rv.expr != NULL;
  case HRV_MAKE_TEXT: {
    if (rv.expr == NULL || rv.expr->kind != MS_E_TEXT) return false;
    for (uint32_t i = 0; i < rv.nargs; i++) {
      MirTy pty = hl_post_conv_mty(cx, facts, subst, hfn, rv.args[i], recv_mty);
      const MirTyData *pd = pty != MIR_NONE ? mir_ty_data(cx->module, pty) : NULL;
      if (pd != NULL && pd->kind == MK_REF) pty = pd->elem;
      if (pty == MIR_NONE || pty == MIR_VOID) return false;
      if (!hl_conv_supported(cx, facts, subst, rv.args[i].ast)) return false;
    }
    return true;
  }
  case HRV_MAKE_LIST: {
    const MirTy ty = hl_place_mty(cx, subst, hfn, s->dst, recv_mty);
    if (!mir_ty_is_list(cx->module, ty, NULL)) return false;
    for (uint32_t i = 0; i < rv.nargs; i++) {
      if (!hl_conv_supported(cx, facts, subst, rv.args[i].ast)) return false;
    }
    return true;
  }
  case HRV_MAKE_MAP: {
    const MirTy ty = hl_place_mty(cx, subst, hfn, s->dst, recv_mty);
    if (!mir_ty_is_map(cx->module, ty, NULL, NULL) || (rv.nargs & 1u) != 0) return false;
    if (rv.nargs > 0) {
      const MsTy src = lower_source_type(cx, ty);
      MsName add = MS_NAME_EMPTY;
      if (src == MS_TY_NONE || !ms_names_find(cx->program->names, ms_span_of_text("add"), &add) ||
          lower_operation_method(cx, src, add, NULL, 0, MS_TY_NONE, false) == MIR_NONE) {
        return false;
      }
    }
    for (uint32_t i = 0; i < rv.nargs; i++) {
      if (!hl_conv_supported(cx, facts, subst, rv.args[i].ast)) return false;
    }
    return true;
  }
  case HRV_MAKE_CLOSURE: {
    const MirTy dst_ty = hl_place_mty(cx, subst, hfn, s->dst, recv_mty);
    return hl_closure_supported(cx, subst, hfn, recv_mty, rv.ref_id, dst_ty);
  }
  case HRV_REF: {
    const MsRef *ref = ms_facts_ref(facts, rv.ref_id);
    if (ref == NULL) return false;
    const MirTy ty = hl_place_mty(cx, subst, hfn, s->dst, recv_mty);
    if (ref->kind == MS_REF_CASE) {
      const MirTyData *d = mir_ty_data(cx->module, ty);
      return d != NULL && d->kind == MK_ALT;
    }
    if (ref->kind == MS_REF_CONSTANT) {
      return hl_const_literal_supported(cx, ref, ty);
    }
    if (ref->kind == MS_REF_FUNCTION) {
      if (ty == MIR_VOID) return true;
      const MirTyData *d = mir_ty_data(cx->module, ty);
      if (d == NULL || d->kind != MK_FN) return false;
      const MsSymbolId id = fn_symbol_at(cx, ref->decl);
      if (id == 0) return false;
      const MsSymbol *named = &cx->program->symbols.ptr[id];
      if (named->native != MS_NATIVE_SOURCE || named->decl == NULL || named->decl->kind != MS_D_FN ||
          named->decl->u.fn.bodiless || named->decl->u.fn.type_params.len != 0 || named->decl->u.fn.body.len == 0) {
        return false;
      }
      if (named->decl->u.fn.params.len != d->nargs) return false;
      const LowerTarget target = lower_symbol_target(cx, id);
      const uint32_t callee = lower_instance(cx, &target, NULL, 0, subst);
      if (callee == MIR_NONE) return false;
      const MirFunc *cf = &cx->module->funcs.ptr[callee];
      if (cf->nparams != d->nargs || cf->ret != d->elem || (cf->ret_borrowed && !d->ret_borrowed)) return false;
      for (uint32_t i = 0; i < d->nargs; i++) {
        if (cf->params[i].ty != d->args[i]) return false;
      }
      return true;
    }
    return ty == MIR_VOID && (ref->kind == MS_REF_TYPE || ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE ||
                              ref->kind == MS_REF_MODULE);
  }
  case HRV_UNARY: {
    if (!hl_conv_supported(cx, facts, subst, rv.a.ast)) return false;
    const MirTy ty = hl_place_mty(cx, subst, hfn, s->dst, recv_mty);
    const MirTyData *ud = ty != MIR_NONE ? mir_ty_data(cx->module, ty) : NULL;
    if (ud != NULL && ud->kind == MK_VEC) return ms_simd_unary_method((MsUnaryOp)rv.op) != NULL;
    if (rv.op == MS_U_NEG && !hl_ty_is_float(ty) && !hl_ty_is_int_or_bool(cx->module, ty)) {
      return hl_value_op_sym(cx, ty, "negate") != NULL;
    }
    if (rv.op == MS_U_NOT && ty != MIR_BOOL) return false;
    return rv.op == MS_U_NEG || rv.op == MS_U_NOT || rv.op == MS_U_BITNOT || rv.op == MS_U_PLUS;
  }
  case HRV_BINARY: {
    if (!hl_conv_supported(cx, facts, subst, rv.a.ast) || !hl_conv_supported(cx, facts, subst, rv.b.ast)) return false;
    MirTy lty = hl_post_conv_mty(cx, facts, subst, hfn, rv.a, recv_mty);
    MirTy rty = hl_post_conv_mty(cx, facts, subst, hfn, rv.b, recv_mty);
    const MirTyData *ld = lty != MIR_NONE ? mir_ty_data(cx->module, lty) : NULL;
    if (ld != NULL && ld->kind == MK_REF) { lty = ld->elem; ld = mir_ty_data(cx->module, lty); }
    const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(cx->module, rty) : NULL;
    if (rd != NULL && rd->kind == MK_REF) { rty = rd->elem; rd = mir_ty_data(cx->module, rty); }
    if (lty == rty && ld != NULL && ld->kind == MK_VEC) return ms_simd_binary_method((MsBinaryOp)rv.op) != NULL;
    if (rv.op == MS_B_EQ || rv.op == MS_B_NE) {
      const bool r_null = rv.expr != NULL && rv.expr->kind == MS_E_BINARY && hl_is_null_expr(cx->program->names, rv.expr->u.bin.right);
      const bool l_null = rv.expr != NULL && rv.expr->kind == MS_E_BINARY && hl_is_null_expr(cx->program->names, rv.expr->u.bin.left);
      if ((r_null && ld != NULL && ld->is_opt) || (l_null && rd != NULL && rd->is_opt)) return true;
      if (lty == rty) {
        if (lty == MIR_PTR || lty == MIR_VOID || hl_is_plain_enum(cx->module, lty)) return true;
        if (ld != NULL && (ld->kind == MK_TYPE || ld->kind == MK_ALT || ld->kind == MK_ARRAY ||
                           (ld->kind == MK_OBJ && ld->obj_class == MIR_OBJ_COLLECTION))) {
          return true;
        }
      }
    }
    if (rv.op == MS_B_SHL || rv.op == MS_B_SHR || rv.op == MS_B_USHR) {
      return hl_ty_is_int_or_bool(cx->module, lty) && lty != MIR_BOOL && hl_ty_is_int_or_bool(cx->module, rty) &&
             rty != MIR_BOOL;
    }
    if (lty != rty) return false;
    if (lty == rty && ld != NULL && ld->kind == MK_OBJ && ld->obj_class == MIR_OBJ_VALUE) {
      const char *w = rv.op == MS_B_ADD ? "add" : rv.op == MS_B_SUB ? "subtract" : rv.op == MS_B_MUL ? "multiply"
                      : rv.op == MS_B_DIV ? "quotient" : rv.op == MS_B_REM ? "modulo"
                      : (rv.op == MS_B_EQ || rv.op == MS_B_NE) ? "equal" : "compare";
      const MsName fnm = lower_rt_type_op_name(cx, "msstd_", ms_names_span(&cx->module->names, ld->name), ms_span_of_text(w));
      if (lower_find_std_fn(cx, ms_names_span(&cx->module->names, fnm), false) != NULL) return true;
      if (rv.op == MS_B_EQ || rv.op == MS_B_NE) {
        const MsName cnm = lower_rt_type_op_name(cx, "msstd_", ms_names_span(&cx->module->names, ld->name), ms_span_of_text("compare"));
        if (lower_find_std_fn(cx, ms_names_span(&cx->module->names, cnm), false) != NULL) return true;
      }
    }
    const HirBinOp *bo = find_hir_binop((MsBinaryOp)rv.op);
    if (bo == NULL) return false;
    if (hl_ty_is_float(lty)) return bo->compare || bo->fop != 0;
    if (lty == MIR_STR) return rv.op == MS_B_ADD || bo->compare;
    return hl_ty_is_int_or_bool(cx->module, lty);
  }
  case HRV_TAG: {
    MirTy ity = hl_place_mty(cx, subst, hfn, rv.a.place, recv_mty);
    if (ity == MIR_PTR || ity == MIR_VOID) return true;
    const MirTyData *d = ity != MIR_NONE ? mir_ty_data(cx->module, ity) : NULL;
    if (d != NULL && d->kind == MK_REF) { ity = d->elem; d = mir_ty_data(cx->module, ity); }
    return d != NULL && d->kind == MK_ALT;
  }
  case HRV_LEN: {
    MirTy ity = hl_place_mty(cx, subst, hfn, rv.a.place, recv_mty);
    const MirTyData *d = ity != MIR_NONE ? mir_ty_data(cx->module, ity) : NULL;
    if (d != NULL && d->kind == MK_REF) { ity = d->elem; d = mir_ty_data(cx->module, ity); }
    if (d != NULL && d->is_opt) { ity = d->elem; d = mir_ty_data(cx->module, ity); }
    return (d != NULL && d->kind == MK_TYPE && cx->module->type_defs.ptr[d->id].bytes) ||
           mir_ty_is_list(cx->module, ity, NULL);
  }
  case HRV_ITER_INIT:
  case HRV_ITER_NEXT:
    return hl_conv_supported(cx, facts, subst, rv.a.ast) &&
           hl_iter_resolve(cx, facts, subst, rv.expr, rv.ty, NULL, NULL, NULL, NULL);
  default:
    return false;
  }
}

static bool hl_opt_arm_case(const MsCheckProgram *prog, const MsArm *arm, uint32_t *out) {
  if (arm->bare) { *out = 1u; return true; }
  const MsExpr *p = arm->path;
  if (p == NULL || (p->kind != MS_E_NAME && p->kind != MS_E_MEMBER)) return false;
  const MsSpan nm = ms_names_span(prog->names, p->kind == MS_E_MEMBER ? p->u.member.name : p->u.sym);
  if (ms_span_is_text(nm, "some")) { *out = 1u; return true; }
  if (ms_span_is_text(nm, "null")) { *out = 0u; return true; }
  return false;
}

static bool hl_is_wildcard_arm(const MsCheckProgram *prog, const MsArm *arm) {
  if (arm->bare) return false;
  if (arm->path == NULL) return true;
  return arm->path->kind == MS_E_NAME && ms_span_is_text(ms_names_span(prog->names, arm->path->u.sym), "_");
}

bool hl_switch_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                         MirTy recv_mty, const HirTerm *t) {
  if (t->expr == NULL || t->expr->kind != MS_E_MATCH || t->narms == 0) return false;
  MirTy sty = hl_place_mty(cx, subst, hfn, t->value.place, recv_mty);
  const MirTyData *d = sty != MIR_NONE ? mir_ty_data(cx->module, sty) : NULL;
  if (d != NULL && d->kind == MK_REF) {
    sty = d->elem;
    d = mir_ty_data(cx->module, sty);
  }
  if (d == NULL) return false;
  const bool is_alt = d->kind == MK_ALT;
  const bool is_lit = hl_ty_is_int_or_bool(cx->module, sty) || sty == MIR_STR;
  if (!is_alt && !is_lit) return false;
  for (uint32_t i = 0; i < t->narms; i++) {
    const MsArm *arm = t->expr->u.match.arms.ptr[i];
    if (!hl_is_wildcard_arm(cx->program, arm)) {
      if (is_alt) {
        if (d->is_opt) {
          uint32_t k = 0;
          if (!hl_opt_arm_case(cx->program, arm, &k)) return false;
        } else {
          const MsRef *ref = ms_facts_ref(facts, arm->id);
          if (ref == NULL || ref->kind != MS_REF_CASE) return false;
        }
      } else {
        if (arm->bare || !hl_literal_expr_supported(cx, hfn->module, arm->path, sty)) return false;
      }
    } else if (i + 1 != t->narms) {
      return false;
    }
  }
  return true;
}

MirValue hl_emit_rvalue(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty, MsNode ast) {
  MirValue out = MIR_NONE;
  switch ((HirRvalueKind)rv->kind) {
  case HRV_USE: {
    if (dst_ty == MIR_PTR && rv->a.place < hl->hfn->places.len) {
      const HirPlace sp = hl->hfn->places.ptr[rv->a.place];
      const MirTy sty = hl_place_mty(hl->cx, hl->subst, hl->hfn, rv->a.place, hl->receiver_mty);
      const MirTyData *sd = sty != MIR_NONE ? mir_ty_data(hl->cx->module, sty) : NULL;
      if (sty != MIR_PTR && !(sd != NULL && sd->is_opt && sd->elem == MIR_PTR) &&
          !(sp.proj_len == 0 && hl->local_tys[sp.root] == MIR_PTR)) {
        const MirValue va = hl_var_arg_addr(hl, rv->a.place);
        if (va != MIR_NONE) {
          if (sd != NULL && sd->is_opt) {
            const MirValue some_p = mir_b_emit1(hl->b, MOP_PtrAlt, va, mir_imm_altfield(mir_b_opt_alt(hl->b, sty), MIR_OPT_SOME, 0), MIR_PTR);
            out = mir_b_select(hl->b, mir_b_opt_is_some(hl->b, mir_b_load(hl->b, va, sty)), some_p, mir_b_ptr_null(hl->b));
          } else {
            out = va;
          }
          break;
        }
      }
    }
    const MirTyData *dd = dst_ty != MIR_NONE ? mir_ty_data(hl->cx->module, dst_ty) : NULL;
    bool res_view = false;
    if (rv->a.place < hl->hfn->places.len && hl->hfn->places.ptr[rv->a.place].proj_len == 0 &&
        hl->borrowed_local != NULL && hl->borrowed_local[hl->hfn->places.ptr[rv->a.place].root] != 0) {
      const MsTy raw = hl->hfn->places.ptr[rv->a.place].ty;
      const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&hl->cx->program->types, raw, hl->subst->vars, hl->subst->args, hl->subst->count) : MS_TY_NONE;
      res_view = ct != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, ct);
    }
    const bool iter_opt_move = !rv->flag && rv->a.mode == HIR_MOVE && rv->a.place < hl->hfn->places.len &&
                               hl->hfn->places.ptr[rv->a.place].proj_len == 0 &&
                               hl->hfn->places.ptr[rv->a.place].ty == MS_TY_NONE;
    const bool want = !rv->flag && !res_view && !iter_opt_move && !(dd != NULL && dd->kind == MK_FN && rv->a.mode != HIR_MOVE);
    MirValue val = hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, want, NULL), want);
    const MirTy vty = mir_b_ty(hl->b, val);
    const MirTyData *vd = vty != MIR_NONE ? mir_ty_data(hl->cx->module, vty) : NULL;
    if (vty == MIR_PTR && dst_ty != MIR_PTR && dst_ty != MIR_VOID) {
      if (dd != NULL && dd->kind == MK_REF) val = mir_b_emit1(hl->b, MOP_Conv, val, mir_imm_none(), dst_ty);
      else if (dd != NULL && dd->is_opt) {
        const MirValue res_slot = mir_b_slot(hl->b, dst_ty);
        const MirBlock nul = mir_b_new_block(hl->b), ok = mir_b_new_block(hl->b), join = mir_b_new_block(hl->b);
        mir_b_cond(hl->b, mir_b_icmp(hl->b, MCC_EQ, val, mir_b_ptr_null(hl->b)), nul, ok);
        mir_b_enter(hl->b, nul);
        mir_b_store(hl->b, res_slot, mir_b_opt_none(hl->b, dst_ty));
        mir_b_jmp(hl->b, join);
        mir_b_enter(hl->b, ok);
        MirValue ld = mir_b_load(hl->b, val, dd->elem);
        if (want && mir_needs_drop(hl->cx->module, dd->elem)) ld = mir_b_clone(hl->b, ld, dd->elem);
        mir_b_store(hl->b, res_slot, want ? mir_b_opt_some(hl->b, ld, dst_ty) : mir_b_opt_view(hl->b, ld, dst_ty));
        mir_b_jmp(hl->b, join);
        mir_b_enter(hl->b, join);
        val = mir_b_load(hl->b, res_slot, dst_ty);
      } else {
        val = mir_b_load(hl->b, val, dst_ty);
        if (want && mir_needs_drop(hl->cx->module, dst_ty)) val = mir_b_clone(hl->b, val, dst_ty);
      }
    } else if (vd != NULL && vd->is_opt && (dst_ty == vd->elem || (dd != NULL && dd->kind == MK_REF && dd->elem == vd->elem))) {
      val = mir_b_opt_get(hl->b, val, vd->elem);
      if (dd != NULL && dd->kind == MK_REF) {
        const MirValue tmp = mir_b_slot(hl->b, vd->elem);
        mir_b_store(hl->b, tmp, val);
        val = mir_b_emit1(hl->b, MOP_Conv, tmp, mir_imm_none(), dst_ty);
      } else if (want && rv->a.mode != HIR_MOVE && mir_needs_drop(hl->cx->module, vd->elem)) {
        val = mir_b_clone(hl->b, val, vd->elem);
      }
    } else if (dd != NULL && dd->is_opt && vty == dd->elem) {
      val = want ? mir_b_opt_some(hl->b, val, dst_ty) : mir_b_opt_view(hl->b, val, dst_ty);
    }
    out = hl_coerce_ref(hl, val, dst_ty, want);
    break;
  }
  case HRV_ADDR_OF: {
    const MirValue addr = hl_place_addr(hl, rv->a.place, NULL);
    out = dst_ty != MIR_NONE && mir_b_ty(hl->b, addr) != dst_ty ? mir_b_emit1(hl->b, MOP_Conv, addr, mir_imm_none(), dst_ty)
                                                                : addr;
    break;
  }
  case HRV_CONST_INT:
    if (rv->expr == NULL) {
      out = dst_ty == MIR_INT ? mir_b_iconst(hl->b, (int64_t)rv->ref_id)
                              : mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)rv->ref_id), dst_ty);
    } else {
      out = hl_emit_number(hl, rv->expr, dst_ty, false);
    }
    break;
  case HRV_CONST_BOOL:
    out = mir_b_bconst(hl->b, rv->flag);
    break;
  case HRV_CONST_VOID:
    if (dst_ty == MIR_VOID) out = mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    else if (dst_ty == MIR_PTR) out = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_PTR);
    else out = mir_b_opt_none(hl->b, dst_ty);
    break;
  case HRV_CONST_TEXT:
    out = hl_emit_text(hl, rv->expr);
    break;
  case HRV_MAKE_TEXT:
    out = hl_emit_make_text(hl, rv);
    break;
  case HRV_MAKE_LIST: {
    MirTy elem = MIR_NONE;
    (void)mir_ty_is_list(hl->cx->module, dst_ty, &elem);
    const uint32_t lid = mir_ty_data(hl->cx->module, dst_ty)->id;
    const MirTy buf_ty = hl->cx->module->type_defs.ptr[lid].fields[0].ty;
    const uint32_t bid = mir_ty_data(hl->cx->module, buf_ty)->id;
    const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bid];
    MirValue opt_ptr = mir_b_opt_none(hl->b, bdef->fields[0].ty);
    if (rv->nargs > 0) {
      MirLayouts l;
      mir_layouts_init(&l, hl->cx->module);
      const int64_t stride = (int64_t)mir_type_mem(&l, elem).size;
      mir_layouts_free(&l);
      const MirParam ap = {MIR_INT, (uint8_t)MM_BORROW};
      const uint32_t alloc_fn = lower_rt_extern(hl->cx, "msrt_alloc", &ap, 1, MIR_PTR, false);
      const MirValue mem =
          mir_b_call_rt1(hl->b, alloc_fn, mir_b_iconst(hl->b, stride > 0 ? stride * (int64_t)rv->nargs : 1));
      const bool drops = mir_needs_drop(hl->cx->module, elem);
      for (uint32_t i = 0; i < rv->nargs; i++) {
        const MirValue item =
            hl_coerce_ref(hl, hl_apply_conv(hl, rv->args[i].ast, hl_load_operand(hl, rv->args[i], true, NULL), true), elem, true);
        const MirValue slot =
            i == 0 ? mem : mir_b_emit2(hl->b, MOP_PtrAdd, mem, mir_b_iconst(hl->b, stride * (int64_t)i), mir_imm_none(), MIR_PTR);
        mir_b_store_or_put(hl->b, slot, item, drops);
      }
      opt_ptr = mir_b_opt_some(hl->b, mem, bdef->fields[0].ty);
    }
    const MirValue n = mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)rv->nargs), MIR_UINT64);
    const MirValue bf[3] = {opt_ptr, n, n};
    const MirValue buf = mir_b_emit(hl->b, MOP_TypeNew, bf, 3, mir_imm_type(bid), buf_ty);
    out = mir_b_emit(hl->b, MOP_TypeNew, &buf, 1, mir_imm_type(lid), dst_ty);
    break;
  }
  case HRV_MAKE_MAP: {
    const uint32_t mid = mir_ty_data(hl->cx->module, dst_ty)->id;
    const MirTy table_ty = hl->cx->module->type_defs.ptr[mid].fields[0].ty;
    const uint32_t tid = mir_ty_data(hl->cx->module, table_ty)->id;
    const MirTypeDef *tdef = &hl->cx->module->type_defs.ptr[tid];
    const MirValue z = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT64);
    const MirValue tf[6] = {mir_b_opt_none(hl->b, tdef->fields[0].ty), mir_b_opt_none(hl->b, tdef->fields[1].ty), z, z, z, z};
    const MirValue table = mir_b_emit(hl->b, MOP_TypeNew, tf, 6, mir_imm_type(tid), table_ty);
    out = mir_b_emit(hl->b, MOP_TypeNew, &table, 1, mir_imm_type(mid), dst_ty);
    if (rv->nargs > 0) {
      const MsTy src = lower_source_type(hl->cx, dst_ty);
      MsName add = MS_NAME_EMPTY;
      (void)ms_names_find(hl->cx->program->names, ms_span_of_text("add"), &add);
      const uint32_t add_fn = lower_operation_method(hl->cx, src, add, NULL, 0, MS_TY_NONE, false);
      const MirFunc *af = &hl->cx->module->funcs.ptr[add_fn];
      const MirValue slot = mir_b_slot(hl->b, dst_ty);
      mir_b_store(hl->b, slot, out);
      for (uint32_t i = 0; i < rv->nargs; i += 2) {
        const MirValue k =
            hl_coerce_ref(hl, hl_apply_conv(hl, rv->args[i].ast, hl_load_operand(hl, rv->args[i], true, NULL), true),
                          af->params[1].ty, true);
        const MirValue v =
            hl_coerce_ref(hl, hl_apply_conv(hl, rv->args[i + 1].ast, hl_load_operand(hl, rv->args[i + 1], true, NULL), true),
                          af->params[2].ty, true);
        const MirValue a[3] = {slot, k, v};
        (void)mir_b_call(hl->b, add_fn, a, 3);
        hl_emit_unwind_check(hl);
      }
      out = mir_b_take(hl->b, slot, dst_ty);
    }
    break;
  }
  case HRV_MAKE_CLOSURE:
    out = hl_emit_closure(hl, rv->ref_id, dst_ty);
    break;
  case HRV_REF: {
    const MsRef *ref = ms_facts_ref(hl->facts, rv->ref_id);
    if (ref != NULL && ref->kind == MS_REF_CASE) {
      const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
      out = d->is_opt ? mir_b_opt_none(hl->b, dst_ty)
                      : mir_b_emit(hl->b, MOP_AltNew, NULL, 0, mir_imm_case(d->id, ref->index), dst_ty);
    } else if (ref != NULL && ref->kind == MS_REF_CONSTANT) {
      out = hl_emit_literal_expr(hl, ref->decl.module, hl_const_expr(hl->cx, ref), dst_ty);
    } else if (ref != NULL && ref->kind == MS_REF_FUNCTION && dst_ty != MIR_VOID &&
               mir_ty_data(hl->cx->module, dst_ty)->kind == MK_FN) {
      const MsSymbolId id = fn_symbol_at(hl->cx, ref->decl);
      const LowerTarget target = lower_symbol_target(hl->cx, id);
      const uint32_t callee = lower_instance(hl->cx, &target, NULL, 0, hl->subst);
      const uint32_t slot = lower_forwarding_closure(hl->cx, dst_ty, callee);
      out = mir_b_emit0(hl->b, MOP_ClosureNew, mir_imm_func(slot), dst_ty);
    } else {
      out = mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    }
    break;
  }
  case HRV_UNARY: {
    if (rv->op == MS_U_NEG && rv->expr != NULL && rv->expr->u.bin.left != NULL &&
        rv->expr->u.bin.left->kind == MS_E_NUMBER) {
      out = hl_emit_number(hl, rv->expr->u.bin.left, dst_ty, true);
      break;
    }
    const MirValue v = hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, false, NULL), false);
    const MirTy ty = mir_b_ty(hl->b, v);
    if (mir_ty_data(hl->cx->module, ty)->kind == MK_VEC) {
      (void)hl_emit_simd_method(hl, ms_span_of_text(ms_simd_unary_method((MsUnaryOp)rv->op)), &v, 1, &out);
      break;
    }
    if (rv->op == MS_U_PLUS) out = v;
    else if (rv->op == MS_U_NOT) out = mir_b_emit1(hl->b, MOP_Not, v, mir_imm_none(), MIR_BOOL);
    else if (rv->op == MS_U_BITNOT) {
      const int64_t mask = ty == MIR_UINT8 ? 0xff : ty == MIR_UINT16 ? 0xffff : ty == MIR_UINT32 ? 0xffffffffLL : -1;
      out = mir_b_emit2(hl->b, MOP_Xor, v, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(mask), ty), mir_imm_none(), ty);
    }
    else if (hl_ty_is_float(ty)) out = mir_b_emit1(hl->b, MOP_FUn, v, mir_imm_kind(MFU_NEG), ty);
    else if (!hl_ty_is_int_or_bool(hl->cx->module, ty)) {
      const MsSymbol *osym = hl_value_op_sym(hl->cx, ty, "negate");
      if (osym->native == MS_NATIVE_EXTERN) {
        const MsSpan fn_sp = ms_names_span(hl->cx->program->names, osym->name);
        out = mir_b_call_rt(hl->b, mir_extern_get(hl->cx->module, fn_sp, &ty, 1, ty, false, MR_NONE), &v, 1);
      } else {
        const LowerTarget tgt = lower_symbol_target(hl->cx, (MsSymbolId)(osym - hl->cx->program->symbols.ptr));
        out = mir_b_call1(hl->b, lower_instance(hl->cx, &tgt, NULL, 0, NULL), v);
      }
      hl_emit_unwind_check(hl);
    } else {
      out = mir_b_emit2(hl->b, MOP_ISubChk, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), ty), v, mir_imm_none(), ty);
      hl_emit_fault_site(hl, out);
    }
    break;
  }
  case HRV_BINARY: {
    MirValue lhs = hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, false, NULL), false);
    MirTy lty = mir_b_ty(hl->b, lhs);
    const MirTyData *lrd = mir_ty_data(hl->cx->module, lty);
    if (lrd != NULL && lrd->kind == MK_REF) { lty = lrd->elem; lhs = mir_b_load(hl->b, lhs, lty); }
    MirValue rhs = hl_apply_conv(hl, rv->b.ast, hl_load_operand(hl, rv->b, false, NULL), false);
    MirTy rty = mir_b_ty(hl->b, rhs);
    const MirTyData *rrd = mir_ty_data(hl->cx->module, rty);
    if (rrd != NULL && rrd->kind == MK_REF) { rty = rrd->elem; rhs = mir_b_load(hl->b, rhs, rty); }
    if (mir_ty_data(hl->cx->module, lty)->kind == MK_VEC) {
      const MirValue pair[2] = {lhs, rhs};
      (void)hl_emit_simd_method(hl, ms_span_of_text(ms_simd_binary_method((MsBinaryOp)rv->op)), pair, 2, &out);
      break;
    }
    if (rv->op == MS_B_EQ || rv->op == MS_B_NE) {
      const bool r_null = rv->expr != NULL && rv->expr->kind == MS_E_BINARY && hl_is_null_expr(hl->cx->program->names, rv->expr->u.bin.right);
      const bool l_null = rv->expr != NULL && rv->expr->kind == MS_E_BINARY && hl_is_null_expr(hl->cx->program->names, rv->expr->u.bin.left);
      if ((r_null && mir_ty_data(hl->cx->module, lty)->is_opt) || (l_null && mir_ty_data(hl->cx->module, rty)->is_opt)) {
        const MirValue some = mir_b_opt_is_some(hl->b, r_null ? lhs : rhs);
        out = rv->op == MS_B_NE ? some : mir_b_emit1(hl->b, MOP_Not, some, mir_imm_none(), MIR_BOOL);
        break;
      }
      if (lty == MIR_VOID) { out = mir_b_bconst(hl->b, rv->op == MS_B_EQ); break; }
      if (r_null && lty == MIR_PTR) { out = mir_b_icmp(hl->b, rv->op == MS_B_EQ ? MCC_EQ : MCC_NE, lhs, mir_b_ptr_null(hl->b)); break; }
      if (l_null && rty == MIR_PTR) { out = mir_b_icmp(hl->b, rv->op == MS_B_EQ ? MCC_EQ : MCC_NE, rhs, mir_b_ptr_null(hl->b)); break; }
      if (lty == MIR_PTR) { out = mir_b_emit2(hl->b, MOP_ICmp, lhs, rhs, mir_imm_cc(rv->op == MS_B_EQ ? MCC_EQ : MCC_NE), MIR_BOOL); break; }
      if (hl_is_plain_enum(hl->cx->module, lty)) {
        out = mir_b_icmp(hl->b, rv->op == MS_B_EQ ? MCC_EQ : MCC_NE, mir_b_alt_tag(hl->b, lhs), mir_b_alt_tag(hl->b, rhs));
        break;
      }
      const MirTyData *ld = mir_ty_data(hl->cx->module, lty);
      if (lty == rty && ld != NULL &&
          (ld->kind == MK_TYPE || ld->kind == MK_ALT || ld->kind == MK_ARRAY ||
           (ld->kind == MK_OBJ && ld->obj_class == MIR_OBJ_COLLECTION))) {
        const MsTy checked = lower_source_type(hl->cx, lty);
        const uint32_t method = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(hl->cx, checked, MS_PROPERTY_EQUAL);
        MirValue eq = MIR_NONE;
        if (method != MIR_NONE && hl->b->func.name != hl->cx->module->funcs.ptr[method].name) {
          eq = mir_b_call2(hl->b, method, lhs, rhs);
        } else {
          const MirValue desc = mir_b_type_desc(hl->b, lty);
          const MirValue ls = mir_b_slot(hl->b, lty), rs = mir_b_slot(hl->b, lty);
          mir_b_store(hl->b, ls, lhs);
          mir_b_store(hl->b, rs, rhs);
          static const MirParam ep[] = {{MIR_PTR, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW},
                                        {MIR_PTR, (uint8_t)MM_BORROW}};
          const MirValue ea[3] = {desc, ls, rs};
          eq = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_slot_eq", ep, 3, MIR_BOOL, false), ea, 3);
        }
        hl_emit_unwind_check(hl);
        out = rv->op == MS_B_NE ? mir_b_emit1(hl->b, MOP_Not, eq, mir_imm_none(), MIR_BOOL) : eq;
        break;
      }
    }
    if (rv->op == MS_B_SHL || rv->op == MS_B_SHR || rv->op == MS_B_USHR) {
      const bool r_uns = hl_ty_is_unsigned(hl->cx->module, rty);
      const MirValue cnt = rty == MIR_INT ? rhs : mir_b_emit1(hl->b, MOP_Conv, rhs, mir_imm_none(), MIR_INT);
      if (!r_uns) {
        const MirBlock ok_bb = lower_branch_fail(hl->b, mir_b_icmp(hl->b, MCC_LT, cnt, mir_b_iconst(hl->b, 0)), true, true);
        const MirTy itys[1] = {MIR_INT};
        const MirValue txt = hl_call_join(hl, "msrt_int_to_string", itys, 1, &cnt, MR_NONE);
        const MirTy stys[2] = {MIR_STR, MIR_STR};
        const MirValue sargs[2] = {mir_b_str_cstr(hl->b, "shift count must not be negative, found "), txt};
        const MirValue msg = hl_call_join(hl, "msrt_string_concat", stys, 2, sargs, MR_STRING_CONCAT);
        (void)mir_b_call_rt(hl->b, mir_extern_get(hl->cx->module, ms_span_of_text("msrt_panic"), stys, 1, MIR_VOID, false,
                                                  MR_POSTS_FAULT),
                            &msg, 1);
        hl_emit_unwind_exit(hl);
        mir_b_switch_to(hl->b, ok_bb);
      }
      const MirValue past = r_uns ? mir_b_emit2(hl->b, MOP_ICmp, rhs,
                                                mir_b_emit0(hl->b, MOP_Const, mir_imm_int(63), rty),
                                                mir_imm_cc(MCC_UGT), MIR_BOOL)
                                  : mir_b_icmp(hl->b, MCC_GT, cnt, mir_b_iconst(hl->b, 63));
      const bool l_signed = !hl_ty_is_unsigned(hl->cx->module, lty);
      const uint32_t lbits = (lty == MIR_INT8 || lty == MIR_UINT8) ? 8u
                             : (lty == MIR_INT16 || lty == MIR_UINT16) ? 16u
                             : (lty == MIR_INT32 || lty == MIR_UINT32) ? 32u : 64u;
      const MirValue sh_amt = lty == rty ? rhs : mir_b_emit1(hl->b, MOP_Conv, rhs, mir_imm_none(), lty);
      if (rv->op == MS_B_SHR && l_signed) {
        const MirValue c63 = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(63), lty);
        out = mir_b_shift(hl->b, MSH_SSHR, lhs, mir_b_select(hl->b, past, c63, sh_amt));
      } else if (rv->op == MS_B_SHL) {
        MirValue shifted = mir_b_shift(hl->b, MSH_SHL, lhs, sh_amt);
        if (lbits < 64u) {
          if (!l_signed) {
            shifted = mir_b_binop(hl->b, MOP_And, shifted,
                                  mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)((UINT64_C(1) << lbits) - 1)), lty));
          } else {
            const MirValue up = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(64 - (int64_t)lbits), lty);
            shifted = mir_b_shift(hl->b, MSH_SSHR, mir_b_shift(hl->b, MSH_SHL, shifted, up), up);
          }
        }
        out = mir_b_select(hl->b, past, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), lty), shifted);
      } else if (l_signed && lbits < 64u) {
        const MirValue mask = mir_b_iconst(hl->b, (int64_t)((UINT64_C(1) << lbits) - 1));
        const MirValue bits = mir_b_binop(hl->b, MOP_And, mir_b_emit1(hl->b, MOP_Conv, lhs, mir_imm_none(), MIR_INT), mask);
        const MirValue res = mir_b_select(hl->b, past, mir_b_iconst(hl->b, 0), mir_b_shift(hl->b, MSH_USHR, bits, cnt));
        const MirValue up = mir_b_iconst(hl->b, 64 - (int64_t)lbits);
        out = mir_b_emit1(hl->b, MOP_Conv, mir_b_shift(hl->b, MSH_SSHR, mir_b_shift(hl->b, MSH_SHL, res, up), up),
                          mir_imm_none(), lty);
      } else {
        out = mir_b_select(hl->b, past, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), lty),
                           mir_b_shift(hl->b, MSH_USHR, lhs, sh_amt));
      }
      break;
    }
    const MirTyData *lbd = mir_ty_data(hl->cx->module, lty);
    if (lty == rty && lbd != NULL && lbd->kind == MK_OBJ && lbd->obj_class == MIR_OBJ_VALUE) {
      const char *w = rv->op == MS_B_ADD ? "add" : rv->op == MS_B_SUB ? "subtract" : rv->op == MS_B_MUL ? "multiply"
                      : rv->op == MS_B_DIV ? "quotient" : rv->op == MS_B_REM ? "modulo"
                      : (rv->op == MS_B_EQ || rv->op == MS_B_NE) ? "equal" : "compare";
      MsName fnm = lower_rt_type_op_name(hl->cx, "msstd_", ms_names_span(&hl->cx->module->names, lbd->name), ms_span_of_text(w));
      const MsSymbol *osym = lower_find_std_fn(hl->cx, ms_names_span(&hl->cx->module->names, fnm), false);
      bool cmp = rv->op != MS_B_ADD && rv->op != MS_B_SUB && rv->op != MS_B_MUL && rv->op != MS_B_DIV &&
                 rv->op != MS_B_REM && rv->op != MS_B_EQ && rv->op != MS_B_NE;
      if (osym == NULL && (rv->op == MS_B_EQ || rv->op == MS_B_NE)) {
        fnm = lower_rt_type_op_name(hl->cx, "msstd_", ms_names_span(&hl->cx->module->names, lbd->name), ms_span_of_text("compare"));
        osym = lower_find_std_fn(hl->cx, ms_names_span(&hl->cx->module->names, fnm), false);
        cmp = true;
      }
      const MirTy oret = cmp ? MIR_INT : (rv->op == MS_B_EQ || rv->op == MS_B_NE) ? MIR_BOOL : lty;
      const MirValue oa[2] = {lhs, rhs};
      MirValue ores = MIR_NONE;
      if (osym->native == MS_NATIVE_EXTERN) {
        const MirTy ot[2] = {lty, lty};
        ores = mir_b_call_rt(hl->b, mir_extern_get(hl->cx->module, ms_names_span(&hl->cx->module->names, fnm), ot, 2, oret, false, MR_NONE), oa, 2);
      } else {
        const LowerTarget tgt = lower_symbol_target(hl->cx, (MsSymbolId)(osym - hl->cx->program->symbols.ptr));
        ores = mir_b_call2(hl->b, lower_instance(hl->cx, &tgt, NULL, 0, NULL), lhs, rhs);
      }
      hl_emit_unwind_check(hl);
      const HirBinOp *obo = find_hir_binop((MsBinaryOp)rv->op);
      out = cmp ? mir_b_icmp(hl->b, obo->cc, ores, mir_b_iconst(hl->b, 0))
                : (rv->op == MS_B_NE ? mir_b_emit1(hl->b, MOP_Not, ores, mir_imm_none(), MIR_BOOL) : ores);
      break;
    }
    const HirBinOp *bo = find_hir_binop((MsBinaryOp)rv->op);
    if (lty == MIR_STR) {
      static const MirParam str2[] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
      const MirValue a[2] = {lhs, rhs};
      if (rv->op == MS_B_ADD) {
        const MirTy st2[2] = {MIR_STR, MIR_STR};
        out = hl_call_join(hl, "msrt_string_concat", st2, 2, a, MR_STRING_CONCAT);
      } else if (rv->op == MS_B_EQ || rv->op == MS_B_NE) {
        const MirValue eq = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_eq", str2, 2, MIR_BOOL, false), a, 2);
        out = rv->op == MS_B_NE ? mir_b_emit1(hl->b, MOP_Not, eq, mir_imm_none(), MIR_BOOL) : eq;
      } else {
        const MirValue ord = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_compare", str2, 2, MIR_INT, true), a, 2);
        out = mir_b_icmp(hl->b, bo->cc, ord, mir_b_iconst(hl->b, 0));
      }
      break;
    }
    if (hl_ty_is_float(lty)) {
      out = bo->compare ? mir_b_emit2(hl->b, MOP_FCmp, lhs, rhs, mir_imm_cc(bo->cc), MIR_BOOL)
                        : mir_b_emit2(hl->b, bo->fop, lhs, rhs, mir_imm_kind(bo->fk), lty);
    } else if (bo->compare) {
      const MirCc cc = hl_ty_is_unsigned(hl->cx->module, lty) ? mir_cc_unsigned(bo->cc) : bo->cc;
      out = mir_b_emit2(hl->b, MOP_ICmp, lhs, rhs, mir_imm_cc(cc), MIR_BOOL);
    } else {
      const MirOp op = hl_ty_is_unsigned(hl->cx->module, lty) ? bo->uop : bo->sop;
      out = mir_b_emit2(hl->b, op, lhs, rhs, mir_imm_none(), lty);
      if (op == MOP_IAddChk || op == MOP_ISubChk || op == MOP_IMulChk || op == MOP_SDivChk || op == MOP_SRemChk ||
          op == MOP_UAddChk || op == MOP_USubChk || op == MOP_UMulChk || op == MOP_UDivChk || op == MOP_URemChk) {
        hl_emit_fault_site(hl, out);
      }
    }
    break;
  }
  case HRV_TAG: {
    MirTy ity = MIR_VOID;
    MirValue v = hl_load_operand(hl, rv->a, false, &ity);
    if (ity == MIR_PTR) {
      out = mir_b_emit2(hl->b, MOP_ICmp, v, mir_b_ptr_null(hl->b), mir_imm_cc(MCC_NE), MIR_BOOL);
      break;
    }
    const MirTyData *d = mir_ty_data(hl->cx->module, ity);
    if (d->kind == MK_REF) { ity = d->elem; v = mir_b_load(hl->b, v, ity); d = mir_ty_data(hl->cx->module, ity); }
    out = d->is_opt ? mir_b_opt_is_some(hl->b, v)
                    : mir_b_icmp(hl->b, MCC_EQ, mir_b_alt_tag(hl->b, v), mir_b_iconst(hl->b, 0));
    break;
  }
  case HRV_LEN: {
    MirTy ity = MIR_VOID;
    MirValue v = hl_load_operand(hl, rv->a, false, &ity);
    const MirTyData *d = mir_ty_data(hl->cx->module, ity);
    if (d->kind == MK_REF) { ity = d->elem; v = mir_b_load(hl->b, v, ity); d = mir_ty_data(hl->cx->module, ity); }
    if (d->is_opt) { ity = d->elem; v = mir_b_opt_get(hl->b, v, ity); d = mir_ty_data(hl->cx->module, ity); }
    const MirValue buf = mir_b_type_get(hl->b, v, d->id, 0, hl->cx->module->type_defs.ptr[d->id].fields[0].ty);
    const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
    const MirValue raw = mir_b_type_get(hl->b, buf, bd->id, 1, hl->cx->module->type_defs.ptr[bd->id].fields[1].ty);
    out = mir_b_ty(hl->b, raw) == MIR_INT ? raw : mir_b_emit1(hl->b, MOP_Conv, raw, mir_imm_none(), MIR_INT);
    break;
  }
  case HRV_ITER_INIT: out = hl_emit_iter_init(hl, rv); break;
  case HRV_ITER_NEXT: out = hl_emit_iter_next(hl, rv); break;
  default:
    out = mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    break;
  }
  if (out == MIR_NONE) return MIR_NONE;
  const bool conv_owned = !(rv->kind == HRV_USE && rv->flag);
  return mir_b_ty(hl->b, out) != dst_ty ? hl_apply_conv(hl, ast, out, conv_owned) : out;
}

bool hl_emit_switch(HirLowerCtx *hl, const HirTerm *t) {
  MirTy sty = MIR_VOID;
  MirValue scrut = hl_load_operand(hl, t->value, false, &sty);
  const MirTyData *sd = mir_ty_data(hl->cx->module, sty);
  if (sd->kind == MK_REF) {
    sty = sd->elem;
    scrut = mir_b_load(hl->b, scrut, sty);
    sd = mir_ty_data(hl->cx->module, sty);
  }
  const bool is_alt = sd->kind == MK_ALT;
  const bool is_opt = is_alt && sd->is_opt;
  const MirValue tag = is_alt ? (is_opt ? mir_b_select(hl->b, mir_b_opt_is_some(hl->b, scrut), mir_b_iconst(hl->b, 1),
                                                       mir_b_iconst(hl->b, 0))
                                        : mir_b_alt_tag(hl->b, scrut))
                              : scrut;
  for (uint32_t i = 0; i < t->narms; i++) {
    const MsArm *arm = t->expr->u.match.arms.ptr[i];
    const MirBlock hit = hl->mblocks[t->arms[i].target];
    if (hl_is_wildcard_arm(hl->cx->program, arm) || i + 1 == t->narms) {
      mir_b_jmp(hl->b, hit);
      return true;
    }
    MirValue eq = MIR_NONE;
    if (is_alt) {
      uint32_t kase = 0;
      if (is_opt) (void)hl_opt_arm_case(hl->cx->program, arm, &kase);
      else kase = ms_facts_ref(hl->facts, arm->id)->index;
      eq = mir_b_icmp(hl->b, MCC_EQ, tag, mir_b_iconst(hl->b, (int64_t)kase));
    } else if (sty == MIR_STR) {
      static const MirParam str2[] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
      const MirValue lit = hl_emit_literal_expr(hl, hl->hfn->module, arm->path, MIR_STR);
      const MirValue a[2] = {scrut, lit};
      eq = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_eq", str2, 2, MIR_BOOL, false), a, 2);
    } else if (sty == MIR_BOOL && arm->path->kind == MS_E_BOOL) {
      eq = arm->path->u.flag ? scrut : mir_b_emit1(hl->b, MOP_Not, scrut, mir_imm_none(), MIR_BOOL);
    } else {
      const MirValue lit = hl_emit_literal_expr(hl, hl->hfn->module, arm->path, sty);
      eq = mir_b_emit2(hl->b, MOP_ICmp, scrut, lit, mir_imm_cc(MCC_EQ), MIR_BOOL);
    }
    const MirBlock next = mir_b_new_block(hl->b);
    mir_b_cond(hl->b, eq, hit, next);
    mir_b_seal_block(hl->b, next);
    mir_b_switch_to(hl->b, next);
  }
  mir_b_jmp(hl->b, hl->mblocks[t->target]);
  return true;
}

void hl_emit_resource_drop(HirLowerCtx *hl, HirPlaceId dst, HirLocal flag_local, uint32_t closer, bool mid_fn) {
  MirBuilder *b = hl->b;
  Lower *cx = hl->cx;
  const MirValue addr = hl_place_addr(hl, dst, NULL);
  MirBlock done = MIR_NONE;
  if (flag_local != HIR_NO_LOCAL) {
    const MirValue f =
        hl->slots[flag_local] != MIR_NONE ? mir_b_load(b, hl->slots[flag_local], MIR_BOOL) : mir_b_use_var(b, hl->vars[flag_local]);
    const MirBlock run = mir_b_new_block(b);
    done = mir_b_new_block(b);
    mir_b_cond(b, f, run, done);
    mir_b_seal_block(b, run);
    mir_b_switch_to(b, run);
  }
  if (dst < hl->hfn->places.len && hl->hfn->places.ptr[dst].proj_len == 0 && hl->res_live != NULL) {
    const HirLocal root = hl->hfn->places.ptr[dst].root;
    if (hl->res_live[root] != MIR_NONE) mir_b_store(b, hl->res_live[root], mir_b_bconst(b, false));
  }
  (void)mir_b_call_rt(b, lower_rt_extern(cx, "msrt_shield_enter", NULL, 0, MIR_VOID, false), NULL, 0);
  const MirFunc *cf = &cx->module->funcs.ptr[closer];
  if (cf->has_slot_result) {
    const MirValue res = mir_b_call1(b, cf->slot_result, addr);
    (void)mir_b_call_rt(b, lower_rt_extern(cx, "msrt_shield_exit", NULL, 0, MIR_VOID, false), NULL, 0);
    hl_emit_unwind_check_dropping(hl, res);
    const MirTy rty = mir_b_ty(b, res);
    uint32_t ralt = 0;
    if (hl->close_err_slot != MIR_NONE && lower_result_def(cx->module, rty, &ralt) &&
        cx->module->alts.ptr[ralt].cases[1].nfields > 0 && cx->module->alts.ptr[ralt].cases[1].fields[0].ty == hl->err_ty) {
      const MirValue is_err = mir_b_icmp(b, MCC_NE, mir_b_alt_tag(b, res), mir_b_iconst(b, 0));
      const MirBlock err_bb = mir_b_new_block(b), ok_bb = mir_b_new_block(b), after = mir_b_new_block(b);
      mir_b_cond(b, is_err, err_bb, ok_bb);
      mir_b_seal_block(b, err_bb);
      mir_b_seal_block(b, ok_bb);
      mir_b_switch_to(b, err_bb);
      const MirValue err = mir_b_alt_get(b, res, ralt, 1, 0, hl->err_ty);
      if (mir_needs_drop(cx->module, rty)) mir_b_forget(b, res);
      if (mid_fn) {
        for (size_t i = hl->hfn->locals.len; i > 0; i--) {
          const size_t k = i - 1;
          if (hl->res_closer[k] == MIR_NONE || hl->res_live[k] == MIR_NONE) continue;
          const MirBlock crun = mir_b_new_block(b), cdone = mir_b_new_block(b);
          mir_b_cond(b, mir_b_load(b, hl->res_live[k], MIR_BOOL), crun, cdone);
          mir_b_seal_block(b, crun);
          mir_b_switch_to(b, crun);
          mir_b_store(b, hl->res_live[k], mir_b_bconst(b, false));
          (void)mir_b_call_rt(b, lower_rt_extern(cx, "msrt_shield_enter", NULL, 0, MIR_VOID, false), NULL, 0);
          (void)mir_b_call1(b, hl->res_closer[k], hl->slots[k]);
          (void)mir_b_call_rt(b, lower_rt_extern(cx, "msrt_shield_exit", NULL, 0, MIR_VOID, false), NULL, 0);
          mir_b_jmp(b, cdone);
          mir_b_seal_block(b, cdone);
          mir_b_switch_to(b, cdone);
        }
        mir_b_ret(b, mir_b_emit(b, MOP_AltNew, &err, 1, mir_imm_case(hl->ret_alt_id, 1), b->func.ret));
      } else {
        const MirValue prev = mir_b_load(b, hl->close_err_slot, hl->opt_err_ty);
        const MirBlock keep_bb = mir_b_new_block(b), drop_bb = mir_b_new_block(b);
        mir_b_cond(b, mir_b_opt_is_some(b, prev), drop_bb, keep_bb);
        mir_b_seal_block(b, keep_bb);
        mir_b_seal_block(b, drop_bb);
        mir_b_switch_to(b, keep_bb);
        mir_b_store(b, hl->close_err_slot, mir_b_opt_some(b, err, hl->opt_err_ty));
        mir_b_jmp(b, after);
        mir_b_switch_to(b, drop_bb);
        if (mir_needs_drop(cx->module, hl->err_ty)) mir_b_drop(b, err);
        mir_b_jmp(b, after);
      }
      mir_b_switch_to(b, ok_bb);
      if (mir_needs_drop(cx->module, rty)) mir_b_drop(b, res);
      mir_b_jmp(b, after);
      mir_b_seal_block(b, after);
      mir_b_switch_to(b, after);
    } else {
      lower_close_check(b, res);
      hl_emit_unwind_check(hl);
    }
  } else {
    (void)mir_b_call1(b, closer, addr);
    (void)mir_b_call_rt(b, lower_rt_extern(cx, "msrt_shield_exit", NULL, 0, MIR_VOID, false), NULL, 0);
    hl_emit_unwind_check(hl);
  }
  if (done != MIR_NONE) {
    mir_b_jmp(b, done);
    mir_b_seal_block(b, done);
    mir_b_switch_to(b, done);
  }
}

MirValue hl_emit_return_with_close_err(HirLowerCtx *hl, MirValue rv, MirTy ret_ty) {
  if (hl->close_err_slot == MIR_NONE) return rv;
  MirBuilder *b = hl->b;
  const MirValue ce = mir_b_load(b, hl->close_err_slot, hl->opt_err_ty);
  const MirBlock has_ce = mir_b_new_block(b), no_ce = mir_b_new_block(b), join = mir_b_new_block(b);
  const MirValue out = mir_b_add_block_param(b, join, ret_ty, MM_MOVE);
  mir_b_cond(b, mir_b_opt_is_some(b, ce), has_ce, no_ce);
  mir_b_seal_block(b, has_ce);
  mir_b_seal_block(b, no_ce);
  mir_b_switch_to(b, has_ce);
  const MirValue err = mir_b_opt_get(b, ce, hl->err_ty);
  const MirBlock use_ce = mir_b_new_block(b), keep_rv = mir_b_new_block(b);
  mir_b_cond(b, mir_b_icmp(b, MCC_EQ, mir_b_alt_tag(b, rv), mir_b_iconst(b, 0)), use_ce, keep_rv);
  mir_b_seal_block(b, use_ce);
  mir_b_seal_block(b, keep_rv);
  mir_b_switch_to(b, use_ce);
  if (mir_needs_drop(hl->cx->module, ret_ty)) mir_b_drop(b, rv);
  const MirValue wrapped = mir_b_emit(b, MOP_AltNew, &err, 1, mir_imm_case(hl->ret_alt_id, 1), ret_ty);
  mir_b_br(b, join, &wrapped, 1);
  mir_b_switch_to(b, keep_rv);
  if (mir_needs_drop(hl->cx->module, hl->err_ty)) mir_b_drop(b, err);
  mir_b_br(b, join, &rv, 1);
  mir_b_switch_to(b, no_ce);
  mir_b_br(b, join, &rv, 1);
  mir_b_seal_block(b, join);
  mir_b_switch_to(b, join);
  return out;
}
