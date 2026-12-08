/* compiler/check/mismatch.c: checking a value against the type its position expects.
 *
 * body_expect types an expression and reports "expected X, found Y (in <context>)" when the type does not fit.
 * A type fits when it is the expected type, Never, a nullable's payload type, a concrete type that implements
 * an expected interface, or when either side is still open or invalid (an inference gap or an error already
 * reported). The message carries the oracle's hint and, where the oracle offers one, a repairing edit. */
#include "compiler/check/body.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/walk.h"

static bool is_optional(const Body *body, MsTy ty) {
  return ms_ty_is(&body->program->types, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(&body->program->types, ty) == 1;
}

static bool is_result_ty(const Body *body, MsTy ty) {
  return ms_ty_is(&body->program->types, ty, MS_BUILTIN_Result) && ms_ty_arg_count(&body->program->types, ty) > 0;
}

/* Whether `ty` is, or holds, an invalid type. */
bool holds_invalid(const MsTyTable *types, MsTy ty, int depth) {
  (void)depth;
  return ty == MS_TY_NONE || ms_ty_row(types, ty)->has_invalid;
}

static bool has_generic_operation(const Body *body, MsTy contract) {
  const MsDef *def = body_def(body, contract);
  for (size_t index = 0; def != NULL && index < def->operations.len; index++) {
    if (def->operations.ptr[index].variables.len != 0) {
      return true;
    }
  }
  return false;
}

static bool interface_assignable(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  return ms_ty_kind(types, expected) == MS_TY_CONTRACT && ms_ty_kind(types, actual) != MS_TY_CONTRACT &&
         !has_generic_operation(body, expected) && ms_check_implements(body->program, actual, expected);
}

static bool body_void_pointer_assignable(const Body *body, MsTy actual, MsTy expected);
static bool body_reads_where_var_expected(const MsTyTable *types, MsTy actual, MsTy expected);

/* Whether a value of type `actual` may stand where `expected` is required. */
static bool assignable(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  if (actual == expected || ms_ty_is(types, actual, MS_BUILTIN_Never) || holds_invalid(types, actual, 6) ||
      holds_invalid(types, expected, 6)) {
    return true;
  }
  if (ms_ty_shape(&body->program->types, actual) == ms_ty_shape(&body->program->types, expected)) {
    return true;
  }
  /* An open type on either side is an unbound inference slot: the same nominal type fits. */
  const MsTyRow *left = ms_ty_row(types, actual);
  const MsTyRow *right = ms_ty_row(types, expected);
  if ((left->open || right->open) && left->id == right->id && left->arg_count == right->arg_count) {
    return true;
  }
  /* A value wraps once: a plain Int is not an Int??, though an Int? is. */
  if (is_optional(body, expected) &&
      (!is_optional(body, ms_ty_args(types, expected)[0]) || ms_ty_is(types, actual, MS_BUILTIN_Nullable)) &&
      assignable(body, actual, ms_ty_args(types, expected)[0])) {
    return true;
  }
  return body_reads_where_var_expected(types, actual, expected) || interface_assignable(body, actual, expected) ||
         body_void_pointer_assignable(body, actual, expected);
}

static void show(const Body *body, MsStrBuild *out, MsTy ty) {
  ms_ty_show(out, body->program->names, &body->program->types, ty);
}

static bool is_builtin(const Body *body, MsTy ty, MsBuiltin builtin) {
  return ms_ty_is(&body->program->types, ty, builtin);
}

static MsTy first_arg(const Body *body, MsTy ty) {
  return ms_ty_arg_count(&body->program->types, ty) != 0 ? ms_ty_args(&body->program->types, ty)[0] : MS_TY_NONE;
}

/* ---- hints ---- */

static const char RESULT_UNWRAP_HINT[] =
    "unwrap it with a trailing '?' inside a function that returns a compatible Result, with 'if value := x', or with '.get()'";

static bool optional_use_hint(const Body *body, MsStrBuild *out, MsTy actual, MsTy expected) {
  if (!is_optional(body, actual) || is_optional(body, expected)) {
    return false;
  }
  ms_check_appendf(body->program, out,
                   "%T may be absent; test it first with 'if x != null', or give a default with 'x or default'", actual);
  return true;
}

static bool number_conversion_hint(const Body *body, MsStrBuild *out, MsTy actual, MsTy expected) {
  const bool to_float = is_builtin(body, actual, MS_BUILTIN_Int) && is_builtin(body, expected, MS_BUILTIN_Float);
  const bool to_int = is_builtin(body, actual, MS_BUILTIN_Float) && is_builtin(body, expected, MS_BUILTIN_Int);
  const bool to_text = (is_builtin(body, actual, MS_BUILTIN_Int) || is_builtin(body, actual, MS_BUILTIN_Float) ||
                        is_builtin(body, actual, MS_BUILTIN_Bool)) &&
                       is_builtin(body, expected, MS_BUILTIN_String);
  if (to_float) {
    ms_strbuild_append_text(out, "Int does not convert to Float implicitly; write a Float literal such as 3.0, or call to_float() on an Int value");
  } else if (to_int) {
    ms_strbuild_append_text(out, "Float does not convert to Int implicitly; truncate_to_int() returns Int?, so unwrap it, e.g. value.truncate_to_int() or 0");
  } else if (to_text) {
    ms_check_appendf(body->program, out, "%T does not convert to String implicitly; interpolate it into text, e.g. f\"{value}\"", actual);
  }
  return to_float || to_int || to_text;
}

static bool wrapping_hint(const Body *body, MsStrBuild *out, MsTy actual, MsTy expected) {
  if (is_builtin(body, actual, MS_BUILTIN_String) && is_builtin(body, expected, MS_BUILTIN_Error)) {
    ms_strbuild_append_text(out, "String does not convert to Error implicitly; make the error with Error(\"message\"), e.g. error(Error(\"message\"))");
    return true;
  }
  if (is_result_ty(body, expected) && first_arg(body, expected) == actual) {
    ms_strbuild_append_text(out, "wrap the value in ok(...) to return it as a success, e.g. return ok(value); when another argument is a Result call, unwrap that call with ? instead, e.g. expect_equal(f()?, value)?");
    return true;
  }
  return false;
}

static bool promise_wait_fits(const Body *body, MsTy actual, MsTy expected) {
  return is_builtin(body, actual, MS_BUILTIN_Promise) && ms_ty_arg_count(&body->program->types, actual) == 1 &&
         is_builtin(body, expected, MS_BUILTIN_Result) && ms_ty_arg_count(&body->program->types, expected) == 2 &&
         first_arg(body, actual) == first_arg(body, expected);
}

static bool promise_use_hint(const Body *body, MsStrBuild *out, MsTy actual, MsTy expected) {
  if (promise_wait_fits(body, actual, expected)) {
    ms_strbuild_append_text(out, "a call that waits returns a Promise; call wait() on it to get the result");
    return true;
  }
  if (!is_builtin(body, actual, MS_BUILTIN_Promise) || ms_ty_arg_count(&body->program->types, actual) != 1 ||
      is_builtin(body, expected, MS_BUILTIN_Promise)) {
    return false;
  }
  ms_check_appendf(body->program, out,
                   "a call that waits returns a Promise; wait() gives its result, %T!, so call wait() and unwrap it with a trailing '?' or '.get()' before using it as %T",
                   first_arg(body, actual), expected);
  return true;
}

static bool uncalled_function(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  return ms_ty_kind(types, actual) == MS_TY_FUNCTION && ms_ty_kind(types, expected) != MS_TY_FUNCTION &&
         ms_ty_param_count(types, actual) == 0 && ms_ty_result(types, actual) == expected;
}

static bool uncalled_function_hint(const Body *body, MsStrBuild *out, MsTy actual, MsTy expected) {
  if (!uncalled_function(body, actual, expected)) {
    return false;
  }
  ms_check_appendf(body->program, out, "this is a method, not a property; call it with parentheses to get its %T result, as in `xs.length()`",
                   expected);
  return true;
}

/* The hint for an expected interface that the value does not satisfy. */
static void interface_hint(Body *body, MsStrBuild *out, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  ms_strbuild_append_text(out, "; ");
  if (has_generic_operation(body, expected)) {
    ms_check_appendf(body->program, out,
                     "%T declares an operation with type parameters of its own, so it bounds a type parameter (`fn f[T %T](x T)`) but cannot type a value",
                     expected, expected);
    return;
  }
  const MsDef *def = body_def(body, actual);
  const bool source = def != NULL && def->symbol != 0 && body->program->symbols.ptr[def->symbol].native == MS_NATIVE_SOURCE &&
                      (ms_ty_kind(types, actual) == MS_TY_TYPE || ms_ty_kind(types, actual) == MS_TY_ALTERNATIVE);
  if (source && !ms_check_implements(body->program, actual, expected)) {
    MsStrBuild gap = ms_strbuild_new();
    (void)ms_check_shape_gap(body->program, actual, expected, &gap);
    ms_check_appendf(body->program, out,
                     "%T does not satisfy %T by its own methods (%S); declare each operation as a method of %T with the interface's exact signature",
                     actual, expected, ms_strbuild_span(&gap), actual);
    ms_strbuild_free(&gap);
    return;
  }
  ms_check_appendf(body->program, out, "use a concrete value implementing %T", expected);
}

/* The text after the head of the message: the first hint that applies. */
static void append_hints(Body *body, MsStrBuild *out, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  MsStrBuild hint = ms_strbuild_new();
  if (is_result_ty(body, actual) && first_arg(body, actual) == expected) {
    ms_check_appendf(body->program, out, "; %s", RESULT_UNWRAP_HINT);
  }
  const bool found = optional_use_hint(body, &hint, actual, expected) || number_conversion_hint(body, &hint, actual, expected) ||
                     wrapping_hint(body, &hint, actual, expected) || promise_use_hint(body, &hint, actual, expected) ||
                     uncalled_function_hint(body, &hint, actual, expected);
  if (found) {
    ms_strbuild_append_text(out, "; ");
    ms_strbuild_append(out, ms_strbuild_span(&hint));
  } else if (ms_ty_kind(types, expected) == MS_TY_CONTRACT && !ms_ty_is_invalid(types, actual)) {
    interface_hint(body, out, actual, expected);
  }
  ms_strbuild_free(&hint);
}

/* ---- fixes ---- */

/* A written expression a `.method()` suffix or a `()` call binds to as a whole. */
bool body_expr_is_atomic(const MsExpr *expr) {
  return expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER || expr->kind == MS_E_CALL ||
         expr->kind == MS_E_INDEX || expr->kind == MS_E_APPLY || expr->kind == MS_E_LIST || expr->kind == MS_E_MAP;
}

static bool all_digits(MsSpan text) {
  for (size_t index = 0; index < text.len; index++) {
    if (text.ptr[index] < '0' || text.ptr[index] > '9') {
      return false;
    }
  }
  return text.len != 0;
}

/* Replaces the written expression with `prefix text suffix`, parenthesised when the suffix is a method call. */
static bool rewrite(Body *body, MsSpan source, const MsExpr *expr, const char *prefix, const char *suffix, bool method) {
  const MsPos start = ms_expr_start(expr);
  MsSpan text = {0};
  if (expr->end.offset <= start.offset || !ms_span_slice(source, start.offset, expr->end.offset, &text)) {
    return false;
  }
  MsStrBuild out = ms_strbuild_new();
  const bool parens = method && !body_expr_is_atomic(expr);
  ms_check_appendf(body->program, &out, "%s%s%S%s%s", prefix, parens ? "(" : "", text, parens ? ")" : "", suffix);
  ms_check_attach_fix(body->program, start, expr->end, ms_strbuild_finish(&out));
  return true;
}

static bool interpolation_fix(Body *body, const MsExpr *expr) {
  const MsPos start = ms_expr_start(expr);
  MsSpan text = {0};
  if (expr->end.offset <= start.offset || !ms_span_slice(body->source, start.offset, expr->end.offset, &text)) {
    return false;
  }
  if (expr->kind == MS_E_NUMBER && all_digits(text)) {
    return rewrite(body, body->source, expr, "\"", "\"", false);
  }
  for (size_t index = 0; index < text.len; index++) {
    const uint8_t byte = text.ptr[index];
    if (byte == '"' || byte == '{' || byte == '}' || byte == '\n') {
      return false;
    }
  }
  return rewrite(body, body->source, expr, "f\"{", "}\"", false);
}

static void attach_to_float_fix(Body *body, MsSpan source, const MsExpr *expr, bool fallback_number_to_float) {
  MsSpan text = {0};
  const MsPos start = ms_expr_start(expr);
  if (expr->kind == MS_E_NUMBER) {
    if (ms_span_slice(source, start.offset, expr->end.offset, &text) && all_digits(text)) {
      (void)rewrite(body, source, expr, "", ".0", false);
      return;
    }
    if (!fallback_number_to_float) {
      return;
    }
  }
  (void)rewrite(body, source, expr, "", ".to_float()", true);
}

static void attach_fix(Body *body, const MsExpr *expr, MsTy actual, MsTy expected) {
  if (promise_wait_fits(body, actual, expected)) {
    (void)rewrite(body, body->source, expr, "", ".wait()", true);
  } else if (uncalled_function(body, actual, expected)) {
    if (body_expr_is_atomic(expr)) {
      (void)rewrite(body, body->source, expr, "", "()", false);
    }
  } else if (is_builtin(body, actual, MS_BUILTIN_Int) && is_builtin(body, expected, MS_BUILTIN_Float)) {
    attach_to_float_fix(body, body->source, expr, true);
  } else if ((is_builtin(body, actual, MS_BUILTIN_Int) || is_builtin(body, actual, MS_BUILTIN_Float) ||
              is_builtin(body, actual, MS_BUILTIN_Bool)) &&
             is_builtin(body, expected, MS_BUILTIN_String)) {
    (void)interpolation_fix(body, expr);
  } else if (is_builtin(body, actual, MS_BUILTIN_String) && is_builtin(body, expected, MS_BUILTIN_Error)) {
    (void)rewrite(body, body->source, expr, "Error(", ")", false);
  }
}

/* ---- reporting ---- */

/* Whether `actual` is the type of a bare `null`: a nullable of its own unbound payload. */
static bool is_none(const Body *body, MsTy actual) {
  const MsTyTable *types = &body->program->types;
  if (!is_optional(body, actual) || ms_ty_kind(types, ms_ty_args(types, actual)[0]) != MS_TY_VARIABLE ||
      !ms_ty_row(types, actual)->open || ms_ty_row(types, actual)->def == 0) {
    return false;
  }
  /* the nullable's own variable: a variable of an enclosing generic (`T?` inside `fn f[T]`) names a type */
  const MsDef *def = ms_defs_get(&body->program->defs, ms_ty_row(types, actual)->def);
  return def->variables.len == 1 && def->variables.ptr[0] == ms_ty_args(types, actual)[0];
}

bool body_is_none_type(const Body *body, MsTy ty) {
  return is_none(body, ty);
}

void body_report_uninferred_none(Body *body, MsPos pos) {
  if (body->quiet) {
    return;
  }
  ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                   "cannot infer the type of null; give it a target, e.g. `x Int? := null`, or pass a value");
}

