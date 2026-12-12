/* compiler/lower/lower_native.c: standard native operations, inline scalar MIR/bitwise ops, and runtime calls. */
#include "compiler/lower/lower_internal.h"
#include "compiler/own/own.h"
#include "compiler/mir/mir_analysis.h"

/* ---- inline scalar ops & bitwise operators (`@op=...`, &, |, ^, ~, <<, >>, >>>) ---- */

typedef struct { unsigned bits; bool is_signed; } IntShape;

static bool int_shape(MirTy ty, IntShape *out) {
  static const IntShape SHAPES[MIR_BUILTIN_TYPES] = {
      [MIR_INT] = {64, true},   [MIR_INT8] = {8, true},   [MIR_INT16] = {16, true},  [MIR_INT32] = {32, true},
      [MIR_UINT8] = {8, false}, [MIR_UINT16] = {16, false}, [MIR_UINT32] = {32, false}, [MIR_UINT64] = {64, false},
  };
  if (ty >= MIR_BUILTIN_TYPES || SHAPES[ty].bits == 0) return false;
  *out = SHAPES[ty];
  return true;
}

static bool is_int(MirTy ty) { IntShape s; return int_shape(ty, &s); }
static bool is_float(MirTy ty) { return ty == MIR_FLOAT || ty == MIR_FLOAT32; }
static MirValue emit1(LowerFn *fn, MirOp op, MirValue v, MirTy ty) { return fn_checked_emit(fn, op, &v, 1, (MirImm){0}, ty); }
static MirValue cast1(LowerFn *fn, MirCast kind, MirValue v, MirTy ty) { return fn_checked_emit(fn, MOP_Cast, &v, 1, mir_imm_cast(kind, 0), ty); }
static MirValue typed_const(LowerFn *fn, int64_t v, MirTy ty) { return fn_emit0(fn, MOP_Const, mir_imm_int(v), ty); }
static MirValue as_type(LowerFn *fn, MirValue v, MirTy ty) { return ty == MIR_INT ? v : emit1(fn, MOP_Conv, v, ty); }
static MirValue fcmp(LowerFn *fn, MirCc cc, MirValue l, MirValue r) { return mir_b_emit2(&fn->b, MOP_FCmp, l, r, mir_imm_cc(cc), MIR_BOOL); }
static MirValue float_const(LowerFn *fn, double value, MirTy ty) {
  MirImm imm = {.tag = MI_FLOAT};
  __builtin_memcpy(&imm.i, &value, sizeof value);
  return mir_b_emit0(&fn->b, MOP_Const, imm, ty);
}
static MirValue order_val(LowerFn *fn, MirValue gt, MirValue lt) {
  return mir_b_binop(&fn->b, MOP_ISub, cast1(fn, MCA_B2I, gt, MIR_INT), cast1(fn, MCA_B2I, lt, MIR_INT));
}

typedef enum {
  SK_BIT, SK_SHIFT, SK_BITCOUNT, SK_FUNARY, SK_FBITS, SK_BITSF, SK_LEN,
  SK_FSIGN, SK_FCOMPARE, SK_FNAN, SK_FFINITE, SK_FTRUNC_INT,
  SK_ICOMPARE, SK_ISIGN, SK_IABS, SK_SIZED_ABS,
  SK_WIDEN, SK_NARROW, SK_TO_FLOAT, SK_F32_WIDEN, SK_U64_TO_FLOAT,
} ScalarKind;

