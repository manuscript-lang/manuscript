/* compiler/emit/emit_values.c: records, alternatives, optionals, closures, interfaces, and string/bytes data ops. */
#include "compiler/emit/emit_cx.h"

#include "abi/layout.h"
#include "base/alloc.h"
#include "base/fatal.h"
#include <stdio.h>

typedef struct EmitIf { uint32_t id, head, join; } EmitIf;

static EmitIf emit_if_begin(EmitCx *cx, const char *condition) {
  EmitIf b = {cx->next++, cx->cur_part, ++cx->cur_part};
  ms_strbuild_printf(cx->out, "  br i1 %s, label %%i%u, label %%", condition, b.id);
  emit_label(cx->out, cx->cur_block, b.join);
  ms_strbuild_printf(cx->out, "\ni%u:\n", b.id);
  return b;
}

static void emit_if_end(EmitCx *cx, const EmitIf *b) {
  ms_strbuild_append_text(cx->out, "  br label %");
  emit_label(cx->out, cx->cur_block, b->join);
  ms_strbuild_append_byte(cx->out, '\n');
  emit_label(cx->out, cx->cur_block, b->join);
  ms_strbuild_append_text(cx->out, ":\n");
}

static void emit_if_phi(EmitCx *cx, const EmitIf *b, const char *dst, const char *value) {
  ms_strbuild_printf(cx->out, "  %s = phi i64 [0, %%", dst);
  emit_label(cx->out, cx->cur_block, b->head);
  ms_strbuild_printf(cx->out, "], [%s, %%i%u]\n", value, b->id);
}

/* ---- records (inline and indirect) ---- */

static void store_field(EmitCx *cx, const MirRecordBlock *block, const char *base, uint32_t field, MirValue value) {
  uint32_t count = (uint32_t)emit_value_leaves(cx, value).len;
  for (uint32_t leaf = 0; leaf < count; leaf++) {
    uint32_t slot = block->starts[field] + leaf;
    emit_store_leaf(cx, block->leaves.ptr[slot], value, leaf, emit_address(cx, base, block->offsets[slot]));
  }
}

static uint32_t header_store(EmitCx *cx, MirValue value) {
  MsStrBuild *out = cx->out;
  uint32_t n = cx->next++;
  ms_strbuild_printf(out, "  %%u%u = or i64 %%v%u, %%v%u.1\n  %%u%ub = icmp ne i64 %%u%u, 0\n",
                     n, value, value, n, n);
  char cond[24], base[24], hdr[24], made[24];
  emit_text_name(cond, sizeof cond, "u", n, "b", MIR_NONE);
  EmitIf branch = emit_if_begin(cx, cond);
  ms_strbuild_printf(out, "  %%p%u = call ptr @msrt_alloc(i64 %u)\n  %%q%u = ptrtoint ptr %%p%u to i64\n",
                     branch.id, MIR_MAP_WORDS * 8, branch.id, branch.id);
  emit_register_name(base, sizeof base, "p", branch.id);
  for (uint32_t w = 0; w < MIR_MAP_WORDS; w++) {
    const EmitAddr at = emit_address(cx, base, w * 8);
    ms_strbuild_append_text(out, "  store i64 ");
    emit_name(cx, out, value, w);
    ms_strbuild_printf(out, ", ptr %s\n", at.text);
  }
  emit_if_end(cx, &branch);
  emit_register_name(hdr, sizeof hdr, "h", branch.id);
  emit_register_name(made, sizeof made, "q", branch.id);
  emit_if_phi(cx, &branch, hdr, made);
  return branch.id;
}

static void free_header(EmitCx *cx, EmitAddr slot) {
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%g%u = load i64, ptr %s\n  %%g%ub = icmp ne i64 %%g%u, 0\n", n, slot.text, n, n);
  char cond[24];
  emit_text_name(cond, sizeof cond, "g", n, "b", MIR_NONE);
  EmitIf branch = emit_if_begin(cx, cond);
  ms_strbuild_printf(cx->out, "  %%gf%u = inttoptr i64 %%g%u to ptr\n  call void @msrt_free(ptr %%gf%u)\n", n, n, n);
  emit_if_end(cx, &branch);
}

