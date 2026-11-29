/* compiler/verify/verify_smt_val.c: MIR-typed SMT-LIB2 sorts, symbolic value constructors,
 * SSA const-sharing, ordered Map/Set Seq encodings, and slot memory operations. */
#include "compiler/verify/verify_smt.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

MsSpan smt_fmt(MsArena *arena, const char *fmt, ...) {
  va_list ap, ap2;
  va_start(ap, fmt);
  va_copy(ap2, ap);
  int need = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (need <= 0) {
    va_end(ap2);
    return ms_span_of_text("");
  }
  char *buf = ms_arena_alloc(arena, (size_t)need + 1, 1);
  (void)vsnprintf(buf, (size_t)need + 1, fmt, ap2);
  va_end(ap2);
  return ms_span_of((const uint8_t *)buf, (size_t)need);
}

MsSpan smt_fresh_name(SmtCtx *c, const char *prefix) {
  return smt_fmt(c->vctx->arena, "%s_%u", prefix, c->next_id++);
}

static void smt_declare(SmtCtx *c, MsSpan name, MsSpan sort) {
  ms_strbuild_printf(&c->decls, "(declare-const %.*s %.*s)\n",
                     (int)name.len, (const char *)name.ptr, (int)sort.len, (const char *)sort.ptr);
}

static void smt_assert(SmtCtx *c, MsSpan formula) {
  if (formula.len == 0 || ms_span_is_text(formula, "true")) {
    return;
  }
  ms_strbuild_printf(&c->asserts, "(assert %.*s)\n", (int)formula.len, (const char *)formula.ptr);
}

MsSpan smt_share_span(SmtCtx *c, const char *sort, MsSpan expr) {
  if (expr.len <= 40 || sort == NULL) {
    return expr;
  }
  MsSpan sym = smt_fresh_name(c, "t");
  smt_declare(c, sym, ms_span_of_text(sort));
  smt_assert(c, smt_fmt(c->vctx->arena, "(= %.*s %.*s)", (int)sym.len, (const char *)sym.ptr,
                        (int)expr.len, (const char *)expr.ptr));
  return sym;
}

MsSpan smt_not(SmtCtx *c, MsSpan a) {
  if (ms_span_is_text(a, "true")) {
    return ms_span_of_text("false");
  }
  if (ms_span_is_text(a, "false")) {
    return ms_span_of_text("true");
  }
  return smt_share_span(c, "Bool", smt_fmt(c->vctx->arena, "(not %.*s)", (int)a.len, (const char *)a.ptr));
}

MsSpan smt_and(SmtCtx *c, MsSpan a, MsSpan b) {
  if (ms_span_is_text(a, "true")) {
    return b;
  }
  if (ms_span_is_text(b, "true")) {
    return a;
  }
  if (ms_span_is_text(a, "false") || ms_span_is_text(b, "false")) {
    return ms_span_of_text("false");
  }
  if (ms_span_equal(a, b)) {
    return a;
  }
  return smt_share_span(c, "Bool", smt_fmt(c->vctx->arena, "(and %.*s %.*s)", (int)a.len, (const char *)a.ptr,
                                           (int)b.len, (const char *)b.ptr));
}

MsSpan smt_or(SmtCtx *c, MsSpan a, MsSpan b) {
  if (ms_span_is_text(a, "false")) {
    return b;
  }
  if (ms_span_is_text(b, "false")) {
    return a;
  }
  if (ms_span_is_text(a, "true") || ms_span_is_text(b, "true")) {
    return ms_span_of_text("true");
  }
  if (ms_span_equal(a, b)) {
    return a;
  }
  return smt_share_span(c, "Bool", smt_fmt(c->vctx->arena, "(or %.*s %.*s)", (int)a.len, (const char *)a.ptr,
                                           (int)b.len, (const char *)b.ptr));
}

MsSpan smt_implies(SmtCtx *c, MsSpan a, MsSpan b) {
  if (ms_span_is_text(a, "true")) {
    return b;
  }
  if (ms_span_is_text(a, "false") || ms_span_is_text(b, "true")) {
    return ms_span_of_text("true");
  }
  return smt_fmt(c->vctx->arena, "(=> %.*s %.*s)", (int)a.len, (const char *)a.ptr,
                 (int)b.len, (const char *)b.ptr);
}

MsSpan smt_int_lit(MsArena *arena, int64_t v) {
  if (v < 0) {
    uint64_t mag = (uint64_t)(-(v + 1)) + 1;
    return smt_fmt(arena, "(- %llu)", (unsigned long long)mag);
  }
  return smt_fmt(arena, "%lld", (long long)v);
}

MsSpan smt_float_lit(MsArena *arena, double v, bool is_f32) {
  const char *sort = is_f32 ? "8 24" : "11 53";
  if (v != v) {
    return smt_fmt(arena, "(_ NaN %s)", sort);
  }
  if (v < 0.0) {
    return smt_fmt(arena, "(fp.neg ((_ to_fp %s) RNE %.17g))", sort, -v);
  }
  return smt_fmt(arena, "((_ to_fp %s) RNE %.17g)", sort, v);
}

MsSpan smt_str_lit(MsArena *arena, MsSpan raw) {
  MsStrBuild sb = ms_strbuild_new();
  ms_strbuild_append_byte(&sb, '"');
  for (size_t i = 0; i < raw.len; i++) {
    uint8_t ch = raw.ptr[i];
    if (ch == '"') {
      ms_strbuild_append_text(&sb, "\"\"");
    } else if (ch >= 32 && ch < 127) {
      ms_strbuild_append_byte(&sb, ch);
    } else {
      /* One SMT character per byte, so `length()` and `<` match the runtime's byte semantics. */
      static const char hex[] = "0123456789abcdef";
      ms_strbuild_append_text(&sb, "\\u{");
      ms_strbuild_append_byte(&sb, (uint8_t)hex[ch >> 4]);
      ms_strbuild_append_byte(&sb, (uint8_t)hex[ch & 15]);
      ms_strbuild_append_byte(&sb, '}');
    }
  }
  ms_strbuild_append_byte(&sb, '"');
  MsSpan out = ms_arena_copy(arena, ms_strbuild_span(&sb));
  ms_strbuild_free(&sb);
  return out;
}

