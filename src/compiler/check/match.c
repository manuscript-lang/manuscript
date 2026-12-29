/* compiler/check/match.c: match expressions (including or-patterns and literal ranges), try, and narrowing. */
#include "compiler/check/check_internal.h"
#include "base/alloc.h"
#include "base/strbuild.h"

#include <stdarg.h>

typedef struct MatchIntRange {
  bool is_unsigned;
  int64_t slo, shi;
  uint64_t ulo, uhi;
} MatchIntRange;

typedef struct ArmState {
  const MsExpr *match;
  MsTy scrutinee;
  bool contract, literal, is_int, is_unsigned, report, wildcard, discarded, unknown_case;
  uint32_t index, seen_len, range_len, case_count;
  MsName *seen;
  MatchIntRange *ranges;
} ArmState;

typedef struct ArmScope {
  MsLocal *locals;
  size_t count;
  MsName *type_names;
  MsTy *type_vars;
  size_t type_count;
  BodyTypeRefine *refines;
  size_t refine_count;
} ArmScope;

static const MsTyCase *arm_case(Body *body, const MsExpr *path, MsTy scrutinee, uint32_t *index) {
  return path != NULL && (path->kind == MS_E_MEMBER || path->kind == MS_E_NAME)
             ? body_case_of(body, scrutinee, path->kind == MS_E_MEMBER ? path->u.member.name : path->u.sym, index) : NULL;
}

static MsTy payload(Body *body, MsTy scrutinee, const MsTyCase *kase, uint32_t at) {
  if (at >= kase->fields.len) return MS_TY_NONE;
  const MsTyRow *row = ms_ty_row(&body->program->types, scrutinee);
  const MsDef *def = body_def(body, scrutinee);
  return def == NULL || def->variables.len != row->arg_count
             ? kase->fields.ptr[at].ty
             : ms_ty_subst(&body->program->types, kase->fields.ptr[at].ty, def->variables.ptr, ms_ty_args(&body->program->types, scrutinee), row->arg_count);
}

static MsTy bare_payload(const Body *body, bool bare, MsTy scrutinee) {
  return bare ? ms_ty_unwrap_nullable(&body->program->types, scrutinee) : MS_TY_NONE;
}
static bool state_seen(const ArmState *s, MsName name) {
  for (uint32_t i = 0; i < s->seen_len; i++) if (s->seen[i] == name) return true;
  return false;
}
static void state_add(ArmState *s, MsName name) { if (!state_seen(s, name)) s->seen[s->seen_len++] = name; }
static MsName path_name(const MsExpr *p) {
  return p == NULL ? MS_NAME_EMPTY : p->kind == MS_E_MEMBER ? p->u.member.name : p->kind == MS_E_NAME ? p->u.sym : MS_NAME_EMPTY;
}
static bool is_wildcard_name(const Body *body, const MsExpr *path) {
  return path != NULL && path->kind == MS_E_NAME && ms_check_name_is(body->program, path->u.sym, "_");
}
static bool bool_both_seen(const Body *body, const ArmState *s) {
  return ms_ty_is(&body->program->types, s->scrutinee, MS_BUILTIN_Bool) &&
         state_seen(s, ms_check_intern(body->program, "true")) && state_seen(s, ms_check_intern(body->program, "false"));
}

static bool range_overlaps(const MatchIntRange *a, const MatchIntRange *b) {
  if (a->is_unsigned) return a->ulo <= b->uhi && b->ulo <= a->uhi;
  return a->slo <= b->shi && b->slo <= a->shi;
}

static bool state_range_overlaps(const ArmState *s, const MatchIntRange *r) {
  for (uint32_t i = 0; i < s->range_len; i++) if (range_overlaps(&s->ranges[i], r)) return true;
  return false;
}

static bool qualifier_matches(Body *body, const MsExpr *left, MsTy matched) {
  const bool applied = left->kind == MS_E_APPLY && (left->u.apply.left->kind == MS_E_NAME || left->u.apply.left->kind == MS_E_MEMBER) && left->u.apply.types.len != 0;
  const MsExpr *named = applied ? left->u.apply.left : left;
  const MsSymbol *sym = NULL;
  if (named->kind == MS_E_NAME) sym = body_find_local(body, named->u.sym) == NULL ? body_find_symbol(body, named->u.sym) : NULL;
  else if (named->kind == MS_E_MEMBER) { if (!body_find_namespace_member(body, named->u.member.left, named->u.member.name, named->pos, false, &sym)) return true; }
  else return true;
  if (sym == NULL || sym->kind != MS_SYMBOL_TYPE || sym->ty == MS_TY_NONE) return false;
  body_set_ref(body, named->id, body_symbol_ref(body, sym));
  MsTyTable *t = &body->program->types;
  if (!applied) return ms_ty_row(t, sym->ty)->id == ms_ty_row(t, matched)->id;
  MsTyList args = {0};
  const bool fits = body_resolve_head_args(body, left, sym, &args);
  const MsTy qualified = fits ? resolver_apply(body->program, sym->ty, args.ptr, args.len) : MS_TY_NONE;
  ms_ty_list_free(&args);
  return !fits || qualified == matched;
}

static void report_unknown_arm(Body *body, const MsArmPat *pat, MsName name, MsTy scrutinee) {
  MsCheckProgram *p = body->program;
  const MsDef *def = body_def(body, scrutinee);
  MsSpanList names = {0};
  for (size_t i = 0; def != NULL && i < def->cases.len; i++) ms_span_list_push(&names, ms_check_span(p, def->cases.ptr[i].name));
  const MsSpan text = ms_check_span(p, name);
  const MsName owner = ms_ty_row(&p->types, scrutinee)->name;
  MsStrBuild out = ms_strbuild_new();
  MsCode code = MS_CHECK_RESOLUTION;
  const bool upper = text.len != 0 && text.ptr[0] >= 'A' && text.ptr[0] <= 'Z';
  if (pat->bare) ms_check_appendf(p, &out, "'%N' is not a case of %N; a lone lowercase name binds a nullable's payload, but this is not a nullable; use '_' for a catch-all arm, or one of the cases: ", pat->bindings.ptr[0].name, owner);
  else if (text.len == 0) ms_check_appendf(p, &out, "a literal pattern cannot match %N; literals match only Int, String or Bool, so match one of the cases: ", owner);
  else if (pat->bindings.len == 0 && !upper) ms_check_appendf(p, &out, "'%S' is not a case of %N; use '_' for a catch-all arm (it cannot bind a name); cases: ", text, owner);
  else { code = MS_CODE(2001, 4); ms_check_appendf(p, &out, "unknown case %S of %N; cases: ", text, owner); }
  ms_suggest_list(&out, &names, 12);
  if (code == MS_CODE(2001, 4)) (void)ms_suggest_did_you_mean(&out, text, &names);
  ms_check_report(p, body->module, pat->pos, code, ms_strbuild_finish(&out));
  ms_span_list_free(&names);
}

