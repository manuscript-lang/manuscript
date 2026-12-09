/* Owns Cranelift one-sided branches, wide stack cells, option/alternative ops, and function lowering. */
#include "compiler/emit_cl/cl_cx.h"

#include "abi/layout.h"
#include "base/alloc.h"
#include "base/fatal.h"

/* ---- one-sided branches ---- */

ClIf clx_if_begin(ClCx *cx, cl_val condition, uint32_t words) {
  cl_fn *f = cx->fb;
  ClIf branch = {.then = cl_block_new(f), .join = cl_block_new(f), .words = words};
  cl_val fixed[CLX_IF_WORDS], *zeros = words <= CLX_IF_WORDS ? fixed : ms_alloc(words * sizeof *zeros);
  for (uint32_t w = 0; w < words; w++) {
    (void)cl_block_param_add(f, branch.join, CL_I64);
    zeros[w] = clx_const(cx, 0);
  }
  cl_brif(f, condition, branch.then, NULL, 0, branch.join, zeros, words);
  if (zeros != fixed) ms_free(zeros);
  cl_enter(f, branch.then);
  cx->cur = branch.then;
  return branch;
}

void clx_if_end(ClCx *cx, const ClIf *branch, const cl_val *values, cl_val *joined) {
  cl_fn *f = cx->fb;
  cl_jump(f, branch->join, values, branch->words);
  cl_enter(f, branch->join);
  cx->cur = branch->join;
  for (uint32_t w = 0; w < branch->words; w++) joined[w] = cl_block_param(f, branch->join, w);
}

/* ---- stack cells for wide values ---- */

static void note_use(ClCx *cx, MirValue value, uint32_t block, uint32_t at) {
  ClCell *cell = &cx->cells[value];
  if (!cell->wide) return;
  if (cell->def_block != block + 1) cell->local = false;
  else if (at > cell->last_use) cell->last_use = at;
}

static void clx_cell_define(ClCx *cx, MirValue value) {
  ClCell *cell = &cx->cells[value];
  const uint32_t bytes = cell->bytes < 8 ? 8 : cell->bytes;
  uint32_t at = 0;
  while (at < cx->npool && (cx->pool[at].busy || cx->pool[at].bytes != bytes)) at++;
  if (at == cx->npool) {
    if (cx->npool == cx->cap_pool) {
      cx->cap_pool = cx->cap_pool == 0 ? 8 : cx->cap_pool * 2;
      cx->pool = ms_realloc(cx->pool, cx->cap_pool * sizeof *cx->pool);
    }
    cx->pool[cx->npool++] = (struct ClPooled){.slot = cl_stack_slot(cx->fb, bytes, 3), .bytes = bytes};
  }
  cx->pool[at].busy = true;
  cell->slot = cx->pool[at].slot;
  cell->is_slot = cell->made = true;
}

static void clx_plan_cells(ClCx *cx) {
  cx->cells = NULL;
  if (cx->wide_leaves == 0) return;
  const MirFunc *func = cx->func;
  ClCell *cells = MS_ARENA_NEW_ARRAY(cx->arena, ClCell, func->values.len + 1);
  for (uint32_t v = 0; v < func->values.len; v++) {
    const MsSpan leaves = clx_value_leaves(cx, v);
    if (leaves.len <= cx->wide_leaves) continue;
    cells[v].offsets = MS_ARENA_NEW_ARRAY(cx->arena, uint32_t, leaves.len + 1);
    cells[v].bytes = mir_mem_layout(leaves, cells[v].offsets).size;
    cells[v].wide = true;
  }
  cx->cells = cells;
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t i = 0; i < data->insts.len; i++) {
      const MirValue res = data->insts.ptr[i].res;
      if (res != MIR_NONE && cx->cells[res].wide) {
        cx->cells[res].local = true;
        cx->cells[res].def_block = b + 1;
        cx->cells[res].last_use = i;
      }
    }
  }
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t i = 0; i < data->insts.len; i++) {
      const MirInst *inst = &data->insts.ptr[i];
      for (uint32_t arg = 0; arg < inst->nargs; arg++) note_use(cx, inst->args[arg], b, i);
    }
    const MirTerm *term = &data->term;
    const uint32_t end = (uint32_t)data->insts.len;
    if (term->value != MIR_NONE) note_use(cx, term->value, b, end);
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirTarget *edge = mir_term_target_const(term, t);
      for (uint32_t arg = 0; arg < edge->nargs; arg++) note_use(cx, edge->args[arg], b, end);
    }
  }
}

