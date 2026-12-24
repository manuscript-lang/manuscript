/* compiler/emit/emit_call.c: calls (MIR, runtime, C struct by-value ABI) and frame slot allocation. */
#include "compiler/emit/emit_cx.h"

#include "abi/layout.h"
#include "base/alloc.h"
#include "compiler/mir/mir_c_abi.h"
#include <stdio.h>

#define SHARED_ARGS 32u

static void arg_slot_name(const EmitCx *cx, const MirInst *inst, char out[static 48], char prefix, uint32_t block,
                          uint32_t index, uint32_t arg) {
  if (arg < SHARED_ARGS && mir_call_temps_shared(cx->module, cx->func, inst)) snprintf(out, 48, "%%%c0_0_%u", (char)(prefix - 'a' + 'A'), arg);
  else snprintf(out, 48, "%%%c%u_%u_%u", prefix, block, index, arg);
}

/* ---- C scalar and struct by-value ABI ---- */

const char *emit_c_scalar_param_type(MirLeaf leaf) {
  switch (leaf) {
  case MIR_LEAF_N8: return "i8 signext";
  case MIR_LEAF_U8: case MIR_LEAF_I8: return "i8 zeroext";
  case MIR_LEAF_N16: return "i16 signext";
  case MIR_LEAF_U16: return "i16 zeroext";
  case MIR_LEAF_N32: case MIR_LEAF_U32: return "i32";
  case MIR_LEAF_F32: return "float";
  case MIR_LEAF_F64: return "double";
  case MIR_LEAF_PTR: return "ptr";
  default: return "i64";
  }
}

const char *emit_c_scalar_ret_type(MirLeaf leaf) {
  switch (leaf) {
  case MIR_LEAF_N8: return "signext i8";
  case MIR_LEAF_U8: case MIR_LEAF_I8: return "zeroext i8";
  case MIR_LEAF_N16: return "signext i16";
  case MIR_LEAF_U16: return "zeroext i16";
  case MIR_LEAF_N32: case MIR_LEAF_U32: return "i32";
  case MIR_LEAF_F32: return "float";
  case MIR_LEAF_F64: return "double";
  case MIR_LEAF_PTR: return "ptr";
  default: return "i64";
  }
}

bool emit_c_scalar_needs_conv(MirLeaf leaf) {
  return leaf != MIR_LEAF_I64 && leaf != MIR_LEAF_F64 && leaf != MIR_LEAF_PTR;
}

void emit_c_callback_widen(EmitCx *cx, MirValue val, MirLeaf leaf) {
  MsStrBuild *out = cx->out;
  switch (leaf) {
  case MIR_LEAF_I8: ms_strbuild_printf(out, "  %%v%u = icmp ne i8 %%cp%u, 0\n", val, val); break;
  case MIR_LEAF_N8: ms_strbuild_printf(out, "  %%v%u = sext i8 %%cp%u to i64\n", val, val); break;
  case MIR_LEAF_U8: ms_strbuild_printf(out, "  %%v%u = zext i8 %%cp%u to i64\n", val, val); break;
  case MIR_LEAF_N16: ms_strbuild_printf(out, "  %%v%u = sext i16 %%cp%u to i64\n", val, val); break;
  case MIR_LEAF_U16: ms_strbuild_printf(out, "  %%v%u = zext i16 %%cp%u to i64\n", val, val); break;
  case MIR_LEAF_N32: ms_strbuild_printf(out, "  %%v%u = sext i32 %%cp%u to i64\n", val, val); break;
  case MIR_LEAF_U32: ms_strbuild_printf(out, "  %%v%u = zext i32 %%cp%u to i64\n", val, val); break;
  case MIR_LEAF_F32: ms_strbuild_printf(out, "  %%v%u = fpext float %%cp%u to double\n", val, val); break;
  default: break;
  }
}

void emit_c_callback_param(EmitCx *cx, MsStrBuild *out, MirLeaf leaf, MirValue val, bool define, bool first) {
  ms_strbuild_printf(out, "%s%s", first ? "" : ", ", emit_c_scalar_param_type(leaf));
  if (!define) return;
  if (emit_c_scalar_needs_conv(leaf)) ms_strbuild_printf(out, " %%cp%u", val);
  else { ms_strbuild_append_byte(out, ' '); emit_name(cx, out, val, 0); }
}

void emit_c_callback_ret(EmitCx *cx, MirValue val, MirLeaf leaf) {
  MsStrBuild *out = cx->out;
  if (!emit_c_scalar_needs_conv(leaf)) {
    ms_strbuild_printf(out, "  ret %s %%v%u\n", emit_leaf_type(leaf), val);
    return;
  }
  const uint32_t n = cx->next++;
  const char *op = leaf == MIR_LEAF_I8 ? "zext i1 " : leaf == MIR_LEAF_F32 ? "fptrunc double " : "trunc i64 ";
  const char *to = leaf == MIR_LEAF_I8 ? "i8" : leaf == MIR_LEAF_F32 ? "float" : emit_leaf_kind(leaf)->mem;
  ms_strbuild_printf(out, "  %%cr%u = %s%%v%u to %s\n  ret %s %%cr%u\n", n, op, val, to, to, n);
}

