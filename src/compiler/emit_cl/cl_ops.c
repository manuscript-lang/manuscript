#include "compiler/emit_cl/cl_cx.h"

#include "abi/layout.h"
#include "compiler/mir/mir_analysis.h"

/* Owns the operations that can fault: checked arithmetic and division, narrowing, and the cold blocks they branch
 * to; also the raw pointer operations and the stack check. */


/* The block the fault of the instruction being lowered leaves by: the true edge of the `fault.site` test that follows
 * it, whose block is the exit that closes what is owned there. False when the instruction has no such site, or the
 * exit takes arguments (a fault block has none to give). */
static bool fault_exit(const ClCx *cx, uint32_t *exit) {
  const MirBlockData *block = &cx->func->blocks.ptr[cx->cur_block];
  if (cx->cur_index >= block->insts.len) {
    return false;
  }
  const MirValue result = block->insts.ptr[cx->cur_index].res;
  if (result == MIR_NONE || block->term.kind != MT_CONDBR || block->term.a.nargs != 0) {
    return false;
  }
  for (size_t at = cx->cur_index + 1; at < block->insts.len; at++) {
    const MirInst *test = &block->insts.ptr[at];
    if (test->op == MOP_FaultSite && test->args[0] == result && test->res == block->term.value) {
      *exit = block->term.a.block;
      return true;
    }
  }
  return false;
}

void clx_fault_if(ClCx *cx, cl_val condition, ClPost post, const cl_val *args, uint32_t nargs) {
  cl_fn *f = cx->fb;
  uint32_t exit = 0;
  const bool leaves = fault_exit(cx, &exit);
  const cl_block fault = cl_block_new(f);
  const cl_block next = cl_block_new(f);
  cl_cold(f, fault);
  cl_br(f, condition, fault, next);
  cl_enter(f, fault);
  cl_call(f, clx_post_func(cx->mod, post), args, nargs, NULL);
  if (leaves) {
    cl_jump0(f, cx->blocks[exit]);
  } else {
    /* No exit to leave by (a function that only unwinds): the posted fault ends the program. */
    cl_call(f, clx_post_func(cx->mod, CLX_POST_FAULT_POSTED), NULL, 0, NULL);
    cl_trap(f, 1);
  }
  cl_enter(f, next);
  cx->cur = next;
}

/* The operations that overflow-check: the result is the first member of the pair and the second says whether it
 * overflowed. Signed overflow faults as overflow, unsigned as out of range. */
typedef struct Overflow {
  MirOp op;
  cl_ovfop cl;
  ClPost fault;
} Overflow;

static const Overflow overflows[] = {
    {MOP_IAddChk, CL_SADD_OVF, CLX_POST_INT_OVERFLOW}, {MOP_ISubChk, CL_SSUB_OVF, CLX_POST_INT_OVERFLOW},
    {MOP_IMulChk, CL_SMUL_OVF, CLX_POST_INT_OVERFLOW}, {MOP_INegChk, CL_SSUB_OVF, CLX_POST_INT_OVERFLOW},
    {MOP_UAddChk, CL_UADD_OVF, CLX_POST_INT_RANGE},    {MOP_USubChk, CL_USUB_OVF, CLX_POST_INT_RANGE},
    {MOP_UMulChk, CL_UMUL_OVF, CLX_POST_INT_RANGE},
};

static const Overflow *find_overflow(MirOp op) {
  for (size_t index = 0; index < MS_COUNT_OF(overflows); index++) {
    if (overflows[index].op == op) {
      return &overflows[index];
    }
  }
  return NULL;
}

static void checked_arith(ClCx *cx, const MirInst *inst, const Overflow *kind) {
  cl_fn *f = cx->fb;
  cl_val a = inst->op == MOP_INegChk ? clx_const(cx, 0) : clx_arg(cx, inst, 0);
  cl_val b = inst->op == MOP_INegChk ? clx_arg(cx, inst, 0) : clx_arg(cx, inst, 1);
  cl_ovf_result r = cl_ovf(f, kind->cl, a, b);
  clx_set(cx, inst->res, 0, r.result);
  int64_t lo = 0;
  int64_t hi = 0;
  const bool sized = mir_sized_result_range(cx->module, cx->func, inst, &lo, &hi);
  clx_fault_if(cx, r.flag, sized ? CLX_POST_INT_RANGE : kind->fault, NULL, 0);
}

