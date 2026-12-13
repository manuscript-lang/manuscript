/* Owns calls (MIR, runtime, C struct by-value ABI) and frame slot allocation. */
#include "compiler/emit/emit_cx.h"

#include "abi/layout.h"
#include "base/alloc.h"
#include "compiler/mir/mir_c_abi.h"
#include <stdio.h>

#define SHARED_ARGS 32u

static void arg_slot_name(const EmitCx *cx, const MirInst *inst, char out[static 48], char prefix, uint32_t block,
                          uint32_t index, uint32_t arg) {
  if (arg < SHARED_ARGS && mir_call_temps_shared(cx->module, cx->func, inst)) {
    snprintf(out, 48, "%%%c0_0_%u", (char)(prefix - 'a' + 'A'), arg);
  } else {
    snprintf(out, 48, "%%%c%u_%u_%u", prefix, block, index, arg);
  }
}

/* ---- C scalar and struct by-value ABI ---- */

const char *emit_c_scalar_param_type(MirLeaf leaf) {
  switch (leaf) {
  case MIR_LEAF_N8: return "i8 signext";
  case MIR_LEAF_U8:
  case MIR_LEAF_I8: return "i8 zeroext";
  case MIR_LEAF_N16: return "i16 signext";
  case MIR_LEAF_U16: return "i16 zeroext";
  case MIR_LEAF_N32:
  case MIR_LEAF_U32: return "i32";
  case MIR_LEAF_F32: return "float";
  case MIR_LEAF_F64: return "double";
  case MIR_LEAF_PTR: return "ptr";
  default: return "i64";
  }
}

static void emit_c_scalar_argument(EmitCx *cx, MsStrBuild *args, MirLeaf leaf, MirValue value, uint32_t leaf_idx) {
  const char *sep = ms_strbuild_length(args) > 0 ? ", " : "";
  const char *param_ty = emit_c_scalar_param_type(leaf);
  if (leaf == MIR_LEAF_I64 || leaf == MIR_LEAF_F64 || leaf == MIR_LEAF_PTR) {
    char name[40];
    emit_leaf_as(cx, leaf, value, leaf_idx, name, sizeof name);
    ms_strbuild_printf(args, "%s%s %s", sep, param_ty, name);
    return;
  }
  const uint32_t n = cx->next++;
  if (leaf == MIR_LEAF_I8) {
    ms_strbuild_printf(cx->out, "  %%ca%u = zext i1 ", n);
    emit_name(cx, cx->out, value, leaf_idx);
    ms_strbuild_append_text(cx->out, " to i8\n");
  } else if (leaf == MIR_LEAF_F32) {
    ms_strbuild_printf(cx->out, "  %%ca%u = fptrunc double ", n);
    emit_name(cx, cx->out, value, leaf_idx);
    ms_strbuild_append_text(cx->out, " to float\n");
  } else {
    ms_strbuild_printf(cx->out, "  %%ca%u = trunc i64 ", n);
    emit_name(cx, cx->out, value, leaf_idx);
    ms_strbuild_printf(cx->out, " to %s\n", emit_leaf_kind(leaf)->mem);
  }
  ms_strbuild_printf(args, "%s%s %%ca%u", sep, param_ty, n);
}

static const char *part_type(uint8_t kind) {
  static const char *const TYPES[] = {"i8", "i16", "i32", "i64", "float", "double"};
  return TYPES[kind];
}

static void fillers(MsStrBuild *out, const MirCSig *sig, bool value) {
  for (uint32_t pad = 0; pad < sig->free_ints + sig->free_floats; pad++) {
    ms_strbuild_printf(out, "%s%s%s", ms_strbuild_length(out) > 0 ? ", " : "",
                       pad < sig->free_ints ? "i64" : "double", value ? " undef" : "");
  }
}