bool fn_inline_scalar_op(LowerFn *fn, const char *name, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  static const struct { const char *name; ScalarKind sk; MirOp op; int64_t param; } TABLE[] = {
      {"rotl", SK_SHIFT, MOP_Shift, MSH_ROTL}, {"rotr", SK_SHIFT, MOP_Shift, MSH_ROTR},
      {"popcnt", SK_BITCOUNT, MOP_BitCount, MBC_POPCNT}, {"clz", SK_BITCOUNT, MOP_BitCount, MBC_CLZ},
      {"ctz", SK_BITCOUNT, MOP_BitCount, MBC_CTZ},    {"iadd", SK_BIT, MOP_IAdd, 2},
      {"isub", SK_BIT, MOP_ISub, 2},          {"imul", SK_BIT, MOP_IMul, 2},
      {"fabs", SK_FUNARY, MOP_FUn, MFU_ABS},  {"fsqrt", SK_FUNARY, MOP_FUn, MFU_SQRT},
      {"ffloor", SK_FUNARY, MOP_FUn, MFU_FLOOR}, {"fceil", SK_FUNARY, MOP_FUn, MFU_CEIL},
      {"ftrunc", SK_FUNARY, MOP_FUn, MFU_TRUNC},
      {"float_bits", SK_FBITS, MOP_Cast, 64},       {"float32_bits", SK_FBITS, MOP_Cast, 32},
      {"bits_float", SK_BITSF, MOP_Cast, 64},       {"float32_bits_float", SK_BITSF, MOP_Cast, 32},
      {"list_len", SK_LEN, MOP_Leaf, 0},            {"list_is_empty", SK_LEN, MOP_Leaf, 1},
      {"str_bytes", SK_LEN, MOP_StrBytes, 0},       {"str_is_empty", SK_LEN, MOP_StrBytes, 1},
      {"fsign", SK_FSIGN, 0, 0},              {"fcompare", SK_FCOMPARE, 0, 0},
      {"fis_nan", SK_FNAN, 0, 0},             {"fis_finite", SK_FFINITE, 0, 0},
      {"ftruncate_int", SK_FTRUNC_INT, 0, 0}, {"icompare", SK_ICOMPARE, 0, 0},
      {"isign", SK_ISIGN, 0, 0},              {"iabs", SK_IABS, 0, 0},
      {"sized_abs", SK_SIZED_ABS, 0, 0},      {"widen", SK_WIDEN, 0, 0},
      {"narrow", SK_NARROW, 0, 0},            {"to_float", SK_TO_FLOAT, 0, 0},
      {"float_widen", SK_F32_WIDEN, 0, 0},    {"uint_to_float", SK_U64_TO_FLOAT, 0, 0},
  };
  const MsSpan op = ms_span_of_text(name);
  size_t hit = MS_COUNT_OF(TABLE);
  for (size_t i = 0; i < MS_COUNT_OF(TABLE); i++) if (ms_span_is_text(op, TABLE[i].name)) { hit = i; break; }
  if (hit == MS_COUNT_OF(TABLE)) return false;
  const MirTy t0 = argc >= 1 ? fn_val_ty(fn, args[0]) : MIR_NONE;
  const MirTy t1 = argc >= 2 ? fn_val_ty(fn, args[1]) : MIR_NONE;
  const MirOp mop = TABLE[hit].op;
  const int64_t p = TABLE[hit].param;
  switch (TABLE[hit].sk) {
  case SK_BIT:
    if (argc != (uint32_t)p || ret != MIR_INT || t0 != MIR_INT) return false;
    *out = fn_checked_emit(fn, mop, args, argc, (MirImm){0}, t0);
    return true;
  case SK_SHIFT:
    if (argc != 2 || ret != MIR_INT || t0 != MIR_INT) return false;
    *out = fn_checked_emit(fn, mop, args, argc, mir_imm_kind((uint32_t)p), t0);
    return true;
  case SK_BITCOUNT:
    if (argc != 1 || ret != MIR_INT || t0 != MIR_INT) return false;
    *out = fn_checked_emit(fn, mop, args, argc, mir_imm_kind((uint32_t)p), t0);
    return true;
  case SK_FUNARY:
    if (argc != 1 || !is_float(t0) || ret != t0) return false;
    *out = fn_checked_emit(fn, mop, args, 1, mir_imm_kind((uint32_t)p), ret);
    return true;
  case SK_FBITS:
    if (argc != 1 || !is_float(t0) || ret != MIR_INT) return false;
    *out = mir_b_emit1(&fn->b, mop, args[0], mir_imm_cast(MCA_FBITS, p), ret);
    return true;
  case SK_BITSF:
    if (argc != 1 || t0 != MIR_INT || !is_float(ret)) return false;
    *out = mir_b_emit1(&fn->b, mop, args[0], mir_imm_cast(MCA_BITSF, p), ret);
    return true;
  case SK_LEN:
    if (argc != 1 || ret != (p ? MIR_BOOL : MIR_UINT64) || !(mop == MOP_StrBytes ? t0 == MIR_STR : (t0 == MIR_BYTES || fn_ty_data(fn, t0)->kind == MK_LIST))) return false;
    *out = mop == MOP_Leaf ? mir_b_list_len(&fn->b, args[0]) : emit1(fn, mop, args[0], MIR_INT);
    if (p) *out = mir_b_icmp(&fn->b, MCC_EQ, *out, mir_b_iconst(&fn->b, 0));
    else *out = mir_b_emit1(&fn->b, MOP_Conv, *out, mir_imm_none(), MIR_UINT64);
    return true;
  case SK_FSIGN:
    if (argc != 1 || !is_float(t0) || ret != t0) return false;
    { const MirValue z = float_const(fn, 0.0, t0);
      *out = mir_b_select(&fn->b, fcmp(fn, MCC_GT, args[0], z), float_const(fn, 1.0, t0),
                          mir_b_select(&fn->b, fcmp(fn, MCC_LT, args[0], z), float_const(fn, -1.0, t0), args[0])); }
    return true;
  case SK_FCOMPARE:
    if (argc != 2 || !is_float(t0) || t1 != t0 || ret != MIR_INT) return false;
    *out = mir_b_binop(&fn->b, MOP_IAdd, order_val(fn, fcmp(fn, MCC_GT, args[0], args[1]), fcmp(fn, MCC_LT, args[0], args[1])),
                       order_val(fn, fcmp(fn, MCC_NE, args[0], args[0]), fcmp(fn, MCC_NE, args[1], args[1])));
    return true;
  case SK_FNAN:
    if (argc != 1 || !is_float(t0) || ret != MIR_BOOL) return false;
    *out = fcmp(fn, MCC_NE, args[0], args[0]);
    return true;
  case SK_FFINITE:
    if (argc != 1 || !is_float(t0) || ret != MIR_BOOL) return false;
    *out = fcmp(fn, MCC_EQ, mir_b_emit2(&fn->b, MOP_FBin, args[0], args[0], mir_imm_kind(MFB_SUB), t0), float_const(fn, 0.0, t0));
    return true;
  case SK_FTRUNC_INT:
    if (argc != 1 || !is_float(t0) || fn_ty_data(fn, ret)->is_opt == false || fn_ty_data(fn, ret)->elem != MIR_INT) return false;
    *out = cast1(fn, MCA_F2I_OPT, args[0], ret);
    return true;
  case SK_ICOMPARE:
    if (argc != 2 || !is_int(t0) || t1 != t0 || ret != MIR_INT) return false;
    *out = order_val(fn, mir_b_icmp(&fn->b, MCC_GT, args[0], args[1]), mir_b_icmp(&fn->b, MCC_LT, args[0], args[1]));
    return true;
  case SK_ISIGN:
    if (argc != 1 || !is_int(t0) || t0 == MIR_UINT64 || !is_int(ret)) return false;
    { const MirValue z = as_type(fn, mir_b_iconst(&fn->b, 0), t0);
      *out = as_type(fn, order_val(fn, mir_b_icmp(&fn->b, MCC_GT, args[0], z), mir_b_icmp(&fn->b, MCC_LT, args[0], z)), ret); }
    return true;
  case SK_IABS:
    if (argc != 1 || t0 != MIR_INT || ret != MIR_INT) return false;
    *out = mir_b_select(&fn->b, mir_b_icmp(&fn->b, MCC_LT, args[0], mir_b_iconst(&fn->b, 0)), fn_checked_emit2(fn, MOP_ISubChk, typed_const(fn, 0, MIR_INT), args[0], mir_imm_none(), MIR_INT), args[0]);
    return true;
  case SK_SIZED_ABS:
    if (argc != 1 || (t0 != MIR_INT8 && t0 != MIR_INT16 && t0 != MIR_INT32) || ret != t0) return false;
    { const MirValue w = emit1(fn, MOP_Conv, args[0], MIR_INT);
      *out = emit1(fn, MOP_NarrowChk, mir_b_select(&fn->b, mir_b_icmp(&fn->b, MCC_LT, w, mir_b_iconst(&fn->b, 0)), mir_b_binop(&fn->b, MOP_ISub, mir_b_iconst(&fn->b, 0), w), w), ret); }
    return true;
  case SK_WIDEN:
    if (argc != 1 || !is_int(t0) || !is_int(ret) || t0 == MIR_UINT64) return false;
    /* A signed source would reinterpret its negatives as huge `UInt` values. */
    if (ret == MIR_UINT64 && (t0 == MIR_INT || t0 == MIR_INT8 || t0 == MIR_INT16 || t0 == MIR_INT32)) return false;
    *out = t0 == ret ? args[0] : emit1(fn, MOP_Conv, args[0], ret);
    return true;
  case SK_NARROW:
    if (argc != 1 || !is_int(t0) || fn_ty_data(fn, ret)->is_opt == false || !is_int(fn_ty_data(fn, ret)->elem)) return false;
    *out = cast1(fn, MCA_NARROW_OPT, args[0], ret);
    return true;
  case SK_TO_FLOAT:
    if (argc != 1 || !is_int(t0) || t0 == MIR_UINT64 || !is_float(ret)) return false;
    *out = cast1(fn, MCA_I2F, args[0], ret);
    return true;
  case SK_F32_WIDEN:
    if (argc != 1 || t0 != MIR_FLOAT32 || ret != MIR_FLOAT) return false;
    *out = emit1(fn, MOP_Conv, args[0], MIR_FLOAT);
    return true;
  case SK_U64_TO_FLOAT:
    if (argc != 1 || t0 != MIR_UINT64 || !is_float(ret)) return false;
    *out = cast1(fn, MCA_U2F, args[0], ret);
    return true;
  }
  return false;
}

static MirValue wrap_bits(LowerFn *fn, MirValue v, IntShape shape, MirTy ty);

static bool inline_scalar_method(LowerFn *fn, MsSpan op, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out) {
  static const struct { const char *method, *op; } FLOAT_OPS[] = {
      {"is_nan", "fis_nan"}, {"is_finite", "fis_finite"}, {"compare", "fcompare"}, {"abs", "fabs"},
      {"sign", "fsign"},     {"to_float", "float_widen"}, {"to_float64", "float_widen"}, {"truncate_to_int", "ftruncate_int"},
  };
  static const char *const INT_CONVS[] = {"to_int", "to_int8", "to_int16", "to_int32", "to_int64", "to_uint8", "to_uint16", "to_uint32", "to_uint64"};
  if (argc == 0) return false;
  const MirTy ty = fn_val_ty(fn, args[0]);
  if (fn_ty_data(fn, ty)->kind == MK_VEC) return fn_simd_method(fn, op, args, argc, ret, out);
  if (is_int(ty)) {
    if (ms_span_is_text(op, "compare")) return fn_inline_scalar_op(fn, "icompare", args, argc, ret, out);
    if (ms_span_is_text(op, "sign")) return fn_inline_scalar_op(fn, "isign", args, argc, ret, out);
    if (ms_span_is_text(op, "abs")) return fn_inline_scalar_op(fn, ty == MIR_INT ? "iabs" : "sized_abs", args, argc, ret, out);
    if (ms_span_is_text(op, "to_float") || ms_span_is_text(op, "to_float32")) {
      return fn_inline_scalar_op(fn, ty == MIR_UINT64 ? "uint_to_float" : "to_float", args, argc, ret, out);
    }
    if (argc == 1 && is_int(ret) && ms_span_ends_with_text(op, "_wrapping")) {
      /* `to_uint8_wrapping()` and friends keep the low bits; the conversion op truncates. */
      IntShape shape;
      if (!int_shape(ret, &shape)) return false;
      const MirValue wide = ty == ret ? args[0] : emit1(fn, MOP_Conv, args[0], ret);
      return *out = wrap_bits(fn, wide, shape, ret), true;
    }
    for (size_t i = 0; i < MS_COUNT_OF(INT_CONVS); i++) {
      if (ms_span_is_text(op, INT_CONVS[i])) {
        if (argc == 1 && is_int(ret) && ty == ret) return *out = args[0], true;
        return fn_inline_scalar_op(fn, fn_ty_data(fn, ret)->is_opt ? "narrow" : "widen", args, argc, ret, out);
      }
    }
    const int64_t radix = ms_span_is_text(op, "to_hex") ? 16 : ms_span_is_text(op, "to_binary") ? 2 : 0;
    if (radix != 0 && argc == 1 && ret == MIR_STR) {
      const MirValue slot = mir_b_slot(&fn->b, MIR_STR);
      const MirValue call_args[3] = {as_type(fn, args[0], ty == MIR_UINT64 ? MIR_UINT64 : MIR_INT), mir_b_iconst(&fn->b, radix), slot};
      (void)mir_b_call_rt(&fn->b, fn_runtime_extern(fn, fn_rt_name(fn, ty == MIR_UINT64 ? "msrt_uint_to_string_radix" : "msrt_int_to_string_radix"), call_args, 3, MIR_UINT8), call_args, 3);
      *out = fn_take(fn, slot, MIR_STR);
      return true;
    }
    return false;
  }
  if (is_float(ty)) {
    for (size_t i = 0; i < MS_COUNT_OF(FLOAT_OPS); i++) if (ms_span_is_text(op, FLOAT_OPS[i].method)) return fn_inline_scalar_op(fn, FLOAT_OPS[i].op, args, argc, ret, out);
  }
  return false;
}

