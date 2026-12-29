/* compiler/lower/hir_lower_ops.c: HIR rvalue, conversion, call/method, and match/switch MIR emission. */
#include <stdlib.h>
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

typedef struct HirBinOp {
  MsBinaryOp ms;
  MirOp sop, uop;
  MirBin fk;
  MirCc cc;
  bool compare;
} HirBinOp;

static const HirBinOp HIR_BIN_OPS[] = {
    {MS_B_ADD, MOP_IAddChk, MOP_UAddChk, MB_ADD, MCC_EQ, false},
    {MS_B_SUB, MOP_ISubChk, MOP_USubChk, MB_SUB, MCC_EQ, false},
    {MS_B_MUL, MOP_IMulChk, MOP_UMulChk, MB_MUL, MCC_EQ, false},
    {MS_B_DIV, MOP_SDivChk, MOP_UDivChk, MB_FDIV, MCC_EQ, false},
    {MS_B_REM, MOP_SRemChk, MOP_URemChk, 0, MCC_EQ, false},
    {MS_B_BITAND, MOP_And, MOP_And, 0, MCC_EQ, false},
    {MS_B_BITOR, MOP_Or, MOP_Or, 0, MCC_EQ, false},
    {MS_B_BITXOR, MOP_Xor, MOP_Xor, 0, MCC_EQ, false},
    {MS_B_EQ, .cc = MCC_EQ, .compare = true},
    {MS_B_NE, .cc = MCC_NE, .compare = true},
    {MS_B_LT, .cc = MCC_LT, .compare = true},
    {MS_B_GT, .cc = MCC_GT, .compare = true},
    {MS_B_LE, .cc = MCC_LE, .compare = true},
    {MS_B_GE, .cc = MCC_GE, .compare = true},
};

static const HirBinOp *find_hir_binop(MsBinaryOp op) {
  for (size_t i = 0; i < MS_COUNT_OF(HIR_BIN_OPS); i++) {
    if (HIR_BIN_OPS[i].ms == op) return &HIR_BIN_OPS[i];
  }
  return NULL;
}

const MsExpr *hl_const_expr(Lower *cx, const MsRef *ref) {
  if (ref == NULL || ref->kind != MS_REF_CONSTANT) return NULL;
  const MsSymbolId id = fn_symbol_at(cx, ref->decl);
  const MsDecl *decl = id == 0 ? NULL : cx->program->symbols.ptr[id].decl;
  return decl != NULL && decl->kind == MS_D_CONST ? decl->u.konst.value : NULL;
}

static bool hl_is_null_expr(const MsNames *names, const MsExpr *e) {
  return e != NULL && (e->kind == MS_E_VOID || (e->kind == MS_E_NAME && ms_span_is_text(ms_names_span(names, e->u.sym), "null")));
}

static uint32_t hl_record_binop_method(Lower *cx, MsBinaryOp op, MirTy lty, MirTy rty, MirCc *cc_out) {
  static const MsHook ARITH[] = {
      [MS_B_ADD] = MS_HOOK_ADD,    [MS_B_SUB] = MS_HOOK_SUBTRACT,  [MS_B_MUL] = MS_HOOK_MULTIPLY,
      [MS_B_DIV] = MS_HOOK_DIVIDE, [MS_B_REM] = MS_HOOK_REMAINDER,
  };
  const MirTyData *ld = lty != MIR_NONE ? mir_ty_data(cx->module, lty) : NULL;
  if (ld == NULL || ld->kind != MK_TYPE) return MIR_NONE;
  const MsTy checked = lower_source_type(cx, lty);
  if (checked == MS_TY_NONE) return MIR_NONE;
  if ((size_t)op < MS_COUNT_OF(ARITH) && ARITH[op] != 0) {
    const uint32_t m = lower_named_method(cx, checked, ARITH[op]);
    if (m != MIR_NONE && cx->module->funcs.ptr[m].nparams == 2 && cx->module->funcs.ptr[m].params[1].ty == rty) {
      if (cc_out != NULL) *cc_out = (MirCc)0;
      return m;
    }
    return MIR_NONE;
  }
  if ((op != MS_B_LT && op != MS_B_GT && op != MS_B_LE && op != MS_B_GE) || lty != rty) return MIR_NONE;
  const uint32_t m = lower_named_method(cx, checked, MS_HOOK_COMPARE);
  if (m == MIR_NONE || cx->module->funcs.ptr[m].nparams != 2 || cx->module->funcs.ptr[m].ret != MIR_INT) {
    return MIR_NONE;
  }
  if (cc_out != NULL) {
    *cc_out = op == MS_B_LT ? MCC_LT : op == MS_B_GT ? MCC_GT : op == MS_B_LE ? MCC_LE : MCC_GE;
  }
  return m;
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

static MirValue hl_call_std_op(HirLowerCtx *hl, const MsSymbol *osym, const MirValue *args, uint32_t nargs,
                               MirTy arg_ty, MirTy ret_ty) {
  if (osym->native == MS_NATIVE_EXTERN) {
    const MirTy at[2] = {arg_ty, arg_ty};
    const MsSpan fn_sp = ms_names_span(hl->cx->program->names, osym->name);
    return mir_b_call_rt(hl->b, mir_extern_get(hl->cx->module, fn_sp, at, nargs, ret_ty, false, MR_NONE), args, nargs);
  }
  const LowerTarget tgt = lower_symbol_target(hl->cx, (MsSymbolId)(osym - hl->cx->program->symbols.ptr));
  return mir_b_call(hl->b, lower_instance(hl->cx, &tgt, NULL, 0, NULL), args, nargs);
}

static bool hl_opt_pat_case(const MsCheckProgram *prog, const MsArmPat *pat, uint32_t *out) {
  if (pat->bare) { *out = 1u; return true; }
  const MsExpr *p = pat->path;
  if (p == NULL || (p->kind != MS_E_NAME && p->kind != MS_E_MEMBER)) return false;
  const MsSpan nm = ms_names_span(prog->names, p->kind == MS_E_MEMBER ? p->u.member.name : p->u.sym);
  if (ms_span_is_text(nm, "some")) { *out = 1u; return true; }
  if (ms_span_is_text(nm, "null")) { *out = 0u; return true; }
  return false;
}

static bool hl_is_wildcard_arm(const MsCheckProgram *prog, const MsArm *arm) {
  if (arm->alts.len > 1 || arm->bare || arm->range_end != NULL) return false;
  if (arm->path == NULL) return true;
  return arm->path->kind == MS_E_NAME && ms_span_is_text(ms_names_span(prog->names, arm->path->u.sym), "_");
}

MirValue hl_eval_deref_op(HirLowerCtx *hl, HirOperand op, MirTy *ty_out) {
  MirValue v = hl_eval_op(hl, op, MIR_NONE, false);
  MirTy ty = mir_b_ty(hl->b, v);
  if (ty == MIR_PTR && op.place < hl->hfn->places.len) {
    const MirTy pty = hl_place_mty(hl->cx, hl->subst, hl->hfn, op.place, hl->receiver_mty);
    if (pty != MIR_NONE && pty != MIR_PTR && !mir_ty_data(hl->cx->module, pty)->is_opt) {
      ty = pty;
      v = mir_b_load(hl->b, v, ty);
    }
  }
  v = hl_deref_val(hl, v, &ty);
  if (ty_out != NULL) *ty_out = ty;
  return v;
}

static uint32_t hl_int_bits(MirTy ty) {
  return (ty == MIR_INT8 || ty == MIR_UINT8) ? 8u
         : (ty == MIR_INT16 || ty == MIR_UINT16) ? 16u
         : (ty == MIR_INT32 || ty == MIR_UINT32) ? 32u : 64u;
}

MirValue hl_mask_int(HirLowerCtx *hl, MirValue val, MirTy ty) {
  const uint32_t bits = hl_int_bits(ty);
  if (bits >= 64u) return val;
  if (hl_ty_is_unsigned(hl->cx->module, ty)) {
    return mir_b_binop(hl->b, MOP_And, val,
                       mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)((UINT64_C(1) << bits) - 1)), ty));
  }
  const MirValue up = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(64 - (int64_t)bits), ty);
  return mir_b_binary(hl->b, MB_ASHR, mir_b_binary(hl->b, MB_SHL, val, up), up);
}

