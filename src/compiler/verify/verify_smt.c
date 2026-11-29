/* compiler/verify/verify_smt.c: encodes verified Manuscript blocks, type invariants, and state-machine
 * transition laws into SMT-LIB2 (`QF_LIA`) verification conditions and hands them to verify_z3.c. */
#include "compiler/verify/verify_smt.h"

#include "base/message.h"

typedef struct SVal SVal;
struct SVal {
  bool valid;
  MsTy ty;
  MsSpan atom;    /* scalar/enum/string SMT expression */
  MsSpan present; /* Optional: is_some; Result: is_ok */
  SVal *inner;    /* Optional/Result payload */
  SVal *fields;   /* type struct fields */
  uint32_t field_count;
};

typedef struct Binding {
  MsName name;
  SVal val;
} Binding;

MS_LIST_DEFINE(BindingList, binding_list, Binding)
MS_LIST_DEFINE(ModelList, model_list, MsVerifyModelVar)
MS_LIST_DEFINE(VcList, vc_list, MsVerifyVc)

typedef struct SmtEnv {
  VerifyCtx *ctx;
  MsStrBuild script;
  VcList vcs;
  ModelList models; /* symbolic variables in current scope for counterexamples */
  BindingList locals;
  uint32_t module;
  uint32_t sym_id;
  uint32_t call_depth;
  MsSpan pc;       /* current path condition (Bool SMT expr) */
  MsSpan returned; /* Bool SMT expr: true on paths that already hit `return` */
  SVal ret_val;    /* accumulated return value */
  MsTy ret_ty;     /* current function's return type */
  bool has_ret;
  bool in_verify;
  bool check_requires; /* true when inlining a callee: `require` is a caller proof obligation */
  bool incomplete;     /* true when an unsupported construct was skipped: never claim a false proof */
  MsSpan verify_name;
} SmtEnv;

static MsSpan smt_lit(const char *s) {
  return ms_span_of_text(s);
}

static void report_unverified(SmtEnv *e, MsName file, MsPos pos, MsSpan label) {
  e->ctx->unverified_count++;
  ms_verify_add(e->ctx, "MSV009", file, pos,
                ms_message_format(e->ctx->arena,
                                  "%S could not be verified (uses an unsupported construct such as loops, floats, or collections); simplify or test it with `test`",
                                  label),
                true);
}

