/* compiler/check/exprs_ops.c: literals, text interpolation, constant folding, and unary/binary operators. */
#include "base/decimal_parse.h"
#include "base/strbuild.h"
#include "base/wide.h"
#include "compiler/check/check_internal.h"

static MsTy body_simd_binary(Body *body, const MsExpr *expr, MsTy left, MsTy right);
static MsTy body_simd_unary(Body *body, const MsExpr *expr, MsTy value);
#include "compiler/syntax/walk.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef __int128 Wide;
typedef struct Range { Wide low, high; } Range;
typedef enum NumberKind { NUMBER_INT, NUMBER_FLOAT, NUMBER_DECIMAL, NUMBER_BYTE } NumberKind;

static bool is_sized_int(const Body *body, MsTy ty) {
  const MsBuiltin b = ms_ty_builtin(&body->program->types, ty);
  return ms_builtin_is_int(b) && b != MS_BUILTIN_Int;
}

static bool is_sized_float(const Body *body, MsTy ty) {
  const MsBuiltin b = ms_ty_builtin(&body->program->types, ty);
  return ms_builtin_is_float(b) && b != MS_BUILTIN_Float;
}

static bool is_numeric_builtin(MsBuiltin b) {
  return ms_builtin_is_int(b) || ms_builtin_is_float(b) || b == MS_BUILTIN_BigInt || b == MS_BUILTIN_Decimal;
}

/* mode 0: any numeric typeset bound; mode 1: int/float with >=1 int; mode 2: all float */
static bool typeset_ok(const Body *body, MsTy ty, int mode) {
  MsTyTable *types = &body->program->types;
  if (ms_ty_kind(types, ty) != MS_TY_VARIABLE) return mode == 0 && is_numeric_builtin(ms_ty_builtin(types, ty));
  const MsTyVariable *rec = ms_ty_variable(types, ty);
  for (size_t i = 0; rec != NULL && i < rec->bounds.len; i++) {
    const MsTy bound = rec->bounds.ptr[i];
    if (!ms_ty_is(types, bound, MS_BUILTIN_TypeSet) || ms_ty_arg_count(types, bound) == 0) continue;
    bool all = true, has_int = false;
    for (size_t at = 0; all && at < ms_ty_arg_count(types, bound); at++) {
      const MsBuiltin m = ms_ty_builtin(types, ms_ty_args(types, bound)[at]);
      has_int = has_int || ms_builtin_is_int(m);
      all = mode == 0 ? is_numeric_builtin(m) : mode == 1 ? (ms_builtin_is_int(m) || ms_builtin_is_float(m)) : ms_builtin_is_float(m);
    }
    if (all && (mode != 1 || has_int)) return true;
  }
  return false;
}

static MsTy unwrap_opt_or_same(const MsTyTable *types, MsTy ty) {
  const MsTy inner = ms_ty_unwrap_nullable(types, ty);
  return inner != MS_TY_NONE ? inner : ty;
}

static bool not_bool(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  return !ms_ty_is_invalid(types, ty) && !ms_ty_is(types, ty, MS_BUILTIN_Bool) &&
         !ms_ty_is(types, ty, MS_BUILTIN_Never) && !ms_ty_has_variable(types, ty);
}

static void check_logical(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsTyTable *types = &body->program->types;
  if (body->quiet || ms_ty_is_invalid(types, left) || ms_ty_is_invalid(types, right) || (!not_bool(body, left) && !not_bool(body, right))) return;
  MsExpr *base = NULL, *key = NULL;
  const bool indexed = expr->op == MS_B_OR && ms_expr_index(expr->u.bin.left, &base, &key);
  const char *advice =
      (indexed && ms_ty_is(types, ms_facts_type(body->facts, base->id), MS_BUILTIN_Map))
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
  const MsBuiltin b = ms_ty_builtin(&body->program->types, ty);
  if (!ms_builtin_is_int(b)) return false;
  const unsigned bits = (b == MS_BUILTIN_Int8 || b == MS_BUILTIN_UInt8) ? 8
                      : (b == MS_BUILTIN_Int16 || b == MS_BUILTIN_UInt16) ? 16
                      : (b == MS_BUILTIN_Int32 || b == MS_BUILTIN_UInt32) ? 32 : 64;
  const bool u = b >= MS_BUILTIN_UInt8 && b <= MS_BUILTIN_UInt64;
  out->low = u ? 0 : -((Wide)1 << (bits - 1));
  out->high = u ? ((Wide)1 << bits) - 1 : ((Wide)1 << (bits - 1)) - 1;
  return true;
}