static void result_type(MsStrBuild *out, EmitCx *cx, const MirExtern *def, const MirCArg *ret) {
  if (ret->pass == MIR_CPASS_PARTS) {
    if (ret->nparts == 1) {
      ms_strbuild_append_text(out, part_type(ret->parts[0].kind));
      return;
    }
    ms_strbuild_append_byte(out, '{');
    for (uint32_t p = 0; p < ret->nparts; p++) {
      ms_strbuild_printf(out, "%s%s", p == 0 ? " " : ", ", part_type(ret->parts[p].kind));
    }
    ms_strbuild_append_text(out, " }");
    return;
  }
  const MsSpan leaves = emit_leaves(cx, def->ret);
  ms_strbuild_append_text(out, ret->pass == MIR_CPASS_SRET || leaves.len == 0 ? "void" : emit_leaf_kind(leaves.ptr[0])->mem);
}

bool emit_c_declare(EmitCx *cx, const MirExtern *def) {
  MirCSig sig;
  if (!mir_c_sig(cx->layouts, def, &sig)) return false;
  MsStrBuild params = ms_strbuild_new();
  bool first = true;
  if (sig.ret.pass == MIR_CPASS_SRET) {
    ms_strbuild_printf(&params, "ptr sret([%u x i8]) align %u", sig.ret.size, sig.ret.align > 8 ? sig.ret.align : 8);
    first = false;
  }
  uint32_t *order = ms_alloc(sizeof(uint32_t) * (def->nparams + 1u));
  const uint32_t operands = mir_c_operand_order(&sig, def->nparams, order);
  for (uint32_t at = 0; at < operands; at++) {
    const uint32_t p = order[at];
    if (p == MIR_C_FILLERS) {
      fillers(&params, &sig, false);
      first = ms_strbuild_length(&params) == 0;
    } else if (sig.params[p].pass == MIR_CPASS_PARTS) {
      for (uint32_t part = 0; part < sig.params[p].nparts; part++) {
        ms_strbuild_printf(&params, "%s%s", first ? "" : ", ", part_type(sig.params[p].parts[part].kind));
        first = false;
      }
    } else if (sig.params[p].pass != MIR_CPASS_PLAIN) {
      ms_strbuild_printf(&params, "%sptr", first ? "" : ", ");
      first = false;
    } else {
      const MirTy type = def->params[p].ty;
      const MsSpan leaves = emit_leaves(cx, type);
      const char *reg = type == MIR_PTR || leaves.len == 0 ? "ptr" : emit_c_scalar_param_type(leaves.ptr[0]);
      ms_strbuild_printf(&params, "%s%s", first ? "" : ", ", reg);
      first = false;
    }
  }
  ms_strbuild_append_text(cx->out, "declare ");
  result_type(cx->out, cx, def, &sig.ret);
  ms_strbuild_append_byte(cx->out, ' ');
  emit_symbol(cx->out, ms_names_span(&cx->module->names, def->name));
  ms_strbuild_printf(cx->out, "(%.*s)%s\n", (int)ms_strbuild_length(&params),
                     (const char *)ms_strbuild_span(&params).ptr, def->noreturn ? " noreturn" : "");
  ms_strbuild_free(&params);
  ms_free(order);
  mir_c_sig_free(&sig);
  return true;
}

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
      const uint32_t n = cx->next++;
      ms_strbuild_printf(cx->out, "  %%cs%u = load %s, ptr %s\n", n, mem, emit_address(cx, cell, from[leaf]).text);
      ms_strbuild_printf(cx->out, "  store %s %%cs%u, ptr %s\n", mem, n, emit_address(cx, area, offsets[leaf]).text);
    }
    ms_free(from);
  } else {
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      emit_store_leaf(cx, leaves.ptr[leaf], value, leaf, emit_address(cx, area, offsets[leaf]));
    }
  }
  ms_free(offsets);
}

