/* Owns Cranelift calls (MIR, runtime, C variadic/struct ABI), closures, and interfaces. */
#include "compiler/emit_cl/cl_cx.h"

#include "abi/layout.h"
#include "base/alloc.h"
#include "compiler/mir/mir_c_abi.h"

static bool clx_c_call(ClCx *cx, const MirInst *inst, bool *done);

void clx_frame_areas(ClCx *cx) {
  uint32_t shared[CLX_SHARED_ARGS] = {0}, area = 0;
  for (uint32_t b = 0; b < cx->func->blocks.len; b++) {
    const MirInstList *insts = &cx->func->blocks.ptr[b].insts;
    for (uint32_t i = 0; i < insts->len; i++) {
      const MirInst *inst = &insts->ptr[i];
      if (inst->op != MOP_Call && inst->op != MOP_CallRt && inst->op != MOP_CallInd && inst->op != MOP_CallMethod) continue;
      const bool share = mir_call_temps_shared(cx->module, cx->func, inst);
      if ((MirOp)inst->op == MOP_CallRt) {
        const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
        for (uint32_t arg = 0; arg < inst->nargs; arg++) {
          const uint32_t cb = mir_c_slot_bytes(cx->layouts, def, arg);
          if ((cb != 0 || !mir_rt_direct(cx->module, cx->layouts, def->params[arg].ty)) && share && arg < CLX_SHARED_ARGS) {
            const uint32_t sz = cb != 0 ? cb : clx_slot_bytes(cx, def->params[arg].ty);
            if (sz > shared[arg]) shared[arg] = sz;
          }
        }
        const uint32_t cr = mir_c_slot_bytes(cx->layouts, def, UINT32_MAX);
        uint32_t rb = cr != 0 ? cr : (!mir_rt_direct(cx->module, cx->layouts, def->ret) ? clx_slot_bytes(cx, def->ret)
                                     : (mir_rt_scalar_option(cx->layouts, def->ret) ? 8u : 0u));
        if (rb > area) area = rb;
      } else {
        if (inst->res != MIR_NONE && clx_value_leaves(cx, inst->res).len > 1) {
          uint32_t rb = clx_slot_bytes(cx, clx_value_type(cx, inst->res));
          if (rb > area) area = rb;
        }
        for (uint32_t arg = 0; arg < inst->nargs; arg++) {
          const MirTy type = clx_value_type(cx, inst->args[arg]);
          if (clx_is_indirect(cx, type) && share && arg < CLX_SHARED_ARGS) {
            uint32_t sb = clx_slot_bytes(cx, type);
            if (sb > shared[arg]) shared[arg] = sb;
          }
        }
      }
    }
  }
  for (uint32_t arg = 0; arg < CLX_SHARED_ARGS; arg++) {
    cx->shared_bytes[arg] = shared[arg];
    cx->shared_made[arg] = false;
  }
  cx->area_bytes = area;
  cx->area_made = false;
}

static cl_val clx_result_area(ClCx *cx) {
  if (!cx->area_made) { cx->area_made = true; cx->area = cl_stack_slot(cx->fb, cx->area_bytes, 3); }
  return cl_stack_addr(cx->fb, cx->area, 0);
}

static cl_val clx_arg_slot(ClCx *cx, const MirInst *inst, uint32_t arg, uint32_t bytes) {
  if (arg < CLX_SHARED_ARGS && mir_call_temps_shared(cx->module, cx->func, inst)) {
    if (!cx->shared_made[arg]) {
      cx->shared_made[arg] = true;
      cx->shared[arg] = cl_stack_slot(cx->fb, cx->shared_bytes[arg], 3);
    }
    return cl_stack_addr(cx->fb, cx->shared[arg], 0);
  }
  return cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, bytes, 3), 0);
}