static bool literal_value(MsSpan text, Wide *out) {
  uint8_t byte_val = 0;
  if (ms_decode_byte_literal(text, &byte_val)) {
    *out = (Wide)byte_val;
    return true;
  }
  unsigned base = 10;
  size_t at = 0;
  if (text.len > 2 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b')) {
    base = text.ptr[1] == 'x' ? 16 : 2;
    at = 2;
  }
  Wide value = 0;
  for (; at < text.len; at++) {
    const char c = (char)text.ptr[at];
    if (c == '_') continue;
    const int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                  : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
    if (d < 0 || (unsigned)d >= base || !ms_i128_mul(value, (Wide)base, &value) ||
        __builtin_add_overflow(value, (Wide)d, &value)) return false;
  }
  *out = value;
  return true;
}

static bool fold_apply(MsBinaryOp op, Wide a, Wide b, Wide *out) {
  if (op == MS_B_ADD) return !__builtin_add_overflow(a, b, out);
  if (op == MS_B_SUB) return !__builtin_sub_overflow(a, b, out);
  if (op == MS_B_MUL) return ms_i128_mul(a, b, out);
  return b != 0 && (*out = op == MS_B_DIV ? a / b : a % b, op == MS_B_DIV || op == MS_B_REM);
}

static bool fold_wide(const Body *body, const MsExpr *expr, Range range, Wide *out) {
  Wide a = 0, b = 0;
  if (expr->kind == MS_E_NUMBER) {
    return literal_value(ms_names_span(body->program->names, expr->u.sym), out) && *out >= range.low && *out <= range.high;
  }
  if (expr->kind == MS_E_UNARY && (expr->op == MS_U_NEG || expr->op == MS_U_PLUS)) {
    if (!fold_wide(body, expr->u.bin.left, range, &a)) return false;
    *out = expr->op == MS_U_NEG ? -a : a;
    return *out >= range.low && *out <= range.high;
  }
  if (expr->kind != MS_E_BINARY || expr->op < MS_B_ADD || !fold_wide(body, expr->u.bin.left, range, &a) ||
      !fold_wide(body, expr->u.bin.right, range, &b)) return false;
  return fold_apply((MsBinaryOp)expr->op, a, b, out) && *out >= range.low && *out <= range.high;
}

static void append_wide(MsStrBuild *out, Wide value) {
  char digits[48];
  size_t at = sizeof digits;
  unsigned __int128 mag = value < 0 ? -(unsigned __int128)value : (unsigned __int128)value;
  do { digits[--at] = (char)('0' + (int)(mag % 10)); mag /= 10; } while (mag != 0);
  if (value < 0) ms_strbuild_append_byte(out, '-');
  ms_strbuild_append(out, (MsSpan){(const uint8_t *)digits + at, sizeof digits - at});
}

static void check_literal_range(Body *body, const MsExpr *number, bool negated, MsTy ty) {
  Range range = {0};
  Wide value = 0;
  const MsSpan text = ms_names_span(body->program->names, number->u.sym);
  if (body->quiet || ms_ty_is(&body->program->types, ty, MS_BUILTIN_Int) || !int_range(body, ty, &range) ||
      !literal_value(text, &value)) return;
  const Wide signed_value = negated ? -value : value;
  if (signed_value >= range.low && signed_value <= range.high) return;
  MsStrBuild out = ms_strbuild_new();
  ms_check_appendf(body->program, &out, "literal %s%S is out of range for %T; use a value between ",
                   negated ? "-" : "", text, ty);
  append_wide(&out, range.low);
  ms_strbuild_append_text(&out, " and ");
  append_wide(&out, range.high);
  ms_check_report(body->program, body->module, number->pos, MS_CODE(3070, 0), ms_strbuild_finish(&out));
}

MsTy body_subscript(Body *body, const MsExpr *index) {
  const MsTy int_ty = body_primitive(body, MS_BUILTIN_Int), actual = body_expr(body, index, int_ty);
  if (ms_ty_is(&body->program->types, actual, MS_BUILTIN_UInt64)) {
    ms_facts_add_conversion(body->facts, &(MsConversion){index->id, MS_CONV_UINT_INDEX, actual, int_ty});
    return actual;
  }
  body_check_assignable(body, index, actual, int_ty, (Context){0});
  return actual;
}

void body_check_constant_index(Body *body, const MsExpr *expr, const MsExpr *list, const MsExpr *index) {
  Range range = {0};
  Wide value = 0;
  if (body->quiet || list->kind != MS_E_LIST || !int_range(body, body_primitive(body, MS_BUILTIN_Int), &range) ||
      !fold_wide(body, index, range, &value)) return;
  const Wide length = (Wide)list->u.list.len;
  if (value >= 0 && value < length) return;
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "index ");
  append_wide(&text, value);
  ms_strbuild_append_text(&text, " is outside this list literal of ");
  append_wide(&text, length);
  ms_strbuild_append_text(&text, " element(s) and always faults");
  ms_check_report(body->program, body->module, expr->pos, MS_CODE(3070, 0), ms_strbuild_finish(&text));
}

