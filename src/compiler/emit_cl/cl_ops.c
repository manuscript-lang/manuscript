/* Owns Cranelift leaf memory ops, checked/faulting ops, raw pointer ops, stack check, scalar ops, and string/bytes. */
#include "compiler/emit_cl/cl_cx.h"
#include "abi/layout.h"
#include "base/alloc.h"
#include "base/fatal.h"
#include "compiler/mir/mir_c_abi.h"

/* ---- leaf memory and slot operations ---- */

static cl_val clx_load_at(ClCx *cx, MirLeaf leaf, cl_val base, int32_t offset) {
  cl_fn *f = cx->fb;
  switch (leaf) {
  case MIR_LEAF_I64: case MIR_LEAF_PTR: return cl_load(f, CL_I64, CL_NOTRAP, base, offset);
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
  case MIR_LEAF_I64: case MIR_LEAF_PTR: case MIR_LEAF_F64: case MIR_LEAF_I8: cl_store(f, CL_NOTRAP, v, base, offset); return;
  case MIR_LEAF_N8: case MIR_LEAF_U8: cl_store_trunc(f, 8, CL_NOTRAP, v, base, offset); return;
  case MIR_LEAF_N16: case MIR_LEAF_U16: cl_store_trunc(f, 16, CL_NOTRAP, v, base, offset); return;
  case MIR_LEAF_N32: case MIR_LEAF_U32: cl_store_trunc(f, 32, CL_NOTRAP, v, base, offset); return;
  default: cl_store(f, CL_NOTRAP, cl_cast(f, CL_FDEMOTE, CL_F32, v), base, offset); return;
  }
}

cl_val clx_get(ClCx *cx, MirValue value, uint32_t leaf) {
  if (cx->cells != NULL && cx->cells[value].wide) return clx_load_at(cx, clx_value_leaves(cx, value).ptr[leaf], clx_cell(cx, value), (int32_t)cx->cells[value].offsets[leaf]);
  return cx->regs[cx->first[value] + leaf];
}
void clx_set(ClCx *cx, MirValue value, uint32_t leaf, cl_val reg) {
  if (cx->cells != NULL && cx->cells[value].wide) { clx_store_at(cx, clx_value_leaves(cx, value).ptr[leaf], reg, clx_cell(cx, value), (int32_t)cx->cells[value].offsets[leaf]); return; }
  cx->regs[cx->first[value] + leaf] = reg;
}
void clx_load_leaf(ClCx *cx, MirLeaf leaf, MirValue dst, uint32_t index, cl_val base, int32_t offset) { clx_set(cx, dst, index, clx_load_at(cx, leaf, base, offset)); }
void clx_store_leaf(ClCx *cx, MirLeaf leaf, MirValue src, uint32_t index, cl_val base, int32_t offset) { clx_store_at(cx, leaf, clx_get(cx, src, index), base, offset); }

void clx_leaves_at(ClCx *cx, MirValue value, cl_val base, bool load) {
  MsSpan leaves = clx_value_leaves(cx, value);
  if (clx_is_wide(cx, value)) { clx_copy_cell_bytes(cx, value, base, load); return; }
  size_t bytes = 0; if (!ms_size_mul(leaves.len + 1, sizeof(uint32_t), &bytes)) ms_fatal(MS_FATAL_OVERFLOW, "leaf count");
  uint32_t *offsets = ms_alloc_zeroed(bytes); (void)mir_type_layout(cx->layouts, clx_value_type(cx, value), offsets);
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
    if (load) clx_load_leaf(cx, leaves.ptr[leaf], value, leaf, base, (int32_t)offsets[leaf]);
    else clx_store_leaf(cx, leaves.ptr[leaf], value, leaf, base, (int32_t)offsets[leaf]);
  }
  ms_free(offsets);
}

void clx_zero_leaf(ClCx *cx, MirValue dst, uint32_t index, MirLeaf leaf) {
  cl_fn *f = cx->fb; cl_type t = clx_reg_type(leaf);
  clx_set(cx, dst, index, t == CL_F64 ? cl_f64const(f, 0.0) : (t == CL_I8 ? cl_iconst(f, CL_I8, 0) : cl_i64const(f, 0)));
}

void clx_copy_leaf(ClCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from) {
  cl_fn *f = cx->fb; const cl_type want = clx_reg_type(clx_value_leaves(cx, dst).ptr[to]), have = clx_reg_type(clx_value_leaves(cx, src).ptr[from]);
  cl_val v = clx_get(cx, src, from);
  if (want != have) v = want == CL_I8 ? cl_icmp(f, CL_NE, v, cl_i64const(f, 0)) : have == CL_I8 ? cl_cast(f, CL_UEXTEND, CL_I64, v) : cl_cast(f, CL_BITCAST, want, v);
  clx_set(cx, dst, to, v);
}

bool clx_memory_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_Slot:
    if (inst->imm.tag == MI_INT) clx_set(cx, inst->res, 0, cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, (uint32_t)inst->imm.i, 4), 0));
    else { uint32_t b = mir_slot_bytes(cx->layouts, inst->imm.a); cl_val a = cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, b, 3), 0); cl_fill(cx->fb, a, 0, b); clx_set(cx, inst->res, 0, a); }
    return true;
  case MOP_Load: case MOP_Take: clx_leaves_at(cx, inst->res, clx_arg(cx, inst, 0), true); return true;
  case MOP_Store: case MOP_Put: clx_leaves_at(cx, inst->args[1], clx_arg(cx, inst, 0), false); return true;
  case MOP_PtrField: {
    if (cx->module->type_defs.ptr[inst->imm.a].indirect) { cx->why = "record behind a pointer"; return false; }
    const uint32_t off = inst->imm.c == 0 ? mir_field_offset(cx->layouts, inst->imm.a, inst->imm.b) : mir_nested_field_offset(cx->layouts, inst->imm.a, inst->imm.b, inst->imm.c - 1);
    clx_set(cx, inst->res, 0, cl_iadd(cx->fb, clx_arg(cx, inst, 0), clx_const(cx, off))); return true;
  }
  case MOP_PtrOf: {
    const MirValue value = inst->args[0];
    if (clx_is_wide(cx, value)) { clx_set(cx, inst->res, 0, clx_cell(cx, value)); return true; }
    const uint32_t bytes = mir_type_mem(cx->layouts, clx_value_type(cx, value)).size;
    const cl_val addr = cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, bytes == 0 ? 8 : bytes, 3), 0);
    clx_leaves_at(cx, value, addr, false); clx_set(cx, inst->res, 0, addr); return true;
  }
  case MOP_PtrAlt: {
    uint32_t offset = 0; bool boxed = false;
    if (!mir_alt_field_place(cx->layouts, inst->imm.a, inst->imm.b, inst->imm.c, &offset, &boxed)) { cx->why = "a case field with no address"; return false; }
    cl_val base = clx_arg(cx, inst, 0); if (boxed) base = cl_load(cx->fb, CL_I64, CL_NOTRAP, base, 0);
    clx_set(cx, inst->res, 0, cl_iadd(cx->fb, base, clx_const(cx, offset))); return true;
  }
  default: *handled = false; return true;
  }
}

/* ---- checked, pointer, and stack operations ---- */

