/* compiler/emit/emit_func.c: per-function LLVM IR emission, block forwarding, phis, and signatures. */
#include "compiler/emit/emit_cx.h"

#include "base/alloc.h"
#include "base/fatal.h"
#include "compiler/mir/mir_analysis.h"
#include <stdio.h>
#include <string.h>

static bool writes_nothing(const MirFunc *f, const uint32_t *uses, uint32_t block) {
  const MirBlockData *b = &f->blocks.ptr[block];
  if (block == 0 || b->params.len != 0 || b->term.kind != MT_BR || b->term.a.nargs != 0 || b->term.a.block == block ||
      f->blocks.ptr[b->term.a.block].params.len != 0) return false;
  for (uint32_t k = 0; k < b->insts.len; k++) {
    const MirInst *inst = &b->insts.ptr[k];
    if (!mir_const_is_undef(inst) || inst->res == MIR_NONE || uses[inst->res] != 0) return false;
  }
  return true;
}

uint32_t emit_block_target(const EmitCx *cx, uint32_t block) {
  for (uint32_t steps = 0; cx->forward != NULL && cx->forward[block] != MIR_NONE && steps < cx->func->blocks.len; steps++)
    block = cx->forward[block];
  return block;
}

static bool edge_split(const MirTerm *term, uint32_t index) {
  for (uint32_t earlier = 0; earlier < index; earlier++)
    if (mir_term_target_const(term, earlier)->block == mir_term_target_const(term, index)->block) return true;
  return false;
}

static void edge_label(const EmitCx *cx, MsStrBuild *out, const MirTerm *term, uint32_t from, uint32_t index) {
  if (edge_split(term, index)) ms_strbuild_printf(out, "%%t%u_%u", from, index);
  else ms_strbuild_printf(out, "%%b%u", emit_block_target(cx, mir_term_target_const(term, index)->block));
}

static bool emit_terminator(EmitCx *cx, const MirTerm *term, uint32_t from, bool zero_result) {
  MsStrBuild *out = cx->out;
  switch ((MirTermKind)term->kind) {
  case MT_BR:
    ms_strbuild_printf(out, "  br label %%b%u\n", emit_block_target(cx, term->a.block));
    return true;
  case MT_CONDBR:
    ms_strbuild_printf(out, "  br i1 %%v%u, label ", term->value);
    edge_label(cx, out, term, from, 0);
    ms_strbuild_append_text(out, ", label ");
    edge_label(cx, out, term, from, 1);
    if (cx->func->blocks.ptr[term->a.block].cold != cx->func->blocks.ptr[term->b.block].cold)
      ms_strbuild_printf(out, ", !prof !%d", cx->func->blocks.ptr[term->a.block].cold ? EMIT_PROF_FIRST_COLD : EMIT_PROF_SECOND_COLD);
    ms_strbuild_append_byte(out, '\n');
    return true;
  case MT_SWITCH:
    ms_strbuild_printf(out, "  switch i64 %%v%u, label ", term->value);
    edge_label(cx, out, term, from, term->ncases);
    ms_strbuild_append_text(out, " [");
    for (uint32_t i = 0; i < term->ncases; i++) {
      ms_strbuild_printf(out, " i64 %lld, label ", (long long)term->cases[i].value);
      edge_label(cx, out, term, from, i);
    }
    ms_strbuild_append_text(out, " ]\n");
    return true;
  case MT_RET: {
    const MsSpan rl = term->value == MIR_NONE ? (MsSpan){0} : emit_value_leaves(cx, term->value);
    if (rl.len == 1 && cx->func->c_abi) emit_c_callback_ret(cx, term->value, rl.ptr[0]);
    else if (rl.len == 1) ms_strbuild_printf(out, "  ret %s %%v%u\n", emit_value_register_type(cx, term->value), term->value);
    else {
      if (rl.len > 1) emit_leaves_at(cx, term->value, "%sret", zero_result ? EMIT_STORE_ZERO : EMIT_STORE);
      ms_strbuild_append_text(out, "  ret void\n");
    }
    return true;
  }
  case MT_UNREACHABLE: ms_strbuild_append_text(out, "  unreachable\n"); return true;
  case MT_FAULT:
    if (term->fault == MF_POSTED) {
      ms_strbuild_printf(out, "  call void @%s() nomerge\n  unreachable\n", emit_builtin(cx, EMIT_FAULT_POSTED));
      return true;
    }
    cx->why = "fault with a message";
    return false;
  default: cx->why = "terminator"; return false;
  }
}

static void emit_phis(EmitCx *cx, uint32_t block, const uint32_t *last) {
  const MirFunc *func = cx->func;
  const MirBlockData *data = &func->blocks.ptr[block];
  MsStrBuild *out = cx->out;
  for (uint32_t index = 0; index < data->params.len; index++) {
    MirValue param = data->params.ptr[index].value;
    MsSpan leaves = emit_value_leaves(cx, param);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      ms_strbuild_append_text(out, "  ");
      emit_name(cx, out, param, leaf);
      ms_strbuild_printf(out, " = phi %s ", emit_leaf_type(leaves.ptr[leaf]));
      for (uint32_t at = cx->into_start[block]; at < cx->into_start[block + 1]; at++) {
        const uint32_t src = cx->into_from[at], edge = cx->into_edge[at];
        const MirTerm *term = &func->blocks.ptr[src].term;
        ms_strbuild_printf(out, "%s[ ", at == cx->into_start[block] ? "" : ", ");
        emit_name(cx, out, mir_term_target_const(term, edge)->args[index], leaf);
        ms_strbuild_append_text(out, ", %");
        if (edge_split(term, edge)) ms_strbuild_printf(out, "t%u_%u", src, edge);
        else emit_label(out, src, last[src]);
        ms_strbuild_append_text(out, " ]");
      }
      ms_strbuild_append_byte(out, '\n');
    }
  }
}

static bool func_is_drop(const EmitCx *cx) {
  if (cx->func->glue) return true;
  const uint32_t fid = (uint32_t)(cx->func - cx->module->funcs.ptr);
  for (size_t t = 0; t < cx->module->type_defs.len; t++) {
    if (cx->module->type_defs.ptr[t].drop_fn1 == fid + 1) return true;
  }
  return false;
}

static void flag_is_clear(EmitCx *cx, MsStrBuild *out) {
  if (!cx->unwind_byte || func_is_drop(cx)) return;
  const uint32_t n = cx->next++;
  ms_strbuild_printf(out, "  %%uc%u = load i8, ptr %%ubp, !tbaa !%d\n  %%uz%u = icmp eq i8 %%uc%u, 0\n  call void @llvm.assume(i1 %%uz%u)\n",
                     n, EMIT_TBAA_FLAG_TAG, n, n, n);
}

static bool emit_always_faults(EmitCx *cx, uint32_t index);

static bool *flag_tested_blocks(MsArena *arena, const EmitCx *cx, const MirFunc *func) {
  bool *tested = MS_ARENA_NEW_ARRAY(arena, bool, func->blocks.len + 1);
  uint32_t *preds = MS_ARENA_NEW_ARRAY(arena, uint32_t, func->blocks.len + 1);
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *block = &func->blocks.ptr[b];
    MirUnwindState state = {.site = MIR_NONE};
    MirValue test = MIR_NONE;
    for (size_t i = 0; i < block->insts.len; i++)
      if (mir_unwind_step(cx->module, func, cx->parks, &block->insts.ptr[i], &state)) test = block->insts.ptr[i].res;
    for (uint32_t k = 0; k < mir_term_ntargets(&block->term); k++) preds[mir_term_target_const(&block->term, k)->block]++;
    if (block->term.kind == MT_CONDBR && test != MIR_NONE && block->term.value == test)
      tested[mir_term_target_const(&block->term, 1)->block] = true;
  }
  for (size_t b = 0; b < func->blocks.len; b++) tested[b] = tested[b] && preds[b] == 1;
  return tested;
}

