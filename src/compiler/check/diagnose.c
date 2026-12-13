/* compiler/check/diagnose.c: suggestions, assignability, conversions, fixes, and type/member/binding diagnostics. */
#include "abi/prelude.h"
#include "base/chars.h"
#include "base/sort.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/parse.h"
#include "compiler/syntax/walk.h"

/* ---- near-miss suggestions ---- */

static size_t edit_distance(MsSpan a, MsSpan b) {
  enum { MAX = 64 };
  if (a.len > MAX || b.len > MAX) return MAX;
  size_t prev[MAX + 1], cur[MAX + 1];
  for (size_t j = 0; j <= b.len; j++) prev[j] = j;
  for (size_t i = 1; i <= a.len; i++) {
    cur[0] = i;
    for (size_t j = 1; j <= b.len; j++) {
      const size_t cost = ms_ascii_to_lower(a.ptr[i - 1]) != ms_ascii_to_lower(b.ptr[j - 1]);
      size_t best = prev[j] + 1;
      if (cur[j - 1] + 1 < best) best = cur[j - 1] + 1;
      cur[j] = prev[j - 1] + cost < best ? prev[j - 1] + cost : best;
    }
    for (size_t j = 0; j <= b.len; j++) prev[j] = cur[j];
  }
  return prev[b.len];
}

static bool related(MsSpan a, MsSpan b) {
  const size_t n = a.len < b.len ? a.len : b.len;
  for (size_t i = 0; i < n; i++) if (ms_ascii_to_lower(a.ptr[i]) != ms_ascii_to_lower(b.ptr[i])) return false;
  return true;
}

bool ms_suggest_closest(MsSpan name, const MsSpanList *candidates, MsSpan *best) {
  if (name.len < 3) return false;
  const size_t limit = (name.len + 1) / 3 < 3 ? (name.len + 1) / 3 : 3;
  const size_t prefix_limit = (name.len + 2) / 3 < 3 ? (name.len + 2) / 3 : 3;
  bool found = false, best_unrel = false;
  size_t best_dist = 0;
  for (size_t i = 0; i < candidates->len; i++) {
    const MsSpan cand = candidates->ptr[i];
    if (ms_span_equal(cand, name)) continue;
    const size_t dist = edit_distance(name, cand);
    const bool unrel = !related(name, cand);
    if (dist > (unrel ? limit : prefix_limit)) continue;
    if (!found || dist < best_dist || (dist == best_dist && !unrel && best_unrel) ||
        (dist == best_dist && unrel == best_unrel && ms_span_compare(cand, *best) < 0)) {
      *best = cand; found = true; best_dist = dist; best_unrel = unrel;
    }
  }
  return found;
}

bool ms_suggest_did_you_mean(MsStrBuild *out, MsSpan name, const MsSpanList *candidates) {
  MsSpan best = {0};
  if (!ms_suggest_closest(name, candidates, &best)) return false;
  ms_strbuild_append_text(out, "; did you mean '"); ms_strbuild_append(out, best); ms_strbuild_append_text(out, "'?");
  return true;
}

void ms_suggest_list(MsStrBuild *out, const MsSpanList *names, size_t limit) {
  MsSpanList sorted = {0};
  for (size_t i = 0; i < names->len; i++) if (names->ptr[i].len != 0) ms_span_list_push(&sorted, names->ptr[i]);
  ms_sort((uint8_t *)(void *)sorted.ptr, sorted.len, sizeof(MsSpan), ms_sort_compare_spans, NULL);
  size_t written = 0; bool more = false;
  for (size_t i = 0; i < sorted.len; i++) {
    if (i != 0 && ms_span_equal(sorted.ptr[i], sorted.ptr[i - 1])) continue;
    if (written == limit) { more = true; break; }
    if (written++ != 0) ms_strbuild_append_text(out, ", ");
    ms_strbuild_append(out, sorted.ptr[i]);
  }
  if (more) ms_strbuild_append_text(out, ", ...");
  ms_span_list_free(&sorted);
}

/* ---- assignability & conversions ---- */

