/* compiler/verify/verify_lean_loop.c: symbolic Lean 4 lifting for counted loops (`runLoop`)
 * and early-exit counted loops (`runLoopBreak`), including step != 1, multi-accumulator, and
 * collection-length header expressions. */
#include "compiler/verify/verify_internal.h"

#include <stdio.h>

static bool is_outer_hdr(const LoopFrame *stack, uint32_t depth, uint32_t blk) {
  for (uint32_t d = 0; d < depth; d++) {
    if (stack[d].hdr == blk) return true;
  }
  return false;
}

static bool can_reach_block(const MirFunc *fn, uint32_t start, uint32_t target,
                            const LoopFrame *outer_stack, uint32_t outer_depth, MsArena *arena) {
  const size_t nb = fn->blocks.len;
  uint8_t *vis = MS_ARENA_NEW_ARRAY(arena, uint8_t, nb);
  uint32_t *q = MS_ARENA_NEW_ARRAY(arena, uint32_t, nb);
  size_t qh = 0, qt = 0;
  if (start < nb && !is_outer_hdr(outer_stack, outer_depth, start)) { vis[start] = 1; q[qt++] = start; }
  while (qh < qt) {
    const uint32_t b = q[qh++];
    if (b == target) return true;
    const MirTerm *t = &fn->blocks.ptr[b].term;
    uint32_t succs[2];
    uint32_t ns = 0;
    if (t->kind == MT_BR) { succs[ns++] = t->a.block; }
    else if (t->kind == MT_CONDBR) { succs[ns++] = t->a.block; succs[ns++] = t->b.block; }
    for (uint32_t i = 0; i < ns; i++) {
      if (succs[i] == target) return true;
      if (succs[i] < nb && !vis[succs[i]] && !is_outer_hdr(outer_stack, outer_depth, succs[i])) {
        vis[succs[i]] = 1;
        q[qt++] = succs[i];
      }
    }
    if (t->kind == MT_SWITCH) {
      if (t->b.block == target) return true;
      if (t->b.block < nb && !vis[t->b.block] && !is_outer_hdr(outer_stack, outer_depth, t->b.block)) {
        vis[t->b.block] = 1;
        q[qt++] = t->b.block;
      }
      for (uint32_t ci = 0; ci < t->ncases; ci++) {
        const uint32_t dst = t->cases[ci].target.block;
        if (dst == target) return true;
        if (dst < nb && !vis[dst] && !is_outer_hdr(outer_stack, outer_depth, dst)) {
          vis[dst] = 1;
          q[qt++] = dst;
        }
      }
    }
  }
  return false;
}

static bool body_has_early_return(const MirModule *m, const MirFunc *fn, uint32_t body_blk, uint32_t hdr_id,
                                  MsArena *arena) {
  const size_t nb = fn->blocks.len;
  const uint32_t nvals = (uint32_t)fn->values.len;
  uint8_t *is_unw = MS_ARENA_NEW_ARRAY(arena, uint8_t, nvals + 1);
  uint8_t *is_undef = MS_ARENA_NEW_ARRAY(arena, uint8_t, nvals + 1);
  for (size_t bi = 0; bi < nb; bi++) {
    const MirBlockData *blk = &fn->blocks.ptr[bi];
    for (size_t ii = 0; ii < blk->insts.len; ii++) {
      const MirInst *in = &blk->insts.ptr[ii];
      if (in->res == MIR_NONE || in->res >= nvals) continue;
      if (in->op == MOP_FaultSite ||
          (mir_call_ext(in) &&
           (ms_span_is_text(ms_names_span(&m->names, m->externs.ptr[in->imm.a].name), "msrt_unwinding") ||
            ms_span_is_text(ms_names_span(&m->names, m->externs.ptr[in->imm.a].name), "msrt_fault_posted")))) {
        is_unw[in->res] = 1;
      } else if (in->op == MOP_Const && mir_const_is_undef(in)) {
        is_undef[in->res] = 1;
      }
    }
  }
  uint8_t *vis = MS_ARENA_NEW_ARRAY(arena, uint8_t, nb);
  uint32_t *q = MS_ARENA_NEW_ARRAY(arena, uint32_t, nb);
  size_t qh = 0, qt = 0;
  if (body_blk < nb && body_blk != hdr_id) { vis[body_blk] = 1; q[qt++] = body_blk; }
  while (qh < qt) {
    const uint32_t b = q[qh++];
    const MirBlockData *blk = &fn->blocks.ptr[b];
    if (blk->cold) continue;
    const MirTerm *t = &blk->term;
    if (t->kind == MT_RET) {
      if (t->value != MIR_NONE && t->value < nvals && is_undef[t->value] != 0) continue;
      return true;
    }
    uint32_t succs[2];
    uint32_t ns = 0;
    if (t->kind == MT_BR) {
      succs[ns++] = t->a.block;
    } else if (t->kind == MT_CONDBR) {
      if (t->value < nvals && is_unw[t->value] != 0) {
        succs[ns++] = t->b.block;
      } else {
        succs[ns++] = t->a.block;
        succs[ns++] = t->b.block;
      }
    }
    for (uint32_t i = 0; i < ns; i++) {
      if (succs[i] < nb && succs[i] != hdr_id && !vis[succs[i]]) {
        vis[succs[i]] = 1;
        q[qt++] = succs[i];
      }
    }
    if (t->kind == MT_SWITCH) {
      if (t->b.block < nb && t->b.block != hdr_id && !vis[t->b.block]) {
        vis[t->b.block] = 1;
        q[qt++] = t->b.block;
      }
      for (uint32_t ci = 0; ci < t->ncases; ci++) {
        const uint32_t dst = t->cases[ci].target.block;
        if (dst < nb && dst != hdr_id && !vis[dst]) {
          vis[dst] = 1;
          q[qt++] = dst;
        }
      }
    }
  }
  return false;
}

