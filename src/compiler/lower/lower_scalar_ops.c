/* compiler/lower/lower_scalar_ops.c: the runtime natives whose whole job is a few machine instructions. A native
 * declared `@op=<name>` in its `ms-sig` is written out as MIR here instead of being called, so the backend sees the
 * arithmetic and folds, hoists and vectorises it; the runtime keeps the heavy operations (text, parsing, memory).
 * An operation returns false, emitting nothing, when its operands are not the types it expects, and the caller then
 * calls the native. A fault keeps the message and the location the native gave it. */
#include "compiler/lower/lower_internal.h"
#include "compiler/natives/native_sigs.h"

typedef struct IntShape {
  unsigned bits;
  bool is_signed;
} IntShape;

static bool int_shape(MirTy ty, IntShape *out) {
  switch (ty) {
    case MIR_INT: *out = (IntShape){64, true}; return true;
    case MIR_INT8: *out = (IntShape){8, true}; return true;
    case MIR_INT16: *out = (IntShape){16, true}; return true;
    case MIR_INT32: *out = (IntShape){32, true}; return true;
    case MIR_UINT8: *out = (IntShape){8, false}; return true;
    case MIR_UINT16: *out = (IntShape){16, false}; return true;
    case MIR_UINT32: *out = (IntShape){32, false}; return true;
    case MIR_UINT64: *out = (IntShape){64, false}; return true;
    default: return false;
  }
}

static bool is_int(MirTy ty) {
  IntShape s;
  return int_shape(ty, &s);
}

static bool is_float(MirTy ty) {
  return ty == MIR_FLOAT || ty == MIR_FLOAT32;
}

static MirValue emit1(LowerFn *fn, MirOp op, MirValue operand, MirTy ty) {
  return fn_checked_emit(fn, op, &operand, 1, (MirImm){0}, ty);
}

static MirValue float_const(LowerFn *fn, double value, MirTy ty) {
  MirImm imm = {.tag = MI_FLOAT};
  __builtin_memcpy(&imm.i, &value, sizeof value);
  return mir_b_emit0(&fn->b, MOP_FConst, imm, ty);
}

static MirValue fcmp(LowerFn *fn, MirCc cc, MirValue left, MirValue right) {
  return mir_b_emit2(&fn->b, MOP_FCmp, left, right, mir_imm_cc(cc), MIR_BOOL);
}

/* `1` when `cc` holds and `0` otherwise, as an Int. */
static MirValue flag(LowerFn *fn, MirValue condition) {
  return emit1(fn, MOP_B2I, condition, MIR_INT);
}

/* The three-way order of two operands as -1, 0 or 1, from the two flags that differ. */
static MirValue order(LowerFn *fn, MirValue greater, MirValue less) {
  return mir_b_binop(&fn->b, MOP_ISub, flag(fn, greater), flag(fn, less));
}

/* An Int result in the integer type the native returns. */
static MirValue as_result(LowerFn *fn, MirValue value, MirTy ret) {
  return ret == MIR_INT ? value : emit1(fn, MOP_Conv, value, ret);
}

static bool float_unary(LowerFn *fn, MirOp op, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  if (argc != 1 || !is_float(mir_b_ty(&fn->b, args[0])) || ret != mir_b_ty(&fn->b, args[0])) {
    return false;
  }
  *out = emit1(fn, op, args[0], ret);
  return true;
}

/* `NaN` stays `NaN`, a zero keeps its sign, anything else is -1.0 or 1.0. */
static bool float_sign(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MirTy ty = argc == 1 ? mir_b_ty(&fn->b, args[0]) : MIR_NONE;
  if (!is_float(ty) || ret != ty) {
    return false;
  }
  const MirValue zero = float_const(fn, 0.0, ty);
  const MirValue negative = mir_b_select(&fn->b, fcmp(fn, MCC_LT, args[0], zero), float_const(fn, -1.0, ty), args[0]);
  *out = mir_b_select(&fn->b, fcmp(fn, MCC_GT, args[0], zero), float_const(fn, 1.0, ty), negative);
  return true;
}

