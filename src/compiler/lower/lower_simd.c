/* compiler/lower/lower_simd.c: the operations of `Simd[T, N]` and the loads and stores that fill and drain one from a list.
 * A vector is plain data in one register: each operation is one MIR vector op over the lanes, never a call. */
#include "compiler/lower/lower_internal.h"

typedef struct SimdOp {
  const char *name;
  int kind; /* a MirVBin; -1 for an operation with a shape of its own */
  int cc;   /* a MirCc for a lane comparison, else -1 */
} SimdOp;

static MirTyKind lane_kind(const LowerFn *fn, MirTy vec) { return (MirTyKind)fn_ty_data(fn, fn_ty_data(fn, vec)->elem)->kind; }
static bool lane_is_float(MirTyKind kind) { return kind == MK_FLOAT || kind == MK_FLOAT32; }
static bool lane_is_unsigned(MirTyKind kind) { return kind == MK_UINT8 || kind == MK_UINT16 || kind == MK_UINT32 || kind == MK_UINT64; }

static MirTy mask_type(LowerFn *fn, MirTy vec) { return mir_ty_vec(fn->cx->module, MIR_BOOL, fn_ty_data(fn, vec)->id); }

static MirValue splat_const(LowerFn *fn, MirTy vec, int64_t bits) {
  const MirTy elem = fn_ty_data(fn, vec)->elem;
  const MirValue lane = elem == MIR_BOOL ? mir_b_bconst(&fn->b, bits != 0) : fn_emit0(fn, MOP_Const, mir_imm_int(bits), elem);
  return mir_b_emit1(&fn->b, MOP_VecSplat, lane, mir_imm_none(), vec);
}

/* Every bit set, in the lane type: `-1` for a signed or 64-bit lane, the largest value for a narrower unsigned one. */
static int64_t all_ones(MirTyKind kind) {
  switch (kind) {
  case MK_UINT8: return 0xff;
  case MK_UINT16: return 0xffff;
  case MK_UINT32: return 0xffffffff;
  default: return -1;
  }
}

static MirValue vec_bin(LowerFn *fn, MirVBin kind, MirValue a, MirValue b) {
  return mir_b_emit2(&fn->b, MOP_VecBin, a, b, mir_imm_kind((uint32_t)kind), fn_val_ty(fn, a));
}

static MirValue vec_cmp(LowerFn *fn, MirCc cc, MirValue a, MirValue b) {
  return mir_b_emit2(&fn->b, MOP_VecCmp, a, b, mir_imm_cc(cc), mask_type(fn, fn_val_ty(fn, a)));
}

/* `any`, `all` and `bitmask` over integer lanes read each lane as true when it is not zero. */
static MirValue vec_truth(LowerFn *fn, MirValue v, MirVRed kind) {
  const MirTy ty = fn_val_ty(fn, v);
  const MirValue mask = lane_kind(fn, ty) == MK_BOOL ? v : vec_cmp(fn, MCC_NE, v, splat_const(fn, ty, 0));
  return mir_b_emit1(&fn->b, MOP_VecReduce, mask, mir_imm_kind((uint32_t)kind), kind == MVR_MASK ? MIR_INT : MIR_BOOL);
}

static uint32_t lane_bits(MirTyKind kind) {
  switch (kind) {
  case MK_INT8: case MK_UINT8: return 8;
  case MK_INT16: case MK_UINT16: return 16;
  case MK_INT32: case MK_UINT32: return 32;
  default: return 64;
  }
}

/* `v.shift_left(count)` and `v.shift_right(count)` shift every lane by one count, as the scalar `<<` and `>>` do: a negative
 * count faults and a count of the lane width or more shifts every bit out (a signed right shift keeps the sign). Unsigned lanes
 * shift right logically and signed lanes arithmetically. */
static MirValue vec_shift(LowerFn *fn, MirValue v, MirValue count, bool left) {
  const MirTy vec = fn_val_ty(fn, v);
  const MirTyKind kind = lane_kind(fn, vec);
  const int64_t last = (int64_t)lane_bits(kind) - 1;
  const MirBlock ok = lower_branch_fail(&fn->b, mir_b_icmp(&fn->b, MCC_LT, count, mir_b_iconst(&fn->b, 0)), true, true);
  if (!fn_panic_with_repr(fn, "shift count must not be negative, found ", count, MIR_INT)) return MIR_NONE;
  mir_b_switch_to(&fn->b, ok);
  const MirValue past = mir_b_icmp(&fn->b, MCC_GT, count, mir_b_iconst(&fn->b, last));
  const MirTy elem = fn_ty_data(fn, vec)->elem;
  MirValue amount = mir_b_select(&fn->b, past, mir_b_iconst(&fn->b, last), count);
  if (elem != MIR_INT) amount = mir_b_emit1(&fn->b, MOP_Conv, amount, mir_imm_none(), elem);
  const MirVBin op = left ? MVB_SHL : lane_is_unsigned(kind) ? MVB_LSHR : MVB_ASHR;
  const MirValue shifted = vec_bin(fn, op, v, mir_b_emit1(&fn->b, MOP_VecSplat, amount, mir_imm_none(), vec));
  if (op == MVB_ASHR) return shifted;
  const MirValue cleared = mir_b_emit1(&fn->b, MOP_VecSplat, past, mir_imm_none(), mask_type(fn, vec));
  return mir_b_emit3(&fn->b, MOP_VecSelect, cleared, splat_const(fn, vec, 0), shifted, mir_imm_none(), vec);
}

