/* Owns records (inline and indirect), alternatives, optionals, and unchecked lists. */
#include "compiler/emit/emit_cx.h"

#include "abi/layout.h"
#include "base/alloc.h"
#include "base/fatal.h"

typedef struct EmitIf { uint32_t id, head, join; } EmitIf;

static EmitIf emit_if_begin(EmitCx *cx, const char *condition) {
  EmitIf branch = {.id = cx->next++, .head = cx->cur_part, .join = ++cx->cur_part};
  ms_strbuild_printf(cx->out, "  br i1 %s, label %%i%u, label %%", condition, branch.id);
  emit_label(cx->out, cx->cur_block, branch.join);
  ms_strbuild_printf(cx->out, "\ni%u:\n", branch.id);
  return branch;
}

static void emit_if_end(EmitCx *cx, const EmitIf *branch) {
  ms_strbuild_append_text(cx->out, "  br label %");
  emit_label(cx->out, cx->cur_block, branch->join);
  ms_strbuild_append_byte(cx->out, '\n');
  emit_label(cx->out, cx->cur_block, branch->join);
  ms_strbuild_append_text(cx->out, ":\n");
}

static void emit_if_phi(EmitCx *cx, const EmitIf *branch, const char *dst, const char *value) {
  ms_strbuild_printf(cx->out, "  %s = phi i64 [0, %%", dst);
  emit_label(cx->out, cx->cur_block, branch->head);
  ms_strbuild_printf(cx->out, "], [%s, %%i%u]\n", value, branch->id);
}

/* ---- records (inline and indirect) ---- */

static uint32_t packed_bytes(EmitCx *cx, MirValue value, uint32_t at, bool *aligned) {
  MsSpan leaves = emit_value_leaves(cx, value);
  uint32_t *offsets = emit_leaf_offsets(cx, value);
  const MirMemLayout layout = mir_mem_layout(leaves, NULL);
  *aligned = at % layout.align == 0;
  const uint32_t bytes = leaves.len == 0 ? 0 : offsets[leaves.len - 1] + mir_leaf_size(leaves.ptr[leaves.len - 1]);
  ms_free(offsets);
  return bytes;
}

static bool held_record_new(EmitCx *cx, const MirInst *inst) {
  if (!emit_wide_held(cx, inst->res)) return false;
  MsSpan leaves = emit_value_leaves(cx, inst->res);
  uint32_t *offsets = emit_leaf_offsets(cx, inst->res);
  uint32_t at = 0;
  bool ok = true;
  for (uint32_t arg = 0; ok && arg < inst->nargs; arg++) {
    bool aligned = true;
    char from[24];
    if (emit_wide_address(cx, inst->args[arg], from, sizeof from)) {
      (void)packed_bytes(cx, inst->args[arg], offsets[at], &aligned);
      aligned = aligned && !emit_wide_shares_cell(cx, inst->args[arg], inst->res);
    }
    ok = aligned;
    at += (uint32_t)emit_value_leaves(cx, inst->args[arg]).len;
  }
  char cell[24];
  if (!ok || !emit_wide_result(cx, inst->res, cell, sizeof cell)) {
    ms_free(offsets);
    return false;
  }
  at = 0;
  for (uint32_t arg = 0; arg < inst->nargs; arg++) {
    const MirValue field = inst->args[arg];
    const uint32_t count = (uint32_t)emit_value_leaves(cx, field).len;
    char from[24];
    if (count > 0 && emit_wide_address(cx, field, from, sizeof from)) {
      bool aligned = true;
      const uint32_t bytes = packed_bytes(cx, field, offsets[at], &aligned);
      ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n",
                         emit_address(cx, cell, offsets[at]).text, from, bytes);
      at += count;
      continue;
    }
    for (uint32_t leaf = 0; leaf < count; leaf++, at++) {
      emit_store_leaf(cx, leaves.ptr[at], field, leaf, emit_address(cx, cell, offsets[at]));
    }
  }
  ms_free(offsets);
  return true;
}

