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

static bool hl_literal_expr_supported(Lower *cx, const MsExpr *e, MirTy dst_ty) {
  if (e == NULL) return false;
  if (e->kind == MS_E_NUMBER) return mir_is_scalar(cx->module, dst_ty);
  if (e->kind == MS_E_UNARY && e->op == MS_U_NEG && e->u.bin.left != NULL && e->u.bin.left->kind == MS_E_NUMBER) {
    return mir_is_scalar(cx->module, dst_ty);
  }
  if (e->kind == MS_E_BOOL) return dst_ty == MIR_BOOL;
  if (e->kind == MS_E_VOID) {
    const MirTyData *d = mir_ty_data(cx->module, dst_ty);
    return dst_ty == MIR_VOID || dst_ty == MIR_PTR || (d != NULL && d->is_opt);
  }
  if (e->kind == MS_E_TEXT && dst_ty == MIR_STR) {
    for (uint32_t i = 0; i < e->u.text.len; i++) {
      if (e->u.text.ptr[i].expr != NULL) return false;
    }
    return true;
  }
  return false;
}

static const MsExpr *hl_default_expr(Lower *cx, const MsCall *call, uint32_t param_idx) {
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_FN && param_idx < decl->u.fn.params.len) {
      return decl->u.fn.params.ptr[param_idx]->def;
    }
  } else if (call->callee.kind == MS_REF_METHOD && param_idx > 0) {
    const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
    if (entry != NULL && entry->source != NULL && param_idx - 1 < entry->source->func.params.len) {
      return entry->source->func.params.ptr[param_idx - 1]->def;
    }
  }
  return NULL;
}

static bool hl_const_literal_supported(Lower *cx, const MsRef *ref, MirTy dst_ty) {
  return hl_literal_expr_supported(cx, hl_const_expr(cx, ref), dst_ty);
}

bool hl_conv_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, MsNode node) {
  if (node == 0) return true;
  const MsConversion *c = ms_facts_conversion(facts, node);
  if (c == NULL) return true;
  for (size_t i = 0; i < facts->conversions.len; i++) {
    const MsConversion *other = &facts->conversions.ptr[i];
    if (other->node == node && other != c) return false;
  }
  if (c->kind == MS_CONV_UINT_INDEX) return true;
  if (c->kind == MS_CONV_OPTIONAL_WRAP) {
    const MsTy payload = ms_ty_arg_count(&cx->program->types, c->to) > 0 ? ms_ty_args(&cx->program->types, c->to)[0] : MS_TY_NONE;
    if (payload != c->from) return false;
    return lower_type(cx, subst, c->to) != MIR_NONE && lower_type(cx, subst, c->from) != MIR_NONE;
  }
  if (c->kind == MS_CONV_NARROW) {
    return lower_type(cx, subst, c->to) != MIR_NONE;
  }
  return false;
}

MirValue hl_apply_conv(HirLowerCtx *hl, MsNode node, MirValue val, bool want_owned) {
  if (node == 0) return val;
  const MsConversion *c = ms_facts_conversion(hl->facts, node);
  if (c == NULL) return val;
  if (c->kind == MS_CONV_UINT_INDEX) {
    return mir_b_emit1(hl->b, MOP_Conv, val, mir_imm_none(), MIR_INT);
  }
  if (c->kind == MS_CONV_OPTIONAL_WRAP) {
    const MirTy to = lower_type(hl->cx, hl->subst, c->to);
    if (mir_b_ty(hl->b, val) == to) return val;
    MirValue inner = val;
    if (!want_owned && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, inner))) {
      inner = mir_b_clone(hl->b, inner, mir_b_ty(hl->b, inner));
    }
    return mir_b_opt_some(hl->b, inner, to);
  }
  if (c->kind == MS_CONV_NARROW) {
    const MirTy to = lower_type(hl->cx, hl->subst, c->to);
    if (mir_b_ty(hl->b, val) == to) return val;
    MirValue inner = mir_b_opt_get(hl->b, val, to);
    if (want_owned && mir_needs_drop(hl->cx->module, to)) inner = mir_b_clone(hl->b, inner, to);
    return inner;
  }
  return val;
}