MirValue hl_emit_string_cmp(HirLowerCtx *hl, MirValue lhs, MirValue rhs, bool eq_only) {
  static const MirParam sp[] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
  const MirValue a[2] = {lhs, rhs};
  return mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, eq_only ? "msrt_string_eq" : "msrt_string_compare",
                                              sp, 2, eq_only ? MIR_BOOL : MIR_INT, true),
                       a, 2);
}

static MirValue hl_order_val(MirBuilder *b, MirValue gt, MirValue lt) {
  const MirValue g = mir_b_select(b, gt, mir_b_iconst(b, 1), mir_b_iconst(b, 0));
  const MirValue l = mir_b_select(b, lt, mir_b_iconst(b, 1), mir_b_iconst(b, 0));
  return mir_b_binop(b, MOP_ISub, g, l);
}

MirValue hl_emit_compare_val(HirLowerCtx *hl, MirValue lhs, MirValue rhs, MirTy ty) {
  if (ty == MIR_STR) return hl_emit_string_cmp(hl, lhs, rhs, false);
  if (hl_ty_is_float(ty)) {
    const MirValue a = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_Cmp, lhs, rhs, mir_imm_cc(MCC_GT), MIR_BOOL),
                                    mir_b_emit2(hl->b, MOP_Cmp, lhs, rhs, mir_imm_cc(MCC_LT), MIR_BOOL));
    const MirValue b = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_Cmp, lhs, lhs, mir_imm_cc(MCC_NE), MIR_BOOL),
                                    mir_b_emit2(hl->b, MOP_Cmp, rhs, rhs, mir_imm_cc(MCC_NE), MIR_BOOL));
    return mir_b_binop(hl->b, MOP_IAdd, a, b);
  }
  const bool uns = hl_ty_is_unsigned(hl->cx->module, ty);
  return hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_Cmp, lhs, rhs, mir_imm_cc(uns ? MCC_UGT : MCC_GT), MIR_BOOL),
                      mir_b_emit2(hl->b, MOP_Cmp, lhs, rhs, mir_imm_cc(uns ? MCC_ULT : MCC_LT), MIR_BOOL));
}

