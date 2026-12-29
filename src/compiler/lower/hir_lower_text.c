/* compiler/lower/hir_lower_text.c: literal/default expression lowering and interpolated text / value-to-string emission. */
#include "base/alloc.h"
#include "base/decimal_parse.h"
#include "compiler/lower/hir_lower_internal.h"

static uint32_t hl_find_unit_case(const MirModule *m, const MsNames *names, uint32_t alt_id, MsName name) {
  const MsSpan want = ms_names_span(names, name);
  const MirAltDef *ad = &m->alts.ptr[alt_id];
  for (uint32_t i = 0; i < ad->ncases; i++) {
    if (ad->cases[i].nfields == 0 && ms_span_equal(ms_names_span(&m->names, ad->cases[i].name), want)) return i;
  }
  return MIR_NONE;
}

static bool hl_is_null_ptr_call(const MsNames *names, const MsExpr *e) {
  if (e->kind != MS_E_CALL || e->u.call.args.len != 0 || e->u.call.callee == NULL) return false;
  const MsExpr *cal = e->u.call.callee;
  if (cal->kind == MS_E_INDEX) cal = cal->u.bin.left;
  if (cal->kind == MS_E_NAME) return ms_span_is_text(ms_names_span(names, cal->u.sym), "null_ptr");
  if (cal->kind == MS_E_MEMBER) return ms_span_is_text(ms_names_span(names, cal->u.member.name), "null_ptr");
  return false;
}

static const MsExpr *hl_resolve_const_expr(Lower *cx, uint32_t *mod, const MsExpr *e) {
  while (e != NULL && (e->kind == MS_E_NAME || e->kind == MS_E_MEMBER) && *mod < cx->program->modules.len) {
    const MsRef *ref = ms_facts_ref(&cx->program->modules.ptr[*mod].facts, e->id);
    if (ref == NULL || ref->kind != MS_REF_CONSTANT) break;
    const MsSymbolId sym = fn_symbol_at(cx, ref->decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl == NULL || decl->kind != MS_D_CONST || decl->u.konst.value == NULL) break;
    *mod = ref->decl.module;
    e = decl->u.konst.value;
  }
  return e;
}

static bool hl_is_caller_default(const MsNames *names, const MsExpr *e, bool *is_frame) {
  if (e == NULL || e->kind != MS_E_CALL || e->u.call.args.len != 0 || e->u.call.callee == NULL) return false;
  const MsExpr *cal = e->u.call.callee;
  MsName nm = MS_NAME_EMPTY;
  if (cal->kind == MS_E_NAME) nm = cal->u.sym;
  else if (cal->kind == MS_E_MEMBER) nm = cal->u.member.name;
  else return false;
  const MsSpan s = ms_names_span(names, nm);
  if (ms_span_is_text(s, "caller_frame")) { if (is_frame != NULL) *is_frame = true; return true; }
  if (ms_span_is_text(s, "caller_site")) { if (is_frame != NULL) *is_frame = false; return true; }
  return false;
}

MirValue hl_emit_number(HirLowerCtx *hl, const MsExpr *expr, MirTy ty, bool negate) {
  const MsSpan text = ms_names_span(hl->cx->program->names, expr->u.sym);
  if (text.len > 0 && (text.ptr[text.len - 1] == 'd' || text.ptr[text.len - 1] == 'D') &&
      !mir_is_scalar(hl->cx->module, ty)) {
    MsStrBuild clean = ms_strbuild_new();
    if (negate) ms_strbuild_append_byte(&clean, '-');
    for (size_t i = 0; i + 1 < text.len; i++) {
      if (text.ptr[i] != '_') ms_strbuild_append_byte(&clean, text.ptr[i]);
    }
    MsDecimal dec = {0};
    const bool exact = ms_decimal_parse(ms_strbuild_span(&clean), &dec);
    ms_strbuild_free(&clean);
    if (!exact) {
      lower_user_fail(hl->cx, "a Decimal literal is not exact: more than 34 significant digits or an exponent out of range");
      hl->cx->failed = true;
      return MIR_NONE;
    }
    static const MirParam make_p[] = {
        {MIR_INT, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue slot = mir_b_slot(hl->b, ty);
    const MirValue args[4] = {mir_b_iconst(hl->b, (int64_t)dec.low), mir_b_iconst(hl->b, dec.high),
                              mir_b_iconst(hl->b, dec.exponent), slot};
    (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msstd_decimal_make", make_p, 4, MIR_VOID, false), args, 4);
    return mir_b_load(hl->b, slot, ty);
  }
  if (hl_ty_is_float(ty)) {
    double val = 0;
    (void)lower_parse_float_lit(text, ty == MIR_FLOAT32, negate, &val);
    MirImm imm = {.tag = MI_FLOAT};
    __builtin_memcpy(&imm.i, &val, sizeof val);
    return mir_b_emit0(hl->b, MOP_Const, imm, ty);
  }
  uint64_t bits = 0;
  (void)fn_number_bits(text, &bits);
  if (negate) bits = 0u - bits;
  return ty == MIR_INT ? mir_b_iconst(hl->b, (int64_t)bits) : mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)bits), ty);
}

MirValue hl_emit_text(HirLowerCtx *hl, const MsExpr *expr) {
  if (expr->u.text.len == 0) return mir_b_str_lit(hl->b, ms_span_of_text(""));
  if (expr->u.text.len == 1) return mir_b_str_lit(hl->b, expr->u.text.ptr[0].lit);
  MsStrBuild sb = ms_strbuild_new();
  for (uint32_t i = 0; i < expr->u.text.len; i++) ms_strbuild_append(&sb, expr->u.text.ptr[i].lit);
  const MirValue v = mir_b_str_lit(hl->b, ms_strbuild_span(&sb));
  ms_strbuild_free(&sb);
  return v;
}

MirValue hl_call_join(HirLowerCtx *hl, const char *name_text, const MirTy *params, uint32_t nparams,
                      const MirValue *args, MirRole role) {
  MirParam *wanted = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirParam, (size_t)nparams + 1);
  for (uint32_t i = 0; i < nparams; i++) wanted[i] = (MirParam){params[i], (uint8_t)MM_BORROW};
  const MirExtern def = {.name = mir_name(hl->cx->module, ms_span_of_text(name_text)),
                         .params = wanted, .nparams = nparams, .ret = MIR_STR,
                         .fresh = true, .leaf = true, .role = (uint8_t)role};
  return mir_b_call_rt(hl->b, mir_extern_intern(hl->cx->module, &def), args, nparams);
}

