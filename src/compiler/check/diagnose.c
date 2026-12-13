/* compiler/check/diagnose.c: near-miss suggestions, mismatch checks/fixes, conversions, unknown members and bindings. */
#include "abi/prelude.h"
#include "base/chars.h"
#include "base/sort.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/parse.h"
#include "compiler/syntax/walk.h"

/* ---- near-miss suggestions (from names.c) ---- */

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
      best = cur[j - 1] + 1 < best ? cur[j - 1] + 1 : best;
      cur[j] = prev[j - 1] + cost < best ? prev[j - 1] + cost : best;
    }
    for (size_t j = 0; j <= b.len; j++) prev[j] = cur[j];
  }
  return prev[b.len];
}

static bool related(MsSpan a, MsSpan b) {
  const size_t common = a.len < b.len ? a.len : b.len;
  for (size_t i = 0; i < common; i++) {
    if (ms_ascii_to_lower(a.ptr[i]) != ms_ascii_to_lower(b.ptr[i])) return false;
  }
  return true;
}

bool ms_suggest_closest(MsSpan name, const MsSpanList *candidates, MsSpan *best) {
  if (name.len < 3) return false;
  const size_t limit = (name.len + 1) / 3 < 3 ? (name.len + 1) / 3 : 3;
  const size_t prefix_limit = (name.len + 2) / 3 < 3 ? (name.len + 2) / 3 : 3;
  bool found = false, best_unrelated = false;
  size_t best_dist = 0;
  for (size_t i = 0; i < candidates->len; i++) {
    const MsSpan cand = candidates->ptr[i];
    if (ms_span_equal(cand, name)) continue;
    const size_t dist = edit_distance(name, cand);
    const bool unrel = !related(name, cand);
    if (dist > (unrel ? limit : prefix_limit)) continue;
    const bool smaller = dist < best_dist || (dist == best_dist && !unrel && best_unrelated);
    const bool equal = dist == best_dist && unrel == best_unrelated;
    if (!found || smaller || (equal && ms_span_compare(cand, *best) < 0)) {
      *best = cand; found = true; best_dist = dist; best_unrelated = unrel;
    }
  }
  return found;
}

bool ms_suggest_did_you_mean(MsStrBuild *out, MsSpan name, const MsSpanList *candidates) {
  MsSpan best = {0};
  if (!ms_suggest_closest(name, candidates, &best)) return false;
  ms_strbuild_append_text(out, "; did you mean '");
  ms_strbuild_append(out, best);
  ms_strbuild_append_text(out, "'?");
  return true;
}

void ms_suggest_list(MsStrBuild *out, const MsSpanList *names, size_t limit) {
  MsSpanList sorted = {0};
  for (size_t i = 0; i < names->len; i++) if (names->ptr[i].len != 0) ms_span_list_push(&sorted, names->ptr[i]);
  ms_sort((uint8_t *)(void *)sorted.ptr, sorted.len, sizeof(MsSpan), ms_sort_compare_spans, NULL);
  size_t written = 0;
  bool more = false;
  for (size_t i = 0; i < sorted.len; i++) {
    if (i != 0 && ms_span_equal(sorted.ptr[i], sorted.ptr[i - 1])) continue;
    if (written == limit) { more = true; break; }
    if (written != 0) ms_strbuild_append_text(out, ", ");
    ms_strbuild_append(out, sorted.ptr[i]);
    written++;
  }
  if (more) ms_strbuild_append_text(out, ", ...");
  ms_span_list_free(&sorted);
}

/* ---- assignability & conversions ---- */

static MsTy result_ok_arg(const MsTyTable *types, MsTy ty) {
  return ms_ty_is(types, ty, MS_BUILTIN_Result) && ms_ty_arg_count(types, ty) > 0 ? ms_ty_args(types, ty)[0] : MS_TY_NONE;
}

static bool has_generic_operation(const Body *body, MsTy contract) {
  const MsDef *def = body_def(body, contract);
  for (size_t i = 0; def != NULL && i < def->operations.len; i++) if (def->operations.ptr[i].variables.len != 0) return true;
  return false;
}

static bool interface_assignable(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  return ms_ty_kind(types, expected) == MS_TY_CONTRACT && ms_ty_kind(types, actual) != MS_TY_CONTRACT &&
         !has_generic_operation(body, expected) && ms_check_implements(body->program, actual, expected);
}

static bool void_pointer_assignable(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  if (!body_is_raw_ptr(types, actual) || !body_is_raw_ptr(types, expected) ||
      (ms_ty_is(types, actual, MS_BUILTIN_ConstPtr) && ms_ty_is(types, expected, MS_BUILTIN_Ptr))) {
    return false;
  }
  return ms_ty_is(types, ms_ty_args(types, actual)[0], MS_BUILTIN_Void) ||
         (body->c_call_arg && ms_ty_is(types, ms_ty_args(types, expected)[0], MS_BUILTIN_Void));
}

static bool reads_where_var_expected(const MsTyTable *types, MsTy actual, MsTy expected) {
  if (ms_ty_kind(types, actual) != MS_TY_FUNCTION || ms_ty_kind(types, expected) != MS_TY_FUNCTION ||
      ms_ty_param_count(types, actual) != ms_ty_param_count(types, expected) ||
      ms_ty_result(types, actual) != ms_ty_result(types, expected) ||
      ms_ty_result_ref(types, actual) != ms_ty_result_ref(types, expected)) {
    return false;
  }
  const MsTyParam *a = ms_ty_params(types, actual), *e = ms_ty_params(types, expected);
  const uint8_t vm = MS_PARAM_VAR | MS_PARAM_MOVE, modes = vm | MS_PARAM_HOLD;
  bool differs = false;
  for (size_t i = 0; i < ms_ty_param_count(types, actual); i++) {
    const bool borrows = (a[i].flags & vm) == (e[i].flags & vm) || (a[i].flags & vm) == 0;
    const bool holds_ok = (a[i].flags & MS_PARAM_HOLD) == 0 || (e[i].flags & MS_PARAM_HOLD) != 0;
    if (a[i].ty != e[i].ty || !borrows || !holds_ok) return false;
    differs = differs || (a[i].flags & modes) != (e[i].flags & modes);
  }
  return differs;
}

static bool assignable(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  if (actual == expected || ms_ty_is(types, actual, MS_BUILTIN_Never) || ms_ty_has_invalid(types, actual) ||
      ms_ty_has_invalid(types, expected) || ms_ty_shape(&body->program->types, actual) == ms_ty_shape(&body->program->types, expected)) {
    return true;
  }
  const MsTy stored = ms_ty_unref(types, expected);
  if (stored != expected) return assignable(body, actual, stored);
  const MsTyRow *left = ms_ty_row(types, actual), *right = ms_ty_row(types, expected);
  if ((left->open || right->open) && left->id == right->id && left->arg_count == right->arg_count) return true;
  const MsTy expected_inner = ms_ty_unwrap_nullable(types, expected);
  if (expected_inner != MS_TY_NONE &&
      (ms_ty_unwrap_nullable(types, expected_inner) == MS_TY_NONE || ms_ty_is(types, actual, MS_BUILTIN_Nullable)) &&
      assignable(body, actual, expected_inner)) {
    return true;
  }
  return reads_where_var_expected(types, actual, expected) || interface_assignable(body, actual, expected) ||
         void_pointer_assignable(body, actual, expected);
}

/* ---- mismatch hints & fixes ---- */