static void check_constant_arithmetic(Body *body, const MsExpr *expr, MsTy ty) {
  Range range = {0};
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  if (body->quiet || !int_range(body, ty, &range) || op < MS_B_ADD || op > MS_B_REM) return;
  Wide a = 0, b = 0, div = 1, val = 0;
  if ((op == MS_B_DIV || op == MS_B_REM) && fold_wide(body, expr->u.bin.right, range, &div) && div == 0) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(3000, 7),
                     "division by zero always faults; guard the divisor or use a nonzero constant");
    return;
  }
  if (!fold_wide(body, expr->u.bin.left, range, &a) || !fold_wide(body, expr->u.bin.right, range, &b) ||
      !fold_apply(op, a, b, &val) || (val >= range.low && val <= range.high)) return;
  MsStrBuild text = ms_strbuild_new();
  append_wide(&text, a);
  ms_check_appendf(body->program, &text, " %s ", ms_binary_str(op));
  append_wide(&text, b);
  ms_check_appendf(body->program, &text,
                   " overflows %T and always faults; use a smaller value or a wider type such as BigInt", ty);
  ms_check_report(body->program, body->module, expr->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static NumberKind number_kind(MsSpan text) {
  if (text.len >= 4 && text.ptr[0] == 'b' && text.ptr[1] == '\'') return NUMBER_BYTE;
  if (text.len > 1 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b')) return NUMBER_INT;
  if (text.len > 0 && text.ptr[text.len - 1] == 'd') return NUMBER_DECIMAL;
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '.' || text.ptr[i] == 'e' || text.ptr[i] == 'E') return NUMBER_FLOAT;
  }
  return NUMBER_INT;
}

static void report_missing_decimal(Body *body, const MsExpr *expr) {
  MsCheckProgram *program = body->program;
  if (body->quiet) return;
  for (size_t i = 0; i < program->diagnostics.len; i++) {
    const MsCheckDiag *d = &program->diagnostics.ptr[i];
    const MsSpan msg = ms_string_span(&d->message);
    if (d->module == body->module &&
        (ms_span_starts_with_text(msg, "Decimal literal requires") || ms_span_starts_with_text(msg, "unknown type Decimal") ||
         ms_span_starts_with_text(msg, "unknown binding Decimal"))) return;
  }
  ms_check_report(program, body->module, expr->pos, MS_CODE(2002, 0),
                  ms_string_from_span(ms_span_of_text("Decimal literal requires the canonical Decimal import; add: import Decimal from \"@std/math/decimal.ms\"")));
  const MsPos start = {.offset = 0, .line = 1, .column = 1};
  ms_check_attach_fix(program, start, start, ms_string_from_span(ms_span_of_text("import Decimal from \"@std/math/decimal.ms\"\n")));
}

/* Whether a `d` literal is an exact Decimal; `_` separators are not part of the value. */
static bool decimal_exact(MsSpan text) {
  MsStrBuild digits = ms_strbuild_new();
  for (size_t i = 0; i < text.len; i++)
    if (text.ptr[i] != '_') ms_strbuild_append_byte(&digits, text.ptr[i]);
  MsDecimal value;
  const bool exact = ms_decimal_parse(ms_strbuild_span(&digits), &value);
  ms_strbuild_free(&digits);
  return exact;
}

static MsTy number_type(Body *body, const MsExpr *expr, MsTy expected, bool negated) {
  expected = unwrap_opt_or_same(&body->program->types, expected);
  const MsSpan text = ms_names_span(body->program->names, expr->u.sym);
  const NumberKind kind = number_kind(text);
  if (kind == NUMBER_BYTE) return body_primitive(body, MS_BUILTIN_UInt8);
  if (kind == NUMBER_DECIMAL) {
    if (!body->quiet && !decimal_exact(text))
      ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(3070, 0), "%s",
                       "Decimal literal is not exact; use at most 34 significant digits and an exponent within -6176..6144");
    const MsSymbol *dec = body_find_symbol(body, ms_names_intern(body->program->names, ms_span_of_text("Decimal")));
    if (dec != NULL && dec->module >= body->program->user_modules) return dec->ty;
    report_missing_decimal(body, expr);
    return body_std_type(body, "Decimal", NULL, 0);
  }
  if (kind == NUMBER_FLOAT) {
    const MsTy sized = is_sized_float(body, expected) ? expected : MS_TY_NONE;
    char buf[128];
    if (!body->quiet && text.len != 0 && text.len < sizeof buf) {
      memcpy(buf, text.ptr, text.len);
      buf[text.len] = '\0';
      const bool narrow = sized != MS_TY_NONE && ms_ty_is(&body->program->types, sized, MS_BUILTIN_Float32);
      if (!(narrow ? isfinite(strtof(buf, NULL)) : isfinite(strtod(buf, NULL)))) {
        ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(3070, 0), "%s",
                         narrow ? "Float literal is outside finite binary32 range; use a smaller magnitude (about 3.4e38 at most)"
                                : "Float literal is outside finite binary64 range; use a smaller magnitude (about 1.8e308 at most)");
      }
    }
    return sized != MS_TY_NONE || typeset_ok(body, expected, 2) ? expected : body_primitive(body, MS_BUILTIN_Float);
  }
  if (is_sized_int(body, expected)) { check_literal_range(body, expr, negated, expected); return expected; }
  if (typeset_ok(body, expected, 1)) return expected;
  Wide value = 0;
  if (!body->quiet && !(literal_value(text, &value) && (value <= (Wide)INT64_MAX || (negated && value == (Wide)INT64_MAX + 1)))) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(3070, 0),
                     "Int literal is outside signed 64-bit range; use a value between -9223372036854775808 and 9223372036854775807, or BigInt");
  }
  return body_primitive(body, MS_BUILTIN_Int);
}