bool mir_ty_is_int(MirTyKind k) {
  switch (k) {
  case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64:
    return true;
  default:
    return false;
  }
}

bool mir_ty_is_unsigned(MirTyKind k) {
  return k == MK_UINT8 || k == MK_UINT16 || k == MK_UINT32 || k == MK_UINT64;
}

bool mir_ty_int_bounds(MirTyKind k, MsSpan *lo, MsSpan *hi) {
  switch (k) {
  case MK_INT8:   *lo = ms_span_of_text("(- 128)"); *hi = ms_span_of_text("127"); return true;
  case MK_INT16:  *lo = ms_span_of_text("(- 32768)"); *hi = ms_span_of_text("32767"); return true;
  case MK_INT32:  *lo = ms_span_of_text("(- 2147483648)"); *hi = ms_span_of_text("2147483647"); return true;
  case MK_INT:    *lo = ms_span_of_text("(- 9223372036854775808)"); *hi = ms_span_of_text("9223372036854775807"); return true;
  case MK_UINT8:  *lo = ms_span_of_text("0"); *hi = ms_span_of_text("255"); return true;
  case MK_UINT16: *lo = ms_span_of_text("0"); *hi = ms_span_of_text("65535"); return true;
  case MK_UINT32: *lo = ms_span_of_text("0"); *hi = ms_span_of_text("4294967295"); return true;
  case MK_UINT64: *lo = ms_span_of_text("0"); *hi = ms_span_of_text("18446744073709551615"); return true;
  default: return false;
  }
}

/* `lo <= e <= hi` for a sized integer type, or "true" when `ty` has no bounds. */
MsSpan smt_int_in_range(SmtCtx *c, MirTy ty, MsSpan e) {
  MsSpan lo, hi;
  const MirTyData *td = mir_ty_data(c->mod, mir_ty_unscoped(ty));
  if (!mir_ty_int_bounds((MirTyKind)td->kind, &lo, &hi)) {
    return ms_span_of_text("true");
  }
  return smt_fmt(c->vctx->arena, "(and (<= %.*s %.*s) (<= %.*s %.*s))", (int)lo.len, (const char *)lo.ptr,
                 (int)e.len, (const char *)e.ptr, (int)e.len, (const char *)e.ptr, (int)hi.len, (const char *)hi.ptr);
}

/* `e` wrapped two's-complement style into the range of `ty`: what an unchecked operation or a reinterpreting
 * conversion yields at runtime. */
MsSpan smt_int_wrap(SmtCtx *c, MirTy ty, MsSpan e) {
  MsSpan lo, hi;
  const MirTyData *td = mir_ty_data(c->mod, mir_ty_unscoped(ty));
  if (!mir_ty_int_bounds((MirTyKind)td->kind, &lo, &hi)) {
    return e;
  }
  return smt_share_span(c, "Int",
                        smt_fmt(c->vctx->arena, "(+ %.*s (mod (- %.*s %.*s) (+ (- %.*s %.*s) 1)))", (int)lo.len,
                                (const char *)lo.ptr, (int)e.len, (const char *)e.ptr, (int)lo.len, (const char *)lo.ptr,
                                (int)hi.len, (const char *)hi.ptr, (int)lo.len, (const char *)lo.ptr));
}

/* The result of a checked integer operation: proves it fits `ty` on this path (the runtime faults otherwise), then
 * assumes it does for the rest of the path. */
SVal smt_int_checked(SmtCtx *c, MirTy ty, MsSpan e, MsSpan path_cond, MsPos pos) {
  e = smt_share_span(c, "Int", e);
  const MsSpan fits = smt_int_in_range(c, ty, e);
  if (!ms_span_is_text(fits, "true")) {
    const MsSpan guarded = smt_implies(c, path_cond, fits);
    smt_emit_vc(c, c->cur_module, pos, ms_span_of_text("integer overflow"), guarded, false);
    smt_assert(c, guarded);
  }
  return sval_int(ty, e);
}

bool mir_ty_is_map(const MirModule *mod, MirTy ty, MirTy *k_out, MirTy *v_out) {
  const MirTyData *td = mir_ty_data(mod, mir_ty_unscoped(ty));
  if (td->kind == MK_OBJ && td->nargs == 2 && ms_span_is_text(ms_names_span(&mod->names, td->name), "Map")) {
    if (k_out != NULL) *k_out = mir_ty_unscoped(td->args[0]);
    if (v_out != NULL) *v_out = mir_ty_unscoped(td->args[1]);
    return true;
  }
  return false;
}

bool mir_ty_is_set(const MirModule *mod, MirTy ty, MirTy *e_out) {
  const MirTyData *td = mir_ty_data(mod, mir_ty_unscoped(ty));
  if (td->kind == MK_OBJ && td->nargs == 1 && ms_span_is_text(ms_names_span(&mod->names, td->name), "Set")) {
    if (e_out != NULL) *e_out = mir_ty_unscoped(td->args[0]);
    return true;
  }
  return false;
}

MsSpan mir_smt_sort(SmtCtx *c, MirTy ty) {
  const MirTyData *td = mir_ty_data(c->mod, mir_ty_unscoped(ty));
  if (td->kind == MK_BOOL) return ms_span_of_text("Bool");
  if (mir_ty_is_int((MirTyKind)td->kind)) return ms_span_of_text("Int");
  if (td->kind == MK_FLOAT) return ms_span_of_text("Float64");
  if (td->kind == MK_FLOAT32) return ms_span_of_text("Float32");
  if (td->kind == MK_STR) return ms_span_of_text("String");
  if (td->kind == MK_BYTES) return ms_span_of_text("(Seq Int)");
  if (td->kind == MK_LIST) {
    MsSpan es = mir_smt_sort(c, td->elem);
    if (es.len == 0) return (MsSpan){0};
    return smt_fmt(c->vctx->arena, "(Seq %.*s)", (int)es.len, (const char *)es.ptr);
  }
  if (td->kind == MK_ALT) return ms_span_of_text("Int");
  return (MsSpan){0};
}