/* The order of two floats: a NaN is greater than every number and equal to another NaN. */
static bool float_compare(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MirTy ty = argc == 2 ? mir_b_ty(&fn->b, args[0]) : MIR_NONE;
  if (!is_float(ty) || mir_b_ty(&fn->b, args[1]) != ty || ret != MIR_INT) {
    return false;
  }
  const MirValue numbers = order(fn, fcmp(fn, MCC_GT, args[0], args[1]), fcmp(fn, MCC_LT, args[0], args[1]));
  const MirValue nans = order(fn, fcmp(fn, MCC_NE, args[0], args[0]), fcmp(fn, MCC_NE, args[1], args[1]));
  *out = mir_b_binop(&fn->b, MOP_IAdd, numbers, nans);
  return true;
}

static bool float_is_nan(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  if (argc != 1 || !is_float(mir_b_ty(&fn->b, args[0])) || ret != MIR_BOOL) {
    return false;
  }
  *out = fcmp(fn, MCC_NE, args[0], args[0]);
  return true;
}

/* Finite when `v - v` is zero: infinity and NaN both give NaN. */
static bool float_is_finite(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MirTy ty = argc == 1 ? mir_b_ty(&fn->b, args[0]) : MIR_NONE;
  if (!is_float(ty) || ret != MIR_BOOL) {
    return false;
  }
  const MirValue difference = mir_b_binop(&fn->b, MOP_FSub, args[0], args[0]);
  *out = fcmp(fn, MCC_EQ, difference, float_const(fn, 0.0, ty));
  return true;
}

/* `to_int` of a float: the integer part when it fits an Int, none otherwise. */
static bool float_truncate_to_int(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MirTyData *data = mir_ty_data(fn->cx->module, ret);
  if (argc != 1 || !is_float(mir_b_ty(&fn->b, args[0])) || data->kind != MK_OPT || data->elem != MIR_INT) {
    return false;
  }
  *out = emit1(fn, MOP_F2IOpt, args[0], ret);
  return true;
}

static bool int_compare(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MirTy ty = argc == 2 ? mir_b_ty(&fn->b, args[0]) : MIR_NONE;
  if (!is_int(ty) || mir_b_ty(&fn->b, args[1]) != ty || ret != MIR_INT) {
    return false;
  }
  *out = order(fn, mir_b_icmp(&fn->b, MCC_GT, args[0], args[1]), mir_b_icmp(&fn->b, MCC_LT, args[0], args[1]));
  return true;
}

static bool int_sign(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MirTy ty = argc == 1 ? mir_b_ty(&fn->b, args[0]) : MIR_NONE;
  if (!is_int(ty) || ty == MIR_UINT64 || !is_int(ret)) {
    return false;
  }
  const MirValue zero = emit1(fn, MOP_Conv, mir_b_iconst(&fn->b, 0), ty);
  *out = as_result(fn, order(fn, mir_b_icmp(&fn->b, MCC_GT, args[0], zero), mir_b_icmp(&fn->b, MCC_LT, args[0], zero)), ret);
  return true;
}

/* `Int.abs`: the lowest value has no absolute value and faults as an overflow, like a negation of it. */
static bool int_abs(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  if (argc != 1 || mir_b_ty(&fn->b, args[0]) != MIR_INT || ret != MIR_INT) {
    return false;
  }
  const MirValue negative = mir_b_icmp(&fn->b, MCC_LT, args[0], mir_b_iconst(&fn->b, 0));
  *out = mir_b_select(&fn->b, negative, emit1(fn, MOP_INegChk, args[0], MIR_INT), args[0]);
  return true;
}

/* The abs of a sized signed type: the lowest value faults as out of range, as a result that does not fit does. */
static bool sized_abs(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MirTy ty = argc == 1 ? mir_b_ty(&fn->b, args[0]) : MIR_NONE;
  if ((ty != MIR_INT8 && ty != MIR_INT16 && ty != MIR_INT32) || ret != ty) {
    return false;
  }
  const MirValue wide = emit1(fn, MOP_Conv, args[0], MIR_INT);
  const MirValue negative = mir_b_icmp(&fn->b, MCC_LT, wide, mir_b_iconst(&fn->b, 0));
  *out = emit1(fn, MOP_NarrowChk, mir_b_select(&fn->b, negative, emit1(fn, MOP_INeg, wide, MIR_INT), wide), ret);
  return true;
}