void body_report_decimal_literals(Body *body, const MsExpr *expr) {
  if (expr == NULL) return;
  if (expr->kind == MS_E_NUMBER && number_kind(ms_names_span(body->program->names, expr->u.sym)) == NUMBER_DECIMAL) {
    const MsSymbol *dec = body_find_symbol(body, ms_names_intern(body->program->names, ms_span_of_text("Decimal")));
    if (dec == NULL || dec->module < body->program->user_modules) report_missing_decimal(body, expr);
  } else if (expr->kind == MS_E_LIST) {
    for (uint32_t i = 0; i < expr->u.list.len; i++) body_report_decimal_literals(body, expr->u.list.ptr[i]);
  } else if (expr->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < expr->u.map.len; i++) {
      body_report_decimal_literals(body, expr->u.map.ptr[i].key);
      body_report_decimal_literals(body, expr->u.map.ptr[i].value);
    }
  } else if (expr->kind == MS_E_UNARY) {
    body_report_decimal_literals(body, expr->u.bin.left);
  } else if (expr->kind == MS_E_BINARY) {
    body_report_decimal_literals(body, expr->u.bin.left);
    body_report_decimal_literals(body, expr->u.bin.right);
  }
}

MsTy body_literal(Body *body, const MsExpr *expr, MsTy expected) {
  MsTy ty = MS_TY_NONE;
  if (expr->kind == MS_E_NUMBER) ty = number_type(body, expr, expected, false);
  else if (expr->kind == MS_E_BOOL) ty = body_primitive(body, MS_BUILTIN_Bool);
  else if (expr->kind == MS_E_VOID) ty = body_primitive(body, MS_BUILTIN_Void);
  else if (expr->kind == MS_E_TEXT) {
    for (uint32_t i = 0; i < expr->u.text.len; i++) {
      if (expr->u.text.ptr[i].expr != NULL) (void)body_expr(body, expr->u.text.ptr[i].expr, MS_TY_NONE);
    }
    ty = body_primitive(body, MS_BUILTIN_String);
  }
  body_set_type(body, expr->id, ty);
  return ty;
}

static int literal_tree(const Body *body, const MsExpr *expr) {
  if (expr->kind == MS_E_NUMBER) {
    const NumberKind k = number_kind(ms_names_span(body->program->names, expr->u.sym));
    return k == NUMBER_INT ? 1 : (k == NUMBER_FLOAT ? 2 : 0);
  }
  if (expr->kind == MS_E_UNARY && (expr->op == MS_U_NEG || expr->op == MS_U_PLUS)) return literal_tree(body, expr->u.bin.left);
  if (expr->kind != MS_E_BINARY || expr->op < MS_B_ADD) return 0;
  const int l = literal_tree(body, expr->u.bin.left), r = literal_tree(body, expr->u.bin.right);
  return l == 0 || r == 0 ? 0 : (l > r ? l : r);
}

MsTy body_c_literal_type(Body *body, const MsExpr *expr) {
  const int k = literal_tree(body, expr);
  return k == 1 ? body_primitive(body, MS_BUILTIN_Int32) : (k == 2 ? body_primitive(body, MS_BUILTIN_Float64) : MS_TY_NONE);
}

static MsTy literal_hint(const Body *body, const MsExpr *expr, MsTy other) {
  const int k = literal_tree(body, expr);
  return ((k == 1 && (is_sized_int(body, other) || typeset_ok(body, other, 1))) ||
          (k == 2 && (is_sized_float(body, other) || typeset_ok(body, other, 2))))
             ? other : MS_TY_NONE;
}

static bool bitwise_operand(Body *body, const MsExpr *expr, MsTy operand, const char *symbol) {
  const MsTyTable *types = &body->program->types;
  if (operand != MS_TY_NONE && ms_builtin_is_int(ms_ty_builtin(types, operand))) return true;
  if (!ms_ty_is_invalid(types, operand) && !ms_ty_is(types, operand, MS_BUILTIN_Never) && !body->quiet) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "bitwise %s requires integer operands, found %T; Float, Decimal and BigInt have no bitwise operators",
                     symbol, operand);
  }
  return false;
}