static bool push_callees(const MirModule *m, const MsVerifyCallEdge *const *extra_edges, size_t node,
                         size_t target, uint32_t gen, uint32_t *seen, uint32_t *stack, size_t *sp) {
  const size_t nf = m->funcs.len;
  const MirFunc *fn = &m->funcs.ptr[node];
  for (size_t bi = 0; bi < fn->blocks.len; bi++) {
    const MirBlockData *blk = &fn->blocks.ptr[bi];
    for (size_t ii = 0; ii < blk->insts.len; ii++) {
      const MirInst *in = &blk->insts.ptr[ii];
      if (mir_call_fn(in) && in->imm.a < nf) {
        if (in->imm.a == target) return true;
        if (seen[in->imm.a] != gen) { seen[in->imm.a] = gen; stack[(*sp)++] = in->imm.a; }
      }
    }
  }
  for (const MsVerifyCallEdge *e = extra_edges[node]; e != NULL; e = e->next) {
    if (e->callee < nf) {
      if (e->callee == target) return true;
      if (seen[e->callee] != gen) { seen[e->callee] = gen; stack[(*sp)++] = e->callee; }
    }
  }
  return false;
}

void ms_verify_mark_call_cycles(const MirModule *m, const MsVerifyCallEdge *const *extra_edges,
                                MsVerifyFuncInfo *info) {
  const size_t nf = m->funcs.len;
  if (nf == 0) return;
  MsArena scratch = ms_arena_new();
  uint32_t *seen = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, nf + 1);
  uint32_t *stack = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, nf + 1);
  for (size_t start = 0; start < nf; start++) {
    const uint32_t gen = (uint32_t)start + 1u;
    size_t sp = 0;
    bool cyclic = push_callees(m, extra_edges, start, start, gen, seen, stack, &sp);
    while (!cyclic && sp > 0) {
      cyclic = push_callees(m, extra_edges, stack[--sp], start, gen, seen, stack, &sp);
    }
    if (cyclic) {
      info[start].has_loops = true;
      info[start].counted_loop = false;
    }
  }
  ms_arena_free(&scratch);
}

void ms_verify_collect_loop_headers(const MirFunc *fn, uint8_t *is_loop_hdr) {
  if (fn->blocks.len == 0) return;
  MsArena tmp = ms_arena_new();
  MirBlock *rpo = NULL;
  const uint32_t nrpo = mir_rpo(&tmp, fn, &rpo);
  const MirPreds preds = mir_preds(&tmp, fn);
  const MirDomTree dom = mir_dom_tree(&tmp, fn, rpo, nrpo, mir_dominators(&tmp, fn, rpo, nrpo, &preds));
  for (uint32_t bi = 0; bi < fn->blocks.len; bi++) {
    const MirBlockData *blk = &fn->blocks.ptr[bi];
    for (uint32_t ti = 0; ti < mir_term_ntargets(&blk->term); ti++) {
      const MirBlock dst = mir_term_target_const(&blk->term, ti)->block;
      if (dst < fn->blocks.len && mir_tree_dominates(&dom, dst, bi)) is_loop_hdr[dst] = 1;
    }
  }
  ms_arena_free(&tmp);
}

static bool is_counted_int_ty(const MirModule *m, MirTy ty) {
  const MirTyKind pk = (MirTyKind)mir_ty_data(m, mir_ty_unscoped(ty))->kind;
  return pk == MK_INT || pk == MK_UINT64 || pk == MK_INT32 || pk == MK_UINT32 ||
         pk == MK_INT16 || pk == MK_UINT16 || pk == MK_INT8 || pk == MK_UINT8;
}

static MirValue strip_loop_clone(const MirInst *const *defs, uint32_t nvals, MirValue v) {
  for (uint32_t steps = 0; steps < nvals && v < nvals && defs[v] != NULL; steps++) {
    if (defs[v]->op == MOP_Clone && defs[v]->nargs >= 1 && defs[v]->args[0] != v) {
      v = defs[v]->args[0];
      continue;
    }
    break;
  }
  return v;
}

static MirValue strip_ptr_fields(const MirInst *const *defs, uint32_t nvals, MirValue base) {
  for (uint32_t s = 0; s < nvals && base < nvals && defs[base] != NULL &&
                       (defs[base]->op == MOP_PtrField || defs[base]->op == MOP_PtrAdd ||
                        defs[base]->op == MOP_Conv || defs[base]->op == MOP_PtrOf) &&
                       defs[base]->nargs >= 1 && defs[base]->args[0] != base;
       s++) {
    base = defs[base]->args[0];
  }
  return base;
}

static bool loop_const_i64(const MirModule *m, const MirFunc *fn, const MirInst *const *defs, uint32_t nvals,
                           MirValue v, int64_t *out) {
  v = strip_loop_clone(defs, nvals, v);
  if (v >= nvals || defs[v] == NULL) return false;
  const MirInst *d = defs[v];
  if (d->op == MOP_Const && d->imm.tag == MI_INT && d->imm.a == 0) {
    if (mir_ty_data(m, mir_ty_unscoped(mir_value_ty(fn, v)))->kind == MK_UINT64 && d->imm.i < 0) return false;
    *out = d->imm.i;
    return true;
  }
  return false;
}

