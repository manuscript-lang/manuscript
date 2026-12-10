/* Owns Cranelift leaf memory ops, checked/faulting ops, raw pointer ops, stack check, scalar ops, and string/bytes. */
#include "compiler/emit_cl/cl_cx.h"

#include "abi/layout.h"
#include "base/alloc.h"
#include "base/fatal.h"

/* ---- leaf memory and slot operations ---- */

static cl_val clx_load_at(ClCx *cx, MirLeaf leaf, cl_val base, int32_t offset) {
  cl_fn *f = cx->fb;
  switch (leaf) {
  case MIR_LEAF_I64:
  case MIR_LEAF_PTR: return cl_load(f, CL_I64, CL_NOTRAP, base, offset);
  case MIR_LEAF_F64: return cl_load(f, CL_F64, CL_NOTRAP, base, offset);
  case MIR_LEAF_I8: return cl_load(f, CL_I8, CL_NOTRAP, base, offset);
  case MIR_LEAF_N8: return cl_load_ext(f, 8, 1, CL_I64, CL_NOTRAP, base, offset);
  case MIR_LEAF_N16: return cl_load_ext(f, 16, 1, CL_I64, CL_NOTRAP, base, offset);
  case MIR_LEAF_N32: return cl_load_ext(f, 32, 1, CL_I64, CL_NOTRAP, base, offset);
  case MIR_LEAF_U8: return cl_load_ext(f, 8, 0, CL_I64, CL_NOTRAP, base, offset);
  case MIR_LEAF_U16: return cl_load_ext(f, 16, 0, CL_I64, CL_NOTRAP, base, offset);
  case MIR_LEAF_U32: return cl_load_ext(f, 32, 0, CL_I64, CL_NOTRAP, base, offset);
  default: return cl_cast(f, CL_FPROMOTE, CL_F64, cl_load(f, CL_F32, CL_NOTRAP, base, offset));
  }
}

static void clx_store_at(ClCx *cx, MirLeaf leaf, cl_val v, cl_val base, int32_t offset) {
  cl_fn *f = cx->fb;
  switch (leaf) {
  case MIR_LEAF_I64:
  case MIR_LEAF_PTR:
  case MIR_LEAF_F64:
  case MIR_LEAF_I8: cl_store(f, CL_NOTRAP, v, base, offset); return;
  case MIR_LEAF_N8:
  case MIR_LEAF_U8: cl_store_trunc(f, 8, CL_NOTRAP, v, base, offset); return;
  case MIR_LEAF_N16:
  case MIR_LEAF_U16: cl_store_trunc(f, 16, CL_NOTRAP, v, base, offset); return;
  case MIR_LEAF_N32:
  case MIR_LEAF_U32: cl_store_trunc(f, 32, CL_NOTRAP, v, base, offset); return;
  default: cl_store(f, CL_NOTRAP, cl_cast(f, CL_FDEMOTE, CL_F32, v), base, offset); return;
  }
}

cl_val clx_get(ClCx *cx, MirValue value, uint32_t leaf) {
  if (cx->cells != NULL && cx->cells[value].wide) {
    return clx_load_at(cx, clx_value_leaves(cx, value).ptr[leaf], clx_cell(cx, value),
                       (int32_t)cx->cells[value].offsets[leaf]);
  }
  return cx->regs[cx->first[value] + leaf];
}

void clx_set(ClCx *cx, MirValue value, uint32_t leaf, cl_val reg) {
  if (cx->cells != NULL && cx->cells[value].wide) {
    clx_store_at(cx, clx_value_leaves(cx, value).ptr[leaf], reg, clx_cell(cx, value),
                 (int32_t)cx->cells[value].offsets[leaf]);
    return;
  }
  cx->regs[cx->first[value] + leaf] = reg;
}

void clx_load_leaf(ClCx *cx, MirLeaf leaf, MirValue dst, uint32_t index, cl_val base, int32_t offset) {
  clx_set(cx, dst, index, clx_load_at(cx, leaf, base, offset));
}

void clx_store_leaf(ClCx *cx, MirLeaf leaf, MirValue src, uint32_t index, cl_val base, int32_t offset) {
  clx_store_at(cx, leaf, clx_get(cx, src, index), base, offset);
}

