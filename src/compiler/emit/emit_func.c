#include "compiler/emit/emit_cx.h"

#include "base/alloc.h"
#include "base/fatal.h"
#include "compiler/mir/mir_analysis.h"

static void emit_assume_range(EmitCx *cx, MirValue value, int64_t lo, int64_t hi) {
  uint32_t n = cx->next++;
  if (lo != INT64_MIN && hi != INT64_MAX) {
    ms_strbuild_printf(cx->out, "  %%as%ua = icmp sge i64 %%v%u, %lld\n  %%as%ub = icmp sle i64 %%v%u, %lld\n"
                                "  %%as%uc = and i1 %%as%ua, %%as%ub\n  call void @llvm.assume(i1 %%as%uc)\n",
                       n, value, (long long)lo, n, value, (long long)hi, n, n, n, n);
  } else {
    ms_strbuild_printf(cx->out, "  %%as%ua = icmp %s i64 %%v%u, %lld\n  call void @llvm.assume(i1 %%as%ua)\n", n,
                       lo != INT64_MIN ? "sge" : "sle", value, (long long)(lo != INT64_MIN ? lo : hi), n);
  }
}

void emit_entry_assume(EmitCx *cx, MirValue value, uint32_t slot) {
  const MirFunc *func = cx->func;
  if (func->entry == NULL || slot >= func->nentry || func->values.ptr[value] != MIR_INT) return;
  const int64_t lo = func->entry[2 * slot], hi = func->entry[2 * slot + 1];
  if (lo != INT64_MIN || hi != INT64_MAX) emit_assume_range(cx, value, lo, hi);
}

static bool writes_nothing(const MirFunc *f, const uint32_t *uses, uint32_t block) {
  const MirBlockData *b = &f->blocks.ptr[block];
  if (block == 0 || b->params.len != 0 || b->term.kind != MT_BR || b->term.a.nargs != 0 || b->term.a.block == block ||
      f->blocks.ptr[b->term.a.block].params.len != 0) {
    return false;
  }
  for (uint32_t k = 0; k < b->insts.len; k++) {
    const MirInst *inst = &b->insts.ptr[k];
    if (inst->op == MOP_Forget) continue;
    if (inst->op != MOP_Undef || inst->res == MIR_NONE) return false;
    uint32_t forgets = 0;
    for (uint32_t q = k + 1; q < b->insts.len; q++) {
      forgets += b->insts.ptr[q].op == MOP_Forget && b->insts.ptr[q].args[0] == inst->res;
    }
    if (uses[inst->res] != forgets) return false;
  }
  return true;
}

uint32_t emit_block_target(const EmitCx *cx, uint32_t block) {
  for (uint32_t steps = 0; cx->forward != NULL && cx->forward[block] != MIR_NONE && steps < cx->func->blocks.len; steps++) {
    block = cx->forward[block];
  }
  return block;
}

static bool edge_split(const EmitCx *cx, const MirTerm *term, uint32_t index) {
  for (uint32_t earlier = 0; earlier < index; earlier++) {
    if (mir_term_target_const(term, earlier)->block == mir_term_target_const(term, index)->block) return true;
  }
  return term->kind != MT_BR && emit_wide_edge_copies(cx, term, index);
}

static void edge_label(const EmitCx *cx, MsStrBuild *out, const MirTerm *term, uint32_t from, uint32_t index) {
  if (edge_split(cx, term, index)) ms_strbuild_printf(out, "%%t%u_%u", from, index);
  else ms_strbuild_printf(out, "%%b%u", emit_block_target(cx, mir_term_target_const(term, index)->block));
}