/* The first pair of distinct nominal types with one name inside `left` and `right`, found by walking matching arguments. */
static bool same_named_pair(const MsTyTable *types, MsTy left, MsTy right, MsTy *first, MsTy *second) {
  if (left == right) {
    return false;
  }
  const MsTyRow *a = ms_ty_row(types, left);
  const MsTyRow *b = ms_ty_row(types, right);
  if (a->name == b->name && a->def != 0 && b->def != 0 && a->def != b->def) {
    *first = left;
    *second = right;
    return true;
  }
  if (a->arg_count != b->arg_count) {
    return false;
  }
  for (uint32_t at = 0; at < a->arg_count; at++) {
    if (same_named_pair(types, ms_ty_args(types, left)[at], ms_ty_args(types, right)[at], first, second)) {
      return true;
    }
  }
  return false;
}

static void append_declared_in(const Body *body, MsStrBuild *out, MsTy ty) {
  const MsCheckProgram *program = body->program;
  const MsDef *def = ms_defs_get(&program->defs, ms_ty_row(&program->types, ty)->def);
  const MsSymbol *symbol = &program->symbols.ptr[def->symbol];
  ms_check_appendf(program, out, "declared in %N", program->modules.ptr[symbol->module].file);
}

/* Two types that print alike are told apart: by where each nominal one is declared, else by the detail the short
 * form leaves out. Without this the message reads "expected T, found T" and nothing says what differs. */