MirValue hl_emit_eq_val(HirLowerCtx *hl, MirValue lhs, MirValue rhs, MirTy ty) {
  if (ty == MIR_STR) return hl_emit_string_cmp(hl, lhs, rhs, true);
  if (hl_ty_is_float(ty) || hl_ty_is_int_or_bool(hl->cx->module, ty) || ty == MIR_PTR) {
    return mir_b_emit2(hl->b, MOP_Cmp, lhs, rhs, mir_imm_cc(MCC_EQ), MIR_BOOL);
  }
  if (mir_ty_data(hl->cx->module, ty)->kind == MK_ARRAY) return lower_array_eq(hl->cx, hl->b, lhs, rhs, ty);
  const MsTy checked = lower_source_type(hl->cx, ty);
  const uint32_t method = checked == MS_TY_NONE ? MIR_NONE : lower_own_method(hl->cx, checked, MS_PROPERTY_EQUAL);
  if (method != MIR_NONE && hl->b->func.name != hl->cx->module->funcs.ptr[method].name) {
    return mir_b_call2(hl->b, method, lhs, rhs);
  }
  return lower_slot_eq(hl->cx, hl->b, lhs, rhs, ty);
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
            const MirValue some_p = mir_b_emit1(hl->b, MOP_PtrField, va, mir_imm_altfield(mir_b_opt_alt(hl->b, sty), MIR_OPT_SOME, 0), MIR_PTR);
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
    const bool dst_is_ref_ty = rv->ty != MS_TY_NONE && ms_ty_is(&hl->cx->program->types, rv->ty, MS_BUILTIN_Ref);
    const bool want = !rv->flag && !res_view && !iter_opt_move && !dst_is_ref_ty;
    MirTy raw_ty = MIR_VOID;
    MirValue val = hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, want, &raw_ty), want);
    const MirTy vty = mir_b_ty(hl->b, val);
    const MirTyData *vd = vty != MIR_NONE ? mir_ty_data(hl->cx->module, vty) : NULL;
    if (rv->flag && vd != NULL && vd->kind == MK_IFACE && dst_ty != vty && dst_ty != MIR_VOID) {
      const MirValue data = mir_b_emit1(hl->b, MOP_Leaf, val, mir_imm_kind(MWD_DATA), MIR_PTR);
      if (dd != NULL && dd->kind == MK_REF) {
        val = mir_b_emit1(hl->b, MOP_Conv, data, mir_imm_none(), dst_ty);
      } else {
        val = mir_b_load(hl->b, data, dst_ty);
      }
    } else if (vty == MIR_PTR && dst_ty != MIR_PTR && dst_ty != MIR_VOID) {
      const MsTy sty = rv->a.place < hl->hfn->places.len ? hl->hfn->places.ptr[rv->a.place].ty : MS_TY_NONE;
      const bool raw_is_ptr_val = raw_ty != MIR_PTR || ms_ty_is(&hl->cx->program->types, sty, MS_BUILTIN_Ptr) ||
                                  ms_ty_is(&hl->cx->program->types, sty, MS_BUILTIN_ConstPtr);
      if (dd != NULL && dd->kind == MK_REF) val = mir_b_emit1(hl->b, MOP_Conv, val, mir_imm_none(), dst_ty);
      else if (dd != NULL && dd->is_opt && dd->elem == MIR_PTR && raw_is_ptr_val) {
        val = want ? mir_b_opt_some(hl->b, val, dst_ty) : mir_b_opt_view(hl->b, val, dst_ty);
      } else if (dd != NULL && dd->is_opt) {
        const LowerPick pk = lower_pick_begin(hl->b, mir_b_icmp(hl->b, MCC_EQ, val, mir_b_ptr_null(hl->b)), dst_ty,
                                              want ? MM_MOVE : MM_BORROW);
        lower_pick_else(hl->b, &pk, mir_b_opt_none(hl->b, dst_ty));
        MirValue ld = mir_b_load(hl->b, val, dd->elem);
        if (want && mir_needs_clone(hl->cx->module, dd->elem)) ld = hl_emit_clone(hl, ld, dd->elem);
        val = lower_pick_end(hl->b, &pk, want ? mir_b_opt_some(hl->b, ld, dst_ty) : mir_b_opt_view(hl->b, ld, dst_ty));
      } else {
        val = mir_b_load(hl->b, val, dst_ty);
        if (want && mir_needs_clone(hl->cx->module, dst_ty)) val = hl_emit_clone(hl, val, dst_ty);
      }
    } else if (vd != NULL && vd->is_opt && (dst_ty == vd->elem || (dd != NULL && dd->kind == MK_REF && dd->elem == vd->elem))) {
      val = mir_b_opt_get(hl->b, val, vd->elem);
      if (dd != NULL && dd->kind == MK_REF) {
        const MirValue tmp = mir_b_slot(hl->b, vd->elem);
        mir_b_store(hl->b, tmp, val);
        val = mir_b_emit1(hl->b, MOP_Conv, tmp, mir_imm_none(), dst_ty);
      } else if (want && rv->a.mode != HIR_MOVE && mir_needs_clone(hl->cx->module, vd->elem)) {
        val = hl_emit_clone(hl, val, vd->elem);
      }
    } else if (dd != NULL && dd->is_opt && vty == dd->elem) {
      val = want ? mir_b_opt_some(hl->b, val, dst_ty) : mir_b_opt_view(hl->b, val, dst_ty);
    }
    out = hl_coerce_ref(hl, val, dst_ty, want);
    break;
  }
  case HRV_ADDR_OF: {
    const MirTyData *dd = dst_ty != MIR_NONE ? mir_ty_data(hl->cx->module, dst_ty) : NULL;
    if (dst_ty == MIR_PTR || (dd != NULL && dd->kind == MK_REF)) {
      MirTy pty = MIR_NONE;
      const MirValue addr = hl_place_addr(hl, rv->a.place, &pty);
      if (pty == dst_ty && dd != NULL && dd->kind == MK_REF) {
        out = mir_b_load(hl->b, addr, dst_ty);
      } else {
        out = dst_ty != MIR_NONE && mir_b_ty(hl->b, addr) != dst_ty ? mir_b_emit1(hl->b, MOP_Conv, addr, mir_imm_none(), dst_ty)
                                                                    : addr;
      }
    } else {
      out = hl_eval_op(hl, rv->a, dst_ty, false);
    }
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
  case HRV_MAKE_LIST:
    out = hl_emit_array_init(hl, dst_ty, rv->args, rv->nargs, false);
    break;
  case HRV_MAKE_MAP:
    out = hl_emit_empty_map(hl, dst_ty);
    break;
  case HRV_MAKE_CLOSURE:
    out = hl_emit_closure(hl, rv->ref_id, dst_ty);
    break;
  case HRV_REF: {
    const MsRef *ref = ms_facts_ref(hl->facts, rv->ref_id);
    if (rv->expr != NULL && rv->expr->kind == MS_E_NAME && lower_name_is(hl->cx, rv->expr->u.sym, "__LINE__")) {
      out = mir_b_iconst(hl->b, (int64_t)rv->expr->pos.line);
    } else if (rv->expr != NULL && rv->expr->kind == MS_E_NAME && lower_name_is(hl->cx, rv->expr->u.sym, "__FILE__")) {
      out = mir_b_str_lit(hl->b, ms_names_span(hl->cx->program->names, hl->cx->program->modules.ptr[hl->hfn->module].file));
    } else if ((ref == NULL || ref->kind == MS_REF_NONE) && rv->expr != NULL && rv->expr->kind == MS_E_MEMBER &&
        rv->a.place != HIR_NO_PLACE) {
      const HirLocal aroot = hl_root_local(hl, rv->a.place);
      const bool moves = rv->a.mode == HIR_MOVE &&
                         (aroot == HIR_NO_LOCAL || hl->borrowed_local == NULL || hl->borrowed_local[aroot] == 0);
      const MirValue raw_base = hl_eval_op(hl, rv->a, MIR_NONE, moves);
      const MirTy raw_bty = mir_b_ty(hl->b, raw_base);
      MirTy bty = MIR_VOID;
      MirValue base = hl_deref_val(hl, raw_base, &bty);
      const MirTyData *bd = mir_ty_data(hl->cx->module, bty);
      if (bd != NULL && bd->is_opt) { bty = bd->elem; base = mir_b_opt_get(hl->b, base, bty); bd = mir_ty_data(hl->cx->module, bty); }
      const uint32_t fi = hl_member_field_index(hl->cx, bty, rv->expr->u.member.name);
      const MirTy fty = hl->cx->module->type_defs.ptr[bd->id].fields[fi].ty;
      const MsTy fms = rv->ty != MS_TY_NONE
                           ? ms_ty_subst(&hl->cx->program->types, rv->ty, hl->subst->vars, hl->subst->args, hl->subst->count)
                           : MS_TY_NONE;
      const bool field_is_res = fms != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, fms);
      out = mir_b_type_get(hl->b, base, bd->id, fi, fty);
      if (!field_is_res && mir_needs_clone(hl->cx->module, fty)) {
        const MirValue bd_val = moves ? raw_base : MIR_NONE;
        out = hl_emit_clone_dropping(hl, out, fty, &bd_val, NULL, bd_val != MIR_NONE ? 1u : 0u);
      }
      if (moves && mir_needs_drop(hl->cx->module, raw_bty)) mir_b_drop(hl->b, raw_base);
    } else if (ref != NULL && ref->kind == MS_REF_CASE) {
      const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
      out = d->is_opt ? mir_b_opt_none(hl->b, dst_ty)
                      : mir_b_emit(hl->b, MOP_AltNew, NULL, 0, mir_imm_case(d->id, ref->index), dst_ty);
    } else if (ref != NULL && ref->kind == MS_REF_CONSTANT) {
      const MsExpr *ce = hl_const_expr(hl->cx, ref);
      const MirValue view =
          ce != NULL ? lower_constant_view(hl->cx, hl->b, &hl->cx->program->modules.ptr[ref->decl.module].facts, ce)
                     : MIR_NONE;
      out = view != MIR_NONE ? view : hl_emit_default_val(hl, ref->decl.module, ce, dst_ty);
      const MirTyData *dd = dst_ty != MIR_NONE ? mir_ty_data(hl->cx->module, dst_ty) : NULL;
      if (out != MIR_NONE && dd != NULL && dd->is_opt && mir_b_ty(hl->b, out) == dd->elem) {
        out = view != MIR_NONE ? mir_b_opt_view(hl->b, out, dst_ty) : mir_b_opt_some(hl->b, out, dst_ty);
      }
    } else if (ref != NULL && (ref->kind == MS_REF_FUNCTION || (ref->kind == MS_REF_NATIVE && rv->a.place == HIR_NO_PLACE))) {
      out = hl_emit_fn_val(hl, rv, ref, dst_ty);
    } else if (ref != NULL && (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_OPERATION)) {
      out = hl_emit_bound_method(hl, rv, ref, dst_ty);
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
    MirTy ty = MIR_NONE;
    const MirValue v = hl_eval_deref_op(hl, rv->a, &ty);
    if (mir_ty_data(hl->cx->module, ty)->kind == MK_VEC) {
      (void)hl_emit_simd_method(hl, ms_span_of_text(ms_simd_unary_method((MsUnaryOp)rv->op)), &v, 1, &out);
      break;
    }
    if (rv->op == MS_U_PLUS) out = v;
    else if (rv->op == MS_U_NOT) out = mir_b_emit1(hl->b, MOP_Unary, v, mir_imm_kind(MU_NOT), MIR_BOOL);
    else if (rv->op == MS_U_BITNOT) {
      const int64_t mask = ty == MIR_UINT8 ? 0xff : ty == MIR_UINT16 ? 0xffff : ty == MIR_UINT32 ? 0xffffffffLL : -1;
      out = mir_b_emit2(hl->b, MOP_Xor, v, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(mask), ty), mir_imm_none(), ty);
    }
    else if (hl_ty_is_float(ty)) out = mir_b_emit1(hl->b, MOP_Unary, v, mir_imm_kind(MU_NEG), ty);
    else if (!hl_ty_is_int_or_bool(hl->cx->module, ty)) {
      const MsSymbol *osym = hl_value_op_sym(hl->cx, ty, "negate");
      if (osym != NULL) {
        out = hl_call_std_op(hl, osym, &v, 1, ty, ty);
      } else {
        const uint32_t m = lower_named_method(hl->cx, lower_source_type(hl->cx, ty), MS_HOOK_NEGATE);
        out = m != MIR_NONE ? mir_b_call1(hl->b, m, v) : MIR_NONE;
      }
      hl_emit_unwind_check(hl);
    } else {
      out = mir_b_emit2(hl->b, MOP_ISubChk, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), ty), v, mir_imm_none(), ty);
      hl_emit_fault_site(hl, out);
    }
    break;
  }
  case HRV_BINARY: {
    MirTy lty = MIR_NONE, rty = MIR_NONE;
    const MirValue lhs = hl_eval_deref_op(hl, rv->a, &lty);
    const MirValue rhs = hl_eval_deref_op(hl, rv->b, &rty);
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
        out = rv->op == MS_B_NE ? some : mir_b_emit1(hl->b, MOP_Unary, some, mir_imm_kind(MU_NOT), MIR_BOOL);
        break;
      }
      if (lty == MIR_VOID) { out = mir_b_bconst(hl->b, rv->op == MS_B_EQ); break; }
      if ((r_null && lty == MIR_PTR) || (l_null && rty == MIR_PTR)) {
        out = mir_b_icmp(hl->b, rv->op == MS_B_EQ ? MCC_EQ : MCC_NE, r_null ? lhs : rhs, mir_b_ptr_null(hl->b));
        break;
      }
      if (lty == MIR_PTR) { out = mir_b_emit2(hl->b, MOP_Cmp, lhs, rhs, mir_imm_cc(rv->op == MS_B_EQ ? MCC_EQ : MCC_NE), MIR_BOOL); break; }
      if (hl_is_plain_enum_ty(hl->cx->module, lty)) {
        out = mir_b_icmp(hl->b, rv->op == MS_B_EQ ? MCC_EQ : MCC_NE, mir_b_alt_tag(hl->b, lhs), mir_b_alt_tag(hl->b, rhs));
        break;
      }
      const MirTyData *ld = mir_ty_data(hl->cx->module, lty);
      if (lty == rty && ld != NULL &&
          (ld->kind == MK_TYPE || ld->kind == MK_ALTERNATIVE || ld->kind == MK_ARRAY ||
           (ld->kind == MK_OBJ && ld->obj_class == MIR_OBJ_COLLECTION))) {
        const MirValue eq = hl_emit_eq_val(hl, lhs, rhs, lty);
        hl_emit_unwind_check(hl);
        out = rv->op == MS_B_NE ? mir_b_emit1(hl->b, MOP_Unary, eq, mir_imm_kind(MU_NOT), MIR_BOOL) : eq;
        break;
      }
    }
    if (rv->op == MS_B_SHL || rv->op == MS_B_SHR || rv->op == MS_B_USHR) {
      const bool r_uns = hl_ty_is_unsigned(hl->cx->module, rty);
      const MirValue cnt = rty == MIR_INT ? rhs : mir_b_emit1(hl->b, MOP_Conv, rhs, mir_imm_none(), MIR_INT);
      if (!r_uns) {
        const MirBlock ok_bb = lower_branch_fail(hl->b, mir_b_icmp(hl->b, MCC_LT, cnt, mir_b_iconst(hl->b, 0)), true, true);
        hl_panic_with_repr(hl, "shift count must not be negative, found ", cnt, MIR_INT);
        mir_b_switch_to(hl->b, ok_bb);
      }
      const MirValue past = r_uns ? mir_b_emit2(hl->b, MOP_Cmp, rhs,
                                                mir_b_emit0(hl->b, MOP_Const, mir_imm_int(63), rty),
                                                mir_imm_cc(MCC_UGT), MIR_BOOL)
                                  : mir_b_icmp(hl->b, MCC_GT, cnt, mir_b_iconst(hl->b, 63));
      const bool l_signed = !hl_ty_is_unsigned(hl->cx->module, lty);
      const uint32_t lbits = hl_int_bits(lty);
      const MirValue sh_amt = lty == rty ? rhs : mir_b_emit1(hl->b, MOP_Conv, rhs, mir_imm_none(), lty);
      if (rv->op == MS_B_SHR && l_signed) {
        out = mir_b_binary(hl->b, MB_ASHR, lhs, mir_b_select(hl->b, past, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(63), lty), sh_amt));
      } else if (rv->op == MS_B_SHL) {
        out = mir_b_select(hl->b, past, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), lty),
                           hl_mask_int(hl, mir_b_binary(hl->b, MB_SHL, lhs, sh_amt), lty));
      } else if (l_signed && lbits < 64u) {
        const MirValue bits = mir_b_binop(hl->b, MOP_And, mir_b_emit1(hl->b, MOP_Conv, lhs, mir_imm_none(), MIR_INT),
                                          mir_b_iconst(hl->b, (int64_t)((UINT64_C(1) << lbits) - 1)));
        const MirValue res = mir_b_select(hl->b, past, mir_b_iconst(hl->b, 0), mir_b_binary(hl->b, MB_LSHR, bits, cnt));
        const MirValue up = mir_b_iconst(hl->b, 64 - (int64_t)lbits);
        out = mir_b_emit1(hl->b, MOP_Conv, mir_b_binary(hl->b, MB_ASHR, mir_b_binary(hl->b, MB_SHL, res, up), up),
                          mir_imm_none(), lty);
      } else {
        out = mir_b_select(hl->b, past, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), lty),
                           mir_b_binary(hl->b, MB_LSHR, lhs, sh_amt));
      }
      break;
    }
    MirCc rec_cc = (MirCc)0;
    const uint32_t rec_m = hl_record_binop_method(hl->cx, (MsBinaryOp)rv->op, lty, rty, &rec_cc);
    if (rec_m != MIR_NONE) {
      const MirValue ans = mir_b_call2(hl->b, rec_m, lhs, rhs);
      hl_emit_unwind_check(hl);
      out = rec_cc != (MirCc)0 ? mir_b_icmp(hl->b, rec_cc, ans, mir_b_iconst(hl->b, 0)) : ans;
      break;
    }
    const MirTyData *lbd = mir_ty_data(hl->cx->module, lty);
    if (lty == rty && lbd != NULL && lbd->kind == MK_OBJ && lbd->obj_class == MIR_OBJ_VALUE) {
      const char *w = rv->op == MS_B_ADD ? "add" : rv->op == MS_B_SUB ? "subtract" : rv->op == MS_B_MUL ? "multiply"
                      : rv->op == MS_B_DIV ? "quotient" : rv->op == MS_B_REM ? "modulo"
                      : (rv->op == MS_B_EQ || rv->op == MS_B_NE) ? "equal" : "compare";
      const MsSymbol *osym = hl_value_op_sym(hl->cx, lty, w);
      bool cmp = rv->op != MS_B_ADD && rv->op != MS_B_SUB && rv->op != MS_B_MUL && rv->op != MS_B_DIV &&
                 rv->op != MS_B_REM && rv->op != MS_B_EQ && rv->op != MS_B_NE;
      if (osym == NULL && (rv->op == MS_B_EQ || rv->op == MS_B_NE)) {
        osym = hl_value_op_sym(hl->cx, lty, "compare");
        cmp = true;
      }
      const MirTy oret = cmp ? MIR_INT : (rv->op == MS_B_EQ || rv->op == MS_B_NE) ? MIR_BOOL : lty;
      const MirValue oa[2] = {lhs, rhs};
      const MirValue ores = hl_call_std_op(hl, osym, oa, 2, lty, oret);
      hl_emit_unwind_check(hl);
      const HirBinOp *obo = find_hir_binop((MsBinaryOp)rv->op);
      out = cmp ? mir_b_icmp(hl->b, obo->cc, ores, mir_b_iconst(hl->b, 0))
                : (rv->op == MS_B_NE ? mir_b_emit1(hl->b, MOP_Unary, ores, mir_imm_kind(MU_NOT), MIR_BOOL) : ores);
      break;
    }
    const HirBinOp *bo = find_hir_binop((MsBinaryOp)rv->op);
    if (lty == MIR_STR) {
      if (rv->op == MS_B_ADD) {
        const MirTy st2[2] = {MIR_STR, MIR_STR};
        const MirValue a[2] = {lhs, rhs};
        out = hl_call_join(hl, "msrt_string_concat", st2, 2, a, MR_STRING_CONCAT);
      } else if (rv->op == MS_B_EQ || rv->op == MS_B_NE) {
        const MirValue eq = hl_emit_string_cmp(hl, lhs, rhs, true);
        out = rv->op == MS_B_NE ? mir_b_emit1(hl->b, MOP_Unary, eq, mir_imm_kind(MU_NOT), MIR_BOOL) : eq;
      } else {
        out = mir_b_icmp(hl->b, bo->cc, hl_emit_string_cmp(hl, lhs, rhs, false), mir_b_iconst(hl->b, 0));
      }
      break;
    }
    if (bo->compare) {
      const MirCc cc = hl_ty_is_unsigned(hl->cx->module, lty) ? mir_cc_unsigned(bo->cc) : bo->cc;
      out = mir_b_emit2(hl->b, MOP_Cmp, lhs, rhs, mir_imm_cc(cc), MIR_BOOL);
    } else if (hl_ty_is_float(lty)) {
      out = mir_b_binary(hl->b, bo->fk, lhs, rhs);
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
  case HRV_PROBE:
    out = hl_emit_probe(hl, rv, dst_ty);
    break;
  case HRV_TAG: {
    MirTy ity = MIR_VOID;
    MirValue v = hl_load_operand(hl, rv->a, false, &ity);
    if (ity == MIR_PTR || rv->flag) {
      if (ity != MIR_PTR) v = mir_b_emit1(hl->b, MOP_Conv, v, mir_imm_none(), MIR_PTR);
      out = mir_b_emit2(hl->b, MOP_Cmp, v, mir_b_ptr_null(hl->b), mir_imm_cc(MCC_NE), MIR_BOOL);
      break;
    }
    v = hl_deref_val(hl, v, &ity);
    out = mir_ty_data(hl->cx->module, ity)->is_opt
              ? mir_b_opt_is_some(hl->b, v)
              : mir_b_icmp(hl->b, MCC_EQ, mir_b_alt_tag(hl->b, v), mir_b_iconst(hl->b, 0));
    break;
  }
  case HRV_LEN: {
    MirTy ity = MIR_VOID;
    MirValue v = hl_deref_val(hl, hl_load_operand(hl, rv->a, false, &ity), &ity);
    const MirTyData *d = mir_ty_data(hl->cx->module, ity);
    if (d->is_opt) { ity = d->elem; v = mir_b_opt_get(hl->b, v, ity); }
    uint32_t alen = 0;
    if (hl_array_info(hl->cx, ity, &alen, NULL)) {
      out = mir_b_iconst(hl->b, (int64_t)alen);
      break;
    }
    MirValue raw = MIR_NONE;
    lower_buf_parts(hl->cx->module, hl->b, v, ity, NULL, &raw, NULL);
    out = mir_b_ty(hl->b, raw) == MIR_INT ? raw : mir_b_emit1(hl->b, MOP_Conv, raw, mir_imm_none(), MIR_INT);
    break;
  }
  case HRV_ITER_INIT: out = hl_emit_iter_init(hl, rv); break;
  case HRV_ITER_NEXT: out = hl_emit_iter_next(hl, rv); break;
  case HRV_BENCH_SINK: {
    MirTy ity = MIR_VOID;
    const MirValue v = hl_load_operand(hl, rv->a, false, &ity);
    if (v != MIR_NONE && ity != MIR_VOID) {
      const MirParam sp[2] = {{MIR_PTR, MM_BORROW}, {MIR_PTR, MM_BORROW}};
      const MirValue sa[2] = {lower_shape(hl->cx, hl->b, ity), mir_b_slot_with(hl->b, ity, v, false)};
      (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msstd_bench_sink", sp, 2, MIR_VOID, false), sa, 2);
    }
    return mir_b_unit(hl->b);
  }
  default:
    out = mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    break;
  }
  if (out == MIR_NONE) return MIR_NONE;
  const bool conv_owned = !(rv->kind == HRV_USE && rv->flag);
  return mir_b_ty(hl->b, out) != dst_ty ? hl_apply_conv(hl, ast, out, conv_owned) : out;
}