typedef bool (*EmitOpFn)(EmitCx *, const MirInst *, bool *);
static const EmitOpFn OP_HANDLERS[] = {
    emit_scalar_op, emit_vector_op, emit_checked_op, emit_memory_inst, emit_closure_op, emit_iface_op,
    emit_string_op, emit_alt_op,     emit_record_op,   emit_data_op,    emit_call_op};

static bool emit_instruction(EmitCx *cx, const MirInst *inst) {
  bool handled = false, ok = true;
  for (size_t i = 0; !handled && i < MS_COUNT_OF(OP_HANDLERS); i++) ok = OP_HANDLERS[i](cx, inst, &handled);
  if (!handled) { cx->why = mir_op_info[inst->op].name; return false; }
  if (!ok) return false;
  int64_t lo = 0, hi = 0;
  if (!mir_sized_result_range(cx->module, cx->func, inst, &lo, &hi)) return true;
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%l%ua = icmp slt i64 %%v%u, %lld\n  %%l%ub = icmp sgt i64 %%v%u, %lld\n  %%l%us = or i1 %%l%ua, %%l%ub\n",
                     n, inst->res, (long long)lo, n, inst->res, (long long)hi, n, n, n);
  char bad[24];
  emit_text_name(bad, sizeof bad, "l", n, "s", MIR_NONE);
  emit_fault_if(cx, bad, EMIT_POST_INT_RANGE);
  return true;
}

static bool emit_block(EmitCx *cx, uint32_t block, size_t *phi_pos, uint32_t *last, const uint32_t *uses) {
  const MirBlockData *data = &cx->func->blocks.ptr[block];
  ms_strbuild_printf(cx->out, "b%u:\n", block);
  if (block == 0) {
    emit_frame_slots(cx);
    for (uint32_t p = 0; p < cx->func->nparams; p++) {
      MirValue val = cx->func->blocks.ptr[0].params.ptr[p].value;
      if (cx->func->c_abi) {
        const MsSpan ls = emit_leaves(cx, cx->func->params[p].ty);
        if (ls.len == 1 && emit_c_scalar_needs_conv(ls.ptr[0])) emit_c_callback_widen(cx, val, ls.ptr[0]);
        continue;
      }
      if (!emit_is_indirect(cx, cx->func->params[p].ty)) continue;
      char from[24];
      emit_register_name(from, sizeof from, "in", val);
      if (cx->param_reads != NULL && uses[val] != 0) cx->param_reads[val] = NULL;
      emit_leaves_at(cx, val, from, EMIT_LOAD);
    }
    if (cx->unwind_byte) emit_unwinding_address(cx);
    emit_debug_params(cx);
  } else phi_pos[block] = data->params.len > 0 ? ms_strbuild_length(cx->out) : SIZE_MAX;
  const bool zero_result = emit_zero_result(cx, data, uses);
  bool ok = true, seen = cx->unwind_entry != NULL && cx->flag_tested[block];
  cx->cur_block = block;
  cx->cur_part = 0;
  MirUnwindState flag = {.pending = cx->unwind_entry == NULL || cx->unwind_entry[block], .site = MIR_NONE};
  for (uint32_t index = 0; ok && index <= data->insts.len; index++) {
    if (zero_result && index + 1 == data->insts.len) continue;
    const bool last_one = index == data->insts.len;
    const MirInst *inst = last_one ? NULL : &data->insts.ptr[index];
    if (!last_one && mir_const_int(inst) && inst->res != MIR_NONE && uses[inst->res] == 0 && !cx->standalone) continue;
    const size_t from = ms_strbuild_length(cx->out);
    cx->cur_index = index;
    if (last_one) {
      if (data->term.kind == MT_RET && !flag.pending && !flag.faulted && !seen) flag_is_clear(cx, cx->out);
      ok = emit_terminator(cx, &data->term, block, zero_result);
      for (uint32_t i = 0; ok && i < mir_term_ntargets(&data->term); i++) {
        if (!edge_split(&data->term, i)) continue;
        ms_strbuild_printf(cx->out, "t%u_%u:\n  br label %%b%u\n", block, i, emit_block_target(cx, mir_term_target_const(&data->term, i)->block));
      }
    } else {
      if (mir_call_fn(inst) && cx->parks[inst->imm.a] && !flag.pending && !flag.faulted && !seen) flag_is_clear(cx, cx->out);
      if (mir_op_is_call(inst->op)) seen = false;
      (void)mir_unwind_step(cx->module, cx->func, cx->parks, inst, &flag);
      ok = emit_instruction(cx, inst);
      if (ok) {
        const bool posts = (mir_call_ext(inst) && inst->imm.a < cx->module->externs.len &&
                            cx->module->externs.ptr[inst->imm.a].role == MR_POSTS_FAULT) ||
                           (mir_call_fn(inst) && inst->imm.a < cx->module->funcs.len &&
                            emit_always_faults(cx, inst->imm.a));
        if (posts) emit_assume_unwinding(cx);
      }
    }
    if (ok) emit_debug_place(cx, from, last_one ? data->term_loc : inst->loc);
  }
  last[block] = cx->cur_part;
  return ok;
}