static void load_c(EmitCx *cx, MirValue value, const char *area) {
  const MsSpan leaves = emit_value_leaves(cx, value);
  uint32_t *offsets = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(cx->layouts, emit_value_type(cx, value), offsets);
  char cell[48];
  if (emit_wide_result(cx, value, cell, sizeof cell)) {
    uint32_t *to = emit_leaf_offsets(cx, value);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      const char *mem = emit_leaf_kind(leaves.ptr[leaf])->mem;
      const uint32_t n = cx->next++;
      ms_strbuild_printf(cx->out, "  %%cl%u = load %s, ptr %s\n", n, mem, emit_address(cx, area, offsets[leaf]).text);
      const EmitAddr target = emit_address(cx, cell, to[leaf]);
      if (leaves.ptr[leaf] == MIR_LEAF_I8) {
        const uint32_t cmp = cx->next++, norm = cx->next++;
        ms_strbuild_printf(cx->out, "  %%cl%u = icmp ne i8 %%cl%u, 0\n  %%cl%u = zext i1 %%cl%u to i8\n"
                                    "  store i8 %%cl%u, ptr %s\n", cmp, n, norm, cmp, norm, target.text);
      } else {
        ms_strbuild_printf(cx->out, "  store %s %%cl%u, ptr %s\n", mem, n, target.text);
      }
    }
    ms_free(to);
  } else {
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      const EmitAddr src = emit_address(cx, area, offsets[leaf]);
      if (leaves.ptr[leaf] == MIR_LEAF_I8) {
        const uint32_t n = cx->next++;
        ms_strbuild_printf(cx->out, "  %%cl%u = load i8, ptr %s\n  ", n, src.text);
        emit_name(cx, cx->out, value, leaf);
        ms_strbuild_printf(cx->out, " = icmp ne i8 %%cl%u, 0\n", n);
      } else {
        emit_load_leaf(cx, leaves.ptr[leaf], value, leaf, src);
      }
    }
  }
  ms_free(offsets);
}

/* Whether a call's raw result (leaf `raw`) must be converted between an address and a word to become `res`. */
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
  if (kind->widen == EMIT_BOOL) {
    ms_strbuild_printf(cx->out, "  %%v%u = icmp ne i8 %%v%ur, 0\n", res, res);
    return;
  }
  const char *op = kind->widen == EMIT_SEXT ? "sext" : (kind->widen == EMIT_FPEXT ? "fpext" : "zext");
  ms_strbuild_printf(cx->out, "  %%v%u = %s %s %%v%ur to %s\n", res, op, kind->mem, res, kind->reg);
}

