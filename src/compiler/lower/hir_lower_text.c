/* compiler/lower/hir_lower_text.c: literal/default expression lowering and interpolated text / value-to-string emission. */
#include <stdlib.h>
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

static const MsDecl *hl_default_struct_decl(Lower *cx, MirTy dst_ty, uint32_t *mod_out) {
  const MirTyData *d = mir_ty_data(cx->module, dst_ty);
  if (d == NULL || d->kind != MK_TYPE || cx->module->type_defs.ptr[d->id].c_union) return NULL;
  const MsTy src = lower_source_type(cx, dst_ty);
  const MsDef *def = src != MS_TY_NONE ? ms_check_def_of(cx->program, src) : NULL;
  if (def == NULL || def->symbol == 0) return NULL;
  const MsDecl *decl = cx->program->symbols.ptr[def->symbol].decl;
  if (decl == NULL || decl->kind != MS_D_TYPE) return NULL;
  if (decl->u.type.fields.len != cx->module->type_defs.ptr[d->id].nfields) return NULL;
  if (mod_out != NULL) *mod_out = cx->program->symbols.ptr[def->symbol].module;
  return decl;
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

static bool hl_const_int_eval(Lower *cx, uint32_t expr_mod, const MsExpr *e, int64_t *out) {
  e = hl_resolve_const_expr(cx, &expr_mod, e);
  if (e == NULL) return false;
  if (e->kind == MS_E_NUMBER) {
    uint64_t bits = 0;
    if (!fn_number_bits(ms_names_span(cx->program->names, e->u.sym), &bits)) return false;
    *out = (int64_t)bits;
    return true;
  }
  if (e->kind == MS_E_UNARY && e->op == MS_U_NEG) {
    int64_t v = 0;
    if (!hl_const_int_eval(cx, expr_mod, e->u.bin.left, &v)) return false;
    *out = (int64_t)(0u - (uint64_t)v);
    return true;
  }
  if (e->kind == MS_E_BINARY && (e->op == MS_B_ADD || e->op == MS_B_SUB || e->op == MS_B_MUL)) {
    int64_t l = 0, r = 0;
    if (!hl_const_int_eval(cx, expr_mod, e->u.bin.left, &l) || !hl_const_int_eval(cx, expr_mod, e->u.bin.right, &r)) {
      return false;
    }
    const uint64_t ul = (uint64_t)l, ur = (uint64_t)r;
    *out = e->op == MS_B_ADD ? (int64_t)(ul + ur) : (e->op == MS_B_SUB ? (int64_t)(ul - ur) : (int64_t)(ul * ur));
    return true;
  }
  return false;
}

bool hl_literal_expr_supported(Lower *cx, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty) {
  const MirTyData *d = mir_ty_data(cx->module, dst_ty);
  e = hl_resolve_const_expr(cx, &expr_mod, e);
  if (e == NULL) return dst_ty == MIR_VOID || (d != NULL && d->is_opt);
  if (e->kind == MS_E_NUMBER) return mir_is_scalar(cx->module, dst_ty);
  if (e->kind == MS_E_UNARY && e->op == MS_U_NEG && e->u.bin.left != NULL && e->u.bin.left->kind == MS_E_NUMBER) {
    return mir_is_scalar(cx->module, dst_ty);
  }
  if (e->kind == MS_E_BINARY && hl_ty_is_int_or_bool(cx->module, dst_ty) && dst_ty != MIR_BOOL) {
    int64_t tmp = 0;
    return hl_const_int_eval(cx, expr_mod, e, &tmp);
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
      if (!hl_literal_expr_supported(cx, expr_mod, e->u.list.ptr[i], elem)) return false;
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
      uint32_t decl_mod = expr_mod;
      const MsDecl *decl = hl_default_struct_decl(cx, dst_ty, &decl_mod);
      if (decl != NULL && e->u.call.args.len <= cx->module->type_defs.ptr[d->id].nfields) {
        const MirTypeDef *td = &cx->module->type_defs.ptr[d->id];
        bool ok_args = true;
        for (uint32_t i = 0; i < e->u.call.args.len && ok_args; i++) {
          if (e->u.call.args.ptr[i].name != MS_NAME_EMPTY ||
              !hl_literal_expr_supported(cx, expr_mod, e->u.call.args.ptr[i].value, td->fields[i].ty)) {
            ok_args = false;
          }
        }
        for (uint32_t i = e->u.call.args.len; i < td->nfields && ok_args; i++) {
          if (!hl_literal_expr_supported(cx, decl_mod, decl->u.type.fields.ptr[i]->def, td->fields[i].ty)) ok_args = false;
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
  if (d != NULL && d->is_opt) return hl_literal_expr_supported(cx, expr_mod, e, d->elem);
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
    const MsSpan w = ms_strbuild_span(&clean);
    if (ty == MIR_FLOAT32 && w.len < 128) {
      char buf[128];
      __builtin_memcpy(buf, w.ptr, w.len);
      buf[w.len] = '\0';
      val = (double)strtof(buf, NULL);
    } else {
      (void)ms_parse_float(w, &val);
    }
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

MirValue hl_emit_literal_expr(HirLowerCtx *hl, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty) {
  const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
  e = hl_resolve_const_expr(hl->cx, &expr_mod, e);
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
  if (d != NULL && d->is_opt) return mir_b_opt_some(hl->b, hl_emit_literal_expr(hl, expr_mod, e, d->elem), dst_ty);
  if (e->kind == MS_E_NUMBER) return hl_emit_number(hl, e, dst_ty, false);
  if (e->kind == MS_E_UNARY) return hl_emit_number(hl, e->u.bin.left, dst_ty, true);
  if (e->kind == MS_E_BINARY) {
    int64_t val = 0;
    (void)hl_const_int_eval(hl->cx, expr_mod, e, &val);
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
      MirValue v = hl_emit_literal_expr(hl, expr_mod, e->u.list.ptr[i], elem);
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
    uint32_t decl_mod = expr_mod;
    const MsDecl *decl = hl_default_struct_decl(hl->cx, dst_ty, &decl_mod);
    if (decl != NULL) {
      const MirTypeDef *td = &hl->cx->module->type_defs.ptr[d->id];
      MirValue stack_f[16], *fv = td->nfields <= 16 ? stack_f : ms_alloc(td->nfields * sizeof *fv);
      for (uint32_t i = 0; i < td->nfields; i++) {
        const bool is_written = i < e->u.call.args.len;
        const MsExpr *fe = is_written ? e->u.call.args.ptr[i].value : decl->u.type.fields.ptr[i]->def;
        fv[i] = hl_emit_literal_expr(hl, is_written ? expr_mod : decl_mod, fe, td->fields[i].ty);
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

static MirTyKind hl_lane_kind(const HirLowerCtx *hl, MirTy vec) {
  return (MirTyKind)mir_ty_data(hl->cx->module, mir_ty_data(hl->cx->module, vec)->elem)->kind;
}
static bool hl_lane_is_float(MirTyKind k) { return k == MK_FLOAT || k == MK_FLOAT32; }
static bool hl_lane_is_unsigned(MirTyKind k) { return k == MK_UINT8 || k == MK_UINT16 || k == MK_UINT32 || k == MK_UINT64; }
static MirTy hl_mask_type(HirLowerCtx *hl, MirTy vec) {
  return mir_ty_vec(hl->cx->module, MIR_BOOL, mir_ty_data(hl->cx->module, vec)->id);
}
static MirValue hl_splat_const(HirLowerCtx *hl, MirTy vec, int64_t bits) {
  const MirTy elem = mir_ty_data(hl->cx->module, vec)->elem;
  const MirValue lane = elem == MIR_BOOL ? mir_b_bconst(hl->b, bits != 0) : mir_b_emit0(hl->b, MOP_Const, mir_imm_int(bits), elem);
  return mir_b_emit1(hl->b, MOP_VecSplat, lane, mir_imm_none(), vec);
}
static MirValue hl_vec_bin(HirLowerCtx *hl, MirVBin k, MirValue a, MirValue b) {
  return mir_b_emit2(hl->b, MOP_VecBin, a, b, mir_imm_kind((uint32_t)k), mir_b_ty(hl->b, a));
}
static MirValue hl_vec_cmp(HirLowerCtx *hl, MirCc cc, MirValue a, MirValue b) {
  return mir_b_emit2(hl->b, MOP_VecCmp, a, b, mir_imm_cc(cc), hl_mask_type(hl, mir_b_ty(hl->b, a)));
}
static MirValue hl_vec_shuf(HirLowerCtx *hl, MirVShuf k, int64_t amt, MirValue a, MirValue b) {
  MirImm imm = mir_imm_kind((uint32_t)k);
  imm.i = amt;
  return mir_b_emit2(hl->b, MOP_VecShuffle, a, b, imm, mir_b_ty(hl->b, a));
}
static MirValue hl_vec_truth(HirLowerCtx *hl, MirValue v, MirVRed k) {
  const MirTy ty = mir_b_ty(hl->b, v);
  const MirValue mask = hl_lane_kind(hl, ty) == MK_BOOL ? v : hl_vec_cmp(hl, MCC_NE, v, hl_splat_const(hl, ty, 0));
  return mir_b_emit1(hl->b, MOP_VecReduce, mask, mir_imm_kind((uint32_t)k), k == MVR_MASK ? MIR_INT : MIR_BOOL);
}

bool hl_simd_method_supported(MsSpan op, uint32_t argc) {
  static const char *const BIN[] = {"add", "subtract", "multiply", "divide", "bit_and", "bit_or", "bit_xor",
                                    "equal_lanes", "not_equal_lanes", "less_lanes", "less_equal_lanes",
                                    "greater_lanes", "greater_equal_lanes", "min", "max", "lane", "rotate_lanes",
                                    "interleave_low", "interleave_high", "even_lanes", "odd_lanes"};
  static const char *const UN[] = {"bit_not", "negate", "reverse_lanes", "bitmask", "any", "all"};
  if (argc == 2) {
    for (size_t i = 0; i < MS_COUNT_OF(BIN); i++) {
      if (ms_span_is_text(op, BIN[i])) return true;
    }
  } else if (argc == 1) {
    for (size_t i = 0; i < MS_COUNT_OF(UN); i++) {
      if (ms_span_is_text(op, UN[i])) return true;
    }
  } else if (argc == 3 && ms_span_is_text(op, "select")) {
    return true;
  }
  return false;
}

bool hl_emit_simd_method(HirLowerCtx *hl, MsSpan op, const MirValue *args, uint32_t argc, MirValue *out) {
  static const struct { const char *name; int kind, cc; } OPS[] = {
      {"add", MVB_ADD, -1}, {"subtract", MVB_SUB, -1}, {"multiply", MVB_MUL, -1}, {"divide", MVB_DIV, -1},
      {"bit_and", MVB_AND, -1}, {"bit_or", MVB_OR, -1}, {"bit_xor", MVB_XOR, -1},
      {"equal_lanes", -1, MCC_EQ}, {"not_equal_lanes", -1, MCC_NE}, {"less_lanes", -1, MCC_LT},
      {"less_equal_lanes", -1, MCC_LE}, {"greater_lanes", -1, MCC_GT}, {"greater_equal_lanes", -1, MCC_GE},
  };
  const MirTy vec = mir_b_ty(hl->b, args[0]);
  const MirTyKind lane = hl_lane_kind(hl, vec);
  for (size_t i = 0; argc == 2 && i < MS_COUNT_OF(OPS); i++) {
    if (!ms_span_is_text(op, OPS[i].name)) continue;
    if (OPS[i].kind >= 0) return *out = hl_vec_bin(hl, (MirVBin)OPS[i].kind, args[0], args[1]), true;
    const MirCc cc = hl_lane_is_unsigned(lane) ? mir_cc_unsigned((MirCc)OPS[i].cc) : (MirCc)OPS[i].cc;
    return *out = hl_vec_cmp(hl, cc, args[0], args[1]), true;
  }
  if (argc == 2 && (ms_span_is_text(op, "min") || ms_span_is_text(op, "max"))) {
    const bool lo = ms_span_is_text(op, "min");
    const MirVBin k = hl_lane_is_float(lane) ? (lo ? MVB_FMIN : MVB_FMAX)
                                             : hl_lane_is_unsigned(lane) ? (lo ? MVB_UMIN : MVB_UMAX)
                                                                         : (lo ? MVB_SMIN : MVB_SMAX);
    return *out = hl_vec_bin(hl, k, args[0], args[1]), true;
  }
  if (argc == 1 && ms_span_is_text(op, "bit_not")) {
    const int64_t ones = lane == MK_BOOL ? 1 : lane == MK_UINT8 ? 0xff : lane == MK_UINT16 ? 0xffff : lane == MK_UINT32 ? INT64_C(0xffffffff) : INT64_C(-1);
    return *out = hl_vec_bin(hl, MVB_XOR, args[0], hl_splat_const(hl, vec, ones)), true;
  }
  if (argc == 1 && ms_span_is_text(op, "negate")) {
    MirValue zero;
    if (hl_lane_is_float(lane)) {
      const double mz = -0.0;
      MirImm imm = {.tag = MI_FLOAT};
      __builtin_memcpy(&imm.i, &mz, sizeof mz);
      zero = mir_b_emit1(hl->b, MOP_VecSplat, mir_b_emit0(hl->b, MOP_Const, imm, mir_ty_data(hl->cx->module, vec)->elem), mir_imm_none(), vec);
    } else {
      zero = hl_splat_const(hl, vec, 0);
    }
    return *out = hl_vec_bin(hl, MVB_SUB, zero, args[0]), true;
  }
  if (argc == 3 && ms_span_is_text(op, "select")) {
    return *out = mir_b_emit3(hl->b, MOP_VecSelect, args[1], args[0], args[2], mir_imm_none(), vec), true;
  }
  if (argc == 2 && ms_span_is_text(op, "lane")) {
    const MirValue at = mir_b_emit2(hl->b, MOP_BoundsChk, args[1], mir_b_iconst(hl->b, (int64_t)mir_ty_data(hl->cx->module, vec)->id), mir_imm_none(), MIR_INT);
    hl_emit_fault_site(hl, at);
    return *out = mir_b_emit2(hl->b, MOP_VecLane, args[0], at, mir_imm_none(), mir_ty_data(hl->cx->module, vec)->elem), true;
  }
  if (argc == 2 && ms_span_is_text(op, "rotate_lanes")) {
    const int64_t lanes = (int64_t)mir_ty_data(hl->cx->module, vec)->id;
    const MirValue low = mir_b_binop(hl->b, MOP_And, args[1], mir_b_iconst(hl->b, lanes - 1));
    MirValue res = args[0];
    for (int64_t k = 1; k < lanes; k++) {
      const MirValue here = mir_b_emit1(hl->b, MOP_VecSplat, mir_b_icmp(hl->b, MCC_EQ, low, mir_b_iconst(hl->b, k)), mir_imm_none(), hl_mask_type(hl, vec));
      res = mir_b_emit3(hl->b, MOP_VecSelect, here, hl_vec_shuf(hl, MVS_ROT, k, args[0], args[0]), res, mir_imm_none(), vec);
    }
    return *out = res, true;
  }
  if (argc == 1 && ms_span_is_text(op, "reverse_lanes")) return *out = hl_vec_shuf(hl, MVS_REVERSE, 0, args[0], args[0]), true;
  static const struct { const char *name; MirVShuf kind; } SHUFS[] = {
      {"interleave_low", MVS_ZIP_LO}, {"interleave_high", MVS_ZIP_HI}, {"even_lanes", MVS_EVEN}, {"odd_lanes", MVS_ODD}};
  for (size_t i = 0; argc == 2 && i < MS_COUNT_OF(SHUFS); i++) {
    if (ms_span_is_text(op, SHUFS[i].name)) return *out = hl_vec_shuf(hl, SHUFS[i].kind, 0, args[0], args[1]), true;
  }
  if (argc == 1 && ms_span_is_text(op, "bitmask")) return *out = hl_vec_truth(hl, args[0], MVR_MASK), true;
  if (argc == 1 && (ms_span_is_text(op, "any") || ms_span_is_text(op, "all"))) {
    return *out = hl_vec_truth(hl, args[0], ms_span_is_text(op, "any") ? MVR_ANY : MVR_ALL), true;
  }
  return false;
}

static MirValue hl_simd_seq_addr(HirLowerCtx *hl, MirValue seq, MirValue index, MirTy vec) {
  const MirTy seq_ty = mir_b_ty(hl->b, seq);
  const MirTyData *d = mir_ty_data(hl->cx->module, seq_ty);
  const MirTypeDef *def = &hl->cx->module->type_defs.ptr[d->id];
  const MirValue buf = mir_b_type_get(hl->b, seq, d->id, 0, def->fields[0].ty);
  const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
  const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bd->id];
  const MirValue len_u = mir_b_type_get(hl->b, buf, bd->id, 1, bdef->fields[1].ty);
  const MirValue len = mir_b_ty(hl->b, len_u) == MIR_INT ? len_u : mir_b_emit1(hl->b, MOP_Conv, len_u, mir_imm_none(), MIR_INT);
  if (mir_b_ty(hl->b, index) == MIR_UINT64) index = mir_b_emit1(hl->b, MOP_Conv, index, mir_imm_none(), MIR_INT);
  const MirValue first = mir_b_emit2(hl->b, MOP_BoundsChk, index, len, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, first);
  const MirValue last = mir_b_emit2(hl->b, MOP_BoundsChk,
                                    mir_b_binop(hl->b, MOP_IAdd, first, mir_b_iconst(hl->b, (int64_t)mir_ty_data(hl->cx->module, vec)->id - 1)),
                                    len, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, last);
  const MirValue base = mir_b_opt_get(hl->b, mir_b_type_get(hl->b, buf, bd->id, 0, bdef->fields[0].ty), MIR_PTR);
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const int64_t stride = (int64_t)mir_type_mem(&l, mir_ty_data(hl->cx->module, vec)->elem).size;
  mir_layouts_free(&l);
  return mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, first, mir_b_iconst(hl->b, stride)), mir_imm_none(), MIR_PTR);
}

MirValue hl_emit_simd_load(HirLowerCtx *hl, MirValue seq, MirValue index, MirTy vec) {
  return mir_b_emit1(hl->b, MOP_VecLoad, hl_simd_seq_addr(hl, seq, index, vec), mir_imm_none(), vec);
}

void hl_emit_simd_store(HirLowerCtx *hl, MirValue seq, MirValue index, MirValue vec) {
  const MirValue a[2] = {hl_simd_seq_addr(hl, seq, index, mir_b_ty(hl->b, vec)), vec};
  (void)mir_b_emit(hl->b, MOP_VecStore, a, 2, mir_imm_none(), MIR_NONE);
}

static MirTy hl_c_entry_word(MirTy ty) {
  return (ty == MIR_BOOL || mir_is_narrow_int(ty)) ? MIR_INT : (ty == MIR_FLOAT32 ? MIR_FLOAT : ty);
}
static MirValue hl_c_entry_low_bits(MirBuilder *b, MirValue w, uint32_t bits, bool is_signed) {
  if (!is_signed) return mir_b_binop(b, MOP_And, w, mir_b_iconst(b, (int64_t)((UINT64_C(1) << bits) - 1)));
  const MirValue sh = mir_b_iconst(b, (int64_t)(64 - bits));
  return mir_b_shift(b, MSH_SSHR, mir_b_shift(b, MSH_SHL, w, sh), sh);
}
static MirValue hl_c_entry_rebuild(MirBuilder *b, MirValue w, MirTy ty) {
  if (ty == MIR_FLOAT32) {
    return mir_b_emit1(b, MOP_Cast, mir_b_emit1(b, MOP_Cast, w, mir_imm_cast(MCA_FBITS, 64), MIR_INT),
                       mir_imm_cast(MCA_BITSF, 32), MIR_FLOAT32);
  }
  if (ty == MIR_BOOL) return mir_b_icmp(b, MCC_NE, hl_c_entry_low_bits(b, w, 8, false), mir_b_iconst(b, 0));
  const uint32_t bits = (ty == MIR_INT8 || ty == MIR_UINT8) ? 8u
                        : (ty == MIR_INT16 || ty == MIR_UINT16) ? 16u
                        : (ty == MIR_INT32 || ty == MIR_UINT32) ? 32u : 0u;
  if (bits == 0) return w;
  return mir_b_emit1(b, MOP_Conv,
                     hl_c_entry_low_bits(b, w, bits, ty == MIR_INT8 || ty == MIR_INT16 || ty == MIR_INT32),
                     mir_imm_none(), ty);
}
static MirValue hl_c_entry_result(MirBuilder *b, MirValue v, MirTy ty) {
  if (ty == MIR_BOOL) return mir_b_emit1(b, MOP_Cast, v, mir_imm_cast(MCA_B2I, 0), MIR_INT);
  if (ty == MIR_FLOAT32) {
    return mir_b_emit1(b, MOP_Cast, mir_b_emit1(b, MOP_Cast, v, mir_imm_cast(MCA_FBITS, 32), MIR_INT),
                       mir_imm_cast(MCA_BITSF, 64), MIR_FLOAT);
  }
  return hl_c_entry_word(ty) == ty ? v : mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_INT);
}

bool hl_c_callback_supported(Lower *cx, const MsFacts *facts, const HirTerm *t) {
  if (t->expr == NULL || t->expr->kind != MS_E_CALL || t->expr->u.call.args.len != 1) return false;
  const MsExpr *named = t->expr->u.call.args.ptr[0].value;
  const MsRef *ref = named != NULL ? ms_facts_ref(facts, named->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_FUNCTION) return false;
  const MsSymbolId id = fn_symbol_at(cx, ref->decl);
  if (id == 0) return false;
  return lower_symbol_target(cx, id).nvariables == 0;
}

MirValue hl_emit_c_callback_addr(HirLowerCtx *hl, const HirTerm *t) {
  const MsExpr *named = t->expr->u.call.args.ptr[0].value;
  const MsRef *ref = ms_facts_ref(hl->facts, named->id);
  const MsSymbolId id = fn_symbol_at(hl->cx, ref->decl);
  const LowerTarget target = lower_symbol_target(hl->cx, id);
  const uint32_t callee = lower_instance(hl->cx, &target, NULL, 0, hl->subst);
  MirModule *m = hl->cx->module;
  const MirFunc cf = m->funcs.ptr[callee];
  const MsSpan cn = ms_names_span(&m->names, cf.name);
  const MsName name = lower_fmt_name(hl->cx, "cfn.%.*s", (int)cn.len, (const char *)cn.ptr);
  uint32_t entry = mir_func_by_name(m, name);
  if (entry == MIR_NONE) {
    MirParam *wide = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, (size_t)cf.nparams + 1);
    for (uint32_t i = 0; i < cf.nparams; i++) { wide[i] = cf.params[i]; wide[i].ty = hl_c_entry_word(cf.params[i].ty); }
    MirBuilder b;
    mir_b_init(&b, m, name, wide, cf.nparams, hl_c_entry_word(cf.ret));
    MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)cf.nparams + 1);
    mir_b_params(&b, args, cf.nparams);
    for (uint32_t i = 0; i < cf.nparams; i++) args[i] = hl_c_entry_rebuild(&b, args[i], cf.params[i].ty);
    (void)mir_b_call_rt(&b, mir_extern_get(m, ms_span_of_text("msrt_c_callback_enter"), NULL, 0, MIR_VOID, false, MR_NONE), NULL, 0);
    const MirValue res = mir_b_call(&b, callee, args, cf.nparams);
    mir_b_ret(&b, cf.ret == MIR_VOID ? MIR_NONE : hl_c_entry_result(&b, res, cf.ret));
    entry = lower_b_finish(&b);
    m->funcs.ptr[entry].linkage = ML_INTERNAL;
  }
  return mir_b_emit0(hl->b, MOP_FuncAddr, mir_imm_func(entry), MIR_PTR);
}

static MirTy hl_map_iter_ty(Lower *cx) {
  MirModule *m = cx->module;
  const MsName nm = mir_name(m, ms_span_of_text("hir.map_iter"));
  uint32_t id = mir_type_by_name(m, nm);
  if (id == MIR_NONE) {
    id = mir_add_type(m, nm);
    MirField *f = MS_ARENA_NEW_ARRAY(&m->arena, MirField, 3);
    f[0] = (MirField){.name = mir_name(m, ms_span_of_text("slots")), .ty = MIR_PTR};
    f[1] = (MirField){.name = mir_name(m, ms_span_of_text("used")), .ty = MIR_INT};
    f[2] = (MirField){.name = mir_name(m, ms_span_of_text("idx")), .ty = MIR_INT};
    m->type_defs.ptr[id].fields = f;
    m->type_defs.ptr[id].nfields = 3;
  }
  return mir_ty_type(m, id);
}

static uint32_t hl_iface_next_idx(const MirModule *m, const MirIfaceDef *iface) {
  for (uint32_t i = 0; i < iface->nmethods; i++) {
    if (ms_span_is_text(ms_names_span(&m->names, iface->methods[i].name), "next")) return i;
  }
  return UINT32_MAX;
}

bool hl_iter_resolve(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsExpr *iter_expr, MsTy elem_ms,
                     uint32_t *iter_fn_out, uint32_t *next_fn_out, MirTy *cur_mty_out, MirTy *next_mty_out) {
  if (iter_expr == NULL) return false;
  const MsTy raw = ms_facts_type(facts, iter_expr->id);
  if (raw == MS_TY_NONE) return false;
  MsTy type = ms_ty_unref(&cx->program->types,
                          ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count));
  const MirTy t_mty = lower_type(cx, subst, type);
  if (t_mty == MIR_NONE) return false;
  if (ms_facts_use(facts, iter_expr->id) == MS_USE_MOVE && ms_ty_is(&cx->program->types, type, MS_BUILTIN_List) &&
      elem_ms != MS_TY_NONE &&
      ms_check_holds_resource(cx->program, ms_ty_subst(&cx->program->types, elem_ms, subst->vars, subst->args, subst->count))) {
    return false;
  }
  const MirTyData *td = mir_ty_data(cx->module, t_mty);
  if (td == NULL) return false;
  MirTy mk = MIR_NONE, mv = MIR_NONE;
  if (mir_ty_is_map(cx->module, t_mty, &mk, &mv) && mk != MIR_VOID && mv != MIR_VOID && elem_ms != MS_TY_NONE) {
    const MirTy ety = lower_type(cx, subst, elem_ms);
    const MirTyData *ed = ety != MIR_NONE ? mir_ty_data(cx->module, ety) : NULL;
    if (ed == NULL || ed->kind != MK_TYPE || cx->module->type_defs.ptr[ed->id].nfields != 2) return false;
    if (iter_fn_out != NULL) *iter_fn_out = MIR_NONE;
    if (next_fn_out != NULL) *next_fn_out = MIR_NONE;
    if (cur_mty_out != NULL) *cur_mty_out = hl_map_iter_ty(cx);
    if (next_mty_out != NULL) *next_mty_out = mir_ty_opt(cx->module, ety);
    return true;
  }
  if (td->kind == MK_IFACE) {
    const MirIfaceDef *iface = &cx->module->ifaces.ptr[td->id];
    const uint32_t ni = hl_iface_next_idx(cx->module, iface);
    if (ni == UINT32_MAX || iface->methods[ni].nparams != 0) return false;
    MirTy next_ret = iface->methods[ni].ret;
    uint32_t ralt = 0;
    if (lower_result_def(cx->module, next_ret, &ralt)) {
      if (cx->module->alts.ptr[ralt].cases[0].nfields != 1) return false;
      next_ret = cx->module->alts.ptr[ralt].cases[0].fields[0].ty;
    }
    const MirTyData *nrd = mir_ty_data(cx->module, next_ret);
    if (nrd == NULL || !nrd->is_opt) return false;
    if (iter_fn_out != NULL) *iter_fn_out = MIR_NONE;
    if (next_fn_out != NULL) *next_fn_out = ni;
    if (cur_mty_out != NULL) *cur_mty_out = t_mty;
    if (next_mty_out != NULL) *next_mty_out = next_ret;
    return true;
  }
  uint32_t iter_fn = MIR_NONE;
  uint32_t next_fn = lower_named_method(cx, type, MS_HOOK_NEXT);
  if (next_fn == MIR_NONE) {
    iter_fn = lower_named_method(cx, type, MS_HOOK_ITERATE);
    if (iter_fn == MIR_NONE) return false;
    MsMethodMatchList found = {0};
    MsName iname = MS_NAME_EMPTY;
    if (ms_names_find(cx->program->names, ms_span_of_text("iterate"), &iname)) {
      ms_check_find_method(cx->program, type, iname, &found);
    }
    if (found.len != 0) {
      type = ms_ty_unref(&cx->program->types, ms_ty_result(&cx->program->types, found.ptr[0].ty));
      next_fn = lower_named_method(cx, type, MS_HOOK_NEXT);
    }
    ms_method_match_list_free(&found);
  }
  if (next_fn == MIR_NONE) return false;
  const MirTy cur_mty = lower_type(cx, subst, type);
  if (cur_mty == MIR_NONE) return false;
  const MirFunc *nf = &cx->module->funcs.ptr[next_fn];
  if (nf->nparams < 1 || nf->nparams > 8) return false;
  for (uint32_t i = 1; i < nf->nparams; i++) {
    const MirTy pty = nf->params[i].ty;
    if (pty != MIR_VOID && !mir_ty_data(cx->module, pty)->is_opt) return false;
  }
  MirTy next_ret = nf->ret;
  uint32_t ralt = 0;
  if (lower_result_def(cx->module, next_ret, &ralt)) {
    if (cx->module->alts.ptr[ralt].cases[0].nfields != 1) return false;
    next_ret = cx->module->alts.ptr[ralt].cases[0].fields[0].ty;
  }
  const MirTyData *rd = mir_ty_data(cx->module, next_ret);
  if (next_ret != MIR_PTR && (rd == NULL || !rd->is_opt)) return false;
  if (iter_fn_out != NULL) *iter_fn_out = iter_fn;
  if (next_fn_out != NULL) *next_fn_out = next_fn;
  if (cur_mty_out != NULL) *cur_mty_out = iter_fn == MIR_NONE ? MIR_PTR : cur_mty;
  if (next_mty_out != NULL) *next_mty_out = next_ret;
  return true;
}

static MirValue hl_unwrap_iter_result(HirLowerCtx *hl, MirValue res, MirTy next_mty) {
  uint32_t ralt = 0;
  if (!lower_result_def(hl->cx->module, mir_b_ty(hl->b, res), &ralt)) return res;
  const MirBlock ok_bb = mir_b_new_block(hl->b), err_bb = mir_b_new_block(hl->b);
  mir_b_cond(hl->b, mir_b_icmp(hl->b, MCC_EQ, mir_b_alt_tag(hl->b, res), mir_b_iconst(hl->b, 0)), ok_bb, err_bb);
  mir_b_seal_block(hl->b, ok_bb);
  mir_b_seal_block(hl->b, err_bb);
  mir_b_switch_to(hl->b, err_bb);
  MirValue ret_err = mir_b_ty(hl->b, res) == hl->b->func.ret ? res : hl_convert_result_alt(hl, res, hl->b->func.ret);
  mir_b_ret(hl->b, hl_emit_return_with_close_err(hl, ret_err, hl->b->func.ret));
  mir_b_switch_to(hl->b, ok_bb);
  const MirValue opt_v = mir_b_alt_get(hl->b, res, ralt, 0, 0, next_mty);
  mir_b_forget(hl->b, res);
  return opt_v;
}

MirValue hl_emit_iter_init(HirLowerCtx *hl, const HirRvalue *rv) {
  uint32_t iter_fn = MIR_NONE;
  MirTy cur_mty = MIR_NONE;
  (void)hl_iter_resolve(hl->cx, hl->facts, hl->subst, rv->expr, rv->ty, &iter_fn, NULL, &cur_mty, NULL);
  const MsTy raw = ms_facts_type(hl->facts, rv->expr->id);
  const MsTy type = ms_ty_unref(&hl->cx->program->types,
                                ms_ty_subst(&hl->cx->program->types, raw, hl->subst->vars, hl->subst->args, hl->subst->count));
  const MirTy t_mty = lower_type(hl->cx, hl->subst, type);
  MirTy mk = MIR_NONE, mv = MIR_NONE;
  if (mir_ty_is_map(hl->cx->module, t_mty, &mk, &mv)) {
    const MirValue map = hl_coerce_ref(hl, hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, false, NULL), false), t_mty, false);
    const uint32_t mid = mir_ty_data(hl->cx->module, t_mty)->id;
    const MirTypeDef *mdef = &hl->cx->module->type_defs.ptr[mid];
    const MirValue tbl = mir_b_type_get(hl->b, map, mid, 0, mdef->fields[0].ty);
    const uint32_t tid = mir_ty_data(hl->cx->module, mdef->fields[0].ty)->id;
    const MirTypeDef *tdef = &hl->cx->module->type_defs.ptr[tid];
    const MirValue sopt = mir_b_type_get(hl->b, tbl, tid, 0, tdef->fields[0].ty);
    const MirValue slots = mir_b_select(hl->b, mir_b_opt_is_some(hl->b, sopt), mir_b_opt_get(hl->b, sopt, MIR_PTR), mir_b_ptr_null(hl->b));
    const MirValue used = mir_b_emit1(hl->b, MOP_Conv, mir_b_type_get(hl->b, tbl, tid, 3, tdef->fields[3].ty), mir_imm_none(), MIR_INT);
    const MirValue f[3] = {slots, used, mir_b_iconst(hl->b, 0)};
    return mir_b_emit(hl->b, MOP_TypeNew, f, 3, mir_imm_type(mir_ty_data(hl->cx->module, cur_mty)->id), cur_mty);
  }
  if (iter_fn != MIR_NONE) {
    const MirFunc *itf = &hl->cx->module->funcs.ptr[iter_fn];
    const MirTy pty = itf->params[0].ty;
    MirValue recv = MIR_NONE;
    if (pty == MIR_PTR && hl_place_mty(hl->cx, hl->subst, hl->hfn, rv->a.place, hl->receiver_mty) != MIR_PTR) {
      recv = hl_var_arg_addr(hl, rv->a.place);
      if (recv == MIR_NONE) {
        const MirValue tmp = hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, false, NULL), false);
        recv = mir_b_slot(hl->b, mir_b_ty(hl->b, tmp));
        mir_b_store(hl->b, recv, tmp);
      }
    } else {
      recv = hl_coerce_ref(hl, hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, itf->params[0].mode == MM_MOVE, NULL),
                                             itf->params[0].mode == MM_MOVE),
                           pty, itf->params[0].mode == MM_MOVE);
    }
    const MirValue cur = mir_b_call1(hl->b, iter_fn, recv);
    hl_emit_unwind_check(hl);
    return cur;
  }
  if (cur_mty == MIR_PTR) {
    const MirValue addr = hl_var_arg_addr(hl, rv->a.place);
    if (addr != MIR_NONE) return addr;
    const MirValue tmp = hl_coerce_ref(hl, hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, true, NULL), true), t_mty, true);
    return mir_b_slot_with(hl->b, t_mty, tmp, mir_needs_drop(hl->cx->module, t_mty));
  }
  return hl_coerce_ref(hl, hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, true, NULL), true), cur_mty, true);
}

