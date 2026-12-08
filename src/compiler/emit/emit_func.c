#include "compiler/emit/emit_cx.h"

#include "compiler/mir/mir_analysis.h"
#include "base/alloc.h"
#include "base/fatal.h"
#include "compiler/mir/mir_pass.h"

static void emit_assume_range(EmitCx *cx, MirValue value, int64_t lo, int64_t hi);

/* Owns how a block ends: the edges and their phis, returns, switches and faults. */

/* `ret`: nothing, the one leaf, or the leaves written through the hidden result pointer. */
static void emit_return(EmitCx *cx, MirValue value) {
  uint32_t leaves = value == MIR_NONE ? 0 : (uint32_t)emit_value_leaves(cx, value).len;
  if (leaves == 0) {
    ms_strbuild_append_text(cx->out, "  ret void\n");
    return;
  }
  if (leaves == 1) {
    ms_strbuild_printf(cx->out, "  ret %s %%v%u\n", emit_value_register_type(cx, value), value);
    return;
  }
  if (!emit_wide_return(cx, value)) {
    emit_leaves_at(cx, value, "%sret", false);
  }
  ms_strbuild_append_text(cx->out, "  ret void\n");
}

/* The runtime function a `fault` terminator calls, and how many zero words it takes. */
typedef struct FaultCall {
  const char *name;
  uint32_t words;
  MirFault kind;
} FaultCall;

static const FaultCall fault_calls[] = {
    {"msrt_fault_posted", 0, MF_POSTED},
};

/* Whether `b` emits nothing: no parameters, only `forget`s (and undefined values only they read), and a branch without arguments to a block with no
 * parameters (so no phi names it as a predecessor). */
static bool writes_nothing(const MirFunc *f, const uint32_t *uses, uint32_t block) {
  const MirBlockData *b = &f->blocks.ptr[block];
  if (block == 0 || b->params.len != 0 || b->term.kind != MT_BR || b->term.a.nargs != 0 || b->term.a.block == block ||
      f->blocks.ptr[b->term.a.block].params.len != 0) {
    return false;
  }
  for (uint32_t k = 0; k < b->insts.len; k++) {
    const MirInst *inst = &b->insts.ptr[k];
    if (inst->op == MOP_Forget) {
      continue;
    }
    if (inst->op != MOP_Undef || inst->res == MIR_NONE) {
      return false;
    }
    /* An undefined value only the `forget`s of this block read is never written. */
    uint32_t forgets = 0;
    for (uint32_t q = k + 1; q < b->insts.len; q++) {
      forgets += b->insts.ptr[q].op == MOP_Forget && b->insts.ptr[q].args[0] == inst->res;
    }
    if (uses[inst->res] != forgets) {
      return false;
    }
  }
  return true;
}

static void emit_plan_forwards(EmitCx *cx, MsArena *arena) {
  const MirFunc *f = cx->func;
  const uint32_t *uses = mir_use_counts(arena, f);
  MirBlock *forward = MS_ARENA_NEW_ARRAY(arena, MirBlock, f->blocks.len + 1);
  for (uint32_t block = 0; block < f->blocks.len; block++) {
    forward[block] = writes_nothing(f, uses, block) ? f->blocks.ptr[block].term.a.block : MIR_NONE;
  }
  cx->forward = forward;
}

uint32_t emit_block_target(const EmitCx *cx, uint32_t block) {
  /* A chain of such blocks is followed to its end; a cycle of them would never end, so the walk is bounded. */
  for (uint32_t steps = 0; cx->forward != NULL && cx->forward[block] != MIR_NONE && steps < cx->func->blocks.len; steps++) {
    block = cx->forward[block];
  }
  return block;
}

/* Whether edge `index` goes to a block an earlier edge of `term` reaches. A phi needs one predecessor per
 * incoming value, so such an edge goes through a block of its own (`t<block>_<index>`) that branches on. */
