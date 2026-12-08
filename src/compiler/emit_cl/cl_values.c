#include "compiler/emit_cl/cl_cx.h"

#include "abi/layout.h"
#include "base/alloc.h"

/* Owns records: inline records as runs of leaves, and records behind a pointer as heap blocks laid out the way the
 * runtime lays them. A map or set field of such a block holds the address of a header block, null while the
 * collection is empty; reading, building and freeing it branch. */


cl_val clx_alloc(ClCx *cx, uint32_t bytes) {
  const cl_func alloc = clx_runtime_func(cx->mod, "msrt_alloc", 1, true);
  return cl_call1(cx->fb, alloc, (cl_val[]){clx_const(cx, bytes > 0 ? bytes : 1)}, 1);
}

static bool is_indirect_record(const ClCx *cx, MirTy type) {
  const MirTyData *data = mir_ty_data(cx->module, type);
  return data->kind == MK_TYPE && cx->module->type_defs.ptr[data->id].indirect;
}

/* ---- inline records ---- */

/* The leaf range `[start, start + count)` that field `field` of record type `type` occupies. */
static void field_span(ClCx *cx, MirTy type, uint32_t field, uint32_t *start, uint32_t *count) {
  const MirTypeDef *def = &cx->module->type_defs.ptr[mir_ty_data(cx->module, type)->id];
  *start = 0;
  for (uint32_t earlier = 0; earlier < field; earlier++) {
    *start += (uint32_t)clx_leaves(cx, def->fields[earlier].ty).len;
  }
  *count = (uint32_t)clx_leaves(cx, def->fields[field].ty).len;
}

static void record_new(ClCx *cx, const MirInst *inst) {
  uint32_t at = 0;
  for (uint32_t arg = 0; arg < inst->nargs; arg++) {
    const uint32_t count = (uint32_t)clx_value_leaves(cx, inst->args[arg]).len;
    clx_copy_run(cx, inst->res, at, inst->args[arg], 0, count);
    at += count;
  }
}

static void record_get(ClCx *cx, const MirInst *inst) {
  uint32_t start = 0;
  uint32_t count = 0;
  field_span(cx, clx_value_type(cx, inst->args[0]), inst->imm.b, &start, &count);
  clx_copy_run(cx, inst->res, 0, inst->args[0], start, count);
}

static void record_set(ClCx *cx, const MirInst *inst) {
  const uint32_t total = (uint32_t)clx_value_leaves(cx, inst->args[0]).len;
  uint32_t start = 0;
  uint32_t count = 0;
  field_span(cx, clx_value_type(cx, inst->args[0]), inst->imm.b, &start, &count);
  clx_copy_run(cx, inst->res, 0, inst->args[0], 0, start);
  clx_copy_run(cx, inst->res, start, inst->args[1], 0, count);
  clx_copy_run(cx, inst->res, start + count, inst->args[0], start + count, total - start - count);
}

/* ---- records behind a pointer ---- */

static int32_t at(uint32_t offset) {
  return (int32_t)offset;
}

static void store_field(ClCx *cx, const MirRecordBlock *block, cl_val base, uint32_t field, MirValue value) {
  const uint32_t count = (uint32_t)clx_value_leaves(cx, value).len;
  for (uint32_t leaf = 0; leaf < count; leaf++) {
    const uint32_t slot = block->starts[field] + leaf;
    clx_store_leaf(cx, (MirLeaf)block->leaves.ptr[slot], value, leaf, base, at(block->offsets[slot]));
  }
}

/* The header block of a map or set value: null when its first and last words are zero (the empty collection), else a
 * fresh block holding the words. */
static cl_val header_store(ClCx *cx, MirValue value) {
  cl_fn *f = cx->fb;
  cl_val either = cl_bor(f, clx_get(cx, value, 0), clx_get(cx, value, MIR_MAP_WORDS - 1));
  const ClIf branch = clx_if_begin(cx, cl_icmp(f, CL_NE, either, clx_const(cx, 0)), 1);
  cl_val header = clx_alloc(cx, MIR_MAP_WORDS * 8);
  for (uint32_t word = 0; word < MIR_MAP_WORDS; word++) {
    cl_store(f, CL_NOTRAP, clx_get(cx, value, word), header, at(word * 8));
  }
  cl_val joined[CLX_IF_WORDS];
  clx_if_end(cx, &branch, &header, joined);
  return joined[0];
}