static void check_alternative_pat(Body *body, ArmState *state, const MsArmPat *pat, bool multi) {
  MsCheckProgram *p = body->program;
  const MsTyTable *t = &p->types;
  if (pat->range_end != NULL) {
    body_reportf(body, pat->pos, MS_CHECK_TYPE, "a range pattern requires an integer match value, found %T; match one of the cases instead", state->scrutinee);
    return;
  }
  const bool opt_bind = pat->bare && ms_ty_is(t, state->scrutinee, MS_BUILTIN_Nullable);
  const MsName name = opt_bind ? ms_check_intern(p, "some") : path_name(pat->path);
  const size_t bindings = pat->bare && !opt_bind ? 0 : pat->bindings.len;
  const MsSpan text = ms_check_span(p, name);
  if (ms_span_is_text(text, "_")) {
    if (multi) {
      body_reportf(body, pat->pos, MS_CHECK_TYPE, "wildcard '_' cannot be combined with '|'; write a separate final '_ => ...' arm");
    } else if (state->wildcard || state->index != state->match->u.match.arms.len - 1 || state->seen_len == state->case_count) {
      body_reportf(body, pat->pos, MS_CHECK_TYPE, "unreachable wildcard or wildcard is not last; keep one '_' arm at the end, and only when cases remain");
    }
    state->wildcard = true;
    return;
  }
  if (pat->path != NULL && pat->path->kind == MS_E_MEMBER && ms_ty_is(t, state->scrutinee, MS_BUILTIN_Result)) {
    body_reportf(body, pat->pos, MS_CHECK_TYPE, "a result has no qualified cases; match it with bare ok(value) and error(cause) arms");
  } else if (pat->path != NULL && pat->path->kind == MS_E_MEMBER && !qualifier_matches(body, pat->path->u.member.left, state->scrutinee)) {
    body_reportf(body, pat->pos, MS_CHECK_TYPE,
                 ms_ty_is(t, state->scrutinee, MS_BUILTIN_Nullable) ? "a nullable has no qualified cases; match its value with a bare name and its absence with null"
                                                                    : "pattern belongs to a different alternative; qualify arms with the matched type, %N.<case>", ms_ty_row(t, state->scrutinee)->name);
  }
  uint32_t at = 0;
  const MsTyCase *kase = body_case_of(body, state->scrutinee, name, &at);
  if (kase == NULL) { state->unknown_case = true; report_unknown_arm(body, pat, name, state->scrutinee); }
  if (state_seen(state, name) || state->wildcard) body_reportf(body, pat->pos, MS_CHECK_TYPE, "duplicate or unreachable case %S; each case may be matched once and before any '_' arm", text);
  state_add(state, name);
  if (kase != NULL && kase->fields.len != bindings) body_reportf(body, pat->pos, MS_CHECK_TYPE, "case payload arity mismatch; %S has %zu payload fields, found %zu bindings (use _ to ignore one)", text, (size_t)kase->fields.len, bindings);
}

