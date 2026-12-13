/* compiler/check/match.c: `match` expressions, opaque checks, `?`/Result checks, and flow narrowing. */
#include "compiler/check/body.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"

#include <stdarg.h>

typedef struct ArmState {
  const MsExpr *match;
  MsTy scrutinee;
  bool contract, literal, report, wildcard, discarded, unknown_case;
  uint32_t index, seen_len, case_count;
  MsName *seen;
} ArmState;

typedef struct ArmScope { MsLocal *locals; size_t count; } ArmScope;

static const MsTyCase *arm_case(Body *body, const MsExpr *path, MsTy scrutinee, uint32_t *index) {
  if (path == NULL || (path->kind != MS_E_MEMBER && path->kind != MS_E_NAME)) return NULL;
  return body_case_of(body, scrutinee, path->kind == MS_E_MEMBER ? path->u.member.name : path->u.sym, index);
}

static MsTy payload(Body *body, MsTy scrutinee, const MsTyCase *kase, uint32_t at) {
  if (at >= kase->fields.len) return MS_TY_NONE;
  const MsTyRow *row = ms_ty_row(&body->program->types, scrutinee);
  const MsDef *def = body_def(body, scrutinee);
  return def == NULL || def->variables.len != row->arg_count
             ? kase->fields.ptr[at].ty
             : ms_ty_subst(&body->program->types, kase->fields.ptr[at].ty, def->variables.ptr,
                           ms_ty_args(&body->program->types, scrutinee), row->arg_count);
}

static MsTy bare_payload(const Body *body, const MsArm *arm, MsTy scrutinee) {
  return arm->bare ? ms_ty_unwrap_nullable(&body->program->types, scrutinee) : MS_TY_NONE;
}

static bool state_seen(const ArmState *s, MsName name) {
  for (uint32_t i = 0; i < s->seen_len; i++) if (s->seen[i] == name) return true;
  return false;
}

static void state_add(ArmState *s, MsName name) {
  if (!state_seen(s, name)) s->seen[s->seen_len++] = name;
}

static MsName path_name(const MsExpr *p) {
  return p == NULL ? MS_NAME_EMPTY : p->kind == MS_E_MEMBER ? p->u.member.name : p->kind == MS_E_NAME ? p->u.sym : MS_NAME_EMPTY;
}

static bool is_wildcard_name(const Body *body, const MsExpr *path) {
  return path != NULL && path->kind == MS_E_NAME &&
         ms_span_is_text(ms_names_span(body->program->names, path->u.sym), "_");
}

static bool qualifier_matches(Body *body, const MsExpr *left, MsTy matched) {
  const bool applied = left->kind == MS_E_APPLY && (left->u.apply.left->kind == MS_E_NAME || left->u.apply.left->kind == MS_E_MEMBER) &&
                       left->u.apply.types.len != 0;
  const MsExpr *named = applied ? left->u.apply.left : left;
  const MsSymbol *sym = NULL;
  if (named->kind == MS_E_NAME) {
    sym = body_find_local(body, named->u.sym) == NULL ? body_find_symbol(body, named->u.sym) : NULL;
  } else if (named->kind == MS_E_MEMBER) {
    if (!body_find_namespace_member(body, named->u.member.left, named->u.member.name, named->pos, false, &sym)) return true;
  } else return true;
  if (sym == NULL || sym->kind != MS_SYMBOL_TYPE || sym->ty == MS_TY_NONE) return false;
  body_set_ref(body, named->id, body_symbol_ref(body, sym));
  MsTyTable *types = &body->program->types;
  if (!applied) return ms_ty_row(types, sym->ty)->id == ms_ty_row(types, matched)->id;
  MsTyList args = {0};
  const bool fits = body_resolve_head_args(body, left, sym, &args);
  const MsTy qualified = fits ? resolver_apply(body->program, sym->ty, args.ptr, args.len) : MS_TY_NONE;
  ms_ty_list_free(&args);
  return !fits || qualified == matched; /* extra arguments are already reported */
}