/* A check's result is defined before its fault branch, so the exit it leaves by may be joined by code that uses the
 * result (an inlined callee's exit continues in its caller); on the fault path it is a harmless value. A zero
 * divisor, and the one overflowing quotient, are replaced by 1 for the division itself. */

/* `udiv.chk` and `urem.chk` fault on a zero divisor; the quotient and remainder of two unsigned values always fit. */
static void checked_unsigned_div(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb;
  const bool is_div = inst->op == MOP_UDivChk;
  cl_val zero = cl_icmp(f, CL_EQ, clx_arg(cx, inst, 1), clx_const(cx, 0));
  cl_val divisor = cl_select(f, zero, clx_const(cx, 1), clx_arg(cx, inst, 1));
  clx_set(cx, inst->res, 0, is_div ? cl_udiv(f, clx_arg(cx, inst, 0), divisor) : cl_urem(f, clx_arg(cx, inst, 0), divisor));
  clx_fault_if(cx, zero, is_div ? CLX_POST_DIV_ZERO : CLX_POST_REM_ZERO, NULL, 0);
}

/* `inarrow.opt`, `f2i.opt`: the optional is [fits, value]. The value leaf is the integer register itself (or
 * the saturating conversion of the float), which only means something when it fits. */
static void opt_convert(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb;
  const MirValue source = inst->args[0];
  cl_val x = clx_get(cx, source, 0);
  if (inst->op == MOP_INarrowOpt) {
    int64_t lo = 0;
    int64_t hi = 0;
    const MirTy element = mir_ty_data(cx->module, clx_value_type(cx, inst->res))->elem;
    mir_narrow_range(cx->module, clx_value_type(cx, source), element, &lo, &hi);
    cl_val fits = cl_band(f, cl_icmp(f, CL_SGE, x, clx_const(cx, lo)), cl_icmp(f, CL_SLE, x, clx_const(cx, hi)));
    clx_set(cx, inst->res, 0, fits);
    clx_copy_leaf(cx, inst->res, 1, source, 0);
    return;
  }
  cl_val ge = cl_fcmp(f, CL_FGE, x, cl_f64const(f, -9223372036854775808.0));
  cl_val lt = cl_fcmp(f, CL_FLT, x, cl_f64const(f, 9223372036854775808.0));
  clx_set(cx, inst->res, 0, cl_band(f, ge, lt));
  clx_set(cx, inst->res, 1, cl_cast(f, CL_FCVT_TO_SINT_SAT, CL_I64, x));
}

/* `stack.low`, `stack.near`: whether the stack pointer is below the running segment's limit (plus the
 * headroom). The limit is the word at the end of the stack's region, which is aligned to its size, so one mask
 * of an address in the frame finds it. */
static void stack_check(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb;
  cl_val sp = cl_sp(f);
  cl_val region = cl_band(f, sp, clx_const(cx, -(int64_t)MS_STACK_REGION));
  cl_val cell = cl_iadd(f, region, clx_const(cx, (int64_t)(MS_STACK_REGION - MS_STACK_CELL_LIMIT)));
  cl_val limit = cl_load(f, CL_I64, CL_NOTRAP, cell, 0);
  if (inst->op == MOP_StackNear) {
    limit = cl_iadd(f, limit, clx_const(cx, inst->imm.i));
  }
  clx_set(cx, inst->res, 0, cl_icmp(f, CL_ULT, sp, limit));
}

/* The memory type of an unsigned access `bytes` wide: `ptr.loadu` and `ptr.storeu` take 1, 2, 4 or 8, and any
 * other width is a word. */
static uint32_t access_bits(int64_t bytes) {
  return bytes == 1 || bytes == 2 || bytes == 4 ? (uint32_t)bytes * 8 : 64;
}

static void pointer_load(ClCx *cx, const MirInst *inst, uint32_t bits) {
  cl_val base = clx_arg(cx, inst, 0);
  clx_set(cx, inst->res, 0,
         bits == 64 ? cl_load(cx->fb, CL_I64, CL_NOTRAP, base, 0)
                    : cl_load_ext(cx->fb, bits, 0, CL_I64, CL_NOTRAP, base, 0));
}

static void pointer_store(ClCx *cx, const MirInst *inst, uint32_t bits) {
  cl_val base = clx_arg(cx, inst, 0);
  if (bits == 64) {
    cl_store(cx->fb, CL_NOTRAP, clx_arg(cx, inst, 1), base, 0);
    return;
  }
  cl_store_trunc(cx->fb, bits, CL_NOTRAP, clx_arg(cx, inst, 1), base, 0);
}