static void emit_c_scalar_argument(EmitCx *cx, MsStrBuild *args, MirLeaf leaf, MirValue value, uint32_t leaf_idx, bool vararg) {
  const char *sep = ms_strbuild_length(args) > 0 ? ", " : "";
  if (vararg && leaf == MIR_LEAF_F32) leaf = MIR_LEAF_F64;
  const char *param_ty = emit_c_scalar_param_type(leaf);
  if (leaf == MIR_LEAF_I64 || leaf == MIR_LEAF_F64 || leaf == MIR_LEAF_PTR) {
    char name[40];
    emit_leaf_as(cx, leaf, value, leaf_idx, name, sizeof name);
    ms_strbuild_printf(args, "%s%s %s", sep, param_ty, name);
    return;
  }
  const uint32_t n = cx->next++;
  const char *op = leaf == MIR_LEAF_I8 ? "zext i1 " : leaf == MIR_LEAF_F32 ? "fptrunc double " : "trunc i64 ";
  const char *to = leaf == MIR_LEAF_I8 ? "i8" : leaf == MIR_LEAF_F32 ? "float" : emit_leaf_kind(leaf)->mem;
  ms_strbuild_printf(cx->out, "  %%ca%u = %s", n, op);
  emit_name(cx, cx->out, value, leaf_idx);
  ms_strbuild_printf(cx->out, " to %s\n", to);
  ms_strbuild_printf(args, "%s%s %%ca%u", sep, param_ty, n);
}

static const char *part_type(uint8_t kind) {
  static const char *const TYPES[] = {"i8", "i16", "i32", "i64", "float", "double"};
  return TYPES[kind];
}

static void fillers(MsStrBuild *out, const MirCSig *sig, bool value) {
  for (uint32_t pad = 0; pad < sig->free_ints + sig->free_floats; pad++)
    ms_strbuild_printf(out, "%s%s%s", ms_strbuild_length(out) > 0 ? ", " : "",
                       pad < sig->free_ints ? "i64" : "double", value ? " undef" : "");
}

static void result_type(MsStrBuild *out, EmitCx *cx, const MirExtern *def, const MirCArg *ret) {
  if (ret->pass == MIR_CPASS_PARTS) {
    if (ret->nparts == 1) { ms_strbuild_append_text(out, part_type(ret->parts[0].kind)); return; }
    ms_strbuild_append_byte(out, '{');
    for (uint32_t p = 0; p < ret->nparts; p++) ms_strbuild_printf(out, "%s%s", p == 0 ? " " : ", ", part_type(ret->parts[p].kind));
    ms_strbuild_append_text(out, " }");
    return;
  }
  const MsSpan leaves = emit_leaves(cx, def->ret);
  ms_strbuild_append_text(out, ret->pass == MIR_CPASS_SRET || leaves.len == 0 ? "void" : emit_leaf_kind(leaves.ptr[0])->mem);
}

static void emit_c_param_types(EmitCx *cx, const MirExtern *def, const MirCSig *sig, uint32_t limit, MsStrBuild *params) {
  bool first = true;
  if (sig->ret.pass == MIR_CPASS_SRET) {
    ms_strbuild_printf(params, "ptr sret([%u x i8]) align %u", sig->ret.size, sig->ret.align > 8 ? sig->ret.align : 8);
    first = false;
  }
  const uint32_t start = def->indirect ? 1u : 0u;
  const bool sysv_abi = mir_c_abi_host() == MIR_CABI_SYSV;
  bool any_mem = false;
  for (uint32_t p = start; p < limit; p++) any_mem |= sig->params[p].memory;
  uint32_t *order = ms_alloc(sizeof(uint32_t) * (limit + 1u));
  uint32_t operands = 0;
  if (def->variadic) {
    for (uint32_t p = start; p < limit; p++) order[operands++] = p;
  } else {
    operands = mir_c_operand_order(sig, limit, order);
  }
  for (uint32_t at = 0; at < operands; at++) {
    const uint32_t p = order[at];
    if (p == MIR_C_FILLERS) {
      if (any_mem) { fillers(params, sig, false); first = ms_strbuild_length(params) == 0; }
    } else if (sig->params[p].pass == MIR_CPASS_PARTS) {
      if (def->variadic && sig->params[p].memory) {
        if (sysv_abi) {
          const uint32_t align = sig->params[p].align > 8 ? sig->params[p].align : 8;
          ms_strbuild_printf(params, "%sptr byval([%u x i8]) align %u", first ? "" : ", ", sig->params[p].size, align);
        } else {
          ms_strbuild_printf(params, "%s[%u x %s]", first ? "" : ", ", sig->params[p].nparts,
                             part_type(sig->params[p].parts[0].kind));
        }
        first = false;
      } else {
        for (uint32_t part = 0; part < sig->params[p].nparts; part++, first = false)
          ms_strbuild_printf(params, "%s%s", first ? "" : ", ", part_type(sig->params[p].parts[part].kind));
      }
    } else if (sig->params[p].pass != MIR_CPASS_PLAIN) {
      ms_strbuild_printf(params, "%sptr", first ? "" : ", "); first = false;
    } else {
      const MirTy type = def->params[p].ty;
      const MsSpan leaves = emit_leaves(cx, type);
      const bool vararg = def->variadic && p >= def->nfixed;
      const char *sty = type == MIR_PTR || leaves.len == 0
                            ? "ptr"
                            : emit_c_scalar_param_type(vararg && leaves.ptr[0] == MIR_LEAF_F32 ? MIR_LEAF_F64 : leaves.ptr[0]);
      ms_strbuild_printf(params, "%s%s", first ? "" : ", ", sty);
      first = false;
    }
  }
  if (def->variadic) ms_strbuild_printf(params, "%s...", first ? "" : ", ");
  ms_free(order);
}

