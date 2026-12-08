#include "compiler/emit/emit_cx.h"

#include "base/alloc.h"
#include "base/fatal.h"
#include "compiler/mir/mir_pass.h"
#include "abi/layout.h"

typedef struct EmitIf {
  uint32_t id, head, join;
} EmitIf;

/* Owns records: inline records as runs of leaves, and records behind a pointer as heap blocks the way the
 * runtime lays them out. Reading, building or freeing a collection field branches, ending the current piece. */



/* ---- the one-block `if` ---- */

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

/* `<dst> = phi i64 [0, %head], [<value>, %i<id>]`: a word that is zero when the side was skipped. */
static void emit_if_phi(EmitCx *cx, const EmitIf *branch, const char *dst, const char *value) {
  ms_strbuild_printf(cx->out, "  %s = phi i64 [0, %%", dst);
  emit_label(cx->out, cx->cur_block, branch->head);
  ms_strbuild_printf(cx->out, "], [%s, %%i%u]\n", value, branch->id);
}

/* ---- inline records ---- */

/* The leaf range `[start, start + count)` that field `field` of record type `type` occupies in a value of that
 * type. False when `type` is not a record held as leaves. */
static bool field_span(EmitCx *cx, MirTy type, uint32_t field, uint32_t *start, uint32_t *count) {
  const MirTyData *data = mir_ty_data(cx->module, type);
  if (data->kind != MK_TYPE || cx->module->type_defs.ptr[data->id].indirect) {
    cx->why = "record behind a pointer";
    return false;
  }
  const MirTypeDef *def = &cx->module->type_defs.ptr[data->id];
  *start = 0;
  for (uint32_t earlier = 0; earlier < field; earlier++) {
    *start += (uint32_t)emit_leaves(cx, def->fields[earlier].ty).len;
  }
  *count = (uint32_t)emit_leaves(cx, def->fields[field].ty).len;
  return true;
}

/* Bytes of the leaves of `value` without the padding after the last (a copy of it must not reach the next field);
 * `aligned` receives whether a copy at `at` keeps each leaf's natural alignment. */
static uint32_t packed_bytes(EmitCx *cx, MirValue value, uint32_t at, bool *aligned) {
  MsSpan leaves = emit_value_leaves(cx, value);
  uint32_t *offsets = emit_leaf_offsets(cx, value);
  const MirMemLayout layout = mir_mem_layout(leaves, NULL);
  *aligned = at % layout.align == 0;
  const uint32_t bytes = leaves.len == 0 ? 0 : offsets[leaves.len - 1] + mir_leaf_size(leaves.ptr[leaves.len - 1]);
  ms_free(offsets);
  return bytes;
}

/* `type.new` of a held record: each field's leaves stored into the result's cell, a held field copied from its own,
 * not loaded and copied one by one. */
