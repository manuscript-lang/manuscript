/* compiler/check/exprs_ops.c: literals, text interpolation, constant folding, and unary/binary operators. */
#include "base/decimal_parse.h"
#include "base/strbuild.h"
#include "base/wide.h"
#include "compiler/check/check_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"
#include <stdarg.h>

typedef __int128 Wide;
typedef struct Range { Wide low, high; } Range;
typedef enum NumberKind { NUMBER_INT, NUMBER_FLOAT, NUMBER_DECIMAL, NUMBER_BYTE } NumberKind;

static MsTy body_simd_binary(Body *body, const MsExpr *expr, MsTy left, MsTy right);
static MsTy body_simd_unary(Body *body, const MsExpr *expr, MsTy value);

static bool is_sized_int(const Body *b, MsTy ty) { const MsBuiltin k = ms_ty_builtin(&b->program->types, ty); return ms_builtin_is_int(k) && k != MS_BUILTIN_Int; }
static bool is_sized_float(const Body *b, MsTy ty) { const MsBuiltin k = ms_ty_builtin(&b->program->types, ty); return ms_builtin_is_float(k) && k != MS_BUILTIN_Float; }
static bool is_numeric_builtin(MsBuiltin b) { return ms_builtin_is_int(b) || ms_builtin_is_float(b) || b == MS_BUILTIN_BigInt || b == MS_BUILTIN_Decimal; }
static MsTy unwrap_opt_or_same(const MsTyTable *t, MsTy ty) { const MsTy in = ms_ty_unwrap_nullable(t, ty); return in != MS_TY_NONE ? in : ty; }
static bool not_bool(const Body *b, MsTy ty) {
  const MsTyTable *t = &b->program->types;
  return !ms_ty_is_invalid(t, ty) && !ms_ty_is(t, ty, MS_BUILTIN_Bool) && !ms_ty_is(t, ty, MS_BUILTIN_Never) && !ms_ty_has_variable(t, ty);
}

/* mode 0: any numeric typeset bound; mode 1: int/float with >=1 int; mode 2: all float */
static bool typeset_ok(const Body *body, MsTy ty, int mode) {
  MsTyTable *t = &body->program->types;
  if (ms_ty_kind(t, ty) != MS_TY_VARIABLE) return mode == 0 && is_numeric_builtin(ms_ty_builtin(t, ty));
  const MsTyVariable *rec = ms_ty_variable(t, ty);
  for (size_t i = 0; rec != NULL && i < rec->bounds.len; i++) {
    const MsTy bound = rec->bounds.ptr[i];
    if (!ms_ty_is(t, bound, MS_BUILTIN_TypeSet) || ms_ty_arg_count(t, bound) == 0) continue;
    bool all = true, has_int = false;
    for (size_t at = 0; all && at < ms_ty_arg_count(t, bound); at++) {
      const MsBuiltin m = ms_ty_builtin(t, ms_ty_args(t, bound)[at]);
      has_int = has_int || ms_builtin_is_int(m);
      all = mode == 0 ? is_numeric_builtin(m) : mode == 1 ? (ms_builtin_is_int(m) || ms_builtin_is_float(m)) : ms_builtin_is_float(m);
    }
    if (all && (mode != 1 || has_int)) return true;
  }
  return false;
}

static void check_logical(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsTyTable *t = &body->program->types;
  if (body->quiet || ms_ty_is_invalid(t, left) || ms_ty_is_invalid(t, right) || (!not_bool(body, left) && !not_bool(body, right))) return;
  MsExpr *base = NULL, *key = NULL;
  const bool idx = expr->op == MS_B_OR && ms_expr_index(expr->u.bin.left, &base, &key);
  const char *advice = (idx && ms_ty_is(t, ms_facts_type(body->facts, base->id), MS_BUILTIN_Map)) ? "; `m[key]` faults on a missing key: write `m.get_or(key, default)` for a fallback"
                     : (idx && ms_ty_is(t, ms_facts_type(body->facts, base->id), MS_BUILTIN_List)) ? "; `xs[i]` faults out of range: write `xs.get_or(i, default)` for a fallback"
                     : (expr->op == MS_B_OR && ms_ty_is(t, left, MS_BUILTIN_Result)) ? "; `or` gives a default only to a nullable: write `.get_or(default)` on a Result, or `?` to pass its error on"
                     : "; compare explicitly, e.g. x != 0";
  body_reportf(body, expr->pos, MS_CHECK_TYPE, "logical operands require Bool, found %T and %T%s", left, right, advice);
}

static bool int_range(const Body *body, MsTy ty, Range *out) {
  const MsBuiltin b = ms_ty_builtin(&body->program->types, ty);
  if (!ms_builtin_is_int(b)) return false;
  const unsigned bits = (b == MS_BUILTIN_Int8 || b == MS_BUILTIN_UInt8) ? 8 : (b == MS_BUILTIN_Int16 || b == MS_BUILTIN_UInt16) ? 16 : (b == MS_BUILTIN_Int32 || b == MS_BUILTIN_UInt32) ? 32 : 64;
  const bool u = b >= MS_BUILTIN_UInt8 && b <= MS_BUILTIN_UInt64;
  out->low = u ? 0 : -((Wide)1 << (bits - 1));
  out->high = u ? ((Wide)1 << bits) - 1 : ((Wide)1 << (bits - 1)) - 1;
  return true;
}

