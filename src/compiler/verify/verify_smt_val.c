/* compiler/verify/verify_smt_val.c: SMT-LIB2 sorts, symbolic value constructors, ITE/equality, literal parsers,
 * and VC emission helpers. */
#include "compiler/verify/verify_smt.h"

#include "base/message.h"

MsSpan smt_lit(const char *s) {
  return ms_span_of_text(s);
}

static MsSpan smt_share_span(SmtEnv *e, MsSpan sort, MsSpan expr) {
  if (expr.len <= 32 || sort.len == 0) return expr;
  const MsSpan sym = ms_message_format(e->ctx->arena, "v_%u", e->sym_id++);
  ms_strbuild_printf(&e->script, "(declare-const %.*s %.*s)\n(assert (= %.*s %.*s))\n", (int)sym.len, sym.ptr,
                     (int)sort.len, sort.ptr, (int)sym.len, sym.ptr, (int)expr.len, expr.ptr);
  return sym;
}

MsSpan smt_and(SmtEnv *e, MsSpan a, MsSpan b) {
  if (ms_span_is_text(a, "true")) return b;
  if (ms_span_is_text(b, "true")) return a;
  if (ms_span_is_text(a, "false") || ms_span_is_text(b, "false")) return smt_lit("false");
  return smt_share_span(e, smt_lit("Bool"), ms_message_format(e->ctx->arena, "(and %S %S)", a, b));
}

MsSpan smt_or(SmtEnv *e, MsSpan a, MsSpan b) {
  if (ms_span_is_text(a, "false")) return b;
  if (ms_span_is_text(b, "false")) return a;
  if (ms_span_is_text(a, "true") || ms_span_is_text(b, "true")) return smt_lit("true");
  return smt_share_span(e, smt_lit("Bool"), ms_message_format(e->ctx->arena, "(or %S %S)", a, b));
}

MsSpan smt_not(SmtEnv *e, MsSpan a) {
  if (ms_span_is_text(a, "true")) return smt_lit("false");
  if (ms_span_is_text(a, "false")) return smt_lit("true");
  return ms_message_format(e->ctx->arena, "(not %S)", a);
}

MsSpan smt_active(SmtEnv *e) {
  MsSpan a = smt_and(e, e->pc, smt_not(e, e->returned));
  if (e->broke.len > 0 && !ms_span_is_text(e->broke, "false")) {
    a = smt_and(e, a, smt_not(e, e->broke));
  }
  if (e->cont.len > 0 && !ms_span_is_text(e->cont, "false")) {
    a = smt_and(e, a, smt_not(e, e->cont));
  }
  return a;
}

MsSpan smt_fresh_sym(SmtEnv *e, const char *sort, MsSpan label, MsTy ty, bool track) {
  const MsSpan sym = ms_message_format(e->ctx->arena, "v_%u", e->sym_id++);
  ms_strbuild_printf(&e->script, "(declare-const %.*s %s)\n", (int)sym.len, sym.ptr, sort);
  if (track && label.len > 0) {
    model_list_push(&e->models, (MsVerifyModelVar){.label = label, .smt_sym = sym, .ty = ty});
  }
  return sym;
}

MsSpan smt_fresh_sym_span(SmtEnv *e, MsSpan sort, MsSpan label, MsTy ty, bool track) {
  const MsSpan sym = ms_message_format(e->ctx->arena, "v_%u", e->sym_id++);
  ms_strbuild_printf(&e->script, "(declare-const %.*s %.*s)\n", (int)sym.len, sym.ptr, (int)sort.len, sort.ptr);
  if (track && label.len > 0) {
    model_list_push(&e->models, (MsVerifyModelVar){.label = label, .smt_sym = sym, .ty = ty});
  }
  return sym;
}

bool smt_int_bounds(MsBuiltin b, const char **lo, const char **hi) {
  switch (b) {
  case MS_BUILTIN_Int8: *lo = "(- 128)"; *hi = "127"; return true;
  case MS_BUILTIN_Int16: *lo = "(- 32768)"; *hi = "32767"; return true;
  case MS_BUILTIN_Int32: *lo = "(- 2147483648)"; *hi = "2147483647"; return true;
  case MS_BUILTIN_Int:
  case MS_BUILTIN_Int64: *lo = "(- 9223372036854775808)"; *hi = "9223372036854775807"; return true;
  case MS_BUILTIN_UInt8: *lo = "0"; *hi = "255"; return true;
  case MS_BUILTIN_UInt16: *lo = "0"; *hi = "65535"; return true;
  case MS_BUILTIN_UInt32: *lo = "0"; *hi = "4294967295"; return true;
  case MS_BUILTIN_UInt64: *lo = "0"; *hi = "18446744073709551615"; return true;
  default: return false;
  }
}