bool emit_record_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  char base[40], bytes[24];
  switch ((MirOp)inst->op) {
  case MOP_TypeNew:
    if (mir_is_indirect_record(cx->module, emit_value_type(cx, inst->res))) {
      MirRecordBlock block = mir_record_block(cx->layouts, mir_ty_data(cx->module, emit_value_type(cx, inst->res))->id);
      snprintf(bytes, sizeof bytes, "%u", block.size > 0 ? block.size : 1);
      emit_alloc(cx, inst->res, bytes, base, sizeof base);
      for (uint32_t f = 0; f < inst->nargs; f++) {
        if (!block.boxed[f]) store_field(cx, &block, base, f, inst->args[f]);
        else ms_strbuild_printf(cx->out, "  store i64 %%h%u, ptr %s\n", header_store(cx, inst->args[f]),
                                emit_address(cx, base, block.offsets[block.starts[f]]).text);
      }
      return true;
    }
    uint32_t at = 0;
    for (uint32_t arg = 0; arg < inst->nargs; arg++) {
      uint32_t count = (uint32_t)emit_value_leaves(cx, inst->args[arg]).len;
      for (uint32_t leaf = 0; leaf < count; leaf++) emit_copy_leaf(cx, inst->res, at++, inst->args[arg], leaf);
    }
    return true;
  case MOP_TypeGet:
    if (mir_is_indirect_record(cx->module, emit_value_type(cx, inst->args[0]))) {
      MirRecordBlock block = mir_record_block(cx->layouts, mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]))->id);
      emit_pointer(cx, inst->args[0], base, sizeof base);
      uint32_t f = inst->imm.b;
      if (block.boxed[f]) {
        uint32_t n = cx->next++;
        ms_strbuild_printf(cx->out, "  %%g%u = load i64, ptr %s\n  %%g%ub = icmp ne i64 %%g%u, 0\n",
                           n, emit_address(cx, base, block.offsets[block.starts[f]]).text, n, n);
        char cond[24], hdr[24], dst[24], loaded[24];
        emit_text_name(cond, sizeof cond, "g", n, "b", MIR_NONE);
        EmitIf branch = emit_if_begin(cx, cond);
        ms_strbuild_printf(cx->out, "  %%gp%u = inttoptr i64 %%g%u to ptr\n", n, n);
        emit_register_name(hdr, sizeof hdr, "gp", n);
        for (uint32_t w = 0; w < MIR_MAP_WORDS; w++)
          ms_strbuild_printf(cx->out, "  %%w%u_%u = load i64, ptr %s\n", branch.id, w, emit_address(cx, hdr, w * 8).text);
        emit_if_end(cx, &branch);
        for (uint32_t w = 0; w < MIR_MAP_WORDS; w++) {
          emit_text_name(dst, sizeof dst, "v", inst->res, w == 0 ? NULL : ".", w == 0 ? MIR_NONE : w);
          emit_text_name(loaded, sizeof loaded, "w", branch.id, "_", w);
          emit_if_phi(cx, &branch, dst, loaded);
        }
        return true;
      }
      uint32_t count = (uint32_t)emit_leaves(cx, block.def->fields[f].ty).len;
      for (uint32_t leaf = 0; leaf < count; leaf++) {
        uint32_t slot = block.starts[f] + leaf;
        emit_load_leaf(cx, block.leaves.ptr[slot], inst->res, leaf, emit_address(cx, base, block.offsets[slot]));
      }
      return true;
    }
    {
      uint32_t start = 0, count = 0;
      if (!mir_record_field_span(cx->layouts, emit_value_type(cx, inst->args[0]), inst->imm.b, &start, &count)) { cx->why = "record behind a pointer"; return false; }
      for (uint32_t leaf = 0; leaf < count; leaf++) emit_copy_leaf(cx, inst->res, leaf, inst->args[0], start + leaf);
      return true;
    }
  case MOP_TypeSet:
    if (mir_is_indirect_record(cx->module, emit_value_type(cx, inst->args[0]))) {
      MirRecordBlock block = mir_record_block(cx->layouts, mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]))->id);
      emit_pointer(cx, inst->args[0], base, sizeof base);
      uint32_t f = inst->imm.b;
      if (block.boxed[f]) {
        const EmitAddr slot = emit_address(cx, base, block.offsets[block.starts[f]]);
        free_header(cx, slot);
        ms_strbuild_printf(cx->out, "  store i64 %%h%u, ptr %s\n", header_store(cx, inst->args[1]), slot.text);
      } else store_field(cx, &block, base, f, inst->args[1]);
      emit_copy_leaf(cx, inst->res, 0, inst->args[0], 0);
      return true;
    }
    {
      uint32_t total = (uint32_t)emit_value_leaves(cx, inst->args[0]).len, start = 0, count = 0;
      if (!mir_record_field_span(cx->layouts, emit_value_type(cx, inst->args[0]), inst->imm.b, &start, &count)) { cx->why = "record behind a pointer"; return false; }
      for (uint32_t leaf = 0; leaf < total; leaf++)
        emit_copy_leaf(cx, inst->res, leaf, (leaf >= start && leaf < start + count) ? inst->args[1] : inst->args[0],
                       (leaf >= start && leaf < start + count) ? leaf - start : leaf);
      return true;
    }
  case MOP_Free:
    if (inst->imm.tag != MI_NONE) {
      MirRecordBlock block = mir_record_block(cx->layouts, inst->imm.a);
      emit_pointer(cx, inst->args[0], base, sizeof base);
      free_header(cx, emit_address(cx, base, block.offsets[block.starts[inst->imm.b]]));
      return true;
    }
    break;
  default: break;
  }
  *handled = false;
  return true;
}