static void indirect_new(ClCx *cx, const MirInst *inst) {
  const MirRecordBlock block = mir_record_block(cx->layouts, mir_ty_data(cx->module, clx_value_type(cx, inst->res))->id);
  const cl_val base = clx_alloc(cx, block.size);
  clx_set(cx, inst->res, 0, base);
  for (uint32_t field = 0; field < inst->nargs; field++) {
    if (!block.boxed[field]) {
      store_field(cx, &block, base, field, inst->args[field]);
      continue;
    }
    cl_store(cx->fb, CL_NOTRAP, header_store(cx, inst->args[field]), base,
                at(block.offsets[block.starts[field]]));
  }
}

/* `type.get` of a collection field: read through its header, or all zero when that is null. */
static void indirect_get_collection(ClCx *cx, const MirInst *inst, const MirRecordBlock *block, cl_val base) {
  cl_fn *f = cx->fb;
  cl_val header = cl_load(f, CL_I64, CL_NOTRAP, base, at(block->offsets[block->starts[inst->imm.b]]));
  const ClIf branch = clx_if_begin(cx, cl_icmp(f, CL_NE, header, clx_const(cx, 0)), MIR_MAP_WORDS);
  cl_val words[MIR_MAP_WORDS];
  for (uint32_t word = 0; word < MIR_MAP_WORDS; word++) {
    words[word] = cl_load(f, CL_I64, CL_NOTRAP, header, at(word * 8));
  }
  cl_val joined[CLX_IF_WORDS];
  clx_if_end(cx, &branch, words, joined);
  for (uint32_t word = 0; word < MIR_MAP_WORDS; word++) {
    clx_set(cx, inst->res, word, joined[word]);
  }
}

static void indirect_get(ClCx *cx, const MirInst *inst) {
  const MirRecordBlock block =
      mir_record_block(cx->layouts, mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]))->id);
  const cl_val base = clx_arg(cx, inst, 0);
  const uint32_t field = inst->imm.b;
  if (block.boxed[field]) {
    indirect_get_collection(cx, inst, &block, base);
    return;
  }
  const uint32_t count = (uint32_t)clx_leaves(cx, block.def->fields[field].ty).len;
  for (uint32_t leaf = 0; leaf < count; leaf++) {
    const uint32_t slot = block.starts[field] + leaf;
    clx_load_leaf(cx, (MirLeaf)block.leaves.ptr[slot], inst->res, leaf, base, at(block.offsets[slot]));
  }
}

/* Frees the header block behind the collection field at `base + offset`, when it is not null. */
static void free_header(ClCx *cx, cl_val base, int32_t offset) {
  cl_fn *f = cx->fb;
  cl_val header = cl_load(f, CL_I64, CL_NOTRAP, base, offset);
  const ClIf branch = clx_if_begin(cx, cl_icmp(f, CL_NE, header, clx_const(cx, 0)), 0);
  cl_call(f, clx_runtime_func(cx->mod, "msrt_free", 1, false), &header, 1, NULL);
  cl_val joined[CLX_IF_WORDS];
  clx_if_end(cx, &branch, NULL, joined);
}

/* `type.set`: the new field value replaces the old in place and the result is the same pointer. */
static void indirect_set(ClCx *cx, const MirInst *inst) {
  const MirRecordBlock block =
      mir_record_block(cx->layouts, mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]))->id);
  const cl_val base = clx_arg(cx, inst, 0);
  const uint32_t field = inst->imm.b;
  if (block.boxed[field]) {
    const int32_t slot = at(block.offsets[block.starts[field]]);
    free_header(cx, base, slot);
    cl_store(cx->fb, CL_NOTRAP, header_store(cx, inst->args[1]), base, slot);
  } else {
    store_field(cx, &block, base, field, inst->args[1]);
  }
  clx_set(cx, inst->res, 0, base);
}