bool smt_is_float_ty(const MsCheckProgram *p, MsTy ty) {
  if (ty == MS_TY_NONE) return false;
  const MsBuiltin b = (MsBuiltin)ms_ty_row(&p->types, ty)->builtin;
  return b == MS_BUILTIN_Float || b == MS_BUILTIN_Float64 || b == MS_BUILTIN_Float32;
}

MsSpan smt_sort_of(SmtEnv *e, MsTy ty) {
  if (ty == MS_TY_NONE) return (MsSpan){0};
  const MsTyTable *t = &e->ctx->program->types;
  const MsTyRow *row = ms_ty_row(t, ty);
  if (ms_builtin_is_int((MsBuiltin)row->builtin) || row->builtin == MS_BUILTIN_Void ||
      row->kind == MS_TY_ALTERNATIVE) {
    return smt_lit("Int");
  }
  if (row->builtin == MS_BUILTIN_Bool) return smt_lit("Bool");
  if (row->builtin == MS_BUILTIN_String) return smt_lit("String");
  if (row->builtin == MS_BUILTIN_Float || row->builtin == MS_BUILTIN_Float64) return smt_lit("Float64");
  if (row->builtin == MS_BUILTIN_Float32) return smt_lit("Float32");
  if (row->builtin == MS_BUILTIN_List && row->arg_count == 1) {
    const MsSpan es = smt_sort_of(e, ms_ty_args(t, ty)[0]);
    if (es.len > 0) return ms_message_format(e->ctx->arena, "(Seq %S)", es);
  }
  return (MsSpan){0};
}

MsSpan smt_escape_string(SmtEnv *e, MsSpan text) {
  MsStrBuild b = ms_strbuild_new();
  ms_strbuild_append_byte(&b, '"');
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t c = text.ptr[i];
    if (c == '"') {
      ms_strbuild_append_text(&b, "\"\"");
    } else if (c >= 32 && c <= 126) {
      ms_strbuild_append_byte(&b, c);
    } else {
      ms_strbuild_printf(&b, "\\u{%02x}", (unsigned)c);
    }
  }
  ms_strbuild_append_byte(&b, '"');
  const MsSpan out = ms_arena_copy(e->ctx->arena, ms_strbuild_span(&b));
  ms_strbuild_free(&b);
  return out;
}

MsSpan smt_trunc_div(SmtEnv *e, MsSpan a, MsSpan b) {
  return ms_message_format(
      e->ctx->arena,
      "(ite (>= %S 0) (ite (>= %S 0) (div %S %S) (- (div (- %S) %S))) (ite (>= %S 0) (- (div %S (- %S))) (div (- %S) (- %S))))",
      b, a, a, b, a, b, a, a, b, a, b);
}

MsSpan smt_trunc_rem(SmtEnv *e, MsSpan a, MsSpan b) {
  const MsSpan q = smt_trunc_div(e, a, b);
  return ms_message_format(e->ctx->arena, "(- %S (* %S %S))", a, b, q);
}

bool smt_parse_int_lit(SmtEnv *e, MsSpan raw, MsSpan *out) {
  uint64_t val = 0;
  uint32_t base = 10;
  size_t i = 0;
  if (raw.len >= 2 && raw.ptr[0] == '0' && (raw.ptr[1] == 'x' || raw.ptr[1] == 'X')) {
    base = 16; i = 2;
  } else if (raw.len >= 2 && raw.ptr[0] == '0' && (raw.ptr[1] == 'b' || raw.ptr[1] == 'B')) {
    base = 2; i = 2;
  }
  bool any = false;
  for (; i < raw.len; i++) {
    const uint8_t c = raw.ptr[i];
    if (c == '_') continue;
    uint32_t d = (c >= '0' && c <= '9') ? (uint32_t)(c - '0')
                 : (base == 16 && c >= 'a' && c <= 'f') ? 10u + (uint32_t)(c - 'a')
                 : (base == 16 && c >= 'A' && c <= 'F') ? 10u + (uint32_t)(c - 'A') : 99u;
    if (d >= base) return false;
    val = val * base + d;
    any = true;
  }
  if (!any) return false;
  *out = ms_message_format(e->ctx->arena, "%z", (size_t)val);
  return true;
}