static bool is_len_or_empty_method(const MsCheckProgram *prog, const MsMethodEntry *entry, bool *is_empty_out) {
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

bool hl_rvalue_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                         MirTy recv_mty, const HirStmt *s) {
  if (!hl_conv_supported(cx, facts, subst, s->ast)) return false;
  const HirRvalue rv = s->rvalue;
  switch ((HirRvalueKind)rv.kind) {
  case HRV_USE:
    return hl_conv_supported(cx, facts, subst, rv.a.ast);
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
      const MirTy pty = hl_place_mty(cx, subst, hfn, rv.args[i].place, recv_mty);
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
  case HRV_REF: {
    const MsRef *ref = ms_facts_ref(facts, rv.ref_id);
    if (ref == NULL) return false;
    if (ref->kind == MS_REF_CASE) {
      const MirTy ty = hl_place_mty(cx, subst, hfn, s->dst, recv_mty);
      const MirTyData *d = mir_ty_data(cx->module, ty);
      return d != NULL && (d->kind == MK_ALT || d->kind == MK_FN);
    }
    if (ref->kind == MS_REF_CONSTANT) {
      return hl_const_literal_supported(cx, ref, hl_place_mty(cx, subst, hfn, s->dst, recv_mty));
    }
    return ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_TYPE || ref->kind == MS_REF_METHOD ||
           ref->kind == MS_REF_NATIVE;
  }
  case HRV_UNARY: {
    const MirTy ty = hl_place_mty(cx, subst, hfn, s->dst, recv_mty);
    if (rv.op == MS_U_NEG && !hl_ty_is_float(ty) && !hl_ty_is_int_or_bool(cx->module, ty)) return false;
    if (rv.op == MS_U_NOT && ty != MIR_BOOL) return false;
    return rv.op == MS_U_NEG || rv.op == MS_U_NOT || rv.op == MS_U_BITNOT || rv.op == MS_U_PLUS;
  }
  case HRV_BINARY: {
    const MirTy lty = hl_place_mty(cx, subst, hfn, rv.a.place, recv_mty);
    const MirTy rty = hl_place_mty(cx, subst, hfn, rv.b.place, recv_mty);
    if (lty != rty) return false;
    if (rv.op == MS_B_SHL || rv.op == MS_B_SHR || rv.op == MS_B_USHR) return lty == MIR_INT;
    const HirBinOp *bo = find_hir_binop((MsBinaryOp)rv.op);
    if (bo == NULL) return false;
    if (hl_ty_is_float(lty)) return bo->compare || bo->fop != 0;
    if (lty == MIR_STR) return rv.op == MS_B_ADD || rv.op == MS_B_EQ || rv.op == MS_B_NE;
    return hl_ty_is_int_or_bool(cx->module, lty);
  }
  case HRV_TAG: {
    const MirTy ity = hl_place_mty(cx, subst, hfn, rv.a.place, recv_mty);
    const MirTyData *d = ity != MIR_NONE ? mir_ty_data(cx->module, ity) : NULL;
    return d != NULL && d->kind == MK_ALT;
  }
  case HRV_LEN: {
    const MirTy ity = hl_place_mty(cx, subst, hfn, rv.a.place, recv_mty);
    const MirTyData *d = ity != MIR_NONE ? mir_ty_data(cx->module, ity) : NULL;
    return (d != NULL && d->kind == MK_TYPE && cx->module->type_defs.ptr[d->id].bytes) ||
           mir_ty_is_list(cx->module, ity, NULL);
  }
  default:
    return false;
  }
}

typedef enum HlNativeKind { HLN_NONE, HLN_LEN, HLN_EMPTY } HlNativeKind;