static bool emit_edge_repeats(const MirTerm *term, uint32_t index) {
  for (uint32_t earlier = 0; earlier < index; earlier++) {
    if (mir_term_target_const(term, earlier)->block == mir_term_target_const(term, index)->block) {
      return true;
    }
  }
  return false;
}

/* Whether edge `index` goes through a block of its own (`t<block>_<index>`): it repeats a target, or it copies held
 * block parameters and must do so only when taken. */
static bool edge_split(const EmitCx *cx, const MirTerm *term, uint32_t index) {
  return emit_edge_repeats(term, index) || (term->kind != MT_BR && emit_wide_edge_copies(cx, term, index));
}

static void edge_label(const EmitCx *cx, MsStrBuild *out, const MirTerm *term, uint32_t from, uint32_t index) {
  if (edge_split(cx, term, index)) {
    ms_strbuild_printf(out, "%%t%u_%u", from, index);
  } else {
    ms_strbuild_printf(out, "%%b%u", emit_block_target(cx, mir_term_target_const(term, index)->block));
  }
}

static void emit_switch(EmitCx *cx, const MirTerm *term, uint32_t from) {
  MsStrBuild *out = cx->out;
  ms_strbuild_printf(out, "  switch i64 %%v%u, label ", term->value);
  edge_label(cx, out, term, from, term->ncases);
  ms_strbuild_append_text(out, " [");
  for (uint32_t index = 0; index < term->ncases; index++) {
    ms_strbuild_printf(out, " i64 %lld, label ", (long long)term->cases[index].value);
    edge_label(cx, out, term, from, index);
  }
  ms_strbuild_append_text(out, " ]\n");
}

static bool emit_fault_term(EmitCx *cx, const MirTerm *term) {
  MsStrBuild *out = cx->out;
  for (size_t index = 0; index < MS_COUNT_OF(fault_calls); index++) {
    if (fault_calls[index].kind != term->fault) {
      continue;
    }
    ms_strbuild_printf(out, "  call void @%s(", fault_calls[index].name);
    for (uint32_t word = 0; word < fault_calls[index].words; word++) {
      ms_strbuild_printf(out, "%si64 0", word == 0 ? "" : ", ");
    }
    ms_strbuild_append_text(out, ") nomerge\n  unreachable\n");
    return true;
  }
  cx->why = "fault with a message";
  return false;
}

static bool emit_terminator(EmitCx *cx, const MirTerm *term, uint32_t from) {
  MsStrBuild *out = cx->out;
  emit_narrow_edges(cx, term, from);
  switch ((MirTermKind)term->kind) {
  case MT_BR:
    if (emit_wide_edge_copies(cx, term, 0)) {
      emit_wide_copy_edge(cx, term, 0);
    }
    ms_strbuild_printf(out, "  br label %%b%u\n", emit_block_target(cx, term->a.block));
    return true;
  case MT_CONDBR:
    ms_strbuild_printf(out, "  br i1 %%v%u, label ", term->value);
    edge_label(cx, out, term, from, 0);
    ms_strbuild_append_text(out, ", label ");
    edge_label(cx, out, term, from, 1);
    {
      /* A branch to a block laid out of line (a grow, a cleanup) is unlikely, so LLVM places and allocates for the
       * other way. */
      const bool first_cold = cx->func->blocks.ptr[term->a.block].cold;
      const bool second_cold = cx->func->blocks.ptr[term->b.block].cold;
      if (first_cold != second_cold) {
        ms_strbuild_printf(out, ", !prof !%d", first_cold ? EMIT_PROF_FIRST_COLD : EMIT_PROF_SECOND_COLD);
      }
    }
    ms_strbuild_append_byte(out, '\n');
    return true;
  case MT_SWITCH:
    emit_switch(cx, term, from);
    return true;
  case MT_RET:
    emit_return(cx, term->value);
    return true;
  case MT_UNREACHABLE:
    ms_strbuild_append_text(out, "  unreachable\n");
    return true;
  case MT_FAULT:
    return emit_fault_term(cx, term);
  default:
    cx->why = "terminator";
    return false;
  }
}

