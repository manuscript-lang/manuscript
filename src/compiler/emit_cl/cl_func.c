#include "compiler/emit_cl/cl_cx.h"

#include "base/alloc.h"
#include "base/fatal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_pass.h"
#include <string.h>

/* Owns the one-sided branch the lowering uses where LLVM's emitter writes `emit_if`: a side that runs only when a
 * condition holds, and a join whose words are zero when the side was skipped. */

ClIf clx_if_begin(ClCx *cx, cl_val condition, uint32_t words) {
  cl_fn *f = cx->fb;
  ClIf branch = {.then = cl_block_new(f), .join = cl_block_new(f), .words = words};
  cl_val fixed[CLX_IF_WORDS];
  cl_val *zeros = words <= CLX_IF_WORDS ? fixed : ms_alloc(words * sizeof *zeros);
  for (uint32_t word = 0; word < words; word++) {
    (void)cl_block_param_add(f, branch.join, CL_I64);
    zeros[word] = clx_const(cx, 0);
  }
  cl_brif(f, condition, branch.then, NULL, 0, branch.join, zeros, words);
  if (zeros != fixed) {
    ms_free(zeros);
  }
  cl_enter(f, branch.then);
  cx->cur = branch.then;
  return branch;
}

void clx_if_end(ClCx *cx, const ClIf *branch, const cl_val *values, cl_val *joined) {
  cl_fn *f = cx->fb;
  cl_jump(f, branch->join, values, branch->words);
  cl_enter(f, branch->join);
  cx->cur = branch->join;
  for (uint32_t word = 0; word < branch->words; word++) {
    joined[word] = cl_block_param(f, branch->join, word);
  }
}

/* Owns the values that live in stack cells: which they are, where their leaves lie, and the bulk copies and fills
 * that replace a load and a store per leaf (see ClCell in cl_cx.h). */


bool clx_is_wide(const ClCx *cx, MirValue value) {
  return cx->cells != NULL && cx->cells[value].wide;
}

/* A wide value an instruction makes and only later instructions of the same block read has a cell that is dead after
 * its last reader; a pool shares the slots (Cranelift does not color stack slots, so frames would add up). */
static void note_use(ClCx *cx, MirValue value, uint32_t block, uint32_t at) {
  ClCell *cell = &cx->cells[value];
  if (!cell->wide) {
    return;
  }
  if (cell->def_block != block + 1) {
    cell->local = false;
  } else if (at > cell->last_use) {
    cell->last_use = at;
  }
}

static void plan_locals(ClCx *cx) {
  const MirFunc *func = cx->func;
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t index = 0; index < data->insts.len; index++) {
      const MirValue res = data->insts.ptr[index].res;
      if (res != MIR_NONE && cx->cells[res].wide) {
        cx->cells[res].local = true;
        cx->cells[res].def_block = block + 1;
        cx->cells[res].last_use = index;
      }
    }
  }
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t index = 0; index < data->insts.len; index++) {
      const MirInst *inst = &data->insts.ptr[index];
      for (uint32_t arg = 0; arg < inst->nargs; arg++) {
        note_use(cx, inst->args[arg], block, index);
      }
    }
    const MirTerm *term = &data->term;
    const uint32_t end = (uint32_t)data->insts.len;
    if (term->value != MIR_NONE) {
      note_use(cx, term->value, block, end);
    }
    for (uint32_t target = 0; target < mir_term_ntargets(term); target++) {
      const MirTarget *edge = mir_term_target_const(term, target);
      for (uint32_t arg = 0; arg < edge->nargs; arg++) {
        note_use(cx, edge->args[arg], block, end);
      }
    }
  }
}

static void clx_cell_define(ClCx *cx, MirValue value) {
  ClCell *cell = &cx->cells[value];
  const uint32_t bytes = cell->bytes < 8 ? 8 : cell->bytes;
  uint32_t at = 0;
  while (at < cx->npool && (cx->pool[at].busy || cx->pool[at].bytes != bytes)) {
    at++;
  }
  if (at == cx->npool) {
    if (cx->npool == cx->cap_pool) {
      cx->cap_pool = cx->cap_pool == 0 ? 8 : cx->cap_pool * 2;
      cx->pool = ms_realloc(cx->pool, cx->cap_pool * sizeof *cx->pool);
    }
    cx->pool[cx->npool++] = (struct ClPooled){.slot = cl_stack_slot(cx->fb, bytes, 3), .bytes = bytes};
  }
  cx->pool[at].busy = true;
  cell->slot = cx->pool[at].slot;
  cell->is_slot = true;
  cell->made = true;
}