static MirValue vec_shuffle(LowerFn *fn, MirVShuf kind, int64_t amount, MirValue a, MirValue b) {
  MirImm imm = mir_imm_kind((uint32_t)kind);
  imm.i = amount;
  return mir_b_emit2(&fn->b, MOP_VecShuffle, a, b, imm, fn_val_ty(fn, a));
}

/* `v.rotate_lanes(count)`: lane `i` of the result is lane `i + count` of `v`, wrapping. A written count is one shuffle; any other
 * count picks among the rotations by the count's low bits (a lane count is a power of two), which folds once the count is known. */
static MirValue vec_rotate(LowerFn *fn, MirValue v, MirValue count) {
  const MirTy vec = fn_val_ty(fn, v);
  const int64_t lanes = (int64_t)fn_ty_data(fn, vec)->id;
  const MirInst *def = mir_b_def_inst(&fn->b, count, NULL);
  if (def != NULL && def->op == MOP_Const && def->imm.tag == MI_INT) return vec_shuffle(fn, MVS_ROT, def->imm.i & (lanes - 1), v, v);
  const MirValue low = mir_b_binop(&fn->b, MOP_And, count, mir_b_iconst(&fn->b, lanes - 1));
  MirValue result = v;
  for (int64_t k = 1; k < lanes; k++) {
    const MirValue here = mir_b_emit1(&fn->b, MOP_VecSplat, mir_b_icmp(&fn->b, MCC_EQ, low, mir_b_iconst(&fn->b, k)), mir_imm_none(), mask_type(fn, vec));
    result = mir_b_emit3(&fn->b, MOP_VecSelect, here, vec_shuffle(fn, MVS_ROT, k, v, v), result, mir_imm_none(), vec);
  }
  return result;
}

bool fn_simd_method(LowerFn *fn, MsSpan op, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  static const SimdOp OPS[] = {
      {"add", MVB_ADD, -1}, {"subtract", MVB_SUB, -1}, {"multiply", MVB_MUL, -1}, {"divide", MVB_DIV, -1},
      {"bit_and", MVB_AND, -1}, {"bit_or", MVB_OR, -1}, {"bit_xor", MVB_XOR, -1},
      {"equal_lanes", -1, MCC_EQ}, {"not_equal_lanes", -1, MCC_NE}, {"less_lanes", -1, MCC_LT},
      {"less_equal_lanes", -1, MCC_LE}, {"greater_lanes", -1, MCC_GT}, {"greater_equal_lanes", -1, MCC_GE},
  };
  const MirTy vec = fn_val_ty(fn, args[0]);
  const MirTyKind lane = lane_kind(fn, vec);
  for (size_t i = 0; i < MS_COUNT_OF(OPS); i++) {
    if (!ms_span_is_text(op, OPS[i].name) || argc != 2) continue;
    if (OPS[i].kind >= 0) return *out = vec_bin(fn, (MirVBin)OPS[i].kind, args[0], args[1]), true;
    const MirCc cc = lane_is_unsigned(lane) ? mir_cc_unsigned((MirCc)OPS[i].cc) : (MirCc)OPS[i].cc;
    return *out = vec_cmp(fn, cc, args[0], args[1]), true;
  }
  if ((ms_span_is_text(op, "min") || ms_span_is_text(op, "max")) && argc == 2) {
    const bool low = ms_span_is_text(op, "min");
    const MirVBin kind = lane_is_float(lane) ? (low ? MVB_FMIN : MVB_FMAX) : lane_is_unsigned(lane) ? (low ? MVB_UMIN : MVB_UMAX) : (low ? MVB_SMIN : MVB_SMAX);
    return *out = vec_bin(fn, kind, args[0], args[1]), true;
  }
  if (ms_span_is_text(op, "bit_not") && argc == 1) {
    return *out = vec_bin(fn, MVB_XOR, args[0], splat_const(fn, vec, lane == MK_BOOL ? 1 : all_ones(lane))), true;
  }
  if (ms_span_is_text(op, "negate") && argc == 1) { /* 0 - x; for floats -0.0 - x, which also flips the sign of zero */
    MirValue zero;
    if (lane_is_float(lane)) {
      const double minus_zero = -0.0;
      MirImm imm = {.tag = MI_FLOAT};
      __builtin_memcpy(&imm.i, &minus_zero, sizeof minus_zero);
      zero = mir_b_emit1(&fn->b, MOP_VecSplat, fn_emit0(fn, MOP_Const, imm, fn_ty_data(fn, vec)->elem), mir_imm_none(), vec);
    } else {
      zero = splat_const(fn, vec, 0);
    }
    return *out = vec_bin(fn, MVB_SUB, zero, args[0]), true;
  }
  if (ms_span_is_text(op, "select") && argc == 3) {
    return *out = mir_b_emit3(&fn->b, MOP_VecSelect, args[1], args[0], args[2], mir_imm_none(), vec), true;
  }
  if (ms_span_is_text(op, "lane") && argc == 2) {
    const MirValue at = fn_checked_emit2(fn, MOP_BoundsChk, args[1], mir_b_iconst(&fn->b, (int64_t)fn_ty_data(fn, vec)->id), mir_imm_none(), MIR_INT);
    return *out = mir_b_emit2(&fn->b, MOP_VecLane, args[0], at, mir_imm_none(), fn_ty_data(fn, vec)->elem), true;
  }
  if ((ms_span_is_text(op, "shift_left") || ms_span_is_text(op, "shift_right")) && argc == 2) {
    return (*out = vec_shift(fn, args[0], args[1], ms_span_is_text(op, "shift_left"))) != MIR_NONE;
  }
  if (ms_span_is_text(op, "rotate_lanes") && argc == 2) return *out = vec_rotate(fn, args[0], args[1]), true;
  if (ms_span_is_text(op, "reverse_lanes") && argc == 1) return *out = vec_shuffle(fn, MVS_REVERSE, 0, args[0], args[0]), true;
  if (argc == 2) {
    static const struct { const char *name; MirVShuf kind; } SHUFFLES[] = {{"interleave_low", MVS_ZIP_LO}, {"interleave_high", MVS_ZIP_HI},
                                                                           {"even_lanes", MVS_EVEN}, {"odd_lanes", MVS_ODD}};
    for (size_t i = 0; i < MS_COUNT_OF(SHUFFLES); i++) {
      if (ms_span_is_text(op, SHUFFLES[i].name)) return *out = vec_shuffle(fn, SHUFFLES[i].kind, 0, args[0], args[1]), true;
    }
  }
  if (ms_span_is_text(op, "bitmask") && argc == 1) {
    return *out = vec_truth(fn, args[0], MVR_MASK), true;
  }
  if ((ms_span_is_text(op, "any") || ms_span_is_text(op, "all")) && argc == 1) {
    return *out = vec_truth(fn, args[0], ms_span_is_text(op, "any") ? MVR_ANY : MVR_ALL), true;
  }
  (void)ret;
  return false;
}