MsTy body_unary(Body *body, const MsExpr *expr, MsTy expected) {
  const MsUnaryOp op = (MsUnaryOp)expr->op;
  const MsExpr *operand = expr->u.bin.left;
  const MsTyTable *types = &body->program->types;
  MsTy ty = MS_TY_NONE;
  if (op == MS_U_NEG && operand->kind == MS_E_NUMBER) {
    const NumberKind nk = number_kind(ms_names_span(body->program->names, operand->u.sym));
    if (nk != NUMBER_DECIMAL && nk != NUMBER_BYTE) {
      ty = number_type(body, operand, expected, true);
      body_set_type(body, operand->id, ty);
      body_set_type(body, expr->id, ty);
      return ty;
    }
  }
  const MsTy hint = (op == MS_U_NEG || op == MS_U_PLUS || op == MS_U_BITNOT)
                        ? literal_hint(body, operand, unwrap_opt_or_same(types, expected)) : MS_TY_NONE;
  const MsTy value = body_expr(body, operand, hint);
  if (ms_ty_is(types, value, MS_BUILTIN_Simd) && (ty = body_simd_unary(body, expr, value)) != MS_TY_NONE) {
    /* typed above */
  } else if (op == MS_U_NOT) {
    if (!body->quiet && not_bool(body, value)) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "not requires Bool, found %T; compare explicitly, e.g. not (x == 0)", value);
    }
    ty = body_primitive(body, MS_BUILTIN_Bool);
  } else if (op == MS_U_TRY) {
    body_check_try(body, expr, value);
    const MsTy opt = ms_ty_unwrap_nullable(types, value);
    ty = opt != MS_TY_NONE ? opt : ms_ty_unwrap_result(types, value);
  } else if (op == MS_U_BITNOT) {
    ty = bitwise_operand(body, expr, value, "~") ? value : MS_TY_NONE;
  } else if (typeset_ok(body, value, 0)) {
    ty = value;
    const MsBuiltin b = ms_ty_builtin(types, value);
    if (op == MS_U_NEG && b >= MS_BUILTIN_UInt8 && b <= MS_BUILTIN_UInt64 && !body->quiet) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "unary - is not defined for %T; subtract from zero with a wider signed type, e.g. 0 - x.to_int()", value);
    }
  } else if (!ms_ty_is_invalid(types, value) && !ms_ty_is(types, value, MS_BUILTIN_Never) && !body->quiet) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "unary %s requires a numeric operand, found %T", op == MS_U_NEG ? "-" : "+", value);
  }
  body_set_type(body, expr->id, ty);
  return ty;
}

/* An `==` operand whose own text may not settle its type: a list or map literal, or a bare case of a generic
 * alternative (`error(cause)`, `Empty`). It takes the type of the other operand. */
static bool takes_peer_type(Body *body, const MsExpr *e) {
  if (e->kind == MS_E_LIST || e->kind == MS_E_MAP) return true;
  if (e->kind == MS_E_MEMBER && e->u.member.left->kind == MS_E_NAME && body_find_local(body, e->u.member.left->u.sym) == NULL) {
    const MsSymbol *type = body_find_symbol(body, e->u.member.left->u.sym);
    const MsDef *named = type != NULL && type->kind == MS_SYMBOL_TYPE ? body_def(body, type->ty) : NULL;
    return named != NULL && named->variables.len != 0;
  }
  const MsExpr *name = e->kind == MS_E_CALL ? e->u.call.callee : e;
  MsTy owner = MS_TY_NONE;
  uint32_t index = 0;
  if (name->kind != MS_E_NAME || body_find_local(body, name->u.sym) != NULL || body_find_symbol(body, name->u.sym) != NULL ||
      !body_find_case(body, name->u.sym, MS_TY_NONE, NULL, &owner, &index)) return false;
  const MsDef *def = body_def(body, owner);
  return def != NULL && def->variables.len != 0;
}

/* What a peer-typed operand is checked against: a case of some enum beside a nullable compares with the payload. */
static MsTy peer_type(Body *body, const MsExpr *e, MsTy other) {
  const MsTy payload = ms_ty_unwrap_nullable(&body->program->types, other);
  const bool whole = payload == MS_TY_NONE || e->kind == MS_E_LIST || e->kind == MS_E_MAP || body_is_none_name(body, e);
  return whole ? other : payload;
}