static MsTy result_ok_arg(const MsTyTable *t, MsTy ty) {
  return ms_ty_is(t, ty, MS_BUILTIN_Result) && ms_ty_arg_count(t, ty) > 0 ? ms_ty_args(t, ty)[0] : MS_TY_NONE;
}
static bool has_generic_operation(const Body *body, MsTy contract) {
  const MsDef *def = body_def(body, contract);
  for (size_t i = 0; def != NULL && i < def->operations.len; i++) if (def->operations.ptr[i].variables.len != 0) return true;
  return false;
}
static bool interface_assignable(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *t = &body->program->types;
  return ms_ty_kind(t, expected) == MS_TY_CONTRACT && ms_ty_kind(t, actual) != MS_TY_CONTRACT &&
         !has_generic_operation(body, expected) && ms_check_implements(body->program, actual, expected);
}
static bool void_pointer_assignable(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *t = &body->program->types;
  if (!body_is_raw_ptr(t, actual) || !body_is_raw_ptr(t, expected) ||
      (ms_ty_is(t, actual, MS_BUILTIN_ConstPtr) && ms_ty_is(t, expected, MS_BUILTIN_Ptr))) return false;
  return ms_ty_is(t, ms_ty_args(t, actual)[0], MS_BUILTIN_Void) ||
         (body->c_call_arg && ms_ty_is(t, ms_ty_args(t, expected)[0], MS_BUILTIN_Void));
}
static bool reads_where_var_expected(const MsTyTable *t, MsTy actual, MsTy expected) {
  if (ms_ty_kind(t, actual) != MS_TY_FUNCTION || ms_ty_kind(t, expected) != MS_TY_FUNCTION ||
      ms_ty_param_count(t, actual) != ms_ty_param_count(t, expected) ||
      ms_ty_result(t, actual) != ms_ty_result(t, expected) ||
      ms_ty_result_ref(t, actual) != ms_ty_result_ref(t, expected)) return false;
  const MsTyParam *a = ms_ty_params(t, actual), *e = ms_ty_params(t, expected);
  const uint8_t vm = MS_PARAM_VAR | MS_PARAM_MOVE, modes = vm | MS_PARAM_HOLD;
  bool differs = false;
  for (size_t i = 0; i < ms_ty_param_count(t, actual); i++) {
    const bool borrows = (a[i].flags & vm) == (e[i].flags & vm) || (a[i].flags & vm) == 0;
    const bool holds_ok = (a[i].flags & MS_PARAM_HOLD) == 0 || (e[i].flags & MS_PARAM_HOLD) != 0;
    if (a[i].ty != e[i].ty || !borrows || !holds_ok) return false;
    differs = differs || (a[i].flags & modes) != (e[i].flags & modes);
  }
  return differs;
}
static bool assignable(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *t = &body->program->types;
  if (actual == expected || ms_ty_is(t, actual, MS_BUILTIN_Never) || ms_ty_has_invalid(t, actual) ||
      ms_ty_has_invalid(t, expected) || ms_ty_shape(&body->program->types, actual) == ms_ty_shape(&body->program->types, expected)) return true;
  const MsTy stored = ms_ty_unref(t, expected);
  if (stored != expected) return assignable(body, actual, stored);
  const MsTyRow *l = ms_ty_row(t, actual), *r = ms_ty_row(t, expected);
  if ((l->open || r->open) && l->id == r->id && l->arg_count == r->arg_count) return true;
  const MsTy inner = ms_ty_unwrap_nullable(t, expected);
  if (inner != MS_TY_NONE && (ms_ty_unwrap_nullable(t, inner) == MS_TY_NONE || ms_ty_is(t, actual, MS_BUILTIN_Nullable)) &&
      assignable(body, actual, inner)) return true;
  return reads_where_var_expected(t, actual, expected) || interface_assignable(body, actual, expected) ||
         void_pointer_assignable(body, actual, expected);
}

/* ---- auto-fixes & mismatch reporting ---- */