static bool parse_int_literal_key(MsSpan text, uint64_t *out) {
  if (text.len == 0) return false;
  uint64_t base = 10;
  size_t i = 0;
  if (text.len >= 2 && text.ptr[0] == '0') {
    const uint8_t c = text.ptr[1];
    if (c == 'x' || c == 'X') { base = 16; i = 2; }
    else if (c == 'b' || c == 'B') { base = 2; i = 2; }
    else if (c == 'o' || c == 'O') { base = 8; i = 2; }
  }
  uint64_t val = 0;
  bool any = false;
  for (; i < text.len; i++) {
    const uint8_t c = text.ptr[i];
    if (c == '_') continue;
    uint64_t d = 99;
    if (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
    else if (c >= 'a' && c <= 'f') d = (uint64_t)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') d = (uint64_t)(c - 'A' + 10);
    if (d >= base || val > (UINT64_MAX - d) / base) return false;
    val = val * base + d;
    any = true;
  }
  if (!any) return false;
  *out = val;
  return true;
}

static bool parse_int_bound(const Body *body, const MsExpr *expr, bool is_unsigned, int64_t *sout, uint64_t *uout) {
  MsNames *names = body->program->names;
  if (expr == NULL) return false;
  bool neg = false;
  const MsExpr *num = expr;
  if (expr->kind == MS_E_UNARY && expr->op == MS_U_NEG && expr->u.bin.left != NULL && expr->u.bin.left->kind == MS_E_NUMBER) {
    neg = true;
    num = expr->u.bin.left;
  } else if (expr->kind != MS_E_NUMBER) {
    return false;
  }
  const MsSpan raw = ms_names_span(names, num->u.sym);
  uint8_t b = 0;
  uint64_t mag = 0;
  if (!neg && ms_decode_byte_literal(raw, &b)) mag = b;
  else if (!parse_int_literal_key(raw, &mag)) return false;
  if (is_unsigned) {
    if (neg && mag != 0) return false;
    *uout = mag;
    return true;
  }
  if (neg) {
    if (mag > ((uint64_t)INT64_MAX) + 1u) return false;
    *sout = mag == ((uint64_t)INT64_MAX) + 1u ? INT64_MIN : -(int64_t)mag;
    return true;
  }
  if (mag > (uint64_t)INT64_MAX) return false;
  *sout = (int64_t)mag;
  return true;
}

static MsName literal_key(Body *body, const MsExpr *path) {
  MsNames *names = body->program->names;
  if (path == NULL) return MS_NAME_EMPTY;
  if (path->kind == MS_E_NUMBER) {
    const MsSpan raw = ms_names_span(names, path->u.sym);
    uint8_t b = 0;
    uint64_t iv = 0;
    if (ms_decode_byte_literal(raw, &b)) iv = b;
    else if (!parse_int_literal_key(raw, &iv)) return path->u.sym;
    MsStrBuild key = ms_strbuild_new();
    ms_strbuild_append_u64(&key, iv);
    const MsName name = ms_names_intern(names, ms_strbuild_span(&key));
    ms_strbuild_free(&key);
    return name;
  }
  if (path->kind == MS_E_BOOL) return ms_check_intern(body->program, path->u.flag ? "true" : "false");
  if (path->kind == MS_E_TEXT && path->u.text.len == 1 && path->u.text.ptr[0].expr == NULL) {
    MsStrBuild key = ms_strbuild_new();
    ms_check_appendf(body->program, &key, "\"%S\"", path->u.text.ptr[0].lit);
    const MsName name = ms_names_intern(names, ms_strbuild_span(&key));
    ms_strbuild_free(&key);
    return name;
  }
  if (path->kind == MS_E_UNARY && path->op == MS_U_NEG && path->u.bin.left->kind == MS_E_NUMBER) {
    const MsSpan digits = ms_names_span(names, path->u.bin.left->u.sym);
    uint64_t iv = 0;
    if (parse_int_literal_key(digits, &iv)) {
      if (iv == 0) return ms_check_intern(body->program, "0");
      MsStrBuild key = ms_strbuild_new();
      ms_strbuild_append_byte(&key, '-');
      ms_strbuild_append_u64(&key, iv);
      const MsName name = ms_names_intern(names, ms_strbuild_span(&key));
      ms_strbuild_free(&key);
      return name;
    }
    MsStrBuild key = ms_strbuild_new();
    ms_check_appendf(body->program, &key, "-%S", digits);
    const MsName name = ms_names_intern(names, ms_strbuild_span(&key));
    ms_strbuild_free(&key);
    return name;
  }
  return MS_NAME_EMPTY;
}

static void check_int_range_pat(Body *body, ArmState *state, const MsArmPat *pat) {
  if (!state->is_int) {
    body_reportf(body, pat->pos, MS_CODE(3070, 0), "a range pattern requires an integer match value, found %T; match exact literals or use if/else", state->scrutinee);
    return;
  }
  const MsName lo_key = literal_key(body, pat->path);
  const MsName hi_key = literal_key(body, pat->range_end);
  if (lo_key == MS_NAME_EMPTY || hi_key == MS_NAME_EMPTY) {
    body_reportf(body, pat->pos, MS_CODE(3070, 0), "a range pattern requires integer literals on both sides, such as 0..10 or b'0'..=b'9'");
    return;
  }
  (void)body_expect(body, pat->path, state->scrutinee, (Context){0});
  (void)body_expect(body, pat->range_end, state->scrutinee, (Context){0});
  int64_t slo = 0, shi = 0;
  uint64_t ulo = 0, uhi = 0;
  if (!parse_int_bound(body, pat->path, state->is_unsigned, &slo, &ulo) ||
      !parse_int_bound(body, pat->range_end, state->is_unsigned, &shi, &uhi)) {
    return;
  }
  MatchIntRange r = {.is_unsigned = state->is_unsigned};
  if (state->is_unsigned) {
    const bool empty = pat->range_inclusive ? ulo > uhi : ulo >= uhi;
    if (empty) {
      body_reportf(body, pat->pos, MS_CHECK_TYPE, "empty or reversed match range; make the start smaller than the end (or use '..=' for an inclusive range)");
      return;
    }
    r.ulo = ulo;
    r.uhi = pat->range_inclusive ? uhi : uhi - 1u;
  } else {
    const bool empty = pat->range_inclusive ? slo > shi : slo >= shi;
    if (empty) {
      body_reportf(body, pat->pos, MS_CHECK_TYPE, "empty or reversed match range; make the start smaller than the end (or use '..=' for an inclusive range)");
      return;
    }
    r.slo = slo;
    r.shi = pat->range_inclusive ? shi : shi - 1;
  }
  if (state_range_overlaps(state, &r) || state->wildcard) {
    body_reportf(body, pat->pos, MS_CHECK_TYPE, "overlapping or unreachable match range; each integer value may be covered once and before any '_' arm");
  }
  state->ranges[state->range_len++] = r;
}

static void check_literal_pat(Body *body, ArmState *state, const MsArmPat *pat, bool multi) {
  if (pat->range_end != NULL) {
    check_int_range_pat(body, state, pat);
  } else if (is_wildcard_name(body, pat->path)) {
    if (multi) {
      body_reportf(body, pat->pos, MS_CHECK_TYPE, "wildcard '_' cannot be combined with '|'; write a separate final '_ => ...' arm");
    } else if (state->wildcard || state->index != state->match->u.match.arms.len - 1 || bool_both_seen(body, state)) {
      body_reportf(body, pat->pos, MS_CHECK_TYPE, "unreachable wildcard or wildcard is not last; keep one '_' arm at the end, and only when values remain");
    }
    state->wildcard = true;
  } else {
    const MsName key = literal_key(body, pat->path);
    if (key != MS_NAME_EMPTY) {
      (void)body_expect(body, pat->path, state->scrutinee, (Context){0});
      bool dup = state_seen(state, key) || state->wildcard;
      if (state->is_int) {
        int64_t sv = 0; uint64_t uv = 0;
        if (parse_int_bound(body, pat->path, state->is_unsigned, &sv, &uv)) {
          MatchIntRange pt = {.is_unsigned = state->is_unsigned, .slo = sv, .shi = sv, .ulo = uv, .uhi = uv};
          if (state_range_overlaps(state, &pt)) dup = true;
          state->ranges[state->range_len++] = pt;
        }
      }
      if (dup) body_reportf(body, pat->pos, MS_CHECK_TYPE, "duplicate or unreachable pattern %N; each value may be matched once and before any '_' arm", key);
      state_add(state, key);
    } else {
      body_reportf(body, pat->pos, MS_CODE(3070, 0), "a match on %T takes literal arms such as 1, \"text\" or true, and a final '_ => ...' arm; to bind or compare computed values use if/else", state->scrutinee);
    }
  }
  if (pat->bindings.len != 0) body_reportf(body, pat->pos, MS_CODE(3070, 0), "a literal arm has no payload to bind");
}

static MsTy resolve_contract_pat_target(Body *body, const MsArmPat *pat, bool report_missing_args) {
  MsCheckProgram *p = body->program;
  const MsExpr *path = pat->path;
  const bool applied = path != NULL && path->kind == MS_E_APPLY && path->u.apply.left->kind == MS_E_NAME && path->u.apply.types.len != 0;
  const MsExpr *named = applied ? path->u.apply.left : path;
  const MsSymbol *sym = named != NULL && named->kind == MS_E_NAME && body_find_local(body, named->u.sym) == NULL ? body_find_symbol(body, named->u.sym) : NULL;
  if (sym == NULL || sym->kind != MS_SYMBOL_TYPE) return MS_TY_NONE;
  body_set_ref(body, named->id, body_symbol_ref(body, sym));
  MsTy target = sym->ty;
  const MsTyKind kind = ms_ty_kind(&p->types, target);
  if (kind != MS_TY_TYPE && kind != MS_TY_ALTERNATIVE) return MS_TY_NONE;
  const MsDef *def = body_def(body, target);
  if (def != NULL && def->variables.len > 0 && !applied) {
    if (report_missing_args && !body->quiet) body_reportf(body, pat->pos, MS_CHECK_TYPE, "concrete type pattern requires explicit type arguments; write e.g. Box[Int]");
    return target;
  }
  if (applied) {
    MsTyList args = {0};
    const bool quiet = body->quiet;
    if (!report_missing_args) body->quiet = true;
    const bool fits = body_resolve_head_args(body, path, sym, &args);
    body->quiet = quiet;
    if (fits) target = resolver_apply(p, target, args.ptr, args.len);
    ms_ty_list_free(&args);
    if (!fits) return MS_TY_NONE;
  }
  return target;
}

static void check_contract_pat(Body *body, ArmState *state, const MsArmPat *pat, bool multi) {
  MsCheckProgram *p = body->program;
  if (pat->range_end != NULL) {
    body_reportf(body, pat->pos, MS_CHECK_TYPE, "a range pattern requires an integer match value, found %T; match a concrete type or use '_'", state->scrutinee);
    return;
  }
  if (is_wildcard_name(body, pat->path)) {
    if (multi) body_reportf(body, pat->pos, MS_CHECK_TYPE, "wildcard '_' cannot be combined with '|'; write a separate final '_ => ...' arm");
    else if (state->wildcard || state->index != state->match->u.match.arms.len - 1) body_reportf(body, pat->pos, MS_CHECK_TYPE, "wildcard must appear once and be last; keep a single '_' arm at the end");
    state->wildcard = true;
    return;
  }
  const MsTy target = resolve_contract_pat_target(body, pat, true);
  if (target != MS_TY_NONE) {
    if (!ms_check_implements(p, target, state->scrutinee)) body_reportf(body, pat->pos, MS_CHECK_TYPE, "%T does not implement %T", target, state->scrutinee);
    if (state_seen(state, (MsName)target) || state->wildcard) body_reportf(body, pat->pos, MS_CHECK_TYPE, "duplicate or unreachable concrete type pattern; match each type once and before '_'");
    state_add(state, (MsName)target);
  } else body_reportf(body, pat->pos, MS_CHECK_TYPE, "contract pattern requires a concrete type or enum; name an implementing type like Circle, or use '_'");
  if (pat->bare || pat->bindings.len != 1) body_reportf(body, pat->pos, MS_CHECK_TYPE, "concrete type pattern requires exactly one receiver binding; write 'Type(name) => ...' or 'Type(_) => ...'");
}

static void check_arm(Body *body, ArmState *state, const MsArm *arm) {
  const uint32_t npats = ms_arm_pat_count(arm);
  const bool multi = npats > 1;
  for (uint32_t pi = 0; pi < npats; pi++) {
    const MsArmPat pat = ms_arm_pat_at(arm, pi);
    if (!state->report) {
      if (state->literal) {
        if (literal_key(body, pat.path) != MS_NAME_EMPTY) (void)body_expr(body, pat.path, state->scrutinee);
        if (pat.range_end != NULL && literal_key(body, pat.range_end) != MS_NAME_EMPTY) (void)body_expr(body, pat.range_end, state->scrutinee);
      }
      continue;
    }
    if (state->contract) check_contract_pat(body, state, &pat, multi);
    else if (state->literal) check_literal_pat(body, state, &pat, multi);
    else check_alternative_pat(body, state, &pat, multi);
  }
}

static MsTy contract_pat_type(Body *body, const MsArmPat *pat, MsTy scrutinee) {
  if (pat->path == NULL || ms_ty_kind(&body->program->types, scrutinee) != MS_TY_CONTRACT || pat->bindings.len != 1) return MS_TY_NONE;
  return resolve_contract_pat_target(body, pat, false);
}

static bool pat_binding_is_wild(const Body *body, MsName name) {
  return name == MS_NAME_EMPTY || ms_check_name_is(body->program, name, "_");
}

typedef struct ArmBound { MsName name; MsTy ty; uint32_t local; bool matched; } ArmBound;

static ArmScope arm_statements(Body *body, const MsArm *arm, MsTy scrutinee, ArmState *state) {
  check_arm(body, state, arm);
  const size_t mark = body_scope_mark(body);
  const size_t rmark = body->resolver.names.len;
  const size_t nmark = body_narrow_mark(body);
  const size_t tmark = body->type_refines.len;
  const bool is_meta = body_meta_is_typeinfo_match(body, scrutinee);
  body->depth++;
  const uint32_t npats = ms_arm_pat_count(arm);
  ArmBound *first_bounds = NULL;
  uint32_t first_nbounds = 0;

  for (uint32_t pi = 0; pi < npats; pi++) {
    const MsArmPat pat = ms_arm_pat_at(arm, pi);
    uint32_t index = 0;
    const MsTyCase *kase = pat.range_end == NULL ? arm_case(body, pat.path, scrutinee, &index) : NULL;
    const uint32_t base_local = body->next_local;
    if (kase != NULL) body_set_ref(body, pat.id, (MsRef){.kind = MS_REF_CASE, .index = index, .local = base_local, .owner = scrutinee});
    else if (bare_payload(body, pat.bare, scrutinee) != MS_TY_NONE) body_set_ref(body, pat.id, (MsRef){.kind = MS_REF_CASE, .index = 1, .local = base_local, .owner = scrutinee});
    const MsTy concrete = kase == NULL ? contract_pat_type(body, &pat, scrutinee) : MS_TY_NONE;
    if (concrete != MS_TY_NONE) {
      body_set_ref(body, pat.id, (MsRef){.kind = MS_REF_TYPE, .local = base_local, .owner = scrutinee});
      body_set_type(body, pat.id, concrete);
    }
    const uint32_t declared = pat.bare && kase != NULL ? 0 : pat.bindings.len;
    if (pi == 0) {
      first_bounds = declared > 0 ? MS_ARENA_NEW_ARRAY(&body->program->arena, ArmBound, declared) : NULL;
      MsTy meta_targs[4] = {0};
      uint32_t nmeta_targs = 0;
      for (uint32_t at = 0; at < declared; at++) {
        const MsArmBinding ab = pat.bindings.ptr[at];
        if (is_meta && body_meta_field_is_type_arg(body, kase, at)) {
          if (npats > 1 && !pat_binding_is_wild(body, ab.name) && state->report) {
            body_reportf(body, ab.pos, MS_CHECK_TYPE, "type argument binding %N cannot be combined with '|'; match it in a separate arm or discard with '_'", ab.name);
          }
          const MsTy tv = body_meta_bind_type_arg(body, scrutinee, kase, at, ab);
          if (nmeta_targs < 4) meta_targs[nmeta_targs++] = tv;
          continue;
        }
        const MsTy ty = concrete != MS_TY_NONE ? concrete : kase != NULL ? payload(body, scrutinee, kase, at) : bare_payload(body, pat.bare, scrutinee);
        const uint32_t loc = body_declare(body, ab.name, ty, MS_REF_LOCAL, false, ab.id, pat.pos)->id;
        body_set_type(body, ab.id, ty);
        body_set_ref(body, ab.id, (MsRef){.kind = MS_REF_LOCAL, .local = loc});
        if (state->literal && pat.bare) ms_local_list_last(&body->locals)->rejected = true;
        if (!pat_binding_is_wild(body, ab.name)) {
          first_bounds[first_nbounds++] = (ArmBound){.name = ab.name, .ty = ty, .local = loc};
        }
      }
      if (is_meta && npats == 1 && kase != NULL) body_meta_refine_arm(body, scrutinee, kase, meta_targs, nmeta_targs);
    } else {
      for (uint32_t b = 0; b < first_nbounds; b++) first_bounds[b].matched = false;
      bool mismatch = false;
      for (uint32_t at = 0; at < declared; at++) {
        const MsArmBinding ab = pat.bindings.ptr[at];
        if (is_meta && body_meta_field_is_type_arg(body, kase, at)) {
          if (!pat_binding_is_wild(body, ab.name) && state->report) {
            body_reportf(body, ab.pos, MS_CHECK_TYPE, "type argument binding %N cannot be combined with '|'; match it in a separate arm or discard with '_'", ab.name);
          }
          body_set_ref(body, ab.id, (MsRef){.kind = MS_REF_TYPE});
          continue;
        }
        const MsTy ty = concrete != MS_TY_NONE ? concrete : kase != NULL ? payload(body, scrutinee, kase, at) : bare_payload(body, pat.bare, scrutinee);
        body_set_type(body, ab.id, ty);
        if (pat_binding_is_wild(body, ab.name)) continue;
        uint32_t found = UINT32_MAX;
        for (uint32_t b = 0; b < first_nbounds; b++) {
          if (first_bounds[b].name == ab.name) { found = b; break; }
        }
        if (found == UINT32_MAX || first_bounds[found].matched || first_bounds[found].ty != ty) {
          mismatch = true;
        } else {
          first_bounds[found].matched = true;
          body_set_ref(body, ab.id, (MsRef){.kind = MS_REF_LOCAL, .local = first_bounds[found].local});
        }
      }
      for (uint32_t b = 0; b < first_nbounds; b++) if (!first_bounds[b].matched) mismatch = true;
      if (mismatch && state->report) {
        body_reportf(body, pat.pos, MS_CHECK_TYPE, "alternative patterns combined with '|' must bind the same names with the same types; match them in separate arms or discard differing fields with '_'");
      }
    }
  }

  body_statements(body, arm->body);
  ArmScope kept = {
      .count = body->locals.len - mark,
      .locals = MS_ARENA_NEW_ARRAY(&body->program->arena, MsLocal, body->locals.len - mark + 1),
      .type_count = body->resolver.names.len - rmark,
      .refine_count = body->type_refines.len - tmark,
  };
  for (size_t at = 0; at < kept.count; at++) kept.locals[at] = body->locals.ptr[mark + at];
  if (kept.type_count > 0) {
    kept.type_names = MS_ARENA_NEW_ARRAY(&body->program->arena, MsName, kept.type_count);
    kept.type_vars = MS_ARENA_NEW_ARRAY(&body->program->arena, MsTy, kept.type_count);
    for (size_t at = 0; at < kept.type_count; at++) {
      kept.type_names[at] = body->resolver.names.ptr[rmark + at];
      kept.type_vars[at] = body->resolver.types.ptr[rmark + at];
    }
  }
  if (kept.refine_count > 0) {
    kept.refines = MS_ARENA_NEW_ARRAY(&body->program->arena, BodyTypeRefine, kept.refine_count);
    for (size_t at = 0; at < kept.refine_count; at++) kept.refines[at] = body->type_refines.ptr[tmark + at];
  }
  body->depth--;
  body_scope_reset(body, mark);
  body_narrow_reset(body, nmark);
  ms_name_list_truncate(&body->resolver.names, rmark);
  ms_ty_list_truncate(&body->resolver.types, rmark);
  return kept;
}

static MsTy arm_value(Body *body, const MsArm *arm, const ArmScope *kept, MsTy expected, const ArmState *state) {
  const size_t mark = body_scope_mark(body);
  const size_t rmark = body->resolver.names.len;
  const size_t nmark = body_narrow_mark(body);
  body->depth++;
  for (size_t at = 0; at < kept->count; at++) body_push_local(body, kept->locals[at]);
  for (size_t at = 0; at < kept->type_count; at++) {
    ms_name_list_push(&body->resolver.names, kept->type_names[at]);
    ms_ty_list_push(&body->resolver.types, kept->type_vars[at]);
  }
  for (size_t at = 0; at < kept->refine_count; at++) {
    const BodyTypeRefine r = kept->refines[at];
    if (r.refined != MS_TY_NONE) body_push_type_refine(body, r.var, r.refined);
    else if (r.added_bound != MS_TY_NONE) body_push_bound_refine(body, r.var, r.added_bound);
  }
  const bool settled = expected != MS_TY_NONE && !state->discarded && !body_has_foreign_variable(body, expected);
  const MsTy value = arm->value == NULL ? MS_TY_NONE : settled ? body_expect(body, arm->value, expected, (Context){0}) : body_expr(body, arm->value, expected);
  body->depth--;
  body_scope_reset(body, mark);
  body_narrow_reset(body, nmark);
  ms_name_list_truncate(&body->resolver.names, rmark);
  ms_ty_list_truncate(&body->resolver.types, rmark);
  return value;
}

static bool check_scrutinee(Body *body, const MsExpr *expr, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  const MsTyKind kind = (MsTyKind)ms_ty_kind(t, ty);
  const MsBuiltin bi = ms_ty_builtin(t, ty);
  const bool bad = ty != MS_TY_NONE && kind != MS_TY_VARIABLE && !ms_ty_is(t, ty, MS_BUILTIN_Never) &&
                   kind != MS_TY_ALTERNATIVE && kind != MS_TY_CONTRACT && kind != MS_TY_INVALID &&
                   !ms_builtin_is_int(bi) && bi != MS_BUILTIN_String && bi != MS_BUILTIN_Bool;
  if (body->quiet || !bad) return false;
  body_reportf(body, expr->pos, MS_CHECK_TYPE, "match requires an alternative, contract view, Int, String or Bool, found %T; match on a type with cases, or use if/else", ty);
  return true;
}

static void check_exhaustive(Body *body, const MsExpr *expr, MsTy scrutinee) {
  const MsDef *def = body_def(body, scrutinee);
  MsCheckProgram *p = body->program;
  if (body->quiet || def == NULL || def->kind != MS_TY_ALTERNATIVE || ms_ty_kind(&p->types, scrutinee) != MS_TY_ALTERNATIVE) return;
  const MsDecl *home = p->symbols.ptr[def->symbol].decl;
  if (home == NULL || home->kind != MS_D_ENUM) return;
  uint8_t *seen = MS_ARENA_NEW_ARRAY(&p->arena, uint8_t, def->cases.len + 1);
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    const uint32_t npats = ms_arm_pat_count(arm);
    for (uint32_t pi = 0; pi < npats; pi++) {
      const MsArmPat pat = ms_arm_pat_at(arm, pi);
      uint32_t at = 0;
      if (is_wildcard_name(body, pat.path)) return;
      if (pat.bare && ms_ty_is(&p->types, scrutinee, MS_BUILTIN_Nullable)) {
        for (uint32_t k = 0; k < def->cases.len; k++) if (ms_check_name_is(p, def->cases.ptr[k].name, "some")) seen[k] = 1;
        continue;
      }
      if (pat.range_end != NULL || arm_case(body, pat.path, scrutinee, &at) == NULL) return;
      seen[at] = 1;
    }
  }
  MsSpanList names = {0};
  MsStrBuild arms = ms_strbuild_new();
  size_t shown = 0;
  for (size_t i = 0; i < def->cases.len; i++) {
    if (seen[i]) continue;
    const MsTyCase *k = &def->cases.ptr[i];
    ms_span_list_push(&names, ms_check_span(p, k->name));
    if (shown++ >= 12) continue;
    ms_check_appendf(p, &arms, "%s%N", shown > 1 ? ", '" : "'", k->name);
    for (size_t f = 0; f < k->fields.len; f++) ms_check_appendf(p, &arms, "%s%N", f == 0 ? "(" : ", ", k->fields.ptr[f].name);
    ms_strbuild_append_text(&arms, k->fields.len != 0 ? ") => ...'" : " => ...'");
  }
  if (names.len != 0) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "non-exhaustive match; missing cases: ");
    ms_suggest_list(&text, &names, 12);
    ms_check_appendf(p, &text, ", or add a final '_ => ...' arm; add the arms %S%s", ms_strbuild_span(&arms), names.len > 12 ? ", ..." : "");
    ms_check_report(p, body->module, expr->pos, MS_CODE(3050, 1), ms_strbuild_finish(&text));
  }
  ms_strbuild_free(&arms);
  ms_span_list_free(&names);
}

