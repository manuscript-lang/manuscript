/* compiler/emit/emit_vec.c: the SIMD vector operations as LLVM vector instructions. A vector is one `<N x T>` register;
 * the instruction selector turns lane-wise adds, compares and selects into the target's vector instructions. */
#include "compiler/emit/emit_cx.h"

#include "compiler/mir/mir_analysis.h"

/* LLVM's own tag for tracing a vector load or store is the same as any other memory access. */
#define VEC_TBAA ", !tbaa !900009"

typedef struct VecShape {
  const char *vec;  /* `<16 x i16>`: the register type */
  const char *mem;  /* the type in memory: a bool lane is a byte */
  const char *lane; /* `i16`: one lane in the register */
  uint32_t lanes;
  MirTyKind kind;   /* the lane's MIR kind: its signedness and width */
} VecShape;

static const char *lane_text(MirTyKind kind) {
  switch (kind) {
  case MK_BOOL: return "i1";
  case MK_INT8: case MK_UINT8: return "i8";
  case MK_INT16: case MK_UINT16: return "i16";
  case MK_INT32: case MK_UINT32: return "i32";
  case MK_FLOAT32: return "float";
  case MK_FLOAT: return "double";
  default: return "i64";
  }
}

static bool lane_is_float(MirTyKind kind) { return kind == MK_FLOAT32 || kind == MK_FLOAT; }
static bool lane_is_unsigned(MirTyKind kind) { return kind == MK_UINT8 || kind == MK_UINT16 || kind == MK_UINT32 || kind == MK_UINT64; }

static VecShape vec_shape(EmitCx *cx, MirTy type) {
  const MirTyData *data = mir_ty_data(cx->module, type);
  const EmitLeafKind *leaf = emit_leaf_kind(emit_leaves(cx, type).ptr[0]);
  const MirTyKind kind = (MirTyKind)mir_ty_data(cx->module, data->elem)->kind;
  return (VecShape){.vec = leaf->reg, .mem = leaf->mem, .lane = lane_text(kind), .lanes = data->id, .kind = kind};
}

/* `%v<n>` for the one register of a vector. */
static void operand(EmitCx *cx, MsStrBuild *out, MirValue value) { emit_name(cx, out, value, 0); }

