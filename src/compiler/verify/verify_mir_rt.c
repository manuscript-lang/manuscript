/* compiler/verify/verify_mir_rt.c: symbolic SMT models for the small C runtime primitive surface
 * (`MOP_CallRt`: ordered Map, ordered Set, String, value_text/equals, unwinding/panic). */
#include "compiler/verify/verify_smt.h"

static SVal deref_val(SmtCtx *c, SVal v) {
  if (v.valid && v.ty == MIR_PTR && v.ptr_slot != UINT32_MAX) {
    return smt_slot_load(c, v);
  }
  return v;
}

static MsSpan val_to_str_expr(SmtCtx *c, SVal v) {
  v = deref_val(c, v);
  if (!v.valid) return (MsSpan){0};
  const MirTyData *td = mir_ty_data(c->mod, mir_ty_unscoped(v.ty));
  if (td->kind == MK_STR) return v.expr;
  if (td->kind == MK_BOOL) {
    return smt_fmt(c->vctx->arena, "(ite %.*s \"true\" \"false\")", (int)v.expr.len, (const char *)v.expr.ptr);
  }
  if (mir_ty_is_int((MirTyKind)td->kind)) {
    return smt_fmt(c->vctx->arena, "(ite (< %.*s 0) (str.++ \"-\" (str.from_int (- %.*s))) (str.from_int %.*s))",
                   (int)v.expr.len, (const char *)v.expr.ptr,
                   (int)v.expr.len, (const char *)v.expr.ptr,
                   (int)v.expr.len, (const char *)v.expr.ptr);
  }
  return (MsSpan){0};
}

static SVal eval_map_rt(SmtCtx *c, MsSpan name, const SVal *args, uint32_t nargs,
                        MirTy ret_ty, MsSpan path_cond, bool *handled) {
  *handled = true;
  if (ms_span_is_text(name, "msrt_map_new")) {
    return smt_map_empty(c, ret_ty);
  }
  if (ms_span_is_text(name, "msrt_map_add") && nargs >= 5) {
    SVal m = deref_val(c, args[0]);
    SVal k = deref_val(c, args[3]);
    SVal v = deref_val(c, args[4]);
    SVal nm = smt_map_set(c, m, k, v);
    if (!nm.valid) { c->unsupported = true; return sval_invalid(); }
    if (args[0].ty == MIR_PTR) smt_slot_store(c, args[0], nm, path_cond);
    return sval_void();
  }
  if (ms_span_is_text(name, "msrt_map_remove") && nargs >= 4) {
    SVal m = deref_val(c, args[0]);
    SVal k = deref_val(c, args[3]);
    SVal had = smt_map_contains(c, m, k);
    SVal nm = smt_map_remove(c, m, k);
    if (!nm.valid) { c->unsupported = true; return sval_invalid(); }
    if (args[0].ty == MIR_PTR) smt_slot_store(c, args[0], nm, path_cond);
    return mir_ty_unscoped(ret_ty) == MIR_BOOL ? had : sval_void();
  }
  if (ms_span_is_text(name, "msrt_map_contains") && nargs >= 4) {
    return smt_map_contains(c, deref_val(c, args[0]), deref_val(c, args[3]));
  }
  if (ms_span_is_text(name, "msrt_map_get") && nargs >= 4) {
    SVal m = deref_val(c, args[0]);
    SVal k = deref_val(c, args[3]);
    MirTy kt = 0, vt = 0;
    if (!mir_ty_is_map(c->mod, m.ty, &kt, &vt)) { c->unsupported = true; return sval_invalid(); }
    SVal got = smt_map_get(c, m, k, mir_ty_unscoped(ret_ty) == MIR_BOOL ? MIR_VOID : ret_ty);
    if (!got.valid) { c->unsupported = true; return sval_invalid(); }
    if (nargs >= 5 && args[4].ty == MIR_PTR) {
      smt_slot_store(c, args[4], got.fields[0], smt_and(c, path_cond, got.present));
      return sval_bool(got.present);
    }
    return got;
  }
  if (ms_span_is_text(name, "msrt_map_length") && nargs >= 1) {
    return smt_map_length(c, deref_val(c, args[0]));
  }
  if (ms_span_is_text(name, "msrt_map_keys") && nargs >= 1) {
    return smt_map_keys(c, deref_val(c, args[0]), ret_ty);
  }
  if (ms_span_is_text(name, "msrt_map_values") && nargs >= 1) {
    return smt_map_values(c, deref_val(c, args[0]), ret_ty);
  }
  if (ms_span_is_text(name, "msrt_map_clear") && nargs >= 1) {
    SVal m = deref_val(c, args[0]);
    SVal em = smt_map_empty(c, m.ty);
    if (args[0].ty == MIR_PTR) smt_slot_store(c, args[0], em, path_cond);
    return sval_void();
  }
  *handled = false;
  return sval_invalid();
}