static MirValue hl_emit_value_text_in(HirLowerCtx *hl, MirValue val, MirTy ty, MsNode ast,
                                      const MirValue *prior, const bool *prior_drop, uint32_t nprior) {
  if (ty == MIR_STR) return mir_b_clone(hl->b, val, MIR_STR);
  const MsTy raw = ast != 0 ? ms_facts_type(hl->facts, ast) : MS_TY_NONE;
  const MsTy checked = raw != MS_TY_NONE
                           ? ms_ty_subst(&hl->cx->program->types, raw, hl->subst->vars, hl->subst->args, hl->subst->count)
                           : lower_source_type(hl->cx, ty);
  const uint32_t own = checked != MS_TY_NONE ? lower_named_method(hl->cx, checked, MS_HOOK_TO_STRING) : MIR_NONE;
  if (own != MIR_NONE && hl->cx->module->funcs.ptr[own].nparams == 1 && hl->cx->module->funcs.ptr[own].ret == MIR_STR) {
    const MirValue res = mir_b_call1(hl->b, own, val);
    hl_emit_unwind_check_dropping_list(hl, prior, prior_drop, nprior);
    return res;
  }
  const MirTyData *d = mir_ty_data(hl->cx->module, ty);
  if (d != NULL && d->kind == MK_IFACE) {
    const uint32_t mid = hl->cx->module->ifaces.ptr[d->id].nmethods - 1u;
    const MirValue res = mir_b_emit1(hl->b, MOP_Call, val, (MirImm){.tag = MI_METHOD, .a = d->id, .b = mid}, MIR_STR);
    hl_emit_unwind_check_dropping_list(hl, prior, prior_drop, nprior);
    return res;
  }
  static const char *const SCALAR_TEXT[MIR_BUILTIN_TYPES] = {
      [MIR_INT] = "msrt_int_to_string",       [MIR_FLOAT] = "msrt_float_to_string",
      [MIR_FLOAT32] = "msrt_float32_to_string", [MIR_BOOL] = "msrt_bool_to_string",
      [MIR_UINT64] = "msrt_uint_to_string",   [MIR_INT8] = "msrt_int_to_string",
      [MIR_INT16] = "msrt_int_to_string",     [MIR_INT32] = "msrt_int_to_string",
      [MIR_UINT8] = "msrt_int_to_string",     [MIR_UINT16] = "msrt_int_to_string",
      [MIR_UINT32] = "msrt_int_to_string",
  };
  const char *scalar = ty < MIR_BUILTIN_TYPES ? SCALAR_TEXT[ty] : NULL;
  if (scalar != NULL) {
    const bool narrow = mir_is_narrow_int(ty);
    const MirTy arg_ty = narrow ? MIR_INT : (ty == MIR_FLOAT32 ? MIR_FLOAT : ty);
    const MirValue op = arg_ty != ty ? mir_b_emit1(hl->b, MOP_Conv, val, mir_imm_none(), arg_ty) : val;
    return hl_call_join(hl, scalar, &arg_ty, 1, &op, MR_NONE);
  }
  const MirValue shape = lower_shape(hl->cx, hl->b, ty);
  const MirValue slot = mir_b_slot_with(hl->b, ty, val, false);
  const MirTy ptys[2] = {MIR_PTR, MIR_PTR};
  const MirValue pargs[2] = {shape, slot};
  return hl_call_join(hl, "msstd_value_text", ptys, 2, pargs, MR_NONE);
}

MirValue hl_emit_value_text(HirLowerCtx *hl, MirValue val, MirTy ty, MsNode ast) {
  return hl_emit_value_text_in(hl, val, ty, ast, NULL, NULL, 0);
}

MirValue hl_emit_make_text(HirLowerCtx *hl, const HirRvalue *rv) {
  const uint32_t total = rv->expr->u.text.len;
  if (total == 0) return mir_b_str_lit(hl->b, ms_span_of_text(""));
  MirTy stack_tys[16], *tys = total <= 16 ? stack_tys : ms_alloc(total * sizeof *tys);
  MirValue stack_vals[16], *vals = total <= 16 ? stack_vals : ms_alloc(total * sizeof *vals);
  bool stack_drop[16], *drop = total <= 16 ? stack_drop : ms_alloc(total * sizeof *drop);
  bool any_int = false, first_borrowed = false;
  uint32_t arg_at = 0;
  for (uint32_t i = 0; i < total; i++) {
    drop[i] = false;
    const MsTextPart part = rv->expr->u.text.ptr[i];
    if (part.expr == NULL) {
      vals[i] = mir_b_str_lit(hl->b, part.lit);
      tys[i] = MIR_STR;
      continue;
    }
    const HirOperand op = rv->args[arg_at++];
    MirTy pty = MIR_VOID;
    MirValue pv = hl_eval_deref_op(hl, op, &pty);
    if (pty == MIR_STR) {
      if (i == 0) first_borrowed = true;
    } else if (pty == MIR_INT || pty == MIR_UINT64) {
      any_int = true;
    } else {
      pv = hl_emit_value_text_in(hl, pv, pty, op.ast, vals, drop, i);
      pty = MIR_STR;
      drop[i] = true;
    }
    vals[i] = pv;
    tys[i] = pty;
  }
  MirValue res = MIR_NONE;
  if (total == 1 && any_int) {
    res = hl_call_join(hl, tys[0] == MIR_UINT64 ? "msrt_uint_to_string" : "msrt_int_to_string", tys, 1, vals, MR_NONE);
  } else if (total == 1) {
    res = first_borrowed ? mir_b_clone(hl->b, vals[0], MIR_STR) : vals[0];
  } else {
    if (total == 2 && !any_int) {
      res = hl_call_join(hl, "msrt_string_concat", tys, 2, vals, MR_STRING_CONCAT);
    } else {
      res = hl_call_join(hl, "msrt_string_join", tys, total, vals, MR_STRING_JOIN);
    }
    for (uint32_t i = 0; i < total; i++) {
      if (drop[i]) mir_b_drop(hl->b, vals[i]);
    }
  }
  if (tys != stack_tys) ms_free(tys);
  if (vals != stack_vals) ms_free(vals);
  if (drop != stack_drop) ms_free(drop);
  return res;
}

MirValue hl_emit_literal_expr(HirLowerCtx *hl, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty) {
  const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(hl->cx->module, dst_ty) : NULL;
  e = hl_resolve_const_expr(hl->cx, &expr_mod, e);
  if (e == NULL) {
    if (dst_ty == MIR_VOID) return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    return d != NULL && d->is_opt ? mir_b_opt_none(hl->b, dst_ty) : MIR_NONE;
  }
  if (e->kind == MS_E_VOID) {
    if (dst_ty == MIR_VOID) return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    if (dst_ty == MIR_PTR) return mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_PTR);
    return d != NULL && d->is_opt ? mir_b_opt_none(hl->b, dst_ty) : MIR_NONE;
  }
  if (e->kind == MS_E_NAME && ms_span_is_text(ms_names_span(hl->cx->program->names, e->u.sym), "null")) {
    return d != NULL && d->is_opt ? mir_b_opt_none(hl->b, dst_ty) : MIR_NONE;
  }
  if (e->kind == MS_E_CALL && e->u.call.args.len == 0 && d != NULL && d->is_opt && d->elem == MIR_PTR &&
      hl_is_null_ptr_call(hl->cx->program->names, e)) {
    return mir_b_opt_none(hl->b, dst_ty);
  }
  if (d != NULL && d->is_opt) {
    const MirValue inner = hl_emit_literal_expr(hl, expr_mod, e, d->elem);
    return inner != MIR_NONE ? mir_b_opt_some(hl->b, inner, dst_ty) : MIR_NONE;
  }
  if (e->kind == MS_E_NUMBER) return mir_is_scalar(hl->cx->module, dst_ty) ? hl_emit_number(hl, e, dst_ty, false) : MIR_NONE;
  if (e->kind == MS_E_UNARY && e->op == MS_U_NEG && e->u.bin.left != NULL && e->u.bin.left->kind == MS_E_NUMBER) {
    return mir_is_scalar(hl->cx->module, dst_ty) ? hl_emit_number(hl, e->u.bin.left, dst_ty, true) : MIR_NONE;
  }
  if ((e->kind == MS_E_UNARY && (e->op == MS_U_NEG || e->op == MS_U_PLUS || e->op == MS_U_BITNOT)) || e->kind == MS_E_BINARY) {
    uint64_t bits = 0;
    if (hl_ty_is_float(dst_ty)) {
      if (!lower_const_number(hl->cx, expr_mod, e, MIR_FLOAT, &bits)) return MIR_NONE;
      double fval = 0;
      __builtin_memcpy(&fval, &bits, sizeof fval);
      if (dst_ty == MIR_FLOAT32) fval = (double)(float)fval;
      MirImm imm = {.tag = MI_FLOAT};
      __builtin_memcpy(&imm.i, &fval, sizeof fval);
      return mir_b_emit0(hl->b, MOP_Const, imm, dst_ty);
    }
    if (hl_ty_is_int_or_bool(hl->cx->module, dst_ty) && dst_ty != MIR_BOOL) {
      if (!lower_const_number(hl->cx, expr_mod, e, dst_ty, &bits)) return MIR_NONE;
      return dst_ty == MIR_INT ? mir_b_iconst(hl->b, (int64_t)bits) : mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)bits), dst_ty);
    }
    return MIR_NONE;
  }
  if (e->kind == MS_E_BOOL) return dst_ty == MIR_BOOL ? mir_b_bconst(hl->b, e->u.flag) : MIR_NONE;
  if (e->kind == MS_E_MEMBER && d != NULL && d->kind == MK_ALTERNATIVE && !d->is_opt) {
    const uint32_t ci = hl_find_unit_case(hl->cx->module, hl->cx->program->names, d->id, e->u.member.name);
    return ci != MIR_NONE ? mir_b_emit(hl->b, MOP_AltNew, NULL, 0, mir_imm_case(d->id, ci), dst_ty) : MIR_NONE;
  }
  if (e->kind == MS_E_CALL && e->u.call.args.len == 0 && dst_ty == MIR_STR && hl->hfn != NULL) {
    bool is_frame = false;
    if (hl_is_caller_default(hl->cx->program->names, e, &is_frame)) {
      const MsSpan cf = ms_names_span(hl->cx->program->names, hl->cx->program->modules.ptr[hl->hfn->module].file);
      const MirLoc here = hl->b->loc;
      MsStrBuild text = ms_strbuild_new();
      if (is_frame) {
        const MsSpan fn_nm = ms_names_span(&hl->cx->module->names,
                                           hl->b->func.display != MS_NAME_EMPTY ? hl->b->func.display : hl->b->func.name);
        ms_strbuild_printf(&text, "%.*s:%u in %.*s", (int)cf.len, (const char *)cf.ptr, here.line, (int)fn_nm.len,
                           (const char *)fn_nm.ptr);
      } else {
        ms_strbuild_printf(&text, "%.*s:%u:%u", (int)cf.len, (const char *)cf.ptr, here.line, here.col);
      }
      const MirValue lit = mir_b_str_lit(hl->b, ms_strbuild_span(&text));
      ms_strbuild_free(&text);
      return lit;
    }
  }
  if (e->kind == MS_E_TEXT && dst_ty == MIR_STR) {
    for (uint32_t i = 0; i < e->u.text.len; i++) {
      if (e->u.text.ptr[i].expr != NULL) return MIR_NONE;
    }
    return hl_emit_text(hl, e);
  }
  return MIR_NONE;
}