bool fn_is_bitwise_op(MsBinaryOp op) { return op >= MS_B_BITAND && op <= MS_B_USHR; }

static MirValue wrap_bits(LowerFn *fn, MirValue v, IntShape shape, MirTy ty) {
  if (shape.bits == 64) return v;
  if (!shape.is_signed) return mir_b_binop(&fn->b, MOP_And, v, typed_const(fn, (int64_t)((UINT64_C(1) << shape.bits) - 1), ty));
  const MirValue up = typed_const(fn, 64 - (int64_t)shape.bits, ty);
  return mir_b_shift(&fn->b, MSH_SSHR, mir_b_shift(&fn->b, MSH_SHL, v, up), up);
}

static MirValue shift_bits(LowerFn *fn, MsBinaryOp op, MirValue value, MirValue count, IntShape shape, MirTy ty) {
  const MirBlock ok = lower_branch_fail(&fn->b, mir_b_icmp(&fn->b, MCC_LT, count, mir_b_iconst(&fn->b, 0)), true, true);
  if (!fn_panic_with_repr(fn, "shift count must not be negative, found ", count, MIR_INT)) return MIR_NONE;
  mir_b_switch_to(&fn->b, ok);
  const MirValue past = mir_b_icmp(&fn->b, MCC_GT, count, mir_b_iconst(&fn->b, 63));
  if (op == MS_B_SHR && shape.is_signed) {
    return mir_b_shift(&fn->b, MSH_SSHR, value, as_type(fn, mir_b_select(&fn->b, past, mir_b_iconst(&fn->b, 63), count), ty));
  }
  if (op == MS_B_SHL) {
    return mir_b_select(&fn->b, past, typed_const(fn, 0, ty), wrap_bits(fn, mir_b_shift(&fn->b, MSH_SHL, value, as_type(fn, count, ty)), shape, ty));
  }
  const bool narrow_s = shape.is_signed && shape.bits < 64;
  const MirTy work = narrow_s ? MIR_INT : ty;
  MirValue bits = narrow_s ? mir_b_binop(&fn->b, MOP_And, emit1(fn, MOP_Conv, value, MIR_INT), mir_b_iconst(&fn->b, (int64_t)((UINT64_C(1) << shape.bits) - 1))) : value;
  const MirValue res = mir_b_select(&fn->b, past, typed_const(fn, 0, work), mir_b_shift(&fn->b, MSH_USHR, bits, as_type(fn, count, work)));
  return narrow_s ? emit1(fn, MOP_Conv, wrap_bits(fn, res, shape, MIR_INT), ty) : res;
}

MirValue fn_bitwise_binary(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right) {
  const MirTy ty = fn_val_ty(fn, left);
  IntShape shape;
  if (!int_shape(ty, &shape)) return fn_fail_val(fn, "a bitwise operator is lowered only over integers");
  if (op == MS_B_BITAND) return mir_b_binop(&fn->b, MOP_And, left, right);
  if (op == MS_B_BITOR) return mir_b_binop(&fn->b, MOP_Or, left, right);
  if (op == MS_B_BITXOR) return mir_b_binop(&fn->b, MOP_Xor, left, right);
  return shift_bits(fn, op, left, right, shape, ty);
}

MirValue fn_bitwise_not(LowerFn *fn, MirValue operand) {
  const MirTy ty = fn_val_ty(fn, operand);
  IntShape shape;
  if (!int_shape(ty, &shape)) return fn_fail_val(fn, "`~` is lowered only over integers");
  return mir_b_binop(&fn->b, MOP_Xor, operand, typed_const(fn, (shape.is_signed || shape.bits == 64) ? -1 : (int64_t)((UINT64_C(1) << shape.bits) - 1), ty));
}

/* ---- runtime native calls & list/string fast paths ---- */

static MsSpan receiver_type_span(const LowerFn *fn, MsTy receiver) {
  const MsTyTable *types = &fn->cx->program->types;
  const char *builtin_name = ms_builtin_name(ms_ty_builtin(types, receiver));
  return builtin_name[0] != '\0' ? ms_span_of_text(builtin_name) : ms_names_span(fn->cx->program->names, ms_ty_row(types, receiver)->name);
}

static MsName runtime_name(LowerFn *fn, MsTy receiver, MsSpan operation) {
  if (ms_span_is_text(operation, "slice") && ms_ty_is(&fn->cx->program->types, receiver, MS_BUILTIN_List)) {
    operation = ms_span_of_text("slice_view"); /* a list's slice is a view of it */
  }
  return lower_rt_type_op_name(fn->cx, "msrt_", receiver_type_span(fn, receiver), operation);
}

static bool native_on(LowerFn *fn, const MsExpr *place, MirValue slot, MsTy owner, MsSpan operation, uint32_t argc,
                      const MirValue *args, MirTy ret, MirValue *out);

/* Whether the standard library declares a `_take` twin of the native `name` that takes its first operand by value
 * (`msrt_string_upper` has `msrt_string_upper_take`): a receiver that dies at the call can give it its storage. */
static bool native_takes_dying(LowerFn *fn, MsName name) {
  const MsSpan base = ms_names_span(&fn->cx->module->names, name);
  const MsName twin = lower_fmt_name(fn->cx, "%.*s_take", (int)base.len, (const char *)base.ptr);
  const MsSymbol *decl = lower_find_std_fn(fn->cx, base, true);
  const bool changes = decl != NULL && ms_ty_param_count(&fn->cx->program->types, decl->ty) > 0 && (ms_ty_params(&fn->cx->program->types, decl->ty)[0].flags & MS_PARAM_VAR) != 0;
  return !changes && lower_find_std_fn(fn->cx, ms_names_span(&fn->cx->module->names, twin), true) != NULL;
}

static uint32_t runtime_extern(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret, bool pure) {
  MirParam *params = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, (size_t)nargs + 1);
  for (uint32_t i = 0; i < nargs; i++) {
    params[i] = (MirParam){fn_val_ty(fn, args[i]), (uint8_t)(i < 32 && (fn->native_moves >> i & 1u) != 0 ? MM_MOVE : MM_BORROW)};
  }
  fn->native_moves = 0;
  const MsSpan text = ms_names_span(&fn->cx->module->names, name);
  const bool views = fn->native_view_of != 0 && name == fn->native_view_of;
  const MirExtern def = {.name = name, .params = params, .nparams = nargs, .ret = ret, .fresh = !views && fn_drops(fn, ret),
                         .pure = pure, .views = views,
                         .role = (uint8_t)(views ? MR_VIEW_RESULT
                                           : native_takes_dying(fn, name) ? MR_TAKES_DYING
                                           : fn_native_role(fn->cx->module, text, nargs > 0 ? params[0].ty : MIR_VOID))};
  return mir_extern_intern(fn->cx->module, &def);
}

uint32_t fn_runtime_extern(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret) {
  return runtime_extern(fn, name, args, nargs, ret, false);
}

MirValue fn_empty_map(LowerFn *fn, MirTy ty) {
  const MirValue res = mir_b_call_rt(&fn->b, runtime_extern(fn, fn_rt_name(fn, "msrt_map_new"), NULL, 0, ty, true), NULL, 0);
  return fn_own_result(fn, res), res;
}

MirValue fn_runtime_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret) {
  const MirValue res = mir_b_call_rt(&fn->b, fn_runtime_extern(fn, name, args, nargs, ret), args, nargs);
  return fn_own_result(fn, res), res;
}

