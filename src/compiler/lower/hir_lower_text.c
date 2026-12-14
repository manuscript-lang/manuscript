/* compiler/lower/hir_lower_text.c: literal/default expression lowering and interpolated text / value-to-string emission. */
#include "base/alloc.h"
#include "base/float_parse.h"
#include "compiler/lower/hir_lower_internal.h"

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

static bool hl_is_null_ptr_call(const MsNames *names, const MsExpr *e) {
  if (e->kind != MS_E_CALL || e->u.call.args.len != 0 || e->u.call.callee == NULL) return false;
  const MsExpr *cal = e->u.call.callee;
  if (cal->kind == MS_E_INDEX) cal = cal->u.bin.left;
  if (cal->kind == MS_E_NAME) return ms_span_is_text(ms_names_span(names, cal->u.sym), "null_ptr");
  if (cal->kind == MS_E_MEMBER) return ms_span_is_text(ms_names_span(names, cal->u.member.name), "null_ptr");
  return false;
}

static const MsDecl *hl_default_struct_decl(Lower *cx, MirTy dst_ty) {
  const MirTyData *d = mir_ty_data(cx->module, dst_ty);
  if (d == NULL || d->kind != MK_TYPE || cx->module->type_defs.ptr[d->id].c_union) return NULL;
  const MsTy src = lower_source_type(cx, dst_ty);
  const MsDef *def = src != MS_TY_NONE ? ms_check_def_of(cx->program, src) : NULL;
  if (def == NULL || def->symbol == 0) return NULL;
  const MsDecl *decl = cx->program->symbols.ptr[def->symbol].decl;
  if (decl == NULL || decl->kind != MS_D_TYPE) return NULL;
  if (decl->u.type.fields.len != cx->module->type_defs.ptr[d->id].nfields) return NULL;
  return decl;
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

static bool hl_const_int_eval(const MsNames *names, const MsExpr *e, int64_t *out) {
  if (e == NULL) return false;
  if (e->kind == MS_E_NUMBER) {
    uint64_t bits = 0;
    if (!fn_number_bits(ms_names_span(names, e->u.sym), &bits)) return false;
    *out = (int64_t)bits;
    return true;
  }
  if (e->kind == MS_E_UNARY && e->op == MS_U_NEG) {
    int64_t v = 0;
    if (!hl_const_int_eval(names, e->u.bin.left, &v)) return false;
    *out = (int64_t)(0u - (uint64_t)v);
    return true;
  }
  if (e->kind == MS_E_BINARY && (e->op == MS_B_ADD || e->op == MS_B_SUB || e->op == MS_B_MUL)) {
    int64_t l = 0, r = 0;
    if (!hl_const_int_eval(names, e->u.bin.left, &l) || !hl_const_int_eval(names, e->u.bin.right, &r)) return false;
    const uint64_t ul = (uint64_t)l, ur = (uint64_t)r;
    *out = e->op == MS_B_ADD ? (int64_t)(ul + ur) : (e->op == MS_B_SUB ? (int64_t)(ul - ur) : (int64_t)(ul * ur));
    return true;
  }
  return false;
}

bool hl_literal_expr_supported(Lower *cx, const MsExpr *e, MirTy dst_ty) {
  const MirTyData *d = mir_ty_data(cx->module, dst_ty);
  if (e == NULL) return dst_ty == MIR_VOID || (d != NULL && d->is_opt);
  if (e->kind == MS_E_NUMBER) return mir_is_scalar(cx->module, dst_ty);
  if (e->kind == MS_E_UNARY && e->op == MS_U_NEG && e->u.bin.left != NULL && e->u.bin.left->kind == MS_E_NUMBER) {
    return mir_is_scalar(cx->module, dst_ty);
  }
  if (e->kind == MS_E_BINARY && hl_ty_is_int_or_bool(cx->module, dst_ty) && dst_ty != MIR_BOOL) {
    int64_t tmp = 0;
    return hl_const_int_eval(cx->program->names, e, &tmp);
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
  if (e->kind == MS_E_CALL) {
    if (e->u.call.args.len == 0) {
      if (dst_ty == MIR_STR && hl_is_caller_default(cx->program->names, e, NULL)) return true;
      if (d != NULL && d->is_opt && d->elem == MIR_PTR && hl_is_null_ptr_call(cx->program->names, e)) return true;
      if (d != NULL && d->kind == MK_TYPE &&
          (cx->module->type_defs.ptr[d->id].bytes || mir_ty_is_list(cx->module, dst_ty, NULL) ||
           mir_ty_is_map_or_set(cx->module, dst_ty) || hl_is_buf_ty(cx->module, dst_ty) || hl_is_table_ty(cx->module, dst_ty))) {
        return true;
      }
    }
    if (d != NULL && d->kind == MK_TYPE) {
      const MsDecl *decl = hl_default_struct_decl(cx, dst_ty);
      if (decl != NULL && e->u.call.args.len <= cx->module->type_defs.ptr[d->id].nfields) {
        const MirTypeDef *td = &cx->module->type_defs.ptr[d->id];
        bool ok_args = true;
        for (uint32_t i = 0; i < e->u.call.args.len && ok_args; i++) {
          if (e->u.call.args.ptr[i].name != MS_NAME_EMPTY ||
              !hl_literal_expr_supported(cx, e->u.call.args.ptr[i].value, td->fields[i].ty)) {
            ok_args = false;
          }
        }
        for (uint32_t i = e->u.call.args.len; i < td->nfields && ok_args; i++) {
          if (!hl_literal_expr_supported(cx, decl->u.type.fields.ptr[i]->def, td->fields[i].ty)) ok_args = false;
        }
        if (ok_args) return true;
      }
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

MirValue hl_emit_number(HirLowerCtx *hl, const MsExpr *expr, MirTy ty, bool negate) {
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

static MirValue hl_emit_value_text(HirLowerCtx *hl, MirValue val, MirTy ty, MsNode ast) {
  const MsTy raw = ast != 0 ? ms_facts_type(hl->facts, ast) : MS_TY_NONE;
  const MsTy checked = raw != MS_TY_NONE
                           ? ms_ty_subst(&hl->cx->program->types, raw, hl->subst->vars, hl->subst->args, hl->subst->count)
                           : lower_source_type(hl->cx, ty);
  const uint32_t own = checked != MS_TY_NONE ? lower_named_method(hl->cx, checked, MS_HOOK_TO_STRING) : MIR_NONE;
  if (own != MIR_NONE && hl->cx->module->funcs.ptr[own].ret == MIR_STR) {
    const MirValue res = mir_b_call1(hl->b, own, val);
    hl_emit_unwind_check(hl);
    return res;
  }
  const MirTyData *d = mir_ty_data(hl->cx->module, ty);
  if (d != NULL && d->kind == MK_IFACE) {
    const uint32_t mid = hl->cx->module->ifaces.ptr[d->id].nmethods - 1u;
    const MirValue res = mir_b_emit1(hl->b, MOP_Call, val, (MirImm){.tag = MI_METHOD, .a = d->id, .b = mid}, MIR_STR);
    hl_emit_unwind_check(hl);
    return res;
  }
  static const char *const SCALAR_TEXT[MIR_BUILTIN_TYPES] = {
      [MIR_FLOAT] = "msrt_float_to_string",   [MIR_FLOAT32] = "msrt_float32_to_string",
      [MIR_BOOL] = "msrt_bool_to_string",     [MIR_UINT64] = "msrt_uint_to_string",
      [MIR_INT8] = "msrt_int_to_string",      [MIR_INT16] = "msrt_int_to_string",
      [MIR_INT32] = "msrt_int_to_string",     [MIR_UINT8] = "msrt_int_to_string",
      [MIR_UINT16] = "msrt_int_to_string",    [MIR_UINT32] = "msrt_int_to_string",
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

MirValue hl_emit_make_text(HirLowerCtx *hl, const HirRvalue *rv) {
  const uint32_t total = rv->expr->u.text.len;
  if (total == 0) return mir_b_str_lit(hl->b, ms_span_of_text(""));
  MirTy stack_tys[16], *tys = total <= 16 ? stack_tys : ms_alloc(total * sizeof *tys);
  MirValue stack_vals[16], *vals = total <= 16 ? stack_vals : ms_alloc(total * sizeof *vals);
  bool any_int = false, first_borrowed = false;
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
    if (pty == MIR_STR) {
      if (i == 0) first_borrowed = true;
    } else if (pty == MIR_INT || pty == MIR_UINT64) {
      any_int = true;
    } else {
      pv = hl_emit_value_text(hl, pv, pty, op.ast);
      pty = MIR_STR;
    }
    vals[i] = pv;
    tys[i] = pty;
  }
  MirValue res = MIR_NONE;
  if (total == 1 && any_int) {
    res = hl_call_join(hl, tys[0] == MIR_UINT64 ? "msrt_uint_to_string" : "msrt_int_to_string", tys, 1, vals, MR_NONE);
  } else if (total == 1) {
    res = first_borrowed ? mir_b_clone(hl->b, vals[0], MIR_STR) : vals[0];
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
  if (e->kind == MS_E_BINARY) {
    int64_t val = 0;
    (void)hl_const_int_eval(hl->cx->program->names, e, &val);
    return dst_ty == MIR_INT ? mir_b_iconst(hl->b, val) : mir_b_emit0(hl->b, MOP_Const, mir_imm_int(val), dst_ty);
  }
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
  if (e->kind == MS_E_CALL) {
    if (e->u.call.args.len == 0) {
      bool is_frame = false;
      if (dst_ty == MIR_STR && hl_is_caller_default(hl->cx->program->names, e, &is_frame)) {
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
      if (hl_is_buf_ty(hl->cx->module, dst_ty)) return hl_emit_empty_buf(hl, dst_ty);
      if (hl_is_table_ty(hl->cx->module, dst_ty)) return hl_emit_empty_table(hl, dst_ty);
      if (mir_ty_is_map_or_set(hl->cx->module, dst_ty)) return hl_emit_empty_map(hl, dst_ty);
      if (hl->cx->module->type_defs.ptr[d->id].bytes || mir_ty_is_list(hl->cx->module, dst_ty, NULL)) {
        return hl_emit_empty_seq(hl, dst_ty);
      }
    }
    const MsDecl *decl = hl_default_struct_decl(hl->cx, dst_ty);
    if (decl != NULL) {
      const MirTypeDef *td = &hl->cx->module->type_defs.ptr[d->id];
      MirValue stack_f[16], *fv = td->nfields <= 16 ? stack_f : ms_alloc(td->nfields * sizeof *fv);
      for (uint32_t i = 0; i < td->nfields; i++) {
        const MsExpr *fe = i < e->u.call.args.len ? e->u.call.args.ptr[i].value : decl->u.type.fields.ptr[i]->def;
        fv[i] = hl_emit_literal_expr(hl, fe, td->fields[i].ty);
        if (td->fields[i].ty == MIR_STR) fv[i] = mir_b_clone(hl->b, fv[i], MIR_STR);
      }
      const MirValue res = mir_b_emit(hl->b, MOP_TypeNew, fv, td->nfields, mir_imm_type(d->id), dst_ty);
      if (fv != stack_f) ms_free(fv);
      return res;
    }
    return hl_emit_empty_seq(hl, dst_ty);
  }
  return hl_emit_text(hl, e);
}