static HlNativeKind classify_native_call(Lower *cx, const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty,
                                         const HirTerm *t) {
  if (t->expr == NULL || t->expr->kind != MS_E_CALL || t->expr->u.call.callee == NULL ||
      t->expr->u.call.callee->kind != MS_E_MEMBER || t->nargs != 1) {
    return HLN_NONE;
  }
  const MirTy rty = hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty);
  const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(cx->module, rty) : NULL;
  const bool is_seq = (rd != NULL && rd->kind == MK_TYPE && cx->module->type_defs.ptr[rd->id].bytes) ||
                      mir_ty_is_list(cx->module, rty, NULL);
  if (rty != MIR_STR && !is_seq) return HLN_NONE;
  const MsSpan nm = ms_names_span(cx->program->names, t->expr->u.call.callee->u.member.name);
  if (ms_span_is_text(nm, "length")) return HLN_LEN;
  if (ms_span_is_text(nm, "is_empty")) return HLN_EMPTY;
  return HLN_NONE;
}

static bool hl_is_raw_buf_fn(const Lower *cx, MsSymbolId sym) {
  if (sym == 0) return false;
  const MsSpan mod = ms_names_span(cx->program->names, cx->program->modules.ptr[cx->program->symbols.ptr[sym].module].id);
  return ms_span_is_text(mod, "@std/internal/runtime/buf.ms");
}

bool hl_call_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                       MirTy recv_mty, const HirTerm *t) {
  if (t->expr == NULL) return false;
  const MsCall *call = ms_facts_call(facts, t->ast);
  if (call == NULL) return false;
  uint32_t written = 0;
  for (uint32_t i = 0; i < call->arg_count; i++) {
    if (call->args[i].source == MS_ARG_WRITTEN) {
      written++;
      if (!hl_conv_supported(cx, facts, subst, call->args[i].node.node)) return false;
    } else if (call->args[i].source == MS_ARG_DEFAULT) {
      const MsExpr *def = hl_default_expr(cx, call, i);
      const MsTy pty = call->callee_ty != MS_TY_NONE && i < ms_ty_param_count(&cx->program->types, call->callee_ty)
                           ? ms_ty_params(&cx->program->types, call->callee_ty)[i].ty
                           : MS_TY_NONE;
      const MirTy mty = pty != MS_TY_NONE ? lower_type(cx, subst, pty) : MIR_NONE;
      if (mty == MIR_NONE || !hl_literal_expr_supported(cx, def, mty)) return false;
    } else {
      return false;
    }
  }
  if (written != t->nargs) return false;
  if (!hl_conv_supported(cx, facts, subst, t->ast)) return false;
  if (call->callee.kind == MS_REF_CASE) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    return d != NULL && d->kind == MK_ALT && call->arg_count == t->nargs;
  }
  if (call->constructor) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    return d != NULL && d->kind == MK_TYPE && !cx->module->type_defs.ptr[d->id].c_union &&
           cx->module->type_defs.ptr[d->id].nfields == call->arg_count && call->arg_count == t->nargs;
  }
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    if (sym == 0) return false;
    const MsDecl *decl = cx->program->symbols.ptr[sym].decl;
    if (decl == NULL || decl->kind != MS_D_FN || decl->u.fn.external) return false;
    if (decl->u.fn.deferred) {
      if (!hl_is_raw_buf_fn(cx, sym) || call->type_arg_count != 1 || call->arg_count != t->nargs) return false;
      const MsSpan nm = ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name);
      return (ms_span_is_text(nm, "buf_elem_size") && t->nargs == 0) ||
             ((ms_span_is_text(nm, "buf_slot_at") || ms_span_is_text(nm, "buf_view_at")) && t->nargs == 3) ||
             ((ms_span_is_text(nm, "buf_take_slot") || ms_span_is_text(nm, "buf_slot_hash") ||
               ms_span_is_text(nm, "buf_clone_val")) &&
              t->nargs == 1) ||
             (ms_span_is_text(nm, "buf_put_slot") && t->nargs == 2);
    }
    return decl->u.fn.body.len > 0;
  }
  if (call->callee.kind == MS_REF_NATIVE) {
    return call->arg_count == t->nargs && classify_native_call(cx, subst, hfn, recv_mty, t) != HLN_NONE;
  }
  if (call->callee.kind == MS_REF_METHOD && t->nargs >= 1) {
    const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
    if (entry == NULL || entry->source == NULL) return false;
    const MirTy rty = hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty);
    const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(cx->module, rty) : NULL;
    const bool is_seq = (rd != NULL && rd->kind == MK_TYPE && cx->module->type_defs.ptr[rd->id].bytes) ||
                        mir_ty_is_list(cx->module, rty, NULL);
    if (entry->source->func.external) {
      if (!entry->source->mutating && t->nargs == 1 && call->arg_count == 1 &&
          is_len_or_empty_method(cx->program, entry, NULL) && (rty == MIR_STR || is_seq)) {
        return true;
      }
      return false;
    }
    return !entry->source->func.deferred && entry->source->func.body.len > 0;
  }
  return false;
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