/* The blocks that carry the repeated edges of `from`'s terminator. */
static void emit_edge_blocks(EmitCx *cx, const MirTerm *term, uint32_t from) {
  for (uint32_t index = 0; index < mir_term_ntargets(term); index++) {
    if (edge_split(cx, term, index)) {
      ms_strbuild_printf(cx->out, "t%u_%u:\n", from, index);
      if (emit_wide_edge_copies(cx, term, index)) {
        emit_wide_copy_edge(cx, term, index);
      }
      ms_strbuild_printf(cx->out, "  br label %%b%u\n", emit_block_target(cx, mir_term_target_const(term, index)->block));
    }
  }
}

/* One phi per leaf of block parameter `index` of block `block`, naming the last piece of each predecessor. */
static void phi_leaf(EmitCx *cx, uint32_t block, uint32_t index, uint32_t leaf, const uint32_t *last) {
  const MirFunc *func = cx->func;
  MsStrBuild *out = cx->out;
  MirValue param = func->blocks.ptr[block].params.ptr[index].value;
  const bool narrow = cx->narrow != NULL && cx->narrow[param];
  const char *type = narrow ? "i32" : emit_leaf_type(emit_value_leaves(cx, param).ptr[leaf]);
  ms_strbuild_append_text(out, "  ");
  emit_name(cx, out, param, leaf);
  ms_strbuild_printf(out, "%s = phi %s ", narrow ? ".n" : "", type);
  bool first = true;
  for (uint32_t at = cx->into_start[block]; at < cx->into_start[block + 1]; at++) {
    const uint32_t source = cx->into_from[at], edge = cx->into_edge[at];
    const MirTerm *term = &func->blocks.ptr[source].term;
    const MirTarget *target = mir_term_target_const(term, edge);
    ms_strbuild_printf(out, "%s[ ", first ? "" : ", ");
    if (narrow) {
      ms_strbuild_printf(out, "%%nt%u_%u_%u", source, edge, index);
    } else {
      emit_name(cx, out, target->args[index], leaf);
    }
    ms_strbuild_append_text(out, ", %");
    if (edge_split(cx, term, edge)) {
      ms_strbuild_printf(out, "t%u_%u", source, edge);
    } else {
      emit_label(out, source, last[source]);
    }
    ms_strbuild_append_text(out, " ]");
    first = false;
  }
  ms_strbuild_append_byte(out, '\n');
}

static void emit_phis(EmitCx *cx, uint32_t block, const uint32_t *last) {
  const MirBlockData *data = &cx->func->blocks.ptr[block];
  for (uint32_t index = 0; index < data->params.len; index++) {
    MirValue param = data->params.ptr[index].value;
    if (emit_wide_held(cx, param)) {
      continue; /* a cell, written on each edge */
    }
    uint32_t leaves = (uint32_t)emit_value_leaves(cx, param).len;
    for (uint32_t leaf = 0; leaf < leaves; leaf++) {
      phi_leaf(cx, block, index, leaf, last);
    }
  }
  /* After every phi: a narrowed parameter is its `i32` phi widened. */
  for (uint32_t index = 0; cx->narrow != NULL && index < data->params.len; index++) {
    MirValue param = data->params.ptr[index].value;
    if (cx->narrow[param]) {
      ms_strbuild_printf(cx->out, "  %%v%u = zext i32 %%v%u.n to i64\n", param, param);
    }
  }
}