static bool value_advances_counter(const MirModule *m, const MirFunc *fn, const MirInst *const *defs, uint32_t nvals,
                                   const uint8_t *in_loop, uint32_t hdr_id, MirValue ctr,
                                   MirValue next_v, bool asc, uint8_t *vis) {
  next_v = strip_loop_clone(defs, nvals, next_v);
  if (next_v >= nvals || vis[next_v] != 0) return false;
  vis[next_v] = 1;
  bool ok = false;
  const MirInst *d = defs[next_v];
  if (d == NULL) {
    /* Allow a merge-block parameter inside the loop when every in-loop incoming edge advances `ctr`. */
    for (uint32_t bi = 0; bi < fn->blocks.len; bi++) {
      if (bi == hdr_id || in_loop[bi] == 0) continue;
      const MirBlockData *blk = &fn->blocks.ptr[bi];
      for (uint32_t pi = 0; pi < blk->params.len; pi++) {
        if (blk->params.ptr[pi].value != next_v) continue;
        bool any = false, all_ok = true;
        for (uint32_t si = 0; all_ok && si < fn->blocks.len; si++) {
          if (in_loop[si] == 0) continue;
          const MirTerm *t = &fn->blocks.ptr[si].term;
          for (uint32_t ti = 0; all_ok && ti < mir_term_ntargets(t); ti++) {
            const MirTarget *tg = mir_term_target_const(t, ti);
            if (tg->block != bi) continue;
            if (pi >= tg->nargs) { all_ok = false; break; }
            any = true;
            if (!value_advances_counter(m, fn, defs, nvals, in_loop, hdr_id, ctr, tg->args[pi], asc, vis)) {
              all_ok = false;
            }
          }
        }
        vis[next_v] = 0;
        return any && all_ok;
      }
    }
    vis[next_v] = 0;
    return false;
  }
  if (d->op == MOP_Select && d->nargs >= 3) {
    ok = value_advances_counter(m, fn, defs, nvals, in_loop, hdr_id, ctr, d->args[1], asc, vis) &&
         value_advances_counter(m, fn, defs, nvals, in_loop, hdr_id, ctr, d->args[2], asc, vis);
    vis[next_v] = 0;
    return ok;
  }
  const bool is_add = d->op == MOP_Chk && (d->imm.a == MIC_IADD || d->imm.a == MIC_UADD);
  const bool is_sub = d->op == MOP_Chk && (d->imm.a == MIC_ISUB || d->imm.a == MIC_USUB);
  if ((is_add || is_sub) && d->nargs >= 2) {
    const MirValue a0 = strip_loop_clone(defs, nvals, d->args[0]);
    const MirValue a1 = strip_loop_clone(defs, nvals, d->args[1]);
    int64_t step = 0;
    if (is_add) {
      if (a0 == ctr && loop_const_i64(m, fn, defs, nvals, a1, &step)) ok = asc ? step > 0 : step < 0;
      else if (a1 == ctr && loop_const_i64(m, fn, defs, nvals, a0, &step)) ok = asc ? step > 0 : step < 0;
    } else if (a0 == ctr && loop_const_i64(m, fn, defs, nvals, a1, &step)) {
      ok = asc ? step < 0 : step > 0;
    }
  }
  vis[next_v] = 0;
  return ok;
}