void clx_fault_if(ClCx *cx, cl_val condition, ClPost post, const cl_val *args, uint32_t nargs) {
  cl_fn *f = cx->fb; uint32_t exit = 0; const bool leaves = mir_fault_exit(cx->module, cx->func, cx->cur_block, cx->cur_index, &exit);
  const cl_block fault = cl_block_new(f), next = cl_block_new(f);
  cl_cold(f, fault); cl_br(f, condition, fault, next); cl_enter(f, fault);
  cl_call(f, clx_post_func(cx->mod, post), args, nargs, NULL);
  if (leaves) cl_jump0(f, cx->blocks[exit]); else { cl_call(f, clx_post_func(cx->mod, CLX_POST_FAULT_POSTED), NULL, 0, NULL); cl_trap(f, 1); }
  cl_enter(f, next); cx->cur = next;
}

bool clx_checked_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  static const struct { MirOp op; cl_ovfop cl; ClPost fault; } OVERFLOWS[] = {
      {MOP_IAddChk, CL_SADD_OVF, CLX_POST_INT_OVERFLOW}, {MOP_ISubChk, CL_SSUB_OVF, CLX_POST_INT_OVERFLOW}, {MOP_IMulChk, CL_SMUL_OVF, CLX_POST_INT_OVERFLOW},
      {MOP_UAddChk, CL_UADD_OVF, CLX_POST_INT_RANGE},    {MOP_USubChk, CL_USUB_OVF, CLX_POST_INT_RANGE},    {MOP_UMulChk, CL_UMUL_OVF, CLX_POST_INT_RANGE},
  };
  cl_fn *f = cx->fb;
  for (size_t i = 0; i < MS_COUNT_OF(OVERFLOWS); i++) {
    if (OVERFLOWS[i].op != mir_key(inst)) continue;
    cl_ovf_result r = cl_ovf(f, OVERFLOWS[i].cl, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1)); clx_set(cx, inst->res, 0, r.result);
    int64_t lo = 0, hi = 0;
    clx_fault_if(cx, r.flag, mir_sized_result_range(cx->module, cx->func, inst, &lo, &hi) ? CLX_POST_INT_RANGE : OVERFLOWS[i].fault, NULL, 0);
    return true;
  }
  const int64_t w = inst->imm.tag == MI_INT ? inst->imm.i : 8; const uint32_t bits = w == 1 || w == 2 || w == 4 ? (uint32_t)w * 8 : 64;
  switch (mir_key(inst)) {
  case MOP_UDivChk: case MOP_URemChk: {
    const bool is_div = mir_key(inst) == MOP_UDivChk; cl_val zero = cl_icmp(f, CL_EQ, clx_arg(cx, inst, 1), clx_const(cx, 0));
    cl_val div = cl_select(f, zero, clx_const(cx, 1), clx_arg(cx, inst, 1));
    clx_set(cx, inst->res, 0, is_div ? cl_udiv(f, clx_arg(cx, inst, 0), div) : cl_urem(f, clx_arg(cx, inst, 0), div));
    clx_fault_if(cx, zero, is_div ? CLX_POST_DIV_ZERO : CLX_POST_REM_ZERO, NULL, 0); return true;
  }
  case MOP_FaultSite: clx_set(cx, inst->res, 0, cl_iconst(f, CL_I8, 0)); return true;
  case MOP_StackNear: {
    cl_val sp = cl_sp(f), region = cl_band(f, sp, clx_const(cx, -(int64_t)MS_STACK_REGION));
    cl_val cell = cl_iadd(f, region, clx_const(cx, (int64_t)(MS_STACK_REGION - MS_STACK_CELL_LIMIT)));
    clx_set(cx, inst->res, 0, cl_icmp(f, CL_ULT, sp, cl_iadd(f, cl_load(f, CL_I64, CL_NOTRAP, cell, 0), clx_const(cx, inst->imm.i)))); return true;
  }
  case MOP_Free: if (inst->imm.tag != MI_NONE) { *handled = false; return true; } cl_call(f, clx_runtime_func(cx->mod, "msrt_free", 1, false), (cl_val[]){clx_arg(cx, inst, 0)}, 1, NULL); return true;
  case MOP_PtrAdd: clx_set(cx, inst->res, 0, cl_iadd(f, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1))); return true;
  case MOP_PtrLoadU: clx_set(cx, inst->res, 0, bits == 64 ? cl_load(f, CL_I64, CL_NOTRAP, clx_arg(cx, inst, 0), 0) : cl_load_ext(f, bits, 0, CL_I64, CL_NOTRAP, clx_arg(cx, inst, 0), 0)); return true;
  case MOP_PtrStoreU: if (bits == 64) cl_store(f, CL_NOTRAP, clx_arg(cx, inst, 1), clx_arg(cx, inst, 0), 0); else cl_store_trunc(f, bits, CL_NOTRAP, clx_arg(cx, inst, 1), clx_arg(cx, inst, 0), 0); return true;
  default: *handled = false; return true;
  }
}

/* ---- scalar and string operations ---- */

static cl_val round_to_float32(ClCx *cx, cl_val v) { return cl_cast(cx->fb, CL_FPROMOTE, CL_F64, cl_cast(cx->fb, CL_FDEMOTE, CL_F32, v)); }

static cl_val unsigned_to_float32(ClCx *cx, cl_val v) {
  cl_fn *f = cx->fb; cl_val top = cl_icmp(f, CL_SLT, v, clx_const(cx, 0));
  cl_val single = cl_cast(f, CL_FCVT_FROM_SINT, CL_F32, cl_select(f, top, cl_bor(f, cl_ushr(f, v, clx_const(cx, 1)), cl_band(f, v, clx_const(cx, 1))), v));
  return cl_select(f, top, cl_fadd(f, single, single), single);
}

static bool clx_cast(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb; cl_val x = clx_arg(cx, inst, 0);
  switch ((MirCast)inst->imm.a) {
  case MCA_B2I: clx_set(cx, inst->res, 0, cl_cast(f, CL_UEXTEND, CL_I64, x)); return true;
  case MCA_NARROW_OPT: {
    int64_t lo = 0, hi = 0; const MirValue src = inst->args[0];
    mir_narrow_range(cx->module, clx_value_type(cx, src), mir_ty_data(cx->module, clx_value_type(cx, inst->res))->elem, &lo, &hi);
    clx_set(cx, inst->res, 0, cl_band(f, cl_icmp(f, CL_SGE, x, clx_const(cx, lo)), cl_icmp(f, CL_SLE, x, clx_const(cx, hi))));
    clx_copy_leaf(cx, inst->res, 1, src, 0); return true;
  }
  case MCA_F2I_OPT:
    clx_set(cx, inst->res, 0, cl_band(f, cl_fcmp(f, CL_FGE, x, cl_f64const(f, -9223372036854775808.0)), cl_fcmp(f, CL_FLT, x, cl_f64const(f, 9223372036854775808.0))));
    clx_set(cx, inst->res, 1, cl_cast(f, CL_FCVT_TO_SINT_SAT, CL_I64, x)); return true;
  case MCA_I2F: case MCA_U2F: {
    const cl_castop conv = inst->imm.a == MCA_U2F ? CL_FCVT_FROM_UINT : CL_FCVT_FROM_SINT;
    if (clx_value_leaves(cx, inst->res).ptr[0] == MIR_LEAF_F32) clx_set(cx, inst->res, 0, cl_cast(f, CL_FPROMOTE, CL_F64, inst->imm.a == MCA_U2F ? unsigned_to_float32(cx, x) : cl_cast(f, conv, CL_F32, x)));
    else clx_set(cx, inst->res, 0, cl_cast(f, conv, CL_F64, x));
    return true;
  }
  case MCA_FBITS: clx_set(cx, inst->res, 0, inst->imm.i == 32 ? cl_cast(f, CL_UEXTEND, CL_I64, cl_cast(f, CL_BITCAST, CL_I32, cl_cast(f, CL_FDEMOTE, CL_F32, x))) : cl_cast(f, CL_BITCAST, CL_I64, x)); return true;
  case MCA_BITSF: clx_set(cx, inst->res, 0, inst->imm.i == 32 ? cl_cast(f, CL_FPROMOTE, CL_F64, cl_cast(f, CL_BITCAST, CL_F32, cl_cast(f, CL_IREDUCE, CL_I32, x))) : cl_cast(f, CL_BITCAST, CL_F64, x)); return true;
  default: return false;
  }
}