static bool func_always_faults(const MirModule *m, const MirFunc *f) {
  const uint32_t nb = (uint32_t)f->blocks.len;
  if (nb == 0 || f->linkage == ML_EXPORT || f->inline_hint == MINL_ALWAYS) return false;
  bool has_post = false;
  for (uint32_t b = 0; b < nb; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    if (blk->term.kind == MT_FAULT || blk->term.kind == MT_UNREACHABLE) has_post = true;
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (!mir_call_ext(in) || in->imm.a >= m->externs.len) continue;
      const MirExtern *ex = &m->externs.ptr[in->imm.a];
      if (ms_span_is_text(ms_names_span(&m->names, ex->name), "msrt_recover")) return false;
      if (ex->role == MR_POSTS_FAULT || ex->noreturn) has_post = true;
    }
  }
  if (!has_post) return false;
  MsArena a = ms_arena_new();
  bool *posts = MS_ARENA_NEW_ARRAY(&a, bool, nb), *reach = MS_ARENA_NEW_ARRAY(&a, bool, nb);
  bool *must_fault = MS_ARENA_NEW_ARRAY(&a, bool, nb);
  for (uint32_t b = 0; b < nb; b++) {
    must_fault[b] = b != 0;
    const MirBlockData *blk = &f->blocks.ptr[b];
    if (blk->term.kind == MT_FAULT || blk->term.kind == MT_UNREACHABLE) { posts[b] = true; continue; }
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (mir_call_ext(in) && in->imm.a < m->externs.len) {
        const MirExtern *ex = &m->externs.ptr[in->imm.a];
        if (ex->role == MR_POSTS_FAULT || ex->noreturn) posts[b] = true;
      }
    }
  }
  reach[0] = true;
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t b = 0; b < nb; b++) {
      if (!reach[b]) continue;
      const bool out = must_fault[b] || posts[b];
      const MirBlockData *blk = &f->blocks.ptr[b];
      const MirTerm *tm = &blk->term;
      bool true_faults = false;
      if (tm->kind == MT_CONDBR)
        for (size_t i = blk->insts.len; i > 0; i--) {
          const MirInst *in = &blk->insts.ptr[i - 1];
          if (in->res != tm->value) continue;
          true_faults = in->op == MOP_FaultSite ||
                        (mir_call_ext(in) && in->imm.a < m->externs.len && m->externs.ptr[in->imm.a].role == MR_UNWINDING);
          break;
        }
      for (uint32_t k = 0; k < mir_term_ntargets(tm); k++) {
        const uint32_t s = mir_term_target_const(tm, k)->block;
        const bool edge_out = out || (true_faults && k == 0);
        if (!reach[s]) { reach[s] = true; must_fault[s] = edge_out; changed = true; }
        else if (must_fault[s] && !edge_out) { must_fault[s] = false; changed = true; }
      }
    }
  }
  bool any_post = false, all_fault = true;
  for (uint32_t b = 0; b < nb; b++) {
    if (!reach[b]) continue;
    if (posts[b]) any_post = true;
    if (f->blocks.ptr[b].term.kind == MT_RET && !(must_fault[b] || posts[b])) { all_fault = false; break; }
  }
  ms_arena_free(&a);
  return all_fault && any_post;
}
static bool func_unwind_hint(const EmitCx *cx, const MirFunc *f) {
  if (!cx->unwind_byte || f->linkage == ML_EXPORT || f->inline_hint != MINL_AUTO) return false;
  uint32_t insts = 0;
  for (size_t b = 0; b < f->blocks.len; b++) if ((insts += (uint32_t)f->blocks.ptr[b].insts.len) > 60) return false;
  return insts > 0;
}
static bool func_has_loop(const MirFunc *f) {
  const uint32_t nb = (uint32_t)f->blocks.len;
  if (nb == 0) return false;
  MsArena a = ms_arena_new();
  uint8_t *color = MS_ARENA_NEW_ARRAY(&a, uint8_t, nb);
  uint32_t *blk = MS_ARENA_NEW_ARRAY(&a, uint32_t, nb), *edge = MS_ARENA_NEW_ARRAY(&a, uint32_t, nb), top = 1;
  blk[0] = 0; edge[0] = 0; color[0] = 1;
  bool cyc = false;
  while (top > 0 && !cyc) {
    const uint32_t b = blk[top - 1], k = edge[top - 1];
    const MirTerm *t = &f->blocks.ptr[b].term;
    if (k >= mir_term_ntargets(t)) { color[b] = 2; top--; continue; }
    edge[top - 1] = k + 1;
    const uint32_t s = mir_term_target_const(t, k)->block;
    if (color[s] == 1) cyc = true;
    else if (color[s] == 0) { color[s] = 1; blk[top] = s; edge[top++] = 0; }
  }
  ms_arena_free(&a);
  return cyc;
}
static bool emit_always_faults(EmitCx *cx, uint32_t index) {
  if (cx->always_faults == NULL) return func_always_faults(cx->module, &cx->module->funcs.ptr[index]);
  if (cx->always_faults[index] == 0) cx->always_faults[index] = func_always_faults(cx->module, &cx->module->funcs.ptr[index]) ? 2 : 1;
  return cx->always_faults[index] == 2;
}
static void write_sig(EmitCx *cx, uint32_t index, bool define, uint32_t subprogram) {
  const MirFunc *func = &cx->module->funcs.ptr[index];
  MsStrBuild *out = cx->out;
  bool exported = func->linkage == ML_EXPORT || cx->module->entry == index, first = true;
  const bool cold = !exported && emit_always_faults(cx, index);
  const bool var_noalias = emit_func_allows_var_noalias(cx->module, func) && func_has_loop(func);
  MsSpan result = emit_leaves(cx, func->ret);
  const char *linkage = cx->avail ? (exported ? "available_externally " : "available_externally hidden ")
                                  : (exported ? "" : (define && !cx->multi ? "internal " : "hidden "));
  const char *ret_s = result.len != 1 ? "void" : func->c_abi ? emit_c_scalar_ret_type(result.ptr[0]) : emit_leaf_type(result.ptr[0]);
  ms_strbuild_printf(out, "%s %s%s ", define ? "define" : "declare", linkage, ret_s);
  emit_function_symbol(cx, index);
  ms_strbuild_append_byte(out, '(');
  if (result.len > 1) {
    ms_strbuild_append_text(out, emit_is_indirect(cx, func->ret) ? (define ? "ptr noalias nocapture %sret" : "ptr noalias nocapture")
                                                                 : (define ? "ptr %sret" : "ptr"));
    first = false;
  }
  for (uint32_t p = 0; p < func->nparams; p++) {
    if (emit_is_indirect(cx, func->params[p].ty)) {
      ms_strbuild_printf(out, "%sptr noalias nonnull readonly nocapture align 8 dereferenceable(%u)", first ? "" : ", ",
                         mir_slot_bytes(cx->layouts, func->params[p].ty));
      if (define) ms_strbuild_printf(out, " %%in%u", func->blocks.ptr[0].params.ptr[p].value);
      first = false;
      continue;
    }
    if (func->params[p].mode == MM_VAR && func->params[p].ty == MIR_PTR) {
      ms_strbuild_printf(out, "%sptr%s nonnull", first ? "" : ", ", var_noalias ? " noalias" : "");
      if (define) { ms_strbuild_append_byte(out, ' '); emit_name(cx, out, func->blocks.ptr[0].params.ptr[p].value, 0); }
      first = false;
      continue;
    }
    MsSpan leaves = emit_leaves(cx, func->params[p].ty);
    if (func->c_abi && leaves.len == 1) {
      emit_c_callback_param(cx, out, leaves.ptr[0], define ? func->blocks.ptr[0].params.ptr[p].value : 0, define, first);
      first = false;
      continue;
    }
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++, first = false) {
      ms_strbuild_printf(out, "%s%s", first ? "" : ", ", emit_leaf_type(leaves.ptr[leaf]));
      if (define) { ms_strbuild_append_byte(out, ' '); emit_name(cx, out, func->blocks.ptr[0].params.ptr[p].value, leaf); }
    }
  }
  if (!define) {
    ms_strbuild_printf(out, ")%s nounwind%s\n", cold ? " cold noinline" : "", cx->pure ? " willreturn nofree nosync memory(none)" : "");
    return;
  }
  const bool big_loopfree = func->blocks.len >= 700 && !func_has_loop(func);
  const char *inl = big_loopfree ? " noinline optnone"
                         : cold ? " cold noinline"
                         : func->inline_hint == MINL_NEVER ? " noinline"
                         : func->inline_hint == MINL_ALWAYS ? " alwaysinline"
                         : func_unwind_hint(cx, func) ? " inlinehint" : "";
  ms_strbuild_printf(out, ") nounwind%s%s \"frame-pointer\"=\"non-leaf\" \"disable-tail-calls\"=\"true\"%s",
                     inl, emit_host_windows() ? " uwtable" : "",
                     cx->pure ? " willreturn nofree nosync memory(none)" : "");
  if (cx->debug != NULL) ms_strbuild_printf(out, " !dbg !%u", subprogram);
  ms_strbuild_append_text(out, " {\n");
}

void emit_function_decl(EmitCx *cx, uint32_t index) { write_sig(cx, index, false, 0); }

/* A location is local to a distinct subprogram. Include the lexical scope
 * and normalized column so file changes and inlined scopes remain distinct. */
typedef struct EmitLocation { uint32_t line, column, scope; } EmitLocation;
static uint64_t location_hash(const EmitLocation *k) {
  return ms_hash_combine(ms_hash_int(k->line), ms_hash_combine(ms_hash_int(k->column), ms_hash_int(k->scope)));
}
static bool location_equal(const EmitLocation *a, const EmitLocation *b) {
  return a->line == b->line && a->column == b->column && a->scope == b->scope;
}
MS_MAP_DEFINE(EmitLocationMap, emit_location_map, EmitLocation, uint32_t, location_hash, location_equal)

