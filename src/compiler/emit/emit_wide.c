/* Owns wide values held in stack cells, closures/indirect calls, interfaces, and string/bytes data ops. */
#include "compiler/emit/emit_cx.h"

#include "abi/layout.h"
#include "base/alloc.h"
#include "base/fatal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_pass.h"
#include <stdio.h>

struct EmitWide {
  bool *held, *incoming, *stored;
  uint32_t *leaf_base, *touched, *base;
  uint64_t *needed;
  uint32_t ntouched, seq, capacity, moved_first, moved_count, ret_cell;
  MirValue defining, moved;
  bool loading;
  const uint32_t *uses;
};

/* ---- wide cell plan and movement ---- */

const bool *emit_wide_plan(EmitCx *cx, MsArena *arena) {
  const MirFunc *func = cx->func;
  cx->wide = NULL;
  if (cx->wide_leaves == 0) return NULL;
  const size_t count = func->values.len + 1;
  bool *wide = MS_ARENA_NEW_ARRAY_UNINIT(arena, bool, count), any = false;
  for (size_t v = 0; v < count; v++) {
    wide[v] = v < func->values.len && emit_leaves(cx, func->values.ptr[v]).len > cx->wide_leaves;
    any = any || wide[v];
  }
  /* A value a runtime call in a later block borrows by address (a loop that searches the same text) is written to its
   * cell once, where it is made, and the call is given the cell: rebuilt before the call, it is stored every time. */
  MirBlock *made_in = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, count);
  for (size_t v = 0; v < count; v++) made_in[v] = MIR_NONE;
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t i = 0; i < data->insts.len; i++) {
      const MirInst *made = &data->insts.ptr[i];
      if (made->res != MIR_NONE && mir_call_ext(made)) made_in[made->res] = b; /* a runtime call writes its result through a pointer: it can write the cell */
    }
  }
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t i = 0; i < data->insts.len; i++) {
      const MirInst *inst = &data->insts.ptr[i];
      if (!mir_call_ext(inst)) continue;
      const MirExtern *def = &cx->module->externs.ptr[inst->imm.a];
      for (uint32_t arg = 0; arg < inst->nargs && arg < def->nparams; arg++) {
        const MirValue v = inst->args[arg];
        if (wide[v] || func->values.ptr[v] == MIR_STR || made_in[v] == MIR_NONE || made_in[v] == b || def->c_abi || def->params[arg].mode != MM_BORROW) continue;
        if (def->params[arg].ty == MIR_PTR || emit_rt_direct(cx, def->params[arg].ty) || emit_leaves(cx, func->values.ptr[v]).len < 2) continue;
        any = wide[v] = true;
      }
    }
  }
  if (!any) return NULL;
  EmitWide *plan = MS_ARENA_NEW(arena, EmitWide);
  plan->held = MS_ARENA_NEW_ARRAY(arena, bool, count);
  plan->incoming = MS_ARENA_NEW_ARRAY(arena, bool, count);
  plan->stored = MS_ARENA_NEW_ARRAY(arena, bool, count);
  plan->leaf_base = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, count);
  plan->base = MS_ARENA_NEW_ARRAY(arena, uint32_t, count);
  bool *cells = MS_ARENA_NEW_ARRAY(arena, bool, count);
  plan->moved = MIR_NONE;
  plan->ret_cell = UINT32_MAX;
  plan->uses = mir_use_counts(arena, func);
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t p = 0; p < data->params.len; p++) {
      const MirValue v = data->params.ptr[p].value;
      /* A parameter is held where its caller keeps it, and only a value above EMIT_DIRECT_BYTES travels by address:
       * a smaller one with many leaves (nine Bool fields) arrives as registers and stays one. */
      if (b == 0 && wide[v] && !emit_is_indirect(cx, emit_value_type(cx, v))) wide[v] = false;
      if (wide[v]) { plan->held[v] = true; plan->incoming[v] = b == 0; cells[v] = b != 0; }
    }
  }
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t i = 0; i < data->insts.len; i++) {
      const MirInst *inst = &data->insts.ptr[i];
      for (uint32_t arg = 0; arg < inst->nargs; arg++) {
        const MirValue v = inst->args[arg];
        if (wide[v] && !plan->held[v]) plan->held[v] = cells[v] = true;
      }
    }
    const MirTerm *term = &data->term;
    if ((term->kind == MT_RET || term->kind == MT_CONDBR || term->kind == MT_SWITCH) &&
        term->value != MIR_NONE && wide[term->value] && !plan->held[term->value]) {
      plan->held[term->value] = cells[term->value] = true;
    }
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirTarget *edge = mir_term_target_const(term, t);
      for (uint32_t arg = 0; arg < edge->nargs; arg++) {
        const MirValue v = edge->args[arg];
        if (wide[v] && !plan->held[v]) plan->held[v] = cells[v] = true;
      }
    }
  }
  uint32_t bits = 0;
  for (size_t v = 0; v < func->values.len; v++) {
    plan->leaf_base[v] = bits;
    if (plan->held[v]) bits += (uint32_t)emit_leaves(cx, func->values.ptr[v]).len;
  }
  plan->needed = MS_ARENA_NEW_ARRAY(arena, uint64_t, bits / 64 + 1);
  plan->capacity = (uint32_t)count;
  plan->touched = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, plan->capacity);
  cx->wide = plan;
  return cells;
}