cl_val clx_cell(ClCx *cx, MirValue value) {
  ClCell *cell = &cx->cells[value];
  if (!cell->made) {
    cell->slot = cl_stack_slot(cx->fb, cell->bytes < 8 ? 8 : cell->bytes, 3);
    cell->is_slot = cell->made = true;
  }
  return cell->is_slot ? cl_stack_addr(cx->fb, cell->slot, 0) : cell->addr;
}

static cl_val plus(ClCx *cx, cl_val base, uint32_t offset) {
  return offset == 0 ? base : cl_iadd(cx->fb, base, clx_const(cx, offset));
}

static uint32_t run_end(const uint32_t *offsets, MsSpan leaves, uint32_t at, uint32_t end) {
  uint32_t next = at + 1;
  while (next < end && offsets[next] == offsets[next - 1] + mir_leaf_size((MirLeaf)leaves.ptr[next - 1])) next++;
  return next;
}

static uint32_t run_bytes(const uint32_t *offsets, MsSpan leaves, uint32_t at, uint32_t next) {
  return offsets[next - 1] + mir_leaf_size((MirLeaf)leaves.ptr[next - 1]) - offsets[at];
}

void clx_copy_cell_bytes(ClCx *cx, MirValue value, cl_val base, bool load) {
  const MsSpan leaves = clx_value_leaves(cx, value);
  const uint32_t *offsets = cx->cells[value].offsets;
  const cl_val cell = clx_cell(cx, value);
  for (uint32_t at = 0; at < leaves.len;) {
    const uint32_t next = run_end(offsets, leaves, at, (uint32_t)leaves.len), bytes = run_bytes(offsets, leaves, at, next);
    const cl_val a = plus(cx, cell, offsets[at]), b = plus(cx, base, offsets[at]);
    if (load) cl_copy(cx->fb, a, b, bytes);
    else cl_copy(cx->fb, b, a, bytes);
    at = next;
  }
}

void clx_copy_run(ClCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from, uint32_t count) {
  if (count == 0) return;
  bool same = clx_is_wide(cx, dst) && clx_is_wide(cx, src);
  if (same) {
    const MsSpan dl = clx_value_leaves(cx, dst), sl = clx_value_leaves(cx, src);
    const uint32_t *doff = cx->cells[dst].offsets, *soff = cx->cells[src].offsets;
    for (uint32_t i = 0; i < count && same; i++) {
      same = dl.ptr[to + i] == sl.ptr[from + i] && doff[to + i] - doff[to] == soff[from + i] - soff[from];
    }
  }
  if (!same) {
    for (uint32_t i = 0; i < count; i++) clx_copy_leaf(cx, dst, to + i, src, from + i);
    return;
  }
  const MsSpan leaves = clx_value_leaves(cx, dst);
  const uint32_t *doff = cx->cells[dst].offsets, *soff = cx->cells[src].offsets;
  const cl_val dcell = clx_cell(cx, dst), scell = clx_cell(cx, src);
  for (uint32_t at = to; at < to + count;) {
    const uint32_t next = run_end(doff, leaves, at, to + count);
    cl_copy(cx->fb, plus(cx, dcell, doff[at]), plus(cx, scell, soff[from + (at - to)]), run_bytes(doff, leaves, at, next));
    at = next;
  }
}