bool clx_scalar_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  static const cl_binop IBIN_OPS[MIB_COUNT] = {CL_IADD, CL_ISUB, CL_IMUL, CL_BAND, CL_BOR, CL_BXOR, CL_UMULHI, CL_SDIV, CL_SREM};
  static const cl_binop FBIN_OPS[MFB_COUNT] = {CL_FADD, CL_FSUB, CL_FMUL, CL_FDIV};
  static const cl_binop SHIFT_OPS[MSH_COUNT] = {CL_ISHL, CL_SSHR, CL_USHR, CL_ROTL, CL_ROTR};
  if (inst->op == MOP_IBin || inst->op == MOP_FBin || inst->op == MOP_Shift) {
    const cl_binop op = inst->op == MOP_IBin ? IBIN_OPS[inst->imm.a] : inst->op == MOP_FBin ? FBIN_OPS[inst->imm.a] : SHIFT_OPS[inst->imm.a];
    cl_val v = cl_binary(cx->fb, op, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1));
    if (inst->op == MOP_FBin && mir_is_float32(cx->layouts, clx_value_type(cx, inst->res))) v = round_to_float32(cx, v);
    clx_set(cx, inst->res, 0, v); return true;
  }
  cl_fn *f = cx->fb; cl_val x = inst->nargs > 0 ? clx_arg(cx, inst, 0) : (cl_val){0};
  switch ((MirOp)inst->op) {
  case MOP_Not: clx_set(cx, inst->res, 0, cl_bxor(f, x, cl_iconst(f, clx_value_reg_type(cx, inst->res), 1))); return true;
  case MOP_BitCount: clx_set(cx, inst->res, 0, inst->imm.a == MBC_CLZ ? cl_clz(f, x) : inst->imm.a == MBC_CTZ ? cl_ctz(f, x) : cl_popcnt(f, x)); return true;
  case MOP_Cast: return clx_cast(cx, inst);
  case MOP_FUn: {
    static const cl_unop UNARIES[MFU_COUNT] = {0, CL_SQRT, CL_FABS, CL_FLOOR, CL_CEIL, CL_TRUNC};
    if (inst->imm.a == MFU_NEG) { clx_set(cx, inst->res, 0, cl_fneg(f, x)); return true; }
    cl_val v = cl_unary(f, UNARIES[inst->imm.a], x);
    clx_set(cx, inst->res, 0, inst->imm.a == MFU_SQRT && mir_is_float32(cx->layouts, clx_value_type(cx, inst->res)) ? round_to_float32(cx, v) : v); return true;
  }
  case MOP_Select: clx_set(cx, inst->res, 0, cl_select(f, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1), clx_arg(cx, inst, 2))); return true;
  case MOP_Const:
    if (inst->imm.tag == MI_BOOL) clx_set(cx, inst->res, 0, cl_iconst(f, CL_I8, inst->imm.a != 0 ? 1 : 0));
    else if (inst->imm.tag == MI_FLOAT) { double val; const int64_t bits = inst->imm.i; __builtin_memcpy(&val, &bits, sizeof val); clx_set(cx, inst->res, 0, cl_f64const(f, val)); }
    else if (inst->imm.tag == MI_INT) clx_set(cx, inst->res, 0, cl_iconst(f, clx_value_reg_type(cx, inst->res), inst->imm.i));
    return true;
  case MOP_ICmp: case MOP_FCmp: {
    static const cl_icmp_cc IC[] = {CL_EQ, CL_NE, CL_SLT, CL_SLE, CL_SGT, CL_SGE, CL_ULT, CL_ULE, CL_UGT, CL_UGE};
    static const cl_fcmp_cc FC[] = {CL_FEQ, CL_FNE, CL_FLT, CL_FLE, CL_FGT, CL_FGE};
    clx_set(cx, inst->res, 0, inst->op == MOP_FCmp ? cl_fcmp(f, FC[inst->imm.a], x, clx_arg(cx, inst, 1)) : cl_icmp(f, IC[inst->imm.a], x, clx_arg(cx, inst, 1))); return true;
  }
  case MOP_Conv: {
    MsSpan out = clx_value_leaves(cx, inst->res);
    if (out.len == 1 && out.ptr[0] == MIR_LEAF_F32 && clx_value_leaves(cx, inst->args[0]).ptr[0] == MIR_LEAF_F64) clx_set(cx, inst->res, 0, round_to_float32(cx, x));
    else clx_copy_run(cx, inst->res, 0, inst->args[0], 0, (uint32_t)out.len);
    return true;
  }
  case MOP_Undef: clx_zero_run(cx, inst->res, 0, (uint32_t)clx_value_leaves(cx, inst->res).len); return true;
  default: *handled = false; return true;
  }
}

bool clx_string_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true; cl_fn *f = cx->fb;
  switch ((MirOp)inst->op) {
  case MOP_StrBytes: {
    cl_val w1 = clx_get(cx, inst->args[0], 1);
    cl_val is_inline = cl_icmp(f, CL_EQ, cl_ushr(f, w1, clx_const(cx, MS_STRING_TAG_SHIFT)), clx_const(cx, MS_STRING_TAG_INLINE));
    clx_set(cx, inst->res, 0, cl_select(f, is_inline, cl_band(f, cl_ushr(f, w1, clx_const(cx, MS_STRING_INLINE_SHIFT)), clx_const(cx, MS_STRING_INLINE_MAX)), cl_band(f, w1, clx_const(cx, (int64_t)MS_STRING_LENGTH_MASK))));
    return true;
  }
  case MOP_StrData: {
    MirValue text = inst->args[0]; cl_val cell = cl_stack_addr(f, cl_stack_slot(f, 16, 3), 0), w1 = clx_get(cx, text, 1);
    cl_store(f, CL_NOTRAP, clx_get(cx, text, 0), cell, 0); cl_store(f, CL_NOTRAP, w1, cell, 8);
    clx_set(cx, inst->res, 0, cl_select(f, cl_icmp(f, CL_EQ, cl_ushr(f, w1, clx_const(cx, MS_STRING_TAG_SHIFT)), clx_const(cx, MS_STRING_TAG_INLINE)), cell, clx_get(cx, text, 0)));
    return true;
  }
  case MOP_MemCopy: cl_copy_dyn(f, clx_arg(cx, inst, 0), clx_arg(cx, inst, 1), clx_arg(cx, inst, 2)); return true;
  case MOP_Lit: case MOP_ConstView: {
    if (mir_lit_str(inst)) { *handled = false; return true; }
    const uint32_t id = (uint32_t)inst->imm.i; const bool is_bytes = mir_lit_bytes(inst);
    const uint32_t count = is_bytes ? (uint32_t)cx->module->blobs.ptr[id].len : cx->module->list_consts.ptr[id].count;
    const bool is_map = !is_bytes && mir_ty_is_map_or_set(cx->module, mir_value_ty(cx->func, inst->res));
    if (count == 0) { for (uint32_t l = 0; l < (is_map ? MIR_MAP_WORDS : 3u); l++) clx_set(cx, inst->res, l, clx_const(cx, 0)); return true; }
    const uint32_t sym = is_bytes ? cx->mod->data->blobs.ptr[id] : cx->mod->data->list_consts.ptr[id];
    if (sym == MIR_NONE) { cx->why = "constant data without a symbol"; return false; }
    const cl_val image = cl_data_addr(f, cx->mod->syms[sym]);
    if (!is_bytes && mir_ty_is_map_or_set(cx->module, mir_value_ty(cx->func, inst->res))) {
      for (uint32_t word = 0; word < MIR_MAP_WORDS; word++) clx_set(cx, inst->res, word, cl_load(f, CL_I64, CL_NOTRAP, image, (int32_t)(word * 8)));
      return true;
    }
    clx_set(cx, inst->res, 0, image); clx_set(cx, inst->res, 1, clx_const(cx, count)); clx_set(cx, inst->res, 2, clx_const(cx, 0)); return true;
  }
  default: *handled = false; return true;
  }
}