static void report_unknown_arm(Body *body, const MsArm *arm, MsName name, MsTy scrutinee) {
  MsCheckProgram *program = body->program;
  const MsDef *def = body_def(body, scrutinee);
  MsSpanList names = {0};
  for (size_t i = 0; def != NULL && i < def->cases.len; i++) {
    ms_span_list_push(&names, ms_names_span(program->names, def->cases.ptr[i].name));
  }
  const MsSpan text = ms_names_span(program->names, name);
  const MsName owner = ms_ty_row(&program->types, scrutinee)->name;
  MsStrBuild out = ms_strbuild_new();
  MsCode code = MS_CHECK_RESOLUTION;
  const bool upper = text.len != 0 && text.ptr[0] >= 'A' && text.ptr[0] <= 'Z';
  if (arm->bare) {
    ms_check_appendf(program, &out,
                     "'%N' is not a case of %N; a lone lowercase name binds a nullable's payload, but this is not a nullable; use '_' for a catch-all arm, or one of the cases: ",
                     arm->bindings.ptr[0].name, owner);
    ms_suggest_list(&out, &names, 12);
  } else if (text.len == 0) {
    ms_check_appendf(program, &out,
                     "a literal pattern cannot match %N; literals match only Int, String or Bool, so match one of the cases: ", owner);
    ms_suggest_list(&out, &names, 12);
  } else if (arm->bindings.len == 0 && !upper) {
    ms_check_appendf(program, &out, "'%S' is not a case of %N; use '_' for a catch-all arm (it cannot bind a name); cases: ", text, owner);
    ms_suggest_list(&out, &names, 12);
  } else {
    code = MS_CODE(2001, 4);
    ms_check_appendf(program, &out, "unknown case %S of %N; cases: ", text, owner);
    ms_suggest_list(&out, &names, 12);
    (void)ms_suggest_did_you_mean(&out, text, &names);
  }
  ms_check_report(program, body->module, arm->pos, code, ms_strbuild_finish(&out));
  ms_span_list_free(&names);
}

static void check_alternative_arm(Body *body, ArmState *state, const MsArm *arm) {
  MsCheckProgram *program = body->program;
  const MsTyTable *types = &program->types;
  const bool opt_bind = arm->bare && ms_ty_is(types, state->scrutinee, MS_BUILTIN_Nullable);
  const MsName some = ms_names_intern(program->names, ms_span_of_text("some"));
  const MsName name = opt_bind ? some : path_name(arm->path);
  const size_t bindings = arm->bare && !opt_bind ? 0 : arm->bindings.len;
  const MsSpan text = ms_names_span(program->names, name);
  if (ms_span_is_text(text, "_")) {
    if (state->wildcard || state->index != state->match->u.match.arms.len - 1 || state->seen_len == state->case_count) {
      ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                       "unreachable wildcard or wildcard is not last; keep one '_' arm at the end, and only when cases remain");
    }
    state->wildcard = true;
    return;
  }
  if (arm->path != NULL && arm->path->kind == MS_E_MEMBER && ms_ty_is(types, state->scrutinee, MS_BUILTIN_Result)) {
    ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                     "a result has no qualified cases; match it with bare ok(value) and error(cause) arms");
  } else if (arm->path != NULL && arm->path->kind == MS_E_MEMBER && !qualifier_matches(body, arm->path->u.member.left, state->scrutinee)) {
    ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                     ms_ty_is(types, state->scrutinee, MS_BUILTIN_Nullable)
                         ? "a nullable has no qualified cases; match its value with a bare name and its absence with null"
                         : "pattern belongs to a different alternative; qualify arms with the matched type, %N.<case>",
                     ms_ty_row(types, state->scrutinee)->name);
  }
  uint32_t at = 0;
  const MsTyCase *kase = body_case_of(body, state->scrutinee, name, &at);
  if (kase == NULL) { state->unknown_case = true; report_unknown_arm(body, arm, name, state->scrutinee); }
  if (state_seen(state, name) || state->wildcard) {
    ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                     "duplicate or unreachable case %S; each case may be matched once and before any '_' arm", text);
  }
  state_add(state, name);
  if (kase != NULL && kase->fields.len != bindings) {
    ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                     "case payload arity mismatch; %S has %zu payload fields, found %zu bindings (use _ to ignore one)",
                     text, (size_t)kase->fields.len, bindings);
  }
}