static bool emit_terminator(EmitCx *cx, const MirTerm *term, uint32_t from) {
  MsStrBuild *out = cx->out;
  emit_narrow_edges(cx, term, from);
  switch ((MirTermKind)term->kind) {
  case MT_BR:
    if (emit_wide_edge_copies(cx, term, 0)) emit_wide_copy_edge(cx, term, 0);
    ms_strbuild_printf(out, "  br label %%b%u\n", emit_block_target(cx, term->a.block));
    return true;
  case MT_CONDBR:
    ms_strbuild_printf(out, "  br i1 %%v%u, label ", term->value);
    edge_label(cx, out, term, from, 0);
    ms_strbuild_append_text(out, ", label ");
    edge_label(cx, out, term, from, 1);
    {
      const bool first_cold = cx->func->blocks.ptr[term->a.block].cold;
      if (first_cold != cx->func->blocks.ptr[term->b.block].cold) {
        ms_strbuild_printf(out, ", !prof !%d", first_cold ? EMIT_PROF_FIRST_COLD : EMIT_PROF_SECOND_COLD);
      }
    }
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
    uint32_t leaves = term->value == MIR_NONE ? 0 : (uint32_t)emit_value_leaves(cx, term->value).len;
    if (leaves == 0) ms_strbuild_append_text(out, "  ret void\n");
    else if (leaves == 1) ms_strbuild_printf(out, "  ret %s %%v%u\n", emit_value_register_type(cx, term->value), term->value);
    else {
      if (!emit_wide_return(cx, term->value)) emit_leaves_at(cx, term->value, "%sret", false);
      ms_strbuild_append_text(out, "  ret void\n");
    }
    return true;
  }
  case MT_UNREACHABLE:
    ms_strbuild_append_text(out, "  unreachable\n");
    return true;
  case MT_FAULT:
    if (term->fault == MF_POSTED) {
      ms_strbuild_append_text(out, "  call void @msrt_fault_posted() nomerge\n  unreachable\n");
      return true;
    }
    cx->why = "fault with a message";
    return false;
  default:
    cx->why = "terminator";
    return false;
  }
}

static void emit_phis(EmitCx *cx, uint32_t block, const uint32_t *last) {
  const MirFunc *func = cx->func;
  const MirBlockData *data = &func->blocks.ptr[block];
  MsStrBuild *out = cx->out;
  for (uint32_t index = 0; index < data->params.len; index++) {
    MirValue param = data->params.ptr[index].value;
    if (emit_wide_held(cx, param)) continue;
    const bool narrow = cx->narrow != NULL && cx->narrow[param];
    MsSpan leaves = emit_value_leaves(cx, param);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      const char *type = narrow ? "i32" : emit_leaf_type(leaves.ptr[leaf]);
      ms_strbuild_append_text(out, "  ");
      emit_name(cx, out, param, leaf);
      ms_strbuild_printf(out, "%s = phi %s ", narrow ? ".n" : "", type);
      bool first = true;
      for (uint32_t at = cx->into_start[block]; at < cx->into_start[block + 1]; at++) {
        const uint32_t src = cx->into_from[at], edge = cx->into_edge[at];
        const MirTerm *term = &func->blocks.ptr[src].term;
        const MirTarget *target = mir_term_target_const(term, edge);
        ms_strbuild_printf(out, "%s[ ", first ? "" : ", ");
        if (narrow) ms_strbuild_printf(out, "%%nt%u_%u_%u", src, edge, index);
        else emit_name(cx, out, target->args[index], leaf);
        ms_strbuild_append_text(out, ", %");
        if (edge_split(cx, term, edge)) ms_strbuild_printf(out, "t%u_%u", src, edge);
        else emit_label(out, src, last[src]);
        ms_strbuild_append_text(out, " ]");
        first = false;
      }
      ms_strbuild_append_byte(out, '\n');
    }
  }
  for (uint32_t index = 0; cx->narrow != NULL && index < data->params.len; index++) {
    MirValue param = data->params.ptr[index].value;
    if (cx->narrow[param]) ms_strbuild_printf(out, "  %%v%u = zext i32 %%v%u.n to i64\n", param, param);
  }
}

static void emit_block_facts(EmitCx *cx, uint32_t block) {
  const MirFunc *func = cx->func;
  if (func->nfacts == 0) return;
  const MirBlockData *data = &func->blocks.ptr[block];
  for (uint32_t index = 0; index < data->params.len; index++) {
    const MirValue param = data->params.ptr[index].value;
    uint32_t lo = 0, hi = func->nfacts;
    while (lo < hi) {
      const uint32_t mid = (lo + hi) / 2;
      if (func->facts[mid].value < param) lo = mid + 1;
      else hi = mid;
    }
    if (lo < func->nfacts && func->facts[lo].value == param) emit_assume_range(cx, param, func->facts[lo].lo, func->facts[lo].hi);
  }
}