static bool literal_value(MsSpan text, Wide *out) {
  uint8_t byte_val = 0;
  if (ms_decode_byte_literal(text, &byte_val)) { *out = (Wide)byte_val; return true; }
  unsigned base = 10; size_t at = 0;
  if (text.len > 2 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b')) { base = text.ptr[1] == 'x' ? 16 : 2; at = 2; }
  Wide value = 0;
  for (; at < text.len; at++) {
    const char c = (char)text.ptr[at];
    if (c == '_') continue;
    const int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
    if (d < 0 || (unsigned)d >= base || !ms_i128_mul(value, (Wide)base, &value) || __builtin_add_overflow(value, (Wide)d, &value)) return false;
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
  if (expr->kind == MS_E_NUMBER) return literal_value(ms_check_span(body->program, expr->u.sym), out) && *out >= range.low && *out <= range.high;
  if (expr->kind == MS_E_UNARY && (expr->op == MS_U_NEG || expr->op == MS_U_PLUS)) {
    if (!fold_wide(body, expr->u.bin.left, range, &a)) return false;
    *out = expr->op == MS_U_NEG ? -a : a;
    return *out >= range.low && *out <= range.high;
  }
  if (expr->kind != MS_E_BINARY || expr->op < MS_B_ADD || !fold_wide(body, expr->u.bin.left, range, &a) || !fold_wide(body, expr->u.bin.right, range, &b)) return false;
  return fold_apply((MsBinaryOp)expr->op, a, b, out) && *out >= range.low && *out <= range.high;
}

static void append_wide(MsStrBuild *out, Wide value) {
  char digits[48]; size_t at = sizeof digits;
  unsigned __int128 mag = value < 0 ? -(unsigned __int128)value : (unsigned __int128)value;
  do { digits[--at] = (char)('0' + (int)(mag % 10)); mag /= 10; } while (mag != 0);
  if (value < 0) ms_strbuild_append_byte(out, '-');
  ms_strbuild_append(out, (MsSpan){(const uint8_t *)digits + at, sizeof digits - at});
}

static void check_literal_range(Body *body, const MsExpr *number, bool negated, MsTy ty) {
  Range range = {0}; Wide value = 0;
  const MsSpan text = ms_check_span(body->program, number->u.sym);
  if (body->quiet || ms_ty_is(&body->program->types, ty, MS_BUILTIN_Int) || !int_range(body, ty, &range)) return;
  if (literal_value(text, &value)) {
    const Wide sv = negated ? -value : value;
    if (sv >= range.low && sv <= range.high) return;
  }
  MsStrBuild out = ms_strbuild_new();
  ms_check_appendf(body->program, &out, "literal %s%S is out of range for %T; use a value between ", negated ? "-" : "", text, ty);
  append_wide(&out, range.low); ms_strbuild_append_text(&out, " and "); append_wide(&out, range.high);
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
  Range range = {0}; Wide value = 0;
  if (body->quiet || list->kind != MS_E_LIST || !int_range(body, body_primitive(body, MS_BUILTIN_Int), &range) || !fold_wide(body, index, range, &value)) return;
  const Wide length = (Wide)list->u.list.len;
  if (value >= 0 && value < length) return;
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "index "); append_wide(&text, value);
  ms_strbuild_append_text(&text, " is outside this list literal of "); append_wide(&text, length);
  ms_strbuild_append_text(&text, " element(s) and always faults");
  ms_check_report(body->program, body->module, expr->pos, MS_CODE(3070, 0), ms_strbuild_finish(&text));
}

static void check_constant_arithmetic(Body *body, const MsExpr *expr, MsTy ty) {
  Range range = {0}; const MsBinaryOp op = (MsBinaryOp)expr->op;
  if (body->quiet || !int_range(body, ty, &range) || op < MS_B_ADD || op > MS_B_REM) return;
  Wide a = 0, b = 0, div = 1, val = 0;
  if ((op == MS_B_DIV || op == MS_B_REM) && fold_wide(body, expr->u.bin.right, range, &div) && div == 0) {
    body_reportf(body, expr->pos, MS_CODE(3000, 7), "division by zero always faults; guard the divisor or use a nonzero constant");
    return;
  }
  if (!fold_wide(body, expr->u.bin.left, range, &a) || !fold_wide(body, expr->u.bin.right, range, &b) || !fold_apply(op, a, b, &val) || (val >= range.low && val <= range.high)) return;
  MsStrBuild text = ms_strbuild_new();
  append_wide(&text, a); ms_check_appendf(body->program, &text, " %s ", ms_binary_str(op)); append_wide(&text, b);
  ms_check_appendf(body->program, &text, " overflows %T and always faults; use a smaller value or a wider type such as BigInt", ty);
  ms_check_report(body->program, body->module, expr->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static NumberKind number_kind(MsSpan text) {
  if (text.len >= 4 && text.ptr[0] == 'b' && text.ptr[1] == '\'') return NUMBER_BYTE;
  if (text.len > 1 && text.ptr[0] == '0' && (text.ptr[1] == 'x' || text.ptr[1] == 'b')) return NUMBER_INT;
  if (text.len > 0 && text.ptr[text.len - 1] == 'd') return NUMBER_DECIMAL;
  for (size_t i = 0; i < text.len; i++) if (text.ptr[i] == '.' || text.ptr[i] == 'e' || text.ptr[i] == 'E') return NUMBER_FLOAT;
  return NUMBER_INT;
}

static void report_missing_decimal(Body *body, const MsExpr *expr) {
  MsCheckProgram *program = body->program;
  if (body->quiet) return;
  for (size_t i = 0; i < program->diagnostics.len; i++) {
    const MsCheckDiag *d = &program->diagnostics.ptr[i]; const MsSpan msg = ms_string_span(&d->message);
    if (d->module == body->module && (ms_span_starts_with_text(msg, "Decimal literal requires") || ms_span_starts_with_text(msg, "unknown type Decimal") || ms_span_starts_with_text(msg, "unknown binding Decimal"))) return;
  }
  body_reportf(body, expr->pos, MS_CODE(2002, 0), "Decimal literal requires the canonical Decimal import; add: import Decimal from \"@std/math/decimal.ms\"");
  const MsPos start = {.offset = 0, .line = 1, .column = 1};
  ms_check_attach_fix(program, start, start, ms_string_from_span(ms_span_of_text("import Decimal from \"@std/math/decimal.ms\"\n")));
}

static bool decimal_exact(MsSpan text) {
  MsStrBuild digits = ms_strbuild_new();
  for (size_t i = 0; i < text.len; i++) if (text.ptr[i] != '_') ms_strbuild_append_byte(&digits, text.ptr[i]);
  MsDecimal value; const bool exact = ms_decimal_parse(ms_strbuild_span(&digits), &value);
  ms_strbuild_free(&digits);
  return exact;
}

static MsTy number_type(Body *body, const MsExpr *expr, MsTy expected, bool negated) {
  expected = unwrap_opt_or_same(&body->program->types, expected);
  const MsSpan text = ms_check_span(body->program, expr->u.sym);
  const NumberKind kind = number_kind(text);
  if (kind == NUMBER_BYTE) return body_primitive(body, MS_BUILTIN_UInt8);
  if (kind == NUMBER_DECIMAL) {
    if (!body->quiet && !decimal_exact(text)) body_reportf(body, expr->pos, MS_CODE(3070, 0), "Decimal literal is not exact; use at most 34 significant digits and an exponent within -6176..6144");
    const MsSymbol *dec = body_find_symbol(body, ms_check_intern(body->program, "Decimal"));
    if (dec != NULL && dec->module >= body->program->user_modules) return dec->ty;
    report_missing_decimal(body, expr);
    return body_std_type(body, "Decimal", NULL, 0);
  }
  if (kind == NUMBER_FLOAT) {
    const MsTy sized = is_sized_float(body, expected) ? expected : MS_TY_NONE;
    if (!body->quiet && text.len != 0) {
      MsStrBuild clean = ms_strbuild_new();
      for (size_t i = 0; i < text.len; i++) if (text.ptr[i] != '_') ms_strbuild_append_byte(&clean, text.ptr[i]);
      const bool narrow = sized != MS_TY_NONE && ms_ty_is(&body->program->types, sized, MS_BUILTIN_Float32);
      ms_strbuild_append_byte(&clean, '\0');
      const bool finite = narrow ? isfinite(strtof((const char *)clean.bytes.ptr, NULL)) : isfinite(strtod((const char *)clean.bytes.ptr, NULL));
      ms_strbuild_free(&clean);
      if (!finite) {
        body_reportf(body, expr->pos, MS_CODE(3070, 0), "%s", narrow ? "Float literal is outside finite binary32 range; use a smaller magnitude (about 3.4e38 at most)"
                                                                     : "Float literal is outside finite binary64 range; use a smaller magnitude (about 1.8e308 at most)");
      }
    }
    return sized != MS_TY_NONE || typeset_ok(body, expected, 2) ? expected : body_primitive(body, MS_BUILTIN_Float);
  }
  if (is_sized_int(body, expected)) { check_literal_range(body, expr, negated, expected); return expected; }
  if (typeset_ok(body, expected, 1)) return expected;
  Wide value = 0;
  if (!body->quiet && !(literal_value(text, &value) && (value <= (Wide)INT64_MAX || (negated && value == (Wide)INT64_MAX + 1)))) {
    body_reportf(body, expr->pos, MS_CODE(3070, 0), "Int literal is outside signed 64-bit range; use a value between -9223372036854775808 and 9223372036854775807, or BigInt");
  }
  return body_primitive(body, MS_BUILTIN_Int);
}

void body_report_decimal_literals(Body *body, const MsExpr *expr) {
  if (expr == NULL) return;
  if (expr->kind == MS_E_NUMBER && number_kind(ms_check_span(body->program, expr->u.sym)) == NUMBER_DECIMAL) {
    const MsSymbol *dec = body_find_symbol(body, ms_check_intern(body->program, "Decimal"));
    if (dec == NULL || dec->module < body->program->user_modules) report_missing_decimal(body, expr);
  } else if (expr->kind == MS_E_LIST) {
    for (uint32_t i = 0; i < expr->u.list.len; i++) body_report_decimal_literals(body, expr->u.list.ptr[i]);
  } else if (expr->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < expr->u.map.len; i++) { body_report_decimal_literals(body, expr->u.map.ptr[i].key); body_report_decimal_literals(body, expr->u.map.ptr[i].value); }
  } else if (expr->kind == MS_E_UNARY) body_report_decimal_literals(body, expr->u.bin.left);
  else if (expr->kind == MS_E_BINARY) { body_report_decimal_literals(body, expr->u.bin.left); body_report_decimal_literals(body, expr->u.bin.right); }
}

MsTy body_literal(Body *body, const MsExpr *expr, MsTy expected) {
  MsTy ty = MS_TY_NONE;
  if (expr->kind == MS_E_NUMBER) ty = number_type(body, expr, expected, false);
  else if (expr->kind == MS_E_BOOL) ty = body_primitive(body, MS_BUILTIN_Bool);
  else if (expr->kind == MS_E_VOID) ty = body_primitive(body, MS_BUILTIN_Void);
  else if (expr->kind == MS_E_TEXT) {
    for (uint32_t i = 0; i < expr->u.text.len; i++) if (expr->u.text.ptr[i].expr != NULL) (void)body_expr(body, expr->u.text.ptr[i].expr, MS_TY_NONE);
    ty = body_primitive(body, MS_BUILTIN_String);
  }
  body_set_type(body, expr->id, ty);
  return ty;
}

static int literal_tree(const Body *body, const MsExpr *expr) {
  if (expr->kind == MS_E_NUMBER) { const NumberKind k = number_kind(ms_check_span(body->program, expr->u.sym)); return k == NUMBER_INT ? 1 : k == NUMBER_FLOAT ? 2 : 0; }
  if (expr->kind == MS_E_UNARY && (expr->op == MS_U_NEG || expr->op == MS_U_PLUS)) return literal_tree(body, expr->u.bin.left);
  if (expr->kind != MS_E_BINARY || expr->op < MS_B_ADD) return 0;
  const int l = literal_tree(body, expr->u.bin.left), r = literal_tree(body, expr->u.bin.right);
  return l == 0 || r == 0 ? 0 : (l > r ? l : r);
}

MsTy body_c_literal_type(Body *body, const MsExpr *expr) {
  const int k = literal_tree(body, expr);
  return k == 1 ? body_primitive(body, MS_BUILTIN_Int32) : k == 2 ? body_primitive(body, MS_BUILTIN_Float64) : MS_TY_NONE;
}

static MsTy literal_hint(const Body *body, const MsExpr *expr, MsTy other) {
  const int k = literal_tree(body, expr);
  return ((k == 1 && (is_sized_int(body, other) || typeset_ok(body, other, 1))) ||
          (k == 2 && (is_sized_float(body, other) || typeset_ok(body, other, 2)))) ? other : MS_TY_NONE;
}

static bool bitwise_operand(Body *body, const MsExpr *expr, MsTy operand, const char *symbol) {
  const MsTyTable *t = &body->program->types;
  if (operand != MS_TY_NONE && ms_builtin_is_int(ms_ty_builtin(t, operand))) return true;
  if (!ms_ty_is_invalid(t, operand) && !ms_ty_is(t, operand, MS_BUILTIN_Never) && !body->quiet) {
    body_reportf(body, expr->pos, MS_CHECK_TYPE, "bitwise %s requires integer operands, found %T; Float, Decimal and BigInt have no bitwise operators", symbol, operand);
  }
  return false;
}

MsTy body_unary(Body *body, const MsExpr *expr, MsTy expected) {
  const MsUnaryOp op = (MsUnaryOp)expr->op; const MsExpr *operand = expr->u.bin.left; const MsTyTable *t = &body->program->types;
  MsTy ty = MS_TY_NONE;
  if (op == MS_U_NEG && operand->kind == MS_E_NUMBER) {
    const NumberKind nk = number_kind(ms_check_span(body->program, operand->u.sym));
    if (nk != NUMBER_DECIMAL && nk != NUMBER_BYTE) {
      ty = number_type(body, operand, expected, true);
      body_set_type(body, operand->id, ty); body_set_type(body, expr->id, ty);
      return ty;
    }
  }
  const MsTy hint = (op == MS_U_NEG || op == MS_U_PLUS || op == MS_U_BITNOT) ? literal_hint(body, operand, unwrap_opt_or_same(t, expected)) : MS_TY_NONE;
  const MsTy value = body_expr(body, operand, hint);
  if (ms_ty_is(t, value, MS_BUILTIN_Simd) && (ty = body_simd_unary(body, expr, value)) != MS_TY_NONE) { /* typed above */ }
  else if (op == MS_U_NOT) {
    if (!body->quiet && not_bool(body, value)) body_reportf(body, expr->pos, MS_CHECK_TYPE, "not requires Bool, found %T; compare explicitly, e.g. not (x == 0)", value);
    ty = body_primitive(body, MS_BUILTIN_Bool);
  } else if (op == MS_U_TRY) {
    body_check_try(body, expr, value);
    const MsTy opt = ms_ty_unwrap_nullable(t, value);
    ty = opt != MS_TY_NONE ? opt : ms_ty_unwrap_result(t, value);
  } else if (op == MS_U_BITNOT) ty = bitwise_operand(body, expr, value, "~") ? value : MS_TY_NONE;
  else if (typeset_ok(body, value, 0)) {
    ty = value;
    const MsBuiltin b = ms_ty_builtin(t, value);
    if (op == MS_U_NEG && b >= MS_BUILTIN_UInt8 && b <= MS_BUILTIN_UInt64 && !body->quiet) {
      body_reportf(body, expr->pos, MS_CHECK_TYPE, "unary - is not defined for %T; subtract from zero with a wider signed type, e.g. 0 - x.to_int()", value);
    }
  } else if (!ms_ty_is_invalid(t, value) && !ms_ty_is(t, value, MS_BUILTIN_Never) && !body->quiet) {
    body_reportf(body, expr->pos, MS_CHECK_TYPE, "unary %s requires a numeric operand, found %T", op == MS_U_NEG ? "-" : "+", value);
  }
  body_set_type(body, expr->id, ty);
  return ty;
}

static bool takes_peer_type(Body *body, const MsExpr *e) {
  if (e->kind == MS_E_LIST || e->kind == MS_E_MAP) return true;
  if (e->kind == MS_E_MEMBER && e->u.member.left->kind == MS_E_NAME && body_find_local(body, e->u.member.left->u.sym) == NULL) {
    const MsSymbol *type = body_find_symbol(body, e->u.member.left->u.sym);
    const MsDef *named = type != NULL && type->kind == MS_SYMBOL_TYPE ? body_def(body, type->ty) : NULL;
    return named != NULL && named->variables.len != 0;
  }
  const MsExpr *name = e->kind == MS_E_CALL ? e->u.call.callee : e;
  MsTy owner = MS_TY_NONE; uint32_t index = 0;
  if (name->kind != MS_E_NAME || body_find_local(body, name->u.sym) != NULL || body_find_symbol(body, name->u.sym) != NULL || !body_find_case(body, name->u.sym, MS_TY_NONE, NULL, &owner, &index)) return false;
  const MsDef *def = body_def(body, owner);
  return def != NULL && def->variables.len != 0;
}

static MsTy peer_type(Body *body, const MsExpr *e, MsTy other) {
  const MsTy payload = ms_ty_unwrap_nullable(&body->program->types, other);
  return payload == MS_TY_NONE || e->kind == MS_E_LIST || e->kind == MS_E_MAP || body_is_none_name(body, e) ? other : payload;
}

static void operand_types(Body *body, const MsExpr *expr, MsTy expected, MsTy *left, MsTy *right) {
  const MsBinaryOp op = (MsBinaryOp)expr->op; const MsExpr *l = expr->u.bin.left, *r = expr->u.bin.right; const MsTyTable *t = &body->program->types;
  expected = unwrap_opt_or_same(t, expected);
  if (op == MS_B_SHL || op == MS_B_SHR || op == MS_B_USHR) { *left = body_expr(body, l, literal_hint(body, l, expected)); *right = body_expr(body, r, body_primitive(body, MS_BUILTIN_Int)); return; }
  const MsTy hint = op >= MS_B_ADD ? literal_hint(body, l, expected) : MS_TY_NONE;
  const bool col_l = takes_peer_type(body, l), col_r = takes_peer_type(body, r), eq = op == MS_B_EQ || op == MS_B_NE;
  if (hint != MS_TY_NONE && literal_hint(body, r, expected) != MS_TY_NONE) { *left = body_expr(body, l, hint); *right = body_expr(body, r, hint); }
  else if ((literal_tree(body, l) != 0 && literal_tree(body, r) == 0) || (literal_tree(body, l) == 2 && literal_tree(body, r) != 2)) { *right = body_expr(body, r, MS_TY_NONE); *left = body_expr(body, l, literal_hint(body, l, *right)); }
  else if (col_l && !col_r && eq) { *right = body_expr(body, r, MS_TY_NONE); *left = body_expr(body, l, peer_type(body, l, *right)); }
  else {
    *left = body_expr(body, l, MS_TY_NONE);
    const MsTy lp = ms_ty_unwrap_nullable(t, *left);
    if (op == MS_B_OR && lp != MS_TY_NONE) { *right = body_expr(body, r, body_is_none_name(body, r) ? *left : ms_ty_unref(t, lp)); return; }
    const size_t narrow = body_narrow_mark(body);
    if (op == MS_B_AND || op == MS_B_OR) body_narrow(body, l, op == MS_B_AND);
    *right = body_expr(body, r, (eq && (lp != MS_TY_NONE || col_r)) ? peer_type(body, r, *left) : literal_hint(body, r, *left));
    body_narrow_reset(body, narrow);
    if (eq && col_l && body_has_foreign_variable(body, *left) && !ms_ty_has_invalid(t, *right) && !body_has_foreign_variable(body, *right)) *left = body_expr(body, l, *right);
  }
}

static MsTy ordering_type(Body *body, const MsExpr *expr, MsTy operand) {
  const MsBinaryOp op = (MsBinaryOp)expr->op; const MsBuiltin b = ms_ty_builtin(&body->program->types, operand); const MsExpr *zero = expr->u.bin.right;
  if (!body->quiet && (op == MS_B_LT || op == MS_B_GE) && b >= MS_BUILTIN_UInt8 && b <= MS_BUILTIN_UInt64 && zero->kind == MS_E_NUMBER && ms_check_name_is(body->program, zero->u.sym, "0")) {
    body_reportf(body, expr->pos, MS_CHECK_TYPE, "comparing %T with 0 is always %s; an unsigned value is never negative%s", operand, op == MS_B_LT ? "false" : "true",
                 op == MS_B_LT ? ", so remove the check" : "; a countdown loop needs `while i > 0 { i -= 1 ... }`");
  }
  MsCheckProgram *program = body->program;
  const MsSymbolId sym = resolver_prelude_symbol(program, ms_check_intern(program, "Comparable"));
  const MsTy comp = sym != 0 ? program->symbols.ptr[sym].ty : MS_TY_NONE;
  if (!ms_ty_is_invalid(&program->types, operand) && comp != MS_TY_NONE && !ms_ty_is(&program->types, operand, MS_BUILTIN_Never) && !typeset_ok(body, operand, 0) && !ms_check_implements(program, operand, comp) && !body->quiet) {
    const MsTyKind kind = ms_ty_kind(&program->types, operand);
    if (kind == MS_TY_VARIABLE) body_reportf(body, expr->pos, MS_CHECK_TYPE, "ordering requires Comparable operands; %T has no order; bound it where it is declared, as in `[%T Comparable]`", operand, operand);
    else if ((kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE) && ms_ty_builtin(&program->types, operand) == MS_BUILTIN_NONE) body_reportf(body, expr->pos, MS_CHECK_TYPE, "ordering requires Comparable operands; %T has no order; compare a field that has one, or give it 'fn %T.compare(other %T) Int'", operand, operand, operand);
    else body_reportf(body, expr->pos, MS_CHECK_TYPE, "ordering requires Comparable operands; %T has no order; compare values that have one, such as numbers or text", operand);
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
    body_reportf(body, expr->pos, MS_CHECK_TYPE, "null has no type of its own here; compare a nullable with `x == null`, or compare plain values with each other, e.g. x == 3");
  }
  return body_primitive(body, MS_BUILTIN_Bool);
}

MsTy body_binary(Body *body, const MsExpr *expr, MsTy expected) {
  const MsBinaryOp op = (MsBinaryOp)expr->op; const MsTyTable *t = &body->program->types;
  if ((op == MS_B_EQ || op == MS_B_NE) && (body_is_none_name(body, expr->u.bin.left) || body_is_none_name(body, expr->u.bin.right))) {
    const MsTy ty = none_comparison(body, expr); body_set_type(body, expr->id, ty); return ty;
  }
  MsTy left = MS_TY_NONE, right = MS_TY_NONE, ty = MS_TY_NONE;
  operand_types(body, expr, expected, &left, &right);
  const MsTy payload = ms_ty_unwrap_nullable(t, left); const bool cmp = op >= MS_B_EQ && op <= MS_B_GE;
  if (op == MS_B_OR && payload != MS_TY_NONE) {
    if (right == payload || right == left || (right != MS_TY_NONE && right == ms_ty_unref(t, payload))) ty = right;
    else {
      if (!ms_ty_is_invalid(t, right) && !ms_ty_is(t, right, MS_BUILTIN_Never) && !body->quiet) body_reportf(body, expr->pos, MS_CHECK_TYPE, "`or` on %T needs %T or %T on the right, found %T", left, payload, left, right);
      ty = payload;
    }
  } else if (op == MS_B_OR && !ms_ty_is_invalid(t, left) && left == right && !ms_ty_is(t, left, MS_BUILTIN_Bool) && body_redundant_or(body, expr)) ty = left;
  else if (op == MS_B_OR && ms_ty_is_invalid(t, left) && !ms_ty_is(t, right, MS_BUILTIN_NONE) && ms_ty_is(t, right, MS_BUILTIN_Never)) ty = MS_TY_NONE;
  else if (op == MS_B_AND || op == MS_B_OR) { check_logical(body, expr, left, right); ty = body_primitive(body, MS_BUILTIN_Bool); }
  else if (ms_ty_is_invalid(t, left) || ms_ty_is_invalid(t, right)) ty = cmp ? body_primitive(body, MS_BUILTIN_Bool) : MS_TY_NONE;
  else if ((ms_ty_is(t, left, MS_BUILTIN_Simd) || ms_ty_is(t, right, MS_BUILTIN_Simd)) && (ty = body_simd_binary(body, expr, left, right)) != MS_TY_NONE) { /* typed above */ }
  else if (op == MS_B_SHL || op == MS_B_SHR || op == MS_B_USHR) {
    const char *sym = ms_binary_str(op);
    if (bitwise_operand(body, expr, left, sym)) {
      if (!ms_ty_is_invalid(t, right) && !ms_ty_is(t, right, MS_BUILTIN_Int) && !body->quiet) body_reportf(body, expr->pos, MS_CHECK_TYPE, "the count of a '%s' shift is an Int, found %T; convert the count to an Int first", sym, right);
      ty = left;
    }
  } else if (body_report_operand_mismatch(body, expr, left, right)) ty = cmp ? body_primitive(body, MS_BUILTIN_Bool) : MS_TY_NONE;
  else if (op == MS_B_BITAND || op == MS_B_BITOR || op == MS_B_BITXOR) {
    const char *sym = ms_binary_str(op); ty = bitwise_operand(body, expr, left, sym) && bitwise_operand(body, expr, right, sym) ? left : MS_TY_NONE;
  } else if (op == MS_B_EQ || op == MS_B_NE) {
    const MsTy lp = ms_ty_unwrap_nullable(t, left), rp = ms_ty_unwrap_nullable(t, right);
    if (lp != MS_TY_NONE && rp == MS_TY_NONE && right == lp) ms_facts_add_conversion(body->facts, &(MsConversion){expr->u.bin.right->id, MS_CONV_OPTIONAL_WRAP, right, left});
    else if (rp != MS_TY_NONE && lp == MS_TY_NONE && left == rp) ms_facts_add_conversion(body->facts, &(MsConversion){expr->u.bin.left->id, MS_CONV_OPTIONAL_WRAP, left, right});
    const MsTy common = rp != MS_TY_NONE && lp == MS_TY_NONE ? right : left;
    if (!body->quiet && body_has_foreign_variable(body, common)) body_reportf(body, expr->pos, MS_CODE(3080, 1), "cannot infer the type of these operands: %T leaves a type parameter open; bind one side to a name with its full type first", common);
    else if (!ms_ty_is_invalid(t, common) && !body->quiet && !ms_check_property(body->program, common, MS_PROPERTY_EQUAL)) body_reportf(body, expr->pos, MS_CHECK_TYPE, "equality requires Equal operands; %T has no equality, so give it 'fn %T.equals(other: %T) Bool' or compare fields", common, common, common);
    ty = body_primitive(body, MS_BUILTIN_Bool);
  } else if (cmp) ty = ordering_type(body, expr, ms_ty_is(t, left, MS_BUILTIN_Never) ? right : left);
  else {
    const bool text = ms_ty_is(t, left, MS_BUILTIN_String), span = ms_ty_is(t, left, MS_BUILTIN_Duration) && (op == MS_B_ADD || op == MS_B_SUB);
    if (left != right || !(typeset_ok(body, left, 0) || (text && op == MS_B_ADD) || span)) {
      if (!ms_ty_has_invalid(t, left) && !ms_ty_has_invalid(t, right) && !body->quiet) body_reportf(body, expr->pos, MS_CHECK_TYPE, "arithmetic requires numeric operands");
      ty = left == right ? left : MS_TY_NONE;
    } else {
      const MsBuiltin b = ms_ty_builtin(t, left);
      if (op == MS_B_REM && (ms_builtin_is_float(b) || b == MS_BUILTIN_Decimal) && !body->quiet) body_reportf(body, expr->pos, MS_CHECK_TYPE, "remainder requires integer operands, found %T; convert to Int or use math functions", left);
      ty = left; check_constant_arithmetic(body, expr, ty);
    }
  }
  body_set_type(body, expr->id, ty);
  return ty;
}

/* ---- Simd operators (formerly exprs_simd.c) ---- */

const char *ms_simd_binary_method(MsBinaryOp op) {
  static const struct { MsBinaryOp op; const char *name; } T[] = {
      {MS_B_ADD, "add"}, {MS_B_SUB, "subtract"}, {MS_B_MUL, "multiply"}, {MS_B_DIV, "divide"},
      {MS_B_BITAND, "bit_and"}, {MS_B_BITOR, "bit_or"}, {MS_B_BITXOR, "bit_xor"},
      {MS_B_EQ, "equal_lanes"}, {MS_B_NE, "not_equal_lanes"}, {MS_B_LT, "less_lanes"},
      {MS_B_LE, "less_equal_lanes"}, {MS_B_GT, "greater_lanes"}, {MS_B_GE, "greater_equal_lanes"},
  };
  for (size_t i = 0; i < MS_COUNT_OF(T); i++) if (T[i].op == op) return T[i].name;
  return NULL;
}

const char *ms_simd_unary_method(MsUnaryOp op) { return op == MS_U_NEG ? "negate" : (op == MS_U_NOT || op == MS_U_BITNOT) ? "bit_not" : NULL; }

static bool simd_lanes_allow(Body *body, MsTy vec, const char *method) {
  MsMethodMatchList found = {0};
  ms_check_find_method(body->program, vec, ms_check_intern(body->program, method), &found);
  const bool ok = found.len != 0; ms_method_match_list_free(&found);
  return ok;
}

static void simd_report_missing(Body *body, const MsExpr *expr, const char *spelled, const char *method, MsTy vec) {
  const bool open = ms_ty_kind(&body->program->types, ms_ty_args(&body->program->types, vec)[0]) == MS_TY_VARIABLE;
  body_reportf(body, expr->pos, MS_CHECK_TYPE,
               open ? "`%s` is the vector method `%s`, and the lane type of %T is not bounded to the types `%s` takes; bound the type parameter with the type set `ms search Simd.%s` shows, imported from \"@std/intrinsics.ms\", as in `fn f[T SimdNumber, N]`"
                    : "`%s` is the vector method `%s`, which %T does not have: see `ms search Simd.%s` for the lane types it takes",
               spelled, method, vec, method, method);
}

static MsTy body_simd_binary(Body *body, const MsExpr *expr, MsTy left, MsTy right) {
  const MsBinaryOp op = (MsBinaryOp)expr->op; const char *method = ms_simd_binary_method(op); const MsTyTable *t = &body->program->types;
  const MsTy vec = ms_ty_is(t, left, MS_BUILTIN_Simd) ? left : right;
  if (method == NULL) {
    const bool lanewise = op == MS_B_REM || op == MS_B_SHL || op == MS_B_SHR || op == MS_B_USHR;
    if (lanewise && !ms_ty_has_invalid(t, left) && !ms_ty_has_invalid(t, right) && !body->quiet) body_reportf(body, expr->pos, MS_CHECK_TYPE, "a vector has no `%s` operator; use its lane methods, `ms search Simd`", ms_binary_str(op));
    return lanewise ? vec : MS_TY_NONE;
  }
  const MsTy mask_args[2] = {body_primitive(body, MS_BUILTIN_Bool), ms_ty_args(t, vec)[1]};
  const MsName name = ms_ty_row(t, vec)->name;
  const MsTy result = op >= MS_B_EQ && op <= MS_B_GE ? ms_ty_intern(&body->program->types, &(MsTyDesc){.name = name, .id = name, .kind = MS_TY_TYPE, .builtin = MS_BUILTIN_Simd, .args = mask_args, .arg_count = 2}) : vec;
  if (left != right) {
    if (!ms_ty_has_invalid(t, left) && !ms_ty_has_invalid(t, right) && !body->quiet) body_reportf(body, expr->pos, MS_CHECK_TYPE, "a vector operator takes two vectors of one type, found %T and %T; fill a vector with `Simd[T, N](fill: x)` for a single value", left, right);
  } else if (!simd_lanes_allow(body, vec, method) && !body->quiet) simd_report_missing(body, expr, ms_binary_str(op), method, vec);
  return result;
}

static MsTy body_simd_unary(Body *body, const MsExpr *expr, MsTy value) {
  const MsUnaryOp op = (MsUnaryOp)expr->op; const char *method = ms_simd_unary_method(op);
  if (method == NULL) return MS_TY_NONE;
  if (op == MS_U_NOT && ms_ty_builtin(&body->program->types, ms_ty_args(&body->program->types, value)[0]) != MS_BUILTIN_Bool) {
    if (!body->quiet) body_reportf(body, expr->pos, MS_CHECK_TYPE, "not requires Bool lanes, found %T; flip the bits of integer lanes with `~`", value);
    return value;
  }
  if (!simd_lanes_allow(body, value, method) && !body->quiet) simd_report_missing(body, expr, "the unary operator", method, value);
  return value;
}

/* ---- match, try, and narrowing (formerly match.c) ---- */

typedef struct ArmState {
  const MsExpr *match; MsTy scrutinee;
  bool contract, literal, report, wildcard, discarded, unknown_case;
  uint32_t index, seen_len, case_count; MsName *seen;
} ArmState;
typedef struct ArmScope { MsLocal *locals; size_t count; } ArmScope;

static const MsTyCase *arm_case(Body *body, const MsExpr *path, MsTy scrutinee, uint32_t *index) {
  return path != NULL && (path->kind == MS_E_MEMBER || path->kind == MS_E_NAME)
             ? body_case_of(body, scrutinee, path->kind == MS_E_MEMBER ? path->u.member.name : path->u.sym, index) : NULL;
}
static MsTy payload(Body *body, MsTy scrutinee, const MsTyCase *kase, uint32_t at) {
  if (at >= kase->fields.len) return MS_TY_NONE;
  const MsTyRow *row = ms_ty_row(&body->program->types, scrutinee); const MsDef *def = body_def(body, scrutinee);
  return def == NULL || def->variables.len != row->arg_count
             ? kase->fields.ptr[at].ty
             : ms_ty_subst(&body->program->types, kase->fields.ptr[at].ty, def->variables.ptr, ms_ty_args(&body->program->types, scrutinee), row->arg_count);
}
static MsTy bare_payload(const Body *body, const MsArm *arm, MsTy scrutinee) { return arm->bare ? ms_ty_unwrap_nullable(&body->program->types, scrutinee) : MS_TY_NONE; }
static bool state_seen(const ArmState *s, MsName name) { for (uint32_t i = 0; i < s->seen_len; i++) if (s->seen[i] == name) return true; return false; }
static void state_add(ArmState *s, MsName name) { if (!state_seen(s, name)) s->seen[s->seen_len++] = name; }
static MsName path_name(const MsExpr *p) { return p == NULL ? MS_NAME_EMPTY : p->kind == MS_E_MEMBER ? p->u.member.name : p->kind == MS_E_NAME ? p->u.sym : MS_NAME_EMPTY; }
static bool is_wildcard_name(const Body *body, const MsExpr *path) { return path != NULL && path->kind == MS_E_NAME && ms_check_name_is(body->program, path->u.sym, "_"); }
static bool bool_both_seen(const Body *body, const ArmState *s) {
  return ms_ty_is(&body->program->types, s->scrutinee, MS_BUILTIN_Bool) &&
         state_seen(s, ms_check_intern(body->program, "true")) && state_seen(s, ms_check_intern(body->program, "false"));
}

static bool qualifier_matches(Body *body, const MsExpr *left, MsTy matched) {
  const bool applied = left->kind == MS_E_APPLY && (left->u.apply.left->kind == MS_E_NAME || left->u.apply.left->kind == MS_E_MEMBER) && left->u.apply.types.len != 0;
  const MsExpr *named = applied ? left->u.apply.left : left; const MsSymbol *sym = NULL;
  if (named->kind == MS_E_NAME) sym = body_find_local(body, named->u.sym) == NULL ? body_find_symbol(body, named->u.sym) : NULL;
  else if (named->kind == MS_E_MEMBER) { if (!body_find_namespace_member(body, named->u.member.left, named->u.member.name, named->pos, false, &sym)) return true; }
  else return true;
  if (sym == NULL || sym->kind != MS_SYMBOL_TYPE || sym->ty == MS_TY_NONE) return false;
  body_set_ref(body, named->id, body_symbol_ref(body, sym));
  MsTyTable *t = &body->program->types;
  if (!applied) return ms_ty_row(t, sym->ty)->id == ms_ty_row(t, matched)->id;
  MsTyList args = {0}; const bool fits = body_resolve_head_args(body, left, sym, &args);
  const MsTy qualified = fits ? resolver_apply(body->program, sym->ty, args.ptr, args.len) : MS_TY_NONE;
  ms_ty_list_free(&args);
  return !fits || qualified == matched;
}

static void report_unknown_arm(Body *body, const MsArm *arm, MsName name, MsTy scrutinee) {
  MsCheckProgram *p = body->program; const MsDef *def = body_def(body, scrutinee); MsSpanList names = {0};
  for (size_t i = 0; def != NULL && i < def->cases.len; i++) ms_span_list_push(&names, ms_check_span(p, def->cases.ptr[i].name));
  const MsSpan text = ms_check_span(p, name); const MsName owner = ms_ty_row(&p->types, scrutinee)->name;
  MsStrBuild out = ms_strbuild_new(); MsCode code = MS_CHECK_RESOLUTION;
  const bool upper = text.len != 0 && text.ptr[0] >= 'A' && text.ptr[0] <= 'Z';
  if (arm->bare) ms_check_appendf(p, &out, "'%N' is not a case of %N; a lone lowercase name binds a nullable's payload, but this is not a nullable; use '_' for a catch-all arm, or one of the cases: ", arm->bindings.ptr[0].name, owner);
  else if (text.len == 0) ms_check_appendf(p, &out, "a literal pattern cannot match %N; literals match only Int, String or Bool, so match one of the cases: ", owner);
  else if (arm->bindings.len == 0 && !upper) ms_check_appendf(p, &out, "'%S' is not a case of %N; use '_' for a catch-all arm (it cannot bind a name); cases: ", text, owner);
  else { code = MS_CODE(2001, 4); ms_check_appendf(p, &out, "unknown case %S of %N; cases: ", text, owner); }
  ms_suggest_list(&out, &names, 12);
  if (code == MS_CODE(2001, 4)) (void)ms_suggest_did_you_mean(&out, text, &names);
  ms_check_report(p, body->module, arm->pos, code, ms_strbuild_finish(&out));
  ms_span_list_free(&names);
}

static void check_alternative_arm(Body *body, ArmState *state, const MsArm *arm) {
  MsCheckProgram *p = body->program; const MsTyTable *t = &p->types;
  const bool opt_bind = arm->bare && ms_ty_is(t, state->scrutinee, MS_BUILTIN_Nullable);
  const MsName name = opt_bind ? ms_check_intern(p, "some") : path_name(arm->path);
  const size_t bindings = arm->bare && !opt_bind ? 0 : arm->bindings.len;
  const MsSpan text = ms_check_span(p, name);
  if (ms_span_is_text(text, "_")) {
    if (state->wildcard || state->index != state->match->u.match.arms.len - 1 || state->seen_len == state->case_count) {
      body_reportf(body, arm->pos, MS_CHECK_TYPE, "unreachable wildcard or wildcard is not last; keep one '_' arm at the end, and only when cases remain");
    }
    state->wildcard = true; return;
  }
  if (arm->path != NULL && arm->path->kind == MS_E_MEMBER && ms_ty_is(t, state->scrutinee, MS_BUILTIN_Result)) {
    body_reportf(body, arm->pos, MS_CHECK_TYPE, "a result has no qualified cases; match it with bare ok(value) and error(cause) arms");
  } else if (arm->path != NULL && arm->path->kind == MS_E_MEMBER && !qualifier_matches(body, arm->path->u.member.left, state->scrutinee)) {
    body_reportf(body, arm->pos, MS_CHECK_TYPE,
                 ms_ty_is(t, state->scrutinee, MS_BUILTIN_Nullable) ? "a nullable has no qualified cases; match its value with a bare name and its absence with null"
                                                                    : "pattern belongs to a different alternative; qualify arms with the matched type, %N.<case>", ms_ty_row(t, state->scrutinee)->name);
  }
  uint32_t at = 0; const MsTyCase *kase = body_case_of(body, state->scrutinee, name, &at);
  if (kase == NULL) { state->unknown_case = true; report_unknown_arm(body, arm, name, state->scrutinee); }
  if (state_seen(state, name) || state->wildcard) body_reportf(body, arm->pos, MS_CHECK_TYPE, "duplicate or unreachable case %S; each case may be matched once and before any '_' arm", text);
  state_add(state, name);
  if (kase != NULL && kase->fields.len != bindings) body_reportf(body, arm->pos, MS_CHECK_TYPE, "case payload arity mismatch; %S has %zu payload fields, found %zu bindings (use _ to ignore one)", text, (size_t)kase->fields.len, bindings);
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
    MsStrBuild key = ms_strbuild_new(); ms_check_appendf(body->program, &key, "\"%S\"", path->u.text.ptr[0].lit);
    const MsName name = ms_names_intern(names, ms_strbuild_span(&key)); ms_strbuild_free(&key); return name;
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
    MsStrBuild key = ms_strbuild_new(); ms_check_appendf(body->program, &key, "-%S", digits);
    const MsName name = ms_names_intern(names, ms_strbuild_span(&key)); ms_strbuild_free(&key); return name;
  }
  return MS_NAME_EMPTY;
}

static void check_literal_arm(Body *body, ArmState *state, const MsArm *arm) {
  if (is_wildcard_name(body, arm->path)) {
    if (state->wildcard || state->index != state->match->u.match.arms.len - 1 || bool_both_seen(body, state)) {
      body_reportf(body, arm->pos, MS_CHECK_TYPE, "unreachable wildcard or wildcard is not last; keep one '_' arm at the end, and only when values remain");
    }
    state->wildcard = true;
  } else {
    const MsName key = literal_key(body, arm->path);
    if (key != MS_NAME_EMPTY) {
      (void)body_expect(body, arm->path, state->scrutinee, (Context){0});
      if (state_seen(state, key) || state->wildcard) body_reportf(body, arm->pos, MS_CHECK_TYPE, "duplicate or unreachable pattern %N; each value may be matched once and before any '_' arm", key);
      state_add(state, key);
    } else body_reportf(body, arm->pos, MS_CODE(3070, 0), "a match on %T takes literal arms such as 1, \"text\" or true, and a final '_ => ...' arm; to bind or compare computed values use if/else", state->scrutinee);
  }
  if (arm->bindings.len != 0) body_reportf(body, arm->pos, MS_CODE(3070, 0), "a literal arm has no payload to bind");
}

static MsTy resolve_contract_arm_target(Body *body, const MsArm *arm, bool report_missing_args) {
  MsCheckProgram *p = body->program;
  const MsExpr *path = arm->path;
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
    if (report_missing_args && !body->quiet) body_reportf(body, arm->pos, MS_CHECK_TYPE, "concrete type pattern requires explicit type arguments; write e.g. Box[Int]");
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

static void check_contract_arm(Body *body, ArmState *state, const MsArm *arm) {
  MsCheckProgram *p = body->program;
  if (is_wildcard_name(body, arm->path)) {
    if (state->wildcard || state->index != state->match->u.match.arms.len - 1) body_reportf(body, arm->pos, MS_CHECK_TYPE, "wildcard must appear once and be last; keep a single '_' arm at the end");
    state->wildcard = true; return;
  }
  const MsTy target = resolve_contract_arm_target(body, arm, true);
  if (target != MS_TY_NONE) {
    if (!ms_check_implements(p, target, state->scrutinee)) body_reportf(body, arm->pos, MS_CHECK_TYPE, "%T does not implement %T", target, state->scrutinee);
    if (state_seen(state, (MsName)target) || state->wildcard) body_reportf(body, arm->pos, MS_CHECK_TYPE, "duplicate or unreachable concrete type pattern; match each type once and before '_'");
    state_add(state, (MsName)target);
  } else body_reportf(body, arm->pos, MS_CHECK_TYPE, "contract pattern requires a concrete type or enum; name an implementing type like Circle, or use '_'");
  if (arm->bare || arm->bindings.len != 1) body_reportf(body, arm->pos, MS_CHECK_TYPE, "concrete type pattern requires exactly one receiver binding; write 'Type(name) => ...' or 'Type(_) => ...'");
}

static void check_arm(Body *body, ArmState *state, const MsArm *arm) {
  if (!state->report) { if (state->literal && literal_key(body, arm->path) != MS_NAME_EMPTY) (void)body_expr(body, arm->path, state->scrutinee); return; }
  if (state->contract) check_contract_arm(body, state, arm);
  else if (state->literal) check_literal_arm(body, state, arm);
  else check_alternative_arm(body, state, arm);
}

static MsTy contract_arm_type(Body *body, const MsArm *arm, MsTy scrutinee) {
  if (arm->path == NULL || ms_ty_kind(&body->program->types, scrutinee) != MS_TY_CONTRACT || arm->bindings.len != 1) return MS_TY_NONE;
  return resolve_contract_arm_target(body, arm, false);
}

static ArmScope arm_statements(Body *body, const MsArm *arm, MsTy scrutinee, ArmState *state) {
  check_arm(body, state, arm);
  const size_t mark = body_scope_mark(body); body->depth++;
  uint32_t index = 0; const MsTyCase *kase = arm_case(body, arm->path, scrutinee, &index);
  if (kase != NULL) body_set_ref(body, arm->id, (MsRef){.kind = MS_REF_CASE, .index = index, .local = body->next_local, .owner = scrutinee});
  else if (bare_payload(body, arm, scrutinee) != MS_TY_NONE) body_set_ref(body, arm->id, (MsRef){.kind = MS_REF_CASE, .index = 1, .local = body->next_local, .owner = scrutinee});
  const MsTy concrete = kase == NULL ? contract_arm_type(body, arm, scrutinee) : MS_TY_NONE;
  if (concrete != MS_TY_NONE) { body_set_ref(body, arm->id, (MsRef){.kind = MS_REF_TYPE, .local = body->next_local, .owner = scrutinee}); body_set_type(body, arm->id, concrete); }
  const uint32_t declared = arm->bare && kase != NULL ? 0 : arm->bindings.len;
  for (uint32_t at = 0; at < declared; at++) {
    const MsTy ty = concrete != MS_TY_NONE ? concrete : kase != NULL ? payload(body, scrutinee, kase, at) : bare_payload(body, arm, scrutinee);
    (void)body_declare(body, arm->bindings.ptr[at].name, ty, MS_REF_LOCAL, false, arm->bindings.ptr[at].id, arm->pos);
    body_set_type(body, arm->bindings.ptr[at].id, ty);
    if (state->literal && arm->bare) ms_local_list_last(&body->locals)->rejected = true;
  }
  body_statements(body, arm->body);
  ArmScope kept = {.count = body->locals.len - mark, .locals = MS_ARENA_NEW_ARRAY(&body->program->arena, MsLocal, body->locals.len - mark + 1)};
  for (size_t at = 0; at < kept.count; at++) kept.locals[at] = body->locals.ptr[mark + at];
  body->depth--; body_scope_reset(body, mark);
  return kept;
}

static MsTy arm_value(Body *body, const MsArm *arm, const ArmScope *kept, MsTy expected, const ArmState *state) {
  const size_t mark = body_scope_mark(body); body->depth++;
  for (size_t at = 0; at < kept->count; at++) body_push_local(body, kept->locals[at]);
  const bool settled = expected != MS_TY_NONE && !state->discarded && !body_has_foreign_variable(body, expected);
  const MsTy value = arm->value == NULL ? MS_TY_NONE : settled ? body_expect(body, arm->value, expected, (Context){0}) : body_expr(body, arm->value, expected);
  body->depth--; body_scope_reset(body, mark);
  return value;
}

static bool check_scrutinee(Body *body, const MsExpr *expr, MsTy ty) {
  const MsTyTable *t = &body->program->types; const MsTyKind kind = (MsTyKind)ms_ty_kind(t, ty);
  const bool bad = ty != MS_TY_NONE && kind != MS_TY_VARIABLE && !ms_ty_is(t, ty, MS_BUILTIN_Never) &&
                   kind != MS_TY_ALTERNATIVE && kind != MS_TY_CONTRACT && kind != MS_TY_INVALID &&
                   !ms_ty_is(t, ty, MS_BUILTIN_Int) && !ms_ty_is(t, ty, MS_BUILTIN_UInt8) && !ms_ty_is(t, ty, MS_BUILTIN_String) && !ms_ty_is(t, ty, MS_BUILTIN_Bool);
  if (body->quiet || !bad) return false;
  body_reportf(body, expr->pos, MS_CHECK_TYPE, "match requires an alternative, contract view, Int, String or Bool, found %T; match on a type with cases, or use if/else", ty);
  return true;
}

static void check_exhaustive(Body *body, const MsExpr *expr, MsTy scrutinee) {
  const MsDef *def = body_def(body, scrutinee); MsCheckProgram *p = body->program;
  if (body->quiet || def == NULL || def->kind != MS_TY_ALTERNATIVE || ms_ty_kind(&p->types, scrutinee) != MS_TY_ALTERNATIVE) return;
  const MsDecl *home = p->symbols.ptr[def->symbol].decl;
  if (home == NULL || home->kind != MS_D_ENUM) return;
  uint8_t *seen = MS_ARENA_NEW_ARRAY(&p->arena, uint8_t, def->cases.len + 1);
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i]; uint32_t at = 0;
    if (is_wildcard_name(body, arm->path)) return;
    if (arm->bare && ms_ty_is(&p->types, scrutinee, MS_BUILTIN_Nullable)) {
      for (uint32_t k = 0; k < def->cases.len; k++) if (ms_check_name_is(p, def->cases.ptr[k].name, "some")) seen[k] = 1;
      continue;
    }
    if (arm_case(body, arm->path, scrutinee, &at) == NULL) return;
    seen[at] = 1;
  }
  MsSpanList names = {0}; MsStrBuild arms = ms_strbuild_new(); size_t shown = 0;
  for (size_t i = 0; i < def->cases.len; i++) {
    if (seen[i]) continue;
    const MsTyCase *k = &def->cases.ptr[i]; ms_span_list_push(&names, ms_check_span(p, k->name));
    if (shown++ >= 12) continue;
    ms_check_appendf(p, &arms, "%s%N", shown > 1 ? ", '" : "'", k->name);
    for (size_t f = 0; f < k->fields.len; f++) ms_check_appendf(p, &arms, "%s%N", f == 0 ? "(" : ", ", k->fields.ptr[f].name);
    ms_strbuild_append_text(&arms, k->fields.len != 0 ? ") => ...'" : " => ...'");
  }
  if (names.len != 0) {
    MsStrBuild text = ms_strbuild_new(); ms_strbuild_append_text(&text, "non-exhaustive match; missing cases: ");
    ms_suggest_list(&text, &names, 12);
    ms_check_appendf(p, &text, ", or add a final '_ => ...' arm; add the arms %S%s", ms_strbuild_span(&arms), names.len > 12 ? ", ..." : "");
    ms_check_report(p, body->module, expr->pos, MS_CODE(3050, 1), ms_strbuild_finish(&text));
  }
  ms_strbuild_free(&arms); ms_span_list_free(&names);
}