bool ms_verify_is_counted_loop_header(const MirModule *m, const MirFunc *fn, const MirDomTree *dom,
                                      const MirPreds *preds, const MirInst *const *defs, uint32_t hdr_id) {
  const size_t nb = fn->blocks.len;
  const uint32_t nvals = (uint32_t)fn->values.len;
  if (hdr_id >= nb) return false;
  const MirBlockData *hdr = &fn->blocks.ptr[hdr_id];
  if (hdr->params.len == 0 || hdr->term.kind != MT_CONDBR) return false;

  /* Find the header comparison (handling an optional leading msrt_unwinding check block). */
  const MirBlockData *cond_blk = hdr;
  const MirInst *cond_cmp = NULL;
  if (hdr->term.value < nvals && defs[hdr->term.value] != NULL && defs[hdr->term.value]->op == MOP_Cmp) {
    cond_cmp = defs[hdr->term.value];
  } else if (hdr->term.value < nvals && defs[hdr->term.value] != NULL) {
    const MirInst *ui = defs[hdr->term.value];
    const bool is_unw = ui->op == MOP_FaultSite ||
                        (mir_call_ext(ui) &&
                         ms_span_is_text(ms_names_span(&m->names, m->externs.ptr[ui->imm.a].name), "msrt_unwinding"));
    if (is_unw && hdr->term.b.block < nb && hdr->term.b.nargs == 0) {
      const MirBlockData *nxt = &fn->blocks.ptr[hdr->term.b.block];
      if (nxt->params.len == 0 && nxt->term.kind == MT_CONDBR && nxt->term.value < nvals &&
          defs[nxt->term.value] != NULL && defs[nxt->term.value]->op == MOP_Cmp) {
        cond_blk = nxt;
        cond_cmp = defs[nxt->term.value];
      }
    }
  }
  if (cond_cmp == NULL || cond_cmp->nargs < 2) return false;

  /* Collect the natural loop body of `hdr_id` via reverse walk from all back-edge sources. */
  MsArena tmp = ms_arena_new();
  uint8_t *in_loop = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, nb + 1);
  uint32_t *q = MS_ARENA_NEW_ARRAY(&tmp, uint32_t, nb + 1);
  size_t qh = 0, qt = 0;
  in_loop[hdr_id] = 1;
  bool any_backedge = false;
  for (uint32_t bi = 0; bi < nb; bi++) {
    if (!mir_tree_dominates(dom, hdr_id, bi)) continue;
    const MirTerm *t = &fn->blocks.ptr[bi].term;
    for (uint32_t ti = 0; ti < mir_term_ntargets(t); ti++) {
      if (mir_term_target_const(t, ti)->block == hdr_id) {
        any_backedge = true;
        if (in_loop[bi] == 0) { in_loop[bi] = 1; q[qt++] = bi; }
      }
    }
  }
  if (!any_backedge) { ms_arena_free(&tmp); return false; }
  while (qh < qt) {
    const uint32_t b = q[qh++];
    const uint32_t np = mir_preds_count(preds, b);
    for (uint32_t pi = 0; pi < np; pi++) {
      const uint32_t p = mir_pred(preds, b, pi);
      if (p < nb && in_loop[p] == 0 && mir_tree_dominates(dom, hdr_id, p)) {
        in_loop[p] = 1;
        q[qt++] = p;
      }
    }
  }

  const uint32_t t_blk = cond_blk->term.a.block, f_blk = cond_blk->term.b.block;
  const bool t_in = t_blk < nb && in_loop[t_blk] != 0;
  const bool f_in = f_blk < nb && in_loop[f_blk] != 0;
  if (t_in == f_in) { ms_arena_free(&tmp); return false; }
  const bool neg_cond = !t_in;

  uint32_t ctr_idx = (uint32_t)hdr->params.len;
  const MirValue cmp_lhs = strip_loop_clone(defs, nvals, cond_cmp->args[0]);
  for (uint32_t i = 0; i < hdr->params.len; i++) {
    const MirValue pv = hdr->params.ptr[i].value;
    if (pv == cmp_lhs && is_counted_int_ty(m, mir_value_ty(fn, pv))) {
      ctr_idx = i;
      break;
    }
  }
  if (ctr_idx == hdr->params.len) { ms_arena_free(&tmp); return false; }

  /* Reject bounds that depend on any header parameter or any slot mutated inside the loop. */
  uint8_t *slot_mut = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, nvals + 1);
  for (uint32_t bi = 0; bi < nb; bi++) {
    if (in_loop[bi] == 0) continue;
    const MirBlockData *blk = &fn->blocks.ptr[bi];
    for (size_t ii = 0; ii < blk->insts.len; ii++) {
      const MirInst *in = &blk->insts.ptr[ii];
      if ((in->op == MOP_Store || in->op == MOP_MemCopy) && in->nargs >= 1 && in->args[0] < nvals) {
        const MirValue base = strip_ptr_fields(defs, nvals, in->args[0]);
        if (base < nvals) slot_mut[base] = 1;
        if (in->op == MOP_Store && in->nargs >= 2 && in->args[1] < nvals) {
          const MirValue val_base = strip_ptr_fields(defs, nvals, in->args[1]);
          if (val_base < nvals) slot_mut[val_base] = 1;
        }
      } else if (in->op == MOP_Call) {
        for (uint32_t ai = 0; ai < in->nargs; ai++) {
          if (in->args[ai] >= nvals) continue;
          const MirValue base = strip_ptr_fields(defs, nvals, in->args[ai]);
          if (base < nvals) slot_mut[base] = 1;
        }
      }
    }
  }
  uint8_t *hdr_dep = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, nvals + 1);
  for (uint32_t i = 0; i < hdr->params.len; i++) {
    if (hdr->params.ptr[i].value < nvals) hdr_dep[hdr->params.ptr[i].value] = 1;
  }
  for (uint32_t pass = 0; pass < 2; pass++) {
    const MirBlockData *blk = pass == 0 ? hdr : cond_blk;
    if (pass == 1 && cond_blk == hdr) break;
    for (size_t ii = 0; ii < blk->insts.len; ii++) {
      const MirInst *in = &blk->insts.ptr[ii];
      if (in->res == MIR_NONE || in->res >= nvals) continue;
      if (in->op == MOP_Load && in->nargs >= 1 && in->args[0] < nvals) {
        const MirValue base = strip_ptr_fields(defs, nvals, in->args[0]);
        if (base < nvals && slot_mut[base] != 0) hdr_dep[in->res] = 1;
      }
      for (uint32_t ai = 0; ai < in->nargs; ai++) {
        if (in->args[ai] < nvals && hdr_dep[in->args[ai]] != 0) hdr_dep[in->res] = 1;
      }
    }
  }
  if (cond_cmp->args[1] >= nvals || hdr_dep[cond_cmp->args[1]] != 0) {
    ms_arena_free(&tmp);
    return false;
  }

  const MirCc cc = (MirCc)cond_cmp->imm.a;
  const bool asc = (!neg_cond && (cc == MCC_LT || cc == MCC_LE || cc == MCC_ULT || cc == MCC_ULE)) ||
                   (neg_cond && (cc == MCC_GE || cc == MCC_GT || cc == MCC_UGE || cc == MCC_UGT));
  const bool desc = (!neg_cond && (cc == MCC_GT || cc == MCC_GE || cc == MCC_UGT || cc == MCC_UGE)) ||
                    (neg_cond && (cc == MCC_LE || cc == MCC_LT || cc == MCC_ULE || cc == MCC_ULT));
  if (!asc && !desc) { ms_arena_free(&tmp); return false; }

  /* Every back-edge to `hdr_id` must strictly advance the induction variable toward the bound. */
  const MirValue ctr_val = hdr->params.ptr[ctr_idx].value;
  uint8_t *vis = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, nvals + 1);
  bool ok = true;
  for (uint32_t bi = 0; ok && bi < nb; bi++) {
    if (in_loop[bi] == 0) continue;
    const MirTerm *t = &fn->blocks.ptr[bi].term;
    for (uint32_t ti = 0; ok && ti < mir_term_ntargets(t); ti++) {
      const MirTarget *tg = mir_term_target_const(t, ti);
      if (tg->block != hdr_id) continue;
      if (ctr_idx >= tg->nargs ||
          !value_advances_counter(m, fn, defs, nvals, in_loop, hdr_id, ctr_val, tg->args[ctr_idx], asc, vis)) {
        ok = false;
      }
    }
  }
  ms_arena_free(&tmp);
  return ok;
}