/* ---- SIMD vector operations ---- */

static MirTyKind lane_kind(const ClCx *cx, MirValue vec) { return (MirTyKind)mir_ty_data(cx->module, mir_ty_data(cx->module, clx_value_type(cx, vec))->elem)->kind; }
static bool lane_is_float(MirTyKind k) { return k == MK_FLOAT32 || k == MK_FLOAT; }
static bool lane_is_unsigned(MirTyKind k) { return k == MK_UINT8 || k == MK_UINT16 || k == MK_UINT32 || k == MK_UINT64; }

static cl_val wrap_lane(ClCx *cx, MirTyKind kind, cl_val v) {
  if (kind != MK_INT8 && kind != MK_UINT8 && kind != MK_INT16 && kind != MK_UINT16 && kind != MK_INT32 && kind != MK_UINT32) return v;
  const cl_type width = kind == MK_INT8 || kind == MK_UINT8 ? CL_I8 : kind == MK_INT16 || kind == MK_UINT16 ? CL_I16 : CL_I32;
  return cl_cast(cx->fb, lane_is_unsigned(kind) ? CL_UEXTEND : CL_SEXTEND, CL_I64, cl_cast(cx->fb, CL_IREDUCE, width, v));
}

static cl_val lane_bin(ClCx *cx, MirVBin kind, MirTyKind lane, cl_val a, cl_val b) {
  cl_fn *f = cx->fb; const bool fp = lane_is_float(lane);
  switch (kind) {
  case MVB_ADD: return fp ? (lane == MK_FLOAT32 ? round_to_float32(cx, cl_fadd(f, a, b)) : cl_fadd(f, a, b)) : wrap_lane(cx, lane, cl_iadd(f, a, b));
  case MVB_SUB: return fp ? (lane == MK_FLOAT32 ? round_to_float32(cx, cl_fsub(f, a, b)) : cl_fsub(f, a, b)) : wrap_lane(cx, lane, cl_isub(f, a, b));
  case MVB_MUL: return fp ? (lane == MK_FLOAT32 ? round_to_float32(cx, cl_fmul(f, a, b)) : cl_fmul(f, a, b)) : wrap_lane(cx, lane, cl_imul(f, a, b));
  case MVB_DIV: return lane == MK_FLOAT32 ? round_to_float32(cx, cl_fdiv(f, a, b)) : cl_fdiv(f, a, b);
  case MVB_AND: return cl_band(f, a, b);
  case MVB_OR: return cl_bor(f, a, b);
  case MVB_XOR: return cl_bxor(f, a, b);
  case MVB_SHL: return wrap_lane(cx, lane, cl_ishl(f, a, b));
  case MVB_LSHR: return cl_ushr(f, a, b);
  case MVB_ASHR: return cl_sshr(f, a, b);
  case MVB_SMIN: return cl_select(f, cl_icmp(f, CL_SLT, a, b), a, b);
  case MVB_SMAX: return cl_select(f, cl_icmp(f, CL_SGT, a, b), a, b);
  case MVB_UMIN: return cl_select(f, cl_icmp(f, CL_ULT, a, b), a, b);
  case MVB_UMAX: return cl_select(f, cl_icmp(f, CL_UGT, a, b), a, b);
  case MVB_FMIN: return cl_select(f, cl_fcmp(f, CL_FLT, a, b), a, b);
  case MVB_FMAX: return cl_select(f, cl_fcmp(f, CL_FGT, a, b), a, b);
  case MVB_COUNT: break;
  }
  return a;
}

bool clx_vector_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true; cl_fn *f = cx->fb;
  switch ((MirOp)inst->op) {
  case MOP_VecSplat: for (uint32_t i = 0, n = (uint32_t)clx_value_leaves(cx, inst->res).len; i < n; i++) clx_set(cx, inst->res, i, clx_arg(cx, inst, 0)); return true;
  case MOP_VecBin: {
    const MirTyKind lane = lane_kind(cx, inst->res);
    for (uint32_t i = 0, n = (uint32_t)clx_value_leaves(cx, inst->res).len; i < n; i++)
      clx_set(cx, inst->res, i, lane_bin(cx, (MirVBin)inst->imm.a, lane, clx_get(cx, inst->args[0], i), clx_get(cx, inst->args[1], i)));
    return true;
  }
  case MOP_VecCmp: {
    static const cl_icmp_cc IC[] = {CL_EQ, CL_NE, CL_SLT, CL_SLE, CL_SGT, CL_SGE, CL_ULT, CL_ULE, CL_UGT, CL_UGE};
    static const cl_fcmp_cc FC[] = {CL_FEQ, CL_FNE, CL_FLT, CL_FLE, CL_FGT, CL_FGE};
    const bool fp = lane_is_float(lane_kind(cx, inst->args[0]));
    for (uint32_t i = 0, n = (uint32_t)clx_value_leaves(cx, inst->res).len; i < n; i++)
      clx_set(cx, inst->res, i, fp ? cl_fcmp(f, FC[inst->imm.a], clx_get(cx, inst->args[0], i), clx_get(cx, inst->args[1], i))
                                   : cl_icmp(f, IC[inst->imm.a], clx_get(cx, inst->args[0], i), clx_get(cx, inst->args[1], i)));
    return true;
  }
  case MOP_VecSelect:
    for (uint32_t i = 0, n = (uint32_t)clx_value_leaves(cx, inst->res).len; i < n; i++)
      clx_set(cx, inst->res, i, cl_select(f, clx_get(cx, inst->args[0], i), clx_get(cx, inst->args[1], i), clx_get(cx, inst->args[2], i)));
    return true;
  case MOP_VecLoad: case MOP_VecStore: {
    const bool load = inst->op == MOP_VecLoad; const MirValue vec = load ? inst->res : inst->args[1];
    const MsSpan leaves = clx_value_leaves(cx, vec); const cl_val base = clx_arg(cx, inst, 0);
    for (uint32_t i = 0; i < leaves.len; i++) {
      const int32_t at = (int32_t)(i * mir_leaf_size(leaves.ptr[i]));
      if (load) clx_load_leaf(cx, leaves.ptr[i], vec, i, base, at); else clx_store_leaf(cx, leaves.ptr[i], vec, i, base, at);
    }
    return true;
  }
  case MOP_VecLane: {
    const uint32_t lanes = (uint32_t)clx_value_leaves(cx, inst->args[0]).len; cl_val chosen = clx_get(cx, inst->args[0], 0), idx = clx_arg(cx, inst, 1);
    for (uint32_t i = 1; i < lanes; i++) chosen = cl_select(f, cl_icmp(f, CL_EQ, idx, clx_const(cx, i)), clx_get(cx, inst->args[0], i), chosen);
    clx_set(cx, inst->res, 0, chosen); return true;
  }
  case MOP_VecShuffle: {
    const uint32_t lanes = (uint32_t)clx_value_leaves(cx, inst->res).len;
    for (uint32_t i = 0; i < lanes; i++) {
      const uint32_t from = mir_vec_shuffle_source((MirVShuf)inst->imm.a, inst->imm.i, lanes, i);
      clx_set(cx, inst->res, i, clx_get(cx, inst->args[from < lanes ? 0 : 1], from % lanes));
    }
    return true;
  }
  case MOP_VecReduce: {
    const uint32_t lanes = (uint32_t)clx_value_leaves(cx, inst->args[0]).len; const bool mask = inst->imm.a == MVR_MASK;
    cl_val folded = clx_get(cx, inst->args[0], 0); if (mask) folded = cl_cast(f, CL_UEXTEND, CL_I64, folded);
    for (uint32_t i = 1; i < lanes; i++) {
      const cl_val lane = clx_get(cx, inst->args[0], i);
      folded = mask ? cl_bor(f, folded, cl_ishl(f, cl_cast(f, CL_UEXTEND, CL_I64, lane), clx_const(cx, i)))
                    : (inst->imm.a == MVR_ANY ? cl_bor(f, folded, lane) : cl_band(f, folded, lane));
    }
    clx_set(cx, inst->res, 0, folded); return true;
  }
  default: *handled = false; return true;
  }
}