/* `to_<wider>` of an integer that always fits, and the Int64 spelling of Int. */
static bool int_widen(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MirTy ty = argc == 1 ? mir_b_ty(&fn->b, args[0]) : MIR_NONE;
  if (!is_int(ty) || !is_int(ret) || ty == MIR_UINT64 || ret == MIR_UINT64) {
    return false;
  }
  *out = ty == ret ? args[0] : emit1(fn, MOP_Conv, args[0], ret);
  return true;
}

/* `to_<narrower>` of an integer: the value when it is in the range of the type, none otherwise. */
static bool int_narrow(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MirTyData *data = mir_ty_data(fn->cx->module, ret);
  if (argc != 1 || !is_int(mir_b_ty(&fn->b, args[0])) || data->kind != MK_OPT || !is_int(data->elem)) {
    return false;
  }
  *out = emit1(fn, MOP_INarrowOpt, args[0], ret);
  return true;
}

/* `to_float` and `to_float32` of a signed or narrow unsigned integer (UInt64 reads its bits as unsigned). */
static bool int_to_float(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  const MirTy ty = argc == 1 ? mir_b_ty(&fn->b, args[0]) : MIR_NONE;
  if (!is_int(ty) || ty == MIR_UINT64 || !is_float(ret)) {
    return false;
  }
  *out = emit1(fn, MOP_I2F, args[0], ret);
  return true;
}

/* `UInt64.to_float` and `to_float32`: the bits are read as unsigned. */
static bool uint_to_float(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  if (argc != 1 || mir_b_ty(&fn->b, args[0]) != MIR_UINT64 || !is_float(ret)) {
    return false;
  }
  *out = emit1(fn, MOP_U2F, args[0], ret);
  return true;
}

/* `Float.to_bits`, `Float32.to_bits`, `Float.from_bits`, `Float32.from_bits`. */
static bool float_bits_conv(LowerFn *fn, bool from_float, int64_t width, const MirValue *args, uint32_t argc, MirTy ret,
                            MirValue *out) {
  const MirTy ty = argc == 1 ? mir_b_ty(&fn->b, args[0]) : MIR_NONE;
  if (from_float ? (!is_float(ty) || ret != MIR_INT) : (ty != MIR_INT || !is_float(ret))) {
    return false;
  }
  *out = mir_b_emit1(&fn->b, from_float ? MOP_FBits : MOP_BitsF, args[0], mir_imm_int(width), ret);
  return true;
}

/* `Float32.to_float`: every binary32 value is a double. */
static bool float_widen(LowerFn *fn, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  if (argc != 1 || mir_b_ty(&fn->b, args[0]) != MIR_FLOAT32 || ret != MIR_FLOAT) {
    return false;
  }
  *out = emit1(fn, MOP_Conv, args[0], MIR_FLOAT);
  return true;
}

/* The length of a list or bytes, or the byte length of a string; `empty` asks whether it is zero. */
static bool length(LowerFn *fn, MirOp op, MirTy operand, bool empty, const MirValue *args, uint32_t argc, MirTy ret,
                   MirValue *out) {
  if (argc != 1 || ret != (empty ? MIR_BOOL : MIR_INT)) {
    return false;
  }
  const MirTy ty = mir_b_ty(&fn->b, args[0]);
  const bool fits = operand == MIR_STR ? ty == MIR_STR : (ty == MIR_BYTES || mir_ty_data(fn->cx->module, ty)->kind == MK_LIST);
  if (!fits) {
    return false;
  }
  const MirValue size = emit1(fn, op, args[0], MIR_INT);
  *out = empty ? mir_b_icmp(&fn->b, MCC_EQ, size, mir_b_iconst(&fn->b, 0)) : size;
  return true;
}

/* One MIR instruction on Int operands: a rotation takes its count modulo 64. */
static bool bit_op(LowerFn *fn, MirOp op, uint32_t operands, const MirValue *args, uint32_t argc, MirTy ret,
                   MirValue *out) {
  if (argc != operands || ret != MIR_INT || mir_b_ty(&fn->b, args[0]) != MIR_INT) {
    return false;
  }
  *out = argc == 2 ? fn_checked_emit(fn, op, args, 2, (MirImm){0}, mir_b_ty(&fn->b, args[0])) : emit1(fn, op, args[0], MIR_INT);
  return true;
}