bool hl_try_inline_extern(HirLowerCtx *hl, MsSpan nm, const MirValue *vals, uint32_t n, MirTy ret_ty, MirValue *out) {
  static const struct { const char *name; uint8_t n, need_f, tag; MirOp op; uint32_t a; int64_t w; } OPS[] = {
      {"msstd_math_ceil", 1, 1, MI_KIND, MOP_Unary, MU_CEIL, 0},
      {"msstd_math_floor", 1, 1, MI_KIND, MOP_Unary, MU_FLOOR, 0},
      {"msstd_math_sqrt", 1, 1, MI_KIND, MOP_Unary, MU_SQRT, 0},
      {"msstd_math_truncate", 1, 1, MI_KIND, MOP_Unary, MU_TRUNC, 0},
      {"msrt_float32_from_bits", 1, 1, MI_KIND, MOP_Conv, MCA_BITSF, 32},
      {"msrt_float_from_bits", 1, 1, MI_KIND, MOP_Conv, MCA_BITSF, 64},
      {"msrt_bits_count_ones", 1, 0, MI_KIND, MOP_Unary, MU_POPCNT, 0},
      {"msrt_bits_leading_zeros", 1, 0, MI_KIND, MOP_Unary, MU_CLZ, 0},
      {"msrt_bits_trailing_zeros", 1, 0, MI_KIND, MOP_Unary, MU_CTZ, 0},
      {"msrt_float32_to_bits", 1, 0, MI_KIND, MOP_Conv, MCA_FBITS, 32},
      {"msrt_float_to_bits", 1, 0, MI_KIND, MOP_Conv, MCA_FBITS, 64},
      {"msrt_float_truncate_to_int", 1, 0, MI_KIND, MOP_Conv, MCA_F2I_OPT, 0},
      {"msrt_bits_rotate_left", 2, 0, MI_KIND, MOP_Bin, MB_ROTL, 0},
      {"msrt_bits_rotate_right", 2, 0, MI_KIND, MOP_Bin, MB_ROTR, 0},
      {"msrt_bits_wrapping_add", 2, 0, MI_NONE, MOP_IAdd, 0, 0},
      {"msrt_bits_wrapping_subtract", 2, 0, MI_NONE, MOP_ISub, 0, 0},
      {"msrt_bits_wrapping_multiply", 2, 0, MI_NONE, MOP_IMul, 0, 0},
  };
  for (size_t i = 0; i < MS_COUNT_OF(OPS); i++) {
    if (n != OPS[i].n || (OPS[i].need_f && !hl_ty_is_float(ret_ty)) || !ms_span_is_text(nm, OPS[i].name)) continue;
    const MirImm imm = {.tag = OPS[i].tag, .a = OPS[i].a, .i = OPS[i].w};
    *out = n == 1 ? mir_b_emit1(hl->b, OPS[i].op, vals[0], imm, ret_ty)
                  : mir_b_emit2(hl->b, OPS[i].op, vals[0], vals[1], imm, ret_ty);
    return true;
  }
  if (n == 1 && (ms_span_is_text(nm, "msrt_string_length") || ms_span_is_text(nm, "msrt_string_is_empty"))) {
    const MirValue len = mir_b_emit1(hl->b, MOP_Leaf, vals[0], mir_imm_kind(MWD_LEN), MIR_INT);
    *out = ms_span_is_text(nm, "msrt_string_is_empty")
               ? mir_b_icmp(hl->b, MCC_EQ, len, mir_b_iconst(hl->b, 0))
               : (ret_ty == MIR_INT ? len : mir_b_emit1(hl->b, MOP_Conv, len, mir_imm_none(), ret_ty));
    return true;
  }
  return false;
}

MirValue hl_var_arg_pass(HirLowerCtx *hl, HirOperand op, MirValue *box_slot, MirTy *box_ty, MirValue *wb_addr) {
  *box_slot = MIR_NONE;
  *box_ty = MIR_VOID;
  if (wb_addr != NULL) *wb_addr = MIR_NONE;
  for (size_t i = 0; i < hl->facts->conversions.len; i++) {
    const MsConversion *c = &hl->facts->conversions.ptr[i];
    if (c->node == op.ast && c->kind == MS_CONV_INTERFACE_VIEW) {
      const MirValue raw = hl_load_operand(hl, op, true, NULL);
      const MirValue boxed = hl_apply_conv(hl, op.ast, raw, true);
      *box_ty = mir_b_ty(hl->b, boxed);
      *box_slot = mir_b_slot(hl->b, *box_ty);
      mir_b_put(hl->b, *box_slot, boxed);
      return *box_slot;
    }
  }
  if (wb_addr != NULL && op.place < hl->hfn->places.len && hl_place_is_c_view(hl, op.place)) {
    MirTy cur = MIR_VOID;
    const MirValue addr = hl_place_addr(hl, op.place, &cur);
    if (addr != MIR_NONE && cur != MIR_NONE && cur != MIR_VOID && cur != MIR_PTR && !mir_needs_drop(hl->cx->module, cur)) {
      const MirValue val = hl_c_load_val(hl, addr, cur);
      *box_ty = cur;
      *box_slot = mir_b_slot(hl->b, cur);
      mir_b_store(hl->b, *box_slot, val);
      *wb_addr = addr;
      return *box_slot;
    }
  }
  return hl_var_arg_addr(hl, op.place);
}