/* ---- alternatives and optionals ---- */

#define NONE_STRING_WORD ((uint64_t)MS_STRING_TAG_STATIC << MS_STRING_TAG_SHIFT)

static void alt_retag(EmitCx *cx, const MirInst *inst, bool to_variant) {
  const uint32_t count = (uint32_t)emit_value_leaves(cx, inst->res).len;
  const char *from = emit_leaf_type(emit_value_leaves(cx, inst->args[0]).ptr[0]);
  const char *to = emit_leaf_type(emit_value_leaves(cx, inst->res).ptr[0]);
  const uint32_t wide = cx->next++, moved = cx->next++, flag = cx->next++;
  ms_strbuild_printf(cx->out, "  %%t%u = ", wide);
  ms_strbuild_printf(cx->out, from[1] == '6' ? "add i64 0, " : "zext %s ", from);
  emit_name(cx, cx->out, inst->args[0], 0);
  ms_strbuild_append_text(cx->out, from[1] == '6' ? "\n" : " to i64\n");
  if (to_variant) ms_strbuild_printf(cx->out, "  %%t%u = shl i64 %%t%u, 1\n", moved, wide);
  else ms_strbuild_printf(cx->out, "  %%t%u = icmp ne i64 %%t%u, 0\n  %%t%u = zext i1 %%t%u to i64\n", flag, wide, moved, flag);
  ms_strbuild_append_text(cx->out, "  ");
  emit_name(cx, cx->out, inst->res, 0);
  ms_strbuild_printf(cx->out, to[1] == '6' ? " = add i64 0, %%t%u\n" : " = trunc i64 %%t%u to %s\n", moved, to);
  for (uint32_t leaf = 1; leaf < count; leaf++) emit_copy_leaf(cx, inst->res, leaf, inst->args[0], leaf);
}

