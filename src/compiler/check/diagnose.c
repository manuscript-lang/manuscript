/* compiler/check/diagnose.c: suggestions, assignability, conversions, fixes, and type/member/binding diagnostics. */
#include "abi/prelude.h"
#include "base/chars.h"
#include "base/sort.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/parse.h"
#include "compiler/syntax/walk.h"
#include <string.h>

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
  const MsTy a_opt = ms_ty_unwrap_nullable(t, actual), e_opt = ms_ty_unwrap_nullable(t, expected);
  if (a_opt != MS_TY_NONE && e_opt != MS_TY_NONE) { actual = a_opt; expected = e_opt; }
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
static bool assignable(const Body *body, MsTy actual, MsTy expected);
static bool assignable_open(const Body *body, MsTy actual, MsTy expected);

static bool assignable_open_part(const Body *body, MsTy actual, MsTy expected) {
  if (actual == expected) return true;
  const MsTyTable *t = &body->program->types;
  return (ms_ty_row(t, actual)->open || ms_ty_row(t, expected)->open) && assignable_open(body, actual, expected);
}

static bool assignable_open(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *t = &body->program->types;
  const MsTyRow *l = ms_ty_row(t, actual), *r = ms_ty_row(t, expected);
  if ((l->kind == MS_TY_VARIABLE && body_has_foreign_variable(body, actual)) ||
      (r->kind == MS_TY_VARIABLE && body_has_foreign_variable(body, expected))) return true;
  if (l->kind != r->kind || l->id != r->id || l->arg_count != r->arg_count) return false;
  if (l->kind == MS_TY_FUNCTION) {
    if (l->param_count != r->param_count || l->result_ref != r->result_ref) return false;
    if (!assignable_open_part(body, l->result, r->result)) return false;
    const MsTyParam *a = ms_ty_params(t, actual), *e = ms_ty_params(t, expected);
    const uint8_t vm = MS_PARAM_VAR | MS_PARAM_MOVE;
    for (size_t i = 0; i < l->param_count; i++) {
      const bool borrows = (a[i].flags & vm) == (e[i].flags & vm) || (a[i].flags & vm) == 0;
      const bool holds_ok = (a[i].flags & MS_PARAM_HOLD) == 0 || (e[i].flags & MS_PARAM_HOLD) != 0;
      if (!borrows || !holds_ok || !assignable_open_part(body, a[i].ty, e[i].ty)) return false;
    }
    return true;
  }
  const MsTy *la = ms_ty_args(t, actual), *ra = ms_ty_args(t, expected);
  for (size_t i = 0; i < l->arg_count; i++) {
    if (!assignable_open_part(body, la[i], ra[i])) return false;
  }
  return l->arg_count > 0;
}