MirValue fn_operand_slot(LowerFn *fn, const MsExpr *expr, bool lookup) {
  MirValue value = fn_expr(fn, expr, lookup ? LW_BORROW : LW_MOVE);
  if (value == MIR_NONE) return MIR_NONE;
  const MirTy ty = fn_val_ty(fn, value);
  const bool owns = !lookup && fn_drops(fn, ty);
  if (owns) {
    const bool fresh = fn_fresh_owner(fn, value);
    value = fresh ? value : fn_implicit_clone(fn, value, false);
    if (fresh) mir_b_disown(&fn->b, value);
  }
  return mir_b_slot_with(&fn->b, ty, value, owns);
}

typedef struct { MirValue slot, owned, record; const MsExpr *place; } ListEdit;

static bool list_edit_prepare(LowerFn *fn, const MsExpr *place, MirValue *slot) {
  if (*slot != MIR_NONE) return true;
  MirValue field = MIR_NONE;
  if (fn_mutable_place_address(fn, place, false, true, &field)) { *slot = field; return true; }
  MsExpr *container = NULL, *key = NULL;
  if (place != NULL && ms_expr_index(place, &container, &key) && fn_is_list(fn, container) && lists_in_place(fn, container)) return false;
  return place != NULL && fn_place_changeable(fn, place);
}

static bool list_edit_take(LowerFn *fn, const MsExpr *place, MirValue slot, MirTy list_ty, ListEdit *ed) {
  *ed = (ListEdit){slot, MIR_NONE, MIR_NONE, place};
  if (slot != MIR_NONE) return (ed->owned = mir_b_take(&fn->b, slot, list_ty)), true;
  return fn_take_field(fn, place, &ed->record, &ed->owned) || fn_take_place(fn, place, &ed->owned);
}

static bool list_edit_put(LowerFn *fn, const ListEdit *ed, MirValue updated) {
  if (ed->record != MIR_NONE) return fn_put_field(fn, ed->place, ed->record, updated);
  if (ed->slot == MIR_NONE) return fn_put_place(fn, ed->place, updated);
  return mir_b_put(&fn->b, ed->slot, updated), true;
}

/* `forget` are values the call would have taken: the fault gives them back to their slots so unwinding closes them. */
static MirValue checked_index_forgetting(LowerFn *fn, MirValue index, MirValue length, int64_t kind, const LowerTaken *forget, uint32_t nforget) {
  if (fn_val_ty(fn, index) == MIR_UINT64) index = mir_b_emit1(&fn->b, MOP_Conv, index, mir_imm_none(), MIR_INT);
  /* kind 0 is `insert`, which may also name the place after the last element */
  const MirBlock hit = lower_branch_fail(&fn->b, mir_b_emit2(&fn->b, MOP_ICmp, index, length, mir_imm_cc(kind == 0 ? MCC_ULE : MCC_ULT), MIR_BOOL), false, false);
  (void)fn_rt_cstr3(fn, "msrt_post_list_index", mir_b_iconst(&fn->b, kind), index, length, MIR_VOID);
  for (uint32_t i = 0; i < nforget; i++) {
    mir_b_store(&fn->b, forget[i].slot, forget[i].value);
    mir_b_disown(&fn->b, forget[i].value);
    mir_b_forget(&fn->b, forget[i].value);
  }
  fn_unwind_exit(fn);
  mir_b_switch_to(&fn->b, hit);
  return index;
}

static MirValue checked_index(LowerFn *fn, MirValue index, MirValue length, int64_t kind) {
  return checked_index_forgetting(fn, index, length, kind, NULL, 0);
}

static bool list_inline(LowerFn *fn, const MsExpr *place, MirValue slot, MsName name, uint32_t argc, const MirValue *args, MirTy ret, MirValue *out) {
  if (argc == 0 || argc > 3) return false;
  const MirTy list_ty = fn_val_ty(fn, args[0]);
  const MirTyData *list = fn_ty_data(fn, list_ty);
  const MsSpan op = ms_names_span(&fn->cx->module->names, name);
  if (list->kind == MK_BYTES && ms_span_is_text(op, "msrt_bytes_load") && argc == 2 && fn_ty_data(fn, ret)->kind == MK_VEC && fn_ty_data(fn, ret)->elem == MIR_UINT8) {
    return *out = fn_simd_load(fn, args[0], args[1], ret), true;
  }
  if (list->kind != MK_LIST) return false;
  ListEdit ed;
  if (ms_span_is_text(op, "msrt_list_append") && argc == 2 && fn_val_ty(fn, args[1]) == list->elem) {
    if (!list_edit_prepare(fn, place, &slot) || !list_edit_take(fn, place, slot, list_ty, &ed)) return false;
    *out = mir_b_unit(&fn->b);
    return list_edit_put(fn, &ed, mir_b_emit2(&fn->b, MOP_ListPush, ed.owned, args[1], mir_imm_none(), list_ty));
  }
  if (ms_span_is_text(op, "msrt_list_pop") && argc == 1 && fn_ty_data(fn, ret)->is_opt && fn_ty_data(fn, ret)->elem == list->elem) {
    if (!list_edit_prepare(fn, place, &slot) || !list_edit_take(fn, place, slot, list_ty, &ed)) return false;
    const MirValue length = mir_b_list_len(&fn->b, ed.owned);
    LowerPick pick = lower_pick_begin(&fn->b, mir_b_icmp(&fn->b, MCC_GT, length, mir_b_iconst(&fn->b, 0)), ret, MM_MOVE);
    const MirValue idx = mir_b_binop(&fn->b, MOP_ISub, length, mir_b_iconst(&fn->b, 1));
    const MirValue item = mir_b_emit2(&fn->b, MOP_ListTake, ed.owned, idx, mir_imm_none(), list->elem);
    if (!list_edit_put(fn, &ed, mir_b_emit1(&fn->b, MOP_ListDropLast, ed.owned, mir_imm_int(1), list_ty))) return false;
    lower_pick_else(&fn->b, &pick, mir_b_opt_some(&fn->b, item, ret));
    if (!list_edit_put(fn, &ed, ed.owned)) return false;
    *out = lower_pick_end(&fn->b, &pick, mir_b_opt_none(&fn->b, ret));
    fn_own_if_drop(fn, *out);
    return true;
  }
  if (fn_drops(fn, list->elem)) return false;
  if (ms_span_is_text(op, "msrt_list_load") && argc == 2 && fn_ty_data(fn, ret)->kind == MK_VEC && fn_ty_data(fn, ret)->elem == list->elem) {
    return *out = fn_simd_load(fn, args[0], args[1], ret), true;
  }
  if (ms_span_is_text(op, "msrt_list_store") && argc == 3 && fn_val_ty(fn, args[2]) != MIR_NONE && fn_ty_data(fn, fn_val_ty(fn, args[2]))->kind == MK_VEC &&
      fn_ty_data(fn, fn_val_ty(fn, args[2]))->elem == list->elem) {
    const MirValue first = fn_simd_check_range(fn, args[0], args[1], fn_val_ty(fn, args[2]));
    if (!list_edit_prepare(fn, place, &slot) || !list_edit_take(fn, place, slot, list_ty, &ed)) return false;
    fn_simd_store(fn, ed.owned, first, args[2]);
    *out = mir_b_unit(&fn->b);
    return list_edit_put(fn, &ed, ed.owned);
  }
  if ((ms_span_is_text(op, "msrt_list_set") || ms_span_is_text(op, "msrt_list_replace")) && argc == 3 &&
      fn_val_ty(fn, args[2]) == list->elem && (ret == MIR_VOID || ret == list->elem)) {
    if (!list_edit_prepare(fn, place, &slot)) return false;
    const bool replace = ret != MIR_VOID;
    const MirValue at = checked_index(fn, args[1], mir_b_list_len(&fn->b, args[0]), replace ? 4 : 2);
    if (!list_edit_take(fn, place, slot, list_ty, &ed)) return false;
    *out = replace ? mir_b_emit2(&fn->b, MOP_ListGetU, ed.owned, at, mir_imm_none(), list->elem) : mir_b_unit(&fn->b);
    return list_edit_put(fn, &ed, mir_b_emit3(&fn->b, MOP_ListSetU, ed.owned, at, args[2], mir_imm_none(), list_ty));
  }
  if (ms_span_is_text(op, "msrt_list_swap") && argc == 3) {
    if (!list_edit_prepare(fn, place, &slot)) return false;
    const MirValue len = mir_b_list_len(&fn->b, args[0]);
    const MirValue i0 = checked_index(fn, args[1], len, 3), i1 = checked_index(fn, args[2], len, 3);
    if (!list_edit_take(fn, place, slot, list_ty, &ed)) return false;
    const MirValue a = mir_b_emit2(&fn->b, MOP_ListGetU, ed.owned, i0, mir_imm_none(), list->elem);
    const MirValue b = mir_b_emit2(&fn->b, MOP_ListGetU, ed.owned, i1, mir_imm_none(), list->elem);
    const MirValue half = mir_b_emit3(&fn->b, MOP_ListSetU, ed.owned, i0, b, mir_imm_none(), list_ty);
    *out = mir_b_unit(&fn->b);
    return list_edit_put(fn, &ed, mir_b_emit3(&fn->b, MOP_ListSetU, half, i1, a, mir_imm_none(), list_ty));
  }
  return false;
}