bool emit_alt_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_AltNew:
  case MOP_AltView: {
    const MirShape *shape = mir_shape(cx->layouts, emit_value_type(cx, inst->res));
    const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
    uint32_t case_index = inst->imm.b;
    const bool unit = fields->case_start[case_index + 1] == fields->case_start[case_index];
    if (shape->alt == MIR_ALT_BOXED) {
      if (unit && shape->niche == MIR_NICHE_CELL) { ms_strbuild_printf(cx->out, "  %%v%u = add i64 0, 0\n", inst->res); return true; }
      if (unit) {
        uint32_t symbol = cx->data == NULL ? MIR_NONE : mir_data_unit(cx->data, inst->imm.a, case_index);
        if (symbol == MIR_NONE) { cx->why = "alt.new without a unit block"; return false; }
        ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr ", inst->res);
        emit_symbol(cx->out, cx->data->syms.ptr[symbol].name);
        ms_strbuild_append_text(cx->out, " to i64\n");
        return true;
      }
      uint32_t *offsets = mir_block_offsets(cx->arena, shape), size = mir_block_size(shape);
      char base[40], bytes[24];
      snprintf(bytes, sizeof bytes, "%u", size > 0 ? size : 1);
      emit_alloc(cx, inst->res, bytes, base, sizeof base);
      if (shape->niche == MIR_NICHE_NONE) ms_strbuild_printf(cx->out, "  store i64 %u, ptr %s\n", case_index, emit_address(cx, base, offsets[0]).text);
      uint32_t first = fields->case_start[case_index];
      for (uint32_t f = first; f < fields->case_start[case_index + 1]; f++)
        for (uint32_t leaf = 0; leaf < fields->fields[f].nleaves; leaf++) {
          uint32_t slot = fields->fields[f].leaves[leaf];
          emit_store_leaf(cx, shape->block.ptr[slot], inst->args[f - first], leaf, emit_address(cx, base, offsets[slot]));
        }
      return true;
    }
    MsSpan leaves = emit_value_leaves(cx, inst->res);
    if (shape->niche != MIR_NICHE_NONE) {
      for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
        uint32_t op = 0, src = 0;
        if (mir_alt_slot_source(fields, case_index, leaf, &op, &src)) emit_copy_leaf(cx, inst->res, leaf, inst->args[op], src);
        else if (shape->niche == MIR_NICHE_STR && leaf == 1) ms_strbuild_printf(cx->out, "  %%v%u.1 = add i64 %lld, 0\n", inst->res, (long long)NONE_STRING_WORD);
        else emit_zero_leaf(cx, inst->res, leaf, leaves.ptr[leaf]);
      }
      return true;
    }
    if (leaves.ptr[0] == MIR_LEAF_I8) ms_strbuild_printf(cx->out, "  %%v%u = or i1 false, %s\n", inst->res, case_index != 0 ? "true" : "false");
    else ms_strbuild_printf(cx->out, "  %%v%u = add i64 %u, 0\n", inst->res, case_index);
    for (uint32_t leaf = 1; leaf < leaves.len; leaf++) {
      uint32_t op = 0, src = 0;
      if (mir_alt_slot_source(fields, case_index, leaf, &op, &src)) emit_copy_leaf(cx, inst->res, leaf, inst->args[op], src);
      else emit_zero_leaf(cx, inst->res, leaf, leaves.ptr[leaf]);
    }
    return true;
  }
  case MOP_AltGet:
  case MOP_AltTake: {
    const MirShape *shape = mir_shape(cx->layouts, emit_value_type(cx, inst->args[0]));
    const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
    const MirAltField *field = &fields->fields[fields->case_start[inst->imm.b] + inst->imm.c];
    if (shape->alt != MIR_ALT_BOXED) {
      for (uint32_t l = 0; l < field->nleaves; l++) emit_copy_leaf(cx, inst->res, l, inst->args[0], field->leaves[l]);
      return true;
    }
    uint32_t *offsets = mir_block_offsets(cx->arena, shape);
    char base[24];
    emit_pointer(cx, inst->args[0], base, sizeof base);
    for (uint32_t l = 0; l < field->nleaves; l++)
      emit_load_leaf(cx, shape->block.ptr[field->leaves[l]], inst->res, l, emit_address(cx, base, offsets[field->leaves[l]]));
    return true;
  }
  case MOP_AltTag: {
    const MirValue src = inst->args[0];
    const MirShape *shape = mir_shape(cx->layouts, emit_value_type(cx, src));
    if (shape->niche == MIR_NICHE_STR) {
      uint32_t n = cx->next++;
      ms_strbuild_printf(cx->out, "  %%t%u = xor i64 %%v%u.1, %lld\n  %%o%u = or i64 %%v%u, %%t%u\n  %%c%u = icmp ne i64 %%o%u, 0\n  %%v%u = zext i1 %%c%u to i64\n",
                         n, src, (long long)NONE_STRING_WORD, n, src, n, n, n, inst->res, n);
    } else if (shape->niche != MIR_NICHE_NONE) {
      uint32_t n = cx->next++;
      ms_strbuild_printf(cx->out, "  %%c%u = icmp ne i64 %%v%u, 0\n  %%v%u = zext i1 %%c%u to i64\n", n, src, inst->res, n);
    } else if (shape->alt == MIR_ALT_BOXED) {
      char base[24];
      emit_pointer(cx, src, base, sizeof base);
      ms_strbuild_printf(cx->out, "  %%v%u = load i64, ptr %s\n", inst->res, base);
    } else emit_copy_leaf(cx, inst->res, 0, src, 0);
    return true;
  }
  case MOP_AltPlain: {
    const MirTyData *from = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]));
    const MirTyData *to = mir_ty_data(cx->module, emit_value_type(cx, inst->res));
    if (from->kind == MK_ALTERNATIVE && to->kind == MK_ALTERNATIVE && cx->module->alts.ptr[from->id].ncases != cx->module->alts.ptr[to->id].ncases) {
      alt_retag(cx, inst, false);
      return true;
    }
    uint32_t count = (uint32_t)emit_value_leaves(cx, inst->res).len;
    for (uint32_t l = 0; l < count; l++) emit_copy_leaf(cx, inst->res, l, inst->args[0], l);
    return true;
  }
  case MOP_AltBorrow: alt_retag(cx, inst, true); return true;
  default: *handled = false; return true;
  }
}