bool smt_parse_float_lit(SmtEnv *e, MsSpan raw, MsTy ty, MsSpan *out) {
  MsStrBuild clean = ms_strbuild_new();
  bool has_dot = false;
  for (size_t i = 0; i < raw.len; i++) {
    const uint8_t c = raw.ptr[i];
    if (c == '_') continue;
    if (c == '.') has_dot = true;
    if ((c >= '0' && c <= '9') || c == '.') {
      ms_strbuild_append_byte(&clean, c);
    } else {
      ms_strbuild_free(&clean);
      return false;
    }
  }
  if (ms_strbuild_span(&clean).len == 0) {
    ms_strbuild_free(&clean);
    return false;
  }
  if (!has_dot) ms_strbuild_append_text(&clean, ".0");
  const bool is32 = ty != MS_TY_NONE && ms_ty_row(&e->ctx->program->types, ty)->builtin == MS_BUILTIN_Float32;
  *out = ms_message_format(e->ctx->arena, "((_ to_fp %s) RNE %S)", is32 ? "8 24" : "11 53", ms_strbuild_span(&clean));
  ms_strbuild_free(&clean);
  return true;
}

SVal sval_fresh(SmtEnv *e, MsTy ty, MsSpan prefix, bool track, uint32_t depth) {
  SVal out = {.ty = ty};
  if (ty == MS_TY_NONE || depth > 8) return out;
  const MsTyTable *t = &e->ctx->program->types;
  const MsTyRow *row = ms_ty_row(t, ty);
  if (row->builtin == MS_BUILTIN_Void) {
    out.valid = true; out.atom = smt_lit("0"); return out;
  }
  if (row->builtin == MS_BUILTIN_Bool) {
    out.valid = true; out.atom = smt_fresh_sym(e, "Bool", prefix, ty, track); return out;
  }
  if (ms_builtin_is_int((MsBuiltin)row->builtin)) {
    out.valid = true;
    out.atom = smt_fresh_sym(e, "Int", prefix, ty, track);
    const char *lo = NULL, *hi = NULL;
    if (smt_int_bounds((MsBuiltin)row->builtin, &lo, &hi)) {
      ms_strbuild_printf(&e->script, "(assert (and (>= %.*s %s) (<= %.*s %s)))\n", (int)out.atom.len, out.atom.ptr, lo,
                         (int)out.atom.len, out.atom.ptr, hi);
    }
    return out;
  }
  if (row->builtin == MS_BUILTIN_String) {
    out.valid = true; out.atom = smt_fresh_sym(e, "String", prefix, ty, track); return out;
  }
  if (row->builtin == MS_BUILTIN_Float || row->builtin == MS_BUILTIN_Float64 || row->builtin == MS_BUILTIN_Float32) {
    const char *fsort = row->builtin == MS_BUILTIN_Float32 ? "Float32" : "Float64";
    out.valid = true; out.atom = smt_fresh_sym(e, fsort, prefix, ty, track); return out;
  }
  if (row->kind == MS_TY_ALTERNATIVE && row->def != 0) {
    const MsDef *def = ms_defs_get(&e->ctx->program->defs, row->def);
    out.valid = true;
    out.atom = smt_fresh_sym(e, "Int", prefix, ty, track);
    ms_strbuild_printf(&e->script, "(assert (and (>= %.*s 0) (< %.*s %zu)))\n", (int)out.atom.len, out.atom.ptr,
                       (int)out.atom.len, out.atom.ptr, def->cases.len);
    return out;
  }
  if (row->builtin == MS_BUILTIN_Optional && row->arg_count == 1) {
    const MsSpan pres_lbl = prefix.len > 0 ? ms_message_format(e->ctx->arena, "%S != null", prefix) : (MsSpan){0};
    out.present = smt_fresh_sym(e, "Bool", pres_lbl, MS_TY_NONE, track);
    out.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
    *out.inner = sval_fresh(e, ms_ty_args(t, ty)[0], prefix, false, depth + 1);
    out.valid = out.inner->valid;
    return out;
  }
  if (row->builtin == MS_BUILTIN_Result && row->arg_count == 2) {
    const MsSpan ok_lbl = prefix.len > 0 ? ms_message_format(e->ctx->arena, "%S.is_ok()", prefix) : (MsSpan){0};
    out.present = smt_fresh_sym(e, "Bool", ok_lbl, MS_TY_NONE, track);
    out.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
    *out.inner = sval_fresh(e, ms_ty_args(t, ty)[0], prefix, false, depth + 1);
    out.valid = out.inner->valid;
    return out;
  }
  if (row->builtin == MS_BUILTIN_List && row->arg_count == 1) {
    const MsSpan sort = smt_sort_of(e, ty);
    if (sort.len > 0) {
      out.valid = true;
      out.atom = smt_fresh_sym_span(e, sort, prefix, ty, track);
    }
    return out;
  }
  if (row->builtin == MS_BUILTIN_Set && row->arg_count == 1) {
    const MsSpan es = smt_sort_of(e, ms_ty_args(t, ty)[0]);
    if (es.len > 0) {
      const MsSpan asort = ms_message_format(e->ctx->arena, "(Array %S Bool)", es);
      out.valid = true;
      out.atom = smt_fresh_sym_span(e, asort, (MsSpan){0}, ty, false);
      out.size = smt_fresh_sym(e, "Int", prefix.len > 0 ? ms_message_format(e->ctx->arena, "%S.length()", prefix) : (MsSpan){0}, MS_TY_NONE, track);
      ms_strbuild_printf(&e->script, "(assert (>= %.*s 0))\n", (int)out.size.len, out.size.ptr);
    }
    return out;
  }
  if (row->builtin == MS_BUILTIN_Map && row->arg_count == 2) {
    const MsSpan ks = smt_sort_of(e, ms_ty_args(t, ty)[0]);
    const MsSpan vs = smt_sort_of(e, ms_ty_args(t, ty)[1]);
    if (ks.len > 0 && vs.len > 0) {
      out.valid = true;
      out.present = smt_fresh_sym_span(e, ms_message_format(e->ctx->arena, "(Array %S Bool)", ks), (MsSpan){0}, MS_TY_NONE, false);
      out.atom = smt_fresh_sym_span(e, ms_message_format(e->ctx->arena, "(Array %S %S)", ks, vs), (MsSpan){0}, ty, false);
      out.size = smt_fresh_sym(e, "Int", prefix.len > 0 ? ms_message_format(e->ctx->arena, "%S.length()", prefix) : (MsSpan){0}, MS_TY_NONE, track);
      ms_strbuild_printf(&e->script, "(assert (>= %.*s 0))\n", (int)out.size.len, out.size.ptr);
    }
    return out;
  }
  if (row->kind == MS_TY_TYPE && row->def != 0) {
    const MsDef *def = ms_defs_get(&e->ctx->program->defs, row->def);
    out.field_count = (uint32_t)def->fields.len;
    out.fields = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, out.field_count + 1);
    out.valid = true;
    for (uint32_t i = 0; i < out.field_count; i++) {
      const MsSpan fname = ms_names_span(e->ctx->program->names, def->fields.ptr[i].name);
      const MsSpan flbl = prefix.len > 0 ? ms_message_format(e->ctx->arena, "%S.%S", prefix, fname) : fname;
      out.fields[i] = sval_fresh(e, def->fields.ptr[i].ty, flbl, track, depth + 1);
      if (!out.fields[i].valid) out.valid = false;
    }
    return out;
  }
  return out;
}

