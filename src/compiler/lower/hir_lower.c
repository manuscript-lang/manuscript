/* compiler/lower/hir_lower.c: direct polymorphic HIR -> monomorphized SSA MIR lowering (no MOP_Scope / mir_elab). */
#include <stdlib.h>
#include "base/alloc.h"
#include "base/float_parse.h"
#include "compiler/hir/hir.h"
#include "compiler/lower/lower_internal.h"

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

static bool ty_is_float(MirTy ty) { return ty == MIR_FLOAT || ty == MIR_FLOAT32; }

static bool ty_is_unsigned(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  return d != NULL && (d->kind == MK_UINT8 || d->kind == MK_UINT16 || d->kind == MK_UINT32 || d->kind == MK_UINT64);
}

static bool ty_is_int_or_bool(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  if (d == NULL) return false;
  switch ((MirTyKind)d->kind) {
  case MK_BOOL:
  case MK_INT:
  case MK_INT8:
  case MK_INT16:
  case MK_INT32:
  case MK_UINT8:
  case MK_UINT16:
  case MK_UINT32:
  case MK_UINT64:
    return true;
  default:
    return false;
  }
}

static MirTy hir_local_mty(Lower *cx, const LowerSubst *subst, const HirLocalInfo *li) {
  if ((li->flags & HIR_LF_FLAG) != 0) return MIR_BOOL;
  if (li->ty == MS_TY_NONE) return MIR_VOID;
  return lower_type(cx, subst, li->ty);
}

static MirTy hir_place_mty(Lower *cx, const LowerSubst *subst, const HirFunc *hfn, HirPlaceId pid) {
  if (pid == HIR_NO_PLACE || pid >= hfn->places.len) return MIR_VOID;
  const HirPlace p = hfn->places.ptr[pid];
  if (p.ty != MS_TY_NONE) return lower_type(cx, subst, p.ty);
  return hir_local_mty(cx, subst, &hfn->locals.ptr[p.root]);
}

static bool hir_call_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t) {
  if (t->expr == NULL) return false;
  const MsCall *call = ms_facts_call(facts, t->ast);
  if (call == NULL || call->arg_count != t->nargs) return false;
  for (uint32_t i = 0; i < call->arg_count; i++) {
    if (call->args[i].source != MS_ARG_WRITTEN) return false;
    if (ms_facts_conversion(facts, call->args[i].node.node) != NULL) return false;
  }
  if (ms_facts_conversion(facts, t->ast) != NULL) return false;
  if (call->callee.kind == MS_REF_CASE) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    if (dst_ty == MIR_NONE) return false;
    const MirTyData *d = mir_ty_data(cx->module, dst_ty);
    return d != NULL && d->kind == MK_ALT;
  }
  if (call->constructor) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    if (dst_ty == MIR_NONE) return false;
    const MirTyData *d = mir_ty_data(cx->module, dst_ty);
    return d != NULL && d->kind == MK_TYPE && !cx->module->type_defs.ptr[d->id].c_union &&
           cx->module->type_defs.ptr[d->id].nfields == call->arg_count;
  }
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    if (sym == 0) return false;
    const MsDecl *decl = cx->program->symbols.ptr[sym].decl;
    return decl != NULL && decl->kind == MS_D_FN && !decl->u.fn.external &&
           (decl->u.fn.body.len > 0 || decl->u.fn.deferred);
  }
  return false;
}