static bool int_bounds(MsBuiltin b, const char **lo, const char **hi) {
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

static MsSpan smt_escape_string(SmtEnv *e, MsSpan text) {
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

static MsSpan smt_trunc_div(SmtEnv *e, MsSpan a, MsSpan b) {
  return ms_message_format(
      e->ctx->arena, "(ite (>= %S 0) (ite (>= %S 0) (div %S %S) (- (div (- %S) %S))) (ite (>= %S 0) (- (div %S (- %S))) (div (- %S) (- %S))))",
      b, a, a, b, a, b, a, a, b, a, b);
}

static MsSpan smt_trunc_rem(SmtEnv *e, MsSpan a, MsSpan b) {
  const MsSpan q = smt_trunc_div(e, a, b);
  return ms_message_format(e->ctx->arena, "(- %S (* %S %S))", a, b, q);
}

static bool smt_parse_int_lit(SmtEnv *e, MsSpan raw, MsSpan *out) {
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

static MsSpan smt_and(SmtEnv *e, MsSpan a, MsSpan b) {
  if (ms_span_is_text(a, "true")) return b;
  if (ms_span_is_text(b, "true")) return a;
  if (ms_span_is_text(a, "false") || ms_span_is_text(b, "false")) return smt_lit("false");
  return ms_message_format(e->ctx->arena, "(and %S %S)", a, b);
}

static MsSpan smt_or(SmtEnv *e, MsSpan a, MsSpan b) {
  if (ms_span_is_text(a, "false")) return b;
  if (ms_span_is_text(b, "false")) return a;
  if (ms_span_is_text(a, "true") || ms_span_is_text(b, "true")) return smt_lit("true");
  return ms_message_format(e->ctx->arena, "(or %S %S)", a, b);
}

static MsSpan smt_not(SmtEnv *e, MsSpan a) {
  if (ms_span_is_text(a, "true")) return smt_lit("false");
  if (ms_span_is_text(a, "false")) return smt_lit("true");
  return ms_message_format(e->ctx->arena, "(not %S)", a);
}

static MsSpan smt_active(SmtEnv *e) {
  return smt_and(e, e->pc, smt_not(e, e->returned));
}

static MsSpan smt_fresh_sym(SmtEnv *e, const char *sort, MsSpan label, MsTy ty, bool track) {
  const MsSpan sym = ms_message_format(e->ctx->arena, "v_%u", e->sym_id++);
  ms_strbuild_printf(&e->script, "(declare-const %.*s %s)\n", (int)sym.len, sym.ptr, sort);
  if (track && label.len > 0) {
    model_list_push(&e->models, (MsVerifyModelVar){.label = label, .smt_sym = sym, .ty = ty});
  }
  return sym;
}

/* Creates a fresh unconstrained symbolic SVal of type `ty`. */
static SVal sval_fresh(SmtEnv *e, MsTy ty, MsSpan prefix, bool track, uint32_t depth) {
  SVal out = {.ty = ty};
  if (ty == MS_TY_NONE || depth > 8) {
    return out;
  }
  const MsTyTable *t = &e->ctx->program->types;
  const MsTyRow *row = ms_ty_row(t, ty);
  if (row->builtin == MS_BUILTIN_Void) {
    out.valid = true;
    out.atom = smt_lit("0");
    return out;
  }
  if (row->builtin == MS_BUILTIN_Bool) {
    out.valid = true;
    out.atom = smt_fresh_sym(e, "Bool", prefix, ty, track);
    return out;
  }
  if (ms_builtin_is_int((MsBuiltin)row->builtin)) {
    out.valid = true;
    out.atom = smt_fresh_sym(e, "Int", prefix, ty, track);
    const char *lo = NULL, *hi = NULL;
    if (int_bounds((MsBuiltin)row->builtin, &lo, &hi)) {
      ms_strbuild_printf(&e->script, "(assert (and (>= %.*s %s) (<= %.*s %s)))\n", (int)out.atom.len, out.atom.ptr, lo,
                         (int)out.atom.len, out.atom.ptr, hi);
    }
    return out;
  }
  if (row->builtin == MS_BUILTIN_String) {
    out.valid = true;
    out.atom = smt_fresh_sym(e, "String", prefix, ty, track);
    return out;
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
    SVal *inner = MS_ARENA_NEW(e->ctx->arena, SVal);
    *inner = sval_fresh(e, ms_ty_args(t, ty)[0], prefix, false, depth + 1);
    out.inner = inner;
    out.valid = inner->valid;
    return out;
  }
  if (row->builtin == MS_BUILTIN_Result && row->arg_count == 2) {
    out.present = smt_fresh_sym(e, "Bool", (MsSpan){0}, MS_TY_NONE, false);
    SVal *inner = MS_ARENA_NEW(e->ctx->arena, SVal);
    *inner = sval_fresh(e, ms_ty_args(t, ty)[0], prefix, false, depth + 1);
    out.inner = inner;
    out.valid = inner->valid;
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
      if (!out.fields[i].valid) {
        out.valid = false;
      }
    }
    return out;
  }
  return out;
}

static SVal sval_ite(SmtEnv *e, MsSpan cond, SVal a, SVal b) {
  if (ms_span_is_text(cond, "true")) return a;
  if (ms_span_is_text(cond, "false")) return b;
  if (!a.valid || !b.valid) return (SVal){0};
  SVal out = {.valid = true, .ty = a.ty};
  if (a.atom.len > 0 && b.atom.len > 0) {
    out.atom = ms_span_equal(a.atom, b.atom) ? a.atom : ms_message_format(e->ctx->arena, "(ite %S %S %S)", cond, a.atom, b.atom);
  }
  if (a.present.len > 0 && b.present.len > 0) {
    out.present = ms_span_equal(a.present, b.present)
                      ? a.present
                      : ms_message_format(e->ctx->arena, "(ite %S %S %S)", cond, a.present, b.present);
  }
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

static MsSpan sval_eq(SmtEnv *e, SVal a, SVal b) {
  if (!a.valid || !b.valid) return (MsSpan){0};
  if (a.present.len > 0 && b.present.len > 0) {
    const MsSpan same_pres = ms_message_format(e->ctx->arena, "(= %S %S)", a.present, b.present);
    if (a.inner == NULL || b.inner == NULL) return same_pres;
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

static Binding *find_local(SmtEnv *e, MsName name) {
  for (size_t i = e->locals.len; i > 0; i--) {
    if (e->locals.ptr[i - 1].name == name) {
      return &e->locals.ptr[i - 1];
    }
  }
  return NULL;
}

static void bind_local(SmtEnv *e, MsName name, SVal val) {
  Binding *existing = find_local(e, name);
  if (existing != NULL) {
    existing->val = val;
    return;
  }
  binding_list_push(&e->locals, (Binding){.name = name, .val = val});
}

static int32_t field_index(const MsCheckProgram *p, MsTy ty, MsName name) {
  const MsTyRow *row = ms_ty_row(&p->types, ty);
  if (row->kind != MS_TY_TYPE || row->def == 0) {
    return -1;
  }
  const MsDef *def = ms_defs_get(&p->defs, row->def);
  for (size_t i = 0; i < def->fields.len; i++) {
    if (def->fields.ptr[i].name == name) {
      return (int32_t)i;
    }
  }
  return -1;
}

static SVal eval_expr(SmtEnv *e, const MsExpr *expr);
static void exec_stmts(SmtEnv *e, MsStmts stmts);

static void emit_vc(SmtEnv *e, MsName file, MsPos pos, MsSpan label, MsSpan cond, bool expect_sat) {
  const uint32_t id = (uint32_t)e->vcs.len;
  MsVerifyModelVar *models = NULL;
  uint32_t mcount = 0;
  if (!expect_sat && e->models.len > 0) {
    mcount = (uint32_t)(e->models.len > 12 ? 12 : e->models.len);
    models = MS_ARENA_NEW_ARRAY(e->ctx->arena, MsVerifyModelVar, mcount);
    for (uint32_t i = 0; i < mcount; i++) {
      models[i] = e->models.ptr[i];
    }
  }
  vc_list_push(&e->vcs, (MsVerifyVc){.file = file, .pos = pos, .label = label, .expect_sat = expect_sat,
                                     .models = models, .model_count = mcount});
  ms_strbuild_printf(&e->script, "(push 1)\n(echo \"VC %u\")\n", id);
  if (!expect_sat) {
    ms_strbuild_printf(&e->script, "(assert %.*s)\n", (int)cond.len, cond.ptr);
  }
  ms_strbuild_append_text(&e->script, "(check-sat)\n");
  for (uint32_t i = 0; i < mcount; i++) {
    ms_strbuild_printf(&e->script, "(get-value (%.*s))\n", (int)models[i].smt_sym.len, models[i].smt_sym.ptr);
  }
  ms_strbuild_append_text(&e->script, "(pop 1)\n");
}

/* Evaluates a pure user function or method inline (bounded depth), updating `self_io` for `fn var` methods. */
static SVal invoke_inline(SmtEnv *e, uint32_t callee_mod, const MsFunc *fn, SVal *self_io, bool mutating_self,
                          bool check_requires, const SVal *args, uint32_t arg_count, MsTy ret_ty) {
  if (e->call_depth >= 6) {
    e->incomplete = true;
    return (SVal){0};
  }
  const uint32_t saved_mod = e->module;
  const MsSpan saved_pc = e->pc;
  const MsSpan saved_ret = e->returned;
  const SVal saved_ret_val = e->ret_val;
  const MsTy saved_ret_ty = e->ret_ty;
  const bool saved_has_ret = e->has_ret;
  const bool saved_in_verify = e->in_verify;
  const bool saved_check_req = e->check_requires;
  const BindingList saved_locals = e->locals;

  e->module = callee_mod;
  e->pc = smt_lit("true");
  e->returned = smt_lit("false");
  e->ret_val = (SVal){0};
  e->ret_ty = ret_ty;
  e->has_ret = false;
  e->in_verify = false;
  e->check_requires = check_requires;
  e->locals = (BindingList){0};
  e->call_depth++;

  if (self_io != NULL) {
    MsName self_name = MS_NAME_EMPTY;
    if (ms_names_find(e->ctx->program->names, ms_span_of_text("self"), &self_name)) {
      bind_local(e, self_name, *self_io);
    }
  }
  for (uint32_t i = 0; i < fn->params.len && i < arg_count; i++) {
    bind_local(e, fn->params.ptr[i]->name, args[i]);
  }
  exec_stmts(e, fn->body);

  SVal result = e->has_ret ? e->ret_val : (SVal){.valid = true, .ty = ret_ty, .atom = smt_lit("0")};
  /* A Void! function without an explicit trailing return succeeds with ok(). */
  if (ms_ty_is(&e->ctx->program->types, ret_ty, MS_BUILTIN_Result)) {
    SVal ok_void = {.valid = true, .ty = ret_ty, .present = smt_lit("true")};
    ok_void.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
    *ok_void.inner = (SVal){.valid = true, .atom = smt_lit("0")};
    result = e->has_ret ? sval_ite(e, e->returned, e->ret_val, ok_void) : ok_void;
  }
  if (self_io != NULL && mutating_self) {
    MsName self_name = MS_NAME_EMPTY;
    if (ms_names_find(e->ctx->program->names, ms_span_of_text("self"), &self_name)) {
      Binding *sb = find_local(e, self_name);
      if (sb != NULL) {
        *self_io = sb->val;
      }
    }
  }

  binding_list_free(&e->locals);
  e->locals = saved_locals;
  e->module = saved_mod;
  e->pc = saved_pc;
  e->returned = saved_ret;
  e->ret_val = saved_ret_val;
  e->ret_ty = saved_ret_ty;
  e->has_ret = saved_has_ret;
  e->in_verify = saved_in_verify;
  e->check_requires = saved_check_req;
  e->call_depth--;
  return result;
}

static const MsFunc *find_fn_decl(const MsCheckProgram *p, uint32_t mod, uint32_t node) {
  const MsModule *tree = p->modules.ptr[mod].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (tree->decls[i]->kind == MS_D_FN && tree->decls[i]->id == node && !tree->decls[i]->u.fn.external) {
      return &tree->decls[i]->u.fn;
    }
  }
  return NULL;
}

static const MsExpr *find_field_default(const MsCheckProgram *p, uint32_t mod, uint32_t expr_id) {
  const MsModule *tree = p->modules.ptr[mod].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    const MsDecl *d = tree->decls[i];
    if (d->kind == MS_D_TYPE) {
      for (uint32_t f = 0; f < d->u.type.fields.len; f++) {
        if (d->u.type.fields.ptr[f]->def != NULL && d->u.type.fields.ptr[f]->def->id == expr_id) {
          return d->u.type.fields.ptr[f]->def;
        }
      }
    } else if (d->kind == MS_D_FN) {
      for (uint32_t k = 0; k < d->u.fn.params.len; k++) {
        if (d->u.fn.params.ptr[k]->def != NULL && d->u.fn.params.ptr[k]->def->id == expr_id) {
          return d->u.fn.params.ptr[k]->def;
        }
      }
    }
  }
  return NULL;
}

static SVal eval_call_arg(SmtEnv *e, const MsExpr *call_expr, const MsCall *call, uint32_t idx) {
  const MsCallArg *arg = &call->args[idx];
  if (arg->source == MS_ARG_WRITTEN) {
    for (uint32_t i = 0; i < call_expr->u.call.args.len; i++) {
      if (call_expr->u.call.args.ptr[i].value->id == arg->node.node) {
        return eval_expr(e, call_expr->u.call.args.ptr[i].value);
      }
    }
  } else if (arg->source == MS_ARG_DEFAULT) {
    const MsExpr *def = find_field_default(e->ctx->program, arg->node.module, arg->node.node);
    if (def != NULL) {
      const uint32_t saved = e->module;
      e->module = arg->node.module;
      const SVal v = eval_expr(e, def);
      e->module = saved;
      return v;
    }
  } else if (arg->source == MS_ARG_OMITTED) {
    SVal none = {.valid = true, .present = smt_lit("false")};
    none.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
    *none.inner = (SVal){.valid = true, .atom = smt_lit("0")};
    return none;
  }
  return (SVal){0};
}

static SVal eval_call(SmtEnv *e, const MsExpr *expr, MsTy res_ty) {
  const MsFacts *facts = &e->ctx->program->modules.ptr[e->module].facts;
  const MsCall *call = ms_facts_call(facts, expr->id);
  if (call == NULL) {
    return (SVal){0};
  }
  const MsVerifyIntrinsic vi = ms_verify_intrinsic(e->ctx->program, &call->callee);
  if (vi == MS_VI_GIVEN) {
    return sval_fresh(e, res_ty, (MsSpan){0}, false, 0);
  }
  if (vi == MS_VI_REQUIRE && expr->u.call.args.len == 1) {
    const SVal cond = eval_expr(e, expr->u.call.args.ptr[0].value);
    const MsName file = e->ctx->program->modules.ptr[e->module].file;
    if (cond.valid && cond.atom.len > 0) {
      const MsSpan act = smt_active(e);
      if (e->check_requires && !e->incomplete) {
        emit_vc(e, file, expr->pos, smt_lit("callee `require(...)` precondition"),
                smt_and(e, act, smt_not(e, cond.atom)), false);
      } else if (e->check_requires) {
        report_unverified(e, file, expr->pos, smt_lit("callee `require(...)` precondition"));
      }
      ms_strbuild_printf(&e->script, "(assert (=> %.*s %.*s))\n", (int)act.len, act.ptr, (int)cond.atom.len,
                         cond.atom.ptr);
    } else {
      e->incomplete = true;
      if (e->check_requires) report_unverified(e, file, expr->pos, smt_lit("callee `require(...)` precondition"));
    }
    return (SVal){.valid = true, .ty = res_ty, .atom = smt_lit("0")};
  }
  if (vi == MS_VI_PROVE && expr->u.call.args.len == 1) {
    const SVal cond = eval_expr(e, expr->u.call.args.ptr[0].value);
    const MsName file = e->ctx->program->modules.ptr[e->module].file;
    const MsSpan label = ms_message_format(e->ctx->arena, "`prove(...)` in verify \"%S\"", e->verify_name);
    if (!e->incomplete && cond.valid && cond.atom.len > 0) {
      emit_vc(e, file, expr->pos, label, smt_and(e, smt_active(e), smt_not(e, cond.atom)), false);
    } else {
      report_unverified(e, file, expr->pos, label);
    }
    return (SVal){.valid = true, .ty = res_ty, .atom = smt_lit("0")};
  }
  /* Prelude ok(...) / error(...) constructors. */
  if (call->constructor && ms_ty_is(&e->ctx->program->types, res_ty, MS_BUILTIN_Result)) {
    const MsSpan callee_text = expr->u.call.callee->kind == MS_E_NAME
                                   ? ms_names_span(e->ctx->program->names, expr->u.call.callee->u.sym)
                                   : (MsSpan){0};
    SVal out = {.valid = true, .ty = res_ty};
    out.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
    if (ms_span_is_text(callee_text, "error")) {
      out.present = smt_lit("false");
      *out.inner = (SVal){.valid = true, .atom = smt_lit("0")};
      return out;
    }
    out.present = smt_lit("true");
    *out.inner = expr->u.call.args.len == 1 ? eval_expr(e, expr->u.call.args.ptr[0].value)
                                            : (SVal){.valid = true, .atom = smt_lit("0")};
    out.valid = out.inner->valid;
    return out;
  }
  /* Struct type constructor. */
  if (call->constructor && ms_ty_kind(&e->ctx->program->types, res_ty) == MS_TY_TYPE) {
    SVal out = {.valid = true, .ty = res_ty, .field_count = call->arg_count};
    out.fields = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, call->arg_count + 1);
    for (uint32_t i = 0; i < call->arg_count; i++) {
      out.fields[i] = eval_call_arg(e, expr, call, i);
      if (!out.fields[i].valid) out.valid = false;
    }
    return out;
  }
  /* Method calls (built-in or user-defined). */
  if (expr->u.call.callee->kind == MS_E_MEMBER) {
    const MsExpr *recv_expr = expr->u.call.callee->u.member.left;
    const MsSpan mname = ms_names_span(e->ctx->program->names, expr->u.call.callee->u.member.name);
    SVal recv = eval_expr(e, recv_expr);
    const bool recv_is_res = recv.ty != MS_TY_NONE && ms_ty_is(&e->ctx->program->types, recv.ty, MS_BUILTIN_Result);
    const bool recv_is_int =
        recv.ty != MS_TY_NONE && ms_builtin_is_int((MsBuiltin)ms_ty_row(&e->ctx->program->types, recv.ty)->builtin);
    if (recv_is_res && ms_span_is_text(mname, "is_ok") && recv.valid && recv.present.len > 0) {
      return (SVal){.valid = true, .ty = res_ty, .atom = recv.present};
    }
    if (recv_is_res && ms_span_is_text(mname, "is_error") && recv.valid && recv.present.len > 0) {
      return (SVal){.valid = true, .ty = res_ty, .atom = smt_not(e, recv.present)};
    }
    if (recv_is_int && ms_span_is_text(mname, "abs") && recv.valid && recv.atom.len > 0) {
      return (SVal){.valid = true, .ty = res_ty,
                    .atom = ms_message_format(e->ctx->arena, "(ite (< %S 0) (- %S) %S)", recv.atom, recv.atom, recv.atom)};
    }
    if (recv_is_int && (ms_span_is_text(mname, "min") || ms_span_is_text(mname, "max")) && recv.valid &&
        expr->u.call.args.len == 1) {
      const SVal other = eval_expr(e, expr->u.call.args.ptr[0].value);
      if (other.valid && other.atom.len > 0) {
        const char *op = ms_span_is_text(mname, "min") ? "<" : ">";
        return (SVal){.valid = true, .ty = res_ty,
                      .atom = ms_message_format(e->ctx->arena, "(ite (%s %S %S) %S %S)", op, recv.atom, other.atom,
                                                recv.atom, other.atom)};
      }
    }
    if (call->callee.kind == MS_REF_METHOD && recv.valid) {
      const MsMethodEntry *me = ms_check_method_at(e->ctx->program, call->callee.decl.module, call->callee.decl.node);
      if (me != NULL && me->source != NULL && !me->source->func.external) {
        const uint32_t nargs = call->arg_count > 0 ? call->arg_count - 1 : 0;
        SVal *args = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, nargs + 1);
        for (uint32_t i = 0; i < nargs; i++) {
          args[i] = eval_call_arg(e, expr, call, i + 1);
        }
        SVal recv_after = recv;
        const SVal res = invoke_inline(e, me->module, &me->source->func, &recv_after, me->source->mutating, true, args,
                                       nargs, res_ty);
        if (me->source->mutating) {
          if (recv_expr->kind == MS_E_NAME) {
            Binding *lb = find_local(e, recv_expr->u.sym);
            if (lb != NULL) {
              lb->val = sval_ite(e, smt_active(e), recv_after, lb->val);
            }
          } else {
            e->incomplete = true;
          }
        }
        return res;
      }
    }
  }
  /* Direct user function call. */
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsFunc *fn = find_fn_decl(e->ctx->program, call->callee.decl.module, call->callee.decl.node);
    if (fn != NULL) {
      SVal *args = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, call->arg_count + 1);
      for (uint32_t i = 0; i < call->arg_count; i++) {
        args[i] = eval_call_arg(e, expr, call, i);
      }
      return invoke_inline(e, call->callee.decl.module, fn, NULL, false, true, args, call->arg_count, res_ty);
    }
  }
  /* Dynamic interface or opaque call: return fresh unconstrained symbolic value of `res_ty`. */
  if (call->callee.kind == MS_REF_OPERATION) {
    return sval_fresh(e, res_ty, (MsSpan){0}, false, 0);
  }
  return (SVal){0};
}