void clx_zero_run(ClCx *cx, MirValue dst, uint32_t from, uint32_t count) {
  const MsSpan leaves = clx_value_leaves(cx, dst);
  if (!clx_is_wide(cx, dst)) {
    for (uint32_t i = 0; i < count; i++) clx_zero_leaf(cx, dst, from + i, (MirLeaf)leaves.ptr[from + i]);
    return;
  }
  const uint32_t *offsets = cx->cells[dst].offsets;
  const cl_val cell = clx_cell(cx, dst);
  for (uint32_t at = from; at < from + count;) {
    const uint32_t next = run_end(offsets, leaves, at, from + count);
    cl_fill(cx->fb, plus(cx, cell, offsets[at]), 0, run_bytes(offsets, leaves, at, next));
    at = next;
  }
}

/* ---- alternatives and optionals ---- */

#define NONE_STRING_WORD ((uint64_t)MS_STRING_TAG_STATIC << MS_STRING_TAG_SHIFT)

static void alt_retag(ClCx *cx, const MirInst *inst, bool to_variant) {
  cl_fn *f = cx->fb;
  const MsSpan from = clx_value_leaves(cx, inst->args[0]), to = clx_value_leaves(cx, inst->res);
  cl_val tag = clx_get(cx, inst->args[0], 0);
  if (clx_reg_type((MirLeaf)from.ptr[0]) == CL_I8) tag = cl_cast(f, CL_UEXTEND, CL_I64, tag);
  cl_val moved = to_variant ? cl_ishl(f, tag, clx_const(cx, 1))
                            : cl_cast(f, CL_UEXTEND, CL_I64, cl_icmp(f, CL_NE, tag, clx_const(cx, 0)));
  if (clx_reg_type((MirLeaf)to.ptr[0]) == CL_I8) moved = cl_cast(f, CL_IREDUCE, CL_I8, moved);
  clx_set(cx, inst->res, 0, moved);
  clx_copy_run(cx, inst->res, 1, inst->args[0], 1, (uint32_t)to.len - 1);
}