static bool hl_emit_pat_branch(HirLowerCtx *hl, const MsArmPat *pat, MirTy sty, bool is_alt, bool is_opt,
                               bool is_iface, MsTy scrut_ms, MirValue scrut, MirValue tag, MirBlock hit,
                               MirBlock next) {
  if (pat->range_end != NULL) {
    const bool uns = sty == MIR_UINT8 || sty == MIR_UINT16 || sty == MIR_UINT32 || sty == MIR_UINT64;
    const MirValue lo = hl_emit_literal_expr(hl, hl->hfn->module, pat->path, sty);
    const MirValue hi = hl_emit_literal_expr(hl, hl->hfn->module, pat->range_end, sty);
    const MirValue ge = mir_b_emit2(hl->b, MOP_Cmp, scrut, lo, mir_imm_cc(uns ? MCC_UGE : MCC_GE), MIR_BOOL);
    const MirBlock hi_bb = mir_b_new_block(hl->b);
    mir_b_cond(hl->b, ge, hi_bb, next);
    mir_b_seal_block(hl->b, hi_bb);
    mir_b_switch_to(hl->b, hi_bb);
    const MirCc hi_cc = pat->range_inclusive ? (uns ? MCC_ULE : MCC_LE) : (uns ? MCC_ULT : MCC_LT);
    const MirValue le = mir_b_emit2(hl->b, MOP_Cmp, scrut, hi, mir_imm_cc(hi_cc), MIR_BOOL);
    mir_b_cond(hl->b, le, hit, next);
    return true;
  }
  MirValue eq = MIR_NONE;
  if (is_alt) {
    uint32_t kase = 0;
    if (is_opt) (void)hl_opt_pat_case(hl->cx->program, pat, &kase);
    else kase = ms_facts_ref(hl->facts, pat->id)->index;
    eq = mir_b_icmp(hl->b, MCC_EQ, tag, mir_b_iconst(hl->b, (int64_t)kase));
  } else if (is_iface) {
    const uint32_t vt = lower_vtable(hl->cx, hl->subst, ms_facts_type(hl->facts, pat->id), scrut_ms);
    if (vt == MIR_NONE) return false;
    eq = mir_b_emit1(hl->b, MOP_IfaceNew, scrut, (MirImm){.tag = MI_VTABLE, .a = vt, .b = 2}, MIR_BOOL);
  } else if (sty == MIR_STR) {
    eq = hl_emit_string_cmp(hl, scrut, hl_emit_literal_expr(hl, hl->hfn->module, pat->path, MIR_STR), true);
  } else if (sty == MIR_BOOL && pat->path->kind == MS_E_BOOL) {
    eq = pat->path->u.flag ? scrut : mir_b_emit1(hl->b, MOP_Unary, scrut, mir_imm_kind(MU_NOT), MIR_BOOL);
  } else {
    eq = mir_b_emit2(hl->b, MOP_Cmp, scrut, hl_emit_literal_expr(hl, hl->hfn->module, pat->path, sty),
                     mir_imm_cc(MCC_EQ), MIR_BOOL);
  }
  mir_b_cond(hl->b, eq, hit, next);
  return true;
}