bool hl_switch_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                         MirTy recv_mty, const HirTerm *t) {
  if (t->expr == NULL || t->expr->kind != MS_E_MATCH || t->narms == 0) return false;
  const MirTy sty = hl_place_mty(cx, subst, hfn, t->value.place, recv_mty);
  const MirTyData *d = sty != MIR_NONE ? mir_ty_data(cx->module, sty) : NULL;
  if (d == NULL || d->kind != MK_ALT) return false;
  for (uint32_t i = 0; i < t->narms; i++) {
    const MsArm *arm = t->expr->u.match.arms.ptr[i];
    if (arm->from_if) return false;
    if (arm->path != NULL || arm->bare) {
      if (d->is_opt) {
        uint32_t k = 0;
        if (!hl_opt_arm_case(cx->program, arm, &k)) return false;
      } else {
        const MsRef *ref = ms_facts_ref(facts, arm->id);
        if (ref == NULL || ref->kind != MS_REF_CASE) return false;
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

static MirValue hl_emit_literal_expr(HirLowerCtx *hl, const MsExpr *e, MirTy dst_ty) {
  if (e->kind == MS_E_NUMBER) return hl_emit_number(hl, e, dst_ty, false);
  if (e->kind == MS_E_UNARY) return hl_emit_number(hl, e->u.bin.left, dst_ty, true);
  if (e->kind == MS_E_BOOL) return mir_b_bconst(hl->b, e->u.flag);
  if (e->kind == MS_E_VOID) {
    if (dst_ty == MIR_VOID) return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    if (dst_ty == MIR_PTR) return mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_PTR);
    return mir_b_opt_none(hl->b, dst_ty);
  }
  return hl_emit_text(hl, e);
}

MirValue hl_emit_rvalue(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty, MsNode ast) {
  MirValue out = MIR_NONE;
  switch ((HirRvalueKind)rv->kind) {
  case HRV_USE:
    out = hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, true, NULL), true);
    break;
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
        const MirValue item = hl_apply_conv(hl, rv->args[i].ast, hl_load_operand(hl, rv->args[i], true, NULL), true);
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
  case HRV_REF: {
    const MsRef *ref = ms_facts_ref(hl->facts, rv->ref_id);
    if (ref != NULL && ref->kind == MS_REF_CASE) {
      const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
      out = d->is_opt ? mir_b_opt_none(hl->b, dst_ty)
                      : mir_b_emit(hl->b, MOP_AltNew, NULL, 0, mir_imm_case(d->id, ref->index), dst_ty);
    } else if (ref != NULL && ref->kind == MS_REF_CONSTANT) {
      out = hl_emit_literal_expr(hl, hl_const_expr(hl->cx, ref), dst_ty);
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
    MirTy ty = MIR_VOID;
    const MirValue v = hl_load_operand(hl, rv->a, false, &ty);
    if (rv->op == MS_U_PLUS) out = v;
    else if (rv->op == MS_U_NOT) out = mir_b_emit1(hl->b, MOP_Not, v, mir_imm_none(), MIR_BOOL);
    else if (rv->op == MS_U_BITNOT) out = mir_b_emit2(hl->b, MOP_Xor, v, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(-1), ty), mir_imm_none(), ty);
    else if (hl_ty_is_float(ty)) out = mir_b_emit1(hl->b, MOP_FUn, v, mir_imm_kind(MFU_NEG), ty);
    else out = mir_b_emit2(hl->b, MOP_ISubChk, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), ty), v, mir_imm_none(), ty);
    break;
  }
  case HRV_BINARY: {
    MirTy lty = MIR_VOID;
    const MirValue lhs = hl_load_operand(hl, rv->a, false, &lty);
    const MirValue rhs = hl_load_operand(hl, rv->b, false, NULL);
    if (rv->op == MS_B_SHL || rv->op == MS_B_SHR || rv->op == MS_B_USHR) {
      const MirBlock ok_bb = lower_branch_fail(hl->b, mir_b_icmp(hl->b, MCC_LT, rhs, mir_b_iconst(hl->b, 0)), true, true);
      const MirTy itys[1] = {MIR_INT};
      const MirValue txt = hl_call_join(hl, "msrt_int_to_string", itys, 1, &rhs, MR_NONE);
      const MirTy stys[2] = {MIR_STR, MIR_STR};
      const MirValue sargs[2] = {mir_b_str_cstr(hl->b, "shift count must not be negative, found "), txt};
      const MirValue msg = hl_call_join(hl, "msrt_string_concat", stys, 2, sargs, MR_STRING_CONCAT);
      (void)mir_b_call_rt(hl->b, mir_extern_get(hl->cx->module, ms_span_of_text("msrt_panic"), stys, 1, MIR_VOID, false,
                                                MR_POSTS_FAULT),
                          &msg, 1);
      lower_ret_undef(hl->b, false);
      mir_b_switch_to(hl->b, ok_bb);
      const MirValue past = mir_b_icmp(hl->b, MCC_GT, rhs, mir_b_iconst(hl->b, 63));
      if (rv->op == MS_B_SHR) {
        out = mir_b_shift(hl->b, MSH_SSHR, lhs, mir_b_select(hl->b, past, mir_b_iconst(hl->b, 63), rhs));
      } else {
        const MirShift sh = rv->op == MS_B_SHL ? MSH_SHL : MSH_USHR;
        out = mir_b_select(hl->b, past, mir_b_iconst(hl->b, 0), mir_b_shift(hl->b, sh, lhs, rhs));
      }
      break;
    }
    const HirBinOp *bo = find_hir_binop((MsBinaryOp)rv->op);
    if (lty == MIR_STR) {
      static const MirParam str2[] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
      if (rv->op == MS_B_ADD) {
        const uint32_t ext = lower_rt_extern(hl->cx, "msrt_string_concat", str2, 2, MIR_STR, false);
        const MirValue a[2] = {lhs, rhs};
        out = mir_b_call_rt(hl->b, ext, a, 2);
      } else {
        const uint32_t ext = lower_rt_extern(hl->cx, "msrt_string_eq", str2, 2, MIR_BOOL, false);
        const MirValue a[2] = {lhs, rhs};
        const MirValue eq = mir_b_call_rt(hl->b, ext, a, 2);
        out = rv->op == MS_B_NE ? mir_b_emit1(hl->b, MOP_Not, eq, mir_imm_none(), MIR_BOOL) : eq;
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
    }
    break;
  }
  case HRV_TAG: {
    MirTy ity = MIR_VOID;
    const MirValue v = hl_load_operand(hl, rv->a, false, &ity);
    const MirTyData *d = mir_ty_data(hl->cx->module, ity);
    out = d->is_opt ? mir_b_opt_is_some(hl->b, v)
                    : mir_b_icmp(hl->b, MCC_EQ, mir_b_alt_tag(hl->b, v), mir_b_iconst(hl->b, 0));
    break;
  }
  case HRV_LEN: {
    MirTy ity = MIR_VOID;
    const MirValue v = hl_load_operand(hl, rv->a, false, &ity);
    const MirTyData *d = mir_ty_data(hl->cx->module, ity);
    const MirValue buf = mir_b_type_get(hl->b, v, d->id, 0, hl->cx->module->type_defs.ptr[d->id].fields[0].ty);
    const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
    const MirValue raw = mir_b_type_get(hl->b, buf, bd->id, 1, hl->cx->module->type_defs.ptr[bd->id].fields[1].ty);
    out = mir_b_ty(hl->b, raw) == MIR_INT ? raw : mir_b_emit1(hl->b, MOP_Conv, raw, mir_imm_none(), MIR_INT);
    break;
  }
  default:
    out = mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    break;
  }
  return hl_apply_conv(hl, ast, out, true);
}