void hl_var_arg_cleanup(HirLowerCtx *hl, const MirValue *slots, const MirTy *tys, const MirValue *wb_addrs, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) {
    if (slots[i] == MIR_NONE) continue;
    if (wb_addrs != NULL && wb_addrs[i] != MIR_NONE) {
      hl_c_store_val(hl, wb_addrs[i], mir_b_load(hl->b, slots[i], tys[i]), tys[i]);
      continue;
    }
    const MirValue taken = mir_b_take(hl->b, slots[i], tys[i]);
    if (mir_needs_drop(hl->cx->module, tys[i])) mir_b_drop(hl->b, taken);
  }
}

static MirValue hl_emit_iface_box(HirLowerCtx *hl, MirValue val, MsTy from, MsTy to_ms, MirTy to, bool want_owned) {
  const uint32_t vt = lower_vtable(hl->cx, hl->subst, from, to_ms);
  const bool borrow = !want_owned && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, val));
  return mir_b_emit1(hl->b, MOP_IfaceNew, val, (MirImm){.tag = MI_VTABLE, .a = vt, .b = borrow ? 1u : 0u}, to);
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
        val = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, vty == MIR_STR ? "msrt_string_borrow" : "msrt_bytes_borrow",
                                                   &p, 1, vty, true),
                            &val, 1);
      } else if (mir_needs_clone(hl->cx->module, vty)) {
        val = hl_emit_clone(hl, val, vty);
      }
      continue;
    }
    if (c->kind != MS_CONV_DEREF && !(c->kind == MS_CONV_OPTIONAL_WRAP && mir_b_ty(hl->b, val) == MIR_PTR)) {
      const MirTy from = lower_type(hl->cx, hl->subst, c->from);
      if (from != MIR_NONE) val = hl_coerce_ref(hl, val, from, want_owned);
    }
    const MirTy to = c->kind == MS_CONV_UINT_INDEX ? MIR_INT : lower_type(hl->cx, hl->subst, c->to);
    if (c->kind == MS_CONV_UINT_INDEX) {
      val = mir_b_emit1(hl->b, MOP_Conv, val, mir_imm_none(), MIR_INT);
    } else if (c->kind == MS_CONV_OPTIONAL_WRAP) {
      const MirTy elem = mir_ty_data(hl->cx->module, to)->elem;
      if (mir_b_ty(hl->b, val) != to && !(mir_b_ty(hl->b, val) == MIR_PTR && elem != MIR_PTR)) {
        bool boxed_inner = false;
        if (mir_b_ty(hl->b, val) != elem && mir_ty_data(hl->cx->module, elem)->kind == MK_IFACE) {
          val = hl_emit_iface_box(hl, val, c->from, ms_ty_args(&hl->cx->program->types, c->to)[0], elem, want_owned);
          boxed_inner = true;
        } else if (mir_b_ty(hl->b, val) != elem && mir_ty_data(hl->cx->module, elem)->kind == MK_FN) {
          val = hl_emit_adapt_fn(hl, val, c->from, ms_ty_args(&hl->cx->program->types, c->to)[0], elem, want_owned);
          boxed_inner = true;
        }
        val = (want_owned || boxed_inner) ? mir_b_opt_some(hl->b, val, to) : mir_b_opt_view(hl->b, val, to);
      }
    } else if (c->kind == MS_CONV_NARROW) {
      const MirTy vty = mir_b_ty(hl->b, val);
      if (vty != to && vty != MIR_PTR && mir_ty_data(hl->cx->module, vty)->is_opt) {
        val = want_owned ? mir_b_opt_unbox(hl->b, val, to) : mir_b_opt_get(hl->b, val, to);
      }
    } else if (c->kind == MS_CONV_DEREF) {
      const MsConversion *rc = ms_facts_conversion_of(hl->facts, node, MS_CONV_REF);
      const MirTy rto = rc != NULL ? lower_type(hl->cx, hl->subst, rc->to) : MIR_NONE;
      if (rto != MIR_NONE && mir_ty_data(hl->cx->module, rto)->kind == MK_REF) continue;
      if (mir_ty_data(hl->cx->module, mir_b_ty(hl->b, val))->kind == MK_REF) {
        val = mir_b_load(hl->b, val, to);
        if (want_owned && mir_needs_clone(hl->cx->module, to)) val = hl_emit_clone(hl, val, to);
      }
    } else if (c->kind == MS_CONV_INTERFACE_VIEW) {
      if (mir_b_ty(hl->b, val) != to) val = hl_emit_iface_box(hl, val, c->from, c->to, to, want_owned);
    } else if (c->kind == MS_CONV_FUNCTION_VALUE) {
      if (mir_b_ty(hl->b, val) != to) val = hl_emit_adapt_fn(hl, val, c->from, c->to, to, want_owned);
    }
  }
  return val;
}

static MirValue hl_conv_to_ptr(HirLowerCtx *hl, MirValue v) {
  return mir_b_ty(hl->b, v) == MIR_PTR ? v : mir_b_emit1(hl->b, MOP_Conv, v, mir_imm_none(), MIR_PTR);
}

MirValue hl_apply_conv_op(HirLowerCtx *hl, HirOperand op, MirValue val, bool want_owned) {
  if (!want_owned && op.place != HIR_NO_PLACE && op.ast != 0) {
    const MsConversion *convs[8];
    size_t nconvs = 0;
    bool has_iface_target = false;
    for (size_t i = 0; i < hl->facts->conversions.len; i++) {
      const MsConversion *c = &hl->facts->conversions.ptr[i];
      if (c->node != op.ast) continue;
      if (nconvs >= 8) { nconvs = 9; break; }
      convs[nconvs++] = c;
      if (c->kind == MS_CONV_INTERFACE_VIEW) has_iface_target = true;
      else if (c->kind == MS_CONV_OPTIONAL_WRAP) {
        const MirTy to = lower_type(hl->cx, hl->subst, c->to);
        const MirTyData *td = to != MIR_NONE ? mir_ty_data(hl->cx->module, to) : NULL;
        if (td != NULL && td->is_opt && mir_ty_data(hl->cx->module, td->elem)->kind == MK_IFACE) has_iface_target = true;
      }
    }
    if (nconvs > 0 && nconvs <= 8 && has_iface_target) {
      bool supported = true;
      bool seen_iface = false;
      const MsConversion *iface_conv = NULL;
      const MsConversion *opt_wrap = NULL;
      for (size_t i = 0; i < nconvs; i++) {
        const MsConversion *c = convs[i];
        if (!seen_iface && (c->kind == MS_CONV_NARROW || c->kind == MS_CONV_DEREF)) continue;
        if (!seen_iface && c->kind == MS_CONV_INTERFACE_VIEW) { seen_iface = true; iface_conv = c; continue; }
        if (c->kind == MS_CONV_OPTIONAL_WRAP && opt_wrap == NULL) {
          const MirTy to = lower_type(hl->cx, hl->subst, c->to);
          const MirTyData *td = to != MIR_NONE ? mir_ty_data(hl->cx->module, to) : NULL;
          if (td != NULL && td->is_opt && mir_ty_data(hl->cx->module, td->elem)->kind == MK_IFACE) {
            seen_iface = true;
            opt_wrap = c;
            continue;
          }
        }
        supported = false;
        break;
      }
      if (supported && seen_iface) {
        const MsTy from_ms = iface_conv != NULL ? iface_conv->from : opt_wrap->from;
        const MsTy iface_ms = iface_conv != NULL ? iface_conv->to : ms_ty_args(&hl->cx->program->types, opt_wrap->to)[0];
        const MirTy from_mty = lower_type(hl->cx, hl->subst, from_ms);
        const MirTy iface_mty = lower_type(hl->cx, hl->subst, iface_ms);
        const MirTy opt_mty = opt_wrap != NULL ? lower_type(hl->cx, hl->subst, opt_wrap->to) : MIR_NONE;
        const bool needs_boxing = from_mty != MIR_NONE && iface_mty != MIR_NONE && from_mty != iface_mty &&
                                  mir_ty_data(hl->cx->module, iface_mty)->kind == MK_IFACE;
        if (needs_boxing) {
          MirValue cur = val;
          MirValue addr = MIR_NONE;
          bool ok = true;
          for (size_t i = 0; i < nconvs && ok; i++) {
            const MsConversion *c = convs[i];
            if (c->kind == MS_CONV_NARROW) {
              const MirTy vty = mir_b_ty(hl->b, cur);
              const MirTyData *vd = mir_ty_data(hl->cx->module, vty);
              if (vd != NULL && vd->is_opt) {
                const MirTy elem = vd->elem;
                if (mir_ty_data(hl->cx->module, elem)->kind == MK_REF) {
                  cur = mir_b_opt_get(hl->b, cur, elem);
                  addr = hl_conv_to_ptr(hl, cur);
                } else if (mir_ty_opt_boxed(hl->cx->module, elem)) {
                  addr = hl_conv_to_ptr(hl, cur);
                } else {
                  const MirValue base = addr != MIR_NONE ? addr : hl_var_arg_addr(hl, op.place);
                  if (base != MIR_NONE) {
                    addr = mir_b_emit1(hl->b, MOP_PtrField, hl_conv_to_ptr(hl, base),
                                       mir_imm_altfield(vd->id, 1, 0), MIR_PTR);
                  } else {
                    ok = false;
                  }
                }
              }
            } else if (c->kind == MS_CONV_DEREF) {
              if (addr == MIR_NONE && mir_ty_data(hl->cx->module, mir_b_ty(hl->b, cur))->kind == MK_REF) {
                addr = hl_conv_to_ptr(hl, cur);
              }
            }
          }
          if (ok && addr == MIR_NONE) {
            if (mir_ty_data(hl->cx->module, mir_b_ty(hl->b, cur))->kind == MK_REF) {
              addr = hl_conv_to_ptr(hl, cur);
            } else {
              const MirValue base = hl_var_arg_addr(hl, op.place);
              if (base != MIR_NONE) addr = hl_conv_to_ptr(hl, base);
            }
          }
          if (ok && addr != MIR_NONE) {
            const uint32_t vt = lower_vtable(hl->cx, hl->subst, from_ms, iface_ms);
            const MirValue view = mir_b_emit1(hl->b, MOP_IfaceNew, addr, (MirImm){.tag = MI_VTABLE, .a = vt, .b = 3u}, iface_mty);
            if (opt_wrap != NULL && opt_mty != MIR_NONE) return mir_b_opt_view(hl->b, view, opt_mty);
            return view;
          }
        }
      }
    }
  }
  return hl_apply_conv(hl, op.ast, val, want_owned);
}