bool ms_verify_lift_note_slot_mut(LiftCx *c, uint32_t slot_id, bool is_early_ret_blk) {
  if (c->loop_depth == 0) return true;
  LoopFrame *top = &c->loop_stack[c->loop_depth - 1];
  if (is_early_ret_blk && top->early_ret) return true;
  for (uint32_t d = c->loop_depth; d > 0; d--) {
    LoopFrame *f = &c->loop_stack[d - 1];
    if (slot_id >= f->pre_nslots) break;
    bool promoted = false;
    for (uint32_t j = 0; j < f->nmut_slots; j++) {
      if (f->mut_slots[j] == slot_id) { promoted = true; break; }
    }
    if (!promoted) {
      if (!ms_verify_is_liftable_ty(c->m, c->slot_tys[slot_id])) return false;
      f->mut_seen[slot_id] = 1;
      f->mut_seen_any = true;
    }
  }
  return true;
}

static void emit_tuple_types(const MirModule *m, const MirTy *tys, uint32_t n, uint32_t idx, MsStrBuild *out) {
  if (idx + 1 == n) {
    ms_verify_emit_lean_type(m, tys[idx], out);
    return;
  }
  ms_verify_emit_lean_type(m, tys[idx], out);
  ms_strbuild_append_text(out, " × ");
  if (idx + 2 < n) ms_strbuild_append_byte(out, '(');
  emit_tuple_types(m, tys, n, idx + 1, out);
  if (idx + 2 < n) ms_strbuild_append_byte(out, ')');
}

static void emit_tuple_exprs(const MsSpan *elems, uint32_t n, uint32_t idx, MsStrBuild *out) {
  if (idx + 1 == n) {
    ms_strbuild_append(out, elems[idx]);
    return;
  }
  ms_strbuild_append_byte(out, '(');
  ms_strbuild_append(out, elems[idx]);
  ms_strbuild_append_text(out, ", ");
  emit_tuple_exprs(elems, n, idx + 1, out);
  ms_strbuild_append_byte(out, ')');
}

static void emit_tuple_pat(uint32_t base_tmp, uint32_t n, uint32_t idx, MsStrBuild *out) {
  if (idx + 1 == n) {
    ms_strbuild_printf(out, "lv_%u_%u", base_tmp, idx);
    return;
  }
  ms_strbuild_printf(out, "(lv_%u_%u, ", base_tmp, idx);
  emit_tuple_pat(base_tmp, n, idx + 1, out);
  ms_strbuild_append_byte(out, ')');
}

static MsSpan make_proj_expr(LiftCx *c, uint32_t depth, uint32_t total, uint32_t idx) {
  MsStrBuild proj = ms_strbuild_new();
  ms_strbuild_printf(&proj, "lp_%u", depth);
  if (total > 1) {
    for (uint32_t d = 0; d < idx; d++) ms_strbuild_append_text(&proj, ".2");
    if (idx + 1 < total) ms_strbuild_append_text(&proj, ".1");
  }
  return ms_verify_lift_copy_sb(c, &proj);
}

void ms_verify_lift_loop_backedge(LiftCx *c, const MirTarget *edge, uint32_t indent, MsStrBuild *out) {
  if (c->loop_depth == 0) { c->failed = true; return; }
  const LoopFrame *frame = &c->loop_stack[c->loop_depth - 1];
  const MirBlockData *hdr = &c->fn->blocks.ptr[frame->hdr];
  if (edge->nargs != hdr->params.len) { c->failed = true; return; }
  const uint32_t total = edge->nargs + frame->nmut_slots;
  MsSpan *nexts = MS_ARENA_NEW_ARRAY(&c->scratch, MsSpan, total);
  for (uint32_t i = 0; i < edge->nargs; i++) nexts[i] = ms_verify_lift_val_expr(c, edge->args[i]);
  for (uint32_t j = 0; j < frame->nmut_slots; j++) nexts[edge->nargs + j] = c->slot_exprs[frame->mut_slots[j]];
  ms_verify_lift_indent(out, indent);
  if (frame->early_ret) ms_strbuild_append_text(out, "return (.inr ");
  else ms_strbuild_append_text(out, "return ");
  emit_tuple_exprs(nexts, total, 0, out);
  if (frame->early_ret) ms_strbuild_append_text(out, ")\n");
  else ms_strbuild_append_byte(out, '\n');
}