MirValue hl_emit_iter_next(HirLowerCtx *hl, const HirRvalue *rv) {
  uint32_t next_fn = MIR_NONE;
  MirTy cur_mty = MIR_NONE, next_mty = MIR_NONE;
  (void)hl_iter_resolve(hl->cx, hl->facts, hl->subst, rv->expr, rv->ty, NULL, &next_fn, &cur_mty, &next_mty);
  const HirLocal cur_loc = hl->hfn->places.ptr[rv->a.place].root;
  const MsTy raw = ms_facts_type(hl->facts, rv->expr->id);
  const MsTy type = ms_ty_unref(&hl->cx->program->types,
                                ms_ty_subst(&hl->cx->program->types, raw, hl->subst->vars, hl->subst->args, hl->subst->count));
  const MirTy t_mty = lower_type(hl->cx, hl->subst, type);
  MirTy mk = MIR_NONE, mv = MIR_NONE;
  if (mir_ty_is_map(hl->cx->module, t_mty, &mk, &mv)) {
    const uint32_t cid = mir_ty_data(hl->cx->module, cur_mty)->id;
    const MirValue cur = mir_b_load(hl->b, hl->slots[cur_loc], cur_mty);
    const MirValue slots = mir_b_type_get(hl->b, cur, cid, 0, MIR_PTR);
    const MirValue used = mir_b_type_get(hl->b, cur, cid, 1, MIR_INT);
    const MirValue idx = mir_b_type_get(hl->b, cur, cid, 2, MIR_INT);
    const LowerPick pick = lower_pick_begin(hl->b, mir_b_icmp(hl->b, MCC_LT, idx, used), next_mty, MM_MOVE);
    mir_b_store(hl->b, mir_b_ptr_field(hl->b, hl->slots[cur_loc], cid, 2), mir_b_binop(hl->b, MOP_IAdd, idx, mir_b_iconst(hl->b, 1)));
    const uint32_t mid = mir_ty_data(hl->cx->module, t_mty)->id;
    const MirTy slot_ty = hl->cx->module->type_defs.ptr[mid].map_slot1 - 1;
    const uint32_t sid = mir_ty_data(hl->cx->module, slot_ty)->id;
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const int64_t stride = (int64_t)mir_type_mem(&l, slot_ty).size;
    mir_layouts_free(&l);
    const MirValue ep = mir_b_emit2(hl->b, MOP_PtrAdd, slots, mir_b_binop(hl->b, MOP_IMul, idx, mir_b_iconst(hl->b, stride)), mir_imm_none(), MIR_PTR);
    MirValue kv = mir_b_load(hl->b, mir_b_ptr_field(hl->b, ep, sid, 1), mk);
    MirValue vv = mir_b_load(hl->b, mir_b_ptr_field(hl->b, ep, sid, 2), mv);
    if (mir_needs_drop(hl->cx->module, mk)) kv = mir_b_clone(hl->b, kv, mk);
    if (mir_needs_drop(hl->cx->module, mv)) vv = mir_b_clone(hl->b, vv, mv);
    const MirTy ety = mir_ty_data(hl->cx->module, next_mty)->elem;
    const MirValue ef[2] = {kv, vv};
    const MirValue ent = mir_b_emit(hl->b, MOP_TypeNew, ef, 2, mir_imm_type(mir_ty_data(hl->cx->module, ety)->id), ety);
    lower_pick_else(hl->b, &pick, mir_b_opt_some(hl->b, ent, next_mty));
    return lower_pick_end(hl->b, &pick, mir_b_opt_none(hl->b, next_mty));
  }
  const MirTyData *cd = mir_ty_data(hl->cx->module, cur_mty);
  if (cd != NULL && cd->kind == MK_IFACE) {
    const MirIfaceDef *iface = &hl->cx->module->ifaces.ptr[cd->id];
    const MirMethodSig *sig = &iface->methods[next_fn];
    const MirValue self_arg = mir_b_load(hl->b, hl->slots[cur_loc], cur_mty);
    const MirValue res = mir_b_emit(hl->b, MOP_Call, &self_arg, 1, (MirImm){.tag = MI_METHOD, .a = cd->id, .b = next_fn}, sig->ret);
    hl_emit_unwind_check(hl);
    return hl_unwrap_iter_result(hl, res, next_mty);
  }
  const MirFunc *nf = &hl->cx->module->funcs.ptr[next_fn];
  MirValue args[8];
  const MirValue cur_ptr = cur_mty == MIR_PTR ? mir_b_load(hl->b, hl->slots[cur_loc], MIR_PTR) : hl->slots[cur_loc];
  args[0] = nf->params[0].ty == MIR_PTR ? cur_ptr : mir_b_load(hl->b, cur_ptr, t_mty);
  for (uint32_t i = 1; i < nf->nparams; i++) {
    const MirTy pty = nf->params[i].ty;
    args[i] = pty == MIR_VOID ? mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID) : mir_b_opt_none(hl->b, pty);
  }
  const MirValue res = mir_b_call(hl->b, next_fn, args, nf->nparams);
  hl_emit_unwind_check(hl);
  return hl_unwrap_iter_result(hl, res, next_mty);
}