bool clx_option_op(ClCx *cx, const MirInst *inst, bool *handled) {
  *handled = true;
  switch ((MirOp)inst->op) {
  case MOP_AltNew:
  case MOP_AltView: {
    const MirShape *shape = mir_shape(cx->layouts, clx_value_type(cx, inst->res));
    const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
    const uint32_t case_index = inst->imm.b;
    if (shape->alt == MIR_ALT_BOXED) {
      if (fields->case_start[case_index + 1] == fields->case_start[case_index]) {
        const uint32_t sym = mir_data_unit(cx->mod->data, inst->imm.a, case_index);
        if (sym == MIR_NONE) { cx->why = "alt.new without a unit block"; return false; }
        clx_set(cx, inst->res, 0, cl_data_addr(cx->fb, cx->mod->syms[sym]));
        return true;
      }
      uint32_t *offsets = mir_block_offsets(cx->arena, shape);
      const cl_val base = clx_alloc(cx, mir_mem_layout(shape->block, NULL).size);
      clx_set(cx, inst->res, 0, base);
      cl_store(cx->fb, CL_NOTRAP, clx_const(cx, case_index), base, (int32_t)offsets[0]);
      const uint32_t first = fields->case_start[case_index];
      for (uint32_t f = first; f < fields->case_start[case_index + 1]; f++) {
        for (uint32_t l = 0; l < fields->fields[f].nleaves; l++) {
          const uint32_t slot = fields->fields[f].leaves[l];
          clx_store_leaf(cx, (MirLeaf)shape->block.ptr[slot], inst->args[f - first], l, base, (int32_t)offsets[slot]);
        }
      }
      return true;
    }
    const MsSpan leaves = clx_value_leaves(cx, inst->res);
    clx_set(cx, inst->res, 0, clx_reg_type((MirLeaf)leaves.ptr[0]) == CL_I8 ? cl_iconst(cx->fb, CL_I8, case_index)
                                                                             : clx_const(cx, case_index));
    for (uint32_t l = 1; l < leaves.len; l++) {
      uint32_t operand = 0, source = 0;
      if (mir_alt_slot_source(fields, case_index, l, &operand, &source)) clx_copy_leaf(cx, inst->res, l, inst->args[operand], source);
      else clx_zero_leaf(cx, inst->res, l, (MirLeaf)leaves.ptr[l]);
    }
    return true;
  }
  case MOP_AltGet:
  case MOP_AltTake: {
    const MirShape *shape = mir_shape(cx->layouts, clx_value_type(cx, inst->args[0]));
    const MirAltFields *fields = mir_alt_fields(cx->layouts, inst->imm.a);
    const MirAltField *field = &fields->fields[fields->case_start[inst->imm.b] + inst->imm.c];
    if (shape->alt != MIR_ALT_BOXED) {
      for (uint32_t l = 0; l < field->nleaves; l++) clx_copy_leaf(cx, inst->res, l, inst->args[0], field->leaves[l]);
      return true;
    }
    uint32_t *offsets = mir_block_offsets(cx->arena, shape);
    const cl_val base = clx_arg(cx, inst, 0);
    for (uint32_t l = 0; l < field->nleaves; l++) {
      const uint32_t slot = field->leaves[l];
      clx_load_leaf(cx, (MirLeaf)shape->block.ptr[slot], inst->res, l, base, (int32_t)offsets[slot]);
    }
    return true;
  }
  case MOP_AltTag:
    if (mir_shape(cx->layouts, clx_value_type(cx, inst->args[0]))->alt != MIR_ALT_BOXED) clx_copy_leaf(cx, inst->res, 0, inst->args[0], 0);
    else clx_set(cx, inst->res, 0, cl_load(cx->fb, CL_I64, CL_NOTRAP, clx_arg(cx, inst, 0), 0));
    return true;
  case MOP_AltPlain: {
    const MirTyData *from = mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]));
    const MirTyData *to = mir_ty_data(cx->module, clx_value_type(cx, inst->res));
    if (from->kind == MK_ALT && to->kind == MK_ALT && cx->module->alts.ptr[from->id].ncases != cx->module->alts.ptr[to->id].ncases) {
      alt_retag(cx, inst, false);
    } else {
      clx_copy_run(cx, inst->res, 0, inst->args[0], 0, (uint32_t)clx_value_leaves(cx, inst->res).len);
    }
    return true;
  }
  case MOP_AltBorrow: alt_retag(cx, inst, true); return true;
  case MOP_OptNone:
    clx_zero_run(cx, inst->res, 0, (uint32_t)clx_value_leaves(cx, inst->res).len);
    if (mir_is_str_like(cx->layouts, clx_value_type(cx, inst->res))) clx_set(cx, inst->res, 1, clx_const(cx, (int64_t)NONE_STRING_WORD));
    return true;
  case MOP_OptIsSome: {
    cl_fn *f = cx->fb;
    const MirValue src = inst->args[0];
    const MsSpan leaves = clx_value_leaves(cx, src);
    if (mir_is_str_like(cx->layouts, clx_value_type(cx, src))) {
      cl_val tag = cl_bxor(f, clx_get(cx, src, 1), clx_const(cx, (int64_t)NONE_STRING_WORD));
      clx_set(cx, inst->res, 0, cl_icmp(f, CL_NE, cl_bor(f, clx_get(cx, src, 0), tag), clx_const(cx, 0)));
    } else if (leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_I64) {
      clx_set(cx, inst->res, 0, cl_icmp(f, CL_NE, clx_get(cx, src, 0), clx_const(cx, 0)));
    } else {
      clx_copy_leaf(cx, inst->res, 0, src, 0);
    }
    return true;
  }
  case MOP_OptSome:
  case MOP_OptView: {
    const MirTy inner = mir_ty_data(cx->module, clx_value_type(cx, inst->res))->elem;
    if (mir_layouts_opt_boxed(cx->layouts, inner)) {
      const MsSpan leaves = clx_leaves(cx, inner);
      const cl_val base = clx_alloc(cx, mir_mem_layout(leaves, NULL).size);
      clx_set(cx, inst->res, 0, base);
      if (leaves.len != 0) clx_leaves_at(cx, inst->args[0], base, false);
      return true;
    }
    uint32_t at = 0;
    if (mir_opt_has_flag(cx->layouts, clx_value_type(cx, inst->res))) {
      clx_set(cx, inst->res, 0, cl_iconst(cx->fb, CL_I8, 1));
      at = 1;
    }
    clx_copy_run(cx, inst->res, at, inst->args[0], 0, (uint32_t)clx_value_leaves(cx, inst->args[0]).len);
    return true;
  }
  case MOP_OptGet: {
    const MirTy inner = mir_ty_data(cx->module, clx_value_type(cx, inst->args[0]))->elem;
    if (mir_layouts_opt_boxed(cx->layouts, inner)) clx_leaves_at(cx, inst->res, clx_arg(cx, inst, 0), true);
    else clx_copy_run(cx, inst->res, 0, inst->args[0], mir_opt_has_flag(cx->layouts, clx_value_type(cx, inst->args[0])) ? 1 : 0,
                      (uint32_t)clx_value_leaves(cx, inst->res).len);
    return true;
  }
  default: *handled = false; return true;
  }
}