static SVal eval_expr(SmtEnv *e, const MsExpr *expr) {
  if (expr == NULL) return (SVal){0};
  const MsFacts *facts = &e->ctx->program->modules.ptr[e->module].facts;
  const MsTy ty = expr->id < facts->node_count ? ms_facts_type(facts, expr->id) : MS_TY_NONE;
  const MsConversion *conv = expr->id < facts->node_count ? ms_facts_conversion(facts, expr->id) : NULL;

  SVal out = {0};
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER: {
    MsSpan parsed = {0};
    if (smt_parse_int_lit(e, ms_names_span(e->ctx->program->names, expr->u.sym), &parsed)) {
      out = (SVal){.valid = true, .ty = ty, .atom = parsed};
    } else {
      e->incomplete = true;
    }
    break;
  }
  case MS_E_BOOL:
    out = (SVal){.valid = true, .ty = ty, .atom = smt_lit(expr->u.flag ? "true" : "false")};
    break;
  case MS_E_VOID:
    out = (SVal){.valid = true, .ty = ty, .atom = smt_lit("0")};
    break;
  case MS_E_TEXT:
    if (expr->u.text.len == 0) {
      out = (SVal){.valid = true, .ty = ty, .atom = smt_lit("\"\"")};
    } else if (expr->u.text.len == 1 && expr->u.text.ptr[0].expr == NULL) {
      out = (SVal){.valid = true, .ty = ty, .atom = smt_escape_string(e, expr->u.text.ptr[0].lit)};
    } else {
      e->incomplete = true;
    }
    break;
  case MS_E_NAME: {
    const MsSpan name = ms_names_span(e->ctx->program->names, expr->u.sym);
    if (ms_span_is_text(name, "null")) {
      out = (SVal){.valid = true, .ty = ty, .present = smt_lit("false")};
      out.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
      *out.inner = (SVal){.valid = true, .atom = smt_lit("0")};
      break;
    }
    const MsRef *ref = expr->id < facts->node_count ? ms_facts_ref(facts, expr->id) : NULL;
    if (ref != NULL && ref->kind == MS_REF_CASE) {
      out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "%u", ref->index)};
      break;
    }
    Binding *b = find_local(e, expr->u.sym);
    if (b != NULL) out = b->val;
    break;
  }
  case MS_E_MEMBER: {
    const MsRef *ref = expr->id < facts->node_count ? ms_facts_ref(facts, expr->id) : NULL;
    if (ref != NULL && ref->kind == MS_REF_CASE) {
      out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "%u", ref->index)};
      break;
    }
    const SVal left = eval_expr(e, expr->u.member.left);
    if (left.valid && left.field_count > 0) {
      const int32_t fi = field_index(e->ctx->program, left.ty, expr->u.member.name);
      if (fi >= 0 && (uint32_t)fi < left.field_count) out = left.fields[fi];
    }
    break;
  }
  case MS_E_UNARY: {
    const SVal inner = eval_expr(e, expr->u.bin.left);
    if (!inner.valid) break;
    if (expr->op == MS_U_NOT && inner.atom.len > 0) {
      out = (SVal){.valid = true, .ty = ty, .atom = smt_not(e, inner.atom)};
    } else if (expr->op == MS_U_NEG && inner.atom.len > 0) {
      out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(- %S)", inner.atom)};
    } else if (expr->op == MS_U_PLUS) {
      out = inner;
    } else if (expr->op == MS_U_TRY && inner.present.len > 0 && inner.inner != NULL) {
      const MsSpan fail_path = smt_and(e, smt_active(e), smt_not(e, inner.present));
      SVal err_val = {.valid = true, .ty = e->ret_ty, .present = smt_lit("false")};
      err_val.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
      *err_val.inner = (SVal){.valid = true, .atom = smt_lit("0")};
      e->ret_val = e->has_ret ? sval_ite(e, fail_path, err_val, e->ret_val) : err_val;
      e->has_ret = true;
      e->returned = smt_or(e, e->returned, fail_path);
      out = *inner.inner;
    }
    break;
  }
  case MS_E_BINARY: {
    const SVal l = eval_expr(e, expr->u.bin.left);
    const SVal r = eval_expr(e, expr->u.bin.right);
    if (!l.valid || !r.valid) break;
    if (expr->op == MS_B_EQ || expr->op == MS_B_NE) {
      const MsSpan eq = sval_eq(e, l, r);
      if (eq.len > 0) out = (SVal){.valid = true, .ty = ty, .atom = expr->op == MS_B_EQ ? eq : smt_not(e, eq)};
      break;
    }
    if (l.atom.len == 0 || r.atom.len == 0) break;
    if (l.ty != MS_TY_NONE && ms_ty_is(&e->ctx->program->types, l.ty, MS_BUILTIN_String)) {
      if (expr->op == MS_B_ADD) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(str.++ %S %S)", l.atom, r.atom)};
      else if (expr->op == MS_B_LT) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(str.< %S %S)", l.atom, r.atom)};
      else if (expr->op == MS_B_LE) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(str.<= %S %S)", l.atom, r.atom)};
      else if (expr->op == MS_B_GT) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(str.< %S %S)", r.atom, l.atom)};
      else if (expr->op == MS_B_GE) out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(str.<= %S %S)", r.atom, l.atom)};
      else e->incomplete = true;
      break;
    }
    if (expr->op == MS_B_DIV) { out = (SVal){.valid = true, .ty = ty, .atom = smt_trunc_div(e, l.atom, r.atom)}; break; }
    if (expr->op == MS_B_REM) { out = (SVal){.valid = true, .ty = ty, .atom = smt_trunc_rem(e, l.atom, r.atom)}; break; }
    const char *op = expr->op == MS_B_AND ? "and" : expr->op == MS_B_OR ? "or"
                     : expr->op == MS_B_LT ? "<" : expr->op == MS_B_LE ? "<="
                     : expr->op == MS_B_GT ? ">" : expr->op == MS_B_GE ? ">="
                     : expr->op == MS_B_ADD ? "+" : expr->op == MS_B_SUB ? "-"
                     : expr->op == MS_B_MUL ? "*" : NULL;
    if (op != NULL) {
      out = (SVal){.valid = true, .ty = ty, .atom = ms_message_format(e->ctx->arena, "(%s %S %S)", op, l.atom, r.atom)};
    }
    break;
  }
  case MS_E_CALL:
    out = eval_call(e, expr, ty);
    break;
  case MS_E_MATCH: {
    const SVal scrut = eval_expr(e, expr->u.match.scrutinee);
    if (!scrut.valid || scrut.atom.len == 0) break;
    SVal acc = {0};
    bool has_acc = false;
    for (uint32_t i = expr->u.match.arms.len; i > 0; i--) {
      const MsArm *arm = expr->u.match.arms.ptr[i - 1];
      if (arm->value == NULL) continue;
      const SVal val = eval_expr(e, arm->value);
      if (!val.valid) {
        has_acc = false;
        break;
      }
      if (!has_acc || arm->path == NULL) {
        acc = val;
        has_acc = true;
        continue;
      }
      const SVal pat = eval_expr(e, arm->path);
      if (!pat.valid || pat.atom.len == 0) {
        acc = val;
        continue;
      }
      const MsSpan cond = ms_message_format(e->ctx->arena, "(= %S %S)", scrut.atom, pat.atom);
      acc = sval_ite(e, cond, val, acc);
    }
    if (has_acc) out = acc;
    break;
  }
  default: break;
  }

  if (out.valid && conv != NULL && conv->kind == MS_CONV_OPTIONAL_WRAP && out.present.len == 0) {
    SVal wrapped = {.valid = true, .ty = conv->to, .present = smt_lit("true")};
    wrapped.inner = MS_ARENA_NEW(e->ctx->arena, SVal);
    *wrapped.inner = out;
    out = wrapped;
  }
  return out;
}