bool hl_emit_switch(HirLowerCtx *hl, const HirTerm *t) {
  MirTy sty = MIR_VOID;
  const MirValue scrut = hl_deref_val(hl, hl_load_operand(hl, t->value, false, &sty), &sty);
  const MirTyData *sd = mir_ty_data(hl->cx->module, sty);
  const bool is_alt = sd->kind == MK_ALTERNATIVE, is_iface = sd->kind == MK_IFACE, is_opt = is_alt && sd->is_opt;
  const MsTy scrut_ms =
      is_iface && t->expr->u.match.scrutinee != NULL
          ? ms_ty_subst(&hl->cx->program->types, ms_facts_type(hl->facts, t->expr->u.match.scrutinee->id),
                        hl->subst->vars, hl->subst->args, hl->subst->count)
          : MS_TY_NONE;
  const MirValue tag = is_alt ? (is_opt ? mir_b_select(hl->b, mir_b_opt_is_some(hl->b, scrut), mir_b_iconst(hl->b, 1),
                                                       mir_b_iconst(hl->b, 0))
                                        : mir_b_alt_tag(hl->b, scrut))
                              : scrut;
  /* Emit one MIR MT_SWITCH jump table for multi-case enum matches (including or-patterns). */
  if (is_alt && !is_opt && t->narms >= 3) {
    uint32_t total_cases = 0;
    for (uint32_t i = 0; i + 1 < t->narms; i++) {
      const HirSwitchArm sw = t->arms[i];
      const MsArm *arm = t->expr->u.match.arms.ptr[sw.arm_index];
      if (hl_is_wildcard_arm(hl->cx->program, arm)) { total_cases = 0; break; }
      total_cases += sw.alt_index != UINT32_MAX ? 1u : ms_arm_pat_count(arm);
    }
    if (total_cases >= 3) {
      MirCase *cases = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirCase, total_cases);
      uint32_t ci = 0;
      for (uint32_t i = 0; i + 1 < t->narms; i++) {
        const HirSwitchArm sw = t->arms[i];
        const MsArm *arm = t->expr->u.match.arms.ptr[sw.arm_index];
        const MirBlock hit = hl->mblocks[sw.target];
        const uint32_t p0 = sw.alt_index != UINT32_MAX ? sw.alt_index : 0u;
        const uint32_t p1 = sw.alt_index != UINT32_MAX ? sw.alt_index + 1u : ms_arm_pat_count(arm);
        for (uint32_t p = p0; p < p1; p++) {
          const MsArmPat pat = ms_arm_pat_at(arm, p);
          const uint32_t kase = ms_facts_ref(hl->facts, pat.id)->index;
          cases[ci++] = (MirCase){.value = (int64_t)kase, .target = {.block = hit}};
        }
      }
      mir_b_switch(hl->b, tag, cases, ci, hl->mblocks[t->arms[t->narms - 1].target]);
      return true;
    }
  }
  for (uint32_t i = 0; i < t->narms; i++) {
    const HirSwitchArm sw = t->arms[i];
    const MsArm *arm = t->expr->u.match.arms.ptr[sw.arm_index];
    const MirBlock hit = hl->mblocks[sw.target];
    if (hl_is_wildcard_arm(hl->cx->program, arm) || i + 1 == t->narms) {
      mir_b_jmp(hl->b, hit);
      return true;
    }
    const uint32_t p0 = sw.alt_index != UINT32_MAX ? sw.alt_index : 0u;
    const uint32_t p1 = sw.alt_index != UINT32_MAX ? sw.alt_index + 1u : ms_arm_pat_count(arm);
    for (uint32_t p = p0; p < p1; p++) {
      const MsArmPat pat = ms_arm_pat_at(arm, p);
      const MirBlock next = mir_b_new_block(hl->b);
      if (!hl_emit_pat_branch(hl, &pat, sty, is_alt, is_opt, is_iface, scrut_ms, scrut, tag, hit, next)) return false;
      mir_b_seal_block(hl->b, next);
      mir_b_switch_to(hl->b, next);
    }
  }
  mir_b_jmp(hl->b, hl->mblocks[t->target]);
  return true;
}