static MsName literal_key(Body *body, const MsExpr *path) {
  MsNames *names = body->program->names;
  if (path == NULL) return MS_NAME_EMPTY;
  if (path->kind == MS_E_NUMBER) {
    uint8_t byte_val = 0;
    if (ms_decode_byte_literal(ms_names_span(names, path->u.sym), &byte_val)) {
      char buf[4];
      size_t n = 0;
      if (byte_val >= 100) buf[n++] = (char)('0' + byte_val / 100);
      if (byte_val >= 10) buf[n++] = (char)('0' + (byte_val / 10) % 10);
      buf[n++] = (char)('0' + byte_val % 10);
      return ms_names_intern(names, (MsSpan){(const uint8_t *)buf, n});
    }
    return path->u.sym;
  }
  if (path->kind == MS_E_BOOL) return ms_names_intern(names, ms_span_of_text(path->u.flag ? "true" : "false"));
  if (path->kind == MS_E_TEXT && path->u.text.len == 1 && path->u.text.ptr[0].expr == NULL) {
    MsStrBuild key = ms_strbuild_new();
    ms_strbuild_append_text(&key, "\"");
    ms_strbuild_append(&key, path->u.text.ptr[0].lit);
    ms_strbuild_append_text(&key, "\"");
    const MsName name = ms_names_intern(names, ms_strbuild_span(&key));
    ms_strbuild_free(&key);
    return name;
  }
  if (path->kind == MS_E_UNARY && path->op == MS_U_NEG && path->u.bin.left->kind == MS_E_NUMBER) {
    const MsSpan digits = ms_names_span(names, path->u.bin.left->u.sym);
    bool zero = true;
    for (size_t i = 0; i < digits.len; i++) zero = zero && digits.ptr[i] == '0';
    MsStrBuild key = ms_strbuild_new();
    ms_strbuild_append_text(&key, zero ? "0" : "-");
    if (!zero) ms_strbuild_append(&key, digits);
    const MsName name = ms_names_intern(names, ms_strbuild_span(&key));
    ms_strbuild_free(&key);
    return name;
  }
  return MS_NAME_EMPTY;
}

static void check_literal_arm(Body *body, ArmState *state, const MsArm *arm) {
  MsCheckProgram *program = body->program;
  const bool bools = ms_ty_is(&program->types, state->scrutinee, MS_BUILTIN_Bool);
  if (is_wildcard_name(body, arm->path)) {
    const MsName yes = ms_names_intern(program->names, ms_span_of_text("true"));
    const MsName no = ms_names_intern(program->names, ms_span_of_text("false"));
    if (state->wildcard || state->index != state->match->u.match.arms.len - 1 ||
        (bools && state_seen(state, yes) && state_seen(state, no))) {
      ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                       "unreachable wildcard or wildcard is not last; keep one '_' arm at the end, and only when values remain");
    }
    state->wildcard = true;
  } else {
    const MsName key = literal_key(body, arm->path);
    if (key != MS_NAME_EMPTY) {
      (void)body_expr(body, arm->path, state->scrutinee);
      if (state_seen(state, key) || state->wildcard) {
        ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                         "duplicate or unreachable pattern %N; each value may be matched once and before any '_' arm", key);
      }
      state_add(state, key);
    } else {
      ms_check_reportf(program, body->module, arm->pos, MS_CODE(3070, 0),
                       "a match on %T takes literal arms such as 1, \"text\" or true, and a final '_ => ...' arm; to bind or compare computed values use if/else",
                       state->scrutinee);
    }
  }
  if (arm->bindings.len != 0) {
    ms_check_reportf(program, body->module, arm->pos, MS_CODE(3070, 0), "a literal arm has no payload to bind");
  }
}