static void exec_stmt(SmtEnv *e, const MsStmt *stmt) {
  const MsFacts *facts = &e->ctx->program->modules.ptr[e->module].facts;
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_BIND: {
    if (stmt->u.bind.pattern->kind != MS_P_NAME) { e->incomplete = true; break; }
    const MsName bname = stmt->u.bind.pattern->u.name;
    const MsSpan label = ms_names_span(e->ctx->program->names, bname);
    if (stmt->u.bind.value->kind == MS_E_CALL && stmt->u.bind.value->id < facts->node_count) {
      const MsCall *call = ms_facts_call(facts, stmt->u.bind.value->id);
      if (call != NULL && ms_verify_intrinsic(e->ctx->program, &call->callee) == MS_VI_GIVEN) {
        bind_local(e, bname, sval_fresh(e, ms_facts_type(facts, stmt->u.bind.value->id), label, true, 0));
        break;
      }
    }
    bind_local(e, bname, eval_expr(e, stmt->u.bind.value));
    break;
  }
  case MS_S_ASSIGN: {
    /* Note: parse_bind.c already desugars `x op= e` so `stmt->u.assign.value` IS `x op e`. */
    const SVal rhs = eval_expr(e, stmt->u.assign.value);
    if (!rhs.valid) { e->incomplete = true; break; }
    const MsSpan act = smt_active(e);
    if (!stmt->u.assign.member_target) {
      Binding *b = find_local(e, stmt->u.assign.name);
      if (b == NULL || !b->val.valid) { e->incomplete = true; break; }
      b->val = sval_ite(e, act, rhs, b->val);
    } else if (stmt->u.assign.target->kind == MS_E_MEMBER && stmt->u.assign.target->u.member.left->kind == MS_E_NAME) {
      Binding *b = find_local(e, stmt->u.assign.target->u.member.left->u.sym);
      const int32_t fi = (b != NULL && b->val.valid) ? field_index(e->ctx->program, b->val.ty, stmt->u.assign.target->u.member.name) : -1;
      if (fi < 0 || (uint32_t)fi >= b->val.field_count) { e->incomplete = true; break; }
      SVal *copy = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, b->val.field_count);
      for (uint32_t i = 0; i < b->val.field_count; i++) copy[i] = b->val.fields[i];
      copy[fi] = sval_ite(e, act, rhs, b->val.fields[fi]);
      b->val.fields = copy;
    } else {
      e->incomplete = true;
    }
    break;
  }
  case MS_S_CALL:
    (void)eval_expr(e, stmt->u.expr);
    break;
  case MS_S_RETURN: {
    const MsSpan act = smt_active(e);
    if (stmt->u.expr != NULL) {
      const SVal val = eval_expr(e, stmt->u.expr);
      if (val.valid) {
        e->ret_val = e->has_ret ? sval_ite(e, act, val, e->ret_val) : val;
        e->has_ret = true;
      } else { e->incomplete = true; }
    }
    e->returned = smt_or(e, e->returned, act);
    break;
  }
  case MS_S_IF: {
    const SVal cond = eval_expr(e, stmt->u.branch.cond);
    if (!cond.valid || cond.atom.len == 0) { e->incomplete = true; break; }
    const MsSpan saved_pc = e->pc;
    const size_t saved_locals = e->locals.len;
    e->pc = smt_and(e, saved_pc, cond.atom);
    exec_stmts(e, stmt->u.branch.body);
    e->locals.len = saved_locals;
    if (stmt->u.branch.else_body.len > 0) {
      e->pc = smt_and(e, saved_pc, smt_not(e, cond.atom));
      exec_stmts(e, stmt->u.branch.else_body);
      e->locals.len = saved_locals;
    }
    e->pc = saved_pc;
    break;
  }
  default:
    e->incomplete = true;
    break;
  }
}