void clx_leaves_at(ClCx *cx, MirValue value, cl_val base, bool load) {
  MsSpan leaves = clx_value_leaves(cx, value);
  if (clx_is_wide(cx, value)) {
    clx_copy_cell_bytes(cx, value, base, load);
    return;
  }
  size_t bytes = 0;
  if (!ms_size_mul(leaves.len + 1, sizeof(uint32_t), &bytes)) ms_fatal(MS_FATAL_OVERFLOW, "leaf count");
  uint32_t *offsets = ms_alloc_zeroed(bytes);
  (void)mir_type_layout(cx->layouts, clx_value_type(cx, value), offsets);
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
    if (load) clx_load_leaf(cx, leaves.ptr[leaf], value, leaf, base, (int32_t)offsets[leaf]);
    else clx_store_leaf(cx, leaves.ptr[leaf], value, leaf, base, (int32_t)offsets[leaf]);
  }
  ms_free(offsets);
}

void clx_zero_leaf(ClCx *cx, MirValue dst, uint32_t index, MirLeaf leaf) {
  cl_fn *f = cx->fb;
  cl_type t = clx_reg_type(leaf);
  clx_set(cx, dst, index, t == CL_F64 ? cl_f64const(f, 0.0) : (t == CL_I8 ? cl_iconst(f, CL_I8, 0) : cl_i64const(f, 0)));
}

void clx_copy_leaf(ClCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from) {
  cl_fn *f = cx->fb;
  const cl_type want = clx_reg_type(clx_value_leaves(cx, dst).ptr[to]);
  const cl_type have = clx_reg_type(clx_value_leaves(cx, src).ptr[from]);
  cl_val v = clx_get(cx, src, from);
  if (want != have) {
    if (want == CL_I8) v = cl_icmp(f, CL_NE, v, cl_i64const(f, 0));
    else if (have == CL_I8) v = cl_cast(f, CL_UEXTEND, CL_I64, v);
    else v = cl_cast(f, CL_BITCAST, want, v);
  }
  clx_set(cx, dst, to, v);
}

bool clx_memory_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_Slot:
    if (inst->imm.tag == MI_INT) {
      clx_set(cx, inst->res, 0, cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, (uint32_t)inst->imm.i, 4), 0));
    } else {
      uint32_t bytes = mir_slot_bytes(cx->layouts, inst->imm.a);
      cl_val addr = cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, bytes, 3), 0);
      cl_fill(cx->fb, addr, 0, bytes);
      clx_set(cx, inst->res, 0, addr);
    }
    return true;
  case MOP_Load:
  case MOP_Take: clx_leaves_at(cx, inst->res, clx_arg(cx, inst, 0), true); return true;
  case MOP_Store:
  case MOP_Put: clx_leaves_at(cx, inst->args[1], clx_arg(cx, inst, 0), false); return true;
  case MOP_PtrField: {
    if (cx->module->type_defs.ptr[inst->imm.a].indirect) { cx->why = "record behind a pointer"; return false; }
    const uint32_t off = inst->imm.c == 0 ? mir_field_offset(cx->layouts, inst->imm.a, inst->imm.b)
                                          : mir_nested_field_offset(cx->layouts, inst->imm.a, inst->imm.b, inst->imm.c - 1);
    clx_set(cx, inst->res, 0, cl_iadd(cx->fb, clx_arg(cx, inst, 0), clx_const(cx, off)));
    return true;
  }
  case MOP_PtrOf: {
    /* A value kept in memory is read where it is; any other value gets a copy in the frame. */
    const MirValue value = inst->args[0];
    if (clx_is_wide(cx, value)) { clx_set(cx, inst->res, 0, clx_cell(cx, value)); return true; }
    const uint32_t bytes = mir_type_mem(cx->layouts, clx_value_type(cx, value)).size;
    const cl_val addr = cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, bytes == 0 ? 8 : bytes, 3), 0);
    clx_leaves_at(cx, value, addr, false);
    clx_set(cx, inst->res, 0, addr);
    return true;
  }
  case MOP_PtrAlt: {
    uint32_t offset = 0;
    bool boxed = false;
    if (!mir_alt_field_place(cx->layouts, inst->imm.a, inst->imm.b, inst->imm.c, &offset, &boxed)) { cx->why = "a case field with no address"; return false; }
    cl_val base = clx_arg(cx, inst, 0);
    if (boxed) base = cl_load(cx->fb, CL_I64, CL_NOTRAP, base, 0);
    clx_set(cx, inst->res, 0, cl_iadd(cx->fb, base, clx_const(cx, offset)));
    return true;
  }
  default: *handled = false; return true;
  }
}

/* ---- checked, pointer, and stack operations ---- */