/* ---- word leaves ---- */

bool emit_list_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  if ((MirOp)inst->op == MOP_Leaf) {
    *handled = true;
    emit_copy_leaf(cx, inst->res, 0, inst->args[0], mir_word_leaf((MirWord)inst->imm.a));
    return true;
  }
  *handled = false;
  return true;
}

/* ---- closures, interfaces, string/bytes ---- */

bool emit_closure_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  char env[40], at[24], callee[24], lead[48];
  switch ((MirOp)inst->op) {
  case MOP_FuncAddr: {
    MsStrBuild *out = cx->out, symbol = ms_strbuild_new();
    cx->out = &symbol;
    emit_function_symbol(cx, inst->imm.a);
    cx->out = out;
    emit_define_leaf(cx, inst->res, 0, MIR_LEAF_PTR, ms_strbuild_span(&symbol));
    ms_strbuild_free(&symbol);
    return true;
  }
  case MOP_ClosureCap:
  case MOP_ClosureCapAddr: {
    MirClosureLayout layout = mir_closure_layout(cx->layouts, cx->func);
    uint32_t index = inst->imm.a;
    if (index >= layout.ncaptures) { cx->why = "capture out of range"; return false; }
    uint32_t offset = layout.captures[index].offset;
    if (inst->op == MOP_ClosureCapAddr) { snprintf(at, sizeof at, "%u", offset); emit_define_offset(cx, inst->res, inst->args[0], at); }
    else if (layout.captures[index].leaves.len != 0) {
      emit_pointer(cx, inst->args[0], env, sizeof env);
      emit_load_value(cx, inst->res, emit_address(cx, env, offset).text);
    }
    return true;
  }
  case MOP_Call:
    if (!mir_call_ind(inst)) { *handled = false; return true; }
    emit_pointer(cx, inst->args[0], env, sizeof env);
    { uint32_t n = cx->next++; ms_strbuild_printf(cx->out, "  %%k%u = load ptr, ptr %s\n", n, emit_address(cx, env, 16).text); emit_register_name(callee, sizeof callee, "k", n); }
    snprintf(lead, sizeof lead, "ptr %s", env);
    emit_call_to(cx, inst, callee, lead);
    return true;
  default: *handled = false; return true;
  }
}