static bool assignable(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *t = &body->program->types;
  if (body->type_refines.len != 0) {
    actual = body_apply_refine((Body *)(uintptr_t)body, actual);
    expected = body_apply_refine((Body *)(uintptr_t)body, expected);
  }
  if (actual == expected || ms_ty_is(t, actual, MS_BUILTIN_Never) || ms_ty_has_invalid(t, actual) ||
      ms_ty_has_invalid(t, expected) || ms_ty_shape(&body->program->types, actual) == ms_ty_shape(&body->program->types, expected)) return true;
  const MsTy stored = ms_ty_unref(t, expected);
  if (stored != expected) return assignable(body, actual, stored);
  const MsTyRow *l = ms_ty_row(t, actual), *r = ms_ty_row(t, expected);
  if ((l->open || r->open) && assignable_open(body, actual, expected)) return true;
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

static MsTy shared_inner_of(const MsTyTable *types, MsTy ty) {
  return ty != MS_TY_NONE && ms_ty_is(types, ty, MS_BUILTIN_Shared) && ms_ty_arg_count(types, ty) == 1
             ? ms_ty_args(types, ty)[0]
             : MS_TY_NONE;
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
  const MsTy shared_inner = is_null ? MS_TY_NONE : shared_inner_of(t, actual);
  if (shared_inner != MS_TY_NONE && assignable(body, shared_inner, expected)) {
    ms_check_appendf(body->program, &text, "; %T is shared: call `.get()` to borrow, `.edit()` for a mutable borrow, or `.take()` / `.get().clone()` for an owned %T", actual, expected);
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

static bool is_place_expr(const Body *body, const MsExpr *e) {
  MsExpr *left = NULL, *index = NULL;
  if (e == NULL || (e->kind != MS_E_NAME && e->kind != MS_E_MEMBER && !ms_expr_index(e, &left, &index))) return false;
  const MsRef *ref = ms_facts_ref(body->facts, e->id);
  return ref == NULL || ref->kind != MS_REF_CASE;
}

static bool var_assignable(const Body *body, const MsExpr *expr, MsTy actual, MsTy expected) {
  const MsTyTable *t = &body->program->types;
  expected = ms_ty_unref(t, expected);
  if (actual == expected || ms_ty_is(t, actual, MS_BUILTIN_Never) || ms_ty_has_invalid(t, actual) ||
      ms_ty_has_invalid(t, expected)) return true;
  return !is_place_expr(body, expr) && interface_assignable(body, actual, expected);
}

void body_check_var_assignable(Body *body, const MsExpr *expr, MsTy actual, MsTy expected, Context context) {
  if (body->quiet || expected == MS_TY_NONE || actual == MS_TY_NONE || var_assignable(body, expr, actual, expected)) return;
  if (!assignable(body, actual, expected)) { body_check_assignable(body, expr, actual, expected, context); return; }
  const MsTyTable *t = &body->program->types;
  const MsTy target = ms_ty_unref(t, expected);
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "expected %T, found %T", target, actual);
  body_context_append(body, context, &text);
  if (interface_assignable(body, actual, target)) {
    ms_check_appendf(body->program, &text, "; a `var` interface parameter cannot mutate a concrete place of type %T in place; declare the variable as %T or pass a fresh value", actual, target);
  } else {
    ms_check_appendf(body->program, &text, "; a `var` parameter requires an exact type match without implicit conversion");
  }
  ms_check_report(body->program, body->module, expr->pos, MS_CODE(3001, 1), ms_strbuild_finish(&text));
}

MsTy body_expect(Body *body, const MsExpr *expr, MsTy expected, Context context) {
  const MsTy actual = body_expr(body, expr, expected); const MsTyTable *t = &body->program->types;
  if (expr->kind == MS_E_LAMBDA && expected != MS_TY_NONE && actual != MS_TY_NONE) {
    const MsTy opt = ms_ty_unwrap_nullable(t, expected);
    const MsTy fn_exp = opt != MS_TY_NONE && ms_ty_kind(t, opt) == MS_TY_FUNCTION ? opt : expected;
    if (ms_ty_kind(t, fn_exp) == MS_TY_FUNCTION &&
        (ms_ty_param_count(t, fn_exp) != expr->u.lambda.params.len || body_has_foreign_variable(body, fn_exp))) {
      return actual;
    }
  }
  body_check_assignable(body, expr, actual, expected, context);
  return actual;
}

MsTy body_expect_var(Body *body, const MsExpr *expr, MsTy expected, Context context) {
  const MsTy actual = body_expr(body, expr, expected);
  body_check_var_assignable(body, expr, actual, expected, context);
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
    const bool fn_adapt = (ms_ty_kind(t, actual) == MS_TY_FUNCTION && ms_ty_kind(t, payload) == MS_TY_FUNCTION &&
                           ms_ty_shape(&body->program->types, actual) == ms_ty_shape(&body->program->types, payload)) ||
                          reads_where_var_expected(t, actual, payload);
    if (payload == actual || fn_adapt || interface_assignable(body, actual, payload) || void_pointer_assignable(body, actual, payload))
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
  if (def != NULL && ms_ty_kind(&p->types, receiver) == MS_TY_TYPE && !body_is_opaque_here(body, receiver))
    for (size_t i = 0; i < def->fields.len; i++) ms_span_list_push(out, ms_check_span(p, def->fields.ptr[i].name));
  for (size_t i = 0; def != NULL && i < def->operations.len; i++) ms_span_list_push(out, ms_check_span(p, def->operations.ptr[i].name));
  ms_check_native_names(p, receiver, out);
  for (size_t i = 0; i < p->methods.len; i++) {
    const MsMethodEntry *e = &p->methods.ptr[i];
    if (e->shared > 16) continue;
    MsTy bound[16] = {0};
    if (ms_check_unify_receiver(&p->types, e->receiver, receiver, e->variables.ptr, e->shared, bound) &&
        ms_check_bounds_satisfied(p, e->variables.ptr, e->shared, bound))
      ms_span_list_push(out, ms_check_span(p, e->name));
  }
}

static bool unmet_member_bound(Body *body, MsTy receiver, MsName name, MsStrBuild *out) {
  MsCheckProgram *p = body->program; MsTyTable *t = &p->types;
  for (size_t i = 0; i < p->methods.len; i++) {
    const MsMethodEntry *e = &p->methods.ptr[i];
    if (e->name != name || e->shared > 16) continue;
    MsTy bound[16] = {0};
    if (!ms_check_unify_receiver(t, e->receiver, receiver, e->variables.ptr, e->shared, bound)) continue;
    for (uint32_t at = 0; at < e->shared; at++) {
      const MsTy actual = bound[at]; const MsTyVariable *rec = ms_ty_variable(t, e->variables.ptr[at]);
      for (size_t k = 0; actual != MS_TY_NONE && rec != NULL && k < rec->bounds.len; k++) {
        const MsTy wanted = ms_ty_subst(t, rec->bounds.ptr[k], e->variables.ptr, bound, e->shared);
        if (ms_check_implements(p, actual, wanted)) continue;
        ms_check_appendf(p, out, "; %N requires %T to be %T", name, actual, wanted);
        return true;
      }
    }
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
  else if (ms_ty_is(t, receiver, MS_BUILTIN_Nullable)) {
    ms_strbuild_append_text(&text, "; a nullable has no methods of its own: test 'x != null', default with 'x or default', or unwrap with '?'");
  } else if (!ms_suggest_did_you_mean(&text, name, &names) && names.len != 0) {
    if (names.len <= 8) {
      ms_strbuild_append_text(&text, "; members: ");
      ms_suggest_list(&text, &names, 8);
    } else {
      const MsSpan type_name = ms_check_span(body->program, ms_ty_row(t, receiver)->name);
      if (type_name.len != 0) ms_check_appendf(body->program, &text, "; run 'ms search %S' to see its members", type_name);
    }
  }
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
  if (body->quiet || (allow_special && binding_always_known(text)) ||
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
    else if (text.len >= 3) ms_check_appendf(p, &htext, "; run 'ms search %S' to look up stdlib or project symbols", text);
    ms_span_list_free(&cands);
  }
  body_reportf(body, pos, MS_CODE(2001, 1), "unknown binding %S%S", text, ms_strbuild_span(&htext));
  const MsPos end = ms_pos_advance(pos, text.len);
  if (edit != NULL) ms_check_attach_fix(p, pos, end, ms_string_from_span(ms_span_of_text(edit)));
  else if (has_fix) ms_check_attach_fix(p, pos, end, ms_strbuild_finish(&fix_buf));
  else if (imp) {
    const MsSpan src = p->modules.ptr[body->module].source;
    size_t off = 0; uint32_t line = 1;
    while (off + 1 < src.len && src.ptr[off] == '/' && src.ptr[off + 1] == '/') {
      while (off < src.len && src.ptr[off] != '\n') off++;
      off += off < src.len ? 1 : 0; line++;
    }
    MsPos at = (MsPos){0, 1, 1};
    if (line > 1 && off < src.len && src.ptr[off] == '\n') {
      while (off < src.len && src.ptr[off] == '\n') { off++; line++; }
      at = (MsPos){.offset = (uint32_t)off, .line = line, .column = 1};
    }
    ms_check_attach_fix(p, at, at, ms_strbuild_finish(&fix_buf));
  }
  ms_strbuild_free(&htext); ms_strbuild_free(&fix_buf); ms_strbuild_free(&mod_path);
}

/* ---- call diagnostics and argument reporting (formerly call_report.c) ---- */

static void report_text(Body *body, MsPos pos, MsCode code, size_t length, MsStrBuild *text) {
  ms_check_report(body->program, body->module, pos, code, ms_strbuild_finish(text));
  if (length != 0) ms_check_attach_end(body->program, ms_pos_advance(pos, length));
}
MsName target_param_name(const Body *body, const Target *target, size_t index) {
  const MsParams *d = target->ast != NULL ? target->ast : target->names;
  return d != NULL && index < d->len ? d->ptr[index]->name : ms_ty_params(&body->program->types, target->sig)[index].name;
}
bool target_positional(const Body *body, const Target *target, size_t index) {
  const bool val = target->ast == NULL && target->names == NULL &&
                   (target->ref.kind == MS_REF_LOCAL || target->ref.kind == MS_REF_PARAM || target->ref.kind == MS_REF_NONE);
  return val || (ms_ty_params(&body->program->types, target->sig)[index].flags & MS_PARAM_POSITIONAL) != 0;
}
static MsSpan param_name(const Body *body, const Target *target, size_t index) { return ms_check_span(body->program, target_param_name(body, target, index)); }

static void append_param_type(Body *body, MsStrBuild *out, MsTy ty) {
  MsStrBuild shown = ms_strbuild_new(); ms_ty_show(&shown, body->program->names, &body->program->types, ty);
  MsSpan rest = ms_strbuild_span(&shown); size_t at = 0;
  while (ms_span_find(rest, ms_span_of_text("<invalid>"), &at) || ms_span_find(rest, ms_span_of_text("<unknown>"), &at)) {
    ms_strbuild_append(out, (MsSpan){rest.ptr, at}); ms_strbuild_append_text(out, "_");
    rest = (MsSpan){rest.ptr + at + 9, rest.len - at - 9};
  }
  ms_strbuild_append(out, rest); ms_strbuild_free(&shown);
}

static void unknown_hint(Body *body, const Target *target, MsSpan name, MsStrBuild *out) {
  const MsTyTable *t = &body->program->types; const size_t count = ms_ty_param_count(t, target->sig);
  MsSpanList names = {0}; bool all_pos = count != 0;
  for (size_t i = 0; i < count; i++) { ms_span_list_push(&names, param_name(body, target, i)); all_pos = all_pos && target_positional(body, target, i); }
  if (all_pos) {
    ms_strbuild_append_text(out, "; function values take positional arguments (");
    for (size_t i = 0; i < count; i++) { if (i != 0) ms_strbuild_append_text(out, ", "); append_param_type(body, out, ms_ty_params(t, target->sig)[i].ty); }
    ms_strbuild_append_text(out, "), so pass them without labels");
  } else if (!ms_suggest_did_you_mean(out, name, &names)) {
    if (count == 0) ms_strbuild_append_text(out, "; this call takes no arguments");
    else {
      ms_strbuild_append_text(out, "; parameters");
      if (target->name.len != 0) ms_strbuild_append_text(out, " of ");
      ms_strbuild_append(out, target->name); ms_strbuild_append_text(out, ": ");
      ms_suggest_list(out, &names, 12);
    }
  }
  ms_span_list_free(&names);
}

static void report_labelled(Body *body, const Target *target, const MsArg *arg, ArgState state) {
  const MsSpan name = ms_check_span(body->program, arg->name);
  if (state == ARG_DUPLICATE) { body_reportf(body, arg->pos, MS_CODE(3002, 0), "duplicate argument %S; pass each argument once", name); return; }
  MsStrBuild text = ms_strbuild_new(); ms_check_appendf(body->program, &text, "unknown argument %S", name);
  unknown_hint(body, target, name, &text); report_text(body, arg->pos, MS_CODE(3004, 0), 0, &text); ms_strbuild_free(&text);
}

bool body_param_omittable(const Body *body, const MsParam *param) {
  const MsTypeRef *ty = param->ty;
  return param->def != NULL || (ty != NULL && ty->kind == MS_TYPE_ARRAY) ||
         (ty != NULL && ty->kind == MS_TYPE_NAMED && ty->args.len == 1 && ms_check_name_is(body->program, ty->name, "Nullable"));
}
static bool omittable(const Body *body, const Target *target, const MsTyParam *param, size_t index) {
  const MsTyTable *t = &body->program->types; const MsParams *decl = target->ast != NULL ? target->ast : target->names;
  const bool void_p = target->ref.kind == MS_REF_CASE && ms_ty_param_count(t, target->sig) == 1 && (ms_ty_is(t, param->ty, MS_BUILTIN_Void) || ms_ty_kind(t, param->ty) == MS_TY_VARIABLE);
  const bool c_field = target->ref.kind == MS_REF_TYPE && body_is_c_struct(body, ms_ty_result(t, target->sig));
  return void_p || c_field || (param->flags & MS_PARAM_LIFTED) != 0 ||
         (decl != NULL ? index < decl->len && body_param_omittable(body, decl->ptr[index]) : ms_ty_is(t, param->ty, MS_BUILTIN_Nullable));
}

static void report_missing(Body *body, const Target *target, const MsExpr *call, const Matched *matched, size_t index) {
  const MsTyParam *param = &ms_ty_params(&body->program->types, target->sig)[index];
  const MsTy shown = matched->bound != NULL && target->vars.len != 0 ? ms_ty_subst(&body->program->types, param->ty, target->vars.ptr, matched->bound, target->vars.len) : param->ty;
  if ((shown == MS_TY_NONE || ms_ty_has_variable(&body->program->types, shown)) && target->vars.len != 0) return;
  MsStrBuild text = ms_strbuild_new(); const bool pos = target_positional(body, target, index);
  if (pos) ms_check_appendf(body->program, &text, "missing argument %zu: ", index + 1);
  else ms_check_appendf(body->program, &text, "missing argument %S: ", param_name(body, target, index));
  append_param_type(body, &text, shown);
  if (target->name.len != 0) ms_check_appendf(body->program, &text, " in call to %S", target->name);
  if (pos) ms_strbuild_append_text(&text, "; pass it positionally, without a label");
  else { ms_check_appendf(body->program, &text, "; add '%S: <", param_name(body, target, index)); append_param_type(body, &text, shown); ms_strbuild_append_text(&text, ">'"); }
  report_text(body, call->pos, MS_CODE(3003, 0), 0, &text); ms_strbuild_free(&text);
}

static bool is_bytes_list(Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  if (ty == MS_TY_NONE || ms_ty_kind(t, ty) == MS_TY_INVALID || !ms_ty_is(t, ty, MS_BUILTIN_List) || ms_ty_arg_count(t, ty) != 1) return false;
  const MsTy el = ms_ty_args(t, ty)[0];
  return ms_ty_kind(t, el) == MS_TY_INVALID || ms_ty_is(t, el, MS_BUILTIN_UInt8) || ms_ty_is(t, el, MS_BUILTIN_Int);
}

void body_report_arguments(Body *body, const Target *target, const MsExpr *call, const Matched *matched) {
  const bool report = !body->quiet; const MsTyTable *t = &body->program->types; MsTy bytes_list = MS_TY_NONE;
  if (ms_ty_is(t, target->nominal, MS_BUILTIN_Bytes)) { const MsTy o = body_primitive(body, MS_BUILTIN_UInt8); bytes_list = body_std_type(body, "List", &o, 1); }
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsArg *arg = &call->u.call.args.ptr[at]; const ArgState state = (ArgState)matched->state[at];
    if (state == ARG_MATCHED) continue;
    const bool bytes_arg = bytes_list != MS_TY_NONE && at == 0 && (!arg->has_name || ms_check_name_is(body->program, arg->name, "values"));
    if (report && !bytes_arg) {
      if (state == ARG_EXTRA) body_reportf(body, arg->pos, MS_CHECK_TYPE, "too many positional arguments; every parameter is already supplied, so remove this argument");
      else report_labelled(body, target, arg, state);
    }
    const bool empty = (arg->value->kind == MS_E_LIST && arg->value->u.list.len == 0) || (arg->value->kind == MS_E_MAP && arg->value->u.map.len == 0);
    const MsTy got = empty ? body_quiet_expr(body, arg->value, bytes_arg ? bytes_list : MS_TY_NONE) : body_expr(body, arg->value, bytes_arg ? bytes_list : MS_TY_NONE);
    if (report && bytes_arg && !empty && got != MS_TY_NONE && ms_ty_kind(t, got) != MS_TY_INVALID && !is_bytes_list(body, got)) {
      body_reportf(body, arg->value->pos, MS_CODE(3001, 1), "expected List[UInt8] or List[Int], found %T (in argument of Bytes)%s", got,
                   ms_ty_is(t, got, MS_BUILTIN_String) ? "; to encode a String as UTF-8 bytes, call `.to_bytes()`" : "");
    }
  }
  for (size_t i = 0; i < matched->count; i++) {
    const MsTyParam *p = &ms_ty_params(t, target->sig)[i]; bool named = false; const bool pos = target_positional(body, target, i);
    for (uint32_t at = 0; !pos && at < call->u.call.args.len && !named; at++) {
      named = call->u.call.args.ptr[at].has_name && call->u.call.args.ptr[at].name == target_param_name(body, target, i);
    }
    if (report && !named && matched->slot[i] < 0 && p->ty != MS_TY_NONE && ms_ty_kind(t, p->ty) != MS_TY_INVALID && !omittable(body, target, p, i)) {
      report_missing(body, target, call, matched, i);
    }
  }
}

void body_context_append(Body *body, Context context, MsStrBuild *out) {
  if (context.text != NULL) ms_check_appendf(body->program, out, " (in %s)", context.text);
  else if (context.target != NULL && context.target->name.len != 0) ms_check_appendf(body->program, out, " (in argument '%N' of %S)", target_param_name(body, context.target, context.index), context.target->name);
  else if (context.name != MS_NAME_EMPTY) ms_check_appendf(body->program, out, " (in the initializer of '%N')", context.name);
  else if (context.entry) ms_strbuild_printf(out, " (in entry %zu of the literal, whose entries share one type)", context.index);
}

bool body_only_callback_diagnostics(const MsCheckProgram *program, size_t before) {
  for (size_t i = before; i < program->diagnostics.len; i++) {
    const MsSpan msg = ms_string_span(&program->diagnostics.ptr[i].message);
    if (!ms_span_starts_with_text(msg, "cannot infer callback parameter") && !ms_span_starts_with_text(msg, "unknown argument ") && !ms_span_starts_with_text(msg, "unknown type ")) return false;
  }
  return true;
}

static bool result_pending(const Body *body) { return body->settling || (body->result != MS_TY_NONE && ms_ty_has_invalid(&body->program->types, body->result)); }

static bool uninferable(const Body *body, const MsInstance *instance, const MsTy *arg_tys, const Matched *matched, size_t before, MsTy callee) {
  const MsSpan msg = ms_string_span(&instance->message); const MsTyTable *t = &body->program->types; size_t found = 0;
  const bool unmet = ms_span_find(msg, ms_span_of_text(" does not satisfy "), &found) || ms_span_find(msg, ms_span_of_text(" is not a member of the type set "), &found);
  if (body->quiet || !(unmet || ms_span_starts_with_text(msg, "cannot infer type argument")) ||
      !body_only_callback_diagnostics(body->program, before) || result_pending(body) || ms_ty_has_invalid(t, callee)) return false;
  if (body->program->diagnostics.len > before) return true;
  for (size_t i = 0; i < matched->count; i++) if (matched->slot[i] >= 0 && ms_ty_has_invalid(t, arg_tys[i])) return false;
  return true;
}

static void report_uninferred(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance) {
  if (!target->constructor || instance->unbound.len == 0) { ms_check_report(body->program, body->module, call->pos, instance->code, ms_string_from_span(ms_string_span(&instance->message))); return; }
  if (target->ref.kind == MS_REF_CASE && ms_ty_is(&body->program->types, target->ref.owner, MS_BUILTIN_Result)) {
    body_reportf(body, call->pos, MS_CODE(3080, 1), "cannot infer the success type of this result; annotate the binding, e.g. r Int! := error(cause), or pass it where a T! is expected");
    return;
  }
  for (size_t i = 0; i < instance->unbound.len; i++) {
    body_reportf(body, call->pos, MS_CODE(3080, 1), "cannot infer constructor type argument %N; write the type arguments, e.g. Box[Int](...), or annotate the binding", ms_ty_row(&body->program->types, instance->unbound.ptr[i])->name);
  }
}

void body_report_own_variables(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance, size_t before) {
  MsTyList bound = {0}; bool missing = false;
  for (size_t at = 0; at < target->vars.len && at < instance->args.len; at++) {
    const MsTy arg = instance->args.ptr[at]; const bool own = arg == target->vars.ptr[at] && body_has_foreign_variable(body, arg);
    ms_ty_list_push(&bound, own ? MS_TY_NONE : arg); missing = missing || own;
  }
  if (missing && !body->quiet && body->program->diagnostics.len == before) {
    MsInstance failed = {0}; ms_check_missing_message(body->program, target->name, target->vars.ptr, bound.len, bound.ptr, &failed);
    report_uninferred(body, call, target, &failed); ms_instance_free(&failed);
  }
  ms_ty_list_free(&bound);
}

void body_report_conflict(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance, const MsTy *arg_tys, const Matched *matched, size_t before) {
  const int32_t slot = matched->slot[instance->conflict];
  if (body->quiet || slot < 0) return;
  const MsArg *arg = &call->u.call.args.ptr[slot];
  const MsTy param = ms_ty_params(&body->program->types, target->sig)[instance->conflict].ty;
  bool bare = false, beside_lit = false;
  for (size_t at = 0; at < target->vars.len; at++) bare = bare || target->vars.ptr[at] == param;
  for (size_t at = 0; bare && at < matched->count; at++) {
    beside_lit = beside_lit || (at != instance->conflict && matched->slot[at] >= 0 && ms_ty_params(&body->program->types, target->sig)[at].ty == param && call->u.call.args.ptr[matched->slot[at]].value->kind == MS_E_NUMBER);
  }
  const MsBuiltin shown = ms_ty_builtin(&body->program->types, arg_tys[instance->conflict]);
  if (!(bare && (arg->value->kind == MS_E_NUMBER || (beside_lit && !(ms_builtin_is_int(shown) || ms_builtin_is_float(shown)))))) {
    ms_check_report(body->program, body->module, arg->pos, instance->code, ms_string_from_span(ms_string_span(&instance->message)));
  }
  for (size_t i = before; i < body->program->diagnostics.len; i++) if (body->program->diagnostics.ptr[i].pos.offset == arg->value->pos.offset) return;
  body_check_assignable(body, arg->value, arg_tys[instance->conflict], ms_ty_subst(&body->program->types, param, target->vars.ptr, instance->args.ptr, target->vars.len), (Context){.target = target, .index = instance->conflict});
}

bool body_report_inference_failure(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance, const MsTy *written, const Matched *matched, MsTy expected, size_t diagnostics_before, MsTy *partial) {
  if ((expected != MS_TY_NONE && ms_ty_has_invalid(&body->program->types, expected)) || !uninferable(body, instance, written, matched, diagnostics_before, target->sig)) return false;
  report_uninferred(body, call, target, instance);
  if (target->constructor && instance->unbound.len != 0 && instance->args.len == target->vars.len) {
    *partial = ms_ty_result(&body->program->types, ms_ty_subst(&body->program->types, target->sig, target->vars.ptr, instance->args.ptr, instance->args.len));
  }
  MsCheckDiagList *list = &body->program->diagnostics;
  if (list->len > diagnostics_before + 1) {
    const MsCheckDiag last = list->ptr[list->len - 1];
    memmove(list->ptr + diagnostics_before + 1, list->ptr + diagnostics_before, (list->len - 1 - diagnostics_before) * sizeof last);
    list->ptr[diagnostics_before] = last;
  }
  return true;
}

static void check_ignored_args(Body *body, const MsExpr *call) {
  for (uint32_t i = 0; i < call->u.call.args.len; i++) (void)body_expr(body, call->u.call.args.ptr[i].value, MS_TY_NONE);
}

bool body_report_optional_some(Body *body, const MsExpr *call, const Target *target) {
  const MsExpr *callee = call->u.call.callee;
  if (target->ref.kind != MS_REF_CASE || callee->kind != MS_E_NAME || !ms_check_name_is(body->program, callee->u.sym, "some") ||
      !ms_ty_is(&body->program->types, target->ref.owner, MS_BUILTIN_Nullable)) return false;
  check_ignored_args(body, call);
  if (!body->quiet) body_reportf(body, call->pos, MS_CHECK_TYPE, "there is no some(...); a plain value converts where a T? is expected, so pass it directly, or annotate the binding, e.g. x Int? := 5");
  return true;
}

bool body_report_call_fallback(Body *body, const MsExpr *call, const Target *target) {
  MsTyTable *t = &body->program->types; const MsExpr *callee = call->u.call.callee;
  if (target->sig != MS_TY_NONE && !ms_ty_is_invalid(t, target->sig) && ms_ty_kind(t, target->sig) != MS_TY_FUNCTION) {
    check_ignored_args(body, call);
    if (!body->quiet) {
      body_reportf(body, call->pos, MS_CHECK_TYPE, "%S is not a function (it has type %T); remove the (...) or call a function instead",
                   target->name.len != 0 ? target->name : ms_span_of_text("callee"), target->sig);
    }
    return true;
  }
  if (target->nominal != MS_TY_NONE && ms_ty_kind(t, target->nominal) == MS_TY_CONTRACT) {
    check_ignored_args(body, call);
    if (!body->quiet) {
      const MsDef *def = body_def(body, target->nominal); MsTy shown = target->nominal;
      if (def != NULL && target->explicit_args.len == def->variables.len && def->variables.len != 0)
        shown = ms_ty_subst(t, target->nominal, def->variables.ptr, target->explicit_args.ptr, def->variables.len);
      body_reportf(body, call->pos, MS_CODE(3000, 9), "%T is an interface and cannot be constructed; pass a concrete value implementing %T directly", shown, shown);
    }
    return true;
  }
  const MsSymbol *sym = callee->kind == MS_E_NAME && body_find_local(body, callee->u.sym) == NULL ? body_find_symbol(body, callee->u.sym) : NULL;
  if (sym != NULL && sym->decl != NULL && sym->decl->kind == MS_D_CONST) {
    check_ignored_args(body, call);
    if (!body->quiet) body_reportf(body, call->pos, MS_CHECK_TYPE, "%N is a constant, not a function; remove the parentheses and write %N", callee->u.sym, callee->u.sym);
    return true;
  }
  if (callee->kind == MS_E_NAME && body_find_local(body, callee->u.sym) == NULL && sym == NULL && ms_builtin_primitive(ms_check_span(body->program, callee->u.sym)) != MS_BUILTIN_NONE) {
    if (!body->quiet) {
      body_reportf(body, call->pos, MS_CHECK_TYPE, "%N is a built-in type with no constructor; write a literal or call a conversion function", callee->u.sym);
    }
    return true;
  }
  return false;
}

/* ---- nullable flow rewrites ---- */

static bool slice(const Body *body, const MsExpr *expr, MsSpan *out) {
  const MsPos start = ms_expr_start(expr);
  return expr->end.offset > start.offset && ms_span_slice(body->source, start.offset, expr->end.offset, out);
}

bool body_redundant_or(Body *body, const MsExpr *expr) {
  const MsExpr *e = expr->u.bin.left;
  while (e->kind == MS_E_MEMBER || e->kind == MS_E_CALL) e = e->kind == MS_E_MEMBER ? e->u.member.left : e->u.call.callee;
  const MsLocal *local = e->kind == MS_E_NAME ? body_find_local(body, e->u.sym) : NULL;
  if (local == NULL || local->narrowed == MS_TY_NONE) return false;
  if (!body->quiet) {
    body_reportf(body, expr->pos, MS_CHECK_TYPE, "the left of `or` is never null here, so the right is never used; write the left alone");
    MsSpan written = {0};
    if (slice(body, expr->u.bin.left, &written)) ms_check_attach_fix(body->program, ms_expr_start(expr), expr->end, ms_string_from_span(written));
  }
  return true;
}

void body_report_if_unwrap(Body *body, const MsStmt *stmt) {
  const MsPattern *binding = stmt->u.branch.binding;
  if (body->quiet || stmt->u.branch.is_mutable) return;
  body_reportf(body, stmt->pos, MS_CHECK_TYPE, "a nullable is tested with `!= null`, not unwrapped by `if v := x`; write `v := x` and then `if v != null { ... }`");
  const MsExpr *cond = stmt->u.branch.cond; MsSpan written = {0};
  if (binding->kind != MS_P_NAME || stmt->pos.offset >= binding->pos.offset || cond->end.offset <= binding->pos.offset ||
      !ms_span_slice(body->source, binding->pos.offset, cond->end.offset, &written)) return;
  size_t line = stmt->pos.offset;
  while (line > 0 && body->source.ptr[line - 1] != '\n') line--;
  for (size_t at = line; at < stmt->pos.offset; at++) if (!ms_ascii_is_blank(body->source.ptr[at])) return;
  MsSpan indent = {0}; (void)ms_span_slice(body->source, line, stmt->pos.offset, &indent);
  MsStrBuild fix = ms_strbuild_new();
  ms_check_appendf(body->program, &fix, "%S\n%Sif %N != null", written, indent, binding->u.name);
  ms_check_attach_fix(body->program, stmt->pos, cond->end, ms_strbuild_finish(&fix));
}

void body_deny_opaque_build(Body *body, const MsExpr *call, const Target *target) {
  if (target->nominal == MS_TY_NONE) return;
  if (target->ref.kind != MS_REF_CASE) { (void)body_opaque_deniedf(body, call->pos, target->nominal, MS_CODE(3000, 9), "it cannot be constructed here"); return; }
  const MsExpr *callee = call->u.call.callee;
  (void)body_opaque_deniedf(body, call->pos, target->nominal, MS_CHECK_TYPE, "case %N cannot be built here", callee->kind == MS_E_MEMBER ? callee->u.member.name : callee->u.sym);
}

void ms_check_missing_message(MsCheckProgram *program, MsSpan name, const MsTy *vars, size_t count, const MsTy *bound, MsInstance *out) {
  const MsTyTable *t = &program->types; MsStrBuild list = ms_strbuild_new(), parts = ms_strbuild_new(), text = ms_strbuild_new();
  size_t missing = 0;
  for (size_t i = 0; i < count; i++) {
    const MsSpan var = ms_check_span(program, ms_ty_row(t, vars[i])->name);
    if (i > 0) ms_strbuild_append_text(&parts, ", ");
    if (bound[i] != MS_TY_NONE) { ms_ty_show(&parts, program->names, t, bound[i]); continue; }
    ms_strbuild_append(&parts, var); ms_ty_list_push(&out->unbound, vars[i]);
    if (missing++ > 0) ms_strbuild_append_text(&list, ", ");
    ms_strbuild_append(&list, var);
  }
  for (size_t i = 0; i < count; i++) ms_ty_list_push(&out->args, bound[i]);
  ms_check_appendf(program, &text, "cannot infer type %s %S for %S; write %S[%S](...) with %s %S; call arguments and the expected result must determine every type parameter",
                   missing == 1 ? "argument" : "arguments", ms_strbuild_span(&list), name, name, ms_strbuild_span(&parts),
                   missing == 1 ? "an explicit type for" : "explicit types for", ms_strbuild_span(&list));
  ms_strbuild_free(&list); ms_strbuild_free(&parts);
  out->message = ms_strbuild_finish(&text); out->code = MS_CODE(3080, 1);
}

bool body_report_callback_arity(Body *body, const Target *target, const MsExpr *value, MsTy param, MsTy actual) {
  const MsTyTable *t = &body->program->types;
  if (ms_ty_kind(t, param) != MS_TY_FUNCTION || ms_ty_kind(t, actual) != MS_TY_FUNCTION ||
      !body_mentions_vars(t, param, &target->vars) || ms_ty_param_count(t, param) == ms_ty_param_count(t, actual)) return false;
  if (!body->quiet) {
    const size_t have = ms_ty_param_count(t, actual), want = ms_ty_param_count(t, param);
    body_reportf(body, value->pos, MS_CODE(3000, 18), "callback mismatch: the function takes %zu parameter%s but this position expects %zu; pass a function with %zu parameter%s, or wrap it in a closure that supplies the rest",
                 have, have == 1 ? "" : "s", want, want, want == 1 ? "" : "s");
  }
  return true;
}

static bool cr_head_differs(const MsTyTable *t, MsTy pat, MsTy actual) {
  if (ms_ty_kind(t, pat) == MS_TY_VARIABLE || ms_ty_kind(t, pat) == MS_TY_CONTRACT || actual == MS_TY_NONE || ms_ty_is_invalid(t, actual) || ms_ty_kind(t, actual) == MS_TY_VARIABLE) return false;
  const MsTyRow *want = ms_ty_row(t, pat), *have = ms_ty_row(t, actual);
  return want->kind != have->kind || want->id != have->id;
}

bool body_report_shape_mismatch(Body *body, const Target *target, const MsExpr *value, MsTy param, MsTy actual) {
  const MsTyTable *t = &body->program->types;
  if (!body_mentions_vars(t, param, &target->vars) || body_is_none_name(body, value) || ms_ty_has_invalid(t, actual)) return false;
  const bool is_pfn = ms_ty_kind(t, param) == MS_TY_FUNCTION, is_afn = ms_ty_kind(t, actual) == MS_TY_FUNCTION;
  const bool fn_res = is_pfn && is_afn && ms_ty_param_count(t, param) == ms_ty_param_count(t, actual) &&
                      ms_ty_is(t, ms_ty_result(t, param), MS_BUILTIN_Result) && cr_head_differs(t, ms_ty_result(t, param), ms_ty_result(t, actual));
  const bool bad_shape = !fn_res && !is_pfn && !ms_ty_is(t, param, MS_BUILTIN_Nullable) && cr_head_differs(t, param, actual) && !is_afn;
  if (!fn_res && !bad_shape) return false;
  if (!body->quiet) {
    if (fn_res) {
      const MsTy wanted = ms_ty_result(t, param);
      body_reportf(body, value->pos, MS_CODE(3000, 18), "the callback returns %T, but this parameter needs a function returning %T%s",
                   ms_ty_result(t, actual), wanted, ms_ty_is(t, wanted, MS_BUILTIN_Result) ? "; a Result-returning callback reports failure as a value, so wrap the value in ok(...), e.g. () => ok(value)" : "");
    } else body_reportf(body, value->pos, MS_CODE(3001, 1), "expected %T, found %T; the argument must be a %T, and the type variables are inferred from it", param, actual, param);
    const MsExpr *res = value->kind == MS_E_LAMBDA && value->u.lambda.body.len == 1 && (value->u.lambda.body.ptr[0]->kind == MS_S_CALL || value->u.lambda.body.ptr[0]->kind == MS_S_RETURN) ? value->u.lambda.body.ptr[0]->u.expr : NULL;
    MsSpan written = {0};
    if (res != NULL && is_pfn && ms_ty_is(t, ms_ty_result(t, param), MS_BUILTIN_Result) && slice(body, res, &written)) {
      MsStrBuild fix = ms_strbuild_new(); ms_check_appendf(body->program, &fix, "ok(%S)", written);
      ms_check_attach_fix(body->program, ms_expr_start(res), res->end, ms_strbuild_finish(&fix));
    }
  }
  return true;
}