void clx_fault_if(ClCx *cx, cl_val condition, ClPost post, const cl_val *args, uint32_t nargs) {
  cl_fn *f = cx->fb;
  uint32_t exit = 0;
  const bool leaves = mir_fault_exit(cx->func, cx->cur_block, cx->cur_index, &exit);
  const cl_block fault = cl_block_new(f), next = cl_block_new(f);
  cl_cold(f, fault);
  cl_br(f, condition, fault, next);
  cl_enter(f, fault);
  cl_call(f, clx_post_func(cx->mod, post), args, nargs, NULL);
  if (leaves) {
    cl_jump0(f, cx->blocks[exit]);
  } else {
    cl_call(f, clx_post_func(cx->mod, CLX_POST_FAULT_POSTED), NULL, 0, NULL);
    cl_trap(f, 1);
  }
  cl_enter(f, next);
  cx->cur = next;
}

bool clx_checked_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  static const struct { MirOp op; cl_ovfop cl; ClPost fault; } OVERFLOWS[] = {
      {MOP_IAddChk, CL_SADD_OVF, CLX_POST_INT_OVERFLOW}, {MOP_ISubChk, CL_SSUB_OVF, CLX_POST_INT_OVERFLOW},
      {MOP_IMulChk, CL_SMUL_OVF, CLX_POST_INT_OVERFLOW},
      {MOP_UAddChk, CL_UADD_OVF, CLX_POST_INT_RANGE},    {MOP_USubChk, CL_USUB_OVF, CLX_POST_INT_RANGE},
      {MOP_UMulChk, CL_UMUL_OVF, CLX_POST_INT_RANGE},
  };
  cl_fn *f = cx->fb;
  for (size_t i = 0; i < MS_COUNT_OF(OVERFLOWS); i++) {
    if (OVERFLOWS[i].op != (MirOp)inst->op) continue;
    cl_ovf_result r = cl_ovf(f, OVERFLOWS[i].cl, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1));
    clx_set(cx, inst->res, 0, r.result);
    int64_t lo = 0, hi = 0;
    clx_fault_if(cx, r.flag, mir_sized_result_range(cx->module, cx->func, inst, &lo, &hi) ? CLX_POST_INT_RANGE : OVERFLOWS[i].fault, NULL, 0);
    return true;
  }
  const int64_t w = inst->imm.tag == MI_INT ? inst->imm.i : 8;
  const uint32_t bits = w == 1 || w == 2 || w == 4 ? (uint32_t)w * 8 : 64;
  switch ((MirOp)inst->op) {
  case MOP_UDivChk:
  case MOP_URemChk: {
    const bool is_div = inst->op == MOP_UDivChk;
    cl_val zero = cl_icmp(f, CL_EQ, clx_arg(cx, inst, 1), clx_const(cx, 0));
    cl_val div = cl_select(f, zero, clx_const(cx, 1), clx_arg(cx, inst, 1));
    clx_set(cx, inst->res, 0, is_div ? cl_udiv(f, clx_arg(cx, inst, 0), div) : cl_urem(f, clx_arg(cx, inst, 0), div));
    clx_fault_if(cx, zero, is_div ? CLX_POST_DIV_ZERO : CLX_POST_REM_ZERO, NULL, 0);
    return true;
  }
  case MOP_FaultSite: clx_set(cx, inst->res, 0, cl_iconst(f, CL_I8, 0)); return true;
  case MOP_StackNear: {
    cl_val sp = cl_sp(f);
    cl_val region = cl_band(f, sp, clx_const(cx, -(int64_t)MS_STACK_REGION));
    cl_val cell = cl_iadd(f, region, clx_const(cx, (int64_t)(MS_STACK_REGION - MS_STACK_CELL_LIMIT)));
    cl_val limit = cl_iadd(f, cl_load(f, CL_I64, CL_NOTRAP, cell, 0), clx_const(cx, inst->imm.i));
    clx_set(cx, inst->res, 0, cl_icmp(f, CL_ULT, sp, limit));
    return true;
  }
  case MOP_Free:
    if (inst->imm.tag != MI_NONE) { *handled = false; return true; }
    cl_call(f, clx_runtime_func(cx->mod, "msrt_free", 1, false), (cl_val[]){clx_arg(cx, inst, 0)}, 1, NULL);
    return true;
  case MOP_PtrAdd: clx_set(cx, inst->res, 0, cl_iadd(f, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1))); return true;
  case MOP_PtrLoadU: {
    cl_val base = clx_arg(cx, inst, 0);
    clx_set(cx, inst->res, 0, bits == 64 ? cl_load(f, CL_I64, CL_NOTRAP, base, 0) : cl_load_ext(f, bits, 0, CL_I64, CL_NOTRAP, base, 0));
    return true;
  }
  case MOP_PtrStoreU: {
    cl_val base = clx_arg(cx, inst, 0);
    if (bits == 64) cl_store(f, CL_NOTRAP, clx_arg(cx, inst, 1), base, 0);
    else cl_store_trunc(f, bits, CL_NOTRAP, clx_arg(cx, inst, 1), base, 0);
    return true;
  }
  default: *handled = false; return true;
  }
}