static HirOperand hl_call_arg_op(const HirTerm *t, const MsCall *call, uint32_t param_idx) {
  const MsNode target = call->args[param_idx].node.node;
  for (uint32_t j = 0; j < t->nargs; j++) {
    if (t->args[j].ast == target) return t->args[j];
  }
  return t->args[param_idx < t->nargs ? param_idx : 0];
}

static void hl_emit_len_or_empty(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty, bool is_empty) {
  MirTy rty = MIR_VOID;
  const MirValue recv = hl_load_operand(hl, t->args[0], false, &rty);
  MirValue len = MIR_NONE;
  if (rty == MIR_STR) {
    len = mir_b_emit1(hl->b, MOP_StrBytes, recv, mir_imm_none(), MIR_INT);
  } else {
    const MirTyData *d = mir_ty_data(hl->cx->module, rty);
    const MirValue buf = mir_b_type_get(hl->b, recv, d->id, 0, hl->cx->module->type_defs.ptr[d->id].fields[0].ty);
    const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
    const MirValue raw = mir_b_type_get(hl->b, buf, bd->id, 1, hl->cx->module->type_defs.ptr[bd->id].fields[1].ty);
    len = mir_b_ty(hl->b, raw) == MIR_INT ? raw : mir_b_emit1(hl->b, MOP_Conv, raw, mir_imm_none(), MIR_INT);
  }
  const MirValue res = is_empty ? mir_b_icmp(hl->b, MCC_EQ, len, mir_b_iconst(hl->b, 0))
                                : (dst_ty == MIR_INT ? len : mir_b_emit1(hl->b, MOP_Conv, len, mir_imm_none(), dst_ty));
  hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, res, true));
}

