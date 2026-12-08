/* compiler/check/exprs_ops.c: types of literals, text and the unary and binary operators. This file computes result types,
 * records the operand conversions the lowering needs, and reports an operand whose type has no such operator. */
#include "base/wide.h"
#include "compiler/check/body.h"
#include "compiler/check/call_internal.h"
#include "compiler/syntax/walk.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- classifying types ---- */

static bool is_sized_int(const Body *body, MsTy ty) {
  const MsBuiltin builtin = ms_ty_builtin(&body->program->types, ty);
  return ms_builtin_is_int(builtin) && builtin != MS_BUILTIN_Int;
}

static bool is_sized_float(const Body *body, MsTy ty) {
  const MsBuiltin builtin = ms_ty_builtin(&body->program->types, ty);
  return ms_builtin_is_float(builtin) && builtin != MS_BUILTIN_Float;
}

static bool is_numeric_builtin(MsBuiltin builtin) {
  return ms_builtin_is_int(builtin) || ms_builtin_is_float(builtin) || builtin == MS_BUILTIN_BigInt ||
         builtin == MS_BUILTIN_Decimal;
}

/* A number type, or a type variable bounded by a set whose every member is one. */
static bool is_numeric(const Body *body, MsTy ty) {
  MsTyTable *types = &body->program->types;
  if (ms_ty_kind(types, ty) == MS_TY_VARIABLE) {
    const MsTyVariable *record = ms_ty_variable(types, ty);
    for (size_t index = 0; record != NULL && index < record->bounds.len; index++) {
      const MsTy bound = record->bounds.ptr[index];
      bool all = ms_ty_is(types, bound, MS_BUILTIN_TypeSet) && ms_ty_arg_count(types, bound) != 0;
      for (size_t at = 0; all && at < ms_ty_arg_count(types, bound); at++) {
        all = is_numeric_builtin(ms_ty_builtin(types, ms_ty_args(types, bound)[at]));
      }
      if (all) {
        return true;
      }
    }
    return false;
  }
  return is_numeric_builtin(ms_ty_builtin(types, ty));
}

static bool is_invalid(const Body *body, MsTy ty) {
  return ty == MS_TY_NONE || ms_ty_is_invalid(&body->program->types, ty);
}

/* ---- operands and constant arithmetic ---- */

typedef __int128 Wide;

typedef struct Range {
  Wide low, high;
} Range;

/* Whether a type is known and is not Bool, so `not`/`and`/`or` cannot take it. */
static bool not_bool(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  return ty != MS_TY_NONE && !ms_ty_is_invalid(types, ty) && !ms_ty_is(types, ty, MS_BUILTIN_Bool) &&
         !ms_ty_is(types, ty, MS_BUILTIN_Never) && !ms_ty_has_variable(types, ty);
}

static void check_not(Body *body, const MsExpr *expr, MsTy operand) {
  if (body->quiet || !not_bool(body, operand)) {
    return;
  }
  ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                   "not requires Bool, found %T; compare explicitly, e.g. not (x == 0)", operand);
}

static void check_logical(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsTyTable *types = &body->program->types;
  const bool known = left != MS_TY_NONE && right != MS_TY_NONE && !ms_ty_is_invalid(types, left) &&
                     !ms_ty_is_invalid(types, right);
  if (body->quiet || !known || (!not_bool(body, left) && !not_bool(body, right))) {
    return;
  }
  MsExpr *base = NULL, *key = NULL;
  const bool indexed = expr->op == MS_B_OR && ms_expr_index(expr->u.bin.left, &base, &key);
  const char *advice = (indexed && ms_ty_is(types, ms_facts_type(body->facts, base->id), MS_BUILTIN_Map))
                           ? "; `m[key]` faults on a missing key: write `m.get_or(key, default)` for a fallback"
                           : (indexed && ms_ty_is(types, ms_facts_type(body->facts, base->id), MS_BUILTIN_List))
                                 ? "; `xs[i]` faults out of range: write `xs.get_or(i, default)` for a fallback"
                                 : (expr->op == MS_B_OR && ms_ty_is(types, left, MS_BUILTIN_Result))
                                       ? "; `or` gives a default only to a nullable: write `.get_or(default)` on a Result, or `?` to pass its error on"
                                       : "; compare explicitly, e.g. x != 0";
  ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                   "logical operands require Bool, found %T and %T%s", left, right, advice);
}

static bool int_range(const Body *body, MsTy ty, Range *out) {
  const MsBuiltin builtin = ms_ty_builtin(&body->program->types, ty);
  unsigned bits = 64;
  switch (builtin) {
    case MS_BUILTIN_Int: case MS_BUILTIN_Int64: case MS_BUILTIN_UInt64: bits = 64; break;
    case MS_BUILTIN_Int8: case MS_BUILTIN_UInt8: bits = 8; break;
    case MS_BUILTIN_Int16: case MS_BUILTIN_UInt16: bits = 16; break;
    case MS_BUILTIN_Int32: case MS_BUILTIN_UInt32: bits = 32; break;
    default: return false;
  }
  const bool unsigned_type = builtin == MS_BUILTIN_UInt8 || builtin == MS_BUILTIN_UInt16 ||
                             builtin == MS_BUILTIN_UInt32 || builtin == MS_BUILTIN_UInt64;
  out->low = unsigned_type ? 0 : -((Wide)1 << (bits - 1));
  out->high = unsigned_type ? ((Wide)1 << bits) - 1 : ((Wide)1 << (bits - 1)) - 1;
  return true;
}