MsTy body_match(Body *body, const MsExpr *expr, MsTy expected) {
  const MsTy scrutinee = body_expr(body, expr->u.match.scrutinee, MS_TY_NONE);
  const bool outer_quiet = body->quiet;
  body->quiet = check_scrutinee(body, expr, scrutinee) || outer_quiet;
  const MsTyTable *t = &body->program->types;
  const bool alt = ms_ty_kind(t, scrutinee) == MS_TY_ALTERNATIVE;
  if (alt) (void)body_opaque_deniedf(body, expr->pos, scrutinee, MS_CHECK_TYPE, "its cases cannot be matched here");
  const MsDef *def = alt ? body_def(body, scrutinee) : NULL;
  uint32_t total_pats = 0;
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) total_pats += ms_arm_pat_count(expr->u.match.arms.ptr[i]);
  const MsBuiltin bi = scrutinee != MS_TY_NONE ? ms_ty_builtin(t, scrutinee) : MS_BUILTIN_NONE;
  const bool is_int = ms_builtin_is_int(bi);
  ArmState state = {
      .match = expr, .scrutinee = scrutinee, .discarded = body->statement_match == expr,
      .contract = ms_ty_kind(t, scrutinee) == MS_TY_CONTRACT,
      .literal = scrutinee != MS_TY_NONE && (is_int || bi == MS_BUILTIN_String || bi == MS_BUILTIN_Bool),
      .is_int = is_int, .is_unsigned = bi >= MS_BUILTIN_UInt8 && bi <= MS_BUILTIN_UInt64,
      .case_count = def == NULL ? 0 : (uint32_t)def->cases.len,
      .seen = MS_ARENA_NEW_ARRAY(&body->program->arena, MsName, total_pats + 1),
      .ranges = MS_ARENA_NEW_ARRAY(&body->program->arena, MatchIntRange, total_pats + 1),
  };
  state.report = !body->quiet && (state.literal || def != NULL || state.contract);
  MsTy result = expected != MS_TY_NONE && body_has_foreign_variable(body, expected) ? MS_TY_NONE : expected;
  ArmScope *kept = MS_ARENA_NEW_ARRAY(&body->program->arena, ArmScope, expr->u.match.arms.len + 1);
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) { state.index = i; kept[i] = arm_statements(body, expr->u.match.arms.ptr[i], scrutinee, &state); }
  if (state.report && state.literal && !state.wildcard && !bool_both_seen(body, &state)) {
    body_reportf(body, expr->pos, MS_CODE(3050, 1), "non-exhaustive match on %T; add a final '_ => ...' arm", scrutinee);
  }
  if (state.report && state.contract && !state.wildcard) body_reportf(body, expr->pos, MS_CHECK_TYPE, "contract match requires a final wildcard for other implementations; add a last '_' arm");
  check_exhaustive(body, expr, scrutinee);
  bool *open = MS_ARENA_NEW_ARRAY(&body->program->arena, bool, expr->u.match.arms.len + 1);
  bool *waited = MS_ARENA_NEW_ARRAY(&body->program->arena, bool, expr->u.match.arms.len + 1);
  const bool outer_defer = body->defer_uninferred;
  bool any_open = false, saw_never = false;
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const uint32_t uninferred = body->uninferred;
    body->defer_uninferred = result == MS_TY_NONE;
    const MsTy value = arm_value(body, expr->u.match.arms.ptr[i], &kept[i], result == MS_TY_NONE ? expected : result, &state);
    body->defer_uninferred = outer_defer;
    waited[i] = body->uninferred != uninferred;
    if (value != MS_TY_NONE && ms_ty_is(t, value, MS_BUILTIN_Never)) { saw_never = true; continue; }
    const bool complete = !ms_ty_has_invalid(t, value) && !body_has_foreign_variable(body, value);
    if (complete && any_open && ms_ty_has_invalid(t, result)) {
      for (uint32_t before = 0; before < i; before++) if (open[before]) { (void)arm_value(body, expr->u.match.arms.ptr[before], &kept[before], value, &state); waited[before] = false; }
      result = value;
      any_open = false;
      continue;
    }
    open[i] = expr->u.match.arms.ptr[i]->value != NULL && !complete;
    any_open = any_open || open[i];
    result = result == MS_TY_NONE ? value : result;
  }
  if (result == MS_TY_NONE && saw_never) result = body_primitive(body, MS_BUILTIN_Never);
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) if (waited[i]) (void)arm_value(body, expr->u.match.arms.ptr[i], &kept[i], result, &state);
  body->quiet = outer_quiet;
  return result;
}