static bool held_record_new(EmitCx *cx, const MirInst *inst) {
  if (!emit_wide_held(cx, inst->res)) {
    return false;
  }
  MsSpan leaves = emit_value_leaves(cx, inst->res);
  uint32_t *offsets = emit_leaf_offsets(cx, inst->res);
  uint32_t at = 0;
  bool ok = true;
  for (uint32_t arg = 0; ok && arg < inst->nargs; arg++) {
    bool aligned = true;
    char from[24];
    if (emit_wide_address(cx, inst->args[arg], from, sizeof from)) {
      (void)packed_bytes(cx, inst->args[arg], offsets[at], &aligned);
      /* A field that shares the result's cell would be overwritten by the stores before it is copied. */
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
      const EmitAddr to = emit_address(cx, cell, offsets[at]);
      ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n", to.text, from,
                         bytes);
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

/* `type.set` of a held record: the record's cell copied whole into the result's, then the field's leaves stored. */
static bool held_record_set(EmitCx *cx, const MirInst *inst, uint32_t start, uint32_t count) {
  char from[24];
  char to[24];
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

/* `type.new`: the leaves of the fields in order. */
static void record_new(EmitCx *cx, const MirInst *inst) {
  if (held_record_new(cx, inst)) {
    return;
  }
  uint32_t at = 0;
  for (uint32_t arg = 0; arg < inst->nargs; arg++) {
    uint32_t count = (uint32_t)emit_value_leaves(cx, inst->args[arg]).len;
    for (uint32_t leaf = 0; leaf < count; leaf++) {
      emit_copy_leaf(cx, inst->res, at++, inst->args[arg], leaf);
    }
  }
}

/* `type.get` of a field that is itself wide, out of a held record: the field's bytes copied from the record's cell
 * to the result's, when the leaves sit the same distance apart in both (they are not loaded and stored one by one,
 * which in a Debug build costs a volatile load per leaf). */
static bool held_record_get(EmitCx *cx, const MirInst *inst, uint32_t start, uint32_t count) {
  char from[24];
  char to[24];
  if (count == 0 || !emit_wide_held(cx, inst->res) || !emit_wide_address(cx, inst->args[0], from, sizeof from)) {
    return false;
  }
  uint32_t *source = emit_leaf_offsets(cx, inst->args[0]);
  uint32_t *result = emit_leaf_offsets(cx, inst->res);
  bool same = source[start] >= result[0] && result[0] == 0;
  for (uint32_t leaf = 1; leaf < count && same; leaf++) {
    same = source[start + leaf] - source[start] == result[leaf] - result[0];
  }
  const uint32_t offset = source[start];
  bool aligned = true;
  const uint32_t bytes = packed_bytes(cx, inst->res, 0, &aligned);
  same = same &&
         emit_wide_result(cx, inst->res, to, sizeof to);
  ms_free(source);
  ms_free(result);
  if (!same) {
    return false;
  }
  if (offset != 0 || !emit_wide_same_cell(cx, inst->args[0], inst->res)) {
    const EmitAddr at = emit_address(cx, from, offset);
    ms_strbuild_printf(cx->out, "  call void @llvm.memmove.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n", to, at.text,
                       bytes);
  }
  return true;
}

/* `type.get`: the leaves of one field. */
static bool record_get(EmitCx *cx, const MirInst *inst) {
  uint32_t start = 0;
  uint32_t count = 0;
  if (!field_span(cx, emit_value_type(cx, inst->args[0]), inst->imm.b, &start, &count)) {
    return false;
  }
  if (held_record_get(cx, inst, start, count)) {
    return true;
  }
  for (uint32_t leaf = 0; leaf < count; leaf++) {
    emit_copy_leaf(cx, inst->res, leaf, inst->args[0], start + leaf);
  }
  return true;
}

/* `type.set`: the record with one field's leaves replaced by the second operand's. */
static bool record_set(EmitCx *cx, const MirInst *inst) {
  uint32_t total = (uint32_t)emit_value_leaves(cx, inst->args[0]).len;
  uint32_t start = 0;
  uint32_t count = 0;
  if (!field_span(cx, emit_value_type(cx, inst->args[0]), inst->imm.b, &start, &count)) {
    return false;
  }
  if (held_record_set(cx, inst, start, count)) {
    return true;
  }
  for (uint32_t leaf = 0; leaf < total; leaf++) {
    if (leaf >= start && leaf < start + count) {
      emit_copy_leaf(cx, inst->res, leaf, inst->args[1], leaf - start);
    } else {
      emit_copy_leaf(cx, inst->res, leaf, inst->args[0], leaf);
    }
  }
  return true;
}

/* ---- records behind a pointer ---- */

static bool is_indirect_record(const EmitCx *cx, MirTy type) {
  const MirTyData *data = mir_ty_data(cx->module, type);
  return data->kind == MK_TYPE && cx->module->type_defs.ptr[data->id].indirect;
}

/* Stores the leaves of `value` as field `field` of the block at `base`. */
static void store_field(EmitCx *cx, const MirRecordBlock *block, const char *base, uint32_t field,
                        MirValue value) {
  uint32_t count = (uint32_t)emit_value_leaves(cx, value).len;
  for (uint32_t leaf = 0; leaf < count; leaf++) {
    uint32_t slot = block->starts[field] + leaf;
    emit_store_leaf(cx, block->leaves.ptr[slot], value, leaf, emit_address(cx, base, block->offsets[slot]));
  }
}

/* The header block of a map or set value: null when its first and last words are zero (the empty collection),
 * else a fresh block holding the words. Leaves the address in `%h<id>`. */
static uint32_t header_store(EmitCx *cx, MirValue value) {
  MsStrBuild *out = cx->out;
  uint32_t number = cx->next++;
  ms_strbuild_printf(out, "  %%u%u = or i64 %%v%u, %%v%u.%u\n  %%u%ub = icmp ne i64 %%u%u, 0\n", number, value, value,
                     MIR_MAP_WORDS - 1, number, number);
  char condition[24];
  emit_text_name(condition, sizeof condition, "u", number, "b", MIR_NONE);
  EmitIf branch = emit_if_begin(cx, condition);
  ms_strbuild_printf(out, "  %%q%u = call i64 @msrt_alloc(i64 %u)\n  %%p%u = inttoptr i64 %%q%u to ptr\n", branch.id,
                     MIR_MAP_WORDS * 8, branch.id, branch.id);
  char base[24];
  emit_register_name(base, sizeof base, "p", branch.id);
  for (uint32_t word = 0; word < MIR_MAP_WORDS; word++) {
    const EmitAddr at = emit_address(cx, base, word * 8);
    ms_strbuild_append_text(out, "  store i64 ");
    emit_name(cx, out, value, word);
    ms_strbuild_printf(out, ", ptr %s\n", at.text);
  }
  emit_if_end(cx, &branch);
  char header[24];
  char made[24];
  emit_register_name(header, sizeof header, "h", branch.id);
  emit_register_name(made, sizeof made, "q", branch.id);
  emit_if_phi(cx, &branch, header, made);
  return branch.id;
}

/* `type.new`: a heap block holding the fields. */
static void indirect_new(EmitCx *cx, const MirInst *inst) {
  MirRecordBlock block = mir_record_block(cx->layouts, mir_ty_data(cx->module, emit_value_type(cx, inst->res))->id);
  ms_strbuild_printf(cx->out, "  %%v%u = call i64 @msrt_alloc(i64 %u)\n", inst->res, block.size > 0 ? block.size : 1);
  char base[24];
  emit_pointer(cx, inst->res, base, sizeof base);
  for (uint32_t field = 0; field < inst->nargs; field++) {
    if (!block.boxed[field]) {
      store_field(cx, &block, base, field, inst->args[field]);
      continue;
    }
    uint32_t header = header_store(cx, inst->args[field]);
    const EmitAddr at = emit_address(cx, base, block.offsets[block.starts[field]]);
    ms_strbuild_printf(cx->out, "  store i64 %%h%u, ptr %s\n", header, at.text);
  }
}

/* `type.get` of a collection field: read through its header, or all zero when that is null. */
static void indirect_get_collection(EmitCx *cx, const MirInst *inst, const MirRecordBlock *block, const char *base) {
  MsStrBuild *out = cx->out;
  uint32_t field = inst->imm.b;
  uint32_t number = cx->next++;
  const EmitAddr slot = emit_address(cx, base, block->offsets[block->starts[field]]);
  ms_strbuild_printf(out, "  %%g%u = load i64, ptr %s\n  %%g%ub = icmp ne i64 %%g%u, 0\n", number, slot.text, number,
                     number);
  char condition[24];
  emit_text_name(condition, sizeof condition, "g", number, "b", MIR_NONE);
  EmitIf branch = emit_if_begin(cx, condition);
  ms_strbuild_printf(out, "  %%gp%u = inttoptr i64 %%g%u to ptr\n", number, number);
  char header[24];
  emit_register_name(header, sizeof header, "gp", number);
  for (uint32_t word = 0; word < MIR_MAP_WORDS; word++) {
    const EmitAddr at = emit_address(cx, header, word * 8);
    ms_strbuild_printf(out, "  %%w%u_%u = load i64, ptr %s\n", branch.id, word, at.text);
  }
  emit_if_end(cx, &branch);
  for (uint32_t word = 0; word < MIR_MAP_WORDS; word++) {
    char destination[24];
    char loaded[24];
    emit_text_name(destination, sizeof destination, "v", inst->res, word == 0 ? NULL : ".", word == 0 ? MIR_NONE : word);
    emit_text_name(loaded, sizeof loaded, "w", branch.id, "_", word);
    emit_if_phi(cx, &branch, destination, loaded);
  }
}

/* `type.get`: the leaves of one field, loaded from the block. */
static void indirect_get(EmitCx *cx, const MirInst *inst) {
  MirRecordBlock block =
      mir_record_block(cx->layouts, mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]))->id);
  char base[24];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  uint32_t field = inst->imm.b;
  if (block.boxed[field]) {
    indirect_get_collection(cx, inst, &block, base);
    return;
  }
  uint32_t count = (uint32_t)emit_leaves(cx, block.def->fields[field].ty).len;
  if (emit_wide_fill(cx, inst->res, base, block.offsets + block.starts[field])) {
    return;
  }
  for (uint32_t leaf = 0; leaf < count; leaf++) {
    uint32_t slot = block.starts[field] + leaf;
    emit_load_leaf(cx, block.leaves.ptr[slot], inst->res, leaf, emit_address(cx, base, block.offsets[slot]));
  }
}