/* ---- calls, C ABI, closures, interfaces (formerly cl_call.c) ---- */

static bool clx_c_call(ClCx *cx, const MirInst *inst, bool *done);

void clx_frame_areas(ClCx *cx) {
  uint32_t shared[CLX_SHARED_ARGS] = {0}, area = 0;
  for (uint32_t b = 0; b < cx->func->blocks.len; b++) {
    const MirInstList *insts = &cx->func->blocks.ptr[b].insts;
    for (uint32_t i = 0; i < insts->len; i++) {
      const MirInst *inst = &insts->ptr[i];
      if (!mir_call_fn(inst) && !mir_call_ext(inst) && !mir_call_ind(inst) && !mir_call_method(inst)) continue;
      const bool share = mir_call_temps_shared(cx->module, cx->func, inst);
      if (mir_call_ext(inst)) {
        const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
        for (uint32_t arg = 0; arg < inst->nargs; arg++) {
          const uint32_t cb = mir_c_slot_bytes(cx->layouts, def, arg);
          if ((cb != 0 || !mir_rt_direct(cx->module, cx->layouts, def->params[arg].ty)) && share && arg < CLX_SHARED_ARGS) {
            const uint32_t sz = cb != 0 ? cb : mir_slot_bytes(cx->layouts, def->params[arg].ty); if (sz > shared[arg]) shared[arg] = sz;
          }
        }
        const uint32_t cr = mir_c_slot_bytes(cx->layouts, def, UINT32_MAX);
        const uint32_t rb = cr != 0 ? cr : (!mir_rt_direct(cx->module, cx->layouts, def->ret) ? mir_slot_bytes(cx->layouts, def->ret) : (mir_rt_scalar_option(cx->layouts, def->ret) ? 8u : 0u));
        if (rb > area) area = rb;
      } else {
        if (inst->res != MIR_NONE && clx_value_leaves(cx, inst->res).len > 1) { const uint32_t rb = mir_slot_bytes(cx->layouts, clx_value_type(cx, inst->res)); if (rb > area) area = rb; }
        for (uint32_t arg = 0; arg < inst->nargs; arg++) {
          const MirTy type = clx_value_type(cx, inst->args[arg]);
          if (clx_is_indirect(cx, type) && share && arg < CLX_SHARED_ARGS) { const uint32_t sb = mir_slot_bytes(cx->layouts, type); if (sb > shared[arg]) shared[arg] = sb; }
        }
      }
    }
  }
  for (uint32_t arg = 0; arg < CLX_SHARED_ARGS; arg++) { cx->shared_bytes[arg] = shared[arg]; cx->shared_made[arg] = false; }
  cx->area_bytes = area; cx->area_made = false;
}

static cl_val clx_result_area(ClCx *cx) {
  if (!cx->area_made) { cx->area_made = true; cx->area = cl_stack_slot(cx->fb, cx->area_bytes, 3); }
  return cl_stack_addr(cx->fb, cx->area, 0);
}

static cl_val clx_arg_slot(ClCx *cx, const MirInst *inst, uint32_t arg, uint32_t bytes) {
  if (arg < CLX_SHARED_ARGS && mir_call_temps_shared(cx->module, cx->func, inst)) {
    if (!cx->shared_made[arg]) { cx->shared_made[arg] = true; cx->shared[arg] = cl_stack_slot(cx->fb, cx->shared_bytes[arg], 3); }
    return cl_stack_addr(cx->fb, cx->shared[arg], 0);
  }
  return cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, bytes, 3), 0);
}

static cl_sig indirect_sig(ClCx *cx, const MirInst *inst, bool lead) {
  cl *cl = cx->mod->cl; cl_sig sig = cl_sig_new(cl);
  const MsSpan result = inst->res == MIR_NONE ? (MsSpan){0} : clx_value_leaves(cx, inst->res);
  if (result.len > 1) cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE);
  if (lead) cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE);
  for (uint32_t arg = lead ? 1 : 0; arg < inst->nargs; arg++) {
    const MirTy type = clx_value_type(cx, inst->args[arg]);
    if (clx_is_indirect(cx, type)) { cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE); continue; }
    const MsSpan leaves = clx_leaves(cx, type);
    for (uint32_t l = 0; l < leaves.len; l++) { const cl_type r = clx_reg_type((MirLeaf)leaves.ptr[l]); cl_sig_param(cl, sig, r, r == CL_I8 ? CL_EXT_U : CL_EXT_NONE); }
  }
  if (result.len == 1) { const cl_type r = clx_reg_type((MirLeaf)result.ptr[0]); cl_sig_ret(cl, sig, r, r == CL_I8 ? CL_EXT_U : CL_EXT_NONE); }
  return sig;
}

static void call_function(ClCx *cx, const MirInst *inst, const cl_val *code, const cl_val *lead) {
  cl_fn *f = cx->fb; uint32_t cap = 3, count = 0;
  for (uint32_t arg = 0; arg < inst->nargs; arg++) cap += (uint32_t)clx_value_leaves(cx, inst->args[arg]).len;
  cl_val *args = ms_alloc(cap * sizeof(cl_val)), area = {0}, ret[1];
  const uint32_t res_leaves = inst->res == MIR_NONE ? 0 : (uint32_t)clx_value_leaves(cx, inst->res).len;
  if (res_leaves > 1) args[count++] = area = clx_result_area(cx);
  if (lead != NULL) args[count++] = *lead;
  for (uint32_t arg = lead != NULL ? 1 : 0; arg < inst->nargs; arg++) {
    const MirTy type = clx_value_type(cx, inst->args[arg]);
    if (clx_is_indirect(cx, type)) { cl_val slot = clx_arg_slot(cx, inst, arg, mir_slot_bytes(cx->layouts, type)); clx_leaves_at(cx, inst->args[arg], slot, false); args[count++] = slot; continue; }
    const uint32_t leaves = (uint32_t)clx_value_leaves(cx, inst->args[arg]).len;
    for (uint32_t l = 0; l < leaves; l++) args[count++] = clx_get(cx, inst->args[arg], l);
  }
  if (code != NULL) cl_call_indirect(f, indirect_sig(cx, inst, lead != NULL), *code, args, count, ret);
  else cl_call(f, cx->mod->funcs[inst->imm.a], args, count, ret);
  ms_free(args);
  if (res_leaves == 1) clx_set(cx, inst->res, 0, ret[0]); else if (res_leaves > 1) clx_leaves_at(cx, inst->res, area, true);
}