static bool is_try_place(LowerFn *fn, const MsExpr *place) {
  return place != NULL && place->kind == MS_E_UNARY && place->op == MS_U_TRY && fn_try_place_changeable(fn, place->u.bin.left);
}

static bool update_in_line(LowerFn *fn, MsName name, const MirValue *wanted, uint32_t count) {
  const uint32_t thunk = fn->update_thunk;
  const MirTy map_ty = fn->update_map;
  fn->update_thunk = MIR_NONE;
  if (thunk == MIR_NONE || count != 7 || !ms_span_is_text(ms_names_span(&fn->cx->module->names, name), "msrt_map_update") ||
      fn_val_ty(fn, wanted[0]) != MIR_PTR) return false;
  const MsSpan probe_text = ms_span_of_text("msrt_map_get_ptr");
  const MirRole role = fn_native_role(fn->cx->module, probe_text, map_ty);
  if (role == MR_NONE || fn_drops(fn, fn_ty_data(fn, map_ty)->args[1])) return false;
  MirParam *params = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirParam, 4);
  for (uint32_t at = 0; at < 4; at++) params[at] = (MirParam){fn_val_ty(fn, wanted[at]), MM_BORROW};
  const MirExtern def = {.name = mir_name(fn->cx->module, probe_text), .params = params, .nparams = 4, .ret = MIR_PTR, .role = (uint8_t)role};
  const MirValue entry = mir_b_call_rt(&fn->b, mir_extern_intern(fn->cx->module, &def), wanted, 4);
  const MirBlock miss = mir_b_new_block(&fn->b), hit = mir_b_new_block(&fn->b), join = mir_b_new_block(&fn->b);
  mir_b_cond(&fn->b, mir_b_ptr_is_null(&fn->b, entry), miss, hit);
  mir_b_enter(&fn->b, hit);
  (void)mir_b_call2(&fn->b, thunk, wanted[6], entry);
  mir_b_jmp(&fn->b, join);
  mir_b_enter(&fn->b, miss);
  (void)fn_runtime_call(fn, name, wanted, count, MIR_VOID);
  mir_b_jmp_enter(&fn->b, join);
  return true;
}

static MirValue call_native(LowerFn *fn, MsName name, MirValue *wanted, uint32_t count, MirTy ret, MirValue slot) {
  fn->nheld = 0; /* the native owns what it takes from here */
  if (slot == MIR_NONE && ret == MIR_VOID && update_in_line(fn, name, wanted, count)) return mir_b_unit(&fn->b);
  if (slot == MIR_NONE) return fn_runtime_call(fn, name, wanted, count, ret);
  wanted[count++] = slot;
  if (fn_ty_data(fn, ret)->is_opt) return fn_optional_from_status(fn, name, wanted, count, ret, slot);
  (void)fn_runtime_call(fn, name, wanted, count, MIR_VOID);
  return fn_load_or_take(fn, slot, ret, fn_drops(fn, ret));
}

static MsName native_check_of(LowerFn *fn, MsName name) {
  MsSpan s = ms_names_span(&fn->cx->module->names, name);
  if (s.len > 5 && ms_span_is_text(ms_span_of(s.ptr + s.len - 5, 5), "_take")) s.len -= 5; /* a `_take` twin faults on the same arguments */
  const MsName check = lower_fmt_name(fn->cx, "%.*s_check", (int)s.len, (const char *)s.ptr);
  return lower_find_std_fn(fn->cx, ms_names_span(&fn->cx->module->names, check), true) != NULL ? check : 0;
}

/* The `msrt_post_list_index` kind of the bounds fault `List.insert`, `set` or `replace` raise, or -1 for another native. */
static int64_t index_check_kind(LowerFn *fn, MsName name) {
  MsSpan s = ms_names_span(&fn->cx->module->names, name);
  if (s.len > 5 && ms_span_is_text(ms_span_of(s.ptr + s.len - 5, 5), "_take")) s.len -= 5;
  if (ms_span_is_text(s, "msrt_list_insert")) return 0;
  if (ms_span_is_text(s, "msrt_list_set")) return 2;
  return ms_span_is_text(s, "msrt_list_replace") ? 4 : -1;
}

static void native_precheck(LowerFn *fn, MsName name, MsTy owner, uint32_t argc, const MirValue *args) {
  if (argc < 2 || !ms_ty_is(&fn->cx->program->types, owner, MS_BUILTIN_List) ||
      !fn_drops(fn, fn_ty_data(fn, fn_val_ty(fn, args[0]))->elem)) return;
  const int64_t kind = index_check_kind(fn, name);
  const MsName check = kind >= 0 ? 0 : native_check_of(fn, name);
  if (kind < 0 && check == 0) return;
  LowerTaken taken[LOWER_MAX_ARGS];
  uint32_t ntaken = 0;
  for (uint32_t at = 1; at < argc && ntaken < LOWER_MAX_ARGS; at++) {
    MirBlock blk = MIR_NONE;
    const MirInst *inst = mir_b_def_inst(&fn->b, args[at], &blk);
    if (inst != NULL && blk == fn->b.cur && (MirOp)inst->op == MOP_Take) taken[ntaken++] = (LowerTaken){inst->args[0], args[at]};
  }
  MirValue checked[4] = {mir_b_list_len(&fn->b, args[0])};
  uint32_t count = 1;
  for (uint32_t at = 1; at < argc && count < 4; at++) if (fn_val_ty(fn, args[at]) == MIR_INT || fn_val_ty(fn, args[at]) == MIR_UINT64) checked[count++] = args[at];
  if (kind >= 0) {
    (void)checked_index_forgetting(fn, checked[1], checked[0], kind, taken, ntaken);
  } else {
    (void)fn_runtime_call(fn, check, checked, count, MIR_VOID);
    fn_unwind_site_forgetting(fn, MIR_NONE, taken, ntaken);
  }
  __builtin_memcpy(fn->held, taken, ntaken * sizeof taken[0]);
  fn->nheld = ntaken; /* until the call is built, a fault reading the receiver gives them back too */
}

static bool native_closing_take(LowerFn *fn, const MsExpr *place, MirValue slot, MsTy owner, MsSpan operation,
                                uint32_t argc, const MirValue *args, MirValue *out) {
  static const struct { bool is_list, single_elem; uint32_t argc; const char *op, *take_op; } OPS[] = {
      {true, true, 3, "set", "replace"},      {true, false, 2, "remove", "remove_take"}, {true, false, 4, "splice", "splice_take"},
      {false, false, 2, "remove", "remove_take"}, {false, false, 3, "add", "add_take"},  {false, false, 1, "clear", "clear_take"},
  };
  MsTyTable *types = &fn->cx->program->types;
  const bool is_list = ms_ty_is(types, owner, MS_BUILTIN_List), is_map = ms_ty_is(types, owner, MS_BUILTIN_Map);
  if ((!is_list && (!is_map || ms_ty_arg_count(types, owner) != 2)) || fn->closing == NULL) return false;
  uint32_t hit = MS_COUNT_OF(OPS);
  for (uint32_t i = 0; i < MS_COUNT_OF(OPS); i++) {
    if (OPS[i].is_list == is_list && OPS[i].argc == argc && ms_span_is_text(operation, OPS[i].op)) { hit = i; break; }
  }
  if (hit == MS_COUNT_OF(OPS)) return false;
  const MsTy elem = fn_subst(fn, ms_ty_args(types, owner)[is_list ? 0 : 1]);
  if (!fn_temp_closes(fn, elem)) return false;
  MsTy removed = elem;
  if (!OPS[hit].single_elem) {
    if (is_list) {
      removed = owner;
    } else {
      removed = MS_TY_NONE;
      for (size_t i = 1; i < types->rows.len; i++) {
        const MsTyRow *r = &types->rows.ptr[i];
        if (r->builtin == MS_BUILTIN_List && r->arg_count == 1) {
          removed = ms_ty_intern(types, &(const MsTyDesc){.name = r->name, .id = r->id, .kind = (MsTyKind)r->kind,
                                                            .builtin = MS_BUILTIN_List, .def = r->def, .args = &elem, .arg_count = 1});
          break;
        }
      }
      if (removed == MS_TY_NONE) return false;
    }
  }
  const MirTy taken_ty = OPS[hit].single_elem ? fn_val_ty(fn, args[2]) : fn_type(fn, fn_subst(fn, removed));
  MirValue taken = MIR_NONE;
  if (!native_on(fn, place, slot, owner, ms_span_of_text(OPS[hit].take_op), argc, args, taken_ty, &taken) || taken == MIR_NONE) return false;
  fn_unwind_site(fn, taken);
  if (!fn_close_replaced(fn, removed, taken)) return false;
  *out = mir_b_unit(&fn->b);
  return true;
}