/* ---- scalar and string operations ---- */

static cl_val round_to_float32(ClCx *cx, cl_val v) {
  return cl_cast(cx->fb, CL_FPROMOTE, CL_F64, cl_cast(cx->fb, CL_FDEMOTE, CL_F32, v));
}

static bool is_float32(ClCx *cx, MirValue v) {
  MsSpan leaves = clx_value_leaves(cx, v);
  return leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_F32;
}

static cl_val unsigned_to_float32(ClCx *cx, cl_val v) {
  cl_fn *f = cx->fb;
  cl_val top = cl_icmp(f, CL_SLT, v, clx_const(cx, 0));
  cl_val halved = cl_bor(f, cl_ushr(f, v, clx_const(cx, 1)), cl_band(f, v, clx_const(cx, 1)));
  cl_val single = cl_cast(f, CL_FCVT_FROM_SINT, CL_F32, cl_select(f, top, halved, v));
  return cl_select(f, top, cl_fadd(f, single, single), single);
}

static bool clx_cast(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb;
  cl_val x = clx_arg(cx, inst, 0);
  switch ((MirCast)inst->imm.a) {
  case MCA_B2I: clx_set(cx, inst->res, 0, cl_cast(f, CL_UEXTEND, CL_I64, x)); return true;
  case MCA_NARROW_OPT: {
    int64_t lo = 0, hi = 0;
    const MirValue src = inst->args[0];
    mir_narrow_range(cx->module, clx_value_type(cx, src), mir_ty_data(cx->module, clx_value_type(cx, inst->res))->elem, &lo, &hi);
    clx_set(cx, inst->res, 0, cl_band(f, cl_icmp(f, CL_SGE, x, clx_const(cx, lo)), cl_icmp(f, CL_SLE, x, clx_const(cx, hi))));
    clx_copy_leaf(cx, inst->res, 1, src, 0);
    return true;
  }
  case MCA_F2I_OPT: {
    cl_val ge = cl_fcmp(f, CL_FGE, x, cl_f64const(f, -9223372036854775808.0));
    cl_val lt = cl_fcmp(f, CL_FLT, x, cl_f64const(f, 9223372036854775808.0));
    clx_set(cx, inst->res, 0, cl_band(f, ge, lt));
    clx_set(cx, inst->res, 1, cl_cast(f, CL_FCVT_TO_SINT_SAT, CL_I64, x));
    return true;
  }
  case MCA_I2F:
  case MCA_U2F: {
    const cl_castop conv = inst->imm.a == MCA_U2F ? CL_FCVT_FROM_UINT : CL_FCVT_FROM_SINT;
    if (clx_value_leaves(cx, inst->res).ptr[0] == MIR_LEAF_F32) {
      cl_val s = inst->imm.a == MCA_U2F ? unsigned_to_float32(cx, x) : cl_cast(f, conv, CL_F32, x);
      clx_set(cx, inst->res, 0, cl_cast(f, CL_FPROMOTE, CL_F64, s));
    } else {
      clx_set(cx, inst->res, 0, cl_cast(f, conv, CL_F64, x));
    }
    return true;
  }
  case MCA_FBITS:
    clx_set(cx, inst->res, 0,
            inst->imm.i == 32 ? cl_cast(f, CL_UEXTEND, CL_I64, cl_cast(f, CL_BITCAST, CL_I32, cl_cast(f, CL_FDEMOTE, CL_F32, x)))
                              : cl_cast(f, CL_BITCAST, CL_I64, x));
    return true;
  case MCA_BITSF:
    clx_set(cx, inst->res, 0,
            inst->imm.i == 32 ? cl_cast(f, CL_FPROMOTE, CL_F64, cl_cast(f, CL_BITCAST, CL_F32, cl_cast(f, CL_IREDUCE, CL_I32, x)))
                              : cl_cast(f, CL_BITCAST, CL_F64, x));
    return true;
  default: return false;
  }
}