/* The value of an integer literal: decimal, `0x` or `0b`, with `_` separators. */
static bool literal_value(MsSpan text, Wide *out) {
  unsigned base = 10;
  size_t at = 0;
  if (text.len > 2 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b')) {
    base = text.ptr[1] == 'x' ? 16 : 2;
    at = 2;
  }
  Wide value = 0;
  for (; at < text.len; at++) {
    const char c = (char)text.ptr[at];
    const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (c == '_') {
      continue;
    }
    if (digit < 0 || (unsigned)digit >= base || !ms_i128_mul(value, (Wide)base, &value) ||
        __builtin_add_overflow(value, (Wide)digit, &value)) {
      return false;
    }
  }
  *out = value;
  return true;
}

static bool fold_apply(MsBinaryOp op, Wide a, Wide b, Wide *out) {
  switch (op) {
    case MS_B_ADD: return !__builtin_add_overflow(a, b, out);
    case MS_B_SUB: return !__builtin_sub_overflow(a, b, out);
    case MS_B_MUL: return ms_i128_mul(a, b, out);
    case MS_B_DIV: return b != 0 && (*out = a / b, true);
    case MS_B_REM: return b != 0 && (*out = a % b, true);
    default: return false;
  }
}

/* The value of an integer expression built from literals and `+ - * / %`, or false when an operand is not
 * constant, a division is by zero, or an intermediate leaves `range`. */
static bool fold_wide(const Body *body, const MsExpr *expr, Range range, Wide *out) {
  Wide a = 0;
  Wide b = 0;
  if (expr->kind == MS_E_NUMBER) {
    return literal_value(ms_names_span(body->program->names, expr->u.sym), out) && *out >= range.low && *out <= range.high;
  }
  if (expr->kind == MS_E_UNARY && (expr->op == MS_U_NEG || expr->op == MS_U_PLUS)) {
    if (!fold_wide(body, expr->u.bin.left, range, &a)) {
      return false;
    }
    *out = expr->op == MS_U_NEG ? -a : a;
    return *out >= range.low && *out <= range.high;
  }
  if (expr->kind != MS_E_BINARY || expr->op < MS_B_ADD || !fold_wide(body, expr->u.bin.left, range, &a) ||
      !fold_wide(body, expr->u.bin.right, range, &b)) {
    return false;
  }
  return fold_apply((MsBinaryOp)expr->op, a, b, out) && *out >= range.low && *out <= range.high;
}

static void append_wide(MsStrBuild *out, Wide value) {
  char digits[48];
  size_t at = sizeof digits;
  const bool negative = value < 0;
  unsigned __int128 magnitude = negative ? -(unsigned __int128)value : (unsigned __int128)value;
  do {
    digits[--at] = (char)('0' + (int)(magnitude % 10));
    magnitude /= 10;
  } while (magnitude != 0);
  ms_strbuild_append_text(out, negative ? "-" : "");
  ms_strbuild_append(out, (MsSpan){(const uint8_t *)digits + at, sizeof digits - at});
}

/* An integer literal written where a sized integer type is expected must fit it: `out.append(256)` for a UInt8. */
static void check_literal_range(Body *body, const MsExpr *number, bool negated, MsTy ty) {
  Range range = {0};
  Wide value = 0;
  const MsSpan text = ms_names_span(body->program->names, number->u.sym);
  if (body->quiet || ms_ty_is(&body->program->types, ty, MS_BUILTIN_Int) || !int_range(body, ty, &range) ||
      !literal_value(text, &value)) {
    return;
  }
  const Wide signed_value = negated ? -value : value;
  if (signed_value >= range.low && signed_value <= range.high) {
    return;
  }
  MsStrBuild out = ms_strbuild_new();
  ms_check_appendf(body->program, &out, "literal %s%S is out of range for %T; use a value between ",
                   negated ? "-" : "", text, ty);
  append_wide(&out, range.low);
  ms_strbuild_append_text(&out, " and ");
  append_wide(&out, range.high);
  ms_check_report(body->program, body->module, number->pos, MS_CHECK_TYPE, ms_strbuild_finish(&out));
}

static void check_int64_literal(Body *body, const MsExpr *number, bool negated) {
  Wide value = 0;
  const MsSpan text = ms_names_span(body->program->names, number->u.sym);
  if (body->quiet || (literal_value(text, &value) && (value <= (Wide)INT64_MAX || (negated && value == (Wide)INT64_MAX + 1)))) {
    return;
  }
  ms_check_reportf(body->program, body->module, number->pos, MS_CHECK_TYPE,
                   "Int literal is outside signed 64-bit range; use a value between -9223372036854775808 and 9223372036854775807, or BigInt");
}

