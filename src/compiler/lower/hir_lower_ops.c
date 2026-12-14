/* compiler/lower/hir_lower_ops.c: HIR rvalue, conversion, call/method, and match/switch MIR emission. */
#include <stdlib.h>
#include "base/alloc.h"
#include "base/float_parse.h"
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

static bool hl_is_buf_ty(const MirModule *m, MirTy ty) {
  const MirTyData *d = ty != MIR_NONE ? mir_ty_data(m, ty) : NULL;
  if (d == NULL || d->kind != MK_TYPE) return false;
  const MirTypeDef *td = &m->type_defs.ptr[d->id];
  if (td->nfields != 3) return false;
  const MirTyData *f0 = mir_ty_data(m, td->fields[0].ty);
  return f0 != NULL && f0->is_opt && f0->elem == MIR_PTR && td->fields[1].ty == MIR_UINT64 && td->fields[2].ty == MIR_UINT64;
}

static bool hl_is_table_ty(const MirModule *m, MirTy ty) {
  const MirTyData *d = ty != MIR_NONE ? mir_ty_data(m, ty) : NULL;
  if (d == NULL || d->kind != MK_TYPE) return false;
  const MirTypeDef *td = &m->type_defs.ptr[d->id];
  if (td->nfields != 6) return false;
  const MirTyData *f0 = mir_ty_data(m, td->fields[0].ty), *f1 = mir_ty_data(m, td->fields[1].ty);
  return f0 != NULL && f0->is_opt && f0->elem == MIR_PTR && f1 != NULL && f1->is_opt && f1->elem == MIR_PTR &&
         td->fields[2].ty == MIR_UINT64 && td->fields[3].ty == MIR_UINT64 && td->fields[4].ty == MIR_UINT64 &&
         td->fields[5].ty == MIR_UINT64;
}

static uint32_t hl_find_unit_case(const MirModule *m, const MsNames *names, uint32_t alt_id, MsName name) {
  const MsSpan want = ms_names_span(names, name);
  const MirAltDef *ad = &m->alts.ptr[alt_id];
  for (uint32_t i = 0; i < ad->ncases; i++) {
    if (ad->cases[i].nfields == 0 && ms_span_equal(ms_names_span(&m->names, ad->cases[i].name), want)) return i;
  }
  return MIR_NONE;
}

static bool hl_is_null_expr(const MsNames *names, const MsExpr *e) {
  return e != NULL && (e->kind == MS_E_VOID || (e->kind == MS_E_NAME && ms_span_is_text(ms_names_span(names, e->u.sym), "null")));
}

static bool hl_is_null_ptr_call(const MsNames *names, const MsExpr *e) {
  if (e->kind != MS_E_CALL || e->u.call.args.len != 0 || e->u.call.callee == NULL) return false;
  const MsExpr *cal = e->u.call.callee;
  if (cal->kind == MS_E_INDEX) cal = cal->u.bin.left;
  if (cal->kind == MS_E_NAME) return ms_span_is_text(ms_names_span(names, cal->u.sym), "null_ptr");
  if (cal->kind == MS_E_MEMBER) return ms_span_is_text(ms_names_span(names, cal->u.member.name), "null_ptr");
  return false;
}