/* The branch that frees the header block behind the collection field at `slot`, when it is not null. */
static void free_header(EmitCx *cx, EmitAddr slot) {
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out, "  %%g%u = load i64, ptr %s\n  %%g%ub = icmp ne i64 %%g%u, 0\n", number, slot.text, number,
                     number);
  char condition[24];
  emit_text_name(condition, sizeof condition, "g", number, "b", MIR_NONE);
  EmitIf branch = emit_if_begin(cx, condition);
  ms_strbuild_printf(cx->out, "  %%gf%u = inttoptr i64 %%g%u to ptr\n  call void @msrt_free(ptr %%gf%u)\n", number,
                     number, number);
  emit_if_end(cx, &branch);
}

/* `type.set`: the new field value replaces the old in place, and the result is the same pointer. A collection field
 * frees its old header first. The old value's own drop is a separate `drop` that lowering emits before it. */
static void indirect_set(EmitCx *cx, const MirInst *inst) {
  MirRecordBlock block =
      mir_record_block(cx->layouts, mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]))->id);
  char base[24];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  uint32_t field = inst->imm.b;
  if (block.boxed[field]) {
    const EmitAddr slot = emit_address(cx, base, block.offsets[block.starts[field]]);
    free_header(cx, slot);
    uint32_t header = header_store(cx, inst->args[1]);
    ms_strbuild_printf(cx->out, "  store i64 %%h%u, ptr %s\n", header, slot.text);
  } else {
    store_field(cx, &block, base, field, inst->args[1]);
  }
  ms_strbuild_printf(cx->out, "  %%v%u = add i64 %%v%u, 0\n", inst->res, inst->args[0]);
}