static void append_same_print_detail(const Body *body, MsStrBuild *out, MsTy actual, MsTy expected) {
  MsStrBuild left = ms_strbuild_new();
  MsStrBuild right = ms_strbuild_new();
  show(body, &left, expected);
  show(body, &right, actual);
  const bool same = ms_span_equal(ms_strbuild_span(&left), ms_strbuild_span(&right));
  ms_strbuild_free(&left);
  ms_strbuild_free(&right);
  if (!same) {
    return;
  }
  MsTy first = MS_TY_NONE;
  MsTy second = MS_TY_NONE;
  if (!same_named_pair(&body->program->types, expected, actual, &first, &second)) {
    ms_strbuild_append_text(out, "; the two print alike but differ in a detail the short form leaves out, such as a borrow or an argument mode");
    return;
  }
  ms_check_appendf(body->program, out, "; these are two different types both named %N: the expected one is ",
                   ms_ty_row(&body->program->types, first)->name);
  append_declared_in(body, out, first);
  ms_strbuild_append_text(out, ", the found one is ");
  append_declared_in(body, out, second);
}

static void report_mismatch(Body *body, const MsExpr *expr, MsTy actual, MsTy expected, MsSpan context) {
  if (is_none(body, actual) && ms_ty_kind(&body->program->types, expected) == MS_TY_CONTRACT) {
    body_report_uninferred_none(body, expr->pos); /* an interface is no target for none */
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  if (is_none(body, actual)) {
    ms_check_appendf(body->program, &text, "expected %T, found null", expected);
  } else {
    ms_check_appendf(body->program, &text, "expected %T, found %T", expected, actual);
  }
  if (context.len != 0) {
    ms_check_appendf(body->program, &text, " (in %S)", context);
  }
  if (is_none(body, actual)) {
    ms_check_appendf(body->program, &text,
                     "; null is absent, so it fits only a nullable position: declare the target %T? or give a value",
                     expected);
  } else {
    append_same_print_detail(body, &text, actual, expected);
    append_hints(body, &text, actual, expected);
  }
  ms_check_report(body->program, body->module, expr->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
  if (!is_none(body, actual)) {
    attach_fix(body, expr, actual, expected);
  }
}

void body_check_assignable(Body *body, const MsExpr *expr, MsTy actual, MsTy expected, MsSpan context) {
  if (body->quiet || expected == MS_TY_NONE || actual == MS_TY_NONE || assignable(body, actual, expected)) {
    return;
  }
  report_mismatch(body, expr, actual, expected, context);
}

MsTy body_expect(Body *body, const MsExpr *expr, MsTy expected, MsSpan context) {
  const MsTy actual = body_expr(body, expr, expected);
  /* A function literal is read against its context; only a closed function type with its own result disagrees here. */
  const MsTyTable *types = &body->program->types;
  const bool closed = expr->kind == MS_E_LAMBDA && expected != MS_TY_NONE && actual != MS_TY_NONE &&
                      ms_ty_kind(types, expected) == MS_TY_FUNCTION && ms_ty_kind(types, actual) == MS_TY_FUNCTION &&
                      ms_ty_param_count(types, expected) == ms_ty_param_count(types, actual) &&
                      !ms_ty_has_variable(types, expected) && !ms_ty_has_variable(types, actual) &&
                      expr->u.lambda.result != NULL;
  if (expr->kind != MS_E_LAMBDA || closed) {
    body_check_assignable(body, expr, actual, expected, context);
  }
  return actual;
}

void body_report_empty_literal(Body *body, const MsExpr *expr) {
  for (size_t at = 0; at < body->program->diagnostics.len; at++) {
    if (body->program->diagnostics.ptr[at].phase == MS_CHECK_RESOLUTION &&
        body->program->diagnostics.ptr[at].module == body->module) {
      return; /* an annotation that did not resolve is why nothing fixes the type */
    }
  }
  ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE, "%s",
                   expr->kind == MS_E_LIST
                       ? "cannot infer list element type; add an annotation, e.g. xs List[Int] := []"
                       : "cannot infer map key and value types; add an annotation, e.g. m Map[String, Int] := {}");
}

/* ---- implicit conversions ---- */

/* C's `void*` rule: a pointer to `Void` is assigned to a pointer to any type, and a pointer to any type stands for
 * `void*` as an argument of a C call. A read-only pointer never becomes mutable. */
static bool body_void_pointer_assignable(const Body *body, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  if (!externs_is_raw_ptr(types, actual) || !externs_is_raw_ptr(types, expected) ||
      (ms_ty_is(types, actual, MS_BUILTIN_ConstPtr) && ms_ty_is(types, expected, MS_BUILTIN_Ptr))) {
    return false;
  }
  const MsTy from = ms_ty_args(types, actual)[0];
  const MsTy to = ms_ty_args(types, expected)[0];
  return ms_ty_is(types, from, MS_BUILTIN_Void) || (body->c_call_arg && ms_ty_is(types, to, MS_BUILTIN_Void));
}

/* Whether `actual` is `expected` except that it reads parameters `expected` may change, take or hold: a plain
 * parameter stands where a `var`, `move` or `hold` one is expected, never the other way round. */
static bool body_reads_where_var_expected(const MsTyTable *types, MsTy actual, MsTy expected) {
  if (ms_ty_kind(types, actual) != MS_TY_FUNCTION || ms_ty_kind(types, expected) != MS_TY_FUNCTION ||
      ms_ty_param_count(types, actual) != ms_ty_param_count(types, expected) ||
      ms_ty_result(types, actual) != ms_ty_result(types, expected) ||
      ms_ty_result_ref(types, actual) != ms_ty_result_ref(types, expected)) {
    return false;
  }
  const MsTyParam *a = ms_ty_params(types, actual);
  const MsTyParam *e = ms_ty_params(types, expected);
  const uint8_t vm = MS_PARAM_VAR | MS_PARAM_MOVE;
  const uint8_t modes = vm | MS_PARAM_HOLD;
  bool differs = false;
  for (size_t index = 0; index < ms_ty_param_count(types, actual); index++) {
    const bool borrows = (a[index].flags & vm) == (e[index].flags & vm) || (a[index].flags & vm) == 0;
    const bool holds_ok = (a[index].flags & MS_PARAM_HOLD) == 0 || (e[index].flags & MS_PARAM_HOLD) != 0;
    if (a[index].ty != e[index].ty || !borrows || !holds_ok) {
      return false;
    }
    differs = differs || (a[index].flags & modes) != (e[index].flags & modes);
  }
  return differs;
}

static void record_conversion(Body *body, const MsExpr *expr, MsConversionKind kind, MsTy from, MsTy to) {
  const MsConversion conversion = {expr->id, kind, from, to};
  ms_facts_add_conversion(body->facts, &conversion);
}

void body_convert(Body *body, const MsExpr *expr, MsTy actual, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  if (actual == MS_TY_NONE || expected == MS_TY_NONE || actual == expected || ms_ty_is_invalid(types, actual) ||
      ms_ty_is_invalid(types, expected) || ms_ty_is(types, actual, MS_BUILTIN_Never)) {
    return;
  }
  if (is_optional(body, expected)) {
    const MsTy payload = ms_ty_args(types, expected)[0];
    if (payload == actual || interface_assignable(body, actual, payload) ||
        body_void_pointer_assignable(body, actual, payload)) { /* an implementor wraps as its interface first */
      record_conversion(body, expr, MS_CONV_OPTIONAL_WRAP, actual, expected);
    }
    return;
  }
  if (interface_assignable(body, actual, expected)) {
    record_conversion(body, expr, MS_CONV_INTERFACE_VIEW, actual, expected);
  } else if (ms_ty_kind(types, actual) == MS_TY_FUNCTION && ms_ty_kind(types, expected) == MS_TY_FUNCTION &&
             ms_ty_shape(&body->program->types, actual) == ms_ty_shape(&body->program->types, expected)) {
    /* The same function type, but one side lets a call leave parameters out: a function value crosses them as optionals. */
    record_conversion(body, expr, MS_CONV_FUNCTION_VALUE, actual, expected);
  } else if (body_reads_where_var_expected(types, actual, expected)) {
    record_conversion(body, expr, MS_CONV_FUNCTION_VALUE, actual, expected);
  }
}

/* ---- binary operand mismatch ---- */

static bool is_simple(const Body *body, MsTy ty) {
  const MsBuiltin builtin = ms_ty_builtin(&body->program->types, ty);
  return ms_builtin_is_int(builtin) || ms_builtin_is_float(builtin) || builtin == MS_BUILTIN_BigInt ||
         builtin == MS_BUILTIN_Decimal || builtin == MS_BUILTIN_Bool || builtin == MS_BUILTIN_String;
}

static bool odd_beside_simple(const Body *body, MsTy odd, MsTy other) {
  return is_simple(body, other) &&
         (is_optional(body, odd) || is_result_ty(body, odd) || ms_ty_kind(&body->program->types, odd) == MS_TY_FUNCTION);
}

static bool operands_differ(const Body *body, MsBinaryOp op, MsTy left, MsTy right) {
  if (left == right) {
    return false;
  }
  if (is_simple(body, left) && is_simple(body, right)) {
    return true;
  }
  const bool equality = op == MS_B_EQ || op == MS_B_NE;
  const MsTyTable *types = &body->program->types;
  if (equality && is_optional(body, left) && ms_ty_args(types, left)[0] == right) {
    return false;
  }
  if (equality && is_optional(body, right) && ms_ty_args(types, right)[0] == left) {
    return false;
  }
  return odd_beside_simple(body, left, right) || odd_beside_simple(body, right, left);
}

static bool result_unwrap_hint(const Body *body, MsStrBuild *text, MsTy actual, MsTy other) {
  if (!is_result_ty(body, actual) || ms_ty_args(&body->program->types, actual)[0] != other) {
    return false;
  }
  ms_strbuild_append_text(text, RESULT_UNWRAP_HINT);
  return true;
}

static bool int_float_mix(const Body *body, MsTy a, MsTy b) {
  return (is_builtin(body, a, MS_BUILTIN_Int) && is_builtin(body, b, MS_BUILTIN_Float)) ||
         (is_builtin(body, a, MS_BUILTIN_Float) && is_builtin(body, b, MS_BUILTIN_Int));
}

static bool text_times_int(const Body *body, MsTy a, MsTy b) {
  return (is_builtin(body, a, MS_BUILTIN_String) && is_builtin(body, b, MS_BUILTIN_Int)) ||
         (is_builtin(body, a, MS_BUILTIN_Int) && is_builtin(body, b, MS_BUILTIN_String));
}

static void append_operand_hint(const Body *body, MsStrBuild *text, MsBinaryOp op, MsTy a, MsTy b) {
  if (uncalled_function(body, a, b) || uncalled_function(body, b, a)) {
    ms_strbuild_append_text(
        text, "this is a method, not a property; call it with parentheses, as in `xs.length()`");
  } else if (optional_use_hint(body, text, a, b) || optional_use_hint(body, text, b, a) ||
             result_unwrap_hint(body, text, a, b) || result_unwrap_hint(body, text, b, a)) {
    return;
  } else if (int_float_mix(body, a, b)) {
    ms_strbuild_append_text(
        text, "convert the Int with value.to_float(), or the Float with value.truncate_to_int() (returns Int?)");
  } else if (op == MS_B_MUL && text_times_int(body, a, b)) {
    ms_strbuild_append_text(text, "to repeat text write text.repeat(count), which returns a String");
  } else {
    ms_strbuild_append_text(text, "convert one side so both have one type (e.g. interpolate into text with "
                                  "f\"{value}\", or convert between Int and Float)");
  }
}

static void attach_parens(Body *body, MsSpan source, const MsExpr *expr) {
  const MsPos start = ms_expr_start(expr);
  if (expr->end.offset > start.offset && expr->end.offset <= source.len && body_expr_is_atomic(expr)) {
    (void)rewrite(body, source, expr, "", "()", false);
  }
}

static bool is_compound(const Body *body, const MsExpr *expr) {
  const MsSpan source = body->program->modules.ptr[body->module].source;
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  const bool one = op == MS_B_ADD || op == MS_B_SUB || op == MS_B_MUL || op == MS_B_DIV || op == MS_B_REM ||
                   op == MS_B_BITAND || op == MS_B_BITOR || op == MS_B_BITXOR;
  const size_t at = expr->pos.offset + (one ? 1 : 2);
  return at < source.len && source.ptr[at] == '=';
}

static void attach_operand_fix(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsSpan source = body->program->modules.ptr[body->module].source;
  if (uncalled_function(body, left, right)) {
    attach_parens(body, source, expr->u.bin.left);
  } else if (uncalled_function(body, right, left)) {
    attach_parens(body, source, expr->u.bin.right);
  } else if (is_builtin(body, left, MS_BUILTIN_Int) && is_builtin(body, right, MS_BUILTIN_Float)) {
    if (!is_compound(body, expr)) {
      attach_to_float_fix(body, source, expr->u.bin.left, false);
    }
  } else if (is_builtin(body, left, MS_BUILTIN_Float) && is_builtin(body, right, MS_BUILTIN_Int)) {
    attach_to_float_fix(body, source, expr->u.bin.right, false);
  }
}

bool body_report_operand_mismatch(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  if (!operands_differ(body, op, left, right)) {
    return false;
  }
  if (body->quiet) {
    return true;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text,
                   "operator operands require the same independently known type, found %T %s %T; ",
                   left, ms_binary_str(op), right);
  append_operand_hint(body, &text, op, left, right);
  ms_check_report(body->program, body->module, expr->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
  attach_operand_fix(body, expr, left, right);
  return true;
}