static SVal eval_set_rt(SmtCtx *c, MsSpan name, const SVal *args, uint32_t nargs,
                        MirTy ret_ty, MsSpan path_cond, bool *handled) {
  *handled = true;
  if (ms_span_is_text(name, "msrt_set_new")) {
    return smt_set_empty(c, ret_ty);
  }
  if (ms_span_is_text(name, "msrt_set_add") && nargs >= 3) {
    SVal s = deref_val(c, args[0]);
    SVal el = deref_val(c, args[2]);
    SVal ns = smt_set_add(c, s, el);
    if (!ns.valid) { c->unsupported = true; return sval_invalid(); }
    if (args[0].ty == MIR_PTR) smt_slot_store(c, args[0], ns, path_cond);
    return sval_void();
  }
  if (ms_span_is_text(name, "msrt_set_remove") && nargs >= 3) {
    SVal s = deref_val(c, args[0]);
    SVal el = deref_val(c, args[2]);
    SVal had = smt_set_contains(c, s, el);
    SVal ns = smt_set_remove(c, s, el);
    if (!ns.valid) { c->unsupported = true; return sval_invalid(); }
    if (args[0].ty == MIR_PTR) smt_slot_store(c, args[0], ns, path_cond);
    return mir_ty_unscoped(ret_ty) == MIR_BOOL ? had : sval_void();
  }
  if (ms_span_is_text(name, "msrt_set_contains") && nargs >= 3) {
    return smt_set_contains(c, deref_val(c, args[0]), deref_val(c, args[2]));
  }
  if (ms_span_is_text(name, "msrt_set_length") && nargs >= 1) {
    return smt_set_length(c, deref_val(c, args[0]));
  }
  if ((ms_span_is_text(name, "msrt_set_values") || ms_span_is_text(name, "msrt_set_to_list")) && nargs >= 1) {
    return smt_set_values(c, deref_val(c, args[0]), ret_ty);
  }
  if (ms_span_is_text(name, "msrt_set_clear") && nargs >= 1) {
    SVal s = deref_val(c, args[0]);
    SVal es = smt_set_empty(c, s.ty);
    if (args[0].ty == MIR_PTR) smt_slot_store(c, args[0], es, path_cond);
    return sval_void();
  }
  *handled = false;
  return sval_invalid();
}

