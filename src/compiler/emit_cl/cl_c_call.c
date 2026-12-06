/* Owns calls of C functions that pass or return a C struct by value, as emit_c_call.c does for LLVM: the struct is
 * copied into its C layout in the call's slot and passed as mir_c_classify says, in the order MirCSig describes; a
 * struct result comes back in parts or through the hidden pointer and is read leaf by leaf from the result area. */
#include "compiler/emit_cl/cl_cx.h"

#include "base/alloc.h"
#include "compiler/mir/mir_c_abi.h"

uint32_t clx_c_slot_bytes(ClCx *cx, const MirExtern *def, uint32_t param) {
  return mir_c_slot_bytes(cx->layouts, def, param);
}

void clx_c_scalar_param(cl *cl, cl_sig sig, MirLeaf leaf) {
  switch (leaf) {
  case MIR_LEAF_N8:
    cl_sig_param(cl, sig, CL_I8, CL_EXT_S);
    return;
  case MIR_LEAF_U8:
  case MIR_LEAF_I8:
    cl_sig_param(cl, sig, CL_I8, CL_EXT_U);
    return;
  case MIR_LEAF_N16:
    cl_sig_param(cl, sig, CL_I16, CL_EXT_S);
    return;
  case MIR_LEAF_U16:
    cl_sig_param(cl, sig, CL_I16, CL_EXT_U);
    return;
  case MIR_LEAF_N32:
  case MIR_LEAF_U32:
    cl_sig_param(cl, sig, CL_I32, CL_EXT_NONE);
    return;
  case MIR_LEAF_F32:
    cl_sig_param(cl, sig, CL_F32, CL_EXT_NONE);
    return;
  case MIR_LEAF_F64:
    cl_sig_param(cl, sig, CL_F64, CL_EXT_NONE);
    return;
  default:
    cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE);
    return;
  }
}

cl_val clx_c_scalar_arg(ClCx *cx, MirLeaf leaf, cl_val v) {
  cl_fn *f = cx->fb;
  switch (leaf) {
  case MIR_LEAF_N8:
  case MIR_LEAF_U8:
    return cl_cast(f, CL_IREDUCE, CL_I8, v);
  case MIR_LEAF_N16:
  case MIR_LEAF_U16:
    return cl_cast(f, CL_IREDUCE, CL_I16, v);
  case MIR_LEAF_N32:
  case MIR_LEAF_U32:
    return cl_cast(f, CL_IREDUCE, CL_I32, v);
  case MIR_LEAF_F32:
    return cl_cast(f, CL_FDEMOTE, CL_F32, v);
  default:
    return v;
  }
}

static cl_type part_type(uint8_t kind) {
  static const cl_type TYPES[] = {CL_I8, CL_I16, CL_I32, CL_I64, CL_F32, CL_F64};
  return TYPES[kind];
}

bool clx_c_sig(ClCx *cx, const MirExtern *def, cl_sig *out) {
  MirCSig sig;
  if (!mir_c_sig(cx->layouts, def, &sig)) {
    return false;
  }
  cl *cl = cx->mod->cl;
  *out = cl_sig_new(cl);
  if (sig.ret.pass == MIR_CPASS_SRET) {
    cl_sig_param(cl, *out, CL_I64, CL_EXT_NONE); /* Win64's hidden pointer: the first parameter */
  }
  uint32_t *order = ms_alloc(sizeof(uint32_t) * (def->nparams + 1u));
  const uint32_t operands = mir_c_operand_order(&sig, def->nparams, order);
  for (uint32_t at = 0; at < operands; at++) {
    const uint32_t param = order[at];
    if (param == MIR_C_FILLERS) {
      for (uint32_t pad = 0; pad < sig.free_ints + sig.free_floats; pad++) {
        cl_sig_param(cl, *out, pad < sig.free_ints ? CL_I64 : CL_F64, CL_EXT_NONE);
      }
      continue;
    }
    const MirCArg *arg = &sig.params[param];
    switch ((MirCPass)arg->pass) {
    case MIR_CPASS_PARTS:
      for (uint32_t part = 0; part < arg->nparts; part++) {
        cl_sig_param(cl, *out, part_type(arg->parts[part].kind), CL_EXT_NONE);
      }
      break;
    case MIR_CPASS_ADDRESS:
    case MIR_CPASS_SRET:
      cl_sig_param(cl, *out, CL_I64, CL_EXT_NONE);
      break;
    case MIR_CPASS_PLAIN: {
      const MirTy type = def->params[param].ty;
      const MsSpan leaves = clx_leaves(cx, type);
      if (type == MIR_PTR || leaves.len == 0) {
        cl_sig_param(cl, *out, CL_I64, CL_EXT_NONE);
      } else {
        clx_c_scalar_param(cl, *out, leaves.ptr[0]);
      }
      break;
    }
    }
  }
  if (sig.ret.pass == MIR_CPASS_PARTS) {
    for (uint32_t part = 0; part < sig.ret.nparts; part++) {
      cl_sig_ret(cl, *out, part_type(sig.ret.parts[part].kind), CL_EXT_NONE);
    }
  } else if (sig.ret.pass == MIR_CPASS_PLAIN) {
    const MsSpan result = clx_leaves(cx, def->ret);
    if (result.len == 1) {
      const cl_type t = clx_rt_leaf_type(result.ptr[0], true);
      cl_sig_ret(cl, *out, t, CL_EXT_NONE);
    }
  }
  ms_free(order);
  mir_c_sig_free(&sig);
  return true;
}