static MirValue call_changing(LowerFn *fn, const MsExpr *place, MsName name, MirValue *wanted, uint32_t count,
                              MirTy ret, MirValue result_slot) {
  if (is_try_place(fn, place)) {
    VarSlot var;
    const MirValue slot = fn_try_var_slot(fn, place, &var);
    if (slot == MIR_NONE) return MIR_NONE;
    wanted[0] = slot;
    const MirValue res = call_native(fn, name, wanted, count, ret, result_slot);
    return fn_var_slots_back(fn, &var, 1) ? res : MIR_NONE;
  }
  MirValue element = MIR_NONE;
  if (fn_mutable_place_address(fn, place, true, false, &element)) {
    if (element == MIR_NONE) return MIR_NONE;
    wanted[0] = element;
    return call_native(fn, name, wanted, count, ret, result_slot);
  }
  MirValue owned, record = MIR_NONE;
  const uint32_t saved_moves = fn->native_moves;
  const bool in_place = fn_take_field(fn, place, &record, &owned);
  if (!in_place && !fn_take_place(fn, place, &owned)) return MIR_NONE;
  fn->native_moves = saved_moves;
  const MirTy ty = fn_val_ty(fn, owned);
  const MsTy checked = fn_node_checked(fn, place->id);
  const MirValue guarded = checked != MS_TY_NONE && fn_drops(fn, ty) ? fn_pending_own(fn, checked, owned) : MIR_NONE;
  const MirValue slot = guarded != MIR_NONE ? guarded : mir_b_slot_with(&fn->b, ty, owned, true);
  wanted[0] = slot;
  const MirValue res = call_native(fn, name, wanted, count, ret, result_slot);
  const MirValue updated = guarded != MIR_NONE ? fn_pending_take(fn, guarded, ty) : mir_b_take(&fn->b, slot, ty);
  return (in_place ? fn_put_field(fn, place, record, updated) : fn_put_place(fn, place, updated)) ? res : MIR_NONE;
}

static MirValue scalar_at_inline(LowerFn *fn, MsName name, const MirValue *args, MirValue *wanted, uint32_t count, MirTy ret,
                                 MirValue result_slot) {
  const MirValue at = fn_val_ty(fn, args[1]) == MIR_UINT64 ? mir_b_emit1(&fn->b, MOP_Conv, args[1], mir_imm_none(), MIR_INT) : args[1];
  const MirValue inside = fn_emit2(fn, MOP_ICmp, at, fn_emit1(fn, MOP_StrBytes, args[0], mir_imm_none(), MIR_INT), mir_imm_cc(MCC_ULT), MIR_BOOL);
  const MirBlock probe = mir_b_new_block(&fn->b), slow = mir_b_new_block(&fn->b), join = mir_b_new_block(&fn->b);
  const MirValue result = mir_b_add_block_param(&fn->b, join, MIR_INT, MM_BORROW);
  mir_b_cond_enter(&fn->b, inside, probe, slow);
  const MirValue byte = mir_b_str_byte(&fn->b, args[0], at);
  mir_b_br_if(&fn->b, mir_b_icmp(&fn->b, MCC_LT, byte, mir_b_iconst(&fn->b, 128)), join, &byte, 1, slow, NULL, 0);
  mir_b_enter(&fn->b, slow);
  const MirValue other = call_native(fn, name, wanted, count, ret, result_slot);
  mir_b_br(&fn->b, join, &other, 1);
  mir_b_enter(&fn->b, join);
  return result;
}

static MsName native_name_of(LowerFn *fn, MsTy owner, MsSpan operation) {
  if (ms_span_is_text(operation, "to_string_radix")) {
    const MsBuiltin b = ms_ty_builtin(&fn->cx->program->types, owner);
    if (ms_builtin_is_int(b)) return fn_rt_name(fn, b == MS_BUILTIN_UInt64 ? "msrt_uint_to_string_radix" : "msrt_int_to_string_radix");
  }
  return runtime_name(fn, owner, operation);
}

void fn_native_returns_view(LowerFn *fn, MsTy owner, MsSpan operation, bool view) {
  fn->native_view_of = view ? runtime_name(fn, owner, operation) : 0;
}

bool fn_native_changes_receiver(LowerFn *fn, MsTy owner, MsSpan operation) {
  const MsName name = native_name_of(fn, owner, operation);
  const MsSymbol *decl = lower_find_std_fn(fn->cx, ms_names_span(&fn->cx->module->names, name), true);
  return decl != NULL && ms_ty_param_count(&fn->cx->program->types, decl->ty) > 0 &&
         (ms_ty_params(&fn->cx->program->types, decl->ty)[0].flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) != 0;
}

typedef struct { MirValue wanted[2 * LOWER_MAX_ARGS + 4], result_slot; uint32_t count; bool mutating; } DeclaredCall;

