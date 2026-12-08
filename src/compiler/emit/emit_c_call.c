/* Owns calls of C functions that pass or return a C struct by value: the struct is copied into its C layout in the
 * call's frame slot and passed as the parts or the address mir_c_classify gives, in the order MirCSig describes; a
 * struct result comes back in parts or through a hidden pointer and is read leaf by leaf from the result area. */
#include "compiler/emit/emit_cx.h"

#include "base/alloc.h"
#include "compiler/mir/mir_c_abi.h"

uint32_t emit_c_slot_bytes(EmitCx *cx, const MirExtern *def, uint32_t param) {
  return mir_c_slot_bytes(cx->layouts, def, param);
}

const char *emit_c_scalar_param_type(MirLeaf leaf) {
  switch (leaf) {
  case MIR_LEAF_N8:
    return "i8 signext";
  case MIR_LEAF_U8:
  case MIR_LEAF_I8:
    return "i8 zeroext";
  case MIR_LEAF_N16:
    return "i16 signext";
  case MIR_LEAF_U16:
    return "i16 zeroext";
  case MIR_LEAF_N32:
  case MIR_LEAF_U32:
    return "i32";
  case MIR_LEAF_F32:
    return "float";
  case MIR_LEAF_F64:
    return "double";
  default:
    return "i64";
  }
}

void emit_c_scalar_argument(EmitCx *cx, MsStrBuild *args, MirLeaf leaf, MirValue value, uint32_t leaf_idx) {
  const char *separator = ms_strbuild_length(args) > 0 ? ", " : "";
  const char *param_ty = emit_c_scalar_param_type(leaf);
  if (leaf == MIR_LEAF_I64 || leaf == MIR_LEAF_F64) {
    ms_strbuild_printf(args, "%s%s ", separator, param_ty);
    emit_name(cx, args, value, leaf_idx);
    return;
  }
  const uint32_t number = cx->next++;
  if (leaf == MIR_LEAF_I8) {
    ms_strbuild_printf(cx->out, "  %%ca%u = zext i1 ", number);
    emit_name(cx, cx->out, value, leaf_idx);
    ms_strbuild_append_text(cx->out, " to i8\n");
  } else if (leaf == MIR_LEAF_F32) {
    ms_strbuild_printf(cx->out, "  %%ca%u = fptrunc double ", number);
    emit_name(cx, cx->out, value, leaf_idx);
    ms_strbuild_append_text(cx->out, " to float\n");
  } else {
    const char *mem = emit_leaf_kind(leaf)->mem;
    ms_strbuild_printf(cx->out, "  %%ca%u = trunc i64 ", number);
    emit_name(cx, cx->out, value, leaf_idx);
    ms_strbuild_printf(cx->out, " to %s\n", mem);
  }
  ms_strbuild_printf(args, "%s%s %%ca%u", separator, param_ty, number);
}

static const char *part_type(uint8_t kind) {
  static const char *const TYPES[] = {"i8", "i16", "i32", "i64", "float", "double"};
  return TYPES[kind];
}

static uint32_t align_of(const MirCArg *arg) {
  return arg->align > 8 ? arg->align : 8;
}

/* One unused filler per register `sig` leaves free, typed and, in a call (`value`), valued. */
static void fillers(MsStrBuild *out, const MirCSig *sig, bool value) {
  for (uint32_t pad = 0; pad < sig->free_ints + sig->free_floats; pad++) {
    ms_strbuild_printf(out, "%s%s%s", ms_strbuild_length(out) > 0 ? ", " : "", pad < sig->free_ints ? "i64" : "double",
                       value ? " undef" : "");
  }
}

/* The parameter types an argument classified as `arg` adds to the signature; `first` says none is written yet. */
static void param_types(MsStrBuild *out, const MirCArg *arg, bool *first) {
  switch ((MirCPass)arg->pass) {
  case MIR_CPASS_PARTS:
    for (uint32_t part = 0; part < arg->nparts; part++) {
      ms_strbuild_printf(out, "%s%s", *first ? "" : ", ", part_type(arg->parts[part].kind));
      *first = false;
    }
    return;
  case MIR_CPASS_ADDRESS:
  case MIR_CPASS_SRET:
  case MIR_CPASS_PLAIN:
    ms_strbuild_printf(out, "%sptr", *first ? "" : ", ");
    break;
  }
  *first = false;
}