static void clx_cells_release(ClCx *cx, const MirInst *inst, uint32_t index) {
  for (uint32_t arg = 0; arg <= inst->nargs; arg++) {
    const MirValue value = arg < inst->nargs ? inst->args[arg] : inst->res;
    if (value == MIR_NONE || !cx->cells[value].wide || !cx->cells[value].local || cx->cells[value].last_use != index) {
      continue;
    }
    for (uint32_t at = 0; at < cx->npool; at++) {
      if (cx->pool[at].slot.id == cx->cells[value].slot.id) {
        cx->pool[at].busy = false;
      }
    }
  }
}

static void clx_cells_release_all(ClCx *cx) {
  for (uint32_t at = 0; at < cx->npool; at++) {
    cx->pool[at].busy = false;
  }
}

static void clx_plan_cells(ClCx *cx) {
  cx->cells = NULL;
  if (cx->wide_leaves == 0) {
    return;
  }
  const MirFunc *func = cx->func;
  ClCell *cells = ms_alloc_zeroed((func->values.len + 1) * sizeof(ClCell));
  for (uint32_t value = 0; value < func->values.len; value++) {
    const MsSpan leaves = clx_value_leaves(cx, value);
    if (leaves.len <= cx->wide_leaves) {
      continue;
    }
    size_t bytes = 0;
    if (!ms_size_mul(leaves.len + 1, sizeof(uint32_t), &bytes)) {
      ms_fatal(MS_FATAL_OVERFLOW, "leaf count");
    }
    cells[value].offsets = ms_alloc_zeroed(bytes);
    cells[value].bytes = mir_mem_layout(leaves, cells[value].offsets).size;
    cells[value].wide = true;
  }
  cx->cells = cells;
  plan_locals(cx);
}

static void clx_free_cells(ClCx *cx) {
  if (cx->cells != NULL) {
    for (uint32_t value = 0; value < cx->func->values.len; value++) {
      ms_free(cx->cells[value].offsets);
    }
    ms_free(cx->cells);
    cx->cells = NULL;
  }
  ms_free(cx->pool);
  cx->pool = NULL;
  cx->npool = cx->cap_pool = 0;
  ms_free(cx->temps);
  cx->temps = NULL;
  cx->ntemps = cx->cap_temps = cx->temps_used = 0;
}

cl_val clx_cell(ClCx *cx, MirValue value) {
  ClCell *cell = &cx->cells[value];
  if (!cell->made) {
    cell->slot = cl_stack_slot(cx->fb, cell->bytes < 8 ? 8 : cell->bytes, 3);
    cell->is_slot = true;
    cell->made = true;
  }
  return cell->is_slot ? cl_stack_addr(cx->fb, cell->slot, 0) : cell->addr;
}

static void clx_cell_is(ClCx *cx, MirValue value, cl_val addr) {
  ClCell *cell = &cx->cells[value];
  cell->addr = addr;
  cell->is_slot = false;
  cell->made = true;
}

static cl_val clx_edge_temp(ClCx *cx, uint32_t bytes) {
  const uint32_t at = cx->temps_used++;
  if (at == cx->ntemps) {
    if (cx->ntemps == cx->cap_temps) {
      cx->cap_temps = cx->cap_temps == 0 ? 4 : cx->cap_temps * 2;
      cx->temps = ms_realloc(cx->temps, cx->cap_temps * sizeof *cx->temps);
    }
    cx->temps[cx->ntemps++] = (struct ClTemp){.bytes = 0};
  }
  if (cx->temps[at].bytes < bytes) {
    cx->temps[at].slot = cl_stack_slot(cx->fb, bytes < 8 ? 8 : bytes, 3);
    cx->temps[at].bytes = bytes;
  }
  return cl_stack_addr(cx->fb, cx->temps[at].slot, 0);
}