static void flag_is_clear(EmitCx *cx, MsStrBuild *out) {
  const uint32_t n = cx->next++;
  ms_strbuild_printf(out, "  %%uc%u = load i8, ptr %%ubp, !tbaa !%d\n  %%uz%u = icmp eq i8 %%uc%u, 0\n  call void @llvm.assume(i1 %%uz%u)\n", n, EMIT_TBAA_FLAG_TAG, n, n, n);
}

/* Blocks LLVM can already see the flag is clear in: the only way in is the clear edge of a flag test. */
static bool *flag_tested_blocks(MsArena *arena, const EmitCx *cx, const MirFunc *func) {
  bool *tested = MS_ARENA_NEW_ARRAY(arena, bool, func->blocks.len + 1);
  uint32_t *preds = MS_ARENA_NEW_ARRAY(arena, uint32_t, func->blocks.len + 1);
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *block = &func->blocks.ptr[b];
    MirUnwindState state = {.site = MIR_NONE};
    MirValue test = MIR_NONE;
    for (size_t i = 0; i < block->insts.len; i++) {
      if (mir_unwind_step(cx->module, cx->parks, &block->insts.ptr[i], &state)) test = block->insts.ptr[i].res;
    }
    for (uint32_t k = 0; k < mir_term_ntargets(&block->term); k++) preds[mir_term_target_const(&block->term, k)->block]++;
    if (block->term.kind == MT_CONDBR && test != MIR_NONE && block->term.value == test) tested[mir_term_target_const(&block->term, 1)->block] = true;
  }
  for (size_t b = 0; b < func->blocks.len; b++) tested[b] = tested[b] && preds[b] == 1;
  return tested;
}

static bool emit_instruction(EmitCx *cx, const MirInst *inst) {
  bool handled = false;
  bool ok = emit_scalar_op(cx, inst, &handled);
  if (!handled) ok = emit_checked_op(cx, inst, &handled);
  if (!handled) ok = emit_memory_inst(cx, inst, &handled);
  if (!handled) ok = emit_closure_op(cx, inst, &handled);
  if (!handled) ok = emit_iface_op(cx, inst, &handled);
  if (!handled) ok = emit_string_op(cx, inst, &handled);
  if (!handled) ok = emit_list_op(cx, inst, &handled);
  if (!handled) ok = emit_option_op(cx, inst, &handled);
  if (!handled) ok = emit_record_op(cx, inst, &handled);
  if (!handled) ok = emit_data_op(cx, inst, &handled);
  if (!handled) ok = emit_call_op(cx, inst, &handled);
  if (!handled) { cx->why = mir_op_info[inst->op].name; return false; }
  if (!ok) return false;
  int64_t lo = 0, hi = 0;
  if (!mir_sized_result_range(cx->module, cx->func, inst, &lo, &hi)) return true;
  uint32_t n = cx->next++;
  ms_strbuild_printf(cx->out, "  %%l%ua = icmp slt i64 %%v%u, %lld\n  %%l%ub = icmp sgt i64 %%v%u, %lld\n  %%l%us = or i1 %%l%ua, %%l%ub\n",
                     n, inst->res, (long long)lo, n, inst->res, (long long)hi, n, n, n);
  char bad[24];
  emit_text_name(bad, sizeof bad, "l", n, "s", MIR_NONE);
  emit_fault_if(cx, bad, "msrt_post_int_range", NULL, 0);
  return true;
}