static MsSpan span_ite(SmtEnv *e, MsSpan cond, MsSpan a, MsSpan b) {
  if (a.len == 0 || b.len == 0) return (MsSpan){0};
  return ms_span_equal(a, b) ? a : ms_message_format(e->ctx->arena, "(ite %S %S %S)", cond, a, b);
}

SVal sval_ite(SmtEnv *e, MsSpan cond, SVal a, SVal b) {
  if (ms_span_is_text(cond, "true")) return a;
  if (ms_span_is_text(cond, "false")) return b;
  if (!a.valid || !b.valid) return (SVal){0};
  SVal out = {.valid = true, .ty = a.ty};
  out.atom = smt_share_span(e, smt_sort_of(e, a.ty), span_ite(e, cond, a.atom, b.atom));
  out.present = smt_share_span(e, a.size.len > 0 ? (MsSpan){0} : smt_lit("Bool"), span_ite(e, cond, a.present, b.present));
  out.size = smt_share_span(e, smt_lit("Int"), span_ite(e, cond, a.size, b.size));
  if (a.inner != NULL && b.inner != NULL) {
    out.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
    *out.inner = sval_ite(e, cond, *a.inner, *b.inner);
    if (!out.inner->valid) out.valid = false;
  }
  if (a.field_count > 0 && a.field_count == b.field_count) {
    out.field_count = a.field_count;
    out.fields = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, out.field_count);
    for (uint32_t i = 0; i < out.field_count; i++) {
      out.fields[i] = sval_ite(e, cond, a.fields[i], b.fields[i]);
      if (!out.fields[i].valid) out.valid = false;
    }
  }
  return out;
}

