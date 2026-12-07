/* The `?` operator: its operand must be a Result or a nullable the enclosing function can return from. */
#include "body.h"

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
  const MsTyTable *types = &body->program->types;
  if (!body_reports(body) || body->quiet || operand == MS_TY_NONE) {
    return;
  }
  const bool optional = ms_ty_is(types, operand, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, operand) == 1;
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
    const bool returns_optional = ms_ty_is(types, enclosing, MS_BUILTIN_Nullable);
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
  const bool returns_optional = ms_ty_is(types, result, MS_BUILTIN_Nullable);
  const bool returns_void = ms_ty_is(types, result, MS_BUILTIN_Void);
  for (size_t i = start; i < body->pending_tries.len; i++) {
    const MsPendingTry entry = body->pending_tries.ptr[i];
    const bool optional = !entry.is_for_stream && ms_ty_is(types, entry.operand, MS_BUILTIN_Nullable) &&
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
  if (try_op) {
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