static void operand_types(Body *body, const MsExpr *expr, MsTy expected, MsTy *left, MsTy *right) {
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  const MsExpr *l = expr->u.bin.left, *r = expr->u.bin.right;
  const MsTyTable *types = &body->program->types;
  expected = unwrap_opt_or_same(types, expected);
  if (op == MS_B_SHL || op == MS_B_SHR || op == MS_B_USHR) {
    *left = body_expr(body, l, literal_hint(body, l, expected));
    *right = body_expr(body, r, body_primitive(body, MS_BUILTIN_Int));
    return;
  }
  const MsTy hint = op >= MS_B_ADD ? literal_hint(body, l, expected) : MS_TY_NONE;
  const bool col_l = takes_peer_type(body, l), col_r = takes_peer_type(body, r);
  const bool eq = op == MS_B_EQ || op == MS_B_NE;
  if (hint != MS_TY_NONE && literal_hint(body, r, expected) != MS_TY_NONE) {
    *left = body_expr(body, l, hint);
    *right = body_expr(body, r, hint);
  } else if ((literal_tree(body, l) != 0 && literal_tree(body, r) == 0) ||
             (literal_tree(body, l) == 2 && literal_tree(body, r) != 2)) {
    *right = body_expr(body, r, MS_TY_NONE);
    *left = body_expr(body, l, literal_hint(body, l, *right));
  } else if (col_l && !col_r && eq) {
    *right = body_expr(body, r, MS_TY_NONE);
    *left = body_expr(body, l, peer_type(body, l, *right));
  } else {
    *left = body_expr(body, l, MS_TY_NONE);
    const MsTy lp = ms_ty_unwrap_nullable(types, *left);
    if (op == MS_B_OR && lp != MS_TY_NONE) { *right = body_expr(body, r, body_is_none_name(body, r) ? *left : ms_ty_unref(types, lp)); return; }
    const size_t narrow = body_narrow_mark(body);
    if (op == MS_B_AND || op == MS_B_OR) body_narrow(body, l, op == MS_B_AND);
    *right = body_expr(body, r, (eq && (lp != MS_TY_NONE || col_r)) ? peer_type(body, r, *left) : literal_hint(body, r, *left));
    body_narrow_reset(body, narrow);
    if (eq && col_l && body_has_foreign_variable(body, *left) && !ms_ty_has_invalid(types, *right) && !body_has_foreign_variable(body, *right)) {
      *left = body_expr(body, l, *right);
    }
  }
}

static MsTy ordering_type(Body *body, const MsExpr *expr, MsTy operand) {
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  const MsBuiltin b = ms_ty_builtin(&body->program->types, operand);
  const MsExpr *zero = expr->u.bin.right;
  if (!body->quiet && (op == MS_B_LT || op == MS_B_GE) && b >= MS_BUILTIN_UInt8 && b <= MS_BUILTIN_UInt64 &&
      zero->kind == MS_E_NUMBER) {
    const MsSpan text = ms_names_span(body->program->names, zero->u.sym);
    if (text.len == 1 && text.ptr[0] == '0') {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "comparing %T with 0 is always %s; an unsigned value is never negative%s", operand,
                       op == MS_B_LT ? "false" : "true",
                       op == MS_B_LT ? ", so remove the check" : "; a countdown loop needs `while i > 0 { i -= 1 ... }`");
    }
  }
  MsCheckProgram *program = body->program;
  const MsSymbolId sym = resolver_prelude_symbol(program, ms_names_intern(program->names, ms_span_of_text("Comparable")));
  const MsTy comp = sym != 0 ? program->symbols.ptr[sym].ty : MS_TY_NONE;
  if (!ms_ty_is_invalid(&program->types, operand) && comp != MS_TY_NONE &&
      !ms_ty_is(&program->types, operand, MS_BUILTIN_Never) && !typeset_ok(body, operand, 0) &&
      !ms_check_implements(program, operand, comp) && !body->quiet) {
    const MsTyKind kind = ms_ty_kind(&program->types, operand);
    if (kind == MS_TY_VARIABLE) {
      ms_check_reportf(program, body->module, expr->pos, MS_CHECK_TYPE,
                       "ordering requires Comparable operands; %T has no order; bound it where it is declared, as in `[%T Comparable]`",
                       operand, operand);
    } else if ((kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE) &&
               ms_ty_builtin(&program->types, operand) == MS_BUILTIN_NONE) {
      ms_check_reportf(program, body->module, expr->pos, MS_CHECK_TYPE,
                       "ordering requires Comparable operands; %T has no order; compare a field that has one, or give it 'fn %T.compare(other %T) Int'",
                       operand, operand, operand);
    } else {
      ms_check_reportf(program, body->module, expr->pos, MS_CHECK_TYPE,
                       "ordering requires Comparable operands; %T has no order; compare values that have one, such as numbers or text", operand);
    }
  }
  return body_primitive(body, MS_BUILTIN_Bool);
}