bool clx_record_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_TypeNew:
    if (is_indirect_record(cx, clx_value_type(cx, inst->res))) {
      indirect_new(cx, inst);
    } else {
      record_new(cx, inst);
    }
    return true;
  case MOP_TypeGet:
    if (is_indirect_record(cx, clx_value_type(cx, inst->args[0]))) {
      indirect_get(cx, inst);
    } else {
      record_get(cx, inst);
    }
    return true;
  case MOP_TypeSet:
    if (is_indirect_record(cx, clx_value_type(cx, inst->args[0]))) {
      indirect_set(cx, inst);
    } else {
      record_set(cx, inst);
    }
    return true;
  case MOP_Free:
    if (inst->imm.tag != MI_NONE) {
      const MirRecordBlock block = mir_record_block(cx->layouts, inst->imm.a);
      free_header(cx, clx_arg(cx, inst, 0), at(block.offsets[block.starts[inst->imm.b]]));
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


/* The integer `k` in the register type of `leaf`. */
static cl_val leaf_const(ClCx *cx, MirLeaf leaf, int64_t k) {
  const cl_type type = clx_reg_type(leaf);
  return type == CL_I8 ? cl_iconst(cx->fb, CL_I8, k) : clx_const(cx, k);
}

/* `alt.new`, `alt.view` of an alternative held as leaves: the case index, the payload leaves in their slots, zeros
 * elsewhere. */
static void alt_inline(ClCx *cx, const MirInst *inst, const MirAltFields *fields) {
  const uint32_t case_index = inst->imm.b;
  const MsSpan leaves = clx_value_leaves(cx, inst->res);
  clx_set(cx, inst->res, 0, leaf_const(cx, (MirLeaf)leaves.ptr[0], case_index));
  for (uint32_t leaf = 1; leaf < leaves.len; leaf++) {
    uint32_t operand = 0;
    uint32_t source = 0;
    if (mir_alt_slot_source(fields, case_index, leaf, &operand, &source)) {
      clx_copy_leaf(cx, inst->res, leaf, inst->args[operand], source);
    } else {
      clx_zero_leaf(cx, inst->res, leaf, (MirLeaf)leaves.ptr[leaf]);
    }
  }
}

/* The shared unit block of a case without payload: the address of its data symbol. */
static bool alt_unit(ClCx *cx, const MirInst *inst) {
  const uint32_t symbol = mir_data_unit(cx->mod->data, inst->imm.a, inst->imm.b);
  if (symbol == MIR_NONE) {
    cx->why = "alt.new without a unit block";
    return false;
  }
  clx_set(cx, inst->res, 0, cl_data_addr(cx->fb, cx->mod->syms[symbol]));
  return true;
}

static uint32_t *block_offsets(const MirShape *shape) {
  uint32_t *offsets = ms_alloc_zeroed(((size_t)shape->block.len + 1) * sizeof *offsets);
  (void)mir_mem_layout(shape->block, offsets);
  return offsets;
}

/* `alt.new`, `alt.view` of a boxed alternative: the shared unit block of a case without payload, else a fresh block
 * holding the case index and the payload. */
static bool alt_block(ClCx *cx, const MirInst *inst, const MirAltFields *fields, const MirShape *shape) {
  const uint32_t case_index = inst->imm.b;
  if (fields->case_start[case_index + 1] == fields->case_start[case_index]) {
    return alt_unit(cx, inst);
  }
  uint32_t *offsets = block_offsets(shape);
  const cl_val base = clx_alloc(cx, mir_mem_layout(shape->block, NULL).size);
  clx_set(cx, inst->res, 0, base);
  cl_store(cx->fb, CL_NOTRAP, clx_const(cx, case_index), base, (int32_t)offsets[0]);
  const uint32_t first = fields->case_start[case_index];
  for (uint32_t field = first; field < fields->case_start[case_index + 1]; field++) {
    for (uint32_t leaf = 0; leaf < fields->fields[field].nleaves; leaf++) {
      const uint32_t slot = fields->fields[field].leaves[leaf];
      clx_store_leaf(cx, (MirLeaf)shape->block.ptr[slot], inst->args[field - first], leaf, base, (int32_t)offsets[slot]);
    }
  }
  ms_free(offsets);
  return true;
}

static bool alt_new(ClCx *cx, const MirInst *inst) {
  const MirShape *shape = mir_shape(cx->layouts, clx_value_type(cx, inst->res));
  const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
  if (shape->alt == MIR_ALT_BOXED) {
    return alt_block(cx, inst, fields, shape);
  }
  alt_inline(cx, inst, fields);
  return true;
}

/* `alt.get`, `alt.take`: the leaves of one payload field, from the registers or from the block. */
static void alt_get(ClCx *cx, const MirInst *inst) {
  const MirShape *shape = mir_shape(cx->layouts, clx_value_type(cx, inst->args[0]));
  const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
  const MirAltField *field = &fields->fields[fields->case_start[inst->imm.b] + inst->imm.c];
  if (shape->alt != MIR_ALT_BOXED) {
    for (uint32_t leaf = 0; leaf < field->nleaves; leaf++) {
      clx_copy_leaf(cx, inst->res, leaf, inst->args[0], field->leaves[leaf]);
    }
    return;
  }
  uint32_t *offsets = block_offsets(shape);
  const cl_val base = clx_arg(cx, inst, 0);
  for (uint32_t leaf = 0; leaf < field->nleaves; leaf++) {
    const uint32_t slot = field->leaves[leaf];
    clx_load_leaf(cx, (MirLeaf)shape->block.ptr[slot], inst->res, leaf, base, (int32_t)offsets[slot]);
  }
  ms_free(offsets);
}

/* `alt.tag`: leaf 0, or the first word of the block a boxed alternative points to. */
static void alt_tag(ClCx *cx, const MirInst *inst) {
  if (mir_shape(cx->layouts, clx_value_type(cx, inst->args[0]))->alt != MIR_ALT_BOXED) {
    clx_copy_leaf(cx, inst->res, 0, inst->args[0], 0);
    return;
  }
  clx_set(cx, inst->res, 0, cl_load(cx->fb, CL_I64, CL_NOTRAP, clx_arg(cx, inst, 0), 0));
}

/* `alt.plain` and `alt.borrow` between alternatives of a different number of cases: the same payload leaves, the tag
 * rewritten. A borrowing variant of a Result has a borrowed `error` as case 2: `alt.plain` folds case 2 into case 1
 * (tag != 0), `alt.borrow` moves case 1 to case 2 (tag * 2). */
static void alt_retag(ClCx *cx, const MirInst *inst, bool to_variant) {
  cl_fn *f = cx->fb;
  const MsSpan from = clx_value_leaves(cx, inst->args[0]);
  const MsSpan to = clx_value_leaves(cx, inst->res);
  cl_val tag = clx_get(cx, inst->args[0], 0);
  if (clx_reg_type((MirLeaf)from.ptr[0]) == CL_I8) {
    tag = cl_cast(f, CL_UEXTEND, CL_I64, tag);
  }
  cl_val moved = to_variant ? cl_ishl(f, tag, clx_const(cx, 1))
                               : cl_cast(f, CL_UEXTEND, CL_I64, cl_icmp(f, CL_NE, tag, clx_const(cx, 0)));
  if (clx_reg_type((MirLeaf)to.ptr[0]) == CL_I8) {
    moved = cl_cast(f, CL_IREDUCE, CL_I8, moved);
  }
  clx_set(cx, inst->res, 0, moved);
  clx_copy_run(cx, inst->res, 1, inst->args[0], 1, (uint32_t)to.len - 1);
}

/* `alt.plain` of an alternative with no borrowed `error` case keeps its tag. */
static void alt_plain(ClCx *cx, const MirInst *inst) {
  const MirTyData *from = mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]));
  const MirTyData *to = mir_ty_data(cx->module, clx_value_type(cx, inst->res));
  if (from->kind == MK_ALT && to->kind == MK_ALT &&
      cx->module->alts.ptr[from->id].ncases != cx->module->alts.ptr[to->id].ncases) {
    alt_retag(cx, inst, false);
    return;
  }
  clx_copy_run(cx, inst->res, 0, inst->args[0], 0, (uint32_t)clx_value_leaves(cx, inst->res).len);
}

