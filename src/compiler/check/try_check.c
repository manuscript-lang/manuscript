/* The `?` operator: its operand must be a Result or an Optional the enclosing function can return from. */
#include "body.h"

static void report(Body *body, MsPos pos, MsStrBuild *text) {
  ms_check_report(body->program, body->module, pos, MS_CHECK_TYPE, ms_strbuild_finish(text));
}

static void show(const Body *body, MsStrBuild *out, MsTy ty) {
  ms_ty_show(out, body->program->names, &body->program->types, ty);
}

static void check_result_enclosing(Body *body, MsPos pos, MsTy operand, MsTy enclosing, bool is_for_stream,
                                   bool in_lambda) {
  const MsTyTable *types = &body->program->types;
  const bool returns_result = ms_ty_is(types, enclosing, MS_BUILTIN_Result) && ms_ty_arg_count(types, enclosing) == 2;
  if (!returns_result) {
    MsStrBuild text = ms_strbuild_new();
    if (is_for_stream && in_lambda) {
      ms_strbuild_append_text(&text, "iterating a ReadStream inside a lambda propagates errors from the lambda, whose "
                                     "result is ");
      show(body, &text, enclosing);
      ms_strbuild_append_text(&text, "; write the lambda's result as a Result, or call '.next()' in a loop to handle "
                                     "errors");
    } else if (is_for_stream) {
      ms_strbuild_append_text(&text, "iterating a ReadStream propagates read errors, so the enclosing function must "
                                     "return Result[T, E]; declare this function to return Result[T, E], or call "
                                     "'.next()' in a loop to handle errors");
    } else if (in_lambda) {
      ms_strbuild_append_text(&text, "'?' inside a lambda returns from the lambda, whose result is ");
      show(body, &text, enclosing);
      ms_strbuild_append_text(&text, "; write the lambda's result as a Result, as in `fn(x T) Result[U, E] => ...`, or "
                                     "handle the failure with 'if value := x', 'match' or a loop");
    } else {
      ms_strbuild_append_text(&text, "'?' requires an enclosing Result; declare this function to return Result[T, E], "
                                     "or use 'if value := x', '.get_or(default)', or '.get()'");
    }
    report(body, pos, &text);
    return;
  }
  const MsTy returned = ms_ty_args(types, enclosing)[1];
  const MsTy failed = ms_ty_args(types, operand)[1];
  if (returned == failed || ms_ty_is_invalid(types, returned) || (in_lambda && ms_ty_is_invalid(types, failed))) {
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  if (is_for_stream) {
    ms_strbuild_append_text(&text, "iterating a ReadStream requires the same error type; this function returns ");
    show(body, &text, enclosing);
    ms_strbuild_append_text(&text, " but the stream fails with ");
    show(body, &text, failed);
    ms_strbuild_append_text(&text, ", so change the return error type or call '.next()' in a loop and translate the "
                                   "error with map_error");
  } else {
    ms_strbuild_append_text(&text, "'?' requires the same error type; this function returns ");
    show(body, &text, enclosing);
    ms_strbuild_append_text(&text, " but the operand fails with ");
    show(body, &text, failed);
    ms_strbuild_append_text(&text, ", so change the return error type or translate the error with map_error");
  }
  report(body, pos, &text);
}

/* `?` on an Optional in a function that returns neither an Optional nor Void; a Result function converts the absence. */
static void report_optional_try(Body *body, MsPos pos, MsTy result) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, ms_ty_is(&body->program->types, result, MS_BUILTIN_Result)
                                     ? "'?' on an Optional leaves the function when the value is absent, but this function returns a "
                                       "Result; turn the absence into an error with 'ok_or(x, Error(\"...\"))?', or use 'if x != null'"
                                     : "'?' on an Optional leaves the function when the value is absent, so the function must return an "
                                       "Optional or Void; declare it to return T?, or use 'if x != null', or 'x or default'");
  report(body, pos, &text);
}