static void check_contract_arm(Body *body, ArmState *state, const MsArm *arm) {
  MsCheckProgram *program = body->program;
  MsTyTable *types = &program->types;
  if (is_wildcard_name(body, arm->path)) {
    if (state->wildcard || state->index != state->match->u.match.arms.len - 1) {
      ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                       "wildcard must appear once and be last; keep a single '_' arm at the end");
    }
    state->wildcard = true;
    return;
  }
  const MsExpr *path = arm->path;
  const bool applied = path != NULL && path->kind == MS_E_APPLY && path->u.apply.left->kind == MS_E_NAME && path->u.apply.types.len != 0;
  const MsExpr *named = applied ? path->u.apply.left : path;
  const MsSymbol *sym = named != NULL && named->kind == MS_E_NAME && body_find_local(body, named->u.sym) == NULL
                            ? body_find_symbol(body, named->u.sym) : NULL;
  MsTy target = sym != NULL && sym->kind == MS_SYMBOL_TYPE ? sym->ty : MS_TY_NONE;
  const MsTyKind kind = target == MS_TY_NONE ? MS_TY_INVALID : ms_ty_kind(types, target);
  if (kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE) {
    const MsDef *def = body_def(body, target);
    if (def != NULL && def->variables.len > 0 && !applied) {
      ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                       "concrete type pattern requires explicit type arguments; write e.g. Box[Int]");
    } else if (applied) {
      MsTyList args = {0};
      body_resolve_type_args(body, path->u.apply.types.ptr, path->u.apply.types.len, &args);
      target = resolver_apply(program, target, args.ptr, args.len);
      ms_ty_list_free(&args);
    }
    if (!ms_check_implements(program, target, state->scrutinee)) {
      ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE, "%T does not implement %T", target, state->scrutinee);
    }
    if (state_seen(state, (MsName)target) || state->wildcard) {
      ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                       "duplicate or unreachable concrete type pattern; match each type once and before '_'");
    }
    state_add(state, (MsName)target);
  } else {
    ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                     "contract pattern requires a concrete type or enum; name an implementing type like Circle, or use '_'");
  }
  if (arm->bare || arm->bindings.len != 1) {
    ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                     "concrete type pattern requires exactly one receiver binding; write 'Type(name) => ...' or 'Type(_) => ...'");
  }
}

static void check_arm(Body *body, ArmState *state, const MsArm *arm) {
  if (!state->report) {
    if (state->literal && literal_key(body, arm->path) != MS_NAME_EMPTY) (void)body_expr(body, arm->path, state->scrutinee);
    return;
  }
  if (state->contract) check_contract_arm(body, state, arm);
  else if (state->literal) check_literal_arm(body, state, arm);
  else check_alternative_arm(body, state, arm);
}

static MsTy contract_arm_type(Body *body, const MsArm *arm, MsTy scrutinee) {
  if (arm->path == NULL || arm->path->kind != MS_E_NAME ||
      ms_ty_kind(&body->program->types, scrutinee) != MS_TY_CONTRACT || arm->bindings.len != 1) return MS_TY_NONE;
  const MsSymbol *sym = body_find_symbol(body, arm->path->u.sym);
  return sym != NULL && sym->kind == MS_SYMBOL_TYPE ? sym->ty : MS_TY_NONE;
}

static ArmScope arm_statements(Body *body, const MsArm *arm, MsTy scrutinee, ArmState *state) {
  check_arm(body, state, arm);
  const size_t mark = body_scope_mark(body);
  body->depth++;
  uint32_t index = 0;
  const MsTyCase *kase = arm_case(body, arm->path, scrutinee, &index);
  if (kase != NULL) {
    body_set_ref(body, arm->id, (MsRef){.kind = MS_REF_CASE, .index = index, .local = body->next_local, .owner = scrutinee});
  } else if (bare_payload(body, arm, scrutinee) != MS_TY_NONE) {
    body_set_ref(body, arm->id, (MsRef){.kind = MS_REF_CASE, .index = 1, .local = body->next_local, .owner = scrutinee});
  }
  const MsTy concrete = kase == NULL ? contract_arm_type(body, arm, scrutinee) : MS_TY_NONE;
  if (concrete != MS_TY_NONE) {
    body_set_ref(body, arm->id, (MsRef){.kind = MS_REF_TYPE, .local = body->next_local, .owner = scrutinee});
    body_set_type(body, arm->id, concrete);
  }
  const uint32_t declared = arm->bare && kase != NULL ? 0 : arm->bindings.len;
  for (uint32_t at = 0; at < declared; at++) {
    const MsTy ty = concrete != MS_TY_NONE ? concrete : kase != NULL ? payload(body, scrutinee, kase, at) : bare_payload(body, arm, scrutinee);
    (void)body_declare(body, arm->bindings.ptr[at].name, ty, MS_REF_LOCAL, false, arm->bindings.ptr[at].id, arm->pos);
    body_set_type(body, arm->bindings.ptr[at].id, ty);
    if (state->literal && arm->bare) ms_local_list_last(&body->locals)->rejected = true;
  }
  body_statements(body, arm->body);
  ArmScope kept = {.count = body->locals.len - mark,
                   .locals = MS_ARENA_NEW_ARRAY(&body->program->arena, MsLocal, body->locals.len - mark + 1)};
  for (size_t at = 0; at < kept.count; at++) kept.locals[at] = body->locals.ptr[mark + at];
  body->depth--;
  body_scope_reset(body, mark);
  return kept;
}