bool hl_literal_expr_supported(Lower *cx, const MsExpr *e, MirTy dst_ty) {
  const MirTyData *d = mir_ty_data(cx->module, dst_ty);
  if (e == NULL) return dst_ty == MIR_VOID || (d != NULL && d->is_opt);
  if (e->kind == MS_E_NUMBER) return mir_is_scalar(cx->module, dst_ty);
  if (e->kind == MS_E_UNARY && e->op == MS_U_NEG && e->u.bin.left != NULL && e->u.bin.left->kind == MS_E_NUMBER) {
    return mir_is_scalar(cx->module, dst_ty);
  }
  if (e->kind == MS_E_BOOL) return dst_ty == MIR_BOOL;
  if (e->kind == MS_E_VOID) return dst_ty == MIR_VOID || dst_ty == MIR_PTR || (d != NULL && d->is_opt);
  if (e->kind == MS_E_NAME && ms_span_is_text(ms_names_span(cx->program->names, e->u.sym), "null")) {
    return d != NULL && d->is_opt;
  }
  if (e->kind == MS_E_MEMBER && d != NULL && d->kind == MK_ALT && !d->is_opt) {
    return hl_find_unit_case(cx->module, cx->program->names, d->id, e->u.member.name) != MIR_NONE;
  }
  if (e->kind == MS_E_LIST) {
    MirTy elem = MIR_NONE;
    if (!mir_ty_is_list(cx->module, dst_ty, &elem)) return false;
    for (uint32_t i = 0; i < e->u.list.len; i++) {
      if (!hl_literal_expr_supported(cx, e->u.list.ptr[i], elem)) return false;
    }
    return true;
  }
  if (e->kind == MS_E_MAP && e->u.map.len == 0) return mir_ty_is_map_or_set(cx->module, dst_ty);
  if (e->kind == MS_E_CALL && e->u.call.args.len == 0) {
    if (d != NULL && d->is_opt && d->elem == MIR_PTR && hl_is_null_ptr_call(cx->program->names, e)) return true;
    if (d != NULL && d->kind == MK_TYPE &&
        (cx->module->type_defs.ptr[d->id].bytes || mir_ty_is_list(cx->module, dst_ty, NULL) ||
         mir_ty_is_map_or_set(cx->module, dst_ty) || hl_is_buf_ty(cx->module, dst_ty) || hl_is_table_ty(cx->module, dst_ty))) {
      return true;
    }
  }
  if (e->kind == MS_E_TEXT && dst_ty == MIR_STR) {
    for (uint32_t i = 0; i < e->u.text.len; i++) {
      if (e->u.text.ptr[i].expr != NULL) return false;
    }
    return true;
  }
  if (d != NULL && d->is_opt) return hl_literal_expr_supported(cx, e, d->elem);
  return false;
}

static bool hl_const_literal_supported(Lower *cx, const MsRef *ref, MirTy dst_ty) {
  return hl_literal_expr_supported(cx, hl_const_expr(cx, ref), dst_ty);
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
    if (c->kind != MS_CONV_DEREF) {
      const MirTy from = lower_type(hl->cx, hl->subst, c->from);
      if (from != MIR_NONE) val = hl_coerce_ref(hl, val, from, want_owned);
    }
    if (c->kind == MS_CONV_UINT_INDEX) {
      val = mir_b_emit1(hl->b, MOP_Conv, val, mir_imm_none(), MIR_INT);
    } else if (c->kind == MS_CONV_OPTIONAL_WRAP) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      if (mir_b_ty(hl->b, val) != to) {
        MirValue inner = val;
        if (!want_owned && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, inner))) {
          inner = mir_b_clone(hl->b, inner, mir_b_ty(hl->b, inner));
        }
        val = mir_b_opt_some(hl->b, inner, to);
      }
    } else if (c->kind == MS_CONV_NARROW) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      if (mir_b_ty(hl->b, val) != to) {
        MirValue inner = mir_b_opt_get(hl->b, val, to);
        if (want_owned && mir_needs_drop(hl->cx->module, to)) inner = mir_b_clone(hl->b, inner, to);
        val = inner;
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
      if (pty != MIR_STR && pty != MIR_INT && pty != MIR_UINT64 && pty != MIR_BOOL) return false;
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
    if (rv.op == MS_U_NEG && !hl_ty_is_float(ty) && !hl_ty_is_int_or_bool(cx->module, ty)) return false;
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
    return (d != NULL && d->kind == MK_TYPE && cx->module->type_defs.ptr[d->id].bytes) ||
           mir_ty_is_list(cx->module, ity, NULL);
  }
  case HRV_ITER_INIT:
  case HRV_ITER_NEXT:
    return hl_conv_supported(cx, facts, subst, rv.a.ast) &&
           hl_iter_resolve(cx, facts, subst, rv.expr, NULL, NULL, NULL, NULL);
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
        if (arm->bare || !hl_literal_expr_supported(cx, arm->path, sty)) return false;
      }
    } else if (i + 1 != t->narms) {
      return false;
    }
  }
  return true;
}