static bool hir_func_eligible(Lower *cx, const LowerInstance *inst, const MirFunc *stub,
                              const LowerSubst *subst, const HirFunc *hfn) {
  if (hfn == NULL || hfn->blocks.len == 0 || hfn->is_lambda || hfn->is_test) return false;
  if (inst->target.receiver != MS_TY_NONE || inst->target.place) return false;
  if (stub->nparams != hfn->nparams || stub->ret_borrowed || stub->ret_view || stub->keeps_scoped || stub->closer) {
    return false;
  }
  for (uint32_t i = 0; i < stub->nparams; i++) {
    if (stub->params[i].mode == MM_VAR || stub->params[i].ty == MIR_PTR) return false;
  }
  const MsFacts *facts = &cx->program->modules.ptr[hfn->module].facts;
  if (facts->closers.len > 0) {
    for (size_t i = 0; i < facts->closers.len; i++) {
      const MsCloser c = facts->closers.ptr[i];
      if ((c.flags & MS_CLOSER_DROP) == 0 && (c.flags & MS_CLOSER_PARTS) == 0 && c.method.node != 0) return false;
    }
  }
  for (size_t i = 0; i < hfn->locals.len; i++) {
    if (hir_local_mty(cx, subst, &hfn->locals.ptr[i]) == MIR_NONE) return false;
  }
  for (size_t i = 0; i < hfn->places.len; i++) {
    const HirPlace p = hfn->places.ptr[i];
    if (hir_place_mty(cx, subst, hfn, (HirPlaceId)i) == MIR_NONE) return false;
    MirTy cur = hir_local_mty(cx, subst, &hfn->locals.ptr[p.root]);
    for (uint32_t k = 0; k < p.proj_len; k++) {
      const HirProj pr = hfn->projs.ptr[p.proj_at + k];
      if (pr.kind != HP_FIELD) return false;
      const MirTyData *d = mir_ty_data(cx->module, cur);
      if (d == NULL || d->kind != MK_TYPE || cx->module->type_defs.ptr[d->id].c_union) return false;
      if (pr.idx >= cx->module->type_defs.ptr[d->id].nfields) return false;
      cur = cx->module->type_defs.ptr[d->id].fields[pr.idx].ty;
    }
  }
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_STORAGE_LIVE || s.kind == HS_STORAGE_DEAD || s.kind == HS_NOP || s.kind == HS_SET_FLAG) continue;
      if (s.kind == HS_DROP) {
        if (hir_place_mty(cx, subst, hfn, s.dst) == MIR_NONE) return false;
        continue;
      }
      if (s.kind != HS_ASSIGN) return false;
      if (s.ast != 0 && ms_facts_conversion(facts, s.ast) != NULL) return false;
      const HirRvalue rv = s.rvalue;
      switch ((HirRvalueKind)rv.kind) {
      case HRV_USE:
        if (rv.a.ast != 0 && ms_facts_conversion(facts, rv.a.ast) != NULL) return false;
        break;
      case HRV_CONST_INT: {
        if (rv.expr == NULL) return false;
        const MirTy ty = hir_place_mty(cx, subst, hfn, s.dst);
        if (!mir_is_scalar(cx->module, ty)) return false;
        break;
      }
      case HRV_CONST_BOOL:
        break;
      case HRV_CONST_VOID: {
        const MirTy ty = hir_place_mty(cx, subst, hfn, s.dst);
        const MirTyData *d = mir_ty_data(cx->module, ty);
        if (ty != MIR_VOID && ty != MIR_PTR && (d == NULL || !d->is_opt)) return false;
        break;
      }
      case HRV_CONST_TEXT:
        if (rv.expr == NULL) return false;
        break;
      case HRV_MAKE_LIST: {
        const MirTy ty = hir_place_mty(cx, subst, hfn, s.dst);
        if (!mir_ty_is_list(cx->module, ty, NULL)) return false;
        for (uint32_t i = 0; i < rv.nargs; i++) {
          if (rv.args[i].ast != 0 && ms_facts_conversion(facts, rv.args[i].ast) != NULL) return false;
        }
        break;
      }
      case HRV_REF: {
        const MsRef *ref = ms_facts_ref(facts, rv.ref_id);
        if (ref == NULL) return false;
        if (ref->kind == MS_REF_CASE) {
          const MirTy ty = hir_place_mty(cx, subst, hfn, s.dst);
          const MirTyData *d = mir_ty_data(cx->module, ty);
          if (d == NULL || (d->kind != MK_ALT && d->kind != MK_FN)) return false;
          break;
        }
        if (ref->kind != MS_REF_FUNCTION && ref->kind != MS_REF_TYPE) return false;
        break;
      }
      case HRV_UNARY: {
        const MirTy ty = hir_place_mty(cx, subst, hfn, s.dst);
        if (rv.op == MS_U_NEG && !ty_is_float(ty) && !ty_is_int_or_bool(cx->module, ty)) return false;
        if (rv.op == MS_U_NOT && ty != MIR_BOOL) return false;
        if (rv.op != MS_U_NEG && rv.op != MS_U_NOT && rv.op != MS_U_BITNOT && rv.op != MS_U_PLUS) return false;
        break;
      }
      case HRV_BINARY: {
        const MirTy lty = hir_place_mty(cx, subst, hfn, rv.a.place);
        const MirTy rty = hir_place_mty(cx, subst, hfn, rv.b.place);
        if (lty != rty) return false;
        if (rv.op == MS_B_SHL || rv.op == MS_B_SHR || rv.op == MS_B_USHR) {
          if (lty != MIR_INT) return false;
          break;
        }
        const HirBinOp *bo = find_hir_binop((MsBinaryOp)rv.op);
        if (bo == NULL) return false;
        if (ty_is_float(lty)) {
          if (!bo->compare && bo->fop == 0) return false;
        } else if (lty == MIR_STR) {
          if (rv.op != MS_B_ADD && rv.op != MS_B_EQ && rv.op != MS_B_NE) return false;
        } else if (!ty_is_int_or_bool(cx->module, lty)) {
          return false;
        }
        break;
      }
      default:
        return false;
      }
    }
    const HirTerm t = bb->term;
    switch ((HirTermKind)t.kind) {
    case HT_GOTO:
    case HT_UNREACHABLE:
      break;
    case HT_BRANCH:
      if (hir_place_mty(cx, subst, hfn, t.value.place) != MIR_BOOL) return false;
      break;
    case HT_RETURN:
      if (t.value.ast != 0 && ms_facts_conversion(facts, t.value.ast) != NULL) return false;
      break;
    case HT_CALL:
      if (!hir_call_supported(cx, facts, subst, &t)) return false;
      break;
    default:
      return false;
    }
  }
  return true;
}