static cl_sig indirect_sig(ClCx *cx, const MirInst *inst, bool lead) {
  cl *cl = cx->mod->cl;
  cl_sig sig = cl_sig_new(cl);
  const MsSpan result = inst->res == MIR_NONE ? (MsSpan){0} : clx_value_leaves(cx, inst->res);
  if (result.len > 1) cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE);
  if (lead) cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE);
  for (uint32_t arg = lead ? 1 : 0; arg < inst->nargs; arg++) {
    const MirTy type = clx_value_type(cx, inst->args[arg]);
    if (clx_is_indirect(cx, type)) { cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE); continue; }
    const MsSpan leaves = clx_leaves(cx, type);
    for (uint32_t l = 0; l < leaves.len; l++) {
      const cl_type reg = clx_reg_type((MirLeaf)leaves.ptr[l]);
      cl_sig_param(cl, sig, reg, reg == CL_I8 ? CL_EXT_U : CL_EXT_NONE);
    }
  }
  if (result.len == 1) {
    const cl_type reg = clx_reg_type((MirLeaf)result.ptr[0]);
    cl_sig_ret(cl, sig, reg, reg == CL_I8 ? CL_EXT_U : CL_EXT_NONE);
  }
  return sig;
}

static void call_function(ClCx *cx, const MirInst *inst, const cl_val *code, const cl_val *lead) {
  cl_fn *f = cx->fb;
  uint32_t cap = 3;
  for (uint32_t arg = 0; arg < inst->nargs; arg++) cap += (uint32_t)clx_value_leaves(cx, inst->args[arg]).len;
  cl_val *args = ms_alloc(cap * sizeof(cl_val));
  uint32_t count = 0;
  const uint32_t res_leaves = inst->res == MIR_NONE ? 0 : (uint32_t)clx_value_leaves(cx, inst->res).len;
  cl_val area = {0};
  if (res_leaves > 1) args[count++] = area = clx_result_area(cx);
  if (lead != NULL) args[count++] = *lead;
  for (uint32_t arg = lead != NULL ? 1 : 0; arg < inst->nargs; arg++) {
    const MirTy type = clx_value_type(cx, inst->args[arg]);
    if (clx_is_indirect(cx, type)) {
      cl_val slot = clx_arg_slot(cx, inst, arg, clx_slot_bytes(cx, type));
      clx_leaves_at(cx, inst->args[arg], slot, false);
      args[count++] = slot;
      continue;
    }
    const uint32_t leaves = (uint32_t)clx_value_leaves(cx, inst->args[arg]).len;
    for (uint32_t l = 0; l < leaves; l++) args[count++] = clx_get(cx, inst->args[arg], l);
  }
  cl_val ret[1];
  if (code != NULL) cl_call_indirect(f, indirect_sig(cx, inst, lead != NULL), *code, args, count, ret);
  else cl_call(f, cx->mod->funcs[inst->imm.a], args, count, ret);
  ms_free(args);
  if (res_leaves == 1) clx_set(cx, inst->res, 0, ret[0]);
  else if (res_leaves > 1) clx_leaves_at(cx, inst->res, area, true);
}

static cl_val clx_widen_result(ClCx *cx, MirLeaf leaf, cl_val raw, bool is_c) {
  cl_fn *f = cx->fb;
  switch (leaf) {
  case MIR_LEAF_I8: return cl_icmp(f, CL_NE, raw, cl_iconst(f, CL_I8, 0));
  case MIR_LEAF_N8:
  case MIR_LEAF_N16:
  case MIR_LEAF_N32: return cl_cast(f, CL_SEXTEND, CL_I64, raw);
  case MIR_LEAF_U8:
  case MIR_LEAF_U16:
  case MIR_LEAF_U32: return cl_cast(f, CL_UEXTEND, CL_I64, raw);
  case MIR_LEAF_F32: return is_c ? cl_cast(f, CL_FPROMOTE, CL_F64, raw) : raw;
  default: return raw;
  }
}

