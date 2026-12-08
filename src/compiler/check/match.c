/* compiler/check/match.c: `match` expressions: arm patterns bind a case's payload; the result is the first
 * typed arm value (or the expected type). */
#include "compiler/check/body.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"

#include <stdarg.h>

static bool is_nullable_type(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  return ty != MS_TY_NONE && ms_ty_is(types, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, ty) == 1;
}

/* The case an arm path names (`Case` or `Type.Case`) in the scrutinee's enum. */
static const MsTyCase *arm_case(Body *body, const MsExpr *path, MsTy scrutinee, uint32_t *index) {
  if (path == NULL) {
    return NULL;
  }
  const MsName name = path->kind == MS_E_MEMBER ? path->u.member.name : path->u.sym;
  if (path->kind != MS_E_MEMBER && path->kind != MS_E_NAME) {
    return NULL;
  }
  return body_case_of(body, scrutinee, name, index);
}

/* The payload field type of `kase` under the scrutinee's arguments. */
static MsTy payload(Body *body, MsTy scrutinee, const MsTyCase *kase, uint32_t at) {
  if (at >= kase->fields.len) {
    return MS_TY_NONE;
  }
  const MsTyRow *row = ms_ty_row(&body->program->types, scrutinee);
  const MsDef *def = body_def(body, scrutinee);
  if (def == NULL || def->variables.len != row->arg_count) {
    return kase->fields.ptr[at].ty;
  }
  return ms_ty_subst(&body->program->types, kase->fields.ptr[at].ty, def->variables.ptr,
                     ms_ty_args(&body->program->types, scrutinee), row->arg_count);
}

/* `value:` on an optional names the payload. */
static MsTy bare_payload(const Body *body, const MsArm *arm, MsTy scrutinee) {
  const MsTyTable *types = &body->program->types;
  return arm->bare && ms_ty_is(types, scrutinee, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, scrutinee) == 1
             ? ms_ty_args(types, scrutinee)[0]
             : MS_TY_NONE;
}

/* What the arms of one `match` have shown so far: the diagnostics that need every earlier arm. */
typedef struct ArmState {
  const MsExpr *match;
  MsTy scrutinee;
  bool contract;     /* an interface scrutinee: arms name implementing types */
  bool literal;      /* an Int, String or Bool scrutinee: literal arms */
  bool report;       /* a user module that is not quiet */
  bool wildcard;
  bool discarded;    /* a statement: arm values are dropped, so they need not agree */
  bool unknown_case;
  uint32_t index;    /* the arm being visited */
  MsName *seen;      /* case names, or literal spellings interned as names */
  uint32_t seen_len;
  uint32_t case_count;
} ArmState;

static bool state_seen(const ArmState *state, MsName name) {
  for (uint32_t index = 0; index < state->seen_len; index++) {
    if (state->seen[index] == name) {
      return true;
    }
  }
  return false;
}

static void state_add(ArmState *state, MsName name) {
  if (!state_seen(state, name)) {
    state->seen[state->seen_len++] = name;
  }
}

static void arm_report(Body *body, const MsArm *arm, MsCheckPhase phase, MsStrBuild text) {
  ms_check_report(body->program, body->module, arm->pos, phase, ms_strbuild_finish(&text));
}

static void arm_message(Body *body, const MsArm *arm, MsCheckPhase phase, const char *text) {
  ms_check_reportf(body->program, body->module, arm->pos, phase, "%s", text);
}

static MsName path_name(const MsExpr *path) {
  if (path != NULL && path->kind == MS_E_MEMBER) {
    return path->u.member.name;
  }
  return path != NULL && path->kind == MS_E_NAME ? path->u.sym : MS_NAME_EMPTY;
}

/* Whether the qualifier of `Type.Case` or `Type[Args].Case` names the matched alternative. A bare generic name
 * stands for every instantiation; explicit arguments must be the matched type. A qualifier that is not a plain
 * type name is left to other passes. */
static bool qualifier_matches(Body *body, const MsExpr *left, MsTy matched) {
  const bool applied = left->kind == MS_E_APPLY && left->u.apply.left->kind == MS_E_NAME && left->u.apply.types.len != 0;
  const MsExpr *named = applied ? left->u.apply.left : left;
  if (named->kind != MS_E_NAME) {
    return true;
  }
  const MsSymbol *symbol = body_find_local(body, named->u.sym) == NULL ? body_find_symbol(body, named->u.sym) : NULL;
  if (symbol == NULL || symbol->kind != MS_SYMBOL_TYPE || symbol->ty == MS_TY_NONE) {
    return false;
  }
  body_set_ref(body, named->id, body_symbol_ref(body, symbol)); /* a use of the type, as an import or a rename sees it */
  MsTyTable *types = &body->program->types;
  if (!applied) {
    return ms_ty_row(types, symbol->ty)->id == ms_ty_row(types, matched)->id;
  }
  MsTyList args = {0};
  body_resolve_type_args(body, left->u.apply.types.ptr, left->u.apply.types.len, &args);
  const MsTy qualified = resolver_apply(body->program, symbol->ty, args.ptr, args.len);
  ms_ty_list_free(&args);
  return qualified == matched;
}