static bool promise_wait_fits(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *t = &body->program->types;
  return ms_ty_is(t, actual, MS_BUILTIN_Promise) && ms_ty_arg_count(t, actual) == 1 &&
         ms_ty_is(t, expected, MS_BUILTIN_Result) && ms_ty_arg_count(t, expected) == 1 &&
         ms_ty_args(t, actual)[0] == ms_ty_args(t, expected)[0];
}
static bool uncalled_function(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *t = &body->program->types;
  if (ms_ty_kind(t, actual) != MS_TY_FUNCTION || ms_ty_kind(t, expected) == MS_TY_FUNCTION || ms_ty_param_count(t, actual) != 0) return false;
  const MsTy res = ms_ty_result(t, actual);
  return res == expected || (ms_builtin_is_int(ms_ty_builtin(t, res)) && ms_builtin_is_int(ms_ty_builtin(t, expected)));
}
bool body_expr_is_atomic(const MsExpr *e) {
  return e->kind == MS_E_NAME || e->kind == MS_E_MEMBER || e->kind == MS_E_CALL || e->kind == MS_E_INDEX ||
         e->kind == MS_E_APPLY || e->kind == MS_E_LIST || e->kind == MS_E_MAP;
}
static bool all_digits(MsSpan s) {
  for (size_t i = 0; i < s.len; i++) if (s.ptr[i] < '0' || s.ptr[i] > '9') return false;
  return s.len != 0;
}
static void rewrite(Body *body, MsSpan src, const MsExpr *expr, const char *pre, const char *suf, bool method) {
  const MsPos start = ms_expr_start(expr); MsSpan text = {0};
  if (expr->end.offset <= start.offset || !ms_span_slice(src, start.offset, expr->end.offset, &text)) return;
  MsStrBuild out = ms_strbuild_new(); const bool parens = method && !body_expr_is_atomic(expr);
  ms_check_appendf(body->program, &out, "%s%s%S%s%s", pre, parens ? "(" : "", text, parens ? ")" : "", suf);
  ms_check_attach_fix(body->program, start, expr->end, ms_strbuild_finish(&out));
}
static void attach_to_float_fix(Body *body, MsSpan src, const MsExpr *expr, bool fallback) {
  MsSpan text = {0}; const MsPos start = ms_expr_start(expr);
  if (expr->kind == MS_E_NUMBER) {
    if (ms_span_slice(src, start.offset, expr->end.offset, &text) && all_digits(text)) { rewrite(body, src, expr, "", ".0", false); return; }
    if (!fallback) return;
  }
  rewrite(body, src, expr, "", ".to_float()", true);
}
static void attach_fix(Body *body, const MsExpr *expr, MsTy actual, MsTy expected) {
  const MsTyTable *t = &body->program->types;
  if (promise_wait_fits(body, actual, expected)) { rewrite(body, body->source, expr, "", ".wait()", true); return; }
  if (uncalled_function(body, actual, expected)) { if (body_expr_is_atomic(expr)) rewrite(body, body->source, expr, "", "()", false); return; }
  if (ms_ty_is(t, actual, MS_BUILTIN_Int) && ms_ty_is(t, expected, MS_BUILTIN_Float)) { attach_to_float_fix(body, body->source, expr, true); return; }
  if ((ms_ty_is(t, actual, MS_BUILTIN_Int) || ms_ty_is(t, actual, MS_BUILTIN_Float) || ms_ty_is(t, actual, MS_BUILTIN_Bool)) && ms_ty_is(t, expected, MS_BUILTIN_String)) {
    const MsPos start = ms_expr_start(expr); MsSpan text = {0};
    if (expr->end.offset <= start.offset || !ms_span_slice(body->source, start.offset, expr->end.offset, &text)) return;
    if (expr->kind == MS_E_NUMBER && all_digits(text)) { rewrite(body, body->source, expr, "\"", "\"", false); return; }
    for (size_t i = 0; i < text.len; i++) if (text.ptr[i] == '"' || text.ptr[i] == '{' || text.ptr[i] == '}' || text.ptr[i] == '\n') return;
    rewrite(body, body->source, expr, "f\"{", "}\"", false);
    return;
  }
  if (ms_ty_is(t, actual, MS_BUILTIN_String) && ms_ty_is(t, expected, MS_BUILTIN_Error)) rewrite(body, body->source, expr, "Error(", ")", false);
}