bool emit_function(EmitCx *cx, uint32_t index) {
  const MirFunc *func = cx->func;
  if (!mir_func_emit_ok(cx->layouts, func, &cx->why)) return false;
  MsArena scratch = {0};
  cx->arena = &scratch;
  const uint32_t blocks = (uint32_t)func->blocks.len;
  size_t *phi_pos = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, size_t, blocks + 1);
  for (size_t b = 0; b <= blocks; b++) phi_pos[b] = SIZE_MAX;
  uint32_t *last = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, blocks + 1);
  cx->borrowed = mir_framed_iface_borrows(&scratch, cx->module, func);
  uint32_t *uses = mir_use_counts(&scratch, func);
  /* Count whole-value uses separately from field reads. Indirect parameters
   * have no dbg.value record and keep their original ABI signature. */
  for (uint32_t p = 0; !cx->standalone && p < func->nparams; p++) {
    if (!emit_is_indirect(cx, func->params[p].ty)) continue;
    const MirValue v = func->blocks.ptr[0].params.ptr[p].value;
    if (cx->param_reads == NULL) cx->param_reads = MS_ARENA_NEW_ARRAY(&scratch, bool *, func->values.len);
    cx->param_reads[v] = MS_ARENA_NEW_ARRAY(&scratch, bool, emit_value_leaves(cx, v).len);
  }
  bool *is_iconst = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
  bool *is_opt_none = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
  int64_t *iconst = MS_ARENA_NEW_ARRAY(&scratch, int64_t, func->values.len + 1);
  uint8_t *ptr_tbaa = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, func->values.len + 1);
  MirBlock *rpo = NULL;
  const uint32_t nrpo = mir_rpo(&scratch, func, &rpo);
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const MirBlockData *data = &func->blocks.ptr[rpo[ri]];
    for (uint32_t at = 0; at < data->insts.len; at++) {
      const MirInst *inst = &data->insts.ptr[at];
      if (inst->res == MIR_NONE) continue;
      if (cx->param_reads != NULL && (inst->op == MOP_Leaf || inst->op == MOP_TypeGet)) emit_mark_param_read(cx, inst, uses);
      /* Constant shift amounts are already printed as immediates. Rotates
       * still consume their register operand through llvm.fshl/fshr. */
      if (emit_scalar_shift(cx, inst) && is_iconst[inst->args[1]]) uses[inst->args[1]]--;
      if (mir_const_int(inst)) { is_iconst[inst->res] = true; iconst[inst->res] = inst->imm.i; }
      if (inst->op == MOP_AltNew && mir_alt_is_zero_unit(cx->layouts, emit_value_type(cx, inst->res), inst->imm.b)) is_opt_none[inst->res] = true;
      if (mir_call_ext(inst) && cx->module->externs.ptr[inst->imm.a].role == MR_UNWINDING) cx->unwind_byte = true;
      const bool record_field = inst->op == MOP_PtrField && inst->imm.tag == MI_FIELD;
      if (record_field && emit_is_buf_header_def(cx->module, inst->imm.a)) {
        ptr_tbaa[inst->res] = 1;
      } else if (inst->op == MOP_TypeGet && inst->imm.tag == MI_FIELD && inst->imm.b == 0 && emit_is_buf_def(cx->module, inst->imm.a)) {
        ptr_tbaa[inst->res] = 3;
      } else if (inst->op == MOP_Load && inst->nargs > 0 && ptr_tbaa[inst->args[0]] == 1) {
        const MirTyData *rd = mir_ty_data(cx->module, emit_value_type(cx, inst->res));
        if (rd->is_opt && rd->elem == MIR_PTR) ptr_tbaa[inst->res] = 3;
      } else if (inst->op == MOP_AltGet && !mir_alt_is_tag(inst) && inst->nargs > 0 && ptr_tbaa[inst->args[0]] == 3) {
        ptr_tbaa[inst->res] = 3;
      } else if ((record_field || inst->op == MOP_PtrAdd) && inst->nargs > 0 && (ptr_tbaa[inst->args[0]] == 2 || ptr_tbaa[inst->args[0]] == 3)) {
        ptr_tbaa[inst->res] = 2;
      }
    }
  }
  cx->unwind_entry = cx->unwind_byte && !func->glue && cx->parks[index] ? mir_unwind_entries(&scratch, cx->module, cx->parks, func) : NULL;
  cx->flag_tested = cx->unwind_entry ? flag_tested_blocks(&scratch, cx, func) : NULL;
  cx->is_iconst = is_iconst; cx->is_opt_none = is_opt_none; cx->iconst = iconst; cx->ptr_tbaa = ptr_tbaa;
  MirBlock *forward = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirBlock, blocks + 1);
  for (uint32_t b = 0; b < blocks; b++) forward[b] = writes_nothing(func, uses, b) ? func->blocks.ptr[b].term.a.block : MIR_NONE;
  for (uint32_t b = 0; b < blocks; b++)
    for (uint32_t cur = forward[b], s = 0; cur != MIR_NONE && s < blocks; s++, cur = forward[cur])
      if (cur == b) { forward[b] = MIR_NONE; break; }
  cx->forward = forward;
  uint32_t *start = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, (size_t)blocks + 2);
  for (uint32_t s = 0; s < blocks; s++)
    for (uint32_t e = 0; e < mir_term_ntargets(&func->blocks.ptr[s].term); e++)
      start[mir_term_target_const(&func->blocks.ptr[s].term, e)->block + 1]++;
  for (uint32_t b = 0; b < blocks; b++) start[b + 1] += start[b];
  uint32_t *fill = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, (size_t)blocks + 1);
  uint32_t *from = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, uint32_t, (size_t)start[blocks] + 1);
  uint32_t *which = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, uint32_t, (size_t)start[blocks] + 1);
  for (uint32_t s = 0; s < blocks; s++) {
    const MirTerm *t = &func->blocks.ptr[s].term;
    for (uint32_t e = 0; e < mir_term_ntargets(t); e++) {
      const uint32_t dst = mir_term_target_const(t, e)->block;
      from[start[dst] + fill[dst]] = s;
      which[start[dst] + fill[dst]++] = e;
    }
  }
  cx->into_start = start; cx->into_from = from; cx->into_edge = which;
  cx->body_line = cx->debug != NULL ? mir_func_body_line(func) : 0;
  EmitLocationMap locations = {0};
  if (cx->debug != NULL && !cx->standalone) cx->debug->locations = &locations;
  uint32_t subprogram = cx->debug != NULL ? emit_debug_subprogram(cx, index) : 0;
  MsStrBuild *module_out = cx->out, body = ms_strbuild_new();
  cx->out = &body;
  bool ok = true;
  for (uint32_t block = 0; ok && block < blocks; block++)
    ok = cx->forward[block] != MIR_NONE || emit_block(cx, block, phi_pos, last, uses);
  if (ok) {
    bool any_phi = false;
    for (uint32_t b = 1; b < blocks && !any_phi; b++) any_phi = phi_pos[b] != SIZE_MAX;
    if (any_phi) {
      MsStrBuild spliced = ms_strbuild_new();
      const MsSpan raw = ms_strbuild_span(&body);
      size_t cursor = 0;
      cx->out = &spliced;
      for (uint32_t b = 1; b < blocks; b++) {
        if (phi_pos[b] == SIZE_MAX) continue;
        ms_strbuild_append(&spliced, ms_span_of(raw.ptr + cursor, phi_pos[b] - cursor));
        emit_phis(cx, b, last);
        cursor = phi_pos[b];
      }
      ms_strbuild_append(&spliced, ms_span_of(raw.ptr + cursor, raw.len - cursor));
      ms_strbuild_free(&body);
      body = spliced;
    }
    cx->out = module_out;
    write_sig(cx, index, true, subprogram);
    ms_strbuild_append(module_out, ms_strbuild_span(&body));
    ms_strbuild_append_text(module_out, "}\n\n");
  } else cx->out = module_out;
  if (cx->debug != NULL) cx->debug->locations = NULL;
  emit_location_map_free(&locations);
  ms_strbuild_free(&body);
  ms_arena_free(&scratch);
  cx->arena = NULL;
  cx->borrowed = cx->is_iconst = cx->is_opt_none = cx->unwind_entry = cx->flag_tested = NULL;
  cx->param_reads = NULL;
  cx->ptr_tbaa = NULL;
  cx->forward = NULL;
  cx->into_start = cx->into_from = cx->into_edge = NULL;
  cx->iconst = NULL;
  cx->unwind_byte = false;
  return ok;
}