/* Hands LLVM the interval the range pass proved for each integer parameter of `block`. */
static void emit_block_facts(EmitCx *cx, uint32_t block) {
  const MirFunc *func = cx->func;
  if (func->nfacts == 0) {
    return;
  }
  const MirBlockData *data = &func->blocks.ptr[block];
  for (uint32_t index = 0; index < data->params.len; index++) {
    const MirValue param = data->params.ptr[index].value;
    uint32_t lo = 0, hi = func->nfacts;
    while (lo < hi) {
      const uint32_t mid = (lo + hi) / 2;
      if (func->facts[mid].value < param) {
        lo = mid + 1;
      } else {
        hi = mid;
      }
    }
    if (lo < func->nfacts && func->facts[lo].value == param) {
      emit_assume_range(cx, param, func->facts[lo].lo, func->facts[lo].hi);
    }
  }
}

static void emit_index_edges(EmitCx *cx, MsArena *arena) {
  const MirFunc *func = cx->func;
  const uint32_t blocks = (uint32_t)func->blocks.len;
  uint32_t *start = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)blocks + 2);
  for (uint32_t source = 0; source < blocks; source++) {
    const MirTerm *term = &func->blocks.ptr[source].term;
    for (uint32_t edge = 0; edge < mir_term_ntargets(term); edge++) {
      start[mir_term_target_const(term, edge)->block + 1]++;
    }
  }
  for (uint32_t block = 0; block < blocks; block++) {
    start[block + 1] += start[block];
  }
  uint32_t *fill = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)blocks + 1);
  uint32_t *from = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)start[blocks] + 1);
  uint32_t *which = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)start[blocks] + 1);
  for (uint32_t source = 0; source < blocks; source++) {
    const MirTerm *term = &func->blocks.ptr[source].term;
    for (uint32_t edge = 0; edge < mir_term_ntargets(term); edge++) {
      const uint32_t target = mir_term_target_const(term, edge)->block;
      from[start[target] + fill[target]] = source;
      which[start[target] + fill[target]++] = edge;
    }
  }
  cx->into_start = start;
  cx->into_from = from;
  cx->into_edge = which;
}

/* Owns writing one function: its header, entry block, instructions. */


/* A checked operation on a sized integer also faults when its result leaves the type's range. */
/* MS_POISON_SLOTS: a volatile fill of 0xDD over each shared cell whose occupant `index` of `block` reads last. */
static void emit_poison_fills(EmitCx *cx, uint32_t block, uint32_t index) {
  if (cx->npoison == 0) {
    return;
  }
  uint32_t lo = 0, hi = cx->npoison;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    const EmitPoison *fill = &cx->poison[mid];
    if (fill->block < block || (fill->block == block && fill->index < index)) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  for (uint32_t at = lo; at < cx->npoison; at++) {
    const EmitPoison *fill = &cx->poison[at];
    if (fill->block != block || fill->index != index) {
      break;
    }
    ms_strbuild_printf(cx->out, "  call void @llvm.memset.p0.i64(ptr %%cell%u, i8 -35, i64 %u, i1 true)\n", fill->cell,
                       fill->bytes);
  }
}