bool body_is_none_type(const Body *body, MsTy actual) {
  const MsTyTable *t = &body->program->types; const MsTy inner = ms_ty_unwrap_nullable(t, actual);
  if (inner == MS_TY_NONE || ms_ty_kind(t, inner) != MS_TY_VARIABLE || !ms_ty_row(t, actual)->open || ms_ty_row(t, actual)->def == 0) return false;
  const MsDef *def = ms_defs_get(&body->program->defs, ms_ty_row(t, actual)->def);
  return def->variables.len == 1 && def->variables.ptr[0] == inner;
}
void body_report_uninferred_none(Body *body, MsPos pos) {
  if (!body->quiet) body_reportf(body, pos, MS_CODE(3080, 1), "cannot infer type of null");
}

bool body_is_assignable(Body *body, MsTy actual, MsTy expected) { return assignable(body, actual, expected); }

MsTy body_shared_inner(const MsTyTable *types, MsTy ty) {
  return ty != MS_TY_NONE && ms_ty_is(types, ty, MS_BUILTIN_Shared) && ms_ty_arg_count(types, ty) == 1
             ? ms_ty_args(types, ty)[0]
             : MS_TY_NONE;
}

void body_add_shared_borrow(Body *body, const MsExpr *expr, MsTy from, MsTy to) {
  if (ms_facts_conversion_of(body->facts, expr->id, MS_CONV_SHARED_BORROW) == NULL) {
    ms_facts_add_conversion(body->facts, &(MsConversion){expr->id, MS_CONV_SHARED_BORROW, from, to});
  }
}

void body_check_assignable(Body *body, const MsExpr *expr, MsTy actual, MsTy expected, Context context) {
  if (body->quiet || expected == MS_TY_NONE || actual == MS_TY_NONE || assignable(body, actual, expected)) return;
  const MsTyTable *t = &body->program->types;
  const bool is_null = body_is_none_type(body, actual);
  if (is_null && ms_ty_kind(t, expected) == MS_TY_CONTRACT) { body_report_uninferred_none(body, expr->pos); return; }
  MsStrBuild text = ms_strbuild_new();
  if (is_null) ms_check_appendf(body->program, &text, "expected %T, found null", expected);
  else ms_check_appendf(body->program, &text, "expected %T, found %T", expected, actual);
  body_context_append(body, context, &text);
  const MsTy shared_inner = is_null ? MS_TY_NONE : body_shared_inner(t, actual);
  if (shared_inner != MS_TY_NONE && assignable(body, shared_inner, expected)) {
    ms_check_appendf(body->program, &text, "; %T is shared: call `edit(...)` for a mutable borrow, or `take(...)` / `borrow(...).clone()` for an owned %T", actual, expected);
  } else if (!is_null && ms_ty_kind(t, expected) == MS_TY_CONTRACT && !ms_ty_is_invalid(t, actual)) {
    if (has_generic_operation(body, expected)) ms_check_appendf(body->program, &text, "; %T has generic operations and cannot type a value", expected);
    else {
      MsStrBuild gap = ms_strbuild_new();
      if (!ms_check_shape_gap(body->program, actual, expected, &gap) && ms_strbuild_length(&gap) != 0)
        ms_check_appendf(body->program, &text, "; %T does not satisfy %T (%S)", actual, expected, ms_strbuild_span(&gap));
      ms_strbuild_free(&gap);
    }
  }
  ms_check_report(body->program, body->module, expr->pos, ms_ty_is(t, expected, MS_BUILTIN_Hashable) ? MS_CODE(3021, 0) : MS_CODE(3001, 1), ms_strbuild_finish(&text));
  if (!is_null) attach_fix(body, expr, actual, expected);
}

MsTy body_expect(Body *body, const MsExpr *expr, MsTy expected, Context context) {
  const MsTy actual = body_expr(body, expr, expected); const MsTyTable *t = &body->program->types;
  const bool closed = expr->kind == MS_E_LAMBDA && expected != MS_TY_NONE && actual != MS_TY_NONE &&
                      ms_ty_kind(t, expected) == MS_TY_FUNCTION && ms_ty_kind(t, actual) == MS_TY_FUNCTION &&
                      ms_ty_param_count(t, expected) == ms_ty_param_count(t, actual) &&
                      !ms_ty_has_variable(t, expected) && !ms_ty_has_variable(t, actual) && expr->u.lambda.result != NULL;
  if (expr->kind != MS_E_LAMBDA || closed) body_check_assignable(body, expr, actual, expected, context);
  return actual;
}

