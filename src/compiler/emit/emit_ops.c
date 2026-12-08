#include "compiler/emit/emit_cx.h"

#include "abi/layout.h"
#include "compiler/mir/mir_analysis.h"

/* Owns the operations that can fault: checked arithmetic and division, narrowing, and the pieces they split a
 * block into; also the raw pointer operations and the stack check. */


/* The block the fault of the instruction at `cx->cur_index` leaves by: the true edge of the `fault.site` test that
 * follows it, whose block is the exit that closes what is owned there. False when the instruction has no such site. */
static bool fault_exit(const EmitCx *cx, uint32_t *exit) {
  const MirBlockData *block = &cx->func->blocks.ptr[cx->cur_block];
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

void emit_fault_if(EmitCx *cx, const char *condition, const char *fault, const MirValue *args, uint32_t arg_count) {
  MsStrBuild *out = cx->out;
  uint32_t number = cx->next++;
  uint32_t exit = 0;
  const bool leaves = fault_exit(cx, &exit);
  cx->cur_part += 1;
  ms_strbuild_printf(out, "  br i1 %s, label %%f%u, label %%", condition, number);
  emit_label(out, cx->cur_block, cx->cur_part);
  ms_strbuild_printf(out, "\nf%u:\n  call void @%s(", number, fault);
  for (uint32_t arg = 0; arg < arg_count; arg++) {
    ms_strbuild_printf(out, "%si64 %%v%u", arg == 0 ? "" : ", ", args[arg]);
  }
  if (leaves) {
    ms_strbuild_printf(out, ") nomerge\n  br label %%b%u\n", emit_block_target(cx, exit));
  } else {
    /* No exit to leave by (a function that only unwinds): the posted fault ends the program. */
    ms_strbuild_append_text(out, ") nomerge\n  call void @msrt_fault_posted() noreturn\n  unreachable\n");
  }
  emit_label(out, cx->cur_block, cx->cur_part);
  ms_strbuild_append_text(out, ":\n");
}

/* The operations that are an `llvm.<prefix>.with.overflow` intrinsic: the result is the first member of the
 * pair and the second says whether it overflowed. Signed overflow faults as overflow, unsigned as out of
 * range. */
typedef struct Overflow {
  const char *intrinsic;
  const char *fault;
  MirOp op;
} Overflow;

static const Overflow overflows[] = {
    {"sadd", "msrt_post_int_overflow", MOP_IAddChk}, {"ssub", "msrt_post_int_overflow", MOP_ISubChk},
    {"smul", "msrt_post_int_overflow", MOP_IMulChk}, {"ssub", "msrt_post_int_overflow", MOP_INegChk},
    {"uadd", "msrt_post_int_range", MOP_UAddChk},    {"usub", "msrt_post_int_range", MOP_USubChk},
    {"umul", "msrt_post_int_range", MOP_UMulChk},
};

static const Overflow *find_overflow(MirOp op) {
  for (size_t index = 0; index < MS_COUNT_OF(overflows); index++) {
    if (overflows[index].op == op) {
      return &overflows[index];
    }
  }
  return NULL;
}

static void checked_arith(EmitCx *cx, const MirInst *inst, const Overflow *kind) {
  const MirValue *args = inst->args;
  uint32_t number = cx->next++;
  bool negate = inst->op == MOP_INegChk;
  ms_strbuild_printf(cx->out, "  %%x%u = call { i64, i1 } @llvm.%s.with.overflow.i64(i64 ", number, kind->intrinsic);
  if (negate) {
    ms_strbuild_printf(cx->out, "0, i64 %%v%u)\n", args[0]);
  } else {
    ms_strbuild_printf(cx->out, "%%v%u, i64 %%v%u)\n", args[0], args[1]);
  }
  ms_strbuild_printf(cx->out, "  %%v%u = extractvalue { i64, i1 } %%x%u, 0\n  %%o%u = extractvalue { i64, i1 } %%x%u, 1\n",
                     inst->res, number, number, number);
  char flag[24];
  emit_register_name(flag, sizeof flag, "o", number);
  int64_t lo = 0;
  int64_t hi = 0;
  bool sized = mir_sized_result_range(cx->module, cx->func, inst, &lo, &hi);
  emit_fault_if(cx, flag, sized ? "msrt_post_int_range" : kind->fault, NULL, 0);
}

/* A check's result is defined before its fault branch, so the exit it leaves by may be joined by code that uses the
 * result (an inlined callee's exit continues in its caller); on the fault path it is a harmless value. A zero
 * divisor, and the one overflowing quotient, are replaced by 1 for the division itself. */

/* `udiv.chk` and `urem.chk` fault on a zero divisor; the quotient and remainder of two unsigned values always fit. */
static void checked_unsigned_div(EmitCx *cx, const MirInst *inst) {
  const MirValue *args = inst->args;
  const bool is_div = inst->op == MOP_UDivChk;
  uint32_t number = cx->next++;
  char name[24];
  ms_strbuild_printf(cx->out, "  %%z%u = icmp eq i64 %%v%u, 0\n  %%d%u = select i1 %%z%u, i64 1, i64 %%v%u\n", number,
                     args[1], number, number, args[1]);
  ms_strbuild_printf(cx->out, "  %%v%u = %s i64 %%v%u, %%d%u\n", inst->res, is_div ? "udiv" : "urem", args[0], number);
  emit_register_name(name, sizeof name, "z", number);
  emit_fault_if(cx, name, is_div ? "msrt_post_div_zero" : "msrt_post_rem_zero", NULL, 0);
}

/* `inarrow.opt`, `f2i.opt`: the optional is [fits, value]. The value leaf is the integer register itself (or
 * the saturating conversion of the float), which only means something when it fits. */
static void opt_convert(EmitCx *cx, const MirInst *inst) {
  MsStrBuild *out = cx->out;
  uint32_t number = cx->next++;
  MirValue source = inst->args[0];
  if (inst->op == MOP_INarrowOpt) {
    int64_t lo = 0;
    int64_t hi = 0;
    MirTy element = mir_ty_data(cx->module, emit_value_type(cx, inst->res))->elem;
    mir_narrow_range(cx->module, emit_value_type(cx, source), element, &lo, &hi);
    ms_strbuild_printf(out,
                       "  %%o%ua = icmp sge i64 %%v%u, %lld\n  %%o%ub = icmp sle i64 %%v%u, %lld\n"
                       "  %%v%u = and i1 %%o%ua, %%o%ub\n",
                       number, source, (long long)lo, number, source, (long long)hi, inst->res, number, number);
    emit_copy_leaf(cx, inst->res, 1, source, 0);
    return;
  }
  ms_strbuild_printf(out,
                     "  %%o%ua = fcmp oge double %%v%u, -9223372036854775808.0\n"
                     "  %%o%ub = fcmp olt double %%v%u, 9223372036854775808.0\n"
                     "  %%v%u = and i1 %%o%ua, %%o%ub\n"
                     "  %%v%u.1 = call i64 @llvm.fptosi.sat.i64.f64(double %%v%u)\n",
                     number, source, number, source, inst->res, number, number, inst->res, source);
}

/* `stack.low`, `stack.near`: whether the stack pointer is below the running segment's limit (plus the
 * headroom). The limit is the word at the end of the stack's region, which is aligned to its size, so one mask
 * of the frame address finds it. */
static void stack_check(EmitCx *cx, const MirInst *inst) {
  MsStrBuild *out = cx->out;
  uint32_t number = cx->next++;
  ms_strbuild_printf(out, "  %%f%u = call ptr @llvm.frameaddress.p0(i32 0)\n  %%sp%u = ptrtoint ptr %%f%u to i64\n",
                     number, number, number);
  /* An empty asm hides the frame address's low bits from the compiler (see emit_unwinding_address). */
  ms_strbuild_printf(out, "  %%so%u = call i64 asm \"\", \"=r,0\"(i64 %%sp%u)\n", number, number);
  ms_strbuild_printf(out, "  %%sm%u = and i64 %%so%u, %lld\n  %%c%u = add i64 %%sm%u, %lld\n", number, number,
                     -(long long)MS_STACK_REGION, number, number,
                     (long long)(MS_STACK_REGION - MS_STACK_CELL_LIMIT));
  ms_strbuild_printf(out, "  %%l%up = inttoptr i64 %%c%u to ptr\n  %%l%u = load i64, ptr %%l%up\n", number, number,
                     number, number);
  if (inst->op == MOP_StackNear) {
    ms_strbuild_printf(out, "  %%lm%u = add i64 %%l%u, %lld\n  %%v%u = icmp ult i64 %%sp%u, %%lm%u\n", number,
                       number, (long long)inst->imm.i, inst->res, number, number);
    return;
  }
  ms_strbuild_printf(out, "  %%v%u = icmp ult i64 %%sp%u, %%l%u\n", inst->res, number, number);
}

/* The memory type of an unsigned access `bytes` wide: `ptr.loadu` and `ptr.storeu` take 1, 2, 4 or 8, and any
 * other width is a word. */
static const char *word_type(int64_t bytes) {
  switch (bytes) {
  case 1:
    return "i8";
  case 2:
    return "i16";
  case 4:
    return "i32";
  default:
    return "i64";
  }
}

static void pointer_load(EmitCx *cx, const MirInst *inst, const char *type, bool word) {
  char base[24];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out, "  %%l%u = load %s, ptr %s\n", number, type, base);
  if (word) {
    ms_strbuild_printf(cx->out, "  %%v%u = or i64 %%l%u, 0\n", inst->res, number);
  } else {
    ms_strbuild_printf(cx->out, "  %%v%u = zext %s %%l%u to i64\n", inst->res, type, number);
  }
}