/* The result type: the parts as one register or a literal struct of them, or void. */
static void result_type(MsStrBuild *out, EmitCx *cx, const MirExtern *def, const MirCArg *ret) {
  if (ret->pass == MIR_CPASS_PARTS) {
    if (ret->nparts == 1) {
      ms_strbuild_append_text(out, part_type(ret->parts[0].kind));
      return;
    }
    ms_strbuild_append_byte(out, '{');
    for (uint32_t part = 0; part < ret->nparts; part++) {
      ms_strbuild_printf(out, "%s%s", part == 0 ? " " : ", ", part_type(ret->parts[part].kind));
    }
    ms_strbuild_append_text(out, " }");
    return;
  }
  const MsSpan leaves = emit_leaves(cx, def->ret);
  if (ret->pass == MIR_CPASS_SRET || leaves.len == 0) {
    ms_strbuild_append_text(out, "void");
    return;
  }
  ms_strbuild_append_text(out, emit_leaf_kind(leaves.ptr[0])->mem);
}

bool emit_c_declare(EmitCx *cx, const MirExtern *def) {
  MirCSig sig;
  if (!mir_c_sig(cx->layouts, def, &sig)) {
    return false;
  }
  MsStrBuild params = ms_strbuild_new();
  MsStrBuild *out = &params;
  bool first = true;
  if (sig.ret.pass == MIR_CPASS_SRET) {
    ms_strbuild_printf(out, "ptr sret([%u x i8]) align %u", sig.ret.size, align_of(&sig.ret));
    first = false;
  }
  uint32_t *order = ms_alloc(sizeof(uint32_t) * (def->nparams + 1u));
  const uint32_t operands = mir_c_operand_order(&sig, def->nparams, order);
  for (uint32_t at = 0; at < operands; at++) {
    const uint32_t param = order[at];
    if (param == MIR_C_FILLERS) {
      fillers(out, &sig, false);
      first = ms_strbuild_length(out) == 0;
      continue;
    }
    if (sig.params[param].pass != MIR_CPASS_PLAIN) {
      param_types(out, &sig.params[param], &first);
      continue;
    }
    const MirTy type = def->params[param].ty;
    const MsSpan leaves = emit_leaves(cx, type);
    const char *reg = type == MIR_PTR || leaves.len == 0 ? "ptr" : emit_c_scalar_param_type(leaves.ptr[0]);
    ms_strbuild_printf(out, "%s%s", first ? "" : ", ", reg);
    first = false;
  }
  ms_strbuild_append_text(cx->out, "declare ");
  result_type(cx->out, cx, def, &sig.ret);
  ms_strbuild_append_byte(cx->out, ' ');
  emit_symbol(cx->out, ms_names_span(&cx->module->names, def->name));
  ms_strbuild_printf(cx->out, "(%.*s)%s\n", (int)ms_strbuild_length(out), (const char *)ms_strbuild_span(out).ptr,
                     def->noreturn ? " noreturn" : "");
  ms_strbuild_free(&params);
  ms_free(order);
  mir_c_sig_free(&sig);
  return true;
}

/* Copies the leaves of `value` into its C layout at `area`, zeroing padding and tail bytes first: from its held cell
 * when it lives in memory, else from its registers. */
static void store_c(EmitCx *cx, MirValue value, const char *area, uint32_t area_bytes) {
  ms_strbuild_printf(cx->out, "  store [%u x i8] zeroinitializer, ptr %s, align 8\n", area_bytes, area);
  const MsSpan leaves = emit_value_leaves(cx, value);
  uint32_t *offsets = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(cx->layouts, emit_value_type(cx, value), offsets);
  char cell[48];
  if (emit_wide_address(cx, value, cell, sizeof cell)) {
    uint32_t *from = emit_leaf_offsets(cx, value);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      const char *mem = emit_leaf_kind(leaves.ptr[leaf])->mem;
      const EmitAddr source = emit_address(cx, cell, from[leaf]);
      const uint32_t number = cx->next++;
      ms_strbuild_printf(cx->out, "  %%cs%u = load %s, ptr %s\n", number, mem, source.text);
      const EmitAddr target = emit_address(cx, area, offsets[leaf]);
      ms_strbuild_printf(cx->out, "  store %s %%cs%u, ptr %s\n", mem, number, target.text);
    }
    ms_free(from);
  } else {
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      emit_store_leaf(cx, leaves.ptr[leaf], value, leaf, emit_address(cx, area, offsets[leaf]));
    }
  }
  ms_free(offsets);
}