bool emit_c_declare(EmitCx *cx, const MirExtern *def) {
  MirCSig sig;
  if (!mir_c_sig(cx->layouts, def, &sig)) return false;
  MsStrBuild params = ms_strbuild_new();
  emit_c_param_types(cx, def, &sig, def->variadic ? def->nfixed : def->nparams, &params);
  ms_strbuild_append_text(cx->out, "declare ");
  result_type(cx->out, cx, def, &sig.ret);
  ms_strbuild_append_byte(cx->out, ' ');
  emit_symbol(cx->out, ms_names_span(&cx->module->names, def->name));
  ms_strbuild_printf(cx->out, "(%.*s)%s\n", (int)ms_strbuild_length(&params), (const char *)ms_strbuild_span(&params).ptr, def->noreturn ? " noreturn" : "");
  ms_strbuild_free(&params); mir_c_sig_free(&sig);
  return true;
}

static void store_c(EmitCx *cx, MirValue value, const char *area, uint32_t area_bytes) {
  ms_strbuild_printf(cx->out, "  store [%u x i8] zeroinitializer, ptr %s, align 8\n", area_bytes, area);
  const MsSpan leaves = emit_value_leaves(cx, value);
  uint32_t *offsets = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(cx->layouts, emit_value_type(cx, value), offsets);
  const bool saved = cx->unaligned;
  cx->unaligned = true;
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++)
    emit_store_leaf(cx, leaves.ptr[leaf], value, leaf, emit_address(cx, area, offsets[leaf]));
  cx->unaligned = saved;
  ms_free(offsets);
}

static void load_c(EmitCx *cx, MirValue value, const char *area) {
  const MsSpan leaves = emit_value_leaves(cx, value);
  uint32_t *offsets = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(cx->layouts, emit_value_type(cx, value), offsets);
  const bool saved = cx->unaligned;
  cx->unaligned = true;
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
    const EmitAddr src = emit_address(cx, area, offsets[leaf]);
    if (leaves.ptr[leaf] == MIR_LEAF_I8) {
      const uint32_t n = cx->next++;
      ms_strbuild_printf(cx->out, "  %%cl%u = load i8, ptr %s\n  ", n, src.text);
      emit_name(cx, cx->out, value, leaf);
      ms_strbuild_printf(cx->out, " = icmp ne i8 %%cl%u, 0\n", n);
    } else emit_load_leaf(cx, leaves.ptr[leaf], value, leaf, src);
  }
  cx->unaligned = saved;
  ms_free(offsets);
}

static bool result_casts(EmitCx *cx, MirValue res, MirLeaf raw) {
  return res != MIR_NONE && (raw == MIR_LEAF_PTR) != (emit_value_leaves(cx, res).ptr[0] == MIR_LEAF_PTR);
}

static void widen_rt_result(EmitCx *cx, MirValue res, MirLeaf raw) {
  const EmitLeafKind *kind = emit_leaf_kind(raw);
  if (kind->widen == EMIT_SAME) {
    char name[24];
    emit_text_name(name, sizeof name, "v", res, "r", MIR_NONE);
    emit_define_leaf(cx, res, 0, raw, ms_span_of_text(name));
    return;
  }
  if (kind->widen == EMIT_BOOL) { ms_strbuild_printf(cx->out, "  %%v%u = icmp ne i8 %%v%ur, 0\n", res, res); return; }
  const char *op = kind->widen == EMIT_SEXT ? "sext" : (kind->widen == EMIT_FPEXT ? "fpext" : "zext");
  ms_strbuild_printf(cx->out, "  %%v%u = %s %s %%v%ur to %s\n", res, op, kind->mem, res, kind->reg);
}

static void rt_argument(EmitCx *cx, MsStrBuild *args, MirTy type, MirValue value, const char *area, bool c_float) {
  const char *sep = ms_strbuild_length(args) > 0 ? ", " : "";
  if (!emit_rt_direct(cx, type)) {
    emit_store_value(cx, value, area);
    ms_strbuild_printf(args, "%sptr %s", sep, area);
    return;
  }
  if (type == MIR_PTR) {
    char address[40];
    emit_pointer(cx, value, address, sizeof address);
    ms_strbuild_printf(args, "%sptr %s", sep, address);
    return;
  }
  MsSpan leaves = emit_leaves(cx, type);
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
    sep = ms_strbuild_length(args) > 0 ? ", " : "";
    const char *reg_ty = emit_leaf_type(leaves.ptr[leaf]);
    if (leaves.ptr[leaf] == MIR_LEAF_F32 && c_float) {
      uint32_t n = cx->next++;
      ms_strbuild_printf(cx->out, "  %%fa%u = fptrunc double ", n);
      emit_name(cx, cx->out, value, leaf);
      ms_strbuild_append_text(cx->out, " to float\n");
      ms_strbuild_printf(args, "%sfloat %%fa%u", sep, n);
      continue;
    }
    bool is_bool = reg_ty[0] == 'i' && reg_ty[1] == '1' && reg_ty[2] == 0;
    char name[40];
    emit_leaf_as(cx, leaves.ptr[leaf], value, leaf, name, sizeof name);
    ms_strbuild_printf(args, "%s%s%s %s", sep, reg_ty, is_bool ? " zeroext" : "", name);
  }
}