void emit_wide_end(EmitCx *cx) { cx->wide = NULL; }
bool emit_wide_held(const EmitCx *cx, MirValue v) { return cx->wide != NULL && cx->wide->held[v]; }
bool emit_wide_is_ret_cell(const EmitCx *cx, uint32_t cell) { return cx->wide != NULL && cx->wide->ret_cell == cell; }

bool emit_wide_name(EmitWide *plan, MsStrBuild *out, MirValue value, uint32_t leaf) {
  if (plan == NULL || !plan->held[value] || plan->defining == value) return false;
  if (!plan->loading) {
    const uint32_t bit = plan->leaf_base[value] + leaf;
    if ((plan->needed[bit / 64] >> (bit % 64) & 1) == 0) {
      plan->needed[bit / 64] |= (uint64_t)1 << (bit % 64);
      bool seen = false;
      for (uint32_t i = 0; i < plan->ntouched && !seen; i++) seen = plan->touched[i] == value;
      if (!seen && plan->ntouched < plan->capacity) plan->touched[plan->ntouched++] = value;
    }
  }
  ms_strbuild_printf(out, "%%u%u_%u_%u", value, leaf, plan->seq);
  return true;
}

void emit_wide_start(EmitCx *cx, MirValue defining) {
  if (cx->wide != NULL) { cx->wide->seq++; cx->wide->defining = defining; cx->wide->ntouched = 0; }
}

static void cell_name(const EmitCx *cx, MirValue v, char *out, size_t cap) {
  if (cx->wide->incoming[v]) emit_register_name(out, cap, "in", v);
  else if (cx->wide->base[v] != 0) emit_register_name(out, cap, "cellv", v);
  else emit_register_name(out, cap, "cell", cx->pool[v]);
}

static bool same_place(const EmitCx *cx, MirValue a, MirValue b) {
  return cx->pool[a] == cx->pool[b] && cx->wide->base[a] == cx->wide->base[b];
}

void emit_wide_store(EmitCx *cx, MirValue value) {
  EmitWide *plan = cx->wide;
  if (plan == NULL || value == MIR_NONE || !plan->held[value] || plan->incoming[value] || plan->stored[value]) return;
  char cell[24];
  cell_name(cx, value, cell, sizeof cell);
  if (plan->moved != value) { emit_leaves_at(cx, value, cell, false); return; }
  MsSpan leaves = emit_value_leaves(cx, value);
  uint32_t *offsets = emit_leaf_offsets(cx, value);
  for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
    if (leaf < plan->moved_first || leaf >= plan->moved_first + plan->moved_count) {
      emit_store_leaf(cx, leaves.ptr[leaf], value, leaf, emit_address(cx, cell, offsets[leaf]));
    }
  }
  ms_free(offsets);
  plan->moved = MIR_NONE;
}

static inline bool can_write_held(const EmitCx *cx, MirValue v) {
  return cx->wide != NULL && v != MIR_NONE && cx->wide->held[v] && !cx->wide->incoming[v] && !cx->wide->stored[v];
}