static bool declared_arguments(LowerFn *fn, MsName name, const MirValue *args, uint32_t argc, MirTy ret, MirTy type_arg,
                               DeclaredCall *out) {
  MsCheckProgram *program = fn->cx->program;
  const MsSymbol *sym = lower_find_std_fn(fn->cx, ms_names_span(&fn->cx->module->names, name), true);
  if (sym == NULL || ms_ty_param_count(&program->types, sym->ty) != argc || argc == 0 || argc > 6) return false;
  const MsTyParam *params = ms_ty_params(&program->types, sym->ty);
  bool described = false;
  MirTy list_elem = MIR_NONE;
  MirValue operands[6];
  __builtin_memcpy(operands, args, argc * sizeof operands[0]);
  out->count = 0;
  /* The standard library's own natives (`msstd_`) read a value by its shape table, which leads the C parameters; the
   * runtime's (`msrt_`) take the descriptor of T after the first operand that holds it. */
  if (ms_span_starts_with_text(ms_names_span(&fn->cx->module->names, name), "msstd_") && sym->decl->u.fn.type_params.len > 0) {
    for (uint32_t i = 0; i < argc && !described; i++) {
      if (ms_ty_variable(&program->types, params[i].ty) == NULL) continue;
      out->wanted[out->count++] = fn_shape(fn, fn_val_ty(fn, operands[i]));
      described = true;
    }
  }
  for (uint32_t i = 0; i < argc; i++) {
    const bool by_addr = ms_ty_variable(&program->types, params[i].ty) != NULL;
    const MirTy arg_ty = fn_val_ty(fn, operands[i]);
    if (by_addr && list_elem != MIR_NONE && arg_ty != list_elem &&
        fn_ty_data(fn, list_elem)->is_opt && fn_ty_data(fn, list_elem)->elem == arg_ty) {
      operands[i] = mir_b_opt_some(&fn->b, operands[i], list_elem);
    }
    if (by_addr && type_arg != MIR_NONE && (params[i].flags & MS_PARAM_VAR) != 0 && fn_val_ty(fn, operands[i]) == MIR_PTR) {
      out->wanted[out->count++] = operands[i]; /* a `var` operand of type T is already the address of the caller's place: the native changes it in place */
      if (!described) out->wanted[out->count++] = mir_b_type_desc(&fn->b, type_arg);
      described = true;
      continue;
    }
    const MirTy op_ty = fn_val_ty(fn, operands[i]);
    const bool moved = i < 32 && (fn->native_arg_moves >> i & 1u) != 0 && fn_drops(fn, op_ty);
    if (moved) fn->native_moves |= 1u << out->count;
    const MirTyData *k = fn_ty_data(fn, op_ty);
    if (k->kind == MK_FN && ms_ty_row(&program->types, params[i].ty)->kind == MS_TY_FUNCTION) {
      const MsTyTable *types = &program->types;
      const MsTy declared = params[i].ty;
      const bool replaces = ms_ty_param_count(types, declared) == 1 && ms_ty_params(types, declared)[0].ty == ms_ty_row(types, declared)->result;
      const uint32_t thunk = fn_closure_thunk(fn, op_ty, replaces);
      if (thunk == MIR_NONE) return false;
      if (replaces && i > 0 && mir_ty_is_map_or_set(fn->cx->module, fn_val_ty(fn, operands[0]))) {
        fn->update_thunk = thunk;
        fn->update_map = fn_val_ty(fn, operands[0]);
      }
      out->wanted[out->count++] = fn_emit0(fn, MOP_FuncAddr, mir_imm_func(thunk), MIR_PTR);
      out->wanted[out->count++] = operands[i];
      continue;
    }
    out->wanted[out->count++] = by_addr && op_ty == MIR_VOID ? mir_b_slot(&fn->b, MIR_INT) /* a `Void` value is no bytes, but the native still takes an address */
                              : by_addr ? fn_spill_operand(fn, operands[i], moved)
                                        : moved ? fn_move_out_of_scope(fn, operands[i]) : operands[i];
    if (!described && !by_addr && mir_ty_is_map_or_set(fn->cx->module, op_ty) && k->nargs > 0) {
      out->wanted[out->count++] = mir_b_type_desc(&fn->b, k->args[0]);
      if (k->nargs > 1) out->wanted[out->count++] = mir_b_type_desc(&fn->b, k->args[1]);
      described = true;
    } else if (!described && (k->kind == MK_LIST || by_addr) && (k->kind == MK_LIST || sym->decl->u.fn.type_params.len > 0)) {
      const bool collection = k->kind == MK_LIST && !by_addr; /* a bare `T` that happens to be a list is described as a whole */
      out->wanted[out->count++] = mir_b_type_desc(&fn->b, collection ? k->elem : op_ty);
      list_elem = collection ? k->elem : MIR_NONE;
      described = true;
    }
  }
  out->mutating = (params[0].flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) != 0;
  const MirTyData *res = fn_ty_data(fn, ret);
  const bool optional = res->is_opt && ms_ty_unwrap_nullable(&program->types, ms_ty_result(&program->types, sym->ty)) != MS_TY_NONE;
  /* `pop` of a list of `T?` answers `T?`, not `T??`, and `take[T]` of a nullable `T` answers `T`: the payload is the whole value. */
  const bool whole = optional && ((list_elem != MIR_NONE && ret == list_elem) || type_arg == ret);
  const MirTy payload = whole ? ret : res->elem;
  if (!described && optional && sym->decl->u.fn.type_params.len > 0) {
    out->wanted[out->count++] = mir_b_type_desc(&fn->b, payload);
  }
  fn->native_value_ty = whole ? ret : fn->native_value_ty;
  out->result_slot = optional ? mir_b_slot(&fn->b, payload) : MIR_NONE;
  return true;
}

bool fn_declared_generic_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t argc, MirTy ret, MirTy type_arg,
                              MirValue *out) {
  const MsSpan span = ms_names_span(&fn->cx->module->names, name);
  const MsSymbol *sym = lower_find_std_fn(fn->cx, span, true);
  DeclaredCall d;
  if (sym == NULL || sym->decl->u.fn.type_params.len == 0 || !declared_arguments(fn, name, args, argc, ret, type_arg, &d)) {
    return false;
  }
  *out = call_native(fn, name, d.wanted, d.count, ret, d.result_slot);
  return *out != MIR_NONE;
}

static MirValue dispatch_call(LowerFn *fn, const MsExpr *place, MirValue slot, MsTy owner, MsName name, const MirValue *args,
                              uint32_t argc, MirValue *wanted, uint32_t count, MirTy ret, MirValue result_slot, bool mutates) {
  if (slot != MIR_NONE && (mutates || name == fn->native_view_of)) { wanted[0] = slot; return call_native(fn, name, wanted, count, ret, result_slot); }
  if (mutates && (fn_place_changeable(fn, place) || is_try_place(fn, place))) return call_changing(fn, place, name, wanted, count, ret, result_slot);
  if (mutates && argc > 0 && wanted[0] == args[0] && fn_fresh_owner(fn, args[0])) {
    const MirTy ty = fn_val_ty(fn, args[0]);
    const MirValue owned = fn_temp_closes(fn, owner) ? fn_pending_own(fn, owner, args[0]) : MIR_NONE;
    if (owned != MIR_NONE) { wanted[0] = owned; return call_native(fn, name, wanted, count, ret, result_slot); }
    const MirValue held = mir_b_slot_with(&fn->b, ty, args[0], true);
    mir_b_disown(&fn->b, args[0]);
    wanted[0] = held;
    const MirValue out = call_native(fn, name, wanted, count, ret, result_slot);
    fn_own(fn, fn_scope(fn), mir_b_take(&fn->b, held, ty));
    return out;
  }
  return call_native(fn, name, wanted, count, ret, result_slot);
}

static bool native_on_held(LowerFn *fn, const MsExpr *place, MirValue slot, MsTy owner, MsSpan operation, uint32_t argc,
                           const MirValue *args, MirTy ret, MirValue *out) {
  if (native_closing_take(fn, place, slot, owner, operation, argc, args, out) || inline_scalar_method(fn, operation, args, argc, ret, out)) return true;
  MirValue wide_args[2];
  if (ms_span_is_text(operation, "to_string_radix") && argc == 2 && mir_is_narrow_int(fn_val_ty(fn, args[0]))) {
    wide_args[0] = fn_emit1(fn, MOP_Conv, args[0], mir_imm_none(), MIR_INT);
    wide_args[1] = args[1];
    args = wide_args;
  }
  fn_note_value_type(fn, args, argc);
  const MsName name = native_name_of(fn, owner, operation);
  native_precheck(fn, name, owner, argc, args);
  const char *op = fn_native_op(ms_names_span(&fn->cx->module->names, name));
  if (op != NULL && fn_inline_scalar_op(fn, op, args, argc, ret, out)) return true;
  if (op != NULL && ms_span_is_text(ms_span_of_text(op), "scalar_at") && argc >= 2 && ret == MIR_INT &&
      fn_val_ty(fn, args[0]) == MIR_STR) {
    DeclaredCall declared;
    if (declared_arguments(fn, name, args, argc, ret, MIR_NONE, &declared)) {
      *out = scalar_at_inline(fn, name, args, declared.wanted, declared.count, ret, declared.result_slot);
      return true;
    }
  }
  if (op != NULL) return (*out = fn_runtime_call(fn, name, args, argc, ret)) != MIR_NONE;
  if (argc == 2 && ms_span_is_text(operation, "group_by") && fn_list_group_by(fn, args, ret, out)) return true;
  if (list_inline(fn, place, slot, name, argc, args, ret, out)) return true;
  if (argc == 0) return false;
  const MsSymbol *declared_symbol = lower_find_std_fn(fn->cx, ms_names_span(&fn->cx->module->names, name), true);
  if (declared_symbol != NULL && declared_symbol->decl->u.fn.type_params.len > 0 && slot == MIR_NONE && mir_tydata_is_alt(fn_ty_data(fn, ret)) &&
      fn_status_call(fn, name, declared_symbol->module, args, argc, ret, &(StatusGeneric){.type_arg = MIR_NONE, .lists = true}, out)) {
    return true; /* `T!`: the status the native returns, its payload and the error it explains itself in */
  }
  DeclaredCall declared;
  if (declared_arguments(fn, name, args, argc, ret, MIR_NONE, &declared)) {
    *out = dispatch_call(fn, place, slot, owner, name, args, argc, declared.wanted, declared.count, ret, declared.result_slot, declared.mutating);
    return *out != MIR_NONE;
  }
  *out = fn_value_operation(fn, operation, args, argc, ret);
  return *out != MIR_NONE;
}