static bool emit_c_call(EmitCx *cx, const MirInst *inst, uint32_t block, uint32_t index, bool *done) {
  const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
  MirCSig sig;
  *done = mir_c_sig(cx->layouts, def, &sig);
  if (!*done) return true;
  if (!mir_c_plain_ok(cx->layouts, def, &sig)) {
    cx->why = "C function with a struct and a parameter or result that is not a C value";
    mir_c_sig_free(&sig);
    return false;
  }
  MsStrBuild args = ms_strbuild_new();
  const char *result_area = "%R";
  if (sig.ret.pass == MIR_CPASS_SRET)
    ms_strbuild_printf(&args, "ptr sret([%u x i8]) align %u %s", sig.ret.size, sig.ret.align > 8 ? sig.ret.align : 8, result_area);
  char area[48];
  const uint32_t start = def->indirect ? 1u : 0u;
  const bool sysv_abi = mir_c_abi_host() == MIR_CABI_SYSV;
  uint32_t *order = ms_alloc(sizeof(uint32_t) * (inst->nargs + 1u));
  uint32_t operands = 0;
  if (def->variadic) {
    for (uint32_t p = start; p < inst->nargs; p++) order[operands++] = p;
  } else {
    operands = mir_c_operand_order(&sig, inst->nargs, order);
  }
  for (uint32_t at = 0; at < operands; at++) {
    const uint32_t arg = order[at];
    if (arg == MIR_C_FILLERS) { fillers(&args, &sig, true); continue; }
    arg_slot_name(cx, inst, area, 'p', block, index, arg);
    if (sig.params[arg].pass == MIR_CPASS_PLAIN) {
      const MirTy type = def->params[arg].ty;
      const MsSpan leaves = emit_leaves(cx, type);
      if (type == MIR_PTR || leaves.len == 0) rt_argument(cx, &args, type, inst->args[arg], area, !(def->variadic && arg >= def->nfixed));
      else emit_c_scalar_argument(cx, &args, leaves.ptr[0], inst->args[arg], 0, def->variadic && arg >= def->nfixed);
      continue;
    }
    store_c(cx, inst->args[arg], area, mir_c_area_bytes(&sig.params[arg]));
    if (sig.params[arg].pass == MIR_CPASS_PARTS) {
      if (def->variadic && sig.params[arg].memory) {
        if (sysv_abi) {
          const uint32_t align = sig.params[arg].align > 8 ? sig.params[arg].align : 8;
          ms_strbuild_printf(&args, "%sptr byval([%u x i8]) align %u %s", ms_strbuild_length(&args) > 0 ? ", " : "",
                             sig.params[arg].size, align, area);
        } else {
          const uint32_t n = cx->next++;
          const char *pty = part_type(sig.params[arg].parts[0].kind);
          ms_strbuild_printf(cx->out, "  %%cp%u = load [%u x %s], ptr %s, align 1\n", n, sig.params[arg].nparts, pty, area);
          ms_strbuild_printf(&args, "%s[%u x %s] %%cp%u", ms_strbuild_length(&args) > 0 ? ", " : "",
                             sig.params[arg].nparts, pty, n);
        }
      } else {
        for (uint32_t p = 0; p < sig.params[arg].nparts; p++) {
          const uint32_t n = cx->next++;
          const char *type = part_type(sig.params[arg].parts[p].kind);
          ms_strbuild_printf(cx->out, "  %%cp%u = load %s, ptr %s, align 1\n", n, type, emit_address(cx, area, sig.params[arg].parts[p].offset).text);
          ms_strbuild_printf(&args, "%s%s %%cp%u", ms_strbuild_length(&args) > 0 ? ", " : "", type, n);
        }
      }
    } else ms_strbuild_printf(&args, "%sptr %s", ms_strbuild_length(&args) > 0 ? ", " : "", area);
  }
  char callee[40];
  if (def->indirect) emit_pointer(cx, inst->args[0], callee, sizeof callee);
  const uint32_t number = cx->next++;
  const MsSpan leaves = emit_leaves(cx, def->ret);
  const EmitLeafKind *kind = sig.ret.pass == MIR_CPASS_PLAIN && leaves.len == 1 ? emit_leaf_kind(leaves.ptr[0]) : NULL;
  const bool narrow = kind != NULL && (!ms_span_equal(ms_span_of_text(kind->reg), ms_span_of_text(kind->mem)) || result_casts(cx, inst->res, leaves.ptr[0]));
  if (sig.ret.pass == MIR_CPASS_PARTS) ms_strbuild_printf(cx->out, "  %%cr%u = call ", number);
  else if (kind != NULL && inst->res != MIR_NONE) ms_strbuild_printf(cx->out, narrow ? "  %%v%ur = call " : "  %%v%u = call ", inst->res);
  else ms_strbuild_append_text(cx->out, "  call ");
  result_type(cx->out, cx, def, &sig.ret);
  ms_strbuild_append_byte(cx->out, ' ');
  if (def->variadic) {
    MsStrBuild fixed = ms_strbuild_new();
    emit_c_param_types(cx, def, &sig, def->nfixed, &fixed);
    ms_strbuild_printf(cx->out, "(%.*s) ", (int)ms_strbuild_length(&fixed), (const char *)ms_strbuild_span(&fixed).ptr);
    ms_strbuild_free(&fixed);
  }
  if (def->indirect) ms_strbuild_append_text(cx->out, callee);
  else emit_symbol(cx->out, ms_names_span(&cx->module->names, def->name));
  ms_strbuild_printf(cx->out, "(%.*s)\n", (int)ms_strbuild_length(&args), (const char *)ms_strbuild_span(&args).ptr);
  ms_strbuild_free(&args);
  if (narrow && inst->res != MIR_NONE) widen_rt_result(cx, inst->res, leaves.ptr[0]);
  if (sig.ret.pass == MIR_CPASS_PARTS) {
    for (uint32_t p = 0; p < sig.ret.nparts; p++) {
      const char *type = part_type(sig.ret.parts[p].kind);
      const EmitAddr at = emit_address(cx, result_area, sig.ret.parts[p].offset);
      if (sig.ret.nparts == 1) ms_strbuild_printf(cx->out, "  store %s %%cr%u, ptr %s, align 1\n", type, number, at.text);
      else {
        const uint32_t field = cx->next++;
        ms_strbuild_printf(cx->out, "  %%cf%u = extractvalue ", field);
        result_type(cx->out, cx, NULL, &sig.ret);
        ms_strbuild_printf(cx->out, " %%cr%u, %u\n  store %s %%cf%u, ptr %s, align 1\n", number, p, type, field, at.text);
      }
    }
  }
  if ((sig.ret.pass == MIR_CPASS_PARTS || sig.ret.pass == MIR_CPASS_SRET) && inst->res != MIR_NONE) load_c(cx, inst->res, result_area);
  ms_free(order); mir_c_sig_free(&sig);
  return true;
}