static void report_unknown_arm(Body *body, const MsArm *arm, MsName name, MsTy scrutinee) {
  MsCheckProgram *program = body->program;
  const MsDef *def = body_def(body, scrutinee);
  MsSpanList names = {0};
  for (size_t index = 0; def != NULL && index < def->cases.len; index++) {
    ms_span_list_push(&names, ms_names_span(program->names, def->cases.ptr[index].name));
  }
  const MsSpan text = ms_names_span(program->names, name);
  const MsName owner_name = ms_ty_row(&program->types, scrutinee)->name;
  MsStrBuild out = ms_strbuild_new();
  const bool upper = text.len != 0 && text.ptr[0] >= 'A' && text.ptr[0] <= 'Z';
  if (arm->bare) {
    ms_check_appendf(program, &out,
                     "'%N' is not a case of %N; a lone lowercase name binds a nullable's payload, but this is not a nullable; use '_' for a catch-all arm, or one of the cases: ",
                     arm->bindings.ptr[0].name, owner_name);
    ms_suggest_list(&out, &names, 12);
  } else if (text.len == 0) {
    ms_check_appendf(program, &out, "a literal pattern cannot match %N; literals match only Int, String or Bool, so match one of the cases: ",
                     owner_name);
    ms_suggest_list(&out, &names, 12);
  } else if (arm->bindings.len == 0 && !upper) {
    ms_check_appendf(program, &out, "'%S' is not a case of %N; use '_' for a catch-all arm (it cannot bind a name); cases: ",
                     text, owner_name);
    ms_suggest_list(&out, &names, 12);
  } else {
    ms_check_appendf(program, &out, "unknown case %S of %N; cases: ", text, owner_name);
    ms_suggest_list(&out, &names, 12);
    (void)ms_suggest_did_you_mean(&out, text, &names);
  }
  arm_report(body, arm, MS_CHECK_RESOLUTION, out);
  ms_span_list_free(&names);
}

/* The diagnostics of one arm of a match on an alternative. */
static void check_alternative_arm(Body *body, ArmState *state, const MsArm *arm) {
  MsCheckProgram *program = body->program;
  const MsTyTable *types = &program->types;
  const bool optional_binding = arm->bare && ms_ty_is(types, state->scrutinee, MS_BUILTIN_Nullable);
  const MsName some = ms_names_intern(program->names, ms_span_of_text("some"));
  const MsName name = optional_binding ? some : path_name(arm->path);
  const size_t bindings = arm->bare && !optional_binding ? 0 : arm->bindings.len;
  const MsSpan text = ms_names_span(program->names, name);
  if (ms_span_is_text(text, "_")) {
    if (state->wildcard || state->index != state->match->u.match.arms.len - 1 || state->seen_len == state->case_count) {
      arm_message(body, arm, MS_CHECK_TYPE, "unreachable wildcard or wildcard is not last; keep one '_' arm at the end, "
                                            "and only when cases remain");
    }
    state->wildcard = true;
    return;
  }
  if (arm->path != NULL && arm->path->kind == MS_E_MEMBER && !qualifier_matches(body, arm->path->u.member.left, state->scrutinee)) {
    ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                     ms_ty_is(types, state->scrutinee, MS_BUILTIN_Nullable)
                         ? "a nullable has no qualified cases; match its value with a bare name and its absence with null"
                         : "pattern belongs to a different alternative; qualify arms with the matched type, %N.<case>",
                     ms_ty_row(types, state->scrutinee)->name);
  }
  uint32_t at = 0;
  const MsTyCase *kase = body_case_of(body, state->scrutinee, name, &at);
  if (kase == NULL) {
    state->unknown_case = true;
    report_unknown_arm(body, arm, name, state->scrutinee);
  }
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

/* The spelling that identifies a literal arm, or MS_NAME_EMPTY for any other pattern. */
static MsName literal_key(Body *body, const MsExpr *path) {
  MsNames *names = body->program->names;
  if (path == NULL) {
    return MS_NAME_EMPTY;
  }
  if (path->kind == MS_E_NUMBER) {
    return path->u.sym;
  }
  if (path->kind == MS_E_BOOL) {
    return ms_names_intern(names, ms_span_of_text(path->u.flag ? "true" : "false"));
  }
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
    MsStrBuild key = ms_strbuild_new();
    const MsSpan digits = ms_names_span(names, path->u.bin.left->u.sym);
    bool zero = true;
    for (size_t index = 0; index < digits.len; index++) {
      zero = zero && digits.ptr[index] == '0';
    }
    ms_strbuild_append_text(&key, zero ? "0" : "-");
    ms_strbuild_append(&key, zero ? (MsSpan){0} : digits);
    const MsName name = ms_names_intern(names, ms_strbuild_span(&key));
    ms_strbuild_free(&key);
    return name;
  }
  return MS_NAME_EMPTY;
}

