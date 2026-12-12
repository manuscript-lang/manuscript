/* compiler/emit_cl/cl_vec.c: the SIMD vector operations for Cranelift, which has no 256-bit registers. A vector is one
 * scalar leaf per lane (`MirModule.scalar_vectors`), so each operation is a run of scalar operations over the lanes. */
#include "compiler/emit_cl/cl_cx.h"

static MirTyKind lane_kind(const ClCx *cx, MirValue vec) {
  return (MirTyKind)mir_ty_data(cx->module, mir_ty_data(cx->module, clx_value_type(cx, vec))->elem)->kind;
}
static bool lane_is_float(MirTyKind kind) { return kind == MK_FLOAT32 || kind == MK_FLOAT; }
static bool lane_is_unsigned(MirTyKind kind) { return kind == MK_UINT8 || kind == MK_UINT16 || kind == MK_UINT32 || kind == MK_UINT64; }

static cl_val round_float32(ClCx *cx, cl_val v) {
  return cl_cast(cx->fb, CL_FPROMOTE, CL_F64, cl_cast(cx->fb, CL_FDEMOTE, CL_F32, v));
}

/* An integer result back in the lane's width: the register holds the lane sign- or zero-extended to 64 bits. */
static cl_val wrap_lane(ClCx *cx, MirTyKind kind, cl_val v) {
  cl_fn *f = cx->fb;
  const bool narrow = kind == MK_INT8 || kind == MK_UINT8 || kind == MK_INT16 || kind == MK_UINT16 || kind == MK_INT32 || kind == MK_UINT32;
  if (!narrow) return v;
  const cl_type width = kind == MK_INT8 || kind == MK_UINT8 ? CL_I8 : kind == MK_INT16 || kind == MK_UINT16 ? CL_I16 : CL_I32;
  return cl_cast(f, lane_is_unsigned(kind) ? CL_UEXTEND : CL_SEXTEND, CL_I64, cl_cast(f, CL_IREDUCE, width, v));
}