bool fn_inline_scalar_op(LowerFn *fn, const char *name, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  static const struct {
    const char *name;
    MirOp op;
    uint32_t operands;
  } bits[] = {{"rotl", MOP_Rotl, 2},     {"rotr", MOP_Rotr, 2},     {"popcnt", MOP_Popcnt, 1}, {"clz", MOP_Clz, 1},
              {"ctz", MOP_Ctz, 1},       {"iadd", MOP_IAdd, 2},     {"isub", MOP_ISub, 2},     {"imul", MOP_IMul, 2}};
  static const struct {
    const char *name;
    MirOp op;
  } floats[] = {{"fabs", MOP_FAbs}, {"fsqrt", MOP_FSqrt}, {"ffloor", MOP_FFloor}, {"fceil", MOP_FCeil}, {"ftrunc", MOP_FTrunc}};
  static const struct {
    const char *name;
    bool from_float;
    int64_t width;
  } bit_convs[] = {{"float_bits", true, 64},
                   {"float32_bits", true, 32},
                   {"bits_float", false, 64},
                   {"float32_bits_float", false, 32}};
  static const struct {
    const char *name;
    MirOp op;
    MirTy operand;
    bool empty;
  } lengths[] = {{"list_len", MOP_ListLen, MIR_BYTES, false},
                 {"list_is_empty", MOP_ListLen, MIR_BYTES, true},
                 {"str_bytes", MOP_StrBytes, MIR_STR, false},
                 {"str_is_empty", MOP_StrBytes, MIR_STR, true}};
  static const struct {
    const char *name;
    bool (*run)(LowerFn *, const MirValue *, uint32_t, MirTy, MirValue *);
  } ops[] = {{"fsign", float_sign},           {"fcompare", float_compare},
             {"fis_nan", float_is_nan},     {"fis_finite", float_is_finite},
             {"ftruncate_int", float_truncate_to_int},
             {"icompare", int_compare},     {"isign", int_sign},
             {"iabs", int_abs},             {"sized_abs", sized_abs},
             {"widen", int_widen},          {"narrow", int_narrow},
             {"to_float", int_to_float},    {"float_widen", float_widen},
             {"uint_to_float", uint_to_float}};
  const MsSpan op = ms_span_of_text(name);
  for (size_t at = 0; at < MS_COUNT_OF(bits); at++) {
    if (ms_span_is_text(op, bits[at].name)) {
      return bit_op(fn, bits[at].op, bits[at].operands, args, argc, ret, out);
    }
  }
  for (size_t at = 0; at < MS_COUNT_OF(floats); at++) {
    if (ms_span_is_text(op, floats[at].name)) {
      return float_unary(fn, floats[at].op, args, argc, ret, out);
    }
  }
  for (size_t at = 0; at < MS_COUNT_OF(bit_convs); at++) {
    if (ms_span_is_text(op, bit_convs[at].name)) {
      return float_bits_conv(fn, bit_convs[at].from_float, bit_convs[at].width, args, argc, ret, out);
    }
  }
  for (size_t at = 0; at < MS_COUNT_OF(lengths); at++) {
    if (ms_span_is_text(op, lengths[at].name)) {
      return length(fn, lengths[at].op, lengths[at].operand, lengths[at].empty, args, argc, ret, out);
    }
  }
  for (size_t at = 0; at < MS_COUNT_OF(ops); at++) {
    if (ms_span_is_text(op, ops[at].name)) {
      return ops[at].run(fn, args, argc, ret, out);
    }
  }
  return false;
}