static void check_float_literal(Body *body, const MsExpr *number, MsTy ty) {
  const MsSpan text = ms_names_span(body->program->names, number->u.sym);
  char buffer[128];
  if (body->quiet || text.len == 0 || text.len >= sizeof buffer) {
    return;
  }
  memcpy(buffer, text.ptr, text.len);
  buffer[text.len] = '\0';
  const bool narrow = ty != MS_TY_NONE && ms_ty_is(&body->program->types, ty, MS_BUILTIN_Float32);
  if (narrow ? isfinite(strtof(buffer, NULL)) : isfinite(strtod(buffer, NULL))) {
    return;
  }
  ms_check_reportf(body->program, body->module, number->pos, MS_CHECK_TYPE, "%s",
                   narrow ? "Float literal is outside finite binary32 range; use a smaller magnitude (about 3.4e38 at most)"
                          : "Float literal is outside finite binary64 range; use a smaller magnitude (about 1.8e308 at most)");
}

void body_check_constant_index(Body *body, const MsExpr *expr, const MsExpr *list, const MsExpr *index) {
  Range range = {0};
  Wide value = 0;
  if (body->quiet || list->kind != MS_E_LIST || !int_range(body, body_primitive(body, MS_BUILTIN_Int), &range) ||
      !fold_wide(body, index, range, &value)) {
    return;
  }
  const Wide length = (Wide)list->u.list.len;
  if (value < length && value >= 0) {
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "index ");
  append_wide(&text, value);
  ms_strbuild_append_text(&text, " is outside this list literal of ");
  append_wide(&text, length);
  ms_strbuild_append_text(&text, " element(s) and always faults");
  ms_check_report(body->program, body->module, expr->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static void check_constant_arithmetic(Body *body, const MsExpr *expr, MsTy ty) {
  Range range = {0};
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  if (body->quiet || !int_range(body, ty, &range) || op < MS_B_ADD || op > MS_B_REM) {
    return;
  }
  Wide a = 0;
  Wide b = 0;
  Wide divisor = 1;
  if ((op == MS_B_DIV || op == MS_B_REM) && fold_wide(body, expr->u.bin.right, range, &divisor) && divisor == 0) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "division by zero always faults; guard the divisor or use a nonzero constant");
    return;
  }
  Wide value = 0;
  if (!fold_wide(body, expr->u.bin.left, range, &a) || !fold_wide(body, expr->u.bin.right, range, &b) ||
      !fold_apply(op, a, b, &value) || (value >= range.low && value <= range.high)) {
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  append_wide(&text, a);
  ms_check_appendf(body->program, &text, " %s ", ms_binary_str(op));
  append_wide(&text, b);
  ms_check_appendf(body->program, &text, " overflows %T and always faults; use a smaller value or a wider type such as BigInt", ty);
  ms_check_report(body->program, body->module, expr->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

/* ---- number literals ---- */

typedef enum NumberKind { NUMBER_INT, NUMBER_FLOAT, NUMBER_DECIMAL } NumberKind;

static NumberKind number_kind(MsSpan text) {
  if (text.len > 1 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b')) {
    return NUMBER_INT;
  }
  if (text.len > 0 && text.ptr[text.len - 1] == 'd') {
    return NUMBER_DECIMAL;
  }
  for (size_t index = 0; index < text.len; index++) {
    const uint8_t byte = text.ptr[index];
    if (byte == '.' || byte == 'e' || byte == 'E') {
      return NUMBER_FLOAT;
    }
  }
  return NUMBER_INT;
}

static MsSpan number_text(const Body *body, const MsExpr *expr) {
  return ms_names_span(body->program->names, expr->u.sym);
}

/* Whether `ty` is a type variable bounded by a set of number types that all admit an `integer` or fractional
 * literal: `T: Numeric` takes `0` (the set holds integers), a set of floats takes `0.5`. */
static bool numeric_variable(Body *body, MsTy ty, bool integer) {
  MsTyTable *types = &body->program->types;
  if (ty == MS_TY_NONE || ms_ty_kind(types, ty) != MS_TY_VARIABLE) {
    return false;
  }
  const MsTyVariable *record = ms_ty_variable(types, ty);
  for (size_t index = 0; record != NULL && index < record->bounds.len; index++) {
    const MsTy bound = record->bounds.ptr[index];
    if (!ms_ty_is(types, bound, MS_BUILTIN_TypeSet) || ms_ty_arg_count(types, bound) == 0) {
      continue;
    }
    bool admits = true;
    bool has_integer = false;
    for (size_t at = 0; at < ms_ty_arg_count(types, bound); at++) {
      const MsBuiltin member = ms_ty_builtin(types, ms_ty_args(types, bound)[at]);
      has_integer = has_integer || ms_builtin_is_int(member);
      admits = admits && (ms_builtin_is_int(member) || ms_builtin_is_float(member)) &&
               (integer || ms_builtin_is_float(member));
    }
    if (admits && (!integer || has_integer)) {
      return true;
    }
  }
  return false;
}

/* A decimal literal needs the canonical `Decimal` import; once one diagnostic names `Decimal`, later literals stay
 * quiet. */
static void report_missing_decimal(Body *body, const MsExpr *expr) {
  MsCheckProgram *program = body->program;
  if (body->quiet) {
    return;
  }
  for (size_t index = 0; index < program->diagnostics.len; index++) {
    const MsCheckDiag *diag = &program->diagnostics.ptr[index];
    const MsSpan message = ms_string_span(&diag->message);
    if (diag->module == body->module && (ms_span_starts_with_text(message, "Decimal literal requires") ||
                                         ms_span_starts_with_text(message, "unknown type Decimal") ||
                                         ms_span_starts_with_text(message, "unknown binding Decimal"))) {
      return;
    }
  }
  ms_check_report(program, body->module, expr->pos, MS_CHECK_RESOLUTION,
                  ms_string_from_span(ms_span_of_text("Decimal literal requires the canonical Decimal import; add: "
                                                      "import Decimal from \"@std/math/decimal.ms\"")));
  const MsPos start = {.offset = 0, .line = 1, .column = 1};
  ms_check_attach_fix(program, start, start,
                      ms_string_from_span(ms_span_of_text("import Decimal from \"@std/math/decimal.ms\"\n")));
}

/* The type of a number literal: a sized type from `expected` when the literal kind matches it. */
static MsTy number_type(Body *body, const MsExpr *expr, MsTy expected, bool negated) {
  const MsTyTable *types = &body->program->types;
  if (expected != MS_TY_NONE && ms_ty_is(types, expected, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, expected) == 1) {
    expected = ms_ty_args(types, expected)[0]; /* a literal takes the sized type an optional wraps */
  }
  const NumberKind kind = number_kind(number_text(body, expr));
  if (kind == NUMBER_DECIMAL) {
    const MsSymbol *decimal = body_find_symbol(body, ms_names_intern(body->program->names, ms_span_of_text("Decimal")));
    if (decimal != NULL && decimal->module >= body->program->user_modules) {
      return decimal->ty;
    }
    report_missing_decimal(body, expr);
    return body_std_type(body, "Decimal", NULL, 0);
  }
  if (kind == NUMBER_FLOAT) {
    check_float_literal(body, expr, is_sized_float(body, expected) ? expected : MS_TY_NONE);
    return is_sized_float(body, expected) || numeric_variable(body, expected, false) ? expected
                                                                                   : body_primitive(body, MS_BUILTIN_Float);
  }
  if (is_sized_int(body, expected)) {
    check_literal_range(body, expr, negated, expected);
    return expected;
  }
  if (!numeric_variable(body, expected, true)) {
    check_int64_literal(body, expr, negated);
    return body_primitive(body, MS_BUILTIN_Int);
  }
  return expected;
}

/* The decimal literals inside a constant's initializer, which the constants pass leaves unreported. */
void body_report_decimal_literals(Body *body, const MsExpr *expr) {
  if (expr == NULL) {
    return;
  }
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER:
    if (number_kind(number_text(body, expr)) == NUMBER_DECIMAL) {
      const MsSymbol *decimal = body_find_symbol(body, ms_names_intern(body->program->names, ms_span_of_text("Decimal")));
      if (decimal == NULL || decimal->module < body->program->user_modules) {
        report_missing_decimal(body, expr);
      }
    }
    return;
  case MS_E_LIST:
    for (uint32_t index = 0; index < expr->u.list.len; index++) {
      body_report_decimal_literals(body, expr->u.list.ptr[index]);
    }
    return;
  case MS_E_MAP:
    for (uint32_t index = 0; index < expr->u.map.len; index++) {
      body_report_decimal_literals(body, expr->u.map.ptr[index].key);
      body_report_decimal_literals(body, expr->u.map.ptr[index].value);
    }
    return;
  case MS_E_UNARY:
    body_report_decimal_literals(body, expr->u.bin.left);
    return;
  case MS_E_BINARY:
    body_report_decimal_literals(body, expr->u.bin.left);
    body_report_decimal_literals(body, expr->u.bin.right);
    return;
  default:
    return;
  }
}

/* ---- text ---- */

static MsTy text_type(Body *body, const MsExpr *expr) {
  for (uint32_t index = 0; index < expr->u.text.len; index++) {
    if (expr->u.text.ptr[index].expr != NULL) {
      (void)body_expr(body, expr->u.text.ptr[index].expr, MS_TY_NONE);
    }
  }
  return body_primitive(body, MS_BUILTIN_String);
}

MsTy body_literal(Body *body, const MsExpr *expr, MsTy expected) {
  MsTy ty = MS_TY_NONE;
  switch ((MsExprKind)expr->kind) {
    case MS_E_NUMBER: ty = number_type(body, expr, expected, false); break;
    case MS_E_BOOL: ty = body_primitive(body, MS_BUILTIN_Bool); break;
    case MS_E_VOID: ty = body_primitive(body, MS_BUILTIN_Void); break;
    case MS_E_TEXT: ty = text_type(body, expr); break;
    default: break;
  }
  body_set_type(body, expr->id, ty);
  return ty;
}

/* ---- literal hints ---- */

/* 0 for no literal tree, else 1 for an integer literal tree and 2 for a fractional one: a number, a sign on
 * one, or arithmetic over them. */
static int literal_tree(const Body *body, const MsExpr *expr) {
  if (expr->kind == MS_E_NUMBER) {
    const NumberKind kind = number_kind(number_text(body, expr));
    return kind == NUMBER_INT ? 1 : (kind == NUMBER_FLOAT ? 2 : 0);
  }
  if (expr->kind == MS_E_UNARY && (expr->op == MS_U_NEG || expr->op == MS_U_PLUS)) {
    return literal_tree(body, expr->u.bin.left);
  }
  if (expr->kind != MS_E_BINARY || expr->op < MS_B_ADD) {
    return 0;
  }
  const int left = literal_tree(body, expr->u.bin.left);
  const int right = literal_tree(body, expr->u.bin.right);
  return left == 0 || right == 0 ? 0 : (left > right ? left : right);
}

MsTy body_c_literal_type(Body *body, const MsExpr *expr) {
  const int kind = literal_tree(body, expr);
  return kind == 1 ? body_primitive(body, MS_BUILTIN_Int32) : (kind == 2 ? body_primitive(body, MS_BUILTIN_Float64) : MS_TY_NONE);
}

/* The sized type of `other` when an unsuffixed literal tree beside it should take that type. */
static MsTy literal_hint(const Body *body, const MsExpr *expr, MsTy other) {
  const int kind = literal_tree(body, expr);
  if ((kind == 1 && is_sized_int(body, other)) || (kind == 2 && is_sized_float(body, other))) {
    return other;
  }
  return MS_TY_NONE;
}

/* ---- unary ---- */

/* `-` on a number literal: the literal takes its sized type from `expected` (-128 fits Int8). */
static MsTy negated_literal(Body *body, const MsExpr *expr, MsTy expected) {
  const MsExpr *operand = expr->u.bin.left;
  const MsTy ty = number_type(body, operand, expected, true);
  body_set_type(body, operand->id, ty);
  return ty;
}

static MsTy try_type(Body *body, MsTy operand) {
  const MsTyTable *types = &body->program->types;
  const bool optional = ms_ty_is(types, operand, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, operand) == 1;
  const bool result = ms_ty_is(types, operand, MS_BUILTIN_Result) && ms_ty_arg_count(types, operand) == 2;
  return optional || result ? ms_ty_args(types, operand)[0] : MS_TY_NONE;
}

/* An operand of a bitwise operator: a sized or plain integer. Anything else is reported once, with the type. */
static bool bitwise_operand(Body *body, const MsExpr *expr, MsTy operand, const char *symbol) {
  if (operand != MS_TY_NONE && ms_builtin_is_int(ms_ty_builtin(&body->program->types, operand))) {
    return true;
  }
  if (operand != MS_TY_NONE && !is_invalid(body, operand) && !ms_ty_is(&body->program->types, operand, MS_BUILTIN_Never) &&
      !body->quiet) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "bitwise %s requires integer operands, found %T; Float, Decimal and BigInt have no bitwise operators",
                     symbol, operand);
  }
  return false;
}