static void pointer_store(EmitCx *cx, const MirInst *inst, const char *type, bool word) {
  char base[24];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  uint32_t number = cx->next++;
  if (word) {
    ms_strbuild_printf(cx->out, "  store i64 %%v%u, ptr %s\n", inst->args[1], base);
    return;
  }
  /* A byte store is element memory, not header memory: tagged so it does not alias the header fields. */
  ms_strbuild_printf(cx->out, "  %%t%u = trunc i64 %%v%u to %s\n  store %s %%t%u, ptr %s%s\n", number, inst->args[1],
                     type, type, number, base, type[1] == '8' && type[2] == 0 ? ", !tbaa !900002" : "");
}

static void emit_free(EmitCx *cx, const MirInst *inst) {
  char block[32];
  emit_pointer(cx, inst->args[0], block, sizeof block);
  ms_strbuild_printf(cx->out, "  call void @msrt_free(ptr %s)\n", block);
}

/* `ptr.add`, `ptr.loadu`, `ptr.storeu`, `free`; false when `inst` is none. */
static bool pointer_op(EmitCx *cx, const MirInst *inst) {
  MsStrBuild *out = cx->out;
  int64_t width = inst->imm.tag == MI_INT ? inst->imm.i : 8;
  const char *type = word_type(width);
  bool word = type[1] == '6';
  switch ((MirOp)inst->op) {
  case MOP_Free:
    if (inst->imm.tag != MI_NONE) {
      return false;
    }
    emit_free(cx, inst);
    return true;
  case MOP_PtrAdd:
    ms_strbuild_printf(out, "  %%v%u = add i64 %%v%u, %%v%u\n", inst->res, inst->args[0], inst->args[1]);
    return true;
  case MOP_PtrLoadU:
    pointer_load(cx, inst, type, word);
    return true;
  case MOP_PtrStoreU:
    pointer_store(cx, inst, type, word);
    return true;
  default:
    return false;
  }
}