/* Reads the result `value` from its C layout at `area`: into its held cell, or into its registers. C `_Bool` bytes are
 * normalized with `!= 0`. */
static void load_c(EmitCx *cx, MirValue value, const char *area) {
  const MsSpan leaves = emit_value_leaves(cx, value);
  uint32_t *offsets = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(cx->layouts, emit_value_type(cx, value), offsets);
  char cell[48];
  if (emit_wide_result(cx, value, cell, sizeof cell)) {
    uint32_t *to = emit_leaf_offsets(cx, value);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      const char *mem = emit_leaf_kind(leaves.ptr[leaf])->mem;
      const EmitAddr source = emit_address(cx, area, offsets[leaf]);
      const uint32_t number = cx->next++;
      ms_strbuild_printf(cx->out, "  %%cl%u = load %s, ptr %s\n", number, mem, source.text);
      const EmitAddr target = emit_address(cx, cell, to[leaf]);
      if (leaves.ptr[leaf] == MIR_LEAF_I8) {
        const uint32_t cmp = cx->next++;
        const uint32_t norm = cx->next++;
        ms_strbuild_printf(cx->out, "  %%cl%u = icmp ne i8 %%cl%u, 0\n  %%cl%u = zext i1 %%cl%u to i8\n"
                                    "  store i8 %%cl%u, ptr %s\n",
                           cmp, number, norm, cmp, norm, target.text);
      } else {
        ms_strbuild_printf(cx->out, "  store %s %%cl%u, ptr %s\n", mem, number, target.text);
      }
    }
    ms_free(to);
  } else {
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      const EmitAddr source = emit_address(cx, area, offsets[leaf]);
      if (leaves.ptr[leaf] == MIR_LEAF_I8) {
        const uint32_t number = cx->next++;
        ms_strbuild_printf(cx->out, "  %%cl%u = load i8, ptr %s\n  ", number, source.text);
        emit_name(cx, cx->out, value, leaf);
        ms_strbuild_printf(cx->out, " = icmp ne i8 %%cl%u, 0\n", number);
      } else {
        emit_load_leaf(cx, leaves.ptr[leaf], value, leaf, source);
      }
    }
  }
  ms_free(offsets);
}

/* Appends the arguments of a struct classified as `arg`, whose copy is at `area`. */
static void struct_argument(EmitCx *cx, MsStrBuild *args, const MirCArg *arg, const char *area) {
  const char *separator = ms_strbuild_length(args) > 0 ? ", " : "";
  switch ((MirCPass)arg->pass) {
  case MIR_CPASS_PARTS:
    for (uint32_t part = 0; part < arg->nparts; part++) {
      const EmitAddr at = emit_address(cx, area, arg->parts[part].offset);
      const uint32_t number = cx->next++;
      const char *type = part_type(arg->parts[part].kind);
      ms_strbuild_printf(cx->out, "  %%cp%u = load %s, ptr %s, align 1\n", number, type, at.text);
      ms_strbuild_printf(args, "%s%s %%cp%u", ms_strbuild_length(args) > 0 ? ", " : "", type, number);
    }
    return;
  case MIR_CPASS_ADDRESS:
  case MIR_CPASS_SRET:
  case MIR_CPASS_PLAIN:
    ms_strbuild_printf(args, "%sptr %s", separator, area);
    return;
  }
}