MirValue hl_box_borrowed_ret_view(HirLowerCtx *hl, MirValue raw_rv, MirValue rv, MirTy rty) {
  const MirTy raw_ty = mir_b_ty(hl->b, raw_rv);
  const MirTyData *raw_d = raw_ty != MIR_NONE ? mir_ty_data(hl->cx->module, raw_ty) : NULL;
  const MirTy base_ty = raw_d != NULL && raw_d->kind == MK_REF ? raw_d->elem : raw_ty;
  if (!lower_is_iface_or_opt(hl->cx->module, base_ty)) return rv;
  const MirTyData *rd = mir_ty_data(hl->cx->module, rty);
  if (rd->kind == MK_IFACE) return mir_b_emit1(hl->b, MOP_IfaceNew, rv, mir_imm_none(), rty);
  if (rd->is_opt && mir_ty_data(hl->cx->module, rd->elem)->kind == MK_IFACE) {
    const MirTy inner = rd->elem;
    const LowerPick pick = lower_pick_begin(hl->b, mir_b_opt_is_some(hl->b, rv), rty, MM_MOVE);
    const MirValue elem = mir_b_opt_get(hl->b, rv, inner);
    const MirValue boxed = mir_b_emit1(hl->b, MOP_IfaceNew, elem, mir_imm_none(), inner);
    lower_pick_else(hl->b, &pick, mir_b_opt_some(hl->b, boxed, rty));
    return lower_pick_end(hl->b, &pick, mir_b_opt_none(hl->b, rty));
  }
  return rv;
}