/* `free` of a collection field: the header block behind the field of the record block, if any. */
static void free_field(EmitCx *cx, const MirInst *inst) {
  MirRecordBlock block = mir_record_block(cx->layouts, inst->imm.a);
  char base[24];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  free_header(cx, emit_address(cx, base, block.offsets[block.starts[inst->imm.b]]));
}

bool emit_record_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_TypeNew:
    if (is_indirect_record(cx, emit_value_type(cx, inst->res))) {
      indirect_new(cx, inst);
    } else {
      record_new(cx, inst);
    }
    return true;
  case MOP_TypeGet:
    if (is_indirect_record(cx, emit_value_type(cx, inst->args[0]))) {
      indirect_get(cx, inst);
      return true;
    }
    return record_get(cx, inst);
  case MOP_TypeSet:
    if (is_indirect_record(cx, emit_value_type(cx, inst->args[0]))) {
      indirect_set(cx, inst);
      return true;
    }
    return record_set(cx, inst);
  case MOP_Free:
    if (inst->imm.tag != MI_NONE) {
      free_field(cx, inst);
      return true;
    }
    break;
  default:
    break;
  }
  *handled = false;
  return true;
}

/* Owns alternatives and optionals; the layout is the one the runtime uses. */



/* The word a string's second leaf holds for none: the static tag, no length. */
#define NONE_STRING_WORD ((uint64_t)MS_STRING_TAG_STATIC << MS_STRING_TAG_SHIFT)

