/* compiler/check/exprs_simd.c: the operators of `Simd[T, N]`. `a + b`, `a < b`, `-a` and `not m` are the methods `add`,
 * `less_lanes`, `negate` and `bit_not`: the lanes an operator accepts are the lanes that method's type set accepts, found
 * by looking the method up, so there is one rule. A comparison gives the `Simd[Bool, N]` mask. */
#include "compiler/check/body.h"
#include "compiler/check/hooks.h"
#include "compiler/syntax/ast.h"

const char *ms_simd_binary_method(MsBinaryOp op) {
  switch (op) {
  case MS_B_ADD: return "add";
  case MS_B_SUB: return "subtract";
  case MS_B_MUL: return "multiply";
  case MS_B_DIV: return "divide";
  case MS_B_BITAND: return "bit_and";
  case MS_B_BITOR: return "bit_or";
  case MS_B_BITXOR: return "bit_xor";
  case MS_B_EQ: return "equal_lanes";
  case MS_B_NE: return "not_equal_lanes";
  case MS_B_LT: return "less_lanes";
  case MS_B_LE: return "less_equal_lanes";
  case MS_B_GT: return "greater_lanes";
  case MS_B_GE: return "greater_equal_lanes";
  default: return NULL;
  }
}

const char *ms_simd_unary_method(MsUnaryOp op) {
  switch (op) {
  case MS_U_NEG: return "negate";
  case MS_U_NOT:
  case MS_U_BITNOT: return "bit_not";
  default: return NULL;
  }
}

static bool lanes_allow(Body *body, MsTy vec, const char *method) {
  MsMethodMatchList found = {0};
  ms_check_find_method(body->program, vec, ms_names_intern(body->program->names, ms_span_of_text(method)), &found);
  const bool ok = found.len != 0;
  ms_method_match_list_free(&found);
  return ok;
}

/* An operator the lanes do not allow. Lanes that are an open type parameter are fixed by bounding it, as the method asks. */
static void report_missing(Body *body, const MsExpr *expr, const char *spelled, const char *method, MsTy vec) {
  const MsTyTable *types = &body->program->types;
  const bool open = ms_ty_kind(types, ms_ty_args(types, vec)[0]) == MS_TY_VARIABLE;
  ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                   open ? "`%s` is the vector method `%s`, and the lane type of %T is not bounded to the types `%s` takes; bound the type parameter with the type set `ms search Simd.%s` shows, imported from \"@std/intrinsics.ms\", as in `fn f[T SimdNumber, N]`"
                        : "`%s` is the vector method `%s`, which %T does not have: see `ms search Simd.%s` for the lane types it takes",
                   spelled, method, vec, method, method);
}

static MsTy mask_of(Body *body, MsTy vec) {
  const MsTyTable *types = &body->program->types;
  const MsTy args[2] = {body_primitive(body, MS_BUILTIN_Bool), ms_ty_args(types, vec)[1]};
  const MsName name = ms_ty_row(types, vec)->name;
  return ms_ty_intern(&body->program->types, &(MsTyDesc){.name = name, .id = name, .kind = MS_TY_TYPE, .builtin = MS_BUILTIN_Simd, .args = args, .arg_count = 2});
}

MsTy body_simd_binary(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  const char *method = ms_simd_binary_method(op);
  const MsTyTable *types = &body->program->types;
  const MsTy vec = ms_ty_is(types, left, MS_BUILTIN_Simd) ? left : right;
  if (method == NULL) {
    const bool lanewise = op == MS_B_REM || op == MS_B_SHL || op == MS_B_SHR || op == MS_B_USHR;
    if (lanewise && !ms_ty_has_invalid(types, left) && !ms_ty_has_invalid(types, right) && !body->quiet) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE, "a vector has no `%s` operator; use its lane methods, `ms search Simd`", ms_binary_str(op));
    }
    return lanewise ? vec : MS_TY_NONE;
  }
  const MsTy result = op >= MS_B_EQ && op <= MS_B_GE ? mask_of(body, vec) : vec;
  if (left != right) {
    if (!ms_ty_has_invalid(types, left) && !ms_ty_has_invalid(types, right) && !body->quiet) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "a vector operator takes two vectors of one type, found %T and %T; fill a vector with `Simd[T, N](fill: x)` for a single value", left, right);
    }
  } else if (!lanes_allow(body, vec, method) && !body->quiet) {
    report_missing(body, expr, ms_binary_str(op), method, vec);
  }
  return result;
}

MsTy body_simd_unary(Body *body, const MsExpr *expr, MsTy value) {
  const MsUnaryOp op = (MsUnaryOp)expr->op;
  const char *method = ms_simd_unary_method(op);
  if (method == NULL) return MS_TY_NONE;
  const MsTyTable *types = &body->program->types;
  if (op == MS_U_NOT && ms_ty_builtin(types, ms_ty_args(types, value)[0]) != MS_BUILTIN_Bool) {
    if (!body->quiet) ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE, "not requires Bool lanes, found %T; flip the bits of integer lanes with `~`", value);
    return value;
  }
  if (!lanes_allow(body, value, method) && !body->quiet) report_missing(body, expr, "the unary operator", method, value);
  return value;
}