static bool int_radix_text(LowerFn *fn, const MirValue *args, uint32_t argc, int64_t radix_val, MirTy ret, MirValue *out) {
  const MirTy ty = argc == 1 ? mir_b_ty(&fn->b, args[0]) : MIR_NONE;
  if (!is_int(ty) || ret != MIR_STR) {
    return false;
  }
  const MirValue val = ty == MIR_INT || ty == MIR_UINT64 ? args[0] : emit1(fn, MOP_Conv, args[0], MIR_INT);
  const MirValue radix = mir_b_iconst(&fn->b, radix_val);
  const MirValue slot = mir_b_slot(&fn->b, MIR_STR);
  const char *name = ty == MIR_UINT64 ? "msrt_uint_to_string_radix" : "msrt_int_to_string_radix";
  const MirValue call_args[3] = {val, radix, slot};
  const uint32_t ext = fn_runtime_extern(fn, fn_rt_name(fn, name), call_args, 3, MIR_UINT8);
  (void)mir_b_call_rt(&fn->b, ext, call_args, 3);
  *out = fn_take(fn, slot, MIR_STR);
  return true;
}

bool fn_inline_scalar_method(LowerFn *fn, MsSpan operation, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  static const struct {
    const char *method;
    const char *op;
  } float_methods[] = {{"is_nan", "fis_nan"},       {"is_finite", "fis_finite"}, {"compare", "fcompare"},
                       {"abs", "fabs"},             {"sign", "fsign"},           {"to_float", "float_widen"},
                       {"to_float64", "float_widen"}, {"truncate_to_int", "ftruncate_int"}};
  static const char *const int_convs[] = {"to_int",   "to_int8",  "to_int16", "to_int32", "to_int64",
                                          "to_uint8", "to_uint16", "to_uint32", "to_uint64"};
  if (argc == 0) {
    return false;
  }
  const MirTy ty = mir_b_ty(&fn->b, args[0]);
  if (is_int(ty)) {
    if (ms_span_is_text(operation, "compare")) return fn_inline_scalar_op(fn, "icompare", args, argc, ret, out);
    if (ms_span_is_text(operation, "sign")) return fn_inline_scalar_op(fn, "isign", args, argc, ret, out);
    if (ms_span_is_text(operation, "abs")) {
      return fn_inline_scalar_op(fn, ty == MIR_INT ? "iabs" : "sized_abs", args, argc, ret, out);
    }
    if (ms_span_is_text(operation, "to_float") || ms_span_is_text(operation, "to_float32")) {
      return fn_inline_scalar_op(fn, ty == MIR_UINT64 ? "uint_to_float" : "to_float", args, argc, ret, out);
    }
    for (size_t at = 0; at < MS_COUNT_OF(int_convs); at++) {
      if (ms_span_is_text(operation, int_convs[at])) {
        if (argc == 1 && is_int(ret) && ty == ret) {
          *out = args[0];
          return true;
        }
        return fn_inline_scalar_op(fn, mir_ty_data(fn->cx->module, ret)->kind == MK_OPT ? "narrow" : "widen",
                                   args, argc, ret, out);
      }
    }
    if (ms_span_is_text(operation, "to_hex")) return int_radix_text(fn, args, argc, 16, ret, out);
    if (ms_span_is_text(operation, "to_binary")) return int_radix_text(fn, args, argc, 2, ret, out);
    return false;
  }
  if (is_float(ty)) {
    for (size_t at = 0; at < MS_COUNT_OF(float_methods); at++) {
      if (ms_span_is_text(operation, float_methods[at].method)) {
        return fn_inline_scalar_op(fn, float_methods[at].op, args, argc, ret, out);
      }
    }
  }
  return false;
}

/* ---- bitwise operators (&, |, ^, ~, <<, >>, >>>) ---- */

bool fn_is_bitwise_op(MsBinaryOp op) {
  return op >= MS_B_BITAND && op <= MS_B_USHR;
}

static MirValue typed_const(LowerFn *fn, int64_t value, MirTy ty) {
  return mir_b_emit0(&fn->b, MOP_IConst, mir_imm_int(value), ty);
}

static MirValue as_type(LowerFn *fn, MirValue count, MirTy ty) {
  return ty == MIR_INT ? count : emit1(fn, MOP_Conv, count, ty);
}