static void data_argument(EmitCx *cx, MirValue iface, char *out, size_t cap) {
  char data[40];
  emit_pointer(cx, iface, data, sizeof data);
  snprintf(out, cap, "ptr %s", data);
}

static void untag(EmitCx *cx, MirValue iface, char *out, size_t cap) {
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%t%u = and i64 %%v%u.1, %d\n", n, iface, -(MIR_IFACE_TAG_MASK + 1));
  emit_register_name(out, cap, "t", n);
}

static bool vtable_word(EmitCx *cx, uint32_t vtable, char *out, size_t cap) {
  if (cx->data == NULL || vtable >= cx->module->vtables.len) { cx->why = "vtable without static data"; return false; }
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%t%u = ptrtoint ptr ", n);
  emit_symbol(cx->out, cx->data->syms.ptr[cx->data->vtables.ptr[vtable]].name);
  ms_strbuild_append_text(cx->out, " to i64\n");
  emit_register_name(out, cap, "t", n);
  return true;
}

bool emit_iface_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  char table[24], object[40], callee[24], lead[48], bytes[24];
  switch ((MirOp)inst->op) {
  case MOP_IfaceNew:
  case MOP_IfaceBorrow: {
    MirTy type = emit_value_type(cx, inst->args[0]);
    bool framed = inst->op == MOP_IfaceBorrow && cx->borrowed != NULL && cx->borrowed[inst->res];
    if (!vtable_word(cx, inst->imm.a, table, sizeof table)) return false;
    uint32_t tag = framed ? MIR_IFACE_TAG_VIEW : (inst->op == MOP_IfaceNew ? MIR_IFACE_TAG_OWNED : MIR_IFACE_TAG_BOX);
    if (framed) {
      emit_text_name(object, sizeof object, "i", cx->cur_block, "_", cx->cur_index);
      ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr %s to i64\n", inst->res, object);
    } else {
      uint32_t size = mir_type_mem(cx->layouts, type).size;
      snprintf(bytes, sizeof bytes, "%u", size > 0 ? size : 1);
      emit_alloc(cx, inst->res, bytes, object, sizeof object);
    }
    if (emit_leaves(cx, type).len > 0) emit_store_value(cx, inst->args[0], object);
    ms_strbuild_printf(cx->out, "  %%v%u.1 = add i64 %s, %u\n", inst->res, table, tag);
    return true;
  }
  case MOP_IfaceOwn: {
    const MirTyData *data = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]));
    untag(cx, inst->args[0], table, sizeof table);
    const uint32_t n = cx->next++;
    ms_strbuild_printf(cx->out,
                       "  %%t%ua = add i64 %s, %u\n  %%p%u = inttoptr i64 %%t%ua to ptr\n  %%k%u = load i64, ptr %%p%u\n"
                       "  %%z%u = icmp eq i64 %%k%u, 0\n  %%m%u = select i1 %%z%u, i64 1, i64 %%k%u\n"
                       "  %%d%u = call ptr @msrt_alloc(i64 %%m%u)\n  %%v%u = ptrtoint ptr %%d%u to i64\n"
                       "  %%from%u = inttoptr i64 %%v%u to ptr\n  call void @llvm.memcpy.p0.p0.i64(ptr %%d%u, ptr %%from%u, i64 %%k%u, i1 false)\n"
                       "  %%v%u.1 = add i64 %s, %u\n",
                       n, table, 8 * (2 + cx->module->ifaces.ptr[data->id].nmethods), n, n, n, n, n, n, n, n, n,
                       n, n, inst->res, n, n, inst->args[0], n, n, n, inst->res, table, MIR_IFACE_TAG_BOX);
    return true;
  }
  case MOP_Call:
    if (!mir_call_method(inst)) { *handled = false; return true; }
    untag(cx, inst->args[0], table, sizeof table);
    { uint32_t n = cx->next++; ms_strbuild_printf(cx->out, "  %%p%u = inttoptr i64 %s to ptr\n", n, table); emit_register_name(table, sizeof table, "p", n); }
    { uint32_t code = cx->next++; ms_strbuild_printf(cx->out, "  %%k%u = load ptr, ptr %s\n", code, emit_address(cx, table, 8 * (1 + inst->imm.b)).text); emit_register_name(callee, sizeof callee, "k", code); }
    data_argument(cx, inst->args[0], lead, sizeof lead);
    emit_call_to(cx, inst, callee, lead);
    return true;
  case MOP_Clone: {
    const MirTyData *data = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]));
    if (data->kind != MK_IFACE) { *handled = false; return true; }
    untag(cx, inst->args[0], table, sizeof table);
    uint32_t n = cx->next++;
    data_argument(cx, inst->args[0], lead, sizeof lead);
    ms_strbuild_printf(cx->out, "  %%t%ua = add i64 %s, %u\n  %%p%u = inttoptr i64 %%t%ua to ptr\n  %%k%u = load ptr, ptr %%p%u\n"
                                "  %%c%u = call ptr %%k%u(%s)\n  %%v%u = ptrtoint ptr %%c%u to i64\n  %%v%u.1 = add i64 %s, 0\n",
                       n, table, 8 * (1 + cx->module->ifaces.ptr[data->id].nmethods), n, n, n, n, n, n, lead, inst->res, n, inst->res, table);
    return true;
  }
  case MOP_IfaceIs: {
    if (inst->imm.a >= cx->module->vtables.len) return false;
    const MirVtable *vt = &cx->module->vtables.ptr[inst->imm.a];
    untag(cx, inst->args[0], table, sizeof table);
    if (vt->type_id != 0) {
      const uint32_t n = cx->next++;
      ms_strbuild_printf(cx->out, "  %%t%uid = add i64 %s, %u\n  %%p%uid = inttoptr i64 %%t%uid to ptr\n"
                                  "  %%k%uid = load i64, ptr %%p%uid, align 8\n  %%v%u = icmp eq i64 %%k%uid, %lld\n",
                         n, table, (vt->nmethods + 3) * 8, n, n, n, n, inst->res, n, (long long)vt->type_id);
      return true;
    }
    char want[24];
    if (!vtable_word(cx, inst->imm.a, want, sizeof want)) return false;
    ms_strbuild_printf(cx->out, "  %%v%u = icmp eq i64 %s, %s\n", inst->res, table, want);
    return true;
  }
  case MOP_IfaceDestroy:
    untag(cx, inst->args[0], table, sizeof table);
    data_argument(cx, inst->args[0], lead, sizeof lead);
    { uint32_t n = cx->next++; ms_strbuild_printf(cx->out, "  %%p%u = inttoptr i64 %s to ptr\n  %%k%u = load ptr, ptr %%p%u\n  call void %%k%u(%s)\n", n, table, n, n, n, lead); }
    return true;
  default: *handled = false; return true;
  }
}