static SVal eval_str_rt(SmtCtx *c, MsSpan name, const SVal *args, uint32_t nargs, bool *handled) {
  *handled = true;
  if (ms_span_is_text(name, "msrt_string_concat") && nargs == 2) {
    MsSpan a = val_to_str_expr(c, args[0]);
    MsSpan b = val_to_str_expr(c, args[1]);
    if (a.len == 0 || b.len == 0) { c->unsupported = true; return sval_invalid(); }
    return sval_str(smt_share_span(c, "String", smt_fmt(c->vctx->arena, "(str.++ %.*s %.*s)",
                                                        (int)a.len, (const char *)a.ptr,
                                                        (int)b.len, (const char *)b.ptr)));
  }
  if (ms_span_is_text(name, "msrt_string_join")) {
    MsSpan acc = ms_span_of_text("\"\"");
    for (uint32_t i = 0; i < nargs; i++) {
      MsSpan part = val_to_str_expr(c, args[i]);
      if (part.len == 0) { c->unsupported = true; return sval_invalid(); }
      acc = i == 0 ? part
                   : smt_share_span(c, "String", smt_fmt(c->vctx->arena, "(str.++ %.*s %.*s)",
                                                         (int)acc.len, (const char *)acc.ptr,
                                                         (int)part.len, (const char *)part.ptr));
    }
    return sval_str(acc);
  }
  if (ms_span_is_text(name, "msrt_string_eq") && nargs == 2) {
    SVal a = deref_val(c, args[0]), b = deref_val(c, args[1]);
    return sval_bool(smt_fmt(c->vctx->arena, "(= %.*s %.*s)",
                             (int)a.expr.len, (const char *)a.expr.ptr,
                             (int)b.expr.len, (const char *)b.expr.ptr));
  }
  if (ms_span_is_text(name, "msrt_string_compare") && nargs == 2) {
    SVal a = deref_val(c, args[0]), b = deref_val(c, args[1]);
    return sval_int(MIR_INT, smt_fmt(c->vctx->arena, "(ite (= %.*s %.*s) 0 (ite (str.< %.*s %.*s) (- 1) 1))",
                                     (int)a.expr.len, (const char *)a.expr.ptr, (int)b.expr.len, (const char *)b.expr.ptr,
                                     (int)a.expr.len, (const char *)a.expr.ptr, (int)b.expr.len, (const char *)b.expr.ptr));
  }
  if (ms_span_is_text(name, "msrt_string_contains") && nargs == 2) {
    SVal a = deref_val(c, args[0]), b = deref_val(c, args[1]);
    return sval_bool(smt_fmt(c->vctx->arena, "(str.contains %.*s %.*s)",
                             (int)a.expr.len, (const char *)a.expr.ptr,
                             (int)b.expr.len, (const char *)b.expr.ptr));
  }
  if (ms_span_is_text(name, "msrt_string_starts_with") && nargs == 2) {
    SVal a = deref_val(c, args[0]), b = deref_val(c, args[1]);
    return sval_bool(smt_fmt(c->vctx->arena, "(str.prefixof %.*s %.*s)",
                             (int)b.expr.len, (const char *)b.expr.ptr,
                             (int)a.expr.len, (const char *)a.expr.ptr));
  }
  if (ms_span_is_text(name, "msrt_string_ends_with") && nargs == 2) {
    SVal a = deref_val(c, args[0]), b = deref_val(c, args[1]);
    return sval_bool(smt_fmt(c->vctx->arena, "(str.suffixof %.*s %.*s)",
                             (int)b.expr.len, (const char *)b.expr.ptr,
                             (int)a.expr.len, (const char *)a.expr.ptr));
  }
  if (ms_span_is_text(name, "msrt_string_slice") && nargs == 3) {
    SVal s = deref_val(c, args[0]), lo = deref_val(c, args[1]), hi = deref_val(c, args[2]);
    return sval_str(smt_fmt(c->vctx->arena, "(str.substr %.*s %.*s (- %.*s %.*s))",
                            (int)s.expr.len, (const char *)s.expr.ptr,
                            (int)lo.expr.len, (const char *)lo.expr.ptr,
                            (int)hi.expr.len, (const char *)hi.expr.ptr,
                            (int)lo.expr.len, (const char *)lo.expr.ptr));
  }
  if ((ms_span_is_text(name, "msrt_string_length") || ms_span_is_text(name, "msrt_string_len")) && nargs == 1) {
    SVal s = deref_val(c, args[0]);
    return sval_int(MIR_INT, smt_fmt(c->vctx->arena, "(str.len %.*s)", (int)s.expr.len, (const char *)s.expr.ptr));
  }
  if ((ms_span_is_text(name, "msrt_int_to_string") || ms_span_is_text(name, "msrt_uint_to_string") ||
       ms_span_is_text(name, "msrt_bool_to_string")) && nargs == 1) {
    MsSpan se = val_to_str_expr(c, args[0]);
    if (se.len == 0) { c->unsupported = true; return sval_invalid(); }
    return sval_str(se);
  }
  *handled = false;
  return sval_invalid();
}

SVal mir_eval_call_rt(SmtCtx *c, MsSpan rt_name, const SVal *args, uint32_t nargs,
                      MirTy ret_ty, MsSpan path_cond, MsPos pos) {
  if (ms_span_is_text(rt_name, "msrt_unwinding")) {
    return sval_bool(ms_span_of_text("false"));
  }
  if (ms_span_is_text(rt_name, "msrt_unwinding_pause") ||
      ms_span_is_text(rt_name, "msrt_unwinding_resume")) {
    return sval_void();
  }
  if (ms_span_is_text(rt_name, "msrt_panic")) {
    smt_emit_vc(c, c->cur_module, pos, ms_span_of_text("panic reachable"), smt_not(c, path_cond), false);
    return sval_void();
  }
  if (ms_span_is_text(rt_name, "msstd_value_text") && nargs >= 2) {
    MsSpan se = val_to_str_expr(c, args[1]);
    if (se.len == 0) { c->unsupported = true; return sval_invalid(); }
    return sval_str(se);
  }
  if (ms_span_is_text(rt_name, "msstd_value_equals") && nargs >= 3) {
    return sval_bool(sval_eq(c, deref_val(c, args[1]), deref_val(c, args[2])));
  }
  bool handled = false;
  SVal r = eval_map_rt(c, rt_name, args, nargs, ret_ty, path_cond, &handled);
  if (handled) return r;
  r = eval_set_rt(c, rt_name, args, nargs, ret_ty, path_cond, &handled);
  if (handled) return r;
  r = eval_str_rt(c, rt_name, args, nargs, &handled);
  if (handled) return r;
  c->unsupported = true;
  return sval_invalid();
}