MsTy body_unary(Body *body, const MsExpr *expr, MsTy expected) {
  const MsUnaryOp op = (MsUnaryOp)expr->op;
  const MsExpr *operand = expr->u.bin.left;
  MsTy ty = MS_TY_NONE;
  if (op == MS_U_NEG && operand->kind == MS_E_NUMBER && number_kind(number_text(body, operand)) != NUMBER_DECIMAL) {
    ty = negated_literal(body, expr, expected);
  } else {
    const bool signed_op = op == MS_U_NEG || op == MS_U_PLUS;
    const bool bit_op = op == MS_U_BITNOT;
    const MsTyTable *types = &body->program->types;
    const MsTy wrapped = expected != MS_TY_NONE && ms_ty_is(types, expected, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, expected) == 1
                             ? ms_ty_args(types, expected)[0]
                             : expected; /* a literal takes the sized type an optional wraps */
    const MsTy hint = signed_op || bit_op ? literal_hint(body, operand, wrapped) : MS_TY_NONE;
    const MsTy value = body_expr(body, operand, hint);
    if (op == MS_U_NOT) {
      check_not(body, expr, value);
      ty = body_primitive(body, MS_BUILTIN_Bool);
    } else if (op == MS_U_TRY) {
      body_check_try(body, expr, value);
      ty = try_type(body, value);
    } else if (op == MS_U_BITNOT) {
      ty = bitwise_operand(body, expr, value, "~") ? value : MS_TY_NONE;
    } else if (is_numeric(body, value)) {
      ty = value;
      const MsBuiltin builtin = ms_ty_builtin(&body->program->types, value);
      if (op == MS_U_NEG && (builtin == MS_BUILTIN_UInt8 || builtin == MS_BUILTIN_UInt16 || builtin == MS_BUILTIN_UInt32 ||
                             builtin == MS_BUILTIN_UInt64) &&
          !body->quiet) {
        ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                         "unary - is not defined for %T; subtract from zero with a wider signed type, e.g. 0 - x.to_int()",
                         value);
      }
    } else if (!is_invalid(body, value) && !ms_ty_is(types, value, MS_BUILTIN_Never) && !body->quiet) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "unary %s requires a numeric operand, found %T",
                       op == MS_U_NEG ? "-" : "+", value);
    }
  }
  body_set_type(body, expr->id, ty);
  return ty;
}