/* `alt.new`, `alt.view` of an alternative held as leaves: the case index, the payload leaves in their slots,
 * zeros elsewhere. */
/* The payload leaves of `alt.new` `inst` that come whole from one held operand, in order: leaves [first, end) of the result
 * from leaves [source, ...) of operand `operand`. `end - first` is below 2 when there is no such run. */
void emit_alt_payload_run(EmitCx *cx, const MirInst *inst, uint32_t *first, uint32_t *end, uint32_t *operand_out,
                          uint32_t *source_out) {
  const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
  const uint32_t case_index = inst->imm.b;
  MsSpan leaves = emit_value_leaves(cx, inst->res);
  uint32_t run_first = 0;
  uint32_t run_end = 0;
  uint32_t run_operand = 0;
  uint32_t run_source = 0;
  for (uint32_t leaf = 1; leaf < leaves.len; leaf++) {
    uint32_t operand = 0;
    uint32_t source = 0;
    if (!mir_alt_slot_source(fields, case_index, leaf, &operand, &source)) {
      continue;
    }
    if (run_end == leaf && operand == run_operand && source == run_source + (leaf - run_first)) {
      run_end++;
    } else if (run_end == 0 || run_end - run_first < 2) {
      run_first = leaf;
      run_end = leaf + 1;
      run_operand = operand;
      run_source = source;
    }
  }
  *first = run_first;
  *end = run_end;
  *operand_out = run_operand;
  *source_out = run_source;
}

static void alt_inline(EmitCx *cx, const MirInst *inst, const MirAltFields *fields) {
  if (emit_wide_alt_inline(cx, inst, fields)) {
    return;
  }
  uint32_t case_index = inst->imm.b;
  MsSpan leaves = emit_value_leaves(cx, inst->res);
  ms_strbuild_printf(cx->out, "  %%v%u = add i64 %u, 0\n", inst->res, case_index);
  /* A payload that comes whole from one held operand, in order, moves as a block. */
  uint32_t run_first = 0;
  uint32_t run_end = 0;
  uint32_t run_operand = 0;
  uint32_t run_source = 0;
  emit_alt_payload_run(cx, inst, &run_first, &run_end, &run_operand, &run_source);
  if (run_end - run_first < 2 ||
      !emit_wide_move_leaves(cx, inst->res, run_first, inst->args[run_operand], run_source, run_end - run_first)) {
    run_first = run_end = 0;
  }
  for (uint32_t leaf = 1; leaf < leaves.len; leaf++) {
    uint32_t operand = 0;
    uint32_t source = 0;
    if (leaf >= run_first && leaf < run_end) {
      continue;
    }
    if (mir_alt_slot_source(fields, case_index, leaf, &operand, &source)) {
      emit_copy_leaf(cx, inst->res, leaf, inst->args[operand], source);
    } else {
      emit_zero_leaf(cx, inst->res, leaf, leaves.ptr[leaf]);
    }
  }
}

/* The shared unit block of a case without payload: the address of its data symbol. */
static bool alt_unit(EmitCx *cx, const MirInst *inst) {
  uint32_t symbol = cx->data == NULL ? MIR_NONE : mir_data_unit(cx->data, inst->imm.a, inst->imm.b);
  if (symbol == MIR_NONE) {
    cx->why = "alt.new without a unit block";
    return false;
  }
  ms_strbuild_printf(cx->out, "  %%v%u = ptrtoint ptr ", inst->res);
  emit_symbol(cx->out, cx->data->syms.ptr[symbol].name);
  ms_strbuild_append_text(cx->out, " to i64\n");
  return true;
}

/* The byte offsets of the slots of the block of a boxed alternative, in a buffer the caller frees. */
static uint32_t *block_offsets(const MirShape *shape) {
  uint32_t *offsets = ms_alloc_zeroed(((size_t)shape->block.len + 1) * sizeof *offsets);
  (void)mir_mem_layout(shape->block, offsets);
  return offsets;
}