void body_report_empty_literal(Body *body, const MsExpr *expr) {
  for (size_t i = 0; i < body->program->diagnostics.len; i++)
    if (ms_check_is_resolution(body->program->diagnostics.ptr[i].phase) && body->program->diagnostics.ptr[i].module == body->module) return;
  ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(3080, 1), "%s",
                   expr->kind == MS_E_LIST ? "cannot infer list element type" : "cannot infer map key and value types");
}

static void record_conversion(Body *body, const MsExpr *expr, MsConversionKind kind, MsTy from, MsTy to) {
  ms_facts_add_conversion(body->facts, &(MsConversion){expr->id, kind, from, to});
}

void body_convert(Body *body, const MsExpr *expr, MsTy actual, MsTy expected) {
  const MsTyTable *t = &body->program->types;
  if (actual == MS_TY_NONE || expected == MS_TY_NONE || actual == expected || ms_ty_is_invalid(t, actual) ||
      ms_ty_is_invalid(t, expected) || ms_ty_is(t, actual, MS_BUILTIN_Never)) return;
  const MsTy stored = ms_ty_unref(t, expected);
  if (stored != expected) {
    body_convert(body, expr, actual, stored);
    if (assignable(body, actual, stored)) record_conversion(body, expr, MS_CONV_REF, stored, expected);
    return;
  }
  const MsTy payload = ms_ty_unwrap_nullable(t, expected);
  if (payload != MS_TY_NONE) {
    if (payload == actual || interface_assignable(body, actual, payload) || void_pointer_assignable(body, actual, payload))
      record_conversion(body, expr, MS_CONV_OPTIONAL_WRAP, actual, expected);
    return;
  }
  if (interface_assignable(body, actual, expected)) record_conversion(body, expr, MS_CONV_INTERFACE_VIEW, actual, expected);
  else if ((ms_ty_kind(t, actual) == MS_TY_FUNCTION && ms_ty_kind(t, expected) == MS_TY_FUNCTION &&
            ms_ty_shape(&body->program->types, actual) == ms_ty_shape(&body->program->types, expected)) ||
           reads_where_var_expected(t, actual, expected))
    record_conversion(body, expr, MS_CONV_FUNCTION_VALUE, actual, expected);
}

/* ---- binary operand mismatch ---- */

static bool is_simple(const MsTyTable *t, MsTy ty) {
  const MsBuiltin b = ms_ty_builtin(t, ty);
  return ms_builtin_is_int(b) || ms_builtin_is_float(b) || b == MS_BUILTIN_BigInt || b == MS_BUILTIN_Decimal || b == MS_BUILTIN_Bool || b == MS_BUILTIN_String;
}
static bool odd_beside_simple(const MsTyTable *t, MsTy odd, MsTy other) {
  return is_simple(t, other) && (ms_ty_unwrap_nullable(t, odd) != MS_TY_NONE || result_ok_arg(t, odd) != MS_TY_NONE || ms_ty_kind(t, odd) == MS_TY_FUNCTION);
}
static bool operands_differ(const Body *body, MsBinaryOp op, MsTy left, MsTy right) {
  const MsTyTable *t = &body->program->types;
  if (left == right) return false;
  if (is_simple(t, left) && is_simple(t, right)) return true;
  if (op == MS_B_EQ || op == MS_B_NE)
    return ms_ty_unwrap_nullable(t, left) != right && ms_ty_unwrap_nullable(t, right) != left &&
           !ms_ty_is(t, left, MS_BUILTIN_Never) && !ms_ty_is(t, right, MS_BUILTIN_Never);
  return odd_beside_simple(t, left, right) || odd_beside_simple(t, right, left);
}