MsSpan sval_eq(SmtEnv *e, SVal a, SVal b) {
  if (!a.valid || !b.valid) return (MsSpan){0};
  if (a.ty != MS_TY_NONE && smt_is_float_ty(e->ctx->program, a.ty) && a.atom.len > 0 && b.atom.len > 0) {
    return ms_message_format(e->ctx->arena, "(fp.eq %S %S)", a.atom, b.atom);
  }
  if (a.present.len > 0 && b.present.len > 0 && a.inner != NULL && b.inner != NULL) {
    const MsSpan same_pres = ms_message_format(e->ctx->arena, "(= %S %S)", a.present, b.present);
    const MsSpan same_val = sval_eq(e, *a.inner, *b.inner);
    if (same_val.len == 0) return same_pres;
    return smt_and(e, same_pres, ms_message_format(e->ctx->arena, "(=> %S %S)", a.present, same_val));
  }
  if (a.field_count > 0 && a.field_count == b.field_count) {
    MsSpan acc = smt_lit("true");
    for (uint32_t i = 0; i < a.field_count; i++) {
      const MsSpan feq = sval_eq(e, a.fields[i], b.fields[i]);
      if (feq.len == 0) return (MsSpan){0};
      acc = smt_and(e, acc, feq);
    }
    return acc;
  }
  if (a.atom.len > 0 && b.atom.len > 0) {
    return ms_message_format(e->ctx->arena, "(= %S %S)", a.atom, b.atom);
  }
  return (MsSpan){0};
}

void smt_report_unverified(SmtEnv *e, MsName file, MsPos pos, MsSpan label) {
  e->ctx->unverified_count++;
  ms_verify_add(e->ctx, "MSV009", file, pos,
                ms_message_format(e->ctx->arena,
                                  "%S could not be verified (unsupported construct or loop bound exceeded); simplify or test with `test`",
                                  label),
                true);
}

void smt_emit_vc(SmtEnv *e, MsName file, MsPos pos, MsSpan label, MsSpan cond, bool expect_sat) {
  const uint32_t id = (uint32_t)e->vcs.len;
  const uint32_t mcount = expect_sat ? 0u : (uint32_t)e->models.len;
  MsVerifyModelVar *models = NULL;
  if (mcount > 0) {
    models = MS_ARENA_NEW_ARRAY(e->ctx->arena, MsVerifyModelVar, mcount);
    for (uint32_t i = 0; i < mcount; i++) models[i] = e->models.ptr[i];
  }
  vc_list_push(&e->vcs, (MsVerifyVc){.id = id, .file = file, .pos = pos, .label = label, .expect_sat = expect_sat,
                                     .models = models, .model_count = mcount});
  ms_strbuild_printf(&e->script, "(echo \"VC %u\")\n(push 1)\n", id);
  if (!expect_sat) ms_strbuild_printf(&e->script, "(assert %.*s)\n", (int)cond.len, cond.ptr);
  ms_strbuild_append_text(&e->script, "(check-sat)\n");
  for (uint32_t i = 0; i < mcount; i++) {
    ms_strbuild_printf(&e->script, "(get-value (%.*s))\n", (int)models[i].smt_sym.len, models[i].smt_sym.ptr);
  }
  ms_strbuild_append_text(&e->script, "(pop 1)\n");
}

int32_t smt_field_index(const MsCheckProgram *p, MsTy ty, MsName field_name) {
  const MsTyRow *row = ms_ty_row(&p->types, ty);
  if (row->kind != MS_TY_TYPE || row->def == 0) return -1;
  const MsDef *def = ms_defs_get(&p->defs, row->def);
  for (size_t i = 0; i < def->fields.len; i++) {
    if (def->fields.ptr[i].name == field_name) return (int32_t)i;
  }
  return -1;
}

Binding *smt_find_local(SmtEnv *e, MsName name) {
  for (size_t i = e->locals.len; i > 0; i--) {
    if (e->locals.ptr[i - 1].name == name) return &e->locals.ptr[i - 1];
  }
  return NULL;
}

void smt_bind_local(SmtEnv *e, MsName name, SVal val) {
  binding_list_push(&e->locals, (Binding){.name = name, .val = val});
}