cl_type clx_rt_leaf_type(MirLeaf leaf, bool is_c) {
  switch (leaf) {
  case MIR_LEAF_I8:
  case MIR_LEAF_N8:
  case MIR_LEAF_U8: return CL_I8;
  case MIR_LEAF_N16:
  case MIR_LEAF_U16: return CL_I16;
  case MIR_LEAF_N32:
  case MIR_LEAF_U32: return CL_I32;
  case MIR_LEAF_F32: return is_c ? CL_F32 : CL_F64;
  case MIR_LEAF_F64: return CL_F64;
  default: return CL_I64;
  }
}

static cl_val clx_c_scalar_arg(ClCx *cx, MirLeaf leaf, cl_val v) {
  cl_fn *f = cx->fb;
  switch (leaf) {
  case MIR_LEAF_N8:
  case MIR_LEAF_U8: return cl_cast(f, CL_IREDUCE, CL_I8, v);
  case MIR_LEAF_N16:
  case MIR_LEAF_U16: return cl_cast(f, CL_IREDUCE, CL_I16, v);
  case MIR_LEAF_N32:
  case MIR_LEAF_U32: return cl_cast(f, CL_IREDUCE, CL_I32, v);
  case MIR_LEAF_F32: return cl_cast(f, CL_FDEMOTE, CL_F32, v);
  default: return v;
  }
}

void clx_c_scalar_param(cl *cl, cl_sig sig, MirLeaf leaf) {
  static const struct { cl_type type; cl_ext ext; } MAP[MIR_LEAF_COUNT] = {
      [MIR_LEAF_I64] = {CL_I64, CL_EXT_NONE}, [MIR_LEAF_F64] = {CL_F64, CL_EXT_NONE},
      [MIR_LEAF_I8] = {CL_I8, CL_EXT_U},      [MIR_LEAF_N8] = {CL_I8, CL_EXT_S},
      [MIR_LEAF_N16] = {CL_I16, CL_EXT_S},    [MIR_LEAF_N32] = {CL_I32, CL_EXT_NONE},
      [MIR_LEAF_U8] = {CL_I8, CL_EXT_U},      [MIR_LEAF_U16] = {CL_I16, CL_EXT_U},
      [MIR_LEAF_U32] = {CL_I32, CL_EXT_NONE}, [MIR_LEAF_F32] = {CL_F32, CL_EXT_NONE},
  };
  const uint32_t i = leaf < MIR_LEAF_COUNT ? leaf : MIR_LEAF_I64;
  cl_sig_param(cl, sig, MAP[i].type, MAP[i].ext);
}