bool clx_scalar_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  typedef struct { MirOp op; cl_binop cl; bool is_float; } Binary;
  static const Binary BINARIES[] = {
      {MOP_IAdd, CL_IADD, false}, {MOP_ISub, CL_ISUB, false}, {MOP_IMul, CL_IMUL, false},
      {MOP_And, CL_BAND, false},  {MOP_Or, CL_BOR, false},    {MOP_Xor, CL_BXOR, false},
      {MOP_SDiv, CL_SDIV, false}, {MOP_SRem, CL_SREM, false},
      {MOP_UMulHi, CL_UMULHI, false},
  };
  static const cl_binop FBIN_OPS[MFB_COUNT] = {CL_FADD, CL_FSUB, CL_FMUL, CL_FDIV}; /* by MirFBin */
  static const cl_binop SHIFT_OPS[MSH_COUNT] = {CL_ISHL, CL_SSHR, CL_USHR, CL_ROTL, CL_ROTR}; /* by MirShift */
  const Binary kinded = {(MirOp)inst->op, inst->op == MOP_FBin ? FBIN_OPS[inst->imm.a] : inst->op == MOP_Shift ? SHIFT_OPS[inst->imm.a] : CL_FADD,
                         inst->op == MOP_FBin};
  const Binary *bin = inst->op == MOP_FBin || inst->op == MOP_Shift ? &kinded : NULL;
  for (size_t i = 0; bin == NULL && i < MS_COUNT_OF(BINARIES); i++) if (BINARIES[i].op == (MirOp)inst->op) bin = &BINARIES[i];
  if (bin != NULL) {
    cl_val v = cl_binary(cx->fb, bin->cl, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1));
    if (bin->is_float && is_float32(cx, inst->res)) v = round_to_float32(cx, v);
    clx_set(cx, inst->res, 0, v);
    return true;
  }
  cl_fn *f = cx->fb;
  cl_val x = inst->nargs > 0 ? clx_arg(cx, inst, 0) : (cl_val){0};
  switch ((MirOp)inst->op) {
  case MOP_Not: clx_set(cx, inst->res, 0, cl_bxor(f, x, cl_iconst(f, clx_value_reg_type(cx, inst->res), 1))); return true;
  case MOP_BitCount:
    clx_set(cx, inst->res, 0, inst->imm.a == MBC_CLZ ? cl_clz(f, x) : inst->imm.a == MBC_CTZ ? cl_ctz(f, x) : cl_popcnt(f, x));
    return true;
  case MOP_Cast: return clx_cast(cx, inst);
  case MOP_FUn: {
    static const cl_unop UNARIES[MFU_COUNT] = {0, CL_SQRT, CL_FABS, CL_FLOOR, CL_CEIL, CL_TRUNC}; /* by MirFUn; NEG has its own call */
    if (inst->imm.a == MFU_NEG) { clx_set(cx, inst->res, 0, cl_fneg(f, x)); return true; }
    cl_val v = cl_unary(f, UNARIES[inst->imm.a], x);
    clx_set(cx, inst->res, 0, inst->imm.a == MFU_SQRT && is_float32(cx, inst->res) ? round_to_float32(cx, v) : v);
    return true;
  }
  case MOP_Select: clx_set(cx, inst->res, 0, cl_select(f, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1), clx_arg(cx, inst, 2))); return true;
  case MOP_Const:
    if (inst->imm.tag == MI_BOOL) {
      clx_set(cx, inst->res, 0, cl_iconst(f, CL_I8, inst->imm.a != 0 ? 1 : 0));
    } else if (inst->imm.tag == MI_FLOAT) {
      double val;
      const int64_t bits = inst->imm.i;
      __builtin_memcpy(&val, &bits, sizeof val);
      clx_set(cx, inst->res, 0, cl_f64const(f, val));
    } else if (inst->imm.tag == MI_INT) {
      clx_set(cx, inst->res, 0, cl_iconst(f, clx_value_reg_type(cx, inst->res), inst->imm.i));
    }
    return true;
  case MOP_ICmp:
  case MOP_FCmp: {
    static const cl_icmp_cc IC[] = {CL_EQ, CL_NE, CL_SLT, CL_SLE, CL_SGT, CL_SGE, CL_ULT, CL_ULE, CL_UGT, CL_UGE};
    static const cl_fcmp_cc FC[] = {CL_FEQ, CL_FNE, CL_FLT, CL_FLE, CL_FGT, CL_FGE};
    clx_set(cx, inst->res, 0, inst->op == MOP_FCmp ? cl_fcmp(f, FC[inst->imm.a], x, clx_arg(cx, inst, 1))
                                                   : cl_icmp(f, IC[inst->imm.a], x, clx_arg(cx, inst, 1)));
    return true;
  }
  case MOP_Conv: {
    MsSpan out = clx_value_leaves(cx, inst->res);
    if (out.len == 1 && out.ptr[0] == MIR_LEAF_F32 && clx_value_leaves(cx, inst->args[0]).ptr[0] == MIR_LEAF_F64) {
      clx_set(cx, inst->res, 0, round_to_float32(cx, x));
    } else {
      clx_copy_run(cx, inst->res, 0, inst->args[0], 0, (uint32_t)out.len);
    }
    return true;
  }
  case MOP_Undef: clx_zero_run(cx, inst->res, 0, (uint32_t)clx_value_leaves(cx, inst->res).len); return true;
  default: *handled = false; return true;
  }
}