/* ---- block edges, terminators, instructions, function driver ---- */

static uint32_t arg_words(ClCx *cx, MirValue arg) {
  return clx_is_wide(cx, arg) ? 1 : (uint32_t)clx_value_leaves(cx, arg).len;
}

static uint32_t edge_values(ClCx *cx, const MirTarget *target, cl_val **out) {
  uint32_t count = 0;
  for (uint32_t arg = 0; arg < target->nargs; arg++) count += arg_words(cx, target->args[arg]);
  cl_val *values = ms_alloc((count + 1) * sizeof(cl_val));
  uint32_t at = 0;
  const MirBlockData *dst = &cx->func->blocks.ptr[target->block];
  for (uint32_t arg = 0; arg < target->nargs; arg++) {
    const MirValue value = target->args[arg];
    if (clx_is_wide(cx, value)) {
      cl_val addr = clx_cell(cx, value);
      bool is_param = false;
      for (uint32_t p = 0; p < dst->params.len && !is_param; p++) is_param = dst->params.ptr[p].value == value;
      if (is_param) {
        const uint32_t tat = cx->temps_used++;
        if (tat == cx->ntemps) {
          if (cx->ntemps == cx->cap_temps) {
            cx->cap_temps = cx->cap_temps == 0 ? 4 : cx->cap_temps * 2;
            cx->temps = ms_realloc(cx->temps, cx->cap_temps * sizeof *cx->temps);
          }
          cx->temps[cx->ntemps++] = (struct ClTemp){.bytes = 0};
        }
        const uint32_t bytes = cx->cells[value].bytes;
        if (cx->temps[tat].bytes < bytes) {
          cx->temps[tat].slot = cl_stack_slot(cx->fb, bytes < 8 ? 8 : bytes, 3);
          cx->temps[tat].bytes = bytes;
        }
        const cl_val copy = cl_stack_addr(cx->fb, cx->temps[tat].slot, 0);
        cl_copy(cx->fb, copy, addr, bytes);
        addr = copy;
      }
      values[at++] = addr;
      continue;
    }
    const uint32_t leaves = (uint32_t)clx_value_leaves(cx, value).len;
    for (uint32_t l = 0; l < leaves; l++) values[at++] = clx_get(cx, value, l);
  }
  *out = values;
  return count;
}

static void jump_to(ClCx *cx, const MirTarget *target) {
  cl_val *values = NULL;
  const uint32_t count = edge_values(cx, target, &values);
  cl_jump(cx->fb, cx->blocks[target->block], values, count);
  ms_free(values);
}