/* The diagnostics of one arm of a match on Int, String or Bool. */
static void check_literal_arm(Body *body, ArmState *state, const MsArm *arm) {
  MsCheckProgram *program = body->program;
  const MsTyTable *types = &program->types;
  const bool bools = ms_ty_is(types, state->scrutinee, MS_BUILTIN_Bool);
  const MsName path = path_name(arm->path);
  if (arm->path != NULL && arm->path->kind == MS_E_NAME && ms_span_is_text(ms_names_span(program->names, path), "_")) {
    const MsName yes = ms_names_intern(program->names, ms_span_of_text("true"));
    const MsName no = ms_names_intern(program->names, ms_span_of_text("false"));
    const bool both = bools && state_seen(state, yes) && state_seen(state, no);
    if (state->wildcard || state->index != state->match->u.match.arms.len - 1 || both) {
      arm_message(body, arm, MS_CHECK_TYPE, "unreachable wildcard or wildcard is not last; keep one '_' arm at the end, "
                                            "and only when values remain");
    }
    state->wildcard = true;
  } else {
    const MsName key = literal_key(body, arm->path);
    if (key != MS_NAME_EMPTY) {
      (void)body_expr(body, arm->path, state->scrutinee);
      if (state_seen(state, key) || state->wildcard) {
        ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                         "duplicate or unreachable pattern %N; each value may be matched once and before any '_' arm",
                         key);
      }
      state_add(state, key);
    } else {
      ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                       "a match on %T takes literal arms such as 1, \"text\" or true, and a final '_ => ...' arm; to bind or "
                       "compare computed values use if/else",
                       state->scrutinee);
    }
  }
  if (arm->bindings.len != 0) {
    arm_message(body, arm, MS_CHECK_TYPE, "a literal arm has no payload to bind");
  }
}

/* The diagnostics of one arm of a match on an interface value: each arm names a concrete type once, then `_`. */
static void check_contract_arm(Body *body, ArmState *state, const MsArm *arm) {
  MsCheckProgram *program = body->program;
  MsTyTable *types = &program->types;
  if (arm->path != NULL && arm->path->kind == MS_E_NAME &&
      ms_span_is_text(ms_names_span(program->names, arm->path->u.sym), "_")) {
    if (state->wildcard || state->index != state->match->u.match.arms.len - 1) {
      arm_message(body, arm, MS_CHECK_TYPE, "wildcard must appear once and be last; keep a single '_' arm at the end");
    }
    state->wildcard = true;
    return;
  }
  const MsExpr *path = arm->path;
  const bool applied = path != NULL && path->kind == MS_E_APPLY && path->u.apply.left->kind == MS_E_NAME &&
                       path->u.apply.types.len != 0;
  const MsExpr *named = applied ? path->u.apply.left : path;
  const MsSymbol *symbol = named != NULL && named->kind == MS_E_NAME && body_find_local(body, named->u.sym) == NULL
                               ? body_find_symbol(body, named->u.sym)
                               : NULL;
  MsTy target = symbol != NULL && symbol->kind == MS_SYMBOL_TYPE ? symbol->ty : MS_TY_NONE;
  const MsTyKind kind = target == MS_TY_NONE ? MS_TY_INVALID : ms_ty_kind(types, target);
  if (kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE) {
    const MsDef *def = body_def(body, target);
    if (def != NULL && def->variables.len > 0 && !applied) {
      arm_message(body, arm, MS_CHECK_TYPE, "concrete type pattern requires explicit type arguments; write e.g. Box[Int]");
    } else if (applied) {
      MsTyList args = {0};
      body_resolve_type_args(body, path->u.apply.types.ptr, path->u.apply.types.len, &args);
      target = resolver_apply(program, target, args.ptr, args.len);
      ms_ty_list_free(&args);
    }
    if (!ms_check_implements(program, target, state->scrutinee)) {
      ms_check_reportf(program, body->module, arm->pos, MS_CHECK_TYPE,
                       "%T does not implement %T", target, state->scrutinee);
    }
    if (state_seen(state, (MsName)target) || state->wildcard) {
      arm_message(body, arm, MS_CHECK_TYPE, "duplicate or unreachable concrete type pattern; match each type once and before '_'");
    }
    state_add(state, (MsName)target); /* types are keyed by their row, which fits a name's width */
  } else {
    arm_message(body, arm, MS_CHECK_TYPE, "contract pattern requires a concrete type or enum; name an implementing type like Circle, or use '_'");
  }
  if (arm->bare || arm->bindings.len != 1) {
    arm_message(body, arm, MS_CHECK_TYPE, "concrete type pattern requires exactly one receiver binding; write 'Type(name) => ...' or 'Type(_) => ...'");
  }
}