bool emit_wide_zero(EmitCx *cx, MirValue value) {
  if (!can_write_held(cx, value)) return false;
  char cell[24];
  cell_name(cx, value, cell, sizeof cell);
  ms_strbuild_printf(cx->out, "  call void @llvm.memset.p0.i64(ptr %s, i8 0, i64 %u, i1 false)\n", cell,
                     mir_type_mem(cx->layouts, emit_value_type(cx, value)).size);
  cx->wide->stored[value] = true;
  return true;
}

bool emit_wide_alt_inline(EmitCx *cx, const MirInst *inst, const MirAltFields *fields) {
  const MirValue value = inst->res;
  if (!can_write_held(cx, value)) return false;
  const uint32_t case_index = inst->imm.b;
  const MsSpan leaves = emit_value_leaves(cx, value);
  uint32_t run_first = 0, run_end = 0, run_operand = 0, run_source = 0;
  emit_alt_payload_run(cx, inst, &run_first, &run_end, &run_operand, &run_source);
  if (run_end - run_first < 2 ||
      !emit_wide_move_leaves(cx, value, run_first, inst->args[run_operand], run_source, run_end - run_first)) {
    run_first = run_end = 0;
  }
  char cell[24];
  cell_name(cx, value, cell, sizeof cell);
  uint32_t *offsets = emit_leaf_offsets(cx, value);
  ms_strbuild_printf(cx->out, leaves.ptr[0] == MIR_LEAF_I8 ? "  store i8 %u, ptr %s\n" : "  store i64 %u, ptr %s\n", case_index, cell);
  for (uint32_t leaf = 1; leaf < leaves.len; leaf++) {
    uint32_t operand = 0, source = 0;
    if (leaf >= run_first && leaf < run_end) continue;
    if (mir_alt_slot_source(fields, case_index, leaf, &operand, &source)) {
      emit_store_leaf(cx, leaves.ptr[leaf], inst->args[operand], source, emit_address(cx, cell, offsets[leaf]));
    }
  }
  ms_free(offsets);
  cx->wide->stored[value] = true;
  cx->wide->moved = MIR_NONE;
  return true;
}

bool emit_wide_fill(EmitCx *cx, MirValue value, const char *from, const uint32_t *at) {
  if (!can_write_held(cx, value)) return false;
  MsSpan leaves = emit_value_leaves(cx, value);
  if (leaves.len < 4) return false;
  uint32_t *layout = ms_alloc_zeroed(((size_t)leaves.len + 1) * sizeof *layout);
  const uint32_t size = mir_type_layout(cx->layouts, emit_value_type(cx, value), layout).size;
  bool same = true;
  for (uint32_t leaf = 0; at != NULL && leaf < leaves.len && same; leaf++) same = at[leaf] - at[0] == layout[leaf];
  ms_free(layout);
  if (!same) return false;
  char cell[24];
  cell_name(cx, value, cell, sizeof cell);
  ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n", cell,
                     emit_address(cx, from, at == NULL ? 0 : at[0]).text, size);
  cx->wide->stored[value] = true;
  return true;
}

bool emit_wide_move_leaves(EmitCx *cx, MirValue dst, uint32_t to, MirValue src, uint32_t from, uint32_t count) {
  EmitWide *plan = cx->wide;
  if (count < 2 || !can_write_held(cx, dst) || !plan->held[src] || plan->moved != MIR_NONE) return false;
  MsSpan dleaves = emit_value_leaves(cx, dst), sleaves = emit_value_leaves(cx, src);
  if (to + count > dleaves.len || from + count > sleaves.len) return false;
  uint32_t *doff = emit_leaf_offsets(cx, dst), *soff = emit_leaf_offsets(cx, src);
  doff[dleaves.len] = mir_type_mem(cx->layouts, emit_value_type(cx, dst)).size;
  soff[sleaves.len] = mir_type_mem(cx->layouts, emit_value_type(cx, src)).size;
  bool same = true;
  for (uint32_t i = 0; i < count && same; i++) {
    same = dleaves.ptr[to + i] == sleaves.ptr[from + i] && doff[to + i] - doff[to] == soff[from + i] - soff[from];
  }
  const uint32_t size = doff[to + count] - doff[to];
  same = same && size == soff[from + count] - soff[from];
  if (same) {
    char dcell[24], scell[24];
    cell_name(cx, dst, dcell, sizeof dcell);
    cell_name(cx, src, scell, sizeof scell);
    const bool shared = !plan->incoming[src] && cx->pool[src] == cx->pool[dst];
    if (from == 0 && count == sleaves.len && cx->is_opt_none != NULL && cx->is_opt_none[src]) {
      ms_strbuild_printf(cx->out, "  store i8 0, ptr %s\n", emit_address(cx, dcell, doff[to]).text);
    } else if (!(shared && plan->base[dst] + doff[to] == plan->base[src] + soff[from])) {
      const EmitAddr target = emit_address(cx, dcell, doff[to]);
      const EmitAddr source = emit_address(cx, scell, soff[from]);
      ms_strbuild_printf(cx->out, "  call void @llvm.%s.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n",
                         shared ? "memmove" : "memcpy", target.text, source.text, size);
    }
    plan->moved = dst;
    plan->moved_first = to;
    plan->moved_count = count;
  }
  ms_free(doff);
  ms_free(soff);
  return same;
}