static MirValue hl_emit_number(HirLowerCtx *hl, const MsExpr *expr, MirTy ty, bool negate) {
  const MsSpan text = ms_names_span(hl->cx->program->names, expr->u.sym);
  if (hl_ty_is_float(ty)) {
    MsStrBuild clean = ms_strbuild_new();
    for (size_t i = 0; i < text.len; i++) {
      if (text.ptr[i] != '_') ms_strbuild_append_byte(&clean, text.ptr[i]);
    }
    double val = 0;
    (void)ms_parse_float(ms_strbuild_span(&clean), &val);
    ms_strbuild_free(&clean);
    if (negate) val = -val;
    if (ty == MIR_FLOAT32) val = (double)(float)val;
    MirImm imm = {.tag = MI_FLOAT};
    __builtin_memcpy(&imm.i, &val, sizeof val);
    return mir_b_emit0(hl->b, MOP_Const, imm, ty);
  }
  uint64_t bits = 0;
  (void)fn_number_bits(text, &bits);
  if (negate) bits = 0u - bits;
  return ty == MIR_INT ? mir_b_iconst(hl->b, (int64_t)bits) : mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)bits), ty);
}

static MirValue hl_emit_text(HirLowerCtx *hl, const MsExpr *expr) {
  if (expr->u.text.len == 0) return mir_b_str_lit(hl->b, ms_span_of_text(""));
  if (expr->u.text.len == 1) return mir_b_str_lit(hl->b, expr->u.text.ptr[0].lit);
  MsStrBuild sb = ms_strbuild_new();
  for (uint32_t i = 0; i < expr->u.text.len; i++) ms_strbuild_append(&sb, expr->u.text.ptr[i].lit);
  const MirValue v = mir_b_str_lit(hl->b, ms_strbuild_span(&sb));
  ms_strbuild_free(&sb);
  return v;
}

static MirValue hl_call_join(HirLowerCtx *hl, const char *name_text, const MirTy *params, uint32_t nparams,
                             const MirValue *args, MirRole role) {
  MirParam *wanted = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t i = 0; i < nparams; i++) wanted[i] = (MirParam){params[i], (uint8_t)MM_BORROW};
  const MirExtern def = {.name = mir_name(hl->cx->module, ms_span_of_text(name_text)),
                         .params = wanted, .nparams = nparams, .ret = MIR_STR,
                         .fresh = true, .leaf = true, .role = (uint8_t)role};
  return mir_b_call_rt(hl->b, mir_extern_intern(hl->cx->module, &def), args, nparams);
}