/* `opt.none`: absent is all zero, except that a string's second word keeps the static tag. */
static void opt_none(ClCx *cx, const MirInst *inst) {
  clx_zero_run(cx, inst->res, 0, (uint32_t)clx_value_leaves(cx, inst->res).len);
  if (mir_is_str_like(cx->layouts, clx_value_type(cx, inst->res))) {
    clx_set(cx, inst->res, 1, clx_const(cx, (int64_t)NONE_STRING_WORD));
  }
}

/* `opt.is_some`: the flag leaf of an optional held as [flag, value], or a non-null test of one held as a single
 * nullable pointer; a `String?` is none when it is (0, the static tag). */
static void opt_is_some(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb;
  const MirValue source = inst->args[0];
  const MsSpan leaves = clx_value_leaves(cx, source);
  if (mir_is_str_like(cx->layouts, clx_value_type(cx, source))) {
    cl_val tag = cl_bxor(f, clx_get(cx, source, 1), clx_const(cx, (int64_t)NONE_STRING_WORD));
    clx_set(cx, inst->res, 0, cl_icmp(f, CL_NE, cl_bor(f, clx_get(cx, source, 0), tag), clx_const(cx, 0)));
  } else if (leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_I64) {
    clx_set(cx, inst->res, 0, cl_icmp(f, CL_NE, clx_get(cx, source, 0), clx_const(cx, 0)));
  } else {
    clx_copy_leaf(cx, inst->res, 0, source, 0);
  }
}