static void exec_stmts(SmtEnv *e, MsStmts stmts) {
  for (uint32_t i = 0; i < stmts.len; i++) exec_stmt(e, stmts.ptr[i]);
}

static void reset_scope(SmtEnv *e, uint32_t module) {
  e->module = module;
  e->locals.len = 0;
  e->models.len = 0;
  e->pc = smt_lit("true");
  e->returned = smt_lit("false");
  e->ret_val = (SVal){0};
  e->ret_ty = MS_TY_NONE;
  e->has_ret = false;
  e->check_requires = false;
  e->incomplete = false;
}

static void encode_verify_block(SmtEnv *e, uint32_t module, const MsDecl *decl) {
  ms_strbuild_append_text(&e->script, "(push 1)\n");
  reset_scope(e, module);
  e->in_verify = true;
  e->verify_name = decl->u.test.name;
  exec_stmts(e, decl->u.test.body);
  /* Vacuity check: assumptions in the verify block must be satisfiable. */
  const MsSpan vac_label = ms_message_format(e->ctx->arena, "verify \"%S\"", decl->u.test.name);
  emit_vc(e, e->ctx->program->modules.ptr[module].file, decl->pos, vac_label, smt_lit("true"), true);
  ms_strbuild_append_text(&e->script, "(pop 1)\n");
}