bool emit_checked_op(EmitCx *cx, const MirInst *inst, bool *handled) {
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
    ms_strbuild_printf(cx->out, "  %%v%u = icmp ne i1 0, 0\n", inst->res);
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

/* Owns the arithmetic, comparison and constant operations that are one or a few LLVM instructions. */

/* Operations that are one LLVM instruction on their two operands. `masked` shifts take their amount modulo
 * the width, which LLVM leaves undefined past it. */
typedef struct Binary {
  const char *mnemonic;
  MirOp op;
  bool masked;
} Binary;

static const Binary binaries[] = {
    {"add", MOP_IAdd, false},   {"sub", MOP_ISub, false},   {"mul", MOP_IMul, false},
    {"and", MOP_And, false},    {"or", MOP_Or, false},      {"xor", MOP_Xor, false},
    {"shl", MOP_Shl, true},     {"ashr", MOP_Sshr, true},   {"lshr", MOP_Ushr, true},
    {"fadd", MOP_FAdd, false},  {"fsub", MOP_FSub, false},  {"fmul", MOP_FMul, false},
    {"fdiv", MOP_FDiv, false},  {"sdiv", MOP_SDiv, false},  {"srem", MOP_SRem, false},
};

static const Binary *find_binary(MirOp op) {
  for (size_t index = 0; index < MS_COUNT_OF(binaries); index++) {
    if (binaries[index].op == op) {
      return &binaries[index];
    }
  }
  return NULL;
}

/* Rounds the double named by `source` to the nearest float and back, into `%v<res>`: a Float32 lives in a
 * double register. */
static void round_to_float32(EmitCx *cx, MirValue res, const char *source) {
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out, "  %%r%u = fptrunc double %s to float\n  %%v%u = fpext float %%r%u to double\n",
                     number, source, res, number);
}