/* `opt.some`, `opt.view` (the same leaves; the view borrows its payload): a boxed optional is a pointer to a heap copy
 * of the payload, a nullable one is the payload itself, any other is the payload after a presence flag. */
static void opt_some(ClCx *cx, const MirInst *inst) {
  const MirTy inner = mir_ty_data(cx->module, clx_value_type(cx, inst->res))->elem;
  if (mir_layouts_opt_boxed(cx->layouts, inner)) {
    const MsSpan leaves = clx_leaves(cx, inner);
    const cl_val base = clx_alloc(cx, mir_mem_layout(leaves, NULL).size);
    clx_set(cx, inst->res, 0, base);
    if (leaves.len != 0) {
      clx_leaves_at(cx, inst->args[0], base, false);
    }
    return;
  }
  uint32_t at = 0;
  if (mir_opt_has_flag(cx->layouts, clx_value_type(cx, inst->res))) {
    clx_set(cx, inst->res, 0, cl_iconst(cx->fb, CL_I8, 1));
    at = 1;
  }
  const uint32_t count = (uint32_t)clx_value_leaves(cx, inst->args[0]).len;
  clx_copy_run(cx, inst->res, at, inst->args[0], 0, count);
}

/* `opt.get`: the payload of an optional known to hold one. */
static void opt_get(ClCx *cx, const MirInst *inst) {
  const MirTy inner = mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]))->elem;
  if (mir_layouts_opt_boxed(cx->layouts, inner)) {
    clx_leaves_at(cx, inst->res, clx_arg(cx, inst, 0), true);
    return;
  }
  const uint32_t skip = mir_opt_has_flag(cx->layouts, clx_value_type(cx, inst->args[0])) ? 1 : 0;
  const uint32_t count = (uint32_t)clx_value_leaves(cx, inst->res).len;
  clx_copy_run(cx, inst->res, 0, inst->args[0], skip, count);
}