static void hl_emit_unwind_check(HirLowerCtx *hl) {
  if (hl->cx->unwinding == MIR_NONE) {
    hl->cx->unwinding = mir_extern_get(hl->cx->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  }
  const MirBlock unwind = mir_b_new_block(hl->b);
  const MirBlock cont = mir_b_new_block(hl->b);
  mir_b_cond(hl->b, mir_b_call_rt(hl->b, hl->cx->unwinding, NULL, 0), unwind, cont);
  mir_b_seal_block(hl->b, unwind);
  mir_b_seal_block(hl->b, cont);
  mir_b_switch_to(hl->b, unwind);
  lower_ret_undef(hl->b, false);
  mir_b_switch_to(hl->b, cont);
}

static MirValue hl_as_int(HirLowerCtx *hl, MirValue v) {
  return mir_b_ty(hl->b, v) == MIR_INT ? v : mir_b_emit1(hl->b, MOP_Conv, v, mir_imm_none(), MIR_INT);
}

static MirValue hl_buf_checked_slot(HirLowerCtx *hl, MirValue base_opt, MirValue bound, MirValue idx, MirTy elem) {
  const MirValue checked = mir_b_emit2(hl->b, MOP_BoundsChk, hl_as_int(hl, idx), hl_as_int(hl, bound), mir_imm_none(), MIR_INT);
  hl_emit_unwind_check(hl);
  const MirValue base = mir_b_ty(hl->b, base_opt) == MIR_PTR ? base_opt : mir_b_opt_get(hl->b, base_opt, MIR_PTR);
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const int64_t bytes = (int64_t)mir_type_mem(&l, elem).size;
  mir_layouts_free(&l);
  return mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, checked, mir_b_iconst(hl->b, bytes)),
                     mir_imm_none(), MIR_PTR);
}