void hl_emit_map_insert(HirLowerCtx *hl, HirPlaceId dst, const HirRvalue *rv, MirTy dst_ty) {
  const MsTy src = lower_source_type(hl->cx, dst_ty);
  MsName add = MS_NAME_EMPTY;
  (void)ms_names_find(hl->cx->program->names, ms_span_of_text("add"), &add);
  const uint32_t add_fn = lower_operation_method(hl->cx, src, add, NULL, 0, MS_TY_NONE, false);
  const MirFunc *af = &hl->cx->module->funcs.ptr[add_fn];
  const MirTy kty = af->params[1].ty, vty = af->params[2].ty;
  const MirValue dst_addr = hl_place_addr(hl, dst, NULL);
  const MirValue k = hl_eval_op(hl, rv->a, kty, true);
  const uint32_t imark = hl->inflight_len;
  const MsTy kms = rv->a.place < hl->hfn->places.len
                       ? lower_apply_subst(hl->cx, hl->subst, hl->hfn->places.ptr[rv->a.place].ty)
                       : MS_TY_NONE;
  hl_inflight_push(hl, k, kms, false);
  const MirValue v = hl_eval_op(hl, rv->b, vty, true);
  hl->inflight_len = imark;
  const MirValue a[3] = {dst_addr, k, v};
  (void)mir_b_call(hl->b, add_fn, a, 3);
  hl_emit_unwind_check(hl);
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
    mir_b_cond_enter(b, f, run, done);
  }
  if (dst < hl->hfn->places.len && hl->hfn->places.ptr[dst].proj_len == 0 && hl->res_live != NULL) {
    const HirLocal root = hl->hfn->places.ptr[dst].root;
    if (hl->res_live[root] != MIR_NONE) mir_b_store(b, hl->res_live[root], mir_b_bconst(b, false));
  }
  const MirFunc *cf = &cx->module->funcs.ptr[closer];
  if (cf->has_slot_result) {
    const MirValue res = hl_emit_shielded_close_result(hl, cf->slot_result, addr);
    const MirTy rty = mir_b_ty(b, res);
    uint32_t ralt = 0;
    const bool is_temp = dst < hl->hfn->places.len &&
                         (hl->hfn->locals.ptr[hl->hfn->places.ptr[dst].root].flags & HIR_LF_TEMP) != 0;
    if (!is_temp && hl->close_err_slot != MIR_NONE && lower_result_def(cx->module, rty, &ralt) &&
        cx->module->alts.ptr[ralt].cases[1].nfields > 0 && cx->module->alts.ptr[ralt].cases[1].fields[0].ty == hl->err_ty) {
      const MirValue is_err = mir_b_icmp(b, MCC_NE, mir_b_alt_tag(b, res), mir_b_iconst(b, 0));
      const MirBlock err_bb = mir_b_new_block(b), ok_bb = mir_b_new_block(b), after = mir_b_new_block(b);
      mir_b_cond_seal(b, is_err, err_bb, ok_bb);
      mir_b_switch_to(b, err_bb);
      const MirValue err = mir_b_alt_take(b, res, ralt, 1, 0, hl->err_ty);
      if (mir_needs_drop(cx->module, rty)) mir_b_alt_release(b, res, ralt, 1, 1u);
      if (mid_fn) {
        hl_emit_cur_ssa_drops(hl);
        hl_emit_live_cleanup(hl, false);
        mir_b_ret(b, mir_b_emit(b, MOP_AltNew, &err, 1, mir_imm_case(hl->ret_alt_id, 1), b->func.ret));
      } else {
        const MirValue prev = mir_b_load(b, hl->close_err_slot, hl->opt_err_ty);
        const MirBlock keep_bb = mir_b_new_block(b), drop_bb = mir_b_new_block(b);
        mir_b_cond_seal(b, mir_b_opt_is_some(b, prev), drop_bb, keep_bb);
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
      mir_b_enter(b, after);
    } else {
      lower_close_check(b, res);
      hl_emit_unwind_check(hl);
    }
  } else {
    hl_call_void_rt(hl, "msrt_shield_enter");
    (void)mir_b_call1(b, closer, addr);
    hl_call_void_rt(hl, "msrt_shield_exit");
    hl_emit_unwind_check(hl);
  }
  if (done != MIR_NONE) {
    mir_b_jmp(b, done);
    mir_b_enter(b, done);
  }
}