static const char RESULT_UNWRAP_HINT[] =
    "unwrap it with a trailing '?' inside a function that returns a Result, with 'if value := x', or with '.get()'";

static bool optional_use_hint(const Body *body, MsStrBuild *out, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  if (ms_ty_unwrap_nullable(types, actual) == MS_TY_NONE || ms_ty_unwrap_nullable(types, expected) != MS_TY_NONE) return false;
  ms_check_appendf(body->program, out, "%T may be absent; test it first with 'if x != null', or give a default with 'x or default'", actual);
  return true;
}

static bool promise_wait_fits(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  return ms_ty_is(types, actual, MS_BUILTIN_Promise) && ms_ty_arg_count(types, actual) == 1 &&
         ms_ty_is(types, expected, MS_BUILTIN_Result) && ms_ty_arg_count(types, expected) == 1 &&
         ms_ty_args(types, actual)[0] == ms_ty_args(types, expected)[0];
}

static bool uncalled_function(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  if (ms_ty_kind(types, actual) != MS_TY_FUNCTION || ms_ty_kind(types, expected) == MS_TY_FUNCTION ||
      ms_ty_param_count(types, actual) != 0) return false;
  const MsTy result = ms_ty_result(types, actual);
  /* `xs.length > 0`: the call would give a UInt where the other side is an Int, still the mistake of a missing `()`. */
  return result == expected || (ms_builtin_is_int(ms_ty_builtin(types, result)) && ms_builtin_is_int(ms_ty_builtin(types, expected)));
}

static void append_hints(Body *body, MsStrBuild *out, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  if (result_ok_arg(types, actual) == expected) ms_check_appendf(body->program, out, "; %s", RESULT_UNWRAP_HINT);
  MsStrBuild hint = ms_strbuild_new();
  bool found = optional_use_hint(body, &hint, actual, expected);
  const bool to_float = ms_ty_is(types, actual, MS_BUILTIN_Int) && ms_ty_is(types, expected, MS_BUILTIN_Float);
  const bool to_int = ms_ty_is(types, actual, MS_BUILTIN_Float) && ms_ty_is(types, expected, MS_BUILTIN_Int);
  const bool to_text = (ms_ty_is(types, actual, MS_BUILTIN_Int) || ms_ty_is(types, actual, MS_BUILTIN_Float) ||
                        ms_ty_is(types, actual, MS_BUILTIN_Bool)) && ms_ty_is(types, expected, MS_BUILTIN_String);
  if (found) {
  } else if (to_float) {
    ms_strbuild_append_text(&hint, "Int does not convert to Float implicitly; write a Float literal such as 3.0, or call to_float() on an Int value");
    found = true;
  } else if (to_int) {
    ms_strbuild_append_text(&hint, "Float does not convert to Int implicitly; truncate_to_int() returns Int?, so unwrap it, e.g. value.truncate_to_int() or 0");
    found = true;
  } else if (to_text) {
    ms_check_appendf(body->program, &hint, "%T does not convert to String implicitly; interpolate it into text, e.g. f\"{value}\"", actual);
    found = true;
  } else if (ms_ty_is(types, actual, MS_BUILTIN_String) && ms_ty_is(types, expected, MS_BUILTIN_Error)) {
    ms_strbuild_append_text(&hint, "String does not convert to Error implicitly; make the error with Error(\"message\"), e.g. error(Error(\"message\"))");
    found = true;
  } else if (result_ok_arg(types, expected) == actual) {
    ms_strbuild_append_text(&hint, "wrap the value in ok(...) to return it as a success, e.g. return ok(value); when another argument is a Result call, unwrap that call with ? instead, e.g. expect_equal(f()?, value)?");
    found = true;
  } else if (promise_wait_fits(body, actual, expected)) {
    ms_strbuild_append_text(&hint, "a call that waits returns a Promise; call wait() on it to get the result");
    found = true;
  } else if (ms_ty_is(types, actual, MS_BUILTIN_Promise) && ms_ty_arg_count(types, actual) == 1 &&
             !ms_ty_is(types, expected, MS_BUILTIN_Promise)) {
    ms_check_appendf(body->program, &hint,
                     "a call that waits returns a Promise; wait() gives its result, %T!, so call wait() and unwrap it with a trailing '?' or '.get()' before using it as %T",
                     ms_ty_args(types, actual)[0], expected);
    found = true;
  } else if (uncalled_function(body, actual, expected)) {
    ms_check_appendf(body->program, &hint, "this is a method, not a property; call it with parentheses to get its %T result, as in `xs.length()`", ms_ty_result(types, actual));
    found = true;
  }
  if (found) {
    ms_strbuild_append_text(out, "; ");
    ms_strbuild_append(out, ms_strbuild_span(&hint));
  } else if (ms_ty_kind(types, expected) == MS_TY_CONTRACT && !ms_ty_is_invalid(types, actual)) {
    ms_strbuild_append_text(out, "; ");
    const MsDef *def = body_def(body, actual);
    const bool source = def != NULL && def->symbol != 0 && body->program->symbols.ptr[def->symbol].native == MS_NATIVE_SOURCE &&
                        (ms_ty_kind(types, actual) == MS_TY_TYPE || ms_ty_kind(types, actual) == MS_TY_ALTERNATIVE);
    if (has_generic_operation(body, expected)) {
      ms_check_appendf(body->program, out,
                       "%T declares an operation with type parameters of its own, so it bounds a type parameter (`fn f[T %T](x T)`) but cannot type a value",
                       expected, expected);
    } else if (source && !ms_check_implements(body->program, actual, expected)) {
      MsStrBuild gap = ms_strbuild_new();
      (void)ms_check_shape_gap(body->program, actual, expected, &gap);
      ms_check_appendf(body->program, out,
                       "%T does not satisfy %T by its own methods (%S); declare each operation as a method of %T with the interface's exact signature",
                       actual, expected, ms_strbuild_span(&gap), actual);
      ms_strbuild_free(&gap);
    } else ms_check_appendf(body->program, out, "use a concrete value implementing %T", expected);
  }
  ms_strbuild_free(&hint);
}

bool body_expr_is_atomic(const MsExpr *expr) {
  return expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER || expr->kind == MS_E_CALL ||
         expr->kind == MS_E_INDEX || expr->kind == MS_E_APPLY || expr->kind == MS_E_LIST || expr->kind == MS_E_MAP;
}

static bool all_digits(MsSpan text) {
  for (size_t i = 0; i < text.len; i++) if (text.ptr[i] < '0' || text.ptr[i] > '9') return false;
  return text.len != 0;
}

static bool rewrite(Body *body, MsSpan source, const MsExpr *expr, const char *prefix, const char *suffix, bool method) {
  const MsPos start = ms_expr_start(expr);
  MsSpan text = {0};
  if (expr->end.offset <= start.offset || !ms_span_slice(source, start.offset, expr->end.offset, &text)) return false;
  MsStrBuild out = ms_strbuild_new();
  const bool parens = method && !body_expr_is_atomic(expr);
  ms_check_appendf(body->program, &out, "%s%s%S%s%s", prefix, parens ? "(" : "", text, parens ? ")" : "", suffix);
  ms_check_attach_fix(body->program, start, expr->end, ms_strbuild_finish(&out));
  return true;
}