/* ---- binary ---- */

static bool is_logical(MsBinaryOp op) {
  return op == MS_B_AND || op == MS_B_OR;
}

static bool is_comparison(MsBinaryOp op) {
  return op >= MS_B_EQ && op <= MS_B_GE;
}

static bool collection_literal(const MsExpr *expr) {
  return expr->kind == MS_E_LIST || expr->kind == MS_E_MAP;
}

static bool is_nullable(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  return ty != MS_TY_NONE && ms_ty_is(types, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, ty) == 1;
}

/* Types the two operands. Literals beside a sized number take its type; arithmetic over literals alone takes the
 * expected sized type. */
static void operand_types(Body *body, const MsExpr *expr, MsTy expected, MsTy *left, MsTy *right) {
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  const MsExpr *l = expr->u.bin.left;
  const MsExpr *r = expr->u.bin.right;
  const bool arithmetic = op >= MS_B_ADD;
  if (expected != MS_TY_NONE && ms_ty_is(&body->program->types, expected, MS_BUILTIN_Nullable) &&
      ms_ty_arg_count(&body->program->types, expected) == 1) {
    expected = ms_ty_args(&body->program->types, expected)[0]; /* literals take the sized type an optional wraps */
  }
  if (op == MS_B_SHL || op == MS_B_SHR || op == MS_B_USHR) {
    /* The count is an Int whatever the type shifted: it never takes the sized type of the value. */
    *left = body_expr(body, l, literal_hint(body, l, expected));
    *right = body_expr(body, r, body_primitive(body, MS_BUILTIN_Int));
    return;
  }
  const MsTy hint = arithmetic ? literal_hint(body, l, expected) : MS_TY_NONE;
  if (hint != MS_TY_NONE && literal_hint(body, r, expected) != MS_TY_NONE) {
    *left = body_expr(body, l, hint);
    *right = body_expr(body, r, hint);
  } else if (literal_tree(body, l) != 0 && l->kind != MS_E_NUMBER && literal_tree(body, r) == 0) {
    *right = body_expr(body, r, MS_TY_NONE); /* arithmetic over literals beside a typed operand takes its type */
    *left = body_expr(body, l, literal_hint(body, l, *right));
  } else if (literal_tree(body, l) == 2 && literal_tree(body, r) != 2) {
    *right = body_expr(body, r, MS_TY_NONE);
    *left = body_expr(body, l, literal_hint(body, l, *right));
  } else if (collection_literal(l) && !collection_literal(r) && (op == MS_B_EQ || op == MS_B_NE)) {
    *right = body_expr(body, r, MS_TY_NONE); /* a literal beside a typed collection takes its type */
    *left = body_expr(body, l, *right);
  } else {
    *left = body_expr(body, l, MS_TY_NONE);
    const bool wraps = (op == MS_B_EQ || op == MS_B_NE) &&
                       ms_ty_is(&body->program->types, *left, MS_BUILTIN_Nullable) &&
                       ms_ty_arg_count(&body->program->types, *left) == 1;
    const bool shaped = (op == MS_B_EQ || op == MS_B_NE) && collection_literal(r);
    if (op == MS_B_OR && is_nullable(body, *left)) {
      *right = body_expr(body, r, body_is_none_name(body, r) ? *left : ms_ty_args(&body->program->types, *left)[0]);
      return;
    }
    const size_t narrow = body_narrow_mark(body);
    if (op == MS_B_AND || op == MS_B_OR) {
      body_narrow(body, l, op == MS_B_AND); /* `v != null and ...` reads v as present; `v == null or ...` too */
    }
    *right = body_expr(body, r, wraps || shaped ? *left : literal_hint(body, r, *left));
    body_narrow_reset(body, narrow);
  }
}