static MirValue hl_emit_make_text(HirLowerCtx *hl, const HirRvalue *rv) {
  const uint32_t total = rv->expr->u.text.len;
  if (total == 0) return mir_b_str_lit(hl->b, ms_span_of_text(""));
  MirTy stack_tys[16], *tys = total <= 16 ? stack_tys : ms_alloc(total * sizeof *tys);
  MirValue stack_vals[16], *vals = total <= 16 ? stack_vals : ms_alloc(total * sizeof *vals);
  bool any_int = false;
  uint32_t arg_at = 0;
  for (uint32_t i = 0; i < total; i++) {
    const MsTextPart part = rv->expr->u.text.ptr[i];
    if (part.expr == NULL) {
      vals[i] = mir_b_str_lit(hl->b, part.lit);
      tys[i] = MIR_STR;
      continue;
    }
    const HirOperand op = rv->args[arg_at++];
    MirTy pty = MIR_VOID;
    MirValue pv = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, &pty), false);
    pty = mir_b_ty(hl->b, pv);
    const MirTyData *pvd = mir_ty_data(hl->cx->module, pty);
    if (pvd != NULL && pvd->kind == MK_REF) {
      pty = pvd->elem;
      pv = mir_b_load(hl->b, pv, pty);
    }
    if (pty == MIR_BOOL) {
      const MirBlock tbb = mir_b_new_block(hl->b);
      const MirBlock fbb = mir_b_new_block(hl->b);
      const MirBlock jbb = mir_b_new_block(hl->b);
      const MirValue joined = mir_b_add_block_param(hl->b, jbb, MIR_STR, MM_BORROW);
      mir_b_cond(hl->b, pv, tbb, fbb);
      mir_b_seal_block(hl->b, tbb);
      mir_b_seal_block(hl->b, fbb);
      mir_b_switch_to(hl->b, tbb);
      const MirValue ts = mir_b_str_lit(hl->b, ms_span_of_text("true"));
      mir_b_br(hl->b, jbb, &ts, 1);
      mir_b_switch_to(hl->b, fbb);
      const MirValue fs = mir_b_str_lit(hl->b, ms_span_of_text("false"));
      mir_b_br(hl->b, jbb, &fs, 1);
      mir_b_seal_block(hl->b, jbb);
      mir_b_switch_to(hl->b, jbb);
      pv = joined;
      pty = MIR_STR;
    }
    if (pty != MIR_STR) any_int = true;
    vals[i] = pv;
    tys[i] = pty;
  }
  MirValue res = MIR_NONE;
  if (total == 1 && any_int) {
    res = hl_call_join(hl, tys[0] == MIR_UINT64 ? "msrt_uint_to_string" : "msrt_int_to_string", tys, 1, vals, MR_NONE);
  } else if (total == 1) {
    res = mir_b_clone(hl->b, vals[0], MIR_STR);
  } else if (total == 2 && !any_int) {
    res = hl_call_join(hl, "msrt_string_concat", tys, 2, vals, MR_STRING_CONCAT);
  } else {
    res = hl_call_join(hl, "msrt_string_join", tys, total, vals, MR_STRING_JOIN);
  }
  if (tys != stack_tys) ms_free(tys);
  if (vals != stack_vals) ms_free(vals);
  return res;
}