static void hl_emit_raw_buf(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty) {
  const MsSpan nm = ms_names_span(hl->cx->program->names, hl->cx->program->symbols.ptr[sym].name);
  const MirTy elem = lower_type(hl->cx, hl->subst, call->type_args[0]);
  MirValue a[3] = {MIR_NONE, MIR_NONE, MIR_NONE};
  const bool put = ms_span_is_text(nm, "buf_put_slot");
  for (uint32_t i = 0; i < t->nargs; i++) {
    const HirOperand op = hl_call_arg_op(t, call, i);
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
    res = mir_b_load(hl->b, hl_buf_checked_slot(hl, a[0], a[1], a[2], elem), elem);
    if (mir_needs_drop(hl->cx->module, elem)) res = mir_b_clone(hl->b, res, elem);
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
  if (dst_ty != MIR_VOID && res != MIR_NONE) hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, res, true));
}

bool hl_emit_call(HirLowerCtx *hl, const HirTerm *t) {
  const MsCall *call = ms_facts_call(hl->facts, t->ast);
  const MirTy dst_ty = hl_place_mty(hl->cx, hl->subst, hl->hfn, t->dst, hl->receiver_mty);
  const uint32_t total = call->arg_count;
  MirValue stack_args[16];
  MirValue *args = total <= 16 ? stack_args : ms_alloc(total * sizeof *args);
  if (call->callee.kind == MS_REF_CASE) {
    for (uint32_t i = 0; i < total; i++) {
      const HirOperand op = hl_call_arg_op(t, call, i);
      args[i] = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, true, NULL), true);
    }
    const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
    const MirValue made = mir_b_emit(hl->b, MOP_AltNew, args, total, mir_imm_case(d->id, call->callee.index), dst_ty);
    hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, made, true));
    if (args != stack_args) ms_free(args);
    return true;
  }
  if (call->constructor) {
    for (uint32_t i = 0; i < total; i++) {
      const HirOperand op = hl_call_arg_op(t, call, i);
      args[i] = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, true, NULL), true);
    }
    const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
    const MirValue made = mir_b_emit(hl->b, MOP_TypeNew, args, total, mir_imm_type(d->id), dst_ty);
    hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, made, true));
    if (args != stack_args) ms_free(args);
    return true;
  }
  if (call->callee.kind == MS_REF_NATIVE) {
    const HlNativeKind nk = classify_native_call(hl->cx, hl->subst, hl->hfn, hl->receiver_mty, t);
    hl_emit_len_or_empty(hl, t, dst_ty, nk == HLN_EMPTY);
    if (args != stack_args) ms_free(args);
    return true;
  }
  uint32_t callee = MIR_NONE;
  bool mutating_recv = false;
  if (call->callee.kind == MS_REF_METHOD) {
    const MsMethodEntry *entry = ms_check_method_at(hl->cx->program, call->callee.decl.module, call->callee.decl.node);
    mutating_recv = entry->source->mutating;
    bool is_empty = false;
    if (entry->source->func.external && is_len_or_empty_method(hl->cx->program, entry, &is_empty)) {
      hl_emit_len_or_empty(hl, t, dst_ty, is_empty);
      if (args != stack_args) ms_free(args);
      return true;
    }
    const MsTy raw_recv = ms_facts_type(hl->facts, t->args[0].ast);
    const MsTy recv_ms = ms_ty_subst(&hl->cx->program->types, raw_recv, hl->subst->vars, hl->subst->args, hl->subst->count);
    const MsTy inst_ty = ms_ty_subst(&hl->cx->program->types, call->callee_ty, hl->subst->vars, hl->subst->args, hl->subst->count);
    callee = lower_method_function(hl->cx, entry, recv_ms, call->type_args, call->type_arg_count, inst_ty, false);
  } else {
    const MsSymbolId sym = fn_symbol_at(hl->cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? hl->cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_FN && decl->u.fn.deferred && hl_is_raw_buf_fn(hl->cx, sym)) {
      hl_emit_raw_buf(hl, t, call, sym, dst_ty);
      if (args != stack_args) ms_free(args);
      return true;
    }
    const LowerTarget target = lower_symbol_target(hl->cx, sym);
    callee = lower_instance(hl->cx, &target, call->type_args, call->type_arg_count, hl->subst);
  }
  if (callee == MIR_NONE) {
    if (args != stack_args) ms_free(args);
    return false;
  }
  const MirFunc *cf = &hl->cx->module->funcs.ptr[callee];
  if (cf->nparams != total) {
    if (args != stack_args) ms_free(args);
    return false;
  }
  for (uint32_t i = 0; i < total; i++) {
    if (call->args[i].source == MS_ARG_DEFAULT) {
      args[i] = hl_emit_literal_expr(hl, hl_default_expr(hl->cx, call, i), cf->params[i].ty);
      continue;
    }
    const HirOperand op = hl_call_arg_op(t, call, i);
    const bool is_var = (call->args[i].flags & MS_PARAM_VAR) != 0 || (i == 0 && mutating_recv);
    if (is_var) {
      if (op.place >= hl->hfn->places.len || hl->slots[hl->hfn->places.ptr[op.place].root] == MIR_NONE) {
        if (args != stack_args) ms_free(args);
        return false;
      }
      args[i] = hl_place_addr(hl, op.place, NULL);
      continue;
    }
    const bool want_owned = cf->params[i].mode == MM_MOVE;
    MirTy arg_ty = MIR_VOID;
    const MirValue raw = hl_load_operand(hl, op, want_owned, &arg_ty);
    const MirValue val = hl_apply_conv(hl, op.ast, raw, want_owned);
    if (cf->params[i].ty == MIR_PTR && mir_b_ty(hl->b, val) != MIR_PTR) {
      if (args != stack_args) ms_free(args);
      return false;
    }
    args[i] = val;
  }
  const MirValue res = mir_b_call(hl->b, callee, args, total);
  hl_emit_unwind_check(hl);
  if (dst_ty != MIR_VOID) hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, res, true));
  if (args != stack_args) ms_free(args);
  return true;
}