void emit_wide_loads(EmitCx *cx) {
  EmitWide *plan = cx->wide;
  if (plan == NULL) return;
  plan->loading = true;
  for (uint32_t index = 0; index < plan->ntouched; index++) {
    const MirValue value = plan->touched[index];
    MsSpan leaves = emit_value_leaves(cx, value);
    uint32_t *offsets = emit_leaf_offsets(cx, value);
    char cell[24];
    cell_name(cx, value, cell, sizeof cell);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      const uint32_t bit = plan->leaf_base[value] + leaf;
      if ((plan->needed[bit / 64] >> (bit % 64) & 1) == 0) continue;
      plan->needed[bit / 64] &= ~((uint64_t)1 << (bit % 64));
      emit_load_leaf(cx, leaves.ptr[leaf], value, leaf, emit_address(cx, cell, offsets[leaf]));
    }
    ms_free(offsets);
  }
  plan->loading = false;
  plan->ntouched = 0;
}

void emit_wide_alias(EmitCx *cx) {
  EmitWide *plan = cx->wide;
  if (plan == NULL || cx->pool == NULL) return;
  const MirFunc *func = cx->func;
  bool *made = MS_ARENA_NEW_ARRAY(cx->arena, bool, func->values.len + 1);
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t i = 0; i < data->insts.len; i++) {
      const MirInst *inst = &data->insts.ptr[i];
      if (inst->op == MOP_AltNew && inst->nargs == 1 && inst->res != MIR_NONE && plan->held[inst->res] && !plan->incoming[inst->res]) {
        const MirValue mid = inst->args[0];
        uint32_t first = 0, end = 0, operand = 0, source = 0;
        emit_alt_payload_run(cx, inst, &first, &end, &operand, &source);
        const MsSpan mleaves = emit_value_leaves(cx, mid);
        if (end - first >= 2 && source == 0 && end - first == mleaves.len && made[mid] && plan->held[mid] &&
            !plan->incoming[mid] && plan->uses[mid] == 1 && plan->base[mid] == 0 && plan->base[inst->res] == 0 &&
            cx->pool[mid] != UINT32_MAX && cx->pool[mid] == cx->pool[inst->res]) {
          MsSpan rleaves = emit_value_leaves(cx, inst->res);
          uint32_t *roff = emit_leaf_offsets(cx, inst->res), *moff = emit_leaf_offsets(cx, mid);
          const uint32_t rsize = mir_type_mem(cx->layouts, emit_value_type(cx, inst->res)).size, msize = mir_type_mem(cx->layouts, emit_value_type(cx, mid)).size;
          roff[rleaves.len] = rsize;
          bool same = roff[first] != 0 && roff[first] + msize <= rsize && msize == roff[first + mleaves.len] - roff[first];
          for (uint32_t l = 0; l < mleaves.len && same; l++) same = rleaves.ptr[first + l] == mleaves.ptr[l] && roff[first + l] - roff[first] == moff[l];
          if (same) plan->base[mid] = roff[first];
          ms_free(roff);
          ms_free(moff);
        }
      }
      if (inst->res != MIR_NONE) made[inst->res] = true;
    }
  }
  uint32_t *votes = MS_ARENA_NEW_ARRAY(cx->arena, uint32_t, (size_t)cx->ncells + 1), best = 0;
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirTerm *t = &func->blocks.ptr[b].term;
    const MirValue v = t->value;
    if (t->kind == MT_RET && v != MIR_NONE && plan->held[v] && !plan->incoming[v] && plan->base[v] == 0 &&
        cx->pool[v] != UINT32_MAX && cx->cell_bytes[cx->pool[v]] == mir_slot_bytes(cx->layouts, emit_value_type(cx, v))) {
      if (++votes[cx->pool[v]] > best) { best = votes[cx->pool[v]]; plan->ret_cell = cx->pool[v]; }
    }
  }
}