static void encode_type_laws(SmtEnv *e, const MsTypeLaw *law) {
  const MsCheckProgram *p = e->ctx->program;
  MsStrBuild ty_name = ms_strbuild_new();
  ms_ty_show(&ty_name, p->names, &p->types, law->ty);
  const MsSpan tname = ms_arena_copy(e->ctx->arena, ms_strbuild_span(&ty_name));
  ms_strbuild_free(&ty_name);

  if (law->invariant != NULL) {
    /* Vacuity check: T.invariant() must be satisfiable. */
    ms_strbuild_append_text(&e->script, "(push 1)\n");
    reset_scope(e, law->invariant->module);
    SVal s = sval_fresh(e, law->ty, smt_lit("self"), false, 0);
    const MsName inv_file = p->modules.ptr[law->invariant->module].file;
    const MsSpan inv_lbl = ms_message_format(e->ctx->arena, "`%S.invariant()`", tname);
    if (s.valid) {
      const SVal inv = invoke_inline(e, law->invariant->module, &law->invariant->source->func, &s, false, false, NULL,
                                     0, ms_ty_result(&p->types, law->invariant->ty));
      if (!e->incomplete && inv.valid && inv.atom.len > 0) {
        ms_strbuild_printf(&e->script, "(assert %.*s)\n", (int)inv.atom.len, inv.atom.ptr);
        emit_vc(e, inv_file, law->invariant->source->pos, inv_lbl, smt_lit("true"), true);
      } else { report_unverified(e, inv_file, law->invariant->source->pos, inv_lbl); }
    } else { report_unverified(e, inv_file, law->invariant->source->pos, inv_lbl); }
    ms_strbuild_append_text(&e->script, "(pop 1)\n");
  }

  /* For every `fn var T.*` method, verify invariant preservation and transition law on exit. */
  for (size_t i = 0; i < p->methods.len; i++) {
    const MsMethodEntry *m = &p->methods.ptr[i];
    if (m->module >= p->user_modules || m->source == NULL || !m->source->mutating || m->source->func.external) continue;
    const MsTyRow *recv = ms_ty_row(&p->types, m->receiver);
    if (recv->kind != MS_TY_TYPE || recv->def != law->def) continue;
    ms_strbuild_append_text(&e->script, "(push 1)\n");
    reset_scope(e, m->module);
    const MsName mfile = p->modules.ptr[m->module].file;
    const MsSpan mname = ms_names_span(p->names, m->name);
    const MsSpan m_lbl = ms_message_format(e->ctx->arena, "`%S.%S`", tname, mname);
    SVal self_in = sval_fresh(e, law->ty, smt_lit("self"), true, 0);
    if (!self_in.valid) {
      report_unverified(e, mfile, m->source->pos, m_lbl);
      ms_strbuild_append_text(&e->script, "(pop 1)\n");
      continue;
    }
    if (law->invariant != NULL) {
      SVal tmp = self_in;
      const SVal inv_in = invoke_inline(e, law->invariant->module, &law->invariant->source->func, &tmp, false, false,
                                        NULL, 0, ms_ty_result(&p->types, law->invariant->ty));
      if (inv_in.valid && inv_in.atom.len > 0) {
        ms_strbuild_printf(&e->script, "(assert %.*s)\n", (int)inv_in.atom.len, inv_in.atom.ptr);
      }
    }
    const uint32_t np = m->source->func.params.len;
    SVal *args = MS_ARENA_NEW_ARRAY(e->ctx->arena, SVal, np + 1);
    bool args_ok = true;
    for (uint32_t k = 0; k < np; k++) {
      const MsParam *param = m->source->func.params.ptr[k];
      const MsTy pty = k < ms_ty_param_count(&p->types, m->ty) ? ms_ty_params(&p->types, m->ty)[k].ty : MS_TY_NONE;
      args[k] = sval_fresh(e, pty, ms_names_span(p->names, param->name), true, 0);
      if (!args[k].valid) args_ok = false;
    }
    if (!args_ok) {
      report_unverified(e, mfile, m->source->pos, m_lbl);
      ms_strbuild_append_text(&e->script, "(pop 1)\n");
      continue;
    }
    SVal self_out = self_in;
    (void)invoke_inline(e, m->module, &m->source->func, &self_out, true, false, args, np, ms_ty_result(&p->types, m->ty));
    if (!e->incomplete) {
      if (law->invariant != NULL) {
        SVal tmp = self_out;
        const MsSpan lbl = ms_message_format(e->ctx->arena, "`%S.invariant()` on exit of `%S.%S`", tname, tname, mname);
        const SVal inv_out = invoke_inline(e, law->invariant->module, &law->invariant->source->func, &tmp, false, false, NULL, 0,
                                           ms_ty_result(&p->types, law->invariant->ty));
        if (!e->incomplete && inv_out.valid && inv_out.atom.len > 0) emit_vc(e, mfile, m->source->pos, lbl, smt_not(e, inv_out.atom), false);
        else report_unverified(e, mfile, m->source->pos, lbl);
      }
      if (law->transition != NULL) {
        SVal tmp_in = self_in;
        const MsSpan lbl = ms_message_format(e->ctx->arena, "`%S.transition(next)` on exit of `%S.%S`", tname, tname, mname);
        const SVal trans = invoke_inline(e, law->transition->module, &law->transition->source->func, &tmp_in, false, false,
                                         &self_out, 1, ms_ty_result(&p->types, law->transition->ty));
        if (!e->incomplete && trans.valid && trans.atom.len > 0) emit_vc(e, mfile, m->source->pos, lbl, smt_not(e, trans.atom), false);
        else report_unverified(e, mfile, m->source->pos, lbl);
      }
    } else { report_unverified(e, mfile, m->source->pos, m_lbl); }
    ms_strbuild_append_text(&e->script, "(pop 1)\n");
  }
}

void ms_verify_run_smt(VerifyCtx *ctx) {
  SmtEnv e = {.ctx = ctx, .script = ms_strbuild_new()};
  ms_strbuild_append_text(&e.script, "(set-option :rlimit 2000000)\n");
  for (size_t i = 0; i < ctx->laws.len; i++) encode_type_laws(&e, &ctx->laws.ptr[i]);
  for (uint32_t m = 0; m < ctx->program->user_modules; m++) {
    const MsModule *tree = ctx->program->modules.ptr[m].tree;
    for (uint32_t d = 0; d < tree->ndecls; d++) {
      if (tree->decls[d]->kind == MS_D_TEST && tree->decls[d]->u.test.verify) encode_verify_block(&e, m, tree->decls[d]);
    }
  }
  ms_verify_execute_z3(ctx, ms_strbuild_span(&e.script), e.vcs.ptr, (uint32_t)e.vcs.len);
  ms_strbuild_free(&e.script);
  binding_list_free(&e.locals);
  model_list_free(&e.models);
  vc_list_free(&e.vcs);
}