void body_check_try(Body *body, const MsExpr *expr, MsTy operand) {
  const MsTyTable *types = &body->program->types;
  if (!body_reports(body) || body->quiet || operand == MS_TY_NONE) {
    return;
  }
  const bool optional = ms_ty_is(types, operand, MS_BUILTIN_Optional) && ms_ty_arg_count(types, operand) == 1;
  const bool result = ms_ty_is(types, operand, MS_BUILTIN_Result) && ms_ty_arg_count(types, operand) == 2;
  const MsTy enclosing = body->result;
  if (!optional && !result) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "'?' requires a Result or an Optional, found ");
    show(body, &text, operand);
    ms_strbuild_append_text(&text, "; apply '?' to a value of type Result[T, E] or T?");
    report(body, expr->pos, &text);
    return;
  }
  if (enclosing == MS_TY_NONE) {
    ms_pending_try_list_push(&body->pending_tries, (MsPendingTry){expr->pos, operand, false});
    return;
  }
  if (optional) {
    const bool returns_optional = ms_ty_is(types, enclosing, MS_BUILTIN_Optional);
    if (!returns_optional && !ms_ty_is(types, enclosing, MS_BUILTIN_Void)) {
      report_optional_try(body, expr->pos, enclosing);
    }
    return;
  }
  check_result_enclosing(body, expr->pos, operand, enclosing, false, false);
}

void body_check_for_stream(Body *body, MsPos pos, MsTy next_result) {
  if (!body_reports(body) || body->quiet || next_result == MS_TY_NONE) {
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
  const MsTyTable *types = &body->program->types;
  if (result == MS_TY_NONE || start >= body->pending_tries.len) {
    return;
  }
  const bool returns_optional = ms_ty_is(types, result, MS_BUILTIN_Optional);
  const bool returns_void = ms_ty_is(types, result, MS_BUILTIN_Void);
  for (size_t i = start; i < body->pending_tries.len; i++) {
    const MsPendingTry entry = body->pending_tries.ptr[i];
    const bool optional = !entry.is_for_stream && ms_ty_is(types, entry.operand, MS_BUILTIN_Optional) &&
                          ms_ty_arg_count(types, entry.operand) == 1;
    if (optional) {
      if (returns_optional || returns_void) {
        continue;
      }
      report_optional_try(body, entry.pos, result);
      continue;
    }
    check_result_enclosing(body, entry.pos, entry.operand, result, entry.is_for_stream, true);
  }
}

/* An expression statement discards its value: a `?` must leave Void, and a Result must not be dropped silently. */
void body_check_call_statement(Body *body, const MsStmt *stmt, MsTy value) {
  const MsTyTable *types = &body->program->types;
  if (!body_reports(body) || body->quiet || value == MS_TY_NONE || stmt == body->bench_last ||
      ms_ty_is_invalid(types, value)) {
    return;
  }
  const MsExpr *expr = stmt->u.expr;
  const bool try_op = expr->kind == MS_E_UNARY && expr->op == MS_U_TRY;
  MsStrBuild text = ms_strbuild_new();
  if (try_op) {
    if (ms_ty_is(types, value, MS_BUILTIN_Void)) {
      ms_strbuild_free(&text);
      return;
    }
    ms_strbuild_append_text(&text, "a standalone '?' requires a Void success value, found ");
    show(body, &text, value);
    ms_strbuild_append_text(&text, "; use 'name := call()?' to keep the value or 'return call()?' to return it");
    report(body, expr->pos, &text);
    return;
  }
  if (!ms_ty_is(types, value, MS_BUILTIN_Result) || ms_ty_is_invalid(types, ms_ty_args(types, value)[0]) ||
      ms_ty_is_invalid(types, ms_ty_args(types, value)[1])) {
    ms_strbuild_free(&text);
    return;
  }
  ms_strbuild_append_text(&text, "this statement discards ");
  show(body, &text, value);
  ms_strbuild_append_text(&text, ", so a failure would be lost; write a trailing '?' to propagate it, 'if value := x' "
                                 "or 'match' to handle it, or 'void ...' to drop it on purpose");
  ms_check_report(body->program, body->module, stmt->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}