static void check_arm(Body *body, ArmState *state, const MsArm *arm) {
  if (!state->report) {
    /* Lowering reads the type of every literal arm, so it is recorded even where nothing is reported. */
    if (state->literal && literal_key(body, arm->path) != MS_NAME_EMPTY) {
      (void)body_expr(body, arm->path, state->scrutinee);
    }
    return;
  }
  if (state->contract) {
    check_contract_arm(body, state, arm);
  } else if (state->literal) {
    check_literal_arm(body, state, arm);
  } else {
    check_alternative_arm(body, state, arm);
  }
}

/* The type an arm names over an interface-typed scrutinee, or none for another arm or scrutinee. */
static MsTy contract_arm_type(Body *body, const MsArm *arm, MsTy scrutinee) {
  if (arm->path == NULL || arm->path->kind != MS_E_NAME || ms_ty_kind(&body->program->types, scrutinee) != MS_TY_CONTRACT ||
      arm->bindings.len != 1) {
    return MS_TY_NONE;
  }
  const MsSymbol *symbol = body_find_symbol(body, arm->path->u.sym);
  return symbol != NULL && symbol->kind == MS_SYMBOL_TYPE ? symbol->ty : MS_TY_NONE;
}

/* What an arm's statements declared, kept for its value: the oracle checks every arm's pattern and statements, then
 * exhaustiveness, then each arm's value. */
typedef struct ArmScope {
  MsLocal *locals;
  size_t count;
} ArmScope;

static ArmScope arm_statements(Body *body, const MsArm *arm, MsTy scrutinee, ArmState *state) {
  check_arm(body, state, arm);
  const size_t mark = body_scope_mark(body);
  uint32_t index = 0;
  const MsTyCase *kase = arm_case(body, arm->path, scrutinee, &index);
  if (kase != NULL) {
    /* The bindings are declared next, so their locals run from `next_local` in order. */
    body_set_ref(body, arm->id,
                 (MsRef){.kind = MS_REF_CASE, .index = index, .local = body->next_local, .owner = scrutinee});
  }
  if (kase == NULL && bare_payload(body, arm, scrutinee) != MS_TY_NONE) {
    body_set_ref(body, arm->id, (MsRef){.kind = MS_REF_CASE, .index = 1, .local = body->next_local, .owner = scrutinee});
  }
  /* An arm that names a type over an interface value (`Wrap(w):`) binds the value as that type when it has it. */
  const MsTy concrete = kase == NULL ? contract_arm_type(body, arm, scrutinee) : MS_TY_NONE;
  if (concrete != MS_TY_NONE) {
    body_set_ref(body, arm->id, (MsRef){.kind = MS_REF_TYPE, .local = body->next_local, .owner = scrutinee});
    body_set_type(body, arm->id, concrete);
  }
  /* a bare arm that names a case (`case:`) binds nothing: its name is the case's */
  const uint32_t declared = arm->bare && kase != NULL ? 0 : arm->bindings.len;
  for (uint32_t at = 0; at < declared; at++) {
    const MsTy ty = concrete != MS_TY_NONE ? concrete : kase != NULL ? payload(body, scrutinee, kase, at) : bare_payload(body, arm, scrutinee);
    (void)body_declare(body, arm->bindings.ptr[at].name, ty, MS_REF_LOCAL, false, arm->bindings.ptr[at].id, arm->pos);
    body_set_type(body, arm->bindings.ptr[at].id, ty);
    if (state->literal && arm->bare) {
      ms_local_list_last(&body->locals)->rejected = true; /* a literal match has no payload to bind: the name stays unbound */
    }
  }
  body_statements(body, arm->body); /* the arm's value reads the locals its statements declare */
  ArmScope kept = {.count = body->locals.len - mark};
  kept.locals = MS_ARENA_NEW_ARRAY(&body->program->arena, MsLocal, kept.count + 1);
  for (size_t at = 0; at < kept.count; at++) {
    kept.locals[at] = body->locals.ptr[mark + at];
  }
  body_scope_reset(body, mark);
  return kept;
}

/* The type of an arm's value, read where its statements left their locals. */
static MsTy arm_value(Body *body, const MsArm *arm, const ArmScope *kept, MsTy expected, const ArmState *state) {
  const size_t mark = body_scope_mark(body);
  for (size_t at = 0; at < kept->count; at++) {
    body_push_local(body, kept->locals[at]);
  }
  /* an arm whose value differs from the type the match has so far is a mismatch, reported at that value */
  const bool settled = expected != MS_TY_NONE && !state->discarded && !body_has_foreign_variable(body, expected);
  const MsTy value = arm->value == NULL ? MS_TY_NONE
                     : settled          ? body_expect(body, arm->value, expected, (MsSpan){0})
                                        : body_expr(body, arm->value, expected);
  body_scope_reset(body, mark);
  return value;
}