MirValue hl_clone_drop_view(HirLowerCtx *hl, MirValue orig, MirTy ty, const HlConvDrop *drops, uint32_t ndrops) {
  const MirValue cloned = mir_b_clone(hl->b, orig, ty);
  if (mir_clone_can_unwind(hl->cx->module, ty) && !(hl->is_drop && !hl->stub->closer)) {
    if (hl->cx->unwinding == MIR_NONE) {
      hl->cx->unwinding =
          mir_extern_get(hl->cx->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
    }
    const MirBlock ok_bb = lower_branch_fail(hl->b, mir_b_call_rt(hl->b, hl->cx->unwinding, NULL, 0), true, true);
    mir_b_drop(hl->b, orig);
    hl_emit_conv_drops(hl, drops, ndrops);
    hl_emit_unwind_exit(hl);
    mir_b_switch_to(hl->b, ok_bb);
  }
  mir_b_drop(hl->b, orig);
  return cloned;
}

MirValue hl_clone_borrowed_ret(Lower *cx, MirBuilder *b, MirValue res, bool callee_borrowed, bool callee_view,
                               const MirFunc *stub) {
  const bool clone_view =
      !callee_borrowed && callee_view && !stub->ret_view && lower_is_iface_or_opt(cx->module, stub->ret);
  if (res != MIR_NONE && ((callee_borrowed && !stub->ret_borrowed) || clone_view) &&
      mir_needs_clone(cx->module, stub->ret)) {
    if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
    const LowerPick pk = lower_pick_begin(b, mir_b_call_rt(b, cx->unwinding, NULL, 0), stub->ret, MM_MOVE);
    lower_pick_else(b, &pk, res);
    const MirValue cloned = mir_b_clone(b, res, stub->ret);
    if (clone_view) mir_b_drop(b, res);
    return lower_pick_end(b, &pk, cloned);
  }
  return res;
}

bool hl_bound_resolve_op(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirRvalue *rv,
                         uint32_t *callee_out, bool *mutating_out, const MsMethodEntry **entry_out) {
  const MsExpr *mem = rv->expr != NULL && rv->expr->kind == MS_E_APPLY ? rv->expr->u.apply.left : rv->expr;
  if (mem == NULL || mem->kind != MS_E_MEMBER) return false;
  MsTy raw_recv = ms_facts_type(facts, mem->u.member.left->id);
  for (size_t ci = 0; ci < facts->conversions.len; ci++) {
    const MsConversion *c = &facts->conversions.ptr[ci];
    if (c->node == mem->u.member.left->id && (c->kind == MS_CONV_NARROW || c->kind == MS_CONV_DEREF)) raw_recv = c->to;
  }
  const MsTy recv_ms = raw_recv != MS_TY_NONE
                           ? ms_ty_unref(&cx->program->types,
                                         ms_ty_subst(&cx->program->types, raw_recv, subst->vars, subst->args, subst->count))
                           : MS_TY_NONE;
  if (recv_ms == MS_TY_NONE) return false;
  const MirTy recv_mty = lower_type(cx, NULL, recv_ms);
  const MirTyData *rd = recv_mty != MIR_NONE ? mir_ty_data(cx->module, recv_mty) : NULL;
  if (rd != NULL && rd->kind == MK_IFACE) return false;
  MsName op_name = mem->u.member.name;
  if (ms_span_is_text(ms_names_span(cx->program->names, op_name), MS_INDEX_SET)) {
    (void)ms_names_find(cx->program->names, ms_span_of_text("set"), &op_name);
  }
  const MsTy raw_fn = ms_facts_type(facts, rv->ref_id);
  const MsTy fn_ms = raw_fn != MS_TY_NONE
                         ? ms_ty_subst(&cx->program->types, raw_fn, subst->vars, subst->args, subst->count)
                         : MS_TY_NONE;
  const uint32_t callee = lower_operation_method(cx, recv_ms, op_name, NULL, 0, fn_ms, false);
  if (callee == MIR_NONE) return false;
  const MsMethodEntry *entry = lower_resolve_operation(cx, recv_ms, op_name);
  if (callee_out != NULL) *callee_out = callee;
  if (entry_out != NULL) *entry_out = entry;
  if (mutating_out != NULL) {
    *mutating_out = entry != NULL && entry->source != NULL
                        ? entry->source->mutating
                        : (cx->module->funcs.ptr[callee].nparams > 0 &&
                           cx->module->funcs.ptr[callee].params[0].ty == MIR_PTR);
  }
  return true;
}

void hl_emit_default_branch(HirLowerCtx *hl, const HirTerm *t, const MirValue *opt_params, uint8_t *mir_reachable) {
  const HirLocal root = hl->hfn->places.ptr[t->value.place].root;
  if (root >= hl->hfn->nparams || opt_params == NULL || opt_params[root] == MIR_NONE) {
    mir_b_jmp(hl->b, hl->mblocks[t->target]);
    mir_reachable[t->target] = 1;
    return;
  }
  const MirValue pv = opt_params[root];
  const MirTy lty = hl->local_tys[root];
  const MirBlock some_bb = mir_b_new_block(hl->b);
  mir_b_cond_enter(hl->b, mir_b_opt_is_some(hl->b, pv), some_bb, hl->mblocks[t->alt]);
  mir_reachable[t->alt] = 1;
  const bool moves = hl->stub->params[root + hl->poff].mode == MM_MOVE;
  const MirValue unwrapped = moves ? mir_b_opt_unbox(hl->b, pv, lty) : mir_b_opt_get(hl->b, pv, lty);
  if (hl->slots[root] != MIR_NONE) mir_b_store_or_put(hl->b, hl->slots[root], unwrapped, moves && mir_needs_drop(hl->cx->module, lty));
  else mir_b_def_var(hl->b, hl->vars[root], unwrapped);
  mir_b_jmp(hl->b, hl->mblocks[t->target]);
  mir_reachable[t->target] = 1;
}

void hl_emit_default_drops(HirLowerCtx *hl, const MirValue *def_drop_flags) {
  if (def_drop_flags == NULL) return;
  for (uint32_t i = 0; i < hl->hfn->nparams; i++) {
    if (def_drop_flags[i] == MIR_NONE) continue;
    const MirBlock drop_bb = mir_b_new_block(hl->b), done_bb = mir_b_new_block(hl->b);
    mir_b_cond_enter(hl->b, mir_b_load(hl->b, def_drop_flags[i], MIR_BOOL), drop_bb, done_bb);
    const MirValue v = hl->slots[i] != MIR_NONE ? mir_b_load(hl->b, hl->slots[i], hl->local_tys[i])
                                                : mir_b_use_var(hl->b, hl->vars[i]);
    mir_b_drop(hl->b, v);
    mir_b_jmp(hl->b, done_bb);
    mir_b_enter(hl->b, done_bb);
  }
}

bool hl_conv_is_non_allocating(const MsFacts *facts, MsNode node) {
  if (node == 0) return true;
  for (size_t i = 0; i < facts->conversions.len; i++) {
    const MsConversion *c = &facts->conversions.ptr[i];
    if (c->node != node) continue;
    if (c->kind != MS_CONV_OPTIONAL_WRAP && c->kind != MS_CONV_NARROW && c->kind != MS_CONV_DEREF) return false;
  }
  return true;
}

void hl_premark_borrowed(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty,
                         const MirValue *slots, const MirTy *local_tys, const uint8_t *def_cnt,
                         uint8_t *borrowed_local, uint8_t *non_owning_local) {
  const size_t nblocks = hfn->blocks.len, nlocals = hfn->locals.len;
  for (bool again = true; again;) {
    again = false;
    for (size_t bi = 0; bi < nblocks; bi++) {
      const HirBlockData *bb = &hfn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt s = bb->stmts.ptr[si];
        if (s.kind != HS_ASSIGN || s.dst >= hfn->places.len || hfn->places.ptr[s.dst].proj_len != 0) continue;
        const HirLocal r = hfn->places.ptr[s.dst].root;
        if (r < hfn->nparams || r >= nlocals || def_cnt[r] != 1 || non_owning_local[r] != 0 ||
            (hfn->locals.ptr[r].flags & HIR_LF_DEFAULTED) != 0) {
          continue;
        }
        const bool r_var = (hfn->locals.ptr[r].flags & HIR_LF_VAR) != 0;
        if (s.rvalue.kind == HRV_ITER_INIT && s.rvalue.a.place < hfn->places.len) {
          const HirLocal sr = hfn->places.ptr[s.rvalue.a.place].root;
          if ((hfn->locals.ptr[sr].flags & HIR_LF_VAR) == 0 &&
              ((sr < hfn->nparams && borrowed_local[sr] == 1) || non_owning_local[sr] == 2)) {
            non_owning_local[r] = 2;
            again = true;
          }
          continue;
        }
        if (r_var) continue;
        if (s.rvalue.kind == HRV_ITER_NEXT && s.rvalue.a.place < hfn->places.len) {
          const HirLocal sr = hfn->places.ptr[s.rvalue.a.place].root;
          if (non_owning_local[sr] == 2) { non_owning_local[r] = 2; again = true; }
          continue;
        }
        if ((s.rvalue.kind == HRV_ADDR_OF || s.rvalue.kind == HRV_PROBE) && s.rvalue.a.place < hfn->places.len) {
          const HirLocal sr = hfn->places.ptr[s.rvalue.a.place].root;
          if ((hfn->locals.ptr[sr].flags & HIR_LF_VAR) == 0 &&
              ((sr < hfn->nparams && borrowed_local[sr] == 1) || non_owning_local[sr] == 2)) {
            non_owning_local[r] = 2;
            again = true;
          }
          continue;
        }
        const MirTy dty = local_tys[r];
        const MirTyData *dd = dty != MIR_NONE ? mir_ty_data(cx->module, dty) : NULL;
        const bool boxed_opt = dd != NULL && dd->is_opt && mir_ty_opt_boxed(cx->module, dd->elem);
        if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < hfn->places.len &&
            hl_conv_is_non_allocating(facts, s.rvalue.a.ast) && hl_conv_is_non_allocating(facts, s.ast)) {
          const HirLocal sr = hfn->places.ptr[s.rvalue.a.place].root;
          if ((hfn->locals.ptr[sr].flags & HIR_LF_VAR) == 0 &&
              (!boxed_opt || hl_place_mty(cx, subst, hfn, s.rvalue.a.place, recv_mty) == dty)) {
            if (!s.rvalue.flag && borrowed_local[r] == 0 && slots[r] == MIR_NONE && non_owning_local[sr] == 1) {
              non_owning_local[r] = 1;
              again = true;
            } else if (s.rvalue.a.mode != HIR_MOVE &&
                       ((sr < hfn->nparams && borrowed_local[sr] == 1) || non_owning_local[sr] == 2) &&
                       (borrowed_local[r] == 1 || (!s.rvalue.flag && slots[r] == MIR_NONE && dty != MIR_NONE && mir_needs_drop(cx->module, dty)))) {
              non_owning_local[r] = 2;
              again = true;
            }
          }
          continue;
        }
        if (borrowed_local[r] != 0) continue;
        if (s.rvalue.kind == HRV_REF) {
          const MsRef *ref = ms_facts_ref(facts, s.rvalue.ref_id);
          if (ref != NULL && ref->kind == MS_REF_CONSTANT) {
            const MsExpr *ce = hl_const_expr(cx, ref);
            if (ce != NULL && lower_constant_is_view(cx, &cx->program->modules.ptr[ref->decl.module].facts, ce)) {
              borrowed_local[r] = 1;
              non_owning_local[r] = 1;
              again = true;
            }
          } else if (slots[r] == MIR_NONE && ref != NULL && ref->kind == MS_REF_CASE && dd != NULL && dd->is_opt &&
                     hl_conv_is_non_allocating(facts, s.ast)) {
            non_owning_local[r] = 1;
            again = true;
          }
          continue;
        }
        if (slots[r] != MIR_NONE) continue;
        if ((s.rvalue.kind == HRV_CONST_INT || s.rvalue.kind == HRV_CONST_BOOL || s.rvalue.kind == HRV_CONST_VOID ||
             s.rvalue.kind == HRV_CONST_TEXT) &&
            !boxed_opt && hl_conv_is_non_allocating(facts, s.ast)) {
          non_owning_local[r] = 1;
          again = true;
        }
      }
    }
  }
}