static bool call_variadic(ClCx *cx, const MirInst *inst, const MirExtern *def) {
  cl_fn *f = cx->fb;
  cl *cl = cx->mod->cl;
  const MirCAbi abi = mir_c_abi_host();
  const bool apple = abi == MIR_CABI_APPLE_ARM64;
  const MsSpan result = clx_leaves(cx, def->ret);
  if (!mir_rt_direct(cx->module, cx->layouts, def->ret) || result.len > 1) {
    cx->why = "variadic C function with a result that is not a scalar";
    return false;
  }
  cl_sig sig = cl_sig_new(cl);
  cl_sig_variadic(cl, sig);
  cl_val *args = ms_alloc((inst->nargs + 17u) * sizeof(cl_val));
  uint32_t count = 0, ints = 0, floats = 0;
  for (uint32_t arg = 0; arg < inst->nargs; arg++) {
    const MirTy type = def->params[arg].ty;
    const MsSpan leaves = clx_leaves(cx, type);
    if (type != MIR_PTR && (!mir_rt_direct(cx->module, cx->layouts, type) || leaves.len != 1)) {
      cx->why = "variadic C function with an argument that is not a scalar";
      ms_free(args);
      return false;
    }
    if (arg == def->nfixed && apple) {
      for (; ints < 8; ints++) { cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE); args[count++] = cl_i64const(f, 0); }
      for (; floats < 8; floats++) { cl_sig_param(cl, sig, CL_F64, CL_EXT_NONE); args[count++] = cl_f64const(f, 0.0); }
    }
    cl_val value = clx_get(cx, inst->args[arg], 0);
    if (type == MIR_PTR) { cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE); args[count++] = value; ints++; continue; }
    const MirLeaf leaf = leaves.ptr[0];
    if (apple && arg >= def->nfixed && (leaf == MIR_LEAF_N32 || leaf == MIR_LEAF_U32)) {
      cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE);
      args[count++] = cl_cast(f, leaf == MIR_LEAF_N32 ? CL_SEXTEND : CL_UEXTEND, CL_I64, clx_c_scalar_arg(cx, leaf, value));
      ints++;
    } else if (leaf == MIR_LEAF_F64 || (leaf == MIR_LEAF_F32 && arg >= def->nfixed)) {
      if (arg >= def->nfixed && mir_c_abi_variadic_floats_in_ints()) {
        cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE);
        args[count++] = cl_cast(f, CL_BITCAST, CL_I64, value);
        ints++;
      } else {
        cl_sig_param(cl, sig, CL_F64, CL_EXT_NONE);
        args[count++] = value;
        floats++;
      }
    } else {
      clx_c_scalar_param(cl, sig, leaf);
      args[count++] = clx_c_scalar_arg(cx, leaf, value);
      ints++;
    }
  }
  if (result.len == 1) cl_sig_ret(cl, sig, clx_rt_leaf_type(result.ptr[0], true), CL_EXT_NONE);
  cl_val ret[1];
  cl_call_indirect(f, sig, cl_func_addr(f, clx_extern_func(cx->mod, inst->imm.a)), args, count, ret);
  ms_free(args);
  if (result.len == 1 && inst->res != MIR_NONE) clx_set(cx, inst->res, 0, clx_widen_result(cx, result.ptr[0], ret[0], true));
  return true;
}