static void lift_hdr_insts(LiftCx *c, const MirBlockData *blk, uint8_t *hdr_dep,
                           const uint8_t *mut_promoted, uint32_t pre_nslots, uint32_t indent,
                           const MirInst **cond_cmp, MirValue *unw_val) {
  for (size_t ii = 0; !c->failed && ii < blk->insts.len; ii++) {
    const MirInst *in = &blk->insts.ptr[ii];
    const MirTy rty = in->res != MIR_NONE ? mir_value_ty(c->fn, in->res) : MIR_VOID;
    MsStrBuild expr = ms_strbuild_new();
    bool set_res = in->res != MIR_NONE;
    if (in->op == MOP_Cmp) {
      ms_verify_lift_cmp(c, in, &expr);
      if (in->res == blk->term.value) *cond_cmp = in;
    } else if (in->op == MOP_Const && in->imm.tag == MI_INT && in->imm.a == 0) {
      ms_strbuild_append_byte(&expr, '(');
      if (mir_ty_data(c->m, mir_ty_unscoped(rty))->kind == MK_UINT64) {
        ms_strbuild_printf(&expr, "%llu", (unsigned long long)(uint64_t)in->imm.i);
      } else {
        ms_strbuild_append_i64(&expr, in->imm.i);
      }
      ms_strbuild_append_text(&expr, " : Int)");
    } else if (in->op == MOP_Bin) {
      ms_verify_lift_bin(c, in, rty, &expr);
    } else if (in->op == MOP_Unary && in->imm.a == MU_NOT && rty == MIR_BOOL) {
      const MsSpan a = ms_verify_lift_val_expr(c, in->args[0]);
      ms_strbuild_printf(&expr, "(!(%.*s))", (int)a.len, a.ptr);
    } else if (in->op == MOP_Load && in->nargs >= 1 && in->args[0] < c->fn->values.len &&
               c->vals[in->args[0]].valid && c->vals[in->args[0]].is_slot) {
      const SymVal ptr = c->vals[in->args[0]];
      if (ptr.path_len > 0) ms_verify_lift_emit_field_read(c->slot_exprs[ptr.slot_id], ptr.field_path, ptr.path_len, &expr);
      else ms_strbuild_append(&expr, c->slot_exprs[ptr.slot_id]);
    } else if (in->op == MOP_TypeGet) {
      if (!ms_verify_lift_coll_type_get(c, in, rty, &expr, &set_res)) {
        const MsSpan a = ms_verify_lift_val_expr(c, in->args[0]);
        ms_strbuild_printf(&expr, "((%.*s).f_%u)", (int)a.len, a.ptr, in->imm.b);
      }
    } else if (in->op == MOP_Call && mir_call_ext(in) &&
               ms_span_is_text(ms_names_span(&c->m->names, c->m->externs.ptr[in->imm.a].name), "msrt_unwinding")) {
      ms_strbuild_append_text(&expr, "false");
      if (in->res != MIR_NONE) *unw_val = in->res;
    } else if (in->op == MOP_Call) {
      MsStrBuild hdr_side = ms_strbuild_new();
      uint32_t hdr_ind = indent;
      bool coll_set = false;
      if (!ms_verify_lift_coll_call(c, in, rty, &hdr_ind, &hdr_side, &expr, &coll_set) ||
          ms_strbuild_span(&hdr_side).len != 0) {
        c->failed = true;
      }
      set_res = coll_set;
      ms_strbuild_free(&hdr_side);
    } else if (in->op == MOP_Clone) {
      if (!mir_clone_is_pure(c->m, rty)) c->failed = true;
      else ms_strbuild_append(&expr, ms_verify_lift_val_expr(c, in->args[0]));
    } else if (in->op == MOP_Drop || in->op == MOP_Release) {
      set_res = false;
    } else {
      c->failed = true;
    }
    if (!c->failed && set_res) {
      for (uint32_t ai = 0; ai < in->nargs; ai++) {
        if (in->args[ai] >= c->fn->values.len) continue;
        if (hdr_dep[in->args[ai]] != 0) hdr_dep[in->res] = 1;
        const SymVal av = c->vals[in->args[ai]];
        if (av.valid && av.is_slot && av.slot_id < pre_nslots && mut_promoted[av.slot_id] != 0) {
          hdr_dep[in->res] = 1;
        }
      }
      c->vals[in->res] = (SymVal){.valid = true, .ty = rty, .expr = ms_verify_lift_copy_sb(c, &expr)};
    } else {
      ms_strbuild_free(&expr);
    }
  }
}