static void attach_to_float_fix(Body *body, MsSpan source, const MsExpr *expr, bool fallback_number_to_float) {
  MsSpan text = {0};
  const MsPos start = ms_expr_start(expr);
  if (expr->kind == MS_E_NUMBER) {
    if (ms_span_slice(source, start.offset, expr->end.offset, &text) && all_digits(text)) {
      (void)rewrite(body, source, expr, "", ".0", false);
      return;
    }
    if (!fallback_number_to_float) return;
  }
  (void)rewrite(body, source, expr, "", ".to_float()", true);
}

static void attach_fix(Body *body, const MsExpr *expr, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  if (promise_wait_fits(body, actual, expected)) { (void)rewrite(body, body->source, expr, "", ".wait()", true); return; }
  if (uncalled_function(body, actual, expected)) {
    if (body_expr_is_atomic(expr)) (void)rewrite(body, body->source, expr, "", "()", false);
    return;
  }
  if (ms_ty_is(types, actual, MS_BUILTIN_Int) && ms_ty_is(types, expected, MS_BUILTIN_Float)) {
    attach_to_float_fix(body, body->source, expr, true);
    return;
  }
  if ((ms_ty_is(types, actual, MS_BUILTIN_Int) || ms_ty_is(types, actual, MS_BUILTIN_Float) ||
       ms_ty_is(types, actual, MS_BUILTIN_Bool)) && ms_ty_is(types, expected, MS_BUILTIN_String)) {
    const MsPos start = ms_expr_start(expr);
    MsSpan text = {0};
    if (expr->end.offset <= start.offset || !ms_span_slice(body->source, start.offset, expr->end.offset, &text)) return;
    if (expr->kind == MS_E_NUMBER && all_digits(text)) { (void)rewrite(body, body->source, expr, "\"", "\"", false); return; }
    for (size_t i = 0; i < text.len; i++) if (text.ptr[i] == '"' || text.ptr[i] == '{' || text.ptr[i] == '}' || text.ptr[i] == '\n') return;
    (void)rewrite(body, body->source, expr, "f\"{", "}\"", false);
    return;
  }
  if (ms_ty_is(types, actual, MS_BUILTIN_String) && ms_ty_is(types, expected, MS_BUILTIN_Error)) {
    (void)rewrite(body, body->source, expr, "Error(", ")", false);
  }
}

/* ---- reporting ---- */

bool body_is_none_type(const Body *body, MsTy actual) {
  const MsTyTable *types = &body->program->types;
  const MsTy inner = ms_ty_unwrap_nullable(types, actual);
  if (inner == MS_TY_NONE || ms_ty_kind(types, inner) != MS_TY_VARIABLE || !ms_ty_row(types, actual)->open ||
      ms_ty_row(types, actual)->def == 0) {
    return false;
  }
  const MsDef *def = ms_defs_get(&body->program->defs, ms_ty_row(types, actual)->def);
  return def->variables.len == 1 && def->variables.ptr[0] == inner;
}

void body_report_uninferred_none(Body *body, MsPos pos) {
  if (!body->quiet) {
    ms_check_reportf(body->program, body->module, pos, MS_CODE(3080, 1),
                     "cannot infer the type of null; give it a target, e.g. `x Int? := null`, or pass a value");
  }
}

static bool same_named_pair(const MsTyTable *types, MsTy left, MsTy right, MsTy *first, MsTy *second) {
  if (left == right) return false;
  const MsTyRow *a = ms_ty_row(types, left), *b = ms_ty_row(types, right);
  if (a->name == b->name && a->def != 0 && b->def != 0 && a->def != b->def) { *first = left; *second = right; return true; }
  if (a->arg_count != b->arg_count) return false;
  for (uint32_t at = 0; at < a->arg_count; at++) {
    if (same_named_pair(types, ms_ty_args(types, left)[at], ms_ty_args(types, right)[at], first, second)) return true;
  }
  return false;
}

static void append_same_print_detail(const Body *body, MsStrBuild *out, MsTy actual, MsTy expected) {
  MsStrBuild left = ms_strbuild_new(), right = ms_strbuild_new();
  ms_ty_show(&left, body->program->names, &body->program->types, expected);
  ms_ty_show(&right, body->program->names, &body->program->types, actual);
  const bool same = ms_span_equal(ms_strbuild_span(&left), ms_strbuild_span(&right));
  ms_strbuild_free(&left);
  ms_strbuild_free(&right);
  if (!same) return;
  MsTy first = MS_TY_NONE, second = MS_TY_NONE;
  if (!same_named_pair(&body->program->types, expected, actual, &first, &second)) {
    ms_strbuild_append_text(out, "; the two print alike but differ in a detail the short form leaves out, such as a borrow or an argument mode");
    return;
  }
  const MsCheckProgram *p = body->program;
  const MsName mod_a = p->modules.ptr[p->symbols.ptr[ms_defs_get(&p->defs, ms_ty_row(&p->types, first)->def)->symbol].module].file;
  const MsName mod_b = p->modules.ptr[p->symbols.ptr[ms_defs_get(&p->defs, ms_ty_row(&p->types, second)->def)->symbol].module].file;
  ms_check_appendf(p, out, "; these are two different types both named %N: the expected one is declared in %N, the found one is declared in %N",
                   ms_ty_row(&p->types, first)->name, mod_a, mod_b);
}

void body_check_assignable(Body *body, const MsExpr *expr, MsTy actual, MsTy expected, Context context) {
  if (body->quiet || expected == MS_TY_NONE || actual == MS_TY_NONE || assignable(body, actual, expected)) return;
  const bool is_null = body_is_none_type(body, actual);
  if (is_null && ms_ty_kind(&body->program->types, expected) == MS_TY_CONTRACT) { body_report_uninferred_none(body, expr->pos); return; }
  MsStrBuild text = ms_strbuild_new();
  if (is_null) ms_check_appendf(body->program, &text, "expected %T, found null", expected);
  else ms_check_appendf(body->program, &text, "expected %T, found %T", expected, actual);
  body_context_append(body, context, &text);
  if (is_null) {
    ms_check_appendf(body->program, &text, "; null is absent, so it fits only a nullable position: declare the target %T? or give a value", expected);
  } else {
    append_same_print_detail(body, &text, actual, expected);
    append_hints(body, &text, actual, expected);
  }
  const bool hashable = ms_ty_is(&body->program->types, expected, MS_BUILTIN_Hashable);
  ms_check_report(body->program, body->module, expr->pos, hashable ? MS_CODE(3021, 0) : MS_CODE(3001, 1), ms_strbuild_finish(&text));
  if (!is_null) attach_fix(body, expr, actual, expected);
}

MsTy body_expect(Body *body, const MsExpr *expr, MsTy expected, Context context) {
  const MsTy actual = body_expr(body, expr, expected);
  const MsTyTable *types = &body->program->types;
  const bool closed = expr->kind == MS_E_LAMBDA && expected != MS_TY_NONE && actual != MS_TY_NONE &&
                      ms_ty_kind(types, expected) == MS_TY_FUNCTION && ms_ty_kind(types, actual) == MS_TY_FUNCTION &&
                      ms_ty_param_count(types, expected) == ms_ty_param_count(types, actual) &&
                      !ms_ty_has_variable(types, expected) && !ms_ty_has_variable(types, actual) &&
                      expr->u.lambda.result != NULL;
  if (expr->kind != MS_E_LAMBDA || closed) body_check_assignable(body, expr, actual, expected, context);
  return actual;
}