/* ---- frame slots ---- */

void emit_frame_slots(EmitCx *cx) {
  const MirFunc *func = cx->func;
  uint32_t shared_x[SHARED_ARGS] = {0}, shared_p[SHARED_ARGS] = {0}, result_area = 0;
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t index = 0; index < data->insts.len; index++) {
      const MirInst *inst = &data->insts.ptr[index];
      switch ((MirOp)inst->op) {
      case MOP_Slot:
        ms_strbuild_printf(cx->out, "  %%s%u = alloca [%u x i8], align %u\n", inst->res,
                           inst->imm.tag == MI_INT ? (uint32_t)inst->imm.i : mir_slot_bytes(cx->layouts, inst->imm.a),
                           inst->imm.tag == MI_INT ? 16u : 8u);
        break;
      case MOP_Call: {
        const bool share = mir_call_temps_shared(cx->module, func, inst);
        if (!mir_call_ext(inst)) {
          if (inst->res != MIR_NONE && emit_value_leaves(cx, inst->res).len > 1) {
            const uint32_t b = mir_slot_bytes(cx->layouts, emit_value_type(cx, inst->res));
            if (b > result_area) result_area = b;
          }
          for (uint32_t arg = 0; arg < inst->nargs; arg++) {
            MirTy type = emit_value_type(cx, inst->args[arg]);
            if (!emit_is_indirect(cx, type)) continue;
            const uint32_t b = mir_slot_bytes(cx->layouts, type);
            if (share && arg < SHARED_ARGS) { if (b > shared_x[arg]) shared_x[arg] = b; }
            else ms_strbuild_printf(cx->out, "  %%x%u_%u_%u = alloca [%u x i8], align 8\n", block, index, arg, b);
          }
          break;
        }
        const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
        for (uint32_t arg = def->indirect ? 1u : 0u; arg < inst->nargs; arg++) {
          const uint32_t c_bytes = mir_c_slot_bytes(cx->layouts, def, arg);
          if (c_bytes == 0 && emit_rt_direct(cx, def->params[arg].ty)) continue;
          const uint32_t slot = mir_slot_bytes(cx->layouts, def->params[arg].ty), b = c_bytes > slot ? c_bytes : slot;
          if (share && arg < SHARED_ARGS) { if (b > shared_p[arg]) shared_p[arg] = b; }
          else ms_strbuild_printf(cx->out, "  %%p%u_%u_%u = alloca [%u x i8], align 8\n", block, index, arg, b);
        }
        const uint32_t c_res = mir_c_slot_bytes(cx->layouts, def, UINT32_MAX);
        uint32_t res_b = c_res != 0 ? c_res
                       : !emit_rt_direct(cx, def->ret) ? mir_slot_bytes(cx->layouts, def->ret)
                       : emit_rt_scalar_option(cx, def->ret) ? 8 : 0;
        if (res_b > result_area) result_area = res_b;
        break;
      }
      case MOP_IfaceNew:
        if (mir_iface_is_borrow(inst) && cx->borrowed != NULL && cx->borrowed[inst->res])
          ms_strbuild_printf(cx->out, "  %%i%u_%u = alloca [%u x i8], align 8\n", block, index, mir_slot_bytes(cx->layouts, emit_value_type(cx, inst->args[0])));
        break;
      case MOP_Leaf:
        if (inst->imm.a == MWD_DATA && emit_value_type(cx, inst->args[0]) == MIR_STR)
          ms_strbuild_printf(cx->out, "  %%y%u_%u = alloca [%u x i8], align 8\n", block, index, STR_DATA_BYTES);
        break;
      case MOP_PtrOf: {
        const MirValue value = inst->args[0];
        bool is_indirect_param = false;
        for (uint32_t p = 0; p < func->nparams; p++) {
          if (func->blocks.ptr[0].params.ptr[p].value == value && emit_is_indirect(cx, func->params[p].ty)) {
            is_indirect_param = true;
            break;
          }
        }
        if (!is_indirect_param)
          ms_strbuild_printf(cx->out, "  %%po%u = alloca [%u x i8], align 8\n", inst->res,
                             mir_type_mem(cx->layouts, emit_value_type(cx, value)).size);
        break;
      }
      default: break;
      }
    }
  }
  if (result_area != 0) ms_strbuild_printf(cx->out, "  %%R = alloca [%u x i8], align 8\n", result_area);
  for (uint32_t arg = 0; arg < SHARED_ARGS; arg++) {
    if (shared_x[arg] != 0) ms_strbuild_printf(cx->out, "  %%X0_0_%u = alloca [%u x i8], align 8\n", arg, shared_x[arg]);
    if (shared_p[arg] != 0) ms_strbuild_printf(cx->out, "  %%P0_0_%u = alloca [%u x i8], align 8\n", arg, shared_p[arg]);
  }
}