static bool is_float32(EmitCx *cx, MirValue value) {
  MsSpan leaves = emit_value_leaves(cx, value);
  return leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_F32;
}

static void binary_inst(EmitCx *cx, const MirInst *inst, const Binary *binary) {
  const char *type = emit_value_register_type(cx, inst->res);
  uint32_t number = cx->next++;
  if (binary->masked && cx->is_iconst != NULL && cx->is_iconst[inst->args[1]]) {
    /* A shift by a constant: the amount is masked here, not by an `and` of two constants. */
    ms_strbuild_printf(cx->out, "  %%v%u = %s %s %%v%u, %lld\n", inst->res, binary->mnemonic, type, inst->args[0],
                       (long long)(cx->iconst[inst->args[1]] & 63));
    return;
  }
  if (binary->masked) {
    ms_strbuild_printf(cx->out, "  %%m%u = and %s %%v%u, 63\n  %%v%u = %s %s %%v%u, %%m%u\n", number, type,
                       inst->args[1], inst->res, binary->mnemonic, type, inst->args[0], number);
    return;
  }
  if (type[0] == 'd' && is_float32(cx, inst->res)) {
    /* Computed in double (exact enough for + - * /), rounded once to binary32. */
    char source[24];
    ms_strbuild_printf(cx->out, "  %%t%u = %s double %%v%u, %%v%u\n", number, binary->mnemonic, inst->args[0],
                       inst->args[1]);
    emit_register_name(source, sizeof source, "t", number);
    round_to_float32(cx, inst->res, source);
    return;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = %s %s %%v%u, %%v%u\n", inst->res, binary->mnemonic, type, inst->args[0],
                     inst->args[1]);
}

/* Rotates are funnel shifts of a value with itself; the high half of an unsigned product is a 128-bit
 * multiply; `select` picks by a flag. */
static bool wide_inst(EmitCx *cx, const MirInst *inst) {
  const MirValue *args = inst->args;
  uint32_t number = cx->next++;
  switch ((MirOp)inst->op) {
  case MOP_Rotl:
  case MOP_Rotr:
    ms_strbuild_printf(cx->out, "  %%v%u = call i64 @llvm.%s.i64(i64 %%v%u, i64 %%v%u, i64 %%v%u)\n", inst->res,
                       inst->op == MOP_Rotl ? "fshl" : "fshr", args[0], args[0], args[1]);
    return true;
  case MOP_UMulHi:
    ms_strbuild_printf(cx->out,
                       "  %%w%ua = zext i64 %%v%u to i128\n  %%w%ub = zext i64 %%v%u to i128\n"
                       "  %%w%uc = mul i128 %%w%ua, %%w%ub\n  %%w%ud = lshr i128 %%w%uc, 64\n"
                       "  %%v%u = trunc i128 %%w%ud to i64\n",
                       number, args[0], number, args[1], number, number, number, number, number, inst->res, number);
    return true;
  case MOP_Select: {
    const char *type = emit_value_register_type(cx, inst->res);
    ms_strbuild_printf(cx->out, "  %%v%u = select i1 %%v%u, %s %%v%u, %s %%v%u\n", inst->res, args[0], type, args[1],
                       type, args[2]);
    return true;
  }
  default:
    return false;
  }
}