void body_report_empty_literal(Body *body, const MsExpr *expr) {
  for (size_t at = 0; at < body->program->diagnostics.len; at++) {
    if (ms_check_is_resolution(body->program->diagnostics.ptr[at].phase) && body->program->diagnostics.ptr[at].module == body->module) return;
  }
  ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(3080, 1), "%s",
                   expr->kind == MS_E_LIST
                       ? "cannot infer list element type; add an annotation, e.g. xs List[Int] := []"
                       : "cannot infer map key and value types; add an annotation, e.g. m Map[String, Int] := {}");
}

static void record_conversion(Body *body, const MsExpr *expr, MsConversionKind kind, MsTy from, MsTy to) {
  ms_facts_add_conversion(body->facts, &(MsConversion){expr->id, kind, from, to});
}

void body_convert(Body *body, const MsExpr *expr, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  if (actual == MS_TY_NONE || expected == MS_TY_NONE || actual == expected || ms_ty_is_invalid(types, actual) ||
      ms_ty_is_invalid(types, expected) || ms_ty_is(types, actual, MS_BUILTIN_Never)) {
    return;
  }
  const MsTy stored = ms_ty_unref(types, expected);
  if (stored != expected) {
    /* Stored as a borrow: the operand is first whatever the borrowed type needs, then its address is kept. */
    body_convert(body, expr, actual, stored);
    if (assignable(body, actual, stored)) record_conversion(body, expr, MS_CONV_REF, stored, expected);
    return;
  }
  const MsTy payload = ms_ty_unwrap_nullable(types, expected);
  if (payload != MS_TY_NONE) {
    if (payload == actual || interface_assignable(body, actual, payload) || void_pointer_assignable(body, actual, payload)) {
      record_conversion(body, expr, MS_CONV_OPTIONAL_WRAP, actual, expected);
    }
    return;
  }
  if (interface_assignable(body, actual, expected)) record_conversion(body, expr, MS_CONV_INTERFACE_VIEW, actual, expected);
  else if (ms_ty_kind(types, actual) == MS_TY_FUNCTION && ms_ty_kind(types, expected) == MS_TY_FUNCTION &&
           ms_ty_shape(&body->program->types, actual) == ms_ty_shape(&body->program->types, expected)) {
    record_conversion(body, expr, MS_CONV_FUNCTION_VALUE, actual, expected);
  } else if (reads_where_var_expected(types, actual, expected)) {
    record_conversion(body, expr, MS_CONV_FUNCTION_VALUE, actual, expected);
  }
}

/* ---- binary operand mismatch ---- */

static bool is_simple(const MsTyTable *types, MsTy ty) {
  const MsBuiltin b = ms_ty_builtin(types, ty);
  return ms_builtin_is_int(b) || ms_builtin_is_float(b) || b == MS_BUILTIN_BigInt || b == MS_BUILTIN_Decimal ||
         b == MS_BUILTIN_Bool || b == MS_BUILTIN_String;
}

static bool odd_beside_simple(const MsTyTable *types, MsTy odd, MsTy other) {
  return is_simple(types, other) &&
         (ms_ty_unwrap_nullable(types, odd) != MS_TY_NONE || result_ok_arg(types, odd) != MS_TY_NONE ||
          ms_ty_kind(types, odd) == MS_TY_FUNCTION);
}

static bool operands_differ(const Body *body, MsBinaryOp op, MsTy left, MsTy right) {
  const MsTyTable *types = &body->program->types;
  if (left == right) return false;
  if (is_simple(types, left) && is_simple(types, right)) return true;
  if (op == MS_B_EQ || op == MS_B_NE) {
    return ms_ty_unwrap_nullable(types, left) != right && ms_ty_unwrap_nullable(types, right) != left &&
           !ms_ty_is(types, left, MS_BUILTIN_Never) && !ms_ty_is(types, right, MS_BUILTIN_Never);
  }
  return odd_beside_simple(types, left, right) || odd_beside_simple(types, right, left);
}

static bool result_unwrap_hint(const MsTyTable *types, MsStrBuild *text, MsTy actual, MsTy other) {
  if (result_ok_arg(types, actual) != other) return false;
  ms_strbuild_append_text(text, RESULT_UNWRAP_HINT);
  return true;
}

static void append_operand_hint(const Body *body, MsStrBuild *text, MsBinaryOp op, MsTy a, MsTy b) {
  const MsTyTable *types = &body->program->types;
  const bool int_float = (ms_ty_is(types, a, MS_BUILTIN_Int) && ms_ty_is(types, b, MS_BUILTIN_Float)) ||
                         (ms_ty_is(types, a, MS_BUILTIN_Float) && ms_ty_is(types, b, MS_BUILTIN_Int));
  const bool text_int = (ms_ty_is(types, a, MS_BUILTIN_String) && ms_ty_is(types, b, MS_BUILTIN_Int)) ||
                        (ms_ty_is(types, a, MS_BUILTIN_Int) && ms_ty_is(types, b, MS_BUILTIN_String));
  if (uncalled_function(body, a, b) || uncalled_function(body, b, a)) {
    ms_strbuild_append_text(text, "this is a method, not a property; call it with parentheses, as in `xs.length()`");
  } else if (optional_use_hint(body, text, a, b) || optional_use_hint(body, text, b, a) ||
             result_unwrap_hint(types, text, a, b) || result_unwrap_hint(types, text, b, a)) {
    return;
  } else if (int_float) {
    ms_strbuild_append_text(text, "convert the Int with value.to_float(), or the Float with value.truncate_to_int() (returns Int?)");
  } else if (op == MS_B_MUL && text_int) {
    ms_strbuild_append_text(text, "to repeat text write text.repeat(count), which returns a String");
  } else {
    ms_strbuild_append_text(text, "convert one side so both have one type (e.g. interpolate into text with f\"{value}\", or convert between Int and Float)");
  }
}

bool body_report_operand_mismatch(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  if (!operands_differ(body, op, left, right)) return false;
  if (body->quiet) return true;
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "operator operands require the same independently known type, found %T %s %T; ",
                   left, ms_binary_str(op), right);
  append_operand_hint(body, &text, op, left, right);
  ms_check_report(body->program, body->module, expr->pos, MS_CODE(3001, 0), ms_strbuild_finish(&text));
  const MsTyTable *types = &body->program->types;
  const MsSpan source = body->program->modules.ptr[body->module].source;
  if (uncalled_function(body, left, right) && body_expr_is_atomic(expr->u.bin.left)) {
    (void)rewrite(body, source, expr->u.bin.left, "", "()", false);
  } else if (uncalled_function(body, right, left) && body_expr_is_atomic(expr->u.bin.right)) {
    (void)rewrite(body, source, expr->u.bin.right, "", "()", false);
  } else if (ms_ty_is(types, left, MS_BUILTIN_Int) && ms_ty_is(types, right, MS_BUILTIN_Float)) {
    const bool one = op == MS_B_ADD || op == MS_B_SUB || op == MS_B_MUL || op == MS_B_DIV || op == MS_B_REM ||
                     op == MS_B_BITAND || op == MS_B_BITOR || op == MS_B_BITXOR;
    const size_t at = expr->pos.offset + (one ? 1 : 2);
    if (!(at < source.len && source.ptr[at] == '=')) attach_to_float_fix(body, source, expr->u.bin.left, false);
  } else if (ms_ty_is(types, left, MS_BUILTIN_Float) && ms_ty_is(types, right, MS_BUILTIN_Int)) {
    attach_to_float_fix(body, source, expr->u.bin.right, false);
  }
  return true;
}

/* ---- unknown member & case diagnostics ---- */