bool clx_string_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  cl_fn *f = cx->fb;
  switch ((MirOp)inst->op) {
  case MOP_StrBytes: {
    MirValue text = inst->args[0];
    cl_val w1 = clx_get(cx, text, 1);
    cl_val is_inline = cl_icmp(f, CL_EQ, cl_ushr(f, w1, clx_const(cx, MS_STRING_TAG_SHIFT)), clx_const(cx, MS_STRING_TAG_INLINE));
    cl_val ilen = cl_band(f, cl_ushr(f, w1, clx_const(cx, MS_STRING_INLINE_SHIFT)), clx_const(cx, MS_STRING_INLINE_MAX));
    cl_val llen = cl_band(f, w1, clx_const(cx, (int64_t)MS_STRING_LENGTH_MASK));
    clx_set(cx, inst->res, 0, cl_select(f, is_inline, ilen, llen));
    return true;
  }
  case MOP_StrData: {
    MirValue text = inst->args[0];
    cl_val cell = cl_stack_addr(f, cl_stack_slot(f, 16, 3), 0), w1 = clx_get(cx, text, 1);
    cl_store(f, CL_NOTRAP, clx_get(cx, text, 0), cell, 0);
    cl_store(f, CL_NOTRAP, w1, cell, 8);
    cl_val is_inline = cl_icmp(f, CL_EQ, cl_ushr(f, w1, clx_const(cx, MS_STRING_TAG_SHIFT)), clx_const(cx, MS_STRING_TAG_INLINE));
    clx_set(cx, inst->res, 0, cl_select(f, is_inline, cell, clx_get(cx, text, 0)));
    return true;
  }
  case MOP_MemCopy: cl_copy_dyn(f, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1), clx_arg(cx, inst, 2)); return true;
  case MOP_Lit:
  case MOP_ConstView: {
    if (mir_lit_str(inst)) { *handled = false; return true; }
    const uint32_t id = (uint32_t)inst->imm.i;
    const bool is_bytes = mir_lit_bytes(inst);
    const uint32_t count = is_bytes ? (uint32_t)cx->module->blobs.ptr[id].len : cx->module->list_consts.ptr[id].count;
    if (count == 0) {
      for (uint32_t l = 0; l < 3; l++) clx_set(cx, inst->res, l, clx_const(cx, 0));
      return true;
    }
    const uint32_t sym = is_bytes ? cx->mod->data->blobs.ptr[id] : cx->mod->data->list_consts.ptr[id];
    if (sym == MIR_NONE) { cx->why = "constant data without a symbol"; return false; }
    const cl_val image = cl_data_addr(f, cx->mod->syms[sym]);
    if (!is_bytes && mir_ty_is_map_or_set(cx->module, mir_value_ty(cx->func, inst->res))) { /* a map: the words of its image */
      for (uint32_t word = 0; word < MIR_MAP_WORDS; word++) clx_set(cx, inst->res, word, cl_load(f, CL_I64, CL_NOTRAP, image, (int32_t)(word * 8)));
      return true;
    }
    clx_set(cx, inst->res, 0, image);
    clx_set(cx, inst->res, 1, clx_const(cx, count));
    clx_set(cx, inst->res, 2, clx_const(cx, 0));
    return true;
  }
  default: *handled = false; return true;
  }
}