MirValue hl_emit_return_with_close_err(HirLowerCtx *hl, MirValue rv, MirTy ret_ty) {
  if (hl->close_err_slot == MIR_NONE) return rv;
  MirBuilder *b = hl->b;
  const MirValue ce = mir_b_load(b, hl->close_err_slot, hl->opt_err_ty);
  const LowerPick outer = lower_pick_begin(b, mir_b_opt_is_some(b, ce), ret_ty, MM_MOVE);
  const MirValue err = mir_b_opt_unbox(b, ce, hl->err_ty);
  mir_b_store(b, hl->close_err_slot, mir_b_opt_none(b, hl->opt_err_ty));
  const LowerPick inner = lower_pick_begin(b, mir_b_icmp(b, MCC_EQ, mir_b_alt_tag(b, rv), mir_b_iconst(b, 0)), ret_ty, MM_MOVE);
  const MsTy ret_ms = lower_source_type(hl->cx, ret_ty);
  const uint32_t closer =
      ret_ms != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, ret_ms)
          ? lower_resource_closer(hl->cx, ret_ms, ret_ty)
          : MIR_NONE;
  if (closer != MIR_NONE) {
    const MirValue slot = mir_b_slot_with(b, ret_ty, rv, mir_needs_drop(hl->cx->module, ret_ty));
    hl_call_void_rt(hl, "msrt_shield_enter");
    (void)mir_b_call1(b, closer, slot);
    hl_call_void_rt(hl, "msrt_shield_exit");
    hl_emit_unwind_check_dropping(hl, err);
  } else if (mir_needs_drop(hl->cx->module, ret_ty)) {
    mir_b_drop(b, rv);
  }
  lower_pick_else(b, &inner, mir_b_emit(b, MOP_AltNew, &err, 1, mir_imm_case(hl->ret_alt_id, 1), ret_ty));
  if (mir_needs_drop(hl->cx->module, hl->err_ty)) mir_b_drop(b, err);
  lower_pick_else(b, &outer, lower_pick_end(b, &inner, rv));
  return lower_pick_end(b, &outer, rv);
}