static void member_names(Body *body, MsTy receiver, MsSpanList *out) {
  MsCheckProgram *program = body->program;
  const size_t first = out->len;
  const MsDef *def = body_def(body, receiver);
  if (def != NULL && ms_ty_kind(&program->types, receiver) == MS_TY_TYPE) {
    for (size_t i = 0; i < def->fields.len; i++) ms_span_list_push(out, ms_names_span(program->names, def->fields.ptr[i].name));
  }
  for (size_t i = 0; def != NULL && i < def->operations.len; i++) ms_span_list_push(out, ms_names_span(program->names, def->operations.ptr[i].name));
  ms_check_native_names(program, receiver, out);
  for (size_t i = 0; i < program->methods.len; i++) {
    const MsMethodEntry *entry = &program->methods.ptr[i];
    MsTyList bound = {0};
    for (uint32_t at = 0; at < entry->shared; at++) ms_ty_list_push(&bound, MS_TY_NONE);
    if (ms_check_unify_receiver(&program->types, entry->receiver, receiver, entry->variables.ptr, entry->shared, bound.ptr) &&
        ms_check_bounds_satisfied(program, entry->variables.ptr, entry->shared, bound.ptr)) {
      ms_span_list_push(out, ms_names_span(program->names, entry->name));
    }
    ms_ty_list_free(&bound);
  }
  const bool prim = ms_ty_kind(&program->types, receiver) == MS_TY_PRIMITIVE;
  const bool text = ms_ty_is(&program->types, receiver, MS_BUILTIN_String);
  size_t kept = first;
  for (size_t i = first; i < out->len; i++) {
    if (!(prim && ms_span_is_text(out->ptr[i], "clone")) && !(text && ms_span_is_text(out->ptr[i], "to_string"))) {
      out->ptr[kept++] = out->ptr[i];
    }
  }
  out->len = kept;
}

static bool has_name(const MsSpanList *names, MsSpan name) {
  for (size_t i = 0; i < names->len; i++) if (ms_span_equal(names->ptr[i], name)) return true;
  return false;
}

static size_t unique_count(const MsSpanList *names) {
  size_t count = 0;
  for (size_t i = 0; i < names->len; i++) {
    bool seen = false;
    for (size_t at = 0; at < i && !seen; at++) seen = ms_span_equal(names->ptr[at], names->ptr[i]);
    count += seen ? 0 : 1;
  }
  return count;
}

static bool name_in_list(MsSpan name, const char *const *names) {
  for (size_t i = 0; names[i] != NULL; i++) if (ms_span_is_text(name, names[i])) return true;
  return false;
}
#define NAME_IN(name, ...) name_in_list(name, (const char *const[]){__VA_ARGS__, NULL})

static bool habit_before_payload(Body *body, MsTy receiver, MsName id, MsSpan name, MsStrBuild *out) {
  const MsTyTable *types = &body->program->types;
  const MsSymbol *sym = body_find_symbol(body, id);
  if (sym != NULL && sym->kind == MS_SYMBOL_FN) {
    ms_check_appendf(body->program, out,
                     "; %S is a function here, not a method of %T: call it as %S(value) with the value as an argument, or declare it as a method with `fn %T.%S()`",
                     name, receiver, name, receiver, name);
    return true;
  }
  const bool optional = ms_ty_is(types, receiver, MS_BUILTIN_Nullable), result = ms_ty_is(types, receiver, MS_BUILTIN_Result);
  const char *fix = NULL;
  if (optional && (NAME_IN(name, "unwrap", "expect", "value", "unwrap_or") || NAME_IN(name, "unwrap_or_else", "or_default", "unwrap_or_default"))) {
    fix = "read a nullable with `x or default` or `if x != null { ... }`";
  } else if (optional && NAME_IN(name, "map_or", "is_some_and", "flatten", "filter")) {
    fix = "test a nullable with `if x != null { ... }` or give it a default with `x or default`";
  } else if (result && (NAME_IN(name, "unwrap", "expect", "unwrap_or", "unwrap_or_else") || NAME_IN(name, "unwrap_or_default"))) {
    fix = "read a Result with `x?` inside a fn that returns Result, x.get_or(default), x.get_or_else(create) for a lazy fallback, or `if value := x { ... }`";
  } else if (result && NAME_IN(name, "unwrap_err", "err", "ok")) {
    fix = "inspect a Result with `if value := x { ... }` or is_error()";
  }
  if (fix != NULL) { ms_check_appendf(body->program, out, "; %s", fix); return true; }
  if (!optional && !result && NAME_IN(name, "is_none", "is_some")) {
    ms_check_appendf(body->program, out,
                     "; a value of type %T is never null here. xs[i] returns the element and faults when i is out of range: use xs.get_or(i, default) for a fallback, or check i against xs.length() first",
                     receiver);
    return true;
  }
  return false;
}

static const char *const MEMBER_SYNONYMS[][4] = {
    {"len", "length", "scalar_length"}, {"size", "length", "scalar_length"},
    {"count", "length", "scalar_length"}, {"length", "scalar_length"}, {"push", "append", "add"}, {"add", "append"},
    {"insert", "append", "add"}, {"delete", "remove"}, {"decode", "to_string"}, {"toString", "to_string"},
    {"to_text", "to_string"}, {"includes", "contains"}, {"has", "contains"}, {"indexOf", "index_of"},
    {"find_index", "index_of"}, {"reduce", "fold"}, {"each", "for_each"}, {"substring", "slice", "view"},
    {"substr", "slice", "view"}, {"charAt", "scalar_at"}, {"char_at", "scalar_at"}, {"sort", "sorted"},
    {"trim_left", "trim_start"}, {"trim_right", "trim_end"}, {"to_upper", "upper"}, {"to_lower", "lower"},
    {"to_uppercase", "upper"}, {"to_lowercase", "lower"}, {"toUpperCase", "upper"}, {"toLowerCase", "lower"},
    {"trimStart", "trim_start"}, {"trimEnd", "trim_end"}, {"to_int", "parse_int", "truncate_to_int"},
    {"replace_all", "replace"}, {"replace_n", "replace", "replace_first"},
};

static bool synonym_hint(MsSpan name, const MsSpanList *names, MsStrBuild *out) {
  MsStrBuild snake = ms_strbuild_new(), found = ms_strbuild_new();
  for (size_t i = 0; i < name.len; i++) {
    const uint8_t c = name.ptr[i];
    if (c >= 'A' && c <= 'Z') { ms_strbuild_append_byte(&snake, '_'); ms_strbuild_append_byte(&snake, (uint8_t)(c - 'A' + 'a')); }
    else ms_strbuild_append_byte(&snake, c);
  }
  size_t count = 0;
  if (ms_strbuild_length(&snake) != name.len && has_name(names, ms_strbuild_span(&snake))) {
    ms_strbuild_append_byte(&found, '\'');
    ms_strbuild_append(&found, ms_strbuild_span(&snake));
    ms_strbuild_append_byte(&found, '\'');
    count++;
  }
  for (size_t row = 0; row < MS_COUNT_OF(MEMBER_SYNONYMS); row++) {
    if (!ms_span_is_text(name, MEMBER_SYNONYMS[row][0])) continue;
    for (size_t at = 1; at < 4 && MEMBER_SYNONYMS[row][at] != NULL; at++) {
      for (size_t i = 0; i < names->len; i++) {
        if (ms_span_is_text(names->ptr[i], MEMBER_SYNONYMS[row][at])) {
          ms_strbuild_append_text(&found, count++ == 0 ? "'" : " or '");
          ms_strbuild_append_text(&found, MEMBER_SYNONYMS[row][at]);
          ms_strbuild_append_byte(&found, '\'');
        }
      }
    }
  }
  if (count != 0) {
    ms_strbuild_append_text(out, "; did you mean ");
    ms_strbuild_append(out, ms_strbuild_span(&found));
    ms_strbuild_append_byte(out, '?');
  }
  ms_strbuild_free(&snake);
  ms_strbuild_free(&found);
  return count != 0;
}