static void rt_argument(EmitCx *cx, MsStrBuild *args, MirTy type, MirValue value, const char *area, bool c_float) {
  const char *sep = ms_strbuild_length(args) > 0 ? ", " : "";
  if (!emit_rt_direct(cx, type)) {
    char held[24];
    if (emit_wide_address(cx, value, held, sizeof held)) {
      ms_strbuild_printf(args, "%sptr %s", sep, held);
      return;
    }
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
  if (sig.ret.pass == MIR_CPASS_SRET) {
    ms_strbuild_printf(&args, "ptr sret([%u x i8]) align %u %s", sig.ret.size, sig.ret.align > 8 ? sig.ret.align : 8,
                       result_area);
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
    arg_slot_name(cx, inst, area, 'p', block, index, arg);
    if (sig.params[arg].pass == MIR_CPASS_PLAIN) {
      const MirTy type = def->params[arg].ty;
      const MsSpan leaves = emit_leaves(cx, type);
      const bool vararg = def->variadic && arg >= def->nfixed;
      if (type == MIR_PTR || leaves.len == 0) {
        rt_argument(cx, &args, type, inst->args[arg], area, !vararg);
      } else {
        emit_c_scalar_argument(cx, &args, leaves.ptr[0], inst->args[arg], 0);
      }
      continue;
    }
    store_c(cx, inst->args[arg], area, mir_c_area_bytes(&sig.params[arg]));
    if (sig.params[arg].pass == MIR_CPASS_PARTS) {
      for (uint32_t p = 0; p < sig.params[arg].nparts; p++) {
        const uint32_t n = cx->next++;
        const char *type = part_type(sig.params[arg].parts[p].kind);
        ms_strbuild_printf(cx->out, "  %%cp%u = load %s, ptr %s, align 1\n", n, type,
                           emit_address(cx, area, sig.params[arg].parts[p].offset).text);
        ms_strbuild_printf(&args, "%s%s %%cp%u", ms_strbuild_length(&args) > 0 ? ", " : "", type, n);
      }
    } else {
      ms_strbuild_printf(&args, "%sptr %s", ms_strbuild_length(&args) > 0 ? ", " : "", area);
    }
  }
  const uint32_t number = cx->next++;
  const MsSpan leaves = emit_leaves(cx, def->ret);
  const EmitLeafKind *kind = sig.ret.pass == MIR_CPASS_PLAIN && leaves.len == 1 ? emit_leaf_kind(leaves.ptr[0]) : NULL;
  const bool narrow = kind != NULL && (!ms_span_equal(ms_span_of_text(kind->reg), ms_span_of_text(kind->mem)) ||
                                       result_casts(cx, inst->res, leaves.ptr[0]));
  if (sig.ret.pass == MIR_CPASS_PARTS) ms_strbuild_printf(cx->out, "  %%cr%u = call ", number);
  else if (kind != NULL && inst->res != MIR_NONE) ms_strbuild_printf(cx->out, narrow ? "  %%v%ur = call " : "  %%v%u = call ", inst->res);
  else ms_strbuild_append_text(cx->out, "  call ");
  result_type(cx->out, cx, def, &sig.ret);
  ms_strbuild_append_byte(cx->out, ' ');
  emit_symbol(cx->out, ms_names_span(&cx->module->names, def->name));
  ms_strbuild_printf(cx->out, "(%.*s)\n", (int)ms_strbuild_length(&args), (const char *)ms_strbuild_span(&args).ptr);
  ms_strbuild_free(&args);
  if (narrow && inst->res != MIR_NONE) widen_rt_result(cx, inst->res, leaves.ptr[0]);
  if (sig.ret.pass == MIR_CPASS_PARTS) {
    for (uint32_t p = 0; p < sig.ret.nparts; p++) {
      const char *type = part_type(sig.ret.parts[p].kind);
      const EmitAddr at = emit_address(cx, result_area, sig.ret.parts[p].offset);
      if (sig.ret.nparts == 1) {
        ms_strbuild_printf(cx->out, "  store %s %%cr%u, ptr %s, align 1\n", type, number, at.text);
      } else {
        const uint32_t field = cx->next++;
        ms_strbuild_printf(cx->out, "  %%cf%u = extractvalue ", field);
        result_type(cx->out, cx, NULL, &sig.ret);
        ms_strbuild_printf(cx->out, " %%cr%u, %u\n  store %s %%cf%u, ptr %s, align 1\n", number, p, type, field, at.text);
      }
    }
  }
  if ((sig.ret.pass == MIR_CPASS_PARTS || sig.ret.pass == MIR_CPASS_SRET) && inst->res != MIR_NONE) {
    load_c(cx, inst->res, result_area);
  }
  ms_free(order);
  mir_c_sig_free(&sig);
  return true;
}

/* ---- frame slots and cell pooling ---- */

const uint32_t *emit_slot_pool(MsArena *arena, EmitCx *cx, const bool *held) {
  const MirFunc *func = cx->func;
  cx->ncells = 0;
  cx->cell_bytes = NULL;
  cx->poison = NULL;
  cx->npoison = 0;
  const size_t count = func->values.len + 1;
  uint32_t *pool = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, count);
  for (size_t v = 0; v < count; v++) pool[v] = UINT32_MAX;
  MirCellMap map;
  if (!mir_cell_conflicts(arena, cx->module, func, held, cx->poison_slots, &map)) {
    if (held == NULL) return NULL;
    uint32_t *sizes = MS_ARENA_NEW_ARRAY(arena, uint32_t, count), ncells = 0;
    for (uint32_t v = 0; v < func->values.len; v++) {
      if (held[v]) {
        pool[v] = ncells;
        sizes[ncells++] = mir_slot_bytes(cx->layouts, func->values.ptr[v]);
      }
    }
    cx->cell_bytes = sizes;
    cx->ncells = ncells;
    return ncells != 0 ? pool : NULL;
  }
  uint32_t *bytes = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)map.nobjects + 1);
  bool *view = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)map.nobjects + 1);
  for (uint32_t obj = 0; obj < map.nobjects; obj++) {
    if (held != NULL && held[map.value[obj]]) bytes[obj] = mir_slot_bytes(cx->layouts, func->values.ptr[map.value[obj]]);
  }
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (uint32_t i = 0; i < insts->len; i++) {
      const MirInst *inst = &insts->ptr[i];
      if (inst->op == MOP_Slot && inst->imm.tag == MI_TY && map.ordinal[inst->res] != MIR_NONE) {
        bytes[map.ordinal[inst->res]] = mir_slot_bytes(cx->layouts, inst->imm.a);
      } else if (inst->op == MOP_StrData && map.ordinal[inst->res] != MIR_NONE) {
        bytes[map.ordinal[inst->res]] = STR_DATA_BYTES;
        view[map.ordinal[inst->res]] = true;
      }
    }
  }
  uint32_t *order = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)map.nobjects + 1), norder = 0;
  for (uint32_t obj = 0; obj < map.nobjects; obj++) {
    if (map.shareable[obj] && !(view[obj] && map.promotable[obj]) && bytes[obj] != 0) {
      uint32_t at = norder++;
      while (at > 0 && bytes[order[at - 1]] < bytes[obj]) {
        order[at] = order[at - 1];
        at--;
      }
      order[at] = obj;
    }
  }
  uint32_t *cell_bytes = NULL, ncells = 0;
  bool *cell_promotable = NULL;
  uint64_t *cell_rows = NULL;
  for (uint32_t at = 0; at < norder; at++) {
    const uint32_t obj = order[at];
    uint32_t chosen = UINT32_MAX;
    for (uint32_t cell = 0; cell < ncells && chosen == UINT32_MAX; cell++) {
      const uint64_t *row = cell_rows + (size_t)cell * map.words;
      if ((row[obj / 64] >> (obj % 64) & 1) == 0 && cell_promotable[cell] == map.promotable[obj] &&
          (cell_bytes[cell] == bytes[obj] || (held != NULL && held[map.value[obj]]))) {
        chosen = cell;
      }
    }
    if (chosen == UINT32_MAX) {
      cell_bytes = ms_realloc(cell_bytes, (ncells + 1) * sizeof(uint32_t));
      cell_promotable = ms_realloc(cell_promotable, (ncells + 1) * sizeof(bool));
      cell_rows = ms_realloc(cell_rows, ((size_t)ncells + 1) * map.words * sizeof(uint64_t));
      __builtin_memset(cell_rows + (size_t)ncells * map.words, 0, map.words * sizeof(uint64_t));
      cell_bytes[ncells] = 0;
      cell_promotable[ncells] = map.promotable[obj];
      chosen = ncells++;
    }
    const uint64_t *conflict = map.conflict + (size_t)obj * map.words;
    for (uint32_t w = 0; w < map.words; w++) cell_rows[(size_t)chosen * map.words + w] |= conflict[w];
    if (bytes[obj] > cell_bytes[chosen]) cell_bytes[chosen] = bytes[obj];
    pool[map.value[obj]] = chosen;
  }
  uint32_t *sizes = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)ncells + 1);
  for (uint32_t c = 0; c < ncells; c++) sizes[c] = cell_bytes[c];
  ms_free(cell_bytes);
  ms_free(cell_promotable);
  ms_free(cell_rows);
  if (cx->poison_slots && map.ndeaths != 0) {
    EmitPoison *fills = MS_ARENA_NEW_ARRAY(arena, EmitPoison, (size_t)map.ndeaths + 1);
    uint32_t nfills = 0;
    for (uint32_t at = 0; at < map.ndeaths; at++) {
      const uint32_t obj = map.deaths[at].object, cell = pool[map.value[obj]];
      const MirInst *at_inst = &func->blocks.ptr[map.deaths[at].block].insts.ptr[map.deaths[at].index];
      const bool replaced = at_inst->res != MIR_NONE && pool[at_inst->res] == cell;
      if (map.shareable[obj] && cell != UINT32_MAX && bytes[obj] != 0 && !replaced) {
        fills[nfills++] = (EmitPoison){map.deaths[at].block, map.deaths[at].index, cell, bytes[obj]};
      }
    }
    for (uint32_t i = 1; i < nfills; i++) {
      const EmitPoison key = fills[i];
      uint32_t j = i;
      while (j > 0 && (fills[j - 1].block > key.block || (fills[j - 1].block == key.block && fills[j - 1].index > key.index))) {
        fills[j] = fills[j - 1];
        j--;
      }
      fills[j] = key;
    }
    cx->poison = fills;
    cx->npoison = nfills;
  }
  cx->cell_bytes = sizes;
  cx->ncells = ncells;
  return ncells != 0 ? pool : NULL;
}