MirValue hl_emit_fallible_default_unwrap(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy param_ty,
                                         uint64_t owned_mask, uint32_t param_idx, MirTy dst_ty, MirValue err_res,
                                         MirTy err_rty, const MirValue *args, const MirValue *dbslots,
                                         const MirTy *dbtys, const MirValue *dwb, uint32_t dnbox,
                                         const HlConvDrop *conv_drops, uint32_t nconv_drops) {
  uint32_t ralt = 0;
  (void)lower_result_def(hl->cx->module, err_rty, &ralt);
  const MirValue is_ok = mir_b_icmp(hl->b, MCC_EQ, mir_b_alt_tag(hl->b, err_res), mir_b_iconst(hl->b, 0));
  const MirBlock ok_bb = mir_b_new_block(hl->b), err_bb = mir_b_new_block(hl->b);
  mir_b_cond_seal(hl->b, is_ok, ok_bb, err_bb);
  mir_b_switch_to(hl->b, err_bb);
  const MirValue conv_err = hl_convert_result_alt(hl, err_res, dst_ty, true);
  const uint32_t saved_inf = hl->inflight_len;
  hl->inflight_len = 0;
  hl_emit_conv_drops(hl, conv_drops, nconv_drops);
  for (uint32_t k = 0; k < dnbox; k++) {
    if ((dwb == NULL || dwb[k] == MIR_NONE) && mir_needs_drop(hl->cx->module, dbtys[k]))
      mir_b_drop(hl->b, mir_b_take(hl->b, dbslots[k], dbtys[k]));
  }
  for (uint32_t k = param_idx; k > 0; k--) {
    const uint32_t fi = k - 1;
    if (fi < 64 && ((owned_mask >> fi) & 1u) != 0)
      hl_release_moved_param(hl->cx, hl->b, args[fi], mir_b_ty(hl->b, args[fi]),
                             hl_call_arg_ms(hl->cx, hl->facts, hl->subst, t, call, fi));
  }
  for (uint32_t k = param_idx + 1; k < call->arg_count; k++) {
    if (call->args[k].source != MS_ARG_WRITTEN || (call->args[k].flags & MS_PARAM_VAR) != 0) continue;
    const HirOperand op = hl_call_arg_op(t, call, k);
    if (op.place >= hl->hfn->places.len || op.mode != HIR_MOVE) continue;
    MirTy vty = MIR_VOID;
    const MirValue v = hl_load_operand(hl, op, true, &vty);
    hl_release_moved_param(hl->cx, hl->b, v, vty, hl_call_arg_ms(hl->cx, hl->facts, hl->subst, t, call, k));
  }
  hl_emit_unwind_check_dropping(hl, conv_err);
  hl->inflight_len = saved_inf;
  hl_store_place(hl, t->dst, conv_err);
  mir_b_jmp(hl->b, hl->mblocks[t->target]);
  mir_b_switch_to(hl->b, ok_bb);
  const MirValue ok_val = mir_b_alt_take(hl->b, err_res, ralt, 0, 0, param_ty);
  mir_b_alt_release(hl->b, err_res, ralt, 0, 1u);
  return ok_val;
}

static bool local_is_const_only(const HirFunc *hfn, HirLocal loc) {
  if (loc < hfn->nparams || (hfn->locals.ptr[loc].flags & HIR_LF_VAR) != 0) return false;
  bool seen = false;
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < hfn->places.len && hfn->places.ptr[s.dst].root == loc) {
        const HirRvalueKind rk = s.rvalue.kind;
        if (rk != HRV_CONST_TEXT && rk != HRV_CONST_INT && rk != HRV_CONST_BOOL && rk != HRV_CONST_VOID) return false;
        seen = true;
      }
    }
    if (bb->term.kind == HT_CALL && bb->term.dst < hfn->places.len && hfn->places.ptr[bb->term.dst].root == loc) {
      return false;
    }
  }
  return seen;
}

static void mark_drop_move_local(Lower *cx, const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty,
                                 HirLocal loc, uint8_t *needs_slot, bool *fn_has_call) {
  if (loc >= hfn->locals.len || needs_slot[loc] != 0 ||
      (hfn->locals.ptr[loc].flags & (HIR_LF_ALIAS | HIR_LF_FLAG | HIR_LF_INT)) != 0 ||
      local_is_const_only(hfn, loc)) return;
  const MirTy pty = hl_local_mty(cx, subst, &hfn->locals.ptr[loc], recv_mty);
  if (pty != MIR_NONE && mir_needs_drop(cx->module, pty)) {
    needs_slot[loc] = 1;
    *fn_has_call = true;
  }
}

static void mark_drop_move_op(Lower *cx, const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty,
                              HirOperand op, uint8_t *needs_slot, bool *fn_has_call) {
  if (op.mode == HIR_MOVE && op.place < hfn->places.len) {
    mark_drop_move_local(cx, subst, hfn, recv_mty, hfn->places.ptr[op.place].root, needs_slot, fn_has_call);
  }
}

void hl_mark_multi_move_slots(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                              MirTy recv_mty, uint8_t *needs_slot, bool *fn_has_call) {
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN) continue;
      const HirProgram *hir = s.rvalue.kind == HRV_MAKE_CLOSURE ? cx->program->hir : NULL;
      if (hir != NULL && s.rvalue.ref_id < hir->funcs.len) {
        const HirFunc *child = &hir->funcs.ptr[s.rvalue.ref_id];
        for (size_t k = 1; k < child->captures.len; k++) {
          if (child->captures.ptr[k].moves)
            mark_drop_move_local(cx, subst, hfn, recv_mty, child->captures.ptr[k].outer_local, needs_slot, fn_has_call);
        }
      } else if (s.rvalue.kind == HRV_MAKE_LIST && s.rvalue.nargs >= 2) {
        for (uint32_t ai = 1; ai < s.rvalue.nargs; ai++)
          mark_drop_move_op(cx, subst, hfn, recv_mty, s.rvalue.args[ai], needs_slot, fn_has_call);
      } else if (s.rvalue.kind == HRV_MAKE_MAP && s.rvalue.flag) {
        mark_drop_move_op(cx, subst, hfn, recv_mty, s.rvalue.b, needs_slot, fn_has_call);
      }
    }
    const HirTerm t = bb->term;
    if (t.kind != HT_CALL) continue;
    const MsCall *call = ms_facts_call(facts, t.ast);
    if (call != NULL) {
      const uint32_t start = t.value.place != HIR_NO_PLACE ? 0u : 1u;
      for (uint32_t i = start; i < call->arg_count; i++) {
        if (call->args[i].source != MS_ARG_WRITTEN) continue;
        mark_drop_move_op(cx, subst, hfn, recv_mty, hl_call_arg_op(&t, call, i), needs_slot, fn_has_call);
      }
    } else {
      const uint32_t start = t.value.place != HIR_NO_PLACE ? 0u : 1u;
      for (uint32_t j = start; j < t.nargs; j++)
        mark_drop_move_op(cx, subst, hfn, recv_mty, t.args[j], needs_slot, fn_has_call);
    }
  }
}