/* ---- MIR, runtime, string-clone, and unwinding calls ---- */

void emit_call_to(EmitCx *cx, const MirInst *inst, const char *callee, const char *lead) {
  uint32_t block = cx->cur_block, index = cx->cur_index;
  MsStrBuild *out = cx->out;
  char slot[48];
  for (uint32_t arg = 0; arg < inst->nargs; arg++) {
    if (emit_is_indirect(cx, emit_value_type(cx, inst->args[arg]))) {
      arg_slot_name(cx, inst, slot, 'x', block, index, arg);
      emit_store_value(cx, inst->args[arg], slot);
    }
  }
  uint32_t result_leaves = inst->res == MIR_NONE ? 0 : (uint32_t)emit_value_leaves(cx, inst->res).len;
  if (result_leaves == 1) ms_strbuild_printf(out, "  %%v%u = call %s ", inst->res, emit_value_register_type(cx, inst->res));
  else ms_strbuild_append_text(out, "  call void ");
  if (callee != NULL) ms_strbuild_append_text(out, callee); else emit_function_symbol(cx, inst->imm.a);
  ms_strbuild_append_byte(out, '(');
  bool first = true;
  if (result_leaves > 1) { ms_strbuild_append_text(out, "ptr %R"); first = false; }
  if (lead != NULL) { ms_strbuild_printf(out, "%s%s", first ? "" : ", ", lead); first = false; }
  for (uint32_t arg = lead != NULL ? 1 : 0; arg < inst->nargs; arg++) {
    MirTy type = emit_value_type(cx, inst->args[arg]);
    if (emit_is_indirect(cx, type)) {
      arg_slot_name(cx, inst, slot, 'x', block, index, arg);
      ms_strbuild_printf(out, "%sptr %s", first ? "" : ", ", slot);
      first = false;
      continue;
    }
    MsSpan leaves = emit_leaves(cx, type);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++, first = false) {
      ms_strbuild_printf(out, "%s%s ", first ? "" : ", ", emit_leaf_type(leaves.ptr[leaf]));
      emit_name(cx, out, inst->args[arg], leaf);
    }
  }
  ms_strbuild_append_text(out, ")\n");
  if (result_leaves > 1) emit_leaves_at(cx, inst->res, "%R", EMIT_LOAD);
}

void emit_unwinding_address(EmitCx *cx) {
  ms_strbuild_printf(cx->out,
                     "  %%ubf = call ptr @llvm.frameaddress.p0(i32 0)\n  %%ubs = ptrtoint ptr %%ubf to i64\n"
                     "  %%ubo = call i64 asm \"\", \"=r,0\"(i64 %%ubs) nounwind memory(none)\n"
                     "  %%ubm = and i64 %%ubo, %lld\n  %%ubc = add i64 %%ubm, %lld\n"
                     "  %%ubhp = inttoptr i64 %%ubc to ptr\n  %%ubh = load ptr, ptr %%ubhp, !invariant.load !%d\n"
                     "  %%ubp = getelementptr i8, ptr %%ubh, i64 %d\n",
                     -(long long)MS_STACK_REGION, (long long)(MS_STACK_REGION - MS_STACK_CELL_HDR),
                     EMIT_METADATA_EMPTY, MS_HDR_UNWINDING);
}