/* Whether `ty` is known and a match cannot take it: not an alternative, an interface value, Int, String or Bool. */
static bool unmatchable(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  const MsTyKind kind = (MsTyKind)ms_ty_kind(types, ty);
  if (ty == MS_TY_NONE || ms_ty_has_variable(types, ty) || ms_ty_is(types, ty, MS_BUILTIN_Never)) {
    return false;
  }
  if (kind == MS_TY_ALTERNATIVE || kind == MS_TY_CONTRACT || kind == MS_TY_INVALID) {
    return false;
  }
  return !ms_ty_is(types, ty, MS_BUILTIN_Int) && !ms_ty_is(types, ty, MS_BUILTIN_String) &&
         !ms_ty_is(types, ty, MS_BUILTIN_Bool);
}

/* Reports a scrutinee no match can take; true when it did, and the arms are then left unreported. */
static bool check_scrutinee(Body *body, const MsExpr *expr, MsTy ty) {
  if (body->quiet || !unmatchable(body, ty)) {
    return false;
  }
  ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                   "match requires an alternative, contract view, Int, String or Bool, found %T; match on a type with cases, or use if/else",
                   ty);
  return true;
}

/* A match over a user enum that names none of the cases it misses and has no `_` arm: the cases it misses, the
 * arms that would cover them. Arms that are not known cases leave the match to their own diagnostics. */
static void check_exhaustive(Body *body, const MsExpr *expr, MsTy scrutinee) {
  const MsDef *def = body_def(body, scrutinee);
  MsCheckProgram *program = body->program;
  if (body->quiet || def == NULL || def->kind != MS_TY_ALTERNATIVE ||
      ms_ty_kind(&program->types, scrutinee) != MS_TY_ALTERNATIVE) {
    return;
  }
  const MsDecl *home = program->symbols.ptr[def->symbol].decl;
  if (home == NULL || home->kind != MS_D_ENUM) {
    return;
  }
  uint8_t *seen = MS_ARENA_NEW_ARRAY(&body->program->arena, uint8_t, def->cases.len + 1);
  for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
    const MsArm *arm = expr->u.match.arms.ptr[index];
    uint32_t at = 0;
    if (arm->path != NULL && arm->path->kind == MS_E_NAME &&
        ms_span_is_text(ms_names_span(program->names, arm->path->u.sym), "_")) {
      return;
    }
    if (arm->bare && ms_ty_is(&program->types, scrutinee, MS_BUILTIN_Nullable)) { /* a lone name binds the payload */
      for (uint32_t kase = 0; kase < def->cases.len; kase++) {
        if (ms_span_is_text(ms_names_span(program->names, def->cases.ptr[kase].name), "some")) {
          seen[kase] = 1;
        }
      }
      continue;
    }
    if (arm_case(body, arm->path, scrutinee, &at) == NULL) {
      return;
    }
    seen[at] = 1;
  }
  MsSpanList names = {0};
  MsStrBuild arms = ms_strbuild_new();
  size_t shown = 0;
  for (size_t index = 0; index < def->cases.len; index++) {
    if (seen[index]) {
      continue;
    }
    const MsTyCase *kase = &def->cases.ptr[index];
    ms_span_list_push(&names, ms_names_span(program->names, kase->name));
    if (shown++ >= 12) {
      continue;
    }
    ms_strbuild_append_text(&arms, shown > 1 ? ", '" : "'");
    ms_strbuild_append(&arms, ms_names_span(program->names, kase->name));
    for (size_t field = 0; field < kase->fields.len; field++) {
      ms_strbuild_append_text(&arms, field == 0 ? "(" : ", ");
      ms_strbuild_append(&arms, ms_names_span(program->names, kase->fields.ptr[field].name));
    }
    ms_strbuild_append_text(&arms, kase->fields.len != 0 ? ") => ...'" : " => ...'");
  }
  if (names.len != 0) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "non-exhaustive match; missing cases: ");
    ms_suggest_list(&text, &names, 12);
    ms_check_appendf(program, &text, ", or add a final '_ => ...' arm; add the arms %S%s",
                     ms_strbuild_span(&arms), names.len > 12 ? ", ..." : "");
    ms_check_report(program, body->module, expr->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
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
  if (alternative) {
    (void)body_opaque_deniedf(body, expr->pos, scrutinee, "its cases cannot be matched here");
  }
  const MsDef *def = alternative ? body_def(body, scrutinee) : NULL;
  ArmState state = {.match = expr, .scrutinee = scrutinee,
                    .literal = scrutinee != MS_TY_NONE && (ms_ty_is(types, scrutinee, MS_BUILTIN_Int) ||
                                                           ms_ty_is(types, scrutinee, MS_BUILTIN_String) ||
                                                           ms_ty_is(types, scrutinee, MS_BUILTIN_Bool)),
                    .case_count = def == NULL ? 0 : (uint32_t)def->cases.len};
  state.discarded = body->statement_match == expr;
  state.contract = ms_ty_kind(types, scrutinee) == MS_TY_CONTRACT;
  state.report = !body->quiet && (state.literal || def != NULL || state.contract);
  state.seen = MS_ARENA_NEW_ARRAY(&body->program->arena, MsName, expr->u.match.arms.len + 1);
  /* An expected type that still names an open variable guides the arms but is not the result: the arms decide it. */
  MsTy result = expected != MS_TY_NONE && body_has_foreign_variable(body, expected) ? MS_TY_NONE : expected;
  ArmScope *kept = MS_ARENA_NEW_ARRAY(&body->program->arena, ArmScope, expr->u.match.arms.len + 1);
  for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
    state.index = index;
    kept[index] = arm_statements(body, expr->u.match.arms.ptr[index], scrutinee, &state);
  }
  if (state.report && state.literal) {
    const MsName yes = ms_names_intern(body->program->names, ms_span_of_text("true"));
    const MsName no = ms_names_intern(body->program->names, ms_span_of_text("false"));
    const bool both = ms_ty_is(types, scrutinee, MS_BUILTIN_Bool) && state_seen(&state, yes) && state_seen(&state, no);
    if (!state.wildcard && !both) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "non-exhaustive match on %T; add a final '_ => ...' arm", scrutinee);
    }
  }
  if (state.report && state.contract && !state.wildcard) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "contract match requires a final wildcard for other implementations; add a last '_' arm");
  }
  check_exhaustive(body, expr, scrutinee);
  bool *open = MS_ARENA_NEW_ARRAY(&body->program->arena, bool, expr->u.match.arms.len + 1);
  bool *waited = MS_ARENA_NEW_ARRAY(&body->program->arena, bool, expr->u.match.arms.len + 1); /* a case only its siblings can type */
  const bool outer_defer = body->defer_uninferred;
  bool any_open = false;
  for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
    const uint32_t uninferred = body->uninferred;
    body->defer_uninferred = result == MS_TY_NONE;
    const MsTy value = arm_value(body, expr->u.match.arms.ptr[index], &kept[index], result == MS_TY_NONE ? expected : result, &state);
    body->defer_uninferred = outer_defer;
    waited[index] = body->uninferred != uninferred;
    const bool complete = value != MS_TY_NONE && !holds_invalid(types, value, 6) && !body_has_foreign_variable(body, value);
    if (complete && any_open && (result == MS_TY_NONE || holds_invalid(types, result, 6))) {
      /* a later arm completes what an earlier one left open (`none: []`, `value: [value]`): they are read again with it */
      for (uint32_t before = 0; before < index; before++) {
        if (open[before]) {
          (void)arm_value(body, expr->u.match.arms.ptr[before], &kept[before], value, &state);
          waited[before] = false;
        }
      }
      result = value;
      any_open = false;
      continue;
    }
    open[index] = expr->u.match.arms.ptr[index]->value != NULL && !complete;
    any_open = any_open || open[index];
    result = result == MS_TY_NONE ? value : result;
  }
  for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
    if (waited[index]) { /* nothing fixed it: read again to report it */
      (void)arm_value(body, expr->u.match.arms.ptr[index], &kept[index], result, &state);
    }
  }
  body->quiet = outer_quiet;
  return result;
}