void emit_wide_alias_cells(EmitCx *cx) {
  EmitWide *plan = cx->wide;
  for (uint32_t v = 0; plan != NULL && v < cx->func->values.len; v++) {
    if (plan->base[v] != 0) ms_strbuild_printf(cx->out, "  %%cellv%u = getelementptr i8, ptr %%cell%u, i64 %u\n", v, cx->pool[v], plan->base[v]);
  }
}

bool emit_wide_edge_copies(const EmitCx *cx, const MirTerm *term, uint32_t index) {
  const MirTarget *edge = mir_term_target_const(term, index);
  const MirBlockData *target = &cx->func->blocks.ptr[edge->block];
  for (uint32_t p = 0; cx->wide != NULL && p < edge->nargs; p++) {
    const MirValue v = target->params.ptr[p].value;
    if (cx->wide->held[v] && !cx->wide->incoming[v] && edge->args[p] != v) return true;
  }
  return false;
}

void emit_wide_copy_edge(EmitCx *cx, const MirTerm *term, uint32_t index) {
  const MirTarget *edge = mir_term_target_const(term, index);
  const MirBlockData *target = &cx->func->blocks.ptr[edge->block];
  bool overlap = false;
  for (uint32_t p = 0; p < edge->nargs && !overlap; p++) {
    for (uint32_t q = 0; q < target->params.len && !overlap; q++) {
      overlap = cx->wide->held[edge->args[p]] && edge->args[p] == target->params.ptr[q].value && q != p;
    }
  }
  for (uint32_t p = 0; p < edge->nargs; p++) {
    const MirValue dst = target->params.ptr[p].value, src = edge->args[p];
    if (!cx->wide->held[dst] || cx->wide->incoming[dst] || src == dst) continue;
    char to[24], from[24];
    cell_name(cx, dst, to, sizeof to);
    if (cx->is_opt_none != NULL && cx->is_opt_none[src]) {
      ms_strbuild_printf(cx->out, "  store i8 0, ptr %s\n", to);
    } else if (overlap) {
      emit_leaves_at(cx, src, to, false);
    } else {
      cell_name(cx, src, from, sizeof from);
      if (cx->wide->incoming[src] || !same_place(cx, src, dst)) {
        ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)\n",
                           to, from, mir_slot_bytes(cx->layouts, emit_value_type(cx, dst)));
      }
    }
  }
}

bool emit_wide_return(EmitCx *cx, MirValue value) {
  if (cx->wide == NULL || !cx->wide->held[value]) return false;
  if (!cx->wide->incoming[value] && cx->wide->base[value] == 0 && cx->pool[value] == cx->wide->ret_cell) return true;
  if (cx->is_opt_none != NULL && cx->is_opt_none[value]) {
    ms_strbuild_printf(cx->out, "  store i8 0, ptr %%sret\n");
    return true;
  }
  char from[24];
  cell_name(cx, value, from, sizeof from);
  ms_strbuild_printf(cx->out, "  call void @llvm.memcpy.p0.p0.i64(ptr %%sret, ptr %s, i64 %u, i1 false)\n", from,
                     mir_slot_bytes(cx->layouts, emit_value_type(cx, value)));
  return true;
}

bool emit_wide_address(const EmitCx *cx, MirValue v, char *out, size_t cap) {
  if (cx->wide == NULL || !cx->wide->held[v]) return false;
  cell_name(cx, v, out, cap);
  return true;
}