static MsTy arm_value(Body *body, const MsArm *arm, const ArmScope *kept, MsTy expected, const ArmState *state) {
  const size_t mark = body_scope_mark(body);
  body->depth++;
  for (size_t at = 0; at < kept->count; at++) body_push_local(body, kept->locals[at]);
  const bool settled = expected != MS_TY_NONE && !state->discarded && !body_has_foreign_variable(body, expected);
  const MsTy value = arm->value == NULL ? MS_TY_NONE
                     : settled ? body_expect(body, arm->value, expected, (Context){0})
                               : body_expr(body, arm->value, expected);
  body->depth--;
  body_scope_reset(body, mark);
  return value;
}

static bool check_scrutinee(Body *body, const MsExpr *expr, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  const MsTyKind kind = (MsTyKind)ms_ty_kind(types, ty);
  const bool bad = ty != MS_TY_NONE && !ms_ty_has_variable(types, ty) && !ms_ty_is(types, ty, MS_BUILTIN_Never) &&
                   kind != MS_TY_ALTERNATIVE && kind != MS_TY_CONTRACT && kind != MS_TY_INVALID &&
                   !ms_ty_is(types, ty, MS_BUILTIN_Int) && !ms_ty_is(types, ty, MS_BUILTIN_UInt8) &&
                   !ms_ty_is(types, ty, MS_BUILTIN_String) && !ms_ty_is(types, ty, MS_BUILTIN_Bool);
  if (body->quiet || !bad) return false;
  ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                   "match requires an alternative, contract view, Int, String or Bool, found %T; match on a type with cases, or use if/else", ty);
  return true;
}

static void check_exhaustive(Body *body, const MsExpr *expr, MsTy scrutinee) {
  const MsDef *def = body_def(body, scrutinee);
  MsCheckProgram *program = body->program;
  if (body->quiet || def == NULL || def->kind != MS_TY_ALTERNATIVE ||
      ms_ty_kind(&program->types, scrutinee) != MS_TY_ALTERNATIVE) return;
  const MsDecl *home = program->symbols.ptr[def->symbol].decl;
  if (home == NULL || home->kind != MS_D_ENUM) return;
  uint8_t *seen = MS_ARENA_NEW_ARRAY(&body->program->arena, uint8_t, def->cases.len + 1);
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    uint32_t at = 0;
    if (is_wildcard_name(body, arm->path)) return;
    if (arm->bare && ms_ty_is(&program->types, scrutinee, MS_BUILTIN_Nullable)) {
      for (uint32_t k = 0; k < def->cases.len; k++) {
        if (ms_span_is_text(ms_names_span(program->names, def->cases.ptr[k].name), "some")) seen[k] = 1;
      }
      continue;
    }
    if (arm_case(body, arm->path, scrutinee, &at) == NULL) return;
    seen[at] = 1;
  }
  MsSpanList names = {0};
  MsStrBuild arms = ms_strbuild_new();
  size_t shown = 0;
  for (size_t i = 0; i < def->cases.len; i++) {
    if (seen[i]) continue;
    const MsTyCase *k = &def->cases.ptr[i];
    ms_span_list_push(&names, ms_names_span(program->names, k->name));
    if (shown++ >= 12) continue;
    ms_strbuild_append_text(&arms, shown > 1 ? ", '" : "'");
    ms_strbuild_append(&arms, ms_names_span(program->names, k->name));
    for (size_t f = 0; f < k->fields.len; f++) {
      ms_strbuild_append_text(&arms, f == 0 ? "(" : ", ");
      ms_strbuild_append(&arms, ms_names_span(program->names, k->fields.ptr[f].name));
    }
    ms_strbuild_append_text(&arms, k->fields.len != 0 ? ") => ...'" : " => ...'");
  }
  if (names.len != 0) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "non-exhaustive match; missing cases: ");
    ms_suggest_list(&text, &names, 12);
    ms_check_appendf(program, &text, ", or add a final '_ => ...' arm; add the arms %S%s",
                     ms_strbuild_span(&arms), names.len > 12 ? ", ..." : "");
    ms_check_report(program, body->module, expr->pos, MS_CODE(3050, 1), ms_strbuild_finish(&text));
  }
  ms_strbuild_free(&arms);
  ms_span_list_free(&names);
}