MirValue hl_emit_literal_expr(HirLowerCtx *hl, const MsExpr *e, MirTy dst_ty) {
  const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
  if (e == NULL) {
    return dst_ty == MIR_VOID ? mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID) : mir_b_opt_none(hl->b, dst_ty);
  }
  if (e->kind == MS_E_VOID) {
    if (dst_ty == MIR_VOID) return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    if (dst_ty == MIR_PTR) return mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_PTR);
    return mir_b_opt_none(hl->b, dst_ty);
  }
  if (e->kind == MS_E_NAME && ms_span_is_text(ms_names_span(hl->cx->program->names, e->u.sym), "null")) {
    return mir_b_opt_none(hl->b, dst_ty);
  }
  if (e->kind == MS_E_CALL && e->u.call.args.len == 0 && d != NULL && d->is_opt && d->elem == MIR_PTR &&
      hl_is_null_ptr_call(hl->cx->program->names, e)) {
    return mir_b_opt_none(hl->b, dst_ty);
  }
  if (d != NULL && d->is_opt) return mir_b_opt_some(hl->b, hl_emit_literal_expr(hl, e, d->elem), dst_ty);
  if (e->kind == MS_E_NUMBER) return hl_emit_number(hl, e, dst_ty, false);
  if (e->kind == MS_E_UNARY) return hl_emit_number(hl, e->u.bin.left, dst_ty, true);
  if (e->kind == MS_E_BOOL) return mir_b_bconst(hl->b, e->u.flag);
  if (e->kind == MS_E_MEMBER && d != NULL && d->kind == MK_ALT && !d->is_opt) {
    const uint32_t ci = hl_find_unit_case(hl->cx->module, hl->cx->program->names, d->id, e->u.member.name);
    return mir_b_emit(hl->b, MOP_AltNew, NULL, 0, mir_imm_case(d->id, ci), dst_ty);
  }
  if (e->kind == MS_E_LIST) {
    if (e->u.list.len == 0) return hl_emit_empty_seq(hl, dst_ty);
    MirTy elem = MIR_NONE;
    (void)mir_ty_is_list(hl->cx->module, dst_ty, &elem);
    const uint32_t lid = d->id;
    const MirTy buf_ty = hl->cx->module->type_defs.ptr[lid].fields[0].ty;
    const uint32_t bid = mir_ty_data(hl->cx->module, buf_ty)->id;
    const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bid];
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const uint32_t sz = mir_type_mem(&l, elem).size;
    mir_layouts_free(&l);
    const MirValue bytes = mir_b_iconst(hl->b, (int64_t)((uint64_t)e->u.list.len * (sz > 0 ? sz : 1)));
    static const MirParam ap[] = {{MIR_INT, (uint8_t)MM_BORROW}};
    const MirValue raw = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_alloc", ap, 1, MIR_PTR, false), &bytes, 1);
    for (uint32_t i = 0; i < e->u.list.len; i++) {
      MirValue v = hl_emit_literal_expr(hl, e->u.list.ptr[i], elem);
      if (elem == MIR_STR) v = mir_b_clone(hl->b, v, MIR_STR);
      const MirValue off = mir_b_iconst(hl->b, (int64_t)((uint64_t)i * (sz > 0 ? sz : 1)));
      const MirValue ep = i == 0 ? raw : mir_b_emit2(hl->b, MOP_PtrAdd, raw, off, mir_imm_none(), MIR_PTR);
      if (mir_needs_drop(hl->cx->module, elem)) mir_b_put(hl->b, ep, v);
      else mir_b_store(hl->b, ep, v);
    }
    const MirValue n = mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)e->u.list.len), bdef->fields[1].ty);
    const MirValue bf[3] = {mir_b_opt_some(hl->b, raw, bdef->fields[0].ty), n, n};
    const MirValue buf = mir_b_emit(hl->b, MOP_TypeNew, bf, 3, mir_imm_type(bid), buf_ty);
    return mir_b_emit(hl->b, MOP_TypeNew, &buf, 1, mir_imm_type(lid), dst_ty);
  }
  if (e->kind == MS_E_MAP && e->u.map.len == 0) return hl_emit_empty_map(hl, dst_ty);
  if (e->kind == MS_E_CALL && e->u.call.args.len == 0) {
    if (hl_is_buf_ty(hl->cx->module, dst_ty)) return hl_emit_empty_buf(hl, dst_ty);
    if (hl_is_table_ty(hl->cx->module, dst_ty)) return hl_emit_empty_table(hl, dst_ty);
    return mir_ty_is_map_or_set(hl->cx->module, dst_ty) ? hl_emit_empty_map(hl, dst_ty) : hl_emit_empty_seq(hl, dst_ty);
  }
  return hl_emit_text(hl, e);
}