typedef struct HirLowerCtx {
  Lower *cx;
  const MsFacts *facts;
  const LowerSubst *subst;
  const HirFunc *hfn;
  MirBuilder *b;
  MirValue *slots;
  MirVar *vars;
  MirTy *local_tys;
  MirBlock *mblocks;
} HirLowerCtx;

static MirValue hl_place_addr(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  MirValue addr = hl->slots[p.root];
  MirTy cur = hl->local_tys[p.root];
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = hl->hfn->projs.ptr[p.proj_at + k];
    const MirTyData *d = mir_ty_data(hl->cx->module, cur);
    addr = mir_b_ptr_field(hl->b, addr, d->id, pr.idx);
    cur = hl->cx->module->type_defs.ptr[d->id].fields[pr.idx].ty;
  }
  if (out_ty != NULL) *out_ty = cur;
  return addr;
}

static MirValue hl_load_place(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  MirTy cur = hl->local_tys[p.root];
  if (hl->slots[p.root] == MIR_NONE) {
    if (cur == MIR_VOID) {
      if (out_ty != NULL) *out_ty = MIR_VOID;
      return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    }
    MirValue val = mir_b_use_var(hl->b, hl->vars[p.root]);
    for (uint32_t k = 0; k < p.proj_len; k++) {
      const HirProj pr = hl->hfn->projs.ptr[p.proj_at + k];
      const MirTyData *d = mir_ty_data(hl->cx->module, cur);
      cur = hl->cx->module->type_defs.ptr[d->id].fields[pr.idx].ty;
      val = mir_b_type_get(hl->b, val, d->id, pr.idx, cur);
    }
    if (out_ty != NULL) *out_ty = cur;
    return val;
  }
  MirTy ty = MIR_VOID;
  const MirValue addr = hl_place_addr(hl, pid, &ty);
  if (out_ty != NULL) *out_ty = ty;
  if (ty == MIR_VOID || addr == MIR_NONE) return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
  return mir_b_load(hl->b, addr, ty);
}

static MirValue hl_load_operand(HirLowerCtx *hl, HirOperand op, bool want_owned, MirTy *out_ty) {
  MirTy ty = MIR_VOID;
  const MirValue v = hl_load_place(hl, op.place, &ty);
  if (out_ty != NULL) *out_ty = ty;
  if (want_owned && op.mode != HIR_MOVE && mir_needs_drop(hl->cx->module, ty)) {
    return mir_b_clone(hl->b, v, ty);
  }
  return v;
}