/* Records `T` to `T?` on the plain side of an equality against an optional. */
static void record_wrap(Body *body, const MsExpr *plain, MsTy from, MsTy to) {
  const MsConversion conversion = {plain->id, MS_CONV_OPTIONAL_WRAP, from, to};
  ms_facts_add_conversion(body->facts, &conversion);
}

static MsTy equality_type(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsTyTable *types = &body->program->types;
  const bool left_optional = ms_ty_is(types, left, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, left) == 1;
  const bool right_optional = ms_ty_is(types, right, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, right) == 1;
  if (left_optional && !right_optional && right == ms_ty_args(types, left)[0]) {
    record_wrap(body, expr->u.bin.right, right, left);
  } else if (right_optional && !left_optional && left == ms_ty_args(types, right)[0]) {
    record_wrap(body, expr->u.bin.left, left, right);
  }
  const MsTy common = right_optional && !left_optional ? right : left;
  if (common != MS_TY_NONE && !is_invalid(body, common) && !body->quiet &&
      !ms_check_property(body->program, common, MS_PROPERTY_EQUAL)) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "equality requires Equal operands; %T has no equality, so give it 'fn %T.equals(other: %T) Bool' or compare fields",
                     common, common, common);
  }
  return body_primitive(body, MS_BUILTIN_Bool);
}