MirValue hl_emit_rvalue(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty, MsNode ast) {
  MirValue out = MIR_NONE;
  switch ((HirRvalueKind)rv->kind) {
  case HRV_USE: {
    const MirTyData *dd = dst_ty != MIR_NONE ? mir_ty_data(hl->cx->module, dst_ty) : NULL;
    bool res_view = false;
    if (rv->a.place < hl->hfn->places.len && hl->hfn->places.ptr[rv->a.place].proj_len == 0 &&
        hl->borrowed_local != NULL && hl->borrowed_local[hl->hfn->places.ptr[rv->a.place].root] != 0) {
      const MsTy raw = hl->hfn->places.ptr[rv->a.place].ty;
      const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&hl->cx->program->types, raw, hl->subst->vars, hl->subst->args, hl->subst->count) : MS_TY_NONE;
      res_view = ct != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, ct);
    }
    const bool want = !rv->flag && !res_view && !(dd != NULL && dd->kind == MK_FN && rv->a.mode != HIR_MOVE);
    MirValue val = hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, want, NULL), want);
    const MirTy vty = mir_b_ty(hl->b, val);
    const MirTyData *vd = vty != MIR_NONE ? mir_ty_data(hl->cx->module, vty) : NULL;
    if (vty == MIR_PTR && dst_ty != MIR_PTR && dst_ty != MIR_VOID) {
      if (dd != NULL && dd->kind == MK_REF) val = mir_b_emit1(hl->b, MOP_Conv, val, mir_imm_none(), dst_ty);
      else {
        val = mir_b_load(hl->b, val, dst_ty);
        if (want && mir_needs_drop(hl->cx->module, dst_ty)) val = mir_b_clone(hl->b, val, dst_ty);
      }
    } else if (vd != NULL && vd->is_opt && (dst_ty == vd->elem || (dd != NULL && dd->kind == MK_REF && dd->elem == vd->elem))) {
      val = mir_b_opt_get(hl->b, val, vd->elem);
      if (dd != NULL && dd->kind == MK_REF) {
        const MirValue tmp = mir_b_slot(hl->b, vd->elem);
        mir_b_store(hl->b, tmp, val);
        val = mir_b_emit1(hl->b, MOP_Conv, tmp, mir_imm_none(), dst_ty);
      } else if (want && mir_needs_drop(hl->cx->module, vd->elem)) {
        val = mir_b_clone(hl->b, val, vd->elem);
      }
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
      out = hl_emit_literal_expr(hl, hl_const_expr(hl->cx, ref), dst_ty);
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
    if (rv->op == MS_U_PLUS) out = v;
    else if (rv->op == MS_U_NOT) out = mir_b_emit1(hl->b, MOP_Not, v, mir_imm_none(), MIR_BOOL);
    else if (rv->op == MS_U_BITNOT) {
      const int64_t mask = ty == MIR_UINT8 ? 0xff : ty == MIR_UINT16 ? 0xffff : ty == MIR_UINT32 ? 0xffffffffLL : -1;
      out = mir_b_emit2(hl->b, MOP_Xor, v, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(mask), ty), mir_imm_none(), ty);
    }
    else if (hl_ty_is_float(ty)) out = mir_b_emit1(hl->b, MOP_FUn, v, mir_imm_kind(MFU_NEG), ty);
    else {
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
    if (rv->op == MS_B_EQ || rv->op == MS_B_NE) {
      const bool r_null = rv->expr != NULL && rv->expr->kind == MS_E_BINARY && hl_is_null_expr(hl->cx->program->names, rv->expr->u.bin.right);
      const bool l_null = rv->expr != NULL && rv->expr->kind == MS_E_BINARY && hl_is_null_expr(hl->cx->program->names, rv->expr->u.bin.left);
      if ((r_null && mir_ty_data(hl->cx->module, lty)->is_opt) || (l_null && mir_ty_data(hl->cx->module, rty)->is_opt)) {
        const MirValue some = mir_b_opt_is_some(hl->b, r_null ? lhs : rhs);
        out = rv->op == MS_B_NE ? some : mir_b_emit1(hl->b, MOP_Not, some, mir_imm_none(), MIR_BOOL);
        break;
      }
      if (lty == MIR_VOID) { out = mir_b_bconst(hl->b, rv->op == MS_B_EQ); break; }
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
    const HirBinOp *bo = find_hir_binop((MsBinaryOp)rv->op);
    if (lty == MIR_STR) {
      static const MirParam str2[] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
      const MirValue a[2] = {lhs, rhs};
      if (rv->op == MS_B_ADD) {
        out = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_concat", str2, 2, MIR_STR, false), a, 2);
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
  return mir_b_ty(hl->b, out) != dst_ty ? hl_apply_conv(hl, ast, out, true) : out;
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
      const MirValue lit = hl_emit_literal_expr(hl, arm->path, MIR_STR);
      const MirValue a[2] = {scrut, lit};
      eq = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_eq", str2, 2, MIR_BOOL, false), a, 2);
    } else if (sty == MIR_BOOL && arm->path->kind == MS_E_BOOL) {
      eq = arm->path->u.flag ? scrut : mir_b_emit1(hl->b, MOP_Not, scrut, mir_imm_none(), MIR_BOOL);
    } else {
      const MirValue lit = hl_emit_literal_expr(hl, arm->path, sty);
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