static MsTy none_comparison(Body *body, const MsExpr *expr) {
  const bool nl = body_is_none_name(body, expr->u.bin.left);
  const MsExpr *other = nl ? expr->u.bin.right : expr->u.bin.left, *nothing = nl ? expr->u.bin.left : expr->u.bin.right;
  const MsLocal *found = other->kind == MS_E_NAME ? body_find_local(body, other->u.sym) : NULL;
  MsLocal *narrowed = found != NULL ? &body->locals.ptr[found - body->locals.ptr] : NULL;
  const MsTy held = narrowed != NULL ? narrowed->narrowed : MS_TY_NONE;
  if (narrowed != NULL) narrowed->narrowed = MS_TY_NONE;
  const MsTy ty = body_expr(body, other, MS_TY_NONE);
  if (narrowed != NULL) narrowed->narrowed = held;
  if (ms_ty_unwrap_nullable(&body->program->types, ty) != MS_TY_NONE) body_expr(body, nothing, ty);
  else if (!ms_ty_is_invalid(&body->program->types, ty) && !body->quiet) {
    ms_check_report(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                    ms_string_from_span(ms_span_of_text("null has no type of its own here; compare a nullable with `x == null`, or compare plain values with each other, e.g. x == 3")));
  }
  return body_primitive(body, MS_BUILTIN_Bool);
}

MsTy body_binary(Body *body, const MsExpr *expr, MsTy expected) {
  const MsBinaryOp op = (MsBinaryOp)expr->op;
  const MsTyTable *types = &body->program->types;
  if ((op == MS_B_EQ || op == MS_B_NE) &&
      (body_is_none_name(body, expr->u.bin.left) || body_is_none_name(body, expr->u.bin.right))) {
    const MsTy ty = none_comparison(body, expr);
    body_set_type(body, expr->id, ty);
    return ty;
  }
  MsTy left = MS_TY_NONE, right = MS_TY_NONE;
  operand_types(body, expr, expected, &left, &right);
  const MsTy payload = ms_ty_unwrap_nullable(types, left);
  const bool cmp = op >= MS_B_EQ && op <= MS_B_GE;
  MsTy ty = MS_TY_NONE;
  if (op == MS_B_OR && payload != MS_TY_NONE) {
    /* A nullable that holds a borrow is read like one that holds the value: the default is a plain value. */
    if (right == payload || right == left || (right != MS_TY_NONE && right == ms_ty_unref(types, payload))) ty = right;
    else {
      if (!ms_ty_is_invalid(types, right) && !ms_ty_is(types, right, MS_BUILTIN_Never) && !body->quiet) {
        ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                         "`or` on %T needs %T or %T on the right, found %T", left, payload, left, right);
      }
      ty = payload;
    }
  } else if (op == MS_B_OR && !ms_ty_is_invalid(types, left) && left == right && !ms_ty_is(types, left, MS_BUILTIN_Bool) &&
             body_redundant_or(body, expr)) {
    ty = left;
  } else if (op == MS_B_OR && ms_ty_is_invalid(types, left) && !ms_ty_is(types, right, MS_BUILTIN_NONE) &&
             ms_ty_is(types, right, MS_BUILTIN_Never)) {
    ty = MS_TY_NONE;
  } else if (op == MS_B_AND || op == MS_B_OR) {
    check_logical(body, expr, left, right);
    ty = body_primitive(body, MS_BUILTIN_Bool);
  } else if (ms_ty_is_invalid(types, left) || ms_ty_is_invalid(types, right)) {
    ty = cmp ? body_primitive(body, MS_BUILTIN_Bool) : MS_TY_NONE;
  } else if ((ms_ty_is(types, left, MS_BUILTIN_Simd) || ms_ty_is(types, right, MS_BUILTIN_Simd)) &&
             (ty = body_simd_binary(body, expr, left, right)) != MS_TY_NONE) {
    /* typed above */
  } else if (op == MS_B_SHL || op == MS_B_SHR || op == MS_B_USHR) {
    const char *sym = ms_binary_str(op);
    if (bitwise_operand(body, expr, left, sym)) {
      if (!ms_ty_is_invalid(types, right) && !ms_ty_is(types, right, MS_BUILTIN_Int) && !body->quiet) {
        ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                         "the count of a '%s' shift is an Int, found %T; convert the count to an Int first", sym, right);
      }
      ty = left;
    }
  } else if (body_report_operand_mismatch(body, expr, left, right)) {
    ty = cmp ? body_primitive(body, MS_BUILTIN_Bool) : MS_TY_NONE;
  } else if (op == MS_B_BITAND || op == MS_B_BITOR || op == MS_B_BITXOR) {
    const char *sym = ms_binary_str(op);
    ty = bitwise_operand(body, expr, left, sym) && bitwise_operand(body, expr, right, sym) ? left : MS_TY_NONE;
  } else if (op == MS_B_EQ || op == MS_B_NE) {
    const MsTy lp = ms_ty_unwrap_nullable(types, left), rp = ms_ty_unwrap_nullable(types, right);
    if (lp != MS_TY_NONE && rp == MS_TY_NONE && right == lp) {
      ms_facts_add_conversion(body->facts, &(MsConversion){expr->u.bin.right->id, MS_CONV_OPTIONAL_WRAP, right, left});
    } else if (rp != MS_TY_NONE && lp == MS_TY_NONE && left == rp) {
      ms_facts_add_conversion(body->facts, &(MsConversion){expr->u.bin.left->id, MS_CONV_OPTIONAL_WRAP, left, right});
    }
    const MsTy common = rp != MS_TY_NONE && lp == MS_TY_NONE ? right : left;
    if (!body->quiet && body_has_foreign_variable(body, common)) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(3080, 1),
                       "cannot infer the type of these operands: %T leaves a type parameter open; bind one side to a name with its full type first", common);
    } else if (!ms_ty_is_invalid(types, common) && !body->quiet && !ms_check_property(body->program, common, MS_PROPERTY_EQUAL)) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "equality requires Equal operands; %T has no equality, so give it 'fn %T.equals(other: %T) Bool' or compare fields",
                       common, common, common);
    }
    ty = body_primitive(body, MS_BUILTIN_Bool);
  } else if (cmp) {
    ty = ordering_type(body, expr, ms_ty_is(types, left, MS_BUILTIN_Never) ? right : left);
  } else {
    const bool text = ms_ty_is(types, left, MS_BUILTIN_String);
    const bool span = ms_ty_is(types, left, MS_BUILTIN_Duration) && (op == MS_B_ADD || op == MS_B_SUB);
    if (left != right || !(typeset_ok(body, left, 0) || (text && op == MS_B_ADD) || span)) {
      if (!ms_ty_has_invalid(types, left) && !ms_ty_has_invalid(types, right) && !body->quiet) {
        ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE, "arithmetic requires numeric operands");
      }
      ty = left == right ? left : MS_TY_NONE;
    } else {
      const MsBuiltin b = ms_ty_builtin(types, left);
      if (op == MS_B_REM && (ms_builtin_is_float(b) || b == MS_BUILTIN_Decimal) && !body->quiet) {
        ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                         "remainder requires integer operands, found %T; convert to Int or use math functions", left);
      }
      ty = left;
      check_constant_arithmetic(body, expr, ty);
    }
  }
  body_set_type(body, expr->id, ty);
  return ty;
}