static void append_available(MsStrBuild *out, const MsSpanList *names, MsSpan name) {
  const size_t total = unique_count(names);
  MsSpanList same = {0};
  if (total > 40) {
    for (size_t i = 0; i < names->len; i++) {
      if (name.len != 0 && names->ptr[i].len != 0 && names->ptr[i].ptr[0] == name.ptr[0]) ms_span_list_push(&same, names->ptr[i]);
    }
  }
  if (same.len != 0) {
    ms_strbuild_append_text(out, "; available starting with '");
    ms_strbuild_append(out, (MsSpan){name.ptr, 1});
    ms_strbuild_append_text(out, "': ");
    ms_suggest_list(out, &same, same.len);
    ms_strbuild_printf(out, "; %zu members in total", total);
  } else {
    ms_strbuild_append_text(out, "; available: ");
    ms_suggest_list(out, names, 40);
  }
  ms_span_list_free(&same);
}

static bool unmet_member_bound(Body *body, MsTy receiver, MsName name, MsStrBuild *out) {
  MsCheckProgram *program = body->program;
  MsTyTable *types = &program->types;
  for (size_t i = 0; i < program->methods.len; i++) {
    const MsMethodEntry *entry = &program->methods.ptr[i];
    if (entry->name != name) continue;
    MsTyList bound = {0};
    for (uint32_t at = 0; at < entry->shared; at++) ms_ty_list_push(&bound, MS_TY_NONE);
    if (!ms_check_unify_receiver(types, entry->receiver, receiver, entry->variables.ptr, entry->shared, bound.ptr)) {
      ms_ty_list_free(&bound);
      continue;
    }
    for (uint32_t at = 0; at < entry->shared; at++) {
      const MsTy actual = bound.ptr[at];
      const MsTyVariable *rec = ms_ty_variable(types, entry->variables.ptr[at]);
      for (size_t each = 0; actual != MS_TY_NONE && rec != NULL && each < rec->bounds.len; each++) {
        const MsTy wanted = ms_ty_subst(types, rec->bounds.ptr[each], entry->variables.ptr, bound.ptr, entry->shared);
        if (ms_check_implements(program, actual, wanted)) continue;
        ms_check_appendf(program, out, "; %N requires %T to be %T; ", name, actual, wanted);
        if (ms_ty_kind(types, actual) == MS_TY_VARIABLE) ms_check_appendf(program, out, "declare %T %T on the enclosing function", actual, wanted);
        else ms_check_unsatisfied_message(program, actual, wanted, "use a type that implements it", out);
        ms_ty_list_free(&bound);
        return true;
      }
    }
    ms_ty_list_free(&bound);
  }
  return false;
}

static bool payload_or_collection_hint(Body *body, MsTy receiver, MsSpan name, bool field, const MsSpanList *names, MsStrBuild *out) {
  const MsTyTable *types = &body->program->types;
  const bool optional = ms_ty_is(types, receiver, MS_BUILTIN_Nullable);
  if ((optional || ms_ty_is(types, receiver, MS_BUILTIN_Result)) && ms_ty_arg_count(types, receiver) > 0) {
    const MsTy payload = ms_ty_args(types, receiver)[0];
    MsSpanList inner = {0};
    member_names(body, payload, &inner);
    const bool has = has_name(&inner, name);
    ms_span_list_free(&inner);
    if (has) {
      ms_check_appendf(body->program, out, "; the value is a %s of %T, which has %S", optional ? "nullable" : "Result", payload, name);
      if (optional && field) {
        ms_check_appendf(body->program, out,
                         ": a field is not narrowed by a null test, so bind it to a name first, as in `x := a.b` then `if x != null { x.%S }`, or write `x or default`", name);
        return true;
      }
      ms_strbuild_append_text(out, ": unwrap it first with ");
      ms_strbuild_append_text(out, optional ? "`if x != null { ... }` or `x or default`"
                                            : "`x?` inside a fn that returns Result, `if value := x { ... }` or x.get_or(default)");
      return true;
    }
  }
  const bool collection = ms_ty_is(types, receiver, MS_BUILTIN_List) || ms_ty_is(types, receiver, MS_BUILTIN_Map) ||
                          ms_ty_is(types, receiver, MS_BUILTIN_Set);
  if (collection && (ms_span_is_text(name, "some") || ms_span_is_text(name, "every"))) {
    ms_check_appendf(body->program, out, "; %S(predicate) is now %s(predicate)", name, ms_span_is_text(name, "some") ? "any" : "all");
    return true;
  }
  if (ms_ty_is(types, receiver, MS_BUILTIN_Map) && ms_span_is_text(name, "set")) {
    ms_strbuild_append_text(out, "; write m[key] = value or m.add(key, value) to insert or replace a Map entry; available: ");
    ms_suggest_list(out, names, names->len);
    return true;
  }
  return synonym_hint(name, names, out);
}

static MsSpan declaring_interface(const Body *body, MsTy variable, MsName name) {
  const MsCheckProgram *program = body->program;
  for (size_t i = 1; i < program->symbols.len; i++) {
    const MsSymbol *sym = &program->symbols.ptr[i];
    const MsDef *def = sym->kind == MS_SYMBOL_TYPE && sym->def != 0 ? ms_defs_get(&program->defs, sym->def) : NULL;
    if (def == NULL || def->kind != MS_TY_CONTRACT || body_find_symbol(body, sym->name) != sym ||
        sym->name == ms_ty_row(&program->types, variable)->name) continue;
    for (size_t at = 0; at < def->operations.len; at++) {
      if (def->operations.ptr[at].name == name) return ms_names_span(program->names, sym->name);
    }
  }
  return (MsSpan){0};
}