static bool held_record_set(EmitCx *cx, const MirInst *inst, uint32_t start, uint32_t count) {
  char from[24], to[24];
  if (!emit_wide_address(cx, inst->args[0], from, sizeof from) || emit_wide_held(cx, inst->args[1]) ||
      !emit_wide_result(cx, inst->res, to, sizeof to)) {
    return false;
  }
  if (!emit_wide_same_cell(cx, inst->args[0], inst->res)) {
    ms_strbuild_printf(cx->out, "  call void @llvm.%s.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n",
                       emit_wide_shares_cell(cx, inst->args[0], inst->res) ? "memmove" : "memcpy", to, from,
                       emit_slot_bytes(cx, emit_value_type(cx, inst->res)));
  }
  MsSpan leaves = emit_value_leaves(cx, inst->res);
  uint32_t *offsets = emit_leaf_offsets(cx, inst->res);
  for (uint32_t leaf = 0; leaf < count; leaf++) {
    emit_store_leaf(cx, leaves.ptr[start + leaf], inst->args[1], leaf, emit_address(cx, to, offsets[start + leaf]));
  }
  ms_free(offsets);
  return true;
}

static bool held_record_get(EmitCx *cx, const MirInst *inst, uint32_t start, uint32_t count) {
  char from[24], to[24];
  if (count == 0 || !emit_wide_held(cx, inst->res) || !emit_wide_address(cx, inst->args[0], from, sizeof from)) return false;
  uint32_t *source = emit_leaf_offsets(cx, inst->args[0]), *result = emit_leaf_offsets(cx, inst->res);
  bool same = source[start] >= result[0] && result[0] == 0;
  for (uint32_t leaf = 1; leaf < count && same; leaf++) same = source[start + leaf] - source[start] == result[leaf] - result[0];
  const uint32_t offset = source[start];
  bool aligned = true;
  const uint32_t bytes = packed_bytes(cx, inst->res, 0, &aligned);
  same = same && emit_wide_result(cx, inst->res, to, sizeof to);
  ms_free(source);
  ms_free(result);
  if (!same) return false;
  if (offset != 0 || !emit_wide_same_cell(cx, inst->args[0], inst->res)) {
    ms_strbuild_printf(cx->out, "  call void @llvm.memmove.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n",
                       to, emit_address(cx, from, offset).text, bytes);
  }
  return true;
}