bool emit_wide_same_cell(const EmitCx *cx, MirValue a, MirValue b) {
  return cx->wide != NULL && cx->wide->held[a] && cx->wide->held[b] &&
         !cx->wide->incoming[a] && !cx->wide->incoming[b] && same_place(cx, a, b);
}

bool emit_wide_shares_cell(const EmitCx *cx, MirValue a, MirValue b) {
  return cx->wide != NULL && cx->wide->held[a] && cx->wide->held[b] &&
         !cx->wide->incoming[a] && !cx->wide->incoming[b] && cx->pool[a] == cx->pool[b];
}

bool emit_wide_result(EmitCx *cx, MirValue v, char *out, size_t cap) {
  if (cx->wide == NULL || v == MIR_NONE || !cx->wide->held[v] || cx->wide->incoming[v]) return false;
  cx->wide->stored[v] = true;
  cell_name(cx, v, out, cap);
  return true;
}

/* ---- closures, interfaces, string/bytes ---- */

static void offset_pointer(EmitCx *cx, const char *base, uint32_t offset, char *out, size_t cap) {
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%q%u = getelementptr i8, ptr %s, i64 %u\n", n, base, offset);
  emit_register_name(out, cap, "q", n);
}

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
    if (inst->op == MOP_ClosureCapAddr) {
      snprintf(at, sizeof at, "%u", offset);
      emit_define_offset(cx, inst->res, inst->args[0], at);
    } else if (layout.captures[index].leaves.len != 0) {
      emit_pointer(cx, inst->args[0], env, sizeof env);
      offset_pointer(cx, env, offset, at, sizeof at);
      emit_load_value(cx, inst->res, at);
      emit_entry_assume(cx, inst->res, cx->func->nparams + index);
    }
    return true;
  }
  case MOP_Call:
    if (!mir_call_ind(inst)) { *handled = false; return true; }
    emit_pointer(cx, inst->args[0], env, sizeof env);
    offset_pointer(cx, env, 16, at, sizeof at);
    { uint32_t n = cx->next++; ms_strbuild_printf(cx->out, "  %%k%u = load ptr, ptr %s\n", n, at); emit_register_name(callee, sizeof callee, "k", n); }
    snprintf(lead, sizeof lead, "ptr %s", env); /* a closure's function takes its environment as an address */
    emit_call_to(cx, inst, callee, lead);
    return true;
  default:
    *handled = false;
    return true;
  }
}


/* The data block of `iface` as the address its vtable's functions take, written as a typed argument. */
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
  char table[24], object[40], slot[24], callee[24], lead[48], bytes[24];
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
    /* Keep `%from<n>` distinct from `%s<v>` slot allocas. */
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
    offset_pointer(cx, table, 8 * (1 + inst->imm.b), slot, sizeof slot);
    { uint32_t code = cx->next++; ms_strbuild_printf(cx->out, "  %%k%u = load ptr, ptr %s\n", code, slot); emit_register_name(callee, sizeof callee, "k", code); }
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
  default:
    *handled = false;
    return true;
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
    if (cx->pool != NULL && cx->pool[inst->res] != UINT32_MAX) emit_register_name(base, sizeof base, "cell", cx->pool[inst->res]);
    else emit_text_name(base, sizeof base, "y", cx->cur_block, "_", cx->cur_index);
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
    if (count == 0) {
      ms_strbuild_printf(cx->out, "  %%v%u = add i64 0, 0\n  %%v%u.1 = add i64 0, 0\n  %%v%u.2 = add i64 0, 0\n",
                         inst->res, inst->res, inst->res);
      return true;
    }
    uint32_t sym = cx->data == NULL ? MIR_NONE : (is_bytes ? cx->data->blobs.ptr[id] : cx->data->list_consts.ptr[id]);
    if (sym == MIR_NONE) { cx->why = "constant data without a symbol"; return false; }
    ms_strbuild_printf(cx->out, "  %%t%u = ptrtoint ptr ", n);
    emit_symbol(cx->out, cx->data->syms.ptr[sym].name);
    if (!is_bytes && mir_ty_is_map_or_set(cx->module, mir_value_ty(cx->func, inst->res))) { /* a map: the words of its image */
      ms_strbuild_printf(cx->out, " to i64\n");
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
  default:
    *handled = false;
    return true;
  }
}