static void hl_store_place(HirLowerCtx *hl, HirPlaceId pid, MirValue val) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  if (hl->slots[p.root] == MIR_NONE) {
    if (hl->local_tys[p.root] != MIR_VOID) mir_b_def_var(hl->b, hl->vars[p.root], val);
    return;
  }
  MirTy ty = MIR_VOID;
  const MirValue addr = hl_place_addr(hl, pid, &ty);
  if (ty == MIR_VOID || addr == MIR_NONE) return;
  mir_b_store(hl->b, addr, val);
}

static MirValue hl_emit_number(HirLowerCtx *hl, const MsExpr *expr, MirTy ty, bool negate) {
  const MsSpan text = ms_names_span(hl->cx->program->names, expr->u.sym);
  if (ty_is_float(ty)) {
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

static MirValue hl_emit_rvalue(HirLowerCtx *hl, const HirRvalue *rv, MirTy dst_ty) {
  switch ((HirRvalueKind)rv->kind) {
  case HRV_USE:
    return hl_load_operand(hl, rv->a, true, NULL);
  case HRV_CONST_INT:
    return hl_emit_number(hl, rv->expr, dst_ty, false);
  case HRV_CONST_BOOL:
    return mir_b_bconst(hl->b, rv->flag);
  case HRV_CONST_VOID:
    if (dst_ty == MIR_VOID) return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    if (dst_ty == MIR_PTR) return mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_PTR);
    return mir_b_opt_none(hl->b, dst_ty);
  case HRV_CONST_TEXT:
    return hl_emit_text(hl, rv->expr);
  case HRV_MAKE_LIST: {
    MirTy elem = MIR_NONE;
    (void)mir_ty_is_list(hl->cx->module, dst_ty, &elem);
    const uint32_t lid = mir_ty_data(hl->cx->module, dst_ty)->id;
    const MirTy buf_ty = hl->cx->module->type_defs.ptr[lid].fields[0].ty;
    const uint32_t bid = mir_ty_data(hl->cx->module, buf_ty)->id;
    const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bid];
    MirValue opt_ptr = mir_b_opt_none(hl->b, bdef->fields[0].ty);
    if (rv->nargs > 0) {
      MirLayouts l; mir_layouts_init(&l, hl->cx->module);
      const int64_t stride = (int64_t)mir_type_mem(&l, elem).size;
      mir_layouts_free(&l);
      const MirParam ap = {MIR_INT, (uint8_t)MM_BORROW};
      const uint32_t alloc_fn = lower_rt_extern(hl->cx, "msrt_alloc", &ap, 1, MIR_PTR, false);
      const MirValue mem = mir_b_call_rt1(hl->b, alloc_fn, mir_b_iconst(hl->b, stride > 0 ? stride * (int64_t)rv->nargs : 1));
      const bool drops = mir_needs_drop(hl->cx->module, elem);
      for (uint32_t i = 0; i < rv->nargs; i++) {
        const MirValue item = hl_load_operand(hl, rv->args[i], true, NULL);
        const MirValue slot = i == 0 ? mem : mir_b_emit2(hl->b, MOP_PtrAdd, mem, mir_b_iconst(hl->b, stride * (int64_t)i), mir_imm_none(), MIR_PTR);
        mir_b_store_or_put(hl->b, slot, item, drops);
      }
      opt_ptr = mir_b_opt_some(hl->b, mem, bdef->fields[0].ty);
    }
    const MirValue n = mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)rv->nargs), MIR_UINT64);
    const MirValue bf[3] = {opt_ptr, n, n};
    const MirValue buf = mir_b_emit(hl->b, MOP_TypeNew, bf, 3, mir_imm_type(bid), buf_ty);
    return mir_b_emit(hl->b, MOP_TypeNew, &buf, 1, mir_imm_type(lid), dst_ty);
  }
  case HRV_REF: {
    const MsRef *ref = ms_facts_ref(hl->facts, rv->ref_id);
    if (ref != NULL && ref->kind == MS_REF_CASE) {
      const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
      if (d->is_opt) return mir_b_opt_none(hl->b, dst_ty);
      return mir_b_emit(hl->b, MOP_AltNew, NULL, 0, mir_imm_case(d->id, ref->index), dst_ty);
    }
    return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
  }
  case HRV_UNARY: {
    if (rv->op == MS_U_NEG && rv->expr != NULL && rv->expr->u.bin.left != NULL &&
        rv->expr->u.bin.left->kind == MS_E_NUMBER) {
      return hl_emit_number(hl, rv->expr->u.bin.left, dst_ty, true);
    }
    MirTy ty = MIR_VOID;
    const MirValue v = hl_load_operand(hl, rv->a, false, &ty);
    if (rv->op == MS_U_PLUS) return v;
    if (rv->op == MS_U_NOT) return mir_b_emit1(hl->b, MOP_Not, v, mir_imm_none(), MIR_BOOL);
    if (rv->op == MS_U_BITNOT) return mir_b_emit2(hl->b, MOP_Xor, v, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(-1), ty), mir_imm_none(), ty);
    if (ty_is_float(ty)) return mir_b_emit1(hl->b, MOP_FUn, v, mir_imm_kind(MFU_NEG), ty);
    return mir_b_emit2(hl->b, MOP_ISubChk, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), ty), v, mir_imm_none(), ty);
  }
  case HRV_BINARY: {
    MirTy lty = MIR_VOID;
    const MirValue lhs = hl_load_operand(hl, rv->a, false, &lty);
    const MirValue rhs = hl_load_operand(hl, rv->b, false, NULL);
    if (rv->op == MS_B_SHL || rv->op == MS_B_SHR || rv->op == MS_B_USHR) {
      const MirShift sh = rv->op == MS_B_SHL ? MSH_SHL : rv->op == MS_B_SHR ? MSH_SSHR : MSH_USHR;
      return mir_b_emit2(hl->b, MOP_Shift, lhs, rhs, mir_imm_kind(sh), lty);
    }
    const HirBinOp *bo = find_hir_binop((MsBinaryOp)rv->op);
    if (lty == MIR_STR) {
      static const MirParam str2[] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
      if (rv->op == MS_B_ADD) {
        const uint32_t ext = lower_rt_extern(hl->cx, "msrt_string_concat", str2, 2, MIR_STR, false);
        const MirValue a[2] = {lhs, rhs};
        return mir_b_call_rt(hl->b, ext, a, 2);
      }
      const uint32_t ext = lower_rt_extern(hl->cx, "msrt_string_eq", str2, 2, MIR_BOOL, false);
      const MirValue a[2] = {lhs, rhs};
      const MirValue eq = mir_b_call_rt(hl->b, ext, a, 2);
      return rv->op == MS_B_NE ? mir_b_emit1(hl->b, MOP_Not, eq, mir_imm_none(), MIR_BOOL) : eq;
    }
    if (ty_is_float(lty)) {
      return bo->compare ? mir_b_emit2(hl->b, MOP_FCmp, lhs, rhs, mir_imm_cc(bo->cc), MIR_BOOL)
                         : mir_b_emit2(hl->b, bo->fop, lhs, rhs, mir_imm_kind(bo->fk), lty);
    }
    if (bo->compare) {
      const MirCc cc = ty_is_unsigned(hl->cx->module, lty) ? mir_cc_unsigned(bo->cc) : bo->cc;
      return mir_b_emit2(hl->b, MOP_ICmp, lhs, rhs, mir_imm_cc(cc), MIR_BOOL);
    }
    const MirOp op = ty_is_unsigned(hl->cx->module, lty) ? bo->uop : bo->sop;
    return mir_b_emit2(hl->b, op, lhs, rhs, mir_imm_none(), lty);
  }
  default:
    return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
  }
}