static bool native_on(LowerFn *fn, const MsExpr *place, MirValue slot, MsTy owner, MsSpan operation, uint32_t argc,
                      const MirValue *args, MirTy ret, MirValue *out) {
  const bool done = native_on_held(fn, place, slot, owner, operation, argc, args, ret, out);
  fn->nheld = 0;
  return done;
}

bool fn_native_on(LowerFn *fn, const MsExpr *place, MsTy owner, MsSpan op, uint32_t argc, const MirValue *args, MirTy ret, MirValue *out) {
  return native_on(fn, place, MIR_NONE, owner, op, argc, args, ret, out);
}

bool fn_native_through(LowerFn *fn, MirValue slot, MsTy owner, MsSpan op, uint32_t argc, const MirValue *args, MirTy ret, MirValue *out) {
  return native_on(fn, NULL, slot, owner, op, argc, args, ret, out);
}

static bool standard_form(LowerFn *fn, const MirValue *args, uint32_t count, MirTy ret, MirValue *out) {
  if (count != 1) return false;
  const MirTy ty = fn_val_ty(fn, args[0]);
  if (ret == ty) return *out = fn_drops(fn, ty) ? fn_clone(fn, args[0], ty) : args[0], true;
  if (ret == MIR_STR) return *out = ty == MIR_STR ? fn_clone(fn, args[0], MIR_STR) : fn_value_text(fn, args[0], ty), true;
  return false;
}

static bool is_universal_operation(const LowerFn *fn, MsTy receiver, MsSpan operation) {
  MsCheckProgram *program = fn->cx->program;
  MsMethodMatchList found = {0};
  ms_check_find_native(program, receiver, ms_names_intern(program->names, operation), &found);
  bool universal = false;
  for (size_t at = 0; at < found.len && !universal; at++) {
    const MsName cname = ms_ty_row(&program->types, found.ptr[at].contract)->name;
    universal = lower_name_is(fn->cx, cname, "ValueOperations") || lower_name_is(fn->cx, cname, "CloneOperations");
  }
  ms_method_match_list_free(&found);
  return universal;
}

MirValue fn_builtin_call(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret) {
  const MsSymbolId id = fn_symbol_at(fn->cx, call->callee.decl);
  if (fn_is_raw_function(fn, id)) return fn_raw_function(fn, id, call, args, call->arg_count);
  return fn_is_c_function(fn, id) ? fn_c_function(fn, id, expr, call, args, call->arg_count, ret) : fn_builtin_named(fn, id, call->arg_count, args, ret);
}

MirValue fn_builtin_named(LowerFn *fn, MsSymbolId id, uint32_t argc, const MirValue *args, MirTy ret) {
  if (fn_is_c_function(fn, id)) return fn_c_function(fn, id, NULL, NULL, args, argc, ret);
  if (fn_is_raw_function(fn, id)) return fn_raw_function(fn, id, NULL, args, argc);
  const MsSpan sname = ms_names_span(fn->cx->program->names, fn->cx->program->symbols.ptr[id].name);
  const MsName name = lower_fmt_name(fn->cx, "msrt_%.*s", (int)sname.len, (const char *)sname.ptr);
  fn_note_value_type(fn, args, argc);
  MirValue expanded;
  if (argc == 1 && ms_span_is_text(sname, "map_from_entries") && fn_map_from_entries(fn, args, ret, &expanded)) return expanded;
  return fn_runtime_call(fn, name, args, argc, ret);
}

MirValue fn_native_default(LowerFn *fn, MsTy owner, MsSpan operation, uint32_t argc, const MirValue *args, MirTy ret) {
  const MsName runtime = runtime_name(fn, owner, operation);
  if (argc == 1 &&
      ms_span_starts_with_text(operation, "to_") && operation.len > 3 && fn_val_ty(fn, args[0]) == ret && mir_is_scalar(fn->cx->module, ret)) {
    return args[0];
  }
  return fn_runtime_call(fn, runtime, args, argc, ret);
}

MirValue fn_native_call(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret) {
  const MsExpr *callee = fn_call_callee(expr);
  if (callee->kind != MS_E_MEMBER || call->arg_count == 0) return fn_fail_val(fn, "a standard operation is called through a receiver");
  const MsTyTable *declared_types = &fn->cx->program->types;
  const MsMethodEntry *declared = fn_method_entry(fn->cx, call->callee.decl.module, call->callee.decl.node);
  if (declared != NULL && ms_ty_row(declared_types, declared->receiver)->name != ms_ty_row(declared_types, call->callee.owner)->name) declared = NULL;
  const MsSpan op = ms_names_span(fn->cx->program->names, declared != NULL ? declared->source->func.name : callee->u.member.name);
  const MsTy read = fn_subst(fn, fn_read_type(fn, callee->u.member.left));
  MirValue result;
  if (fn_c_native_call(fn, read, op, args, call->arg_count, ret, &result)) return result;
  if (call->arg_count == 1 && ret == fn_val_ty(fn, args[0]) && ms_span_is_text(op, "clone") && fn_drops(fn, ret)) {
    return fn_clone(fn, args[0], ret);
  }
  MsTy owner = call->callee.owner;
  const bool via_bound = !fn_is_standard_ty(fn->cx, call->callee.owner);
  if (via_bound) {
    if (!fn_is_standard_ty(fn->cx, read)) {
      const uint32_t method = lower_operation_method(fn->cx, read, callee->u.member.name, NULL, 0, MS_TY_NONE, false);
      if (method != MIR_NONE && fn->cx->module->funcs.ptr[method].ret == ret && fn->cx->module->funcs.ptr[method].nparams == call->arg_count) {
        result = mir_b_call(&fn->b, method, args, call->arg_count);
        return fn_own_result(fn, result), result;
      }
      if ((result = fn_value_operation(fn, op, args, call->arg_count, ret)) != MIR_NONE || standard_form(fn, args, call->arg_count, ret, &result)) return result;
      return fn_fail_val(fn, "the operation `%.*s` on a value of a bound type is not lowered yet", (int)op.len, (const char *)op.ptr);
    }
    owner = read;
  }
  MirValue own_args[LOWER_MAX_ARGS];
  if (!via_bound && call->arg_count <= LOWER_MAX_ARGS && callee->u.member.left->kind == MS_E_CALL &&
      fn_val_drops(fn, args[0]) && fn_is_borrowed_view(fn, args[0]) &&
      native_takes_dying(fn, runtime_name(fn, owner, op))) {
    const MirValue owned = fn_take_from_temporary(fn, callee->u.member.left, args[0]);
    if (owned != MIR_NONE) {
      for (uint32_t at = 0; at < call->arg_count; at++) own_args[at] = at == 0 ? owned : args[at];
      fn_own_result(fn, owned);
      args = own_args;
    }
  }
  fn->native_view_of = ms_own_result_is_view(fn->cx->program, call) ? runtime_name(fn, owner, op) : 0;
  fn->native_arg_moves = fn_arg_move_mask(call, 1);
  const MsExpr *recv = callee->u.member.left;
  const MsRef *recv_ref = fn_name_fact(fn, recv);
  const bool changes = !via_bound && fn_native_changes_receiver(fn, owner, op);
  const bool taken = recv_ref != NULL && fn_arg_moves(fn, expr, call, 0, recv) && fn_closing_at(fn, recv_ref, recv->u.sym) != UINT32_MAX && changes;
  MirValue through = MIR_NONE, eager = fn->receiver_slot;
  fn->receiver_slot = MIR_NONE;
  if (eager != MIR_NONE && changes) {
    through = eager;
  } else if (taken) {
    through = mir_b_slot(&fn->b, fn_val_ty(fn, args[0]));
    mir_b_disown(&fn->b, args[0]);
    mir_b_put(&fn->b, through, args[0]);
  }
  const bool done = (taken || through != MIR_NONE) ? fn_native_through(fn, through, owner, op, call->arg_count, args, ret, &result)
                                                   : fn_native_on(fn, recv, owner, op, call->arg_count, args, ret, &result);
  fn->native_arg_moves = 0;
  if (!done) {
    const bool univ = via_bound || (is_universal_operation(fn, owner, op));
    if (!univ || !standard_form(fn, args, call->arg_count, ret, &result)) result = fn_native_default(fn, owner, op, call->arg_count, args, ret);
  }
  fn->native_view_of = 0;
  return result;
}