static cl_val clx_widen_result(ClCx *cx, MirLeaf leaf, cl_val raw, bool is_c) {
  cl_fn *f = cx->fb;
  switch (leaf) {
  case MIR_LEAF_I8: return cl_icmp(f, CL_NE, raw, cl_iconst(f, CL_I8, 0));
  case MIR_LEAF_N8: case MIR_LEAF_N16: case MIR_LEAF_N32: return cl_cast(f, CL_SEXTEND, CL_I64, raw);
  case MIR_LEAF_U8: case MIR_LEAF_U16: case MIR_LEAF_U32: return cl_cast(f, CL_UEXTEND, CL_I64, raw);
  case MIR_LEAF_F32: return is_c ? cl_cast(f, CL_FPROMOTE, CL_F64, raw) : raw;
  default: return raw;
  }
}

cl_type clx_rt_leaf_type(MirLeaf leaf, bool is_c) {
  switch (leaf) {
  case MIR_LEAF_I8: case MIR_LEAF_N8: case MIR_LEAF_U8: return CL_I8;
  case MIR_LEAF_N16: case MIR_LEAF_U16: return CL_I16;
  case MIR_LEAF_N32: case MIR_LEAF_U32: return CL_I32;
  case MIR_LEAF_F32: return is_c ? CL_F32 : CL_F64;
  case MIR_LEAF_F64: return CL_F64;
  default: return CL_I64;
  }
}

static cl_val clx_c_scalar_arg(ClCx *cx, MirLeaf leaf, cl_val v) {
  cl_fn *f = cx->fb;
  switch (leaf) {
  case MIR_LEAF_N8: case MIR_LEAF_U8: return cl_cast(f, CL_IREDUCE, CL_I8, v);
  case MIR_LEAF_N16: case MIR_LEAF_U16: return cl_cast(f, CL_IREDUCE, CL_I16, v);
  case MIR_LEAF_N32: case MIR_LEAF_U32: return cl_cast(f, CL_IREDUCE, CL_I32, v);
  case MIR_LEAF_F32: return cl_cast(f, CL_FDEMOTE, CL_F32, v);
  default: return v;
  }
}

void clx_c_scalar_param(cl *cl, cl_sig sig, MirLeaf leaf) {
  static const struct { cl_type type; cl_ext ext; } MAP[MIR_LEAF_COUNT] = {
      [MIR_LEAF_I64] = {CL_I64, CL_EXT_NONE}, [MIR_LEAF_F64] = {CL_F64, CL_EXT_NONE}, [MIR_LEAF_I8] = {CL_I8, CL_EXT_U},
      [MIR_LEAF_N8] = {CL_I8, CL_EXT_S},      [MIR_LEAF_N16] = {CL_I16, CL_EXT_S},    [MIR_LEAF_N32] = {CL_I32, CL_EXT_NONE},
      [MIR_LEAF_U8] = {CL_I8, CL_EXT_U},      [MIR_LEAF_U16] = {CL_I16, CL_EXT_U},    [MIR_LEAF_U32] = {CL_I32, CL_EXT_NONE},
      [MIR_LEAF_F32] = {CL_F32, CL_EXT_NONE}, [MIR_LEAF_PTR] = {CL_I64, CL_EXT_NONE},
  };
  const uint32_t i = leaf < MIR_LEAF_COUNT ? leaf : MIR_LEAF_I64;
  cl_sig_param(cl, sig, MAP[i].type, MAP[i].ext);
}

static bool call_runtime(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb; const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
  if (def->role == MR_UNWINDING && inst->res != MIR_NONE) {
    cl_val reg = cl_band(f, cl_sp(f), clx_const(cx, -(int64_t)MS_STACK_REGION));
    cl_val hdr = cl_load(f, CL_I64, CL_NOTRAP | CL_READONLY, cl_iadd(f, reg, clx_const(cx, (int64_t)(MS_STACK_REGION - MS_STACK_CELL_HDR))), 0);
    clx_set(cx, inst->res, 0, cl_icmp(f, CL_NE, cl_load_ext(f, 8, 0, CL_I64, CL_NOTRAP, cl_iadd(f, hdr, clx_const(cx, MS_HDR_UNWINDING)), 0), clx_const(cx, 0)));
    return true;
  }
  bool done = false; const bool ok = clx_c_call(cx, inst, &done); if (done) return ok;
  const bool is_c = mir_extern_is_c(cx->module, def), direct = mir_rt_direct(cx->module, cx->layouts, def->ret), option = mir_rt_scalar_option(cx->layouts, def->ret);
  MsSpan result = clx_leaves(cx, def->ret);
  if (direct && result.len > 1 && !option) { cx->why = "runtime result of several scalars"; return false; }
  const uint32_t first = def->indirect ? 1 : 0; uint32_t cap = 2, count = 0;
  for (uint32_t arg = first; arg < inst->nargs; arg++) cap += (uint32_t)clx_value_leaves(cx, inst->args[arg]).len;
  cl_val *args = ms_alloc(cap * sizeof(cl_val)), area = {0}, ret[1];
  for (uint32_t arg = first; arg < inst->nargs; arg++) {
    const MirTy type = def->params[arg].ty;
    if (!mir_rt_direct(cx->module, cx->layouts, type)) { cl_val slot = clx_arg_slot(cx, inst, arg, mir_slot_bytes(cx->layouts, type)); clx_leaves_at(cx, inst->args[arg], slot, false); args[count++] = slot; }
    else if (type == MIR_PTR) args[count++] = clx_get(cx, inst->args[arg], 0);
    else {
      MsSpan leaves = clx_leaves(cx, type);
      if (def->c_abi && leaves.len == 1) args[count++] = clx_c_scalar_arg(cx, leaves.ptr[0], clx_get(cx, inst->args[arg], 0));
      else for (uint32_t l = 0; l < leaves.len; l++) { cl_val v = clx_get(cx, inst->args[arg], l); args[count++] = leaves.ptr[l] == MIR_LEAF_F32 && is_c ? cl_cast(f, CL_FDEMOTE, CL_F32, v) : v; }
    }
  }
  if (!direct || option) args[count++] = area = clx_result_area(cx);
  if (def->indirect) cl_call_indirect(f, clx_extern_signature(cx, def), clx_get(cx, inst->args[0], 0), args, count, ret);
  else cl_call(f, clx_extern_func(cx->mod, inst->imm.a), args, count, ret);
  ms_free(args);
  if (option) { if (inst->res != MIR_NONE) { clx_set(cx, inst->res, 0, cl_icmp(f, CL_NE, ret[0], cl_iconst(f, CL_I8, 0))); clx_load_leaf(cx, result.ptr[1], inst->res, 1, area, 0); } return true; }
  if (direct && result.len == 1 && inst->res != MIR_NONE) clx_set(cx, inst->res, 0, clx_widen_result(cx, result.ptr[0], ret[0], is_c));
  else if (!direct && inst->res != MIR_NONE) clx_leaves_at(cx, inst->res, area, true);
  return true;
}