static bool emit_instruction(EmitCx *cx, const MirInst *inst) {
  bool handled = false;
  bool ok = emit_scalar_op(cx, inst, &handled);
  if (!handled) {
    ok = emit_checked_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = emit_memory_inst(cx, inst, &handled);
  }
  if (!handled) {
    ok = emit_closure_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = emit_iface_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = emit_string_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = emit_list_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = emit_option_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = emit_record_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = emit_data_op(cx, inst, &handled);
  }
  if (!handled) {
    ok = emit_call_op(cx, inst, &handled);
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
  uint32_t number = cx->next++;
  ms_strbuild_printf(cx->out,
                     "  %%l%ua = icmp slt i64 %%v%u, %lld\n  %%l%ub = icmp sgt i64 %%v%u, %lld\n"
                     "  %%l%us = or i1 %%l%ua, %%l%ub\n",
                     number, inst->res, (long long)lo, number, inst->res, (long long)hi, number, number, number);
  char bad[24];
  emit_text_name(bad, sizeof bad, "l", number, "s", MIR_NONE);
  emit_fault_if(cx, bad, "msrt_post_int_range", NULL, 0);
  return true;
}

/* Whether the function's boundary is one the emitter handles: layouts that did not fail, and an entry block
 * that nothing branches to (it cannot hold phis). */
static bool types_ok(EmitCx *cx) {
  const MirFunc *func = cx->func;
  for (uint32_t value = 0; value < func->values.len; value++) {
    (void)emit_leaves(cx, func->values.ptr[value]);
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

static void emit_assume_range(EmitCx *cx, MirValue value, int64_t lo, int64_t hi) {
  uint32_t number = cx->next++;
  if (lo != INT64_MIN && hi != INT64_MAX) {
    ms_strbuild_printf(cx->out,
                       "  %%as%ua = icmp sge i64 %%v%u, %lld\n  %%as%ub = icmp sle i64 %%v%u, %lld\n"
                       "  %%as%uc = and i1 %%as%ua, %%as%ub\n  call void @llvm.assume(i1 %%as%uc)\n",
                       number, value, (long long)lo, number, value, (long long)hi, number, number, number, number);
    return;
  }
  /* One bound is unknown: assume the other alone. */
  ms_strbuild_printf(cx->out, "  %%as%ua = icmp %s i64 %%v%u, %lld\n  call void @llvm.assume(i1 %%as%ua)\n", number,
                     lo != INT64_MIN ? "sge" : "sle", value, (long long)(lo != INT64_MIN ? lo : hi), number);
}

void emit_entry_assume(EmitCx *cx, MirValue value, uint32_t slot) {
  const MirFunc *func = cx->func;
  if (func->entry == NULL || slot >= func->nentry || func->values.ptr[value] != MIR_INT) {
    return;
  }
  const int64_t lo = func->entry[2 * slot], hi = func->entry[2 * slot + 1];
  if (lo == INT64_MIN && hi == INT64_MAX) {
    return;
  }
  emit_assume_range(cx, value, lo, hi);
}

/* The start of the entry block: the frame slots, then the leaves of each parameter that arrived as an
 * address. */
static void emit_entry(EmitCx *cx) {
  emit_frame_slots(cx);
  for (uint32_t param = 0; param < cx->func->nparams; param++) {
    if (!emit_is_indirect(cx, cx->func->params[param].ty)) {
      continue;
    }
    MirValue value = cx->func->blocks.ptr[0].params.ptr[param].value;
    if (emit_wide_held(cx, value)) {
      continue; /* read from its address where used */
    }
    char from[24];
    emit_register_name(from, sizeof from, "in", value);
    emit_leaves_at(cx, value, from, true);
  }
  for (uint32_t param = 0; param < cx->func->nparams; param++) {
    if (!emit_is_indirect(cx, cx->func->params[param].ty)) {
      emit_entry_assume(cx, cx->func->blocks.ptr[0].params.ptr[param].value, param);
    }
  }
  if (cx->unwind_byte) {
    emit_unwinding_address(cx);
  }
  emit_debug_params(cx);
}

/* One block: its label, then its instructions. Each instruction is written first into a builder of its own, since the
 * loads of the held values it reads come before it. */
static bool emit_block(EmitCx *cx, uint32_t block, size_t *phi_pos, uint32_t *last) {
  const MirBlockData *data = &cx->func->blocks.ptr[block];
  MsStrBuild *module_out = cx->out;
  ms_strbuild_printf(cx->out, "b%u:\n", block);
  emit_wide_start(cx, MIR_NONE);
  if (block == 0) {
    emit_entry(cx);
  } else {
    phi_pos[block] = data->params.len > 0 ? ms_strbuild_length(cx->out) : SIZE_MAX;
    emit_block_facts(cx, block);
  }
  MsStrBuild text = ms_strbuild_new();
  MsStrBuild piece = ms_strbuild_new();
  bool ok = true;
  cx->cur_block = block;
  cx->cur_part = 0;
  for (uint32_t index = 0; ok && index <= data->insts.len; index++) {
    const bool last_one = index == data->insts.len;
    const MirInst *inst = last_one ? NULL : &data->insts.ptr[index];
    emit_wide_start(cx, last_one ? MIR_NONE : inst->res);
    ms_strbuild_clear(&piece);
    cx->out = &piece;
    cx->cur_index = index;
    if (last_one) {
      ok = emit_terminator(cx, &data->term, block);
      if (ok) {
        emit_edge_blocks(cx, &data->term, block);
      }
    } else {
      ok = emit_instruction(cx, inst);
      if (ok) {
        emit_wide_store(cx, inst->res);
        emit_poison_fills(cx, block, index);
      }
    }
    cx->out = &text;
    const size_t from = ms_strbuild_length(&text);
    if (ok) {
      emit_wide_loads(cx);
      ms_strbuild_append(&text, ms_strbuild_span(&piece));
      emit_debug_place(cx, from, last_one ? data->term_loc : inst->loc);
    }
  }
  last[block] = cx->cur_part;
  cx->out = module_out;
  if (ok) {
    ms_strbuild_append(module_out, ms_strbuild_span(&text));
  }
  ms_strbuild_free(&text);
  ms_strbuild_free(&piece);
  return ok;
}

/* Compiler-generated drop/clone glue never appears in user fault traces; allowing LLVM to inline small
 * acyclic glue eliminates struct-copy call overhead and lets SROA/GVN fold known tags and static strings. */
static bool glue_acyclic(const MirFunc *func, uint8_t color[16], uint32_t bi) {
  if (color[bi] != 0) {
    return color[bi] == 2;
  }
  color[bi] = 1;
  const MirTerm *t = &func->blocks.ptr[bi].term;
  for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
    if (!glue_acyclic(func, color, mir_term_target_const(t, s)->block)) {
      return false;
    }
  }
  color[bi] = 2;
  return true;
}

static bool glue_inlinable(const MirFunc *func, uint32_t index) {
  if (!func->glue || func->inline_hint == MINL_NEVER || func->blocks.len == 0 || func->blocks.len > 12) {
    return false;
  }
  size_t insts = 0;
  for (uint32_t bi = 0; bi < func->blocks.len; bi++) {
    const MirBlockData *b = &func->blocks.ptr[bi];
    insts += b->insts.len;
    if (insts > 64) {
      return false;
    }
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *inst = &b->insts.ptr[ii];
      if (inst->op == MOP_Call && inst->imm.tag == MI_FUNC && inst->imm.a == index) {
        return false;
      }
    }
  }
  uint8_t color[16] = {0};
  return glue_acyclic(func, color, 0);
}

/* `define <result> @name(<hidden result pointer>, <leaves of each parameter>)`; returns after `nounwind`. */
static void emit_header(EmitCx *cx, uint32_t index, uint32_t subprogram) {
  const MirFunc *func = cx->func;
  MsStrBuild *out = cx->out;
  bool exported = func->linkage == ML_EXPORT || cx->module->entry == index;
  MsSpan result = emit_leaves(cx, func->ret);
  ms_strbuild_printf(out, "define %s%s ", exported ? "" : (cx->multi ? "hidden " : "internal "),
                     result.len == 1 ? emit_leaf_type(result.ptr[0]) : "void");
  emit_function_symbol(cx, index);
  ms_strbuild_append_byte(out, '(');
  bool first = true;
  if (result.len > 1) {
    ms_strbuild_append_text(out, "ptr %sret");
    first = false;
  }
  for (uint32_t param = 0; param < func->nparams; param++) {
    MirValue value = func->blocks.ptr[0].params.ptr[param].value;
    MsSpan leaves = emit_leaves(cx, func->params[param].ty);
    if (emit_is_indirect(cx, func->params[param].ty)) {
      /* The entry block loads the leaves and nothing else touches the address: a caller's copy that is only
       * read, not kept, and one the callee owns for its whole life. */
      ms_strbuild_printf(out, "%sptr nonnull readonly nocapture align 8 dereferenceable(%u) %%in%u",
                         first ? "" : ", ", emit_slot_bytes(cx, func->params[param].ty), value);
      first = false;
      continue;
    }
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      ms_strbuild_printf(out, "%s%s ", first ? "" : ", ", emit_leaf_type(leaves.ptr[leaf]));
      emit_name(cx, out, value, leaf);
      first = false;
    }
  }
  /* Every function that calls another keeps a frame pointer: the fault walker follows the chain, and a
   * frameless wrapper would drop its caller's frame from the trace. */
  ms_strbuild_append_text(out, glue_inlinable(func, index) ? ") nounwind" : ") nounwind noinline");
  /* Windows walks the stack with the system's unwind data, since the frame register does not point at the saved record
   * there; `uwtable` makes llc write it for a function that cannot throw. */
  if (emit_host_windows()) {
    ms_strbuild_append_text(out, " uwtable");
  }
  ms_strbuild_append_text(out, " \"frame-pointer\"=\"non-leaf\" \"disable-tail-calls\"=\"true\"");
  if (cx->pure) {
    ms_strbuild_append_text(out, " willreturn nofree nosync memory(none)");
  }
  if (cx->debug != NULL) {
    ms_strbuild_printf(out, " !dbg !%u", subprogram);
  }
  ms_strbuild_append_text(out, " {\n");
}