static HirOperand hl_call_arg_op(const HirTerm *t, const MsCall *call, uint32_t param_idx) {
  const MsNode target = call->args[param_idx].node.node;
  for (uint32_t j = 0; j < t->nargs; j++) {
    if (t->args[j].ast == target) return t->args[j];
  }
  return t->args[param_idx];
}

static bool hl_emit_call(HirLowerCtx *hl, const HirTerm *t) {
  const MsCall *call = ms_facts_call(hl->facts, t->ast);
  const MirTy dst_ty = hir_place_mty(hl->cx, hl->subst, hl->hfn, t->dst);
  MirValue stack_args[16];
  MirValue *args = t->nargs <= 16 ? stack_args : ms_alloc(t->nargs * sizeof *args);
  if (call->callee.kind == MS_REF_CASE) {
    for (uint32_t i = 0; i < t->nargs; i++) args[i] = hl_load_operand(hl, hl_call_arg_op(t, call, i), true, NULL);
    const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
    const MirValue made = mir_b_emit(hl->b, MOP_AltNew, args, t->nargs, mir_imm_case(d->id, call->callee.index), dst_ty);
    hl_store_place(hl, t->dst, made);
    if (args != stack_args) ms_free(args);
    return true;
  }
  if (call->constructor) {
    for (uint32_t i = 0; i < t->nargs; i++) args[i] = hl_load_operand(hl, hl_call_arg_op(t, call, i), true, NULL);
    const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
    const MirValue made = mir_b_emit(hl->b, MOP_TypeNew, args, t->nargs, mir_imm_type(d->id), dst_ty);
    hl_store_place(hl, t->dst, made);
    if (args != stack_args) ms_free(args);
    return true;
  }
  const MsSymbolId sym = fn_symbol_at(hl->cx, call->callee.decl);
  const LowerTarget target = lower_symbol_target(hl->cx, sym);
  const uint32_t callee = lower_instance(hl->cx, &target, call->type_args, call->type_arg_count, hl->subst);
  if (callee == MIR_NONE) {
    if (args != stack_args) ms_free(args);
    return false;
  }
  const MirFunc *cf = &hl->cx->module->funcs.ptr[callee];
  for (uint32_t i = 0; i < t->nargs; i++) {
    const bool want_owned = i < cf->nparams && cf->params[i].mode == MM_MOVE;
    args[i] = hl_load_operand(hl, hl_call_arg_op(t, call, i), want_owned, NULL);
  }
  const MirValue res = mir_b_call(hl->b, callee, args, t->nargs);
  if (dst_ty != MIR_VOID) hl_store_place(hl, t->dst, res);
  if (args != stack_args) ms_free(args);
  return true;
}