static cl_val plus(ClCx *cx, cl_val base, uint32_t offset) {
  return offset == 0 ? base : cl_iadd(cx->fb, base, clx_const(cx, offset));
}

/* The runs of leaves [first, first+count) of a cell that lie back to back: calls `copy(first, bytes)`-shaped work by
 * returning, for the run starting at `at`, the leaf after its last. */
static uint32_t run_end(const uint32_t *offsets, MsSpan leaves, uint32_t at, uint32_t end) {
  uint32_t next = at + 1;
  while (next < end && offsets[next] == offsets[next - 1] + mir_leaf_size((MirLeaf)leaves.ptr[next - 1])) {
    next++;
  }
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
    const uint32_t next = run_end(offsets, leaves, at, (uint32_t)leaves.len);
    const cl_val in_cell = plus(cx, cell, offsets[at]);
    const cl_val in_memory = plus(cx, base, offsets[at]);
    const uint32_t bytes = run_bytes(offsets, leaves, at, next);
    if (load) {
      cl_copy(cx->fb, in_cell, in_memory, bytes);
    } else {
      cl_copy(cx->fb, in_memory, in_cell, bytes);
    }
    at = next;
  }
}

/* Whether leaves [from, from+count) of `src` lie in memory exactly as leaves [to, to+count) of `dst` do. */
static bool alike(ClCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from, uint32_t count) {
  if (!clx_is_wide(cx, dst) || !clx_is_wide(cx, src)) {
    return false;
  }
  const MsSpan dl = clx_value_leaves(cx, dst);
  const MsSpan sl = clx_value_leaves(cx, src);
  const uint32_t *doff = cx->cells[dst].offsets;
  const uint32_t *soff = cx->cells[src].offsets;
  for (uint32_t index = 0; index < count; index++) {
    if (dl.ptr[to + index] != sl.ptr[from + index] ||
        doff[to + index] - doff[to] != soff[from + index] - soff[from]) {
      return false;
    }
  }
  return true;
}

void clx_copy_run(ClCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from, uint32_t count) {
  if (count == 0) {
    return;
  }
  if (!alike(cx, dst, to, src, from, count)) {
    for (uint32_t index = 0; index < count; index++) {
      clx_copy_leaf(cx, dst, to + index, src, from + index);
    }
    return;
  }
  const MsSpan leaves = clx_value_leaves(cx, dst);
  const uint32_t *doff = cx->cells[dst].offsets;
  const uint32_t *soff = cx->cells[src].offsets;
  const cl_val dcell = clx_cell(cx, dst);
  const cl_val scell = clx_cell(cx, src);
  for (uint32_t at = to; at < to + count;) {
    const uint32_t next = run_end(doff, leaves, at, to + count);
    cl_copy(cx->fb, plus(cx, dcell, doff[at]), plus(cx, scell, soff[from + (at - to)]), run_bytes(doff, leaves, at, next));
    at = next;
  }
}