static bool call_runtime(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb;
  const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
  if (def->role == MR_UNWINDING && inst->res != MIR_NONE) {
    cl_val reg = cl_band(f, cl_sp(f), clx_const(cx, -(int64_t)MS_STACK_REGION));
    cl_val cell = cl_iadd(f, reg, clx_const(cx, (int64_t)(MS_STACK_REGION - MS_STACK_CELL_HDR)));
    cl_val hdr = cl_load(f, CL_I64, CL_NOTRAP | CL_READONLY, cell, 0);
    cl_val flag = cl_load_ext(f, 8, 0, CL_I64, CL_NOTRAP, cl_iadd(f, hdr, clx_const(cx, MS_HDR_UNWINDING)), 0);
    clx_set(cx, inst->res, 0, cl_icmp(f, CL_NE, flag, clx_const(cx, 0)));
    return true;
  }
  bool done = false;
  const bool ok = clx_c_call(cx, inst, &done);
  if (done) return ok;
  if (def->variadic) return call_variadic(cx, inst, def);
  const bool is_c = mir_extern_is_c(cx->module, def);
  MsSpan result = clx_leaves(cx, def->ret);
  const bool direct = mir_rt_direct(cx->module, cx->layouts, def->ret);
  const bool option = mir_rt_scalar_option(cx->layouts, def->ret);
  if (direct && result.len > 1 && !option) { cx->why = "runtime result of several scalars"; return false; }
  const uint32_t first = def->indirect ? 1 : 0;
  uint32_t cap = 2;
  for (uint32_t arg = first; arg < inst->nargs; arg++) cap += (uint32_t)clx_value_leaves(cx, inst->args[arg]).len;
  cl_val *args = ms_alloc(cap * sizeof(cl_val));
  uint32_t count = 0;
  for (uint32_t arg = first; arg < inst->nargs; arg++) {
    const MirTy type = def->params[arg].ty;
    if (!mir_rt_direct(cx->module, cx->layouts, type)) {
      cl_val slot = clx_arg_slot(cx, inst, arg, clx_slot_bytes(cx, type));
      clx_leaves_at(cx, inst->args[arg], slot, false);
      args[count++] = slot;
    } else if (type == MIR_PTR) {
      args[count++] = clx_get(cx, inst->args[arg], 0);
    } else {
      MsSpan leaves = clx_leaves(cx, type);
      if (def->c_abi && leaves.len == 1) {
        args[count++] = clx_c_scalar_arg(cx, leaves.ptr[0], clx_get(cx, inst->args[arg], 0));
      } else {
        for (uint32_t l = 0; l < leaves.len; l++) {
          cl_val v = clx_get(cx, inst->args[arg], l);
          if (leaves.ptr[l] == MIR_LEAF_F32 && is_c) v = cl_cast(f, CL_FDEMOTE, CL_F32, v);
          args[count++] = v;
        }
      }
    }
  }
  cl_val area = {0};
  if (!direct || option) args[count++] = area = clx_result_area(cx);
  cl_val ret[1];
  if (def->indirect) cl_call_indirect(f, clx_extern_signature(cx, def), clx_get(cx, inst->args[0], 0), args, count, ret);
  else cl_call(f, clx_extern_func(cx->mod, inst->imm.a), args, count, ret);
  ms_free(args);
  if (option) {
    if (inst->res != MIR_NONE) {
      clx_set(cx, inst->res, 0, cl_icmp(f, CL_NE, ret[0], cl_iconst(f, CL_I8, 0)));
      clx_load_leaf(cx, result.ptr[1], inst->res, 1, area, 0);
    }
    return true;
  }
  if (direct && result.len == 1 && inst->res != MIR_NONE) clx_set(cx, inst->res, 0, clx_widen_result(cx, result.ptr[0], ret[0], is_c));
  else if (!direct && inst->res != MIR_NONE) clx_leaves_at(cx, inst->res, area, true);
  return true;
}

static cl_type part_type(uint8_t kind) {
  static const cl_type TYPES[] = {CL_I8, CL_I16, CL_I32, CL_I64, CL_F32, CL_F64};
  return TYPES[kind];
}

bool clx_c_sig(ClCx *cx, const MirExtern *def, cl_sig *out) {
  MirCSig sig;
  if (!mir_c_sig(cx->layouts, def, &sig)) return false;
  cl *cl = cx->mod->cl;
  *out = cl_sig_new(cl);
  if (sig.ret.pass == MIR_CPASS_SRET) cl_sig_param(cl, *out, CL_I64, CL_EXT_NONE);
  uint32_t *order = ms_alloc(sizeof(uint32_t) * (def->nparams + 1u));
  const uint32_t operands = mir_c_operand_order(&sig, def->nparams, order);
  for (uint32_t at = 0; at < operands; at++) {
    const uint32_t p = order[at];
    if (p == MIR_C_FILLERS) {
      for (uint32_t pad = 0; pad < sig.free_ints + sig.free_floats; pad++) {
        cl_sig_param(cl, *out, pad < sig.free_ints ? CL_I64 : CL_F64, CL_EXT_NONE);
      }
      continue;
    }
    const MirCArg *arg = &sig.params[p];
    if (arg->pass == MIR_CPASS_PARTS) {
      for (uint32_t k = 0; k < arg->nparts; k++) cl_sig_param(cl, *out, part_type(arg->parts[k].kind), CL_EXT_NONE);
    } else if (arg->pass != MIR_CPASS_PLAIN) {
      cl_sig_param(cl, *out, CL_I64, CL_EXT_NONE);
    } else {
      const MirTy type = def->params[p].ty;
      const MsSpan leaves = clx_leaves(cx, type);
      if (type == MIR_PTR || leaves.len == 0) cl_sig_param(cl, *out, CL_I64, CL_EXT_NONE);
      else clx_c_scalar_param(cl, *out, leaves.ptr[0]);
    }
  }
  if (sig.ret.pass == MIR_CPASS_PARTS) {
    for (uint32_t k = 0; k < sig.ret.nparts; k++) cl_sig_ret(cl, *out, part_type(sig.ret.parts[k].kind), CL_EXT_NONE);
  } else if (sig.ret.pass == MIR_CPASS_PLAIN) {
    const MsSpan res = clx_leaves(cx, def->ret);
    if (res.len == 1) cl_sig_ret(cl, *out, clx_rt_leaf_type(res.ptr[0], true), CL_EXT_NONE);
  }
  ms_free(order);
  mir_c_sig_free(&sig);
  return true;
}