bool body_is_opaque_here(const Body *body, MsTy ty) {
  const MsDef *def = body_def(body, ty);
  return def != NULL && ms_check_def_opaque(body->program, def) &&
         body->program->symbols.ptr[def->symbol].module != body->module;
}

bool body_opaque_deniedf(Body *body, MsPos pos, MsTy ty, MsCode code, const char *fmt, ...) {
  if (body->quiet || !body_is_opaque_here(body, ty)) return false;
  const MsDef *def = body_def(body, ty);
  const MsSymbol *home = &body->program->symbols.ptr[def->symbol];
  MsStrBuild what = ms_strbuild_new();
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(body->program, &what, NULL, fmt, &ap);
  va_end(ap);
  const MsSpan file = ms_check_span(body->program, body->program->modules.ptr[home->module].id);
  body_reportf(body, pos, code, "%T is opaque outside %S: %S; use the functions %S exports", ty, file, ms_strbuild_span(&what), file);
  ms_strbuild_free(&what);
  return true;
}

static void check_result_enclosing(Body *body, MsPos pos, MsTy enclosing, bool is_for_stream, bool in_lambda) {
  if (ms_ty_unwrap_result(&body->program->types, enclosing) != MS_TY_NONE) return;
  if (is_for_stream && in_lambda) body_reportf(body, pos, MS_CHECK_TYPE, "iterating a ReadStream inside a lambda propagates errors from the lambda, whose result is %T; write the lambda's result as a Result, or call '.next()' in a loop to handle errors", enclosing);
  else if (is_for_stream) body_reportf(body, pos, MS_CHECK_TYPE, "iterating a ReadStream propagates read errors, so the enclosing function must return a Result; declare this function to return T!, or call '.next()' in a loop to handle errors");
  else if (in_lambda) body_reportf(body, pos, MS_CHECK_TYPE, "'?' inside a lambda returns from the lambda, whose result is %T; write the lambda's result as a Result, as in `fn(x T) U! => ...`, or handle the failure with 'if value := x', 'match' or a loop", enclosing);
  else body_reportf(body, pos, MS_CHECK_TYPE, "'?' requires an enclosing Result; declare this function to return T!, or use 'if value := x', '.get_or(default)', or '.get()'");
}