static cl_type part_type(uint8_t kind) { static const cl_type TYPES[] = {CL_I8, CL_I16, CL_I32, CL_I64, CL_F32, CL_F64}; return TYPES[kind]; }
static MirCVarKind plain_kind(const MirExtern *def, uint32_t param, MirLeaf leaf) { return def->variadic && param >= def->nfixed ? mir_c_vararg_kind(mir_c_abi_host(), leaf) : MIR_CVAR_SCALAR; }
static void plain_param(cl *cl, cl_sig sig, MirCVarKind kind, MirLeaf leaf) { if (kind == MIR_CVAR_SCALAR) clx_c_scalar_param(cl, sig, leaf); else cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE); }
static cl_val plain_arg(ClCx *cx, MirCVarKind kind, MirLeaf leaf, cl_val v) {
  if (kind == MIR_CVAR_FLOAT_BITS) return cl_cast(cx->fb, CL_BITCAST, CL_I64, v);
  const cl_val scalar = clx_c_scalar_arg(cx, leaf, v);
  return kind == MIR_CVAR_SCALAR ? scalar : cl_cast(cx->fb, kind == MIR_CVAR_SEXT64 ? CL_SEXTEND : CL_UEXTEND, CL_I64, scalar);
}

static void c_signature(ClCx *cx, const MirExtern *def, MirCSig *csig, cl_sig *out) {
  const MirCSig sig = *csig; cl *cl = cx->mod->cl; *out = cl_sig_new(cl);
  if (def->variadic) cl_sig_variadic(cl, *out);
  if (sig.ret.pass == MIR_CPASS_SRET) cl_sig_param(cl, *out, CL_I64, CL_EXT_NONE);
  uint32_t *order = ms_alloc(sizeof(uint32_t) * (def->nparams + 1u)); const uint32_t operands = mir_c_operand_order(&sig, def->nparams, order);
  for (uint32_t at = 0; at < operands; at++) {
    const uint32_t p = order[at];
    if (p == MIR_C_FILLERS) { for (uint32_t pad = 0; pad < sig.free_ints + sig.free_floats; pad++) cl_sig_param(cl, *out, pad < sig.free_ints ? CL_I64 : CL_F64, CL_EXT_NONE); continue; }
    const MirCArg *arg = &sig.params[p];
    if (arg->pass == MIR_CPASS_PARTS) for (uint32_t k = 0; k < arg->nparts; k++) cl_sig_param(cl, *out, part_type(arg->parts[k].kind), CL_EXT_NONE);
    else if (arg->pass != MIR_CPASS_PLAIN) cl_sig_param(cl, *out, CL_I64, CL_EXT_NONE);
    else {
      const MirTy type = def->params[p].ty; const MsSpan leaves = clx_leaves(cx, type);
      if (type == MIR_PTR || leaves.len == 0) cl_sig_param(cl, *out, CL_I64, CL_EXT_NONE); else plain_param(cl, *out, plain_kind(def, p, leaves.ptr[0]), leaves.ptr[0]);
    }
  }
  if (sig.ret.pass == MIR_CPASS_PARTS) for (uint32_t k = 0; k < sig.ret.nparts; k++) cl_sig_ret(cl, *out, part_type(sig.ret.parts[k].kind), CL_EXT_NONE);
  else if (sig.ret.pass == MIR_CPASS_PLAIN && clx_leaves(cx, def->ret).len == 1) cl_sig_ret(cl, *out, clx_rt_leaf_type(clx_leaves(cx, def->ret).ptr[0], true), CL_EXT_NONE);
  ms_free(order);
}

bool clx_c_sig(ClCx *cx, const MirExtern *def, cl_sig *out) {
  MirCSig sig; if (!mir_c_sig(cx->layouts, def, &sig)) return false;
  c_signature(cx, def, &sig, out); mir_c_sig_free(&sig); return true;
}

static bool clx_c_call(ClCx *cx, const MirInst *inst, bool *done) {
  const MirExtern *def = &cx->module->externs.ptr[inst->imm.a]; MirCSig sig;
  if (!(*done = mir_c_sig_placed(cx->layouts, def, &sig))) return true;
  if (!mir_c_plain_ok(cx->layouts, def, &sig)) { cx->why = "C function with a struct and a parameter or result that is not a C value"; mir_c_sig_free(&sig); return false; }
  cl_fn *f = cx->fb; uint32_t count = 0;
  cl_val *args = ms_alloc((2 + inst->nargs * MIR_C_MAX_PARTS + sig.free_ints + sig.free_floats) * sizeof(cl_val)), ret[MIR_C_MAX_PARTS];
  const bool struct_res = sig.ret.pass == MIR_CPASS_PARTS || sig.ret.pass == MIR_CPASS_SRET;
  cl_val area = struct_res ? clx_result_area(cx) : (cl_val){0}; if (sig.ret.pass == MIR_CPASS_SRET) args[count++] = area;
  uint32_t *order = ms_alloc(sizeof(uint32_t) * (inst->nargs + 1u)); const uint32_t operands = mir_c_operand_order(&sig, inst->nargs, order);
  for (uint32_t at = 0; at < operands; at++) {
    const uint32_t arg = order[at];
    if (arg == MIR_C_FILLERS) { for (uint32_t pad = 0; pad < sig.free_ints + sig.free_floats; pad++) args[count++] = pad < sig.free_ints ? cl_iconst(f, CL_I64, 0) : cl_f64const(f, 0.0); continue; }
    const MirCArg *c = &sig.params[arg];
    if (c->pass != MIR_CPASS_PLAIN) {
      cl_val slot = clx_arg_slot(cx, inst, arg, mir_c_area_bytes(c)); cl_fill(f, slot, 0, mir_c_area_bytes(c));
      const MsSpan leaves = clx_value_leaves(cx, inst->args[arg]); uint32_t *offsets = MS_ARENA_NEW_ARRAY(cx->arena, uint32_t, leaves.len + 1);
      (void)mir_c_layout(cx->layouts, clx_value_type(cx, inst->args[arg]), offsets);
      for (uint32_t l = 0; l < leaves.len; l++) clx_store_leaf(cx, leaves.ptr[l], inst->args[arg], l, slot, (int32_t)offsets[l]);
      if (c->pass != MIR_CPASS_PARTS) args[count++] = slot;
      else for (uint32_t k = 0; k < c->nparts; k++) args[count++] = cl_load(f, part_type(c->parts[k].kind), CL_NOTRAP, slot, (int32_t)c->parts[k].offset);
      continue;
    }
    const MirTy type = def->params[arg].ty; const MsSpan leaves = clx_leaves(cx, type); cl_val v = clx_get(cx, inst->args[arg], 0);
    if (type != MIR_PTR && leaves.len == 1) v = plain_arg(cx, plain_kind(def, arg, leaves.ptr[0]), leaves.ptr[0], v);
    args[count++] = v;
  }
  if (def->variadic) { cl_sig cs; c_signature(cx, def, &sig, &cs); cl_call_indirect(f, cs, cl_func_addr(f, clx_extern_func(cx->mod, inst->imm.a)), args, count, ret); }
  else cl_call(f, clx_extern_func(cx->mod, inst->imm.a), args, count, ret);
  ms_free(args);
  if (sig.ret.pass == MIR_CPASS_PARTS) for (uint32_t k = 0; k < sig.ret.nparts; k++) cl_store(f, CL_NOTRAP, ret[k], area, (int32_t)sig.ret.parts[k].offset);
  if (struct_res && inst->res != MIR_NONE) {
    const MsSpan leaves = clx_value_leaves(cx, inst->res); uint32_t *offsets = MS_ARENA_NEW_ARRAY(cx->arena, uint32_t, leaves.len + 1);
    (void)mir_c_layout(cx->layouts, clx_value_type(cx, inst->res), offsets);
    for (uint32_t l = 0; l < leaves.len; l++) {
      if (leaves.ptr[l] == MIR_LEAF_I8) clx_set(cx, inst->res, l, cl_icmp(f, CL_NE, cl_load(f, CL_I8, CL_NOTRAP, area, (int32_t)offsets[l]), cl_iconst(f, CL_I8, 0)));
      else clx_load_leaf(cx, leaves.ptr[l], inst->res, l, area, (int32_t)offsets[l]);
    }
  } else if (sig.ret.pass == MIR_CPASS_PLAIN && inst->res != MIR_NONE && clx_leaves(cx, def->ret).len == 1)
    clx_set(cx, inst->res, 0, clx_widen_result(cx, clx_leaves(cx, def->ret).ptr[0], ret[0], true));
  ms_free(order); mir_c_sig_free(&sig); return true;
}