void body_report_unknown_member(Body *body, const MsExpr *member, MsTy receiver) {
  const MsTyTable *types = &body->program->types;
  if (body->quiet || ms_ty_has_invalid(types, receiver)) return;
  const MsSpan name = ms_names_span(body->program->names, member->u.member.name);
  if (ms_span_is_text(name, MS_INDEX_SET)) {
    ms_check_reportf(body->program, body->module, member->pos, MS_CHECK_TYPE,
                     "index assignment requires a List[T], Map[K, V], or IndexedSet[K, V]; Bytes and String are immutable, build a new value instead");
    return;
  }
  MsStrBuild unmet_msg = ms_strbuild_new();
  const bool unmet = unmet_member_bound(body, receiver, member->u.member.name, &unmet_msg);
  if ((name.len != 0 && name.ptr[0] == '[') ||
      (!unmet && ms_ty_kind(types, receiver) != MS_TY_PRIMITIVE && ms_check_standard_operation(body->program, member->u.member.name, receiver))) {
    ms_strbuild_free(&unmet_msg);
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "unknown or ambiguous member %S on %T", name, receiver);
  MsSpanList names = {0};
  member_names(body, receiver, &names);
  if (unmet) ms_strbuild_append(&text, ms_strbuild_span(&unmet_msg));
  else if (habit_before_payload(body, receiver, member->u.member.name, name, &text)) {}
  else if (payload_or_collection_hint(body, receiver, name, member->u.member.left->kind == MS_E_MEMBER, &names, &text)) {}
  else if (ms_suggest_did_you_mean(&text, name, &names)) {
    if (unique_count(&names) <= 40) append_available(&text, &names, name);
  } else if (names.len != 0) append_available(&text, &names, name);
  else if (ms_ty_kind(types, receiver) == MS_TY_VARIABLE) {
    const MsTyVariable *var = ms_ty_variable(&body->program->types, receiver);
    const MsSpan bound = declaring_interface(body, receiver, member->u.member.name);
    if (var->bounds.len != 0) {
      ms_check_appendf(body->program, &text, "; no bound of %T declares it: add ", receiver);
      if (bound.len == 0) ms_strbuild_append_text(&text, "an interface that does to its bounds");
      else {
        ms_check_appendf(body->program, &text, "`%S` to its bounds, as in `[%T", bound, receiver);
        for (size_t at = 0; at < var->bounds.len; at++) ms_check_appendf(body->program, &text, "%s%T", at == 0 ? " " : " & ", var->bounds.ptr[at]);
        ms_check_appendf(body->program, &text, " & %S]`", bound);
      }
      ms_strbuild_append_text(&text, ", or call it on a concrete type");
    } else {
      const MsSpan named = bound.len != 0 ? bound : ms_span_of_text("Contract");
      ms_check_appendf(body->program, &text,
                       "; %T has no bound, so it has no operations: bound it where it is declared, as in `fn f[%T %S]` for a function or `fn var Repository[%T %S].add` for a method of a generic type",
                       receiver, receiver, named, receiver, named);
    }
  } else ms_strbuild_append_text(&text, "; this type has no fields or operations");
  ms_span_list_free(&names);
  ms_strbuild_free(&unmet_msg);
  const bool wait = ms_ty_is(types, receiver, MS_BUILTIN_Result) && ms_span_is_text(name, "wait");
  if (wait) ms_strbuild_append_text(&text, "; this call returns its Result directly, not a Promise, so drop `.wait()`");
  ms_check_report(body->program, body->module, member->pos, MS_CODE(2001, 3), ms_strbuild_finish(&text));
  const MsSpan source = body->program->modules.ptr[body->module].source;
  const size_t after = (size_t)member->pos.offset + name.len;
  if (wait && member->pos.offset > 0 && after + 2 <= source.len && source.ptr[after] == '(' && source.ptr[after + 1] == ')') {
    ms_check_attach_fix(body->program, (MsPos){member->pos.offset - 1, member->pos.line, member->pos.column - 1},
                        (MsPos){(uint32_t)after + 2, member->pos.line, member->pos.column + (uint32_t)name.len + 2},
                        ms_string_from_span(ms_span_of_text("")));
  }
}

bool body_report_type_member(Body *body, MsPos pos, MsTy owner, MsName name, bool call) {
  const MsTyTable *types = &body->program->types;
  const MsDef *def = body_def(body, owner);
  const bool optional = ms_ty_is(types, owner, MS_BUILTIN_Nullable), contract = ms_ty_kind(types, owner) == MS_TY_CONTRACT;
  const bool prim = def == NULL && ms_builtin_primitive(ms_names_span(body->program->names, ms_ty_row(types, owner)->name)) != MS_BUILTIN_NONE;
  const bool result = ms_ty_is(types, owner, MS_BUILTIN_Result);
  if (!optional && !result && !contract && !prim && !(call && def != NULL && def->cases.len == 0)) return false;
  if (body->quiet) return true;
  if (result) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "Result has no qualified cases; write ok(value) or error(cause), and put the type on the binding when nothing else gives it, e.g. r Int! := error(cause)");
  } else if (optional) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "Nullable has no qualified cases; write null or the plain value where a T? is expected, and put the type on the binding, e.g. x Int? := null");
  } else if (contract) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "%T is an interface, not an alternative; declare a concrete type with the methods %T lists, then construct that concrete type",
                     owner, owner);
  } else {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "%T has no cases or static members, so `%T.%N%s does not exist; if %N is a module function, import it and call %N(...); if it is a method, call it on a value",
                     owner, owner, name, call ? "(...)`" : "`", name, name);
  }
  return true;
}

bool body_report_primitive_member(Body *body, const MsExpr *left, MsPos pos, MsName name, bool call) {
  const MsBuiltin builtin = ms_builtin_primitive(ms_names_span(body->program->names, left->u.sym));
  if (builtin == MS_BUILTIN_NONE) return false;
  const MsTy owner = body_primitive(body, builtin);
  body_set_type(body, left->id, owner);
  return body_report_type_member(body, pos, owner, name, call);
}

void body_report_unknown_case(Body *body, MsPos pos, MsName name, MsTy owner, bool call) {
  const MsDef *def = body_def(body, owner);
  if (body->quiet || (call && (def == NULL || def->cases.len == 0))) return;
  if (def == NULL || def->cases.len == 0) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION, "%N has no member %N; a type name is followed only by an enum case",
                     ms_ty_row(&body->program->types, owner)->name, name);
    return;
  }
  MsSpanList names = {0};
  for (size_t i = 0; i < def->cases.len; i++) ms_span_list_push(&names, ms_names_span(body->program->names, def->cases.ptr[i].name));
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "%s %N of %T; cases: ", call ? "unknown alternative case" : "unknown or non-nullary alternative case", name, owner);
  ms_suggest_list(&text, &names, 12);
  if (!call) ms_strbuild_append_text(&text, " (cases with payloads need call syntax)");
  ms_check_report(body->program, body->module, pos, MS_CHECK_RESOLUTION, ms_strbuild_finish(&text));
  ms_span_list_free(&names);
}

void body_report_uninferred_case(Body *body, const MsExpr *expr, MsTy owner) {
  if (body->quiet) return;
  const MsName type_name = ms_ty_row(&body->program->types, owner)->name;
  ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(3080, 1),
                   "cannot infer the type arguments of %N for this case; annotate the binding or write them, e.g. %N[Int].%N",
                   type_name, type_name, expr->u.member.name);
}

/* ---- unknown-binding habit hints & suggestions (formerly body_flow.c) ---- */