bool hl_try_inline_extern(HirLowerCtx *hl, MsSpan nm, const MirValue *vals, uint32_t n, MirTy ret_ty, MirValue *out) {
  if (n == 1 && hl_ty_is_float(ret_ty)) {
    if (ms_span_is_text(nm, "msstd_math_ceil")) { *out = mir_b_emit1(hl->b, MOP_FUn, vals[0], mir_imm_kind(MFU_CEIL), ret_ty); return true; }
    if (ms_span_is_text(nm, "msstd_math_floor")) { *out = mir_b_emit1(hl->b, MOP_FUn, vals[0], mir_imm_kind(MFU_FLOOR), ret_ty); return true; }
    if (ms_span_is_text(nm, "msstd_math_sqrt")) { *out = mir_b_emit1(hl->b, MOP_FUn, vals[0], mir_imm_kind(MFU_SQRT), ret_ty); return true; }
    if (ms_span_is_text(nm, "msstd_math_truncate")) { *out = mir_b_emit1(hl->b, MOP_FUn, vals[0], mir_imm_kind(MFU_TRUNC), ret_ty); return true; }
    if (ms_span_is_text(nm, "msrt_float32_from_bits")) { *out = mir_b_emit1(hl->b, MOP_Cast, vals[0], mir_imm_cast(MCA_BITSF, 32), ret_ty); return true; }
    if (ms_span_is_text(nm, "msrt_float_from_bits")) { *out = mir_b_emit1(hl->b, MOP_Cast, vals[0], mir_imm_cast(MCA_BITSF, 64), ret_ty); return true; }
  }
  if (n == 1) {
    if (ms_span_is_text(nm, "msrt_bits_count_ones")) { *out = mir_b_emit1(hl->b, MOP_BitCount, vals[0], mir_imm_kind(MBC_POPCNT), ret_ty); return true; }
    if (ms_span_is_text(nm, "msrt_bits_leading_zeros")) { *out = mir_b_emit1(hl->b, MOP_BitCount, vals[0], mir_imm_kind(MBC_CLZ), ret_ty); return true; }
    if (ms_span_is_text(nm, "msrt_bits_trailing_zeros")) { *out = mir_b_emit1(hl->b, MOP_BitCount, vals[0], mir_imm_kind(MBC_CTZ), ret_ty); return true; }
    if (ms_span_is_text(nm, "msrt_float32_to_bits")) { *out = mir_b_emit1(hl->b, MOP_Cast, vals[0], mir_imm_cast(MCA_FBITS, 32), ret_ty); return true; }
    if (ms_span_is_text(nm, "msrt_float_to_bits")) { *out = mir_b_emit1(hl->b, MOP_Cast, vals[0], mir_imm_cast(MCA_FBITS, 64), ret_ty); return true; }
    if (ms_span_is_text(nm, "msrt_float_truncate_to_int")) { *out = mir_b_emit1(hl->b, MOP_Cast, vals[0], mir_imm_cast(MCA_F2I_OPT, 0), ret_ty); return true; }
    if (ms_span_is_text(nm, "msrt_string_length")) {
      const MirValue len = mir_b_emit1(hl->b, MOP_StrBytes, vals[0], mir_imm_none(), MIR_INT);
      *out = ret_ty == MIR_INT ? len : mir_b_emit1(hl->b, MOP_Conv, len, mir_imm_none(), ret_ty);
      return true;
    }
    if (ms_span_is_text(nm, "msrt_string_is_empty")) {
      const MirValue len = mir_b_emit1(hl->b, MOP_StrBytes, vals[0], mir_imm_none(), MIR_INT);
      *out = mir_b_icmp(hl->b, MCC_EQ, len, mir_b_iconst(hl->b, 0));
      return true;
    }
  }
  if (n == 2) {
    if (ms_span_is_text(nm, "msrt_bits_rotate_left")) { *out = mir_b_emit2(hl->b, MOP_Shift, vals[0], vals[1], mir_imm_kind(MSH_ROTL), ret_ty); return true; }
    if (ms_span_is_text(nm, "msrt_bits_rotate_right")) { *out = mir_b_emit2(hl->b, MOP_Shift, vals[0], vals[1], mir_imm_kind(MSH_ROTR), ret_ty); return true; }
    if (ms_span_is_text(nm, "msrt_bits_wrapping_add")) { *out = mir_b_binop(hl->b, MOP_IAdd, vals[0], vals[1]); return true; }
    if (ms_span_is_text(nm, "msrt_bits_wrapping_subtract")) { *out = mir_b_binop(hl->b, MOP_ISub, vals[0], vals[1]); return true; }
    if (ms_span_is_text(nm, "msrt_bits_wrapping_multiply")) { *out = mir_b_binop(hl->b, MOP_IMul, vals[0], vals[1]); return true; }
  }
  return false;
}