void clx_zero_run(ClCx *cx, MirValue dst, uint32_t from, uint32_t count) {
  const MsSpan leaves = clx_value_leaves(cx, dst);
  if (!clx_is_wide(cx, dst)) {
    for (uint32_t index = 0; index < count; index++) {
      clx_zero_leaf(cx, dst, from + index, (MirLeaf)leaves.ptr[from + index]);
    }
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

/* Owns lowering one function: its blocks and their parameters, the instructions, source places and terminators. */



/* ---- values and edges ---- */

/* The leaves of a block's parameters, as Cranelift block parameters. */
static void add_block_params(ClCx *cx, uint32_t block) {
  const MirBlockData *data = &cx->func->blocks.ptr[block];
  for (uint32_t index = 0; index < data->params.len; index++) {
    const MirValue param = data->params.ptr[index].value;
    if (clx_is_wide(cx, param)) { /* the address of the argument's cell, copied in when the block starts */
      cx->cells[param].incoming = cl_block_param_add(cx->fb, cx->blocks[block], CL_I64);
      cx->cells[param].has_incoming = true;
      continue;
    }
    MsSpan leaves = clx_value_leaves(cx, param);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      clx_set(cx, param, leaf, cl_block_param_add(cx->fb, cx->blocks[block], clx_reg_type(leaves.ptr[leaf])));
    }
  }
}

/* The Cranelift values an argument of an edge is passed as: its leaves, or for a value in a cell the address of the
 * cell. An argument that is a parameter of the target itself is copied first: the target copies its parameters in one
 * after another, and an earlier one would overwrite the cell a later one is read from. */
static uint32_t arg_words(ClCx *cx, MirValue arg) {
  return clx_is_wide(cx, arg) ? 1 : (uint32_t)clx_value_leaves(cx, arg).len;
}

static bool is_param_of(const ClCx *cx, uint32_t block, MirValue value) {
  const MirBlockData *data = &cx->func->blocks.ptr[block];
  for (uint32_t index = 0; index < data->params.len; index++) {
    if (data->params.ptr[index].value == value) {
      return true;
    }
  }
  return false;
}

/* Every word of every argument of an edge, in order. Returns a count; `*out` is the array (free with ms_free). */
static uint32_t edge_values(ClCx *cx, const MirTarget *target, cl_val **out) {
  uint32_t count = 0;
  for (uint32_t arg = 0; arg < target->nargs; arg++) {
    count += arg_words(cx, target->args[arg]);
  }
  cl_val *values = ms_alloc((count + 1) * sizeof(cl_val));
  uint32_t at = 0;
  for (uint32_t arg = 0; arg < target->nargs; arg++) {
    const MirValue value = target->args[arg];
    if (clx_is_wide(cx, value)) {
      cl_val address = clx_cell(cx, value);
      if (is_param_of(cx, target->block, value)) {
        const cl_val copy = clx_edge_temp(cx, cx->cells[value].bytes);
        cl_copy(cx->fb, copy, address, cx->cells[value].bytes);
        address = copy;
      }
      values[at++] = address;
      continue;
    }
    const uint32_t leaves = (uint32_t)clx_value_leaves(cx, value).len;
    for (uint32_t leaf = 0; leaf < leaves; leaf++) {
      values[at++] = clx_get(cx, value, leaf);
    }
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

/* ---- terminators ---- */

static bool lower_return(ClCx *cx, MirValue value) {
  const uint32_t leaves = value == MIR_NONE ? 0 : (uint32_t)clx_value_leaves(cx, value).len;
  if (leaves == 0) {
    cl_ret0(cx->fb);
    return true;
  }
  if (leaves == 1) {
    cl_ret1(cx->fb, clx_get(cx, value, 0));
    return true;
  }
  clx_leaves_at(cx, value, cx->result_area, false);
  cl_ret0(cx->fb);
  return true;
}

/* A switch edge takes no arguments in Cranelift: one that carries some goes through a block of its own. */
static cl_block switch_edge(ClCx *cx, const MirTarget *target) {
  uint32_t leaves = 0;
  for (uint32_t arg = 0; arg < target->nargs; arg++) {
    leaves += arg_words(cx, target->args[arg]);
  }
  if (leaves == 0) {
    return cx->blocks[target->block];
  }
  const cl_block trampoline = cl_block_new(cx->fb);
  cl_enter(cx->fb, trampoline);
  jump_to(cx, target);
  return trampoline;
}

static void lower_switch(ClCx *cx, const MirTerm *term) {
  uint64_t *keys = ms_alloc((term->ncases + 1) * sizeof(uint64_t));
  cl_block *targets = ms_alloc((term->ncases + 1) * sizeof(cl_block));
  for (uint32_t index = 0; index < term->ncases; index++) {
    keys[index] = (uint64_t)term->cases[index].value;
    targets[index] = switch_edge(cx, &term->cases[index].target);
  }
  const cl_block fallback = switch_edge(cx, &term->b);
  cl_enter(cx->fb, cx->cur); /* the trampolines were made in blocks of their own: resume where the block stands */
  cl_switch(cx->fb, clx_get(cx, term->value, 0), fallback, keys, targets, term->ncases);
  ms_free(keys);
  ms_free(targets);
}

static bool lower_fault_term(ClCx *cx, const MirTerm *term) {
  if (term->fault == MF_POSTED) {
    cl_call(cx->fb, clx_post_func(cx->mod, CLX_POST_FAULT_POSTED), NULL, 0, NULL);
  }
  cl_trap(cx->fb, 2);
  return true;
}

static bool lower_terminator(ClCx *cx, const MirTerm *term) {
  cl_fn *f = cx->fb;
  cx->temps_used = 0;
  switch ((MirTermKind)term->kind) {
  case MT_BR:
    jump_to(cx, &term->a);
    return true;
  case MT_CONDBR: {
    cl_val *then_values = NULL;
    cl_val *else_values = NULL;
    const uint32_t then_count = edge_values(cx, &term->a, &then_values);
    const uint32_t else_count = edge_values(cx, &term->b, &else_values);
    cl_brif(f, clx_get(cx, term->value, 0), cx->blocks[term->a.block], then_values, then_count,
               cx->blocks[term->b.block], else_values, else_count);
    ms_free(then_values);
    ms_free(else_values);
    return true;
  }
  case MT_SWITCH:
    lower_switch(cx, term);
    return true;
  case MT_RET:
    return lower_return(cx, term->value);
  case MT_UNREACHABLE:
    cl_trap(f, 2);
    return true;
  case MT_FAULT:
    return lower_fault_term(cx, term);
  default:
    cx->why = "terminator";
    return false;
  }
}

/* ---- source places ---- */

/* The line of the first instruction of the function that has one of its own (not an inlined callee's), or the
 * function's own line when none does. */
static uint32_t body_line(const ClCx *cx) {
  for (uint32_t block = 0; block < cx->func->blocks.len; block++) {
    const MirBlockData *data = &cx->func->blocks.ptr[block];
    for (uint32_t index = 0; index < data->insts.len; index++) {
      const MirLoc at = data->insts.ptr[index].loc;
      if (!mir_loc_none(at) && at.line != 0 && at.scope == 0) {
        return at.line;
      }
    }
  }
  return cx->func->loc.line;
}

/* The place the following instructions carry: the source line, the module file, and the module-wide scope number
 * (1 to the number of inlined-callee scopes the functions list, then one per function body). */
static void set_place(ClCx *cx, MirLoc loc, uint32_t body) {
  const bool known = !mir_loc_none(loc) && loc.line != 0;
  const uint32_t line = known ? loc.line : body;
  const uint32_t scope = known && loc.scope != 0 ? cx->scope_base + loc.scope : cx->body_scope;
  uint32_t file = known && loc.file != MIR_NONE ? loc.file : cx->func->loc.file;
  if (file < cx->module->files.len) {
    file = cx->mod->cgu->file_map[file];
  }
  cl_srcloc(cx->fb, file, line, scope);
}

/* ---- instructions ---- */

static bool lower_instruction(ClCx *cx, const MirInst *inst) {
  bool handled = false;
  bool ok = clx_scalar_op(cx, inst, &handled);
  if (!handled) {
    ok = clx_checked_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = clx_record_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = clx_data_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = clx_option_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = clx_list_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = clx_closure_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = clx_iface_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = clx_string_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = clx_memory_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = clx_call_op(cx, inst, &handled);
  }
  if (!handled) {
    cx->why = mir_op_info[inst->op].name;
    return false;
  }
  if (!ok) {
    return false;
  }
  int64_t lo = 0;
  int64_t hi = 0;
  if (!mir_sized_result_range(cx->module, cx->func, inst, &lo, &hi)) {
    return true;
  }
  /* A checked operation on a sized integer also faults when its result leaves the type's range. */
  cl_fn *f = cx->fb;
  cl_val result = clx_get(cx, inst->res, 0);
  cl_val outside = cl_bor(f, cl_icmp(f, CL_SLT, result, clx_const(cx, lo)),
                                cl_icmp(f, CL_SGT, result, clx_const(cx, hi)));
  clx_fault_if(cx, outside, CLX_POST_INT_RANGE, NULL, 0);
  return true;
}

static bool lower_block(ClCx *cx, uint32_t block, uint32_t body) {
  const MirBlockData *data = &cx->func->blocks.ptr[block];
  cx->cur = cx->blocks[block];
  cl_enter(cx->fb, cx->cur);
  if (cx->cells != NULL) {
    clx_cells_release_all(cx);
  }
  for (uint32_t param = 0; param < data->params.len && block != 0; param++) {
    const MirValue value = data->params.ptr[param].value;
    if (clx_is_wide(cx, value)) {
      cl_copy(cx->fb, clx_cell(cx, value), cx->cells[value].incoming, cx->cells[value].bytes);
    }
  }
  for (uint32_t index = 0; index < data->insts.len; index++) {
    const MirInst *inst = &data->insts.ptr[index];
    cx->cur_block = block;
    cx->cur_index = index;
    if (cx->places) {
      set_place(cx, inst->loc, body);
    }
    if (cx->cells != NULL && inst->res != MIR_NONE && cx->cells[inst->res].local) {
      clx_cell_define(cx, inst->res);
    }
    if (!lower_instruction(cx, inst)) {
      return false;
    }
    if (cx->cells != NULL) {
      clx_cells_release(cx, inst, index);
    }
  }
  cx->cur_block = block;
  cx->cur_index = (uint32_t)data->insts.len;
  if (cx->places) {
    set_place(cx, data->term_loc, body);
  }
  return lower_terminator(cx, &data->term);
}

/* ---- the function ---- */

/* The blocks reachable from the entry, each before every block it dominates (reverse post-order), so a value is made
 * before the blocks that read it are lowered. */
static uint32_t order_blocks(ClCx *cx, uint32_t *order) {
  const MirFunc *func = cx->func;
  const uint32_t count = (uint32_t)func->blocks.len;
  uint8_t *state = ms_alloc_zeroed(count + 1);
  uint32_t *stack = ms_alloc((count + 1) * sizeof(uint32_t));
  uint32_t *next = ms_alloc_zeroed((count + 1) * sizeof(uint32_t));
  uint32_t depth = 0;
  uint32_t out = 0;
  stack[depth++] = 0;
  state[0] = 1;
  while (depth > 0) {
    const uint32_t block = stack[depth - 1];
    const MirTerm *term = &func->blocks.ptr[block].term;
    if (next[block] < mir_term_ntargets(term)) {
      const MirTarget *target = mir_term_target_const(term, next[block]++);
      if (state[target->block] == 0) {
        state[target->block] = 1;
        stack[depth++] = target->block;
      }
      continue;
    }
    order[out++] = block; /* post-order */
    depth--;
  }
  for (uint32_t low = 0, high = out; low + 1 < high; low++, high--) { /* reverse */
    const uint32_t swap = order[low];
    order[low] = order[high - 1];
    order[high - 1] = swap;
  }
  ms_free(state);
  ms_free(stack);
  ms_free(next);
  return out;
}

/* Whether the function's boundary is one the lowering handles: layouts that did not fail, and an entry block that
 * nothing branches to (it cannot hold block parameters). */
static bool types_ok(ClCx *cx) {
  const MirFunc *func = cx->func;
  for (uint32_t value = 0; value < func->values.len; value++) {
    (void)clx_leaves(cx, func->values.ptr[value]);
  }
  if (cx->layouts->failed) {
    cx->why = "type layout";
    return false;
  }
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    const MirTerm *term = &func->blocks.ptr[block].term;
    for (uint32_t edge = 0; edge < mir_term_ntargets(term); edge++) {
      if (mir_term_target_const(term, edge)->block == 0) {
        cx->why = "entry block is a branch target";
        return false;
      }
    }
  }
  return true;
}

/* The entry block: its parameters are the function's, after the hidden result pointer when there is one; an
 * argument that arrived as an address has its leaves loaded from it. */
static void enter_function(ClCx *cx) {
  const MirFunc *func = cx->func;
  const cl_block entry = cl_entry(cx->fb);
  cx->blocks[0] = entry;
  uint32_t at = 0;
  MsSpan result = clx_leaves(cx, func->ret);
  if (result.len > 1) {
    cx->has_result_area = true;
    cx->result_area = cl_block_param(cx->fb, entry, at++);
  }
  for (uint32_t param = 0; param < func->nparams; param++) {
    const MirValue value = func->blocks.ptr[0].params.ptr[param].value;
    if (clx_is_indirect(cx, func->params[param].ty)) {
      const cl_val address = cl_block_param(cx->fb, entry, at++);
      if (clx_is_wide(cx, value)) {
        clx_cell_is(cx, value, address); /* the caller's copy is the cell */
      } else {
        clx_leaves_at(cx, value, address, true);
      }
      continue;
    }
    const uint32_t leaves = (uint32_t)clx_value_leaves(cx, value).len;
    for (uint32_t leaf = 0; leaf < leaves; leaf++) {
      clx_set(cx, value, leaf, cl_block_param(cx->fb, entry, at++));
    }
  }
}

/* Names each by-value scalar parameter that has a source name for the debugger, as emit_debug_params does. */
static void name_params(ClCx *cx) {
  const MirFunc *func = cx->func;
  for (size_t at = 0; at < func->names.len; at++) {
    const MirNamedValue *named = &func->names.ptr[at];
    uint32_t arg = 0;
    for (uint32_t param = 0; param < func->nparams && arg == 0; param++) {
      arg = func->blocks.ptr[0].params.ptr[param].value == named->value ? param + 1 : 0;
    }
    const MirTy ty = arg == 0 ? MIR_NONE : func->params[arg - 1].ty;
    if (arg == 0 || !named->param || named->scope != 0 || clx_is_indirect(cx, ty) || clx_leaves(cx, ty).len != 1) {
      continue;
    }
    const char *type_name = NULL;
    uint32_t bits = 0;
    uint32_t encoding = 0;
    if (!mir_debug_scalar(cx->module, ty, &type_name, &bits, &encoding)) {
      continue;
    }
    const MsSpan name = ms_names_span(&cx->module->names, named->name);
    char *text = ms_alloc(name.len + 1);
    memcpy(text, name.ptr, name.len);
    text[name.len] = 0;
    cl_var(cx->fb, clx_get(cx, named->value, 0), text, type_name, bits / 8, encoding, 1);
    ms_free(text);
  }
}

bool clx_lower_function(ClCx *cx) {
  const MirFunc *func = cx->func;
  if (!types_ok(cx)) {
    return false;
  }
  const uint32_t nvalues = (uint32_t)func->values.len;
  uint32_t *first = ms_alloc((nvalues + 1) * sizeof(uint32_t));
  uint32_t total = 0;
  for (uint32_t value = 0; value < nvalues; value++) {
    first[value] = total;
    total += (uint32_t)clx_value_leaves(cx, value).len;
  }
  cx->first = first;
  clx_plan_cells(cx);
  cx->regs = ms_alloc_zeroed((total + 1) * sizeof(cl_val));
  const uint32_t nblocks = (uint32_t)func->blocks.len;
  cx->blocks = ms_alloc_zeroed((nblocks + 1) * sizeof(cl_block));
  uint32_t *order = ms_alloc((nblocks + 1) * sizeof(uint32_t));
  const uint32_t reachable = order_blocks(cx, order);
  cx->has_result_area = false;
  clx_frame_areas(cx);
  cl_fn_begin(cx->fb, cx->mod->funcs[cx->index]);
  enter_function(cx);
  if (cx->places) {
    name_params(cx);
  }
  for (uint32_t at = 1; at < reachable; at++) {
    cx->blocks[order[at]] = cl_block_new(cx->fb);
    add_block_params(cx, order[at]);
    if (func->blocks.ptr[order[at]].cold) {
      cl_cold(cx->fb, cx->blocks[order[at]]);
    }
  }
  MsArena scratch = {0};
  cx->borrowed = mir_framed_iface_borrows(&scratch, cx->module, cx->func);
  const uint32_t body = body_line(cx);
  bool ok = true;
  for (uint32_t at = 0; ok && at < reachable; at++) {
    ok = lower_block(cx, order[at], body);
  }
  if (ok) {
    cl_seal_all(cx->fb);
    if (cl_fn_end(cx->fb) != 0) {
      cx->why = "Cranelift refused the function";
      ok = false;
    }
  }
  ms_arena_free(&scratch);
  cx->borrowed = NULL;
  ms_free(order);
  clx_free_cells(cx);
  ms_free(cx->blocks);
  ms_free(cx->regs);
  ms_free(first);
  cx->blocks = NULL;
  cx->regs = NULL;
  cx->first = NULL;
  return ok;
}