bool body_report_operand_mismatch(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  if (!operands_differ(body, op, left, right)) return false;
  if (body->quiet) return true;
  body_reportf(body, expr->pos, MS_CODE(3001, 0), "operator operands require the same type, found %T %s %T", left, ms_binary_str(op), right);
  const MsTyTable *t = &body->program->types; const MsSpan src = body->program->modules.ptr[body->module].source;
  if (uncalled_function(body, left, right) && body_expr_is_atomic(expr->u.bin.left)) rewrite(body, src, expr->u.bin.left, "", "()", false);
  else if (uncalled_function(body, right, left) && body_expr_is_atomic(expr->u.bin.right)) rewrite(body, src, expr->u.bin.right, "", "()", false);
  else if (ms_ty_is(t, left, MS_BUILTIN_Int) && ms_ty_is(t, right, MS_BUILTIN_Float)) {
    const size_t at = expr->pos.offset + (op == MS_B_ADD || op == MS_B_SUB || op == MS_B_MUL || op == MS_B_DIV || op == MS_B_REM || op == MS_B_BITAND || op == MS_B_BITOR || op == MS_B_BITXOR ? 1 : 2);
    if (!(at < src.len && src.ptr[at] == '=')) attach_to_float_fix(body, src, expr->u.bin.left, false);
  } else if (ms_ty_is(t, left, MS_BUILTIN_Float) && ms_ty_is(t, right, MS_BUILTIN_Int)) attach_to_float_fix(body, src, expr->u.bin.right, false);
  return true;
}

/* ---- unknown member, case, and binding diagnostics ---- */

static void member_names(Body *body, MsTy receiver, MsSpanList *out) {
  MsCheckProgram *p = body->program; const MsDef *def = body_def(body, receiver);
  if (def != NULL && ms_ty_kind(&p->types, receiver) == MS_TY_TYPE)
    for (size_t i = 0; i < def->fields.len; i++) ms_span_list_push(out, ms_check_span(p, def->fields.ptr[i].name));
  for (size_t i = 0; def != NULL && i < def->operations.len; i++) ms_span_list_push(out, ms_check_span(p, def->operations.ptr[i].name));
  ms_check_native_names(p, receiver, out);
  for (size_t i = 0; i < p->methods.len; i++) {
    const MsMethodEntry *e = &p->methods.ptr[i]; MsTyList bound = {0};
    for (uint32_t at = 0; at < e->shared; at++) ms_ty_list_push(&bound, MS_TY_NONE);
    if (ms_check_unify_receiver(&p->types, e->receiver, receiver, e->variables.ptr, e->shared, bound.ptr) &&
        ms_check_bounds_satisfied(p, e->variables.ptr, e->shared, bound.ptr))
      ms_span_list_push(out, ms_check_span(p, e->name));
    ms_ty_list_free(&bound);
  }
}

static bool unmet_member_bound(Body *body, MsTy receiver, MsName name, MsStrBuild *out) {
  MsCheckProgram *p = body->program; MsTyTable *t = &p->types;
  for (size_t i = 0; i < p->methods.len; i++) {
    const MsMethodEntry *e = &p->methods.ptr[i]; if (e->name != name) continue;
    MsTyList bound = {0}; for (uint32_t at = 0; at < e->shared; at++) ms_ty_list_push(&bound, MS_TY_NONE);
    if (ms_check_unify_receiver(t, e->receiver, receiver, e->variables.ptr, e->shared, bound.ptr)) {
      for (uint32_t at = 0; at < e->shared; at++) {
        const MsTy actual = bound.ptr[at]; const MsTyVariable *rec = ms_ty_variable(t, e->variables.ptr[at]);
        for (size_t k = 0; actual != MS_TY_NONE && rec != NULL && k < rec->bounds.len; k++) {
          const MsTy wanted = ms_ty_subst(t, rec->bounds.ptr[k], e->variables.ptr, bound.ptr, e->shared);
          if (ms_check_implements(p, actual, wanted)) continue;
          ms_check_appendf(p, out, "; %N requires %T to be %T", name, actual, wanted);
          ms_ty_list_free(&bound); return true;
        }
      }
    }
    ms_ty_list_free(&bound);
  }
  return false;
}