void emit_frame_slots(EmitCx *cx) {
  const MirFunc *func = cx->func;
  uint32_t shared_x[SHARED_ARGS] = {0}, shared_p[SHARED_ARGS] = {0}, result_area = 0;
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t index = 0; index < data->insts.len; index++) {
      const MirInst *inst = &data->insts.ptr[index];
      switch ((MirOp)inst->op) {
      case MOP_Slot:
        if (inst->imm.tag != MI_INT && cx->pool != NULL && cx->pool[inst->res] != UINT32_MAX) break;
        ms_strbuild_printf(cx->out, "  %%s%u = alloca [%u x i8], align %u\n", inst->res,
                           inst->imm.tag == MI_INT ? (uint32_t)inst->imm.i : mir_slot_bytes(cx->layouts, inst->imm.a),
                           inst->imm.tag == MI_INT ? 16u : 8u);
        break;
      case MOP_Call: {
        const bool share = mir_call_temps_shared(cx->module, func, inst);
        if (!mir_call_ext(inst)) {
          if (inst->res != MIR_NONE && emit_value_leaves(cx, inst->res).len > 1 && !emit_wide_held(cx, inst->res)) {
            const uint32_t b = mir_slot_bytes(cx->layouts, emit_value_type(cx, inst->res));
            if (b > result_area) result_area = b;
          }
          for (uint32_t arg = 0; arg < inst->nargs; arg++) {
            MirTy type = emit_value_type(cx, inst->args[arg]);
            if (!emit_is_indirect(cx, type) || emit_wide_held(cx, inst->args[arg])) continue;
            const uint32_t b = mir_slot_bytes(cx->layouts, type);
            if (share && arg < SHARED_ARGS) {
              if (b > shared_x[arg]) shared_x[arg] = b;
            } else {
              ms_strbuild_printf(cx->out, "  %%x%u_%u_%u = alloca [%u x i8], align 8\n", block, index, arg, b);
            }
          }
          break;
        }
        const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
        for (uint32_t arg = 0; arg < inst->nargs; arg++) {
          const uint32_t c_bytes = mir_c_slot_bytes(cx->layouts, def, arg);
          if (c_bytes == 0 && (emit_rt_direct(cx, def->params[arg].ty) || emit_wide_held(cx, inst->args[arg]))) continue;
          const uint32_t slot = mir_slot_bytes(cx->layouts, def->params[arg].ty), b = c_bytes > slot ? c_bytes : slot;
          if (share && arg < SHARED_ARGS) {
            if (b > shared_p[arg]) shared_p[arg] = b;
          } else {
            ms_strbuild_printf(cx->out, "  %%p%u_%u_%u = alloca [%u x i8], align 8\n", block, index, arg, b);
          }
        }
        const uint32_t c_res = mir_c_slot_bytes(cx->layouts, def, UINT32_MAX);
        uint32_t res_b = 0;
        if (c_res != 0) res_b = c_res;
        else if (!emit_rt_direct(cx, def->ret)) {
          if (inst->res == MIR_NONE || !emit_wide_held(cx, inst->res)) res_b = mir_slot_bytes(cx->layouts, def->ret);
        } else if (emit_rt_scalar_option(cx, def->ret)) {
          res_b = 8;
        }
        if (res_b > result_area) result_area = res_b;
        break;
      }
      case MOP_IfaceBorrow:
        if (cx->borrowed != NULL && cx->borrowed[inst->res]) {
          ms_strbuild_printf(cx->out, "  %%i%u_%u = alloca [%u x i8], align 8\n", block, index,
                             mir_slot_bytes(cx->layouts, emit_value_type(cx, inst->args[0])));
        }
        break;
      case MOP_StrData:
        if (cx->pool == NULL || cx->pool[inst->res] == UINT32_MAX) {
          ms_strbuild_printf(cx->out, "  %%y%u_%u = alloca [%u x i8], align 8\n", block, index, STR_DATA_BYTES);
        }
        break;
      default: break;
      }
    }
  }
  for (uint32_t cell = 0; cell < cx->ncells; cell++) {
    if (emit_wide_is_ret_cell(cx, cell)) ms_strbuild_printf(cx->out, "  %%cell%u = getelementptr i8, ptr %%sret, i64 0\n", cell);
    else ms_strbuild_printf(cx->out, "  %%cell%u = alloca [%u x i8], align 8\n", cell, cx->cell_bytes[cell]);
  }
  emit_wide_alias_cells(cx);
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
    if (emit_is_indirect(cx, emit_value_type(cx, inst->args[arg])) && !emit_wide_held(cx, inst->args[arg])) {
      arg_slot_name(cx, inst, slot, 'x', block, index, arg);
      emit_store_value(cx, inst->args[arg], slot);
    }
  }
  uint32_t result_leaves = inst->res == MIR_NONE ? 0 : (uint32_t)emit_value_leaves(cx, inst->res).len;
  char held_area[24];
  const char *area = "%R";
  bool held = false;
  if (result_leaves > 1 && emit_wide_result(cx, inst->res, held_area, sizeof held_area)) {
    area = held_area;
    held = true;
  }
  if (result_leaves == 1) ms_strbuild_printf(out, "  %%v%u = call %s ", inst->res, emit_value_register_type(cx, inst->res));
  else ms_strbuild_append_text(out, "  call void ");
  if (callee != NULL) ms_strbuild_append_text(out, callee);
  else emit_function_symbol(cx, inst->imm.a);
  ms_strbuild_append_byte(out, '(');
  bool first = true;
  if (result_leaves > 1) {
    ms_strbuild_printf(out, "ptr %s", area);
    first = false;
  }
  if (lead != NULL) {
    ms_strbuild_printf(out, "%s%s", first ? "" : ", ", lead);
    first = false;
  }
  for (uint32_t arg = lead != NULL ? 1 : 0; arg < inst->nargs; arg++) {
    MirTy type = emit_value_type(cx, inst->args[arg]);
    if (emit_is_indirect(cx, type)) {
      if (!emit_wide_address(cx, inst->args[arg], slot, sizeof slot)) arg_slot_name(cx, inst, slot, 'x', block, index, arg);
      ms_strbuild_printf(out, "%sptr %s", first ? "" : ", ", slot);
      first = false;
      continue;
    }
    MsSpan leaves = emit_leaves(cx, type);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      ms_strbuild_printf(out, "%s%s ", first ? "" : ", ", emit_leaf_type(leaves.ptr[leaf]));
      emit_name(cx, out, inst->args[arg], leaf);
      first = false;
    }
  }
  ms_strbuild_append_text(out, ")\n");
  if (result_leaves > 1 && !held) emit_leaves_at(cx, inst->res, area, true);
}