static bool is_indirect_record(const EmitCx *cx, MirTy type) {
  const MirTyData *data = mir_ty_data(cx->module, type);
  return data->kind == MK_TYPE && cx->module->type_defs.ptr[data->id].indirect;
}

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
  ms_strbuild_printf(out, "  %%u%u = or i64 %%v%u, %%v%u.%u\n  %%u%ub = icmp ne i64 %%u%u, 0\n",
                     n, value, value, MIR_MAP_WORDS - 1, n, n);
  char cond[24], base[24], hdr[24], made[24];
  emit_text_name(cond, sizeof cond, "u", n, "b", MIR_NONE);
  EmitIf branch = emit_if_begin(cx, cond);
  ms_strbuild_printf(out, "  %%q%u = call i64 @msrt_alloc(i64 %u)\n  %%p%u = inttoptr i64 %%q%u to ptr\n",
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
  char base[24];
  switch ((MirOp)inst->op) {
  case MOP_TypeNew:
    if (is_indirect_record(cx, emit_value_type(cx, inst->res))) {
      MirRecordBlock block = mir_record_block(cx->layouts, mir_ty_data(cx->module, emit_value_type(cx, inst->res))->id);
      ms_strbuild_printf(cx->out, "  %%v%u = call i64 @msrt_alloc(i64 %u)\n", inst->res, block.size > 0 ? block.size : 1);
      emit_pointer(cx, inst->res, base, sizeof base);
      for (uint32_t f = 0; f < inst->nargs; f++) {
        if (!block.boxed[f]) store_field(cx, &block, base, f, inst->args[f]);
        else {
          uint32_t hdr = header_store(cx, inst->args[f]);
          ms_strbuild_printf(cx->out, "  store i64 %%h%u, ptr %s\n", hdr,
                             emit_address(cx, base, block.offsets[block.starts[f]]).text);
        }
      }
      return true;
    }
    if (!held_record_new(cx, inst)) {
      uint32_t at = 0;
      for (uint32_t arg = 0; arg < inst->nargs; arg++) {
        uint32_t count = (uint32_t)emit_value_leaves(cx, inst->args[arg]).len;
        for (uint32_t leaf = 0; leaf < count; leaf++) emit_copy_leaf(cx, inst->res, at++, inst->args[arg], leaf);
      }
    }
    return true;
  case MOP_TypeGet:
    if (is_indirect_record(cx, emit_value_type(cx, inst->args[0]))) {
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
        for (uint32_t w = 0; w < MIR_MAP_WORDS; w++) {
          ms_strbuild_printf(cx->out, "  %%w%u_%u = load i64, ptr %s\n", branch.id, w, emit_address(cx, hdr, w * 8).text);
        }
        emit_if_end(cx, &branch);
        for (uint32_t w = 0; w < MIR_MAP_WORDS; w++) {
          emit_text_name(dst, sizeof dst, "v", inst->res, w == 0 ? NULL : ".", w == 0 ? MIR_NONE : w);
          emit_text_name(loaded, sizeof loaded, "w", branch.id, "_", w);
          emit_if_phi(cx, &branch, dst, loaded);
        }
        return true;
      }
      uint32_t count = (uint32_t)emit_leaves(cx, block.def->fields[f].ty).len;
      if (!emit_wide_fill(cx, inst->res, base, block.offsets + block.starts[f])) {
        for (uint32_t leaf = 0; leaf < count; leaf++) {
          uint32_t slot = block.starts[f] + leaf;
          emit_load_leaf(cx, block.leaves.ptr[slot], inst->res, leaf, emit_address(cx, base, block.offsets[slot]));
        }
      }
      return true;
    }
    {
      uint32_t start = 0, count = 0;
      if (!mir_record_field_span(cx->layouts, emit_value_type(cx, inst->args[0]), inst->imm.b, &start, &count)) {
        cx->why = "record behind a pointer";
        return false;
      }
      if (!held_record_get(cx, inst, start, count)) {
        for (uint32_t leaf = 0; leaf < count; leaf++) emit_copy_leaf(cx, inst->res, leaf, inst->args[0], start + leaf);
      }
      return true;
    }
  case MOP_TypeSet:
    if (is_indirect_record(cx, emit_value_type(cx, inst->args[0]))) {
      MirRecordBlock block = mir_record_block(cx->layouts, mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]))->id);
      emit_pointer(cx, inst->args[0], base, sizeof base);
      uint32_t f = inst->imm.b;
      if (block.boxed[f]) {
        const EmitAddr slot = emit_address(cx, base, block.offsets[block.starts[f]]);
        free_header(cx, slot);
        uint32_t hdr = header_store(cx, inst->args[1]);
        ms_strbuild_printf(cx->out, "  store i64 %%h%u, ptr %s\n", hdr, slot.text);
      } else {
        store_field(cx, &block, base, f, inst->args[1]);
      }
      ms_strbuild_printf(cx->out, "  %%v%u = add i64 %%v%u, 0\n", inst->res, inst->args[0]);
      return true;
    }
    {
      uint32_t total = (uint32_t)emit_value_leaves(cx, inst->args[0]).len, start = 0, count = 0;
      if (!mir_record_field_span(cx->layouts, emit_value_type(cx, inst->args[0]), inst->imm.b, &start, &count)) {
        cx->why = "record behind a pointer";
        return false;
      }
      if (!held_record_set(cx, inst, start, count)) {
        for (uint32_t leaf = 0; leaf < total; leaf++) {
          if (leaf >= start && leaf < start + count) emit_copy_leaf(cx, inst->res, leaf, inst->args[1], leaf - start);
          else emit_copy_leaf(cx, inst->res, leaf, inst->args[0], leaf);
        }
      }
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
  default:
    break;
  }
  *handled = false;
  return true;
}

/* ---- alternatives and optionals ---- */

#define NONE_STRING_WORD ((uint64_t)MS_STRING_TAG_STATIC << MS_STRING_TAG_SHIFT)

void emit_alt_payload_run(EmitCx *cx, const MirInst *inst, uint32_t *first, uint32_t *end, uint32_t *operand_out,
                          uint32_t *source_out) {
  const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
  const uint32_t case_index = inst->imm.b;
  MsSpan leaves = emit_value_leaves(cx, inst->res);
  uint32_t run_first = 0, run_end = 0, run_operand = 0, run_source = 0;
  for (uint32_t leaf = 1; leaf < leaves.len; leaf++) {
    uint32_t operand = 0, source = 0;
    if (!mir_alt_slot_source(fields, case_index, leaf, &operand, &source)) continue;
    if (run_end == leaf && operand == run_operand && source == run_source + (leaf - run_first)) {
      run_end++;
    } else if (run_end == 0 || run_end - run_first < 2) {
      run_first = leaf;
      run_end = leaf + 1;
      run_operand = operand;
      run_source = source;
    }
  }
  *first = run_first; *end = run_end; *operand_out = run_operand; *source_out = run_source;
}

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
  if (count > 1 && emit_wide_move_leaves(cx, inst->res, 1, inst->args[0], 1, count - 1)) return;
  for (uint32_t leaf = 1; leaf < count; leaf++) emit_copy_leaf(cx, inst->res, leaf, inst->args[0], leaf);
}