/* ---- LLVM debug info (formerly emit_debug.c) ---- */

typedef enum AsmFormat { ASM_ELF, ASM_MACHO, ASM_COFF } AsmFormat;
typedef struct AsmFunc { bool found, ended, fresh; uint32_t first, count; MsSpan label; } AsmFunc;

MS_LIST_DEFINE(AsmRangeList, asm_range_list, MirCodeRange)
MS_LIST_DEFINE(AsmOrderList, asm_order_list, uint32_t)

typedef struct AsmScan {
  AsmFormat format;
  const MirModule *module;
  const MirCgu *cgu;
  const MirTableInfo *info;
  uint32_t nfuncs, next_label, current;
  MsArena *arena;
  MsNames symbols;
  uint32_t *by_symbol;
  AsmFunc *funcs;
  AsmRangeList ranges;
  AsmOrderList order;
  bool skipping;
  MsStrBuild out;
} AsmScan;

enum { MD_UNIT = 0, MD_FILE = 1, MD_FLAGS = 2, MD_NO_TYPES = 3, MD_TYPE = 4, MD_FIRST = 5, TABLES_SET_VERSION = 4 };

void emit_debug_init(EmitDebug *debug) { *debug = (EmitDebug){.nodes = ms_strbuild_new(), .next = MD_FIRST, .func_file = MIR_NONE}; }

void emit_debug_free(EmitDebug *debug) {
  ms_free(debug->file_nodes);
  ms_free(debug->block_nodes);
  ms_strbuild_free(&debug->nodes);
}

static uint32_t dbg_next(EmitDebug *d) {
  if (d->next == 900000) d->next = 900020;
  return d->next++;
}

static uint32_t file_node(const EmitCx *cx, uint32_t file) {
  EmitDebug *d = cx->debug;
  if (file >= d->nfiles) return MD_FILE;
  if (d->file_nodes[file] == 0) {
    d->file_nodes[file] = dbg_next(d);
    ms_strbuild_printf(&d->nodes, "!%u = !DIFile(filename: \"", d->file_nodes[file]);
    emit_append_escaped(&d->nodes, cx->module->files.ptr[file]);
    ms_strbuild_append_text(&d->nodes, "\", directory: \"\")\n");
  }
  return d->file_nodes[file];
}

static uint32_t scope_node(const EmitCx *cx, uint32_t file) {
  EmitDebug *d = cx->debug;
  if (file >= d->nfiles || file == d->func_file) return d->subprogram;
  if (d->block_nodes[file] == 0) {
    d->block_nodes[file] = dbg_next(d);
    ms_strbuild_printf(&d->nodes, "!%u = !DILexicalBlockFile(scope: !%u, file: !%u, discriminator: 0)\n",
                       d->block_nodes[file], d->subprogram, file_node(cx, file));
  }
  return d->block_nodes[file];
}

uint32_t emit_debug_subprogram(EmitCx *cx, uint32_t index) {
  EmitDebug *d = cx->debug;
  const MirFunc *func = &cx->module->funcs.ptr[index];
  if (d->file_nodes == NULL) {
    d->nfiles = (uint32_t)cx->module->files.len;
    d->file_nodes = ms_alloc_zeroed((d->nfiles + 1) * sizeof(uint32_t));
    d->block_nodes = ms_alloc_zeroed((d->nfiles + 1) * sizeof(uint32_t));
  } else memset(d->block_nodes, 0, (d->nfiles + 1) * sizeof(uint32_t));
  d->subprogram = dbg_next(d);
  d->cached = 0;
  d->func_file = func->loc.file;
  const uint32_t file = file_node(cx, func->loc.file);
  ms_strbuild_printf(&d->nodes, "!%u = distinct !DISubprogram(name: \"", d->subprogram);
  emit_append_escaped(&d->nodes, ms_names_span(&cx->module->names, func->display != MS_NAME_EMPTY ? func->display : func->name));
  ms_strbuild_printf(&d->nodes, "\", scope: !%u, file: !%u, line: %u, type: !%u, scopeLine: %u, spFlags: DISPFlagDefinition, unit: !%u)\n",
                     file, file, func->loc.line, MD_TYPE, func->loc.line, MD_UNIT);
  return d->subprogram;
}

static uint32_t location_node(EmitDebug *d, uint32_t line, uint32_t column, uint32_t scope) {
  if (column > UINT16_MAX) column = 0;
  if (d->cached != 0 && d->cached_line == line && d->cached_column == column && d->cached_scope == scope) return d->cached;
  d->cached_line = line; d->cached_column = column; d->cached_scope = scope;
  const EmitLocation key = {line, column, scope};
  if (d->locations != NULL) {
    const uint32_t *node = emit_location_map_get(d->locations, key);
    if (node != NULL) { d->cached = *node; return *node; }
  }
  d->cached = dbg_next(d);
  if (d->locations != NULL) emit_location_map_put(d->locations, key, d->cached);
  ms_strbuild_printf(&d->nodes, "!%u = !DILocation(line: %u, column: %u, scope: !%u)\n", d->cached, line, column, scope);
  return d->cached;
}

static void tag_text(MsStrBuild *out, size_t from, uint32_t node) {
  const size_t len = ms_strbuild_span(out).len - from;
  uint8_t stack[512];
  MsStrBuild heap = {0};
  const uint8_t *buf = stack;
  if (len <= sizeof stack) __builtin_memcpy(stack, ms_strbuild_span(out).ptr + from, len);
  else { heap = ms_strbuild_new(); ms_strbuild_append(&heap, ms_span_of(ms_strbuild_span(out).ptr + from, len)); buf = ms_strbuild_span(&heap).ptr; }
  out->bytes.len = from;
  for (size_t start = 0; start < len;) {
    size_t end = start;
    while (end < len && buf[end] != '\n') end++;
    MsSpan line = ms_span_of(buf + start, end - start);
    ms_strbuild_append(out, line);
    if (line.len > 2 && line.ptr[0] == ' ' && line.ptr[1] == ' ' && line.ptr[2] != ' ' && line.ptr[line.len - 1] != '[')
      ms_strbuild_printf(out, ", !dbg !%u", node);
    if (end < len) ms_strbuild_append_byte(out, '\n');
    start = end + 1;
  }
  if (len > sizeof stack) ms_strbuild_free(&heap);
}

void emit_debug_place(EmitCx *cx, size_t from, MirLoc loc) {
  if (cx->debug == NULL || ms_strbuild_length(cx->out) == from) return;
  bool known = !mir_loc_none(loc) && loc.line != 0;
  tag_text(cx->out, from, location_node(cx->debug, known ? loc.line : cx->body_line,
                                        known && loc.scope != 0 ? cx->scope_base + loc.scope : cx->body_scope,
                                        scope_node(cx, known && loc.file != MIR_NONE ? loc.file : cx->debug->func_file)));
}