/* `<`, `<=`, `>` and `>=` over two operands of one type: the type must be Comparable (numbers, String, Duration,
 * Instant, a type with its own `compare`, or a variable bounded by Comparable or by a set of numbers). */
static MsTy ordering_type(Body *body, const MsExpr *expr, MsTy operand) {
  MsCheckProgram *program = body->program;
  const MsSymbolId symbol = resolver_prelude_symbol(program, ms_names_intern(program->names, ms_span_of_text("Comparable")));
  const MsTy comparable = symbol != 0 ? program->symbols.ptr[symbol].ty : MS_TY_NONE;
  if (operand != MS_TY_NONE && !is_invalid(body, operand) && comparable != MS_TY_NONE &&
      !ms_ty_is(&program->types, operand, MS_BUILTIN_Never) && !is_numeric(body, operand) &&
      !ms_check_implements(program, operand, comparable) && !body->quiet) {
    const MsTyKind kind = ms_ty_kind(&program->types, operand);
    const bool own = (kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE) && ms_ty_builtin(&program->types, operand) == MS_BUILTIN_NONE;
    if (kind == MS_TY_VARIABLE) {
      ms_check_reportf(program, body->module, expr->pos, MS_CHECK_TYPE,
                       "ordering requires Comparable operands; %T has no order; bound it where it is declared, as in `[%T Comparable]`",
                       operand, operand);
    } else if (own) {
      ms_check_reportf(program, body->module, expr->pos, MS_CHECK_TYPE,
                       "ordering requires Comparable operands; %T has no order; compare a field that has one, or give it 'fn %T.compare(other %T) Int'",
                       operand, operand, operand);
    } else {
      ms_check_reportf(program, body->module, expr->pos, MS_CHECK_TYPE,
                       "ordering requires Comparable operands; %T has no order; compare values that have one, such as numbers or text",
                       operand);
    }
  }
  return body_primitive(body, MS_BUILTIN_Bool);
}

/* `x or d` over a nullable `x`: `d` is evaluated only when `x` is null. The result is the payload when `d` is a plain
 * value and a nullable when `d` is one. */
static MsTy nullable_or_type(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsTy payload = ms_ty_args(&body->program->types, left)[0];
  if (right == payload || right == left) {
    return right;
  }
  if (right != MS_TY_NONE && ms_ty_is(&body->program->types, right, MS_BUILTIN_Never)) {
    return payload; /* `x or panic(..)`, `x or fail()`: the right side never gives a value */
  }
  if (right != MS_TY_NONE && !is_invalid(body, right) && !body->quiet) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "`or` on %T needs %T or %T on the right, found %T", left, payload, left, right);
  }
  return payload;
}

static MsTy arithmetic_type(Body *body, const MsExpr *expr, MsBinaryOp op, MsTy left, MsTy right) {
  const bool text = ms_ty_is(&body->program->types, left, MS_BUILTIN_String);
  const bool span = ms_ty_is(&body->program->types, left, MS_BUILTIN_Duration) && (op == MS_B_ADD || op == MS_B_SUB);
  if (left != right || !(is_numeric(body, left) || (text && op == MS_B_ADD) || span)) {
    if (!holds_invalid(&body->program->types, left, 6) && !holds_invalid(&body->program->types, right, 6) &&
        !body->quiet) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "arithmetic requires numeric operands");
    }
    return left == right ? left : MS_TY_NONE;
  }
  const MsBuiltin builtin = ms_ty_builtin(&body->program->types, left);
  if (op == MS_B_REM && (ms_builtin_is_float(builtin) || builtin == MS_BUILTIN_Decimal) && !body->quiet) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "remainder requires integer operands, found %T; convert to Int or use math functions", left);
  }
  return left;
}

/* `x == null` and `x != null`: the `null` side takes the nullable type of the other, and the comparison is Bool. Any
 * other operand is reported unless it is itself wrong. */