static cl_val lane_bin(ClCx *cx, MirVBin kind, MirTyKind lane, cl_val a, cl_val b) {
  cl_fn *f = cx->fb;
  const bool fp = lane_is_float(lane);
  switch (kind) {
  case MVB_ADD: return fp ? (lane == MK_FLOAT32 ? round_float32(cx, cl_fadd(f, a, b)) : cl_fadd(f, a, b)) : wrap_lane(cx, lane, cl_iadd(f, a, b));
  case MVB_SUB: return fp ? (lane == MK_FLOAT32 ? round_float32(cx, cl_fsub(f, a, b)) : cl_fsub(f, a, b)) : wrap_lane(cx, lane, cl_isub(f, a, b));
  case MVB_MUL: return fp ? (lane == MK_FLOAT32 ? round_float32(cx, cl_fmul(f, a, b)) : cl_fmul(f, a, b)) : wrap_lane(cx, lane, cl_imul(f, a, b));
  case MVB_DIV: return lane == MK_FLOAT32 ? round_float32(cx, cl_fdiv(f, a, b)) : cl_fdiv(f, a, b);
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

static void each_lane_bin(ClCx *cx, const MirInst *inst) {
  const MirTyKind lane = lane_kind(cx, inst->res);
  const uint32_t lanes = (uint32_t)clx_value_leaves(cx, inst->res).len;
  for (uint32_t i = 0; i < lanes; i++) {
    clx_set(cx, inst->res, i, lane_bin(cx, (MirVBin)inst->imm.a, lane, clx_get(cx, inst->args[0], i), clx_get(cx, inst->args[1], i)));
  }
}

static void each_lane_cmp(ClCx *cx, const MirInst *inst) {
  static const cl_icmp_cc IC[] = {CL_EQ, CL_NE, CL_SLT, CL_SLE, CL_SGT, CL_SGE, CL_ULT, CL_ULE, CL_UGT, CL_UGE};
  static const cl_fcmp_cc FC[] = {CL_FEQ, CL_FNE, CL_FLT, CL_FLE, CL_FGT, CL_FGE};
  const bool fp = lane_is_float(lane_kind(cx, inst->args[0]));
  const uint32_t lanes = (uint32_t)clx_value_leaves(cx, inst->res).len;
  for (uint32_t i = 0; i < lanes; i++) {
    const cl_val a = clx_get(cx, inst->args[0], i), b = clx_get(cx, inst->args[1], i);
    clx_set(cx, inst->res, i, fp ? cl_fcmp(cx->fb, FC[inst->imm.a], a, b) : cl_icmp(cx->fb, IC[inst->imm.a], a, b));
  }
}

/* A lane chosen by a runtime index: the first lane, replaced by each later lane whose number is the index. */
static cl_val lane_at(ClCx *cx, MirValue vec, cl_val index) {
  const uint32_t lanes = (uint32_t)clx_value_leaves(cx, vec).len;
  cl_val chosen = clx_get(cx, vec, 0);
  for (uint32_t i = 1; i < lanes; i++) chosen = cl_select(cx->fb, cl_icmp(cx->fb, CL_EQ, index, clx_const(cx, i)), clx_get(cx, vec, i), chosen);
  return chosen;
}

bool clx_vector_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  cl_fn *f = cx->fb;
  switch ((MirOp)inst->op) {
  case MOP_VecSplat: {
    const uint32_t lanes = (uint32_t)clx_value_leaves(cx, inst->res).len;
    for (uint32_t i = 0; i < lanes; i++) clx_set(cx, inst->res, i, clx_arg(cx, inst, 0));
    return true;
  }
  case MOP_VecBin: each_lane_bin(cx, inst); return true;
  case MOP_VecCmp: each_lane_cmp(cx, inst); return true;
  case MOP_VecSelect: {
    const uint32_t lanes = (uint32_t)clx_value_leaves(cx, inst->res).len;
    for (uint32_t i = 0; i < lanes; i++) {
      clx_set(cx, inst->res, i, cl_select(f, clx_get(cx, inst->args[0], i), clx_get(cx, inst->args[1], i), clx_get(cx, inst->args[2], i)));
    }
    return true;
  }
  case MOP_VecLoad: case MOP_VecStore: {
    const bool load = inst->op == MOP_VecLoad;
    const MirValue vec = load ? inst->res : inst->args[1];
    const MsSpan leaves = clx_value_leaves(cx, vec);
    const cl_val base = clx_arg(cx, inst, 0);
    for (uint32_t i = 0; i < leaves.len; i++) {
      const int32_t at = (int32_t)(i * mir_leaf_size(leaves.ptr[i]));
      if (load) clx_load_leaf(cx, leaves.ptr[i], vec, i, base, at);
      else clx_store_leaf(cx, leaves.ptr[i], vec, i, base, at);
    }
    return true;
  }
  case MOP_VecLane: clx_set(cx, inst->res, 0, lane_at(cx, inst->args[0], clx_arg(cx, inst, 1))); return true;
  case MOP_VecShuffle: {
    const uint32_t lanes = (uint32_t)clx_value_leaves(cx, inst->res).len;
    for (uint32_t i = 0; i < lanes; i++) {
      const uint32_t from = mir_vec_shuffle_source((MirVShuf)inst->imm.a, inst->imm.i, lanes, i);
      clx_set(cx, inst->res, i, clx_get(cx, inst->args[from < lanes ? 0 : 1], from % lanes));
    }
    return true;
  }
  case MOP_VecReduce: {
    const uint32_t lanes = (uint32_t)clx_value_leaves(cx, inst->args[0]).len;
    const bool mask = inst->imm.a == MVR_MASK;
    cl_val folded = clx_get(cx, inst->args[0], 0);
    if (mask) folded = cl_cast(f, CL_UEXTEND, CL_I64, folded);
    for (uint32_t i = 1; i < lanes; i++) {
      const cl_val lane = clx_get(cx, inst->args[0], i);
      if (mask) folded = cl_bor(f, folded, cl_ishl(f, cl_cast(f, CL_UEXTEND, CL_I64, lane), clx_const(cx, i))); /* lane `i` is bit `i` */
      else folded = inst->imm.a == MVR_ANY ? cl_bor(f, folded, lane) : cl_band(f, folded, lane);
    }
    clx_set(cx, inst->res, 0, folded);
    return true;
  }
  default: *handled = false; return true;
  }
}