static uint32_t basic_type(EmitCx *cx, MirTy ty) {
  const char *name = NULL;
  uint32_t bits = 0, encoding = 0;
  if (!mir_debug_scalar(cx->module, ty, &name, &bits, &encoding)) return 0;
  const uint32_t kind = mir_ty_data(cx->module, ty)->kind;
  EmitDebug *d = cx->debug;
  if (d->basic_types[kind] == 0) {
    d->basic_types[kind] = dbg_next(d);
    ms_strbuild_printf(&d->nodes, "!%u = !DIBasicType(name: \"%s\", size: %u, encoding: %u)\n", d->basic_types[kind], name, bits, encoding);
  }
  return d->basic_types[kind];
}

void emit_debug_params(EmitCx *cx) {
  EmitDebug *d = cx->debug;
  const MirFunc *func = cx->func;
  if (d == NULL) return;
  for (size_t at = 0; at < func->names.len; at++) {
    const MirNamedValue *named = &func->names.ptr[at];
    uint32_t arg = 0;
    for (uint32_t p = 0; p < func->nparams && arg == 0; p++)
      if (func->blocks.ptr[0].params.ptr[p].value == named->value) arg = p + 1;
    const MirTy ty = arg == 0 ? MIR_NONE : func->params[arg - 1].ty;
    if (arg == 0 || !named->param || named->scope != 0 || emit_is_indirect(cx, ty)) continue;
    const MsSpan leaves = emit_leaves(cx, ty);
    const uint32_t type = leaves.len == 1 ? basic_type(cx, ty) : 0;
    if (type == 0) continue;
    const uint32_t var = dbg_next(d), line = func->loc.line;
    ms_strbuild_printf(&d->nodes, "!%u = !DILocalVariable(name: \"", var);
    emit_append_escaped(&d->nodes, ms_names_span(&cx->module->names, named->name));
    ms_strbuild_printf(&d->nodes, "\", arg: %u, scope: !%u, file: !%u, line: %u, type: !%u)\n",
                       arg, d->subprogram, file_node(cx, func->loc.file), line, type);
    ms_strbuild_printf(cx->out, "  call void @llvm.dbg.value(metadata %s ", emit_leaf_type(leaves.ptr[0]));
    emit_name(cx, cx->out, named->value, 0);
    ms_strbuild_printf(cx->out, ", metadata !%u, metadata !DIExpression()), !dbg !%u\n", var,
                       location_node(d, line, cx->body_scope, d->subprogram));
  }
}

void emit_debug_finish(const EmitCx *cx, MsSpan source) {
  MsStrBuild *out = cx->out;
  ms_strbuild_printf(out, "\n!llvm.dbg.cu = !{!%u}\n!llvm.module.flags = !{!%u}\n"
                          "!%u = distinct !DICompileUnit(language: DW_LANG_C99, file: !%u, producer: \"ms\", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)\n"
                          "!%u = !DIFile(filename: \"", MD_UNIT, MD_FLAGS, MD_UNIT, MD_FILE, MD_FILE);
  emit_append_escaped(out, source);
  ms_strbuild_printf(out, "\", directory: \"\")\n!%u = !{i32 2, !\"Debug Info Version\", i32 3}\n!%u = !{}\n"
                          "!%u = !DISubroutineType(types: !%u)\n", MD_FLAGS, MD_NO_TYPES, MD_TYPE, MD_NO_TYPES);
  ms_strbuild_append(out, ms_strbuild_span(&cx->debug->nodes));
}

/* ---- assembly scanner ---- */

static const char *asm_local_prefix(AsmFormat format) { return format == ASM_MACHO ? "L" : ".L"; }

static void asm_scan_init_cgu(AsmScan *scan, MsArena *arena, AsmFormat format, const MirModule *module,
                              const MirCgu *cgu, const MirTableInfo *info) {
  const uint32_t count = cgu->nfuncs;
  *scan = (AsmScan){.format = format, .module = module, .cgu = cgu, .info = info, .nfuncs = count,
                    .arena = arena, .out = ms_strbuild_new(), .next_label = 1, .current = UINT32_MAX};
  ms_names_init(&scan->symbols);
  scan->funcs = MS_ARENA_NEW_ARRAY(arena, AsmFunc, (size_t)count + 1);
  for (uint32_t li = 0; li < count; li++)
    (void)ms_names_intern(&scan->symbols, ms_names_span(&module->names, module->funcs.ptr[cgu->funcs[li]].name));
  scan->by_symbol = MS_ARENA_NEW_ARRAY(arena, uint32_t, ms_names_count(&scan->symbols) + 1);
  for (uint32_t li = 0; li < count; li++)
    scan->by_symbol[ms_names_intern(&scan->symbols, ms_names_span(&module->names, module->funcs.ptr[cgu->funcs[li]].name))] = li + 1;
}

static MsSpan label_symbol(const AsmScan *scan, MsSpan line, MsSpan *exact) {
  size_t end = 0;
  bool quoted = false;
  while (end < line.len && (quoted || line.ptr[end] != ':')) { if (line.ptr[end] == '"') quoted = !quoted; end++; }
  if (end >= line.len || end == 0) return ms_span_of(NULL, 0);
  *exact = ms_span_of(line.ptr, end);
  MsSpan symbol = *exact;
  if (symbol.len >= 2 && symbol.ptr[0] == '"') symbol = ms_span_of(symbol.ptr + 1, symbol.len - 2);
  if (scan->format == ASM_MACHO && symbol.len > 0 && symbol.ptr[0] == '_') symbol = ms_span_of(symbol.ptr + 1, symbol.len - 1);
  return symbol;
}

static void start_function(AsmScan *scan, uint32_t index, MsSpan exact) {
  AsmFunc *func = &scan->funcs[index];
  if (func->found) return;
  func->found = true; func->fresh = true; func->count = 1;
  func->label = ms_arena_copy(scan->arena, exact);
  func->first = (uint32_t)scan->ranges.len;
  scan->current = index;
  asm_order_list_push(&scan->order, index);
  uint32_t label = scan->next_label++;
  asm_range_list_push(&scan->ranges, (MirCodeRange){label, MIR_NONE, scan->module->funcs.ptr[scan->cgu->funcs[index]].loc.line, 0});
  ms_strbuild_printf(&scan->out, "%sms_loc_%u:\n", asm_local_prefix(scan->format), label);
}

static void end_function(AsmScan *scan) {
  AsmFunc *func = &scan->funcs[scan->current];
  if (!func->ended) { func->ended = true; ms_strbuild_printf(&scan->out, "%sms_end_%u:\n", asm_local_prefix(scan->format), scan->current); }
  scan->current = UINT32_MAX;
}

static bool parse_number(MsSpan line, size_t *at, uint32_t *out) {
  while (*at < line.len && (line.ptr[*at] == ' ' || line.ptr[*at] == '\t')) (*at)++;
  if (*at >= line.len || line.ptr[*at] < '0' || line.ptr[*at] > '9') return false;
  uint64_t value = 0;
  while (*at < line.len && line.ptr[*at] >= '0' && line.ptr[*at] <= '9') value = value * 10 + (uint64_t)(line.ptr[(*at)++] - '0');
  *out = value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
  return true;
}

static void place_loc(AsmScan *scan, MsSpan line, size_t at, uint32_t want) {
  uint32_t numbers[4];
  for (uint32_t i = 0; i < want; i++) if (!parse_number(line, &at, &numbers[i])) return;
  uint32_t source_line = numbers[want - 2], column = numbers[want - 1];
  AsmFunc *func = &scan->funcs[scan->current];
  uint32_t scope = column == scan->info->first_body + scan->current ? 0 : column;
  MirCodeRange *last = &scan->ranges.ptr[func->first + func->count - 1];
  if (last->line == source_line && last->scope == scope) return;
  if (func->fresh) { last->line = source_line; last->scope = scope; return; }
  uint32_t label = scan->next_label++;
  asm_range_list_push(&scan->ranges, (MirCodeRange){label, MIR_NONE, source_line, scope});
  func->count++; func->fresh = true;
  ms_strbuild_printf(&scan->out, "%sms_loc_%u:\n", asm_local_prefix(scan->format), label);
}