/* `ptr.add`, `ptr.loadu`, `ptr.storeu`, `free`; false when `inst` is none. */
static bool pointer_op(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb;
  const uint32_t bits = access_bits(inst->imm.tag == MI_INT ? inst->imm.i : 8);
  switch ((MirOp)inst->op) {
  case MOP_Free: {
    if (inst->imm.tag != MI_NONE) {
      return false; /* a collection field: clx_record_op */
    }
    cl_call(f, clx_runtime_func(cx->mod, "msrt_free", 1, false), (cl_val[]){clx_arg(cx, inst, 0)}, 1, NULL);
    return true;
  }
  case MOP_PtrAdd:
    clx_set(cx, inst->res, 0, cl_iadd(f, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1)));
    return true;
  case MOP_PtrLoadU:
    pointer_load(cx, inst, bits);
    return true;
  case MOP_PtrStoreU:
    pointer_store(cx, inst, bits);
    return true;
  default:
    return false;
  }
}

bool clx_checked_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  const Overflow *overflow = find_overflow((MirOp)inst->op);
  if (overflow != NULL) {
    checked_arith(cx, inst, overflow);
    return true;
  }
  switch ((MirOp)inst->op) {
  case MOP_UDivChk:
  case MOP_URemChk:
    checked_unsigned_div(cx, inst);
    return true;
  case MOP_FaultSite: /* the checked instruction before it reaches this block's exit by its cold path; this test is false */
    clx_set(cx, inst->res, 0, cl_iconst(cx->fb, CL_I8, 0));
    return true;
  case MOP_INarrowOpt:
  case MOP_F2IOpt:
    opt_convert(cx, inst);
    return true;
  case MOP_StackNear:
    stack_check(cx, inst);
    return true;
  default:
    break;
  }
  if (pointer_op(cx, inst)) {
    return true;
  }
  *handled = false;
  return true;
}

/* Owns the arithmetic, comparison and constant operations that are one or a few Cranelift instructions. */

/* A Float32 lives in an f64 register: round it once to binary32 and back. */
static cl_val round_to_float32(ClCx *cx, cl_val v) {
  return cl_cast(cx->fb, CL_FPROMOTE, CL_F64,
                    cl_cast(cx->fb, CL_FDEMOTE, CL_F32, v));
}

static bool is_float32(ClCx *cx, MirValue value) {
  MsSpan leaves = clx_value_leaves(cx, value);
  return leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_F32;
}

/* Operations that are one Cranelift instruction on their two operands. Shifts take their amount modulo the width in
 * Cranelift, as MIR's do. */
typedef struct Binary {
  MirOp op;
  cl_binop cl;
  bool is_float;
} Binary;

static const Binary binaries[] = {
    {MOP_IAdd, CL_IADD, false}, {MOP_ISub, CL_ISUB, false}, {MOP_IMul, CL_IMUL, false},
    {MOP_And, CL_BAND, false},  {MOP_Or, CL_BOR, false},    {MOP_Xor, CL_BXOR, false},
    {MOP_Shl, CL_ISHL, false},  {MOP_Sshr, CL_SSHR, false}, {MOP_Ushr, CL_USHR, false},
    {MOP_FAdd, CL_FADD, true},  {MOP_FSub, CL_FSUB, true},  {MOP_FMul, CL_FMUL, true},
    {MOP_FDiv, CL_FDIV, true},  {MOP_SDiv, CL_SDIV, false}, {MOP_SRem, CL_SREM, false},
    {MOP_Rotl, CL_ROTL, false}, {MOP_Rotr, CL_ROTR, false}, {MOP_UMulHi, CL_UMULHI, false},
};

static const Binary *find_binary(MirOp op) {
  for (size_t index = 0; index < MS_COUNT_OF(binaries); index++) {
    if (binaries[index].op == op) {
      return &binaries[index];
    }
  }
  return NULL;
}

static void binary_inst(ClCx *cx, const MirInst *inst, const Binary *binary) {
  cl_val v = cl_binary(cx->fb, binary->cl, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1));
  if (binary->is_float && is_float32(cx, inst->res)) {
    v = round_to_float32(cx, v); /* computed in double (exact enough for + - * /), rounded once to binary32 */
  }
  clx_set(cx, inst->res, 0, v);
}