static uint32_t hir_term_succ_count(const HirTerm *t) {
  switch ((HirTermKind)t->kind) {
  case HT_GOTO: return t->target != HIR_NO_BLOCK ? 1u : 0u;
  case HT_BRANCH: return (t->target != HIR_NO_BLOCK ? 1u : 0u) + (t->alt != HIR_NO_BLOCK ? 1u : 0u);
  case HT_CALL: return (t->target != HIR_NO_BLOCK ? 1u : 0u) + (t->alt != HIR_NO_BLOCK ? 1u : 0u);
  case HT_SWITCH: return t->narms + (t->target != HIR_NO_BLOCK ? 1u : 0u);
  default: return 0u;
  }
}

static HirBlock hir_term_succ_at(const HirTerm *t, uint32_t i) {
  switch ((HirTermKind)t->kind) {
  case HT_GOTO: return t->target;
  case HT_BRANCH: return i == 0 && t->target != HIR_NO_BLOCK ? t->target : t->alt;
  case HT_CALL: return i == 0 && t->target != HIR_NO_BLOCK ? t->target : t->alt;
  case HT_SWITCH: return i < t->narms ? t->arms[i].target : t->target;
  default: return HIR_NO_BLOCK;
  }
}

static uint32_t hl_compute_rpo(const HirFunc *fn, HirBlock *rpo) {
  const uint32_t nb = (uint32_t)fn->blocks.len;
  uint8_t *vis = ms_alloc_zeroed(nb);
  HirBlock *stk = ms_alloc(nb * sizeof *stk);
  uint32_t *idx = ms_alloc_zeroed(nb * sizeof *idx);
  uint32_t sp = 0, out = 0;
  vis[0] = 1;
  stk[sp++] = 0;
  while (sp > 0) {
    const HirBlock b = stk[sp - 1];
    const HirTerm *t = &fn->blocks.ptr[b].term;
    const uint32_t ns = hir_term_succ_count(t);
    if (idx[b] < ns) {
      const HirBlock sb = hir_term_succ_at(t, idx[b]++);
      if (sb < nb && !vis[sb]) { vis[sb] = 1; stk[sp++] = sb; }
    } else {
      sp--;
      rpo[out++] = b;
    }
  }
  for (uint32_t i = 0; i < out / 2; i++) {
    const HirBlock tmp = rpo[i];
    rpo[i] = rpo[out - 1 - i];
    rpo[out - 1 - i] = tmp;
  }
  ms_free(idx);
  ms_free(stk);
  ms_free(vis);
  return out;
}