void ms_verify_lift_counted_loop(LiftCx *c, uint32_t hdr_id, const MirTarget *entry_edge, uint32_t indent, MsStrBuild *out) {
  const MirBlockData *hdr = &c->fn->blocks.ptr[hdr_id];
  const uint32_t k = (uint32_t)hdr->params.len;
  if (k == 0 || entry_edge->nargs != k || hdr->term.kind != MT_CONDBR) { c->failed = true; return; }
  for (uint32_t i = 0; i < k; i++) {
    if (!ms_verify_is_liftable_ty(c->m, mir_value_ty(c->fn, hdr->params.ptr[i].value))) { c->failed = true; return; }
  }

  MsSpan *param_inits = MS_ARENA_NEW_ARRAY(&c->scratch, MsSpan, k);
  for (uint32_t i = 0; i < k; i++) param_inits[i] = ms_verify_lift_val_expr(c, entry_edge->args[i]);
  if (c->failed) return;

  const uint32_t pre_nslots = c->nslots;
  const uint32_t pre_tmp = c->tmp_counter;
  const size_t nvals = c->fn->values.len;
  SymVal *saved_vals = MS_ARENA_NEW_ARRAY(&c->scratch, SymVal, nvals + 1);
  if (nvals > 0) __builtin_memcpy(saved_vals, c->vals, nvals * sizeof(SymVal));
  MsSpan *saved_slots = MS_ARENA_NEW_ARRAY(&c->scratch, MsSpan, pre_nslots + 1);
  if (pre_nslots > 0) __builtin_memcpy(saved_slots, c->slot_exprs, pre_nslots * sizeof(MsSpan));

  uint32_t *mut_slots = MS_ARENA_NEW_ARRAY(&c->scratch, uint32_t, pre_nslots + 1);
  uint8_t *mut_promoted = MS_ARENA_NEW_ARRAY(&c->scratch, uint8_t, pre_nslots + 1);
  uint32_t nmut = 0;
  const uint32_t my_depth = c->loop_depth;

  MsStrBuild step_out = ms_strbuild_new();
  MsSpan cond_expr = {0}, bound = {0};
  const MirInst *cond_cmp = NULL;
  const MirBlockData *cond_blk = hdr;
  uint32_t body_blk = 0, exit_blk = 0, ctr_idx = k;
  const MirTarget *body_edge = NULL, *exit_edge = NULL;
  bool neg_cond = false, asc = false, desc = false, early_ret = false;

  for (uint32_t pass = 0; pass <= pre_nslots; pass++) {
    /* Restore pre-loop state before each lifting attempt. */
    if (nvals > 0) __builtin_memcpy(c->vals, saved_vals, nvals * sizeof(SymVal));
    if (pre_nslots > 0) __builtin_memcpy(c->slot_exprs, saved_slots, pre_nslots * sizeof(MsSpan));
    c->nslots = pre_nslots;
    c->tmp_counter = pre_tmp;
    c->failed = false;
    ms_strbuild_free(&step_out);
    step_out = ms_strbuild_new();

    const uint32_t total = k + nmut;
    for (uint32_t i = 0; i < k; i++) {
      const MirValue pv = hdr->params.ptr[i].value;
      c->vals[pv] = (SymVal){.valid = true, .ty = mir_value_ty(c->fn, pv), .expr = make_proj_expr(c, my_depth, total, i)};
    }
    for (uint32_t j = 0; j < nmut; j++) {
      c->slot_exprs[mut_slots[j]] = make_proj_expr(c, my_depth, total, k + j);
    }

    uint8_t *hdr_dep = MS_ARENA_NEW_ARRAY(&c->scratch, uint8_t, nvals + 1);
    for (uint32_t i = 0; i < k; i++) {
      if (hdr->params.ptr[i].value < nvals) hdr_dep[hdr->params.ptr[i].value] = 1;
    }
    cond_cmp = NULL;
    MirValue unw_val = MIR_NONE;
    cond_blk = hdr;
    lift_hdr_insts(c, hdr, hdr_dep, mut_promoted, pre_nslots, indent, &cond_cmp, &unw_val);
    if (!c->failed && cond_cmp == NULL && unw_val != MIR_NONE && hdr->term.value == unw_val &&
        hdr->term.b.block < c->fn->blocks.len && hdr->term.b.nargs == 0) {
      const MirBlockData *next_blk = &c->fn->blocks.ptr[hdr->term.b.block];
      if (next_blk->params.len == 0 && next_blk->term.kind == MT_CONDBR) {
        cond_blk = next_blk;
        lift_hdr_insts(c, cond_blk, hdr_dep, mut_promoted, pre_nslots, indent, &cond_cmp, &unw_val);
      }
    }
    if (c->failed || cond_cmp == NULL) { c->failed = true; break; }

    const uint32_t t_blk = cond_blk->term.a.block, f_blk = cond_blk->term.b.block;
    const bool t_reaches = can_reach_block(c->fn, t_blk, hdr_id, c->loop_stack, my_depth, &c->scratch);
    const bool f_reaches = can_reach_block(c->fn, f_blk, hdr_id, c->loop_stack, my_depth, &c->scratch);
    if (t_reaches == f_reaches) { c->failed = true; break; }
    body_blk = t_reaches ? t_blk : f_blk;
    exit_blk = t_reaches ? f_blk : t_blk;
    body_edge = t_reaches ? &cond_blk->term.a : &cond_blk->term.b;
    exit_edge = t_reaches ? &cond_blk->term.b : &cond_blk->term.a;
    neg_cond = !t_reaches;

    ctr_idx = k;
    for (uint32_t i = 0; i < k; i++) {
      if (cond_cmp->args[0] == hdr->params.ptr[i].value) { ctr_idx = i; break; }
    }
    if (ctr_idx == k) { c->failed = true; break; }
    if (cond_cmp->args[1] >= nvals || hdr_dep[cond_cmp->args[1]] != 0) { c->failed = true; break; }
    bound = ms_verify_lift_val_expr(c, cond_cmp->args[1]);
    const MirCc cc = (MirCc)cond_cmp->imm.a;
    asc = (!neg_cond && (cc == MCC_LT || cc == MCC_LE || cc == MCC_ULT || cc == MCC_ULE)) ||
          (neg_cond && (cc == MCC_GE || cc == MCC_GT || cc == MCC_UGE || cc == MCC_UGT));
    desc = (!neg_cond && (cc == MCC_GT || cc == MCC_GE || cc == MCC_UGT || cc == MCC_UGE)) ||
           (neg_cond && (cc == MCC_LE || cc == MCC_LT || cc == MCC_ULE || cc == MCC_ULT));
    if (!asc && !desc) { c->failed = true; break; }

    early_ret = !c->is_verify_block && !c->is_mut_method && my_depth == 0 &&
                body_has_early_return(c->m, c->fn, body_blk, hdr_id, &c->scratch);
    cond_expr = ms_verify_lift_val_expr(c, cond_blk->term.value);

    LoopFrame *frame = &c->loop_stack[my_depth];
    *frame = (LoopFrame){
        .hdr = hdr_id,
        .pre_nslots = pre_nslots,
        .early_ret = early_ret,
        .mut_slots = mut_slots,
        .nmut_slots = nmut,
        .mut_seen = MS_ARENA_NEW_ARRAY(&c->scratch, uint8_t, pre_nslots + 1),
        .mut_seen_any = false,
    };
    c->loop_depth = my_depth + 1;
    const MirBlockData *bd = &c->fn->blocks.ptr[body_blk];
    for (uint32_t i = 0; i < body_edge->nargs && i < bd->params.len; i++) {
      c->vals[bd->params.ptr[i].value] = c->vals[body_edge->args[i]];
    }
    ms_verify_lift_block(c, body_blk, indent + 1, &step_out);
    c->loop_depth = my_depth;
    if (c->failed) break;
    if (!frame->mut_seen_any) break;

    /* Promote newly discovered mutated pre-loop slots and re-lift cleanly. */
    bool added = false;
    for (uint32_t s = 0; s < pre_nslots; s++) {
      if (frame->mut_seen[s] != 0 && mut_promoted[s] == 0) {
        mut_promoted[s] = 1;
        mut_slots[nmut++] = s;
        added = true;
      }
    }
    if (!added) break;
  }

  if (c->failed) {
    ms_strbuild_free(&step_out);
    return;
  }

  const uint32_t total = k + nmut;
  MirTy *state_tys = MS_ARENA_NEW_ARRAY(&c->scratch, MirTy, total);
  MsSpan *state_inits = MS_ARENA_NEW_ARRAY(&c->scratch, MsSpan, total);
  for (uint32_t i = 0; i < k; i++) {
    state_tys[i] = mir_value_ty(c->fn, hdr->params.ptr[i].value);
    state_inits[i] = param_inits[i];
  }
  for (uint32_t j = 0; j < nmut; j++) {
    state_tys[k + j] = c->slot_tys[mut_slots[j]];
    state_inits[k + j] = saved_slots[mut_slots[j]];
  }

  const uint32_t ltmp = c->tmp_counter++;
  ms_verify_lift_indent(out, indent);
  if (early_ret) {
    ms_strbuild_printf(out, "let lv_res_%u ← runLoopBreak (fun lp_%u : ", ltmp, my_depth);
  } else {
    ms_strbuild_append_text(out, "let ");
    emit_tuple_pat(ltmp, total, 0, out);
    ms_strbuild_printf(out, " ← runLoop (fun lp_%u : ", my_depth);
  }
  emit_tuple_types(c->m, state_tys, total, 0, out);
  if (neg_cond) ms_strbuild_printf(out, " => !(%.*s)) (fun lp_%u : ", (int)cond_expr.len, cond_expr.ptr, my_depth);
  else ms_strbuild_printf(out, " => %.*s) (fun lp_%u : ", (int)cond_expr.len, cond_expr.ptr, my_depth);
  emit_tuple_types(c->m, state_tys, total, 0, out);
  ms_strbuild_append_text(out, " => do\n");
  ms_strbuild_append(out, ms_strbuild_span(&step_out));
  ms_strbuild_free(&step_out);
  ms_verify_lift_indent(out, indent);
  if (asc) {
    ms_strbuild_printf(out, "  ) (((%.*s) - (%.*s) + 1).toNat + 1) ",
                       (int)bound.len, bound.ptr, (int)param_inits[ctr_idx].len, param_inits[ctr_idx].ptr);
  } else {
    ms_strbuild_printf(out, "  ) (((%.*s) - (%.*s) + 1).toNat + 1) ",
                       (int)param_inits[ctr_idx].len, param_inits[ctr_idx].ptr, (int)bound.len, bound.ptr);
  }
  emit_tuple_exprs(state_inits, total, 0, out);
  ms_strbuild_append_byte(out, '\n');

  /* Restore pre-loop slots, then bind header params and promoted slots to post-loop results. */
  if (pre_nslots > 0) __builtin_memcpy(c->slot_exprs, saved_slots, pre_nslots * sizeof(MsSpan));
  c->nslots = pre_nslots;
  for (uint32_t i = 0; i < k; i++) {
    const MirValue pv = hdr->params.ptr[i].value;
    MsStrBuild vn = ms_strbuild_new();
    ms_strbuild_printf(&vn, "lv_%u_%u", ltmp, i);
    c->vals[pv] = (SymVal){.valid = true, .ty = mir_value_ty(c->fn, pv), .expr = ms_verify_lift_copy_sb(c, &vn)};
  }
  for (uint32_t j = 0; j < nmut; j++) {
    MsStrBuild vn = ms_strbuild_new();
    ms_strbuild_printf(&vn, "lv_%u_%u", ltmp, k + j);
    c->slot_exprs[mut_slots[j]] = ms_verify_lift_copy_sb(c, &vn);
  }
  const MirBlockData *ex = &c->fn->blocks.ptr[exit_blk];
  for (uint32_t i = 0; i < exit_edge->nargs && i < ex->params.len; i++) {
    c->vals[ex->params.ptr[i].value] = c->vals[exit_edge->args[i]];
  }
  if (early_ret) {
    ms_verify_lift_indent(out, indent);
    ms_strbuild_printf(out, "match lv_res_%u with\n", ltmp);
    ms_verify_lift_indent(out, indent);
    ms_strbuild_printf(out, "| .inl lv_ret_%u => return lv_ret_%u\n", ltmp, ltmp);
    ms_verify_lift_indent(out, indent);
    ms_strbuild_append_text(out, "| .inr ");
    emit_tuple_pat(ltmp, total, 0, out);
    ms_strbuild_append_text(out, " => do\n");
    ms_verify_lift_block(c, exit_blk, indent + 1, out);
  } else {
    ms_verify_lift_block(c, exit_blk, indent, out);
  }
}