static const char *const INT_CC[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
static const char *const FLOAT_CC[] = {"oeq", "une", "olt", "ole", "ogt", "oge"};

/* Min or max as the compare and select the vectorizer and the selector both know: `select (a < b), a, b`. */
static void emit_min_max(EmitCx *cx, const MirInst *inst, const VecShape *shape, const char *cc) {
  const uint32_t n = cx->next++;
  const bool fp = lane_is_float(shape->kind);
  ms_strbuild_printf(cx->out, "  %%c%u = %s %s %s ", n, fp ? "fcmp" : "icmp", cc, shape->vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_append_text(cx->out, ", ");
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_printf(cx->out, "\n  %%v%u = select <%u x i1> %%c%u, %s ", inst->res, shape->lanes, n, shape->vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_printf(cx->out, ", %s ", shape->vec);
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_append_byte(cx->out, '\n');
}

static void emit_vec_bin(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->res));
  const bool fp = lane_is_float(shape.kind);
  switch ((MirVBin)inst->imm.a) {
  case MVB_SMIN: emit_min_max(cx, inst, &shape, "slt"); return;
  case MVB_SMAX: emit_min_max(cx, inst, &shape, "sgt"); return;
  case MVB_UMIN: emit_min_max(cx, inst, &shape, "ult"); return;
  case MVB_UMAX: emit_min_max(cx, inst, &shape, "ugt"); return;
  case MVB_FMIN: emit_min_max(cx, inst, &shape, "olt"); return;
  case MVB_FMAX: emit_min_max(cx, inst, &shape, "ogt"); return;
  default: break;
  }
  static const char *const INT_OPS[MVB_COUNT] = {[MVB_ADD] = "add", [MVB_SUB] = "sub", [MVB_MUL] = "mul", [MVB_DIV] = "sdiv",
                                                 [MVB_AND] = "and", [MVB_OR] = "or", [MVB_XOR] = "xor",
                                                 [MVB_SHL] = "shl", [MVB_LSHR] = "lshr", [MVB_ASHR] = "ashr"};
  static const char *const FLOAT_OPS[MVB_COUNT] = {[MVB_ADD] = "fadd", [MVB_SUB] = "fsub", [MVB_MUL] = "fmul", [MVB_DIV] = "fdiv"};
  const char *op = fp ? FLOAT_OPS[inst->imm.a] : INT_OPS[inst->imm.a];
  ms_strbuild_printf(cx->out, "  %%v%u = %s %s ", inst->res, op != NULL ? op : "add", shape.vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_append_text(cx->out, ", ");
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_append_byte(cx->out, '\n');
}

/* One scalar register converted to the lane type: the registers hold sized integers in 64 bits and Float32 as a double. */
static void narrow_to_lane(EmitCx *cx, MirValue scalar, const VecShape *shape, char *name, size_t capacity) {
  if (shape->kind == MK_BOOL || shape->kind == MK_INT || shape->kind == MK_UINT64 || shape->kind == MK_FLOAT) {
    emit_register_name(name, capacity, "v", scalar);
    return;
  }
  const uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%s%u = %s %s %%v%u to %s\n", n, shape->kind == MK_FLOAT32 ? "fptrunc" : "trunc",
                     shape->kind == MK_FLOAT32 ? "double" : "i64", scalar, shape->lane);
  emit_register_name(name, capacity, "s", n);
}

static void emit_splat(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->res));
  char lane[24];
  narrow_to_lane(cx, inst->args[0], &shape, lane, sizeof lane);
  const uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out,
                     "  %%i%u = insertelement %s poison, %s %s, i64 0\n  %%v%u = shufflevector %s %%i%u, %s poison, <%u x i32> zeroinitializer\n",
                     n, shape.vec, shape.lane, lane, inst->res, shape.vec, n, shape.vec, shape.lanes);
}

static void emit_cmp(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->args[0]));
  const bool fp = lane_is_float(shape.kind);
  MirCc cc = (MirCc)inst->imm.a;
  if (!fp && lane_is_unsigned(shape.kind)) cc = mir_cc_unsigned(cc);
  ms_strbuild_printf(cx->out, "  %%v%u = %s %s %s ", inst->res, fp ? "fcmp" : "icmp", fp ? FLOAT_CC[cc] : INT_CC[cc], shape.vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_append_text(cx->out, ", ");
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_append_byte(cx->out, '\n');
}

static void emit_select(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->res));
  ms_strbuild_printf(cx->out, "  %%v%u = select <%u x i1> ", inst->res, shape.lanes);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_printf(cx->out, ", %s ", shape.vec);
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_printf(cx->out, ", %s ", shape.vec);
  operand(cx, cx->out, inst->args[2]);
  ms_strbuild_append_byte(cx->out, '\n');
}

static void emit_load(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->res));
  char base[40];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  if (shape.kind == MK_BOOL) {
    const uint32_t n = cx->next++;
    ms_strbuild_printf(cx->out, "  %%l%u = load %s, ptr %s, align 1" VEC_TBAA "\n  %%v%u = trunc %s %%l%u to %s\n", n, shape.mem, base,
                       inst->res, shape.mem, n, shape.vec);
    return;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = load %s, ptr %s, align 1" VEC_TBAA "\n", inst->res, shape.vec, base);
}

static void emit_store(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->args[1]));
  char base[40];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  if (shape.kind == MK_BOOL) {
    const uint32_t n = cx->next++;
    ms_strbuild_printf(cx->out, "  %%t%u = zext %s ", n, shape.vec);
    operand(cx, cx->out, inst->args[1]);
    ms_strbuild_printf(cx->out, " to %s\n  store %s %%t%u, ptr %s, align 1" VEC_TBAA "\n", shape.mem, shape.mem, n, base);
    return;
  }
  ms_strbuild_printf(cx->out, "  store %s ", shape.vec);
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_printf(cx->out, ", ptr %s, align 1" VEC_TBAA "\n", base);
}