bool clx_call_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  if (inst->op == MOP_FuncAddr) { clx_set(cx, inst->res, 0, cl_func_addr(cx->fb, cx->mod->funcs[inst->imm.a])); return true; }
  if (inst->op != MOP_Call) { *handled = false; return true; }
  if (mir_call_ext(inst)) return call_runtime(cx, inst);
  if (mir_call_ind(inst)) { const cl_val code = cl_load(cx->fb, CL_I64, CL_NOTRAP, clx_arg(cx, inst, 0), 16); call_function(cx, inst, &code, NULL); return true; }
  if (mir_call_method(inst)) {
    const cl_val table = cl_band(cx->fb, clx_get(cx, inst->args[0], 1), clx_const(cx, -4));
    const cl_val code = cl_load(cx->fb, CL_I64, CL_NOTRAP, table, (int32_t)(8 * (1 + inst->imm.b))), data = clx_get(cx, inst->args[0], 0);
    call_function(cx, inst, &code, &data); return true;
  }
  call_function(cx, inst, NULL, NULL); return true;
}

/* ---- closures and interfaces ---- */

static cl_val untag(ClCx *cx, MirValue iface) { return cl_band(cx->fb, clx_get(cx, iface, 1), clx_const(cx, -(MIR_IFACE_TAG_MASK + 1))); }
static bool vtable_word(ClCx *cx, uint32_t vtable, cl_val *out) {
  if (vtable >= cx->module->vtables.len) { cx->why = "vtable out of range"; return false; }
  *out = cl_data_addr(cx->fb, cx->mod->syms[cx->mod->data->vtables.ptr[vtable]]); return true;
}
static cl_val call_word(ClCx *cx, cl_val code, cl_val argument, bool result) {
  cl *cl = cx->mod->cl; cl_sig sig = cl_sig_new(cl); cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE);
  if (result) cl_sig_ret(cl, sig, CL_I64, CL_EXT_NONE);
  cl_val out = {0}; cl_call_indirect(cx->fb, sig, code, &argument, 1, result ? &out : NULL); return out;
}

bool clx_closure_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true; if (inst->op != MOP_ClosureCap && inst->op != MOP_ClosureCapAddr) { *handled = false; return true; }
  const MirClosureLayout layout = mir_closure_layout(cx->layouts, cx->func);
  if (inst->imm.a >= layout.ncaptures) { cx->why = "capture out of range"; return false; }
  const cl_val at = cl_iadd(cx->fb, clx_arg(cx, inst, 0), clx_const(cx, layout.captures[inst->imm.a].offset));
  if (inst->op == MOP_ClosureCapAddr) clx_set(cx, inst->res, 0, at); else if (layout.captures[inst->imm.a].leaves.len != 0) clx_leaves_at(cx, inst->res, at, true);
  return true;
}

bool clx_iface_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_IfaceNew: case MOP_IfaceBorrow: {
    const MirTy type = clx_value_type(cx, inst->args[0]); const bool framed = inst->op == MOP_IfaceBorrow && cx->borrowed != NULL && cx->borrowed[inst->res];
    cl_val table = {0}; if (!vtable_word(cx, inst->imm.a, &table)) return false;
    uint32_t tag = framed ? MIR_IFACE_TAG_VIEW : (inst->op == MOP_IfaceNew ? MIR_IFACE_TAG_OWNED : MIR_IFACE_TAG_BOX);
    cl_val object = framed ? cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, mir_slot_bytes(cx->layouts, type), 3), 0) : clx_alloc(cx, mir_type_mem(cx->layouts, type).size);
    clx_set(cx, inst->res, 0, object); if (clx_leaves(cx, type).len > 0) clx_leaves_at(cx, inst->args[0], object, false);
    clx_set(cx, inst->res, 1, cl_iadd(cx->fb, table, clx_const(cx, tag))); return true;
  }
  case MOP_IfaceOwn: {
    cl_fn *f = cx->fb; const MirTyData *data = mir_ty_data(cx->module, clx_value_type(cx, inst->args[0])); const cl_val table = untag(cx, inst->args[0]);
    const cl_val size = cl_load(f, CL_I64, CL_NOTRAP, table, (int32_t)(8 * (2 + cx->module->ifaces.ptr[data->id].nmethods)));
    const cl_val bytes = cl_select(f, cl_icmp(f, CL_EQ, size, clx_const(cx, 0)), clx_const(cx, 1), size);
    const cl_val block = cl_call1(f, clx_runtime_func(cx->mod, "msrt_alloc", 1, true), &bytes, 1);
    cl_copy_dyn(f, block, clx_get(cx, inst->args[0], 0), size);
    clx_set(cx, inst->res, 0, block); clx_set(cx, inst->res, 1, cl_iadd(f, table, clx_const(cx, MIR_IFACE_TAG_BOX))); return true;
  }
  case MOP_Clone: {
    const MirTyData *data = mir_ty_data(cx->module, clx_value_type(cx, inst->args[0])); if (data->kind != MK_IFACE) break;
    const cl_val table = untag(cx, inst->args[0]), copier = cl_load(cx->fb, CL_I64, CL_NOTRAP, table, (int32_t)(8 * (1 + cx->module->ifaces.ptr[data->id].nmethods)));
    clx_set(cx, inst->res, 0, call_word(cx, copier, clx_get(cx, inst->args[0], 0), true)); clx_set(cx, inst->res, 1, table); return true;
  }
  case MOP_IfaceIs: {
    if (inst->imm.a >= cx->module->vtables.len) { cx->why = "vtable out of range"; return false; }
    const MirVtable *vt = &cx->module->vtables.ptr[inst->imm.a];
    if (vt->type_id != 0) {
      const cl_val actual = cl_load(cx->fb, CL_I64, CL_NOTRAP, untag(cx, inst->args[0]), (int32_t)((vt->nmethods + 3) * 8));
      clx_set(cx, inst->res, 0, cl_icmp(cx->fb, CL_EQ, actual, cl_iconst(cx->fb, CL_I64, (int64_t)vt->type_id))); return true;
    }
    cl_val want = {0}; if (!vtable_word(cx, inst->imm.a, &want)) return false;
    clx_set(cx, inst->res, 0, cl_icmp(cx->fb, CL_EQ, untag(cx, inst->args[0]), want)); return true;
  }
  case MOP_IfaceDestroy: (void)call_word(cx, cl_load(cx->fb, CL_I64, CL_NOTRAP, untag(cx, inst->args[0]), 0), clx_get(cx, inst->args[0], 0), false); return true;
  default: break;
  }
  *handled = false; return true;
}