void body_report_unknown_member(Body *body, const MsExpr *member, MsTy receiver) {
  const MsTyTable *t = &body->program->types;
  if (body->quiet || ms_ty_has_invalid(t, receiver)) return;
  const MsSpan name = ms_check_span(body->program, member->u.member.name);
  if (ms_span_is_text(name, MS_INDEX_SET)) { body_reportf(body, member->pos, MS_CHECK_TYPE, "index assignment requires a mutable collection"); return; }
  MsStrBuild unmet_msg = ms_strbuild_new();
  const bool unmet = unmet_member_bound(body, receiver, member->u.member.name, &unmet_msg);
  if ((name.len != 0 && name.ptr[0] == '[') || (!unmet && ms_ty_kind(t, receiver) != MS_TY_PRIMITIVE && ms_check_standard_operation(body->program, member->u.member.name, receiver))) {
    ms_strbuild_free(&unmet_msg); return;
  }
  MsStrBuild text = ms_strbuild_new(); ms_check_appendf(body->program, &text, "unknown or ambiguous member %S on %T", name, receiver);
  MsSpanList names = {0}; member_names(body, receiver, &names);
  if (unmet) ms_strbuild_append(&text, ms_strbuild_span(&unmet_msg));
  else (void)ms_suggest_did_you_mean(&text, name, &names);
  ms_span_list_free(&names); ms_strbuild_free(&unmet_msg);
  const bool wait = ms_ty_is(t, receiver, MS_BUILTIN_Result) && ms_span_is_text(name, "wait");
  ms_check_report(body->program, body->module, member->pos, MS_CODE(2001, 3), ms_strbuild_finish(&text));
  const MsSpan src = body->program->modules.ptr[body->module].source; const size_t after = (size_t)member->pos.offset + name.len;
  if (wait && member->pos.offset > 0 && after + 2 <= src.len && src.ptr[after] == '(' && src.ptr[after + 1] == ')')
    ms_check_attach_fix(body->program, (MsPos){member->pos.offset - 1, member->pos.line, member->pos.column - 1}, ms_pos_advance(member->pos, name.len + 2), ms_string_from_span(ms_span_of_text("")));
}

bool body_report_type_member(Body *body, MsPos pos, MsTy owner, MsName name, bool call) {
  const MsTyTable *t = &body->program->types; const MsDef *def = body_def(body, owner);
  const bool opt = ms_ty_is(t, owner, MS_BUILTIN_Nullable), contract = ms_ty_kind(t, owner) == MS_TY_CONTRACT, res = ms_ty_is(t, owner, MS_BUILTIN_Result);
  const bool prim = def == NULL && ms_builtin_primitive(ms_check_span(body->program, ms_ty_row(t, owner)->name)) != MS_BUILTIN_NONE;
  if (!opt && !res && !contract && !prim && !(call && def != NULL && def->cases.len == 0)) return false;
  if (!body->quiet) body_reportf(body, pos, MS_CHECK_RESOLUTION, "%T has no member %N", owner, name);
  return true;
}

bool body_report_primitive_member(Body *body, const MsExpr *left, MsPos pos, MsName name, bool call) {
  const MsBuiltin b = ms_builtin_primitive(ms_check_span(body->program, left->u.sym));
  if (b == MS_BUILTIN_NONE) return false;
  const MsTy owner = body_primitive(body, b); body_set_type(body, left->id, owner);
  return body_report_type_member(body, pos, owner, name, call);
}

void body_report_unknown_case(Body *body, MsPos pos, MsName name, MsTy owner, bool call) {
  const MsDef *def = body_def(body, owner);
  if (body->quiet || (call && (def == NULL || def->cases.len == 0))) return;
  if (def == NULL || def->cases.len == 0) { body_reportf(body, pos, MS_CHECK_RESOLUTION, "%N has no member %N", ms_ty_row(&body->program->types, owner)->name, name); return; }
  MsSpanList names = {0}; for (size_t i = 0; i < def->cases.len; i++) ms_span_list_push(&names, ms_check_span(body->program, def->cases.ptr[i].name));
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "%s %N of %T; cases: ", call ? "unknown alternative case" : "unknown or non-nullary alternative case", name, owner);
  ms_suggest_list(&text, &names, 12);
  ms_check_report(body->program, body->module, pos, MS_CHECK_RESOLUTION, ms_strbuild_finish(&text));
  ms_span_list_free(&names);
}

void body_report_uninferred_case(Body *body, const MsExpr *expr, MsTy owner) {
  if (!body->quiet) body_reportf(body, expr->pos, MS_CODE(3080, 1), "cannot infer type arguments of %N", ms_ty_row(&body->program->types, owner)->name);
}

static bool binding_always_known(MsSpan s) {
  static const char *const k[] = {"..", "_", "self", "fixture", "print", "ok_or", "__LINE__", "__FILE__"};
  for (size_t i = 0; i < MS_COUNT_OF(k); i++) if (ms_span_is_text(s, k[i])) return true;
  return ms_is_prelude_type(s) || ms_builtin_primitive(s) != MS_BUILTIN_NONE;
}