MsTy body_match(Body *body, const MsExpr *expr, MsTy expected) {
  const MsTy scrutinee = body_expr(body, expr->u.match.scrutinee, MS_TY_NONE);
  const bool outer_quiet = body->quiet;
  body->quiet = check_scrutinee(body, expr, scrutinee) || outer_quiet;
  const MsTyTable *types = &body->program->types;
  const bool alternative = ms_ty_kind(types, scrutinee) == MS_TY_ALTERNATIVE;
  if (alternative) (void)body_opaque_deniedf(body, expr->pos, scrutinee, MS_CHECK_TYPE, "its cases cannot be matched here");
  const MsDef *def = alternative ? body_def(body, scrutinee) : NULL;
  ArmState state = {
      .match = expr, .scrutinee = scrutinee, .discarded = body->statement_match == expr,
      .contract = ms_ty_kind(types, scrutinee) == MS_TY_CONTRACT,
      .literal = scrutinee != MS_TY_NONE && (ms_ty_is(types, scrutinee, MS_BUILTIN_Int) ||
                                             ms_ty_is(types, scrutinee, MS_BUILTIN_UInt8) ||
                                             ms_ty_is(types, scrutinee, MS_BUILTIN_String) ||
                                             ms_ty_is(types, scrutinee, MS_BUILTIN_Bool)),
      .case_count = def == NULL ? 0 : (uint32_t)def->cases.len,
      .seen = MS_ARENA_NEW_ARRAY(&body->program->arena, MsName, expr->u.match.arms.len + 1),
  };
  state.report = !body->quiet && (state.literal || def != NULL || state.contract);
  MsTy result = expected != MS_TY_NONE && body_has_foreign_variable(body, expected) ? MS_TY_NONE : expected;
  ArmScope *kept = MS_ARENA_NEW_ARRAY(&body->program->arena, ArmScope, expr->u.match.arms.len + 1);
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    state.index = i;
    kept[i] = arm_statements(body, expr->u.match.arms.ptr[i], scrutinee, &state);
  }
  if (state.report && state.literal) {
    const MsName yes = ms_names_intern(body->program->names, ms_span_of_text("true"));
    const MsName no = ms_names_intern(body->program->names, ms_span_of_text("false"));
    if (!state.wildcard && !(ms_ty_is(types, scrutinee, MS_BUILTIN_Bool) && state_seen(&state, yes) && state_seen(&state, no))) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(3050, 1),
                       "non-exhaustive match on %T; add a final '_ => ...' arm", scrutinee);
    }
  }
  if (state.report && state.contract && !state.wildcard) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "contract match requires a final wildcard for other implementations; add a last '_' arm");
  }
  check_exhaustive(body, expr, scrutinee);
  bool *open = MS_ARENA_NEW_ARRAY(&body->program->arena, bool, expr->u.match.arms.len + 1);
  bool *waited = MS_ARENA_NEW_ARRAY(&body->program->arena, bool, expr->u.match.arms.len + 1);
  const bool outer_defer = body->defer_uninferred;
  bool any_open = false;
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const uint32_t uninferred = body->uninferred;
    body->defer_uninferred = result == MS_TY_NONE;
    const MsTy value = arm_value(body, expr->u.match.arms.ptr[i], &kept[i], result == MS_TY_NONE ? expected : result, &state);
    body->defer_uninferred = outer_defer;
    waited[i] = body->uninferred != uninferred;
    const bool complete = !ms_ty_has_invalid(types, value) && !body_has_foreign_variable(body, value);
    if (complete && any_open && ms_ty_has_invalid(types, result)) {
      for (uint32_t before = 0; before < i; before++) {
        if (open[before]) { (void)arm_value(body, expr->u.match.arms.ptr[before], &kept[before], value, &state); waited[before] = false; }
      }
      result = value;
      any_open = false;
      continue;
    }
    open[i] = expr->u.match.arms.ptr[i]->value != NULL && !complete;
    any_open = any_open || open[i];
    result = result == MS_TY_NONE ? value : result;
  }
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    if (waited[i]) (void)arm_value(body, expr->u.match.arms.ptr[i], &kept[i], result, &state);
  }
  body->quiet = outer_quiet;
  return result;
}