static void report_optional_try(Body *body, MsPos pos, MsTy result) {
  body_reportf(body, pos, MS_CHECK_TYPE, "%s",
               ms_ty_is(&body->program->types, result, MS_BUILTIN_Result)
                   ? "'?' on a nullable leaves the function when the value is absent, but this function returns a Result; turn the absence into an error with 'ok_or(x, Error(\"...\"))?', or use 'if x != null'"
                   : "'?' on a nullable leaves the function when the value is absent, so the function must return a nullable or Void; declare it to return T?, or use 'if x != null', or 'x or default'");
}

void body_check_try(Body *body, const MsExpr *expr, MsTy operand) {
  if (body->quiet || operand == MS_TY_NONE) return;
  const MsTyTable *t = &body->program->types;
  const bool opt = ms_ty_unwrap_nullable(t, operand) != MS_TY_NONE, res = ms_ty_unwrap_result(t, operand) != MS_TY_NONE;
  if (!opt && !res) { body_reportf(body, expr->pos, MS_CHECK_TYPE, "'?' requires a Result or a nullable, found %T; apply '?' to a value of type T! or T?", operand); return; }
  if (body->result == MS_TY_NONE) { ms_pending_try_list_push(&body->pending_tries, (MsPendingTry){expr->pos, operand, false}); return; }
  if (opt) { if (!ms_ty_is(t, body->result, MS_BUILTIN_Nullable) && !ms_ty_is(t, body->result, MS_BUILTIN_Void)) report_optional_try(body, expr->pos, body->result); return; }
  check_result_enclosing(body, expr->pos, body->result, false, false);
}