static bool check_count(LowerFn *fn, MirValue count) {
  const MirBlock ok = lower_branch_fail(&fn->b, mir_b_icmp(&fn->b, MCC_LT, count, mir_b_iconst(&fn->b, 0)), true, true);
  const MirValue text = fn_value_repr(fn, count, MIR_INT);
  if (text == MIR_NONE) {
    return false;
  }
  const MirValue prefix = mir_b_str_cstr(&fn->b, "shift count must not be negative, found ");
  const MirValue message = fn_rt_cstr2(fn, "msrt_string_concat", prefix, text, MIR_STR);
  if (message == MIR_NONE) {
    return false;
  }
  (void)fn_rt_cstr1(fn, "msrt_panic", message, MIR_VOID);
  fn_unwind_exit(fn);
  mir_b_switch_to(&fn->b, ok);
  return true;
}

static MirValue wrap(LowerFn *fn, MirValue value, IntShape shape, MirTy ty) {
  if (shape.bits == 64) {
    return value;
  }
  if (!shape.is_signed) {
    return mir_b_binop(&fn->b, MOP_And, value, typed_const(fn, (int64_t)((UINT64_C(1) << shape.bits) - 1), ty));
  }
  const MirValue up = typed_const(fn, 64 - (int64_t)shape.bits, ty);
  return mir_b_binop(&fn->b, MOP_Sshr, mir_b_binop(&fn->b, MOP_Shl, value, up), up);
}

static MirValue shift(LowerFn *fn, MsBinaryOp op, MirValue value, MirValue count, IntShape shape, MirTy ty) {
  if (!check_count(fn, count)) {
    return MIR_NONE;
  }
  const MirValue past = mir_b_icmp(&fn->b, MCC_GT, count, mir_b_iconst(&fn->b, 63));
  if (op == MS_B_SHR && shape.is_signed) {
    const MirValue clamped = mir_b_select(&fn->b, past, mir_b_iconst(&fn->b, 63), count);
    return mir_b_binop(&fn->b, MOP_Sshr, value, as_type(fn, clamped, ty));
  }
  if (op == MS_B_SHL) {
    const MirValue shifted = wrap(fn, mir_b_binop(&fn->b, MOP_Shl, value, as_type(fn, count, ty)), shape, ty);
    return mir_b_select(&fn->b, past, typed_const(fn, 0, ty), shifted);
  }
  const bool narrow_signed = shape.is_signed && shape.bits < 64;
  const MirTy work = narrow_signed ? MIR_INT : ty;
  MirValue bits = value;
  if (narrow_signed) {
    bits = mir_b_binop(&fn->b, MOP_And, emit1(fn, MOP_Conv, value, MIR_INT),
                       mir_b_iconst(&fn->b, (int64_t)((UINT64_C(1) << shape.bits) - 1)));
  }
  const MirValue shifted = mir_b_binop(&fn->b, MOP_Ushr, bits, as_type(fn, count, work));
  const MirValue result = mir_b_select(&fn->b, past, typed_const(fn, 0, work), shifted);
  return narrow_signed ? emit1(fn, MOP_Conv, wrap(fn, result, shape, MIR_INT), ty) : result;
}

MirValue fn_bitwise_binary(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right) {
  const MirTy ty = mir_b_ty(&fn->b, left);
  IntShape shape;
  if (!int_shape(ty, &shape)) {
    (void)fn_fail(fn, "a bitwise operator is lowered only over integers");
    return MIR_NONE;
  }
  switch (op) {
    case MS_B_BITAND: return mir_b_binop(&fn->b, MOP_And, left, right);
    case MS_B_BITOR: return mir_b_binop(&fn->b, MOP_Or, left, right);
    case MS_B_BITXOR: return mir_b_binop(&fn->b, MOP_Xor, left, right);
    default: return shift(fn, op, left, right, shape, ty);
  }
}

MirValue fn_bitwise_not(LowerFn *fn, MirValue operand) {
  const MirTy ty = mir_b_ty(&fn->b, operand);
  IntShape shape;
  if (!int_shape(ty, &shape)) {
    (void)fn_fail(fn, "`~` is lowered only over integers");
    return MIR_NONE;
  }
  const int64_t ones = shape.is_signed || shape.bits == 64 ? -1 : (int64_t)((UINT64_C(1) << shape.bits) - 1);
  return mir_b_binop(&fn->b, MOP_Xor, operand, typed_const(fn, ones, ty));
}