static bool is_directive(MsSpan line, const char *name) {
  MsSpan text = ms_span_of_text(name);
  return ms_span_starts_with(line, text) && (line.len == text.len || line.ptr[text.len] == ' ' || line.ptr[text.len] == '\t');
}

static bool indented(AsmScan *scan, MsSpan line) {
  MsSpan text = ms_span_of(line.ptr + 1, line.len - 1);
  if (scan->format == ASM_COFF && ms_span_starts_with_text(text, ".def\t@feat.00")) { scan->skipping = true; return true; }
  if (scan->skipping) { scan->skipping = !is_directive(text, ".endef"); return true; }
  if (scan->current == UINT32_MAX) return false;
  if (is_directive(text, ".loc")) { place_loc(scan, text, 4, 3); return false; }
  if (is_directive(text, ".cv_loc")) { place_loc(scan, text, 7, 4); return true; }
  if (is_directive(text, ".size") || is_directive(text, ".cfi_endproc") || is_directive(text, ".seh_endproc")) { end_function(scan); return false; }
  uint8_t first = text.len > 0 ? text.ptr[0] : '.';
  if (first != '.' && first != '#' && first != '/' && first != ';' && first != '@') scan->funcs[scan->current].fresh = false;
  return false;
}

static void scan_line(AsmScan *scan, MsSpan line) {
  bool drop = false;
  if (scan->format == ASM_COFF) {
    MsSpan text = line.len > 0 && line.ptr[0] == '\t' ? ms_span_of(line.ptr + 1, line.len - 1) : line;
    size_t at = 0;
    if (ms_span_find(text, ms_span_of_text("@feat.00"), &at)) { scan->skipping = is_directive(text, ".def"); return; }
    if (scan->current != UINT32_MAX && ms_span_starts_with_text(line, ".Lfunc_end") && line.ptr[line.len - 1] == ':') {
      ms_strbuild_printf(&scan->out, "%.*s\n", (int)line.len, (const char *)line.ptr);
      end_function(scan);
      return;
    }
  }
  if (line.len > 0 && line.ptr[0] == '\t') drop = indented(scan, line);
  else if (line.len > 0 && line.ptr[0] != '.' && line.ptr[0] != '#' && line.ptr[0] != ' ') {
    MsSpan exact = ms_span_of(NULL, 0), symbol = label_symbol(scan, line, &exact);
    MsName name = MS_NAME_EMPTY;
    if (symbol.len > 0 && ms_names_find(&scan->symbols, symbol, &name) && scan->by_symbol[name] != 0) {
      ms_strbuild_printf(&scan->out, "%.*s\n", (int)line.len, (const char *)line.ptr);
      start_function(scan, scan->by_symbol[name] - 1, exact);
      return;
    }
  }
  if (!drop) ms_strbuild_printf(&scan->out, "%.*s\n", (int)line.len, (const char *)line.ptr);
}

static bool asm_scan(AsmScan *scan, MsSpan text, MsStrBuild *why) {
  for (size_t start = 0; start < text.len;) {
    size_t end = start;
    while (end < text.len && text.ptr[end] != '\n') end++;
    scan_line(scan, ms_span_of(text.ptr + start, end > start && text.ptr[end - 1] == '\r' ? end - start - 1 : end - start));
    start = end + 1;
  }
  for (uint32_t i = 0; i < scan->order.len; i++) {
    uint32_t func = scan->order.ptr[i];
    if (!scan->funcs[func].ended) {
      ms_strbuild_printf(why, "the assembly of a function has no end: %.*s", (int)scan->funcs[func].label.len, (const char *)scan->funcs[func].label.ptr);
      return false;
    }
  }
  return true;
}

/* ---- assembly fault tables ---- */

static AsmFormat asm_host_format(void) {
#if defined(__APPLE__)
  return ASM_MACHO;
#elif defined(_WIN32)
  return ASM_COFF;
#else
  return ASM_ELF;
#endif
}

typedef enum SlotKind { SLOT_BYTES, SLOT_SELF, SLOT_FUNC, SLOT_LABEL, SLOT_SIZE, SLOT_SECOND } SlotKind;
typedef struct Slots { uint8_t *kind; uint32_t *arg; } Slots;

static void mark_word(Slots *slots, size_t at, SlotKind kind, uint32_t arg) {
  slots->kind[at / 4] = (uint8_t)kind;
  slots->arg[at / 4] = arg;
  if (kind != SLOT_SIZE) slots->kind[at / 4 + 1] = SLOT_SECOND;
}

static void write_section(AsmFormat format, const char *symbol, MsStrBuild *out) {
  if (format == ASM_MACHO) ms_strbuild_printf(out, "\t.section\t__DATA,__const\n\t.globl\t%s\n\t.p2align\t3\n%s:\n", symbol, symbol);
  else if (format == ASM_COFF) ms_strbuild_printf(out, "\t.section\t.rdata,\"dr\"\n\t.globl\t%s\n\t.p2align\t3\n%s:\n", symbol, symbol);
  else ms_strbuild_printf(out, "\t.section\t.data.rel.ro.%s,\"aw\",@progbits\n\t.globl\t%s\n\t.type\t%s,@object\n\t.p2align\t3\n%s:\n",
                          symbol, symbol, symbol, symbol);
}

static void write_blob(const AsmScan *scan, const MirTables *tables, const Slots *slots, const uint32_t *module_of,
                       const char *table, MsStrBuild *out) {
  const char *prefix = asm_local_prefix(scan->format);
  for (size_t at = 0; at < tables->size;) {
    SlotKind kind = at % 4 == 0 ? (SlotKind)slots->kind[at / 4] : SLOT_BYTES;
    if (kind == SLOT_SECOND) { at += 4; continue; }
    if (kind != SLOT_BYTES) {
      const uint32_t arg = slots->arg[at / 4];
      if (kind == SLOT_SELF) ms_strbuild_printf(out, "\t.quad\t%s+%u\n", table, arg);
      else if (kind == SLOT_FUNC) {
        MsSpan lbl = scan->funcs[module_of[arg]].label;
        ms_strbuild_printf(out, "\t.quad\t%.*s\n", (int)lbl.len, (const char *)lbl.ptr);
      } else if (kind == SLOT_LABEL) ms_strbuild_printf(out, "\t.quad\t%sms_loc_%u\n", prefix, arg);
      else {
        MsSpan lbl = scan->funcs[module_of[arg]].label;
        ms_strbuild_printf(out, "\t.long\t%sms_end_%u-%.*s\n", prefix, module_of[arg], (int)lbl.len, (const char *)lbl.ptr);
      }
      at += kind == SLOT_SIZE ? 4 : 8;
      continue;
    }
    ms_strbuild_append_text(out, "\t.byte\t");
    for (uint32_t count = 0; count < 16 && at < tables->size; count++) {
      ms_strbuild_append_u64(out, tables->blob[at++]);
      if (count == 15 || at >= tables->size || (at % 4 == 0 && slots->kind[at / 4] != SLOT_BYTES)) break;
      ms_strbuild_append_byte(out, ',');
    }
    ms_strbuild_append_byte(out, '\n');
  }
}