bool clx_option_op(ClCx *cx, const MirInst *inst, bool *handled) {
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

/* Owns closures. A closure object is a header of three words, the clone, drop and code entries, then each capture at its
 * offset (`mir_closure_layout`). Its value is the object's address; the code takes that address as its first leaf, so
 * `call.ind` (cl_call.c) loads the code word and calls it with the closure first. */

/* `closure.cap`, `closure.cap_addr`: capture `i` of the closure being run, by value or by address. */
static bool closure_capture(ClCx *cx, const MirInst *inst) {
  const MirClosureLayout layout = mir_closure_layout(cx->layouts, cx->func);
  const uint32_t index = inst->imm.a;
  if (index >= layout.ncaptures) {
    cx->why = "capture out of range";
    return false;
  }
  const cl_val at = cl_iadd(cx->fb, clx_arg(cx, inst, 0), clx_const(cx, layout.captures[index].offset));
  if (inst->op == MOP_ClosureCapAddr) {
    clx_set(cx, inst->res, 0, at);
  } else if (layout.captures[index].leaves.len != 0) {
    clx_leaves_at(cx, inst->res, at, true);
  }
  return true;
}

bool clx_closure_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_ClosureCap:
  case MOP_ClosureCapAddr:
    return closure_capture(cx, inst);
  default:
    *handled = false;
    return true;
  }
}

/* Owns interfaces. A value is two words: the data address and the address of its vtable with a tag in the low two bits
 * (owned, boxed, view). Slot 0 of a vtable is the payload drop, slot 1 + k the code of method k. */

enum { TAG_OWNED = 0, TAG_BOX = 1, TAG_VIEW = 2, TAG_MASK = 3 };

/* The vtable address of interface value `iface`, without its tag. */
static cl_val untag(ClCx *cx, MirValue iface) {
  return cl_band(cx->fb, clx_get(cx, iface, 1), clx_const(cx, -(TAG_MASK + 1)));
}

static bool vtable_word(ClCx *cx, uint32_t vtable, cl_val *out) {
  if (vtable >= cx->module->vtables.len) {
    cx->why = "vtable out of range";
    return false;
  }
  *out = cl_data_addr(cx->fb, cx->mod->syms[cx->mod->data->vtables.ptr[vtable]]);
  return true;
}

/* A call of the function at `code` with one i64 argument, giving `result` words (0 or 1). */
static cl_val call_word(ClCx *cx, cl_val code, cl_val argument, bool result) {
  cl *cl = cx->mod->cl;
  cl_sig sig = cl_sig_new(cl);
  cl_sig_param(cl, sig, CL_I64, CL_EXT_NONE);
  if (result) {
    cl_sig_ret(cl, sig, CL_I64, CL_EXT_NONE);
  }
  cl_val out = {0};
  cl_call_indirect(cx->fb, sig, code, &argument, 1, result ? &out : NULL);
  return out;
}

/* `iface.new` boxes the operand on the heap (owned); `iface.borrow` keeps it in the frame when nothing outlives it
 * (view) and on the heap otherwise (boxed, freed with the value). */
static bool iface_new(ClCx *cx, const MirInst *inst) {
  const MirTy type = clx_value_type(cx, inst->args[0]);
  const bool framed = inst->op == MOP_IfaceBorrow && cx->borrowed != NULL && cx->borrowed[inst->res];
  cl_val table = {0};
  if (!vtable_word(cx, inst->imm.a, &table)) {
    return false;
  }
  uint32_t tag = TAG_VIEW;
  cl_val object;
  if (framed) {
    object = cl_stack_addr(cx->fb, cl_stack_slot(cx->fb, clx_slot_bytes(cx, type), 3), 0);
  } else {
    tag = inst->op == MOP_IfaceNew ? TAG_OWNED : TAG_BOX;
    object = clx_alloc(cx, mir_type_mem(cx->layouts, type).size);
  }
  clx_set(cx, inst->res, 0, object);
  if (clx_leaves(cx, type).len > 0) {
    clx_leaves_at(cx, inst->args[0], object, false);
  }
  clx_set(cx, inst->res, 1, cl_iadd(cx->fb, table, clx_const(cx, tag)));
  return true;
}