void emit_function_decl(EmitCx *cx, uint32_t index) {
  const MirFunc *func = &cx->module->funcs.ptr[index];
  MsStrBuild *out = cx->out;
  const bool exported = func->linkage == ML_EXPORT || cx->module->entry == index;
  const MsSpan result = emit_leaves(cx, func->ret);
  ms_strbuild_printf(out, "declare %s%s ", exported ? "" : "hidden ",
                     result.len == 1 ? emit_leaf_type(result.ptr[0]) : "void");
  emit_function_symbol(cx, index);
  ms_strbuild_append_byte(out, '(');
  bool first = true;
  if (result.len > 1) {
    ms_strbuild_append_text(out, "ptr");
    first = false;
  }
  for (uint32_t param = 0; param < func->nparams; param++) {
    if (emit_is_indirect(cx, func->params[param].ty)) {
      ms_strbuild_printf(out, "%sptr nonnull readonly nocapture align 8 dereferenceable(%u)",
                         first ? "" : ", ", emit_slot_bytes(cx, func->params[param].ty));
      first = false;
      continue;
    }
    const MsSpan leaves = emit_leaves(cx, func->params[param].ty);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      ms_strbuild_printf(out, "%s%s", first ? "" : ", ", emit_leaf_type(leaves.ptr[leaf]));
      first = false;
    }
  }
  ms_strbuild_append_text(out, ") nounwind");
  if (cx->pure) {
    ms_strbuild_append_text(out, " willreturn nofree nosync memory(none)");
  }
  ms_strbuild_append_byte(out, '\n');
}