/* Stores the returned parts `%cr<number>` into the result area. */
static void store_parts(EmitCx *cx, const MirCArg *ret, uint32_t number, const char *area) {
  for (uint32_t part = 0; part < ret->nparts; part++) {
    const char *type = part_type(ret->parts[part].kind);
    const EmitAddr at = emit_address(cx, area, ret->parts[part].offset);
    if (ret->nparts == 1) {
      ms_strbuild_printf(cx->out, "  store %s %%cr%u, ptr %s, align 1\n", type, number, at.text);
      continue;
    }
    const uint32_t field = cx->next++;
    ms_strbuild_printf(cx->out, "  %%cf%u = extractvalue ", field);
    result_type(cx->out, cx, NULL, ret);
    ms_strbuild_printf(cx->out, " %%cr%u, %u\n  store %s %%cf%u, ptr %s, align 1\n", number, part, type, field, at.text);
  }
}

bool emit_c_call(EmitCx *cx, const MirInst *inst, uint32_t block, uint32_t index, bool *done) {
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
  MsStrBuild args = ms_strbuild_new();
  const char *result_area = "%R"; /* the area every call shares */
  if (sig.ret.pass == MIR_CPASS_SRET) {
    ms_strbuild_printf(&args, "ptr sret([%u x i8]) align %u %s", sig.ret.size, align_of(&sig.ret), result_area);
  }
  char area[48];
  uint32_t *order = ms_alloc(sizeof(uint32_t) * (inst->nargs + 1u));
  const uint32_t operands = mir_c_operand_order(&sig, inst->nargs, order);
  for (uint32_t at = 0; at < operands; at++) {
    const uint32_t arg = order[at];
    if (arg == MIR_C_FILLERS) {
      fillers(&args, &sig, true);
      continue;
    }
    emit_arg_slot_name(cx, inst, area, 'p', block, index, arg);
    if (sig.params[arg].pass == MIR_CPASS_PLAIN) {
      const MirTy type = def->params[arg].ty;
      const MsSpan leaves = emit_leaves(cx, type);
      const bool vararg = def->variadic && arg >= def->nfixed;
      if (type == MIR_PTR || leaves.len == 0 || (vararg && leaves.ptr[0] == MIR_LEAF_F32)) {
        emit_rt_argument(cx, &args, type, inst->args[arg], area, !vararg);
      } else {
        emit_c_scalar_argument(cx, &args, leaves.ptr[0], inst->args[arg], 0);
      }
      continue;
    }
    store_c(cx, inst->args[arg], area, mir_c_area_bytes(&sig.params[arg]));
    struct_argument(cx, &args, &sig.params[arg], area);
  }
  const uint32_t number = cx->next++;
  const MsSpan leaves = emit_leaves(cx, def->ret);
  const EmitLeafKind *kind = sig.ret.pass == MIR_CPASS_PLAIN && leaves.len == 1 ? emit_leaf_kind(leaves.ptr[0]) : NULL;
  const bool narrow = kind != NULL && !ms_span_equal(ms_span_of_text(kind->reg), ms_span_of_text(kind->mem));
  if (sig.ret.pass == MIR_CPASS_PARTS) {
    ms_strbuild_printf(cx->out, "  %%cr%u = call ", number);
  } else if (kind != NULL && inst->res != MIR_NONE) {
    ms_strbuild_printf(cx->out, narrow ? "  %%v%ur = call " : "  %%v%u = call ", inst->res);
  } else {
    ms_strbuild_append_text(cx->out, "  call ");
  }
  result_type(cx->out, cx, def, &sig.ret);
  ms_strbuild_append_byte(cx->out, ' ');
  emit_symbol(cx->out, ms_names_span(&cx->module->names, def->name));
  ms_strbuild_printf(cx->out, "(%.*s)\n", (int)ms_strbuild_length(&args), (const char *)ms_strbuild_span(&args).ptr);
  ms_strbuild_free(&args);
  if (narrow && inst->res != MIR_NONE) {
    emit_widen_rt_result(cx, inst->res, kind);
  }
  if (sig.ret.pass == MIR_CPASS_PARTS) {
    store_parts(cx, &sig.ret, number, result_area);
  }
  if ((sig.ret.pass == MIR_CPASS_PARTS || sig.ret.pass == MIR_CPASS_SRET) && inst->res != MIR_NONE) {
    load_c(cx, inst->res, result_area);
  }
  ms_free(order);
  mir_c_sig_free(&sig);
  return true;
}