/* One lane as a scalar register: sized integers widen to 64 bits by their sign, Float32 widens to a double. */
static void emit_lane(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->args[0]));
  const uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%e%u = extractelement %s ", n, shape.vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_printf(cx->out, ", i64 %%v%u\n", inst->args[1]);
  const bool whole = shape.kind == MK_BOOL || shape.kind == MK_INT || shape.kind == MK_UINT64 || shape.kind == MK_FLOAT;
  if (whole) {
    ms_strbuild_printf(cx->out, "  %%v%u = bitcast %s %%e%u to %s\n", inst->res, shape.lane, n, shape.lane);
    return;
  }
  const char *widen = shape.kind == MK_FLOAT32 ? "fpext" : (lane_is_unsigned(shape.kind) ? "zext" : "sext");
  ms_strbuild_printf(cx->out, "  %%v%u = %s %s %%e%u to %s\n", inst->res, widen, shape.lane, n, shape.kind == MK_FLOAT32 ? "double" : "i64");
}

/* A shuffle is one `shufflevector` over the two operands with the constant lane list `mir_vec_shuffle_source` gives. */
static void emit_shuffle(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->res));
  ms_strbuild_printf(cx->out, "  %%v%u = shufflevector %s ", inst->res, shape.vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_printf(cx->out, ", %s ", shape.vec);
  operand(cx, cx->out, inst->args[1]);
  ms_strbuild_printf(cx->out, ", <%u x i32> <", shape.lanes);
  for (uint32_t i = 0; i < shape.lanes; i++) {
    ms_strbuild_printf(cx->out, "%si32 %u", i == 0 ? "" : ", ", mir_vec_shuffle_source((MirVShuf)inst->imm.a, inst->imm.i, shape.lanes, i));
  }
  ms_strbuild_append_text(cx->out, ">\n");
}

/* Any lane: some bit of the mask is set. Every lane: all of them are. The mask: bit `i` is lane `i`. A mask of up to 64 lanes is
 * one integer. */
static void emit_reduce(EmitCx *cx, const MirInst *inst) {
  const VecShape shape = vec_shape(cx, emit_value_type(cx, inst->args[0]));
  const uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%mask%u = bitcast %s ", n, shape.vec);
  operand(cx, cx->out, inst->args[0]);
  ms_strbuild_printf(cx->out, " to i%u\n", shape.lanes);
  if (inst->imm.a == MVR_MASK) {
    if (shape.lanes == 64) ms_strbuild_printf(cx->out, "  %%v%u = add i64 %%mask%u, 0\n", inst->res, n);
    else ms_strbuild_printf(cx->out, "  %%v%u = zext i%u %%mask%u to i64\n", inst->res, shape.lanes, n);
    return;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = icmp %s i%u %%mask%u, %s\n", inst->res, inst->imm.a == MVR_ANY ? "ne" : "eq", shape.lanes, n,
                     inst->imm.a == MVR_ANY ? "0" : "-1");
}

bool emit_vector_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_VecSplat: emit_splat(cx, inst); return true;
  case MOP_VecBin: emit_vec_bin(cx, inst); return true;
  case MOP_VecCmp: emit_cmp(cx, inst); return true;
  case MOP_VecSelect: emit_select(cx, inst); return true;
  case MOP_VecLoad: emit_load(cx, inst); return true;
  case MOP_VecStore: emit_store(cx, inst); return true;
  case MOP_VecLane: emit_lane(cx, inst); return true;
  case MOP_VecShuffle: emit_shuffle(cx, inst); return true;
  case MOP_VecReduce: emit_reduce(cx, inst); return true;
  default: *handled = false; return true;
  }
}