void emit_unwinding_address(EmitCx *cx) {
  MsStrBuild *out = cx->out;
  ms_strbuild_printf(out,
                     "  %%ubf = call ptr @llvm.frameaddress.p0(i32 0)\n  %%ubs = ptrtoint ptr %%ubf to i64\n"
                     "  %%ubo = call i64 asm \"\", \"=r,0\"(i64 %%ubs) nounwind memory(none)\n"
                     "  %%ubm = and i64 %%ubo, %lld\n  %%ubc = add i64 %%ubm, %lld\n"
                     "  %%ubhp = inttoptr i64 %%ubc to ptr\n  %%ubh = load ptr, ptr %%ubhp, !invariant.load !%d\n"
                     "  %%ubp = getelementptr i8, ptr %%ubh, i64 %d\n",
                     -(long long)MS_STACK_REGION, (long long)(MS_STACK_REGION - MS_STACK_CELL_HDR),
                     EMIT_METADATA_EMPTY, MS_HDR_UNWINDING);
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
  char area[48];
  bool is_c = emit_extern_is_c(cx, def);
  for (uint32_t arg = def->indirect ? 1 : 0; arg < inst->nargs; arg++) {
    const MirTy param_ty = def->params[arg].ty;
    const bool vararg = def->variadic && arg >= def->nfixed;
    if (def->c_abi && param_ty != MIR_PTR && emit_rt_direct(cx, param_ty)) {
      const MsSpan leaves = emit_leaves(cx, param_ty);
      if (leaves.len == 1) {
        emit_c_scalar_argument(cx, &args, leaves.ptr[0], inst->args[arg], 0);
        continue;
      }
    }
    arg_slot_name(cx, inst, area, 'p', block, index, arg);
    rt_argument(cx, &args, param_ty, inst->args[arg], area, is_c && !vararg);
  }
  MsSpan result = emit_leaves(cx, def->ret);
  bool direct = emit_rt_direct(cx, def->ret);
  const bool option = direct && emit_rt_scalar_option(cx, def->ret);
  if (direct && result.len > 1 && !option) {
    cx->why = "runtime result of several scalars";
    ms_strbuild_free(&args);
    return false;
  }
  area[0] = '%'; area[1] = 'R'; area[2] = 0;
  bool held = false;
  if (!direct && inst->res != MIR_NONE) held = emit_wide_result(cx, inst->res, area, sizeof area);
  if (!direct || option) ms_strbuild_printf(&args, "%sptr %s", ms_strbuild_length(&args) > 0 ? ", " : "", area);
  if (option) {
    const uint32_t flag = cx->next++;
    ms_strbuild_printf(cx->out, "  %%l%u = call i8 ", flag);
    emit_symbol(cx->out, ms_names_span(&cx->module->names, def->name));
    ms_strbuild_printf(cx->out, "(%.*s)\n", (int)ms_strbuild_length(&args), (const char *)ms_strbuild_span(&args).ptr);
    if (inst->res != MIR_NONE) {
      ms_strbuild_append_text(cx->out, "  ");
      emit_name(cx, cx->out, inst->res, 0);
      ms_strbuild_printf(cx->out, " = trunc i8 %%l%u to i1\n", flag);
      emit_load_leaf(cx, emit_value_leaves(cx, inst->res).ptr[1], inst->res, 1, emit_address(cx, area, 0));
    }
    ms_strbuild_free(&args);
    return true;
  }
  char callee[40];
  if (def->indirect) emit_pointer(cx, inst->args[0], callee, sizeof callee);
  const EmitLeafKind *kind = direct && result.len == 1 ? emit_leaf_kind(result.ptr[0]) : NULL;
  bool rt_float = kind != NULL && kind->widen == EMIT_FPEXT && !is_c;
  bool narrow = kind != NULL && ((!ms_span_equal(ms_span_of_text(kind->reg), ms_span_of_text(kind->mem)) && !rt_float) ||
                                 result_casts(cx, inst->res, result.ptr[0]));
  if (narrow) ms_strbuild_printf(cx->out, "  %%v%ur = call %s ", inst->res, kind->mem);
  else if (kind != NULL) ms_strbuild_printf(cx->out, "  %%v%u = call %s ", inst->res, kind->reg);
  else ms_strbuild_append_text(cx->out, "  call void ");
  if (def->variadic) {
    MsStrBuild fixed = ms_strbuild_new();
    const bool none = emit_extern_param_types(cx, def, def->nfixed, &fixed);
    ms_strbuild_printf(cx->out, "(%.*s%s...) ", (int)ms_strbuild_length(&fixed),
                       (const char *)ms_strbuild_span(&fixed).ptr, none ? "" : ", ");
    ms_strbuild_free(&fixed);
  }
  if (def->indirect) ms_strbuild_append_text(cx->out, callee);
  else emit_symbol(cx->out, ms_names_span(&cx->module->names, def->name));
  ms_strbuild_append_byte(cx->out, '(');
  ms_strbuild_append(cx->out, ms_strbuild_span(&args));
  const MirBlockData *home = &cx->func->blocks.ptr[block];
  const bool ends_block = (index + 1 == home->insts.len && home->term.kind == MT_UNREACHABLE) || def->role == MR_POSTS_FAULT;
  ms_strbuild_append_text(cx->out, ends_block ? ") nomerge\n" : ")\n");
  if (narrow) widen_rt_result(cx, inst->res, result.ptr[0]);
  if (!direct && inst->res != MIR_NONE && !held) emit_leaves_at(cx, inst->res, area, true);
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
    if (inst->res != MIR_NONE && inst->nargs == 1 &&
        ms_span_equal(ms_names_span(&cx->module->names, def->name), ms_span_of_text("msrt_string_clone"))) {
      return call_string_clone(cx, inst);
    }
    return call_runtime(cx, inst, cx->cur_block, cx->cur_index);
  }
  *handled = false;
  return true;
}