static cl_val float_function(ClCx *cx, const MirInst *inst) {
  cl_unop op = CL_TRUNC;
  switch ((MirOp)inst->op) {
  case MOP_FSqrt:
    op = CL_SQRT;
    break;
  case MOP_FAbs:
    op = CL_FABS;
    break;
  case MOP_FFloor:
    op = CL_FLOOR;
    break;
  case MOP_FCeil:
    op = CL_CEIL;
    break;
  default:
    break;
  }
  cl_val v = cl_unary(cx->fb, op, clx_arg(cx, inst, 0));
  return inst->op == MOP_FSqrt && is_float32(cx, inst->res) ? round_to_float32(cx, v) : v;
}

/* An unsigned 64-bit integer to binary32 with one rounding: a value with the top bit set is halved, keeping the low bit
 * as a sticky bit so the rounding sees it, converted as a signed one, and doubled (exact). Cranelift's own unsigned
 * conversion to a 32-bit float does not lower on x64 (0.136). */
static cl_val unsigned_to_float32(ClCx *cx, cl_val v) {
  cl_fn *f = cx->fb;
  cl_val top = cl_icmp(f, CL_SLT, v, clx_const(cx, 0));
  cl_val halved = cl_bor(f, cl_ushr(f, v, clx_const(cx, 1)), cl_band(f, v, clx_const(cx, 1)));
  cl_val single = cl_cast(f, CL_FCVT_FROM_SINT, CL_F32, cl_select(f, top, halved, v));
  return cl_select(f, top, cl_fadd(f, single, single), single);
}

/* One rounding, straight to binary32 for a Float32 result: through a double it would round twice at the midpoints. */
static cl_val int_to_float(ClCx *cx, const MirInst *inst) {
  const cl_castop convert = inst->op == MOP_U2F ? CL_FCVT_FROM_UINT : CL_FCVT_FROM_SINT;
  if (clx_value_leaves(cx, inst->res).ptr[0] == MIR_LEAF_F32) {
    const cl_val single = inst->op == MOP_U2F ? unsigned_to_float32(cx, clx_arg(cx, inst, 0))
                                                 : cl_cast(cx->fb, convert, CL_F32, clx_arg(cx, inst, 0));
    return cl_cast(cx->fb, CL_FPROMOTE, CL_F64, single);
  }
  return cl_cast(cx->fb, convert, CL_F64, clx_arg(cx, inst, 0));
}

/* `f.bits`: the bit pattern of a Float (64 bits) or Float32 (its 32 bits, as a non-negative Int). */
static cl_val float_bits(ClCx *cx, const MirInst *inst) {
  if (inst->imm.i == 32) {
    cl_val narrow = cl_cast(cx->fb, CL_FDEMOTE, CL_F32, clx_arg(cx, inst, 0));
    return cl_cast(cx->fb, CL_UEXTEND, CL_I64, cl_cast(cx->fb, CL_BITCAST, CL_I32, narrow));
  }
  return cl_cast(cx->fb, CL_BITCAST, CL_I64, clx_arg(cx, inst, 0));
}

/* `bits.f`: a Float of 64 bits, or a Float32 of the low 32 bits. */
static cl_val bits_float(ClCx *cx, const MirInst *inst) {
  if (inst->imm.i == 32) {
    cl_val low = cl_cast(cx->fb, CL_IREDUCE, CL_I32, clx_arg(cx, inst, 0));
    return cl_cast(cx->fb, CL_FPROMOTE, CL_F64, cl_cast(cx->fb, CL_BITCAST, CL_F32, low));
  }
  return cl_cast(cx->fb, CL_BITCAST, CL_F64, clx_arg(cx, inst, 0));
}