/* ---- opaque ---- */

bool body_opaque_deniedf(Body *body, MsPos pos, MsTy ty, const char *fmt, ...) {
  const MsDef *def = body_def(body, ty);
  if (body->quiet || def == NULL || !ms_check_def_opaque(body->program, def)) {
    return false;
  }
  const MsSymbol *home = &body->program->symbols.ptr[def->symbol];
  if (home->module == body->module) {
    return false;
  }
  MsStrBuild what = ms_strbuild_new();
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(body->program, &what, NULL, fmt, &ap);
  va_end(ap);
  const MsSpan file = ms_names_span(body->program->names, body->program->modules.ptr[home->module].id);
  ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                   "%T is opaque outside %S: %S; use the functions %S exports",
                   ty, file, ms_strbuild_span(&what), file);
  ms_strbuild_free(&what);
  return true;
}

bool body_opaque_denied(Body *body, MsPos pos, MsTy ty, MsSpan what) {
  return body_opaque_deniedf(body, pos, ty, "%S", what);
}

/* ---- `?` and discarded Result checks ---- */

static void check_result_enclosing(Body *body, MsPos pos, MsTy operand, MsTy enclosing, bool is_for_stream,
                                   bool in_lambda) {
  const MsTyTable *types = &body->program->types;
  const bool returns_result = ms_ty_is(types, enclosing, MS_BUILTIN_Result) && ms_ty_arg_count(types, enclosing) == 2;
  if (!returns_result) {
    if (is_for_stream && in_lambda) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "iterating a ReadStream inside a lambda propagates errors from the lambda, whose result is %T; "
                       "write the lambda's result as a Result, or call '.next()' in a loop to handle errors",
                       enclosing);
    } else if (is_for_stream) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "iterating a ReadStream propagates read errors, so the enclosing function must return Result[T, E]; "
                       "declare this function to return Result[T, E], or call '.next()' in a loop to handle errors");
    } else if (in_lambda) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "'?' inside a lambda returns from the lambda, whose result is %T; write the lambda's result as a "
                       "Result, as in `fn(x T) Result[U, E] => ...`, or handle the failure with 'if value := x', 'match' or a loop",
                       enclosing);
    } else {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "'?' requires an enclosing Result; declare this function to return Result[T, E], or use 'if value := x', "
                       "'.get_or(default)', or '.get()'");
    }
    return;
  }
  const MsTy returned = ms_ty_args(types, enclosing)[1];
  const MsTy failed = ms_ty_args(types, operand)[1];
  if (returned == failed || ms_ty_is_invalid(types, returned) || (in_lambda && ms_ty_is_invalid(types, failed))) {
    return;
  }
  ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                   is_for_stream
                       ? "iterating a ReadStream requires the same error type; this function returns %T but the stream fails with %T, "
                         "so change the return error type or call '.next()' in a loop and translate the error with map_error"
                       : "'?' requires the same error type; this function returns %T but the operand fails with %T, "
                         "so change the return error type or translate the error with map_error",
                   enclosing, failed);
}