/* `alt.new`, `alt.view` of a boxed alternative: the shared unit block of a case without payload, else a fresh
 * block holding the case index and the payload. */
static bool alt_block(EmitCx *cx, const MirInst *inst, const MirAltFields *fields, const MirShape *shape) {
  uint32_t case_index = inst->imm.b;
  if (fields->case_start[case_index + 1] == fields->case_start[case_index]) {
    return alt_unit(cx, inst);
  }
  uint32_t *offsets = block_offsets(shape);
  ms_strbuild_printf(cx->out, "  %%v%u = call i64 @msrt_alloc(i64 %u)\n", inst->res,
                     mir_mem_layout(shape->block, NULL).size);
  char base[24];
  emit_pointer(cx, inst->res, base, sizeof base);
  ms_strbuild_printf(cx->out, "  store i64 %u, ptr %s\n", case_index, emit_address(cx, base, offsets[0]).text);
  uint32_t first = fields->case_start[case_index];
  for (uint32_t field = first; field < fields->case_start[case_index + 1]; field++) {
    for (uint32_t leaf = 0; leaf < fields->fields[field].nleaves; leaf++) {
      uint32_t slot = fields->fields[field].leaves[leaf];
      emit_store_leaf(cx, shape->block.ptr[slot], inst->args[field - first], leaf,
                      emit_address(cx, base, offsets[slot]));
    }
  }
  ms_free(offsets);
  return true;
}

static bool alt_new(EmitCx *cx, const MirInst *inst) {
  const MirShape *shape = mir_shape(cx->layouts, emit_value_type(cx, inst->res));
  const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
  if (shape->alt == MIR_ALT_BOXED) {
    return alt_block(cx, inst, fields, shape);
  }
  alt_inline(cx, inst, fields);
  return true;
}

/* `alt.get`, `alt.take`: the leaves of one payload field, from the registers or from the block. */
static void alt_get(EmitCx *cx, const MirInst *inst) {
  const MirShape *shape = mir_shape(cx->layouts, emit_value_type(cx, inst->args[0]));
  const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
  const MirAltField *field = &fields->fields[fields->case_start[inst->imm.b] + inst->imm.c];
  if (shape->alt != MIR_ALT_BOXED) {
    bool contiguous = field->nleaves >= 2;
    for (uint32_t leaf = 1; leaf < field->nleaves; leaf++) {
      contiguous = contiguous && field->leaves[leaf] == field->leaves[0] + leaf;
    }
    if (contiguous && emit_wide_move_leaves(cx, inst->res, 0, inst->args[0], field->leaves[0], field->nleaves)) {
      return;
    }
    for (uint32_t leaf = 0; leaf < field->nleaves; leaf++) {
      emit_copy_leaf(cx, inst->res, leaf, inst->args[0], field->leaves[leaf]);
    }
    return;
  }
  uint32_t *offsets = block_offsets(shape);
  char base[24];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  for (uint32_t leaf = 0; leaf < field->nleaves; leaf++) {
    uint32_t slot = field->leaves[leaf];
    emit_load_leaf(cx, shape->block.ptr[slot], inst->res, leaf, emit_address(cx, base, offsets[slot]));
  }
  ms_free(offsets);
}

/* `alt.tag`: leaf 0, or the first word of the block a boxed alternative points to. */
static void alt_tag(EmitCx *cx, const MirInst *inst) {
  if (mir_shape(cx->layouts, emit_value_type(cx, inst->args[0]))->alt != MIR_ALT_BOXED) {
    emit_copy_leaf(cx, inst->res, 0, inst->args[0], 0);
    return;
  }
  char base[24];
  emit_pointer(cx, inst->args[0], base, sizeof base);
  ms_strbuild_printf(cx->out, "  %%v%u = load i64, ptr %s\n", inst->res, base);
}

/* `alt.plain` and `alt.borrow`: the same payload leaves under the other alternative type. A borrowing variant of a
 * Result has a borrowed `error` as case 2, so the tag is rewritten: `alt.plain` folds case 2 into case 1 (tag != 0),
 * `alt.borrow` moves case 1 to case 2 (tag * 2). */