/* The one-operand operations; false when `inst` is not one. */
static bool unary_inst(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb;
  cl_val x = inst->nargs > 0 ? clx_arg(cx, inst, 0) : (cl_val){0};
  cl_val v;
  switch ((MirOp)inst->op) {
  case MOP_Not: {
    const cl_type type = clx_value_reg_type(cx, inst->res);
    v = cl_bxor(f, x, cl_iconst(f, type, 1));
    break;
  }
  case MOP_FNeg:
    v = cl_fneg(f, x);
    break;
  case MOP_I2F:
  case MOP_U2F:
    v = int_to_float(cx, inst);
    break;
  case MOP_FBits:
    v = float_bits(cx, inst);
    break;
  case MOP_BitsF:
    v = bits_float(cx, inst);
    break;
  case MOP_B2I:
    v = cl_cast(f, CL_UEXTEND, CL_I64, x);
    break;
  case MOP_INeg:
    v = cl_ineg(f, x);
    break;
  case MOP_Clz:
    v = cl_clz(f, x);
    break;
  case MOP_Ctz:
    v = cl_ctz(f, x);
    break;
  case MOP_Popcnt:
    v = cl_popcnt(f, x);
    break;
  case MOP_FSqrt:
  case MOP_FAbs:
  case MOP_FFloor:
  case MOP_FCeil:
  case MOP_FTrunc:
    v = float_function(cx, inst);
    break;
  default:
    return false;
  }
  clx_set(cx, inst->res, 0, v);
  return true;
}

static cl_icmp_cc int_condition(MirCc cc) {
  static const cl_icmp_cc names[] = {CL_EQ, CL_NE, CL_SLT, CL_SLE, CL_SGT, CL_SGE, CL_ULT, CL_ULE, CL_UGT, CL_UGE};
  return names[cc];
}

/* Ordered, except `!=`, which is also true for an unordered pair. */
static cl_fcmp_cc float_condition(MirCc cc) {
  static const cl_fcmp_cc names[] = {CL_FEQ, CL_FNE, CL_FLT, CL_FLE, CL_FGT, CL_FGE};
  return names[cc];
}

static void compare_inst(ClCx *cx, const MirInst *inst) {
  const MirCc cc = (MirCc)inst->imm.a;
  cl_val v;
  if (inst->op == MOP_FCmp) {
    v = cl_fcmp(cx->fb, float_condition(cc), clx_arg(cx, inst, 0), clx_arg(cx, inst, 1));
  } else {
    v = cl_icmp(cx->fb, int_condition(cc), clx_arg(cx, inst, 0), clx_arg(cx, inst, 1));
  }
  clx_set(cx, inst->res, 0, v);
}

/* A constant. The float's bits are a 64-bit integer, so no decimal text can round it. */
static void constant_inst(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb;
  switch ((MirOp)inst->op) {
  case MOP_FConst: {
    double value;
    const int64_t bits = inst->imm.i;
    __builtin_memcpy(&value, &bits, sizeof value);
    clx_set(cx, inst->res, 0, cl_f64const(f, value));
    return;
  }
  case MOP_BConst:
    clx_set(cx, inst->res, 0, cl_iconst(f, CL_I8, inst->imm.a != 0 ? 1 : 0));
    return;
  default:
    clx_set(cx, inst->res, 0, cl_iconst(f, clx_value_reg_type(cx, inst->res), inst->imm.i));
    return;
  }
}

/* `conv`: a Float32 result of a double takes one rounding; anything else copies its leaves. */
static void conversion_inst(ClCx *cx, const MirInst *inst) {
  MsSpan out = clx_value_leaves(cx, inst->res);
  const bool round = out.len == 1 && out.ptr[0] == MIR_LEAF_F32 &&
                     clx_value_leaves(cx, inst->args[0]).ptr[0] == MIR_LEAF_F64;
  if (round) {
    clx_set(cx, inst->res, 0, round_to_float32(cx, clx_arg(cx, inst, 0)));
    return;
  }
  clx_copy_run(cx, inst->res, 0, inst->args[0], 0, (uint32_t)out.len);
}

bool clx_scalar_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  const Binary *binary = find_binary((MirOp)inst->op);
  if (binary != NULL) {
    binary_inst(cx, inst, binary);
    return true;
  }
  if (unary_inst(cx, inst)) {
    return true;
  }
  switch ((MirOp)inst->op) {
  case MOP_Select:
    clx_set(cx, inst->res, 0, cl_select(cx->fb, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1), clx_arg(cx, inst, 2)));
    return true;
  case MOP_IConst:
  case MOP_BConst:
  case MOP_FConst:
    constant_inst(cx, inst);
    return true;
  case MOP_ICmp:
  case MOP_FCmp:
    compare_inst(cx, inst);
    return true;
  case MOP_Conv:
    conversion_inst(cx, inst);
    return true;
  case MOP_Undef: {
    clx_zero_run(cx, inst->res, 0, (uint32_t)clx_value_leaves(cx, inst->res).len);
    return true;
  }
  case MOP_VoidConst:
    return true; /* nothing to write */
  default:
    *handled = false;
    return true;
  }
}