bool hl_emit_switch(HirLowerCtx *hl, const HirTerm *t) {
  MirTy sty = MIR_VOID;
  const MirValue scrut = hl_load_operand(hl, t->value, false, &sty);
  const bool is_opt = mir_ty_data(hl->cx->module, sty)->is_opt;
  const MirValue tag = is_opt ? mir_b_select(hl->b, mir_b_opt_is_some(hl->b, scrut), mir_b_iconst(hl->b, 1),
                                             mir_b_iconst(hl->b, 0))
                              : mir_b_alt_tag(hl->b, scrut);
  for (uint32_t i = 0; i < t->narms; i++) {
    const MsArm *arm = t->expr->u.match.arms.ptr[i];
    const MirBlock hit = hl->mblocks[t->arms[i].target];
    if ((!arm->bare && arm->path == NULL) || i + 1 == t->narms) {
      mir_b_jmp(hl->b, hit);
      return true;
    }
    uint32_t kase = 0;
    if (is_opt) (void)hl_opt_arm_case(hl->cx->program, arm, &kase);
    else kase = ms_facts_ref(hl->facts, arm->id)->index;
    const MirBlock next = mir_b_new_block(hl->b);
    const MirValue eq = mir_b_icmp(hl->b, MCC_EQ, tag, mir_b_iconst(hl->b, (int64_t)kase));
    mir_b_cond(hl->b, eq, hit, next);
    mir_b_seal_block(hl->b, next);
    mir_b_switch_to(hl->b, next);
  }
  mir_b_jmp(hl->b, hl->mblocks[t->target]);
  return true;
}