static void alt_retag(EmitCx *cx, const MirInst *inst, bool to_variant) {
  const uint32_t count = (uint32_t)emit_value_leaves(cx, inst->res).len;
  const char *from = emit_leaf_type(emit_value_leaves(cx, inst->args[0]).ptr[0]);
  const char *to = emit_leaf_type(emit_value_leaves(cx, inst->res).ptr[0]);
  const uint32_t wide = cx->next++;
  const uint32_t moved = cx->next++;
  const uint32_t flag = cx->next++;
  ms_strbuild_printf(cx->out, "  %%t%u = ", wide);
  if (from[1] == '6') {
    ms_strbuild_printf(cx->out, "add i64 0, ");
  } else {
    ms_strbuild_printf(cx->out, "zext %s ", from);
  }
  emit_name(cx, cx->out, inst->args[0], 0);
  ms_strbuild_append_text(cx->out, from[1] == '6' ? "\n" : " to i64\n");
  if (to_variant) {
    ms_strbuild_printf(cx->out, "  %%t%u = shl i64 %%t%u, 1\n", moved, wide);
  } else {
    ms_strbuild_printf(cx->out, "  %%t%u = icmp ne i64 %%t%u, 0\n  %%t%u = zext i1 %%t%u to i64\n", flag, wide, moved, flag);
  }
  ms_strbuild_append_text(cx->out, "  ");
  emit_name(cx, cx->out, inst->res, 0);
  if (to[1] == '6') {
    ms_strbuild_printf(cx->out, " = add i64 0, %%t%u\n", moved);
  } else {
    ms_strbuild_printf(cx->out, " = trunc i64 %%t%u to %s\n", moved, to);
  }
  if (count > 1 && emit_wide_move_leaves(cx, inst->res, 1, inst->args[0], 1, count - 1)) {
    return;
  }
  for (uint32_t leaf = 1; leaf < count; leaf++) {
    emit_copy_leaf(cx, inst->res, leaf, inst->args[0], leaf);
  }
}

/* `alt.plain` of an alternative with no borrowed `error` case keeps its tag. */
static void alt_plain(EmitCx *cx, const MirInst *inst) {
  const MirTyData *from = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]));
  const MirTyData *to = mir_ty_data(cx->module, emit_value_type(cx, inst->res));
  if (from->kind == MK_ALT && to->kind == MK_ALT && cx->module->alts.ptr[from->id].ncases != cx->module->alts.ptr[to->id].ncases) {
    alt_retag(cx, inst, false);
    return;
  }
  uint32_t count = (uint32_t)emit_value_leaves(cx, inst->res).len;
  if (emit_wide_move_leaves(cx, inst->res, 0, inst->args[0], 0, count)) {
    return;
  }
  for (uint32_t leaf = 0; leaf < count; leaf++) {
    emit_copy_leaf(cx, inst->res, leaf, inst->args[0], leaf);
  }
}

/* `opt.none`: absent is all zero, except that a string's second word keeps the static tag. */
static void opt_none(EmitCx *cx, const MirInst *inst) {
  if (emit_wide_opt_none(cx, inst->res)) {
    return;
  }
  MsSpan leaves = emit_value_leaves(cx, inst->res);
  if (mir_is_str_like(cx->layouts, emit_value_type(cx, inst->res))) {
    ms_strbuild_printf(cx->out, "  %%v%u = add i64 0, 0\n  %%v%u.1 = add i64 %lld, 0\n", inst->res, inst->res,
                       (long long)NONE_STRING_WORD);
    return;
  }
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
    emit_zero_leaf(cx, inst->res, leaf, leaves.ptr[leaf]);
  }
}

/* `opt.is_some`: the flag leaf of an optional held as [flag, value], or a non-null test of one held as a single
 * nullable pointer. */