static bool clx_c_call(ClCx *cx, const MirInst *inst, bool *done) {
  const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
  MirCSig sig;
  *done = mir_c_sig(cx->layouts, def, &sig);
  if (!*done) return true;
  if (!mir_c_plain_ok(cx->layouts, def, &sig)) {
    cx->why = "C function with a struct and a parameter or result that is not a C value";
    mir_c_sig_free(&sig);
    return false;
  }
  cl_fn *f = cx->fb;
  uint32_t cap = 2 + inst->nargs * MIR_C_MAX_PARTS + sig.free_ints + sig.free_floats;
  cl_val *args = ms_alloc(cap * sizeof(cl_val));
  uint32_t count = 0;
  const bool struct_res = sig.ret.pass == MIR_CPASS_PARTS || sig.ret.pass == MIR_CPASS_SRET;
  cl_val area = struct_res ? clx_result_area(cx) : (cl_val){0};
  if (sig.ret.pass == MIR_CPASS_SRET) args[count++] = area;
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
      cl_val slot = clx_arg_slot(cx, inst, arg, mir_c_area_bytes(c));
      cl_fill(f, slot, 0, mir_c_area_bytes(c));
      const MsSpan leaves = clx_value_leaves(cx, inst->args[arg]);
      uint32_t *offsets = MS_ARENA_NEW_ARRAY(cx->arena, uint32_t, leaves.len + 1);
      (void)mir_c_layout(cx->layouts, clx_value_type(cx, inst->args[arg]), offsets);
      for (uint32_t l = 0; l < leaves.len; l++) clx_store_leaf(cx, leaves.ptr[l], inst->args[arg], l, slot, (int32_t)offsets[l]);
      if (c->pass != MIR_CPASS_PARTS) args[count++] = slot;
      else for (uint32_t k = 0; k < c->nparts; k++) args[count++] = cl_load(f, part_type(c->parts[k].kind), CL_NOTRAP, slot, (int32_t)c->parts[k].offset);
      continue;
    }
    const MirTy type = def->params[arg].ty;
    const MsSpan leaves = clx_leaves(cx, type);
    cl_val v = clx_get(cx, inst->args[arg], 0);
    if (type != MIR_PTR && leaves.len == 1) v = clx_c_scalar_arg(cx, leaves.ptr[0], v);
    args[count++] = v;
  }
  cl_val ret[MIR_C_MAX_PARTS];
  cl_call(f, clx_extern_func(cx->mod, inst->imm.a), args, count, ret);
  ms_free(args);
  if (sig.ret.pass == MIR_CPASS_PARTS) {
    for (uint32_t k = 0; k < sig.ret.nparts; k++) cl_store(f, CL_NOTRAP, ret[k], area, (int32_t)sig.ret.parts[k].offset);
  }
  if (struct_res && inst->res != MIR_NONE) {
    const MsSpan leaves = clx_value_leaves(cx, inst->res);
    uint32_t *offsets = MS_ARENA_NEW_ARRAY(cx->arena, uint32_t, leaves.len + 1);
    (void)mir_c_layout(cx->layouts, clx_value_type(cx, inst->res), offsets);
    for (uint32_t l = 0; l < leaves.len; l++) {
      if (leaves.ptr[l] == MIR_LEAF_I8) clx_set(cx, inst->res, l, cl_icmp(f, CL_NE, cl_load(f, CL_I8, CL_NOTRAP, area, (int32_t)offsets[l]), cl_iconst(f, CL_I8, 0)));
      else clx_load_leaf(cx, leaves.ptr[l], inst->res, l, area, (int32_t)offsets[l]);
    }
  } else if (sig.ret.pass == MIR_CPASS_PLAIN && inst->res != MIR_NONE && clx_leaves(cx, def->ret).len == 1) {
    clx_set(cx, inst->res, 0, clx_widen_result(cx, clx_leaves(cx, def->ret).ptr[0], ret[0], true));
  }
  ms_free(order);
  mir_c_sig_free(&sig);
  return true;
}