MsTy body_match(Body *body, const MsExpr *expr, MsTy expected) {
  const MsTy scrutinee = body_expr(body, expr->u.match.scrutinee, MS_TY_NONE);
  const bool outer_quiet = body->quiet; body->quiet = check_scrutinee(body, expr, scrutinee) || outer_quiet;
  const MsTyTable *t = &body->program->types; const bool alt = ms_ty_kind(t, scrutinee) == MS_TY_ALTERNATIVE;
  if (alt) (void)body_opaque_deniedf(body, expr->pos, scrutinee, MS_CHECK_TYPE, "its cases cannot be matched here");
  const MsDef *def = alt ? body_def(body, scrutinee) : NULL;
  ArmState state = {
      .match = expr, .scrutinee = scrutinee, .discarded = body->statement_match == expr, .contract = ms_ty_kind(t, scrutinee) == MS_TY_CONTRACT,
      .literal = scrutinee != MS_TY_NONE && (ms_ty_is(t, scrutinee, MS_BUILTIN_Int) || ms_ty_is(t, scrutinee, MS_BUILTIN_UInt8) || ms_ty_is(t, scrutinee, MS_BUILTIN_String) || ms_ty_is(t, scrutinee, MS_BUILTIN_Bool)),
      .case_count = def == NULL ? 0 : (uint32_t)def->cases.len, .seen = MS_ARENA_NEW_ARRAY(&body->program->arena, MsName, expr->u.match.arms.len + 1),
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
  const bool outer_defer = body->defer_uninferred; bool any_open = false; bool saw_never = false;
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const uint32_t uninferred = body->uninferred; body->defer_uninferred = result == MS_TY_NONE;
    const MsTy value = arm_value(body, expr->u.match.arms.ptr[i], &kept[i], result == MS_TY_NONE ? expected : result, &state);
    body->defer_uninferred = outer_defer; waited[i] = body->uninferred != uninferred;
    if (value != MS_TY_NONE && ms_ty_is(t, value, MS_BUILTIN_Never)) { saw_never = true; continue; }
    const bool complete = !ms_ty_has_invalid(t, value) && !body_has_foreign_variable(body, value);
    if (complete && any_open && ms_ty_has_invalid(t, result)) {
      for (uint32_t before = 0; before < i; before++) if (open[before]) { (void)arm_value(body, expr->u.match.arms.ptr[before], &kept[before], value, &state); waited[before] = false; }
      result = value; any_open = false; continue;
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
  MsStrBuild what = ms_strbuild_new(); va_list ap; va_start(ap, fmt); ms_check_appendf_va(body->program, &what, NULL, fmt, &ap); va_end(ap);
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
  while (body->narrowed.len > mark) { const BodyNarrow *e = &body->narrowed.ptr[--body->narrowed.len]; body->locals.ptr[e->local].narrowed = e->previous; }
}
void body_narrow(Body *body, const MsExpr *cond, bool truth) {
  if (cond->kind == MS_E_UNARY && cond->op == MS_U_NOT) { body_narrow(body, cond->u.bin.left, !truth); return; }
  if (cond->kind != MS_E_BINARY) return;
  const MsBinaryOp op = (MsBinaryOp)cond->op;
  if ((op == MS_B_AND && truth) || (op == MS_B_OR && !truth)) { body_narrow(body, cond->u.bin.left, truth); body_narrow(body, cond->u.bin.right, truth); return; }
  if ((op != MS_B_EQ && op != MS_B_NE) || truth != (op == MS_B_NE)) return;
  const MsExpr *l = cond->u.bin.left, *r = cond->u.bin.right;
  const MsExpr *name = body_is_none_name(body, r) ? l : body_is_none_name(body, l) ? r : NULL;
  const MsLocal *found = name != NULL && name->kind == MS_E_NAME ? body_find_local(body, name->u.sym) : NULL;
  const MsTy inner = found != NULL ? ms_ty_unwrap_nullable(&body->program->types, found->ty) : MS_TY_NONE;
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
  if (local == NULL || local->narrowed == MS_TY_NONE || local->narrowed != read) return;
  body_set_type(body, expr->id, local->ty);
  if (!body_use_is_narrowed(body, expr)) ms_facts_add_conversion(body->facts, &(MsConversion){expr->id, MS_CONV_NARROW, local->ty, read});
}