/* The C layout offsets of the leaves of `value`; free with ms_free. */
static uint32_t *c_offsets(ClCx *cx, MirValue value) {
  const MsSpan leaves = clx_value_leaves(cx, value);
  uint32_t *offsets = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(cx->layouts, clx_value_type(cx, value), offsets);
  return offsets;
}

/* Appends to `args` what a struct classified as `arg` passes, its C copy written at `slot` first. */
static void struct_argument(ClCx *cx, const MirCArg *arg, MirValue value, cl_val slot, cl_val *args, uint32_t *count) {
  cl_fn *f = cx->fb;
  cl_fill(f, slot, 0, mir_c_area_bytes(arg));
  const MsSpan leaves = clx_value_leaves(cx, value);
  uint32_t *offsets = c_offsets(cx, value);
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
    clx_store_leaf(cx, leaves.ptr[leaf], value, leaf, slot, (int32_t)offsets[leaf]);
  }
  ms_free(offsets);
  if (arg->pass != MIR_CPASS_PARTS) {
    args[(*count)++] = slot; /* the address of the copy */
    return;
  }
  for (uint32_t part = 0; part < arg->nparts; part++) {
    args[(*count)++] = cl_load(f, part_type(arg->parts[part].kind), CL_NOTRAP, slot, (int32_t)arg->parts[part].offset);
  }
}

bool clx_c_call(ClCx *cx, const MirInst *inst, bool *done) {
  const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
  MirCSig sig;
  *done = mir_c_sig(cx->layouts, def, &sig);
  if (!*done) {
    return true;
  }
  if (!mir_c_plain_ok(cx->layouts, def, &sig)) {
    cx->why = "C function with a struct and a parameter or result that is not a C value";
    mir_c_sig_free(&sig);
    return false;
  }
  cl_fn *f = cx->fb;
  uint32_t capacity = 2;
  for (uint32_t arg = 0; arg < inst->nargs; arg++) {
    capacity += MIR_C_MAX_PARTS;
  }
  capacity += sig.free_ints + sig.free_floats;
  cl_val *args = ms_alloc(capacity * sizeof(cl_val));
  uint32_t count = 0;
  const bool struct_result = sig.ret.pass == MIR_CPASS_PARTS || sig.ret.pass == MIR_CPASS_SRET;
  cl_val area = {0};
  if (struct_result) {
    area = clx_result_area(cx);
  }
  if (sig.ret.pass == MIR_CPASS_SRET) {
    args[count++] = area;
  }
  uint32_t *order = ms_alloc(sizeof(uint32_t) * (inst->nargs + 1u));
  const uint32_t operands = mir_c_operand_order(&sig, inst->nargs, order);
  for (uint32_t at = 0; at < operands; at++) {
    const uint32_t arg = order[at];
    if (arg == MIR_C_FILLERS) {
      for (uint32_t pad = 0; pad < sig.free_ints + sig.free_floats; pad++) {
        args[count++] = pad < sig.free_ints ? cl_iconst(f, CL_I64, 0) : cl_f64const(f, 0.0);
      }
      continue;
    }
    const MirCArg *c = &sig.params[arg];
    if (c->pass != MIR_CPASS_PLAIN) {
      struct_argument(cx, c, inst->args[arg], clx_arg_slot(cx, inst, arg, mir_c_area_bytes(c)), args, &count);
      continue;
    }
    const MirTy type = def->params[arg].ty;
    const MsSpan leaves = clx_leaves(cx, type);
    cl_val v = clx_get(cx, inst->args[arg], 0);
    if (type != MIR_PTR && leaves.len == 1) {
      v = clx_c_scalar_arg(cx, leaves.ptr[0], v);
    }
    args[count++] = v;
  }
  cl_val ret[MIR_C_MAX_PARTS];
  cl_call(f, clx_extern_func(cx->mod, inst->imm.a), args, count, ret);
  ms_free(args);
  if (sig.ret.pass == MIR_CPASS_PARTS) {
    for (uint32_t part = 0; part < sig.ret.nparts; part++) {
      cl_store(f, CL_NOTRAP, ret[part], area, (int32_t)sig.ret.parts[part].offset);
    }
  }
  if (struct_result && inst->res != MIR_NONE) {
    const MsSpan leaves = clx_value_leaves(cx, inst->res);
    uint32_t *offsets = c_offsets(cx, inst->res);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      if (leaves.ptr[leaf] == MIR_LEAF_I8) {
        cl_val raw = cl_load(f, CL_I8, CL_NOTRAP, area, (int32_t)offsets[leaf]);
        clx_set(cx, inst->res, leaf, cl_icmp(f, CL_NE, raw, cl_iconst(f, CL_I8, 0)));
      } else {
        clx_load_leaf(cx, leaves.ptr[leaf], inst->res, leaf, area, (int32_t)offsets[leaf]);
      }
    }
    ms_free(offsets);
  } else if (sig.ret.pass == MIR_CPASS_PLAIN && inst->res != MIR_NONE && clx_leaves(cx, def->ret).len == 1) {
    clx_set(cx, inst->res, 0, clx_widen_result(cx, clx_leaves(cx, def->ret).ptr[0], ret[0], true));
  }
  ms_free(order);
  mir_c_sig_free(&sig);
  return true;
}