/* Writes function `index`. The body is written first into a builder of its own, because the header is written
 * after the instructions have set the state it reads. */
bool emit_function(EmitCx *cx, uint32_t index) {
  const MirFunc *func = cx->func;
  if (!types_ok(cx)) {
    return false;
  }
  size_t pos_bytes = 0, last_bytes = 0;
  if (!ms_size_mul(func->blocks.len + 1, sizeof(size_t), &pos_bytes) ||
      !ms_size_mul(func->blocks.len + 1, sizeof(uint32_t), &last_bytes)) {
    ms_fatal(MS_FATAL_OVERFLOW, "block count");
  }
  size_t *phi_pos = ms_alloc(pos_bytes);
  for (size_t b = 0; b <= func->blocks.len; b++) {
    phi_pos[b] = SIZE_MAX;
  }
  uint32_t *last = ms_alloc_zeroed(last_bytes);
  MsArena scratch = {0};
  cx->borrowed = mir_framed_iface_borrows(&scratch, cx->module, func);
  bool *is_iconst = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
  bool *is_opt_none = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
  int64_t *iconst = MS_ARENA_NEW_ARRAY(&scratch, int64_t, func->values.len + 1);
  __builtin_memset(is_iconst, 0, sizeof *is_iconst * (func->values.len + 1));
  __builtin_memset(is_opt_none, 0, sizeof *is_opt_none * (func->values.len + 1));
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t at = 0; at < data->insts.len; at++) {
      const MirInst *inst = &data->insts.ptr[at];
      if (inst->op == MOP_IConst && inst->res != MIR_NONE) {
        is_iconst[inst->res] = true;
        iconst[inst->res] = inst->imm.i;
      }
      if (inst->op == MOP_OptNone && inst->res != MIR_NONE &&
          mir_opt_has_flag(cx->layouts, emit_value_type(cx, inst->res))) {
        is_opt_none[inst->res] = true;
      }
      if (inst->op == MOP_CallRt && inst->res != MIR_NONE && inst->imm.tag == MI_EXT &&
        cx->module->externs.ptr[inst->imm.a].role == MR_UNWINDING) {
        cx->unwind_byte = true;
      }
    }
  }
  cx->is_iconst = is_iconst;
  cx->is_opt_none = is_opt_none;
  cx->iconst = iconst;
  emit_plan_forwards(cx, &scratch);
  emit_index_edges(cx, &scratch);
  const bool *held = emit_wide_plan(cx, &scratch);
  emit_plan_narrow(cx, &scratch);
  cx->pool = emit_slot_pool(&scratch, cx, held);
  emit_wide_alias(cx);
  uint32_t subprogram = cx->debug != NULL ? emit_debug_subprogram(cx, index) : 0;
  MsStrBuild *module_out = cx->out;
  MsStrBuild body = ms_strbuild_new();
  cx->out = &body;
  bool ok = true;
  for (uint32_t block = 0; ok && block < func->blocks.len; block++) {
    ok = cx->forward[block] != MIR_NONE || emit_block(cx, block, phi_pos, last);
  }
  if (ok) {
    bool any_phi = false;
    for (uint32_t block = 1; block < func->blocks.len; block++) {
      if (phi_pos[block] != SIZE_MAX) {
        any_phi = true;
        break;
      }
    }
    if (any_phi) {
      MsStrBuild spliced = ms_strbuild_new();
      const MsSpan raw = ms_strbuild_span(&body);
      size_t cursor = 0;
      cx->out = &spliced;
      for (uint32_t block = 1; block < func->blocks.len; block++) {
        if (phi_pos[block] == SIZE_MAX) {
          continue;
        }
        ms_strbuild_append(&spliced, ms_span_of(raw.ptr + cursor, phi_pos[block] - cursor));
        emit_phis(cx, block, last);
        cursor = phi_pos[block];
      }
      ms_strbuild_append(&spliced, ms_span_of(raw.ptr + cursor, raw.len - cursor));
      ms_strbuild_free(&body);
      body = spliced;
    }
    cx->out = module_out;
    emit_forward_copies(&body);
    emit_drop_dead_definitions(&body);
    emit_header(cx, index, subprogram);
    ms_strbuild_append(module_out, ms_strbuild_span(&body));
    ms_strbuild_append_text(module_out, "}\n\n");
  } else {
    cx->out = module_out;
  }
  ms_strbuild_free(&body);
  ms_free(phi_pos);
  ms_free(last);
  ms_arena_free(&scratch);
  cx->borrowed = NULL;
  cx->is_iconst = NULL;
  cx->is_opt_none = NULL;
  cx->forward = NULL;
  cx->into_start = cx->into_from = cx->into_edge = NULL;
  cx->unwind_byte = false;
  cx->iconst = NULL;
  cx->narrow = NULL;
  cx->low = NULL;
  cx->pool = NULL;
  cx->cell_bytes = NULL;
  cx->ncells = 0;
  emit_wide_end(cx);
  return ok;
}