bool emit_option_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_AltNew:
  case MOP_AltView: {
    const MirShape *shape = mir_shape(cx->layouts, emit_value_type(cx, inst->res));
    const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
    uint32_t case_index = inst->imm.b;
    if (shape->alt == MIR_ALT_BOXED) {
      if (fields->case_start[case_index + 1] == fields->case_start[case_index]) {
        uint32_t symbol = cx->data == NULL ? MIR_NONE : mir_data_unit(cx->data, inst->imm.a, case_index);
        if (symbol == MIR_NONE) { cx->why = "alt.new without a unit block"; return false; }
        ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr ", inst->res);
        emit_symbol(cx->out, cx->data->syms.ptr[symbol].name);
        ms_strbuild_append_text(cx->out, " to i64\n");
        return true;
      }
      uint32_t *offsets = mir_block_offsets(cx->arena, shape);
      ms_strbuild_printf(cx->out, "  %%v%u = call i64 @msrt_alloc(i64 %u)\n", inst->res, mir_mem_layout(shape->block, NULL).size);
      char base[24];
      emit_pointer(cx, inst->res, base, sizeof base);
      ms_strbuild_printf(cx->out, "  store i64 %u, ptr %s\n", case_index, emit_address(cx, base, offsets[0]).text);
      uint32_t first = fields->case_start[case_index];
      for (uint32_t f = first; f < fields->case_start[case_index + 1]; f++) {
        for (uint32_t leaf = 0; leaf < fields->fields[f].nleaves; leaf++) {
          uint32_t slot = fields->fields[f].leaves[leaf];
          emit_store_leaf(cx, shape->block.ptr[slot], inst->args[f - first], leaf, emit_address(cx, base, offsets[slot]));
        }
      }
      return true;
    }
    if (emit_wide_alt_inline(cx, inst, fields)) return true;
    MsSpan leaves = emit_value_leaves(cx, inst->res);
    ms_strbuild_printf(cx->out, "  %%v%u = add i64 %u, 0\n", inst->res, case_index);
    uint32_t run_first = 0, run_end = 0, run_op = 0, run_src = 0;
    emit_alt_payload_run(cx, inst, &run_first, &run_end, &run_op, &run_src);
    if (run_end - run_first < 2 || !emit_wide_move_leaves(cx, inst->res, run_first, inst->args[run_op], run_src, run_end - run_first)) {
      run_first = run_end = 0;
    }
    for (uint32_t leaf = 1; leaf < leaves.len; leaf++) {
      uint32_t operand = 0, source = 0;
      if (leaf >= run_first && leaf < run_end) continue;
      if (mir_alt_slot_source(fields, case_index, leaf, &operand, &source)) emit_copy_leaf(cx, inst->res, leaf, inst->args[operand], source);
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
      bool contiguous = field->nleaves >= 2;
      for (uint32_t l = 1; l < field->nleaves && contiguous; l++) contiguous = field->leaves[l] == field->leaves[0] + l;
      if (contiguous && emit_wide_move_leaves(cx, inst->res, 0, inst->args[0], field->leaves[0], field->nleaves)) return true;
      for (uint32_t l = 0; l < field->nleaves; l++) emit_copy_leaf(cx, inst->res, l, inst->args[0], field->leaves[l]);
      return true;
    }
    uint32_t *offsets = mir_block_offsets(cx->arena, shape);
    char base[24];
    emit_pointer(cx, inst->args[0], base, sizeof base);
    for (uint32_t l = 0; l < field->nleaves; l++) {
      uint32_t slot = field->leaves[l];
      emit_load_leaf(cx, shape->block.ptr[slot], inst->res, l, emit_address(cx, base, offsets[slot]));
    }
    return true;
  }
  case MOP_AltTag:
    if (mir_shape(cx->layouts, emit_value_type(cx, inst->args[0]))->alt != MIR_ALT_BOXED) {
      emit_copy_leaf(cx, inst->res, 0, inst->args[0], 0);
    } else {
      char base[24];
      emit_pointer(cx, inst->args[0], base, sizeof base);
      ms_strbuild_printf(cx->out, "  %%v%u = load i64, ptr %s\n", inst->res, base);
    }
    return true;
  case MOP_AltPlain: {
    const MirTyData *from = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]));
    const MirTyData *to = mir_ty_data(cx->module, emit_value_type(cx, inst->res));
    if (from->kind == MK_ALT && to->kind == MK_ALT && cx->module->alts.ptr[from->id].ncases != cx->module->alts.ptr[to->id].ncases) {
      alt_retag(cx, inst, false);
      return true;
    }
    uint32_t count = (uint32_t)emit_value_leaves(cx, inst->res).len;
    if (!emit_wide_move_leaves(cx, inst->res, 0, inst->args[0], 0, count)) {
      for (uint32_t l = 0; l < count; l++) emit_copy_leaf(cx, inst->res, l, inst->args[0], l);
    }
    return true;
  }
  case MOP_AltBorrow: alt_retag(cx, inst, true); return true;
  case MOP_OptNone:
    if (emit_wide_opt_none(cx, inst->res)) return true;
    if (mir_is_str_like(cx->layouts, emit_value_type(cx, inst->res))) {
      ms_strbuild_printf(cx->out, "  %%v%u = add i64 0, 0\n  %%v%u.1 = add i64 %lld, 0\n",
                         inst->res, inst->res, (long long)NONE_STRING_WORD);
      return true;
    }
    {
      MsSpan leaves = emit_value_leaves(cx, inst->res);
      for (uint32_t l = 0; l < leaves.len; l++) emit_zero_leaf(cx, inst->res, l, leaves.ptr[l]);
    }
    return true;
  case MOP_OptIsSome: {
    MirValue src = inst->args[0];
    MsSpan leaves = emit_value_leaves(cx, src);
    if (mir_is_str_like(cx->layouts, emit_value_type(cx, src))) {
      uint32_t n = cx->next++;
      ms_strbuild_printf(cx->out, "  %%t%u = xor i64 %%v%u.1, %lld\n  %%o%u = or i64 %%v%u, %%t%u\n  %%v%u = icmp ne i64 %%o%u, 0\n",
                         n, src, (long long)NONE_STRING_WORD, n, src, n, inst->res, n);
    } else if (leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_I64) {
      ms_strbuild_printf(cx->out, "  %%v%u = icmp ne i64 %%v%u, 0\n", inst->res, src);
    } else {
      emit_copy_leaf(cx, inst->res, 0, src, 0);
    }
    return true;
  }
  case MOP_OptSome:
  case MOP_OptView: {
    MirTy inner = mir_ty_data(cx->module, emit_value_type(cx, inst->res))->elem;
    if (mir_layouts_opt_boxed(cx->layouts, inner)) {
      MsSpan leaves = emit_leaves(cx, inner);
      uint32_t size = mir_mem_layout(leaves, NULL).size;
      ms_strbuild_printf(cx->out, "  %%v%u = call i64 @msrt_alloc(i64 %u)\n", inst->res, size > 0 ? size : 1);
      char base[24];
      emit_pointer(cx, inst->res, base, sizeof base);
      if (leaves.len != 0) emit_store_value(cx, inst->args[0], base);
      return true;
    }
    uint32_t at = 0;
    if (mir_opt_has_flag(cx->layouts, emit_value_type(cx, inst->res))) {
      ms_strbuild_printf(cx->out, "  %%v%u = or i1 false, true\n", inst->res);
      at = 1;
    }
    uint32_t count = (uint32_t)emit_value_leaves(cx, inst->args[0]).len;
    if (!emit_wide_move_leaves(cx, inst->res, at, inst->args[0], 0, count)) {
      for (uint32_t l = 0; l < count; l++) emit_copy_leaf(cx, inst->res, at + l, inst->args[0], l);
    }
    return true;
  }
  case MOP_OptGet: {
    MirTy inner = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]))->elem;
    if (mir_layouts_opt_boxed(cx->layouts, inner)) {
      char base[24];
      emit_pointer(cx, inst->args[0], base, sizeof base);
      emit_load_value(cx, inst->res, base);
      return true;
    }
    uint32_t skip = mir_opt_has_flag(cx->layouts, emit_value_type(cx, inst->args[0])) ? 1 : 0;
    uint32_t count = (uint32_t)emit_value_leaves(cx, inst->res).len;
    if (!emit_wide_move_leaves(cx, inst->res, 0, inst->args[0], skip, count)) {
      for (uint32_t l = 0; l < count; l++) emit_copy_leaf(cx, inst->res, l, inst->args[0], skip + l);
    }
    return true;
  }
  default:
    *handled = false;
    return true;
  }
}

