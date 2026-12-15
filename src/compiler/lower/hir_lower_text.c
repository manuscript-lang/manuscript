/* compiler/lower/hir_lower_text.c: literal/default expression lowering and interpolated text / value-to-string emission. */
#include <stdlib.h>
#include "base/alloc.h"
#include "base/decimal_parse.h"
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

static bool hl_const_float_eval(Lower *cx, uint32_t expr_mod, const MsExpr *e, double *out) {
  e = hl_resolve_const_expr(cx, &expr_mod, e);
  if (e == NULL) return false;
  if (e->kind == MS_E_NUMBER) {
    const MsSpan text = ms_names_span(cx->program->names, e->u.sym);
    MsStrBuild clean = ms_strbuild_new();
    for (size_t i = 0; i < text.len; i++) {
      if (text.ptr[i] != '_') ms_strbuild_append_byte(&clean, text.ptr[i]);
    }
    const bool ok = ms_parse_float(ms_strbuild_span(&clean), out) == MS_PARSE_FLOAT_OK;
    ms_strbuild_free(&clean);
    return ok;
  }
  if (e->kind == MS_E_UNARY && (e->op == MS_U_NEG || e->op == MS_U_PLUS)) {
    double v = 0;
    if (!hl_const_float_eval(cx, expr_mod, e->u.bin.left, &v)) return false;
    *out = e->op == MS_U_NEG ? -v : v;
    return true;
  }
  if (e->kind == MS_E_BINARY &&
      (e->op == MS_B_ADD || e->op == MS_B_SUB || e->op == MS_B_MUL || e->op == MS_B_DIV)) {
    double l = 0, r = 0;
    if (!hl_const_float_eval(cx, expr_mod, e->u.bin.left, &l) || !hl_const_float_eval(cx, expr_mod, e->u.bin.right, &r)) {
      return false;
    }
    *out = e->op == MS_B_ADD ? l + r : e->op == MS_B_SUB ? l - r : e->op == MS_B_MUL ? l * r : l / r;
    return true;
  }
  return false;
}