bool body_opaque_deniedf(Body *body, MsPos pos, MsTy ty, MsCode code, const char *fmt, ...) {
  const MsDef *def = body_def(body, ty);
  if (body->quiet || def == NULL || !ms_check_def_opaque(body->program, def)) return false;
  const MsSymbol *home = &body->program->symbols.ptr[def->symbol];
  if (home->module == body->module) return false;
  MsStrBuild what = ms_strbuild_new();
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(body->program, &what, NULL, fmt, &ap);
  va_end(ap);
  const MsSpan file = ms_names_span(body->program->names, body->program->modules.ptr[home->module].id);
  ms_check_reportf(body->program, body->module, pos, code,
                   "%T is opaque outside %S: %S; use the functions %S exports", ty, file, ms_strbuild_span(&what), file);
  ms_strbuild_free(&what);
  return true;
}

static void check_result_enclosing(Body *body, MsPos pos, MsTy enclosing, bool is_for_stream, bool in_lambda) {
  const MsTyTable *types = &body->program->types;
  if (ms_ty_unwrap_result(types, enclosing) == MS_TY_NONE) {
    if (is_for_stream && in_lambda) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "iterating a ReadStream inside a lambda propagates errors from the lambda, whose result is %T; "
                       "write the lambda's result as a Result, or call '.next()' in a loop to handle errors", enclosing);
    } else if (is_for_stream) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "iterating a ReadStream propagates read errors, so the enclosing function must return a Result; "
                       "declare this function to return T!, or call '.next()' in a loop to handle errors");
    } else if (in_lambda) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "'?' inside a lambda returns from the lambda, whose result is %T; write the lambda's result as a "
                       "Result, as in `fn(x T) U! => ...`, or handle the failure with 'if value := x', 'match' or a loop", enclosing);
    } else {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "'?' requires an enclosing Result; declare this function to return T!, or use 'if value := x', "
                       "'.get_or(default)', or '.get()'");
    }
    return;
  }
}

static void report_optional_try(Body *body, MsPos pos, MsTy result) {
  ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE, "%s",
                   ms_ty_is(&body->program->types, result, MS_BUILTIN_Result)
                       ? "'?' on a nullable leaves the function when the value is absent, but this function returns a "
                         "Result; turn the absence into an error with 'ok_or(x, Error(\"...\"))?', or use 'if x != null'"
                       : "'?' on a nullable leaves the function when the value is absent, so the function must return a "
                         "nullable or Void; declare it to return T?, or use 'if x != null', or 'x or default'");
}

void body_check_try(Body *body, const MsExpr *expr, MsTy operand) {
  if (body->quiet || operand == MS_TY_NONE) return;
  const MsTyTable *types = &body->program->types;
  const bool optional = ms_ty_unwrap_nullable(types, operand) != MS_TY_NONE;
  const bool result = ms_ty_unwrap_result(types, operand) != MS_TY_NONE;
  if (!optional && !result) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "'?' requires a Result or a nullable, found %T; apply '?' to a value of type T! or T?", operand);
    return;
  }
  if (body->result == MS_TY_NONE) {
    ms_pending_try_list_push(&body->pending_tries, (MsPendingTry){expr->pos, operand, false});
    return;
  }
  if (optional) {
    if (!ms_ty_is(types, body->result, MS_BUILTIN_Nullable) && !ms_ty_is(types, body->result, MS_BUILTIN_Void)) {
      report_optional_try(body, expr->pos, body->result);
    }
    return;
  }
  check_result_enclosing(body, expr->pos, body->result, false, false);
}

void body_check_for_stream(Body *body, MsPos pos, MsTy next_result) {
  if (body->quiet || next_result == MS_TY_NONE) return;
  if (body->result == MS_TY_NONE) ms_pending_try_list_push(&body->pending_tries, (MsPendingTry){pos, next_result, true});
  else check_result_enclosing(body, pos, body->result, true, false);
}

void body_check_pending_try(Body *body, size_t start, MsTy result) {
  if (result == MS_TY_NONE || start >= body->pending_tries.len) return;
  const MsTyTable *types = &body->program->types;
  const bool opt_ret = ms_ty_is(types, result, MS_BUILTIN_Nullable) || ms_ty_is(types, result, MS_BUILTIN_Void);
  for (size_t i = start; i < body->pending_tries.len; i++) {
    const MsPendingTry e = body->pending_tries.ptr[i];
    if (!e.is_for_stream && ms_ty_unwrap_nullable(types, e.operand) != MS_TY_NONE) {
      if (!opt_ret) report_optional_try(body, e.pos, result);
    } else {
      check_result_enclosing(body, e.pos, result, e.is_for_stream, true);
    }
  }
}