/* `iface.own`: a box of its own holding a bitwise copy of the payload `iface` points at (the payload's size is the word
 * after the clone in its vtable), tagged box-only, so dropping the copy frees the box and leaves the payload to the
 * value it was borrowed from. */
static void iface_own(ClCx *cx, const MirInst *inst) {
  cl_fn *f = cx->fb;
  const MirTyData *data = mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]));
  const cl_val table = untag(cx, inst->args[0]);
  const cl_val size = cl_load(f, CL_I64, CL_NOTRAP, table, (int32_t)(8 * (2 + cx->module->ifaces.ptr[data->id].nmethods)));
  const cl_val bytes = cl_select(f, cl_icmp(f, CL_EQ, size, clx_const(cx, 0)), clx_const(cx, 1), size);
  const cl_func alloc = clx_runtime_func(cx->mod, "msrt_alloc", 1, true);
  const cl_val block = cl_call1(f, alloc, &bytes, 1);
  cl_copy_dyn(f, block, clx_get(cx, inst->args[0], 0), size);
  clx_set(cx, inst->res, 0, block);
  clx_set(cx, inst->res, 1, cl_iadd(f, table, clx_const(cx, TAG_BOX)));
}

/* `clone` of an interface value: the payload copier sits in the vtable after the methods. The copy owns its payload
 * whatever the source did, so the tag bits come off. */
static bool iface_clone(ClCx *cx, const MirInst *inst) {
  const MirTyData *data = mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]));
  if (data->kind != MK_IFACE) {
    return false;
  }
  const cl_val table = untag(cx, inst->args[0]);
  const cl_val copier = cl_load(cx->fb, CL_I64, CL_NOTRAP, table,
                                      (int32_t)(8 * (1 + cx->module->ifaces.ptr[data->id].nmethods)));
  clx_set(cx, inst->res, 0, call_word(cx, copier, clx_get(cx, inst->args[0], 0), true));
  clx_set(cx, inst->res, 1, table);
  return true;
}

bool clx_iface_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_IfaceNew:
  case MOP_IfaceBorrow:
    return iface_new(cx, inst);
  case MOP_IfaceOwn:
    iface_own(cx, inst);
    return true;
  case MOP_IfaceData:
    clx_copy_leaf(cx, inst->res, 0, inst->args[0], 0);
    return true;
  case MOP_IfaceTag:
    clx_set(cx, inst->res, 0, cl_band(cx->fb, clx_get(cx, inst->args[0], 1), clx_const(cx, TAG_MASK)));
    return true;
  case MOP_Clone:
    if (iface_clone(cx, inst)) {
      return true;
    }
    break;
  case MOP_IfaceIs: {
    if (inst->imm.a >= cx->module->vtables.len) {
      cx->why = "vtable out of range";
      return false;
    }
    const MirVtable *vt = &cx->module->vtables.ptr[inst->imm.a];
    if (vt->type_id != 0) {
      const cl_val actual = cl_load(cx->fb, CL_I64, CL_NOTRAP, untag(cx, inst->args[0]), (int32_t)((vt->nmethods + 3) * 8));
      const cl_val want = cl_iconst(cx->fb, CL_I64, (int64_t)vt->type_id);
      clx_set(cx, inst->res, 0, cl_icmp(cx->fb, CL_EQ, actual, want));
      return true;
    }
    cl_val want = {0};
    if (!vtable_word(cx, inst->imm.a, &want)) {
      return false;
    }
    clx_set(cx, inst->res, 0, cl_icmp(cx->fb, CL_EQ, untag(cx, inst->args[0]), want));
    return true;
  }
  case MOP_IfaceDestroy: {
    const cl_val drop = cl_load(cx->fb, CL_I64, CL_NOTRAP, untag(cx, inst->args[0]), 0);
    (void)call_word(cx, drop, clx_get(cx, inst->args[0], 0), false);
    return true;
  }
  default:
    break;
  }
  *handled = false;
  return true;
}