/* ---- Simd operators (formerly exprs_simd.c) ---- */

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

static bool simd_lanes_allow(Body *body, MsTy vec, const char *method) {
  MsMethodMatchList found = {0};
  ms_check_find_method(body->program, vec, ms_names_intern(body->program->names, ms_span_of_text(method)), &found);
  const bool ok = found.len != 0;
  ms_method_match_list_free(&found);
  return ok;
}

static void simd_report_missing(Body *body, const MsExpr *expr, const char *spelled, const char *method, MsTy vec) {
  const MsTyTable *types = &body->program->types;
  const bool open = ms_ty_kind(types, ms_ty_args(types, vec)[0]) == MS_TY_VARIABLE;
  ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                   open ? "`%s` is the vector method `%s`, and the lane type of %T is not bounded to the types `%s` takes; bound the type parameter with the type set `ms search Simd.%s` shows, imported from \"@std/intrinsics.ms\", as in `fn f[T SimdNumber, N]`"
                        : "`%s` is the vector method `%s`, which %T does not have: see `ms search Simd.%s` for the lane types it takes",
                   spelled, method, vec, method, method);
}

static MsTy body_simd_binary(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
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
  const MsTy mask_args[2] = {body_primitive(body, MS_BUILTIN_Bool), ms_ty_args(types, vec)[1]};
  const MsName name = ms_ty_row(types, vec)->name;
  const MsTy result = op >= MS_B_EQ && op <= MS_B_GE
                          ? ms_ty_intern(&body->program->types, &(MsTyDesc){.name = name, .id = name, .kind = MS_TY_TYPE, .builtin = MS_BUILTIN_Simd, .args = mask_args, .arg_count = 2})
                          : vec;
  if (left != right) {
    if (!ms_ty_has_invalid(types, left) && !ms_ty_has_invalid(types, right) && !body->quiet) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "a vector operator takes two vectors of one type, found %T and %T; fill a vector with `Simd[T, N](fill: x)` for a single value", left, right);
    }
  } else if (!simd_lanes_allow(body, vec, method) && !body->quiet) {
    simd_report_missing(body, expr, ms_binary_str(op), method, vec);
  }
  return result;
}

static MsTy body_simd_unary(Body *body, const MsExpr *expr, MsTy value) {
  const MsUnaryOp op = (MsUnaryOp)expr->op;
  const char *method = ms_simd_unary_method(op);
  if (method == NULL) return MS_TY_NONE;
  const MsTyTable *types = &body->program->types;
  if (op == MS_U_NOT && ms_ty_builtin(types, ms_ty_args(types, value)[0]) != MS_BUILTIN_Bool) {
    if (!body->quiet) ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE, "not requires Bool lanes, found %T; flip the bits of integer lanes with `~`", value);
    return value;
  }
  if (!simd_lanes_allow(body, value, method) && !body->quiet) simd_report_missing(body, expr, "the unary operator", method, value);
  return value;
}