bool clx_call_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_Call: call_function(cx, inst, NULL, NULL); return true;
  case MOP_CallInd: {
    const cl_val code = cl_load(cx->fb, CL_I64, CL_NOTRAP, clx_arg(cx, inst, 0), 16);
    call_function(cx, inst, &code, NULL);
    return true;
  }
  case MOP_CallMethod: {
    const cl_val table = cl_band(cx->fb, clx_get(cx, inst->args[0], 1), clx_const(cx, -4));
    const cl_val code = cl_load(cx->fb, CL_I64, CL_NOTRAP, table, (int32_t)(8 * (1 + inst->imm.b)));
    const cl_val data = clx_get(cx, inst->args[0], 0);
    call_function(cx, inst, &code, &data);
    return true;
  }
  case MOP_CallRt: return call_runtime(cx, inst);
  case MOP_FuncAddr: clx_set(cx, inst->res, 0, cl_func_addr(cx->fb, cx->mod->funcs[inst->imm.a])); return true;
  default: *handled = false; return true;
  }
}

/* ---- closures and interfaces ---- */

enum { TAG_OWNED = 0, TAG_BOX = 1, TAG_VIEW = 2, TAG_MASK = 3 };

static cl_val untag(ClCx *cx, MirValue iface) { return cl_band(cx->fb, clx_get(cx, iface, 1), clx_const(cx, -(TAG_MASK + 1))); }

static bool vtable_word(ClCx *cx, uint32_t vtable, cl_val *out) {
  if (vtable >= cx->module->vtables.len) { cx->why = "vtable out of range"; return false; }
  *out = cl_data_addr(cx->fb, cx->mod->syms[cx->mod->data->vtables.ptr[vtable]]);
  return true;
}

static cl_val call_word(ClCx *cx, cl_val code, cl_val argument, bool result) {
  cl *cl = cx->mod->cl;
  cl_sig sig = cl_sig_new(cl);
  cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE);
  if (result) cl_sig_ret(cl, sig, CL_I64, CL_EXT_NONE);
  cl_val out = {0};
  cl_call_indirect(cx->fb, sig, code, &argument, 1, result ? &out : NULL);
  return out;
}

bool clx_closure_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  if (inst->op != MOP_ClosureCap && inst->op != MOP_ClosureCapAddr) { *handled = false; return true; }
  const MirClosureLayout layout = mir_closure_layout(cx->layouts, cx->func);
  if (inst->imm.a >= layout.ncaptures) { cx->why = "capture out of range"; return false; }
  const cl_val at = cl_iadd(cx->fb, clx_arg(cx, inst, 0), clx_const(cx, layout.captures[inst->imm.a].offset));
  if (inst->op == MOP_ClosureCapAddr) clx_set(cx, inst->res, 0, at);
  else if (layout.captures[inst->imm.a].leaves.len != 0) clx_leaves_at(cx, inst->res, at, true);
  return true;
}