/* `a + b`, `a == b` and the other operators on vectors are the lane-wise methods of the same meaning. */
bool fn_simd_operator(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirValue *out) {
  const char *method = ms_simd_binary_method(op);
  const MirValue args[2] = {left, right};
  return method != NULL && fn_simd_method(fn, ms_span_of_text(method), args, 2, MIR_NONE, out);
}

/* `-v`, `~v` and `not mask` are the methods `negate` and `bit_not`. */
bool fn_simd_unary(LowerFn *fn, MsUnaryOp op, MirValue operand, MirValue *out) {
  const char *method = ms_simd_unary_method(op);
  return method != NULL && fn_simd_method(fn, ms_span_of_text(method), &operand, 1, MIR_NONE, out);
}

/* The checked start of the vector `list[index ..< index + N]`: both ends are checked against the list. */
MirValue fn_simd_check_range(LowerFn *fn, MirValue list, MirValue index, MirTy vec) {
  if (fn_val_ty(fn, index) == MIR_UINT64) index = mir_b_emit1(&fn->b, MOP_Conv, index, mir_imm_none(), MIR_INT);
  const MirValue length = mir_b_list_len(&fn->b, list);
  const MirValue first = fn_checked_emit2(fn, MOP_BoundsChk, index, length, mir_imm_none(), MIR_INT);
  const MirValue last = mir_b_binop(&fn->b, MOP_IAdd, first, mir_b_iconst(&fn->b, (int64_t)fn_ty_data(fn, vec)->id - 1));
  (void)fn_checked_emit2(fn, MOP_BoundsChk, last, length, mir_imm_none(), MIR_INT);
  return first;
}

MirValue fn_simd_load(LowerFn *fn, MirValue list, MirValue index, MirTy vec) {
  const MirValue first = fn_simd_check_range(fn, list, index, vec);
  return mir_b_emit1(&fn->b, MOP_VecLoad, mir_b_emit2(&fn->b, MOP_ListAddrU, list, first, mir_imm_none(), MIR_PTR), mir_imm_none(), vec);
}

/* Writes the vector over the elements of `list` from `first`, a start `fn_simd_check_range` already checked: a store takes the
 * list out of its slot, so no fault may come between the take and the put back. */
void fn_simd_store(LowerFn *fn, MirValue list, MirValue first, MirValue vec) {
  const MirValue address = mir_b_emit2(&fn->b, MOP_ListAddrU, list, first, mir_imm_none(), MIR_PTR);
  (void)mir_b_emit(&fn->b, MOP_VecStore, (const MirValue[2]){address, vec}, 2, mir_imm_none(), MIR_NONE);
}

/* `Simd[T, N](fill: x)`: every lane holds `x`. */
MirValue fn_simd_fill(LowerFn *fn, MirValue lane, MirTy vec) {
  return mir_b_emit1(&fn->b, MOP_VecSplat, lane, mir_imm_none(), vec);
}