/* `?` on a nullable in a function that returns neither a nullable nor Void; a Result function converts the absence. */
static void report_optional_try(Body *body, MsPos pos, MsTy result) {
  ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE, "%s",
                   ms_ty_is(&body->program->types, result, MS_BUILTIN_Result)
                       ? "'?' on a nullable leaves the function when the value is absent, but this function returns a "
                         "Result; turn the absence into an error with 'ok_or(x, Error(\"...\"))?', or use 'if x != null'"
                       : "'?' on a nullable leaves the function when the value is absent, so the function must return a "
                         "nullable or Void; declare it to return T?, or use 'if x != null', or 'x or default'");
}

void body_check_try(Body *body, const MsExpr *expr, MsTy operand) {
  if (body->quiet || operand == MS_TY_NONE) {
    return;
  }
  const MsTyTable *types = &body->program->types;
  const bool optional = is_nullable_type(body, operand);
  const bool result = ms_ty_is(types, operand, MS_BUILTIN_Result) && ms_ty_arg_count(types, operand) == 2;
  const MsTy enclosing = body->result;
  if (!optional && !result) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "'?' requires a Result or a nullable, found %T; apply '?' to a value of type Result[T, E] or T?",
                     operand);
    return;
  }
  if (enclosing == MS_TY_NONE) {
    ms_pending_try_list_push(&body->pending_tries, (MsPendingTry){expr->pos, operand, false});
    return;
  }
  if (optional) {
    if (!ms_ty_is(types, enclosing, MS_BUILTIN_Nullable) && !ms_ty_is(types, enclosing, MS_BUILTIN_Void)) {
      report_optional_try(body, expr->pos, enclosing);
    }
    return;
  }
  check_result_enclosing(body, expr->pos, operand, enclosing, false, false);
}

void body_check_for_stream(Body *body, MsPos pos, MsTy next_result) {
  if (body->quiet || next_result == MS_TY_NONE) {
    return;
  }
  if (body->result == MS_TY_NONE) {
    ms_pending_try_list_push(&body->pending_tries, (MsPendingTry){pos, next_result, true});
    return;
  }
  check_result_enclosing(body, pos, next_result, body->result, true, false);
}

/* A lambda's `?` or ReadStream `for` was typed before the lambda's result was known: the result must carry each failure. */
void body_check_pending_try(Body *body, size_t start, MsTy result) {
  if (result == MS_TY_NONE || start >= body->pending_tries.len) {
    return;
  }
  const MsTyTable *types = &body->program->types;
  const bool returns_optional = ms_ty_is(types, result, MS_BUILTIN_Nullable);
  const bool returns_void = ms_ty_is(types, result, MS_BUILTIN_Void);
  for (size_t i = start; i < body->pending_tries.len; i++) {
    const MsPendingTry entry = body->pending_tries.ptr[i];
    if (!entry.is_for_stream && is_nullable_type(body, entry.operand)) {
      if (!returns_optional && !returns_void) {
        report_optional_try(body, entry.pos, result);
      }
      continue;
    }
    check_result_enclosing(body, entry.pos, entry.operand, result, entry.is_for_stream, true);
  }
}

/* An expression statement discards its value: a `?` must leave Void, and a Result must not be dropped silently. */
void body_check_call_statement(Body *body, const MsStmt *stmt, MsTy value) {
  const MsTyTable *types = &body->program->types;
  if (body->quiet || value == MS_TY_NONE || stmt == body->bench_last || ms_ty_is_invalid(types, value)) {
    return;
  }
  const MsExpr *expr = stmt->u.expr;
  if (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY) {
    if (!ms_ty_is(types, value, MS_BUILTIN_Void)) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "a standalone '?' requires a Void success value, found %T; use 'name := call()?' to keep the value or 'return call()?' to return it",
                       value);
    }
    return;
  }
  if (!ms_ty_is(types, value, MS_BUILTIN_Result) || ms_ty_is_invalid(types, ms_ty_args(types, value)[0]) ||
      ms_ty_is_invalid(types, ms_ty_args(types, value)[1])) {
    return;
  }
  ms_check_reportf(body->program, body->module, stmt->pos, MS_CHECK_TYPE,
                   "this statement discards %T, so a failure would be lost; write a trailing '?' to propagate it, 'if value := x' "
                   "or 'match' to handle it, or 'void ...' to drop it on purpose",
                   value);
}