typedef struct BindingHabit { const char *names[10]; const char *text, *edit; } BindingHabit;
static const BindingHabit BINDING_HABITS[] = {
    {{"range"}, "there is no range function: write start..end for the integers from start up to but excluding end, or range_by from \"@std/collections/collections.ms\" for a stepped list", NULL},
    {{"nil", "none", "None", "undefined"}, "Manuscript writes absence as null: a nullable `T?` is a `T` or null, and a present value is just the value, which converts where a nullable is expected", "null"},
    {{"Some"}, "there is no Some: a plain value converts where a nullable is expected, so pass it directly", NULL},
    {{"Ok"}, "write the lowercase ok(value) for a successful Result", "ok"},
    {{"Err", "err", "Error"}, "write error(Error(\"...\")) for a failed Result", "error"},
    {{"True"}, "booleans are lowercase: write true and false", "true"},
    {{"False"}, "booleans are lowercase: write true and false", "false"},
    {{"len"}, "there is no {}() function: call the length member, e.g. xs.length() (String length is bytes; scalar_length counts scalars)", NULL},
    {{"str", "toString", "repr", "sprintf"}, "to make text, interpolate: f\"{value}\", or call value.to_string()", NULL},
    {{"int", "parseInt", "atoi", "Number", "parse_int"}, "parse text with text.parse_int(), which returns Int?; Float has truncate_to_int()", NULL},
    {{"float", "parseFloat", "parse_float"}, "parse text with text.parse_float(), which returns Float?; an Int converts with value.to_float()", NULL},
    {{"Object", "Array", "dict", "list"}, "use the prelude List[T] and Map[K, V] types without imports; read a Map with m.keys(), m.values() or m.entries()", NULL},
    {{"Math", "math"}, "the math functions (floor, sqrt, pow, ...) are in \"@std/math/math.ms\": import floor from \"@std/math/math.ms\"", NULL},
    {{"console", "System", "fmt", "os", "println", "printf", "puts", "echo"}, "there is no {}: use print(value), which writes any value and a newline; for write errors or bytes import stdout from \"@std/io/io.ms\" and call stdout().write(\"text\\n\")", NULL},
    {{"spawn", "Promise", "Future", "Thread", "thread", "setTimeout", "setInterval"}, "there is no free {}: start concurrent work with promise(() => ...) from \"@std/concurrency/promise.ms\" and call wait() on the returned Promise", NULL},
};

static bool binding_name_habit(MsSpan name, MsStrBuild *hint, const char **edit) {
  for (size_t i = 0; i < MS_COUNT_OF(BINDING_HABITS); i++) {
    for (size_t j = 0; j < MS_COUNT_OF(BINDING_HABITS[i].names) && BINDING_HABITS[i].names[j] != NULL; j++) {
      if (!ms_span_is_text(name, BINDING_HABITS[i].names[j])) continue;
      for (const char *at = BINDING_HABITS[i].text; *at != '\0'; at++) {
        if (at[0] == '{' && at[1] == '}') { ms_strbuild_append(hint, name); at++; } else ms_strbuild_append_byte(hint, (uint8_t)*at);
      }
      *edit = BINDING_HABITS[i].edit;
      return true;
    }
  }
  return false;
}

static bool binding_always_known(MsSpan text) {
  static const char *const SPECIAL[] = {"..", "_", "self", "fixture", "print", "ok_or", "__LINE__", "__FILE__"};
  for (size_t i = 0; i < MS_COUNT_OF(SPECIAL); i++) if (ms_span_is_text(text, SPECIAL[i])) return true;
  return ms_is_prelude_type(text) || ms_builtin_primitive(text) != MS_BUILTIN_NONE;
}

static void collect_value_names(const Body *body, MsSpanList *names) {
  const MsCheckProgram *program = body->program;
  for (size_t i = 0; i < body->locals.len; i++) {
    if (!body->locals.ptr[i].rejected) ms_span_list_push(names, ms_names_span(program->names, body->locals.ptr[i].name));
  }
  const MsModuleInfo *info = &program->modules.ptr[body->module];
  const MsScope *scopes[2] = {&info->scope, &info->imports};
  for (size_t s = 0; s < 2; s++) {
    size_t cur = 0;
    MsName key = 0;
    MsSymbolId *id = NULL;
    while (ms_scope_next(scopes[s], &cur, &key, &id)) {
      if (*id != 0 && program->symbols.ptr[*id].kind == MS_SYMBOL_FN) ms_span_list_push(names, ms_names_span(program->names, key));
    }
  }
  ms_span_list_push(names, ms_span_of_text("print"));
  ms_span_list_push(names, ms_span_of_text("ok_or"));
}

void body_report_unknown_binding(Body *body, MsPos pos, MsName name, bool allow_special) {
  MsCheckProgram *program = body->program;
  const MsSpan text = ms_names_span(program->names, name);
  if (body->quiet || (allow_special && (binding_always_known(text) || (body->self_ty != MS_TY_NONE && ms_span_is_text(text, "Self")))) ||
      ms_check_imported_from_missing(program, body->module, name)) return;
  for (size_t i = 0; i < program->diagnostics.len; i++) {
    const MsCheckDiag *d = &program->diagnostics.ptr[i];
    if (d->module == body->module && d->pos.offset == pos.offset && ms_check_is_resolution(d->phase)) return;
  }
  MsStrBuild htext = ms_strbuild_new(), near_edit = ms_strbuild_new(), stmt = ms_strbuild_new(), habit = ms_strbuild_new(), mod_path = ms_strbuild_new();
  const char *edit = NULL;
  bool near = false, imp = false;
  const bool has_self = body->self_ty != MS_TY_NONE;
  MsTy fty = MS_TY_NONE;
  uint32_t fi = 0;
  if (ms_span_is_text(text, "this")) {
    ms_strbuild_append_text(&htext, has_self ? "; the receiver in a method is 'self'; write self instead of this" : "; there is no 'this'; inside a method the receiver is 'self'");
    edit = has_self ? "self" : NULL;
  } else if (ms_span_is_text(text, "pass")) {
    ms_strbuild_append_text(&htext, "; 'pass' is not a keyword, so write 'void' for an empty block or match arm");
  } else if (binding_name_habit(text, &habit, &edit)) {
    ms_check_appendf(program, &htext, "; %S", ms_strbuild_span(&habit));
  } else if (has_self && body_field(body, body->self_ty, name, &fty, &fi)) {
    ms_strbuild_printf(&htext, "; %.*s is a field of this method's receiver, so write self.%.*s", (int)text.len, (const char *)text.ptr, (int)text.len, (const char *)text.ptr);
    ms_strbuild_append_text(&near_edit, "self."); ms_strbuild_append(&near_edit, text); near = true;
  } else if (ms_std_exporter(program, text, false, &mod_path)) {
    ms_check_appendf(program, &htext, "; add: import %S from \"%S\"", text, ms_strbuild_span(&mod_path));
    ms_check_appendf(program, &stmt, "import %S from \"%S\"\n", text, ms_strbuild_span(&mod_path));
    imp = true;
  } else {
    MsSpanList candidates = {0};
    MsSpan near_name = {0};
    collect_value_names(body, &candidates);
    if (ms_suggest_closest(text, &candidates, &near_name)) {
      ms_check_appendf(program, &htext, "; did you mean '%S'?", near_name);
      ms_strbuild_append(&near_edit, near_name); near = true;
    } else {
      ms_check_appendf(program, &htext, "; declare it with '%S := ...' before use, define 'fn %S(...) T { ... }', or import it from a module", text, text);
    }
    ms_span_list_free(&candidates);
  }
  ms_check_reportf(program, body->module, pos, MS_CODE(2001, 1), "unknown binding %S%S", text, ms_strbuild_span(&htext));
  const MsPos end = {.offset = pos.offset + (uint32_t)text.len, .line = pos.line, .column = pos.column + (uint32_t)text.len};
  if (edit != NULL) ms_check_attach_fix(program, pos, end, ms_string_from_span(ms_span_of_text(edit)));
  else if (near) ms_check_attach_fix(program, pos, end, ms_string_from_span(ms_strbuild_span(&near_edit)));
  else if (imp) ms_check_attach_fix(program, (MsPos){0, 1, 1}, (MsPos){0, 1, 1}, ms_string_from_span(ms_strbuild_span(&stmt)));
  ms_strbuild_free(&htext); ms_strbuild_free(&near_edit); ms_strbuild_free(&stmt); ms_strbuild_free(&habit); ms_strbuild_free(&mod_path);
}