static cl_block switch_edge(ClCx *cx, const MirTarget *target) {
  uint32_t leaves = 0;
  for (uint32_t arg = 0; arg < target->nargs; arg++) leaves += arg_words(cx, target->args[arg]);
  if (leaves == 0) return cx->blocks[target->block];
  const cl_block trampoline = cl_block_new(cx->fb);
  cl_enter(cx->fb, trampoline);
  jump_to(cx, target);
  return trampoline;
}

static bool lower_terminator(ClCx *cx, const MirTerm *term) {
  cl_fn *f = cx->fb;
  cx->temps_used = 0;
  switch ((MirTermKind)term->kind) {
  case MT_BR: jump_to(cx, &term->a); return true;
  case MT_CONDBR: {
    cl_val *then_v = NULL, *else_v = NULL;
    const uint32_t tc = edge_values(cx, &term->a, &then_v), ec = edge_values(cx, &term->b, &else_v);
    cl_brif(f, clx_get(cx, term->value, 0), cx->blocks[term->a.block], then_v, tc, cx->blocks[term->b.block], else_v, ec);
    ms_free(then_v);
    ms_free(else_v);
    return true;
  }
  case MT_SWITCH: {
    uint64_t *keys = ms_alloc((term->ncases + 1) * sizeof(uint64_t));
    cl_block *targets = ms_alloc((term->ncases + 1) * sizeof(cl_block));
    for (uint32_t i = 0; i < term->ncases; i++) {
      keys[i] = (uint64_t)term->cases[i].value;
      targets[i] = switch_edge(cx, &term->cases[i].target);
    }
    const cl_block fallback = switch_edge(cx, &term->b);
    cl_enter(f, cx->cur);
    cl_switch(f, clx_get(cx, term->value, 0), fallback, keys, targets, term->ncases);
    ms_free(keys);
    ms_free(targets);
    return true;
  }
  case MT_RET: {
    const uint32_t leaves = term->value == MIR_NONE ? 0 : (uint32_t)clx_value_leaves(cx, term->value).len;
    if (leaves == 1) cl_ret1(f, clx_get(cx, term->value, 0));
    else if (mir_ret_pair(leaves, cx->wide_leaves)) {
      const cl_val pair[2] = {clx_get(cx, term->value, 0), clx_get(cx, term->value, 1)};
      cl_ret(f, pair, 2);
    } else {
      if (leaves > 1) clx_leaves_at(cx, term->value, cx->result_area, false);
      cl_ret0(f);
    }
    return true;
  }
  case MT_UNREACHABLE: cl_trap(f, 2); return true;
  case MT_FAULT:
    if (term->fault == MF_POSTED) cl_call(f, clx_post_func(cx->mod, CLX_POST_FAULT_POSTED), NULL, 0, NULL);
    cl_trap(f, 2);
    return true;
  default: cx->why = "terminator"; return false;
  }
}

static void set_place(ClCx *cx, MirLoc loc, uint32_t body) {
  const bool known = !mir_loc_none(loc) && loc.line != 0;
  uint32_t file = known && loc.file != MIR_NONE ? loc.file : cx->func->loc.file;
  if (file < cx->module->files.len) file = cx->mod->cgu->file_map[file];
  cl_srcloc(cx->fb, file, known ? loc.line : body, known && loc.scope != 0 ? cx->scope_base + loc.scope : cx->body_scope);
}

static bool lower_instruction(ClCx *cx, const MirInst *inst) {
  bool handled = false, ok = clx_scalar_op(cx, inst, &handled);
  if (!handled) ok = clx_checked_op(cx, inst, &handled);
  if (!handled) ok = clx_record_op(cx, inst, &handled);
  if (!handled) ok = clx_data_op(cx, inst, &handled);
  if (!handled) ok = clx_option_op(cx, inst, &handled);
  if (!handled) ok = clx_list_op(cx, inst, &handled);
  if (!handled) ok = clx_closure_op(cx, inst, &handled);
  if (!handled) ok = clx_iface_op(cx, inst, &handled);
  if (!handled) ok = clx_string_op(cx, inst, &handled);
  if (!handled) ok = clx_memory_op(cx, inst, &handled);
  if (!handled) ok = clx_call_op(cx, inst, &handled);
  if (!handled) { cx->why = mir_op_info[inst->op].name; return false; }
  if (!ok) return false;
  int64_t lo = 0, hi = 0;
  if (!mir_sized_result_range(cx->module, cx->func, inst, &lo, &hi)) return true;
  cl_fn *f = cx->fb;
  cl_val result = clx_get(cx, inst->res, 0);
  cl_val outside = cl_bor(f, cl_icmp(f, CL_SLT, result, clx_const(cx, lo)), cl_icmp(f, CL_SGT, result, clx_const(cx, hi)));
  clx_fault_if(cx, outside, CLX_POST_INT_RANGE, NULL, 0);
  return true;
}

