/* Owns the values that live in stack cells: which they are, where their leaves lie, and the bulk copies and fills
 * that replace a load and a store per leaf (see ClCell in cl_cx.h). */
#include "compiler/emit_cl/cl_cx.h"

#include "base/alloc.h"
#include "base/fatal.h"

bool clx_is_wide(const ClCx *cx, MirValue value) {
  return cx->cells != NULL && cx->cells[value].wide;
}

void clx_plan_cells(ClCx *cx) {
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
}

void clx_free_cells(ClCx *cx) {
  if (cx->cells != NULL) {
    for (uint32_t value = 0; value < cx->func->values.len; value++) {
      ms_free(cx->cells[value].offsets);
    }
    ms_free(cx->cells);
    cx->cells = NULL;
  }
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

void clx_cell_is(ClCx *cx, MirValue value, cl_val addr) {
  ClCell *cell = &cx->cells[value];
  cell->addr = addr;
  cell->is_slot = false;
  cell->made = true;
}

cl_val clx_edge_temp(ClCx *cx, uint32_t bytes) {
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
