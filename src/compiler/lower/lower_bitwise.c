/* compiler/lower/lower_bitwise.c: the bitwise operators `&`, `|`, `^`, `~`, `<<` and `>>` over the integer types.
 * Every integer lives in a 64-bit register (a sized one sign- or zero-extended), so `&`, `|`, `^` and a signed `~` are
 * one MIR instruction whatever the type; the shifts add the count rules and, for a sized type, the wrap. */
#include "compiler/lower/lower_fn.h"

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

bool fn_is_bitwise_op(MsBinaryOp op) {
  return op >= MS_B_BITAND && op <= MS_B_USHR;
}

static MirValue typed_const(LowerFn *fn, int64_t value, MirTy ty) {
  return mir_b_emit0(&fn->b, MOP_IConst, mir_imm_int(value), ty);
}

/* `count` as a value of integer type `ty`: `Conv` only retypes the register, and a count past 63 is discarded by the caller. */
static MirValue as_type(LowerFn *fn, MirValue count, MirTy ty) {
  return ty == MIR_INT ? count : fn_emit1(fn, MOP_Conv, count, mir_imm_none(), ty);
}

/* Faults with the count when it is negative; a shift by a negative count has no meaning. */
static bool check_count(LowerFn *fn, MirValue count) {
  const MirBlock fault = mir_b_new_block(&fn->b);
  const MirBlock ok = mir_b_new_block(&fn->b);
  mir_b_cond_enter(&fn->b, mir_b_icmp(&fn->b, MCC_LT, count, mir_b_iconst(&fn->b, 0)), fault, ok);
  fn->b.func.blocks.ptr[fault].cold = true;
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

/* The low `bits` of a value the shift left may have pushed past its type, written back as that type's value. */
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

/* `value << count`, `value >> count` (arithmetic for a signed type) and `value >>> count` (logical). A count of the
 * type's width or more shifts every bit out, leaving 0 (or the sign, for `>>` of a negative signed value); a negative
 * count faults. */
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
  /* A logical shift right. A sized signed value is sign-extended in its register, so it is cut to its own width first
   * and sign-extended again after. */
  const bool narrow_signed = shape.is_signed && shape.bits < 64;
  const MirTy work = narrow_signed ? MIR_INT : ty;
  MirValue bits = value;
  if (narrow_signed) {
    bits = mir_b_binop(&fn->b, MOP_And, fn_emit1(fn, MOP_Conv, value, mir_imm_none(), MIR_INT),
                       mir_b_iconst(&fn->b, (int64_t)((UINT64_C(1) << shape.bits) - 1)));
  }
  const MirValue shifted = mir_b_binop(&fn->b, MOP_Ushr, bits, as_type(fn, count, work));
  const MirValue result = mir_b_select(&fn->b, past, typed_const(fn, 0, work), shifted);
  return narrow_signed ? fn_emit1(fn, MOP_Conv, wrap(fn, result, shape, MIR_INT), mir_imm_none(), ty) : result;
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

/* `~value`: every bit of the type flips, so an unsigned sized value flips only its own width. */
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