static void opt_is_some(EmitCx *cx, const MirInst *inst) {
  MirValue source = inst->args[0];
  MsSpan leaves = emit_value_leaves(cx, source);
  if (mir_is_str_like(cx->layouts, emit_value_type(cx, source))) {
    /* A `String?` is its two string words; none is (0, the static tag). */
    uint32_t number = cx->next++;
    ms_strbuild_printf(cx->out,
                       "  %%t%u = xor i64 %%v%u.1, %lld\n  %%o%u = or i64 %%v%u, %%t%u\n"
                       "  %%v%u = icmp ne i64 %%o%u, 0\n",
                       number, source, (long long)NONE_STRING_WORD, number, source, number, inst->res, number);
  } else if (leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_I64) {
    ms_strbuild_printf(cx->out, "  %%v%u = icmp ne i64 %%v%u, 0\n", inst->res, source);
  } else {
    emit_copy_leaf(cx, inst->res, 0, source, 0);
  }
}

/* `opt.some`, `opt.view` (the same leaves; the view borrows its payload): a boxed optional is a pointer to a heap
 * copy of the payload, a nullable one is the payload itself, any other is the payload after a presence flag. */
static void opt_some(EmitCx *cx, const MirInst *inst) {
  MirTy inner = mir_ty_data(cx->module, emit_value_type(cx, inst->res))->elem;
  if (mir_layouts_opt_boxed(cx->layouts, inner)) {
    MsSpan leaves = emit_leaves(cx, inner);
    uint32_t size = mir_mem_layout(leaves, NULL).size;
    ms_strbuild_printf(cx->out, "  %%v%u = call i64 @msrt_alloc(i64 %u)\n", inst->res, size > 0 ? size : 1);
    char base[24];
    emit_pointer(cx, inst->res, base, sizeof base);
    if (leaves.len != 0) {
      emit_store_value(cx, inst->args[0], base);
    }
    return;
  }
  uint32_t at = 0;
  if (mir_opt_has_flag(cx->layouts, emit_value_type(cx, inst->res))) {
    ms_strbuild_printf(cx->out, "  %%v%u = or i1 false, true\n", inst->res);
    at = 1;
  }
  uint32_t count = (uint32_t)emit_value_leaves(cx, inst->args[0]).len;
  if (emit_wide_move_leaves(cx, inst->res, at, inst->args[0], 0, count)) {
    return;
  }
  for (uint32_t leaf = 0; leaf < count; leaf++) {
    emit_copy_leaf(cx, inst->res, at + leaf, inst->args[0], leaf);
  }
}

/* `opt.get`: the payload of an optional known to hold one. */
static void opt_get(EmitCx *cx, const MirInst *inst) {
  MirTy inner = mir_ty_data(cx->module, emit_value_type(cx, inst->args[0]))->elem;
  if (mir_layouts_opt_boxed(cx->layouts, inner)) {
    char base[24];
    emit_pointer(cx, inst->args[0], base, sizeof base);
    emit_load_value(cx, inst->res, base);
    return;
  }
  uint32_t skip = mir_opt_has_flag(cx->layouts, emit_value_type(cx, inst->args[0])) ? 1 : 0;
  uint32_t count = (uint32_t)emit_value_leaves(cx, inst->res).len;
  if (emit_wide_move_leaves(cx, inst->res, 0, inst->args[0], skip, count)) {
    return;
  }
  for (uint32_t leaf = 0; leaf < count; leaf++) {
    emit_copy_leaf(cx, inst->res, leaf, inst->args[0], skip + leaf);
  }
}

bool emit_option_op(EmitCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_AltNew:
  case MOP_AltView:
    return alt_new(cx, inst);
  case MOP_AltGet:
  case MOP_AltTake:
    alt_get(cx, inst);
    return true;
  case MOP_AltTag:
    alt_tag(cx, inst);
    return true;
  case MOP_AltPlain:
    alt_plain(cx, inst);
    return true;
  case MOP_AltBorrow:
    alt_retag(cx, inst, true);
    return true;
  case MOP_OptNone:
    opt_none(cx, inst);
    return true;
  case MOP_OptIsSome:
    opt_is_some(cx, inst);
    return true;
  case MOP_OptSome:
  case MOP_OptView:
    opt_some(cx, inst);
    return true;
  case MOP_OptGet:
    opt_get(cx, inst);
    return true;
  default:
    *handled = false;
    return true;
  }
}