static MsTy none_comparison(Body *body, const MsExpr *expr) {
  const bool null_left = body_is_none_name(body, expr->u.bin.left);
  const MsExpr *other = null_left ? expr->u.bin.right : expr->u.bin.left;
  const MsExpr *nothing = null_left ? expr->u.bin.left : expr->u.bin.right;
  /* a narrowed local is read as the nullable it is stored as: the test is about presence, not the payload */
  const MsLocal *found = other->kind == MS_E_NAME ? body_find_local(body, other->u.sym) : NULL;
  MsLocal *narrowed = found != NULL ? &body->locals.ptr[found - body->locals.ptr] : NULL;
  const MsTy held = narrowed != NULL ? narrowed->narrowed : MS_TY_NONE;
  if (narrowed != NULL) {
    narrowed->narrowed = MS_TY_NONE;
  }
  const MsTy ty = body_expr(body, other, MS_TY_NONE);
  if (narrowed != NULL) {
    narrowed->narrowed = held;
  }
  if (is_nullable(body, ty)) {
    body_expr(body, nothing, ty);
    return body_primitive(body, MS_BUILTIN_Bool);
  }
  if (ty != MS_TY_NONE && !is_invalid(body, ty) && !body->quiet) {
    ms_check_report(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                    ms_string_from_span(ms_span_of_text(
                        "null has no type of its own here; compare a nullable with `x == null`, or compare plain "
                        "values with each other, e.g. x == 3")));
  }
  return body_primitive(body, MS_BUILTIN_Bool);
}

/* `a & b`, `a | b` and `a ^ b` over two integers of one type. */
static MsTy bitwise_type(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  if (!bitwise_operand(body, expr, left, ms_binary_str(op)) || !bitwise_operand(body, expr, right, ms_binary_str(op))) {
    return MS_TY_NONE;
  }
  return left;
}

/* `a << n` and `a >> n`: an integer shifted by an Int count; the result has the type of `a`. */
static MsTy shift_type(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const char *symbol = ms_binary_str((MsBinaryOp)expr->op);
  if (!bitwise_operand(body, expr, left, symbol)) {
    return MS_TY_NONE;
  }
  if (right != MS_TY_NONE && !is_invalid(body, right) && !ms_ty_is(&body->program->types, right, MS_BUILTIN_Int) &&
      !body->quiet) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "the count of a '%s' shift is an Int, found %T; convert the count to an Int first", symbol, right);
  }
  return left;
}

MsTy body_binary(Body *body, const MsExpr *expr, MsTy expected) {
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  if ((op == MS_B_EQ || op == MS_B_NE) && (body_is_none_name(body, expr->u.bin.left) || body_is_none_name(body, expr->u.bin.right))) {
    const MsTy ty = none_comparison(body, expr);
    body_set_type(body, expr->id, ty);
    return ty;
  }
  MsTy left = MS_TY_NONE;
  MsTy right = MS_TY_NONE;
  operand_types(body, expr, expected, &left, &right);
  MsTy ty = MS_TY_NONE;
  if (op == MS_B_OR && is_nullable(body, left)) {
    ty = nullable_or_type(body, expr, left, right);
  } else if (op == MS_B_OR && !is_invalid(body, left) && left != MS_TY_NONE && left == right &&
             !ms_ty_is(&body->program->types, left, MS_BUILTIN_Bool) && body_redundant_or(body, expr)) {
    ty = left;
  } else if (op == MS_B_OR && (is_invalid(body, left) || left == MS_TY_NONE) && right != MS_TY_NONE &&
             ms_ty_is(&body->program->types, right, MS_BUILTIN_Never)) {
    ty = MS_TY_NONE; /* `bad or panic(..)`: the left side already failed, and the right never gives a value */
  } else if (is_logical(op)) {
    check_logical(body, expr, left, right);
    ty = body_primitive(body, MS_BUILTIN_Bool);
  } else if (is_invalid(body, left) || is_invalid(body, right)) {
    ty = is_comparison(op) ? body_primitive(body, MS_BUILTIN_Bool) : MS_TY_NONE;
  } else if (op == MS_B_SHL || op == MS_B_SHR || op == MS_B_USHR) {
    ty = shift_type(body, expr, left, right);
  } else if (body_report_operand_mismatch(body, expr, left, right)) {
    ty = is_comparison(op) ? body_primitive(body, MS_BUILTIN_Bool) : MS_TY_NONE;
  } else if (op == MS_B_BITAND || op == MS_B_BITOR || op == MS_B_BITXOR) {
    ty = bitwise_type(body, expr, left, right);
  } else if (op == MS_B_EQ || op == MS_B_NE) {
    ty = equality_type(body, expr, left, right);
  } else if (is_comparison(op)) {
    ty = ordering_type(body, expr, ms_ty_is(&body->program->types, left, MS_BUILTIN_Never) ? right : left);
  } else {
    ty = arithmetic_type(body, expr, op, left, right);
    check_constant_arithmetic(body, expr, ty);
  }
  body_set_type(body, expr->id, ty);
  return ty;
}