static bool lower_block(ClCx *cx, uint32_t block, uint32_t body) {
  const MirBlockData *data = &cx->func->blocks.ptr[block];
  cx->cur = cx->blocks[block];
  cl_enter(cx->fb, cx->cur);
  if (cx->cells != NULL) {
    for (uint32_t at = 0; at < cx->npool; at++) cx->pool[at].busy = false;
  }
  for (uint32_t p = 0; p < data->params.len && block != 0; p++) {
    const MirValue v = data->params.ptr[p].value;
    if (clx_is_wide(cx, v)) cl_copy(cx->fb, clx_cell(cx, v), cx->cells[v].incoming, cx->cells[v].bytes);
  }
  for (uint32_t i = 0; i < data->insts.len; i++) {
    const MirInst *inst = &data->insts.ptr[i];
    cx->cur_block = block;
    cx->cur_index = i;
    if (cx->places) set_place(cx, inst->loc, body);
    if (cx->cells != NULL && inst->res != MIR_NONE && cx->cells[inst->res].local) clx_cell_define(cx, inst->res);
    if (!lower_instruction(cx, inst)) return false;
    if (cx->cells != NULL) {
      for (uint32_t arg = 0; arg <= inst->nargs; arg++) {
        const MirValue v = arg < inst->nargs ? inst->args[arg] : inst->res;
        if (v == MIR_NONE || !cx->cells[v].wide || !cx->cells[v].local || cx->cells[v].last_use != i) continue;
        for (uint32_t at = 0; at < cx->npool; at++) {
          if (cx->pool[at].slot.id == cx->cells[v].slot.id) cx->pool[at].busy = false;
        }
      }
    }
  }
  cx->cur_block = block;
  cx->cur_index = (uint32_t)data->insts.len;
  if (cx->places) set_place(cx, data->term_loc, body);
  return lower_terminator(cx, &data->term);
}