void body_check_for_stream(Body *body, MsPos pos, MsTy next_result) {
  if (body->quiet || next_result == MS_TY_NONE) return;
  if (body->result == MS_TY_NONE) ms_pending_try_list_push(&body->pending_tries, (MsPendingTry){pos, next_result, true});
  else check_result_enclosing(body, pos, body->result, true, false);
}

void body_check_pending_try(Body *body, size_t start, MsTy result) {
  if (result == MS_TY_NONE || start >= body->pending_tries.len) return;
  const MsTyTable *t = &body->program->types;
  const bool opt_ret = ms_ty_is(t, result, MS_BUILTIN_Nullable) || ms_ty_is(t, result, MS_BUILTIN_Void);
  for (size_t i = start; i < body->pending_tries.len; i++) {
    const MsPendingTry e = body->pending_tries.ptr[i];
    if (!e.is_for_stream && ms_ty_unwrap_nullable(t, e.operand) != MS_TY_NONE) { if (!opt_ret) report_optional_try(body, e.pos, result); }
    else check_result_enclosing(body, e.pos, result, e.is_for_stream, true);
  }
}

void body_check_call_statement(Body *body, const MsStmt *stmt, MsTy value) {
  const MsTyTable *t = &body->program->types;
  if (body->quiet || value == MS_TY_NONE || stmt == body->bench_last || ms_ty_is_invalid(t, value)) return;
  const MsExpr *expr = stmt->u.expr;
  if (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY) {
    if (!ms_ty_is(t, value, MS_BUILTIN_Void)) body_reportf(body, expr->pos, MS_CHECK_TYPE, "a standalone '?' requires a Void success value, found %T; use 'name := call()?' to keep the value or 'return call()?' to return it", value);
    return;
  }
  if (!ms_ty_is(t, value, MS_BUILTIN_Result) || ms_ty_is_invalid(t, ms_ty_args(t, value)[0])) return;
  body_reportf(body, stmt->pos, MS_CODE(3000, 5), "this statement discards %T, so a failure would be lost; write a trailing '?' to propagate it, 'if value := x' or 'match' to handle it, or 'void ...' to drop it on purpose", value);
}