void emit_assume_unwinding(EmitCx *cx) {
  const uint32_t n = cx->next++;
  if (cx->unwind_byte) {
    ms_strbuild_printf(cx->out, "  %%us%u = load i8, ptr %%ubp, !tbaa !%d\n  %%uw%u = icmp ne i8 %%us%u, 0\n  call void @llvm.assume(i1 %%uw%u)\n",
                       n, EMIT_TBAA_FLAG_TAG, n, n, n);
    return;
  }
  ms_strbuild_printf(cx->out,
                     "  %%usf%u = call ptr @llvm.frameaddress.p0(i32 0)\n  %%uss%u = ptrtoint ptr %%usf%u to i64\n"
                     "  %%uso%u = call i64 asm \"\", \"=r,0\"(i64 %%uss%u) nounwind memory(none)\n"
                     "  %%usm%u = and i64 %%uso%u, %lld\n  %%usc%u = add i64 %%usm%u, %lld\n"
                     "  %%ushp%u = inttoptr i64 %%usc%u to ptr\n  %%ush%u = load ptr, ptr %%ushp%u, !invariant.load !%d\n"
                     "  %%usp%u = getelementptr i8, ptr %%ush%u, i64 %d\n"
                     "  %%us%u = load i8, ptr %%usp%u, !tbaa !%d\n  %%uw%u = icmp ne i8 %%us%u, 0\n  call void @llvm.assume(i1 %%uw%u)\n",
                     n, n, n, n, n, n, n, -(long long)MS_STACK_REGION, n, n, (long long)(MS_STACK_REGION - MS_STACK_CELL_HDR),
                     n, n, n, n, EMIT_METADATA_EMPTY, n, n, MS_HDR_UNWINDING, n, n, EMIT_TBAA_FLAG_TAG, n, n, n);
}

static bool call_runtime(EmitCx *cx, const MirInst *inst, uint32_t block, uint32_t index) {
  const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
  if (def->role == MR_UNWINDING && inst->res != MIR_NONE) {
    const uint32_t n = cx->next++;
    ms_strbuild_printf(cx->out, "  %%u%u = load i8, ptr %%ubp, !tbaa !%d\n  %%v%u = icmp ne i8 %%u%u, 0\n", n, EMIT_TBAA_FLAG_TAG, inst->res, n);
    return true;
  }
  bool done = false;
  const bool ok = emit_c_call(cx, inst, block, index, &done);
  if (done) return ok;
  MsStrBuild args = ms_strbuild_new();
  char area[48], callee[40];
  bool is_c = emit_extern_is_c(cx, def);
  for (uint32_t arg = def->indirect ? 1 : 0; arg < inst->nargs; arg++) {
    const MirTy param_ty = def->params[arg].ty;
    if (def->c_abi && param_ty != MIR_PTR && emit_rt_direct(cx, param_ty) && emit_leaves(cx, param_ty).len == 1) {
      emit_c_scalar_argument(cx, &args, emit_leaves(cx, param_ty).ptr[0], inst->args[arg], 0, def->variadic && arg >= def->nfixed);
      continue;
    }
    arg_slot_name(cx, inst, area, 'p', block, index, arg);
    rt_argument(cx, &args, param_ty, inst->args[arg], area, is_c && !(def->variadic && arg >= def->nfixed));
  }
  MsSpan result = emit_leaves(cx, def->ret);
  bool direct = emit_rt_direct(cx, def->ret), option = direct && emit_rt_scalar_option(cx, def->ret);
  if (direct && result.len > 1 && !option) { cx->why = "runtime result of several scalars"; ms_strbuild_free(&args); return false; }
  if (!direct || option) ms_strbuild_printf(&args, "%sptr %%R", ms_strbuild_length(&args) > 0 ? ", " : "");
  if (option) {
    const uint32_t flag = cx->next++;
    ms_strbuild_printf(cx->out, "  %%l%u = call i8 ", flag);
    emit_symbol(cx->out, ms_names_span(&cx->module->names, def->name));
    ms_strbuild_printf(cx->out, "(%.*s)\n", (int)ms_strbuild_length(&args), (const char *)ms_strbuild_span(&args).ptr);
    if (inst->res != MIR_NONE) {
      ms_strbuild_append_text(cx->out, "  ");
      emit_name(cx, cx->out, inst->res, 0);
      ms_strbuild_printf(cx->out, " = trunc i8 %%l%u to i1\n", flag);
      emit_load_leaf(cx, emit_value_leaves(cx, inst->res).ptr[1], inst->res, 1, emit_address(cx, "%R", 0));
    }
    ms_strbuild_free(&args);
    return true;
  }
  if (def->indirect) emit_pointer(cx, inst->args[0], callee, sizeof callee);
  const EmitLeafKind *kind = direct && result.len == 1 ? emit_leaf_kind(result.ptr[0]) : NULL;
  bool rt_float = kind != NULL && kind->widen == EMIT_FPEXT && !is_c;
  bool narrow = kind != NULL && ((!ms_span_equal(ms_span_of_text(kind->reg), ms_span_of_text(kind->mem)) && !rt_float) ||
                                 result_casts(cx, inst->res, result.ptr[0]));
  if (narrow && inst->res != MIR_NONE) ms_strbuild_printf(cx->out, "  %%v%ur = call %s ", inst->res, kind->mem);
  else if (kind != NULL && inst->res != MIR_NONE) ms_strbuild_printf(cx->out, "  %%v%u = call %s ", inst->res, kind->reg);
  else if (narrow) ms_strbuild_printf(cx->out, "  call %s ", kind->mem);
  else if (kind != NULL) ms_strbuild_printf(cx->out, "  call %s ", kind->reg);
  else ms_strbuild_append_text(cx->out, "  call void ");
  if (def->variadic) {
    MsStrBuild fixed = ms_strbuild_new();
    const bool none = emit_extern_param_types(cx, def, def->nfixed, &fixed);
    ms_strbuild_printf(cx->out, "(%.*s%s...) ", (int)ms_strbuild_length(&fixed), (const char *)ms_strbuild_span(&fixed).ptr, none ? "" : ", ");
    ms_strbuild_free(&fixed);
  }
  if (def->indirect) ms_strbuild_append_text(cx->out, callee);
  else emit_symbol(cx->out, ms_names_span(&cx->module->names, def->name));
  const MirBlockData *home = &cx->func->blocks.ptr[block];
  const bool ends_block = (index + 1 == home->insts.len && home->term.kind == MT_UNREACHABLE) || def->role == MR_POSTS_FAULT;
  ms_strbuild_printf(cx->out, "(%.*s)%s\n", (int)ms_strbuild_length(&args), (const char *)ms_strbuild_span(&args).ptr, ends_block ? " nomerge" : "");
  if (narrow && inst->res != MIR_NONE) widen_rt_result(cx, inst->res, result.ptr[0]);
  if (!direct && inst->res != MIR_NONE) emit_leaves_at(cx, inst->res, "%R", EMIT_LOAD);
  ms_strbuild_free(&args);
  return true;
}