static bool emit_block(EmitCx *cx, uint32_t block, size_t *phi_pos, uint32_t *last) {
  const MirBlockData *data = &cx->func->blocks.ptr[block];
  MsStrBuild *module_out = cx->out;
  ms_strbuild_printf(cx->out, "b%u:\n", block);
  emit_wide_start(cx, MIR_NONE);
  if (block == 0) {
    emit_frame_slots(cx);
    for (uint32_t p = 0; p < cx->func->nparams; p++) {
      if (!emit_is_indirect(cx, cx->func->params[p].ty)) continue;
      MirValue val = cx->func->blocks.ptr[0].params.ptr[p].value;
      if (emit_wide_held(cx, val)) continue;
      char from[24];
      emit_register_name(from, sizeof from, "in", val);
      emit_leaves_at(cx, val, from, true);
    }
    for (uint32_t p = 0; p < cx->func->nparams; p++) {
      if (!emit_is_indirect(cx, cx->func->params[p].ty)) emit_entry_assume(cx, cx->func->blocks.ptr[0].params.ptr[p].value, p);
    }
    if (cx->unwind_byte) emit_unwinding_address(cx);
    emit_debug_params(cx);
  } else {
    phi_pos[block] = data->params.len > 0 ? ms_strbuild_length(cx->out) : SIZE_MAX;
    emit_block_facts(cx, block);
  }
  MsStrBuild text = ms_strbuild_new(), piece = ms_strbuild_new();
  bool ok = true;
  cx->cur_block = block;
  cx->cur_part = 0;
  MirUnwindState flag = {.pending = cx->unwind_entry == NULL || cx->unwind_entry[block], .site = MIR_NONE};
  bool seen = cx->unwind_entry != NULL && cx->flag_tested[block]; /* LLVM knows the flag is clear here without being told */
  for (uint32_t index = 0; ok && index <= data->insts.len; index++) {
    const bool last_one = index == data->insts.len;
    const MirInst *inst = last_one ? NULL : &data->insts.ptr[index];
    emit_wide_start(cx, last_one ? MIR_NONE : inst->res);
    ms_strbuild_clear(&piece);
    cx->out = &piece;
    cx->cur_index = index;
    if (last_one) {
      /* The same fact where the function returns: once inlined, it stands right before the caller's test. */
      if (data->term.kind == MT_RET && !flag.pending && !flag.faulted && !seen) flag_is_clear(cx, &piece);
      ok = emit_terminator(cx, &data->term, block);
      for (uint32_t i = 0; ok && i < mir_term_ntargets(&data->term); i++) {
        if (edge_split(cx, &data->term, i)) {
          ms_strbuild_printf(&piece, "t%u_%u:\n", block, i);
          if (emit_wide_edge_copies(cx, &data->term, i)) emit_wide_copy_edge(cx, &data->term, i);
          ms_strbuild_printf(&piece, "  br label %%b%u\n",
                             emit_block_target(cx, mir_term_target_const(&data->term, i)->block));
        }
      }
    } else {
      /* Normal code runs with the unwinding flag clear. Saying so before a call lets LLVM, once it has inlined
       * the callee, skip the test after it on every path that posted no fault. Only a callee that can park has such a test. */
      if (inst->op == MOP_Call && inst->imm.tag == MI_FUNC && cx->parks[inst->imm.a] && !flag.pending && !flag.faulted && !seen) flag_is_clear(cx, &piece);
      if (mir_op_is_call(inst->op)) seen = false;
      (void)mir_unwind_step(cx->module, cx->parks, inst, &flag);
      ok = emit_instruction(cx, inst);
      if (ok) {
        emit_wide_store(cx, inst->res);
        if (cx->npoison != 0) {
          uint32_t lo = 0, hi = cx->npoison;
          while (lo < hi) {
            const uint32_t mid = lo + (hi - lo) / 2;
            const EmitPoison *f = &cx->poison[mid];
            if (f->block < block || (f->block == block && f->index < index)) lo = mid + 1;
            else hi = mid;
          }
          for (uint32_t at = lo; at < cx->npoison && cx->poison[at].block == block && cx->poison[at].index == index; at++) {
            ms_strbuild_printf(&piece, "  call void @llvm.memset.p0.i64(ptr %%cell%u, i8 -35, i64 %u, i1 true)\n",
                               cx->poison[at].cell, cx->poison[at].bytes);
          }
        }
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
  if (ok) ms_strbuild_append(module_out, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  ms_strbuild_free(&piece);
  return ok;
}

static void write_sig(EmitCx *cx, uint32_t index, bool define, uint32_t subprogram) {
  const MirFunc *func = &cx->module->funcs.ptr[index];
  MsStrBuild *out = cx->out;
  bool exported = func->linkage == ML_EXPORT || cx->module->entry == index;
  MsSpan result = emit_leaves(cx, func->ret);
  const char *linkage = cx->avail ? (exported ? "available_externally " : "available_externally hidden ")
                                  : (exported ? "" : (define && !cx->multi ? "internal " : "hidden "));
  ms_strbuild_printf(out, "%s %s%s ", define ? "define" : "declare", linkage,
                     result.len == 1 ? emit_leaf_type(result.ptr[0]) : "void");
  emit_function_symbol(cx, index);
  ms_strbuild_append_byte(out, '(');
  bool first = true;
  if (result.len > 1) {
    ms_strbuild_append_text(out, define ? "ptr %sret" : "ptr");
    first = false;
  }
  for (uint32_t p = 0; p < func->nparams; p++) {
    if (emit_is_indirect(cx, func->params[p].ty)) {
      ms_strbuild_printf(out, "%sptr nonnull readonly nocapture align 8 dereferenceable(%u)", first ? "" : ", ",
                         emit_slot_bytes(cx, func->params[p].ty));
      if (define) ms_strbuild_printf(out, " %%in%u", func->blocks.ptr[0].params.ptr[p].value);
      first = false;
      continue;
    }
    MsSpan leaves = emit_leaves(cx, func->params[p].ty);
    for (uint32_t leaf = 0; leaf < leaves.len; leaf++) {
      ms_strbuild_printf(out, "%s%s", first ? "" : ", ", emit_leaf_type(leaves.ptr[leaf]));
      if (define) {
        ms_strbuild_append_byte(out, ' ');
        emit_name(cx, out, func->blocks.ptr[0].params.ptr[p].value, leaf);
      }
      first = false;
    }
  }
  if (!define) {
    ms_strbuild_append_text(out, ") nounwind");
    if (cx->pure) ms_strbuild_append_text(out, " willreturn nofree nosync memory(none)");
    ms_strbuild_append_byte(out, '\n');
    return;
  }
  ms_strbuild_append_text(out, func->inline_hint == MINL_NEVER    ? ") nounwind noinline"
                               : func->inline_hint == MINL_ALWAYS ? ") nounwind alwaysinline"
                                                                  : ") nounwind");
  if (emit_host_windows()) ms_strbuild_append_text(out, " uwtable");
  ms_strbuild_append_text(out, " \"frame-pointer\"=\"non-leaf\" \"disable-tail-calls\"=\"true\"");
  if (cx->pure) ms_strbuild_append_text(out, " willreturn nofree nosync memory(none)");
  if (cx->debug != NULL) ms_strbuild_printf(out, " !dbg !%u", subprogram);
  ms_strbuild_append_text(out, " {\n");
}

void emit_function_decl(EmitCx *cx, uint32_t index) { write_sig(cx, index, false, 0); }

bool emit_function(EmitCx *cx, uint32_t index) {
  const MirFunc *func = cx->func;
  if (!mir_func_emit_ok(cx->layouts, func, &cx->why)) return false;
  MsArena scratch = {0};
  cx->arena = &scratch;
  size_t *phi_pos = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, size_t, func->blocks.len + 1);
  for (size_t b = 0; b <= func->blocks.len; b++) phi_pos[b] = SIZE_MAX;
  uint32_t *last = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, func->blocks.len + 1);
  cx->borrowed = mir_framed_iface_borrows(&scratch, cx->module, func);
  bool *is_iconst = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
  bool *is_opt_none = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
  int64_t *iconst = MS_ARENA_NEW_ARRAY(&scratch, int64_t, func->values.len + 1);
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t at = 0; at < data->insts.len; at++) {
      const MirInst *inst = &data->insts.ptr[at];
      if (inst->op == MOP_IConst && inst->res != MIR_NONE) {
        is_iconst[inst->res] = true;
        iconst[inst->res] = inst->imm.i;
      }
      if (inst->op == MOP_OptNone && inst->res != MIR_NONE && mir_opt_has_flag(cx->layouts, emit_value_type(cx, inst->res))) {
        is_opt_none[inst->res] = true;
      }
      if (inst->op == MOP_CallRt && inst->res != MIR_NONE && inst->imm.tag == MI_EXT &&
          cx->module->externs.ptr[inst->imm.a].role == MR_UNWINDING) {
        cx->unwind_byte = true;
      }
    }
  }
  /* Drop glue and unwind-only functions can be entered with the flag set. */
  cx->unwind_entry = cx->unwind_byte && !func->glue && !func->raw_scratch && cx->parks[index] ? mir_unwind_entries(&scratch, cx->module, cx->parks, func) : NULL;
  cx->flag_tested = cx->unwind_entry ? flag_tested_blocks(&scratch, cx, func) : NULL;
  cx->is_iconst = is_iconst;
  cx->is_opt_none = is_opt_none;
  cx->iconst = iconst;
  const uint32_t *uses = mir_use_counts(&scratch, func);
  MirBlock *forward = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirBlock, func->blocks.len + 1);
  for (uint32_t b = 0; b < func->blocks.len; b++) forward[b] = writes_nothing(func, uses, b) ? func->blocks.ptr[b].term.a.block : MIR_NONE;
  cx->forward = forward;
  const uint32_t blocks = (uint32_t)func->blocks.len;
  uint32_t *start = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, (size_t)blocks + 2);
  for (uint32_t s = 0; s < blocks; s++) {
    const MirTerm *t = &func->blocks.ptr[s].term;
    for (uint32_t e = 0; e < mir_term_ntargets(t); e++) start[mir_term_target_const(t, e)->block + 1]++;
  }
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
  const bool *held = emit_wide_plan(cx, &scratch);
  emit_plan_narrow(cx, &scratch);
  cx->pool = emit_slot_pool(&scratch, cx, held);
  emit_wide_alias(cx);
  cx->body_line = cx->debug != NULL ? mir_func_body_line(func) : 0;
  uint32_t subprogram = cx->debug != NULL ? emit_debug_subprogram(cx, index) : 0;
  MsStrBuild *module_out = cx->out, body = ms_strbuild_new();
  cx->out = &body;
  bool ok = true;
  for (uint32_t block = 0; ok && block < func->blocks.len; block++) {
    ok = cx->forward[block] != MIR_NONE || emit_block(cx, block, phi_pos, last);
  }
  if (ok) {
    bool any_phi = false;
    for (uint32_t b = 1; b < func->blocks.len && !any_phi; b++) any_phi = phi_pos[b] != SIZE_MAX;
    if (any_phi) {
      MsStrBuild spliced = ms_strbuild_new();
      const MsSpan raw = ms_strbuild_span(&body);
      size_t cursor = 0;
      cx->out = &spliced;
      for (uint32_t b = 1; b < func->blocks.len; b++) {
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
    emit_forward_copies(&body);
    emit_drop_dead_definitions(&body);
    write_sig(cx, index, true, subprogram);
    ms_strbuild_append(module_out, ms_strbuild_span(&body));
    ms_strbuild_append_text(module_out, "}\n\n");
  } else {
    cx->out = module_out;
  }
  ms_strbuild_free(&body);
  ms_arena_free(&scratch);
  cx->arena = NULL;
  cx->borrowed = cx->is_iconst = cx->is_opt_none = cx->narrow = cx->low = NULL;
  cx->forward = NULL;
  cx->into_start = cx->into_from = cx->into_edge = cx->pool = cx->cell_bytes = NULL;
  cx->iconst = NULL;
  cx->poison = NULL;
  cx->unwind_byte = false;
  cx->unwind_entry = cx->flag_tested = NULL;
  cx->ncells = cx->npoison = 0;
  emit_wide_end(cx);
  return ok;
}