size_t body_narrow_mark(const Body *body) { return body->narrowed.len; }
void body_narrow_reset(Body *body, size_t mark) {
  while (body->narrowed.len > mark) {
    const BodyNarrow *e = &body->narrowed.ptr[--body->narrowed.len];
    if (e->local == SIZE_MAX) body_pop_type_refine(body);
    else body->locals.ptr[e->local].narrowed = e->previous;
  }
}
void body_narrow(Body *body, const MsExpr *cond, bool truth) {
  if (cond->kind == MS_E_UNARY && cond->op == MS_U_NOT) { body_narrow(body, cond->u.bin.left, !truth); return; }
  if (cond->kind == MS_E_CALL) { body_narrow_meta_cond(body, cond, truth); return; }
  if (cond->kind != MS_E_BINARY) return;
  const MsBinaryOp op = (MsBinaryOp)cond->op;
  if ((op == MS_B_AND && truth) || (op == MS_B_OR && !truth)) { body_narrow(body, cond->u.bin.left, truth); body_narrow(body, cond->u.bin.right, truth); return; }
  if ((op != MS_B_EQ && op != MS_B_NE) || truth != (op == MS_B_NE)) return;
  const MsExpr *l = cond->u.bin.left, *r = cond->u.bin.right;
  const MsExpr *name = body_is_none_name(body, r) ? l : body_is_none_name(body, l) ? r : NULL;
  const MsLocal *found = name != NULL && name->kind == MS_E_NAME ? body_find_local(body, name->u.sym) : NULL;
  const MsTy eff = found != NULL ? body_apply_refine(body, found->ty) : MS_TY_NONE;
  const MsTy inner = eff != MS_TY_NONE ? ms_ty_unwrap_nullable(&body->program->types, eff) : MS_TY_NONE;
  if (found == NULL || found->is_var || found->rejected || found->narrowed != MS_TY_NONE || inner == MS_TY_NONE) return;
  const size_t idx = (size_t)(found - body->locals.ptr);
  body_narrow_list_push(&body->narrowed, (BodyNarrow){.local = idx, .previous = found->narrowed});
  body->locals.ptr[idx].narrowed = inner;
}
bool body_block_exits(const Body *body, MsStmts stmts) {
  if (stmts.len == 0) return false;
  const MsStmt *last = stmts.ptr[stmts.len - 1];
  if (last->kind == MS_S_RETURN || last->kind == MS_S_BREAK || last->kind == MS_S_CONTINUE) return true;
  if (last->kind == MS_S_CALL) return last->u.expr != NULL && ms_ty_is(&body->program->types, ms_facts_type(body->facts, last->u.expr->id), MS_BUILTIN_Never);
  return last->kind == MS_S_IF && last->u.branch.binding == NULL && last->u.branch.else_body.len != 0 && body_block_exits(body, last->u.branch.body) && body_block_exits(body, last->u.branch.else_body);
}
bool body_use_is_narrowed(const Body *body, const MsExpr *expr) {
  for (size_t i = body->facts->conversions.len; i > 0; i--) {
    const MsConversion *c = &body->facts->conversions.ptr[i - 1];
    if (c->node == expr->id && c->kind == MS_CONV_NARROW) return true;
  }
  return false;
}
void body_note_narrowing(Body *body, const MsExpr *expr, MsTy read) {
  const MsLocal *local = body_find_local(body, expr->u.sym);
  if (local == NULL || local->narrowed == MS_TY_NONE) return;
  const MsTy narrowed = body_apply_refine(body, local->narrowed);
  if (narrowed != read) return;
  const MsTy from = body_apply_refine(body, local->ty);
  body_set_type(body, expr->id, from);
  if (!body_use_is_narrowed(body, expr)) ms_facts_add_conversion(body->facts, &(MsConversion){expr->id, MS_CONV_NARROW, from, read});
}