/* ---- flow narrowing ---- */

static bool is_null_name(const Body *body, const MsExpr *expr) {
  return expr->kind == MS_E_NAME && body_find_local(body, expr->u.sym) == NULL &&
         ms_span_is_text(ms_names_span(body->program->names, expr->u.sym), "null");
}

size_t body_narrow_mark(const Body *body) {
  return body->narrowed.len;
}

void body_narrow_reset(Body *body, size_t mark) {
  while (body->narrowed.len > mark) {
    const BodyNarrow *entry = &body->narrowed.ptr[--body->narrowed.len];
    body->locals.ptr[entry->local].narrowed = entry->previous;
  }
}

/* Narrows the local `name` when it is an immutable nullable that is not narrowed yet. */
static void narrow_local(Body *body, const MsExpr *name) {
  const MsLocal *found = body_find_local(body, name->u.sym);
  if (found == NULL || found->is_var || found->rejected || found->narrowed != MS_TY_NONE ||
      !is_nullable_type(body, found->ty)) {
    return;
  }
  const size_t index = (size_t)(found - body->locals.ptr);
  body_narrow_list_push(&body->narrowed, (BodyNarrow){.local = index, .previous = found->narrowed});
  body->locals.ptr[index].narrowed = ms_ty_args(&body->program->types, found->ty)[0];
}

/* Narrows what `cond` being `truth` tells: `v != null` true and `v == null` false, through `and` (true), `or` (false)
 * and `not`. */
void body_narrow(Body *body, const MsExpr *cond, bool truth) {
  if (cond->kind == MS_E_UNARY && cond->op == MS_U_NOT) {
    body_narrow(body, cond->u.bin.left, !truth);
    return;
  }
  if (cond->kind != MS_E_BINARY) {
    return;
  }
  const MsBinaryOp op = (MsBinaryOp)cond->op;
  if ((op == MS_B_AND && truth) || (op == MS_B_OR && !truth)) {
    body_narrow(body, cond->u.bin.left, truth);
    body_narrow(body, cond->u.bin.right, truth);
    return;
  }
  if (op != MS_B_EQ && op != MS_B_NE) {
    return;
  }
  const bool present = truth == (op == MS_B_NE);
  const MsExpr *left = cond->u.bin.left;
  const MsExpr *right = cond->u.bin.right;
  const MsExpr *name = is_null_name(body, right) ? left : is_null_name(body, left) ? right : NULL;
  if (present && name != NULL && name->kind == MS_E_NAME) {
    narrow_local(body, name);
  }
}

/* Whether control cannot leave `stmts` at their end: a return, break, continue, a call that never returns, or an
 * `if` whose branches both do not. */
bool body_block_exits(const Body *body, MsStmts stmts) {
  if (stmts.len == 0) {
    return false;
  }
  const MsStmt *last = stmts.ptr[stmts.len - 1];
  switch ((MsStmtKind)last->kind) {
  case MS_S_RETURN:
  case MS_S_BREAK:
  case MS_S_CONTINUE:
    return true;
  case MS_S_CALL:
    return last->u.expr != NULL &&
           ms_ty_is(&body->program->types, ms_facts_type(body->facts, last->u.expr->id), MS_BUILTIN_Never);
  case MS_S_IF:
    return last->u.branch.binding == NULL && last->u.branch.else_body.len != 0 &&
           body_block_exits(body, last->u.branch.body) && body_block_exits(body, last->u.branch.else_body);
  case MS_S_BIND:
  case MS_S_ASSIGN:
  case MS_S_WHILE:
  case MS_S_FOR:
    break;
  }
  return false;
}

/* Whether the use `expr` is a narrowed local read as its payload: its fact keeps the stored `T?`, and the call it
 * receives resolves on `T`. */
bool body_use_is_narrowed(const Body *body, const MsExpr *expr) {
  for (size_t at = body->facts->conversions.len; at > 0; at--) {
    const MsConversion *earlier = &body->facts->conversions.ptr[at - 1];
    if (earlier->node == expr->id && earlier->kind == MS_CONV_NARROW) {
      return true;
    }
  }
  return false;
}

/* Records that the use `expr` of a narrowed local is stored as `T?` and read as `T`. */
void body_note_narrowing(Body *body, const MsExpr *expr, MsTy read) {
  const MsLocal *local = body_find_local(body, expr->u.sym);
  if (local == NULL || local->narrowed == MS_TY_NONE || local->narrowed != read) {
    return;
  }
  body_set_type(body, expr->id, local->ty);
  if (body_use_is_narrowed(body, expr)) {
    return;
  }
  const MsConversion conversion = {expr->id, MS_CONV_NARROW, local->ty, read};
  ms_facts_add_conversion(body->facts, &conversion);
}