static bool call_has_hold_conv(const MsFacts *facts, const HirTerm *t, const MsCall *c) {
  for (uint32_t i = 0; i < c->arg_count; i++) {
    if ((c->args[i].flags & MS_PARAM_HOLD) == 0) continue;
    if (c->args[i].source != MS_ARG_WRITTEN) return true;
    if (!hl_conv_is_non_allocating(facts, hl_call_arg_op(t, c, i).ast)) return true;
  }
  return false;
}

static bool call_has_hold_temp(const HirFunc *hfn, const HirTerm *t, const MsCall *c) {
  if (t->nargs > 0 && t->args[0].place < hfn->places.len &&
      (hfn->locals.ptr[hfn->places.ptr[t->args[0].place].root].flags & HIR_LF_TEMP) != 0) {
    return true;
  }
  for (uint32_t i = 0; i < c->arg_count; i++) {
    if ((c->args[i].flags & MS_PARAM_HOLD) == 0 || c->args[i].source != MS_ARG_WRITTEN) continue;
    const HirPlaceId pid = hl_call_arg_op(t, c, i).place;
    if (pid < hfn->places.len && (hfn->locals.ptr[hfn->places.ptr[pid].root].flags & HIR_LF_TEMP) != 0) {
      return true;
    }
  }
  return false;
}

static bool call_returns_view_result(const Lower *cx, const MsFacts *facts, const HirFunc *hfn, const HirTerm *t,
                                     const MsCall *c, const MirTy *local_tys, HirLocal dst) {
  if (c == NULL || (t->nargs > 0 && t->args[0].mode == HIR_MOVE) || call_has_hold_conv(facts, t, c)) return false;
  if ((hfn->locals.ptr[dst].flags & HIR_LF_TEMP) == 0 && call_has_hold_temp(hfn, t, c)) return false;
  const MsFunc *cfn = hir_find_func(cx->program, &c->callee);
  if (cfn == NULL || !hir_written_ok_is_ref(cx->program, cfn->result)) return false;
  if (c->callee.kind == MS_REF_OPERATION) {
    if (t->nargs == 0 || t->args[0].place >= hfn->places.len) return false;
    const MirTy rty = local_tys[hfn->places.ptr[t->args[0].place].root];
    return rty != MIR_NONE && mir_ty_data(cx->module, rty)->kind == MK_IFACE;
  }
  if (c->callee.kind == MS_REF_FUNCTION || c->callee.kind == MS_REF_METHOD) {
    return cfn->body.len != 0 && hir_result_is_borrowed(cx->program, c->callee.decl.module, c->callee.decl.node);
  }
  return false;
}

void hl_resolve_view_results(Lower *cx, MsArena *scratch, const MirFunc *stub, const MsFacts *facts,
                             const LowerSubst *subst, const HirFunc *hfn, MirTy *local_tys) {
  const size_t nblocks = hfn->blocks.len, nlocals = hfn->locals.len;
  uint32_t view_ret_alt = 0;
  const bool ret_view_res =
      lower_result_def(cx->module, stub->ret, &view_ret_alt) && mir_owns(cx->module->alts.ptr[view_ret_alt].borrowed, 0);
  if (ret_view_res) {
    const MirAltDef *va = &cx->module->alts.ptr[view_ret_alt];
    for (size_t bi = 0; bi < nblocks; bi++) {
      const HirTerm ct = hfn->blocks.ptr[bi].term;
      if (ct.kind != HT_CALL || ct.dst >= hfn->places.len || hfn->places.ptr[ct.dst].proj_len != 0 || ct.target >= nblocks) continue;
      const HirLocal d = hfn->places.ptr[ct.dst].root;
      if ((hfn->locals.ptr[d].flags & HIR_LF_TEMP) == 0 || local_tys[d] == stub->ret) continue;
      const MsCall *cc = ms_facts_call(facts, ct.ast);
      if (cc == NULL || cc->callee.kind != MS_REF_CASE) continue;
      uint32_t dalt = 0;
      if (!lower_result_def(cx->module, local_tys[d], &dalt)) continue;
      const MirAltDef *da = &cx->module->alts.ptr[dalt];
      if (da->cases[0].nfields != va->cases[0].nfields ||
          (da->cases[0].nfields == 1 && da->cases[0].fields[0].ty != va->cases[0].fields[0].ty) ||
          da->cases[1].nfields != va->cases[1].nfields ||
          (da->cases[1].nfields == 1 && da->cases[1].fields[0].ty != va->cases[1].fields[0].ty)) continue;
      const HirTerm rt = hfn->blocks.ptr[ct.target].term;
      if (rt.kind == HT_RETURN && rt.value.place == ct.dst) local_tys[d] = stub->ret;
    }
  }
  uint8_t *has_view = MS_ARENA_NEW_ARRAY(scratch, uint8_t, nlocals + 1);
  uint8_t *has_plain = MS_ARENA_NEW_ARRAY(scratch, uint8_t, nlocals + 1);
  for (size_t i = 0; i < nlocals; i++) {
    uint32_t alt = 0;
    const bool is_res = lower_result_def(cx->module, local_tys[i], &alt) && cx->module->alts.ptr[alt].cases[0].nfields == 1;
    if (i < hfn->nparams || (hfn->locals.ptr[i].flags & HIR_LF_VAR) != 0 || !is_res || hfn->locals.ptr[i].ty == MS_TY_NONE) {
      has_plain[i] = 1;
    } else if (mir_owns(cx->module->alts.ptr[alt].borrowed, 0)) {
      has_view[i] = 1;
    }
  }
  for (size_t bi = 0; bi < nblocks; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= hfn->places.len) continue;
      const HirPlace dp = hfn->places.ptr[s.dst];
      if (dp.proj_len != 0 || s.rvalue.kind != HRV_USE || s.rvalue.a.place >= hfn->places.len ||
          hfn->places.ptr[s.rvalue.a.place].proj_len != 0) {
        has_plain[dp.root] = 1;
      }
    }
    const HirTerm t = bb->term;
    if (t.kind != HT_CALL || t.dst >= hfn->places.len) continue;
    const HirPlace dp = hfn->places.ptr[t.dst];
    if (dp.proj_len != 0 || has_plain[dp.root]) { has_plain[dp.root] = 1; continue; }
    const MsCall *c = ms_facts_call(facts, t.ast);
    const bool is_ret_case = ret_view_res && local_tys[dp.root] == stub->ret && c != NULL && c->callee.kind == MS_REF_CASE;
    if (call_returns_view_result(cx, facts, hfn, &t, c, local_tys, dp.root) || is_ret_case) {
      has_view[dp.root] = (!is_ret_case && call_has_hold_temp(hfn, &t, c)) ? 2 : 1;
    } else has_plain[dp.root] = 1;
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t bi = 0; bi < nblocks; bi++) {
      const HirBlockData *bb = &hfn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt s = bb->stmts.ptr[si];
        if (s.kind != HS_ASSIGN || s.rvalue.kind != HRV_USE || s.dst >= hfn->places.len ||
            s.rvalue.a.place >= hfn->places.len) continue;
        const HirPlace dp = hfn->places.ptr[s.dst], sp = hfn->places.ptr[s.rvalue.a.place];
        if (dp.proj_len != 0 || sp.proj_len != 0) continue;
        if (has_view[sp.root] == 1 && !has_view[dp.root]) { has_view[dp.root] = 1; changed = true; }
        if ((has_plain[sp.root] || has_view[sp.root] == 2) && !has_plain[dp.root]) { has_plain[dp.root] = 1; changed = true; }
      }
    }
  }
  for (size_t i = hfn->nparams; i < nlocals; i++) {
    if (has_view[i] && !has_plain[i] && (!ret_view_res || local_tys[i] != stub->ret)) {
      local_tys[i] = lower_result_view(cx, subst, hfn->locals.ptr[i].ty);
    }
  }
}