void body_check_call_statement(Body *body, const MsStmt *stmt, MsTy value) {
  const MsTyTable *types = &body->program->types;
  if (body->quiet || value == MS_TY_NONE || stmt == body->bench_last || ms_ty_is_invalid(types, value)) return;
  const MsExpr *expr = stmt->u.expr;
  if (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY) {
    if (!ms_ty_is(types, value, MS_BUILTIN_Void)) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "a standalone '?' requires a Void success value, found %T; use 'name := call()?' to keep the value or 'return call()?' to return it", value);
    }
    return;
  }
  if (!ms_ty_is(types, value, MS_BUILTIN_Result) || ms_ty_is_invalid(types, ms_ty_args(types, value)[0])) return;
  ms_check_reportf(body->program, body->module, stmt->pos, MS_CODE(3000, 5),
                   "this statement discards %T, so a failure would be lost; write a trailing '?' to propagate it, 'if value := x' "
                   "or 'match' to handle it, or 'void ...' to drop it on purpose", value);
}

size_t body_narrow_mark(const Body *body) { return body->narrowed.len; }

void body_narrow_reset(Body *body, size_t mark) {
  while (body->narrowed.len > mark) {
    const BodyNarrow *e = &body->narrowed.ptr[--body->narrowed.len];
    body->locals.ptr[e->local].narrowed = e->previous;
  }
}

void body_narrow(Body *body, const MsExpr *cond, bool truth) {
  if (cond->kind == MS_E_UNARY && cond->op == MS_U_NOT) { body_narrow(body, cond->u.bin.left, !truth); return; }
  if (cond->kind != MS_E_BINARY) return;
  const MsBinaryOp op = (MsBinaryOp)cond->op;
  if ((op == MS_B_AND && truth) || (op == MS_B_OR && !truth)) {
    body_narrow(body, cond->u.bin.left, truth);
    body_narrow(body, cond->u.bin.right, truth);
    return;
  }
  if ((op != MS_B_EQ && op != MS_B_NE) || truth != (op == MS_B_NE)) return;
  const MsExpr *l = cond->u.bin.left, *r = cond->u.bin.right;
  const MsExpr *name = body_is_none_name(body, r) ? l : body_is_none_name(body, l) ? r : NULL;
  const MsLocal *found = name != NULL && name->kind == MS_E_NAME ? body_find_local(body, name->u.sym) : NULL;
  const MsTy inner = found != NULL ? ms_ty_unwrap_nullable(&body->program->types, found->ty) : MS_TY_NONE;
  if (found == NULL || found->is_var || found->rejected || found->narrowed != MS_TY_NONE || inner == MS_TY_NONE) return;
  const size_t idx = (size_t)(found - body->locals.ptr);
  body_narrow_list_push(&body->narrowed, (BodyNarrow){.local = idx, .previous = found->narrowed});
  body->locals.ptr[idx].narrowed = inner;
}

bool body_block_exits(const Body *body, MsStmts stmts) {
  if (stmts.len == 0) return false;
  const MsStmt *last = stmts.ptr[stmts.len - 1];
  if (last->kind == MS_S_RETURN || last->kind == MS_S_BREAK || last->kind == MS_S_CONTINUE) return true;
  if (last->kind == MS_S_CALL) {
    return last->u.expr != NULL &&
           ms_ty_is(&body->program->types, ms_facts_type(body->facts, last->u.expr->id), MS_BUILTIN_Never);
  }
  return last->kind == MS_S_IF && last->u.branch.binding == NULL && last->u.branch.else_body.len != 0 &&
         body_block_exits(body, last->u.branch.body) && body_block_exits(body, last->u.branch.else_body);
}

bool body_use_is_narrowed(const Body *body, const MsExpr *expr) {
  for (size_t at = body->facts->conversions.len; at > 0; at--) {
    const MsConversion *e = &body->facts->conversions.ptr[at - 1];
    if (e->node == expr->id && e->kind == MS_CONV_NARROW) return true;
  }
  return false;
}

void body_note_narrowing(Body *body, const MsExpr *expr, MsTy read) {
  const MsLocal *local = body_find_local(body, expr->u.sym);
  if (local == NULL || local->narrowed == MS_TY_NONE || local->narrowed != read) return;
  body_set_type(body, expr->id, local->ty);
  if (!body_use_is_narrowed(body, expr)) {
    ms_facts_add_conversion(body->facts, &(MsConversion){expr->id, MS_CONV_NARROW, local->ty, read});
  }
}