bool hl_place_case_borrowed(const HirLowerCtx *hl, HirPlace p) {
  if (p.proj_len == 0 || p.root >= hl->hfn->locals.len) return false;
  MirTy cur = hl->local_tys[p.root];
  if (cur == MIR_PTR) cur = hl_local_mty(hl->cx, hl->subst, &hl->hfn->locals.ptr[p.root], hl->receiver_mty);
  uint32_t active_case = UINT32_MAX;
  for (uint32_t k = 0; k < p.proj_len && cur != MIR_NONE; k++) {
    const HirProj pr = hl->hfn->projs.ptr[p.proj_at + k];
    const MirTyData *d = mir_ty_data(hl->cx->module, cur);
    if (d == NULL) return false;
    if (d->kind == MK_REF) { cur = d->elem; d = mir_ty_data(hl->cx->module, cur); if (d == NULL) return false; }
    if (pr.kind == HP_CASE) {
      if (d->kind != MK_ALTERNATIVE) return false;
      if (d->is_opt) { cur = d->elem; active_case = UINT32_MAX; continue; }
      const MirAltDef *ad = &hl->cx->module->alts.ptr[d->id];
      if (pr.idx >= ad->ncases) return false;
      if (mir_owns(ad->borrowed, pr.idx)) return true;
      active_case = pr.idx;
    } else if (pr.kind == HP_FIELD) {
      if (active_case != UINT32_MAX && d->kind == MK_ALTERNATIVE && !d->is_opt) {
        const MirCaseDef *cd = &hl->cx->module->alts.ptr[d->id].cases[active_case];
        if (pr.idx >= cd->nfields) return false;
        if (cd->fields[pr.idx].borrowed) return true;
        cur = cd->fields[pr.idx].ty;
        active_case = UINT32_MAX;
      } else if (d->kind == MK_TYPE) {
        const MirTypeDef *td = &hl->cx->module->type_defs.ptr[d->id];
        if (pr.idx >= td->nfields) return false;
        if (td->fields[pr.idx].borrowed) return true;
        cur = td->fields[pr.idx].ty;
      } else {
        return false;
      }
    } else {
      return false;
    }
  }
  return false;
}

/* Returns true when an HS_ASSIGN `droot = sp` (HRV_USE) can safely borrow `sp` without cloning
 * or dropping `droot`: either every assignment to `droot` reads from an immutable borrowed local,
 * or `droot` is a single-def projected temp that dies in the immediate join block before `sp.root` changes. */
bool hl_can_borrow_prop(const HirLowerCtx *hl, size_t bi, size_t si, HirLocal droot, HirPlace sp, MirTy dty,
                        uint8_t rv_mode) {
  if (hl->owned_written != NULL && hl->owned_written[droot] != 0) return false;
  const HirFunc *hfn = hl->hfn;
  const HirBlockData *bb = &hfn->blocks.ptr[bi];
  const bool imm_borrow = (hl->borrowed_local[sp.root] == 1 || hl_place_case_borrowed(hl, sp)) &&
                          (hfn->locals.ptr[sp.root].flags & HIR_LF_VAR) == 0;
  if (!imm_borrow &&
      ((hfn->locals.ptr[droot].flags & HIR_LF_TEMP) == 0 || rv_mode == HIR_MOVE || sp.proj_len == 0 ||
       !mir_needs_drop(hl->cx->module, dty) || bb->term.kind != HT_GOTO || bb->term.target >= hfn->blocks.len)) {
    return false;
  }
  const MirTyData *dd = dty != MIR_NONE ? mir_ty_data(hl->cx->module, dty) : NULL;
  const bool boxed_opt = dd != NULL && dd->is_opt && mir_ty_opt_boxed(hl->cx->module, dd->elem);
  if (boxed_opt && hl_place_mty(hl->cx, hl->subst, hfn, bb->stmts.ptr[si].rvalue.a.place, hl->receiver_mty) != dty) {
    return false;
  }
  for (size_t b2 = 0; b2 < hfn->blocks.len; b2++) {
    const HirBlockData *bb2 = &hfn->blocks.ptr[b2];
    if (bb2->term.kind == HT_CALL && bb2->term.dst < hfn->places.len && hfn->places.ptr[bb2->term.dst].root == droot) {
      return false;
    }
    for (size_t s2 = 0; s2 < bb2->stmts.len; s2++) {
      const HirStmt st2 = bb2->stmts.ptr[s2];
      if (st2.kind != HS_ASSIGN || st2.dst >= hfn->places.len || hfn->places.ptr[st2.dst].root != droot) continue;
      if (!imm_borrow) {
        if (b2 != bi || s2 != si) return false;
      } else {
        if (!boxed_opt && (st2.rvalue.kind == HRV_CONST_INT || st2.rvalue.kind == HRV_CONST_BOOL ||
                           st2.rvalue.kind == HRV_CONST_VOID || st2.rvalue.kind == HRV_CONST_TEXT) &&
            hl_conv_is_non_allocating(hl->facts, st2.ast)) {
          continue;
        }
        if (st2.rvalue.kind == HRV_REF) {
          const MsRef *ref = ms_facts_ref(hl->facts, st2.rvalue.ref_id);
          if (ref != NULL && ref->kind == MS_REF_CASE && dd != NULL && dd->is_opt &&
              hl_conv_is_non_allocating(hl->facts, st2.ast)) {
            continue;
          }
          const MsExpr *ce = ref != NULL && ref->kind == MS_REF_CONSTANT ? hl_const_expr(hl->cx, ref) : NULL;
          if (ce != NULL && lower_constant_is_view(hl->cx, &hl->cx->program->modules.ptr[ref->decl.module].facts, ce)) {
            continue;
          }
          return false;
        }
        if (st2.rvalue.kind != HRV_USE || st2.rvalue.a.place >= hfn->places.len) return false;
        if (!hl_conv_is_non_allocating(hl->facts, st2.rvalue.a.ast) || !hl_conv_is_non_allocating(hl->facts, st2.ast)) {
          return false;
        }
        if (boxed_opt && hl_place_mty(hl->cx, hl->subst, hfn, st2.rvalue.a.place, hl->receiver_mty) != dty)
          return false;
        const HirPlace st2_sp = hfn->places.ptr[st2.rvalue.a.place];
        const HirLocal sr = st2_sp.root;
        const bool sr_non_owning = hl->non_owning_local != NULL && hl->non_owning_local[sr] != 0;
        if ((hl->borrowed_local[sr] != 1 && !sr_non_owning && !hl_place_case_borrowed(hl, st2_sp)) ||
            (hfn->locals.ptr[sr].flags & HIR_LF_VAR) != 0)
          return false;
        if (sr >= hfn->nparams && !sr_non_owning) {
          if (droot < sr) {
            for (HirLocal k = droot + 1; k < sr; k++) {
              if (k >= hfn->nparams && hl->borrowed_local[k] == 0 &&
                  (hl->non_owning_local == NULL || hl->non_owning_local[k] == 0) &&
                  hl->local_tys[k] != MIR_NONE && mir_needs_drop(hl->cx->module, hl->local_tys[k])) {
                return false;
              }
            }
          }
          for (size_t s3 = s2 + 1; s3 < bb2->stmts.len; s3++) {
            const HirStmt st3 = bb2->stmts.ptr[s3];
            if (st3.kind == HS_STORAGE_DEAD && st3.local == droot) break;
            if (st3.kind == HS_DROP && st3.dst < hfn->places.len) {
              const HirLocal dr = hfn->places.ptr[st3.dst].root;
              if (dr <= sr && hl->borrowed_local[dr] == 0) return false;
            }
          }
        }
      }
    }
  }
  if (imm_borrow) return true;
  const HirBlockData *jbb = &hfn->blocks.ptr[bb->term.target];
  for (size_t s2 = 0; s2 < jbb->stmts.len; s2++) {
    const HirStmt st2 = jbb->stmts.ptr[s2];
    if (st2.kind == HS_STORAGE_DEAD && st2.local == droot) return true;
    if (st2.kind == HS_ASSIGN && st2.dst < hfn->places.len && hfn->places.ptr[st2.dst].root == sp.root) return false;
  }
  return false;
}