static const char *float_function(MirOp op) {
  switch (op) {
  case MOP_FSqrt:
    return "sqrt";
  case MOP_FAbs:
    return "fabs";
  case MOP_FFloor:
    return "floor";
  case MOP_FCeil:
    return "ceil";
  default:
    return "trunc";
  }
}

static void float_function_inst(EmitCx *cx, const MirInst *inst) {
  if (inst->op == MOP_FSqrt && is_float32(cx, inst->res)) {
    char source[24];
    uint32_t number = cx->next++;
    ms_strbuild_printf(cx->out, "  %%t%u = call double @llvm.sqrt.f64(double %%v%u)\n", number, inst->args[0]);
    emit_register_name(source, sizeof source, "t", number);
    round_to_float32(cx, inst->res, source);
    return;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = call double @llvm.%s.f64(double %%v%u)\n", inst->res,
                     float_function((MirOp)inst->op), inst->args[0]);
}

static void int_to_float(EmitCx *cx, const MirInst *inst) {
  const char *convert = inst->op == MOP_U2F ? "uitofp" : "sitofp";
  if (emit_value_leaves(cx, inst->res).ptr[0] == MIR_LEAF_F32) {
    /* One rounding, straight to binary32: through a double it would round twice at the midpoints. */
    uint32_t number = cx->next++;
    ms_strbuild_printf(cx->out, "  %%i%u = %s i64 %%v%u to float\n  %%v%u = fpext float %%i%u to double\n",
                       number, convert, inst->args[0], inst->res, number);
    return;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = %s i64 %%v%u to double\n", inst->res, convert, inst->args[0]);
}

/* `f.bits`: the bit pattern of a Float (64 bits) or Float32 (its 32 bits, as a non-negative Int). */
static void float_bits(EmitCx *cx, const MirInst *inst) {
  if (inst->imm.i == 32) {
    uint32_t number = cx->next++;
    ms_strbuild_printf(cx->out,
                       "  %%i%ua = fptrunc double %%v%u to float\n  %%i%ub = bitcast float %%i%ua to i32\n"
                       "  %%v%u = zext i32 %%i%ub to i64\n",
                       number, inst->args[0], number, number, inst->res, number);
    return;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = bitcast double %%v%u to i64\n", inst->res, inst->args[0]);
}

/* `bits.f`: a Float of 64 bits, or a Float32 of the low 32 bits. */
static void bits_float(EmitCx *cx, const MirInst *inst) {
  if (inst->imm.i == 32) {
    uint32_t number = cx->next++;
    ms_strbuild_printf(cx->out,
                       "  %%i%ua = trunc i64 %%v%u to i32\n  %%i%ub = bitcast i32 %%i%ua to float\n"
                       "  %%v%u = fpext float %%i%ub to double\n",
                       number, inst->args[0], number, number, inst->res, number);
    return;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = bitcast i64 %%v%u to double\n", inst->res, inst->args[0]);
}

/* The one-operand operations. */
static bool unary_inst(EmitCx *cx, const MirInst *inst) {
  MsStrBuild *out = cx->out;
  switch ((MirOp)inst->op) {
  case MOP_Not: {
    const char *type = emit_value_register_type(cx, inst->res);
    ms_strbuild_printf(out, "  %%v%u = xor %s %%v%u, %s\n", inst->res, type, inst->args[0],
                       type[1] == '1' ? "true" : "1");
    return true;
  }
  case MOP_FNeg:
    ms_strbuild_printf(out, "  %%v%u = fneg double %%v%u\n", inst->res, inst->args[0]);
    return true;
  case MOP_I2F:
  case MOP_U2F:
    int_to_float(cx, inst);
    return true;
  case MOP_FBits:
    float_bits(cx, inst);
    return true;
  case MOP_BitsF:
    bits_float(cx, inst);
    return true;
  case MOP_B2I:
    ms_strbuild_printf(out, "  %%v%u = zext i1 %%v%u to i64\n", inst->res, inst->args[0]);
    return true;
  case MOP_INeg:
    ms_strbuild_printf(out, "  %%v%u = sub i64 0, %%v%u\n", inst->res, inst->args[0]);
    return true;
  case MOP_Clz:
  case MOP_Ctz:
    ms_strbuild_printf(out, "  %%v%u = call i64 @llvm.%s.i64(i64 %%v%u, i1 false)\n", inst->res,
                       inst->op == MOP_Clz ? "ctlz" : "cttz", inst->args[0]);
    return true;
  case MOP_Popcnt:
    ms_strbuild_printf(out, "  %%v%u = call i64 @llvm.ctpop.i64(i64 %%v%u)\n", inst->res, inst->args[0]);
    return true;
  case MOP_FSqrt:
  case MOP_FAbs:
  case MOP_FFloor:
  case MOP_FCeil:
  case MOP_FTrunc:
    float_function_inst(cx, inst);
    return true;
  default:
    return false;
  }
}

static const char *condition_name(MirCc cc, bool is_float) {
  static const char *const int_names[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
  static const char *const float_names[] = {"oeq", "une", "olt", "ole", "ogt", "oge"};
  return is_float ? float_names[cc] : int_names[cc];
}

static void compare_inst(EmitCx *cx, const MirInst *inst) {
  bool is_float = inst->op == MOP_FCmp;
  const char *type = is_float ? "double" : emit_value_register_type(cx, inst->args[0]);
  ms_strbuild_printf(cx->out, "  %%v%u = %s %s %s %%v%u, %%v%u\n", inst->res, is_float ? "fcmp" : "icmp",
                     condition_name((MirCc)inst->imm.a, is_float), type, inst->args[0], inst->args[1]);
}

/* A constant. The float's bits go through an integer and a cast, so no decimal text can round it. */
static void constant_inst(EmitCx *cx, const MirInst *inst) {
  switch ((MirOp)inst->op) {
  case MOP_FConst:
    ms_strbuild_printf(cx->out, "  %%v%u = bitcast i64 %lld to double\n", inst->res, (long long)inst->imm.i);
    return;
  case MOP_BConst:
    ms_strbuild_printf(cx->out, "  %%v%u = or i1 false, %s\n", inst->res, inst->imm.a != 0 ? "true" : "false");
    return;
  default:
    ms_strbuild_printf(cx->out, "  %%v%u = add %s 0, %lld\n", inst->res, emit_value_register_type(cx, inst->res),
                       (long long)inst->imm.i);
    return;
  }
}

/* `conv`: a Float32 result of a double takes one rounding; anything else copies its leaves. */
static void conversion_inst(EmitCx *cx, const MirInst *inst) {
  char source[24];
  emit_register_name(source, sizeof source, "v", inst->args[0]);
  MsSpan out = emit_value_leaves(cx, inst->res);
  bool round = out.len == 1 && out.ptr[0] == MIR_LEAF_F32 &&
               emit_value_leaves(cx, inst->args[0]).ptr[0] == MIR_LEAF_F64;
  if (round) {
    round_to_float32(cx, inst->res, source);
    return;
  }
  for (uint32_t leaf = 0; leaf < out.len; leaf++) {
    emit_copy_leaf(cx, inst->res, leaf, inst->args[0], leaf);
  }
}

static void undef(EmitCx *cx, const MirInst *inst) {
  if (emit_wide_zero(cx, inst->res)) {
    return;
  }
  MsSpan leaves = emit_value_leaves(cx, inst->res);
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
    emit_zero_leaf(cx, inst->res, leaf, leaves.ptr[leaf]);
  }
}

bool emit_scalar_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  if (emit_narrow_inst(cx, inst)) {
    return true;
  }
  const Binary *binary = find_binary((MirOp)inst->op);
  if (binary != NULL) {
    binary_inst(cx, inst, binary);
    return true;
  }
  if (unary_inst(cx, inst) || wide_inst(cx, inst)) {
    return true;
  }
  switch ((MirOp)inst->op) {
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
  case MOP_Undef:
    undef(cx, inst);
    return true;
  case MOP_VoidConst:
    return true; /* nothing to write */
  default:
    *handled = false;
    return true;
  }
}