static bool call_string_clone(EmitCx *cx, const MirInst *inst) {
  MsStrBuild *out = cx->out;
  const uint32_t n = cx->next++, prev_part = cx->cur_part, next_part = ++cx->cur_part;
  const MirValue arg = inst->args[0], res = inst->res;
  char area[48];
  arg_slot_name(cx, inst, area, 'p', cx->cur_block, cx->cur_index, 0);
  ms_strbuild_printf(out, "  %%sc%ut = lshr i64 %%v%u.1, %d\n  %%sc%ud = sub i64 %%sc%ut, 1\n"
                          "  %%sc%uf = icmp ult i64 %%sc%ud, 2\n  br i1 %%sc%uf, label %%",
                     n, arg, MS_STRING_TAG_SHIFT, n, n, n, n, n);
  emit_label(out, cx->cur_block, next_part);
  ms_strbuild_printf(out, ", label %%sc%u\nsc%u:\n  store i64 %%v%u, ptr %s\n"
                          "  %%sc%ua = getelementptr i8, ptr %s, i64 8\n  store i64 %%v%u.1, ptr %%sc%ua\n"
                          "  call void @\"msrt_string_clone\"(ptr %s, ptr %%R)\n  %%sc%uw = load i64, ptr %%R\n"
                          "  %%sc%ur = getelementptr i8, ptr %%R, i64 8\n  %%sc%uh = load i64, ptr %%sc%ur\n  br label %%",
                     n, n, arg, area, n, area, arg, n, area, n, n, n, n);
  emit_label(out, cx->cur_block, next_part);
  ms_strbuild_append_byte(out, '\n');
  emit_label(out, cx->cur_block, next_part);
  ms_strbuild_printf(out, ":\n  %%v%u = phi i64 [ %%v%u, %%", res, arg);
  emit_label(out, cx->cur_block, prev_part);
  ms_strbuild_printf(out, " ], [ %%sc%uw, %%sc%u ]\n  %%v%u.1 = phi i64 [ %%v%u.1, %%", n, n, res, arg);
  emit_label(out, cx->cur_block, prev_part);
  ms_strbuild_printf(out, " ], [ %%sc%uh, %%sc%u ]\n", n, n);
  return true;
}

bool emit_call_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  if (mir_call_fn(inst)) {
    if (inst->nargs > 0 && cx->module->funcs.ptr[inst->imm.a].kind == MFK_CLOSURE &&
        mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]))->kind == MK_FN) {
      char env[32], lead[48];
      emit_pointer(cx, inst->args[0], env, sizeof env);
      snprintf(lead, sizeof lead, "ptr %s", env);
      emit_call_to(cx, inst, NULL, lead);
      return true;
    }
    emit_call_to(cx, inst, NULL, NULL);
    return true;
  }
  if (mir_call_ext(inst)) {
    const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
    if (inst->res != MIR_NONE && inst->nargs == 1 && ms_span_is_text(ms_names_span(&cx->module->names, def->name), "msrt_string_clone"))
      return call_string_clone(cx, inst);
    return call_runtime(cx, inst, cx->cur_block, cx->cur_index);
  }
  *handled = false;
  return true;
}