SVal sval_invalid(void) {
  SVal v = {0};
  v.ptr_slot = UINT32_MAX;
  return v;
}

SVal sval_void(void) {
  SVal v = {.ty = MIR_VOID, .ptr_slot = UINT32_MAX, .valid = true};
  return v;
}

SVal sval_bool(MsSpan expr) {
  return (SVal){.ty = MIR_BOOL, .expr = expr, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal sval_int(MirTy ty, MsSpan expr) {
  return (SVal){.ty = mir_ty_unscoped(ty), .expr = expr, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal sval_str(MsSpan expr) {
  return (SVal){.ty = MIR_STR, .expr = expr, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal sval_default(SmtCtx *c, MirTy ty) {
  ty = mir_ty_unscoped(ty);
  const MirTyData *td = mir_ty_data(c->mod, ty);
  if (td->kind == MK_VOID) return sval_void();
  if (td->kind == MK_BOOL) return sval_bool(ms_span_of_text("false"));
  if (mir_ty_is_int((MirTyKind)td->kind)) return sval_int(ty, ms_span_of_text("0"));
  if (td->kind == MK_FLOAT) return (SVal){.ty = ty, .expr = smt_float_lit(c->vctx->arena, 0.0, false), .ptr_slot = UINT32_MAX, .valid = true};
  if (td->kind == MK_FLOAT32) return (SVal){.ty = ty, .expr = smt_float_lit(c->vctx->arena, 0.0, true), .ptr_slot = UINT32_MAX, .valid = true};
  if (td->kind == MK_STR) return sval_str(ms_span_of_text("\"\""));
  if (td->kind == MK_LIST) {
    MsSpan es = mir_smt_sort(c, td->elem);
    if (es.len == 0) return sval_invalid();
    return (SVal){.ty = ty, .expr = smt_fmt(c->vctx->arena, "(as seq.empty (Seq %.*s))", (int)es.len, (const char *)es.ptr), .ptr_slot = UINT32_MAX, .valid = true};
  }
  if (td->kind == MK_OPT) {
    SVal *inner = MS_ARENA_NEW_ARRAY(c->vctx->arena, SVal, 1);
    inner[0] = sval_default(c, td->elem);
    return (SVal){.ty = ty, .present = ms_span_of_text("false"), .fields = inner, .nfields = 1, .ptr_slot = UINT32_MAX, .valid = true};
  }
  if (td->kind == MK_TYPE && td->id < c->mod->type_defs.len) {
    const MirTypeDef *def = &c->mod->type_defs.ptr[td->id];
    SVal *fs = MS_ARENA_NEW_ARRAY(c->vctx->arena, SVal, (size_t)def->nfields + 1);
    for (uint32_t i = 0; i < def->nfields; i++) {
      fs[i] = sval_default(c, def->fields[i].ty);
    }
    return (SVal){.ty = ty, .fields = fs, .nfields = def->nfields, .ptr_slot = UINT32_MAX, .valid = true};
  }
  if (td->kind == MK_ALT && td->id < c->mod->alts.len) {
    const MirAltDef *ad = &c->mod->alts.ptr[td->id];
    uint32_t total = 0;
    for (uint32_t i = 0; i < ad->ncases; i++) total += ad->cases[i].nfields;
    SVal *fs = MS_ARENA_NEW_ARRAY(c->vctx->arena, SVal, (size_t)total + 1);
    uint32_t k = 0;
    for (uint32_t i = 0; i < ad->ncases; i++) {
      for (uint32_t j = 0; j < ad->cases[i].nfields; j++) {
        fs[k++] = sval_default(c, ad->cases[i].fields[j].ty);
      }
    }
    return (SVal){.ty = ty, .present = ms_span_of_text("0"), .fields = fs, .nfields = total, .ptr_slot = UINT32_MAX, .valid = true};
  }
  if (mir_ty_is_map(c->mod, ty, NULL, NULL)) return smt_map_empty(c, ty);
  if (mir_ty_is_set(c->mod, ty, NULL)) return smt_set_empty(c, ty);
  return sval_invalid();
}

SVal sval_fresh(SmtCtx *c, MirTy ty, const char *hint, MsSpan track_name) {
  ty = mir_ty_unscoped(ty);
  const MirTyData *td = mir_ty_data(c->mod, ty);
  if (td->kind == MK_VOID) return sval_void();
  if (td->kind == MK_BOOL) {
    MsSpan n = smt_fresh_name(c, hint);
    smt_declare(c, n, ms_span_of_text("Bool"));
    if (track_name.len > 0) tracked_sym_list_push(&c->syms, (TrackedSym){n, track_name, true, false});
    return sval_bool(n);
  }
  if (mir_ty_is_int((MirTyKind)td->kind)) {
    MsSpan n = smt_fresh_name(c, hint);
    smt_declare(c, n, ms_span_of_text("Int"));
    MsSpan lo, hi;
    if (mir_ty_int_bounds((MirTyKind)td->kind, &lo, &hi)) {
      smt_assert(c, smt_fmt(c->vctx->arena, "(and (>= %.*s %.*s) (<= %.*s %.*s))",
                            (int)n.len, (const char *)n.ptr, (int)lo.len, (const char *)lo.ptr,
                            (int)n.len, (const char *)n.ptr, (int)hi.len, (const char *)hi.ptr));
    }
    if (track_name.len > 0) tracked_sym_list_push(&c->syms, (TrackedSym){n, track_name, false, false});
    return sval_int(ty, n);
  }
  if (td->kind == MK_FLOAT || td->kind == MK_FLOAT32) {
    MsSpan n = smt_fresh_name(c, hint);
    smt_declare(c, n, ms_span_of_text(td->kind == MK_FLOAT32 ? "Float32" : "Float64"));
    return (SVal){.ty = ty, .expr = n, .ptr_slot = UINT32_MAX, .valid = true};
  }
  if (td->kind == MK_STR) {
    MsSpan n = smt_fresh_name(c, hint);
    smt_declare(c, n, ms_span_of_text("String"));
    /* A runtime string is bytes, and the encoding gives each byte one character. */
    smt_assert(c, smt_fmt(c->vctx->arena, "(str.in_re %.*s (re.* (re.range \"\\u{0}\" \"\\u{ff}\")))", (int)n.len,
                          (const char *)n.ptr));
    if (track_name.len > 0) tracked_sym_list_push(&c->syms, (TrackedSym){n, track_name, false, true});
    return sval_str(n);
  }
  if (td->kind == MK_LIST) {
    MsSpan s = mir_smt_sort(c, ty);
    if (s.len == 0) { c->unsupported = true; return sval_invalid(); }
    MsSpan n = smt_fresh_name(c, hint);
    smt_declare(c, n, s);
    return (SVal){.ty = ty, .expr = n, .ptr_slot = UINT32_MAX, .valid = true};
  }
  if (td->kind == MK_OPT) {
    MsSpan p = smt_fresh_name(c, "opt_p");
    smt_declare(c, p, ms_span_of_text("Bool"));
    SVal *inner = MS_ARENA_NEW_ARRAY(c->vctx->arena, SVal, 1);
    inner[0] = sval_fresh(c, td->elem, "opt_v", track_name);
    return (SVal){.ty = ty, .present = p, .fields = inner, .nfields = 1, .ptr_slot = UINT32_MAX, .valid = inner[0].valid};
  }
  if (td->kind == MK_TYPE && td->id < c->mod->type_defs.len) {
    const MirTypeDef *def = &c->mod->type_defs.ptr[td->id];
    SVal *fs = MS_ARENA_NEW_ARRAY(c->vctx->arena, SVal, (size_t)def->nfields + 1);
    for (uint32_t i = 0; i < def->nfields; i++) {
      MsSpan fn = ms_names_span(&c->mod->names, def->fields[i].name);
      MsSpan tn = track_name.len > 0
                      ? smt_fmt(c->vctx->arena, "%.*s.%.*s", (int)track_name.len, (const char *)track_name.ptr,
                                (int)fn.len, (const char *)fn.ptr)
                      : (MsSpan){0};
      fs[i] = sval_fresh(c, def->fields[i].ty, "f", tn);
      if (!fs[i].valid) return sval_invalid();
    }
    return (SVal){.ty = ty, .fields = fs, .nfields = def->nfields, .ptr_slot = UINT32_MAX, .valid = true};
  }
  if (td->kind == MK_ALT && td->id < c->mod->alts.len) {
    const MirAltDef *ad = &c->mod->alts.ptr[td->id];
    MsSpan tag = smt_fresh_name(c, "tag");
    smt_declare(c, tag, ms_span_of_text("Int"));
    smt_assert(c, smt_fmt(c->vctx->arena, "(and (>= %.*s 0) (< %.*s %u))",
                          (int)tag.len, (const char *)tag.ptr, (int)tag.len, (const char *)tag.ptr, ad->ncases));
    if (track_name.len > 0) tracked_sym_list_push(&c->syms, (TrackedSym){tag, track_name, false, false});
    uint32_t total = 0;
    for (uint32_t i = 0; i < ad->ncases; i++) total += ad->cases[i].nfields;
    SVal *fs = MS_ARENA_NEW_ARRAY(c->vctx->arena, SVal, (size_t)total + 1);
    uint32_t k = 0;
    for (uint32_t i = 0; i < ad->ncases; i++) {
      for (uint32_t j = 0; j < ad->cases[i].nfields; j++) {
        fs[k] = sval_fresh(c, ad->cases[i].fields[j].ty, "af", (MsSpan){0});
        if (!fs[k].valid) return sval_invalid();
        k++;
      }
    }
    return (SVal){.ty = ty, .present = tag, .fields = fs, .nfields = total, .ptr_slot = UINT32_MAX, .valid = true};
  }
  MirTy kt = 0, vt = 0;
  if (mir_ty_is_map(c->mod, ty, &kt, &vt)) {
    MsSpan ks = mir_smt_sort(c, kt), vs = mir_smt_sort(c, vt);
    if (ks.len == 0 || vs.len == 0) { c->unsupported = true; return sval_invalid(); }
    MsSpan p = smt_fresh_name(c, "mp"), v = smt_fresh_name(c, "mv"), kl = smt_fresh_name(c, "mk");
    smt_declare(c, p, smt_fmt(c->vctx->arena, "(Array %.*s Bool)", (int)ks.len, (const char *)ks.ptr));
    smt_declare(c, v, smt_fmt(c->vctx->arena, "(Array %.*s %.*s)", (int)ks.len, (const char *)ks.ptr, (int)vs.len, (const char *)vs.ptr));
    smt_declare(c, kl, smt_fmt(c->vctx->arena, "(Seq %.*s)", (int)ks.len, (const char *)ks.ptr));
    return (SVal){.ty = ty, .expr = v, .present = p, .keys = kl, .ptr_slot = UINT32_MAX, .valid = true};
  }
  if (mir_ty_is_set(c->mod, ty, &kt)) {
    MsSpan ks = mir_smt_sort(c, kt);
    if (ks.len == 0) { c->unsupported = true; return sval_invalid(); }
    MsSpan p = smt_fresh_name(c, "sp"), kl = smt_fresh_name(c, "sk");
    smt_declare(c, p, smt_fmt(c->vctx->arena, "(Array %.*s Bool)", (int)ks.len, (const char *)ks.ptr));
    smt_declare(c, kl, smt_fmt(c->vctx->arena, "(Seq %.*s)", (int)ks.len, (const char *)ks.ptr));
    return (SVal){.ty = ty, .present = p, .keys = kl, .ptr_slot = UINT32_MAX, .valid = true};
  }
  c->unsupported = true;
  return sval_invalid();
}

static MsSpan ite_span(SmtCtx *c, MsSpan cond, MsSpan t, MsSpan f, const char *sort) {
  if (t.len == 0) return f;
  if (f.len == 0) return t;
  if (ms_span_is_text(cond, "true")) return t;
  if (ms_span_is_text(cond, "false")) return f;
  if (ms_span_equal(t, f)) return t;
  MsSpan raw = smt_fmt(c->vctx->arena, "(ite %.*s %.*s %.*s)",
                       (int)cond.len, (const char *)cond.ptr,
                       (int)t.len, (const char *)t.ptr, (int)f.len, (const char *)f.ptr);
  return sort != NULL ? smt_share_span(c, sort, raw) : raw;
}

SVal sval_ite(SmtCtx *c, MsSpan cond, SVal t, SVal f) {
  if (!t.valid) return f;
  if (!f.valid) return t;
  if (ms_span_is_text(cond, "true")) return t;
  if (ms_span_is_text(cond, "false")) return f;
  SVal out = t;
  const MirTyData *td = mir_ty_data(c->mod, mir_ty_unscoped(t.ty));
  MsSpan sort = mir_smt_sort(c, t.ty);
  const char *sort_c = sort.len > 0 ? (const char *)sort.ptr : NULL;
  if (t.expr.len > 0 && f.expr.len > 0) {
    out.expr = ite_span(c, cond, t.expr, f.expr, td->kind == MK_OBJ ? NULL : sort_c);
  }
  if (t.present.len > 0 && f.present.len > 0) {
    const char *ps = td->kind == MK_OPT ? "Bool" : (td->kind == MK_ALT ? "Int" : NULL);
    out.present = ite_span(c, cond, t.present, f.present, ps);
  }
  if (t.keys.len > 0 && f.keys.len > 0) {
    out.keys = ite_span(c, cond, t.keys, f.keys, NULL);
  }
  if (t.nfields > 0 && t.nfields == f.nfields) {
    out.fields = MS_ARENA_NEW_ARRAY(c->vctx->arena, SVal, t.nfields);
    for (uint32_t i = 0; i < t.nfields; i++) {
      out.fields[i] = sval_ite(c, cond, t.fields[i], f.fields[i]);
    }
  }
  return out;
}

MsSpan sval_eq(SmtCtx *c, SVal a, SVal b) {
  if (!a.valid || !b.valid) return ms_span_of_text("false");
  const MirTyData *td = mir_ty_data(c->mod, mir_ty_unscoped(a.ty));
  if (td->kind == MK_FLOAT || td->kind == MK_FLOAT32) {
    return smt_fmt(c->vctx->arena, "(fp.eq %.*s %.*s)",
                   (int)a.expr.len, (const char *)a.expr.ptr, (int)b.expr.len, (const char *)b.expr.ptr);
  }
  if (td->kind == MK_TYPE && a.nfields == b.nfields) {
    MsSpan acc = ms_span_of_text("true");
    for (uint32_t i = 0; i < a.nfields; i++) {
      acc = smt_and(c, acc, sval_eq(c, a.fields[i], b.fields[i]));
    }
    return acc;
  }
  if (td->kind == MK_OPT && a.nfields == 1 && b.nfields == 1) {
    MsSpan both_none = smt_and(c, smt_not(c, a.present), smt_not(c, b.present));
    MsSpan both_some = smt_and(c, smt_and(c, a.present, b.present), sval_eq(c, a.fields[0], b.fields[0]));
    return smt_or(c, both_none, both_some);
  }
  if (td->kind == MK_ALT) {
    MsSpan eq = smt_fmt(c->vctx->arena, "(= %.*s %.*s)",
                        (int)a.present.len, (const char *)a.present.ptr,
                        (int)b.present.len, (const char *)b.present.ptr);
    if (td->id < c->mod->alts.len && a.nfields == b.nfields) {
      const MirAltDef *ad = &c->mod->alts.ptr[td->id];
      uint32_t off = 0;
      for (uint32_t ci = 0; ci < ad->ncases; ci++) {
        for (uint32_t j = 0; j < ad->cases[ci].nfields; j++) {
          MsSpan is_c = smt_fmt(c->vctx->arena, "(= %.*s %u)", (int)a.present.len, (const char *)a.present.ptr, ci);
          eq = smt_and(c, eq, smt_implies(c, is_c, sval_eq(c, a.fields[off + j], b.fields[off + j])));
        }
        off += ad->cases[ci].nfields;
      }
    }
    return eq;
  }
  if (a.expr.len > 0 && b.expr.len > 0) {
    return smt_fmt(c->vctx->arena, "(= %.*s %.*s)",
                   (int)a.expr.len, (const char *)a.expr.ptr, (int)b.expr.len, (const char *)b.expr.ptr);
  }
  return ms_span_of_text("true");
}

/* ---- Ordered Map & Set operations (preserving insertion order via `keys: (Seq K)`) ---- */

static MsSpan seq_remove_key(SmtCtx *c, MsSpan seq, MsSpan k_expr, MsSpan k_sort) {
  MsSpan idx = smt_share_span(c, "Int", smt_fmt(c->vctx->arena, "(seq.indexof %.*s (seq.unit %.*s) 0)",
                                                (int)seq.len, (const char *)seq.ptr,
                                                (int)k_expr.len, (const char *)k_expr.ptr));
  MsSpan len = smt_share_span(c, "Int", smt_fmt(c->vctx->arena, "(seq.len %.*s)", (int)seq.len, (const char *)seq.ptr));
  MsSpan left = smt_fmt(c->vctx->arena, "(seq.extract %.*s 0 %.*s)",
                        (int)seq.len, (const char *)seq.ptr, (int)idx.len, (const char *)idx.ptr);
  MsSpan right = smt_fmt(c->vctx->arena, "(seq.extract %.*s (+ %.*s 1) (- %.*s (+ %.*s 1)))",
                         (int)seq.len, (const char *)seq.ptr, (int)idx.len, (const char *)idx.ptr,
                         (int)len.len, (const char *)len.ptr, (int)idx.len, (const char *)idx.ptr);
  MsSpan spliced = smt_fmt(c->vctx->arena, "(seq.++ %.*s %.*s)",
                           (int)left.len, (const char *)left.ptr, (int)right.len, (const char *)right.ptr);
  MsSpan seq_sort = smt_fmt(c->vctx->arena, "(Seq %.*s)", (int)k_sort.len, (const char *)k_sort.ptr);
  MsSpan found = smt_fmt(c->vctx->arena, "(>= %.*s 0)", (int)idx.len, (const char *)idx.ptr);
  return ite_span(c, found, spliced, seq, (const char *)seq_sort.ptr);
}

SVal smt_map_empty(SmtCtx *c, MirTy map_ty) {
  MirTy kt = 0, vt = 0;
  if (!mir_ty_is_map(c->mod, map_ty, &kt, &vt)) return sval_invalid();
  MsSpan ks = mir_smt_sort(c, kt), vs = mir_smt_sort(c, vt);
  if (ks.len == 0 || vs.len == 0) { c->unsupported = true; return sval_invalid(); }
  SVal def_v = sval_default(c, vt);
  MsSpan p = smt_fmt(c->vctx->arena, "((as const (Array %.*s Bool)) false)", (int)ks.len, (const char *)ks.ptr);
  MsSpan v = smt_fmt(c->vctx->arena, "((as const (Array %.*s %.*s)) %.*s)",
                     (int)ks.len, (const char *)ks.ptr, (int)vs.len, (const char *)vs.ptr,
                     (int)def_v.expr.len, (const char *)def_v.expr.ptr);
  MsSpan kl = smt_fmt(c->vctx->arena, "(as seq.empty (Seq %.*s))", (int)ks.len, (const char *)ks.ptr);
  return (SVal){.ty = mir_ty_unscoped(map_ty), .expr = v, .present = p, .keys = kl, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal smt_map_set(SmtCtx *c, SVal m, SVal k, SVal v) {
  MirTy kt = 0, vt = 0;
  if (!m.valid || !k.valid || !v.valid || !mir_ty_is_map(c->mod, m.ty, &kt, &vt)) return sval_invalid();
  MsSpan ks = mir_smt_sort(c, kt);
  MsSpan was_in = smt_share_span(c, "Bool", smt_fmt(c->vctx->arena, "(select %.*s %.*s)",
                                                    (int)m.present.len, (const char *)m.present.ptr,
                                                    (int)k.expr.len, (const char *)k.expr.ptr));
  MsSpan np = smt_fmt(c->vctx->arena, "(store %.*s %.*s true)",
                      (int)m.present.len, (const char *)m.present.ptr, (int)k.expr.len, (const char *)k.expr.ptr);
  MsSpan nv = smt_fmt(c->vctx->arena, "(store %.*s %.*s %.*s)",
                      (int)m.expr.len, (const char *)m.expr.ptr, (int)k.expr.len, (const char *)k.expr.ptr,
                      (int)v.expr.len, (const char *)v.expr.ptr);
  MsSpan appended = smt_fmt(c->vctx->arena, "(seq.++ %.*s (seq.unit %.*s))",
                            (int)m.keys.len, (const char *)m.keys.ptr, (int)k.expr.len, (const char *)k.expr.ptr);
  MsSpan seq_sort = smt_fmt(c->vctx->arena, "(Seq %.*s)", (int)ks.len, (const char *)ks.ptr);
  MsSpan nk = ite_span(c, was_in, m.keys, appended, (const char *)seq_sort.ptr);
  return (SVal){.ty = m.ty, .expr = nv, .present = np, .keys = nk, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal smt_map_remove(SmtCtx *c, SVal m, SVal k) {
  MirTy kt = 0, vt = 0;
  if (!m.valid || !k.valid || !mir_ty_is_map(c->mod, m.ty, &kt, &vt)) return sval_invalid();
  MsSpan ks = mir_smt_sort(c, kt);
  MsSpan np = smt_fmt(c->vctx->arena, "(store %.*s %.*s false)",
                      (int)m.present.len, (const char *)m.present.ptr, (int)k.expr.len, (const char *)k.expr.ptr);
  MsSpan nk = seq_remove_key(c, m.keys, k.expr, ks);
  return (SVal){.ty = m.ty, .expr = m.expr, .present = np, .keys = nk, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal smt_map_get(SmtCtx *c, SVal m, SVal k, MirTy opt_ty) {
  MirTy kt = 0, vt = 0;
  if (!m.valid || !k.valid || !mir_ty_is_map(c->mod, m.ty, &kt, &vt)) return sval_invalid();
  MsSpan p = smt_fmt(c->vctx->arena, "(select %.*s %.*s)",
                     (int)m.present.len, (const char *)m.present.ptr, (int)k.expr.len, (const char *)k.expr.ptr);
  MsSpan v = smt_fmt(c->vctx->arena, "(select %.*s %.*s)",
                     (int)m.expr.len, (const char *)m.expr.ptr, (int)k.expr.len, (const char *)k.expr.ptr);
  SVal *inner = MS_ARENA_NEW_ARRAY(c->vctx->arena, SVal, 1);
  inner[0] = (SVal){.ty = vt, .expr = v, .ptr_slot = UINT32_MAX, .valid = true};
  return (SVal){.ty = mir_ty_unscoped(opt_ty), .present = p, .fields = inner, .nfields = 1, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal smt_map_contains(SmtCtx *c, SVal m, SVal k) {
  if (!m.valid || !k.valid) return sval_invalid();
  return sval_bool(smt_fmt(c->vctx->arena, "(select %.*s %.*s)",
                           (int)m.present.len, (const char *)m.present.ptr, (int)k.expr.len, (const char *)k.expr.ptr));
}

SVal smt_map_length(SmtCtx *c, SVal m) {
  if (!m.valid) return sval_invalid();
  return sval_int(MIR_INT, smt_fmt(c->vctx->arena, "(seq.len %.*s)", (int)m.keys.len, (const char *)m.keys.ptr));
}

SVal smt_map_keys(SmtCtx *c, SVal m, MirTy list_ty) {
  (void)c;
  if (!m.valid) return sval_invalid();
  return (SVal){.ty = mir_ty_unscoped(list_ty), .expr = m.keys, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal smt_map_values(SmtCtx *c, SVal m, MirTy list_ty) {
  MirTy kt = 0, vt = 0;
  if (!m.valid || !mir_ty_is_map(c->mod, m.ty, &kt, &vt)) return sval_invalid();
  MsSpan vs = mir_smt_sort(c, vt);
  if (vs.len == 0) { c->unsupported = true; return sval_invalid(); }
  MsSpan res = smt_fresh_name(c, "mvals");
  smt_declare(c, res, smt_fmt(c->vctx->arena, "(Seq %.*s)", (int)vs.len, (const char *)vs.ptr));
  smt_assert(c, smt_fmt(c->vctx->arena, "(= (seq.len %.*s) (seq.len %.*s))",
                        (int)res.len, (const char *)res.ptr, (int)m.keys.len, (const char *)m.keys.ptr));
  /* Bind elements for indices 0..15 so concrete/bounded maps know exact values in insertion order. */
  for (uint32_t i = 0; i < 16; i++) {
    smt_assert(c, smt_fmt(c->vctx->arena,
                          "(=> (< %u (seq.len %.*s)) (= (seq.nth %.*s %u) (select %.*s (seq.nth %.*s %u))))",
                          i, (int)m.keys.len, (const char *)m.keys.ptr,
                          (int)res.len, (const char *)res.ptr, i,
                          (int)m.expr.len, (const char *)m.expr.ptr,
                          (int)m.keys.len, (const char *)m.keys.ptr, i));
  }
  return (SVal){.ty = mir_ty_unscoped(list_ty), .expr = res, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal smt_set_empty(SmtCtx *c, MirTy set_ty) {
  MirTy et = 0;
  if (!mir_ty_is_set(c->mod, set_ty, &et)) return sval_invalid();
  MsSpan ks = mir_smt_sort(c, et);
  if (ks.len == 0) { c->unsupported = true; return sval_invalid(); }
  MsSpan p = smt_fmt(c->vctx->arena, "((as const (Array %.*s Bool)) false)", (int)ks.len, (const char *)ks.ptr);
  MsSpan kl = smt_fmt(c->vctx->arena, "(as seq.empty (Seq %.*s))", (int)ks.len, (const char *)ks.ptr);
  return (SVal){.ty = mir_ty_unscoped(set_ty), .present = p, .keys = kl, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal smt_set_add(SmtCtx *c, SVal s, SVal elem) {
  MirTy et = 0;
  if (!s.valid || !elem.valid || !mir_ty_is_set(c->mod, s.ty, &et)) return sval_invalid();
  MsSpan ks = mir_smt_sort(c, et);
  MsSpan was_in = smt_share_span(c, "Bool", smt_fmt(c->vctx->arena, "(select %.*s %.*s)",
                                                    (int)s.present.len, (const char *)s.present.ptr,
                                                    (int)elem.expr.len, (const char *)elem.expr.ptr));
  MsSpan np = smt_fmt(c->vctx->arena, "(store %.*s %.*s true)",
                      (int)s.present.len, (const char *)s.present.ptr, (int)elem.expr.len, (const char *)elem.expr.ptr);
  MsSpan appended = smt_fmt(c->vctx->arena, "(seq.++ %.*s (seq.unit %.*s))",
                            (int)s.keys.len, (const char *)s.keys.ptr, (int)elem.expr.len, (const char *)elem.expr.ptr);
  MsSpan seq_sort = smt_fmt(c->vctx->arena, "(Seq %.*s)", (int)ks.len, (const char *)ks.ptr);
  MsSpan nk = ite_span(c, was_in, s.keys, appended, (const char *)seq_sort.ptr);
  return (SVal){.ty = s.ty, .present = np, .keys = nk, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal smt_set_remove(SmtCtx *c, SVal s, SVal elem) {
  MirTy et = 0;
  if (!s.valid || !elem.valid || !mir_ty_is_set(c->mod, s.ty, &et)) return sval_invalid();
  MsSpan ks = mir_smt_sort(c, et);
  MsSpan np = smt_fmt(c->vctx->arena, "(store %.*s %.*s false)",
                      (int)s.present.len, (const char *)s.present.ptr, (int)elem.expr.len, (const char *)elem.expr.ptr);
  MsSpan nk = seq_remove_key(c, s.keys, elem.expr, ks);
  return (SVal){.ty = s.ty, .present = np, .keys = nk, .ptr_slot = UINT32_MAX, .valid = true};
}

SVal smt_set_contains(SmtCtx *c, SVal s, SVal elem) {
  if (!s.valid || !elem.valid) return sval_invalid();
  return sval_bool(smt_fmt(c->vctx->arena, "(select %.*s %.*s)",
                           (int)s.present.len, (const char *)s.present.ptr,
                           (int)elem.expr.len, (const char *)elem.expr.ptr));
}

SVal smt_set_length(SmtCtx *c, SVal s) {
  if (!s.valid) return sval_invalid();
  return sval_int(MIR_INT, smt_fmt(c->vctx->arena, "(seq.len %.*s)", (int)s.keys.len, (const char *)s.keys.ptr));
}

SVal smt_set_values(SmtCtx *c, SVal s, MirTy list_ty) {
  (void)c;
  if (!s.valid) return sval_invalid();
  return (SVal){.ty = mir_ty_unscoped(list_ty), .expr = s.keys, .ptr_slot = UINT32_MAX, .valid = true};
}

/* ---- Slot memory operations for MK_PTR ---- */

uint32_t smt_slot_alloc(SmtCtx *c, MirTy ty, SVal init) {
  if (c->nslots >= c->cap_slots) {
    uint32_t ncap = c->cap_slots == 0 ? 32 : c->cap_slots * 2;
    SmtSlot *ns = MS_ARENA_NEW_ARRAY(c->vctx->arena, SmtSlot, ncap);
    if (c->nslots > 0) memcpy(ns, c->slots, c->nslots * sizeof(SmtSlot));
    c->slots = ns;
    c->cap_slots = ncap;
  }
  uint32_t id = c->nslots++;
  c->slots[id] = (SmtSlot){.ty = mir_ty_unscoped(ty), .val = init};
  return id;
}

SVal smt_ptr_of_slot(uint32_t slot_id) {
  return (SVal){.ty = MIR_PTR, .ptr_slot = slot_id, .valid = true};
}

SVal smt_ptr_field(SmtCtx *c, SVal ptr, uint32_t field_idx) {
  if (!ptr.valid || ptr.ptr_slot == UINT32_MAX) return sval_invalid();
  PtrStep *np = MS_ARENA_NEW_ARRAY(c->vctx->arena, PtrStep, (size_t)ptr.ptr_depth + 1);
  if (ptr.ptr_depth > 0) memcpy(np, ptr.ptr_path, ptr.ptr_depth * sizeof(PtrStep));
  np[ptr.ptr_depth] = (PtrStep){.is_index = false, .field = field_idx};
  SVal out = ptr;
  out.ptr_path = np;
  out.ptr_depth = ptr.ptr_depth + 1;
  return out;
}

SVal smt_ptr_index(SmtCtx *c, SVal ptr, MsSpan idx_expr) {
  if (!ptr.valid || ptr.ptr_slot == UINT32_MAX) return sval_invalid();
  PtrStep *np = MS_ARENA_NEW_ARRAY(c->vctx->arena, PtrStep, (size_t)ptr.ptr_depth + 1);
  if (ptr.ptr_depth > 0) memcpy(np, ptr.ptr_path, ptr.ptr_depth * sizeof(PtrStep));
  np[ptr.ptr_depth] = (PtrStep){.is_index = true, .idx_expr = idx_expr};
  SVal out = ptr;
  out.ptr_path = np;
  out.ptr_depth = ptr.ptr_depth + 1;
  return out;
}

SVal smt_slot_load(SmtCtx *c, SVal ptr) {
  if (!ptr.valid || ptr.ptr_slot >= c->nslots) return sval_invalid();
  SVal cur = c->slots[ptr.ptr_slot].val;
  for (uint32_t i = 0; i < ptr.ptr_depth; i++) {
    const PtrStep *st = &ptr.ptr_path[i];
    if (!st->is_index) {
      if (st->field >= cur.nfields) return sval_invalid();
      cur = cur.fields[st->field];
    } else {
      const MirTyData *td = mir_ty_data(c->mod, mir_ty_unscoped(cur.ty));
      if (td->kind != MK_LIST) return sval_invalid();
      cur = (SVal){.ty = mir_ty_unscoped(td->elem),
                   .expr = smt_fmt(c->vctx->arena, "(seq.nth %.*s %.*s)",
                                   (int)cur.expr.len, (const char *)cur.expr.ptr,
                                   (int)st->idx_expr.len, (const char *)st->idx_expr.ptr),
                   .ptr_slot = UINT32_MAX,
                   .valid = true};
    }
  }
  return cur;
}

static SVal update_path(SmtCtx *c, SVal cur, const PtrStep *steps, uint32_t depth, SVal val) {
  if (depth == 0) return val;
  const PtrStep *st = &steps[0];
  if (!st->is_index) {
    if (st->field >= cur.nfields) return cur;
    SVal *nf = MS_ARENA_NEW_ARRAY(c->vctx->arena, SVal, cur.nfields);
    memcpy(nf, cur.fields, cur.nfields * sizeof(SVal));
    nf[st->field] = update_path(c, cur.fields[st->field], steps + 1, depth - 1, val);
    cur.fields = nf;
    return cur;
  }
  /* List element update via seq.update. */
  const MirTyData *td = mir_ty_data(c->mod, mir_ty_unscoped(cur.ty));
  if (td->kind != MK_LIST) return cur;
  SVal elem_cur = {.ty = mir_ty_unscoped(td->elem),
                   .expr = smt_fmt(c->vctx->arena, "(seq.nth %.*s %.*s)",
                                   (int)cur.expr.len, (const char *)cur.expr.ptr,
                                   (int)st->idx_expr.len, (const char *)st->idx_expr.ptr),
                   .ptr_slot = UINT32_MAX,
                   .valid = true};
  SVal elem_new = update_path(c, elem_cur, steps + 1, depth - 1, val);
  MsSpan s = mir_smt_sort(c, cur.ty);
  cur.expr = smt_share_span(c, s.len > 0 ? (const char *)s.ptr : NULL,
                            smt_fmt(c->vctx->arena, "(seq.update %.*s %.*s (seq.unit %.*s))",
                                    (int)cur.expr.len, (const char *)cur.expr.ptr,
                                    (int)st->idx_expr.len, (const char *)st->idx_expr.ptr,
                                    (int)elem_new.expr.len, (const char *)elem_new.expr.ptr));
  return cur;
}

void smt_slot_store(SmtCtx *c, SVal ptr, SVal val, MsSpan path_cond) {
  if (!ptr.valid || ptr.ptr_slot >= c->nslots || !val.valid) return;
  SVal old = c->slots[ptr.ptr_slot].val;
  SVal updated = update_path(c, old, ptr.ptr_path, ptr.ptr_depth, val);
  c->slots[ptr.ptr_slot].val = sval_ite(c, path_cond, updated, old);
}