bool emit_string_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  uint32_t n = cx->next++;
  switch ((MirOp)inst->op) {
  case MOP_StrBytes:
    ms_strbuild_printf(cx->out,
                       "  %%o%uk = lshr i64 %%v%u.1, %d\n  %%o%ui = icmp eq i64 %%o%uk, %u\n"
                       "  %%o%us = lshr i64 %%v%u.1, %d\n  %%o%ush = and i64 %%o%us, %d\n"
                       "  %%o%ul = and i64 %%v%u.1, %llu\n  %%v%u = select i1 %%o%ui, i64 %%o%ush, i64 %%o%ul\n",
                       n, inst->args[0], MS_STRING_TAG_SHIFT, n, n, MS_STRING_TAG_INLINE,
                       n, inst->args[0], MS_STRING_INLINE_SHIFT, n, n, MS_STRING_INLINE_MAX,
                       n, inst->args[0], (unsigned long long)MS_STRING_LENGTH_MASK, inst->res, n, n, n);
    return true;
  case MOP_StrData: {
    char base[32];
    emit_text_name(base, sizeof base, "y", cx->cur_block, "_", cx->cur_index);
    ms_strbuild_printf(cx->out,
                       "  store i64 %%v%u, ptr %s\n  %%o%ua = getelementptr i8, ptr %s, i64 8\n"
                       "  store i64 %%v%u.1, ptr %%o%ua\n  %%o%uk = lshr i64 %%v%u.1, %d\n"
                       "  %%o%ui = icmp eq i64 %%o%uk, %u\n  %%o%uy = inttoptr i64 %%v%u to ptr\n"
                       "  %%o%ux = select i1 %%o%ui, ptr %s, ptr %%o%uy\n",
                       inst->args[0], base, n, base, inst->args[0], n, n, inst->args[0], MS_STRING_TAG_SHIFT,
                       n, n, MS_STRING_TAG_INLINE, n, inst->args[0], n, n, base, n);
    emit_text_name(base, sizeof base, "o", n, "x", MIR_NONE);
    emit_define_leaf(cx, inst->res, 0, MIR_LEAF_PTR, ms_span_of_text(base));
    return true;
  }
  case MOP_MemCopy: {
    char to[40], from[40];
    emit_pointer(cx, inst->args[0], to, sizeof to);
    emit_pointer(cx, inst->args[1], from, sizeof from);
    ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %%v%u, i1 false)\n", to, from, inst->args[2]);
    return true;
  }
  case MOP_Lit:
  case MOP_ConstView: {
    if (mir_lit_str(inst)) { *handled = false; return true; }
    uint32_t id = (uint32_t)inst->imm.i;
    bool is_bytes = mir_lit_bytes(inst);
    uint32_t count = is_bytes ? (uint32_t)cx->module->blobs.ptr[id].len : cx->module->list_consts.ptr[id].count;
    const bool is_map = !is_bytes && mir_ty_is_map_or_set(cx->module, mir_value_ty(cx->func, inst->res));
    if (count == 0) {
      ms_strbuild_printf(cx->out, "  %%v%u = add i64 0, 0\n", inst->res);
      for (uint32_t word = 1; word < (is_map ? MIR_MAP_WORDS : 3u); word++)
        ms_strbuild_printf(cx->out, "  %%v%u.%u = add i64 0, 0\n", inst->res, word);
      return true;
    }
    uint32_t sym = cx->data == NULL ? MIR_NONE : (is_bytes ? cx->data->blobs.ptr[id] : cx->data->list_consts.ptr[id]);
    if (sym == MIR_NONE) { cx->why = "constant data without a symbol"; return false; }
    ms_strbuild_printf(cx->out, "  %%t%u = ptrtoint ptr ", n);
    emit_symbol(cx->out, cx->data->syms.ptr[sym].name);
    if (!is_bytes && mir_ty_is_map_or_set(cx->module, mir_value_ty(cx->func, inst->res))) {
      ms_strbuild_append_text(cx->out, " to i64\n");
      for (uint32_t word = 0; word < MIR_MAP_WORDS; word++) {
        ms_strbuild_printf(cx->out, "  %%o%up%u = add i64 %%t%u, %u\n  %%o%uq%u = inttoptr i64 %%o%up%u to ptr\n  %%v%u", n, word, n, word * 8, n, word, n, word, inst->res);
        if (word != 0) ms_strbuild_printf(cx->out, ".%u", word);
        ms_strbuild_printf(cx->out, " = load i64, ptr %%o%uq%u\n", n, word);
      }
      return true;
    }
    ms_strbuild_printf(cx->out, " to i64\n  %%v%u = add i64 %%t%u, 0\n  %%v%u.1 = add i64 0, %u\n  %%v%u.2 = add i64 0, 0\n",
                       inst->res, n, inst->res, count, inst->res);
    return true;
  }
  default: *handled = false; return true;
  }
}