bool lower_hir_try_body(Lower *cx, uint32_t index, const MirFunc *stub, const LowerSubst *subst) {
  if (!cx->hir_lower) return false;
  const LowerInstance instance = cx->instances.ptr[index];
  HirProgram *hir = ms_hir_attach(cx->program);
  const HirFunc *hfn = ms_hir_find_func(hir, instance.target.module, instance.target.node);
  if (!hir_func_eligible(cx, &instance, stub, subst, hfn)) {
    cx->hir_fallback++;
    return false;
  }

  MirBuilder b;
  mir_b_init(&b, cx->module, stub->name, stub->params, stub->nparams, stub->ret);
  b.func.display = stub->display;
  b.func.loc = stub->loc;
  if (b.func.loc.file == MIR_NONE) b.func.loc.file = lower_file(cx, hfn->module);

  const size_t nblocks = hfn->blocks.len;
  const size_t nlocals = hfn->locals.len;
  HirBlock *rpo = ms_alloc(nblocks * sizeof *rpo);
  const uint32_t nrpo = hl_compute_rpo(hfn, rpo);
  MirBlock *mblocks = ms_alloc(nblocks * sizeof *mblocks);
  uint32_t *pred_rem = ms_alloc_zeroed(nblocks * sizeof *pred_rem);
  for (size_t i = 0; i < nblocks; i++) mblocks[i] = MIR_NONE;
  mblocks[0] = b.cur;
  for (uint32_t ri = 1; ri < nrpo; ri++) mblocks[rpo[ri]] = mir_b_new_block(&b);
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirTerm *t = &hfn->blocks.ptr[rpo[ri]].term;
    const uint32_t ns = hir_term_succ_count(t);
    for (uint32_t s = 0; s < ns; s++) {
      const HirBlock sb = hir_term_succ_at(t, s);
      if (sb < nblocks && mblocks[sb] != MIR_NONE) pred_rem[sb]++;
    }
  }

  /* Only locals written through projections need stack slots; all others stay pure SSA via MirBuilder vars. */
  uint8_t *needs_slot = ms_alloc_zeroed(nlocals + 1);
  for (size_t bi = 0; bi < nblocks; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < hfn->places.len && hfn->places.ptr[s.dst].proj_len > 0) {
        needs_slot[hfn->places.ptr[s.dst].root] = 1;
      }
    }
  }

  MirValue *slots = ms_alloc((nlocals + 1) * sizeof *slots);
  MirVar *vars = ms_alloc((nlocals + 1) * sizeof *vars);
  MirTy *local_tys = ms_alloc((nlocals + 1) * sizeof *local_tys);
  MirValue stack_params[33];
  MirValue *pvals = stub->nparams <= 33 ? stack_params : ms_alloc(stub->nparams * sizeof *pvals);
  mir_b_params(&b, pvals, stub->nparams);

  for (size_t i = 0; i < nlocals; i++) {
    local_tys[i] = hir_local_mty(cx, subst, &hfn->locals.ptr[i]);
    slots[i] = MIR_NONE;
    vars[i] = MIR_NONE;
    if (local_tys[i] == MIR_VOID) continue;
    if (needs_slot[i]) {
      slots[i] = mir_b_slot(&b, local_tys[i]);
      if (i < stub->nparams) mir_b_store(&b, slots[i], pvals[i]);
    } else {
      const MirMode mode = mir_needs_drop(cx->module, local_tys[i]) ? MM_MOVE : MM_BORROW;
      vars[i] = mir_b_declare_var(&b, local_tys[i], mode);
      if (i < stub->nparams) mir_b_def_var(&b, vars[i], pvals[i]);
    }
  }
  if (pvals != stack_params) ms_free(pvals);
  ms_free(needs_slot);

  HirLowerCtx hl = {.cx = cx, .facts = &cx->program->modules.ptr[hfn->module].facts, .subst = subst,
                    .hfn = hfn, .b = &b, .slots = slots, .vars = vars, .local_tys = local_tys, .mblocks = mblocks};
  bool ok = true;
  for (uint32_t ri = 0; ri < nrpo && ok; ri++) {
    const HirBlock bi = rpo[ri];
    mir_b_switch_to(&b, mblocks[bi]);
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len && ok; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      mir_b_set_loc(&b, (MirLoc){.file = b.func.loc.file, .line = s.pos.line, .col = s.pos.column});
      switch ((HirStmtKind)s.kind) {
      case HS_STORAGE_LIVE:
      case HS_STORAGE_DEAD:
      case HS_NOP:
        break;
      case HS_SET_FLAG:
        if (slots[s.local] != MIR_NONE) mir_b_store(&b, slots[s.local], mir_b_bconst(&b, s.flag_val));
        else mir_b_def_var(&b, vars[s.local], mir_b_bconst(&b, s.flag_val));
        break;
      case HS_DROP: {
        MirTy dty = MIR_VOID;
        const MirValue v = hl_load_place(&hl, s.dst, &dty);
        if (mir_needs_drop(cx->module, dty)) {
          if (s.local != HIR_NO_LOCAL) {
            const MirValue f = slots[s.local] != MIR_NONE ? mir_b_load(&b, slots[s.local], MIR_BOOL) : mir_b_use_var(&b, vars[s.local]);
            (void)mir_b_emit2(&b, MOP_DropIf, f, v, mir_imm_none(), MIR_NONE);
          } else {
            mir_b_drop(&b, v);
          }
        }
        break;
      }
      case HS_ASSIGN: {
        const MirTy dty = hir_place_mty(cx, subst, hfn, s.dst);
        if (s.rvalue.kind == HRV_REF) {
          const MsRef *ref = ms_facts_ref(hl.facts, s.rvalue.ref_id);
          const MirTyData *rd = mir_ty_data(cx->module, dty);
          if (ref == NULL || ref->kind != MS_REF_CASE || rd == NULL || rd->kind != MK_ALT) break;
        }
        const MirValue val = hl_emit_rvalue(&hl, &s.rvalue, dty);
        hl_store_place(&hl, s.dst, val);
        break;
      }
      case HS_CLOSE:
        ok = false;
        break;
      }
    }
    const HirTerm t = bb->term;
    mir_b_set_loc(&b, (MirLoc){.file = b.func.loc.file, .line = t.pos.line, .col = t.pos.column});
    switch ((HirTermKind)t.kind) {
    case HT_GOTO:
      mir_b_jmp(&b, mblocks[t.target]);
      break;
    case HT_BRANCH:
      mir_b_cond(&b, hl_load_operand(&hl, t.value, false, NULL), mblocks[t.target], mblocks[t.alt]);
      break;
    case HT_RETURN:
      if (stub->ret == MIR_VOID || t.value.place == HIR_NO_PLACE) mir_b_ret(&b, MIR_NONE);
      else mir_b_ret(&b, hl_load_operand(&hl, t.value, true, NULL));
      break;
    case HT_CALL:
      if (!hl_emit_call(&hl, &t)) { ok = false; break; }
      mir_b_jmp(&b, mblocks[t.target]);
      break;
    case HT_UNREACHABLE:
      mir_b_unreachable(&b);
      break;
    default:
      ok = false;
      break;
    }
    const uint32_t ns = hir_term_succ_count(&t);
    for (uint32_t s = 0; s < ns; s++) {
      const HirBlock sb = hir_term_succ_at(&t, s);
      if (sb < nblocks && mblocks[sb] != MIR_NONE && pred_rem[sb] > 0) {
        if (--pred_rem[sb] == 0) mir_b_seal_block(&b, mblocks[sb]);
      }
    }
  }
  for (uint32_t ri = 1; ri < nrpo; ri++) mir_b_seal_block(&b, mblocks[rpo[ri]]);

  ms_free(local_tys);
  ms_free(vars);
  ms_free(slots);
  ms_free(pred_rem);
  ms_free(mblocks);
  ms_free(rpo);
  if (!lower_install_built(cx, instance.func, &b, ok, MFK_NORMAL, (MirLinkage)cx->module->funcs.ptr[instance.func].linkage)) {
    return false;
  }
  cx->instances.ptr[index].lowered = true;
  cx->hir_lowered++;
  return true;
}