static const char *binding_fix_edit(MsSpan s) {
  static const struct { const char *from, *to; } edits[] = {
      {"nil", "null"}, {"none", "null"}, {"None", "null"}, {"undefined", "null"},
      {"Ok", "ok"}, {"Err", "error"}, {"err", "error"}, {"Error", "error"}, {"True", "true"}, {"False", "false"}};
  for (size_t i = 0; i < MS_COUNT_OF(edits); i++) if (ms_span_is_text(s, edits[i].from)) return edits[i].to;
  return NULL;
}

void body_report_unknown_binding(Body *body, MsPos pos, MsName name, bool allow_special) {
  MsCheckProgram *p = body->program; const MsSpan text = ms_check_span(p, name);
  if (body->quiet || (allow_special && (binding_always_known(text) || (body->self_ty != MS_TY_NONE && ms_span_is_text(text, "Self")))) ||
      ms_check_imported_from_missing(p, body->module, name)) return;
  for (size_t i = 0; i < p->diagnostics.len; i++)
    if (p->diagnostics.ptr[i].module == body->module && p->diagnostics.ptr[i].pos.offset == pos.offset && ms_check_is_resolution(p->diagnostics.ptr[i].phase)) return;
  MsStrBuild htext = ms_strbuild_new(), fix_buf = ms_strbuild_new(), mod_path = ms_strbuild_new();
  const char *edit = binding_fix_edit(text); bool has_fix = false, imp = false; const bool has_self = body->self_ty != MS_TY_NONE;
  MsTy fty = MS_TY_NONE; uint32_t fi = 0;
  if (ms_span_is_text(text, "this") && has_self) edit = "self";
  else if (edit == NULL && has_self && body_field(body, body->self_ty, name, &fty, &fi)) {
    ms_check_appendf(p, &fix_buf, "self.%S", text); has_fix = true;
  } else if (edit == NULL && ms_std_exporter(p, text, false, &mod_path)) {
    ms_check_appendf(p, &htext, "; import %S from \"%S\"", text, ms_strbuild_span(&mod_path));
    ms_check_appendf(p, &fix_buf, "import %S from \"%S\"\n", text, ms_strbuild_span(&mod_path)); imp = true;
  } else if (edit == NULL) {
    MsSpanList cands = {0}; MsSpan near = {0};
    for (size_t i = 0; i < body->locals.len; i++) if (!body->locals.ptr[i].rejected) ms_span_list_push(&cands, ms_check_span(p, body->locals.ptr[i].name));
    ms_span_list_push(&cands, ms_span_of_text("print"));
    const MsScope *scopes[2] = {&p->modules.ptr[body->module].scope, &p->modules.ptr[body->module].imports};
    for (size_t s = 0; s < 2; s++) {
      size_t cur = 0; MsName k = 0; MsSymbolId *id = NULL;
      while (ms_scope_next(scopes[s], &cur, &k, &id)) if (*id != 0 && p->symbols.ptr[*id].kind == MS_SYMBOL_FN) ms_span_list_push(&cands, ms_check_span(p, k));
    }
    if (ms_suggest_closest(text, &cands, &near)) { ms_check_appendf(p, &htext, "; did you mean '%S'?", near); ms_strbuild_append(&fix_buf, near); has_fix = true; }
    ms_span_list_free(&cands);
  }
  body_reportf(body, pos, MS_CODE(2001, 1), "unknown binding %S%S", text, ms_strbuild_span(&htext));
  const MsPos end = ms_pos_advance(pos, text.len);
  if (edit != NULL) ms_check_attach_fix(p, pos, end, ms_string_from_span(ms_span_of_text(edit)));
  else if (has_fix) ms_check_attach_fix(p, pos, end, ms_strbuild_finish(&fix_buf));
  else if (imp) ms_check_attach_fix(p, (MsPos){0, 1, 1}, (MsPos){0, 1, 1}, ms_strbuild_finish(&fix_buf));
  ms_strbuild_free(&htext); ms_strbuild_free(&fix_buf); ms_strbuild_free(&mod_path);
}