MirValue hl_var_arg_pass(HirLowerCtx *hl, HirOperand op, MirValue *box_slot, MirTy *box_ty) {
  *box_slot = MIR_NONE;
  *box_ty = MIR_VOID;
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
  return hl_var_arg_addr(hl, op.place);
}

void hl_var_arg_cleanup(HirLowerCtx *hl, const MirValue *slots, const MirTy *tys, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) {
    if (slots[i] == MIR_NONE) continue;
    const MirValue taken = mir_b_take(hl->b, slots[i], tys[i]);
    if (mir_needs_drop(hl->cx->module, tys[i])) mir_b_drop(hl->b, taken);
  }
}

bool hl_closure_supported(Lower *cx, const LowerSubst *subst, const HirFunc *parent, MirTy recv_mty,
                          uint32_t child_id, MirTy fn_ty) {
  HirProgram *hir = ms_hir_attach(cx->program);
  if (hir == NULL || child_id >= hir->funcs.len) return false;
  const HirFunc *child = &hir->funcs.ptr[child_id];
  if (!child->is_lambda || child->blocks.len == 0) return false;
  const MirTyData *d = fn_ty != MIR_NONE ? mir_ty_data(cx->module, fn_ty) : NULL;
  if (d == NULL || d->kind != MK_FN || d->nargs != child->nparams || d->ret_borrowed) return false;
  for (uint32_t i = 0; i < d->nargs; i++) {
    if (mir_param_is_var(d->owned, i)) return false;
    if (hl_local_mty(cx, subst, &child->locals.ptr[i], recv_mty) != d->args[i]) return false;
  }
  const MsFacts *cfacts = &cx->program->modules.ptr[child->module].facts;
  const bool escapes = ms_facts_use(&cx->program->modules.ptr[parent->module].facts, child->node) == MS_USE_MOVE;
  for (size_t k = 0; k < child->captures.len; k++) {
    const HirCapture cap = child->captures.ptr[k];
    if (cap.outer_local >= parent->locals.len || cap.inner_local >= child->locals.len) return false;
    if ((parent->locals.ptr[cap.outer_local].flags & HIR_LF_VAR) != 0) return false;
    const MsTy raw_cap = parent->locals.ptr[cap.outer_local].ty;
    const MsTy cap_ct = raw_cap != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw_cap, subst->vars, subst->args, subst->count) : MS_TY_NONE;
    if (escapes && !cap.moves && cap_ct != MS_TY_NONE && ms_check_holds_resource(cx->program, cap_ct)) return false;
    const MirTy oty = hl_local_mty(cx, subst, &parent->locals.ptr[cap.outer_local], recv_mty);
    const MirTy ity = hl_local_mty(cx, subst, &child->locals.ptr[cap.inner_local], recv_mty);
    const MirTyData *od = oty != MIR_NONE ? mir_ty_data(cx->module, oty) : NULL;
    if (oty == MIR_NONE || oty == MIR_VOID || (oty != ity && !(od != NULL && od->kind == MK_REF && od->elem == ity))) return false;
    for (size_t bi = 0; bi < child->blocks.len; bi++) {
      const HirBlockData *bb = &child->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt st = bb->stmts.ptr[si];
        if (st.kind == HS_ASSIGN && st.dst < child->places.len && child->places.ptr[st.dst].root == cap.inner_local) return false;
        if (st.kind == HS_ASSIGN && st.rvalue.kind == HRV_ADDR_OF && st.rvalue.flag &&
            st.rvalue.a.place < child->places.len && child->places.ptr[st.rvalue.a.place].root == cap.inner_local) return false;
      }
      if (bb->term.kind == HT_CALL) {
        const MsCall *call = ms_facts_call(cfacts, bb->term.ast);
        for (uint32_t ai = 0; call != NULL && ai < bb->term.nargs; ai++) {
          const HirPlaceId pid = bb->term.args[ai].place;
          if (pid >= child->places.len || child->places.ptr[pid].root != cap.inner_local) continue;
          if (ai == 0 && call->callee.kind == MS_REF_METHOD) {
            const MsMethodEntry *me = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
            if (me != NULL && me->source != NULL && me->source->mutating) return false;
          }
          for (uint32_t pi = 0; pi < call->arg_count; pi++) {
            if (call->args[pi].source == MS_ARG_WRITTEN && call->args[pi].node.node == bb->term.args[ai].ast &&
                (call->args[pi].flags & MS_PARAM_VAR) != 0) return false;
          }
        }
      }
    }
  }
  MirFunc fake_stub = {.nparams = d->nargs + 1u, .ret = d->elem};
  return hir_func_ineligible(cx, NULL, &fake_stub, subst, child, recv_mty) == NULL;
}