static uint32_t clone_mir_scope_chain(MirScope *scopes, uint32_t *total, const MirTableInfo *info,
                                      uint32_t mir_sid, uint32_t owner_sid) {
  const MirScope orig = info->scopes[mir_sid - 1];
  uint32_t parent = orig.parent != 0 && orig.parent < info->first_body
                        ? clone_mir_scope_chain(scopes, total, info, orig.parent, owner_sid) : owner_sid;
  const uint32_t idx = (*total)++;
  scopes[idx] = (MirScope){orig.name, orig.file, parent, orig.call_line};
  return idx + 1;
}

static void mark_mir_owners(uint32_t *mir_owner, uint32_t *base, uint32_t first_body, uint32_t body_off,
                            const MirModule *module, const uint32_t *list, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) {
    const uint32_t n = (uint32_t)module->funcs.ptr[list[i]].scopes.len;
    for (uint32_t s = 0; s < n && *base + s + 1 < first_body; s++) mir_owner[*base + s + 1] = body_off + i;
    *base += n;
  }
}

static void append_llvm_scopes(MsArena *arena, const MirModule *module, const MirCgu *cgu, const MirTableInfo *info,
                               const LlvmInlinedScope *llvm_scopes, uint32_t nllvm, MirTableInfo *out) {
  if (nllvm == 0) { *out = *info; return; }
  const uint32_t first_body = info->first_body, fixed = info->nscopes + nllvm;
  uint32_t *mir_owner = first_body > 1 ? MS_ARENA_NEW_ARRAY(arena, uint32_t, first_body) : NULL;
  if (mir_owner != NULL) {
    uint32_t base = 0;
    mark_mir_owners(mir_owner, &base, first_body, first_body, module, cgu->funcs, cgu->nfuncs);
    mark_mir_owners(mir_owner, &base, first_body, first_body + cgu->nfuncs, module, cgu->avail_funcs, cgu->navail_funcs);
  }
  size_t extra_cap = 0;
  for (uint32_t i = 0; i < nllvm; i++) {
    const uint32_t sid = llvm_scopes[i].orig_scope;
    if (sid == 0 || sid >= first_body) continue;
    extra_cap++;
    for (uint32_t p = info->scopes[sid - 1].parent, g = 0; p > 0 && p < first_body && g < first_body; g++, p = info->scopes[p - 1].parent) extra_cap++;
  }
  MirScope *scopes = MS_ARENA_NEW_ARRAY(arena, MirScope, (size_t)fixed + extra_cap + 1);
  for (uint32_t i = 0; i < info->nscopes; i++) scopes[i] = info->scopes[i];
  uint32_t total = fixed;
  for (uint32_t i = 0; i < nllvm; i++) {
    const LlvmInlinedScope e = llvm_scopes[i];
    uint32_t parent = e.parent_is_root ? ((e.parent > 0 && e.parent < first_body) ? e.parent : 0)
                                       : ((e.parent > info->nscopes && e.parent <= fixed) ? e.parent : 0);
    if (e.orig_scope == 0 || e.orig_scope > info->nscopes) {
      scopes[info->nscopes + i] = (MirScope){MS_NAME_EMPTY, MIR_NONE, 0, 0};
      continue;
    }
    if (e.orig_scope >= first_body) {
      MirScope entry = info->scopes[e.orig_scope - 1];
      entry.parent = parent; entry.call_line = e.call_line;
      scopes[info->nscopes + i] = entry;
      continue;
    }
    const uint32_t owner_body = mir_owner != NULL ? mir_owner[e.orig_scope] : 0;
    uint32_t owner_sid = parent;
    if (owner_body >= first_body && owner_body <= info->nscopes) {
      MirScope oe = info->scopes[owner_body - 1];
      oe.parent = parent; oe.call_line = e.call_line;
      scopes[total] = oe;
      owner_sid = ++total;
    }
    const MirScope orig = info->scopes[e.orig_scope - 1];
    uint32_t mir_parent = orig.parent != 0 && orig.parent < first_body
                              ? clone_mir_scope_chain(scopes, &total, info, orig.parent, owner_sid) : owner_sid;
    scopes[info->nscopes + i] = (MirScope){orig.name, orig.file, mir_parent, orig.call_line};
  }
  *out = (MirTableInfo){info->display, scopes, total, first_body};
}

bool link_asm_tables_cgu(MsArena *arena, const MirModule *module, const MirCgu *cgu, const MirTableInfo *info,
                         const LlvmInlinedScope *llvm_scopes, uint32_t nllvm_scopes, MsSpan assembly, MsStrBuild *out, MsStrBuild *why) {
  AsmScan scan;
  asm_scan_init_cgu(&scan, arena, asm_host_format(), module, cgu, info);
  bool ok = asm_scan(&scan, assembly, why);
  MirTableInfo grown = *info;
  if (ok) {
    append_llvm_scopes(arena, module, cgu, info, llvm_scopes, nllvm_scopes, &grown);
    uint32_t count = (uint32_t)scan.order.len;
    MirFuncTable *funcs = MS_ARENA_NEW_ARRAY(arena, MirFuncTable, (size_t)count + 1);
    for (uint32_t i = 0; i < count; i++) {
      uint32_t li = scan.order.ptr[i], gfi = cgu->funcs[li], raw_file = module->funcs.ptr[gfi].loc.file;
      const AsmFunc *found = &scan.funcs[li];
      funcs[i] = (MirFuncTable){.name = info->display[li], .file = raw_file < module->files.len ? cgu->file_map[raw_file] : raw_file,
                                .line = module->funcs.ptr[gfi].loc.line, .ranges = scan.ranges.ptr + found->first, .nranges = found->count};
    }
    MirTables tables;
    mir_fault_tables_files(arena, module, cgu->files, cgu->nfiles, funcs, count, grown.scopes, grown.nscopes, &tables);
    size_t scount = tables.size / 4 + 2;
    Slots slots = {MS_ARENA_NEW_ARRAY(arena, uint8_t, scount), MS_ARENA_NEW_ARRAY(arena, uint32_t, scount)};
    for (size_t i = 0; i < MIR_TABLE_POINTERS; i++) mark_word(&slots, tables.pointers[i].at, SLOT_SELF, (uint32_t)tables.pointers[i].to);
    for (size_t i = 0; i < tables.npcs; i++) {
      const MirTablePc *pc = &tables.pcs[i];
      if (pc->off == 0) { mark_word(&slots, pc->at, SLOT_FUNC, (uint32_t)pc->func); mark_word(&slots, pc->at + 8, SLOT_SIZE, (uint32_t)pc->func); }
      else mark_word(&slots, pc->at, SLOT_LABEL, pc->off);
    }
    char symbol[64];
    snprintf(symbol, sizeof symbol, "%s%.*s", scan.format == ASM_MACHO ? "_" : "", (int)cgu->table_symbol.len, (const char *)cgu->table_symbol.ptr);
    ms_strbuild_append(out, ms_strbuild_span(&scan.out));
    write_section(scan.format, symbol, out);
    write_blob(&scan, &tables, &slots, scan.order.ptr, symbol, out);
  }
  ms_names_free(&scan.symbols); asm_range_list_free(&scan.ranges); asm_order_list_free(&scan.order); ms_strbuild_free(&scan.out);
  return ok;
}

void link_asm_tables_set(const MsSpan *table_symbols, uint32_t count, MsStrBuild *out) {
  const AsmFormat format = asm_host_format();
  const char *underscore = format == ASM_MACHO ? "_" : "";
  char symbol[40];
  snprintf(symbol, sizeof symbol, "%sms_tables", underscore);
  write_section(format, symbol, out);
  ms_strbuild_printf(out, "\t.long\t%u\n\t.long\t%u\n", TABLES_SET_VERSION, count);
  for (uint32_t i = 0; i < count; i++)
    ms_strbuild_printf(out, "\t.quad\t%s%.*s\n", underscore, (int)table_symbols[i].len, (const char *)table_symbols[i].ptr);
}