/* ---- unchecked lists ---- */

static const char *elem_tbaa(const EmitCx *cx, MirTy elem) {
  switch ((MirTyKind)mir_ty_data(cx->module, elem)->kind) {
  case MK_BOOL: case MK_INT: case MK_FLOAT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_FLOAT32: case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64:
    return ", !tbaa !900002";
  case MK_TYPE:
    return mir_needs_drop(cx->module, elem) ? NULL : ", !tbaa !900002";
  default:
    return NULL;
  }
}

static void element_base(EmitCx *cx, MirValue list, const char *index, uint32_t size, char *out, size_t cap) {
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%t%u = mul i64 %s, %u\n  %%lb%u = inttoptr i64 %%v%u to ptr\n"
                              "  %%p%u = getelementptr i8, ptr %%lb%u, i64 %%t%u\n",
                     n, index, size, n, list, n, n, n);
  emit_register_name(out, cap, "p", n);
}

static void store_element(EmitCx *cx, MirValue list, MirValue element, const char *base) {
  cx->tbaa = elem_tbaa(cx, mir_list_elem(cx->module, emit_value_type(cx, list)));
  emit_store_value(cx, element, base);
  cx->tbaa = NULL;
}

bool emit_list_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  MsStrBuild *out = cx->out;
  char base[24], index[24];
  switch ((MirOp)inst->op) {
  case MOP_ListNew: {
    uint32_t size = mir_list_elem_size(cx->layouts, emit_value_type(cx, inst->res)), n = cx->next++, from = cx->cur_part;
    cx->cur_part += 1;
    ms_strbuild_printf(out, "  %%o%ub = mul i64 %%v%u, %u\n  %%o%us = icmp ne i64 %%v%u, 0\n"
                            "  br i1 %%o%us, label %%ln%u, label %%",
                       n, inst->args[0], size > 0 ? size : 1, n, inst->args[0], n, n);
    emit_label(out, cx->cur_block, cx->cur_part);
    ms_strbuild_printf(out, "\nln%u:\n  %%o%up = call i64 @msrt_alloc(i64 %%o%ub)\n  br label %%", n, n, n);
    emit_label(out, cx->cur_block, cx->cur_part);
    ms_strbuild_append_byte(out, '\n');
    emit_label(out, cx->cur_block, cx->cur_part);
    ms_strbuild_printf(out, ":\n  %%v%u = phi i64 [ %%o%up, %%ln%u ], [ 0, %%", inst->res, n, n);
    emit_label(out, cx->cur_block, from);
    ms_strbuild_printf(out, " ]\n  %%v%u.%u = add i64 0, 0\n", inst->res, MIR_LIST_LEN_LEAF);
    emit_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, inst->args[0], 0);
    return true;
  }
  case MOP_ListLit: {
    uint32_t size = mir_list_elem_size(cx->layouts, emit_value_type(cx, inst->res));
    if (inst->nargs == 0) {
      ms_strbuild_printf(out, "  %%v%u = add i64 0, 0\n  %%v%u.1 = add i64 0, 0\n  %%v%u.2 = add i64 0, 0\n",
                         inst->res, inst->res, inst->res);
      return true;
    }
    ms_strbuild_printf(out, "  %%v%u = call i64 @msrt_alloc(i64 %u)\n", inst->res, inst->nargs * (size > 0 ? size : 1));
    for (uint32_t arg = 0; arg < inst->nargs; arg++) {
      uint32_t n = cx->next++;
      ms_strbuild_printf(out, "  %%a%u = add i64 %%v%u, %u\n  %%p%u = inttoptr i64 %%a%u to ptr\n",
                         n, inst->res, arg * size, n, n);
      emit_register_name(base, sizeof base, "p", n);
      emit_store_value(cx, inst->args[arg], base);
    }
    ms_strbuild_printf(out, "  %%v%u.1 = add i64 0, %u\n  %%v%u.2 = add i64 0, %u\n",
                       inst->res, inst->nargs, inst->res, inst->nargs);
    return true;
  }
  case MOP_ListSetU:
  case MOP_ListPushU:
  case MOP_ListDropLast:
  case MOP_ListGrow: {
    uint32_t size = mir_list_elem_size(cx->layouts, emit_value_type(cx, inst->args[0]));
    if (inst->op == MOP_ListGrow) {
      uint32_t n = cx->next++;
      ms_strbuild_printf(out, "  %%t%u = icmp eq i64 %%v%u.%u, 0\n  %%q%u = select i1 %%t%u, i64 0, i64 %%v%u\n"
                              "  %%gb%u = mul i64 %%v%u, %u\n  %%v%u = call i64 @msrt_realloc(i64 %%q%u, i64 %%gb%u)\n",
                         n, inst->args[0], MIR_LIST_CAP_LEAF, n, n, inst->args[0], n, inst->args[1], size > 0 ? size : 1,
                         inst->res, n, n);
      emit_copy_leaf(cx, inst->res, MIR_LIST_LEN_LEAF, inst->args[0], MIR_LIST_LEN_LEAF);
      emit_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, inst->args[1], 0);
      return true;
    }
    if (inst->op == MOP_ListDropLast) {
      emit_copy_leaf(cx, inst->res, 0, inst->args[0], 0);
      emit_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, inst->args[0], MIR_LIST_CAP_LEAF);
      ms_strbuild_printf(out, "  %%v%u.%u = sub i64 %%v%u.%u, 1\n", inst->res, MIR_LIST_LEN_LEAF, inst->args[0], MIR_LIST_LEN_LEAF);
      return true;
    }
    if (inst->op == MOP_ListSetU) emit_register_name(index, sizeof index, "v", inst->args[1]);
    else emit_text_name(index, sizeof index, "v", inst->args[0], ".", MIR_LIST_LEN_LEAF);
    element_base(cx, inst->args[0], index, size, base, sizeof base);
    emit_copy_leaf(cx, inst->res, 0, inst->args[0], 0);
    emit_copy_leaf(cx, inst->res, MIR_LIST_CAP_LEAF, inst->args[0], MIR_LIST_CAP_LEAF);
    if (inst->op == MOP_ListSetU) {
      emit_copy_leaf(cx, inst->res, MIR_LIST_LEN_LEAF, inst->args[0], MIR_LIST_LEN_LEAF);
      store_element(cx, inst->args[0], inst->args[2], base);
    } else {
      ms_strbuild_printf(out, "  %%v%u.%u = add i64 %%v%u.%u, 1\n", inst->res, MIR_LIST_LEN_LEAF, inst->args[0], MIR_LIST_LEN_LEAF);
      store_element(cx, inst->args[0], inst->args[1], base);
    }
    return true;
  }
  case MOP_ListGetU:
  case MOP_ListTake:
  case MOP_ListAddrU: {
    MirTy elem = mir_list_elem(cx->module, emit_value_type(cx, inst->args[0]));
    uint32_t n = cx->next++, stride = mir_type_mem(cx->layouts, elem).size;
    ms_strbuild_printf(out, "  %%e%u = mul i64 %%v%u, %u\n  %%e%ub = inttoptr i64 %%v%u to ptr\n"
                            "  %%e%up = getelementptr i8, ptr %%e%ub, i64 %%e%u\n",
                       n, inst->args[1], stride, n, inst->args[0], n, n, n);
    emit_text_name(base, sizeof base, "e", n, "p", MIR_NONE);
    if (inst->op == MOP_ListAddrU) {
      ms_strbuild_printf(out, "  %%v%u = ptrtoint ptr %s to i64\n", inst->res, base);
      return true;
    }
    cx->tbaa = elem_tbaa(cx, elem);
    emit_load_value(cx, inst->res, base);
    cx->tbaa = NULL;
    return true;
  }
  case MOP_ListLen: emit_copy_leaf(cx, inst->res, 0, inst->args[0], MIR_LIST_LEN_LEAF); return true;
  case MOP_ListCap: emit_copy_leaf(cx, inst->res, 0, inst->args[0], MIR_LIST_CAP_LEAF); return true;
  default:
    *handled = false;
    return true;
  }
}