bool hl_literal_expr_supported(Lower *cx, uint32_t expr_mod, const MsExpr *e, MirTy dst_ty) {
  const MirTyData *d = mir_ty_data(cx->module, dst_ty);
  e = hl_resolve_const_expr(cx, &expr_mod, e);
  if (e == NULL) return dst_ty == MIR_VOID || (d != NULL && d->is_opt);
  if (e->kind == MS_E_VOID) return dst_ty == MIR_VOID || dst_ty == MIR_PTR || (d != NULL && d->is_opt);
  if (e->kind == MS_E_NAME && ms_span_is_text(ms_names_span(cx->program->names, e->u.sym), "null")) {
    return d != NULL && d->is_opt;
  }
  if (e->kind == MS_E_CALL && e->u.call.args.len == 0 && d != NULL && d->is_opt && d->elem == MIR_PTR &&
      hl_is_null_ptr_call(cx->program->names, e)) {
    return true;
  }
  if (d != NULL && d->is_opt) return hl_literal_expr_supported(cx, expr_mod, e, d->elem);
  if (e->kind == MS_E_NUMBER) return mir_is_scalar(cx->module, dst_ty);
  if (e->kind == MS_E_UNARY && e->op == MS_U_NEG) {
    if (e->u.bin.left != NULL && e->u.bin.left->kind == MS_E_NUMBER) return mir_is_scalar(cx->module, dst_ty);
    if (hl_ty_is_float(dst_ty)) { double f = 0; return hl_const_float_eval(cx, expr_mod, e, &f); }
    if (hl_ty_is_int_or_bool(cx->module, dst_ty) && dst_ty != MIR_BOOL) {
      int64_t tmp = 0;
      return hl_const_int_eval(cx, expr_mod, e, &tmp);
    }
    return false;
  }
  if (e->kind == MS_E_BINARY) {
    if (hl_ty_is_float(dst_ty)) { double f = 0; return hl_const_float_eval(cx, expr_mod, e, &f); }
    if (hl_ty_is_int_or_bool(cx->module, dst_ty) && dst_ty != MIR_BOOL) {
      int64_t tmp = 0;
      return hl_const_int_eval(cx, expr_mod, e, &tmp);
    }
    return false;
  }
  if (e->kind == MS_E_BOOL) return dst_ty == MIR_BOOL;
  if (e->kind == MS_E_MEMBER && d != NULL && d->kind == MK_ALT && !d->is_opt) {
    return hl_find_unit_case(cx->module, cx->program->names, d->id, e->u.member.name) != MIR_NONE;
  }
  if (e->kind == MS_E_LIST) {
    MirTy elem = MIR_NONE;
    uint32_t alen = 0;
    const bool is_arr = hl_array_info(cx, dst_ty, &alen, &elem) && e->u.list.len == alen;
    if (!is_arr && !mir_ty_is_list(cx->module, dst_ty, &elem)) return false;
    for (uint32_t i = 0; i < e->u.list.len; i++) {
      if (!hl_literal_expr_supported(cx, expr_mod, e->u.list.ptr[i], elem)) return false;
    }
    return true;
  }
  if (e->kind == MS_E_MAP) {
    if (e->u.map.len == 0) return mir_ty_is_map_or_set(cx->module, dst_ty);
    MirTy kty = MIR_NONE, vty = MIR_NONE;
    if (!mir_ty_is_map(cx->module, dst_ty, &kty, &vty)) return false;
    for (uint32_t i = 0; i < e->u.map.len; i++) {
      if (!hl_literal_expr_supported(cx, expr_mod, e->u.map.ptr[i].key, kty) ||
          !hl_literal_expr_supported(cx, expr_mod, e->u.map.ptr[i].value, vty)) {
        return false;
      }
    }
    return true;
  }
  if (e->kind == MS_E_CALL) {
    if (e->u.call.args.len == 0 && dst_ty == MIR_STR && hl_is_caller_default(cx->program->names, e, NULL)) return true;
    const MsCall *call = expr_mod < cx->program->modules.len
                             ? ms_facts_call(&cx->program->modules.ptr[expr_mod].facts, e->id)
                             : NULL;
    if (call != NULL && !call->constructor && call->callee.kind == MS_REF_FUNCTION && call->type_arg_count == 0) {
      const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
      const MsDecl *fdecl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
      if (fdecl != NULL && fdecl->kind == MS_D_FN && !fdecl->u.fn.external && !fdecl->u.fn.deferred &&
          fdecl->u.fn.body.len > 0 && call->arg_count <= 16) {
        const LowerTarget tgt = lower_symbol_target(cx, sym);
        if (tgt.nvariables == 0) {
          const size_t np = ms_ty_param_count(&cx->program->types, call->callee_ty);
          const MsTyParam *ps = ms_ty_params(&cx->program->types, call->callee_ty);
          bool ok_fn = (np == call->arg_count);
          for (uint32_t i = 0; i < call->arg_count && ok_fn; i++) {
            const MirTy pty = lower_type(cx, NULL, ms_ty_unref(&cx->program->types, ps[i].ty));
            if (pty == MIR_NONE) { ok_fn = false; break; }
            if (call->args[i].source == MS_ARG_WRITTEN) {
              const MsExpr *ae = NULL;
              for (uint32_t j = 0; j < e->u.call.args.len; j++) {
                if (e->u.call.args.ptr[j].value->id == call->args[i].node.node) { ae = e->u.call.args.ptr[j].value; break; }
              }
              if (ae == NULL || !hl_literal_expr_supported(cx, expr_mod, ae, pty)) ok_fn = false;
            } else if (call->args[i].source == MS_ARG_DEFAULT || call->args[i].source == MS_ARG_OMITTED) {
              const MsExpr *de = call->args[i].source == MS_ARG_DEFAULT && i < fdecl->u.fn.params.len
                                     ? fdecl->u.fn.params.ptr[i]->def
                                     : NULL;
              if (!hl_literal_expr_supported(cx, call->args[i].node.module, de, pty)) ok_fn = false;
            } else {
              ok_fn = false;
            }
          }
          if (ok_fn) return true;
        }
      }
      return false;
    }
    if (call == NULL || !call->constructor) return false;
    if (e->u.call.args.len == 1 && d != NULL && d->kind == MK_TYPE && cx->module->type_defs.ptr[d->id].bytes &&
        e->u.call.args.ptr[0].value != NULL && e->u.call.args.ptr[0].value->kind == MS_E_LIST) {
      const MsExpr *ls = e->u.call.args.ptr[0].value;
      for (uint32_t i = 0; i < ls->u.list.len; i++) {
        if (!hl_literal_expr_supported(cx, expr_mod, ls->u.list.ptr[i], MIR_UINT8)) return false;
      }
      return true;
    }
    if (e->u.call.args.len == 0 && d != NULL && d->kind == MK_TYPE &&
        (cx->module->type_defs.ptr[d->id].bytes || mir_ty_is_list(cx->module, dst_ty, NULL) ||
         mir_ty_is_map_or_set(cx->module, dst_ty) || hl_is_buf_ty(cx->module, dst_ty) || hl_is_table_ty(cx->module, dst_ty))) {
      return true;
    }
    if (d != NULL && d->kind == MK_TYPE) {
      uint32_t decl_mod = expr_mod;
      const MsDecl *decl = hl_default_struct_decl(cx, dst_ty, &decl_mod);
      if (decl != NULL && e->u.call.args.len <= cx->module->type_defs.ptr[d->id].nfields) {
        const MirTypeDef *td = &cx->module->type_defs.ptr[d->id];
        bool ok_args = true;
        for (uint32_t i = 0; i < td->nfields && ok_args; i++) {
          const MsExpr *fe = NULL;
          for (uint32_t j = 0; j < e->u.call.args.len; j++) {
            const MsName an = e->u.call.args.ptr[j].name;
            if ((an == MS_NAME_EMPTY && j == i) || (an != MS_NAME_EMPTY && an == decl->u.type.fields.ptr[i]->name)) {
              fe = e->u.call.args.ptr[j].value;
              break;
            }
          }
          const uint32_t fmod = fe != NULL ? expr_mod : decl_mod;
          if (!hl_literal_expr_supported(cx, fmod, fe != NULL ? fe : decl->u.type.fields.ptr[i]->def, td->fields[i].ty)) {
            ok_args = false;
          }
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

MirValue hl_emit_value_text(HirLowerCtx *hl, MirValue val, MirTy ty, MsNode ast) {
  if (ty == MIR_STR) return mir_b_clone(hl->b, val, MIR_STR);
  const MsTy raw = ast != 0 ? ms_facts_type(hl->facts, ast) : MS_TY_NONE;
  const MsTy checked = raw != MS_TY_NONE
                           ? ms_ty_subst(&hl->cx->program->types, raw, hl->subst->vars, hl->subst->args, hl->subst->count)
                           : lower_source_type(hl->cx, ty);
  const uint32_t own = checked != MS_TY_NONE ? lower_named_method(hl->cx, checked, MS_HOOK_TO_STRING) : MIR_NONE;
  if (own != MIR_NONE && hl->cx->module->funcs.ptr[own].nparams == 1 && hl->cx->module->funcs.ptr[own].ret == MIR_STR) {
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
  if (e->kind == MS_E_UNARY && e->u.bin.left != NULL && e->u.bin.left->kind == MS_E_NUMBER) {
    return hl_emit_number(hl, e->u.bin.left, dst_ty, true);
  }
  if (e->kind == MS_E_UNARY || e->kind == MS_E_BINARY) {
    if (hl_ty_is_float(dst_ty)) {
      double fval = 0;
      (void)hl_const_float_eval(hl->cx, expr_mod, e, &fval);
      if (dst_ty == MIR_FLOAT32) fval = (double)(float)fval;
      MirImm imm = {.tag = MI_FLOAT};
      __builtin_memcpy(&imm.i, &fval, sizeof fval);
      return mir_b_emit0(hl->b, MOP_Const, imm, dst_ty);
    }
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
    uint32_t alen = 0;
    MirTy elem = MIR_NONE;
    if (hl_array_info(hl->cx, dst_ty, &alen, &elem)) {
      if (d->kind != MK_ARRAY) {
        MirValue svals[16], *vals = alen <= 16 ? svals : ms_alloc(alen * sizeof *vals);
        for (uint32_t i = 0; i < alen; i++) vals[i] = hl_emit_literal_expr(hl, expr_mod, e->u.list.ptr[i], elem);
        const MirValue res = mir_b_emit(hl->b, MOP_TypeNew, vals, alen, mir_imm_type(d->id), dst_ty);
        if (vals != svals) ms_free(vals);
        return res;
      }
      MirLayouts l;
      mir_layouts_init(&l, hl->cx->module);
      const int64_t stride = (int64_t)mir_type_mem(&l, elem).size;
      mir_layouts_free(&l);
      const MirValue slot = mir_b_emit0(hl->b, MOP_Slot, mir_imm_int(stride * (int64_t)alen), dst_ty);
      for (uint32_t i = 0; i < alen; i++) {
        MirValue v = hl_emit_literal_expr(hl, expr_mod, e->u.list.ptr[i], elem);
        if (elem == MIR_STR) v = mir_b_clone(hl->b, v, MIR_STR);
        const MirValue ep = mir_b_emit2(hl->b, MOP_PtrAdd, slot, mir_b_iconst(hl->b, (int64_t)i * stride), mir_imm_none(), MIR_PTR);
        mir_b_store_or_put(hl->b, ep, v, mir_needs_drop(hl->cx->module, elem));
      }
      return slot;
    }
    if (e->u.list.len == 0) return hl_emit_empty_seq(hl, dst_ty);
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
  if (e->kind == MS_E_MAP) {
    const MirValue empty = hl_emit_empty_map(hl, dst_ty);
    if (e->u.map.len == 0) return empty;
    const MsTy src = lower_source_type(hl->cx, dst_ty);
    MsName add = MS_NAME_EMPTY;
    (void)ms_names_find(hl->cx->program->names, ms_span_of_text("add"), &add);
    const uint32_t add_fn = lower_operation_method(hl->cx, src, add, NULL, 0, MS_TY_NONE, false);
    const MirFunc *af = &hl->cx->module->funcs.ptr[add_fn];
    const MirValue slot = mir_b_slot(hl->b, dst_ty);
    mir_b_store(hl->b, slot, empty);
    for (uint32_t i = 0; i < e->u.map.len; i++) {
      MirValue k = hl_emit_literal_expr(hl, expr_mod, e->u.map.ptr[i].key, af->params[1].ty);
      if (af->params[1].ty == MIR_STR) k = mir_b_clone(hl->b, k, MIR_STR);
      MirValue v = hl_emit_literal_expr(hl, expr_mod, e->u.map.ptr[i].value, af->params[2].ty);
      if (af->params[2].ty == MIR_STR) v = mir_b_clone(hl->b, v, MIR_STR);
      const MirValue a[3] = {slot, k, v};
      (void)mir_b_call(hl->b, add_fn, a, 3);
      hl_emit_unwind_check(hl);
    }
    return mir_b_take(hl->b, slot, dst_ty);
  }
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
    }
    const MsCall *call = expr_mod < hl->cx->program->modules.len
                             ? ms_facts_call(&hl->cx->program->modules.ptr[expr_mod].facts, e->id)
                             : NULL;
    if (call != NULL && !call->constructor && call->callee.kind == MS_REF_FUNCTION && call->type_arg_count == 0) {
      const MsSymbolId sym = fn_symbol_at(hl->cx, call->callee.decl);
      const MsDecl *fdecl = hl->cx->program->symbols.ptr[sym].decl;
      const LowerTarget tgt = lower_symbol_target(hl->cx, sym);
      const uint32_t callee = lower_instance(hl->cx, &tgt, NULL, 0, NULL);
      const MirFunc *cf = &hl->cx->module->funcs.ptr[callee];
      MirValue fargs[16];
      for (uint32_t i = 0; i < call->arg_count; i++) {
        const MirTy pty = cf->params[i].ty;
        const bool is_ref = mir_ty_data(hl->cx->module, pty)->kind == MK_REF;
        const MirTy ety = is_ref ? mir_ty_data(hl->cx->module, pty)->elem : pty;
        const MsExpr *ae = NULL;
        uint32_t amod = expr_mod;
        if (call->args[i].source == MS_ARG_WRITTEN) {
          for (uint32_t j = 0; j < e->u.call.args.len; j++) {
            if (e->u.call.args.ptr[j].value->id == call->args[i].node.node) { ae = e->u.call.args.ptr[j].value; break; }
          }
        } else {
          amod = call->args[i].node.module;
          if (call->args[i].source == MS_ARG_DEFAULT && i < fdecl->u.fn.params.len) ae = fdecl->u.fn.params.ptr[i]->def;
        }
        MirValue av = hl_emit_literal_expr(hl, amod, ae, ety);
        if (ety == MIR_STR && cf->params[i].mode == MM_MOVE) av = mir_b_clone(hl->b, av, MIR_STR);
        if (is_ref) av = hl_coerce_ref(hl, av, pty, false);
        fargs[i] = av;
      }
      const MirValue res = mir_b_call(hl->b, callee, fargs, call->arg_count);
      hl_emit_unwind_check(hl);
      return res;
    }
    if (e->u.call.args.len == 1 && d != NULL && d->kind == MK_TYPE && hl->cx->module->type_defs.ptr[d->id].bytes &&
        e->u.call.args.ptr[0].value != NULL && e->u.call.args.ptr[0].value->kind == MS_E_LIST) {
      const MsExpr *ls = e->u.call.args.ptr[0].value;
      if (ls->u.list.len == 0) return hl_emit_empty_seq(hl, dst_ty);
      const uint32_t lid = d->id;
      const MirTy buf_ty = hl->cx->module->type_defs.ptr[lid].fields[0].ty;
      const uint32_t bid = mir_ty_data(hl->cx->module, buf_ty)->id;
      const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bid];
      const MirValue bytes = mir_b_iconst(hl->b, (int64_t)ls->u.list.len);
      static const MirParam ap[] = {{MIR_INT, (uint8_t)MM_BORROW}};
      const MirValue raw = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_alloc", ap, 1, MIR_PTR, false), &bytes, 1);
      for (uint32_t i = 0; i < ls->u.list.len; i++) {
        const MirValue v = hl_emit_literal_expr(hl, expr_mod, ls->u.list.ptr[i], MIR_UINT8);
        const MirValue ep = i == 0 ? raw : mir_b_emit2(hl->b, MOP_PtrAdd, raw, mir_b_iconst(hl->b, (int64_t)i), mir_imm_none(), MIR_PTR);
        mir_b_store(hl->b, ep, v);
      }
      const MirValue n = mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)ls->u.list.len), bdef->fields[1].ty);
      const MirValue bf[3] = {mir_b_opt_some(hl->b, raw, bdef->fields[0].ty), n, n};
      const MirValue buf = mir_b_emit(hl->b, MOP_TypeNew, bf, 3, mir_imm_type(bid), buf_ty);
      return mir_b_emit(hl->b, MOP_TypeNew, &buf, 1, mir_imm_type(lid), dst_ty);
    }
    if (e->u.call.args.len == 0) {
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
        const MsExpr *fe = NULL;
        for (uint32_t j = 0; j < e->u.call.args.len; j++) {
          const MsName an = e->u.call.args.ptr[j].name;
          if ((an == MS_NAME_EMPTY && j == i) || (an != MS_NAME_EMPTY && an == decl->u.type.fields.ptr[i]->name)) {
            fe = e->u.call.args.ptr[j].value;
            break;
          }
        }
        fv[i] = hl_emit_literal_expr(hl, fe != NULL ? expr_mod : decl_mod,
                                     fe != NULL ? fe : decl->u.type.fields.ptr[i]->def, td->fields[i].ty);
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
  if (d == NULL || d->kind != MK_FN || d->nargs != child->nparams) return false;
  for (uint32_t i = 0; i < d->nargs; i++) {
    const MirTy pmty = hl_local_mty(cx, subst, &child->locals.ptr[i], recv_mty);
    if (mir_param_is_var(d->owned, i)) {
      if (pmty == MIR_NONE || pmty == MIR_VOID) return false;
      continue;
    }
    const MirTyData *ad = d->args[i] != MIR_NONE ? mir_ty_data(cx->module, d->args[i]) : NULL;
    const bool has_def = (child->locals.ptr[i].flags & HIR_LF_DEFAULTED) != 0;
    const bool lifted_opt = ad != NULL && ad->is_opt && ad->elem == pmty &&
                            (has_def || (pmty != MIR_NONE && mir_ty_data(cx->module, pmty)->is_opt));
    if (pmty != d->args[i] && !lifted_opt) return false;
  }
  const MsFacts *cfacts = &cx->program->modules.ptr[child->module].facts;
  const bool escapes = ms_facts_use(&cx->program->modules.ptr[parent->module].facts, child->node) == MS_USE_MOVE;
  for (size_t k = 0; k < child->captures.len; k++) {
    const HirCapture cap = child->captures.ptr[k];
    if (cap.outer_local >= parent->locals.len || cap.inner_local >= child->locals.len) return false;
    const bool is_var_cap = (parent->locals.ptr[cap.outer_local].flags & HIR_LF_VAR) != 0 && !cap.moves;
    const MsTy raw_cap = parent->locals.ptr[cap.outer_local].ty;
    const MsTy cap_ct = raw_cap != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw_cap, subst->vars, subst->args, subst->count) : MS_TY_NONE;
    if (escapes && !cap.moves && cap_ct != MS_TY_NONE && ms_check_holds_resource(cx->program, cap_ct)) return false;
    const MirTy oty = hl_local_mty(cx, subst, &parent->locals.ptr[cap.outer_local], recv_mty);
    const MirTy ity = hl_local_mty(cx, subst, &child->locals.ptr[cap.inner_local], recv_mty);
    const MirTyData *od = oty != MIR_NONE ? mir_ty_data(cx->module, oty) : NULL;
    if (oty == MIR_NONE || oty == MIR_VOID || (oty != ity && !(od != NULL && od->kind == MK_REF && od->elem == ity))) return false;
    if (is_var_cap || (escapes && cap.moves)) continue;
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
  MirFunc fake_stub = {.nparams = d->nargs + 1u, .ret = d->elem, .ret_borrowed = d->ret_borrowed};
  return hir_func_ineligible(cx, NULL, &fake_stub, subst, child, recv_mty) == NULL;
}

static bool hl_one_conv_supported(Lower *cx, const LowerSubst *subst, const MsConversion *c) {
  if (c->kind == MS_CONV_UINT_INDEX) return true;
  if (c->kind == MS_CONV_OPTIONAL_WRAP) {
    const MsTy payload = ms_ty_arg_count(&cx->program->types, c->to) > 0 ? ms_ty_args(&cx->program->types, c->to)[0] : MS_TY_NONE;
    const MirTy to = lower_type(cx, subst, c->to);
    const MirTy from = lower_type(cx, subst, c->from);
    const MirTy pty = payload != MS_TY_NONE ? lower_type(cx, subst, payload) : MIR_NONE;
    if (to == MIR_NONE || from == MIR_NONE || pty == MIR_NONE) return false;
    if (pty == from) return true;
    const MirTyData *pd = mir_ty_data(cx->module, pty);
    return pd != NULL && pd->kind == MK_IFACE && lower_vtable(cx, subst, c->from, payload) != MIR_NONE;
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
  if (c->kind == MS_CONV_FUNCTION_VALUE) {
    return hl_adapt_fn_supported(cx, lower_type(cx, subst, c->from), lower_type(cx, subst, c->to));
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
    if (c->kind != MS_CONV_DEREF && !(c->kind == MS_CONV_OPTIONAL_WRAP && mir_b_ty(hl->b, val) == MIR_PTR)) {
      const MirTy from = lower_type(hl->cx, hl->subst, c->from);
      if (from != MIR_NONE) val = hl_coerce_ref(hl, val, from, want_owned);
    }
    if (c->kind == MS_CONV_UINT_INDEX) {
      val = mir_b_emit1(hl->b, MOP_Conv, val, mir_imm_none(), MIR_INT);
    } else if (c->kind == MS_CONV_OPTIONAL_WRAP) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      const MirTy elem = mir_ty_data(hl->cx->module, to)->elem;
      if (mir_b_ty(hl->b, val) != to && !(mir_b_ty(hl->b, val) == MIR_PTR && elem != MIR_PTR)) {
        if (mir_b_ty(hl->b, val) != elem && mir_ty_data(hl->cx->module, elem)->kind == MK_IFACE) {
          const MsTy payload = ms_ty_args(&hl->cx->program->types, c->to)[0];
          const uint32_t vt = lower_vtable(hl->cx, hl->subst, c->from, payload);
          const MirOp op = (!want_owned && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, val))) ? MOP_IfaceBorrow : MOP_IfaceNew;
          val = mir_b_emit1(hl->b, op, val, (MirImm){.tag = MI_VTABLE, .a = vt}, elem);
        }
        val = want_owned ? mir_b_opt_some(hl->b, val, to) : mir_b_opt_view(hl->b, val, to);
      }
    } else if (c->kind == MS_CONV_NARROW) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      const MirTy vty = mir_b_ty(hl->b, val);
      if (vty != to && vty != MIR_PTR && mir_ty_data(hl->cx->module, vty)->is_opt) {
        val = want_owned ? mir_b_opt_unbox(hl->b, val, to) : mir_b_opt_get(hl->b, val, to);
      }
    } else if (c->kind == MS_CONV_DEREF) {
      const MsConversion *rc = ms_facts_conversion_of(hl->facts, node, MS_CONV_REF);
      const MirTy rto = rc != NULL ? lower_type(hl->cx, hl->subst, rc->to) : MIR_NONE;
      if (rto != MIR_NONE && mir_ty_data(hl->cx->module, rto)->kind == MK_REF &&
          ms_facts_conversion_of(hl->facts, node, MS_CONV_SHARED_BORROW) == NULL) {
        continue;
      }
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      if (mir_ty_data(hl->cx->module, mir_b_ty(hl->b, val))->kind == MK_REF) {
        val = mir_b_load(hl->b, val, to);
        if (want_owned && mir_needs_drop(hl->cx->module, to)) val = mir_b_clone(hl->b, val, to);
      }
    } else if (c->kind == MS_CONV_SHARED_BORROW) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      const MirTyData *sd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, val));
      if (sd != NULL && sd->kind == MK_TYPE) {
        const MirTy cell_ty = hl->cx->module->type_defs.ptr[sd->id].fields[0].ty;
        MirValue cell = mir_b_type_get(hl->b, val, sd->id, 0, cell_ty);
        if (mir_ty_data(hl->cx->module, cell_ty)->is_opt) cell = mir_b_opt_get(hl->b, cell, MIR_PTR);
        const MsConversion *rc = ms_facts_conversion_of(hl->facts, node, MS_CONV_REF);
        const MirTy rto = rc != NULL ? lower_type(hl->cx, hl->subst, rc->to) : MIR_NONE;
        if (rto != MIR_NONE && mir_ty_data(hl->cx->module, rto)->kind == MK_REF) {
          val = mir_b_emit1(hl->b, MOP_Conv, cell, mir_imm_none(), rto);
        } else {
          val = mir_b_load(hl->b, cell, to);
          if (want_owned && mir_needs_drop(hl->cx->module, to)) val = mir_b_clone(hl->b, val, to);
        }
      }
    } else if (c->kind == MS_CONV_INTERFACE_VIEW) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      if (mir_b_ty(hl->b, val) != to) {
        const uint32_t vt = lower_vtable(hl->cx, hl->subst, c->from, c->to);
        const MirImm imm = {.tag = MI_VTABLE, .a = vt};
        const MirOp op = (!want_owned && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, val))) ? MOP_IfaceBorrow
                                                                                               : MOP_IfaceNew;
        val = mir_b_emit1(hl->b, op, val, imm, to);
      }
    } else if (c->kind == MS_CONV_FUNCTION_VALUE) {
      const MirTy to = lower_type(hl->cx, hl->subst, c->to);
      if (mir_b_ty(hl->b, val) != to) val = hl_emit_adapt_fn(hl, val, to);
    }
  }
  return val;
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
  mir_b_cond(hl->b, mir_b_opt_is_some(hl->b, pv), some_bb, hl->mblocks[t->alt]);
  mir_reachable[t->alt] = 1;
  mir_b_seal_block(hl->b, some_bb);
  mir_b_switch_to(hl->b, some_bb);
  const bool moves = hl->stub->params[root + hl->poff].mode == MM_MOVE;
  const MirValue unwrapped = moves ? mir_b_opt_unbox(hl->b, pv, lty) : mir_b_opt_get(hl->b, pv, lty);
  if (hl->slots[root] != MIR_NONE) {
    if (moves && mir_needs_drop(hl->cx->module, lty)) mir_b_put(hl->b, hl->slots[root], unwrapped);
    else mir_b_store(hl->b, hl->slots[root], unwrapped);
  } else {
    mir_b_def_var(hl->b, hl->vars[root], unwrapped);
  }
  mir_b_jmp(hl->b, hl->mblocks[t->target]);
  mir_reachable[t->target] = 1;
}

void hl_emit_default_drops(HirLowerCtx *hl, const MirValue *def_drop_flags) {
  if (def_drop_flags == NULL) return;
  for (uint32_t i = 0; i < hl->hfn->nparams; i++) {
    if (def_drop_flags[i] == MIR_NONE) continue;
    const MirValue flag = mir_b_load(hl->b, def_drop_flags[i], MIR_BOOL);
    const MirBlock drop_bb = mir_b_new_block(hl->b), done_bb = mir_b_new_block(hl->b);
    mir_b_cond(hl->b, flag, drop_bb, done_bb);
    mir_b_seal_block(hl->b, drop_bb);
    mir_b_switch_to(hl->b, drop_bb);
    const MirValue v = hl->slots[i] != MIR_NONE ? mir_b_load(hl->b, hl->slots[i], hl->local_tys[i])
                                                : mir_b_use_var(hl->b, hl->vars[i]);
    mir_b_drop(hl->b, v);
    mir_b_jmp(hl->b, done_bb);
    mir_b_seal_block(hl->b, done_bb);
    mir_b_switch_to(hl->b, done_bb);
  }
}