bool clx_iface_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_IfaceNew:
  case MOP_IfaceBorrow: {
    const MirTy type = clx_value_type(cx, inst->args[0]);
    const bool framed = inst->op == MOP_IfaceBorrow && cx->borrowed != NULL && cx->borrowed[inst->res];
    cl_val table = {0};
    if (!vtable_word(cx, inst->imm.a, &table)) return false;
    uint32_t tag = framed ? TAG_VIEW : (inst->op == MOP_IfaceNew ? TAG_OWNED : TAG_BOX);
    cl_val object = framed ? cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, clx_slot_bytes(cx, type), 3), 0)
                           : clx_alloc(cx, mir_type_mem(cx->layouts, type).size);
    clx_set(cx, inst->res, 0, object);
    if (clx_leaves(cx, type).len > 0) clx_leaves_at(cx, inst->args[0], object, false);
    clx_set(cx, inst->res, 1, cl_iadd(cx->fb, table, clx_const(cx, tag)));
    return true;
  }
  case MOP_IfaceOwn: {
    cl_fn *f = cx->fb;
    const MirTyData *data = mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]));
    const cl_val table = untag(cx, inst->args[0]);
    const cl_val size = cl_load(f, CL_I64, CL_NOTRAP, table, (int32_t)(8 * (2 + cx->module->ifaces.ptr[data->id].nmethods)));
    const cl_val bytes = cl_select(f, cl_icmp(f, CL_EQ, size, clx_const(cx, 0)), clx_const(cx, 1), size);
    const cl_val block = cl_call1(f, clx_runtime_func(cx->mod, "msrt_alloc", 1, true), &bytes, 1);
    cl_copy_dyn(f, block, clx_get(cx, inst->args[0], 0), size);
    clx_set(cx, inst->res, 0, block);
    clx_set(cx, inst->res, 1, cl_iadd(f, table, clx_const(cx, TAG_BOX)));
    return true;
  }
  case MOP_IfaceData: clx_copy_leaf(cx, inst->res, 0, inst->args[0], 0); return true;
  case MOP_IfaceTag: clx_set(cx, inst->res, 0, cl_band(cx->fb, clx_get(cx, inst->args[0], 1), clx_const(cx, TAG_MASK))); return true;
  case MOP_Clone: {
    const MirTyData *data = mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]));
    if (data->kind != MK_IFACE) break;
    const cl_val table = untag(cx, inst->args[0]);
    const cl_val copier = cl_load(cx->fb, CL_I64, CL_NOTRAP, table, (int32_t)(8 * (1 + cx->module->ifaces.ptr[data->id].nmethods)));
    clx_set(cx, inst->res, 0, call_word(cx, copier, clx_get(cx, inst->args[0], 0), true));
    clx_set(cx, inst->res, 1, table);
    return true;
  }
  case MOP_IfaceIs: {
    if (inst->imm.a >= cx->module->vtables.len) { cx->why = "vtable out of range"; return false; }
    const MirVtable *vt = &cx->module->vtables.ptr[inst->imm.a];
    if (vt->type_id != 0) {
      const cl_val actual = cl_load(cx->fb, CL_I64, CL_NOTRAP, untag(cx, inst->args[0]), (int32_t)((vt->nmethods + 3) * 8));
      clx_set(cx, inst->res, 0, cl_icmp(cx->fb, CL_EQ, actual, cl_iconst(cx->fb, CL_I64, (int64_t)vt->type_id)));
      return true;
    }
    cl_val want = {0};
    if (!vtable_word(cx, inst->imm.a, &want)) return false;
    clx_set(cx, inst->res, 0, cl_icmp(cx->fb, CL_EQ, untag(cx, inst->args[0]), want));
    return true;
  }
  case MOP_IfaceDestroy: {
    const cl_val drop = cl_load(cx->fb, CL_I64, CL_NOTRAP, untag(cx, inst->args[0]), 0);
    (void)call_word(cx, drop, clx_get(cx, inst->args[0], 0), false);
    return true;
  }
  default: break;
  }
  *handled = false;
  return true;
}