bool clx_lower_function(ClCx *cx) {
  const MirFunc *func = cx->func;
  if (!mir_func_emit_ok(cx->layouts, func, &cx->why)) return false;
  MsArena scratch = {0};
  cx->arena = &scratch;
  const uint32_t nvalues = (uint32_t)func->values.len, nblocks = (uint32_t)func->blocks.len;
  uint32_t *first = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, nvalues + 1), total = 0;
  for (uint32_t v = 0; v < nvalues; v++) { first[v] = total; total += (uint32_t)clx_value_leaves(cx, v).len; }
  cx->first = first;
  clx_plan_cells(cx);
  cx->regs = MS_ARENA_NEW_ARRAY(&scratch, cl_val, total + 1);
  cx->blocks = MS_ARENA_NEW_ARRAY(&scratch, cl_block, nblocks + 1);
  MirBlock *order = NULL;
  const uint32_t reachable = mir_rpo(&scratch, func, &order);
  cx->has_result_area = false;
  clx_frame_areas(cx);
  cl_fn_begin(cx->fb, cx->mod->funcs[cx->index]);
  const cl_block entry = cx->blocks[0] = cl_entry(cx->fb);
  uint32_t param_at = 0;
  if (clx_leaves(cx, func->ret).len > 1 && !mir_ret_pair((uint32_t)clx_leaves(cx, func->ret).len, cx->wide_leaves)) {
    cx->has_result_area = true;
    cx->result_area = cl_block_param(cx->fb, entry, param_at++);
  }
  for (uint32_t p = 0; p < func->nparams; p++) {
    const MirValue v = func->blocks.ptr[0].params.ptr[p].value;
    if (clx_is_indirect(cx, func->params[p].ty)) {
      const cl_val addr = cl_block_param(cx->fb, entry, param_at++);
      if (clx_is_wide(cx, v)) { cx->cells[v].addr = addr; cx->cells[v].is_slot = false; cx->cells[v].made = true; }
      else clx_leaves_at(cx, v, addr, true);
      continue;
    }
    const uint32_t leaves = (uint32_t)clx_value_leaves(cx, v).len;
    for (uint32_t l = 0; l < leaves; l++) clx_set(cx, v, l, cl_block_param(cx->fb, entry, param_at++));
  }
  if (cx->places) {
    for (size_t i = 0; i < func->names.len; i++) {
      const MirNamedValue *named = &func->names.ptr[i];
      uint32_t arg = 0;
      for (uint32_t p = 0; p < func->nparams && arg == 0; p++) arg = func->blocks.ptr[0].params.ptr[p].value == named->value ? p + 1 : 0;
      const MirTy ty = arg == 0 ? MIR_NONE : func->params[arg - 1].ty;
      const char *type_name = NULL;
      uint32_t bits = 0, encoding = 0;
      if (arg == 0 || !named->param || named->scope != 0 || clx_is_indirect(cx, ty) || clx_leaves(cx, ty).len != 1 ||
          !mir_debug_scalar(cx->module, ty, &type_name, &bits, &encoding)) {
        continue;
      }
      const MsSpan name = ms_names_span(&cx->module->names, named->name);
      char *text = ms_alloc(name.len + 1);
      __builtin_memcpy(text, name.ptr, name.len);
      text[name.len] = 0;
      cl_var(cx->fb, clx_get(cx, named->value, 0), text, type_name, bits / 8, encoding, 1);
      ms_free(text);
    }
  }
  for (uint32_t at = 1; at < reachable; at++) {
    const uint32_t blk = order[at];
    const MirBlockData *data = &func->blocks.ptr[blk];
    cx->blocks[blk] = cl_block_new(cx->fb);
    for (uint32_t idx = 0; idx < data->params.len; idx++) {
      const MirValue param = data->params.ptr[idx].value;
      if (clx_is_wide(cx, param)) {
        cx->cells[param].incoming = cl_block_param_add(cx->fb, cx->blocks[blk], CL_I64);
        cx->cells[param].has_incoming = true;
      } else {
        MsSpan leaves = clx_value_leaves(cx, param);
        for (uint32_t l = 0; l < leaves.len; l++) clx_set(cx, param, l, cl_block_param_add(cx->fb, cx->blocks[blk], clx_reg_type(leaves.ptr[l])));
      }
    }
    if (data->cold) cl_cold(cx->fb, cx->blocks[blk]);
  }
  cx->borrowed = mir_framed_iface_borrows(&scratch, cx->module, func);
  const uint32_t body = mir_func_body_line(func);
  bool ok = true;
  for (uint32_t at = 0; ok && at < reachable; at++) ok = lower_block(cx, order[at], body);
  if (ok) {
    cl_seal_all(cx->fb);
    if (cl_fn_end(cx->fb) != 0) { cx->why = "Cranelift refused the function"; ok = false; }
  }
  ms_arena_free(&scratch);
  cx->arena = NULL;
  cx->borrowed = NULL;
  cx->cells = NULL;
  cx->blocks = NULL;
  cx->regs = NULL;
  cx->first = NULL;
  ms_free(cx->pool); cx->pool = NULL; cx->npool = cx->cap_pool = 0;
  ms_free(cx->temps); cx->temps = NULL; cx->ntemps = cx->cap_temps = cx->temps_used = 0;
  return ok;
}
